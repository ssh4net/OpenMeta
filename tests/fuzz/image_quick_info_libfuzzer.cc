// SPDX-License-Identifier: Apache-2.0

#include "openmeta/image_quick_info.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <span>

namespace openmeta {
namespace {

    static constexpr size_t kMaxInputBytes = 64U * 1024U;
    static constexpr QuickInfoFields kSelectedFields
        = QuickInfoFields::Dimensions | QuickInfoFields::FocalLength;

    [[noreturn]] static void fuzz_trap() noexcept
    {
#if defined(__clang__) || defined(__GNUC__)
        __builtin_trap();
#else
        std::abort();
#endif
    }

    static void require(bool condition) noexcept
    {
        if (!condition) {
            fuzz_trap();
        }
    }

    static bool same_dimensions(ImageDimensions left,
                                ImageDimensions right) noexcept
    {
        return left.width == right.width && left.height == right.height;
    }

    struct FuzzCallback final {
        std::span<const std::byte> bytes;
    };

    static RandomAccessIoResult
    fuzz_read_at(void* context, uint64_t offset,
                 std::span<std::byte> destination) noexcept
    {
        FuzzCallback& callback = *static_cast<FuzzCallback*>(context);
        const uint64_t size    = static_cast<uint64_t>(callback.bytes.size());
        if (offset > size || destination.size() > size - offset) {
            return { RandomAccessIoCode::IoError, 0U };
        }
        if (!destination.empty()) {
            std::memcpy(destination.data(),
                        callback.bytes.data() + static_cast<size_t>(offset),
                        destination.size());
        }
        return { RandomAccessIoCode::Ok,
                 static_cast<uint64_t>(destination.size()) };
    }

    static void verify_result(const QuickInfoResult& result,
                              const QuickInfoOptions& options) noexcept
    {
        const QuickInfoMode mode = options.mode;
        require(result.input.requests_issued <= options.limits.max_requests);
        require(result.input.bytes_requested <= options.limits.max_total_bytes);
        require(result.input.bytes_completed <= result.input.bytes_requested);

        if (!result.ok()) {
            require(result.info.present == QuickInfoFields::None);
            require(result.header_check == QuickHeaderCheck::NotRequested);
            require(!result.info.exif_dimensions.valid());
            require(!result.info.ifd0_dimensions.valid());
            require(!result.info.header_dimensions.valid());
            require(result.info.focal_length.numerator == 0U);
            require(result.info.focal_length.denominator == 0U);
            return;
        }

        require(result.input.ok());
        const uint32_t allowed = static_cast<uint32_t>(
            mode == QuickInfoMode::HeaderOnly ? QuickInfoFields::Dimensions
                                              : options.fields);
        const uint32_t present = static_cast<uint32_t>(result.info.present);
        require((present & ~allowed) == 0U);

        const bool dimensions_present
            = has_quick_info_fields(result.info.present,
                                    QuickInfoFields::Dimensions);
        const bool focal_length_present
            = has_quick_info_fields(result.info.present,
                                    QuickInfoFields::FocalLength);
        require(dimensions_present == result.info.dimensions().valid());
        if (!focal_length_present) {
            require(result.info.focal_length.numerator == 0U);
            require(result.info.focal_length.denominator == 0U);
        } else {
            require(result.info.focal_length.numerator > 0U);
            require(result.info.focal_length.denominator > 0U);
        }
        if (has_quick_info_fields(result.info.present, QuickInfoFields::Gps)) {
            require(result.info.latitude >= -90.0
                    && result.info.latitude <= 90.0);
            require(result.info.longitude >= -180.0
                    && result.info.longitude <= 180.0);
        }
        if (has_quick_info_fields(result.info.present,
                                  QuickInfoFields::ExposureTime)) {
            require(result.info.exposure_time.numerator
                    && result.info.exposure_time.denominator);
        }
        if (has_quick_info_fields(result.info.present,
                                  QuickInfoFields::FNumber)) {
            require(result.info.f_number.numerator
                    && result.info.f_number.denominator);
        }

        const ImageDimensions dimensions = result.info.dimensions();
        if (result.info.header_dimensions.valid()) {
            require(same_dimensions(dimensions, result.info.header_dimensions));
        } else if (result.info.exif_dimensions.valid()) {
            require(same_dimensions(dimensions, result.info.exif_dimensions));
        } else if (result.info.ifd0_dimensions.valid()) {
            require(same_dimensions(dimensions, result.info.ifd0_dimensions));
        }

        if (mode == QuickInfoMode::ExifOnly) {
            require(result.header_check == QuickHeaderCheck::NotRequested);
            require(!result.info.header_dimensions.valid());
            return;
        }

        const ImageDimensions hint = result.info.exif_dimensions.valid()
                                         ? result.info.exif_dimensions
                                         : result.info.ifd0_dimensions;
        const bool header_valid    = result.info.header_dimensions.valid();
        const bool hint_valid      = hint.valid();
        switch (result.header_check) {
        case QuickHeaderCheck::NotRequested: fuzz_trap();
        case QuickHeaderCheck::Unavailable: require(!header_valid); break;
        case QuickHeaderCheck::HeaderOnly:
            require(header_valid && !hint_valid);
            break;
        case QuickHeaderCheck::Match:
            require(header_valid && hint_valid);
            require(same_dimensions(result.info.header_dimensions, hint));
            break;
        case QuickHeaderCheck::Mismatch:
            require(header_valid && hint_valid);
            require(!same_dimensions(result.info.header_dimensions, hint));
            break;
        }

        if (mode == QuickInfoMode::HeaderOnly) {
            require(result.header_check == QuickHeaderCheck::HeaderOnly);
        }
    }

