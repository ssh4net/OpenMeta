// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace openmeta::detail {

// ContentProvenanceBox, C2PA specification section "BMFF embedding".
inline constexpr std::array<std::byte, 16> kBmffC2paUuid = {
    std::byte { 0xd8 }, std::byte { 0xfe }, std::byte { 0xc3 },
    std::byte { 0xd6 }, std::byte { 0x1b }, std::byte { 0x0e },
    std::byte { 0x48 }, std::byte { 0x3c }, std::byte { 0x92 },
    std::byte { 0x97 }, std::byte { 0x58 }, std::byte { 0x28 },
    std::byte { 0x87 }, std::byte { 0x7e }, std::byte { 0xc4 },
    std::byte { 0x81 },
};
inline constexpr uint32_t kBmffC2paManifestPrefix = 4U + 9U + 8U;

// Canon's metadata UUID under moov contains the CMT1..CMT4 TIFF streams.
inline constexpr std::array<std::byte, 16> kCr3CanonUuid = {
    std::byte { 0x85 }, std::byte { 0xc0 }, std::byte { 0xb6 },
    std::byte { 0x87 }, std::byte { 0x82 }, std::byte { 0x0f },
    std::byte { 0x11 }, std::byte { 0xe0 }, std::byte { 0x81 },
    std::byte { 0x11 }, std::byte { 0xf4 }, std::byte { 0xce },
    std::byte { 0x46 }, std::byte { 0x2b }, std::byte { 0x6a },
    std::byte { 0x48 },
};

enum class BmffMime : uint8_t { Other, Xmp, Jumbf, C2pa };

// The random-access reader and the editor must select the same MIME items.
// Only the media type determines the carrier. Parameters can be arbitrarily long.
template<class Bytes>
inline BmffMime
bmff_mime_type(const Bytes& bytes, uint64_t begin, uint64_t end) noexcept
{
    if (begin >= end || end > bytes.size())
        return BmffMime::Other;
    std::array<char, 32> token;
    size_t n = 0;
    for (uint64_t i = begin; i < end; ++i) {
        const auto ch = static_cast<uint8_t>(bytes[i]);
        if (ch == ' ' || ch == '\t') {
            if (n == 0U)
                continue;
            break;
        }
        if (ch == ';')
            break;
        if (n == token.size())
            return BmffMime::Other;
        token[n++] = static_cast<char>(ch >= 'A' && ch <= 'Z' ? ch + 32 : ch);
    }
    const std::string_view type(token.data(), n);
    if (type == "application/rdf+xml" || type == "application/xmp+xml"
        || type == "text/xml" || type == "application/xml")
        return BmffMime::Xmp;
    if (type == "application/c2pa" || type == "application/c2pa+jumbf")
        return BmffMime::C2pa;
    if (type == "application/jumbf")
        return BmffMime::Jumbf;
    return BmffMime::Other;
}

}  // namespace openmeta::detail
