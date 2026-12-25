// SPDX-License-Identifier: Apache-2.0

#include "../src/openmeta/jpeg_xmp_guid_internal.h"
#include "metadata_container_test_fixture.h"

#include "openmeta/metadata_authoring.h"
#include "openmeta/metadata_transfer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace openmeta {
namespace {
    using Bytes = std::vector<std::byte>;
    using container_test::append_bytes;
    constexpr char kSchema[]   = "urn:studio:render";
    constexpr char kMain[]     = "http://ns.adobe.com/xap/1.0/";
    constexpr char kExtended[] = "http://ns.adobe.com/xmp/extension/";

    static std::string_view text(std::span<const std::byte> bytes)
    {
        return { reinterpret_cast<const char*>(bytes.data()), bytes.size() };
    }

    static std::span<const std::byte> bytes(std::string_view value)
    {
        return std::as_bytes(std::span(value.data(), value.size()));
    }

    static void segment(Bytes* output, uint8_t marker,
                        std::span<const std::byte> data)
    {
        ASSERT_LE(data.size(), 65533U);
        output->push_back(std::byte { 0xFF });
        output->push_back(static_cast<std::byte>(marker));
        output->push_back(static_cast<std::byte>((data.size() + 2U) >> 8U));
        output->push_back(static_cast<std::byte>((data.size() + 2U) & 255U));
        append_bytes(output, data);
    }

    struct Sink final : JpegTransferEmitter, TransferByteWriter {
        Bytes output;
        TransferStatus
        write_app_marker(uint8_t code,
                         std::span<const std::byte> data) noexcept override
        {
            segment(&output, code, data);
            return TransferStatus::Ok;
        }

        TransferStatus write(std::span<const std::byte> data) noexcept override
        {
            append_bytes(&output, data);
            return TransferStatus::Ok;
        }
    };

    static PrepareTransferRequest jpeg_request()
    {
        PrepareTransferRequest req;
        req.include_exif_app1 = false;
        req.xmp_existing_namespace_policy
            = XmpExistingNamespacePolicy::PreserveCustom;
        req.xmp_preferred_prefixes      = { { kSchema, "studio" } };
        req.jpeg_extended_xmp_max_bytes = 512U * 1024U;
        return req;
    }

    static void create_fields(std::string_view detail, MetaStore* store)
    {
        const std::array<MetadataAuthoringEntry, 2> fields { {
            { make_xmp_property_key_view(kSchema, "Detail"),
              make_value_view_text(detail, TextEncoding::Utf8) },
            { make_xmp_property_key_view(kSchema, "Samples"),
              make_value_view_text("256", TextEncoding::Utf8) },
        } };
        ASSERT_TRUE(create_metadata_store(fields, store).ok());
    }

    static void prepare(std::string_view detail, PreparedTransferBundle* bundle)
    {
        MetaStore store;
        ASSERT_NO_FATAL_FAILURE(create_fields(detail, &store));
        const auto r = prepare_metadata_for_target(store, jpeg_request(),
                                                   bundle);
        ASSERT_EQ(r.status, TransferStatus::Ok) << r.message;
        ASSERT_FALSE(bundle->blocks.empty());
    }

    static void edit_all(const Bytes& source,
                         const PreparedTransferBundle& bundle,
                         const JpegEditPlan& plan, Bytes* output)
    {
        ASSERT_EQ(plan.status, TransferStatus::Ok) << plan.message;
        *output            = source;
        const auto applied = apply_prepared_bundle_jpeg_edit(*output, bundle,
                                                             plan, output);
        ASSERT_EQ(applied.status, TransferStatus::Ok) << applied.message;
        EXPECT_EQ(output->size(), plan.output_size);
        Sink stream;
        const auto written = write_prepared_bundle_jpeg_edit(source, bundle,
                                                             plan, stream);
        ASSERT_EQ(written.status, TransferStatus::Ok) << written.message;
        EXPECT_EQ(stream.output, *output);
        PreparedTransferPackagePlan package;
        const auto compiled = build_prepared_bundle_jpeg_package(source, bundle,
                                                                 plan,
                                                                 &package);
        ASSERT_EQ(compiled.status, TransferStatus::Ok) << compiled.message;
        Sink packaged;
        const auto emitted = write_prepared_transfer_package(source, bundle,
                                                             package, packaged);
        ASSERT_EQ(emitted.status, TransferStatus::Ok) << emitted.message;
        EXPECT_EQ(packaged.output, *output);
    }

