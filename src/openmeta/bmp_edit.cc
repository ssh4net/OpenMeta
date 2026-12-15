// SPDX-License-Identifier: Apache-2.0

#include "bmp_edit_internal.h"

#include <array>
#include <limits>

namespace openmeta::bmp_edit_internal {
namespace {

    constexpr uint64_t kBitmapFileHeaderSize = 14U;
    constexpr uint64_t kBitmapInfoHeaderSize = 40U;
    constexpr uint64_t kBitmapV5HeaderSize   = 124U;
    constexpr uint64_t kBitmapV5Start        = kBitmapFileHeaderSize;
    constexpr uint64_t kBitmapInfoEnd = kBitmapV5Start + kBitmapInfoHeaderSize;
    constexpr uint64_t kBitmapV5End   = kBitmapV5Start + kBitmapV5HeaderSize;
    constexpr uint64_t kMaximumAlignmentPadding = 3U;
    constexpr uint32_t kBiRgb                   = 0U;
    constexpr uint32_t kBiBitfields             = 3U;
    constexpr uint32_t kProfileEmbedded         = 0x4D424544U;
    constexpr uint32_t kProfileLinked           = 0x4C494E4BU;
    constexpr uint32_t kLcsSrgb                 = 0x73524742U;

    struct Bitmap final {
        uint64_t pixel_offset   = 0U;
        uint64_t pixel_size     = 0U;
        uint64_t pixel_end      = 0U;
        uint64_t profile_offset = 0U;
        uint64_t profile_size   = 0U;
        uint64_t profile_end    = 0U;
        uint32_t dib_size       = 0U;
        uint32_t profile_data   = 0U;
        uint32_t width          = 0U;
        uint32_t height         = 0U;
        uint32_t compression    = 0U;
        uint16_t samples        = 0U;
        std::array<uint16_t, kTransferTargetImageSpecMaxSamples>
            bits_per_sample {};
        bool embedded_profile = false;
        bool linked_profile   = false;
        bool has_v5_header    = false;
    };

    static void set_message(std::string* message, const char* value) noexcept
    {
        if (message) {
            *message = value;
        }
    }


    static bool has_range(uint64_t offset, uint64_t size,
                          uint64_t limit) noexcept
    {
        return offset <= limit && size <= limit - offset;
    }


    static uint8_t byte_at(std::span<const std::byte> bytes,
                           uint64_t offset) noexcept
    {
        return std::to_integer<uint8_t>(bytes[static_cast<size_t>(offset)]);
    }


    static bool read_u16le(std::span<const std::byte> bytes, uint64_t offset,
                           uint16_t* value) noexcept
    {
        if (!value || !has_range(offset, 2U, bytes.size())) {
            return false;
        }
        *value = static_cast<uint16_t>(
            static_cast<uint16_t>(byte_at(bytes, offset))
            | (static_cast<uint16_t>(byte_at(bytes, offset + 1U)) << 8U));
        return true;
    }


    static bool read_u32le(std::span<const std::byte> bytes, uint64_t offset,
                           uint32_t* value) noexcept
    {
        if (!value || !has_range(offset, 4U, bytes.size())) {
            return false;
        }
        *value = static_cast<uint32_t>(byte_at(bytes, offset))
                 | (static_cast<uint32_t>(byte_at(bytes, offset + 1U)) << 8U)
                 | (static_cast<uint32_t>(byte_at(bytes, offset + 2U)) << 16U)
                 | (static_cast<uint32_t>(byte_at(bytes, offset + 3U)) << 24U);
        return true;
    }


    static bool read_u32be(std::span<const std::byte> bytes, uint64_t offset,
                           uint32_t* value) noexcept
    {
        if (!value || !has_range(offset, 4U, bytes.size())) {
            return false;
        }
        *value = (static_cast<uint32_t>(byte_at(bytes, offset)) << 24U)
                 | (static_cast<uint32_t>(byte_at(bytes, offset + 1U)) << 16U)
                 | (static_cast<uint32_t>(byte_at(bytes, offset + 2U)) << 8U)
                 | static_cast<uint32_t>(byte_at(bytes, offset + 3U));
        return true;
    }


