// SPDX-License-Identifier: Apache-2.0

#include "image_quick_info_internal.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

namespace openmeta::quick_internal {
namespace {

    constexpr uint64_t kMaxIfdEntries = 4096U;

    constexpr uint32_t kSeenWidth        = 1U << 0U;
    constexpr uint32_t kSeenHeight       = 1U << 1U;
    constexpr uint32_t kSeenOrientation  = 1U << 2U;
    constexpr uint32_t kSeenMake         = 1U << 3U;
    constexpr uint32_t kSeenModel        = 1U << 4U;
    constexpr uint32_t kSeenExifPointer  = 1U << 5U;
    constexpr uint32_t kSeenGpsPointer   = 1U << 6U;
    constexpr uint32_t kSeenLensMake     = 1U << 7U;
    constexpr uint32_t kSeenLensModel    = 1U << 8U;
    constexpr uint32_t kSeenFocal        = 1U << 9U;
    constexpr uint32_t kSeenFocal35      = 1U << 10U;
    constexpr uint32_t kSeenExposure     = 1U << 11U;
    constexpr uint32_t kSeenFNumber      = 1U << 12U;
    constexpr uint32_t kSeenIsoStandard  = 1U << 13U;
    constexpr uint32_t kSeenFlash        = 1U << 14U;
    constexpr uint32_t kSeenWhiteBalance = 1U << 15U;
    constexpr uint32_t kSeenDateTime     = 1U << 16U;
    constexpr uint32_t kSeenLatitudeRef  = 1U << 17U;
    constexpr uint32_t kSeenLatitude     = 1U << 18U;
    constexpr uint32_t kSeenLongitudeRef = 1U << 19U;
    constexpr uint32_t kSeenLongitude    = 1U << 20U;
    constexpr uint32_t kSeenIsoFallback  = 1U << 21U;

    constexpr QuickInfoFields kExifFields
        = QuickInfoFields::Dimensions | QuickInfoFields::LensMake
          | QuickInfoFields::LensModel | QuickInfoFields::FocalLength
          | QuickInfoFields::FocalLength35mm | QuickInfoFields::ExposureTime
          | QuickInfoFields::FNumber | QuickInfoFields::Iso
          | QuickInfoFields::Flash | QuickInfoFields::WhiteBalance
          | QuickInfoFields::DateTimeOriginal;

    constexpr QuickInfoFields kIfd0Fields = QuickInfoFields::Dimensions
                                            | QuickInfoFields::Orientation
                                            | QuickInfoFields::Make
                                            | QuickInfoFields::Model;

    struct TiffEntry final {
        std::span<const std::byte> bytes;
        uint16_t tag              = 0U;
        uint16_t type             = 0U;
        uint64_t count            = 0U;
        uint64_t value_or_offset  = 0U;
        size_t value_field_offset = 0U;
        uint64_t inline_capacity  = 0U;
        bool little_endian        = false;
    };

    struct DirectoryState final {
        uint32_t seen            = 0U;
        uint32_t width           = 0U;
        uint32_t height          = 0U;
        bool have_width          = false;
        bool have_height         = false;
        uint64_t exif_ifd_offset = 0U;
        uint64_t gps_ifd_offset  = 0U;
        uint32_t standard_iso    = 0U;
        uint32_t fallback_iso    = 0U;
        bool have_standard_iso   = false;
        bool have_fallback_iso   = false;
        std::array<char, 2U> latitude_ref {};
        std::array<char, 2U> longitude_ref {};
        size_t latitude_ref_size  = 0U;
        size_t longitude_ref_size = 0U;
        std::array<uint32_t, 3U> latitude_numerators {};
        std::array<uint32_t, 3U> latitude_denominators {};
        std::array<uint32_t, 3U> longitude_numerators {};
        std::array<uint32_t, 3U> longitude_denominators {};
        bool have_latitude_ref  = false;
        bool have_longitude_ref = false;
        bool have_latitude      = false;
        bool have_longitude     = false;
    };

    static bool requested_any(QuickInfoFields fields,
                              QuickInfoFields candidates) noexcept
    {
        return static_cast<uint32_t>(fields & candidates) != 0U;
    }


    static uint8_t byte_value(std::byte value) noexcept
    {
        return static_cast<uint8_t>(value);
    }


