// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string_view>

namespace openmeta::detail {

// Only these directory links are reconstructed by the EXIF writer.
// Other IFD pointers can refer to data that has no destination.
inline constexpr bool
is_regenerated_ifd_pointer(std::string_view ifd, uint16_t tag) noexcept
{
    switch (tag) {
    case 0x8769U:
    case 0x8825U:
    case 0x014AU: return ifd == "ifd0";
    case 0xA005U: return ifd == "exififd";
    default: return false;
    }
}

inline constexpr bool
is_target_local_tiff_storage_tag(uint16_t tag) noexcept
{
    switch (tag) {
    case 0x0111U:  // StripOffsets
    case 0x0117U:  // StripByteCounts
    case 0x0120U:  // FreeOffsets
    case 0x0121U:  // FreeByteCounts
    case 0x0144U:  // TileOffsets
    case 0x0145U:  // TileByteCounts
    case 0x0201U:  // JPEGInterchangeFormat
    case 0x0202U:  // JPEGInterchangeFormatLength
        return true;
    default: return false;
    }
}

inline constexpr bool
is_tiff_image_layout_tag(uint16_t tag) noexcept
{
    switch (tag) {
    case 0x0100U:  // ImageWidth
    case 0x0101U:  // ImageLength
    case 0x0102U:  // BitsPerSample
    case 0x0103U:  // Compression
    case 0x0106U:  // PhotometricInterpretation
    case 0x0112U:  // Orientation
    case 0x0115U:  // SamplesPerPixel
    case 0x0116U:  // RowsPerStrip
    case 0x011CU:  // PlanarConfiguration
    case 0x013DU:  // Predictor
    case 0x0140U:  // ColorMap
    case 0x0142U:  // TileWidth
    case 0x0143U:  // TileLength
    case 0x0152U:  // ExtraSamples
    case 0x0153U:  // SampleFormat
    case 0x015BU:  // JPEGTables
    case 0x0211U:  // YCbCrCoefficients
    case 0x0212U:  // YCbCrSubSampling
    case 0x0213U:  // YCbCrPositioning
    case 0x0214U:  // ReferenceBlackWhite
        return true;
    default: return is_target_local_tiff_storage_tag(tag);
    }
}

inline constexpr bool
is_exif_ifd_image_layout_tag(uint16_t tag) noexcept
{
    switch (tag) {
    case 0x9101U:  // ComponentsConfiguration
    case 0x9102U:  // CompressedBitsPerPixel
    case 0xA001U:  // ColorSpace
    case 0xA002U:  // PixelXDimension
    case 0xA003U:  // PixelYDimension
    case 0xA500U:  // Gamma
        return true;
    default: return false;
    }
}

}  // namespace openmeta::detail
