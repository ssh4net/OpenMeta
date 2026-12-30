// SPDX-License-Identifier: Apache-2.0

#include "custom_xmp_test_fixture.h"
#include "metadata_container_test_fixture.h"
#include "../src/openmeta/crt_file_compat.h"
#include "openmeta/container_scan.h"
#include "openmeta/meta_edit.h"
#include "openmeta/meta_flags.h"
#include "openmeta/meta_key.h"
#include "openmeta/meta_value.h"
#include "openmeta/metadata_authoring.h"
#include "openmeta/metadata_reconcile.h"
#include "openmeta/metadata_transfer.h"
#include "openmeta/xmp_decode.h"
#include "openmeta/xmp_dump.h"
#include "openmeta/xmp_structure.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#if defined(_WIN32)
#    include <process.h>
#else
#    include <unistd.h>
#endif

namespace {
using Bytes = std::vector<std::byte>;

static constexpr std::array<std::byte, 4U> kJp2Signature = {
    std::byte { 0x0DU },
    std::byte { 0x0AU },
    std::byte { 0x87U },
    std::byte { 0x0AU },
};
static constexpr std::array<std::byte, 5U> kJp2FreePayload = {
    std::byte { 'j' }, std::byte { 'p' }, std::byte { '2' },
    std::byte { 'k' }, std::byte { 'p' },
};
// This sentinel is only for byte-preservation checks; it is not a codec stream.
static constexpr std::array<std::byte, 12U> kSyntheticJp2Codestream = {
    std::byte { 0xFFU }, std::byte { 0x4FU }, std::byte { 0xFFU },
    std::byte { 0x51U }, std::byte { 0x10U }, std::byte { 0x20U },
    std::byte { 0x30U }, std::byte { 0x40U }, std::byte { 0x50U },
    std::byte { 0x60U }, std::byte { 0x70U }, std::byte { 0x80U },
};
static constexpr std::array<std::byte, 5U> kBmffFreePayload = {
    std::byte { 'b' }, std::byte { 'm' }, std::byte { 'f' },
    std::byte { 'k' }, std::byte { 'p' },
};
static constexpr std::array<std::byte, 8U> kSyntheticBmffMedia = {
    std::byte { 0x11U }, std::byte { 0x22U }, std::byte { 0x33U },
    std::byte { 0x44U }, std::byte { 0x55U }, std::byte { 0x66U },
    std::byte { 0x77U }, std::byte { 0x88U },
};

static void
append_u16_be(Bytes* output, uint16_t value)
{
    output->push_back(static_cast<std::byte>((value >> 8U) & 0xFFU));
    output->push_back(static_cast<std::byte>(value & 0xFFU));
}

static void
append_u32_be(Bytes* output, uint32_t value)
{
    output->push_back(static_cast<std::byte>((value >> 24U) & 0xFFU));
    output->push_back(static_cast<std::byte>((value >> 16U) & 0xFFU));
    output->push_back(static_cast<std::byte>((value >> 8U) & 0xFFU));
    output->push_back(static_cast<std::byte>(value & 0xFFU));
}

static void
append_box(Bytes* output, uint32_t type, std::span<const std::byte> payload)
{
    append_u32_be(output, static_cast<uint32_t>(8U + payload.size()));
    append_u32_be(output, type);
    output->insert(output->end(), payload.begin(), payload.end());
}

struct BoxView final {
    uint32_t type = 0U;
    std::span<const std::byte> raw;
    std::span<const std::byte> payload;
};

static bool
read_u32_be(std::span<const std::byte> bytes, size_t offset,
            uint32_t* value) noexcept
{
    if (value == nullptr || offset > bytes.size()
        || bytes.size() - offset < 4U) {
        return false;
    }
    *value
        = (static_cast<uint32_t>(std::to_integer<uint8_t>(bytes[offset]))
           << 24U)
          | (static_cast<uint32_t>(std::to_integer<uint8_t>(bytes[offset + 1U]))
             << 16U)
          | (static_cast<uint32_t>(std::to_integer<uint8_t>(bytes[offset + 2U]))
             << 8U)
          | static_cast<uint32_t>(std::to_integer<uint8_t>(bytes[offset + 3U]));
    return true;
}

static bool
read_u64_be(std::span<const std::byte> bytes, size_t offset,
            uint64_t* value) noexcept
{
    if (value == nullptr || offset > bytes.size()
        || bytes.size() - offset < 8U) {
        return false;
    }
    uint64_t decoded = 0U;
    for (size_t i = 0U; i < 8U; ++i) {
        decoded = (decoded << 8U) | std::to_integer<uint8_t>(bytes[offset + i]);
    }
    *value = decoded;
    return true;
}

static bool
read_top_level_box(std::span<const std::byte> bytes, size_t offset,
                   BoxView* result, size_t* next_offset) noexcept
{
    if (result == nullptr || next_offset == nullptr || offset > bytes.size()
        || bytes.size() - offset < 8U) {
        return false;
    }

    uint32_t short_size = 0U;
    uint32_t type       = 0U;
    if (!read_u32_be(bytes, offset, &short_size)
        || !read_u32_be(bytes, offset + 4U, &type)) {
        return false;
    }

    uint64_t box_size   = short_size;
    size_t header_size  = 8U;
    const size_t remain = bytes.size() - offset;
    if (short_size == 1U) {
        if (remain < 16U || !read_u64_be(bytes, offset + 8U, &box_size)) {
            return false;
        }
        header_size = 16U;
    } else if (short_size == 0U) {
        box_size = static_cast<uint64_t>(remain);
    }

    if (box_size < header_size || box_size > static_cast<uint64_t>(remain)) {
        return false;
    }
    const size_t checked_size = static_cast<size_t>(box_size);
    result->type              = type;
    result->raw               = bytes.subspan(offset, checked_size);
    result->payload           = bytes.subspan(offset + header_size,
                                              checked_size - header_size);
    *next_offset              = offset + checked_size;
    return true;
}

static bool
find_top_level_box(std::span<const std::byte> bytes, uint32_t type,
                   uint32_t occurrence, BoxView* result) noexcept
{
    if (result == nullptr) {
        return false;
    }
    size_t offset = 0U;
    uint32_t seen = 0U;
    while (offset < bytes.size()) {
        BoxView box;
        size_t next_offset = 0U;
        if (!read_top_level_box(bytes, offset, &box, &next_offset)) {
            return false;
        }
        if (box.type == type) {
            if (seen == occurrence) {
                *result = box;
                return true;
            }
            seen += 1U;
        }
        offset = next_offset;
    }
    return false;
}

static bool
same_bytes(std::span<const std::byte> left,
           std::span<const std::byte> right) noexcept
{
    if (left.size() != right.size()) {
        return false;
    }
    for (size_t i = 0U; i < left.size(); ++i) {
        if (left[i] != right[i]) {
            return false;
        }
    }
    return true;
}

struct Jp2Fixture final {
    Bytes bytes;
    uint32_t brand = 0U;
};

static Jp2Fixture
make_jp2_fixture(uint32_t brand)
{
    Jp2Fixture fixture;
    fixture.brand = brand;

    append_box(&fixture.bytes, openmeta::fourcc('j', 'P', ' ', ' '),
               kJp2Signature);

    Bytes ftyp_payload;
    append_u32_be(&ftyp_payload, brand);
    append_u32_be(&ftyp_payload, 0U);
    append_u32_be(&ftyp_payload, brand);
    append_box(&fixture.bytes, openmeta::fourcc('f', 't', 'y', 'p'),
               ftyp_payload);

    Bytes ihdr_payload;
    append_u32_be(&ihdr_payload, 1U);
    append_u32_be(&ihdr_payload, 1U);
    append_u16_be(&ihdr_payload, 1U);
    ihdr_payload.push_back(std::byte { 7U });
    ihdr_payload.push_back(std::byte { 7U });
    ihdr_payload.push_back(std::byte { 0U });
    ihdr_payload.push_back(std::byte { 0U });
    Bytes jp2h_payload;
    append_box(&jp2h_payload, openmeta::fourcc('i', 'h', 'd', 'r'),
               ihdr_payload);
    append_box(&fixture.bytes, openmeta::fourcc('j', 'p', '2', 'h'),
               jp2h_payload);
    append_box(&fixture.bytes, openmeta::fourcc('f', 'r', 'e', 'e'),
               kJp2FreePayload);
    append_box(&fixture.bytes, openmeta::fourcc('j', 'p', '2', 'c'),
               kSyntheticJp2Codestream);
    return fixture;
}

enum class BmffFixtureBrand : uint8_t { Heif, Avif, Cr3 };

struct BmffFixture final {
    Bytes bytes;
    uint32_t major_brand = 0U;
    std::array<uint32_t, 2U> compatible_brands {};
};

static BmffFixture
make_bmff_fixture(BmffFixtureBrand brand)
{
    BmffFixture fixture;
    switch (brand) {
    case BmffFixtureBrand::Heif:
        fixture.major_brand       = openmeta::fourcc('h', 'e', 'i', 'c');
        fixture.compatible_brands = { openmeta::fourcc('m', 'i', 'f', '1'),
                                      fixture.major_brand };
        break;
    case BmffFixtureBrand::Avif:
        fixture.major_brand       = openmeta::fourcc('a', 'v', 'i', 'f');
        fixture.compatible_brands = { openmeta::fourcc('m', 'i', 'f', '1'),
                                      fixture.major_brand };
        break;
    case BmffFixtureBrand::Cr3:
        fixture.major_brand       = openmeta::fourcc('c', 'r', 'x', ' ');
        fixture.compatible_brands = { fixture.major_brand,
                                      openmeta::fourcc('C', 'R', '3', ' ') };
        break;
    }

    Bytes ftyp_payload;
    append_u32_be(&ftyp_payload, fixture.major_brand);
    append_u32_be(&ftyp_payload, 0U);
    for (uint32_t compatible_brand : fixture.compatible_brands) {
        append_u32_be(&ftyp_payload, compatible_brand);
    }
    append_box(&fixture.bytes, openmeta::fourcc('f', 't', 'y', 'p'),
               ftyp_payload);
    append_box(&fixture.bytes, openmeta::fourcc('f', 'r', 'e', 'e'),
               kBmffFreePayload);
    append_box(&fixture.bytes, openmeta::fourcc('m', 'd', 'a', 't'),
               kSyntheticBmffMedia);
    return fixture;
}

static constexpr std::string_view kDcNamespace
    = "http://purl.org/dc/elements/1.1/";
static constexpr std::string_view kTitleXmp       = "Title from XMP";
static constexpr std::string_view kDescriptionXmp = "Description from XMP";
static constexpr std::string_view kCreatorXmp     = "Creator from XMP";
static constexpr std::string_view kRightsXmp      = "Rights from XMP";
static constexpr std::string_view kFrenchTitle    = "Titre fran\xC3\xA7"
                                                    "ais";
static constexpr std::string_view kFrenchDescription
    = "Description fran\xC3\xA7"
      "aise";
static constexpr std::string_view kFrenchRights = "Droits fran\xC3\xA7"
                                                  "ais";

static openmeta::MetadataAuthoringEntry
make_xmp_text_entry(std::string_view schema, std::string_view path,
                    std::string_view text)
{
    openmeta::MetadataAuthoringEntry entry;
    entry.key   = openmeta::make_xmp_property_key_view(schema, path);
    entry.value = openmeta::make_value_view_text(text,
                                                 openmeta::TextEncoding::Utf8);
    return entry;
}

static openmeta::MetadataAuthoringEntry
make_iptc_text_entry(uint16_t record, uint16_t dataset, std::string_view text)
{
    openmeta::MetadataAuthoringEntry entry;
    entry.key   = openmeta::make_iptc_dataset_key_view(record, dataset);
    entry.value = openmeta::make_value_view_text(text,
                                                 openmeta::TextEncoding::Ascii);
    return entry;
}

static openmeta::MetadataAuthoringEntry
make_exif_text_entry(std::string_view ifd, uint16_t tag, std::string_view text)
{
    openmeta::MetadataAuthoringEntry entry;
    entry.key   = openmeta::make_exif_tag_key_view(ifd, tag);
    entry.value = openmeta::make_value_view_text(text,
                                                 openmeta::TextEncoding::Ascii);
    return entry;
}

static openmeta::MetadataAuthoringEntry
make_exif_value_entry(std::string_view ifd, uint16_t tag,
                      openmeta::MetaValueView value)
{
    openmeta::MetadataAuthoringEntry entry;
    entry.key   = openmeta::make_exif_tag_key_view(ifd, tag);
    entry.value = value;
    return entry;
}

static openmeta::MetadataAuthoringResult
make_reconcile_source(openmeta::MetaStore* store)
{
    std::vector<openmeta::MetadataAuthoringEntry> entries
        = openmeta::custom_xmp_test::initial_entries();
    entries.reserve(entries.size() + 20U);
    entries.push_back(make_xmp_text_entry(kDcNamespace,
                                          "title[@xml:lang=x-default]",
                                          kTitleXmp));
    entries.push_back(make_xmp_text_entry(kDcNamespace,
                                          "title[@xml:lang=fr-FR]",
                                          kFrenchTitle));
    entries.push_back(make_xmp_text_entry(kDcNamespace,
                                          "description[@xml:lang=x-default]",
                                          kDescriptionXmp));
    entries.push_back(make_xmp_text_entry(kDcNamespace,
                                          "description[@xml:lang=fr-FR]",
                                          kFrenchDescription));
    entries.push_back(
        make_xmp_text_entry(kDcNamespace, "creator[1]", kCreatorXmp));
    entries.push_back(
        make_xmp_text_entry(kDcNamespace, "subject[1]", "keyword-one"));
    entries.push_back(
        make_xmp_text_entry(kDcNamespace, "subject[2]", "keyword-two"));
    entries.push_back(make_xmp_text_entry(kDcNamespace,
                                          "rights[@xml:lang=x-default]",
                                          kRightsXmp));
    entries.push_back(make_xmp_text_entry(kDcNamespace,
                                          "rights[@xml:lang=fr-FR]",
                                          kFrenchRights));

    entries.push_back(make_iptc_text_entry(2U, 5U, "Title from IPTC"));
    entries.push_back(make_iptc_text_entry(2U, 120U, "Description from IPTC"));
    entries.push_back(make_iptc_text_entry(2U, 80U, "Creator from IPTC"));
    entries.push_back(make_iptc_text_entry(2U, 25U, "keyword-two"));
    entries.push_back(make_iptc_text_entry(2U, 25U, "keyword-one"));
    entries.push_back(make_iptc_text_entry(2U, 116U, "Rights from IPTC"));

    entries.push_back(
        make_exif_text_entry("ifd0", 0x010EU, "Description from EXIF"));
    entries.push_back(
        make_exif_text_entry("ifd0", 0x013BU, "Creator from EXIF"));
    entries.push_back(
        make_exif_text_entry("ifd0", 0x8298U, "Rights from EXIF"));

    return openmeta::create_metadata_store(entries, store);
}

static std::string_view
entry_text(const openmeta::MetaStore& store,
           const openmeta::Entry& entry) noexcept
{
    if (entry.value.kind != openmeta::MetaValueKind::Text
        && entry.value.kind != openmeta::MetaValueKind::Bytes) {
        return {};
    }
    const std::span<const std::byte> bytes = store.arena().span(
        entry.value.data.span);
    std::string_view text(reinterpret_cast<const char*>(bytes.data()),
                          bytes.size());
    while (!text.empty() && text.back() == '\0') {
        text.remove_suffix(1U);
    }
    return text;
}

static bool
has_text(const openmeta::MetaStore& store, openmeta::MetaKeyView key,
         std::string_view expected) noexcept
{
    const std::span<const openmeta::EntryId> found = store.find_all(key);
    for (openmeta::EntryId id : found) {
        if (id < store.entries().size()
            && entry_text(store, store.entry(id)) == expected) {
            return true;
        }
    }
    return false;
}

static void
expect_unique_exif_scalar(const openmeta::MetaStore& store,
                          std::string_view ifd, uint16_t tag, uint64_t expected)
{
    const std::span<const openmeta::EntryId> found = store.find_all(
        openmeta::make_exif_tag_key_view(ifd, tag));
    const openmeta::Entry* active = nullptr;
    uint32_t active_count         = 0U;
    for (openmeta::EntryId id : found) {
        if (id >= store.entries().size()) {
            continue;
        }
        const openmeta::Entry& entry = store.entry(id);
        if (openmeta::any(entry.flags, openmeta::EntryFlags::Deleted)) {
            continue;
        }
        active = &entry;
        ++active_count;
    }
    ASSERT_EQ(active_count, 1U) << ifd << ":" << tag;
    ASSERT_NE(active, nullptr);
    ASSERT_EQ(active->value.kind, openmeta::MetaValueKind::Scalar);
    EXPECT_EQ(active->value.data.u64, expected);
}

static bool
has_xmp_path(const openmeta::MetaStore& store, std::string_view schema,
             std::string_view path) noexcept
{
    const std::span<const openmeta::EntryId> found = store.find_all(
        openmeta::make_xmp_property_key_view(schema, path));
    for (openmeta::EntryId id : found) {
        if (id < store.entries().size()
            && !openmeta::any(store.entry(id).flags,
                              openmeta::EntryFlags::Deleted)) {
            return true;
        }
    }
    return false;
}

static openmeta::MetadataAuthoringResult
make_source_scope_raster_store(openmeta::MetaStore* store)
{
    static constexpr std::string_view kTiffNs = "http://ns.adobe.com/tiff/1.0/";
    static constexpr std::string_view kExifNs = "http://ns.adobe.com/exif/1.0/";
    static constexpr std::array<uint16_t, 3U> kAuxiliaryBits = {
        16U,
        16U,
        16U,
    };

    std::vector<openmeta::MetadataAuthoringEntry> entries;
    entries.reserve(24U);
    entries.push_back(
        make_exif_value_entry("ifd0", 0x0100U,
                              openmeta::make_value_view_u32(640U)));
    entries.push_back(
        make_exif_value_entry("ifd0", 0x0101U,
                              openmeta::make_value_view_u32(480U)));
    entries.push_back(make_exif_value_entry("ifd0", 0x0102U,
                                            openmeta::make_value_view_u16(8U)));
    entries.push_back(make_exif_value_entry("ifd0", 0x0103U,
                                            openmeta::make_value_view_u16(7U)));
    entries.push_back(make_exif_value_entry("ifd0", 0x0115U,
                                            openmeta::make_value_view_u16(1U)));

    entries.push_back(
        make_exif_value_entry("ifd1", 0x0100U,
                              openmeta::make_value_view_u32(539U)));
    entries.push_back(
        make_exif_value_entry("ifd1", 0x0101U,
                              openmeta::make_value_view_u32(356U)));
    entries.push_back(make_exif_value_entry(
        "ifd1", 0x0102U,
        openmeta::make_value_view_array(
            openmeta::MetaElementType::U16,
            std::as_bytes(std::span<const uint16_t>(kAuxiliaryBits.data(),
                                                    kAuxiliaryBits.size())),
            static_cast<uint32_t>(kAuxiliaryBits.size()))));
    entries.push_back(make_exif_value_entry("ifd1", 0x0103U,
                                            openmeta::make_value_view_u16(6U)));
    entries.push_back(make_exif_value_entry("ifd1", 0x0115U,
                                            openmeta::make_value_view_u16(3U)));
    entries.push_back(
        make_exif_text_entry("ifd1", 0x010EU, "Source preview"));
    entries.push_back(
        make_exif_text_entry("subifd0", 0x010EU, "Source auxiliary image"));
    entries.push_back(make_exif_text_entry("ifd0", 0x010FU, "Canon Synthetic"));
    entries.push_back(
        make_exif_text_entry("ifd0", 0x9003U, "2024:01:02 03:04:05"));
    entries.push_back(
        make_exif_text_entry("exififd", 0x9003U, "2024:01:02 03:04:05"));

    entries.push_back(make_xmp_text_entry(kTiffNs, "ImageWidth", "539"));
    entries.push_back(make_xmp_text_entry(kTiffNs, "ImageHeight", "356"));
    entries.push_back(make_xmp_text_entry(kTiffNs, "BitsPerSample", "16"));
    entries.push_back(
        make_xmp_text_entry(kTiffNs, "Compression", "JPEG (old-style)"));
    entries.push_back(make_xmp_text_entry(kExifNs, "ExifImageWidth", "539"));
    entries.push_back(make_xmp_text_entry(kExifNs, "ExifImageHeight", "356"));
    openmeta::MetadataAuthoringOptions options;
    options.validate = false;  // Include the decoded TIFF/EP date alias in IFD0.
    return openmeta::create_metadata_store(entries, store, options);
}

static Bytes
make_jpeg_target_with_sof(uint16_t width, uint16_t height)
{
    openmeta::container_test::JpegFixture fixture
        = openmeta::container_test::make_jpeg_fixture();
    const std::array<std::byte, 13U> sof = {
        std::byte { 0xFFU },
        std::byte { 0xC0U },
        std::byte { 0x00U },
        std::byte { 0x0BU },
        std::byte { 0x08U },
        static_cast<std::byte>((height >> 8U) & 0xFFU),
        static_cast<std::byte>(height & 0xFFU),
        static_cast<std::byte>((width >> 8U) & 0xFFU),
        static_cast<std::byte>(width & 0xFFU),
        std::byte { 0x01U },
        std::byte { 0x01U },
        std::byte { 0x11U },
        std::byte { 0x00U },
    };
    fixture.bytes.insert(fixture.bytes.begin()
                             + static_cast<std::ptrdiff_t>(fixture.scan_offset),
                         sof.begin(), sof.end());
    return std::move(fixture.bytes);
}

static uint32_t
count_text(const openmeta::MetaStore& store, openmeta::MetaKeyView key,
           std::string_view expected) noexcept
{
    uint32_t count                                 = 0U;
    const std::span<const openmeta::EntryId> found = store.find_all(key);
    for (openmeta::EntryId id : found) {
        if (id < store.entries().size()
            && entry_text(store, store.entry(id)) == expected) {
            ++count;
        }
    }
    return count;
}

static void
expect_custom_xmp_tree(const openmeta::MetaStore& store,
                       bool rdf_array_indices_compacted = false)
{
    using openmeta::XmpContainerKind;
    const std::array<std::pair<std::string_view, XmpContainerKind>, 6U> nodes = {
        std::pair { "Record", XmpContainerKind::Struct },
        std::pair { "Record/Values", XmpContainerKind::Bag },
        std::pair { "Record/Steps", XmpContainerKind::Seq },
        std::pair { "Record/Labels", XmpContainerKind::LangAlt },
        std::pair { "Record/EmptyStruct", XmpContainerKind::Struct },
        std::pair { "Record/EmptyBag", XmpContainerKind::Bag },
    };
    for (const auto& node : nodes) {
        const std::span<const openmeta::EntryId> found = store.find_all(
            openmeta::make_xmp_property_key_view(
                openmeta::custom_xmp_test::kSchema, node.first));
        ASSERT_EQ(found.size(), 1U) << node.first;
        ASSERT_LT(found.front(), store.entries().size());
        EXPECT_EQ(openmeta::xmp_container_kind(store.entry(found.front())),
                  node.second)
            << node.first;
    }
    EXPECT_TRUE(
        has_text(store,
                 openmeta::make_xmp_property_key_view(
                     openmeta::custom_xmp_test::kSchema, "Record/Title"),
                 "old"));
    if (rdf_array_indices_compacted) {
        EXPECT_TRUE(has_text(store,
                             openmeta::make_xmp_property_key_view(
                                 openmeta::custom_xmp_test::kSchema,
                                 "Record/Values[1]"),
                             "one"));
        EXPECT_TRUE(has_text(store,
                             openmeta::make_xmp_property_key_view(
                                 openmeta::custom_xmp_test::kSchema,
                                 "Record/Values[2]"),
                             "three"));
        EXPECT_TRUE(has_text(store,
                             openmeta::make_xmp_property_key_view(
                                 openmeta::custom_xmp_test::kSchema,
                                 "Record/Values[3]"),
                             "ten"));
    } else {
        EXPECT_TRUE(has_text(store,
                             openmeta::make_xmp_property_key_view(
                                 openmeta::custom_xmp_test::kSchema,
                                 "Record/Values[1]"),
                             "one"));
        EXPECT_TRUE(has_text(store,
                             openmeta::make_xmp_property_key_view(
                                 openmeta::custom_xmp_test::kSchema,
                                 "Record/Values[3]"),
                             "three"));
        EXPECT_TRUE(has_text(store,
                             openmeta::make_xmp_property_key_view(
                                 openmeta::custom_xmp_test::kSchema,
                                 "Record/Values[10]"),
                             "ten"));
    }
    EXPECT_TRUE(has_text(
        store,
        openmeta::make_xmp_property_key_view(openmeta::custom_xmp_test::kSchema,
                                             "Record/Labels[@xml:lang=en-US]"),
        "English label"));
}

static void
expect_xmp_descriptive_values(const openmeta::MetaStore& store)
{
    EXPECT_TRUE(has_text(store,
                         openmeta::make_xmp_property_key_view(
                             kDcNamespace, "title[@xml:lang=x-default]"),
                         kTitleXmp));
    EXPECT_TRUE(has_text(store,
                         openmeta::make_xmp_property_key_view(
                             kDcNamespace, "description[@xml:lang=x-default]"),
                         kDescriptionXmp));
    EXPECT_TRUE(has_text(store,
                         openmeta::make_xmp_property_key_view(kDcNamespace,
                                                              "creator[1]"),
                         kCreatorXmp));
    EXPECT_EQ(count_text(store,
                         openmeta::make_xmp_property_key_view(kDcNamespace,
                                                              "subject[1]"),
                         "keyword-one"),
              1U);
    EXPECT_EQ(count_text(store,
                         openmeta::make_xmp_property_key_view(kDcNamespace,
                                                              "subject[2]"),
                         "keyword-two"),
              1U);
    EXPECT_TRUE(has_text(store,
                         openmeta::make_xmp_property_key_view(
                             kDcNamespace, "rights[@xml:lang=x-default]"),
                         kRightsXmp));
    EXPECT_TRUE(
        has_text(store,
                 openmeta::make_xmp_property_key_view(kDcNamespace,
                                                      "title[@xml:lang=fr-FR]"),
                 kFrenchTitle));
    EXPECT_TRUE(has_text(store,
                         openmeta::make_xmp_property_key_view(
                             kDcNamespace, "description[@xml:lang=fr-FR]"),
                         kFrenchDescription));
    EXPECT_TRUE(has_text(store,
                         openmeta::make_xmp_property_key_view(
                             kDcNamespace, "rights[@xml:lang=fr-FR]"),
                         kFrenchRights));
}

static void
expect_exif_descriptive_values(const openmeta::MetaStore& store)
{
    EXPECT_TRUE(has_text(store,
                         openmeta::make_exif_tag_key_view("ifd0", 0x010EU),
                         kDescriptionXmp));
    EXPECT_TRUE(has_text(store,
                         openmeta::make_exif_tag_key_view("ifd0", 0x013BU),
                         kCreatorXmp));
    EXPECT_TRUE(has_text(store,
                         openmeta::make_exif_tag_key_view("ifd0", 0x8298U),
                         kRightsXmp));
}

static void
expect_iptc_descriptive_values(const openmeta::MetaStore& store)
{
    EXPECT_TRUE(has_text(store, openmeta::make_iptc_dataset_key_view(2U, 5U),
                         kTitleXmp));
    EXPECT_TRUE(has_text(store, openmeta::make_iptc_dataset_key_view(2U, 120U),
                         kDescriptionXmp));
    EXPECT_TRUE(has_text(store, openmeta::make_iptc_dataset_key_view(2U, 80U),
                         kCreatorXmp));
    EXPECT_TRUE(has_text(store, openmeta::make_iptc_dataset_key_view(2U, 25U),
                         "keyword-one"));
    EXPECT_TRUE(has_text(store, openmeta::make_iptc_dataset_key_view(2U, 25U),
                         "keyword-two"));
    EXPECT_TRUE(has_text(store, openmeta::make_iptc_dataset_key_view(2U, 116U),
                         kRightsXmp));
}

enum class CarrierKind : uint8_t {
    Jpeg,
    BigTiff,
    Png,
    Webp,
    Jp2,
    Jph,
    Heif,
    Avif,
    Cr3
};

struct CarrierCase final {
    const char* name;
    CarrierKind kind;
    openmeta::TransferTargetFormat format;
    bool carries_iptc;
};

static constexpr std::array<CarrierCase, 9U> kCarrierCases = {
    CarrierCase { "jpeg", CarrierKind::Jpeg,
                  openmeta::TransferTargetFormat::Jpeg, true },
    CarrierCase { "bigtiff", CarrierKind::BigTiff,
                  openmeta::TransferTargetFormat::Tiff, true },
    CarrierCase { "png", CarrierKind::Png, openmeta::TransferTargetFormat::Png,
                  false },
    CarrierCase { "webp", CarrierKind::Webp,
                  openmeta::TransferTargetFormat::Webp, false },
    CarrierCase { "jp2", CarrierKind::Jp2, openmeta::TransferTargetFormat::Jp2,
                  false },
    CarrierCase { "jph", CarrierKind::Jph, openmeta::TransferTargetFormat::Jp2,
                  false },
    CarrierCase { "heif", CarrierKind::Heif,
                  openmeta::TransferTargetFormat::Heif, false },
    CarrierCase { "avif", CarrierKind::Avif,
                  openmeta::TransferTargetFormat::Avif, false },
    CarrierCase { "cr3", CarrierKind::Cr3, openmeta::TransferTargetFormat::Cr3,
                  false },
};

static bool
make_carrier_target(CarrierKind kind, Bytes* output)
{
    if (output == nullptr) {
        return false;
    }
    switch (kind) {
    case CarrierKind::Jpeg: {
        openmeta::container_test::JpegFixture fixture
            = openmeta::container_test::make_jpeg_fixture();
        *output = std::move(fixture.bytes);
        return true;
    }
    case CarrierKind::BigTiff:
        *output = openmeta::container_test::make_tiff_fixture(
            { true, true, false });
        return true;
    case CarrierKind::Png:
        *output = openmeta::container_test::make_png_fixture();
        return true;
    case CarrierKind::Webp:
        *output = openmeta::container_test::make_webp_fixture();
        return true;
    case CarrierKind::Jp2:
        *output = make_jp2_fixture(openmeta::fourcc('j', 'p', '2', ' ')).bytes;
        return true;
    case CarrierKind::Jph:
        *output = make_jp2_fixture(openmeta::fourcc('j', 'p', 'h', ' ')).bytes;
        return true;
    case CarrierKind::Heif:
        *output = make_bmff_fixture(BmffFixtureBrand::Heif).bytes;
        return true;
    case CarrierKind::Avif:
        *output = make_bmff_fixture(BmffFixtureBrand::Avif).bytes;
        return true;
    case CarrierKind::Cr3:
        *output = make_bmff_fixture(BmffFixtureBrand::Cr3).bytes;
        return true;
    }
    return false;
}

static std::array<uint32_t, 3U>
expected_brand_fields(CarrierKind kind) noexcept
{
    switch (kind) {
    case CarrierKind::Jpeg:
    case CarrierKind::BigTiff:
    case CarrierKind::Png:
    case CarrierKind::Webp: return {};
    case CarrierKind::Jp2: {
        const uint32_t jp2 = openmeta::fourcc('j', 'p', '2', ' ');
        return { jp2, jp2, 0U };
    }
    case CarrierKind::Jph: {
        const uint32_t jph = openmeta::fourcc('j', 'p', 'h', ' ');
        return { jph, jph, 0U };
    }
    case CarrierKind::Heif: {
        const uint32_t heic = openmeta::fourcc('h', 'e', 'i', 'c');
        return { heic, openmeta::fourcc('m', 'i', 'f', '1'), heic };
    }
    case CarrierKind::Avif: {
        const uint32_t avif = openmeta::fourcc('a', 'v', 'i', 'f');
        return { avif, openmeta::fourcc('m', 'i', 'f', '1'), avif };
    }
    case CarrierKind::Cr3: {
        const uint32_t crx = openmeta::fourcc('c', 'r', 'x', ' ');
        return { crx, crx, openmeta::fourcc('C', 'R', '3', ' ') };
    }
    }
    return {};
}

static void
expect_carrier_brand(CarrierKind kind, std::span<const std::byte> bytes)
{
    if (kind != CarrierKind::Jp2 && kind != CarrierKind::Jph
        && kind != CarrierKind::Heif && kind != CarrierKind::Avif
        && kind != CarrierKind::Cr3) {
        return;
    }
    BoxView ftyp;
    ASSERT_TRUE(find_top_level_box(bytes, openmeta::fourcc('f', 't', 'y', 'p'),
                                   0U, &ftyp));
    const std::array<uint32_t, 3U> expected = expected_brand_fields(kind);
    uint32_t major_brand                    = 0U;
    uint32_t compatible_brand0              = 0U;
    ASSERT_TRUE(read_u32_be(ftyp.payload, 0U, &major_brand));
    ASSERT_TRUE(read_u32_be(ftyp.payload, 8U, &compatible_brand0));
    EXPECT_EQ(major_brand, expected[0U]);
    EXPECT_EQ(compatible_brand0, expected[1U]);
    if (kind == CarrierKind::Heif || kind == CarrierKind::Avif
        || kind == CarrierKind::Cr3) {
        uint32_t compatible_brand1 = 0U;
        ASSERT_TRUE(read_u32_be(ftyp.payload, 12U, &compatible_brand1));
        EXPECT_EQ(compatible_brand1, expected[2U]);
    }
}

static bool
read_u16_be(std::span<const std::byte> bytes, size_t offset,
            uint16_t* value) noexcept
{
    if (value == nullptr || offset > bytes.size()
        || bytes.size() - offset < 2U) {
        return false;
    }
    *value = static_cast<uint16_t>(
        (static_cast<uint16_t>(std::to_integer<uint8_t>(bytes[offset])) << 8U)
        | static_cast<uint16_t>(std::to_integer<uint8_t>(bytes[offset + 1U])));
    return true;
}

struct SegmentView final {
    std::span<const std::byte> raw;
    std::span<const std::byte> payload;
};

static bool
read_jpeg_segment(std::span<const std::byte> bytes, size_t offset,
                  uint8_t* marker, SegmentView* view,
                  size_t* next_offset) noexcept
{
    if (marker == nullptr || view == nullptr || next_offset == nullptr
        || offset > bytes.size() || bytes.size() - offset < 2U
        || bytes[offset] != std::byte { 0xFFU }) {
        return false;
    }
    const size_t start = offset;
    while (offset < bytes.size() && bytes[offset] == std::byte { 0xFFU }) {
        ++offset;
    }
    if (offset == bytes.size()) {
        return false;
    }
    *marker = std::to_integer<uint8_t>(bytes[offset]);
    ++offset;
    if (*marker == 0xD8U || *marker == 0xD9U || *marker == 0x01U
        || (*marker >= 0xD0U && *marker <= 0xD7U)) {
        view->raw     = bytes.subspan(start, offset - start);
        view->payload = {};
        *next_offset  = offset;
        return true;
    }
    uint16_t length = 0U;
    if (!read_u16_be(bytes, offset, &length) || length < 2U
        || static_cast<size_t>(length) > bytes.size() - offset) {
        return false;
    }
    const size_t end = offset + length;
    view->raw        = bytes.subspan(start, end - start);
    view->payload    = bytes.subspan(offset + 2U,
                                     static_cast<size_t>(length) - 2U);
    *next_offset     = end;
    return true;
}

static bool
find_jpeg_segment(std::span<const std::byte> bytes, uint8_t wanted,
                  SegmentView* result) noexcept
{
    if (result == nullptr || bytes.size() < 2U
        || bytes[0U] != std::byte { 0xFFU }
        || bytes[1U] != std::byte { 0xD8U }) {
        return false;
    }
    size_t offset = 2U;
    while (offset < bytes.size()) {
        uint8_t marker = 0U;
        SegmentView view;
        size_t next_offset = 0U;
        if (!read_jpeg_segment(bytes, offset, &marker, &view, &next_offset)) {
            return false;
        }
        if (marker == wanted) {
            *result = view;
            return true;
        }
        if (marker == 0xDAU || marker == 0xD9U) {
            return false;
        }
        offset = next_offset;
    }
    return false;
}

static bool
find_jpeg_scan(std::span<const std::byte> bytes,
               std::span<const std::byte>* scan) noexcept
{
    if (scan == nullptr || bytes.size() < 2U || bytes[0U] != std::byte { 0xFFU }
        || bytes[1U] != std::byte { 0xD8U }) {
        return false;
    }
    size_t offset = 2U;
    while (offset < bytes.size()) {
        const size_t start = offset;
        uint8_t marker     = 0U;
        SegmentView view;
        size_t next_offset = 0U;
        if (!read_jpeg_segment(bytes, offset, &marker, &view, &next_offset)) {
            return false;
        }
        if (marker == 0xDAU) {
            *scan = bytes.subspan(start);
            return true;
        }
        if (marker == 0xD9U) {
            return false;
        }
        offset = next_offset;
    }
    return false;
}

static bool
find_png_chunk(std::span<const std::byte> bytes, uint32_t wanted,
               SegmentView* result) noexcept
{
    static constexpr std::array<std::byte, 8U> kSignature = {
        std::byte { 0x89U }, std::byte { 'P' },   std::byte { 'N' },
        std::byte { 'G' },   std::byte { 0x0DU }, std::byte { 0x0AU },
        std::byte { 0x1AU }, std::byte { 0x0AU },
    };
    if (result == nullptr || bytes.size() < kSignature.size()
        || !same_bytes(bytes.first(kSignature.size()), kSignature)) {
        return false;
    }
    size_t offset = kSignature.size();
    while (offset < bytes.size()) {
        if (bytes.size() - offset < 12U) {
            return false;
        }
        uint32_t length = 0U;
        uint32_t type   = 0U;
        if (!read_u32_be(bytes, offset, &length)
            || !read_u32_be(bytes, offset + 4U, &type)
            || static_cast<size_t>(length) > bytes.size() - offset - 12U) {
            return false;
        }
        const size_t total = 12U + static_cast<size_t>(length);
        if (type == wanted) {
            result->raw     = bytes.subspan(offset, total);
            result->payload = bytes.subspan(offset + 8U,
                                            static_cast<size_t>(length));
            return true;
        }
        offset += total;
    }
    return false;
}

static bool
read_u32_le(std::span<const std::byte> bytes, size_t offset,
            uint32_t* value) noexcept
{
    if (value == nullptr || offset > bytes.size()
        || bytes.size() - offset < 4U) {
        return false;
    }
    *value
        = static_cast<uint32_t>(std::to_integer<uint8_t>(bytes[offset]))
          | (static_cast<uint32_t>(std::to_integer<uint8_t>(bytes[offset + 1U]))
             << 8U)
          | (static_cast<uint32_t>(std::to_integer<uint8_t>(bytes[offset + 2U]))
             << 16U)
          | (static_cast<uint32_t>(std::to_integer<uint8_t>(bytes[offset + 3U]))
             << 24U);
    return true;
}

static bool
find_webp_chunk(std::span<const std::byte> bytes, uint32_t wanted,
                SegmentView* result) noexcept
{
    if (result == nullptr || bytes.size() < 12U
        || !same_bytes(bytes.first(4U), std::as_bytes(std::span("RIFF", 4U)))
        || !same_bytes(bytes.subspan(8U, 4U),
                       std::as_bytes(std::span("WEBP", 4U)))) {
        return false;
    }
    size_t offset = 12U;
    while (offset < bytes.size()) {
        if (bytes.size() - offset < 8U) {
            return false;
        }
        uint32_t type   = 0U;
        uint32_t length = 0U;
        if (!read_u32_be(bytes, offset, &type)
            || !read_u32_le(bytes, offset + 4U, &length)
            || static_cast<size_t>(length) > bytes.size() - offset - 8U) {
            return false;
        }
        const size_t padded = static_cast<size_t>(length) + (length & 1U);
        if (padded > bytes.size() - offset - 8U) {
            return false;
        }
        const size_t total = 8U + padded;
        if (type == wanted) {
            result->raw     = bytes.subspan(offset, total);
            result->payload = bytes.subspan(offset + 8U,
                                            static_cast<size_t>(length));
            return true;
        }
        offset += total;
    }
    return false;
}

static bool
bigtiff_strip(std::span<const std::byte> bytes,
              std::span<const std::byte>* strip) noexcept
{
    if (strip == nullptr) {
        return false;
    }
    openmeta::container_test::TiffEntrySpan offset_entry;
    openmeta::container_test::TiffEntrySpan size_entry;
    uint64_t offset = 0U;
    uint64_t size   = 0U;
    if (!openmeta::container_test::find_big_endian_bigtiff_entry(bytes, 0x0111U,
                                                                 &offset_entry)
        || !openmeta::container_test::find_big_endian_bigtiff_entry(bytes,
                                                                    0x0117U,
                                                                    &size_entry)
        || !openmeta::container_test::decode_big_endian_uint(offset_entry.value,
                                                             &offset)
        || !openmeta::container_test::decode_big_endian_uint(size_entry.value,
                                                             &size)
        || offset > bytes.size() || size > bytes.size() - offset) {
        return false;
    }
    *strip = bytes.subspan(static_cast<size_t>(offset),
                           static_cast<size_t>(size));
    return true;
}

static void
expect_media_and_unmanaged_bytes(CarrierKind kind,
                                 std::span<const std::byte> before,
                                 std::span<const std::byte> after)
{
    if (kind == CarrierKind::Jpeg) {
        SegmentView before_comment;
        SegmentView after_comment;
        std::span<const std::byte> before_scan;
        std::span<const std::byte> after_scan;
        ASSERT_TRUE(find_jpeg_segment(before, 0xFEU, &before_comment));
        ASSERT_TRUE(find_jpeg_segment(after, 0xFEU, &after_comment));
        ASSERT_TRUE(find_jpeg_scan(before, &before_scan));
        ASSERT_TRUE(find_jpeg_scan(after, &after_scan));
        EXPECT_TRUE(same_bytes(before_comment.raw, after_comment.raw));
        EXPECT_TRUE(same_bytes(before_scan, after_scan));
        return;
    }
    if (kind == CarrierKind::BigTiff) {
        std::span<const std::byte> before_strip;
        std::span<const std::byte> after_strip;
        ASSERT_TRUE(bigtiff_strip(before, &before_strip));
        ASSERT_TRUE(bigtiff_strip(after, &after_strip));
        EXPECT_TRUE(same_bytes(before_strip, after_strip));
        return;
    }
    if (kind == CarrierKind::Png) {
        SegmentView before_idat;
        SegmentView after_idat;
        SegmentView before_text;
        SegmentView after_text;
        ASSERT_TRUE(find_png_chunk(before, openmeta::fourcc('I', 'D', 'A', 'T'),
                                   &before_idat));
        ASSERT_TRUE(find_png_chunk(after, openmeta::fourcc('I', 'D', 'A', 'T'),
                                   &after_idat));
        ASSERT_TRUE(find_png_chunk(before, openmeta::fourcc('t', 'E', 'X', 't'),
                                   &before_text));
        ASSERT_TRUE(find_png_chunk(after, openmeta::fourcc('t', 'E', 'X', 't'),
                                   &after_text));
        EXPECT_TRUE(same_bytes(before_idat.raw, after_idat.raw));
        EXPECT_TRUE(same_bytes(before_text.raw, after_text.raw));
        return;
    }
    if (kind == CarrierKind::Webp) {
        SegmentView before_image;
        SegmentView after_image;
        SegmentView before_free;
        SegmentView after_free;
        ASSERT_TRUE(find_webp_chunk(before,
                                    openmeta::fourcc('V', 'P', '8', 'L'),
                                    &before_image));
        ASSERT_TRUE(find_webp_chunk(after, openmeta::fourcc('V', 'P', '8', 'L'),
                                    &after_image));
        ASSERT_TRUE(find_webp_chunk(before,
                                    openmeta::fourcc('F', 'R', 'E', 'E'),
                                    &before_free));
        ASSERT_TRUE(find_webp_chunk(after, openmeta::fourcc('F', 'R', 'E', 'E'),
                                    &after_free));
        EXPECT_TRUE(same_bytes(before_image.raw, after_image.raw));
        EXPECT_TRUE(same_bytes(before_free.raw, after_free.raw));
        return;
    }
    if (kind == CarrierKind::Jp2 || kind == CarrierKind::Jph) {
        BoxView before_brand;
        BoxView after_brand;
        BoxView before_codestream;
        BoxView after_codestream;
        BoxView before_free;
        BoxView after_free;
        ASSERT_TRUE(find_top_level_box(before,
                                       openmeta::fourcc('f', 't', 'y', 'p'), 0U,
                                       &before_brand));
        ASSERT_TRUE(find_top_level_box(after,
                                       openmeta::fourcc('f', 't', 'y', 'p'), 0U,
                                       &after_brand));
        ASSERT_TRUE(find_top_level_box(before,
                                       openmeta::fourcc('j', 'p', '2', 'c'), 0U,
                                       &before_codestream));
        ASSERT_TRUE(find_top_level_box(after,
                                       openmeta::fourcc('j', 'p', '2', 'c'), 0U,
                                       &after_codestream));
        ASSERT_TRUE(find_top_level_box(before,
                                       openmeta::fourcc('f', 'r', 'e', 'e'), 0U,
                                       &before_free));
        ASSERT_TRUE(find_top_level_box(after,
                                       openmeta::fourcc('f', 'r', 'e', 'e'), 0U,
                                       &after_free));
        EXPECT_TRUE(same_bytes(before_brand.raw, after_brand.raw));
        EXPECT_TRUE(same_bytes(before_codestream.raw, after_codestream.raw));
        EXPECT_TRUE(same_bytes(before_free.raw, after_free.raw));
        return;
    }

    BoxView before_brand;
    BoxView after_brand;
    BoxView before_media;
    BoxView after_media;
    BoxView before_free;
    BoxView after_free;
    ASSERT_TRUE(find_top_level_box(before, openmeta::fourcc('f', 't', 'y', 'p'),
                                   0U, &before_brand));
    ASSERT_TRUE(find_top_level_box(after, openmeta::fourcc('f', 't', 'y', 'p'),
                                   0U, &after_brand));
    ASSERT_TRUE(find_top_level_box(before, openmeta::fourcc('m', 'd', 'a', 't'),
                                   0U, &before_media));
    ASSERT_TRUE(find_top_level_box(after, openmeta::fourcc('m', 'd', 'a', 't'),
                                   0U, &after_media));
    ASSERT_TRUE(find_top_level_box(before, openmeta::fourcc('f', 'r', 'e', 'e'),
                                   0U, &before_free));
    ASSERT_TRUE(find_top_level_box(after, openmeta::fourcc('f', 'r', 'e', 'e'),
                                   0U, &after_free));
    EXPECT_TRUE(same_bytes(before_brand.raw, after_brand.raw));
    EXPECT_TRUE(same_bytes(before_media.raw, after_media.raw));
    EXPECT_TRUE(same_bytes(before_free.raw, after_free.raw));
}

static openmeta::PrepareTransferRequest
prepare_request_for(const CarrierCase& test_case)
{
    openmeta::PrepareTransferRequest request;
    request.target_format        = test_case.format;
    request.include_exif_app1    = true;
    request.include_xmp_app1     = true;
    request.include_icc_app2     = false;
    request.include_iptc_app13   = test_case.carries_iptc;
    request.xmp_portable         = true;
    request.xmp_project_exif     = true;
    request.xmp_project_iptc     = true;
    request.xmp_include_existing = true;
    request.xmp_existing_namespace_policy
        = openmeta::XmpExistingNamespacePolicy::PreserveCustom;
    request.xmp_existing_standard_namespace_policy
        = openmeta::XmpExistingStandardNamespacePolicy::PreserveAll;
    request.xmp_conflict_policy = openmeta::XmpConflictPolicy::ExistingWins;
    return request;
}

static bool
make_title_snapshot(std::string_view title,
                    openmeta::TransferSourceSnapshot* output)
{
    if (output == nullptr) {
        return false;
    }
    const std::array<openmeta::MetadataAuthoringEntry, 1U> entries = {
        make_xmp_text_entry(kDcNamespace, "title[@xml:lang=x-default]", title)
    };
    openmeta::MetaStore store;
    if (!openmeta::create_metadata_store(entries, &store).ok()) {
        return false;
    }
    *output = openmeta::build_transfer_source_snapshot(store);
    return output->store.is_finalized();
}

struct TemporaryDirectory final {
    std::filesystem::path path;
    bool valid = false;

