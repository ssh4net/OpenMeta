// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

namespace openmeta::detail {

inline constexpr const char*
iptc_dataset_name(uint16_t record, uint16_t dataset) noexcept
{
    if (record != 2U) {
        return "";
    }
    switch (dataset) {
    case 5U: return "ObjectName";
    case 10U: return "Urgency";
    case 15U: return "Category";
    case 20U: return "SupplementalCategory";
    case 25U: return "Keywords";
    case 40U: return "Instructions";
    case 80U: return "By-line";
    case 85U: return "By-lineTitle";
    case 90U: return "City";
    case 92U: return "Sub-location";
    case 95U: return "Province-State";
    case 100U: return "Country-PrimaryLocationCode";
    case 101U: return "Country-PrimaryLocationName";
    case 103U: return "TransmissionReference";
    case 105U: return "Headline";
    case 110U: return "Credit";
    case 115U: return "Source";
    case 116U: return "CopyrightNotice";
    case 120U: return "Caption-Abstract";
    case 122U: return "CaptionWriter";
    case 125U: return "RasterizedCaption";
    case 130U: return "ImageType";
    case 131U: return "ImageOrientation";
    case 150U: return "AudioType";
    case 151U: return "AudioSamplingRate";
    case 152U: return "AudioSamplingResolution";
    case 153U: return "AudioDuration";
    case 154U: return "AudioOutcue";
    case 200U: return "ObjectPreviewFileFormat";
    case 201U: return "ObjectPreviewFileVersion";
    case 202U: return "ObjectPreviewData";
    default: break;
    }
    return "";
}

}  // namespace openmeta::detail