    static void verify_success_parity(const QuickInfoResult& memory_result,
                                      const QuickInfoResult& callback_result,
                                      QuickInfoFields fields) noexcept
    {
        require(memory_result.format == callback_result.format);
        require(memory_result.header_check == callback_result.header_check);
        require(memory_result.info.present == callback_result.info.present);
        require(same_dimensions(memory_result.info.exif_dimensions,
                                callback_result.info.exif_dimensions));
        require(same_dimensions(memory_result.info.ifd0_dimensions,
                                callback_result.info.ifd0_dimensions));
        require(same_dimensions(memory_result.info.header_dimensions,
                                callback_result.info.header_dimensions));
        require(memory_result.info.focal_length.numerator
                == callback_result.info.focal_length.numerator);
        require(memory_result.info.focal_length.denominator
                == callback_result.info.focal_length.denominator);

        if (fields != QuickInfoFields::All) {
            return;
        }

        require(memory_result.info.orientation
                == callback_result.info.orientation);
        require(memory_result.info.focal_length_35mm
                == callback_result.info.focal_length_35mm);
        require(memory_result.info.flash == callback_result.info.flash);
        require(memory_result.info.white_balance
                == callback_result.info.white_balance);
        require(memory_result.info.iso == callback_result.info.iso);
        require(memory_result.info.exposure_time.numerator
                == callback_result.info.exposure_time.numerator);
        require(memory_result.info.exposure_time.denominator
                == callback_result.info.exposure_time.denominator);
        require(memory_result.info.f_number.numerator
                == callback_result.info.f_number.numerator);
        require(memory_result.info.f_number.denominator
                == callback_result.info.f_number.denominator);
        require(memory_result.info.make == callback_result.info.make);
        require(memory_result.info.model == callback_result.info.model);
        require(memory_result.info.lens_make == callback_result.info.lens_make);
        require(memory_result.info.lens_model
                == callback_result.info.lens_model);
        require(memory_result.info.date_time_original
                == callback_result.info.date_time_original);
        require(memory_result.info.latitude == callback_result.info.latitude);
        require(memory_result.info.longitude == callback_result.info.longitude);
    }

}  // namespace
}  // namespace openmeta

extern "C" int
LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    using namespace openmeta;

    if (size > kMaxInputBytes) {
        return 0;
    }

    const std::span<const std::byte> bytes(reinterpret_cast<const std::byte*>(
                                               data),
                                           size);
    const RandomAccessSource memory_source = make_memory_random_access_source(
        bytes);
    const RandomAccessSourceRange memory_range
        = make_random_access_source_range(memory_source);
    FuzzCallback callback { bytes };
    const RandomAccessSource callback_source
        = make_callback_random_access_source(bytes.size(), &callback,
                                             fuzz_read_at);
    const RandomAccessSourceRange callback_range
        = make_random_access_source_range(callback_source);
    std::array<std::byte, kMaxInputBytes> payload;
    std::array<std::byte, kMaxInputBytes> compressed;
    const QuickInfoScratch scratch { {}, payload, compressed };

    struct FuzzPass final {
        QuickInfoMode mode;
        QuickInfoFields fields;
    };
    constexpr FuzzPass passes[] = {
        { QuickInfoMode::ExifOnly, kSelectedFields },
        { QuickInfoMode::CheckHeader, kSelectedFields },
        { QuickInfoMode::HeaderOnly, kSelectedFields },
        { QuickInfoMode::CheckHeader, QuickInfoFields::All },
    };
    for (const FuzzPass& pass : passes) {
        QuickInfoOptions options;
        options.fields                       = pass.fields;
        options.mode                         = pass.mode;
        options.limits.max_requests          = 256U;
        options.limits.max_total_bytes       = 1024U * 1024U;
        options.limits.max_single_read_bytes = kMaxInputBytes;

        const QuickInfoResult memory_result
            = read_image_quick_info(memory_range, options, scratch);
        const QuickInfoResult callback_result
            = read_image_quick_info(callback_range, options, scratch);
        verify_result(memory_result, options);
        verify_result(callback_result, options);
        const bool differs_by_io_limit
            = memory_result.status == QuickInfoStatus::LimitExceeded
              || memory_result.status == QuickInfoStatus::ScratchTooSmall
              || callback_result.status == QuickInfoStatus::LimitExceeded
              || callback_result.status == QuickInfoStatus::ScratchTooSmall;
        if (!differs_by_io_limit) {
            require(memory_result.status == callback_result.status);
        }
        if (memory_result.ok() && callback_result.ok()) {
            verify_success_parity(memory_result, callback_result, pass.fields);
        }
    }
    return 0;
}
