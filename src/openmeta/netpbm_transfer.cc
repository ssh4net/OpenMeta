// SPDX-License-Identifier: Apache-2.0

#include "netpbm_transfer_internal.h"

#include <array>
#include <cstdint>
#include <limits>
#include <span>
#include <string>

namespace openmeta::netpbm_transfer_internal {
namespace {

    constexpr uint16_t kUnsignedIntegerSampleFormat = 1U;
    constexpr uint16_t kNetpbmMaxval = 65535U;
    constexpr size_t kTupleTypeCapacity = 64U;

    struct Token final {
        size_t begin = 0U;
        size_t end   = 0U;
    };

    struct RasterFacts final {
        uint32_t width = 0U;
        uint32_t height = 0U;
        uint32_t maxval = 0U;
        uint16_t channels = 0U;
        uint16_t bits_per_sample = 0U;
        uint16_t sample_format = kUnsignedIntegerSampleFormat;
        uint8_t magic = 0U;
    };

    static void set_message(std::string* message, const char* value) noexcept
    {
        if (message) {
            *message = value;
        }
    }

    static uint8_t byte_at(std::span<const std::byte> bytes,
                           size_t offset) noexcept
    {
        return std::to_integer<uint8_t>(bytes[offset]);
    }

    static bool is_space(uint8_t value) noexcept
    {
        return value == static_cast<uint8_t>(' ')
               || value == static_cast<uint8_t>('\t')
               || value == static_cast<uint8_t>('\n')
               || value == static_cast<uint8_t>('\r')
               || value == static_cast<uint8_t>('\v')
               || value == static_cast<uint8_t>('\f');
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

    static bool read_decimal(std::span<const std::byte> bytes,
                             const Token& token, uint64_t* value) noexcept
    {
        if (!value || token.begin >= token.end || token.end > bytes.size()) {
            return false;
        }
        uint64_t parsed = 0U;
        for (size_t index = token.begin; index < token.end; ++index) {
            const uint8_t current = byte_at(bytes, index);
            if (current < static_cast<uint8_t>('0')
                || current > static_cast<uint8_t>('9')) {
                return false;
            }
            const uint64_t digit
                = current - static_cast<uint8_t>('0');
            if (parsed
                > (std::numeric_limits<uint64_t>::max() - digit) / 10U) {
                return false;
            }
            parsed = parsed * 10U + digit;
        }
        *value = parsed;
        return true;
    }

    static bool token_equals(std::span<const std::byte> bytes,
                             const Token& token,
                             const char* text) noexcept
    {
        size_t text_size = 0U;
        while (text[text_size] != '\0') {
            ++text_size;
        }
        if (token.end - token.begin != text_size) {
            return false;
        }
        for (size_t index = 0U; index < text_size; ++index) {
            if (byte_at(bytes, token.begin + index)
                != static_cast<uint8_t>(text[index])) {
                return false;
            }
        }
        return true;
    }

    static void skip_comment(std::span<const std::byte> bytes,
                             size_t* offset) noexcept
    {
        while (*offset < bytes.size()) {
            const uint8_t current = byte_at(bytes, *offset);
            if (current == static_cast<uint8_t>('\n')
                || current == static_cast<uint8_t>('\r')) {
                return;
            }
            ++(*offset);
        }
    }

    static void skip_pnm_separators(std::span<const std::byte> bytes,
                                    size_t* offset) noexcept
    {
        for (;;) {
            while (*offset < bytes.size()
                   && is_space(byte_at(bytes, *offset))) {
                ++(*offset);
            }
            if (*offset >= bytes.size()
                || byte_at(bytes, *offset) != static_cast<uint8_t>('#')) {
                return;
            }
            skip_comment(bytes, offset);
            if (*offset < bytes.size()) {
                ++(*offset);
            }
        }
    }

    static bool read_pnm_token(std::span<const std::byte> bytes,
                               size_t* offset, Token* token) noexcept
    {
        if (!offset || !token) {
            return false;
        }
        skip_pnm_separators(bytes, offset);
        if (*offset >= bytes.size()) {
            return false;
        }
        const size_t begin = *offset;
        while (*offset < bytes.size()) {
            const uint8_t current = byte_at(bytes, *offset);
            if (is_space(current) || current == static_cast<uint8_t>('#')) {
                break;
            }
            ++(*offset);
        }
        if (*offset == begin) {
            return false;
        }
        token->begin = begin;
        token->end   = *offset;
        return true;
    }

    static bool read_pnm_u32(std::span<const std::byte> bytes, size_t* offset,
                             uint32_t* value) noexcept
    {
        Token token;
        uint64_t parsed = 0U;
        if (!read_pnm_token(bytes, offset, &token)
            || !read_decimal(bytes, token, &parsed)
            || parsed > std::numeric_limits<uint32_t>::max()) {
            return false;
        }
        *value = static_cast<uint32_t>(parsed);
        return true;
    }

    static bool consume_binary_delimiter(std::span<const std::byte> bytes,
                                         size_t* offset) noexcept
    {
        if (!offset || *offset >= bytes.size()) {
            return false;
        }
        if (byte_at(bytes, *offset) == static_cast<uint8_t>('#')) {
            skip_comment(bytes, offset);
            if (*offset >= bytes.size()) {
                return false;
            }
            const uint8_t line_end = byte_at(bytes, *offset);
            if (line_end != static_cast<uint8_t>('\n')
                && line_end != static_cast<uint8_t>('\r')) {
                return false;
            }
            ++(*offset);
            if (line_end == static_cast<uint8_t>('\r')
                && *offset < bytes.size()
                && byte_at(bytes, *offset) == static_cast<uint8_t>('\n')) {
                ++(*offset);
            }
            return true;
        }
        if (!is_space(byte_at(bytes, *offset))) {
            return false;
        }
        ++(*offset);
        return true;
    }

    static bool parse_pnm_header(std::span<const std::byte> bytes,
                                 RasterFacts* facts,
                                 size_t* raster_offset) noexcept
    {
        size_t offset = 0U;
        Token token;
        if (!read_pnm_token(bytes, &offset, &token)
            || token.end - token.begin != 2U
            || byte_at(bytes, token.begin) != static_cast<uint8_t>('P')) {
            return false;
        }
        const uint8_t code = byte_at(bytes, token.begin + 1U);
        if (code < static_cast<uint8_t>('1')
            || code > static_cast<uint8_t>('6')) {
            return false;
        }
        const uint8_t type = static_cast<uint8_t>(code - '0');
        uint32_t width = 0U;
        uint32_t height = 0U;
        uint32_t maxval = 1U;
        if (!read_pnm_u32(bytes, &offset, &width)
            || !read_pnm_u32(bytes, &offset, &height)) {
            return false;
        }
        if (type == 2U || type == 3U || type == 5U || type == 6U) {
            if (!read_pnm_u32(bytes, &offset, &maxval)) {
                return false;
            }
        }
        if (width == 0U || height == 0U || maxval == 0U
            || maxval > kNetpbmMaxval) {
            return false;
        }
        const bool binary = type == 4U || type == 5U || type == 6U;
        if (binary && !consume_binary_delimiter(bytes, &offset)) {
            return false;
        }
        facts->width = width;
        facts->height = height;
        facts->maxval = maxval;
        facts->channels = type == 3U || type == 6U ? 3U : 1U;
        facts->bits_per_sample
            = type == 1U || type == 4U
                  ? 1U
                  : static_cast<uint16_t>(maxval < 256U ? 8U : 16U);
        facts->magic = type;
        *raster_offset = offset;
        return true;
    }

    static bool next_line(std::span<const std::byte> bytes, size_t* offset,
                          size_t* begin, size_t* end) noexcept
    {
        if (!offset || !begin || !end || *offset >= bytes.size()) {
            return false;
        }
        *begin = *offset;
        while (*offset < bytes.size()
               && byte_at(bytes, *offset) != static_cast<uint8_t>('\n')) {
            ++(*offset);
        }
        if (*offset >= bytes.size()) {
            return false;
        }
        *end = *offset;
        if (*end > *begin
            && byte_at(bytes, *end - 1U) == static_cast<uint8_t>('\r')) {
            --(*end);
        }
        ++(*offset);
        return true;
    }

    static bool next_line_token(std::span<const std::byte> bytes,
                                size_t begin, size_t end, size_t* offset,
                                Token* token) noexcept
    {
        if (!offset || !token || begin > end || end > bytes.size()) {
            return false;
        }
        while (begin + *offset < end
               && is_space(byte_at(bytes, begin + *offset))) {
            ++(*offset);
        }
        if (begin + *offset >= end) {
            return false;
        }
        const size_t token_begin = begin + *offset;
        while (begin + *offset < end
               && !is_space(byte_at(bytes, begin + *offset))) {
            ++(*offset);
        }
        token->begin = token_begin;
        token->end = begin + *offset;
        return token->begin < token->end;
    }

    static bool append_tuple_type(std::span<const std::byte> bytes,
                                  const Token& value,
                                  std::array<char, kTupleTypeCapacity>* tuple,
                                  size_t* tuple_size, bool* tuple_overflow,
                                  bool* tuple_present) noexcept
    {
        size_t begin = value.begin;
        size_t end = value.end;
        while (begin < end && is_space(byte_at(bytes, begin))) {
            ++begin;
        }
        while (end > begin && is_space(byte_at(bytes, end - 1U))) {
            --end;
        }
        if (begin == end) {
            return false;
        }
        const size_t append_size = end - begin;
        const size_t separator_size = *tuple_present ? 1U : 0U;
        if (*tuple_overflow || append_size + separator_size
                                   > tuple->size() - *tuple_size) {
            *tuple_overflow = true;
            *tuple_present = true;
            return true;
        }
        if (separator_size != 0U) {
            (*tuple)[(*tuple_size)++] = ' ';
        }
        for (size_t index = begin; index < end; ++index) {
            const uint8_t current = byte_at(bytes, index);
            if (current < 0x20U || current > 0x7EU) {
                return false;
            }
            (*tuple)[(*tuple_size)++] = static_cast<char>(current);
        }
        *tuple_present = true;
        return true;
    }

    static bool tuple_equals(const std::array<char, kTupleTypeCapacity>& tuple,
                             size_t tuple_size, const char* text) noexcept
    {
        size_t text_size = 0U;
        while (text[text_size] != '\0') {
            ++text_size;
        }
        if (tuple_size != text_size) {
            return false;
        }
        for (size_t index = 0U; index < tuple_size; ++index) {
            if (tuple[index] != text[index]) {
                return false;
            }
        }
        return true;
    }

    static bool valid_tuple_depth(
        const std::array<char, kTupleTypeCapacity>& tuple, size_t tuple_size,
        bool tuple_overflow, uint32_t maxval, uint32_t depth) noexcept
    {
        if (tuple_overflow) {
            return true;
        }
        if (tuple_equals(tuple, tuple_size, "BLACKANDWHITE")) {
            return depth == 1U && maxval == 1U;
        }
        if (tuple_equals(tuple, tuple_size, "BLACKANDWHITE_ALPHA")) {
            return depth == 2U && maxval == 1U;
        }
        if (tuple_equals(tuple, tuple_size, "GRAYSCALE")) {
            return depth == 1U;
        }
        if (tuple_equals(tuple, tuple_size, "GRAYSCALE_ALPHA")) {
            return depth == 2U;
        }
        if (tuple_equals(tuple, tuple_size, "RGB")) {
            return depth == 3U;
        }
        if (tuple_equals(tuple, tuple_size, "RGB_ALPHA")) {
            return depth == 4U;
        }
        return true;
    }

    static bool parse_pam_header(std::span<const std::byte> bytes,
                                 RasterFacts* facts,
                                 size_t* raster_offset) noexcept
    {
        if (bytes.size() < 3U || byte_at(bytes, 0U) != 'P'
            || byte_at(bytes, 1U) != '7') {
            return false;
        }
        size_t offset = 0U;
        if (byte_at(bytes, 2U) == '\n') {
            offset = 3U;
        } else if (bytes.size() >= 4U && byte_at(bytes, 2U) == '\r'
                   && byte_at(bytes, 3U) == '\n') {
            offset = 4U;
        } else {
            return false;
        }
        bool have_width = false;
        bool have_height = false;
        bool have_depth = false;
        bool have_maxval = false;
        bool have_endhdr = false;
        bool have_tuple = false;
        uint32_t width = 0U;
        uint32_t height = 0U;
        uint32_t depth = 0U;
        uint32_t maxval = 0U;
        std::array<char, kTupleTypeCapacity> tuple {};
        size_t tuple_size = 0U;
        bool tuple_overflow = false;
        while (!have_endhdr) {
            size_t line_begin = 0U;
            size_t line_end = 0U;
            if (!next_line(bytes, &offset, &line_begin, &line_end)) {
                return false;
            }
            size_t line_cursor = 0U;
            Token first;
            if (!next_line_token(bytes, line_begin, line_end, &line_cursor,
                                 &first)) {
                continue;
            }
            if (byte_at(bytes, first.begin) == static_cast<uint8_t>('#')) {
                continue;
            }
            if (first.end - first.begin > 8U) {
                return false;
            }
            if (token_equals(bytes, first, "ENDHDR")) {
                Token extra;
                if (next_line_token(bytes, line_begin, line_end, &line_cursor,
                                    &extra)) {
                    return false;
                }
                have_endhdr = true;
                continue;
            }
            if (token_equals(bytes, first, "TUPLTYPE")) {
                Token value;
                value.begin = line_begin + line_cursor;
                value.end = line_end;
                if (!append_tuple_type(bytes, value, &tuple, &tuple_size,
                                       &tuple_overflow, &have_tuple)) {
                    return false;
                }
                continue;
            }
            Token value;
            if (!next_line_token(bytes, line_begin, line_end, &line_cursor,
                                 &value)) {
                return false;
            }
            Token extra;
            if (next_line_token(bytes, line_begin, line_end, &line_cursor,
                                &extra)) {
                return false;
            }
            uint64_t parsed = 0U;
            if (!read_decimal(bytes, value, &parsed)
                || parsed > std::numeric_limits<uint32_t>::max()) {
                return false;
            }
            if (token_equals(bytes, first, "WIDTH")) {
                if (have_width) {
                    return false;
                }
                width = static_cast<uint32_t>(parsed);
                have_width = true;
            } else if (token_equals(bytes, first, "HEIGHT")) {
                if (have_height) {
                    return false;
                }
                height = static_cast<uint32_t>(parsed);
                have_height = true;
            } else if (token_equals(bytes, first, "DEPTH")) {
                if (have_depth) {
                    return false;
                }
                depth = static_cast<uint32_t>(parsed);
                have_depth = true;
            } else if (token_equals(bytes, first, "MAXVAL")) {
                if (have_maxval) {
                    return false;
                }
                maxval = static_cast<uint32_t>(parsed);
                have_maxval = true;
            } else {
                return false;
            }
        }
        if (!have_width || !have_height || !have_depth || !have_maxval
            || width == 0U || height == 0U || depth == 0U || maxval == 0U
            || maxval > kNetpbmMaxval
            || !valid_tuple_depth(tuple, tuple_size, tuple_overflow, maxval,
                                  depth)) {
            return false;
        }
        if (depth > kTransferTargetImageSpecMaxSamples) {
            return false;
        }
        facts->width = width;
        facts->height = height;
        facts->maxval = maxval;
        facts->channels = static_cast<uint16_t>(depth);
        facts->bits_per_sample = static_cast<uint16_t>(maxval < 256U ? 8U
                                                                     : 16U);
        facts->magic = 7U;
        *raster_offset = offset;
        return true;
    }

    static bool validate_binary_extent(std::span<const std::byte> bytes,
                                       const RasterFacts& facts,
                                       size_t raster_offset) noexcept
    {
        uint64_t extent = 0U;
        if (facts.magic == 4U) {
            const uint64_t row_bytes
                = (static_cast<uint64_t>(facts.width) + 7U) / 8U;
            if (!checked_multiply(row_bytes, facts.height, &extent)) {
                return false;
            }
        } else {
            uint64_t samples = 0U;
            uint64_t pixels = 0U;
            if (!checked_multiply(facts.width, facts.height, &pixels)
                || !checked_multiply(pixels, facts.channels, &samples)
                || !checked_multiply(samples,
                                     facts.bits_per_sample == 16U ? 2U : 1U,
                                     &extent)) {
                return false;
            }
        }
        if (extent > std::numeric_limits<size_t>::max() - raster_offset) {
            return false;
        }
        return raster_offset + static_cast<size_t>(extent) == bytes.size();
    }

    static bool read_plain_sample(std::span<const std::byte> bytes,
                                  size_t* offset, uint32_t maxval,
                                  uint32_t* sample) noexcept
    {
        Token token;
        uint64_t value = 0U;
        if (!read_pnm_token(bytes, offset, &token)
            || !read_decimal(bytes, token, &value) || value > maxval) {
            return false;
        }
        *sample = static_cast<uint32_t>(value);
        return true;
    }

    static bool validate_plain_bitmap(std::span<const std::byte> bytes,
                                      size_t raster_offset,
                                      uint64_t pixel_count) noexcept
    {
        size_t offset = raster_offset;
        for (uint64_t index = 0U; index < pixel_count; ++index) {
            skip_pnm_separators(bytes, &offset);
            if (offset >= bytes.size()) {
                return false;
            }
            const uint8_t value = byte_at(bytes, offset);
            if (value != static_cast<uint8_t>('0')
                && value != static_cast<uint8_t>('1')) {
                return false;
            }
            ++offset;
        }
        skip_pnm_separators(bytes, &offset);
        return offset == bytes.size();
    }

    static bool validate_plain_gray_or_rgb(
        std::span<const std::byte> bytes, size_t raster_offset,
        uint64_t sample_count, uint32_t maxval) noexcept
    {
        if (sample_count > bytes.size() - raster_offset) {
            return false;
        }
        size_t offset = raster_offset;
        uint32_t sample = 0U;
        for (uint64_t index = 0U; index < sample_count; ++index) {
            if (!read_plain_sample(bytes, &offset, maxval, &sample)) {
                return false;
            }
        }
        skip_pnm_separators(bytes, &offset);
        return offset == bytes.size();
    }

    static TransferStatus validate_spec(const TransferTargetImageSpec& spec,
                                       const RasterFacts& facts,
                                       std::string* message) noexcept
    {
        if (spec.has_photometric_interpretation
            || spec.has_planar_configuration || spec.has_compression
            || spec.has_exif_color_space) {
            set_message(message,
                        "Netpbm does not establish TIFF layout or EXIF color facts");
            return TransferStatus::Unsupported;
        }
        if (spec.has_dimensions && (spec.width == 0U || spec.height == 0U)) {
            set_message(message, "target image dimensions must be non-zero");
            return TransferStatus::InvalidArgument;
        }
        if (spec.has_orientation && spec.orientation != 1U) {
            set_message(message,
                        "target orientation conflicts with top-down Netpbm rows");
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
        if (spec.has_dimensions
            && (spec.width != facts.width || spec.height != facts.height)) {
            set_message(message,
                        "target image dimensions conflict with Netpbm dimensions");
            return TransferStatus::InvalidArgument;
        }
        if (spec.has_samples_per_pixel
            && spec.samples_per_pixel != facts.channels) {
            set_message(message,
                        "target SamplesPerPixel conflicts with Netpbm channel count");
            return TransferStatus::InvalidArgument;
        }
        const uint16_t counts[2] = { spec.bits_per_sample_count,
                                      spec.sample_format_count };
        const std::array<uint16_t, 2> actual_values { facts.bits_per_sample,
                                                       facts.sample_format };
        const std::array<const uint16_t*, 2> expected_values {
            spec.bits_per_sample.data(), spec.sample_format.data()
        };
        const char* messages[2] = {
            "target BitsPerSample conflicts with Netpbm Maxval",
            "target SampleFormat conflicts with unsigned Netpbm samples",
        };
        for (size_t field = 0U; field < 2U; ++field) {
            if (counts[field] == 0U) {
                continue;
            }
            if (counts[field] != 1U && counts[field] != facts.channels) {
                set_message(message,
                            "target per-sample fact count must be 1 or channel count");
                return TransferStatus::InvalidArgument;
            }
            for (uint16_t index = 0U; index < counts[field]; ++index) {
                const uint16_t expected = expected_values[field][index];
                if (expected == 0U) {
                    set_message(message,
                                "target sample facts must be non-zero");
                    return TransferStatus::InvalidArgument;
                }
                if (expected != actual_values[field]) {
                    set_message(message, messages[field]);
                    return TransferStatus::InvalidArgument;
                }
            }
        }
        return TransferStatus::Ok;
    }

    static TransferTargetImageSpec make_image_spec(
        const RasterFacts& facts) noexcept
    {
        TransferTargetImageSpec result;
        result.has_dimensions = true;
        result.width = facts.width;
        result.height = facts.height;
        result.has_orientation = true;
        result.orientation = 1U;
        result.has_samples_per_pixel = true;
        result.samples_per_pixel = facts.channels;
        result.bits_per_sample_count = facts.channels;
        result.sample_format_count = facts.channels;
        for (uint16_t index = 0U; index < facts.channels; ++index) {
            result.bits_per_sample[index] = facts.bits_per_sample;
            result.sample_format[index] = facts.sample_format;
        }
        return result;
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
    if (input.empty()) {
        set_message(message, "Netpbm input is empty");
        return TransferStatus::Malformed;
    }

    RasterFacts facts;
    size_t raster_offset = 0U;
    if (byte_at(input, 0U) == static_cast<uint8_t>('P')
        && input.size() > 1U
        && byte_at(input, 1U) == static_cast<uint8_t>('7')) {
        if (!parse_pam_header(input, &facts, &raster_offset)) {
            set_message(message, "PAM header is malformed or unsupported");
            return TransferStatus::Malformed;
        }
    } else {
        if (!parse_pnm_header(input, &facts, &raster_offset)) {
            set_message(message, "PBM, PGM, or PPM header is malformed");
            return TransferStatus::Malformed;
        }
    }

    uint64_t pixels = 0U;
    uint64_t samples = 0U;
    if (!checked_multiply(facts.width, facts.height, &pixels)
        || !checked_multiply(pixels, facts.channels, &samples)) {
        set_message(message, "Netpbm raster extent overflows");
        return TransferStatus::LimitExceeded;
    }
    bool extent_valid = false;
    if (facts.magic == 1U) {
        extent_valid = validate_plain_bitmap(input, raster_offset, pixels);
    } else if (facts.magic == 2U || facts.magic == 3U) {
        extent_valid = validate_plain_gray_or_rgb(input, raster_offset,
                                                  samples, facts.maxval);
    } else if (facts.magic == 4U || facts.magic == 5U || facts.magic == 6U
               || facts.magic == 7U) {
        extent_valid = validate_binary_extent(input, facts, raster_offset);
    }
    if (!extent_valid) {
        set_message(message,
                    "Netpbm raster is truncated, oversized, or has invalid samples");
        return TransferStatus::Malformed;
    }

    const TransferStatus spec_status = validate_spec(expected, facts, message);
    if (spec_status != TransferStatus::Ok) {
        return spec_status;
    }
    if (actual) {
        *actual = make_image_spec(facts);
    }
    return TransferStatus::Ok;
}

}  // namespace openmeta::netpbm_transfer_internal
