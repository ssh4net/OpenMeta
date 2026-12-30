// SPDX-License-Identifier: Apache-2.0

#include "openmeta/exr_adapter.h"
#include "../src/openmeta/exr_capture_transfer_internal.h"

#include "../src/openmeta/exr_projection_internal.h"
#include "openmeta/meta_key.h"
#include "openmeta/meta_value.h"
#include "openmeta/metadata_authoring.h"
#include "openmeta/metadata_transfer.h"

#include <gtest/gtest.h>

#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#    if !defined(WIN32_LEAN_AND_MEAN)
#        define WIN32_LEAN_AND_MEAN
#    endif
#    if !defined(NOMINMAX)
#        define NOMINMAX
#    endif
#    include <windows.h>
#else
#    include <unistd.h>
#endif

namespace openmeta {
namespace {

    static const ExrAdapterAttribute* find_attr(const ExrAdapterBatch& batch,
                                                uint32_t part_index,
                                                std::string_view name) noexcept
    {
        for (size_t i = 0; i < batch.attributes.size(); ++i) {
            if (batch.attributes[i].part_index == part_index
                && batch.attributes[i].name == name) {
                return &batch.attributes[i];
            }
        }
        return nullptr;
    }

    static uint32_t read_u32le(std::span<const std::byte> bytes) noexcept
    {
        if (bytes.size() < 4U) {
            return 0U;
        }
        uint32_t v = 0U;
        v |= static_cast<uint32_t>(bytes[0]) & 0xFFU;
        v |= (static_cast<uint32_t>(bytes[1]) & 0xFFU) << 8;
        v |= (static_cast<uint32_t>(bytes[2]) & 0xFFU) << 16;
        v |= (static_cast<uint32_t>(bytes[3]) & 0xFFU) << 24;
        return v;
    }

    static void append_test_u64le(std::vector<std::byte>* out, uint64_t value)
    {
        for (size_t i = 0U; i < 8U; ++i) {
            out->push_back(std::byte {
                static_cast<uint8_t>((value >> (i * 8U)) & 0xFFU) });
        }
    }

    static void append_test_blob(std::vector<std::byte>* out,
                                 std::span<const std::byte> bytes)
    {
        append_test_u64le(out, bytes.size());
        out->insert(out->end(), bytes.begin(), bytes.end());
    }

    static void append_test_text(std::vector<std::byte>* out,
                                 std::string_view value)
    {
        append_test_blob(out,
                         std::span<const std::byte>(
                             reinterpret_cast<const std::byte*>(value.data()),
                             value.size()));
    }

    static PreparedTransferBlock
    make_test_exr_string_block(std::string_view name, std::string_view value)
    {
        PreparedTransferBlock block;
        block.kind  = TransferBlockKind::ExrAttribute;
        block.route = "exr:attribute-string";
        append_test_text(&block.payload, name);
        append_test_text(&block.payload, value);
        return block;
    }

    static PreparedTransferBlock
    make_test_exr_typed_block(uint32_t part_index, std::string_view name,
                              std::string_view type_name,
                              std::span<const std::byte> value)
    {
        PreparedTransferBlock block;
        block.kind  = TransferBlockKind::ExrAttribute;
        block.route = "exr:attribute-typed";
        append_test_u64le(&block.payload, part_index);
        append_test_text(&block.payload, type_name);
        append_test_text(&block.payload, name);
        append_test_blob(&block.payload, value);
        return block;
    }

    static std::vector<std::byte>
    make_test_jpeg_with_exif_make(std::string_view make)
    {
        std::vector<std::byte> out;
        out.reserve(64U + make.size());
        out.push_back(std::byte { 0xFF });
        out.push_back(std::byte { 0xD8 });

        std::vector<std::byte> tiff;
        tiff.reserve(32U + make.size());
        tiff.push_back(std::byte { 'I' });
        tiff.push_back(std::byte { 'I' });
        tiff.push_back(std::byte { 0x2A });
        tiff.push_back(std::byte { 0x00 });
        tiff.push_back(std::byte { 0x08 });
        tiff.push_back(std::byte { 0x00 });
        tiff.push_back(std::byte { 0x00 });
        tiff.push_back(std::byte { 0x00 });
        tiff.push_back(std::byte { 0x01 });
        tiff.push_back(std::byte { 0x00 });
        tiff.push_back(std::byte { 0x0F });
        tiff.push_back(std::byte { 0x01 });
        tiff.push_back(std::byte { 0x02 });
        tiff.push_back(std::byte { 0x00 });
        const uint32_t count = static_cast<uint32_t>(make.size() + 1U);
        tiff.push_back(std::byte { static_cast<uint8_t>(count & 0xFFU) });
        tiff.push_back(
            std::byte { static_cast<uint8_t>((count >> 8) & 0xFFU) });
        tiff.push_back(std::byte { 0x00 });
        tiff.push_back(std::byte { 0x00 });
        tiff.push_back(std::byte { 0x1A });
        tiff.push_back(std::byte { 0x00 });
        tiff.push_back(std::byte { 0x00 });
        tiff.push_back(std::byte { 0x00 });
        tiff.push_back(std::byte { 0x00 });
        tiff.push_back(std::byte { 0x00 });
        tiff.push_back(std::byte { 0x00 });
        tiff.push_back(std::byte { 0x00 });
        for (size_t i = 0; i < make.size(); ++i) {
            tiff.push_back(std::byte { static_cast<uint8_t>(make[i]) });
        }
        tiff.push_back(std::byte { 0x00 });

        const size_t app1_size  = 6U + tiff.size();
        const uint16_t app1_len = static_cast<uint16_t>(app1_size + 2U);
        out.push_back(std::byte { 0xFF });
        out.push_back(std::byte { 0xE1 });
        out.push_back(
            std::byte { static_cast<uint8_t>((app1_len >> 8) & 0xFFU) });
        out.push_back(std::byte { static_cast<uint8_t>(app1_len & 0xFFU) });
        out.push_back(std::byte { 'E' });
        out.push_back(std::byte { 'x' });
        out.push_back(std::byte { 'i' });
        out.push_back(std::byte { 'f' });
        out.push_back(std::byte { 0x00 });
        out.push_back(std::byte { 0x00 });
        out.insert(out.end(), tiff.begin(), tiff.end());
        out.push_back(std::byte { 0xFF });
        out.push_back(std::byte { 0xD9 });
        return out;
    }

    static std::string write_temp_bytes(std::span<const std::byte> bytes)
    {
#if defined(_WIN32)
        std::array<char, MAX_PATH + 1U> temp_dir {};
        const DWORD temp_dir_length
            = GetTempPathA(static_cast<DWORD>(temp_dir.size()),
                           temp_dir.data());
        EXPECT_GT(temp_dir_length, 0U);
        EXPECT_LT(temp_dir_length, temp_dir.size());
        if (temp_dir_length == 0U || temp_dir_length >= temp_dir.size()) {
            return std::string();
        }

        std::array<char, MAX_PATH + 1U> path {};
        const UINT created = GetTempFileNameA(temp_dir.data(), "oma", 0U,
                                              path.data());
        EXPECT_NE(created, 0U);
        if (created == 0U) {
            return std::string();
        }

        FILE* f                  = nullptr;
        const errno_t open_error = ::fopen_s(&f, path.data(), "wb");
        EXPECT_EQ(open_error, 0);
        EXPECT_NE(f, nullptr);
        if (open_error != 0 || !f) {
            (void)DeleteFileA(path.data());
            return std::string();
        }
#else
        char path_template[] = "/tmp/openmeta_exr_adapter_XXXXXX";
        const int fd         = ::mkstemp(path_template);
        EXPECT_NE(fd, -1);
        if (fd == -1) {
            return std::string();
        }
        FILE* f = ::fdopen(fd, "wb");
        EXPECT_NE(f, nullptr);
        if (!f) {
            ::close(fd);
            return std::string();
        }
#endif
        const size_t written = std::fwrite(bytes.data(), 1U, bytes.size(), f);
        EXPECT_EQ(written, bytes.size());
        std::fclose(f);
#if defined(_WIN32)
        return std::string(path.data());
#else
        return std::string(path_template);
#endif
    }

    struct ReplayState final {
        std::vector<std::string> events;
        uint32_t fail_part = std::numeric_limits<uint32_t>::max();
    };

    static ExrAdapterStatus replay_begin_part(void* user, uint32_t part_index,
                                              uint32_t attribute_count) noexcept
    {
        if (!user) {
            return ExrAdapterStatus::InvalidArgument;
        }
        ReplayState* state = static_cast<ReplayState*>(user);
        state->events.push_back("begin:" + std::to_string(part_index) + ":"
                                + std::to_string(attribute_count));
        return ExrAdapterStatus::Ok;
    }

    static ExrAdapterStatus
    replay_emit_attribute(void* user, uint32_t part_index,
                          const ExrAdapterAttribute* attribute) noexcept
    {
        if (!user || !attribute) {
            return ExrAdapterStatus::InvalidArgument;
        }
        ReplayState* state = static_cast<ReplayState*>(user);
        if (state->fail_part == part_index) {
            return ExrAdapterStatus::Unsupported;
        }
        state->events.push_back("attr:" + std::to_string(part_index) + ":"
                                + attribute->name);
        return ExrAdapterStatus::Ok;
    }

    static ExrAdapterStatus replay_end_part(void* user,
                                            uint32_t part_index) noexcept
    {
        if (!user) {
            return ExrAdapterStatus::InvalidArgument;
        }
        ReplayState* state = static_cast<ReplayState*>(user);
        state->events.push_back("end:" + std::to_string(part_index));
        return ExrAdapterStatus::Ok;
    }

    static void add_exr_float_attribute(MetaStore* store, BlockId block,
                                        uint32_t part_index,
                                        std::string_view name, float value,
                                        uint32_t order)
    {
        ASSERT_NE(store, nullptr);
        Entry entry;
        entry.key = make_exr_attribute_key(store->arena(), part_index, name);
        entry.value = make_f32_bits(std::bit_cast<uint32_t>(value));
        entry.origin.block = block;
        entry.origin.order_in_block = order;
        entry.origin.wire_type.family = WireFamily::Other;
        entry.origin.wire_type.code = 9U;
        EXPECT_NE(store->add_entry(entry), kInvalidEntryId);
    }

    static EntryId add_exr_text_attribute(MetaStore* store, BlockId block,
                                          uint32_t part_index,
                                          std::string_view name,
                                          std::string_view value,
                                          uint32_t order)
    {
        if (!store) {
            ADD_FAILURE() << "store is null";
            return kInvalidEntryId;
        }
        Entry entry;
        entry.key = make_exr_attribute_key(store->arena(), part_index, name);
        entry.value = make_text(store->arena(), value, TextEncoding::Utf8);
        entry.origin.block = block;
        entry.origin.order_in_block = order;
        entry.origin.wire_type.family = WireFamily::Other;
        entry.origin.wire_type.code = 20U;
        const EntryId id              = store->add_entry(entry);
        EXPECT_NE(id, kInvalidEntryId);
        return id;
    }

    static EntryId add_exif_u16(MetaStore* store, BlockId block,
                                std::string_view ifd, uint16_t tag,
                                uint16_t value, uint32_t order)
    {
        Entry entry;
        entry.key          = make_exif_tag_key(store->arena(), ifd, tag);
        entry.value        = make_u16(value);
        entry.origin.block = block;
        entry.origin.order_in_block   = order;
        entry.origin.wire_type.family = WireFamily::Tiff;
        entry.origin.wire_type.code   = 3U;
        entry.origin.wire_count       = 1U;
        return store->add_entry(entry);
    }

    static EntryId add_exif_u32(MetaStore* store, BlockId block,
                                std::string_view ifd, uint16_t tag,
                                uint32_t value, uint32_t order)
    {
        Entry entry;
        entry.key          = make_exif_tag_key(store->arena(), ifd, tag);
        entry.value        = make_u32(value);
        entry.origin.block = block;
        entry.origin.order_in_block   = order;
        entry.origin.wire_type.family = WireFamily::Tiff;
        entry.origin.wire_type.code   = 4U;
        entry.origin.wire_count       = 1U;
        return store->add_entry(entry);
    }