    static void write_u32le(std::vector<std::byte>* bytes, uint64_t offset,
                            uint32_t value) noexcept
    {
        (*bytes)[static_cast<size_t>(offset)] = static_cast<std::byte>(value
                                                                       & 0xFFU);
        (*bytes)[static_cast<size_t>(offset + 1U)] = static_cast<std::byte>(
            (value >> 8U) & 0xFFU);
        (*bytes)[static_cast<size_t>(offset + 2U)] = static_cast<std::byte>(
            (value >> 16U) & 0xFFU);
        (*bytes)[static_cast<size_t>(offset + 3U)] = static_cast<std::byte>(
            (value >> 24U) & 0xFFU);
    }


    static bool has_signature(std::span<const std::byte> bytes, uint64_t offset,
                              const char* signature, uint64_t length) noexcept
    {
        if (!signature || !has_range(offset, length, bytes.size())) {
            return false;
        }
        for (uint64_t index = 0U; index < length; ++index) {
            if (byte_at(bytes, offset + index)
                != static_cast<uint8_t>(signature[index])) {
                return false;
            }
        }
        return true;
    }


    static TransferStatus
    validate_icc_profile(std::span<const std::byte> profile, bool input_profile,
                         std::string* message) noexcept
    {
        if (profile.size() < 128U) {
            set_message(
                message,
                input_profile
                    ? "BMP V5 embedded ICC profile is shorter than its header"
                    : "BMP V5 ICC replacement is shorter than its header");
            return TransferStatus::Malformed;
        }
        uint32_t declared_size = 0U;
        if (!read_u32be(profile, 0U, &declared_size)
            || static_cast<uint64_t>(declared_size) != profile.size()
            || !has_signature(profile, 36U, "acsp", 4U)) {
            set_message(
                message,
                input_profile
                    ? "BMP V5 embedded ICC profile has an invalid declared extent or signature"
                    : "BMP V5 ICC replacement has an invalid declared extent or signature");
            return TransferStatus::Malformed;
        }
        if (!has_signature(profile, 16U, "RGB ", 4U)) {
            set_message(message, input_profile
                                     ? "BMP V5 embedded ICC profile is not RGB"
                                     : "BMP V5 ICC replacement must be RGB");
            return input_profile ? TransferStatus::Malformed
                                 : TransferStatus::InvalidArgument;
        }
        return TransferStatus::Ok;
    }


    static bool bit_count(uint32_t mask, uint16_t* count) noexcept
    {
        if (!count || mask == 0U) {
            return false;
        }
        while ((mask & 1U) == 0U) {
            mask >>= 1U;
        }
        uint16_t width = 0U;
        while ((mask & 1U) != 0U) {
            ++width;
            mask >>= 1U;
        }
        if (mask != 0U) {
            return false;
        }
        *count = width;
        return true;
    }


    static TransferStatus
    set_bitfield_samples(uint32_t bit_count_value, uint32_t red_mask,
                         uint32_t green_mask, uint32_t blue_mask,
                         uint32_t alpha_mask, Bitmap* bitmap,
                         std::string* message) noexcept
    {
        if (!bitmap) {
            set_message(message, "BMP raster output is null");
            return TransferStatus::InvalidArgument;
        }
        const uint32_t valid_bits = bit_count_value == 32U
                                        ? std::numeric_limits<uint32_t>::max()
                                        : (1U << bit_count_value) - 1U;
        if (red_mask == 0U || green_mask == 0U || blue_mask == 0U
            || ((red_mask | green_mask | blue_mask | alpha_mask) & ~valid_bits)
                   != 0U
            || (red_mask & green_mask) != 0U || (red_mask & blue_mask) != 0U
            || (red_mask & alpha_mask) != 0U || (green_mask & blue_mask) != 0U
            || (green_mask & alpha_mask) != 0U
            || (blue_mask & alpha_mask) != 0U) {
            set_message(
                message,
                "BMP V5 channel masks are empty, overlapping, or out of range");
            return TransferStatus::Malformed;
        }
        const uint32_t masks[4U] = { red_mask, green_mask, blue_mask,
                                     alpha_mask };
        for (uint16_t index = 0U; index < 3U; ++index) {
            if (!bit_count(masks[index], &bitmap->bits_per_sample[index])) {
                set_message(message, "BMP V5 color masks must be contiguous");
                return TransferStatus::Unsupported;
            }
        }
        bitmap->samples = 3U;
        if (alpha_mask != 0U) {
            if (!bit_count(alpha_mask, &bitmap->bits_per_sample[3U])) {
                set_message(message, "BMP V5 alpha mask must be contiguous");
                return TransferStatus::Unsupported;
            }
            bitmap->samples = 4U;
        }
        return TransferStatus::Ok;
    }


