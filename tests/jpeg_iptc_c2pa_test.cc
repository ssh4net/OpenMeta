// SPDX-License-Identifier: Apache-2.0

#include "../src/openmeta/crt_file_compat.h"
#include "jumbf_test_fixture.h"
#include "openmeta/meta_edit.h"
#include "openmeta/meta_key.h"
#include "openmeta/metadata_transfer.h"
#include "test_environment.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

constexpr std::array<std::byte, 14U> kPhotoshopHeader = {
    std::byte { 'P' }, std::byte { 'h' }, std::byte { 'o' }, std::byte { 't' },
    std::byte { 'o' }, std::byte { 's' }, std::byte { 'h' }, std::byte { 'o' },
    std::byte { 'p' }, std::byte { ' ' }, std::byte { '3' }, std::byte { '.' },
    std::byte { '0' }, std::byte { 0U }
};

// Unknown Photoshop resource with odd-sized name/data and nonzero pads.
constexpr std::array<std::byte, 18U> kOtherPhotoshopResource
    = { std::byte { '8' },   std::byte { 'B' },   std::byte { 'I' },
        std::byte { 'M' },   std::byte { 0x04U }, std::byte { 0x05U },
        std::byte { 2U },    std::byte { 'a' },   std::byte { 'b' },
        std::byte { 0xA1U }, std::byte { 0U },    std::byte { 0U },
        std::byte { 0U },    std::byte { 3U },    std::byte { 'X' },
        std::byte { 'Y' },   std::byte { 'Z' },   std::byte { 0xD1U } };

// One ordinary IIM dataset (record 2, dataset 5, three data bytes).
constexpr std::array<std::byte, 20U> kIptcPhotoshopResource
    = { std::byte { '8' },   std::byte { 'B' },   std::byte { 'I' },
        std::byte { 'M' },   std::byte { 0x04U }, std::byte { 0x04U },
        std::byte { 0U },    std::byte { 0xA2U }, std::byte { 0U },
        std::byte { 0U },    std::byte { 0U },    std::byte { 8U },
        std::byte { 0x1CU }, std::byte { 0x02U }, std::byte { 0x05U },
        std::byte { 0U },    std::byte { 3U },    std::byte { 'A' },
        std::byte { 'B' },   std::byte { 'C' } };

struct PreparedJpegFixture final {
    std::vector<std::byte> input;
    openmeta::TransferFileStatus file_status
        = openmeta::TransferFileStatus::ReadFailed;
    openmeta::TransferStatus prepare_status
        = openmeta::TransferStatus::Unsupported;
    openmeta::PreparedTransferBundle bundle;
};

static void
append_u16be(std::vector<std::byte>* out, uint16_t value)
{
    out->push_back(static_cast<std::byte>((value >> 8U) & 0xFFU));
    out->push_back(static_cast<std::byte>(value & 0xFFU));
}


static void
append_u32be(std::vector<std::byte>* out, uint32_t value)
{
    out->push_back(static_cast<std::byte>((value >> 24U) & 0xFFU));
    out->push_back(static_cast<std::byte>((value >> 16U) & 0xFFU));
    out->push_back(static_cast<std::byte>((value >> 8U) & 0xFFU));
    out->push_back(static_cast<std::byte>(value & 0xFFU));
}


static void
append_box(std::vector<std::byte>* out, std::array<char, 4U> type,
           std::span<const std::byte> payload)
{
    append_u32be(out, static_cast<uint32_t>(payload.size() + 8U));
    for (const char c : type) {
        out->push_back(static_cast<std::byte>(static_cast<uint8_t>(c)));
    }
    out->insert(out->end(), payload.begin(), payload.end());
}


static std::vector<std::byte>
make_app11_payload(std::string_view label, uint16_t box_number)
{
    constexpr std::array<std::byte, 4U> cbor_payload
        = { std::byte { 0xA1U }, std::byte { 0x61U }, std::byte { 0x61U },
            std::byte { 0x01U } };
    constexpr std::array<char, 4U> jumd_type = { 'j', 'u', 'm', 'd' };
    constexpr std::array<char, 4U> cbor_type = { 'c', 'b', 'o', 'r' };
    constexpr std::array<char, 4U> jumb_type = { 'j', 'u', 'm', 'b' };

    const auto jumd_payload = openmeta::jumbf_test::cbor_description(label);
    std::vector<std::byte> jumb_payload;
    append_box(&jumb_payload, jumd_type, jumd_payload);
    append_box(&jumb_payload, cbor_type, cbor_payload);

    std::vector<std::byte> out = { std::byte { 'J' }, std::byte { 'P' } };
    append_u16be(&out, box_number);
    append_u32be(&out, 1U);
    append_box(&out, jumb_type, jumb_payload);
    return out;
}


static std::vector<std::byte>
make_app11_c2pa_payload()
{
    return make_app11_payload("c2pa", 0U);
}


static std::vector<std::vector<std::byte>>
make_app11_segments(std::string_view label, uint16_t box_number)
{
    const std::vector<std::byte> complete = make_app11_payload(label,
                                                               box_number);
    const std::span<const std::byte> box(complete.data() + 8U,
                                         complete.size() - 8U);
    const std::span<const std::byte> box_header = box.first(8U);
    const std::span<const std::byte> body       = box.subspan(8U);
    const size_t split                          = body.size() - 1U;
    std::vector<std::vector<std::byte>> segments;
    segments.reserve(2U);
    for (uint32_t part = 0U; part < 2U; ++part) {
        std::vector<std::byte> payload = { std::byte { 'J' },
                                           std::byte { 'P' } };
        append_u16be(&payload, box_number);
        append_u32be(&payload, part + 1U);
        payload.insert(payload.end(), box_header.begin(), box_header.end());
        const std::span<const std::byte> fragment = part == 0U
                                                        ? body.first(split)
                                                        : body.subspan(split);
        payload.insert(payload.end(), fragment.begin(), fragment.end());
        segments.push_back(std::move(payload));
    }
    return segments;
}


static std::vector<std::byte>
make_source_photoshop_payload()
{
    std::vector<std::byte> out(kPhotoshopHeader.begin(),
                               kPhotoshopHeader.end());
    out.insert(out.end(), kOtherPhotoshopResource.begin(),
               kOtherPhotoshopResource.end());
    out.insert(out.end(), kIptcPhotoshopResource.begin(),
               kIptcPhotoshopResource.end());
    return out;
}


static void
append_jpeg_segment(std::vector<std::byte>* out, uint8_t marker,
                    std::span<const std::byte> payload)
{
    out->push_back(std::byte { 0xFFU });
    out->push_back(static_cast<std::byte>(marker));
    append_u16be(out, static_cast<uint16_t>(payload.size() + 2U));
    out->insert(out->end(), payload.begin(), payload.end());
}


static std::vector<std::byte>
make_source_jpeg()
{
    std::vector<std::byte> out = { std::byte { 0xFFU }, std::byte { 0xD8U } };
    constexpr std::array<std::byte, 2U> app0_payload = { std::byte { 0x11U },
                                                         std::byte { 0x12U } };
    constexpr std::array<std::byte, 3U> comment_payload
        = { std::byte { 'C' }, std::byte { 'M' }, std::byte { 'T' } };
    constexpr std::array<std::byte, 8U> scan_tail
        = { std::byte { 0xFFU }, std::byte { 0xDAU }, std::byte { 0U },
            std::byte { 2U },    std::byte { 0x31U }, std::byte { 0x32U },
            std::byte { 0xFFU }, std::byte { 0xD9U } };
    const std::vector<std::byte> photoshop = make_source_photoshop_payload();
    const std::vector<std::byte> c2pa      = make_app11_c2pa_payload();
    append_jpeg_segment(&out, 0xE0U, app0_payload);
    append_jpeg_segment(&out, 0xEDU, photoshop);
    append_jpeg_segment(&out, 0xFEU, comment_payload);
    append_jpeg_segment(&out, 0xEBU, c2pa);
    out.insert(out.end(), scan_tail.begin(), scan_tail.end());
    return out;
}


