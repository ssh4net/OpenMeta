// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "openmeta/exif_tiff_decode.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace openmeta {

// Internal-only (non-installed) types for EXIF/TIFF decoding internals.
// This header is used to split vendor MakerNote decoders into separate
// translation units without exposing these helpers as part of the public API.

struct TiffConfig final {
    bool le      = true;
    bool bigtiff = false;
};

struct ClassicIfdCandidate final {
    uint64_t offset        = 0;
    bool le                = true;
    uint16_t entry_count   = 0;
    uint32_t valid_entries = 0;
};

namespace exif_internal {

    inline constexpr uint64_t kDefaultMaxTotalDecodeWorkBytes = 256ULL * 1024ULL
                                                                * 1024ULL;

    // CR3's CMT2 and CMT4 records are separate native TIFF roots for the
    // standard Exif and GPS directories. Other CMT records retain the default
    // root naming policy.
    ExifDecodeResult
    decode_cr3_cmt_tiff(std::span<const std::byte> tiff_bytes, uint32_t cmt_id,
                        MetaStore& store, std::span<ExifIfdRef> out_ifds,
                        const ExifDecodeOptions& options) noexcept;
    ExifRandomAccessDecodeResult decode_cr3_cmt_tiff_random_access(
        const RandomAccessSourceRange& tiff, uint32_t cmt_id, MetaStore& store,
        std::span<ExifIfdRef> out_ifds, const ExifRandomAccessScratch& scratch,
        const ExifDecodeOptions& options,
        const RandomAccessReadLimits& read_limits) noexcept;

    // All public references share a single output array, including CR3
    // blocks and embedded images. Size queries still count every slot needed.
    inline void merge_ifd_counts(ExifDecodeResult& total,
                                 const ExifDecodeResult& part,
                                 size_t capacity) noexcept
    {
        const uint64_t needed = uint64_t(total.ifds_needed) + part.ifds_needed;
        total.ifds_needed = needed > UINT32_MAX ? UINT32_MAX
                                               : static_cast<uint32_t>(needed);
        const uint64_t written = uint64_t(total.ifds_written) + part.ifds_written;
        const uint64_t bounded = written < capacity ? written : capacity;
        total.ifds_written = bounded > UINT32_MAX
                                 ? UINT32_MAX
                                 : static_cast<uint32_t>(bounded);
    }

    inline bool charge_decode_work(const ExifDecodeLimits& limits,
                                   ExifDecodeResult* result, uint64_t bytes,
                                   uint64_t ifd_offset = 0U,
                                   uint16_t tag        = 0U) noexcept
    {
        if (!result) {
            return true;
        }
        if (result->status == ExifDecodeStatus::LimitExceeded) {
            return false;
        }
        const uint64_t maximum = limits.max_total_decode_work_bytes == 0U
                                     ? kDefaultMaxTotalDecodeWorkBytes
                                     : limits.max_total_decode_work_bytes;
        if (result->decode_work_bytes > maximum
            || bytes > maximum - result->decode_work_bytes) {
            result->status           = ExifDecodeStatus::LimitExceeded;
            result->limit_reason     = ExifLimitReason::MaxTotalDecodeWorkBytes;
            result->limit_ifd_offset = ifd_offset;
            result->limit_tag        = tag;
            return false;
        }
        result->decode_work_bytes += bytes;
        return true;
    }

    // Records the first directory, table or value that was left out because it
    // is larger than one part may be. LimitExceeded ends the whole read, so
    // these limits leave the status alone and decoding goes on after the part.
    inline void mark_part_skipped(ExifDecodeResult* result,
                                  ExifLimitReason reason,
                                  uint64_t ifd_offset = 0U,
                                  uint16_t tag        = 0x927CU) noexcept
    {
        if (!result || result->limit_reason != ExifLimitReason::None) {
            return;
        }
        result->limit_reason     = reason;
        result->limit_ifd_offset = ifd_offset;
        result->limit_tag        = tag;
    }