    static bool is_zero_padding(std::span<const std::byte> input,
                                uint64_t offset) noexcept
    {
        if (offset > input.size()) {
            return false;
        }
        const uint64_t length = input.size() - offset;
        if (length > kMaximumAlignmentPadding) {
            return false;
        }
        for (uint64_t index = offset; index < input.size(); ++index) {
            if (byte_at(input, index) != 0U) {
                return false;
            }
        }
        return true;
    }


    static TransferStatus parse(std::span<const std::byte> input,
                                Bitmap* bitmap, std::string* message) noexcept
    {
        if (!bitmap) {
            set_message(message, "BMP raster output is null");
            return TransferStatus::InvalidArgument;
        }
        if (input.size() < kBitmapFileHeaderSize) {
            set_message(message, "BMP file header is truncated");
            return TransferStatus::Malformed;
        }
        if (byte_at(input, 0U) != static_cast<uint8_t>('B')
            || byte_at(input, 1U) != static_cast<uint8_t>('M')) {
            set_message(message, "input is not a BMP file");
            return TransferStatus::Unsupported;
        }
        if (input.size() > std::numeric_limits<uint32_t>::max()) {
            set_message(message,
                        "BMP input exceeds its 32-bit file-size field");
            return TransferStatus::LimitExceeded;
        }
        uint32_t declared_file_size = 0U;
        uint32_t pixel_offset       = 0U;
        uint32_t dib_size           = 0U;
        if (!read_u32le(input, 2U, &declared_file_size)
            || !read_u32le(input, 10U, &pixel_offset)
            || !read_u32le(input, 14U, &dib_size)) {
            set_message(message, "BMP file or DIB header is truncated");
            return TransferStatus::Malformed;
        }
        if (declared_file_size != input.size()) {
            set_message(
                message,
                "BMP declared file size does not match its input extent");
            return TransferStatus::Malformed;
        }
        if (dib_size != kBitmapInfoHeaderSize
            && dib_size != kBitmapV5HeaderSize) {
            set_message(
                message,
                "BMP raster validation supports 40-byte BITMAPINFOHEADER and 124-byte BITMAPV5HEADER files");
            return TransferStatus::Unsupported;
        }
        const bool has_v5_header = dib_size == kBitmapV5HeaderSize;
        const uint64_t dib_end = has_v5_header ? kBitmapV5End : kBitmapInfoEnd;
        if (input.size() < dib_end) {
            set_message(message, "BMP DIB header is truncated");
            return TransferStatus::Malformed;
        }

        uint32_t raw_width    = 0U;
        uint32_t raw_height   = 0U;
        uint16_t planes       = 0U;
        uint16_t pixel_bits   = 0U;
        uint32_t compression  = 0U;
        uint32_t image_size   = 0U;
        uint32_t color_count  = 0U;
        uint32_t red_mask     = 0U;
        uint32_t green_mask   = 0U;
        uint32_t blue_mask    = 0U;
        uint32_t alpha_mask   = 0U;
        uint32_t color_space  = 0U;
        uint32_t profile_data = 0U;
        uint32_t profile_size = 0U;
        if (!read_u32le(input, 18U, &raw_width)
            || !read_u32le(input, 22U, &raw_height)
            || !read_u16le(input, 26U, &planes)
            || !read_u16le(input, 28U, &pixel_bits)
            || !read_u32le(input, 30U, &compression)
            || !read_u32le(input, 34U, &image_size)
            || !read_u32le(input, 46U, &color_count)) {
            set_message(message, "BMP raster header is truncated");
            return TransferStatus::Malformed;
        }
        if (has_v5_header
            && (!read_u32le(input, 54U, &red_mask)
                || !read_u32le(input, 58U, &green_mask)
                || !read_u32le(input, 62U, &blue_mask)
                || !read_u32le(input, 66U, &alpha_mask)
                || !read_u32le(input, 70U, &color_space)
                || !read_u32le(input, 126U, &profile_data)
                || !read_u32le(input, 130U, &profile_size))) {
            set_message(message,
                        "BMP V5 color or profile fields are truncated");
            return TransferStatus::Malformed;
        }
        if (raw_width == 0U || raw_width > 0x7FFFFFFFU) {
            set_message(message,
                        "BMP width must be a positive signed 32-bit value");
            return TransferStatus::Malformed;
        }
        const int64_t signed_height = raw_height <= 0x7FFFFFFFU
                                          ? static_cast<int64_t>(raw_height)
                                          : static_cast<int64_t>(raw_height)
                                                - 0x100000000LL;
        if (signed_height == 0
            || signed_height == std::numeric_limits<int32_t>::min()) {
            set_message(message, "BMP height is zero or out of range");
            return TransferStatus::Malformed;
        }
        if (planes != 1U) {
            set_message(message, "BMP plane count must be one");
            return TransferStatus::Malformed;
        }
        if (compression != kBiRgb
            && !(has_v5_header && compression == kBiBitfields)) {
            set_message(
                message,
                "BMP compression is outside the supported BI_RGB profile and V5 BI_BITFIELDS profile");
            return TransferStatus::Unsupported;
        }
        const bool indexed_depth = pixel_bits == 1U || pixel_bits == 4U
                                   || pixel_bits == 8U;
        if ((compression == kBiRgb && !indexed_depth && pixel_bits != 16U
             && pixel_bits != 24U && pixel_bits != 32U)
            || (compression == kBiBitfields && pixel_bits != 16U
                && pixel_bits != 32U)) {
            set_message(
                message,
                "BMP bit depth is outside the supported indexed and RGB profiles");
            return TransferStatus::Unsupported;
        }

        Bitmap parsed;
        parsed.dib_size      = dib_size;
        parsed.has_v5_header = has_v5_header;
        parsed.width         = raw_width;
        parsed.height        = static_cast<uint32_t>(
            signed_height < 0 ? -signed_height : signed_height);
        parsed.compression  = compression;
        parsed.pixel_offset = pixel_offset;

        if (indexed_depth) {
            parsed.samples             = 1U;
            parsed.bits_per_sample[0U] = pixel_bits;
        } else if (compression == kBiRgb) {
            parsed.samples = 3U;
            if (pixel_bits == 16U) {
                parsed.bits_per_sample[0U] = 5U;
                parsed.bits_per_sample[1U] = 5U;
                parsed.bits_per_sample[2U] = 5U;
            } else {
                parsed.bits_per_sample[0U] = 8U;
                parsed.bits_per_sample[1U] = 8U;
                parsed.bits_per_sample[2U] = 8U;
            }
        } else {
            const TransferStatus mask_status
                = set_bitfield_samples(pixel_bits, red_mask, green_mask,
                                       blue_mask, alpha_mask, &parsed, message);
            if (mask_status != TransferStatus::Ok) {
                return mask_status;
            }
        }

        uint64_t palette_entries = color_count;
        if (indexed_depth) {
            const uint64_t max_palette_entries = 1ULL << pixel_bits;
            if (palette_entries == 0U) {
                palette_entries = max_palette_entries;
            } else if (palette_entries > max_palette_entries) {
                set_message(
                    message,
                    "BMP indexed color table exceeds its bit-depth palette limit");
                return TransferStatus::Malformed;
            }
        }
        const uint64_t palette_bytes        = palette_entries * 4U;
        const uint64_t minimum_pixel_offset = dib_end + palette_bytes;
        if (parsed.pixel_offset < minimum_pixel_offset
            || parsed.pixel_offset > input.size()) {
            set_message(message,
                        "BMP pixel offset overlaps its header or color table");
            return TransferStatus::Malformed;
        }

        uint64_t row_bits   = 0U;
        uint64_t row_words  = 0U;
        uint64_t row_bytes  = 0U;
        uint64_t pixel_size = 0U;
        if (parsed.width
            > (std::numeric_limits<uint64_t>::max() - 31U) / pixel_bits) {
            set_message(message, "BMP raster row size overflows");
            return TransferStatus::LimitExceeded;
        }
        row_bits  = static_cast<uint64_t>(parsed.width) * pixel_bits;
        row_words = (row_bits + 31U) / 32U;
        if (row_words > std::numeric_limits<uint64_t>::max() / 4U) {
            set_message(message, "BMP raster stride overflows");
            return TransferStatus::LimitExceeded;
        }
        row_bytes = row_words * 4U;
        if (row_bytes > std::numeric_limits<uint64_t>::max() / parsed.height) {
            set_message(message, "BMP raster extent overflows");
            return TransferStatus::LimitExceeded;
        }
        pixel_size = row_bytes * parsed.height;
        if (image_size != 0U && image_size != pixel_size) {
            set_message(
                message,
                "BMP uncompressed image size conflicts with its raster dimensions");
            return TransferStatus::Malformed;
        }
        if (!has_range(parsed.pixel_offset, pixel_size, declared_file_size)) {
            set_message(message, "BMP pixel array is truncated");
            return TransferStatus::Malformed;
        }
        parsed.pixel_size = pixel_size;
        parsed.pixel_end  = parsed.pixel_offset + pixel_size;

        if (has_v5_header && color_space == kProfileEmbedded) {
            if (profile_data == 0U || profile_size == 0U) {
                set_message(
                    message,
                    "BMP V5 embedded profile has an empty offset or extent");
                return TransferStatus::Malformed;
            }
            uint64_t profile_offset = 0U;
            profile_offset          = kBitmapV5Start + profile_data;
            if (profile_offset < parsed.pixel_end
                || !has_range(profile_offset, profile_size,
                              declared_file_size)) {
                set_message(
                    message,
                    "BMP V5 embedded profile overlaps the raster or exceeds the file bounds");
                return TransferStatus::Malformed;
            }
            const std::span<const std::byte> profile
                = input.subspan(static_cast<size_t>(profile_offset),
                                static_cast<size_t>(profile_size));
            const TransferStatus profile_status
                = validate_icc_profile(profile, true, message);
            if (profile_status != TransferStatus::Ok) {
                return profile_status;
            }
            parsed.embedded_profile = true;
            parsed.profile_data     = profile_data;
            parsed.profile_offset   = profile_offset;
            parsed.profile_size     = profile_size;
            parsed.profile_end      = profile_offset + profile_size;
        } else if (has_v5_header && color_space == kProfileLinked) {
            parsed.linked_profile = true;
        }

        *bitmap = parsed;
        return TransferStatus::Ok;
    }


