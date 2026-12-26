// SPDX-License-Identifier: Apache-2.0

#include "exif_tiff_decode_internal.h"

#include <algorithm>
#include <memory>
#include <new>

namespace openmeta::exif_internal {

namespace {

    class OlympusOffsetSet final {
    public:
        bool initialize(size_t expected, const ExifDecodeLimits& limits,
                        ExifDecodeResult* status_out,
                        uint64_t ifd_offset) noexcept
        {
            if (expected == 0U) {
                return true;
            }
            size_t needed = expected;
            if (needed > SIZE_MAX / 2U) {
                update_status(status_out, ExifDecodeStatus::LimitExceeded);
                return false;
            }
            needed *= 2U;
            capacity_ = 1U;
            while (capacity_ < needed) {
                if (capacity_ > SIZE_MAX / 2U) {
                    update_status(status_out, ExifDecodeStatus::LimitExceeded);
                    return false;
                }
                capacity_ *= 2U;
            }
            if (capacity_ > SIZE_MAX / sizeof(uint64_t)) {
                update_status(status_out, ExifDecodeStatus::LimitExceeded);
                return false;
            }
            const uint64_t bytes = static_cast<uint64_t>(capacity_)
                                   * sizeof(uint64_t);
            if (!charge_decode_work(limits, status_out, bytes, ifd_offset)) {
                return false;
            }
            slots_.reset(new (std::nothrow) uint64_t[capacity_]);
            if (!slots_) {
                update_status(status_out, ExifDecodeStatus::LimitExceeded);
                return false;
            }
            std::fill_n(slots_.get(), capacity_, UINT64_MAX);
            return true;
        }

        bool insert(uint64_t offset, const ExifDecodeLimits& limits,
                    ExifDecodeResult* status_out, bool* inserted) noexcept
        {
            if (!inserted || capacity_ == 0U || !slots_) {
                return false;
            }
            uint64_t hash = offset;
            hash ^= hash >> 33U;
            hash *= 0xff51afd7ed558ccdULL;
            hash ^= hash >> 33U;
            size_t slot = static_cast<size_t>(hash) & (capacity_ - 1U);
            for (size_t probe = 0U; probe < capacity_; ++probe) {
                if (!charge_decode_work(limits, status_out, 8U, offset)) {
                    return false;
                }
                if (slots_[slot] == offset) {
                    *inserted = false;
                    return true;
                }
                if (slots_[slot] == UINT64_MAX) {
                    slots_[slot] = offset;
                    *inserted    = true;
                    return true;
                }
                slot = (slot + 1U) & (capacity_ - 1U);
            }
            return false;
        }

    private:
        std::unique_ptr<uint64_t[]> slots_ {};
        size_t capacity_ = 0U;
    };

    static bool
    olympus_limit_reached(const ExifDecodeResult* status_out) noexcept
    {
        return status_out
               && status_out->status == ExifDecodeStatus::LimitExceeded;
    }

    static std::string_view olympus_main_subifd_table(uint16_t tag) noexcept
    {
        switch (tag) {
        case 0x2010: return "equipment";
        case 0x2020: return "camerasettings";
        case 0x2030: return "rawdevelopment";
        case 0x2031: return "rawdevelopment2";
        case 0x2040: return "imageprocessing";
        case 0x2050: return "focusinfo";
        case 0x2100: return "fetags";
        case 0x2200: return "fetags";
        case 0x2300: return "fetags";
        case 0x2400: return "fetags";
        case 0x2500: return "fetags";
        case 0x2600: return "fetags";
        case 0x2700: return "fetags";
        case 0x2800: return "fetags";
        case 0x2900: return "fetags";
        case 0x3000: return "rawinfo";
        case 0x4000: return "main";
        case 0x5000: return "unknowninfo";
        default: return {};
        }
    }


    static void olympus_decode_ifd(const TiffConfig& cfg,
                                   std::span<const std::byte> mn,
                                   uint64_t ifd_off, std::string_view ifd_token,
                                   MetaStore& store,
                                   const ExifDecodeOptions& options,
                                   ExifDecodeResult* status_out) noexcept
    {
        if (!looks_like_classic_ifd(cfg, mn, ifd_off, options.limits)) {
            return;
        }
        decode_classic_ifd_no_header(cfg, mn, ifd_off, ifd_token, store,
                                     options, status_out, EntryFlags::None);
    }


