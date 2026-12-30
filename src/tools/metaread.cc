// SPDX-License-Identifier: Apache-2.0

#include "cli_parse.h"
#include "cli_text_safety.h"
#include "../openmeta/xmp_sidecar_read_internal.h"

#include "openmeta/build_info.h"
#include "openmeta/console_format.h"
#include "openmeta/container_payload.h"
#include "openmeta/container_scan.h"
#include "openmeta/exif_tag_names.h"
#include "openmeta/exif_tiff_decode.h"
#include "openmeta/geotiff_key_names.h"
#include "openmeta/icc_interpret.h"
#include "openmeta/mapped_file.h"
#include "openmeta/meta_key.h"
#include "openmeta/meta_store.h"
#include "openmeta/phaseone_geometry.h"
#include "openmeta/resource_policy.h"
#include "openmeta/simple_meta.h"
#include "openmeta/vendor_raw_processing.h"
#include "openmeta/xmp_decode.h"
#include "openmeta/xmp_structure.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace openmeta {
namespace {

    static std::string console_path(std::string_view path)
    {
        std::string escaped;
        (void)append_console_escaped_ascii(path, 4096U, &escaped);
        return escaped;
    }

    static const char* scan_status_name(ScanStatus status) noexcept
    {
        switch (status) {
        case ScanStatus::Ok: return "ok";
        case ScanStatus::OutputTruncated: return "output_truncated";
        case ScanStatus::Unsupported: return "unsupported";
        case ScanStatus::Malformed: return "malformed";
        case ScanStatus::LimitExceeded: return "limit_exceeded";
        }
        return "unknown";
    }


    static const char* exif_status_name(ExifDecodeStatus status) noexcept
    {
        switch (status) {
        case ExifDecodeStatus::Ok: return "ok";
        case ExifDecodeStatus::OutputTruncated: return "output_truncated";
        case ExifDecodeStatus::Unsupported: return "unsupported";
        case ExifDecodeStatus::Malformed: return "malformed";
        case ExifDecodeStatus::LimitExceeded: return "limit_exceeded";
        }
        return "unknown";
    }

    static const char* exif_limit_reason_name(ExifLimitReason reason) noexcept
    {
        switch (reason) {
        case ExifLimitReason::None: return "none";
        case ExifLimitReason::MaxIfds: return "max_ifds";
        case ExifLimitReason::MaxEntriesPerIfd: return "max_entries_per_ifd";
        case ExifLimitReason::MaxTotalEntries: return "max_total_entries";
        case ExifLimitReason::ValueCountTooLarge:
            return "value_count_too_large";
        case ExifLimitReason::MaxArenaBytes: return "max_arena_bytes";
        case ExifLimitReason::MaxTotalDecodeWorkBytes:
            return "max_total_decode_work_bytes";
        }
        return "unknown";
    }


    static const char* exr_status_name(ExrDecodeStatus status) noexcept
    {
        switch (status) {
        case ExrDecodeStatus::Ok: return "ok";
        case ExrDecodeStatus::Unsupported: return "unsupported";
        case ExrDecodeStatus::Malformed: return "malformed";
        case ExrDecodeStatus::LimitExceeded: return "limit_exceeded";
        case ExrDecodeStatus::OutputTruncated: return "output_truncated";
        }
        return "unknown";
    }


    static const char* xmp_status_name(XmpDecodeStatus status) noexcept
    {
        switch (status) {
        case XmpDecodeStatus::Ok: return "ok";
        case XmpDecodeStatus::OutputTruncated: return "output_truncated";
        case XmpDecodeStatus::Unsupported: return "unsupported";
        case XmpDecodeStatus::Malformed: return "malformed";
        case XmpDecodeStatus::LimitExceeded: return "limit_exceeded";
        }
        return "unknown";
    }


    static const char* xmp_container_kind_name(XmpContainerKind kind) noexcept
    {
        switch (kind) {
        case XmpContainerKind::None: return nullptr;
        case XmpContainerKind::Struct: return "Struct";
        case XmpContainerKind::Bag: return "Bag";
        case XmpContainerKind::Seq: return "Seq";
        case XmpContainerKind::LangAlt: return "LangAlt";
        }
        return nullptr;
    }


    static const char* jumbf_status_name(JumbfDecodeStatus status) noexcept
    {
        switch (status) {
        case JumbfDecodeStatus::Ok: return "ok";
        case JumbfDecodeStatus::Unsupported: return "unsupported";
        case JumbfDecodeStatus::Malformed: return "malformed";
        case JumbfDecodeStatus::LimitExceeded: return "limit_exceeded";
        }
        return "unknown";
    }

    static const char* c2pa_verify_status_name(C2paVerifyStatus status) noexcept
    {
        switch (status) {
        case C2paVerifyStatus::NotRequested: return "not_requested";
        case C2paVerifyStatus::DisabledByBuild: return "disabled_by_build";
        case C2paVerifyStatus::BackendUnavailable: return "backend_unavailable";
        case C2paVerifyStatus::NoSignatures: return "no_signatures";
        case C2paVerifyStatus::InvalidSignature: return "invalid_signature";
        case C2paVerifyStatus::VerificationFailed: return "verification_failed";
        case C2paVerifyStatus::Verified: return "verified";
        case C2paVerifyStatus::NotImplemented: return "not_implemented";
        case C2paVerifyStatus::SignatureVerifiedOnly:
            return "signature_verified_only";
        }
        return "unknown";
    }

    static const char*
    c2pa_verify_backend_name(C2paVerifyBackend backend) noexcept
    {
        switch (backend) {
        case C2paVerifyBackend::None: return "none";
        case C2paVerifyBackend::Auto: return "auto";
        case C2paVerifyBackend::Native: return "native";
        case C2paVerifyBackend::OpenSsl: return "openssl";
        }
        return "unknown";
    }

    static const char* yes_no(bool value) noexcept
    {
        return value ? "yes" : "no";
    }

    static void print_phaseone_raw_summaries(const MetaStore& store) noexcept
    {
        const PhaseOneRawGeometryResult geometry
            = phaseone_raw_geometry_from_store(store);
        if (geometry.status != PhaseOneRawGeometryStatus::MissingField) {
            const PhaseOneRawGeometry& g = geometry.geometry;
            std::printf(
                "phaseone_raw_geometry=%s sensor=%ux%u active=(%u,%u,%u,%u) margins=(%u,%u)\n",
                phaseone_raw_geometry_status_name(geometry.status),
                static_cast<unsigned>(g.sensor_width),
                static_cast<unsigned>(g.sensor_height),
                static_cast<unsigned>(g.active_x),
                static_cast<unsigned>(g.active_y),
                static_cast<unsigned>(g.active_width),
                static_cast<unsigned>(g.active_height),
                static_cast<unsigned>(g.right_margin),
                static_cast<unsigned>(g.bottom_margin));
        }

        const PhaseOneRawProcessingResult raw
            = phaseone_raw_processing_from_store(store);
        if (raw.fields_seen == 0U) {
            return;
        }

        const PhaseOneRawProcessingInfo& info = raw.info;
        std::printf(
            "phaseone_raw_processing=%s fields_seen=%u fields_decoded=%u invalid_fields=%u color_matrix1=%s color_matrix2=%s wb_rgb_levels=%s black_level=%s",
            phaseone_raw_processing_status_name(raw.status),
            static_cast<unsigned>(raw.fields_seen),
            static_cast<unsigned>(raw.fields_decoded),
            static_cast<unsigned>(raw.invalid_fields),
            yes_no(info.has_color_matrix1), yes_no(info.has_color_matrix2),
            yes_no(info.has_wb_rgb_levels), yes_no(info.has_black_level));
        if (info.has_black_level) {
            std::printf(":%u", static_cast<unsigned>(info.black_level));
        }
        std::printf(
            " sensor_temperature_c=%s sensor_temperature2_c=%s raw_format=%s",
            yes_no(info.has_sensor_temperature_c),
            yes_no(info.has_sensor_temperature2_c),
            yes_no(info.has_raw_format));
        if (info.has_sensor_temperature_c) {
            std::printf(":%g", info.sensor_temperature_c);
        }
        if (info.has_sensor_temperature2_c) {
            std::printf(":%g", info.sensor_temperature2_c);
        }
        if (info.has_raw_format) {
            std::printf(":%u", static_cast<unsigned>(info.raw_format));
        }
        std::printf(
            " raw_data_bytes=%llu strip_offsets_bytes=%llu black_level_data_bytes=%llu sensor_calibration_entries=%u sensor_calibration_payload_bytes=%llu sensor_defects_bytes=%llu flat_field_bytes=%llu linearization_coefficients=%u\n",
            static_cast<unsigned long long>(info.raw_data_bytes),
            static_cast<unsigned long long>(info.strip_offsets_bytes),
            static_cast<unsigned long long>(info.black_level_data_bytes),
            static_cast<unsigned>(info.sensor_calibration_entry_count),
            static_cast<unsigned long long>(
                info.sensor_calibration_payload_bytes),
            static_cast<unsigned long long>(info.sensor_defects_bytes),
            static_cast<unsigned long long>(info.flat_field_bytes),
            static_cast<unsigned>(info.linearization_coefficients_count));
    }

