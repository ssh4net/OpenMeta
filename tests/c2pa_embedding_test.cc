// SPDX-License-Identifier: Apache-2.0
#include "openmeta/c2pa_embedding.h"

#include "jumbf_test_fixture.h"
#include "metadata_container_test_fixture.h"
#include "public_metadata_fixtures.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace openmeta {
namespace {
    using Format = TransferTargetFormat;
    using Buffer = std::vector<std::byte>;
    using Bytes  = std::span<const std::byte>;
    using namespace container_test;
    using test_fixture::detail::append_ascii;
    using test_fixture::detail::append_box;

    Buffer superbox(std::string_view type, std::string_view label,
                    Bytes children)
    {
        auto description = jumbf_test::cbor_description(label);
        for (size_t i = 0; i < 4U; ++i)
            description[i] = static_cast<std::byte>(type[i]);
        Buffer contents, box;
        append_box(&contents, fourcc('j', 'u', 'm', 'd'), description);
        append_bytes(&contents, children);
        append_box(&box, fourcc('j', 'u', 'm', 'b'), contents);
        return box;
    }

    Buffer cbor_box(std::string_view type, std::string_view label, Bytes cbor)
    {
        Buffer children;
        append_box(&children, fourcc('c', 'b', 'o', 'r'), cbor);
        return superbox(type, label, children);
    }

    void text(Buffer* out, std::string_view value)
    {
        if (value.size() < 24U)
            out->push_back(static_cast<std::byte>(0x60U + value.size()));
        else {
            out->push_back(std::byte { 0x78 });
            out->push_back(static_cast<std::byte>(value.size()));
        }
        append_ascii(out, value);
    }

    void digest(Buffer* out)
    {
        text(out, "hash");
        out->push_back(std::byte { 0x58 });
        out->push_back(std::byte { 32 });
        out->insert(out->end(), 32U, std::byte { 0x23 });
    }

    // A structural fixture with a thumbnail alongside the actual claim. The
    // digest and detached COSE signature are dummy bytes, never trust evidence.
    Buffer manifest(C2paByteRange range, bool bmff = false,
                    std::string_view signature_uri = "self#jumbf=c2pa.signature",
                    bool old_claim = false, Buffer* claim_output = nullptr)
    {
        const std::string label = bmff ? "c2pa.hash.bmff.v3" : "c2pa.hash.data";
        Buffer assertion { std::byte { 0xa2 } };
        text(&assertion, "exclusions");
        assertion.push_back(std::byte { 0x81 });
        if (bmff) {
            assertion.push_back(std::byte { 0xa1 });
            text(&assertion, "xpath");
            text(&assertion, "/uuid");
        } else {
            assertion.push_back(std::byte { 0xa2 });
            text(&assertion, "start");
            assertion.push_back(std::byte { 0x1a });
            append_u32_be(&assertion, static_cast<uint32_t>(range.offset));
            text(&assertion, "length");
            assertion.push_back(std::byte { 0x1a });
            append_u32_be(&assertion, static_cast<uint32_t>(range.size));
        }
        digest(&assertion);
        Buffer assertions = cbor_box("cbor", label, assertion);
        append_bytes(&assertions, cbor_box("cbor", "c2pa.thumbnail.claim",
                                           Buffer { std::byte { 0xa0 } }));
        Buffer children = superbox("c2as", "c2pa.assertions", assertions);

        Buffer claim { std::byte { 0xa3 } };
        if (old_claim)
            text(&claim, "claim_generator");
        else {
            text(&claim, "claim_generator_info");
            claim.push_back(std::byte { 0xa1 });
            text(&claim, "name");
        }
        text(&claim, "test");
        text(&claim, "signature");
        text(&claim, signature_uri);
        text(&claim, old_claim ? "assertions" : "created_assertions");
        claim.push_back(std::byte { 0x81 });
        claim.push_back(std::byte { 0xa2 });
        text(&claim, "url");
        text(&claim, "self#jumbf=c2pa.assertions/" + label);
        digest(&claim);
        if (claim_output)
            *claim_output = claim;
        append_bytes(&children,
                     cbor_box("c2cl",
                              old_claim ? "c2pa.claim" : "c2pa.claim.v2",
                              claim));

        Buffer cose { std::byte { 0xd2 }, std::byte { 0x84 },
                      std::byte { 0x43 }, std::byte { 0xa1 },
                      std::byte { 0x01 }, std::byte { 0x26 },
                      std::byte { 0xa0 }, std::byte { 0xf6 },
                      std::byte { 0x58 }, std::byte { 64 } };
        cose.insert(cose.end(), 64U, std::byte { 0x55 });
        append_bytes(&children, cbor_box("c2cs", "c2pa.signature", cose));
        return superbox("c2pa", "c2pa",
                        superbox("c2ma", "urn:c2pa:test", children));
    }

