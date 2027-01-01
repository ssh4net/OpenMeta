// SPDX-License-Identifier: Apache-2.0

#include "openmeta/xmp_decode.h"

#include "jpeg_xmp_layout_internal.h"
#include "jpeg_xmp_read_internal.h"
#include "xmp_probe_internal.h"
#include "xmp_structure_internal.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(OPENMETA_HAS_EXPAT) && OPENMETA_HAS_EXPAT
#    include <expat.h>
#endif

namespace openmeta {
namespace {

#if defined(OPENMETA_HAS_EXPAT) && OPENMETA_HAS_EXPAT

    static constexpr uint64_t kDefaultDecodeWorkBytes = 256ULL * 1024ULL
                                                        * 1024ULL;
    static constexpr uint64_t kMinimumExpatMemoryBytes = 8ULL * 1024ULL
                                                         * 1024ULL;

    struct ExpatAllocationScope final {
        ExpatAllocationScope* previous = nullptr;
        uint64_t max_bytes             = 0U;
        uint64_t allocated_bytes       = 0U;
        bool limit_exceeded            = false;
        bool allocation_failed         = false;
        bool ownership_violation       = false;

        explicit ExpatAllocationScope(uint64_t limit) noexcept;
        ~ExpatAllocationScope();
        ExpatAllocationScope(const ExpatAllocationScope&)            = delete;
        ExpatAllocationScope& operator=(const ExpatAllocationScope&) = delete;
    };

    struct alignas(std::max_align_t) ExpatAllocationHeader final {
        size_t payload_bytes        = 0U;
        ExpatAllocationScope* owner = nullptr;
    };

    static thread_local ExpatAllocationScope* g_expat_allocation_scope = nullptr;

    ExpatAllocationScope::ExpatAllocationScope(uint64_t limit) noexcept
        : previous(g_expat_allocation_scope)
        , max_bytes(limit)
    {
        g_expat_allocation_scope = this;
    }

    ExpatAllocationScope::~ExpatAllocationScope()
    {
        if (g_expat_allocation_scope == this) {
            g_expat_allocation_scope = previous;
        } else if (g_expat_allocation_scope) {
            g_expat_allocation_scope->ownership_violation = true;
        }
    }

    static bool expat_allocation_size(size_t payload_bytes,
                                      uint64_t* total_bytes) noexcept
    {
        if (!total_bytes
            || payload_bytes > std::numeric_limits<size_t>::max()
                                   - sizeof(ExpatAllocationHeader)) {
            return false;
        }
        *total_bytes = static_cast<uint64_t>(payload_bytes)
                       + static_cast<uint64_t>(sizeof(ExpatAllocationHeader));
        return true;
    }

    static void* XMLCALL expat_budget_malloc(size_t payload_bytes)
    {
        ExpatAllocationScope* scope = g_expat_allocation_scope;
        uint64_t total_bytes        = 0U;
        if (!scope || !expat_allocation_size(payload_bytes, &total_bytes)) {
            if (scope)
                scope->allocation_failed = true;
            return nullptr;
        }
        if (scope->allocated_bytes > scope->max_bytes
            || total_bytes > scope->max_bytes - scope->allocated_bytes) {
            scope->limit_exceeded = true;
            return nullptr;
        }
        auto* header = static_cast<ExpatAllocationHeader*>(
            std::malloc(static_cast<size_t>(total_bytes)));
        if (!header) {
            scope->allocation_failed = true;
            return nullptr;
        }
        header->payload_bytes = payload_bytes;
        header->owner         = scope;
        scope->allocated_bytes += total_bytes;
        return header + 1;
    }

    static void* XMLCALL expat_budget_realloc(void* ptr, size_t payload_bytes)
    {
        if (!ptr)
            return expat_budget_malloc(payload_bytes);

        ExpatAllocationScope* scope = g_expat_allocation_scope;
        auto* header = static_cast<ExpatAllocationHeader*>(ptr) - 1;
        if (!scope || header->owner != scope
            || header->payload_bytes + sizeof(ExpatAllocationHeader)
                   > scope->allocated_bytes) {
            if (scope)
                scope->ownership_violation = true;
            return nullptr;
        }
        if (payload_bytes == 0U) {
            scope->allocated_bytes -= static_cast<uint64_t>(
                header->payload_bytes + sizeof(ExpatAllocationHeader));
            std::free(header);
            return nullptr;
        }

        uint64_t total_bytes = 0U;
        if (!expat_allocation_size(payload_bytes, &total_bytes)) {
            scope->allocation_failed = true;
            return nullptr;
        }
        const uint64_t old_bytes = static_cast<uint64_t>(
            header->payload_bytes + sizeof(ExpatAllocationHeader));
        const uint64_t remaining_bytes = scope->allocated_bytes - old_bytes;
        if (remaining_bytes > scope->max_bytes
            || total_bytes > scope->max_bytes - remaining_bytes) {
            scope->limit_exceeded = true;
            return nullptr;
        }
        auto* resized = static_cast<ExpatAllocationHeader*>(
            std::realloc(header, static_cast<size_t>(total_bytes)));
        if (!resized) {
            scope->allocation_failed = true;
            return nullptr;
        }
        resized->payload_bytes = payload_bytes;
        resized->owner         = scope;
        scope->allocated_bytes = remaining_bytes + total_bytes;
        return resized + 1;
    }

    static void XMLCALL expat_budget_free(void* ptr)
    {
        if (!ptr)
            return;
        ExpatAllocationScope* scope = g_expat_allocation_scope;
        auto* header = static_cast<ExpatAllocationHeader*>(ptr) - 1;
        if (!scope || header->owner != scope
            || header->payload_bytes + sizeof(ExpatAllocationHeader)
                   > scope->allocated_bytes) {
            if (scope)
                scope->ownership_violation = true;
            return;
        }
        scope->allocated_bytes -= static_cast<uint64_t>(
            header->payload_bytes + sizeof(ExpatAllocationHeader));
        std::free(header);
    }

    static const XML_Memory_Handling_Suite kExpatMemorySuite
        = { &expat_budget_malloc, &expat_budget_realloc, &expat_budget_free };
#endif

#if defined(OPENMETA_HAS_EXPAT) && OPENMETA_HAS_EXPAT

#    if defined(XML_MAJOR_VERSION)  \
        && ((XML_MAJOR_VERSION > 2) \
            || (XML_MAJOR_VERSION == 2 && XML_MINOR_VERSION >= 6))
#        define OPENMETA_EXPAT_HAS_REPARSE_DEFERRAL 1
#    else
#        define OPENMETA_EXPAT_HAS_REPARSE_DEFERRAL 0
#    endif

    static constexpr std::string_view kRdfNs
        = "http://www.w3.org/1999/02/22-rdf-syntax-ns#";
    static constexpr std::string_view kXmlNs
        = "http://www.w3.org/XML/1998/namespace";
    static constexpr std::string_view kXmpMetaNs = "adobe:ns:meta/";
    static constexpr std::string_view kXmpNsXmp = "http://ns.adobe.com/xap/1.0/";
    static constexpr std::string_view kXmpNsXmpNote
        = "http://ns.adobe.com/xmp/note/";
    static constexpr std::string_view kXmpNsTiff
        = "http://ns.adobe.com/tiff/1.0/";
    static constexpr std::string_view kXmpNsExif
        = "http://ns.adobe.com/exif/1.0/";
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
    static constexpr uint32_t kDecodeStructureMaxNodes        = 4096U;
    static constexpr uint32_t kDecodeStructureMaxNamespaces   = 64U;
    static constexpr uint32_t kDecodeStructureMaxPathBytes    = 4096U;
    static constexpr uint32_t kDecodeStructureMaxUriBytes     = 4096U;
    static constexpr uint8_t kDecodeStructureMaxDepth         = 8U;
    static constexpr uint32_t kDecodeStructureMaxArrayIndex   = 65535U;
    static constexpr uint64_t kDecodeStructureMaxRequestBytes = 16ULL * 1024ULL
                                                                * 1024ULL;

    struct NameParts final {
        std::string_view uri;
        std::string_view local;
    };

    static NameParts split_name(std::string_view name) noexcept
    {
        const size_t sep = name.find('|');
        if (sep == std::string_view::npos) {
            return NameParts { std::string_view {}, name };
        }
        return NameParts { name.substr(0, sep), name.substr(sep + 1) };
    }

    static std::string_view
    portable_nested_prefix_for_xmp_ns(std::string_view ns) noexcept
    {
        if (ns == kXmpNsXmp) {
            return "xmp";
        }
        if (ns == kXmpNsTiff) {
            return "tiff";
        }
        if (ns == kXmpNsExif) {
            return "exif";
        }
        if (ns == kXmpNsExifAux) {
            return "aux";
        }
        if (ns == kXmpNsDc) {
            return "dc";
        }
        if (ns == kXmpNsPdf) {
            return "pdf";
        }
        if (ns == kXmpNsXmpBJ) {
            return "xmpBJ";
        }
        if (ns == kXmpNsPlus) {
            return "plus";
        }
        if (ns == kXmpNsCrs) {
            return "crs";
        }
        if (ns == kXmpNsLr) {
            return "lr";
        }
        if (ns == kXmpNsXmpDM) {
            return "xmpDM";
        }
        if (ns == kXmpNsXmpMM) {
            return "xmpMM";
        }
        if (ns == kXmpNsXmpTPg) {
            return "xmpTPg";
        }
        if (ns == kXmpNsXmpRights) {
            return "xmpRights";
        }
        if (ns == kXmpNsStDim) {
            return "stDim";
        }
        if (ns == kXmpNsStEvt) {
            return "stEvt";
        }
        if (ns == kXmpNsStFnt) {
            return "stFnt";
        }
        if (ns == kXmpNsStJob) {
            return "stJob";
        }
        if (ns == kXmpNsStMfs) {
            return "stMfs";
        }
        if (ns == kXmpNsStRef) {
            return "stRef";
        }
        if (ns == kXmpNsStVer) {
            return "stVer";
        }
        if (ns == kXmpNsXmpG) {
            return "xmpG";
        }
        if (ns == kXmpNsPhotoshop) {
            return "photoshop";
        }
        if (ns == kXmpNsIptc4xmpCore) {
            return "Iptc4xmpCore";
        }
        if (ns == kXmpNsIptc4xmpExt) {
            return "Iptc4xmpExt";
        }
        return {};
    }


    static bool is_ascii_ws(char c) noexcept
    {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    }


    static std::string_view trim_ascii_ws(std::string_view s) noexcept
    {
        size_t b = 0;
        while (b < s.size() && is_ascii_ws(s[b])) {
            b += 1;
        }
        size_t e = s.size();
        while (e > b && is_ascii_ws(s[e - 1])) {
            e -= 1;
        }
        return s.substr(b, e - b);
    }

    static std::string_view property_text_value(std::string_view ns,
                                                std::string_view path,
                                                std::string_view value) noexcept
    {
        // Cameras can pad these text fields to a fixed width. Older
        // packets also use lower-case names. Preserve the spelling and
        // the text without extending this exception to numeric fields.
        if (ns == kXmpNsXmp && (path == "CreatorTool" || path == "creatortool"))
            return value;
        if (ns == kXmpNsTiff
            && (path == "Make" || path == "Model" || path == "Software"
                || path == "make" || path == "model" || path == "software"))
            return value;
        if (ns == kXmpNsDc) {
            const auto name = path.substr(0, path.find("[@xml:lang="));
            if (name == "title" || name == "description" || name == "rights")
                return value;
        }
        if (ns == kXmpNsExif
            && (path == "ExifVersion" || path == "FlashpixVersion"
                || path == "RelatedSoundFile" || path == "UserComment"
                || path.starts_with("UserComment[@xml:lang=")))
            return value;
        if (ns == "http://cipa.jp/exif/1.0/"
            && (path == "ImageTitle" || path == "Photographer"
                || path == "ImageEditor" || path == "CameraFirmware"
                || path == "RAWDevelopingSoftware"
                || path == "ImageEditingSoftware"
                || path == "MetadataEditingSoftware"))
            return value;
        if (ns == kXmpNsExif) {
            constexpr std::array<std::string_view, 3> roots
                = { "OECF/", "SpatialFrequencyResponse/",
                    "DeviceSettingDescription/" };
            for (const std::string_view root : roots) {
                if (!path.starts_with(root))
                    continue;
                std::string_view tail = path.substr(root.size());
                if (tail.starts_with("exif:"))
                    tail.remove_prefix(5U);
                const std::string_view member = root == roots[2] ? "Values["
                                                                 : "Names[";
                if (tail.starts_with(member) && tail.back() == ']')
                    return value;
            }
        }
        if ((ns == kXmpNsExif
             && (path == "SpectralSensitivity" || path == "ImageUniqueID"))
            || ((ns == kXmpNsExif || ns == "http://cipa.jp/exif/1.0/")
                && (path == "CameraOwnerName" || path == "BodySerialNumber"
                    || path == "LensMake" || path == "LensModel"
                    || path == "LensSerialNumber")))
            return value;
        return trim_ascii_ws(value);
    }

    static bool is_ascii_ws_or_nul(char c) noexcept
    {
        return c == '\0' || is_ascii_ws(c);
    }


    static size_t find_xml_markup_end(std::string_view s, size_t open,
                                      bool declaration) noexcept
    {
        char quote            = 0;
        uint32_t subset_depth = 0U;
        for (size_t i = open + 1U; i < s.size(); ++i) {
            const char c = s[i];
            if (quote != 0) {
                if (c == quote)
                    quote = 0;
                continue;
            }
            if (c == '\'' || c == '"') {
                quote = c;
                continue;
            }
            if (declaration && c == '[') {
                ++subset_depth;
                continue;
            }
            if (declaration && c == ']' && subset_depth > 0U) {
                --subset_depth;
                continue;
            }
            if (c == '>' && subset_depth == 0U)
                return i;
        }
        return std::string_view::npos;
    }

    static size_t find_xmp_packet_root_close_end(std::string_view s) noexcept
    {
        size_t search = 0U;
        size_t depth  = 0U;
        bool saw_root = false;
        std::string_view root_name;
        while (search < s.size()) {
            const size_t open = s.find('<', search);
            if (open == std::string_view::npos)
                return std::string_view::npos;

            if (s.substr(open).starts_with("<!--")) {
                const size_t close = s.find("-->", open + 4U);
                if (close == std::string_view::npos)
                    return std::string_view::npos;
                search = close + 3U;
                continue;
            }
            if (s.substr(open).starts_with("<?")) {
                const size_t close = s.find("?>", open + 2U);
                if (close == std::string_view::npos)
                    return std::string_view::npos;
                search = close + 2U;
                continue;
            }
            if (s.substr(open).starts_with("<![CDATA[")) {
                const size_t close = s.find("]]>", open + 9U);
                if (close == std::string_view::npos)
                    return std::string_view::npos;
                search = close + 3U;
                continue;
            }
            if (s.substr(open).starts_with("<!")) {
                const size_t close = find_xml_markup_end(s, open, true);
                if (close == std::string_view::npos)
                    return std::string_view::npos;
                search = close + 1U;
                continue;
            }

            const bool closing      = s.substr(open).starts_with("</");
            const size_t name_begin = open + (closing ? 2U : 1U);
            size_t name_end         = name_begin;
            while (name_end < s.size() && !is_ascii_ws(s[name_end])
                   && s[name_end] != '/' && s[name_end] != '>') {
                ++name_end;
            }
            if (name_end == name_begin)
                return std::string_view::npos;

            const size_t close = find_xml_markup_end(s, open, false);
            if (close == std::string_view::npos)
                return std::string_view::npos;
            const std::string_view qname = s.substr(name_begin,
                                                    name_end - name_begin);
            if (!saw_root) {
                if (closing)
                    return std::string_view::npos;
                const size_t colon           = qname.rfind(':');
                const std::string_view local = colon == std::string_view::npos
                                                   ? qname
                                                   : qname.substr(colon + 1U);
                if (local != "xmpmeta" && local != "RDF")
                    return std::string_view::npos;
                root_name   = qname;
                saw_root    = true;
                size_t last = close;
                while (last > open && is_ascii_ws(s[last - 1U]))
                    --last;
                if (last > open && s[last - 1U] == '/')
                    return close + 1U;
                depth = 1U;
            } else if (closing) {
                if (depth == 1U) {
                    return qname == root_name ? close + 1U
                                              : std::string_view::npos;
                }
                --depth;
            } else {
                size_t last = close;
                while (last > open && is_ascii_ws(s[last - 1U]))
                    --last;
                if (last == open || s[last - 1U] != '/')
                    ++depth;
            }
            search = close + 1U;
        }
        return std::string_view::npos;
    }