    TEST(JpegExtendedXmpTransfer,
         IdentifierIncludesExactBytesAcrossPaddingBoundary)
    {
        struct Vector final {
            size_t size;
            std::string_view guid;
        };
        constexpr std::array<Vector, 5> cases { {
            { 0U, "D41D8CD98F00B204E9800998ECF8427E" },
            { 55U, "04364420E25C512FD958A70738AA8F72" },
            { 56U, "668A72D5BA17F08E62DABCAFAD6DB14B" },
            { 64U, "C1BB4F81D892B2D57947682AEB252456" },
            { 65U, "1BC932052302D074BDEC39795FE00CF6" },
        } };
        const std::string input(66U, 'x');
        for (const auto& c : cases) {
            const auto id = detail::jpeg_extended_xmp_guid(
                bytes(input).subspan(1U, c.size));
            EXPECT_EQ(std::string_view(id.data(), id.size()), c.guid) << c.size;
        }
    }

    TEST(JpegExtendedXmpTransfer,
         OptInBoundsWholePortablePacketBeforePublishing)
    {
        PreparedTransferBundle small;
        ASSERT_NO_FATAL_FAILURE(prepare("a", &small));
        const auto overhead = small.generated_xmp_sidecar.size() - 1U;
        ASSERT_LT(overhead, 65502U);
        for (const size_t count : { 65502U, 65503U, 150000U }) {
            SCOPED_TRACE(count);
            MetaStore store;
            ASSERT_NO_FATAL_FAILURE(
                create_fields(std::string(count - overhead, 's'), &store));
            auto req                        = jpeg_request();
            req.jpeg_extended_xmp_max_bytes = static_cast<uint32_t>(count);
            PreparedTransferBundle bundle;
            const auto r = prepare_metadata_for_target(store, req, &bundle);
            ASSERT_EQ(r.status, TransferStatus::Ok) << r.message;
            EXPECT_EQ(bundle.generated_xmp_sidecar.size(), count);
            ASSERT_FALSE(bundle.blocks.empty());
            EXPECT_EQ(bundle.blocks.size() == 1U, count == 65502U);
            auto legacy                        = req;
            legacy.jpeg_extended_xmp_max_bytes = 0U;
            PreparedTransferBundle ordinary;
            ASSERT_EQ(
                prepare_metadata_for_target(store, legacy, &ordinary).status,
                TransferStatus::Ok);
            ASSERT_EQ(ordinary.blocks.size(), 1U);
            EXPECT_EQ(ordinary.generated_xmp_sidecar,
                      bundle.generated_xmp_sidecar);
            if (count == 65502U) {
                EXPECT_EQ(ordinary.blocks.front().payload,
                          bundle.blocks.front().payload);
            }
            if (count == 150000U) {
                Sink sink;
                EXPECT_NE(emit_prepared_bundle_jpeg(ordinary, sink).status,
                          TransferStatus::Ok);
                EXPECT_TRUE(sink.output.empty());
            }
            --req.jpeg_extended_xmp_max_bytes;
            const auto failed = prepare_metadata_for_target(store, req,
                                                            &bundle);
            EXPECT_EQ(failed.status, TransferStatus::LimitExceeded)
                << failed.message;
            EXPECT_EQ(failed.code, PrepareTransferCode::XmpPackFailed);
            EXPECT_TRUE(bundle.blocks.empty());
            EXPECT_TRUE(bundle.generated_xmp_sidecar.empty());
        }
    }