    Bytes window(Bytes image, C2paByteRange range)
    {
        return image.subspan(static_cast<size_t>(range.offset),
                             static_cast<size_t>(range.size));
    }

    Buffer boxed_jxl()
    {
        Buffer image = test_fixture::jxl_with_exif();
        append_box(&image, fourcc('j', 'x', 'l', 'c'),
                   Buffer { std::byte { 0xff }, std::byte { 0x0a } });
        return image;
    }

    // Minimal primary item backed by a three-byte mdat. Put the file offset
    // either in the iloc base or in the single extent.
    Buffer bmff_target(Format format, bool base)
    {
        using test_fixture::detail::append_u16be;
        using test_fixture::detail::write_u32be;
        const bool avif = format == Format::Avif;
        Buffer brands;
        append_ascii(&brands, avif ? "avif" : "heic");
        append_u32_be(&brands, 0U);
        append_ascii(&brands, "mif1");
        Buffer image;
        append_box(&image, fourcc('f', 't', 'y', 'p'), brands);

        Buffer meta(4U);
        Buffer primary(4U);
        append_u16be(&primary, 1U);
        append_box(&meta, fourcc('p', 'i', 't', 'm'), primary);
        Buffer item;
        append_u32_be(&item, 2U << 24U);
        append_u16be(&item, 1U);
        append_u16be(&item, 0U);
        append_ascii(&item, avif ? "av01" : "hvc1");
        item.push_back(std::byte {});
        Buffer info(4U);
        append_u16be(&info, 1U);
        append_box(&info, fourcc('i', 'n', 'f', 'e'), item);
        append_box(&meta, fourcc('i', 'i', 'n', 'f'), info);
        Buffer location(4U);
        append_u16be(&location, base ? 0x0440U : 0x4400U);
        append_u16be(&location, 1U);
        append_u16be(&location, 1U);
        append_u16be(&location, 0U);
        if (base)
            append_u32_be(&location, 0U);
        append_u16be(&location, 1U);
        if (!base)
            append_u32_be(&location, 0U);
        append_u32_be(&location, 3U);
        append_box(&meta, fourcc('i', 'l', 'o', 'c'), location);
        append_box(&image, fourcc('m', 'e', 't', 'a'), meta);
        write_u32be(&image, image.size() - (base ? 10U : 8U),
                    static_cast<uint32_t>(image.size() + 8U));
        append_box(&image, fourcc('m', 'd', 'a', 't'),
                   Buffer { std::byte { 1 }, std::byte { 2 }, std::byte { 3 } });
        return image;
    }

