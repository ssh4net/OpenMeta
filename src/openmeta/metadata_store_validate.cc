// SPDX-License-Identifier: Apache-2.0

#include "metadata_capture_fields_internal.h"
#include "metadata_gps_fields_internal.h"
#include "metadata_learning_fields_internal.h"
#include "metadata_text_fields_internal.h"
#include "metadata_validation_options_internal.h"
#include "xmp_structure_internal.h"

#include "openmeta/validate.h"

#include "metadata_logical_field_internal.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <string_view>

namespace openmeta {
namespace {

    enum class SchemaIfd : uint8_t {
        Ifd0,
        ImageIfd,
        ExifIfd,
        GpsIfd,
        InteropIfd,
        RawIfd,
    };

    struct TagSchema final {
        SchemaIfd ifd      = SchemaIfd::Ifd0;
        uint16_t tag       = 0U;
        uint16_t type_mask = 0U;
        uint32_t min_count = 0U;
        uint32_t max_count = 0U;
        bool singleton     = true;
    };

    enum class TargetField : uint8_t {
        Width,
        Height,
        BitsPerSample,
        Compression,
        PhotometricInterpretation,
        StripOffsets,
        SamplesPerPixel,
        RowsPerStrip,
        StripByteCounts,
        PlanarConfiguration,
        JpegInterchangeFormat,
        JpegInterchangeFormatLength,
        YCbCrCoefficients,
        YCbCrSubSampling,
        YCbCrPositioning,
        ExifVersion,
        ComponentsConfiguration,
        CompressedBitsPerPixel,
        ColorSpace,
        PixelXDimension,
        PixelYDimension,
        InteroperabilityPointer,
        InteroperabilityIndex,
        Count,
    };

    static constexpr size_t kTargetFieldCount = static_cast<size_t>(
        TargetField::Count);

    struct TargetFieldState final {
        EntryId first  = kInvalidEntryId;
        EntryId second = kInvalidEntryId;
        uint32_t count = 0U;
    };

    struct TargetFieldCollection final {
        std::array<TargetFieldState, kTargetFieldCount> fields {};
        EntryId first_interop = kInvalidEntryId;
        bool has_interop      = false;
    };

    static constexpr uint16_t type_bit(uint16_t type) noexcept
    {
        return type == 129U
                   ? static_cast<uint16_t>(1U << 15U)
                   : (type <= 14U ? static_cast<uint16_t>(1U << type) : 0U);
    }

    static constexpr uint16_t kByte      = type_bit(1U);
    static constexpr uint16_t kUtf8      = type_bit(129U);
    static constexpr uint16_t kAscii     = type_bit(2U);
    static constexpr uint16_t kShort     = type_bit(3U);
    static constexpr uint16_t kLong      = type_bit(4U);
    static constexpr uint16_t kRational  = type_bit(5U);
    static constexpr uint16_t kUndefined = type_bit(7U);
    static constexpr uint16_t kSRational = type_bit(10U);

    static constexpr TagSchema kTagSchemas[] = {
        { SchemaIfd::Ifd0, 0x010EU, kAscii | kUtf8, 1U, 0U, true },
        { SchemaIfd::Ifd0, 0x013BU, kAscii | kUtf8, 1U, 0U, true },
        { SchemaIfd::Ifd0, 0x8298U, kAscii | kUtf8, 1U, 0U, true },
        { SchemaIfd::ExifIfd, 0xA430U, kAscii | kUtf8, 1U, 0U, true },
        { SchemaIfd::ExifIfd, 0xA433U, kAscii | kUtf8, 1U, 0U, true },
        { SchemaIfd::ExifIfd, 0xA434U, kAscii | kUtf8, 1U, 0U, true },
        { SchemaIfd::ExifIfd, 0xA436U, kAscii | kUtf8, 1U, 0U, true },
        { SchemaIfd::ExifIfd, 0xA437U, kAscii | kUtf8, 1U, 0U, true },
        { SchemaIfd::ExifIfd, 0xA438U, kAscii | kUtf8, 1U, 0U, true },
        { SchemaIfd::ExifIfd, 0xA439U, kAscii | kUtf8, 1U, 0U, true },
        { SchemaIfd::ExifIfd, 0xA43AU, kAscii | kUtf8, 1U, 0U, true },
        { SchemaIfd::ExifIfd, 0xA43BU, kAscii | kUtf8, 1U, 0U, true },
        { SchemaIfd::ExifIfd, 0xA43CU, kAscii | kUtf8, 1U, 0U, true },
        { SchemaIfd::ExifIfd, 0xA000U, kUndefined, 4U, 4U, true },
        { SchemaIfd::ExifIfd, 0x9286U, kUndefined, 8U, 0U, true },
        { SchemaIfd::ExifIfd, 0x9287U, kUndefined, 6U, 0U, true },

        { SchemaIfd::ImageIfd, 0x0100U, kShort | kLong, 1U, 1U, true },
        { SchemaIfd::ImageIfd, 0x0101U, kShort | kLong, 1U, 1U, true },
        { SchemaIfd::ImageIfd, 0x0102U, kShort, 1U, 0U, true },
        { SchemaIfd::ImageIfd, 0x0103U, kShort, 1U, 1U, true },
        { SchemaIfd::ImageIfd, 0x0106U, kShort, 1U, 1U, true },
        { SchemaIfd::Ifd0, 0x010FU, kAscii | kUtf8, 1U, 0U, true },
        { SchemaIfd::Ifd0, 0x0110U, kAscii | kUtf8, 1U, 0U, true },
        { SchemaIfd::ImageIfd, 0x0112U, kShort, 1U, 1U, true },
        { SchemaIfd::ImageIfd, 0x0115U, kShort, 1U, 1U, true },
        { SchemaIfd::ImageIfd, 0x011AU, kRational, 1U, 1U, true },
        { SchemaIfd::ImageIfd, 0x011BU, kRational, 1U, 1U, true },
        { SchemaIfd::ImageIfd, 0x011CU, kShort, 1U, 1U, true },
        { SchemaIfd::ImageIfd, 0x0128U, kShort, 1U, 1U, true },
        { SchemaIfd::Ifd0, 0x0131U, kAscii | kUtf8, 1U, 0U, true },
        { SchemaIfd::Ifd0, 0x0132U, kAscii, 20U, 20U, true },
        { SchemaIfd::ExifIfd, 0x829AU, kRational, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0x829DU, kRational, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0x8827U, kShort, 1U, 0U, true },
        { SchemaIfd::ExifIfd, 0x9000U, kUndefined, 4U, 4U, true },
        { SchemaIfd::ExifIfd, 0x9003U, kAscii, 20U, 20U, true },
        { SchemaIfd::ExifIfd, 0x9004U, kAscii, 20U, 20U, true },
        { SchemaIfd::ExifIfd, 0x9010U, kAscii, 7U, 7U, true },
        { SchemaIfd::ExifIfd, 0x9011U, kAscii, 7U, 7U, true },
        { SchemaIfd::ExifIfd, 0x9012U, kAscii, 7U, 7U, true },
        { SchemaIfd::ExifIfd, 0x9204U, kSRational, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0x920AU, kRational, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0xA001U, kShort, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0xA004U, kAscii, 1U, 13U, true },
        { SchemaIfd::ExifIfd, 0xA002U, kShort | kLong, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0xA003U, kShort | kLong, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0xA500U, kRational, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0x9102U, kRational, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0x9101U, kUndefined, 4U, 4U, true },
        { SchemaIfd::ExifIfd, 0xA460U, kShort, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0xA461U, kShort, 2U, 2U, true },
        { SchemaIfd::ExifIfd, 0xA462U, kUndefined, 58U, 0U, true },
        { SchemaIfd::ExifIfd, 0x8828U, kUndefined, 13U, 0U, true },
        { SchemaIfd::ExifIfd, 0xA20CU, kUndefined, 13U, 0U, true },
        { SchemaIfd::ExifIfd, 0xA302U, kUndefined, 5U, 0U, true },
        { SchemaIfd::ExifIfd, 0xA40BU, kUndefined, 8U, 0U, true },
        { SchemaIfd::ExifIfd, 0xA405U, kShort, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0xA300U, kUndefined, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0xA301U, kUndefined, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0x9400U, kSRational, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0x9401U, kRational, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0x9402U, kRational, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0x9403U, kSRational, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0x9404U, kRational, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0x9405U, kSRational, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0x8822U, kShort, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0x8824U, kAscii, 1U, 0U, true },
        { SchemaIfd::ExifIfd, 0x8830U, kShort, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0x8831U, kLong, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0x8832U, kLong, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0x8833U, kLong, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0x8834U, kLong, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0x8835U, kLong, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0x9201U, kSRational, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0x9202U, kRational, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0x9203U, kSRational, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0x9205U, kRational, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0x9206U, kRational, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0x9207U, kShort, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0x9208U, kShort, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0x9209U, kShort, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0x9214U, kShort, 2U, 4U, true },
        { SchemaIfd::ExifIfd, 0x9290U, kAscii, 1U, 0U, true },
        { SchemaIfd::ExifIfd, 0x9291U, kAscii, 1U, 0U, true },
        { SchemaIfd::ExifIfd, 0x9292U, kAscii, 1U, 0U, true },
        { SchemaIfd::ExifIfd, 0xA20BU, kRational, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0xA20EU, kRational, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0xA20FU, kRational, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0xA210U, kShort, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0xA214U, kShort, 2U, 2U, true },
        { SchemaIfd::ExifIfd, 0xA215U, kRational, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0xA217U, kShort, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0xA401U, kShort, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0xA402U, kShort, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0xA403U, kShort, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0xA404U, kRational, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0xA406U, kShort, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0xA407U, kShort, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0xA408U, kShort, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0xA409U, kShort, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0xA40AU, kShort, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0xA40CU, kShort, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0xA40DU, kShort, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0xA40EU, kUtf8, 1U, 0U, true },
        { SchemaIfd::ExifIfd, 0xA40FU, kShort, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0xA410U, kShort, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0xA411U, kShort, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0xA412U, kShort, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0xA420U, kAscii, 33U, 33U, true },
        { SchemaIfd::ExifIfd, 0xA431U, kAscii, 1U, 0U, true },
        { SchemaIfd::ExifIfd, 0xA432U, kRational, 4U, 4U, true },
        { SchemaIfd::ExifIfd, 0xA435U, kAscii, 1U, 0U, true },
        { SchemaIfd::GpsIfd, 0x0000U, kByte, 4U, 4U, true },
        { SchemaIfd::GpsIfd, 0x0001U, kAscii, 2U, 2U, true },
        { SchemaIfd::GpsIfd, 0x0002U, kRational, 3U, 3U, true },
        { SchemaIfd::GpsIfd, 0x0003U, kAscii, 2U, 2U, true },
        { SchemaIfd::GpsIfd, 0x0004U, kRational, 3U, 3U, true },
        { SchemaIfd::GpsIfd, 0x0005U, kByte, 1U, 1U, true },
        { SchemaIfd::GpsIfd, 0x0006U, kRational, 1U, 1U, true },
        { SchemaIfd::GpsIfd, 0x0007U, kRational, 3U, 3U, true },
        { SchemaIfd::GpsIfd, 0x001DU, kAscii, 11U, 11U, true },
        { SchemaIfd::GpsIfd, 0x0008U, kAscii, 1U, 0U, true },
        { SchemaIfd::GpsIfd, 0x0009U, kAscii, 2U, 2U, true },
        { SchemaIfd::GpsIfd, 0x000AU, kAscii, 2U, 2U, true },
        { SchemaIfd::GpsIfd, 0x000BU, kRational, 1U, 1U, true },
        { SchemaIfd::GpsIfd, 0x000CU, kAscii, 2U, 2U, true },
        { SchemaIfd::GpsIfd, 0x000DU, kRational, 1U, 1U, true },
        { SchemaIfd::GpsIfd, 0x000EU, kAscii, 2U, 2U, true },
        { SchemaIfd::GpsIfd, 0x000FU, kRational, 1U, 1U, true },
        { SchemaIfd::GpsIfd, 0x0010U, kAscii, 2U, 2U, true },
        { SchemaIfd::GpsIfd, 0x0011U, kRational, 1U, 1U, true },
        { SchemaIfd::GpsIfd, 0x0012U, kAscii, 1U, 0U, true },
        { SchemaIfd::GpsIfd, 0x0013U, kAscii, 2U, 2U, true },
        { SchemaIfd::GpsIfd, 0x0014U, kRational, 3U, 3U, true },
        { SchemaIfd::GpsIfd, 0x0015U, kAscii, 2U, 2U, true },
        { SchemaIfd::GpsIfd, 0x0016U, kRational, 3U, 3U, true },
        { SchemaIfd::GpsIfd, 0x0017U, kAscii, 2U, 2U, true },
        { SchemaIfd::GpsIfd, 0x0018U, kRational, 1U, 1U, true },
        { SchemaIfd::GpsIfd, 0x0019U, kAscii, 2U, 2U, true },
        { SchemaIfd::GpsIfd, 0x001AU, kRational, 1U, 1U, true },
        { SchemaIfd::GpsIfd, 0x001BU, kUndefined, 8U, 0U, true },
        { SchemaIfd::GpsIfd, 0x001CU, kUndefined, 8U, 0U, true },
        { SchemaIfd::GpsIfd, 0x001EU, kShort, 1U, 1U, true },
        { SchemaIfd::GpsIfd, 0x001FU, kRational, 1U, 1U, true },
        { SchemaIfd::InteropIfd, 0x0001U, kAscii, 1U, 0U, true },
        { SchemaIfd::InteropIfd, 0x0002U, kUndefined, 4U, 4U, true },
        { SchemaIfd::InteropIfd, 0x1000U, kAscii, 1U, 0U, true },
        { SchemaIfd::InteropIfd, 0x1001U, kShort | kLong, 1U, 1U, true },
        { SchemaIfd::InteropIfd, 0x1002U, kShort | kLong, 1U, 1U, true },
        { SchemaIfd::Ifd0, 0x8769U, kLong, 1U, 1U, true },
        { SchemaIfd::Ifd0, 0x8825U, kLong, 1U, 1U, true },
        { SchemaIfd::ExifIfd, 0xA005U, kLong, 1U, 1U, true },
        { SchemaIfd::RawIfd, 0x828DU, kShort, 2U, 2U, true },
        { SchemaIfd::RawIfd, 0x828EU, kByte, 1U, 0U, true },
        { SchemaIfd::RawIfd, 0xC612U, kByte, 4U, 4U, true },
        { SchemaIfd::RawIfd, 0xC613U, kByte, 4U, 4U, true },
        { SchemaIfd::RawIfd, 0xC616U, kByte, 1U, 0U, true },
        { SchemaIfd::RawIfd, 0xC617U, kShort, 1U, 1U, true },
        { SchemaIfd::RawIfd, 0xC618U, kShort, 1U, 0U, true },
        { SchemaIfd::RawIfd, 0xC619U, kShort, 2U, 2U, true },
        { SchemaIfd::RawIfd, 0xC61AU, kShort | kLong | kRational, 1U, 0U, true },
        { SchemaIfd::RawIfd, 0xC61DU, kShort | kLong, 1U, 0U, true },
        { SchemaIfd::RawIfd, 0xC621U, kSRational, 1U, 0U, true },
        { SchemaIfd::RawIfd, 0xC622U, kSRational, 1U, 0U, true },
        { SchemaIfd::RawIfd, 0xC623U, kSRational, 1U, 0U, true },
        { SchemaIfd::RawIfd, 0xC624U, kSRational, 1U, 0U, true },
        { SchemaIfd::RawIfd, 0xC627U, kRational, 1U, 0U, true },
        { SchemaIfd::RawIfd, 0xC628U, kRational, 1U, 0U, true },
        { SchemaIfd::RawIfd, 0xC65AU, kShort, 1U, 1U, true },
        { SchemaIfd::RawIfd, 0xC65BU, kShort, 1U, 1U, true },
        { SchemaIfd::RawIfd, 0xC714U, kSRational, 1U, 0U, true },
        { SchemaIfd::RawIfd, 0xC715U, kSRational, 1U, 0U, true },
    };