static std::string
make_temp_path()
{
    std::string root = ::openmeta::test::environment_variable_value("TMPDIR");
    if (root.empty()) {
        root = ::openmeta::test::environment_variable_value("TEMP");
    }
#if defined(_WIN32)
    if (root.empty()) {
        root = ".";
    }
#else
    if (root.empty()) {
        root = "/tmp";
    }
#endif

    const uint64_t ticks = static_cast<uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    std::string path = root;
    if (!path.empty() && path.back() != '/' && path.back() != '\\') {
#if defined(_WIN32)
        path.push_back('\\');
#else
        path.push_back('/');
#endif
    }
    path += "openmeta_b25_c2pa_" + std::to_string(ticks) + ".jpg";
    return path;
}


static bool
write_file(std::string_view path, std::span<const std::byte> bytes)
{
    const std::string owned_path(path);
    std::FILE* file = ::openmeta::detail::open_binary_file(owned_path.c_str(),
                                                           "wb");
    if (!file) {
        return false;
    }
    const size_t written   = bytes.empty() ? 0U
                                           : std::fwrite(bytes.data(), 1U,
                                                         bytes.size(), file);
    const int close_status = std::fclose(file);
    return written == bytes.size() && close_status == 0;
}


static bool
prepare_source_fixture(PreparedJpegFixture* out)
{
    if (!out) {
        return false;
    }
    out->input             = make_source_jpeg();
    const std::string path = make_temp_path();
    if (!write_file(path, out->input)) {
        return false;
    }

    openmeta::PrepareTransferFileOptions options;
    options.prepare.target_format      = openmeta::TransferTargetFormat::Jpeg;
    options.prepare.include_exif_app1  = false;
    options.prepare.include_xmp_app1   = false;
    options.prepare.include_icc_app2   = false;
    options.prepare.include_iptc_app13 = true;
    options.prepare.profile.c2pa = openmeta::TransferPolicyAction::Rewrite;

    const openmeta::PrepareTransferFileResult prepared
        = openmeta::prepare_metadata_for_target_file(path.c_str(), options);
    std::remove(path.c_str());
    out->file_status    = prepared.file_status;
    out->prepare_status = prepared.prepare.status;
    out->bundle         = prepared.bundle;
    return true;
}


static bool
append_jpeg_segment_for_expected(std::vector<std::byte>* out, uint8_t marker,
                                 std::span<const std::byte> payload)
{
    if (!out || payload.size() > 65533U) {
        return false;
    }
    append_jpeg_segment(out, marker, payload);
    return true;
}


static uint32_t
read_u32le(std::span<const std::byte> bytes, size_t offset)
{
    return static_cast<uint32_t>(std::to_integer<uint8_t>(bytes[offset]))
           | (static_cast<uint32_t>(std::to_integer<uint8_t>(bytes[offset + 1U]))
              << 8U)
           | (static_cast<uint32_t>(std::to_integer<uint8_t>(bytes[offset + 2U]))
              << 16U)
           | (static_cast<uint32_t>(std::to_integer<uint8_t>(bytes[offset + 3U]))
              << 24U);
}


static size_t
serialized_chunk_kind_offset(
    const openmeta::PreparedTransferC2paSignRequest& request,
    size_t chunk_index)
{
    size_t offset = 12U + 4U;
    offset += 8U + request.carrier_route.size();
    offset += 8U + request.manifest_label.size();
    offset += 4U + 4U + 4U + 8U + 5U;
    offset += 8U + request.message.size();
    offset += 4U;
    offset += chunk_index * (1U + 8U + 8U + 4U + 1U);
    return offset;
}


static size_t
find_preserved_chunk(
    std::span<const openmeta::PreparedTransferC2paRewriteChunk> chunks)
{
    for (size_t i = 0U; i < chunks.size(); ++i) {
        if (chunks[i].kind
            == openmeta::TransferC2paRewriteChunkKind::
                PreservedJpegPhotoshopResources) {
            return i;
        }
    }
    return chunks.size();
}

// Build a multipart thermal stream with one raw sample, one GPS record
// and one camera serial. The GPS record straddles a JPEG table marker.
static std::vector<std::byte>
thermal_jpeg(bool gps, bool serial, bool manifest, bool checksum)
{
    std::vector<std::byte> fff(20U);
    fff[0] = fff[1] = fff[2] = std::byte { 'F' };
    append_u32be(&fff, 100U);
    append_u32be(&fff, 64U);
    append_u32be(&fff, 3U);
    fff.resize(60U);
    append_u32be(&fff, checksum ? 1U : 0U);
    const auto record = [&](uint16_t type, uint32_t offset, uint32_t size) {
        append_u16be(&fff, type);
        fff.resize(fff.size() + 10U);
        append_u32be(&fff, offset);
        append_u32be(&fff, size);
        fff.resize(fff.size() + 12U);
    };
    record(1U, 160U, 16U);
    if (gps)
        record(0x2BU, 176U, 64U);
    else
        fff.resize(128U);
    record(0x20U, 240U, 276U);
    fff.resize(176U, std::byte { 0xBC });
    fff.resize(240U, gps ? std::byte { 0x63 } : std::byte {});
    fff.resize(500U);
    fff.resize(516U, serial ? std::byte { 'S' } : std::byte {});
    std::vector<std::byte> image;
    append_u16be(&image, 0xFFD8U);
    if (manifest)
        append_jpeg_segment(&image, 0xEBU, make_app11_c2pa_payload());
    for (uint8_t index = 0U; index < 2U; ++index) {
        std::vector<std::byte> part = { std::byte { 'F' },
                                        std::byte { 'L' },
                                        std::byte { 'I' },
                                        std::byte { 'R' },
                                        std::byte {},
                                        std::byte { 1U },
                                        static_cast<std::byte>(index),
                                        std::byte { 1U } };
        const auto data             = index == 0U ? std::span(fff).first(184U)
                                                  : std::span(fff).subspan(184U);
        part.insert(part.end(), data.begin(), data.end());
        append_jpeg_segment(&image, 0xE1U, part);
        if (index == 0U)
            append_jpeg_segment(&image, 0xDBU, {});
    }
    constexpr std::array scan = { std::byte { 1 },  std::byte { 1 },
                                  std::byte { 0 },  std::byte { 0 },
                                  std::byte { 63 }, std::byte { 0 } };
    append_jpeg_segment(&image, 0xDAU, scan);
    image.push_back(std::byte { 0x19 });
    append_u16be(&image, 0xFFD9U);
    image.push_back(std::byte { 0x46 });
    return image;
}

TEST(JpegIptcC2pa, RedactsOnlySelectedThermalFieldsInDirectAndPackagedOutput)
{
    using namespace openmeta;
    const auto source = thermal_jpeg(true, true, true, false);
    for (unsigned mask = 1U; mask <= 3U; ++mask) {
        SCOPED_TRACE(mask);
        PrepareTransferRequest request;
        request.omit_gps      = (mask & 1U) != 0;
        request.omit_personal = (mask & 2U) != 0;
        PreparedTransferBundle bundle;
        ASSERT_EQ(
            prepare_metadata_for_target(MetaStore {}, request, &bundle).status,
            TransferStatus::Ok);
        EXPECT_TRUE(bundle.blocks.empty());
        EXPECT_EQ(bundle.redact_jpeg_flir_gps, request.omit_gps);
        EXPECT_EQ(bundle.redact_jpeg_flir_serials, request.omit_personal);
        const auto expected = thermal_jpeg(!request.omit_gps,
                                           !request.omit_personal, false,
                                           false);
        const auto plan     = plan_prepared_bundle_jpeg_edit(source, bundle);
        ASSERT_EQ(plan.status, TransferStatus::Ok) << plan.message;
        EXPECT_EQ(plan.selected_mode, JpegEditMode::MetadataRewrite);
        EXPECT_EQ(plan.removed_existing_c2pa_segments, 1U);
        EXPECT_EQ(plan.redacted_flir_bytes,
                  (request.omit_gps ? 96U : 0U)
                      + (request.omit_personal ? 16U : 0U));
        std::vector<std::byte> out;
        ASSERT_EQ(
            apply_prepared_bundle_jpeg_edit(source, bundle, plan, &out).status,
            TransferStatus::Ok);
        EXPECT_EQ(out, expected);
        PreparedTransferPackagePlan package;
        ASSERT_EQ(build_prepared_bundle_jpeg_package(source, bundle, plan,
                                                     &package)
                      .status,
                  TransferStatus::Ok);
        std::vector<std::byte> replay(out.size());
        SpanTransferByteWriter writer(replay);
        ASSERT_EQ(write_prepared_transfer_package(source, bundle, package,
                                                  writer)
                      .status,
                  TransferStatus::Ok);
        EXPECT_EQ(replay, expected);
        const auto repeat = plan_prepared_bundle_jpeg_edit(expected, bundle);
        EXPECT_EQ(repeat.status, TransferStatus::Ok);
        EXPECT_EQ(repeat.redacted_flir_bytes, 0U);
        EXPECT_TRUE(repeat.in_place_possible);
        request.include_exif_app1 = false;
        ASSERT_EQ(
            prepare_metadata_for_target(MetaStore {}, request, &bundle).status,
            TransferStatus::Ok);
        EXPECT_FALSE(bundle.redact_jpeg_flir_gps);
        EXPECT_FALSE(bundle.redact_jpeg_flir_serials);
        const auto disabled = plan_prepared_bundle_jpeg_edit(source, bundle);
        EXPECT_EQ(disabled.redacted_flir_bytes, 0U);
        EXPECT_EQ(disabled.removed_existing_c2pa_segments, 0U);
    }
}