    static uint64_t read_unsigned(std::span<const std::byte> bytes,
                                  size_t offset, size_t count,
                                  bool little_endian) noexcept
    {
        uint64_t value = 0U;
        for (size_t index = 0U; index < count; ++index) {
            const uint64_t current = byte_value(bytes[offset + index]);
            if (little_endian) {
                value |= current << static_cast<uint32_t>(index * 8U);
            } else {
                value = (value << 8U) | current;
            }
        }
        return value;
    }


    static bool add_u64(uint64_t a, uint64_t b, uint64_t* result) noexcept
    {
        if (b > std::numeric_limits<uint64_t>::max() - a) {
            return false;
        }
        *result = a + b;
        return true;
    }


    static bool multiply_u64(uint64_t a, uint64_t b, uint64_t* result) noexcept
    {
        if (a != 0U && b > std::numeric_limits<uint64_t>::max() / a) {
            return false;
        }
        *result = a * b;
        return true;
    }


    static bool read_value_bytes(Reader& reader, const TiffEntry& entry,
                                 uint64_t value_size,
                                 std::span<const std::byte>* value) noexcept
    {
        if (value_size <= entry.inline_capacity) {
            if (entry.value_field_offset > entry.bytes.size()
                || value_size > static_cast<uint64_t>(
                       entry.bytes.size() - entry.value_field_offset)) {
                return reader.fail(QuickInfoStatus::Malformed);
            }
            *value = entry.bytes.subspan(entry.value_field_offset,
                                         static_cast<size_t>(value_size));
            return true;
        }
        if (entry.value_or_offset > reader.source.size
            || value_size > reader.source.size - entry.value_or_offset) {
            return reader.fail(QuickInfoStatus::Malformed);
        }
        if (value_size > 1024U) {
            return reader.fail(QuickInfoStatus::LimitExceeded);
        }
        const std::span<const std::byte> read
            = reader.read(entry.value_or_offset,
                          static_cast<size_t>(value_size));
        if (read.size() != value_size) {
            if (reader.status == QuickInfoStatus::Ok) {
                return reader.fail(QuickInfoStatus::Malformed);
            }
            return false;
        }
        *value = read;
        return true;
    }


    static bool read_scalar(Reader& reader, const TiffEntry& entry,
                            bool directory_pointer, uint64_t* value) noexcept
    {
        if (entry.count != 1U) {
            return false;
        }
        size_t width = 0U;
        switch (entry.type) {
        case 3U: width = 2U; break;
        case 4U: width = 4U; break;
        case 13U:
            if (!directory_pointer) {
                return false;
            }
            width = 4U;
            break;
        case 16U: width = 8U; break;
        case 18U:
            if (!directory_pointer) {
                return false;
            }
            width = 8U;
            break;
        default: return false;
        }
        std::span<const std::byte> bytes;
        if (!read_value_bytes(reader, entry, static_cast<uint64_t>(width),
                              &bytes)) {
            return false;
        }
        *value = read_unsigned(bytes, 0U, width, entry.little_endian);
        return true;
    }


    static bool read_nonnegative_scalar(Reader& reader, const TiffEntry& entry,
                                        uint64_t* value) noexcept
    {
        if (entry.type != 9U) {
            return read_scalar(reader, entry, false, value);
        }
        if (entry.count != 1U) {
            return false;
        }
        std::span<const std::byte> bytes;
        if (!read_value_bytes(reader, entry, 4U, &bytes)) {
            return false;
        }
        const uint32_t bits = static_cast<uint32_t>(
            read_unsigned(bytes, 0U, 4U, entry.little_endian));
        if (bits > static_cast<uint32_t>(INT32_MAX)) {
            return false;
        }
        *value = bits;
        return true;
    }


    static bool read_rational(Reader& reader, const TiffEntry& entry,
                              bool allow_signed,
                              QuickRational* rational) noexcept
    {
        if ((entry.type != 5U && !(allow_signed && entry.type == 10U))
            || entry.count != 1U) {
            return false;
        }
        std::span<const std::byte> bytes;
        if (!read_value_bytes(reader, entry, 8U, &bytes)) {
            return false;
        }
        uint32_t numerator = static_cast<uint32_t>(
            read_unsigned(bytes, 0U, 4U, entry.little_endian));
        uint32_t denominator = static_cast<uint32_t>(
            read_unsigned(bytes, 4U, 4U, entry.little_endian));
        if (entry.type == 10U) {
            const int64_t signed_numerator
                = numerator <= static_cast<uint32_t>(INT32_MAX)
                      ? static_cast<int64_t>(numerator)
                      : static_cast<int64_t>(numerator) - 0x100000000LL;
            const int64_t signed_denominator
                = denominator <= static_cast<uint32_t>(INT32_MAX)
                      ? static_cast<int64_t>(denominator)
                      : static_cast<int64_t>(denominator) - 0x100000000LL;
            if (signed_numerator <= 0 || signed_denominator <= 0) {
                return false;
            }
            numerator   = static_cast<uint32_t>(signed_numerator);
            denominator = static_cast<uint32_t>(signed_denominator);
        } else if (numerator == 0U || denominator == 0U) {
            return false;
        }
        rational->numerator   = numerator;
        rational->denominator = denominator;
        return true;
    }