    static uint32_t element_width(MetaElementType type) noexcept
    {
        switch (type) {
        case MetaElementType::U8:
        case MetaElementType::I8: return 1U;
        case MetaElementType::U16:
        case MetaElementType::I16: return 2U;
        case MetaElementType::U32:
        case MetaElementType::I32:
        case MetaElementType::F32: return 4U;
        case MetaElementType::U64:
        case MetaElementType::I64:
        case MetaElementType::F64:
        case MetaElementType::URational:
        case MetaElementType::SRational: return 8U;
        }
        return 0U;
    }

    static uint16_t inferred_tiff_type(const MetaValue& value) noexcept
    {
        if (value.kind == MetaValueKind::Text) {
            return 2U;
        }
        if (value.kind == MetaValueKind::Bytes) {
            return 7U;
        }
        if (value.kind != MetaValueKind::Scalar
            && value.kind != MetaValueKind::Array) {
            return 0U;
        }
        switch (value.elem_type) {
        case MetaElementType::U8: return 1U;
        case MetaElementType::I8: return 6U;
        case MetaElementType::U16: return 3U;
        case MetaElementType::I16: return 8U;
        case MetaElementType::U32: return 4U;
        case MetaElementType::I32: return 9U;
        case MetaElementType::URational: return 5U;
        case MetaElementType::SRational: return 10U;
        case MetaElementType::F32: return 11U;
        case MetaElementType::F64: return 12U;
        case MetaElementType::U64:
        case MetaElementType::I64: return 0U;
        }
        return 0U;
    }

    static uint32_t inferred_tiff_count(const MetaValue& value) noexcept
    {
        if (value.kind == MetaValueKind::Text) {
            return value.count == UINT32_MAX ? UINT32_MAX : value.count + 1U;
        }
        return value.count;
    }

    static bool span_is_valid(ByteSpan span, size_t arena_size) noexcept
    {
        const size_t offset = static_cast<size_t>(span.offset);
        const size_t size   = static_cast<size_t>(span.size);
        return offset <= arena_size && size <= arena_size - offset;
    }

    static std::string_view arena_string(const ByteArena& arena,
                                         ByteSpan span) noexcept
    {
        const std::span<const std::byte> bytes = arena.span(span);
        return std::string_view(reinterpret_cast<const char*>(bytes.data()),
                                bytes.size());
    }

    static bool ascii_is_valid(std::span<const std::byte> bytes) noexcept
    {
        for (size_t i = 0U; i < bytes.size(); ++i) {
            if (std::to_integer<uint8_t>(bytes[i]) > 0x7FU) {
                return false;
            }
        }
        return true;
    }

    static bool xmp_name_start(char c) noexcept
    {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
    }

    static bool xmp_name_char(char c) noexcept
    {
        return xmp_name_start(c) || (c >= '0' && c <= '9') || c == '-'
               || c == '.';
    }

    static bool xmp_qname_is_valid(std::string_view name) noexcept
    {
        if (name.empty()) {
            return false;
        }
        size_t part_start = 0U;
        bool saw_colon    = false;
        for (size_t i = 0U; i <= name.size(); ++i) {
            if (i == name.size() || name[i] == ':') {
                if (i == part_start || !xmp_name_start(name[part_start])) {
                    return false;
                }
                for (size_t j = part_start + 1U; j < i; ++j) {
                    if (!xmp_name_char(name[j])) {
                        return false;
                    }
                }
                if (i == name.size()) {
                    return true;
                }
                if (saw_colon) {
                    return false;
                }
                saw_colon  = true;
                part_start = i + 1U;
            }
        }
        return false;
    }

    static bool xmp_selector_is_valid(std::string_view selector) noexcept
    {
        if (selector.empty()) {
            return true;
        }
        if (selector.size() < 3U || selector.front() != '['
            || selector.back() != ']') {
            return false;
        }
        const std::string_view body = selector.substr(1U, selector.size() - 2U);
        if (body.starts_with("@xml:lang=")) {
            const std::string_view lang = body.substr(10U);
            if (lang.empty()) {
                return false;
            }
            for (char c : lang) {
                if (!xmp_name_char(c)) {
                    return false;
                }
            }
            return true;
        }
        if (body.empty() || body.front() == '0') {
            return false;
        }
        for (char c : body) {
            if (c < '0' || c > '9') {
                return false;
            }
        }
        return true;
    }

    static bool xmp_property_path_is_valid(std::string_view path) noexcept
    {
        if (path.empty()) {
            return false;
        }
        size_t start = 0U;
        while (start < path.size()) {
            const size_t slash = path.find('/', start);
            const size_t end   = slash == std::string_view::npos ? path.size()
                                                                 : slash;
            const std::string_view component = path.substr(start, end - start);
            const size_t bracket             = component.find('[');
            const std::string_view name      = component.substr(0U, bracket);
            const std::string_view selector  = bracket == std::string_view::npos
                                                   ? std::string_view {}
                                                   : component.substr(bracket);
            if (!xmp_qname_is_valid(name) || !xmp_selector_is_valid(selector)) {
                return false;
            }
            if (slash == std::string_view::npos) {
                return true;
            }
            start = slash + 1U;
        }
        return false;
    }

    static bool xmp_namespace_is_valid(std::string_view uri) noexcept
    {
        if (uri.empty()) {
            return false;
        }
        for (char raw : uri) {
            const uint8_t c = static_cast<uint8_t>(raw);
            if (c < 0x20U || c > 0x7EU || c == '"' || c == '&' || c == '<'
                || c == '>') {
                return false;
            }
        }
        return true;
    }

    static bool indexed_ifd_name(std::string_view ifd,
                                 std::string_view prefix) noexcept
    {
        if (!ifd.starts_with(prefix) || ifd.size() <= prefix.size()) {
            return false;
        }
        for (size_t i = prefix.size(); i < ifd.size(); ++i) {
            if (ifd[i] < '0' || ifd[i] > '9') {
                return false;
            }
        }
        return true;
    }

    static bool ifd_name_is_raw(std::string_view ifd) noexcept
    {
        if (ifd == "ifd0") {
            return true;
        }
        return indexed_ifd_name(ifd, "subifd");
    }

    static bool ifd_name_is_image(std::string_view ifd) noexcept
    {
        return indexed_ifd_name(ifd, "ifd") || indexed_ifd_name(ifd, "subifd");
    }

    static bool schema_ifd_matches(SchemaIfd expected,
                                   std::string_view actual) noexcept
    {
        switch (expected) {
        case SchemaIfd::Ifd0: return actual == "ifd0";
        case SchemaIfd::ImageIfd: return ifd_name_is_image(actual);
        case SchemaIfd::ExifIfd: return actual == "exififd";
        case SchemaIfd::GpsIfd: return actual == "gpsifd";
        case SchemaIfd::InteropIfd: return actual == "interopifd";
        case SchemaIfd::RawIfd: return ifd_name_is_raw(actual);
        }
        return false;
    }

    static const TagSchema* find_schema(std::string_view ifd,
                                        uint16_t tag) noexcept
    {
        for (const TagSchema& schema : kTagSchemas) {
            if (schema.tag == tag && schema_ifd_matches(schema.ifd, ifd)) {
                return &schema;
            }
        }
        return nullptr;
    }

    static bool tag_known_in_other_ifd(std::string_view ifd,
                                       uint16_t tag) noexcept
    {
        const bool standard_ifd = ifd_name_is_image(ifd) || ifd == "exififd"
                                  || ifd == "gpsifd" || ifd == "interopifd";
        if (!standard_ifd) {
            return false;
        }
        for (const TagSchema& schema : kTagSchemas) {
            if (schema.tag == tag && !schema_ifd_matches(schema.ifd, ifd)) {
                return true;
            }
        }
        return false;
    }

    static void append_issue(MetadataValidationResult* out,
                             const MetadataValidationOptions& options,
                             ValidateIssueSeverity severity,
                             MetadataValidationIssueCode code, EntryId entry,
                             EntryId related, MetaKeyKind key_kind,
                             uint16_t tag) noexcept
    {
        if (!out || out->status == MetadataValidationStatus::LimitExceeded) {
            return;
        }
        if (out->issues.size() >= options.max_issues) {
            out->status = MetadataValidationStatus::LimitExceeded;
            out->error_count += 1U;
            return;
        }
        MetadataValidationIssue& issue = out->issues.emplace_back();
        issue.severity                 = severity;
        issue.code                     = code;
        issue.entry                    = entry;
        issue.related_entry            = related;
        issue.key_kind                 = key_kind;
        issue.tag                      = tag;
        if (severity == ValidateIssueSeverity::Error) {
            out->error_count += 1U;
        } else {
            out->warning_count += 1U;
        }
    }