    constexpr uint8_t u8(std::byte b) noexcept
    {
        return static_cast<uint8_t>(b);
    }

    struct ClassicIfdEntry final {
        uint16_t tag            = 0;
        uint16_t type           = 0;
        uint32_t count32        = 0;
        uint32_t value_or_off32 = 0;
    };

    // A value table cannot occupy the count, entries, or next-IFD pointer of
    // its own directory. Subtraction avoids overflowing either interval end.
    constexpr bool canon_value_overlaps_ifd(uint64_t value_off,
                                            uint64_t value_bytes,
                                            uint64_t maker_note_off,
                                            uint64_t ifd_bytes) noexcept
    {
        return value_bytes != 0U && ifd_bytes != 0U
               && (value_off >= maker_note_off
                       ? value_off - maker_note_off < ifd_bytes
                       : maker_note_off - value_off < value_bytes);
    }

    // Select the byte order from the directory extent before applying the
    // caller's entry limit. Both the span and positional readers use this.
    bool select_canon_makernote_directory(
        const TiffConfig& outer_cfg, std::span<const std::byte> count_header,
        uint64_t maker_note_bytes, uint64_t available_tiff_bytes,
        TiffConfig* selected_cfg, uint16_t* selected_entry_count,
        uint64_t* selected_ifd_bytes) noexcept;

    bool canon_recover_ifd_extent(const TiffConfig& cfg,
                                  std::span<const std::byte> maker_note,
                                  uint64_t maker_note_off,
                                  uint16_t declared_count,
                                  uint16_t* effective_count,
                                  uint64_t* ifd_bytes) noexcept;

    struct OffsetPolicy final {
        // For classic TIFF IFD entries, out-of-line values use an offset field
        // that is interpreted relative to a base. Most TIFF/EXIF uses base=0
        // (offsets are relative to the start of the TIFF byte stream).
        uint64_t out_of_line_base = 0;

        // Some vendor MakerNotes use a signed origin for offsets (ie, base may
        // be negative). When enabled, out-of-line offsets are resolved using
        // `out_of_line_base_i64` + off32 with overflow and negative checks.
        bool out_of_line_base_is_signed = false;
        // A null Canon table must survive a negative relocation base.
        // A proven OffsetSchema origin can still give offset zero a value.
        bool canon_zero_table_is_null   = false;
        int64_t out_of_line_base_i64    = 0;

        // Optional structural bytes that must not be decoded as a value.
        // Canon uses this for its own IFD; zero size preserves other layouts.
        uint64_t out_of_line_excluded_begin = 0U;
        uint64_t out_of_line_excluded_size  = 0U;
    };

    struct MakerNoteLayout final {
        TiffConfig cfg;
        std::span<const std::byte> bytes;
        OffsetPolicy offsets;
    };

    // Some private directories extend beyond the declared note.
    // Record positions relative to the outer TIFF, including values that
    // use a nested TIFF header as their base. They never authorize a read.
    inline void record_private_value_location(Entry& entry, uint64_t record,
                                              uint64_t offset, uint64_t bytes,
                                              const TiffConfig& cfg,
                                              uint64_t base = 0U) noexcept
    {
        constexpr uint32_t limit = UINT16_MAX - 8U;
        // The TIFF header occupies the first eight bytes of the outer
        // stream. A nested directory's first record can be at local +2.
        if (cfg.bigtiff || base > limit - 12U || record > limit - base - 12U
            || base + record < 8U || offset > limit - base || base + offset < 8U
            || bytes > limit - base - offset || bytes == 0U)
            return;
        entry.maker_note_record        = static_cast<uint16_t>(base + record);
        entry.origin.maker_note_offset = static_cast<uint16_t>(base + offset);
        if (!cfg.le)
            entry.flags |= EntryFlags::ValueBigEndian;
    }

