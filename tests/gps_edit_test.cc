// SPDX-License-Identifier: Apache-2.0

#include "openmeta/gps_edit.h"

#include "metadata_container_test_fixture.h"
#include "openmeta/exif_tiff_decode.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <limits>
#include <string_view>

namespace openmeta {
namespace {
    using Bytes = std::vector<std::byte>;

    static Bytes bytes(std::string_view text)
    {
        const auto data = std::as_bytes(std::span(text));
        return { data.begin(), data.end() };
    }

    static GpsPositionEdit position()
    {
        GpsPositionEdit edit;
        edit.position                   = GpsEditAction::Set;
        edit.latitude_deg               = 38.7177288896667;
        edit.longitude_deg              = -9.1242616291111;
        edit.second_decimals            = 7U;
        edit.altitude                   = GpsEditAction::Set;
        edit.altitude_above_sea_level_m = 33.05;
        edit.altitude_decimals          = 2U;
        return edit;
    }

    static Bytes jpeg_app1(std::span<const std::byte> contents, bool exif)
    {
        Bytes payload
            = exif ? bytes(std::string_view("Exif\0\0", 6U))
                   : bytes(std::string_view("http://ns.adobe.com/xap/1.0/\0",
                                            29U));
        container_test::append_bytes(&payload, contents);
        Bytes frame = bytes("\xFF\xE1");
        container_test::append_tiff_uint(&frame, 2U, payload.size() + 2U, true);
        container_test::append_bytes(&frame, payload);
        return frame;
    }

    static Bytes jpeg_with(std::span<const std::byte> metadata)
    {
        auto input = container_test::make_jpeg_fixture().bytes;
        input.insert(input.begin() + 2, metadata.begin(), metadata.end());
        return input;
    }

    static std::string_view text(const Bytes& data)
    {
        return { reinterpret_cast<const char*>(data.data()), data.size() };
    }

    static void expect_failure(const Bytes& input, const GpsPositionEdit& edit,
                               GpsEditStatus expected)
    {
        const auto sentinel = bytes("untouched");
        Bytes output        = sentinel;
        auto result         = edit_gps_position(input, edit, &output);
        EXPECT_EQ(result.status, expected) << result.message;
        EXPECT_FALSE(result.changed);
        EXPECT_EQ(result.output_size, 0U);
        EXPECT_EQ(sentinel, output);
    }

    TEST(GpsEdit, PreservesFramesAndBothTiffByteOrdersAcrossAFullLifecycle)
    {
        using namespace container_test;
        for (const auto& input :
             { make_jpeg_fixture().bytes, make_png_fixture(),
               make_tiff_fixture({}), make_tiff_fixture({ false, true }),
               make_tiff_fixture({ true, false }),
               make_tiff_fixture({ true, true }) }) {
            SCOPED_TRACE(input.size());
            Bytes output;
            auto result = edit_gps_position(input, position(), &output);
            ASSERT_TRUE(result.ok()) << result.message;
            EXPECT_EQ(result.native_added, 7U);
            EXPECT_TRUE(result.changed);
            EXPECT_EQ(result.output_size, output.size());
            ASSERT_GT(output.size(), input.size());
            if (input[0] == std::byte { 0xFF }
                || input[0] == std::byte { 0x89 }) {
                const size_t start = input[0] == std::byte { 0xFF } ? 2U : 33U;
                EXPECT_TRUE(
                    text(output).starts_with(text(input).substr(0U, start)));
                EXPECT_TRUE(text(output).ends_with(text(input).substr(start)));
            } else {
                const size_t start = input[2] == std::byte { 43U }
                                             || input[3] == std::byte { 43U }
                                         ? 16U
                                         : 8U;
                EXPECT_EQ(text(input).substr(start),
                          text(output).substr(start, input.size() - start));
            }
            const auto first = output;
            result           = edit_gps_position(output, position(), &output);
            ASSERT_TRUE(result.ok()) << result.message;
            EXPECT_FALSE(result.changed);
            EXPECT_EQ(result.native_unchanged, 7U);
            EXPECT_EQ(first, output);

            auto edit                       = position();
            edit.position                   = GpsEditAction::Keep;
            edit.altitude_above_sea_level_m = -33.05;
            result = edit_gps_position(output, edit, &output);
            ASSERT_TRUE(result.ok()) << result.message;
            EXPECT_EQ(result.native_updated, 1U);
            EXPECT_EQ(result.native_unchanged, 2U);
            edit          = {};
            edit.position = GpsEditAction::Remove;
            result        = edit_gps_position(output, edit, &output);
            ASSERT_TRUE(result.ok()) << result.message;
            EXPECT_EQ(result.native_removed, 4U);
            edit.position = GpsEditAction::Keep;
            edit.altitude = GpsEditAction::Remove;
            result        = edit_gps_position(output, edit, &output);
            ASSERT_TRUE(result.ok()) << result.message;
            EXPECT_EQ(result.native_removed, 3U);
            const auto removed = output;
            result             = edit_gps_position(output, edit, &output);
            ASSERT_TRUE(result.ok()) << result.message;
            EXPECT_EQ(result.native_removed, 0U);
            EXPECT_FALSE(result.changed);
            EXPECT_EQ(output, removed);
        }
    }

