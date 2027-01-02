// SPDX-License-Identifier: Apache-2.0

#include "exif_directory_scope_internal.h"
#include "metadata_capture_fields_internal.h"
#include "metadata_development_fields_internal.h"
#include "metadata_gps_fields_internal.h"
#include "metadata_learning_fields_internal.h"
#include "metadata_logical_field_internal.h"
#include "metadata_raster_tags_internal.h"
#include "metadata_ratio_internal.h"
#include "metadata_text_fields_internal.h"
#include "metadata_translation_iptc_xmp_mapping_internal.h"

#include "openmeta/xmp_dump.h"

#include "interop_safety_internal.h"
#include "openmeta/exif_tag_names.h"
#include "openmeta/geotiff_key_names.h"
#include "openmeta/meta_key.h"
#include "openmeta/meta_value.h"
#include "openmeta/metadata_xmp_editing.h"

#include "metadata_projection_internal.h"
#include "metadata_xmp_editing_internal.h"
#include "xmp_datetime_internal.h"
#include "xmp_patch_internal.h"
#include "xmp_prefix_internal.h"
#include "xmp_projection_internal.h"
#include "xmp_structure_internal.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace openmeta {
namespace {

    static constexpr std::string_view kXmpNsX = "adobe:ns:meta/";
    static constexpr std::string_view kXmpNsRdf
        = "http://www.w3.org/1999/02/22-rdf-syntax-ns#";
    static constexpr std::string_view kXmpNsOpenMetaDump
        = "urn:openmeta:dump:1.0";

    static constexpr std::string_view kXmpNsXmp = "http://ns.adobe.com/xap/1.0/";
    static constexpr std::string_view kXmpNsTiff
        = "http://ns.adobe.com/tiff/1.0/";
    static constexpr std::string_view kXmpNsExif
        = "http://ns.adobe.com/exif/1.0/";
    static constexpr std::string_view kXmpNsExifEX = "http://cipa.jp/exif/1.0/";
    static constexpr std::string_view kXmpNsExifAux
        = "http://ns.adobe.com/exif/1.0/aux/";
    static constexpr std::string_view kXmpNsDc
        = "http://purl.org/dc/elements/1.1/";
    static constexpr std::string_view kXmpNsPdf = "http://ns.adobe.com/pdf/1.3/";
    static constexpr std::string_view kXmpNsXmpBJ
        = "http://ns.adobe.com/xap/1.0/bj/";
    static constexpr std::string_view kXmpNsPlus
        = "http://ns.useplus.org/ldf/xmp/1.0/";
    static constexpr std::string_view kXmpNsCrs
        = "http://ns.adobe.com/camera-raw-settings/1.0/";
    static constexpr std::string_view kXmpNsDng = "http://ns.adobe.com/dng/1.0/";
    static constexpr std::string_view kXmpNsLr
        = "http://ns.adobe.com/lightroom/1.0/";
    static constexpr std::string_view kXmpNsXmpDM
        = "http://ns.adobe.com/xmp/1.0/DynamicMedia/";
    static constexpr std::string_view kXmpNsXmpMM
        = "http://ns.adobe.com/xap/1.0/mm/";
    static constexpr std::string_view kXmpNsXmpTPg
        = "http://ns.adobe.com/xap/1.0/t/pg/";
    static constexpr std::string_view kXmpNsXmpRights
        = "http://ns.adobe.com/xap/1.0/rights/";
    static constexpr std::string_view kXmpNsStDim
        = "http://ns.adobe.com/xap/1.0/sType/Dimensions#";
    static constexpr std::string_view kXmpNsStEvt
        = "http://ns.adobe.com/xap/1.0/sType/ResourceEvent#";
    static constexpr std::string_view kXmpNsStFnt
        = "http://ns.adobe.com/xap/1.0/sType/Font#";
    static constexpr std::string_view kXmpNsStJob
        = "http://ns.adobe.com/xap/1.0/sType/Job#";
    static constexpr std::string_view kXmpNsStMfs
        = "http://ns.adobe.com/xap/1.0/sType/ManifestItem#";
    static constexpr std::string_view kXmpNsStRef
        = "http://ns.adobe.com/xap/1.0/sType/ResourceRef#";
    static constexpr std::string_view kXmpNsStVer
        = "http://ns.adobe.com/xap/1.0/sType/Version#";
    static constexpr std::string_view kXmpNsXmpG
        = "http://ns.adobe.com/xap/1.0/g/";
    static constexpr std::string_view kXmpNsPhotoshop
        = "http://ns.adobe.com/photoshop/1.0/";
    static constexpr std::string_view kXmpNsIptc4xmpCore
        = "http://iptc.org/std/Iptc4xmpCore/1.0/xmlns/";
    static constexpr std::string_view kXmpNsIptc4xmpExt
        = "http://iptc.org/std/Iptc4xmpExt/2008-02-29/";
    static constexpr uint64_t kMaxInitialSidecarOutputBytes = 256ULL * 1024ULL
                                                              * 1024ULL;

    static constexpr const char* kIndent1 = "  ";
    static constexpr const char* kIndent2 = "    ";
    static constexpr const char* kIndent3 = "      ";
    static constexpr const char* kIndent4 = "        ";

    static std::string_view arena_string(const ByteArena& arena,
                                         ByteSpan span) noexcept
    {
        const std::span<const std::byte> b = arena.span(span);
        return std::string_view(reinterpret_cast<const char*>(b.data()),
                                b.size());
    }


    struct XmpNsDecl final {
        std::string_view prefix;
        std::string_view uri;
    };

    // A flattened field decoded from another schema uses nsu_<hex URI>.
    // Keep rewritten paths alive through deferred array and resource emission.
    struct PortablePathOverride final {
        size_t entry;
        std::string path;
        // Empty paths also cover fields already represented in the envelope.
        detail::ProjectionOutcome empty_outcome
            = detail::ProjectionOutcome::Filtered;
    };

    enum class PortableExplicitStructuredKind : uint8_t {
        Scalar,
        LangAlt,
        IndexedParent,
        IndexedItem,
        NestedScalar,
        NestedLangAlt,
        NestedIndexed,
        IndexedNestedParent,
        IndexedNestedScalar,
    };

    struct PortableExplicitStructuredLookup final {
        PortableExplicitStructuredKind kind
            = PortableExplicitStructuredKind::Scalar;
        std::string_view prefix;
        std::string_view base;
        uint32_t item_index = 0U;
        std::string_view child_prefix;
        std::string_view child;
        uint32_t child_index = 0U;
        std::string_view grandchild_prefix;
        std::string_view grandchild;
        // Keep this last. Equal shapes must resolve in original entry order.
        EntryId source_entry = kInvalidEntryId;

        bool operator==(const PortableExplicitStructuredLookup&) const noexcept
            = default;

        bool
        operator<(const PortableExplicitStructuredLookup& other) const noexcept
        {
            return std::tie(kind, prefix, base, item_index, child_prefix, child,
                            child_index, grandchild_prefix, grandchild,
                            source_entry)
                   < std::tie(other.kind, other.prefix, other.base,
                              other.item_index, other.child_prefix, other.child,
                              other.child_index, other.grandchild_prefix,
                              other.grandchild, other.source_entry);
        }
    };

    // The old shape-specific searches ignored different path components.
    // Use the same key for indexing entries and looking up their aliases.
    static PortableExplicitStructuredLookup portable_explicit_key(
        PortableExplicitStructuredKind kind, std::string_view prefix,
        std::string_view base, uint32_t item_index,
        std::string_view child_prefix, std::string_view child,
        uint32_t child_index, std::string_view grandchild_prefix,
        std::string_view grandchild, EntryId source_entry) noexcept
    {
        switch (kind) {
        case PortableExplicitStructuredKind::Scalar:
        case PortableExplicitStructuredKind::LangAlt:
        case PortableExplicitStructuredKind::IndexedParent:
        case PortableExplicitStructuredKind::IndexedNestedParent:
            child_index       = 0U;
            grandchild_prefix = {};
            grandchild        = {};
            break;
        case PortableExplicitStructuredKind::IndexedItem:
            grandchild_prefix = {};
            grandchild        = {};
            break;
        case PortableExplicitStructuredKind::NestedScalar:
        case PortableExplicitStructuredKind::IndexedNestedScalar: break;
        case PortableExplicitStructuredKind::NestedLangAlt:
        case PortableExplicitStructuredKind::NestedIndexed:
            child_prefix      = {};
            child_index       = 0U;
            grandchild_prefix = {};
            break;
        }
        return { kind,         prefix,      base,        item_index,
                 child_prefix, child,       child_index, grandchild_prefix,
                 grandchild,   source_entry };
    }

    static bool find_portable_explicit_structured_child(
        std::span<const PortableExplicitStructuredLookup> lookup,
        PortableExplicitStructuredKind kind, std::string_view prefix,
        std::string_view base, size_t skip_entry_index, uint32_t item_index,
        std::string_view child_prefix, std::string_view child,
        uint32_t child_index, std::string_view grandchild_prefix,
        std::string_view grandchild, EntryId* out_source_entry) noexcept
    {
        if (out_source_entry)
            *out_source_entry = kInvalidEntryId;
        if (prefix.empty() || base.empty() || child.empty())
            return false;

        PortableExplicitStructuredLookup query
            = portable_explicit_key(kind, prefix, base, item_index,
                                    child_prefix, child, child_index,
                                    grandchild_prefix, grandchild, 0U);
        auto it = std::lower_bound(lookup.begin(), lookup.end(), query);
        // There is at most one record of a given kind per source entry.
        if (it != lookup.end() && it->source_entry == skip_entry_index)
            ++it;
        if (it == lookup.end())
            return false;
        query.source_entry = it->source_entry;
        if (*it != query)
            return false;
        if (out_source_entry)
            *out_source_entry = it->source_entry;
        return true;
    }

    struct PortablePropertyClaimMap;

    struct SpanWriter final {
        std::span<std::byte> out;
        uint64_t max_output      = 0;
        uint64_t written         = 0;
        uint64_t needed          = 0;
        bool limit_hit           = false;
        bool text_sanitized      = false;
        bool invalid_scalar_utf8 = false;
        std::span<detail::XmpScalarPatchSlot> patch_slots;
        uint16_t patch_exif_tag = 0U;
        std::span<const XmpNsDecl> patch_namespaces;
        std::span<const EntryId> declared_structure_entries;
        std::span<const PortablePathOverride> path_overrides;
        std::span<const PortableExplicitStructuredLookup>
            explicit_structured_children;
        const MetaStore* portable_source = nullptr;
        std::span<detail::ProjectionOutcome> projection_outcomes;
        detail::XmpIndexChanges* index_changes = nullptr;
        XmpPortableProfile profile = XmpPortableProfile::Compatibility;

        // Only the writing pass can provide evidence of the scalar that won
        // a claim. The measuring pass has no output to compare.
        PortablePropertyClaimMap* tracked_claims = nullptr;
        void record_claim_scalar(std::string_view prefix, std::string_view name,
                                 uint64_t begin) noexcept;

        void record_projection(size_t entry,
                               detail::ProjectionOutcome outcome) noexcept
        {
            if (entry < projection_outcomes.size()
                && projection_outcomes[entry]
                       == detail::ProjectionOutcome::Unmapped) {
                projection_outcomes[entry] = outcome;
            }
        }

        void record_scalar(std::string_view prefix, std::string_view name,
                           uint64_t begin) noexcept
        {
            if (tracked_claims && written == needed && begin < written
                && !limit_hit && !invalid_scalar_utf8)
                record_claim_scalar(prefix, name, begin);
            if (patch_slots.empty())
                return;
            std::string_view uri;
            for (const XmpNsDecl& decl : patch_namespaces) {
                if (decl.prefix == prefix) {
                    uri = decl.uri;
                    break;
                }
            }
            for (detail::XmpScalarPatchSlot& slot : patch_slots) {
                if (slot.ns_uri == uri && slot.property_path == name
                    && (slot.required_exif_tag == 0U
                        || slot.required_exif_tag == patch_exif_tag)) {
                    slot.byte_offset  = begin;
                    slot.byte_width   = needed - begin;
                    slot.invalid_utf8 = invalid_scalar_utf8;
                    if (slot.matches != UINT32_MAX)
                        ++slot.matches;
                }
            }
        }

        explicit SpanWriter(std::span<std::byte> dst,
                            uint64_t max_output_bytes) noexcept
            : out(dst)
            , max_output(max_output_bytes)
        {
        }

        void note_bytes(uint64_t n) noexcept
        {
            if (limit_hit) {
                return;
            }
            if (n > (UINT64_MAX - needed)) {
                limit_hit = true;
                return;
            }
            const uint64_t next = needed + n;
            if (max_output != 0U && next > max_output) {
                limit_hit = true;
                return;
            }
            needed = next;
        }

        void append_bytes(const void* data, uint64_t n) noexcept
        {
            if (!data || n == 0U) {
                return;
            }
            if (limit_hit) {
                return;
            }

            note_bytes(n);
            if (limit_hit) {
                return;
            }

            const uint64_t cap  = static_cast<uint64_t>(out.size());
            const uint64_t w    = (written < cap) ? (cap - written) : 0U;
            const uint64_t take = (n < w) ? n : w;
            if (take > 0U) {
                std::memcpy(out.data() + static_cast<size_t>(written), data,
                            static_cast<size_t>(take));
                written += take;
            }
        }

        void append(std::string_view s) noexcept
        {
            append_bytes(s.data(), static_cast<uint64_t>(s.size()));
        }

        void append_char(char c) noexcept { append_bytes(&c, 1U); }
    };

    struct PortableCustomNsDecl final {
        std::string prefix;
        std::string uri;
    };

    static bool xmp_ns_to_portable_prefix(std::string_view ns,
                                          std::string_view* out_prefix) noexcept;
    static bool portable_custom_ns_prefix_for_uri(
        std::string_view ns, std::span<const PortableCustomNsDecl> decls,
        std::string_view* out_prefix) noexcept;

    static void append_xml_safe_utf8(std::string_view s,
                                     SpanWriter* w) noexcept;

    static bool portable_custom_ns_uri_less(const std::string& a,
                                            const std::string& b) noexcept
    {
        return a < b;
    }

    static bool append_unique_portable_ns_uri(std::vector<std::string>* uris,
                                              std::string_view uri) noexcept
    {
        if (!uris || uri.empty())
            return false;
        for (const std::string& current : *uris) {
            if (current == uri)
                return true;
        }
        uris->emplace_back(uri.data(), uri.size());
        return true;
    }

    static bool memory_ranges_overlap(const void* a, size_t a_size,
                                      const void* b, size_t b_size) noexcept
    {
        if (a_size == 0U || b_size == 0U || !a || !b)
            return false;
        const std::uintptr_t a_address = reinterpret_cast<std::uintptr_t>(a);
        const std::uintptr_t b_address = reinterpret_cast<std::uintptr_t>(b);
        const std::uintptr_t a_length  = static_cast<std::uintptr_t>(a_size);
        const std::uintptr_t b_length  = static_cast<std::uintptr_t>(b_size);
        if (static_cast<size_t>(a_length) != a_size
            || static_cast<size_t>(b_length) != b_size) {
            return true;
        }
        return a_address <= b_address ? b_address - a_address < a_length
                                      : a_address - b_address < b_length;
    }

    static XmpDumpStatus prepare_portable_structures(
        const MetaStore& store, std::span<std::byte> out,
        const XmpPortableOptions& options, std::span<const EntryId> aliases,
        detail::XmpStructureTree* tree) noexcept
    {
        if (!tree || !detail::xmp_structure_limits_valid(options.structures))
            return XmpDumpStatus::InvalidOptions;
        const std::span<const std::byte> arena = store.arena().bytes();
        if (memory_ranges_overlap(out.data(), out.size(), arena.data(),
                                  arena.size())) {
            return XmpDumpStatus::InvalidOptions;
        }

        const bool select_custom_structures
            = options.include_existing_xmp
              && options.existing_namespace_policy
                     == XmpExistingNamespacePolicy::PreserveCustom;
        if (!select_custom_structures) {
            tree->clear();
            return XmpDumpStatus::Ok;
        }

        const detail::XmpStructureBuildResult result
            = detail::prepare_xmp_structure_tree_range(store, 0U,
                                                       store.entries().size(),
                                                       options.structures, tree,
                                                       nullptr, aliases);
        switch (result.status) {
        case detail::XmpStructureStatus::Ok: return XmpDumpStatus::Ok;
        case detail::XmpStructureStatus::InvalidOptions:
            return XmpDumpStatus::InvalidOptions;
        case detail::XmpStructureStatus::InvalidMetadata:
            return XmpDumpStatus::InvalidMetadata;
        case detail::XmpStructureStatus::LimitExceeded:
            return XmpDumpStatus::LimitExceeded;
        }
        return XmpDumpStatus::InvalidMetadata;
    }

    static bool ensure_portable_ns_decl(std::vector<XmpNsDecl>* decls,
                                        std::string_view prefix,
                                        std::string_view uri) noexcept
    {
        if (!decls || prefix.empty() || uri.empty())
            return false;
        if (prefix == "rdf" || prefix == "xml")
            return true;
        for (const XmpNsDecl& existing : *decls) {
            if (existing.prefix == prefix && existing.uri == uri)
                return true;
            if (existing.prefix == prefix && existing.uri != uri)
                return false;
        }
        decls->push_back(XmpNsDecl { prefix, uri });
        return true;
    }

    static bool build_structure_namespace_prefixes(
        const detail::XmpStructureTree& tree,
        std::span<const PortableCustomNsDecl> custom_decls,
        std::vector<std::string>* uris,
        std::vector<std::string>* prefixes) noexcept
    {
        if (!uris || !prefixes)
            return false;
        uris->clear();
        prefixes->clear();
        uris->reserve(tree.namespaces.size());
        prefixes->reserve(tree.namespaces.size());
        for (const detail::XmpStructureNamespace& name_space :
             tree.namespaces) {
            char storage[detail::kXmpStructureMaxUriBytes + 1U];
            std::string_view uri;
            if (!detail::xmp_structure_namespace_uri(name_space.ref, storage,
                                                     sizeof(storage), &uri)) {
                return false;
            }
            uris->emplace_back(uri.data(), uri.size());

            std::string_view prefix;
            if (xmp_ns_to_portable_prefix(uri, &prefix)) {
                prefixes->emplace_back(prefix.data(), prefix.size());
                continue;
            }
            if (uri == kXmpNsRdf) {
                prefixes->emplace_back("rdf");
                continue;
            }
            if (uri == "http://www.w3.org/XML/1998/namespace") {
                prefixes->emplace_back("xml");
                continue;
            }
            if (detail::xmp_structure_namespace_reference_is_custom(uri)
                && portable_custom_ns_prefix_for_uri(uri, custom_decls, &prefix)
                && !prefix.empty()) {
                prefixes->emplace_back(prefix.data(), prefix.size());
                continue;
            }
            return false;
        }
        return true;
    }

    static void append_structure_indent(SpanWriter* w, uint32_t level) noexcept
    {
        if (!w)
            return;
        for (uint32_t i = 0U; i < level; ++i)
            w->append("  ");
    }

    static void append_xml_attribute_utf8(std::string_view value,
                                          SpanWriter* w) noexcept
    {
        if (!w)
            return;
        size_t begin = 0U;
        for (size_t i = 0U; i <= value.size(); ++i) {
            if (i != value.size() && value[i] != '\t' && value[i] != '\n'
                && value[i] != '\r') {
                continue;
            }
            if (i > begin)
                append_xml_safe_utf8(value.substr(begin, i - begin), w);
            if (i < value.size()) {
                w->append(value[i] == '\t'   ? "&#9;"
                          : value[i] == '\n' ? "&#10;"
                                             : "&#13;");
            }
            begin = i + 1U;
        }
    }

    static void emit_xmp_packet_begin(SpanWriter* w,
                                      std::span<const XmpNsDecl> decls,
                                      std::string_view subject = {}) noexcept
    {
        if (!w) {
            return;
        }

        w->append("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n");
        w->append("<x:xmpmeta xmlns:x=\"");
        w->append(kXmpNsX);
        w->append("\" x:xmptk=\"OpenMeta\">\n");
        w->append(kIndent1);
        w->append("<rdf:RDF xmlns:rdf=\"");
        w->append(kXmpNsRdf);
        w->append("\"");
        for (size_t i = 0; i < decls.size(); ++i) {
            const XmpNsDecl& d = decls[i];
            if (d.prefix.empty() || d.uri.empty()) {
                continue;
            }
            w->append(" xmlns:");
            w->append(d.prefix);
            w->append("=\"");
            append_xml_safe_utf8(d.uri, w);
            w->append("\"");
        }
        w->append(">\n");
        w->append(kIndent2);
        w->append("<rdf:Description rdf:about=\"");
        append_xml_attribute_utf8(subject, w);
        w->append("\">\n");
    }

    static void emit_xmp_packet_end(SpanWriter* w) noexcept
    {
        if (!w) {
            return;
        }
        w->append(kIndent2);
        w->append("</rdf:Description>\n");
        w->append(kIndent1);
        w->append("</rdf:RDF>\n");
        w->append("</x:xmpmeta>\n");
    }


    static void append_u64_dec(uint64_t v, SpanWriter* w) noexcept
    {
        if (!w) {
            return;
        }
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%llu",
                      static_cast<unsigned long long>(v));
        w->append(buf);
    }

    static void append_u32_hex(uint32_t v, SpanWriter* w) noexcept
    {
        if (!w) {
            return;
        }
        char buf[16];
        std::snprintf(buf, sizeof(buf), "0x%08X", static_cast<unsigned>(v));
        w->append(buf);
    }

    static void append_u16_hex(uint16_t v, SpanWriter* w) noexcept
    {
        if (!w) {
            return;
        }
        char buf[16];
        std::snprintf(buf, sizeof(buf), "0x%04X", static_cast<unsigned>(v));
        w->append(buf);
    }


    static void append_xml_safe_ascii(std::string_view s,
                                      SpanWriter* w) noexcept
    {
        if (!w) {
            return;
        }
        for (size_t i = 0; i < s.size(); ++i) {
            const uint8_t c = static_cast<uint8_t>(s[i]);
            if (c == static_cast<uint8_t>('&')) {
                w->append("&amp;");
                continue;
            }
            if (c == static_cast<uint8_t>('<')) {
                w->append("&lt;");
                continue;
            }
            if (c == static_cast<uint8_t>('>')) {
                w->append("&gt;");
                continue;
            }
            if (c == 0x09U || c == 0x0aU || c == 0x0dU || c == 0x7fU) {
                w->append(c == 0x09U   ? "&#9;"
                          : c == 0x0aU ? "&#10;"
                          : c == 0x0dU ? "&#13;"
                                       : "&#127;");
                continue;
            }
            if (c >= 0x20U && c <= 0x7EU) {
                w->append_char(static_cast<char>(c));
                continue;
            }

            // Emit a deterministic ASCII escape for anything non-printable or non-ASCII.
            w->text_sanitized = true;
            char buf[5];
            static constexpr char hex[] = "0123456789ABCDEF";
            buf[0]                      = '\\';
            buf[1]                      = 'x';
            buf[2]                      = hex[(c >> 4) & 0x0F];
            buf[3]                      = hex[(c >> 0) & 0x0F];
            buf[4]                      = '\0';
            w->append(buf);
        }
    }

    static void append_xml_safe_utf8(std::string_view s, SpanWriter* w) noexcept
    {
        if (!w) {
            return;
        }

        for (size_t i = 0; i < s.size(); ++i) {
            const uint8_t c = static_cast<uint8_t>(s[i]);
            if (c >= 0x80U) {
                size_t length = 0U;
                uint32_t codepoint = 0U;
                if (c >= 0xc2U && c <= 0xdfU) {
                    length = 2U;
                    codepoint = c & 0x1fU;
                } else if (c >= 0xe0U && c <= 0xefU) {
                    length = 3U;
                    codepoint = c & 0x0fU;
                } else if (c >= 0xf0U && c <= 0xf4U) {
                    length = 4U;
                    codepoint = c & 0x07U;
                }
                bool valid = length != 0U && length <= s.size() - i;
                for (size_t j = 1U; valid && j < length; ++j) {
                    const uint8_t next = static_cast<uint8_t>(s[i + j]);
                    if ((next & 0xc0U) != 0x80U) {
                        valid = false;
                    } else {
                        codepoint = (codepoint << 6U) | (next & 0x3fU);
                    }
                }
                if (valid && ((length == 3U && codepoint < 0x800U)
                              || (length == 4U && codepoint < 0x10000U)
                              || (codepoint >= 0xd800U && codepoint <= 0xdfffU)
                              || codepoint > 0x10ffffU || codepoint == 0xfffeU
                              || codepoint == 0xffffU)) {
                    valid = false;
                }
                if (valid) {
                    w->append(s.substr(i, length));
                    i += length - 1U;
                } else {
                    w->text_sanitized      = true;
                    w->invalid_scalar_utf8 = true;
                    char buf[5];
                    static constexpr char hex[] = "0123456789ABCDEF";
                    buf[0] = '\\';
                    buf[1] = 'x';
                    buf[2] = hex[(c >> 4) & 0x0fU];
                    buf[3] = hex[c & 0x0fU];
                    buf[4] = '\0';
                    w->append(buf);
                }
                continue;
            }
            if (c == static_cast<uint8_t>('&')) {
                w->append("&amp;");
                continue;
            }
            if (c == static_cast<uint8_t>('<')) {
                w->append("&lt;");
                continue;
            }
            if (c == static_cast<uint8_t>('>')) {
                w->append("&gt;");
                continue;
            }
            if (c == static_cast<uint8_t>('\"')) {
                w->append("&quot;");
                continue;
            }
            if (c == static_cast<uint8_t>('\'')) {
                w->append("&apos;");
                continue;
            }

            // A literal CR is normalized by XML readers, including CR/LF pairs.
            if (c == 0x0DU || c == 0x7FU) {
                w->append(c == 0x0DU ? "&#13;" : "&#127;");
                continue;
            }
            // XML 1.0 allows TAB/LF and 0x20..; escape other control bytes.
            if (c == 0x09U || c == 0x0AU || c >= 0x20U) {
                w->append_char(static_cast<char>(c));
                continue;
            }

            w->text_sanitized = true;
            char buf[5];
            static constexpr char hex[] = "0123456789ABCDEF";
            buf[0]                      = '\\';
            buf[1]                      = 'x';
            buf[2]                      = hex[(c >> 4) & 0x0F];
            buf[3]                      = hex[(c >> 0) & 0x0F];
            buf[4]                      = '\0';
            w->append(buf);
        }
    }


    struct Base64Encoder final {
        SpanWriter* w     = nullptr;
        uint8_t buf[3]    = { 0, 0, 0 };
        uint32_t buffered = 0;

        explicit Base64Encoder(SpanWriter* writer) noexcept
            : w(writer)
        {
        }

        void emit_triplet(uint8_t a, uint8_t b, uint8_t c) noexcept
        {
            static constexpr char kEnc[]
                = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            char out4[4];
            out4[0] = kEnc[(a >> 2) & 0x3F];
            out4[1] = kEnc[((a & 0x03) << 4) | ((b >> 4) & 0x0F)];
            out4[2] = kEnc[((b & 0x0F) << 2) | ((c >> 6) & 0x03)];
            out4[3] = kEnc[c & 0x3F];
            w->append_bytes(out4, 4);
        }

        void append_u8(uint8_t v) noexcept
        {
            if (!w || w->limit_hit) {
                return;
            }
            buf[buffered] = v;
            buffered += 1;
            if (buffered == 3U) {
                emit_triplet(buf[0], buf[1], buf[2]);
                buffered = 0;
            }
        }

        void append(std::span<const std::byte> bytes) noexcept
        {
            if (!w || w->limit_hit) {
                return;
            }
            for (size_t i = 0; i < bytes.size(); ++i) {
                append_u8(static_cast<uint8_t>(bytes[i]));
                if (w->limit_hit) {
                    return;
                }
            }
        }

        void finish() noexcept
        {
            if (!w || w->limit_hit) {
                return;
            }
            static constexpr char kEnc[]
                = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            if (buffered == 0U) {
                return;
            }
            if (buffered == 1U) {
                const uint8_t a = buf[0];
                char out4[4];
                out4[0] = kEnc[(a >> 2) & 0x3F];
                out4[1] = kEnc[(a & 0x03) << 4];
                out4[2] = '=';
                out4[3] = '=';
                w->append_bytes(out4, 4);
            } else if (buffered == 2U) {
                const uint8_t a = buf[0];
                const uint8_t b = buf[1];
                char out4[4];
                out4[0] = kEnc[(a >> 2) & 0x3F];
                out4[1] = kEnc[((a & 0x03) << 4) | ((b >> 4) & 0x0F)];
                out4[2] = kEnc[(b & 0x0F) << 2];
                out4[3] = '=';
                w->append_bytes(out4, 4);
            }
            buffered = 0;
        }
    };


    static void le16(uint16_t v, uint8_t out[2]) noexcept
    {
        out[0] = static_cast<uint8_t>((v >> 0) & 0xFF);
        out[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    }
    static void le32(uint32_t v, uint8_t out[4]) noexcept
    {
        out[0] = static_cast<uint8_t>((v >> 0) & 0xFF);
        out[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
        out[2] = static_cast<uint8_t>((v >> 16) & 0xFF);
        out[3] = static_cast<uint8_t>((v >> 24) & 0xFF);
    }
    static void le64(uint64_t v, uint8_t out[8]) noexcept
    {
        out[0] = static_cast<uint8_t>((v >> 0) & 0xFF);
        out[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
        out[2] = static_cast<uint8_t>((v >> 16) & 0xFF);
        out[3] = static_cast<uint8_t>((v >> 24) & 0xFF);
        out[4] = static_cast<uint8_t>((v >> 32) & 0xFF);
        out[5] = static_cast<uint8_t>((v >> 40) & 0xFF);
        out[6] = static_cast<uint8_t>((v >> 48) & 0xFF);
        out[7] = static_cast<uint8_t>((v >> 56) & 0xFF);
    }


    static uint32_t meta_element_size(MetaElementType type) noexcept
    {
        switch (type) {
        case MetaElementType::U8:
        case MetaElementType::I8: return 1U;
        case MetaElementType::U16:
        case MetaElementType::I16: return 2U;
        case MetaElementType::U32:
        case MetaElementType::I32:
        case MetaElementType::F32: return 4U;
        case MetaElementType::U64:
        case MetaElementType::I64:
        case MetaElementType::F64: return 8U;
        case MetaElementType::URational:
        case MetaElementType::SRational: return 8U;
        }
        return 0U;
    }


    static uint32_t safe_array_count(const ByteArena& arena,
                                     const MetaValue& value) noexcept
    {
        if (value.kind != MetaValueKind::Array) {
            return value.count;
        }
        const std::span<const std::byte> raw = arena.span(value.data.span);
        const uint32_t elem_size = meta_element_size(value.elem_type);
        if (elem_size == 0U) {
            return 0U;
        }
        const uint32_t available = static_cast<uint32_t>(raw.size()
                                                         / elem_size);
        return (value.count < available) ? value.count : available;
    }


    static const char* key_kind_name(MetaKeyKind k) noexcept
    {
        switch (k) {
        case MetaKeyKind::ExifTag: return "ExifTag";
        case MetaKeyKind::Comment: return "Comment";
        case MetaKeyKind::ExrAttribute: return "ExrAttribute";
        case MetaKeyKind::IptcDataset: return "IptcDataset";
        case MetaKeyKind::XmpProperty: return "XmpProperty";
        case MetaKeyKind::IccHeaderField: return "IccHeaderField";
        case MetaKeyKind::IccTag: return "IccTag";
        case MetaKeyKind::PhotoshopIrb: return "PhotoshopIrb";
        case MetaKeyKind::PhotoshopIrbField: return "PhotoshopIrbField";
        case MetaKeyKind::GeotiffKey: return "GeotiffKey";
        case MetaKeyKind::PrintImField: return "PrintImField";
        case MetaKeyKind::BmffField: return "BmffField";
        case MetaKeyKind::JumbfField: return "JumbfField";
        case MetaKeyKind::JumbfCborKey: return "JumbfCborKey";
        case MetaKeyKind::PngText: return "PngText";
        }
        return "Unknown";
    }

    static const char* value_kind_name(MetaValueKind k) noexcept
    {
        switch (k) {
        case MetaValueKind::Empty: return "Empty";
        case MetaValueKind::Scalar: return "Scalar";
        case MetaValueKind::Array: return "Array";
        case MetaValueKind::Bytes: return "Bytes";
        case MetaValueKind::Text: return "Text";
        }
        return "Unknown";
    }

    static const char* elem_type_name(MetaElementType t) noexcept
    {
        switch (t) {
        case MetaElementType::U8: return "U8";
        case MetaElementType::I8: return "I8";
        case MetaElementType::U16: return "U16";
        case MetaElementType::I16: return "I16";
        case MetaElementType::U32: return "U32";
        case MetaElementType::I32: return "I32";
        case MetaElementType::U64: return "U64";
        case MetaElementType::I64: return "I64";
        case MetaElementType::F32: return "F32";
        case MetaElementType::F64: return "F64";
        case MetaElementType::URational: return "URational";
        case MetaElementType::SRational: return "SRational";
        }
        return "Unknown";
    }

    static const char* text_encoding_name(TextEncoding e) noexcept
    {
        switch (e) {
        case TextEncoding::Unknown: return "Unknown";
        case TextEncoding::Ascii: return "Ascii";
        case TextEncoding::Utf8: return "Utf8";
        case TextEncoding::Utf16LE: return "Utf16LE";
        case TextEncoding::Utf16BE: return "Utf16BE";
        }
        return "Unknown";
    }

    static const char* wire_family_name(WireFamily f) noexcept
    {
        switch (f) {
        case WireFamily::None: return "None";
        case WireFamily::Tiff: return "Tiff";
        case WireFamily::Other: return "Other";
        }
        return "Unknown";
    }

    static std::string_view exr_wire_type_name(uint16_t code) noexcept
    {
        switch (code) {
        case 1: return "box2i";
        case 2: return "box2f";
        case 3: return "bytes";
        case 4: return "chlist";
        case 5: return "chromaticities";
        case 6: return "compression";
        case 7: return "double";
        case 8: return "envmap";
        case 9: return "float";
        case 10: return "floatvector";
        case 11: return "int";
        case 12: return "keycode";
        case 13: return "lineOrder";
        case 14: return "m33f";
        case 15: return "m33d";
        case 16: return "m44f";
        case 17: return "m44d";
        case 18: return "preview";
        case 19: return "rational";
        case 20: return "string";
        case 21: return "stringvector";
        case 22: return "tiledesc";
        case 23: return "timecode";
        case 24: return "v2i";
        case 25: return "v2f";
        case 26: return "v2d";
        case 27: return "v3i";
        case 28: return "v3f";
        case 29: return "v3d";
        case 30: return "deepImageState";
        default: return {};
        }
    }


    static void emit_open(SpanWriter* w, const char* indent,
                          std::string_view name) noexcept
    {
        w->append(indent);
        w->append("<");
        w->append(name);
        w->append(">");
    }

    static void emit_text_element(SpanWriter* w, const char* indent,
                                  std::string_view name,
                                  std::string_view value) noexcept
    {
        emit_open(w, indent, name);
        append_xml_safe_ascii(value, w);
        w->append("</");
        w->append(name);
        w->append(">\n");
    }

    static void emit_u64_element(SpanWriter* w, const char* indent,
                                 std::string_view name, uint64_t value) noexcept
    {
        emit_open(w, indent, name);
        append_u64_dec(value, w);
        w->append("</");
        w->append(name);
        w->append(">\n");
    }


    static void emit_value_base64(const ByteArena& arena, const MetaValue& v,
                                  SpanWriter* w, uint64_t* out_bytes) noexcept
    {
        if (out_bytes) {
            *out_bytes = 0;
        }
        if (!w || w->limit_hit) {
            return;
        }

        Base64Encoder b64(w);

        if (v.kind == MetaValueKind::Empty) {
            return;
        }

        if (v.kind == MetaValueKind::Bytes || v.kind == MetaValueKind::Text) {
            const std::span<const std::byte> raw = arena.span(v.data.span);
            if (out_bytes) {
                *out_bytes = static_cast<uint64_t>(raw.size());
            }
            b64.append(raw);
            b64.finish();
            return;
        }

        if (v.kind == MetaValueKind::Scalar) {
            switch (v.elem_type) {
            case MetaElementType::U8: {
                const uint8_t x = static_cast<uint8_t>(v.data.u64 & 0xFFU);
                if (out_bytes) {
                    *out_bytes = 1;
                }
                b64.append_u8(x);
                b64.finish();
                return;
            }
            case MetaElementType::I8: {
                const uint8_t x = static_cast<uint8_t>(
                    static_cast<int8_t>(v.data.i64));
                if (out_bytes) {
                    *out_bytes = 1;
                }
                b64.append_u8(x);
                b64.finish();
                return;
            }
            case MetaElementType::U16: {
                uint8_t tmp[2];
                le16(static_cast<uint16_t>(v.data.u64 & 0xFFFFU), tmp);
                if (out_bytes) {
                    *out_bytes = 2;
                }
                b64.append(std::span<const std::byte>(
                    reinterpret_cast<const std::byte*>(tmp), 2));
                b64.finish();
                return;
            }
            case MetaElementType::I16: {
                uint8_t tmp[2];
                le16(static_cast<uint16_t>(static_cast<int16_t>(v.data.i64)),
                     tmp);
                if (out_bytes) {
                    *out_bytes = 2;
                }
                b64.append(std::span<const std::byte>(
                    reinterpret_cast<const std::byte*>(tmp), 2));
                b64.finish();
                return;
            }
            case MetaElementType::U32: {
                uint8_t tmp[4];
                le32(static_cast<uint32_t>(v.data.u64 & 0xFFFFFFFFU), tmp);
                if (out_bytes) {
                    *out_bytes = 4;
                }
                b64.append(std::span<const std::byte>(
                    reinterpret_cast<const std::byte*>(tmp), 4));
                b64.finish();
                return;
            }
            case MetaElementType::I32: {
                uint8_t tmp[4];
                le32(static_cast<uint32_t>(static_cast<int32_t>(v.data.i64)),
                     tmp);
                if (out_bytes) {
                    *out_bytes = 4;
                }
                b64.append(std::span<const std::byte>(
                    reinterpret_cast<const std::byte*>(tmp), 4));
                b64.finish();
                return;
            }
            case MetaElementType::U64: {
                uint8_t tmp[8];
                le64(v.data.u64, tmp);
                if (out_bytes) {
                    *out_bytes = 8;
                }
                b64.append(std::span<const std::byte>(
                    reinterpret_cast<const std::byte*>(tmp), 8));
                b64.finish();
                return;
            }
            case MetaElementType::I64: {
                uint8_t tmp[8];
                le64(static_cast<uint64_t>(v.data.i64), tmp);
                if (out_bytes) {
                    *out_bytes = 8;
                }
                b64.append(std::span<const std::byte>(
                    reinterpret_cast<const std::byte*>(tmp), 8));
                b64.finish();
                return;
            }
            case MetaElementType::F32: {
                uint8_t tmp[4];
                le32(v.data.f32_bits, tmp);
                if (out_bytes) {
                    *out_bytes = 4;
                }
                b64.append(std::span<const std::byte>(
                    reinterpret_cast<const std::byte*>(tmp), 4));
                b64.finish();
                return;
            }
            case MetaElementType::F64: {
                uint8_t tmp[8];
                le64(v.data.f64_bits, tmp);
                if (out_bytes) {
                    *out_bytes = 8;
                }
                b64.append(std::span<const std::byte>(
                    reinterpret_cast<const std::byte*>(tmp), 8));
                b64.finish();
                return;
            }
            case MetaElementType::URational: {
                uint8_t tmp[8];
                le32(v.data.ur.numer, tmp + 0);
                le32(v.data.ur.denom, tmp + 4);
                if (out_bytes) {
                    *out_bytes = 8;
                }
                b64.append(std::span<const std::byte>(
                    reinterpret_cast<const std::byte*>(tmp), 8));
                b64.finish();
                return;
            }
            case MetaElementType::SRational: {
                uint8_t tmp[8];
                le32(static_cast<uint32_t>(v.data.sr.numer), tmp + 0);
                le32(static_cast<uint32_t>(v.data.sr.denom), tmp + 4);
                if (out_bytes) {
                    *out_bytes = 8;
                }
                b64.append(std::span<const std::byte>(
                    reinterpret_cast<const std::byte*>(tmp), 8));
                b64.finish();
                return;
            }
            }
        }

        if (v.kind == MetaValueKind::Array) {
            const std::span<const std::byte> raw = arena.span(v.data.span);
            const uint32_t n                     = safe_array_count(arena, v);
            const uint32_t elem_size = meta_element_size(v.elem_type);
            if (elem_size == 0U || n == 0U) {
                return;
            }
            if (out_bytes) {
                *out_bytes = static_cast<uint64_t>(n) * elem_size;
            }

            if (v.elem_type == MetaElementType::U8
                || v.elem_type == MetaElementType::I8) {
                b64.append(raw.subspan(0, static_cast<size_t>(n)));
                b64.finish();
                return;
            }

            const uint64_t take_bytes = static_cast<uint64_t>(n) * elem_size;
            if (take_bytes > raw.size()) {
                return;
            }

            for (uint32_t i = 0; i < n; ++i) {
                const size_t off = static_cast<size_t>(i) * elem_size;
                const std::span<const std::byte> elem = raw.subspan(off,
                                                                    elem_size);

                if (v.elem_type == MetaElementType::U16) {
                    uint16_t x = 0;
                    std::memcpy(&x, elem.data(), 2);
                    uint8_t tmp[2];
                    le16(x, tmp);
                    b64.append(std::span<const std::byte>(
                        reinterpret_cast<const std::byte*>(tmp), 2));
                } else if (v.elem_type == MetaElementType::I16) {
                    int16_t x = 0;
                    std::memcpy(&x, elem.data(), 2);
                    uint8_t tmp[2];
                    le16(static_cast<uint16_t>(x), tmp);
                    b64.append(std::span<const std::byte>(
                        reinterpret_cast<const std::byte*>(tmp), 2));
                } else if (v.elem_type == MetaElementType::U32
                           || v.elem_type == MetaElementType::F32) {
                    uint32_t x = 0;
                    std::memcpy(&x, elem.data(), 4);
                    uint8_t tmp[4];
                    le32(x, tmp);
                    b64.append(std::span<const std::byte>(
                        reinterpret_cast<const std::byte*>(tmp), 4));
                } else if (v.elem_type == MetaElementType::I32) {
                    int32_t x = 0;
                    std::memcpy(&x, elem.data(), 4);
                    uint8_t tmp[4];
                    le32(static_cast<uint32_t>(x), tmp);
                    b64.append(std::span<const std::byte>(
                        reinterpret_cast<const std::byte*>(tmp), 4));
                } else if (v.elem_type == MetaElementType::U64
                           || v.elem_type == MetaElementType::F64) {
                    uint64_t x = 0;
                    std::memcpy(&x, elem.data(), 8);
                    uint8_t tmp[8];
                    le64(x, tmp);
                    b64.append(std::span<const std::byte>(
                        reinterpret_cast<const std::byte*>(tmp), 8));
                } else if (v.elem_type == MetaElementType::I64) {
                    int64_t x = 0;
                    std::memcpy(&x, elem.data(), 8);
                    uint8_t tmp[8];
                    le64(static_cast<uint64_t>(x), tmp);
                    b64.append(std::span<const std::byte>(
                        reinterpret_cast<const std::byte*>(tmp), 8));
                } else if (v.elem_type == MetaElementType::URational) {
                    URational r;
                    std::memcpy(&r, elem.data(), sizeof(URational));
                    uint8_t tmp[8];
                    le32(r.numer, tmp + 0);
                    le32(r.denom, tmp + 4);
                    b64.append(std::span<const std::byte>(
                        reinterpret_cast<const std::byte*>(tmp), 8));
                } else if (v.elem_type == MetaElementType::SRational) {
                    SRational r;
                    std::memcpy(&r, elem.data(), sizeof(SRational));
                    uint8_t tmp[8];
                    le32(static_cast<uint32_t>(r.numer), tmp + 0);
                    le32(static_cast<uint32_t>(r.denom), tmp + 4);
                    b64.append(std::span<const std::byte>(
                        reinterpret_cast<const std::byte*>(tmp), 8));
                }

                if (w->limit_hit) {
                    return;
                }
            }

            b64.finish();
            return;
        }
    }


    static void emit_entry_key_fields(const MetaStore& store, const Entry& e,
                                      SpanWriter* w,
                                      const XmpDumpOptions& options) noexcept
    {
        const ByteArena& arena = store.arena();
        emit_text_element(w, kIndent4, "omd:keyKind",
                          key_kind_name(e.key.kind));

        // Canonical key text (stable, one-line, kind-specific).
        w->append(kIndent4);
        w->append("<omd:key>");
        switch (e.key.kind) {
        case MetaKeyKind::ExifTag: {
            const std::string_view ifd = arena_string(arena,
                                                      e.key.data.exif_tag.ifd);
            w->append("exif:");
            append_xml_safe_ascii(ifd, w);
            w->append(":");
            char buf[16];
            std::snprintf(buf, sizeof(buf), "0x%04X",
                          static_cast<unsigned>(e.key.data.exif_tag.tag));
            w->append(buf);
            break;
        }
        case MetaKeyKind::Comment: w->append("comment"); break;
        case MetaKeyKind::ExrAttribute: {
            const std::string_view name
                = arena_string(arena, e.key.data.exr_attribute.name);
            w->append("exr:part:");
            append_u64_dec(e.key.data.exr_attribute.part_index, w);
            w->append(":");
            append_xml_safe_ascii(name, w);
            break;
        }
        case MetaKeyKind::IptcDataset: {
            w->append("iptc:");
            append_u64_dec(e.key.data.iptc_dataset.record, w);
            w->append(":");
            append_u64_dec(e.key.data.iptc_dataset.dataset, w);
            break;
        }
        case MetaKeyKind::XmpProperty: {
            const std::string_view ns
                = arena_string(arena, e.key.data.xmp_property.schema_ns);
            const std::string_view path
                = arena_string(arena, e.key.data.xmp_property.property_path);
            w->append("xmp:");
            append_xml_safe_ascii(ns, w);
            w->append(":");
            append_xml_safe_ascii(path, w);
            break;
        }
        case MetaKeyKind::IccHeaderField:
            w->append("icc:header:");
            append_u64_dec(e.key.data.icc_header_field.offset, w);
            break;
        case MetaKeyKind::IccTag:
            w->append("icc:tag:");
            append_u32_hex(e.key.data.icc_tag.signature, w);
            break;
        case MetaKeyKind::PhotoshopIrb:
            w->append("psirb:");
            append_u16_hex(e.key.data.photoshop_irb.resource_id, w);
            break;
        case MetaKeyKind::PhotoshopIrbField:
            w->append("psirb_field:");
            append_u16_hex(e.key.data.photoshop_irb_field.resource_id, w);
            w->append(":");
            append_xml_safe_ascii(
                arena_string(arena, e.key.data.photoshop_irb_field.field), w);
            break;
        case MetaKeyKind::GeotiffKey:
            w->append("geotiff:");
            append_u64_dec(e.key.data.geotiff_key.key_id, w);
            break;
        case MetaKeyKind::PrintImField: {
            const std::string_view field
                = arena_string(arena, e.key.data.printim_field.field);
            w->append("printim:");
            append_xml_safe_ascii(field, w);
            break;
        }
        case MetaKeyKind::BmffField: {
            const std::string_view field
                = arena_string(arena, e.key.data.bmff_field.field);
            w->append("bmff:");
            append_xml_safe_ascii(field, w);
            break;
        }
        case MetaKeyKind::JumbfField: {
            const std::string_view field
                = arena_string(arena, e.key.data.jumbf_field.field);
            w->append("jumbf:");
            append_xml_safe_ascii(field, w);
            break;
        }
        case MetaKeyKind::JumbfCborKey: {
            const std::string_view key
                = arena_string(arena, e.key.data.jumbf_cbor_key.key);
            w->append("jumbf_cbor:");
            append_xml_safe_ascii(key, w);
            break;
        }
        case MetaKeyKind::PngText: {
            const std::string_view keyword
                = arena_string(arena, e.key.data.png_text.keyword);
            const std::string_view field
                = arena_string(arena, e.key.data.png_text.field);
            w->append("png_text:");
            append_xml_safe_ascii(keyword, w);
            w->append(":");
            append_xml_safe_ascii(field, w);
            break;
        }
        }
        w->append("</omd:key>\n");

        if (e.key.kind == MetaKeyKind::ExifTag) {
            const std::string_view ifd = arena_string(arena,
                                                      e.key.data.exif_tag.ifd);
            emit_text_element(w, kIndent4, "omd:ifd", ifd);
            w->append(kIndent4);
            w->append("<omd:tag>");
            append_u16_hex(e.key.data.exif_tag.tag, w);
            w->append("</omd:tag>\n");
            if (options.include_names) {
                const std::string_view n
                    = exif_tag_name(ifd, e.key.data.exif_tag.tag);
                if (!n.empty()) {
                    emit_text_element(w, kIndent4, "omd:tagName", n);
                }
            }
        } else if (e.key.kind == MetaKeyKind::GeotiffKey
                   && options.include_names) {
            const std::string_view n = geotiff_key_name(
                e.key.data.geotiff_key.key_id);
            if (!n.empty()) {
                emit_text_element(w, kIndent4, "omd:tagName", n);
            }
        } else if (e.key.kind == MetaKeyKind::ExrAttribute) {
            emit_u64_element(w, kIndent4, "omd:part",
                             static_cast<uint64_t>(
                                 e.key.data.exr_attribute.part_index));
            const std::string_view name
                = arena_string(arena, e.key.data.exr_attribute.name);
            emit_text_element(w, kIndent4, "omd:attrName", name);
        } else if (e.key.kind == MetaKeyKind::PngText) {
            emit_text_element(w, kIndent4, "omd:pngKeyword",
                              arena_string(arena, e.key.data.png_text.keyword));
            emit_text_element(w, kIndent4, "omd:pngField",
                              arena_string(arena, e.key.data.png_text.field));
        }
    }

}  // namespace


XmpDumpResult
dump_xmp_lossless(const MetaStore& store, std::span<std::byte> out,
                  const XmpDumpOptions& options) noexcept
{
    XmpDumpResult r;

    SpanWriter w(out, options.limits.max_output_bytes);

    static constexpr std::array<XmpNsDecl, 1> kDecls = {
        XmpNsDecl { "omd", kXmpNsOpenMetaDump },
    };
    emit_xmp_packet_begin(&w, std::span<const XmpNsDecl>(kDecls.data(),
                                                         kDecls.size()));

    emit_u64_element(&w, kIndent3, "omd:formatVersion", 1);
    emit_u64_element(&w, kIndent3, "omd:blockCount",
                     static_cast<uint64_t>(store.block_count()));

    w.append(kIndent3);
    w.append("<omd:entries>\n");
    w.append(kIndent4);
    w.append("<rdf:Seq>\n");

    const ByteArena& arena = store.arena();

    uint32_t emitted = 0;
    for (BlockId block = 0; block < store.block_count(); ++block) {
        const std::span<const EntryId> ids = store.entries_in_block(block);
        for (size_t i = 0; i < ids.size(); ++i) {
            const Entry& e = store.entry(ids[i]);
            if (any(e.flags, EntryFlags::Deleted)) {
                continue;
            }
            if (options.limits.max_entries != 0U
                && emitted >= options.limits.max_entries) {
                w.limit_hit = true;
                break;
            }

            w.append(kIndent4);
            w.append("<rdf:li rdf:parseType=\"Resource\">\n");

            emit_entry_key_fields(store, e, &w, options);

            emit_text_element(&w, kIndent4, "omd:valueKind",
                              value_kind_name(e.value.kind));
            emit_text_element(&w, kIndent4, "omd:elemType",
                              elem_type_name(e.value.elem_type));
            emit_text_element(&w, kIndent4, "omd:textEncoding",
                              text_encoding_name(e.value.text_encoding));
            emit_u64_element(&w, kIndent4, "omd:count",
                             static_cast<uint64_t>(e.value.count));

            // Lossless payload (base64).
            {
                uint64_t value_bytes = 0;
                w.append(kIndent4);
                w.append("<omd:valueBase64>");
                emit_value_base64(arena, e.value, &w, &value_bytes);
                w.append("</omd:valueBase64>\n");
                emit_u64_element(&w, kIndent4, "omd:valueBytes", value_bytes);
                if (e.value.kind == MetaValueKind::Bytes
                    || e.value.kind == MetaValueKind::Text) {
                    emit_text_element(&w, kIndent4, "omd:valueEncoding", "raw");
                } else if (e.value.kind == MetaValueKind::Array
                           || e.value.kind == MetaValueKind::Scalar) {
                    emit_text_element(&w, kIndent4, "omd:valueEncoding", "le");
                }
            }

            if (options.include_origin) {
                emit_u64_element(&w, kIndent4, "omd:originBlock",
                                 static_cast<uint64_t>(e.origin.block));
                emit_u64_element(&w, kIndent4, "omd:originOrder",
                                 static_cast<uint64_t>(e.origin.order_in_block));
            }
            if (options.include_wire) {
                emit_text_element(&w, kIndent4, "omd:wireFamily",
                                  wire_family_name(e.origin.wire_type.family));
                emit_u64_element(&w, kIndent4, "omd:wireTypeCode",
                                 static_cast<uint64_t>(e.origin.wire_type.code));
                emit_u64_element(&w, kIndent4, "omd:wireCount",
                                 static_cast<uint64_t>(e.origin.wire_count));
                if (e.key.kind == MetaKeyKind::ExrAttribute) {
                    std::string_view type_name;
                    if (e.origin.wire_type_name.size > 0U) {
                        type_name = arena_string(arena,
                                                 e.origin.wire_type_name);
                    } else {
                        type_name = exr_wire_type_name(e.origin.wire_type.code);
                    }
                    if (!type_name.empty()) {
                        emit_text_element(&w, kIndent4, "omd:exrTypeName",
                                          type_name);
                    }
                }
            }
            if (options.include_flags) {
                emit_u64_element(&w, kIndent4, "omd:flags",
                                 static_cast<uint64_t>(
                                     static_cast<uint32_t>(e.flags)));
            }

            w.append(kIndent4);
            w.append("</rdf:li>\n");

            emitted += 1;
            if (w.limit_hit) {
                break;
            }
        }
        if (w.limit_hit) {
            break;
        }
    }

    w.append(kIndent4);
    w.append("</rdf:Seq>\n");
    w.append(kIndent3);
    w.append("</omd:entries>\n");
    emit_u64_element(&w, kIndent3, "omd:entriesWritten",
                     static_cast<uint64_t>(emitted));
    emit_xmp_packet_end(&w);

    r.entries = emitted;
    r.text_sanitized = w.text_sanitized;

    if (w.limit_hit) {
        r.status = XmpDumpStatus::LimitExceeded;
    } else if (w.needed > static_cast<uint64_t>(out.size())) {
        r.status = XmpDumpStatus::OutputTruncated;
    } else {
        r.status = XmpDumpStatus::Ok;
    }

    r.written = (w.written < w.needed) ? w.written : w.needed;
    r.needed  = w.needed;
    return r;
}


namespace {

    static bool is_simple_xmp_property_name(std::string_view name) noexcept
    {
        if (name.empty())
            return false;
        const auto valid_start = [](unsigned char c) noexcept {
            return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
        };
        if (!valid_start(static_cast<unsigned char>(name.front())))
            return false;
        for (size_t i = 1U; i < name.size(); ++i) {
            const unsigned char c = static_cast<unsigned char>(name[i]);
            if (!valid_start(c) && !(c >= '0' && c <= '9') && c != '.'
                && c != '-') {
                return false;
            }
        }
        return true;
    }

    static bool
    split_qualified_xmp_property_name(std::string_view s,
                                      std::string_view* out_prefix,
                                      std::string_view* out_name) noexcept
    {
        if (!out_prefix || !out_name) {
            return false;
        }
        *out_prefix = {};
        *out_name   = {};
        if (s.empty()) {
            return false;
        }

        const size_t colon = s.find(':');
        if (colon == std::string_view::npos) {
            if (!is_simple_xmp_property_name(s)) {
                return false;
            }
            *out_name = s;
            return true;
        }

        if (colon == 0U || colon + 1U >= s.size()) {
            return false;
        }
        if (s.find(':', colon + 1U) != std::string_view::npos) {
            return false;
        }

        const std::string_view prefix = s.substr(0, colon);
        const std::string_view name   = s.substr(colon + 1U);
        if (!is_simple_xmp_property_name(prefix)
            || !is_simple_xmp_property_name(name)) {
            return false;
        }

        *out_prefix = prefix;
        *out_name   = name;
        return true;
    }

    static bool resolve_qualified_xmp_property_name(
        std::string_view fallback_prefix, std::string_view s,
        std::string_view* out_prefix, std::string_view* out_name) noexcept
    {
        if (!out_prefix || !out_name || fallback_prefix.empty()) {
            return false;
        }
        std::string_view prefix;
        std::string_view name;
        if (!split_qualified_xmp_property_name(s, &prefix, &name)) {
            return false;
        }
        *out_prefix = prefix.empty() ? fallback_prefix : prefix;
        *out_name   = name;
        return true;
    }


    static bool is_makernote_ifd(std::string_view ifd) noexcept
    {
        return ifd.starts_with("mk_") || ifd.starts_with("mkifd");
    }


    static bool ifd_to_portable_prefix(std::string_view ifd, uint16_t tag,
                                       std::string_view* out_prefix) noexcept
    {
        if (!out_prefix) {
            return false;
        }
        *out_prefix = {};

        if (ifd.empty() || is_makernote_ifd(ifd)) {
            return false;
        }
        // Directory pointers identify byte positions in this TIFF only.
        // Check numbers before resolving aliases such as ExifTag and GPSTag.
        if (tag == 0x014AU || tag == 0x0190U || tag == 0x8769U || tag == 0x8825U
            || tag == 0xA005U || tag == 0xC6F5U) {
            return false;
        }
        if (ifd == "exififd" || ifd.ends_with("_exififd")) {
            if (ifd != "exififd" && detail::is_exif_ifd_image_layout_tag(tag)) {
                return false;
            }
            *out_prefix = "exif";
            return true;
        }
        if (ifd == "gpsifd" || ifd.ends_with("_gpsifd")) {
            *out_prefix = "exif";
            return true;
        }
        if (ifd == "interopifd" || ifd.ends_with("_interopifd")) {
            *out_prefix = "exif";
            return true;
        }
        if (ifd.starts_with("ifd") || ifd.starts_with("subifd")) {
            if (ifd != "ifd0" && detail::is_tiff_image_layout_tag(tag)) {
                return false;
            }
            *out_prefix = "tiff";
            return true;
        }
        return false;
    }

    static std::string_view
    portable_exif_output_prefix(std::string_view prefix, uint16_t tag,
                                XmpPortableProfile profile) noexcept
    {
        if (profile == XmpPortableProfile::Standard && prefix == "tiff"
            && (tag == 0x0131U || tag == 0x0132U)) {
            return "xmp";
        }
        return prefix;
    }

    static bool exif_tag_is_nonportable_blob(uint16_t tag) noexcept
    {
        switch (tag) {
        case 0x0140:  // ColorMap
        case 0x015B:  // JPEGTables
        case 0x02BC:  // XMLPacket
        case 0x83BB:  // IPTC
        case 0x8649:  // Photoshop
        case 0x8773:  // ICCProfile
        case 0x927C:  // MakerNote
        case 0xC634:  // DNGPrivateData
            return true;
        default: return false;
        }
    }

    static bool portable_prefix_is_standard(std::string_view prefix) noexcept;

    static bool xmp_property_is_nonportable_blob(std::string_view prefix,
                                                 std::string_view name) noexcept
    {
        if (name.empty()) {
            return true;
        }
        // An explicitly selected custom text field does not carry TIFF tag 700.
        if (name == "XMLPacket" && portable_prefix_is_standard(prefix)) {
            return true;
        }
        if (prefix == "exif" && name == "MakerNote") {
            return true;
        }
        if (prefix == "tiff"
            && (name == "IPTC" || name == "Photoshop" || name == "ICCProfile"
                || name == "DNGPrivateData" || name == "ColorMap"
                || name == "JPEGTables")) {
            return true;
        }
        return false;
    }

    static std::string_view canonical_portable_property_name(
        std::string_view prefix, std::string_view name,
        XmpPortableProfile profile = XmpPortableProfile::Compatibility) noexcept
    {
        if (name.empty()) {
            return {};
        }

        if (profile == XmpPortableProfile::Standard && prefix == "exifEX"
            && (name == "ISO" || name == "ISOSpeedRatings")) {
            return "PhotographicSensitivity";
        }

        if (prefix == "tiff") {
            if (profile == XmpPortableProfile::Standard
                && name == "ImageHeight") {
                return "ImageLength";
            }
            if (name == "ImageLength") {
                if (profile == XmpPortableProfile::Standard)
                    return name;
                return "ImageHeight";
            }
            return name;
        }

        if (prefix != "exif") {
            return name;
        }

        if (profile == XmpPortableProfile::Standard) {
            if (name == "ExposureCompensation")
                return "ExposureBiasValue";
            if (name == "ExifImageWidth")
                return "PixelXDimension";
            if (name == "ExifImageHeight")
                return "PixelYDimension";
            if (name == "FocalLengthIn35mmFormat")
                return "FocalLengthIn35mmFilm";
            return name;
        }

        if (name == "ExposureBiasValue") {
            return "ExposureCompensation";
        }
        if (name == "ISOSpeedRatings") {
            return "ISO";
        }
        if (name == "PixelXDimension") {
            return "ExifImageWidth";
        }
        if (name == "PixelYDimension") {
            return "ExifImageHeight";
        }
        if (name == "FocalLengthIn35mmFilm") {
            return "FocalLengthIn35mmFormat";
        }
        return name;
    }

    static bool portable_exif_ex_identity_tag(uint16_t tag) noexcept
    {
        return tag == 0xa430U || tag == 0xa431U || tag == 0xa432U
               || tag == 0xa433U || tag == 0xa434U || tag == 0xa435U
               || tag == detail::kLearningOptOutInTag
               || detail::exif3_text_tag(tag)
               || detail::development_correction_tag(tag);
    }

    static bool portable_sensitivity_value_valid(uint16_t tag,
                                                 const MetaValue& value) noexcept
    {
        if (value.kind != MetaValueKind::Scalar || value.count != 1U)
            return false;
        if (tag == 0x8827U)
            return value.elem_type == MetaElementType::U16
                   && value.data.u64 > 0U && value.data.u64 <= UINT16_MAX;
        if (tag == 0x8830U)
            return value.elem_type == MetaElementType::U16
                   && value.data.u64 <= 7U;
        return value.elem_type == MetaElementType::U32 && value.data.u64 > 0U
               && value.data.u64 <= UINT32_MAX;
    }

    static bool
    portable_has_sensitivity_type(const ByteArena& arena,
                                  std::span<const Entry> entries) noexcept
    {
        for (const Entry& entry : entries) {
            if (!any(entry.flags, EntryFlags::Deleted)
                && entry.key.kind == MetaKeyKind::ExifTag
                && entry.key.data.exif_tag.tag == 0x8830U
                && portable_sensitivity_value_valid(0x8830U, entry.value)
                && arena_string(arena, entry.key.data.exif_tag.ifd)
                       == "exififd")
                return true;
        }
        return false;
    }

    static std::string_view portable_property_name_for_exif_tag(
        std::string_view prefix, std::string_view ifd, uint16_t tag,
        std::string_view fallback_name,
        XmpPortableProfile profile = XmpPortableProfile::Compatibility) noexcept
    {
        if (profile == XmpPortableProfile::Standard && prefix == "xmp") {
            if (tag == 0x0132U)
                return "ModifyDate";
            if (tag == 0x0131U)
                return "CreatorTool";
        }
        if (prefix == "exifEX" && ifd == "exififd" && tag == 0x8827U)
            return "PhotographicSensitivity";
        return canonical_portable_property_name(prefix, fallback_name, profile);
    }

    static std::string_view
    portable_xmp_alias_name_for_exif_tag(std::string_view ifd, uint16_t tag,
                                         XmpPortableProfile profile) noexcept
    {
        const bool is_tiff_ifd = ifd.starts_with("ifd")
                                 || ifd.starts_with("subifd");
        const bool is_exif_ifd = ifd == "exififd" || ifd.ends_with("_exififd");

        if (is_tiff_ifd && tag == 0x0132U) {
            return profile == XmpPortableProfile::Standard ? std::string_view {}
                                                           : "ModifyDate";
        }
        if (is_exif_ifd && tag == 0x9004U) {
            return profile == XmpPortableProfile::Standard ? std::string_view {}
                                                           : "CreateDate";
        }
        return {};
    }


    static constexpr std::array<XmpNsDecl, 27U> kKnownPortableNamespaces = {
        XmpNsDecl { "xmp", kXmpNsXmp },
        XmpNsDecl { "tiff", kXmpNsTiff },
        XmpNsDecl { "exif", kXmpNsExif },
        XmpNsDecl { "exifEX", kXmpNsExifEX },
        XmpNsDecl { "aux", kXmpNsExifAux },
        XmpNsDecl { "dc", kXmpNsDc },
        XmpNsDecl { "pdf", kXmpNsPdf },
        XmpNsDecl { "xmpBJ", kXmpNsXmpBJ },
        XmpNsDecl { "plus", kXmpNsPlus },
        XmpNsDecl { "crs", kXmpNsCrs },
        XmpNsDecl { "dng", kXmpNsDng },
        XmpNsDecl { "lr", kXmpNsLr },
        XmpNsDecl { "xmpDM", kXmpNsXmpDM },
        XmpNsDecl { "xmpMM", kXmpNsXmpMM },
        XmpNsDecl { "xmpTPg", kXmpNsXmpTPg },
        XmpNsDecl { "xmpRights", kXmpNsXmpRights },
        XmpNsDecl { "stDim", kXmpNsStDim },
        XmpNsDecl { "stEvt", kXmpNsStEvt },
        XmpNsDecl { "stFnt", kXmpNsStFnt },
        XmpNsDecl { "stJob", kXmpNsStJob },
        XmpNsDecl { "stMfs", kXmpNsStMfs },
        XmpNsDecl { "stRef", kXmpNsStRef },
        XmpNsDecl { "stVer", kXmpNsStVer },
        XmpNsDecl { "xmpG", kXmpNsXmpG },
        XmpNsDecl { "photoshop", kXmpNsPhotoshop },
        XmpNsDecl { "Iptc4xmpCore", kXmpNsIptc4xmpCore },
        XmpNsDecl { "Iptc4xmpExt", kXmpNsIptc4xmpExt },
    };

    static bool xmp_ns_to_portable_prefix(std::string_view ns,
                                          std::string_view* out_prefix) noexcept
    {
        if (!out_prefix)
            return false;
        *out_prefix = {};
        for (const XmpNsDecl& name_space : kKnownPortableNamespaces) {
            if (name_space.uri == ns) {
                *out_prefix = name_space.prefix;
                return true;
            }
        }
        return false;
    }

    static bool xmp_namespace_uri_is_xml_attr_safe(std::string_view uri) noexcept
    {
        if (uri.empty()) {
            return false;
        }
        for (size_t i = 0; i < uri.size(); ++i) {
            const unsigned char c = static_cast<unsigned char>(uri[i]);
            if (c < 0x20U || c > 0x7EU || c == '"' || c == '&' || c == '<'
                || c == '>') {
                return false;
            }
        }
        return true;
    }

    static bool portable_prefix_is_standard(std::string_view prefix) noexcept
    {
        if (prefix == "x" || prefix == "rdf" || prefix == "xml")
            return true;
        return std::any_of(
            kKnownPortableNamespaces.begin(), kKnownPortableNamespaces.end(),
            [prefix](const XmpNsDecl& name_space) {
                return name_space.prefix == prefix;
            });
    }

    static bool prefix_is_xml_reserved(std::string_view prefix) noexcept
    {
        return prefix.size() >= 3U
               && (prefix[0] == 'x' || prefix[0] == 'X')
               && (prefix[1] == 'm' || prefix[1] == 'M')
               && (prefix[2] == 'l' || prefix[2] == 'L');
    }

    static bool portable_custom_ns_prefix_for_uri(
        std::string_view ns, std::span<const PortableCustomNsDecl> decls,
        std::string_view* out_prefix) noexcept
    {
        if (!out_prefix) {
            return false;
        }
        *out_prefix = {};
        for (size_t i = 0; i < decls.size(); ++i) {
            if (decls[i].uri == ns) {
                *out_prefix = decls[i].prefix;
                return true;
            }
        }
        return false;
    }

    static bool
    portable_ns_to_prefix(std::string_view ns,
                          std::span<const PortableCustomNsDecl> decls,
                          std::string_view* out_prefix) noexcept
    {
        if (xmp_ns_to_portable_prefix(ns, out_prefix)) {
            return true;
        }
        return portable_custom_ns_prefix_for_uri(ns, decls, out_prefix);
    }

    static std::string_view portable_property_name_for_existing_xmp(
        std::string_view prefix, std::string_view name,
        XmpPortableProfile profile = XmpPortableProfile::Compatibility) noexcept
    {
        return canonical_portable_property_name(prefix, name, profile);
    }

    static bool resolve_existing_xmp_component_to_portable(
        std::string_view default_prefix, std::string_view component,
        std::string_view* out_component_prefix,
        std::string_view* out_portable_name) noexcept
    {
        if (!out_component_prefix || !out_portable_name
            || default_prefix.empty() || component.empty()) {
            return false;
        }
        *out_component_prefix = {};
        *out_portable_name    = {};

        std::string_view raw_prefix;
        std::string_view raw_name;
        if (!split_qualified_xmp_property_name(component, &raw_prefix,
                                               &raw_name)) {
            return false;
        }

        const std::string_view portable_prefix = raw_prefix.empty()
                                                     ? default_prefix
                                                     : raw_prefix;
        const std::string_view portable_name
            = portable_property_name_for_existing_xmp(portable_prefix,
                                                      raw_name);
        if (portable_name.empty()) {
            return false;
        }

        *out_component_prefix = portable_prefix;
        *out_portable_name    = portable_name;
        return true;
    }

    static bool
    standard_existing_xmp_st_ref_child_name(std::string_view child) noexcept
    {
        return child == "documentID" || child == "instanceID"
               || child == "filePath" || child == "fromPart"
               || child == "lastModifyDate" || child == "manageTo"
               || child == "manageUI" || child == "manager"
               || child == "managerVariant" || child == "maskMarkers"
               || child == "partMapping" || child == "renditionClass"
               || child == "renditionParams" || child == "toPart";
    }

    static bool
    standard_existing_xmp_st_dim_child_name(std::string_view child) noexcept
    {
        return child == "w" || child == "h" || child == "unit";
    }

    static bool
    standard_existing_xmp_st_job_child_name(std::string_view child) noexcept
    {
        return child == "id" || child == "name" || child == "url";
    }

    static bool
    standard_existing_xmp_st_fnt_child_name(std::string_view child) noexcept
    {
        return child == "fontName" || child == "childFontFiles";
    }

    static bool
    standard_existing_xmp_st_mfs_child_name(std::string_view child) noexcept
    {
        return child == "linkForm" || child == "reference";
    }

    static bool
    standard_existing_xmp_st_ver_child_name(std::string_view child) noexcept
    {
        return child == "version" || child == "comments" || child == "modifier"
               || child == "modifyDate" || child == "event";
    }

    static bool
    standard_existing_xmp_st_evt_child_name(std::string_view child) noexcept
    {
        return child == "action" || child == "changed" || child == "instanceID"
               || child == "parameters" || child == "softwareAgent"
               || child == "when";
    }

    static bool
    standard_existing_xmp_xmp_g_child_name(std::string_view child) noexcept
    {
        return child == "groupName" || child == "groupType"
               || child == "swatchName" || child == "mode" || child == "red"
               || child == "green" || child == "blue";
    }

    static std::string_view standard_existing_xmp_qualified_component_literal(
        std::string_view prefix, std::string_view child) noexcept
    {
        if (prefix == "stRef") {
            if (child == "documentID") {
                return "stRef:documentID";
            }
            if (child == "instanceID") {
                return "stRef:instanceID";
            }
            if (child == "filePath") {
                return "stRef:filePath";
            }
            if (child == "fromPart") {
                return "stRef:fromPart";
            }
            if (child == "lastModifyDate") {
                return "stRef:lastModifyDate";
            }
            if (child == "manageTo") {
                return "stRef:manageTo";
            }
            if (child == "manageUI") {
                return "stRef:manageUI";
            }
            if (child == "manager") {
                return "stRef:manager";
            }
            if (child == "managerVariant") {
                return "stRef:managerVariant";
            }
            if (child == "maskMarkers") {
                return "stRef:maskMarkers";
            }
            if (child == "partMapping") {
                return "stRef:partMapping";
            }
            if (child == "renditionClass") {
                return "stRef:renditionClass";
            }
            if (child == "renditionParams") {
                return "stRef:renditionParams";
            }
            if (child == "toPart") {
                return "stRef:toPart";
            }
        }
        if (prefix == "stDim") {
            if (child == "w") {
                return "stDim:w";
            }
            if (child == "h") {
                return "stDim:h";
            }
            if (child == "unit") {
                return "stDim:unit";
            }
        }
        if (prefix == "stJob") {
            if (child == "id") {
                return "stJob:id";
            }
            if (child == "name") {
                return "stJob:name";
            }
            if (child == "url") {
                return "stJob:url";
            }
        }
        if (prefix == "stFnt") {
            if (child == "fontName") {
                return "stFnt:fontName";
            }
            if (child == "childFontFiles") {
                return "stFnt:childFontFiles";
            }
        }
        if (prefix == "stMfs") {
            if (child == "linkForm") {
                return "stMfs:linkForm";
            }
            if (child == "reference") {
                return "stMfs:reference";
            }
        }
        if (prefix == "stVer") {
            if (child == "version") {
                return "stVer:version";
            }
            if (child == "comments") {
                return "stVer:comments";
            }
            if (child == "modifier") {
                return "stVer:modifier";
            }
            if (child == "modifyDate") {
                return "stVer:modifyDate";
            }
            if (child == "event") {
                return "stVer:event";
            }
        }
        if (prefix == "stEvt") {
            if (child == "action") {
                return "stEvt:action";
            }
            if (child == "changed") {
                return "stEvt:changed";
            }
            if (child == "instanceID") {
                return "stEvt:instanceID";
            }
            if (child == "parameters") {
                return "stEvt:parameters";
            }
            if (child == "softwareAgent") {
                return "stEvt:softwareAgent";
            }
            if (child == "when") {
                return "stEvt:when";
            }
        }
        if (prefix == "xmpG") {
            if (child == "groupName") {
                return "xmpG:groupName";
            }
            if (child == "groupType") {
                return "xmpG:groupType";
            }
            if (child == "swatchName") {
                return "xmpG:swatchName";
            }
            if (child == "mode") {
                return "xmpG:mode";
            }
            if (child == "red") {
                return "xmpG:red";
            }
            if (child == "green") {
                return "xmpG:green";
            }
            if (child == "blue") {
                return "xmpG:blue";
            }
        }
        return {};
    }

    static bool standard_existing_xmp_normalize_structured_child_prefix(
        std::string_view prefix, std::string_view base,
        std::string_view* child_prefix, std::string_view* child) noexcept
    {
        if (!child_prefix || !child || child->empty()
            || *child_prefix != prefix) {
            return false;
        }

        std::string_view canonical_prefix;
        if (prefix == "xmpBJ" && base == "JobRef"
            && standard_existing_xmp_st_job_child_name(*child)) {
            canonical_prefix = "stJob";
        } else if (prefix == "Iptc4xmpExt"
                   && (base == "LocationShown" || base == "LocationCreated")
                   && *child == "Identifier") {
            canonical_prefix = "xmp";
        } else if (prefix == "Iptc4xmpExt"
                   && (base == "LocationShown" || base == "LocationCreated")
                   && (*child == "GPSLatitude" || *child == "GPSLongitude"
                       || *child == "GPSAltitude"
                       || *child == "GPSAltitudeRef")) {
            canonical_prefix = "exif";
        } else if (((prefix == "xmpTPg" && base == "MaxPageSize")
                    || (prefix == "xmpDM" && base == "videoFrameSize"))
                   && standard_existing_xmp_st_dim_child_name(*child)) {
            canonical_prefix = "stDim";
        } else if (prefix == "xmpTPg" && base == "Fonts"
                   && standard_existing_xmp_st_fnt_child_name(*child)) {
            canonical_prefix = "stFnt";
        } else if (prefix == "xmpTPg"
                   && (base == "Colorants" || base == "SwatchGroups")
                   && standard_existing_xmp_xmp_g_child_name(*child)) {
            canonical_prefix = "xmpG";
        } else if (prefix == "xmpDM" && base == "videoAlphaPremultipleColor"
                   && standard_existing_xmp_xmp_g_child_name(*child)) {
            canonical_prefix = "xmpG";
        } else if (prefix == "xmpMM" && base == "Pantry"
                   && *child == "format") {
            canonical_prefix = "dc";
        } else if (prefix == "xmpMM"
                   && (base == "DerivedFrom" || base == "ManagedFrom"
                       || base == "RenditionOf" || base == "Ingredients")
                   && standard_existing_xmp_st_ref_child_name(*child)) {
            canonical_prefix = "stRef";
        } else if (prefix == "xmpMM" && base == "Manifest"
                   && standard_existing_xmp_st_mfs_child_name(*child)) {
            canonical_prefix = "stMfs";
        } else if (prefix == "xmpMM" && base == "Versions"
                   && standard_existing_xmp_st_ver_child_name(*child)) {
            canonical_prefix = "stVer";
        } else if (prefix == "xmpMM" && base == "History"
                   && standard_existing_xmp_st_evt_child_name(*child)) {
            canonical_prefix = "stEvt";
        } else {
            return false;
        }

        *child_prefix = canonical_prefix;
        return true;
    }

    static bool standard_existing_xmp_normalize_nested_grandchild_prefix(
        std::string_view prefix, std::string_view base,
        std::string_view child_prefix, std::string_view child,
        std::string_view* grandchild_prefix,
        std::string_view* grandchild) noexcept
    {
        if (!grandchild_prefix || !grandchild || grandchild->empty()
            || *grandchild_prefix != prefix) {
            return false;
        }

        std::string_view canonical_prefix;
        if (prefix == "xmpMM" && base == "Manifest" && child_prefix == "stMfs"
            && child == "reference"
            && standard_existing_xmp_st_ref_child_name(*grandchild)) {
            canonical_prefix = "stRef";
        } else if (prefix == "xmpMM" && base == "Versions"
                   && child_prefix == "stVer" && child == "event"
                   && standard_existing_xmp_st_evt_child_name(*grandchild)) {
            canonical_prefix = "stEvt";
        } else if (prefix == "xmpTPg" && base == "SwatchGroups"
                   && child == "Colorants"
                   && standard_existing_xmp_xmp_g_child_name(*grandchild)) {
            canonical_prefix = "xmpG";
        } else {
            return false;
        }

        *grandchild_prefix = canonical_prefix;
        return true;
    }

    static bool resolve_existing_xmp_structured_child_to_portable(
        std::string_view prefix, std::string_view base,
        std::string_view component, std::string_view* out_component_prefix,
        std::string_view* out_portable_name, bool* out_normalized) noexcept
    {
        if (!resolve_existing_xmp_component_to_portable(prefix, component,
                                                        out_component_prefix,
                                                        out_portable_name)) {
            return false;
        }

        bool normalized
            = standard_existing_xmp_normalize_structured_child_prefix(
                prefix, base, out_component_prefix, out_portable_name);
        if (out_normalized) {
            *out_normalized = normalized;
        }
        return true;
    }

    static bool resolve_existing_xmp_nested_grandchild_to_portable(
        std::string_view prefix, std::string_view base,
        std::string_view child_prefix, std::string_view child,
        std::string_view component, std::string_view* out_component_prefix,
        std::string_view* out_portable_name, bool* out_normalized) noexcept
    {
        if (!resolve_existing_xmp_component_to_portable(prefix, component,
                                                        out_component_prefix,
                                                        out_portable_name)) {
            return false;
        }

        bool normalized
            = standard_existing_xmp_normalize_nested_grandchild_prefix(
                prefix, base, child_prefix, child, out_component_prefix,
                out_portable_name);
        if (out_normalized) {
            *out_normalized = normalized;
        }
        return true;
    }

    static bool existing_standard_portable_property_is_managed(
        std::string_view prefix, std::string_view name) noexcept
    {
        if (prefix == "tiff" || prefix == "exif") {
            return !name.empty();
        }

        if (prefix == "exifEX") {
            return name == "Gamma" || name == "CompositeImage"
                   || name == "DevelopmentType"
                   || name == "DevelopmentTypeDescription"
                   || name == "DistortionCorrection"
                   || name == "ChromaticAberrationCorrection"
                   || name == "ShadingCorrection"
                   || name == "NoiseReduction"
                   || name == "SourceImageNumberOfCompositeImage"
                   || name == "CompositeImageCount"
                   || name == "SourceExposureTimesOfCompositeImage"
                   || name == "CompositeImageExposureTimes"
                   || name == "PhotographicSensitivity"
                   || name == "SensitivityType"
                   || name == "StandardOutputSensitivity"
                   || name == "RecommendedExposureIndex" || name == "ISOSpeed"
                   || name == "ISOSpeedLatitudeyyy"
                   || name == "ISOSpeedLatitudezzz" || name == "CameraOwnerName"
                   || name == "BodySerialNumber" || name == "LensMake"
                   || name == "LensModel" || name == "LensSerialNumber"
                   || name == "LensSpecification" || name == "LearningOptOutIn";
        }

        if (prefix == "xmp") {
            return name == "ModifyDate" || name == "CreateDate"
                   || name == "CreatorTool";
        }

        if (prefix == "dc") {
            return name == "title" || name == "subject" || name == "creator"
                   || name == "rights" || name == "description";
        }

        if (prefix == "photoshop") {
            return name == "DateCreated" || name == "Category"
                   || name == "SupplementalCategories" || name == "Instructions"
                   || name == "AuthorsPosition" || name == "City"
                   || name == "State" || name == "Country"
                   || name == "TransmissionReference" || name == "Headline"
                   || name == "Credit" || name == "Source"
                   || name == "CaptionWriter" || name == "Urgency";
        }

        if (prefix == "Iptc4xmpCore") {
            return name == "Location" || name == "CountryCode"
                   || name == "LocationCreated";
        }

        return false;
    }

    static bool parse_indexed_xmp_property_name(std::string_view path,
                                                std::string_view* out_base,
                                                uint32_t* out_index) noexcept
    {
        if (!out_base || !out_index) {
            return false;
        }
        *out_base  = {};
        *out_index = 0U;

        const size_t lb = path.rfind('[');
        if (lb == std::string_view::npos || lb + 2U >= path.size()
            || path.back() != ']') {
            return false;
        }

        const std::string_view base = path.substr(0, lb);
        std::string_view base_prefix;
        std::string_view base_name;
        if (!split_qualified_xmp_property_name(base, &base_prefix, &base_name)) {
            return false;
        }

        const std::string_view idx = path.substr(lb + 1U,
                                                 path.size() - lb - 2U);
        uint64_t parsed_idx        = 0U;
        for (size_t i = 0; i < idx.size(); ++i) {
            const char c = idx[i];
            if (c < '0' || c > '9') {
                return false;
            }
            parsed_idx = parsed_idx * 10U + static_cast<uint64_t>(c - '0');
            if (parsed_idx > UINT32_MAX) {
                return false;
            }
        }
        if (parsed_idx == 0U) {
            return false;
        }

        *out_base  = base;
        *out_index = static_cast<uint32_t>(parsed_idx);
        return true;
    }

    static bool xmp_lang_value_is_safe(std::string_view s) noexcept
    {
        if (s.empty()) {
            return false;
        }
        for (size_t i = 0; i < s.size(); ++i) {
            const char c  = s[i];
            const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
                            || (c >= '0' && c <= '9') || c == '-';
            if (!ok) {
                return false;
            }
        }
        return true;
    }

    static bool
    parse_lang_alt_xmp_property_name(std::string_view path,
                                     std::string_view* out_base,
                                     std::string_view* out_lang) noexcept
    {
        if (!out_base || !out_lang) {
            return false;
        }
        *out_base = {};
        *out_lang = {};

        static constexpr std::string_view kMarker = "[@xml:lang=";
        const size_t lb                           = path.rfind(kMarker);
        if (lb == std::string_view::npos || !path.ends_with(']')) {
            return false;
        }

        const std::string_view base = path.substr(0, lb);
        std::string_view base_prefix;
        std::string_view base_name;
        if (!split_qualified_xmp_property_name(base, &base_prefix, &base_name)) {
            return false;
        }

        const size_t lang_begin = lb + kMarker.size();
        if (lang_begin >= path.size() - 1U) {
            return false;
        }

        const std::string_view lang
            = path.substr(lang_begin, path.size() - lang_begin - 1U);
        if (!xmp_lang_value_is_safe(lang)) {
            return false;
        }

        *out_base = base;
        *out_lang = lang;
        return true;
    }

    static bool
    parse_structured_xmp_property_name(std::string_view path,
                                       std::string_view* out_base,
                                       std::string_view* out_child) noexcept
    {
        if (!out_base || !out_child) {
            return false;
        }
        *out_base  = {};
        *out_child = {};

        const size_t slash = path.find('/');
        if (slash == std::string_view::npos || slash == 0U
            || slash + 1U >= path.size()) {
            return false;
        }
        if (path.find('/', slash + 1U) != std::string_view::npos) {
            return false;
        }

        const std::string_view base  = path.substr(0, slash);
        const std::string_view child = path.substr(slash + 1U);
        std::string_view child_prefix;
        std::string_view child_name;
        if (!is_simple_xmp_property_name(base)
            || !split_qualified_xmp_property_name(child, &child_prefix,
                                                  &child_name)) {
            return false;
        }

        *out_base  = base;
        *out_child = child;
        return true;
    }

    static bool parse_indexed_structured_xmp_property_name(
        std::string_view path, std::string_view* out_base, uint32_t* out_index,
        std::string_view* out_child) noexcept
    {
        if (!out_base || !out_index || !out_child) {
            return false;
        }
        *out_base  = {};
        *out_index = 0U;
        *out_child = {};

        const size_t slash = path.find('/');
        if (slash == std::string_view::npos || slash == 0U
            || slash + 1U >= path.size()) {
            return false;
        }
        if (path.find('/', slash + 1U) != std::string_view::npos) {
            return false;
        }

        const std::string_view left  = path.substr(0, slash);
        const std::string_view child = path.substr(slash + 1U);
        std::string_view base;
        uint32_t index = 0U;
        std::string_view child_prefix;
        std::string_view child_name;
        if (!parse_indexed_xmp_property_name(left, &base, &index)
            || !split_qualified_xmp_property_name(child, &child_prefix,
                                                  &child_name)) {
            return false;
        }

        *out_base  = base;
        *out_index = index;
        *out_child = child;
        return true;
    }

    static bool parse_structured_lang_alt_xmp_property_name(
        std::string_view path, std::string_view* out_base,
        std::string_view* out_child, std::string_view* out_lang) noexcept
    {
        if (!out_base || !out_child || !out_lang) {
            return false;
        }
        *out_base  = {};
        *out_child = {};
        *out_lang  = {};

        const size_t slash = path.find('/');
        if (slash == std::string_view::npos || slash == 0U
            || slash + 1U >= path.size()) {
            return false;
        }
        if (path.find('/', slash + 1U) != std::string_view::npos) {
            return false;
        }

        const std::string_view base = path.substr(0, slash);
        std::string_view child;
        std::string_view child_prefix;
        std::string_view child_name;
        std::string_view lang;
        if (!is_simple_xmp_property_name(base)
            || !parse_lang_alt_xmp_property_name(path.substr(slash + 1U),
                                                 &child, &lang)) {
            return false;
        }
        if (!split_qualified_xmp_property_name(child, &child_prefix,
                                               &child_name)) {
            return false;
        }

        *out_base  = base;
        *out_child = child;
        *out_lang  = lang;
        return true;
    }

    static bool parse_indexed_structured_lang_alt_xmp_property_name(
        std::string_view path, std::string_view* out_base, uint32_t* out_index,
        std::string_view* out_child, std::string_view* out_lang) noexcept
    {
        if (!out_base || !out_index || !out_child || !out_lang) {
            return false;
        }
        *out_base  = {};
        *out_index = 0U;
        *out_child = {};
        *out_lang  = {};

        const size_t slash = path.find('/');
        if (slash == std::string_view::npos || slash == 0U
            || slash + 1U >= path.size()) {
            return false;
        }
        if (path.find('/', slash + 1U) != std::string_view::npos) {
            return false;
        }

        const std::string_view left = path.substr(0, slash);
        std::string_view base;
        uint32_t index = 0U;
        std::string_view child;
        std::string_view child_prefix;
        std::string_view child_name;
        std::string_view lang;
        if (!parse_indexed_xmp_property_name(left, &base, &index)
            || !parse_lang_alt_xmp_property_name(path.substr(slash + 1U),
                                                 &child, &lang)) {
            return false;
        }
        if (!split_qualified_xmp_property_name(child, &child_prefix,
                                               &child_name)) {
            return false;
        }

        *out_base  = base;
        *out_index = index;
        *out_child = child;
        *out_lang  = lang;
        return true;
    }

    static bool parse_structured_indexed_xmp_property_name(
        std::string_view path, std::string_view* out_base,
        std::string_view* out_child, uint32_t* out_index) noexcept
    {
        if (!out_base || !out_child || !out_index) {
            return false;
        }
        *out_base  = {};
        *out_child = {};
        *out_index = 0U;

        const size_t slash = path.find('/');
        if (slash == std::string_view::npos || slash == 0U
            || slash + 1U >= path.size()) {
            return false;
        }
        if (path.find('/', slash + 1U) != std::string_view::npos) {
            return false;
        }

        const std::string_view base = path.substr(0, slash);
        std::string_view child;
        std::string_view child_prefix;
        std::string_view child_name;
        uint32_t index = 0U;
        if (!is_simple_xmp_property_name(base)
            || !parse_indexed_xmp_property_name(path.substr(slash + 1U), &child,
                                                &index)) {
            return false;
        }
        if (!split_qualified_xmp_property_name(child, &child_prefix,
                                               &child_name)) {
            return false;
        }

        *out_base  = base;
        *out_child = child;
        *out_index = index;
        return true;
    }

    static bool parse_indexed_structured_indexed_xmp_property_name(
        std::string_view path, std::string_view* out_base,
        uint32_t* out_item_index, std::string_view* out_child,
        uint32_t* out_child_index) noexcept
    {
        if (!out_base || !out_item_index || !out_child || !out_child_index) {
            return false;
        }
        *out_base        = {};
        *out_item_index  = 0U;
        *out_child       = {};
        *out_child_index = 0U;

        const size_t slash = path.find('/');
        if (slash == std::string_view::npos || slash == 0U
            || slash + 1U >= path.size()) {
            return false;
        }
        if (path.find('/', slash + 1U) != std::string_view::npos) {
            return false;
        }

        const std::string_view left = path.substr(0, slash);
        std::string_view base;
        uint32_t item_index = 0U;
        std::string_view child;
        std::string_view child_prefix;
        std::string_view child_name;
        uint32_t child_index = 0U;
        if (!parse_indexed_xmp_property_name(left, &base, &item_index)
            || !parse_indexed_xmp_property_name(path.substr(slash + 1U), &child,
                                                &child_index)) {
            return false;
        }
        if (!split_qualified_xmp_property_name(child, &child_prefix,
                                               &child_name)) {
            return false;
        }

        *out_base        = base;
        *out_item_index  = item_index;
        *out_child       = child;
        *out_child_index = child_index;
        return true;
    }

    static bool parse_nested_structured_xmp_property_name(
        std::string_view path, std::string_view* out_base,
        std::string_view* out_child, std::string_view* out_grandchild) noexcept
    {
        if (!out_base || !out_child || !out_grandchild) {
            return false;
        }
        *out_base       = {};
        *out_child      = {};
        *out_grandchild = {};

        const size_t slash1 = path.find('/');
        if (slash1 == std::string_view::npos || slash1 == 0U
            || slash1 + 1U >= path.size()) {
            return false;
        }
        const size_t slash2 = path.find('/', slash1 + 1U);
        if (slash2 == std::string_view::npos || slash2 == slash1 + 1U
            || slash2 + 1U >= path.size()) {
            return false;
        }
        if (path.find('/', slash2 + 1U) != std::string_view::npos) {
            return false;
        }

        const std::string_view base       = path.substr(0, slash1);
        const std::string_view child      = path.substr(slash1 + 1U,
                                                        slash2 - slash1 - 1U);
        const std::string_view grandchild = path.substr(slash2 + 1U);
        std::string_view child_prefix;
        std::string_view child_name;
        std::string_view grandchild_prefix;
        std::string_view grandchild_name;
        if (!is_simple_xmp_property_name(base)
            || !split_qualified_xmp_property_name(child, &child_prefix,
                                                  &child_name)
            || !split_qualified_xmp_property_name(grandchild,
                                                  &grandchild_prefix,
                                                  &grandchild_name)) {
            return false;
        }

        *out_base       = base;
        *out_child      = child;
        *out_grandchild = grandchild;
        return true;
    }

    static bool parse_nested_structured_lang_alt_xmp_property_name(
        std::string_view path, std::string_view* out_base,
        std::string_view* out_child, std::string_view* out_grandchild,
        std::string_view* out_lang) noexcept
    {
        if (!out_base || !out_child || !out_grandchild || !out_lang) {
            return false;
        }
        *out_base       = {};
        *out_child      = {};
        *out_grandchild = {};
        *out_lang       = {};

        const size_t slash1 = path.find('/');
        if (slash1 == std::string_view::npos || slash1 == 0U
            || slash1 + 1U >= path.size()) {
            return false;
        }
        const size_t slash2 = path.find('/', slash1 + 1U);
        if (slash2 == std::string_view::npos || slash2 == slash1 + 1U
            || slash2 + 1U >= path.size()) {
            return false;
        }
        if (path.find('/', slash2 + 1U) != std::string_view::npos) {
            return false;
        }

        const std::string_view base  = path.substr(0, slash1);
        const std::string_view child = path.substr(slash1 + 1U,
                                                   slash2 - slash1 - 1U);
        std::string_view child_prefix;
        std::string_view child_name;
        std::string_view grandchild;
        std::string_view lang;
        if (!is_simple_xmp_property_name(base)
            || !split_qualified_xmp_property_name(child, &child_prefix,
                                                  &child_name)
            || !parse_lang_alt_xmp_property_name(path.substr(slash2 + 1U),
                                                 &grandchild, &lang)) {
            return false;
        }

        *out_base       = base;
        *out_child      = child;
        *out_grandchild = grandchild;
        *out_lang       = lang;
        return true;
    }

    static bool parse_nested_structured_indexed_xmp_property_name(
        std::string_view path, std::string_view* out_base,
        std::string_view* out_child, std::string_view* out_grandchild,
        uint32_t* out_grandchild_index) noexcept
    {
        if (!out_base || !out_child || !out_grandchild
            || !out_grandchild_index) {
            return false;
        }
        *out_base             = {};
        *out_child            = {};
        *out_grandchild       = {};
        *out_grandchild_index = 0U;

        const size_t slash1 = path.find('/');
        if (slash1 == std::string_view::npos || slash1 == 0U
            || slash1 + 1U >= path.size()) {
            return false;
        }
        const size_t slash2 = path.find('/', slash1 + 1U);
        if (slash2 == std::string_view::npos || slash2 == slash1 + 1U
            || slash2 + 1U >= path.size()) {
            return false;
        }
        if (path.find('/', slash2 + 1U) != std::string_view::npos) {
            return false;
        }

        const std::string_view base  = path.substr(0, slash1);
        const std::string_view child = path.substr(slash1 + 1U,
                                                   slash2 - slash1 - 1U);
        std::string_view child_prefix;
        std::string_view child_name;
        std::string_view grandchild;
        uint32_t grandchild_index = 0U;
        if (!is_simple_xmp_property_name(base)
            || !split_qualified_xmp_property_name(child, &child_prefix,
                                                  &child_name)
            || !parse_indexed_xmp_property_name(path.substr(slash2 + 1U),
                                                &grandchild,
                                                &grandchild_index)) {
            return false;
        }

        *out_base             = base;
        *out_child            = child;
        *out_grandchild       = grandchild;
        *out_grandchild_index = grandchild_index;
        return true;
    }

    static bool parse_indexed_nested_structured_xmp_property_name(
        std::string_view path, std::string_view* out_base,
        uint32_t* out_item_index, std::string_view* out_child,
        std::string_view* out_grandchild) noexcept
    {
        if (!out_base || !out_item_index || !out_child || !out_grandchild) {
            return false;
        }
        *out_base       = {};
        *out_item_index = 0U;
        *out_child      = {};
        *out_grandchild = {};

        const size_t slash1 = path.find('/');
        if (slash1 == std::string_view::npos || slash1 == 0U
            || slash1 + 1U >= path.size()) {
            return false;
        }
        const size_t slash2 = path.find('/', slash1 + 1U);
        if (slash2 == std::string_view::npos || slash2 == slash1 + 1U
            || slash2 + 1U >= path.size()) {
            return false;
        }
        if (path.find('/', slash2 + 1U) != std::string_view::npos) {
            return false;
        }

        const std::string_view left = path.substr(0, slash1);
        std::string_view base;
        uint32_t item_index = 0U;
        if (!parse_indexed_xmp_property_name(left, &base, &item_index)) {
            return false;
        }

        const std::string_view child      = path.substr(slash1 + 1U,
                                                        slash2 - slash1 - 1U);
        const std::string_view grandchild = path.substr(slash2 + 1U);
        std::string_view child_prefix;
        std::string_view child_name;
        std::string_view grandchild_prefix;
        std::string_view grandchild_name;
        if (!split_qualified_xmp_property_name(child, &child_prefix, &child_name)
            || !split_qualified_xmp_property_name(grandchild,
                                                  &grandchild_prefix,
                                                  &grandchild_name)) {
            return false;
        }

        *out_base       = base;
        *out_item_index = item_index;
        *out_child      = child;
        *out_grandchild = grandchild;
        return true;
    }

    static bool parse_indexed_nested_structured_lang_alt_xmp_property_name(
        std::string_view path, std::string_view* out_base,
        uint32_t* out_item_index, std::string_view* out_child,
        std::string_view* out_grandchild, std::string_view* out_lang) noexcept
    {
        if (!out_base || !out_item_index || !out_child || !out_grandchild
            || !out_lang) {
            return false;
        }
        *out_base       = {};
        *out_item_index = 0U;
        *out_child      = {};
        *out_grandchild = {};
        *out_lang       = {};

        const size_t slash1 = path.find('/');
        if (slash1 == std::string_view::npos || slash1 == 0U
            || slash1 + 1U >= path.size()) {
            return false;
        }
        const size_t slash2 = path.find('/', slash1 + 1U);
        if (slash2 == std::string_view::npos || slash2 == slash1 + 1U
            || slash2 + 1U >= path.size()) {
            return false;
        }
        if (path.find('/', slash2 + 1U) != std::string_view::npos) {
            return false;
        }

        const std::string_view left = path.substr(0, slash1);
        std::string_view base;
        uint32_t item_index          = 0U;
        const std::string_view child = path.substr(slash1 + 1U,
                                                   slash2 - slash1 - 1U);
        std::string_view child_prefix;
        std::string_view child_name;
        std::string_view grandchild;
        std::string_view lang;
        if (!parse_indexed_xmp_property_name(left, &base, &item_index)
            || !split_qualified_xmp_property_name(child, &child_prefix,
                                                  &child_name)
            || !parse_lang_alt_xmp_property_name(path.substr(slash2 + 1U),
                                                 &grandchild, &lang)) {
            return false;
        }

        *out_base       = base;
        *out_item_index = item_index;
        *out_child      = child;
        *out_grandchild = grandchild;
        *out_lang       = lang;
        return true;
    }

    static bool parse_indexed_nested_structured_indexed_xmp_property_name(
        std::string_view path, std::string_view* out_base,
        uint32_t* out_item_index, std::string_view* out_child,
        std::string_view* out_grandchild,
        uint32_t* out_grandchild_index) noexcept
    {
        if (!out_base || !out_item_index || !out_child || !out_grandchild
            || !out_grandchild_index) {
            return false;
        }
        *out_base             = {};
        *out_item_index       = 0U;
        *out_child            = {};
        *out_grandchild       = {};
        *out_grandchild_index = 0U;

        const size_t slash1 = path.find('/');
        if (slash1 == std::string_view::npos || slash1 == 0U
            || slash1 + 1U >= path.size()) {
            return false;
        }
        const size_t slash2 = path.find('/', slash1 + 1U);
        if (slash2 == std::string_view::npos || slash2 == slash1 + 1U
            || slash2 + 1U >= path.size()) {
            return false;
        }
        if (path.find('/', slash2 + 1U) != std::string_view::npos) {
            return false;
        }

        const std::string_view left = path.substr(0, slash1);
        std::string_view base;
        uint32_t item_index          = 0U;
        const std::string_view child = path.substr(slash1 + 1U,
                                                   slash2 - slash1 - 1U);
        std::string_view child_prefix;
        std::string_view child_name;
        std::string_view grandchild;
        uint32_t grandchild_index = 0U;
        if (!parse_indexed_xmp_property_name(left, &base, &item_index)
            || !split_qualified_xmp_property_name(child, &child_prefix,
                                                  &child_name)
            || !parse_indexed_xmp_property_name(path.substr(slash2 + 1U),
                                                &grandchild,
                                                &grandchild_index)) {
            return false;
        }

        *out_base             = base;
        *out_item_index       = item_index;
        *out_child            = child;
        *out_grandchild       = grandchild;
        *out_grandchild_index = grandchild_index;
        return true;
    }

    static bool parse_indexed_nested_structured_deep_xmp_property_name(
        std::string_view path, std::string_view* out_base,
        uint32_t* out_item_index, std::string_view* out_child,
        std::string_view* out_grandchild, std::string_view* out_leaf) noexcept
    {
        if (!out_base || !out_item_index || !out_child || !out_grandchild
            || !out_leaf) {
            return false;
        }
        *out_base       = {};
        *out_item_index = 0U;
        *out_child      = {};
        *out_grandchild = {};
        *out_leaf       = {};

        const size_t slash1 = path.find('/');
        if (slash1 == std::string_view::npos || slash1 == 0U
            || slash1 + 1U >= path.size()) {
            return false;
        }
        const size_t slash2 = path.find('/', slash1 + 1U);
        if (slash2 == std::string_view::npos || slash2 == slash1 + 1U
            || slash2 + 1U >= path.size()) {
            return false;
        }
        const size_t slash3 = path.find('/', slash2 + 1U);
        if (slash3 == std::string_view::npos || slash3 == slash2 + 1U
            || slash3 + 1U >= path.size()) {
            return false;
        }
        if (path.find('/', slash3 + 1U) != std::string_view::npos) {
            return false;
        }

        const std::string_view left = path.substr(0, slash1);
        std::string_view base;
        uint32_t item_index = 0U;
        if (!parse_indexed_xmp_property_name(left, &base, &item_index)) {
            return false;
        }

        const std::string_view child      = path.substr(slash1 + 1U,
                                                        slash2 - slash1 - 1U);
        const std::string_view grandchild = path.substr(slash2 + 1U,
                                                        slash3 - slash2 - 1U);
        const std::string_view leaf       = path.substr(slash3 + 1U);
        std::string_view child_prefix;
        std::string_view child_name;
        std::string_view grandchild_prefix;
        std::string_view grandchild_name;
        std::string_view leaf_prefix;
        std::string_view leaf_name;
        if (!split_qualified_xmp_property_name(child, &child_prefix, &child_name)
            || !split_qualified_xmp_property_name(grandchild,
                                                  &grandchild_prefix,
                                                  &grandchild_name)
            || !split_qualified_xmp_property_name(leaf, &leaf_prefix,
                                                  &leaf_name)) {
            return false;
        }

        *out_base       = base;
        *out_item_index = item_index;
        *out_child      = child;
        *out_grandchild = grandchild;
        *out_leaf       = leaf;
        return true;
    }

    static bool parse_indexed_structured_indexed_nested_xmp_property_name(
        std::string_view path, std::string_view* out_base,
        uint32_t* out_item_index, std::string_view* out_child,
        uint32_t* out_child_index, std::string_view* out_grandchild) noexcept
    {
        if (!out_base || !out_item_index || !out_child || !out_child_index
            || !out_grandchild) {
            return false;
        }
        *out_base        = {};
        *out_item_index  = 0U;
        *out_child       = {};
        *out_child_index = 0U;
        *out_grandchild  = {};

        const size_t slash1 = path.find('/');
        if (slash1 == std::string_view::npos || slash1 == 0U
            || slash1 + 1U >= path.size()) {
            return false;
        }
        const size_t slash2 = path.find('/', slash1 + 1U);
        if (slash2 == std::string_view::npos || slash2 == slash1 + 1U
            || slash2 + 1U >= path.size()) {
            return false;
        }
        if (path.find('/', slash2 + 1U) != std::string_view::npos) {
            return false;
        }

        const std::string_view left = path.substr(0, slash1);
        std::string_view base;
        uint32_t item_index = 0U;
        if (!parse_indexed_xmp_property_name(left, &base, &item_index)) {
            return false;
        }

        std::string_view child;
        uint32_t child_index              = 0U;
        const std::string_view grandchild = path.substr(slash2 + 1U);
        std::string_view grandchild_prefix;
        std::string_view grandchild_name;
        if (!parse_indexed_xmp_property_name(path.substr(slash1 + 1U,
                                                         slash2 - slash1 - 1U),
                                             &child, &child_index)
            || !split_qualified_xmp_property_name(grandchild,
                                                  &grandchild_prefix,
                                                  &grandchild_name)) {
            return false;
        }

        *out_base        = base;
        *out_item_index  = item_index;
        *out_child       = child;
        *out_child_index = child_index;
        *out_grandchild  = grandchild;
        return true;
    }

    static void append_resolved_portable_explicit_structured_lookup(
        std::vector<PortableExplicitStructuredLookup>* lookup,
        PortableExplicitStructuredKind kind, std::string_view prefix,
        std::string_view raw_base, uint32_t item_index,
        std::string_view raw_child, uint32_t child_index,
        std::string_view raw_grandchild, EntryId source_entry)
    {
        const std::string_view base
            = portable_property_name_for_existing_xmp(prefix, raw_base);
        std::string_view child_prefix;
        std::string_view child;
        if (!resolve_existing_xmp_structured_child_to_portable(
                prefix, base, raw_child, &child_prefix, &child, nullptr)) {
            return;
        }

        std::string_view grandchild_prefix;
        std::string_view grandchild;
        if (!raw_grandchild.empty()) {
            if (!resolve_existing_xmp_nested_grandchild_to_portable(
                    prefix, base, child_prefix, child, raw_grandchild,
                    &grandchild_prefix, &grandchild, nullptr)) {
                return;
            }
        }
        lookup->push_back(portable_explicit_key(kind, prefix, base, item_index,
                                                child_prefix, child,
                                                child_index, grandchild_prefix,
                                                grandchild, source_entry));
    }

    static bool build_portable_explicit_structured_lookup(
        const ByteArena& arena, std::span<const PortableCustomNsDecl> decls,
        std::span<const Entry> entries,
        std::span<const PortablePathOverride> path_overrides,
        std::vector<PortableExplicitStructuredLookup>* lookup) noexcept
    {
        if (!lookup)
            return false;
        lookup->clear();
        // At most three records are made for one relevant structured entry.
        // The views reference the store arena, custom declarations, and path
        // overrides, which remain stable until portable emission finishes.
        size_t path_override_index = 0U;
        for (size_t i = 0U; i < entries.size(); ++i) {
            while (path_override_index < path_overrides.size()
                   && path_overrides[path_override_index].entry < i) {
                path_override_index += 1U;
            }
            const PortablePathOverride* path_override
                = path_override_index < path_overrides.size()
                          && path_overrides[path_override_index].entry == i
                      ? &path_overrides[path_override_index]
                      : nullptr;
            const Entry& entry = entries[i];
            if (any(entry.flags, EntryFlags::Deleted)
                || entry.key.kind != MetaKeyKind::XmpProperty) {
                continue;
            }
            const std::string_view path
                = path_override
                      ? std::string_view(path_override->path)
                      : arena_string(arena,
                                     entry.key.data.xmp_property.property_path);
            if (path.find('/') == std::string_view::npos)
                continue;
            const std::string_view ns
                = arena_string(arena, entry.key.data.xmp_property.schema_ns);
            std::string_view prefix;
            if (!portable_ns_to_prefix(ns, decls, &prefix))
                continue;

            std::string_view raw_base;
            std::string_view raw_child;
            std::string_view raw_grandchild;
            std::string_view ignored_lang;
            uint32_t item_index    = 0U;
            uint32_t child_index   = 0U;
            uint32_t ignored_index = 0U;
            PortableExplicitStructuredKind kind
                = PortableExplicitStructuredKind::Scalar;
            bool parsed = false;

            if (parse_indexed_structured_indexed_nested_xmp_property_name(
                    path, &raw_base, &item_index, &raw_child, &child_index,
                    &raw_grandchild)) {
                const std::string_view base
                    = portable_property_name_for_existing_xmp(prefix, raw_base);
                append_resolved_portable_explicit_structured_lookup(
                    lookup, PortableExplicitStructuredKind::IndexedParent,
                    prefix, raw_base, item_index, raw_child, child_index, {},
                    static_cast<EntryId>(i));
                std::string_view raw_child_prefix;
                std::string_view raw_child_name;
                if (split_qualified_xmp_property_name(raw_child,
                                                      &raw_child_prefix,
                                                      &raw_child_name)) {
                    const std::string_view portable_child_prefix
                        = raw_child_prefix.empty() ? prefix : raw_child_prefix;
                    const std::string_view portable_child
                        = portable_property_name_for_existing_xmp(
                            portable_child_prefix, raw_child_name);
                    lookup->push_back(portable_explicit_key(
                        PortableExplicitStructuredKind::IndexedNestedParent,
                        prefix, base, item_index, portable_child_prefix,
                        portable_child, child_index, {}, {},
                        static_cast<EntryId>(i)));
                }
                append_resolved_portable_explicit_structured_lookup(
                    lookup, PortableExplicitStructuredKind::IndexedNestedScalar,
                    prefix, raw_base, item_index, raw_child, child_index,
                    raw_grandchild, static_cast<EntryId>(i));
                continue;
            }

            if (parse_nested_structured_lang_alt_xmp_property_name(
                    path, &raw_base, &raw_child, &raw_grandchild,
                    &ignored_lang)) {
                kind   = PortableExplicitStructuredKind::NestedLangAlt;
                parsed = true;
            } else if (parse_indexed_nested_structured_lang_alt_xmp_property_name(
                           path, &raw_base, &item_index, &raw_child,
                           &raw_grandchild, &ignored_lang)) {
                kind   = PortableExplicitStructuredKind::NestedLangAlt;
                parsed = true;
            } else if (parse_nested_structured_indexed_xmp_property_name(
                           path, &raw_base, &raw_child, &raw_grandchild,
                           &ignored_index)) {
                kind   = PortableExplicitStructuredKind::NestedIndexed;
                parsed = true;
            } else if (parse_indexed_nested_structured_indexed_xmp_property_name(
                           path, &raw_base, &item_index, &raw_child,
                           &raw_grandchild, &ignored_index)) {
                kind   = PortableExplicitStructuredKind::NestedIndexed;
                parsed = true;
            } else if (parse_nested_structured_xmp_property_name(
                           path, &raw_base, &raw_child, &raw_grandchild)) {
                kind   = PortableExplicitStructuredKind::NestedScalar;
                parsed = true;
            } else if (parse_indexed_nested_structured_xmp_property_name(
                           path, &raw_base, &item_index, &raw_child,
                           &raw_grandchild)) {
                kind   = PortableExplicitStructuredKind::NestedScalar;
                parsed = true;
            } else if (parse_structured_lang_alt_xmp_property_name(
                           path, &raw_base, &raw_child, &ignored_lang)) {
                kind   = PortableExplicitStructuredKind::LangAlt;
                parsed = true;
            } else if (parse_indexed_structured_lang_alt_xmp_property_name(
                           path, &raw_base, &item_index, &raw_child,
                           &ignored_lang)) {
                kind   = PortableExplicitStructuredKind::LangAlt;
                parsed = true;
            } else if (parse_structured_indexed_xmp_property_name(
                           path, &raw_base, &raw_child, &child_index)) {
                kind   = PortableExplicitStructuredKind::IndexedParent;
                parsed = true;
            } else if (parse_indexed_structured_indexed_xmp_property_name(
                           path, &raw_base, &item_index, &raw_child,
                           &child_index)) {
                kind   = PortableExplicitStructuredKind::IndexedParent;
                parsed = true;
            } else if (parse_structured_xmp_property_name(path, &raw_base,
                                                          &raw_child)) {
                kind   = PortableExplicitStructuredKind::Scalar;
                parsed = true;
            } else if (parse_indexed_structured_xmp_property_name(
                           path, &raw_base, &item_index, &raw_child)) {
                kind   = PortableExplicitStructuredKind::Scalar;
                parsed = true;
            }
            if (!parsed)
                continue;
            if (kind == PortableExplicitStructuredKind::IndexedParent) {
                append_resolved_portable_explicit_structured_lookup(
                    lookup, PortableExplicitStructuredKind::IndexedParent,
                    prefix, raw_base, item_index, raw_child, 0U, {},
                    static_cast<EntryId>(i));
                append_resolved_portable_explicit_structured_lookup(
                    lookup, PortableExplicitStructuredKind::IndexedItem, prefix,
                    raw_base, item_index, raw_child, child_index, {},
                    static_cast<EntryId>(i));
                continue;
            }
            append_resolved_portable_explicit_structured_lookup(
                lookup, kind, prefix, raw_base, item_index, raw_child,
                child_index, raw_grandchild, static_cast<EntryId>(i));
        }
        std::sort(lookup->begin(), lookup->end());
        return true;
    }

    static bool bytes_are_ascii_text(std::span<const std::byte> raw) noexcept;

    // Standard IPTC fields have no declaration entries. Build implicit
    // containers for regions and nested person records. Their path views
    // borrow from the source arena for this dump, just like custom nodes.
    constexpr XmpStructureLimits kIptcRecordLimits {};

    struct PortableIptcRecordDuplicate final {
        EntryId entry                = kInvalidEntryId;
        EntryId representative_entry = kInvalidEntryId;
    };

    struct PortableIptcRecordTree final {
        detail::XmpStructureTree tree;
        std::vector<EntryId> source_entries;
        std::vector<PortableIptcRecordDuplicate> duplicates;
        std::vector<EntryId> filtered;
        std::map<std::string_view, uint32_t> node_indices;
    };

    static bool add_portable_iptc_record_node(
        PortableIptcRecordTree* output, std::string_view path,
        XmpContainerKind kind, EntryId entry, uint8_t depth,
        const detail::XmpStructurePathSegment& segment,
        uint32_t field_namespace_index) noexcept
    {
        if (!output || path.empty()
            || path.size() > kIptcRecordLimits.max_path_bytes
            || entry == kInvalidEntryId)
            return false;
        const auto existing_it = output->node_indices.find(path);
        if (existing_it != output->node_indices.end()) {
            detail::XmpStructureNode& existing
                = output->tree.nodes[existing_it->second];
            if (existing.container_kind != kind)
                return false;
            if (kind == XmpContainerKind::None && existing.entry != entry) {
                output->duplicates.push_back({ entry, existing.entry });
            } else if (entry < existing.entry) {
                existing.entry = entry;
            }
            return true;
        }
        if (output->tree.nodes.size() >= kIptcRecordLimits.max_nodes)
            return false;

        detail::XmpStructureNode node;
        node.entry                  = entry;
        node.schema_namespace_index = 0U;
        node.field_namespace_index  = field_namespace_index;
        node.container_kind         = kind;
        node.path                   = path;
        node.depth                  = depth;
        node.last_segment           = segment;
        const uint32_t node_index   = static_cast<uint32_t>(
            output->tree.nodes.size());
        output->tree.nodes.push_back(node);
        output->node_indices.emplace(path, node_index);
        return true;
    }

    static bool
    iptc_field_has_selector(const detail::XmpStructurePathSegment& field,
                            std::string_view name,
                            detail::XmpStructureSelectorKind kind,
                            std::string_view prefix = {}) noexcept
    {
        return field.local_name == name && field.prefix == prefix
               && field.selector_count == 1U && field.selectors[0].kind == kind;
    }

    static bool portable_image_region_leaf_path_is_supported(
        const detail::XmpStructurePath& parsed) noexcept
    {
        using Selector     = detail::XmpStructureSelectorKind;
        const auto& fields = parsed.segments;
        if (parsed.depth < 2U || parsed.depth > 4U
            || !iptc_field_has_selector(fields[0], "ImageRegion",
                                        Selector::Index))
            return false;

        const auto& child = fields[1];
        if (parsed.depth == 2U) {
            if (child.token == "rId"
                || iptc_field_has_selector(child, "Name", Selector::Language))
                return true;
            // A foreign localized field on an IPTC region is a separate
            // property even if its local name also happens to be Name.
            if (!child.name_space.uri_is_hex || child.selector_count != 1U
                || child.selectors[0].kind != Selector::Language)
                return false;
            char storage[detail::kXmpStructureMaxUriBytes + 1U];
            std::string_view uri;
            return detail::xmp_structure_namespace_uri(child.name_space,
                                                       storage, sizeof(storage),
                                                       &uri)
                   && detail::xmp_structure_namespace_reference_is_custom(uri);
        }
        const auto& field = fields[2];
        if (child.token == "RegionBoundary") {
            if (parsed.depth == 4U) {
                const auto coordinate = fields[3].token;
                return iptc_field_has_selector(field, "rbVertices",
                                               Selector::Index)
                       && (coordinate == "rbX" || coordinate == "rbY");
            }
            const auto token = field.token;
            return token == "rbShape" || token == "rbUnit" || token == "rbX"
                   || token == "rbY" || token == "rbW" || token == "rbH"
                   || token == "rbRx";
        }
        return parsed.depth == 3U
               && (iptc_field_has_selector(child, "rRole", Selector::Index)
                   || iptc_field_has_selector(child, "rCtype", Selector::Index))
               && (iptc_field_has_selector(field, "Name", Selector::Language)
                   || iptc_field_has_selector(field, "Identifier",
                                              Selector::Index, "xmp"));
    }

    static bool portable_person_leaf_path_is_supported(
        const detail::XmpStructurePath& parsed) noexcept
    {
        using Selector     = detail::XmpStructureSelectorKind;
        const auto& fields = parsed.segments;
        if (parsed.depth < 2U || parsed.depth > 3U
            || !iptc_field_has_selector(fields[0], "PersonInImageWDetails",
                                        Selector::Index))
            return false;
        const auto& child = fields[1];
        if (parsed.depth == 2U) {
            return iptc_field_has_selector(child, "PersonName",
                                           Selector::Language)
                   || iptc_field_has_selector(child, "PersonDescription",
                                              Selector::Language)
                   || iptc_field_has_selector(child, "PersonId",
                                              Selector::Index);
        }
        const auto& term = fields[2];
        return iptc_field_has_selector(child, "PersonCharacteristic",
                                       Selector::Index)
               && (iptc_field_has_selector(term, "CvTermName",
                                           Selector::Language)
                   || term.token == "CvTermId" || term.token == "CvId"
                   || term.token == "CvTermRefinedAbout");
    }

    // Keep the legacy scalar and duplicate handling of simple person records.
    // When a nested CV term is present, serialize the entire array together.
    static bool
    has_nested_person_records(const ByteArena& arena,
                              std::span<const Entry> entries) noexcept
    {
        for (const Entry& entry : entries) {
            if (any(entry.flags, EntryFlags::Deleted)
                || entry.key.kind != MetaKeyKind::XmpProperty)
                continue;
            const auto& key = entry.key.data.xmp_property;
            const auto path = arena_string(arena, key.property_path);
            if (path.starts_with("PersonInImageWDetails[")
                && path.find("]/PersonCharacteristic[") != path.npos
                && arena_string(arena, key.schema_ns) == kXmpNsIptc4xmpExt)
                return true;
        }
        return false;
    }

    static bool append_portable_iptc_record_path_nodes(
        PortableIptcRecordTree* output, std::string_view path,
        const detail::XmpStructurePath& parsed, EntryId entry,
        uint32_t custom_namespace_index) noexcept
    {
        uint8_t depth = 0U;
        for (uint8_t i = 0U; i < parsed.depth; ++i) {
            const auto& segment = parsed.segments[i];
            const uint32_t ns   = segment.prefix.empty() ? 0U
                                  : segment.prefix == "xmp"
                                      ? 1U
                                      : custom_namespace_index;
            if (segment.selector_count != 0U) {
                const auto& selector = segment.selectors[0];
                const auto container
                    = selector.kind
                              == detail::XmpStructureSelectorKind::Language
                          ? XmpContainerKind::LangAlt
                      : segment.local_name == "rbVertices"
                          ? XmpContainerKind::Seq
                          : XmpContainerKind::Bag;
                // A selector contributes both its container and one child.
                // Both views refer to the same immutable path in the store.
                auto base           = segment;
                base.selector_count = 0U;
                base.size           = selector.start - segment.start;
                base.token          = segment.token.substr(0U, base.size);
                if (!add_portable_iptc_record_node(
                        output, path.substr(0U, selector.start), container,
                        entry, ++depth, base, ns))
                    return false;
            }
            const auto kind = i + 1U == parsed.depth ? XmpContainerKind::None
                                                     : XmpContainerKind::Struct;
            if (!add_portable_iptc_record_node(
                    output, path.substr(0U, segment.start + segment.size), kind,
                    entry, ++depth, segment, ns))
                return false;
        }
        return true;
    }

    static bool portable_iptc_record_value_bytes(const ByteArena& arena,
                                                 const MetaValue& value,
                                                 uint64_t* out_bytes) noexcept
    {
        if (!out_bytes)
            return false;
        *out_bytes = 0U;
        if (value.kind == MetaValueKind::Text) {
            const std::span<const std::byte> raw = arena.span(value.data.span);
            if (value.elem_type != MetaElementType::U8
                || (value.text_encoding != TextEncoding::Ascii
                    && value.text_encoding != TextEncoding::Utf8)
                || value.count != value.data.span.size
                || value.data.span.offset > arena.bytes().size()
                || raw.size() != value.count) {
                return false;
            }
            *out_bytes = static_cast<uint64_t>(raw.size());
            return true;
        }
        if (value.kind == MetaValueKind::Bytes) {
            const std::span<const std::byte> raw = arena.span(value.data.span);
            if (value.elem_type != MetaElementType::U8
                || value.count != value.data.span.size
                || value.data.span.offset > arena.bytes().size()
                || raw.size() != value.count || !bytes_are_ascii_text(raw)) {
                return false;
            }
            *out_bytes = static_cast<uint64_t>(raw.size());
            return true;
        }
        if (value.kind != MetaValueKind::Scalar || value.count != 1U)
            return false;
        const uint32_t elem_size = meta_element_size(value.elem_type);
        if (elem_size == 0U)
            return false;
        *out_bytes = elem_size;
        return true;
    }

    static XmpDumpStatus prepare_portable_iptc_record_tree(
        const ByteArena& arena, std::span<const Entry> entries,
        std::span<const EntryId> aliases, const XmpPortableOptions& options,
        PortableIptcRecordTree* output) noexcept
    {
        if (!output || (!aliases.empty() && aliases.size() != entries.size()))
            return XmpDumpStatus::InvalidOptions;
        output->tree.clear();
        output->source_entries.clear();
        output->duplicates.clear();
        output->filtered.clear();
        output->node_indices.clear();
        if (!options.include_existing_xmp)
            return XmpDumpStatus::Ok;

        const bool nested_people = has_nested_person_records(arena, entries);
        uint64_t request_bytes = 0U;
        bool initialized       = false;
        for (size_t i = 0U; i < entries.size(); ++i) {
            const Entry& entry = entries[i];
            if (any(entry.flags, EntryFlags::Deleted)
                || entry.key.kind != MetaKeyKind::XmpProperty
                || arena_string(arena, entry.key.data.xmp_property.schema_ns)
                       != kXmpNsIptc4xmpExt) {
                continue;
            }
            const std::string_view path
                = arena_string(arena,
                               entry.key.data.xmp_property.property_path);
            const std::string_view root = path.substr(0U,
                                                      path.find_first_of("/["));
            const bool person           = nested_people
                                && root == "PersonInImageWDetails";
            if (root != "ImageRegion" && !person)
                continue;
            if (!initialized) {
                output->tree.namespaces.push_back(
                    { { kXmpNsIptc4xmpExt, false } });
                output->tree.namespaces.push_back({ { kXmpNsXmp, false } });
                output->source_entries.reserve(16U);
                output->duplicates.reserve(16U);
                output->tree.nodes.reserve(16U);
                initialized = true;
            }
            if (output->source_entries.size() >= kIptcRecordLimits.max_nodes)
                return XmpDumpStatus::LimitExceeded;
            const EntryId id = static_cast<EntryId>(i);
            output->source_entries.push_back(id);

            if (path.size() > kIptcRecordLimits.max_path_bytes)
                return XmpDumpStatus::LimitExceeded;
            detail::XmpStructurePath parsed;
            if (!detail::xmp_structure_parse_path(
                    path, detail::kXmpStructureMaxDepth,
                    kIptcRecordLimits.max_array_index, &parsed)
                || !(person ? portable_person_leaf_path_is_supported(parsed)
                            : portable_image_region_leaf_path_is_supported(
                                  parsed))) {
                return XmpDumpStatus::InvalidMetadata;
            }
            if (any(entry.flags,
                    EntryFlags::Truncated | EntryFlags::Unreadable)) {
                return XmpDumpStatus::InvalidMetadata;
            }
            uint64_t value_bytes = 0U;
            if (!portable_iptc_record_value_bytes(arena, entry.value,
                                                  &value_bytes)) {
                return XmpDumpStatus::InvalidMetadata;
            }
            const uint64_t bytes = static_cast<uint64_t>(path.size())
                                   + static_cast<uint64_t>(
                                       kXmpNsIptc4xmpExt.size())
                                   + value_bytes;
            if (bytes > kIptcRecordLimits.max_request_bytes
                || request_bytes
                       > kIptcRecordLimits.max_request_bytes - bytes) {
                return XmpDumpStatus::LimitExceeded;
            }
            request_bytes += bytes;

            if (!aliases.empty() && aliases[i] != kInvalidEntryId)
                continue;
            uint32_t custom_index = detail::kInvalidXmpStructureNode;
            const auto& ref       = parsed.segments[1].name_space;
            if (ref.uri_is_hex) {
                if (options.existing_namespace_policy
                    != XmpExistingNamespacePolicy::PreserveCustom) {
                    output->filtered.push_back(id);
                    continue;
                }
                auto& namespaces = output->tree.namespaces;
                custom_index     = 2U;
                while (custom_index < namespaces.size()
                       && !detail::xmp_structure_namespace_equal(
                           namespaces[custom_index].ref, ref))
                    ++custom_index;
                if (custom_index == namespaces.size()) {
                    if (namespaces.size() >= detail::kXmpStructureMaxNamespaces)
                        return XmpDumpStatus::LimitExceeded;
                    namespaces.push_back({ ref });
                }
            }
            if (!append_portable_iptc_record_path_nodes(output, path, parsed,
                                                        id, custom_index)) {
                return output->tree.nodes.size() >= kIptcRecordLimits.max_nodes
                           ? XmpDumpStatus::LimitExceeded
                           : XmpDumpStatus::InvalidMetadata;
            }
        }
        if (output->tree.nodes.empty())
            return XmpDumpStatus::Ok;
        const detail::XmpStructureBuildResult finalized
            = detail::finalize_xmp_structure_tree(&output->tree);
        output->node_indices.clear();
        if (!finalized.ok())
            return finalized.status == detail::XmpStructureStatus::LimitExceeded
                       ? XmpDumpStatus::LimitExceeded
                   : finalized.status
                           == detail::XmpStructureStatus::InvalidOptions
                       ? XmpDumpStatus::InvalidOptions
                       : XmpDumpStatus::InvalidMetadata;
        return XmpDumpStatus::Ok;
    }

    static bool bytes_are_ascii_text(std::span<const std::byte> raw) noexcept
    {
        for (size_t i = 0; i < raw.size(); ++i) {
            const uint8_t c = static_cast<uint8_t>(raw[i]);
            if (c == 0U) {
                return false;
            }
            if (c < 0x20U || c > 0x7EU) {
                return false;
            }
        }
        return true;
    }


    static void append_i64_dec(int64_t v, SpanWriter* w) noexcept
    {
        if (!w) {
            return;
        }
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(v));
        w->append(buf);
    }


    static void append_f64_dec(double v, SpanWriter* w) noexcept
    {
        if (!w) {
            return;
        }
        if (!std::isfinite(v)) {
            w->append("0");
            return;
        }
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.17g", v);
        w->append(buf);
    }


    static void append_rational_text(const URational& r, SpanWriter* w) noexcept
    {
        if (!w) {
            return;
        }

        if (r.denom == 0U) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%u/%u",
                          static_cast<unsigned>(r.numer),
                          static_cast<unsigned>(r.denom));
            w->append(buf);
            return;
        }

        uint32_t n = r.numer;
        uint32_t d = r.denom;
        while (d != 0U) {
            const uint32_t t = n % d;
            n                = d;
            d                = t;
        }
        const uint32_t gcd = (n == 0U) ? 1U : n;
        const uint32_t rn  = r.numer / gcd;
        const uint32_t rd  = r.denom / gcd;

        if (rd == 1U && w->profile != XmpPortableProfile::Standard) {
            append_u64_dec(static_cast<uint64_t>(rn), w);
            return;
        }

        char buf[64];
        std::snprintf(buf, sizeof(buf), "%u/%u", static_cast<unsigned>(rn),
                      static_cast<unsigned>(rd));
        w->append(buf);
    }


    static void append_rational_text(const SRational& r, SpanWriter* w) noexcept
    {
        if (!w) {
            return;
        }

        const int64_t n0 = static_cast<int64_t>(r.numer);
        const int64_t d0 = static_cast<int64_t>(r.denom);
        if (d0 == 0) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%lld/%lld",
                          static_cast<long long>(n0),
                          static_cast<long long>(d0));
            w->append(buf);
            return;
        }

        int64_t n = n0;
        int64_t d = d0;
        if (d < 0) {
            n = -n;
            d = -d;
        }

        uint64_t an = (n < 0) ? static_cast<uint64_t>(-n)
                              : static_cast<uint64_t>(n);
        uint64_t ad = static_cast<uint64_t>(d);
        while (ad != 0U) {
            const uint64_t t = an % ad;
            an               = ad;
            ad               = t;
        }
        const uint64_t gcd = (an == 0U) ? 1U : an;
        const int64_t rn   = n / static_cast<int64_t>(gcd);
        const int64_t rd   = d / static_cast<int64_t>(gcd);

        if (rd == 1 && w->profile != XmpPortableProfile::Standard) {
            append_i64_dec(rn, w);
            return;
        }

        char buf[64];
        std::snprintf(buf, sizeof(buf), "%lld/%lld", static_cast<long long>(rn),
                      static_cast<long long>(rd));
        w->append(buf);
    }


    static void emit_portable_scalar_text(const MetaValue& v,
                                          SpanWriter* w) noexcept
    {
        if (!w) {
            return;
        }

        switch (v.elem_type) {
        case MetaElementType::U8:
        case MetaElementType::U16:
        case MetaElementType::U32:
        case MetaElementType::U64: append_u64_dec(v.data.u64, w); return;
        case MetaElementType::I8:
        case MetaElementType::I16:
        case MetaElementType::I32:
        case MetaElementType::I64: append_i64_dec(v.data.i64, w); return;
        case MetaElementType::F32: {
            float f = 0.0f;
            std::memcpy(&f, &v.data.f32_bits, sizeof(f));
            append_f64_dec(static_cast<double>(f), w);
            return;
        }
        case MetaElementType::F64: {
            double d = 0.0;
            std::memcpy(&d, &v.data.f64_bits, sizeof(d));
            append_f64_dec(d, w);
            return;
        }
        case MetaElementType::URational:
            append_rational_text(v.data.ur, w);
            return;
        case MetaElementType::SRational:
            append_rational_text(v.data.sr, w);
            return;
        }
    }


    static bool emit_portable_value_inline(const ByteArena& arena,
                                           const MetaValue& v,
                                           SpanWriter* w) noexcept
    {
        if (!w) {
            return false;
        }

        switch (v.kind) {
        case MetaValueKind::Empty: return false;
        case MetaValueKind::Text: {
            const std::string_view s = arena_string(arena, v.data.span);
            if (v.text_encoding == TextEncoding::Utf8) {
                append_xml_safe_utf8(s, w);
            } else {
                append_xml_safe_ascii(s, w);
            }
            return true;
        }
        case MetaValueKind::Bytes: {
            const std::span<const std::byte> raw = arena.span(v.data.span);
            if (!bytes_are_ascii_text(raw)) {
                return false;
            }
            const std::string_view s(reinterpret_cast<const char*>(raw.data()),
                                     raw.size());
            append_xml_safe_ascii(s, w);
            return true;
        }
        case MetaValueKind::Scalar:
            emit_portable_scalar_text(v, w);
            return true;
        case MetaValueKind::Array: return false;
        }
        return false;
    }


    static bool portable_scalar_like_value_supported(const ByteArena& arena,
                                                     const MetaValue& v) noexcept
    {
        if (v.kind == MetaValueKind::Text || v.kind == MetaValueKind::Scalar) {
            return true;
        }
        if (v.kind == MetaValueKind::Bytes) {
            return bytes_are_ascii_text(arena.span(v.data.span));
        }
        return false;
    }


    static void emit_portable_array_as_seq(const ByteArena& arena,
                                           const MetaValue& v,
                                           SpanWriter* w) noexcept
    {
        if (!w) {
            return;
        }

        const std::span<const std::byte> raw = arena.span(v.data.span);
        const uint32_t elem_size             = meta_element_size(v.elem_type);
        if (elem_size == 0U) {
            return;
        }
        const uint32_t count = safe_array_count(arena, v);
        if (count == 0U) {
            return;
        }

        w->append(kIndent4);
        w->append("<rdf:Seq>\n");
        for (uint32_t i = 0; i < count; ++i) {
            const size_t off = static_cast<size_t>(i) * elem_size;
            if (off + elem_size > raw.size()) {
                break;
            }
            w->append(kIndent4);
            w->append(kIndent1);
            w->append("<rdf:li>");

            switch (v.elem_type) {
            case MetaElementType::U8: {
                const uint8_t x = static_cast<uint8_t>(raw[off]);
                append_u64_dec(x, w);
                break;
            }
            case MetaElementType::I8: {
                const int8_t x = static_cast<int8_t>(
                    static_cast<uint8_t>(raw[off]));
                append_i64_dec(x, w);
                break;
            }
            case MetaElementType::U16: {
                uint16_t x = 0;
                std::memcpy(&x, raw.data() + off, sizeof(x));
                append_u64_dec(x, w);
                break;
            }
            case MetaElementType::I16: {
                int16_t x = 0;
                std::memcpy(&x, raw.data() + off, sizeof(x));
                append_i64_dec(x, w);
                break;
            }
            case MetaElementType::U32: {
                uint32_t x = 0;
                std::memcpy(&x, raw.data() + off, sizeof(x));
                append_u64_dec(x, w);
                break;
            }
            case MetaElementType::I32: {
                int32_t x = 0;
                std::memcpy(&x, raw.data() + off, sizeof(x));
                append_i64_dec(x, w);
                break;
            }
            case MetaElementType::U64: {
                uint64_t x = 0;
                std::memcpy(&x, raw.data() + off, sizeof(x));
                append_u64_dec(x, w);
                break;
            }
            case MetaElementType::I64: {
                int64_t x = 0;
                std::memcpy(&x, raw.data() + off, sizeof(x));
                append_i64_dec(x, w);
                break;
            }
            case MetaElementType::F32: {
                uint32_t bits = 0;
                std::memcpy(&bits, raw.data() + off, sizeof(bits));
                float f = 0.0f;
                std::memcpy(&f, &bits, sizeof(f));
                append_f64_dec(static_cast<double>(f), w);
                break;
            }
            case MetaElementType::F64: {
                uint64_t bits = 0;
                std::memcpy(&bits, raw.data() + off, sizeof(bits));
                double d = 0.0;
                std::memcpy(&d, &bits, sizeof(d));
                append_f64_dec(d, w);
                break;
            }
            case MetaElementType::URational: {
                URational r;
                std::memcpy(&r, raw.data() + off, sizeof(r));
                append_rational_text(r, w);
                break;
            }
            case MetaElementType::SRational: {
                SRational r;
                std::memcpy(&r, raw.data() + off, sizeof(r));
                append_rational_text(r, w);
                break;
            }
            }

            w->append("</rdf:li>\n");
        }
        w->append(kIndent4);
        w->append("</rdf:Seq>\n");
    }


    static bool emit_portable_property(SpanWriter* w, std::string_view prefix,
                                       std::string_view name,
                                       const ByteArena& arena,
                                       const MetaValue& v) noexcept
    {
        if (!w) {
            return false;
        }
        if (prefix.empty() || name.empty()) {
            return false;
        }
        if (!is_simple_xmp_property_name(name)) {
            return false;
        }

        if (v.kind == MetaValueKind::Array) {
            w->append(kIndent3);
            w->append("<");
            w->append(prefix);
            w->append(":");
            w->append(name);
            w->append(">\n");

            emit_portable_array_as_seq(arena, v, w);

            w->append(kIndent3);
            w->append("</");
            w->append(prefix);
            w->append(":");
            w->append(name);
            w->append(">\n");
            return true;
        }

        // Skip bytes that can't be represented safely as portable XMP text.
        if (v.kind == MetaValueKind::Bytes) {
            const std::span<const std::byte> raw = arena.span(v.data.span);
            if (!bytes_are_ascii_text(raw)) {
                return false;
            }
        }
        if (v.kind != MetaValueKind::Text && v.kind != MetaValueKind::Bytes
            && v.kind != MetaValueKind::Scalar) {
            return false;
        }

        w->append(kIndent3);
        w->append("<");
        w->append(prefix);
        w->append(":");
        w->append(name);
        w->append(">");
        const uint64_t patch_begin = w->needed;
        w->invalid_scalar_utf8 = false;
        if ((prefix == "exif" || prefix == "exifEX")
            && (name == "Gamma" || name == "CompressedBitsPerPixel")
            && v.kind == MetaValueKind::Scalar
            && v.elem_type == MetaElementType::URational) {
            append_u64_dec(v.data.ur.numer, w);
            w->append("/");
            append_u64_dec(v.data.ur.denom, w);
        } else if ((prefix == "exif" || prefix == "exifEX")
                   && detail::environment_property(name)
                   && v.kind == MetaValueKind::Scalar && v.count == 1U
                   && v.elem_type == MetaElementType::SRational) {
            append_i64_dec(v.data.sr.numer, w);
            w->append("/");
            append_i64_dec(v.data.sr.denom, w);
        } else if ((prefix == "exif" || prefix == "exifEX")
                   && detail::environment_property(name)
                   && v.kind == MetaValueKind::Scalar && v.count == 1U
                   && v.elem_type == MetaElementType::URational) {
            append_u64_dec(v.data.ur.numer, w);
            w->append("/");
            append_u64_dec(v.data.ur.denom, w);
        } else if (prefix == "exif" && v.kind == MetaValueKind::Scalar
                   && v.count == 1U && v.elem_type == MetaElementType::SRational
                   && (name == "ShutterSpeedValue" || name == "BrightnessValue"
                       || name == "ExposureBiasValue"
                       || name == "ExposureCompensation")) {
            append_i64_dec(v.data.sr.numer, w);
            w->append("/");
            append_i64_dec(v.data.sr.denom, w);
        } else if (prefix == "exif" && v.kind == MetaValueKind::Scalar
                   && v.count == 1U && v.elem_type == MetaElementType::URational
                   && (name == "ApertureValue" || name == "MaxApertureValue"
                       || name == "FocalPlaneXResolution"
                       || name == "FocalPlaneYResolution" || name == "FNumber"
                       || name == "FocalLength"
                       || name == "DigitalZoomRatio")) {
            append_u64_dec(v.data.ur.numer, w);
            w->append("/");
            append_u64_dec(v.data.ur.denom, w);
        } else {
            (void)emit_portable_value_inline(arena, v, w);
        }
        w->record_scalar(prefix, name, patch_begin);
        w->append("</");
        w->append(prefix);
        w->append(":");
        w->append(name);
        w->append(">\n");
        return true;
    }

    static bool emit_portable_property_text(SpanWriter* w,
                                            std::string_view prefix,
                                            std::string_view name,
                                            std::string_view value) noexcept
    {
        if (!w || prefix.empty() || name.empty()) {
            return false;
        }
        w->append(kIndent3);
        w->append("<");
        w->append(prefix);
        w->append(":");
        w->append(name);
        w->append(">");
        const uint64_t patch_begin = w->needed;
        w->invalid_scalar_utf8 = false;
        append_xml_safe_ascii(value, w);
        w->record_scalar(prefix, name, patch_begin);
        w->append("</");
        w->append(prefix);
        w->append(":");
        w->append(name);
        w->append(">\n");
        return true;
    }

    static bool
    emit_portable_property_text_utf8(SpanWriter* w, std::string_view prefix,
                                     std::string_view name,
                                     std::string_view value) noexcept
    {
        if (!w || prefix.empty() || name.empty()) {
            return false;
        }
        w->append(kIndent3);
        w->append("<");
        w->append(prefix);
        w->append(":");
        w->append(name);
        w->append(">");
        const uint64_t patch_begin = w->needed;
        w->invalid_scalar_utf8 = false;
        append_xml_safe_utf8(value, w);
        w->record_scalar(prefix, name, patch_begin);
        w->append("</");
        w->append(prefix);
        w->append(":");
        w->append(name);
        w->append(">\n");
        return true;
    }

    static bool exif_tag_is_portable_date_text(uint16_t tag) noexcept
    {
        switch (tag) {
        case 0x0132U:  // DateTime
        case 0x9003U:  // DateTimeOriginal
        case 0x9004U:  // DateTimeDigitized
        case 0xC71BU:  // PreviewDateTime
            return true;
        default: return false;
        }
    }

    static bool exif_tag_is_windows_xp_text(uint16_t tag) noexcept
    {
        switch (tag) {
        case 0x9C9BU:  // XPTitle
        case 0x9C9CU:  // XPComment
        case 0x9C9DU:  // XPAuthor
        case 0x9C9EU:  // XPKeywords
        case 0x9C9FU:  // XPSubject
            return true;
        default: return false;
        }
    }

    static bool portable_skip_invalid_rational_tag(uint16_t tag) noexcept
    {
        switch (tag) {
        case 0x011AU:  // XResolution
        case 0x011BU:  // YResolution
        case 0x920BU:  // FlashEnergy
        case 0xA20BU:  // FlashEnergy alias
        case 0xA20EU:  // FocalPlaneXResolution
        case 0xA20FU:  // FocalPlaneYResolution
        case 0xA500U:  // Gamma
        case 0xC620U:  // DefaultScale
        case 0xC62AU:  // BaselineExposure
        case 0xC793U:  // OriginalDefaultCropSize
            return true;
        default: return false;
        }
    }

    static bool trim_ascii_nuls_and_spaces(std::string_view input,
                                           std::string_view* out) noexcept
    {
        if (!out) {
            return false;
        }
        size_t begin = 0U;
        size_t end   = input.size();
        while (begin < end) {
            const char c = input[begin];
            if (c != '\0' && !std::isspace(static_cast<unsigned char>(c))) {
                break;
            }
            begin += 1U;
        }
        while (end > begin) {
            const char c = input[end - 1U];
            if (c != '\0' && !std::isspace(static_cast<unsigned char>(c))) {
                break;
            }
            end -= 1U;
        }
        *out = input.substr(begin, end - begin);
        return true;
    }

    struct PortableDateSuffix final {
        std::string_view fraction;
        std::string_view zone;
    };

    static void bind_portable_date_suffix(std::string_view date,
                                          size_t fraction_length,
                                          size_t zone_length,
                                          PortableDateSuffix* out) noexcept
    {
        if (!out)
            return;
        out->fraction = {};
        out->zone     = {};
        const size_t zone_start
            = 19U + (fraction_length == 0U ? 0U : 1U + fraction_length);
        if (fraction_length > 0U && date.size() >= 20U + fraction_length)
            out->fraction = date.substr(20U, fraction_length);
        if (zone_length > 0U && date.size() >= zone_start + zone_length)
            out->zone = date.substr(zone_start, zone_length);
    }

    static bool
    exif_date_text_to_xmp(std::string_view input, std::string* out,
                          PortableDateSuffix* out_suffix = nullptr) noexcept
    {
        if (!out) {
            return false;
        }
        out->clear();
        bind_portable_date_suffix({}, 0U, 0U, out_suffix);

        std::string_view s;
        if (!trim_ascii_nuls_and_spaces(input, &s)) {
            return false;
        }
        if (s.size() < 19U) {
            return false;
        }

        const char date_sep         = s[4];
        const char time_sep         = s[13];
        const char date_time_sep    = s[10];
        const bool date_sep_ok      = (date_sep == ':' || date_sep == '-');
        const bool time_sep_ok      = (time_sep == ':' || time_sep == '.');
        const bool date_time_sep_ok = (date_time_sep == ' '
                                       || date_time_sep == 'T'
                                       || date_time_sep == 't');
        if (!date_sep_ok || !time_sep_ok || !date_time_sep_ok
            || s[7] != date_sep || s[16] != time_sep) {
            return false;
        }
        for (size_t i = 0U; i < 19U; ++i) {
            if (i == 4U || i == 7U || i == 10U || i == 13U || i == 16U) {
                continue;
            }
            if (s[i] < '0' || s[i] > '9') {
                return false;
            }
        }

        out->reserve(25U);
        out->append(s.substr(0U, 4U));
        out->push_back('-');
        out->append(s.substr(5U, 2U));
        out->push_back('-');
        out->append(s.substr(8U, 2U));
        out->push_back('T');
        out->append(s.substr(11U, 2U));
        out->push_back(':');
        out->append(s.substr(14U, 2U));
        out->push_back(':');
        out->append(s.substr(17U, 2U));

        std::string_view suffix;
        (void)trim_ascii_nuls_and_spaces(s.substr(19U), &suffix);
        size_t fraction_length = 0U;
        if (suffix.empty()) {
            bind_portable_date_suffix(*out, 0U, 0U, out_suffix);
            return true;
        }

        if (suffix.front() == '.') {
            size_t digits = 1U;
            while (digits < suffix.size() && suffix[digits] >= '0'
                   && suffix[digits] <= '9') {
                digits += 1U;
            }
            if (digits == 1U)
                return false;
            out->append(suffix.substr(0U, digits));
            fraction_length = digits - 1U;
            suffix.remove_prefix(digits);
            if (suffix.empty()) {
                bind_portable_date_suffix(*out, fraction_length, 0U,
                                          out_suffix);
                return true;
            }
        }

        if (suffix == "Z" || suffix == "z" || suffix == "UTC"
            || suffix == "utc") {
            const size_t zone_start = out->size();
            out->push_back('Z');
            bind_portable_date_suffix(*out, fraction_length,
                                      out->size() - zone_start, out_suffix);
            return true;
        }

        if ((suffix[0] == '+' || suffix[0] == '-') && suffix.size() >= 3U) {
            // Older packets use both +H:MM and +HHMM. Normalize either
            // spelling before comparing offsets with EXIF companions.
            if (suffix.size() == 5U
                && std::isdigit(static_cast<unsigned char>(suffix[1]))
                && (suffix[2] == ':'
                    || std::isdigit(static_cast<unsigned char>(suffix[2])))
                && std::isdigit(static_cast<unsigned char>(suffix[3]))
                && std::isdigit(static_cast<unsigned char>(suffix[4]))) {
                const size_t zone_start = out->size();
                out->push_back(suffix[0]);
                out->push_back(suffix[2] == ':' ? '0' : suffix[1]);
                out->push_back(suffix[2] == ':' ? suffix[1] : suffix[2]);
                out->push_back(':');
                out->push_back(suffix[3]);
                out->push_back(suffix[4]);
                bind_portable_date_suffix(*out, fraction_length,
                                          out->size() - zone_start, out_suffix);
                return true;
            }
            if (suffix.size() == 6U
                && std::isdigit(static_cast<unsigned char>(suffix[1]))
                && std::isdigit(static_cast<unsigned char>(suffix[2]))
                && suffix[3] == ':'
                && std::isdigit(static_cast<unsigned char>(suffix[4]))
                && std::isdigit(static_cast<unsigned char>(suffix[5]))) {
                const size_t zone_start = out->size();
                out->append(suffix);
                bind_portable_date_suffix(*out, fraction_length,
                                          out->size() - zone_start, out_suffix);
                return true;
            }
        }

        return false;
    }

    static bool portable_companion_text(const ByteArena& arena,
                                        const Entry& entry,
                                        std::string_view* out) noexcept
    {
        if (!out
            || (entry.value.kind != MetaValueKind::Text
                && entry.value.kind != MetaValueKind::Bytes))
            return false;
        if (entry.value.kind == MetaValueKind::Text
            && (entry.value.text_encoding == TextEncoding::Utf16LE
                || entry.value.text_encoding == TextEncoding::Utf16BE))
            return false;
        const std::span<const std::byte> raw = arena.span(
            entry.value.data.span);
        if (raw.size() != entry.value.count)
            return false;
        std::string_view text(reinterpret_cast<const char*>(raw.data()),
                              raw.size());
        (void)trim_ascii_nuls_and_spaces(text, &text);
        if (text.empty())
            return false;
        for (const char raw_character : text) {
            const unsigned char c = static_cast<unsigned char>(raw_character);
            if (c < 0x20U || c > 0x7eU)
                return false;
        }
        *out = text;
        return true;
    }

    static bool portable_offset_text_valid(std::string_view value) noexcept
    {
        if (value.size() != 6U || (value[0] != '+' && value[0] != '-')
            || value[3] != ':')
            return false;
        for (size_t index : { 1U, 2U, 4U, 5U })
            if (value[index] < '0' || value[index] > '9')
                return false;
        const uint32_t hours = static_cast<uint32_t>(value[1] - '0') * 10U
                               + static_cast<uint32_t>(value[2] - '0');
        const uint32_t minutes = static_cast<uint32_t>(value[4] - '0') * 10U
                                 + static_cast<uint32_t>(value[5] - '0');
        return hours <= 23U && minutes <= 59U;
    }

    static bool portable_exif_date_fields_valid(std::string_view value) noexcept
    {
        if (value.size() < 19U)
            return false;
        const auto parse_two = [value](size_t at) noexcept {
            return static_cast<uint32_t>(value[at] - '0') * 10U
                   + static_cast<uint32_t>(value[at + 1U] - '0');
        };
        uint32_t year = 0U;
        for (size_t index = 0U; index < 4U; ++index) {
            const char c = value[index];
            if (c < '0' || c > '9')
                return false;
            year = year * 10U + static_cast<uint32_t>(c - '0');
        }
        const uint32_t month  = parse_two(5U);
        const uint32_t day    = parse_two(8U);
        const uint32_t hour   = parse_two(11U);
        const uint32_t minute = parse_two(14U);
        const uint32_t second = parse_two(17U);
        if (month == 0U || month > 12U || hour > 23U || minute > 59U
            || second > 60U)
            return false;
        static constexpr std::array<uint8_t, 12> kMonthDays = {
            31U, 28U, 31U, 30U, 31U, 30U, 31U, 31U, 30U, 31U, 30U, 31U,
        };
        uint32_t max_day = kMonthDays[month - 1U];
        const bool leap  = year % 4U == 0U
                          && (year % 100U != 0U || year % 400U == 0U);
        if (month == 2U && leap)
            max_day = 29U;
        return year > 0U && day > 0U && day <= max_day;
    }

    // Date strings and companions are borrowed from the same source block.
    // Only collect source ids when the caller requested omission diagnostics.
    struct PortableDateCompanion final {
        std::string_view value;
        bool ambiguous = false;
        std::vector<EntryId> valid;
        std::vector<EntryId> invalid;

        bool ready() const noexcept { return !value.empty() && !ambiguous; }

        void add(EntryId id, std::string_view text, bool tracking) noexcept
        {
            if (text.empty()) {
                if (tracking)
                    invalid.push_back(id);
                return;
            }
            if (value.empty())
                value = text;
            else if (value != text)
                ambiguous = true;
            if (tracking)
                valid.push_back(id);
        }

        void record(SpanWriter* w,
                    detail::ProjectionOutcome status) const noexcept
        {
            using Outcome = detail::ProjectionOutcome;
            for (EntryId id : invalid)
                w->record_projection(id, Outcome::Invalid);
            if (ambiguous)
                status = Outcome::Ambiguous;
            for (EntryId id : valid) {
                w->record_projection(id, status);
                if (status == Outcome::Emitted)
                    status = Outcome::Equivalent;
            }
        }
    };

    static bool normalize_portable_exif_date(
        const ByteArena& arena, const MetaValue& value, std::string* normalized,
        PortableDateSuffix* out_suffix = nullptr) noexcept
    {
        if (value.kind != MetaValueKind::Text
            && value.kind != MetaValueKind::Bytes)
            return false;
        if (value.kind == MetaValueKind::Text
            && (value.text_encoding == TextEncoding::Utf16LE
                || value.text_encoding == TextEncoding::Utf16BE))
            return false;
        const auto raw = arena.span(value.data.span);
        if (raw.empty()
            || (value.kind == MetaValueKind::Bytes
                && !bytes_are_ascii_text(raw)))
            return false;
        const std::string_view text(reinterpret_cast<const char*>(raw.data()),
                                    raw.size());
        PortableDateSuffix parsed_suffix;
        if (!exif_date_text_to_xmp(text, normalized, &parsed_suffix)
            || !portable_exif_date_fields_valid(*normalized)
            || (!parsed_suffix.zone.empty() && parsed_suffix.zone != "Z"
                && !portable_offset_text_valid(parsed_suffix.zone)))
            return false;
        if (out_suffix) {
            bind_portable_date_suffix(*normalized,
                                      parsed_suffix.fraction.size(),
                                      parsed_suffix.zone.size(), out_suffix);
        }
        return true;
    }

    struct PortableDateField final {
        uint16_t tag;
        uint16_t fraction_tag;
        uint16_t offset_tag;
        std::string_view schema;
        std::string_view property;
        std::string_view alias;
        std::string_view fraction;
        std::string_view offset;
    };
    static constexpr PortableDateField kPortableDateFields[] = {
        { 0x0132U, 0x9290U, 0x9010U, kXmpNsTiff, "DateTime", "ModifyDate",
          "SubSecTime", "OffsetTime" },
        { 0x9003U,
          0x9291U,
          0x9011U,
          kXmpNsExif,
          "DateTimeOriginal",
          {},
          "SubSecTimeOriginal",
          "OffsetTimeOriginal" },
        { 0x9004U, 0x9292U, 0x9012U, kXmpNsExif, "DateTimeDigitized",
          "CreateDate", "SubSecTimeDigitized", "OffsetTimeDigitized" },
    };

    static const PortableDateField*
    standard_camera_date_field(XmpPortableProfile profile, std::string_view ifd,
                               uint16_t tag) noexcept
    {
        if (profile != XmpPortableProfile::Standard
            || !((ifd == "ifd0" && tag == 0x0132U)
                 || (ifd == "exififd" && (tag == 0x9003U || tag == 0x9004U))))
            return nullptr;
        for (const auto& field : kPortableDateFields) {
            if (field.tag == tag)
                return &field;
        }
        return nullptr;
    }

    static bool portable_zones_equal(std::string_view left,
                                     std::string_view right) noexcept
    {
        return left == right || (left == "Z" && right == "+00:00")
               || (left == "+00:00" && right == "Z");
    }

    static bool portable_fractions_equal(std::string_view left,
                                         std::string_view right) noexcept
    {
        // An omitted fraction and a measured zero have different precision.
        while (left.size() > 1U && left.back() == '0')
            left.remove_suffix(1U);
        while (right.size() > 1U && right.back() == '0')
            right.remove_suffix(1U);
        return left == right;
    }

    static bool
    portable_date_suffixes_compatible(const PortableDateSuffix& left,
                                      const PortableDateSuffix& right) noexcept
    {
        if (!left.fraction.empty() && !right.fraction.empty()
            && !portable_fractions_equal(left.fraction, right.fraction))
            return false;
        if (!left.zone.empty() && !right.zone.empty()
            && !portable_zones_equal(left.zone, right.zone))
            return false;
        return true;
    }

    static void compose_portable_date(std::string_view wall_time,
                                      const PortableDateSuffix& suffix,
                                      std::string* out) noexcept
    {
        if (!out)
            return;
        out->clear();
        out->reserve(
            19U + (suffix.fraction.empty() ? 0U : 1U + suffix.fraction.size())
            + suffix.zone.size());
        out->append(wall_time.substr(0U, 19U));
        if (!suffix.fraction.empty()) {
            out->push_back('.');
            out->append(suffix.fraction);
        }
        out->append(suffix.zone);
    }

    static bool matching_precise_existing_xmp_date(
        const ByteArena& arena, std::span<const Entry> entries,
        const PortableDateField& field, std::string_view prefix,
        BlockId scope_block, std::string_view generated_date,
        const PortableDateSuffix& generated_suffix, std::string* out) noexcept
    {
        const bool alias    = prefix == "xmp";
        const auto schema   = alias ? kXmpNsXmp : field.schema;
        const auto property = alias ? field.alias : field.property;
        if (!out || property.empty() || generated_date.size() < 19U)
            return false;
        PortableDateSuffix companions;
        bool found = false;
        std::string merged_fraction(generated_suffix.fraction);
        std::string merged_zone(generated_suffix.zone);
        for (const Entry& entry : entries) {
            if (any(entry.flags, EntryFlags::Deleted))
                continue;
            // Compatibility emits the EXIF companions separately. A stored
            // timestamp may add precision, but cannot contradict those fields.
            if (!alias && entry.key.kind == MetaKeyKind::ExifTag
                && entry.origin.block == scope_block) {
                const auto& tag = entry.key.data.exif_tag;
                if ((tag.tag == field.offset_tag
                     || tag.tag == field.fraction_tag)
                    && arena_string(arena, tag.ifd) == "exififd") {
                    std::string_view text;
                    auto& seen = tag.tag == field.offset_tag
                                     ? companions.zone
                                     : companions.fraction;
                    if (any(entry.flags,
                            EntryFlags::Truncated | EntryFlags::Unreadable)
                        || !portable_companion_text(arena, entry, &text)
                        || (!seen.empty() && seen != text))
                        return false;
                    seen = text;
                }
            }
            if (entry.key.kind != MetaKeyKind::XmpProperty)
                continue;
            const auto& key = entry.key.data.xmp_property;
            if (arena_string(arena, key.schema_ns) != schema
                || arena_string(arena, key.property_path) != property)
                continue;
            if (any(entry.flags, EntryFlags::Truncated | EntryFlags::Unreadable))
                return false;
            std::string normalized;
            PortableDateSuffix candidate_suffix;
            if (!normalize_portable_exif_date(arena, entry.value, &normalized,
                                              &candidate_suffix)
                || normalized.size() <= 19U
                || normalized.compare(0U, 19U, generated_date.substr(0U, 19U))
                       != 0) {
                return false;
            }
            const PortableDateSuffix merged_suffix { merged_fraction,
                                                     merged_zone };
            if (!portable_date_suffixes_compatible(generated_suffix,
                                                   candidate_suffix)
                || (found
                    && !portable_date_suffixes_compatible(merged_suffix,
                                                          candidate_suffix)))
                return false;
            if (merged_fraction.size() < candidate_suffix.fraction.size())
                merged_fraction.assign(candidate_suffix.fraction);
            if (merged_zone.empty())
                merged_zone.assign(candidate_suffix.zone);
            found = true;
        }
        if (!found)
            return false;
        const PortableDateSuffix merged_suffix { merged_fraction, merged_zone };
        if (!portable_date_suffixes_compatible(merged_suffix, companions))
            return false;
        compose_portable_date(generated_date, merged_suffix, out);
        if (out->size() == generated_date.size())
            return false;
        return true;
    }

    static bool emit_portable_camera_date(
        SpanWriter* w, std::string_view prefix, std::string_view name,
        const ByteArena& arena, std::span<const Entry> entries,
        const PortableDateField& field, BlockId scope_block, std::string& date,
        PortableDateSuffix date_suffix, bool from_xmp,
        bool preserve_xmp_date_precision) noexcept
    {
        PortableDateCompanion fraction, offset;
        const bool track = !w->projection_outcomes.empty();
        const bool alias = from_xmp && prefix == "xmp";
        bool paired      = !alias;
        if (scope_block != kInvalidBlockId) {
            for (EntryId id = 0U; id < entries.size(); ++id) {
                const Entry& e = entries[id];
                if (any(e.flags, EntryFlags::Deleted))
                    continue;
                if (e.origin.block != scope_block
                    && (from_xmp || field.tag != 0x0132U || !w->portable_source
                        || e.key.kind != MetaKeyKind::ExifTag
                        || !exif_internal::primary_exif_link(
                            *w->portable_source, scope_block, e.origin.block)))
                    continue;
                bool is_offset = false;
                if (from_xmp) {
                    if (e.key.kind != MetaKeyKind::XmpProperty)
                        continue;
                    const auto& key = e.key.data.xmp_property;
                    const auto ns   = arena_string(arena, key.schema_ns);
                    const auto path = arena_string(arena, key.property_path);
                    // A renderer may edit xmp:ModifyDate independently. Only
                    // attach legacy companions to a matching base timestamp.
                    if (alias && ns == field.schema && path == field.property) {
                        std::string base;
                        PortableDateSuffix base_suffix;
                        if (!normalize_portable_exif_date(arena, e.value, &base,
                                                          &base_suffix)
                            || base.compare(0U, 19U, date, 0U, 19U) != 0
                            || !portable_date_suffixes_compatible(base_suffix,
                                                                  date_suffix))
                            return false;
                        paired = true;
                    }
                    if (ns != kXmpNsExif
                        || (path != field.offset && path != field.fraction))
                        continue;
                    is_offset = path == field.offset;
                } else {
                    if (e.key.kind != MetaKeyKind::ExifTag)
                        continue;
                    const auto& key = e.key.data.exif_tag;
                    if ((key.tag != field.offset_tag
                         && key.tag != field.fraction_tag)
                        || arena_string(arena, key.ifd) != "exififd")
                        continue;
                    is_offset = key.tag == field.offset_tag;
                }
                std::string_view text;
                const bool valid
                    = portable_companion_text(arena, e, &text)
                      && (is_offset ? portable_offset_text_valid(text)
                                    : std::all_of(text.begin(), text.end(),
                                                  [](char c) {
                                                      return c >= '0'
                                                             && c <= '9';
                                                  }));
                (is_offset ? offset : fraction)
                    .add(id, valid ? text : std::string_view {}, track);
            }
        }
        if (!paired)
            return false;
        using Outcome       = detail::ProjectionOutcome;
        Outcome zone_status = Outcome::Emitted;
        Outcome fraction_status = Outcome::Emitted;
        size_t fraction_length  = date_suffix.fraction.size();
        size_t zone_length      = date_suffix.zone.size();
        if (offset.ready()) {
            if (date_suffix.zone.empty()) {
                date.append(offset.value);
                zone_length = offset.value.size();
                bind_portable_date_suffix(date, fraction_length, zone_length,
                                          &date_suffix);
            } else {
                zone_status = portable_zones_equal(date_suffix.zone,
                                                   offset.value)
                                  ? Outcome::Equivalent
                                  : Outcome::Conflict;
            }
        }
        if (fraction.ready()) {
            if (date_suffix.fraction.empty()) {
                const size_t zone_pos = date.size() - date_suffix.zone.size();
                date.insert(zone_pos, 1U, '.');
                date.insert(zone_pos + 1U, fraction.value);
                fraction_length = fraction.value.size();
            } else if (portable_fractions_equal(date_suffix.fraction,
                                                fraction.value)) {
                if (fraction_length < fraction.value.size()) {
                    date.insert(20U + fraction_length,
                                fraction.value.size() - fraction_length, '0');
                    fraction_length = fraction.value.size();
                } else {
                    fraction_status = Outcome::Equivalent;
                }
            } else {
                fraction_status = Outcome::Conflict;
            }
        }
        bind_portable_date_suffix(date, fraction_length, zone_length,
                                  &date_suffix);
        if (!from_xmp && (prefix == "xmp" || prefix == "exif")
            && preserve_xmp_date_precision) {
            std::string precise_xmp_date;
            if (matching_precise_existing_xmp_date(arena, entries, field,
                                                   prefix, scope_block, date,
                                                   date_suffix,
                                                   &precise_xmp_date))
                date = std::move(precise_xmp_date);
        }
        if (!emit_portable_property_text(w, prefix, name, date))
            return false;
        if (track) {
            fraction.record(w, fraction_status);
            offset.record(w, zone_status);
        }
        return true;
    }

    static bool decode_windows_xp_utf16le_text(std::span<const std::byte> raw,
                                               std::string* out) noexcept
    {
        if (!out) {
            return false;
        }
        out->clear();
        if (raw.empty()) {
            return true;
        }
        size_t size = raw.size();
        while (size >= 2U && raw[size - 2U] == std::byte { 0x00 }
               && raw[size - 1U] == std::byte { 0x00 }) {
            size -= 2U;
        }
        if (size == 0U) {
            return true;
        }
        if ((size % 2U) != 0U) {
            return false;
        }

        InteropSafetyError error {};
        const interop_internal::SafeTextStatus status
            = interop_internal::decode_text_to_utf8_safe(raw.first(size),
                                                         TextEncoding::Utf16LE,
                                                         "WindowsXPText",
                                                         "tiff:xp", out,
                                                         &error);
        return status == interop_internal::SafeTextStatus::Ok
               || status == interop_internal::SafeTextStatus::Empty;
    }

    static bool scalar_u64_value(const MetaValue& v, uint64_t* out) noexcept
    {
        if (!out || v.kind != MetaValueKind::Scalar) {
            return false;
        }
        switch (v.elem_type) {
        case MetaElementType::U8:
        case MetaElementType::U16:
        case MetaElementType::U32:
        case MetaElementType::U64: *out = v.data.u64; return true;
        case MetaElementType::I8:
        case MetaElementType::I16:
        case MetaElementType::I32:
        case MetaElementType::I64:
            if (v.data.i64 < 0) {
                return false;
            }
            *out = static_cast<uint64_t>(v.data.i64);
            return true;
        default: return false;
        }
    }

    static std::string_view
    portable_enum_text_override(std::string_view prefix, uint16_t tag,
                                uint64_t value,
                                XmpPortableProfile profile) noexcept
    {
        if (prefix == "tiff") {
            switch (tag) {
            case 0x011CU:  // PlanarConfiguration
                switch (value) {
                case 1U: return "Chunky";
                case 2U: return "Planar";
                default: return {};
                }
            case 0x0106U:  // PhotometricInterpretation
                switch (value) {
                case 0U: return "WhiteIsZero";
                case 1U: return "BlackIsZero";
                case 2U: return "RGB";
                case 3U: return "RGB Palette";
                case 4U: return "Transparency Mask";
                case 5U: return "CMYK";
                case 6U: return "YCbCr";
                case 8U: return "CIELab";
                case 9U: return "ICCLab";
                case 10U: return "ITULab";
                default: return {};
                }
            case 0x0213U:  // YCbCrPositioning
                switch (value) {
                case 1U: return "Centered";
                case 2U: return "Co-sited";
                default: return {};
                }
            default: return {};
            }
        }

        if (prefix == "exif") {
            if (tag == 0xA001U && profile == XmpPortableProfile::Standard) {
                return {};
            }
            switch (tag) {
            case 0xA406U:  // SceneCaptureType
                switch (value) {
                case 0U: return "Standard";
                case 1U: return "Landscape";
                case 2U: return "Portrait";
                case 3U: return "Night scene";
                default: return {};
                }
            case 0x9208U:  // LightSource
                switch (value) {
                case 0U: return "Unknown";
                case 1U: return "1";
                case 2U: return "Fluorescent";
                case 3U: return "Tungsten (incandescent)";
                case 4U: return "Flash";
                case 9U: return "Fine weather";
                case 10U: return "Cloudy";
                case 11U: return "Shade";
                case 12U: return "Daylight fluorescent";
                case 13U: return "Day white fluorescent";
                case 14U: return "Cool white fluorescent";
                case 15U: return "White fluorescent";
                case 16U: return "Warm white fluorescent";
                case 17U: return "Standard light A";
                case 18U: return "Standard light B";
                case 19U: return "Standard light C";
                case 20U: return "D55";
                case 21U: return "D65";
                case 22U: return "D75";
                case 23U: return "D50";
                case 24U: return "ISO studio tungsten";
                case 25U: return "25";
                case 26U: return "Day white";
                case 27U: return "Cool white";
                case 28U: return "White";
                case 29U: return "Warm white";
                case 30U: return "Daylight LED";
                case 31U: return "Day white LED";
                case 32U: return "Cool white LED";
                case 33U: return "White LED";
                case 34U: return "Warm white LED";
                case 255U: return "Other";
                default: return {};
                }
            case 0xA40AU:  // Sharpness
                switch (value) {
                case 0U: return "Normal";
                case 1U: return "Soft";
                case 2U: return "Hard";
                default: return {};
                }
            case 0xA408U:  // Contrast
                switch (value) {
                case 0U: return "Normal";
                case 1U: return "Low";
                case 2U: return "High";
                default: return {};
                }
            case 0xA409U:  // Saturation
                switch (value) {
                case 0U: return "Normal";
                case 1U: return "Low";
                case 2U: return "High";
                default: return {};
                }
            case 0xA407U:  // GainControl
                switch (value) {
                case 0U: return "None";
                case 1U: return "Low gain up";
                case 2U: return "High gain up";
                case 3U: return "Low gain down";
                case 4U: return "High gain down";
                default: return {};
                }
            case 0xA40CU:  // SubjectDistanceRange
                switch (value) {
                case 0U: return "Unknown";
                case 1U: return "Macro";
                case 2U: return "Close";
                case 3U: return "Distant";
                default: return {};
                }
            case 0xA40FU:  // DistortionCorrection
            case 0xA410U:  // ChromaticAberrationCorrection
            case 0xA411U:  // ShadingCorrection
                switch (value) {
                case 0U: return "Not applied";
                case 1U: return "Applied";
                default: return {};
                }
            case 0xA412U:  // NoiseReduction
                switch (value) {
                case 0U: return "Not applied";
                case 1U: return "Low strength";
                case 2U: return "Normal strength";
                case 3U: return "High strength";
                default: return {};
                }
            case 0xA001U:  // ColorSpace
                switch (value) {
                case 1U: return "sRGB";
                case 2U: return "Adobe RGB";
                case 0xFFFFU: return "Uncalibrated";
                default: return {};
                }
            case 0xA210U:  // FocalPlaneResolutionUnit
                switch (value) {
                case 2U: return "inches";
                case 3U: return "cm";
                case 4U: return "mm";
                case 5U: return "um";
                default: return {};
                }
            case 0xA300U:  // FileSource
                switch (value) {
                case 3U: return "Digital Camera";
                default: return {};
                }
            case 0x001EU:  // GPSDifferential
                switch (value) {
                case 0U: return "No Correction";
                case 1U: return "Differential Corrected";
                default: return {};
                }
            default: return {};
            }
        }

        return {};
    }

    static bool first_ref_char(std::string_view text, std::string_view allowed,
                               char* out_ref) noexcept;

    static bool scalar_text_value(const ByteArena& arena, const MetaValue& v,
                                  std::string_view* out_text) noexcept
    {
        if (!out_text) {
            return false;
        }
        *out_text = {};
        if (v.kind == MetaValueKind::Text) {
            *out_text = arena_string(arena, v.data.span);
            return true;
        }
        if (v.kind == MetaValueKind::Bytes) {
            const std::span<const std::byte> raw = arena.span(v.data.span);
            if (!bytes_are_ascii_text(raw)) {
                return false;
            }
            *out_text
                = std::string_view(reinterpret_cast<const char*>(raw.data()),
                                   raw.size());
            return true;
        }
        return false;
    }

    static std::string_view
    portable_gps_ref_text_override(const ByteArena& arena, uint16_t tag,
                                   const MetaValue& v) noexcept
    {
        std::string_view text;
        if (!scalar_text_value(arena, v, &text)) {
            return {};
        }

        char c = '\0';
        switch (tag) {
        case 0x0009U:  // GPSStatus
            if (first_ref_char(text, "AV", &c)) {
                return (c == 'A') ? "Measurement Active" : "Measurement Void";
            }
            return {};
        case 0x000CU:  // GPSSpeedRef
            if (first_ref_char(text, "KMN", &c)) {
                switch (c) {
                case 'K': return "km/h";
                case 'M': return "mph";
                case 'N': return "knots";
                default: return {};
                }
            }
            return {};
        case 0x000EU:  // GPSTrackRef
        case 0x0010U:  // GPSImgDirectionRef
        case 0x0017U:  // GPSDestBearingRef
            if (first_ref_char(text, "TM", &c)) {
                return (c == 'T') ? "True North" : "Magnetic North";
            }
            return {};
        case 0x0019U:  // GPSDestDistanceRef
            if (first_ref_char(text, "KMN", &c)) {
                switch (c) {
                case 'K': return "Kilometers";
                case 'M': return "Miles";
                case 'N': return "Nautical miles";
                default: return {};
                }
            }
            return {};
        default: return {};
        }
    }

    static bool scalar_urational_value(const MetaValue& v,
                                       URational* out) noexcept
    {
        if (!out || v.kind != MetaValueKind::Scalar
            || v.elem_type != MetaElementType::URational) {
            return false;
        }
        *out = v.data.ur;
        return true;
    }

    static bool first_valid_urational_value(const ByteArena& arena,
                                            const MetaValue& v,
                                            URational* out) noexcept
    {
        if (!out) {
            return false;
        }
        URational r {};
        if (scalar_urational_value(v, &r)) {
            if (r.denom != 0U) {
                *out = r;
                return true;
            }
            return false;
        }
        if (v.kind != MetaValueKind::Array
            || v.elem_type != MetaElementType::URational) {
            return false;
        }

        const std::span<const std::byte> raw = arena.span(v.data.span);
        const uint32_t count                 = safe_array_count(arena, v);
        for (uint32_t i = 0U; i < count; ++i) {
            const size_t off = static_cast<size_t>(i) * sizeof(URational);
            if (off + sizeof(URational) > raw.size()) {
                break;
            }
            std::memcpy(&r, raw.data() + off, sizeof(r));
            if (r.denom != 0U) {
                *out = r;
                return true;
            }
        }
        return false;
    }

    static bool has_invalid_urational_value(const ByteArena& arena,
                                            const MetaValue& v) noexcept
    {
        if (v.kind == MetaValueKind::Scalar
            && v.elem_type == MetaElementType::URational) {
            return v.data.ur.denom == 0U;
        }

        if (v.kind != MetaValueKind::Array
            || v.elem_type != MetaElementType::URational) {
            return false;
        }

        const std::span<const std::byte> raw = arena.span(v.data.span);
        const uint32_t count                 = safe_array_count(arena, v);
        for (uint32_t i = 0U; i < count; ++i) {
            const size_t off = static_cast<size_t>(i) * sizeof(URational);
            if (off + sizeof(URational) > raw.size()) {
                break;
            }
            URational r {};
            std::memcpy(&r, raw.data() + off, sizeof(r));
            if (r.denom == 0U) {
                return true;
            }
        }
        return false;
    }

    static bool has_invalid_srational_value(const ByteArena& arena,
                                            const MetaValue& v) noexcept
    {
        if (v.kind == MetaValueKind::Scalar
            && v.elem_type == MetaElementType::SRational) {
            return v.data.sr.denom == 0;
        }

        if (v.kind != MetaValueKind::Array
            || v.elem_type != MetaElementType::SRational) {
            return false;
        }

        const std::span<const std::byte> raw = arena.span(v.data.span);
        const uint32_t count                 = safe_array_count(arena, v);
        for (uint32_t i = 0U; i < count; ++i) {
            const size_t off = static_cast<size_t>(i) * sizeof(SRational);
            if (off + sizeof(SRational) > raw.size()) {
                break;
            }
            SRational r {};
            std::memcpy(&r, raw.data() + off, sizeof(r));
            if (r.denom == 0) {
                return true;
            }
        }
        return false;
    }

    static bool urational_to_double(const URational& r, double* out) noexcept;
    static bool srational_to_double(const SRational& r, double* out) noexcept;

    static bool parse_gps_date_stamp(std::string_view text, uint32_t* out_year,
                                     uint32_t* out_month,
                                     uint32_t* out_day) noexcept
    {
        if (!out_year || !out_month || !out_day) {
            return false;
        }
        while (!text.empty()) {
            const char c = text.back();
            if (c == '\0' || c == ' ') {
                text.remove_suffix(1U);
                continue;
            }
            break;
        }
        if (text.size() < 10U || text[4] != ':' || text[7] != ':') {
            return false;
        }

        const char y0 = text[0];
        const char y1 = text[1];
        const char y2 = text[2];
        const char y3 = text[3];
        const char m0 = text[5];
        const char m1 = text[6];
        const char d0 = text[8];
        const char d1 = text[9];
        if (y0 < '0' || y0 > '9' || y1 < '0' || y1 > '9' || y2 < '0' || y2 > '9'
            || y3 < '0' || y3 > '9' || m0 < '0' || m0 > '9' || m1 < '0'
            || m1 > '9' || d0 < '0' || d0 > '9' || d1 < '0' || d1 > '9') {
            return false;
        }

        const uint32_t year = static_cast<uint32_t>(y0 - '0') * 1000U
                              + static_cast<uint32_t>(y1 - '0') * 100U
                              + static_cast<uint32_t>(y2 - '0') * 10U
                              + static_cast<uint32_t>(y3 - '0');
        const uint32_t month = static_cast<uint32_t>(m0 - '0') * 10U
                               + static_cast<uint32_t>(m1 - '0');
        const uint32_t day = static_cast<uint32_t>(d0 - '0') * 10U
                             + static_cast<uint32_t>(d1 - '0');
        if (year == 0U || month < 1U || month > 12U || day < 1U || day > 31U) {
            return false;
        }
        *out_year  = year;
        *out_month = month;
        *out_day   = day;
        return true;
    }

    static bool find_gps_date_stamp_for_ifd(const ByteArena& arena,
                                            std::span<const Entry> entries,
                                            std::string_view ifd,
                                            uint32_t* out_year,
                                            uint32_t* out_month,
                                            uint32_t* out_day) noexcept
    {
        if (!out_year || !out_month || !out_day || ifd.empty()) {
            return false;
        }
        for (const Entry& e : entries) {
            if (any(e.flags, EntryFlags::Deleted)
                || e.key.kind != MetaKeyKind::ExifTag
                || e.key.data.exif_tag.tag != 0x001DU
                || e.value.kind != MetaValueKind::Text) {
                continue;
            }
            const std::string_view e_ifd
                = arena_string(arena, e.key.data.exif_tag.ifd);
            if (e_ifd != ifd) {
                continue;
            }
            const std::span<const std::byte> raw = arena.span(
                e.value.data.span);
            const std::string_view text(reinterpret_cast<const char*>(
                                            raw.data()),
                                        raw.size());
            if (parse_gps_date_stamp(text, out_year, out_month, out_day)) {
                return true;
            }
        }
        return false;
    }

    static bool format_decimal_trimmed(double value, uint32_t precision,
                                       std::string* out) noexcept
    {
        if (!out || !std::isfinite(value)) {
            return false;
        }
        if (precision > 12U) {
            precision = 12U;
        }
        char fmt[16];
        std::snprintf(fmt, sizeof(fmt), "%%.%uf",
                      static_cast<unsigned>(precision));
        char buf[80];
        std::snprintf(buf, sizeof(buf), fmt, value);
        out->assign(buf);
        while (!out->empty() && out->back() == '0') {
            out->pop_back();
        }
        if (!out->empty() && out->back() == '.') {
            out->pop_back();
        }
        if (out->empty() || *out == "-0") {
            *out = "0";
        }
        return true;
    }

    static bool find_exif_text_tag_for_ifd(const ByteArena& arena,
                                           std::span<const Entry> entries,
                                           std::string_view ifd, uint16_t tag,
                                           std::string* out_text) noexcept
    {
        if (!out_text || ifd.empty()) {
            return false;
        }
        for (const Entry& e : entries) {
            if (any(e.flags, EntryFlags::Deleted)
                || e.key.kind != MetaKeyKind::ExifTag
                || e.key.data.exif_tag.tag != tag
                || e.value.kind != MetaValueKind::Text) {
                continue;
            }
            const std::string_view e_ifd
                = arena_string(arena, e.key.data.exif_tag.ifd);
            if (e_ifd != ifd) {
                continue;
            }
            std::string_view text = arena_string(arena, e.value.data.span);
            while (!text.empty()
                   && (text.back() == '\0' || text.back() == ' ')) {
                text.remove_suffix(1U);
            }
            if (text.empty()) {
                continue;
            }
            out_text->assign(text.data(), text.size());
            return true;
        }
        return false;
    }

    static bool first_ref_char(std::string_view text, std::string_view allowed,
                               char* out_ref) noexcept
    {
        if (!out_ref) {
            return false;
        }
        for (char c : text) {
            if (c == '\0' || c == ' ') {
                continue;
            }
            const unsigned char uc = static_cast<unsigned char>(c);
            const char up          = static_cast<char>(std::toupper(uc));
            if (allowed.find(up) != std::string_view::npos) {
                *out_ref = up;
                return true;
            }
            return false;
        }
        return false;
    }

    static bool read_rational_triplet_as_f64(const ByteArena& arena,
                                             const MetaValue& v, double* out0,
                                             double* out1,
                                             double* out2) noexcept
    {
        if (!out0 || !out1 || !out2 || v.kind != MetaValueKind::Array) {
            return false;
        }

        const uint32_t count = safe_array_count(arena, v);
        if (count < 3U) {
            return false;
        }

        const std::span<const std::byte> raw = arena.span(v.data.span);
        if (v.elem_type == MetaElementType::URational) {
            if (raw.size() < 3U * sizeof(URational)) {
                return false;
            }
            URational r0 {};
            URational r1 {};
            URational r2 {};
            std::memcpy(&r0, raw.data() + 0U * sizeof(URational), sizeof(r0));
            std::memcpy(&r1, raw.data() + 1U * sizeof(URational), sizeof(r1));
            std::memcpy(&r2, raw.data() + 2U * sizeof(URational), sizeof(r2));
            if (!urational_to_double(r0, out0) || !urational_to_double(r1, out1)
                || !urational_to_double(r2, out2)) {
                return false;
            }
            return true;
        }

        if (v.elem_type == MetaElementType::SRational) {
            if (raw.size() < 3U * sizeof(SRational)) {
                return false;
            }
            SRational r0 {};
            SRational r1 {};
            SRational r2 {};
            std::memcpy(&r0, raw.data() + 0U * sizeof(SRational), sizeof(r0));
            std::memcpy(&r1, raw.data() + 1U * sizeof(SRational), sizeof(r1));
            std::memcpy(&r2, raw.data() + 2U * sizeof(SRational), sizeof(r2));
            if (!srational_to_double(r0, out0) || !srational_to_double(r1, out1)
                || !srational_to_double(r2, out2)) {
                return false;
            }
            return true;
        }

        return false;
    }

    static bool exif_gps_coord_text(const ByteArena& arena,
                                    std::span<const Entry> entries,
                                    std::string_view ifd, const MetaValue& v,
                                    uint16_t ref_tag, bool is_latitude,
                                    std::string* out_text) noexcept
    {
        if (!out_text) {
            return false;
        }

        double deg = 0.0;
        double min = 0.0;
        double sec = 0.0;
        if (!read_rational_triplet_as_f64(arena, v, &deg, &min, &sec)) {
            return false;
        }
        if (!std::isfinite(deg) || !std::isfinite(min) || !std::isfinite(sec)
            || deg < 0.0 || min < 0.0 || sec < 0.0 || min >= 60.0
            || sec >= 60.0) {
            return false;
        }

        const double deg_rounded = std::round(deg);
        if (std::fabs(deg - deg_rounded) > 1e-6) {
            return false;
        }
        const uint32_t deg_i = static_cast<uint32_t>(std::llround(deg_rounded));
        if ((is_latitude && deg_i > 90U) || (!is_latitude && deg_i > 180U)) {
            return false;
        }

        std::string ref_text;
        if (!find_exif_text_tag_for_ifd(arena, entries, ifd, ref_tag,
                                        &ref_text)) {
            return false;
        }
        char ref = '\0';
        if (!first_ref_char(ref_text, is_latitude ? "NS" : "EW", &ref)) {
            return false;
        }

        const double decimal_minutes = min + (sec / 60.0);
        std::string minutes_text;
        if (!format_decimal_trimmed(decimal_minutes, 8U, &minutes_text)) {
            return false;
        }

        char deg_buf[24];
        std::snprintf(deg_buf, sizeof(deg_buf), "%u",
                      static_cast<unsigned>(deg_i));
        out_text->assign(deg_buf);
        out_text->append(",");
        out_text->append(minutes_text);
        out_text->push_back(ref);
        return true;
    }

    static bool exif_gps_time_stamp_text(const ByteArena& arena,
                                         std::span<const Entry> entries,
                                         std::string_view ifd,
                                         const MetaValue& v,
                                         std::string* out_text) noexcept
    {
        if (!out_text) {
            return false;
        }

        double hours   = 0.0;
        double minutes = 0.0;
        double seconds = 0.0;
        if (!read_rational_triplet_as_f64(arena, v, &hours, &minutes,
                                          &seconds)) {
            return false;
        }
        std::array<char, 15> clock {};
        const size_t size
            = detail::xmp_datetime::format_gps_clock(hours, minutes, seconds,
                                                     clock);
        if (size == 0U)
            return false;

        uint32_t year  = 0U;
        uint32_t month = 0U;
        uint32_t day   = 0U;
        if (!find_gps_date_stamp_for_ifd(arena, entries, ifd, &year, &month,
                                         &day)) {
            return false;
        }

        char dt_prefix[32];
        std::snprintf(dt_prefix, sizeof(dt_prefix), "%04u-%02u-%02uT", year,
                      month, day);
        out_text->assign(dt_prefix);
        out_text->append(clock.data(), size);
        out_text->append("Z");
        return true;
    }

    static bool urational_to_double(const URational& r, double* out) noexcept
    {
        if (!out || r.denom == 0U) {
            return false;
        }
        const double d = static_cast<double>(r.numer)
                         / static_cast<double>(r.denom);
        if (!std::isfinite(d)) {
            return false;
        }
        *out = d;
        return true;
    }

    static bool srational_to_double(const SRational& r, double* out) noexcept
    {
        if (!out || r.denom == 0) {
            return false;
        }
        const double d = static_cast<double>(r.numer)
                         / static_cast<double>(r.denom);
        if (!std::isfinite(d)) {
            return false;
        }
        *out = d;
        return true;
    }

    static bool emit_exif_lens_specification_seq(SpanWriter* w,
                                                 std::string_view prefix,
                                                 std::string_view name,
                                                 const ByteArena& arena,
                                                 const MetaValue& v) noexcept
    {
        if (!w || prefix.empty() || name.empty()
            || v.kind != MetaValueKind::Array
            || v.elem_type != MetaElementType::URational || v.count != 4U) {
            return true;
        }
        const std::span<const std::byte> raw = arena.span(v.data.span);
        const uint32_t count                 = safe_array_count(arena, v);
        if (count != 4U || raw.size() != 4U * sizeof(URational)) {
            return true;
        }
        if (!detail::lens_specification_value_valid(arena, v))
            return true;

        w->append(kIndent3);
        w->append("<");
        w->append(prefix);
        w->append(":");
        w->append(name);
        w->append(">\n");
        w->append(kIndent4);
        w->append("<rdf:Seq>\n");

        for (uint32_t i = 0; i < count; ++i) {
            const size_t off = static_cast<size_t>(i) * sizeof(URational);
            if (off + sizeof(URational) > raw.size()) {
                break;
            }
            URational r {};
            std::memcpy(&r, raw.data() + off, sizeof(r));
            w->append(kIndent4);
            w->append(kIndent1);
            w->append("<rdf:li>");
            append_u64_dec(r.numer, w);
            w->append("/");
            append_u64_dec(r.denom, w);
            w->append("</rdf:li>\n");
        }

        w->append(kIndent4);
        w->append("</rdf:Seq>\n");
        w->append(kIndent3);
        w->append("</");
        w->append(prefix);
        w->append(":");
        w->append(name);
        w->append(">\n");
        return true;
    }

    static bool
    portable_capture_scalar_value_valid(const ByteArena& arena,
                                        std::string_view ifd, uint16_t tag,
                                        const MetaValue& value,
                                        EntryFlags flags = EntryFlags::None) noexcept
    {
        if (ifd == "gpsifd")
            return detail::gps_field_value_valid(arena, tag, value);
        // RW2 reuses the TIFF resolution tag numbers for camera data. An
        // integer or an opaque field must not hide a later photo resolution.
        if (ifd == "ifd0" && (tag == 0x011aU || tag == 0x011bU)) {
            URational resolution {};
            return !any(flags, EntryFlags::Truncated | EntryFlags::Unreadable)
                   && value.count == 1U
                   && first_valid_urational_value(arena, value, &resolution)
                   && resolution.numer > 0U;
        }
        if (ifd != "exififd")
            return true;
        if (!detail::standard_capture_value_valid(arena, tag, value, flags))
            return false;
        if (tag == 0x9000U || tag == 0xa000U) {
            uint32_t version = 0U;
            return detail::exif_version_value(arena, value, tag, &version);
        }
        if (detail::exif_utf8_tag(ifd, tag)) {
            std::string_view text;
            return detail::exif_text_view(arena, value, true, &text);
        }
        if (detail::encoding_tag(tag))
            return detail::encoding_value_valid(arena, tag, value);
        if (detail::additional_capture_tag(tag))
            return detail::additional_capture_value_valid(arena, tag, value);
        if (tag == 0x829dU || tag == 0x920aU || tag == 0xa404U)
            return value.kind == MetaValueKind::Scalar && value.count == 1U
                   && value.elem_type == MetaElementType::URational
                   && value.data.ur.denom > 0U
                   && (tag == 0xa404U || value.data.ur.numer > 0U);
        if (tag == 0x8827U || (tag >= 0x8830U && tag <= 0x8835U))
            return portable_sensitivity_value_valid(tag, value);
        return true;
    }

    static bool portable_apex_value_valid(std::string_view ifd, uint16_t tag,
                                          const MetaValue& value) noexcept
    {
        if (ifd != "exififd" || value.kind != MetaValueKind::Scalar
            || value.count != 1U)
            return false;
        if (tag == 0x9202U || tag == 0x9205U)
            return value.elem_type == MetaElementType::URational
                   && value.data.ur.denom != 0U;
        return value.elem_type == MetaElementType::SRational
               && value.data.sr.denom > 0;
    }

    static bool portable_spatial_tag(uint16_t tag) noexcept
    {
        return tag == 0xa20eU || tag == 0xa20fU || tag == 0xa210U
               || tag == 0x9214U || tag == 0xa214U;
    }

    static bool portable_spatial_value_valid(const ByteArena& arena,
                                             std::string_view ifd, uint16_t tag,
                                             const MetaValue& value) noexcept
    {
        if (ifd != "exififd")
            return false;
        if (tag == 0x9214U || tag == 0xa214U)
            return value.kind == MetaValueKind::Array
                   && value.elem_type == MetaElementType::U16
                   && value.count >= 2U
                   && value.count <= (tag == 0x9214U ? 4U : 2U)
                   && value.data.span.size == value.count * sizeof(uint16_t)
                   && arena.span(value.data.span).size()
                          == value.data.span.size;
        if (value.kind != MetaValueKind::Scalar || value.count != 1U)
            return false;
        if (tag == 0xa210U)
            return value.elem_type == MetaElementType::U16;
        return value.elem_type == MetaElementType::URational
               && value.data.ur.numer > 0U && value.data.ur.denom > 0U;
    }

    static void append_capture_codepoint(uint32_t code, SpanWriter* w) noexcept
    {
        if (code == 9U || code == 10U || code == 13U || code == 127U) {
            w->append("&#");
            append_u64_dec(code, w);
            w->append(";");
            return;
        }
        std::array<char, 4> bytes {};
        size_t size = 0U;
        if (code < 0x80U) {
            bytes[0] = static_cast<char>(code);
            size     = 1U;
        } else if (code < 0x800U) {
            bytes[0] = static_cast<char>(0xc0U | (code >> 6U));
            bytes[1] = static_cast<char>(0x80U | (code & 0x3fU));
            size     = 2U;
        } else if (code < 0x10000U) {
            bytes[0] = static_cast<char>(0xe0U | (code >> 12U));
            bytes[1] = static_cast<char>(0x80U | ((code >> 6U) & 0x3fU));
            bytes[2] = static_cast<char>(0x80U | (code & 0x3fU));
            size     = 3U;
        } else {
            bytes[0] = static_cast<char>(0xf0U | (code >> 18U));
            bytes[1] = static_cast<char>(0x80U | ((code >> 12U) & 0x3fU));
            bytes[2] = static_cast<char>(0x80U | ((code >> 6U) & 0x3fU));
            bytes[3] = static_cast<char>(0x80U | (code & 0x3fU));
            size     = 4U;
        }
        append_xml_safe_utf8(std::string_view(bytes.data(), size), w);
    }

    static bool emit_structured_capture_property(
        SpanWriter* w, std::string_view name, const ByteArena& arena,
        uint16_t tag, const MetaValue& value, EntryFlags flags) noexcept
    {
        const std::span<const std::byte> raw = arena.span(value.data.span);
        const bool little = !any(flags, EntryFlags::ValueBigEndian);
        detail::StructuredCaptureView view;
        if (!detail::structured_capture_view(raw, tag, little, &view))
            return true;
        w->append(kIndent3);
        w->append("<exif:");
        w->append(name);
        w->append(" rdf:parseType=\"Resource\">\n");
        w->append(kIndent4);
        w->append("<exif:Columns>");
        append_u64_dec(view.columns, w);
        w->append("</exif:Columns>\n");
        w->append(kIndent4);
        w->append("<exif:Rows>");
        append_u64_dec(view.rows, w);
        w->append("</exif:Rows>\n");
        if (tag == 0x8828U || tag == 0xa20cU) {
            w->append(kIndent4);
            w->append("<exif:Names><rdf:Seq>\n");
            size_t offset = 4U;
            for (uint32_t i = 0U; i < view.columns; ++i) {
                w->append(kIndent4);
                w->append("<rdf:li>");
                while (raw[offset] != std::byte { 0 })
                    append_capture_codepoint(std::to_integer<uint8_t>(
                                                 raw[offset++]),
                                             w);
                ++offset;
                w->append("</rdf:li>\n");
            }
            w->append(kIndent4);
            w->append("</rdf:Seq></exif:Names>\n");
        }
        w->append(kIndent4);
        w->append("<exif:Values><rdf:Seq>\n");
        size_t offset = view.values_offset;
        for (uint32_t i = 0U; i < view.values_count; ++i) {
            w->append(kIndent4);
            w->append("<rdf:li>");
            if (tag == 0xa40bU) {
                std::span<const std::byte> text;
                bool text_little = true;
                if (!detail::capture_setting(raw, &offset, &text, &text_little))
                    return true;
                size_t cursor = 0U;
                while (cursor < text.size()) {
                    uint32_t code = 0U;
                    if (!detail::capture_utf16_next(text, &cursor, text_little,
                                                    &code))
                        return true;
                    append_capture_codepoint(code, w);
                }
            } else if (tag == 0xa302U)
                append_u64_dec(std::to_integer<uint8_t>(raw[offset++]), w);
            else {
                const uint32_t n = detail::composite_uint(raw, offset, 4U,
                                                          little);
                const uint32_t d = detail::composite_uint(raw, offset + 4U, 4U,
                                                          little);
                if (tag == 0x8828U)
                    append_i64_dec(std::bit_cast<int32_t>(n), w);
                else
                    append_u64_dec(n, w);
                w->append("/");
                if (tag == 0x8828U)
                    append_i64_dec(std::bit_cast<int32_t>(d), w);
                else
                    append_u64_dec(d, w);
                offset += 8U;
            }
            w->append("</rdf:li>\n");
        }
        w->append(kIndent4);
        w->append("</rdf:Seq></exif:Values>\n");
        w->append(kIndent3);
        w->append("</exif:");
        w->append(name);
        w->append(">\n");
        return true;
    }

    static bool emit_development_type_property(
        SpanWriter* w, std::string_view prefix, std::string_view name,
        const MetaValue& value) noexcept
    {
        if (!w || prefix.empty() || name.empty()
            || value.kind != MetaValueKind::Scalar || value.count != 1U
            || value.elem_type != MetaElementType::U16
            || !detail::development_type_value_valid(value.data.u64)) {
            return true;
        }
        const uint32_t characteristic = (value.data.u64 >> 8U) & 0xffU;
        const uint32_t factory_default = value.data.u64 & 0xffU;
        w->append(kIndent3);
        w->append("<");
        w->append(prefix);
        w->append(":");
        w->append(name);
        w->append(" rdf:parseType=\"Resource\">\n");
        w->append(kIndent4);
        w->append("<");
        w->append(prefix);
        w->append(":DevelopmentCharacterstic>");
        append_u64_dec(characteristic, w);
        w->append("</");
        w->append(prefix);
        w->append(":DevelopmentCharacterstic>\n");
        w->append(kIndent4);
        w->append("<");
        w->append(prefix);
        w->append(":FactoryDefault>");
        append_u64_dec(factory_default, w);
        w->append("</");
        w->append(prefix);
        w->append(":FactoryDefault>\n");
        w->append(kIndent3);
        w->append("</");
        w->append(prefix);
        w->append(":");
        w->append(name);
        w->append(">\n");
        return true;
    }

    static bool emit_composite_exposure_property(SpanWriter* w,
                                                 std::string_view prefix,
                                                 std::string_view name,
                                                 const ByteArena& arena,
                                                 const MetaValue& value,
                                                 EntryFlags flags) noexcept
    {
        const auto raw    = arena.span(value.data.span);
        const bool little = !any(flags, EntryFlags::ValueBigEndian);
        w->append(kIndent3);
        w->append("<");
        w->append(prefix);
        w->append(":");
        w->append(name);
        w->append(" rdf:parseType=\"Resource\">\n");
        for (size_t i = 0U; i < 7U; ++i) {
            const URational r = detail::composite_rational(raw, i * 8U, little);
            w->append(kIndent4);
            w->append("<exifEX:");
            w->append(detail::kCompositeMembers[i]);
            w->append(">");
            append_u64_dec(r.numer, w);
            w->append("/");
            append_u64_dec(r.denom, w);
            w->append("</exifEX:");
            w->append(detail::kCompositeMembers[i]);
            w->append(">\n");
        }
        const uint32_t sequences = detail::composite_uint(raw, 56U, 2U, little);
        for (size_t i = 0U; i < (sequences == 0U ? 1U : 2U); ++i) {
            w->append(kIndent4);
            w->append("<exifEX:");
            w->append(detail::kCompositeMembers[7U + i]);
            w->append(">");
            append_u64_dec(detail::composite_uint(raw, 56U + i * 2U, 2U, little),
                           w);
            w->append("</exifEX:");
            w->append(detail::kCompositeMembers[7U + i]);
            w->append(">\n");
        }
        if (sequences != 0U) {
            w->append(kIndent4);
            w->append("<exifEX:Values><rdf:Seq>\n");
            for (size_t offset = 60U; offset < raw.size(); offset += 8U) {
                const URational r = detail::composite_rational(raw, offset,
                                                               little);
                w->append(kIndent4);
                w->append("<rdf:li>");
                append_u64_dec(r.numer, w);
                w->append("/");
                append_u64_dec(r.denom, w);
                w->append("</rdf:li>\n");
            }
            w->append(kIndent4);
            w->append("</rdf:Seq></exifEX:Values>\n");
        }
        w->append(kIndent3);
        w->append("</");
        w->append(prefix);
        w->append(":");
        w->append(name);
        w->append(">\n");
        return true;
    }

    static bool emit_portable_exif_tag_property_override(
        SpanWriter* w, std::string_view prefix, std::string_view ifd,
        uint16_t tag, std::string_view name, const ByteArena& arena,
        std::span<const Entry> entries, const MetaValue& v,
        EntryFlags flags) noexcept
    {
        if (!w || prefix.empty() || name.empty()) {
            return false;
        }

        if (!portable_capture_scalar_value_valid(arena, ifd, tag, v, flags))
            return true;
        if (ifd == "exififd" && tag == detail::kLearningOptOutInTag) {
            const std::span<const std::byte> raw = arena.span(v.data.span);
            const bool little = !any(flags, EntryFlags::ValueBigEndian);
            const uint16_t sets
                = detail::learning_opt_out_in_u16(raw, 0U, little);
            w->append(kIndent3);
            w->append("<");
            w->append(prefix);
            w->append(":");
            w->append(name);
            w->append(" rdf:parseType=\"Resource\">\n");
            w->append(kIndent4);
            w->append("<");
            w->append(prefix);
            w->append(":NumberOfSets>");
            append_u64_dec(sets, w);
            w->append("</");
            w->append(prefix);
            w->append(":NumberOfSets>\n");
            w->append(kIndent4);
            w->append("<");
            w->append(prefix);
            w->append(":Values><rdf:Seq>\n");
            for (uint32_t i = 0U; i < sets * 2U; ++i) {
                w->append(kIndent4);
                w->append(kIndent1);
                w->append("<rdf:li>");
                append_u64_dec(detail::learning_opt_out_in_u16(
                                   raw, static_cast<size_t>(i + 1U) * 2U,
                                   little),
                               w);
                w->append("</rdf:li>\n");
            }
            w->append(kIndent4);
            w->append("</rdf:Seq></");
            w->append(prefix);
            w->append(":Values>\n");
            w->append(kIndent3);
            w->append("</");
            w->append(prefix);
            w->append(":");
            w->append(name);
            w->append(">\n");
            return true;
        }
        if (ifd == "exififd" && detail::structured_capture_tag(tag)) {
            if (!detail::structured_capture_value_valid(arena, tag, v, flags))
                return true;
            return emit_structured_capture_property(w, name, arena, tag, v,
                                                    flags);
        }
        if (ifd == "exififd" && tag == 0xa40dU)
            return emit_development_type_property(w, prefix, name, v);
        if (ifd == "exififd" && detail::composite_tag(tag)) {
            if (!detail::composite_group_valid(arena, entries))
                return true;
            if (tag == 0xa462U)
                return emit_composite_exposure_property(w, prefix, name, arena,
                                                        v, flags);
            return emit_portable_property(w, prefix, name, arena, v);
        }
        if (ifd == "exififd" && detail::encoding_tag(tag)) {
            if (tag != 0x9101U)
                return emit_portable_property(w, prefix, name, arena, v);
            w->append(kIndent3);
            w->append("<exif:ComponentsConfiguration><rdf:Seq>");
            for (std::byte code : arena.span(v.data.span)) {
                w->append("<rdf:li>");
                append_u64_dec(std::to_integer<uint8_t>(code), w);
                w->append("</rdf:li>");
            }
            w->append("</rdf:Seq></exif:ComponentsConfiguration>\n");
            return true;
        }
        if (ifd == "exififd" && detail::additional_capture_tag(tag)) {
            if (tag == 0xa300U || tag == 0xa301U) {
                const auto code = std::to_integer<uint8_t>(
                    arena.span(v.data.span)[0]);
                return emit_portable_property(w, prefix, name, arena,
                                              make_u16(code));
            }
            return emit_portable_property(w, prefix, name, arena, v);
        }
        if (ifd == "exififd"
            && (tag == 0x829dU || tag == 0x920aU || tag == 0xa404U))
            return emit_portable_property(w, prefix, name, arena, v);

        if (portable_spatial_tag(tag)
            && !portable_spatial_value_valid(arena, ifd, tag, v))
            return true;
        if (tag == 0xa20eU || tag == 0xa20fU)
            return emit_portable_property(w, prefix, name, arena, v);

        if (tag == 0xA432U) {  // LensSpecification
            return emit_exif_lens_specification_seq(w, prefix, name, arena, v);
        }

        if (tag == 0xa420U) {
            if (v.kind != MetaValueKind::Text
                || (v.text_encoding != TextEncoding::Ascii
                    && v.text_encoding != TextEncoding::Utf8))
                return true;
            std::string_view text = arena_string(arena, v.data.span);
            if (text.size() != v.count || text.size() != v.data.span.size)
                return true;
            if (text.size() == 33U && text.back() == '\0')
                text.remove_suffix(1U);
            if (text.size() != 32U)
                return true;
            for (char c : text)
                if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')
                      || (c >= 'A' && c <= 'F')))
                    return true;
            return emit_portable_property_text(w, prefix, name, text);
        }

        uint64_t u = 0U;
        if (scalar_u64_value(v, &u)) {
            const std::string_view enum_text
                = portable_enum_text_override(prefix, tag, u, w->profile);
            if (!enum_text.empty()) {
                return emit_portable_property_text(w, prefix, name, enum_text);
            }
        }

        if (prefix == "xmp" && exif_tag_is_portable_date_text(tag)
            && (v.kind == MetaValueKind::Text
                || v.kind == MetaValueKind::Bytes)) {
            std::string_view raw_text {};
            if (v.kind == MetaValueKind::Text) {
                raw_text = arena_string(arena, v.data.span);
            } else {
                const std::span<const std::byte> raw = arena.span(v.data.span);
                if (!bytes_are_ascii_text(raw)) {
                    return true;
                }
                raw_text = std::string_view(reinterpret_cast<const char*>(
                                                raw.data()),
                                            raw.size());
            }
            std::string normalized;
            if (exif_date_text_to_xmp(raw_text, &normalized)) {
                return emit_portable_property_text(w, prefix, name, normalized);
            }
            return false;
        }

        if (prefix != "exif") {
            if (prefix == "tiff" && exif_tag_is_windows_xp_text(tag)) {
                std::span<const std::byte> raw {};
                if (v.kind == MetaValueKind::Bytes
                    || v.kind == MetaValueKind::Text
                    || v.kind == MetaValueKind::Array) {
                    raw = arena.span(v.data.span);
                } else {
                    return false;
                }
                std::string decoded;
                if (!decode_windows_xp_utf16le_text(raw, &decoded)) {
                    return true;
                }
                return emit_portable_property_text_utf8(w, prefix, name,
                                                        decoded);
            }
            if (prefix == "tiff" && exif_tag_is_portable_date_text(tag)
                && (v.kind == MetaValueKind::Text
                    || v.kind == MetaValueKind::Bytes)) {
                std::string_view raw_text {};
                if (v.kind == MetaValueKind::Text) {
                    raw_text = arena_string(arena, v.data.span);
                } else {
                    const std::span<const std::byte> raw = arena.span(
                        v.data.span);
                    if (!bytes_are_ascii_text(raw)) {
                        return true;
                    }
                    raw_text = std::string_view(reinterpret_cast<const char*>(
                                                    raw.data()),
                                                raw.size());
                }
                std::string normalized;
                if (exif_date_text_to_xmp(raw_text, &normalized)) {
                    return emit_portable_property_text(w, prefix, name,
                                                       normalized);
                }
                return false;
            }
            return false;
        }

        if (ifd == "gpsifd" && (tag == 0x001bU || tag == 0x001cU)) {
            if (v.kind != MetaValueKind::Bytes) {
                return true;
            }
            std::string decoded;
            const auto status = interop_internal::decode_exif_prefixed_text_safe(
                arena.span(v.data.span), &decoded);
            if (status == interop_internal::SafeTextStatus::Error) {
                return true;
            }
            return emit_portable_property_text_utf8(w, prefix, name, decoded);
        }

        const std::string_view gps_ref_text
            = portable_gps_ref_text_override(arena, tag, v);
        if (!gps_ref_text.empty()) {
            return emit_portable_property_text(w, prefix, name, gps_ref_text);
        }

        if (exif_tag_is_portable_date_text(tag)
            && (v.kind == MetaValueKind::Text
                || v.kind == MetaValueKind::Bytes)) {
            std::string_view raw_text {};
            if (v.kind == MetaValueKind::Text) {
                raw_text = arena_string(arena, v.data.span);
            } else {
                const std::span<const std::byte> raw = arena.span(v.data.span);
                if (!bytes_are_ascii_text(raw)) {
                    return true;
                }
                raw_text = std::string_view(reinterpret_cast<const char*>(
                                                raw.data()),
                                            raw.size());
            }
            std::string normalized;
            if (exif_date_text_to_xmp(raw_text, &normalized)) {
                return emit_portable_property_text(w, prefix, name, normalized);
            }
        }

        if ((tag == 0x9286U || tag == 0xA40BU) && v.kind == MetaValueKind::Array
            && v.elem_type != MetaElementType::U8) {
            // Portable XMP should not serialize malformed numeric-array
            // payloads for EXIF blob/text tags like UserComment and
            // DeviceSettingDescription. ExifTool effectively collapses these
            // to a meaningless first scalar on XMP re-read, so skip them.
            return true;
        }

        if (tag == 0x0002U || tag == 0x0004U || tag == 0x0014U
            || tag == 0x0016U) {  // GPSLatitude/GPSLongitude/GPSDest*
            std::string gps_coord;
            uint16_t ref_tag = 0U;
            bool is_latitude = false;
            if (tag == 0x0002U) {
                ref_tag     = 0x0001U;
                is_latitude = true;
            } else if (tag == 0x0004U) {
                ref_tag = 0x0003U;
            } else if (tag == 0x0014U) {
                ref_tag     = 0x0013U;
                is_latitude = true;
            } else {
                ref_tag = 0x0015U;
            }
            if (exif_gps_coord_text(arena, entries, ifd, v, ref_tag,
                                    is_latitude, &gps_coord)) {
                return emit_portable_property_text(w, prefix, name, gps_coord);
            }
            // Skip malformed/ambiguous GPS coordinates in portable output.
            return true;
        }

        if (tag == 0x0007U) {  // GPSTimeStamp
            std::string gps_dt;
            if (exif_gps_time_stamp_text(arena, entries, ifd, v, &gps_dt)) {
                return emit_portable_property_text(w, prefix, name, gps_dt);
            }
            // GPSTimeStamp in XMP is a date-time type; when EXIF lacks
            // supporting GPSDateStamp or carries invalid parts, skip it.
            return true;
        }

        if (tag == 0x0006U) {  // GPSAltitude
            URational altitude {};
            if (!first_valid_urational_value(arena, v, &altitude)) {
                return true;
            }
            if (w->profile == XmpPortableProfile::Standard)
                return emit_portable_property(w, prefix, name, arena,
                                              make_urational(altitude.numer,
                                                             altitude.denom));
            double d = 0.0;
            std::string altitude_text;
            if (urational_to_double(altitude, &d) && std::isfinite(d)
                && d >= 0.0 && format_decimal_trimmed(d, 8U, &altitude_text)) {
                return emit_portable_property_text(w, prefix, name,
                                                   altitude_text);
            }
            return true;
        }

        if (tag == 0x0000U && v.kind == MetaValueKind::Array
            && v.elem_type == MetaElementType::U8 && v.count > 0U) {
            const std::span<const std::byte> raw = arena.span(v.data.span);
            if (v.count == 4U && raw.size() == 4U) {
                char buf[16];
                std::snprintf(
                    buf, sizeof(buf), "%u.%u.%u.%u",
                    static_cast<unsigned>(static_cast<uint8_t>(raw[0])),
                    static_cast<unsigned>(static_cast<uint8_t>(raw[1])),
                    static_cast<unsigned>(static_cast<uint8_t>(raw[2])),
                    static_cast<unsigned>(static_cast<uint8_t>(raw[3])));
                return emit_portable_property_text(w, prefix, name, buf);
            }
            return true;
        }

        URational ur {};
        char buf[96];

        if (tag == 0x920AU) {  // FocalLength
            if (!first_valid_urational_value(arena, v, &ur)) {
                return true;
            }
            double d = 0.0;
            if (urational_to_double(ur, &d)) {
                std::snprintf(buf, sizeof(buf), "%.1f mm", d);
                return emit_portable_property_text(w, prefix, name, buf);
            }
            return true;
        }
        if (tag == 0x829DU) {  // FNumber
            if (!first_valid_urational_value(arena, v, &ur)) {
                return true;
            }
            double d = 0.0;
            if (urational_to_double(ur, &d)) {
                std::snprintf(buf, sizeof(buf), "%.1f", d);
                return emit_portable_property_text(w, prefix, name, buf);
            }
            return true;
        }
        if (tag >= 0x9201U && tag <= 0x9205U) {
            if (!portable_apex_value_valid(ifd, tag, v))
                return true;
            if (tag == 0x9202U || tag == 0x9205U) {
                std::snprintf(buf, sizeof(buf), "%u/%u",
                              static_cast<unsigned>(v.data.ur.numer),
                              static_cast<unsigned>(v.data.ur.denom));
            } else {
                // Preserve the wire numerator: -1 means unknown brightness.
                std::snprintf(buf, sizeof(buf), "%d/%d",
                              static_cast<int>(v.data.sr.numer),
                              tag == 0x9203U && v.data.sr.numer == -1
                                  ? 1
                                  : static_cast<int>(v.data.sr.denom));
            }
            return emit_portable_property_text(w, prefix, name, buf);
        }
        if (tag == 0xA404U) {  // DigitalZoomRatio
            if (!first_valid_urational_value(arena, v, &ur)) {
                return true;
            }
            double d = 0.0;
            if (urational_to_double(ur, &d) && std::isfinite(d)) {
                std::snprintf(buf, sizeof(buf), "%.15g", d);
                return emit_portable_property_text(w, prefix, name, buf);
            }
            return true;
        }

        return false;
    }


    struct PortableIndexedProperty final {
        enum class Container : uint8_t {
            Seq,
            Bag,
        };

        std::string_view prefix;
        std::string_view base;
        uint32_t index         = 0U;
        uint32_t order         = 0U;
        const MetaValue* value = nullptr;
        Container container    = Container::Seq;
        bool explicit_index    = false;
        bool empty_container   = false;
    };

    struct PortableLangAltProperty final {
        std::string_view prefix;
        std::string_view base;
        std::string_view lang;
        uint32_t order         = 0U;
        const MetaValue* value = nullptr;
        bool user_comment      = false;
        detail::UserCommentView comment;
    };

    struct PortableStructuredProperty final {
        std::string_view prefix;
        std::string_view base;
        std::string_view child_prefix;
        std::string_view child;
        uint32_t order         = 0U;
        const MetaValue* value = nullptr;
    };

    struct PortableStructuredLangAltProperty final {
        std::string_view prefix;
        std::string_view base;
        std::string_view child_prefix;
        std::string_view child;
        std::string_view lang;
        uint32_t order         = 0U;
        const MetaValue* value = nullptr;
    };

    struct PortableStructuredIndexedProperty final {
        std::string_view prefix;
        std::string_view base;
        std::string_view child_prefix;
        std::string_view child;
        uint32_t index         = 0U;
        uint32_t order         = 0U;
        const MetaValue* value = nullptr;
        PortableIndexedProperty::Container container
            = PortableIndexedProperty::Container::Seq;
    };

    struct PortableStructuredNestedProperty final {
        std::string_view prefix;
        std::string_view base;
        std::string_view child;
        std::string_view grandchild;
        uint32_t order         = 0U;
        uint32_t child_order   = 0U;
        const MetaValue* value = nullptr;
    };

    struct PortableStructuredNestedLangAltProperty final {
        std::string_view prefix;
        std::string_view base;
        std::string_view child;
        std::string_view grandchild;
        std::string_view lang;
        uint32_t order         = 0U;
        uint32_t child_order   = 0U;
        uint32_t array_order   = 0U;
        const MetaValue* value = nullptr;
    };

    struct PortableStructuredNestedIndexedProperty final {
        std::string_view prefix;
        std::string_view base;
        std::string_view child;
        std::string_view grandchild;
        uint32_t index         = 0U;
        uint32_t order         = 0U;
        uint32_t child_order   = 0U;
        uint32_t array_order   = 0U;
        const MetaValue* value = nullptr;
        PortableIndexedProperty::Container container
            = PortableIndexedProperty::Container::Seq;
    };

    struct PortableIndexedStructuredProperty final {
        std::string_view prefix;
        std::string_view base;
        uint32_t item_index = 0U;
        std::string_view child_prefix;
        std::string_view child;
        uint32_t order         = 0U;
        const MetaValue* value = nullptr;
    };

    struct PortableIndexedStructuredLangAltProperty final {
        std::string_view prefix;
        std::string_view base;
        uint32_t item_index = 0U;
        std::string_view child_prefix;
        std::string_view child;
        std::string_view lang;
        uint32_t order         = 0U;
        const MetaValue* value = nullptr;
    };

    struct PortableIndexedStructuredNestedProperty final {
        std::string_view prefix;
        std::string_view base;
        uint32_t item_index = 0U;
        std::string_view child;
        std::string_view grandchild;
        uint32_t order         = 0U;
        const MetaValue* value = nullptr;
    };

    struct PortableIndexedStructuredNestedLangAltProperty final {
        std::string_view prefix;
        std::string_view base;
        uint32_t item_index = 0U;
        std::string_view child;
        std::string_view grandchild;
        std::string_view lang;
        uint32_t order         = 0U;
        const MetaValue* value = nullptr;
    };

    struct PortableIndexedStructuredNestedIndexedProperty final {
        std::string_view prefix;
        std::string_view base;
        uint32_t item_index = 0U;
        std::string_view child;
        std::string_view grandchild;
        uint32_t index         = 0U;
        uint32_t order         = 0U;
        const MetaValue* value = nullptr;
        PortableIndexedProperty::Container container
            = PortableIndexedProperty::Container::Seq;
    };

    struct PortableIndexedStructuredIndexedNestedProperty final {
        std::string_view prefix;
        std::string_view base;
        uint32_t item_index = 0U;
        std::string_view child_prefix;
        std::string_view child;
        uint32_t child_index = 0U;
        std::string_view grandchild;
        uint32_t order         = 0U;
        const MetaValue* value = nullptr;
        PortableIndexedProperty::Container child_container
            = PortableIndexedProperty::Container::Seq;
    };

    struct PortableIndexedStructuredDeepNestedProperty final {
        std::string_view prefix;
        std::string_view base;
        uint32_t item_index = 0U;
        std::string_view child;
        std::string_view grandchild_prefix;
        std::string_view grandchild;
        std::string_view leaf_prefix;
        std::string_view leaf;
        uint32_t order         = 0U;
        const MetaValue* value = nullptr;
    };

    struct PortableIndexedStructuredIndexedProperty final {
        std::string_view prefix;
        std::string_view base;
        uint32_t item_index = 0U;
        std::string_view child_prefix;
        std::string_view child;
        uint32_t index         = 0U;
        uint32_t order         = 0U;
        const MetaValue* value = nullptr;
        PortableIndexedProperty::Container container
            = PortableIndexedProperty::Container::Seq;
    };

    static bool iptc_core_code_bag(std::string_view prefix,
                                   std::string_view name) noexcept
    {
        return prefix == "Iptc4xmpCore"
               && (name == "Scene" || name == "SubjectCode");
    }

    static bool iptc_core_accessibility_text(std::string_view prefix,
                                             std::string_view name) noexcept
    {
        return prefix == "Iptc4xmpCore"
               && (name == "AltTextAccessibility"
                   || name == "ExtDescrAccessibility");
    }

    static bool iptc_extension_bag(std::string_view prefix,
                                   std::string_view name) noexcept
    {
        if (prefix == "plus")
            return name == "ModelReleaseID" || name == "PropertyReleaseID";
        return prefix == "Iptc4xmpExt"
               && (name == "EventId" || name == "ModelAge"
                   || name == "OrganisationInImageCode"
                   || name == "OrganisationInImageName");
    }

    static bool iptc_extension_lang_alt(std::string_view prefix,
                                        std::string_view name) noexcept
    {
        return (prefix == "Iptc4xmpExt" && name == "Event")
               || (prefix == "plus" && name == "OtherConstraints");
    }

    static PortableIndexedProperty::Container
    portable_existing_xmp_indexed_container(std::string_view prefix,
                                            std::string_view name) noexcept
    {
        if (prefix == "dc") {
            if (name == "subject") {
                return PortableIndexedProperty::Container::Bag;
            }
            if (name == "contributor" || name == "language"
                || name == "publisher" || name == "relation"
                || name == "type") {
                return PortableIndexedProperty::Container::Bag;
            }
            if (name == "creator") {
                return PortableIndexedProperty::Container::Seq;
            }
            if (name == "date") {
                return PortableIndexedProperty::Container::Seq;
            }
        }
        if (prefix == "xmp" && (name == "Identifier" || name == "Advisory")) {
            return PortableIndexedProperty::Container::Bag;
        }
        if ((prefix == "xmpRights" && name == "Owner")
            || iptc_extension_bag(prefix, name)
            || iptc_core_code_bag(prefix, name)) {
            return PortableIndexedProperty::Container::Bag;
        }
        if (prefix == "xmpBJ" && name == "JobRef") {
            return PortableIndexedProperty::Container::Bag;
        }
        if (prefix == "xmpTPg" && name == "Fonts") {
            return PortableIndexedProperty::Container::Bag;
        }
        if (prefix == "xmpMM" && (name == "Ingredients" || name == "Pantry")) {
            return PortableIndexedProperty::Container::Bag;
        }
        if (prefix == "xmpDM" && name == "Tracks") {
            return PortableIndexedProperty::Container::Bag;
        }
        if (prefix == "xmpMM" && name == "Manifest") {
            return PortableIndexedProperty::Container::Seq;
        }
        if (prefix == "xmpMM" && name == "Versions") {
            return PortableIndexedProperty::Container::Seq;
        }
        if (prefix == "xmpTPg" && name == "Colorants") {
            return PortableIndexedProperty::Container::Seq;
        }
        if (prefix == "Iptc4xmpExt"
            && (name == "LocationId" || name == "LocationShown"
                || name == "LocationCreated" || name == "PersonInImage"
                || name == "ArtworkOrObject" || name == "PersonInImageWDetails"
                || name == "ProductInImage" || name == "ProductId"
                || name == "AboutCvTerm" || name == "Genre"
                || name == "Contributor" || name == "RegistryId"
                || name == "EmbdEncRightsExpr"
                || name == "LinkedEncRightsExpr")) {
            return PortableIndexedProperty::Container::Bag;
        }
        if (prefix == "Iptc4xmpExt"
            && (name == "Role" || name == "PersonId" || name == "LinkQualifier"
                || name == "AOStylePeriod")) {
            return PortableIndexedProperty::Container::Bag;
        }
        if (prefix == "Iptc4xmpExt"
            && (name == "AOCreator" || name == "AOCreatorId")) {
            return PortableIndexedProperty::Container::Seq;
        }

        if (prefix == "photoshop"
            && (name == "SupplementalCategories" || name == "DocumentAncestors"
                || name == "TextLayers")) {
            return PortableIndexedProperty::Container::Bag;
        }
        if (prefix == "plus" && name == "ImageAlterationConstraints") {
            return PortableIndexedProperty::Container::Bag;
        }
        if (prefix == "lr"
            && (name == "hierarchicalSubject"
                || name == "weightedFlatSubject")) {
            return PortableIndexedProperty::Container::Bag;
        }

        return PortableIndexedProperty::Container::Seq;
    }

    static bool
    portable_property_prefers_lang_alt(std::string_view prefix,
                                       std::string_view name) noexcept
    {
        return (prefix == "dc"
                && (name == "title" || name == "description"
                    || name == "rights"))
               || iptc_core_accessibility_text(prefix, name)
               || iptc_extension_lang_alt(prefix, name)
               || (prefix == "exif" && name == "UserComment");
    }

    static bool portable_existing_xmp_promotes_scalar_to_lang_alt(
        std::string_view prefix, std::string_view name) noexcept
    {
        return portable_property_prefers_lang_alt(prefix, name)
               || (prefix == "xmpRights" && name == "UsageTerms");
    }

    static bool portable_existing_xmp_promotes_scalar_to_indexed(
        std::string_view prefix, std::string_view name) noexcept
    {
        if (iptc_extension_bag(prefix, name))
            return true;
        if (prefix == "dc") {
            return name == "subject" || name == "creator" || name == "language"
                   || name == "contributor" || name == "publisher"
                   || name == "relation" || name == "type" || name == "date";
        }
        if (prefix == "xmp") {
            return name == "Identifier" || name == "Advisory";
        }
        if (prefix == "xmpRights") {
            return name == "Owner";
        }
        if (prefix == "photoshop") {
            return name == "SupplementalCategories";
        }
        if (prefix == "lr") {
            return name == "hierarchicalSubject"
                   || name == "weightedFlatSubject";
        }
        if (prefix == "plus") {
            return name == "ImageAlterationConstraints";
        }
        return iptc_core_code_bag(prefix, name);
    }

    struct PortablePropertyKey final {
        std::string_view prefix;
        std::string_view name;
    };

    struct PortablePropertyKeyHash final {
        size_t operator()(const PortablePropertyKey& key) const noexcept
        {
            const size_t h1 = std::hash<std::string_view> {}(key.prefix);
            const size_t h2 = std::hash<std::string_view> {}(key.name);
            return h1 ^ (h2 + 0x9e3779b9U + (h1 << 6U) + (h1 >> 2U));
        }
    };

    struct PortablePropertyKeyEq final {
        bool operator()(const PortablePropertyKey& a,
                        const PortablePropertyKey& b) const noexcept
        {
            return a.prefix == b.prefix && a.name == b.name;
        }
    };

    enum class PortablePropertyOwner : uint8_t {
        Exif,
        ExistingXmp,
        Iptc,
    };

    enum class PortablePropertyShape : uint8_t {
        Scalar,
        Indexed,
        LangAlt,
        Structured,
        StructuredIndexed,
    };

    static bool standard_existing_xmp_required_base_shape(
        std::string_view prefix, std::string_view name,
        PortablePropertyShape* out_shape) noexcept
    {
        if (!out_shape) {
            return false;
        }
        *out_shape = PortablePropertyShape::Scalar;

        if ((prefix == "exif" || prefix == "exifEX")
            && (name == "SourceExposureTimesOfCompositeImage"
                || name == "CompositeImageExposureTimes")) {
            *out_shape = PortablePropertyShape::Structured;
            return true;
        }
        if (prefix == "exifEX"
            && (name == "DevelopmentType" || name == "LearningOptOutIn")) {
            *out_shape = PortablePropertyShape::Structured;
            return true;
        }
        if ((prefix == "exif" || prefix == "exifEX")
            && (name == "SourceImageNumberOfCompositeImage"
                || name == "CompositeImageCount")) {
            *out_shape = PortablePropertyShape::Indexed;
            return true;
        }
        if (prefix == "exif"
            && (name == "SubjectArea" || name == "SubjectLocation"
                || name == "ComponentsConfiguration")) {
            *out_shape = PortablePropertyShape::Indexed;
            return true;
        }

        if (prefix == "dc"
            && (name == "title" || name == "description" || name == "rights")) {
            *out_shape = PortablePropertyShape::LangAlt;
            return true;
        }

        if ((prefix == "xmpRights" && name == "UsageTerms")
            || iptc_extension_lang_alt(prefix, name)
            || iptc_core_accessibility_text(prefix, name)) {
            *out_shape = PortablePropertyShape::LangAlt;
            return true;
        }

        if ((prefix == "dc"
             && (name == "creator" || name == "subject" || name == "language"
                 || name == "contributor" || name == "publisher"
                 || name == "relation" || name == "type" || name == "date"))
            || (prefix == "xmp" && (name == "Identifier" || name == "Advisory"))
            || (prefix == "xmpRights" && name == "Owner")
            || iptc_extension_bag(prefix, name)
            || iptc_core_code_bag(prefix, name)
            || (prefix == "photoshop" && name == "SupplementalCategories")
            || (prefix == "lr"
                && (name == "hierarchicalSubject"
                    || name == "weightedFlatSubject"))
            || (prefix == "plus" && name == "ImageAlterationConstraints")) {
            *out_shape = PortablePropertyShape::Indexed;
            return true;
        }

        if (prefix == "Iptc4xmpCore"
            && (name == "CreatorContactInfo" || name == "LocationCreated")) {
            *out_shape = PortablePropertyShape::Structured;
            return true;
        }

        if (prefix == "xmpDM"
            && (name == "altTimecode" || name == "beatSpliceParams"
                || name == "duration" || name == "introTime"
                || name == "markers" || name == "outCue" || name == "ProjectRef"
                || name == "relativeTimestamp" || name == "resampleParams"
                || name == "startTimecode" || name == "timeScaleParams"
                || name == "videoAlphaPremultipleColor"
                || name == "videoFrameSize")) {
            *out_shape = PortablePropertyShape::Structured;
            return true;
        }

        if (prefix == "xmpTPg" && name == "MaxPageSize") {
            *out_shape = PortablePropertyShape::Structured;
            return true;
        }

        if (prefix == "xmpMM"
            && (name == "DerivedFrom" || name == "ManagedFrom"
                || name == "RenditionOf")) {
            *out_shape = PortablePropertyShape::Structured;
            return true;
        }

        if ((prefix == "xmpBJ" && name == "JobRef")
            || (prefix == "plus" && name == "Licensee")
            || (prefix == "xmpMM"
                && (name == "History" || name == "Ingredients"
                    || name == "Manifest" || name == "Pantry"
                    || name == "Versions"))
            || (prefix == "xmpDM"
                && (name == "contributedMedia" || name == "Tracks"))
            || (prefix == "xmpTPg"
                && (name == "Colorants" || name == "Fonts"
                    || name == "SwatchGroups"))
            || (prefix == "Iptc4xmpExt"
                && (name == "AboutCvTerm" || name == "ArtworkOrObject"
                    || name == "Contributor" || name == "Creator"
                    || name == "DopesheetLink" || name == "LocationShown"
                    || name == "PersonHeard" || name == "PersonInImageWDetails"
                    || name == "PlanningRef" || name == "ProductInImage"
                    || name == "ShownEvent" || name == "Snapshot"
                    || name == "SupplyChainSource" || name == "TranscriptLink"
                    || name == "VideoShotType"))) {
            *out_shape = PortablePropertyShape::StructuredIndexed;
            return true;
        }

        return false;
    }

    static bool standard_existing_xmp_base_accepts_shape(
        std::string_view prefix, std::string_view name,
        PortablePropertyShape shape) noexcept
    {
        PortablePropertyShape expected = PortablePropertyShape::Scalar;
        if (!standard_existing_xmp_required_base_shape(prefix, name,
                                                       &expected)) {
            return true;
        }
        // The historical flattened representation uses a single structure,
        // while standard XMP uses an rdf:Seq of marker structures.
        if (prefix == "xmpDM" && name == "markers"
            && shape == PortablePropertyShape::StructuredIndexed) {
            return true;
        }
        return expected == shape;
    }

    enum class PortableStructuredChildShape : uint8_t {
        Scalar,
        Indexed,
        LangAlt,
        Resource,
    };

    static bool standard_existing_xmp_required_structured_child_shape(
        std::string_view prefix, std::string_view base,
        std::string_view child_prefix, std::string_view child,
        PortableStructuredChildShape* out_shape,
        bool apply_portable_core_scalar_schema = true) noexcept
    {
        if (!out_shape) {
            return false;
        }
        *out_shape = PortableStructuredChildShape::Scalar;
        if ((prefix == "exif" || prefix == "exifEX")
            && (base == "SourceExposureTimesOfCompositeImage"
                || base == "CompositeImageExposureTimes")
            && (child_prefix.empty() || child_prefix == "exifEX"
                || child_prefix == prefix)
            && child == "Values") {
            *out_shape = PortableStructuredChildShape::Indexed;
            return true;
        }
        if (prefix == "exifEX" && base == "DevelopmentType"
            && (child_prefix.empty() || child_prefix == prefix)
            && (child == "DevelopmentCharacterstic"
                || child == "FactoryDefault")) {
            *out_shape = PortableStructuredChildShape::Scalar;
            return true;
        }
        if (prefix == "exifEX" && base == "LearningOptOutIn"
            && (child_prefix.empty() || child_prefix == prefix)
            && child == "NumberOfSets") {
            *out_shape = PortableStructuredChildShape::Scalar;
            return true;
        }
        if (prefix == "exifEX" && base == "LearningOptOutIn"
            && (child_prefix.empty() || child_prefix == prefix)
            && child == "Values") {
            *out_shape = PortableStructuredChildShape::Indexed;
            return true;
        }


        if (prefix == "xmpTPg" && base == "Fonts" && child_prefix == "stFnt"
            && child == "childFontFiles") {
            *out_shape = PortableStructuredChildShape::Indexed;
            return true;
        }

        if ((child_prefix.empty() || child_prefix == prefix)
            && prefix == "xmpTPg" && base == "SwatchGroups"
            && child == "Colorants") {
            *out_shape = PortableStructuredChildShape::Indexed;
            return true;
        }

        if ((child_prefix.empty() || child_prefix == prefix)
            && prefix == "Iptc4xmpExt" && base == "LocationShown"
            && child == "Address") {
            *out_shape = PortableStructuredChildShape::Resource;
            return true;
        }

        // IPTC Core CreatorContactInfo address/contact members are scalar
        // properties. Similar-looking child paths are not nested resources.
        if (apply_portable_core_scalar_schema
            && (child_prefix.empty() || child_prefix == prefix)
            && prefix == "Iptc4xmpCore" && base == "CreatorContactInfo"
            && (child == "CiAdrExtadr" || child == "CiAdrCity"
                || child == "CiAdrRegion" || child == "CiAdrPcode"
                || child == "CiAdrCtry" || child == "CiTelWork"
                || child == "CiEmailWork" || child == "CiUrlWork")) {
            *out_shape = PortableStructuredChildShape::Scalar;
            return true;
        }

        if ((child_prefix.empty() || child_prefix == prefix)
            && prefix == "Iptc4xmpExt"
            && (base == "LocationShown" || base == "LocationCreated")) {
            if (child == "City" || child == "CountryCode"
                || child == "CountryName" || child == "ProvinceState"
                || child == "WorldRegion") {
                *out_shape = PortableStructuredChildShape::Scalar;
                return true;
            }
            if (child == "LocationName") {
                *out_shape = PortableStructuredChildShape::LangAlt;
                return true;
            }
            if (child == "LocationId") {
                *out_shape = PortableStructuredChildShape::Indexed;
                return true;
            }
        }

        if ((child_prefix.empty() || child_prefix == prefix)
            && prefix == "Iptc4xmpExt" && base == "AboutCvTerm"
            && child == "CvTermName") {
            *out_shape = PortableStructuredChildShape::LangAlt;
            return true;
        }

        if ((child_prefix.empty() || child_prefix == prefix)
            && prefix == "Iptc4xmpExt"
            && (base == "Contributor" || base == "Creator"
                || base == "PlanningRef")) {
            if (child == "Name") {
                *out_shape = PortableStructuredChildShape::LangAlt;
                return true;
            }
            if (child == "Role") {
                *out_shape = PortableStructuredChildShape::Indexed;
                return true;
            }
        }

        if ((child_prefix.empty() || child_prefix == prefix)
            && prefix == "Iptc4xmpExt"
            && (base == "PersonHeard" || base == "ShownEvent"
                || base == "SupplyChainSource" || base == "VideoShotType")) {
            if (child == "Name") {
                *out_shape = PortableStructuredChildShape::LangAlt;
                return true;
            }
        }

        if ((child_prefix.empty() || child_prefix == prefix)
            && prefix == "Iptc4xmpExt" && base == "ArtworkOrObject") {
            if (child == "AOTitle" || child == "AOContentDescription"
                || child == "AOContributionDescription"
                || child == "AOPhysicalDescription") {
                *out_shape = PortableStructuredChildShape::LangAlt;
                return true;
            }
            if (child == "AOCreator" || child == "AOCreatorId"
                || child == "AOStylePeriod") {
                *out_shape = PortableStructuredChildShape::Indexed;
                return true;
            }
        }

        if ((child_prefix.empty() || child_prefix == prefix)
            && prefix == "Iptc4xmpExt" && base == "PersonInImageWDetails") {
            if (child == "PersonName" || child == "PersonDescription") {
                *out_shape = PortableStructuredChildShape::LangAlt;
                return true;
            }
            if (child == "PersonId") {
                *out_shape = PortableStructuredChildShape::Indexed;
                return true;
            }
        }

        if ((child_prefix.empty() || child_prefix == prefix)
            && prefix == "Iptc4xmpExt" && base == "ProductInImage") {
            if (child == "ProductName" || child == "ProductDescription") {
                *out_shape = PortableStructuredChildShape::LangAlt;
                return true;
            }
        }

        if ((child_prefix.empty() || child_prefix == prefix)
            && prefix == "Iptc4xmpExt"
            && (base == "DopesheetLink" || base == "Snapshot"
                || base == "TranscriptLink")
            && child == "LinkQualifier") {
            *out_shape = PortableStructuredChildShape::Indexed;
            return true;
        }

        if (prefix == "Iptc4xmpExt"
            && (base == "LocationShown" || base == "LocationCreated")
            && child_prefix == "xmp" && child == "Identifier") {
            *out_shape = PortableStructuredChildShape::Indexed;
            return true;
        }

        if (prefix == "Iptc4xmpExt"
            && (base == "LocationShown" || base == "LocationCreated")
            && child_prefix == "exif"
            && (child == "GPSLatitude" || child == "GPSLongitude"
                || child == "GPSAltitude" || child == "GPSAltitudeRef")) {
            *out_shape = PortableStructuredChildShape::Scalar;
            return true;
        }

        if (prefix == "xmpMM" && base == "Manifest" && child_prefix == "stMfs"
            && child == "reference") {
            *out_shape = PortableStructuredChildShape::Resource;
            return true;
        }

        if (prefix == "xmpMM" && base == "Versions" && child_prefix == "stVer"
            && child == "event") {
            *out_shape = PortableStructuredChildShape::Resource;
            return true;
        }

        if ((child_prefix.empty() || child_prefix == prefix)
            && prefix == "xmpDM" && base == "beatSpliceParams"
            && child == "riseInTimeDuration") {
            *out_shape = PortableStructuredChildShape::Resource;
            return true;
        }

        if ((child_prefix.empty() || child_prefix == prefix)
            && prefix == "xmpDM" && base == "markers"
            && child == "cuePointParams") {
            *out_shape = PortableStructuredChildShape::Resource;
            return true;
        }

        if ((child_prefix.empty() || child_prefix == prefix)
            && prefix == "xmpDM" && base == "contributedMedia"
            && (child == "duration" || child == "startTime")) {
            *out_shape = PortableStructuredChildShape::Resource;
            return true;
        }

        if ((child_prefix.empty() || child_prefix == prefix)
            && prefix == "xmpDM" && base == "Tracks" && child == "markers") {
            *out_shape = PortableStructuredChildShape::Resource;
            return true;
        }

        return false;
    }

    static bool standard_existing_xmp_structured_child_accepts_shape(
        std::string_view prefix, std::string_view base,
        std::string_view child_prefix, std::string_view child,
        PortableStructuredChildShape shape,
        bool apply_portable_core_scalar_schema = true) noexcept
    {
        PortableStructuredChildShape expected
            = PortableStructuredChildShape::Scalar;
        if (!standard_existing_xmp_required_structured_child_shape(
                prefix, base, child_prefix, child, &expected,
                apply_portable_core_scalar_schema)) {
            return true;
        }
        return expected == shape;
    }

    static bool standard_existing_xmp_flattened_nested_alias(
        std::string_view prefix, std::string_view base, std::string_view child,
        std::string_view grandchild, std::string_view* out_child) noexcept
    {
        if (!out_child) {
            return false;
        }
        *out_child = std::string_view {};

        if (prefix != "Iptc4xmpExt") {
            return false;
        }
        if (base != "LocationShown" && base != "LocationCreated") {
            return false;
        }
        if (child != "Address") {
            return false;
        }
        if (grandchild == "City" || grandchild == "CountryCode"
            || grandchild == "CountryName" || grandchild == "ProvinceState"
            || grandchild == "WorldRegion") {
            *out_child = grandchild;
            return true;
        }

        return false;
    }

    static bool standard_existing_xmp_required_nested_child_shape(
        std::string_view prefix, std::string_view base, std::string_view child,
        std::string_view grandchild,
        PortableStructuredChildShape* out_shape) noexcept
    {
        if (!out_shape) {
            return false;
        }
        *out_shape = PortableStructuredChildShape::Scalar;

        if (prefix == "xmpDM" && base == "Tracks" && child == "markers"
            && grandchild == "cuePointParams") {
            *out_shape = PortableStructuredChildShape::Resource;
            return true;
        }

        return false;
    }

    static bool standard_existing_xmp_nested_child_accepts_shape(
        std::string_view prefix, std::string_view base, std::string_view child,
        std::string_view grandchild,
        PortableStructuredChildShape shape) noexcept
    {
        PortableStructuredChildShape expected
            = PortableStructuredChildShape::Scalar;
        if (!standard_existing_xmp_required_nested_child_shape(
                prefix, base, child, grandchild, &expected)) {
            return true;
        }
        return expected == shape;
    }

    static bool existing_xmp_has_explicit_structured_lang_alt_child(
        const SpanWriter& w, std::string_view prefix, std::string_view base,
        uint32_t item_index, std::string_view child_prefix,
        std::string_view child) noexcept
    {
        return find_portable_explicit_structured_child(
            w.explicit_structured_children,
            PortableExplicitStructuredKind::LangAlt, prefix, base,
            std::numeric_limits<size_t>::max(), item_index, child_prefix, child,
            0U, {}, {}, nullptr);
    }

    static bool existing_xmp_has_explicit_structured_scalar_child(
        const SpanWriter& w, std::string_view prefix, std::string_view base,
        size_t skip_entry_index, uint32_t item_index,
        std::string_view child_prefix, std::string_view child,
        EntryId* out_source_entry = nullptr) noexcept
    {
        return find_portable_explicit_structured_child(
            w.explicit_structured_children,
            PortableExplicitStructuredKind::Scalar, prefix, base,
            skip_entry_index, item_index, child_prefix, child, 0U, {}, {},
            out_source_entry);
    }

    static bool existing_xmp_has_explicit_lang_alt_base(
        const ByteArena& arena, std::span<const PortableCustomNsDecl> decls,
        std::span<const Entry> entries, std::string_view prefix,
        std::string_view base) noexcept
    {
        if (prefix.empty() || base.empty()) {
            return false;
        }

        for (size_t i = 0; i < entries.size(); ++i) {
            const Entry& e = entries[i];
            if (e.key.kind != MetaKeyKind::XmpProperty
                || any(e.flags, EntryFlags::Deleted)) {
                continue;
            }
            const std::string_view ns
                = arena_string(arena, e.key.data.xmp_property.schema_ns);
            std::string_view entry_prefix;
            if (!portable_ns_to_prefix(ns, decls, &entry_prefix)
                || entry_prefix != prefix) {
                continue;
            }

            const std::string_view path
                = arena_string(arena, e.key.data.xmp_property.property_path);
            std::string_view parsed_base;
            std::string_view lang;
            if (!parse_lang_alt_xmp_property_name(path, &parsed_base, &lang)) {
                continue;
            }

            const std::string_view portable_base
                = portable_property_name_for_existing_xmp(prefix, parsed_base);
            if (portable_base == base) {
                return true;
            }
        }

        return false;
    }

    static bool existing_xmp_has_explicit_indexed_base(
        const ByteArena& arena, std::span<const PortableCustomNsDecl> decls,
        std::span<const Entry> entries, std::string_view prefix,
        std::string_view base) noexcept
    {
        if (prefix.empty() || base.empty()) {
            return false;
        }

        for (size_t i = 0; i < entries.size(); ++i) {
            const Entry& e = entries[i];
            // Later carrier collections are tombstoned before serialization.
            if (e.key.kind != MetaKeyKind::XmpProperty
                || (prefix == "dc" && (base == "creator" || base == "subject")
                    && any(e.flags, EntryFlags::Deleted))) {
                continue;
            }
            const std::string_view ns
                = arena_string(arena, e.key.data.xmp_property.schema_ns);
            std::string_view entry_prefix;
            if (!portable_ns_to_prefix(ns, decls, &entry_prefix)
                || entry_prefix != prefix) {
                continue;
            }

            const std::string_view path
                = arena_string(arena, e.key.data.xmp_property.property_path);
            std::string_view parsed_base;
            uint32_t index = 0U;
            if (!parse_indexed_xmp_property_name(path, &parsed_base, &index)) {
                continue;
            }

            const std::string_view portable_base
                = portable_property_name_for_existing_xmp(prefix, parsed_base);
            if (portable_base == base) {
                return true;
            }
        }

        return false;
    }

    static bool existing_xmp_has_explicit_structured_nested_lang_alt_child(
        const SpanWriter& w, std::string_view prefix, std::string_view base,
        uint32_t item_index, std::string_view child,
        std::string_view grandchild) noexcept
    {
        return find_portable_explicit_structured_child(
            w.explicit_structured_children,
            PortableExplicitStructuredKind::NestedLangAlt, prefix, base,
            std::numeric_limits<size_t>::max(), item_index, {}, child, 0U, {},
            grandchild, nullptr);
    }

    static bool existing_xmp_has_explicit_structured_nested_indexed_child(
        const SpanWriter& w, std::string_view prefix, std::string_view base,
        uint32_t item_index, std::string_view child,
        std::string_view grandchild) noexcept
    {
        return find_portable_explicit_structured_child(
            w.explicit_structured_children,
            PortableExplicitStructuredKind::NestedIndexed, prefix, base,
            std::numeric_limits<size_t>::max(), item_index, {}, child, 0U, {},
            grandchild, nullptr);
    }

    static bool existing_xmp_has_explicit_structured_indexed_child(
        const SpanWriter& w, std::string_view prefix, std::string_view base,
        size_t skip_entry_index, uint32_t item_index,
        std::string_view child_prefix, std::string_view child) noexcept
    {
        return find_portable_explicit_structured_child(
            w.explicit_structured_children,
            PortableExplicitStructuredKind::IndexedParent, prefix, base,
            skip_entry_index, item_index, child_prefix, child, 0U, {}, {},
            nullptr);
    }

    static bool existing_xmp_has_explicit_structured_indexed_child_item(
        const SpanWriter& w, std::string_view prefix, std::string_view base,
        size_t skip_entry_index, uint32_t item_index,
        std::string_view child_prefix, std::string_view child,
        uint32_t child_index) noexcept
    {
        if (child_index == 0U)
            return false;
        return find_portable_explicit_structured_child(
            w.explicit_structured_children,
            PortableExplicitStructuredKind::IndexedItem, prefix, base,
            skip_entry_index, item_index, child_prefix, child, child_index, {},
            {}, nullptr);
    }

    static bool
    existing_xmp_has_explicit_indexed_structured_indexed_nested_child(
        const SpanWriter& w, std::string_view prefix, std::string_view base,
        uint32_t item_index, std::string_view child_prefix,
        std::string_view child) noexcept
    {
        if (prefix.empty() || base.empty() || item_index == 0U
            || child.empty()) {
            return false;
        }
        return find_portable_explicit_structured_child(
            w.explicit_structured_children,
            PortableExplicitStructuredKind::IndexedNestedParent, prefix, base,
            std::numeric_limits<size_t>::max(), item_index, child_prefix, child,
            0U, {}, {}, nullptr);
    }

    static bool
    existing_xmp_has_explicit_indexed_structured_indexed_nested_scalar_child(
        const SpanWriter& w, std::string_view prefix, std::string_view base,
        size_t skip_entry_index, uint32_t item_index,
        std::string_view child_prefix, std::string_view child,
        uint32_t child_index, std::string_view grandchild_prefix,
        std::string_view grandchild) noexcept
    {
        if (prefix.empty() || base.empty() || item_index == 0U || child.empty()
            || child_index == 0U || grandchild.empty()) {
            return false;
        }
        return find_portable_explicit_structured_child(
            w.explicit_structured_children,
            PortableExplicitStructuredKind::IndexedNestedScalar, prefix, base,
            skip_entry_index, item_index, child_prefix, child, child_index,
            grandchild_prefix, grandchild, nullptr);
    }

    static bool existing_xmp_has_explicit_structured_nested_scalar_child(
        const SpanWriter& w, std::string_view prefix, std::string_view base,
        size_t skip_entry_index, uint32_t item_index,
        std::string_view child_prefix, std::string_view child,
        std::string_view grandchild_prefix,
        std::string_view grandchild) noexcept
    {
        if (prefix.empty() || base.empty() || child.empty()
            || grandchild.empty()) {
            return false;
        }
        return find_portable_explicit_structured_child(
            w.explicit_structured_children,
            PortableExplicitStructuredKind::NestedScalar, prefix, base,
            skip_entry_index, item_index, child_prefix, child, 0U,
            grandchild_prefix, grandchild, nullptr);
    }

    struct PortablePropertyClaim final {
        PortablePropertyOwner owner = PortablePropertyOwner::Exif;
        PortablePropertyShape shape = PortablePropertyShape::Scalar;
        EntryId source_entry        = kInvalidEntryId;
        // Offsets into the current writer's fixed output. An empty span is
        // never evidence that the serializer represented a value.
        uint32_t offset = 0U;
        uint32_t size   = 0U;

        std::string_view scalar(const SpanWriter& writer) const noexcept
        {
            if (size == 0U || offset > writer.written
                || size > writer.written - offset)
                return {};
            return { reinterpret_cast<const char*>(writer.out.data() + offset),
                     size };
        }
    };

    struct PortableLangAltClaimKey final {
        std::string_view prefix;
        std::string_view name;
        std::string_view lang;
    };

    struct PortableLangAltClaimKeyHash final {
        size_t operator()(const PortableLangAltClaimKey& key) const noexcept
        {
            const size_t h1 = std::hash<std::string_view> {}(key.prefix);
            const size_t h2 = std::hash<std::string_view> {}(key.name);
            const size_t h3 = std::hash<std::string_view> {}(key.lang);
            size_t h        = h1 ^ (h2 + 0x9e3779b9U + (h1 << 6U) + (h1 >> 2U));
            h ^= h3 + 0x9e3779b9U + (h << 6U) + (h >> 2U);
            return h;
        }
    };

    struct PortableLangAltClaimKeyEq final {
        bool operator()(const PortableLangAltClaimKey& a,
                        const PortableLangAltClaimKey& b) const noexcept
        {
            return a.prefix == b.prefix && a.name == b.name && a.lang == b.lang;
        }
    };

    // The raw key here is (schema URI, property path), borrowed from
    // the immutable source. Allocate a group only for repeated paths.
    struct PortablePathGroup final {
        EntryId first = kInvalidEntryId;
        std::vector<EntryId> repeated;

        void add(EntryId id) noexcept
        {
            if (first == kInvalidEntryId) {
                first = id;
                return;
            }
            if (repeated.empty())
                repeated.push_back(first);
            repeated.push_back(id);
        }
    };
    using PortableExistingXmpPathIndex
        = std::unordered_map<PortablePropertyKey, PortablePathGroup,
                             PortablePropertyKeyHash, PortablePropertyKeyEq>;

    struct PortablePropertyClaimMap final
        : std::unordered_map<PortablePropertyKey, PortablePropertyClaim,
                             PortablePropertyKeyHash, PortablePropertyKeyEq> {
        EntryId current_source                           = kInvalidEntryId;
        PortableExistingXmpPathIndex* existing_xmp_paths = nullptr;
        std::vector<detail::IptcUtf8View> iptc_views;
        bool check_iptc_groups = false;
        bool check_lens_group  = false;

        const MetaValue& iptc_value(size_t index,
                                    const Entry& entry) const noexcept
        {
            if (iptc_views.empty())
                return entry.value;
            const auto it = std::lower_bound(iptc_views.begin(),
                                             iptc_views.end(), index);
            return it != iptc_views.end() && it->entry == index ? it->value
                                                                : entry.value;
        }
    };
    void SpanWriter::record_claim_scalar(std::string_view prefix,
                                         std::string_view name,
                                         uint64_t begin) noexcept
    {
        if (tracked_claims->current_source == kInvalidEntryId
            || begin > UINT32_MAX || written - begin > UINT32_MAX)
            return;
        const auto it = tracked_claims->find({ prefix, name });
        if (it == tracked_claims->end()
            || it->second.source_entry != tracked_claims->current_source
            || it->second.shape != PortablePropertyShape::Scalar)
            return;
        it->second.offset = static_cast<uint32_t>(begin);
        it->second.size   = static_cast<uint32_t>(written - begin);
    }

    using PortableLangAltClaimOwnerMap
        = std::unordered_map<PortableLangAltClaimKey, PortablePropertyOwner,
                             PortableLangAltClaimKeyHash,
                             PortableLangAltClaimKeyEq>;
    struct PortablePropertyGeneratedShape final {
        PortablePropertyKey key;
        PortablePropertyShape shape = PortablePropertyShape::Scalar;
    };

    struct PortablePropertyGeneratedShapeHash final {
        size_t operator()(const PortablePropertyGeneratedShape& v) const noexcept
        {
            const size_t h1 = PortablePropertyKeyHash {}(v.key);
            const size_t h2 = static_cast<size_t>(v.shape);
            return h1 ^ (h2 + 0x9e3779b9U + (h1 << 6U) + (h1 >> 2U));
        }
    };

    struct PortablePropertyGeneratedShapeEq final {
        bool operator()(const PortablePropertyGeneratedShape& a,
                        const PortablePropertyGeneratedShape& b) const noexcept
        {
            return PortablePropertyKeyEq {}(a.key, b.key) && a.shape == b.shape;
        }
    };

    using PortablePropertyGeneratedShapeSet
        = std::unordered_set<PortablePropertyGeneratedShape,
                             PortablePropertyGeneratedShapeHash,
                             PortablePropertyGeneratedShapeEq>;

    struct PortableGeneratedLangAltKey final {
        PortablePropertyKey key;
        std::string_view lang;
    };

    struct PortableGeneratedLangAltKeyHash final {
        size_t operator()(const PortableGeneratedLangAltKey& v) const noexcept
        {
            const size_t h1 = PortablePropertyKeyHash {}(v.key);
            const size_t h2 = std::hash<std::string_view> {}(v.lang);
            return h1 ^ (h2 + 0x9e3779b9U + (h1 << 6U) + (h1 >> 2U));
        }
    };

    struct PortableGeneratedLangAltKeyEq final {
        bool operator()(const PortableGeneratedLangAltKey& a,
                        const PortableGeneratedLangAltKey& b) const noexcept
        {
            return PortablePropertyKeyEq {}(a.key, b.key) && a.lang == b.lang;
        }
    };

    using PortableGeneratedLangAltKeySet
        = std::unordered_set<PortableGeneratedLangAltKey,
                             PortableGeneratedLangAltKeyHash,
                             PortableGeneratedLangAltKeyEq>;

    struct PortableStructuredChildClaimKey final {
        std::string_view prefix;
        std::string_view base;
        std::string_view child_prefix;
        std::string_view child;
    };

    struct PortableStructuredChildClaimKeyHash final {
        size_t
        operator()(const PortableStructuredChildClaimKey& v) const noexcept
        {
            const size_t h1 = std::hash<std::string_view> {}(v.prefix);
            const size_t h2 = std::hash<std::string_view> {}(v.base);
            const size_t h3 = std::hash<std::string_view> {}(v.child_prefix);
            const size_t h4 = std::hash<std::string_view> {}(v.child);
            size_t h        = h1 ^ (h2 + 0x9e3779b9U + (h1 << 6U) + (h1 >> 2U));
            h ^= h3 + 0x9e3779b9U + (h << 6U) + (h >> 2U);
            h ^= h4 + 0x9e3779b9U + (h << 6U) + (h >> 2U);
            return h;
        }
    };

    struct PortableStructuredChildClaimKeyEq final {
        bool operator()(const PortableStructuredChildClaimKey& a,
                        const PortableStructuredChildClaimKey& b) const noexcept
        {
            return a.prefix == b.prefix && a.base == b.base
                   && a.child_prefix == b.child_prefix && a.child == b.child;
        }
    };

    struct PortableIndexedStructuredChildClaimKey final {
        std::string_view prefix;
        std::string_view base;
        uint32_t item_index = 0U;
        std::string_view child_prefix;
        std::string_view child;
    };

    struct PortableIndexedStructuredChildClaimKeyHash final {
        size_t operator()(
            const PortableIndexedStructuredChildClaimKey& v) const noexcept
        {
            const size_t h1 = std::hash<std::string_view> {}(v.prefix);
            const size_t h2 = std::hash<std::string_view> {}(v.base);
            const size_t h3 = std::hash<uint32_t> {}(v.item_index);
            const size_t h4 = std::hash<std::string_view> {}(v.child_prefix);
            const size_t h5 = std::hash<std::string_view> {}(v.child);
            size_t h        = h1 ^ (h2 + 0x9e3779b9U + (h1 << 6U) + (h1 >> 2U));
            h ^= h3 + 0x9e3779b9U + (h << 6U) + (h >> 2U);
            h ^= h4 + 0x9e3779b9U + (h << 6U) + (h >> 2U);
            h ^= h5 + 0x9e3779b9U + (h << 6U) + (h >> 2U);
            return h;
        }
    };

    struct PortableIndexedStructuredChildClaimKeyEq final {
        bool operator()(
            const PortableIndexedStructuredChildClaimKey& a,
            const PortableIndexedStructuredChildClaimKey& b) const noexcept
        {
            return a.prefix == b.prefix && a.base == b.base
                   && a.item_index == b.item_index
                   && a.child_prefix == b.child_prefix && a.child == b.child;
        }
    };

    struct PortableStructuredLangAltClaimKey final {
        std::string_view prefix;
        std::string_view base;
        std::string_view child_prefix;
        std::string_view child;
        std::string_view lang;
    };

    struct PortableStructuredLangAltClaimKeyHash final {
        size_t
        operator()(const PortableStructuredLangAltClaimKey& v) const noexcept
        {
            const size_t h1 = PortableStructuredChildClaimKeyHash {}(
                PortableStructuredChildClaimKey { v.prefix, v.base,
                                                  v.child_prefix, v.child });
            const size_t h2 = std::hash<std::string_view> {}(v.lang);
            return h1 ^ (h2 + 0x9e3779b9U + (h1 << 6U) + (h1 >> 2U));
        }
    };

    struct PortableStructuredLangAltClaimKeyEq final {
        bool
        operator()(const PortableStructuredLangAltClaimKey& a,
                   const PortableStructuredLangAltClaimKey& b) const noexcept
        {
            return a.prefix == b.prefix && a.base == b.base
                   && a.child_prefix == b.child_prefix && a.child == b.child
                   && a.lang == b.lang;
        }
    };

    struct PortableIndexedStructuredLangAltClaimKey final {
        std::string_view prefix;
        std::string_view base;
        uint32_t item_index = 0U;
        std::string_view child_prefix;
        std::string_view child;
        std::string_view lang;
    };

    struct PortableIndexedStructuredLangAltClaimKeyHash final {
        size_t operator()(
            const PortableIndexedStructuredLangAltClaimKey& v) const noexcept
        {
            const size_t h1 = PortableIndexedStructuredChildClaimKeyHash {}(
                PortableIndexedStructuredChildClaimKey {
                    v.prefix, v.base, v.item_index, v.child_prefix, v.child });
            const size_t h2 = std::hash<std::string_view> {}(v.lang);
            return h1 ^ (h2 + 0x9e3779b9U + (h1 << 6U) + (h1 >> 2U));
        }
    };

    struct PortableIndexedStructuredLangAltClaimKeyEq final {
        bool operator()(
            const PortableIndexedStructuredLangAltClaimKey& a,
            const PortableIndexedStructuredLangAltClaimKey& b) const noexcept
        {
            return a.prefix == b.prefix && a.base == b.base
                   && a.item_index == b.item_index
                   && a.child_prefix == b.child_prefix && a.child == b.child
                   && a.lang == b.lang;
        }
    };

    using PortableStructuredChildClaimMap = std::unordered_map<
        PortableStructuredChildClaimKey, PortableStructuredChildShape,
        PortableStructuredChildClaimKeyHash, PortableStructuredChildClaimKeyEq>;
    using PortableIndexedStructuredChildClaimMap
        = std::unordered_map<PortableIndexedStructuredChildClaimKey,
                             PortableStructuredChildShape,
                             PortableIndexedStructuredChildClaimKeyHash,
                             PortableIndexedStructuredChildClaimKeyEq>;
    using PortableStructuredLangAltClaimOwnerMap
        = std::unordered_map<PortableStructuredLangAltClaimKey,
                             PortablePropertyOwner,
                             PortableStructuredLangAltClaimKeyHash,
                             PortableStructuredLangAltClaimKeyEq>;
    using PortableIndexedStructuredLangAltClaimOwnerMap
        = std::unordered_map<PortableIndexedStructuredLangAltClaimKey,
                             PortablePropertyOwner,
                             PortableIndexedStructuredLangAltClaimKeyHash,
                             PortableIndexedStructuredLangAltClaimKeyEq>;

    struct PortableStructuredNestedClaimKey final {
        std::string_view prefix;
        std::string_view base;
        std::string_view child;
        std::string_view grandchild;
    };

    struct PortableStructuredNestedClaimKeyHash final {
        size_t
        operator()(const PortableStructuredNestedClaimKey& v) const noexcept
        {
            const size_t h1 = PortableStructuredChildClaimKeyHash {}(
                PortableStructuredChildClaimKey {
                    v.prefix, v.base, std::string_view {}, v.child });
            const size_t h2 = std::hash<std::string_view> {}(v.grandchild);
            return h1 ^ (h2 + 0x9e3779b9U + (h1 << 6U) + (h1 >> 2U));
        }
    };

    struct PortableStructuredNestedClaimKeyEq final {
        bool operator()(const PortableStructuredNestedClaimKey& a,
                        const PortableStructuredNestedClaimKey& b) const noexcept
        {
            return a.prefix == b.prefix && a.base == b.base
                   && a.child == b.child && a.grandchild == b.grandchild;
        }
    };

    struct PortableIndexedStructuredNestedClaimKey final {
        std::string_view prefix;
        std::string_view base;
        uint32_t item_index = 0U;
        std::string_view child;
        std::string_view grandchild;
    };

    struct PortableIndexedStructuredNestedClaimKeyHash final {
        size_t operator()(
            const PortableIndexedStructuredNestedClaimKey& v) const noexcept
        {
            const size_t h1 = PortableIndexedStructuredChildClaimKeyHash {}(
                PortableIndexedStructuredChildClaimKey {
                    v.prefix, v.base, v.item_index, std::string_view {},
                    v.child });
            const size_t h2 = std::hash<std::string_view> {}(v.grandchild);
            return h1 ^ (h2 + 0x9e3779b9U + (h1 << 6U) + (h1 >> 2U));
        }
    };

    struct PortableIndexedStructuredNestedClaimKeyEq final {
        bool operator()(
            const PortableIndexedStructuredNestedClaimKey& a,
            const PortableIndexedStructuredNestedClaimKey& b) const noexcept
        {
            return a.prefix == b.prefix && a.base == b.base
                   && a.item_index == b.item_index && a.child == b.child
                   && a.grandchild == b.grandchild;
        }
    };

    using PortableStructuredNestedClaimOwnerMap
        = std::unordered_map<PortableStructuredNestedClaimKey,
                             PortablePropertyOwner,
                             PortableStructuredNestedClaimKeyHash,
                             PortableStructuredNestedClaimKeyEq>;
    using PortableIndexedStructuredNestedClaimOwnerMap
        = std::unordered_map<PortableIndexedStructuredNestedClaimKey,
                             PortablePropertyOwner,
                             PortableIndexedStructuredNestedClaimKeyHash,
                             PortableIndexedStructuredNestedClaimKeyEq>;

    using PortableStructuredNestedChildClaimMap
        = std::unordered_map<PortableStructuredNestedClaimKey,
                             PortableStructuredChildShape,
                             PortableStructuredNestedClaimKeyHash,
                             PortableStructuredNestedClaimKeyEq>;
    using PortableIndexedStructuredNestedChildClaimMap
        = std::unordered_map<PortableIndexedStructuredNestedClaimKey,
                             PortableStructuredChildShape,
                             PortableIndexedStructuredNestedClaimKeyHash,
                             PortableIndexedStructuredNestedClaimKeyEq>;

    struct PortableIndexedStructuredIndexedNestedClaimKey final {
        std::string_view prefix;
        std::string_view base;
        uint32_t item_index = 0U;
        std::string_view child_prefix;
        std::string_view child;
        uint32_t child_index = 0U;
        std::string_view grandchild;
    };

    struct PortableIndexedStructuredIndexedNestedClaimKeyHash final {
        size_t
        operator()(const PortableIndexedStructuredIndexedNestedClaimKey& v)
            const noexcept
        {
            const size_t h1 = PortableIndexedStructuredChildClaimKeyHash {}(
                PortableIndexedStructuredChildClaimKey {
                    v.prefix, v.base, v.item_index, v.child_prefix, v.child });
            const size_t h2 = std::hash<uint32_t> {}(v.child_index);
            const size_t h3 = std::hash<std::string_view> {}(v.grandchild);
            size_t h        = h1 ^ (h2 + 0x9e3779b9U + (h1 << 6U) + (h1 >> 2U));
            h ^= h3 + 0x9e3779b9U + (h << 6U) + (h >> 2U);
            return h;
        }
    };

    struct PortableIndexedStructuredIndexedNestedClaimKeyEq final {
        bool operator()(const PortableIndexedStructuredIndexedNestedClaimKey& a,
                        const PortableIndexedStructuredIndexedNestedClaimKey& b)
            const noexcept
        {
            return a.prefix == b.prefix && a.base == b.base
                   && a.item_index == b.item_index
                   && a.child_prefix == b.child_prefix && a.child == b.child
                   && a.child_index == b.child_index
                   && a.grandchild == b.grandchild;
        }
    };

    using PortableIndexedStructuredIndexedNestedClaimOwnerMap
        = std::unordered_map<PortableIndexedStructuredIndexedNestedClaimKey,
                             PortablePropertyOwner,
                             PortableIndexedStructuredIndexedNestedClaimKeyHash,
                             PortableIndexedStructuredIndexedNestedClaimKeyEq>;
    using PortableIndexedStructuredIndexedNestedChildClaimMap
        = std::unordered_map<PortableIndexedStructuredIndexedNestedClaimKey,
                             PortableStructuredChildShape,
                             PortableIndexedStructuredIndexedNestedClaimKeyHash,
                             PortableIndexedStructuredIndexedNestedClaimKeyEq>;

    struct PortableIndexedStructuredDeepNestedClaimKey final {
        std::string_view prefix;
        std::string_view base;
        uint32_t item_index = 0U;
        std::string_view child;
        std::string_view grandchild_prefix;
        std::string_view grandchild;
        std::string_view leaf_prefix;
        std::string_view leaf;
    };

    struct PortableIndexedStructuredDeepNestedClaimKeyHash final {
        size_t operator()(
            const PortableIndexedStructuredDeepNestedClaimKey& v) const noexcept
        {
            const size_t h1 = PortableIndexedStructuredNestedClaimKeyHash {}(
                PortableIndexedStructuredNestedClaimKey {
                    v.prefix, v.base, v.item_index, v.child, v.grandchild });
            const size_t h2 = std::hash<std::string_view> {}(
                v.grandchild_prefix);
            const size_t h3 = std::hash<std::string_view> {}(v.leaf_prefix);
            const size_t h4 = std::hash<std::string_view> {}(v.leaf);
            size_t h        = h1 ^ (h2 + 0x9e3779b9U + (h1 << 6U) + (h1 >> 2U));
            h ^= h3 + 0x9e3779b9U + (h << 6U) + (h >> 2U);
            h ^= h4 + 0x9e3779b9U + (h << 6U) + (h >> 2U);
            return h;
        }
    };

    struct PortableIndexedStructuredDeepNestedClaimKeyEq final {
        bool operator()(
            const PortableIndexedStructuredDeepNestedClaimKey& a,
            const PortableIndexedStructuredDeepNestedClaimKey& b) const noexcept
        {
            return a.prefix == b.prefix && a.base == b.base
                   && a.item_index == b.item_index && a.child == b.child
                   && a.grandchild_prefix == b.grandchild_prefix
                   && a.grandchild == b.grandchild
                   && a.leaf_prefix == b.leaf_prefix && a.leaf == b.leaf;
        }
    };

    using PortableIndexedStructuredDeepNestedClaimOwnerMap
        = std::unordered_map<PortableIndexedStructuredDeepNestedClaimKey,
                             PortablePropertyOwner,
                             PortableIndexedStructuredDeepNestedClaimKeyHash,
                             PortableIndexedStructuredDeepNestedClaimKeyEq>;

    struct PortableStructuredNestedLangAltClaimKey final {
        std::string_view prefix;
        std::string_view base;
        std::string_view child;
        std::string_view grandchild;
        std::string_view lang;
    };

    struct PortableStructuredNestedLangAltClaimKeyHash final {
        size_t operator()(
            const PortableStructuredNestedLangAltClaimKey& v) const noexcept
        {
            const size_t h1 = PortableStructuredNestedClaimKeyHash {}(
                PortableStructuredNestedClaimKey { v.prefix, v.base, v.child,
                                                   v.grandchild });
            const size_t h2 = std::hash<std::string_view> {}(v.lang);
            return h1 ^ (h2 + 0x9e3779b9U + (h1 << 6U) + (h1 >> 2U));
        }
    };

    struct PortableStructuredNestedLangAltClaimKeyEq final {
        bool operator()(
            const PortableStructuredNestedLangAltClaimKey& a,
            const PortableStructuredNestedLangAltClaimKey& b) const noexcept
        {
            return a.prefix == b.prefix && a.base == b.base
                   && a.child == b.child && a.grandchild == b.grandchild
                   && a.lang == b.lang;
        }
    };

    struct PortableIndexedStructuredNestedLangAltClaimKey final {
        std::string_view prefix;
        std::string_view base;
        uint32_t item_index = 0U;
        std::string_view child;
        std::string_view grandchild;
        std::string_view lang;
    };

    struct PortableIndexedStructuredNestedLangAltClaimKeyHash final {
        size_t
        operator()(const PortableIndexedStructuredNestedLangAltClaimKey& v)
            const noexcept
        {
            const size_t h1 = PortableIndexedStructuredNestedClaimKeyHash {}(
                PortableIndexedStructuredNestedClaimKey {
                    v.prefix, v.base, v.item_index, v.child, v.grandchild });
            const size_t h2 = std::hash<std::string_view> {}(v.lang);
            return h1 ^ (h2 + 0x9e3779b9U + (h1 << 6U) + (h1 >> 2U));
        }
    };

    struct PortableIndexedStructuredNestedLangAltClaimKeyEq final {
        bool operator()(const PortableIndexedStructuredNestedLangAltClaimKey& a,
                        const PortableIndexedStructuredNestedLangAltClaimKey& b)
            const noexcept
        {
            return a.prefix == b.prefix && a.base == b.base
                   && a.item_index == b.item_index && a.child == b.child
                   && a.grandchild == b.grandchild && a.lang == b.lang;
        }
    };

    using PortableStructuredNestedLangAltClaimOwnerMap
        = std::unordered_map<PortableStructuredNestedLangAltClaimKey,
                             PortablePropertyOwner,
                             PortableStructuredNestedLangAltClaimKeyHash,
                             PortableStructuredNestedLangAltClaimKeyEq>;
    using PortableIndexedStructuredNestedLangAltClaimOwnerMap
        = std::unordered_map<PortableIndexedStructuredNestedLangAltClaimKey,
                             PortablePropertyOwner,
                             PortableIndexedStructuredNestedLangAltClaimKeyHash,
                             PortableIndexedStructuredNestedLangAltClaimKeyEq>;

    static bool portable_property_shape_is_present(
        const PortablePropertyGeneratedShapeSet* keys, std::string_view prefix,
        std::string_view name, PortablePropertyShape shape) noexcept
    {
        if (!keys || prefix.empty() || name.empty()) {
            return false;
        }
        return keys->find(PortablePropertyGeneratedShape {
                   PortablePropertyKey { prefix, name }, shape })
               != keys->end();
    }

    static bool portable_generated_lang_alt_is_present(
        const PortableGeneratedLangAltKeySet* keys, std::string_view prefix,
        std::string_view name, std::string_view lang) noexcept
    {
        if (!keys || prefix.empty() || name.empty() || lang.empty()) {
            return false;
        }
        return keys->find(PortableGeneratedLangAltKey {
                   PortablePropertyKey { prefix, name }, lang })
               != keys->end();
    }

    static bool claim_portable_property_key(PortablePropertyClaimMap* claims,
                                            std::string_view prefix,
                                            std::string_view name,
                                            PortablePropertyOwner owner,
                                            PortablePropertyShape shape,
                                            bool* out_new_claim) noexcept
    {
        if (!claims || prefix.empty() || name.empty() || !out_new_claim) {
            return false;
        }

        *out_new_claim = false;
        const PortablePropertyKey key { prefix, name };
        const PortablePropertyClaimMap::const_iterator it = claims->find(key);
        if (it == claims->end()) {
            (*claims)[key] = PortablePropertyClaim { owner, shape,
                                                     claims->current_source };
            *out_new_claim = true;
            return true;
        }

        return it->second.owner == owner && it->second.shape == shape;
    }

    static bool portable_unsigned_decimal_text(const ByteArena& arena,
                                               const MetaValue& value,
                                               uint64_t* out) noexcept
    {
        if (!out
            || (value.kind != MetaValueKind::Text
                && value.kind != MetaValueKind::Bytes))
            return false;
        const std::span<const std::byte> raw = arena.span(value.data.span);
        std::string_view text(reinterpret_cast<const char*>(raw.data()),
                              raw.size());
        (void)trim_ascii_nuls_and_spaces(text, &text);
        if (text.empty())
            return false;
        uint64_t parsed = 0U;
        for (const char c : text) {
            if (c < '0' || c > '9')
                return false;
            const uint64_t digit = static_cast<uint64_t>(c - '0');
            if (parsed > (UINT64_MAX - digit) / 10U)
                return false;
            parsed = parsed * 10U + digit;
        }
        *out = parsed;
        return true;
    }

    // Handle compatibility output re-read as XMP. Never promote an arbitrary
    // label to a number or reinterpret a high sensitivity as an ISO speed.
    struct PortableIntegerRange final {
        uint32_t first = 0U;
        uint32_t last  = 0U;
    };

    static PortableIntegerRange
    portable_standard_integer_range(std::string_view prefix,
                                    std::string_view property) noexcept
    {
        if (prefix == "exif") {
            if (property == "ColorSpace" || property == "FocalLengthIn35mmFilm")
                return { 0U, UINT16_MAX };
            if (property == "PixelXDimension" || property == "PixelYDimension")
                return { 1U, UINT32_MAX };
        } else if (prefix == "tiff") {
            if (property == "ImageWidth" || property == "ImageLength")
                return { 1U, UINT32_MAX };
        } else if (prefix == "exifEX") {
            if (property == "PhotographicSensitivity")
                return { 1U, UINT16_MAX };
            if (property == "SensitivityType")
                return { 0U, 7U };
            if (property == "ISOSpeed" || property == "RecommendedExposureIndex"
                || property == "StandardOutputSensitivity"
                || property == "ISOSpeedLatitudeyyy"
                || property == "ISOSpeedLatitudezzz")
                return { 1U, UINT32_MAX };
        }
        return {};
    }

    static bool portable_existing_integer(const ByteArena& arena,
                                          const MetaValue& value,
                                          std::string_view name,
                                          uint64_t* out) noexcept
    {
        if (scalar_u64_value(value, out))
            return value.count == 1U;
        if (value.kind == MetaValueKind::Text
            && (value.text_encoding == TextEncoding::Utf16LE
                || value.text_encoding == TextEncoding::Utf16BE))
            return false;
        if (portable_unsigned_decimal_text(arena, value, out))
            return true;
        if (name != "ColorSpace"
            || (value.kind != MetaValueKind::Text
                && value.kind != MetaValueKind::Bytes))
            return false;
        std::string_view label;
        if (!trim_ascii_nuls_and_spaces(arena_string(arena, value.data.span),
                                        &label))
            return false;
        for (uint32_t code : { 1U, 2U, 65535U }) {
            if (label
                == portable_enum_text_override(
                    "exif", 0xA001U, code, XmpPortableProfile::Compatibility)) {
                *out = code;
                return true;
            }
        }
        return false;
    }

    static bool portable_fraction_text(const ByteArena& arena,
                                       const MetaValue& value,
                                       bool allow_negative, int64_t* numerator,
                                       uint64_t* denominator) noexcept
    {
        if ((value.kind != MetaValueKind::Text
             && value.kind != MetaValueKind::Bytes)
            || (value.kind == MetaValueKind::Text
                && (value.text_encoding == TextEncoding::Utf16LE
                    || value.text_encoding == TextEncoding::Utf16BE)))
            return false;
        std::string_view text = arena_string(arena, value.data.span);
        if (text.size() != value.count || text.size() != value.data.span.size)
            return false;
        (void)trim_ascii_nuls_and_spaces(text, &text);
        detail::capture::ExactRatio ratio;
        if (text.find('/') == std::string_view::npos
            || detail::capture::parse_exact_ratio(text, allow_negative, &ratio,
                                                  false)
                   != detail::capture::NumericParseStatus::Ok
            || ratio.numerator > UINT32_MAX || ratio.denominator > UINT32_MAX)
            return false;
        *numerator = static_cast<int64_t>(ratio.numerator);
        if (ratio.negative)
            *numerator = -*numerator;
        *denominator = ratio.denominator;
        return true;
    }

    static bool portable_values_same_meaning(const ByteArena& arena,
                                             const Entry& left,
                                             const Entry& right) noexcept
    {
        const MetaValue& a = left.value;
        const MetaValue& b = right.value;
        uint64_t ua        = 0U;
        uint64_t ub        = 0U;
        if (a.kind == MetaValueKind::Scalar && b.kind == MetaValueKind::Scalar
            && a.count == 1U && b.count == 1U) {
            if (scalar_u64_value(a, &ua) && scalar_u64_value(b, &ub))
                return ua == ub;
            if (a.elem_type != b.elem_type)
                return false;
            switch (a.elem_type) {
            case MetaElementType::F32:
                return a.data.f32_bits == b.data.f32_bits;
            case MetaElementType::F64:
                return a.data.f64_bits == b.data.f64_bits;
            case MetaElementType::URational:
                if (a.data.ur.denom == 0U || b.data.ur.denom == 0U)
                    return false;
                return static_cast<uint64_t>(a.data.ur.numer) * b.data.ur.denom
                       == static_cast<uint64_t>(b.data.ur.numer)
                              * a.data.ur.denom;
            case MetaElementType::SRational:
                if (a.data.sr.denom == 0 || b.data.sr.denom == 0)
                    return false;
                return static_cast<int64_t>(a.data.sr.numer) * b.data.sr.denom
                       == static_cast<int64_t>(b.data.sr.numer)
                              * a.data.sr.denom;
            case MetaElementType::I8:
            case MetaElementType::I16:
            case MetaElementType::I32:
            case MetaElementType::I64: return a.data.i64 == b.data.i64;
            case MetaElementType::U8:
            case MetaElementType::U16:
            case MetaElementType::U32:
            case MetaElementType::U64: return a.data.u64 == b.data.u64;
            }
        }
        uint64_t numeric = 0U;
        if (scalar_u64_value(a, &numeric)
            && portable_unsigned_decimal_text(arena, b, &ub))
            return numeric == ub;
        if (portable_unsigned_decimal_text(arena, a, &ua)
            && scalar_u64_value(b, &numeric))
            return ua == numeric;
        int64_t text_numerator    = 0;
        uint64_t text_denominator = 0U;
        if (a.kind == MetaValueKind::Scalar && a.count == 1U
            && a.elem_type == MetaElementType::SRational && a.data.sr.denom > 0
            && portable_fraction_text(arena, b, true, &text_numerator,
                                      &text_denominator)) {
            return static_cast<int64_t>(a.data.sr.numer)
                       * static_cast<int64_t>(text_denominator)
                   == text_numerator * a.data.sr.denom;
        }
        if (b.kind == MetaValueKind::Scalar && b.count == 1U
            && b.elem_type == MetaElementType::SRational && b.data.sr.denom > 0
            && portable_fraction_text(arena, a, true, &text_numerator,
                                      &text_denominator)) {
            return static_cast<int64_t>(b.data.sr.numer)
                       * static_cast<int64_t>(text_denominator)
                   == text_numerator * b.data.sr.denom;
        }
        if (a.kind == MetaValueKind::Scalar && a.count == 1U
            && a.elem_type == MetaElementType::URational && a.data.ur.denom > 0U
            && portable_fraction_text(arena, b, false, &text_numerator,
                                      &text_denominator)) {
            return static_cast<uint64_t>(a.data.ur.numer) * text_denominator
                   == static_cast<uint64_t>(text_numerator) * a.data.ur.denom;
        }
        if (b.kind == MetaValueKind::Scalar && b.count == 1U
            && b.elem_type == MetaElementType::URational && b.data.ur.denom > 0U
            && portable_fraction_text(arena, a, false, &text_numerator,
                                      &text_denominator)) {
            return static_cast<uint64_t>(b.data.ur.numer) * text_denominator
                   == static_cast<uint64_t>(text_numerator) * b.data.ur.denom;
        }
        if ((a.kind == MetaValueKind::Text || a.kind == MetaValueKind::Bytes)
            && (b.kind == MetaValueKind::Text
                || b.kind == MetaValueKind::Bytes)) {
            const std::span<const std::byte> a_bytes = arena.span(a.data.span);
            const std::span<const std::byte> b_bytes = arena.span(b.data.span);
            return a_bytes.size() == b_bytes.size()
                   && (a_bytes.empty()
                       || std::memcmp(a_bytes.data(), b_bytes.data(),
                                      a_bytes.size())
                              == 0);
        }
        return false;
    }

    static bool matches_emitted_scalar(const ByteArena& arena,
                                       const Entry& entry,
                                       std::string_view emitted) noexcept
    {
        // Compare plain text only. Encoded XML entity spellings must not
        // compare equal to the literal characters in a second property.
        if (emitted.empty()
            || any(entry.flags, EntryFlags::Truncated | EntryFlags::Unreadable))
            return false;
        const MetaValue& value = entry.value;
        if ((value.kind != MetaValueKind::Text
             && value.kind != MetaValueKind::Bytes)
            || (value.kind == MetaValueKind::Text
                && (value.text_encoding == TextEncoding::Utf16LE
                    || value.text_encoding == TextEncoding::Utf16BE))
            || value.count != emitted.size()
            || value.data.span.size != emitted.size())
            return false;
        return emitted.find('&') == std::string_view::npos
               && arena_string(arena, value.data.span) == emitted;
    }

    static std::string_view
    portable_iptc_mirror_text(const ByteArena& arena,
                              const MetaValue& value) noexcept
    {
        if (value.kind != MetaValueKind::Text
            && value.kind != MetaValueKind::Bytes)
            return {};
        if (value.count == 0U || value.count != value.data.span.size)
            return {};
        const auto text = arena_string(arena, value.data.span);
        if (text.size() != value.count)
            return {};
        if (value.kind == MetaValueKind::Bytes
            || value.text_encoding == TextEncoding::Ascii) {
            if (!bytes_are_ascii_text(arena.span(value.data.span)))
                return {};
        } else if (value.text_encoding != TextEncoding::Utf8) {
            return {};
        }
        return detail::metadata_logical_text_is_valid(text)
                   ? text
                   : std::string_view {};
    }

    static bool iptc_mirrors_xmp(const ByteArena& arena,
                                 const MetaValue& iptc_value, const Entry& iptc,
                                 const Entry& xmp) noexcept
    {
        if (any(iptc.flags | xmp.flags,
                EntryFlags::Truncated | EntryFlags::Unreadable))
            return false;
        const auto text = portable_iptc_mirror_text(arena, iptc_value);
        return !text.empty()
               && text == portable_iptc_mirror_text(arena, xmp.value);
    }

    static bool exposure_ratio_property(std::string_view name,
                                        bool* is_signed) noexcept
    {
        *is_signed = name == "ShutterSpeedValue" || name == "BrightnessValue"
                     || name == "ExposureBiasValue"
                     || name == "ExposureCompensation";
        return *is_signed || name == "ExposureTime" || name == "FNumber"
               || name == "ApertureValue" || name == "MaxApertureValue";
    }

    static bool
    parse_projection_ratio(std::string_view text, bool is_signed,
                           detail::capture::ExactRatio* ratio) noexcept
    {
        // Compare only exact values representable by the camera field.
        // Do not round decimal stops or admit a display unit such as "EV".
        if (text.find_first_of("eE") != std::string_view::npos
            || detail::capture::parse_exact_ratio(text, is_signed, ratio)
                   != detail::capture::NumericParseStatus::Ok)
            return false;
        if (is_signed)
            return ratio->denominator <= INT32_MAX
                   && ratio->numerator
                          <= (ratio->negative ? 2147483648ULL : 2147483647ULL);
        return ratio->numerator <= UINT32_MAX
               && ratio->denominator <= UINT32_MAX;
    }

    static bool matches_exposure_ratio(const ByteArena& arena,
                                       const MetaValue& other,
                                       std::string_view emitted,
                                       bool is_signed) noexcept
    {
        using detail::capture::ExactRatio;
        ExactRatio winner;
        if (!parse_projection_ratio(emitted, is_signed, &winner))
            return false;
        if (other.kind == MetaValueKind::Scalar && other.count == 1U) {
            if (is_signed && other.elem_type == MetaElementType::SRational
                && other.data.sr.denom > 0) {
                int64_t value = static_cast<int64_t>(winner.numerator);
                if (winner.negative)
                    value = -value;
                return value * other.data.sr.denom
                       == static_cast<int64_t>(other.data.sr.numer)
                              * static_cast<int64_t>(winner.denominator);
            }
            return !is_signed && other.elem_type == MetaElementType::URational
                   && other.data.ur.denom != 0U
                   && winner.numerator * other.data.ur.denom
                          == winner.denominator * other.data.ur.numer;
        }
        ExactRatio candidate;
        std::string_view text;
        return detail::native_ascii_view(arena, other, &text)
               && parse_projection_ratio(text, is_signed, &candidate)
               && winner.negative == candidate.negative
               && winner.numerator == candidate.numerator
               && winner.denominator == candidate.denominator;
    }

    static bool matches_camera_date(const ByteArena& arena,
                                    const MetaValue& value,
                                    std::string_view emitted) noexcept
    {
        std::string normalized;
        PortableDateSuffix supplied;
        if (!normalize_portable_exif_date(arena, value, &normalized, &supplied))
            return false;
        if (normalized == emitted)
            return true;
        std::string output;
        PortableDateSuffix written;
        return exif_date_text_to_xmp(emitted, &output, &written)
               && output.compare(0U, 19U, normalized, 0U, 19U) == 0
               && written.fraction.size() >= supplied.fraction.size()
               && portable_fractions_equal(written.fraction, supplied.fraction)
               && portable_zones_equal(written.zone, supplied.zone);
    }

    // Some packets separate all four EXIF version digits with dots.
    // Check the digits individually. A decimal or a label is not a version.
    static bool matches_camera_version(const ByteArena& arena,
                                       const MetaValue& other,
                                       std::string_view emitted) noexcept
    {
        std::string_view text;
        if (other.kind == MetaValueKind::Bytes && other.count == 4U)
            text = arena_string(arena, other.data.span);
        else if (!detail::native_ascii_view(arena, other, &text))
            return false;
        if (emitted.size() == 7U)
            std::swap(text, emitted);
        if (emitted.size() != 4U || text.size() != 7U)
            return false;
        for (size_t i = 0U; i < 4U; ++i) {
            if (emitted[i] < '0' || emitted[i] > '9'
                || (i != 0U && text[2U * i - 1U] != '.')
                || text[2U * i] != emitted[i])
                return false;
        }
        return true;
    }

    static void record_portable_claim_outcome(
        SpanWriter* w, size_t entry_index, const ByteArena& arena,
        std::span<const Entry> entries, const PortablePropertyClaimMap& claims,
        std::string_view prefix, std::string_view name) noexcept
    {
        if (!w || entry_index >= entries.size() || prefix.empty()
            || name.empty() || entry_index >= w->projection_outcomes.size()
            || w->projection_outcomes[entry_index]
                   != detail::ProjectionOutcome::Unmapped) {
            return;
        }
        const auto it = claims.find(PortablePropertyKey { prefix, name });
        if (it == claims.end() || it->second.source_entry == kInvalidEntryId
            || it->second.source_entry >= entries.size()
            || it->second.source_entry == static_cast<EntryId>(entry_index)) {
            return;
        }
        const Entry& source = entries[it->second.source_entry];
        const Entry& other  = entries[entry_index];
        if (any(source.flags | other.flags,
                EntryFlags::Truncated | EntryFlags::Unreadable)) {
            w->record_projection(entry_index,
                                 detail::ProjectionOutcome::Conflict);
            return;
        }
        bool same           = false;
        if (other.key.kind == MetaKeyKind::IptcDataset
            && source.key.kind == MetaKeyKind::XmpProperty)
            same = iptc_mirrors_xmp(arena,
                                    claims.iptc_value(entry_index, other),
                                    other, source);
        else if (source.key.kind == MetaKeyKind::IptcDataset
                 && other.key.kind == MetaKeyKind::XmpProperty)
            same = iptc_mirrors_xmp(arena,
                                    claims.iptc_value(it->second.source_entry,
                                                      source),
                                    source, other);
        else
            same = portable_values_same_meaning(arena, source, other);
        const auto emitted = it->second.scalar(*w);
        if (!same && !emitted.empty() && source.key.kind == MetaKeyKind::ExifTag
            && other.key.kind == MetaKeyKind::XmpProperty)
            same = matches_emitted_scalar(arena, other, emitted);
        if (!same && !emitted.empty()
            && source.key.kind != MetaKeyKind::IptcDataset
            && other.key.kind != MetaKeyKind::IptcDataset) {
            bool is_signed = false;
            if (prefix == "exif" && exposure_ratio_property(name, &is_signed))
                same = matches_exposure_ratio(arena, other.value, emitted,
                                              is_signed);
            else if (prefix == "exif"
                     && (name == "ExifVersion" || name == "FlashpixVersion"))
                same = matches_camera_version(arena, other.value, emitted);
            else if (other.key.kind == MetaKeyKind::XmpProperty
                     && ((prefix == "xmp"
                          && (name == "ModifyDate" || name == "CreateDate"))
                         || (prefix == "exif"
                             && (name == "DateTimeOriginal"
                                 || name == "DateTimeDigitized"))
                         || (prefix == "tiff" && name == "DateTime")))
                same = matches_camera_date(arena, other.value, emitted);
            else if (prefix == "tiff" && (name == "Make" || name == "Model")
                     && source.key.kind != other.key.kind) {
                // Compare the logical names before XML escaping. In particular,
                // a literal ampersand is distinct from the characters "&amp;".
                const bool generated = source.key.kind == MetaKeyKind::ExifTag;
                const auto identity  = detail::padded_camera_identity_value(
                    arena, generated ? source : other, true);
                const MetaValue& existing = generated ? other.value
                                                      : source.value;
                std::string_view text;
                same = identity.kind == MetaValueKind::Text
                       && detail::native_ascii_view(arena, existing, &text)
                       && arena_string(arena, identity.data.span) == text;
            }
        }
        if (!same && w->profile == XmpPortableProfile::Standard
            && portable_standard_integer_range(prefix, name).last) {
            uint64_t a = 0U;
            uint64_t b = 0U;
            same = portable_existing_integer(arena, source.value, name, &a)
                   && portable_existing_integer(arena, other.value, name, &b)
                   && a == b;
        }
        w->record_projection(entry_index,
                             same ? detail::ProjectionOutcome::Equivalent
                                  : detail::ProjectionOutcome::Conflict);
    }

    static bool lens_member_equal(const ByteArena& arena, URational expected,
                                  const MetaValue& value) noexcept
    {
        if (value.kind == MetaValueKind::Scalar && value.count == 1U
            && value.elem_type == MetaElementType::URational) {
            const URational actual = value.data.ur;
            if (!expected.denom || !actual.denom)
                return expected.denom == 0U && actual.denom == 0U
                       && actual.numer == 0U;
            return static_cast<uint64_t>(expected.numer) * actual.denom
                   == static_cast<uint64_t>(actual.numer) * expected.denom;
        }
        std::string_view text;
        if (!detail::native_ascii_view(arena, value, &text))
            return false;
        // The validated EXIF array permits unknown apertures at 3 and 4.
        if (expected.denom == 0U)
            return text == "0/0";
        detail::capture::ExactRatio actual;
        return parse_projection_ratio(text, false, &actual)
               && expected.numer * actual.denominator
                      == expected.denom * actual.numerator;
    }

    // The EXIF array and four XMP properties share a single ordered
    // sequence. Establish its owner and all four positions before crediting
    // either representation. Never splice together separate XMP packets.
    static void record_lens_claim(const MetaStore& store,
                                  const PortablePropertyClaimMap& claims,
                                  SpanWriter* writer) noexcept
    {
        using Outcome                   = detail::ProjectionOutcome;
        constexpr std::string_view base = "LensSpecification";
        const auto entries              = store.entries();
        const auto& arena               = store.arena();
        const auto it                   = claims.find({ "exifEX", base });
        if (it == claims.end()
            || it->second.shape != PortablePropertyShape::Indexed
            || it->second.source_entry >= entries.size())
            return;
        const EntryId winner = it->second.source_entry;
        std::array<EntryId, 4> members;
        members.fill(kInvalidEntryId);
        EntryId native = kInvalidEntryId;
        BlockId block  = kInvalidBlockId;
        for (EntryId id = 0U; id < entries.size(); ++id) {
            const Entry& e = entries[id];
            if (any(e.flags, EntryFlags::Deleted))
                continue;
            if (detail::primary_exif_entry(arena, e, 0xa432U)) {
                if (native != kInvalidEntryId
                    || any(e.flags,
                           EntryFlags::Truncated | EntryFlags::Unreadable)
                    || !detail::lens_specification_value_valid(arena, e.value))
                    return;
                native = id;
                continue;
            }
            if (e.key.kind != MetaKeyKind::XmpProperty)
                continue;
            const auto& key = e.key.data.xmp_property;
            if (arena_string(arena, key.schema_ns) != kXmpNsExifEX)
                continue;
            auto path = arena_string(arena, key.property_path);
            if (!path.starts_with(base))
                continue;
            path.remove_prefix(base.size());
            if (!path.empty() && path.front() != '[' && path.front() != '/')
                continue;
            if (path.size() != 3U || path[0] != '[' || path[2] != ']'
                || path[1] < '1' || path[1] > '4'
                || e.origin.block >= store.block_count()
                || (block != kInvalidBlockId && e.origin.block != block)
                || any(e.flags, EntryFlags::Truncated | EntryFlags::Unreadable))
                return;
            block        = e.origin.block;
            auto& member = members[static_cast<size_t>(path[1] - '1')];
            if (member != kInvalidEntryId)
                return;
            member = id;
        }
        if (native == kInvalidEntryId
            || std::find(members.begin(), members.end(), kInvalidEntryId)
                   != members.end())
            return;
        const bool native_won = winner == native;
        auto outcomes         = writer->projection_outcomes;
        if (native_won) {
            if (outcomes[native] != Outcome::Emitted)
                return;
        } else if (std::find(members.begin(), members.end(), winner)
                   == members.end()) {
            return;
        }
        std::array<URational, 4> lens;
        const auto raw = arena.span(entries[native].value.data.span);
        std::memcpy(lens.data(), raw.data(), raw.size());
        bool equal = true;
        for (size_t i = 0U; i < members.size(); ++i) {
            const EntryId id = members[i];
            if (!native_won && outcomes[id] != Outcome::Emitted)
                return;
            const bool same = lens_member_equal(arena, lens[i],
                                                entries[id].value);
            if (native_won)
                writer->record_projection(id, same ? Outcome::Equivalent
                                                   : Outcome::Conflict);
            equal = equal && same;
        }
        if (!native_won && equal && outcomes[native] == Outcome::Conflict)
            outcomes[native] = Outcome::Equivalent;
    }

    // An EXIF Flash scalar can replace the five XMP children as a group.
    // Account for them only when an actual winning scalar encodes each bit
    // and the group is complete, unambiguous and in the EXIF namespace.
    static void record_flash_claim(const ByteArena& arena,
                                   std::span<const Entry> entries,
                                   const PortablePropertyClaimMap& claims,
                                   SpanWriter* writer) noexcept
    {
        const auto it = claims.find({ "exif", "Flash" });
        if (it == claims.end()
            || it->second.owner != PortablePropertyOwner::Exif
            || it->second.source_entry >= entries.size())
            return;
        const auto scalar  = it->second.scalar(*writer);
        const auto& winner = entries[it->second.source_entry];
        if (scalar.empty()
            || !detail::primary_exif_entry(arena, winner, 0x9209U)
            || any(winner.flags, EntryFlags::Truncated | EntryFlags::Unreadable))
            return;
        uint32_t code     = 0U;
        const auto parsed = std::from_chars(scalar.data(),
                                            scalar.data() + scalar.size(),
                                            code);
        if (parsed.ec != std::errc {}
            || parsed.ptr != scalar.data() + scalar.size()
            || !detail::capture_enum_code_valid(0x9209U, code))
            return;

        constexpr auto& components = detail::kFlashComponents;
        std::array<EntryId, components.size()> children;
        children.fill(kInvalidEntryId);
        for (size_t i = 0U; i < entries.size(); ++i) {
            const Entry& entry = entries[i];
            if (entry.key.kind != MetaKeyKind::XmpProperty
                || any(entry.flags, EntryFlags::Deleted))
                continue;
            const auto& key = entry.key.data.xmp_property;
            if (arena_string(arena, key.schema_ns) != kXmpNsExif)
                continue;
            const auto path = arena_string(arena, key.property_path);
            if (path == "Flash" || path.starts_with("Flash["))
                return;
            if (!path.starts_with("Flash/"))
                continue;
            const size_t part = detail::flash_component_index(path);
            if (part == components.size() || children[part] != kInvalidEntryId
                || any(entry.flags,
                       EntryFlags::Truncated | EntryFlags::Unreadable))
                return;
            children[part] = static_cast<EntryId>(i);
        }
        if (std::find(children.begin(), children.end(), kInvalidEntryId)
            != children.end())
            return;
        for (size_t i = 0U; i < children.size(); ++i) {
            const auto& part       = components[i];
            const auto expected    = (code >> part.shift) & part.mask;
            const MetaValue& value = entries[children[i]].value;
            uint64_t number        = 0U;
            std::string_view text;
            bool same = false;
            if (value.count == 1U && scalar_u64_value(value, &number))
                same = number == expected;
            else if (detail::native_ascii_view(arena, value, &text))
                same = (text.size() == 1U
                        && text[0] == static_cast<char>('0' + expected))
                       || (part.mask == 1U
                           && text == (expected ? "True" : "False"));
            writer->record_projection(
                children[i], same ? detail::ProjectionOutcome::Equivalent
                                  : detail::ProjectionOutcome::Conflict);
        }
    }

    static bool claim_portable_lang_alt_property_key(
        PortablePropertyClaimMap* claims,
        PortableLangAltClaimOwnerMap* lang_alt_claims, std::string_view prefix,
        std::string_view name, std::string_view lang,
        PortablePropertyOwner owner, bool* out_new_claim) noexcept
    {
        if (!claims || !lang_alt_claims || prefix.empty() || name.empty()
            || lang.empty() || !out_new_claim) {
            return false;
        }

        *out_new_claim = false;
        const PortablePropertyKey key { prefix, name };
        const PortablePropertyClaimMap::const_iterator base_it = claims->find(
            key);
        if (base_it == claims->end()) {
            (*claims)[key] = PortablePropertyClaim {
                owner, PortablePropertyShape::LangAlt
            };
        } else if (base_it->second.shape != PortablePropertyShape::LangAlt) {
            return false;
        }

        const PortableLangAltClaimKey lang_key { prefix, name, lang };
        const PortableLangAltClaimOwnerMap::const_iterator it
            = lang_alt_claims->find(lang_key);
        if (it == lang_alt_claims->end()) {
            (*lang_alt_claims)[lang_key] = owner;
            *out_new_claim               = true;
            return true;
        }

        return it->second == owner;
    }

    static bool claim_portable_structured_child_key(
        PortableStructuredChildClaimMap* claims, std::string_view prefix,
        std::string_view base, std::string_view child_prefix,
        std::string_view child, PortableStructuredChildShape shape) noexcept
    {
        if (!claims || prefix.empty() || base.empty() || child.empty()) {
            return false;
        }

        const PortableStructuredChildClaimKey key { prefix, base, child_prefix,
                                                    child };
        const PortableStructuredChildClaimMap::const_iterator it = claims->find(
            key);
        if (it == claims->end()) {
            (*claims)[key] = shape;
            return true;
        }
        return it->second == shape;
    }

    static bool claim_portable_indexed_structured_child_key(
        PortableIndexedStructuredChildClaimMap* claims, std::string_view prefix,
        std::string_view base, uint32_t item_index,
        std::string_view child_prefix, std::string_view child,
        PortableStructuredChildShape shape) noexcept
    {
        if (!claims || prefix.empty() || base.empty() || item_index == 0U
            || child.empty()) {
            return false;
        }

        const PortableIndexedStructuredChildClaimKey key {
            prefix, base, item_index, child_prefix, child
        };
        const PortableIndexedStructuredChildClaimMap::const_iterator it
            = claims->find(key);
        if (it == claims->end()) {
            (*claims)[key] = shape;
            return true;
        }
        return it->second == shape;
    }

    static bool claim_portable_structured_lang_alt_property_key(
        PortableStructuredChildClaimMap* child_claims,
        PortableStructuredLangAltClaimOwnerMap* lang_alt_claims,
        std::string_view prefix, std::string_view base,
        std::string_view child_prefix, std::string_view child,
        std::string_view lang, PortablePropertyOwner owner,
        bool* out_new_claim) noexcept
    {
        if (!child_claims || !lang_alt_claims || prefix.empty() || base.empty()
            || child.empty() || lang.empty() || !out_new_claim) {
            return false;
        }

        *out_new_claim = false;
        if (!claim_portable_structured_child_key(
                child_claims, prefix, base, child_prefix, child,
                PortableStructuredChildShape::LangAlt)) {
            return false;
        }

        const PortableStructuredLangAltClaimKey key { prefix, base,
                                                      child_prefix, child,
                                                      lang };
        const PortableStructuredLangAltClaimOwnerMap::const_iterator it
            = lang_alt_claims->find(key);
        if (it == lang_alt_claims->end()) {
            (*lang_alt_claims)[key] = owner;
            *out_new_claim          = true;
            return true;
        }
        return it->second == owner;
    }

    static bool claim_portable_indexed_structured_lang_alt_property_key(
        PortableIndexedStructuredChildClaimMap* child_claims,
        PortableIndexedStructuredLangAltClaimOwnerMap* lang_alt_claims,
        std::string_view prefix, std::string_view base, uint32_t item_index,
        std::string_view child_prefix, std::string_view child,
        std::string_view lang, PortablePropertyOwner owner,
        bool* out_new_claim) noexcept
    {
        if (!child_claims || !lang_alt_claims || prefix.empty() || base.empty()
            || item_index == 0U || child.empty() || lang.empty()
            || !out_new_claim) {
            return false;
        }

        *out_new_claim = false;
        if (!claim_portable_indexed_structured_child_key(
                child_claims, prefix, base, item_index, child_prefix, child,
                PortableStructuredChildShape::LangAlt)) {
            return false;
        }

        const PortableIndexedStructuredLangAltClaimKey key {
            prefix, base, item_index, child_prefix, child, lang
        };
        const PortableIndexedStructuredLangAltClaimOwnerMap::const_iterator it
            = lang_alt_claims->find(key);
        if (it == lang_alt_claims->end()) {
            (*lang_alt_claims)[key] = owner;
            *out_new_claim          = true;
            return true;
        }
        return it->second == owner;
    }

    static bool claim_portable_structured_nested_property_key(
        PortableStructuredChildClaimMap* child_claims,
        PortableStructuredNestedChildClaimMap* nested_child_claims,
        PortableStructuredNestedClaimOwnerMap* nested_claims,
        std::string_view prefix, std::string_view base,
        std::string_view child_prefix, std::string_view child,
        std::string_view grandchild, PortablePropertyOwner owner,
        bool* out_new_claim) noexcept
    {
        if (!child_claims || !nested_child_claims || !nested_claims
            || prefix.empty() || base.empty() || child.empty()
            || grandchild.empty() || !out_new_claim) {
            return false;
        }

        *out_new_claim = false;
        if (!claim_portable_structured_child_key(
                child_claims, prefix, base, child_prefix, child,
                PortableStructuredChildShape::Resource)) {
            return false;
        }

        const PortableStructuredNestedClaimKey key { prefix, base, child,
                                                     grandchild };
        const PortableStructuredNestedChildClaimMap::const_iterator shape_it
            = nested_child_claims->find(key);
        if (shape_it == nested_child_claims->end()) {
            (*nested_child_claims)[key] = PortableStructuredChildShape::Scalar;
        } else if (shape_it->second != PortableStructuredChildShape::Scalar) {
            return false;
        }
        const PortableStructuredNestedClaimOwnerMap::const_iterator it
            = nested_claims->find(key);
        if (it == nested_claims->end()) {
            (*nested_claims)[key] = owner;
            *out_new_claim        = true;
            return true;
        }
        return it->second == owner;
    }

    static bool claim_portable_indexed_structured_nested_property_key(
        PortableIndexedStructuredChildClaimMap* child_claims,
        PortableIndexedStructuredNestedChildClaimMap* nested_child_claims,
        PortableIndexedStructuredNestedClaimOwnerMap* nested_claims,
        std::string_view prefix, std::string_view base, uint32_t item_index,
        std::string_view child_prefix, std::string_view child,
        std::string_view grandchild, PortablePropertyOwner owner,
        bool* out_new_claim) noexcept
    {
        if (!child_claims || !nested_child_claims || !nested_claims
            || prefix.empty() || base.empty() || item_index == 0U
            || child.empty() || grandchild.empty() || !out_new_claim) {
            return false;
        }

        *out_new_claim = false;
        if (!claim_portable_indexed_structured_child_key(
                child_claims, prefix, base, item_index, child_prefix, child,
                PortableStructuredChildShape::Resource)) {
            return false;
        }

        const PortableIndexedStructuredNestedClaimKey key { prefix, base,
                                                            item_index, child,
                                                            grandchild };
        const PortableIndexedStructuredNestedChildClaimMap::const_iterator
            shape_it
            = nested_child_claims->find(key);
        if (shape_it == nested_child_claims->end()) {
            (*nested_child_claims)[key] = PortableStructuredChildShape::Scalar;
        } else if (shape_it->second != PortableStructuredChildShape::Scalar) {
            return false;
        }
        const PortableIndexedStructuredNestedClaimOwnerMap::const_iterator it
            = nested_claims->find(key);
        if (it == nested_claims->end()) {
            (*nested_claims)[key] = owner;
            *out_new_claim        = true;
            return true;
        }
        return it->second == owner;
    }

    static bool claim_portable_structured_nested_lang_alt_property_key(
        PortableStructuredChildClaimMap* child_claims,
        PortableStructuredNestedChildClaimMap* nested_child_claims,
        PortableStructuredNestedLangAltClaimOwnerMap* lang_alt_claims,
        std::string_view prefix, std::string_view base,
        std::string_view child_prefix, std::string_view child,
        std::string_view grandchild, std::string_view lang,
        PortablePropertyOwner owner, bool* out_new_claim) noexcept
    {
        if (!child_claims || !nested_child_claims || !lang_alt_claims
            || prefix.empty() || base.empty() || child.empty()
            || grandchild.empty() || lang.empty() || !out_new_claim) {
            return false;
        }

        *out_new_claim = false;
        if (!claim_portable_structured_child_key(
                child_claims, prefix, base, child_prefix, child,
                PortableStructuredChildShape::Resource)) {
            return false;
        }

        const PortableStructuredNestedClaimKey nested_key { prefix, base, child,
                                                            grandchild };
        const PortableStructuredNestedChildClaimMap::const_iterator shape_it
            = nested_child_claims->find(nested_key);
        if (shape_it == nested_child_claims->end()) {
            (*nested_child_claims)[nested_key]
                = PortableStructuredChildShape::LangAlt;
        } else if (shape_it->second != PortableStructuredChildShape::LangAlt) {
            return false;
        }

        const PortableStructuredNestedLangAltClaimKey key { prefix, base, child,
                                                            grandchild, lang };
        const PortableStructuredNestedLangAltClaimOwnerMap::const_iterator it
            = lang_alt_claims->find(key);
        if (it == lang_alt_claims->end()) {
            (*lang_alt_claims)[key] = owner;
            *out_new_claim          = true;
            return true;
        }
        return it->second == owner;
    }

    static bool claim_portable_indexed_structured_nested_lang_alt_property_key(
        PortableIndexedStructuredChildClaimMap* child_claims,
        PortableIndexedStructuredNestedChildClaimMap* nested_child_claims,
        PortableIndexedStructuredNestedLangAltClaimOwnerMap* lang_alt_claims,
        std::string_view prefix, std::string_view base, uint32_t item_index,
        std::string_view child_prefix, std::string_view child,
        std::string_view grandchild, std::string_view lang,
        PortablePropertyOwner owner, bool* out_new_claim) noexcept
    {
        if (!child_claims || !nested_child_claims || !lang_alt_claims
            || prefix.empty() || base.empty() || item_index == 0U
            || child.empty() || grandchild.empty() || lang.empty()
            || !out_new_claim) {
            return false;
        }

        *out_new_claim = false;
        if (!claim_portable_indexed_structured_child_key(
                child_claims, prefix, base, item_index, child_prefix, child,
                PortableStructuredChildShape::Resource)) {
            return false;
        }

        const PortableIndexedStructuredNestedClaimKey nested_key {
            prefix, base, item_index, child, grandchild
        };
        const PortableIndexedStructuredNestedChildClaimMap::const_iterator
            shape_it
            = nested_child_claims->find(nested_key);
        if (shape_it == nested_child_claims->end()) {
            (*nested_child_claims)[nested_key]
                = PortableStructuredChildShape::LangAlt;
        } else if (shape_it->second != PortableStructuredChildShape::LangAlt) {
            return false;
        }

        const PortableIndexedStructuredNestedLangAltClaimKey key {
            prefix, base, item_index, child, grandchild, lang
        };
        const PortableIndexedStructuredNestedLangAltClaimOwnerMap::const_iterator
            it
            = lang_alt_claims->find(key);
        if (it == lang_alt_claims->end()) {
            (*lang_alt_claims)[key] = owner;
            *out_new_claim          = true;
            return true;
        }
        return it->second == owner;
    }

    static bool claim_portable_structured_nested_indexed_property_key(
        PortableStructuredChildClaimMap* child_claims,
        PortableStructuredNestedChildClaimMap* nested_child_claims,
        std::string_view prefix, std::string_view base,
        std::string_view child_prefix, std::string_view child,
        std::string_view grandchild) noexcept
    {
        if (!child_claims || !nested_child_claims || prefix.empty()
            || base.empty() || child.empty() || grandchild.empty()) {
            return false;
        }

        if (!claim_portable_structured_child_key(
                child_claims, prefix, base, child_prefix, child,
                PortableStructuredChildShape::Resource)) {
            return false;
        }

        const PortableStructuredNestedClaimKey key { prefix, base, child,
                                                     grandchild };
        const PortableStructuredNestedChildClaimMap::const_iterator it
            = nested_child_claims->find(key);
        if (it == nested_child_claims->end()) {
            (*nested_child_claims)[key] = PortableStructuredChildShape::Indexed;
            return true;
        }
        return it->second == PortableStructuredChildShape::Indexed;
    }

    static bool claim_portable_indexed_structured_nested_indexed_property_key(
        PortableIndexedStructuredChildClaimMap* child_claims,
        PortableIndexedStructuredNestedChildClaimMap* nested_child_claims,
        std::string_view prefix, std::string_view base, uint32_t item_index,
        std::string_view child_prefix, std::string_view child,
        std::string_view grandchild) noexcept
    {
        if (!child_claims || !nested_child_claims || prefix.empty()
            || base.empty() || item_index == 0U || child.empty()
            || grandchild.empty()) {
            return false;
        }

        if (!claim_portable_indexed_structured_child_key(
                child_claims, prefix, base, item_index, child_prefix, child,
                PortableStructuredChildShape::Resource)) {
            return false;
        }

        const PortableIndexedStructuredNestedClaimKey key { prefix, base,
                                                            item_index, child,
                                                            grandchild };
        const PortableIndexedStructuredNestedChildClaimMap::const_iterator it
            = nested_child_claims->find(key);
        if (it == nested_child_claims->end()) {
            (*nested_child_claims)[key] = PortableStructuredChildShape::Indexed;
            return true;
        }
        return it->second == PortableStructuredChildShape::Indexed;
    }

    static bool claim_portable_indexed_structured_indexed_nested_property_key(
        PortableIndexedStructuredChildClaimMap* child_claims,
        PortableIndexedStructuredIndexedNestedChildClaimMap* nested_child_claims,
        PortableIndexedStructuredIndexedNestedClaimOwnerMap* nested_claims,
        std::string_view prefix, std::string_view base, uint32_t item_index,
        std::string_view child_prefix, std::string_view child,
        uint32_t child_index, std::string_view grandchild,
        PortablePropertyOwner owner, bool* out_new_claim) noexcept
    {
        if (!child_claims || !nested_child_claims || !nested_claims
            || prefix.empty() || base.empty() || item_index == 0U
            || child.empty() || child_index == 0U || grandchild.empty()
            || !out_new_claim) {
            return false;
        }

        *out_new_claim = false;
        if (!claim_portable_indexed_structured_child_key(
                child_claims, prefix, base, item_index, child_prefix, child,
                PortableStructuredChildShape::Indexed)) {
            return false;
        }

        const PortableIndexedStructuredIndexedNestedClaimKey key {
            prefix, base,        item_index, child_prefix,
            child,  child_index, grandchild
        };
        const PortableIndexedStructuredIndexedNestedChildClaimMap::const_iterator
            shape_it
            = nested_child_claims->find(key);
        if (shape_it == nested_child_claims->end()) {
            (*nested_child_claims)[key] = PortableStructuredChildShape::Scalar;
        } else if (shape_it->second != PortableStructuredChildShape::Scalar) {
            return false;
        }
        const PortableIndexedStructuredIndexedNestedClaimOwnerMap::const_iterator
            it
            = nested_claims->find(key);
        if (it == nested_claims->end()) {
            (*nested_claims)[key] = owner;
            *out_new_claim        = true;
            return true;
        }
        return it->second == owner;
    }

    static bool claim_portable_indexed_structured_deep_nested_property_key(
        PortableIndexedStructuredChildClaimMap* child_claims,
        PortableIndexedStructuredNestedChildClaimMap* nested_child_claims,
        PortableIndexedStructuredDeepNestedClaimOwnerMap* deep_nested_claims,
        std::string_view prefix, std::string_view base, uint32_t item_index,
        std::string_view child_prefix, std::string_view child,
        std::string_view grandchild_prefix, std::string_view grandchild,
        std::string_view leaf_prefix, std::string_view leaf,
        PortablePropertyOwner owner, bool* out_new_claim) noexcept
    {
        if (!child_claims || !nested_child_claims || !deep_nested_claims
            || prefix.empty() || base.empty() || item_index == 0U
            || child.empty() || grandchild.empty() || leaf.empty()
            || !out_new_claim) {
            return false;
        }

        *out_new_claim = false;
        if (!claim_portable_indexed_structured_child_key(
                child_claims, prefix, base, item_index, child_prefix, child,
                PortableStructuredChildShape::Resource)) {
            return false;
        }

        const PortableIndexedStructuredNestedClaimKey nested_key {
            prefix, base, item_index, child, grandchild
        };
        const PortableIndexedStructuredNestedChildClaimMap::const_iterator
            shape_it
            = nested_child_claims->find(nested_key);
        if (shape_it == nested_child_claims->end()) {
            (*nested_child_claims)[nested_key]
                = PortableStructuredChildShape::Resource;
        } else if (shape_it->second != PortableStructuredChildShape::Resource) {
            return false;
        }

        const PortableIndexedStructuredDeepNestedClaimKey key {
            prefix,     base,        item_index, child, grandchild_prefix,
            grandchild, leaf_prefix, leaf
        };
        const PortableIndexedStructuredDeepNestedClaimOwnerMap::const_iterator it
            = deep_nested_claims->find(key);
        if (it == deep_nested_claims->end()) {
            (*deep_nested_claims)[key] = owner;
            *out_new_claim             = true;
            return true;
        }
        return it->second == owner;
    }

    static bool generated_replacement_exists_for_existing_base_property(
        const PortablePropertyGeneratedShapeSet* generated_shapes,
        const PortableGeneratedLangAltKeySet* generated_lang_alt,
        std::string_view prefix, std::string_view name) noexcept
    {
        if ((prefix == "exif" || prefix == "exifEX")
            && (name == "CompositeImage"
                || name == "SourceImageNumberOfCompositeImage"
                || name == "CompositeImageCount"
                || name == "SourceExposureTimesOfCompositeImage"
                || name == "CompositeImageExposureTimes")
            && portable_property_shape_is_present(generated_shapes, "exifEX",
                                                  "CompositeImage",
                                                  PortablePropertyShape::Scalar))
            return true;
        if (prefix == "exif" && name == "Gamma"
            && portable_property_shape_is_present(generated_shapes, "exifEX",
                                                  name,
                                                  PortablePropertyShape::Scalar))
            return true;
        if (prefix == "exif" && detail::environment_property(name)
            && portable_property_shape_is_present(generated_shapes, "exifEX",
                                                  name,
                                                  PortablePropertyShape::Scalar))
            return true;
        if (prefix == "exif") {
            const std::string_view canonical_name
                = name == "ISO" || name == "ISOSpeedRatings"
                      ? "PhotographicSensitivity"
                      : name;
            if (name == "ISOSpeedRatings"
                && portable_property_shape_is_present(
                    generated_shapes, "exif", "ISO",
                    PortablePropertyShape::Scalar))
                return true;
            if ((name == "ISO" || name == "ISOSpeedRatings"
                 || name == "SensitivityType"
                 || name == "StandardOutputSensitivity"
                 || name == "RecommendedExposureIndex" || name == "ISOSpeed"
                 || name == "ISOSpeedLatitudeyyy"
                 || name == "ISOSpeedLatitudezzz")
                && portable_property_shape_is_present(
                    generated_shapes, "exifEX", canonical_name,
                    PortablePropertyShape::Scalar))
                return true;
        }
        if (prefix == "exifEX" && name == "PhotographicSensitivity"
            && portable_property_shape_is_present(
                generated_shapes, "exif", "ISO", PortablePropertyShape::Scalar))
            return true;
        if (prefix == "exif" && name == "LensSpecification"
            && portable_property_shape_is_present(
                generated_shapes, "exifEX", name,
                PortablePropertyShape::Indexed))
            return true;
        if (portable_property_shape_is_present(generated_shapes, prefix, name,
                                               PortablePropertyShape::Scalar)
            || portable_property_shape_is_present(
                generated_shapes, prefix, name, PortablePropertyShape::Indexed)
            || portable_property_shape_is_present(
                generated_shapes, prefix, name,
                PortablePropertyShape::Structured)
            || portable_generated_lang_alt_is_present(generated_lang_alt,
                                                      prefix, name,
                                                      "x-default")) {
            return true;
        }
        return false;
    }

    static bool generated_replacement_exists_for_existing_flattened_nested_alias(
        const PortablePropertyGeneratedShapeSet* generated_shapes,
        const PortableGeneratedLangAltKeySet* generated_lang_alt,
        std::string_view prefix, std::string_view base, std::string_view child,
        std::string_view grandchild) noexcept
    {
        if (prefix == "Iptc4xmpExt" && base == "LocationCreated"
            && child == "Address"
            && (grandchild == "City" || grandchild == "CountryCode"
                || grandchild == "CountryName"
                || grandchild == "ProvinceState")) {
            return generated_replacement_exists_for_existing_base_property(
                generated_shapes, generated_lang_alt, "Iptc4xmpCore",
                "LocationCreated");
        }

        return false;
    }

    static bool generated_replacement_exists_for_existing_structured_child_alias(
        const PortablePropertyGeneratedShapeSet* generated_shapes,
        const PortableGeneratedLangAltKeySet* generated_lang_alt,
        std::string_view prefix, std::string_view base,
        std::string_view child_prefix, std::string_view child) noexcept
    {
        if (prefix == "Iptc4xmpExt" && base == "LocationCreated"
            && (child_prefix.empty() || child_prefix == prefix)
            && (child == "City" || child == "CountryCode"
                || child == "CountryName" || child == "ProvinceState")) {
            return generated_replacement_exists_for_existing_base_property(
                generated_shapes, generated_lang_alt, "Iptc4xmpCore",
                "LocationCreated");
        }

        return false;
    }

    static bool process_portable_existing_xmp_entry(
        const ByteArena& arena, std::span<const PortableCustomNsDecl> decls,
        std::span<const Entry> entries, const XmpPortableOptions& options,
        const Entry& e, uint32_t order,
        const PortablePropertyGeneratedShapeSet* generated_shapes,
        const PortableGeneratedLangAltKeySet* generated_lang_alt, SpanWriter* w,
        PortablePropertyClaimMap* claims,
        PortableLangAltClaimOwnerMap* lang_alt_claims,
        PortableStructuredChildClaimMap* structured_child_claims,
        PortableIndexedStructuredChildClaimMap* indexed_structured_child_claims,
        PortableStructuredLangAltClaimOwnerMap* structured_lang_alt_claims,
        PortableIndexedStructuredLangAltClaimOwnerMap*
            indexed_structured_lang_alt_claims,
        PortableStructuredNestedChildClaimMap* structured_nested_child_claims,
        PortableIndexedStructuredNestedChildClaimMap*
            indexed_structured_nested_child_claims,
        PortableStructuredNestedClaimOwnerMap* structured_nested_claims,
        PortableStructuredNestedLangAltClaimOwnerMap*
            structured_nested_lang_alt_claims,
        PortableIndexedStructuredNestedClaimOwnerMap*
            indexed_structured_nested_claims,
        PortableIndexedStructuredNestedLangAltClaimOwnerMap*
            indexed_structured_nested_lang_alt_claims,
        PortableIndexedStructuredDeepNestedClaimOwnerMap*
            indexed_structured_deep_nested_claims,
        PortableIndexedStructuredIndexedNestedChildClaimMap*
            indexed_structured_indexed_nested_child_claims,
        PortableIndexedStructuredIndexedNestedClaimOwnerMap*
            indexed_structured_indexed_nested_claims,
        std::vector<PortableIndexedProperty>* indexed,
        std::vector<PortableLangAltProperty>* lang_alt,
        std::vector<PortableStructuredProperty>* structured,
        std::vector<PortableStructuredLangAltProperty>* structured_lang_alt,
        std::vector<PortableStructuredIndexedProperty>* structured_indexed,
        std::vector<PortableStructuredNestedProperty>* structured_nested,
        std::vector<PortableStructuredNestedLangAltProperty>*
            structured_nested_lang_alt,
        std::vector<PortableStructuredNestedIndexedProperty>*
            structured_nested_indexed,
        std::vector<PortableIndexedStructuredProperty>* indexed_structured,
        std::vector<PortableIndexedStructuredLangAltProperty>*
            indexed_structured_lang_alt,
        std::vector<PortableIndexedStructuredNestedProperty>*
            indexed_structured_nested,
        std::vector<PortableIndexedStructuredNestedLangAltProperty>*
            indexed_structured_nested_lang_alt,
        std::vector<PortableIndexedStructuredNestedIndexedProperty>*
            indexed_structured_nested_indexed,
        std::vector<PortableIndexedStructuredDeepNestedProperty>*
            indexed_structured_deep_nested,
        std::vector<PortableIndexedStructuredIndexedNestedProperty>*
            indexed_structured_indexed_nested,
        std::vector<PortableIndexedStructuredIndexedProperty>*
            indexed_structured_indexed) noexcept
    {
        if (!w || !claims || !lang_alt_claims || !indexed || !lang_alt
            || !structured_child_claims || !indexed_structured_child_claims
            || !structured_lang_alt_claims
            || !indexed_structured_lang_alt_claims
            || !structured_nested_child_claims
            || !indexed_structured_nested_child_claims
            || !structured_nested_claims || !structured_nested_lang_alt_claims
            || !indexed_structured_nested_claims
            || !indexed_structured_nested_lang_alt_claims
            || !indexed_structured_deep_nested_claims
            || !indexed_structured_indexed_nested_child_claims
            || !indexed_structured_indexed_nested_claims || !structured
            || !structured_lang_alt || !structured_indexed || !structured_nested
            || !structured_nested_lang_alt || !structured_nested_indexed
            || !indexed_structured || !indexed_structured_lang_alt
            || !indexed_structured_nested || !indexed_structured_nested_lang_alt
            || !indexed_structured_nested_indexed
            || !indexed_structured_deep_nested
            || !indexed_structured_indexed_nested || !indexed_structured_indexed
            || e.key.kind != MetaKeyKind::XmpProperty) {
            return false;
        }
        const size_t current_entry_index = static_cast<size_t>(order);

        const std::string_view ns
            = arena_string(arena, e.key.data.xmp_property.schema_ns);
        std::string_view name
            = arena_string(arena, e.key.data.xmp_property.property_path);
        if (!w->path_overrides.empty()) {
            const auto it = std::lower_bound(w->path_overrides.begin(),
                                             w->path_overrides.end(),
                                             current_entry_index,
                                             [](const PortablePathOverride& a,
                                                size_t index) {
                                                 return a.entry < index;
                                             });
            if (it != w->path_overrides.end()
                && it->entry == current_entry_index) {
                if (it->path.empty()) {
                    w->record_projection(order, it->empty_outcome);
                    return it->empty_outcome
                           == detail::ProjectionOutcome::Emitted;
                }
                name = it->path;
            }
        }
        std::string_view prefix;
        if (!portable_ns_to_prefix(ns, decls, &prefix)) {
            return false;
        }

        if (options.profile == XmpPortableProfile::Standard && prefix == "exif"
            && (name == "ISO" || name == "ISOSpeedRatings")) {
            prefix = "exifEX";
        }

        if (is_simple_xmp_property_name(name)) {
            const std::string_view portable_name
                = portable_property_name_for_existing_xmp(prefix, name,
                                                          options.profile);
            if (portable_name.empty()
                || xmp_property_is_nonportable_blob(prefix, portable_name)) {
                return false;
            }
            if (options.profile == XmpPortableProfile::Standard
                && ns == kXmpNsExif) {
                for (const auto& field : kPortableDateFields)
                    if (name == field.fraction || name == field.offset)
                        return false;
            }
            const auto range
                = options.profile == XmpPortableProfile::Standard
                      ? portable_standard_integer_range(prefix, portable_name)
                      : PortableIntegerRange {};
            uint64_t number = 0U;
            if (range.last
                && (!portable_existing_integer(arena, e.value, portable_name,
                                               &number)
                    || number < range.first || number > range.last)) {
                w->record_projection(
                    order, number > range.last
                               ? detail::ProjectionOutcome::Unrepresentable
                               : detail::ProjectionOutcome::Invalid);
                return false;
            }
            if (portable_existing_xmp_promotes_scalar_to_lang_alt(prefix,
                                                                  portable_name)
                && portable_scalar_like_value_supported(arena, e.value)
                && !existing_xmp_has_explicit_lang_alt_base(arena, decls,
                                                            entries, prefix,
                                                            portable_name)) {
                if (options.existing_standard_namespace_policy
                        == XmpExistingStandardNamespacePolicy::CanonicalizeManaged
                    && existing_standard_portable_property_is_managed(
                        prefix, portable_name)
                    && generated_replacement_exists_for_existing_base_property(
                        generated_shapes, generated_lang_alt, prefix,
                        portable_name)) {
                    return false;
                }

                bool new_claim = false;
                if (!claim_portable_lang_alt_property_key(
                        claims, lang_alt_claims, prefix, portable_name,
                        "x-default", PortablePropertyOwner::ExistingXmp,
                        &new_claim)
                    || !new_claim) {
                    return false;
                }

                PortableLangAltProperty item;
                item.prefix = prefix;
                item.base   = portable_name;
                item.lang   = "x-default";
                item.order  = order;
                item.value  = &e.value;
                lang_alt->push_back(item);
                return false;
            }
            if (portable_existing_xmp_promotes_scalar_to_indexed(prefix,
                                                                 portable_name)
                && portable_scalar_like_value_supported(arena, e.value)
                && !existing_xmp_has_explicit_indexed_base(arena, decls,
                                                           entries, prefix,
                                                           portable_name)) {
                if (options.existing_standard_namespace_policy
                        == XmpExistingStandardNamespacePolicy::CanonicalizeManaged
                    && existing_standard_portable_property_is_managed(
                        prefix, portable_name)
                    && generated_replacement_exists_for_existing_base_property(
                        generated_shapes, generated_lang_alt, prefix,
                        portable_name)) {
                    return false;
                }

                bool new_claim = false;
                if (!claim_portable_property_key(
                        claims, prefix, portable_name,
                        PortablePropertyOwner::ExistingXmp,
                        PortablePropertyShape::Indexed, &new_claim)
                    || !new_claim) {
                    return false;
                }

                PortableIndexedProperty item;
                item.prefix = prefix;
                item.base   = portable_name;
                item.index  = 1U;
                item.order  = order;
                item.value  = &e.value;
                // The decoder represents an empty standard array as empty
                // text at its base path. Only a path with an explicit index
                // denotes an empty list item.
                item.empty_container = e.value.kind == MetaValueKind::Text
                                       && e.value.count == 0U;
                item.container
                    = portable_existing_xmp_indexed_container(prefix,
                                                              portable_name);
                indexed->push_back(item);
                return false;
            }
            const PortablePropertyShape root_shape
                = prefix == "exif"
                          && (portable_name == "SubjectArea"
                              || portable_name == "SubjectLocation")
                          && e.value.kind == MetaValueKind::Array
                      ? PortablePropertyShape::Indexed
                      : PortablePropertyShape::Scalar;
            if (!standard_existing_xmp_base_accepts_shape(prefix, portable_name,
                                                          root_shape)) {
                // A flat value such as xmpMM:DerivedFrom cannot identify
                // which field of the required resource it represents.
                w->record_projection(order, detail::ProjectionOutcome::Invalid);
                return false;
            }
            if (options.existing_standard_namespace_policy
                    == XmpExistingStandardNamespacePolicy::CanonicalizeManaged
                && existing_standard_portable_property_is_managed(prefix,
                                                                  portable_name)
                && generated_replacement_exists_for_existing_base_property(
                    generated_shapes, generated_lang_alt, prefix,
                    portable_name)) {
                return false;
            }
            bool new_claim = false;
            if (!claim_portable_property_key(claims, prefix, portable_name,
                                             PortablePropertyOwner::ExistingXmp,
                                             root_shape, &new_claim)
                || !new_claim) {
                return false;
            }
            if (options.profile == XmpPortableProfile::Standard) {
                for (const auto& field : kPortableDateFields) {
                    const bool standard_alias = field.tag != 0x9004U;
                    if (!((ns == field.schema && name == field.property)
                          || (standard_alias && ns == kXmpNsXmp
                              && !field.alias.empty() && name == field.alias)))
                        continue;
                    std::string date;
                    PortableDateSuffix date_suffix;
                    if (normalize_portable_exif_date(arena, e.value, &date,
                                                     &date_suffix)
                        && emit_portable_camera_date(w, prefix, portable_name,
                                                     arena, entries, field,
                                                     e.origin.block, date,
                                                     date_suffix, true, false))
                        return true;
                }
            }
            if (range.last)
                return emit_portable_property(w, prefix, portable_name, arena,
                                              make_u32(static_cast<uint32_t>(
                                                  number)));
            return emit_portable_property(w, prefix, portable_name, arena,
                                          e.value);
        }

        std::string_view base_name;
        std::string_view lang;
        if (parse_lang_alt_xmp_property_name(name, &base_name, &lang)) {
            const std::string_view portable_base
                = portable_property_name_for_existing_xmp(prefix, base_name);
            if (portable_base.empty()
                || xmp_property_is_nonportable_blob(prefix, portable_base)) {
                return false;
            }
            if (!standard_existing_xmp_base_accepts_shape(
                    prefix, portable_base, PortablePropertyShape::LangAlt)) {
                PortablePropertyShape required_shape
                    = PortablePropertyShape::Scalar;
                if (portable_scalar_like_value_supported(arena, e.value)
                    && standard_existing_xmp_required_base_shape(
                        prefix, portable_base, &required_shape)
                    && required_shape == PortablePropertyShape::Indexed
                    && lang == "x-default"
                    && !existing_xmp_has_explicit_indexed_base(arena, decls,
                                                               entries, prefix,
                                                               portable_base)) {
                    if (options.existing_standard_namespace_policy
                            == XmpExistingStandardNamespacePolicy::CanonicalizeManaged
                        && existing_standard_portable_property_is_managed(
                            prefix, portable_base)
                        && generated_replacement_exists_for_existing_base_property(
                            generated_shapes, generated_lang_alt, prefix,
                            portable_base)) {
                        return false;
                    }

                    bool new_claim = false;
                    if (!claim_portable_property_key(
                            claims, prefix, portable_base,
                            PortablePropertyOwner::ExistingXmp,
                            PortablePropertyShape::Indexed, &new_claim)
                        || !new_claim) {
                        return false;
                    }

                    PortableIndexedProperty item;
                    item.prefix    = prefix;
                    item.base      = portable_base;
                    item.index     = 1U;
                    item.order     = order;
                    item.value     = &e.value;
                    item.container = portable_existing_xmp_indexed_container(
                        prefix, portable_base);
                    indexed->push_back(item);
                }
                return false;
            }
            if (options.existing_standard_namespace_policy
                    == XmpExistingStandardNamespacePolicy::CanonicalizeManaged
                && existing_standard_portable_property_is_managed(
                    prefix, portable_base)) {
                if (portable_generated_lang_alt_is_present(
                        generated_lang_alt, prefix, portable_base, lang)) {
                    return false;
                }
                if (!portable_property_prefers_lang_alt(prefix, portable_base)
                    && generated_replacement_exists_for_existing_base_property(
                        generated_shapes, generated_lang_alt, prefix,
                        portable_base)) {
                    return false;
                }
            }

            bool new_claim = false;
            if (!claim_portable_lang_alt_property_key(
                    claims, lang_alt_claims, prefix, portable_base, lang,
                    PortablePropertyOwner::ExistingXmp, &new_claim)
                || !new_claim) {
                return false;
            }

            PortableLangAltProperty item;
            item.prefix = prefix;
            item.base   = portable_base;
            item.lang   = lang;
            item.order  = order;
            item.value  = &e.value;
            lang_alt->push_back(item);
            return false;
        }

        uint32_t index = 0U;
        if (parse_indexed_xmp_property_name(name, &base_name, &index)) {
            const std::string_view portable_base
                = prefix == "exif" && base_name == "ISOSpeedRatings"
                      ? base_name
                      : portable_property_name_for_existing_xmp(prefix,
                                                                base_name);
            if (portable_base.empty()
                || xmp_property_is_nonportable_blob(prefix, portable_base)) {
                return false;
            }
            if (!standard_existing_xmp_base_accepts_shape(
                    prefix, portable_base, PortablePropertyShape::Indexed)) {
                PortablePropertyShape required_shape
                    = PortablePropertyShape::Scalar;
                if (portable_scalar_like_value_supported(arena, e.value)
                    && standard_existing_xmp_required_base_shape(
                        prefix, portable_base, &required_shape)
                    && required_shape == PortablePropertyShape::LangAlt
                    && index == 1U
                    && !existing_xmp_has_explicit_lang_alt_base(
                        arena, decls, entries, prefix, portable_base)) {
                    if (options.existing_standard_namespace_policy
                            == XmpExistingStandardNamespacePolicy::CanonicalizeManaged
                        && existing_standard_portable_property_is_managed(
                            prefix, portable_base)
                        && generated_replacement_exists_for_existing_base_property(
                            generated_shapes, generated_lang_alt, prefix,
                            portable_base)) {
                        return false;
                    }

                    bool new_claim = false;
                    if (!claim_portable_lang_alt_property_key(
                            claims, lang_alt_claims, prefix, portable_base,
                            "x-default", PortablePropertyOwner::ExistingXmp,
                            &new_claim)
                        || !new_claim) {
                        return false;
                    }

                    PortableLangAltProperty item;
                    item.prefix = prefix;
                    item.base   = portable_base;
                    item.lang   = "x-default";
                    item.order  = order;
                    item.value  = &e.value;
                    lang_alt->push_back(item);
                }
                return false;
            }
            if (options.existing_standard_namespace_policy
                    == XmpExistingStandardNamespacePolicy::CanonicalizeManaged
                && existing_standard_portable_property_is_managed(prefix,
                                                                  portable_base)
                && generated_replacement_exists_for_existing_base_property(
                    generated_shapes, generated_lang_alt, prefix,
                    portable_base)) {
                return false;
            }

            bool new_claim = false;
            if (!claim_portable_property_key(claims, prefix, portable_base,
                                             PortablePropertyOwner::ExistingXmp,
                                             PortablePropertyShape::Indexed,
                                             &new_claim)) {
                return false;
            }

            PortableIndexedProperty item;
            item.explicit_index = true;
            item.prefix = prefix;
            item.base   = portable_base;
            item.index  = index;
            item.order  = order;
            item.value  = &e.value;
            item.container
                = portable_existing_xmp_indexed_container(prefix,
                                                          portable_base);
            indexed->push_back(item);
            return false;
        }

        std::string_view child_name;
        std::string_view grandchild_name;
        if (parse_nested_structured_xmp_property_name(name, &base_name,
                                                      &child_name,
                                                      &grandchild_name)) {
            const std::string_view portable_base
                = portable_property_name_for_existing_xmp(prefix, base_name);
            const std::string_view portable_child
                = portable_property_name_for_existing_xmp(prefix, child_name);
            const std::string_view portable_grandchild
                = portable_property_name_for_existing_xmp(prefix,
                                                          grandchild_name);
            if (portable_base.empty() || portable_child.empty()
                || portable_grandchild.empty()
                || xmp_property_is_nonportable_blob(prefix, portable_base)
                || xmp_property_is_nonportable_blob(prefix, portable_child)
                || xmp_property_is_nonportable_blob(prefix, portable_grandchild)
                || !portable_scalar_like_value_supported(arena, e.value)) {
                return false;
            }
            std::string_view flattened_child;
            if (standard_existing_xmp_flattened_nested_alias(
                    prefix, portable_base, portable_child, portable_grandchild,
                    &flattened_child)) {
                if (!standard_existing_xmp_base_accepts_shape(
                        prefix, portable_base,
                        PortablePropertyShape::Structured)) {
                    return false;
                }
                if (!standard_existing_xmp_structured_child_accepts_shape(
                        prefix, portable_base, prefix, flattened_child,
                        PortableStructuredChildShape::Scalar)) {
                    return false;
                }
                if (options.existing_standard_namespace_policy
                        == XmpExistingStandardNamespacePolicy::CanonicalizeManaged
                    && ((existing_standard_portable_property_is_managed(
                             prefix, portable_base)
                         && generated_replacement_exists_for_existing_base_property(
                             generated_shapes, generated_lang_alt, prefix,
                             portable_base))
                        || generated_replacement_exists_for_existing_flattened_nested_alias(
                            generated_shapes, generated_lang_alt, prefix,
                            portable_base, portable_child,
                            portable_grandchild))) {
                    return false;
                }

                bool new_base_claim = false;
                if (!claim_portable_property_key(
                        claims, prefix, portable_base,
                        PortablePropertyOwner::ExistingXmp,
                        PortablePropertyShape::Structured, &new_base_claim)) {
                    return false;
                }
                if (!claim_portable_structured_child_key(
                        structured_child_claims, prefix, portable_base, prefix,
                        flattened_child,
                        PortableStructuredChildShape::Scalar)) {
                    return false;
                }

                PortableStructuredProperty item;
                item.prefix       = prefix;
                item.base         = portable_base;
                item.child_prefix = prefix;
                item.child        = flattened_child;
                item.order        = order;
                item.value        = &e.value;
                structured->push_back(item);
                return false;
            }
            if (!standard_existing_xmp_base_accepts_shape(
                    prefix, portable_base, PortablePropertyShape::Structured)) {
                return false;
            }
            if (options.existing_standard_namespace_policy
                    == XmpExistingStandardNamespacePolicy::CanonicalizeManaged
                && existing_standard_portable_property_is_managed(prefix,
                                                                  portable_base)
                && generated_replacement_exists_for_existing_base_property(
                    generated_shapes, generated_lang_alt, prefix,
                    portable_base)) {
                return false;
            }

            if (!standard_existing_xmp_structured_child_accepts_shape(
                    prefix, portable_base, std::string_view {}, portable_child,
                    PortableStructuredChildShape::Resource)) {
                return false;
            }
            PortableStructuredChildShape required_nested_shape
                = PortableStructuredChildShape::Scalar;
            const bool has_required_nested_shape
                = standard_existing_xmp_required_nested_child_shape(
                    prefix, portable_base, portable_child, portable_grandchild,
                    &required_nested_shape);
            if (!standard_existing_xmp_nested_child_accepts_shape(
                    prefix, portable_base, portable_child, portable_grandchild,
                    PortableStructuredChildShape::Scalar)) {
                if (has_required_nested_shape
                    && required_nested_shape
                           == PortableStructuredChildShape::LangAlt
                    && !existing_xmp_has_explicit_structured_nested_lang_alt_child(
                        *w, prefix, portable_base, 0U, portable_child,
                        portable_grandchild)) {
                    bool new_base_claim = false;
                    if (!claim_portable_property_key(
                            claims, prefix, portable_base,
                            PortablePropertyOwner::ExistingXmp,
                            PortablePropertyShape::Structured,
                            &new_base_claim)) {
                        return false;
                    }

                    bool new_nested_claim = false;
                    if (!claim_portable_structured_nested_lang_alt_property_key(
                            structured_child_claims,
                            structured_nested_child_claims,
                            structured_nested_lang_alt_claims, prefix,
                            portable_base, std::string_view {}, portable_child,
                            portable_grandchild, "x-default",
                            PortablePropertyOwner::ExistingXmp,
                            &new_nested_claim)
                        || !new_nested_claim) {
                        return false;
                    }

                    PortableStructuredNestedLangAltProperty item;
                    item.prefix     = prefix;
                    item.base       = portable_base;
                    item.child      = portable_child;
                    item.grandchild = portable_grandchild;
                    item.lang       = "x-default";
                    item.order      = order;
                    item.value      = &e.value;
                    structured_nested_lang_alt->push_back(item);
                } else if (has_required_nested_shape
                           && required_nested_shape
                                  == PortableStructuredChildShape::Indexed
                           && !existing_xmp_has_explicit_structured_nested_indexed_child(
                               *w, prefix, portable_base, 0U, portable_child,
                               portable_grandchild)) {
                    bool new_base_claim = false;
                    if (!claim_portable_property_key(
                            claims, prefix, portable_base,
                            PortablePropertyOwner::ExistingXmp,
                            PortablePropertyShape::Structured,
                            &new_base_claim)) {
                        return false;
                    }

                    if (!claim_portable_structured_nested_indexed_property_key(
                            structured_child_claims,
                            structured_nested_child_claims, prefix,
                            portable_base, std::string_view {}, portable_child,
                            portable_grandchild)) {
                        return false;
                    }

                    PortableStructuredNestedIndexedProperty item;
                    item.prefix     = prefix;
                    item.base       = portable_base;
                    item.child      = portable_child;
                    item.grandchild = portable_grandchild;
                    item.index      = 1U;
                    item.order      = order;
                    item.value      = &e.value;
                    item.container  = portable_existing_xmp_indexed_container(
                        prefix, portable_grandchild);
                    structured_nested_indexed->push_back(item);
                }
                return false;
            }

            bool new_base_claim = false;
            if (!claim_portable_property_key(claims, prefix, portable_base,
                                             PortablePropertyOwner::ExistingXmp,
                                             PortablePropertyShape::Structured,
                                             &new_base_claim)) {
                return false;
            }

            bool new_nested_claim = false;
            if (!claim_portable_structured_nested_property_key(
                    structured_child_claims, structured_nested_child_claims,
                    structured_nested_claims, prefix, portable_base,
                    std::string_view {}, portable_child, portable_grandchild,
                    PortablePropertyOwner::ExistingXmp, &new_nested_claim)
                || !new_nested_claim) {
                return false;
            }

            PortableStructuredNestedProperty item;
            item.prefix     = prefix;
            item.base       = portable_base;
            item.child      = portable_child;
            item.grandchild = portable_grandchild;
            item.order      = order;
            item.value      = &e.value;
            structured_nested->push_back(item);
            return false;
        }

        uint32_t nested_item_index = 0U;
        if (parse_indexed_nested_structured_xmp_property_name(
                name, &base_name, &nested_item_index, &child_name,
                &grandchild_name)) {
            const std::string_view portable_base
                = portable_property_name_for_existing_xmp(prefix, base_name);
            std::string_view portable_child_prefix;
            std::string_view portable_child;
            std::string_view portable_grandchild_prefix;
            std::string_view portable_grandchild;
            bool normalized_child      = false;
            bool normalized_grandchild = false;
            if (portable_base.empty()
                || !resolve_existing_xmp_structured_child_to_portable(
                    prefix, portable_base, child_name, &portable_child_prefix,
                    &portable_child, &normalized_child)
                || !resolve_existing_xmp_nested_grandchild_to_portable(
                    prefix, portable_base, portable_child_prefix,
                    portable_child, grandchild_name,
                    &portable_grandchild_prefix, &portable_grandchild,
                    &normalized_grandchild)
                || xmp_property_is_nonportable_blob(prefix, portable_base)
                || xmp_property_is_nonportable_blob(portable_child_prefix,
                                                    portable_child)
                || xmp_property_is_nonportable_blob(portable_grandchild_prefix,
                                                    portable_grandchild)
                || !portable_scalar_like_value_supported(arena, e.value)) {
                return false;
            }
            std::string_view flattened_child;
            if (standard_existing_xmp_flattened_nested_alias(
                    prefix, portable_base, portable_child, portable_grandchild,
                    &flattened_child)) {
                if (!standard_existing_xmp_base_accepts_shape(
                        prefix, portable_base,
                        PortablePropertyShape::StructuredIndexed)) {
                    return false;
                }
                if (!standard_existing_xmp_structured_child_accepts_shape(
                        prefix, portable_base, prefix, flattened_child,
                        PortableStructuredChildShape::Scalar)) {
                    return false;
                }
                if (options.existing_standard_namespace_policy
                        == XmpExistingStandardNamespacePolicy::CanonicalizeManaged
                    && existing_standard_portable_property_is_managed(
                        prefix, portable_base)
                    && generated_replacement_exists_for_existing_base_property(
                        generated_shapes, generated_lang_alt, prefix,
                        portable_base)) {
                    return false;
                }

                bool new_base_claim = false;
                if (!claim_portable_property_key(
                        claims, prefix, portable_base,
                        PortablePropertyOwner::ExistingXmp,
                        PortablePropertyShape::StructuredIndexed,
                        &new_base_claim)) {
                    return false;
                }
                if (!claim_portable_indexed_structured_child_key(
                        indexed_structured_child_claims, prefix, portable_base,
                        nested_item_index, prefix, flattened_child,
                        PortableStructuredChildShape::Scalar)) {
                    return false;
                }

                PortableIndexedStructuredProperty item;
                item.prefix       = prefix;
                item.base         = portable_base;
                item.item_index   = nested_item_index;
                item.child_prefix = prefix;
                item.child        = flattened_child;
                item.order        = order;
                item.value        = &e.value;
                indexed_structured->push_back(item);
                return false;
            }
            if (!standard_existing_xmp_base_accepts_shape(
                    prefix, portable_base,
                    PortablePropertyShape::StructuredIndexed)) {
                return false;
            }
            if (options.existing_standard_namespace_policy
                    == XmpExistingStandardNamespacePolicy::CanonicalizeManaged
                && existing_standard_portable_property_is_managed(prefix,
                                                                  portable_base)
                && generated_replacement_exists_for_existing_base_property(
                    generated_shapes, generated_lang_alt, prefix,
                    portable_base)) {
                return false;
            }

            if (!standard_existing_xmp_structured_child_accepts_shape(
                    prefix, portable_base, portable_child_prefix,
                    portable_child, PortableStructuredChildShape::Resource)) {
                return false;
            }
            PortableStructuredChildShape required_nested_shape
                = PortableStructuredChildShape::Scalar;
            const bool has_required_nested_shape
                = standard_existing_xmp_required_nested_child_shape(
                    prefix, portable_base, portable_child, portable_grandchild,
                    &required_nested_shape);
            if (!standard_existing_xmp_nested_child_accepts_shape(
                    prefix, portable_base, portable_child, portable_grandchild,
                    PortableStructuredChildShape::Scalar)) {
                if (has_required_nested_shape
                    && required_nested_shape
                           == PortableStructuredChildShape::LangAlt
                    && !existing_xmp_has_explicit_structured_nested_lang_alt_child(
                        *w, prefix, portable_base, nested_item_index,
                        portable_child, portable_grandchild)) {
                    bool new_base_claim = false;
                    if (!claim_portable_property_key(
                            claims, prefix, portable_base,
                            PortablePropertyOwner::ExistingXmp,
                            PortablePropertyShape::StructuredIndexed,
                            &new_base_claim)) {
                        return false;
                    }

                    bool new_nested_claim = false;
                    if (!claim_portable_indexed_structured_nested_lang_alt_property_key(
                            indexed_structured_child_claims,
                            indexed_structured_nested_child_claims,
                            indexed_structured_nested_lang_alt_claims, prefix,
                            portable_base, nested_item_index,
                            portable_child_prefix, portable_child,
                            portable_grandchild, "x-default",
                            PortablePropertyOwner::ExistingXmp,
                            &new_nested_claim)
                        || !new_nested_claim) {
                        return false;
                    }

                    PortableIndexedStructuredNestedLangAltProperty item;
                    item.prefix     = prefix;
                    item.base       = portable_base;
                    item.item_index = nested_item_index;
                    item.child      = child_name;
                    item.grandchild = grandchild_name;
                    item.lang       = "x-default";
                    item.order      = order;
                    item.value      = &e.value;
                    indexed_structured_nested_lang_alt->push_back(item);
                } else if (has_required_nested_shape
                           && required_nested_shape
                                  == PortableStructuredChildShape::Indexed
                           && !existing_xmp_has_explicit_structured_nested_indexed_child(
                               *w, prefix, portable_base, nested_item_index,
                               portable_child, portable_grandchild)) {
                    bool new_base_claim = false;
                    if (!claim_portable_property_key(
                            claims, prefix, portable_base,
                            PortablePropertyOwner::ExistingXmp,
                            PortablePropertyShape::StructuredIndexed,
                            &new_base_claim)) {
                        return false;
                    }

                    if (!claim_portable_indexed_structured_nested_indexed_property_key(
                            indexed_structured_child_claims,
                            indexed_structured_nested_child_claims, prefix,
                            portable_base, nested_item_index,
                            portable_child_prefix, portable_child,
                            portable_grandchild)) {
                        return false;
                    }

                    PortableIndexedStructuredNestedIndexedProperty item;
                    item.prefix     = prefix;
                    item.base       = portable_base;
                    item.item_index = nested_item_index;
                    item.child      = child_name;
                    item.grandchild = grandchild_name;
                    item.index      = 1U;
                    item.order      = order;
                    item.value      = &e.value;
                    item.container  = portable_existing_xmp_indexed_container(
                        portable_grandchild_prefix, portable_grandchild);
                    indexed_structured_nested_indexed->push_back(item);
                }
                return false;
            }
            if ((normalized_child || normalized_grandchild)
                && existing_xmp_has_explicit_structured_nested_scalar_child(
                    *w, prefix, portable_base, current_entry_index,
                    nested_item_index, portable_child_prefix, portable_child,
                    portable_grandchild_prefix, portable_grandchild)) {
                return false;
            }

            bool new_base_claim = false;
            if (!claim_portable_property_key(
                    claims, prefix, portable_base,
                    PortablePropertyOwner::ExistingXmp,
                    PortablePropertyShape::StructuredIndexed,
                    &new_base_claim)) {
                return false;
            }

            bool new_nested_claim = false;
            if (!claim_portable_indexed_structured_nested_property_key(
                    indexed_structured_child_claims,
                    indexed_structured_nested_child_claims,
                    indexed_structured_nested_claims, prefix, portable_base,
                    nested_item_index, portable_child_prefix, portable_child,
                    portable_grandchild, PortablePropertyOwner::ExistingXmp,
                    &new_nested_claim)
                || !new_nested_claim) {
                return false;
            }

            PortableIndexedStructuredNestedProperty item;
            item.prefix     = prefix;
            item.base       = portable_base;
            item.item_index = nested_item_index;
            item.child      = normalized_child
                                  ? standard_existing_xmp_qualified_component_literal(
                                   portable_child_prefix, portable_child)
                                  : child_name;
            item.grandchild
                = normalized_grandchild
                      ? standard_existing_xmp_qualified_component_literal(
                            portable_grandchild_prefix, portable_grandchild)
                      : grandchild_name;
            item.order = order;
            item.value = &e.value;
            indexed_structured_nested->push_back(item);
            return false;
        }

        std::string_view leaf_name;
        if (parse_indexed_nested_structured_deep_xmp_property_name(
                name, &base_name, &nested_item_index, &child_name,
                &grandchild_name, &leaf_name)) {
            const std::string_view portable_base
                = portable_property_name_for_existing_xmp(prefix, base_name);
            std::string_view portable_child_prefix;
            std::string_view portable_child;
            std::string_view portable_grandchild_prefix;
            std::string_view portable_grandchild;
            std::string_view portable_leaf_prefix;
            std::string_view portable_leaf;
            bool normalized_child      = false;
            bool normalized_grandchild = false;
            if (portable_base.empty()
                || !resolve_existing_xmp_structured_child_to_portable(
                    prefix, portable_base, child_name, &portable_child_prefix,
                    &portable_child, &normalized_child)
                || !resolve_existing_xmp_nested_grandchild_to_portable(
                    prefix, portable_base, portable_child_prefix,
                    portable_child, grandchild_name,
                    &portable_grandchild_prefix, &portable_grandchild,
                    &normalized_grandchild)
                || !resolve_existing_xmp_component_to_portable(
                    prefix, leaf_name, &portable_leaf_prefix, &portable_leaf)
                || xmp_property_is_nonportable_blob(prefix, portable_base)
                || xmp_property_is_nonportable_blob(portable_child_prefix,
                                                    portable_child)
                || xmp_property_is_nonportable_blob(portable_grandchild_prefix,
                                                    portable_grandchild)
                || xmp_property_is_nonportable_blob(portable_leaf_prefix,
                                                    portable_leaf)
                || !portable_scalar_like_value_supported(arena, e.value)) {
                return false;
            }
            if (!standard_existing_xmp_base_accepts_shape(
                    prefix, portable_base,
                    PortablePropertyShape::StructuredIndexed)) {
                return false;
            }
            if (options.existing_standard_namespace_policy
                    == XmpExistingStandardNamespacePolicy::CanonicalizeManaged
                && existing_standard_portable_property_is_managed(prefix,
                                                                  portable_base)
                && generated_replacement_exists_for_existing_base_property(
                    generated_shapes, generated_lang_alt, prefix,
                    portable_base)) {
                return false;
            }
            if (!standard_existing_xmp_structured_child_accepts_shape(
                    prefix, portable_base, portable_child_prefix,
                    portable_child, PortableStructuredChildShape::Resource)) {
                return false;
            }
            if (!standard_existing_xmp_nested_child_accepts_shape(
                    prefix, portable_base, portable_child, portable_grandchild,
                    PortableStructuredChildShape::Resource)) {
                return false;
            }

            bool new_base_claim = false;
            if (!claim_portable_property_key(
                    claims, prefix, portable_base,
                    PortablePropertyOwner::ExistingXmp,
                    PortablePropertyShape::StructuredIndexed,
                    &new_base_claim)) {
                return false;
            }

            bool new_deep_nested_claim = false;
            if (!claim_portable_indexed_structured_deep_nested_property_key(
                    indexed_structured_child_claims,
                    indexed_structured_nested_child_claims,
                    indexed_structured_deep_nested_claims, prefix,
                    portable_base, nested_item_index, portable_child_prefix,
                    portable_child, portable_grandchild_prefix,
                    portable_grandchild, portable_leaf_prefix, portable_leaf,
                    PortablePropertyOwner::ExistingXmp, &new_deep_nested_claim)
                || !new_deep_nested_claim) {
                return false;
            }

            PortableIndexedStructuredDeepNestedProperty item;
            item.prefix            = prefix;
            item.base              = portable_base;
            item.item_index        = nested_item_index;
            item.child             = normalized_child
                                         ? standard_existing_xmp_qualified_component_literal(
                                   portable_child_prefix, portable_child)
                                         : child_name;
            // The emitter already writes grandchild_prefix and the colon.
            item.grandchild_prefix = portable_grandchild_prefix;
            item.grandchild        = portable_grandchild;
            item.leaf_prefix = portable_leaf_prefix;
            item.leaf        = portable_leaf;
            item.order       = order;
            item.value       = &e.value;
            indexed_structured_deep_nested->push_back(item);
            return false;
        }

        uint32_t nested_child_item_index = 0U;
        if (parse_indexed_structured_indexed_nested_xmp_property_name(
                name, &base_name, &nested_item_index, &child_name,
                &nested_child_item_index, &grandchild_name)) {
            const std::string_view portable_base
                = portable_property_name_for_existing_xmp(prefix, base_name);
            std::string_view portable_child_prefix;
            std::string_view portable_child;
            std::string_view portable_grandchild_prefix;
            std::string_view portable_grandchild;
            bool normalized_child      = false;
            bool normalized_grandchild = false;
            if (portable_base.empty()
                || !resolve_existing_xmp_structured_child_to_portable(
                    prefix, portable_base, child_name, &portable_child_prefix,
                    &portable_child, &normalized_child)
                || !resolve_existing_xmp_nested_grandchild_to_portable(
                    prefix, portable_base, portable_child_prefix,
                    portable_child, grandchild_name,
                    &portable_grandchild_prefix, &portable_grandchild,
                    &normalized_grandchild)
                || xmp_property_is_nonportable_blob(prefix, portable_base)
                || xmp_property_is_nonportable_blob(portable_child_prefix,
                                                    portable_child)
                || xmp_property_is_nonportable_blob(portable_grandchild_prefix,
                                                    portable_grandchild)
                || !portable_scalar_like_value_supported(arena, e.value)) {
                return false;
            }
            if (!standard_existing_xmp_base_accepts_shape(
                    prefix, portable_base,
                    PortablePropertyShape::StructuredIndexed)) {
                return false;
            }
            if (options.existing_standard_namespace_policy
                    == XmpExistingStandardNamespacePolicy::CanonicalizeManaged
                && existing_standard_portable_property_is_managed(prefix,
                                                                  portable_base)
                && generated_replacement_exists_for_existing_base_property(
                    generated_shapes, generated_lang_alt, prefix,
                    portable_base)) {
                return false;
            }
            if (!standard_existing_xmp_structured_child_accepts_shape(
                    prefix, portable_base, portable_child_prefix,
                    portable_child, PortableStructuredChildShape::Indexed)) {
                return false;
            }
            if ((normalized_child || normalized_grandchild)
                && existing_xmp_has_explicit_indexed_structured_indexed_nested_scalar_child(
                    *w, prefix, portable_base, current_entry_index,
                    nested_item_index, portable_child_prefix, portable_child,
                    nested_child_item_index, portable_grandchild_prefix,
                    portable_grandchild)) {
                return false;
            }

            bool new_base_claim = false;
            if (!claim_portable_property_key(
                    claims, prefix, portable_base,
                    PortablePropertyOwner::ExistingXmp,
                    PortablePropertyShape::StructuredIndexed,
                    &new_base_claim)) {
                return false;
            }

            bool new_nested_claim = false;
            if (!claim_portable_indexed_structured_indexed_nested_property_key(
                    indexed_structured_child_claims,
                    indexed_structured_indexed_nested_child_claims,
                    indexed_structured_indexed_nested_claims, prefix,
                    portable_base, nested_item_index, portable_child_prefix,
                    portable_child, nested_child_item_index,
                    portable_grandchild, PortablePropertyOwner::ExistingXmp,
                    &new_nested_claim)
                || !new_nested_claim) {
                return false;
            }

            PortableIndexedStructuredIndexedNestedProperty item;
            item.prefix       = prefix;
            item.base         = portable_base;
            item.item_index   = nested_item_index;
            item.child_prefix = portable_child_prefix;
            item.child        = portable_child;
            item.child_index  = nested_child_item_index;
            item.grandchild
                = normalized_grandchild
                      ? standard_existing_xmp_qualified_component_literal(
                            portable_grandchild_prefix, portable_grandchild)
                      : grandchild_name;
            item.order = order;
            item.value = &e.value;
            item.child_container
                = portable_existing_xmp_indexed_container(portable_child_prefix,
                                                          portable_child);
            indexed_structured_indexed_nested->push_back(item);
            return false;
        }

        std::string_view grandchild_lang;
        if (parse_nested_structured_lang_alt_xmp_property_name(
                name, &base_name, &child_name, &grandchild_name,
                &grandchild_lang)) {
            const std::string_view portable_base
                = portable_property_name_for_existing_xmp(prefix, base_name);
            std::string_view portable_child_prefix;
            std::string_view portable_child;
            std::string_view portable_grandchild_prefix;
            std::string_view portable_grandchild;
            if (portable_base.empty()
                || !resolve_existing_xmp_component_to_portable(
                    prefix, child_name, &portable_child_prefix, &portable_child)
                || !resolve_existing_xmp_component_to_portable(
                    prefix, grandchild_name, &portable_grandchild_prefix,
                    &portable_grandchild)
                || xmp_property_is_nonportable_blob(prefix, portable_base)
                || xmp_property_is_nonportable_blob(portable_child_prefix,
                                                    portable_child)
                || xmp_property_is_nonportable_blob(portable_grandchild_prefix,
                                                    portable_grandchild)
                || !portable_scalar_like_value_supported(arena, e.value)
                || !xmp_lang_value_is_safe(grandchild_lang)) {
                return false;
            }
            if (!standard_existing_xmp_base_accepts_shape(
                    prefix, portable_base, PortablePropertyShape::Structured)) {
                return false;
            }
            if (!standard_existing_xmp_structured_child_accepts_shape(
                    prefix, portable_base, portable_child_prefix,
                    portable_child, PortableStructuredChildShape::Resource)) {
                return false;
            }
            PortableStructuredChildShape required_nested_shape
                = PortableStructuredChildShape::Scalar;
            const bool has_required_nested_shape
                = standard_existing_xmp_required_nested_child_shape(
                    prefix, portable_base, portable_child, portable_grandchild,
                    &required_nested_shape);
            if (!standard_existing_xmp_nested_child_accepts_shape(
                    prefix, portable_base, portable_child, portable_grandchild,
                    PortableStructuredChildShape::LangAlt)) {
                if (has_required_nested_shape
                    && required_nested_shape
                           == PortableStructuredChildShape::Indexed
                    && grandchild_lang == "x-default"
                    && !existing_xmp_has_explicit_structured_nested_indexed_child(
                        *w, prefix, portable_base, 0U, portable_child,
                        portable_grandchild)) {
                    bool new_base_claim = false;
                    if (!claim_portable_property_key(
                            claims, prefix, portable_base,
                            PortablePropertyOwner::ExistingXmp,
                            PortablePropertyShape::Structured,
                            &new_base_claim)) {
                        return false;
                    }
                    if (!claim_portable_structured_nested_indexed_property_key(
                            structured_child_claims,
                            structured_nested_child_claims, prefix,
                            portable_base, portable_child_prefix,
                            portable_child, portable_grandchild)) {
                        return false;
                    }

                    PortableStructuredNestedIndexedProperty item;
                    item.prefix     = prefix;
                    item.base       = portable_base;
                    item.child      = child_name;
                    item.grandchild = grandchild_name;
                    item.index      = 1U;
                    item.order      = order;
                    item.value      = &e.value;
                    item.container  = portable_existing_xmp_indexed_container(
                        portable_grandchild_prefix, portable_grandchild);
                    structured_nested_indexed->push_back(item);
                }
                return false;
            }
            if (options.existing_standard_namespace_policy
                    == XmpExistingStandardNamespacePolicy::CanonicalizeManaged
                && existing_standard_portable_property_is_managed(prefix,
                                                                  portable_base)
                && generated_replacement_exists_for_existing_base_property(
                    generated_shapes, generated_lang_alt, prefix,
                    portable_base)) {
                return false;
            }
            if (options.existing_standard_namespace_policy
                    == XmpExistingStandardNamespacePolicy::CanonicalizeManaged
                && generated_replacement_exists_for_existing_flattened_nested_alias(
                    generated_shapes, generated_lang_alt, prefix, portable_base,
                    portable_child, portable_grandchild)) {
                return false;
            }

            bool new_base_claim = false;
            if (!claim_portable_property_key(claims, prefix, portable_base,
                                             PortablePropertyOwner::ExistingXmp,
                                             PortablePropertyShape::Structured,
                                             &new_base_claim)) {
                return false;
            }

            bool new_nested_claim = false;
            if (!claim_portable_structured_nested_lang_alt_property_key(
                    structured_child_claims, structured_nested_child_claims,
                    structured_nested_lang_alt_claims, prefix, portable_base,
                    portable_child_prefix, portable_child, portable_grandchild,
                    grandchild_lang, PortablePropertyOwner::ExistingXmp,
                    &new_nested_claim)
                || !new_nested_claim) {
                return false;
            }

            PortableStructuredNestedLangAltProperty item;
            item.prefix     = prefix;
            item.base       = portable_base;
            item.child      = child_name;
            item.grandchild = grandchild_name;
            item.lang       = grandchild_lang;
            item.order      = order;
            item.value      = &e.value;
            structured_nested_lang_alt->push_back(item);
            return false;
        }

        uint32_t nested_grandchild_index = 0U;
        if (parse_nested_structured_indexed_xmp_property_name(
                name, &base_name, &child_name, &grandchild_name,
                &nested_grandchild_index)) {
            const std::string_view portable_base
                = portable_property_name_for_existing_xmp(prefix, base_name);
            std::string_view portable_child_prefix;
            std::string_view portable_child;
            std::string_view portable_grandchild_prefix;
            std::string_view portable_grandchild;
            if (portable_base.empty()
                || !resolve_existing_xmp_component_to_portable(
                    prefix, child_name, &portable_child_prefix, &portable_child)
                || !resolve_existing_xmp_component_to_portable(
                    prefix, grandchild_name, &portable_grandchild_prefix,
                    &portable_grandchild)
                || xmp_property_is_nonportable_blob(prefix, portable_base)
                || xmp_property_is_nonportable_blob(portable_child_prefix,
                                                    portable_child)
                || xmp_property_is_nonportable_blob(portable_grandchild_prefix,
                                                    portable_grandchild)
                || !portable_scalar_like_value_supported(arena, e.value)) {
                return false;
            }
            if (!standard_existing_xmp_base_accepts_shape(
                    prefix, portable_base, PortablePropertyShape::Structured)) {
                return false;
            }
            if (!standard_existing_xmp_structured_child_accepts_shape(
                    prefix, portable_base, portable_child_prefix,
                    portable_child, PortableStructuredChildShape::Resource)) {
                return false;
            }
            PortableStructuredChildShape required_nested_shape
                = PortableStructuredChildShape::Scalar;
            const bool has_required_nested_shape
                = standard_existing_xmp_required_nested_child_shape(
                    prefix, portable_base, portable_child, portable_grandchild,
                    &required_nested_shape);
            if (!standard_existing_xmp_nested_child_accepts_shape(
                    prefix, portable_base, portable_child, portable_grandchild,
                    PortableStructuredChildShape::Indexed)) {
                if (has_required_nested_shape
                    && required_nested_shape
                           == PortableStructuredChildShape::LangAlt
                    && nested_grandchild_index == 1U
                    && !existing_xmp_has_explicit_structured_nested_lang_alt_child(
                        *w, prefix, portable_base, 0U, portable_child,
                        portable_grandchild)) {
                    bool new_base_claim = false;
                    if (!claim_portable_property_key(
                            claims, prefix, portable_base,
                            PortablePropertyOwner::ExistingXmp,
                            PortablePropertyShape::Structured,
                            &new_base_claim)) {
                        return false;
                    }

                    bool new_nested_claim = false;
                    if (!claim_portable_structured_nested_lang_alt_property_key(
                            structured_child_claims,
                            structured_nested_child_claims,
                            structured_nested_lang_alt_claims, prefix,
                            portable_base, portable_child_prefix,
                            portable_child, portable_grandchild, "x-default",
                            PortablePropertyOwner::ExistingXmp,
                            &new_nested_claim)
                        || !new_nested_claim) {
                        return false;
                    }

                    PortableStructuredNestedLangAltProperty item;
                    item.prefix     = prefix;
                    item.base       = portable_base;
                    item.child      = child_name;
                    item.grandchild = grandchild_name;
                    item.lang       = "x-default";
                    item.order      = order;
                    item.value      = &e.value;
                    structured_nested_lang_alt->push_back(item);
                }
                return false;
            }
            if (options.existing_standard_namespace_policy
                    == XmpExistingStandardNamespacePolicy::CanonicalizeManaged
                && existing_standard_portable_property_is_managed(prefix,
                                                                  portable_base)
                && generated_replacement_exists_for_existing_base_property(
                    generated_shapes, generated_lang_alt, prefix,
                    portable_base)) {
                return false;
            }
            if (options.existing_standard_namespace_policy
                    == XmpExistingStandardNamespacePolicy::CanonicalizeManaged
                && generated_replacement_exists_for_existing_flattened_nested_alias(
                    generated_shapes, generated_lang_alt, prefix, portable_base,
                    portable_child, portable_grandchild)) {
                return false;
            }

            bool new_base_claim = false;
            if (!claim_portable_property_key(claims, prefix, portable_base,
                                             PortablePropertyOwner::ExistingXmp,
                                             PortablePropertyShape::Structured,
                                             &new_base_claim)) {
                return false;
            }

            if (!claim_portable_structured_nested_indexed_property_key(
                    structured_child_claims, structured_nested_child_claims,
                    prefix, portable_base, portable_child_prefix,
                    portable_child, portable_grandchild)) {
                return false;
            }

            PortableStructuredNestedIndexedProperty item;
            item.prefix     = prefix;
            item.base       = portable_base;
            item.child      = child_name;
            item.grandchild = grandchild_name;
            item.index      = nested_grandchild_index;
            item.order      = order;
            item.value      = &e.value;
            item.container  = portable_existing_xmp_indexed_container(
                portable_grandchild_prefix, portable_grandchild);
            structured_nested_indexed->push_back(item);
            return false;
        }

        uint32_t nested_lang_item_index = 0U;
        if (parse_indexed_nested_structured_lang_alt_xmp_property_name(
                name, &base_name, &nested_lang_item_index, &child_name,
                &grandchild_name, &grandchild_lang)) {
            const std::string_view portable_base
                = portable_property_name_for_existing_xmp(prefix, base_name);
            std::string_view portable_child_prefix;
            std::string_view portable_child;
            std::string_view portable_grandchild_prefix;
            std::string_view portable_grandchild;
            if (portable_base.empty()
                || !resolve_existing_xmp_component_to_portable(
                    prefix, child_name, &portable_child_prefix, &portable_child)
                || !resolve_existing_xmp_component_to_portable(
                    prefix, grandchild_name, &portable_grandchild_prefix,
                    &portable_grandchild)
                || xmp_property_is_nonportable_blob(prefix, portable_base)
                || xmp_property_is_nonportable_blob(portable_child_prefix,
                                                    portable_child)
                || xmp_property_is_nonportable_blob(portable_grandchild_prefix,
                                                    portable_grandchild)
                || !portable_scalar_like_value_supported(arena, e.value)
                || !xmp_lang_value_is_safe(grandchild_lang)) {
                return false;
            }
            if (!standard_existing_xmp_base_accepts_shape(
                    prefix, portable_base,
                    PortablePropertyShape::StructuredIndexed)) {
                return false;
            }
            if (!standard_existing_xmp_structured_child_accepts_shape(
                    prefix, portable_base, portable_child_prefix,
                    portable_child, PortableStructuredChildShape::Resource)) {
                return false;
            }
            PortableStructuredChildShape required_nested_shape
                = PortableStructuredChildShape::Scalar;
            const bool has_required_nested_shape
                = standard_existing_xmp_required_nested_child_shape(
                    prefix, portable_base, portable_child, portable_grandchild,
                    &required_nested_shape);
            if (!standard_existing_xmp_nested_child_accepts_shape(
                    prefix, portable_base, portable_child, portable_grandchild,
                    PortableStructuredChildShape::LangAlt)) {
                if (has_required_nested_shape
                    && required_nested_shape
                           == PortableStructuredChildShape::Indexed
                    && grandchild_lang == "x-default"
                    && !existing_xmp_has_explicit_structured_nested_indexed_child(
                        *w, prefix, portable_base, nested_lang_item_index,
                        portable_child, portable_grandchild)) {
                    bool new_base_claim = false;
                    if (!claim_portable_property_key(
                            claims, prefix, portable_base,
                            PortablePropertyOwner::ExistingXmp,
                            PortablePropertyShape::StructuredIndexed,
                            &new_base_claim)) {
                        return false;
                    }
                    if (!claim_portable_indexed_structured_nested_indexed_property_key(
                            indexed_structured_child_claims,
                            indexed_structured_nested_child_claims, prefix,
                            portable_base, nested_lang_item_index,
                            portable_child_prefix, portable_child,
                            portable_grandchild)) {
                        return false;
                    }

                    PortableIndexedStructuredNestedIndexedProperty item;
                    item.prefix     = prefix;
                    item.base       = portable_base;
                    item.item_index = nested_lang_item_index;
                    item.child      = child_name;
                    item.grandchild = grandchild_name;
                    item.index      = 1U;
                    item.order      = order;
                    item.value      = &e.value;
                    item.container  = portable_existing_xmp_indexed_container(
                        portable_grandchild_prefix, portable_grandchild);
                    indexed_structured_nested_indexed->push_back(item);
                }
                return false;
            }
            if (options.existing_standard_namespace_policy
                    == XmpExistingStandardNamespacePolicy::CanonicalizeManaged
                && existing_standard_portable_property_is_managed(prefix,
                                                                  portable_base)
                && generated_replacement_exists_for_existing_base_property(
                    generated_shapes, generated_lang_alt, prefix,
                    portable_base)) {
                return false;
            }

            bool new_base_claim = false;
            if (!claim_portable_property_key(
                    claims, prefix, portable_base,
                    PortablePropertyOwner::ExistingXmp,
                    PortablePropertyShape::StructuredIndexed,
                    &new_base_claim)) {
                return false;
            }

            bool new_nested_claim = false;
            if (!claim_portable_indexed_structured_nested_lang_alt_property_key(
                    indexed_structured_child_claims,
                    indexed_structured_nested_child_claims,
                    indexed_structured_nested_lang_alt_claims, prefix,
                    portable_base, nested_lang_item_index,
                    portable_child_prefix, portable_child, portable_grandchild,
                    grandchild_lang, PortablePropertyOwner::ExistingXmp,
                    &new_nested_claim)
                || !new_nested_claim) {
                return false;
            }

            PortableIndexedStructuredNestedLangAltProperty item;
            item.prefix     = prefix;
            item.base       = portable_base;
            item.item_index = nested_lang_item_index;
            item.child      = child_name;
            item.grandchild = grandchild_name;
            item.lang       = grandchild_lang;
            item.order      = order;
            item.value      = &e.value;
            indexed_structured_nested_lang_alt->push_back(item);
            return false;
        }

        uint32_t nested_index_item_index = 0U;
        if (parse_indexed_nested_structured_indexed_xmp_property_name(
                name, &base_name, &nested_index_item_index, &child_name,
                &grandchild_name, &nested_grandchild_index)) {
            const std::string_view portable_base
                = portable_property_name_for_existing_xmp(prefix, base_name);
            std::string_view portable_child_prefix;
            std::string_view portable_child;
            std::string_view portable_grandchild_prefix;
            std::string_view portable_grandchild;
            if (portable_base.empty()
                || !resolve_existing_xmp_component_to_portable(
                    prefix, child_name, &portable_child_prefix, &portable_child)
                || !resolve_existing_xmp_component_to_portable(
                    prefix, grandchild_name, &portable_grandchild_prefix,
                    &portable_grandchild)
                || xmp_property_is_nonportable_blob(prefix, portable_base)
                || xmp_property_is_nonportable_blob(portable_child_prefix,
                                                    portable_child)
                || xmp_property_is_nonportable_blob(portable_grandchild_prefix,
                                                    portable_grandchild)
                || !portable_scalar_like_value_supported(arena, e.value)) {
                return false;
            }
            if (!standard_existing_xmp_base_accepts_shape(
                    prefix, portable_base,
                    PortablePropertyShape::StructuredIndexed)) {
                return false;
            }
            if (!standard_existing_xmp_structured_child_accepts_shape(
                    prefix, portable_base, portable_child_prefix,
                    portable_child, PortableStructuredChildShape::Resource)) {
                return false;
            }
            PortableStructuredChildShape required_nested_shape
                = PortableStructuredChildShape::Scalar;
            const bool has_required_nested_shape
                = standard_existing_xmp_required_nested_child_shape(
                    prefix, portable_base, portable_child, portable_grandchild,
                    &required_nested_shape);
            if (!standard_existing_xmp_nested_child_accepts_shape(
                    prefix, portable_base, portable_child, portable_grandchild,
                    PortableStructuredChildShape::Indexed)) {
                if (has_required_nested_shape
                    && required_nested_shape
                           == PortableStructuredChildShape::LangAlt
                    && nested_grandchild_index == 1U
                    && !existing_xmp_has_explicit_structured_nested_lang_alt_child(
                        *w, prefix, portable_base, nested_index_item_index,
                        portable_child, portable_grandchild)) {
                    bool new_base_claim = false;
                    if (!claim_portable_property_key(
                            claims, prefix, portable_base,
                            PortablePropertyOwner::ExistingXmp,
                            PortablePropertyShape::StructuredIndexed,
                            &new_base_claim)) {
                        return false;
                    }

                    bool new_nested_claim = false;
                    if (!claim_portable_indexed_structured_nested_lang_alt_property_key(
                            indexed_structured_child_claims,
                            indexed_structured_nested_child_claims,
                            indexed_structured_nested_lang_alt_claims, prefix,
                            portable_base, nested_index_item_index,
                            portable_child_prefix, portable_child,
                            portable_grandchild, "x-default",
                            PortablePropertyOwner::ExistingXmp,
                            &new_nested_claim)
                        || !new_nested_claim) {
                        return false;
                    }

                    PortableIndexedStructuredNestedLangAltProperty item;
                    item.prefix     = prefix;
                    item.base       = portable_base;
                    item.item_index = nested_index_item_index;
                    item.child      = child_name;
                    item.grandchild = grandchild_name;
                    item.lang       = "x-default";
                    item.order      = order;
                    item.value      = &e.value;
                    indexed_structured_nested_lang_alt->push_back(item);
                }
                return false;
            }
            if (options.existing_standard_namespace_policy
                    == XmpExistingStandardNamespacePolicy::CanonicalizeManaged
                && existing_standard_portable_property_is_managed(prefix,
                                                                  portable_base)
                && generated_replacement_exists_for_existing_base_property(
                    generated_shapes, generated_lang_alt, prefix,
                    portable_base)) {
                return false;
            }

            bool new_base_claim = false;
            if (!claim_portable_property_key(
                    claims, prefix, portable_base,
                    PortablePropertyOwner::ExistingXmp,
                    PortablePropertyShape::StructuredIndexed,
                    &new_base_claim)) {
                return false;
            }

            if (!claim_portable_indexed_structured_nested_indexed_property_key(
                    indexed_structured_child_claims,
                    indexed_structured_nested_child_claims, prefix,
                    portable_base, nested_index_item_index,
                    portable_child_prefix, portable_child,
                    portable_grandchild)) {
                return false;
            }

            PortableIndexedStructuredNestedIndexedProperty item;
            item.prefix     = prefix;
            item.base       = portable_base;
            item.item_index = nested_index_item_index;
            item.child      = child_name;
            item.grandchild = grandchild_name;
            item.index      = nested_grandchild_index;
            item.order      = order;
            item.value      = &e.value;
            item.container  = portable_existing_xmp_indexed_container(
                portable_grandchild_prefix, portable_grandchild);
            indexed_structured_nested_indexed->push_back(item);
            return false;
        }

        std::string_view child_lang;
        if (parse_structured_lang_alt_xmp_property_name(name, &base_name,
                                                        &child_name,
                                                        &child_lang)) {
            std::string_view raw_child_prefix;
            std::string_view raw_child_name;
            if (!split_qualified_xmp_property_name(child_name,
                                                   &raw_child_prefix,
                                                   &raw_child_name)) {
                return false;
            }
            const std::string_view portable_base
                = portable_property_name_for_existing_xmp(prefix, base_name);
            const std::string_view portable_child_prefix
                = raw_child_prefix.empty() ? prefix : raw_child_prefix;
            const std::string_view portable_child
                = portable_property_name_for_existing_xmp(portable_child_prefix,
                                                          raw_child_name);
            if (portable_base.empty() || portable_child.empty()
                || xmp_property_is_nonportable_blob(prefix, portable_base)
                || xmp_property_is_nonportable_blob(portable_child_prefix,
                                                    portable_child)
                || !portable_scalar_like_value_supported(arena, e.value)
                || !xmp_lang_value_is_safe(child_lang)) {
                return false;
            }
            if (!standard_existing_xmp_base_accepts_shape(
                    prefix, portable_base, PortablePropertyShape::Structured)) {
                return false;
            }
            if (options.existing_standard_namespace_policy
                    == XmpExistingStandardNamespacePolicy::CanonicalizeManaged
                && generated_replacement_exists_for_existing_structured_child_alias(
                    generated_shapes, generated_lang_alt, prefix, portable_base,
                    portable_child_prefix, portable_child)) {
                return false;
            }
            if (!standard_existing_xmp_structured_child_accepts_shape(
                    prefix, portable_base, portable_child_prefix,
                    portable_child, PortableStructuredChildShape::LangAlt)) {
                PortableStructuredChildShape required_child_shape
                    = PortableStructuredChildShape::Scalar;
                const bool has_required_child_shape
                    = standard_existing_xmp_required_structured_child_shape(
                        prefix, portable_base, portable_child_prefix,
                        portable_child, &required_child_shape);
                if (has_required_child_shape
                    && required_child_shape
                           == PortableStructuredChildShape::Scalar
                    && child_lang == "x-default"
                    && !existing_xmp_has_explicit_structured_scalar_child(
                        *w, prefix, portable_base, current_entry_index, 0U,
                        portable_child_prefix, portable_child)) {
                    bool new_claim = false;
                    if (!claim_portable_property_key(
                            claims, prefix, portable_base,
                            PortablePropertyOwner::ExistingXmp,
                            PortablePropertyShape::Structured, &new_claim)) {
                        return false;
                    }
                    if (!claim_portable_structured_child_key(
                            structured_child_claims, prefix, portable_base,
                            portable_child_prefix, portable_child,
                            PortableStructuredChildShape::Scalar)) {
                        return false;
                    }

                    PortableStructuredProperty item;
                    item.prefix       = prefix;
                    item.base         = portable_base;
                    item.child_prefix = portable_child_prefix;
                    item.child        = portable_child;
                    item.order        = order;
                    item.value        = &e.value;
                    structured->push_back(item);
                } else if (has_required_child_shape
                           && required_child_shape
                                  == PortableStructuredChildShape::Indexed
                           && child_lang == "x-default"
                           && !existing_xmp_has_explicit_structured_indexed_child(
                               *w, prefix, portable_base, entries.size(), 0U,
                               portable_child_prefix, portable_child)) {
                    bool new_claim = false;
                    if (!claim_portable_property_key(
                            claims, prefix, portable_base,
                            PortablePropertyOwner::ExistingXmp,
                            PortablePropertyShape::Structured, &new_claim)) {
                        return false;
                    }
                    if (!claim_portable_structured_child_key(
                            structured_child_claims, prefix, portable_base,
                            portable_child_prefix, portable_child,
                            PortableStructuredChildShape::Indexed)) {
                        return false;
                    }

                    PortableStructuredIndexedProperty item;
                    item.prefix       = prefix;
                    item.base         = portable_base;
                    item.child_prefix = portable_child_prefix;
                    item.child        = portable_child;
                    item.index        = 1U;
                    item.order        = order;
                    item.value        = &e.value;
                    item.container    = portable_existing_xmp_indexed_container(
                        portable_child_prefix, portable_child);
                    structured_indexed->push_back(item);
                }
                return false;
            }
            if (options.existing_standard_namespace_policy
                    == XmpExistingStandardNamespacePolicy::CanonicalizeManaged
                && existing_standard_portable_property_is_managed(prefix,
                                                                  portable_base)
                && generated_replacement_exists_for_existing_base_property(
                    generated_shapes, generated_lang_alt, prefix,
                    portable_base)) {
                return false;
            }
            if (options.existing_standard_namespace_policy
                    == XmpExistingStandardNamespacePolicy::CanonicalizeManaged
                && generated_replacement_exists_for_existing_structured_child_alias(
                    generated_shapes, generated_lang_alt, prefix, portable_base,
                    portable_child_prefix, portable_child)) {
                return false;
            }

            bool new_base_claim = false;
            if (!claim_portable_property_key(claims, prefix, portable_base,
                                             PortablePropertyOwner::ExistingXmp,
                                             PortablePropertyShape::Structured,
                                             &new_base_claim)) {
                return false;
            }

            bool new_lang_claim = false;
            if (!claim_portable_structured_lang_alt_property_key(
                    structured_child_claims, structured_lang_alt_claims, prefix,
                    portable_base, portable_child_prefix, portable_child,
                    child_lang, PortablePropertyOwner::ExistingXmp,
                    &new_lang_claim)
                || !new_lang_claim) {
                return false;
            }

            PortableStructuredLangAltProperty item;
            item.prefix       = prefix;
            item.base         = portable_base;
            item.child_prefix = portable_child_prefix;
            item.child        = portable_child;
            item.lang         = child_lang;
            item.order        = order;
            item.value        = &e.value;
            structured_lang_alt->push_back(item);
            return false;
        }

        uint32_t item_lang_index = 0U;
        if (parse_indexed_structured_lang_alt_xmp_property_name(
                name, &base_name, &item_lang_index, &child_name, &child_lang)) {
            std::string_view raw_child_prefix;
            std::string_view raw_child_name;
            if (!split_qualified_xmp_property_name(child_name,
                                                   &raw_child_prefix,
                                                   &raw_child_name)) {
                return false;
            }
            const std::string_view portable_base
                = portable_property_name_for_existing_xmp(prefix, base_name);
            const std::string_view portable_child_prefix
                = raw_child_prefix.empty() ? prefix : raw_child_prefix;
            const std::string_view portable_child
                = portable_property_name_for_existing_xmp(portable_child_prefix,
                                                          raw_child_name);
            if (portable_base.empty() || portable_child.empty()
                || xmp_property_is_nonportable_blob(prefix, portable_base)
                || xmp_property_is_nonportable_blob(portable_child_prefix,
                                                    portable_child)
                || !portable_scalar_like_value_supported(arena, e.value)
                || !xmp_lang_value_is_safe(child_lang)) {
                return false;
            }
            if (!standard_existing_xmp_base_accepts_shape(
                    prefix, portable_base,
                    PortablePropertyShape::StructuredIndexed)) {
                return false;
            }
            if (!standard_existing_xmp_structured_child_accepts_shape(
                    prefix, portable_base, portable_child_prefix,
                    portable_child, PortableStructuredChildShape::LangAlt)) {
                PortableStructuredChildShape required_child_shape
                    = PortableStructuredChildShape::Scalar;
                const bool has_required_child_shape
                    = standard_existing_xmp_required_structured_child_shape(
                        prefix, portable_base, portable_child_prefix,
                        portable_child, &required_child_shape);
                if (has_required_child_shape
                    && required_child_shape
                           == PortableStructuredChildShape::Scalar
                    && child_lang == "x-default"
                    && !existing_xmp_has_explicit_structured_scalar_child(
                        *w, prefix, portable_base, current_entry_index,
                        item_lang_index, portable_child_prefix,
                        portable_child)) {
                    bool new_claim = false;
                    if (!claim_portable_property_key(
                            claims, prefix, portable_base,
                            PortablePropertyOwner::ExistingXmp,
                            PortablePropertyShape::StructuredIndexed,
                            &new_claim)) {
                        return false;
                    }
                    if (!claim_portable_indexed_structured_child_key(
                            indexed_structured_child_claims, prefix,
                            portable_base, item_lang_index,
                            portable_child_prefix, portable_child,
                            PortableStructuredChildShape::Scalar)) {
                        return false;
                    }

                    PortableIndexedStructuredProperty item;
                    item.prefix       = prefix;
                    item.base         = portable_base;
                    item.item_index   = item_lang_index;
                    item.child_prefix = portable_child_prefix;
                    item.child        = portable_child;
                    item.order        = order;
                    item.value        = &e.value;
                    indexed_structured->push_back(item);
                } else if (
                    has_required_child_shape
                    && required_child_shape
                           == PortableStructuredChildShape::Indexed
                    && child_lang == "x-default"
                    && !existing_xmp_has_explicit_structured_indexed_child(
                        *w, prefix, portable_base, entries.size(),
                        item_lang_index, portable_child_prefix, portable_child)
                    && !existing_xmp_has_explicit_indexed_structured_indexed_nested_child(
                        *w, prefix, portable_base, item_lang_index,
                        portable_child_prefix, portable_child)) {
                    bool new_claim = false;
                    if (!claim_portable_property_key(
                            claims, prefix, portable_base,
                            PortablePropertyOwner::ExistingXmp,
                            PortablePropertyShape::StructuredIndexed,
                            &new_claim)) {
                        return false;
                    }
                    if (!claim_portable_indexed_structured_child_key(
                            indexed_structured_child_claims, prefix,
                            portable_base, item_lang_index,
                            portable_child_prefix, portable_child,
                            PortableStructuredChildShape::Indexed)) {
                        return false;
                    }

                    PortableIndexedStructuredIndexedProperty item;
                    item.prefix       = prefix;
                    item.base         = portable_base;
                    item.item_index   = item_lang_index;
                    item.child_prefix = portable_child_prefix;
                    item.child        = portable_child;
                    item.index        = 1U;
                    item.order        = order;
                    item.value        = &e.value;
                    item.container    = portable_existing_xmp_indexed_container(
                        portable_child_prefix, portable_child);
                    indexed_structured_indexed->push_back(item);
                }
                return false;
            }
            if (options.existing_standard_namespace_policy
                    == XmpExistingStandardNamespacePolicy::CanonicalizeManaged
                && existing_standard_portable_property_is_managed(prefix,
                                                                  portable_base)
                && generated_replacement_exists_for_existing_base_property(
                    generated_shapes, generated_lang_alt, prefix,
                    portable_base)) {
                return false;
            }

            bool new_base_claim = false;
            if (!claim_portable_property_key(
                    claims, prefix, portable_base,
                    PortablePropertyOwner::ExistingXmp,
                    PortablePropertyShape::StructuredIndexed,
                    &new_base_claim)) {
                return false;
            }

            bool new_lang_claim = false;
            if (!claim_portable_indexed_structured_lang_alt_property_key(
                    indexed_structured_child_claims,
                    indexed_structured_lang_alt_claims, prefix, portable_base,
                    item_lang_index, portable_child_prefix, portable_child,
                    child_lang, PortablePropertyOwner::ExistingXmp,
                    &new_lang_claim)
                || !new_lang_claim) {
                return false;
            }

            PortableIndexedStructuredLangAltProperty item;
            item.prefix       = prefix;
            item.base         = portable_base;
            item.item_index   = item_lang_index;
            item.child_prefix = portable_child_prefix;
            item.child        = portable_child;
            item.lang         = child_lang;
            item.order        = order;
            item.value        = &e.value;
            indexed_structured_lang_alt->push_back(item);
            return false;
        }

        uint32_t child_index = 0U;
        if (parse_structured_indexed_xmp_property_name(name, &base_name,
                                                       &child_name,
                                                       &child_index)) {
            const std::string_view portable_base
                = portable_property_name_for_existing_xmp(prefix, base_name);
            std::string_view portable_child_prefix;
            std::string_view portable_child;
            bool normalized_child = false;
            if (!resolve_existing_xmp_structured_child_to_portable(
                    prefix, portable_base, child_name, &portable_child_prefix,
                    &portable_child, &normalized_child)) {
                return false;
            }
            if (portable_base.empty() || portable_child.empty()
                || xmp_property_is_nonportable_blob(prefix, portable_base)
                || xmp_property_is_nonportable_blob(portable_child_prefix,
                                                    portable_child)
                || !portable_scalar_like_value_supported(arena, e.value)) {
                return false;
            }
            if (!standard_existing_xmp_base_accepts_shape(
                    prefix, portable_base, PortablePropertyShape::Structured)) {
                return false;
            }
            if (options.existing_standard_namespace_policy
                    == XmpExistingStandardNamespacePolicy::CanonicalizeManaged
                && generated_replacement_exists_for_existing_structured_child_alias(
                    generated_shapes, generated_lang_alt, prefix, portable_base,
                    portable_child_prefix, portable_child)) {
                return false;
            }
            if (!standard_existing_xmp_structured_child_accepts_shape(
                    prefix, portable_base, portable_child_prefix,
                    portable_child, PortableStructuredChildShape::Indexed)) {
                PortableStructuredChildShape required_child_shape
                    = PortableStructuredChildShape::Scalar;
                const bool has_required_child_shape
                    = standard_existing_xmp_required_structured_child_shape(
                        prefix, portable_base, portable_child_prefix,
                        portable_child, &required_child_shape);
                if (has_required_child_shape
                    && required_child_shape
                           == PortableStructuredChildShape::Scalar
                    && child_index == 1U
                    && !existing_xmp_has_explicit_structured_scalar_child(
                        *w, prefix, portable_base, current_entry_index, 0U,
                        portable_child_prefix, portable_child)) {
                    bool new_claim = false;
                    if (!claim_portable_property_key(
                            claims, prefix, portable_base,
                            PortablePropertyOwner::ExistingXmp,
                            PortablePropertyShape::Structured, &new_claim)) {
                        return false;
                    }
                    if (!claim_portable_structured_child_key(
                            structured_child_claims, prefix, portable_base,
                            portable_child_prefix, portable_child,
                            PortableStructuredChildShape::Scalar)) {
                        return false;
                    }

                    PortableStructuredProperty item;
                    item.prefix       = prefix;
                    item.base         = portable_base;
                    item.child_prefix = portable_child_prefix;
                    item.child        = portable_child;
                    item.order        = order;
                    item.value        = &e.value;
                    structured->push_back(item);
                } else if (has_required_child_shape
                           && required_child_shape
                                  == PortableStructuredChildShape::LangAlt
                           && child_index == 1U
                           && !existing_xmp_has_explicit_structured_lang_alt_child(
                               *w, prefix, portable_base, 0U,
                               portable_child_prefix, portable_child)) {
                    bool new_base_claim = false;
                    if (!claim_portable_property_key(
                            claims, prefix, portable_base,
                            PortablePropertyOwner::ExistingXmp,
                            PortablePropertyShape::Structured,
                            &new_base_claim)) {
                        return false;
                    }

                    bool new_lang_claim = false;
                    if (!claim_portable_structured_lang_alt_property_key(
                            structured_child_claims, structured_lang_alt_claims,
                            prefix, portable_base, portable_child_prefix,
                            portable_child, "x-default",
                            PortablePropertyOwner::ExistingXmp, &new_lang_claim)
                        || !new_lang_claim) {
                        return false;
                    }

                    PortableStructuredLangAltProperty item;
                    item.prefix       = prefix;
                    item.base         = portable_base;
                    item.child_prefix = portable_child_prefix;
                    item.child        = portable_child;
                    item.lang         = "x-default";
                    item.order        = order;
                    item.value        = &e.value;
                    structured_lang_alt->push_back(item);
                }
                return false;
            }
            if (normalized_child
                && existing_xmp_has_explicit_structured_indexed_child_item(
                    *w, prefix, portable_base, current_entry_index, 0U,
                    portable_child_prefix, portable_child, child_index)) {
                return false;
            }
            if (options.existing_standard_namespace_policy
                    == XmpExistingStandardNamespacePolicy::CanonicalizeManaged
                && existing_standard_portable_property_is_managed(prefix,
                                                                  portable_base)
                && generated_replacement_exists_for_existing_base_property(
                    generated_shapes, generated_lang_alt, prefix,
                    portable_base)) {
                return false;
            }
            if (options.existing_standard_namespace_policy
                    == XmpExistingStandardNamespacePolicy::CanonicalizeManaged
                && generated_replacement_exists_for_existing_structured_child_alias(
                    generated_shapes, generated_lang_alt, prefix, portable_base,
                    portable_child_prefix, portable_child)) {
                return false;
            }

            bool new_base_claim = false;
            if (!claim_portable_property_key(claims, prefix, portable_base,
                                             PortablePropertyOwner::ExistingXmp,
                                             PortablePropertyShape::Structured,
                                             &new_base_claim)) {
                return false;
            }
            if (!claim_portable_structured_child_key(
                    structured_child_claims, prefix, portable_base,
                    portable_child_prefix, portable_child,
                    PortableStructuredChildShape::Indexed)) {
                return false;
            }

            PortableStructuredIndexedProperty item;
            item.prefix       = prefix;
            item.base         = portable_base;
            item.child_prefix = portable_child_prefix;
            item.child        = portable_child;
            item.index        = child_index;
            item.order        = order;
            item.value        = &e.value;
            item.container
                = portable_existing_xmp_indexed_container(portable_child_prefix,
                                                          portable_child);
            structured_indexed->push_back(item);
            return false;
        }

        uint32_t item_index       = 0U;
        uint32_t child_item_index = 0U;
        if (parse_indexed_structured_indexed_xmp_property_name(
                name, &base_name, &item_index, &child_name, &child_item_index)) {
            const std::string_view portable_base
                = portable_property_name_for_existing_xmp(prefix, base_name);
            std::string_view portable_child_prefix;
            std::string_view portable_child;
            bool normalized_child = false;
            if (!resolve_existing_xmp_structured_child_to_portable(
                    prefix, portable_base, child_name, &portable_child_prefix,
                    &portable_child, &normalized_child)) {
                return false;
            }
            if (portable_base.empty() || portable_child.empty()
                || xmp_property_is_nonportable_blob(prefix, portable_base)
                || xmp_property_is_nonportable_blob(portable_child_prefix,
                                                    portable_child)
                || !portable_scalar_like_value_supported(arena, e.value)) {
                return false;
            }
            if (!standard_existing_xmp_base_accepts_shape(
                    prefix, portable_base,
                    PortablePropertyShape::StructuredIndexed)) {
                return false;
            }
            if (!standard_existing_xmp_structured_child_accepts_shape(
                    prefix, portable_base, portable_child_prefix,
                    portable_child, PortableStructuredChildShape::Indexed)) {
                PortableStructuredChildShape required_child_shape
                    = PortableStructuredChildShape::Scalar;
                const bool has_required_child_shape
                    = standard_existing_xmp_required_structured_child_shape(
                        prefix, portable_base, portable_child_prefix,
                        portable_child, &required_child_shape);
                if (has_required_child_shape
                    && required_child_shape
                           == PortableStructuredChildShape::Scalar
                    && child_item_index == 1U
                    && !existing_xmp_has_explicit_structured_scalar_child(
                        *w, prefix, portable_base, current_entry_index,
                        item_index, portable_child_prefix, portable_child)) {
                    bool new_claim = false;
                    if (!claim_portable_property_key(
                            claims, prefix, portable_base,
                            PortablePropertyOwner::ExistingXmp,
                            PortablePropertyShape::StructuredIndexed,
                            &new_claim)) {
                        return false;
                    }
                    if (!claim_portable_indexed_structured_child_key(
                            indexed_structured_child_claims, prefix,
                            portable_base, item_index, portable_child_prefix,
                            portable_child,
                            PortableStructuredChildShape::Scalar)) {
                        return false;
                    }

                    PortableIndexedStructuredProperty item;
                    item.prefix       = prefix;
                    item.base         = portable_base;
                    item.item_index   = item_index;
                    item.child_prefix = portable_child_prefix;
                    item.child        = portable_child;
                    item.order        = order;
                    item.value        = &e.value;
                    indexed_structured->push_back(item);
                } else if (has_required_child_shape
                           && required_child_shape
                                  == PortableStructuredChildShape::LangAlt
                           && child_item_index == 1U
                           && !existing_xmp_has_explicit_structured_lang_alt_child(
                               *w, prefix, portable_base, item_index,
                               portable_child_prefix, portable_child)) {
                    bool new_base_claim = false;
                    if (!claim_portable_property_key(
                            claims, prefix, portable_base,
                            PortablePropertyOwner::ExistingXmp,
                            PortablePropertyShape::StructuredIndexed,
                            &new_base_claim)) {
                        return false;
                    }

                    bool new_lang_claim = false;
                    if (!claim_portable_indexed_structured_lang_alt_property_key(
                            indexed_structured_child_claims,
                            indexed_structured_lang_alt_claims, prefix,
                            portable_base, item_index, portable_child_prefix,
                            portable_child, "x-default",
                            PortablePropertyOwner::ExistingXmp, &new_lang_claim)
                        || !new_lang_claim) {
                        return false;
                    }

                    PortableIndexedStructuredLangAltProperty item;
                    item.prefix       = prefix;
                    item.base         = portable_base;
                    item.item_index   = item_index;
                    item.child_prefix = portable_child_prefix;
                    item.child        = portable_child;
                    item.lang         = "x-default";
                    item.order        = order;
                    item.value        = &e.value;
                    indexed_structured_lang_alt->push_back(item);
                }
                return false;
            }
            if (normalized_child
                && existing_xmp_has_explicit_structured_indexed_child_item(
                    *w, prefix, portable_base, current_entry_index, item_index,
                    portable_child_prefix, portable_child, child_item_index)) {
                return false;
            }
            if (options.existing_standard_namespace_policy
                    == XmpExistingStandardNamespacePolicy::CanonicalizeManaged
                && existing_standard_portable_property_is_managed(prefix,
                                                                  portable_base)
                && generated_replacement_exists_for_existing_base_property(
                    generated_shapes, generated_lang_alt, prefix,
                    portable_base)) {
                return false;
            }

            bool new_base_claim = false;
            if (!claim_portable_property_key(
                    claims, prefix, portable_base,
                    PortablePropertyOwner::ExistingXmp,
                    PortablePropertyShape::StructuredIndexed,
                    &new_base_claim)) {
                return false;
            }
            if (!claim_portable_indexed_structured_child_key(
                    indexed_structured_child_claims, prefix, portable_base,
                    item_index, portable_child_prefix, portable_child,
                    PortableStructuredChildShape::Indexed)) {
                return false;
            }

            PortableIndexedStructuredIndexedProperty item;
            item.prefix       = prefix;
            item.base         = portable_base;
            item.item_index   = item_index;
            item.child_prefix = portable_child_prefix;
            item.child        = portable_child;
            item.index        = child_item_index;
            item.order        = order;
            item.value        = &e.value;
            item.container
                = portable_existing_xmp_indexed_container(portable_child_prefix,
                                                          portable_child);
            indexed_structured_indexed->push_back(item);
            return false;
        }

        if (!parse_structured_xmp_property_name(name, &base_name, &child_name)) {
            uint32_t parsed_item_index = 0U;
            if (!parse_indexed_structured_xmp_property_name(name, &base_name,
                                                            &parsed_item_index,
                                                            &child_name)) {
                return false;
            }

            const std::string_view portable_base
                = portable_property_name_for_existing_xmp(prefix, base_name);
            std::string_view portable_child_prefix;
            std::string_view portable_child;
            bool normalized_child = false;
            if (!resolve_existing_xmp_structured_child_to_portable(
                    prefix, portable_base, child_name, &portable_child_prefix,
                    &portable_child, &normalized_child)) {
                return false;
            }
            if (portable_base.empty() || portable_child.empty()
                || xmp_property_is_nonportable_blob(prefix, portable_base)
                || xmp_property_is_nonportable_blob(portable_child_prefix,
                                                    portable_child)
                || !portable_scalar_like_value_supported(arena, e.value)) {
                return false;
            }
            if (!standard_existing_xmp_base_accepts_shape(
                    prefix, portable_base,
                    PortablePropertyShape::StructuredIndexed)) {
                return false;
            }
            if (options.existing_standard_namespace_policy
                    == XmpExistingStandardNamespacePolicy::CanonicalizeManaged
                && existing_standard_portable_property_is_managed(prefix,
                                                                  portable_base)
                && generated_replacement_exists_for_existing_base_property(
                    generated_shapes, generated_lang_alt, prefix,
                    portable_base)) {
                return false;
            }

            PortableStructuredChildShape required_child_shape
                = PortableStructuredChildShape::Scalar;
            const bool has_required_child_shape
                = standard_existing_xmp_required_structured_child_shape(
                    prefix, portable_base, portable_child_prefix,
                    portable_child, &required_child_shape);
            if (!standard_existing_xmp_structured_child_accepts_shape(
                    prefix, portable_base, portable_child_prefix,
                    portable_child, PortableStructuredChildShape::Scalar)) {
                if (has_required_child_shape
                    && required_child_shape
                           == PortableStructuredChildShape::LangAlt
                    && !existing_xmp_has_explicit_structured_lang_alt_child(
                        *w, prefix, portable_base, parsed_item_index,
                        portable_child_prefix, portable_child)) {
                    bool new_base_claim = false;
                    if (!claim_portable_property_key(
                            claims, prefix, portable_base,
                            PortablePropertyOwner::ExistingXmp,
                            PortablePropertyShape::StructuredIndexed,
                            &new_base_claim)) {
                        return false;
                    }

                    bool new_lang_claim = false;
                    if (!claim_portable_indexed_structured_lang_alt_property_key(
                            indexed_structured_child_claims,
                            indexed_structured_lang_alt_claims, prefix,
                            portable_base, parsed_item_index,
                            portable_child_prefix, portable_child, "x-default",
                            PortablePropertyOwner::ExistingXmp, &new_lang_claim)
                        || !new_lang_claim) {
                        return false;
                    }

                    PortableIndexedStructuredLangAltProperty item;
                    item.prefix       = prefix;
                    item.base         = portable_base;
                    item.item_index   = parsed_item_index;
                    item.child_prefix = portable_child_prefix;
                    item.child        = portable_child;
                    item.lang         = "x-default";
                    item.order        = order;
                    item.value        = &e.value;
                    indexed_structured_lang_alt->push_back(item);
                } else if (
                    has_required_child_shape
                    && required_child_shape
                           == PortableStructuredChildShape::Indexed
                    && !existing_xmp_has_explicit_structured_indexed_child(
                        *w, prefix, portable_base, entries.size(),
                        parsed_item_index, portable_child_prefix,
                        portable_child)
                    && !existing_xmp_has_explicit_indexed_structured_indexed_nested_child(
                        *w, prefix, portable_base, parsed_item_index,
                        portable_child_prefix, portable_child)) {
                    bool new_claim = false;
                    if (!claim_portable_property_key(
                            claims, prefix, portable_base,
                            PortablePropertyOwner::ExistingXmp,
                            PortablePropertyShape::StructuredIndexed,
                            &new_claim)) {
                        return false;
                    }
                    if (!claim_portable_indexed_structured_child_key(
                            indexed_structured_child_claims, prefix,
                            portable_base, parsed_item_index,
                            portable_child_prefix, portable_child,
                            PortableStructuredChildShape::Indexed)) {
                        return false;
                    }

                    PortableIndexedStructuredIndexedProperty item;
                    item.prefix       = prefix;
                    item.base         = portable_base;
                    item.item_index   = parsed_item_index;
                    item.child_prefix = portable_child_prefix;
                    item.child        = portable_child;
                    item.index        = 1U;
                    item.order        = order;
                    item.value        = &e.value;
                    item.container    = portable_existing_xmp_indexed_container(
                        portable_child_prefix, portable_child);
                    indexed_structured_indexed->push_back(item);
                }
                return false;
            }
            EntryId explicit_child_source = kInvalidEntryId;
            if (normalized_child
                && existing_xmp_has_explicit_structured_scalar_child(
                    *w, prefix, portable_base, current_entry_index,
                    parsed_item_index, portable_child_prefix, portable_child,
                    &explicit_child_source)) {
                if (!w->projection_outcomes.empty()
                    && explicit_child_source != kInvalidEntryId) {
                    w->record_projection(
                        claims->current_source,
                        portable_values_same_meaning(
                            arena, entries[explicit_child_source], e)
                            ? detail::ProjectionOutcome::Equivalent
                            : detail::ProjectionOutcome::Conflict);
                }
                return false;
            }

            bool new_claim = false;
            if (!claim_portable_property_key(
                    claims, prefix, portable_base,
                    PortablePropertyOwner::ExistingXmp,
                    PortablePropertyShape::StructuredIndexed, &new_claim)) {
                return false;
            }
            if (!claim_portable_indexed_structured_child_key(
                    indexed_structured_child_claims, prefix, portable_base,
                    parsed_item_index, portable_child_prefix, portable_child,
                    PortableStructuredChildShape::Scalar)) {
                return false;
            }

            PortableIndexedStructuredProperty item;
            item.prefix       = prefix;
            item.base         = portable_base;
            item.item_index   = parsed_item_index;
            item.child_prefix = portable_child_prefix;
            item.child        = portable_child;
            item.order        = order;
            item.value        = &e.value;
            indexed_structured->push_back(item);
            return false;
        }

        const std::string_view portable_base
            = portable_property_name_for_existing_xmp(prefix, base_name);
        std::string_view portable_child_prefix;
        std::string_view portable_child;
        bool normalized_child = false;
        if (!resolve_existing_xmp_structured_child_to_portable(
                prefix, portable_base, child_name, &portable_child_prefix,
                &portable_child, &normalized_child)) {
            return false;
        }
        if (portable_base.empty() || portable_child.empty()
            || xmp_property_is_nonportable_blob(prefix, portable_base)
            || xmp_property_is_nonportable_blob(portable_child_prefix,
                                                portable_child)
            || !portable_scalar_like_value_supported(arena, e.value)) {
            return false;
        }
        if (!standard_existing_xmp_base_accepts_shape(
                prefix, portable_base, PortablePropertyShape::Structured)) {
            return false;
        }
        if (options.existing_standard_namespace_policy
                == XmpExistingStandardNamespacePolicy::CanonicalizeManaged
            && existing_standard_portable_property_is_managed(prefix,
                                                              portable_base)
            && generated_replacement_exists_for_existing_base_property(
                generated_shapes, generated_lang_alt, prefix, portable_base)) {
            return false;
        }
        if (options.existing_standard_namespace_policy
                == XmpExistingStandardNamespacePolicy::CanonicalizeManaged
            && generated_replacement_exists_for_existing_structured_child_alias(
                generated_shapes, generated_lang_alt, prefix, portable_base,
                portable_child_prefix, portable_child)) {
            return false;
        }

        PortableStructuredChildShape required_child_shape
            = PortableStructuredChildShape::Scalar;
        const bool has_required_child_shape
            = standard_existing_xmp_required_structured_child_shape(
                prefix, portable_base, portable_child_prefix, portable_child,
                &required_child_shape);
        if (!standard_existing_xmp_structured_child_accepts_shape(
                prefix, portable_base, portable_child_prefix, portable_child,
                PortableStructuredChildShape::Scalar)) {
            if (has_required_child_shape
                && required_child_shape == PortableStructuredChildShape::LangAlt
                && !existing_xmp_has_explicit_structured_lang_alt_child(
                    *w, prefix, portable_base, 0U, portable_child_prefix,
                    portable_child)) {
                bool new_base_claim = false;
                if (!claim_portable_property_key(
                        claims, prefix, portable_base,
                        PortablePropertyOwner::ExistingXmp,
                        PortablePropertyShape::Structured, &new_base_claim)) {
                    return false;
                }

                bool new_lang_claim = false;
                if (!claim_portable_structured_lang_alt_property_key(
                        structured_child_claims, structured_lang_alt_claims,
                        prefix, portable_base, portable_child_prefix,
                        portable_child, "x-default",
                        PortablePropertyOwner::ExistingXmp, &new_lang_claim)
                    || !new_lang_claim) {
                    return false;
                }

                PortableStructuredLangAltProperty item;
                item.prefix       = prefix;
                item.base         = portable_base;
                item.child_prefix = portable_child_prefix;
                item.child        = portable_child;
                item.lang         = "x-default";
                item.order        = order;
                item.value        = &e.value;
                structured_lang_alt->push_back(item);
            } else if (has_required_child_shape
                       && required_child_shape
                              == PortableStructuredChildShape::Indexed
                       && !existing_xmp_has_explicit_structured_indexed_child(
                           *w, prefix, portable_base, entries.size(), 0U,
                           portable_child_prefix, portable_child)) {
                bool new_claim = false;
                if (!claim_portable_property_key(
                        claims, prefix, portable_base,
                        PortablePropertyOwner::ExistingXmp,
                        PortablePropertyShape::Structured, &new_claim)) {
                    return false;
                }
                if (!claim_portable_structured_child_key(
                        structured_child_claims, prefix, portable_base,
                        portable_child_prefix, portable_child,
                        PortableStructuredChildShape::Indexed)) {
                    return false;
                }

                PortableStructuredIndexedProperty item;
                item.prefix       = prefix;
                item.base         = portable_base;
                item.child_prefix = portable_child_prefix;
                item.child        = portable_child;
                item.index        = 1U;
                item.order        = order;
                item.value        = &e.value;
                item.container    = portable_existing_xmp_indexed_container(
                    portable_child_prefix, portable_child);
                structured_indexed->push_back(item);
            }
            return false;
        }
        EntryId explicit_child_source = kInvalidEntryId;
        if (normalized_child
            && existing_xmp_has_explicit_structured_scalar_child(
                *w, prefix, portable_base, current_entry_index, 0U,
                portable_child_prefix, portable_child,
                &explicit_child_source)) {
            if (!w->projection_outcomes.empty()
                && explicit_child_source != kInvalidEntryId) {
                w->record_projection(claims->current_source,
                                     portable_values_same_meaning(
                                         arena, entries[explicit_child_source],
                                         e)
                                         ? detail::ProjectionOutcome::Equivalent
                                         : detail::ProjectionOutcome::Conflict);
            }
            return false;
        }

        bool new_claim = false;
        if (!claim_portable_property_key(claims, prefix, portable_base,
                                         PortablePropertyOwner::ExistingXmp,
                                         PortablePropertyShape::Structured,
                                         &new_claim)) {
            return false;
        }
        if (!claim_portable_structured_child_key(
                structured_child_claims, prefix, portable_base,
                portable_child_prefix, portable_child,
                PortableStructuredChildShape::Scalar)) {
            return false;
        }

        PortableStructuredProperty item;
        item.prefix       = prefix;
        item.base         = portable_base;
        item.child_prefix = portable_child_prefix;
        item.child        = portable_child;
        item.order        = order;
        item.value        = &e.value;
        structured->push_back(item);
        return false;
    }

    struct PortablePathParts final {
        std::string_view base;
        std::string_view child;
        std::string_view grandchild;
        std::string_view leaf;
    };

    // Namespace selection must recognize the same shapes as the flat emitter.
    // A supported child can be the only occurrence of its parent schema.
    static bool portable_path_parts(std::string_view path,
                                    PortablePathParts* parts) noexcept
    {
        auto& [base_name, child_name, grandchild_name, leaf_name] = *parts;
        std::string_view lang;
        uint32_t item_index       = 0U;
        uint32_t child_index      = 0U;
        uint32_t grandchild_index = 0U;
        if (path.find('/') == std::string_view::npos) {
            if (is_simple_xmp_property_name(path)) {
                base_name = path;
                return true;
            }
            return parse_lang_alt_xmp_property_name(path, &base_name, &lang)
                   || parse_indexed_xmp_property_name(path, &base_name,
                                                      &item_index);
        }
        return parse_structured_xmp_property_name(path, &base_name, &child_name)
               || parse_indexed_structured_xmp_property_name(path, &base_name,
                                                             &item_index,
                                                             &child_name)
               || parse_structured_lang_alt_xmp_property_name(path, &base_name,
                                                              &child_name,
                                                              &lang)
               || parse_indexed_structured_lang_alt_xmp_property_name(
                   path, &base_name, &item_index, &child_name, &lang)
               || parse_structured_indexed_xmp_property_name(path, &base_name,
                                                             &child_name,
                                                             &child_index)
               || parse_indexed_structured_indexed_xmp_property_name(
                   path, &base_name, &item_index, &child_name, &child_index)
               || parse_nested_structured_xmp_property_name(path, &base_name,
                                                            &child_name,
                                                            &grandchild_name)
               || parse_nested_structured_lang_alt_xmp_property_name(
                   path, &base_name, &child_name, &grandchild_name, &lang)
               || parse_nested_structured_indexed_xmp_property_name(
                   path, &base_name, &child_name, &grandchild_name,
                   &grandchild_index)
               || parse_indexed_nested_structured_xmp_property_name(
                   path, &base_name, &item_index, &child_name, &grandchild_name)
               || parse_indexed_nested_structured_lang_alt_xmp_property_name(
                   path, &base_name, &item_index, &child_name, &grandchild_name,
                   &lang)
               || parse_indexed_nested_structured_indexed_xmp_property_name(
                   path, &base_name, &item_index, &child_name, &grandchild_name,
                   &grandchild_index)
               || parse_indexed_structured_indexed_nested_xmp_property_name(
                   path, &base_name, &item_index, &child_name, &child_index,
                   &grandchild_name)
               || parse_indexed_nested_structured_deep_xmp_property_name(
                   path, &base_name, &item_index, &child_name, &grandchild_name,
                   &leaf_name);
    }

    struct PortableNamespaceUse final {
        std::array<bool, kKnownPortableNamespaces.size()> active {};
        std::vector<PortablePathOverride> overrides;
        std::string_view subject;

        bool mark(std::string_view prefix) noexcept
        {
            for (size_t i = 0; i < active.size(); ++i) {
                if (prefix == kKnownPortableNamespaces[i].prefix) {
                    active[i] = true;
                    return true;
                }
            }
            return false;
        }

        bool used(std::string_view prefix) const noexcept
        {
            for (size_t i = 0; i < active.size(); ++i)
                if (prefix == kKnownPortableNamespaces[i].prefix)
                    return active[i];
            return false;
        }
    };

    static bool decode_flat_namespace(std::string_view prefix, char* storage,
                                      std::string_view* uri) noexcept
    {
        return detail::xmp_structure_namespace_uri(
            { prefix.substr(4U), true }, storage,
            detail::kXmpStructureMaxUriBytes, uri);
    }

    static bool portable_known_prefix_for_flat_component(
        std::string_view prefix, char* storage,
        std::string_view* out_prefix) noexcept
    {
        if (!out_prefix)
            return false;
        *out_prefix = prefix;
        if (!prefix.starts_with("nsu_"))
            return true;
        std::string_view uri;
        if (!decode_flat_namespace(prefix, storage, &uri))
            return false;
        std::string_view known_prefix;
        if (xmp_ns_to_portable_prefix(uri, &known_prefix))
            *out_prefix = known_prefix;
        return true;
    }

    static bool collect_portable_namespaces(
        const ByteArena& arena, std::span<const Entry> entries,
        const XmpPortableOptions& options,
        const detail::XmpStructureTree& structure_tree,
        const detail::XmpStructureTree& iptc_tree,
        std::span<const EntryId> declared_entries, PortableNamespaceUse* use,
        std::vector<PortableCustomNsDecl>* out) noexcept
    {
        if (!options.include_existing_xmp)
            return true;
        const bool preserve = options.existing_namespace_policy
                              == XmpExistingNamespacePolicy::PreserveCustom;
        std::vector<std::string> uris;
        uris.reserve(structure_tree.namespaces.size() + 64U);
        bool have_subject = false;
        for (size_t i = 0; i < entries.size(); ++i) {
            const Entry& e = entries[i];
            if (e.key.kind != MetaKeyKind::XmpProperty
                || any(e.flags, EntryFlags::Deleted)
                || detail::xmp_structure_is_declaration(e)
                || std::binary_search(declared_entries.begin(),
                                      declared_entries.end(),
                                      static_cast<EntryId>(i)))
                continue;

            const auto ns = arena_string(arena,
                                         e.key.data.xmp_property.schema_ns);
            const auto path
                = arena_string(arena, e.key.data.xmp_property.property_path);
            // The decoder records a nonempty rdf:about as an About key.
            // One generated Description cannot identify two resources.
            if (preserve && ns == kXmpNsRdf
                && (path == "ID" || path == "nodeID"))
                return false;
            if (preserve && ns == kXmpNsRdf && path == "About") {
                const MetaValue& v = e.value;
                if (v.kind != MetaValueKind::Text
                    || v.elem_type != MetaElementType::U8
                    || (v.text_encoding != TextEncoding::Utf8
                        && v.text_encoding != TextEncoding::Ascii)
                    || v.count != v.data.span.size)
                    return false;
                const auto value = arena_string(arena, v.data.span);
                if (value.size() != v.count
                    || !detail::metadata_logical_text_is_valid(value)
                    || (have_subject && value != use->subject))
                    return false;
                use->subject = value;
                use->overrides.push_back(
                    { i,
                      {},
                      have_subject ? detail::ProjectionOutcome::Equivalent
                                   : detail::ProjectionOutcome::Emitted });
                have_subject = true;
                continue;
            }
            // XML and XMLNS cannot be rebound to generated prefixes. The
            // toolkit marker is already supplied by the packet envelope.
            if (ns == "http://www.w3.org/XML/1998/namespace"
                || ns == "http://www.w3.org/2000/xmlns/"
                || (ns == kXmpNsX && path == "XMPToolkit")) {
                use->overrides.push_back({ i, {} });
                continue;
            }
            std::string_view prefix;
            const bool standard = xmp_ns_to_portable_prefix(ns, &prefix);
            if (standard)
                use->mark(prefix);
            else if (!preserve)
                continue;
            else if (!xmp_namespace_uri_is_xml_attr_safe(ns))
                return false;
            else
                prefix = "#custom";  // Cannot collide with an XML prefix.

            // Non-scalar values are outside the portable property subset.
            // Reject only unsupported paths that the writer would otherwise
            // attempt to serialize.
            if (!portable_scalar_like_value_supported(arena, e.value))
                continue;
            PortablePathParts parts;
            if (!portable_path_parts(path, &parts)) {
                if (preserve)
                    return false;
                continue;
            }
            if (!is_simple_xmp_property_name(parts.base))
                return false;
            const auto base
                = portable_property_name_for_existing_xmp(prefix, parts.base);
            if (base.empty() || xmp_property_is_nonportable_blob(prefix, base)
                || !portable_scalar_like_value_supported(arena, e.value))
                continue;
            if (!standard)
                (void)append_unique_portable_ns_uri(&uris, ns);
            if (parts.child.empty())
                continue;

            std::string_view child_prefix, child;
            std::string_view grandchild_prefix, grandchild;
            std::string_view leaf_prefix, leaf;
            if (!resolve_existing_xmp_structured_child_to_portable(
                    prefix, base, parts.child, &child_prefix, &child, nullptr))
                continue;
            bool encoded_component = child_prefix.starts_with("nsu_");
            char child_uri_storage[detail::kXmpStructureMaxUriBytes];
            std::string_view emitted_child_prefix;
            if (!portable_known_prefix_for_flat_component(
                    child_prefix, child_uri_storage, &emitted_child_prefix)) {
                return false;
            }
            if (emitted_child_prefix != child_prefix) {
                child_prefix = emitted_child_prefix;
                child = portable_property_name_for_existing_xmp(child_prefix,
                                                                child);
                (void)standard_existing_xmp_normalize_structured_child_prefix(
                    prefix, base, &child_prefix, &child);
            }
            if (!parts.grandchild.empty()) {
                if (!resolve_existing_xmp_nested_grandchild_to_portable(
                        prefix, base, child_prefix, child, parts.grandchild,
                        &grandchild_prefix, &grandchild, nullptr)) {
                    continue;
                }
                encoded_component = encoded_component
                                    || grandchild_prefix.starts_with("nsu_");
                char grandchild_uri_storage[detail::kXmpStructureMaxUriBytes];
                std::string_view emitted_grandchild_prefix;
                if (!portable_known_prefix_for_flat_component(
                        grandchild_prefix, grandchild_uri_storage,
                        &emitted_grandchild_prefix)) {
                    return false;
                }
                if (emitted_grandchild_prefix != grandchild_prefix) {
                    grandchild_prefix = emitted_grandchild_prefix;
                    grandchild        = portable_property_name_for_existing_xmp(
                        grandchild_prefix, grandchild);
                    (void)
                        standard_existing_xmp_normalize_nested_grandchild_prefix(
                            prefix, base, child_prefix, child,
                            &grandchild_prefix, &grandchild);
                }
            }
            if (!parts.leaf.empty()
                && !resolve_existing_xmp_component_to_portable(
                    prefix, parts.leaf, &leaf_prefix, &leaf))
                continue;
            encoded_component = encoded_component
                                || leaf_prefix.starts_with("nsu_");

            bool encoded  = encoded_component;
            bool filtered = false;
            for (const auto field :
                 { child_prefix, grandchild_prefix, leaf_prefix }) {
                // A syntax prefix cannot name a data field. The decoder
                // treats these names as XML or RDF structure.
                if (field == "xmlns" || field == "xml" || field == "rdf"
                    || field == "x")
                    return false;
                if (field.empty() || field == prefix || use->mark(field))
                    continue;
                if (field.starts_with("nsu_")) {
                    char storage[detail::kXmpStructureMaxUriBytes];
                    std::string_view uri, known;
                    if (!decode_flat_namespace(field, storage, &uri))
                        return false;
                    if (xmp_ns_to_portable_prefix(uri, &known))
                        use->mark(known);
                    else if (!detail::xmp_structure_namespace_reference_is_custom(
                                 uri))
                        return false;
                    else if (preserve)
                        (void)append_unique_portable_ns_uri(&uris, uri);
                    else
                        filtered = true;
                    encoded = true;
                    continue;
                }
                // A bare custom prefix has no URI unless explicitly bound.
                const auto it = std::find_if(options.preferred_prefixes.begin(),
                                             options.preferred_prefixes.end(),
                                             [field](const auto& p) {
                                                 return p.prefix == field;
                                             });
                if (!preserve || it == options.preferred_prefixes.end())
                    return false;
                (void)append_unique_portable_ns_uri(&uris, it->uri);
            }
            if (encoded)
                use->overrides.push_back(
                    { i, filtered ? std::string {} : std::string(path) });
        }

        for (const auto* tree : { &structure_tree, &iptc_tree }) {
            for (const auto& name_space : tree->namespaces) {
                char storage[detail::kXmpStructureMaxUriBytes + 1U];
                std::string_view uri;
                if (detail::xmp_structure_namespace_uri(name_space.ref, storage,
                                                        sizeof(storage), &uri)
                    && detail::xmp_structure_namespace_reference_is_custom(
                        uri)) {
                    (void)append_unique_portable_ns_uri(&uris, uri);
                }
            }
        }

        std::sort(uris.begin(), uris.end(), portable_custom_ns_uri_less);
        uris.erase(std::unique(uris.begin(), uris.end()), uris.end());

        std::array<std::string_view, kMaxXmpNamespacePrefixes>
            active_preferred_prefixes {};
        size_t active_preferred_count = 0U;
        for (const XmpNamespacePrefix& preferred : options.preferred_prefixes) {
            if (std::binary_search(uris.begin(), uris.end(), preferred.uri)) {
                active_preferred_prefixes[active_preferred_count]
                    = preferred.prefix;
                ++active_preferred_count;
            }
        }
        out->reserve(uris.size());
        size_t next_fallback_number = 1U;
        for (size_t i = 0U; i < uris.size(); ++i) {
            PortableCustomNsDecl decl;
            const auto preferred = std::find_if(
                options.preferred_prefixes.begin(),
                options.preferred_prefixes.end(),
                [&uris, i](const XmpNamespacePrefix& candidate) {
                    return candidate.uri == uris[i];
                });
            if (preferred != options.preferred_prefixes.end()) {
                decl.prefix = preferred->prefix;
            } else {
                size_t fallback_number
                    = std::max(i + 1U, next_fallback_number);
                for (;;) {
                    decl.prefix = "omns" + std::to_string(fallback_number);
                    const std::string_view candidate = decl.prefix;
                    if (std::find(active_preferred_prefixes.begin(),
                                  active_preferred_prefixes.begin()
                                      + static_cast<std::ptrdiff_t>(
                                          active_preferred_count),
                                  candidate)
                        == active_preferred_prefixes.begin()
                               + static_cast<std::ptrdiff_t>(
                                   active_preferred_count)) {
                        break;
                    }
                    ++fallback_number;
                }
                next_fallback_number = fallback_number + 1U;
            }
            decl.uri    = uris[i];
            out->push_back(std::move(decl));
        }

        // Resolve decoded URI tokens only after deterministic prefix assignment.
        for (auto& item : use->overrides) {
            size_t pos = 0U;
            while ((pos = item.path.find("/nsu_", pos)) != std::string::npos) {
                ++pos;
                const size_t end = item.path.find_first_of(":/[", pos);
                if (end == std::string::npos)
                    break;
                if (item.path[end] != ':')
                    continue;
                char storage[detail::kXmpStructureMaxUriBytes];
                std::string_view uri, prefix;
                if (!decode_flat_namespace(
                        std::string_view(item.path).substr(pos, end - pos),
                        storage, &uri)
                    || (!xmp_ns_to_portable_prefix(uri, &prefix)
                        && !portable_custom_ns_prefix_for_uri(uri, *out,
                                                              &prefix)))
                    return false;
                item.path.replace(pos, end - pos, prefix);
                pos += prefix.size();
            }
        }
        return true;
    }

    static bool process_portable_exif_property(
        const ByteArena& arena, std::span<const Entry> entries,
        std::string_view prefix, std::string_view ifd, uint16_t tag,
        std::string_view portable_tag_name, bool exiftool_gpsdatetime_alias,
        const MetaValue& v, SpanWriter* w, PortablePropertyClaimMap* claims,
        EntryFlags flags, BlockId scope_block,
        bool preserve_xmp_date_precision) noexcept
    {
        if (!w || !claims || prefix.empty() || portable_tag_name.empty()) {
            return false;
        }

        if (ifd == "exififd" && detail::structured_capture_tag(tag)
            && !detail::structured_capture_value_valid(arena, tag, v, flags))
            return false;
        if (ifd == "exififd" && detail::composite_tag(tag)
            && !detail::composite_group_valid(arena, entries))
            return false;
        if (!portable_capture_scalar_value_valid(arena, ifd, tag, v, flags))
            return false;

        if ((ifd == "gpsifd" || ifd.ends_with("_gpsifd"))
            && (has_invalid_urational_value(arena, v)
                || has_invalid_srational_value(arena, v))) {
            return false;
        }

        if (portable_skip_invalid_rational_tag(tag)
            && (has_invalid_urational_value(arena, v)
                || has_invalid_srational_value(arena, v))) {
            return false;
        }
        if (tag == 0x9203U && has_invalid_srational_value(arena, v)) {
            return false;
        }
        if (tag >= 0x9201U && tag <= 0x9205U
            && !portable_apex_value_valid(ifd, tag, v)) {
            return false;
        }
        if (portable_spatial_tag(tag)
            && !portable_spatial_value_valid(arena, ifd, tag, v))
            return false;

        const std::string_view tag_name = exif_tag_name(ifd, tag);
        if (tag_name.empty() || exif_tag_is_nonportable_blob(tag)
            || tag_name.ends_with("IFDPointer") || tag_name == "SubIFDs") {
            return false;
        }

        std::string_view emitted_name = portable_tag_name;
        if (exiftool_gpsdatetime_alias && prefix == "exif" && tag == 0x0007U
            && emitted_name == "GPSTimeStamp") {
            emitted_name = "GPSDateTime";
        }

        bool new_claim = false;
        if (const PortableDateField* field
            = standard_camera_date_field(w->profile, ifd, tag)) {
            // Only a usable date may take precedence over a stored XMP
            // timestamp. This applies to the native name and its XMP alias.
            std::string date;
            PortableDateSuffix date_suffix;
            if (!normalize_portable_exif_date(arena, v, &date, &date_suffix)
                || !claim_portable_property_key(claims, prefix, emitted_name,
                                                PortablePropertyOwner::Exif,
                                                PortablePropertyShape::Scalar,
                                                &new_claim)
                || !new_claim)
                return false;
            return emit_portable_camera_date(w, prefix, emitted_name, arena,
                                             entries, *field, scope_block, date,
                                             date_suffix, false,
                                             preserve_xmp_date_precision);
        }
        if (w->profile == XmpPortableProfile::Compatibility
            && (prefix == "xmp"
                || (prefix == "exif" && ifd == "exififd"
                    && (tag == 0x9003U || tag == 0x9004U)
                    && preserve_xmp_date_precision))) {
            const PortableDateField* date_field = nullptr;
            for (const PortableDateField& field : kPortableDateFields) {
                if (field.tag == tag
                    && (prefix == "xmp" ? field.alias : field.property)
                           == emitted_name) {
                    date_field = &field;
                    break;
                }
            }
            if (date_field) {
                std::string date;
                PortableDateSuffix date_suffix;
                if (normalize_portable_exif_date(arena, v, &date,
                                                 &date_suffix)) {
                    if (!claim_portable_property_key(
                            claims, prefix, emitted_name,
                            PortablePropertyOwner::Exif,
                            PortablePropertyShape::Scalar, &new_claim)
                        || !new_claim) {
                        return false;
                    }
                    if (preserve_xmp_date_precision) {
                        std::string precise_xmp_date;
                        if (matching_precise_existing_xmp_date(
                                arena, entries, *date_field, prefix,
                                scope_block, date, date_suffix,
                                &precise_xmp_date)) {
                            date = std::move(precise_xmp_date);
                        }
                    }
                    return emit_portable_property_text(w, prefix, emitted_name,
                                                       date);
                }
            }
        }
        if (!claim_portable_property_key(
                claims, prefix, emitted_name, PortablePropertyOwner::Exif,
                (tag == 0xa462U
                 || (ifd == "exififd" && (detail::structured_capture_tag(tag)
                                           || tag == 0xa40dU
                                           || tag == detail::kLearningOptOutInTag)))
                    ? PortablePropertyShape::Structured
                : (tag == 0xa432U || tag == 0x9214U || tag == 0xa214U
                   || tag == 0x9101U || tag == 0xa461U)
                    ? PortablePropertyShape::Indexed
                    : PortablePropertyShape::Scalar,
                &new_claim)
            || !new_claim) {
            return false;
        }

        if (emit_portable_exif_tag_property_override(w, prefix, ifd, tag,
                                                     emitted_name, arena,
                                                     entries, v, flags)) {
            return true;
        }

        return emit_portable_property(w, prefix, emitted_name, arena, v);
    }

    static bool portable_exif_property_would_emit(
        std::string_view prefix, std::string_view ifd, uint16_t tag,
        std::string_view name, const ByteArena& arena,
        std::span<const Entry> entries, const MetaValue& value,
        EntryFlags flags, XmpPortableProfile profile) noexcept;

    // TIFF ASCII fields can be decoded as Bytes when they contain multiple
    // NUL terminators. Normalize only unambiguous all-NUL padding; malformed
    // or opaque values must not claim a property they cannot emit.
    static MetaValue portable_exif_source_value(const ByteArena& arena,
                                                const Entry& entry) noexcept
    {
        const auto& key = entry.key.data.exif_tag;
        if (entry.value.kind != MetaValueKind::Bytes
            || (key.tag != 0x010eU && key.tag != 0x010fU && key.tag != 0x0110U
                && key.tag != 0x0131U && key.tag != 0x013bU
                && key.tag != 0x8298U)
            || arena_string(arena, key.ifd) != "ifd0")
            return entry.value;
        if (any(entry.flags, EntryFlags::Truncated | EntryFlags::Unreadable))
            return {};
        const auto raw = arena.span(entry.value.data.span);
        if (raw.size() != entry.value.count || raw.empty())
            return {};
        if (bytes_are_ascii_text(raw))
            return entry.value;
        return detail::padded_camera_identity_value(arena, entry, true);
    }

    static bool process_portable_exif_entry(
        const ByteArena& arena, std::span<const Entry> entries, const Entry& e,
        bool exiftool_gpsdatetime_alias, XmpPortableProfile profile,
        SpanWriter* w, PortablePropertyClaimMap* claims,
        bool preserve_xmp_date_precision) noexcept
    {
        if (!w || !claims || e.key.kind != MetaKeyKind::ExifTag) {
            return false;
        }

        const std::string_view ifd = arena_string(arena,
                                                  e.key.data.exif_tag.ifd);
        const uint16_t tag         = e.key.data.exif_tag.tag;
        if (profile == XmpPortableProfile::Standard && ifd == "exififd"
            && (tag == 0x9010U || tag == 0x9011U || tag == 0x9012U
                || tag == 0x9290U || tag == 0x9291U || tag == 0x9292U)) {
            return false;
        }
        std::string_view prefix;
        if (!ifd_to_portable_prefix(ifd, tag, &prefix)) {
            return false;
        }

        if (ifd == "exififd"
            && (portable_exif_ex_identity_tag(tag)
                || detail::environment_tag(tag) || tag == 0xa500U
                || detail::composite_tag(tag)
                || (tag >= 0x8830U && tag <= 0x8835U)
                || (profile == XmpPortableProfile::Standard && tag == 0x8827U)
                || (tag == 0x8827U
                    && portable_has_sensitivity_type(arena, entries))))
            prefix = "exifEX";
        prefix = portable_exif_output_prefix(prefix, tag, profile);

        const std::string_view tag_name = exif_tag_name(ifd, tag);
        if (tag_name.empty()) {
            return false;
        }

        std::string_view portable_tag_name
            = portable_property_name_for_exif_tag(prefix, ifd, tag, tag_name,
                                                  profile);
        if (exiftool_gpsdatetime_alias && prefix == "exif" && tag == 0x0007U
            && portable_tag_name == "GPSTimeStamp") {
            portable_tag_name = "GPSDateTime";
        }
        if (portable_tag_name.empty()) {
            return false;
        }

        const MetaValue value = portable_exif_source_value(arena, e);
        if (value.kind == MetaValueKind::Empty
            && e.value.kind == MetaValueKind::Bytes)
            return false;
        if (!portable_exif_property_would_emit(prefix, ifd, tag,
                                               portable_tag_name, arena,
                                               entries, value, e.flags,
                                               profile)) {
            return false;
        }
        return process_portable_exif_property(arena, entries, prefix, ifd, tag,
                                              portable_tag_name,
                                              exiftool_gpsdatetime_alias, value,
                                              w, claims, e.flags,
                                              e.origin.block,
                                              preserve_xmp_date_precision);
    }

    static bool process_portable_exif_xmp_alias_entry(
        const ByteArena& arena, std::span<const Entry> entries, const Entry& e,
        SpanWriter* w, PortablePropertyClaimMap* claims,
        bool preserve_xmp_date_precision) noexcept
    {
        if (!w || !claims || e.key.kind != MetaKeyKind::ExifTag) {
            return false;
        }

        const std::string_view ifd = arena_string(arena,
                                                  e.key.data.exif_tag.ifd);
        const uint16_t tag         = e.key.data.exif_tag.tag;
        const std::string_view alias_name
            = portable_xmp_alias_name_for_exif_tag(ifd, tag, w->profile);
        if (alias_name.empty()) {
            return false;
        }

        return process_portable_exif_property(arena, entries, "xmp", ifd, tag,
                                              alias_name, false, e.value, w,
                                              claims, e.flags, e.origin.block,
                                              preserve_xmp_date_precision);
    }

    static bool iptc_portable_text_value(const ByteArena& arena,
                                         const MetaValue& value,
                                         std::string_view* out) noexcept
    {
        if (!out) {
            return false;
        }
        *out = {};

        if (value.kind != MetaValueKind::Text
            && value.kind != MetaValueKind::Bytes) {
            return false;
        }
        if (value.kind == MetaValueKind::Text
            && (value.text_encoding == TextEncoding::Utf16LE
                || value.text_encoding == TextEncoding::Utf16BE)) {
            return false;
        }

        const std::span<const std::byte> raw = arena.span(value.data.span);
        if (!bytes_are_ascii_text(raw)) {
            return false;
        }
        const std::string_view text(reinterpret_cast<const char*>(raw.data()),
                                    raw.size());
        return trim_ascii_nuls_and_spaces(text, out) && !out->empty();
    }

    static uint32_t iptc_decimal_digits(std::string_view text, size_t offset,
                                        size_t count) noexcept
    {
        uint32_t value = 0U;
        for (size_t i = 0U; i < count; ++i) {
            value = value * 10U + static_cast<uint32_t>(text[offset + i] - '0');
        }
        return value;
    }

    static bool iptc_date_is_valid(uint32_t year, uint32_t month,
                                   uint32_t day) noexcept
    {
        if (year == 0U || year > 9999U || month == 0U || month > 12U) {
            return false;
        }
        static constexpr std::array<uint8_t, 12> kDaysInMonth = {
            31U, 28U, 31U, 30U, 31U, 30U, 31U, 31U, 30U, 31U, 30U, 31U,
        };
        uint32_t max_day = kDaysInMonth[month - 1U];
        const bool leap  = (year % 4U == 0U)
                          && ((year % 100U) != 0U || (year % 400U) == 0U);
        if (month == 2U && leap) {
            max_day = 29U;
        }
        return day > 0U && day <= max_day;
    }

    static bool iptc_date_to_xmp(std::string_view text,
                                 std::string* out) noexcept
    {
        if (!out) {
            return false;
        }
        out->clear();
        if (text.size() != 8U) {
            return false;
        }
        for (const char c : text) {
            if (c < '0' || c > '9') {
                return false;
            }
        }

        const uint32_t year  = iptc_decimal_digits(text, 0U, 4U);
        const uint32_t month = iptc_decimal_digits(text, 4U, 2U);
        const uint32_t day   = iptc_decimal_digits(text, 6U, 2U);
        if (!iptc_date_is_valid(year, month, day)) {
            return false;
        }

        out->reserve(25U);
        out->append(text.substr(0U, 4U));
        out->push_back('-');
        out->append(text.substr(4U, 2U));
        out->push_back('-');
        out->append(text.substr(6U, 2U));
        return true;
    }

    static bool append_iptc_time_to_xmp(std::string_view text,
                                        std::string* out) noexcept
    {
        if (!out || (text.size() != 6U && text.size() != 11U)) {
            return false;
        }
        for (size_t i = 0U; i < 6U; ++i) {
            if (text[i] < '0' || text[i] > '9') {
                return false;
            }
        }
        const uint32_t hour   = iptc_decimal_digits(text, 0U, 2U);
        const uint32_t minute = iptc_decimal_digits(text, 2U, 2U);
        const uint32_t second = iptc_decimal_digits(text, 4U, 2U);
        if (hour > 23U || minute > 59U || second > 60U) {
            return false;
        }

        uint32_t offset_hour   = 0U;
        uint32_t offset_minute = 0U;
        if (text.size() == 11U) {
            if ((text[6] != '+' && text[6] != '-') || text[7] < '0'
                || text[7] > '9' || text[8] < '0' || text[8] > '9'
                || text[9] < '0' || text[9] > '9' || text[10] < '0'
                || text[10] > '9') {
                return false;
            }
            offset_hour   = iptc_decimal_digits(text, 7U, 2U);
            offset_minute = iptc_decimal_digits(text, 9U, 2U);
            if (offset_hour > 23U || offset_minute > 59U) {
                return false;
            }
        }

        out->push_back('T');
        out->append(text.substr(0U, 2U));
        out->push_back(':');
        out->append(text.substr(2U, 2U));
        out->push_back(':');
        out->append(text.substr(4U, 2U));
        if (text.size() == 11U) {
            out->push_back(text[6]);
            out->append(text.substr(7U, 2U));
            out->push_back(':');
            out->append(text.substr(9U, 2U));
        }
        return true;
    }

    struct PortableIptcDateObservation final {
        EntryId entry                     = kInvalidEntryId;
        detail::ProjectionOutcome outcome = detail::ProjectionOutcome::Unmapped;
    };

    static bool build_portable_iptc_datetime(
        const ByteArena& arena, std::span<const Entry> entries,
        uint16_t date_dataset, uint16_t time_dataset, std::string* out,
        std::vector<PortableIptcDateObservation>* observations
        = nullptr) noexcept
    {
        if (!out) {
            return false;
        }
        out->clear();
        if (observations)
            observations->clear();

        std::string date_value;
        for (size_t index = 0U; index < entries.size(); ++index) {
            const Entry& entry = entries[index];
            if (any(entry.flags, EntryFlags::Deleted)
                || entry.key.kind != MetaKeyKind::IptcDataset
                || entry.key.data.iptc_dataset.record != 2U
                || entry.key.data.iptc_dataset.dataset != date_dataset) {
                continue;
            }
            std::string_view text;
            std::string candidate;
            if (!iptc_portable_text_value(arena, entry.value, &text)
                || !iptc_date_to_xmp(text, &candidate)) {
                if (observations)
                    observations->push_back(
                        { static_cast<EntryId>(index),
                          detail::ProjectionOutcome::Invalid });
                continue;
            }
            if (date_value.empty()) {
                date_value = candidate;
                if (observations)
                    observations->push_back(
                        { static_cast<EntryId>(index),
                          detail::ProjectionOutcome::Emitted });
            } else if (observations) {
                observations->push_back(
                    { static_cast<EntryId>(index),
                      candidate == date_value
                          ? detail::ProjectionOutcome::Equivalent
                          : detail::ProjectionOutcome::Conflict });
            }
        }
        if (date_value.empty()) {
            for (size_t index = 0U; index < entries.size(); ++index) {
                const Entry& entry = entries[index];
                if (any(entry.flags, EntryFlags::Deleted)
                    || entry.key.kind != MetaKeyKind::IptcDataset
                    || entry.key.data.iptc_dataset.record != 2U
                    || entry.key.data.iptc_dataset.dataset != time_dataset)
                    continue;
                std::string_view text;
                std::string candidate("date");
                if (!iptc_portable_text_value(arena, entry.value, &text)
                    || !append_iptc_time_to_xmp(text, &candidate)) {
                    if (observations)
                        observations->push_back(
                            { static_cast<EntryId>(index),
                              detail::ProjectionOutcome::Invalid });
                }
            }
            return false;
        }

        *out = date_value;
        std::string selected_value;
        for (size_t index = 0U; index < entries.size(); ++index) {
            const Entry& entry = entries[index];
            if (any(entry.flags, EntryFlags::Deleted)
                || entry.key.kind != MetaKeyKind::IptcDataset
                || entry.key.data.iptc_dataset.record != 2U
                || entry.key.data.iptc_dataset.dataset != time_dataset) {
                continue;
            }
            std::string_view text;
            std::string candidate = date_value;
            if (!iptc_portable_text_value(arena, entry.value, &text)
                || !append_iptc_time_to_xmp(text, &candidate)) {
                if (observations)
                    observations->push_back(
                        { static_cast<EntryId>(index),
                          detail::ProjectionOutcome::Invalid });
                continue;
            }
            if (selected_value.empty()) {
                selected_value = candidate;
                *out           = candidate;
                if (observations)
                    observations->push_back(
                        { static_cast<EntryId>(index),
                          detail::ProjectionOutcome::Emitted });
            } else if (observations) {
                observations->push_back(
                    { static_cast<EntryId>(index),
                      candidate == selected_value
                          ? detail::ProjectionOutcome::Equivalent
                          : detail::ProjectionOutcome::Conflict });
            }
        }
        return true;
    }

    static bool portable_iptc_datetime_matches_claim(
        const SpanWriter& writer, const PortablePropertyClaimMap& claims,
        std::string_view prefix, std::string_view name,
        std::string_view value) noexcept
    {
        const auto it = claims.find(PortablePropertyKey { prefix, name });
        return it != claims.end() && !value.empty()
               && it->second.scalar(writer) == value;
    }

    static bool emit_portable_iptc_datetime_property(
        const ByteArena& arena, std::span<const Entry> entries,
        uint16_t date_dataset, uint16_t time_dataset, std::string_view prefix,
        std::string_view name, SpanWriter* w,
        PortablePropertyClaimMap* claims) noexcept
    {
        if (!w || !claims) {
            return false;
        }
        const bool tracking = !w->projection_outcomes.empty();
        std::vector<PortableIptcDateObservation> observations;
        std::string value;
        if (!build_portable_iptc_datetime(arena, entries, date_dataset,
                                          time_dataset, &value,
                                          tracking ? &observations : nullptr)) {
            for (const PortableIptcDateObservation& observation :
                 observations) {
                if (observation.outcome == detail::ProjectionOutcome::Invalid)
                    w->record_projection(observation.entry,
                                         observation.outcome);
            }
            return false;
        }

        bool new_claim = false;
        if (!claim_portable_property_key(claims, prefix, name,
                                         PortablePropertyOwner::Iptc,
                                         PortablePropertyShape::Scalar,
                                         &new_claim)
            || !new_claim) {
            if (tracking) {
                const bool equivalent
                    = portable_iptc_datetime_matches_claim(*w, *claims, prefix,
                                                           name, value);
                for (const PortableIptcDateObservation& observation :
                     observations) {
                    if (observation.outcome
                        == detail::ProjectionOutcome::Invalid)
                        continue;
                    if (observation.outcome
                            == detail::ProjectionOutcome::Conflict
                        && equivalent)
                        continue;
                    w->record_projection(
                        observation.entry,
                        equivalent ? detail::ProjectionOutcome::Equivalent
                                   : detail::ProjectionOutcome::Conflict);
                }
            }
            return false;
        }
        const uint64_t before = w->needed;
        const bool emitted    = emit_portable_property_text(w, prefix, name,
                                                            value);
        if (tracking && emitted && w->needed > before) {
            for (const PortableIptcDateObservation& observation : observations)
                w->record_projection(observation.entry, observation.outcome);
        }
        return emitted;
    }

    static bool map_iptc_dataset_to_portable(
        uint16_t record, uint16_t dataset, std::string_view* out_prefix,
        std::string_view* out_name, bool* out_indexed,
        PortableIndexedProperty::Container* out_container) noexcept
    {
        if (!out_prefix || !out_name || !out_indexed || !out_container) {
            return false;
        }

        *out_prefix    = {};
        *out_name      = {};
        *out_indexed   = false;
        *out_container = PortableIndexedProperty::Container::Seq;

        if (record != 2U) {
            return false;
        }

        for (const detail::IptcXmpMappingDescriptor& mapping :
             detail::kIptcXmpMappings) {
            if (mapping.iptc_dataset != dataset) {
                continue;
            }
            *out_prefix  = mapping.prefix;
            *out_name    = mapping.property_root;
            *out_indexed = mapping.repeated;
            if (mapping.shape == detail::IptcXmpPropertyShape::Bag) {
                *out_container = PortableIndexedProperty::Container::Bag;
            } else if (mapping.shape == detail::IptcXmpPropertyShape::Seq) {
                *out_container = PortableIndexedProperty::Container::Seq;
            }
            return true;
        }
        return false;
    }

    static bool map_iptc_dataset_to_portable_structured(
        uint16_t record, uint16_t dataset, std::string_view* out_prefix,
        std::string_view* out_base, std::string_view* out_child_prefix,
        std::string_view* out_child) noexcept
    {
        if (!out_prefix || !out_base || !out_child_prefix || !out_child) {
            return false;
        }

        *out_prefix       = {};
        *out_base         = {};
        *out_child_prefix = {};
        *out_child        = {};

        if (record != 2U) {
            return false;
        }

        switch (dataset) {
        case 90U:  // City
            *out_prefix       = "Iptc4xmpCore";
            *out_base         = "LocationCreated";
            *out_child_prefix = "Iptc4xmpCore";
            *out_child        = "City";
            return true;
        case 92U:  // Sub-location
            *out_prefix       = "Iptc4xmpCore";
            *out_base         = "LocationCreated";
            *out_child_prefix = "Iptc4xmpCore";
            *out_child        = "Location";
            return true;
        case 95U:  // Province-State
            *out_prefix       = "Iptc4xmpCore";
            *out_base         = "LocationCreated";
            *out_child_prefix = "Iptc4xmpCore";
            *out_child        = "ProvinceState";
            return true;
        case 100U:  // Country-PrimaryLocationCode
            *out_prefix       = "Iptc4xmpCore";
            *out_base         = "LocationCreated";
            *out_child_prefix = "Iptc4xmpCore";
            *out_child        = "CountryCode";
            return true;
        case 101U:  // Country-PrimaryLocationName
            *out_prefix       = "Iptc4xmpCore";
            *out_base         = "LocationCreated";
            *out_child_prefix = "Iptc4xmpCore";
            *out_child        = "CountryName";
            return true;
        default: return false;
        }
    }

    static bool portable_property_would_emit(std::string_view prefix,
                                             std::string_view name,
                                             const ByteArena& arena,
                                             const MetaValue& value) noexcept;

    static bool process_portable_iptc_entry(
        const ByteArena& arena, const Entry& e, uint32_t order, SpanWriter* w,
        PortablePropertyClaimMap* claims,
        PortableLangAltClaimOwnerMap* lang_alt_claims,
        PortableStructuredChildClaimMap* structured_child_claims,
        std::vector<PortableIndexedProperty>* indexed,
        std::vector<PortableLangAltProperty>* lang_alt,
        std::vector<PortableStructuredProperty>* structured) noexcept
    {
        if (!w || !claims || !lang_alt_claims || !structured_child_claims
            || !indexed || !lang_alt || !structured
            || e.key.kind != MetaKeyKind::IptcDataset) {
            return false;
        }

        const MetaValue& value = claims->iptc_value(order, e);
        std::string_view structured_prefix;
        std::string_view structured_base;
        std::string_view structured_child_prefix;
        std::string_view structured_child;
        if (map_iptc_dataset_to_portable_structured(
                e.key.data.iptc_dataset.record, e.key.data.iptc_dataset.dataset,
                &structured_prefix, &structured_base, &structured_child_prefix,
                &structured_child)
            && portable_scalar_like_value_supported(arena, value)) {
            bool new_claim = false;
            if (!claim_portable_property_key(claims, structured_prefix,
                                             structured_base,
                                             PortablePropertyOwner::Iptc,
                                             PortablePropertyShape::Structured,
                                             &new_claim)) {
                return false;
            }
            if (!claim_portable_structured_child_key(
                    structured_child_claims, structured_prefix, structured_base,
                    structured_child_prefix, structured_child,
                    PortableStructuredChildShape::Scalar)) {
                return false;
            }

            PortableStructuredProperty structured_item;
            structured_item.prefix       = structured_prefix;
            structured_item.base         = structured_base;
            structured_item.child_prefix = structured_child_prefix;
            structured_item.child        = structured_child;
            structured_item.order        = order;
            structured_item.value        = &value;
            structured->push_back(structured_item);
        }

        std::string_view prefix;
        std::string_view name;
        bool indexed_property = false;
        PortableIndexedProperty::Container container
            = PortableIndexedProperty::Container::Seq;
        if (!map_iptc_dataset_to_portable(e.key.data.iptc_dataset.record,
                                          e.key.data.iptc_dataset.dataset,
                                          &prefix, &name, &indexed_property,
                                          &container)) {
            return false;
        }

        if (indexed_property) {
            if (!portable_scalar_like_value_supported(arena, value)) {
                return false;
            }
            bool new_claim = false;
            if (!claim_portable_property_key(claims, prefix, name,
                                             PortablePropertyOwner::Iptc,
                                             PortablePropertyShape::Indexed,
                                             &new_claim)) {
                return false;
            }
            PortableIndexedProperty item;
            item.prefix    = prefix;
            item.base      = name;
            item.index     = order + 1U;
            item.order     = order;
            item.value     = &value;
            item.container = container;
            indexed->push_back(item);
            return false;
        }

        if (portable_property_prefers_lang_alt(prefix, name)) {
            if (!portable_property_would_emit(prefix, name, arena, value)) {
                return false;
            }
            bool new_claim = false;
            if (!claim_portable_lang_alt_property_key(
                    claims, lang_alt_claims, prefix, name, "x-default",
                    PortablePropertyOwner::Iptc, &new_claim)) {
                return false;
            }
            PortableLangAltProperty item;
            item.prefix = prefix;
            item.base   = name;
            item.lang   = "x-default";
            item.order  = order;
            item.value  = &value;
            lang_alt->push_back(item);
            return false;
        }

        if (!portable_property_would_emit(prefix, name, arena, value)) {
            return false;
        }
        bool new_claim = false;
        if (!claim_portable_property_key(claims, prefix, name,
                                         PortablePropertyOwner::Iptc,
                                         PortablePropertyShape::Scalar,
                                         &new_claim)
            || !new_claim) {
            return false;
        }

        return emit_portable_property(w, prefix, name, arena, value);
    }

    static bool portable_property_would_emit(std::string_view prefix,
                                             std::string_view name,
                                             const ByteArena& arena,
                                             const MetaValue& v) noexcept
    {
        SpanWriter w(std::span<std::byte> {}, 0U);
        const uint64_t before = w.needed;
        return emit_portable_property(&w, prefix, name, arena, v)
               && w.needed > before;
    }

    static bool portable_exif_property_would_emit(
        std::string_view prefix, std::string_view ifd, uint16_t tag,
        std::string_view name, const ByteArena& arena,
        std::span<const Entry> entries, const MetaValue& v, EntryFlags flags,
        XmpPortableProfile profile) noexcept
    {
        if (profile == XmpPortableProfile::Standard && ifd == "exififd"
            && (tag == 0x9010U || tag == 0x9011U || tag == 0x9012U
                || tag == 0x9290U || tag == 0x9291U || tag == 0x9292U))
            return false;
        if (!portable_capture_scalar_value_valid(arena, ifd, tag, v, flags))
            return false;
        if (ifd == "exififd" && tag == 0x9286U) {
            uint32_t version = 0U;
            return detail::exif_store_version(arena, entries, &version)
                   && detail::user_comment_value(arena, v, version, flags,
                                                 nullptr);
        }
        if (standard_camera_date_field(profile, ifd, tag)) {
            std::string date;
            return normalize_portable_exif_date(arena, v, &date);
        }
        SpanWriter w(std::span<std::byte> {}, 0U);
        w.profile             = profile;
        const uint64_t before = w.needed;
        if (emit_portable_exif_tag_property_override(&w, prefix, ifd, tag, name,
                                                     arena, entries, v,
                                                     flags)) {
            return w.needed > before;
        }
        return emit_portable_property(&w, prefix, name, arena, v)
               && w.needed > before;
    }

    static void collect_generated_portable_property_keys(
        const ByteArena& arena, std::span<const Entry> entries,
        const XmpPortableOptions& options,
        const PortablePropertyClaimMap& claims,
        PortablePropertyGeneratedShapeSet* out,
        PortableGeneratedLangAltKeySet* out_lang_alt) noexcept
    {
        if (!out || !out_lang_alt) {
            return;
        }
        out->clear();
        out_lang_alt->clear();

        if (options.include_iptc) {
            std::string value;
            if (build_portable_iptc_datetime(arena, entries, 55U, 60U, &value)) {
                (void)out->insert(PortablePropertyGeneratedShape {
                    PortablePropertyKey { "photoshop", "DateCreated" },
                    PortablePropertyShape::Scalar });
            }
            if (build_portable_iptc_datetime(arena, entries, 62U, 63U, &value)) {
                (void)out->insert(PortablePropertyGeneratedShape {
                    PortablePropertyKey { "xmp", "CreateDate" },
                    PortablePropertyShape::Scalar });
            }
        }

        for (size_t i = 0; i < entries.size(); ++i) {
            const Entry& e = entries[i];
            if (any(e.flags, EntryFlags::Deleted)) {
                continue;
            }

            if (options.include_exif && e.key.kind == MetaKeyKind::ExifTag) {
                const std::string_view ifd
                    = arena_string(arena, e.key.data.exif_tag.ifd);
                const uint16_t tag = e.key.data.exif_tag.tag;
                std::string_view prefix;
                if (!ifd_to_portable_prefix(ifd, tag, &prefix)) {
                    continue;
                }

                if (ifd == "exififd"
                    && (portable_exif_ex_identity_tag(tag)
                        || detail::environment_tag(tag) || tag == 0xa500U
                        || detail::composite_tag(tag)
                        || (tag >= 0x8830U && tag <= 0x8835U)
                        || (options.profile == XmpPortableProfile::Standard
                            && tag == 0x8827U)
                        || (tag == 0x8827U
                            && portable_has_sensitivity_type(arena, entries))))
                    prefix = "exifEX";
                prefix = portable_exif_output_prefix(prefix, tag,
                                                     options.profile);
                if ((ifd == "gpsifd" || ifd.ends_with("_gpsifd"))
                    && (has_invalid_urational_value(arena, e.value)
                        || has_invalid_srational_value(arena, e.value))) {
                    continue;
                }
                if (portable_skip_invalid_rational_tag(tag)
                    && (has_invalid_urational_value(arena, e.value)
                        || has_invalid_srational_value(arena, e.value))) {
                    continue;
                }
                if (tag == 0x9203U
                    && has_invalid_srational_value(arena, e.value)) {
                    continue;
                }

                const std::string_view tag_name = exif_tag_name(ifd, tag);
                if (tag_name.empty()) {
                    continue;
                }

                std::string_view portable_tag_name
                    = portable_property_name_for_exif_tag(prefix, ifd, tag,
                                                          tag_name,
                                                          options.profile);
                if (options.exiftool_gpsdatetime_alias && prefix == "exif"
                    && tag == 0x0007U && portable_tag_name == "GPSTimeStamp") {
                    portable_tag_name = "GPSDateTime";
                }
                if (portable_tag_name.empty()
                    || exif_tag_is_nonportable_blob(tag)
                    || tag_name.ends_with("IFDPointer")
                    || tag_name == "SubIFDs") {
                    continue;
                }

                if (portable_exif_property_would_emit(
                        prefix, ifd, tag, portable_tag_name, arena, entries,
                        portable_exif_source_value(arena, e), e.flags,
                        options.profile)) {
                    if (ifd == "exififd" && tag == 0x9286U)
                        (void)out_lang_alt->insert(PortableGeneratedLangAltKey {
                            { prefix, portable_tag_name }, "x-default" });
                    (void)out->insert(PortablePropertyGeneratedShape {
                        PortablePropertyKey { prefix, portable_tag_name },
                        (ifd == "exififd" && tag == 0x9286U)
                            ? PortablePropertyShape::LangAlt
                        : (tag == 0xa462U
                           || (ifd == "exififd"
                               && (detail::structured_capture_tag(tag)
                                   || tag == 0xa40dU
                                   || tag == detail::kLearningOptOutInTag)))
                            ? PortablePropertyShape::Structured
                        : (tag == 0xa432U || tag == 0x9214U || tag == 0xa214U
                           || tag == 0x9101U || tag == 0xa461U)
                            ? PortablePropertyShape::Indexed
                            : PortablePropertyShape::Scalar });
                }

                const std::string_view xmp_alias_name
                    = portable_xmp_alias_name_for_exif_tag(ifd, tag,
                                                           options.profile);
                if (!xmp_alias_name.empty()
                    && portable_exif_property_would_emit(
                        "xmp", ifd, tag, xmp_alias_name, arena, entries,
                        e.value, e.flags, options.profile)) {
                    (void)out->insert(PortablePropertyGeneratedShape {
                        PortablePropertyKey { "xmp", xmp_alias_name },
                        PortablePropertyShape::Scalar });
                }
                continue;
            }

            if (!options.include_iptc
                || e.key.kind != MetaKeyKind::IptcDataset) {
                continue;
            }

            const MetaValue& value = claims.iptc_value(i, e);
            std::string_view prefix;
            std::string_view name;
            bool indexed_property = false;
            PortableIndexedProperty::Container container
                = PortableIndexedProperty::Container::Seq;
            if (!map_iptc_dataset_to_portable(e.key.data.iptc_dataset.record,
                                              e.key.data.iptc_dataset.dataset,
                                              &prefix, &name, &indexed_property,
                                              &container)) {
                continue;
            }

            if (indexed_property) {
                if (portable_property_would_emit(prefix, name, arena, value)) {
                    (void)out->insert(PortablePropertyGeneratedShape {
                        PortablePropertyKey { prefix, name },
                        PortablePropertyShape::Indexed });
                }
                continue;
            }

            std::string_view structured_prefix;
            std::string_view structured_base;
            std::string_view structured_child_prefix;
            std::string_view structured_child;
            if (map_iptc_dataset_to_portable_structured(
                    e.key.data.iptc_dataset.record,
                    e.key.data.iptc_dataset.dataset, &structured_prefix,
                    &structured_base, &structured_child_prefix,
                    &structured_child)
                && portable_property_would_emit(structured_child_prefix,
                                                structured_child, arena,
                                                value)) {
                (void)out->insert(PortablePropertyGeneratedShape {
                    PortablePropertyKey { structured_prefix, structured_base },
                    PortablePropertyShape::Structured });
            }

            if (portable_property_prefers_lang_alt(prefix, name)) {
                if (portable_property_would_emit(prefix, name, arena, value)) {
                    (void)out_lang_alt->insert(PortableGeneratedLangAltKey {
                        PortablePropertyKey { prefix, name }, "x-default" });
                }
                continue;
            }

            if (portable_property_would_emit(prefix, name, arena, value)) {
                (void)out->insert(PortablePropertyGeneratedShape {
                    PortablePropertyKey { prefix, name },
                    PortablePropertyShape::Scalar });
            }
        }
    }

    static bool portable_language_less(std::string_view a,
                                       std::string_view b) noexcept
    {
        const bool a_default = detail::xmp_structure_language_is_default(a);
        const bool b_default = detail::xmp_structure_language_is_default(b);
        return a_default != b_default ? a_default : a < b;
    }

    static bool
    portable_lang_alt_property_less(const PortableLangAltProperty& a,
                                    const PortableLangAltProperty& b) noexcept
    {
        if (a.prefix != b.prefix) {
            return a.prefix < b.prefix;
        }
        if (a.base != b.base) {
            return a.base < b.base;
        }
        if (a.lang != b.lang) {
            return portable_language_less(a.lang, b.lang);
        }
        return a.order < b.order;
    }

    static bool emit_portable_lang_alt_property_group(
        SpanWriter* w, std::string_view prefix, std::string_view name,
        const ByteArena& arena,
        std::span<const PortableLangAltProperty> items) noexcept
    {
        if (!w || prefix.empty() || name.empty() || items.empty()) {
            return false;
        }

        uint32_t valid = 0U;
        for (size_t i = 0; i < items.size(); ++i) {
            if (!items[i].value || !xmp_lang_value_is_safe(items[i].lang)) {
                continue;
            }
            if (items[i].user_comment
                || portable_scalar_like_value_supported(arena,
                                                        *items[i].value)) {
                valid += 1U;
            }
        }
        if (valid == 0U) {
            return false;
        }

        w->append(kIndent3);
        w->append("<");
        w->append(prefix);
        w->append(":");
        w->append(name);
        w->append(">\n");
        w->append(kIndent4);
        w->append("<rdf:Alt>\n");

        for (size_t i = 0; i < items.size(); ++i) {
            if (!items[i].value || !xmp_lang_value_is_safe(items[i].lang)
                || (!items[i].user_comment
                    && !portable_scalar_like_value_supported(arena,
                                                             *items[i].value))) {
                continue;
            }
            w->append(kIndent4);
            w->append(kIndent1);
            w->append("<rdf:li xml:lang=\"");
            w->append(items[i].lang);
            w->append("\">");
            if (items[i].user_comment) {
                size_t offset = 0U;
                while (offset < items[i].comment.text.size()) {
                    uint32_t code = 0U;
                    (void)detail::user_comment_next(items[i].comment, &offset,
                                                    &code);
                    append_capture_codepoint(code, w);
                }
            } else {
                (void)emit_portable_value_inline(arena, *items[i].value, w);
            }
            w->append("</rdf:li>\n");
            w->record_projection(items[i].order,
                                 detail::ProjectionOutcome::Emitted);
        }

        w->append(kIndent4);
        w->append("</rdf:Alt>\n");
        w->append(kIndent3);
        w->append("</");
        w->append(prefix);
        w->append(":");
        w->append(name);
        w->append(">\n");
        return true;
    }

    static void emit_portable_lang_alt_groups(
        SpanWriter* w, const ByteArena& arena,
        std::vector<PortableLangAltProperty>* lang_alt, uint32_t max_entries,
        uint32_t* emitted) noexcept
    {
        if (!w || !lang_alt || !emitted || w->limit_hit || lang_alt->empty()) {
            return;
        }

        std::stable_sort(lang_alt->begin(), lang_alt->end(),
                         portable_lang_alt_property_less);

        size_t i = 0U;
        while (i < lang_alt->size()) {
            if (max_entries != 0U && *emitted >= max_entries) {
                w->limit_hit = true;
                break;
            }

            size_t j = i + 1U;
            while (j < lang_alt->size()
                   && (*lang_alt)[j].prefix == (*lang_alt)[i].prefix
                   && (*lang_alt)[j].base == (*lang_alt)[i].base) {
                j += 1U;
            }

            if (emit_portable_lang_alt_property_group(
                    w, (*lang_alt)[i].prefix, (*lang_alt)[i].base, arena,
                    std::span<const PortableLangAltProperty>(
                        lang_alt->data() + i, j - i))) {
                *emitted += 1U;
            }

            i = j;
        }
    }

    static bool
    portable_indexed_property_less(const PortableIndexedProperty& a,
                                   const PortableIndexedProperty& b) noexcept
    {
        if (a.prefix != b.prefix) {
            return a.prefix < b.prefix;
        }
        if (a.base != b.base) {
            return a.base < b.base;
        }
        if (a.index != b.index) {
            return a.index < b.index;
        }
        if (a.container != b.container) {
            return static_cast<uint8_t>(a.container)
                   < static_cast<uint8_t>(b.container);
        }
        return a.order < b.order;
    }

    static bool portable_structured_property_less(
        const PortableStructuredProperty& a,
        const PortableStructuredProperty& b) noexcept
    {
        if (a.prefix != b.prefix) {
            return a.prefix < b.prefix;
        }
        if (a.base != b.base) {
            return a.base < b.base;
        }
        if (a.child_prefix != b.child_prefix) {
            return a.child_prefix < b.child_prefix;
        }
        if (a.order != b.order) {
            return a.order < b.order;
        }
        return a.child < b.child;
    }

    static bool portable_structured_lang_alt_property_less(
        const PortableStructuredLangAltProperty& a,
        const PortableStructuredLangAltProperty& b) noexcept
    {
        if (a.prefix != b.prefix) {
            return a.prefix < b.prefix;
        }
        if (a.base != b.base) {
            return a.base < b.base;
        }
        if (a.child_prefix != b.child_prefix) {
            return a.child_prefix < b.child_prefix;
        }
        if (a.child != b.child) {
            return a.child < b.child;
        }
        if (a.lang != b.lang) {
            return portable_language_less(a.lang, b.lang);
        }
        return a.order < b.order;
    }

    static bool portable_structured_indexed_property_less(
        const PortableStructuredIndexedProperty& a,
        const PortableStructuredIndexedProperty& b) noexcept
    {
        if (a.prefix != b.prefix) {
            return a.prefix < b.prefix;
        }
        if (a.base != b.base) {
            return a.base < b.base;
        }
        if (a.child_prefix != b.child_prefix) {
            return a.child_prefix < b.child_prefix;
        }
        if (a.child != b.child) {
            return a.child < b.child;
        }
        if (a.index != b.index) {
            return a.index < b.index;
        }
        if (a.container != b.container) {
            return static_cast<uint8_t>(a.container)
                   < static_cast<uint8_t>(b.container);
        }
        return a.order < b.order;
    }

    static bool portable_structured_nested_property_less(
        const PortableStructuredNestedProperty& a,
        const PortableStructuredNestedProperty& b) noexcept
    {
        if (a.prefix != b.prefix) {
            return a.prefix < b.prefix;
        }
        if (a.base != b.base) {
            return a.base < b.base;
        }
        if (a.child_order != b.child_order) {
            return a.child_order < b.child_order;
        }
        if (a.order != b.order) {
            return a.order < b.order;
        }
        if (a.child != b.child) {
            return a.child < b.child;
        }
        return a.grandchild < b.grandchild;
    }

    static bool portable_structured_nested_lang_alt_property_less(
        const PortableStructuredNestedLangAltProperty& a,
        const PortableStructuredNestedLangAltProperty& b) noexcept
    {
        if (a.prefix != b.prefix) {
            return a.prefix < b.prefix;
        }
        if (a.base != b.base) {
            return a.base < b.base;
        }
        if (a.child_order != b.child_order) {
            return a.child_order < b.child_order;
        }
        if (a.array_order != b.array_order) {
            return a.array_order < b.array_order;
        }
        if (a.order != b.order) {
            return a.order < b.order;
        }
        if (a.child != b.child) {
            return a.child < b.child;
        }
        if (a.grandchild != b.grandchild) {
            return a.grandchild < b.grandchild;
        }
        return portable_language_less(a.lang, b.lang);
    }

    static bool portable_structured_nested_indexed_property_less(
        const PortableStructuredNestedIndexedProperty& a,
        const PortableStructuredNestedIndexedProperty& b) noexcept
    {
        if (a.prefix != b.prefix) {
            return a.prefix < b.prefix;
        }
        if (a.base != b.base) {
            return a.base < b.base;
        }
        if (a.child_order != b.child_order) {
            return a.child_order < b.child_order;
        }
        if (a.array_order != b.array_order) {
            return a.array_order < b.array_order;
        }
        if (a.order != b.order) {
            return a.order < b.order;
        }
        if (a.child != b.child) {
            return a.child < b.child;
        }
        if (a.grandchild != b.grandchild) {
            return a.grandchild < b.grandchild;
        }
        if (a.index != b.index) {
            return a.index < b.index;
        }
        return static_cast<uint8_t>(a.container)
               < static_cast<uint8_t>(b.container);
    }

    static bool portable_indexed_structured_property_less(
        const PortableIndexedStructuredProperty& a,
        const PortableIndexedStructuredProperty& b) noexcept
    {
        if (a.prefix != b.prefix) {
            return a.prefix < b.prefix;
        }
        if (a.base != b.base) {
            return a.base < b.base;
        }
        if (a.item_index != b.item_index) {
            return a.item_index < b.item_index;
        }
        if (a.child_prefix != b.child_prefix) {
            return a.child_prefix < b.child_prefix;
        }
        if (a.order != b.order) {
            return a.order < b.order;
        }
        return a.child < b.child;
    }

    static bool portable_indexed_structured_nested_property_less(
        const PortableIndexedStructuredNestedProperty& a,
        const PortableIndexedStructuredNestedProperty& b) noexcept
    {
        if (a.prefix != b.prefix) {
            return a.prefix < b.prefix;
        }
        if (a.base != b.base) {
            return a.base < b.base;
        }
        if (a.item_index != b.item_index) {
            return a.item_index < b.item_index;
        }
        if (a.order != b.order) {
            return a.order < b.order;
        }
        if (a.child != b.child) {
            return a.child < b.child;
        }
        return a.grandchild < b.grandchild;
    }

    static bool portable_indexed_structured_nested_lang_alt_property_less(
        const PortableIndexedStructuredNestedLangAltProperty& a,
        const PortableIndexedStructuredNestedLangAltProperty& b) noexcept
    {
        if (a.prefix != b.prefix) {
            return a.prefix < b.prefix;
        }
        if (a.base != b.base) {
            return a.base < b.base;
        }
        if (a.item_index != b.item_index) {
            return a.item_index < b.item_index;
        }
        if (a.order != b.order) {
            return a.order < b.order;
        }
        if (a.child != b.child) {
            return a.child < b.child;
        }
        if (a.grandchild != b.grandchild) {
            return a.grandchild < b.grandchild;
        }
        return portable_language_less(a.lang, b.lang);
    }

    static bool portable_indexed_structured_nested_indexed_property_less(
        const PortableIndexedStructuredNestedIndexedProperty& a,
        const PortableIndexedStructuredNestedIndexedProperty& b) noexcept
    {
        if (a.prefix != b.prefix) {
            return a.prefix < b.prefix;
        }
        if (a.base != b.base) {
            return a.base < b.base;
        }
        if (a.item_index != b.item_index) {
            return a.item_index < b.item_index;
        }
        if (a.order != b.order) {
            return a.order < b.order;
        }
        if (a.child != b.child) {
            return a.child < b.child;
        }
        if (a.grandchild != b.grandchild) {
            return a.grandchild < b.grandchild;
        }
        if (a.index != b.index) {
            return a.index < b.index;
        }
        return static_cast<uint8_t>(a.container)
               < static_cast<uint8_t>(b.container);
    }

    static bool portable_indexed_structured_indexed_nested_property_less(
        const PortableIndexedStructuredIndexedNestedProperty& a,
        const PortableIndexedStructuredIndexedNestedProperty& b) noexcept
    {
        if (a.prefix != b.prefix) {
            return a.prefix < b.prefix;
        }
        if (a.base != b.base) {
            return a.base < b.base;
        }
        if (a.item_index != b.item_index) {
            return a.item_index < b.item_index;
        }
        if (a.child_prefix != b.child_prefix) {
            return a.child_prefix < b.child_prefix;
        }
        if (a.child != b.child) {
            return a.child < b.child;
        }
        if (a.child_index != b.child_index) {
            return a.child_index < b.child_index;
        }
        if (a.order != b.order) {
            return a.order < b.order;
        }
        if (a.grandchild != b.grandchild) {
            return a.grandchild < b.grandchild;
        }
        return static_cast<uint8_t>(a.child_container)
               < static_cast<uint8_t>(b.child_container);
    }

    static bool portable_indexed_structured_deep_nested_property_less(
        const PortableIndexedStructuredDeepNestedProperty& a,
        const PortableIndexedStructuredDeepNestedProperty& b) noexcept
    {
        if (a.prefix != b.prefix) {
            return a.prefix < b.prefix;
        }
        if (a.base != b.base) {
            return a.base < b.base;
        }
        if (a.item_index != b.item_index) {
            return a.item_index < b.item_index;
        }
        if (a.child != b.child) {
            return a.child < b.child;
        }
        if (a.grandchild_prefix != b.grandchild_prefix) {
            return a.grandchild_prefix < b.grandchild_prefix;
        }
        if (a.grandchild != b.grandchild) {
            return a.grandchild < b.grandchild;
        }
        if (a.order != b.order) {
            return a.order < b.order;
        }
        if (a.leaf_prefix != b.leaf_prefix) {
            return a.leaf_prefix < b.leaf_prefix;
        }
        return a.leaf < b.leaf;
    }

    static bool portable_indexed_structured_lang_alt_property_less(
        const PortableIndexedStructuredLangAltProperty& a,
        const PortableIndexedStructuredLangAltProperty& b) noexcept
    {
        if (a.prefix != b.prefix) {
            return a.prefix < b.prefix;
        }
        if (a.base != b.base) {
            return a.base < b.base;
        }
        if (a.item_index != b.item_index) {
            return a.item_index < b.item_index;
        }
        if (a.child_prefix != b.child_prefix) {
            return a.child_prefix < b.child_prefix;
        }
        if (a.child != b.child) {
            return a.child < b.child;
        }
        if (a.lang != b.lang) {
            return portable_language_less(a.lang, b.lang);
        }
        return a.order < b.order;
    }

    static bool portable_indexed_structured_indexed_property_less(
        const PortableIndexedStructuredIndexedProperty& a,
        const PortableIndexedStructuredIndexedProperty& b) noexcept
    {
        if (a.prefix != b.prefix) {
            return a.prefix < b.prefix;
        }
        if (a.base != b.base) {
            return a.base < b.base;
        }
        if (a.item_index != b.item_index) {
            return a.item_index < b.item_index;
        }
        if (a.child_prefix != b.child_prefix) {
            return a.child_prefix < b.child_prefix;
        }
        if (a.child != b.child) {
            return a.child < b.child;
        }
        if (a.index != b.index) {
            return a.index < b.index;
        }
        if (a.container != b.container) {
            return static_cast<uint8_t>(a.container)
                   < static_cast<uint8_t>(b.container);
        }
        return a.order < b.order;
    }


    static bool emit_portable_indexed_property_group(
        SpanWriter* w, std::string_view prefix, std::string_view name,
        const ByteArena& arena,
        std::span<const PortableIndexedProperty> items) noexcept
    {
        if (!w || prefix.empty() || name.empty() || items.empty()) {
            return false;
        }

        uint32_t valid = 0U;
        for (size_t i = 0; i < items.size(); ++i) {
            if (!items[i].value) {
                continue;
            }
            if (portable_scalar_like_value_supported(arena, *items[i].value)) {
                valid += 1U;
            }
        }
        if (valid == 0U) {
            return false;
        }

        w->append(kIndent3);
        w->append("<");
        w->append(prefix);
        w->append(":");
        w->append(name);
        w->append(">\n");
        w->append(kIndent4);
        const PortableIndexedProperty::Container container = items[0].container;
        w->append(container == PortableIndexedProperty::Container::Bag
                      ? "<rdf:Bag>\n"
                      : "<rdf:Seq>\n");

        uint32_t position = 0U;
        for (size_t i = 0; i < items.size(); ++i) {
            if (items[i].empty_container) {
                w->record_projection(items[i].order,
                                     detail::ProjectionOutcome::Emitted);
                continue;
            }
            if (!items[i].value
                || !portable_scalar_like_value_supported(arena,
                                                         *items[i].value)) {
                continue;
            }
            w->append(kIndent4);
            w->append(kIndent1);
            w->append("<rdf:li>");
            (void)emit_portable_value_inline(arena, *items[i].value, w);
            w->append("</rdf:li>\n");
            ++position;
            if (w->index_changes && items[i].explicit_index
                && items[i].index != position) {
                detail::XmpIndexChanges& changes = *w->index_changes;
                ++changes.total;
                if (changes.details.size() < changes.limit)
                    changes.details.push_back({ items[i].order, position });
            }
            w->record_projection(items[i].order,
                                 detail::ProjectionOutcome::Emitted);
        }

        w->append(kIndent4);
        w->append(container == PortableIndexedProperty::Container::Bag
                      ? "</rdf:Bag>\n"
                      : "</rdf:Seq>\n");
        w->append(kIndent3);
        w->append("</");
        w->append(prefix);
        w->append(":");
        w->append(name);
        w->append(">\n");
        return true;
    }

    static void
    emit_portable_indexed_groups(SpanWriter* w, const ByteArena& arena,
                                 std::vector<PortableIndexedProperty>* indexed,
                                 uint32_t max_entries,
                                 uint32_t* emitted) noexcept
    {
        if (!w || !indexed || !emitted || w->limit_hit || indexed->empty()) {
            return;
        }

        if (w->index_changes)
            w->index_changes->details.reserve(
                std::min<size_t>(indexed->size(), w->index_changes->limit));
        std::stable_sort(indexed->begin(), indexed->end(),
                         portable_indexed_property_less);

        size_t i = 0U;
        while (i < indexed->size()) {
            if (max_entries != 0U && *emitted >= max_entries) {
                w->limit_hit = true;
                break;
            }

            size_t j = i + 1U;
            while (j < indexed->size()
                   && (*indexed)[j].prefix == (*indexed)[i].prefix
                   && (*indexed)[j].base == (*indexed)[i].base
                   && (*indexed)[j].container == (*indexed)[i].container) {
                j += 1U;
            }

            if (emit_portable_indexed_property_group(
                    w, (*indexed)[i].prefix, (*indexed)[i].base, arena,
                    std::span<const PortableIndexedProperty>(indexed->data() + i,
                                                             j - i))) {
                *emitted += 1U;
            }

            i = j;
        }
    }

    static bool emit_portable_structured_indexed_child_group(
        SpanWriter* w, std::string_view prefix, std::string_view child_prefix,
        std::string_view name, const ByteArena& arena,
        std::span<const PortableStructuredIndexedProperty> items) noexcept
    {
        (void)prefix;
        if (!w || prefix.empty() || child_prefix.empty() || name.empty()
            || items.empty()) {
            return false;
        }

        uint32_t valid = 0U;
        for (size_t i = 0; i < items.size(); ++i) {
            if (!items[i].value) {
                continue;
            }
            if (portable_scalar_like_value_supported(arena, *items[i].value)) {
                valid += 1U;
            }
        }
        if (valid == 0U) {
            return false;
        }

        w->append(kIndent4);
        w->append("<");
        w->append(child_prefix);
        w->append(":");
        w->append(name);
        w->append(">\n");
        w->append(kIndent4);
        w->append(kIndent1);
        w->append(items[0].container == PortableIndexedProperty::Container::Bag
                      ? "<rdf:Bag>\n"
                      : "<rdf:Seq>\n");

        for (size_t i = 0; i < items.size(); ++i) {
            if (!items[i].value
                || !portable_scalar_like_value_supported(arena,
                                                         *items[i].value)) {
                continue;
            }
            w->append(kIndent4);
            w->append(kIndent2);
            w->append("<rdf:li>");
            (void)emit_portable_value_inline(arena, *items[i].value, w);
            w->append("</rdf:li>\n");
            w->record_projection(items[i].order,
                                 detail::ProjectionOutcome::Emitted);
        }

        w->append(kIndent4);
        w->append(kIndent1);
        w->append(items[0].container == PortableIndexedProperty::Container::Bag
                      ? "</rdf:Bag>\n"
                      : "</rdf:Seq>\n");
        w->append(kIndent4);
        w->append("</");
        w->append(child_prefix);
        w->append(":");
        w->append(name);
        w->append(">\n");
        return true;
    }

    static bool emit_portable_structured_lang_alt_child_group(
        SpanWriter* w, std::string_view prefix, std::string_view child_prefix,
        std::string_view name, const ByteArena& arena,
        std::span<const PortableStructuredLangAltProperty> items) noexcept
    {
        (void)prefix;
        if (!w || prefix.empty() || child_prefix.empty() || name.empty()
            || items.empty()) {
            return false;
        }

        uint32_t valid = 0U;
        for (size_t i = 0; i < items.size(); ++i) {
            if (!items[i].value || !xmp_lang_value_is_safe(items[i].lang)) {
                continue;
            }
            if (portable_scalar_like_value_supported(arena, *items[i].value)) {
                valid += 1U;
            }
        }
        if (valid == 0U) {
            return false;
        }

        w->append(kIndent4);
        w->append("<");
        w->append(child_prefix);
        w->append(":");
        w->append(name);
        w->append(">\n");
        w->append(kIndent4);
        w->append(kIndent1);
        w->append("<rdf:Alt>\n");

        for (size_t i = 0; i < items.size(); ++i) {
            if (!items[i].value || !xmp_lang_value_is_safe(items[i].lang)
                || !portable_scalar_like_value_supported(arena,
                                                         *items[i].value)) {
                continue;
            }
            w->append(kIndent4);
            w->append(kIndent2);
            w->append("<rdf:li xml:lang=\"");
            w->append(items[i].lang);
            w->append("\">");
            (void)emit_portable_value_inline(arena, *items[i].value, w);
            w->append("</rdf:li>\n");
            w->record_projection(items[i].order,
                                 detail::ProjectionOutcome::Emitted);
        }

        w->append(kIndent4);
        w->append(kIndent1);
        w->append("</rdf:Alt>\n");
        w->append(kIndent4);
        w->append("</");
        w->append(child_prefix);
        w->append(":");
        w->append(name);
        w->append(">\n");
        return true;
    }

    static bool emit_portable_structured_nested_lang_alt_child_group(
        SpanWriter* w, std::string_view prefix, std::string_view name,
        const ByteArena& arena,
        std::span<const PortableStructuredNestedLangAltProperty> items) noexcept
    {
        if (!w || prefix.empty() || name.empty() || items.empty()) {
            return false;
        }
        std::string_view child_prefix;
        std::string_view child_name;
        if (!resolve_qualified_xmp_property_name(prefix, name, &child_prefix,
                                                 &child_name)) {
            return false;
        }

        uint32_t valid = 0U;
        for (size_t i = 0; i < items.size(); ++i) {
            if (!items[i].value || !xmp_lang_value_is_safe(items[i].lang)) {
                continue;
            }
            if (portable_scalar_like_value_supported(arena, *items[i].value)) {
                valid += 1U;
            }
        }
        if (valid == 0U) {
            return false;
        }

        w->append(kIndent4);
        w->append(kIndent1);
        w->append("<");
        w->append(child_prefix);
        w->append(":");
        w->append(child_name);
        w->append(">\n");
        w->append(kIndent4);
        w->append(kIndent2);
        w->append("<rdf:Alt>\n");

        for (size_t i = 0; i < items.size(); ++i) {
            if (!items[i].value || !xmp_lang_value_is_safe(items[i].lang)
                || !portable_scalar_like_value_supported(arena,
                                                         *items[i].value)) {
                continue;
            }
            w->append(kIndent4);
            w->append(kIndent3);
            w->append("<rdf:li xml:lang=\"");
            w->append(items[i].lang);
            w->append("\">");
            (void)emit_portable_value_inline(arena, *items[i].value, w);
            w->append("</rdf:li>\n");
            w->record_projection(items[i].order,
                                 detail::ProjectionOutcome::Emitted);
        }

        w->append(kIndent4);
        w->append(kIndent2);
        w->append("</rdf:Alt>\n");
        w->append(kIndent4);
        w->append(kIndent1);
        w->append("</");
        w->append(child_prefix);
        w->append(":");
        w->append(child_name);
        w->append(">\n");
        return true;
    }

    static bool emit_portable_structured_nested_indexed_child_group(
        SpanWriter* w, std::string_view prefix, std::string_view name,
        const ByteArena& arena,
        std::span<const PortableStructuredNestedIndexedProperty> items) noexcept
    {
        if (!w || prefix.empty() || name.empty() || items.empty()) {
            return false;
        }
        std::string_view child_prefix;
        std::string_view child_name;
        if (!resolve_qualified_xmp_property_name(prefix, name, &child_prefix,
                                                 &child_name)) {
            return false;
        }

        uint32_t valid = 0U;
        for (size_t i = 0; i < items.size(); ++i) {
            if (!items[i].value) {
                continue;
            }
            if (portable_scalar_like_value_supported(arena, *items[i].value)) {
                valid += 1U;
            }
        }
        if (valid == 0U) {
            return false;
        }

        w->append(kIndent4);
        w->append(kIndent1);
        w->append("<");
        w->append(child_prefix);
        w->append(":");
        w->append(child_name);
        w->append(">\n");
        w->append(kIndent4);
        w->append(kIndent2);
        w->append(items[0].container == PortableIndexedProperty::Container::Bag
                      ? "<rdf:Bag>\n"
                      : "<rdf:Seq>\n");

        for (size_t i = 0; i < items.size(); ++i) {
            if (!items[i].value
                || !portable_scalar_like_value_supported(arena,
                                                         *items[i].value)) {
                continue;
            }
            w->append(kIndent4);
            w->append(kIndent3);
            w->append("<rdf:li>");
            (void)emit_portable_value_inline(arena, *items[i].value, w);
            w->append("</rdf:li>\n");
            w->record_projection(items[i].order,
                                 detail::ProjectionOutcome::Emitted);
        }

        w->append(kIndent4);
        w->append(kIndent2);
        w->append(items[0].container == PortableIndexedProperty::Container::Bag
                      ? "</rdf:Bag>\n"
                      : "</rdf:Seq>\n");
        w->append(kIndent4);
        w->append(kIndent1);
        w->append("</");
        w->append(child_prefix);
        w->append(":");
        w->append(child_name);
        w->append(">\n");
        return true;
    }

    static bool emit_portable_structured_nested_child_group(
        SpanWriter* w, std::string_view prefix, std::string_view name,
        const ByteArena& arena,
        std::span<const PortableStructuredNestedProperty> items,
        std::span<const PortableStructuredNestedLangAltProperty> lang_alt_items,
        std::span<const PortableStructuredNestedIndexedProperty>
            indexed_items) noexcept
    {
        if (!w || prefix.empty() || name.empty()
            || (items.empty() && lang_alt_items.empty()
                && indexed_items.empty())) {
            return false;
        }
        std::string_view child_prefix;
        std::string_view child_name;
        if (!resolve_qualified_xmp_property_name(prefix, name, &child_prefix,
                                                 &child_name)) {
            return false;
        }

        uint32_t valid = 0U;
        for (size_t i = 0; i < items.size(); ++i) {
            if (!items[i].value || items[i].grandchild.empty()) {
                continue;
            }
            if (portable_scalar_like_value_supported(arena, *items[i].value)) {
                valid += 1U;
            }
        }
        for (size_t i = 0; i < lang_alt_items.size(); ++i) {
            if (!lang_alt_items[i].value
                || !xmp_lang_value_is_safe(lang_alt_items[i].lang)) {
                continue;
            }
            if (portable_scalar_like_value_supported(arena,
                                                     *lang_alt_items[i].value)) {
                valid += 1U;
            }
        }
        for (size_t i = 0; i < indexed_items.size(); ++i) {
            if (!indexed_items[i].value) {
                continue;
            }
            if (portable_scalar_like_value_supported(arena,
                                                     *indexed_items[i].value)) {
                valid += 1U;
            }
        }
        if (valid == 0U) {
            return false;
        }

        w->append(kIndent4);
        w->append("<");
        w->append(child_prefix);
        w->append(":");
        w->append(child_name);
        w->append(" rdf:parseType=\"Resource\">\n");

        size_t scalar_i   = 0U;
        size_t lang_alt_i = 0U;
        size_t indexed_i  = 0U;
        while (scalar_i < items.size() || lang_alt_i < lang_alt_items.size()
               || indexed_i < indexed_items.size()) {
            uint32_t scalar_order = UINT32_MAX;
            uint32_t lang_order   = UINT32_MAX;
            uint32_t idx_order    = UINT32_MAX;
            if (scalar_i < items.size()) {
                scalar_order = items[scalar_i].order;
            }
            if (lang_alt_i < lang_alt_items.size()) {
                lang_order = lang_alt_items[lang_alt_i].order;
            }
            if (indexed_i < indexed_items.size()) {
                idx_order = indexed_items[indexed_i].order;
            }

            if (scalar_order <= lang_order && scalar_order <= idx_order) {
                if (items[scalar_i].value && items[scalar_i].grandchild.size()
                    && portable_scalar_like_value_supported(
                        arena, *items[scalar_i].value)) {
                    std::string_view grandchild_prefix;
                    std::string_view grandchild_name;
                    if (!resolve_qualified_xmp_property_name(
                            prefix, items[scalar_i].grandchild,
                            &grandchild_prefix, &grandchild_name)) {
                        scalar_i += 1U;
                        continue;
                    }
                    w->append(kIndent4);
                    w->append(kIndent1);
                    w->append("<");
                    w->append(grandchild_prefix);
                    w->append(":");
                    w->append(grandchild_name);
                    w->append(">");
                    (void)emit_portable_value_inline(arena,
                                                     *items[scalar_i].value, w);
                    w->append("</");
                    w->append(grandchild_prefix);
                    w->append(":");
                    w->append(grandchild_name);
                    w->append(">\n");
                    w->record_projection(items[scalar_i].order,
                                         detail::ProjectionOutcome::Emitted);
                }
                scalar_i += 1U;
                continue;
            }

            if (lang_order <= idx_order) {
                size_t lang_alt_j = lang_alt_i + 1U;
                while (lang_alt_j < lang_alt_items.size()
                       && lang_alt_items[lang_alt_j].grandchild
                              == lang_alt_items[lang_alt_i].grandchild) {
                    lang_alt_j += 1U;
                }
                (void)emit_portable_structured_nested_lang_alt_child_group(
                    w, prefix, lang_alt_items[lang_alt_i].grandchild, arena,
                    std::span<const PortableStructuredNestedLangAltProperty>(
                        lang_alt_items.data() + lang_alt_i,
                        lang_alt_j - lang_alt_i));
                lang_alt_i = lang_alt_j;
                continue;
            }

            size_t indexed_j = indexed_i + 1U;
            while (indexed_j < indexed_items.size()
                   && indexed_items[indexed_j].grandchild
                          == indexed_items[indexed_i].grandchild
                   && indexed_items[indexed_j].container
                          == indexed_items[indexed_i].container) {
                indexed_j += 1U;
            }
            (void)emit_portable_structured_nested_indexed_child_group(
                w, prefix, indexed_items[indexed_i].grandchild, arena,
                std::span<const PortableStructuredNestedIndexedProperty>(
                    indexed_items.data() + indexed_i, indexed_j - indexed_i));
            indexed_i = indexed_j;
        }

        w->append(kIndent4);
        w->append("</");
        w->append(child_prefix);
        w->append(":");
        w->append(child_name);
        w->append(">\n");
        return true;
    }

    static bool emit_portable_indexed_structured_indexed_child_group(
        SpanWriter* w, std::string_view prefix, std::string_view child_prefix,
        std::string_view name, const ByteArena& arena,
        std::span<const PortableIndexedStructuredIndexedProperty> items) noexcept
    {
        (void)prefix;
        if (!w || prefix.empty() || child_prefix.empty() || name.empty()
            || items.empty()) {
            return false;
        }

        uint32_t valid = 0U;
        for (size_t i = 0; i < items.size(); ++i) {
            if (!items[i].value) {
                continue;
            }
            if (portable_scalar_like_value_supported(arena, *items[i].value)) {
                valid += 1U;
            }
        }
        if (valid == 0U) {
            return false;
        }

        w->append(kIndent4);
        w->append(kIndent2);
        w->append("<");
        w->append(child_prefix);
        w->append(":");
        w->append(name);
        w->append(">\n");
        w->append(kIndent4);
        w->append(kIndent3);
        w->append(items[0].container == PortableIndexedProperty::Container::Bag
                      ? "<rdf:Bag>\n"
                      : "<rdf:Seq>\n");

        for (size_t i = 0; i < items.size(); ++i) {
            if (!items[i].value
                || !portable_scalar_like_value_supported(arena,
                                                         *items[i].value)) {
                continue;
            }
            w->append(kIndent4);
            w->append(kIndent4);
            w->append("<rdf:li>");
            (void)emit_portable_value_inline(arena, *items[i].value, w);
            w->append("</rdf:li>\n");
            w->record_projection(items[i].order,
                                 detail::ProjectionOutcome::Emitted);
        }

        w->append(kIndent4);
        w->append(kIndent3);
        w->append(items[0].container == PortableIndexedProperty::Container::Bag
                      ? "</rdf:Bag>\n"
                      : "</rdf:Seq>\n");
        w->append(kIndent4);
        w->append(kIndent2);
        w->append("</");
        w->append(child_prefix);
        w->append(":");
        w->append(name);
        w->append(">\n");
        return true;
    }

    static bool emit_portable_indexed_structured_nested_lang_alt_child_group(
        SpanWriter* w, std::string_view prefix, std::string_view name,
        const ByteArena& arena,
        std::span<const PortableIndexedStructuredNestedLangAltProperty>
            items) noexcept
    {
        if (!w || prefix.empty() || name.empty() || items.empty()) {
            return false;
        }
        std::string_view child_prefix;
        std::string_view child_name;
        if (!resolve_qualified_xmp_property_name(prefix, name, &child_prefix,
                                                 &child_name)) {
            return false;
        }

        uint32_t valid = 0U;
        for (size_t i = 0; i < items.size(); ++i) {
            if (!items[i].value || !xmp_lang_value_is_safe(items[i].lang)) {
                continue;
            }
            if (portable_scalar_like_value_supported(arena, *items[i].value)) {
                valid += 1U;
            }
        }
        if (valid == 0U) {
            return false;
        }

        w->append(kIndent4);
        w->append(kIndent2);
        w->append("<");
        w->append(child_prefix);
        w->append(":");
        w->append(child_name);
        w->append(">\n");
        w->append(kIndent4);
        w->append(kIndent3);
        w->append("<rdf:Alt>\n");

        for (size_t i = 0; i < items.size(); ++i) {
            if (!items[i].value || !xmp_lang_value_is_safe(items[i].lang)
                || !portable_scalar_like_value_supported(arena,
                                                         *items[i].value)) {
                continue;
            }
            w->append(kIndent4);
            w->append(kIndent4);
            w->append("<rdf:li xml:lang=\"");
            w->append(items[i].lang);
            w->append("\">");
            (void)emit_portable_value_inline(arena, *items[i].value, w);
            w->append("</rdf:li>\n");
            w->record_projection(items[i].order,
                                 detail::ProjectionOutcome::Emitted);
        }

        w->append(kIndent4);
        w->append(kIndent3);
        w->append("</rdf:Alt>\n");
        w->append(kIndent4);
        w->append(kIndent2);
        w->append("</");
        w->append(child_prefix);
        w->append(":");
        w->append(child_name);
        w->append(">\n");
        return true;
    }

    static bool emit_portable_indexed_structured_nested_indexed_child_group(
        SpanWriter* w, std::string_view prefix, std::string_view name,
        const ByteArena& arena,
        std::span<const PortableIndexedStructuredNestedIndexedProperty>
            items) noexcept
    {
        if (!w || prefix.empty() || name.empty() || items.empty()) {
            return false;
        }
        std::string_view child_prefix;
        std::string_view child_name;
        if (!resolve_qualified_xmp_property_name(prefix, name, &child_prefix,
                                                 &child_name)) {
            return false;
        }

        uint32_t valid = 0U;
        for (size_t i = 0; i < items.size(); ++i) {
            if (!items[i].value) {
                continue;
            }
            if (portable_scalar_like_value_supported(arena, *items[i].value)) {
                valid += 1U;
            }
        }
        if (valid == 0U) {
            return false;
        }

        w->append(kIndent4);
        w->append(kIndent2);
        w->append("<");
        w->append(child_prefix);
        w->append(":");
        w->append(child_name);
        w->append(">\n");
        w->append(kIndent4);
        w->append(kIndent3);
        w->append(items[0].container == PortableIndexedProperty::Container::Bag
                      ? "<rdf:Bag>\n"
                      : "<rdf:Seq>\n");

        for (size_t i = 0; i < items.size(); ++i) {
            if (!items[i].value
                || !portable_scalar_like_value_supported(arena,
                                                         *items[i].value)) {
                continue;
            }
            w->append(kIndent4);
            w->append(kIndent4);
            w->append("<rdf:li>");
            (void)emit_portable_value_inline(arena, *items[i].value, w);
            w->append("</rdf:li>\n");
            w->record_projection(items[i].order,
                                 detail::ProjectionOutcome::Emitted);
        }

        w->append(kIndent4);
        w->append(kIndent3);
        w->append(items[0].container == PortableIndexedProperty::Container::Bag
                      ? "</rdf:Bag>\n"
                      : "</rdf:Seq>\n");
        w->append(kIndent4);
        w->append(kIndent2);
        w->append("</");
        w->append(child_prefix);
        w->append(":");
        w->append(child_name);
        w->append(">\n");
        return true;
    }

    static bool emit_portable_indexed_structured_nested_child_group(
        SpanWriter* w, std::string_view prefix, std::string_view name,
        const ByteArena& arena,
        std::span<const PortableIndexedStructuredNestedProperty> items,
        std::span<const PortableIndexedStructuredNestedLangAltProperty>
            lang_alt_items,
        std::span<const PortableIndexedStructuredNestedIndexedProperty>
            indexed_items,
        std::span<const PortableIndexedStructuredDeepNestedProperty>
            deep_nested_items) noexcept
    {
        if (!w || prefix.empty() || name.empty()
            || (items.empty() && lang_alt_items.empty() && indexed_items.empty()
                && deep_nested_items.empty())) {
            return false;
        }
        std::string_view child_prefix;
        std::string_view child_name;
        if (!resolve_qualified_xmp_property_name(prefix, name, &child_prefix,
                                                 &child_name)) {
            return false;
        }

        uint32_t valid = 0U;
        for (size_t i = 0; i < items.size(); ++i) {
            if (!items[i].value || items[i].grandchild.empty()) {
                continue;
            }
            if (portable_scalar_like_value_supported(arena, *items[i].value)) {
                valid += 1U;
            }
        }
        for (size_t i = 0; i < lang_alt_items.size(); ++i) {
            if (!lang_alt_items[i].value
                || !xmp_lang_value_is_safe(lang_alt_items[i].lang)) {
                continue;
            }
            if (portable_scalar_like_value_supported(arena,
                                                     *lang_alt_items[i].value)) {
                valid += 1U;
            }
        }
        for (size_t i = 0; i < indexed_items.size(); ++i) {
            if (!indexed_items[i].value) {
                continue;
            }
            if (portable_scalar_like_value_supported(arena,
                                                     *indexed_items[i].value)) {
                valid += 1U;
            }
        }
        for (size_t i = 0; i < deep_nested_items.size(); ++i) {
            if (!deep_nested_items[i].value
                || deep_nested_items[i].leaf.empty()) {
                continue;
            }
            if (portable_scalar_like_value_supported(
                    arena, *deep_nested_items[i].value)) {
                valid += 1U;
            }
        }
        if (valid == 0U) {
            return false;
        }

        w->append(kIndent4);
        w->append(kIndent2);
        w->append("<");
        w->append(child_prefix);
        w->append(":");
        w->append(child_name);
        w->append(" rdf:parseType=\"Resource\">\n");

        size_t scalar_i      = 0U;
        size_t lang_alt_i    = 0U;
        size_t indexed_i     = 0U;
        size_t deep_nested_i = 0U;
        while (scalar_i < items.size() || lang_alt_i < lang_alt_items.size()
               || indexed_i < indexed_items.size()
               || deep_nested_i < deep_nested_items.size()) {
            uint32_t scalar_order      = UINT32_MAX;
            uint32_t lang_order        = UINT32_MAX;
            uint32_t idx_order         = UINT32_MAX;
            uint32_t deep_nested_order = UINT32_MAX;
            if (scalar_i < items.size()) {
                scalar_order = items[scalar_i].order;
            }
            if (lang_alt_i < lang_alt_items.size()) {
                lang_order = lang_alt_items[lang_alt_i].order;
            }
            if (indexed_i < indexed_items.size()) {
                idx_order = indexed_items[indexed_i].order;
            }
            if (deep_nested_i < deep_nested_items.size()) {
                deep_nested_order = deep_nested_items[deep_nested_i].order;
            }

            if (scalar_order <= lang_order && scalar_order <= idx_order
                && scalar_order <= deep_nested_order) {
                if (items[scalar_i].value && items[scalar_i].grandchild.size()
                    && portable_scalar_like_value_supported(
                        arena, *items[scalar_i].value)) {
                    std::string_view grandchild_prefix;
                    std::string_view grandchild_name;
                    if (!resolve_qualified_xmp_property_name(
                            prefix, items[scalar_i].grandchild,
                            &grandchild_prefix, &grandchild_name)) {
                        scalar_i += 1U;
                        continue;
                    }
                    w->append(kIndent4);
                    w->append(kIndent3);
                    w->append("<");
                    w->append(grandchild_prefix);
                    w->append(":");
                    w->append(grandchild_name);
                    w->append(">");
                    (void)emit_portable_value_inline(arena,
                                                     *items[scalar_i].value, w);
                    w->append("</");
                    w->append(grandchild_prefix);
                    w->append(":");
                    w->append(grandchild_name);
                    w->append(">\n");
                    w->record_projection(items[scalar_i].order,
                                         detail::ProjectionOutcome::Emitted);
                }
                scalar_i += 1U;
                continue;
            }

            if (lang_order <= idx_order && lang_order <= deep_nested_order) {
                size_t lang_alt_j = lang_alt_i + 1U;
                while (lang_alt_j < lang_alt_items.size()
                       && lang_alt_items[lang_alt_j].grandchild
                              == lang_alt_items[lang_alt_i].grandchild) {
                    lang_alt_j += 1U;
                }
                (void)emit_portable_indexed_structured_nested_lang_alt_child_group(
                    w, prefix, lang_alt_items[lang_alt_i].grandchild, arena,
                    std::span<
                        const PortableIndexedStructuredNestedLangAltProperty>(
                        lang_alt_items.data() + lang_alt_i,
                        lang_alt_j - lang_alt_i));
                lang_alt_i = lang_alt_j;
                continue;
            }

            if (deep_nested_order <= idx_order) {
                size_t deep_nested_j = deep_nested_i + 1U;
                while (
                    deep_nested_j < deep_nested_items.size()
                    && deep_nested_items[deep_nested_j].grandchild_prefix
                           == deep_nested_items[deep_nested_i].grandchild_prefix
                    && deep_nested_items[deep_nested_j].grandchild
                           == deep_nested_items[deep_nested_i].grandchild) {
                    deep_nested_j += 1U;
                }

                const std::string_view grandchild_prefix
                    = deep_nested_items[deep_nested_i].grandchild_prefix.empty()
                          ? prefix
                          : deep_nested_items[deep_nested_i].grandchild_prefix;
                const std::string_view grandchild_name
                    = deep_nested_items[deep_nested_i].grandchild;

                w->append(kIndent4);
                w->append(kIndent2);
                w->append("<");
                w->append(grandchild_prefix);
                w->append(":");
                w->append(grandchild_name);
                w->append(" rdf:parseType=\"Resource\">\n");

                for (size_t emit_i = deep_nested_i; emit_i < deep_nested_j;
                     ++emit_i) {
                    if (!deep_nested_items[emit_i].value
                        || deep_nested_items[emit_i].leaf.empty()
                        || !portable_scalar_like_value_supported(
                            arena, *deep_nested_items[emit_i].value)) {
                        continue;
                    }

                    const std::string_view leaf_prefix
                        = deep_nested_items[emit_i].leaf_prefix.empty()
                              ? prefix
                              : deep_nested_items[emit_i].leaf_prefix;
                    const std::string_view leaf_name
                        = deep_nested_items[emit_i].leaf;
                    w->append(kIndent4);
                    w->append(kIndent3);
                    w->append("<");
                    w->append(leaf_prefix);
                    w->append(":");
                    w->append(leaf_name);
                    w->append(">");
                    (void)emit_portable_value_inline(
                        arena, *deep_nested_items[emit_i].value, w);
                    w->append("</");
                    w->append(leaf_prefix);
                    w->append(":");
                    w->append(leaf_name);
                    w->append(">\n");
                    w->record_projection(deep_nested_items[emit_i].order,
                                         detail::ProjectionOutcome::Emitted);
                }

                w->append(kIndent4);
                w->append(kIndent2);
                w->append("</");
                w->append(grandchild_prefix);
                w->append(":");
                w->append(grandchild_name);
                w->append(">\n");
                deep_nested_i = deep_nested_j;
                continue;
            }

            size_t indexed_j = indexed_i + 1U;
            while (indexed_j < indexed_items.size()
                   && indexed_items[indexed_j].grandchild
                          == indexed_items[indexed_i].grandchild
                   && indexed_items[indexed_j].container
                          == indexed_items[indexed_i].container) {
                indexed_j += 1U;
            }
            (void)emit_portable_indexed_structured_nested_indexed_child_group(
                w, prefix, indexed_items[indexed_i].grandchild, arena,
                std::span<const PortableIndexedStructuredNestedIndexedProperty>(
                    indexed_items.data() + indexed_i, indexed_j - indexed_i));
            indexed_i = indexed_j;
        }

        w->append(kIndent4);
        w->append(kIndent2);
        w->append("</");
        w->append(child_prefix);
        w->append(":");
        w->append(child_name);
        w->append(">\n");
        return true;
    }

    static bool emit_portable_indexed_structured_indexed_nested_child_group(
        SpanWriter* w, std::string_view child_prefix,
        std::string_view child_name, const ByteArena& arena,
        std::span<const PortableIndexedStructuredIndexedNestedProperty>
            items) noexcept
    {
        if (!w || child_prefix.empty() || child_name.empty() || items.empty()) {
            return false;
        }

        uint32_t valid = 0U;
        for (size_t i = 0; i < items.size(); ++i) {
            if (!items[i].value || items[i].grandchild.empty()) {
                continue;
            }
            if (portable_scalar_like_value_supported(arena, *items[i].value)) {
                valid += 1U;
            }
        }
        if (valid == 0U) {
            return false;
        }

        w->append(kIndent4);
        w->append(kIndent2);
        w->append("<");
        w->append(child_prefix);
        w->append(":");
        w->append(child_name);
        w->append(">\n");
        w->append(kIndent4);
        w->append(kIndent3);
        w->append(items[0].child_container
                          == PortableIndexedProperty::Container::Bag
                      ? "<rdf:Bag>\n"
                      : "<rdf:Seq>\n");

        size_t i = 0U;
        while (i < items.size()) {
            const uint32_t child_index = items[i].child_index;
            size_t i_next              = i;
            while (i_next < items.size()
                   && items[i_next].child_index == child_index) {
                i_next += 1U;
            }

            bool item_valid = false;
            for (size_t probe = i; probe < i_next; ++probe) {
                if (!items[probe].value || items[probe].grandchild.empty()) {
                    continue;
                }
                if (portable_scalar_like_value_supported(arena,
                                                         *items[probe].value)) {
                    item_valid = true;
                    break;
                }
            }
            if (item_valid) {
                w->append(kIndent4);
                w->append(kIndent4);
                w->append("<rdf:li rdf:parseType=\"Resource\">\n");
                for (size_t emit_i = i; emit_i < i_next; ++emit_i) {
                    if (!items[emit_i].value
                        || !portable_scalar_like_value_supported(
                            arena, *items[emit_i].value)) {
                        continue;
                    }
                    std::string_view grandchild_prefix;
                    std::string_view grandchild_name;
                    if (!resolve_qualified_xmp_property_name(
                            items[emit_i].prefix, items[emit_i].grandchild,
                            &grandchild_prefix, &grandchild_name)) {
                        continue;
                    }
                    w->append(kIndent4);
                    w->append(kIndent4);
                    w->append(kIndent1);
                    w->append("<");
                    w->append(grandchild_prefix);
                    w->append(":");
                    w->append(grandchild_name);
                    w->append(">");
                    (void)emit_portable_value_inline(arena,
                                                     *items[emit_i].value, w);
                    w->append("</");
                    w->append(grandchild_prefix);
                    w->append(":");
                    w->append(grandchild_name);
                    w->append(">\n");
                    w->record_projection(items[emit_i].order,
                                         detail::ProjectionOutcome::Emitted);
                }
                w->append(kIndent4);
                w->append(kIndent4);
                w->append("</rdf:li>\n");
            }
            i = i_next;
        }

        w->append(kIndent4);
        w->append(kIndent3);
        w->append(items[0].child_container
                          == PortableIndexedProperty::Container::Bag
                      ? "</rdf:Bag>\n"
                      : "</rdf:Seq>\n");
        w->append(kIndent4);
        w->append(kIndent2);
        w->append("</");
        w->append(child_prefix);
        w->append(":");
        w->append(child_name);
        w->append(">\n");
        return true;
    }

    static bool emit_portable_structured_property_group(
        SpanWriter* w, std::string_view prefix, std::string_view name,
        const ByteArena& arena,
        std::span<const PortableStructuredProperty> items,
        std::span<const PortableStructuredLangAltProperty> lang_alt_items,
        std::span<const PortableStructuredIndexedProperty> indexed_items,
        std::span<const PortableStructuredNestedProperty> nested_items,
        std::span<const PortableStructuredNestedLangAltProperty>
            nested_lang_alt_items,
        std::span<const PortableStructuredNestedIndexedProperty>
            nested_indexed_items) noexcept
    {
        if (!w || prefix.empty() || name.empty()
            || (items.empty() && lang_alt_items.empty() && indexed_items.empty()
                && nested_items.empty() && nested_lang_alt_items.empty()
                && nested_indexed_items.empty())) {
            return false;
        }

        uint32_t valid = 0U;
        for (size_t i = 0; i < items.size(); ++i) {
            if (!items[i].value || items[i].child.empty()) {
                continue;
            }
            if (portable_scalar_like_value_supported(arena, *items[i].value)) {
                valid += 1U;
            }
        }
        for (size_t i = 0; i < lang_alt_items.size(); ++i) {
            if (!lang_alt_items[i].value
                || !xmp_lang_value_is_safe(lang_alt_items[i].lang)) {
                continue;
            }
            if (portable_scalar_like_value_supported(arena,
                                                     *lang_alt_items[i].value)) {
                valid += 1U;
            }
        }
        for (size_t i = 0; i < indexed_items.size(); ++i) {
            if (!indexed_items[i].value) {
                continue;
            }
            if (portable_scalar_like_value_supported(arena,
                                                     *indexed_items[i].value)) {
                valid += 1U;
            }
        }
        for (size_t i = 0; i < nested_items.size(); ++i) {
            if (!nested_items[i].value || nested_items[i].grandchild.empty()) {
                continue;
            }
            if (portable_scalar_like_value_supported(arena,
                                                     *nested_items[i].value)) {
                valid += 1U;
            }
        }
        for (size_t i = 0; i < nested_lang_alt_items.size(); ++i) {
            if (!nested_lang_alt_items[i].value
                || !nested_lang_alt_items[i].grandchild.size()
                || !xmp_lang_value_is_safe(nested_lang_alt_items[i].lang)) {
                continue;
            }
            if (portable_scalar_like_value_supported(
                    arena, *nested_lang_alt_items[i].value)) {
                valid += 1U;
            }
        }
        for (size_t i = 0; i < nested_indexed_items.size(); ++i) {
            if (!nested_indexed_items[i].value
                || !nested_indexed_items[i].grandchild.size()) {
                continue;
            }
            if (portable_scalar_like_value_supported(
                    arena, *nested_indexed_items[i].value)) {
                valid += 1U;
            }
        }
        if (valid == 0U) {
            return false;
        }

        w->append(kIndent3);
        w->append("<");
        w->append(prefix);
        w->append(":");
        w->append(name);
        w->append(" rdf:parseType=\"Resource\">\n");

        size_t scalar_i          = 0U;
        size_t lang_alt_i        = 0U;
        size_t indexed_i         = 0U;
        size_t nested_i          = 0U;
        size_t nested_lang_alt_i = 0U;
        size_t nested_indexed_i  = 0U;
        while (scalar_i < items.size() || lang_alt_i < lang_alt_items.size()
               || indexed_i < indexed_items.size()
               || nested_i < nested_items.size()
               || nested_lang_alt_i < nested_lang_alt_items.size()
               || nested_indexed_i < nested_indexed_items.size()) {
            uint32_t scalar_order      = UINT32_MAX;
            uint32_t lang_order        = UINT32_MAX;
            uint32_t idx_order         = UINT32_MAX;
            uint32_t nested_order      = UINT32_MAX;
            uint32_t nested_lang_order = UINT32_MAX;
            uint32_t nested_idx_order  = UINT32_MAX;
            if (scalar_i < items.size()) {
                scalar_order = items[scalar_i].order;
            }
            if (lang_alt_i < lang_alt_items.size()) {
                lang_order = lang_alt_items[lang_alt_i].order;
            }
            if (indexed_i < indexed_items.size()) {
                idx_order = indexed_items[indexed_i].order;
            }
            if (nested_i < nested_items.size()) {
                nested_order = nested_items[nested_i].order;
            }
            if (nested_lang_alt_i < nested_lang_alt_items.size()) {
                nested_lang_order
                    = nested_lang_alt_items[nested_lang_alt_i].order;
            }
            if (nested_indexed_i < nested_indexed_items.size()) {
                nested_idx_order = nested_indexed_items[nested_indexed_i].order;
            }

            if (scalar_order <= lang_order && scalar_order <= idx_order
                && scalar_order <= nested_order
                && scalar_order <= nested_lang_order
                && scalar_order <= nested_idx_order) {
                if (items[scalar_i].value && !items[scalar_i].child.empty()
                    && portable_scalar_like_value_supported(
                        arena, *items[scalar_i].value)) {
                    const std::string_view child_prefix
                        = items[scalar_i].child_prefix.empty()
                              ? prefix
                              : items[scalar_i].child_prefix;
                    w->append(kIndent4);
                    w->append("<");
                    w->append(child_prefix);
                    w->append(":");
                    w->append(items[scalar_i].child);
                    w->append(">");
                    (void)emit_portable_value_inline(arena,
                                                     *items[scalar_i].value, w);
                    w->append("</");
                    w->append(child_prefix);
                    w->append(":");
                    w->append(items[scalar_i].child);
                    w->append(">\n");
                    w->record_projection(items[scalar_i].order,
                                         detail::ProjectionOutcome::Emitted);
                }
                scalar_i += 1U;
                continue;
            }

            if (lang_order <= idx_order && lang_order <= nested_order
                && lang_order <= nested_lang_order
                && lang_order <= nested_idx_order) {
                size_t lang_alt_j = lang_alt_i + 1U;
                while (lang_alt_j < lang_alt_items.size()
                       && lang_alt_items[lang_alt_j].child_prefix
                              == lang_alt_items[lang_alt_i].child_prefix
                       && lang_alt_items[lang_alt_j].child
                              == lang_alt_items[lang_alt_i].child) {
                    lang_alt_j += 1U;
                }
                (void)emit_portable_structured_lang_alt_child_group(
                    w, prefix,
                    lang_alt_items[lang_alt_i].child_prefix.empty()
                        ? prefix
                        : lang_alt_items[lang_alt_i].child_prefix,
                    lang_alt_items[lang_alt_i].child, arena,
                    std::span<const PortableStructuredLangAltProperty>(
                        lang_alt_items.data() + lang_alt_i,
                        lang_alt_j - lang_alt_i));
                lang_alt_i = lang_alt_j;
                continue;
            }

            uint32_t nested_child_order = nested_order;
            std::string_view nested_child;
            if (nested_i < nested_items.size()) {
                nested_child = nested_items[nested_i].child;
            }
            if (nested_lang_order < nested_child_order) {
                nested_child_order = nested_lang_order;
                nested_child = nested_lang_alt_items[nested_lang_alt_i].child;
            }
            if (nested_idx_order < nested_child_order) {
                nested_child_order = nested_idx_order;
                nested_child = nested_indexed_items[nested_indexed_i].child;
            }
            if (nested_child_order <= idx_order) {
                size_t nested_j = nested_i;
                while (nested_j < nested_items.size()
                       && nested_items[nested_j].child == nested_child)
                    nested_j += 1U;

                size_t nested_lang_alt_j = nested_lang_alt_i;
                while (nested_lang_alt_j < nested_lang_alt_items.size()
                       && nested_lang_alt_items[nested_lang_alt_j].child
                              == nested_child)
                    nested_lang_alt_j += 1U;

                size_t nested_indexed_j = nested_indexed_i;
                while (nested_indexed_j < nested_indexed_items.size()
                       && nested_indexed_items[nested_indexed_j].child
                              == nested_child)
                    nested_indexed_j += 1U;

                (void)emit_portable_structured_nested_child_group(
                    w, prefix, nested_child, arena,
                    nested_items.subspan(nested_i, nested_j - nested_i),
                    nested_lang_alt_items.subspan(nested_lang_alt_i,
                                                  nested_lang_alt_j
                                                      - nested_lang_alt_i),
                    nested_indexed_items.subspan(nested_indexed_i,
                                                 nested_indexed_j
                                                     - nested_indexed_i));
                nested_i          = nested_j;
                nested_lang_alt_i = nested_lang_alt_j;
                nested_indexed_i  = nested_indexed_j;
                continue;
            }

            size_t indexed_j = indexed_i + 1U;
            while (indexed_j < indexed_items.size()
                   && indexed_items[indexed_j].child_prefix
                          == indexed_items[indexed_i].child_prefix
                   && indexed_items[indexed_j].child
                          == indexed_items[indexed_i].child
                   && indexed_items[indexed_j].container
                          == indexed_items[indexed_i].container) {
                indexed_j += 1U;
            }
            (void)emit_portable_structured_indexed_child_group(
                w, prefix,
                indexed_items[indexed_i].child_prefix.empty()
                    ? prefix
                    : indexed_items[indexed_i].child_prefix,
                indexed_items[indexed_i].child, arena,
                std::span<const PortableStructuredIndexedProperty>(
                    indexed_items.data() + indexed_i, indexed_j - indexed_i));
            indexed_i = indexed_j;
        }

        w->append(kIndent3);
        w->append("</");
        w->append(prefix);
        w->append(":");
        w->append(name);
        w->append(">\n");
        return true;
    }

    // The collector visits entries in source order but separates scalars,
    // language alternatives and indexed values. Rank each resource across
    // the three streams, and each array within its own stream. Preserve the
    // original leaf order for projection reports and for array members.
    using PortableNestedOrders
        = std::unordered_map<PortableStructuredNestedClaimKey, uint32_t,
                             PortableStructuredNestedClaimKeyHash,
                             PortableStructuredNestedClaimKeyEq>;

    template<class Item>
    static void
    collect_nested_resource_order(const std::vector<Item>& items,
                                  PortableNestedOrders& orders) noexcept
    {
        for (const auto& item : items) {
            // A real leaf has a nonempty name. Reserve the empty name for
            // its parent, keeping fully qualified components distinct.
            const PortableStructuredNestedClaimKey key {
                item.prefix, item.base, item.child, {}
            };
            const auto it = orders.try_emplace(key, item.order).first;
            if (item.order < it->second)
                it->second = item.order;
        }
    }

    template<class Item>
    static void assign_nested_array_order(std::vector<Item>& items,
                                          PortableNestedOrders& orders) noexcept
    {
        for (auto& item : items) {
            const PortableStructuredNestedClaimKey parent {
                item.prefix, item.base, item.child, {}
            };
            item.child_order = orders.find(parent)->second;
            const PortableStructuredNestedClaimKey array {
                item.prefix, item.base, item.child, item.grandchild
            };
            item.array_order
                = orders.try_emplace(array, item.order).first->second;
        }
    }

    static void emit_portable_structured_groups(
        SpanWriter* w, const ByteArena& arena,
        std::vector<PortableStructuredProperty>* structured,
        std::vector<PortableStructuredLangAltProperty>* structured_lang_alt,
        std::vector<PortableStructuredIndexedProperty>* structured_indexed,
        std::vector<PortableStructuredNestedProperty>* structured_nested,
        std::vector<PortableStructuredNestedLangAltProperty>*
            structured_nested_lang_alt,
        std::vector<PortableStructuredNestedIndexedProperty>*
            structured_nested_indexed,
        uint32_t max_entries, uint32_t* emitted) noexcept
    {
        if (!w || !structured || !structured_lang_alt || !structured_indexed
            || !structured_nested || !structured_nested_lang_alt
            || !structured_nested_indexed || !emitted || w->limit_hit
            || (structured->empty() && structured_lang_alt->empty()
                && structured_indexed->empty() && structured_nested->empty()
                && structured_nested_lang_alt->empty()
                && structured_nested_indexed->empty())) {
            return;
        }

        if (!structured_nested->empty() || !structured_nested_lang_alt->empty()
            || !structured_nested_indexed->empty()) {
            PortableNestedOrders orders;
            collect_nested_resource_order(*structured_nested, orders);
            collect_nested_resource_order(*structured_nested_lang_alt, orders);
            collect_nested_resource_order(*structured_nested_indexed, orders);
            for (auto& item : *structured_nested) {
                const PortableStructuredNestedClaimKey parent {
                    item.prefix, item.base, item.child, {}
                };
                item.child_order = orders.find(parent)->second;
            }
            assign_nested_array_order(*structured_nested_lang_alt, orders);
            assign_nested_array_order(*structured_nested_indexed, orders);
        }

        std::stable_sort(structured->begin(), structured->end(),
                         portable_structured_property_less);
        std::stable_sort(structured_lang_alt->begin(),
                         structured_lang_alt->end(),
                         portable_structured_lang_alt_property_less);
        std::stable_sort(structured_indexed->begin(), structured_indexed->end(),
                         portable_structured_indexed_property_less);
        std::stable_sort(structured_nested->begin(), structured_nested->end(),
                         portable_structured_nested_property_less);
        std::stable_sort(structured_nested_lang_alt->begin(),
                         structured_nested_lang_alt->end(),
                         portable_structured_nested_lang_alt_property_less);
        std::stable_sort(structured_nested_indexed->begin(),
                         structured_nested_indexed->end(),
                         portable_structured_nested_indexed_property_less);

        size_t i = 0U;
        size_t j = 0U;
        size_t k = 0U;
        size_t m = 0U;
        size_t n = 0U;
        size_t p = 0U;
        while (i < structured->size() || j < structured_lang_alt->size()
               || k < structured_indexed->size()
               || m < structured_nested->size()
               || n < structured_nested_lang_alt->size()
               || p < structured_nested_indexed->size()) {
            if (max_entries != 0U && *emitted >= max_entries) {
                w->limit_hit = true;
                break;
            }

            std::string_view group_prefix;
            std::string_view group_base;
            bool have_group = false;
            if (i < structured->size()) {
                group_prefix = (*structured)[i].prefix;
                group_base   = (*structured)[i].base;
                have_group   = true;
            }
            if (j < structured_lang_alt->size()) {
                const PortableStructuredLangAltProperty& alt
                    = (*structured_lang_alt)[j];
                if (!have_group || alt.prefix < group_prefix
                    || (alt.prefix == group_prefix && alt.base < group_base)) {
                    group_prefix = alt.prefix;
                    group_base   = alt.base;
                    have_group   = true;
                }
            }
            if (k < structured_indexed->size()) {
                const PortableStructuredIndexedProperty& idx
                    = (*structured_indexed)[k];
                if (!have_group || idx.prefix < group_prefix
                    || (idx.prefix == group_prefix && idx.base < group_base)) {
                    group_prefix = idx.prefix;
                    group_base   = idx.base;
                    have_group   = true;
                }
            }
            if (m < structured_nested->size()) {
                const PortableStructuredNestedProperty& nested
                    = (*structured_nested)[m];
                if (!have_group || nested.prefix < group_prefix
                    || (nested.prefix == group_prefix
                        && nested.base < group_base)) {
                    group_prefix = nested.prefix;
                    group_base   = nested.base;
                    have_group   = true;
                }
            }
            if (n < structured_nested_lang_alt->size()) {
                const PortableStructuredNestedLangAltProperty& nested_alt
                    = (*structured_nested_lang_alt)[n];
                if (!have_group || nested_alt.prefix < group_prefix
                    || (nested_alt.prefix == group_prefix
                        && nested_alt.base < group_base)) {
                    group_prefix = nested_alt.prefix;
                    group_base   = nested_alt.base;
                    have_group   = true;
                }
            }
            if (p < structured_nested_indexed->size()) {
                const PortableStructuredNestedIndexedProperty& nested_idx
                    = (*structured_nested_indexed)[p];
                if (!have_group || nested_idx.prefix < group_prefix
                    || (nested_idx.prefix == group_prefix
                        && nested_idx.base < group_base)) {
                    group_prefix = nested_idx.prefix;
                    group_base   = nested_idx.base;
                    have_group   = true;
                }
            }

            size_t i_next = i;
            while (i_next < structured->size()
                   && (*structured)[i_next].prefix == group_prefix
                   && (*structured)[i_next].base == group_base) {
                i_next += 1U;
            }
            size_t j_next = j;
            while (j_next < structured_lang_alt->size()
                   && (*structured_lang_alt)[j_next].prefix == group_prefix
                   && (*structured_lang_alt)[j_next].base == group_base) {
                j_next += 1U;
            }
            size_t k_next = k;
            while (k_next < structured_indexed->size()
                   && (*structured_indexed)[k_next].prefix == group_prefix
                   && (*structured_indexed)[k_next].base == group_base) {
                k_next += 1U;
            }
            size_t m_next = m;
            while (m_next < structured_nested->size()
                   && (*structured_nested)[m_next].prefix == group_prefix
                   && (*structured_nested)[m_next].base == group_base) {
                m_next += 1U;
            }
            size_t n_next = n;
            while (
                n_next < structured_nested_lang_alt->size()
                && (*structured_nested_lang_alt)[n_next].prefix == group_prefix
                && (*structured_nested_lang_alt)[n_next].base == group_base) {
                n_next += 1U;
            }
            size_t p_next = p;
            while (p_next < structured_nested_indexed->size()
                   && (*structured_nested_indexed)[p_next].prefix
                          == group_prefix
                   && (*structured_nested_indexed)[p_next].base == group_base) {
                p_next += 1U;
            }

            if (emit_portable_structured_property_group(
                    w, group_prefix, group_base, arena,
                    std::span<const PortableStructuredProperty>(
                        structured->data() + i, i_next - i),
                    std::span<const PortableStructuredLangAltProperty>(
                        structured_lang_alt->data() + j, j_next - j),
                    std::span<const PortableStructuredIndexedProperty>(
                        structured_indexed->data() + k, k_next - k),
                    std::span<const PortableStructuredNestedProperty>(
                        structured_nested->data() + m, m_next - m),
                    std::span<const PortableStructuredNestedLangAltProperty>(
                        structured_nested_lang_alt->data() + n, n_next - n),
                    std::span<const PortableStructuredNestedIndexedProperty>(
                        structured_nested_indexed->data() + p, p_next - p))) {
                *emitted += 1U;
            }

            i = i_next;
            j = j_next;
            k = k_next;
            m = m_next;
            n = n_next;
            p = p_next;
        }
    }

    static bool emit_portable_indexed_structured_property_group(
        SpanWriter* w, std::string_view prefix, std::string_view name,
        const ByteArena& arena,
        std::span<const PortableIndexedStructuredProperty> items,
        std::span<const PortableIndexedStructuredLangAltProperty> lang_alt_items,
        std::span<const PortableIndexedStructuredIndexedProperty> indexed_items,
        std::span<const PortableIndexedStructuredNestedProperty> nested_items,
        std::span<const PortableIndexedStructuredNestedLangAltProperty>
            nested_lang_alt_items,
        std::span<const PortableIndexedStructuredNestedIndexedProperty>
            nested_indexed_items,
        std::span<const PortableIndexedStructuredDeepNestedProperty>
            deep_nested_items,
        std::span<const PortableIndexedStructuredIndexedNestedProperty>
            indexed_nested_items) noexcept
    {
        if (!w || prefix.empty() || name.empty()
            || (items.empty() && lang_alt_items.empty() && indexed_items.empty()
                && nested_items.empty() && nested_lang_alt_items.empty()
                && nested_indexed_items.empty() && deep_nested_items.empty()
                && indexed_nested_items.empty())) {
            return false;
        }

        uint32_t valid = 0U;
        for (size_t i = 0; i < items.size(); ++i) {
            if (!items[i].value || items[i].child.empty()) {
                continue;
            }
            if (portable_scalar_like_value_supported(arena, *items[i].value)) {
                valid += 1U;
            }
        }
        for (size_t i = 0; i < lang_alt_items.size(); ++i) {
            if (!lang_alt_items[i].value
                || !xmp_lang_value_is_safe(lang_alt_items[i].lang)) {
                continue;
            }
            if (portable_scalar_like_value_supported(arena,
                                                     *lang_alt_items[i].value)) {
                valid += 1U;
            }
        }
        for (size_t i = 0; i < indexed_items.size(); ++i) {
            if (!indexed_items[i].value) {
                continue;
            }
            if (portable_scalar_like_value_supported(arena,
                                                     *indexed_items[i].value)) {
                valid += 1U;
            }
        }
        for (size_t i = 0; i < nested_items.size(); ++i) {
            if (!nested_items[i].value || nested_items[i].grandchild.empty()) {
                continue;
            }
            if (portable_scalar_like_value_supported(arena,
                                                     *nested_items[i].value)) {
                valid += 1U;
            }
        }
        for (size_t i = 0; i < nested_lang_alt_items.size(); ++i) {
            if (!nested_lang_alt_items[i].value
                || !nested_lang_alt_items[i].grandchild.size()
                || !xmp_lang_value_is_safe(nested_lang_alt_items[i].lang)) {
                continue;
            }
            if (portable_scalar_like_value_supported(
                    arena, *nested_lang_alt_items[i].value)) {
                valid += 1U;
            }
        }
        for (size_t i = 0; i < nested_indexed_items.size(); ++i) {
            if (!nested_indexed_items[i].value
                || !nested_indexed_items[i].grandchild.size()) {
                continue;
            }
            if (portable_scalar_like_value_supported(
                    arena, *nested_indexed_items[i].value)) {
                valid += 1U;
            }
        }
        for (size_t i = 0; i < indexed_nested_items.size(); ++i) {
            if (!indexed_nested_items[i].value
                || indexed_nested_items[i].child.empty()
                || !indexed_nested_items[i].grandchild.size()) {
                continue;
            }
            if (portable_scalar_like_value_supported(
                    arena, *indexed_nested_items[i].value)) {
                valid += 1U;
            }
        }
        for (size_t i = 0; i < deep_nested_items.size(); ++i) {
            if (!deep_nested_items[i].value
                || deep_nested_items[i].child.empty()
                || !deep_nested_items[i].grandchild.size()
                || !deep_nested_items[i].leaf.size()) {
                continue;
            }
            if (portable_scalar_like_value_supported(
                    arena, *deep_nested_items[i].value)) {
                valid += 1U;
            }
        }
        if (valid == 0U) {
            return false;
        }

        w->append(kIndent3);
        w->append("<");
        w->append(prefix);
        w->append(":");
        w->append(name);
        w->append(">\n");
        // The root and its list-valued children are independent. A bag of
        // artworks can start with an ordered list of creators or just a title.
        const auto container = portable_existing_xmp_indexed_container(prefix,
                                                                       name);

        w->append(kIndent4);
        w->append(container == PortableIndexedProperty::Container::Bag
                      ? "<rdf:Bag>\n"
                      : "<rdf:Seq>\n");

        size_t i = 0U;
        size_t j = 0U;
        size_t k = 0U;
        size_t m = 0U;
        size_t n = 0U;
        size_t p = 0U;
        size_t d = 0U;
        size_t q = 0U;
        while (i < items.size() || j < lang_alt_items.size()
               || k < indexed_items.size() || m < nested_items.size()
               || n < nested_lang_alt_items.size()
               || p < nested_indexed_items.size()
               || d < deep_nested_items.size()
               || q < indexed_nested_items.size()) {
            uint32_t item_index = 0U;
            if (i < items.size()) {
                item_index = items[i].item_index;
            }
            if (j < lang_alt_items.size()
                && (item_index == 0U
                    || lang_alt_items[j].item_index < item_index)) {
                item_index = lang_alt_items[j].item_index;
            }
            if (k < indexed_items.size()
                && (item_index == 0U
                    || indexed_items[k].item_index < item_index)) {
                item_index = indexed_items[k].item_index;
            }
            if (m < nested_items.size()
                && (item_index == 0U
                    || nested_items[m].item_index < item_index)) {
                item_index = nested_items[m].item_index;
            }
            if (n < nested_lang_alt_items.size()
                && (item_index == 0U
                    || nested_lang_alt_items[n].item_index < item_index)) {
                item_index = nested_lang_alt_items[n].item_index;
            }
            if (p < nested_indexed_items.size()
                && (item_index == 0U
                    || nested_indexed_items[p].item_index < item_index)) {
                item_index = nested_indexed_items[p].item_index;
            }
            if (d < deep_nested_items.size()
                && (item_index == 0U
                    || deep_nested_items[d].item_index < item_index)) {
                item_index = deep_nested_items[d].item_index;
            }
            if (q < indexed_nested_items.size()
                && (item_index == 0U
                    || indexed_nested_items[q].item_index < item_index)) {
                item_index = indexed_nested_items[q].item_index;
            }

            size_t i_next = i;
            while (i_next < items.size()
                   && items[i_next].item_index == item_index) {
                i_next += 1U;
            }
            size_t j_next = j;
            while (j_next < lang_alt_items.size()
                   && lang_alt_items[j_next].item_index == item_index) {
                j_next += 1U;
            }
            size_t k_next = k;
            while (k_next < indexed_items.size()
                   && indexed_items[k_next].item_index == item_index) {
                k_next += 1U;
            }
            size_t m_next = m;
            while (m_next < nested_items.size()
                   && nested_items[m_next].item_index == item_index) {
                m_next += 1U;
            }
            size_t n_next = n;
            while (n_next < nested_lang_alt_items.size()
                   && nested_lang_alt_items[n_next].item_index == item_index) {
                n_next += 1U;
            }
            size_t p_next = p;
            while (p_next < nested_indexed_items.size()
                   && nested_indexed_items[p_next].item_index == item_index) {
                p_next += 1U;
            }
            size_t d_next = d;
            while (d_next < deep_nested_items.size()
                   && deep_nested_items[d_next].item_index == item_index) {
                d_next += 1U;
            }
            size_t q_next = q;
            while (q_next < indexed_nested_items.size()
                   && indexed_nested_items[q_next].item_index == item_index) {
                q_next += 1U;
            }

            bool item_valid = false;
            for (size_t scalar_probe = i; scalar_probe < i_next;
                 ++scalar_probe) {
                if (items[scalar_probe].value
                    && !items[scalar_probe].child.empty()
                    && portable_scalar_like_value_supported(
                        arena, *items[scalar_probe].value)) {
                    item_valid = true;
                    break;
                }
            }
            if (!item_valid) {
                for (size_t alt_probe = j; alt_probe < j_next; ++alt_probe) {
                    if (lang_alt_items[alt_probe].value
                        && !lang_alt_items[alt_probe].child.empty()
                        && xmp_lang_value_is_safe(lang_alt_items[alt_probe].lang)
                        && portable_scalar_like_value_supported(
                            arena, *lang_alt_items[alt_probe].value)) {
                        item_valid = true;
                        break;
                    }
                }
            }
            if (!item_valid) {
                for (size_t idx_probe = k; idx_probe < k_next; ++idx_probe) {
                    if (indexed_items[idx_probe].value
                        && !indexed_items[idx_probe].child.empty()
                        && portable_scalar_like_value_supported(
                            arena, *indexed_items[idx_probe].value)) {
                        item_valid = true;
                        break;
                    }
                }
            }
            if (!item_valid) {
                for (size_t nested_probe = m; nested_probe < m_next;
                     ++nested_probe) {
                    if (nested_items[nested_probe].value
                        && !nested_items[nested_probe].child.empty()
                        && !nested_items[nested_probe].grandchild.empty()
                        && portable_scalar_like_value_supported(
                            arena, *nested_items[nested_probe].value)) {
                        item_valid = true;
                        break;
                    }
                }
            }
            if (!item_valid) {
                for (size_t nested_alt_probe = n; nested_alt_probe < n_next;
                     ++nested_alt_probe) {
                    if (nested_lang_alt_items[nested_alt_probe].value
                        && !nested_lang_alt_items[nested_alt_probe].child.empty()
                        && !nested_lang_alt_items[nested_alt_probe]
                                .grandchild.empty()
                        && xmp_lang_value_is_safe(
                            nested_lang_alt_items[nested_alt_probe].lang)
                        && portable_scalar_like_value_supported(
                            arena,
                            *nested_lang_alt_items[nested_alt_probe].value)) {
                        item_valid = true;
                        break;
                    }
                }
            }
            if (!item_valid) {
                for (size_t nested_idx_probe = p; nested_idx_probe < p_next;
                     ++nested_idx_probe) {
                    if (nested_indexed_items[nested_idx_probe].value
                        && !nested_indexed_items[nested_idx_probe].child.empty()
                        && !nested_indexed_items[nested_idx_probe]
                                .grandchild.empty()
                        && portable_scalar_like_value_supported(
                            arena,
                            *nested_indexed_items[nested_idx_probe].value)) {
                        item_valid = true;
                        break;
                    }
                }
            }
            if (!item_valid) {
                for (size_t indexed_nested_probe = q;
                     indexed_nested_probe < q_next; ++indexed_nested_probe) {
                    if (indexed_nested_items[indexed_nested_probe].value
                        && !indexed_nested_items[indexed_nested_probe]
                                .child.empty()
                        && !indexed_nested_items[indexed_nested_probe]
                                .grandchild.empty()
                        && portable_scalar_like_value_supported(
                            arena,
                            *indexed_nested_items[indexed_nested_probe].value)) {
                        item_valid = true;
                        break;
                    }
                }
            }
            if (!item_valid) {
                for (size_t deep_nested_probe = d; deep_nested_probe < d_next;
                     ++deep_nested_probe) {
                    if (deep_nested_items[deep_nested_probe].value
                        && !deep_nested_items[deep_nested_probe].child.empty()
                        && !deep_nested_items[deep_nested_probe]
                                .grandchild.empty()
                        && !deep_nested_items[deep_nested_probe].leaf.empty()
                        && portable_scalar_like_value_supported(
                            arena,
                            *deep_nested_items[deep_nested_probe].value)) {
                        item_valid = true;
                        break;
                    }
                }
            }
            if (item_valid) {
                w->append(kIndent4);
                w->append(kIndent1);
                w->append("<rdf:li rdf:parseType=\"Resource\">\n");
                size_t scalar_k          = i;
                size_t lang_alt_k        = j;
                size_t indexed_k         = k;
                size_t nested_k          = m;
                size_t nested_lang_alt_k = n;
                size_t nested_indexed_k  = p;
                size_t deep_nested_k     = d;
                size_t indexed_nested_k  = q;
                while (scalar_k < i_next || lang_alt_k < j_next
                       || indexed_k < k_next || nested_k < m_next
                       || nested_lang_alt_k < n_next
                       || nested_indexed_k < p_next || deep_nested_k < d_next
                       || indexed_nested_k < q_next) {
                    uint32_t scalar_order         = UINT32_MAX;
                    uint32_t lang_order           = UINT32_MAX;
                    uint32_t idx_order            = UINT32_MAX;
                    uint32_t nested_order         = UINT32_MAX;
                    uint32_t nested_lang_order    = UINT32_MAX;
                    uint32_t nested_idx_order     = UINT32_MAX;
                    uint32_t deep_nested_order    = UINT32_MAX;
                    uint32_t indexed_nested_order = UINT32_MAX;
                    if (scalar_k < i_next) {
                        scalar_order = items[scalar_k].order;
                    }
                    if (lang_alt_k < j_next) {
                        lang_order = lang_alt_items[lang_alt_k].order;
                    }
                    if (indexed_k < k_next) {
                        idx_order = indexed_items[indexed_k].order;
                    }
                    if (nested_k < m_next) {
                        nested_order = nested_items[nested_k].order;
                    }
                    if (nested_lang_alt_k < n_next) {
                        nested_lang_order
                            = nested_lang_alt_items[nested_lang_alt_k].order;
                    }
                    if (nested_indexed_k < p_next) {
                        nested_idx_order
                            = nested_indexed_items[nested_indexed_k].order;
                    }
                    if (deep_nested_k < d_next) {
                        deep_nested_order
                            = deep_nested_items[deep_nested_k].order;
                    }
                    if (indexed_nested_k < q_next) {
                        indexed_nested_order
                            = indexed_nested_items[indexed_nested_k].order;
                    }

                    if (scalar_order <= lang_order && scalar_order <= idx_order
                        && scalar_order <= nested_order
                        && scalar_order <= nested_lang_order
                        && scalar_order <= nested_idx_order
                        && scalar_order <= deep_nested_order
                        && scalar_order <= indexed_nested_order) {
                        if (items[scalar_k].value
                            && !items[scalar_k].child.empty()
                            && portable_scalar_like_value_supported(
                                arena, *items[scalar_k].value)) {
                            const std::string_view child_prefix
                                = items[scalar_k].child_prefix.empty()
                                      ? prefix
                                      : items[scalar_k].child_prefix;
                            w->append(kIndent4);
                            w->append(kIndent2);
                            w->append("<");
                            w->append(child_prefix);
                            w->append(":");
                            w->append(items[scalar_k].child);
                            w->append(">");
                            (void)emit_portable_value_inline(
                                arena, *items[scalar_k].value, w);
                            w->append("</");
                            w->append(child_prefix);
                            w->append(":");
                            w->append(items[scalar_k].child);
                            w->append(">\n");
                            w->record_projection(
                                items[scalar_k].order,
                                detail::ProjectionOutcome::Emitted);
                        }
                        scalar_k += 1U;
                        continue;
                    }

                    if (lang_order <= idx_order && lang_order <= nested_order
                        && lang_order <= nested_lang_order
                        && lang_order <= nested_idx_order
                        && lang_order <= deep_nested_order
                        && lang_order <= indexed_nested_order) {
                        size_t lang_alt_next = lang_alt_k + 1U;
                        while (lang_alt_next < j_next
                               && lang_alt_items[lang_alt_next].child_prefix
                                      == lang_alt_items[lang_alt_k].child_prefix
                               && lang_alt_items[lang_alt_next].child
                                      == lang_alt_items[lang_alt_k].child) {
                            lang_alt_next += 1U;
                        }

                        const std::string_view child_prefix
                            = lang_alt_items[lang_alt_k].child_prefix.empty()
                                  ? prefix
                                  : lang_alt_items[lang_alt_k].child_prefix;
                        w->append(kIndent4);
                        w->append(kIndent2);
                        w->append("<");
                        w->append(child_prefix);
                        w->append(":");
                        w->append(lang_alt_items[lang_alt_k].child);
                        w->append(">\n");
                        w->append(kIndent4);
                        w->append(kIndent3);
                        w->append("<rdf:Alt>\n");
                        for (size_t alt_emit = lang_alt_k;
                             alt_emit < lang_alt_next; ++alt_emit) {
                            if (!lang_alt_items[alt_emit].value
                                || !xmp_lang_value_is_safe(
                                    lang_alt_items[alt_emit].lang)
                                || !portable_scalar_like_value_supported(
                                    arena, *lang_alt_items[alt_emit].value)) {
                                continue;
                            }
                            w->append(kIndent4);
                            w->append(kIndent4);
                            w->append("<rdf:li xml:lang=\"");
                            w->append(lang_alt_items[alt_emit].lang);
                            w->append("\">");
                            (void)emit_portable_value_inline(
                                arena, *lang_alt_items[alt_emit].value, w);
                            w->append("</rdf:li>\n");
                            w->record_projection(
                                lang_alt_items[alt_emit].order,
                                detail::ProjectionOutcome::Emitted);
                        }
                        w->append(kIndent4);
                        w->append(kIndent3);
                        w->append("</rdf:Alt>\n");
                        w->append(kIndent4);
                        w->append(kIndent2);
                        w->append("</");
                        w->append(child_prefix);
                        w->append(":");
                        w->append(lang_alt_items[lang_alt_k].child);
                        w->append(">\n");
                        lang_alt_k = lang_alt_next;
                        continue;
                    }

                    if (nested_order <= idx_order
                        && nested_order <= nested_lang_order
                        && nested_order <= nested_idx_order
                        && nested_order <= deep_nested_order
                        && nested_order <= indexed_nested_order) {
                        size_t nested_next = nested_k + 1U;
                        while (nested_next < m_next
                               && nested_items[nested_next].child
                                      == nested_items[nested_k].child) {
                            nested_next += 1U;
                        }
                        (void)emit_portable_indexed_structured_nested_child_group(
                            w, prefix, nested_items[nested_k].child, arena,
                            std::span<
                                const PortableIndexedStructuredNestedProperty>(
                                nested_items.data() + nested_k,
                                nested_next - nested_k),
                            std::span<
                                const PortableIndexedStructuredNestedLangAltProperty>(),
                            std::span<
                                const PortableIndexedStructuredNestedIndexedProperty>(),
                            std::span<
                                const PortableIndexedStructuredDeepNestedProperty>());
                        nested_k = nested_next;
                        continue;
                    }

                    if (nested_lang_order <= idx_order
                        && nested_lang_order <= nested_idx_order
                        && nested_lang_order <= deep_nested_order
                        && nested_lang_order <= indexed_nested_order) {
                        size_t nested_lang_next = nested_lang_alt_k + 1U;
                        while (
                            nested_lang_next < n_next
                            && nested_lang_alt_items[nested_lang_next].child
                                   == nested_lang_alt_items[nested_lang_alt_k]
                                          .child) {
                            nested_lang_next += 1U;
                        }
                        (void)emit_portable_indexed_structured_nested_child_group(
                            w, prefix,
                            nested_lang_alt_items[nested_lang_alt_k].child,
                            arena,
                            std::span<
                                const PortableIndexedStructuredNestedProperty>(),
                            std::span<
                                const PortableIndexedStructuredNestedLangAltProperty>(
                                nested_lang_alt_items.data() + nested_lang_alt_k,
                                nested_lang_next - nested_lang_alt_k),
                            std::span<
                                const PortableIndexedStructuredNestedIndexedProperty>(),
                            std::span<
                                const PortableIndexedStructuredDeepNestedProperty>());
                        nested_lang_alt_k = nested_lang_next;
                        continue;
                    }

                    if (nested_idx_order <= idx_order
                        && nested_idx_order <= deep_nested_order
                        && nested_idx_order <= indexed_nested_order) {
                        size_t nested_idx_next = nested_indexed_k + 1U;
                        while (
                            nested_idx_next < p_next
                            && nested_indexed_items[nested_idx_next].child
                                   == nested_indexed_items[nested_indexed_k].child
                            && nested_indexed_items[nested_idx_next].container
                                   == nested_indexed_items[nested_indexed_k]
                                          .container) {
                            nested_idx_next += 1U;
                        }
                        (void)emit_portable_indexed_structured_nested_child_group(
                            w, prefix,
                            nested_indexed_items[nested_indexed_k].child, arena,
                            std::span<
                                const PortableIndexedStructuredNestedProperty>(),
                            std::span<
                                const PortableIndexedStructuredNestedLangAltProperty>(),
                            std::span<
                                const PortableIndexedStructuredNestedIndexedProperty>(
                                nested_indexed_items.data() + nested_indexed_k,
                                nested_idx_next - nested_indexed_k),
                            std::span<
                                const PortableIndexedStructuredDeepNestedProperty>());
                        nested_indexed_k = nested_idx_next;
                        continue;
                    }

                    if (deep_nested_order <= idx_order
                        && deep_nested_order <= indexed_nested_order) {
                        size_t deep_nested_next = deep_nested_k + 1U;
                        while (
                            deep_nested_next < d_next
                            && deep_nested_items[deep_nested_next].child
                                   == deep_nested_items[deep_nested_k].child) {
                            deep_nested_next += 1U;
                        }
                        (void)emit_portable_indexed_structured_nested_child_group(
                            w, prefix, deep_nested_items[deep_nested_k].child,
                            arena,
                            std::span<
                                const PortableIndexedStructuredNestedProperty>(),
                            std::span<
                                const PortableIndexedStructuredNestedLangAltProperty>(),
                            std::span<
                                const PortableIndexedStructuredNestedIndexedProperty>(),
                            std::span<
                                const PortableIndexedStructuredDeepNestedProperty>(
                                deep_nested_items.data() + deep_nested_k,
                                deep_nested_next - deep_nested_k));
                        deep_nested_k = deep_nested_next;
                        continue;
                    }

                    if (indexed_nested_order <= idx_order) {
                        size_t indexed_nested_next = indexed_nested_k + 1U;
                        while (
                            indexed_nested_next < q_next
                            && indexed_nested_items[indexed_nested_next]
                                       .child_prefix
                                   == indexed_nested_items[indexed_nested_k]
                                          .child_prefix
                            && indexed_nested_items[indexed_nested_next].child
                                   == indexed_nested_items[indexed_nested_k].child
                            && indexed_nested_items[indexed_nested_next]
                                       .child_container
                                   == indexed_nested_items[indexed_nested_k]
                                          .child_container) {
                            indexed_nested_next += 1U;
                        }
                        (void)emit_portable_indexed_structured_indexed_nested_child_group(
                            w,
                            indexed_nested_items[indexed_nested_k]
                                    .child_prefix.empty()
                                ? prefix
                                : indexed_nested_items[indexed_nested_k]
                                      .child_prefix,
                            indexed_nested_items[indexed_nested_k].child, arena,
                            std::span<
                                const PortableIndexedStructuredIndexedNestedProperty>(
                                indexed_nested_items.data() + indexed_nested_k,
                                indexed_nested_next - indexed_nested_k));
                        indexed_nested_k = indexed_nested_next;
                        continue;
                    }

                    size_t indexed_next = indexed_k + 1U;
                    while (indexed_next < k_next
                           && indexed_items[indexed_next].child_prefix
                                  == indexed_items[indexed_k].child_prefix
                           && indexed_items[indexed_next].child
                                  == indexed_items[indexed_k].child
                           && indexed_items[indexed_next].container
                                  == indexed_items[indexed_k].container) {
                        indexed_next += 1U;
                    }
                    (void)emit_portable_indexed_structured_indexed_child_group(
                        w, prefix,
                        indexed_items[indexed_k].child_prefix.empty()
                            ? prefix
                            : indexed_items[indexed_k].child_prefix,
                        indexed_items[indexed_k].child, arena,
                        std::span<const PortableIndexedStructuredIndexedProperty>(
                            indexed_items.data() + indexed_k,
                            indexed_next - indexed_k));
                    indexed_k = indexed_next;
                }
                w->append(kIndent4);
                w->append(kIndent1);
                w->append("</rdf:li>\n");
            }

            i = i_next;
            j = j_next;
            k = k_next;
            m = m_next;
            n = n_next;
            p = p_next;
            d = d_next;
            q = q_next;
        }

        w->append(kIndent4);
        w->append(container == PortableIndexedProperty::Container::Bag
                      ? "</rdf:Bag>\n"
                      : "</rdf:Seq>\n");
        w->append(kIndent3);
        w->append("</");
        w->append(prefix);
        w->append(":");
        w->append(name);
        w->append(">\n");
        return true;
    }

    static void emit_portable_indexed_structured_groups(
        SpanWriter* w, const ByteArena& arena,
        std::vector<PortableIndexedStructuredProperty>* indexed_structured,
        std::vector<PortableIndexedStructuredLangAltProperty>*
            indexed_structured_lang_alt,
        std::vector<PortableIndexedStructuredNestedProperty>*
            indexed_structured_nested,
        std::vector<PortableIndexedStructuredNestedLangAltProperty>*
            indexed_structured_nested_lang_alt,
        std::vector<PortableIndexedStructuredNestedIndexedProperty>*
            indexed_structured_nested_indexed,
        std::vector<PortableIndexedStructuredDeepNestedProperty>*
            indexed_structured_deep_nested,
        std::vector<PortableIndexedStructuredIndexedNestedProperty>*
            indexed_structured_indexed_nested,
        std::vector<PortableIndexedStructuredIndexedProperty>*
            indexed_structured_indexed,
        uint32_t max_entries, uint32_t* emitted) noexcept
    {
        if (!w || !indexed_structured || !indexed_structured_lang_alt
            || !indexed_structured_nested || !indexed_structured_nested_lang_alt
            || !indexed_structured_nested_indexed
            || !indexed_structured_deep_nested
            || !indexed_structured_indexed_nested || !indexed_structured_indexed
            || !emitted || w->limit_hit
            || (indexed_structured->empty()
                && indexed_structured_lang_alt->empty()
                && indexed_structured_nested->empty()
                && indexed_structured_nested_lang_alt->empty()
                && indexed_structured_nested_indexed->empty()
                && indexed_structured_deep_nested->empty()
                && indexed_structured_indexed_nested->empty()
                && indexed_structured_indexed->empty())) {
            return;
        }

        std::stable_sort(indexed_structured->begin(), indexed_structured->end(),
                         portable_indexed_structured_property_less);
        std::stable_sort(indexed_structured_lang_alt->begin(),
                         indexed_structured_lang_alt->end(),
                         portable_indexed_structured_lang_alt_property_less);
        std::stable_sort(indexed_structured_nested->begin(),
                         indexed_structured_nested->end(),
                         portable_indexed_structured_nested_property_less);
        std::stable_sort(
            indexed_structured_nested_lang_alt->begin(),
            indexed_structured_nested_lang_alt->end(),
            portable_indexed_structured_nested_lang_alt_property_less);
        std::stable_sort(
            indexed_structured_nested_indexed->begin(),
            indexed_structured_nested_indexed->end(),
            portable_indexed_structured_nested_indexed_property_less);
        std::stable_sort(indexed_structured_deep_nested->begin(),
                         indexed_structured_deep_nested->end(),
                         portable_indexed_structured_deep_nested_property_less);
        std::stable_sort(
            indexed_structured_indexed_nested->begin(),
            indexed_structured_indexed_nested->end(),
            portable_indexed_structured_indexed_nested_property_less);
        std::stable_sort(indexed_structured_indexed->begin(),
                         indexed_structured_indexed->end(),
                         portable_indexed_structured_indexed_property_less);

        size_t i = 0U;
        size_t j = 0U;
        size_t k = 0U;
        size_t m = 0U;
        size_t n = 0U;
        size_t p = 0U;
        size_t d = 0U;
        size_t q = 0U;
        while (i < indexed_structured->size()
               || j < indexed_structured_lang_alt->size()
               || k < indexed_structured_nested->size()
               || m < indexed_structured_nested_lang_alt->size()
               || n < indexed_structured_indexed->size()
               || p < indexed_structured_nested_indexed->size()
               || d < indexed_structured_deep_nested->size()
               || q < indexed_structured_indexed_nested->size()) {
            if (max_entries != 0U && *emitted >= max_entries) {
                w->limit_hit = true;
                break;
            }

            std::string_view group_prefix;
            std::string_view group_base;
            bool have_group = false;
            if (i < indexed_structured->size()) {
                group_prefix = (*indexed_structured)[i].prefix;
                group_base   = (*indexed_structured)[i].base;
                have_group   = true;
            }
            if (j < indexed_structured_lang_alt->size()) {
                const PortableIndexedStructuredLangAltProperty& alt
                    = (*indexed_structured_lang_alt)[j];
                if (!have_group || alt.prefix < group_prefix
                    || (alt.prefix == group_prefix && alt.base < group_base)) {
                    group_prefix = alt.prefix;
                    group_base   = alt.base;
                    have_group   = true;
                }
            }
            if (k < indexed_structured_nested->size()) {
                const PortableIndexedStructuredNestedProperty& nested
                    = (*indexed_structured_nested)[k];
                if (!have_group || nested.prefix < group_prefix
                    || (nested.prefix == group_prefix
                        && nested.base < group_base)) {
                    group_prefix = nested.prefix;
                    group_base   = nested.base;
                    have_group   = true;
                }
            }
            if (m < indexed_structured_nested_lang_alt->size()) {
                const PortableIndexedStructuredNestedLangAltProperty& nested_alt
                    = (*indexed_structured_nested_lang_alt)[m];
                if (!have_group || nested_alt.prefix < group_prefix
                    || (nested_alt.prefix == group_prefix
                        && nested_alt.base < group_base)) {
                    group_prefix = nested_alt.prefix;
                    group_base   = nested_alt.base;
                    have_group   = true;
                }
            }
            if (n < indexed_structured_indexed->size()) {
                const PortableIndexedStructuredIndexedProperty& idx
                    = (*indexed_structured_indexed)[n];
                if (!have_group || idx.prefix < group_prefix
                    || (idx.prefix == group_prefix && idx.base < group_base)) {
                    group_prefix = idx.prefix;
                    group_base   = idx.base;
                    have_group   = true;
                }
            }
            if (p < indexed_structured_nested_indexed->size()) {
                const PortableIndexedStructuredNestedIndexedProperty& nested_idx
                    = (*indexed_structured_nested_indexed)[p];
                if (!have_group || nested_idx.prefix < group_prefix
                    || (nested_idx.prefix == group_prefix
                        && nested_idx.base < group_base)) {
                    group_prefix = nested_idx.prefix;
                    group_base   = nested_idx.base;
                    have_group   = true;
                }
            }
            if (d < indexed_structured_deep_nested->size()) {
                const PortableIndexedStructuredDeepNestedProperty& deep_nested
                    = (*indexed_structured_deep_nested)[d];
                if (!have_group || deep_nested.prefix < group_prefix
                    || (deep_nested.prefix == group_prefix
                        && deep_nested.base < group_base)) {
                    group_prefix = deep_nested.prefix;
                    group_base   = deep_nested.base;
                    have_group   = true;
                }
            }
            if (q < indexed_structured_indexed_nested->size()) {
                const PortableIndexedStructuredIndexedNestedProperty& nested_idx
                    = (*indexed_structured_indexed_nested)[q];
                if (!have_group || nested_idx.prefix < group_prefix
                    || (nested_idx.prefix == group_prefix
                        && nested_idx.base < group_base)) {
                    group_prefix = nested_idx.prefix;
                    group_base   = nested_idx.base;
                    have_group   = true;
                }
            }

            size_t i_next = i;
            while (i_next < indexed_structured->size()
                   && (*indexed_structured)[i_next].prefix == group_prefix
                   && (*indexed_structured)[i_next].base == group_base) {
                i_next += 1U;
            }
            size_t j_next = j;
            while (
                j_next < indexed_structured_lang_alt->size()
                && (*indexed_structured_lang_alt)[j_next].prefix == group_prefix
                && (*indexed_structured_lang_alt)[j_next].base == group_base) {
                j_next += 1U;
            }
            size_t k_next = k;
            while (k_next < indexed_structured_nested->size()
                   && (*indexed_structured_nested)[k_next].prefix
                          == group_prefix
                   && (*indexed_structured_nested)[k_next].base == group_base) {
                k_next += 1U;
            }
            size_t m_next = m;
            while (m_next < indexed_structured_nested_lang_alt->size()
                   && (*indexed_structured_nested_lang_alt)[m_next].prefix
                          == group_prefix
                   && (*indexed_structured_nested_lang_alt)[m_next].base
                          == group_base) {
                m_next += 1U;
            }
            size_t n_next = n;
            while (
                n_next < indexed_structured_indexed->size()
                && (*indexed_structured_indexed)[n_next].prefix == group_prefix
                && (*indexed_structured_indexed)[n_next].base == group_base) {
                n_next += 1U;
            }
            size_t p_next = p;
            while (p_next < indexed_structured_nested_indexed->size()
                   && (*indexed_structured_nested_indexed)[p_next].prefix
                          == group_prefix
                   && (*indexed_structured_nested_indexed)[p_next].base
                          == group_base) {
                p_next += 1U;
            }
            size_t d_next = d;
            while (d_next < indexed_structured_deep_nested->size()
                   && (*indexed_structured_deep_nested)[d_next].prefix
                          == group_prefix
                   && (*indexed_structured_deep_nested)[d_next].base
                          == group_base) {
                d_next += 1U;
            }
            size_t q_next = q;
            while (q_next < indexed_structured_indexed_nested->size()
                   && (*indexed_structured_indexed_nested)[q_next].prefix
                          == group_prefix
                   && (*indexed_structured_indexed_nested)[q_next].base
                          == group_base) {
                q_next += 1U;
            }

            if (emit_portable_indexed_structured_property_group(
                    w, group_prefix, group_base, arena,
                    std::span<const PortableIndexedStructuredProperty>(
                        indexed_structured->data() + i, i_next - i),
                    std::span<const PortableIndexedStructuredLangAltProperty>(
                        indexed_structured_lang_alt->data() + j, j_next - j),
                    std::span<const PortableIndexedStructuredIndexedProperty>(
                        indexed_structured_indexed->data() + n, n_next - n),
                    std::span<const PortableIndexedStructuredNestedProperty>(
                        indexed_structured_nested->data() + k, k_next - k),
                    std::span<
                        const PortableIndexedStructuredNestedLangAltProperty>(
                        indexed_structured_nested_lang_alt->data() + m,
                        m_next - m),
                    std::span<
                        const PortableIndexedStructuredNestedIndexedProperty>(
                        indexed_structured_nested_indexed->data() + p,
                        p_next - p),
                    std::span<const PortableIndexedStructuredDeepNestedProperty>(
                        indexed_structured_deep_nested->data() + d, d_next - d),
                    std::span<
                        const PortableIndexedStructuredIndexedNestedProperty>(
                        indexed_structured_indexed_nested->data() + q,
                        q_next - q))) {
                *emitted += 1U;
            }

            i = i_next;
            j = j_next;
            k = k_next;
            m = m_next;
            n = n_next;
            p = p_next;
            d = d_next;
            q = q_next;
        }
    }

    enum class PortablePassKind : uint8_t {
        ExistingXmp,
        Exif,
        ExifXmpAlias,
        Iptc,
    };

    static void emit_portable_pass(
        PortablePassKind pass, const ByteArena& arena,
        std::span<const PortableCustomNsDecl> custom_decls,
        std::span<const Entry> entries, const XmpPortableOptions& options,
        const PortablePropertyGeneratedShapeSet* generated_keys,
        const PortableGeneratedLangAltKeySet* generated_lang_alt, SpanWriter* w,
        PortablePropertyClaimMap* claims,
        PortableLangAltClaimOwnerMap* lang_alt_claims,
        PortableStructuredChildClaimMap* structured_child_claims,
        PortableIndexedStructuredChildClaimMap* indexed_structured_child_claims,
        PortableStructuredLangAltClaimOwnerMap* structured_lang_alt_claims,
        PortableIndexedStructuredLangAltClaimOwnerMap*
            indexed_structured_lang_alt_claims,
        PortableStructuredNestedChildClaimMap* structured_nested_child_claims,
        PortableIndexedStructuredNestedChildClaimMap*
            indexed_structured_nested_child_claims,
        PortableStructuredNestedClaimOwnerMap* structured_nested_claims,
        PortableStructuredNestedLangAltClaimOwnerMap*
            structured_nested_lang_alt_claims,
        PortableIndexedStructuredNestedClaimOwnerMap*
            indexed_structured_nested_claims,
        PortableIndexedStructuredNestedLangAltClaimOwnerMap*
            indexed_structured_nested_lang_alt_claims,
        PortableIndexedStructuredDeepNestedClaimOwnerMap*
            indexed_structured_deep_nested_claims,
        PortableIndexedStructuredIndexedNestedChildClaimMap*
            indexed_structured_indexed_nested_child_claims,
        PortableIndexedStructuredIndexedNestedClaimOwnerMap*
            indexed_structured_indexed_nested_claims,
        std::vector<PortableIndexedProperty>* indexed,
        std::vector<PortableLangAltProperty>* lang_alt,
        std::vector<PortableStructuredProperty>* structured,
        std::vector<PortableStructuredLangAltProperty>* structured_lang_alt,
        std::vector<PortableStructuredIndexedProperty>* structured_indexed,
        std::vector<PortableStructuredNestedProperty>* structured_nested,
        std::vector<PortableStructuredNestedLangAltProperty>*
            structured_nested_lang_alt,
        std::vector<PortableStructuredNestedIndexedProperty>*
            structured_nested_indexed,
        std::vector<PortableIndexedStructuredProperty>* indexed_structured,
        std::vector<PortableIndexedStructuredLangAltProperty>*
            indexed_structured_lang_alt,
        std::vector<PortableIndexedStructuredNestedProperty>*
            indexed_structured_nested,
        std::vector<PortableIndexedStructuredNestedLangAltProperty>*
            indexed_structured_nested_lang_alt,
        std::vector<PortableIndexedStructuredNestedIndexedProperty>*
            indexed_structured_nested_indexed,
        std::vector<PortableIndexedStructuredDeepNestedProperty>*
            indexed_structured_deep_nested,
        std::vector<PortableIndexedStructuredIndexedNestedProperty>*
            indexed_structured_indexed_nested,
        std::vector<PortableIndexedStructuredIndexedProperty>*
            indexed_structured_indexed,
        uint32_t* emitted) noexcept
    {
        if (!w || !claims || !lang_alt_claims || !indexed || !lang_alt
            || !structured_child_claims || !indexed_structured_child_claims
            || !structured_lang_alt_claims
            || !indexed_structured_lang_alt_claims
            || !structured_nested_child_claims
            || !indexed_structured_nested_child_claims
            || !structured_nested_claims || !structured_nested_lang_alt_claims
            || !indexed_structured_nested_claims
            || !indexed_structured_nested_lang_alt_claims
            || !indexed_structured_deep_nested_claims
            || !indexed_structured_indexed_nested_child_claims
            || !indexed_structured_indexed_nested_claims || !structured
            || !structured_lang_alt || !structured_indexed || !structured_nested
            || !structured_nested_lang_alt || !structured_nested_indexed
            || !indexed_structured || !indexed_structured_lang_alt
            || !indexed_structured_nested || !indexed_structured_nested_lang_alt
            || !indexed_structured_nested_indexed
            || !indexed_structured_deep_nested
            || !indexed_structured_indexed_nested || !indexed_structured_indexed
            || !emitted || w->limit_hit) {
            return;
        }

        if (pass == PortablePassKind::Iptc && options.include_iptc) {
            if (options.limits.max_entries != 0U
                && *emitted >= options.limits.max_entries) {
                w->limit_hit = true;
                return;
            }
            if (emit_portable_iptc_datetime_property(arena, entries, 55U, 60U,
                                                     "photoshop", "DateCreated",
                                                     w, claims)) {
                *emitted += 1U;
            }

            if (options.limits.max_entries != 0U
                && *emitted >= options.limits.max_entries) {
                w->limit_hit = true;
                return;
            }
            if (emit_portable_iptc_datetime_property(arena, entries, 62U, 63U,
                                                     "xmp", "CreateDate", w,
                                                     claims)) {
                *emitted += 1U;
            }
        }

        const bool tracking = !w->projection_outcomes.empty();

        for (size_t i = 0; i < entries.size(); ++i) {
            if (options.limits.max_entries != 0U
                && *emitted >= options.limits.max_entries) {
                w->limit_hit = true;
                break;
            }

            const Entry& e = entries[i];
            if (any(e.flags, EntryFlags::Deleted)) {
                continue;
            }
            if (e.key.kind == MetaKeyKind::XmpProperty
                && (detail::xmp_structure_is_declaration(e)
                    || std::binary_search(w->declared_structure_entries.begin(),
                                          w->declared_structure_entries.end(),
                                          static_cast<EntryId>(i)))) {
                continue;
            }

            // A stored XMP alias can win over a generated value, even when
            // both spellings happen to have identical bytes. Keep provenance
            // attached to the scalar while emitting the native entry.
            const auto track_exif_source = [&]() noexcept {
                if (!w->patch_slots.empty()) {
                    const auto& key = e.key.data.exif_tag;
                    const auto ifd  = arena_string(arena, key.ifd);
                    if ((key.tag == 0x0132U && ifd == "ifd0")
                        || ((key.tag == 0x0007U || key.tag == 0x001dU)
                            && ifd == "gpsifd")
                        || (key.tag != 0x0132U && key.tag != 0x0007U
                            && key.tag != 0x001dU && ifd == "exififd"))
                        w->patch_exif_tag = key.tag;
                }
            };
            const uint64_t writer_before    = tracking ? w->needed : 0U;
            const auto record_if_serialized = [&]() noexcept {
                if (tracking && w->needed > writer_before)
                    w->record_projection(i, detail::ProjectionOutcome::Emitted);
            };

            if (pass == PortablePassKind::Exif) {
                if (e.key.kind != MetaKeyKind::ExifTag) {
                    continue;
                }
                if (!options.include_exif) {
                    w->record_projection(i,
                                         detail::ProjectionOutcome::Filtered);
                    continue;
                }
                if (detail::primary_exif_entry(arena, e, 0x9286U)) {
                    uint32_t version = 0U;
                    detail::UserCommentView view;
                    bool new_claim = false;
                    if (detail::exif_store_version(arena, entries, &version)
                        && detail::user_comment_value(arena, e.value, version,
                                                      e.flags, &view)
                        && claim_portable_lang_alt_property_key(
                            claims, lang_alt_claims, "exif", "UserComment",
                            "x-default", PortablePropertyOwner::Exif,
                            &new_claim)) {
                        PortableLangAltProperty item;
                        item.prefix       = "exif";
                        item.base         = "UserComment";
                        item.lang         = "x-default";
                        item.order        = static_cast<uint32_t>(i);
                        item.value        = &e.value;
                        item.user_comment = true;
                        item.comment      = view;
                        lang_alt->push_back(item);
                    }
                    continue;
                }
                claims->current_source = tracking ? static_cast<EntryId>(i)
                                                  : kInvalidEntryId;
                track_exif_source();
                if (process_portable_exif_entry(
                        arena, entries, e, options.exiftool_gpsdatetime_alias,
                        options.profile, w, claims,
                        options.include_existing_xmp
                            && options.conflict_policy
                                   == XmpConflictPolicy::CurrentBehavior)) {
                    *emitted += 1U;
                }
                w->patch_exif_tag = 0U;
                record_if_serialized();
                if (tracking) {
                    const std::string_view ifd
                        = arena_string(arena, e.key.data.exif_tag.ifd);
                    const uint16_t tag = e.key.data.exif_tag.tag;
                    if (w->projection_outcomes[i]
                        == detail::ProjectionOutcome::Unmapped) {
                        if (ifd == "exififd"
                            && !portable_capture_scalar_value_valid(
                                arena, ifd, tag, e.value, e.flags)) {
                            w->record_projection(
                                i, detail::ProjectionOutcome::Invalid);
                        } else if ((ifd == "ifd0" && tag == 0x0132U)
                                   || (ifd == "exififd"
                                       && (tag == 0x9003U || tag == 0x9004U))) {
                            std::string normalized;
                            if (!normalize_portable_exif_date(arena, e.value,
                                                              &normalized)) {
                                w->record_projection(
                                    i, detail::ProjectionOutcome::Invalid);
                            }
                        }
                    }
                    std::string_view prefix;
                    if (ifd_to_portable_prefix(ifd, tag, &prefix)) {
                        if (ifd == "exififd"
                            && (portable_exif_ex_identity_tag(tag)
                                || detail::environment_tag(tag)
                                || tag == 0xa500U || detail::composite_tag(tag)
                                || (tag >= 0x8830U && tag <= 0x8835U)
                                || (options.profile
                                        == XmpPortableProfile::Standard
                                    && tag == 0x8827U)))
                            prefix = "exifEX";
                        prefix = portable_exif_output_prefix(prefix, tag,
                                                             options.profile);
                        const std::string_view tag_name = exif_tag_name(ifd,
                                                                        tag);
                        const std::string_view portable_name
                            = portable_property_name_for_exif_tag(
                                prefix, ifd, tag, tag_name, options.profile);
                        record_portable_claim_outcome(w, i, arena, entries,
                                                      *claims, prefix,
                                                      portable_name);
                    }
                }
                claims->current_source = kInvalidEntryId;
                continue;
            }

            if (pass == PortablePassKind::ExifXmpAlias) {
                if (e.key.kind != MetaKeyKind::ExifTag) {
                    continue;
                }
                if (!options.include_exif) {
                    w->record_projection(i,
                                         detail::ProjectionOutcome::Filtered);
                    continue;
                }
                claims->current_source = tracking ? static_cast<EntryId>(i)
                                                  : kInvalidEntryId;
                track_exif_source();
                if (process_portable_exif_xmp_alias_entry(
                        arena, entries, e, w, claims,
                        options.include_existing_xmp
                            && options.conflict_policy
                                   == XmpConflictPolicy::CurrentBehavior)) {
                    *emitted += 1U;
                }
                w->patch_exif_tag = 0U;
                record_if_serialized();
                claims->current_source = kInvalidEntryId;
                continue;
            }

            if (pass == PortablePassKind::ExistingXmp) {
                if (e.key.kind != MetaKeyKind::XmpProperty) {
                    continue;
                }
                if (!options.include_existing_xmp) {
                    w->record_projection(i,
                                         detail::ProjectionOutcome::Filtered);
                    continue;
                }
                claims->current_source = tracking ? static_cast<EntryId>(i)
                                                  : kInvalidEntryId;
                if (process_portable_existing_xmp_entry(
                        arena, custom_decls, entries, options, e,
                        static_cast<uint32_t>(i), generated_keys,
                        generated_lang_alt, w, claims, lang_alt_claims,
                        structured_child_claims,
                        indexed_structured_child_claims,
                        structured_lang_alt_claims,
                        indexed_structured_lang_alt_claims,
                        structured_nested_child_claims,
                        indexed_structured_nested_child_claims,
                        structured_nested_claims,
                        structured_nested_lang_alt_claims,
                        indexed_structured_nested_claims,
                        indexed_structured_nested_lang_alt_claims,
                        indexed_structured_deep_nested_claims,
                        indexed_structured_indexed_nested_child_claims,
                        indexed_structured_indexed_nested_claims, indexed,
                        lang_alt, structured, structured_lang_alt,
                        structured_indexed, structured_nested,
                        structured_nested_lang_alt, structured_nested_indexed,
                        indexed_structured, indexed_structured_lang_alt,
                        indexed_structured_nested,
                        indexed_structured_nested_lang_alt,
                        indexed_structured_nested_indexed,
                        indexed_structured_deep_nested,
                        indexed_structured_indexed_nested,
                        indexed_structured_indexed)) {
                    *emitted += 1U;
                }
                record_if_serialized();
                claims->current_source = kInvalidEntryId;
                if (tracking) {
                    std::string_view schema_prefix;
                    const std::string_view schema
                        = arena_string(arena,
                                       e.key.data.xmp_property.schema_ns);
                    const std::string_view raw_name
                        = arena_string(arena,
                                       e.key.data.xmp_property.property_path);
                    if (schema == kXmpNsExifEX
                        && raw_name == "LensSpecification[1]")
                        claims->check_lens_group = true;
                    if (is_simple_xmp_property_name(raw_name)
                        && portable_ns_to_prefix(schema, custom_decls,
                                                 &schema_prefix)) {
                        if (options.profile == XmpPortableProfile::Standard
                            && schema_prefix == "exif"
                            && (raw_name == "ISO"
                                || raw_name == "ISOSpeedRatings"))
                            schema_prefix = "exifEX";
                        const std::string_view portable_name
                            = portable_property_name_for_existing_xmp(
                                schema_prefix, raw_name, options.profile);
                        record_portable_claim_outcome(w, i, arena, entries,
                                                      *claims, schema_prefix,
                                                      portable_name);
                    }
                }
                if (tracking && w->projection_outcomes.size() > i
                    && w->projection_outcomes[i]
                           == detail::ProjectionOutcome::Unmapped) {
                    const std::string_view schema
                        = arena_string(arena,
                                       e.key.data.xmp_property.schema_ns);
                    std::string_view portable_prefix;
                    if (!xmp_ns_to_portable_prefix(schema, &portable_prefix)
                        && options.existing_namespace_policy
                               == XmpExistingNamespacePolicy::KnownPortableOnly) {
                        w->record_projection(
                            i, detail::ProjectionOutcome::Filtered);
                    } else if (!portable_scalar_like_value_supported(arena,
                                                                     e.value)) {
                        w->record_projection(i,
                                             detail::ProjectionOutcome::Invalid);
                    }
                }
                if (tracking && claims->existing_xmp_paths
                    && w->projection_outcomes[i]
                           == detail::ProjectionOutcome::Unmapped
                    && !is_simple_xmp_property_name(
                        arena_string(arena,
                                     e.key.data.xmp_property.property_path))
                    && portable_scalar_like_value_supported(arena, e.value)) {
                    const PortablePropertyKey key {
                        arena_string(arena, e.key.data.xmp_property.schema_ns),
                        arena_string(arena,
                                     e.key.data.xmp_property.property_path)
                    };
                    (*claims->existing_xmp_paths)[key].add(
                        static_cast<EntryId>(i));
                }
                continue;
            }

            if (e.key.kind != MetaKeyKind::IptcDataset) {
                continue;
            }
            if (!options.include_iptc) {
                w->record_projection(i, detail::ProjectionOutcome::Filtered);
                continue;
            }
            claims->current_source = tracking ? static_cast<EntryId>(i)
                                              : kInvalidEntryId;
            if (process_portable_iptc_entry(arena, e, static_cast<uint32_t>(i),
                                            w, claims, lang_alt_claims,
                                            structured_child_claims, indexed,
                                            lang_alt, structured)) {
                *emitted += 1U;
            }
            record_if_serialized();
            if (tracking) {
                std::string_view prefix;
                std::string_view name;
                bool indexed_property = false;
                PortableIndexedProperty::Container container
                    = PortableIndexedProperty::Container::Seq;
                const bool mapped = map_iptc_dataset_to_portable(
                    e.key.data.iptc_dataset.record,
                    e.key.data.iptc_dataset.dataset, &prefix, &name,
                    &indexed_property, &container);
                if (mapped && !indexed_property
                    && !portable_property_prefers_lang_alt(prefix, name)) {
                    record_portable_claim_outcome(w, i, arena, entries, *claims,
                                                  prefix, name);
                } else if (mapped) {
                    claims->check_iptc_groups = true;
                }
                // A record version or character set declaration is binary
                // control data. Only test text validity for a mapped field.
                if (mapped && i < w->projection_outcomes.size()
                    && w->projection_outcomes[i]
                           == detail::ProjectionOutcome::Unmapped
                    && !portable_scalar_like_value_supported(
                        arena, claims->iptc_value(i, e)))
                    w->record_projection(i, detail::ProjectionOutcome::Invalid);
            }
            claims->current_source = kInvalidEntryId;
        }
    }

    // GeneratedWins can leave a stored XMP item with exactly the value
    // emitted from IIM. Look up the final position, never a source ordinal.
    static EntryId
    stored_iptc_counterpart(const PortableExistingXmpPathIndex& paths,
                            const detail::IptcXmpMappingDescriptor& mapping,
                            uint32_t position) noexcept
    {
        std::string_view path = mapping.property_path;
        std::array<char, 32> buffer;
        if (mapping.repeated) {
            const auto root = mapping.property_root;
            if (root.size() + 2U >= buffer.size())
                return kInvalidEntryId;
            char* next = std::copy(root.begin(), root.end(), buffer.data());
            *next++    = '[';
            const auto result
                = std::to_chars(next, buffer.data() + buffer.size() - 1U,
                                position);
            if (result.ec != std::errc {})
                return kInvalidEntryId;
            *result.ptr = ']';
            path        = { buffer.data(),
                            static_cast<size_t>(result.ptr + 1U - buffer.data()) };
        }
        const auto it = paths.find({ mapping.schema_ns, path });
        if (it == paths.end() || !it->second.repeated.empty())
            return kInvalidEntryId;
        return it->second.first;
    }

    // Match one item at a time after array sorting, skipping values the
    // writer did not emit. The cursor consumes each source occurrence once.
    static void
    record_iptc_item(SpanWriter* writer, const ByteArena& arena,
                     std::span<const Entry> entries,
                     const PortablePropertyClaimMap& claims,
                     const detail::IptcXmpMappingDescriptor& mapping,
                     EntryId winner, uint32_t position, size_t* cursor) noexcept
    {
        using Outcome = detail::ProjectionOutcome;
        if (winner >= entries.size())
            return;
        EntryId other       = kInvalidEntryId;
        const bool from_iim = entries[winner].key.kind
                              == MetaKeyKind::IptcDataset;
        if (from_iim) {
            other = stored_iptc_counterpart(*claims.existing_xmp_paths, mapping,
                                            position);
        } else if (entries[winner].key.kind == MetaKeyKind::XmpProperty) {
            while (*cursor < entries.size()) {
                const size_t i    = (*cursor)++;
                const auto& entry = entries[i];
                if (entry.key.kind == MetaKeyKind::IptcDataset
                    && entry.key.data.iptc_dataset.record == 2U
                    && entry.key.data.iptc_dataset.dataset
                           == mapping.iptc_dataset
                    && !any(entry.flags, EntryFlags::Deleted)) {
                    other = static_cast<EntryId>(i);
                    break;
                }
            }
        }
        if (other >= entries.size()
            || other >= writer->projection_outcomes.size()
            || writer->projection_outcomes[other] != Outcome::Unmapped)
            return;
        const EntryId iim = from_iim ? winner : other;
        const auto& xmp   = entries[from_iim ? other : winner];
        const bool same   = iptc_mirrors_xmp(arena,
                                             claims.iptc_value(iim, entries[iim]),
                                             entries[iim], xmp);
        writer->record_projection(other, same ? Outcome::Equivalent
                                              : Outcome::Conflict);
    }

    static void record_iptc_groups(
        SpanWriter* writer, const ByteArena& arena,
        std::span<const Entry> entries, const PortablePropertyClaimMap& claims,
        std::span<const PortableIndexedProperty> indexed,
        std::span<const PortableLangAltProperty> lang_alt) noexcept
    {
        using Shape     = detail::IptcXmpPropertyShape;
        using Container = PortableIndexedProperty::Container;
        using Outcome   = detail::ProjectionOutcome;
        if (!claims.existing_xmp_paths || claims.existing_xmp_paths->empty())
            return;
        for (const auto& mapping : detail::kIptcXmpMappings) {
            if (mapping.shape == Shape::Scalar)
                continue;
            size_t cursor = 0U;
            if (mapping.repeated) {
                const auto container = mapping.shape == Shape::Bag
                                           ? Container::Bag
                                           : Container::Seq;
                uint32_t position    = 0U;
                for (const auto& item : indexed) {
                    if (item.prefix == mapping.prefix
                        && item.base == mapping.property_root
                        && item.container == container
                        && item.order < writer->projection_outcomes.size()
                        && writer->projection_outcomes[item.order]
                               == Outcome::Emitted)
                        record_iptc_item(writer, arena, entries, claims,
                                         mapping, item.order, ++position,
                                         &cursor);
                }
            } else {
                for (const auto& item : lang_alt) {
                    if (item.prefix == mapping.prefix
                        && item.base == mapping.property_root
                        && item.lang == "x-default"
                        && item.order < writer->projection_outcomes.size()
                        && writer->projection_outcomes[item.order]
                               == Outcome::Emitted) {
                        record_iptc_item(writer, arena, entries, claims,
                                         mapping, item.order, 1U, &cursor);
                        break;
                    }
                }
            }
        }
    }

    static bool structure_child_range(const detail::XmpStructureTree& tree,
                                      uint32_t parent_node, size_t* begin,
                                      size_t* end) noexcept
    {
        if (!begin || !end)
            return false;
        size_t low  = 0U;
        size_t high = tree.ordered_children.size();
        while (low < high) {
            const size_t middle = low + (high - low) / 2U;
            if (tree.ordered_children[middle].parent_node < parent_node)
                low = middle + 1U;
            else
                high = middle;
        }
        *begin = low;
        high   = tree.ordered_children.size();
        while (low < high) {
            const size_t middle = low + (high - low) / 2U;
            if (tree.ordered_children[middle].parent_node <= parent_node)
                low = middle + 1U;
            else
                high = middle;
        }
        *end = low;
        return true;
    }

    static bool structure_namespace_prefix(const detail::XmpStructureTree& tree,
                                           std::span<const std::string> prefixes,
                                           uint32_t namespace_index,
                                           std::string_view* prefix) noexcept
    {
        if (!prefix || namespace_index >= tree.namespaces.size()
            || namespace_index >= prefixes.size()) {
            return false;
        }
        *prefix = prefixes[namespace_index];
        return !prefix->empty();
    }

    static void append_structure_qname(std::string_view prefix,
                                       std::string_view local_name,
                                       SpanWriter* w) noexcept
    {
        if (!w)
            return;
        w->append(prefix);
        w->append_char(':');
        w->append(local_name);
    }

    static void emit_structure_text(const MetaStore& store, const Entry& entry,
                                    SpanWriter* w) noexcept
    {
        if (!w)
            return;
        const std::span<const std::byte> raw = store.arena().span(
            entry.value.data.span);
        const std::string_view text(reinterpret_cast<const char*>(raw.data()),
                                    raw.size());
        append_xml_safe_utf8(text, w);
    }

    static bool emit_structure_leaf(const MetaStore& store, const Entry& entry,
                                    SpanWriter* w,
                                    bool allow_portable_scalar_values) noexcept
    {
        if (!w)
            return false;
        if (allow_portable_scalar_values)
            return emit_portable_value_inline(store.arena(), entry.value, w);
        emit_structure_text(store, entry, w);
        return !w->limit_hit;
    }

    static bool
    emit_structure_node_body(const MetaStore& store,
                             const detail::XmpStructureTree& tree,
                             std::span<const std::string> prefixes,
                             uint32_t node_index, uint32_t level, SpanWriter* w,
                             bool allow_portable_scalar_values) noexcept;

    static bool emit_structure_named_node(
        const MetaStore& store, const detail::XmpStructureTree& tree,
        std::span<const std::string> prefixes, uint32_t node_index,
        uint32_t level, SpanWriter* w,
        bool allow_portable_scalar_values) noexcept
    {
        if (!w || node_index >= tree.nodes.size())
            return false;
        const detail::XmpStructureNode& node = tree.nodes[node_index];
        std::string_view prefix;
        if (!structure_namespace_prefix(tree, prefixes,
                                        node.field_namespace_index, &prefix)) {
            return false;
        }

        append_structure_indent(w, level);
        w->append_char('<');
        append_structure_qname(prefix, node.last_segment.local_name, w);
        if (node.container_kind == XmpContainerKind::Struct)
            w->append(" rdf:parseType=\"Resource\">");
        else
            w->append_char('>');

        if (node.container_kind == XmpContainerKind::None) {
            if (!emit_structure_leaf(store, store.entry(node.entry), w,
                                     allow_portable_scalar_values))
                return false;
            w->append("</");
            append_structure_qname(prefix, node.last_segment.local_name, w);
            w->append(">\n");
            return !w->limit_hit;
        }

        w->append("\n");
        if (!emit_structure_node_body(store, tree, prefixes, node_index,
                                      level + 1U, w,
                                      allow_portable_scalar_values)) {
            return false;
        }
        append_structure_indent(w, level);
        w->append("</");
        append_structure_qname(prefix, node.last_segment.local_name, w);
        w->append(">\n");
        return !w->limit_hit;
    }

    static bool emit_structure_array_item(
        const MetaStore& store, const detail::XmpStructureTree& tree,
        std::span<const std::string> prefixes,
        const detail::XmpStructureChildRef& child, XmpContainerKind parent_kind,
        uint32_t level, SpanWriter* w,
        bool allow_portable_scalar_values) noexcept
    {
        if (!w || child.node_index >= tree.nodes.size())
            return false;
        const detail::XmpStructureNode& node = tree.nodes[child.node_index];
        append_structure_indent(w, level);
        if (parent_kind == XmpContainerKind::LangAlt) {
            w->append("<rdf:li xml:lang=\"");
            append_xml_attribute_utf8(child.language, w);
            w->append("\">");
            if (!emit_structure_leaf(store, store.entry(node.entry), w,
                                     allow_portable_scalar_values))
                return false;
            w->append("</rdf:li>\n");
            return !w->limit_hit;
        }

        w->append("<rdf:li");
        if (node.container_kind == XmpContainerKind::Struct)
            w->append(" rdf:parseType=\"Resource\"");
        w->append_char('>');
        if (node.container_kind == XmpContainerKind::None) {
            if (!emit_structure_leaf(store, store.entry(node.entry), w,
                                     allow_portable_scalar_values))
                return false;
            w->append("</rdf:li>\n");
            return !w->limit_hit;
        }

        w->append("\n");
        if (!emit_structure_node_body(store, tree, prefixes, child.node_index,
                                      level + 1U, w,
                                      allow_portable_scalar_values)) {
            return false;
        }
        append_structure_indent(w, level);
        w->append("</rdf:li>\n");
        return !w->limit_hit;
    }

    static bool
    emit_structure_node_body(const MetaStore& store,
                             const detail::XmpStructureTree& tree,
                             std::span<const std::string> prefixes,
                             uint32_t node_index, uint32_t level, SpanWriter* w,
                             bool allow_portable_scalar_values) noexcept
    {
        if (!w || node_index >= tree.nodes.size())
            return false;
        const detail::XmpStructureNode& node = tree.nodes[node_index];
        size_t begin                         = 0U;
        size_t end                           = 0U;
        if (!structure_child_range(tree, node_index, &begin, &end))
            return false;

        if (node.container_kind == XmpContainerKind::Struct) {
            // The qualifier belongs to the indexed item. Its ordinary fields
            // are the members of rdf:value and must precede rdf:type.
            uint32_t qualifier = detail::kInvalidXmpStructureNode;
            for (size_t i = begin; i < end; ++i) {
                const auto& child = tree.ordered_children[i];
                if (child.local_name == detail::kXmpItemTypeQualifier) {
                    qualifier = child.node_index;
                    break;
                }
            }
            const bool qualified = qualifier
                                   != detail::kInvalidXmpStructureNode;
            if (qualified) {
                append_structure_indent(w, level);
                w->append("<rdf:value rdf:parseType=\"Resource\">\n");
            }
            for (size_t i = begin; i < end && !w->limit_hit; ++i) {
                if (tree.ordered_children[i].node_index == qualifier)
                    continue;
                if (!emit_structure_named_node(
                        store, tree, prefixes,
                        tree.ordered_children[i].node_index,
                        level + (qualified ? 1U : 0U), w,
                        allow_portable_scalar_values)) {
                    return false;
                }
            }
            if (qualified) {
                append_structure_indent(w, level);
                w->append("</rdf:value>\n");
                append_structure_indent(w, level);
                w->append("<rdf:type>");
                emit_structure_text(store,
                                    store.entry(tree.nodes[qualifier].entry),
                                    w);
                w->append("</rdf:type>\n");
            }
            return !w->limit_hit;
        }
        if (node.container_kind != XmpContainerKind::Bag
            && node.container_kind != XmpContainerKind::Seq
            && node.container_kind != XmpContainerKind::LangAlt) {
            return false;
        }

        const std::string_view container_name
            = node.container_kind == XmpContainerKind::Bag
                  ? std::string_view("Bag")
              : node.container_kind == XmpContainerKind::Seq
                  ? std::string_view("Seq")
                  : std::string_view("Alt");
        append_structure_indent(w, level);
        w->append("<rdf:");
        w->append(container_name);
        w->append(">\n");

        if (node.container_kind == XmpContainerKind::LangAlt) {
            for (size_t i = begin; i < end && !w->limit_hit; ++i) {
                const detail::XmpStructureChildRef& child
                    = tree.ordered_children[i];
                if (!detail::xmp_structure_language_is_default(child.language)) {
                    continue;
                }
                if (!emit_structure_array_item(store, tree, prefixes, child,
                                               node.container_kind, level + 1U,
                                               w,
                                               allow_portable_scalar_values)) {
                    return false;
                }
                break;
            }
        }
        for (size_t i = begin; i < end && !w->limit_hit; ++i) {
            const detail::XmpStructureChildRef& child = tree.ordered_children[i];
            if (node.container_kind == XmpContainerKind::LangAlt
                && detail::xmp_structure_language_is_default(child.language)) {
                continue;
            }
            if (!emit_structure_array_item(store, tree, prefixes, child,
                                           node.container_kind, level + 1U, w,
                                           allow_portable_scalar_values)) {
                return false;
            }
        }
        append_structure_indent(w, level);
        w->append("</rdf:");
        w->append(container_name);
        w->append(">\n");
        return !w->limit_hit;
    }

    static bool
    emit_structure_roots(const MetaStore& store,
                         const detail::XmpStructureTree& tree,
                         std::span<const std::string> prefixes,
                         uint32_t max_entries, uint32_t* emitted, SpanWriter* w,
                         bool allow_portable_scalar_values = false) noexcept
    {
        if (!emitted || !w)
            return false;
        for (size_t i = 0U; i < tree.nodes.size() && !w->limit_hit; ++i) {
            if (tree.nodes[i].parent_node != detail::kInvalidXmpStructureNode) {
                continue;
            }
            if (max_entries != 0U && *emitted >= max_entries) {
                w->limit_hit = true;
                return false;
            }
            if (!emit_structure_named_node(store, tree, prefixes,
                                           static_cast<uint32_t>(i), 2U, w,
                                           allow_portable_scalar_values)) {
                return false;
            }
            *emitted += 1U;
        }
        return !w->limit_hit;
    }

    // Fill unclaimed Dublin Core properties only after all explicit XMP and
    // IPTC providers have run. Never replace a localized description, append
    // a second creator, or revive an explicitly deleted provider.
    static void collect_exif_editorial_fallbacks(
        const ByteArena& arena, std::span<const Entry> entries,
        const PortablePropertyClaimMap& claims,
        std::vector<PortableIndexedProperty>* indexed,
        std::vector<PortableLangAltProperty>* lang_alt) noexcept
    {
        struct Field final {
            uint16_t tag;
            uint16_t dataset;
            std::string_view name;
            const MetaValue* value = nullptr;
            bool blocked           = false;
            EntryId source_entry   = kInvalidEntryId;
        };
        std::array<Field, 3> fields = { {
            { 0x010EU, 120U, "description" },
            { 0x013BU, 80U, "creator" },
            { 0x8298U, 116U, "rights" },
        } };
        for (size_t entry_index = 0U; entry_index < entries.size();
             ++entry_index) {
            const Entry& e = entries[entry_index];
            if (any(e.flags, EntryFlags::Deleted)) {
                if (!any(e.flags, EntryFlags::Dirty)) {
                    continue;
                }
                if (e.key.kind == MetaKeyKind::XmpProperty
                    && arena_string(arena, e.key.data.xmp_property.schema_ns)
                           == kXmpNsDc) {
                    const std::string_view path
                        = arena_string(arena,
                                       e.key.data.xmp_property.property_path);
                    const std::string_view root
                        = path.substr(0U, path.find_first_of("[/"));
                    for (Field& field : fields) {
                        if (root == field.name) {
                            field.blocked = true;
                        }
                    }
                } else if (e.key.kind == MetaKeyKind::IptcDataset
                           && e.key.data.iptc_dataset.record == 2U) {
                    for (Field& field : fields) {
                        if (e.key.data.iptc_dataset.dataset == field.dataset) {
                            field.blocked = true;
                        }
                    }
                }
                continue;
            }
            if (e.key.kind != MetaKeyKind::ExifTag) {
                continue;
            }
            for (Field& field : fields) {
                if (e.key.data.exif_tag.tag != field.tag
                    || arena_string(arena, e.key.data.exif_tag.ifd) != "ifd0") {
                    continue;
                }
                std::string_view text;
                if (field.value
                    || any(e.flags,
                           EntryFlags::Truncated | EntryFlags::Unreadable)
                    || !detail::exif_text_view(arena, e.value, true, &text)
                    || text.find_first_not_of(" \t\r\n")
                           == std::string_view::npos) {
                    field.blocked = true;
                } else {
                    field.value = &e.value;
                    field.source_entry = static_cast<EntryId>(entry_index);
                }
            }
        }
        for (const Field& field : fields) {
            if (!field.value || field.blocked
                || claims.contains(PortablePropertyKey { "dc", field.name })) {
                continue;
            }
            if (field.name == "creator") {
                indexed->push_back({ "dc", field.name, 1U, 0U, field.value,
                                     PortableIndexedProperty::Container::Seq });
                indexed->back().order = field.source_entry;
            } else {
                PortableLangAltProperty item;
                item.prefix = "dc";
                item.base   = field.name;
                item.lang   = "x-default";
                item.order  = field.source_entry;
                item.value  = field.value;
                lang_alt->push_back(item);
            }
        }
    }

}  // namespace


XmpPortableProfile
detail::xmp_profile_for_existing_names(const MetaStore& store,
                                       bool* needs_original_xml) noexcept
{
    bool standard      = false;
    bool compatibility = false;
    bool scalar_iso    = false;
    for (const Entry& entry : store.entries()) {
        if (entry.key.kind != MetaKeyKind::XmpProperty
            || any(entry.flags, EntryFlags::Deleted))
            continue;
        const auto& key = entry.key.data.xmp_property;
        std::string_view prefix;
        if (!xmp_ns_to_portable_prefix(arena_string(store.arena(),
                                                    key.schema_ns),
                                       &prefix))
            continue;
        const auto path = arena_string(store.arena(), key.property_path);
        const auto root = path.substr(0U, path.find_first_of("/["));
        const auto standard_name
            = canonical_portable_property_name(prefix, root,
                                               XmpPortableProfile::Standard);
        if (standard_name != root)
            compatibility = true;
        else if (canonical_portable_property_name(prefix, root) != root)
            standard = true;
        if (standard && !needs_original_xml)
            break;
        // The standard spelling expects a sequence. The compatibility
        // spelling would rename this scalar to ISO.
        if (prefix == "exif" && path == "ISOSpeedRatings"
            && entry.value.kind == MetaValueKind::Text)
            scalar_iso = true;
    }
    if (needs_original_xml)
        *needs_original_xml = scalar_iso || (standard && compatibility);
    return standard ? XmpPortableProfile::Standard
                    : XmpPortableProfile::Compatibility;
}

bool
detail::xmp_prefix_equal_ignore_case(std::string_view a,
                                     std::string_view b) noexcept
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); ++i) {
        const char x = a[i], y = b[i];
        if ((x >= 'A' && x <= 'Z' ? x + ('a' - 'A') : x)
            != (y >= 'A' && y <= 'Z' ? y + ('a' - 'A') : y))
            return false;
    }
    return true;
}

bool
detail::xmp_prefix_shadows_standard(std::string_view prefix) noexcept
{
    if (prefix_is_xml_reserved(prefix)
        || xmp_prefix_equal_ignore_case(prefix, "x")
        || xmp_prefix_equal_ignore_case(prefix, "rdf"))
        return true;
    for (const auto& item : kKnownPortableNamespaces)
        if (xmp_prefix_equal_ignore_case(prefix, item.prefix))
            return true;
    return false;
}

const char* detail::validate_xmp_namespace_prefixes(
    std::span<const XmpNamespacePrefix> prefixes) noexcept
{
    if (prefixes.size() > kMaxXmpNamespacePrefixes)
        return "preferred namespace prefix count exceeds 64";

    for (size_t i = 0U; i < prefixes.size(); ++i) {
        const XmpNamespacePrefix& item = prefixes[i];
        if (item.uri.empty())
            return "preferred namespace URI is empty";
        if (item.uri.size() > kMaxXmpNamespaceUriBytes)
            return "preferred namespace URI exceeds 4096 bytes";
        if (!xmp_namespace_uri_is_xml_attr_safe(item.uri)
            || std::any_of(item.uri.begin(), item.uri.end(), [](char c) {
                   return c == ' ' || c == '\t' || c == '\r' || c == '\n';
               })) {
            return "preferred namespace URI is not XML-safe";
        }
        if (detail::xmp_structure_is_standard_namespace(item.uri))
            return "preferred namespace URI is a standard XML or XMP namespace";
        if (!detail::xmp_structure_namespace_is_custom(item.uri))
            return "preferred namespace URI is not a valid custom namespace";
        if (item.prefix.size() > kMaxXmpNamespacePrefixBytes)
            return "preferred namespace prefix exceeds 64 bytes";
        if (!is_simple_xmp_property_name(item.prefix))
            return "preferred namespace prefix is not an ASCII NCName";
        if (prefix_is_xml_reserved(item.prefix))
            return "preferred namespace prefix uses the reserved XML name";
        if (portable_prefix_is_standard(item.prefix))
            return "preferred namespace prefix is reserved by a standard namespace";

        for (size_t j = 0U; j < i; ++j) {
            if (prefixes[j].uri == item.uri)
                return "preferred namespace URI is duplicated";
            if (prefixes[j].prefix == item.prefix)
                return "preferred namespace prefix is duplicated";
        }
    }
    return nullptr;
}


static XmpDumpResult
dump_xmp_portable_impl(const MetaStore& store, std::span<std::byte> out,
                       const XmpPortableOptions& options,
                       std::span<detail::XmpScalarPatchSlot> patch_slots,
                       std::span<detail::ProjectionOutcome> outcomes = {},
                       detail::XmpIndexChanges* indices = nullptr) noexcept
{
    XmpDumpResult r;
    if (detail::validate_xmp_namespace_prefixes(options.preferred_prefixes)) {
        r.status = XmpDumpStatus::InvalidOptions;
        return r;
    }
    if (!outcomes.empty()) {
        std::fill(outcomes.begin(), outcomes.end(),
                  detail::ProjectionOutcome::Unmapped);
    }
    const auto aliases = options.include_existing_xmp
                             ? detail::equivalent_xmp_packet_entries(store)
                             : std::vector<EntryId> {};
    detail::XmpStructureTree structure_tree;
    r.status = prepare_portable_structures(store, out, options, aliases,
                                           &structure_tree);
    if (r.status != XmpDumpStatus::Ok)
        return r;
    PortableIptcRecordTree iptc_record_tree;
    r.status = prepare_portable_iptc_record_tree(store.arena(), store.entries(),
                                                 aliases, options,
                                                 &iptc_record_tree);
    if (r.status != XmpDumpStatus::Ok)
        return r;

    SpanWriter w(out, options.limits.max_output_bytes);
    w.portable_source     = &store;
    w.projection_outcomes = outcomes;
    w.profile             = options.profile;
    w.index_changes       = indices;

    std::vector<EntryId> structure_entry_ids;
    structure_entry_ids.reserve(structure_tree.nodes.size()
                                + iptc_record_tree.source_entries.size());
    for (const detail::XmpStructureNode& node : structure_tree.nodes)
        structure_entry_ids.push_back(node.entry);
    for (const EntryId id : iptc_record_tree.source_entries)
        structure_entry_ids.push_back(id);
    // The flat writer skips both declaration-owned entries and equivalent
    // copies of a complete packet. Neither affects the source store.
    for (size_t id = 0U; id < aliases.size(); ++id)
        if (aliases[id] != kInvalidEntryId)
            structure_entry_ids.push_back(static_cast<EntryId>(id));
    std::sort(structure_entry_ids.begin(), structure_entry_ids.end());
    structure_entry_ids.erase(std::unique(structure_entry_ids.begin(),
                                          structure_entry_ids.end()),
                              structure_entry_ids.end());
    w.declared_structure_entries = structure_entry_ids;

    for (detail::XmpScalarPatchSlot& slot : patch_slots) {
        slot.byte_offset  = 0U;
        slot.byte_width   = 0U;
        slot.matches      = 0U;
        slot.invalid_utf8 = false;
    }
    w.patch_slots = patch_slots;

    static constexpr std::array<XmpNsDecl, 12> kDecls = {
        XmpNsDecl { "xmp", kXmpNsXmp },
        XmpNsDecl { "tiff", kXmpNsTiff },
        XmpNsDecl { "exif", kXmpNsExif },
        XmpNsDecl { "aux", kXmpNsExifAux },
        XmpNsDecl { "dc", kXmpNsDc },
        XmpNsDecl { "pdf", kXmpNsPdf },
        XmpNsDecl { "crs", kXmpNsCrs },
        XmpNsDecl { "lr", kXmpNsLr },
        XmpNsDecl { "xmpMM", kXmpNsXmpMM },
        XmpNsDecl { "xmpRights", kXmpNsXmpRights },
        XmpNsDecl { "photoshop", kXmpNsPhotoshop },
        XmpNsDecl { "Iptc4xmpCore", kXmpNsIptc4xmpCore },
    };
    const ByteArena& arena          = store.arena();
    const std::span<const Entry> es = store.entries();

    std::vector<PortableCustomNsDecl> custom_decls;
    PortableNamespaceUse namespace_use;
    if (!collect_portable_namespaces(arena, es, options, structure_tree,
                                     iptc_record_tree.tree, structure_entry_ids,
                                     &namespace_use, &custom_decls)) {
        r.status = XmpDumpStatus::InvalidMetadata;
        return r;
    }
    if (!iptc_record_tree.tree.nodes.empty())
        namespace_use.mark("Iptc4xmpExt");
    w.path_overrides = namespace_use.overrides;

    std::vector<PortableExplicitStructuredLookup> explicit_structured_children;
    if (options.include_existing_xmp
        && !build_portable_explicit_structured_lookup(
            arena,
            std::span<const PortableCustomNsDecl>(custom_decls.data(),
                                                  custom_decls.size()),
            es, w.path_overrides, &explicit_structured_children)) {
        r.status = XmpDumpStatus::InvalidMetadata;
        return r;
    }
    w.explicit_structured_children
        = std::span<const PortableExplicitStructuredLookup>(
            explicit_structured_children.data(),
            explicit_structured_children.size());

    const bool emit_custom_structures
        = options.include_existing_xmp
          && options.existing_namespace_policy
                 == XmpExistingNamespacePolicy::PreserveCustom
          && !structure_tree.nodes.empty();
    std::vector<std::string> structure_uris;
    std::vector<std::string> structure_prefixes;
    if (emit_custom_structures
        && !build_structure_namespace_prefixes(
            structure_tree,
            std::span<const PortableCustomNsDecl>(custom_decls.data(),
                                                  custom_decls.size()),
            &structure_uris, &structure_prefixes)) {
        r.status = XmpDumpStatus::InvalidMetadata;
        return r;
    }
    std::vector<std::string> iptc_record_uris;
    std::vector<std::string> iptc_record_prefixes;
    if (!iptc_record_tree.tree.nodes.empty()
        && !build_structure_namespace_prefixes(
            iptc_record_tree.tree,
            std::span<const PortableCustomNsDecl>(custom_decls.data(),
                                                  custom_decls.size()),
            &iptc_record_uris, &iptc_record_prefixes)) {
        r.status = XmpDumpStatus::InvalidMetadata;
        return r;
    }

    std::vector<XmpNsDecl> decls;
    decls.reserve(kDecls.size() + custom_decls.size()
                  + structure_tree.namespaces.size());
    for (size_t i = 0; i < kDecls.size(); ++i) {
        decls.push_back(kDecls[i]);
    }
    bool uses_exif_ex = namespace_use.used("exifEX");
    if (options.profile == XmpPortableProfile::Standard
        && options.include_existing_xmp) {
        for (const Entry& entry : es) {
            if (any(entry.flags, EntryFlags::Deleted)
                || entry.key.kind != MetaKeyKind::XmpProperty
                || arena_string(arena, entry.key.data.xmp_property.schema_ns)
                       != kXmpNsExif) {
                continue;
            }
            const auto path
                = arena_string(arena,
                               entry.key.data.xmp_property.property_path);
            if (path == "ISO" || path == "ISOSpeedRatings") {
                uses_exif_ex = true;
                break;
            }
        }
    }
    if (options.include_exif) {
        for (const Entry& entry : es) {
            if (!any(entry.flags, EntryFlags::Deleted)
                && entry.key.kind == MetaKeyKind::ExifTag
                && (portable_exif_ex_identity_tag(entry.key.data.exif_tag.tag)
                    || detail::environment_tag(entry.key.data.exif_tag.tag)
                    || entry.key.data.exif_tag.tag == 0xa500U
                    || detail::composite_tag(entry.key.data.exif_tag.tag)
                    || detail::development_correction_tag(
                        entry.key.data.exif_tag.tag)
                    || (entry.key.data.exif_tag.tag >= 0x8830U
                        && entry.key.data.exif_tag.tag <= 0x8835U)
                    || (options.profile == XmpPortableProfile::Standard
                        && entry.key.data.exif_tag.tag == 0x8827U))
                && arena_string(arena, entry.key.data.exif_tag.ifd)
                       == "exififd")
                uses_exif_ex = true;
        }
    }
    if (uses_exif_ex)
        decls.push_back(XmpNsDecl { "exifEX", kXmpNsExifEX });
    // Preserve the declaration order of existing portable packets.
    for (std::string_view prefix :
         { "plus", "dng", "xmpBJ", "xmpDM", "Iptc4xmpExt", "xmpTPg", "stDim",
           "stEvt", "stFnt", "stJob", "stMfs", "stRef", "stVer", "xmpG" }) {
        if (namespace_use.used(prefix)) {
            for (const auto& decl : kKnownPortableNamespaces)
                if (decl.prefix == prefix)
                    decls.push_back(decl);
        }
    }
    for (size_t i = 0; i < custom_decls.size(); ++i) {
        if (!ensure_portable_ns_decl(&decls, custom_decls[i].prefix,
                                     custom_decls[i].uri)) {
            r.status = XmpDumpStatus::InvalidMetadata;
            return r;
        }
    }
    if (emit_custom_structures) {
        for (size_t i = 0U; i < structure_uris.size(); ++i) {
            if (!ensure_portable_ns_decl(&decls, structure_prefixes[i],
                                         structure_uris[i])) {
                r.status = XmpDumpStatus::InvalidMetadata;
                return r;
            }
        }
    }
    w.patch_namespaces = decls;
    emit_xmp_packet_begin(&w, decls, namespace_use.subject);

    std::vector<PortableIndexedProperty> indexed;
    indexed.reserve(128);
    std::vector<PortableLangAltProperty> lang_alt;
    lang_alt.reserve(64);
    std::vector<PortableStructuredProperty> structured;
    structured.reserve(64);
    std::vector<PortableStructuredLangAltProperty> structured_lang_alt;
    structured_lang_alt.reserve(64);
    std::vector<PortableStructuredIndexedProperty> structured_indexed;
    structured_indexed.reserve(64);
    std::vector<PortableStructuredNestedProperty> structured_nested;
    structured_nested.reserve(64);
    std::vector<PortableStructuredNestedLangAltProperty>
        structured_nested_lang_alt;
    structured_nested_lang_alt.reserve(64);
    std::vector<PortableStructuredNestedIndexedProperty>
        structured_nested_indexed;
    structured_nested_indexed.reserve(64);
    std::vector<PortableIndexedStructuredProperty> indexed_structured;
    indexed_structured.reserve(64);
    std::vector<PortableIndexedStructuredLangAltProperty>
        indexed_structured_lang_alt;
    indexed_structured_lang_alt.reserve(64);
    std::vector<PortableIndexedStructuredNestedProperty>
        indexed_structured_nested;
    indexed_structured_nested.reserve(64);
    std::vector<PortableIndexedStructuredNestedLangAltProperty>
        indexed_structured_nested_lang_alt;
    indexed_structured_nested_lang_alt.reserve(64);
    std::vector<PortableIndexedStructuredNestedIndexedProperty>
        indexed_structured_nested_indexed;
    indexed_structured_nested_indexed.reserve(64);
    std::vector<PortableIndexedStructuredDeepNestedProperty>
        indexed_structured_deep_nested;
    indexed_structured_deep_nested.reserve(64);
    std::vector<PortableIndexedStructuredIndexedNestedProperty>
        indexed_structured_indexed_nested;
    indexed_structured_indexed_nested.reserve(64);
    std::vector<PortableIndexedStructuredIndexedProperty>
        indexed_structured_indexed;
    indexed_structured_indexed.reserve(64);
    PortablePropertyClaimMap claims;
    claims.reserve(256);
    if (options.include_iptc)
        claims.iptc_views = detail::portable_iptc_utf8_views(store);
    PortableExistingXmpPathIndex existing_xmp_paths;
    if (!w.projection_outcomes.empty()) {
        claims.existing_xmp_paths = &existing_xmp_paths;
        w.tracked_claims          = &claims;
    }
    PortableLangAltClaimOwnerMap lang_alt_claims;
    lang_alt_claims.reserve(128);
    PortableStructuredChildClaimMap structured_child_claims;
    structured_child_claims.reserve(128);
    PortableIndexedStructuredChildClaimMap indexed_structured_child_claims;
    indexed_structured_child_claims.reserve(128);
    PortableStructuredLangAltClaimOwnerMap structured_lang_alt_claims;
    structured_lang_alt_claims.reserve(128);
    PortableIndexedStructuredLangAltClaimOwnerMap
        indexed_structured_lang_alt_claims;
    indexed_structured_lang_alt_claims.reserve(128);
    PortableStructuredNestedChildClaimMap structured_nested_child_claims;
    structured_nested_child_claims.reserve(128);
    PortableIndexedStructuredNestedChildClaimMap
        indexed_structured_nested_child_claims;
    indexed_structured_nested_child_claims.reserve(128);
    PortableStructuredNestedClaimOwnerMap structured_nested_claims;
    structured_nested_claims.reserve(128);
    PortableStructuredNestedLangAltClaimOwnerMap
        structured_nested_lang_alt_claims;
    structured_nested_lang_alt_claims.reserve(128);
    PortableIndexedStructuredNestedClaimOwnerMap indexed_structured_nested_claims;
    indexed_structured_nested_claims.reserve(128);
    PortableIndexedStructuredNestedLangAltClaimOwnerMap
        indexed_structured_nested_lang_alt_claims;
    indexed_structured_nested_lang_alt_claims.reserve(128);
    PortableIndexedStructuredDeepNestedClaimOwnerMap
        indexed_structured_deep_nested_claims;
    indexed_structured_deep_nested_claims.reserve(128);
    PortableIndexedStructuredIndexedNestedChildClaimMap
        indexed_structured_indexed_nested_child_claims;
    indexed_structured_indexed_nested_child_claims.reserve(128);
    PortableIndexedStructuredIndexedNestedClaimOwnerMap
        indexed_structured_indexed_nested_claims;
    indexed_structured_indexed_nested_claims.reserve(128);
    PortablePropertyGeneratedShapeSet generated_keys;
    PortableGeneratedLangAltKeySet generated_lang_alt;
    if (options.include_existing_xmp
        && options.existing_standard_namespace_policy
               == XmpExistingStandardNamespacePolicy::CanonicalizeManaged) {
        generated_keys.reserve(256);
        generated_lang_alt.reserve(64);
        collect_generated_portable_property_keys(arena, es, options, claims,
                                                 &generated_keys,
                                                 &generated_lang_alt);
    }

    uint32_t emitted    = 0;

    if (options.conflict_policy == XmpConflictPolicy::ExistingWins) {
        emit_portable_pass(
            PortablePassKind::ExistingXmp, arena,
            std::span<const PortableCustomNsDecl>(custom_decls.data(),
                                                  custom_decls.size()),
            es, options, &generated_keys, &generated_lang_alt, &w, &claims,
            &lang_alt_claims, &structured_child_claims,
            &indexed_structured_child_claims, &structured_lang_alt_claims,
            &indexed_structured_lang_alt_claims,
            &structured_nested_child_claims,
            &indexed_structured_nested_child_claims, &structured_nested_claims,
            &structured_nested_lang_alt_claims,
            &indexed_structured_nested_claims,
            &indexed_structured_nested_lang_alt_claims,
            &indexed_structured_deep_nested_claims,
            &indexed_structured_indexed_nested_child_claims,
            &indexed_structured_indexed_nested_claims, &indexed, &lang_alt,
            &structured, &structured_lang_alt, &structured_indexed,
            &structured_nested, &structured_nested_lang_alt,
            &structured_nested_indexed, &indexed_structured,
            &indexed_structured_lang_alt, &indexed_structured_nested,
            &indexed_structured_nested_lang_alt,
            &indexed_structured_nested_indexed, &indexed_structured_deep_nested,
            &indexed_structured_indexed_nested, &indexed_structured_indexed,
            &emitted);
        emit_portable_pass(
            PortablePassKind::Exif, arena,
            std::span<const PortableCustomNsDecl>(custom_decls.data(),
                                                  custom_decls.size()),
            es, options, &generated_keys, &generated_lang_alt, &w, &claims,
            &lang_alt_claims, &structured_child_claims,
            &indexed_structured_child_claims, &structured_lang_alt_claims,
            &indexed_structured_lang_alt_claims,
            &structured_nested_child_claims,
            &indexed_structured_nested_child_claims, &structured_nested_claims,
            &structured_nested_lang_alt_claims,
            &indexed_structured_nested_claims,
            &indexed_structured_nested_lang_alt_claims,
            &indexed_structured_deep_nested_claims,
            &indexed_structured_indexed_nested_child_claims,
            &indexed_structured_indexed_nested_claims, &indexed, &lang_alt,
            &structured, &structured_lang_alt, &structured_indexed,
            &structured_nested, &structured_nested_lang_alt,
            &structured_nested_indexed, &indexed_structured,
            &indexed_structured_lang_alt, &indexed_structured_nested,
            &indexed_structured_nested_lang_alt,
            &indexed_structured_nested_indexed, &indexed_structured_deep_nested,
            &indexed_structured_indexed_nested, &indexed_structured_indexed,
            &emitted);
        emit_portable_pass(
            PortablePassKind::ExifXmpAlias, arena,
            std::span<const PortableCustomNsDecl>(custom_decls.data(),
                                                  custom_decls.size()),
            es, options, &generated_keys, &generated_lang_alt, &w, &claims,
            &lang_alt_claims, &structured_child_claims,
            &indexed_structured_child_claims, &structured_lang_alt_claims,
            &indexed_structured_lang_alt_claims,
            &structured_nested_child_claims,
            &indexed_structured_nested_child_claims, &structured_nested_claims,
            &structured_nested_lang_alt_claims,
            &indexed_structured_nested_claims,
            &indexed_structured_nested_lang_alt_claims,
            &indexed_structured_deep_nested_claims,
            &indexed_structured_indexed_nested_child_claims,
            &indexed_structured_indexed_nested_claims, &indexed, &lang_alt,
            &structured, &structured_lang_alt, &structured_indexed,
            &structured_nested, &structured_nested_lang_alt,
            &structured_nested_indexed, &indexed_structured,
            &indexed_structured_lang_alt, &indexed_structured_nested,
            &indexed_structured_nested_lang_alt,
            &indexed_structured_nested_indexed, &indexed_structured_deep_nested,
            &indexed_structured_indexed_nested, &indexed_structured_indexed,
            &emitted);
        emit_portable_pass(
            PortablePassKind::Iptc, arena,
            std::span<const PortableCustomNsDecl>(custom_decls.data(),
                                                  custom_decls.size()),
            es, options, &generated_keys, &generated_lang_alt, &w, &claims,
            &lang_alt_claims, &structured_child_claims,
            &indexed_structured_child_claims, &structured_lang_alt_claims,
            &indexed_structured_lang_alt_claims,
            &structured_nested_child_claims,
            &indexed_structured_nested_child_claims, &structured_nested_claims,
            &structured_nested_lang_alt_claims,
            &indexed_structured_nested_claims,
            &indexed_structured_nested_lang_alt_claims,
            &indexed_structured_deep_nested_claims,
            &indexed_structured_indexed_nested_child_claims,
            &indexed_structured_indexed_nested_claims, &indexed, &lang_alt,
            &structured, &structured_lang_alt, &structured_indexed,
            &structured_nested, &structured_nested_lang_alt,
            &structured_nested_indexed, &indexed_structured,
            &indexed_structured_lang_alt, &indexed_structured_nested,
            &indexed_structured_nested_lang_alt,
            &indexed_structured_nested_indexed, &indexed_structured_deep_nested,
            &indexed_structured_indexed_nested, &indexed_structured_indexed,
            &emitted);
    } else if (options.conflict_policy == XmpConflictPolicy::GeneratedWins) {
        emit_portable_pass(
            PortablePassKind::Exif, arena,
            std::span<const PortableCustomNsDecl>(custom_decls.data(),
                                                  custom_decls.size()),
            es, options, &generated_keys, &generated_lang_alt, &w, &claims,
            &lang_alt_claims, &structured_child_claims,
            &indexed_structured_child_claims, &structured_lang_alt_claims,
            &indexed_structured_lang_alt_claims,
            &structured_nested_child_claims,
            &indexed_structured_nested_child_claims, &structured_nested_claims,
            &structured_nested_lang_alt_claims,
            &indexed_structured_nested_claims,
            &indexed_structured_nested_lang_alt_claims,
            &indexed_structured_deep_nested_claims,
            &indexed_structured_indexed_nested_child_claims,
            &indexed_structured_indexed_nested_claims, &indexed, &lang_alt,
            &structured, &structured_lang_alt, &structured_indexed,
            &structured_nested, &structured_nested_lang_alt,
            &structured_nested_indexed, &indexed_structured,
            &indexed_structured_lang_alt, &indexed_structured_nested,
            &indexed_structured_nested_lang_alt,
            &indexed_structured_nested_indexed, &indexed_structured_deep_nested,
            &indexed_structured_indexed_nested, &indexed_structured_indexed,
            &emitted);
        emit_portable_pass(
            PortablePassKind::ExifXmpAlias, arena,
            std::span<const PortableCustomNsDecl>(custom_decls.data(),
                                                  custom_decls.size()),
            es, options, &generated_keys, &generated_lang_alt, &w, &claims,
            &lang_alt_claims, &structured_child_claims,
            &indexed_structured_child_claims, &structured_lang_alt_claims,
            &indexed_structured_lang_alt_claims,
            &structured_nested_child_claims,
            &indexed_structured_nested_child_claims, &structured_nested_claims,
            &structured_nested_lang_alt_claims,
            &indexed_structured_nested_claims,
            &indexed_structured_nested_lang_alt_claims,
            &indexed_structured_deep_nested_claims,
            &indexed_structured_indexed_nested_child_claims,
            &indexed_structured_indexed_nested_claims, &indexed, &lang_alt,
            &structured, &structured_lang_alt, &structured_indexed,
            &structured_nested, &structured_nested_lang_alt,
            &structured_nested_indexed, &indexed_structured,
            &indexed_structured_lang_alt, &indexed_structured_nested,
            &indexed_structured_nested_lang_alt,
            &indexed_structured_nested_indexed, &indexed_structured_deep_nested,
            &indexed_structured_indexed_nested, &indexed_structured_indexed,
            &emitted);
        emit_portable_pass(
            PortablePassKind::Iptc, arena,
            std::span<const PortableCustomNsDecl>(custom_decls.data(),
                                                  custom_decls.size()),
            es, options, &generated_keys, &generated_lang_alt, &w, &claims,
            &lang_alt_claims, &structured_child_claims,
            &indexed_structured_child_claims, &structured_lang_alt_claims,
            &indexed_structured_lang_alt_claims,
            &structured_nested_child_claims,
            &indexed_structured_nested_child_claims, &structured_nested_claims,
            &structured_nested_lang_alt_claims,
            &indexed_structured_nested_claims,
            &indexed_structured_nested_lang_alt_claims,
            &indexed_structured_deep_nested_claims,
            &indexed_structured_indexed_nested_child_claims,
            &indexed_structured_indexed_nested_claims, &indexed, &lang_alt,
            &structured, &structured_lang_alt, &structured_indexed,
            &structured_nested, &structured_nested_lang_alt,
            &structured_nested_indexed, &indexed_structured,
            &indexed_structured_lang_alt, &indexed_structured_nested,
            &indexed_structured_nested_lang_alt,
            &indexed_structured_nested_indexed, &indexed_structured_deep_nested,
            &indexed_structured_indexed_nested, &indexed_structured_indexed,
            &emitted);
        emit_portable_pass(
            PortablePassKind::ExistingXmp, arena,
            std::span<const PortableCustomNsDecl>(custom_decls.data(),
                                                  custom_decls.size()),
            es, options, &generated_keys, &generated_lang_alt, &w, &claims,
            &lang_alt_claims, &structured_child_claims,
            &indexed_structured_child_claims, &structured_lang_alt_claims,
            &indexed_structured_lang_alt_claims,
            &structured_nested_child_claims,
            &indexed_structured_nested_child_claims, &structured_nested_claims,
            &structured_nested_lang_alt_claims,
            &indexed_structured_nested_claims,
            &indexed_structured_nested_lang_alt_claims,
            &indexed_structured_deep_nested_claims,
            &indexed_structured_indexed_nested_child_claims,
            &indexed_structured_indexed_nested_claims, &indexed, &lang_alt,
            &structured, &structured_lang_alt, &structured_indexed,
            &structured_nested, &structured_nested_lang_alt,
            &structured_nested_indexed, &indexed_structured,
            &indexed_structured_lang_alt, &indexed_structured_nested,
            &indexed_structured_nested_lang_alt,
            &indexed_structured_nested_indexed, &indexed_structured_deep_nested,
            &indexed_structured_indexed_nested, &indexed_structured_indexed,
            &emitted);
    } else {
        emit_portable_pass(
            PortablePassKind::Exif, arena,
            std::span<const PortableCustomNsDecl>(custom_decls.data(),
                                                  custom_decls.size()),
            es, options, &generated_keys, &generated_lang_alt, &w, &claims,
            &lang_alt_claims, &structured_child_claims,
            &indexed_structured_child_claims, &structured_lang_alt_claims,
            &indexed_structured_lang_alt_claims,
            &structured_nested_child_claims,
            &indexed_structured_nested_child_claims, &structured_nested_claims,
            &structured_nested_lang_alt_claims,
            &indexed_structured_nested_claims,
            &indexed_structured_nested_lang_alt_claims,
            &indexed_structured_deep_nested_claims,
            &indexed_structured_indexed_nested_child_claims,
            &indexed_structured_indexed_nested_claims, &indexed, &lang_alt,
            &structured, &structured_lang_alt, &structured_indexed,
            &structured_nested, &structured_nested_lang_alt,
            &structured_nested_indexed, &indexed_structured,
            &indexed_structured_lang_alt, &indexed_structured_nested,
            &indexed_structured_nested_lang_alt,
            &indexed_structured_nested_indexed, &indexed_structured_deep_nested,
            &indexed_structured_indexed_nested, &indexed_structured_indexed,
            &emitted);
        emit_portable_pass(
            PortablePassKind::ExifXmpAlias, arena,
            std::span<const PortableCustomNsDecl>(custom_decls.data(),
                                                  custom_decls.size()),
            es, options, &generated_keys, &generated_lang_alt, &w, &claims,
            &lang_alt_claims, &structured_child_claims,
            &indexed_structured_child_claims, &structured_lang_alt_claims,
            &indexed_structured_lang_alt_claims,
            &structured_nested_child_claims,
            &indexed_structured_nested_child_claims, &structured_nested_claims,
            &structured_nested_lang_alt_claims,
            &indexed_structured_nested_claims,
            &indexed_structured_nested_lang_alt_claims,
            &indexed_structured_deep_nested_claims,
            &indexed_structured_indexed_nested_child_claims,
            &indexed_structured_indexed_nested_claims, &indexed, &lang_alt,
            &structured, &structured_lang_alt, &structured_indexed,
            &structured_nested, &structured_nested_lang_alt,
            &structured_nested_indexed, &indexed_structured,
            &indexed_structured_lang_alt, &indexed_structured_nested,
            &indexed_structured_nested_lang_alt,
            &indexed_structured_nested_indexed, &indexed_structured_deep_nested,
            &indexed_structured_indexed_nested, &indexed_structured_indexed,
            &emitted);
        emit_portable_pass(
            PortablePassKind::ExistingXmp, arena,
            std::span<const PortableCustomNsDecl>(custom_decls.data(),
                                                  custom_decls.size()),
            es, options, &generated_keys, &generated_lang_alt, &w, &claims,
            &lang_alt_claims, &structured_child_claims,
            &indexed_structured_child_claims, &structured_lang_alt_claims,
            &indexed_structured_lang_alt_claims,
            &structured_nested_child_claims,
            &indexed_structured_nested_child_claims, &structured_nested_claims,
            &structured_nested_lang_alt_claims,
            &indexed_structured_nested_claims,
            &indexed_structured_nested_lang_alt_claims,
            &indexed_structured_deep_nested_claims,
            &indexed_structured_indexed_nested_child_claims,
            &indexed_structured_indexed_nested_claims, &indexed, &lang_alt,
            &structured, &structured_lang_alt, &structured_indexed,
            &structured_nested, &structured_nested_lang_alt,
            &structured_nested_indexed, &indexed_structured,
            &indexed_structured_lang_alt, &indexed_structured_nested,
            &indexed_structured_nested_lang_alt,
            &indexed_structured_nested_indexed, &indexed_structured_deep_nested,
            &indexed_structured_indexed_nested, &indexed_structured_indexed,
            &emitted);
        emit_portable_pass(
            PortablePassKind::Iptc, arena,
            std::span<const PortableCustomNsDecl>(custom_decls.data(),
                                                  custom_decls.size()),
            es, options, &generated_keys, &generated_lang_alt, &w, &claims,
            &lang_alt_claims, &structured_child_claims,
            &indexed_structured_child_claims, &structured_lang_alt_claims,
            &indexed_structured_lang_alt_claims,
            &structured_nested_child_claims,
            &indexed_structured_nested_child_claims, &structured_nested_claims,
            &structured_nested_lang_alt_claims,
            &indexed_structured_nested_claims,
            &indexed_structured_nested_lang_alt_claims,
            &indexed_structured_deep_nested_claims,
            &indexed_structured_indexed_nested_child_claims,
            &indexed_structured_indexed_nested_claims, &indexed, &lang_alt,
            &structured, &structured_lang_alt, &structured_indexed,
            &structured_nested, &structured_nested_lang_alt,
            &structured_nested_indexed, &indexed_structured,
            &indexed_structured_lang_alt, &indexed_structured_nested,
            &indexed_structured_nested_lang_alt,
            &indexed_structured_nested_indexed, &indexed_structured_deep_nested,
            &indexed_structured_indexed_nested, &indexed_structured_indexed,
            &emitted);
    }

    if (options.include_exif && !w.limit_hit) {
        collect_exif_editorial_fallbacks(arena, es, claims, &indexed,
                                         &lang_alt);
    }

    // Structural leaves are outside the scalar patch contract.
    w.patch_slots = {};
    emit_portable_lang_alt_groups(&w, arena, &lang_alt,
                                  options.limits.max_entries, &emitted);
    emit_portable_indexed_groups(&w, arena, &indexed,
                                 options.limits.max_entries, &emitted);
    emit_portable_structured_groups(&w, arena, &structured,
                                    &structured_lang_alt, &structured_indexed,
                                    &structured_nested,
                                    &structured_nested_lang_alt,
                                    &structured_nested_indexed,
                                    options.limits.max_entries, &emitted);
    emit_portable_indexed_structured_groups(
        &w, arena, &indexed_structured, &indexed_structured_lang_alt,
        &indexed_structured_nested, &indexed_structured_nested_lang_alt,
        &indexed_structured_nested_indexed, &indexed_structured_deep_nested,
        &indexed_structured_indexed_nested, &indexed_structured_indexed,
        options.limits.max_entries, &emitted);

    if (!w.projection_outcomes.empty()) {
        for (const EntryId id : iptc_record_tree.filtered)
            w.record_projection(id, detail::ProjectionOutcome::Filtered);
    }
    if (!iptc_record_tree.tree.nodes.empty() && !w.limit_hit) {
        if (!emit_structure_roots(
                store, iptc_record_tree.tree,
                std::span<const std::string>(iptc_record_prefixes.data(),
                                             iptc_record_prefixes.size()),
                options.limits.max_entries, &emitted, &w, true)) {
            w.limit_hit = true;
        } else if (!w.projection_outcomes.empty()) {
            for (const detail::XmpStructureNode& node :
                 iptc_record_tree.tree.nodes) {
                w.record_projection(node.entry,
                                    detail::ProjectionOutcome::Emitted);
            }
            for (const PortableIptcRecordDuplicate& duplicate :
                 iptc_record_tree.duplicates) {
                if (duplicate.entry < es.size()
                    && duplicate.representative_entry < es.size()) {
                    w.record_projection(
                        duplicate.entry,
                        portable_values_same_meaning(
                            arena, es[duplicate.representative_entry],
                            es[duplicate.entry])
                            ? detail::ProjectionOutcome::Equivalent
                            : detail::ProjectionOutcome::Conflict);
                }
            }
        }
    }

    if (emit_custom_structures && !w.limit_hit) {
        if (!emit_structure_roots(
                store, structure_tree,
                std::span<const std::string>(structure_prefixes.data(),
                                             structure_prefixes.size()),
                options.limits.max_entries, &emitted, &w)) {
            w.limit_hit = true;
        } else if (!w.projection_outcomes.empty()) {
            for (const detail::XmpStructureNode& node : structure_tree.nodes)
                w.record_projection(node.entry,
                                    detail::ProjectionOutcome::Emitted);
        }
    }

    if (!w.projection_outcomes.empty()) {
        if (claims.check_iptc_groups)
            record_iptc_groups(&w, arena, es, claims, indexed, lang_alt);
        if (options.include_exif && claims.check_lens_group)
            record_lens_claim(store, claims, &w);
        if (existing_xmp_paths.contains({ kXmpNsExif, "Flash/Fired" })
            || existing_xmp_paths.contains({ kXmpNsExif, "Flash/exif:Fired" }))
            record_flash_claim(arena, es, claims, &w);
        for (const auto& path : existing_xmp_paths) {
            const auto& group      = path.second.repeated;
            EntryId representative = kInvalidEntryId;
            for (const EntryId id : group) {
                const auto outcome = w.projection_outcomes[id];
                if (outcome == detail::ProjectionOutcome::Emitted) {
                    representative = id;
                    break;
                }
                if (outcome == detail::ProjectionOutcome::Equivalent
                    && representative == kInvalidEntryId)
                    representative = id;
            }
            if (representative == kInvalidEntryId
                || representative >= es.size())
                continue;
            for (const EntryId entry : group) {
                if (entry == representative || entry >= es.size()
                    || entry >= w.projection_outcomes.size()
                    || w.projection_outcomes[entry]
                           != detail::ProjectionOutcome::Unmapped)
                    continue;
                w.record_projection(entry,
                                    portable_values_same_meaning(
                                        arena, es[representative], es[entry])
                                        ? detail::ProjectionOutcome::Equivalent
                                        : detail::ProjectionOutcome::Conflict);
            }
        }
    }

    if (!outcomes.empty()) {
        for (size_t id = 0U; id < aliases.size(); ++id) {
            if (aliases[id] == kInvalidEntryId)
                continue;
            const auto source = outcomes[aliases[id]];
            outcomes[id]      = source == detail::ProjectionOutcome::Emitted
                                    ? detail::ProjectionOutcome::Equivalent
                                    : source;
        }
    }
    emit_xmp_packet_end(&w);

    r.entries        = emitted;
    r.text_sanitized = w.text_sanitized;
    if (w.limit_hit) {
        r.status = XmpDumpStatus::LimitExceeded;
    } else if (w.needed > static_cast<uint64_t>(out.size())) {
        r.status = XmpDumpStatus::OutputTruncated;
    } else {
        r.status = XmpDumpStatus::Ok;
    }

    r.written = (w.written < w.needed) ? w.written : w.needed;
    r.needed  = w.needed;
    return r;
}


XmpDumpResult
dump_xmp_portable(const MetaStore& store, std::span<std::byte> out,
                  const XmpPortableOptions& options) noexcept
{
    return dump_xmp_portable_impl(store, out, options, {});
}

namespace {

    static bool xmp_editing_root_kind(
        std::string_view prefix, std::string_view root,
        detail::XmpStructuredEditScopeKind* kind) noexcept
    {
        if (!kind)
            return false;
        PortablePropertyShape required = PortablePropertyShape::Scalar;
        if (!standard_existing_xmp_required_base_shape(prefix, root,
                                                       &required))
            return false;
        if (prefix == "Iptc4xmpCore"
            && (root == "CreatorContactInfo" || root == "LocationCreated")
            && required == PortablePropertyShape::Structured) {
            *kind = detail::XmpStructuredEditScopeKind::CoreStructure;
            return true;
        }
        if (prefix == "Iptc4xmpExt" && root == "LocationShown"
            && required == PortablePropertyShape::StructuredIndexed) {
            *kind = detail::XmpStructuredEditScopeKind::StructuredArray;
            return true;
        }
        if (prefix == "plus" && root == "Licensee"
            && required == PortablePropertyShape::StructuredIndexed) {
            *kind = detail::XmpStructuredEditScopeKind::StructuredArray;
            return true;
        }
        if (((prefix == "dc"
              && (root == "title" || root == "description" || root == "rights"))
             || (prefix == "xmpRights" && root == "UsageTerms"))
            && required == PortablePropertyShape::LangAlt) {
            *kind = detail::XmpStructuredEditScopeKind::LangAlt;
            return true;
        }
        if (prefix == "xmpRights" && root == "Owner"
            && required == PortablePropertyShape::Indexed) {
            *kind = detail::XmpStructuredEditScopeKind::IndexedTextArray;
            return true;
        }
        return false;
    }

    static bool xmp_editing_indices_are_canonical(
        std::string_view path) noexcept
    {
        for (size_t i = 0U; i < path.size(); ++i) {
            if (path[i] != '[')
                continue;
            if (i + 1U < path.size() && path[i + 1U] == '@') {
                const size_t close = path.find(']', i + 2U);
                if (close == std::string_view::npos)
                    return false;
                i = close;
                continue;
            }
            const size_t close = path.find(']', i + 1U);
            if (close == std::string_view::npos || close == i + 1U
                || path[i + 1U] < '1' || path[i + 1U] > '9')
                return false;
            uint32_t index = 0U;
            for (size_t digit = i + 1U; digit < close; ++digit) {
                const char c = path[digit];
                if (c < '0' || c > '9')
                    return false;
                const uint32_t next = index * 10U
                                      + static_cast<uint32_t>(c - '0');
                if (next > kMetadataXmpEditingMaxArrayIndex)
                    return false;
                index = next;
            }
            i = close;
        }
        return true;
    }

    static std::string_view xmp_editing_shape_path(
        std::string_view path,
        detail::XmpStructuredEditLeafShape shape) noexcept
    {
        if (shape == detail::XmpStructuredEditLeafShape::Scalar)
            return path;
        const size_t selector
            = shape == detail::XmpStructuredEditLeafShape::LangAlt
                  ? path.rfind("[@xml:lang=")
                  : path.rfind('[');
        return selector == std::string_view::npos
                   ? std::string_view {}
                   : path.substr(0U, selector);
    }

    static bool xmp_editing_component_is_canonical(
        std::string_view prefix, std::string_view base,
        std::string_view component,
        detail::XmpStructuredEditLeafShape shape) noexcept
    {
        std::string_view raw_prefix;
        std::string_view raw_name;
        if (!split_qualified_xmp_property_name(component, &raw_prefix,
                                               &raw_name)
            || raw_prefix == prefix)
            return false;
        std::string_view portable_prefix;
        std::string_view portable_name;
        bool normalized = false;
        if (!resolve_existing_xmp_structured_child_to_portable(
                prefix, base, component, &portable_prefix, &portable_name,
                &normalized)
            || portable_name != raw_name)
            return false;
        const PortableStructuredChildShape child_shape
            = shape == detail::XmpStructuredEditLeafShape::Scalar
                  ? PortableStructuredChildShape::Scalar
              : shape == detail::XmpStructuredEditLeafShape::Indexed
                  ? PortableStructuredChildShape::Indexed
                  : PortableStructuredChildShape::LangAlt;
        if (!standard_existing_xmp_structured_child_accepts_shape(
                prefix, base, portable_prefix, portable_name, child_shape,
                false))
            return false;
        PortableStructuredChildShape declared_shape
            = PortableStructuredChildShape::Scalar;
        const bool declared
            = standard_existing_xmp_required_structured_child_shape(
                prefix, base, portable_prefix, portable_name, &declared_shape,
                false);
        if ((!raw_prefix.empty() && !declared)
            || (normalized && raw_prefix.empty()))
            return false;
        return true;
    }

    static bool xmp_editing_nested_is_canonical(
        std::string_view prefix, std::string_view base,
        std::string_view child, std::string_view grandchild,
        detail::XmpStructuredEditLeafShape shape) noexcept
    {
        std::string_view child_raw_prefix;
        std::string_view child_raw_name;
        std::string_view grandchild_raw_prefix;
        std::string_view grandchild_raw_name;
        if (!split_qualified_xmp_property_name(
                child, &child_raw_prefix, &child_raw_name)
            || !split_qualified_xmp_property_name(
                grandchild, &grandchild_raw_prefix, &grandchild_raw_name)
            || !child_raw_prefix.empty() || !grandchild_raw_prefix.empty())
            return false;
        std::string_view child_prefix;
        std::string_view child_name;
        bool child_normalized = false;
        if (!resolve_existing_xmp_structured_child_to_portable(
                prefix, base, child, &child_prefix, &child_name,
                &child_normalized)
            || child_normalized || child_prefix != prefix)
            return false;
        PortableStructuredChildShape child_shape
            = PortableStructuredChildShape::Scalar;
        const bool has_required_child_shape
            = standard_existing_xmp_required_structured_child_shape(
                prefix, base, child_prefix, child_name, &child_shape, false);
        if ((has_required_child_shape
             && child_shape != PortableStructuredChildShape::Resource)
            || !standard_existing_xmp_structured_child_accepts_shape(
                prefix, base, child_prefix, child_name,
                PortableStructuredChildShape::Resource, false))
            return false;
        std::string_view grandchild_prefix;
        std::string_view grandchild_name;
        bool grandchild_normalized = false;
        if (!resolve_existing_xmp_nested_grandchild_to_portable(
                prefix, base, child_prefix, child_name, grandchild,
                &grandchild_prefix, &grandchild_name, &grandchild_normalized)
            || grandchild_normalized || grandchild_prefix != prefix)
            return false;
        PortableStructuredChildShape required_shape
            = PortableStructuredChildShape::Scalar;
        const bool has_required_shape
            = standard_existing_xmp_required_nested_child_shape(
                prefix, base, child_name, grandchild_name, &required_shape);
        const PortableStructuredChildShape actual_shape
            = shape == detail::XmpStructuredEditLeafShape::Scalar
                  ? PortableStructuredChildShape::Scalar
              : shape == detail::XmpStructuredEditLeafShape::Indexed
                  ? PortableStructuredChildShape::Indexed
                  : PortableStructuredChildShape::LangAlt;
        return (!has_required_shape || required_shape == actual_shape)
               && standard_existing_xmp_nested_child_accepts_shape(
                   prefix, base, child_name, grandchild_name, actual_shape);
    }

    static bool xmp_editing_set_leaf(
        std::string_view path, std::string_view root, uint32_t item_index,
        bool has_item_index, detail::XmpStructuredEditLeafShape shape,
        uint8_t depth, std::string_view language, bool has_language,
        detail::XmpStructuredEditLeaf* out) noexcept
    {
        if (!out || depth == 0U
            || depth > kMetadataXmpEditingMaxPathDepth)
            return false;
        const std::string_view shape_path = xmp_editing_shape_path(path, shape);
        if (shape_path.empty())
            return false;
        out->root            = root;
        out->shape_path      = shape_path;
        out->language        = language;
        out->item_index      = item_index;
        out->shape           = shape;
        out->path_depth      = depth;
        out->has_item_index  = has_item_index;
        out->has_language    = has_language;
        return true;
    }

}  // namespace

bool
detail::parse_xmp_structured_edit_scope(
    std::string_view schema_ns, std::string_view property_path,
    detail::XmpStructuredEditScope* out) noexcept
{
    if (!out || schema_ns.empty() || schema_ns.size() > 4096U
        || property_path.empty() || property_path.size() > 4096U
        || !xmp_editing_indices_are_canonical(property_path))
        return false;
    std::string_view prefix;
    if (!xmp_ns_to_portable_prefix(schema_ns, &prefix))
        return false;

    std::string_view root = property_path;
    std::string_view parsed_root;
    std::string_view language;
    uint32_t item_index = 0U;
    bool has_item_index = false;
    bool has_language = false;
    if (parse_indexed_xmp_property_name(property_path, &parsed_root,
                                        &item_index)) {
        root = parsed_root;
        has_item_index = true;
    } else if (parse_lang_alt_xmp_property_name(property_path, &parsed_root,
                                               &language)) {
        root = parsed_root;
        has_language = true;
    }
    detail::XmpStructuredEditScopeKind kind
        = detail::XmpStructuredEditScopeKind::CoreStructure;
    if (!is_simple_xmp_property_name(root)
        || !xmp_editing_root_kind(prefix, root, &kind))
        return false;
    if (has_item_index
        && kind != detail::XmpStructuredEditScopeKind::StructuredArray
        && kind != detail::XmpStructuredEditScopeKind::IndexedTextArray)
        return false;
    if (has_language && kind != detail::XmpStructuredEditScopeKind::LangAlt)
        return false;
    if (kind == detail::XmpStructuredEditScopeKind::CoreStructure
        && (has_item_index || has_language))
        return false;

    out->schema_ns      = schema_ns;
    out->property_path  = property_path;
    out->root           = root;
    out->language       = language;
    out->item_index     = item_index;
    out->kind           = kind;
    out->has_item_index = has_item_index;
    out->has_language   = has_language;
    return true;
}

bool
detail::parse_xmp_structured_edit_leaf(
    std::string_view schema_ns, std::string_view property_path,
    detail::XmpStructuredEditLeaf* out) noexcept
{
    if (!out || property_path.empty() || property_path.size() > 4096U
        || !xmp_editing_indices_are_canonical(property_path))
        return false;
    std::string_view prefix;
    if (!xmp_ns_to_portable_prefix(schema_ns, &prefix))
        return false;

    XmpStructuredEditScopeKind root_kind
        = XmpStructuredEditScopeKind::CoreStructure;
    std::string_view root;
    std::string_view language;
    uint32_t item_index = 0U;
    if (parse_lang_alt_xmp_property_name(property_path, &root, &language)
        && is_simple_xmp_property_name(root)
        && xmp_editing_root_kind(prefix, root, &root_kind)
        && root_kind == XmpStructuredEditScopeKind::LangAlt) {
        return xmp_editing_set_leaf(
            property_path, root, 0U, false,
            XmpStructuredEditLeafShape::LangAlt, 1U, language, true, out);
    }

    if (prefix == "xmpRights"
        && parse_indexed_xmp_property_name(property_path, &root, &item_index)
        && root == "Owner"
        && xmp_editing_root_kind(prefix, root, &root_kind)
        && root_kind == XmpStructuredEditScopeKind::IndexedTextArray) {
        return xmp_editing_set_leaf(
            property_path, root, item_index, true,
            XmpStructuredEditLeafShape::Indexed, 1U, {}, false, out);
    }

    const bool is_core = prefix == "Iptc4xmpCore";
    const bool is_structured_array
        = prefix == "Iptc4xmpExt" || prefix == "plus";
    std::string_view base;
    std::string_view child;
    std::string_view grandchild;
    std::string_view leaf_language;
    uint32_t root_index = 0U;
    uint32_t child_index = 0U;
    uint8_t depth = 0U;
    bool has_root_index = false;
    XmpStructuredEditLeafShape shape = XmpStructuredEditLeafShape::Scalar;

    if (is_core) {
        if (parse_nested_structured_lang_alt_xmp_property_name(
                property_path, &base, &child, &grandchild, &leaf_language)) {
            shape = XmpStructuredEditLeafShape::LangAlt;
            depth = 3U;
        } else if (parse_nested_structured_indexed_xmp_property_name(
                       property_path, &base, &child, &grandchild,
                       &child_index)) {
            shape = XmpStructuredEditLeafShape::Indexed;
            depth = 3U;
        } else if (parse_nested_structured_xmp_property_name(
                       property_path, &base, &child, &grandchild)) {
            shape = XmpStructuredEditLeafShape::Scalar;
            depth = 3U;
        }
        if (depth == 3U) {
            if (!xmp_editing_root_kind(prefix, base, &root_kind)
                || root_kind != XmpStructuredEditScopeKind::CoreStructure
                || !xmp_editing_nested_is_canonical(prefix, base, child,
                                                   grandchild, shape))
                return false;
            return xmp_editing_set_leaf(
                property_path, base, 0U, false, shape, depth, leaf_language,
                shape == XmpStructuredEditLeafShape::LangAlt, out);
        }
    }

    if (is_structured_array) {
        if (parse_indexed_structured_lang_alt_xmp_property_name(
                property_path, &base, &root_index, &child, &leaf_language)) {
            shape = XmpStructuredEditLeafShape::LangAlt;
            depth = 2U;
            has_root_index = true;
        } else if (parse_indexed_structured_indexed_xmp_property_name(
                       property_path, &base, &root_index, &child,
                       &child_index)) {
            shape = XmpStructuredEditLeafShape::Indexed;
            depth = 2U;
            has_root_index = true;
        } else if (parse_indexed_structured_xmp_property_name(
                       property_path, &base, &root_index, &child)) {
            shape = XmpStructuredEditLeafShape::Scalar;
            depth = 2U;
            has_root_index = true;
        }
        if (has_root_index &&
            ((prefix == "Iptc4xmpExt" && base == "LocationShown")
             || (prefix == "plus" && base == "Licensee"))) {
            if (!xmp_editing_root_kind(prefix, base, &root_kind)
                || root_kind != XmpStructuredEditScopeKind::StructuredArray
                || !xmp_editing_component_is_canonical(prefix, base, child,
                                                       shape))
                return false;
            return xmp_editing_set_leaf(
                property_path, base, root_index, true, shape, depth,
                leaf_language,
                shape == XmpStructuredEditLeafShape::LangAlt, out);
        }
    }

    if (is_core) {
        if (parse_structured_lang_alt_xmp_property_name(
                property_path, &base, &child, &leaf_language)) {
            shape = XmpStructuredEditLeafShape::LangAlt;
            depth = 2U;
        } else if (parse_structured_indexed_xmp_property_name(
                       property_path, &base, &child, &child_index)) {
            shape = XmpStructuredEditLeafShape::Indexed;
            depth = 2U;
        } else if (parse_structured_xmp_property_name(
                       property_path, &base, &child)) {
            shape = XmpStructuredEditLeafShape::Scalar;
            depth = 2U;
        }
        if (depth == 2U) {
            if (!xmp_editing_root_kind(prefix, base, &root_kind)
                || root_kind != XmpStructuredEditScopeKind::CoreStructure
                || !xmp_editing_component_is_canonical(prefix, base, child,
                                                       shape))
                return false;
            return xmp_editing_set_leaf(
                property_path, base, 0U, false, shape, depth, leaf_language,
                shape == XmpStructuredEditLeafShape::LangAlt, out);
        }
    }
    return false;
}

bool
detail::xmp_structured_edit_path_has_root(std::string_view schema_ns,
                                          std::string_view property_path,
                                          std::string_view root) noexcept
{
    if (property_path.empty() || root.empty())
        return false;
    std::string_view prefix;
    detail::XmpStructuredEditScopeKind kind
        = detail::XmpStructuredEditScopeKind::CoreStructure;
    if (!xmp_ns_to_portable_prefix(schema_ns, &prefix)
        || !xmp_editing_root_kind(prefix, root, &kind))
        return false;
    const size_t slash = property_path.find('/');
    std::string_view first = property_path.substr(0U, slash);
    const size_t selector = first.find('[');
    if (selector != std::string_view::npos)
        first = first.substr(0U, selector);
    const size_t colon = first.rfind(':');
    if (colon != std::string_view::npos)
        first = first.substr(colon + 1U);
    return first == root;
}

XmpDumpResult
detail::dump_xmp_portable_for_patch(const MetaStore& store,
                                    std::span<std::byte> output,
                                    const XmpPortableOptions& options,
                                    std::span<XmpScalarPatchSlot> slots) noexcept
{
    return dump_xmp_portable_impl(store, output, options, slots);
}


static XmpDumpResult
dump_xmp_sidecar_impl(const MetaStore& store, std::vector<std::byte>* out,
                      const XmpSidecarOptions& options,
                      std::span<detail::ProjectionOutcome> outcomes,
                      detail::XmpIndexChanges* indices            = nullptr,
                      std::span<detail::XmpScalarPatchSlot> slots = {}) noexcept
{
    XmpDumpResult r;
    if (!out) {
        r.status = XmpDumpStatus::LimitExceeded;
        return r;
    }
    if (!outcomes.empty() && outcomes.size() != store.entries().size()) {
        r.status = XmpDumpStatus::InvalidOptions;
        return r;
    }
    if (options.format == XmpSidecarFormat::Portable
        && detail::validate_xmp_namespace_prefixes(
               options.portable.preferred_prefixes)) {
        r.status = XmpDumpStatus::InvalidOptions;
        return r;
    }

    uint64_t initial_bytes = options.initial_output_bytes;
    if (initial_bytes == 0U) {
        initial_bytes = 1024ULL * 1024ULL;
    }
    if (initial_bytes > kMaxInitialSidecarOutputBytes) {
        initial_bytes = kMaxInitialSidecarOutputBytes;
    }
    if (options.format == XmpSidecarFormat::Portable
        && options.portable.limits.max_output_bytes != 0U
        && initial_bytes > options.portable.limits.max_output_bytes) {
        initial_bytes = options.portable.limits.max_output_bytes;
    }
    if (options.format == XmpSidecarFormat::Lossless
        && options.lossless.limits.max_output_bytes != 0U
        && initial_bytes > options.lossless.limits.max_output_bytes) {
        initial_bytes = options.lossless.limits.max_output_bytes;
    }
    if (initial_bytes > static_cast<uint64_t>(SIZE_MAX)) {
        r.status = XmpDumpStatus::LimitExceeded;
        return r;
    }
    std::vector<std::byte> staged;
    staged.assign(static_cast<size_t>(initial_bytes), std::byte { 0 });
    std::vector<detail::ProjectionOutcome> staged_outcomes;
    if (!outcomes.empty())
        staged_outcomes.resize(outcomes.size(),
                               detail::ProjectionOutcome::Unmapped);

    detail::XmpIndexChanges changes;
    if (indices)
        changes.limit = indices->limit;
    for (;;) {
        const std::span<std::byte> span(staged.data(), staged.size());
        if (options.format == XmpSidecarFormat::Portable) {
            changes.total = 0U;
            changes.details.clear();
            r = dump_xmp_portable_impl(
                store, span, options.portable, slots,
                std::span<detail::ProjectionOutcome>(staged_outcomes.data(),
                                                     staged_outcomes.size()),
                indices ? &changes : nullptr);
        } else {
            r = dump_xmp_lossless(store, span, options.lossless);
            if (!staged_outcomes.empty()) {
                std::fill(staged_outcomes.begin(), staged_outcomes.end(),
                          detail::ProjectionOutcome::Unmapped);
                if (r.status == XmpDumpStatus::Ok) {
                    const std::span<const Entry> entries = store.entries();
                    for (size_t i = 0U; i < entries.size(); ++i) {
                        if (!any(entries[i].flags, EntryFlags::Deleted))
                            staged_outcomes[i]
                                = detail::ProjectionOutcome::Emitted;
                    }
                }
            }
        }

        if (r.status == XmpDumpStatus::OutputTruncated
            && r.needed > staged.size()) {
            if (r.needed > static_cast<uint64_t>(SIZE_MAX)) {
                r.status = XmpDumpStatus::LimitExceeded;
                return r;
            }
            staged.resize(static_cast<size_t>(r.needed));
            continue;
        }
        break;
    }

    if (r.status == XmpDumpStatus::InvalidMetadata
        || r.status == XmpDumpStatus::InvalidOptions) {
        return r;
    }
    if (r.status == XmpDumpStatus::Ok && r.written <= staged.size()) {
        staged.resize(static_cast<size_t>(r.written));
        if (indices)
            *indices = std::move(changes);
        if (!outcomes.empty())
            std::copy(staged_outcomes.begin(), staged_outcomes.end(),
                      outcomes.begin());
    }
    out->swap(staged);
    return r;
}

XmpDumpResult
dump_xmp_sidecar(const MetaStore& store, std::vector<std::byte>* out,
                 const XmpSidecarOptions& options) noexcept
{
    return dump_xmp_sidecar_impl(store, out, options, {});
}


XmpSidecarOptions
make_xmp_sidecar_options(const XmpSidecarRequest& request) noexcept
{
    XmpSidecarOptions options;
    options.format               = request.format;
    options.initial_output_bytes = request.initial_output_bytes;

    options.portable.limits               = request.limits;
    options.portable.include_exif         = request.include_exif;
    options.portable.include_iptc         = request.include_iptc;
    options.portable.include_existing_xmp = request.include_existing_xmp;
    options.portable.existing_namespace_policy
        = request.portable_existing_namespace_policy;
    options.portable.existing_standard_namespace_policy
        = request.portable_existing_standard_namespace_policy;
    options.portable.conflict_policy = request.portable_conflict_policy;
    options.portable.profile         = request.portable_profile;
    options.portable.exiftool_gpsdatetime_alias
        = request.portable_exiftool_gpsdatetime_alias;
    options.portable.structures = request.portable_structures;
    if (request.format == XmpSidecarFormat::Portable) {
        if (detail::validate_xmp_namespace_prefixes(
                request.portable_preferred_prefixes)) {
            // Preserve invalidity without copying an oversized or malformed
            // caller vector into the converted options.
            options.portable.preferred_prefixes.emplace_back();
        } else {
            options.portable.preferred_prefixes
                = request.portable_preferred_prefixes;
        }
    }

    options.lossless.limits         = request.limits;
    options.lossless.include_origin = request.include_origin;
    options.lossless.include_wire   = request.include_wire;
    options.lossless.include_flags  = request.include_flags;
    options.lossless.include_names  = request.include_names;
    return options;
}


XmpDumpResult
dump_xmp_sidecar(const MetaStore& store, std::vector<std::byte>* out,
                 const XmpSidecarRequest& request) noexcept
{
    if (!out) {
        XmpDumpResult r;
        r.status = XmpDumpStatus::LimitExceeded;
        return r;
    }
    if (request.format == XmpSidecarFormat::Portable
        && detail::validate_xmp_namespace_prefixes(
               request.portable_preferred_prefixes)) {
        XmpDumpResult r;
        r.status = XmpDumpStatus::InvalidOptions;
        return r;
    }
    const XmpSidecarOptions options = make_xmp_sidecar_options(request);
    return dump_xmp_sidecar_impl(store, out, options, {});
}

XmpDumpResult
detail::dump_xmp_sidecar_tracked(const MetaStore& store,
                                 std::vector<std::byte>* out,
                                 const XmpSidecarRequest& request,
                                 std::span<detail::ProjectionOutcome> outcomes,
                                 XmpIndexChanges* indices,
                                 std::span<XmpScalarPatchSlot> slots) noexcept
{
    if (!out) {
        XmpDumpResult r;
        r.status = XmpDumpStatus::LimitExceeded;
        return r;
    }
    if (!outcomes.empty() && outcomes.size() != store.entries().size()) {
        XmpDumpResult r;
        r.status = XmpDumpStatus::InvalidOptions;
        return r;
    }
    if (request.format == XmpSidecarFormat::Portable
        && detail::validate_xmp_namespace_prefixes(
               request.portable_preferred_prefixes)) {
        XmpDumpResult r;
        r.status = XmpDumpStatus::InvalidOptions;
        return r;
    }
    const XmpSidecarOptions options = make_xmp_sidecar_options(request);
    return dump_xmp_sidecar_impl(store, out, options, outcomes, indices, slots);
}

}  // namespace openmeta