    static bool lens_unknown_aperture_slot(const MetaStore& store,
                                           const Entry& entry,
                                           uint32_t index) noexcept
    {
        const MetaValue& value = entry.value;
        if (value.elem_type != MetaElementType::URational)
            return false;
        const bool array = value.kind == MetaValueKind::Array
                           && value.count == 4U && index >= 2U && index < 4U
                           && store.arena().span(value.data.span).size()
                                  == 4U * sizeof(URational);
        if (entry.key.kind == MetaKeyKind::ExifTag)
            return array && entry.key.data.exif_tag.tag == 0xa432U
                   && arena_string(store.arena(), entry.key.data.exif_tag.ifd)
                          == "exififd";
        if (entry.key.kind != MetaKeyKind::XmpProperty)
            return false;
        const auto ns = arena_string(store.arena(),
                                     entry.key.data.xmp_property.schema_ns);
        if (ns != "http://ns.adobe.com/exif/1.0/"
            && ns != "http://cipa.jp/exif/1.0/")
            return false;
        const auto path
            = arena_string(store.arena(),
                           entry.key.data.xmp_property.property_path);
        if (array)
            return path == "LensSpecification";
        return value.kind == MetaValueKind::Scalar && value.count == 1U
               && (path == "LensSpecification[3]"
                   || path == "LensSpecification[4]");
    }

    static void validate_rationals(const MetaStore& store, const Entry& entry,
                                   EntryId id,
                                   const MetadataValidationOptions& options,
                                   MetadataValidationResult* out) noexcept
    {
        const MetaValue& value = entry.value;
        if (value.elem_type != MetaElementType::URational
            && value.elem_type != MetaElementType::SRational) {
            return;
        }
        if (value.kind == MetaValueKind::Scalar) {
            const bool zero = value.elem_type == MetaElementType::URational
                                  ? value.data.ur.denom == 0U
                                  : value.data.sr.denom == 0;
            if (zero
                && !(value.elem_type == MetaElementType::URational
                     && value.data.ur.numer == 0U
                     && (lens_unknown_aperture_slot(store, entry, 0U)
                         || detail::composite_unknown_summary(store.arena(),
                                                              entry)))) {
                append_issue(
                    out, options, ValidateIssueSeverity::Error,
                    MetadataValidationIssueCode::RationalDenominatorZero, id,
                    kInvalidEntryId, entry.key.kind,
                    entry.key.kind == MetaKeyKind::ExifTag
                        ? entry.key.data.exif_tag.tag
                        : 0U);
            }
            return;
        }
        if (value.kind != MetaValueKind::Array) {
            return;
        }
        const std::span<const std::byte> bytes = store.arena().span(
            value.data.span);
        for (uint32_t i = 0U; i < value.count; ++i) {
            const size_t offset = static_cast<size_t>(i) * 8U + 4U;
            if (offset + 4U > bytes.size()) {
                break;
            }
            uint32_t denom = 0U;
            std::memcpy(&denom, bytes.data() + offset, sizeof(denom));
            if (denom == 0U) {
                uint32_t numer = 0U;
                std::memcpy(&numer, bytes.data() + offset - 4U, sizeof(numer));
                if (numer == 0U && lens_unknown_aperture_slot(store, entry, i))
                    continue;
                append_issue(
                    out, options, ValidateIssueSeverity::Error,
                    MetadataValidationIssueCode::RationalDenominatorZero, id,
                    kInvalidEntryId, entry.key.kind,
                    entry.key.kind == MetaKeyKind::ExifTag
                        ? entry.key.data.exif_tag.tag
                        : 0U);
                return;
            }
        }
    }

    static bool key_span_is_valid(const MetaStore& store, ByteSpan span,
                                  uint32_t max_bytes,
                                  bool require_nonempty) noexcept
    {
        return span_is_valid(span, store.arena().bytes().size())
               && (!require_nonempty || span.size != 0U)
               && span.size <= max_bytes;
    }

    static bool validate_key(const MetaStore& store, const Entry& entry,
                             EntryId id,
                             const MetadataValidationOptions& options,
                             MetadataValidationResult* out) noexcept
    {
        if (static_cast<uint8_t>(entry.key.kind)
            > static_cast<uint8_t>(MetaKeyKind::PngText)) {
            append_issue(out, options, ValidateIssueSeverity::Error,
                         MetadataValidationIssueCode::InvalidKey, id,
                         kInvalidEntryId, MetaKeyKind::ExifTag, 0U);
            return false;
        }
        bool valid = true;
        switch (entry.key.kind) {
        case MetaKeyKind::ExifTag:
            valid = key_span_is_valid(store, entry.key.data.exif_tag.ifd,
                                      options.max_key_bytes, true);
            break;
        case MetaKeyKind::ExrAttribute:
            valid = key_span_is_valid(store, entry.key.data.exr_attribute.name,
                                      options.max_key_bytes, true);
            break;
        case MetaKeyKind::XmpProperty:
            valid = key_span_is_valid(store,
                                      entry.key.data.xmp_property.schema_ns,
                                      options.max_key_bytes, true)
                    && key_span_is_valid(
                        store, entry.key.data.xmp_property.property_path,
                        options.max_key_bytes, true);
            break;
        case MetaKeyKind::PhotoshopIrbField:
            valid = key_span_is_valid(store,
                                      entry.key.data.photoshop_irb_field.field,
                                      options.max_key_bytes, false);
            break;
        case MetaKeyKind::PrintImField:
            valid = key_span_is_valid(store, entry.key.data.printim_field.field,
                                      options.max_key_bytes, false);
            break;
        case MetaKeyKind::BmffField:
            valid = key_span_is_valid(store, entry.key.data.bmff_field.field,
                                      options.max_key_bytes, false);
            break;
        case MetaKeyKind::JumbfField:
            valid = key_span_is_valid(store, entry.key.data.jumbf_field.field,
                                      options.max_key_bytes, false);
            break;
        case MetaKeyKind::JumbfCborKey:
            valid = key_span_is_valid(store, entry.key.data.jumbf_cbor_key.key,
                                      options.max_key_bytes, false);
            break;
        case MetaKeyKind::PngText:
            valid = key_span_is_valid(store, entry.key.data.png_text.keyword,
                                      options.max_key_bytes, true)
                    && key_span_is_valid(store, entry.key.data.png_text.field,
                                         options.max_key_bytes, false);
            break;
        case MetaKeyKind::Comment:
        case MetaKeyKind::IptcDataset:
        case MetaKeyKind::IccHeaderField:
        case MetaKeyKind::IccTag:
        case MetaKeyKind::PhotoshopIrb:
        case MetaKeyKind::GeotiffKey: break;
        }
        if (!valid) {
            append_issue(out, options, ValidateIssueSeverity::Error,
                         MetadataValidationIssueCode::InvalidKey, id,
                         kInvalidEntryId, entry.key.kind,
                         entry.key.kind == MetaKeyKind::ExifTag
                             ? entry.key.data.exif_tag.tag
                             : 0U);
        }
        return valid;
    }

    static void validate_origin(const MetaStore& store, const Entry& entry,
                                EntryId id,
                                const MetadataValidationOptions& options,
                                MetadataValidationResult* out) noexcept
    {
        if ((entry.origin.block != kInvalidBlockId
             && entry.origin.block >= store.block_count())
            || static_cast<uint8_t>(entry.origin.wire_type.family)
                   > static_cast<uint8_t>(WireFamily::Other)
            || (entry.origin.wire_type_name.size != 0U
                && !key_span_is_valid(store, entry.origin.wire_type_name,
                                      options.max_key_bytes, false))) {
            append_issue(out, options, ValidateIssueSeverity::Error,
                         MetadataValidationIssueCode::InvalidOrigin, id,
                         kInvalidEntryId, entry.key.kind,
                         entry.key.kind == MetaKeyKind::ExifTag
                             ? entry.key.data.exif_tag.tag
                             : 0U);
        }
    }

    static void validate_value(const MetaStore& store, const Entry& entry,
                               EntryId id,
                               const MetadataValidationOptions& options,
                               MetadataValidationResult* out) noexcept
    {
        const MetaValue& value = entry.value;
        if (static_cast<uint8_t>(value.kind)
                > static_cast<uint8_t>(MetaValueKind::Text)
            || static_cast<uint8_t>(value.elem_type)
                   > static_cast<uint8_t>(MetaElementType::SRational)
            || static_cast<uint8_t>(value.text_encoding)
                   > static_cast<uint8_t>(TextEncoding::Utf16BE)) {
            append_issue(out, options, ValidateIssueSeverity::Error,
                         MetadataValidationIssueCode::InvalidValueShape, id,
                         kInvalidEntryId, entry.key.kind, 0U);
            return;
        }
        bool shape_valid = true;
        switch (value.kind) {
        case MetaValueKind::Empty: shape_valid = value.count == 0U; break;
        case MetaValueKind::Scalar: shape_valid = value.count == 1U; break;
        case MetaValueKind::Array: {
            const uint32_t width = element_width(value.elem_type);
            shape_valid          = width != 0U
                          && span_is_valid(value.data.span,
                                           store.arena().bytes().size())
                          && static_cast<uint64_t>(value.count) * width
                                 == value.data.span.size;
            break;
        }
        case MetaValueKind::Bytes:
        case MetaValueKind::Text:
            shape_valid = span_is_valid(value.data.span,
                                        store.arena().bytes().size())
                          && value.count == value.data.span.size;
            break;
        }
        if (!shape_valid) {
            append_issue(out, options, ValidateIssueSeverity::Error,
                         MetadataValidationIssueCode::InvalidValueShape, id,
                         kInvalidEntryId, entry.key.kind, 0U);
            return;
        }
        if ((value.kind == MetaValueKind::Array
             || value.kind == MetaValueKind::Bytes
             || value.kind == MetaValueKind::Text)
            && value.data.span.size > options.max_value_bytes) {
            append_issue(out, options, ValidateIssueSeverity::Error,
                         MetadataValidationIssueCode::ValueLimitExceeded, id,
                         kInvalidEntryId, entry.key.kind, 0U);
            out->status = MetadataValidationStatus::LimitExceeded;
            return;
        }

        if (value.kind == MetaValueKind::Scalar) {
            bool in_range = true;
            switch (value.elem_type) {
            case MetaElementType::U8:
                in_range = value.data.u64
                           <= std::numeric_limits<uint8_t>::max();
                break;
            case MetaElementType::I8:
                in_range = value.data.i64 >= std::numeric_limits<int8_t>::min()
                           && value.data.i64
                                  <= std::numeric_limits<int8_t>::max();
                break;
            case MetaElementType::U16:
                in_range = value.data.u64
                           <= std::numeric_limits<uint16_t>::max();
                break;
            case MetaElementType::I16:
                in_range = value.data.i64 >= std::numeric_limits<int16_t>::min()
                           && value.data.i64
                                  <= std::numeric_limits<int16_t>::max();
                break;
            case MetaElementType::U32:
                in_range = value.data.u64
                           <= std::numeric_limits<uint32_t>::max();
                break;
            case MetaElementType::I32:
                in_range = value.data.i64 >= std::numeric_limits<int32_t>::min()
                           && value.data.i64
                                  <= std::numeric_limits<int32_t>::max();
                break;
            default: break;
            }
            if (!in_range) {
                append_issue(out, options, ValidateIssueSeverity::Error,
                             MetadataValidationIssueCode::ScalarOutOfRange, id,
                             kInvalidEntryId, entry.key.kind, 0U);
            }
        }
        validate_rationals(store, entry, id, options, out);
    }

