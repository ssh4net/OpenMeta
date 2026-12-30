// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "metadata_text_fields_internal.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <span>
#include <string_view>

namespace openmeta::detail {

inline bool
omit_exr_metadata_name(std::string_view name, bool gps, bool personal) noexcept
{
    return (gps
            && (name == "latitude" || name == "longitude" || name == "altitude"))
           || (personal
               && (name == "owner" || name == "cameraOwnerName"
                   || name == "cameraSerialNumber" || name == "lensSerialNumber"
                   || name == "cameraUuid"));
}

inline bool
exr_wire_name_valid(std::string_view name) noexcept
{
    if (name.empty() || name.size() > 255U || !exif_text_valid(name))
        return false;
    for (char c : name) {
        const auto byte = static_cast<unsigned char>(c);
        if (byte < 0x20U || byte == 0x7FU)
            return false;
    }
    return true;
}

// The encoder owns the physical image, layout, chunk table and multipart
// identity. A metadata request is never allowed to replace these attributes.
inline bool
exr_metadata_name_allowed(std::string_view name) noexcept
{
    if (!exr_wire_name_valid(name))
        return false;
    static constexpr std::string_view structural[] = {
        "channels",
        "compression",
        "dataWindow",
        "displayWindow",
        "lineOrder",
        "pixelAspectRatio",
        "screenWindowCenter",
        "screenWindowWidth",
        "tiles",
        "name",
        "type",
        "version",
        "chunkCount",
        "maxSamplesPerPixel",
        "deepImageState",
        "multiView",
        "view",
        "originalDataWindow",
        "preview",
        "dwaCompressionLevel",
        "zipCompressionLevel",
        // The output writer owns chromaticities, rendering and geometry.
        "chromaticities",
        "whiteLuminance",
        "adoptedNeutral",
        "colorInteropID",
        "acesImageContainerFlag",
        "envmap",
        "worldToCamera",
        "worldToNDC",
        // These names require compound values outside the typed subset.
        "cameraColorBalance",
        "keyCode",
        "timeCode",
    };
    return std::find(std::begin(structural), std::end(structural), name)
           == std::end(structural);
}

inline bool
exr_camera_date_valid(std::string_view value) noexcept
{
    if (value.size() != 19U || value[4] != ':' || value[7] != ':'
        || value[10] != ' ' || value[13] != ':' || value[16] != ':')
        return false;
    const auto component = [value](size_t start, size_t len) noexcept {
        unsigned v = 0;
        for (size_t i = 0; i < len; ++i) {
            const char c = value[start + i];
            if (c < '0' || c > '9')
                return 10000U;
            v = 10U * v + static_cast<unsigned>(c - '0');
        }
        return v;
    };
    const unsigned year  = component(0U, 4U);
    const unsigned month = component(5U, 2U);
    const unsigned day   = component(8U, 2U);
    if (!year || year > 9999U || month > 12U || day > 31U
        || component(11U, 2U) > 23U || component(14U, 2U) > 59U
        || component(17U, 2U) > 59U)
        return false;
    return std::chrono::year_month_day {
        std::chrono::year(static_cast<int>(year)), std::chrono::month(month),
        std::chrono::day(day)
    }
        .ok();
}

inline constexpr size_t kMaximumExrBatchAttributes = 4096U;

inline bool
exr_positive_float(std::string_view name) noexcept
{
    return name == "aperture" || name == "expTime" || name == "isoSpeed"
           || name == "focus" || name == "nominalFocalLength"
           || name == "pinholeFocalLength" || name == "effectiveFocalLength"
           || name == "tStop" || name == "xDensity"
           || name == "cameraCCTSetting";
}

// Nonempty only for the standard scalar names accepted by this projection.
inline std::string_view
exr_metadata_expected_type(std::string_view name) noexcept
{
    const bool text = name == "lensMake" || name == "lensModel"
                      || name == "capDate" || name == "owner"
                      || name == "comments" || name == "cameraMake"
                      || name == "cameraModel" || name == "cameraSerialNumber"
                      || name == "lensSerialNumber"
                      || name == "lensFirmwareVersion"
                      || name == "cameraFirmwareVersion"
                      || name == "cameraLabel" || name == "cameraUuid"
                      || name == "ascFramingDecisionList" || name == "reelName"
                      || name == "wrapmodes";
    if (text)
        return "string";
    if (exr_positive_float(name) || name == "utcOffset" || name == "latitude"
        || name == "longitude" || name == "altitude"
        || name == "cameraTintSetting" || name == "entrancePupilOffset"
        || name == "shutterAngle")
        return "float";
    if (name == "imageCounter")
        return "int";
    if (name == "framesPerSecond" || name == "captureRate")
        return "rational";
    return {};
}

inline bool
exr_metadata_payload_allowed(std::string_view name, std::string_view type_name,
                             std::span<const std::byte> value,
                             bool is_opaque) noexcept
{
    if (is_opaque || !exr_metadata_name_allowed(name)
        || value.size() > static_cast<size_t>(INT32_MAX))
        return false;
    const auto expected = exr_metadata_expected_type(name);
    if (!expected.empty() && expected != type_name)
        return false;
    if (expected == "string" && (value.empty() || value.size() > 65536U))
        return false;
    if (type_name == "string") {
        if (value.empty())
            return true;
        const std::string_view s(reinterpret_cast<const char*>(value.data()),
                                 value.size());
        return exif_text_valid(s)
               && (name != "capDate" || exr_camera_date_valid(s));
    }
    const auto word = [value](size_t off) noexcept {
        uint32_t v = 0U;
        for (size_t i = 0; i < 4U; ++i)
            v |= static_cast<uint32_t>(value[off + i]) << (8U * i);
        return v;
    };
    if (type_name == "int")
        return value.size() == 4U;
    if (type_name == "rational")
        return value.size() == 8U && word(4U) != 0U
               && (expected != "rational"
                   || (word(0U) != 0U && word(0U) <= INT32_MAX));
    if (type_name == "double") {
        if (value.size() != 8U)
            return false;
        const uint64_t bits = word(0U)
                              | (static_cast<uint64_t>(word(4U)) << 32U);
        return std::isfinite(std::bit_cast<double>(bits));
    }
    if (type_name == "float") {
        if (value.size() != 4U)
            return false;
        const float v = std::bit_cast<float>(word(0U));
        if (!std::isfinite(v) || (exr_positive_float(name) && v <= 0.0F))
            return false;
        if (name == "latitude")
            return std::abs(v) <= 90.0F;
        if (name == "longitude")
            return std::abs(v) <= 180.0F;
        if (name == "utcOffset")
            return std::abs(v) < 86400.0F;
        return true;
    }
    // Unrecognized and compound EXR types belong to the direct adapter.
    return false;
}

}  // namespace openmeta::detail
