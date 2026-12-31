// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "openmeta/metadata_reconcile.h"
#include "openmeta/metadata_translation.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace openmeta::detail {

struct ExifAliasDescriptor final {
    MetadataReconcileField field = MetadataReconcileField::None;
    std::string_view schema_ns;
    std::string_view path;
    uint16_t tag = 0U;
    MetadataCaptureTranslationMapping mapping
        = MetadataCaptureTranslationMapping::None;
};

inline constexpr std::string_view kTiffXmpNamespace
    = "http://ns.adobe.com/tiff/1.0/";
inline constexpr std::array<ExifAliasDescriptor, 3U> kExifAliases = { {
    { MetadataReconcileField::Description, kTiffXmpNamespace, "ImageDescription",
      0x010eU, MetadataCaptureTranslationMapping::XmpTiffImageDescription },
    { MetadataReconcileField::Creator, kTiffXmpNamespace, "Artist", 0x013bU,
      MetadataCaptureTranslationMapping::XmpTiffArtist },
    { MetadataReconcileField::Rights, kTiffXmpNamespace, "Copyright", 0x8298U,
      MetadataCaptureTranslationMapping::XmpTiffCopyright },
} };

}  // namespace openmeta::detail
