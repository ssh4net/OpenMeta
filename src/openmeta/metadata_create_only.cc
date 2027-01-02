// SPDX-License-Identifier: Apache-2.0

#include "openmeta/metadata_create_only.h"

#include "openmeta/container_scan.h"
#include "openmeta/exif_tiff_decode.h"
#include "openmeta/image_quick_info.h"
#include "openmeta/metadata_authoring.h"
#include "openmeta/metadata_editing.h"
#include "openmeta/metadata_xmp_editing.h"

#include "iptc_iim_decode_internal.h"
#include "jpeg_photoshop_irb.h"
#include "meta_edit_internal.h"
#include "meta_store_resource_internal.h"
#include "metadata_create_only_internal.h"
#include "metadata_creation_wire_internal.h"
#include "metadata_learning_fields_internal.h"
#include "metadata_named_editing_internal.h"
#include "metadata_named_exif_internal.h"
#include "metadata_named_xmp_internal.h"
#include "metadata_png_creation_internal.h"
#include "metadata_structured_fields_internal.h"
#include "metadata_text_fields_internal.h"
#include "psd_edit_internal.h"
#include "transfer_xmp_internal.h"
#include "xmp_probe_internal.h"
#include "xmp_projection_internal.h"
#include "xmp_structure_internal.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace openmeta {
namespace detail {

    static std::string_view arena_string(const ByteArena& arena,
                                         ByteSpan span) noexcept
    {
        const std::span<const std::byte> bytes = arena.span(span);
        if (bytes.empty()) {
            return {};
        }
        return { reinterpret_cast<const char*>(bytes.data()), bytes.size() };
    }

    static bool identify_target(std::span<const std::byte> input,
                                TransferTargetFormat* kind) noexcept
    {
        if (input.size() >= 6U
            && std::memcmp(input.data(), "8BPS\0\1", 6U) == 0) {
            *kind = TransferTargetFormat::Psd;
            return true;
        }
        if (input.size() >= 24U
            && std::memcmp(input.data(), "\0\0\0\x0cjP  \r\n\x87\n", 12U) == 0
            && std::memcmp(input.data() + 16U, "ftyp", 4U) == 0) {
            const size_t brand = std::memcmp(input.data() + 12U, "\0\0\0\1", 4U)
                                         == 0
                                     ? 28U
                                     : 20U;
            if (input.size() < brand + 4U
                || std::memcmp(input.data() + brand, "jp2 ", 4U) != 0)
                return false;
            *kind = TransferTargetFormat::Jp2;
            return true;
        }
        if (input.size() >= 12U && std::memcmp(input.data(), "RIFF", 4U) == 0
            && std::memcmp(input.data() + 8U, "WEBP", 4U) == 0) {
            *kind = TransferTargetFormat::Webp;
            return true;
        }
        if (input.size() >= 8U
            && std::memcmp(input.data(), "\x89PNG\r\n\x1A\n", 8U) == 0) {
            *kind = TransferTargetFormat::Png;
            return true;
        }
        if (input.size() >= 2U && input[0U] == std::byte { 0xFFU }
            && input[1U] == std::byte { 0xD8U }) {
            *kind = TransferTargetFormat::Jpeg;
            return true;
        }
        if (input.size() >= 4U
            && ((input[0U] == std::byte { 'I' } && input[1U] == std::byte { 'I' }
                 && input[2U] == std::byte { 42U }
                 && input[3U] == std::byte { 0U })
                || (input[0U] == std::byte { 'M' }
                    && input[1U] == std::byte { 'M' }
                    && input[2U] == std::byte { 0U }
                    && input[3U] == std::byte { 42U }))) {
            *kind = TransferTargetFormat::Tiff;
            return true;
        }
        return false;
    }

    MetaKeyView named_key_view(const MetaKey& key,
                               const ByteArena& arena) noexcept
    {
        switch (key.kind) {
        case MetaKeyKind::ExifTag:
            return make_exif_tag_key_view(arena_string(arena,
                                                       key.data.exif_tag.ifd),
                                          key.data.exif_tag.tag);
        case MetaKeyKind::IptcDataset:
            return make_iptc_dataset_key_view(key.data.iptc_dataset.record,
                                              key.data.iptc_dataset.dataset);
        case MetaKeyKind::XmpProperty:
            return make_xmp_property_key_view(
                arena_string(arena, key.data.xmp_property.schema_ns),
                arena_string(arena, key.data.xmp_property.property_path));
        case MetaKeyKind::Comment:
        case MetaKeyKind::ExrAttribute:
        case MetaKeyKind::IccHeaderField:
        case MetaKeyKind::IccTag:
        case MetaKeyKind::PhotoshopIrb:
        case MetaKeyKind::PhotoshopIrbField:
        case MetaKeyKind::GeotiffKey:
        case MetaKeyKind::PrintImField:
        case MetaKeyKind::BmffField:
        case MetaKeyKind::JumbfField:
        case MetaKeyKind::JumbfCborKey:
        case MetaKeyKind::PngText: break;
        }
        return {};
    }

    static bool key_is_supported(const MetaKey& key) noexcept
    {
        return key.kind == MetaKeyKind::ExifTag
               || key.kind == MetaKeyKind::IptcDataset
               || key.kind == MetaKeyKind::XmpProperty;
    }

    static uint32_t native_compound_group(const MetaKey& key,
                                          const ByteArena& arena) noexcept
    {
        if (key.kind != MetaKeyKind::ExifTag) {
            return 0U;
        }
        const std::string_view ifd = arena_string(arena, key.data.exif_tag.ifd);
        const uint16_t tag         = key.data.exif_tag.tag;
        return named_exif_group(ifd, tag);
    }

    uint32_t named_exif_group(std::string_view ifd, uint16_t tag) noexcept
    {
        if (ifd == "gpsifd") {
            if (tag == 1U || tag == 2U)
                return 0x10001U;
            if (tag == 3U || tag == 4U)
                return 0x10002U;
            if (tag == 5U || tag == 6U)
                return 0x10003U;
            if (tag == 7U || tag == 29U)
                return 0x10004U;
            if (tag == 12U || tag == 13U)
                return 0x1000AU;
            if (tag == 14U || tag == 15U)
                return 0x1000BU;
            if (tag == 16U || tag == 17U)
                return 0x10005U;
            if (tag == 19U || tag == 20U)
                return 0x10006U;
            if (tag == 21U || tag == 22U)
                return 0x10007U;
            if (tag == 23U || tag == 24U)
                return 0x10008U;
            if (tag == 25U || tag == 26U)
                return 0x10009U;
        }
        if (ifd == "ifd0" && tag == 0x0132U) {
            return 0x20001U;
        }
        if (ifd == "exififd") {
            if (tag == 0x9003U || tag == 0x9011U || tag == 0x9291U) {
                return 0x20002U;
            }
            if (tag == 0x9004U || tag == 0x9012U || tag == 0x9292U) {
                return 0x20003U;
            }
            if (tag == 0x9010U || tag == 0x9290U) {
                return 0x20001U;
            }
            if (tag == 0x8827U || (tag >= 0x8830U && tag <= 0x8835U)) {
                return 0x20004U;
            }
            if (tag >= 0xa460U && tag <= 0xa462U)
                return 0x20005U;
        }
        return 0U;
    }

    static bool xmp_list_base(std::string_view path, std::string_view* base,
                              bool* indexed) noexcept
    {
        if (!base || !indexed) {
            return false;
        }
        *base    = path;
        *indexed = false;
        if (path.size() < 3U || path.back() != ']') {
            return true;
        }
        const size_t open = path.rfind('[');
        if (open == std::string_view::npos || open + 2U >= path.size()) {
            return true;
        }
        for (size_t index = open + 1U; index + 1U < path.size(); ++index) {
            if (path[index] < '0' || path[index] > '9') {
                return true;
            }
        }
        *base    = path.substr(0U, open);
        *indexed = true;
        return true;
    }

    static bool xmp_list_group_matches(const MetaKey& candidate,
                                       const ByteArena& candidate_arena,
                                       const MetaKey& target,
                                       const ByteArena& target_arena) noexcept
    {
        if (candidate.kind != MetaKeyKind::XmpProperty
            || target.kind != MetaKeyKind::XmpProperty) {
            return false;
        }
        const std::string_view candidate_ns
            = arena_string(candidate_arena,
                           candidate.data.xmp_property.schema_ns);
        const std::string_view target_ns
            = arena_string(target_arena, target.data.xmp_property.schema_ns);
        if (candidate_ns != target_ns) {
            return false;
        }
        const auto candidate_path
            = arena_string(candidate_arena,
                           candidate.data.xmp_property.property_path);
        const auto target_path
            = arena_string(target_arena,
                           target.data.xmp_property.property_path);
        const size_t base_end = candidate_path.find_first_of("[/");
        const auto root       = candidate_path.substr(0, base_end);
        if (target_path.substr(0, target_path.find_first_of("[/")) != root)
            return false;
        // A record and its indexed descendants form one property. Filling
        // holes from another request could join different people or regions.
        if (candidate_path.find('/') != std::string_view::npos
            || target_path.find('/') != std::string_view::npos
            || detail::xmp_structure_namespace_is_custom(candidate_ns))
            return true;
        constexpr std::string_view marker = "[@xml:lang=";
        if (base_end != std::string_view::npos
            && candidate_path.substr(base_end).starts_with(marker)
            && target_path.substr(base_end).starts_with(marker)
            && candidate_path.ends_with(']') && target_path.ends_with(']')) {
            const size_t start = base_end + marker.size();
            return detail::xmp_structure_language_equal(
                candidate_path.substr(start, candidate_path.size() - start - 1U),
                target_path.substr(start, target_path.size() - start - 1U));
        }

        // Indexed paths are the decoded members of one native XMP bag/sequence.
        std::string_view candidate_base;
        std::string_view target_base;
        bool candidate_indexed = false;
        bool target_indexed    = false;
        if (!xmp_list_base(candidate_path, &candidate_base, &candidate_indexed)
            || !xmp_list_base(target_path, &target_base, &target_indexed)) {
            return false;
        }
        return (candidate_indexed || target_indexed)
               && candidate_base == target_base;
    }

    static bool candidate_key_or_group_matches(
        const MetaKey& candidate, const ByteArena& candidate_arena,
        const Entry& target, const ByteArena& target_arena) noexcept
    {
        if (!key_is_supported(target.key)) {
            return false;
        }
        const MetaKeyView view = named_key_view(candidate, candidate_arena);
        if (compare_key_view(target_arena, view, target.key) == 0) {
            return true;
        }
        if (xmp_list_group_matches(candidate, candidate_arena, target.key,
                                   target_arena)) {
            return true;
        }
        const uint32_t group = native_compound_group(candidate,
                                                     candidate_arena);
        return group != 0U
               && group == native_compound_group(target.key, target_arena);
    }

    static bool
    candidate_is_blocked(const Entry& candidate, const MetaStore& requested,
                         const TransferSourceSnapshot& target) noexcept
    {
        for (const Entry& target_entry : target.store.entries()) {
            if (candidate_key_or_group_matches(candidate.key, requested.arena(),
                                               target_entry,
                                               target.store.arena())) {
                return true;
            }
        }
        return false;
    }

    bool named_authoring_view(const Entry& entry, const ByteArena& arena,
                              MetadataAuthoringEntry* out) noexcept
    {
        if (!out || !key_is_supported(entry.key)) {
            return false;
        }
        MetadataAuthoringEntry authored;
        authored.key                 = named_key_view(entry.key, arena);
        authored.wire_type           = entry.origin.wire_type;
        authored.wire_count          = entry.origin.wire_count;
        authored.value.kind          = entry.value.kind;
        authored.value.elem_type     = entry.value.elem_type;
        authored.value.text_encoding = entry.value.text_encoding;
        authored.value.count         = entry.value.count;
        if (entry.value.kind == MetaValueKind::Scalar) {
            authored.value.scalar = entry.value.data;
        } else if (entry.value.kind == MetaValueKind::Array
                   || entry.value.kind == MetaValueKind::Bytes
                   || entry.value.kind == MetaValueKind::Text) {
            authored.value.payload = arena.span(entry.value.data.span);
            if (entry.value.data.span.size != 0U
                && authored.value.payload.size()
                       != entry.value.data.span.size) {
                return false;
            }
        }
        *out = authored;
        return true;
    }

    static MetadataTypedEditingOperation
    make_add_operation(const MetadataAuthoringEntry& entry) noexcept
    {
        MetadataTypedEditingOperation operation;
        operation.kind       = MetadataEditingOperationKind::Add;
        operation.entry      = entry;
        operation.occurrence = kMetadataTypedEditingUniqueOccurrence;
        return operation;
    }