    TemporaryDirectory()
    {
        std::error_code error;
        const std::filesystem::path base = std::filesystem::temp_directory_path(
            error);
        if (error) {
            return;
        }
#if defined(_WIN32)
        const int process = _getpid();
#else
        const int process = static_cast<int>(getpid());
#endif
        for (uint32_t attempt = 0U; attempt < 128U; ++attempt) {
            const std::string name = "openmeta-b37-carrier-"
                                     + std::to_string(process) + "-"
                                     + std::to_string(attempt);
            const std::filesystem::path candidate = base / name;
            if (std::filesystem::create_directory(candidate, error)) {
                path  = candidate;
                valid = true;
                return;
            }
            if (error == std::errc::file_exists) {
                error.clear();
                continue;
            }
            if (error) {
                return;
            }
        }
    }

    ~TemporaryDirectory()
    {
        if (valid) {
            std::error_code error;
            std::filesystem::remove_all(path, error);
        }
    }
};

static bool
write_bytes_file(const std::filesystem::path& path,
                 std::span<const std::byte> bytes)
{
    const std::string name = path.string();
    std::FILE* output = ::openmeta::detail::open_binary_file(
        name.c_str(), "wb");
    if (output == nullptr) {
        return false;
    }
    const size_t written = std::fwrite(bytes.data(), 1U, bytes.size(), output);
    const int closed     = std::fclose(output);
    return written == bytes.size() && closed == 0;
}

static bool
build_portable_xmp_sidecar(const openmeta::MetaStore& store, Bytes* output)
{
    if (output == nullptr) {
        return false;
    }
    openmeta::XmpSidecarRequest request;
    request.format               = openmeta::XmpSidecarFormat::Portable;
    request.include_exif         = false;
    request.include_iptc         = false;
    request.include_existing_xmp = true;
    request.portable_existing_namespace_policy
        = openmeta::XmpExistingNamespacePolicy::PreserveCustom;
    const openmeta::XmpDumpResult result
        = openmeta::dump_xmp_sidecar(store, output, request);
    return result.status == openmeta::XmpDumpStatus::Ok && !output->empty();
}

TEST(MetadataReconcileTransfer,
     ReconcilePrepareApplyAndReadBackAcrossEmbeddedCarriers)
{
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
    GTEST_SKIP() << "Expat is required for XMP structure readback.";
#endif
    openmeta::MetaStore source;
    const openmeta::MetadataAuthoringResult authored = make_reconcile_source(
        &source);
    ASSERT_TRUE(authored.ok())
        << openmeta::metadata_authoring_status_name(authored.status);

    openmeta::MetadataReconcileOptions reconcile_options;
    reconcile_options.enable_exif_bridge = true;
    reconcile_options.conflict_policy
        = openmeta::MetadataReconcileConflictPolicy::PreferSourceOrder;
    reconcile_options.family_priority = {
        openmeta::MetadataReconcileFamily::Xmp,
        openmeta::MetadataReconcileFamily::Iptc,
        openmeta::MetadataReconcileFamily::Exif,
    };
    openmeta::MetaStore reconciled;
    const openmeta::MetadataReconcileResult reconcile
        = openmeta::reconcile_descriptive_metadata(source, reconcile_options,
                                                   &reconciled);
    ASSERT_EQ(reconcile.status, openmeta::MetadataReconcileStatus::Ok);
    EXPECT_EQ(reconcile.groups_reconciled, 5U);
    expect_xmp_descriptive_values(reconciled);
    expect_iptc_descriptive_values(reconciled);
    expect_exif_descriptive_values(reconciled);
    expect_custom_xmp_tree(reconciled);

    const openmeta::TransferSourceSnapshot snapshot
        = openmeta::build_transfer_source_snapshot(reconciled);
    ASSERT_TRUE(snapshot.store.is_finalized());

    for (const CarrierCase& test_case : kCarrierCases) {
        SCOPED_TRACE(test_case.name);
        Bytes target;
        ASSERT_TRUE(make_carrier_target(test_case.kind, &target));
        expect_carrier_brand(test_case.kind, target);
        const Bytes target_before = target;

        openmeta::ExecutePreparedTransferSnapshotOptions options;
        options.prepare                        = prepare_request_for(test_case);
        options.preserve_custom_xmp_structures = true;
        options.execute.edit_apply             = true;
        const openmeta::ExecutePreparedTransferFileResult executed
            = openmeta::execute_prepared_transfer_snapshot(
                snapshot,
                std::span<const std::byte>(target.data(), target.size()),
                options);
        ASSERT_EQ(executed.prepared.prepare.status, openmeta::TransferStatus::Ok)
            << executed.prepared.prepare.message;
        ASSERT_EQ(executed.execute.edit_plan_status,
                  openmeta::TransferStatus::Ok)
            << executed.execute.edit_plan_message;
        ASSERT_EQ(executed.execute.edit_apply.status,
                  openmeta::TransferStatus::Ok);
        ASSERT_FALSE(executed.execute.edited_output.empty());
        EXPECT_EQ(target, target_before);
        expect_carrier_brand(test_case.kind, executed.execute.edited_output);

        openmeta::ReadTransferSourceSnapshotOptions read_options;
        read_options.preserve_custom_xmp_structures = true;
        const openmeta::ReadTransferSourceSnapshotBytesResult readback
            = openmeta::read_transfer_source_snapshot_bytes(
                std::span<const std::byte>(
                    executed.execute.edited_output.data(),
                    executed.execute.edited_output.size()),
                read_options);
        ASSERT_EQ(readback.status, openmeta::TransferStatus::Ok)
            << static_cast<unsigned>(readback.code);
        const openmeta::MetaStore& decoded = readback.snapshot.store;
        expect_xmp_descriptive_values(decoded);
        expect_exif_descriptive_values(decoded);
        if (test_case.carries_iptc) {
            expect_iptc_descriptive_values(decoded);
        }
        expect_custom_xmp_tree(decoded, true);
        expect_media_and_unmanaged_bytes(
            test_case.kind, target,
            std::span<const std::byte>(executed.execute.edited_output.data(),
                                       executed.execute.edited_output.size()));
    }

    EXPECT_TRUE(has_text(source, openmeta::make_iptc_dataset_key_view(2U, 5U),
                         "Title from IPTC"));
    EXPECT_TRUE(has_text(source,
                         openmeta::make_exif_tag_key_view("ifd0", 0x010EU),
                         "Description from EXIF"));
}

TEST(MetadataReconcileTransfer,
     RenderedTargetRasterLayoutDoesNotUseAuxiliarySourceFields)
{
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
    GTEST_SKIP() << "Expat is required for XMP structure readback.";
#endif
    static constexpr std::string_view kTiffNs = "http://ns.adobe.com/tiff/1.0/";
    static constexpr std::string_view kExifNs = "http://ns.adobe.com/exif/1.0/";

    openmeta::MetaStore source;
    const openmeta::MetadataAuthoringResult authored
        = make_source_scope_raster_store(&source);
    ASSERT_TRUE(authored.ok())
        << openmeta::metadata_authoring_status_name(authored.status);
    ASSERT_TRUE(source.is_finalized());
    expect_unique_exif_scalar(source, "ifd0", 0x0100U, 640U);
    expect_unique_exif_scalar(source, "ifd0", 0x0101U, 480U);
    expect_unique_exif_scalar(source, "ifd0", 0x0102U, 8U);
    expect_unique_exif_scalar(source, "ifd0", 0x0103U, 7U);
    expect_unique_exif_scalar(source, "ifd1", 0x0100U, 539U);
    expect_unique_exif_scalar(source, "ifd1", 0x0101U, 356U);
    expect_unique_exif_scalar(source, "ifd1", 0x0103U, 6U);
    const std::span<const openmeta::EntryId> auxiliary_bits_ids
        = source.find_all(openmeta::make_exif_tag_key_view("ifd1", 0x0102U));
    ASSERT_EQ(auxiliary_bits_ids.size(), 1U);
    const openmeta::MetaValue& auxiliary_bits
        = source.entry(auxiliary_bits_ids.front()).value;
    EXPECT_EQ(auxiliary_bits.kind, openmeta::MetaValueKind::Array);
    EXPECT_EQ(auxiliary_bits.elem_type, openmeta::MetaElementType::U16);
    EXPECT_EQ(auxiliary_bits.count, 3U);

    const openmeta::TransferSourceSnapshot snapshot
        = openmeta::build_transfer_source_snapshot(source);
    ASSERT_TRUE(snapshot.store.is_finalized());

    struct RasterTargetCase final {
        const char* name;
        CarrierCase carrier;
        uint32_t width;
        uint32_t height;
        bool native_raster_tags;
    };
    static constexpr std::array<RasterTargetCase, 2U> kCases = {
        RasterTargetCase {
            "rendered-jpeg",
            CarrierCase { "jpeg", CarrierKind::Jpeg,
                          openmeta::TransferTargetFormat::Jpeg, true },
            12U,
            8U,
            false,
        },
        RasterTargetCase {
            "rendered-tiff",
            CarrierCase { "bigtiff", CarrierKind::BigTiff,
                          openmeta::TransferTargetFormat::Tiff, true },
            2U,
            2U,
            true,
        },
    };

    for (const RasterTargetCase& test_case : kCases) {
        SCOPED_TRACE(test_case.name);
        Bytes target;
        if (test_case.carrier.kind == CarrierKind::Jpeg) {
            target = make_jpeg_target_with_sof(
                static_cast<uint16_t>(test_case.width),
                static_cast<uint16_t>(test_case.height));
        } else {
            ASSERT_TRUE(make_carrier_target(test_case.carrier.kind, &target));
        }
        const Bytes target_before = target;

        openmeta::ExecutePreparedTransferSnapshotOptions options;
        options.prepare = prepare_request_for(test_case.carrier);
        options.prepare.profile.safety
            = openmeta::TransferSafetyMode::RenderedImage;
        options.prepare.target_image_spec.has_dimensions = true;
        options.prepare.target_image_spec.width          = test_case.width;
        options.prepare.target_image_spec.height         = test_case.height;
        options.prepare.target_image_spec.has_samples_per_pixel = true;
        options.prepare.target_image_spec.samples_per_pixel     = 1U;
        options.prepare.target_image_spec.bits_per_sample_count = 1U;
        options.prepare.target_image_spec.bits_per_sample[0U]   = 8U;
        options.execute.edit_apply = true;
        const openmeta::ExecutePreparedTransferFileResult executed
            = openmeta::execute_prepared_transfer_snapshot(snapshot, target,
                                                           options);
        ASSERT_EQ(executed.prepared.prepare.status, openmeta::TransferStatus::Ok)
            << executed.prepared.prepare.message;
        ASSERT_EQ(executed.execute.edit_apply.status,
                  openmeta::TransferStatus::Ok)
            << executed.execute.edit_plan_message;
        ASSERT_FALSE(executed.execute.edited_output.empty());
        EXPECT_EQ(target, target_before);

        const openmeta::ReadTransferSourceSnapshotBytesResult readback
            = openmeta::read_transfer_source_snapshot_bytes(
                executed.execute.edited_output, {});
        ASSERT_EQ(readback.status, openmeta::TransferStatus::Ok)
            << static_cast<unsigned>(readback.code);
        const openmeta::MetaStore& decoded = readback.snapshot.store;
        const std::string width_text       = std::to_string(test_case.width);
        const std::string height_text      = std::to_string(test_case.height);

        expect_unique_exif_scalar(decoded, "exififd", 0xA002U, test_case.width);
        expect_unique_exif_scalar(decoded, "exififd", 0xA003U,
                                  test_case.height);

        EXPECT_TRUE(has_text(decoded,
                             openmeta::make_exif_tag_key_view("ifd0", 0x010FU),
                             "Canon Synthetic"));
        EXPECT_TRUE(
            has_text(decoded,
                     openmeta::make_exif_tag_key_view("exififd", 0x9003U),
                     "2024:01:02 03:04:05"));
        EXPECT_TRUE(decoded.find_all(openmeta::make_exif_tag_key_view("ifd0",
                                                                     0x9003U))
                        .empty());
        EXPECT_TRUE(decoded.find_all(openmeta::make_exif_tag_key_view("ifd1",
                                                                     0x010EU))
                        .empty());
        EXPECT_TRUE(decoded.find_all(openmeta::make_exif_tag_key_view("subifd0",
                                                                     0x010EU))
                        .empty());

        struct XmpDimensionAlias final {
            std::string_view schema;
            std::string_view path;
            std::string_view target_value;
            std::string_view auxiliary_value;
        };
        const std::array<XmpDimensionAlias, 4U> aliases = {
            XmpDimensionAlias { kTiffNs, "ImageWidth", width_text, "539" },
            XmpDimensionAlias { kTiffNs, "ImageHeight", height_text, "356" },
            XmpDimensionAlias { kExifNs, "ExifImageWidth", width_text, "539" },
            XmpDimensionAlias { kExifNs, "ExifImageHeight", height_text, "356" },
        };
        for (const XmpDimensionAlias& alias : aliases) {
            const openmeta::MetaKeyView key
                = openmeta::make_xmp_property_key_view(alias.schema,
                                                       alias.path);
            EXPECT_TRUE(has_text(decoded, key, alias.target_value));
            EXPECT_FALSE(has_text(decoded, key, alias.auxiliary_value));
        }

        const openmeta::MetaKeyView xmp_bits
            = openmeta::make_xmp_property_key_view(kTiffNs, "BitsPerSample");
        const openmeta::MetaKeyView xmp_compression
            = openmeta::make_xmp_property_key_view(kTiffNs, "Compression");
        EXPECT_FALSE(has_text(decoded, xmp_bits, "16"));
        EXPECT_FALSE(has_text(decoded, xmp_compression, "JPEG (old-style)"));
        EXPECT_FALSE(has_xmp_path(decoded, kTiffNs, "Compression"));
        EXPECT_TRUE(has_text(decoded, xmp_bits, "8"));

        if (test_case.native_raster_tags) {
            expect_unique_exif_scalar(decoded, "ifd0", 0x0100U, test_case.width);
            expect_unique_exif_scalar(decoded, "ifd0", 0x0101U, test_case.height);
            expect_unique_exif_scalar(decoded, "ifd0", 0x0102U, 8U);
            expect_unique_exif_scalar(decoded, "ifd0", 0x0103U, 1U);
        } else {
            EXPECT_TRUE(
                decoded
                    .find_all(openmeta::make_exif_tag_key_view("ifd0", 0x0100U))
                    .empty());
            EXPECT_TRUE(
                decoded
                    .find_all(openmeta::make_exif_tag_key_view("ifd0", 0x0102U))
                    .empty());
            EXPECT_TRUE(
                decoded
                    .find_all(openmeta::make_exif_tag_key_view("ifd0", 0x0103U))
                    .empty());
        }
    }
}

TEST(MetadataReconcileTransfer,
     CreationTimestampEditsRoundTripAndClearOldOffsets)
{
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
    GTEST_SKIP() << "Expat is required for XMP readback.";
#endif
    using namespace openmeta;
    constexpr std::string_view xmp_ns = "http://ns.adobe.com/xap/1.0/";
    const MetaKeyView creation        = make_xmp_property_key_view(xmp_ns,
                                                                   "CreateDate");
    const MetaKeyView digitized = make_exif_tag_key_view("exififd", 0x9004U);
    const MetaKeyView offset    = make_exif_tag_key_view("exififd", 0x9012U);
    const std::array<MetadataAuthoringEntry, 1U> initial = {
        make_xmp_text_entry(xmp_ns, "CreateDate", "2024-02-29T03:04:05+09:30"),
    };
    MetaStore source;
    ASSERT_TRUE(create_metadata_store(initial, &source).ok());
    MetadataCreationTimestampReconcileOptions reconcile;
    ASSERT_EQ(reconcile_creation_timestamp(source, reconcile, &source).status,
              MetadataReconcileStatus::Ok);
    const TransferSourceSnapshot initial_snapshot
        = build_transfer_source_snapshot(source);

    const std::span<const EntryId> ids = source.find_all(creation);
    ASSERT_EQ(ids.size(), 1U);
    MetaEdit edit;
    edit.set_value(ids.front(), make_text(edit.arena(), "2025-03-01T06:07:08",
                                          TextEncoding::Utf8));
    MetaStore edited = commit(source, std::span<const MetaEdit>(&edit, 1U));
    reconcile.conflict_policy
        = MetadataReconcileConflictPolicy::PreferSourceOrder;
    ASSERT_EQ(reconcile_creation_timestamp(edited, reconcile, &edited).status,
              MetadataReconcileStatus::Ok);
    Bytes serialized;
    ASSERT_EQ(serialize_transfer_source_snapshot(
                  build_transfer_source_snapshot(edited), &serialized)
                  .status,
              TransferStatus::Ok);
    TransferSourceSnapshot edited_snapshot;
    ASSERT_EQ(deserialize_transfer_source_snapshot(serialized, &edited_snapshot)
                  .status,
              TransferStatus::Ok);

    for (TransferTargetFormat format :
         { TransferTargetFormat::Jpeg, TransferTargetFormat::Tiff,
           TransferTargetFormat::Dng }) {
        SCOPED_TRACE(static_cast<unsigned>(format));
        Bytes target;
        if (format == TransferTargetFormat::Jpeg) {
            ASSERT_TRUE(make_carrier_target(CarrierKind::Jpeg, &target));
        } else {
            container_test::TiffFixtureVariant variant {};
            variant.dng = format == TransferTargetFormat::Dng;
            target      = container_test::make_tiff_fixture(variant);
        }
        const CarrierCase carrier { "timestamp", CarrierKind::Jpeg, format,
                                    true };
        ExecutePreparedTransferSnapshotOptions options;
        options.prepare = prepare_request_for(carrier);
        if (format == TransferTargetFormat::Dng) {
            options.prepare.dng_target_mode = DngTargetMode::ExistingTarget;
            options.edit_target_path        = "target.dng";
        }
        options.execute.edit_apply = true;
        const ExecutePreparedTransferFileResult seeded
            = execute_prepared_transfer_snapshot(initial_snapshot, target,
                                                 options);
        ASSERT_EQ(seeded.execute.edit_apply.status, TransferStatus::Ok)
            << seeded.execute.edit_plan_message;
        ASSERT_FALSE(seeded.execute.edited_output.empty());
        const ReadTransferSourceSnapshotBytesResult before
            = read_transfer_source_snapshot_bytes(seeded.execute.edited_output,
                                                  {});
        ASSERT_EQ(before.status, TransferStatus::Ok);
        EXPECT_TRUE(has_text(before.snapshot.store, offset, "+09:30"));

        const ExecutePreparedTransferFileResult output
            = execute_prepared_transfer_snapshot(edited_snapshot,
                                                 seeded.execute.edited_output,
                                                 options);
        ASSERT_EQ(output.execute.edit_apply.status, TransferStatus::Ok)
            << output.execute.edit_plan_message;
        ASSERT_FALSE(output.execute.edited_output.empty());
        const ReadTransferSourceSnapshotBytesResult after
            = read_transfer_source_snapshot_bytes(output.execute.edited_output,
                                                  {});
        ASSERT_EQ(after.status, TransferStatus::Ok);
        const MetaStore& store = after.snapshot.store;
        EXPECT_TRUE(has_text(store, creation, "2025-03-01T06:07:08"));
        EXPECT_TRUE(has_text(store, digitized, "2025:03:01 06:07:08"));
        EXPECT_TRUE(store.find_all(offset).empty());
        EXPECT_TRUE(
            has_text(store, make_iptc_dataset_key_view(2U, 62U), "20250301"));
        EXPECT_TRUE(
            has_text(store, make_iptc_dataset_key_view(2U, 63U), "060708"));
    }
}

TEST(MetadataReconcileTransfer,
     MalformedAndUnsupportedCarriersReturnNoEditedOutput)
{
    openmeta::TransferSourceSnapshot snapshot;
    ASSERT_TRUE(make_title_snapshot("Safe source title", &snapshot));

    const CarrierCase jp2_case { "jp2", CarrierKind::Jp2,
                                 openmeta::TransferTargetFormat::Jp2, false };
    Bytes malformed
        = make_jp2_fixture(openmeta::fourcc('j', 'p', '2', ' ')).bytes;
    malformed[0U]                = std::byte { 0U };
    malformed[1U]                = std::byte { 0U };
    malformed[2U]                = std::byte { 0U };
    malformed[3U]                = std::byte { 7U };
    const Bytes malformed_before = malformed;
    openmeta::ExecutePreparedTransferSnapshotOptions malformed_options;
    malformed_options.prepare            = prepare_request_for(jp2_case);
    malformed_options.execute.edit_apply = true;
    const openmeta::ExecutePreparedTransferFileResult malformed_result
        = openmeta::execute_prepared_transfer_snapshot(
            snapshot,
            std::span<const std::byte>(malformed.data(), malformed.size()),
            malformed_options);
    ASSERT_EQ(malformed_result.prepared.prepare.status,
              openmeta::TransferStatus::Ok);
    EXPECT_EQ(malformed_result.execute.edit_plan_status,
              openmeta::TransferStatus::Malformed);
    EXPECT_EQ(malformed_result.execute.edit_apply.status,
              openmeta::TransferStatus::Unsupported);
    EXPECT_NE(malformed_result.execute.edit_apply.message.find(
                  "planning failed"),
              std::string::npos);
    EXPECT_NE(malformed_result.execute.edit_apply.message.find(
                  malformed_result.execute.edit_plan_message),
              std::string::npos);
    EXPECT_TRUE(malformed_result.execute.edited_output.empty());
    EXPECT_EQ(malformed, malformed_before);

    const CarrierCase heif_case { "heif", CarrierKind::Heif,
                                  openmeta::TransferTargetFormat::Heif, false };
    Bytes unsupported = make_bmff_fixture(BmffFixtureBrand::Heif).bytes;
    const std::array<std::byte, 4U> empty_meta_fullbox = {};
    append_box(&unsupported, openmeta::fourcc('m', 'e', 't', 'a'),
               empty_meta_fullbox);
    const Bytes unsupported_before = unsupported;
    openmeta::ExecutePreparedTransferSnapshotOptions unsupported_options;
    unsupported_options.prepare            = prepare_request_for(heif_case);
    unsupported_options.execute.edit_apply = true;
    const openmeta::ExecutePreparedTransferFileResult unsupported_result
        = openmeta::execute_prepared_transfer_snapshot(
            snapshot,
            std::span<const std::byte>(unsupported.data(), unsupported.size()),
            unsupported_options);
    ASSERT_EQ(unsupported_result.prepared.prepare.status,
              openmeta::TransferStatus::Ok);
    EXPECT_EQ(unsupported_result.execute.edit_plan_status,
              openmeta::TransferStatus::Unsupported);
    EXPECT_EQ(unsupported_result.execute.edit_apply.status,
              openmeta::TransferStatus::Unsupported);
    EXPECT_TRUE(unsupported_result.execute.edited_output.empty());
    EXPECT_EQ(unsupported, unsupported_before);
    EXPECT_TRUE(has_text(snapshot.store,
                         openmeta::make_xmp_property_key_view(
                             kDcNamespace, "title[@xml:lang=x-default]"),
                         "Safe source title"));
}

static bool
make_collection_snapshot(std::string_view title,
                         openmeta::TransferSourceSnapshot* output)
{
    const std::string creator_one      = std::string(title) + " creator one";
    const std::string creator_two      = std::string(title) + " creator two";
    const std::string repeated_keyword = std::string(title) + " keyword";
    const std::array entries {
        make_xmp_text_entry(kDcNamespace, "title[@xml:lang=x-default]", title),
        make_xmp_text_entry(kDcNamespace, "creator[1]", creator_one),
        make_xmp_text_entry(kDcNamespace, "creator[3]", creator_two),
        make_xmp_text_entry(kDcNamespace, "subject[1]", repeated_keyword),
        make_xmp_text_entry(kDcNamespace, "subject[3]", repeated_keyword),
        openmeta::make_xmp_container_entry(openmeta::custom_xmp_test::kSchema,
                                           "Record",
                                           openmeta::XmpContainerKind::Struct),
        make_xmp_text_entry(openmeta::custom_xmp_test::kSchema, "Record/Owner",
                            title),
        openmeta::make_xmp_container_entry(openmeta::custom_xmp_test::kSchema,
                                           "Record/Values",
                                           openmeta::XmpContainerKind::Bag),
        make_xmp_text_entry(openmeta::custom_xmp_test::kSchema,
                            "Record/Values[1]", repeated_keyword),
        make_xmp_text_entry(openmeta::custom_xmp_test::kSchema,
                            "Record/Values[3]", repeated_keyword),
        make_xmp_text_entry(openmeta::custom_xmp_test::kSchema,
                            openmeta::custom_xmp_test::kOtherSchemaLocalPath,
                            title),
        openmeta::make_xmp_container_entry(openmeta::custom_xmp_test::kSchema,
                                           "Sequence",
                                           openmeta::XmpContainerKind::Seq),
        make_xmp_text_entry(openmeta::custom_xmp_test::kSchema, "Sequence[2]",
                            creator_one),
        make_xmp_text_entry(openmeta::custom_xmp_test::kSchema, "Sequence[9]",
                            creator_two),
        openmeta::make_xmp_container_entry(openmeta::custom_xmp_test::kSchema,
                                           "Tags",
                                           openmeta::XmpContainerKind::Bag),
        make_xmp_text_entry(openmeta::custom_xmp_test::kSchema, "Tags[1]",
                            repeated_keyword),
        make_xmp_text_entry(openmeta::custom_xmp_test::kSchema, "Tags[5]",
                            repeated_keyword),
        openmeta::make_xmp_container_entry(openmeta::custom_xmp_test::kSchema,
                                           "Languages",
                                           openmeta::XmpContainerKind::LangAlt),
        make_xmp_text_entry(openmeta::custom_xmp_test::kSchema,
                            "Languages[@xml:lang=x-default]", title),
        make_xmp_text_entry(openmeta::custom_xmp_test::kSchema,
                            "Languages[@xml:lang=en-US]", title),
        openmeta::make_xmp_container_entry(
            openmeta::custom_xmp_test::kOtherSchema, "Record",
            openmeta::XmpContainerKind::Struct),
        make_xmp_text_entry(openmeta::custom_xmp_test::kOtherSchema,
                            "Record/Owner", title),
        make_xmp_text_entry(openmeta::custom_xmp_test::kSchema,
                            title == "Transfer source title" ? "OnlySource"
                            : title == "Destination embedded title"
                                ? "OnlyEmbedded"
                                : "OnlySidecar",
                            title)
    };
    openmeta::MetaStore store;
    if (!openmeta::create_metadata_store(entries, &store).ok())
        return false;
    *output = openmeta::build_transfer_source_snapshot(store);
    return output->store.is_finalized();
}

static bool
make_history_snapshot(std::string_view action, std::string_view instance_id,
                      std::string_view when,
                      openmeta::TransferSourceSnapshot* output)
{
    if (!output)
        return false;
    constexpr std::string_view kXmpMmNamespace
        = "http://ns.adobe.com/xap/1.0/mm/";
    std::vector<openmeta::MetadataAuthoringEntry> entries;
    entries.push_back(make_xmp_text_entry(kXmpMmNamespace,
                                          "History[1]/stEvt:action", action));
    entries.push_back(make_xmp_text_entry(kXmpMmNamespace,
                                          "History[1]/stEvt:instanceID",
                                          instance_id));
    if (!when.empty()) {
        entries.push_back(make_xmp_text_entry(kXmpMmNamespace,
                                              "History[1]/stEvt:when", when));
    }
    openmeta::MetaStore store;
    if (!openmeta::create_metadata_store(entries, &store).ok())
        return false;
    *output = openmeta::build_transfer_source_snapshot(store);
    return output->store.is_finalized();
}

static void
expect_custom_provider(const openmeta::MetaStore& store, std::string_view title)
{
    constexpr std::string_view ns = openmeta::custom_xmp_test::kSchema;
    const std::string keyword     = std::string(title) + " keyword";
    const std::string one         = std::string(title) + " creator one";
    const std::string two         = std::string(title) + " creator two";
    const std::array<std::string_view, 5U> roots { "Record", "Sequence", "Tags",
                                                   "Languages", "Record" };
    const std::array<openmeta::XmpContainerKind, 5U> kinds {
        openmeta::XmpContainerKind::Struct, openmeta::XmpContainerKind::Seq,
        openmeta::XmpContainerKind::Bag, openmeta::XmpContainerKind::LangAlt,
        openmeta::XmpContainerKind::Struct
    };
    for (size_t i = 0U; i < roots.size(); ++i) {
        const std::string_view schema
            = i == 4U ? openmeta::custom_xmp_test::kOtherSchema : ns;
        const std::span<const openmeta::EntryId> ids = store.find_all(
            openmeta::make_xmp_property_key_view(schema, roots[i]));
        ASSERT_EQ(ids.size(), 1U) << roots[i];
        EXPECT_EQ(openmeta::xmp_container_kind(store.entry(ids[0U])), kinds[i]);
    }
    EXPECT_TRUE(
        has_text(store,
                 openmeta::make_xmp_property_key_view(ns, "Record/Owner"),
                 title));
    EXPECT_TRUE(
        has_text(store,
                 openmeta::make_xmp_property_key_view(
                     ns, openmeta::custom_xmp_test::kOtherSchemaLocalPath),
                 title));
    EXPECT_TRUE(
        has_text(store,
                 openmeta::make_xmp_property_key_view(
                     openmeta::custom_xmp_test::kOtherSchema, "Record/Owner"),
                 title));
    EXPECT_TRUE(
        has_text(store,
                 openmeta::make_xmp_property_key_view(ns, "Record/Values[1]"),
                 keyword));
    EXPECT_TRUE(
        has_text(store,
                 openmeta::make_xmp_property_key_view(ns, "Record/Values[2]"),
                 keyword));
    EXPECT_TRUE(
        has_text(store, openmeta::make_xmp_property_key_view(ns, "Sequence[1]"),
                 one));
    EXPECT_TRUE(
        has_text(store, openmeta::make_xmp_property_key_view(ns, "Sequence[2]"),
                 two));
    EXPECT_TRUE(has_text(store,
                         openmeta::make_xmp_property_key_view(ns, "Tags[1]"),
                         keyword));
    EXPECT_TRUE(has_text(store,
                         openmeta::make_xmp_property_key_view(ns, "Tags[2]"),
                         keyword));
    EXPECT_TRUE(has_text(store,
                         openmeta::make_xmp_property_key_view(
                             ns, "Languages[@xml:lang=x-default]"),
                         title));
    EXPECT_TRUE(has_text(
        store,
        openmeta::make_xmp_property_key_view(ns, "Languages[@xml:lang=en-US]"),
        title));
    for (std::string_view path :
         { "Sequence[3]", "Tags[3]", "Record/Values[3]" })
        EXPECT_TRUE(
            store.find_all(openmeta::make_xmp_property_key_view(ns, path))
                .empty());
}

static void
expect_selected_collection(const openmeta::MetaStore& store,
                           std::string_view title)
{
    EXPECT_TRUE(has_text(store,
                         openmeta::make_xmp_property_key_view(
                             kDcNamespace, "title[@xml:lang=x-default]"),
                         title));
    expect_custom_provider(store, title);
    const std::string creator_one = std::string(title) + " creator one";
    const std::string creator_two = std::string(title) + " creator two";
    const std::string keyword     = std::string(title) + " keyword";
    EXPECT_TRUE(has_text(store,
                         openmeta::make_xmp_property_key_view(kDcNamespace,
                                                              "creator[1]"),
                         creator_one));
    EXPECT_TRUE(has_text(store,
                         openmeta::make_xmp_property_key_view(kDcNamespace,
                                                              "creator[2]"),
                         creator_two));
    EXPECT_TRUE(has_text(store,
                         openmeta::make_xmp_property_key_view(kDcNamespace,
                                                              "subject[1]"),
                         keyword));
    EXPECT_TRUE(has_text(store,
                         openmeta::make_xmp_property_key_view(kDcNamespace,
                                                              "subject[2]"),
                         keyword));
    EXPECT_TRUE(
        store
            .find_all(openmeta::make_xmp_property_key_view(kDcNamespace,
                                                           "creator[3]"))
            .empty());
    EXPECT_TRUE(
        store
            .find_all(openmeta::make_xmp_property_key_view(kDcNamespace,
                                                           "subject[3]"))
            .empty());
}

TEST(MetadataReconcileTransfer,
     DestinationCarrierPrecedenceControlsXmpOnlyEmbeddedAndSidecarOutput)
{
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
    GTEST_SKIP() << "Expat is required for XMP readback.";
#endif
    openmeta::TransferSourceSnapshot source_snapshot;
    openmeta::TransferSourceSnapshot embedded_snapshot;
    openmeta::TransferSourceSnapshot sidecar_snapshot;
    ASSERT_TRUE(
        make_collection_snapshot("Transfer source title", &source_snapshot));
    ASSERT_TRUE(make_collection_snapshot("Destination embedded title",
                                         &embedded_snapshot));
    ASSERT_TRUE(make_collection_snapshot("Destination sidecar title",
                                         &sidecar_snapshot));
    Bytes source_packet;
    ASSERT_TRUE(
        build_portable_xmp_sidecar(source_snapshot.store, &source_packet));
    Bytes source_file_bytes { std::byte { 0xff }, std::byte { 0xd8 } };
    constexpr std::array<std::byte, 5U> padding_comment {
        std::byte { 0xff }, std::byte { 0xfe }, std::byte { 0 },
        std::byte { 3 }, std::byte { 'p' }
    };
    for (size_t i = 0U; i < 300U; ++i)
        source_file_bytes.insert(source_file_bytes.end(),
                                 padding_comment.begin(),
                                 padding_comment.end());
    constexpr char xmp_signature[] = "http://ns.adobe.com/xap/1.0/";
    const size_t app_length = 2U + sizeof(xmp_signature) + source_packet.size();
    ASSERT_LE(app_length, 65535U);
    source_file_bytes.push_back(std::byte { 0xff });
    source_file_bytes.push_back(std::byte { 0xe1 });
    append_u16_be(&source_file_bytes, static_cast<uint16_t>(app_length));
    const auto signature_bytes = std::as_bytes(std::span(xmp_signature));
    source_file_bytes.insert(source_file_bytes.end(), signature_bytes.begin(),
                             signature_bytes.end());
    source_file_bytes.insert(source_file_bytes.end(), source_packet.begin(),
                             source_packet.end());
    const auto source_media = openmeta::container_test::make_jpeg_fixture();
    source_file_bytes.insert(source_file_bytes.end(),
                             source_media.bytes.begin()
                                 + static_cast<std::ptrdiff_t>(
                                     source_media.scan_offset),
                             source_media.bytes.end());
    const std::array<std::string_view, 3U> labels {
        "Destination sidecar title", "Destination embedded title",
        "Transfer source title"
    };
    for (const CarrierCase& carrier : kCarrierCases) {
        SCOPED_TRACE(carrier.name);
        Bytes target;
        ASSERT_TRUE(make_carrier_target(carrier.kind, &target));
        openmeta::ExecutePreparedTransferSnapshotOptions seed;
        seed.prepare                    = prepare_request_for(carrier);
        seed.prepare.include_exif_app1  = false;
        seed.prepare.include_iptc_app13 = false;
        seed.prepare.xmp_project_exif   = false;
        seed.prepare.xmp_project_iptc   = false;
        seed.execute.edit_apply         = true;
        const auto embedded
            = openmeta::execute_prepared_transfer_snapshot(embedded_snapshot,
                                                           target, seed);
        ASSERT_EQ(embedded.prepared.prepare.status,
                  openmeta::TransferStatus::Ok);
        ASSERT_EQ(embedded.execute.edit_plan_status,
                  openmeta::TransferStatus::Ok);
        ASSERT_EQ(embedded.execute.edit_apply.status,
                  openmeta::TransferStatus::Ok);
        Bytes sidecar;
        ASSERT_TRUE(
            build_portable_xmp_sidecar(sidecar_snapshot.store, &sidecar));
        TemporaryDirectory directory;
        ASSERT_TRUE(directory.valid);
        const auto target_path = directory.path / "target.image";
        const std::filesystem::path sidecar_path = directory.path
                                                   / "target.xmp";
        ASSERT_TRUE(
            write_bytes_file(target_path, embedded.execute.edited_output));
        ASSERT_TRUE(write_bytes_file(sidecar_path, sidecar));
        const std::filesystem::path source_path = directory.path / "source.jpg";
        ASSERT_TRUE(write_bytes_file(source_path, source_file_bytes));
        for (size_t selected = 0U; selected < labels.size(); ++selected) {
            SCOPED_TRACE(selected);
            openmeta::ExecutePreparedTransferSnapshotOptions options;
            options.prepare                        = seed.prepare;
            options.preserve_custom_xmp_structures = true;
            options.prepare.xmp_conflict_policy
                = openmeta::XmpConflictPolicy::ExistingWins;
            options.xmp_existing_sidecar_base_path = target_path.string();
            options.xmp_existing_sidecar_mode
                = openmeta::XmpExistingSidecarMode::MergeIfPresent;
            options.xmp_existing_destination_carrier_precedence
                = selected == 1U
                      ? openmeta::XmpExistingDestinationCarrierPrecedence::
                            EmbeddedWins
                      : openmeta::XmpExistingDestinationCarrierPrecedence::
                            SidecarWins;
            options.xmp_existing_destination_embedded_mode
                = openmeta::XmpExistingDestinationEmbeddedMode::MergeIfPresent;
            options.xmp_existing_sidecar_precedence
                = selected == 2U
                      ? openmeta::XmpExistingSidecarPrecedence::SourceWins
                      : openmeta::XmpExistingSidecarPrecedence::SidecarWins;
            options.xmp_existing_destination_embedded_precedence
                = selected == 2U
                      ? openmeta::XmpExistingDestinationEmbeddedPrecedence::SourceWins
                      : openmeta::XmpExistingDestinationEmbeddedPrecedence::
                            DestinationWins;
            options.edit_target_path      = target_path.string();
            options.xmp_sidecar_base_path = target_path.string();
            options.xmp_writeback_mode
                = openmeta::XmpWritebackMode::EmbeddedAndSidecar;
            options.execute.edit_apply = true;
            const Bytes before         = embedded.execute.edited_output;
            const auto result
                = openmeta::execute_prepared_transfer_snapshot(source_snapshot,
                                                               before, options);
            ASSERT_EQ(result.prepared.prepare.status,
                      openmeta::TransferStatus::Ok);
            ASSERT_EQ(result.execute.edit_plan_status,
                      openmeta::TransferStatus::Ok);
            ASSERT_EQ(result.execute.edit_apply.status,
                      openmeta::TransferStatus::Ok);
            ASSERT_TRUE(result.prepared.xmp_existing_sidecar_loaded);
            ASSERT_TRUE(result.xmp_existing_destination_embedded_loaded);
            ASSERT_EQ(result.xmp_sidecar_status, openmeta::TransferStatus::Ok);
            openmeta::ReadTransferSourceSnapshotOptions read_options;
            read_options.preserve_custom_xmp_structures = true;
            const openmeta::ReadTransferSourceSnapshotBytesResult read
                = openmeta::read_transfer_source_snapshot_bytes(
                    result.execute.edited_output, read_options);
            ASSERT_EQ(read.status, openmeta::TransferStatus::Ok);
            expect_selected_collection(read.snapshot.store, labels[selected]);
            openmeta::MetaStore sidecar_store;
            openmeta::XmpDecodeOptions sidecar_decode_options;
            sidecar_decode_options.preserve_custom_structures = true;
            ASSERT_EQ(openmeta::decode_xmp_packet(result.xmp_sidecar_output,
                                                  sidecar_store,
                                                  openmeta::EntryFlags::None,
                                                  sidecar_decode_options)
                          .status,
                      openmeta::XmpDecodeStatus::Ok);
            sidecar_store.finalize();
            expect_selected_collection(sidecar_store, labels[selected]);
            for (const openmeta::MetaStore* selected_store :
                 { &read.snapshot.store,
                   static_cast<const openmeta::MetaStore*>(&sidecar_store) }) {
                EXPECT_TRUE(has_text(*selected_store,
                                     openmeta::make_xmp_property_key_view(
                                         openmeta::custom_xmp_test::kSchema,
                                         "OnlySource"),
                                     labels[2U]));
                EXPECT_TRUE(has_text(*selected_store,
                                     openmeta::make_xmp_property_key_view(
                                         openmeta::custom_xmp_test::kSchema,
                                         "OnlyEmbedded"),
                                     labels[1U]));
                EXPECT_TRUE(has_text(*selected_store,
                                     openmeta::make_xmp_property_key_view(
                                         openmeta::custom_xmp_test::kSchema,
                                         "OnlySidecar"),
                                     labels[0U]));
            }
            for (std::string_view other : labels) {
                if (other == labels[selected])
                    continue;
                const openmeta::MetaKeyView title_key
                    = openmeta::make_xmp_property_key_view(
                        kDcNamespace, "title[@xml:lang=x-default]");
                EXPECT_FALSE(has_text(read.snapshot.store, title_key, other));
                EXPECT_FALSE(has_text(sidecar_store, title_key, other));
            }
            openmeta::ExecutePreparedTransferFileOptions file_options;
            file_options.prepare.prepare = options.prepare;
            file_options.prepare.preserve_custom_xmp_structures = true;
            file_options.prepare.xmp_existing_sidecar_base_path
                = target_path.string();
            file_options.prepare.xmp_existing_sidecar_mode
                = options.xmp_existing_sidecar_mode;
            file_options.prepare.xmp_existing_sidecar_precedence
                = options.xmp_existing_sidecar_precedence;
            file_options.prepare.xmp_existing_destination_carrier_precedence
                = options.xmp_existing_destination_carrier_precedence;
            file_options.xmp_existing_destination_embedded_mode
                = options.xmp_existing_destination_embedded_mode;
            file_options.xmp_existing_destination_embedded_precedence
                = options.xmp_existing_destination_embedded_precedence;
            file_options.edit_target_path      = target_path.string();
            file_options.xmp_sidecar_base_path = target_path.string();
            file_options.xmp_writeback_mode    = options.xmp_writeback_mode;
            file_options.execute.edit_apply    = true;
            const auto from_file = openmeta::execute_prepared_transfer_file(
                source_path.string().c_str(), file_options);
            ASSERT_EQ(from_file.prepared.file_status,
                      openmeta::TransferFileStatus::Ok);
            ASSERT_EQ(from_file.prepared.prepare.status,
                      openmeta::TransferStatus::Ok);
            ASSERT_GT(from_file.prepared.read.scan.written, 256U);
            ASSERT_EQ(from_file.execute.edit_apply.status,
                      openmeta::TransferStatus::Ok);
            const auto file_read = openmeta::read_transfer_source_snapshot_bytes(
                from_file.execute.edited_output, read_options);
            ASSERT_EQ(file_read.status, openmeta::TransferStatus::Ok);
            expect_selected_collection(file_read.snapshot.store,
                                       labels[selected]);
            expect_media_and_unmanaged_bytes(carrier.kind, before,
                                             from_file.execute.edited_output);
            if (carrier.kind == CarrierKind::Jpeg && selected == 1U) {
                constexpr std::array<std::byte, 4U> invalid_packet {
                    std::byte { '<' }, std::byte { 'b' }, std::byte { 'a' },
                    std::byte { 'd' }
                };
                ASSERT_TRUE(write_bytes_file(sidecar_path, invalid_packet));
                const auto refused
                    = openmeta::execute_prepared_transfer_snapshot(
                        source_snapshot, before, options);
                EXPECT_FALSE(refused.prepared.xmp_existing_sidecar_loaded);
                EXPECT_NE(refused.prepared.xmp_existing_sidecar_status,
                          openmeta::TransferStatus::Ok);
                EXPECT_TRUE(refused.xmp_existing_destination_embedded_loaded);
                // A valid higher-priority packet cannot repair a damaged
                // input provider. Never publish a partially merged image.
                EXPECT_EQ(refused.prepared.prepare.code,
                          openmeta::PrepareTransferCode::XmpPackFailed);
                EXPECT_EQ(refused.prepared.prepare.status,
                          openmeta::TransferStatus::Malformed);
                EXPECT_TRUE(refused.prepared.bundle.blocks.empty());
                EXPECT_TRUE(refused.execute.edited_output.empty());
                EXPECT_TRUE(refused.xmp_sidecar_output.empty());
                ASSERT_TRUE(write_bytes_file(sidecar_path, sidecar));
            }
            EXPECT_EQ(embedded.execute.edited_output, before);
            expect_media_and_unmanaged_bytes(carrier.kind, before,
                                             result.execute.edited_output);
        }
    }
}

TEST(MetadataReconcileTransfer,
     StructuredRootsWithoutContainerMarkerUseWholeProviderPrecedence)
{
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
    GTEST_SKIP() << "Expat is required for XMP structure readback.";
#endif
    openmeta::TransferSourceSnapshot source_snapshot;
    openmeta::TransferSourceSnapshot destination_snapshot;
    ASSERT_TRUE(
        make_history_snapshot("source event", "S", "2020", &source_snapshot));
    ASSERT_TRUE(make_history_snapshot("destination event", "D", {},
                                      &destination_snapshot));
    Bytes target;
    ASSERT_TRUE(make_carrier_target(CarrierKind::Jpeg, &target));

    openmeta::ExecutePreparedTransferSnapshotOptions seed;
    seed.prepare.target_format        = openmeta::TransferTargetFormat::Jpeg;
    seed.prepare.include_exif_app1    = false;
    seed.prepare.include_iptc_app13   = false;
    seed.prepare.xmp_project_exif     = false;
    seed.prepare.xmp_project_iptc     = false;
    seed.prepare.xmp_include_existing = true;
    seed.prepare.xmp_existing_namespace_policy
        = openmeta::XmpExistingNamespacePolicy::PreserveCustom;
    seed.preserve_custom_xmp_structures = true;
    seed.execute.edit_apply             = true;
    const auto embedded
        = openmeta::execute_prepared_transfer_snapshot(destination_snapshot,
                                                       target, seed);
    ASSERT_EQ(embedded.prepared.prepare.status, openmeta::TransferStatus::Ok);
    ASSERT_EQ(embedded.execute.edit_apply.status, openmeta::TransferStatus::Ok);

    openmeta::ExecutePreparedTransferSnapshotOptions merge = seed;
    merge.xmp_existing_destination_embedded_mode
        = openmeta::XmpExistingDestinationEmbeddedMode::MergeIfPresent;
    merge.xmp_existing_destination_embedded_precedence
        = openmeta::XmpExistingDestinationEmbeddedPrecedence::DestinationWins;
    for (const bool custom : { false, true }) {
        SCOPED_TRACE(custom);
        merge.preserve_custom_xmp_structures = custom;
        merge.prepare.xmp_existing_namespace_policy
            = custom ? openmeta::XmpExistingNamespacePolicy::PreserveCustom
                     : openmeta::XmpExistingNamespacePolicy::KnownPortableOnly;
        const auto result = openmeta::execute_prepared_transfer_snapshot(
            source_snapshot, embedded.execute.edited_output, merge);
        ASSERT_EQ(result.prepared.prepare.status, openmeta::TransferStatus::Ok);
        ASSERT_TRUE(result.xmp_existing_destination_embedded_loaded);
        ASSERT_EQ(result.execute.edit_apply.status,
                  openmeta::TransferStatus::Ok);

        openmeta::ReadTransferSourceSnapshotOptions read_options;
        read_options.preserve_custom_xmp_structures = true;
        const auto read = openmeta::read_transfer_source_snapshot_bytes(
            result.execute.edited_output, read_options);
        ASSERT_EQ(read.status, openmeta::TransferStatus::Ok);
        constexpr std::string_view kXmpMmNamespace
            = "http://ns.adobe.com/xap/1.0/mm/";
        EXPECT_TRUE(has_text(read.snapshot.store,
                             openmeta::make_xmp_property_key_view(
                                 kXmpMmNamespace, "History[1]/stEvt:action"),
                             "destination event"));
        EXPECT_TRUE(
            has_text(read.snapshot.store,
                     openmeta::make_xmp_property_key_view(
                         kXmpMmNamespace, "History[1]/stEvt:instanceID"),
                     "D"));
        EXPECT_FALSE(has_text(read.snapshot.store,
                              openmeta::make_xmp_property_key_view(
                                  kXmpMmNamespace, "History[1]/stEvt:action"),
                              "source event"));
        EXPECT_TRUE(read.snapshot.store
                        .find_all(openmeta::make_xmp_property_key_view(
                            kXmpMmNamespace, "History[1]/stEvt:when"))
                        .empty());
    }
}
}  // namespace
