// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <span>
#include <string_view>

namespace openmeta::detail {
// GeoJP2 / GeoTIFF UUID box (OGC GeoJP2). Payload is a classic TIFF stream.
// UUID: B14BF8BD-083D-4B43-A5AE-8CD7D5A6CE03
inline constexpr std::array<std::byte, 16> kJp2UuidGeoTiff = {
    std::byte { 0xb1 }, std::byte { 0x4b }, std::byte { 0xf8 },
    std::byte { 0xbd }, std::byte { 0x08 }, std::byte { 0x3d },
    std::byte { 0x4b }, std::byte { 0x43 }, std::byte { 0xa5 },
    std::byte { 0xae }, std::byte { 0x8c }, std::byte { 0xd7 },
    std::byte { 0xd5 }, std::byte { 0xa6 }, std::byte { 0xce },
    std::byte { 0x03 },
};
inline constexpr std::array<std::byte, 16> kJp2UuidExif = {
    std::byte { 0x4a }, std::byte { 0x70 }, std::byte { 0x67 },
    std::byte { 0x54 }, std::byte { 0x69 }, std::byte { 0x66 },
    std::byte { 0x66 }, std::byte { 0x45 }, std::byte { 0x78 },
    std::byte { 0x69 }, std::byte { 0x66 }, std::byte { 0x2d },
    std::byte { 0x3e }, std::byte { 0x4a }, std::byte { 0x50 },
    std::byte { 0x32 },
};
inline constexpr std::array<std::byte, 16> kJp2UuidXmp = {
    std::byte { 0xbe }, std::byte { 0x7a }, std::byte { 0xcf },
    std::byte { 0xcb }, std::byte { 0x97 }, std::byte { 0xa9 },
    std::byte { 0x42 }, std::byte { 0xe8 }, std::byte { 0x9c },
    std::byte { 0x71 }, std::byte { 0x99 }, std::byte { 0x94 },
    std::byte { 0x91 }, std::byte { 0xe3 }, std::byte { 0xaf },
    std::byte { 0xac },
};

// The XML box is shared with GML and other applications. Match the document
// element, never an XMP processing instruction, a comment, or a nested RDF
// element. Both scanners and the editor use the same bounded prefix.
inline constexpr size_t kJp2XmlProbeBytes = 512U;
inline bool
jp2_xml_has_xmp_root(std::span<const std::byte> bytes) noexcept
{
    if (bytes.empty())
        return false;
    const size_t n = bytes.size() < kJp2XmlProbeBytes ? bytes.size()
                                                      : kJp2XmlProbeBytes;
    std::string_view xml(reinterpret_cast<const char*>(bytes.data()), n);
    constexpr std::string_view whitespace = " \t\r\n";
    const auto skip_space                 = [&]() {
        const size_t end = xml.find_first_not_of(whitespace);
        xml.remove_prefix(end == xml.npos ? xml.size() : end);
    };
    if (xml.starts_with("\xEF\xBB\xBF"))
        xml.remove_prefix(3U);
    while (true) {
        skip_space();
        const bool comment = xml.starts_with("<!--");
        if (!comment && !xml.starts_with("<?"))
            break;
        const std::string_view close = comment ? "-->" : "?>";
        const size_t end             = xml.find(close, comment ? 4U : 2U);
        if (end == xml.npos)
            return false;
        xml.remove_prefix(end + close.size());
    }
    if (!xml.starts_with('<'))
        return false;
    xml.remove_prefix(1U);
    const size_t end = xml.find_first_of(" \t\r\n/>");
    if (end == xml.npos)
        return false;
    const auto name = xml.substr(0U, end);
    xml.remove_prefix(end);
    const size_t colon = name.find(':');
    const auto prefix  = colon == name.npos ? std::string_view {}
                                            : name.substr(0U, colon);
    const auto local   = colon == name.npos ? name : name.substr(colon + 1U);
    if (local != "xmpmeta" && local != "RDF")
        return false;

    // A declared root prefix must resolve to the correct namespace. Also
    // accept the conventional spellings in abbreviated, undeclared packets.
    const bool conventional = name == "x:xmpmeta" || name == "xmp:xmpmeta"
                              || name == "rdf:RDF";
    while (true) {
        skip_space();
        if (xml.empty() || xml.front() == '/' || xml.front() == '>')
            return conventional;
        const size_t attr_end = xml.find_first_of(" \t\r\n=");
        if (attr_end == xml.npos)
            return conventional;
        const auto attr = xml.substr(0U, attr_end);
        xml.remove_prefix(attr_end);
        skip_space();
        if (!xml.starts_with('='))
            return false;
        xml.remove_prefix(1U);
        skip_space();
        if (xml.empty() || (xml.front() != '\'' && xml.front() != '"'))
            return false;
        const char quote = xml.front();
        xml.remove_prefix(1U);
        const size_t value_end = xml.find(quote);
        if (value_end == xml.npos)
            return conventional;
        if (prefix.empty()
                ? attr == "xmlns"
                : attr.starts_with("xmlns:") && attr.substr(6U) == prefix) {
            const auto uri = xml.substr(0U, value_end);
            return local == "xmpmeta"
                       ? uri == "adobe:ns:meta/"
                       : uri == "http://www.w3.org/1999/02/22-rdf-syntax-ns#";
        }
        xml.remove_prefix(value_end + 1U);
    }
}
}  // namespace openmeta::detail