    static bool is_utf16_packet(std::span<const std::byte> bytes) noexcept
    {
        if (bytes.size() < 4U)
            return false;
        const std::byte nul { 0 };
        const std::byte lt { '<' };
        const std::byte fe { 0xfe };
        const std::byte ff { 0xff };
        return (bytes[0] == fe && bytes[1] == ff)
               || (bytes[0] == ff && bytes[1] == fe)
               || (bytes[0] == lt && bytes[1] == nul && bytes[3] == nul)
               || (bytes[0] == nul && bytes[1] == lt && bytes[2] == nul);
    }


    static std::span<const std::byte>
    normalize_xmp_packet(std::span<const std::byte> bytes) noexcept
    {
        if (bytes.empty()) {
            return {};
        }

        const std::string_view s(reinterpret_cast<const char*>(bytes.data()),
                                 bytes.size());

        const size_t begin = s.find('<');
        if (begin == std::string_view::npos) {
            return {};
        }

        size_t end = s.size();

        // Prefer cutting at a known close tag to avoid trailing binary/padding
        // from container-specific storage (e.g. ISO-BMFF `mime` items).
        const std::string_view tail = s.substr(begin);
        {
            const size_t pos = find_xmp_packet_root_close_end(tail);
            if (pos != std::string_view::npos) {
                end = begin + pos;
            } else {
                const size_t last_gt = s.rfind('>');
                if (last_gt == std::string_view::npos || last_gt < begin) {
                    return {};
                }
                end = last_gt + 1;
            }
        }

        while (end > begin && is_ascii_ws_or_nul(s[end - 1])) {
            end -= 1;
        }

        if (end <= begin) {
            return {};
        }

        return bytes.subspan(begin, end - begin);
    }


    static void merge_status(XmpDecodeResult* out, XmpDecodeStatus in) noexcept
    {
        if (!out || in == XmpDecodeStatus::Ok) {
            return;
        }
        if (out->status == XmpDecodeStatus::LimitExceeded) {
            return;
        }
        if (in == XmpDecodeStatus::LimitExceeded) {
            out->status = in;
            return;
        }
        if (out->status == XmpDecodeStatus::Malformed) {
            return;
        }
        if (in == XmpDecodeStatus::Malformed) {
            out->status = in;
            return;
        }
        if (out->status == XmpDecodeStatus::OutputTruncated) {
            return;
        }
        if (in == XmpDecodeStatus::OutputTruncated) {
            out->status = in;
            return;
        }
        if (out->status == XmpDecodeStatus::Unsupported) {
            return;
        }
        if (in == XmpDecodeStatus::Unsupported) {
            out->status = in;
            return;
        }
        if (out->status == XmpDecodeStatus::Ok) {
            out->status = in;
            return;
        }
    }


    enum class QualifiedItemState : uint8_t {
        None,
        AwaitValueOrOrdinaryChild,
        InValueResource,
        AwaitType,
        InType,
        Complete,
    };

    struct Frame final {
        bool is_rdf                        = false;
        bool is_rdf_value                  = false;
        bool is_qualified_value_resource   = false;
        bool is_item_type_qualifier        = false;
        bool is_description                = false;
        bool skip_subtree                  = false;
        bool is_array_container            = false;
        bool is_alt_container              = false;
        bool is_li                         = false;
        bool is_nonrdf                     = false;
        bool contributed_to_path           = false;
        bool had_child_element             = false;
        bool emitted_resource_val          = false;
        bool text_truncated                = false;
        bool structure_declared            = false;
        bool nonwhite_text                 = false;
        bool text_exceeds_structure_budget = false;
        bool compressed_whitespace         = false;
        uint32_t whitespace_count          = 0U;
        std::vector<uint8_t> whitespace_bits;
        uint32_t path_len_after         = 0U;
        XmpContainerKind structure_kind = XmpContainerKind::None;
        uint32_t path_len_before        = 0;
        uint32_t li_counter             = 0;  // used for Seq/Bag/Alt
        QualifiedItemState qualified_item_state = QualifiedItemState::None;
        std::string text;
    };

    struct OwnedStructureNamespace final {
        std::string uri;
        uint64_t hash = 0U;
    };

    struct AbbreviatedField final {
        std::string path;
        std::string value;
        bool truncated = false;
    };

    struct AttributeView final {
        NameParts name;
        const XML_Char* value;
    };
    using Attributes = std::span<const AttributeView>;

    struct Ctx final {
        MetaStore* store = nullptr;
        BlockId block    = kInvalidBlockId;
        EntryFlags flags = EntryFlags::None;
        XmpDecodeOptions options;
        XmpDecodeResult result;
        detail::JpegXmpLink* jpeg_xmp_link = nullptr;
        bool omit_jpeg_xmp_link          = false;
        bool skip_xmp_toolkit            = false;
        bool finish_at_root                = false;
        bool root_complete                 = false;

        XML_Parser parser = nullptr;

        uint32_t description_depth = 0;

        uint64_t total_value_bytes = 0;
        uint32_t order_in_block    = 0;

        std::string path;
        std::string root_schema_ns;
        bool root_schema_is_custom       = false;
        uint32_t structure_nodes         = 0U;
        uint64_t structure_request_bytes = 0U;
        std::vector<OwnedStructureNamespace> structure_namespaces;

        std::vector<AttributeView> attributes;
        std::vector<Frame> stack;
        std::vector<AbbreviatedField> pending_fields;
    };

    static bool should_stop(const Ctx* ctx) noexcept
    {
        return !ctx || !ctx->parser
               || ctx->result.status == XmpDecodeStatus::LimitExceeded
               || ctx->result.status == XmpDecodeStatus::Malformed
               || ctx->result.status == XmpDecodeStatus::Unsupported;
    }

    static bool custom_structure_scope(const Ctx* ctx) noexcept;
    static uint32_t custom_structure_namespace_limit(const Ctx* ctx) noexcept;
    static uint32_t custom_structure_path_limit(const Ctx* ctx) noexcept;
    static bool register_structure_namespace(Ctx* ctx,
                                             std::string_view uri) noexcept;


    static void stop_parser(Ctx* ctx, XmpDecodeStatus status) noexcept
    {
        if (!ctx) {
            return;
        }
        merge_status(&ctx->result, status);
        if (ctx->parser) {
            XML_StopParser(ctx->parser, XML_FALSE);
        }
    }

    static uint64_t
    effective_decode_work_limit(const XmpDecodeLimits& limits) noexcept
    {
        return limits.max_total_decode_work_bytes == 0U
                   ? kDefaultDecodeWorkBytes
                   : limits.max_total_decode_work_bytes;
    }

    static uint64_t effective_expat_memory_limit(uint64_t work_limit,
                                                 uint64_t input_bytes) noexcept
    {
        const uint64_t scaled_input = input_bytes > UINT64_MAX / 4U
                                          ? UINT64_MAX
                                          : input_bytes * 4U;
        return std::min(work_limit,
                        std::max(kMinimumExpatMemoryBytes, scaled_input));
    }

    static bool charge_decode_work(Ctx* ctx, uint64_t bytes) noexcept
    {
        if (!ctx)
            return false;
        const uint64_t limit = effective_decode_work_limit(ctx->options.limits);
        const uint64_t used  = ctx->result.decode_work_bytes;
        if (used > limit || bytes > limit - used) {
            ctx->result.decode_work_bytes = limit;
            stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
            return false;
        }
        ctx->result.decode_work_bytes = used + bytes;
        return true;
    }

    static bool cstr_view(Ctx* ctx, const XML_Char* value,
                          std::string_view* out) noexcept
    {
        if (!ctx || !out)
            return false;
        if (!value) {
            *out = {};
            return true;
        }
        const uint64_t limit = effective_decode_work_limit(ctx->options.limits);
        const uint64_t used  = ctx->result.decode_work_bytes;
        const uint64_t remaining = used <= limit ? limit - used : 0U;
        const size_t scan_limit  = remaining > static_cast<uint64_t>(SIZE_MAX)
                                       ? SIZE_MAX
                                       : static_cast<size_t>(remaining);
        size_t length            = 0U;
        while (length < scan_limit && value[length] != '\0')
            ++length;
        if (length == scan_limit
            && (remaining >= static_cast<uint64_t>(SIZE_MAX)
                || value[length] != '\0')) {
            ctx->result.decode_work_bytes = limit;
            stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
            return false;
        }
        if (!charge_decode_work(ctx, static_cast<uint64_t>(length)))
            return false;
        *out = std::string_view(value, length);
        return true;
    }

    static bool cstr_name_parts(Ctx* ctx, const XML_Char* value,
                                NameParts* out) noexcept
    {
        if (!out)
            return false;
        std::string_view name;
        if (!cstr_view(ctx, value, &name))
            return false;
        if (!charge_decode_work(ctx, static_cast<uint64_t>(name.size())))
            return false;
        *out = split_name(name);
        return true;
    }

    static void XMLCALL start_namespace_decl(void* user_data,
                                             const XML_Char* prefix,
                                             const XML_Char* uri)
    {
        Ctx* ctx = reinterpret_cast<Ctx*>(user_data);
        if (should_stop(ctx))
            return;
        std::string_view prefix_view;
        std::string_view uri_view;
        if (!cstr_view(ctx, prefix, &prefix_view)
            || !cstr_view(ctx, uri, &uri_view)) {
            return;
        }
        if (uri_view.size() > ctx->options.limits.max_namespace_bytes) {
            stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
        }
    }

    static bool assign_unknown_nested_segment(Ctx* ctx,
                                              std::string_view namespace_uri,
                                              std::string_view local,
                                              std::string* out) noexcept
    {
        if (!ctx || !out) {
            return false;
        }

        if (custom_structure_scope(ctx)) {
            if (namespace_uri.size() > custom_structure_namespace_limit(ctx)) {
                stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
                return false;
            }
            if (!register_structure_namespace(ctx, namespace_uri))
                return false;
        }

        constexpr char kHex[]           = "0123456789abcdef";
        constexpr uint64_t kMarkerBytes = 4U;
        const uint64_t uri_bytes = static_cast<uint64_t>(namespace_uri.size());
        const uint64_t local_bytes = static_cast<uint64_t>(local.size());
        if (local_bytes > UINT64_MAX - kMarkerBytes - 1U) {
            stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
            return false;
        }
        const uint64_t fixed_bytes = kMarkerBytes + 1U + local_bytes;
        if (uri_bytes > (UINT64_MAX - fixed_bytes) / 2U) {
            stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
            return false;
        }
        const uint64_t segment_bytes = fixed_bytes + uri_bytes * 2U;
        uint64_t path_bytes          = static_cast<uint64_t>(ctx->path.size());
        if (!ctx->path.empty()) {
            if (path_bytes == UINT64_MAX) {
                stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
                return false;
            }
            path_bytes += 1U;
        }
        const uint32_t max_path = custom_structure_scope(ctx)
                                      ? custom_structure_path_limit(ctx)
                                      : ctx->options.limits.max_path_bytes;
        if (segment_bytes > static_cast<uint64_t>(SIZE_MAX)
            || path_bytes > UINT64_MAX - segment_bytes
            || (max_path != 0U
                && path_bytes + segment_bytes
                       > static_cast<uint64_t>(max_path))) {
            stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
            return false;
        }

        out->clear();
        out->reserve(static_cast<size_t>(segment_bytes));
        out->assign("nsu_");
        for (size_t i = 0; i < namespace_uri.size(); ++i) {
            const uint8_t c = static_cast<uint8_t>(namespace_uri[i]);
            out->push_back(kHex[(c >> 4U) & 0x0FU]);
            out->push_back(kHex[c & 0x0FU]);
        }
        out->push_back(':');
        out->append(local.data(), local.size());
        return true;
    }


    static void XMLCALL start_doctype_decl(void* user_data,
                                           const XML_Char* /*doctype_name*/,
                                           const XML_Char* /*sysid*/,
                                           const XML_Char* /*pubid*/,
                                           int /*has_internal_subset*/)
    {
        Ctx* ctx = reinterpret_cast<Ctx*>(user_data);
        stop_parser(ctx, XmpDecodeStatus::Malformed);
    }


    static void XMLCALL
    entity_decl(void* user_data, const XML_Char* /*entity_name*/,
                int /*is_parameter_entity*/, const XML_Char* /*value*/,
                int /*value_length*/, const XML_Char* /*base*/,
                const XML_Char* /*system_id*/, const XML_Char* /*public_id*/,
                const XML_Char* /*notation_name*/)
    {
        Ctx* ctx = reinterpret_cast<Ctx*>(user_data);
        stop_parser(ctx, XmpDecodeStatus::Malformed);
    }


    static int XMLCALL external_entity_ref_handler(
        XML_Parser parser, const XML_Char* /*context*/,
        const XML_Char* /*base*/, const XML_Char* /*system_id*/,
        const XML_Char* /*public_id*/)
    {
        Ctx* ctx = reinterpret_cast<Ctx*>(XML_GetUserData(parser));
        stop_parser(ctx, XmpDecodeStatus::Malformed);
        return XML_STATUS_ERROR;
    }


    static bool path_append_segment(Ctx* ctx, std::string_view seg,
                                    bool use_slash) noexcept
    {
        if (!ctx) {
            return false;
        }
        if (seg.empty()) {
            return true;
        }

        const uint32_t max_path = custom_structure_scope(ctx)
                                      ? custom_structure_path_limit(ctx)
                                      : ctx->options.limits.max_path_bytes;
        uint64_t needed         = ctx->path.size();
        if (use_slash && !ctx->path.empty()) {
            needed += 1;
        }
        needed += seg.size();
        if (max_path != 0U && needed > max_path) {
            stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
            return false;
        }

        if (use_slash && !ctx->path.empty()) {
            ctx->path.push_back('/');
        }
        ctx->path.append(seg.data(), seg.size());
        return true;
    }


    static bool path_append_index(Ctx* ctx, uint32_t index) noexcept
    {
        if (!ctx) {
            return false;
        }

        char buf[32];
        std::snprintf(buf, sizeof(buf), "[%u]", static_cast<unsigned>(index));
        const std::string_view s(buf, std::strlen(buf));

        const uint32_t max_path = custom_structure_scope(ctx)
                                      ? custom_structure_path_limit(ctx)
                                      : ctx->options.limits.max_path_bytes;
        const uint64_t needed   = static_cast<uint64_t>(ctx->path.size())
                                + static_cast<uint64_t>(s.size());
        if (max_path != 0U && needed > max_path) {
            stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
            return false;
        }
        ctx->path.append(s.data(), s.size());
        return true;
    }

    static bool path_append_lang_alt(Ctx* ctx, std::string_view lang) noexcept
    {
        if (!ctx || lang.empty()) {
            return false;
        }

        static constexpr std::string_view kPrefix = "[@xml:lang=";
        const uint32_t max_path                   = custom_structure_scope(ctx)
                                                        ? custom_structure_path_limit(ctx)
                                                        : ctx->options.limits.max_path_bytes;
        uint64_t needed = static_cast<uint64_t>(ctx->path.size())
                          + static_cast<uint64_t>(kPrefix.size())
                          + static_cast<uint64_t>(lang.size()) + 1U;
        if (max_path != 0U && needed > max_path) {
            stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
            return false;
        }

        for (size_t i = 0; i < lang.size(); ++i) {
            const char c  = lang[i];
            const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
                            || (c >= '0' && c <= '9') || c == '-';
            if (!ok) {
                return false;
            }
        }

        ctx->path.append(kPrefix.data(), kPrefix.size());
        ctx->path.append(lang.data(), lang.size());
        ctx->path.push_back(']');
        return true;
    }