    TEST(JpegExtendedXmpTransfer,
         RejectsInapplicableLimitsAndCallerSuppliedLink)
    {
        MetaStore store;
        ASSERT_NO_FATAL_FAILURE(create_fields("new", &store));
        PreparedTransferBundle bundle;
        const auto rejected = [&](const PrepareTransferRequest& req) {
            const auto r = prepare_metadata_for_target(store, req, &bundle);
            EXPECT_EQ(r.status, TransferStatus::InvalidArgument) << r.message;
            EXPECT_EQ(r.code, PrepareTransferCode::XmpPackFailed);
            EXPECT_TRUE(bundle.blocks.empty());
        };
        auto req                        = jpeg_request();
        req.jpeg_extended_xmp_max_bytes = kMaxJpegExtendedXmpBytes + 1U;
        rejected(req);
        req.jpeg_extended_xmp_max_bytes = kMaxJpegExtendedXmpBytes;
        req.target_format               = TransferTargetFormat::Png;
        rejected(req);
        req.target_format = TransferTargetFormat::Jpeg;
        req.xmp_preferred_prefixes.clear();
        req.xmp_portable = false;
        rejected(req);
        req.xmp_portable     = true;
        req.include_xmp_app1 = false;
        rejected(req);
        req.include_xmp_app1 = true;
        const MetadataAuthoringEntry forged {
            make_xmp_property_key_view("http://ns.adobe.com/xmp/note/",
                                       "HasExtendedXMP"),
            make_value_view_text("0123456789ABCDEF0123456789ABCDEF",
                                 TextEncoding::Utf8)
        };
        ASSERT_TRUE(create_metadata_store(std::span(&forged, 1U), &store).ok());
        rejected(req);
    }

    static uint32_t read_be(std::span<const std::byte> data)
    {
        uint32_t result = 0U;
        for (const auto b : data.first(4U))
            result = (result << 8U) | std::to_integer<uint32_t>(b);
        return result;
    }

    TEST(JpegExtendedXmpTransfer, EmitsOneLinkedTreeAndKeepsCompleteSidecar)
    {
        const std::string detail(150000U, 'x');
        PreparedTransferBundle bundle;
        ASSERT_NO_FATAL_FAILURE(prepare(detail, &bundle));
        ASSERT_EQ(bundle.blocks.size(), 4U);
        const auto side = text(bundle.generated_xmp_sidecar);
        EXPECT_NE(side.find(detail), std::string_view::npos);
        EXPECT_EQ(side.find("HasExtendedXMP"), std::string_view::npos);
        const auto main = text(bundle.blocks.front().payload);
        ASSERT_TRUE(main.starts_with(std::string_view(kMain, sizeof(kMain))));
        EXPECT_LE(main.size(), 65502U + sizeof(kMain));
        EXPECT_NE(main.find("<studio:Samples>256</studio:Samples>"),
                  std::string_view::npos);
        EXPECT_EQ(main.find("<studio:Detail>"), std::string_view::npos);
        Bytes extension;
        Bytes markers;
        for (const auto& block : bundle.blocks) {
            EXPECT_EQ(block.kind, TransferBlockKind::Xmp);
            EXPECT_EQ(block.route, "jpeg:app1-xmp");
            ASSERT_LE(block.payload.size(), 65533U);
            segment(&markers, 0xE1, block.payload);
        }
        for (size_t i = 1U; i < bundle.blocks.size(); ++i) {
            const std::span<const std::byte> part(bundle.blocks[i].payload);
            ASSERT_GT(part.size(), 75U);
            EXPECT_TRUE(text(part).starts_with(
                std::string_view(kExtended, sizeof(kExtended))));
            if (i + 1U < bundle.blocks.size()) {
                EXPECT_EQ(part.size(), 65533U);
            }
            EXPECT_EQ(read_be(part.subspan(71U)), extension.size());
            append_bytes(&extension, part.subspan(75U));
        }
        const auto guid = detail::jpeg_extended_xmp_guid(extension);
        const std::string_view id(guid.data(), guid.size());
        EXPECT_NE(main.find(id), std::string_view::npos);
        for (size_t i = 1U; i < bundle.blocks.size(); ++i) {
            const std::span<const std::byte> part(bundle.blocks[i].payload);
            EXPECT_EQ(text(part.subspan(35U, 32U)), id);
            EXPECT_EQ(read_be(part.subspan(67U)), extension.size());
        }
        EXPECT_NE(text(extension).find(detail), std::string_view::npos);
        EXPECT_EQ(text(extension).find("<studio:Samples>"),
                  std::string_view::npos);
        Sink emitted;
        ASSERT_EQ(emit_prepared_bundle_jpeg(bundle, emitted).status,
                  TransferStatus::Ok);
        EXPECT_EQ(emitted.output, markers);

        const auto input = container_test::make_jpeg_fixture().bytes;
        Bytes first;
        ASSERT_NO_FATAL_FAILURE(
            edit_all(input, bundle,
                     plan_prepared_bundle_jpeg_edit(input, bundle), &first));
        Bytes repeat;
        const auto plan = plan_prepared_bundle_jpeg_edit(first, bundle);
        ASSERT_NO_FATAL_FAILURE(edit_all(first, bundle, plan, &repeat));
        EXPECT_TRUE(plan.in_place_possible);
        EXPECT_EQ(first, repeat);
    }