    struct ClassicIfdValueRef final {
        uint64_t value_off   = 0;
        uint64_t value_bytes = 0;
        bool inline_value    = false;
    };

    // Allocation-free reader used by nested TIFF/MakerNote decoders. Offsets
    // are always relative to range, not to the current cache window.
    struct SourceTiffReader final {
        const RandomAccessSourceRange* range = nullptr;
        RandomAccessReadWindow window;
        std::span<std::byte> value_scratch;
        // Bytes of the caller's value scratch retained by outer decoders.
        uint64_t value_scratch_reserved = 0U;
        RandomAccessReadLimits limits;
        ExifDecodeLimits decode_limits;
        RandomAccessReadWindowOptions window_options;
        ExifRandomAccessDecodeResult* result = nullptr;
        // Entry offset separating the current top-level TIFF's metadata from
        // earlier MetaStore content. Private readers leave this invalid.
        size_t decode_entry_start = static_cast<size_t>(-1);
        // Private directories share the outer max_ifds budget but do not emit
        // public ExifIfdRef slots counted by ifds_needed/ifds_written.
        uint32_t private_ifds_visited = 0U;
    };

    void record_source_value_scratch_needed(SourceTiffReader* source,
                                            uint64_t size) noexcept;

    enum class SourceIfdValueExpansionStatus : uint8_t {
        NotApplicable,
        Expanded,
        Incomplete,
    };

    struct ExifContext;

    struct SourceTiffMetadataSpan final {
        // Both coordinates are relative to SourceTiffReader::range. A value
        // hook may borrow/read only within this caller-declared metadata span.
        uint64_t offset = 0U;
        uint64_t size   = 0U;
    };

    enum class CanonAfInfo2ModelClass : uint8_t {
        Unknown,
        Eos,
        KnownNonEos,
    };

    CanonAfInfo2ModelClass classify_canon_afinfo2_model(
        const MetaStore& store, std::span<const Entry> model_evidence) noexcept;

    struct SourceIfdValueContext final {
        SourceTiffReader* source = nullptr;
        uint64_t value_offset    = 0U;
        std::span<const int64_t> alternate_value_bases;
        SourceTiffMetadataSpan bounded_metadata_span;
        CanonAfInfo2ModelClass canon_afinfo2_model
            = CanonAfInfo2ModelClass::Unknown;
        bool canon_afinfo3_present       = false;
        bool canon_afinfo3_context_known = false;
        SourceTiffMetadataSpan excluded_value_span;
        ExifContext* exif_context = nullptr;
    };

    using SourceIfdValueExpansionHook = SourceIfdValueExpansionStatus (*)(
        const TiffConfig& cfg, const ClassicIfdEntry& entry, bool have_value,
        std::span<const std::byte> value, std::string_view ifd_name,
        MetaStore& store, const ExifDecodeOptions& options,
        ExifDecodeResult* status_out,
        const SourceIfdValueContext& context) noexcept;

    struct ExifContext final {
        explicit ExifContext(const MetaStore& store) noexcept;

        bool find_first_value(std::string_view ifd, uint16_t tag,
                              MetaValue* out) noexcept;
        bool find_first_text(std::string_view ifd, uint16_t tag,
                             std::string_view* out) noexcept;
        bool find_first_ascii(std::string_view ifd, uint16_t tag,
                              std::string_view* out) noexcept;
        bool begin_canon_afinfo2_fallback_scan() noexcept;
        bool find_first_u32(std::string_view ifd, uint16_t tag,
                            uint32_t* out) noexcept;
        bool find_first_i32(std::string_view ifd, uint16_t tag,
                            int32_t* out) noexcept;

    private:
        struct Slot final {
            char ifd[96] {};
            uint16_t tag  = 0;
            EntryId entry      = kInvalidEntryId;
            size_t entry_count = 0U;
            uint8_t ifd_size   = 0U;
            bool valid         = false;
        };