    static bool
    read_rational_triplet(Reader& reader, const TiffEntry& entry,
                          std::array<uint32_t, 3U>* numerators,
                          std::array<uint32_t, 3U>* denominators) noexcept
    {
        if ((entry.type != 5U && entry.type != 10U) || entry.count != 3U) {
            return false;
        }
        std::span<const std::byte> bytes;
        if (!read_value_bytes(reader, entry, 24U, &bytes)) {
            return false;
        }
        for (size_t index = 0U; index < 3U; ++index) {
            const size_t offset  = index * 8U;
            (*numerators)[index] = static_cast<uint32_t>(
                read_unsigned(bytes, offset, 4U, entry.little_endian));
            (*denominators)[index] = static_cast<uint32_t>(
                read_unsigned(bytes, offset + 4U, 4U, entry.little_endian));
            // Some cameras encode GPS magnitudes as SRATIONAL. The reference
            // supplies the hemisphere, so a negative component is ambiguous.
            if ((*denominators)[index] == 0U
                || (entry.type == 10U
                    && ((*numerators)[index] > static_cast<uint32_t>(INT32_MAX)
                        || (*denominators)[index]
                               > static_cast<uint32_t>(INT32_MAX)))) {
                return false;
            }
        }
        return true;
    }


    static bool read_ascii(Reader& reader, const TiffEntry& entry,
                           char* destination, size_t destination_size,
                           size_t* text_size) noexcept
    {
        if (entry.type != 2U || entry.count == 0U || destination_size == 0U
            || destination_size > 128U) {
            return false;
        }
        if (entry.count > entry.inline_capacity
            && (entry.value_or_offset > reader.source.size
                || entry.count > reader.source.size - entry.value_or_offset)) {
            return reader.fail(QuickInfoStatus::Malformed);
        }

        const uint64_t read_size
            = entry.count < static_cast<uint64_t>(destination_size)
                  ? entry.count
                  : static_cast<uint64_t>(destination_size);
        std::span<const std::byte> bytes;
        if (entry.count <= entry.inline_capacity) {
            if (entry.value_field_offset > entry.bytes.size()
                || entry.count > static_cast<uint64_t>(
                       entry.bytes.size() - entry.value_field_offset)) {
                return reader.fail(QuickInfoStatus::Malformed);
            }
            bytes = entry.bytes.subspan(entry.value_field_offset,
                                        static_cast<size_t>(entry.count));
        } else {
            const std::span<const std::byte> read
                = reader.read(entry.value_or_offset,
                              static_cast<size_t>(read_size));
            if (read.size() != read_size) {
                if (reader.status == QuickInfoStatus::Ok) {
                    return reader.fail(QuickInfoStatus::Malformed);
                }
                return false;
            }
            bytes = read;
        }

        size_t length = bytes.size();
        for (size_t index = 0U; index < bytes.size(); ++index) {
            if (bytes[index] == std::byte { 0U }) {
                length = index;
                break;
            }
        }
        if (length == 0U || length >= destination_size) {
            return false;
        }
        for (size_t index = 0U; index < length; ++index) {
            destination[index] = static_cast<char>(byte_value(bytes[index]));
        }
        destination[length] = '\0';
        *text_size          = length;
        return true;
    }