    static EntryId add_exif_urational(MetaStore* store, BlockId block,
                                      std::string_view ifd, uint16_t tag,
                                      uint32_t numer, uint32_t denom,
                                      uint32_t order)
    {
        Entry entry;
        entry.key          = make_exif_tag_key(store->arena(), ifd, tag);
        entry.value        = make_urational(numer, denom);
        entry.origin.block = block;
        entry.origin.order_in_block   = order;
        entry.origin.wire_type.family = WireFamily::Tiff;
        entry.origin.wire_type.code   = 5U;
        entry.origin.wire_count       = 1U;
        return store->add_entry(entry);
    }

    static EntryId add_exif_text(MetaStore* store, BlockId block,
                                 std::string_view ifd, uint16_t tag,
                                 std::string_view value, uint32_t order)
    {
        Entry entry;
        entry.key   = make_exif_tag_key(store->arena(), ifd, tag);
        entry.value = make_text(store->arena(), value, TextEncoding::Ascii);
        entry.origin.block            = block;
        entry.origin.order_in_block   = order;
        entry.origin.wire_type.family = WireFamily::Tiff;
        entry.origin.wire_type.code   = 2U;
        entry.origin.wire_count = static_cast<uint32_t>(value.size() + 1U);
        return store->add_entry(entry);
    }

    static EntryId add_exr_i32_attribute(MetaStore* store, BlockId block,
                                         uint32_t part_index,
                                         std::string_view name, int32_t value,
                                         uint32_t order)
    {
        Entry entry;
        entry.key   = make_exr_attribute_key(store->arena(), part_index, name);
        entry.value = make_i32(value);
        entry.origin.block            = block;
        entry.origin.order_in_block   = order;
        entry.origin.wire_type.family = WireFamily::Other;
        entry.origin.wire_type.code   = 11U;
        return store->add_entry(entry);
    }

    static const Entry* find_exif_tag(const MetaStore& store, uint16_t tag)
    {
        for (const Entry& entry : store.entries()) {
            if (entry.key.kind != MetaKeyKind::ExifTag
                || entry.key.data.exif_tag.tag != tag) {
                continue;
            }
            const std::span<const std::byte> ifd
                = store.arena().span(entry.key.data.exif_tag.ifd);
            if (std::string_view(reinterpret_cast<const char*>(ifd.data()),
                                 ifd.size())
                == "exififd") {
                return &entry;
            }
        }
        return nullptr;
    }

    static const Entry* find_exif_tag_in_ifd(const MetaStore& store,
                                             std::string_view ifd_name,
                                             uint16_t tag)
    {
        for (const Entry& entry : store.entries()) {
            if (entry.key.kind != MetaKeyKind::ExifTag
                || entry.key.data.exif_tag.tag != tag) {
                continue;
            }
            const std::span<const std::byte> ifd = store.arena().span(
                entry.key.data.exif_tag.ifd);
            if (std::string_view(reinterpret_cast<const char*>(ifd.data()),
                                 ifd.size())
                == ifd_name) {
                return &entry;
            }
        }
        return nullptr;
    }