    static bool find_xml_lang_attr(Ctx* ctx, Attributes atts,
                                   std::string_view* out_lang) noexcept
    {
        if (atts.empty() || !out_lang) {
            return false;
        }
        *out_lang = {};
        for (const AttributeView& attr : atts) {
            const NameParts& ap = attr.name;
            if (ap.uri != kXmlNs || ap.local != "lang") {
                continue;
            }
            std::string_view value;
            if (!cstr_view(ctx, attr.value, &value))
                return false;
            *out_lang = trim_ascii_ws(value);
            return !out_lang->empty();
        }
        return false;
    }


    static Frame* find_nearest_array_container(Ctx* ctx) noexcept
    {
        if (!ctx) {
            return nullptr;
        }
        for (size_t i = ctx->stack.size(); i > 0; --i) {
            Frame& f = ctx->stack[i - 1];
            if (f.is_array_container) {
                return &f;
            }
        }
        return nullptr;
    }


    static bool custom_structure_scope(const Ctx* ctx) noexcept
    {
        return ctx && ctx->options.preserve_custom_structures
               && ctx->root_schema_is_custom;
    }


    static uint32_t custom_structure_namespace_limit(const Ctx* ctx) noexcept
    {
        if (!ctx)
            return 0U;
        return std::min(ctx->options.limits.max_namespace_bytes,
                        kDecodeStructureMaxUriBytes);
    }


    static uint32_t custom_structure_path_limit(const Ctx* ctx) noexcept
    {
        if (!ctx)
            return 0U;
        if (ctx->options.limits.max_path_bytes == 0U)
            return kDecodeStructureMaxPathBytes;
        return std::min(ctx->options.limits.max_path_bytes,
                        kDecodeStructureMaxPathBytes);
    }


    static uint64_t structure_namespace_hash(std::string_view uri) noexcept
    {
        uint64_t hash = 14695981039346656037ULL;
        for (const char value : uri) {
            const auto c = static_cast<unsigned char>(value);
            hash ^= static_cast<uint64_t>(c);
            hash *= 1099511628211ULL;
        }
        return hash;
    }


    static bool structure_namespace_registered(const Ctx* ctx,
                                               std::string_view uri) noexcept
    {
        if (!ctx || uri.empty())
            return false;
        const uint64_t hash = structure_namespace_hash(uri);
        for (const OwnedStructureNamespace& existing :
             ctx->structure_namespaces) {
            if (existing.hash == hash && existing.uri.size() == uri.size()
                && existing.uri == uri) {
                return true;
            }
        }
        return false;
    }


    static bool add_structure_namespace(Ctx* ctx, std::string_view uri) noexcept
    {
        if (!ctx || !custom_structure_scope(ctx) || uri.empty())
            return false;
        const uint32_t max_uri = custom_structure_namespace_limit(ctx);
        if (uri.size() > max_uri) {
            stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
            return false;
        }
        if (structure_namespace_registered(ctx, uri))
            return true;
        if (ctx->structure_namespaces.size() >= kDecodeStructureMaxNamespaces) {
            stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
            return false;
        }
        OwnedStructureNamespace name_space;
        name_space.uri.assign(uri.data(), uri.size());
        name_space.hash = structure_namespace_hash(uri);
        ctx->structure_namespaces.push_back(std::move(name_space));
        return true;
    }


    static bool register_structure_namespace(Ctx* ctx,
                                             std::string_view uri) noexcept
    {
        if (!ctx || !custom_structure_scope(ctx) || uri.empty())
            return false;
        if (uri.size() > custom_structure_namespace_limit(ctx)) {
            stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
            return false;
        }
        if (structure_namespace_registered(ctx, uri))
            return true;
        if (ctx->structure_namespaces.size() >= kDecodeStructureMaxNamespaces) {
            stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
            return false;
        }
        if (!detail::xmp_structure_is_standard_namespace(uri)
            && !detail::xmp_structure_namespace_reference_is_custom(uri)) {
            stop_parser(ctx, XmpDecodeStatus::Unsupported);
            return false;
        }
        return add_structure_namespace(ctx, uri);
    }


    static bool reserve_custom_structure_record(Ctx* ctx, std::string_view path,
                                                uint64_t text_bytes,
                                                uint64_t* charged_bytes) noexcept
    {
        if (charged_bytes)
            *charged_bytes = 0U;
        if (!ctx || !custom_structure_scope(ctx))
            return true;
        if (ctx->structure_nodes >= kDecodeStructureMaxNodes) {
            stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
            return false;
        }

        const uint32_t max_path = custom_structure_path_limit(ctx);
        const uint32_t max_uri  = custom_structure_namespace_limit(ctx);
        if (path.empty() || path.size() > max_path
            || ctx->root_schema_ns.size() > max_uri) {
            stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
            return false;
        }

        uint64_t cost = static_cast<uint64_t>(ctx->root_schema_ns.size());
        if (path.size() > UINT64_MAX - cost) {
            stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
            return false;
        }
        cost += static_cast<uint64_t>(path.size());
        if (text_bytes > UINT64_MAX - cost) {
            stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
            return false;
        }
        cost += text_bytes;
        if (cost > kDecodeStructureMaxRequestBytes
            || ctx->structure_request_bytes
                   > kDecodeStructureMaxRequestBytes - cost) {
            stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
            return false;
        }

        detail::XmpStructurePath parsed;
        if (!detail::xmp_structure_parse_path(path, kDecodeStructureMaxDepth,
                                              kDecodeStructureMaxArrayIndex,
                                              &parsed)) {
            stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
            return false;
        }
        const uint32_t max_depth
            = std::min<uint32_t>(ctx->options.limits.max_depth,
                                 kDecodeStructureMaxDepth);
        if (parsed.expanded_depth > max_depth) {
            stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
            return false;
        }

        char uri_storage[kDecodeStructureMaxUriBytes + 1U];
        for (uint8_t i = 0U; i < parsed.depth; ++i) {
            const detail::XmpStructureNamespaceRef& ref
                = parsed.segments[i].name_space;
            if (ref.uri.empty())
                continue;
            std::string_view decoded_uri;
            if (!detail::xmp_structure_namespace_uri(ref, uri_storage,
                                                     sizeof(uri_storage),
                                                     &decoded_uri)
                || !register_structure_namespace(ctx, decoded_uri)) {
                if (ctx->result.status == XmpDecodeStatus::Ok)
                    stop_parser(ctx, XmpDecodeStatus::Unsupported);
                return false;
            }
        }
        if (charged_bytes)
            *charged_bytes = cost;
        return true;
    }


    static void commit_custom_structure_record(Ctx* ctx,
                                               uint64_t charged_bytes) noexcept
    {
        if (!ctx || !custom_structure_scope(ctx))
            return;
        ++ctx->structure_nodes;
        ctx->structure_request_bytes += charged_bytes;
    }


    static bool xml_whitespace_only(std::string_view text) noexcept
    {
        for (const char c : text) {
            if (!is_ascii_ws(c))
                return false;
        }
        return true;
    }


    static uint64_t frame_text_size(const Frame& frame) noexcept
    {
        return static_cast<uint64_t>(frame.text.size())
               + static_cast<uint64_t>(frame.whitespace_count);
    }


    static void append_packed_whitespace(Frame* frame, std::string_view text)
    {
        if (!frame)
            return;
        frame->compressed_whitespace = true;
        for (const char c : text) {
            const uint8_t code  = c == ' '    ? 0U
                                  : c == '\t' ? 1U
                                  : c == '\n' ? 2U
                                              : 3U;
            const uint32_t slot = frame->whitespace_count % 4U;
            if (slot == 0U)
                frame->whitespace_bits.push_back(0U);
            frame->whitespace_bits.back() |= static_cast<uint8_t>(
                code << (slot * 2U));
            ++frame->whitespace_count;
        }
    }


    static bool materialize_frame_text(Frame* frame)
    {
        if (!frame || !frame->compressed_whitespace)
            return true;
        std::string decoded;
        decoded.reserve(static_cast<size_t>(frame_text_size(*frame)));
        static constexpr char kWhitespace[4] = { ' ', '\t', '\n', '\r' };
        for (uint32_t i = 0U; i < frame->whitespace_count; ++i) {
            const uint32_t slot = i % 4U;
            const uint8_t code  = static_cast<uint8_t>(
                (frame->whitespace_bits[i / 4U] >> (slot * 2U)) & 0x03U);
            decoded.push_back(kWhitespace[code]);
        }
        decoded.append(frame->text);
        frame->text.swap(decoded);
        std::vector<uint8_t> empty;
        frame->whitespace_bits.swap(empty);
        frame->whitespace_count      = 0U;
        frame->compressed_whitespace = false;
        return true;
    }


    static void discard_frame_text(Frame* frame) noexcept
    {
        if (!frame)
            return;
        std::string empty_text;
        std::vector<uint8_t> empty_bits;
        frame->text.swap(empty_text);
        frame->whitespace_bits.swap(empty_bits);
        frame->whitespace_count      = 0U;
        frame->compressed_whitespace = false;
    }


    static bool frame_is_custom_structure(const Ctx* ctx,
                                          const Frame& frame) noexcept
    {
        if (!custom_structure_scope(ctx))
            return false;
        return frame.is_qualified_value_resource || frame.structure_declared
               || frame.is_array_container
               || (frame.is_description && !ctx->path.empty())
               || (frame.contributed_to_path && frame.had_child_element);
    }


    static Frame* find_current_path_owner(Ctx* ctx) noexcept
    {
        if (!ctx || ctx->path.empty())
            return nullptr;
        const uint32_t path_size = static_cast<uint32_t>(ctx->path.size());
        for (size_t i = ctx->stack.size(); i > 0U; --i) {
            Frame& frame = ctx->stack[i - 1U];
            if (frame.contributed_to_path
                && frame.path_len_after == path_size) {
                return &frame;
            }
        }
        return nullptr;
    }


    static bool emit_structure_declaration(Ctx* ctx, std::string_view path,
                                           XmpContainerKind kind,
                                           Frame* owner) noexcept
    {
        if (!ctx || !ctx->store || !custom_structure_scope(ctx)
            || path.empty()) {
            return true;
        }
        if (kind < XmpContainerKind::Struct
            || kind > XmpContainerKind::LangAlt) {
            stop_parser(ctx, XmpDecodeStatus::Malformed);
            return false;
        }
        if (owner && owner->structure_declared) {
            if (owner->structure_kind != kind)
                stop_parser(ctx, XmpDecodeStatus::Malformed);
            return owner->structure_kind == kind;
        }
        if (owner) {
            if (owner->nonwhite_text) {
                stop_parser(ctx, XmpDecodeStatus::Unsupported);
                return false;
            }
            discard_frame_text(owner);
        }
        if (ctx->result.entries_decoded >= ctx->options.limits.max_properties
            || ctx->order_in_block == UINT32_MAX) {
            stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
            return false;
        }
        uint64_t charged_bytes = 0U;
        if (!reserve_custom_structure_record(ctx, path, 0U, &charged_bytes)) {
            return false;
        }

        Entry entry;
        entry.key                   = make_xmp_property_key(ctx->store->arena(),
                                                            ctx->root_schema_ns, path);
        entry.origin.block          = ctx->block;
        entry.origin.order_in_block = ctx->order_in_block;
        entry.origin.wire_type
            = WireType { WireFamily::Other,
                         static_cast<uint16_t>(detail::kXmpStructureWireBase
                                               + static_cast<uint8_t>(kind)) };
        entry.origin.wire_count = 0U;
        entry.flags             = ctx->flags;
        if (ctx->store->add_entry(entry) == kInvalidEntryId) {
            stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
            return false;
        }
        commit_custom_structure_record(ctx, charged_bytes);
        ++ctx->result.entries_decoded;
        ++ctx->order_in_block;
        if (owner) {
            owner->structure_declared = true;
            owner->structure_kind     = kind;
        }
        return true;
    }


    static bool mark_current_path_as_struct(Ctx* ctx) noexcept
    {
        if (!custom_structure_scope(ctx) || ctx->path.empty())
            return true;
        Frame* owner = find_current_path_owner(ctx);
        if (!owner) {
            stop_parser(ctx, XmpDecodeStatus::Malformed);
            return false;
        }
        return emit_structure_declaration(ctx, ctx->path,
                                          XmpContainerKind::Struct, owner);
    }


    static bool
    custom_property_attributes_supported(Ctx* ctx, Attributes atts,
                                         bool* parse_type_resource,
                                         bool* has_property_attributes) noexcept
    {
        if (!parse_type_resource || !has_property_attributes)
            return false;
        *parse_type_resource = false;
        *has_property_attributes = false;
        if (!custom_structure_scope(ctx) || atts.empty())
            return true;
        for (const AttributeView& attr : atts) {
            const NameParts& name = attr.name;
            std::string_view value;
            if (!cstr_view(ctx, attr.value, &value)) {
                return false;
            }
            if (name.uri == kRdfNs && name.local == "parseType"
                && value == "Resource" && !*parse_type_resource) {
                *parse_type_resource = true;
                continue;
            }
            if (name.uri.empty() || name.uri == kRdfNs || name.uri == kXmlNs
                || name.uri == kXmpMetaNs) {
                stop_parser(ctx, XmpDecodeStatus::Unsupported);
                return false;
            }
            *has_property_attributes = true;
        }
        return true;
    }


    static bool
    custom_description_attributes_supported(Ctx* ctx, Attributes atts) noexcept
    {
        if (!custom_structure_scope(ctx) || atts.empty())
            return true;
        for (const AttributeView& attr : atts) {
            std::string_view value;
            if (!cstr_view(ctx, attr.value, &value))
                return false;
            const NameParts& name = attr.name;
            if (name.uri.empty() || name.uri == kRdfNs || name.uri == kXmlNs
                || name.uri == kXmpMetaNs) {
                stop_parser(ctx, XmpDecodeStatus::Unsupported);
                return false;
            }
        }
        return true;
    }


    static bool custom_container_attributes_supported(Ctx* ctx,
                                                      Attributes atts) noexcept
    {
        if (!custom_structure_scope(ctx) || atts.empty())
            return true;
        if (!atts.empty()) {
            stop_parser(ctx, XmpDecodeStatus::Unsupported);
            return false;
        }
        return true;
    }


    static bool
    custom_li_attributes_supported(Ctx* ctx, Attributes atts, bool in_lang_alt,
                                   std::string_view* language,
                                   bool* parse_type_resource) noexcept
    {
        if (!language || !parse_type_resource)
            return false;
        *language            = {};
        *parse_type_resource = false;
        if (!custom_structure_scope(ctx))
            return true;
        const bool has_language = find_xml_lang_attr(ctx, atts, language);
        if (should_stop(ctx))
            return false;
        if (in_lang_alt && !has_language) {
            stop_parser(ctx, XmpDecodeStatus::Unsupported);
            return false;
        }
        if (!in_lang_alt && has_language) {
            stop_parser(ctx, XmpDecodeStatus::Unsupported);
            return false;
        }
        if (atts.empty())
            return true;
        for (const AttributeView& attr : atts) {
            const NameParts& name = attr.name;
            std::string_view value;
            if (!cstr_view(ctx, attr.value, &value)) {
                return false;
            }
            if (name.uri == kXmlNs && name.local == "lang" && in_lang_alt)
                continue;
            if (name.uri == kRdfNs && name.local == "parseType"
                && value == "Resource" && !in_lang_alt
                && !*parse_type_resource) {
                *parse_type_resource = true;
                continue;
            }
            stop_parser(ctx, XmpDecodeStatus::Unsupported);
            return false;
        }
        return true;
    }


    static bool
    custom_qualified_value_attributes_supported(Ctx* ctx,
                                                Attributes atts) noexcept
    {
        if (!custom_structure_scope(ctx) || atts.size() != 1U) {
            stop_parser(ctx, XmpDecodeStatus::Unsupported);
            return false;
        }
        const AttributeView& attr = atts.front();
        std::string_view value;
        if (!cstr_view(ctx, attr.value, &value))
            return false;
        if (attr.name.uri != kRdfNs || attr.name.local != "parseType"
            || value != "Resource") {
            stop_parser(ctx, XmpDecodeStatus::Unsupported);
            return false;
        }
        return true;
    }