    static bool bytes_equal(std::span<const std::byte> left,
                            std::span<const std::byte> right) noexcept
    {
        return left.size() == right.size()
               && std::equal(left.begin(), left.end(), right.begin());
    }

    bool named_value_has_non_ascii(const Entry& entry,
                                   const ByteArena& arena) noexcept
    {
        if (entry.value.kind != MetaValueKind::Array
            && entry.value.kind != MetaValueKind::Bytes
            && entry.value.kind != MetaValueKind::Text) {
            return false;
        }
        const std::span<const std::byte> value = arena.span(
            entry.value.data.span);
        for (const std::byte byte : value) {
            if (std::to_integer<uint8_t>(byte) >= 0x80U) {
                return true;
            }
        }
        return false;
    }

    bool named_iptc_utf8(const MetaStore& store) noexcept
    {
        const auto marker = store.find_all(make_iptc_dataset_key_view(1U, 90U));
        if (marker.size() != 1U) {
            return false;
        }
        const MetaValue& value = store.entry(marker.front()).value;
        if (value.kind != MetaValueKind::Array
            && value.kind != MetaValueKind::Bytes
            && value.kind != MetaValueKind::Text) {
            return false;
        }
        const std::array<std::byte, 3U> utf8_marker = {
            std::byte { 0x1BU },
            std::byte { '%' },
            std::byte { 'G' },
        };
        return bytes_equal(store.arena().span(value.data.span), utf8_marker);
    }

    static bool gps_version_is_23(const Entry& entry,
                                  const ByteArena& arena) noexcept
    {
        const MetaValue& value = entry.value;
        if (value.kind != MetaValueKind::Array
            || value.elem_type != MetaElementType::U8 || value.count != 4U) {
            return false;
        }
        const std::array<std::byte, 4U> expected = {
            std::byte { 2U },
            std::byte { 3U },
            std::byte { 0U },
            std::byte { 0U },
        };
        return bytes_equal(arena.span(value.data.span), expected);
    }

    static bool target_gps_version_is_compatible(const MetaStore& target,
                                                 bool requested_gps) noexcept
    {
        if (!requested_gps) {
            return true;
        }
        uint32_t gps_entries = 0U;
        for (const Entry& entry : target.entries()) {
            if (entry.key.kind == MetaKeyKind::ExifTag
                && arena_string(target.arena(), entry.key.data.exif_tag.ifd)
                       == "gpsifd") {
                ++gps_entries;
            }
        }
        const auto versions = target.find_all(
            make_exif_tag_key_view("gpsifd", 0U));
        if (versions.empty()) {
            return gps_entries == 0U;
        }
        return versions.size() == 1U
               && gps_version_is_23(target.entry(versions.front()),
                                    target.arena());
    }

    static bool
    selected_carrier_has_uncertain_entries(const TransferSourceSnapshot& source,
                                           bool check_exif, bool check_xmp,
                                           bool check_iptc) noexcept
    {
        for (const Entry& entry : source.store.entries()) {
            const bool selected
                = (check_exif
                   && (entry.key.kind == MetaKeyKind::ExifTag
                       || entry.key.kind == MetaKeyKind::GeotiffKey
                       || entry.key.kind == MetaKeyKind::PrintImField))
                  || (check_xmp && entry.key.kind == MetaKeyKind::XmpProperty)
                  || (check_iptc && entry.key.kind == MetaKeyKind::IptcDataset);
            if (selected
                && (!key_is_supported(entry.key)
                    || any(entry.flags,
                           EntryFlags::Unreadable | EntryFlags::Truncated))) {
                return true;
            }
        }
        return false;
    }

    // An empty RDF document has no entry IDs. Prove that it is the only
    // standard APP1 packet before treating it as a vacant XMP carrier.
    static bool vacant_jpeg_xmp(const TransferSourceSnapshot& source,
                                const TransferSourceRawCarrier& carrier) noexcept
    {
        const auto& block       = carrier.block;
        constexpr size_t header = 4U + sizeof("http://ns.adobe.com/xap/1.0/");
        if (block.format != ContainerFormat::Jpeg
            || block.kind != ContainerBlockKind::Xmp || block.id != 0xFFE1U
            || block.outer_size != header + block.data_size)
            return false;
        for (const auto& other : source.raw_carriers) {
            if (&other != &carrier
                && other.semantic_kind == TransferBlockKind::Xmp)
                return false;
        }
        return is_empty_jpeg_xmp_packet(carrier.payload);
    }

    static bool selected_raw_carriers_are_complete(
        const TransferSourceSnapshot& source, const SimpleMetaResult& read,
        bool check_exif, bool check_xmp, bool check_iptc, bool linked) noexcept
    {
        if (check_xmp) {
            // The writer can share an About URI, but cannot reproduce the
            // scope of an ID on one of several source descriptions.
            constexpr std::string_view rdf
                = "http://www.w3.org/1999/02/22-rdf-syntax-ns#";
            if (!source.store.find_all(make_xmp_property_key_view(rdf, "ID"))
                     .empty()
                || !source.store
                        .find_all(make_xmp_property_key_view(rdf, "nodeID"))
                        .empty())
                return false;
        }
        for (const TransferSourceRawCarrier& carrier : source.raw_carriers) {
            const bool selected
                = (check_exif
                   && carrier.semantic_kind == TransferBlockKind::Exif)
                  || (check_xmp
                      && carrier.semantic_kind == TransferBlockKind::Xmp)
                  || (check_iptc
                      && carrier.semantic_kind == TransferBlockKind::IptcIim);
            if (!selected) {
                continue;
            }
            if (!carrier.payload_preserved || carrier.payload.empty()) {
                return false;
            }
            if (carrier.semantic_kind == TransferBlockKind::Exif
                && read.exif.status != ExifDecodeStatus::Ok) {
                return false;
            }
            if (carrier.semantic_kind == TransferBlockKind::Xmp
                && read.xmp.status != XmpDecodeStatus::Ok) {
                return false;
            }
            // Entries belong to the logical packet. A link-only main
            // packet and individual chunks have no independent entry IDs.
            // prepare_indexed_xmp verifies the entire group.
            if (linked && carrier.semantic_kind == TransferBlockKind::Xmp)
                continue;
            if (carrier.decoded_entry_ids.empty()
                && !(carrier.semantic_kind == TransferBlockKind::Xmp
                     && read.xmp.entries_decoded == 0U
                     && vacant_jpeg_xmp(source, carrier)))
                return false;
        }
        return true;
    }

    // The transfer projection can drop source image facts or coalesce
    // duplicates. Preserve untouched roots and check for ambiguity in XML.
    static bool needs_xmp_index(const MetaStore& store) noexcept
    {
        for (const Entry& entry : store.entries()) {
            if (entry.key.kind != MetaKeyKind::XmpProperty)
                continue;
            const auto key   = named_key_view(entry.key, store.arena());
            const auto& prop = key.data.xmp_property;
            const auto ns    = prop.schema_ns;
            const auto path  = prop.property_path;
            if (detail::xmp_rdf_subject(ns, path))
                continue;
            if ((detail::image_bound_xmp(ns, path)
                 && !detail::creation_region(ns, path))
                || (ns == "http://ns.adobe.com/tiff/1.0/"
                    && (path == "Compression" || path == "PlanarConfiguration"))
                || (path.find_first_of("/[") == path.npos
                    && store.find_all(key).size() > 1U))
                return true;
        }
        return false;
    }

    static bool tiff_has_unsupported_raw_layout(const MetaStore& store) noexcept
    {
        for (const Entry& entry : store.entries()) {
            if (entry.key.kind != MetaKeyKind::ExifTag) {
                continue;
            }
            const std::string_view ifd
                = arena_string(store.arena(), entry.key.data.exif_tag.ifd);
            const uint16_t tag = entry.key.data.exif_tag.tag;
            if (ifd.starts_with("subifd") || tag == 0x014AU || tag == 0x828DU
                || tag == 0x828EU || tag == 0xC612U) {
                return true;
            }
            if (tag == 0x0106U && entry.value.kind == MetaValueKind::Scalar
                && entry.value.data.u64 == 32803U) {
                return true;
            }
        }
        return false;
    }

    static bool jpeg_scan_start(std::span<const std::byte> jpeg,
                                size_t* scan_start) noexcept
    {
        if (!scan_start || jpeg.size() < 4U || jpeg[0U] != std::byte { 0xFFU }
            || jpeg[1U] != std::byte { 0xD8U }) {
            return false;
        }
        size_t position = 2U;
        while (position < jpeg.size()) {
            const size_t marker_start = position;
            if (jpeg[position] != std::byte { 0xFFU }) {
                return false;
            }
            while (position < jpeg.size()
                   && jpeg[position] == std::byte { 0xFFU }) {
                ++position;
            }
            if (position >= jpeg.size()) {
                return false;
            }
            const uint8_t marker = std::to_integer<uint8_t>(jpeg[position]);
            ++position;
            if (marker == 0xDAU) {
                if (jpeg.size() - position < 2U) {
                    return false;
                }
                const uint16_t length = static_cast<uint16_t>(
                    (static_cast<uint16_t>(
                         std::to_integer<uint8_t>(jpeg[position]))
                     << 8U)
                    | std::to_integer<uint8_t>(jpeg[position + 1U]));
                if (length < 2U || length > jpeg.size() - position) {
                    return false;
                }
                *scan_start = marker_start;
                return true;
            }
            if (marker == 0xD9U || marker == 0xD8U) {
                return false;
            }
            if (marker == 0x01U || (marker >= 0xD0U && marker <= 0xD7U)) {
                continue;
            }
            if (jpeg.size() - position < 2U) {
                return false;
            }
            const uint16_t length = static_cast<uint16_t>(
                (static_cast<uint16_t>(std::to_integer<uint8_t>(jpeg[position]))
                 << 8U)
                | std::to_integer<uint8_t>(jpeg[position + 1U]));
            if (length < 2U || length > jpeg.size() - position) {
                return false;
            }
            position += length;
        }
        return false;
    }

    static bool read_unsigned_value(const MetaStore& store, const Entry& entry,
                                    uint32_t index, uint64_t* output) noexcept
    {
        if (!output || index >= entry.value.count) {
            return false;
        }
        size_t width = 0U;
        if (entry.value.elem_type == MetaElementType::U8) {
            width = 1U;
        } else if (entry.value.elem_type == MetaElementType::U16) {
            width = 2U;
        } else if (entry.value.elem_type == MetaElementType::U32) {
            width = 4U;
        } else if (entry.value.elem_type == MetaElementType::U64) {
            width = 8U;
        } else {
            return false;
        }
        if (entry.value.kind == MetaValueKind::Scalar) {
            if (index != 0U || entry.value.count != 1U) {
                return false;
            }
            *output = entry.value.data.u64;
            return true;
        }
        if (entry.value.kind != MetaValueKind::Array
            || entry.value.count > static_cast<uint64_t>(UINT32_MAX) / width
            || entry.value.data.span.size
                   != static_cast<uint32_t>(entry.value.count * width)) {
            return false;
        }
        const std::span<const std::byte> values = store.arena().span(
            entry.value.data.span);
        const size_t offset = static_cast<size_t>(index) * width;
        if (offset > values.size() || width > values.size() - offset) {
            return false;
        }
        switch (width) {
        case 1U: {
            uint8_t value = 0U;
            std::memcpy(&value, values.data() + offset, sizeof(value));
            *output = value;
            return true;
        }
        case 2U: {
            uint16_t value = 0U;
            std::memcpy(&value, values.data() + offset, sizeof(value));
            *output = value;
            return true;
        }
        case 4U: {
            uint32_t value = 0U;
            std::memcpy(&value, values.data() + offset, sizeof(value));
            *output = value;
            return true;
        }
        case 8U: {
            uint64_t value = 0U;
            std::memcpy(&value, values.data() + offset, sizeof(value));
            *output = value;
            return true;
        }
        default: return false;
        }
    }

    static bool same_layout_value(const MetaStore& left_store,
                                  const Entry& left,
                                  const MetaStore& right_store,
                                  const Entry& right) noexcept
    {
        if (left.value.kind != right.value.kind
            || left.value.elem_type != right.value.elem_type
            || left.value.count != right.value.count
            || left.origin.wire_type.family != right.origin.wire_type.family
            || left.origin.wire_type.code != right.origin.wire_type.code
            || left.origin.wire_count != right.origin.wire_count) {
            return false;
        }
        if (left.value.kind == MetaValueKind::Scalar) {
            return left.value.data.u64 == right.value.data.u64;
        }
        if (left.value.kind != MetaValueKind::Array) {
            return false;
        }
        return bytes_equal(left_store.arena().span(left.value.data.span),
                           right_store.arena().span(right.value.data.span));
    }

