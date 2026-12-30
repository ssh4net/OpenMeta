// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace openmeta::detail::xmp_datetime {

// Both the portable serializer and fixed-width patches must produce the
// same UTC clock. Keep at most six decimal places and omit trailing zeroes.
// Return the number of bytes before the trailing Z, or zero on invalid input.
inline size_t
format_gps_clock(double hours, double minutes, double seconds,
                 std::span<char> dst) noexcept
{
    if (dst.size() < 15U || !std::isfinite(hours) || !std::isfinite(minutes)
        || !std::isfinite(seconds) || seconds < 0.0 || seconds >= 61.0)
        return 0U;
    const double hr = std::round(hours);
    const double mn = std::round(minutes);
    if (std::fabs(hours - hr) > 1e-6 || std::fabs(minutes - mn) > 1e-6
        || hr < 0.0 || hr >= 24.0 || mn < 0.0 || mn >= 60.0)
        return 0U;
    const double rounded = std::round(seconds);
    const auto micros    = static_cast<uint32_t>(
        std::fabs(seconds - rounded) <= 1e-6 ? rounded * 1000000.0
                                             : std::round(seconds * 1000000.0));
    if (micros >= 61000000U)
        return 0U;
    const auto pair = [&](size_t pos, uint32_t value) {
        dst[pos]      = static_cast<char>('0' + value / 10U);
        dst[pos + 1U] = static_cast<char>('0' + value % 10U);
    };
    pair(0U, static_cast<uint32_t>(hr));
    dst[2] = ':';
    pair(3U, static_cast<uint32_t>(mn));
    dst[5] = ':';
    pair(6U, micros / 1000000U);
    uint32_t fraction = micros % 1000000U;
    if (!fraction)
        return 8U;
    dst[8]      = '.';
    size_t size = 9U;
    for (uint32_t divisor = 100000U; fraction != 0U; divisor /= 10U) {
        dst[size++] = static_cast<char>('0' + fraction / divisor);
        fraction %= divisor;
    }
    return size;
}

struct ParsedXmpDateTime final {
    uint16_t year      = 0U;
    uint8_t month      = 0U;
    uint8_t day        = 0U;
    uint8_t hour       = 0U;
    uint8_t minute     = 0U;
    uint8_t second     = 0U;
    bool has_time      = false;
    bool has_subsecond = false;
    std::array<char, 9U> subsecond {};
    uint8_t subsecond_size   = 0U;
    bool has_utc_offset      = false;
    bool utc_offset_negative = false;
    int16_t utc_offset_min   = 0;
};

inline bool
ascii_digit(char c) noexcept
{
    return c >= '0' && c <= '9';
}

inline uint32_t
decimal_digits(std::string_view text, size_t offset, size_t count) noexcept
{
    uint32_t value = 0U;
    for (size_t i = 0U; i < count; ++i) {
        value = value * 10U + static_cast<uint32_t>(text[offset + i] - '0');
    }
    return value;
}

