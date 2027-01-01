// SPDX-License-Identifier: Apache-2.0

#include "jpeg_xmp_split_internal.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>
#include <vector>

namespace openmeta::detail {
namespace {

    static constexpr uint64_t kMaxPortableXmpBytes  = 64ULL * 1024ULL * 1024ULL;

    static constexpr std::string_view kXmlDeclaration
        = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
    static constexpr std::string_view kXmpMetaStart
        = "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\" x:xmptk=\"OpenMeta\">\n";
    // The toolkit descriptor belongs to the standard packet. Repeating it
    // would expose a duplicate XMPToolkit property after logical decoding.
    static constexpr std::string_view kExtendedMetaStart
        = "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">\n";
    static constexpr std::string_view kRdfIndent   = "  ";
    static constexpr std::string_view kRdfTagStart = "<rdf:RDF";
    static constexpr std::string_view kDescriptionPrefix
        = "    <rdf:Description rdf:about=\"";
    static constexpr std::string_view kDescriptionSuffix = "\">\n";
    static constexpr std::string_view kDescriptionEnd = "</rdf:Description>";
    static constexpr std::string_view kPacketTreeEnd
        = "    </rdf:Description>\n  </rdf:RDF>\n</x:xmpmeta>\n";
    static constexpr std::string_view kRdfNamespaceBinding
        = "xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"";
    static constexpr std::string_view kCompactRdfTag
        = "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">";
    static constexpr std::string_view kPacketBegin
        = "<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>\n";
    static constexpr std::string_view kPacketEnd = "<?xpacket end=\"w\"?>\n";
    static constexpr std::string_view kLinkBegin
        = "      <xmpNote:HasExtendedXMP xmlns:xmpNote=\"";
    static constexpr std::string_view kXmpNoteNamespace
        = "http://ns.adobe.com/xmp/note/";
    static constexpr std::string_view kLinkMiddle = "\">";
    static constexpr std::string_view kLinkEnd = "</xmpNote:HasExtendedXMP>\n";
    static constexpr std::string_view kPropertyIndent = "      ";

    struct PropertyRange final {
        uint32_t begin = 0U;
        uint32_t size  = 0U;
    };

    struct Candidate final {
        uint32_t property_index = 0U;
        uint32_t property_size  = 0U;
    };

    struct PacketLayout final {
        size_t rdf_begin = 0U;
        size_t rdf_size  = 0U;
        std::string_view description;
        std::string_view description_xml;
        std::vector<PropertyRange> properties;
    };

    static bool starts_at(std::string_view input, size_t position,
                          std::string_view expected) noexcept
    {
        return position <= input.size()
               && expected.size() <= input.size() - position
               && input.substr(position, expected.size()) == expected;
    }

    static bool xml_space(char c) noexcept
    {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    }

    static bool xml_name_start(char c) noexcept
    {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
    }

    static bool xml_name_char(char c) noexcept
    {
        return xml_name_start(c) || (c >= '0' && c <= '9') || c == ':'
               || c == '-' || c == '.';
    }

    static bool scan_tag_end(std::string_view input, size_t begin,
                             size_t name_end, size_t* end, bool* empty) noexcept
    {
        if (!end || !empty || begin >= input.size() || input[begin] != '<')
            return false;
        char quote = '\0';
        for (size_t position = name_end; position < input.size(); ++position) {
            const char c = input[position];
            if (quote != '\0') {
                if (c == quote)
                    quote = '\0';
                if (c == '<')
                    return false;
                continue;
            }
            if (c == '\'' || c == '"') {
                quote = c;
            } else if (c == '<') {
                return false;
            } else if (c == '>') {
                *end   = position + 1U;
                *empty = position > name_end && input[position - 1U] == '/';
                return true;
            }
        }
        return false;
    }

    static bool scan_element(std::string_view input, size_t begin,
                             size_t* end) noexcept
    {
        if (!end)
            return false;
        std::array<std::string_view, 128U> names {};
        size_t depth    = 0U;
        size_t position = begin;
        while (position < input.size()) {
            if (input[position] != '<') {
                ++position;
                continue;
            }
            if (position + 1U >= input.size() || input[position + 1U] == '!'
                || input[position + 1U] == '?') {
                return false;
            }
            const bool tag_closing  = input[position + 1U] == '/';
            const size_t name_begin = position + (tag_closing ? 2U : 1U);
            if (name_begin >= input.size()
                || !xml_name_start(input[name_begin])) {
                return false;
            }
            size_t name_end = name_begin + 1U;
            while (name_end < input.size() && xml_name_char(input[name_end]))
                ++name_end;
            const std::string_view tag_name
                = input.substr(name_begin, name_end - name_begin);
            if (name_end >= input.size()
                || (!xml_space(input[name_end]) && input[name_end] != '/'
                    && input[name_end] != '>')) {
                return false;
            }
            if (tag_closing && input[name_end] != '>')
                return false;
            bool tag_empty = false;
            size_t tag_end = 0U;
            if (!scan_tag_end(input, position, name_end, &tag_end, &tag_empty)
                || (tag_closing && tag_empty)) {
                return false;
            }
            if (tag_closing) {
                if (depth == 0U || names[depth - 1U] != tag_name)
                    return false;
                --depth;
                if (depth == 0U) {
                    *end = tag_end;
                    return true;
                }
            } else if (!tag_empty) {
                if (depth >= names.size())
                    return false;
                names[depth] = tag_name;
                ++depth;
            } else if (depth == 0U) {
                *end = tag_end;
                return true;
            }
            position = tag_end;
        }
        return false;
    }