        struct AsciiSlot final {
            char ifd[16] {};
            uint16_t tag = 0U;
            ByteSpan value_span;
            uint32_t value_length = 0U;
            size_t entry_count    = 0U;
            uint8_t ifd_size      = 0U;
            bool found            = false;
            bool valid            = false;
        };

        const MetaStore* store_ = nullptr;
        Slot slots_[32] {};
        uint32_t next_ = 0;
        AsciiSlot ascii_slots_[8] {};
        uint32_t next_ascii_                 = 0U;
        bool canon_afinfo2_fallback_scanned_ = false;

        bool find_first_entry(std::string_view ifd, uint16_t tag,
                              EntryId* out) noexcept;
        void cache_result(std::string_view ifd, uint16_t tag,
                          EntryId entry) noexcept;
    };

    bool read_classic_ifd_entry(const TiffConfig& cfg,
                                std::span<const std::byte> bytes,
                                uint64_t entry_off,
                                ClassicIfdEntry* out) noexcept;

    bool classic_ifd_entry_value_bytes(const ClassicIfdEntry& e,
                                       uint64_t* out) noexcept;

    bool resolve_classic_ifd_value_ref(const MakerNoteLayout& layout,
                                       uint64_t entry_off,
                                       const ClassicIfdEntry& e,
                                       ClassicIfdValueRef* out,
                                       ExifDecodeResult* status_out) noexcept;

    bool resolve_classic_ifd_value_ref(const OffsetPolicy& offsets,
                                       uint64_t entry_off,
                                       const ClassicIfdEntry& e,
                                       ClassicIfdValueRef* out,
                                       ExifDecodeResult* status_out) noexcept;

    bool source_tiff_view(SourceTiffReader* source, uint64_t offset,
                          uint64_t size,
                          std::span<const std::byte>* out) noexcept;

    bool source_tiff_value(SourceTiffReader* source, uint64_t offset,
                           uint64_t size,
                           std::span<const std::byte>* out) noexcept;
    bool source_tiff_value_unaccounted(SourceTiffReader* source,
                                       uint64_t offset, uint64_t size,
                                       std::span<const std::byte>* out) noexcept;

    bool source_tiff_contains(const SourceTiffReader& source, uint64_t offset,
                              uint64_t size) noexcept;

    bool decode_classic_ifd_from_source(
        SourceTiffReader* source, const TiffConfig& cfg, uint64_t ifd_off,
        const OffsetPolicy& offsets, std::string_view ifd_name,
        MetaStore& store, const ExifDecodeOptions& options,
        ExifDecodeResult* status_out, EntryFlags extra_flags,
        bool allow_missing_next_ifd_pointer            = false,
        uint16_t forced_entry_count                    = 0U,
        const TiffConfig* out_of_line_value_cfg        = nullptr,
        bool mark_contextual_names                     = true,
        bool allow_zero_count_unknown_type             = false,
        SourceIfdValueExpansionHook value_hook         = nullptr,
        std::span<const int64_t> alternate_value_bases = {},
        SourceTiffMetadataSpan bounded_metadata_span   = {},
        CanonAfInfo2ModelClass canon_afinfo2_model
        = CanonAfInfo2ModelClass::Unknown,
        bool canon_afinfo3_present       = false,
        bool canon_afinfo3_context_known = false) noexcept;

    // Low-level helpers (implemented in exif_tiff_decode.cc).
    bool match_bytes(std::span<const std::byte> bytes, uint64_t offset,
                     const char* magic, uint32_t magic_len) noexcept;

    bool read_u16be(std::span<const std::byte> bytes, uint64_t offset,
                    uint16_t* out) noexcept;
    bool read_u16le(std::span<const std::byte> bytes, uint64_t offset,
                    uint16_t* out) noexcept;
    bool read_u32be(std::span<const std::byte> bytes, uint64_t offset,
                    uint32_t* out) noexcept;
    bool read_u32le(std::span<const std::byte> bytes, uint64_t offset,
                    uint32_t* out) noexcept;