inline bool
valid_date(uint32_t year, uint32_t month, uint32_t day) noexcept
{
    if (year == 0U || year > 9999U || month == 0U || month > 12U) {
        return false;
    }
    static constexpr std::array<uint8_t, 12U> kDaysInMonth = {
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

inline bool
parse_xmp_datetime(std::string_view text, ParsedXmpDateTime* out,
                   bool allow_partial_date) noexcept
{
    if (!out) {
        return false;
    }

    if (allow_partial_date && text.size() == 4U) {
        for (size_t i = 0U; i < text.size(); ++i) {
            if (!ascii_digit(text[i])) {
                return false;
            }
        }
        const uint32_t year = decimal_digits(text, 0U, 4U);
        if (year == 0U) {
            return false;
        }
        ParsedXmpDateTime parsed;
        parsed.year = static_cast<uint16_t>(year);
        *out        = parsed;
        return true;
    }
    if (allow_partial_date && text.size() == 7U && text[4] == '-') {
        for (size_t i = 0U; i < 4U; ++i) {
            if (!ascii_digit(text[i])) {
                return false;
            }
        }
        if (!ascii_digit(text[5U]) || !ascii_digit(text[6U])) {
            return false;
        }
        const uint32_t year  = decimal_digits(text, 0U, 4U);
        const uint32_t month = decimal_digits(text, 5U, 2U);
        if (year == 0U || month == 0U || month > 12U) {
            return false;
        }
        ParsedXmpDateTime parsed;
        parsed.year  = static_cast<uint16_t>(year);
        parsed.month = static_cast<uint8_t>(month);
        *out         = parsed;
        return true;
    }
    if (text.size() < 10U || text[4] != '-' || text[7] != '-') {
        return false;
    }
    static constexpr std::array<size_t, 8U> kDateDigitPositions = {
        0U, 1U, 2U, 3U, 5U, 6U, 8U, 9U,
    };
    for (const size_t position : kDateDigitPositions) {
        if (!ascii_digit(text[position])) {
            return false;
        }
    }

    ParsedXmpDateTime parsed;
    const uint32_t year  = decimal_digits(text, 0U, 4U);
    const uint32_t month = decimal_digits(text, 5U, 2U);
    const uint32_t day   = decimal_digits(text, 8U, 2U);
    if (!valid_date(year, month, day)) {
        return false;
    }
    parsed.year  = static_cast<uint16_t>(year);
    parsed.month = static_cast<uint8_t>(month);
    parsed.day   = static_cast<uint8_t>(day);

    if (text.size() == 10U) {
        *out = parsed;
        return true;
    }
    if (text.size() < 19U || text[10] != 'T' || text[13] != ':'
        || text[16] != ':') {
        return false;
    }
    static constexpr std::array<size_t, 6U> kTimeDigitPositions = {
        11U, 12U, 14U, 15U, 17U, 18U,
    };
    for (const size_t position : kTimeDigitPositions) {
        if (!ascii_digit(text[position])) {
            return false;
        }
    }
    const uint32_t hour   = decimal_digits(text, 11U, 2U);
    const uint32_t minute = decimal_digits(text, 14U, 2U);
    const uint32_t second = decimal_digits(text, 17U, 2U);
    if (hour > 23U || minute > 59U || second > 60U) {
        return false;
    }
    parsed.has_time = true;
    parsed.hour     = static_cast<uint8_t>(hour);
    parsed.minute   = static_cast<uint8_t>(minute);
    parsed.second   = static_cast<uint8_t>(second);

    size_t position = 19U;
    if (position < text.size() && text[position] == '.') {
        ++position;
        const size_t fraction_begin = position;
        while (position < text.size() && ascii_digit(text[position])) {
            ++position;
        }
        const size_t fraction_size = position - fraction_begin;
        if (fraction_size == 0U || fraction_size > parsed.subsecond.size()) {
            return false;
        }
        parsed.has_subsecond  = true;
        parsed.subsecond_size = static_cast<uint8_t>(fraction_size);
        for (size_t i = 0U; i < fraction_size; ++i) {
            parsed.subsecond[i] = text[fraction_begin + i];
        }
    }

    if (position == text.size()) {
        *out = parsed;
        return true;
    }
    if (text[position] == 'Z') {
        if (position + 1U != text.size()) {
            return false;
        }
        parsed.has_utc_offset = true;
        parsed.utc_offset_min = 0;
        *out                  = parsed;
        return true;
    }
    if ((text[position] != '+' && text[position] != '-')
        || position + 6U != text.size() || text[position + 3U] != ':'
        || !ascii_digit(text[position + 1U])
        || !ascii_digit(text[position + 2U])
        || !ascii_digit(text[position + 4U])
        || !ascii_digit(text[position + 5U])) {
        return false;
    }
    const uint32_t offset_hour   = decimal_digits(text, position + 1U, 2U);
    const uint32_t offset_minute = decimal_digits(text, position + 4U, 2U);
    if (offset_hour > 23U || offset_minute > 59U) {
        return false;
    }
    int32_t offset = static_cast<int32_t>(offset_hour * 60U + offset_minute);
    if (text[position] == '-') {
        offset = -offset;
    }
    parsed.has_utc_offset      = true;
    parsed.utc_offset_negative = text[position] == '-';
    parsed.utc_offset_min      = static_cast<int16_t>(offset);
    *out                       = parsed;
    return true;
}

}  // namespace openmeta::detail::xmp_datetime