    static bool parse_portable_packet(std::string_view input,
                                      PacketLayout* layout) noexcept
    {
        if (!layout || !starts_at(input, 0U, kXmlDeclaration))
            return false;
        size_t position = kXmlDeclaration.size();
        if (!starts_at(input, position, kXmpMetaStart))
            return false;
        position += kXmpMetaStart.size();
        if (!starts_at(input, position, kRdfIndent))
            return false;
        position += kRdfIndent.size();

        size_t rdf_end         = 0U;
        bool rdf_empty         = false;
        const size_t rdf_begin = position;
        if (!starts_at(input, rdf_begin, kRdfTagStart)
            || !scan_tag_end(input, rdf_begin, rdf_begin + kRdfTagStart.size(),
                             &rdf_end, &rdf_empty)
            || rdf_empty) {
            return false;
        }
        const std::string_view rdf_tag = input.substr(rdf_begin,
                                                      rdf_end - rdf_begin);
        if (rdf_tag.find(kRdfNamespaceBinding) == std::string_view::npos
            || !starts_at(input, rdf_end, "\n")) {
            return false;
        }
        layout->rdf_begin = rdf_begin;
        layout->rdf_size  = rdf_end - rdf_begin;
        position          = rdf_end + 1U;

        // Preserve the generated, already escaped subject in both packets.
        // Accept only the writer's single-attribute Description opening.
        if (!starts_at(input, position, kDescriptionPrefix))
            return false;
        const size_t description_begin = position;
        const size_t end
            = input.find_first_of("\"<", position + kDescriptionPrefix.size());
        if (end == std::string_view::npos
            || !starts_at(input, end, kDescriptionSuffix))
            return false;
        layout->description = input.substr(position,
                                           end + kDescriptionSuffix.size()
                                               - position);
        position += layout->description.size();
        layout->properties.clear();
        for (;;) {
            while (position < input.size() && xml_space(input[position]))
                ++position;
            if (starts_at(input, position, kDescriptionEnd)) {
                position += kDescriptionEnd.size();
                layout->description_xml = input.substr(description_begin,
                                                       position
                                                           - description_begin);
                break;
            }
            if (position >= input.size() || input[position] != '<')
                return false;
            size_t property_end = 0U;
            if (!scan_element(input, position, &property_end)
                || property_end <= position || position > UINT32_MAX
                || property_end - position > UINT32_MAX) {
                return false;
            }
            layout->properties.push_back(PropertyRange {
                static_cast<uint32_t>(position),
                static_cast<uint32_t>(property_end - position),
            });
            position = property_end;
        }

        constexpr std::string_view kAfterDescription
            = "\n  </rdf:RDF>\n</x:xmpmeta>\n";
        if (!starts_at(input, position, kAfterDescription))
            return false;
        position += kAfterDescription.size();
        return position == input.size();
    }

    static bool candidate_before(const Candidate& left,
                                 const Candidate& right) noexcept
    {
        if (left.property_size != right.property_size)
            return left.property_size > right.property_size;
        return left.property_index < right.property_index;
    }

    static bool add_size(uint64_t* total, uint64_t value) noexcept
    {
        if (!total || value > UINT64_MAX - *total)
            return false;
        *total += value;
        return true;
    }

    static uint64_t property_cost(const PropertyRange& property) noexcept
    {
        return static_cast<uint64_t>(property.size)
               + static_cast<uint64_t>(kPropertyIndent.size()) + 1U;
    }

    static uint64_t link_size() noexcept
    {
        return static_cast<uint64_t>(kLinkBegin.size())
               + static_cast<uint64_t>(kXmpNoteNamespace.size())
               + static_cast<uint64_t>(kLinkMiddle.size())
               + static_cast<uint64_t>(JpegXmpGuid {}.size())
               + static_cast<uint64_t>(kLinkEnd.size());
    }