    enum class TiffLayoutPairStatus : uint8_t { Absent, Valid, Invalid };

    static TiffLayoutPairStatus
    tiff_layout_pair(const MetaStore& store, uint16_t offset_tag,
                     uint16_t count_tag, const Entry** offsets,
                     const Entry** byte_counts) noexcept
    {
        const auto offset_entries = store.find_all(
            make_exif_tag_key_view("ifd0", offset_tag));
        const auto count_entries = store.find_all(
            make_exif_tag_key_view("ifd0", count_tag));
        if (offset_entries.empty() && count_entries.empty()) {
            return TiffLayoutPairStatus::Absent;
        }
        if (offset_entries.size() != 1U || count_entries.size() != 1U) {
            return TiffLayoutPairStatus::Invalid;
        }
        *offsets     = &store.entry(offset_entries.front());
        *byte_counts = &store.entry(count_entries.front());
        return (*offsets)->value.count != 0U
                       && (*offsets)->value.count == (*byte_counts)->value.count
                   ? TiffLayoutPairStatus::Valid
                   : TiffLayoutPairStatus::Invalid;
    }

    static bool same_tiff_raster(std::span<const std::byte> before,
                                 const MetaStore& before_store,
                                 std::span<const std::byte> after,
                                 const MetaStore& after_store) noexcept
    {
        const Entry* before_strip_offsets = nullptr;
        const Entry* before_strip_counts  = nullptr;
        const Entry* before_tile_offsets  = nullptr;
        const Entry* before_tile_counts   = nullptr;
        const Entry* after_strip_offsets  = nullptr;
        const Entry* after_strip_counts   = nullptr;
        const Entry* after_tile_offsets   = nullptr;
        const Entry* after_tile_counts    = nullptr;
        const TiffLayoutPairStatus before_strips
            = tiff_layout_pair(before_store, 0x0111U, 0x0117U,
                               &before_strip_offsets, &before_strip_counts);
        const TiffLayoutPairStatus before_tiles
            = tiff_layout_pair(before_store, 0x0144U, 0x0145U,
                               &before_tile_offsets, &before_tile_counts);
        const TiffLayoutPairStatus after_strips
            = tiff_layout_pair(after_store, 0x0111U, 0x0117U,
                               &after_strip_offsets, &after_strip_counts);
        const TiffLayoutPairStatus after_tiles
            = tiff_layout_pair(after_store, 0x0144U, 0x0145U,
                               &after_tile_offsets, &after_tile_counts);
        const bool strips = before_strips == TiffLayoutPairStatus::Valid;
        const bool tiles  = before_tiles == TiffLayoutPairStatus::Valid;
        if (before_strips == TiffLayoutPairStatus::Invalid
            || before_tiles == TiffLayoutPairStatus::Invalid
            || after_strips == TiffLayoutPairStatus::Invalid
            || after_tiles == TiffLayoutPairStatus::Invalid || strips == tiles
            || strips != (after_strips == TiffLayoutPairStatus::Valid)
            || tiles != (after_tiles == TiffLayoutPairStatus::Valid)
            || (strips && before_tiles != TiffLayoutPairStatus::Absent)
            || (tiles && before_strips != TiffLayoutPairStatus::Absent)
            || (strips && after_tiles != TiffLayoutPairStatus::Absent)
            || (tiles && after_strips != TiffLayoutPairStatus::Absent)) {
            return false;
        }
        const Entry* before_offsets = strips ? before_strip_offsets
                                             : before_tile_offsets;
        const Entry* before_counts  = strips ? before_strip_counts
                                             : before_tile_counts;
        const Entry* after_offsets  = strips ? after_strip_offsets
                                             : after_tile_offsets;
        const Entry* after_counts   = strips ? after_strip_counts
                                             : after_tile_counts;
        if (strips) {
            if (!before_strip_offsets || !before_strip_counts
                || !after_strip_offsets || !after_strip_counts) {
                return false;
            }
        } else if (!before_tile_offsets || !before_tile_counts
                   || !after_tile_offsets || !after_tile_counts) {
            return false;
        }
        if (!before_offsets || !before_counts || !after_offsets || !after_counts
            || !same_layout_value(before_store, *before_offsets, after_store,
                                  *after_offsets)
            || !same_layout_value(before_store, *before_counts, after_store,
                                  *after_counts)) {
            return false;
        }

        uint64_t compared_bytes = 0U;
        for (uint32_t index = 0U; index < before_offsets->value.count;
             ++index) {
            uint64_t old_offset = 0U;
            uint64_t old_count  = 0U;
            uint64_t new_offset = 0U;
            uint64_t new_count  = 0U;
            if (!read_unsigned_value(before_store, *before_offsets, index,
                                     &old_offset)
                || !read_unsigned_value(before_store, *before_counts, index,
                                        &old_count)
                || !read_unsigned_value(after_store, *after_offsets, index,
                                        &new_offset)
                || !read_unsigned_value(after_store, *after_counts, index,
                                        &new_count)
                || old_offset != new_offset || old_count != new_count
                || old_count == 0U || old_offset > before.size()
                || old_count > before.size() - old_offset
                || new_offset > after.size()
                || new_count > after.size() - new_offset
                || old_count > UINT64_MAX - compared_bytes) {
                return false;
            }
            compared_bytes += old_count;
            if (compared_bytes > before.size()
                || compared_bytes > after.size()) {
                return false;
            }
            const std::span<const std::byte> old_pixels
                = before.subspan(static_cast<size_t>(old_offset),
                                 static_cast<size_t>(old_count));
            const std::span<const std::byte> new_pixels
                = after.subspan(static_cast<size_t>(new_offset),
                                static_cast<size_t>(new_count));
            if (!bytes_equal(old_pixels, new_pixels)) {
                return false;
            }
        }
        return true;
    }

    static bool value_byte_view(const MetaStore& store, const Entry& entry,
                                std::span<const std::byte>* bytes) noexcept
    {
        if (!bytes
            || (entry.value.kind != MetaValueKind::Array
                && entry.value.kind != MetaValueKind::Bytes
                && entry.value.kind != MetaValueKind::Text)) {
            return false;
        }
        *bytes = store.arena().span(entry.value.data.span);
        return entry.value.data.span.size == 0U
               || bytes->size() == entry.value.data.span.size;
    }

    bool named_value_equal(const MetaStore& left_store, const Entry& left,
                           const MetaStore& right_store,
                           const Entry& right) noexcept
    {
        const bool left_bytes = left.value.kind == MetaValueKind::Array
                                || left.value.kind == MetaValueKind::Bytes
                                || left.value.kind == MetaValueKind::Text;
        const bool right_bytes = right.value.kind == MetaValueKind::Array
                                 || right.value.kind == MetaValueKind::Bytes
                                 || right.value.kind == MetaValueKind::Text;
        const bool text_family = left.key.kind == MetaKeyKind::IptcDataset
                                 || left.value.kind == MetaValueKind::Text
                                 || right.value.kind == MetaValueKind::Text;
        if (left_bytes && right_bytes && text_family) {
            std::span<const std::byte> a;
            std::span<const std::byte> b;
            if (!value_byte_view(left_store, left, &a)
                || !value_byte_view(right_store, right, &b)) {
                return false;
            }
            while (!a.empty() && a.back() == std::byte { 0U }) {
                a = a.first(a.size() - 1U);
            }
            while (!b.empty() && b.back() == std::byte { 0U }) {
                b = b.first(b.size() - 1U);
            }
            return bytes_equal(a, b);
        }
        if (left.value.kind != right.value.kind
            || left.value.elem_type != right.value.elem_type
            || left.value.count != right.value.count) {
            return false;
        }
        if (left.value.kind == MetaValueKind::Scalar) {
            switch (left.value.elem_type) {
            case MetaElementType::U8:
            case MetaElementType::I8:
            case MetaElementType::U16:
            case MetaElementType::I16:
            case MetaElementType::U32:
            case MetaElementType::I32:
            case MetaElementType::U64:
            case MetaElementType::I64:
                return left.value.data.u64 == right.value.data.u64;
            case MetaElementType::F32:
                return left.value.data.f32_bits == right.value.data.f32_bits;
            case MetaElementType::F64:
                return left.value.data.f64_bits == right.value.data.f64_bits;
            case MetaElementType::URational:
                return left.value.data.ur.numer == right.value.data.ur.numer
                       && left.value.data.ur.denom == right.value.data.ur.denom;
            case MetaElementType::SRational:
                return left.value.data.sr.numer == right.value.data.sr.numer
                       && left.value.data.sr.denom == right.value.data.sr.denom;
            }
        }
        if (left_bytes && right_bytes) {
            std::span<const std::byte> a;
            std::span<const std::byte> b;
            if (!value_byte_view(left_store, left, &a)
                || !value_byte_view(right_store, right, &b)
                || a.size() != b.size())
                return false;
            // Named UNDEFINED structures are authored in little-endian order.
            // A TIFF rewrite preserves the target's byte order. Compare the
            // complete representation, including column names and string BOMs.
            const bool little = !any(left.flags, EntryFlags::ValueBigEndian);
            const bool other_little = !any(right.flags,
                                           EntryFlags::ValueBigEndian);
            if (left.value.kind == MetaValueKind::Bytes
                && little != other_little
                && left.key.kind == MetaKeyKind::ExifTag) {
                const auto tag = left.key.data.exif_tag.tag;
                if (detail::primary_exif_entry(left_store.arena(), left, tag)
                    && detail::primary_exif_entry(right_store.arena(), right,
                                                  tag)
                    && (detail::structured_capture_tag(tag) || tag == 0xa462U
                        || tag == detail::kLearningOptOutInTag)) {
                    std::vector<std::byte> converted(a.begin(), a.end());
                    const bool ok
                        = tag == 0xa462U
                              ? detail::composite_swap_bytes(converted, little)
                          : tag == detail::kLearningOptOutInTag
                              ? detail::learning_opt_out_in_swap_words(
                                    converted, little, other_little)
                              : detail::structured_capture_swap(converted, tag,
                                                                little);
                    return ok && bytes_equal(converted, b);
                }
            }
            return bytes_equal(a, b);
        }
        return left.value.kind == MetaValueKind::Empty
               && xmp_container_kind(left) == xmp_container_kind(right);
    }

    static bool relocatable_directory_pointer(const MetaKey& key,
                                              const ByteArena& arena) noexcept
    {
        if (key.kind != MetaKeyKind::ExifTag) {
            return false;
        }
        const std::string_view ifd = arena_string(arena, key.data.exif_tag.ifd);
        const uint16_t tag         = key.data.exif_tag.tag;
        return (ifd == "ifd0" && (tag == 0x8769U || tag == 0x8825U))
               || (ifd == "exififd" && tag == 0xA005U);
    }

    static bool toolkit(const MetaKeyView& key) noexcept
    {
        return key.kind == MetaKeyKind::XmpProperty
               && key.data.xmp_property.schema_ns == "adobe:ns:meta/"
               && key.data.xmp_property.property_path == "XMPToolkit";
    }

    // A detached author cannot create these wire encodings. The same-image
    // IFD0 overlay can leave them in the original TIFF payload instead.
    static bool retained_exif_issue(const MetaStore& store,
                                    const MetadataValidationIssue& issue,
                                    TransferTargetFormat kind) noexcept
    {
        using Code = MetadataValidationIssueCode;
        if (issue.entry >= store.entries().size())
            return false;
        const auto& entry = store.entry(issue.entry);
        if (entry.key.kind != MetaKeyKind::ExifTag
            || entry.origin.wire_type.family != WireFamily::Tiff
            || entry.origin.wire_type.code != 2U
            || any(entry.flags, EntryFlags::Dirty | EntryFlags::Deleted
                                    | EntryFlags::Truncated
                                    | EntryFlags::Unreadable))
            return false;
        const auto& tag = entry.key.data.exif_tag;
        const auto ifd  = arena_string(store.arena(), tag.ifd);
        if (kind == TransferTargetFormat::Webp)
            return issue.code == Code::InvalidWireType && ifd.starts_with("mk_")
                   && entry.value.kind == MetaValueKind::Bytes
                   && entry.origin.wire_count == entry.value.count
                   && store.find_all(make_exif_tag_key_view("exififd", 0x927cU))
                              .size()
                          == 1U;
        if (ifd != "ifd0" || entry.value.kind != MetaValueKind::Text
            || entry.value.text_encoding != TextEncoding::Ascii
            || entry.origin.wire_count != entry.value.count + 1U)
            return false;
        const auto text = arena_string(store.arena(), entry.value.data.span);
        bool ascii      = false;
        if (text.size() != entry.value.count || !exif_text_valid(text, &ascii))
            return false;
        return (issue.code == Code::InvalidText && tag.tag == 0x010eU && !ascii)
               || (issue.code == Code::WrongCount && tag.tag == 0x0132U && ascii
                   && entry.origin.wire_count < 20U);
    }