    bool read_tiff_u16(const TiffConfig& cfg, std::span<const std::byte> bytes,
                       uint64_t offset, uint16_t* out) noexcept;
    bool read_tiff_u32(const TiffConfig& cfg, std::span<const std::byte> bytes,
                       uint64_t offset, uint32_t* out) noexcept;

    bool read_u16_endian(bool le, std::span<const std::byte> bytes,
                         uint64_t offset, uint16_t* out) noexcept;
    bool read_i16_endian(bool le, std::span<const std::byte> bytes,
                         uint64_t offset, int16_t* out) noexcept;

    std::string_view
    make_mk_subtable_ifd_token(std::string_view vendor_prefix,
                               std::string_view subtable, uint32_t index,
                               std::span<char> scratch) noexcept;

    inline std::string_view arena_string(const ByteArena& arena,
                                         ByteSpan span) noexcept
    {
        const std::span<const std::byte> bytes = arena.span(span);
        return std::string_view(reinterpret_cast<const char*>(bytes.data()),
                                bytes.size());
    }

    MetaValue make_fixed_ascii_text(ByteArena& arena,
                                    std::span<const std::byte> raw) noexcept;

    void emit_bin_dir_entries(std::string_view ifd_name, MetaStore& store,
                              std::span<const uint16_t> tags,
                              std::span<const MetaValue> values,
                              const ExifDecodeLimits& limits,
                              ExifDecodeResult* status_out,
                              std::span<const Origin> owners = {}) noexcept;

    uint64_t tiff_type_size(uint16_t type) noexcept;

    void update_status(ExifDecodeResult* out, ExifDecodeStatus status) noexcept;

    // A hard stop may leave a partially decoded value. Never publish it or
    // count it. Flagged entries from a local skip are still useful.
    bool add_makernote_entry(MetaStore& store, const Entry& entry,
                             ExifDecodeResult* result) noexcept;

    MetaValue decode_tiff_value(const TiffConfig& cfg,
                                std::span<const std::byte> bytes, uint16_t type,
                                uint64_t count, uint64_t value_off,
                                uint64_t value_bytes, ByteArena& arena,
                                const ExifDecodeLimits& limits,
                                ExifDecodeResult* result) noexcept;
    MetaValue decode_tiff_value_unaccounted(
        const TiffConfig& cfg, std::span<const std::byte> bytes, uint16_t type,
        uint64_t count, uint64_t value_off, uint64_t value_bytes,
        ByteArena& arena, const ExifDecodeLimits& limits,
        ExifDecodeResult* result) noexcept;

    bool score_classic_ifd_candidate(const TiffConfig& cfg,
                                     std::span<const std::byte> bytes,
                                     uint64_t ifd_off,
                                     const ExifDecodeLimits& limits,
                                     ClassicIfdCandidate* out) noexcept;

    bool find_best_classic_ifd_candidate(std::span<const std::byte> bytes,
                                         uint64_t scan_bytes,
                                         const ExifDecodeLimits& limits,
                                         ClassicIfdCandidate* out) noexcept;

    bool looks_like_classic_ifd(const TiffConfig& cfg,
                                std::span<const std::byte> bytes,
                                uint64_t ifd_off,
                                const ExifDecodeLimits& limits) noexcept;

    void decode_classic_ifd_no_header(
        const TiffConfig& cfg, std::span<const std::byte> bytes,
        uint64_t ifd_off, std::string_view ifd_name, MetaStore& store,
        const ExifDecodeOptions& options, ExifDecodeResult* status_out,
        EntryFlags extra_flags, uint64_t layout_base = 0U) noexcept;