    static bool tree_base_size(std::string_view start, size_t rdf_size,
                               size_t description_size, uint64_t* size) noexcept
    {
        if (!size)
            return false;
        uint64_t total = static_cast<uint64_t>(start.size());
        if (!add_size(&total, static_cast<uint64_t>(kRdfIndent.size()))
            || !add_size(&total, static_cast<uint64_t>(rdf_size))
            || !add_size(&total, 1U)
            || !add_size(&total, static_cast<uint64_t>(description_size))
            || !add_size(&total, static_cast<uint64_t>(kPacketTreeEnd.size()))) {
            return false;
        }
        *size = total;
        return true;
    }

    static bool append(std::vector<std::byte>* output, std::string_view text,
                       uint64_t expected_size) noexcept
    {
        if (!output || output->size() > expected_size
            || text.size() > expected_size - output->size()) {
            return false;
        }
        const auto* bytes = reinterpret_cast<const std::byte*>(text.data());
        output->insert(output->end(), bytes, bytes + text.size());
        return true;
    }

    static bool append_tree_start(std::vector<std::byte>* output,
                                  std::string_view start,
                                  std::string_view rdf_tag,
                                  std::string_view description,
                                  uint64_t expected_size) noexcept
    {
        return append(output, start, expected_size)
               && append(output, kRdfIndent, expected_size)
               && append(output, rdf_tag, expected_size)
               && append(output, "\n", expected_size)
               && append(output, description, expected_size);
    }

    static bool append_properties(std::vector<std::byte>* output,
                                  std::string_view input,
                                  const PacketLayout& layout,
                                  std::span<const uint8_t> moved,
                                  bool take_moved,
                                  uint64_t expected_size) noexcept
    {
        for (size_t i = 0U; i < layout.properties.size(); ++i) {
            if ((moved[i] != 0U) != take_moved)
                continue;
            const PropertyRange property = layout.properties[i];
            const size_t begin           = static_cast<size_t>(property.begin);
            const size_t size            = static_cast<size_t>(property.size);
            if (begin > input.size() || size > input.size() - begin
                || !append(output, kPropertyIndent, expected_size)
                || !append(output, input.substr(begin, size), expected_size)
                || !append(output, "\n", expected_size)) {
                return false;
            }
        }
        return true;
    }

    static bool build_extended(std::vector<std::byte>* output,
                               std::string_view input,
                               const PacketLayout& layout,
                               std::span<const uint8_t> moved,
                               uint64_t expected_size) noexcept
    {
        const std::string_view rdf_tag = input.substr(layout.rdf_begin,
                                                      layout.rdf_size);
        output->clear();
        output->reserve(static_cast<size_t>(expected_size));
        return append_tree_start(output, kExtendedMetaStart, rdf_tag,
                                 layout.description, expected_size)
               && append_properties(output, input, layout, moved, true,
                                    expected_size)
               && append(output, kPacketTreeEnd, expected_size)
               && output->size() == expected_size;
    }

    static bool append_link(std::vector<std::byte>* output,
                            const JpegXmpGuid& guid,
                            uint64_t expected_size) noexcept
    {
        return append(output, kLinkBegin, expected_size)
               && append(output, kXmpNoteNamespace, expected_size)
               && append(output, kLinkMiddle, expected_size)
               && append(output, std::string_view(guid.data(), guid.size()),
                         expected_size)
               && append(output, kLinkEnd, expected_size);
    }