    static void
    print_vendor_raw_summary(const MetaStore& store,
                             VendorRawProcessingFamily family) noexcept
    {
        const VendorRawProcessingSummary summary
            = vendor_raw_processing_from_store(store, family);
        if (summary.fields_seen == 0U) {
            return;
        }
        std::printf(
            "vendor_raw_processing[%s]=fields_seen=%u color=%u white_balance=%u geometry=%u storage=%u lens_correction=%u raw_data=%u sensor=%u private_table=%u\n",
            vendor_raw_processing_family_name(family),
            static_cast<unsigned>(summary.fields_seen),
            static_cast<unsigned>(summary.color_fields),
            static_cast<unsigned>(summary.white_balance_fields),
            static_cast<unsigned>(summary.geometry_fields),
            static_cast<unsigned>(summary.storage_fields),
            static_cast<unsigned>(summary.lens_correction_fields),
            static_cast<unsigned>(summary.raw_data_fields),
            static_cast<unsigned>(summary.sensor_fields),
            static_cast<unsigned>(summary.private_table_fields));
    }

    static void print_vendor_raw_summaries(const MetaStore& store) noexcept
    {
        print_vendor_raw_summary(store, VendorRawProcessingFamily::Sony);
        print_vendor_raw_summary(store, VendorRawProcessingFamily::Canon);
        print_vendor_raw_summary(store, VendorRawProcessingFamily::Nikon);
        print_vendor_raw_summary(store, VendorRawProcessingFamily::Fujifilm);
        print_vendor_raw_summary(store, VendorRawProcessingFamily::Pentax);
        print_vendor_raw_summary(store, VendorRawProcessingFamily::Panasonic);
        print_vendor_raw_summary(store, VendorRawProcessingFamily::Olympus);
        print_vendor_raw_summary(store, VendorRawProcessingFamily::Kodak);
        print_vendor_raw_summary(store, VendorRawProcessingFamily::Minolta);
        print_vendor_raw_summary(store, VendorRawProcessingFamily::Sigma);
        print_vendor_raw_summary(store, VendorRawProcessingFamily::Samsung);
        print_vendor_raw_summary(store, VendorRawProcessingFamily::Ricoh);
        print_vendor_raw_summary(store, VendorRawProcessingFamily::Apple);
        print_vendor_raw_summary(store, VendorRawProcessingFamily::Dji);
        print_vendor_raw_summary(store, VendorRawProcessingFamily::Google);
        print_vendor_raw_summary(store, VendorRawProcessingFamily::Flir);
        print_vendor_raw_summary(store, VendorRawProcessingFamily::Casio);
        print_vendor_raw_summary(store, VendorRawProcessingFamily::Sanyo);
        print_vendor_raw_summary(store, VendorRawProcessingFamily::KyoceraRaw);
        print_vendor_raw_summary(store, VendorRawProcessingFamily::Reconyx);
        print_vendor_raw_summary(store, VendorRawProcessingFamily::Hp);
        print_vendor_raw_summary(store, VendorRawProcessingFamily::Jvc);
        print_vendor_raw_summary(store, VendorRawProcessingFamily::Ge);
        print_vendor_raw_summary(store, VendorRawProcessingFamily::Motorola);
        print_vendor_raw_summary(store, VendorRawProcessingFamily::Nintendo);
        print_vendor_raw_summary(store, VendorRawProcessingFamily::Microsoft);
    }


    static const char* format_name(ContainerFormat format) noexcept
    {
        switch (format) {
        case ContainerFormat::Unknown: return "unknown";
        case ContainerFormat::Jpeg: return "jpeg";
        case ContainerFormat::Png: return "png";
        case ContainerFormat::Webp: return "webp";
        case ContainerFormat::Gif: return "gif";
        case ContainerFormat::Tiff: return "tiff";
        case ContainerFormat::Crw: return "crw";
        case ContainerFormat::Raf: return "raf";
        case ContainerFormat::X3f: return "x3f";
        case ContainerFormat::Jp2: return "jp2";
        case ContainerFormat::Jxl: return "jxl";
        case ContainerFormat::Heif: return "heif";
        case ContainerFormat::Avif: return "avif";
        case ContainerFormat::Cr3: return "cr3";
        case ContainerFormat::Exr: return "exr";
        case ContainerFormat::Mrw: return "mrw";
        case ContainerFormat::Psd: return "psd";
        }
        return "unknown";
    }


    static const char* block_kind_name(ContainerBlockKind kind) noexcept
    {
        switch (kind) {
        case ContainerBlockKind::Unknown: return "unknown";
        case ContainerBlockKind::Exif: return "exif";
        case ContainerBlockKind::Ciff: return "ciff";
        case ContainerBlockKind::MakerNote: return "makernote";
        case ContainerBlockKind::Xmp: return "xmp";
        case ContainerBlockKind::XmpExtended: return "xmp_extended";
        case ContainerBlockKind::Jumbf: return "jumbf";
        case ContainerBlockKind::Icc: return "icc";
        case ContainerBlockKind::IptcIim: return "iptc_iim";
        case ContainerBlockKind::PhotoshopIrB: return "photoshop_irb";
        case ContainerBlockKind::Mpf: return "mpf";
        case ContainerBlockKind::Comment: return "comment";
        case ContainerBlockKind::Text: return "text";
        case ContainerBlockKind::CompressedMetadata:
            return "compressed_metadata";
        }
        return "unknown";
    }


    static const char* compression_name(BlockCompression compression) noexcept
    {
        switch (compression) {
        case BlockCompression::None: return "none";
        case BlockCompression::Deflate: return "deflate";
        case BlockCompression::Brotli: return "brotli";
        }
        return "unknown";
    }


    static const char* chunking_name(BlockChunking chunking) noexcept
    {
        switch (chunking) {
        case BlockChunking::None: return "none";
        case BlockChunking::JpegApp2SeqTotal: return "jpeg_app2_seq_total";
        case BlockChunking::JpegXmpExtendedGuidOffset:
            return "jpeg_xmp_extended_guid_offset";
        case BlockChunking::GifSubBlocks: return "gif_sub_blocks";
        case BlockChunking::BmffExifTiffOffsetU32Be:
            return "bmff_exif_tiff_offset_u32be";
        case BlockChunking::BrobU32BeRealTypePrefix:
            return "brob_u32be_real_type_prefix";
        case BlockChunking::Jp2UuidPayload: return "jp2_uuid_payload";
        case BlockChunking::PsIrB8Bim: return "ps_irb_8bim";
        }
        return "unknown";
    }


    static const char* tiff_type_name(uint16_t code) noexcept
    {
        switch (code) {
        case 1: return "BYTE";
        case 2: return "ASCII";
        case 3: return "SHORT";
        case 4: return "LONG";
        case 5: return "RATIONAL";
        case 6: return "SBYTE";
        case 7: return "UNDEFINED";
        case 8: return "SSHORT";
        case 9: return "SLONG";
        case 10: return "SRATIONAL";
        case 11: return "FLOAT";
        case 12: return "DOUBLE";
        case 13: return "IFD";
        case 16: return "LONG8";
        case 17: return "SLONG8";
        case 18: return "IFD8";
        case 129: return "UTF8";
        default: return "UNKNOWN";
        }
    }


    static std::string_view arena_string(const ByteArena& arena,
                                         ByteSpan span) noexcept
    {
        const std::span<const std::byte> bytes = arena.span(span);
        return std::string_view(reinterpret_cast<const char*>(bytes.data()),
                                bytes.size());
    }


    static bool parse_u64_arg(const char* s, uint64_t* out)
    {
        return tool_parse::parse_decimal_u64(s, out);
    }