TEST(JpegIptcC2pa, RefusesUnrepresentableThermalEditsBeforeWriting)
{
    using namespace openmeta;
    const auto source  = thermal_jpeg(true, true, false, false);
    const auto checked = thermal_jpeg(true, true, false, true);
    PreparedTransferBundle bundle;
    bundle.redact_jpeg_flir_gps = true;
    PlanJpegEditOptions force;
    force.mode = JpegEditMode::InPlace;
    EXPECT_EQ(plan_prepared_bundle_jpeg_edit(source, bundle, force).status,
              TransferStatus::Unsupported);
    const auto plan = plan_prepared_bundle_jpeg_edit(source, bundle);
    ASSERT_EQ(plan.status, TransferStatus::Ok);
    EXPECT_EQ(plan_prepared_bundle_jpeg_edit(checked, bundle).status,
              TransferStatus::Unsupported);
    const std::vector<std::byte> sentinel = { std::byte { 0x68 } };
    auto output                           = sentinel;
    EXPECT_EQ(
        apply_prepared_bundle_jpeg_edit(checked, bundle, plan, &output).status,
        TransferStatus::Unsupported);
    EXPECT_EQ(output, sentinel);
    PreparedTransferPackagePlan package;
    package.output_size = 99U;
    EXPECT_EQ(build_prepared_bundle_jpeg_package(checked, bundle, plan, &package)
                  .status,
              TransferStatus::Unsupported);
    EXPECT_EQ(package.output_size, 99U);
    bundle.redact_jpeg_flir_gps = false;
    EXPECT_EQ(plan_prepared_bundle_jpeg_edit(checked, bundle).status,
              TransferStatus::Ok);
    EXPECT_EQ(
        apply_prepared_bundle_jpeg_edit(source, bundle, plan, &output).code,
        EmitTransferCode::PlanMismatch);
    EXPECT_EQ(output, sentinel);
}

TEST(JpegIptcC2pa, RefusesSigningForUnboundThermalOrIndexChanges)
{
    using namespace openmeta;
    std::vector<std::byte> source;
    append_u16be(&source, 0xFFD8U);
    append_jpeg_segment(&source, 0xEBU, make_app11_c2pa_payload());
    constexpr std::array scan = { std::byte { 1 },  std::byte { 1 },
                                  std::byte { 0 },  std::byte { 0 },
                                  std::byte { 63 }, std::byte { 0 } };
    append_jpeg_segment(&source, 0xDAU, scan);
    source.push_back(std::byte { 0x31 });
    append_u16be(&source, 0xFFD9U);
    const auto read = read_transfer_source_snapshot_bytes(source);
    ASSERT_EQ(read.status, TransferStatus::Ok);
    PrepareTransferRequest request;
    request.profile.c2pa = TransferPolicyAction::Rewrite;
    PreparedTransferC2paSigningContext context;
    const auto initial = prepare_c2pa_signing_context(read.snapshot, source,
                                                      request, &context);
    ASSERT_EQ(initial.binding.status, TransferStatus::Ok)
        << initial.binding.message << " " << initial.prepare.message;
    const auto previous_binding    = context.handoff.binding_bytes;
    PrepareTransferRequest privacy = request;
    privacy.omit_gps               = true;
    const auto thermal             = thermal_jpeg(true, true, true, false);
    const auto redacted = prepare_c2pa_signing_context(read.snapshot, thermal,
                                                       privacy, &context);
    EXPECT_EQ(redacted.binding.status, TransferStatus::Unsupported)
        << redacted.binding.message;
    EXPECT_EQ(context.handoff.binding_bytes, previous_binding);

    // Privacy disables signing at prepare time. A changed request must
    // also be rejected when revalidating an existing signing context.
    PreparedTransferC2paSigningContext existing;
    const auto prepared = prepare_c2pa_signing_context(read.snapshot, thermal,
                                                       request, &existing);
    ASSERT_EQ(prepared.binding.status, TransferStatus::Ok)
        << prepared.binding.message;
    existing.bundle.redact_jpeg_flir_gps = true;
    const auto checked = validate_prepared_c2pa_signing_context(existing,
                                                                thermal);
    EXPECT_EQ(checked.status, TransferStatus::Unsupported) << checked.message;
    EXPECT_NE(checked.message.find("FLIR"), std::string::npos);

    // Single-image big-endian MP index, with one 16-byte MP Entry.
    std::vector<std::byte> index;
    append_u32be(&index, 0x4D504600U);
    append_u32be(&index, 0x4D4D002AU);
    append_u32be(&index, 8U);
    append_u16be(&index, 2U);
    append_u32be(&index, 0xB0010004U);
    append_u32be(&index, 1U);
    append_u32be(&index, 1U);
    append_u32be(&index, 0xB0020007U);
    append_u32be(&index, 16U);
    append_u32be(&index, 38U);
    append_u32be(&index, 0U);
    append_u32be(&index, 0x20030000U);
    append_u32be(&index, static_cast<uint32_t>(source.size()) + 62U);
    append_u32be(&index, 0U);
    append_u32be(&index, 0U);
    std::vector<std::byte> target(source.begin(), source.begin() + 2);
    append_jpeg_segment(&target, 0xE2U, index);
    target.insert(target.end(), source.begin() + 2, source.end());
    const auto attempt = prepare_c2pa_signing_context(read.snapshot, target,
                                                      request, &context);
    EXPECT_EQ(attempt.binding.status, TransferStatus::Unsupported);
    EXPECT_NE(attempt.binding.message.find("MPF"), std::string::npos);
    EXPECT_EQ(context.handoff.binding_bytes, previous_binding);
}