    static void validate_exif_entry(const MetaStore& store, const Entry& entry,
                                    EntryId id,
                                    const MetadataValidationOptions& options,
                                    MetadataValidationResult* out) noexcept
    {
        const ByteSpan ifd_span = entry.key.data.exif_tag.ifd;
        if (!span_is_valid(ifd_span, store.arena().bytes().size())
            || ifd_span.size == 0U || ifd_span.size > options.max_key_bytes) {
            append_issue(out, options, ValidateIssueSeverity::Error,
                         MetadataValidationIssueCode::InvalidKey, id,
                         kInvalidEntryId, entry.key.kind,
                         entry.key.data.exif_tag.tag);
            return;
        }
        const std::string_view ifd = arena_string(store.arena(), ifd_span);
        const uint16_t tag         = entry.key.data.exif_tag.tag;
        const uint16_t inferred
            = entry.value.kind == MetaValueKind::Text
                  ? detail::exif_text_wire_type(store.arena(), entry)
                  : inferred_tiff_type(entry.value);
        uint16_t type  = inferred;
        uint32_t count = inferred_tiff_count(entry.value);
        if (inferred == 129U && entry.value.kind == MetaValueKind::Text) {
            std::string_view text;
            if (detail::exif_text_view(store.arena(), entry.value, true,
                                       &text)) {
                // The UTF-8 serializer retains exactly one wire terminator.
                count = text.size() >= UINT32_MAX
                            ? UINT32_MAX
                            : static_cast<uint32_t>(text.size()) + 1U;
            }
        }
        if (ifd == "exififd" && tag == 0xA420U
            && entry.value.kind == MetaValueKind::Text
            && entry.value.count == 33U
            && detail::standard_capture_value_valid(store.arena(), tag,
                                                    entry.value, entry.flags)) {
            count = 33U;
        }

        if (options.validate_wire_hints) {
            if (entry.origin.wire_type.family == WireFamily::Tiff) {
                const uint16_t hinted = entry.origin.wire_type.code;
                if (hinted == 0U || (hinted > 12U && hinted != 129U)
                    || (hinted != inferred
                        && !(entry.value.kind == MetaValueKind::Bytes
                             && (hinted == 1U || hinted == 6U
                                 || hinted == 7U)))) {
                    append_issue(out, options, ValidateIssueSeverity::Error,
                                 MetadataValidationIssueCode::InvalidWireType,
                                 id, kInvalidEntryId, entry.key.kind, tag);
                } else {
                    type = hinted;
                }
                if (entry.origin.wire_count != 0U
                    && entry.origin.wire_count != count) {
                    append_issue(out, options, ValidateIssueSeverity::Error,
                                 MetadataValidationIssueCode::InvalidWireCount,
                                 id, kInvalidEntryId, entry.key.kind, tag);
                }
            } else if (entry.origin.wire_type.family == WireFamily::None
                       && (entry.origin.wire_type.code != 0U
                           || entry.origin.wire_count != 0U)) {
                append_issue(out, options, ValidateIssueSeverity::Error,
                             MetadataValidationIssueCode::InvalidWireType, id,
                             kInvalidEntryId, entry.key.kind, tag);
            }
        }

        if (!options.validate_schema) {
            return;
        }
        const TagSchema* schema = find_schema(ifd, tag);
        if (!schema) {
            if (tag_known_in_other_ifd(ifd, tag)) {
                append_issue(out, options, ValidateIssueSeverity::Error,
                             MetadataValidationIssueCode::WrongIfd, id,
                             kInvalidEntryId, entry.key.kind, tag);
            } else if (options.unknown_exif_tags
                       != MetadataUnknownTagPolicy::Allow) {
                const ValidateIssueSeverity severity
                    = options.unknown_exif_tags
                              == MetadataUnknownTagPolicy::Error
                          ? ValidateIssueSeverity::Error
                          : ValidateIssueSeverity::Warning;
                append_issue(out, options, severity,
                             MetadataValidationIssueCode::UnknownExifTag, id,
                             kInvalidEntryId, entry.key.kind, tag);
            }
            return;
        }
        if (type == 0U || (schema->type_mask & type_bit(type)) == 0U) {
            append_issue(out, options, ValidateIssueSeverity::Error,
                         MetadataValidationIssueCode::WrongType, id,
                         kInvalidEntryId, entry.key.kind, tag);
        }
        if (count < schema->min_count
            || (schema->max_count != 0U && count > schema->max_count)) {
            append_issue(out, options, ValidateIssueSeverity::Error,
                         MetadataValidationIssueCode::WrongCount, id,
                         kInvalidEntryId, entry.key.kind, tag);
        }
        if ((schema->type_mask & type_bit(type)) != 0U
            && count >= schema->min_count
            && (schema->max_count == 0U || count <= schema->max_count)
            && ((ifd == "exififd"
                 && !detail::standard_capture_value_valid(
                     store.arena(), tag, entry.value, entry.flags))
                || (ifd == "gpsifd"
                    && !detail::gps_field_value_valid(store.arena(), tag,
                                                      entry.value)))) {
            const MetadataValidationIssueCode code
                = type == 2U ? MetadataValidationIssueCode::InvalidText
                  : detail::capture_enum_tag(tag) || tag == 0x001eU
                      ? MetadataValidationIssueCode::ScalarOutOfRange
                      : MetadataValidationIssueCode::InvalidValueShape;
            append_issue(out, options, ValidateIssueSeverity::Error, code, id,
                         kInvalidEntryId, entry.key.kind, tag);
        }
        if (ifd == "exififd" && tag == 0x829DU && type == 5U && count == 1U
            && !detail::exif_fnumber_valid(store.arena(), entry.value)) {
            append_issue(out, options, ValidateIssueSeverity::Error,
                         MetadataValidationIssueCode::ScalarOutOfRange, id,
                         kInvalidEntryId, entry.key.kind, tag);
        }
        if (ifd == "exififd" && detail::additional_capture_tag(tag)
            && (schema->type_mask & type_bit(type)) != 0U && count == 1U
            && !detail::additional_capture_value_valid(store.arena(), tag,
                                                       entry.value)) {
            append_issue(out, options, ValidateIssueSeverity::Error,
                         MetadataValidationIssueCode::ScalarOutOfRange, id,
                         kInvalidEntryId, entry.key.kind, tag);
        }
        if (ifd == "exififd"
            && ((detail::structured_capture_tag(tag)
                 && !detail::structured_capture_value_valid(
                     store.arena(), tag, entry.value, entry.flags))
                || (detail::encoding_tag(tag)
                    && !detail::encoding_value_valid(store.arena(), tag,
                                                     entry.value))
                || (detail::composite_tag(tag)
                    && !detail::composite_value_valid(
                        store.arena(), tag, entry.value, entry.flags)))) {
            append_issue(out, options, ValidateIssueSeverity::Error,
                         MetadataValidationIssueCode::InvalidValueShape, id,
                         kInvalidEntryId, entry.key.kind, tag);
        }
        if (ifd == "exififd" && (tag == 0x9000U || tag == 0xa000U)) {
            uint32_t version = 0U;
            if (!detail::exif_version_value(store.arena(), entry.value, tag,
                                            &version))
                append_issue(out, options, ValidateIssueSeverity::Error,
                             MetadataValidationIssueCode::InvalidValueShape, id,
                             kInvalidEntryId, entry.key.kind, tag);
        }
        if (type == 129U || detail::exif_utf8_tag(ifd, tag)) {
            std::string_view text;
            if (!detail::exif_text_view(store.arena(), entry.value, true, &text)
                || (type == 129U
                    && entry.value.text_encoding != TextEncoding::Utf8))
                append_issue(out, options, ValidateIssueSeverity::Error,
                             MetadataValidationIssueCode::InvalidText, id,
                             kInvalidEntryId, entry.key.kind, tag);
        }
        if (type == 2U && entry.value.kind == MetaValueKind::Text) {
            const std::span<const std::byte> text = store.arena().span(
                entry.value.data.span);
            if (!ascii_is_valid(text)) {
                append_issue(out, options, ValidateIssueSeverity::Error,
                             MetadataValidationIssueCode::InvalidText, id,
                             kInvalidEntryId, entry.key.kind, tag);
            }
        }
    }

    static void validate_xmp_entry(const MetaStore& store, const Entry& entry,
                                   EntryId id,
                                   const MetadataValidationOptions& options,
                                   MetadataValidationResult* out) noexcept
    {
        const ByteSpan ns_span   = entry.key.data.xmp_property.schema_ns;
        const ByteSpan path_span = entry.key.data.xmp_property.property_path;
        if (!span_is_valid(ns_span, store.arena().bytes().size())
            || ns_span.size == 0U || ns_span.size > options.max_key_bytes) {
            append_issue(out, options, ValidateIssueSeverity::Error,
                         MetadataValidationIssueCode::InvalidXmpNamespace, id,
                         kInvalidEntryId, entry.key.kind, 0U);
        } else if (!xmp_namespace_is_valid(
                       arena_string(store.arena(), ns_span))) {
            append_issue(out, options, ValidateIssueSeverity::Error,
                         MetadataValidationIssueCode::InvalidXmpNamespace, id,
                         kInvalidEntryId, entry.key.kind, 0U);
        }
        bool path_valid = false;
        if (span_is_valid(path_span, store.arena().bytes().size())
            && path_span.size != 0U
            && path_span.size <= options.max_key_bytes) {
            const std::string_view path = arena_string(store.arena(),
                                                       path_span);
            path_valid                  = xmp_property_path_is_valid(path);
            if (!path_valid
                && detail::xmp_structure_namespace_is_custom(
                    arena_string(store.arena(), ns_span))) {
                detail::XmpStructurePath parsed;
                path_valid = detail::xmp_structure_parse_path(path, 8U, 65535U,
                                                              &parsed);
            }
        }
        if (!path_valid) {
            append_issue(out, options, ValidateIssueSeverity::Error,
                         MetadataValidationIssueCode::InvalidXmpPropertyPath,
                         id, kInvalidEntryId, entry.key.kind, 0U);
        }
        if (entry.origin.wire_type.family == WireFamily::Other
            && detail::xmp_structure_wire_code_reserved(
                entry.origin.wire_type.code)
            && (!detail::xmp_container_entry_shape_is_valid(entry)
                || !detail::xmp_structure_namespace_is_custom(
                    arena_string(store.arena(), ns_span)))) {
            append_issue(out, options, ValidateIssueSeverity::Error,
                         MetadataValidationIssueCode::InvalidXmpStructure, id,
                         kInvalidEntryId, entry.key.kind, 0U);
        }
        if (entry.value.kind == MetaValueKind::Text) {
            const std::span<const std::byte> bytes = store.arena().span(
                entry.value.data.span);
            const std::string_view text(reinterpret_cast<const char*>(
                                            bytes.data()),
                                        bytes.size());
            if ((entry.value.text_encoding != TextEncoding::Utf8
                 && entry.value.text_encoding != TextEncoding::Ascii)
                || !detail::metadata_logical_text_is_valid(text)) {
                append_issue(out, options, ValidateIssueSeverity::Error,
                             MetadataValidationIssueCode::InvalidText, id,
                             kInvalidEntryId, entry.key.kind, 0U);
            }
        }
    }

    static void validate_iptc_entry(const Entry& entry, EntryId id,
                                    const MetadataValidationOptions& options,
                                    MetadataValidationResult* out) noexcept
    {
        if (entry.key.data.iptc_dataset.record > 255U
            || entry.key.data.iptc_dataset.dataset > 255U) {
            append_issue(out, options, ValidateIssueSeverity::Error,
                         MetadataValidationIssueCode::InvalidKey, id,
                         kInvalidEntryId, entry.key.kind, 0U);
        }
    }

    static void validate_one(const MetaStore& store, EntryId id,
                             const MetadataValidationOptions& options,
                             MetadataValidationResult* out) noexcept
    {
        const Entry& entry = store.entry(id);
        out->entries_checked += 1U;
        if (!validate_key(store, entry, id, options, out)) {
            return;
        }
        validate_origin(store, entry, id, options, out);
        if (any(entry.flags, EntryFlags::Deleted)) {
            return;
        }
        validate_value(store, entry, id, options, out);
        switch (entry.key.kind) {
        case MetaKeyKind::ExifTag:
            validate_exif_entry(store, entry, id, options, out);
            break;
        case MetaKeyKind::XmpProperty:
            validate_xmp_entry(store, entry, id, options, out);
            break;
        case MetaKeyKind::IptcDataset:
            validate_iptc_entry(entry, id, options, out);
            break;
        default: break;
        }
    }

    static bool entry_u64(const Entry& entry, uint64_t* out) noexcept
    {
        if (!out || entry.value.kind != MetaValueKind::Scalar) {
            return false;
        }
        switch (entry.value.elem_type) {
        case MetaElementType::U8:
        case MetaElementType::U16:
        case MetaElementType::U32:
        case MetaElementType::U64: *out = entry.value.data.u64; return true;
        default: return false;
        }
    }

    static EntryId first_exif(const MetaStore& store, std::string_view ifd,
                              uint16_t tag) noexcept
    {
        MetaKeyView key;
        key.kind                           = MetaKeyKind::ExifTag;
        key.data.exif_tag.ifd              = ifd;
        key.data.exif_tag.tag              = tag;
        const std::span<const EntryId> ids = store.find_all(key);
        return ids.empty() ? kInvalidEntryId : ids.front();
    }

    static void
    validate_context_dimension(const MetaStore& store, EntryId id,
                               uint32_t expected,
                               const MetadataValidationOptions& options,
                               MetadataValidationResult* out) noexcept
    {
        if (id == kInvalidEntryId) {
            return;
        }
        uint64_t actual = 0U;
        if (entry_u64(store.entry(id), &actual) && actual != expected) {
            append_issue(out, options, ValidateIssueSeverity::Error,
                         MetadataValidationIssueCode::ImageContextMismatch, id,
                         kInvalidEntryId, MetaKeyKind::ExifTag,
                         store.entry(id).key.data.exif_tag.tag);
        }
    }