    static void append_double_fixed6_trim(double d, std::string* out)
    {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "%.6f", d);
        size_t len = std::strlen(buf);
        while (len > 0 && buf[len - 1] == '0') {
            len -= 1;
        }
        if (len > 0 && buf[len - 1] == '.') {
            len -= 1;
        }
        out->append(buf, len);
    }


    static uint32_t meta_element_size(MetaElementType type) noexcept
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
        case MetaElementType::F64: return 8U;
        case MetaElementType::URational:
        case MetaElementType::SRational: return 8U;
        }
        return 0U;
    }


    static void append_u64(uint64_t v, std::string* out)
    {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%llu",
                      static_cast<unsigned long long>(v));
        out->append(buf);
    }


    static void append_i64(int64_t v, std::string* out)
    {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(v));
        out->append(buf);
    }

    static void mark_corrupted_text(std::string* s) noexcept
    {
        if (!s) {
            return;
        }
        const std::string escaped = *s;
        s->clear();
        s->append("<CORRUPTED_TEXT:unsafe_console_text:");
        s->append(escaped);
        s->push_back('>');
    }


    static void append_element_raw(MetaElementType type,
                                   std::span<const std::byte> elem,
                                   std::string* out)
    {
        switch (type) {
        case MetaElementType::U8:
            append_u64(static_cast<uint64_t>(static_cast<uint8_t>(elem[0])),
                       out);
            return;
        case MetaElementType::I8:
            append_i64(static_cast<int64_t>(
                           static_cast<int8_t>(static_cast<uint8_t>(elem[0]))),
                       out);
            return;
        case MetaElementType::U16: {
            uint16_t v = 0;
            std::memcpy(&v, elem.data(), 2);
            append_u64(static_cast<uint64_t>(v), out);
            return;
        }
        case MetaElementType::I16: {
            int16_t v = 0;
            std::memcpy(&v, elem.data(), 2);
            append_i64(static_cast<int64_t>(v), out);
            return;
        }
        case MetaElementType::U32: {
            uint32_t v = 0;
            std::memcpy(&v, elem.data(), 4);
            append_u64(static_cast<uint64_t>(v), out);
            return;
        }
        case MetaElementType::I32: {
            int32_t v = 0;
            std::memcpy(&v, elem.data(), 4);
            append_i64(static_cast<int64_t>(v), out);
            return;
        }
        case MetaElementType::U64: {
            uint64_t v = 0;
            std::memcpy(&v, elem.data(), 8);
            append_u64(v, out);
            return;
        }
        case MetaElementType::I64: {
            int64_t v = 0;
            std::memcpy(&v, elem.data(), 8);
            append_i64(v, out);
            return;
        }
        case MetaElementType::F32: {
            uint32_t bits = 0;
            std::memcpy(&bits, elem.data(), 4);
            float f = 0.0F;
            std::memcpy(&f, &bits, sizeof(float));
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%g", static_cast<double>(f));
            out->append(buf);
            return;
        }
        case MetaElementType::F64: {
            uint64_t bits = 0;
            std::memcpy(&bits, elem.data(), 8);
            double d = 0.0;
            std::memcpy(&d, &bits, sizeof(double));
            char buf[128];
            std::snprintf(buf, sizeof(buf), "%g", d);
            out->append(buf);
            return;
        }
        case MetaElementType::URational: {
            URational r;
            std::memcpy(&r, elem.data(), sizeof(URational));
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%u/%u",
                          static_cast<unsigned>(r.numer),
                          static_cast<unsigned>(r.denom));
            out->append(buf);
            return;
        }
        case MetaElementType::SRational: {
            SRational r;
            std::memcpy(&r, elem.data(), sizeof(SRational));
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%d/%d", static_cast<int>(r.numer),
                          static_cast<int>(r.denom));
            out->append(buf);
            return;
        }
        }
    }


    static void append_element_value(MetaElementType type,
                                     std::span<const std::byte> elem,
                                     std::string* out)
    {
        if (type == MetaElementType::URational) {
            URational r;
            std::memcpy(&r, elem.data(), sizeof(URational));
            if (r.denom == 0U) {
                out->append("-");
                return;
            }
            append_double_fixed6_trim(static_cast<double>(r.numer)
                                          / static_cast<double>(r.denom),
                                      out);
            return;
        }
        if (type == MetaElementType::SRational) {
            SRational r;
            std::memcpy(&r, elem.data(), sizeof(SRational));
            if (r.denom == 0) {
                out->append("-");
                return;
            }
            append_double_fixed6_trim(static_cast<double>(r.numer)
                                          / static_cast<double>(r.denom),
                                      out);
            return;
        }
        append_element_raw(type, elem, out);
    }


    static uint32_t safe_array_count(const ByteArena& arena,
                                     const MetaValue& value) noexcept
    {
        if (value.kind != MetaValueKind::Array) {
            return value.count;
        }
        const std::span<const std::byte> raw = arena.span(value.data.span);
        const uint32_t elem_size = meta_element_size(value.elem_type);
        if (elem_size == 0U) {
            return 0U;
        }
        const uint32_t available = static_cast<uint32_t>(raw.size()
                                                         / elem_size);
        return (value.count < available) ? value.count : available;
    }


    static std::string value_type_string(const ByteArena& arena,
                                         const MetaValue& value)
    {
        switch (value.kind) {
        case MetaValueKind::Empty: return "empty";
        case MetaValueKind::Text: return "text";
        case MetaValueKind::Bytes: {
            const std::span<const std::byte> b = arena.span(value.data.span);
            char buf[64];
            std::snprintf(buf, sizeof(buf), "bytes[%zu]", b.size());
            return std::string(buf);
        }
        case MetaValueKind::Array: {
            const uint32_t n = safe_array_count(arena, value);
            char buf[64];
            std::snprintf(buf, sizeof(buf), "array[%u]",
                          static_cast<unsigned>(n));
            return std::string(buf);
        }
        case MetaValueKind::Scalar: break;
        }

        switch (value.elem_type) {
        case MetaElementType::U8:
        case MetaElementType::U16:
        case MetaElementType::U32:
        case MetaElementType::U64: return "u";
        case MetaElementType::I8:
        case MetaElementType::I16:
        case MetaElementType::I32:
        case MetaElementType::I64: return "i";
        case MetaElementType::F32: return "f32";
        case MetaElementType::F64: return "f64";
        case MetaElementType::URational: return "urational";
        case MetaElementType::SRational: return "srational";
        }
        return "scalar";
    }


    static void format_value_pair(const MetaStore& store,
                                  const MetaValue& value, uint32_t max_elements,
                                  uint32_t max_bytes, std::string* raw_out,
                                  std::string* val_out)
    {
        raw_out->clear();
        val_out->clear();

        const ByteArena& arena = store.arena();
        switch (value.kind) {
        case MetaValueKind::Empty:
            raw_out->append("-");
            val_out->append("-");
            return;
        case MetaValueKind::Text: {
            const std::string_view s = arena_string(arena, value.data.span);
            const bool dangerous = append_console_escaped_ascii(s, max_bytes,
                                                                raw_out);
            if (dangerous) {
                *val_out = *raw_out;
                mark_corrupted_text(val_out);
            } else {
                *val_out = *raw_out;
            }
            return;
        }
        case MetaValueKind::Bytes: {
            const std::span<const std::byte> b = arena.span(value.data.span);
            raw_out->append("0x");
            append_hex_bytes(b, max_bytes, raw_out);
            *val_out = *raw_out;
            return;
        }
        case MetaValueKind::Scalar: break;
        case MetaValueKind::Array: break;
        }

        if (value.kind == MetaValueKind::Scalar) {
            switch (value.elem_type) {
            case MetaElementType::U8:
            case MetaElementType::U16:
            case MetaElementType::U32:
            case MetaElementType::U64:
                append_u64(value.data.u64, raw_out);
                *val_out = *raw_out;
                return;
            case MetaElementType::I8:
            case MetaElementType::I16:
            case MetaElementType::I32:
            case MetaElementType::I64:
                append_i64(value.data.i64, raw_out);
                *val_out = *raw_out;
                return;
            case MetaElementType::F32: {
                float f = 0.0F;
                std::memcpy(&f, &value.data.f32_bits, sizeof(float));
                char buf[64];
                std::snprintf(buf, sizeof(buf), "%g", static_cast<double>(f));
                raw_out->append(buf);
                *val_out = *raw_out;
                return;
            }
            case MetaElementType::F64: {
                double d = 0.0;
                std::memcpy(&d, &value.data.f64_bits, sizeof(double));
                char buf[128];
                std::snprintf(buf, sizeof(buf), "%g", d);
                raw_out->append(buf);
                *val_out = *raw_out;
                return;
            }
            case MetaElementType::URational: {
                char buf[64];
                std::snprintf(buf, sizeof(buf), "%u/%u",
                              static_cast<unsigned>(value.data.ur.numer),
                              static_cast<unsigned>(value.data.ur.denom));
                raw_out->append(buf);
                if (value.data.ur.denom == 0U) {
                    val_out->append("-");
                } else {
                    append_double_fixed6_trim(
                        static_cast<double>(value.data.ur.numer)
                            / static_cast<double>(value.data.ur.denom),
                        val_out);
                }
                return;
            }
            case MetaElementType::SRational: {
                char buf[64];
                std::snprintf(buf, sizeof(buf), "%d/%d",
                              static_cast<int>(value.data.sr.numer),
                              static_cast<int>(value.data.sr.denom));
                raw_out->append(buf);
                if (value.data.sr.denom == 0) {
                    val_out->append("-");
                } else {
                    append_double_fixed6_trim(
                        static_cast<double>(value.data.sr.numer)
                            / static_cast<double>(value.data.sr.denom),
                        val_out);
                }
                return;
            }
            }
        }

        const std::span<const std::byte> raw = arena.span(value.data.span);
        const uint32_t elem_size = meta_element_size(value.elem_type);
        const uint32_t n         = safe_array_count(arena, value);
        const uint32_t shown     = (n < max_elements) ? n : max_elements;

        for (uint32_t i = 0; i < shown; ++i) {
            if (i != 0) {
                raw_out->append(", ");
                val_out->append(", ");
            }
            const std::span<const std::byte> elem
                = raw.subspan(static_cast<size_t>(i) * elem_size, elem_size);
            append_element_raw(value.elem_type, elem, raw_out);
            append_element_value(value.elem_type, elem, val_out);
        }
        if (shown < n) {
            raw_out->append(", ...");
            val_out->append(", ...");
        }
    }


    struct TableRow final {
        uint32_t idx = 0;
        std::string idx_s;
        std::string tag_s;
        std::string name_s;
        std::string tag_type_s;
        std::string count_s;
        std::string type_s;
        std::string raw_s;
        std::string val_s;
    };

    static bool row_less_by_idx(const TableRow& a, const TableRow& b) noexcept
    {
        return a.idx < b.idx;
    }


    static void print_line(char ch, size_t count)
    {
        for (size_t i = 0; i < count; ++i) {
            std::putchar(static_cast<int>(ch));
        }
        std::putchar('\n');
    }


    static void print_cell(std::string_view text, size_t width)
    {
        const std::string safe = tool_cli::terminal_safe_ascii(text);
        const size_t maxp      = (safe.size() < width) ? safe.size() : width;
        const int w       = static_cast<int>(width);
        const int p       = static_cast<int>(maxp);
        std::printf("%-*.*s", w, p, safe.data());
    }


    static size_t print_cell_width(std::string_view text)
    {
        return tool_cli::terminal_safe_ascii_size(text);
    }


    static void truncate_cell(std::string* s, uint32_t max_chars)
    {
        const size_t max_len = static_cast<size_t>(max_chars);
        if (max_len == 0U) {
            return;
        }

        if (s->size() <= max_len
            && tool_cli::terminal_safe_ascii_size(*s) <= max_len) {
            return;
        }
        // Escaping never shortens text. Only the prefix can reach the cell.
        const std::string safe = tool_cli::terminal_safe_ascii(
            std::string_view(*s).substr(0U, max_len));
        if (max_len <= 3) {
            s->assign(safe.data(), max_len);
            return;
        }
        s->assign(safe.data(), max_len - 3U);
        s->append("...");
    }


    static void print_exif_block_table(const MetaStore& store, BlockId block,
                                       std::string_view ifd,
                                       std::span<const EntryId> ids,
                                       uint32_t max_elements,
                                       uint32_t max_bytes,
                                       uint32_t max_cell_chars)
    {
        std::vector<TableRow> rows;
        rows.reserve(ids.size());

        for (size_t i = 0; i < ids.size(); ++i) {
            const Entry& entry = store.entry(ids[i]);
            if (entry.key.kind != MetaKeyKind::ExifTag) {
                continue;
            }
            const uint16_t tag       = entry.key.data.exif_tag.tag;
            const uint16_t wire_type = entry.origin.wire_type.code;

            TableRow row;
            row.idx = entry.origin.order_in_block;
            {
                char buf[32];
                std::snprintf(buf, sizeof(buf), "%u",
                              static_cast<unsigned>(row.idx));
                row.idx_s = buf;
            }
            {
                char buf[16];
                std::snprintf(buf, sizeof(buf), "0x%04X",
                              static_cast<unsigned>(tag));
                row.tag_s = buf;
            }
            {
                const std::string_view name
                    = exif_entry_name(store, entry,
                                      ExifTagNamePolicy::ExifToolCompat);
                if (name.empty()) {
                    row.name_s = "-";
                } else {
                    row.name_s.assign(name.data(), name.size());
                }
            }
            {
                char buf[32];
                std::snprintf(buf, sizeof(buf), "%u(%s)",
                              static_cast<unsigned>(wire_type),
                              tiff_type_name(wire_type));
                row.tag_type_s = buf;
            }
            {
                char buf[32];
                std::snprintf(buf, sizeof(buf), "%u",
                              static_cast<unsigned>(entry.origin.wire_count));
                row.count_s = buf;
            }

            row.type_s = value_type_string(store.arena(), entry.value);
            format_value_pair(store, entry.value, max_elements, max_bytes,
                              &row.raw_s, &row.val_s);
            truncate_cell(&row.raw_s, max_cell_chars);
            truncate_cell(&row.val_s, max_cell_chars);

            rows.push_back(std::move(row));
        }

        std::sort(rows.begin(), rows.end(), row_less_by_idx);

        size_t w_idx      = std::strlen("idx");
        size_t w_tag      = print_cell_width(ifd);
        size_t w_name     = std::strlen("name");
        size_t w_tag_type = std::strlen("tag type");
        size_t w_count    = std::strlen("count");
        size_t w_type     = std::strlen("type");
        size_t w_raw      = std::strlen("raw val");
        size_t w_val      = std::strlen("val");

        for (size_t i = 0; i < rows.size(); ++i) {
            const TableRow& r = rows[i];
            const size_t idx_width      = print_cell_width(r.idx_s);
            const size_t tag_width      = print_cell_width(r.tag_s);
            const size_t name_width     = print_cell_width(r.name_s);
            const size_t tag_type_width = print_cell_width(r.tag_type_s);
            const size_t count_width    = print_cell_width(r.count_s);
            const size_t type_width     = print_cell_width(r.type_s);
            const size_t raw_width      = print_cell_width(r.raw_s);
            const size_t val_width      = print_cell_width(r.val_s);
            if (idx_width > w_idx)
                w_idx = idx_width;
            if (tag_width > w_tag)
                w_tag = tag_width;
            if (name_width > w_name)
                w_name = name_width;
            if (tag_type_width > w_tag_type)
                w_tag_type = tag_type_width;
            if (count_width > w_count)
                w_count = count_width;
            if (type_width > w_type)
                w_type = type_width;
            if (raw_width > w_raw)
                w_raw = raw_width;
            if (val_width > w_val)
                w_val = val_width;
        }

        const size_t total_width = 1U + w_idx + 3U + w_tag + 3U + w_name + 3U
                                   + w_tag_type + 3U + w_count + 3U + w_type
                                   + 3U + w_raw + 3U + w_val;

        const std::string safe_ifd = tool_cli::terminal_safe_ascii(ifd);
        print_line('=', total_width);
        std::printf(" ifd=%.*s block=%u entries=%zu\n",
                    static_cast<int>(safe_ifd.size()), safe_ifd.data(),
                    static_cast<unsigned>(block), rows.size());
        print_line('=', total_width);

        std::putchar(' ');
        print_cell("idx", w_idx);
        std::fputs(" | ", stdout);
        print_cell(ifd, w_tag);
        std::fputs(" | ", stdout);
        print_cell("name", w_name);
        std::fputs(" | ", stdout);
        print_cell("tag type", w_tag_type);
        std::fputs(" | ", stdout);
        print_cell("count", w_count);
        std::fputs(" | ", stdout);
        print_cell("type", w_type);
        std::fputs(" | ", stdout);
        print_cell("raw val", w_raw);
        std::fputs(" | ", stdout);
        print_cell("val", w_val);
        std::putchar('\n');

        print_line('-', total_width);

        for (size_t i = 0; i < rows.size(); ++i) {
            const TableRow& r = rows[i];
            std::putchar(' ');
            print_cell(r.idx_s, w_idx);
            std::fputs(" | ", stdout);
            print_cell(r.tag_s, w_tag);
            std::fputs(" | ", stdout);
            print_cell(r.name_s, w_name);
            std::fputs(" | ", stdout);
            print_cell(r.tag_type_s, w_tag_type);
            std::fputs(" | ", stdout);
            print_cell(r.count_s, w_count);
            std::fputs(" | ", stdout);
            print_cell(r.type_s, w_type);
            std::fputs(" | ", stdout);
            print_cell(r.raw_s, w_raw);
            std::fputs(" | ", stdout);
            print_cell(r.val_s, w_val);
            std::putchar('\n');
        }

        print_line('=', total_width);
    }


    static const char* icc_header_field_name(uint32_t offset) noexcept
    {
        switch (offset) {
        case 0: return "profile_size";
        case 4: return "cmm_type";
        case 8: return "version";
        case 12: return "class";
        case 16: return "data_space";
        case 20: return "pcs";
        case 24: return "date_time";
        case 36: return "signature";
        case 40: return "platform";
        case 44: return "flags";
        case 48: return "manufacturer";
        case 52: return "model";
        case 56: return "attributes";
        case 64: return "rendering_intent";
        case 68: return "pcs_illuminant";
        case 80: return "creator";
        case 84: return "profile_id";
        default: return "-";
        }
    }


    static bool icc_header_field_is_fourcc(uint32_t offset) noexcept
    {
        switch (offset) {
        case 4:   // cmm_type
        case 12:  // class
        case 16:  // data_space
        case 20:  // pcs
        case 36:  // signature
        case 40:  // platform
        case 48:  // manufacturer
        case 52:  // model
        case 80:  // creator
            return true;
        default: return false;
        }
    }


    static std::string fourcc_string(uint32_t v)
    {
        char s[5];
        s[0] = static_cast<char>((v >> 24) & 0xFF);
        s[1] = static_cast<char>((v >> 16) & 0xFF);
        s[2] = static_cast<char>((v >> 8) & 0xFF);
        s[3] = static_cast<char>((v >> 0) & 0xFF);
        s[4] = '\0';

        bool printable = true;
        for (int i = 0; i < 4; ++i) {
            const unsigned char c = static_cast<unsigned char>(s[i]);
            if (c < 0x20U || c > 0x7EU) {
                printable = false;
                break;
            }
        }
        if (printable) {
            return std::string(s, 4);
        }
        char buf[16];
        std::snprintf(buf, sizeof(buf), "0x%08X", static_cast<unsigned>(v));
        return std::string(buf);
    }

    static bool format_icc_interpreted_value(const MetaStore& store,
                                             const Entry& entry,
                                             uint32_t max_elements,
                                             uint32_t max_bytes,
                                             std::string* out)
    {
        if (!out) {
            return false;
        }
        out->clear();
        if (entry.key.kind != MetaKeyKind::IccTag
            || entry.value.kind != MetaValueKind::Bytes) {
            return false;
        }
        const std::span<const std::byte> raw = store.arena().span(
            entry.value.data.span);
        std::string rendered;
        if (!format_icc_tag_display_value(entry.key.data.icc_tag.signature, raw,
                                          max_elements, max_bytes, &rendered)) {
            return false;
        }
        const bool dangerous = append_console_escaped_ascii(rendered, max_bytes,
                                                            out);
        if (dangerous) {
            mark_corrupted_text(out);
        }
        return true;
    }


    static const char* photoshop_resource_name(uint16_t id) noexcept
    {
        const std::string_view name = photoshop_irb_resource_name(id);
        if (name.empty()) {
            return "-";
        }
        return name.data();
    }


    static bool bytes_look_ascii(std::span<const std::byte> bytes) noexcept
    {
        if (bytes.empty()) {
            return false;
        }
        for (size_t i = 0; i < bytes.size(); ++i) {
            const unsigned char c = static_cast<unsigned char>(
                std::to_integer<uint8_t>(bytes[i]));
            if (c == 0) {
                return false;
            }
            if (c < 0x09U || (c > 0x0DU && c < 0x20U) || c > 0x7EU) {
                return false;
            }
        }
        return true;
    }

    static bool str_starts_with(std::string_view s,
                                std::string_view prefix) noexcept
    {
        return s.size() >= prefix.size()
               && s.substr(0, prefix.size()) == prefix;
    }

    static uint8_t bmff_field_group(std::string_view field) noexcept
    {
        if (str_starts_with(field, "ftyp.")) {
            return 0U;
        }
        if (str_starts_with(field, "meta.")) {
            return 1U;
        }
        if (str_starts_with(field, "primary.width")
            || str_starts_with(field, "primary.height")
            || str_starts_with(field, "primary.rotation_degrees")
            || str_starts_with(field, "primary.mirror")) {
            return 2U;
        }
        if (str_starts_with(field, "iref.")
            && !str_starts_with(field, "iref.auxl.")) {
            return 3U;
        }
        if (str_starts_with(field, "iref.auxl.")) {
            return 4U;
        }
        if (str_starts_with(field, "aux.")) {
            return 5U;
        }
        if (str_starts_with(field, "primary.auxl_")
            || str_starts_with(field, "primary.alpha_")
            || str_starts_with(field, "primary.depth_")
            || str_starts_with(field, "primary.disparity_")
            || str_starts_with(field, "primary.matte_")
            || str_starts_with(field, "primary.dimg_")
            || str_starts_with(field, "primary.thmb_")
            || str_starts_with(field, "primary.cdsc_")) {
            return 6U;
        }
        if (str_starts_with(field, "primary.")) {
            return 7U;
        }
        return 8U;
    }

    static std::string_view bmff_group_label(uint8_t group) noexcept
    {
        switch (group) {
        case 0U: return "ftyp";
        case 1U: return "meta";
        case 2U: return "primary core";
        case 3U: return "iref";
        case 4U: return "iref.auxl";
        case 5U: return "aux";
        case 6U: return "primary links";
        case 7U: return "primary other";
        default: return "other";
        }
    }


    static void print_generic_block_table(const MetaStore& store, BlockId block,
                                          std::string_view block_name,
                                          std::span<const EntryId> ids,
                                          uint32_t max_elements,
                                          uint32_t max_bytes,
                                          uint32_t max_cell_chars)
    {
        struct Row final {
            uint32_t idx  = 0;
            uint8_t group = 0;
            std::string idx_s;
            std::string key_s;
            std::string name_s;
            std::string type_s;
            std::string raw_s;
            std::string val_s;
        };

        std::vector<Row> rows;
        rows.reserve(ids.size());

        for (size_t i = 0; i < ids.size(); ++i) {
            const Entry& entry = store.entry(ids[i]);

            Row row;
            row.idx = entry.origin.order_in_block;
            {
                char buf[32];
                std::snprintf(buf, sizeof(buf), "%u",
                              static_cast<unsigned>(row.idx));
                row.idx_s = buf;
            }

            switch (entry.key.kind) {
            case MetaKeyKind::Comment:
                row.key_s  = "comment";
                row.name_s = "-";
                break;
            case MetaKeyKind::ExrAttribute: {
                char buf[32];
                std::snprintf(buf, sizeof(buf), "part:%u",
                              static_cast<unsigned>(
                                  entry.key.data.exr_attribute.part_index));
                row.key_s = buf;
                const std::string_view n
                    = arena_string(store.arena(),
                                   entry.key.data.exr_attribute.name);
                const bool dangerous
                    = append_console_escaped_ascii(n, max_bytes, &row.name_s);
                if (dangerous) {
                    mark_corrupted_text(&row.name_s);
                }
                break;
            }
            case MetaKeyKind::IptcDataset: {
                char buf[32];
                std::snprintf(
                    buf, sizeof(buf), "%u:%u",
                    static_cast<unsigned>(entry.key.data.iptc_dataset.record),
                    static_cast<unsigned>(entry.key.data.iptc_dataset.dataset));
                row.key_s  = buf;
                row.name_s = "-";
                break;
            }
            case MetaKeyKind::PhotoshopIrb: {
                char buf[32];
                std::snprintf(buf, sizeof(buf), "0x%04X",
                              static_cast<unsigned>(
                                  entry.key.data.photoshop_irb.resource_id));
                row.key_s  = buf;
                row.name_s = photoshop_resource_name(
                    entry.key.data.photoshop_irb.resource_id);
                break;
            }
            case MetaKeyKind::PhotoshopIrbField: {
                char buf[64];
                const std::string_view field
                    = arena_string(store.arena(),
                                   entry.key.data.photoshop_irb_field.field);
                std::snprintf(
                    buf, sizeof(buf), "0x%04X:%.*s",
                    static_cast<unsigned>(
                        entry.key.data.photoshop_irb_field.resource_id),
                    static_cast<int>(field.size()), field.data());
                row.key_s  = buf;
                row.name_s = photoshop_resource_name(
                    entry.key.data.photoshop_irb_field.resource_id);
                break;
            }
            case MetaKeyKind::IccHeaderField: {
                char buf[32];
                std::snprintf(buf, sizeof(buf), "0x%X",
                              static_cast<unsigned>(
                                  entry.key.data.icc_header_field.offset));
                row.key_s  = buf;
                row.name_s = icc_header_field_name(
                    entry.key.data.icc_header_field.offset);
                break;
            }
            case MetaKeyKind::IccTag: {
                row.key_s = fourcc_string(entry.key.data.icc_tag.signature);
                const std::string_view name = icc_tag_name(
                    entry.key.data.icc_tag.signature);
                if (!name.empty()) {
                    row.name_s.assign(name.data(), name.size());
                } else {
                    row.name_s = "-";
                }
                break;
            }
            case MetaKeyKind::PrintImField: {
                const std::string_view field
                    = arena_string(store.arena(),
                                   entry.key.data.printim_field.field);
                row.key_s.assign(field.data(), field.size());
                row.name_s = "-";
                break;
            }
            case MetaKeyKind::BmffField: {
                const std::string_view field
                    = arena_string(store.arena(),
                                   entry.key.data.bmff_field.field);
                row.key_s.assign(field.data(), field.size());
                row.name_s = "-";
                break;
            }
            case MetaKeyKind::JumbfField: {
                const std::string_view field
                    = arena_string(store.arena(),
                                   entry.key.data.jumbf_field.field);
                row.key_s.assign(field.data(), field.size());
                row.name_s = "-";
                break;
            }
            case MetaKeyKind::JumbfCborKey: {
                const std::string_view key
                    = arena_string(store.arena(),
                                   entry.key.data.jumbf_cbor_key.key);
                row.key_s.assign(key.data(), key.size());
                row.name_s = "-";
                break;
            }
            case MetaKeyKind::PngText: {
                const std::string_view keyword
                    = arena_string(store.arena(),
                                   entry.key.data.png_text.keyword);
                const std::string_view field
                    = arena_string(store.arena(),
                                   entry.key.data.png_text.field);
                row.key_s.assign(keyword.data(), keyword.size());
                row.name_s.assign(field.data(), field.size());
                break;
            }
            case MetaKeyKind::GeotiffKey: {
                char buf[32];
                std::snprintf(buf, sizeof(buf), "%u",
                              static_cast<unsigned>(
                                  entry.key.data.geotiff_key.key_id));
                row.key_s  = buf;
                row.name_s = geotiff_key_name(
                    entry.key.data.geotiff_key.key_id);
                if (row.name_s.empty()) {
                    row.name_s = "-";
                }
                break;
            }
            default:
                row.key_s  = "-";
                row.name_s = "-";
                break;
            }

            row.type_s = value_type_string(store.arena(), entry.value);
            format_value_pair(store, entry.value, max_elements, max_bytes,
                              &row.raw_s, &row.val_s);

            if (entry.key.kind == MetaKeyKind::IccHeaderField
                && entry.value.kind == MetaValueKind::Bytes) {
                const std::span<const std::byte> b = store.arena().span(
                    entry.value.data.span);
                if (b.size() == 4 && bytes_look_ascii(b)) {
                    row.val_s.clear();
                    row.val_s.append(reinterpret_cast<const char*>(b.data()),
                                     b.size());
                }
            } else if (entry.key.kind == MetaKeyKind::IccHeaderField
                       && entry.value.kind == MetaValueKind::Scalar
                       && entry.value.elem_type == MetaElementType::U32
                       && icc_header_field_is_fourcc(
                           entry.key.data.icc_header_field.offset)) {
                row.val_s = fourcc_string(
                    static_cast<uint32_t>(entry.value.data.u64));
            } else if (entry.key.kind == MetaKeyKind::IccTag) {
                std::string interpreted;
                if (format_icc_interpreted_value(store, entry, max_elements,
                                                 max_bytes, &interpreted)) {
                    row.val_s = std::move(interpreted);
                }
            }

            if (entry.key.kind == MetaKeyKind::IptcDataset
                && entry.value.kind == MetaValueKind::Bytes) {
                const std::span<const std::byte> b = store.arena().span(
                    entry.value.data.span);
                if (bytes_look_ascii(b)) {
                    row.val_s.clear();
                    const std::string_view s(reinterpret_cast<const char*>(
                                                 b.data()),
                                             b.size());
                    const bool dangerous
                        = append_console_escaped_ascii(s, max_bytes,
                                                       &row.val_s);
                    if (dangerous) {
                        mark_corrupted_text(&row.val_s);
                    }
                }
            }

            if (entry.key.kind == MetaKeyKind::BmffField) {
                const std::string_view field
                    = arena_string(store.arena(),
                                   entry.key.data.bmff_field.field);
                if (field == "ftyp.major_brand"
                    && entry.value.kind == MetaValueKind::Scalar
                    && entry.value.elem_type == MetaElementType::U32) {
                    row.val_s = fourcc_string(
                        static_cast<uint32_t>(entry.value.data.u64));
                } else if (field == "ftyp.compat_brands"
                           && entry.value.kind == MetaValueKind::Array
                           && entry.value.elem_type == MetaElementType::U32) {
                    row.val_s.clear();
                    const std::span<const std::byte> raw = store.arena().span(
                        entry.value.data.span);
                    const uint32_t n     = safe_array_count(store.arena(),
                                                            entry.value);
                    const uint32_t shown = (n < max_elements) ? n
                                                              : max_elements;
                    for (uint32_t j = 0; j < shown; ++j) {
                        if (j != 0) {
                            row.val_s.append(", ");
                        }
                        uint32_t v         = 0;
                        const uint64_t off = static_cast<uint64_t>(j) * 4ULL;
                        if (off + 4ULL > raw.size()) {
                            break;
                        }
                        std::memcpy(&v, raw.data() + static_cast<size_t>(off),
                                    4);
                        row.val_s.append(fourcc_string(v));
                    }
                    if (shown < n) {
                        row.val_s.append(", ...");
                    }
                }
            }

            if (block_name == "bmff") {
                row.group = bmff_field_group(row.key_s);
            }

            truncate_cell(&row.raw_s, max_cell_chars);
            truncate_cell(&row.val_s, max_cell_chars);
            rows.push_back(std::move(row));
        }

        struct RowLess final {
            bool bmff_order = false;

            bool operator()(const Row& a, const Row& b) const noexcept
            {
                if (bmff_order) {
                    if (a.group != b.group) {
                        return a.group < b.group;
                    }
                    if (a.idx != b.idx) {
                        return a.idx < b.idx;
                    }
                    return a.key_s < b.key_s;
                }
                return a.idx < b.idx;
            }
        };
        RowLess less;
        less.bmff_order = (block_name == "bmff");
        std::sort(rows.begin(), rows.end(), less);

        size_t w_idx  = std::strlen("idx");
        size_t w_key  = std::strlen("key");
        size_t w_name = std::strlen("name");
        size_t w_type = std::strlen("type");
        size_t w_raw  = std::strlen("raw val");
        size_t w_val  = std::strlen("val");

        for (size_t i = 0; i < rows.size(); ++i) {
            const Row& r = rows[i];
            const size_t idx_width  = print_cell_width(r.idx_s);
            const size_t key_width  = print_cell_width(r.key_s);
            const size_t name_width = print_cell_width(r.name_s);
            const size_t type_width = print_cell_width(r.type_s);
            const size_t raw_width  = print_cell_width(r.raw_s);
            const size_t val_width  = print_cell_width(r.val_s);
            if (idx_width > w_idx)
                w_idx = idx_width;
            if (key_width > w_key)
                w_key = key_width;
            if (name_width > w_name)
                w_name = name_width;
            if (type_width > w_type)
                w_type = type_width;
            if (raw_width > w_raw)
                w_raw = raw_width;
            if (val_width > w_val)
                w_val = val_width;
        }

        const size_t total_width = 1U + w_idx + 3U + w_key + 3U + w_name + 3U
                                   + w_type + 3U + w_raw + 3U + w_val;

        print_line('=', total_width);
        std::printf(" %.*s block=%u entries=%zu\n",
                    static_cast<int>(block_name.size()), block_name.data(),
                    static_cast<unsigned>(block), rows.size());
        print_line('=', total_width);

        std::putchar(' ');
        print_cell("idx", w_idx);
        std::fputs(" | ", stdout);
        print_cell("key", w_key);
        std::fputs(" | ", stdout);
        print_cell("name", w_name);
        std::fputs(" | ", stdout);
        print_cell("type", w_type);
        std::fputs(" | ", stdout);
        print_cell("raw val", w_raw);
        std::fputs(" | ", stdout);
        print_cell("val", w_val);
        std::putchar('\n');

        print_line('-', total_width);

        const bool bmff_group_separators = (block_name == "bmff");
        for (size_t i = 0; i < rows.size(); ++i) {
            if (bmff_group_separators && i == 0) {
                const std::string_view label = bmff_group_label(rows[i].group);
                std::printf("# %.*s\n", static_cast<int>(label.size()),
                            label.data());
            }
            if (bmff_group_separators && i > 0
                && rows[i].group != rows[i - 1].group) {
                print_line('-', total_width);
                const std::string_view label = bmff_group_label(rows[i].group);
                std::printf("# %.*s\n", static_cast<int>(label.size()),
                            label.data());
            }
            const Row& r = rows[i];
            std::putchar(' ');
            print_cell(r.idx_s, w_idx);
            std::fputs(" | ", stdout);
            print_cell(r.key_s, w_key);
            std::fputs(" | ", stdout);
            print_cell(r.name_s, w_name);
            std::fputs(" | ", stdout);
            print_cell(r.type_s, w_type);
            std::fputs(" | ", stdout);
            print_cell(r.raw_s, w_raw);
            std::fputs(" | ", stdout);
            print_cell(r.val_s, w_val);
            std::putchar('\n');
        }

        print_line('=', total_width);
    }


    static void print_xmp_block_table(const MetaStore& store, BlockId block,
                                      std::span<const EntryId> ids,
                                      uint32_t max_elements, uint32_t max_bytes,
                                      uint32_t max_cell_chars)
    {
        struct Row final {
            uint32_t idx = 0;
            std::string idx_s;
            std::string schema_s;
            std::string path_s;
            std::string type_s;
            std::string raw_s;
            std::string val_s;
        };

        std::vector<Row> rows;
        rows.reserve(ids.size());

        for (size_t i = 0; i < ids.size(); ++i) {
            const Entry& entry = store.entry(ids[i]);
            if (entry.key.kind != MetaKeyKind::XmpProperty) {
                continue;
            }

            Row row;
            row.idx = entry.origin.order_in_block;
            {
                char buf[32];
                std::snprintf(buf, sizeof(buf), "%u",
                              static_cast<unsigned>(row.idx));
                row.idx_s = buf;
            }

            const std::string_view schema
                = arena_string(store.arena(),
                               entry.key.data.xmp_property.schema_ns);
            const std::string_view path
                = arena_string(store.arena(),
                               entry.key.data.xmp_property.property_path);

            {
                const bool dangerous
                    = append_console_escaped_ascii(schema, max_bytes,
                                                   &row.schema_s);
                if (dangerous) {
                    mark_corrupted_text(&row.schema_s);
                }
            }
            {
                const bool dangerous
                    = append_console_escaped_ascii(path, max_bytes,
                                                   &row.path_s);
                if (dangerous) {
                    mark_corrupted_text(&row.path_s);
                }
            }

            const char* container_type = xmp_container_kind_name(
                xmp_container_kind(entry));
            row.type_s = container_type
                             ? container_type
                             : value_type_string(store.arena(), entry.value);
            format_value_pair(store, entry.value, max_elements, max_bytes,
                              &row.raw_s, &row.val_s);

            truncate_cell(&row.schema_s, max_cell_chars);
            truncate_cell(&row.path_s, max_cell_chars);
            truncate_cell(&row.raw_s, max_cell_chars);
            truncate_cell(&row.val_s, max_cell_chars);

            rows.push_back(std::move(row));
        }

        struct RowLess final {
            bool operator()(const Row& a, const Row& b) const noexcept
            {
                return a.idx < b.idx;
            }
        };
        std::sort(rows.begin(), rows.end(), RowLess {});

        size_t w_idx    = std::strlen("idx");
        size_t w_schema = std::strlen("schema");
        size_t w_path   = std::strlen("path");
        size_t w_type   = std::strlen("type");
        size_t w_raw    = std::strlen("raw val");
        size_t w_val    = std::strlen("val");

        for (size_t i = 0; i < rows.size(); ++i) {
            const Row& row            = rows[i];
            const size_t idx_width    = print_cell_width(row.idx_s);
            const size_t schema_width = print_cell_width(row.schema_s);
            const size_t path_width   = print_cell_width(row.path_s);
            const size_t type_width   = print_cell_width(row.type_s);
            const size_t raw_width    = print_cell_width(row.raw_s);
            const size_t val_width    = print_cell_width(row.val_s);
            if (idx_width > w_idx)
                w_idx = idx_width;
            if (schema_width > w_schema)
                w_schema = schema_width;
            if (path_width > w_path)
                w_path = path_width;
            if (type_width > w_type)
                w_type = type_width;
            if (raw_width > w_raw)
                w_raw = raw_width;
            if (val_width > w_val)
                w_val = val_width;
        }

        const size_t total_width = 1U + w_idx + 3U + w_schema + 3U + w_path + 3U
                                   + w_type + 3U + w_raw + 3U + w_val;

        print_line('=', total_width);
        std::printf(" xmp block=%u entries=%zu\n", static_cast<unsigned>(block),
                    rows.size());
        print_line('=', total_width);

        std::fputs(" ", stdout);
        print_cell("idx", w_idx);
        std::fputs(" | ", stdout);
        print_cell("schema", w_schema);
        std::fputs(" | ", stdout);
        print_cell("path", w_path);
        std::fputs(" | ", stdout);
        print_cell("type", w_type);
        std::fputs(" | ", stdout);
        print_cell("raw val", w_raw);
        std::fputs(" | ", stdout);
        print_cell("val", w_val);
        std::putchar('\n');

        print_line('-', total_width);

        for (size_t i = 0; i < rows.size(); ++i) {
            const Row& r = rows[i];
            std::fputs(" ", stdout);
            print_cell(r.idx_s, w_idx);
            std::fputs(" | ", stdout);
            print_cell(r.schema_s, w_schema);
            std::fputs(" | ", stdout);
            print_cell(r.path_s, w_path);
            std::fputs(" | ", stdout);
            print_cell(r.type_s, w_type);
            std::fputs(" | ", stdout);
            print_cell(r.raw_s, w_raw);
            std::fputs(" | ", stdout);
            print_cell(r.val_s, w_val);
            std::putchar('\n');
        }

        print_line('=', total_width);
    }


    static bool parse_u32_arg(const char* s, uint32_t* out)
    {
        return tool_parse::parse_decimal_u32(s, out);
    }


    static void usage(const char* argv0)
    {
        std::printf("usage: %s [options] <file> [file...]\n", argv0);
        std::printf("options:\n");
        std::printf("  --version            print build info and exit\n");
        std::printf("  --no-build-info      hide build info header\n");
        std::printf("  --no-blocks           hide container block summary\n");
        std::printf(
            "  --xmp-sidecar         also read sidecar XMP (<file>.xmp and <basename>.xmp)\n");
        std::printf(
            "  --preserve-custom-xmp-structures retain custom containers and fail on incomplete XMP\n");
        std::printf(
            "  --no-pointer-tags     do not store pointer tags (0x8769/0x8825/0xA005/0x014A)\n");
        std::printf(
            "  --makernotes          attempt MakerNote decode (best-effort)\n");
        std::printf(
            "  --no-printim          do not decode PrintIM (0xC4A5) into fields\n");
        std::printf(
            "  --max-elements N      max array elements to print (default: 16)\n");
        std::printf(
            "  --max-bytes N         max bytes to print for text/bytes (default: 256)\n");
        std::printf(
            "  --max-cell-chars N    max chars per table cell (default: 32)\n");
        std::printf(
            "  --max-file-bytes N    optional file mapping cap in bytes (default: 0=unlimited)\n");
        std::printf(
            "  --max-payload-bytes N max reassembled/decompressed payload bytes\n");
        std::printf("  --max-payload-parts N max payload part count\n");
        std::printf("  --max-exif-ifds N     max EXIF/TIFF IFD count\n");
        std::printf("  --max-exif-entries N  max EXIF/TIFF entries per IFD\n");
        std::printf("  --max-exif-total N    max total EXIF/TIFF entries\n");
        std::printf(
            "  --max-exif-value-bytes N max EXIF value bytes per tag\n");
        std::printf("  --max-xmp-input-bytes N  max XMP packet bytes\n");
        std::printf("\n");
        std::printf("capability legend:\n");
        std::printf("  scan   container/block discovery in file bytes\n");
        std::printf(
            "  decode structured metadata decode into MetaStore entries\n");
        std::printf(
            "  names  tag/key name mapping for human-readable output\n");
        std::printf(
            "  dump   sidecar/preview export support via metadump/thumdump\n");
        std::printf("  details: docs/metadata_support.md (draft)\n");
    }


    static void print_build_info_header()
    {
        std::string line1;
        std::string line2;
        format_build_info_lines(&line1, &line2);
        std::printf("%s\n", line1.c_str());
        std::printf("%s\n", line2.c_str());
    }

}  // namespace
}  // namespace openmeta

