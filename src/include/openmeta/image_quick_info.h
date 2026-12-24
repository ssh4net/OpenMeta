// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "openmeta/container_scan.h"

#include <array>
#include <cstdint>
#include <span>

/** \file image_quick_info.h
 *  \brief Selective image catalog reads without a MetaStore or pixel decoder.
 *  Experimental C++ API.
 */

OPENMETA_PUBLIC_BEGIN
namespace openmeta {

enum class QuickInfoFields : uint32_t {
    None             = 0U,
    Dimensions       = 1U << 0,
    Orientation      = 1U << 1,
    Make             = 1U << 2,
    Model            = 1U << 3,
    LensMake         = 1U << 4,
    LensModel        = 1U << 5,
    FocalLength      = 1U << 6,
    FocalLength35mm  = 1U << 7,
    ExposureTime     = 1U << 8,
    FNumber          = 1U << 9,
    Iso              = 1U << 10,
    Flash            = 1U << 11,
    WhiteBalance     = 1U << 12,
    DateTimeOriginal = 1U << 13,
    Gps              = 1U << 14,
    Camera           = Make | Model,
    Lens             = LensMake | LensModel | FocalLength | FocalLength35mm,
    Exposure         = ExposureTime | FNumber | Iso | Flash | WhiteBalance,
    All              = (1U << 15) - 1U,
};

constexpr QuickInfoFields
operator|(QuickInfoFields a, QuickInfoFields b) noexcept
{
    return static_cast<QuickInfoFields>(static_cast<uint32_t>(a)
                                        | static_cast<uint32_t>(b));
}

constexpr QuickInfoFields
operator&(QuickInfoFields a, QuickInfoFields b) noexcept
{
    return static_cast<QuickInfoFields>(static_cast<uint32_t>(a)
                                        & static_cast<uint32_t>(b));
}

/// True when every requested bit is set. Test individual bits for optional values.
constexpr bool
has_quick_info_fields(QuickInfoFields set, QuickInfoFields requested) noexcept
{
    return (set & requested) == requested;
}

enum class QuickInfoMode : uint8_t {
    ExifOnly,     ///< Catalog hints. May stop at the first EXIF carrier.
    CheckHeader,  ///< Also check stored dimensions when requested and supported.
    HeaderOnly,   ///< Read only native dimensions. Ignores the field mask.
};

enum class QuickInfoStatus : uint8_t {
    Ok,
    InvalidArgument,
    Unsupported,
    Malformed,
    Ambiguous,
    LimitExceeded,
    ScratchTooSmall,
    IoError,
};

/// Compares stored width and height before orientation. Never authorizes allocation.
enum class QuickHeaderCheck : uint8_t {
    NotRequested,
    Unavailable,  ///< No independent header check for this carrier.
    HeaderOnly,   ///< Header read, no complete metadata pair to compare.
    Match,
    Mismatch,
};

struct ImageDimensions final {
    uint32_t width  = 0U;
    uint32_t height = 0U;
    bool valid() const noexcept { return width != 0U && height != 0U; }
};

struct QuickRational final {
    uint32_t numerator   = 0U;
    uint32_t denominator = 0U;
};

/// All values are owned by the result. Text fields are NUL terminated.
struct ImageQuickInfo final {
    QuickInfoFields present = QuickInfoFields::None;
    ImageDimensions exif_dimensions;  ///< PixelXDimension and PixelYDimension.
    ImageDimensions ifd0_dimensions;  ///< May describe a preview on RAW input.
    ImageDimensions
        header_dimensions;  ///< Independent encoded canvas, if available.
    uint16_t orientation       = 0U;
    uint16_t focal_length_35mm = 0U;
    uint16_t flash             = 0U;
    uint16_t white_balance     = 0U;
    uint32_t iso               = 0U;
    QuickRational focal_length;   ///< Millimetres.
    QuickRational exposure_time;  ///< Seconds.
    QuickRational f_number;
    std::array<char, 128> make {};
    std::array<char, 128> model {};
    std::array<char, 128> lens_make {};
    std::array<char, 128> lens_model {};
    std::array<char, 20> date_time_original {};
    double latitude  = 0.0;  ///< Signed decimal degrees, north positive.
    double longitude = 0.0;  ///< Signed decimal degrees, east positive.

    /// Catalog size in stored orientation. Check the source before using it.
    ImageDimensions dimensions() const noexcept
    {
        if (header_dimensions.valid()) {
            return header_dimensions;
        }
        return exif_dimensions.valid() ? exif_dimensions : ifd0_dimensions;
    }
};

struct QuickInfoOptions final {
    QuickInfoFields fields = QuickInfoFields::All;
    QuickInfoMode mode     = QuickInfoMode::ExifOnly;
    RandomAccessReadLimits limits { 1024U, 1024U * 1024U, 64U * 1024U };
    RandomAccessReadWindowOptions window_options;
};

/// Optional reusable non-overlapping buffers, disjoint from source and output.
/// An empty read_window selects a local 4 KiB cache. Otherwise supply >= 1024 bytes.
/// Multipart EXIF requires payload. Compressed EXIF additionally needs compressed.
struct QuickInfoScratch final {
    std::span<std::byte> read_window;
    std::span<std::byte> payload;
    std::span<std::byte> compressed;
};

struct QuickInfoResult final {
    QuickInfoStatus status        = QuickInfoStatus::Ok;
    ContainerFormat format        = ContainerFormat::Unknown;
    QuickHeaderCheck header_check = QuickHeaderCheck::NotRequested;
    RandomAccessReadState input;
    ImageQuickInfo info;
    bool ok() const noexcept { return status == QuickInfoStatus::Ok; }
};

/**
 * Read selected primary EXIF fields or inspect a supported image header.
 * Missing optional fields leave their presence bits clear. On failure info is
 * empty. Check header_check separately even on success. No mode validates
 * compressed pixels, decoder output layout or buffer sizes.
 *
 * The source must stay immutable during the call. Each concurrent call needs
 * separate scratch. Limits count source I/O, not zero-copy memory views.
 */
QuickInfoResult
read_image_quick_info(const RandomAccessSourceRange& source,
                      const QuickInfoOptions& options = {},
                      const QuickInfoScratch& scratch = {}) noexcept;

/// Opens a regular file once for bounded positional reads.
QuickInfoResult
read_image_quick_info(const char* path, const QuickInfoOptions& options = {},
                      const QuickInfoScratch& scratch = {}) noexcept;

}  // namespace openmeta
OPENMETA_PUBLIC_END