    static bool emit_property_text(Ctx* ctx, std::string_view schema_ns,
                                   std::string_view property_path,
                                   std::string_view value) noexcept
    {
        if (!ctx || !ctx->store) {
            return false;
        }
        if (schema_ns.empty() || property_path.empty()) {
            return false;
        }
        if (ctx->omit_jpeg_xmp_link && schema_ns == kXmpNsXmpNote
            && property_path == "HasExtendedXMP") {
            if (ctx->jpeg_xmp_link) {
                detail::JpegXmpLink* link = ctx->jpeg_xmp_link;
                if (link->present) {
                    link->duplicate = true;
                    link->valid = false;
                } else {
                    link->present = true;
                    link->valid   = value.size() == link->guid.size();
                    if (link->valid) {
                        for (size_t i = 0U; i < value.size(); ++i) {
                            const char c = value[i];
                            if (!((c >= '0' && c <= '9')
                                  || (c >= 'A' && c <= 'F')
                                  || (c >= 'a' && c <= 'f'))) {
                                link->valid = false;
                                break;
                            }
                            link->guid[i] = c;
                        }
                    }
                }
            }
            return true;
        }
        if (schema_ns.size() > ctx->options.limits.max_namespace_bytes) {
            stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
            return false;
        }
        if (ctx->result.entries_decoded >= ctx->options.limits.max_properties) {
            stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
            return false;
        }

        const uint64_t max_total = ctx->options.limits.max_total_value_bytes;
        if (max_total != 0U) {
            const uint64_t add = static_cast<uint64_t>(value.size());
            if (add > (UINT64_MAX - ctx->total_value_bytes)
                || ctx->total_value_bytes + add > max_total) {
                stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
                return false;
            }
        }

        if (custom_structure_scope(ctx)
            && (ctx->order_in_block == UINT32_MAX
                || ctx->root_schema_ns != schema_ns)) {
            stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
            return false;
        }
        uint64_t charged_bytes = 0U;
        if (custom_structure_scope(ctx)
            && !reserve_custom_structure_record(ctx, property_path,
                                                value.size(), &charged_bytes)) {
            return false;
        }

        Entry entry;
        entry.key   = make_xmp_property_key(ctx->store->arena(), schema_ns,
                                            property_path);
        entry.value = make_text(ctx->store->arena(), value, TextEncoding::Utf8);
        entry.origin.block          = ctx->block;
        entry.origin.order_in_block = ctx->order_in_block;
        entry.origin.wire_type      = WireType { WireFamily::Other, 0 };
        entry.origin.wire_count     = static_cast<uint32_t>(value.size());
        entry.flags                 = ctx->flags;

        if (ctx->store->add_entry(entry) == kInvalidEntryId) {
            stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
            return false;
        }
        commit_custom_structure_record(ctx, charged_bytes);
        ctx->result.entries_decoded += 1;
        ctx->order_in_block += 1;
        ctx->total_value_bytes += static_cast<uint64_t>(value.size());
        return true;
    }


    // The path representation is identical for fields spelled as elements
    // or abbreviated RDF/XML property attributes.
    static bool append_property_name(Ctx* ctx, NameParts parts) noexcept
    {
        if (parts.uri == ctx->root_schema_ns || parts.uri.empty())
            return path_append_segment(ctx, parts.local, true);
        if (custom_structure_scope(ctx)
            && !register_structure_namespace(ctx, parts.uri))
            return false;
        const auto prefix = portable_nested_prefix_for_xmp_ns(parts.uri);
        if (prefix.empty()) {
            std::string segment;
            return assign_unknown_nested_segment(ctx, parts.uri, parts.local,
                                                 &segment)
                   && path_append_segment(ctx, segment, true);
        }
        return path_append_segment(ctx, prefix, true)
               && path_append_segment(ctx, ":", false)
               && path_append_segment(ctx, parts.local, false);
    }

    // Only the current opening tag can be pending. An ordinary text value or
    // rdf:value child indicates qualifiers, not fields of a resource. Expat's
    // attribute pointers expire at the end of this callback.
    static void
    collect_abbreviated_fields(Ctx* ctx, Attributes atts,
                               bool allow_parse_type_resource = false) noexcept
    {
        const auto& limits = ctx->options.limits;
        for (const AttributeView& attr : atts) {
            const NameParts& name = attr.name;
            if (name.uri == kRdfNs) {
                if (name.local == "parseType" && allow_parse_type_resource)
                    continue;
                if (name.local == "resource" || name.local == "parseType"
                    || name.local == "datatype")
                    return;
            }
        }
        const size_t base = ctx->path.size();
        uint64_t bytes    = 0U;
        uint64_t total    = ctx->total_value_bytes;
        for (const AttributeView& attr : atts) {
            const NameParts& name = attr.name;
            std::string_view attribute_value;
            if (!cstr_view(ctx, attr.value, &attribute_value)) {
                return;
            }
            if (name.uri.empty() || name.local.empty() || name.uri == kRdfNs
                || name.uri == kXmlNs || name.uri == kXmpMetaNs)
                continue;
            if (name.uri.size() > limits.max_namespace_bytes
                || ctx->result.entries_decoded >= limits.max_properties
                || ctx->pending_fields.size()
                       >= limits.max_properties - ctx->result.entries_decoded) {
                stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
                return;
            }
            if (!append_property_name(ctx, name))
                return;
            std::string_view value
                = custom_structure_scope(ctx)
                      ? attribute_value
                      : property_text_value(ctx->root_schema_ns, ctx->path,
                                            attribute_value);
            const bool truncated = limits.max_value_bytes != 0U
                                   && value.size() > limits.max_value_bytes;
            if (truncated)
                value = value.substr(0U, limits.max_value_bytes);
            const uint64_t cost = static_cast<uint64_t>(ctx->path.size())
                                  + static_cast<uint64_t>(value.size());
            if (value.size() > UINT64_MAX - total
                || (limits.max_total_value_bytes != 0U
                    && total + value.size() > limits.max_total_value_bytes)
                || cost > UINT64_MAX - bytes
                || (limits.max_arena_bytes != 0U
                    && bytes + cost > limits.max_arena_bytes)) {
                stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
                return;
            }
            bytes += cost;
            total += value.size();
            ctx->pending_fields.push_back(
                { ctx->path, std::string(value), truncated });
            ctx->path.resize(base);
        }
    }

    static bool flush_abbreviated_fields(Ctx* ctx) noexcept
    {
        for (const auto& field : ctx->pending_fields) {
            if (field.truncated)
                merge_status(&ctx->result, XmpDecodeStatus::OutputTruncated);
            if (!emit_property_text(ctx, ctx->root_schema_ns, field.path,
                                    field.value))
                return false;
        }
        ctx->pending_fields.clear();
        return true;
    }


    static void process_start_element(Ctx* ctx, const XML_Char* name_c,
                                      Attributes atts)
    {
        if (!ctx->stack.empty()) {
            ctx->stack.back().had_child_element = true;
        }

        NameParts parts;
        if (!cstr_name_parts(ctx, name_c, &parts))
            return;
        if (ctx->stack.empty() && ctx->finish_at_root && parts.local != "RDF"
            && parts.local != "xmpmeta") {
            ctx->finish_at_root = false;
        }
        const bool is_rdf     = (parts.uri == kRdfNs);
        const bool is_xml     = (parts.uri == kXmlNs);
        const bool is_desc    = is_rdf && (parts.local == "Description");
        const bool is_seq     = is_rdf
                            && (parts.local == "Seq" || parts.local == "Bag"
                                || parts.local == "Alt");
        const bool is_li = is_rdf && (parts.local == "li");
        bool is_qualified_value     = false;
        bool is_item_type_qualifier = false;

        if (!ctx->stack.empty() && ctx->stack.back().skip_subtree) {
            Frame skipped;
            skipped.skip_subtree    = true;
            skipped.path_len_before = static_cast<uint32_t>(ctx->path.size());
            ctx->stack.push_back(std::move(skipped));
            return;
        }

        if (custom_structure_scope(ctx) && ctx->description_depth > 0U
            && !ctx->stack.empty()) {
            Frame& parent = ctx->stack.back();
            if (parent.is_item_type_qualifier) {
                stop_parser(ctx, XmpDecodeStatus::Unsupported);
                return;
            }
            if (parent.qualified_item_state
                == QualifiedItemState::AwaitValueOrOrdinaryChild) {
                if (is_rdf && parts.local == "value") {
                    if (!ctx->pending_fields.empty()
                        || !parent.structure_declared
                        || parent.structure_kind != XmpContainerKind::Struct) {
                        stop_parser(ctx, XmpDecodeStatus::Unsupported);
                        return;
                    }
                    if (!custom_qualified_value_attributes_supported(ctx,
                                                                     atts)) {
                        return;
                    }
                    parent.qualified_item_state
                        = QualifiedItemState::InValueResource;
                    is_qualified_value = true;
                } else {
                    parent.qualified_item_state = QualifiedItemState::None;
                }
            } else if (parent.qualified_item_state
                       == QualifiedItemState::AwaitType) {
                if (!is_rdf || parts.local != "type" || !atts.empty()
                    || !ctx->pending_fields.empty()) {
                    stop_parser(ctx, XmpDecodeStatus::Unsupported);
                    return;
                }
                parent.qualified_item_state = QualifiedItemState::InType;
                is_item_type_qualifier      = true;
            } else if (parent.qualified_item_state
                       == QualifiedItemState::Complete) {
                stop_parser(ctx, XmpDecodeStatus::Unsupported);
                return;
            }
        }

        if (!ctx->stack.empty()
            && ctx->stack.back().is_qualified_value_resource) {
            if (is_rdf || is_xml) {
                stop_parser(ctx, XmpDecodeStatus::Unsupported);
                return;
            }
        }

        if (!ctx->pending_fields.empty()) {
            if (is_rdf && parts.local == "value" && custom_structure_scope(ctx)
                && !is_qualified_value) {
                stop_parser(ctx, XmpDecodeStatus::Unsupported);
                return;
            }
            if (is_rdf && (parts.local == "value" || is_seq))
                ctx->pending_fields.clear();
            else if (!flush_abbreviated_fields(ctx)) {
                ctx->pending_fields.clear();
                Frame skipped;
                skipped.skip_subtree    = true;
                skipped.path_len_before = static_cast<uint32_t>(
                    ctx->path.size());
                ctx->stack.push_back(std::move(skipped));
                return;
            }
        }

        if (ctx->description_depth > 0U && !ctx->path.empty()
            && custom_structure_scope(ctx) && is_rdf && !is_desc && !is_seq
            && !is_li && !is_qualified_value && !is_item_type_qualifier) {
            stop_parser(ctx, XmpDecodeStatus::Unsupported);
            return;
        }
        if (ctx->description_depth > 0U && !ctx->path.empty()
            && custom_structure_scope(ctx) && is_xml) {
            stop_parser(ctx, XmpDecodeStatus::Unsupported);
            return;
        }

        Frame frame;
        frame.is_rdf             = is_rdf;
        // A qualified property's rdf:value supplies the scalar at the
        // current path. Its qualifiers do not form abbreviated fields.
        frame.is_rdf_value = is_rdf && parts.local == "value"
                             && !ctx->path.empty()
                             && ctx->description_depth > 0U;
        frame.is_description     = is_desc;
        frame.is_array_container = is_seq;
        frame.is_alt_container   = is_rdf && (parts.local == "Alt");
        frame.is_li              = is_li;
        frame.is_nonrdf          = (!is_rdf && !is_xml);
        frame.path_len_before    = static_cast<uint32_t>(ctx->path.size());
        frame.is_qualified_value_resource = is_qualified_value;
        frame.is_item_type_qualifier      = is_item_type_qualifier;
        if (frame.is_item_type_qualifier) {
            frame.contributed_to_path = true;
            if (!path_append_segment(ctx, detail::kXmpItemTypeQualifier, true))
                return;
            frame.path_len_after = static_cast<uint32_t>(ctx->path.size());
        }
        // Older Adobe packets use x:xapmeta and x:xaptk. Both spellings
        // identify the packet serializer outside rdf:RDF.
        if (!ctx->skip_xmp_toolkit && parts.uri == kXmpMetaNs
            && (parts.local == "xmpmeta" || parts.local == "xapmeta")
            && !atts.empty()) {
            const std::string_view toolkit = parts.local == "xapmeta" ? "xaptk"
                                                                      : "xmptk";
            for (const AttributeView& attr : atts) {
                const NameParts& ap = attr.name;
                std::string_view av;
                if (!cstr_view(ctx, attr.value, &av)) {
                    return;
                }
                if (ap.uri == kXmpMetaNs && ap.local == toolkit) {
                    const std::string_view trimmed = trim_ascii_ws(av);
                    (void)emit_property_text(ctx, kXmpMetaNs, "XMPToolkit",
                                             trimmed);
                }
            }
        }

        // Enter rdf:Description scope.
        if (frame.is_description) {
            ctx->description_depth += 1;
            if (!ctx->path.empty() && custom_structure_scope(ctx)) {
                if (!custom_description_attributes_supported(ctx, atts))
                    return;
                if (!mark_current_path_as_struct(ctx))
                    return;
                if (!atts.empty()) {
                    collect_abbreviated_fields(ctx, atts);
                    if (should_stop(ctx))
                        return;
                }
            }
        }

        // If inside an rdf:Description and we see a non-rdf element, treat it as a
        // property path component.
        if (ctx->description_depth > 0 && frame.is_nonrdf) {
            const bool is_root = ctx->path.empty();
            if (!is_root && custom_structure_scope(ctx)) {
                if (parts.uri.empty() || parts.uri == kXmpMetaNs) {
                    stop_parser(ctx, XmpDecodeStatus::Unsupported);
                    return;
                }
                Frame* array = find_nearest_array_container(ctx);
                if (array && array->is_alt_container) {
                    stop_parser(ctx, XmpDecodeStatus::Unsupported);
                    return;
                }
                if (!mark_current_path_as_struct(ctx))
                    return;
            }
            if (is_root) {
                ctx->root_schema_is_custom = false;
                if (ctx->options.preserve_custom_structures) {
                    const uint32_t max_uri = custom_structure_namespace_limit(
                        ctx);
                    if (parts.uri.empty()) {
                        stop_parser(ctx, XmpDecodeStatus::Unsupported);
                        return;
                    }
                    if (parts.uri.size() > max_uri) {
                        stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
                        return;
                    }
                    const bool is_standard
                        = detail::xmp_structure_is_standard_namespace(
                            parts.uri);
                    if (!is_standard
                        && !structure_namespace_registered(ctx, parts.uri)
                        && ctx->structure_namespaces.size()
                               >= kDecodeStructureMaxNamespaces) {
                        stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
                        return;
                    }
                    // Older camera packets use relative names such as
                    // MSImagingV1 for scalar elements as well as attributes.
                    // Structured roots still undergo tree validation.
                    const bool is_custom
                        = detail::xmp_structure_namespace_reference_is_custom(
                            parts.uri);
                    if (!is_standard && !is_custom) {
                        stop_parser(ctx, XmpDecodeStatus::Unsupported);
                        return;
                    }
                    ctx->root_schema_is_custom = is_custom;
                }
                if (custom_structure_scope(ctx)
                    && !add_structure_namespace(ctx, parts.uri)) {
                    return;
                }
                ctx->root_schema_ns.assign(parts.uri.data(), parts.uri.size());
            }
            if (!append_property_name(ctx, parts))
                return;
            frame.contributed_to_path = true;
            frame.path_len_after      = static_cast<uint32_t>(ctx->path.size());

            bool parse_type_resource = false;
            bool has_property_attributes = false;
            if (!custom_property_attributes_supported(
                    ctx, atts, &parse_type_resource, &has_property_attributes)) {
                return;
            }
            if (parse_type_resource
                && !emit_structure_declaration(ctx, ctx->path,
                                               XmpContainerKind::Struct,
                                               &frame)) {
                return;
            }
            if (has_property_attributes) {
                if (!emit_structure_declaration(ctx, ctx->path,
                                                XmpContainerKind::Struct,
                                                &frame)) {
                    return;
                }
                collect_abbreviated_fields(ctx, atts, true);
                if (should_stop(ctx))
                    return;
            }
        }

        // A resource on rdf:value follows the same rules as the property.
        if ((frame.is_rdf_value
             || (ctx->description_depth > 0U && frame.is_nonrdf))
            && !custom_structure_scope(ctx) && !atts.empty()) {
            for (const AttributeView& attr : atts) {
                const NameParts& ap = attr.name;
                std::string_view av;
                if (!cstr_view(ctx, attr.value, &av)) {
                    return;
                }
                if (ap.uri == kRdfNs && ap.local == "resource") {
                    const std::string_view trimmed
                        = property_text_value(ctx->root_schema_ns, ctx->path,
                                              av);
                    (void)emit_property_text(ctx, ctx->root_schema_ns,
                                             ctx->path, trimmed);
                    frame.emitted_resource_val = true;
                    break;
                }
            }
        }

        if (ctx->description_depth > 0 && frame.is_array_container
            && !ctx->path.empty() && custom_structure_scope(ctx)) {
            if (!custom_container_attributes_supported(ctx, atts))
                return;
            Frame* owner = find_current_path_owner(ctx);
            if (!owner) {
                stop_parser(ctx, XmpDecodeStatus::Malformed);
                return;
            }
            const XmpContainerKind kind = frame.is_alt_container
                                              ? XmpContainerKind::LangAlt
                                          : parts.local == "Bag"
                                              ? XmpContainerKind::Bag
                                              : XmpContainerKind::Seq;
            if (!emit_structure_declaration(ctx, ctx->path, kind, owner))
                return;
            frame.structure_declared = true;
            frame.structure_kind     = kind;
        }

        // Array item: append an index to the current property path.
        if (ctx->description_depth > 0 && frame.is_li && !ctx->path.empty()) {
            Frame* container = find_nearest_array_container(ctx);
            if (container) {
                if (container->li_counter == UINT32_MAX) {
                    stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
                    return;
                }
                container->li_counter += 1;
                frame.path_len_before = static_cast<uint32_t>(ctx->path.size());
                frame.contributed_to_path = true;
                std::string_view lang;
                bool parse_type_resource = false;
                if (!custom_li_attributes_supported(ctx, atts,
                                                    container->is_alt_container,
                                                    &lang,
                                                    &parse_type_resource)) {
                    return;
                }
                if (container->is_alt_container) {
                    if (custom_structure_scope(ctx)) {
                        if (!path_append_lang_alt(ctx, lang)) {
                            if (ctx->result.status == XmpDecodeStatus::Ok)
                                stop_parser(ctx, XmpDecodeStatus::Unsupported);
                            return;
                        }
                    } else if (find_xml_lang_attr(ctx, atts, &lang)
                               && path_append_lang_alt(ctx, lang)) {
                        // Keep the historical indexed fallback for non-language Alt items.
                    } else if (!path_append_index(ctx, container->li_counter)) {
                        return;
                    }
                } else if (!path_append_index(ctx, container->li_counter)) {
                    return;
                }
                frame.path_len_after = static_cast<uint32_t>(ctx->path.size());
                if (parse_type_resource
                    && !emit_structure_declaration(ctx, ctx->path,
                                                   XmpContainerKind::Struct,
                                                   &frame)) {
                    return;
                }
                if (parse_type_resource && custom_structure_scope(ctx)) {
                    frame.qualified_item_state
                        = QualifiedItemState::AwaitValueOrOrdinaryChild;
                }
            } else if (custom_structure_scope(ctx)) {
                stop_parser(ctx, XmpDecodeStatus::Unsupported);
                return;
            }
        }

        // Explicit custom structure mode validates its own declaration
        // grammar and rejects unsupported qualifiers before this point.
        if (ctx->description_depth > 0U && !ctx->path.empty()
            && ctx->options.decode_description_attributes && !atts.empty()
            && !custom_structure_scope(ctx)
            && (frame.is_description || frame.is_nonrdf || frame.is_li)) {
            collect_abbreviated_fields(ctx, atts);
            if (should_stop(ctx))
                return;
        }

        ctx->stack.push_back(std::move(frame));

        // Decode attributes on rdf:Description as top-level properties.
        if (ctx->description_depth > 0 && is_desc && ctx->path.empty()
            && ctx->options.decode_description_attributes && !atts.empty()) {
            for (const AttributeView& attr : atts) {
                const NameParts& ap = attr.name;
                std::string_view av;
                if (!cstr_view(ctx, attr.value, &av)) {
                    return;
                }
                // RDF/XML also allows the original unqualified spelling
                // of about. Both name the subject of this description.
                if ((ap.uri.empty() || ap.uri == kRdfNs)
                    && ap.local == "about") {
                    const auto trimmed = property_text_value(kRdfNs, ap.local,
                                                             av);
                    if (!trimmed.empty()) {
                        (void)emit_property_text(ctx, kRdfNs, "About", trimmed);
                    }
                    continue;
                }
                // A flattened description cannot carry a separate resource
                // identifier on reserialization. Keep it visible to callers
                // that request structural preservation, including named edits.
                if (ctx->options.preserve_custom_structures
                    && (ap.uri.empty() || ap.uri == kRdfNs)
                    && (ap.local == "ID" || ap.local == "nodeID")) {
                    (void)emit_property_text(ctx, kRdfNs, ap.local, av);
                    continue;
                }
                if (ap.uri.empty() || ap.local.empty() || ap.uri == kRdfNs
                    || ap.uri == kXmlNs) {
                    continue;
                }
                (void)emit_property_text(ctx, ap.uri, ap.local,
                                         property_text_value(ap.uri, ap.local,
                                                             av));
            }
        }
    }