TEST(JpegIptcC2pa, BindsPreservedResidualAndRoundTripsVersionTwoPackages)
{
    PreparedJpegFixture fixture;
    ASSERT_TRUE(prepare_source_fixture(&fixture));
    ASSERT_EQ(fixture.file_status, openmeta::TransferFileStatus::Ok);
    ASSERT_EQ(fixture.prepare_status, openmeta::TransferStatus::Ok);

    uint32_t iptc_block_index = UINT32_MAX;
    uint32_t iptc_blocks      = 0U;
    for (size_t i = 0U; i < fixture.bundle.blocks.size(); ++i) {
        if (fixture.bundle.blocks[i].route == "jpeg:app13-iptc") {
            iptc_block_index = static_cast<uint32_t>(i);
            ++iptc_blocks;
        }
    }
    ASSERT_EQ(iptc_blocks, 1U);
    ASSERT_NE(iptc_block_index, UINT32_MAX);
    EXPECT_EQ(fixture.bundle.c2pa_rewrite.state,
              openmeta::TransferC2paRewriteState::SigningMaterialRequired);

    openmeta::PreparedTransferC2paSignRequest request;
    ASSERT_EQ(openmeta::build_prepared_c2pa_sign_request(fixture.bundle,
                                                         &request),
              openmeta::TransferStatus::Ok);
    EXPECT_EQ(request.status, openmeta::TransferStatus::Ok);
    EXPECT_EQ(request.prepared_segment_chunks, 2U);

    const size_t residual_index = find_preserved_chunk(
        request.content_binding_chunks);
    ASSERT_LT(residual_index, request.content_binding_chunks.size());
    const openmeta::PreparedTransferC2paRewriteChunk& residual
        = request.content_binding_chunks[residual_index];
    EXPECT_EQ(residual.source_offset, 8U);
    EXPECT_EQ(residual.size, 4U + 14U + kOtherPhotoshopResource.size());
    EXPECT_EQ(residual.jpeg_marker_code, 0xEDU);
    EXPECT_EQ(residual.block_index, UINT32_MAX);

    std::vector<std::byte> binding;
    const openmeta::BuildPreparedC2paBindingResult built_binding
        = openmeta::build_prepared_c2pa_sign_request_binding(fixture.bundle,
                                                             fixture.input,
                                                             request, &binding);
    ASSERT_EQ(built_binding.status, openmeta::TransferStatus::Ok);
    EXPECT_EQ(built_binding.written, request.content_binding_bytes);

    const openmeta::JpegEditPlan edit_plan
        = openmeta::plan_prepared_bundle_jpeg_edit(fixture.input,
                                                   fixture.bundle);
    ASSERT_EQ(edit_plan.status, openmeta::TransferStatus::Ok);
    EXPECT_EQ(edit_plan.selected_mode, openmeta::JpegEditMode::MetadataRewrite);
    std::vector<std::byte> edited;
    ASSERT_EQ(openmeta::apply_prepared_bundle_jpeg_edit(fixture.input,
                                                        fixture.bundle,
                                                        edit_plan, &edited)
                  .status,
              openmeta::TransferStatus::Ok);
    EXPECT_EQ(binding, edited);

    std::vector<std::byte> residual_payload(kPhotoshopHeader.begin(),
                                            kPhotoshopHeader.end());
    residual_payload.insert(residual_payload.end(),
                            kOtherPhotoshopResource.begin(),
                            kOtherPhotoshopResource.end());
    std::vector<std::byte> expected                  = { std::byte { 0xFFU },
                                                         std::byte { 0xD8U } };
    constexpr std::array<std::byte, 2U> app0_payload = { std::byte { 0x11U },
                                                         std::byte { 0x12U } };
    constexpr std::array<std::byte, 3U> comment_payload
        = { std::byte { 'C' }, std::byte { 'M' }, std::byte { 'T' } };
    ASSERT_TRUE(
        append_jpeg_segment_for_expected(&expected, 0xE0U, app0_payload));
    ASSERT_TRUE(append_jpeg_segment_for_expected(
        &expected, 0xEDU, fixture.bundle.blocks[iptc_block_index].payload));
    ASSERT_TRUE(
        append_jpeg_segment_for_expected(&expected, 0xEDU, residual_payload));
    ASSERT_TRUE(
        append_jpeg_segment_for_expected(&expected, 0xFEU, comment_payload));
    constexpr std::array<std::byte, 8U> scan_tail
        = { std::byte { 0xFFU }, std::byte { 0xDAU }, std::byte { 0U },
            std::byte { 2U },    std::byte { 0x31U }, std::byte { 0x32U },
            std::byte { 0xFFU }, std::byte { 0xD9U } };
    expected.insert(expected.end(), scan_tail.begin(), scan_tail.end());
    EXPECT_EQ(edited, expected);

    openmeta::PreparedTransferC2paHandoffPackage handoff;
    ASSERT_EQ(openmeta::build_prepared_c2pa_handoff_package(fixture.bundle,
                                                            fixture.input,
                                                            &handoff),
              openmeta::TransferStatus::Ok);
    EXPECT_EQ(handoff.binding_bytes, expected);
    std::vector<std::byte> handoff_bytes;
    ASSERT_EQ(openmeta::serialize_prepared_c2pa_handoff_package(handoff,
                                                                &handoff_bytes)
                  .status,
              openmeta::TransferStatus::Ok);
    ASSERT_GE(handoff_bytes.size(), 12U);
    EXPECT_EQ(read_u32le(handoff_bytes, 8U), 2U);

    openmeta::PreparedTransferC2paHandoffPackage decoded_handoff;
    ASSERT_EQ(openmeta::deserialize_prepared_c2pa_handoff_package(
                  handoff_bytes, &decoded_handoff)
                  .status,
              openmeta::TransferStatus::Ok);
    EXPECT_EQ(decoded_handoff.binding_bytes, handoff.binding_bytes);
    ASSERT_EQ(decoded_handoff.request.content_binding_chunks.size(),
              handoff.request.content_binding_chunks.size());
    const size_t decoded_residual_index = find_preserved_chunk(
        decoded_handoff.request.content_binding_chunks);
    ASSERT_LT(decoded_residual_index,
              decoded_handoff.request.content_binding_chunks.size());
    EXPECT_EQ(decoded_handoff.request
                  .content_binding_chunks[decoded_residual_index]
                  .source_offset,
              residual.source_offset);
    EXPECT_EQ(decoded_handoff.request
                  .content_binding_chunks[decoded_residual_index]
                  .size,
              residual.size);

    openmeta::PreparedTransferC2paSignerInput signer_input;
    signer_input.signing_time                = "2026-10-16T00:00:00Z";
    signer_input.certificate_chain_bytes     = { std::byte { 0x30U },
                                                 std::byte { 0x01U } };
    signer_input.private_key_reference       = "test-only-key";
    signer_input.manifest_builder_output     = { std::byte { 0xA1U },
                                                 std::byte { 0x01U } };
    signer_input.signed_c2pa_logical_payload = { std::byte { 0xCAU },
                                                 std::byte { 0xFEU } };
    openmeta::PreparedTransferC2paSignedPackage signed_package;
    ASSERT_EQ(openmeta::build_prepared_c2pa_signed_package(fixture.bundle,
                                                           signer_input,
                                                           &signed_package),
              openmeta::TransferStatus::Ok);
    std::vector<std::byte> signed_bytes;
    ASSERT_EQ(openmeta::serialize_prepared_c2pa_signed_package(signed_package,
                                                               &signed_bytes)
                  .status,
              openmeta::TransferStatus::Ok);
    ASSERT_GE(signed_bytes.size(), 12U);
    EXPECT_EQ(read_u32le(signed_bytes, 8U), 2U);

    openmeta::PreparedTransferC2paSignedPackage decoded_signed;
    ASSERT_EQ(openmeta::deserialize_prepared_c2pa_signed_package(signed_bytes,
                                                                 &decoded_signed)
                  .status,
              openmeta::TransferStatus::Ok);
    EXPECT_EQ(decoded_signed.signer_input.signing_time,
              signer_input.signing_time);
    EXPECT_EQ(decoded_signed.signer_input.certificate_chain_bytes,
              signer_input.certificate_chain_bytes);
    EXPECT_EQ(decoded_signed.signer_input.private_key_reference,
              signer_input.private_key_reference);
    EXPECT_EQ(decoded_signed.signer_input.manifest_builder_output,
              signer_input.manifest_builder_output);
    EXPECT_EQ(decoded_signed.signer_input.signed_c2pa_logical_payload,
              signer_input.signed_c2pa_logical_payload);
    EXPECT_EQ(find_preserved_chunk(
                  decoded_signed.request.content_binding_chunks),
              residual_index);
}