    static TransferStatus
    validate_claims(const Bitmap& bitmap,
                    const TransferTargetImageSpec& expected,
                    std::string* message) noexcept
    {
        if (expected.has_photometric_interpretation
            || expected.has_planar_configuration || expected.has_compression) {
            set_message(
                message,
                "BMP raster validation does not support TIFF-specific photometric, planar, or compression claims");
            return TransferStatus::Unsupported;
        }
        if (expected.has_orientation || expected.has_exif_color_space) {
            set_message(
                message,
                "BMP headers do not establish EXIF orientation or ColorSpace");
            return TransferStatus::Unsupported;
        }
        if (expected.has_dimensions
            && (expected.width == 0U || expected.height == 0U)) {
            set_message(message, "target image dimensions must be non-zero");
            return TransferStatus::InvalidArgument;
        }
        if (expected.has_samples_per_pixel
            && (expected.samples_per_pixel == 0U
                || expected.samples_per_pixel
                       > kTransferTargetImageSpecMaxSamples)) {
            set_message(message, "target samples-per-pixel is out of range");
            return TransferStatus::InvalidArgument;
        }
        if (expected.bits_per_sample_count > kTransferTargetImageSpecMaxSamples
            || expected.sample_format_count
                   > kTransferTargetImageSpecMaxSamples) {
            set_message(message, "target sample fact count is out of range");
            return TransferStatus::InvalidArgument;
        }
        if (expected.has_samples_per_pixel
            && expected.bits_per_sample_count > 1U
            && expected.bits_per_sample_count != expected.samples_per_pixel) {
            set_message(
                message,
                "target bits-per-sample count must be one or samples-per-pixel");
            return TransferStatus::InvalidArgument;
        }
        if (expected.has_samples_per_pixel && expected.sample_format_count > 1U
            && expected.sample_format_count != expected.samples_per_pixel) {
            set_message(
                message,
                "target sample-format count must be one or samples-per-pixel");
            return TransferStatus::InvalidArgument;
        }
        for (uint16_t index = 0U; index < expected.bits_per_sample_count;
             ++index) {
            if (expected.bits_per_sample[index] == 0U) {
                set_message(message,
                            "target bits-per-sample values must be non-zero");
                return TransferStatus::InvalidArgument;
            }
        }
        for (uint16_t index = 0U; index < expected.sample_format_count;
             ++index) {
            if (expected.sample_format[index] == 0U) {
                set_message(message,
                            "target sample-format values must be non-zero");
                return TransferStatus::InvalidArgument;
            }
        }
        if (expected.has_dimensions
            && (expected.width != bitmap.width
                || expected.height != bitmap.height)) {
            set_message(message,
                        "target image dimensions conflict with BMP dimensions");
            return TransferStatus::InvalidArgument;
        }
        if (expected.has_samples_per_pixel
            && expected.samples_per_pixel != bitmap.samples) {
            set_message(
                message,
                "target SamplesPerPixel conflicts with BMP channel layout");
            return TransferStatus::InvalidArgument;
        }
        if (expected.bits_per_sample_count != 0U) {
            if (expected.bits_per_sample_count == 1U && bitmap.samples > 1U
                && !expected.has_samples_per_pixel) {
                set_message(
                    message,
                    "a single BMP BitsPerSample claim requires SamplesPerPixel");
                return TransferStatus::InvalidArgument;
            }
            if (expected.bits_per_sample_count != 1U
                && expected.bits_per_sample_count != bitmap.samples) {
                set_message(
                    message,
                    "target BitsPerSample count conflicts with BMP channel count");
                return TransferStatus::InvalidArgument;
            }
            for (uint16_t index = 0U; index < bitmap.samples; ++index) {
                const uint16_t expected_index
                    = expected.bits_per_sample_count == 1U ? 0U : index;
                if (expected.bits_per_sample[expected_index]
                    != bitmap.bits_per_sample[index]) {
                    set_message(
                        message,
                        "target BitsPerSample conflicts with BMP channel layout");
                    return TransferStatus::InvalidArgument;
                }
            }
        }
        if (expected.sample_format_count != 0U) {
            if (expected.sample_format_count == 1U && bitmap.samples > 1U
                && !expected.has_samples_per_pixel) {
                set_message(
                    message,
                    "a single BMP SampleFormat claim requires SamplesPerPixel");
                return TransferStatus::InvalidArgument;
            }
            if (expected.sample_format_count != 1U
                && expected.sample_format_count != bitmap.samples) {
                set_message(
                    message,
                    "target SampleFormat count conflicts with BMP V5 channel count");
                return TransferStatus::InvalidArgument;
            }
            for (uint16_t index = 0U; index < expected.sample_format_count;
                 ++index) {
                if (expected.sample_format[index] != 1U) {
                    set_message(message, "BMP samples are unsigned integers");
                    return TransferStatus::InvalidArgument;
                }
            }
        }
        return TransferStatus::Ok;
    }