    static void XMLCALL start_element(void* user_data, const XML_Char* name,
                                      const XML_Char** atts)
    {
        Ctx* ctx = static_cast<Ctx*>(user_data);
        if (should_stop(ctx) || !name)
            return;
        if (ctx->stack.size() >= ctx->options.limits.max_depth) {
            stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
            return;
        }

        // Count each expanded name once, even on elements with no property
        // path. All users share the split names for this callback only.
        if (atts) {
            for (size_t i = 0U; atts[i] && atts[i + 1U]; i += 2U) {
                std::string_view expanded;
                if (!cstr_view(ctx, atts[i], &expanded)) {
                    ctx->attributes.clear();
                    return;
                }
                ctx->attributes.push_back(
                    { split_name(expanded), atts[i + 1U] });
            }
        }
        process_start_element(ctx, name, ctx->attributes);
        ctx->attributes.clear();
    }


    static void XMLCALL end_element(void* user_data, const XML_Char* /*name_c*/)
    {
        Ctx* ctx = reinterpret_cast<Ctx*>(user_data);
        if (should_stop(ctx)) {
            return;
        }
        if (ctx->stack.empty()) {
            stop_parser(ctx, XmpDecodeStatus::Malformed);
            return;
        }
        if (ctx->stack.back().skip_subtree) {
            ctx->stack.pop_back();
            return;
        }

        bool flush_failed = false;
        if (!ctx->pending_fields.empty()) {
            if (!flush_abbreviated_fields(ctx)) {
                ctx->pending_fields.clear();
                flush_failed = true;
            } else {
                // A record containing only attributes is not an empty scalar.
                ctx->stack.back().had_child_element = true;
            }
        }
        Frame frame = std::move(ctx->stack.back());
        ctx->stack.pop_back();

        if (flush_failed) {
            if (frame.contributed_to_path) {
                if (frame.path_len_before <= ctx->path.size()) {
                    ctx->path.resize(frame.path_len_before);
                } else {
                    stop_parser(ctx, XmpDecodeStatus::Malformed);
                    return;
                }
                if (ctx->path.empty()) {
                    ctx->root_schema_ns.clear();
                    ctx->root_schema_is_custom = false;
                }
            }
            if (frame.is_description) {
                if (ctx->description_depth == 0U) {
                    stop_parser(ctx, XmpDecodeStatus::Malformed);
                    return;
                }
                ctx->description_depth -= 1U;
            }
            return;
        }

        if (!charge_decode_work(ctx, static_cast<uint64_t>(frame.text.size())))
            return;

        if (custom_structure_scope(ctx) && frame.text_exceeds_structure_budget
            && !frame_is_custom_structure(ctx, frame)) {
            stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
            return;
        }
        if (custom_structure_scope(ctx)
            && !frame_is_custom_structure(ctx, frame) && frame.text_truncated) {
            merge_status(&ctx->result, XmpDecodeStatus::OutputTruncated);
        }
        if (custom_structure_scope(ctx)
            && !frame_is_custom_structure(ctx, frame)) {
            (void)materialize_frame_text(&frame);
        }

        if (frame.is_qualified_value_resource) {
            if (frame.nonwhite_text) {
                stop_parser(ctx, XmpDecodeStatus::Unsupported);
                return;
            }
            if (ctx->stack.empty() || !ctx->stack.back().is_li
                || ctx->stack.back().qualified_item_state
                       != QualifiedItemState::InValueResource) {
                stop_parser(ctx, XmpDecodeStatus::Malformed);
                return;
            }
            ctx->stack.back().qualified_item_state
                = QualifiedItemState::AwaitType;
        }

        if (frame.is_item_type_qualifier) {
            if (frame.had_child_element || !frame.nonwhite_text) {
                stop_parser(ctx, XmpDecodeStatus::Unsupported);
                return;
            }
            if (ctx->stack.empty() || !ctx->stack.back().is_li
                || ctx->stack.back().qualified_item_state
                       != QualifiedItemState::InType) {
                stop_parser(ctx, XmpDecodeStatus::Malformed);
                return;
            }
            if (!emit_property_text(ctx, ctx->root_schema_ns, ctx->path,
                                    frame.text)) {
                return;
            }
            ctx->stack.back().qualified_item_state
                = QualifiedItemState::Complete;
        }

        if (frame.is_li
            && frame.qualified_item_state == QualifiedItemState::AwaitType) {
            stop_parser(ctx, XmpDecodeStatus::Unsupported);
            return;
        }

        // Emit element/li text values (leaf-only). Preserve explicit empty
        // values so XMP->XMP round-trip doesn't drop empty properties.
        if (ctx->description_depth > 0 && !ctx->path.empty()
            && !frame.emitted_resource_val && !frame.had_child_element) {
            if (frame.structure_declared && custom_structure_scope(ctx)) {
                // The explicit marker represents an empty struct/array node.
            } else if (frame.is_li || frame.is_nonrdf
                       || (frame.is_rdf_value
                           && !frame.is_qualified_value_resource)) {
                const std::string_view text
                    = custom_structure_scope(ctx)
                          ? std::string_view(frame.text)
                          : property_text_value(ctx->root_schema_ns, ctx->path,
                                                frame.text);
                (void)emit_property_text(ctx, ctx->root_schema_ns, ctx->path,
                                         text);
            } else if (frame.is_array_container && frame.li_counter == 0U) {
                (void)emit_property_text(ctx, ctx->root_schema_ns, ctx->path,
                                         std::string_view {});
            }
        }

        // Restore the property path.
        if (frame.contributed_to_path) {
            if (frame.path_len_before <= ctx->path.size()) {
                ctx->path.resize(frame.path_len_before);
            } else {
                stop_parser(ctx, XmpDecodeStatus::Malformed);
                return;
            }
            if (ctx->path.empty()) {
                ctx->root_schema_ns.clear();
                ctx->root_schema_is_custom = false;
            }
        }

        if (frame.is_description) {
            if (ctx->description_depth == 0) {
                stop_parser(ctx, XmpDecodeStatus::Malformed);
                return;
            }
            ctx->description_depth -= 1;
        }

        if (ctx->stack.empty() && ctx->finish_at_root && !should_stop(ctx)) {
            ctx->root_complete = true;
            XML_StopParser(ctx->parser, XML_FALSE);
        }
    }


    static void XMLCALL char_data(void* user_data, const XML_Char* s, int len)
    {
        Ctx* ctx = reinterpret_cast<Ctx*>(user_data);
        if (should_stop(ctx) || !s || len <= 0) {
            return;
        }
        if (ctx->stack.empty()) {
            return;
        }

        Frame& frame = ctx->stack.back();
        if (frame.skip_subtree)
            return;
        if (ctx->description_depth == 0 || ctx->path.empty()) {
            return;
        }
        if (!charge_decode_work(ctx, static_cast<uint64_t>(len)))
            return;
        const std::string_view chunk(s, static_cast<size_t>(len));
        if (!ctx->pending_fields.empty() && !xml_whitespace_only(chunk))
            ctx->pending_fields.clear();
        if (frame_is_custom_structure(ctx, frame)) {
            if (!xml_whitespace_only(chunk)) {
                frame.nonwhite_text = true;
                stop_parser(ctx, XmpDecodeStatus::Unsupported);
            }
            return;
        }
        if (!frame.is_li && !frame.is_nonrdf && !frame.is_rdf_value
            && !frame.is_item_type_qualifier) {
            return;
        }
        if (frame.emitted_resource_val) {
            return;
        }

        const uint32_t max_val   = ctx->options.limits.max_value_bytes;
        const uint64_t max_total = ctx->options.limits.max_total_value_bytes;
        if (custom_structure_scope(ctx) && !xml_whitespace_only(chunk))
            frame.nonwhite_text = true;

        const uint32_t want   = static_cast<uint32_t>(len);
        const uint64_t have64 = frame_text_size(frame);
        if (have64 > UINT32_MAX) {
            stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
            return;
        }
        const uint32_t have = static_cast<uint32_t>(have64);
        uint32_t avail      = 0;
        if (max_val == 0U || have < max_val) {
            avail = (max_val == 0U) ? want : (max_val - have);
        }
        uint32_t take = want;
        if (avail < take) {
            take                 = avail;
            frame.text_truncated = true;
            if (!custom_structure_scope(ctx))
                merge_status(&ctx->result, XmpDecodeStatus::OutputTruncated);
        }

        if (take == 0) {
            return;
        }

        const uint64_t retained_size = static_cast<uint64_t>(
                                           frame_text_size(frame))
                                       + static_cast<uint64_t>(take);
        if (custom_structure_scope(ctx)
            && retained_size > kDecodeStructureMaxRequestBytes) {
            frame.text_exceeds_structure_budget = true;
        }

        if (max_total != 0U && !custom_structure_scope(ctx)) {
            const uint64_t add = static_cast<uint64_t>(take);
            if (add > (UINT64_MAX - ctx->total_value_bytes)
                || ctx->total_value_bytes + add > max_total) {
                stop_parser(ctx, XmpDecodeStatus::LimitExceeded);
                return;
            }
        }

        const std::string_view retained(s, static_cast<size_t>(take));
        if (custom_structure_scope(ctx)
            && frame.text_exceeds_structure_budget) {
            return;
        }
        if (custom_structure_scope(ctx) && frame.text.empty()
            && !frame.nonwhite_text && xml_whitespace_only(retained)) {
            append_packed_whitespace(&frame, retained);
        } else {
            if (custom_structure_scope(ctx))
                (void)materialize_frame_text(&frame);
            frame.text.append(s, static_cast<size_t>(take));
        }
    }

#endif  // OPENMETA_HAS_EXPAT

#if defined(OPENMETA_HAS_EXPAT) && OPENMETA_HAS_EXPAT
    static constexpr size_t kJpegApp1PayloadMaxBytes        = 65533U;
    static constexpr size_t kJpegStandardXmpIdentifierBytes = sizeof(
        "http://ns.adobe.com/xap/1.0/");
    static constexpr size_t kEmptyJpegXmpMaxBytes
        = kJpegApp1PayloadMaxBytes - kJpegStandardXmpIdentifierBytes;
    static constexpr uint64_t kEmptyJpegXmpMaxExpatMemoryBytes = 256ULL
                                                                 * 1024ULL;

