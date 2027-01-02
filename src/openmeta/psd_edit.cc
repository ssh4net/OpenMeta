// SPDX-License-Identifier: Apache-2.0

#include "psd_edit_internal.h"

#include "openmeta/container_scan.h"
#include "photoshop_irb_internal.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <limits>

namespace openmeta::psd_edit_internal {
namespace {

    constexpr uint16_t kPsdExifAlternateResourceId = 0x0423U;
    constexpr uint16_t kPsdIptcDigestResourceId    = 0x0425U;
    constexpr uint16_t kPsdIccUntaggedResourceId   = 0x0411U;
    constexpr uint64_t kPsdHeaderSize              = 26U;
    constexpr uint64_t kPsdSectionPrefixSize       = 4U;
    constexpr std::array<uint16_t, 4U> kCanonicalResourceIds { 0x0422U, 0x0424U,
                                                               0x0404U,
                                                               0x040FU };
    constexpr uint64_t kMaximumPsdResources = 1ULL << 16U;

    struct PsdDocument final {
        uint64_t resource_length_offset = 0U;
        uint64_t resource_offset        = 0U;
        uint64_t resource_end           = 0U;
        uint16_t channels               = 0U;
        uint16_t depth                  = 0U;
        uint16_t color_mode             = 0U;
        uint32_t color_mode_data_size   = 0U;
        uint32_t width                  = 0U;
        uint32_t height                 = 0U;
    };

    struct ResourceRecord final {
        uint64_t start       = 0U;
        uint64_t end         = 0U;
        uint64_t name_offset = 0U;
        uint64_t name_size   = 0U;
        uint64_t data_offset = 0U;
        uint32_t data_size   = 0U;
        uint16_t id          = 0U;
    };

    struct ResourceSlot final {
        bool found           = false;
        uint64_t name_offset = 0U;
        uint64_t name_size   = 0U;
    };

    static void set_message(std::string* message, const char* value) noexcept
    {
        if (message) {
            *message = value;
        }
    }


    static uint8_t byte_at(std::span<const std::byte> bytes,
                           uint64_t offset) noexcept
    {
        return std::to_integer<uint8_t>(bytes[static_cast<size_t>(offset)]);
    }


    static bool has_range(uint64_t offset, uint64_t size,
                          uint64_t limit) noexcept
    {
        return offset <= limit && size <= limit - offset;
    }


    static bool checked_add(uint64_t left, uint64_t right,
                            uint64_t* out) noexcept
    {
        if (!out || right > std::numeric_limits<uint64_t>::max() - left) {
            return false;
        }
        *out = left + right;
        return true;
    }


    static bool checked_multiply(uint64_t left, uint64_t right,
                                 uint64_t* out) noexcept
    {
        if (!out
            || (left != 0U
                && right > std::numeric_limits<uint64_t>::max() / left)) {
            return false;
        }
        *out = left * right;
        return true;
    }