    static bool copy_editorial_fields(const MetaStore& source, bool include_xmp,
                                      MetaStore* peers) noexcept
    {
        MetaStoreResourceAccess::inherit(source, *peers);
        const BlockId block = peers->add_block({});
        if (block == kInvalidBlockId)
            return false;
        for (const Entry& entry : source.entries()) {
            if (entry.key.kind != MetaKeyKind::IptcDataset
                && !(include_xmp && entry.key.kind == MetaKeyKind::XmpProperty))
                continue;
            Entry copy;
            if (!peers->check_entry_capacity()
                || !copy_entry_to_arena(entry, source.arena(), peers->arena(),
                                        &copy))
                return false;
            copy.origin.block          = block;
            copy.origin.order_in_block = static_cast<uint32_t>(
                peers->entries().size());
            if (peers->add_entry(copy) == kInvalidEntryId)
                return false;
        }
        peers->finalize();
        return !peers->resource_limit_exceeded();
    }

    static bool make_ifd0_overlay_base(
        const MetaStore& source, TransferTargetFormat kind,
        std::span<const MetadataTypedEditingOperation> operations,
        MetaStore* peers) noexcept
    {
        if (kind != TransferTargetFormat::Psd
            && kind != TransferTargetFormat::Webp)
            return false;
        bool adds_ifd0 = false;
        for (const auto& op : operations) {
            if (op.kind != MetadataEditingOperationKind::Add)
                return false;
            const auto& key = op.entry.key;
            if (key.kind != MetaKeyKind::ExifTag)
                continue;
            if (key.data.exif_tag.ifd != "ifd0"
                || !source.find_all(key).empty())
                return false;
            adds_ifd0 = true;
        }
        if (!adds_ifd0)
            return false;
        const auto checked = validate_store(source);
        if (checked.status != MetadataValidationStatus::InvalidMetadata
            || checked.error_count == 0U
            || checked.error_count != checked.issues.size())
            return false;
        for (const auto& issue : checked.issues)
            if (!retained_exif_issue(source, issue, kind))
                return false;

        // The package writer merges additions with the destination EXIF.
        // Other selected carriers still require their original properties.
        return copy_editorial_fields(source, true, peers);
    }

    static std::span<const std::byte>
    single_exif_tiff(const TransferSourceSnapshot& source) noexcept
    {
        std::span<const std::byte> payload;
        for (const auto& carrier : source.raw_carriers) {
            if (carrier.semantic_kind != TransferBlockKind::Exif)
                continue;
            if (!payload.empty() || !carrier.payload_preserved
                || carrier.payload.size() < 8U)
                return {};
            payload = carrier.payload;
        }
        return payload;
    }

    static bool retained_exif_bytes(const TransferSourceSnapshot& before,
                                    const TransferSourceSnapshot& after) noexcept
    {
        const auto original = single_exif_tiff(before);
        const auto updated  = single_exif_tiff(after);
        // Only the first-directory offset may change in the old TIFF range.
        return !original.empty() && updated.size() >= original.size()
               && bytes_equal(original.first(4U), updated.first(4U))
               && bytes_equal(original.subspan(8U),
                              updated.subspan(8U, original.size() - 8U));
    }

    // Some PSDs contain a signed spelling that the portable unsigned
    // serializer cannot represent. Retain it only as untouched source XML.
    static bool
    only_psd_color_space_loss(const MetaStore& store,
                              const PrepareTransferResult& result) noexcept
    {
        const auto& report = result.property_report;
        if (result.status != TransferStatus::Unsupported
            || result.code != PrepareTransferCode::PropertyLoss
            || result.errors != 1U || report.truncated
            || report.omitted != report.details.size())
            return false;
        bool color = false;
        for (const auto& loss : report.details) {
            if (loss.route != TransferPropertyRoute::Xmp
                || loss.source_entry >= store.entries().size())
                return false;
            const auto& entry = store.entry(loss.source_entry);
            if (entry.key.kind != MetaKeyKind::XmpProperty
                || any(entry.flags, EntryFlags::Dirty | EntryFlags::Deleted))
                return false;
            const auto key = named_key_view(entry.key, store.arena());
            if (toolkit(key) && loss.reason == TransferOmissionReason::Filtered)
                continue;
            const auto& prop = key.data.xmp_property;
            if (color || loss.reason != TransferOmissionReason::Invalid
                || prop.schema_ns != "http://ns.adobe.com/exif/1.0/"
                || prop.property_path != "ColorSpace"
                || entry.value.kind != MetaValueKind::Text
                || entry.value.text_encoding != TextEncoding::Utf8
                || entry.origin.wire_type.family != WireFamily::Other
                || entry.origin.wire_type.code != 0U
                || entry.origin.wire_count != 2U
                || arena_string(store.arena(), entry.value.data.span) != "-1")
                return false;
            color = true;
        }
        return color && !detail::psd_xmp_would_be_filtered(store);
    }

    // A directory link or serializer label does not keep an otherwise
    // empty carrier alive. A supplied RDF subject is still user metadata.
    static NamedCarrierRemovals last_fields(const MetaStore& store,
                                            TransferTargetFormat target,
                                            const NamedEditPlan& work) noexcept
    {
        NamedCarrierRemovals removed {
            work.has_exif && target != TransferTargetFormat::Tiff, work.has_xmp,
            work.has_iptc
        };
        for (const auto& entry : store.entries()) {
            if (any(entry.flags, EntryFlags::Deleted))
                continue;
            if (entry.key.kind == MetaKeyKind::ExifTag
                && !relocatable_directory_pointer(entry.key, store.arena()))
                removed.exif = false;
            if (entry.key.kind == MetaKeyKind::XmpProperty
                && !toolkit(named_key_view(entry.key, store.arena())))
                removed.xmp = false;
            if (entry.key.kind == MetaKeyKind::IptcDataset)
                removed.iptc = false;
        }
        return removed;
    }

    static bool verify_preserved_entries(const TransferSourceSnapshot& before,
                                         const TransferSourceSnapshot& after,
                                         bool tiff, bool changed_xmp,
                                         bool changed_iptc, bool explicit_edit,
                                         NamedCarrierRemovals removed,
                                         bool indexed_xmp) noexcept
    {
        for (EntryId id = 0U; id < before.store.entries().size(); ++id) {
            const Entry& old_entry = before.store.entry(id);
            if (any(old_entry.flags, EntryFlags::Deleted)) {
                if (explicit_edit && key_is_supported(old_entry.key)) {
                    const auto key = named_key_view(old_entry.key,
                                                    before.store.arena());
                    if (before.store.find_all(key).empty()
                        && !after.store.find_all(key).empty())
                        return false;
                }
                continue;
            }
            const bool relevant
                = old_entry.key.kind == MetaKeyKind::ExifTag
                  || old_entry.key.kind == MetaKeyKind::XmpProperty
                  || old_entry.key.kind == MetaKeyKind::IptcDataset
                  || old_entry.key.kind == MetaKeyKind::GeotiffKey
                  || old_entry.key.kind == MetaKeyKind::PrintImField;
            if (!relevant) {
                continue;
            }
            if (!key_is_supported(old_entry.key)) {
                return false;
            }
            const MetaKeyView old_key = named_key_view(old_entry.key,
                                                       before.store.arena());
            const std::span<const EntryId> old_matches = before.store.find_all(
                old_key);
            const std::span<const EntryId> new_matches = after.store.find_all(
                old_key);
            if (removed.xmp && toolkit(old_key)) {
                if (!new_matches.empty())
                    return false;
                continue;
            }
            if (old_matches.empty())
                return false;
            if (old_matches.front() != id)
                continue;
            // A packet rewrite can merge descriptions. An indexed edit can
            // instead add one. All must name the exact same subject.
            const bool shared_subject
                = changed_xmp && old_key.kind == MetaKeyKind::XmpProperty
                  && (new_matches.size() == 1U
                      || (indexed_xmp && !new_matches.empty()))
                  && detail::xmp_rdf_subject(
                      old_key.data.xmp_property.schema_ns,
                      old_key.data.xmp_property.property_path);
            if (shared_subject) {
                for (const auto match : new_matches.subspan(1U))
                    if (!named_value_equal(before.store, old_entry, after.store,
                                           after.store.entry(match)))
                        return false;
            }
            // A last-field removal can retire a directory link or TIFF
            // packet tag along with its last native value. Every logical
            // entry and every explicit deletion is checked separately.
            if (explicit_edit && new_matches.empty()
                && old_key.kind == MetaKeyKind::ExifTag) {
                const auto& exif = old_key.data.exif_tag;
                if (relocatable_directory_pointer(old_entry.key,
                                                  before.store.arena())
                    || (tiff && exif.ifd == "ifd0"
                        && ((changed_xmp && exif.tag == 700U)
                            || (changed_iptc && exif.tag == 0x83bbU))))
                    continue;
            }
            if (!shared_subject && old_matches.size() != new_matches.size())
                return false;
            if (relocatable_directory_pointer(old_entry.key,
                                              before.store.arena()))
                continue;
            // TIFF exposes the packet both as an IFD0 tag and as its decoded
            // entries. Its bytes change on addition. Compare every logical
            // value below and still require the physical carrier to remain.
            if (tiff && old_entry.key.kind == MetaKeyKind::ExifTag
                && arena_string(before.store.arena(),
                                old_entry.key.data.exif_tag.ifd)
                       == "ifd0") {
                const uint16_t tag = old_entry.key.data.exif_tag.tag;
                if ((changed_xmp && tag == 700U)
                    || (changed_iptc && tag == 0x83BBU))
                    continue;
            }
            // x:xmptk identifies the serializer of the packet, separately
            // from the author-controlled xmp:CreatorTool and dc:creator.
            if (changed_xmp && old_entry.key.kind == MetaKeyKind::XmpProperty
                && old_matches.size() == 1U) {
                const auto& key = old_entry.key.data.xmp_property;
                if (arena_string(before.store.arena(), key.schema_ns)
                        == "adobe:ns:meta/"
                    && arena_string(before.store.arena(), key.property_path)
                           == "XMPToolkit") {
                    std::span<const std::byte> label;
                    if (value_byte_view(after.store,
                                        after.store.entry(new_matches.front()),
                                        &label)
                        && bytes_equal(label, std::as_bytes(
                                                  std::span("OpenMeta", 8U))))
                        continue;
                }
            }
            for (size_t i = 0; i < old_matches.size(); ++i) {
                if (!named_value_equal(
                        before.store, before.store.entry(old_matches[i]),
                        after.store,
                        after.store.entry(
                            new_matches[shared_subject ? 0U : i]))) {
                    return false;
                }
            }
        }
        return true;
    }

    static bool
    verify_created_entries(const MetaStore& requested,
                           std::span<const EntryId> selected_entries,
                           const TransferSourceSnapshot& after) noexcept
    {
        for (size_t index = 0U; index < selected_entries.size(); ++index) {
            const EntryId candidate_id = selected_entries[index];
            const Entry& candidate     = requested.entry(candidate_id);
            const MetaKeyView key      = named_key_view(candidate.key,
                                                        requested.arena());
            const std::span<const EntryId> actual = after.store.find_all(key);
            size_t expected_count                 = 0U;
            size_t ordinal                        = 0U;
            for (size_t other = 0U; other < selected_entries.size(); ++other) {
                if (compare_key(requested.arena(), candidate.key,
                                requested.entry(selected_entries[other]).key)
                    == 0) {
                    if (other < index) {
                        ++ordinal;
                    }
                    ++expected_count;
                }
            }
            if (actual.size() != expected_count || ordinal >= actual.size()
                || !named_value_equal(requested, candidate, after.store,
                                      after.store.entry(actual[ordinal]))) {
                return false;
            }
        }
        return true;
    }