    struct EmptyJpegXmpProbe final {
        XML_Parser parser      = nullptr;
        uint8_t depth          = 0U;
        bool valid             = true;
        bool wrapped           = false;
        bool root_closed       = false;
        bool rdf_seen          = false;
        bool description_seen  = false;
        bool packet_begin_seen = false;
        bool packet_end_seen   = false;
    };

    static void stop_empty_xmp_probe(EmptyJpegXmpProbe* probe) noexcept
    {
        probe->valid = false;
        XML_StopParser(probe->parser, XML_FALSE);
    }

    static bool empty_xml_attributes(const XML_Char** attributes) noexcept
    {
        return !attributes || !attributes[0];
    }

    static bool
    empty_description_attributes(const XML_Char** attributes) noexcept
    {
        if (empty_xml_attributes(attributes))
            return true;
        const NameParts parts = split_name(attributes[0]);
        return attributes[1] && !attributes[2] && parts.uri == kRdfNs
               && parts.local == "about" && attributes[1][0] == '\0';
    }

    static void XMLCALL empty_xmp_start_element(void* user_data,
                                                const XML_Char* name,
                                                const XML_Char** attributes)
    {
        EmptyJpegXmpProbe* probe  = static_cast<EmptyJpegXmpProbe*>(user_data);
        const NameParts parts     = split_name(name);
        const bool is_rdf         = parts.uri == kRdfNs;
        const bool is_rdf_root    = is_rdf && parts.local == "RDF";
        const bool is_description = is_rdf && parts.local == "Description";
        const bool is_xmpmeta     = parts.uri == kXmpMetaNs
                                && parts.local == "xmpmeta";
        if (probe->root_closed || probe->depth >= 3U) {
            stop_empty_xmp_probe(probe);
            return;
        }

        if (probe->depth == 0U) {
            if (empty_xml_attributes(attributes) && is_rdf_root) {
                probe->rdf_seen = true;
            } else if (empty_xml_attributes(attributes) && is_xmpmeta) {
                probe->wrapped = true;
            } else {
                stop_empty_xmp_probe(probe);
                return;
            }
        } else if (probe->wrapped && probe->depth == 1U && !probe->rdf_seen
                   && is_rdf_root && empty_xml_attributes(attributes)) {
            probe->rdf_seen = true;
        } else if (((probe->wrapped && probe->depth == 2U)
                    || (!probe->wrapped && probe->depth == 1U))
                   && !probe->description_seen && is_description
                   && empty_description_attributes(attributes)) {
            probe->description_seen = true;
        } else {
            stop_empty_xmp_probe(probe);
            return;
        }
        ++probe->depth;
    }

    static void XMLCALL empty_xmp_end_element(void* user_data, const XML_Char*)
    {
        EmptyJpegXmpProbe* probe = static_cast<EmptyJpegXmpProbe*>(user_data);
        if (probe->valid && --probe->depth == 0U)
            probe->root_closed = true;
    }

    static void XMLCALL empty_xmp_default_handler(void* user_data,
                                                  const XML_Char* text,
                                                  int length)
    {
        EmptyJpegXmpProbe* probe = static_cast<EmptyJpegXmpProbe*>(user_data);
        if (length < 0
            || (length != 0
                && !xml_whitespace_only(
                    std::string_view(text, static_cast<size_t>(length))))) {
            stop_empty_xmp_probe(probe);
        }
    }

    static void XMLCALL empty_xmp_xml_decl(void*, const XML_Char*,
                                           const XML_Char*, int)
    {
    }

    static bool is_writable_xpacket_begin(const XML_Char* data) noexcept
    {
        const std::string_view contents = trim_ascii_ws(data ? data : "");
        return contents == "begin='' id='W5M0MpCehiHzreSzNTczkc9d'"
               || contents == "begin=\"\" id=\"W5M0MpCehiHzreSzNTczkc9d\""
               || contents
                      == "begin='\xEF\xBB\xBF' id='W5M0MpCehiHzreSzNTczkc9d'"
               || contents
                      == "begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"";
    }

    static bool is_writable_xpacket_end(const XML_Char* data) noexcept
    {
        const std::string_view contents = trim_ascii_ws(data ? data : "");
        return contents == "end='w'" || contents == "end=\"w\"";
    }

    static void XMLCALL empty_xmp_processing_instruction(void* user_data,
                                                         const XML_Char* target,
                                                         const XML_Char* data)
    {
        EmptyJpegXmpProbe* probe = static_cast<EmptyJpegXmpProbe*>(user_data);
        if (std::string_view(target) != "xpacket") {
            stop_empty_xmp_probe(probe);
            return;
        }
        // Limit the exception to ordinary, writable XMP wrappers. Any
        // unrecognized instruction must survive or prevent the edit.
        if (probe->depth == 0U && !probe->root_closed
            && !probe->packet_begin_seen && is_writable_xpacket_begin(data)) {
            probe->packet_begin_seen = true;
            return;
        }
        if (probe->depth == 0U && probe->root_closed && probe->packet_begin_seen
            && !probe->packet_end_seen && is_writable_xpacket_end(data)) {
            probe->packet_end_seen = true;
            return;
        }
        stop_empty_xmp_probe(probe);
    }

    static void XMLCALL empty_xmp_reject_doctype(void* user_data,
                                                 const XML_Char*,
                                                 const XML_Char*,
                                                 const XML_Char*, int)
    {
        stop_empty_xmp_probe(static_cast<EmptyJpegXmpProbe*>(user_data));
    }
    struct XmpRootProbe final {
        XML_Parser parser = nullptr;
        bool recognized   = false;
    };

    static void XMLCALL probe_xmp_root(void* user, const XML_Char* name,
                                       const XML_Char**)
    {
        XmpRootProbe* probe = static_cast<XmpRootProbe*>(user);
        const NameParts parts = split_name(name);
        probe->recognized     = (parts.uri == kRdfNs && parts.local == "RDF")
                            || (parts.uri == kXmpMetaNs
                                && parts.local == "xmpmeta");
        XML_StopParser(probe->parser, XML_FALSE);
    }

    static void XMLCALL reject_probe_doctype(void* user, const XML_Char*,
                                             const XML_Char*, const XML_Char*,
                                             int)
    {
        XML_StopParser(static_cast<XmpRootProbe*>(user)->parser, XML_FALSE);
    }

    // A linked JPEG edit only needs the byte ranges of top-level roots.
    // Keep nested values opaque. Expat supplies the expanded names, order
    // and element boundaries, even with arbitrary namespace prefixes.
    static constexpr XmpDecodeLimits kXmpIndexLimits {};
    static_assert(kXmpIndexLimits.max_input_bytes
                  <= std::numeric_limits<int>::max());

    enum class XmpIndexKind : uint8_t {
        Wrapper,
        Rdf,
        Description,
        Property,
        Nested,
    };

    struct XmpIndexFrame final {
        XmpIndexKind kind = XmpIndexKind::Nested;
        uint32_t index    = 0U;
        uint32_t open_end = 0U;
        bool self_closing = false;
    };

    struct XmpIndex final {
        XML_Parser parser = nullptr;
        std::span<const std::byte> packet;
        detail::JpegXmpLayout* layout = nullptr;
        std::array<XmpIndexFrame, kXmpIndexLimits.max_depth> stack {};
        uint32_t depth                      = 0U;
        uint64_t name_storage_bytes         = 0U;
        bool valid                          = true;
        bool root_seen                      = false;
        bool root_closed                    = false;
        bool rdf_closed                     = false;
        bool current_description_about_seen = false;
        bool packet_begin_seen              = false;
        bool packet_end_seen                = false;
    };

    static bool xmp_index_add_name_bytes(XmpIndex* index,
                                         uint64_t amount) noexcept
    {
        if (amount
            > kXmpIndexLimits.max_arena_bytes - index->name_storage_bytes) {
            return false;
        }
        index->name_storage_bytes += amount;
        return true;
    }

    static bool xmp_index_xml_view(const XML_Char* value, size_t limit,
                                   std::string_view* out) noexcept
    {
        if (!value) {
            *out = {};
            return true;
        }
        size_t length = 0U;
        while (length <= limit && value[length] != '\0')
            ++length;
        if (length > limit)
            return false;
        *out = std::string_view(reinterpret_cast<const char*>(value), length);
        return true;
    }

    static bool xmp_index_name_parts(const XML_Char* value,
                                     NameParts* out) noexcept
    {
        std::string_view name;
        const size_t max_name
            = static_cast<size_t>(kXmpIndexLimits.max_namespace_bytes)
              + static_cast<size_t>(kXmpIndexLimits.max_path_bytes) + 1U;
        if (!xmp_index_xml_view(value, max_name, &name))
            return false;
        const NameParts parts = split_name(name);
        if (parts.uri.size() > kXmpIndexLimits.max_namespace_bytes
            || parts.local.empty()
            || parts.local.size() > kXmpIndexLimits.max_path_bytes) {
            return false;
        }
        *out = parts;
        return true;
    }

    static bool xmp_index_event_range(XmpIndex* index, uint32_t* begin,
                                      uint32_t* end) noexcept
    {
#    if XML_MAJOR_VERSION > 2 \
        || (XML_MAJOR_VERSION == 2 && XML_MINOR_VERSION >= 9)
        const int64_t byte_index  = XML_GetCurrentByteIndex64(index->parser);
        const uint64_t byte_count = XML_GetCurrentByteCount64(index->parser);
#    else
        const XML_Index byte_index = XML_GetCurrentByteIndex(index->parser);
        const int byte_count       = XML_GetCurrentByteCount(index->parser);
#    endif
        if (byte_index < 0 || byte_count == 0)
            return false;
        const uint64_t first = static_cast<uint64_t>(byte_index);
        const uint64_t count = static_cast<uint64_t>(byte_count);
        if (first > index->packet.size()
            || count > index->packet.size() - static_cast<size_t>(first)) {
            return false;
        }
        *begin = static_cast<uint32_t>(first);
        *end   = static_cast<uint32_t>(first + count);
        return true;
    }

    static bool xmp_index_open_event(XmpIndex* index, uint32_t* begin,
                                     uint32_t* end, bool* self_closing) noexcept
    {
        if (!xmp_index_event_range(index, begin, end) || *end <= *begin + 1U) {
            return false;
        }
        const char* data = reinterpret_cast<const char*>(index->packet.data());
        if (data[*begin] != '<' || data[*end - 1U] != '>')
            return false;
        *self_closing = data[*end - 2U] == '/';
        return true;
    }

    static bool
    xmp_index_context_attributes(XmpIndexKind kind,
                                 const XML_Char** attributes) noexcept
    {
        if (!attributes || !attributes[0])
            return true;
        NameParts parts;
        return kind == XmpIndexKind::Wrapper && !attributes[2]
               && xmp_index_name_parts(attributes[0], &parts)
               && parts.uri == kXmpMetaNs
               && (parts.local == "xmptk" || parts.local == "xaptk");
    }

    static bool xmp_index_add_property(XmpIndex* index, std::string_view uri,
                                       std::string_view local, uint32_t begin,
                                       uint32_t end,
                                       uint32_t* property_index) noexcept
    {
        if (uri.empty() || uri == kRdfNs || uri == kXmlNs || uri == kXmpMetaNs
            || begin >= end || end > index->packet.size()
            || index->layout->properties.size()
                   >= kXmpIndexLimits.max_properties
            || !xmp_index_add_name_bytes(
                index, static_cast<uint64_t>(uri.size())
                           + static_cast<uint64_t>(local.size()))) {
            return false;
        }
        detail::JpegXmpProperty property;
        property.uri.assign(uri.data(), uri.size());
        property.local.assign(local.data(), local.size());
        property.begin = begin;
        property.end   = end;
        if (property_index) {
            *property_index = static_cast<uint32_t>(
                index->layout->properties.size());
        }
        index->layout->properties.push_back(std::move(property));
        return true;
    }

    static bool xmp_index_add_description_attribute(
        XmpIndex* index, const XML_Char* name, const XML_Char* attribute_value,
        uint32_t attribute_begin, uint32_t attribute_end,
        uint32_t description_index) noexcept
    {
        NameParts parts;
        if (!xmp_index_name_parts(name, &parts))
            return false;
        if ((parts.uri.empty() || parts.uri == kRdfNs)
            && parts.local == "about") {
            if (index->current_description_about_seen)
                return false;
            std::string_view about;
            if (!xmp_index_xml_view(attribute_value,
                                    kXmpIndexLimits.max_namespace_bytes,
                                    &about)) {
                return false;
            }
            if (trim_ascii_ws(about) != about)
                return false;
            index->current_description_about_seen = true;
            if (description_index == 0U) {
                if (!xmp_index_add_name_bytes(index, static_cast<uint64_t>(
                                                         about.size()))) {
                    return false;
                }
                index->layout->about.assign(about.data(), about.size());
            } else if (index->layout->about != about) {
                return false;
            }
            return true;
        }
        if (!xmp_index_add_property(index, parts.uri, parts.local,
                                    attribute_begin, attribute_end, nullptr)) {
            return false;
        }
        detail::JpegXmpDescription& description
            = index->layout->descriptions[description_index];
        ++description.count;
        return true;
    }

    // Namespace declarations are absent from Expat's attribute array.
    // Match its ordered name/value pairs to the quoted byte ranges only
    // within the already validated opening tag. DTDs are forbidden, so
    // there are no defaulted attributes to account for.
    static bool xmp_index_map_description_attributes(
        XmpIndex* index, const XML_Char** attributes, uint32_t tag_begin,
        uint32_t event_end, uint32_t description_index) noexcept
    {
        const char* data = reinterpret_cast<const char*>(index->packet.data());
        size_t cursor    = static_cast<size_t>(tag_begin) + 1U;
        const size_t limit = event_end;
        while (cursor < limit && !is_ascii_ws(data[cursor])
               && data[cursor] != '/' && data[cursor] != '>')
            ++cursor;
        while (cursor < limit) {
            while (cursor < limit && is_ascii_ws(data[cursor]))
                ++cursor;
            if (cursor == limit)
                return false;
            if (data[cursor] == '>' || data[cursor] == '/')
                return !attributes || !attributes[0];
            const size_t name_begin = cursor;
            while (cursor < limit && !is_ascii_ws(data[cursor])
                   && data[cursor] != '=')
                ++cursor;
            const std::string_view name(data + name_begin, cursor - name_begin);
            while (cursor < limit && is_ascii_ws(data[cursor]))
                ++cursor;
            if (cursor == limit || data[cursor++] != '=')
                return false;
            while (cursor < limit && is_ascii_ws(data[cursor]))
                ++cursor;
            if (cursor == limit
                || (data[cursor] != '\'' && data[cursor] != '"'))
                return false;
            const char quote = data[cursor++];
            while (cursor < limit && data[cursor] != quote)
                ++cursor;
            if (cursor == limit)
                return false;
            ++cursor;
            if (name == "xmlns" || name.starts_with("xmlns:"))
                continue;
            if (!attributes || !attributes[0] || !attributes[1]
                || !xmp_index_add_description_attribute(
                    index, attributes[0], attributes[1],
                    static_cast<uint32_t>(name_begin),
                    static_cast<uint32_t>(cursor), description_index))
                return false;
            attributes += 2U;
        }
        return false;
    }

    static void xmp_index_reject(XmpIndex* index) noexcept
    {
        if (!index)
            return;
        index->valid = false;
        if (index->parser)
            XML_StopParser(index->parser, XML_FALSE);
    }

    static void XMLCALL xmp_index_namespace(void* user_data,
                                            const XML_Char* prefix,
                                            const XML_Char* uri)
    {
        XmpIndex* index = static_cast<XmpIndex*>(user_data);
        std::string_view prefix_view;
        std::string_view uri_view;
        if (!index->valid
            || !xmp_index_xml_view(prefix, kXmpIndexLimits.max_path_bytes,
                                   &prefix_view)
            || !xmp_index_xml_view(uri, kXmpIndexLimits.max_namespace_bytes,
                                   &uri_view)) {
            xmp_index_reject(index);
        }
    }