    void exercise(Bytes original, Format format, uint32_t capacity)
    {
        SCOPED_TRACE(static_cast<int>(format));
        PreparedC2paEmbedding plan;
        auto result = reserve_c2pa_manifest(original, format, capacity, &plan);
        ASSERT_TRUE(result.ok()) << result.message;
        ASSERT_EQ(plan.manifest_bytes(), capacity);
        ASSERT_EQ(plan.format(), format);
        auto slot = plan.carrier();
        ASSERT_LE(slot.offset, plan.image().size());
        ASSERT_LE(slot.size, plan.image().size() - slot.offset);
        ASSERT_GE(slot.size, capacity);
        const bool bmff = format == Format::Heif || format == Format::Avif;
        C2paByteRange exclusion {};
        if (bmff) {
            EXPECT_EQ(plan.binding(), C2paBindingKind::BmffHash);
            EXPECT_TRUE(plan.data_hash_exclusions().empty());
            EXPECT_EQ(slot.offset, 20U);
            EXPECT_EQ(slot.size, capacity + 45U);
            Buffer expected(original.begin(), original.end());
            const size_t field = original.size()
                                 - (format == Format::Heif ? 21U : 19U);
            test_fixture::detail::write_u32be(&expected, field,
                                              static_cast<uint32_t>(
                                                  plan.image().size() - 3U));
            EXPECT_TRUE(
                std::ranges::equal(Bytes(expected).subspan(20U),
                                   plan.image().subspan(static_cast<size_t>(
                                       slot.offset + slot.size))));
        } else {
            EXPECT_EQ(plan.binding(), C2paBindingKind::DataHash);
            ASSERT_EQ(plan.data_hash_exclusions().size(), 1U);
            exclusion = plan.data_hash_exclusions().front();
            EXPECT_EQ(slot.offset, exclusion.offset);
            EXPECT_EQ(slot.size,
                      exclusion.size
                          + (format == Format::Webp ? (capacity & 1U) : 0U));
            if (format == Format::Jpeg) {
                EXPECT_EQ(slot.offset, 2U);
                EXPECT_EQ(slot.size,
                          capacity + 12U + (capacity > 65517U ? 20U : 0U));
            }
            if (format == Format::Png) {
                EXPECT_EQ(slot.offset, 33U);
                EXPECT_EQ(slot.size, capacity + 12U);
            }
            if (format == Format::Webp) {
                EXPECT_EQ(slot.offset, original.size());
                EXPECT_EQ(slot.size, capacity + 8U + (capacity & 1U));
            }
            if (format == Format::Tiff || format == Format::Dng
                || format == Format::Jxl) {
                EXPECT_EQ(slot.size, capacity);
            }
        }

        const auto placeholder = window(plan.image(), slot);
        PreparedC2paEmbedding repeat;
        result = reserve_c2pa_manifest(original, format, placeholder, &repeat);
        ASSERT_TRUE(result.ok()) << result.message;
        EXPECT_TRUE(std::ranges::equal(plan.image(), repeat.image()));
        EXPECT_FALSE(
            reserve_c2pa_manifest(plan.image(), format, capacity, &repeat).ok());
        EXPECT_TRUE(std::ranges::equal(plan.image(), repeat.image()));

        Buffer output;
        const auto logical = manifest(exclusion, bmff);
        result             = embed_c2pa_manifest(plan, logical, &output);
        ASSERT_TRUE(result.ok()) << result.message;
        ASSERT_EQ(output.size(), plan.image().size());
        EXPECT_FALSE(std::ranges::equal(placeholder, window(output, slot)));
        const auto end = static_cast<size_t>(slot.offset + slot.size);
        EXPECT_TRUE(std::ranges::equal(
            plan.image().first(static_cast<size_t>(slot.offset)),
            Bytes(output).first(static_cast<size_t>(slot.offset))));
        EXPECT_TRUE(std::ranges::equal(plan.image().subspan(end),
                                       Bytes(output).subspan(end)));
        EXPECT_EQ(
            reserve_c2pa_manifest(output, format, capacity, &repeat).status,
            TransferStatus::Unsupported);
        Buffer wrapped = output;
        result = embed_c2pa_manifest(repeat, window(wrapped, slot), &wrapped);
        ASSERT_TRUE(result.ok()) << result.message;
        EXPECT_EQ(wrapped, output);
    }

