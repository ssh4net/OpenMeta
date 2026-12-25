// SPDX-License-Identifier: Apache-2.0

#include "jpeg_xmp_guid_internal.h"

#include <bit>
#include <cstdint>
#include <cstring>

namespace openmeta::detail {
namespace {

    // MD5 as required by the JPEG XMP container format (RFC 1321, section 3).
    // These are floor(2^32 * abs(sin(i))) for i in [1, 64], in radians.
    constexpr uint32_t constants[64] = {
        0xD76AA478U, 0xE8C7B756U, 0x242070DBU, 0xC1BDCEEEU, 0xF57C0FAFU,
        0x4787C62AU, 0xA8304613U, 0xFD469501U, 0x698098D8U, 0x8B44F7AFU,
        0xFFFF5BB1U, 0x895CD7BEU, 0x6B901122U, 0xFD987193U, 0xA679438EU,
        0x49B40821U, 0xF61E2562U, 0xC040B340U, 0x265E5A51U, 0xE9B6C7AAU,
        0xD62F105DU, 0x02441453U, 0xD8A1E681U, 0xE7D3FBC8U, 0x21E1CDE6U,
        0xC33707D6U, 0xF4D50D87U, 0x455A14EDU, 0xA9E3E905U, 0xFCEFA3F8U,
        0x676F02D9U, 0x8D2A4C8AU, 0xFFFA3942U, 0x8771F681U, 0x6D9D6122U,
        0xFDE5380CU, 0xA4BEEA44U, 0x4BDECFA9U, 0xF6BB4B60U, 0xBEBFBC70U,
        0x289B7EC6U, 0xEAA127FAU, 0xD4EF3085U, 0x04881D05U, 0xD9D4D039U,
        0xE6DB99E5U, 0x1FA27CF8U, 0xC4AC5665U, 0xF4292244U, 0x432AFF97U,
        0xAB9423A7U, 0xFC93A039U, 0x655B59C3U, 0x8F0CCC92U, 0xFFEFF47DU,
        0x85845DD1U, 0x6FA87E4FU, 0xFE2CE6E0U, 0xA3014314U, 0x4E0811A1U,
        0xF7537E82U, 0xBD3AF235U, 0x2AD7D2BBU, 0xEB86D391U,
    };
    constexpr int shifts[4][4] = { { 7, 12, 17, 22 },
                                   { 5, 9, 14, 20 },
                                   { 4, 11, 16, 23 },
                                   { 6, 10, 15, 21 } };

    void digest_block(uint32_t (&state)[4], const std::byte* block) noexcept
    {
        uint32_t words[16];
        for (uint32_t i = 0; i < 16U; ++i) {
            const auto* p = block + i * 4U;
            words[i]      = std::to_integer<uint32_t>(p[0])
                       | (std::to_integer<uint32_t>(p[1]) << 8U)
                       | (std::to_integer<uint32_t>(p[2]) << 16U)
                       | (std::to_integer<uint32_t>(p[3]) << 24U);
        }
        uint32_t a = state[0];
        uint32_t b = state[1];
        uint32_t c = state[2];
        uint32_t d = state[3];
        for (uint32_t i = 0; i < 64U; ++i) {
            uint32_t term;
            uint32_t index;
            if (i < 16U) {
                term  = (b & c) | (~b & d);
                index = i;
            } else if (i < 32U) {
                term  = (b & d) | (c & ~d);
                index = (5U * i + 1U) & 15U;
            } else if (i < 48U) {
                term  = b ^ c ^ d;
                index = (3U * i + 5U) & 15U;
            } else {
                term  = c ^ (b | ~d);
                index = (7U * i) & 15U;
            }
            const uint32_t sum = a + term + words[index] + constants[i];
            a                  = d;
            d                  = c;
            c                  = b;
            b += std::rotl(sum, shifts[i / 16U][i % 4U]);
        }
        state[0] += a;
        state[1] += b;
        state[2] += c;
        state[3] += d;
    }

}  // namespace

JpegXmpGuid
jpeg_extended_xmp_guid(std::span<const std::byte> data) noexcept
{
    uint32_t state[4] = { 0x67452301U, 0xEFCDAB89U, 0x98BADCFEU, 0x10325476U };
    const uint64_t bits = static_cast<uint64_t>(data.size()) * 8U;
    while (data.size() >= 64U) {
        digest_block(state, data.data());
        data = data.subspan(64U);
    }

    std::byte tail[128] {};
    if (!data.empty()) {
        std::memcpy(tail, data.data(), data.size());
    }
    tail[data.size()]      = std::byte { 0x80 };
    const size_t length_at = data.size() < 56U ? 56U : 120U;
    for (uint32_t i = 0; i < 8U; ++i) {
        tail[length_at + i] = static_cast<std::byte>((bits >> (8U * i))
                                                     & 0xFFU);
    }
    digest_block(state, tail);
    if (length_at == 120U) {
        digest_block(state, tail + 64U);
    }

    constexpr char hex[] = "0123456789ABCDEF";
    JpegXmpGuid guid;
    for (size_t i = 0; i < 16U; ++i) {
        const uint32_t v  = state[i / 4U] >> ((i % 4U) * 8U);
        guid[2U * i]      = hex[(v >> 4U) & 15U];
        guid[2U * i + 1U] = hex[v & 15U];
    }
    return guid;
}

bool
jpeg_extended_xmp_guid_matches(std::span<const std::byte> data,
                               const JpegXmpGuid& id) noexcept
{
    const JpegXmpGuid digest = jpeg_extended_xmp_guid(data);
    for (size_t i = 0; i < digest.size(); ++i) {
        const char c     = id[i];
        const char upper = c >= 'a' && c <= 'f'
                               ? static_cast<char>(c - 'a' + 'A')
                               : c;
        if (upper != digest[i])
            return false;
    }
    return true;
}

}  // namespace openmeta::detail