    TEST(JpegExtendedXmpTransfer,
         RemovesStaleChunksAndDuplicateMainsEvenAtSameWidth)
    {
        PreparedTransferBundle small;
        PreparedTransferBundle large;
        ASSERT_NO_FATAL_FAILURE(prepare("new", &small));
        ASSERT_NO_FATAL_FAILURE(prepare(std::string(77000U, 'q'), &large));
        ASSERT_GE(large.blocks.size(), 3U);
        auto fixture        = container_test::make_jpeg_fixture();
        const auto original = std::span<const std::byte>(fixture.bytes);
        Bytes clean;
        append_bytes(&clean, original.first(fixture.scan_offset));
        segment(&clean, 0xE1,
                bytes("Vendor http://ns.adobe.com/xmp/extension/"));
        segment(&clean, 0xE1,
                bytes("http://ns.adobe.com/xap/1.0/!not-a-packet"));
        segment(&clean, 0xE2, bytes("unchanged profile"));
        Bytes dirty = clean;
        segment(&dirty, 0xE1, small.blocks[0].payload);
        segment(&dirty, 0xE1, large.blocks[1].payload);
        segment(&dirty, 0xE1, small.blocks[0].payload);
        append_bytes(&clean, original.subspan(fixture.scan_offset));
        append_bytes(&dirty, original.subspan(fixture.scan_offset));
        PreparedTransferBundle empty;
        Bytes output;
        ASSERT_NO_FATAL_FAILURE(
            edit_all(dirty, empty, plan_prepared_bundle_jpeg_edit(dirty, empty),
                     &output));
        EXPECT_EQ(output, dirty);
        PlanJpegEditOptions force;
        force.mode = JpegEditMode::InPlace;
        EXPECT_EQ(plan_prepared_bundle_jpeg_edit(dirty, small, force).status,
                  TransferStatus::Unsupported);
        const auto replace = plan_prepared_bundle_jpeg_edit(dirty, small);
        EXPECT_EQ(replace.selected_mode, JpegEditMode::MetadataRewrite);
        EXPECT_EQ(replace.replaced_xmp_carriers, 3U);
        ASSERT_NO_FATAL_FAILURE(edit_all(dirty, small, replace, &output));
        Bytes reference;
        ASSERT_NO_FATAL_FAILURE(
            edit_all(clean, small, plan_prepared_bundle_jpeg_edit(clean, small),
                     &reference));
        EXPECT_EQ(output, reference);
        PlanJpegEditOptions strip;
        strip.strip_existing_xmp = true;
        const auto removal       = plan_prepared_bundle_jpeg_edit(dirty, empty,
                                                                  strip);
        EXPECT_EQ(removal.removed_existing_segments, 3U);
        ASSERT_NO_FATAL_FAILURE(edit_all(dirty, empty, removal, &output));
        EXPECT_EQ(output, clean);
    }