    static uint32_t selected_marker(QuickIfd directory, uint16_t tag,
                                    QuickInfoFields fields, bool wants_exif,
                                    bool wants_gps) noexcept
    {
        if (directory == QuickIfd::Ifd0) {
            switch (tag) {
            case 0x0100U:
                return has_quick_info_fields(fields,
                                             QuickInfoFields::Dimensions)
                           ? kSeenWidth
                           : 0U;
            case 0x0101U:
                return has_quick_info_fields(fields,
                                             QuickInfoFields::Dimensions)
                           ? kSeenHeight
                           : 0U;
            case 0x0112U:
                return has_quick_info_fields(fields,
                                             QuickInfoFields::Orientation)
                           ? kSeenOrientation
                           : 0U;
            case 0x010FU:
                return has_quick_info_fields(fields, QuickInfoFields::Make)
                           ? kSeenMake
                           : 0U;
            case 0x0110U:
                return has_quick_info_fields(fields, QuickInfoFields::Model)
                           ? kSeenModel
                           : 0U;
            case 0x8769U: return wants_exif ? kSeenExifPointer : 0U;
            case 0x8825U: return wants_gps ? kSeenGpsPointer : 0U;
            default: return 0U;
            }
        }
        if (directory == QuickIfd::Exif) {
            switch (tag) {
            case 0xA002U:
                return has_quick_info_fields(fields,
                                             QuickInfoFields::Dimensions)
                           ? kSeenWidth
                           : 0U;
            case 0xA003U:
                return has_quick_info_fields(fields,
                                             QuickInfoFields::Dimensions)
                           ? kSeenHeight
                           : 0U;
            case 0xA433U:
                return has_quick_info_fields(fields, QuickInfoFields::LensMake)
                           ? kSeenLensMake
                           : 0U;
            case 0xA434U:
                return has_quick_info_fields(fields, QuickInfoFields::LensModel)
                           ? kSeenLensModel
                           : 0U;
            case 0x920AU:
                return has_quick_info_fields(fields,
                                             QuickInfoFields::FocalLength)
                           ? kSeenFocal
                           : 0U;
            case 0xA405U:
                return has_quick_info_fields(fields,
                                             QuickInfoFields::FocalLength35mm)
                           ? kSeenFocal35
                           : 0U;
            case 0x829AU:
                return has_quick_info_fields(fields,
                                             QuickInfoFields::ExposureTime)
                           ? kSeenExposure
                           : 0U;
            case 0x829DU:
                return has_quick_info_fields(fields, QuickInfoFields::FNumber)
                           ? kSeenFNumber
                           : 0U;
            case 0x8827U:
                return has_quick_info_fields(fields, QuickInfoFields::Iso)
                           ? kSeenIsoStandard
                           : 0U;
            case 0x8833U:
                return has_quick_info_fields(fields, QuickInfoFields::Iso)
                           ? kSeenIsoFallback
                           : 0U;
            case 0x9209U:
                return has_quick_info_fields(fields, QuickInfoFields::Flash)
                           ? kSeenFlash
                           : 0U;
            case 0xA403U:
                return has_quick_info_fields(fields,
                                             QuickInfoFields::WhiteBalance)
                           ? kSeenWhiteBalance
                           : 0U;
            case 0x9003U:
                return has_quick_info_fields(fields,
                                             QuickInfoFields::DateTimeOriginal)
                           ? kSeenDateTime
                           : 0U;
            default: return 0U;
            }
        }
        if (directory == QuickIfd::Gps && wants_gps) {
            switch (tag) {
            case 0x0001U: return kSeenLatitudeRef;
            case 0x0002U: return kSeenLatitude;
            case 0x0003U: return kSeenLongitudeRef;
            case 0x0004U: return kSeenLongitude;
            default: return 0U;
            }
        }
        return 0U;
    }


    static bool read_ifd_pointer(Reader& reader, const TiffEntry& entry,
                                 bool big_tiff, uint64_t* offset) noexcept
    {
        const bool allowed_type
            = entry.type == 4U || entry.type == 13U
              || (big_tiff && (entry.type == 16U || entry.type == 18U));
        if (!allowed_type || entry.count != 1U) {
            return false;
        }
        return read_scalar(reader, entry, true, offset);
    }


    static bool coordinate_value(const std::array<uint32_t, 3U>& numerators,
                                 const std::array<uint32_t, 3U>& denominators,
                                 char direction, bool latitude,
                                 double* result) noexcept
    {
        const double degrees = static_cast<double>(numerators[0U])
                               / static_cast<double>(denominators[0U]);
        const double minutes = static_cast<double>(numerators[1U])
                               / static_cast<double>(denominators[1U]);
        const double seconds = static_cast<double>(numerators[2U])
                               / static_cast<double>(denominators[2U]);
        if (minutes >= 60.0 || seconds >= 60.0) {
            return false;
        }
        double value = degrees + minutes / 60.0 + seconds / 3600.0;
        if (value > (latitude ? 90.0 : 180.0)) {
            return false;
        }
        if ((latitude && direction == 'S') || (!latitude && direction == 'W')) {
            value = -value;
        }
        *result = value;
        return true;
    }