    // Vendor MakerNote entry points (implemented in their own .cc files).
    bool decode_olympus_makernote(const TiffConfig& parent_cfg,
                                  std::span<const std::byte> tiff_bytes,
                                  uint64_t maker_note_off,
                                  uint64_t maker_note_bytes,
                                  std::string_view mk_ifd0, MetaStore& store,
                                  const ExifDecodeOptions& options,
                                  ExifDecodeResult* status_out) noexcept;

    bool decode_olympus_makernote_from_source(
        SourceTiffReader* source, const TiffConfig& parent_cfg,
        uint64_t maker_note_off, std::span<const std::byte> maker_note,
        std::string_view mk_ifd0, MetaStore& store,
        const ExifDecodeOptions& options,
        ExifDecodeResult* status_out) noexcept;

    // Supply containing_tiff/source only for ordinary MakerNote tag 0x927c.
    bool decode_pentax_makernote(std::span<const std::byte> maker_note_bytes,
                                 std::string_view mk_ifd0, MetaStore& store,
                                 const ExifDecodeOptions& options,
                                 ExifDecodeResult* status_out,
                                 std::span<const std::byte> containing_tiff = {},
                                 uint64_t maker_note_off  = 0U,
                                 SourceTiffReader* source = nullptr) noexcept;

    bool decode_casio_makernote(const TiffConfig& parent_cfg,
                                std::span<const std::byte> tiff_bytes,
                                uint64_t maker_note_off,
                                uint64_t maker_note_bytes,
                                std::string_view mk_ifd0, MetaStore& store,
                                const ExifDecodeOptions& options,
                                ExifDecodeResult* status_out) noexcept;

    bool decode_casio_makernote_from_source(
        SourceTiffReader* source, const TiffConfig& parent_cfg,
        uint64_t maker_note_off, std::span<const std::byte> maker_note,
        std::string_view mk_ifd0, MetaStore& store,
        const ExifDecodeOptions& options,
        ExifDecodeResult* status_out) noexcept;

    bool decode_casio_qvci(std::span<const std::byte> qvci_bytes,
                           std::string_view mk_ifd0, MetaStore& store,
                           const ExifDecodeLimits& limits,
                           ExifDecodeResult* status_out) noexcept;

    bool decode_flir_fff(std::span<const std::byte> fff_bytes, MetaStore& store,
                         const ExifDecodeLimits& limits,
                         ExifDecodeResult* status_out) noexcept;

    void decode_canon_ciff_binary_table(
        std::span<const std::byte> raw, bool le, uint16_t source_tag,
        uint32_t index, std::string_view model, MetaStore& store,
        const ExifDecodeLimits& limits, ExifDecodeResult* result) noexcept;

    SourceIfdValueExpansionStatus decode_canon_makernote_value(
        const TiffConfig& cfg, const ClassicIfdEntry& entry, bool have_value,
        std::span<const std::byte> value, std::string_view ifd_name,
        MetaStore& store, const ExifDecodeOptions& options,
        ExifDecodeResult* status_out,
        const SourceIfdValueContext& context) noexcept;

    struct CanonMakerNoteResiduals final {
        uint32_t paths_skipped = 0U;
        uint64_t first_offset = 0U;
        uint16_t first_tag = 0U;
        bool location_known = false;
    };

    bool decode_canon_makernote(
        const TiffConfig& parent_cfg, std::span<const std::byte> tiff_bytes,
        uint64_t maker_note_off, uint64_t maker_note_bytes,
        std::string_view mk_ifd0, MetaStore& store,
        const ExifDecodeOptions& options, ExifDecodeResult* status_out,
        CanonMakerNoteResiduals* residuals   = nullptr,
        CanonAfInfo2ModelClass afinfo2_model = CanonAfInfo2ModelClass::Unknown,
        const int64_t* selected_value_base   = nullptr) noexcept;