    TEST(JpegExtendedXmpTransfer, RemovesOnlyActualMarkersAcrossTablesAndScans)
    {
        PreparedTransferBundle large;
        ASSERT_NO_FATAL_FAILURE(prepare(std::string(70000U, 'z'), &large));
        ASSERT_EQ(large.blocks.size(), 3U);
        const auto fixture  = container_test::make_jpeg_fixture();
        const auto original = std::span<const std::byte>(fixture.bytes);
        const auto scan     = original.subspan(fixture.scan_offset,
                                               original.size() - fixture.scan_offset
                                                   - 2U);
        const auto jpeg     = [&](bool include_xmp) {
            Bytes out;
            append_bytes(&out, original.first(fixture.scan_offset));
            if (include_xmp)
                segment(&out, 0xE1, large.blocks[0].payload);
            segment(&out, 0xDB, bytes("quantization table"));
            if (include_xmp)
                segment(&out, 0xE1, large.blocks[1].payload);
            append_bytes(&out, scan);
            append_bytes(&out,
                             bytes(std::string_view(kExtended, sizeof(kExtended))));
            segment(&out, 0xE1, bytes("Vendor metadata"));
            if (include_xmp)
                segment(&out, 0xE1, large.blocks[2].payload);
            append_bytes(&out, scan);
            append_bytes(&out, original.last(2U));
            return out;
        };
        const auto input = jpeg(true);
        const auto clean = jpeg(false);
        Bytes output;
        PreparedTransferBundle empty;
        PlanJpegEditOptions strip;
        strip.strip_existing_xmp = true;
        const auto plan = plan_prepared_bundle_jpeg_edit(input, empty, strip);
        ASSERT_NO_FATAL_FAILURE(edit_all(input, empty, plan, &output));
        EXPECT_EQ(plan.removed_existing_segments, 3U);
        EXPECT_EQ(output, clean);
        PreparedTransferBundle small;
        ASSERT_NO_FATAL_FAILURE(prepare("new", &small));
        const auto replace = plan_prepared_bundle_jpeg_edit(input, small);
        ASSERT_NO_FATAL_FAILURE(edit_all(input, small, replace, &output));
        EXPECT_EQ(replace.replaced_xmp_carriers, 3U);
        Bytes reference;
        ASSERT_NO_FATAL_FAILURE(
            edit_all(clean, small, plan_prepared_bundle_jpeg_edit(clean, small),
                     &reference));
        EXPECT_EQ(output, reference);
    }

#if OPENMETA_HAS_EXPAT
    struct BoundedJpeg final {
        std::span<const std::byte> allowed;
        uint64_t bytes_read = 0U;
        bool touched_raster = false;

        static RandomAccessIoResult read_at(void* context, uint64_t offset,
                                            std::span<std::byte> dest) noexcept
        {
            auto& src = *static_cast<BoundedJpeg*>(context);
            if (offset > src.allowed.size()
                || dest.size() > src.allowed.size() - offset) {
                src.touched_raster = true;
                return { RandomAccessIoCode::IoError, 0U };
            }
            const auto data = src.allowed.subspan(static_cast<size_t>(offset),
                                                  dest.size());
            std::copy(data.begin(), data.end(), dest.begin());
            src.bytes_read += dest.size();
            return { RandomAccessIoCode::Ok, dest.size() };
        }
    };