    static void validate_image_context(const MetaStore& store,
                                       const MetadataValidationOptions& options,
                                       MetadataValidationResult* out) noexcept
    {
        if (options.context.has_dimensions) {
            validate_context_dimension(store,
                                       first_exif(store, "ifd0", 0x0100U),
                                       options.context.width, options, out);
            validate_context_dimension(store,
                                       first_exif(store, "ifd0", 0x0101U),
                                       options.context.height, options, out);
            validate_context_dimension(store,
                                       first_exif(store, "exififd", 0xA002U),
                                       options.context.width, options, out);
            validate_context_dimension(store,
                                       first_exif(store, "exififd", 0xA003U),
                                       options.context.height, options, out);
        }
        if (options.context.has_samples_per_pixel) {
            validate_context_dimension(store,
                                       first_exif(store, "ifd0", 0x0115U),
                                       options.context.samples_per_pixel,
                                       options, out);
        }

        const EntryId cfa_dim = first_exif(store, "ifd0", 0x828DU);
        const EntryId cfa     = first_exif(store, "ifd0", 0x828EU);
        if (cfa_dim != kInvalidEntryId && cfa != kInvalidEntryId) {
            const Entry& dim_entry                     = store.entry(cfa_dim);
            const Entry& cfa_entry                     = store.entry(cfa);
            const std::span<const std::byte> dim_bytes = store.arena().span(
                dim_entry.value.data.span);
            if (dim_entry.value.kind == MetaValueKind::Array
                && dim_entry.value.elem_type == MetaElementType::U16
                && dim_entry.value.count == 2U && dim_bytes.size() == 4U) {
                uint16_t rows = 0U;
                uint16_t cols = 0U;
                std::memcpy(&rows, dim_bytes.data(), sizeof(rows));
                std::memcpy(&cols, dim_bytes.data() + 2U, sizeof(cols));
                const uint64_t expected = static_cast<uint64_t>(rows) * cols;
                if (rows == 0U || cols == 0U
                    || cfa_entry.value.count != expected) {
                    append_issue(
                        out, options, ValidateIssueSeverity::Error,
                        MetadataValidationIssueCode::InconsistentRelatedEntries,
                        cfa, cfa_dim, MetaKeyKind::ExifTag, 0x828EU);
                }
            }
        }

        if (options.context.has_color_planes) {
            const uint32_t color_planes = options.context.color_planes;
            const uint32_t matrix_count
                = static_cast<uint32_t>(options.context.color_planes) * 3U;
            static constexpr uint16_t kMatrixTags[] = {
                0xC621U,
                0xC622U,
                0xC714U,
                0xC715U,
            };
            for (uint16_t tag : kMatrixTags) {
                const EntryId id = first_exif(store, "ifd0", tag);
                if (id != kInvalidEntryId
                    && store.entry(id).value.count != matrix_count) {
                    append_issue(
                        out, options, ValidateIssueSeverity::Error,
                        MetadataValidationIssueCode::ImageContextMismatch, id,
                        kInvalidEntryId, MetaKeyKind::ExifTag, tag);
                }
            }
            const uint32_t calibration_count = color_planes * color_planes;
            static constexpr uint16_t kCalibrationTags[] = {
                0xC623U,
                0xC624U,
            };
            for (uint16_t tag : kCalibrationTags) {
                const EntryId id = first_exif(store, "ifd0", tag);
                if (id != kInvalidEntryId
                    && store.entry(id).value.count != calibration_count) {
                    append_issue(
                        out, options, ValidateIssueSeverity::Error,
                        MetadataValidationIssueCode::ImageContextMismatch, id,
                        kInvalidEntryId, MetaKeyKind::ExifTag, tag);
                }
            }
            static constexpr uint16_t kColorVectorTags[] = {
                0xC616U,
                0xC627U,
                0xC628U,
            };
            for (uint16_t tag : kColorVectorTags) {
                const EntryId id = first_exif(store, "ifd0", tag);
                if (id != kInvalidEntryId
                    && store.entry(id).value.count != color_planes) {
                    append_issue(
                        out, options, ValidateIssueSeverity::Error,
                        MetadataValidationIssueCode::ImageContextMismatch, id,
                        kInvalidEntryId, MetaKeyKind::ExifTag, tag);
                }
            }
        }
    }

    static TargetField target_field_for(std::string_view ifd,
                                        uint16_t tag) noexcept
    {
        if (ifd == "ifd0") {
            switch (tag) {
            case 0x0100U: return TargetField::Width;
            case 0x0101U: return TargetField::Height;
            case 0x0102U: return TargetField::BitsPerSample;
            case 0x0103U: return TargetField::Compression;
            case 0x0106U: return TargetField::PhotometricInterpretation;
            case 0x0111U: return TargetField::StripOffsets;
            case 0x0115U: return TargetField::SamplesPerPixel;
            case 0x0116U: return TargetField::RowsPerStrip;
            case 0x0117U: return TargetField::StripByteCounts;
            case 0x011cU: return TargetField::PlanarConfiguration;
            case 0x0201U: return TargetField::JpegInterchangeFormat;
            case 0x0202U: return TargetField::JpegInterchangeFormatLength;
            case 0x0211U: return TargetField::YCbCrCoefficients;
            case 0x0212U: return TargetField::YCbCrSubSampling;
            case 0x0213U: return TargetField::YCbCrPositioning;
            default: break;
            }
        } else if (ifd == "exififd") {
            switch (tag) {
            case 0x9000U: return TargetField::ExifVersion;
            case 0x9101U: return TargetField::ComponentsConfiguration;
            case 0x9102U: return TargetField::CompressedBitsPerPixel;
            case 0xa001U: return TargetField::ColorSpace;
            case 0xa002U: return TargetField::PixelXDimension;
            case 0xa003U: return TargetField::PixelYDimension;
            case 0xa005U: return TargetField::InteroperabilityPointer;
            default: break;
            }
        } else if (ifd == "interopifd") {
            if (tag == 0x0001U) {
                return TargetField::InteroperabilityIndex;
            }
        }
        return TargetField::Count;
    }

    static void collect_target_fields(const MetaStore& store,
                                      const MetadataValidationOptions& options,
                                      TargetFieldCollection* out) noexcept
    {
        if (!out) {
            return;
        }
        for (EntryId id = 0U; id < store.entries().size(); ++id) {
            const Entry& entry = store.entry(id);
            if (entry.key.kind != MetaKeyKind::ExifTag
                || any(entry.flags, EntryFlags::Deleted)) {
                continue;
            }
            const ByteSpan ifd_span = entry.key.data.exif_tag.ifd;
            if (!span_is_valid(ifd_span, store.arena().bytes().size())
                || ifd_span.size == 0U
                || ifd_span.size > options.max_key_bytes) {
                continue;
            }
            const std::string_view ifd = arena_string(store.arena(), ifd_span);
            if (ifd == "interopifd") {
                out->has_interop = true;
                if (out->first_interop == kInvalidEntryId) {
                    out->first_interop = id;
                }
            }
            const TargetField field
                = target_field_for(ifd, entry.key.data.exif_tag.tag);
            if (field == TargetField::Count) {
                continue;
            }
            TargetFieldState& state = out->fields[static_cast<size_t>(field)];
            if (state.count == 0U) {
                state.first = id;
            } else if (state.count == 1U) {
                state.second = id;
            }
            if (state.count != UINT32_MAX) {
                state.count += 1U;
            }
            if (field == TargetField::InteroperabilityPointer) {
                out->has_interop = true;
                if (out->first_interop == kInvalidEntryId) {
                    out->first_interop = id;
                }
            }
        }
    }

    static void target_issue(const MetadataValidationOptions& options,
                             MetadataValidationResult* out,
                             MetadataValidationIssueCode code, EntryId entry,
                             EntryId related, uint16_t tag) noexcept
    {
        append_issue(out, options, ValidateIssueSeverity::Error, code, entry,
                     related, MetaKeyKind::ExifTag, tag);
    }

    static void
    target_context_conflict(const MetadataValidationOptions& options,
                            MetadataValidationResult* out, EntryId entry,
                            EntryId related = kInvalidEntryId,
                            uint16_t tag    = 0U) noexcept
    {
        target_issue(options, out,
                     MetadataValidationIssueCode::TargetProfileContextConflict,
                     entry, related, tag);
    }

    static EntryId
    target_required_entry(const TargetFieldCollection& fields,
                          TargetField field, uint16_t tag,
                          const MetadataValidationOptions& options,
                          MetadataValidationResult* out) noexcept
    {
        const TargetFieldState& state
            = fields.fields[static_cast<size_t>(field)];
        if (state.count == 0U) {
            target_issue(
                options, out,
                MetadataValidationIssueCode::TargetProfileMissingRequiredField,
                kInvalidEntryId, kInvalidEntryId, tag);
            return kInvalidEntryId;
        }
        if (state.count != 1U) {
            target_context_conflict(options, out, state.first, state.second,
                                    tag);
            return kInvalidEntryId;
        }
        return state.first;
    }

    static EntryId
    target_optional_entry(const TargetFieldCollection& fields,
                          TargetField field, uint16_t tag,
                          const MetadataValidationOptions& options,
                          MetadataValidationResult* out) noexcept
    {
        const TargetFieldState& state
            = fields.fields[static_cast<size_t>(field)];
        if (state.count == 0U) {
            return kInvalidEntryId;
        }
        if (state.count != 1U) {
            target_context_conflict(options, out, state.first, state.second,
                                    tag);
            return kInvalidEntryId;
        }
        return state.first;
    }

    static void target_forbid_field(const TargetFieldCollection& fields,
                                    TargetField field, uint16_t tag,
                                    const MetadataValidationOptions& options,
                                    MetadataValidationResult* out) noexcept
    {
        const TargetFieldState& state
            = fields.fields[static_cast<size_t>(field)];
        if (state.count == 0U) {
            return;
        }
        target_issue(options, out,
                     MetadataValidationIssueCode::TargetProfileForbiddenField,
                     state.first, kInvalidEntryId, tag);
        if (state.second != kInvalidEntryId) {
            target_issue(
                options, out,
                MetadataValidationIssueCode::TargetProfileForbiddenField,
                state.second, state.first, tag);
        }
    }

    static uint8_t target_unsigned_type_mask(MetaElementType type) noexcept
    {
        switch (type) {
        case MetaElementType::U16: return 1U;
        case MetaElementType::U32: return 2U;
        default: return 0U;
        }
    }

    static uint32_t target_unsigned_width(MetaElementType type) noexcept
    {
        switch (type) {
        case MetaElementType::U16: return 2U;
        case MetaElementType::U32: return 4U;
        default: return 0U;
        }
    }

    static bool target_unsigned_shape(const MetaStore& store,
                                      const Entry& entry, uint8_t type_mask,
                                      uint32_t count) noexcept
    {
        if (any(entry.flags, EntryFlags::Truncated | EntryFlags::Unreadable)
            || entry.value.count != count
            || (target_unsigned_type_mask(entry.value.elem_type) & type_mask)
                   == 0U) {
            return false;
        }
        if (entry.value.kind == MetaValueKind::Scalar) {
            return count == 1U;
        }
        if (entry.value.kind != MetaValueKind::Array) {
            return false;
        }
        const uint32_t width = target_unsigned_width(entry.value.elem_type);
        return width != 0U
               && span_is_valid(entry.value.data.span,
                                store.arena().bytes().size())
               && static_cast<uint64_t>(entry.value.count) * width
                      == entry.value.data.span.size;
    }

    static bool target_unsigned_at(const MetaStore& store, const Entry& entry,
                                   uint32_t index, uint64_t* out) noexcept
    {
        if (!out
            || any(entry.flags, EntryFlags::Truncated | EntryFlags::Unreadable)
            || target_unsigned_type_mask(entry.value.elem_type) == 0U) {
            return false;
        }
        if (entry.value.kind == MetaValueKind::Scalar) {
            if (index != 0U || entry.value.count != 1U) {
                return false;
            }
            *out = entry.value.data.u64;
            return entry.value.elem_type == MetaElementType::U16
                       ? *out <= UINT16_MAX
                       : *out <= UINT32_MAX;
        }
        if (entry.value.kind != MetaValueKind::Array
            || index >= entry.value.count) {
            return false;
        }
        const uint32_t width = target_unsigned_width(entry.value.elem_type);
        if (width == 0U
            || !span_is_valid(entry.value.data.span,
                              store.arena().bytes().size())
            || static_cast<uint64_t>(entry.value.count) * width
                   != entry.value.data.span.size) {
            return false;
        }
        const std::span<const std::byte> bytes = store.arena().span(
            entry.value.data.span);
        const size_t offset = static_cast<size_t>(index) * width;
        if (entry.value.elem_type == MetaElementType::U16) {
            uint16_t value = 0U;
            std::memcpy(&value, bytes.data() + offset, sizeof(value));
            *out = value;
            return true;
        }
        uint32_t value = 0U;
        std::memcpy(&value, bytes.data() + offset, sizeof(value));
        *out = value;
        return true;
    }