TEST(JpegIptcC2pa, SupportsLegacyVersionOneAndRejectsDowngradedNewChunks)
{
    openmeta::PreparedTransferC2paHandoffPackage legacy;
    legacy.request.status = openmeta::TransferStatus::Ok;
    legacy.request.rewrite_state
        = openmeta::TransferC2paRewriteState::SigningMaterialRequired;
    legacy.request.target_format = openmeta::TransferTargetFormat::Jpeg;
    legacy.request.source_kind = openmeta::TransferC2paSourceKind::ContentBound;
    legacy.request.carrier_route         = "jpeg:app11-c2pa";
    legacy.request.manifest_label        = "c2pa";
    legacy.request.source_range_chunks   = 1U;
    legacy.request.content_binding_bytes = 2U;
    openmeta::PreparedTransferC2paRewriteChunk source;
    source.kind          = openmeta::TransferC2paRewriteChunkKind::SourceRange;
    source.source_offset = 0U;
    source.size          = 2U;
    legacy.request.content_binding_chunks.push_back(source);
    legacy.binding.status  = openmeta::TransferStatus::Ok;
    legacy.binding.written = 2U;
    legacy.binding_bytes   = { std::byte { 0xFFU }, std::byte { 0xD8U } };

    std::vector<std::byte> legacy_bytes;
    ASSERT_EQ(openmeta::serialize_prepared_c2pa_handoff_package(legacy,
                                                                &legacy_bytes)
                  .status,
              openmeta::TransferStatus::Ok);
    ASSERT_GE(legacy_bytes.size(), 12U);
    EXPECT_EQ(read_u32le(legacy_bytes, 8U), 1U);
    openmeta::PreparedTransferC2paHandoffPackage decoded_legacy;
    ASSERT_EQ(openmeta::deserialize_prepared_c2pa_handoff_package(
                  legacy_bytes, &decoded_legacy)
                  .status,
              openmeta::TransferStatus::Ok);
    ASSERT_EQ(decoded_legacy.request.content_binding_chunks.size(), 1U);
    EXPECT_EQ(decoded_legacy.request.content_binding_chunks[0].kind,
              openmeta::TransferC2paRewriteChunkKind::SourceRange);
    EXPECT_EQ(decoded_legacy.binding_bytes, legacy.binding_bytes);

    PreparedJpegFixture fixture;
    ASSERT_TRUE(prepare_source_fixture(&fixture));
    ASSERT_EQ(fixture.file_status, openmeta::TransferFileStatus::Ok);
    openmeta::PreparedTransferC2paHandoffPackage current;
    ASSERT_EQ(openmeta::build_prepared_c2pa_handoff_package(fixture.bundle,
                                                            fixture.input,
                                                            &current),
              openmeta::TransferStatus::Ok);
    std::vector<std::byte> current_bytes;
    ASSERT_EQ(openmeta::serialize_prepared_c2pa_handoff_package(current,
                                                                &current_bytes)
                  .status,
              openmeta::TransferStatus::Ok);
    const size_t residual_index = find_preserved_chunk(
        current.request.content_binding_chunks);
    ASSERT_LT(residual_index, current.request.content_binding_chunks.size());
    const size_t residual_kind_offset
        = serialized_chunk_kind_offset(current.request, residual_index);
    ASSERT_LT(residual_kind_offset, current_bytes.size());

    std::vector<std::byte> downgraded = current_bytes;
    downgraded[8U]                    = std::byte { 1U };
    openmeta::PreparedTransferC2paHandoffPackage rejected_downgrade;
    EXPECT_EQ(openmeta::deserialize_prepared_c2pa_handoff_package(
                  downgraded, &rejected_downgrade)
                  .status,
              openmeta::TransferStatus::Malformed);

    std::vector<std::byte> unknown_kind = current_bytes;
    unknown_kind[residual_kind_offset]  = std::byte { 0xFFU };
    openmeta::PreparedTransferC2paHandoffPackage rejected_unknown;
    EXPECT_EQ(openmeta::deserialize_prepared_c2pa_handoff_package(
                  unknown_kind, &rejected_unknown)
                  .status,
              openmeta::TransferStatus::Malformed);
}


TEST(JpegIptcC2pa,
     RevalidatesTamperedResidualLayoutAfterConsistentRequestUpdate)
{
    PreparedJpegFixture fixture;
    ASSERT_TRUE(prepare_source_fixture(&fixture));
    ASSERT_EQ(fixture.file_status, openmeta::TransferFileStatus::Ok);

    openmeta::PreparedTransferC2paSignRequest request;
    ASSERT_EQ(openmeta::build_prepared_c2pa_sign_request(fixture.bundle,
                                                         &request),
              openmeta::TransferStatus::Ok);
    const size_t residual_index = find_preserved_chunk(
        request.content_binding_chunks);
    ASSERT_LT(residual_index, request.content_binding_chunks.size());

    openmeta::PreparedTransferBundle tampered_bundle           = fixture.bundle;
    openmeta::PreparedTransferC2paSignRequest tampered_request = request;
    tampered_bundle.c2pa_rewrite.content_binding_chunks[residual_index].size
        += 1U;
    tampered_request.content_binding_chunks[residual_index].size += 1U;
    tampered_bundle.c2pa_rewrite.content_binding_bytes += 1U;
    tampered_request.content_binding_bytes += 1U;

    std::vector<std::byte> binding = { std::byte { 0xAAU } };
    const openmeta::BuildPreparedC2paBindingResult rejected
        = openmeta::build_prepared_c2pa_sign_request_binding(tampered_bundle,
                                                             fixture.input,
                                                             tampered_request,
                                                             &binding);
    EXPECT_EQ(rejected.status, openmeta::TransferStatus::Malformed);
    EXPECT_EQ(rejected.code, openmeta::EmitTransferCode::InvalidPayload);
    EXPECT_TRUE(binding.empty());
}

}  // namespace


TEST(JpegIptcC2pa, RemovalOnlyBindsExactResidualAndRejectsChangedIntent)
{
    using namespace openmeta;
    const auto input = make_source_jpeg();
    ReadTransferSourceSnapshotOptions read_options;
    read_options.preserve_raw_carriers = true;
    auto read = read_transfer_source_snapshot_bytes(input, read_options);
    ASSERT_EQ(read.status, TransferStatus::Ok);
    MetaEdit edit;
    uint32_t tombstones = 0U;
    for (EntryId id = 0U; id < read.snapshot.store.entries().size(); ++id) {
        if (read.snapshot.store.entry(id).key.kind
            == MetaKeyKind::IptcDataset) {
            edit.tombstone(id);
            ++tombstones;
        }
    }
    ASSERT_GT(tombstones, 0U);
    read.snapshot.store = commit(read.snapshot.store,
                                 std::span<const MetaEdit>(&edit, 1U));
    PrepareTransferRequest snapshot_request;
    snapshot_request.target_format     = TransferTargetFormat::Jpeg;
    snapshot_request.include_exif_app1 = false;
    snapshot_request.include_xmp_app1  = false;
    snapshot_request.include_icc_app2  = false;
    snapshot_request.profile.jumbf     = TransferPolicyAction::Drop;
    snapshot_request.profile.c2pa      = TransferPolicyAction::Rewrite;
    PreparedTransferBundle unsupported_snapshot;
    // Store/snapshot preparation has no target binding context. Removal must
    // not hide this independently unavailable signing operation.
    EXPECT_EQ(prepare_metadata_for_target_snapshot(read.snapshot,
                                                   snapshot_request,
                                                   &unsupported_snapshot)
                  .status,
              TransferStatus::Unsupported);
    EXPECT_TRUE(unsupported_snapshot.remove_existing_iptc);
    EXPECT_TRUE(unsupported_snapshot.blocks.empty());

    PreparedJpegFixture fixture;
    ASSERT_TRUE(prepare_source_fixture(&fixture));
    ASSERT_EQ(fixture.prepare_status, TransferStatus::Ok);
    auto bundle = fixture.bundle;
    ASSERT_EQ(bundle.blocks.size(), 1U);
    ASSERT_EQ(bundle.blocks.front().route, "jpeg:app13-iptc");
    // This manually authored complete binding contract removes the one old
    // prepared IPTC segment. The public binder independently recomputes the
    // canonical output from target bytes and must agree with this contract.
    // It does not claim automatic snapshot-to-signing-context preparation.
    bundle.blocks.clear();
    bundle.remove_existing_iptc = true;
    auto& chunks                = bundle.c2pa_rewrite.content_binding_chunks;
    uint32_t removed_prepared_chunks = 0U;
    for (size_t i = 0U; i < chunks.size();) {
        if (chunks[i].kind
            == TransferC2paRewriteChunkKind::PreparedJpegSegment) {
            ASSERT_EQ(chunks[i].block_index, 0U);
            ASSERT_LE(chunks[i].size,
                      bundle.c2pa_rewrite.content_binding_bytes);
            bundle.c2pa_rewrite.content_binding_bytes -= chunks[i].size;
            chunks.erase(chunks.begin() + static_cast<std::ptrdiff_t>(i));
            ++removed_prepared_chunks;
        } else {
            ++i;
        }
    }
    ASSERT_EQ(removed_prepared_chunks, 1U);
    ExecutePreparedTransferOptions execute;
    execute.edit_requested = true;
    execute.edit_apply     = true;
    const auto result      = execute_prepared_transfer(&bundle, input, execute);
    ASSERT_EQ(result.edit_apply.status, TransferStatus::Ok)
        << result.edit_apply.message;
    PreparedTransferC2paSignRequest request;
    ASSERT_EQ(build_prepared_c2pa_sign_request(bundle, &request),
              TransferStatus::Ok);
    const size_t residual_index = find_preserved_chunk(
        request.content_binding_chunks);
    ASSERT_LT(residual_index, request.content_binding_chunks.size());
    EXPECT_EQ(request.content_binding_chunks[residual_index].source_offset, 8U);
    EXPECT_EQ(request.content_binding_chunks[residual_index].size,
              4U + kPhotoshopHeader.size() + kOtherPhotoshopResource.size());
    std::vector<std::byte> binding;
    ASSERT_EQ(build_prepared_c2pa_sign_request_binding(bundle, input, request,
                                                       &binding)
                  .status,
              TransferStatus::Ok);
    std::vector<std::byte> expected          = { std::byte { 0xFFU },
                                                 std::byte { 0xD8U } };
    constexpr std::array<std::byte, 2U> app0 = { std::byte { 0x11U },
                                                 std::byte { 0x12U } };
    append_jpeg_segment(&expected, 0xE0U, app0);
    std::vector<std::byte> residual(kPhotoshopHeader.begin(),
                                    kPhotoshopHeader.end());
    residual.insert(residual.end(), kOtherPhotoshopResource.begin(),
                    kOtherPhotoshopResource.end());
    append_jpeg_segment(&expected, 0xEDU, residual);
    constexpr std::array<std::byte, 3U> comment
        = { std::byte { 'C' }, std::byte { 'M' }, std::byte { 'T' } };
    append_jpeg_segment(&expected, 0xFEU, comment);
    constexpr std::array<std::byte, 8U> tail
        = { std::byte { 0xFFU }, std::byte { 0xDAU }, std::byte { 0U },
            std::byte { 2U },    std::byte { 0x31U }, std::byte { 0x32U },
            std::byte { 0xFFU }, std::byte { 0xD9U } };
    expected.insert(expected.end(), tail.begin(), tail.end());
    EXPECT_EQ(binding, expected);
    EXPECT_EQ(result.edited_output, expected);
    PreparedTransferC2paHandoffPackage handoff;
    ASSERT_EQ(build_prepared_c2pa_handoff_package(bundle, input, &handoff),
              TransferStatus::Ok);
    std::vector<std::byte> wire;
    ASSERT_EQ(serialize_prepared_c2pa_handoff_package(handoff, &wire).status,
              TransferStatus::Ok);
    ASSERT_GE(wire.size(), 12U);
    EXPECT_EQ(read_u32le(wire, 8U), 2U);
    PreparedTransferC2paHandoffPackage restored;
    ASSERT_EQ(deserialize_prepared_c2pa_handoff_package(wire, &restored).status,
              TransferStatus::Ok);
    EXPECT_EQ(restored.binding_bytes, expected);
    auto changed                     = bundle;
    changed.remove_existing_iptc     = false;
    std::vector<std::byte> untouched = { std::byte { 0xA5U } };
    EXPECT_NE(build_prepared_c2pa_sign_request_binding(changed, input, request,
                                                       &untouched)
                  .status,
              TransferStatus::Ok);
    // Binding materialization retains its existing clear-on-error contract.
    EXPECT_TRUE(untouched.empty());
}