    static TransferStatus validate_edit(const IccEdit& edit,
                                        std::string* message) noexcept
    {
        if ((edit.action == IccAction::Keep || edit.action == IccAction::Remove)
            && !edit.profile.empty()) {
            set_message(
                message,
                "BMP ICC keep and remove actions cannot carry replacement bytes");
            return TransferStatus::InvalidArgument;
        }
        if (edit.action == IccAction::Replace && edit.profile.empty()) {
            set_message(message,
                        "BMP ICC replacement action requires profile bytes");
            return TransferStatus::InvalidArgument;
        }
        if (edit.action != IccAction::Keep && edit.action != IccAction::Replace
            && edit.action != IccAction::Remove) {
            set_message(message, "BMP ICC action is invalid");
            return TransferStatus::InvalidArgument;
        }
        if (edit.profile.size() > std::numeric_limits<uint32_t>::max()) {
            set_message(
                message,
                "BMP ICC replacement exceeds its 32-bit profile-size field");
            return TransferStatus::LimitExceeded;
        }
        return TransferStatus::Ok;
    }


    static TransferStatus
    plan_rewrite(std::span<const std::byte> input, const Bitmap& bitmap,
                 const IccEdit& edit, uint64_t* output_size,
                 uint32_t* output_profile_data, std::string* message) noexcept
    {
        if (!output_size || !output_profile_data) {
            set_message(message, "BMP rewrite plan output is null");
            return TransferStatus::InvalidArgument;
        }
        *output_size         = input.size();
        *output_profile_data = bitmap.profile_data;
        if (edit.action == IccAction::Keep) {
            return TransferStatus::Ok;
        }
        if (!bitmap.has_v5_header) {
            set_message(message,
                        "BMP ICC mutation requires a 124-byte BITMAPV5HEADER");
            return TransferStatus::Unsupported;
        }
        if (bitmap.linked_profile) {
            set_message(message, "BMP V5 linked ICC profiles cannot be edited");
            return TransferStatus::Unsupported;
        }
        if (edit.action == IccAction::Replace) {
            const TransferStatus profile_status
                = validate_icc_profile(edit.profile, false, message);
            if (profile_status != TransferStatus::Ok) {
                return profile_status;
            }
        }
        if (bitmap.embedded_profile
            && !is_zero_padding(input, bitmap.profile_end)) {
            set_message(
                message,
                "BMP V5 embedded ICC profile has a non-padding suffix; edit is ambiguous");
            return TransferStatus::Unsupported;
        }

        uint64_t planned = input.size();
        if (bitmap.embedded_profile) {
            planned -= bitmap.profile_size;
        }
        if (edit.action == IccAction::Replace) {
            if (edit.profile.size()
                > std::numeric_limits<uint64_t>::max() - planned) {
                set_message(message,
                            "BMP ICC replacement output size overflows");
                return TransferStatus::LimitExceeded;
            }
            if (bitmap.embedded_profile) {
                planned += edit.profile.size();
                *output_profile_data = bitmap.profile_data;
            } else {
                planned = input.size();
                if (edit.profile.size()
                    > std::numeric_limits<uint64_t>::max() - planned) {
                    set_message(message,
                                "BMP ICC insertion output size overflows");
                    return TransferStatus::LimitExceeded;
                }
                *output_profile_data = static_cast<uint32_t>(input.size()
                                                             - kBitmapV5Start);
                planned += edit.profile.size();
            }
        }
        if (planned > std::numeric_limits<uint32_t>::max()) {
            set_message(message,
                        "rewritten BMP exceeds its 32-bit file-size field");
            return TransferStatus::LimitExceeded;
        }
        *output_size = planned;
        return TransferStatus::Ok;
    }