    ExifDecodeResult
    decode_canon_cr3_tiff(std::span<const std::byte> bytes, MetaStore& store,
                          std::span<ExifIfdRef> out_ifds,
                          const ExifDecodeOptions& options,
                          CanonMakerNoteResiduals* residuals = nullptr,
                          CanonAfInfo2ModelClass afinfo2_model
                          = CanonAfInfo2ModelClass::Unknown) noexcept;

    bool decode_fuji_makernote(std::span<const std::byte> tiff_bytes,
                               uint64_t maker_note_off,
                               uint64_t maker_note_bytes,
                               std::string_view mk_ifd0, MetaStore& store,
                               const ExifDecodeOptions& options,
                               ExifDecodeResult* status_out) noexcept;

    bool decode_fuji_makernote_from_source(
        SourceTiffReader* source, uint64_t maker_note_off,
        std::span<const std::byte> maker_note, std::string_view mk_ifd0,
        MetaStore& store, const ExifDecodeOptions& options,
        ExifDecodeResult* status_out) noexcept;

    bool decode_sony_makernote(const TiffConfig& parent_cfg,
                               std::span<const std::byte> tiff_bytes,
                               uint64_t maker_note_off,
                               uint64_t maker_note_bytes,
                               std::string_view mk_ifd0, MetaStore& store,
                               const ExifDecodeOptions& options,
                               ExifDecodeResult* status_out) noexcept;

    bool decode_panasonic_makernote(const TiffConfig& parent_cfg,
                                    std::span<const std::byte> tiff_bytes,
                                    uint64_t maker_note_off,
                                    uint64_t maker_note_bytes,
                                    std::string_view mk_ifd0, MetaStore& store,
                                    const ExifDecodeOptions& options,
                                    ExifDecodeResult* status_out) noexcept;

    bool decode_panasonic_makernote_from_source(
        SourceTiffReader* source, const TiffConfig& parent_cfg,
        uint64_t maker_note_off, std::span<const std::byte> maker_note,
        std::string_view mk_ifd0, MetaStore& store,
        const ExifDecodeOptions& options,
        ExifDecodeResult* status_out) noexcept;

    void decode_kodak_ifd_processing(const TiffConfig& cfg, MetaStore& store,
                                      const ExifDecodeOptions& options,
                                      ExifDecodeResult* result) noexcept;

    bool decode_kodak_makernote(const TiffConfig& parent_cfg,
                                std::span<const std::byte> tiff_bytes,
                                uint64_t maker_note_off,
                                uint64_t maker_note_bytes,
                                std::string_view mk_ifd0, MetaStore& store,
                                const ExifDecodeOptions& options,
                                ExifDecodeResult* status_out) noexcept;

    bool decode_kodak_makernote_from_source(
        SourceTiffReader* source, const TiffConfig& parent_cfg,
        uint64_t maker_note_off, std::span<const std::byte> maker_note,
        std::string_view mk_ifd0, MetaStore& store,
        const ExifDecodeOptions& options,
        ExifDecodeResult* status_out) noexcept;

    bool decode_flir_makernote(const TiffConfig& parent_cfg,
                               std::span<const std::byte> tiff_bytes,
                               uint64_t maker_note_off,
                               uint64_t maker_note_bytes,
                               std::string_view mk_ifd0, MetaStore& store,
                               const ExifDecodeOptions& options,
                               ExifDecodeResult* status_out) noexcept;

    bool decode_flir_makernote_from_source(
        SourceTiffReader* source, const TiffConfig& parent_cfg,
        uint64_t maker_note_off, std::span<const std::byte> maker_note,
        std::string_view mk_ifd0, MetaStore& store,
        const ExifDecodeOptions& options,
        ExifDecodeResult* status_out) noexcept;

    bool decode_ricoh_makernote(const TiffConfig& parent_cfg,
                                std::span<const std::byte> tiff_bytes,
                                uint64_t maker_note_off,
                                uint64_t maker_note_bytes,
                                std::string_view mk_ifd0, MetaStore& store,
                                const ExifDecodeOptions& options,
                                ExifDecodeResult* status_out) noexcept;