    TEST(C2paEmbedding, UsesExactCarrierRangesAndPreservesSurroundingBytes)
    {
        const auto jpeg = make_jpeg_fixture();
        exercise(jpeg.bytes, Format::Jpeg, 4096U);
        exercise(jpeg.bytes, Format::Jpeg, 70001U);
        exercise(make_png_fixture(), Format::Png, 4096U);
        exercise(make_webp_fixture(), Format::Webp, 4097U);
        exercise(make_webp_fixture(), Format::Webp, 4096U);
        exercise(boxed_jxl(), Format::Jxl, 4096U);
        for (bool big : { false, true }) {
            for (bool be : { false, true }) {
                exercise(make_tiff_fixture({ big, be, false }), Format::Tiff,
                         4096U);
                exercise(make_tiff_fixture({ big, be, true }), Format::Dng,
                         4096U);
            }
        }
        exercise(bmff_target(Format::Heif, true), Format::Heif, 4096U);
        exercise(bmff_target(Format::Avif, false), Format::Avif, 4096U);
    }

    TEST(C2paEmbedding, AcceptsV1AndV2ClaimsWithExactAndShortPadding)
    {
        const auto png = make_png_fixture();
        for (bool old_claim : { false, true }) {
            const auto signature
                = "self#jumbf=/c2pa/urn:c2pa:test/c2pa.signature";
            const auto size = manifest({}, false, signature, old_claim).size();
            for (uint64_t pad : { 0U, 1U, 7U, 8U, 13U }) {
                PreparedC2paEmbedding plan;
                ASSERT_TRUE(
                    reserve_c2pa_manifest(png, Format::Png, size + pad, &plan)
                        .ok());
                const auto raw = manifest(plan.carrier(), false, signature,
                                          old_claim);
                Buffer output;
                const auto embedded = embed_c2pa_manifest(plan, raw, &output);
                ASSERT_TRUE(embedded.ok()) << embedded.message;
                const auto chunk  = window(output, plan.carrier());
                const Bytes inner = chunk.subspan(8U, plan.manifest_bytes());
                EXPECT_TRUE(std::ranges::equal(inner.subspan(4U, size - 4U),
                                               Bytes(raw).subspan(4U)));
                if (pad < 8U) {
                    EXPECT_TRUE(std::ranges::all_of(
                        inner.last(static_cast<size_t>(pad)),
                        [](std::byte b) { return b == std::byte {}; }));
                } else {
                    EXPECT_EQ(std::memcmp(inner.data() + size + 4U, "skip", 4U),
                              0);
                }
            }
        }
    }

    TEST(C2paEmbedding,
         ComparesBuilderBytesWithTheClaimAndNotAnEarlierAssertion)
    {
        PreparedTransferBundle bundle;
        bundle.target_format             = Format::Jpeg;
        auto& rewrite                    = bundle.c2pa_rewrite;
        rewrite.target_format            = Format::Jpeg;
        rewrite.target_carrier_available = true;
        rewrite.state       = TransferC2paRewriteState::SigningMaterialRequired;
        rewrite.source_kind = TransferC2paSourceKind::NotPresent;
        rewrite.requires_content_binding  = true;
        rewrite.requires_manifest_builder = true;

        PreparedTransferC2paSignRequest request;
        request.target_format             = bundle.target_format;
        request.rewrite_state             = rewrite.state;
        request.source_kind               = rewrite.source_kind;
        request.requires_content_binding  = true;
        request.requires_manifest_builder = true;
        request.status                    = TransferStatus::Ok;
        request.carrier_route             = "jpeg:app11-c2pa";
        request.manifest_label            = "c2pa";
        PreparedTransferC2paSignerInput input;
        input.signed_c2pa_logical_payload
            = manifest({ 20U, 4096U }, false, "self#jumbf=c2pa.signature",
                       false, &input.manifest_builder_output);
        auto result = validate_prepared_c2pa_sign_result(bundle, request,
                                                         input);
        ASSERT_EQ(result.status, TransferStatus::Ok) << result.message;
        EXPECT_EQ(result.semantic_status, TransferC2paSemanticStatus::Ok);
        input.manifest_builder_output.back() ^= std::byte { 1 };
        result = validate_prepared_c2pa_sign_result(bundle, request, input);
        EXPECT_EQ(result.status, TransferStatus::Malformed);
        EXPECT_EQ(result.semantic_reason, "manifest_builder_output_mismatch");
    }