TEST(JpegIptcC2pa, RemovesBoxNumberOneC2paGroupIncludingLaterSegments)
{
    using namespace openmeta;
    const auto c2pa_segments = make_app11_segments("c2pa", 1U);
    ASSERT_EQ(c2pa_segments.size(), 2U);
    std::vector<std::byte> input = { std::byte { 0xFFU }, std::byte { 0xD8U } };
    constexpr std::array<std::byte, 2U> dqt_payload = {
        std::byte { 0x11U },
        std::byte { 0x12U },
    };
    append_jpeg_segment(&input, 0xEBU, c2pa_segments.front());
    append_jpeg_segment(&input, 0xDBU, dqt_payload);
    append_jpeg_segment(&input, 0xEBU, c2pa_segments.back());
    constexpr std::array<std::byte, 6U> scan_tail = {
        std::byte { 0xFFU }, std::byte { 0xDAU }, std::byte { 0U },
        std::byte { 2U },    std::byte { 0x43U }, std::byte { 0xFFU },
    };
    input.insert(input.end(), scan_tail.begin(), scan_tail.end());
    input.push_back(std::byte { 0xD9U });

    PreparedTransferBundle bundle;
    PreparedTransferPolicyDecision decision;
    decision.subject         = TransferPolicySubject::C2pa;
    decision.effective       = TransferPolicyAction::Drop;
    decision.matched_entries = 1U;
    bundle.policy_decisions.push_back(decision);
    const JpegEditPlan plan = plan_prepared_bundle_jpeg_edit(input, bundle);
    ASSERT_EQ(plan.status, TransferStatus::Ok) << plan.message;
    EXPECT_EQ(plan.removed_existing_c2pa_segments, 2U);
    EXPECT_EQ(plan.removed_existing_segments, 2U);

    std::vector<std::byte> expected = { std::byte { 0xFFU },
                                        std::byte { 0xD8U } };
    append_jpeg_segment(&expected, 0xDBU, dqt_payload);
    expected.insert(expected.end(), scan_tail.begin(), scan_tail.end());
    expected.push_back(std::byte { 0xD9U });
    std::vector<std::byte> output;
    const EmitTransferResult applied
        = apply_prepared_bundle_jpeg_edit(input, bundle, plan, &output);
    ASSERT_EQ(applied.status, TransferStatus::Ok) << applied.message;
    EXPECT_EQ(output, expected);
}

TEST(JpegIptcC2pa, RemovingXmpOrJumbfAlsoRemovesContentBoundC2pa)
{
    using namespace openmeta;
    const auto c2pa_segments = make_app11_segments("c2pa", 0U);
    const auto generic_jumbf = make_app11_payload("vendor", 0U);
    const std::array<std::byte, 7U> scan_tail = {
        std::byte { 0xFFU }, std::byte { 0xDAU }, std::byte { 0U },
        std::byte { 2U },    std::byte { 0x44U }, std::byte { 0xFFU },
        std::byte { 0xD9U },
    };

    std::vector<std::byte> xmp_input = { std::byte { 0xFFU },
                                         std::byte { 0xD8U } };
    for (const auto& payload : c2pa_segments) {
        append_jpeg_segment(&xmp_input, 0xEBU, payload);
    }
    constexpr char xmp_text[] = "http://ns.adobe.com/xap/1.0/\0<x:xmpmeta/>";
    const std::span<const char> xmp_chars(xmp_text, sizeof(xmp_text) - 1U);
    const auto xmp_bytes = std::as_bytes(xmp_chars);
    const std::vector<std::byte> xmp_marker(xmp_bytes.begin(), xmp_bytes.end());
    append_jpeg_segment(&xmp_input, 0xE1U, xmp_marker);
    xmp_input.insert(xmp_input.end(), scan_tail.begin(), scan_tail.end());

    PreparedTransferBundle empty;
    PlanJpegEditOptions strip_xmp;
    strip_xmp.strip_existing_xmp = true;
    const JpegEditPlan xmp_plan
        = plan_prepared_bundle_jpeg_edit(xmp_input, empty, strip_xmp);
    ASSERT_EQ(xmp_plan.status, TransferStatus::Ok) << xmp_plan.message;
    EXPECT_EQ(xmp_plan.removed_existing_c2pa_segments, 2U);
    EXPECT_EQ(xmp_plan.removed_existing_segments, 3U);
    std::vector<std::byte> expected = { std::byte { 0xFFU },
                                        std::byte { 0xD8U } };
    expected.insert(expected.end(), scan_tail.begin(), scan_tail.end());
    std::vector<std::byte> xmp_output;
    const EmitTransferResult xmp_applied
        = apply_prepared_bundle_jpeg_edit(xmp_input, empty, xmp_plan,
                                          &xmp_output);
    ASSERT_EQ(xmp_applied.status, TransferStatus::Ok) << xmp_applied.message;
    EXPECT_EQ(xmp_output, expected);

    std::vector<std::byte> jumbf_input = { std::byte { 0xFFU },
                                           std::byte { 0xD8U } };
    append_jpeg_segment(&jumbf_input, 0xEBU, generic_jumbf);
    for (const auto& payload : c2pa_segments) {
        append_jpeg_segment(&jumbf_input, 0xEBU, payload);
    }
    jumbf_input.insert(jumbf_input.end(), scan_tail.begin(), scan_tail.end());
    PreparedTransferBundle drop_jumbf;
    PreparedTransferPolicyDecision decision;
    decision.subject         = TransferPolicySubject::Jumbf;
    decision.effective       = TransferPolicyAction::Drop;
    decision.matched_entries = 1U;
    drop_jumbf.policy_decisions.push_back(decision);
    const JpegEditPlan jumbf_plan = plan_prepared_bundle_jpeg_edit(jumbf_input,
                                                                   drop_jumbf);
    ASSERT_EQ(jumbf_plan.status, TransferStatus::Ok) << jumbf_plan.message;
    EXPECT_EQ(jumbf_plan.removed_existing_jumbf_segments, 1U);
    EXPECT_EQ(jumbf_plan.removed_existing_c2pa_segments, 2U);
    EXPECT_EQ(jumbf_plan.removed_existing_segments, 3U);
    std::vector<std::byte> jumbf_output;
    const EmitTransferResult jumbf_applied
        = apply_prepared_bundle_jpeg_edit(jumbf_input, drop_jumbf, jumbf_plan,
                                          &jumbf_output);
    ASSERT_EQ(jumbf_applied.status, TransferStatus::Ok)
        << jumbf_applied.message;
    EXPECT_EQ(jumbf_output, expected);
}