    static bool target_bytes_value(const MetaStore& store, const Entry& entry,
                                   uint32_t count,
                                   std::span<const std::byte>* out) noexcept
    {
        if (!out
            || any(entry.flags, EntryFlags::Truncated | EntryFlags::Unreadable)
            || entry.value.kind != MetaValueKind::Bytes
            || entry.value.count != count || entry.value.data.span.size != count
            || !span_is_valid(entry.value.data.span,
                              store.arena().bytes().size())) {
            return false;
        }
        *out = store.arena().span(entry.value.data.span);
        return out->size() == count;
    }

    static bool target_text_value(const MetaStore& store, const Entry& entry,
                                  std::string_view* out) noexcept
    {
        return out
               && !any(entry.flags,
                       EntryFlags::Truncated | EntryFlags::Unreadable)
               && entry.value.kind == MetaValueKind::Text
               && entry.value.text_encoding == TextEncoding::Ascii
               && entry.value.count == entry.value.data.span.size
               && span_is_valid(entry.value.data.span,
                                store.arena().bytes().size())
               && detail::exif_text_view(store.arena(), entry.value, true, out);
    }

    static void
    target_validate_wire_consistency(const MetaStore& store, EntryId id,
                                     const MetadataValidationOptions& options,
                                     MetadataValidationResult* out) noexcept
    {
        if (id == kInvalidEntryId) {
            return;
        }
        const Entry& entry      = store.entry(id);
        const WireType wire     = entry.origin.wire_type;
        uint32_t expected_count = inferred_tiff_count(entry.value);
        if (entry.key.kind == MetaKeyKind::ExifTag
            && entry.key.data.exif_tag.tag == 0x0001U
            && arena_string(store.arena(), entry.key.data.exif_tag.ifd)
                   == "interopifd") {
            std::string_view text;
            if (target_text_value(store, entry, &text)) {
                expected_count = text.size() >= UINT32_MAX
                                     ? UINT32_MAX
                                     : static_cast<uint32_t>(text.size()) + 1U;
            }
        }
        const uint16_t expected_type = inferred_tiff_type(entry.value);
        if (options.validate_wire_hints
            && (options.validate_schema || wire.family != WireFamily::Tiff
                || entry.value.kind != MetaValueKind::Bytes
                || wire.code == expected_type)) {
            return;
        }
        bool valid = true;
        if (wire.family == WireFamily::Tiff) {
            valid = expected_type != 0U && wire.code == expected_type
                    && (entry.origin.wire_count == 0U
                        || entry.origin.wire_count == expected_count);
        } else if (wire.family == WireFamily::None) {
            valid = wire.code == 0U && entry.origin.wire_count == 0U;
        }
        if (!valid) {
            target_context_conflict(options, out, id, kInvalidEntryId,
                                    entry.key.data.exif_tag.tag);
        }
    }

    static bool target_rational_shape(const MetaStore& store,
                                      const Entry& entry,
                                      uint32_t count) noexcept
    {
        if (any(entry.flags, EntryFlags::Truncated | EntryFlags::Unreadable)
            || entry.value.count != count
            || entry.value.elem_type != MetaElementType::URational) {
            return false;
        }
        if (entry.value.kind == MetaValueKind::Scalar) {
            return count == 1U;
        }
        return entry.value.kind == MetaValueKind::Array
               && span_is_valid(entry.value.data.span,
                                store.arena().bytes().size())
               && static_cast<uint64_t>(count) * sizeof(URational)
                      == entry.value.data.span.size;
    }

    static void target_check_shape(EntryId id, bool valid, uint16_t tag,
                                   const MetadataValidationOptions& options,
                                   MetadataValidationResult* out) noexcept
    {
        if (id != kInvalidEntryId && !valid) {
            target_context_conflict(options, out, id, kInvalidEntryId, tag);
        }
    }

    static const char*
    target_interop_code(MetadataTargetInteropIndex index) noexcept
    {
        switch (index) {
        case MetadataTargetInteropIndex::R98: return "R98";
        case MetadataTargetInteropIndex::R03: return "R03";
        case MetadataTargetInteropIndex::THM: return "THM";
        case MetadataTargetInteropIndex::Unspecified: break;
        }
        return "";
    }

    static EntryId target_required_unsigned_scalar(
        const MetaStore& store, const TargetFieldCollection& fields,
        TargetField field, uint16_t tag, uint8_t type_mask, uint64_t expected,
        const MetadataValidationOptions& options,
        MetadataValidationResult* out) noexcept
    {
        const EntryId id = target_required_entry(fields, field, tag, options,
                                                 out);
        if (id == kInvalidEntryId) {
            return id;
        }
        const Entry& entry = store.entry(id);
        uint64_t value     = 0U;
        target_validate_wire_consistency(store, id, options, out);
        if (!target_unsigned_shape(store, entry, type_mask, 1U)
            || !target_unsigned_at(store, entry, 0U, &value)) {
            target_context_conflict(options, out, id, kInvalidEntryId, tag);
            return kInvalidEntryId;
        }
        if (value != expected) {
            target_context_conflict(options, out, id, kInvalidEntryId, tag);
            return kInvalidEntryId;
        }
        return id;
    }

    static void
    target_forbid_interop_entries(const MetaStore& store,
                                  const MetadataValidationOptions& options,
                                  MetadataValidationResult* out) noexcept
    {
        for (EntryId id = 0U; id < store.entries().size(); ++id) {
            const Entry& entry = store.entry(id);
            if (entry.key.kind != MetaKeyKind::ExifTag
                || any(entry.flags, EntryFlags::Deleted)) {
                continue;
            }
            const ByteSpan ifd_span = entry.key.data.exif_tag.ifd;
            if (!span_is_valid(ifd_span, store.arena().bytes().size())
                || ifd_span.size != 10U) {
                continue;
            }
            if (arena_string(store.arena(), ifd_span) != "interopifd") {
                continue;
            }
            target_issue(
                options, out,
                MetadataValidationIssueCode::TargetProfileForbiddenField, id,
                kInvalidEntryId, entry.key.data.exif_tag.tag);
            if (out->status == MetadataValidationStatus::LimitExceeded) {
                return;
            }
        }
    }

    static void
    target_validate_forbidden_fields(const MetaStore& store,
                                     const TargetFieldCollection& fields,
                                     const MetadataTargetProfileContext& target,
                                     const MetadataValidationOptions& options,
                                     MetadataValidationResult* out) noexcept
    {
        if (target.profile == MetadataTargetProfile::ExifJpeg) {
            target_forbid_field(fields, TargetField::Width, 0x0100U, options,
                                out);
            target_forbid_field(fields, TargetField::Height, 0x0101U, options,
                                out);
            target_forbid_field(fields, TargetField::BitsPerSample, 0x0102U,
                                options, out);
            target_forbid_field(fields, TargetField::Compression, 0x0103U,
                                options, out);
            target_forbid_field(fields, TargetField::PhotometricInterpretation,
                                0x0106U, options, out);
            target_forbid_field(fields, TargetField::StripOffsets, 0x0111U,
                                options, out);
            target_forbid_field(fields, TargetField::SamplesPerPixel, 0x0115U,
                                options, out);
            target_forbid_field(fields, TargetField::RowsPerStrip, 0x0116U,
                                options, out);
            target_forbid_field(fields, TargetField::StripByteCounts, 0x0117U,
                                options, out);
            target_forbid_field(fields, TargetField::PlanarConfiguration,
                                0x011cU, options, out);
            target_forbid_field(fields, TargetField::JpegInterchangeFormat,
                                0x0201U, options, out);
            target_forbid_field(fields,
                                TargetField::JpegInterchangeFormatLength,
                                0x0202U, options, out);
            target_forbid_field(fields, TargetField::YCbCrSubSampling, 0x0212U,
                                options, out);
            return;
        }

        target_forbid_field(fields, TargetField::JpegInterchangeFormat, 0x0201U,
                            options, out);
        target_forbid_field(fields, TargetField::JpegInterchangeFormatLength,
                            0x0202U, options, out);
        target_forbid_field(fields, TargetField::ComponentsConfiguration,
                            0x9101U, options, out);
        target_forbid_field(fields, TargetField::CompressedBitsPerPixel,
                            0x9102U, options, out);
        target_forbid_field(fields, TargetField::PixelXDimension, 0xa002U,
                            options, out);
        target_forbid_field(fields, TargetField::PixelYDimension, 0xa003U,
                            options, out);
        target_forbid_field(fields, TargetField::InteroperabilityPointer,
                            0xa005U, options, out);
        target_forbid_interop_entries(store, options, out);
        if (target.profile != MetadataTargetProfile::ExifTiffYCbCr) {
            target_forbid_field(fields, TargetField::YCbCrCoefficients, 0x0211U,
                                options, out);
            target_forbid_field(fields, TargetField::YCbCrSubSampling, 0x0212U,
                                options, out);
            target_forbid_field(fields, TargetField::YCbCrPositioning, 0x0213U,
                                options, out);
        }
    }

    static void
    target_validate_dimensions(const MetaStore& store,
                               const TargetFieldCollection& fields, bool jpeg,
                               const MetadataValidationOptions& options,
                               MetadataValidationResult* out) noexcept
    {
        if (jpeg) {
            target_required_unsigned_scalar(store, fields,
                                            TargetField::PixelXDimension,
                                            0xa002U, 3U, options.context.width,
                                            options, out);
            target_required_unsigned_scalar(store, fields,
                                            TargetField::PixelYDimension,
                                            0xa003U, 3U, options.context.height,
                                            options, out);
        } else {
            target_required_unsigned_scalar(store, fields, TargetField::Width,
                                            0x0100U, 3U, options.context.width,
                                            options, out);
            target_required_unsigned_scalar(store, fields, TargetField::Height,
                                            0x0101U, 3U, options.context.height,
                                            options, out);
        }
    }

    static void
    target_validate_bits_per_sample(const MetaStore& store,
                                    const TargetFieldCollection& fields,
                                    const MetadataValidationOptions& options,
                                    MetadataValidationResult* out) noexcept
    {
        const EntryId id = target_required_entry(fields,
                                                 TargetField::BitsPerSample,
                                                 0x0102U, options, out);
        if (id == kInvalidEntryId) {
            return;
        }
        const Entry& entry = store.entry(id);
        uint64_t first     = 0U;
        uint64_t second    = 0U;
        uint64_t third     = 0U;
        target_validate_wire_consistency(store, id, options, out);
        if (!target_unsigned_shape(store, entry, 1U, 3U)
            || !target_unsigned_at(store, entry, 0U, &first)
            || !target_unsigned_at(store, entry, 1U, &second)
            || !target_unsigned_at(store, entry, 2U, &third) || first != 8U
            || second != 8U || third != 8U) {
            target_context_conflict(options, out, id, kInvalidEntryId, 0x0102U);
        }
    }

    static void
    target_validate_exif_version(const MetaStore& store,
                                 const TargetFieldCollection& fields,
                                 const MetadataValidationOptions& options,
                                 MetadataValidationResult* out) noexcept
    {
        const EntryId id = target_required_entry(fields,
                                                 TargetField::ExifVersion,
                                                 0x9000U, options, out);
        if (id == kInvalidEntryId) {
            return;
        }
        const Entry& entry = store.entry(id);
        uint32_t version   = 0U;
        target_validate_wire_consistency(store, id, options, out);
        std::span<const std::byte> bytes;
        if (!target_bytes_value(store, entry, 4U, &bytes)
            || !detail::exif_version(bytes, &version)
            || version != options.target_profile.exif_version) {
            target_context_conflict(options, out, id, kInvalidEntryId, 0x9000U);
        }
    }