    TEST(JpegExtendedXmpTransfer,
         CallbackUsesOneLogicalPayloadAndChargesAllReads)
    {
        PreparedTransferBundle bundle;
        const std::string detail(145000U, 'v');
        ASSERT_NO_FATAL_FAILURE(prepare(detail, &bundle));
        ASSERT_EQ(bundle.blocks.size(), 4U);

        Bytes input { std::byte { 0xFF }, std::byte { 0xD8 } };
        // Physical order differs from logical order, including a chunk before
        // the main packet. The image tail is intentionally unavailable.
        for (size_t i : { 3U, 0U, 2U, 1U })
            segment(&input, 0xE1, bundle.blocks[i].payload);
        const size_t last_byte = input.size() - 1U;
        input.push_back(std::byte { 0xFF });
        input.push_back(std::byte { 0xDA });
        input.insert(input.end(), 1024U, std::byte { 0 });

        std::array<ContainerBlockRef, 16> blocks {};
        std::array<ExifIfdRef, 32> ifds {};
        std::array<uint32_t, 16> indices {};
        std::array<std::byte, 512> window {};
        Bytes payload(256U * 1024U);
        ReadTransferSourceSnapshotRandomAccessScratch scratch;
        scratch.blocks                            = blocks;
        scratch.ifds                              = ifds;
        scratch.payload_indices                   = indices;
        scratch.read_window                       = window;
        scratch.payload                           = payload;
        scratch.window_options.minimum_read_bytes = window.size();
        const auto probe = [&](const RandomAccessReadLimits& limits) {
            BoundedJpeg source { input };
            const auto callback = make_callback_random_access_source(
                input.size() + 8000000U, &source, BoundedJpeg::read_at, true);
            auto r = read_transfer_source_snapshot_random_access(
                make_random_access_source_range(callback),
                ContainerFormat::Jpeg, scratch, {}, limits);
            EXPECT_FALSE(source.touched_raster);
            EXPECT_EQ(source.bytes_read, r.input.bytes_completed);
            EXPECT_LE(source.bytes_read, limits.max_total_bytes);
            return r;
        };
        RandomAccessReadLimits limits;
        limits.max_total_bytes       = 500000U;
        limits.max_single_read_bytes = 65535U;
        const auto good              = probe(limits);
        ASSERT_TRUE(good.complete()) << static_cast<int>(good.code) << " "
                                     << static_cast<int>(good.status);
        EXPECT_EQ(good.read.xmp.status, XmpDecodeStatus::Ok);
        EXPECT_GT(good.input.bytes_completed, detail.size());
        MetaKeyView key;
        key.kind                            = MetaKeyKind::XmpProperty;
        key.data.xmp_property.schema_ns     = kSchema;
        key.data.xmp_property.property_path = "Detail";
        const auto& store                   = good.snapshot.store;
        const auto ids                      = store.find_all(key);
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(text(store.arena().span(
                      store.entry(ids.front()).value.data.span)),
                  detail);
        key.data.xmp_property.schema_ns     = "http://ns.adobe.com/xmp/note/";
        key.data.xmp_property.property_path = "HasExtendedXMP";
        EXPECT_TRUE(store.find_all(key).empty());

        auto less                  = limits;
        less.max_single_read_bytes = 16000U;
        const auto request_limited = probe(less);
        EXPECT_EQ(request_limited.status, TransferStatus::LimitExceeded);
        EXPECT_EQ(request_limited.input.code,
                  RandomAccessReadCode::RequestTooLarge);
        EXPECT_GT(request_limited.input.failure_request_bytes,
                  less.max_single_read_bytes);
        less                 = limits;
        less.max_total_bytes = good.input.bytes_completed - 1U;
        EXPECT_EQ(probe(less).status, TransferStatus::LimitExceeded);
        scratch.payload         = std::span<std::byte>(payload).first(32768U);
        const auto short_buffer = probe(limits);
        EXPECT_EQ(short_buffer.code,
                  ReadTransferSourceSnapshotRandomAccessCode::ScratchTooSmall);
        EXPECT_GT(short_buffer.payload_scratch_needed, detail.size());
        scratch.payload = payload;
        input[last_byte] ^= std::byte { 1 };
        const auto damaged = probe(limits);
        EXPECT_EQ(damaged.status, TransferStatus::Malformed);
        EXPECT_EQ(damaged.read.xmp.status, XmpDecodeStatus::Malformed);
        EXPECT_FALSE(damaged.complete());
    }
#endif
}  // namespace
}  // namespace openmeta