    static void XMLCALL xmp_index_start_element(void* user_data,
                                                const XML_Char* name,
                                                const XML_Char** attributes)
    {
        XmpIndex* index = static_cast<XmpIndex*>(user_data);
        if (!index || !index->valid)
            return;
        NameParts parts;
        if (!xmp_index_name_parts(name, &parts)
            || index->depth >= kXmpIndexLimits.max_depth) {
            xmp_index_reject(index);
            return;
        }
        uint32_t tag_begin = 0U;
        uint32_t event_end = 0U;
        bool self_closing  = false;
        if (!xmp_index_open_event(index, &tag_begin, &event_end,
                                  &self_closing)) {
            xmp_index_reject(index);
            return;
        }

        XmpIndexKind kind          = XmpIndexKind::Nested;
        uint32_t description_index = 0U;
        uint32_t property_index    = 0U;
        if (index->depth == 0U) {
            if (index->root_seen) {
                xmp_index_reject(index);
                return;
            }
            index->root_seen = true;
            if (parts.uri == kRdfNs && parts.local == "RDF") {
                kind = XmpIndexKind::Rdf;
            } else if (parts.uri == kXmpMetaNs
                       && (parts.local == "xmpmeta"
                           || parts.local == "xapmeta")) {
                kind = XmpIndexKind::Wrapper;
            } else {
                xmp_index_reject(index);
                return;
            }
        } else {
            const XmpIndexFrame& parent = index->stack[index->depth - 1U];
            if (parent.kind == XmpIndexKind::Wrapper) {
                if (index->rdf_closed || parts.uri != kRdfNs
                    || parts.local != "RDF") {
                    xmp_index_reject(index);
                    return;
                }
                kind = XmpIndexKind::Rdf;
            } else if (parent.kind == XmpIndexKind::Rdf) {
                if (parts.uri != kRdfNs || parts.local != "Description"
                    || index->layout->descriptions.size()
                           >= kXmpIndexLimits.max_properties) {
                    xmp_index_reject(index);
                    return;
                }
                kind              = XmpIndexKind::Description;
                description_index = static_cast<uint32_t>(
                    index->layout->descriptions.size());
                detail::JpegXmpDescription description;
                description.begin = tag_begin;
                description.first = static_cast<uint32_t>(
                    index->layout->properties.size());
                index->layout->descriptions.push_back(description);
                index->current_description_about_seen = false;
            } else if (parent.kind == XmpIndexKind::Description) {
                kind              = XmpIndexKind::Property;
                description_index = parent.index;
                if (!xmp_index_add_property(index, parts.uri, parts.local,
                                            tag_begin, event_end,
                                            &property_index)) {
                    xmp_index_reject(index);
                    return;
                }
                detail::JpegXmpDescription& description
                    = index->layout->descriptions[description_index];
                ++description.count;
            } else {
                kind           = XmpIndexKind::Nested;
                property_index = parent.index;
            }
        }

        const uint32_t open_end = event_end;
        if ((kind == XmpIndexKind::Wrapper || kind == XmpIndexKind::Rdf)
            && !xmp_index_context_attributes(kind, attributes)) {
            xmp_index_reject(index);
            return;
        }
        if (kind == XmpIndexKind::Description
            && !xmp_index_map_description_attributes(index, attributes,
                                                     tag_begin, event_end,
                                                     description_index)) {
            xmp_index_reject(index);
            return;
        }
        if (kind == XmpIndexKind::Description) {
            if (description_index != 0U
                && !index->current_description_about_seen
                && !index->layout->about.empty()) {
                xmp_index_reject(index);
                return;
            }
            detail::JpegXmpDescription& description
                = index->layout->descriptions[description_index];
            description.open_end = open_end;
            if (self_closing) {
                description.close_begin = open_end;
                description.end         = open_end;
            }
        }
        const uint32_t frame_index = kind == XmpIndexKind::Description
                                         ? description_index
                                         : property_index;
        index->stack[index->depth] = XmpIndexFrame { kind, frame_index,
                                                     open_end, self_closing };
        ++index->depth;
    }

    static void XMLCALL xmp_index_end_element(void* user_data, const XML_Char*)
    {
        XmpIndex* index = static_cast<XmpIndex*>(user_data);
        if (!index || !index->valid || index->depth == 0U) {
            xmp_index_reject(index);
            return;
        }
        XmpIndexFrame frame = index->stack[index->depth - 1U];
        if (!frame.self_closing) {
            uint32_t close_begin = 0U;
            uint32_t end         = 0U;
            if (!xmp_index_event_range(index, &close_begin, &end)
                || close_begin < frame.open_end) {
                xmp_index_reject(index);
                return;
            }
            if (frame.kind == XmpIndexKind::Description) {
                detail::JpegXmpDescription& description
                    = index->layout->descriptions[frame.index];
                description.close_begin = close_begin;
                description.end         = end;
            } else if (frame.kind == XmpIndexKind::Property) {
                index->layout->properties[frame.index].end = end;
            } else if (frame.kind == XmpIndexKind::Rdf) {
                index->layout->rdf_close = close_begin;
                index->rdf_closed        = true;
            }
        } else if (frame.kind == XmpIndexKind::Rdf) {
            index->layout->rdf_close = frame.open_end;
            index->rdf_closed        = true;
        }
        if (--index->depth == 0U) {
            index->root_closed = true;
        }
    }

    static bool xmp_index_inside_property(const XmpIndex& index) noexcept
    {
        if (index.depth == 0U)
            return false;
        const auto kind = index.stack[index.depth - 1U].kind;
        return kind == XmpIndexKind::Property || kind == XmpIndexKind::Nested;
    }

    static void XMLCALL xmp_index_other_markup(void* user_data,
                                               const XML_Char* text, int length)
    {
        XmpIndex& index = *static_cast<XmpIndex*>(user_data);
        if (length > 0 && !xmp_index_inside_property(index)
            && !xml_whitespace_only(
                std::string_view(text, static_cast<size_t>(length))))
            index.layout->has_other_markup = true;
    }

    static void XMLCALL xmp_index_character_data(void* user_data,
                                                 const XML_Char* text,
                                                 int length)
    {
        XmpIndex* index = static_cast<XmpIndex*>(user_data);
        if (!index || !index->valid || length < 0) {
            xmp_index_reject(index);
            return;
        }
        if (xmp_index_inside_property(*index))
            return;
        if (length
            && !xml_whitespace_only(
                std::string_view(text, static_cast<size_t>(length))))
            xmp_index_reject(index);
    }

    static void XMLCALL xmp_index_xml_decl(void* user_data,
                                           const XML_Char* version,
                                           const XML_Char* encoding, int)
    {
        XmpIndex* index = static_cast<XmpIndex*>(user_data);
        std::string_view version_view;
        std::string_view encoding_view;
        if (!index || !index->valid
            || !xmp_index_xml_view(version, 16U, &version_view)
            || (!version_view.empty() && version_view != "1.0")
            || !xmp_index_xml_view(encoding, 16U, &encoding_view)) {
            xmp_index_reject(index);
            return;
        }
        if (encoding_view.empty())
            return;
        if (encoding_view.size() != 5U || encoding_view[3] != '-'
            || encoding_view[4] != '8') {
            xmp_index_reject(index);
            return;
        }
        const char first  = encoding_view[0];
        const char second = encoding_view[1];
        const char third  = encoding_view[2];
        if ((first != 'U' && first != 'u') || (second != 'T' && second != 't')
            || (third != 'F' && third != 'f')) {
            xmp_index_reject(index);
        }
    }

    static void XMLCALL xmp_index_processing_instruction(void* user_data,
                                                         const XML_Char* target,
                                                         const XML_Char* data)
    {
        XmpIndex* index = static_cast<XmpIndex*>(user_data);
        if (!index || !index->valid)
            return;
        if (xmp_index_inside_property(*index))
            return;
        if (index->depth != 0U || !target
            || std::string_view(target) != "xpacket") {
            xmp_index_reject(index);
            return;
        }
        if (!index->root_seen && !index->packet_begin_seen
            && is_writable_xpacket_begin(data)) {
            index->packet_begin_seen = true;
            return;
        }
        if (index->root_closed && index->packet_begin_seen
            && !index->packet_end_seen && is_writable_xpacket_end(data)) {
            index->packet_end_seen = true;
            return;
        }
        xmp_index_reject(index);
    }

    static void XMLCALL xmp_index_reject_doctype(void* user_data,
                                                 const XML_Char*,
                                                 const XML_Char*,
                                                 const XML_Char*, int)
    {
        xmp_index_reject(static_cast<XmpIndex*>(user_data));
    }

    static void XMLCALL xmp_index_reject_entity(
        void* user_data, const XML_Char*, int, const XML_Char*, int,
        const XML_Char*, const XML_Char*, const XML_Char*, const XML_Char*)
    {
        xmp_index_reject(static_cast<XmpIndex*>(user_data));
    }

    static int XMLCALL xmp_index_reject_external_entity(XML_Parser parser,
                                                        const XML_Char*,
                                                        const XML_Char*,
                                                        const XML_Char*,
                                                        const XML_Char*)
    {
        xmp_index_reject(static_cast<XmpIndex*>(XML_GetUserData(parser)));
        return XML_STATUS_ERROR;
    }

    static bool xmp_index_utf8_packet(std::span<const std::byte> packet) noexcept
    {
        for (const std::byte value : packet) {
            if (value == std::byte { 0 })
                return false;
        }
        if (packet.size() >= 2U
            && ((packet[0] == std::byte { 0xfe }
                 && packet[1] == std::byte { 0xff })
                || (packet[0] == std::byte { 0xff }
                    && packet[1] == std::byte { 0xfe }))) {
            return false;
        }
        return true;
    }

    static bool
    xmp_index_output_within_budget(const XmpIndex& index,
                                   const ExpatAllocationScope& scope) noexcept
    {
        uint64_t output_bytes
            = static_cast<uint64_t>(index.layout->properties.capacity())
                  * static_cast<uint64_t>(sizeof(detail::JpegXmpProperty))
              + static_cast<uint64_t>(index.layout->descriptions.capacity())
                    * static_cast<uint64_t>(sizeof(detail::JpegXmpDescription))
              + static_cast<uint64_t>(index.layout->about.capacity());
        for (const detail::JpegXmpProperty& property :
             index.layout->properties) {
            const uint64_t string_bytes
                = static_cast<uint64_t>(property.uri.capacity())
                  + static_cast<uint64_t>(property.local.capacity());
            if (string_bytes > UINT64_MAX - output_bytes)
                return false;
            output_bytes += string_bytes;
        }
        if (scope.allocated_bytes > kDefaultDecodeWorkBytes
            || output_bytes > kDefaultDecodeWorkBytes - scope.allocated_bytes) {
            return false;
        }
        return index.name_storage_bytes <= kXmpIndexLimits.max_arena_bytes;
    }