    // IFD0 points to ExifIFD, GPS and IFD1, with out-of-line exposure,
    // MakerNote and speed values at fixed offsets. Make and Artist are inline.
    static Bytes camera_tiff(bool big, uint8_t minor)
    {
        using namespace container_test;
        const TiffFixtureVariant variant { false, big };
        Bytes tiff = bytes(big ? "MM" : "II");
        append_tiff_uint(&tiff, 2U, 42U, big);
        append_tiff_uint(&tiff, 4U, 8U, big);
        append_tiff_uint(&tiff, 2U, 4U, big);
        append_tiff_entry(&tiff, variant, 271U, 2U, 4U, bytes("ABC"), 0U);
        append_tiff_entry(&tiff, variant, 315U, 2U, 3U, bytes("EA"), 0U);
        append_tiff_scalar_entry(&tiff, variant, 0x8769U, 4U, 62U);
        append_tiff_scalar_entry(&tiff, variant, 0x8825U, 4U, 92U);
        append_tiff_uint(&tiff, 4U, 134U, big);
        append_tiff_uint(&tiff, 2U, 2U, big);
        append_tiff_entry(&tiff, variant, 0x829AU, 5U, 1U, {}, 152U);
        append_tiff_entry(&tiff, variant, 0x927CU, 7U, 12U, {}, 160U);
        append_tiff_uint(&tiff, 4U, 0U, big);
        append_tiff_uint(&tiff, 2U, 3U, big);
        const std::array<std::byte, 4> version { std::byte { 2 },
                                                 std::byte { minor } };
        append_tiff_entry(&tiff, variant, 0U, 1U, 4U, version, 0U);
        append_tiff_entry(&tiff, variant, 12U, 2U, 2U, bytes("K"), 0U);
        append_tiff_entry(&tiff, variant, 13U, 5U, 1U, {}, 172U);
        append_tiff_uint(&tiff, 4U, 0U, big);
        append_tiff_uint(&tiff, 2U, 1U, big);
        append_tiff_scalar_entry(&tiff, variant, 256U, 4U, 100U);
        append_tiff_uint(&tiff, 4U, 0U, big);
        append_tiff_uint(&tiff, 4U, 1U, big);
        append_tiff_uint(&tiff, 4U, 125U, big);
        append_bytes(&tiff, bytes("private-note"));
        append_tiff_uint(&tiff, 4U, 57U, big);
        append_tiff_uint(&tiff, 4U, 2U, big);
        return tiff;
    }