int
main(int argc, char** argv)
{
    using namespace openmeta;

    bool show_blocks     = true;
    bool show_build_info = true;
    bool xmp_sidecar     = false;
    OpenMetaResourcePolicy policy;
    policy.max_file_bytes = 0;
    SimpleMetaDecodeOptions decode_options;
    apply_resource_policy(policy, &decode_options.exif,
                          &decode_options.payload);
    apply_resource_policy(policy, &decode_options.xmp, &decode_options.exr,
                          &decode_options.jumbf, &decode_options.icc,
                          &decode_options.iptc, &decode_options.photoshop_irb);
    decode_options.xmp.malformed_mode = XmpDecodeMalformedMode::OutputTruncated;
    ExifDecodeOptions& exif_options   = decode_options.exif;
    exif_options.include_pointer_tags = true;
    exif_options.decode_embedded_containers = true;
    uint32_t max_elements                   = 16;
    uint32_t max_bytes                      = 256;
    uint32_t max_cell_chars                 = 32;
    uint64_t max_file_bytes                 = policy.max_file_bytes;

    int first_path = 1;
    for (int i = 1; i < argc; ++i) {
        const char* arg = argv[i];
        if (!arg) {
            continue;
        }
        if (std::strcmp(arg, "--help") == 0) {
            usage(argv[0]);
            return 0;
        }
        if (std::strcmp(arg, "--version") == 0) {
            print_build_info_header();
            return 0;
        }
        if (std::strcmp(arg, "--no-build-info") == 0) {
            show_build_info = false;
            first_path += 1;
            continue;
        }
        if (std::strcmp(arg, "--no-blocks") == 0) {
            show_blocks = false;
            first_path += 1;
            continue;
        }
        if (std::strcmp(arg, "--xmp-sidecar") == 0) {
            xmp_sidecar = true;
            first_path += 1;
            continue;
        }
        if (std::strcmp(arg, "--preserve-custom-xmp-structures") == 0) {
            decode_options.xmp.preserve_custom_structures = true;
            decode_options.xmp.malformed_mode
                = XmpDecodeMalformedMode::Malformed;
            first_path += 1;
            continue;
        }
        if (std::strcmp(arg, "--no-pointer-tags") == 0) {
            exif_options.include_pointer_tags = false;
            first_path += 1;
            continue;
        }
        if (std::strcmp(arg, "--makernotes") == 0) {
            exif_options.decode_makernote = true;
            first_path += 1;
            continue;
        }
        if (std::strcmp(arg, "--no-printim") == 0) {
            exif_options.decode_printim = false;
            first_path += 1;
            continue;
        }
        if (std::strcmp(arg, "--max-elements") == 0 && i + 1 < argc) {
            uint32_t v = 0;
            if (!parse_u32_arg(argv[i + 1], &v)) {
                std::fprintf(stderr, "invalid --max-elements value\n");
                return 2;
            }
            max_elements = v;
            i += 1;
            first_path += 2;
            continue;
        }
        if (std::strcmp(arg, "--max-bytes") == 0 && i + 1 < argc) {
            uint32_t v = 0;
            if (!parse_u32_arg(argv[i + 1], &v)) {
                std::fprintf(stderr, "invalid --max-bytes value\n");
                return 2;
            }
            max_bytes = v;
            i += 1;
            first_path += 2;
            continue;
        }
        if (std::strcmp(arg, "--max-cell-chars") == 0 && i + 1 < argc) {
            uint32_t v = 0;
            if (!parse_u32_arg(argv[i + 1], &v)) {
                std::fprintf(stderr, "invalid --max-cell-chars value\n");
                return 2;
            }
            max_cell_chars = v;
            i += 1;
            first_path += 2;
            continue;
        }
        if (std::strcmp(arg, "--max-file-bytes") == 0 && i + 1 < argc) {
            uint64_t v = 0;
            if (!parse_u64_arg(argv[i + 1], &v)) {
                std::fprintf(stderr, "invalid --max-file-bytes value\n");
                return 2;
            }
            max_file_bytes = v;
            i += 1;
            first_path += 2;
            continue;
        }
        if (std::strcmp(arg, "--max-payload-bytes") == 0 && i + 1 < argc) {
            uint64_t v = 0;
            if (!parse_u64_arg(argv[i + 1], &v) || v == 0U) {
                std::fprintf(stderr, "invalid --max-payload-bytes value\n");
                return 2;
            }
            decode_options.payload.limits.max_output_bytes = v;
            i += 1;
            first_path += 2;
            continue;
        }
        if (std::strcmp(arg, "--max-payload-parts") == 0 && i + 1 < argc) {
            uint32_t v = 0;
            if (!parse_u32_arg(argv[i + 1], &v) || v == 0U) {
                std::fprintf(stderr, "invalid --max-payload-parts value\n");
                return 2;
            }
            decode_options.payload.limits.max_parts = v;
            i += 1;
            first_path += 2;
            continue;
        }
        if (std::strcmp(arg, "--max-exif-ifds") == 0 && i + 1 < argc) {
            uint32_t v = 0;
            if (!parse_u32_arg(argv[i + 1], &v) || v == 0U) {
                std::fprintf(stderr, "invalid --max-exif-ifds value\n");
                return 2;
            }
            decode_options.exif.limits.max_ifds = v;
            i += 1;
            first_path += 2;
            continue;
        }
        if (std::strcmp(arg, "--max-exif-entries") == 0 && i + 1 < argc) {
            uint32_t v = 0;
            if (!parse_u32_arg(argv[i + 1], &v) || v == 0U) {
                std::fprintf(stderr, "invalid --max-exif-entries value\n");
                return 2;
            }
            decode_options.exif.limits.max_entries_per_ifd = v;
            i += 1;
            first_path += 2;
            continue;
        }
        if (std::strcmp(arg, "--max-exif-total") == 0 && i + 1 < argc) {
            uint32_t v = 0;
            if (!parse_u32_arg(argv[i + 1], &v) || v == 0U) {
                std::fprintf(stderr, "invalid --max-exif-total value\n");
                return 2;
            }
            decode_options.exif.limits.max_total_entries = v;
            i += 1;
            first_path += 2;
            continue;
        }
        if (std::strcmp(arg, "--max-exif-value-bytes") == 0 && i + 1 < argc) {
            uint64_t v = 0;
            if (!parse_u64_arg(argv[i + 1], &v) || v == 0U) {
                std::fprintf(stderr, "invalid --max-exif-value-bytes value\n");
                return 2;
            }
            decode_options.exif.limits.max_value_bytes = v;
            i += 1;
            first_path += 2;
            continue;
        }
        if (std::strcmp(arg, "--max-xmp-input-bytes") == 0 && i + 1 < argc) {
            uint64_t v = 0;
            if (!parse_u64_arg(argv[i + 1], &v) || v == 0U) {
                std::fprintf(stderr, "invalid --max-xmp-input-bytes value\n");
                return 2;
            }
            decode_options.xmp.limits.max_input_bytes = v;
            i += 1;
            first_path += 2;
            continue;
        }
        break;
    }

    if (argc <= first_path) {
        usage(argv[0]);
        return 2;
    }

    if (show_build_info) {
        print_build_info_header();
    }

    int exit_code = 0;
    for (int argi = first_path; argi < argc; ++argi) {
        const char* path = argv[argi];
        if (!path || !*path) {
            continue;
        }
        const std::string display_path = console_path(path);

        MappedFile file;
        uint64_t file_size        = 0U;
        const MappedFileStatus st = file.open_with_size(path, max_file_bytes,
                                                        file_size);
        if (st != MappedFileStatus::Ok) {
            if (st == MappedFileStatus::TooLarge) {
                std::fprintf(
                    stderr,
                    "metaread: refusing to read `%s` (size=%llu > --max-file-bytes=%llu)\n",
                    display_path.c_str(),
                    static_cast<unsigned long long>(file_size),
                    static_cast<unsigned long long>(max_file_bytes));
            } else if (st == MappedFileStatus::OpenFailed) {
                std::fprintf(stderr, "metaread: failed to open `%s`\n",
                             display_path.c_str());
            } else {
                std::fprintf(stderr, "metaread: failed to read `%s`\n",
                             display_path.c_str());
            }
            exit_code = 1;
            continue;
        }

        const std::span<const std::byte> bytes = file.bytes();

        std::printf("== %s\n", display_path.c_str());
        std::printf("size=%llu\n",
                    static_cast<unsigned long long>(file.size()));

        std::vector<ContainerBlockRef> blocks(128);
        std::vector<ExifIfdRef> ifd_refs(256);
        std::vector<std::byte> payload(1024 * 1024);
        std::vector<uint32_t> payload_parts(16384);

        MetaStore store;
        detail::XmpPacketReadState packets;
        SimpleMetaResult read = detail::simple_meta_read_growing_tracked(
            bytes, store, blocks, ifd_refs, payload, payload_parts,
            decode_options, xmp_sidecar ? &packets : nullptr);
        if (decode_options.xmp.preserve_custom_structures
            && !detail::structured_xmp_read_complete(read)) {
            std::fprintf(
                stderr,
                "metaread: incomplete structured XMP read for `%s` (scan=%s xmp=%s)\n",
                display_path.c_str(), scan_status_name(read.scan.status),
                xmp_status_name(read.xmp.status));
            exit_code = 1;
        }
        if (detail::read_limit_reached(read)) {
            std::fprintf(stderr, "metaread: metadata read limit exceeded\n");
            exit_code = 1;
            continue;
        }

        if (xmp_sidecar) {
            const uint64_t cap
                = detail::sidecar_byte_limit(decode_options.xmp.limits,
                                             max_file_bytes);
            for (const std::string& sp : detail::xmp_sidecar_candidates(path)) {
                if (sp.empty())
                    continue;
                MappedFile sidecar;
                uint64_t sc_size = 0U;
                const MappedFileStatus sc_st
                    = sidecar.open_with_size(sp.c_str(), cap, sc_size);
                if (sc_st == MappedFileStatus::OpenFailed)
                    continue;
                const std::string display_sp = console_path(sp.c_str());
                if (sc_st != MappedFileStatus::Ok) {
                    if (sc_st == MappedFileStatus::TooLarge) {
                        std::fprintf(
                            stderr,
                            "metaread: refusing to read sidecar %s (size=%llu > limit=%llu)\n",
                            display_sp.c_str(),
                            static_cast<unsigned long long>(sc_size),
                            static_cast<unsigned long long>(cap));
                    } else {
                        std::fprintf(stderr,
                                     "metaread: failed to read sidecar %s\n",
                                     display_sp.c_str());
                    }
                    exit_code = 1;
                    continue;
                }

                const XmpDecodeResult one
                    = detail::decode_xmp_sidecar(sidecar.bytes(), store,
                                                 decode_options, read, packets);
                std::printf("xmp_sidecar=%s status=%s entries=%u\n",
                            display_sp.c_str(), xmp_status_name(one.status),
                            static_cast<unsigned>(one.entries_decoded));
                if (decode_options.xmp.preserve_custom_structures
                    && one.status != XmpDecodeStatus::Ok) {
                    std::fprintf(
                        stderr,
                        "metaread: structured XMP sidecar decode failed for `%s` (status=%s)\n",
                        display_sp.c_str(), xmp_status_name(one.status));
                    exit_code = 1;
                }
                if (one.status == XmpDecodeStatus::LimitExceeded) {
                    exit_code = 1;
                    break;
                }
            }
        }

        std::printf("scan=%s written=%u needed=%u\n",
                    scan_status_name(read.scan.status), read.scan.written,
                    read.scan.needed);

        if (show_blocks) {
            for (uint32_t i = 0; i < read.scan.written; ++i) {
                const ContainerBlockRef& b = blocks[i];
                std::printf(
                    "block[%u] format=%s kind=%s comp=%s chunking=%s id=0x%08X outer=(%llu,%llu) data=(%llu,%llu)\n",
                    i, format_name(b.format), block_kind_name(b.kind),
                    compression_name(b.compression), chunking_name(b.chunking),
                    static_cast<unsigned>(b.id),
                    static_cast<unsigned long long>(b.outer_offset),
                    static_cast<unsigned long long>(b.outer_size),
                    static_cast<unsigned long long>(b.data_offset),
                    static_cast<unsigned long long>(b.data_size));
            }
        }

        store.finalize();
        std::printf(
            "exif=%s ifds_decoded=%u exr=%s exr_parts=%u exr_entries=%u xmp=%s xmp_entries=%u jumbf=%s jumbf_boxes=%u jumbf_cbor=%u jumbf_entries=%u c2pa_verify=%s c2pa_backend=%s entries=%zu blocks=%u\n",
            exif_status_name(read.exif.status),
            static_cast<unsigned>(read.exif.ifds_written),
            exr_status_name(read.exr.status),
            static_cast<unsigned>(read.exr.parts_decoded),
            static_cast<unsigned>(read.exr.entries_decoded),
            xmp_status_name(read.xmp.status),
            static_cast<unsigned>(read.xmp.entries_decoded),
            jumbf_status_name(read.jumbf.status),
            static_cast<unsigned>(read.jumbf.boxes_decoded),
            static_cast<unsigned>(read.jumbf.cbor_items),
            static_cast<unsigned>(read.jumbf.entries_decoded),
            c2pa_verify_status_name(read.jumbf.verify_status),
            c2pa_verify_backend_name(read.jumbf.verify_backend_selected),
            store.entries().size(), static_cast<unsigned>(store.block_count()));
        if (read.exif.limit_reason != ExifLimitReason::None) {
            std::printf("exif_limit reason=%s ifd_off=%llu tag=0x%04X\n",
                        exif_limit_reason_name(read.exif.limit_reason),
                        static_cast<unsigned long long>(
                            read.exif.limit_ifd_offset),
                        static_cast<unsigned>(read.exif.limit_tag));
        }
        print_phaseone_raw_summaries(store);
        print_vendor_raw_summaries(store);

        for (BlockId block = 0; block < store.block_count(); ++block) {
            const std::span<const EntryId> ids = store.entries_in_block(block);
            if (ids.empty()) {
                continue;
            }
            const Entry& first = store.entry(ids[0]);
            if (first.key.kind == MetaKeyKind::ExifTag) {
                const std::string_view ifd
                    = arena_string(store.arena(), first.key.data.exif_tag.ifd);
                print_exif_block_table(store, block, ifd, ids, max_elements,
                                       max_bytes, max_cell_chars);
            } else if (first.key.kind == MetaKeyKind::ExrAttribute) {
                print_generic_block_table(store, block, "exr", ids,
                                          max_elements, max_bytes,
                                          max_cell_chars);
            } else if (first.key.kind == MetaKeyKind::Comment) {
                print_generic_block_table(store, block, "comment", ids,
                                          max_elements, max_bytes,
                                          max_cell_chars);
            } else if (first.key.kind == MetaKeyKind::IccHeaderField
                       || first.key.kind == MetaKeyKind::IccTag) {
                print_generic_block_table(store, block, "icc", ids,
                                          max_elements, max_bytes,
                                          max_cell_chars);
            } else if (first.key.kind == MetaKeyKind::IptcDataset) {
                print_generic_block_table(store, block, "iptc_iim", ids,
                                          max_elements, max_bytes,
                                          max_cell_chars);
            } else if (first.key.kind == MetaKeyKind::XmpProperty) {
                print_xmp_block_table(store, block, ids, max_elements,
                                      max_bytes, max_cell_chars);
            } else if (first.key.kind == MetaKeyKind::PhotoshopIrb) {
                print_generic_block_table(store, block, "photoshop_irb", ids,
                                          max_elements, max_bytes,
                                          max_cell_chars);
            } else if (first.key.kind == MetaKeyKind::PrintImField) {
                print_generic_block_table(store, block, "printim", ids,
                                          max_elements, max_bytes,
                                          max_cell_chars);
            } else if (first.key.kind == MetaKeyKind::BmffField) {
                print_generic_block_table(store, block, "bmff", ids,
                                          max_elements, max_bytes,
                                          max_cell_chars);
            } else if (first.key.kind == MetaKeyKind::JumbfField
                       || first.key.kind == MetaKeyKind::JumbfCborKey) {
                print_generic_block_table(store, block, "jumbf", ids,
                                          max_elements, max_bytes,
                                          max_cell_chars);
            } else if (first.key.kind == MetaKeyKind::GeotiffKey) {
                print_generic_block_table(store, block, "geotiff", ids,
                                          max_elements, max_bytes,
                                          max_cell_chars);
            } else if (first.key.kind == MetaKeyKind::PngText) {
                print_generic_block_table(store, block, "png_text", ids,
                                          max_elements, max_bytes,
                                          max_cell_chars);
            }
        }
    }

    return exit_code;
}