    static void olympus_decode_camerasettings_nested(
        const TiffConfig& cfg, std::span<const std::byte> mn, uint64_t ifd_off,
        std::string_view vendor_prefix, MetaStore& store,
        const ExifDecodeOptions& options, ExifDecodeResult* status_out) noexcept
    {
        uint16_t entry_count = 0;
        if (!read_tiff_u16(cfg, mn, ifd_off, &entry_count)) {
            return;
        }
        if (entry_count > options.limits.max_entries_per_ifd) {
            mark_part_skipped(status_out, ExifLimitReason::MaxEntriesPerIfd);
            return;
        }
        const uint64_t table_bytes = uint64_t(entry_count) * 12U;
        if (ifd_off > mn.size() || mn.size() - static_cast<size_t>(ifd_off) < 2U
            || table_bytes > mn.size() - static_cast<size_t>(ifd_off) - 2U
            || !charge_decode_work(options.limits, status_out, 2U + table_bytes,
                                   ifd_off)) {
            if (status_out
                && status_out->status != ExifDecodeStatus::LimitExceeded) {
                update_status(status_out, ExifDecodeStatus::Malformed);
            }
            return;
        }
        OlympusOffsetSet seen_offsets;
        if (!seen_offsets.initialize(entry_count, options.limits, status_out,
                                     ifd_off)) {
            return;
        }

        const uint64_t entries_off = ifd_off + 2;
        for (uint32_t i = 0; i < entry_count; ++i) {
            const uint64_t eoff = entries_off + uint64_t(i) * 12ULL;

            uint16_t tag   = 0;
            uint16_t type  = 0;
            uint32_t count = 0;
            if (!read_tiff_u16(cfg, mn, eoff + 0, &tag)
                || !read_tiff_u16(cfg, mn, eoff + 2, &type)
                || !read_tiff_u32(cfg, mn, eoff + 4, &count)) {
                return;
            }

            // Olympus CameraSettings contains nested IFD offsets for some
            // substructures (e.g. AFTargetInfo, SubjectDetectInfo). Only follow
            // scalar offset-style entries (IFD/LONG, count=1).
            if (count != 1U) {
                continue;
            }
            if (type != 4 && type != 13) {
                continue;
            }

            std::string_view subtable;
            switch (tag) {
            case 0x030a: subtable = "aftargetinfo"; break;
            case 0x030b: subtable = "subjectdetectinfo"; break;
            default: break;
            }
            if (subtable.empty()) {
                continue;
            }

            uint32_t sub_ifd_off32 = 0;
            if (!read_tiff_u32(cfg, mn, eoff + 8, &sub_ifd_off32)) {
                continue;
            }
            const uint64_t sub_ifd_off = sub_ifd_off32;
            if (sub_ifd_off >= mn.size()
                || mn.size() - static_cast<size_t>(sub_ifd_off) < 2U) {
                continue;
            }
            bool inserted = false;
            if (!seen_offsets.insert(sub_ifd_off, options.limits, status_out,
                                     &inserted)) {
                update_status(status_out, ExifDecodeStatus::LimitExceeded);
                return;
            }
            if (!inserted) {
                continue;
            }

            char ifd_buf[96];
            const std::string_view ifd_token
                = make_mk_subtable_ifd_token(vendor_prefix, subtable, 0,
                                             std::span<char>(ifd_buf));
            if (ifd_token.empty()) {
                continue;
            }
            olympus_decode_ifd(cfg, mn, sub_ifd_off, ifd_token, store, options,
                               status_out);
            if (olympus_limit_reached(status_out)) {
                return;
            }
        }
    }


    static bool olympus_source_entry(SourceTiffReader* source,
                                     const TiffConfig& cfg, uint64_t ifd_off,
                                     uint32_t index,
                                     ClassicIfdEntry* out) noexcept
    {
        if (!source || !out || ifd_off > UINT64_MAX - 2ULL) {
            return false;
        }
        const uint64_t entry_delta = uint64_t(index) * 12ULL;
        const uint64_t entries_off = ifd_off + 2ULL;
        if (entries_off > UINT64_MAX - entry_delta) {
            return false;
        }
        std::span<const std::byte> raw;
        return source_tiff_view(source, entries_off + entry_delta, 12U, &raw)
               && read_classic_ifd_entry(cfg, raw, 0U, out);
    }


    static bool olympus_source_entry_count(SourceTiffReader* source,
                                           const TiffConfig& cfg,
                                           uint64_t ifd_off,
                                           const ExifDecodeLimits& limits,
                                           ExifDecodeResult* status_out,
                                           uint16_t* out) noexcept
    {
        if (!out) {
            return false;
        }
        std::span<const std::byte> raw;
        uint16_t count = 0U;
        if (!charge_decode_work(limits, status_out, 2U, ifd_off)
            || !source_tiff_view(source, ifd_off, 2U, &raw)
            || !read_tiff_u16(cfg, raw, 0U, &count) || count == 0U) {
            return false;
        }
        if (count > limits.max_entries_per_ifd) {
            mark_part_skipped(status_out, ExifLimitReason::MaxEntriesPerIfd);
            return false;
        }
        *out = count;
        return true;
    }