    static bool process_entry(Reader& reader, const TiffEntry& entry,
                              bool big_tiff, QuickIfd directory,
                              ImageQuickInfo* info,
                              DirectoryState* state) noexcept
    {
        if (directory == QuickIfd::Ifd0
            && (entry.tag == 0x8769U || entry.tag == 0x8825U)) {
            uint64_t pointer = 0U;
            if (!read_ifd_pointer(reader, entry, big_tiff, &pointer)) {
                if (reader.status != QuickInfoStatus::Ok) {
                    return false;
                }
                return reader.fail(QuickInfoStatus::Malformed);
            }
            if (pointer != 0U && pointer < (big_tiff ? 16U : 8U)) {
                return reader.fail(QuickInfoStatus::Malformed);
            }
            if (entry.tag == 0x8769U) {
                state->exif_ifd_offset = pointer;
            } else {
                state->gps_ifd_offset = pointer;
            }
            return true;
        }

        if (directory == QuickIfd::Gps) {
            if (entry.tag == 0x0001U || entry.tag == 0x0003U) {
                std::array<char, 2U> reference {};
                size_t reference_size = 0U;
                if (read_ascii(reader, entry, reference.data(),
                               reference.size(), &reference_size)) {
                    if (entry.tag == 0x0001U) {
                        state->latitude_ref      = reference;
                        state->latitude_ref_size = reference_size;
                        state->have_latitude_ref = true;
                    } else {
                        state->longitude_ref      = reference;
                        state->longitude_ref_size = reference_size;
                        state->have_longitude_ref = true;
                    }
                }
            } else {
                std::array<uint32_t, 3U> numerators {};
                std::array<uint32_t, 3U> denominators {};
                if (read_rational_triplet(reader, entry, &numerators,
                                          &denominators)) {
                    if (entry.tag == 0x0002U) {
                        state->latitude_numerators   = numerators;
                        state->latitude_denominators = denominators;
                        state->have_latitude         = true;
                    } else {
                        state->longitude_numerators   = numerators;
                        state->longitude_denominators = denominators;
                        state->have_longitude         = true;
                    }
                }
            }
            return reader.status == QuickInfoStatus::Ok;
        }

        if ((directory == QuickIfd::Ifd0
             && (entry.tag == 0x0100U || entry.tag == 0x0101U))
            || (directory == QuickIfd::Exif
                && (entry.tag == 0xA002U || entry.tag == 0xA003U))) {
            uint64_t dimension = 0U;
            if (read_nonnegative_scalar(reader, entry, &dimension)
                && dimension != 0U && dimension <= UINT32_MAX) {
                if (entry.tag == 0x0100U || entry.tag == 0xA002U) {
                    state->width      = static_cast<uint32_t>(dimension);
                    state->have_width = true;
                } else {
                    state->height      = static_cast<uint32_t>(dimension);
                    state->have_height = true;
                }
            }
            return reader.status == QuickInfoStatus::Ok;
        }

        if (directory == QuickIfd::Ifd0 && entry.tag == 0x0112U) {
            uint64_t value = 0U;
            if (read_nonnegative_scalar(reader, entry, &value) && value >= 1U
                && value <= 8U) {
                info->orientation = static_cast<uint16_t>(value);
                info->present = info->present | QuickInfoFields::Orientation;
            }
            return reader.status == QuickInfoStatus::Ok;
        }

        if (directory == QuickIfd::Ifd0 && entry.tag == 0x010FU) {
            size_t text_size = 0U;
            if (read_ascii(reader, entry, info->make.data(), info->make.size(),
                           &text_size)) {
                info->present = info->present | QuickInfoFields::Make;
            }
            return reader.status == QuickInfoStatus::Ok;
        }
        if (directory == QuickIfd::Ifd0 && entry.tag == 0x0110U) {
            size_t text_size = 0U;
            if (read_ascii(reader, entry, info->model.data(),
                           info->model.size(), &text_size)) {
                info->present = info->present | QuickInfoFields::Model;
            }
            return reader.status == QuickInfoStatus::Ok;
        }

        if (directory == QuickIfd::Exif
            && (entry.tag == 0x920AU || entry.tag == 0x829AU
                || entry.tag == 0x829DU)) {
            QuickRational rational;
            if (read_rational(reader, entry, entry.tag != 0x920AU, &rational)) {
                if (entry.tag == 0x920AU) {
                    info->focal_length = rational;
                    info->present      = info->present
                                    | QuickInfoFields::FocalLength;
                } else if (entry.tag == 0x829AU) {
                    info->exposure_time = rational;
                    info->present       = info->present
                                    | QuickInfoFields::ExposureTime;
                } else {
                    info->f_number = rational;
                    info->present  = info->present | QuickInfoFields::FNumber;
                }
            }
            return reader.status == QuickInfoStatus::Ok;
        }

        if (directory == QuickIfd::Exif
            && (entry.tag == 0xA433U || entry.tag == 0xA434U
                || entry.tag == 0x9003U)) {
            size_t text_size = 0U;
            if (entry.tag == 0xA433U) {
                if (read_ascii(reader, entry, info->lens_make.data(),
                               info->lens_make.size(), &text_size)) {
                    info->present = info->present | QuickInfoFields::LensMake;
                }
            } else if (entry.tag == 0xA434U) {
                if (read_ascii(reader, entry, info->lens_model.data(),
                               info->lens_model.size(), &text_size)) {
                    info->present = info->present | QuickInfoFields::LensModel;
                }
            } else if (read_ascii(reader, entry,
                                  info->date_time_original.data(),
                                  info->date_time_original.size(),
                                  &text_size)) {
                info->present = info->present
                                | QuickInfoFields::DateTimeOriginal;
            }
            return reader.status == QuickInfoStatus::Ok;
        }

        if (directory == QuickIfd::Exif
            && (entry.tag == 0xA405U || entry.tag == 0x8827U
                || entry.tag == 0x8833U || entry.tag == 0x9209U
                || entry.tag == 0xA403U)) {
            uint64_t value  = 0U;
            bool have_value = false;
            if (entry.tag == 0xA405U && entry.type == 5U) {
                QuickRational rational;
                if (read_rational(reader, entry, false, &rational)
                    && rational.numerator % rational.denominator == 0U) {
                    value      = rational.numerator / rational.denominator;
                    have_value = true;
                }
            } else {
                have_value = read_scalar(reader, entry, false, &value);
            }
            if (have_value) {
                if (entry.tag == 0xA405U && value != 0U
                    && value <= UINT16_MAX) {
                    info->focal_length_35mm = static_cast<uint16_t>(value);
                    info->present           = info->present
                                    | QuickInfoFields::FocalLength35mm;
                } else if (entry.tag == 0x9209U && value <= UINT16_MAX) {
                    info->flash   = static_cast<uint16_t>(value);
                    info->present = info->present | QuickInfoFields::Flash;
                } else if (entry.tag == 0xA403U && value <= 1U) {
                    info->white_balance = static_cast<uint16_t>(value);
                    info->present       = info->present
                                    | QuickInfoFields::WhiteBalance;
                } else if (entry.tag == 0x8827U && value <= UINT32_MAX) {
                    state->standard_iso      = static_cast<uint32_t>(value);
                    state->have_standard_iso = value != 0U;
                } else if (entry.tag == 0x8833U && value <= UINT32_MAX
                           && value != 0U) {
                    state->fallback_iso      = static_cast<uint32_t>(value);
                    state->have_fallback_iso = true;
                }
            }
            return reader.status == QuickInfoStatus::Ok;
        }
        return reader.status == QuickInfoStatus::Ok;
    }