    static ImageDimensions named_canvas(std::span<const std::byte> input,
                                        TransferTargetFormat kind) noexcept
    {
        // The native image canvas and primary TIFF IFD precede display
        // orientation. EXIF PixelXDimension may refer to a different image.
        QuickInfoOptions options;
        options.mode   = kind == TransferTargetFormat::Tiff
                             ? QuickInfoMode::ExifOnly
                             : QuickInfoMode::HeaderOnly;
        options.fields = QuickInfoFields::Dimensions;
        const auto header
            = read_image_quick_info(make_random_access_source_range(
                                        make_memory_random_access_source(input)),
                                    options);
        if (!header.ok())
            return {};
        return kind == TransferTargetFormat::Tiff
                   ? header.info.ifd0_dimensions
                   : header.info.header_dimensions;
    }

    static TransferStatus check_packet_target(std::span<const std::byte> input,
                                              TransferTargetFormat kind) noexcept
    {
        if (kind == TransferTargetFormat::Png)
            return detail::check_png_creation_layout(input);
        const ImageDimensions size = named_canvas(input, kind);
        if (!size.valid())
            return TransferStatus::Malformed;
        TransferTargetImageSpec spec;
        spec.has_dimensions = true;
        spec.width          = size.width;
        spec.height         = size.height;
        return validate_transfer_target_image_spec_for_edit(kind, input, spec);
    }

    static bool region_canvas_matches(std::span<const std::byte> input,
                                      TransferTargetFormat kind,
                                      const detail::NamedRegionBounds& bounds,
                                      bool iptc, bool mwg,
                                      uint32_t* failed) noexcept
    {
        const bool absolute = iptc
                              && bounds.minimum_width.field
                                     != kInvalidMetadataCreationFieldIndex;
        if (!absolute && !mwg)
            return true;
        const auto size = named_canvas(input, kind);
        if (!size.valid()) {
            *failed = absolute ? bounds.minimum_width.field
                               : bounds.applied_width.field;
            return false;
        }
        if (absolute
            && (size.width < bounds.minimum_width.pixels
                || size.height < bounds.minimum_height.pixels)) {
            *failed = size.width < bounds.minimum_width.pixels
                          ? bounds.minimum_width.field
                          : bounds.minimum_height.field;
            return false;
        }
        if (mwg
            && (size.width != bounds.applied_width.pixels
                || size.height != bounds.applied_height.pixels)) {
            *failed = size.width != bounds.applied_width.pixels
                          ? bounds.applied_width.field
                          : bounds.applied_height.field;
            return false;
        }
        return true;
    }

    using CommentList = std::vector<std::span<const std::byte>>;

    static CommentList comment_payloads(const MetaStore& store)
    {
        CommentList payloads;
        const auto ids = store.find_all(make_comment_key_view());
        payloads.reserve(ids.size());
        for (const auto id : ids)
            payloads.push_back(
                store.arena().span(store.entry(id).value.data.span));
        return payloads;
    }

    static bool same_comments(const CommentList& a,
                              const CommentList& b) noexcept
    {
        if (a.size() != b.size())
            return false;
        for (size_t i = 0U; i < a.size(); ++i)
            if (!bytes_equal(a[i], b[i]))
                return false;
        return true;
    }

    static size_t append_comments(const CommentList& comments,
                                  PreparedTransferBundle* bundle)
    {
        size_t bytes = 0U;
        bundle->blocks.reserve(bundle->blocks.size() + comments.size());
        for (const auto payload : comments) {
            PreparedTransferBlock block;
            block.order = static_cast<uint32_t>(bundle->blocks.size());
            block.route = "jpeg:com";
            block.payload.assign(payload.begin(), payload.end());
            bytes += payload.size() + 4U;
            bundle->blocks.push_back(std::move(block));
        }
        return bytes;
    }

    static TransferStatus serialize_comments(const CommentList& comments,
                                             std::vector<std::byte>* frames)
    {
        PreparedTransferBundle bundle;
        frames->resize(append_comments(comments, &bundle));
        if (comments.empty())
            return TransferStatus::Ok;
        SpanTransferByteWriter writer(*frames);
        const auto written = write_prepared_bundle_jpeg(bundle, writer);
        if (written.status != TransferStatus::Ok)
            return written.status;
        if (written.errors != 0U || written.emitted != comments.size()
            || writer.bytes_written() != frames->size())
            return TransferStatus::InternalError;
        return TransferStatus::Ok;
    }

    static MetadataCreateOnlyResult
    finish_png_text(std::span<const std::byte> input,
                    const MetaStore& requested, bool synchronize,
                    const MetadataCreateOnlyResult& previous,
                    std::vector<std::byte>* output) noexcept
    {
        MetadataCreateOnlyResult edited
            = detail::create_png_text_only(input, requested, synchronize,
                                           output);
        edited.named = previous.named;
        if (edited.ok()) {
            edited.created += previous.created;
            edited.preserved += previous.preserved;
            edited.rejected += previous.rejected;
        }
        return edited;
    }

    static bool only_keys(const MetaStore& store, MetaKeyKind kind) noexcept
    {
        for (const auto& entry : store.entries())
            if (entry.key.kind != kind)
                return false;
        return true;
    }

    // JPEG XMP, IIM and comment edits verify complete EXIF segments by
    // byte comparison. Removal has selectors but no requested values, and
    // synchronization may select native peers as well as the named field.
    static bool jpeg_non_exif_request(const NamedEditPlan& work) noexcept
    {
        if (!work.png.empty())
            return false;
        for (const auto& field : work.fields) {
            for (const auto& target : field.targets) {
                if (target.kind != MetaKeyKind::XmpProperty
                    && target.kind != MetaKeyKind::IptcDataset)
                    return false;
            }
        }
        for (const auto& entry : work.requested.entries()) {
            if (entry.key.kind != MetaKeyKind::XmpProperty
                && entry.key.kind != MetaKeyKind::IptcDataset
                && entry.key.kind != MetaKeyKind::Comment)
                return false;
        }
        return true;
    }

    // Skip just the markers created or reserialized by this operation. The
    // remaining byte runs can have different lengths on the two sides.
    struct JpegOutsideEdits final {
        std::span<const std::byte> bytes;
        std::span<const TransferSourceRawCarrier> carriers;
        bool skip_xmp;
        bool skip_comments;
        bool skip_iptc;
        size_t decoded_iptc_resources;
        size_t position = 0U;

        bool next(std::span<const std::byte>* run) noexcept
        {
            while (!carriers.empty()) {
                const ContainerBlockRef& block = carriers.front().block;
                carriers                       = carriers.subspan(1U);
                const bool comment = block.kind == ContainerBlockKind::Comment;
                const bool xmp     = block.kind == ContainerBlockKind::Xmp
                                 || block.kind
                                        == ContainerBlockKind::XmpExtended;
                const bool irb = block.kind == ContainerBlockKind::PhotoshopIrB;
                if (!(skip_xmp && xmp) && !(skip_comments && comment)
                    && !(skip_iptc && irb))
                    continue;
                const uint32_t marker = irb ? 0xFFEDU
                                            : (comment ? 0xFFFEU : 0xFFE1U);
                if (block.format != ContainerFormat::Jpeg || block.id != marker
                    || block.outer_offset < position
                    || block.outer_offset > bytes.size()
                    || block.outer_size < 4U
                    || block.outer_size > bytes.size() - block.outer_offset) {
                    return false;
                }
                const size_t start = static_cast<size_t>(block.outer_offset);
                *run               = bytes.subspan(position, start - position);
                position = start + static_cast<size_t>(block.outer_size);
                if (!run->empty()) {
                    return true;
                }
            }
            *run     = bytes.subspan(position);
            position = bytes.size();
            return true;
        }
    };

    // A mixed APP13 may split into an IIM-only marker and a residual
    // Photoshop marker. Check every non-IIM resource, including its name,
    // padding and order, before excluding APP13 from the prefix comparison.
    static bool next_photoshop_residual(JpegOutsideEdits* image,
                                        std::vector<std::byte>* scratch,
                                        std::span<const std::byte>* out) noexcept
    {
        while (!image->carriers.empty()) {
            const auto& block = image->carriers.front().block;
            image->carriers   = image->carriers.subspan(1U);
            if (block.kind != ContainerBlockKind::PhotoshopIrB)
                continue;
            if (block.outer_offset > image->bytes.size()
                || block.outer_size < 4U
                || block.outer_size > image->bytes.size() - block.outer_offset)
                return false;
            const auto payload = image->bytes.subspan(
                static_cast<size_t>(block.outer_offset) + 4U,
                static_cast<size_t>(block.outer_size) - 4U);
            JpegPhotoshopIptcInfo info;
            if (!inspect_jpeg_photoshop_iptc(payload, &info)
                || info.iptc_resources > image->decoded_iptc_resources)
                return false;
            image->decoded_iptc_resources -= info.iptc_resources;
            if (!info.iptc_resources) {
                *out = payload;
                return true;
            }
            if (info.other_resources) {
                scratch->resize(info.retained_payload_size);
                copy_jpeg_photoshop_without_iptc(payload, *scratch);
                *out = *scratch;
                return true;
            }
        }
        *out = {};
        // Never move a Photoshop dataset nested in EXIF into JPEG APP13.
        return image->decoded_iptc_resources == 0U;
    }

    static bool same_photoshop_residuals(JpegOutsideEdits a,
                                         JpegOutsideEdits b) noexcept
    {
        std::vector<std::byte> first, second;
        for (;;) {
            std::span<const std::byte> left, right;
            if (!next_photoshop_residual(&a, &first, &left)
                || !next_photoshop_residual(&b, &second, &right)
                || !bytes_equal(left, right))
                return false;
            if (left.empty())
                return true;
        }
    }

    static bool jpeg_bytes_preserved(JpegOutsideEdits before,
                                     JpegOutsideEdits after, bool check_prefix,
                                     const detail::JpegMpfRewrite& mpf) noexcept
    {
        size_t before_scan = 0U;
        size_t after_scan  = 0U;
        if (!jpeg_scan_start(before.bytes, &before_scan)
            || !jpeg_scan_start(after.bytes, &after_scan)
            || !bytes_equal(before.bytes.subspan(before_scan),
                            after.bytes.subspan(after_scan))) {
            return false;
        }
        if (!check_prefix)
            return true;

        before.bytes     = before.bytes.first(before_scan);
        after.bytes      = after.bytes.first(after_scan);
        if (before.skip_iptc && !same_photoshop_residuals(before, after))
            return false;
        bool check_table = !mpf.table.empty();
        std::span<const std::byte> left;
        std::span<const std::byte> right;
        for (;;) {
            if ((left.empty() && !before.next(&left))
                || (right.empty() && !after.next(&right))) {
                return false;
            }
            size_t count = std::min(left.size(), right.size());
            if (count == 0U) {
                return left.empty() && right.empty() && !check_table;
            }
            // The MP Entry array is contiguous in APP2. Compare the exact
            // planned replacement at its source position, never the entire
            // carrier as an unchecked exception.
            const size_t offset = static_cast<size_t>(left.data()
                                                      - before.bytes.data());
            if (check_table && mpf.input_offset == offset) {
                if (mpf.table.size() > count
                    || !bytes_equal(mpf.table, right.first(mpf.table.size())))
                    return false;
                count       = mpf.table.size();
                check_table = false;
            } else {
                if (check_table && mpf.input_offset > offset)
                    count = std::min(count, mpf.input_offset - offset);
                if (!bytes_equal(left.first(count), right.first(count)))
                    return false;
            }
            left  = left.subspan(count);
            right = right.subspan(count);
        }
    }