    static bool olympus_source_ifd_plausible(
        SourceTiffReader* source, const TiffConfig& cfg, uint64_t ifd_off,
        const ExifDecodeLimits& limits, ExifDecodeResult* status_out) noexcept
    {
        uint16_t entry_count = 0U;
        if (!olympus_source_entry_count(source, cfg, ifd_off, limits,
                                        status_out, &entry_count)) {
            return false;
        }
        const uint64_t table_bytes = uint64_t(entry_count) * 12U;
        if (!charge_decode_work(limits, status_out, table_bytes, ifd_off)) {
            return false;
        }
        if (ifd_off > UINT64_MAX - 2U || table_bytes > UINT64_MAX - ifd_off - 2U
            || !source_tiff_contains(*source, ifd_off + 2U + table_bytes, 4U)) {
            return false;
        }

        uint32_t valid = 0U;
        for (uint32_t i = 0U; i < entry_count; ++i) {
            ClassicIfdEntry entry;
            if (!olympus_source_entry(source, cfg, ifd_off, i, &entry)) {
                return false;
            }
            const uint64_t unit = tiff_type_size(entry.type);
            if (unit == 0U || uint64_t(entry.count32) > UINT64_MAX / unit) {
                continue;
            }
            const uint64_t value_bytes = uint64_t(entry.count32) * unit;
            if (value_bytes > limits.max_value_bytes) {
                continue;
            }
            if (value_bytes <= 4U
                || source_tiff_contains(*source, entry.value_or_off32,
                                        value_bytes)) {
                valid += 1U;
            }
        }
        const uint32_t minimum = entry_count > 4U ? uint32_t(entry_count) / 2U
                                                  : uint32_t(entry_count);
        return valid >= minimum;
    }


    static void olympus_decode_source_camerasettings_nested(
        SourceTiffReader* source, const TiffConfig& cfg, uint64_t ifd_off,
        std::string_view vendor_prefix, MetaStore& store,
        const ExifDecodeOptions& options, ExifDecodeResult* status_out) noexcept
    {
        uint16_t entry_count = 0U;
        if (!olympus_source_entry_count(source, cfg, ifd_off, options.limits,
                                        status_out, &entry_count)) {
            return;
        }
        const uint64_t table_bytes = uint64_t(entry_count) * 12U;
        if (!charge_decode_work(options.limits, status_out, table_bytes,
                                ifd_off)) {
            return;
        }
        OlympusOffsetSet seen_offsets;
        if (!seen_offsets.initialize(entry_count, options.limits, status_out,
                                     ifd_off)) {
            return;
        }

        for (uint32_t i = 0U; i < entry_count; ++i) {
            ClassicIfdEntry entry;
            if (!olympus_source_entry(source, cfg, ifd_off, i, &entry)) {
                return;
            }
            if (entry.count32 != 1U
                || (entry.type != 4U && entry.type != 13U)) {
                continue;
            }

            std::string_view subtable;
            switch (entry.tag) {
            case 0x030a: subtable = "aftargetinfo"; break;
            case 0x030b: subtable = "subjectdetectinfo"; break;
            default: break;
            }
            if (subtable.empty()) {
                continue;
            }
            bool inserted = false;
            if (!seen_offsets.insert(entry.value_or_off32, options.limits,
                                     status_out, &inserted)) {
                update_status(status_out, ExifDecodeStatus::LimitExceeded);
                return;
            }
            if (!inserted) {
                continue;
            }

            char ifd_buf[96];
            const std::string_view ifd_token
                = make_mk_subtable_ifd_token(vendor_prefix, subtable, 0U,
                                             std::span<char>(ifd_buf));
            if (ifd_token.empty()) {
                continue;
            }
            const bool plausible = olympus_source_ifd_plausible(
                source, cfg, entry.value_or_off32, options.limits, status_out);
            if (olympus_limit_reached(status_out)) {
                return;
            }
            if (!plausible) {
                continue;
            }
            const OffsetPolicy offsets;
            (void)decode_classic_ifd_from_source(source, cfg,
                                                 entry.value_or_off32, offsets,
                                                 ifd_token, store, options,
                                                 status_out, EntryFlags::None);
            if (olympus_limit_reached(status_out)) {
                return;
            }
        }
    }