    TEST(GpsEdit, ChecksPagesAndSubIfdsBehindAnOrdinaryPreview)
    {
        using namespace container_test;
        for (const bool big : { false, true }) {
            const TiffFixtureVariant variant { false, big };
            for (const bool subifd : { false, true }) {
                for (const uint16_t photo :
                     { uint16_t { 1 }, uint16_t { 32803 },
                       uint16_t { 34892 } }) {
                    SCOPED_TRACE(photo);
                    auto tiff = bytes(big ? "MM" : "II");
                    append_tiff_uint(&tiff, 2U, 42U, big);
                    append_tiff_uint(&tiff, 4U, 8U, big);
                    append_tiff_uint(&tiff, 2U, subifd ? 2U : 1U, big);
                    append_tiff_scalar_entry(&tiff, variant, 262U, 3U, 2U);
                    if (subifd)
                        append_tiff_scalar_entry(&tiff, variant, 0x014AU, 4U,
                                                 38U);
                    append_tiff_uint(&tiff, 4U, subifd ? 0U : 26U, big);
                    append_tiff_uint(&tiff, 2U, 1U, big);
                    append_tiff_scalar_entry(&tiff, variant, 262U, 3U, photo);
                    append_tiff_uint(&tiff, 4U, 0U, big);
                    Bytes output      = bytes("untouched");
                    const auto edited = edit_gps_position(tiff, position(),
                                                          &output);
                    if (photo == 1U) {
                        EXPECT_TRUE(edited.ok()) << edited.message;
                    } else {
                        EXPECT_EQ(edited.status, GpsEditStatus::Unsupported)
                            << edited.message;
                        EXPECT_EQ(output, bytes("untouched"));
                    }
                }
            }
        }
    }

    TEST(GpsEdit, RecognizesPrivateRawStorageWithoutRejectingAMakeAlone)
    {
        using namespace container_test;
        for (bool big : { false, true }) {
            const TiffFixtureVariant variant { false, big };
            for (bool canon : { false, true }) {
                for (bool raw : { false, true }) {
                    SCOPED_TRACE(big);
                    SCOPED_TRACE(canon);
                    SCOPED_TRACE(raw);
                    auto tiff = bytes(big ? "MM" : "II");
                    append_tiff_uint(&tiff, 2U, 42U, big);
                    append_tiff_uint(&tiff, 4U, 8U, big);
                    append_tiff_uint(&tiff, 2U, 4U, big);
                    append_tiff_entry(&tiff, variant, 258U, 3U, 3U, {}, 86U);
                    append_tiff_scalar_entry(&tiff, variant, 262U, 3U, 2U);
                    append_tiff_entry(&tiff, variant, 271U, 2U, canon ? 6U : 5U,
                                      {}, 80U);
                    append_tiff_scalar_entry(&tiff, variant, 0x8769U, 4U, 62U);
                    append_tiff_uint(&tiff, 4U, 0U, big);
                    append_tiff_uint(&tiff, 2U, 1U, big);
                    append_tiff_entry(&tiff, variant, 0x927CU, 7U, 18U, {},
                                      92U);
                    append_tiff_uint(&tiff, 4U, 0U, big);
                    ASSERT_EQ(tiff.size(), 80U);
                    append_bytes(&tiff, bytes(canon ? "Canon" : "SONY"));
                    tiff.resize(86U);
                    for (unsigned i = 0U; i < 3U; ++i)
                        append_tiff_uint(&tiff, 2U, canon ? 8U : 14U, big);
                    append_tiff_uint(&tiff, 2U, 1U, big);
                    append_tiff_scalar_entry(&tiff, variant,
                                             raw ? (canon ? 0x0081U : 3U) : 2U,
                                             4U, 110U);
                    append_tiff_uint(&tiff, 4U, 0U, big);
                    append_bytes(&tiff, bytes("image"));
                    Bytes output      = bytes("sentinel");
                    const auto edited = edit_gps_position(tiff, position(),
                                                          &output);
                    if (raw) {
                        EXPECT_EQ(edited.status, GpsEditStatus::Unsupported)
                            << edited.message;
                        EXPECT_EQ(output, bytes("sentinel"));
                    } else {
                        EXPECT_TRUE(edited.ok()) << edited.message;
                    }
                }
            }
        }
    }

