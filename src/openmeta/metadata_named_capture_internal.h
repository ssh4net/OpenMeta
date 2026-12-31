// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "openmeta/metadata_authoring.h"
#include "openmeta/metadata_named.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace openmeta::detail {

inline constexpr std::array<MetadataNamedChoice, 4> kNamedCompositeImageChoices
    = { {
        { 0U, "Unknown" },
        { 1U, "Not a Composite Image" },
        { 2U, "General Composite Image" },
        { 3U, "Composite Image Captured While Shooting" },
    } };

inline constexpr MetadataNamedTag kNamedCaptureTags[] = {
    { "ExifIFD:CompositeImage",
      {},
      "integer",
      false,
      false,
      std::span<const MetadataNamedChoice>(kNamedCompositeImageChoices) },
    { "ExifIFD:CompositeImageCount",
      "ExifIFD:SourceImageNumberOfCompositeImage", "ushort2" },
    { "ExifIFD:CompositeImageExposureTimes/TotalExposurePeriod",
      "ExifIFD:SourceExposureTimesOfCompositeImage/TotalExposurePeriod",
      "urational" },
    { "ExifIFD:CompositeImageExposureTimes/SumOfExposureTimesOfAll",
      "ExifIFD:SourceExposureTimesOfCompositeImage/SumOfExposureTimesOfAll",
      "urational" },
    { "ExifIFD:CompositeImageExposureTimes/SumOfExposureTimesOfUsed",
      "ExifIFD:SourceExposureTimesOfCompositeImage/SumOfExposureTimesOfUsed",
      "urational" },
    { "ExifIFD:CompositeImageExposureTimes/MaxExposureTimesOfAll",
      "ExifIFD:SourceExposureTimesOfCompositeImage/MaxExposureTimesOfAll",
      "urational" },
    { "ExifIFD:CompositeImageExposureTimes/MaxExposureTimesOfUsed",
      "ExifIFD:SourceExposureTimesOfCompositeImage/MaxExposureTimesOfUsed",
      "urational" },
    { "ExifIFD:CompositeImageExposureTimes/MinExposureTimesOfAll",
      "ExifIFD:SourceExposureTimesOfCompositeImage/MinExposureTimesOfAll",
      "urational" },
    { "ExifIFD:CompositeImageExposureTimes/MinExposureTimesOfUsed",
      "ExifIFD:SourceExposureTimesOfCompositeImage/MinExposureTimesOfUsed",
      "urational" },
    { "ExifIFD:CompositeImageExposureTimes/NumberOfSequences",
      "ExifIFD:SourceExposureTimesOfCompositeImage/NumberOfSequences",
      "integer" },
    { "ExifIFD:CompositeImageExposureTimes/NumberOfImagesInSequences",
      "ExifIFD:SourceExposureTimesOfCompositeImage/NumberOfImagesInSequences",
      "integer" },
    { "ExifIFD:CompositeImageExposureTimes/Values",
      "ExifIFD:SourceExposureTimesOfCompositeImage/Values", "urational", true },

    { "ExifIFD:OECF/Columns", {}, "integer" },
    { "ExifIFD:OECF/Rows", {}, "integer" },
    { "ExifIFD:OECF/Names", {}, "text", true },
    { "ExifIFD:OECF/Values", {}, "srational", true },

    { "ExifIFD:SpatialFrequencyResponse/Columns", {}, "integer" },
    { "ExifIFD:SpatialFrequencyResponse/Rows", {}, "integer" },
    { "ExifIFD:SpatialFrequencyResponse/Names", {}, "text", true },
    { "ExifIFD:SpatialFrequencyResponse/Values", {}, "urational", true },

    { "ExifIFD:DeviceSettingDescription/Columns", {}, "integer" },
    { "ExifIFD:DeviceSettingDescription/Rows", {}, "integer" },
    { "ExifIFD:DeviceSettingDescription/Values", {}, "text", true },
};

// Resolve only an already matched catalog entry. The public paths and
// aliases map to six complete native EXIF values.
constexpr uint16_t
named_capture_tag(std::string_view name) noexcept
{
    const auto root = name.substr(0U, name.find('/'));
    if (root == "ExifIFD:CompositeImage")
        return 0xa460U;
    if (root == "ExifIFD:CompositeImageCount")
        return 0xa461U;
    if (root == "ExifIFD:CompositeImageExposureTimes")
        return 0xa462U;
    if (root == "ExifIFD:OECF")
        return 0x8828U;
    if (root == "ExifIFD:SpatialFrequencyResponse")
        return 0xa20cU;
    if (root == "ExifIFD:DeviceSettingDescription")
        return 0xa40bU;
    return 0U;
}

struct NamedCaptureEntry final {
    uint32_t field;
    MetadataAuthoringEntry entry;
};

/// Owns every byte span borrowed by entries until the caller copies them into
/// the creation store. Payload slots correspond to entries in vector order.
struct NamedCapturePlan final {
    NamedCapturePlan()                                       = default;
    NamedCapturePlan(const NamedCapturePlan&)                = delete;
    NamedCapturePlan& operator=(const NamedCapturePlan&)     = delete;
    NamedCapturePlan(NamedCapturePlan&&) noexcept            = default;
    NamedCapturePlan& operator=(NamedCapturePlan&&) noexcept = default;

    std::array<std::vector<std::byte>, 6> payloads;
    std::vector<NamedCaptureEntry> entries;
};

MetadataNamedResult
plan_named_capture(std::span<const MetadataAssignment> fields,
                   std::span<const uint32_t> selected,
                   NamedCapturePlan* plan) noexcept;

}  // namespace openmeta::detail