    static void
    target_validate_color_space(const MetaStore& store,
                                const TargetFieldCollection& fields,
                                const MetadataValidationOptions& options,
                                MetadataValidationResult* out) noexcept
    {
        const EntryId id = target_required_entry(fields,
                                                 TargetField::ColorSpace,
                                                 0xa001U, options, out);
        if (id == kInvalidEntryId) {
            return;
        }
        const Entry& entry   = store.entry(id);
        uint64_t color_space = 0U;
        target_validate_wire_consistency(store, id, options, out);
        if (!target_unsigned_shape(store, entry, 1U, 1U)
            || !target_unsigned_at(store, entry, 0U, &color_space)
            || (color_space != 1U && color_space != 0xffffU)
            || (options.target_profile.has_color_space
                && color_space != options.target_profile.color_space)) {
            target_context_conflict(options, out, id, kInvalidEntryId, 0xa001U);
        }
    }

    static void target_validate_components_configuration(
        const MetaStore& store, const TargetFieldCollection& fields,
        const MetadataValidationOptions& options,
        MetadataValidationResult* out) noexcept
    {
        const EntryId id
            = target_required_entry(fields,
                                    TargetField::ComponentsConfiguration,
                                    0x9101U, options, out);
        if (id == kInvalidEntryId) {
            return;
        }
        constexpr std::array<std::byte, 4> expected { std::byte { 1U },
                                                      std::byte { 2U },
                                                      std::byte { 3U },
                                                      std::byte { 0U } };
        std::span<const std::byte> bytes;
        const Entry& entry = store.entry(id);
        target_validate_wire_consistency(store, id, options, out);
        if (!target_bytes_value(store, entry, 4U, &bytes)
            || !std::equal(bytes.begin(), bytes.end(), expected.begin())) {
            target_context_conflict(options, out, id, kInvalidEntryId, 0x9101U);
        }
    }

    static void target_validate_planar_configuration(
        const MetaStore& store, const TargetFieldCollection& fields,
        const MetadataValidationOptions& options, MetadataValidationResult* out,
        uint64_t* value_out) noexcept
    {
        if (value_out) {
            *value_out = 1U;
        }
        const bool required = options.target_profile.profile
                              == MetadataTargetProfile::ExifTiffRgbPlanar;
        const bool ycbcr = options.target_profile.profile
                           == MetadataTargetProfile::ExifTiffYCbCr;
        const EntryId id
            = required ? target_required_entry(fields,
                                               TargetField::PlanarConfiguration,
                                               0x011cU, options, out)
                       : target_optional_entry(fields,
                                               TargetField::PlanarConfiguration,
                                               0x011cU, options, out);
        if (id == kInvalidEntryId) {
            return;
        }
        const Entry& entry = store.entry(id);
        uint64_t value     = 0U;
        target_validate_wire_consistency(store, id, options, out);
        if (!target_unsigned_shape(store, entry, 1U, 1U)
            || !target_unsigned_at(store, entry, 0U, &value)
            || (required ? value != 2U
                : ycbcr  ? value != 1U && value != 2U
                         : value != 1U)) {
            target_context_conflict(options, out, id, kInvalidEntryId, 0x011cU);
            return;
        }
        if (value_out) {
            *value_out = value;
        }
    }

    static void
    target_validate_ycbcr_tags(const MetaStore& store,
                               const TargetFieldCollection& fields,
                               const MetadataValidationOptions& options,
                               MetadataValidationResult* out) noexcept
    {
        if (options.target_profile.profile
            == MetadataTargetProfile::ExifTiffYCbCr) {
            const EntryId subsampling
                = target_required_entry(fields, TargetField::YCbCrSubSampling,
                                        0x0212U, options, out);
            if (subsampling != kInvalidEntryId) {
                const Entry& entry  = store.entry(subsampling);
                uint64_t horizontal = 0U;
                uint64_t vertical   = 0U;
                target_validate_wire_consistency(store, subsampling, options,
                                                 out);
                const bool valid
                    = target_unsigned_shape(store, entry, 1U, 2U)
                      && target_unsigned_at(store, entry, 0U, &horizontal)
                      && target_unsigned_at(store, entry, 1U, &vertical)
                      && horizontal == 2U && (vertical == 1U || vertical == 2U);
                if (!valid) {
                    target_context_conflict(options, out, subsampling,
                                            kInvalidEntryId, 0x0212U);
                }
            }
            const EntryId positioning
                = target_required_entry(fields, TargetField::YCbCrPositioning,
                                        0x0213U, options, out);
            if (positioning != kInvalidEntryId) {
                const Entry& entry = store.entry(positioning);
                uint64_t value     = 0U;
                target_validate_wire_consistency(store, positioning, options,
                                                 out);
                if (!target_unsigned_shape(store, entry, 1U, 1U)
                    || !target_unsigned_at(store, entry, 0U, &value)
                    || (value != 1U && value != 2U)) {
                    target_context_conflict(options, out, positioning,
                                            kInvalidEntryId, 0x0213U);
                }
            }
            const EntryId coefficients
                = target_optional_entry(fields, TargetField::YCbCrCoefficients,
                                        0x0211U, options, out);
            if (coefficients != kInvalidEntryId) {
                target_validate_wire_consistency(store, coefficients, options,
                                                 out);
                if (!target_rational_shape(store, store.entry(coefficients),
                                           3U)) {
                    target_context_conflict(options, out, coefficients,
                                            kInvalidEntryId, 0x0211U);
                }
            }
        } else if (options.target_profile.profile
                   == MetadataTargetProfile::ExifJpeg) {
            const EntryId positioning
                = target_required_entry(fields, TargetField::YCbCrPositioning,
                                        0x0213U, options, out);
            if (positioning != kInvalidEntryId) {
                const Entry& entry = store.entry(positioning);
                uint64_t value     = 0U;
                target_validate_wire_consistency(store, positioning, options,
                                                 out);
                if (!target_unsigned_shape(store, entry, 1U, 1U)
                    || !target_unsigned_at(store, entry, 0U, &value)
                    || (value != 1U && value != 2U)) {
                    target_context_conflict(options, out, positioning,
                                            kInvalidEntryId, 0x0213U);
                }
            }
            const EntryId coefficients
                = target_optional_entry(fields, TargetField::YCbCrCoefficients,
                                        0x0211U, options, out);
            if (coefficients != kInvalidEntryId) {
                target_validate_wire_consistency(store, coefficients, options,
                                                 out);
                if (!target_rational_shape(store, store.entry(coefficients),
                                           3U)) {
                    target_context_conflict(options, out, coefficients,
                                            kInvalidEntryId, 0x0211U);
                }
            }
            const EntryId compressed_bits
                = target_optional_entry(fields,
                                        TargetField::CompressedBitsPerPixel,
                                        0x9102U, options, out);
            if (compressed_bits != kInvalidEntryId) {
                target_validate_wire_consistency(store, compressed_bits,
                                                 options, out);
                if (!target_rational_shape(store, store.entry(compressed_bits),
                                           1U)) {
                    target_context_conflict(options, out, compressed_bits,
                                            kInvalidEntryId, 0x9102U);
                }
            }
        }
    }

    static bool target_positive_unsigned_sequence(const MetaStore& store,
                                                  const Entry& entry) noexcept
    {
        if (entry.value.count == 0U
            || !target_unsigned_shape(store, entry, 3U, entry.value.count)) {
            return false;
        }
        for (uint32_t i = 0U; i < entry.value.count; ++i) {
            uint64_t value = 0U;
            if (!target_unsigned_at(store, entry, i, &value) || value == 0U) {
                return false;
            }
        }
        return true;
    }

    static void target_validate_storage(
        const MetaStore& store, const TargetFieldCollection& fields,
        const MetadataValidationOptions& options, MetadataValidationResult* out,
        uint64_t planar_configuration) noexcept
    {
        const bool required = options.target_profile.require_storage_tags;
        const EntryId rows
            = required
                  ? target_required_entry(fields, TargetField::RowsPerStrip,
                                          0x0116U, options, out)
                  : target_optional_entry(fields, TargetField::RowsPerStrip,
                                          0x0116U, options, out);
        const EntryId offsets
            = required
                  ? target_required_entry(fields, TargetField::StripOffsets,
                                          0x0111U, options, out)
                  : target_optional_entry(fields, TargetField::StripOffsets,
                                          0x0111U, options, out);
        const EntryId byte_counts
            = required
                  ? target_required_entry(fields, TargetField::StripByteCounts,
                                          0x0117U, options, out)
                  : target_optional_entry(fields, TargetField::StripByteCounts,
                                          0x0117U, options, out);
        uint64_t rows_per_strip = 0U;
        bool rows_valid         = true;
        if (rows != kInvalidEntryId) {
            const Entry& entry = store.entry(rows);
            target_validate_wire_consistency(store, rows, options, out);
            rows_valid = target_unsigned_shape(store, entry, 3U, 1U)
                         && target_unsigned_at(store, entry, 0U,
                                               &rows_per_strip)
                         && rows_per_strip != 0U;
            target_check_shape(rows, rows_valid, 0x0116U, options, out);
        }
        if (offsets == kInvalidEntryId && byte_counts == kInvalidEntryId) {
            return;
        }
        if (offsets == kInvalidEntryId || byte_counts == kInvalidEntryId) {
            target_context_conflict(options, out,
                                    offsets != kInvalidEntryId ? offsets
                                                               : byte_counts,
                                    kInvalidEntryId,
                                    offsets == kInvalidEntryId ? 0x0117U
                                                               : 0x0111U);
            return;
        }
        const Entry& offset_entry = store.entry(offsets);
        const Entry& count_entry  = store.entry(byte_counts);
        target_validate_wire_consistency(store, offsets, options, out);
        target_validate_wire_consistency(store, byte_counts, options, out);
        const bool offset_valid
            = target_positive_unsigned_sequence(store, offset_entry);
        const bool count_valid = target_positive_unsigned_sequence(store,
                                                                   count_entry);
        if (!offset_valid || !count_valid
            || offset_entry.value.count != count_entry.value.count) {
            target_context_conflict(options, out, offsets, byte_counts,
                                    0x0111U);
            return;
        }
        if (!required) {
            return;
        }
        if (rows == kInvalidEntryId || !rows_valid) {
            return;
        }
        const uint64_t image_height = options.context.height;
        const uint64_t strips_per_plane
            = image_height / rows_per_strip
              + (image_height % rows_per_strip != 0U ? 1U : 0U);
        const bool three_planes = options.target_profile.profile
                                      == MetadataTargetProfile::ExifTiffRgbPlanar
                                  || planar_configuration == 2U;
        const uint64_t expected_count = strips_per_plane
                                        * (three_planes ? 3U : 1U);
        if (offset_entry.value.count != expected_count) {
            target_context_conflict(options, out, offsets, byte_counts,
                                    0x0111U);
        }
    }

    static void
    target_validate_interoperability(const MetaStore& store,
                                     const TargetFieldCollection& fields,
                                     const MetadataValidationOptions& options,
                                     MetadataValidationResult* out) noexcept
    {
        const MetadataTargetInteropIndex expected
            = options.target_profile.interoperability;
        if (expected == MetadataTargetInteropIndex::Unspecified) {
            if (fields.has_interop) {
                const uint16_t tag = fields.first_interop == kInvalidEntryId
                                         ? 0U
                                         : store.entry(fields.first_interop)
                                               .key.data.exif_tag.tag;
                target_issue(
                    options, out,
                    MetadataValidationIssueCode::TargetProfileMissingAuthority,
                    fields.first_interop, kInvalidEntryId, tag);
            }
            const EntryId id
                = target_optional_entry(fields,
                                        TargetField::InteroperabilityIndex,
                                        0x0001U, options, out);
            if (id != kInvalidEntryId) {
                target_validate_wire_consistency(store, id, options, out);
                std::string_view text;
                if (!target_text_value(store, store.entry(id), &text)
                    || store.entry(id).value.count != 3U || text.size() != 3U
                    || (text != "R98" && text != "R03" && text != "THM")) {
                    target_context_conflict(options, out, id, kInvalidEntryId,
                                            0x0001U);
                }
            }
            return;
        }
        const EntryId id
            = target_required_entry(fields, TargetField::InteroperabilityIndex,
                                    0x0001U, options, out);
        if (id == kInvalidEntryId) {
            return;
        }
        target_validate_wire_consistency(store, id, options, out);
        std::string_view text;
        if (!target_text_value(store, store.entry(id), &text)
            || store.entry(id).value.count != 3U || text.size() != 3U
            || text != target_interop_code(expected)) {
            target_context_conflict(options, out, id, kInvalidEntryId, 0x0001U);
        }
    }