    static bool parse_directory(Reader& reader, bool little_endian,
                                bool big_tiff, uint64_t offset,
                                QuickIfd directory, QuickInfoFields fields,
                                bool wants_exif, bool wants_gps,
                                ImageQuickInfo* info,
                                DirectoryState* state) noexcept
    {
        if (offset == 0U) {
            return true;
        }
        const uint64_t header_size = big_tiff ? 16U : 8U;
        if (offset < header_size) {
            return reader.fail(QuickInfoStatus::Malformed);
        }

        const uint64_t count_size   = big_tiff ? 8U : 2U;
        const uint64_t entry_size   = big_tiff ? 20U : 12U;
        const uint64_t pointer_size = big_tiff ? 8U : 4U;
        const std::span<const std::byte> count_bytes
            = reader.read(offset, static_cast<size_t>(count_size));
        if (count_bytes.size() != count_size) {
            if (reader.status == QuickInfoStatus::Ok) {
                return reader.fail(QuickInfoStatus::Malformed);
            }
            return false;
        }
        const uint64_t entry_count
            = big_tiff ? read_unsigned(count_bytes, 0U, 8U, little_endian)
                       : read_unsigned(count_bytes, 0U, 2U, little_endian);

        uint64_t entries_offset = 0U;
        uint64_t table_size     = 0U;
        uint64_t next_offset    = 0U;
        uint64_t directory_end  = 0U;
        if (!add_u64(offset, count_size, &entries_offset)
            || !multiply_u64(entry_count, entry_size, &table_size)
            || !add_u64(entries_offset, table_size, &next_offset)
            || !add_u64(next_offset, pointer_size, &directory_end)) {
            return reader.fail(QuickInfoStatus::Malformed);
        }
        if (directory_end > reader.source.size) {
            return reader.fail(QuickInfoStatus::Malformed);
        }
        if (entry_count > kMaxIfdEntries) {
            return reader.fail(QuickInfoStatus::LimitExceeded);
        }

        for (uint64_t index = 0U; index < entry_count; ++index) {
            const uint64_t entry_offset = entries_offset + index * entry_size;
            TiffEntry entry;
            entry.bytes = reader.read(entry_offset,
                                      static_cast<size_t>(entry_size));
            if (entry.bytes.size() != entry_size) {
                if (reader.status == QuickInfoStatus::Ok) {
                    return reader.fail(QuickInfoStatus::Malformed);
                }
                return false;
            }
            entry.tag = static_cast<uint16_t>(
                read_unsigned(entry.bytes, 0U, 2U, little_endian));
            const uint32_t marker = selected_marker(directory, entry.tag,
                                                    fields, wants_exif,
                                                    wants_gps);
            if (marker == 0U) {
                continue;
            }
            if ((state->seen & marker) != 0U) {
                return reader.fail(QuickInfoStatus::Ambiguous);
            }
            state->seen |= marker;

            entry.type = static_cast<uint16_t>(
                read_unsigned(entry.bytes, 2U, 2U, little_endian));
            entry.count
                = big_tiff ? read_unsigned(entry.bytes, 4U, 8U, little_endian)
                           : read_unsigned(entry.bytes, 4U, 4U, little_endian);
            entry.value_field_offset = big_tiff ? 12U : 8U;
            entry.value_or_offset
                = big_tiff ? read_unsigned(entry.bytes, 12U, 8U, little_endian)
                           : read_unsigned(entry.bytes, 8U, 4U, little_endian);
            entry.inline_capacity = big_tiff ? 8U : 4U;
            entry.little_endian   = little_endian;
            if (!process_entry(reader, entry, big_tiff, directory, info,
                               state)) {
                return false;
            }
        }

        if (directory == QuickIfd::Ifd0 && state->have_width
            && state->have_height) {
            info->ifd0_dimensions = ImageDimensions { state->width,
                                                      state->height };
        } else if (directory == QuickIfd::Exif) {
            if (state->have_width && state->have_height) {
                info->exif_dimensions = ImageDimensions { state->width,
                                                          state->height };
            }
            if (state->have_standard_iso && state->standard_iso != UINT16_MAX) {
                info->iso     = state->standard_iso;
                info->present = info->present | QuickInfoFields::Iso;
            } else if (state->have_fallback_iso) {
                info->iso     = state->fallback_iso;
                info->present = info->present | QuickInfoFields::Iso;
            }
        } else if (directory == QuickIfd::Gps) {
            double latitude  = 0.0;
            double longitude = 0.0;
            const bool valid_latitude
                = state->have_latitude_ref && state->latitude_ref_size == 1U
                  && state->have_latitude
                  && (state->latitude_ref[0U] == 'N'
                      || state->latitude_ref[0U] == 'S')
                  && coordinate_value(state->latitude_numerators,
                                      state->latitude_denominators,
                                      state->latitude_ref[0U], true, &latitude);
            const bool valid_longitude
                = state->have_longitude_ref && state->longitude_ref_size == 1U
                  && state->have_longitude
                  && (state->longitude_ref[0U] == 'E'
                      || state->longitude_ref[0U] == 'W')
                  && coordinate_value(state->longitude_numerators,
                                      state->longitude_denominators,
                                      state->longitude_ref[0U], false,
                                      &longitude);
            if (valid_latitude && valid_longitude) {
                info->latitude  = latitude;
                info->longitude = longitude;
                info->present   = info->present | QuickInfoFields::Gps;
            }
        }
        return true;
    }

}  // namespace

bool
read_quick_exif(Reader& reader, QuickInfoFields fields, QuickIfd root,
                ImageQuickInfo& info) noexcept
{
    if (reader.status != QuickInfoStatus::Ok) {
        return false;
    }
    if (root != QuickIfd::Ifd0 && root != QuickIfd::Exif
        && root != QuickIfd::Gps) {
        return reader.fail(QuickInfoStatus::InvalidArgument);
    }

    const bool wants_ifd0 = root == QuickIfd::Ifd0
                            && requested_any(fields, kIfd0Fields);
    const bool wants_exif = requested_any(fields, kExifFields);
    const bool wants_gps  = has_quick_info_fields(fields, QuickInfoFields::Gps);
    if (root == QuickIfd::Gps && !wants_gps) {
        return true;
    }
    if (root == QuickIfd::Exif && !wants_exif) {
        return true;
    }
    if (root == QuickIfd::Ifd0 && !wants_ifd0 && !wants_exif && !wants_gps) {
        return true;
    }

    if (reader.source.size < 8U) {
        return reader.fail(QuickInfoStatus::Malformed);
    }
    const std::span<const std::byte> basic_header = reader.read(0U, 8U);
    if (basic_header.size() != 8U) {
        if (reader.status == QuickInfoStatus::Ok) {
            return reader.fail(QuickInfoStatus::Malformed);
        }
        return false;
    }

    bool little_endian = false;
    if (basic_header[0U] == std::byte { 0x49U }
        && basic_header[1U] == std::byte { 0x49U }) {
        little_endian = true;
    } else if (basic_header[0U] != std::byte { 0x4DU }
               || basic_header[1U] != std::byte { 0x4DU }) {
        return reader.fail(QuickInfoStatus::Unsupported);
    }

    const uint16_t version = static_cast<uint16_t>(
        read_unsigned(basic_header, 2U, 2U, little_endian));
    const bool big_tiff = version == 43U;
    if (!big_tiff && version != 42U && version != 0x0055U && version != 0x4F52U
        && version != 0x5352U) {
        return reader.fail(QuickInfoStatus::Unsupported);
    }

    uint64_t first_ifd = 0U;
    if (big_tiff) {
        if (reader.source.size < 16U) {
            return reader.fail(QuickInfoStatus::Malformed);
        }
        const std::span<const std::byte> header = reader.read(0U, 16U);
        if (header.size() != 16U) {
            if (reader.status == QuickInfoStatus::Ok) {
                return reader.fail(QuickInfoStatus::Malformed);
            }
            return false;
        }
        const uint16_t offset_size = static_cast<uint16_t>(
            read_unsigned(header, 4U, 2U, little_endian));
        const uint16_t reserved = static_cast<uint16_t>(
            read_unsigned(header, 6U, 2U, little_endian));
        if (offset_size != 8U || reserved != 0U) {
            return reader.fail(QuickInfoStatus::Malformed);
        }
        first_ifd = read_unsigned(header, 8U, 8U, little_endian);
    } else {
        first_ifd = read_unsigned(basic_header, 4U, 4U, little_endian);
    }
    if (first_ifd != 0U && first_ifd >= reader.source.size) {
        return reader.fail(QuickInfoStatus::Malformed);
    }

    if (root == QuickIfd::Ifd0) {
        DirectoryState ifd0_state;
        if (!parse_directory(reader, little_endian, big_tiff, first_ifd,
                             QuickIfd::Ifd0, fields, wants_exif, wants_gps,
                             &info, &ifd0_state)) {
            return false;
        }
        const uint64_t exif_offset = wants_exif ? ifd0_state.exif_ifd_offset
                                                : 0U;
        const uint64_t gps_offset  = wants_gps ? ifd0_state.gps_ifd_offset : 0U;
        if ((exif_offset != 0U && exif_offset == first_ifd)
            || (gps_offset != 0U && gps_offset == first_ifd)
            || (exif_offset != 0U && exif_offset == gps_offset)) {
            return reader.fail(QuickInfoStatus::Malformed);
        }
        if (exif_offset != 0U) {
            DirectoryState exif_state;
            if (!parse_directory(reader, little_endian, big_tiff, exif_offset,
                                 QuickIfd::Exif, fields, false, false, &info,
                                 &exif_state)) {
                return false;
            }
        }
        if (gps_offset != 0U) {
            DirectoryState gps_state;
            if (!parse_directory(reader, little_endian, big_tiff, gps_offset,
                                 QuickIfd::Gps, fields, false, true, &info,
                                 &gps_state)) {
                return false;
            }
        }
        return true;
    }

    DirectoryState direct_state;
    return parse_directory(reader, little_endian, big_tiff, first_ifd, root,
                           fields, false, root == QuickIfd::Gps, &info,
                           &direct_state);
}

}  // namespace openmeta::quick_internal