    static MetadataCreateOnlyResult
    select_missing_fields(const TransferSourceSnapshot& source,
                          NamedEditPlan& work, bool synchronize,
                          std::vector<EntryId>& selected_entries,
                          MetadataCreateOnlyResult result)
    {
        const auto& requested = work.requested;
        auto& operations      = work.operations;
        bool existing_iptc    = false;
        for (const Entry& entry : source.store.entries()) {
            if (entry.key.kind == MetaKeyKind::IptcDataset
                && !(entry.key.data.iptc_dataset.record == 1U
                     && entry.key.data.iptc_dataset.dataset == 90U)) {
                existing_iptc = true;
            }
        }
        size_t requested_entry_count = requested.entries().size();
        operations.reserve(requested_entry_count);
        std::vector<EntryId> candidate_entries;
        candidate_entries.reserve(requested_entry_count);
        for (size_t index = 0U; index < requested_entry_count; ++index) {
            const Entry& candidate = requested.entries()[index];
            if (candidate.key.kind == MetaKeyKind::Comment
                || candidate.key.kind == MetaKeyKind::PngText)
                continue;
            const MetaKeyView candidate_key = named_key_view(candidate.key,
                                                             requested.arena());
            const bool exact_key_present
                = !source.store.find_all(candidate_key).empty();
            if (candidate_is_blocked(candidate, requested, source)) {
                if (!exact_key_present) {
                    // Adding only the other carrier would publish a partial
                    // list, timestamp or reference/value pair.
                    if (synchronize) {
                        result.status
                            = MetadataCreateOnlyStatus::IncompatibleMetadata;
                        result.transfer_status = TransferStatus::Unsupported;
                        return result;
                    }
                    ++result.rejected;
                }
                continue;
            }
            candidate_entries.push_back(static_cast<EntryId>(index));
        }

        bool selected_non_ascii_iptc = false;
        for (const EntryId id : candidate_entries) {
            const Entry& candidate = requested.entry(id);
            if (candidate.key.kind == MetaKeyKind::IptcDataset
                && !(candidate.key.data.iptc_dataset.record == 1U
                     && candidate.key.data.iptc_dataset.dataset == 90U)
                && named_value_has_non_ascii(candidate, requested.arena())) {
                selected_non_ascii_iptc = true;
            }
        }

        bool new_non_ascii_iptc = false;
        for (const EntryId id : candidate_entries) {
            const Entry& candidate = requested.entry(id);
            const bool charset_marker
                = candidate.key.kind == MetaKeyKind::IptcDataset
                  && candidate.key.data.iptc_dataset.record == 1U
                  && candidate.key.data.iptc_dataset.dataset == 90U;
            if (charset_marker && !selected_non_ascii_iptc) {
                ++result.rejected;
                continue;
            }
            MetadataAuthoringEntry authored;
            if (!named_authoring_view(candidate, requested.arena(), &authored)) {
                result.status = MetadataCreateOnlyStatus::IncompatibleMetadata;
                result.transfer_status = TransferStatus::Unsupported;
                return result;
            }
            operations.push_back(make_add_operation(authored));
            selected_entries.push_back(id);
            if (candidate.key.kind == MetaKeyKind::IptcDataset) {
                work.has_iptc = true;
                if (!charset_marker) {
                    new_non_ascii_iptc
                        = new_non_ascii_iptc
                          || named_value_has_non_ascii(candidate,
                                                       requested.arena());
                }
            }
        }

        if (existing_iptc && new_non_ascii_iptc
            && !named_iptc_utf8(source.store)) {
            result.status = MetadataCreateOnlyStatus::IncompatibleMetadata;
            result.transfer_status = TransferStatus::Unsupported;
            return result;
        }
        return result;
    }

    static MetadataCreateOnlyResult
    check_creation_peers(const MetaStore& source, const MetaStore& requested,
                         bool synchronize, MetadataCreateOnlyResult result)
    {
        for (const Entry& old_entry : source.entries()) {
            for (const Entry& candidate : requested.entries()) {
                if (candidate.key.kind == MetaKeyKind::Comment
                    || candidate.key.kind == MetaKeyKind::PngText)
                    continue;
                if (candidate_key_or_group_matches(candidate.key,
                                                   requested.arena(), old_entry,
                                                   source.arena())) {
                    if (synchronize) {
                        // Every member already present in a participating native
                        // group must agree before its other carriers can be added.
                        const auto key     = named_key_view(old_entry.key,
                                                            source.arena());
                        const auto old_ids = source.find_all(key);
                        const auto wanted  = requested.find_all(key);
                        bool matches       = !old_ids.empty()
                                       && old_ids.size() == wanted.size();
                        if (matches
                            && &source.entry(old_ids.front()) == &old_entry) {
                            for (size_t i = 0U; i < wanted.size(); ++i) {
                                if (!named_value_equal(
                                        requested, requested.entry(wanted[i]),
                                        source, source.entry(old_ids[i]))) {
                                    matches = false;
                                    break;
                                }
                            }
                        }
                        if (!matches) {
                            result.status
                                = MetadataCreateOnlyStatus::IncompatibleMetadata;
                            result.transfer_status = TransferStatus::Unsupported;
                            return result;
                        }
                    }
                    ++result.preserved;
                    break;
                }
            }
        }
        return result;
    }

}  // namespace detail

MetadataCreateOnlyResult
create_metadata_text_frames(ContainerFormat format,
                            std::span<const MetadataAssignment> fields,
                            std::vector<std::byte>* output,
                            const MetadataNamedOptions& options) noexcept
{
    using namespace detail;
    MetadataCreateOnlyResult result;
    if (!output) {
        result.status = MetadataCreateOnlyStatus::NullOutput;
        return result;
    }
    MetaStore requested;
    result.named = create_named_metadata(fields, &requested, options);
    if (!result.named.ok()) {
        result.status       = MetadataCreateOnlyStatus::NamedCreationFailed;
        result.failed_field = result.named.failed_field;
        return result;
    }
    if (format != ContainerFormat::Jpeg && format != ContainerFormat::Png) {
        result.status          = MetadataCreateOnlyStatus::UnsupportedFormat;
        result.transfer_status = TransferStatus::Unsupported;
        return result;
    }
    const bool jpeg = format == ContainerFormat::Jpeg;
    if (!only_keys(requested,
                   jpeg ? MetaKeyKind::Comment : MetaKeyKind::PngText)) {
        result.status          = MetadataCreateOnlyStatus::IncompatibleMetadata;
        result.transfer_status = TransferStatus::Unsupported;
        return result;
    }
    std::vector<std::byte> staged;
    if (jpeg) {
        result.transfer_status = serialize_comments(comment_payloads(requested),
                                                    &staged);
        if (result.transfer_status != TransferStatus::Ok) {
            result.status = MetadataCreateOnlyStatus::PreparationFailed;
            return result;
        }
    } else if (!detail::serialize_png_text_chunks(requested, &staged)) {
        result.status          = MetadataCreateOnlyStatus::PreparationFailed;
        result.transfer_status = TransferStatus::InternalError;
        return result;
    }
    *output        = std::move(staged);
    result.created = result.named.entries_created;
    return result;
}