    TEST(C2paEmbedding,
         RejectsUnrelatedClaimsAndBadEnvelopesWithoutChangingOutput)
    {
        const auto png = make_png_fixture();
        PreparedC2paEmbedding plan;
        ASSERT_TRUE(reserve_c2pa_manifest(png, Format::Png, 4096U, &plan).ok());
        auto wrong = plan.carrier();
        ++wrong.offset;
        const auto placeholder = window(plan.image(), plan.carrier());
        Buffer bad_crc(placeholder.begin(), placeholder.end());
        bad_crc.back() ^= std::byte { 1 };
        const Buffer sentinel { std::byte { 0xaa } };
        Buffer output     = sentinel;
        const auto reject = [&](Bytes input) {
            EXPECT_FALSE(embed_c2pa_manifest(plan, input, &output).ok());
            EXPECT_EQ(output, sentinel);
        };
        reject({});
        reject(placeholder);
        reject(bad_crc);
        reject(manifest(wrong));
        reject(manifest({}, true));
        reject(manifest(plan.carrier(), false,
                        "self#jumbf=/c2pa/other/c2pa.signature"));
        auto raw = manifest(plan.carrier());
        raw.push_back(std::byte { 1 });
        reject(raw);
        raw.resize(4097U);
        EXPECT_EQ(embed_c2pa_manifest(plan, raw, &output).status,
                  TransferStatus::LimitExceeded);
        EXPECT_EQ(output, sentinel);
        EXPECT_FALSE(embed_c2pa_manifest({}, raw, &output).ok());
        EXPECT_FALSE(embed_c2pa_manifest(plan, raw, nullptr).ok());
        EXPECT_EQ(output, sentinel);
    }

    TEST(C2paEmbedding, EnforcesOutputAndLogicalLimitsTransactionally)
    {
        const auto png = make_png_fixture();
        PreparedC2paEmbedding plan;
        ASSERT_TRUE(reserve_c2pa_manifest(png, Format::Png, 4096U, &plan).ok());
        const Buffer snap(plan.image().begin(), plan.image().end());
        C2paEmbeddingLimits limits;
        limits.max_output_bytes = snap.size() - 1U;
        EXPECT_EQ(reserve_c2pa_manifest(png, Format::Png, 4096U, &plan, limits)
                      .status,
                  TransferStatus::LimitExceeded);
        limits.max_output_bytes   = snap.size();
        limits.max_manifest_bytes = 4095U;
        EXPECT_EQ(reserve_c2pa_manifest(png, Format::Png, 4096U, &plan, limits)
                      .status,
                  TransferStatus::LimitExceeded);
        EXPECT_EQ(
            reserve_c2pa_manifest(png, Format::Png, UINT64_MAX, &plan).status,
            TransferStatus::LimitExceeded);
        EXPECT_EQ(reserve_c2pa_manifest(png, Format::Png, 0U, &plan).status,
                  TransferStatus::InvalidArgument);
        EXPECT_FALSE(
            reserve_c2pa_manifest(png, Format::Png, 4096U, nullptr).ok());
        EXPECT_FALSE(
            reserve_c2pa_manifest(png, Format::Jpeg, 4096U, &plan).ok());
        EXPECT_FALSE(
            reserve_c2pa_manifest(png, Format::Psd, 4096U, &plan).ok());
        EXPECT_FALSE(reserve_c2pa_manifest(test_fixture::avif_with_exif(),
                                           Format::Avif, 4096U, &plan)
                         .ok());
        EXPECT_FALSE(reserve_c2pa_manifest(bmff_target(Format::Heif, true),
                                           Format::Avif, 4096U, &plan)
                         .ok());
        EXPECT_FALSE(
            reserve_c2pa_manifest(plan.image(), Format::Png, 4096U, &plan).ok());
        EXPECT_TRUE(std::ranges::equal(plan.image(), snap));
        limits.max_manifest_bytes = 4096U;
        const auto old            = window(plan.image(), plan.carrier());
        ASSERT_TRUE(
            reserve_c2pa_manifest(png, Format::Png, old, &plan, limits).ok());
        EXPECT_TRUE(std::ranges::equal(plan.image(), snap));
    }
}  // namespace
}  // namespace openmeta