    TEST(GpsEdit, UsesTargetVersionAndPreservesCameraData)
    {
        for (bool big : { false, true }) {
            for (uint8_t minor : { uint8_t { 3U }, uint8_t { 4U } }) {
                const auto tiff = camera_tiff(big, minor);
                ASSERT_EQ(tiff.size(), 180U);
                Bytes output;
                auto edited = edit_gps_position(tiff, position(), &output);
                ASSERT_TRUE(edited.ok()) << edited.message;
                EXPECT_EQ(edited.native_added, 6U);
                EXPECT_EQ(edited.native_unchanged, 1U);
                EXPECT_EQ(text(output).substr(8U, 172U), text(tiff).substr(8U));

                MetaStore store;
                std::array<ExifIfdRef, 8> ifds {};
                const auto decoded = decode_exif_tiff(output, store, ifds, {});
                ASSERT_EQ(decoded.status, ExifDecodeStatus::Ok);
                store.finalize();
                for (const auto& key :
                     { make_exif_tag_key_view("ifd0", 271U),
                       make_exif_tag_key_view("ifd0", 315U),
                       make_exif_tag_key_view("exififd", 0x829AU),
                       make_exif_tag_key_view("exififd", 0x927CU),
                       make_exif_tag_key_view("ifd1", 256U),
                       make_exif_tag_key_view("gpsifd", 12U),
                       make_exif_tag_key_view("gpsifd", 13U) }) {
                    EXPECT_EQ(store.find_all(key).size(), 1U);
                }
                const auto refs = store.find_all(
                    make_exif_tag_key_view("gpsifd", 5U));
                ASSERT_EQ(refs.size(), 1U);
                EXPECT_EQ(store.entries()[refs[0]].value.data.u64,
                          minor == 4U ? 2U : 0U);
                const auto alt = store.find_all(
                    make_exif_tag_key_view("gpsifd", 6U));
                ASSERT_EQ(alt.size(), 1U);
                const auto& value = store.entries()[alt[0]].value;
                ASSERT_EQ(value.elem_type, MetaElementType::URational);
                EXPECT_EQ(value.data.ur.numer, 661U);
                EXPECT_EQ(value.data.ur.denom, 20U);
            }
        }
    }

    static constexpr std::string_view kRdfStart
        = "<r:RDF xmlns:r='http://www.w3.org/1999/02/22-rdf-syntax-ns#'"
          " xmlns:g='http://ns.adobe.com/exif/1.0/' xmlns:p='urn:photo'>"
          "<r:Description r:about='' p:Title='A &amp; B' ";
    static constexpr std::string_view kRdfEnd = "</r:Description></r:RDF>";

    static Bytes with_xmp(std::string_view fields)
    {
        const auto packet = std::string(kRdfStart) + std::string(fields)
                            + std::string(kRdfEnd);
        return jpeg_with(jpeg_app1(bytes(packet), false));
    }