    static TransferStatus
    emit_rewrite(std::span<const std::byte> input, const Bitmap& bitmap,
                 const IccEdit& edit, uint32_t output_profile_data,
                 uint64_t output_size, std::vector<std::byte>* output,
                 std::string* message)
    {
        std::vector<std::byte> rewritten;
        if (output_size > rewritten.max_size()) {
            set_message(message,
                        "rewritten BMP exceeds vector capacity limits");
            return TransferStatus::LimitExceeded;
        }
        rewritten.reserve(static_cast<size_t>(output_size));
        if (edit.action == IccAction::Keep) {
            rewritten.insert(rewritten.end(), input.begin(), input.end());
        } else if (!bitmap.embedded_profile) {
            rewritten.insert(rewritten.end(), input.begin(), input.end());
            if (edit.action == IccAction::Replace) {
                rewritten.insert(rewritten.end(), edit.profile.begin(),
                                 edit.profile.end());
            }
        } else {
            const std::span<const std::byte> prefix = input.first(
                static_cast<size_t>(bitmap.profile_offset));
            const std::span<const std::byte> suffix = input.subspan(
                static_cast<size_t>(bitmap.profile_end));
            rewritten.insert(rewritten.end(), prefix.begin(), prefix.end());
            if (edit.action == IccAction::Replace) {
                rewritten.insert(rewritten.end(), edit.profile.begin(),
                                 edit.profile.end());
            }
            rewritten.insert(rewritten.end(), suffix.begin(), suffix.end());
        }
        if (rewritten.size() != static_cast<size_t>(output_size)) {
            set_message(message, "BMP rewrite size planning was inconsistent");
            return TransferStatus::InternalError;
        }
        write_u32le(&rewritten, 2U, static_cast<uint32_t>(output_size));
        if (edit.action == IccAction::Replace) {
            write_u32le(&rewritten, 70U, kProfileEmbedded);
            write_u32le(&rewritten, 126U, output_profile_data);
            write_u32le(&rewritten, 130U,
                        static_cast<uint32_t>(edit.profile.size()));
        } else if (edit.action == IccAction::Remove
                   && bitmap.embedded_profile) {
            write_u32le(&rewritten, 70U, kLcsSrgb);
            write_u32le(&rewritten, 126U, 0U);
            write_u32le(&rewritten, 130U, 0U);
        }
        output->swap(rewritten);
        return TransferStatus::Ok;
    }

