// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>

namespace openmeta::detail::capture {

// Translation and XMP projection must agree on the exact value of a
// decimal or fraction. No floating point conversions or tolerances.
enum class NumericParseStatus : uint8_t {
    Ok,
    Invalid,
    OutOfRange,
};

struct ExactRatio final {
    uint64_t numerator   = 0U;
    uint64_t denominator = 1U;
    bool negative        = false;
};

inline uint64_t
gcd_u64(uint64_t a, uint64_t b) noexcept
{
    while (b != 0U) {
        const uint64_t next = a % b;
        a                   = b;
        b                   = next;
    }
    return a == 0U ? 1U : a;
}

inline NumericParseStatus
parse_digits(std::string_view text, uint64_t* out) noexcept
{
    if (!out || text.empty()) {
        return NumericParseStatus::Invalid;
    }
    uint64_t value = 0U;
    for (const char c : text) {
        if (c < '0' || c > '9') {
            return NumericParseStatus::Invalid;
        }
        const uint64_t digit = static_cast<uint64_t>(c - '0');
        if (value > (std::numeric_limits<uint64_t>::max() - digit) / 10U) {
            return NumericParseStatus::OutOfRange;
        }
        value = value * 10U + digit;
    }
    *out = value;
    return NumericParseStatus::Ok;
}

inline bool
pow10_u64(uint32_t exponent, uint64_t* out) noexcept
{
    if (!out || exponent > 19U) {
        return false;
    }
    uint64_t value = 1U;
    for (uint32_t i = 0U; i < exponent; ++i) {
        if (value > std::numeric_limits<uint64_t>::max() / 10U) {
            return false;
        }
        value *= 10U;
    }
    *out = value;
    return true;
}

inline NumericParseStatus
parse_exact_ratio(std::string_view text, bool allow_negative, ExactRatio* out,
                  bool reduce = true) noexcept
{
    if (!out || text.empty()) {
        return NumericParseStatus::Invalid;
    }

    ExactRatio parsed;
    if (text.front() == '+' || text.front() == '-') {
        parsed.negative = text.front() == '-';
        if (parsed.negative && !allow_negative) {
            return NumericParseStatus::Invalid;
        }
        text.remove_prefix(1U);
        if (text.empty()) {
            return NumericParseStatus::Invalid;
        }
    }

    const size_t slash = text.find('/');
    if (slash != std::string_view::npos) {
        if (text.find('/', slash + 1U) != std::string_view::npos) {
            return NumericParseStatus::Invalid;
        }
        NumericParseStatus status = parse_digits(text.substr(0U, slash),
                                                 &parsed.numerator);
        if (status != NumericParseStatus::Ok) {
            return status;
        }
        status = parse_digits(text.substr(slash + 1U), &parsed.denominator);
        if (status != NumericParseStatus::Ok) {
            return status;
        }
        if (parsed.denominator == 0U) {
            return NumericParseStatus::Invalid;
        }
    } else {
        uint64_t mantissa          = 0U;
        uint32_t fractional_digits = 0U;
        bool decimal_seen          = false;
        bool digit_seen            = false;
        bool fractional_digit_seen = false;
        size_t position            = 0U;
        for (; position < text.size(); ++position) {
            const char c = text[position];
            if (c >= '0' && c <= '9') {
                digit_seen = true;
                if (decimal_seen) {
                    fractional_digit_seen = true;
                    ++fractional_digits;
                }
                const uint64_t digit = static_cast<uint64_t>(c - '0');
                if (mantissa
                    > (std::numeric_limits<uint64_t>::max() - digit) / 10U) {
                    return NumericParseStatus::OutOfRange;
                }
                mantissa = mantissa * 10U + digit;
                continue;
            }
            if (c == '.' && !decimal_seen) {
                if (!digit_seen) {
                    return NumericParseStatus::Invalid;
                }
                decimal_seen = true;
                continue;
            }
            break;
        }
        if (!digit_seen || (decimal_seen && !fractional_digit_seen)) {
            return NumericParseStatus::Invalid;
        }

        int32_t exponent = 0;
        if (position < text.size()) {
            if (text[position] != 'e' && text[position] != 'E') {
                return NumericParseStatus::Invalid;
            }
            ++position;
            bool exponent_negative = false;
            if (position < text.size()
                && (text[position] == '+' || text[position] == '-')) {
                exponent_negative = text[position] == '-';
                ++position;
            }
            if (position == text.size()) {
                return NumericParseStatus::Invalid;
            }
            uint64_t exponent_magnitude = 0U;
            const NumericParseStatus exponent_status
                = parse_digits(text.substr(position), &exponent_magnitude);
            if (exponent_status != NumericParseStatus::Ok) {
                return exponent_status;
            }
            if (exponent_magnitude > 1000U) {
                return NumericParseStatus::OutOfRange;
            }
            exponent = static_cast<int32_t>(exponent_magnitude);
            if (exponent_negative) {
                exponent = -exponent;
            }
        }

        parsed.numerator    = mantissa;
        const int64_t scale = static_cast<int64_t>(exponent)
                              - static_cast<int64_t>(fractional_digits);
        if (scale >= 0) {
            uint64_t multiplier = 0U;
            if (scale > 19
                || !pow10_u64(static_cast<uint32_t>(scale), &multiplier)
                || (mantissa != 0U
                    && mantissa > std::numeric_limits<uint64_t>::max()
                                      / multiplier)) {
                return NumericParseStatus::OutOfRange;
            }
            parsed.numerator *= multiplier;
            parsed.denominator = 1U;
        } else {
            const uint64_t denominator_exponent = static_cast<uint64_t>(-scale);
            if (denominator_exponent > 19U
                || !pow10_u64(static_cast<uint32_t>(denominator_exponent),
                              &parsed.denominator)) {
                return NumericParseStatus::OutOfRange;
            }
        }
    }

    if (reduce) {
        const uint64_t divisor = gcd_u64(parsed.numerator, parsed.denominator);
        parsed.numerator /= divisor;
        parsed.denominator /= divisor;
    }
    if (parsed.numerator == 0U) {
        parsed.negative = false;
    }
    *out = parsed;
    return NumericParseStatus::Ok;
}

}  // namespace openmeta::detail::capture