    TEST(GpsEdit, HandlesEmbeddedXmpByExplicitPolicy)
    {
        const auto input = with_xmp(
            "g:GPSLatitude='1,2N' g:GPSAltitude='4/1' g:GPSAltitudeRef='1'>"
            "<g:GPSLongitude>3,4E</g:GPSLongitude>");
        Bytes output;
        auto edit       = position();
        edit.xmp_policy = GpsXmpPolicy::PreserveExisting;
        auto result     = edit_gps_position(input, edit, &output);
        ASSERT_TRUE(result.ok()) << result.message;
        EXPECT_TRUE(text(output).ends_with(text(input).substr(2U)));
        edit.xmp_policy = GpsXmpPolicy::FailOnConflict;
#if defined(OPENMETA_HAS_EXPAT) && OPENMETA_HAS_EXPAT
        const auto preserved = output;
        result               = edit_gps_position(input, edit, &output);
        ASSERT_EQ(result.status, GpsEditStatus::XmpConflict);
        EXPECT_EQ(result.xmp_conflicts, 4U);
        EXPECT_EQ(output, preserved);
        edit.xmp_policy = GpsXmpPolicy::SyncExisting;
        result          = edit_gps_position(preserved, edit, &output);
        ASSERT_TRUE(result.ok()) << result.message;
        EXPECT_EQ(result.xmp_updated, 4U);
        EXPECT_EQ(result.native_unchanged, 7U);
        EXPECT_NE(text(output).find(kRdfStart), std::string_view::npos);
        EXPECT_NE(text(output).find("g:GPSAltitude='661/20'"),
                  std::string_view::npos);
        EXPECT_NE(text(output).find("g:GPSAltitudeRef='0'"),
                  std::string_view::npos);
        const auto synced = output;
        result            = edit_gps_position(output, position(), &output);
        ASSERT_TRUE(result.ok()) << result.message;
        EXPECT_FALSE(result.changed);
        EXPECT_EQ(result.xmp_unchanged, 4U);
        EXPECT_EQ(output, synced);

        edit.position = GpsEditAction::Remove;
        edit.altitude = GpsEditAction::Remove;
        result        = edit_gps_position(output, edit, &output);
        ASSERT_TRUE(result.ok()) << result.message;
        EXPECT_EQ(result.xmp_removed, 4U);
        EXPECT_EQ(text(output).find("g:GPS"), std::string_view::npos);
        EXPECT_NE(text(output).find("p:Title='A &amp; B'"),
                  std::string_view::npos);

        expect_failure(with_xmp("g:GPSAltitude='1/1'>"), position(),
                       GpsEditStatus::XmpConflict);
        expect_failure(
            with_xmp("g:GPSLatitude='1,2N'><g:GPSLatitude>1,2N</g:GPSLatitude>"),
            position(), GpsEditStatus::Unsupported);
        expect_failure(with_xmp("><g:GPSLatitude><p:struct/></g:GPSLatitude>"),
                       position(), GpsEditStatus::Unsupported);
        expect_failure(jpeg_with(jpeg_app1(bytes("<!DOCTYPE r><r/>"), false)),
                       position(), GpsEditStatus::Malformed);
        edit               = position();
        edit.latitude_deg  = 1.5;
        edit.longitude_deg = -2.25;
        const auto partial = with_xmp("g:GPSLatitude='1,30.000N'>");
        expect_failure(partial, edit, GpsEditStatus::XmpConflict);
        edit.xmp_policy = GpsXmpPolicy::SyncExisting;
        expect_failure(partial, edit, GpsEditStatus::XmpConflict);
        edit.xmp_policy       = GpsXmpPolicy::FailOnConflict;
        const auto equivalent = with_xmp(
            "g:GPSLatitude='1,30.000N'><g:GPSLongitude>2&#44;15,0W</g:GPSLongitude>");
        result = edit_gps_position(equivalent, edit, &output);
        ASSERT_TRUE(result.ok()) << result.message;
        EXPECT_EQ(result.xmp_unchanged, 2U);
        EXPECT_NE(text(output).find("2&#44;15,0W"), std::string_view::npos);
#else
        expect_failure(input, edit, GpsEditStatus::Unsupported);
#endif
    }

#if defined(OPENMETA_HAS_EXPAT) && OPENMETA_HAS_EXPAT
    TEST(GpsEdit, RefusesToRelocateOpaqueNotesWhenAnEarlierPacketGrows)
    {
        using namespace container_test;
        const auto xml = std::string(kRdfStart)
                         + "g:GPSLatitude='1,2N' g:GPSLongitude='3,4W'>"
                         + std::string(kRdfEnd);
        auto payload = bytes("XML:com.adobe.xmp");
        payload.resize(payload.size() + 5U);
        append_bytes(&payload, bytes(xml));
        Bytes metadata;
        append_png_chunk(&metadata, fourcc('i', 'T', 'X', 't'), payload);
        append_png_chunk(&metadata, fourcc('e', 'X', 'I', 'f'),
                         camera_tiff(false, 4U));
        auto png = make_png_fixture();
        png.insert(png.begin() + 33, metadata.begin(), metadata.end());
        auto edit       = position();
        edit.xmp_policy = GpsXmpPolicy::SyncExisting;
        expect_failure(png, edit, GpsEditStatus::Unsupported);
        edit.xmp_policy = GpsXmpPolicy::PreserveExisting;
        Bytes output;
        const auto result = edit_gps_position(png, edit, &output);
        ASSERT_TRUE(result.ok()) << result.message;
        EXPECT_EQ(text(output).find("private-note"),
                  text(png).find("private-note"));
    }
#endif