    static bool
    build_standard(std::vector<std::byte>* output, std::string_view input,
                   const PacketLayout& layout, std::span<const uint8_t> moved,
                   std::string_view rdf_tag, const JpegXmpGuid& guid,
                   uint64_t expected_size) noexcept
    {
        output->clear();
        output->reserve(static_cast<size_t>(expected_size));
        return append(output, kPacketBegin, expected_size)
               && append_tree_start(output, kXmpMetaStart, rdf_tag,
                                    layout.description, expected_size)
               && append_properties(output, input, layout, moved, false,
                                    expected_size)
               && append_link(output, guid, expected_size)
               && append(output, kPacketTreeEnd, expected_size)
               && append(output, kPacketEnd, expected_size)
               && output->size() == expected_size;
    }

}  // namespace

bool
jpeg_xmp_description(std::span<const std::byte> portable,
                     std::string* out) noexcept
{
    if (portable.empty() || portable.size() > kMaxPortableXmpBytes)
        return false;
    const std::string_view input(reinterpret_cast<const char*>(portable.data()),
                                 portable.size());
    PacketLayout layout;
    if (!parse_portable_packet(input, &layout) || layout.properties.empty())
        return false;
    constexpr std::string_view tag = "<rdf:Description";
    const auto rdf   = input.substr(layout.rdf_begin, layout.rdf_size);
    const auto start = layout.description_xml.find(tag);
    if (start == std::string_view::npos)
        return false;
    out->assign(tag);
    out->append(
        rdf.substr(kRdfTagStart.size(), rdf.size() - kRdfTagStart.size() - 1U));
    out->append(layout.description_xml.substr(start + tag.size()));
    return true;
}

const char*
partition_jpeg_xmp(std::span<const std::byte> portable,
                   JpegXmpPartition* out) noexcept
{
    if (!out)
        return "JPEG XMP partition output is null";
    if (portable.size() <= kStandardJpegXmpBytes)
        return "portable XMP packet does not exceed the JPEG standard limit";
    if (portable.size() > kMaxPortableXmpBytes)
        return "portable XMP packet exceeds the partition input limit";

    const std::string_view input(reinterpret_cast<const char*>(portable.data()),
                                 portable.size());
    PacketLayout layout;
    if (!parse_portable_packet(input, &layout))
        return "portable XMP packet has an unsupported generated XML layout";
    if (layout.properties.size() > UINT32_MAX)
        return "portable XMP packet has too many top-level properties";

    std::vector<uint8_t> moved(layout.properties.size(), 0U);
    uint64_t full_standard_size = 0U;
    if (!tree_base_size(kXmpMetaStart, layout.rdf_size,
                        layout.description.size(), &full_standard_size)
        || !add_size(&full_standard_size,
                     static_cast<uint64_t>(kPacketBegin.size()))
        || !add_size(&full_standard_size,
                     static_cast<uint64_t>(kPacketEnd.size()))
        || !add_size(&full_standard_size, link_size())) {
        return "JPEG standard XMP packet size overflow";
    }
    for (const PropertyRange& property : layout.properties) {
        if (!add_size(&full_standard_size, property_cost(property)))
            return "JPEG standard XMP packet size overflow";
    }

    std::string_view standard_rdf_tag = input.substr(layout.rdf_begin,
                                                     layout.rdf_size);
    uint64_t standard_size            = full_standard_size;
    if (standard_size > kStandardJpegXmpBytes) {
        std::vector<Candidate> candidates;
        candidates.reserve(layout.properties.size());
        for (size_t i = 0U; i < layout.properties.size(); ++i) {
            candidates.push_back(Candidate {
                static_cast<uint32_t>(i),
                layout.properties[i].size,
            });
        }
        std::sort(candidates.begin(), candidates.end(), candidate_before);
        for (const Candidate& candidate : candidates) {
            if (standard_size <= kStandardJpegXmpBytes)
                break;
            const size_t index  = static_cast<size_t>(candidate.property_index);
            const uint64_t cost = property_cost(layout.properties[index]);
            if (cost > standard_size)
                return "JPEG standard XMP packet size accounting failed";
            moved[index] = 1U;
            standard_size -= cost;
        }
        if (standard_size > kStandardJpegXmpBytes) {
            std::fill(moved.begin(), moved.end(), 1U);
            standard_rdf_tag = kCompactRdfTag;
            if (!tree_base_size(kXmpMetaStart, standard_rdf_tag.size(),
                                layout.description.size(), &standard_size)
                || !add_size(&standard_size,
                             static_cast<uint64_t>(kPacketBegin.size()))
                || !add_size(&standard_size,
                             static_cast<uint64_t>(kPacketEnd.size()))
                || !add_size(&standard_size, link_size())
                || standard_size > kStandardJpegXmpBytes) {
                return "compact JPEG standard XMP packet exceeds the limit";
            }
        }
    }

    uint64_t extended_size = 0U;
    if (!tree_base_size(kExtendedMetaStart, layout.rdf_size,
                        layout.description.size(), &extended_size))
        return "extended XMP packet size overflow";
    for (size_t i = 0U; i < layout.properties.size(); ++i) {
        if (moved[i] != 0U
            && !add_size(&extended_size, property_cost(layout.properties[i]))) {
            return "extended XMP packet size overflow";
        }
    }
    if (extended_size > kMaxPortableXmpBytes
        || extended_size > std::numeric_limits<size_t>::max()) {
        return "extended XMP packet exceeds the partition output limit";
    }
    if (standard_size > std::numeric_limits<size_t>::max())
        return "standard XMP packet size overflow";

    JpegXmpPartition result;
    if (!build_extended(&result.extended, input, layout, moved, extended_size))
        return "extended XMP packet construction failed";
    result.guid = jpeg_extended_xmp_guid(
        std::span<const std::byte>(result.extended.data(),
                                   result.extended.size()));
    if (!build_standard(&result.standard, input, layout, moved,
                        standard_rdf_tag, result.guid, standard_size)) {
        return "standard XMP packet construction failed";
    }

    *out = std::move(result);
    return nullptr;
}

}  // namespace openmeta::detail
