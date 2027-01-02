// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "metadata_ratio_internal.h"
#include "openmeta/metadata_creation.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace openmeta::detail {

inline capture::NumericParseStatus
metadata_named_decimal_coordinate(std::string_view text, bool latitude,
                                  std::array<URational, 3>* components,
                                  bool* negative) noexcept
{
    if (!components || !negative)
        return capture::NumericParseStatus::Invalid;
    capture::ExactRatio angle;
    const capture::NumericParseStatus parsed
        = capture::parse_exact_ratio(text, true, &angle);
    if (parsed != capture::NumericParseStatus::Ok)
        return parsed;

    const uint64_t degrees = angle.numerator / angle.denominator;
    uint64_t part          = angle.numerator % angle.denominator;
    const uint64_t maximum = latitude ? 90U : 180U;
    if (degrees > maximum || (degrees == maximum && part != 0U))
        return capture::NumericParseStatus::OutOfRange;

    std::array<URational, 3> result {};
    uint64_t denominator = angle.denominator;
    result[0]            = { static_cast<uint32_t>(degrees), 1U };
    for (unsigned component = 0U; component < 2U; ++component) {
        const uint64_t divisor = capture::gcd_u64(denominator, 60U);
        denominator /= divisor;
        const uint64_t factor = 60U / divisor;
        if (part > UINT64_MAX / factor)
            return capture::NumericParseStatus::OutOfRange;
        part *= factor;
        if (component == 0U) {
            const uint64_t minutes = part / denominator;
            if (minutes >= 60U)
                return capture::NumericParseStatus::OutOfRange;
            result[1] = { static_cast<uint32_t>(minutes), 1U };
            part %= denominator;
        }
    }
    if (part / denominator >= 60U || part > UINT32_MAX
        || denominator > UINT32_MAX)
        return capture::NumericParseStatus::OutOfRange;
    result[2] = { static_cast<uint32_t>(part),
                  static_cast<uint32_t>(denominator) };

    *components = result;
    *negative   = !text.empty() && text.front() == '-';
    return capture::NumericParseStatus::Ok;
}

}  // namespace openmeta::detail