    TEST(GpsEdit, ClearsDisplacedCoordinatesButKeepsSharedValuesAndPixels)
    {
        using namespace container_test;
        for (const bool shared : { false, true }) {
            SCOPED_TRACE(shared);
            Bytes tiff = bytes("II");
            append_tiff_uint(&tiff, 2, 42, false);
            append_tiff_uint(&tiff, 4, 8, false);
            append_tiff_uint(&tiff, 2, 4, false);
            append_tiff_scalar_entry(&tiff, {}, 0x0111, 4,
                                     shared ? 128U : 176U);
            append_tiff_scalar_entry(&tiff, {}, 0x0117, 4, 4U);
            append_tiff_entry(&tiff, {}, 0x013B, 2, 8, {},
                              shared ? 136U : 180U);
            append_tiff_scalar_entry(&tiff, {}, 0x8825, 4, 62U);
            append_tiff_uint(&tiff, 4, 0, false);
            ASSERT_EQ(tiff.size(), 62U);
            append_tiff_uint(&tiff, 2, 5, false);
            append_tiff_entry(&tiff, {}, 0, 1, 4, bytes("\x02\x03"), 0);
            append_tiff_entry(&tiff, {}, 1, 2, 2, bytes("N"), 0);
            append_tiff_entry(&tiff, {}, 2, 5, 3, {}, 128U);
            append_tiff_entry(&tiff, {}, 3, 2, 2, bytes("E"), 0);
            append_tiff_entry(&tiff, {}, 4, 5, 3, {}, 152U);
            append_tiff_uint(&tiff, 4, 0, false);
            ASSERT_EQ(tiff.size(), 128U);
            for (uint32_t value : { 38U, 42U, 5U, 9U, 7U, 27U }) {
                append_tiff_uint(&tiff, 4, value, false);
                append_tiff_uint(&tiff, 4, 1, false);
            }
            append_bytes(&tiff, bytes("dataExample"));
            tiff.push_back(std::byte { 0 });
            GpsPositionEdit edit;
            edit.position = GpsEditAction::Remove;
            Bytes output;
            const auto result = edit_gps_position(tiff, edit, &output);
            ASSERT_TRUE(result.ok()) << result.message;
            // The version field goes away with the last position fields.
            EXPECT_EQ(result.native_removed, 5U);
            ASSERT_GE(output.size(), tiff.size());
            EXPECT_EQ(output[84], std::byte { 0 });   // Old inline N
            EXPECT_EQ(output[108], std::byte { 0 });  // Old inline E
            for (size_t i = 128U; i < 176U; ++i) {
                const bool retained = shared
                                      && (i < 132U || (i >= 136U && i < 144U));
                EXPECT_EQ(output[i], retained ? tiff[i] : std::byte { 0 }) << i;
            }
            EXPECT_EQ(text(tiff).substr(176U), text(output).substr(176U, 12U));
        }
    }

    TEST(GpsEdit, RefusesOversizedDirectoryBeforePublishing)
    {
        using namespace container_test;
        Bytes tiff = bytes("II");
        append_tiff_uint(&tiff, 2, 42, false);
        append_tiff_uint(&tiff, 4, 8, false);
        append_tiff_uint(&tiff, 2, 4097U, false);
        tiff.resize(10U + 4097U * 12U + 4U);
        expect_failure(tiff, position(), GpsEditStatus::LimitExceeded);
    }