TEST(JpegIptcC2pa, WrittenJumbfBoxesUseDistinctApp11Instances)
{
    using namespace openmeta;
    PreparedTransferBundle bundle;
    bundle.target_format = TransferTargetFormat::Jpeg;
    for (const std::string_view label : { "first", "other" }) {
        const auto app11    = make_app11_payload(label, 0U);
        const auto appended = append_prepared_bundle_jpeg_jumbf(
            &bundle, std::span<const std::byte>(app11).subspan(8U));
        ASSERT_EQ(appended.status, TransferStatus::Ok) << appended.message;
    }
    ASSERT_EQ(bundle.blocks.size(), 2U);
    EXPECT_EQ(bundle.blocks[0].payload.size(), bundle.blocks[1].payload.size());
    EXPECT_NE(bundle.blocks[0].payload[3U], bundle.blocks[1].payload[3U]);

    std::array<std::byte, 1024U> marker_bytes {};
    SpanTransferByteWriter writer(marker_bytes);
    const EmitTransferResult emitted = write_prepared_bundle_jpeg(bundle,
                                                                  writer);
    ASSERT_EQ(emitted.status, TransferStatus::Ok) << emitted.message;
    std::vector<std::byte> jpeg = { std::byte { 0xFFU }, std::byte { 0xD8U } };
    const std::span<const std::byte> written = writer.written_bytes();
    jpeg.insert(jpeg.end(), written.begin(), written.end());
    jpeg.push_back(std::byte { 0xFFU });
    jpeg.push_back(std::byte { 0xD9U });

    std::array<ContainerBlockRef, 8U> blocks {};
    const ScanResult scan = scan_jpeg(jpeg, blocks);
    ASSERT_EQ(scan.status, ScanStatus::Ok);
    ASSERT_EQ(scan.written, 2U);
    EXPECT_EQ(blocks[0].part_count, 1U);
    EXPECT_EQ(blocks[1].part_count, 1U);
    EXPECT_NE(blocks[0].group, blocks[1].group);
}

TEST(JpegIptcC2pa, IncomingManifestAvoidsRetainedVendorInstance)
{
    using namespace openmeta;
    const auto vendor            = make_app11_segments("acme", 140U);
    const auto incoming          = make_app11_segments("c2pa", 140U);
    std::vector<std::byte> image = { std::byte { 0xFF }, std::byte { 0xD8 } };
    for (const auto& part : vendor)
        append_jpeg_segment(&image, 0xEBU, part);
    image.insert(image.end(), { std::byte { 0xFF }, std::byte { 0xD9 } });

    PreparedTransferBundle bundle;
    bundle.target_format = TransferTargetFormat::Jpeg;
    PreparedTransferPolicyDecision decision;
    decision.subject              = TransferPolicySubject::C2pa;
    decision.effective            = TransferPolicyAction::Keep;
    decision.c2pa_mode            = TransferC2paMode::PreserveRaw;
    decision.c2pa_source_kind     = TransferC2paSourceKind::ContentBound;
    decision.c2pa_prepared_output = TransferC2paPreparedOutput::PreservedRaw;
    bundle.policy_decisions.push_back(decision);
    for (const auto& part : incoming) {
        PreparedTransferBlock segment;
        segment.kind    = TransferBlockKind::C2pa;
        segment.route   = "jpeg:app11-c2pa";
        segment.order   = 140U + static_cast<uint32_t>(bundle.blocks.size());
        segment.payload = part;
        bundle.blocks.push_back(std::move(segment));
    }
    const auto check = [&](const std::vector<std::byte>& source) {
        const auto plan = plan_prepared_bundle_jpeg_edit(source, bundle);
        EXPECT_EQ(plan.status, TransferStatus::Ok) << plan.message;
        std::vector<std::byte> output;
        const auto applied = apply_prepared_bundle_jpeg_edit(source, bundle,
                                                             plan, &output);
        EXPECT_EQ(applied.status, TransferStatus::Ok) << applied.message;
        PreparedTransferPackagePlan package;
        const auto built = build_prepared_bundle_jpeg_package(source, bundle,
                                                              plan, &package);
        EXPECT_EQ(built.status, TransferStatus::Ok) << built.message;
        std::vector<std::byte> replay(output.size());
        SpanTransferByteWriter writer(replay);
        EXPECT_EQ(write_prepared_transfer_package(source, bundle, package,
                                                  writer)
                      .status,
                  TransferStatus::Ok);
        EXPECT_EQ(replay, output);
        return output;
    };
    const auto output = check(image);
    std::array<ContainerBlockRef, 8U> blocks {};
    const auto result = scan_jpeg(output, blocks);
    ASSERT_EQ(result.status, ScanStatus::Ok);
    ASSERT_EQ(result.written, 4U);
    unsigned vendor_parts = 0U;
    unsigned c2pa_parts   = 0U;
    for (uint32_t i = 0U; i < result.written; ++i) {
        ASSERT_EQ(blocks[i].part_count, 2U);
        const size_t offset = static_cast<size_t>(blocks[i].outer_offset) + 4U;
        const auto payload  = std::span<const std::byte>(output).subspan(
            offset, static_cast<size_t>(blocks[i].outer_size) - 4U);
        ASSERT_LT(blocks[i].part_index, 2U);
        const size_t part = blocks[i].part_index;
        if (payload[2] == std::byte { 0U }
            && payload[3] == std::byte { 140U }) {
            EXPECT_EQ(std::vector<std::byte>(payload.begin(), payload.end()),
                      vendor[part]);
            ++vendor_parts;
        } else {
            ASSERT_EQ(payload.size(), incoming[part].size());
            EXPECT_TRUE(std::equal(payload.begin() + 4, payload.end(),
                                   incoming[part].begin() + 4));
            ++c2pa_parts;
        }
        EXPECT_EQ(bundle.blocks[part].payload, incoming[part]);
    }
    EXPECT_EQ(vendor_parts, 2U);
    EXPECT_EQ(c2pa_parts, 2U);
    // Remapping selects the same number on repeat and package replay.
    EXPECT_EQ(check(output), output);
}