    static void fill_actual(const Bitmap& bitmap,
                            TransferTargetImageSpec* actual) noexcept
    {
        if (!actual) {
            return;
        }
        TransferTargetImageSpec facts;
        facts.has_dimensions        = true;
        facts.width                 = bitmap.width;
        facts.height                = bitmap.height;
        facts.has_samples_per_pixel = true;
        facts.samples_per_pixel     = bitmap.samples;
        facts.bits_per_sample_count = bitmap.samples;
        facts.sample_format_count   = bitmap.samples;
        for (uint16_t index = 0U; index < bitmap.samples; ++index) {
            facts.bits_per_sample[index] = bitmap.bits_per_sample[index];
            facts.sample_format[index]   = 1U;
        }
        *actual = facts;
    }

}  // namespace

TransferStatus
validate(std::span<const std::byte> input,
         const TransferTargetImageSpec& expected, std::string* message,
         TransferTargetImageSpec* actual) noexcept
{
    if (message) {
        message->clear();
    }
    Bitmap bitmap;
    const TransferStatus parsed = parse(input, &bitmap, message);
    if (parsed != TransferStatus::Ok) {
        return parsed;
    }
    const TransferStatus claims = validate_claims(bitmap, expected, message);
    if (claims == TransferStatus::Ok) {
        fill_actual(bitmap, actual);
    }
    return claims;
}


TransferStatus
rewrite(std::span<const std::byte> input, const IccEdit& edit,
        std::vector<std::byte>* output, std::string* message,
        uint64_t* planned_size) noexcept
{
    if (message) {
        message->clear();
    }
    if (!output && !planned_size) {
        set_message(
            message,
            "BMP rewrite requires output storage or a planned size result");
        return TransferStatus::InvalidArgument;
    }
    TransferStatus status = validate_edit(edit, message);
    if (status != TransferStatus::Ok) {
        return status;
    }
    Bitmap bitmap;
    status = parse(input, &bitmap, message);
    if (status != TransferStatus::Ok) {
        return status;
    }
    const TransferTargetImageSpec no_claims;
    status = validate_claims(bitmap, no_claims, message);
    if (status != TransferStatus::Ok) {
        return status;
    }
    uint64_t output_size         = 0U;
    uint32_t output_profile_data = 0U;
    status = plan_rewrite(input, bitmap, edit, &output_size,
                          &output_profile_data, message);
    if (status != TransferStatus::Ok) {
        return status;
    }
    if (!output) {
        *planned_size = output_size;
        return TransferStatus::Ok;
    }
    status = emit_rewrite(input, bitmap, edit, output_profile_data, output_size,
                          output, message);
    if (status != TransferStatus::Ok) {
        return status;
    }
    if (planned_size) {
        *planned_size = output_size;
    }
    return TransferStatus::Ok;
}

}  // namespace openmeta::bmp_edit_internal