    TEST(GpsEdit, RejectsAmbiguousOrUnsafeTargetsWithoutPublishing)
    {
        using namespace container_test;
        auto tiff      = camera_tiff(false, 4U);
        auto frame     = jpeg_app1(tiff, true);
        auto duplicate = frame;
        append_bytes(&duplicate, frame);
        expect_failure(jpeg_with(duplicate), position(),
                       GpsEditStatus::Malformed);
        auto extra = jpeg_with(frame);
        extra.insert(extra.end() - 2, frame.begin(), frame.end());
        expect_failure(extra, position(), GpsEditStatus::Malformed);
        const auto truncated = bytes(std::string_view("\xFF\xE1\0\x08"
                                                      "Exif\0\0",
                                                      10U));
        expect_failure(jpeg_with(truncated), position(),
                       GpsEditStatus::Malformed);
        extra = jpeg_with(frame);
        extra.pop_back();
        expect_failure(extra, position(), GpsEditStatus::Malformed);
        expect_failure(make_tiff_fixture({ false, false, true }), position(),
                       GpsEditStatus::Unsupported);
        expect_failure(camera_tiff(false, 5U), position(),
                       GpsEditStatus::Unsupported);
        auto axes     = position();
        axes.altitude = GpsEditAction::Keep;
        expect_failure(camera_tiff(false, 5U), axes,
                       GpsEditStatus::Unsupported);
        axes.position = GpsEditAction::Remove;
        expect_failure(camera_tiff(false, 5U), axes,
                       GpsEditStatus::Unsupported);
        auto cr2 = bytes(std::string_view("II*\0\x10\0\0\0CR\x02\0", 12U));
        cr2.resize(22U);  // Extended header followed by an empty TIFF IFD.
        expect_failure(cr2, position(), GpsEditStatus::Unsupported);
        tiff[106U] = std::byte { 0 };  // second GPSVersionID
        expect_failure(tiff, position(), GpsEditStatus::Malformed);
        tiff      = camera_tiff(false, 4U);
        tiff[96U] = std::byte { 2 };  // GPSVersionID requires BYTE
        expect_failure(tiff, position(), GpsEditStatus::Malformed);
        tiff = camera_tiff(false, 4U);
        tiff.resize(65527U);
        expect_failure(jpeg_with(jpeg_app1(tiff, true)), position(),
                       GpsEditStatus::LimitExceeded);

        auto png = make_png_fixture();
        png[29U] ^= std::byte { 1U };
        expect_failure(png, position(), GpsEditStatus::Malformed);
        Bytes metadata;
        append_png_chunk(&metadata, fourcc('e', 'X', 'I', 'f'),
                         camera_tiff(false, 4U));
        png = make_png_fixture();
        png.insert(png.begin() + 33, metadata.begin(), metadata.end());
        png.insert(png.begin() + 33, metadata.begin(), metadata.end());
        expect_failure(png, position(), GpsEditStatus::Malformed);
        expect_failure(make_webp_fixture(), position(),
                       GpsEditStatus::Unsupported);
    }

    TEST(GpsEdit, ValidatesValuesAndBudgetsBeforePublishing)
    {
        const auto jpeg = container_test::make_jpeg_fixture().bytes;
        EXPECT_EQ(edit_gps_position(jpeg, position(), nullptr).status,
                  GpsEditStatus::InvalidArgument);
        expect_failure(jpeg, {}, GpsEditStatus::InvalidArgument);
        auto edit           = position();
        edit.max_file_bytes = jpeg.size() - 1U;
        expect_failure(jpeg, edit, GpsEditStatus::LimitExceeded);
        edit                  = position();
        edit.max_output_bytes = jpeg.size();
        expect_failure(jpeg, edit, GpsEditStatus::LimitExceeded);
        edit                 = position();
        edit.second_decimals = UINT32_MAX;
        expect_failure(jpeg, edit, GpsEditStatus::InvalidArgument);
        edit = position();
        edit.altitude_above_sea_level_m
            = std::numeric_limits<double>::infinity();
        expect_failure(jpeg, edit, GpsEditStatus::InvalidArgument);
        edit               = position();
        edit.longitude_deg = -180.0001;
        expect_failure(jpeg, edit, GpsEditStatus::InvalidArgument);
        edit            = position();
        edit.xmp_policy = static_cast<GpsXmpPolicy>(255U);
        expect_failure(jpeg, edit, GpsEditStatus::InvalidArgument);
    }

}  // namespace
}  // namespace openmeta