    static bool read_u16be(std::span<const std::byte> bytes, uint64_t offset,
                           uint16_t* value) noexcept
    {
        if (!value || !has_range(offset, 2U, bytes.size())) {
            return false;
        }
        *value = static_cast<uint16_t>(
            (static_cast<uint16_t>(byte_at(bytes, offset)) << 8U)
            | static_cast<uint16_t>(byte_at(bytes, offset + 1U)));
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


    static void append_u16be(std::vector<std::byte>* output, uint16_t value)
    {
        output->push_back(static_cast<std::byte>(value >> 8U));
        output->push_back(static_cast<std::byte>(value & 0xFFU));
    }


    static void append_u32be(std::vector<std::byte>* output, uint32_t value)
    {
        output->push_back(static_cast<std::byte>(value >> 24U));
        output->push_back(static_cast<std::byte>((value >> 16U) & 0xFFU));
        output->push_back(static_cast<std::byte>((value >> 8U) & 0xFFU));
        output->push_back(static_cast<std::byte>(value & 0xFFU));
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


    static bool is_zero_tail(std::span<const std::byte> bytes, uint64_t offset,
                             uint64_t end) noexcept
    {
        for (uint64_t index = offset; index < end; ++index) {
            if (byte_at(bytes, index) != 0U) {
                return false;
            }
        }
        return true;
    }


    static TransferStatus validate_psd_sections(std::span<const std::byte> input,
                                                const PsdDocument& document,
                                                std::string* message) noexcept
    {
        uint32_t layer_mask_size = 0U;
        if (!read_u32be(input, document.resource_end, &layer_mask_size)) {
            set_message(message, "PSD layer and mask length is truncated");
            return TransferStatus::Malformed;
        }
        uint64_t layer_mask_start             = 0U;
        uint64_t composite_compression_offset = 0U;
        if (!checked_add(document.resource_end, 4U, &layer_mask_start)
            || !has_range(layer_mask_start, layer_mask_size, input.size())
            || !checked_add(layer_mask_start, layer_mask_size,
                            &composite_compression_offset)) {
            set_message(message,
                        "PSD layer and mask section exceeds the input bounds");
            return TransferStatus::Malformed;
        }
        uint16_t compression = 0U;
        if (!read_u16be(input, composite_compression_offset, &compression)) {
            set_message(message, "PSD composite compression word is truncated");
            return TransferStatus::Malformed;
        }
        if (compression > 3U) {
            set_message(message,
                        "PSD composite compression code is unsupported");
            return TransferStatus::Malformed;
        }
        uint64_t composite_data_offset = 0U;
        if (!checked_add(composite_compression_offset, 2U,
                         &composite_data_offset)) {
            set_message(message, "PSD composite image data offset overflows");
            return TransferStatus::Malformed;
        }
        const uint64_t composite_data_size
            = input.size() - static_cast<size_t>(composite_data_offset);
        if (composite_data_size == 0U) {
            set_message(message, "PSD composite image data is empty");
            return TransferStatus::Malformed;
        }
        if (compression == 0U) {
            uint64_t row_bits         = 0U;
            uint64_t rounded_row_bits = 0U;
            uint64_t row_bytes        = 0U;
            uint64_t raw_size         = 0U;
            if (!checked_multiply(document.width, document.depth, &row_bits)
                || !checked_add(row_bits, 7U, &rounded_row_bits)) {
                set_message(message, "PSD composite row size overflows");
                return TransferStatus::Malformed;
            }
            row_bytes = rounded_row_bits / 8U;
            if (!checked_multiply(row_bytes, document.height, &raw_size)
                || !checked_multiply(raw_size, document.channels, &raw_size)) {
                set_message(message, "PSD raw composite size overflows");
                return TransferStatus::Malformed;
            }
            if (composite_data_size < raw_size) {
                set_message(message, "PSD raw composite rows are truncated");
                return TransferStatus::Malformed;
            }
        } else if (compression == 1U) {
            uint64_t row_count  = 0U;
            uint64_t table_size = 0U;
            uint64_t table_end  = 0U;
            if (!checked_multiply(document.channels, document.height, &row_count)
                || !checked_multiply(row_count, 2U, &table_size)
                || !checked_add(composite_data_offset, table_size, &table_end)
                || table_end > input.size()) {
                set_message(message,
                            "PSD RLE composite row table is truncated");
                return TransferStatus::Malformed;
            }
            uint64_t encoded_size = 0U;
            for (uint64_t row = 0U; row < row_count; ++row) {
                uint16_t row_size = 0U;
                if (!read_u16be(input, composite_data_offset + row * 2U,
                                &row_size)
                    || row_size == 0U
                    || !checked_add(encoded_size, row_size, &encoded_size)) {
                    set_message(message,
                                "PSD RLE composite row lengths are malformed");
                    return TransferStatus::Malformed;
                }
            }
            if (encoded_size > input.size() - static_cast<size_t>(table_end)) {
                set_message(message, "PSD RLE composite rows are truncated");
                return TransferStatus::Malformed;
            }
        }
        return TransferStatus::Ok;
    }


    static TransferStatus parse_psd(std::span<const std::byte> input,
                                    PsdDocument* document,
                                    std::string* message) noexcept
    {
        if (!document) {
            set_message(message, "PSD document output is null");
            return TransferStatus::InvalidArgument;
        }
        const ScanResult scan = measure_scan_psd(input);
        if (scan.status == ScanStatus::Unsupported) {
            set_message(message, "input is not a supported PSD v1 document");
            return TransferStatus::Unsupported;
        }
        if (scan.status == ScanStatus::Malformed) {
            set_message(message,
                        "PSD structure or image resources are malformed");
            return TransferStatus::Malformed;
        }
        if (scan.status != ScanStatus::Ok
            && scan.status != ScanStatus::OutputTruncated) {
            set_message(message, "PSD image resources could not be scanned");
            return TransferStatus::InternalError;
        }

        PsdDocument parsed;
        uint16_t channels        = 0U;
        uint16_t depth           = 0U;
        uint16_t color_mode      = 0U;
        uint32_t height          = 0U;
        uint32_t width           = 0U;
        uint32_t color_mode_size = 0U;
        if (!read_u16be(input, 12U, &channels)
            || !read_u32be(input, 14U, &height)
            || !read_u32be(input, 18U, &width)
            || !read_u16be(input, 22U, &depth)
            || !read_u16be(input, 24U, &color_mode)
            || !read_u32be(input, kPsdHeaderSize, &color_mode_size)) {
            set_message(message,
                        "PSD header or color mode section is truncated");
            return TransferStatus::Malformed;
        }

        uint64_t resource_length_offset = 0U;
        if (!checked_add(kPsdHeaderSize + kPsdSectionPrefixSize,
                         static_cast<uint64_t>(color_mode_size),
                         &resource_length_offset)
            || !has_range(resource_length_offset, 4U, input.size())) {
            set_message(message, "PSD image resource length is out of bounds");
            return TransferStatus::Malformed;
        }
        uint32_t resource_size = 0U;
        if (!read_u32be(input, resource_length_offset, &resource_size)) {
            set_message(message, "PSD image resource length is truncated");
            return TransferStatus::Malformed;
        }

        uint64_t resource_offset = 0U;
        uint64_t resource_end    = 0U;
        if (!checked_add(resource_length_offset, 4U, &resource_offset)
            || !checked_add(resource_offset,
                            static_cast<uint64_t>(resource_size), &resource_end)
            || !has_range(resource_offset, resource_size, input.size())) {
            set_message(message, "PSD image resources exceed the input bounds");
            return TransferStatus::Malformed;
        }

        parsed.resource_length_offset = resource_length_offset;
        parsed.resource_offset        = resource_offset;
        parsed.resource_end           = resource_end;
        parsed.channels               = channels;
        parsed.depth                  = depth;
        parsed.color_mode             = color_mode;
        parsed.color_mode_data_size   = color_mode_size;
        parsed.width                  = width;
        parsed.height                 = height;
        const TransferStatus section_status
            = validate_psd_sections(input, parsed, message);
        if (section_status != TransferStatus::Ok) {
            return section_status;
        }
        *document = parsed;
        return TransferStatus::Ok;
    }


    static TransferStatus
    parse_resource_record(std::span<const std::byte> input, uint64_t offset,
                          uint64_t end, ResourceRecord* record) noexcept
    {
        if (!record || !has_range(offset, 12U, end)
            || !has_signature(input, offset, "8BIM", 4U)) {
            return TransferStatus::Malformed;
        }
        ResourceRecord parsed;
        parsed.start       = offset;
        parsed.name_offset = offset + 6U;
        parsed.name_size   = photoshop_irb_internal::pascal_name_size(
            byte_at(input, parsed.name_offset));
        if (!has_range(parsed.name_offset, parsed.name_size, end)
            || !read_u16be(input, offset + 4U, &parsed.id)) {
            return TransferStatus::Malformed;
        }
        uint64_t data_size_offset = 0U;
        if (!checked_add(parsed.name_offset, parsed.name_size, &data_size_offset)
            || !has_range(data_size_offset, 4U, end)
            || !read_u32be(input, data_size_offset, &parsed.data_size)) {
            return TransferStatus::Malformed;
        }
        parsed.data_offset              = data_size_offset + 4U;
        const uint64_t padded_data_size = photoshop_irb_internal::pad2(
            static_cast<uint64_t>(parsed.data_size));
        if (!checked_add(parsed.data_offset, padded_data_size, &parsed.end)
            || parsed.end > end) {
            return TransferStatus::Malformed;
        }
        *record = parsed;
        return TransferStatus::Ok;
    }


    static uint32_t resource_edit_index(uint16_t id) noexcept
    {
        if (id == kPsdExifAlternateResourceId) {
            return 0U;
        }
        for (uint32_t index = 0U; index < kCanonicalResourceIds.size();
             ++index) {
            if (id == kCanonicalResourceIds[index]) {
                return index;
            }
        }
        return static_cast<uint32_t>(kCanonicalResourceIds.size());
    }


    static const ResourceEdit* resource_edit(const Edits& edits,
                                             uint32_t index) noexcept
    {
        switch (index) {
        case 0U: return &edits.exif;
        case 1U: return &edits.xmp;
        case 2U: return &edits.iptc;
        case 3U: return &edits.icc;
        default: return nullptr;
        }
    }


    static bool edit_is_active(const ResourceEdit& edit) noexcept
    {
        return edit.remove || !edit.payload.empty();
    }


    static bool edit_has_replacement(const ResourceEdit& edit) noexcept
    {
        return !edit.remove && !edit.payload.empty();
    }


    static bool encoded_uniform_sample_values_match(
        const std::array<uint16_t, kTransferTargetImageSpecMaxSamples>& values,
        uint16_t value_count, uint16_t actual_value, uint16_t samples_per_pixel,
        bool has_samples_per_pixel) noexcept
    {
        if (value_count == 0U) {
            return true;
        }
        if (value_count == 1U) {
            return (has_samples_per_pixel || samples_per_pixel <= 1U)
                   && values[0U] == actual_value;
        }
        if (value_count != samples_per_pixel) {
            return false;
        }
        for (uint16_t index = 0U; index < value_count; ++index) {
            if (values[index] != actual_value) {
                return false;
            }
        }
        return true;
    }


    static bool should_remove_dependent_resource(uint16_t id,
                                                 const Edits& edits) noexcept
    {
        if (id == kPsdIptcDigestResourceId && edit_is_active(edits.iptc)) {
            return true;
        }
        return id == kPsdIccUntaggedResourceId
               && edit_has_replacement(edits.icc);
    }


    static TransferStatus validate_edit_arguments(const Edits& edits,
                                                  std::string* message) noexcept
    {
        const ResourceEdit* all_edits[4] = { &edits.exif, &edits.xmp,
                                             &edits.iptc, &edits.icc };
        for (uint32_t index = 0U; index < 4U; ++index) {
            if (all_edits[index]->remove
                && !all_edits[index]->payload.empty()) {
                set_message(
                    message,
                    "a PSD resource edit cannot remove and replace at once");
                return TransferStatus::InvalidArgument;
            }
            if (all_edits[index]->payload.size()
                > std::numeric_limits<uint32_t>::max()) {
                set_message(
                    message,
                    "PSD resource payload exceeds its 32-bit length field");
                return TransferStatus::LimitExceeded;
            }
        }
        return TransferStatus::Ok;
    }


    static TransferStatus validate_required_privacy_actions(
        std::span<const std::byte> input, const PsdDocument& document,
        const Edits& edits, std::string* message) noexcept
    {
        if (!edits.require_exif_action && !edits.require_xmp_action
            && !edits.require_iptc_action) {
            return TransferStatus::Ok;
        }
        uint64_t offset = document.resource_offset;
        while (offset < document.resource_end) {
            ResourceRecord record;
            const TransferStatus parsed
                = parse_resource_record(input, offset, document.resource_end,
                                        &record);
            if (parsed != TransferStatus::Ok) {
                set_message(
                    message,
                    "PSD resources could not be checked for privacy edits");
                return parsed;
            }
            const uint32_t index     = resource_edit_index(record.id);
            const bool retained_exif = index == 0U && edits.require_exif_action
                                       && !edit_is_active(edits.exif);
            const bool retained_xmp = index == 1U && edits.require_xmp_action
                                      && !edit_is_active(edits.xmp);
            const bool retained_iptc = index == 2U && edits.require_iptc_action
                                       && !edit_is_active(edits.iptc);
            if (retained_exif || retained_xmp || retained_iptc) {
                set_message(
                    message,
                    retained_exif
                        ? "PSD privacy edit requires replacement or explicit removal of destination EXIF"
                        : (retained_xmp
                               ? "PSD privacy edit requires replacement or explicit removal of destination XMP"
                               : "PSD privacy edit requires replacement or explicit removal of destination IPTC"));
                return TransferStatus::Unsupported;
            }
            offset = record.end;
        }
        return TransferStatus::Ok;
    }


    static TransferStatus
    validate_icc_profile(std::span<const std::byte> profile,
                         uint16_t color_mode, std::string* message) noexcept
    {
        if (profile.size() < 128U) {
            set_message(message,
                        "ICC profile replacement is shorter than its header");
            return TransferStatus::Malformed;
        }
        uint32_t declared_size = 0U;
        if (!read_u32be(profile, 0U, &declared_size)
            || static_cast<uint64_t>(declared_size) != profile.size()
            || !has_signature(profile, 36U, "acsp", 4U)) {
            set_message(
                message,
                "ICC profile replacement has an invalid size or acsp signature");
            return TransferStatus::Malformed;
        }
        const bool rgb_profile  = has_signature(profile, 16U, "RGB ", 4U);
        const bool gray_profile = has_signature(profile, 16U, "GRAY", 4U);
        if ((color_mode == 3U && !rgb_profile)
            || (color_mode == 1U && !gray_profile)) {
            set_message(
                message,
                "ICC profile color space conflicts with the PSD color mode");
            return TransferStatus::InvalidArgument;
        }
        return TransferStatus::Ok;
    }


    static TransferStatus
    validate_psd_raster(const PsdDocument& document,
                        const TransferTargetImageSpec& spec,
                        std::string* message) noexcept
    {
        if (spec.has_photometric_interpretation || spec.has_planar_configuration
            || spec.has_compression) {
            set_message(
                message,
                "PSD raster validation does not support TIFF-only layout claims");
            return TransferStatus::Unsupported;
        }
        if (spec.has_orientation || spec.has_exif_color_space) {
            set_message(
                message,
                "PSD raster headers do not establish orientation or EXIF ColorSpace");
            return TransferStatus::Unsupported;
        }
        if (spec.has_dimensions && (spec.width == 0U || spec.height == 0U)) {
            set_message(message, "target image dimensions must be non-zero");
            return TransferStatus::InvalidArgument;
        }
        if (spec.has_samples_per_pixel
            && (spec.samples_per_pixel == 0U
                || spec.samples_per_pixel
                       > kTransferTargetImageSpecMaxSamples)) {
            set_message(message, "target samples-per-pixel is out of range");
            return TransferStatus::InvalidArgument;
        }
        if (spec.bits_per_sample_count > kTransferTargetImageSpecMaxSamples
            || spec.sample_format_count > kTransferTargetImageSpecMaxSamples) {
            set_message(message, "target sample fact count is out of range");
            return TransferStatus::InvalidArgument;
        }
        if (spec.has_samples_per_pixel && spec.bits_per_sample_count > 1U
            && spec.bits_per_sample_count != spec.samples_per_pixel) {
            set_message(
                message,
                "target bits-per-sample count must be 1 or samples-per-pixel");
            return TransferStatus::InvalidArgument;
        }
        if (spec.has_samples_per_pixel && spec.sample_format_count > 1U
            && spec.sample_format_count != spec.samples_per_pixel) {
            set_message(
                message,
                "target sample-format count must be 1 or samples-per-pixel");
            return TransferStatus::InvalidArgument;
        }
        for (uint16_t index = 0U; index < spec.bits_per_sample_count; ++index) {
            if (spec.bits_per_sample[index] == 0U) {
                set_message(message,
                            "target bits-per-sample values must be non-zero");
                return TransferStatus::InvalidArgument;
            }
        }
        for (uint16_t index = 0U; index < spec.sample_format_count; ++index) {
            if (spec.sample_format[index] == 0U) {
                set_message(message,
                            "target sample-format values must be non-zero");
                return TransferStatus::InvalidArgument;
            }
        }

        if (document.color_mode == 0U) {
            if (document.depth != 1U || document.channels != 1U
                || document.color_mode_data_size != 0U) {
                set_message(
                    message,
                    "PSD bitmap mode requires one 1-bit channel and no color data");
                return TransferStatus::Unsupported;
            }
        } else if (document.color_mode == 2U) {
            if (document.depth != 8U || document.channels != 1U
                || document.color_mode_data_size != 768U) {
                set_message(
                    message,
                    "PSD indexed mode requires one 8-bit channel and a 768-byte palette");
                return TransferStatus::Unsupported;
            }
        } else {
            if (document.color_mode != 1U && document.color_mode != 3U) {
                set_message(
                    message,
                    "PSD raster validation supports bitmap, grayscale, indexed, and RGB documents");
                return TransferStatus::Unsupported;
            }
            if (document.depth != 8U && document.depth != 16U
                && document.depth != 32U) {
                set_message(
                    message,
                    "PSD grayscale and RGB validation supports 8, 16, or 32 bits per sample");
                return TransferStatus::Unsupported;
            }
            const uint16_t color_channels = document.color_mode == 1U ? 1U : 3U;
            if (document.channels < color_channels
                || document.channels > color_channels + 1U) {
                set_message(
                    message,
                    "PSD channel count includes unsupported extra channels");
                return TransferStatus::Unsupported;
            }
        }

        if (spec.has_dimensions
            && (spec.width != document.width
                || spec.height != document.height)) {
            set_message(
                message,
                "target image spec dimensions conflict with PSD dimensions");
            return TransferStatus::InvalidArgument;
        }
        if (spec.has_samples_per_pixel
            && spec.samples_per_pixel != document.channels) {
            set_message(
                message,
                "target SamplesPerPixel conflicts with PSD channel count");
            return TransferStatus::InvalidArgument;
        }
        if (!encoded_uniform_sample_values_match(spec.bits_per_sample,
                                                 spec.bits_per_sample_count,
                                                 document.depth,
                                                 document.channels,
                                                 spec.has_samples_per_pixel)) {
            set_message(
                message,
                "target BitsPerSample conflicts with PSD depth or channel count");
            return TransferStatus::InvalidArgument;
        }
        const uint16_t actual_format = document.depth == 32U ? 3U : 1U;
        if (!encoded_uniform_sample_values_match(
                spec.sample_format, spec.sample_format_count, actual_format,
                document.channels, spec.has_samples_per_pixel)) {
            set_message(
                message,
                "target SampleFormat conflicts with PSD sample representation or channel count");
            return TransferStatus::InvalidArgument;
        }
        return TransferStatus::Ok;
    }


    static bool add_size(uint64_t amount, uint64_t& total) noexcept
    {
        uint64_t sum = 0U;
        if (!checked_add(total, amount, &sum)) {
            return false;
        }
        total = sum;
        return true;
    }


    static uint64_t replacement_record_size(const ResourceEdit& edit,
                                            uint64_t name_size) noexcept
    {
        return 10U + name_size
               + photoshop_irb_internal::pad2(edit.payload.size());
    }


    static TransferStatus plan_resources(std::span<const std::byte> input,
                                         const PsdDocument& document,
                                         const Edits& edits,
                                         uint64_t* resource_size,
                                         ResourceSlot* slots,
                                         uint64_t* padding_offset) noexcept
    {
        for (uint32_t index = 0U; index < 4U; ++index) {
            slots[index] = ResourceSlot {};
        }
        uint64_t position     = document.resource_offset;
        uint64_t total        = 0U;
        uint64_t output_count = 0U;
        *padding_offset       = document.resource_end;
        while (position < document.resource_end) {
            const uint64_t remaining = document.resource_end - position;
            if (remaining < 12U
                || !has_signature(input, position, "8BIM", 4U)) {
                if (!is_zero_tail(input, position, document.resource_end)) {
                    return TransferStatus::Malformed;
                }
                *padding_offset = position;
                break;
            }
            ResourceRecord record;
            const TransferStatus status
                = parse_resource_record(input, position, document.resource_end,
                                        &record);
            if (status != TransferStatus::Ok) {
                return status;
            }
            const uint32_t index = resource_edit_index(record.id);
            if (index < kCanonicalResourceIds.size()
                && edit_is_active(*resource_edit(edits, index))) {
                ResourceSlot& slot = slots[index];
                if (!slot.found) {
                    slot.found               = true;
                    slot.name_offset         = record.name_offset;
                    slot.name_size           = record.name_size;
                    const ResourceEdit& edit = *resource_edit(edits, index);
                    if (edit_has_replacement(edit)) {
                        if (!add_size(replacement_record_size(edit,
                                                              slot.name_size),
                                      total)) {
                            return TransferStatus::LimitExceeded;
                        }
                        ++output_count;
                    }
                }
            } else if (!should_remove_dependent_resource(record.id, edits)) {
                if (!add_size(record.end - record.start, total)) {
                    return TransferStatus::LimitExceeded;
                }
                ++output_count;
            }
            position = record.end;
        }

        for (uint32_t index = 0U; index < 4U; ++index) {
            const ResourceEdit& edit = *resource_edit(edits, index);
            if (edit_has_replacement(edit) && !slots[index].found) {
                if (!add_size(replacement_record_size(edit, 2U), total)) {
                    return TransferStatus::LimitExceeded;
                }
                ++output_count;
            }
        }
        if (!add_size(document.resource_end - *padding_offset, total)) {
            return TransferStatus::LimitExceeded;
        }
        if (total > std::numeric_limits<uint32_t>::max()
            || output_count > kMaximumPsdResources) {
            return TransferStatus::LimitExceeded;
        }
        *resource_size = total;
        return TransferStatus::Ok;
    }


    static void append_replacement(std::span<const std::byte> input,
                                   uint16_t resource_id,
                                   const ResourceEdit& edit,
                                   const ResourceSlot& slot,
                                   std::vector<std::byte>* output)
    {
        output->push_back(std::byte { '8' });
        output->push_back(std::byte { 'B' });
        output->push_back(std::byte { 'I' });
        output->push_back(std::byte { 'M' });
        append_u16be(output, resource_id);
        if (slot.found) {
            const std::span<const std::byte> name
                = input.subspan(static_cast<size_t>(slot.name_offset),
                                static_cast<size_t>(slot.name_size));
            output->insert(output->end(), name.begin(), name.end());
        } else {
            output->push_back(std::byte { 0U });
            output->push_back(std::byte { 0U });
        }
        append_u32be(output, static_cast<uint32_t>(edit.payload.size()));
        output->insert(output->end(), edit.payload.begin(), edit.payload.end());
        if ((edit.payload.size() & 1U) != 0U) {
            output->push_back(std::byte { 0U });
        }
    }


    static TransferStatus
    emit_resources(std::span<const std::byte> input,
                   const PsdDocument& document, const Edits& edits,
                   const ResourceSlot* slots, uint64_t padding_offset,
                   std::vector<std::byte>* output) noexcept
    {
        bool emitted[4]   = { false, false, false, false };
        uint64_t position = document.resource_offset;
        while (position < padding_offset) {
            ResourceRecord record;
            const TransferStatus status
                = parse_resource_record(input, position, document.resource_end,
                                        &record);
            if (status != TransferStatus::Ok) {
                return status;
            }
            const uint32_t index = resource_edit_index(record.id);
            if (index < kCanonicalResourceIds.size()
                && edit_is_active(*resource_edit(edits, index))) {
                if (!emitted[index]) {
                    const ResourceEdit& edit = *resource_edit(edits, index);
                    if (edit_has_replacement(edit)) {
                        append_replacement(input, kCanonicalResourceIds[index],
                                           edit, slots[index], output);
                    }
                    emitted[index] = true;
                }
            } else if (!should_remove_dependent_resource(record.id, edits)) {
                const std::span<const std::byte> raw = input.subspan(
                    static_cast<size_t>(record.start),
                    static_cast<size_t>(record.end - record.start));
                output->insert(output->end(), raw.begin(), raw.end());
            }
            position = record.end;
        }

        for (uint32_t index = 0U; index < 4U; ++index) {
            const ResourceEdit& edit = *resource_edit(edits, index);
            if (edit_has_replacement(edit) && !emitted[index]) {
                append_replacement(input, kCanonicalResourceIds[index], edit,
                                   slots[index], output);
                emitted[index] = true;
            }
        }
        const std::span<const std::byte> padding = input.subspan(
            static_cast<size_t>(padding_offset),
            static_cast<size_t>(document.resource_end - padding_offset));
        output->insert(output->end(), padding.begin(), padding.end());
        return TransferStatus::Ok;
    }


    enum class ResourceWalkStatus : uint8_t { Invalid, Done, Record, Tail };

    struct ResourceCursor final {
        std::span<const std::byte> bytes;
        uint64_t offset  = 0U;
        uint64_t end     = 0U;
        bool before_walk = false;
        std::array<size_t, 3U> changed_count {};
        std::array<ResourceRecord, 3U> changed_record {};
    };

    static ResourceWalkStatus
    next_resource(ResourceCursor* cursor, const std::array<bool, 3U>& changed,
                  std::span<const std::byte>* item) noexcept
    {
        while (cursor->offset < cursor->end) {
            const uint64_t remaining = cursor->end - cursor->offset;
            if (remaining < 12U
                || !has_signature(cursor->bytes, cursor->offset, "8BIM", 4U)) {
                if (!is_zero_tail(cursor->bytes, cursor->offset, cursor->end)) {
                    return ResourceWalkStatus::Invalid;
                }
                *item
                    = cursor->bytes.subspan(static_cast<size_t>(cursor->offset),
                                            static_cast<size_t>(remaining));
                cursor->offset = cursor->end;
                return ResourceWalkStatus::Tail;
            }

            ResourceRecord record;
            if (parse_resource_record(cursor->bytes, cursor->offset,
                                      cursor->end, &record)
                != TransferStatus::Ok) {
                return ResourceWalkStatus::Invalid;
            }
            cursor->offset = record.end;
            bool selected  = false;
            if (record.id != kPsdExifAlternateResourceId) {
                for (uint32_t index = 0U; index < changed.size(); ++index) {
                    if (changed[index]
                        && record.id == kCanonicalResourceIds[index]) {
                        ++cursor->changed_count[index];
                        if (cursor->changed_count[index] == 1U) {
                            cursor->changed_record[index] = record;
                        }
                        selected = true;
                        break;
                    }
                }
            }
            if (selected) {
                continue;
            }
            if (changed[2U] && record.id == kPsdIptcDigestResourceId) {
                if (!cursor->before_walk || record.data_size != 16U) {
                    return ResourceWalkStatus::Invalid;
                }
                continue;
            }
            *item = cursor->bytes.subspan(static_cast<size_t>(record.start),
                                          static_cast<size_t>(record.end
                                                              - record.start));
            return ResourceWalkStatus::Record;
        }
        return ResourceWalkStatus::Done;
    }

    static bool changed_resource_results_are_valid(
        const ResourceCursor& before, const ResourceCursor& after,
        std::span<const std::byte> before_bytes,
        std::span<const std::byte> after_bytes,
        const std::array<bool, 3U>& changed,
        const std::array<bool, 3U>& removed) noexcept
    {
        for (uint32_t index = 0U; index < 3U; ++index) {
            if (!changed[index]) {
                continue;
            }
            if (removed[index]) {
                if (before.changed_count[index] != 1U
                    || after.changed_count[index] != 0U)
                    return false;
                continue;
            }
            if (before.changed_count[index] > 1U
                || after.changed_count[index] != 1U) {
                return false;
            }
            if (before.changed_count[index] == 1U) {
                const ResourceRecord& old_record = before.changed_record[index];
                const ResourceRecord& new_record = after.changed_record[index];
                if (old_record.name_size != new_record.name_size
                    || std::memcmp(
                           before_bytes.data()
                               + static_cast<size_t>(old_record.name_offset),
                           after_bytes.data()
                               + static_cast<size_t>(new_record.name_offset),
                           static_cast<size_t>(old_record.name_size))
                           != 0) {
                    return false;
                }
            }
        }
        return true;
    }

    static bool compare_resource_sections(
        std::span<const std::byte> before, const PsdDocument& before_document,
        std::span<const std::byte> after, const PsdDocument& after_document,
        const std::array<bool, 3U>& changed,
        const std::array<bool, 3U>& removed) noexcept
    {
        ResourceCursor before_cursor { before, before_document.resource_offset,
                                       before_document.resource_end, true };
        ResourceCursor after_cursor { after, after_document.resource_offset,
                                      after_document.resource_end, false };
        std::span<const std::byte> before_item;
        std::span<const std::byte> after_item;
        while (true) {
            const ResourceWalkStatus before_status
                = next_resource(&before_cursor, changed, &before_item);
            const ResourceWalkStatus after_status
                = next_resource(&after_cursor, changed, &after_item);
            if (before_status == ResourceWalkStatus::Invalid
                || after_status == ResourceWalkStatus::Invalid) {
                return false;
            }
            const bool before_done = before_status == ResourceWalkStatus::Done;
            const bool after_done  = after_status == ResourceWalkStatus::Done;
            if (before_done && after_done) {
                break;
            }
            if (before_status != after_status
                || before_item.size() != after_item.size()
                || std::memcmp(before_item.data(), after_item.data(),
                               before_item.size())
                       != 0) {
                return false;
            }
        }
        return changed_resource_results_are_valid(before_cursor, after_cursor,
                                                  before, after, changed,
                                                  removed);
    }

}  // namespace

std::span<const std::byte>
unique_xmp_payload(std::span<const std::byte> resources) noexcept
{
    // Use the same record boundaries and zero-tail rules as readback.
    constexpr std::array<bool, 3U> select_xmp { false, true, false };
    ResourceCursor cursor { resources, 0U, resources.size() };
    std::span<const std::byte> item;
    while (cursor.offset < cursor.end) {
        if (next_resource(&cursor, select_xmp, &item)
            == ResourceWalkStatus::Invalid)
            return {};
    }
    if (cursor.changed_count[1U] != 1U)
        return {};
    const ResourceRecord& record = cursor.changed_record[1U];
    return resources.subspan(static_cast<size_t>(record.data_offset),
                             static_cast<size_t>(record.data_size));
}

bool
verify_creation(std::span<const std::byte> before,
                std::span<const std::byte> after, bool changed_exif,
                bool changed_xmp, bool changed_iptc,
                detail::NamedCarrierRemovals removed) noexcept
{
    PsdDocument before_document;
    PsdDocument after_document;
    if (parse_psd(before, &before_document, nullptr) != TransferStatus::Ok
        || parse_psd(after, &after_document, nullptr) != TransferStatus::Ok
        || before_document.resource_length_offset
               != after_document.resource_length_offset) {
        return false;
    }

    const size_t prefix_size = static_cast<size_t>(
        before_document.resource_length_offset);
    if (std::memcmp(before.data(), after.data(), prefix_size) != 0) {
        return false;
    }
    const uint64_t before_suffix_size = static_cast<uint64_t>(before.size())
                                        - before_document.resource_end;
    const uint64_t after_suffix_size = static_cast<uint64_t>(after.size())
                                       - after_document.resource_end;
    if (before_suffix_size != after_suffix_size
        || std::memcmp(before.data()
                           + static_cast<size_t>(before_document.resource_end),
                       after.data()
                           + static_cast<size_t>(after_document.resource_end),
                       static_cast<size_t>(before_suffix_size))
               != 0) {
        return false;
    }
    return compare_resource_sections(
        before, before_document, after, after_document,
        { changed_exif, changed_xmp, changed_iptc },
        { removed.exif, removed.xmp, removed.iptc });
}

TransferStatus
validate(std::span<const std::byte> input, const TransferTargetImageSpec& spec,
         std::string* message) noexcept
{
    if (message) {
        message->clear();
    }
    PsdDocument document;
    const TransferStatus parsed = parse_psd(input, &document, message);
    if (parsed != TransferStatus::Ok) {
        return parsed;
    }
    return validate_psd_raster(document, spec, message);
}


TransferStatus
rewrite(std::span<const std::byte> input, const Edits& edits,
        std::vector<std::byte>* output, std::string* message,
        uint64_t* planned_size) noexcept
{
    if (message) {
        message->clear();
    }
    if (!output && !planned_size) {
        set_message(
            message,
            "PSD rewrite requires output storage or a planned size result");
        return TransferStatus::InvalidArgument;
    }
    TransferStatus status = validate_edit_arguments(edits, message);
    if (status != TransferStatus::Ok) {
        return status;
    }
    PsdDocument document;
    status = parse_psd(input, &document, message);
    if (status != TransferStatus::Ok) {
        return status;
    }
    status = validate_required_privacy_actions(input, document, edits, message);
    if (status != TransferStatus::Ok) {
        return status;
    }
    const TransferTargetImageSpec no_claims;
    status = validate_psd_raster(document, no_claims, message);
    if (status != TransferStatus::Ok) {
        return status;
    }
    if (edit_has_replacement(edits.icc)) {
        if (document.color_mode == 0U || document.color_mode == 2U) {
            set_message(
                message,
                "PSD bitmap and indexed modes do not accept ICC profile replacement");
            return TransferStatus::Unsupported;
        }
        status = validate_icc_profile(edits.icc.payload, document.color_mode,
                                      message);
        if (status != TransferStatus::Ok) {
            return status;
        }
    }

    ResourceSlot slots[4] {};
    uint64_t padding_offset    = document.resource_end;
    uint64_t new_resource_size = 0U;
    status = plan_resources(input, document, edits, &new_resource_size, slots,
                            &padding_offset);
    if (status != TransferStatus::Ok) {
        set_message(
            message,
            status == TransferStatus::LimitExceeded
                ? "rewritten PSD resource section exceeds its length field"
                : "PSD resource section could not be planned");
        return status;
    }

    uint64_t total_size = document.resource_length_offset;
    if (!checked_add(total_size, 4U, &total_size)
        || !checked_add(total_size, new_resource_size, &total_size)
        || !checked_add(total_size,
                        input.size()
                            - static_cast<size_t>(document.resource_end),
                        &total_size)
        || total_size > std::numeric_limits<size_t>::max()) {
        set_message(message, "rewritten PSD size exceeds addressable bounds");
        return TransferStatus::LimitExceeded;
    }

    std::vector<std::byte> rewritten;
    if (total_size > rewritten.max_size()) {
        set_message(message, "rewritten PSD exceeds vector capacity limits");
        return TransferStatus::LimitExceeded;
    }
    if (!output) {
        *planned_size = total_size;
        return TransferStatus::Ok;
    }
    rewritten.reserve(static_cast<size_t>(total_size));
    const std::span<const std::byte> prefix = input.first(
        static_cast<size_t>(document.resource_length_offset));
    rewritten.insert(rewritten.end(), prefix.begin(), prefix.end());
    append_u32be(&rewritten, static_cast<uint32_t>(new_resource_size));
    status = emit_resources(input, document, edits, slots, padding_offset,
                            &rewritten);
    if (status != TransferStatus::Ok) {
        set_message(message, "PSD resource section could not be emitted");
        return status;
    }
    const std::span<const std::byte> suffix = input.subspan(
        static_cast<size_t>(document.resource_end));
    rewritten.insert(rewritten.end(), suffix.begin(), suffix.end());
    if (rewritten.size() != static_cast<size_t>(total_size)) {
        set_message(message, "PSD rewrite size planning was inconsistent");
        return TransferStatus::InternalError;
    }
    output->swap(rewritten);
    if (planned_size) {
        *planned_size = total_size;
    }
    return TransferStatus::Ok;
}

}  // namespace openmeta::psd_edit_internal
