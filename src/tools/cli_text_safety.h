// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

namespace openmeta::tool_cli {

inline bool
append_terminal_safe_ascii(std::string_view text, std::string* out)
{
    if (!out) {
        return false;
    }
    bool escaped = false;
    for (size_t i = 0U; i < text.size(); ++i) {
        const uint8_t byte = static_cast<uint8_t>(text[i]);
        if (byte == static_cast<uint8_t>('\n')) {
            out->append("\\n");
            escaped = true;
        } else if (byte == static_cast<uint8_t>('\r')) {
            out->append("\\r");
            escaped = true;
        } else if (byte == static_cast<uint8_t>('\t')) {
            out->append("\\t");
            escaped = true;
        } else if (byte < 0x20U || byte >= 0x7FU) {
            static constexpr char kHex[] = "0123456789ABCDEF";
            out->append("\\x");
            out->push_back(kHex[(byte >> 4U) & 0x0FU]);
            out->push_back(kHex[byte & 0x0FU]);
            escaped = true;
        } else {
            out->push_back(static_cast<char>(byte));
        }
    }
    return escaped;
}

inline std::string
terminal_safe_ascii(std::string_view text)
{
    std::string out;
    out.reserve(text.size());
    (void)append_terminal_safe_ascii(text, &out);
    return out;
}

inline size_t
terminal_safe_ascii_size(std::string_view text) noexcept
{
    size_t out_size = 0U;
    for (size_t i = 0U; i < text.size(); ++i) {
        const uint8_t byte     = static_cast<uint8_t>(text[i]);
        const size_t increment = (byte == static_cast<uint8_t>('\n')
                                  || byte == static_cast<uint8_t>('\r')
                                  || byte == static_cast<uint8_t>('\t'))
                                     ? 2U
                                     : ((byte < 0x20U || byte >= 0x7FU) ? 4U
                                                                        : 1U);
        if (out_size > std::numeric_limits<size_t>::max() - increment) {
            return std::numeric_limits<size_t>::max();
        }
        out_size += increment;
    }
    return out_size;
}

inline bool
decode_utf8_codepoint(std::string_view text, size_t offset, uint32_t* codepoint,
                      size_t* length) noexcept
{
    if (!codepoint || !length || offset >= text.size()) {
        return false;
    }
    const uint8_t first = static_cast<uint8_t>(text[offset]);
    if (first < 0x80U) {
        *codepoint = first;
        *length    = 1U;
        return true;
    }

    uint32_t value     = 0U;
    size_t count       = 0U;
    uint32_t min_value = 0U;
    if (first >= 0xC2U && first <= 0xDFU) {
        value     = first & 0x1FU;
        count     = 2U;
        min_value = 0x80U;
    } else if (first >= 0xE0U && first <= 0xEFU) {
        value     = first & 0x0FU;
        count     = 3U;
        min_value = 0x800U;
    } else if (first >= 0xF0U && first <= 0xF4U) {
        value     = first & 0x07U;
        count     = 4U;
        min_value = 0x10000U;
    } else {
        return false;
    }
    if (count > text.size() - offset) {
        return false;
    }
    for (size_t i = 1U; i < count; ++i) {
        const uint8_t byte = static_cast<uint8_t>(text[offset + i]);
        if ((byte & 0xC0U) != 0x80U) {
            return false;
        }
        value = (value << 6U) | static_cast<uint32_t>(byte & 0x3FU);
    }
    if (value < min_value || value > 0x10FFFFU
        || (value >= 0xD800U && value <= 0xDFFFU)) {
        return false;
    }
    *codepoint = value;
    *length    = count;
    return true;
}

inline void
append_json_hex_escape(uint16_t value, std::string* out)
{
    static constexpr char kHex[] = "0123456789ABCDEF";
    out->append("\\u");
    out->push_back(kHex[(value >> 12U) & 0x0FU]);
    out->push_back(kHex[(value >> 8U) & 0x0FU]);
    out->push_back(kHex[(value >> 4U) & 0x0FU]);
    out->push_back(kHex[value & 0x0FU]);
}

inline bool
is_json_display_control(uint32_t codepoint) noexcept
{
    return (codepoint >= 0x80U && codepoint <= 0x9FU) || codepoint == 0x061CU
           || codepoint == 0x200EU || codepoint == 0x200FU
           || (codepoint >= 0x202AU && codepoint <= 0x202EU)
           || (codepoint >= 0x2066U && codepoint <= 0x2069U);
}

inline void
append_json_string_utf8(std::string_view text, std::string* out)
{
    if (!out) {
        return;
    }
    out->push_back('"');
    size_t i = 0U;
    while (i < text.size()) {
        const uint8_t byte = static_cast<uint8_t>(text[i]);
        if (byte < 0x80U) {
            switch (byte) {
            case '"': out->append("\\\""); break;
            case '\\': out->append("\\\\"); break;
            case '\b': out->append("\\b"); break;
            case '\f': out->append("\\f"); break;
            case '\n': out->append("\\n"); break;
            case '\r': out->append("\\r"); break;
            case '\t': out->append("\\t"); break;
            default:
                if (byte < 0x20U || byte == 0x7FU) {
                    append_json_hex_escape(byte, out);
                } else {
                    out->push_back(static_cast<char>(byte));
                }
                break;
            }
            i += 1U;
            continue;
        }

        uint32_t codepoint     = 0U;
        size_t sequence_length = 0U;
        if (!decode_utf8_codepoint(text, i, &codepoint, &sequence_length)) {
            append_json_hex_escape(byte, out);
            i += 1U;
            continue;
        }
        if (is_json_display_control(codepoint)) {
            append_json_hex_escape(static_cast<uint16_t>(codepoint), out);
        } else {
            out->append(text.data() + i, sequence_length);
        }
        i += sequence_length;
    }
    out->push_back('"');
}

}  // namespace openmeta::tool_cli