    bool decode_ricoh_makernote_from_source(
        SourceTiffReader* source, const TiffConfig& parent_cfg,
        uint64_t maker_note_off, std::span<const std::byte> maker_note,
        std::string_view mk_ifd0, MetaStore& store,
        const ExifDecodeOptions& options,
        ExifDecodeResult* status_out) noexcept;

    bool decode_minolta_makernote(const TiffConfig& parent_cfg,
                                  std::span<const std::byte> tiff_bytes,
                                  uint64_t maker_note_off,
                                  uint64_t maker_note_bytes,
                                  std::string_view mk_ifd0, MetaStore& store,
                                  const ExifDecodeOptions& options,
                                  ExifDecodeResult* status_out) noexcept;

    bool decode_minolta_makernote_from_source(
        SourceTiffReader* source, const TiffConfig& parent_cfg,
        uint64_t maker_note_off, std::span<const std::byte> maker_note,
        std::string_view mk_ifd0, MetaStore& store,
        const ExifDecodeOptions& options,
        ExifDecodeResult* status_out) noexcept;

    void decode_minolta_a100_subtree_from_source(
        SourceTiffReader* source, const TiffConfig& parent_cfg,
        uint32_t ifd_offset, MetaStore& store,
        const ExifDecodeOptions& options,
        ExifDecodeResult* status_out) noexcept;

    bool decode_samsung_makernote(const TiffConfig& parent_cfg,
                                  std::span<const std::byte> tiff_bytes,
                                  uint64_t maker_note_off,
                                  uint64_t maker_note_bytes,
                                  std::string_view mk_ifd0, MetaStore& store,
                                  const ExifDecodeOptions& options,
                                  ExifDecodeResult* status_out) noexcept;

    bool decode_hp_makernote(std::span<const std::byte> maker_note_bytes,
                             std::string_view mk_ifd0, MetaStore& store,
                             const ExifDecodeOptions& options,
                             ExifDecodeResult* status_out) noexcept;

    bool decode_nintendo_makernote(const TiffConfig& parent_cfg,
                                   std::span<const std::byte> tiff_bytes,
                                   uint64_t maker_note_off,
                                   uint64_t maker_note_bytes,
                                   std::string_view mk_ifd0, MetaStore& store,
                                   const ExifDecodeOptions& options,
                                   ExifDecodeResult* status_out) noexcept;

    bool decode_nintendo_makernote_from_source(
        SourceTiffReader* source, const TiffConfig& parent_cfg,
        uint64_t maker_note_off, std::span<const std::byte> maker_note,
        std::string_view mk_ifd0, MetaStore& store,
        const ExifDecodeOptions& options,
        ExifDecodeResult* status_out) noexcept;

    bool decode_reconyx_makernote(std::span<const std::byte> maker_note_bytes,
                                  std::string_view mk_ifd0, MetaStore& store,
                                  const ExifDecodeOptions& options,
                                  ExifDecodeResult* status_out) noexcept;

    void decode_sony_cipher_subdirs(std::string_view mk_ifd0, MetaStore& store,
                                    const ExifDecodeOptions& options,
                                    ExifDecodeResult* status_out) noexcept;

    void decode_nikon_binary_subdirs(std::string_view mk_ifd0, MetaStore& store,
                                     bool le, const ExifDecodeOptions& options,
                                     ExifDecodeResult* status_out) noexcept;

    void decode_nikon_preview_aliases(MetaStore& store, size_t first_entry,
                                      const ExifDecodeOptions& options,
                                      ExifDecodeResult* status_out) noexcept;

    void decode_pentax_binary_subdirs(std::string_view mk_ifd0,
                                      MetaStore& store, bool le,
                                      const ExifDecodeOptions& options,
                                      ExifDecodeResult* status_out) noexcept;

}  // namespace exif_internal
}  // namespace openmeta