    static void validate_target_profile(const MetaStore& store,
                                        const MetadataValidationOptions& options,
                                        MetadataValidationResult* out) noexcept
    {
        const MetadataTargetProfileContext& target = options.target_profile;
        if (target.profile == MetadataTargetProfile::None) {
            return;
        }
        TargetFieldCollection fields;
        collect_target_fields(store, options, &fields);

        target_validate_forbidden_fields(store, fields, target, options, out);
        if (out->status == MetadataValidationStatus::LimitExceeded) {
            return;
        }
        if (target.profile == MetadataTargetProfile::ExifJpeg) {
            target_validate_exif_version(store, fields, options, out);
            target_validate_color_space(store, fields, options, out);
            target_validate_dimensions(store, fields, true, options, out);
            target_validate_components_configuration(store, fields, options,
                                                     out);
            target_validate_ycbcr_tags(store, fields, options, out);
            const EntryId pointer
                = target_optional_entry(fields,
                                        TargetField::InteroperabilityPointer,
                                        0xa005U, options, out);
            if (pointer != kInvalidEntryId) {
                target_validate_wire_consistency(store, pointer, options, out);
                if (!target_unsigned_shape(store, store.entry(pointer), 2U,
                                           1U)) {
                    target_context_conflict(options, out, pointer,
                                            kInvalidEntryId, 0xa005U);
                }
            }
            target_validate_interoperability(store, fields, options, out);
            return;
        }

        target_validate_exif_version(store, fields, options, out);
        target_validate_color_space(store, fields, options, out);
        target_validate_dimensions(store, fields, false, options, out);
        target_validate_bits_per_sample(store, fields, options, out);
        target_required_unsigned_scalar(store, fields, TargetField::Compression,
                                        0x0103U, 1U, 1U, options, out);
        target_required_unsigned_scalar(store, fields,
                                        TargetField::SamplesPerPixel, 0x0115U,
                                        1U, 3U, options, out);
        const uint64_t expected_photometric
            = target.profile == MetadataTargetProfile::ExifTiffYCbCr ? 6U : 2U;
        target_required_unsigned_scalar(store, fields,
                                        TargetField::PhotometricInterpretation,
                                        0x0106U, 1U, expected_photometric,
                                        options, out);
        uint64_t planar_configuration = 1U;
        target_validate_planar_configuration(store, fields, options, out,
                                             &planar_configuration);
        if (target.profile == MetadataTargetProfile::ExifTiffYCbCr) {
            target_validate_ycbcr_tags(store, fields, options, out);
        }
        target_validate_storage(store, fields, options, out,
                                planar_configuration);
    }

    static void
    validate_duplicate_singletons(const MetaStore& store,
                                  const MetadataValidationOptions& options,
                                  MetadataValidationResult* out) noexcept
    {
        if (!options.validate_schema) {
            return;
        }
        std::vector<EntryId> ids;
        ids.reserve(store.entries().size());
        for (EntryId id = 0U; id < static_cast<EntryId>(store.entries().size());
             ++id) {
            const Entry& entry = store.entry(id);
            if (entry.key.kind != MetaKeyKind::ExifTag
                || any(entry.flags, EntryFlags::Deleted)) {
                continue;
            }
            const std::string_view ifd
                = arena_string(store.arena(), entry.key.data.exif_tag.ifd);
            const TagSchema* schema = find_schema(ifd,
                                                  entry.key.data.exif_tag.tag);
            if (!schema || !schema->singleton) {
                continue;
            }
            ids.push_back(id);
        }
        std::sort(ids.begin(), ids.end(), [&store](EntryId a, EntryId b) {
            const int compared = compare_key(store.arena(), store.entry(a).key,
                                             store.entry(b).key);
            return compared != 0 ? compared < 0 : a < b;
        });
        size_t first = 0U;
        while (first < ids.size()) {
            size_t end = first + 1U;
            while (end < ids.size()
                   && compare_key(store.arena(), store.entry(ids[first]).key,
                                  store.entry(ids[end]).key)
                          == 0) {
                ++end;
            }
            for (size_t i = first + 1U; i < end; ++i) {
                const EntryId other = ids[i];
                append_issue(out, options, ValidateIssueSeverity::Error,
                             MetadataValidationIssueCode::DuplicateSingleton,
                             other, ids[first], MetaKeyKind::ExifTag,
                             store.entry(ids[first]).key.data.exif_tag.tag);
            }
            first = end;
        }
    }

    static void finalize_result(const MetadataValidationOptions& options,
                                MetadataValidationResult* out) noexcept
    {
        if (!out || out->status == MetadataValidationStatus::InvalidArgument
            || out->status == MetadataValidationStatus::LimitExceeded) {
            return;
        }
        if (out->error_count != 0U
            || (options.warnings_as_errors && out->warning_count != 0U)) {
            out->status = MetadataValidationStatus::InvalidMetadata;
        }
    }

}  // namespace


MetadataValidationResult
validate_entry(const MetaStore& store, EntryId entry,
               const MetadataValidationOptions& options) noexcept
{
    MetadataValidationResult out;
    if (!detail::metadata_validation_options_are_valid(options)) {
        out.status = MetadataValidationStatus::InvalidArgument;
        return out;
    }
    if (store.entries().size() > options.max_entries
        || store.arena().bytes().size() > options.max_arena_bytes) {
        append_issue(&out, options, ValidateIssueSeverity::Error,
                     MetadataValidationIssueCode::StoreLimitExceeded,
                     kInvalidEntryId, kInvalidEntryId, MetaKeyKind::ExifTag,
                     0U);
        out.status = MetadataValidationStatus::LimitExceeded;
        return out;
    }
    if (static_cast<size_t>(entry) >= store.entries().size()) {
        out.status = MetadataValidationStatus::InvalidArgument;
        append_issue(&out, options, ValidateIssueSeverity::Error,
                     MetadataValidationIssueCode::InvalidEntryId, entry,
                     kInvalidEntryId, MetaKeyKind::ExifTag, 0U);
        return out;
    }
    if (!store.is_finalized()) {
        append_issue(&out, options,
                     options.require_finalized ? ValidateIssueSeverity::Error
                                               : ValidateIssueSeverity::Warning,
                     MetadataValidationIssueCode::StoreNotFinalized,
                     kInvalidEntryId, kInvalidEntryId, MetaKeyKind::ExifTag,
                     0U);
    }
    validate_one(store, entry, options, &out);
    finalize_result(options, &out);
    return out;
}


MetadataValidationResult
validate_store(const MetaStore& store,
               const MetadataValidationOptions& options) noexcept
{
    MetadataValidationResult out;
    if (!detail::metadata_validation_options_are_valid(options)) {
        out.status = MetadataValidationStatus::InvalidArgument;
        return out;
    }
    if (store.entries().size() > options.max_entries
        || store.arena().bytes().size() > options.max_arena_bytes) {
        append_issue(&out, options, ValidateIssueSeverity::Error,
                     MetadataValidationIssueCode::StoreLimitExceeded,
                     kInvalidEntryId, kInvalidEntryId, MetaKeyKind::ExifTag,
                     0U);
        out.status = MetadataValidationStatus::LimitExceeded;
        return out;
    }
    if (!store.is_finalized()) {
        append_issue(&out, options,
                     options.require_finalized ? ValidateIssueSeverity::Error
                                               : ValidateIssueSeverity::Warning,
                     MetadataValidationIssueCode::StoreNotFinalized,
                     kInvalidEntryId, kInvalidEntryId, MetaKeyKind::ExifTag,
                     0U);
    }
    for (EntryId id = 0U; id < static_cast<EntryId>(store.entries().size());
         ++id) {
        validate_one(store, id, options, &out);
        if (out.status == MetadataValidationStatus::LimitExceeded) {
            return out;
        }
    }
    detail::XmpStructureTree structures;
    const detail::XmpStructureBuildResult structured
        = detail::prepare_xmp_structure_tree(store, options.structures,
                                             &structures);
    if (!structured.ok()) {
        const bool limited = structured.status
                             == detail::XmpStructureStatus::LimitExceeded;
        append_issue(&out, options, ValidateIssueSeverity::Error,
                     limited
                         ? MetadataValidationIssueCode::XmpStructureLimitExceeded
                         : MetadataValidationIssueCode::InvalidXmpStructure,
                     structured.failed_entry, kInvalidEntryId,
                     MetaKeyKind::XmpProperty, 0U);
        if (limited) {
            out.status = MetadataValidationStatus::LimitExceeded;
            return out;
        }
    }
    validate_duplicate_singletons(store, options, &out);
    if (options.validate_schema
        && !detail::composite_group_valid(store.arena(), store.entries())) {
        EntryId first = kInvalidEntryId;
        for (EntryId id = 0U; id < store.entries().size(); ++id) {
            const Entry& entry = store.entry(id);
            if (entry.key.kind == MetaKeyKind::ExifTag
                && detail::composite_tag(entry.key.data.exif_tag.tag)
                && detail::primary_exif_entry(store.arena(), entry,
                                              entry.key.data.exif_tag.tag)) {
                first = id;
                break;
            }
        }
        append_issue(&out, options, ValidateIssueSeverity::Error,
                     MetadataValidationIssueCode::InvalidValueShape, first,
                     kInvalidEntryId, MetaKeyKind::ExifTag, 0xa460U);
    }

    if (store.is_finalized()) {
        validate_image_context(store, options, &out);
    }
    if (out.status != MetadataValidationStatus::LimitExceeded) {
        validate_target_profile(store, options, &out);
    }
    finalize_result(options, &out);
    return out;
}


const char*
metadata_validation_status_name(MetadataValidationStatus status) noexcept
{
    switch (status) {
    case MetadataValidationStatus::Ok: return "ok";
    case MetadataValidationStatus::InvalidArgument: return "invalid_argument";
    case MetadataValidationStatus::InvalidMetadata: return "invalid_metadata";
    case MetadataValidationStatus::LimitExceeded: return "limit_exceeded";
    }
    return "unknown";
}


const char*
metadata_validation_issue_code_name(MetadataValidationIssueCode code) noexcept
{
    switch (code) {
    case MetadataValidationIssueCode::None: return "none";
    case MetadataValidationIssueCode::StoreNotFinalized:
        return "store_not_finalized";
    case MetadataValidationIssueCode::InvalidEntryId: return "invalid_entry_id";
    case MetadataValidationIssueCode::StoreLimitExceeded:
        return "store_limit_exceeded";
    case MetadataValidationIssueCode::ValueLimitExceeded:
        return "value_limit_exceeded";
    case MetadataValidationIssueCode::InvalidKey: return "invalid_key";
    case MetadataValidationIssueCode::InvalidOrigin: return "invalid_origin";
    case MetadataValidationIssueCode::InvalidValueShape:
        return "invalid_value_shape";
    case MetadataValidationIssueCode::ScalarOutOfRange:
        return "scalar_out_of_range";
    case MetadataValidationIssueCode::RationalDenominatorZero:
        return "rational_denominator_zero";
    case MetadataValidationIssueCode::InvalidText: return "invalid_text";
    case MetadataValidationIssueCode::InvalidWireType:
        return "invalid_wire_type";
    case MetadataValidationIssueCode::InvalidWireCount:
        return "invalid_wire_count";
    case MetadataValidationIssueCode::WrongIfd: return "wrong_ifd";
    case MetadataValidationIssueCode::WrongType: return "wrong_type";
    case MetadataValidationIssueCode::WrongCount: return "wrong_count";
    case MetadataValidationIssueCode::DuplicateSingleton:
        return "duplicate_singleton";
    case MetadataValidationIssueCode::InvalidXmpNamespace:
        return "invalid_xmp_namespace";
    case MetadataValidationIssueCode::InvalidXmpPropertyPath:
        return "invalid_xmp_property_path";
    case MetadataValidationIssueCode::UnknownExifTag: return "unknown_exif_tag";
    case MetadataValidationIssueCode::ImageContextMismatch:
        return "image_context_mismatch";
    case MetadataValidationIssueCode::InconsistentRelatedEntries:
        return "inconsistent_related_entries";
    case MetadataValidationIssueCode::IssueLimitExceeded:
        return "issue_limit_exceeded";
    case MetadataValidationIssueCode::TargetProfileMissingRequiredField:
        return "target_profile_missing_required_field";
    case MetadataValidationIssueCode::TargetProfileForbiddenField:
        return "target_profile_forbidden_field";
    case MetadataValidationIssueCode::TargetProfileContextConflict:
        return "target_profile_context_conflict";
    case MetadataValidationIssueCode::TargetProfileMissingAuthority:
        return "target_profile_missing_authority";
    case MetadataValidationIssueCode::InvalidXmpStructure:
        return "invalid_xmp_structure";
    case MetadataValidationIssueCode::XmpStructureLimitExceeded:
        return "xmp_structure_limit_exceeded";
    }
    return "unknown";
}

}  // namespace openmeta
