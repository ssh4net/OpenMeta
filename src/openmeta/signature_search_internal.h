// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <cstring>
#include <span>
#include <string_view>

namespace openmeta::detail {

static inline size_t
find_signature(std::span<const std::byte> bytes,
               std::string_view signature) noexcept
{
    const size_t width = signature.size();
    if (width == 0U || width > bytes.size()) {
        return std::string_view::npos;
    }

    // Clang vectorizes the endpoint checks on x86-64. GCC and MSVC were
    // faster with string_view::find on the same bounded XMP searches.
#if defined(__clang__) && defined(__x86_64__) && !defined(_MSC_VER)
    // Count only start positions where the whole signature fits.
    const size_t starts     = bytes.size() - width + 1U;
    const std::byte first   = static_cast<std::byte>(signature.front());
    const std::byte last    = static_cast<std::byte>(signature.back());
    constexpr size_t kBatch = 32U;

    size_t offset = 0;
    while (offset < starts) {
        size_t end = starts;
        if (starts - offset >= kBatch) {
            // Test both endpoints without short-circuiting so the compiler
            // can vectorize the fixed-size loop.
            unsigned candidates = 0U;
            for (size_t lane = 0; lane < kBatch; ++lane) {
                const size_t pos = offset + lane;
                candidates |= static_cast<unsigned>(bytes[pos] == first)
                              & static_cast<unsigned>(bytes[pos + width - 1U]
                                                      == last);
            }
            end = offset + kBatch;
            if (candidates == 0U) {
                offset = end;
                continue;
            }
        }

        // Preserve first-match order within candidate batches and the tail.
        for (; offset < end; ++offset) {
            if (bytes[offset] == first && bytes[offset + width - 1U] == last
                && std::memcmp(bytes.data() + offset, signature.data(), width)
                       == 0) {
                return offset;
            }
        }
    }
    return std::string_view::npos;
#else
    const std::string_view window(reinterpret_cast<const char*>(bytes.data()),
                                  bytes.size());
    return window.find(signature);
#endif
}

}  // namespace openmeta::detail