    static void olympus_decode_source_subifds(
        SourceTiffReader* source, const TiffConfig& cfg, uint64_t main_ifd_off,
        std::string_view vendor_prefix, MetaStore& store,
        const ExifDecodeOptions& options, ExifDecodeResult* status_out) noexcept
    {
        uint16_t entry_count = 0U;
        if (!olympus_source_entry_count(source, cfg, main_ifd_off,
                                        options.limits, status_out,
                                        &entry_count)) {
            return;
        }
        const uint64_t table_bytes = uint64_t(entry_count) * 12U;
        if (!charge_decode_work(options.limits, status_out, table_bytes,
                                main_ifd_off)) {
            return;
        }
        OlympusOffsetSet seen_offsets;
        if (!seen_offsets.initialize(entry_count, options.limits, status_out,
                                     main_ifd_off)) {
            return;
        }

        uint32_t idx_fetags = 0U;
        for (uint32_t i = 0U; i < entry_count; ++i) {
            ClassicIfdEntry entry;
            if (!olympus_source_entry(source, cfg, main_ifd_off, i, &entry)) {
                return;
            }

            const std::string_view table = olympus_main_subifd_table(entry.tag);
            if (table.empty()) {
                continue;
            }

            uint64_t value_bytes = 0U;
            if (!classic_ifd_entry_value_bytes(entry, &value_bytes)) {
                continue;
            }
            const bool scalar_offset = (entry.type == 4U || entry.type == 13U)
                                       && entry.count32 == 1U;
            if (!scalar_offset && value_bytes <= 4U) {
                continue;
            }
            if (value_bytes > options.limits.max_value_bytes) {
                mark_part_skipped(status_out,
                                  ExifLimitReason::ValueCountTooLarge);
                return;
            }

            const uint64_t sub_ifd_off = entry.value_or_off32;
            bool inserted              = false;
            if (!seen_offsets.insert(sub_ifd_off, options.limits, status_out,
                                     &inserted)) {
                update_status(status_out, ExifDecodeStatus::LimitExceeded);
                return;
            }
            if (!inserted) {
                continue;
            }

            char ifd_buf[96];
            const uint32_t sub_idx = (table == "fetags") ? idx_fetags++ : 0U;
            const std::string_view ifd_token
                = make_mk_subtable_ifd_token(vendor_prefix, table, sub_idx,
                                             std::span<char>(ifd_buf));
            if (ifd_token.empty()) {
                continue;
            }

            const bool plausible
                = olympus_source_ifd_plausible(source, cfg, sub_ifd_off,
                                               options.limits, status_out);
            if (olympus_limit_reached(status_out)) {
                return;
            }
            if (!plausible) {
                continue;
            }
            const OffsetPolicy offsets;
            if (!decode_classic_ifd_from_source(source, cfg, sub_ifd_off,
                                                offsets, ifd_token, store,
                                                options, status_out,
                                                EntryFlags::None)) {
                continue;
            }
            if (table == "camerasettings") {
                olympus_decode_source_camerasettings_nested(source, cfg,
                                                            sub_ifd_off,
                                                            vendor_prefix,
                                                            store, options,
                                                            status_out);
            }
            if (olympus_limit_reached(status_out)) {
                return;
            }
        }
    }

}  // namespace

bool
decode_olympus_makernote(const TiffConfig& parent_cfg,
                         std::span<const std::byte> tiff_bytes,
                         uint64_t maker_note_off, uint64_t maker_note_bytes,
                         std::string_view mk_ifd0, MetaStore& store,
                         const ExifDecodeOptions& options,
                         ExifDecodeResult* status_out) noexcept
{
    ExifDecodeResult local_result;
    if (!status_out) {
        status_out = &local_result;
    }
    if (maker_note_off > tiff_bytes.size()) {
        return false;
    }
    if (maker_note_bytes > (tiff_bytes.size() - maker_note_off)) {
        return false;
    }
    const std::span<const std::byte> mn_decl
        = tiff_bytes.subspan(static_cast<size_t>(maker_note_off),
                             static_cast<size_t>(maker_note_bytes));
    const std::span<const std::byte> mn = tiff_bytes.subspan(
        static_cast<size_t>(maker_note_off));
    if (mn_decl.size() < 10) {
        return false;
    }

    // Newer OM System MakerNotes start with:
    //   "OM SYSTEM" + 3x NUL + byte order marker + u16(version?) + classic IFD at +16
    // where sub-IFD offsets (type=IFD) are relative to the MakerNote start.
    if (mn_decl.size() >= 16 && match_bytes(mn_decl, 0, "OM SYSTEM", 9)) {
        const uint8_t b0 = u8(mn_decl[12]);
        const uint8_t b1 = u8(mn_decl[13]);

        TiffConfig cfg;
        if (b0 == 'I' && b1 == 'I') {
            cfg.le = true;
        } else if (b0 == 'M' && b1 == 'M') {
            cfg.le = false;
        } else {
            return false;
        }
        cfg.bigtiff = false;

        const uint64_t main_ifd_off = 16;
        if (!looks_like_classic_ifd(cfg, mn, main_ifd_off, options.limits)) {
            return false;
        }

        olympus_decode_ifd(cfg, mn, main_ifd_off, mk_ifd0, store, options,
                           status_out);

        uint16_t entry_count = 0;
        if (!read_tiff_u16(cfg, mn, main_ifd_off, &entry_count)) {
            return true;
        }
        if (entry_count > options.limits.max_entries_per_ifd) {
            mark_part_skipped(status_out, ExifLimitReason::MaxEntriesPerIfd);
            return true;
        }
        const uint64_t table_bytes = uint64_t(entry_count) * 12U;
        if (!charge_decode_work(options.limits, status_out, 2U + table_bytes,
                                main_ifd_off)) {
            return true;
        }
        OlympusOffsetSet seen_offsets;
        if (!seen_offsets.initialize(entry_count, options.limits, status_out,
                                     main_ifd_off)) {
            return true;
        }

        const std::string_view vendor_prefix = options.tokens.ifd_prefix;
        uint32_t idx_fetags                  = 0;

        const uint64_t entries_off = main_ifd_off + 2;
        for (uint32_t i = 0; i < entry_count; ++i) {
            const uint64_t eoff = entries_off + uint64_t(i) * 12ULL;

            uint16_t tag            = 0;
            uint16_t type           = 0;
            uint32_t count          = 0;
            uint32_t value_or_off32 = 0;
            if (!read_tiff_u16(cfg, mn, eoff + 0, &tag)
                || !read_tiff_u16(cfg, mn, eoff + 2, &type)
                || !read_tiff_u32(cfg, mn, eoff + 4, &count)
                || !read_tiff_u32(cfg, mn, eoff + 8, &value_or_off32)) {
                break;
            }

            const std::string_view table = olympus_main_subifd_table(tag);
            if (table.empty()) {
                continue;
            }

            uint64_t sub_ifd_off = UINT64_MAX;
            if (type == 13 && count == 1U) {
                sub_ifd_off = value_or_off32;
            } else {
                const uint64_t unit = tiff_type_size(type);
                if (unit == 0) {
                    continue;
                }
                const uint64_t value_bytes = uint64_t(count) * unit;
                if (value_bytes <= 4) {
                    continue;
                }
                sub_ifd_off = value_or_off32;
            }
            if (sub_ifd_off >= mn.size()) {
                continue;
            }
            bool inserted = false;
            if (!seen_offsets.insert(sub_ifd_off, options.limits, status_out,
                                     &inserted)) {
                update_status(status_out, ExifDecodeStatus::LimitExceeded);
                return true;
            }
            if (!inserted) {
                continue;
            }

            char ifd_buf[96];
            const uint32_t sub_idx = (table == "fetags") ? idx_fetags++ : 0;
            const std::string_view sub_ifd_token
                = make_mk_subtable_ifd_token(vendor_prefix, table, sub_idx,
                                             std::span<char>(ifd_buf));
            if (sub_ifd_token.empty()) {
                continue;
            }

            olympus_decode_ifd(cfg, mn, sub_ifd_off, sub_ifd_token, store,
                               options, status_out);
            if (olympus_limit_reached(status_out)) {
                return true;
            }

            if (table == "camerasettings") {
                olympus_decode_camerasettings_nested(cfg, mn, sub_ifd_off,
                                                     vendor_prefix, store,
                                                     options, status_out);
                if (olympus_limit_reached(status_out)) {
                    return true;
                }
            }
        }

        return true;
    }

    // Olympus MakerNotes commonly start with:
    //   "OLYMP\0" + u16(version) + classic IFD (u16 entry_count) at +8
    // with offsets relative to the outer EXIF TIFF header.
    if (match_bytes(mn_decl, 0, "OLYMP\0", 6)
        || match_bytes(mn_decl, 0, "CAMER\0", 6)) {
        const uint64_t ifd_off = maker_note_off + 8;
        if (!looks_like_classic_ifd(parent_cfg, tiff_bytes, ifd_off,
                                    options.limits)) {
            return false;
        }
        decode_classic_ifd_no_header(parent_cfg, tiff_bytes, ifd_off, mk_ifd0,
                                     store, options, status_out,
                                     EntryFlags::None);

        uint16_t entry_count = 0;
        if (!read_tiff_u16(parent_cfg, tiff_bytes, ifd_off, &entry_count)) {
            return true;
        }
        if (entry_count > options.limits.max_entries_per_ifd) {
            mark_part_skipped(status_out, ExifLimitReason::MaxEntriesPerIfd);
            return true;
        }
        const uint64_t entries_off = ifd_off + 2;
        const uint64_t table_bytes = uint64_t(entry_count) * 12ULL;
        if (entries_off + table_bytes + 4ULL > tiff_bytes.size()) {
            return true;
        }
        if (!charge_decode_work(options.limits, status_out, 2U + table_bytes,
                                ifd_off)) {
            return true;
        }
        OlympusOffsetSet seen_offsets;
        if (!seen_offsets.initialize(entry_count, options.limits, status_out,
                                     ifd_off)) {
            return true;
        }

        const std::string_view vendor_prefix = options.tokens.ifd_prefix;
        for (uint32_t i = 0; i < entry_count; ++i) {
            const uint64_t eoff = entries_off + uint64_t(i) * 12ULL;

            uint16_t tag            = 0;
            uint16_t type           = 0;
            uint32_t count32        = 0;
            uint32_t value_or_off32 = 0;
            if (!read_tiff_u16(parent_cfg, tiff_bytes, eoff + 0, &tag)
                || !read_tiff_u16(parent_cfg, tiff_bytes, eoff + 2, &type)
                || !read_tiff_u32(parent_cfg, tiff_bytes, eoff + 4, &count32)
                || !read_tiff_u32(parent_cfg, tiff_bytes, eoff + 8,
                                  &value_or_off32)) {
                break;
            }

            const std::string_view table = olympus_main_subifd_table(tag);
            if (table.empty()) {
                continue;
            }

            uint64_t sub_ifd_off = UINT64_MAX;
            if ((type == 4 || type == 13) && count32 == 1U) {
                // New-style sub-IFD pointer written as a standard TIFF offset.
                sub_ifd_off = value_or_off32;
            } else {
                const uint64_t unit = tiff_type_size(type);
                if (unit == 0) {
                    continue;
                }
                const uint64_t count = count32;
                if (count > (UINT64_MAX / unit)) {
                    continue;
                }
                const uint64_t value_bytes = count * unit;
                if (value_bytes <= 4) {
                    continue;
                }
                if (value_bytes > options.limits.max_value_bytes) {
                    mark_part_skipped(status_out,
                                      ExifLimitReason::ValueCountTooLarge);
                    return true;
                }
                sub_ifd_off = value_or_off32;
            }

            if (sub_ifd_off == UINT64_MAX || sub_ifd_off >= tiff_bytes.size()) {
                continue;
            }
            bool inserted = false;
            if (!seen_offsets.insert(sub_ifd_off, options.limits, status_out,
                                     &inserted)) {
                update_status(status_out, ExifDecodeStatus::LimitExceeded);
                return true;
            }
            if (!inserted) {
                continue;
            }

            char ifd_buf[96];
            const std::string_view ifd_token
                = make_mk_subtable_ifd_token(vendor_prefix, table, 0,
                                             std::span<char>(ifd_buf));
            if (ifd_token.empty()) {
                continue;
            }

            olympus_decode_ifd(parent_cfg, tiff_bytes, sub_ifd_off, ifd_token,
                               store, options, status_out);
            if (olympus_limit_reached(status_out)) {
                return true;
            }
            if (table == "camerasettings") {
                olympus_decode_camerasettings_nested(parent_cfg, tiff_bytes,
                                                     sub_ifd_off, vendor_prefix,
                                                     store, options,
                                                     status_out);
            }
        }
        return true;
    }

    // Older Olympus/Epson MakerNotes start with:
    //   "OLYMP\0" or "EPSON\0" or "CAMER\0" + u16(version) + classic IFD at +8
    // where value offsets are relative to the outer EXIF/TIFF header (not the
    // MakerNote start).
    if (match_bytes(mn_decl, 0, "OLYMP\0", 6)
        || match_bytes(mn_decl, 0, "EPSON\0", 6)
        || match_bytes(mn_decl, 0, "MINOL\0", 6)
        || match_bytes(mn_decl, 0, "CAMER\0", 6)) {
        const uint64_t main_ifd_off = maker_note_off + 8ULL;
        if (!looks_like_classic_ifd(parent_cfg, tiff_bytes, main_ifd_off,
                                    options.limits)) {
            return false;
        }

        olympus_decode_ifd(parent_cfg, tiff_bytes, main_ifd_off, mk_ifd0, store,
                           options, status_out);

        uint16_t entry_count = 0;
        if (!read_tiff_u16(parent_cfg, tiff_bytes, main_ifd_off, &entry_count)) {
            return true;
        }
        if (entry_count > options.limits.max_entries_per_ifd) {
            mark_part_skipped(status_out, ExifLimitReason::MaxEntriesPerIfd);
            return true;
        }
        const uint64_t table_bytes = uint64_t(entry_count) * 12U;
        if (!charge_decode_work(options.limits, status_out, table_bytes,
                                main_ifd_off)) {
            return true;
        }
        OlympusOffsetSet seen_offsets;
        if (!seen_offsets.initialize(entry_count, options.limits, status_out,
                                     main_ifd_off)) {
            return true;
        }

        const std::string_view vendor_prefix = options.tokens.ifd_prefix;
        uint32_t idx_fetags                  = 0;

        const uint64_t entries_off = main_ifd_off + 2;
        for (uint32_t i = 0; i < entry_count; ++i) {
            const uint64_t eoff = entries_off + uint64_t(i) * 12ULL;

            uint16_t tag            = 0;
            uint16_t type           = 0;
            uint32_t count32        = 0;
            uint32_t value_or_off32 = 0;
            if (!read_tiff_u16(parent_cfg, tiff_bytes, eoff + 0, &tag)
                || !read_tiff_u16(parent_cfg, tiff_bytes, eoff + 2, &type)
                || !read_tiff_u32(parent_cfg, tiff_bytes, eoff + 4, &count32)
                || !read_tiff_u32(parent_cfg, tiff_bytes, eoff + 8,
                                  &value_or_off32)) {
                break;
            }

            const std::string_view table = olympus_main_subifd_table(tag);
            if (table.empty()) {
                continue;
            }

            uint64_t sub_ifd_off = UINT64_MAX;
            if ((type == 4 || type == 13) && count32 == 1U) {
                sub_ifd_off = value_or_off32;
            } else {
                const uint64_t unit = tiff_type_size(type);
                if (unit == 0) {
                    continue;
                }
                const uint64_t count = count32;
                if (count > (UINT64_MAX / unit)) {
                    continue;
                }
                const uint64_t value_bytes = count * unit;
                if (value_bytes <= 4) {
                    continue;
                }
                if (value_bytes > options.limits.max_value_bytes) {
                    mark_part_skipped(status_out,
                                      ExifLimitReason::ValueCountTooLarge);
                    return true;
                }
                sub_ifd_off = value_or_off32;
            }

            if (sub_ifd_off == UINT64_MAX || sub_ifd_off >= tiff_bytes.size()) {
                continue;
            }
            bool inserted = false;
            if (!seen_offsets.insert(sub_ifd_off, options.limits, status_out,
                                     &inserted)) {
                update_status(status_out, ExifDecodeStatus::LimitExceeded);
                return true;
            }
            if (!inserted) {
                continue;
            }

            char ifd_buf[96];
            const uint32_t sub_idx = (table == "fetags") ? idx_fetags++ : 0;
            const std::string_view sub_ifd_token
                = make_mk_subtable_ifd_token(vendor_prefix, table, sub_idx,
                                             std::span<char>(ifd_buf));
            if (sub_ifd_token.empty()) {
                continue;
            }

            olympus_decode_ifd(parent_cfg, tiff_bytes, sub_ifd_off,
                               sub_ifd_token, store, options, status_out);
            if (olympus_limit_reached(status_out)) {
                return true;
            }
            if (table == "camerasettings") {
                olympus_decode_camerasettings_nested(parent_cfg, tiff_bytes,
                                                     sub_ifd_off, vendor_prefix,
                                                     store, options,
                                                     status_out);
                if (olympus_limit_reached(status_out)) {
                    return true;
                }
            }
        }

        return true;
    }

    // Newer Olympus MakerNotes start with:
    //   "OLYMPUS\0" + byte order marker + u16(magic?) + classic IFD at +12
    // where sub-IFD offsets (type=IFD) are relative to the MakerNote start.
    if (!match_bytes(mn_decl, 0, "OLYMPUS\0", 8)) {
        return false;
    }
    if (mn_decl.size() < 16) {
        return false;
    }

    const uint8_t b0 = u8(mn_decl[8]);
    const uint8_t b1 = u8(mn_decl[9]);
    TiffConfig cfg;
    if (b0 == 'I' && b1 == 'I') {
        cfg.le = true;
    } else if (b0 == 'M' && b1 == 'M') {
        cfg.le = false;
    } else {
        return false;
    }
    cfg.bigtiff = false;

    const uint64_t main_ifd_off = 12;
    if (!looks_like_classic_ifd(cfg, mn, main_ifd_off, options.limits)) {
        return false;
    }

    olympus_decode_ifd(cfg, mn, main_ifd_off, mk_ifd0, store, options,
                       status_out);

    uint16_t entry_count = 0;
    if (!read_tiff_u16(cfg, mn, main_ifd_off, &entry_count)) {
        return true;
    }
    if (entry_count > options.limits.max_entries_per_ifd) {
        mark_part_skipped(status_out, ExifLimitReason::MaxEntriesPerIfd);
        return true;
    }
    const uint64_t table_bytes = uint64_t(entry_count) * 12U;
    if (!charge_decode_work(options.limits, status_out, 2U + table_bytes,
                            main_ifd_off)) {
        return true;
    }
    OlympusOffsetSet seen_offsets;
    if (!seen_offsets.initialize(entry_count, options.limits, status_out,
                                 main_ifd_off)) {
        return true;
    }

    const std::string_view vendor_prefix = options.tokens.ifd_prefix;
    uint32_t idx_fetags                  = 0;

    // Decode known Olympus sub-IFDs.
    const uint64_t entries_off = main_ifd_off + 2;
    for (uint32_t i = 0; i < entry_count; ++i) {
        const uint64_t eoff = entries_off + uint64_t(i) * 12ULL;

        uint16_t tag            = 0;
        uint16_t type           = 0;
        uint32_t count          = 0;
        uint32_t value_or_off32 = 0;
        if (!read_tiff_u16(cfg, mn, eoff + 0, &tag)
            || !read_tiff_u16(cfg, mn, eoff + 2, &type)
            || !read_tiff_u32(cfg, mn, eoff + 4, &count)
            || !read_tiff_u32(cfg, mn, eoff + 8, &value_or_off32)) {
            break;
        }

        const std::string_view table = olympus_main_subifd_table(tag);
        if (table.empty()) {
            continue;
        }

        uint64_t sub_ifd_off = UINT64_MAX;
        if ((type == 4 || type == 13) && count == 1U) {
            sub_ifd_off = value_or_off32;
        } else {
            const uint64_t unit = tiff_type_size(type);
            if (unit == 0) {
                continue;
            }
            const uint64_t value_bytes = uint64_t(count) * unit;
            if (value_bytes <= 4) {
                continue;
            }
            sub_ifd_off = value_or_off32;
        }
        if (sub_ifd_off >= mn.size()) {
            continue;
        }
        bool inserted = false;
        if (!seen_offsets.insert(sub_ifd_off, options.limits, status_out,
                                 &inserted)) {
            update_status(status_out, ExifDecodeStatus::LimitExceeded);
            return true;
        }
        if (!inserted) {
            continue;
        }

        char ifd_buf[96];
        const uint32_t sub_idx = (table == "fetags") ? idx_fetags++ : 0;
        const std::string_view sub_ifd_token
            = make_mk_subtable_ifd_token(vendor_prefix, table, sub_idx,
                                         std::span<char>(ifd_buf));
        if (sub_ifd_token.empty()) {
            continue;
        }

        olympus_decode_ifd(cfg, mn, sub_ifd_off, sub_ifd_token, store, options,
                           status_out);
        if (olympus_limit_reached(status_out)) {
            return true;
        }

        // Camerasettings commonly contains nested IFD offsets (AFTargetInfo,
        // SubjectDetectInfo).
        if (table == "camerasettings") {
            olympus_decode_camerasettings_nested(cfg, mn, sub_ifd_off,
                                                 vendor_prefix, store, options,
                                                 status_out);
            if (olympus_limit_reached(status_out)) {
                return true;
            }
        }
    }

    return true;
}


bool
decode_olympus_makernote_from_source(SourceTiffReader* source,
                                     const TiffConfig& parent_cfg,
                                     uint64_t maker_note_off,
                                     std::span<const std::byte> maker_note,
                                     std::string_view mk_ifd0, MetaStore& store,
                                     const ExifDecodeOptions& options,
                                     ExifDecodeResult* status_out) noexcept
{
    ExifDecodeResult local_result;
    if (!status_out) {
        status_out = &local_result;
    }
    if (!source || mk_ifd0.empty() || maker_note.size() < 10U) {
        return false;
    }

    if ((maker_note.size() >= 16U
         && match_bytes(maker_note, 0U, "OM SYSTEM", 9U))
        || (maker_note.size() >= 16U
            && match_bytes(maker_note, 0U, "OLYMPUS\0", 8U))) {
        return decode_olympus_makernote(parent_cfg, maker_note, 0U,
                                        maker_note.size(), mk_ifd0, store,
                                        options, status_out);
    }

    if (!match_bytes(maker_note, 0U, "OLYMP\0", 6U)
        && !match_bytes(maker_note, 0U, "EPSON\0", 6U)
        && !match_bytes(maker_note, 0U, "MINOL\0", 6U)
        && !match_bytes(maker_note, 0U, "CAMER\0", 6U)) {
        return false;
    }
    if (maker_note_off > UINT64_MAX - 8ULL) {
        update_status(status_out, ExifDecodeStatus::Malformed);
        return false;
    }

    const uint64_t main_ifd_off = maker_note_off + 8ULL;
    const OffsetPolicy offsets;
    if (!decode_classic_ifd_from_source(source, parent_cfg, main_ifd_off,
                                        offsets, mk_ifd0, store, options,
                                        status_out, EntryFlags::None)) {
        return false;
    }
    if (olympus_limit_reached(status_out)) {
        return true;
    }
    olympus_decode_source_subifds(source, parent_cfg, main_ifd_off,
                                  options.tokens.ifd_prefix, store, options,
                                  status_out);
    return true;
}

}  // namespace openmeta::exif_internal