    static bool
    xmp_index_layout_ranges_valid(const detail::JpegXmpLayout& layout,
                                  size_t packet_size) noexcept
    {
        if (layout.descriptions.empty() || layout.rdf_close > packet_size)
            return false;
        size_t next_property              = 0U;
        uint32_t previous_description_end = 0U;
        for (const detail::JpegXmpDescription& description :
             layout.descriptions) {
            if (description.begin >= description.open_end
                || description.open_end > description.close_begin
                || description.close_begin > description.end
                || description.end > packet_size
                || description.begin < previous_description_end
                || description.first != next_property
                || description.first > layout.properties.size()
                || description.count
                       > layout.properties.size() - description.first) {
                return false;
            }
            uint32_t previous_property_end = description.begin;
            for (uint32_t i = 0U; i < description.count; ++i) {
                const detail::JpegXmpProperty& property
                    = layout.properties[description.first + i];
                if (property.begin < description.begin
                    || property.begin < previous_property_end
                    || property.begin >= property.end
                    || property.end > description.end) {
                    return false;
                }
                if (property.begin < description.open_end) {
                    if (property.end > description.open_end)
                        return false;
                } else if (property.end > description.close_begin) {
                    return false;
                }
                previous_property_end = property.end;
            }
            next_property += description.count;
            previous_description_end = description.end;
        }
        return next_property == layout.properties.size()
               && layout.descriptions.back().end <= layout.rdf_close;
    }
#endif

}  // namespace

bool
detail::looks_like_xmp_packet(std::span<const std::byte> bytes,
                              uint64_t work_left, bool* limited) noexcept
{
    if (bytes.empty()) {
        return false;
    }
    const size_t n = (bytes.size() < 8192U) ? bytes.size() : 8192U;
    const std::string_view head(reinterpret_cast<const char*>(bytes.data()), n);
    if (head.find("<x:xmpmeta") != std::string_view::npos
        || head.find("<xmp:xmpmeta") != std::string_view::npos
        || head.find("<rdf:RDF") != std::string_view::npos
        || head.find("xmlns:rdf=") != std::string_view::npos) {
        return true;
    }
#if defined(OPENMETA_HAS_EXPAT) && OPENMETA_HAS_EXPAT
    // Let Expat recognize UTF-16 and alternate RDF prefixes. A namespace
    // inside a comment or unrelated root is insufficient evidence.
    if (is_utf16_packet(bytes)
        || (head.find("RDF") != std::string_view::npos
            && head.find(kRdfNs) != std::string_view::npos)) {
        XmpRootProbe probe;
        ExpatAllocationScope scope(effective_expat_memory_limit(work_left, n));
        probe.parser = XML_ParserCreate_MM(nullptr, &kExpatMemorySuite, "|");
        if (!probe.parser) {
            *limited = true;
            return false;
        }
        XML_SetUserData(probe.parser, &probe);
        XML_SetStartElementHandler(probe.parser, &probe_xmp_root);
        XML_SetStartDoctypeDeclHandler(probe.parser, &reject_probe_doctype);
        (void)XML_Parse(probe.parser, head.data(), static_cast<int>(n),
                        XML_FALSE);
        XML_ParserFree(probe.parser);
        if (scope.limit_exceeded || scope.allocation_failed
            || scope.ownership_violation) {
            *limited = true;
            return false;
        }
        return probe.recognized;
    }
#else
    (void)work_left;
    (void)limited;
#endif
    return false;
}


bool
detail::is_empty_jpeg_xmp_packet(std::span<const std::byte> packet) noexcept
{
#if defined(OPENMETA_HAS_EXPAT) && OPENMETA_HAS_EXPAT
    if (packet.empty() || packet.size() > kEmptyJpegXmpMaxBytes)
        return false;

    ExpatAllocationScope scope(kEmptyJpegXmpMaxExpatMemoryBytes);
    EmptyJpegXmpProbe probe;
    probe.parser = XML_ParserCreate_MM(nullptr, &kExpatMemorySuite, "|");
    if (!probe.parser)
        return false;

    XML_SetUserData(probe.parser, &probe);
    XML_SetElementHandler(probe.parser, &empty_xmp_start_element,
                          &empty_xmp_end_element);
    // The default handler receives unclaimed content, including comments
    // and CDATA delimiters. Only XML whitespace is allowed there.
    XML_SetDefaultHandler(probe.parser, &empty_xmp_default_handler);
    XML_SetXmlDeclHandler(probe.parser, &empty_xmp_xml_decl);
    XML_SetProcessingInstructionHandler(probe.parser,
                                        &empty_xmp_processing_instruction);
    XML_SetStartDoctypeDeclHandler(probe.parser, &empty_xmp_reject_doctype);
    (void)XML_SetParamEntityParsing(probe.parser,
                                    XML_PARAM_ENTITY_PARSING_NEVER);

    const XML_Status status
        = XML_Parse(probe.parser, reinterpret_cast<const char*>(packet.data()),
                    static_cast<int>(packet.size()), XML_TRUE);
    const bool parsed = status == XML_STATUS_OK && probe.valid
                        && probe.root_closed && probe.rdf_seen
                        && probe.depth == 0U
                        && (probe.packet_begin_seen == probe.packet_end_seen);
    XML_ParserFree(probe.parser);

    return parsed && !scope.limit_exceeded && !scope.allocation_failed
           && !scope.ownership_violation && scope.allocated_bytes == 0U;
#else
    (void)packet;
    return false;
#endif
}


bool
detail::index_jpeg_xmp_packet(std::span<const std::byte> packet,
                              JpegXmpLayout* out) noexcept
{
#if defined(OPENMETA_HAS_EXPAT) && OPENMETA_HAS_EXPAT
    // Reserve room for names and both tables even at the default cap of
    // 200,000 properties and descriptions. Check actual capacities below.
    constexpr uint64_t kIndexExpatWorkBytes = kDefaultDecodeWorkBytes
                                              - kXmpIndexLimits.max_arena_bytes
                                              - 32ULL * 1024ULL * 1024ULL;
    if (!out || packet.empty()
        || packet.size() > kXmpIndexLimits.max_input_bytes
        || !xmp_index_utf8_packet(packet)) {
        return false;
    }

    JpegXmpLayout layout;
    XmpIndex index;
    index.packet = packet;
    index.layout = &layout;

    ExpatAllocationScope allocation_scope(
        effective_expat_memory_limit(kIndexExpatWorkBytes,
                                     static_cast<uint64_t>(packet.size())));
    index.parser = XML_ParserCreate_MM(nullptr, &kExpatMemorySuite, "|");
    if (!index.parser)
        return false;

    XML_SetUserData(index.parser, &index);
    XML_SetNamespaceDeclHandler(index.parser, &xmp_index_namespace, nullptr);
    XML_SetElementHandler(index.parser, &xmp_index_start_element,
                          &xmp_index_end_element);
    XML_SetCharacterDataHandler(index.parser, &xmp_index_character_data);
    XML_SetDefaultHandler(index.parser, &xmp_index_other_markup);
    XML_SetXmlDeclHandler(index.parser, &xmp_index_xml_decl);
    XML_SetProcessingInstructionHandler(index.parser,
                                        &xmp_index_processing_instruction);
    XML_SetStartDoctypeDeclHandler(index.parser, &xmp_index_reject_doctype);
    XML_SetEntityDeclHandler(index.parser, &xmp_index_reject_entity);
    XML_SetExternalEntityRefHandler(index.parser,
                                    &xmp_index_reject_external_entity);
    (void)XML_SetParamEntityParsing(index.parser,
                                    XML_PARAM_ENTITY_PARSING_NEVER);
#    if OPENMETA_EXPAT_HAS_REPARSE_DEFERRAL
    (void)XML_SetReparseDeferralEnabled(index.parser, XML_TRUE);
#    endif

    const XML_Status status
        = XML_Parse(index.parser, reinterpret_cast<const char*>(packet.data()),
                    static_cast<int>(packet.size()), XML_TRUE);
    const bool shape_ok
        = status == XML_STATUS_OK && index.valid && index.root_seen
          && index.root_closed && index.rdf_closed
          && !layout.descriptions.empty() && index.depth == 0U
          && (index.packet_begin_seen == index.packet_end_seen)
          && xmp_index_layout_ranges_valid(layout, packet.size())
          && xmp_index_output_within_budget(index, allocation_scope);
    XML_ParserFree(index.parser);
    index.parser = nullptr;
    if (!shape_ok || allocation_scope.limit_exceeded
        || allocation_scope.allocation_failed
        || allocation_scope.ownership_violation
        || allocation_scope.allocated_bytes != 0U) {
        return false;
    }
    *out = std::move(layout);
    return true;
#else
    (void)packet;
    (void)out;
    return false;
#endif
}


static XmpDecodeResult
decode_xmp_packet_impl(std::span<const std::byte> xmp_bytes, MetaStore& store,
                       EntryFlags flags, const XmpDecodeOptions& options,
                       detail::JpegXmpLink* jpeg_xmp_link,
                       bool omit_jpeg_xmp_link,
                       bool skip_xmp_toolkit) noexcept
{
    XmpDecodeResult result;

    store.constrain_resources(options.limits.max_properties,
                              options.limits.max_arena_bytes);
    if (store.resource_limit_exceeded()) {
        result.status = XmpDecodeStatus::LimitExceeded;
        return result;
    }

    const uint64_t max_in = options.limits.max_input_bytes;
    if (max_in != 0U && xmp_bytes.size() > max_in) {
        result.status = XmpDecodeStatus::LimitExceeded;
        return result;
    }

#if defined(OPENMETA_HAS_EXPAT) && OPENMETA_HAS_EXPAT
    const uint64_t work_limit  = effective_decode_work_limit(options.limits);
    const uint64_t input_bytes = static_cast<uint64_t>(xmp_bytes.size());
    result.decode_work_bytes   = std::min(work_limit, input_bytes);
    if (xmp_bytes.size() > work_limit) {
        result.status = XmpDecodeStatus::LimitExceeded;
        return result;
    }

    // Keep the BOM and complete UTF-16 units. Let the parser locate the
    // matching root end so container padding is ignored as it is for UTF-8.
    const bool utf16 = is_utf16_packet(xmp_bytes);
    const std::span<const std::byte> pkt
        = utf16 ? xmp_bytes : normalize_xmp_packet(xmp_bytes);
    if (pkt.empty()) {
        result.status = XmpDecodeStatus::Unsupported;
        return result;
    }

    const size_t packet_begin = store.entries().size();
    Ctx ctx;
    ctx.store = &store;
    ctx.block = store.add_block(BlockInfo {});
    if (ctx.block == kInvalidBlockId) {
        result.status = XmpDecodeStatus::LimitExceeded;
        return result;
    }
    ctx.finish_at_root          = utf16;
    ctx.flags                   = flags;
    ctx.options                 = options;
    ctx.jpeg_xmp_link           = jpeg_xmp_link;
    ctx.omit_jpeg_xmp_link      = omit_jpeg_xmp_link;
    ctx.skip_xmp_toolkit        = skip_xmp_toolkit;
    ctx.result                  = result;
    ctx.result.status           = XmpDecodeStatus::Ok;
    ctx.result.entries_decoded  = 0U;
    const uint32_t path_reserve = options.preserve_custom_structures
                                      ? std::min(options.limits.max_path_bytes,
                                                 kDecodeStructureMaxPathBytes)
                                      : options.limits.max_path_bytes;
    ctx.path.reserve(path_reserve);
    ctx.stack.reserve(options.limits.max_depth);
    if (options.preserve_custom_structures)
        ctx.structure_namespaces.reserve(kDecodeStructureMaxNamespaces);

    ExpatAllocationScope allocation_scope(
        effective_expat_memory_limit(work_limit, input_bytes));
    ctx.parser = XML_ParserCreate_MM(nullptr, &kExpatMemorySuite, "|");
    if (!ctx.parser) {
        result = ctx.result;
        if (allocation_scope.allocated_bytes != 0U)
            allocation_scope.ownership_violation = true;
        result.status = allocation_scope.limit_exceeded
                                || allocation_scope.allocation_failed
                            ? XmpDecodeStatus::LimitExceeded
                            : XmpDecodeStatus::Malformed;
        return result;
    }

    XML_SetUserData(ctx.parser, &ctx);
    XML_SetNamespaceDeclHandler(ctx.parser, &start_namespace_decl, nullptr);
    XML_SetElementHandler(ctx.parser, &start_element, &end_element);
    XML_SetCharacterDataHandler(ctx.parser, &char_data);
    XML_SetStartDoctypeDeclHandler(ctx.parser, &start_doctype_decl);
    XML_SetEntityDeclHandler(ctx.parser, &entity_decl);
    XML_SetExternalEntityRefHandler(ctx.parser, &external_entity_ref_handler);
    (void)XML_SetParamEntityParsing(ctx.parser, XML_PARAM_ENTITY_PARSING_NEVER);
    // The parser aborts on DOCTYPE and entity declarations. Keep the
    // allocation and work budgets independent of Expat's build-only DTD
    // feature macros, which are not part of every installed header.
#    if OPENMETA_EXPAT_HAS_REPARSE_DEFERRAL
    (void)XML_SetReparseDeferralEnabled(ctx.parser, XML_TRUE);
#    endif

    const char* data = reinterpret_cast<const char*>(pkt.data());
    const int size   = (pkt.size() > static_cast<size_t>(INT32_MAX))
                           ? INT32_MAX
                           : static_cast<int>(pkt.size());

    if (pkt.size() > static_cast<size_t>(INT32_MAX)) {
        stop_parser(&ctx, XmpDecodeStatus::LimitExceeded);
    } else {
        const XML_Status st = XML_Parse(ctx.parser, data, size, XML_TRUE);
        if (allocation_scope.limit_exceeded) {
            merge_status(&ctx.result, XmpDecodeStatus::LimitExceeded);
        } else if (allocation_scope.ownership_violation) {
            merge_status(&ctx.result, XmpDecodeStatus::Malformed);
        } else if (st == XML_STATUS_ERROR
                   && (ctx.result.status == XmpDecodeStatus::Ok
                       || ctx.result.status
                              == XmpDecodeStatus::OutputTruncated)) {
            // Treat "not XML" as Unsupported, otherwise Malformed.
            const enum XML_Error err = XML_GetErrorCode(ctx.parser);
            if (ctx.root_complete && err == XML_ERROR_ABORTED) {
                // UTF-16 root was fully parsed before the container trailer.
            } else if (err == XML_ERROR_SYNTAX
                       || err == XML_ERROR_NO_ELEMENTS) {
                merge_status(&ctx.result, XmpDecodeStatus::Unsupported);
            } else {
                merge_status(&ctx.result, XmpDecodeStatus::Malformed);
            }
        }
    }

    XML_ParserFree(ctx.parser);
    ctx.parser = nullptr;

    if (allocation_scope.limit_exceeded)
        merge_status(&ctx.result, XmpDecodeStatus::LimitExceeded);
    if (allocation_scope.allocation_failed)
        merge_status(&ctx.result, XmpDecodeStatus::LimitExceeded);
    if (allocation_scope.allocated_bytes != 0U)
        allocation_scope.ownership_violation = true;
    if (allocation_scope.ownership_violation)
        merge_status(&ctx.result, XmpDecodeStatus::Malformed);

    if (options.preserve_custom_structures
        && ctx.result.status == XmpDecodeStatus::Ok) {
        detail::XmpStructureTree tree;
        // The append API validates this packet. Previously decoded packets
        // may be equivalent or competing providers. Validate their combined
        // structure when projecting or validating the finalized store.
        const detail::XmpStructureBuildResult structure_result
            = detail::prepare_xmp_structure_tree_range(store, packet_begin,
                                                       store.entries().size(),
                                                       XmpStructureLimits {},
                                                       &tree);
        if (structure_result.status
            == detail::XmpStructureStatus::InvalidMetadata)
            merge_status(&ctx.result, XmpDecodeStatus::Malformed);
        else if (structure_result.status
                 == detail::XmpStructureStatus::LimitExceeded)
            merge_status(&ctx.result, XmpDecodeStatus::LimitExceeded);
        else if (structure_result.status
                 == detail::XmpStructureStatus::InvalidOptions)
            merge_status(&ctx.result, XmpDecodeStatus::Unsupported);
    }

    result = ctx.result;
    if (store.resource_limit_exceeded()) {
        merge_status(&result, XmpDecodeStatus::LimitExceeded);
    }
    if (result.status == XmpDecodeStatus::Malformed
        && options.malformed_mode == XmpDecodeMalformedMode::OutputTruncated) {
        result.status = XmpDecodeStatus::OutputTruncated;
    }
    return result;
#else
    (void)store;
    (void)flags;
    (void)options;
    (void)jpeg_xmp_link;
    (void)omit_jpeg_xmp_link;
    (void)skip_xmp_toolkit;
    result.status = XmpDecodeStatus::Unsupported;
    return result;
#endif
}


XmpDecodeResult
decode_xmp_packet(std::span<const std::byte> xmp_bytes, MetaStore& store,
                  EntryFlags flags, const XmpDecodeOptions& options) noexcept
{
    return decode_xmp_packet_impl(xmp_bytes, store, flags, options, nullptr,
                                  false, false);
}


namespace detail {

static XmpDecodeResult
jpeg_xmp_extension_failure(const XmpDecodeResult& decoded,
                           XmpDecodeStatus status) noexcept
{
    XmpDecodeResult result = decoded;
    result.status          = status;
    result.entries_decoded = 0U;
    return result;
}

XmpDecodeResult
decode_jpeg_xmp_main_packet(std::span<const std::byte> packet, MetaStore& store,
                            EntryFlags flags, const XmpDecodeOptions& options,
                            JpegXmpLink* link) noexcept
{
    if (link) {
        *link = JpegXmpLink {};
    }
    return decode_xmp_packet_impl(packet, store, flags, options, link, true,
                                  false);
}


XmpDecodeResult
decode_jpeg_xmp_extension_packet(std::span<const std::byte> packet,
                                 MetaStore& store, EntryFlags flags,
                                 const XmpDecodeOptions& options) noexcept
{
    MetaStore decoded_store;
    const XmpDecodeResult decoded = decode_xmp_packet_impl(
        packet, decoded_store, flags, options, nullptr, true, true);
    if (decoded.status != XmpDecodeStatus::Ok) {
        return jpeg_xmp_extension_failure(decoded, decoded.status);
    }
    if (decoded_store.entries().empty()) {
        return decoded;
    }
    if (store.is_finalized()) {
        return jpeg_xmp_extension_failure(decoded,
                                          XmpDecodeStatus::LimitExceeded);
    }

    const size_t entry_count = decoded_store.entries().size();
    for (const Entry& entry : decoded_store.entries()) {
        if (entry.key.kind != MetaKeyKind::XmpProperty) {
            return jpeg_xmp_extension_failure(decoded,
                                              XmpDecodeStatus::Malformed);
        }
    }
    const size_t arena_bytes = decoded_store.arena().bytes().size();
    const size_t target_entries = store.entries().size();
    const uint32_t target_blocks = store.block_count();
    const size_t target_arena_bytes = store.arena().bytes().size();
    if (entry_count > static_cast<size_t>(UINT32_MAX) - target_entries
        || target_blocks == UINT32_MAX
        || arena_bytes > static_cast<size_t>(UINT32_MAX) - target_arena_bytes) {
        return jpeg_xmp_extension_failure(decoded,
                                          XmpDecodeStatus::LimitExceeded);
    }

    const uint32_t entry_capacity
        = static_cast<uint32_t>(target_entries + entry_count);
    const uint32_t block_capacity = target_blocks + 1U;
    store.reserve(block_capacity, entry_capacity,
                  target_arena_bytes + arena_bytes);
    if (store.resource_limit_exceeded()) {
        return jpeg_xmp_extension_failure(decoded,
                                          XmpDecodeStatus::LimitExceeded);
    }

    const BlockId block = store.add_block(BlockInfo {});
    if (block == kInvalidBlockId) {
        return jpeg_xmp_extension_failure(decoded,
                                          XmpDecodeStatus::LimitExceeded);
    }
    const ByteSpan copied_arena
        = store.arena().append(decoded_store.arena().bytes());
    if (copied_arena.size != arena_bytes) {
        return jpeg_xmp_extension_failure(decoded,
                                          XmpDecodeStatus::LimitExceeded);
    }

    for (const Entry& source_entry : decoded_store.entries()) {
        Entry entry = source_entry;
        entry.origin.block = block;
        entry.key.data.xmp_property.schema_ns.offset
            += copied_arena.offset;
        entry.key.data.xmp_property.property_path.offset
            += copied_arena.offset;
        if (entry.value.kind == MetaValueKind::Array
            || entry.value.kind == MetaValueKind::Bytes
            || entry.value.kind == MetaValueKind::Text) {
            entry.value.data.span.offset += copied_arena.offset;
        }
        if (store.add_entry(entry) == kInvalidEntryId) {
            return jpeg_xmp_extension_failure(decoded,
                                              XmpDecodeStatus::LimitExceeded);
        }
    }
    return decoded;
}

}  // namespace detail

XmpDecodeResult
measure_xmp_packet(std::span<const std::byte> xmp_bytes,
                   const XmpDecodeOptions& options) noexcept
{
    MetaStore scratch;
    return decode_xmp_packet(xmp_bytes, scratch, EntryFlags::None, options);
}

}  // namespace openmeta