TEST(JpegIptcC2pa, JpegXtApp11BoxesArePreservedWhenDroppingJumbf)
{
    using namespace openmeta;
    std::vector<std::byte> jpeg = { std::byte { 0xFFU }, std::byte { 0xD8U } };
    constexpr std::array<std::byte, 4U> layer_data = {
        std::byte { 'H' },
        std::byte { 'D' },
        std::byte { 'R' },
        std::byte { '!' },
    };
    const std::array<std::array<char, 4U>, 2U> layer_types = {
        std::array<char, 4U> { 'S', 'P', 'E', 'C' },
        std::array<char, 4U> { 'R', 'E', 'S', 'I' },
    };
    for (const auto type : layer_types) {
        std::vector<std::byte> box;
        append_box(&box, type, layer_data);
        std::vector<std::byte> payload = {
            std::byte { 'J' },
            std::byte { 'P' },
            std::byte { 0U },
            std::byte { 0U },
        };
        append_u32be(&payload, 1U);
        payload.insert(payload.end(), box.begin(), box.end());
        append_jpeg_segment(&jpeg, 0xEBU, payload);
    }
    constexpr std::array<std::byte, 7U> scan_tail = {
        std::byte { 0xFFU }, std::byte { 0xDAU }, std::byte { 0U },
        std::byte { 2U },    std::byte { 0x55U }, std::byte { 0xFFU },
        std::byte { 0xD9U },
    };
    jpeg.insert(jpeg.end(), scan_tail.begin(), scan_tail.end());

    PreparedTransferBundle drop_jumbf;
    PreparedTransferPolicyDecision decision;
    decision.subject         = TransferPolicySubject::Jumbf;
    decision.effective       = TransferPolicyAction::Drop;
    decision.matched_entries = 1U;
    drop_jumbf.policy_decisions.push_back(decision);

    const JpegEditPlan plan = plan_prepared_bundle_jpeg_edit(jpeg, drop_jumbf);
    ASSERT_EQ(plan.status, TransferStatus::Ok) << plan.message;
    EXPECT_EQ(plan.removed_existing_jumbf_segments, 0U);
    EXPECT_EQ(plan.removed_existing_segments, 0U);
    std::vector<std::byte> output;
    const EmitTransferResult applied
        = apply_prepared_bundle_jpeg_edit(jpeg, drop_jumbf, plan, &output);
    ASSERT_EQ(applied.status, TransferStatus::Ok) << applied.message;
    EXPECT_EQ(output, jpeg);
}

TEST(JpegIptcC2pa, C2paSourceEntriesDoNotDropUnrelatedTargetJumbf)
{
    using namespace openmeta;
    MetaStore source;
    const BlockId c2pa_block = source.add_block(BlockInfo {});
    Entry entry;
    entry.origin.block = c2pa_block;
    entry.key          = make_jumbf_field_key(source.arena(), "c2pa.detected");
    entry.value        = make_u64(1U);
    ASSERT_NE(source.add_entry(entry), kInvalidEntryId);
    entry.key = make_jumbf_cbor_key(source.arena(), "claims.0.claim_generator");
    entry.value = make_text(source.arena(), "fixture", TextEncoding::Ascii);
    ASSERT_NE(source.add_entry(entry), kInvalidEntryId);
    source.finalize();

    const TransferSafetyAudit audit
        = transfer_safety_audit_from_store(source,
                                           TransferSafetyMode::CompatibleFile);
    EXPECT_EQ(audit.source_non_c2pa_jumbf, 0U);
    EXPECT_EQ(audit.source_c2pa, 1U);

    MetaStore separate_groups;
    const BlockId separate_c2pa = separate_groups.add_block(BlockInfo {});
    Entry separate_entry;
    separate_entry.origin.block = separate_c2pa;
    separate_entry.key          = make_jumbf_field_key(separate_groups.arena(),
                                                       "c2pa.detected");
    separate_entry.value        = make_u64(1U);
    ASSERT_NE(separate_groups.add_entry(separate_entry), kInvalidEntryId);
    const BlockId generic_block = separate_groups.add_block(BlockInfo {});
    separate_entry.origin.block = generic_block;
    separate_entry.key          = make_jumbf_field_key(separate_groups.arena(),
                                                       "vendor.semantic.title");
    separate_entry.value        = make_text(separate_groups.arena(), "generic",
                                            TextEncoding::Ascii);
    ASSERT_NE(separate_groups.add_entry(separate_entry), kInvalidEntryId);
    separate_groups.finalize();
    const TransferSafetyAudit separate_audit
        = transfer_safety_audit_from_store(separate_groups,
                                           TransferSafetyMode::CompatibleFile);
    EXPECT_EQ(separate_audit.source_c2pa, 1U);
    EXPECT_EQ(separate_audit.source_non_c2pa_jumbf, 1U);

    MetaStore unfinalized;
    const BlockId unfinalized_block = unfinalized.add_block(BlockInfo {});
    Entry unfinalized_entry;
    unfinalized_entry.origin.block = unfinalized_block;
    unfinalized_entry.key          = make_jumbf_field_key(unfinalized.arena(),
                                                          "c2pa.semantic.manifest_count");
    unfinalized_entry.value        = make_u64(1U);
    ASSERT_NE(unfinalized.add_entry(unfinalized_entry), kInvalidEntryId);
    unfinalized_entry.key   = make_jumbf_cbor_key(unfinalized.arena(),
                                                  "claims.0.claim_generator");
    unfinalized_entry.value = make_text(unfinalized.arena(), "fixture",
                                        TextEncoding::Ascii);
    ASSERT_NE(unfinalized.add_entry(unfinalized_entry), kInvalidEntryId);
    const TransferSafetyAudit unfinalized_audit
        = transfer_safety_audit_from_store(unfinalized,
                                           TransferSafetyMode::CompatibleFile);
    EXPECT_EQ(unfinalized_audit.source_non_c2pa_jumbf, 1U);

    MetaStore unassigned;
    Entry unassigned_entry;
    unassigned_entry.key   = make_jumbf_cbor_key(unassigned.arena(),
                                                 "claims.0.claim_generator");
    unassigned_entry.value = make_text(unassigned.arena(), "fixture",
                                       TextEncoding::Ascii);
    ASSERT_NE(unassigned.add_entry(unassigned_entry), kInvalidEntryId);
    unassigned.finalize();
    const TransferSafetyAudit unassigned_audit
        = transfer_safety_audit_from_store(unassigned,
                                           TransferSafetyMode::CompatibleFile);
    EXPECT_EQ(unassigned_audit.source_non_c2pa_jumbf, 1U);
    PreparedTransferBundle bundle;
    bundle.target_format = TransferTargetFormat::Jpeg;
    bundle.empty_source  = true;
    PreparedTransferPolicyDecision keep_jumbf;
    keep_jumbf.subject         = TransferPolicySubject::Jumbf;
    keep_jumbf.effective       = TransferPolicyAction::Keep;
    keep_jumbf.reason          = TransferPolicyReason::NotPresent;
    keep_jumbf.matched_entries = 0U;
    bundle.policy_decisions.push_back(keep_jumbf);

    const std::vector<std::byte> generic_jumbf = make_app11_payload("vendor",
                                                                    0U);
    std::vector<std::byte> target              = { std::byte { 0xFFU },
                                                   std::byte { 0xD8U } };
    append_jpeg_segment(&target, 0xEBU, generic_jumbf);
    constexpr std::array<std::byte, 7U> scan_tail = {
        std::byte { 0xFFU }, std::byte { 0xDAU }, std::byte { 0U },
        std::byte { 2U },    std::byte { 0x44U }, std::byte { 0xFFU },
        std::byte { 0xD9U },
    };
    target.insert(target.end(), scan_tail.begin(), scan_tail.end());
    ExecutePreparedTransferOptions options;
    options.edit_requested = true;
    options.edit_apply     = true;
    const ExecutePreparedTransferResult edited
        = execute_prepared_transfer(&bundle, target, options);
    ASSERT_EQ(edited.edit_apply.status, TransferStatus::Ok)
        << edited.edit_plan_message << edited.edit_apply.message;
    EXPECT_EQ(edited.edited_output, target);

    PreparedTransferBundle privacy_bundle = bundle;
    privacy_bundle.require_jumbf_action   = true;
    const ExecutePreparedTransferResult privacy_edit
        = execute_prepared_transfer(&privacy_bundle, target, options);
    EXPECT_EQ(privacy_edit.edit_apply.status, TransferStatus::Unsupported);
    EXPECT_NE(privacy_edit.edit_plan_message.find("destination JUMBF"),
              std::string::npos);
    EXPECT_TRUE(privacy_edit.edited_output.empty());

    PreparedTransferBundle drop_bundle             = bundle;
    drop_bundle.policy_decisions.front().effective = TransferPolicyAction::Drop;
    drop_bundle.policy_decisions.front().reason
        = TransferPolicyReason::ExplicitDrop;
    const ExecutePreparedTransferResult dropped
        = execute_prepared_transfer(&drop_bundle, target, options);
    ASSERT_EQ(dropped.edit_apply.status, TransferStatus::Ok)
        << dropped.edit_plan_message << dropped.edit_apply.message;
    std::vector<std::byte> expected = { std::byte { 0xFFU },
                                        std::byte { 0xD8U } };
    expected.insert(expected.end(), scan_tail.begin(), scan_tail.end());
    EXPECT_EQ(dropped.edited_output, expected);
}