static MetadataCreateOnlyResult
change_image(std::span<const std::byte> input,
             std::span<const MetadataAssignment> fields,
             std::vector<std::byte>* output,
             const MetadataNamedOptions& options, detail::NamedEditPlan& work,
             MetadataNamedEditMode mode, MetadataNamedEditResult* edit) noexcept
{
    using namespace detail;
    MetadataCreateOnlyResult result;
    if (!output) {
        result.status = MetadataCreateOnlyStatus::NullOutput;
        return result;
    }

    TransferTargetFormat kind = TransferTargetFormat::Jpeg;
    const bool recognized     = identify_target(input, &kind);
    const bool native_iptc    = kind == TransferTargetFormat::Jpeg
                             || kind == TransferTargetFormat::Tiff
                             || kind == TransferTargetFormat::Psd;
    auto& requested         = work.requested;
    auto& region_bounds     = work.bounds;
    auto& exif_requirements = work.exif;
    if (edit) {
        *edit = prepare_named_edits(mode, fields, options, native_iptc, &work);
        if (!edit->ok())
            return result;
    } else {
        result.named = detail::build_named_store(fields, &requested, options,
                                                 &region_bounds, native_iptc,
                                                 &exif_requirements);
        if (!result.named.ok()) {
            result.status       = MetadataCreateOnlyStatus::NamedCreationFailed;
            result.failed_field = result.named.failed_field;
            return result;
        }
    }

    if (!recognized) {
        result.status          = MetadataCreateOnlyStatus::UnsupportedFormat;
        result.transfer_status = TransferStatus::Unsupported;
        return result;
    }

    if (!edit && kind == TransferTargetFormat::Png
        && only_keys(requested, MetaKeyKind::PngText)) {
        return finish_png_text(input, requested, options.synchronize, result,
                               output);
    }
    const bool packet_target = kind != TransferTargetFormat::Jpeg
                               && kind != TransferTargetFormat::Tiff;
    if (packet_target) {
        result.transfer_status = check_packet_target(input, kind);
        if (result.transfer_status != TransferStatus::Ok) {
            result.status = result.transfer_status == TransferStatus::UnsafeData
                                ? MetadataCreateOnlyStatus::UnsafeCarrier
                                : MetadataCreateOnlyStatus::InputReadFailed;
            return result;
        }
    }

    ReadTransferSourceSnapshotOptions read_options;
    read_options.decode_makernote = kind != TransferTargetFormat::Jpeg
                                    || !jpeg_non_exif_request(work);
    read_options.preserve_custom_xmp_structures = true;
    read_options.preserve_raw_carriers          = true;
    ReadTransferSourceSnapshotBytesResult read
        = read_named_edit_snapshot(input, read_options, kind);
    if (read.status != TransferStatus::Ok) {
        result.status          = MetadataCreateOnlyStatus::InputReadFailed;
        result.transfer_status = read.status;
        return result;
    }
    if (read.snapshot.raw_carrier_bytes_truncated) {
        result.status          = MetadataCreateOnlyStatus::UnsafeCarrier;
        result.transfer_status = TransferStatus::LimitExceeded;
        return result;
    }

    if (edit) {
        *edit = plan_named_edits(read.snapshot.store, mode, fields, options,
                                 native_iptc, &work);
        if (!edit->ok())
            return result;
        if ((work.comment != kInvalidMetadataCreationFieldIndex
             && kind != TransferTargetFormat::Jpeg)
            || (!work.png.empty() && kind != TransferTargetFormat::Png)) {
            result.status = MetadataCreateOnlyStatus::IncompatibleMetadata;
            result.transfer_status = TransferStatus::Unsupported;
            return result;
        }
    } else {
        const auto context = detail::finish_named_exif_request(
            exif_requirements, read.snapshot.store, fields, &requested);
        if (!context.ok()) {
            result.failed_field = context.failed_field;
            result.status = MetadataCreateOnlyStatus::IncompatibleMetadata;
            result.transfer_status = TransferStatus::Unsupported;
            return result;
        }
    }
    bool has_gps_request = false;
    bool has_png_text    = false;
    for (const Entry& entry : requested.entries()) {
        if (kind == TransferTargetFormat::Jpeg
            && entry.key.kind == MetaKeyKind::Comment)
            continue;
        if (kind == TransferTargetFormat::Png
            && entry.key.kind == MetaKeyKind::PngText) {
            has_png_text = !edit;
            continue;
        }
        if (!key_is_supported(entry.key)
            || (!native_iptc && entry.key.kind == MetaKeyKind::IptcDataset)) {
            result.status = MetadataCreateOnlyStatus::IncompatibleMetadata;
            result.transfer_status = TransferStatus::Unsupported;
            return result;
        }
        if (entry.key.kind == MetaKeyKind::ExifTag
            && arena_string(requested.arena(), entry.key.data.exif_tag.ifd)
                   == "gpsifd") {
            has_gps_request = true;
        }
    }
    if (!target_gps_version_is_compatible(read.snapshot.store,
                                          has_gps_request)) {
        result.status          = MetadataCreateOnlyStatus::IncompatibleMetadata;
        result.transfer_status = TransferStatus::Unsupported;
        return result;
    }

    for (const TransferSourceRawCarrier& carrier : read.snapshot.raw_carriers) {
        if (carrier.semantic_kind == TransferBlockKind::C2pa) {
            result.status          = MetadataCreateOnlyStatus::UnsafeCarrier;
            result.transfer_status = TransferStatus::UnsafeData;
            return result;
        }
        if (carrier.semantic_kind == TransferBlockKind::Jumbf
            && kind != TransferTargetFormat::Jpeg) {
            result.status          = MetadataCreateOnlyStatus::UnsafeCarrier;
            result.transfer_status = TransferStatus::Unsupported;
            return result;
        }
    }

    // A desired COM route replaces all original comments, including those
    // after SOS. Only request that route when the primary image has none.
    const auto comments = edit ? CommentList {} : comment_payloads(requested);
    CommentList original_comments;
    if (!comments.empty()) {
        result.transfer_status
            = detail::collect_jpeg_comments(input, &original_comments);
        if (result.transfer_status != TransferStatus::Ok) {
            result.status = MetadataCreateOnlyStatus::InputReadFailed;
            return result;
        }
        if (options.synchronize && !original_comments.empty()
            && !same_comments(comments, original_comments)) {
            result.status = MetadataCreateOnlyStatus::IncompatibleMetadata;
            result.transfer_status = TransferStatus::Unsupported;
            return result;
        }
        result.preserved = static_cast<uint32_t>(original_comments.size());
    }
    const bool add_comments = !comments.empty() && original_comments.empty();

    auto& operations = work.operations;
    std::vector<EntryId> selected_entries;
    selected_entries.reserve(requested.entries().size());
    if (edit) {
        for (EntryId id = 0U; id < requested.entries().size(); ++id)
            if (key_is_supported(requested.entry(id).key))
                selected_entries.push_back(id);
    } else {
        result = select_missing_fields(read.snapshot, work, options.synchronize,
                                       selected_entries, result);
        if (!result.ok())
            return result;
    }

    bool has_exif             = work.has_exif;
    bool has_xmp              = work.has_xmp;
    const bool has_iptc       = work.has_iptc;
    bool add_iptc_regions     = false;
    bool add_mwg_regions      = false;
    bool add_subject_area     = false;
    bool add_subject_location = false;
    for (const auto id : selected_entries) {
        const auto& candidate = requested.entry(id);
        if (candidate.key.kind == MetaKeyKind::ExifTag) {
            has_exif = true;
            add_subject_area |= candidate.key.data.exif_tag.tag == 0x9214U;
            add_subject_location |= candidate.key.data.exif_tag.tag == 0xa214U;
        } else if (candidate.key.kind == MetaKeyKind::XmpProperty) {
            has_xmp = true;
            const auto& prop = candidate.key.data.xmp_property;
            const auto uri   = arena_string(requested.arena(), prop.schema_ns);
            const auto path  = arena_string(requested.arena(),
                                            prop.property_path);
            add_iptc_regions |= uri == detail::kNamedIptcExt
                                && path.starts_with("ImageRegion[");
            add_mwg_regions |= uri == detail::kNamedMwg && path == "Regions";
        }
    }

    if (add_subject_area || add_subject_location) {
        const auto size = named_canvas(input, kind);
        for (const auto* subject :
             { add_subject_area ? &exif_requirements.area : nullptr,
               add_subject_location ? &exif_requirements.location : nullptr }) {
            if (subject
                && (!size.valid() || subject->right > size.width
                    || subject->bottom > size.height)) {
                result.failed_field = subject->field;
                result.status = MetadataCreateOnlyStatus::IncompatibleMetadata;
                result.transfer_status = TransferStatus::Unsupported;
                return result;
            }
        }
    }
    if (!region_canvas_matches(input, kind, region_bounds, add_iptc_regions,
                               add_mwg_regions, &result.failed_field)) {
        result.status          = MetadataCreateOnlyStatus::IncompatibleMetadata;
        result.transfer_status = TransferStatus::Unsupported;
        return result;
    }
    if (selected_carrier_has_uncertain_entries(read.snapshot, has_exif, has_xmp,
                                               has_iptc)) {
        result.status          = MetadataCreateOnlyStatus::UnsafeCarrier;
        result.transfer_status = TransferStatus::UnsafeData;
        return result;
    }
    bool linked_xmp = false;
    if (has_xmp && kind == TransferTargetFormat::Jpeg) {
        for (const TransferSourceRawCarrier& carrier :
             read.snapshot.raw_carriers) {
            if (carrier.block.kind == ContainerBlockKind::XmpExtended) {
                linked_xmp = true;
                break;
            }
        }
    }

    if (!edit) {
        result = check_creation_peers(read.snapshot.store, requested,
                                      options.synchronize, result);
        if (!result.ok())
            return result;
    }

    if (operations.empty() && !add_comments) {
        if (edit)
            return result;
        if (has_png_text)
            return finish_png_text(input, requested, options.synchronize,
                                   result, output);
        std::vector<std::byte> staged(input.begin(), input.end());
        *output = std::move(staged);
        return result;
    }

    const bool can_index = kind == TransferTargetFormat::Jpeg
                           || kind == TransferTargetFormat::Jp2;
    bool preserve_xml          = false;
    XmpPortableProfile profile = XmpPortableProfile::Compatibility;
    if (has_xmp && !linked_xmp)
        profile = detail::xmp_profile_for_existing_names(
            read.snapshot.store, can_index ? &preserve_xml : nullptr);
    bool indexed_xmp
        = linked_xmp
          || (has_xmp && can_index
              && (preserve_xml || needs_xmp_index(read.snapshot.store)));
    if (!selected_raw_carriers_are_complete(read.snapshot, read.read, has_exif,
                                            has_xmp, has_iptc, linked_xmp)
        || (indexed_xmp
            && (read.read.scan.status != ScanStatus::Ok
                || read.read.payload.status != PayloadStatus::Ok))) {
        result.status          = MetadataCreateOnlyStatus::UnsafeCarrier;
        result.transfer_status = TransferStatus::UnsafeData;
        return result;
    }
    if (kind == TransferTargetFormat::Tiff
        && (tiff_has_unsupported_raw_layout(read.snapshot.store)
            || !same_tiff_raster(input, read.snapshot.store, input,
                                 read.snapshot.store))) {
        result.status          = MetadataCreateOnlyStatus::UnsafeCarrier;
        result.transfer_status = TransferStatus::Unsupported;
        return result;
    }

    // A same-image IIM edit on JPEG does not re-author the camera
    // directories. Verify untouched segments directly after the write.
    const bool packet_only = kind != TransferTargetFormat::Tiff && !has_exif
                             && (!has_iptc
                                 || kind == TransferTargetFormat::Jpeg);
    size_t source_iptc_resources = 0U;
    TransferSourceSnapshot editorial;
    if (packet_only) {
        if (has_iptc) {
            if (!matches_photoshop_iptc(read.snapshot.store,
                                        source_iptc_resources)
                || !copy_editorial_fields(read.snapshot.store, has_xmp,
                                          &editorial.store)
                || !validate_store(editorial.store).ok()) {
                result.status = MetadataCreateOnlyStatus::UnsafeCarrier;
                result.transfer_status = TransferStatus::UnsafeData;
                return result;
            }
        } else if (has_xmp
                   && !extract_xmp_store(read.snapshot.store, &editorial.store)
                           .ok()) {
            result.status          = MetadataCreateOnlyStatus::UnsafeCarrier;
            result.transfer_status = TransferStatus::UnsafeData;
            return result;
        }
    }
    const auto& base = packet_only ? editorial : read.snapshot;
    PreparedTransferBundle bundle;
    TransferSourceSnapshot merged_snapshot;
    NamedCarrierRemovals removed;
    bool ifd0_overlay = false;
    if (!operations.empty()) {
        MetadataTypedEditingOptions edit_options;
        edit_options.add_policy = MetadataTypedEditingAddPolicy::Append;
        MetadataTypedEditingResult edited
            = edit_metadata_typed(base.store, operations,
                                  &merged_snapshot.store, edit_options);
        if (has_exif
            && edited.status == MetadataTypedEditingStatus::ValidationFailed
            && edited.failed_operation_index
                   == kInvalidMetadataEditingOperationIndex) {
            MetaStore peers;
            if (make_ifd0_overlay_base(base.store, kind, operations, &peers)) {
                edited       = edit_metadata_typed(peers, operations,
                                                   &merged_snapshot.store,
                                                   edit_options);
                ifd0_overlay = true;
            }
        }
        if (!edited.ok()
            || ((!edit || ifd0_overlay)
                && edited.entries_added != operations.size())) {
            result.status          = MetadataCreateOnlyStatus::EditFailed;
            result.transfer_status = TransferStatus::InternalError;
            return result;
        }

        if (edit) {
            edit->added   = edited.entries_added;
            edit->removed = edited.entries_removed;
        }
        PrepareTransferRequest request;
        request.target_format = kind;
        // Orientation describes how to present these unchanged pixels. The
        // transfer serializer accepts it only as a fact of the target image.
        for (const auto id : selected_entries) {
            const auto& entry = requested.entry(id);
            if (entry.key.kind == MetaKeyKind::ExifTag
                && entry.key.data.exif_tag.tag == 0x0112U
                && arena_string(requested.arena(), entry.key.data.exif_tag.ifd)
                       == "ifd0") {
                if (kind == TransferTargetFormat::Psd) {
                    result.status
                        = MetadataCreateOnlyStatus::IncompatibleMetadata;
                    result.transfer_status = TransferStatus::Unsupported;
                    return result;
                }
                request.target_image_spec.has_orientation = true;
                request.target_image_spec.orientation = static_cast<uint16_t>(
                    entry.value.data.u64);
            }
        }
        if (edit && mode == MetadataNamedEditMode::Remove)
            removed = last_fields(merged_snapshot.store, kind, work);
        request.include_exif_app1    = has_exif && !removed.exif;
        request.include_iptc_app13   = has_iptc && !removed.iptc;
        request.include_icc_app2     = false;
        request.xmp_project_exif     = false;
        request.xmp_project_iptc     = false;
        request.xmp_include_existing = true;
        if (has_xmp && !indexed_xmp) {
            request.xmp_portable_profile = profile;
            if (!options.xmp_namespaces.empty())
                request.xmp_preferred_prefixes.assign(
                    options.xmp_namespaces.begin(),
                    options.xmp_namespaces.end());
        }
        request.include_xmp_app1 = has_xmp && !removed.xmp && !indexed_xmp;
        request.xmp_existing_namespace_policy
            = XmpExistingNamespacePolicy::PreserveCustom;
        request.xmp_existing_standard_namespace_policy
            = XmpExistingStandardNamespacePolicy::PreserveAll;
        request.loss_policy = TransferLossPolicy::Preserve;
        // This is the same image. Leave APP11 in place instead of preparing a
        // second copy of the target's own boxes as donor metadata.
        request.raw_carrier_passthrough_mode
            = TransferRawCarrierPassthroughMode::Disabled;

        bundle.target_format = kind;
        PrepareTransferResult prepared;
        if (request.include_exif_app1 || request.include_xmp_app1
            || request.include_iptc_app13)
            prepared = detail::prepare_create_only_snapshot(merged_snapshot,
                                                            request, &bundle);
        if (kind == TransferTargetFormat::Psd && request.include_xmp_app1
            && read.read.scan.status == ScanStatus::Ok
            && read.read.payload.status == PayloadStatus::Ok
            && read.read.xmp.status == XmpDecodeStatus::Ok
            && only_psd_color_space_loss(merged_snapshot.store, prepared)) {
            indexed_xmp              = true;
            request.include_xmp_app1 = false;
            bundle                   = {};
            bundle.target_format     = kind;
            prepared                 = {};
            if (request.include_exif_app1 || request.include_iptc_app13)
                prepared = detail::prepare_create_only_snapshot(merged_snapshot,
                                                                request,
                                                                &bundle);
        }
        if (prepared.status != TransferStatus::Ok || prepared.errors != 0U
            || prepared.property_report.truncated) {
            result.status = MetadataCreateOnlyStatus::PreparationFailed;
            result.transfer_status = prepared.status == TransferStatus::Ok
                                         ? TransferStatus::Unsupported
                                         : prepared.status;
            return result;
        }
        if (indexed_xmp) {
            result.transfer_status = detail::prepare_indexed_xmp(
                input, read.snapshot, operations, merged_snapshot.store,
                options.xmp_namespaces, removed.xmp, &bundle);
            if (result.transfer_status != TransferStatus::Ok) {
                result.status = MetadataCreateOnlyStatus::UnsafeCarrier;
                return result;
            }
        }
        if (removed.iptc)
            bundle.remove_existing_iptc = true;
        if (kind == TransferTargetFormat::Jpeg
            || kind == TransferTargetFormat::Png
            || kind == TransferTargetFormat::Webp) {
            bundle.remove_existing_exif |= removed.exif;
            bundle.remove_existing_xmp |= removed.xmp;
        } else if (kind == TransferTargetFormat::Psd && removed.exif) {
            PreparedTransferBlock block;
            block.kind  = TransferBlockKind::Exif;
            block.route = "psd:remove-exif";
            block.order = static_cast<uint32_t>(bundle.blocks.size());
            bundle.blocks.push_back(std::move(block));
        }
        if (kind == TransferTargetFormat::Tiff) {
            bundle.tiff_merge_existing_exif = true;
            bundle.tiff_merge_existing_gps  = true;
        } else if (has_exif && !bundle.remove_existing_exif
                   && (!edit || edit->removed == 0U)) {
            // Creation edits the same image. Preserve existing camera
            // fields that a cross-image transfer would deliberately omit.
            bundle.overlay_existing_exif = true;
        }
    }
    if (add_comments)
        append_comments(comments, &bundle);

    std::vector<std::byte> staged;
    detail::JpegMpfRewrite mpf;
    if (kind == TransferTargetFormat::Jpeg) {
        const JpegEditPlan plan = plan_prepared_bundle_jpeg_edit(input, bundle);
        if (plan.status != TransferStatus::Ok) {
            result.status          = MetadataCreateOnlyStatus::EditFailed;
            result.transfer_status = plan.status;
            return result;
        }
        const EmitTransferResult applied
            = detail::apply_jpeg_edit_with_mpf(input, bundle, plan, &staged,
                                               packet_only ? &mpf : nullptr);
        if (applied.status != TransferStatus::Ok) {
            result.status          = MetadataCreateOnlyStatus::EditFailed;
            result.transfer_status = applied.status;
            return result;
        }
    } else if (kind == TransferTargetFormat::Tiff) {
        PlanTiffEditOptions tiff;
        tiff.strip_existing_xmp = removed.xmp;
        const TiffEditPlan plan = plan_prepared_bundle_tiff_edit(input, bundle,
                                                                 tiff);
        if (plan.status != TransferStatus::Ok) {
            result.status          = MetadataCreateOnlyStatus::EditFailed;
            result.transfer_status = plan.status;
            return result;
        }
        const EmitTransferResult applied
            = apply_prepared_bundle_tiff_edit(input, bundle, plan, &staged);
        if (applied.status != TransferStatus::Ok) {
            result.status          = MetadataCreateOnlyStatus::EditFailed;
            result.transfer_status = applied.status;
            return result;
        }
    } else if (kind == TransferTargetFormat::Psd) {
        ExecutePreparedTransferOptions apply;
        apply.edit_requested     = true;
        apply.strip_existing_xmp = removed.xmp;
        apply.edit_apply         = true;
        auto psd = execute_prepared_transfer(&bundle, input, apply);
        result.transfer_status = psd.edit_plan_status == TransferStatus::Ok
                                     ? psd.edit_apply.status
                                     : psd.edit_plan_status;
        if (result.transfer_status != TransferStatus::Ok
            || psd.edit_apply.errors != 0U || psd.edited_output.empty()
            || psd.edit_output_size != psd.edited_output.size()) {
            result.status = MetadataCreateOnlyStatus::EditFailed;
            if (result.transfer_status == TransferStatus::Ok)
                result.transfer_status = TransferStatus::InternalError;
            return result;
        }
        staged = std::move(psd.edited_output);
    } else {
        result.transfer_status
            = detail::apply_create_only_packet_edit(input, bundle, &staged,
                                                    removed);
        if (result.transfer_status != TransferStatus::Ok) {
            result.status = MetadataCreateOnlyStatus::EditFailed;
            return result;
        }
    }

    ReadTransferSourceSnapshotOptions verify_options = read_options;
    const ReadTransferSourceSnapshotBytesResult verified
        = read_named_edit_snapshot(staged, verify_options, kind);
    if (verified.status != TransferStatus::Ok
        || verified.snapshot.raw_carrier_bytes_truncated
        || (ifd0_overlay
            && (verified.read.exif.status != ExifDecodeStatus::Ok
                || !retained_exif_bytes(base, verified.snapshot)))
        || (indexed_xmp
            && !detail::verify_indexed_xmp(staged, verified, bundle,
                                           removed.xmp))
        || ((!edit || ifd0_overlay)
            && !verify_created_entries(requested, selected_entries,
                                       verified.snapshot))
        || !verify_preserved_entries(
            edit && !ifd0_overlay ? merged_snapshot : base, verified.snapshot,
            kind == TransferTargetFormat::Tiff, has_xmp, has_iptc,
            edit != nullptr, removed, indexed_xmp)) {
        result.status          = MetadataCreateOnlyStatus::VerificationFailed;
        result.transfer_status = verified.status == TransferStatus::Ok
                                     ? TransferStatus::Malformed
                                     : verified.status;
        return result;
    }
    if (kind == TransferTargetFormat::Jpeg) {
        size_t output_iptc_resources = 0U;
        CommentList after;
        if ((packet_only && has_iptc
             && !matches_photoshop_iptc(verified.snapshot.store,
                                        output_iptc_resources))
            || (!comments.empty()
                && (detail::collect_jpeg_comments(staged, &after)
                        != TransferStatus::Ok
                    || !same_comments(
                        add_comments ? comments : original_comments, after)))
            || !jpeg_bytes_preserved({ input, read.snapshot.raw_carriers,
                                       has_xmp, false, has_iptc,
                                       source_iptc_resources },
                                     { staged, verified.snapshot.raw_carriers,
                                       has_xmp, add_comments, has_iptc,
                                       output_iptc_resources },
                                     packet_only, mpf)) {
            result.status = MetadataCreateOnlyStatus::VerificationFailed;
            result.transfer_status = TransferStatus::UnsafeData;
            return result;
        }
    } else if (kind == TransferTargetFormat::Tiff) {
        if (!same_tiff_raster(input, read.snapshot.store, staged,
                              verified.snapshot.store)) {
            result.status = MetadataCreateOnlyStatus::VerificationFailed;
            result.transfer_status = TransferStatus::UnsafeData;
            return result;
        }
    } else {
        bool unchanged = false;
        if (kind == TransferTargetFormat::Png)
            unchanged = detail::verify_png_metadata_edit(input, staged,
                                                         has_exif, has_xmp,
                                                         removed)
                        && detail::check_png_creation_layout(staged)
                               == TransferStatus::Ok;
        else if (kind == TransferTargetFormat::Webp)
            unchanged = detail::verify_webp_metadata_edit(input, staged,
                                                          has_exif, has_xmp,
                                                          removed);
        else if (kind == TransferTargetFormat::Jp2)
            unchanged = detail::verify_jp2_metadata_edit(input, staged,
                                                         has_exif, has_xmp,
                                                         removed);
        else if (kind == TransferTargetFormat::Psd)
            unchanged = psd_edit_internal::verify_creation(input, staged,
                                                           has_exif, has_xmp,
                                                           has_iptc, removed);
        if (!unchanged) {
            result.status = MetadataCreateOnlyStatus::VerificationFailed;
            result.transfer_status = TransferStatus::UnsafeData;
            return result;
        }
    }

    result.created = static_cast<uint32_t>(
        operations.size() + (add_comments ? comments.size() : 0U));
    if (has_png_text)
        return finish_png_text(staged, requested, options.synchronize, result,
                               output);
    *output = std::move(staged);
    return result;
}