    static const Entry* find_xmp_property(const MetaStore& store,
                                          std::string_view name_space,
                                          std::string_view path)
    {
        for (const Entry& entry : store.entries()) {
            if (entry.key.kind != MetaKeyKind::XmpProperty) {
                continue;
            }
            const std::span<const std::byte> schema = store.arena().span(
                entry.key.data.xmp_property.schema_ns);
            const std::span<const std::byte> property_path = store.arena().span(
                entry.key.data.xmp_property.property_path);
            if (std::string_view(reinterpret_cast<const char*>(schema.data()),
                                 schema.size())
                    == name_space
                && std::string_view(reinterpret_cast<const char*>(
                                        property_path.data()),
                                    property_path.size())
                       == path) {
                return &entry;
            }
        }
        return nullptr;
    }

}  // namespace


TEST(ExrCaptureTransfer, RequiresSeparateScratchStorage)
{
    MetaStore source;
    const BlockId block = source.add_block(BlockInfo {});
    add_exr_text_attribute(&source, block, 0U, "comments", "Document", 0U);
    add_exr_text_attribute(&source, block, 0U, "owner", "Archive", 1U);
    EXPECT_FALSE(append_exr_capture_metadata(source, 0U, &source).append_ok);
    EXPECT_EQ(source.entries().size(), 2U);
}

TEST(ExrCaptureTransfer, ProjectsSelectedPartAndPreservesExistingExif)
{
    MetaStore source;
    const BlockId source_block = source.add_block(BlockInfo {});
    add_exr_float_attribute(&source, source_block, 0U, "expTime", 0.25F, 0U);
    add_exr_float_attribute(&source, source_block, 0U, "isoSpeed", 400.0F, 1U);
    add_exr_text_attribute(&source, source_block, 0U, "capDate",
                           "2023:07:09 08:15:30", 2U);
    add_exr_float_attribute(&source, source_block, 0U, "utcOffset", 0.0F, 3U);
    add_exr_float_attribute(&source, source_block, 0U, "aperture", 4.0F, 4U);
    add_exr_float_attribute(&source, source_block, 1U, "expTime", 1.0F / 125.0F,
                            0U);
    add_exr_float_attribute(&source, source_block, 1U, "isoSpeed", 100.0F, 5U);
    add_exr_float_attribute(&source, source_block, 1U, "isoSpeed", 100.0F, 1U);
    add_exr_text_attribute(&source, source_block, 1U, "capDate",
                           "2024:02:29 23:00:00", 2U);
    add_exr_float_attribute(&source, source_block, 1U, "utcOffset", -18000.0F,
                            3U);
    add_exr_float_attribute(&source, source_block, 1U, "aperture", 2.8F, 4U);
    source.finalize();

    MetaStore destination;
    const BlockId destination_block = destination.add_block(BlockInfo {});
    Entry existing_exposure;
    existing_exposure.key = make_exif_tag_key(destination.arena(), "exififd",
                                              0x829AU);
    existing_exposure.value = make_urational(1U, 60U);
    existing_exposure.origin.block = destination_block;
    existing_exposure.origin.wire_type.family = WireFamily::Tiff;
    existing_exposure.origin.wire_type.code = 5U;
    existing_exposure.origin.wire_count = 1U;
    ASSERT_NE(destination.add_entry(existing_exposure), kInvalidEntryId);

    const ExrCaptureTransferResult result
        = append_exr_capture_metadata(source, 1U, &destination);
    ASSERT_TRUE(result.append_ok);
    EXPECT_EQ(result.entries_added, 4U);
    EXPECT_EQ(result.preserved_existing, 1U);
    EXPECT_EQ(result.skipped_ambiguous, 0U);

    const Entry* exposure = find_exif_tag(destination, 0x829AU);
    ASSERT_NE(exposure, nullptr);
    ASSERT_EQ(exposure->value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(exposure->value.elem_type, MetaElementType::URational);
    EXPECT_EQ(exposure->value.data.ur.numer, 1U);
    EXPECT_EQ(exposure->value.data.ur.denom, 60U);

    const Entry* iso = find_exif_tag(destination, 0x8827U);
    ASSERT_NE(iso, nullptr);
    EXPECT_EQ(iso->value.elem_type, MetaElementType::U16);
    EXPECT_EQ(iso->value.data.u64, 100U);
    EXPECT_EQ(iso->origin.order_in_block, 1U);

    const Entry* date = find_exif_tag(destination, 0x9003U);
    ASSERT_NE(date, nullptr);
    EXPECT_EQ(std::string_view(
                  reinterpret_cast<const char*>(
                      destination.arena().span(date->value.data.span).data()),
                  date->value.count),
              "2024:02:29 23:00:00");

    const Entry* offset = find_exif_tag(destination, 0x9011U);
    ASSERT_NE(offset, nullptr);
    EXPECT_EQ(std::string_view(
                  reinterpret_cast<const char*>(destination.arena().span(
                      offset->value.data.span).data()),
                  offset->value.count),
              "+05:00");

    const Entry* aperture = find_exif_tag(destination, 0x829DU);
    ASSERT_NE(aperture, nullptr);
    EXPECT_EQ(aperture->value.elem_type, MetaElementType::URational);
    EXPECT_EQ(aperture->value.data.ur.numer, 14U);
    EXPECT_EQ(aperture->value.data.ur.denom, 5U);
}


TEST(ExrCaptureTransfer, SkipsAmbiguousInvalidAndUnrepresentableAttributes)
{
    MetaStore source;
    const BlockId source_block = source.add_block(BlockInfo {});
    add_exr_float_attribute(&source, source_block, 0U, "expTime", 1.0F / 125.0F,
                            0U);
    add_exr_float_attribute(&source, source_block, 0U, "expTime", 1.0F / 250.0F,
                            1U);
    add_exr_float_attribute(&source, source_block, 0U, "isoSpeed", 100.5F, 2U);
    add_exr_text_attribute(&source, source_block, 0U, "capDate",
                           "2024:02:30 23:00:00", 3U);
    add_exr_float_attribute(&source, source_block, 0U, "utcOffset", -18000.0F,
                            4U);
    Entry wrong_aperture_type;
    wrong_aperture_type.key = make_exr_attribute_key(source.arena(), 0U,
                                                      "aperture");
    wrong_aperture_type.value = make_f64_bits(
        std::bit_cast<uint64_t>(2.8));
    wrong_aperture_type.origin.block = source_block;
    wrong_aperture_type.origin.order_in_block = 6U;
    wrong_aperture_type.origin.wire_type.family = WireFamily::Other;
    wrong_aperture_type.origin.wire_type.code = 7U;
    ASSERT_NE(source.add_entry(wrong_aperture_type), kInvalidEntryId);
    source.finalize();

    MetaStore destination;
    (void)destination.add_block(BlockInfo {});
    const ExrCaptureTransferResult result
        = append_exr_capture_metadata(source, 0U, &destination);
    ASSERT_TRUE(result.append_ok);
    EXPECT_EQ(result.entries_added, 0U);
    EXPECT_EQ(result.skipped_ambiguous, 1U);
    EXPECT_EQ(result.skipped_unrepresentable, 1U);
    EXPECT_EQ(result.skipped_invalid_value, 2U);
    EXPECT_EQ(result.skipped_unsupported_type, 1U);
    EXPECT_EQ(destination.entries().size(), 0U);
}


TEST(ExrCaptureTransfer, ProjectsAtomicGpsGroupsWithPartProvenance)
{
    MetaStore source;
    const BlockId source_block = source.add_block(BlockInfo {});
    add_exr_float_attribute(&source, source_block, 0U, "latitude",
                            35.7501220703125F, 4U);
    add_exr_float_attribute(&source, source_block, 0U, "longitude",
                            -139.5001220703125F, 5U);
    add_exr_float_attribute(&source, source_block, 0U, "altitude", -12.5F, 6U);
    add_exr_float_attribute(&source, source_block, 1U, "latitude", -1.0F, 7U);
    add_exr_float_attribute(&source, source_block, 1U, "longitude", 2.0F, 8U);
    add_exr_float_attribute(&source, source_block, 1U, "altitude", 12.5F, 9U);
    source.finalize();

    MetaStore destination;
    (void)destination.add_block(BlockInfo {});
    const ExrCaptureTransferResult result
        = append_exr_capture_metadata(source, 0U, &destination);
    ASSERT_TRUE(result.append_ok);
    EXPECT_EQ(result.entries_added, 7U);

    const Entry* version = find_exif_tag_in_ifd(destination, "gpsifd", 0x0000U);
    ASSERT_NE(version, nullptr);
    ASSERT_EQ(version->value.kind, MetaValueKind::Array);
    EXPECT_EQ(version->value.elem_type, MetaElementType::U8);
    EXPECT_EQ(version->value.count, 4U);
    const std::span<const std::byte> version_bytes = destination.arena().span(
        version->value.data.span);
    ASSERT_EQ(version_bytes.size(), 4U);
    EXPECT_EQ(std::to_integer<uint8_t>(version_bytes[0]), 2U);
    EXPECT_EQ(std::to_integer<uint8_t>(version_bytes[1]), 3U);
    EXPECT_EQ(std::to_integer<uint8_t>(version_bytes[2]), 0U);
    EXPECT_EQ(std::to_integer<uint8_t>(version_bytes[3]), 0U);

    const Entry* latitude = find_exif_tag_in_ifd(destination, "gpsifd",
                                                 0x0002U);
    ASSERT_NE(latitude, nullptr);
    ASSERT_EQ(latitude->value.kind, MetaValueKind::Array);
    ASSERT_EQ(latitude->value.elem_type, MetaElementType::URational);
    ASSERT_EQ(latitude->value.count, 3U);
    std::array<URational, 3U> latitude_dms {};
    const std::span<const std::byte> latitude_bytes = destination.arena().span(
        latitude->value.data.span);
    ASSERT_EQ(latitude_bytes.size(), sizeof(latitude_dms));
    std::memcpy(latitude_dms.data(), latitude_bytes.data(),
                sizeof(latitude_dms));
    EXPECT_EQ(latitude_dms[0].numer, 35U);
    EXPECT_EQ(latitude_dms[0].denom, 1U);
    EXPECT_EQ(latitude_dms[1].numer, 45U);
    EXPECT_EQ(latitude_dms[1].denom, 1U);
    EXPECT_EQ(latitude_dms[2].numer, 439453U);
    EXPECT_EQ(latitude_dms[2].denom, 1000000U);
    EXPECT_EQ(latitude->origin.order_in_block, 4U);
    EXPECT_EQ(latitude->origin.wire_type.code, 5U);
    EXPECT_EQ(latitude->origin.wire_count, 3U);

    const Entry* latitude_ref = find_exif_tag_in_ifd(destination, "gpsifd",
                                                     0x0001U);
    ASSERT_NE(latitude_ref, nullptr);
    EXPECT_EQ(
        std::string_view(
            reinterpret_cast<const char*>(
                destination.arena().span(latitude_ref->value.data.span).data()),
            latitude_ref->value.count),
        "N");
    EXPECT_EQ(latitude_ref->origin.order_in_block, 4U);

    const Entry* longitude = find_exif_tag_in_ifd(destination, "gpsifd",
                                                  0x0004U);
    ASSERT_NE(longitude, nullptr);
    ASSERT_EQ(longitude->value.kind, MetaValueKind::Array);
    ASSERT_EQ(longitude->value.elem_type, MetaElementType::URational);
    ASSERT_EQ(longitude->value.count, 3U);
    std::array<URational, 3U> longitude_dms {};
    const std::span<const std::byte> longitude_bytes = destination.arena().span(
        longitude->value.data.span);
    ASSERT_EQ(longitude_bytes.size(), sizeof(longitude_dms));
    std::memcpy(longitude_dms.data(), longitude_bytes.data(),
                sizeof(longitude_dms));
    EXPECT_EQ(longitude_dms[0].numer, 139U);
    EXPECT_EQ(longitude_dms[1].numer, 30U);
    EXPECT_EQ(longitude_dms[2].numer, 439453U);
    EXPECT_EQ(longitude_dms[2].denom, 1000000U);
    EXPECT_EQ(longitude->origin.order_in_block, 5U);

    const Entry* longitude_ref = find_exif_tag_in_ifd(destination, "gpsifd",
                                                      0x0003U);
    ASSERT_NE(longitude_ref, nullptr);
    EXPECT_EQ(std::string_view(reinterpret_cast<const char*>(
                                   destination.arena()
                                       .span(longitude_ref->value.data.span)
                                       .data()),
                               longitude_ref->value.count),
              "W");
    EXPECT_EQ(longitude_ref->origin.order_in_block, 5U);

    const Entry* altitude = find_exif_tag_in_ifd(destination, "gpsifd",
                                                 0x0006U);
    ASSERT_NE(altitude, nullptr);
    EXPECT_EQ(altitude->value.kind, MetaValueKind::Scalar);
    EXPECT_EQ(altitude->value.elem_type, MetaElementType::URational);
    EXPECT_EQ(altitude->value.data.ur.numer, 25U);
    EXPECT_EQ(altitude->value.data.ur.denom, 2U);
    EXPECT_EQ(altitude->origin.order_in_block, 6U);
    const Entry* altitude_ref = find_exif_tag_in_ifd(destination, "gpsifd",
                                                     0x0005U);
    ASSERT_NE(altitude_ref, nullptr);
    EXPECT_EQ(altitude_ref->value.data.u64, 1U);
    EXPECT_EQ(altitude_ref->origin.order_in_block, 6U);

    MetaStore second_destination;
    (void)second_destination.add_block(BlockInfo {});
    const ExrCaptureTransferResult second_result
        = append_exr_capture_metadata(source, 1U, &second_destination);
    ASSERT_TRUE(second_result.append_ok);
    EXPECT_EQ(second_result.entries_added, 7U);
    const Entry* second_latitude_ref  = find_exif_tag_in_ifd(second_destination,
                                                             "gpsifd", 0x0001U);
    const Entry* second_longitude_ref = find_exif_tag_in_ifd(second_destination,
                                                             "gpsifd", 0x0003U);
    const Entry* second_altitude_ref  = find_exif_tag_in_ifd(second_destination,
                                                             "gpsifd", 0x0005U);
    ASSERT_NE(second_latitude_ref, nullptr);
    ASSERT_NE(second_longitude_ref, nullptr);
    ASSERT_NE(second_altitude_ref, nullptr);
    EXPECT_EQ(std::string_view(reinterpret_cast<const char*>(
                                   second_destination.arena()
                                       .span(
                                           second_latitude_ref->value.data.span)
                                       .data()),
                               second_latitude_ref->value.count),
              "S");
    EXPECT_EQ(
        std::string_view(reinterpret_cast<const char*>(
                             second_destination.arena()
                                 .span(second_longitude_ref->value.data.span)
                                 .data()),
                         second_longitude_ref->value.count),
        "E");
    EXPECT_EQ(second_altitude_ref->value.data.u64, 0U);
}


TEST(ExrCaptureTransfer, SuppressesIncompleteInvalidAndConflictingGpsGroups)
{
    {
        MetaStore source;
        const BlockId source_block = source.add_block(BlockInfo {});
        add_exr_float_attribute(&source, source_block, 0U, "latitude", 35.0F,
                                0U);
        source.finalize();
        MetaStore destination;
        (void)destination.add_block(BlockInfo {});
        const ExrCaptureTransferResult result
            = append_exr_capture_metadata(source, 0U, &destination);
        ASSERT_TRUE(result.append_ok);
        EXPECT_EQ(result.entries_added, 0U);
        EXPECT_EQ(result.skipped_ambiguous, 1U);
        EXPECT_TRUE(destination.entries().empty());
    }

    {
        MetaStore source;
        const BlockId source_block = source.add_block(BlockInfo {});
        add_exr_float_attribute(&source, source_block, 0U, "latitude", 91.0F,
                                0U);
        add_exr_float_attribute(&source, source_block, 0U, "longitude", 10.0F,
                                1U);
        source.finalize();
        MetaStore destination;
        (void)destination.add_block(BlockInfo {});
        const ExrCaptureTransferResult result
            = append_exr_capture_metadata(source, 0U, &destination);
        ASSERT_TRUE(result.append_ok);
        EXPECT_EQ(result.entries_added, 0U);
        EXPECT_EQ(result.skipped_invalid_value, 1U);
        EXPECT_TRUE(destination.entries().empty());
    }

    {
        MetaStore source;
        const BlockId source_block = source.add_block(BlockInfo {});
        add_exr_float_attribute(&source, source_block, 0U, "latitude", 35.0F,
                                0U);
        add_exr_float_attribute(&source, source_block, 0U, "longitude", 10.0F,
                                1U);
        source.finalize();

        MetaStore destination;
        const BlockId destination_block = destination.add_block(BlockInfo {});
        Entry existing_reference;
        existing_reference.key          = make_exif_tag_key(destination.arena(),
                                                            "gpsifd", 0x0003U);
        existing_reference.value        = make_text(destination.arena(), "E",
                                                    TextEncoding::Ascii);
        existing_reference.origin.block = destination_block;
        existing_reference.origin.wire_type.family = WireFamily::Tiff;
        existing_reference.origin.wire_type.code   = 2U;
        existing_reference.origin.wire_count       = 2U;
        ASSERT_NE(destination.add_entry(existing_reference), kInvalidEntryId);

        const ExrCaptureTransferResult result
            = append_exr_capture_metadata(source, 0U, &destination);
        ASSERT_TRUE(result.append_ok);
        EXPECT_EQ(result.entries_added, 0U);
        EXPECT_EQ(result.preserved_existing, 1U);
        EXPECT_EQ(destination.entries().size(), 1U);
        EXPECT_EQ(find_exif_tag_in_ifd(destination, "gpsifd", 0x0001U),
                  nullptr);
        EXPECT_EQ(find_exif_tag_in_ifd(destination, "gpsifd", 0x0002U),
                  nullptr);
        EXPECT_EQ(find_exif_tag_in_ifd(destination, "gpsifd", 0x0004U),
                  nullptr);
    }
}


TEST(ExrCaptureTransfer, UsesExistingGpsVersionForAltitudeReference)
{
    MetaStore source;
    const BlockId source_block = source.add_block(BlockInfo {});
    add_exr_float_attribute(&source, source_block, 0U, "altitude", -10.0F, 2U);
    source.finalize();

    MetaStore destination;
    const BlockId destination_block = destination.add_block(BlockInfo {});
    const std::array<uint8_t, 4U> version_bytes = { 2U, 4U, 0U, 0U };
    Entry version;
    version.key   = make_exif_tag_key(destination.arena(), "gpsifd", 0x0000U);
    version.value = make_u8_array(destination.arena(), version_bytes);
    version.origin.block            = destination_block;
    version.origin.wire_type.family = WireFamily::Tiff;
    version.origin.wire_type.code   = 1U;
    version.origin.wire_count       = 4U;
    ASSERT_NE(destination.add_entry(version), kInvalidEntryId);

    const ExrCaptureTransferResult result
        = append_exr_capture_metadata(source, 0U, &destination);
    ASSERT_TRUE(result.append_ok);
    EXPECT_EQ(result.entries_added, 2U);
    const Entry* altitude_ref = find_exif_tag_in_ifd(destination, "gpsifd",
                                                     0x0005U);
    ASSERT_NE(altitude_ref, nullptr);
    EXPECT_EQ(altitude_ref->value.data.u64, 3U);
    const Entry* preserved_version = find_exif_tag_in_ifd(destination, "gpsifd",
                                                          0x0000U);
    ASSERT_NE(preserved_version, nullptr);
    const std::span<const std::byte> preserved_version_bytes
        = destination.arena().span(preserved_version->value.data.span);
    ASSERT_EQ(preserved_version_bytes.size(), 4U);
    EXPECT_EQ(std::to_integer<uint8_t>(preserved_version_bytes[1]), 4U);
}


TEST(ExrCaptureTransfer, ProjectsCommentsAndOwnerWithoutCreatorInference)
{
    static constexpr std::string_view kRightsNamespace
        = "http://ns.adobe.com/xap/1.0/rights/";
    MetaStore source;
    const BlockId source_block = source.add_block(BlockInfo {});
    add_exr_text_attribute(&source, source_block, 0U, "comments",
                           "Scene description", 4U);
    add_exr_text_attribute(&source, source_block, 0U, "owner", "Image holder",
                           5U);
    source.finalize();

    MetaStore destination;
    (void)destination.add_block(BlockInfo {});
    const ExrCaptureTransferResult result
        = append_exr_capture_metadata(source, 0U, &destination);
    ASSERT_TRUE(result.append_ok);
    EXPECT_EQ(result.entries_added, 2U);

    const Entry* description = find_exif_tag_in_ifd(destination, "ifd0",
                                                    0x010EU);
    ASSERT_NE(description, nullptr);
    EXPECT_EQ(
        std::string_view(
            reinterpret_cast<const char*>(
                destination.arena().span(description->value.data.span).data()),
            description->value.count),
        "Scene description");
    EXPECT_EQ(description->origin.block, source_block);
    EXPECT_EQ(description->origin.order_in_block, 4U);
    EXPECT_EQ(description->origin.wire_type.code, 2U);
    EXPECT_EQ(description->origin.wire_count, 18U);

    const Entry* owner = find_xmp_property(destination, kRightsNamespace,
                                           "Owner[1]");
    ASSERT_NE(owner, nullptr);
    EXPECT_EQ(std::string_view(
                  reinterpret_cast<const char*>(
                      destination.arena().span(owner->value.data.span).data()),
                  owner->value.count),
              "Image holder");
    EXPECT_EQ(owner->origin.block, source_block);
    EXPECT_EQ(owner->origin.order_in_block, 5U);
    EXPECT_EQ(find_exif_tag_in_ifd(destination, "ifd0", 0x013BU), nullptr);
    EXPECT_EQ(find_exif_tag_in_ifd(destination, "ifd0", 0x8298U), nullptr);
    EXPECT_EQ(find_exif_tag(destination, 0xA430U), nullptr);
}


TEST(ExrCaptureTransfer, PreservesExistingNativeDescriptionAndOwnerProvider)
{
    static constexpr std::string_view kRightsNamespace
        = "http://ns.adobe.com/xap/1.0/rights/";
    MetaStore source;
    const BlockId source_block = source.add_block(BlockInfo {});
    add_exr_text_attribute(&source, source_block, 0U, "comments",
                           "EXR comments", 4U);
    add_exr_text_attribute(&source, source_block, 0U, "owner", "EXR owner", 5U);
    source.finalize();

    MetaStore destination;
    const BlockId destination_block = destination.add_block(BlockInfo {});
    Entry description;
    description.key   = make_exif_tag_key(destination.arena(), "ifd0", 0x010EU);
    description.value = make_text(destination.arena(), "Native description",
                                  TextEncoding::Utf8);
    description.origin.block            = destination_block;
    description.origin.wire_type.family = WireFamily::Tiff;
    description.origin.wire_type.code   = 2U;
    description.origin.wire_count       = 19U;
    ASSERT_NE(destination.add_entry(description), kInvalidEntryId);
    Entry owner;
    owner.key   = make_xmp_property_key(destination.arena(), kRightsNamespace,
                                        "Owner[1]");
    owner.value = make_text(destination.arena(), "Provider owner",
                            TextEncoding::Utf8);
    owner.origin.block = destination_block;
    ASSERT_NE(destination.add_entry(owner), kInvalidEntryId);

    const ExrCaptureTransferResult result
        = append_exr_capture_metadata(source, 0U, &destination);
    ASSERT_TRUE(result.append_ok);
    EXPECT_EQ(result.entries_added, 0U);
    EXPECT_EQ(result.preserved_existing, 2U);
    EXPECT_EQ(destination.entries().size(), 2U);
    EXPECT_EQ(
        std::string_view(
            reinterpret_cast<const char*>(
                destination.arena().span(description.value.data.span).data()),
            description.value.count),
        "Native description");
    const Entry* preserved_owner
        = find_xmp_property(destination, kRightsNamespace, "Owner[1]");
    ASSERT_NE(preserved_owner, nullptr);
    EXPECT_EQ(std::string_view(reinterpret_cast<const char*>(
                                   destination.arena()
                                       .span(preserved_owner->value.data.span)
                                       .data()),
                               preserved_owner->value.count),
              "Provider owner");
}


TEST(ExrCaptureTransfer, RejectsInvalidTypedAndAmbiguousEditorialStrings)
{
    {
        MetaStore source;
        const BlockId source_block           = source.add_block(BlockInfo {});
        static constexpr char kInvalidUtf8[] = { static_cast<char>(0xffU) };
        add_exr_text_attribute(&source, source_block, 0U, "comments",
                               std::string_view(kInvalidUtf8,
                                                sizeof(kInvalidUtf8)),
                               0U);
        Entry wrong_owner_type;
        wrong_owner_type.key   = make_exr_attribute_key(source.arena(), 0U,
                                                        "owner");
        wrong_owner_type.value = make_text(source.arena(), "Owner",
                                           TextEncoding::Utf8);
        wrong_owner_type.origin.block            = source_block;
        wrong_owner_type.origin.order_in_block   = 1U;
        wrong_owner_type.origin.wire_type.family = WireFamily::Other;
        wrong_owner_type.origin.wire_type.code   = 9U;
        ASSERT_NE(source.add_entry(wrong_owner_type), kInvalidEntryId);
        source.finalize();

        MetaStore destination;
        (void)destination.add_block(BlockInfo {});
        const ExrCaptureTransferResult result
            = append_exr_capture_metadata(source, 0U, &destination);
        ASSERT_TRUE(result.append_ok);
        EXPECT_EQ(result.entries_added, 0U);
        EXPECT_EQ(result.skipped_invalid_value, 1U);
        EXPECT_EQ(result.skipped_unsupported_type, 1U);
        EXPECT_TRUE(destination.entries().empty());
    }

    {
        MetaStore source;
        const BlockId source_block = source.add_block(BlockInfo {});
        add_exr_text_attribute(&source, source_block, 0U, "comments", "one",
                               0U);
        add_exr_text_attribute(&source, source_block, 0U, "comments", "two",
                               1U);
        source.finalize();
        MetaStore destination;
        (void)destination.add_block(BlockInfo {});
        const ExrCaptureTransferResult result
            = append_exr_capture_metadata(source, 0U, &destination);
        ASSERT_TRUE(result.append_ok);
        EXPECT_EQ(result.entries_added, 0U);
        EXPECT_EQ(result.skipped_ambiguous, 1U);
        EXPECT_TRUE(destination.entries().empty());
    }

    {
        MetaStore source;
        const BlockId source_block = source.add_block(BlockInfo {});
        const std::string oversized(65537U, 'x');
        add_exr_text_attribute(&source, source_block, 0U, "comments", oversized,
                               0U);
        source.finalize();
        MetaStore destination;
        (void)destination.add_block(BlockInfo {});
        const ExrCaptureTransferResult result
            = append_exr_capture_metadata(source, 0U, &destination);
        ASSERT_TRUE(result.append_ok);
        EXPECT_EQ(result.entries_added, 0U);
        EXPECT_EQ(result.skipped_unrepresentable, 1U);
        EXPECT_TRUE(destination.entries().empty());
    }
}


TEST(ExrAdapter, BuildsBatchForKnownAndOpaqueAttributes)
{
    MetaStore store;
    const BlockId block = store.add_block(BlockInfo {});

    Entry owner;
    owner.key          = make_exr_attribute_key(store.arena(), 0U, "owner");
    owner.value        = make_text(store.arena(), "Vlad", TextEncoding::Utf8);
    owner.origin.block = block;
    owner.origin.order_in_block   = 0U;
    owner.origin.wire_type.family = WireFamily::Other;
    owner.origin.wire_type.code   = 20U;
    (void)store.add_entry(owner);

    Entry aspect;
    aspect.key = make_exr_attribute_key(store.arena(), 0U, "pixelAspectRatio");
    aspect.value                 = make_f32_bits(std::bit_cast<uint32_t>(1.0f));
    aspect.origin.block          = block;
    aspect.origin.order_in_block = 1U;
    aspect.origin.wire_type.family = WireFamily::Other;
    aspect.origin.wire_type.code   = 9U;
    (void)store.add_entry(aspect);

    const std::array<std::byte, 5> custom_bytes {
        std::byte { 1 }, std::byte { 2 }, std::byte { 3 }, std::byte { 4 },
        std::byte { 5 }
    };
    Entry custom;
    custom.key          = make_exr_attribute_key(store.arena(), 1U, "customA");
    custom.value        = make_bytes(store.arena(),
                                     std::span<const std::byte>(custom_bytes.data(),
                                                                custom_bytes.size()));
    custom.origin.block = block;
    custom.origin.order_in_block   = 2U;
    custom.origin.wire_type.family = WireFamily::Other;
    custom.origin.wire_type.code   = 31U;
    custom.origin.wire_type_name   = store.arena().append_string("myVendorFoo");
    (void)store.add_entry(custom);

    store.finalize();

    ExrAdapterBatch batch;
    const ExrAdapterResult result = build_exr_attribute_batch(store, &batch);
    ASSERT_EQ(result.status, ExrAdapterStatus::Ok);
    EXPECT_EQ(result.exported, 3U);
    EXPECT_EQ(result.skipped, 0U);
    EXPECT_EQ(result.errors, 0U);
    EXPECT_EQ(batch.encoding_version, kExrCanonicalEncodingVersion);
    ASSERT_EQ(batch.attributes.size(), 3U);

    const ExrAdapterAttribute* owner_attr = find_attr(batch, 0U, "owner");
    ASSERT_NE(owner_attr, nullptr);
    EXPECT_EQ(owner_attr->type_name, "string");
    EXPECT_FALSE(owner_attr->is_opaque);
    ASSERT_EQ(owner_attr->value.size(), 4U);
    EXPECT_EQ(static_cast<char>(owner_attr->value[0]), 'V');

    const ExrAdapterAttribute* aspect_attr = find_attr(batch, 0U,
                                                       "pixelAspectRatio");
    ASSERT_NE(aspect_attr, nullptr);
    EXPECT_EQ(aspect_attr->type_name, "float");
    EXPECT_FALSE(aspect_attr->is_opaque);
    ASSERT_EQ(aspect_attr->value.size(), 4U);
    EXPECT_EQ(read_u32le(std::span<const std::byte>(aspect_attr->value.data(),
                                                    aspect_attr->value.size())),
              std::bit_cast<uint32_t>(1.0f));

    const ExrAdapterAttribute* custom_attr = find_attr(batch, 1U, "customA");
    ASSERT_NE(custom_attr, nullptr);
    EXPECT_EQ(custom_attr->type_name, "myVendorFoo");
    EXPECT_TRUE(custom_attr->is_opaque);
    EXPECT_EQ(custom_attr->value,
              std::vector<std::byte>(custom_bytes.begin(), custom_bytes.end()));
}


TEST(ExrAdapter, CanSkipOpaqueAttributes)
{
    MetaStore store;
    const BlockId block = store.add_block(BlockInfo {});

    const std::array<std::byte, 2> bytes { std::byte { 9 }, std::byte { 8 } };
    Entry custom;
    custom.key = make_exr_attribute_key(store.arena(), 0U, "customA");
    custom.value
        = make_bytes(store.arena(),
                     std::span<const std::byte>(bytes.data(), bytes.size()));
    custom.origin.block            = block;
    custom.origin.order_in_block   = 0U;
    custom.origin.wire_type.family = WireFamily::Other;
    custom.origin.wire_type.code   = 31U;
    custom.origin.wire_type_name   = store.arena().append_string("myVendorFoo");
    (void)store.add_entry(custom);
    store.finalize();

    ExrAdapterOptions options;
    options.include_opaque = false;

    ExrAdapterBatch batch;
    const ExrAdapterResult result = build_exr_attribute_batch(store, &batch,
                                                              options);
    EXPECT_EQ(result.status, ExrAdapterStatus::Ok);
    EXPECT_EQ(result.exported, 0U);
    EXPECT_EQ(result.skipped, 1U);
    EXPECT_TRUE(batch.attributes.empty());
}


TEST(ExrAdapter, ValidatesWireNamesBeforePublishingTheBatch)
{
    for (const auto& name : { std::string(), std::string(256U, 'a'),
                              std::string("a\0b", 3U), std::string("a\tb") }) {
        MetaStore store;
        const BlockId block = store.add_block(BlockInfo {});
        const auto add      = [&](std::string_view key) {
            Entry entry;
            entry.origin.block = block;
            entry.key          = make_exr_attribute_key(store.arena(), 0U, key);
            entry.value        = make_i32(4);
            (void)store.add_entry(entry);
        };
        const std::string longest(255U, 'x');
        add(longest);
        add(name);
        store.finalize();
        ExrAdapterBatch batch;
        batch.encoding_version = 42U;
        auto result            = build_exr_attribute_batch(store, &batch);
        EXPECT_EQ(result.status, ExrAdapterStatus::Unsupported) << name.size();
        EXPECT_EQ(result.failed_entry, 1U);
        EXPECT_EQ(batch.encoding_version, 42U);
        EXPECT_TRUE(batch.attributes.empty());
        ExrAdapterOptions options;
        options.fail_on_unencodable = false;
        result = build_exr_attribute_batch(store, &batch, options);
        EXPECT_EQ(result.status, ExrAdapterStatus::Ok);
        EXPECT_EQ(result.skipped, 1U);
        EXPECT_EQ(result.exported, 1U);
        ASSERT_EQ(batch.attributes.size(), 1U);
        EXPECT_EQ(batch.attributes[0].name, longest);
    }
}


TEST(ExrAdapter, RejectsAmbiguousArrayWithoutWireType)
{
    MetaStore store;
    const BlockId block = store.add_block(BlockInfo {});

    const std::array<uint32_t, 2> values { std::bit_cast<uint32_t>(1.0f),
                                           std::bit_cast<uint32_t>(2.0f) };
    Entry attr;
    attr.key          = make_exr_attribute_key(store.arena(), 0U, "vectorA");
    attr.value        = make_f32_bits_array(store.arena(),
                                            std::span<const uint32_t>(values.data(),
                                                                      values.size()));
    attr.origin.block = block;
    attr.origin.order_in_block = 0U;
    (void)store.add_entry(attr);
    store.finalize();

    ExrAdapterBatch batch;
    const ExrAdapterResult result = build_exr_attribute_batch(store, &batch);
    EXPECT_EQ(result.status, ExrAdapterStatus::Unsupported);
    EXPECT_EQ(result.failed_entry, 0U);
    EXPECT_EQ(result.errors, 1U);
    EXPECT_EQ(result.exported, 0U);
}


TEST(ExrAdapter, InfersSimpleScalarTypesWithoutWireMetadata)
{
    MetaStore store;
    const BlockId block = store.add_block(BlockInfo {});

    Entry gain;
    gain.key          = make_exr_attribute_key(store.arena(), 0U, "gain");
    gain.value        = make_i32(12);
    gain.origin.block = block;
    gain.origin.order_in_block = 0U;
    (void)store.add_entry(gain);

    Entry owner;
    owner.key          = make_exr_attribute_key(store.arena(), 0U, "owner");
    owner.value        = make_text(store.arena(), "A", TextEncoding::Ascii);
    owner.origin.block = block;
    owner.origin.order_in_block = 1U;
    (void)store.add_entry(owner);

    store.finalize();

    ExrAdapterBatch batch;
    const ExrAdapterResult result = build_exr_attribute_batch(store, &batch);
    ASSERT_EQ(result.status, ExrAdapterStatus::Ok);
    ASSERT_EQ(batch.attributes.size(), 2U);

    const ExrAdapterAttribute* gain_attr = find_attr(batch, 0U, "gain");
    ASSERT_NE(gain_attr, nullptr);
    EXPECT_EQ(gain_attr->type_name, "int");
    ASSERT_EQ(gain_attr->value.size(), 4U);
    EXPECT_EQ(read_u32le(std::span<const std::byte>(gain_attr->value.data(),
                                                    gain_attr->value.size())),
              12U);

    const ExrAdapterAttribute* owner_attr = find_attr(batch, 0U, "owner");
    ASSERT_NE(owner_attr, nullptr);
    EXPECT_EQ(owner_attr->type_name, "string");
    ASSERT_EQ(owner_attr->value.size(), 1U);
    EXPECT_EQ(static_cast<char>(owner_attr->value[0]), 'A');
}


TEST(ExrAdapter, BuildsGroupedPartSpans)
{
    MetaStore store;
    const BlockId block = store.add_block(BlockInfo {});

    Entry a0;
    a0.key          = make_exr_attribute_key(store.arena(), 2U, "owner");
    a0.value        = make_text(store.arena(), "C", TextEncoding::Ascii);
    a0.origin.block = block;
    a0.origin.order_in_block   = 0U;
    a0.origin.wire_type.family = WireFamily::Other;
    a0.origin.wire_type.code   = 20U;
    (void)store.add_entry(a0);

    Entry a1;
    a1.key          = make_exr_attribute_key(store.arena(), 0U, "gain");
    a1.value        = make_i32(7);
    a1.origin.block = block;
    a1.origin.order_in_block   = 1U;
    a1.origin.wire_type.family = WireFamily::Other;
    a1.origin.wire_type.code   = 11U;
    (void)store.add_entry(a1);

    Entry a2;
    a2.key          = make_exr_attribute_key(store.arena(), 2U, "owner2");
    a2.value        = make_text(store.arena(), "D", TextEncoding::Ascii);
    a2.origin.block = block;
    a2.origin.order_in_block   = 2U;
    a2.origin.wire_type.family = WireFamily::Other;
    a2.origin.wire_type.code   = 20U;
    (void)store.add_entry(a2);

    store.finalize();

    ExrAdapterBatch batch;
    const ExrAdapterResult build = build_exr_attribute_batch(store, &batch);
    ASSERT_EQ(build.status, ExrAdapterStatus::Ok);
    ASSERT_EQ(batch.attributes.size(), 3U);
    EXPECT_EQ(batch.attributes[0].part_index, 0U);
    EXPECT_EQ(batch.attributes[1].part_index, 2U);
    EXPECT_EQ(batch.attributes[2].part_index, 2U);

    std::vector<ExrAdapterPartSpan> spans;
    const ExrAdapterStatus span_status = build_exr_attribute_part_spans(batch,
                                                                        &spans);
    ASSERT_EQ(span_status, ExrAdapterStatus::Ok);
    ASSERT_EQ(spans.size(), 2U);
    EXPECT_EQ(spans[0].part_index, 0U);
    EXPECT_EQ(spans[0].first_attribute, 0U);
    EXPECT_EQ(spans[0].attribute_count, 1U);
    EXPECT_EQ(spans[1].part_index, 2U);
    EXPECT_EQ(spans[1].first_attribute, 1U);
    EXPECT_EQ(spans[1].attribute_count, 2U);
}


TEST(ExrAdapter, ReplaysGroupedBatchByPart)
{
    MetaStore store;
    const BlockId block = store.add_block(BlockInfo {});

    Entry a0;
    a0.key          = make_exr_attribute_key(store.arena(), 1U, "owner");
    a0.value        = make_text(store.arena(), "A", TextEncoding::Ascii);
    a0.origin.block = block;
    a0.origin.order_in_block   = 0U;
    a0.origin.wire_type.family = WireFamily::Other;
    a0.origin.wire_type.code   = 20U;
    (void)store.add_entry(a0);

    Entry a1;
    a1.key          = make_exr_attribute_key(store.arena(), 0U, "gain");
    a1.value        = make_i32(4);
    a1.origin.block = block;
    a1.origin.order_in_block   = 1U;
    a1.origin.wire_type.family = WireFamily::Other;
    a1.origin.wire_type.code   = 11U;
    (void)store.add_entry(a1);

    Entry a2;
    a2.key          = make_exr_attribute_key(store.arena(), 1U, "owner2");
    a2.value        = make_text(store.arena(), "B", TextEncoding::Ascii);
    a2.origin.block = block;
    a2.origin.order_in_block   = 2U;
    a2.origin.wire_type.family = WireFamily::Other;
    a2.origin.wire_type.code   = 20U;
    (void)store.add_entry(a2);

    store.finalize();

    ExrAdapterBatch batch;
    const ExrAdapterResult build = build_exr_attribute_batch(store, &batch);
    ASSERT_EQ(build.status, ExrAdapterStatus::Ok);

    ReplayState state;
    ExrAdapterReplayCallbacks callbacks;
    callbacks.begin_part     = replay_begin_part;
    callbacks.emit_attribute = replay_emit_attribute;
    callbacks.end_part       = replay_end_part;
    callbacks.user           = &state;

    const ExrAdapterReplayResult replay = replay_exr_attribute_batch(batch,
                                                                     callbacks);
    ASSERT_EQ(replay.status, ExrAdapterStatus::Ok);
    EXPECT_EQ(replay.replayed_parts, 2U);
    EXPECT_EQ(replay.replayed_attributes, 3U);
    const std::vector<std::string> expect {
        "begin:0:1",    "attr:0:gain",   "end:0", "begin:1:2",
        "attr:1:owner", "attr:1:owner2", "end:1",
    };
    EXPECT_EQ(state.events, expect);
}


TEST(ExrAdapter, ReplayReportsCallbackFailure)
{
    MetaStore store;
    const BlockId block = store.add_block(BlockInfo {});

    Entry a0;
    a0.key          = make_exr_attribute_key(store.arena(), 0U, "gain");
    a0.value        = make_i32(4);
    a0.origin.block = block;
    a0.origin.order_in_block   = 0U;
    a0.origin.wire_type.family = WireFamily::Other;
    a0.origin.wire_type.code   = 11U;
    (void)store.add_entry(a0);

    Entry a1;
    a1.key          = make_exr_attribute_key(store.arena(), 1U, "owner");
    a1.value        = make_text(store.arena(), "A", TextEncoding::Ascii);
    a1.origin.block = block;
    a1.origin.order_in_block   = 1U;
    a1.origin.wire_type.family = WireFamily::Other;
    a1.origin.wire_type.code   = 20U;
    (void)store.add_entry(a1);

    store.finalize();

    ExrAdapterBatch batch;
    const ExrAdapterResult build = build_exr_attribute_batch(store, &batch);
    ASSERT_EQ(build.status, ExrAdapterStatus::Ok);

    ReplayState state;
    state.fail_part = 1U;

    ExrAdapterReplayCallbacks callbacks;
    callbacks.begin_part     = replay_begin_part;
    callbacks.emit_attribute = replay_emit_attribute;
    callbacks.end_part       = replay_end_part;
    callbacks.user           = &state;

    const ExrAdapterReplayResult replay = replay_exr_attribute_batch(batch,
                                                                     callbacks);
    EXPECT_EQ(replay.status, ExrAdapterStatus::Unsupported);
    EXPECT_EQ(replay.replayed_parts, 1U);
    EXPECT_EQ(replay.replayed_attributes, 1U);
    EXPECT_EQ(replay.failed_part_index, 1U);
    EXPECT_EQ(replay.failed_attribute_index, 1U);
    EXPECT_EQ(replay.message, "emit_attribute callback failed");
}


TEST(ExrAdapter, BuildsGroupedPartViews)
{
    MetaStore store;
    const BlockId block = store.add_block(BlockInfo {});

    Entry a0;
    a0.key          = make_exr_attribute_key(store.arena(), 2U, "owner");
    a0.value        = make_text(store.arena(), "A", TextEncoding::Ascii);
    a0.origin.block = block;
    a0.origin.order_in_block   = 0U;
    a0.origin.wire_type.family = WireFamily::Other;
    a0.origin.wire_type.code   = 20U;
    (void)store.add_entry(a0);

    Entry a1;
    a1.key          = make_exr_attribute_key(store.arena(), 0U, "gain");
    a1.value        = make_i32(1);
    a1.origin.block = block;
    a1.origin.order_in_block   = 1U;
    a1.origin.wire_type.family = WireFamily::Other;
    a1.origin.wire_type.code   = 11U;
    (void)store.add_entry(a1);

    Entry a2;
    a2.key          = make_exr_attribute_key(store.arena(), 2U, "owner2");
    a2.value        = make_text(store.arena(), "B", TextEncoding::Ascii);
    a2.origin.block = block;
    a2.origin.order_in_block   = 2U;
    a2.origin.wire_type.family = WireFamily::Other;
    a2.origin.wire_type.code   = 20U;
    (void)store.add_entry(a2);

    store.finalize();

    ExrAdapterBatch batch;
    const ExrAdapterResult build = build_exr_attribute_batch(store, &batch);
    ASSERT_EQ(build.status, ExrAdapterStatus::Ok);

    std::vector<ExrAdapterPartView> views;
    const ExrAdapterStatus status = build_exr_attribute_part_views(batch,
                                                                   &views);
    ASSERT_EQ(status, ExrAdapterStatus::Ok);
    ASSERT_EQ(views.size(), 2U);
    EXPECT_EQ(views[0].part_index, 0U);
    ASSERT_EQ(views[0].attributes.size(), 1U);
    EXPECT_EQ(views[0].attributes[0].name, "gain");
    EXPECT_EQ(views[1].part_index, 2U);
    ASSERT_EQ(views[1].attributes.size(), 2U);
    EXPECT_EQ(views[1].attributes[0].name, "owner");
    EXPECT_EQ(views[1].attributes[1].name, "owner2");
}

TEST(ExrAdapter, BuildsBatchFromPreparedTransferBundle)
{
    MetaStore store;
    const BlockId block = store.add_block(BlockInfo {});
    ASSERT_NE(block, kInvalidBlockId);

    Entry make;
    make.key          = make_exif_tag_key(store.arena(), "ifd0", 0x010FU);
    make.value        = make_text(store.arena(), "Vendor", TextEncoding::Ascii);
    make.origin.block = block;
    make.origin.order_in_block = 0U;
    ASSERT_NE(store.add_entry(make), kInvalidEntryId);
    store.finalize();

    PrepareTransferRequest request;
    request.target_format      = TransferTargetFormat::Exr;
    request.include_xmp_app1   = false;
    request.include_icc_app2   = false;
    request.include_iptc_app13 = false;

    PreparedTransferBundle bundle;
    const PrepareTransferResult prepared
        = prepare_metadata_for_target(store, request, &bundle);
    ASSERT_EQ(prepared.status, TransferStatus::Ok);

    ExrAdapterBatch batch;
    const ExrAdapterResult result = build_prepared_exr_attribute_batch(bundle,
                                                                       &batch);
    ASSERT_EQ(result.status, ExrAdapterStatus::Ok);
    EXPECT_EQ(result.exported, 1U);
    ASSERT_EQ(batch.attributes.size(), 1U);
    EXPECT_EQ(batch.attributes[0].part_index, 0U);
    EXPECT_EQ(batch.attributes[0].name, "Make");
    EXPECT_EQ(batch.attributes[0].type_name, "string");
    EXPECT_FALSE(batch.attributes[0].is_opaque);
    ASSERT_EQ(batch.attributes[0].value.size(), 6U);
    EXPECT_EQ(static_cast<char>(batch.attributes[0].value[0]), 'V');
}

TEST(ExrAdapter, RejectsMalformedPreparedTransferPayload)
{
    PreparedTransferBundle bundle;
    bundle.target_format = TransferTargetFormat::Exr;

    PreparedTransferBlock block;
    block.kind    = TransferBlockKind::ExrAttribute;
    block.route   = "exr:attribute-string";
    block.payload = { std::byte { 0x01 }, std::byte { 0x02 } };
    bundle.blocks.push_back(std::move(block));

    ExrAdapterBatch batch;
    const ExrAdapterResult result = build_prepared_exr_attribute_batch(bundle,
                                                                       &batch);
    EXPECT_EQ(result.status, ExrAdapterStatus::Unsupported);
    EXPECT_EQ(result.errors, 1U);
    EXPECT_EQ(result.message, "prepared exr attribute payload is malformed");
}

TEST(ExrAdapter, BuildsBatchFromFileHelper)
{
    const std::vector<std::byte> jpeg = make_test_jpeg_with_exif_make("Vendor");
    const std::string path            = write_temp_bytes(
        std::span<const std::byte>(jpeg.data(), jpeg.size()));
    ASSERT_FALSE(path.empty());

    ExrAdapterBatch batch;
    BuildExrAttributeBatchFileOptions options;
    options.prepare.prepare.include_xmp_app1   = false;
    options.prepare.prepare.include_icc_app2   = false;
    options.prepare.prepare.include_iptc_app13 = false;
    const BuildExrAttributeBatchFileResult result
        = build_exr_attribute_batch_from_file(path.c_str(), &batch, options);

    EXPECT_EQ(result.prepared.file_status, TransferFileStatus::Ok);
    EXPECT_EQ(result.prepared.prepare.status, TransferStatus::Ok);
    EXPECT_EQ(result.adapter.status, ExrAdapterStatus::Ok);
    EXPECT_EQ(result.adapter.exported, 1U);
    ASSERT_EQ(batch.attributes.size(), 1U);
    EXPECT_EQ(batch.attributes[0].part_index, 0U);
    EXPECT_EQ(batch.attributes[0].name, "Make");
    EXPECT_EQ(batch.attributes[0].type_name, "string");
    EXPECT_FALSE(batch.attributes[0].is_opaque);
    ASSERT_EQ(batch.attributes[0].value.size(), 6U);
    EXPECT_EQ(std::memcmp(batch.attributes[0].value.data(), "Vendor", 6U), 0);

    (void)std::remove(path.c_str());
}

TEST(ExrAdapter, FileHelperRejectsEmptyPath)
{
    ExrAdapterBatch batch;
    const BuildExrAttributeBatchFileResult result
        = build_exr_attribute_batch_from_file("", &batch);
    EXPECT_EQ(result.prepared.file_status, TransferFileStatus::InvalidArgument);
    EXPECT_EQ(result.prepared.prepare.status, TransferStatus::InvalidArgument);
    EXPECT_EQ(result.adapter.status, ExrAdapterStatus::InvalidArgument);
    EXPECT_EQ(result.adapter.errors, 1U);
}

TEST(ExrAdapter, ProjectsTypedCameraValuesWithPartsPrivacyAndIsoCompanions)
{
    MetaStore store;
    const BlockId block = store.add_block(BlockInfo {});
    ASSERT_NE(block, kInvalidBlockId);
    const EntryId native_id = add_exr_i32_attribute(&store, block, 3U,
                                                    "customCode", 17, 0U);
    ASSERT_NE(native_id, kInvalidEntryId);
    Entry bad_native;
    bad_native.key   = make_exr_attribute_key(store.arena(), 7U, "aperture");
    bad_native.value = make_text(store.arena(), "invalid", TextEncoding::Ascii);
    bad_native.origin.wire_type.family = WireFamily::Other;
    bad_native.origin.wire_type.code   = 20U;
    const EntryId bad_native_id        = store.add_entry(bad_native);
    ASSERT_NE(bad_native_id, kInvalidEntryId);
    const EntryId camera_uuid_id
        = add_exr_text_attribute(&store, block, 4U, "cameraUuid", "uuid-1", 1U);
    ASSERT_NE(camera_uuid_id, kInvalidEntryId);

    ASSERT_NE(add_exif_urational(&store, block, "exififd", 0x829AU, 1U, 125U,
                                 1U),
              kInvalidEntryId);
    ASSERT_NE(add_exif_urational(&store, block, "exififd", 0x829DU, 28U, 10U,
                                 2U),
              kInvalidEntryId);
    ASSERT_NE(add_exif_u16(&store, block, "exififd", 0x8827U, 65535U, 3U),
              kInvalidEntryId);
    ASSERT_NE(add_exif_u16(&store, block, "exififd", 0x8830U, 3U, 4U),
              kInvalidEntryId);
    ASSERT_NE(add_exif_u32(&store, block, "exififd", 0x8833U, 100000U, 5U),
              kInvalidEntryId);
    ASSERT_NE(add_exif_u32(&store, block, "exififd", 0x8834U, 100U, 6U),
              kInvalidEntryId);
    ASSERT_NE(add_exif_u32(&store, block, "exififd", 0x8835U, 200U, 7U),
              kInvalidEntryId);
    ASSERT_NE(add_exif_text(&store, block, "exififd", 0x9003U,
                            "2024:02:29 23:00:00", 8U),
              kInvalidEntryId);
    ASSERT_NE(add_exif_text(&store, block, "exififd", 0x9011U, "+09:00", 9U),
              kInvalidEntryId);
    ASSERT_NE(add_exif_urational(&store, block, "exififd", 0x9206U, 3U, 2U, 10U),
              kInvalidEntryId);
    ASSERT_NE(add_exif_urational(&store, block, "exififd", 0x920AU, 50U, 1U,
                                 11U),
              kInvalidEntryId);
    ASSERT_NE(add_exif_text(&store, block, "exififd", 0xA433U, "Lens Co", 12U),
              kInvalidEntryId);
    ASSERT_NE(add_exif_text(&store, block, "exififd", 0xA434U, "Lens 50", 13U),
              kInvalidEntryId);
    const EntryId owner_id = add_exif_text(&store, block, "exififd", 0xA430U,
                                           "Private Owner", 14U);
    ASSERT_NE(owner_id, kInvalidEntryId);
    ASSERT_NE(add_exif_text(&store, block, "ifd0", 0x010FU, "Maker", 15U),
              kInvalidEntryId);
    ASSERT_NE(add_exif_text(&store, block, "ifd0", 0x0110U, "Model", 16U),
              kInvalidEntryId);
    const EntryId camera_serial_id = add_exif_text(&store, block, "exififd",
                                                   0xA431U, "Body-123", 17U);
    ASSERT_NE(camera_serial_id, kInvalidEntryId);
    const EntryId lens_serial_id = add_exif_text(&store, block, "exififd",
                                                 0xA435U, "Lens-456", 18U);
    ASSERT_NE(lens_serial_id, kInvalidEntryId);

    PrepareTransferRequest request;
    request.target_format                 = TransferTargetFormat::Exr;
    request.exr_mode                      = TransferExrMode::Standard;
    request.exr_target_part               = 7U;
    request.exr_subject_distance_is_focus = true;
    request.omit_personal                 = true;
    std::vector<detail::ProjectionOutcome> outcomes(store.entries().size());
    ExrAdapterBatch batch;
    const ExrAdapterResult result
        = detail::project_exr_camera_attributes(store, request, outcomes,
                                                &batch);

    ASSERT_EQ(result.status, ExrAdapterStatus::Ok);
    EXPECT_EQ(result.exported, 12U);
    EXPECT_EQ(outcomes[native_id], detail::ProjectionOutcome::Emitted);
    EXPECT_EQ(outcomes[bad_native_id], detail::ProjectionOutcome::Invalid);
    EXPECT_EQ(outcomes[owner_id], detail::ProjectionOutcome::Filtered);
    EXPECT_EQ(outcomes[camera_uuid_id], detail::ProjectionOutcome::Filtered);
    EXPECT_EQ(outcomes[camera_serial_id], detail::ProjectionOutcome::Filtered);
    EXPECT_EQ(outcomes[lens_serial_id], detail::ProjectionOutcome::Filtered);
    EXPECT_EQ(batch.attributes.size(), 12U);
    const ExrAdapterAttribute* custom = find_attr(batch, 3U, "customCode");
    ASSERT_NE(custom, nullptr);
    EXPECT_EQ(custom->type_name, "int");
    const ExrAdapterAttribute* exposure = find_attr(batch, 7U, "expTime");
    ASSERT_NE(exposure, nullptr);
    EXPECT_FLOAT_EQ(std::bit_cast<float>(read_u32le(exposure->value)),
                    1.0F / 125.0F);
    const ExrAdapterAttribute* aperture = find_attr(batch, 7U, "aperture");
    ASSERT_NE(aperture, nullptr);
    EXPECT_FLOAT_EQ(std::bit_cast<float>(read_u32le(aperture->value)), 2.8F);
    const ExrAdapterAttribute* iso = find_attr(batch, 7U, "isoSpeed");
    ASSERT_NE(iso, nullptr);
    EXPECT_FLOAT_EQ(std::bit_cast<float>(read_u32le(iso->value)), 100000.0F);
    const ExrAdapterAttribute* offset = find_attr(batch, 7U, "utcOffset");
    ASSERT_NE(offset, nullptr);
    EXPECT_FLOAT_EQ(std::bit_cast<float>(read_u32le(offset->value)), -32400.0F);
    EXPECT_NE(find_attr(batch, 7U, "focus"), nullptr);
    EXPECT_NE(find_attr(batch, 7U, "nominalFocalLength"), nullptr);
    EXPECT_NE(find_attr(batch, 7U, "lensMake"), nullptr);
    EXPECT_NE(find_attr(batch, 7U, "lensModel"), nullptr);
    EXPECT_NE(find_attr(batch, 7U, "cameraMake"), nullptr);
    EXPECT_NE(find_attr(batch, 7U, "cameraModel"), nullptr);
    EXPECT_EQ(find_attr(batch, 7U, "cameraSerialNumber"), nullptr);
    EXPECT_EQ(find_attr(batch, 7U, "lensSerialNumber"), nullptr);
    EXPECT_EQ(find_attr(batch, 4U, "cameraUuid"), nullptr);
    EXPECT_EQ(outcomes[3U], detail::ProjectionOutcome::Emitted);
    EXPECT_EQ(outcomes[4U], detail::ProjectionOutcome::Emitted);
    // The base, type, and exact speed are distinct fields that all contribute
    // to this normalized ISO value, so each receives Emitted.
    EXPECT_EQ(outcomes[5U], detail::ProjectionOutcome::Emitted);
    EXPECT_EQ(outcomes[6U], detail::ProjectionOutcome::Emitted);
    EXPECT_EQ(outcomes[7U], detail::ProjectionOutcome::Emitted);

    request.omit_personal = false;
    std::vector<detail::ProjectionOutcome> unfiltered_outcomes(
        store.entries().size());
    ExrAdapterBatch unfiltered_batch;
    const ExrAdapterResult unfiltered_result
        = detail::project_exr_camera_attributes(store, request,
                                                unfiltered_outcomes,
                                                &unfiltered_batch);
    ASSERT_EQ(unfiltered_result.status, ExrAdapterStatus::Ok);
    EXPECT_NE(find_attr(unfiltered_batch, 7U, "cameraSerialNumber"), nullptr);
    EXPECT_NE(find_attr(unfiltered_batch, 7U, "lensSerialNumber"), nullptr);
    EXPECT_NE(find_attr(unfiltered_batch, 4U, "cameraUuid"), nullptr);
}

TEST(ExrCaptureTransfer, MapsFocusNominalFocalAndLensTextAndExtendedIso)
{
    MetaStore source;
    const BlockId block = source.add_block(BlockInfo {});
    ASSERT_NE(block, kInvalidBlockId);
    add_exr_float_attribute(&source, block, 2U, "focus", 1.5F, 0U);
    add_exr_float_attribute(&source, block, 2U, "nominalFocalLength", 50.0F,
                            1U);
    add_exr_float_attribute(&source, block, 2U, "isoSpeed", 100000.0F, 2U);
    add_exr_text_attribute(&source, block, 2U, "lensMake", "Lens Co", 3U);
    add_exr_text_attribute(&source, block, 2U, "lensModel", "Lens 50", 4U);
    add_exr_text_attribute(&source, block, 2U, "cameraMake", "Maker", 5U);
    add_exr_text_attribute(&source, block, 2U, "cameraModel", "Model", 6U);
    add_exr_text_attribute(&source, block, 2U, "cameraSerialNumber", "Body-123",
                           7U);
    add_exr_text_attribute(&source, block, 2U, "lensSerialNumber", "Lens-456",
                           8U);
    source.finalize();

    MetaStore destination;
    const ExrCaptureTransferResult result
        = append_exr_capture_metadata(source, 2U, &destination);
    ASSERT_TRUE(result.append_ok);
    EXPECT_EQ(result.entries_added, 11U);
    const Entry* focus = find_exif_tag(destination, 0x9206U);
    ASSERT_NE(focus, nullptr);
    EXPECT_EQ(focus->value.data.ur.numer, 3U);
    EXPECT_EQ(focus->value.data.ur.denom, 2U);
    const Entry* focal = find_exif_tag(destination, 0x920AU);
    ASSERT_NE(focal, nullptr);
    EXPECT_EQ(focal->value.data.ur.numer, 50U);
    EXPECT_EQ(focal->value.data.ur.denom, 1U);
    const Entry* iso = find_exif_tag(destination, 0x8827U);
    ASSERT_NE(iso, nullptr);
    EXPECT_EQ(iso->value.data.u64, UINT16_MAX);
    const Entry* sensitivity_type = find_exif_tag(destination, 0x8830U);
    ASSERT_NE(sensitivity_type, nullptr);
    EXPECT_EQ(sensitivity_type->value.data.u64, 3U);
    const Entry* extended_iso = find_exif_tag(destination, 0x8833U);
    ASSERT_NE(extended_iso, nullptr);
    EXPECT_EQ(extended_iso->value.data.u64, 100000U);
    const Entry* lens_make = find_exif_tag(destination, 0xA433U);
    ASSERT_NE(lens_make, nullptr);
    const std::span<const std::byte> lens_make_bytes = destination.arena().span(
        lens_make->value.data.span);
    EXPECT_EQ(std::string_view(reinterpret_cast<const char*>(
                                   lens_make_bytes.data()),
                               lens_make_bytes.size()),
              "Lens Co");
    const Entry* lens_model = find_exif_tag(destination, 0xA434U);
    ASSERT_NE(lens_model, nullptr);
    const std::span<const std::byte> lens_model_bytes
        = destination.arena().span(lens_model->value.data.span);
    EXPECT_EQ(std::string_view(reinterpret_cast<const char*>(
                                   lens_model_bytes.data()),
                               lens_model_bytes.size()),
              "Lens 50");
    const Entry* camera_make = find_exif_tag_in_ifd(destination, "ifd0",
                                                    0x010FU);
    ASSERT_NE(camera_make, nullptr);
    const Entry* camera_model = find_exif_tag_in_ifd(destination, "ifd0",
                                                     0x0110U);
    ASSERT_NE(camera_model, nullptr);
    ASSERT_NE(find_exif_tag(destination, 0xA431U), nullptr);
    ASSERT_NE(find_exif_tag(destination, 0xA435U), nullptr);

    MetaStore private_destination;
    const ExrCaptureTransferResult private_result
        = append_exr_capture_metadata(source, 2U, &private_destination, false,
                                      true);
    ASSERT_TRUE(private_result.append_ok);
    EXPECT_EQ(private_result.entries_added, 9U);
    EXPECT_EQ(find_exif_tag(private_destination, 0xA431U), nullptr);
    EXPECT_EQ(find_exif_tag(private_destination, 0xA435U), nullptr);

    MetaStore existing_group;
    const BlockId existing_block = existing_group.add_block(BlockInfo {});
    ASSERT_NE(existing_block, kInvalidBlockId);
    ASSERT_NE(add_exif_u16(&existing_group, existing_block, "exififd", 0x8827U,
                           UINT16_MAX, 0U),
              kInvalidEntryId);
    ASSERT_NE(add_exif_u16(&existing_group, existing_block, "exififd", 0x8830U,
                           7U, 1U),
              kInvalidEntryId);
    ASSERT_NE(add_exif_u32(&existing_group, existing_block, "exififd", 0x8831U,
                           400U, 2U),
              kInvalidEntryId);
    ASSERT_NE(add_exif_u32(&existing_group, existing_block, "exififd", 0x8832U,
                           500U, 3U),
              kInvalidEntryId);
    ASSERT_NE(add_exif_u32(&existing_group, existing_block, "exififd", 0x8833U,
                           100000U, 4U),
              kInvalidEntryId);
    ASSERT_NE(add_exif_u32(&existing_group, existing_block, "exififd", 0x8834U,
                           1U, 5U),
              kInvalidEntryId);
    ASSERT_NE(add_exif_u32(&existing_group, existing_block, "exififd", 0x8835U,
                           2U, 6U),
              kInvalidEntryId);
    const ExrCaptureTransferResult preserved
        = append_exr_capture_metadata(source, 2U, &existing_group);
    ASSERT_TRUE(preserved.append_ok);
    EXPECT_EQ(preserved.preserved_existing, 1U);
    const Entry* existing_type = find_exif_tag_in_ifd(existing_group, "exififd",
                                                      0x8830U);
    ASSERT_NE(existing_type, nullptr);
    EXPECT_EQ(existing_type->value.data.u64, 7U);
    const Entry* existing_speed = find_exif_tag_in_ifd(existing_group,
                                                       "exififd", 0x8833U);
    ASSERT_NE(existing_speed, nullptr);
    EXPECT_EQ(existing_speed->value.data.u64, 100000U);
    size_t sensitivity_type_count = 0U;
    size_t iso_speed_count        = 0U;
    for (const Entry& item : existing_group.entries()) {
        if (item.key.kind != MetaKeyKind::ExifTag) {
            continue;
        }
        const std::span<const std::byte> ifd = existing_group.arena().span(
            item.key.data.exif_tag.ifd);
        if (std::string_view(reinterpret_cast<const char*>(ifd.data()),
                             ifd.size())
            != "exififd") {
            continue;
        }
        if (item.key.data.exif_tag.tag == 0x8830U) {
            ++sensitivity_type_count;
        }
        if (item.key.data.exif_tag.tag == 0x8833U) {
            ++iso_speed_count;
        }
    }
    EXPECT_EQ(sensitivity_type_count, 1U);
    EXPECT_EQ(iso_speed_count, 1U);

    MetaStore threshold_source;
    const BlockId threshold_block = threshold_source.add_block(BlockInfo {});
    ASSERT_NE(threshold_block, kInvalidBlockId);
    add_exr_float_attribute(&threshold_source, threshold_block, 2U, "isoSpeed",
                            static_cast<float>(UINT16_MAX), 0U);
    MetaStore threshold_destination;
    const ExrCaptureTransferResult threshold_result
        = append_exr_capture_metadata(threshold_source, 2U,
                                      &threshold_destination);
    ASSERT_TRUE(threshold_result.append_ok);
    EXPECT_EQ(threshold_result.entries_added, 3U);
    ASSERT_NE(find_exif_tag(threshold_destination, 0x8830U), nullptr);
    ASSERT_NE(find_exif_tag(threshold_destination, 0x8833U), nullptr);
    EXPECT_EQ(find_exif_tag(threshold_destination, 0x8833U)->value.data.u64,
              UINT16_MAX);

    MetaStore out_of_range_source;
    const BlockId out_of_range_block = out_of_range_source.add_block(
        BlockInfo {});
    ASSERT_NE(out_of_range_block, kInvalidBlockId);
    add_exr_float_attribute(&out_of_range_source, out_of_range_block, 2U,
                            "isoSpeed", 4294967296.0F, 0U);
    MetaStore out_of_range_destination;
    const ExrCaptureTransferResult out_of_range_result
        = append_exr_capture_metadata(out_of_range_source, 2U,
                                      &out_of_range_destination);
    ASSERT_TRUE(out_of_range_result.append_ok);
    EXPECT_EQ(out_of_range_result.skipped_unrepresentable, 1U);
    EXPECT_EQ(find_exif_tag(out_of_range_destination, 0x8827U), nullptr);
}

TEST(ExrCaptureTransfer, PreservesOffsetAssociationAcrossNativeDateCollision)
{
    MetaStore store;
    const BlockId block = store.add_block(BlockInfo {});
    ASSERT_NE(block, kInvalidBlockId);
    add_exr_text_attribute(&store, block, 0U, "capDate", "2024:01:01 00:00:00",
                           0U);
    ASSERT_NE(add_exif_text(&store, block, "exififd", 0x9003U,
                            "2025:01:01 00:00:00", 1U),
              kInvalidEntryId);
    const EntryId offset_id = add_exif_text(&store, block, "exififd", 0x9011U,
                                            "+09:00", 2U);
    ASSERT_NE(offset_id, kInvalidEntryId);

    PrepareTransferRequest request;
    request.target_format = TransferTargetFormat::Exr;
    request.exr_mode      = TransferExrMode::Standard;
    std::vector<detail::ProjectionOutcome> outcomes(store.entries().size());
    ExrAdapterBatch batch;
    const ExrAdapterResult result
        = detail::project_exr_camera_attributes(store, request, outcomes,
                                                &batch);
    ASSERT_EQ(result.status, ExrAdapterStatus::Ok);
    ASSERT_EQ(batch.attributes.size(), 1U);
    EXPECT_NE(find_attr(batch, 0U, "capDate"), nullptr);
    EXPECT_EQ(find_attr(batch, 0U, "utcOffset"), nullptr);
    EXPECT_EQ(outcomes[offset_id], detail::ProjectionOutcome::Conflict);
}

TEST(ExrAdapter, RejectsOffsetWhenNativeDateCandidatesConflict)
{
    MetaStore store;
    const BlockId block = store.add_block(BlockInfo {});
    ASSERT_NE(block, kInvalidBlockId);
    const EntryId first_native_date_id
        = add_exr_text_attribute(&store, block, 0U, "capDate",
                                 "2025:01:01 00:00:00", 0U);
    const EntryId second_native_date_id
        = add_exr_text_attribute(&store, block, 0U, "capDate",
                                 "2024:01:01 00:00:00", 1U);
    ASSERT_NE(first_native_date_id, kInvalidEntryId);
    ASSERT_NE(second_native_date_id, kInvalidEntryId);
    const EntryId date_id   = add_exif_text(&store, block, "exififd", 0x9003U,
                                            "2025:01:01 00:00:00", 2U);
    const EntryId offset_id = add_exif_text(&store, block, "exififd", 0x9011U,
                                            "+09:00", 3U);
    ASSERT_NE(date_id, kInvalidEntryId);
    ASSERT_NE(offset_id, kInvalidEntryId);

    PrepareTransferRequest request;
    request.target_format = TransferTargetFormat::Exr;
    request.exr_mode      = TransferExrMode::Standard;
    std::vector<detail::ProjectionOutcome> outcomes(store.entries().size());
    ExrAdapterBatch batch;
    const ExrAdapterResult result
        = detail::project_exr_camera_attributes(store, request, outcomes,
                                                &batch);
    ASSERT_EQ(result.status, ExrAdapterStatus::Ok);
    EXPECT_NE(find_attr(batch, 0U, "capDate"), nullptr);
    EXPECT_EQ(find_attr(batch, 0U, "utcOffset"), nullptr);
    EXPECT_EQ(outcomes[date_id], detail::ProjectionOutcome::Conflict);
    EXPECT_EQ(outcomes[offset_id], detail::ProjectionOutcome::Conflict);
}

TEST(ExrAdapter, ProjectsAuthoredExifWithoutWireHintsThroughTypedPreparation)
{
    const MetadataAuthoringEntry entry {
        make_exif_tag_key_view("exififd", 0x829AU),
        make_value_view_urational(1U, 125U),
    };
    MetaStore store;
    ASSERT_TRUE(create_metadata_store(std::span(&entry, 1U), &store).ok());

    PrepareTransferRequest request;
    request.target_format = TransferTargetFormat::Exr;
    request.exr_mode      = TransferExrMode::Standard;
    PreparedTransferBundle bundle;
    const PrepareTransferResult prepared
        = prepare_metadata_for_target(store, request, &bundle);
    ASSERT_EQ(prepared.status, TransferStatus::Ok);
    ASSERT_EQ(bundle.blocks.size(), 1U);
    EXPECT_EQ(bundle.blocks[0].route, "exr:attribute-typed");

    ExrAdapterBatch batch;
    const ExrAdapterResult result = build_prepared_exr_attribute_batch(bundle,
                                                                       &batch);
    ASSERT_EQ(result.status, ExrAdapterStatus::Ok);
    ASSERT_EQ(batch.attributes.size(), 1U);
    EXPECT_EQ(batch.attributes[0].part_index, 0U);
    EXPECT_EQ(batch.attributes[0].name, "expTime");
    EXPECT_EQ(batch.attributes[0].type_name, "float");
    EXPECT_FLOAT_EQ(std::bit_cast<float>(read_u32le(batch.attributes[0].value)),
                    1.0F / 125.0F);
}

TEST(ExrAdapter, KeepsNonIsoSensitivityCompanionsUnclaimed)
{
    MetaStore store;
    const BlockId block = store.add_block(BlockInfo {});
    ASSERT_NE(block, kInvalidBlockId);
    ASSERT_NE(add_exif_u16(&store, block, "exififd", 0x8827U, 400U, 0U),
              kInvalidEntryId);
    ASSERT_NE(add_exif_u16(&store, block, "exififd", 0x8830U, 1U, 1U),
              kInvalidEntryId);
    const EntryId sos_id = add_exif_u32(&store, block, "exififd", 0x8831U, 400U,
                                        2U);
    ASSERT_NE(sos_id, kInvalidEntryId);
    PrepareTransferRequest request;
    request.target_format = TransferTargetFormat::Exr;
    request.exr_mode      = TransferExrMode::Standard;
    std::vector<detail::ProjectionOutcome> outcomes(store.entries().size());
    ExrAdapterBatch batch;
    const ExrAdapterResult result
        = detail::project_exr_camera_attributes(store, request, outcomes,
                                                &batch);
    ASSERT_EQ(result.status, ExrAdapterStatus::Ok);
    EXPECT_EQ(find_attr(batch, 0U, "isoSpeed"), nullptr);
    EXPECT_EQ(outcomes[0U], detail::ProjectionOutcome::Unmapped);
    EXPECT_EQ(outcomes[1U], detail::ProjectionOutcome::Unmapped);
    EXPECT_EQ(outcomes[sos_id], detail::ProjectionOutcome::Unmapped);
}

TEST(ExrAdapter, RejectsConflictingSensitivityCompanionForIsoProjection)
{
    MetaStore store;
    const BlockId block = store.add_block(BlockInfo {});
    ASSERT_NE(block, kInvalidBlockId);
    ASSERT_NE(add_exif_u16(&store, block, "exififd", 0x8827U, 100U, 0U),
              kInvalidEntryId);
    ASSERT_NE(add_exif_u16(&store, block, "exififd", 0x8830U, 3U, 1U),
              kInvalidEntryId);
    ASSERT_NE(add_exif_u32(&store, block, "exififd", 0x8833U, 100U, 2U),
              kInvalidEntryId);
    const EntryId sos_id = add_exif_u32(&store, block, "exififd", 0x8831U, 400U,
                                        3U);
    ASSERT_NE(sos_id, kInvalidEntryId);
    PrepareTransferRequest request;
    request.target_format = TransferTargetFormat::Exr;
    request.exr_mode      = TransferExrMode::Standard;
    std::vector<detail::ProjectionOutcome> outcomes(store.entries().size());
    ExrAdapterBatch batch;
    const ExrAdapterResult result
        = detail::project_exr_camera_attributes(store, request, outcomes,
                                                &batch);
    ASSERT_EQ(result.status, ExrAdapterStatus::Ok);
    EXPECT_EQ(find_attr(batch, 0U, "isoSpeed"), nullptr);
    EXPECT_EQ(outcomes[sos_id], detail::ProjectionOutcome::Unmapped);
}

TEST(ExrAdapter, RejectsExifInfinitySentinelAsRendererFocus)
{
    MetaStore store;
    const BlockId block = store.add_block(BlockInfo {});
    ASSERT_NE(block, kInvalidBlockId);
    const EntryId focus_id = add_exif_urational(&store, block, "exififd",
                                                0x9206U, UINT32_MAX, 1U, 0U);
    ASSERT_NE(focus_id, kInvalidEntryId);
    PrepareTransferRequest request;
    request.target_format                 = TransferTargetFormat::Exr;
    request.exr_mode                      = TransferExrMode::Standard;
    request.exr_subject_distance_is_focus = true;
    std::vector<detail::ProjectionOutcome> outcomes(store.entries().size());
    ExrAdapterBatch batch;
    const ExrAdapterResult result
        = detail::project_exr_camera_attributes(store, request, outcomes,
                                                &batch);
    ASSERT_EQ(result.status, ExrAdapterStatus::Ok);
    EXPECT_EQ(find_attr(batch, 0U, "focus"), nullptr);
    EXPECT_EQ(outcomes[focus_id], detail::ProjectionOutcome::Invalid);
}

TEST(ExrAdapter, RejectsWrongExplicitExifWireHintsAndCounts)
{
    for (uint32_t case_index = 0U; case_index < 2U; ++case_index) {
        MetaStore store;
        const BlockId block = store.add_block(BlockInfo {});
        ASSERT_NE(block, kInvalidBlockId);
        Entry exposure;
        exposure.key   = make_exif_tag_key(store.arena(), "exififd", 0x829AU);
        exposure.value = make_urational(1U, 125U);
        exposure.origin.block            = block;
        exposure.origin.wire_type.family = WireFamily::Tiff;
        exposure.origin.wire_type.code   = case_index == 0U ? 4U : 5U;
        exposure.origin.wire_count       = case_index == 0U ? 1U : 2U;
        const EntryId exposure_id        = store.add_entry(exposure);
        ASSERT_NE(exposure_id, kInvalidEntryId);

        PrepareTransferRequest request;
        request.target_format = TransferTargetFormat::Exr;
        request.exr_mode      = TransferExrMode::Standard;
        std::vector<detail::ProjectionOutcome> outcomes(store.entries().size());
        ExrAdapterBatch batch;
        const ExrAdapterResult result
            = detail::project_exr_camera_attributes(store, request, outcomes,
                                                    &batch);
        ASSERT_EQ(result.status, ExrAdapterStatus::Ok);
        EXPECT_EQ(find_attr(batch, 0U, "expTime"), nullptr);
        EXPECT_EQ(outcomes[exposure_id], detail::ProjectionOutcome::Invalid);
    }
}

TEST(ExrAdapter, LeavesLegacyStringBatchUnboundedByTypedLimit)
{
    PreparedTransferBundle bundle;
    bundle.target_format = TransferTargetFormat::Exr;
    for (size_t i = 0U; i < 4097U; ++i) {
        bundle.blocks.push_back(make_test_exr_string_block("Custom", "value"));
    }
    ExrAdapterBatch batch;
    const ExrAdapterResult result = build_prepared_exr_attribute_batch(bundle,
                                                                       &batch);
    ASSERT_EQ(result.status, ExrAdapterStatus::Ok);
    EXPECT_EQ(result.exported, 4097U);
    EXPECT_EQ(batch.attributes.size(), 4097U);
}

TEST(ExrAdapter, TypedPreparedBatchFailureLeavesOutputUntouched)
{
    PreparedTransferBundle bundle;
    bundle.target_format = TransferTargetFormat::Exr;
    std::array<std::byte, 4U> float_payload {};
    const uint32_t aperture_bits = std::bit_cast<uint32_t>(2.8F);
    float_payload[0] = std::byte { static_cast<uint8_t>(aperture_bits & 0xFFU) };
    float_payload[1]
        = std::byte { static_cast<uint8_t>((aperture_bits >> 8U) & 0xFFU) };
    float_payload[2]
        = std::byte { static_cast<uint8_t>((aperture_bits >> 16U) & 0xFFU) };
    float_payload[3]
        = std::byte { static_cast<uint8_t>((aperture_bits >> 24U) & 0xFFU) };
    bundle.blocks.push_back(
        make_test_exr_typed_block(4U, "aperture", "float", float_payload));
    bundle.blocks.push_back(
        make_test_exr_typed_block(4U, "channels", "int", float_payload));

    ExrAdapterBatch batch;
    ExrAdapterAttribute sentinel;
    sentinel.name      = "sentinel";
    sentinel.type_name = "string";
    sentinel.value     = { std::byte { 'x' } };
    batch.attributes.push_back(sentinel);
    const ExrAdapterResult result = build_prepared_exr_attribute_batch(bundle,
                                                                       &batch);
    EXPECT_EQ(result.status, ExrAdapterStatus::Unsupported);
    ASSERT_EQ(batch.attributes.size(), 1U);
    EXPECT_EQ(batch.attributes[0].name, "sentinel");
}

TEST(ExrAdapter, TypedPreparedBatchEnforcesAttributeLimit)
{
    PreparedTransferBundle bundle;
    bundle.target_format = TransferTargetFormat::Exr;
    const std::array<std::byte, 1U> value { std::byte { 'x' } };
    for (size_t i = 0U; i < 4097U; ++i) {
        bundle.blocks.push_back(
            make_test_exr_typed_block(0U, "custom", "string", value));
    }

    ExrAdapterBatch batch;
    ExrAdapterAttribute sentinel;
    sentinel.name      = "sentinel";
    sentinel.type_name = "string";
    sentinel.value     = { std::byte { 'y' } };
    batch.attributes.push_back(sentinel);
    const ExrAdapterResult result = build_prepared_exr_attribute_batch(bundle,
                                                                       &batch);
    EXPECT_EQ(result.status, ExrAdapterStatus::Unsupported);
    EXPECT_EQ(result.message, "prepared exr attribute count exceeds limit");
    ASSERT_EQ(batch.attributes.size(), 1U);
    EXPECT_EQ(batch.attributes[0].name, "sentinel");
}

}  // namespace openmeta