MetadataCreateOnlyResult
create_missing_metadata(std::span<const std::byte> input,
                        std::span<const MetadataAssignment> fields,
                        std::vector<std::byte>* output,
                        const MetadataNamedOptions& options) noexcept
{
    detail::NamedEditPlan work;
    return change_image(input, fields, output, options, work,
                        MetadataNamedEditMode::Add, nullptr);
}

namespace {
    MetadataNamedEditStatus edit_status(MetadataCreateOnlyStatus reason) noexcept
    {
        using From = MetadataCreateOnlyStatus;
        using To   = MetadataNamedEditStatus;
        switch (reason) {
        case From::Ok: return To::Ok;
        case From::NullOutput: return To::NullOutput;
        case From::UnsupportedFormat: return To::UnsupportedFormat;
        case From::NamedCreationFailed: return To::InvalidRequest;
        case From::InputReadFailed: return To::InputReadFailed;
        case From::UnsafeCarrier: return To::UnsafeCarrier;
        case From::IncompatibleMetadata: return To::IncompatibleMetadata;
        case From::PreparationFailed: return To::PreparationFailed;
        case From::EditFailed: return To::EditFailed;
        case From::VerificationFailed: return To::VerificationFailed;
        }
        return To::EditFailed;
    }

    MetadataNamedEditResult
    edit_comments(std::span<const std::byte> input,
                  const detail::NamedEditPlan& work, MetadataNamedEditMode mode,
                  std::vector<std::byte>* output) noexcept
    {
        using Mode   = MetadataNamedEditMode;
        using Status = MetadataNamedEditStatus;
        MetadataNamedEditResult result;
        detail::CommentList original;
        result.transfer_status = detail::collect_jpeg_comments(input,
                                                               &original);
        if (result.transfer_status != TransferStatus::Ok) {
            result.status = Status::InputReadFailed;
            return result;
        }
        if ((mode == Mode::Add && !original.empty())
            || ((mode == Mode::Remove || mode == Mode::Replace)
                && original.empty())) {
            result.status       = original.empty() ? Status::Missing
                                                   : Status::AlreadyExists;
            result.failed_field = work.comment;
            return result;
        }
        const auto added = detail::comment_payloads(work.requested);
        std::vector<std::byte> frames;
        result.transfer_status = detail::serialize_comments(added, &frames);
        if (result.transfer_status != TransferStatus::Ok) {
            result.status = Status::PreparationFailed;
            return result;
        }
        const bool keep = mode == Mode::Append || mode == Mode::Add;
        std::vector<std::byte> staged;
        result.transfer_status = detail::rewrite_jpeg_comments(input, frames,
                                                               keep, &staged);
        if (result.transfer_status != TransferStatus::Ok) {
            result.status = result.transfer_status == TransferStatus::UnsafeData
                                ? Status::UnsafeCarrier
                                : Status::EditFailed;
            return result;
        }
        detail::CommentList after;
        result.transfer_status = detail::collect_jpeg_comments(staged, &after);
        const auto removed     = keep ? 0U : original.size();
        if (!keep)
            original.clear();
        original.insert(original.end(), added.begin(), added.end());
        if (result.transfer_status != TransferStatus::Ok || removed > UINT32_MAX
            || !detail::same_comments(original, after)) {
            result.status = Status::VerificationFailed;
            return result;
        }
        result.added   = static_cast<uint32_t>(added.size());
        result.removed = static_cast<uint32_t>(removed);
        *output        = std::move(staged);
        return result;
    }
}  // namespace

MetadataNamedEditResult
edit_named_metadata(std::span<const std::byte> input,
                    MetadataNamedEditMode mode,
                    std::span<const MetadataAssignment> fields,
                    std::vector<std::byte>* output,
                    const MetadataNamedOptions& options) noexcept
{
    using Status = MetadataNamedEditStatus;
    MetadataNamedEditResult result;
    if (!output) {
        result.status = Status::NullOutput;
        return result;
    }
    detail::NamedEditPlan work;
    std::vector<std::byte> staged;
    const auto changed = change_image(input, fields, &staged, options, work,
                                      mode, &result);
    if (!result.ok())
        return result;
    if (!changed.ok()) {
        result                 = {};
        result.status          = edit_status(changed.status);
        result.failed_field    = changed.failed_field;
        result.transfer_status = changed.transfer_status;
        result.named           = changed.named;
        return result;
    }

    // A native text failure must not publish a previously successful packet
    // edit. The native writers copy all unrelated input ranges verbatim.
    if (work.comment != kInvalidMetadataCreationFieldIndex
        || !work.png.empty()) {
        const auto base = staged.empty() ? input
                                         : std::span<const std::byte>(staged);
        const auto text = work.png.empty()
                              ? edit_comments(base, work, mode, &staged)
                              : detail::edit_png_text(base, mode, work.png,
                                                      &staged);
        if (!text.ok())
            return text;
        if (result.added > UINT32_MAX - text.added
            || result.removed > UINT32_MAX - text.removed) {
            result                 = {};
            result.status          = Status::EditFailed;
            result.transfer_status = TransferStatus::LimitExceeded;
            return result;
        }
        result.added += text.added;
        result.removed += text.removed;
    }
    if (staged.empty()) {
        result                 = {};
        result.status          = Status::EditFailed;
        result.transfer_status = TransferStatus::InternalError;
        return result;
    }
    *output = std::move(staged);
    return result;
}

const char*
metadata_create_only_status_name(MetadataCreateOnlyStatus status) noexcept
{
    switch (status) {
    case MetadataCreateOnlyStatus::Ok: return "ok";
    case MetadataCreateOnlyStatus::NullOutput: return "null_output";
    case MetadataCreateOnlyStatus::UnsupportedFormat:
        return "unsupported_format";
    case MetadataCreateOnlyStatus::NamedCreationFailed:
        return "named_creation_failed";
    case MetadataCreateOnlyStatus::InputReadFailed: return "input_read_failed";
    case MetadataCreateOnlyStatus::UnsafeCarrier: return "unsafe_carrier";
    case MetadataCreateOnlyStatus::IncompatibleMetadata:
        return "incompatible_metadata";
    case MetadataCreateOnlyStatus::PreparationFailed:
        return "preparation_failed";
    case MetadataCreateOnlyStatus::EditFailed: return "edit_failed";
    case MetadataCreateOnlyStatus::VerificationFailed:
        return "verification_failed";
    }
    return "unknown";
}

}  // namespace openmeta
