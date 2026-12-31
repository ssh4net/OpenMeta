// SPDX-License-Identifier: Apache-2.0

#include "../src/openmeta/psd_edit_internal.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string_view>
#include <vector>

namespace openmeta {
namespace {

    using Bytes = std::vector<std::byte>;

    static uint8_t byte_at(std::span<const std::byte> bytes, size_t offset)
    {
        return std::to_integer<uint8_t>(bytes[offset]);
    }

    static uint16_t read_u16be(std::span<const std::byte> bytes, size_t offset)
    {
        return static_cast<uint16_t>(
            (static_cast<uint16_t>(byte_at(bytes, offset)) << 8U)
            | static_cast<uint16_t>(byte_at(bytes, offset + 1U)));
    }

    static uint32_t read_u32be(std::span<const std::byte> bytes, size_t offset)
    {
        return (static_cast<uint32_t>(byte_at(bytes, offset)) << 24U)
               | (static_cast<uint32_t>(byte_at(bytes, offset + 1U)) << 16U)
               | (static_cast<uint32_t>(byte_at(bytes, offset + 2U)) << 8U)
               | static_cast<uint32_t>(byte_at(bytes, offset + 3U));
    }

    static void append_u16be(Bytes* bytes, uint16_t value)
    {
        bytes->push_back(static_cast<std::byte>(value >> 8U));
        bytes->push_back(static_cast<std::byte>(value & 0xFFU));
    }

    static void append_u32be(Bytes* bytes, uint32_t value)
    {
        bytes->push_back(static_cast<std::byte>(value >> 24U));
        bytes->push_back(static_cast<std::byte>((value >> 16U) & 0xFFU));
        bytes->push_back(static_cast<std::byte>((value >> 8U) & 0xFFU));
        bytes->push_back(static_cast<std::byte>(value & 0xFFU));
    }

    static void append_text(Bytes* bytes, std::string_view text)
    {
        for (const char value : text) {
            bytes->push_back(
                static_cast<std::byte>(static_cast<uint8_t>(value)));
        }
    }

    static void append_resource(Bytes* resources, uint16_t id,
                                std::string_view name,
                                std::span<const std::byte> payload)
    {
        append_text(resources, "8BIM");
        append_u16be(resources, id);
        resources->push_back(static_cast<std::byte>(name.size()));
        append_text(resources, name);
        if (((name.size() + 1U) & 1U) != 0U) {
            resources->push_back(std::byte { 0x7FU });
        }
        append_u32be(resources, static_cast<uint32_t>(payload.size()));
        resources->insert(resources->end(), payload.begin(), payload.end());
        if ((payload.size() & 1U) != 0U) {
            resources->push_back(std::byte { 0x6EU });
        }
    }

    static Bytes make_psd(std::span<const std::byte> resources,
                          std::span<const std::byte> layer_data = {})
    {
        Bytes bytes;
        append_text(&bytes, "8BPS");
        append_u16be(&bytes, 1U);
        for (uint32_t index = 0U; index < 6U; ++index) {
            bytes.push_back(std::byte { 0U });
        }
        append_u16be(&bytes, 1U);
        append_u32be(&bytes, 1U);
        append_u32be(&bytes, 1U);
        append_u16be(&bytes, 8U);
        append_u16be(&bytes, 1U);
        append_u32be(&bytes, 0U);
        append_u32be(&bytes, static_cast<uint32_t>(resources.size()));
        bytes.insert(bytes.end(), resources.begin(), resources.end());
        append_u32be(&bytes, static_cast<uint32_t>(layer_data.size()));
        bytes.insert(bytes.end(), layer_data.begin(), layer_data.end());
        append_u16be(&bytes, 0U);
        bytes.push_back(std::byte { 0xA5U });
        return bytes;
    }

    static size_t resource_end(std::span<const std::byte> psd)
    {
        return 34U + read_u32be(psd, 30U);
    }

    static size_t find_resource(std::span<const std::byte> psd, uint16_t id)
    {
        const size_t end = resource_end(psd);
        size_t offset    = 34U;
        while (offset < end) {
            if (end - offset < 12U
                || byte_at(psd, offset) != static_cast<uint8_t>('8')
                || byte_at(psd, offset + 1U) != static_cast<uint8_t>('B')
                || byte_at(psd, offset + 2U) != static_cast<uint8_t>('I')
                || byte_at(psd, offset + 3U) != static_cast<uint8_t>('M')) {
                return std::numeric_limits<size_t>::max();
            }
            const uint8_t name_size  = byte_at(psd, offset + 6U);
            const size_t pascal_size = (static_cast<size_t>(name_size) + 2U)
                                       & ~size_t { 1U };
            const size_t size_offset = offset + 6U + pascal_size;
            const uint32_t data_size = read_u32be(psd, size_offset);
            const size_t record_size = 10U + pascal_size
                                       + ((static_cast<size_t>(data_size) + 1U)
                                          & ~size_t { 1U });
            if (read_u16be(psd, offset + 4U) == id) {
                return offset;
            }
            if (record_size > end - offset) {
                return std::numeric_limits<size_t>::max();
            }
            offset += record_size;
        }
        return std::numeric_limits<size_t>::max();
    }

    static void update_resource_size(Bytes* psd, uint32_t size)
    {
        (*psd)[30U] = static_cast<std::byte>((size >> 24U) & 0xFFU);
        (*psd)[31U] = static_cast<std::byte>((size >> 16U) & 0xFFU);
        (*psd)[32U] = static_cast<std::byte>((size >> 8U) & 0xFFU);
        (*psd)[33U] = static_cast<std::byte>(size & 0xFFU);
    }

    static void insert_resource(Bytes* psd, uint16_t id, std::string_view name,
                                std::span<const std::byte> payload)
    {
        Bytes record;
        append_resource(&record, id, name, payload);
        const size_t end = resource_end(*psd);
        psd->insert(psd->begin() + static_cast<std::ptrdiff_t>(end),
                    record.begin(), record.end());
        update_resource_size(psd, read_u32be(*psd, 30U)
                                      + static_cast<uint32_t>(record.size()));
    }

    static size_t resource_data_offset(std::span<const std::byte> psd,
                                       size_t resource_offset)
    {
        const uint8_t name_size  = byte_at(psd, resource_offset + 6U);
        const size_t pascal_size = (static_cast<size_t>(name_size) + 2U)
                                   & ~size_t { 1U };
        return resource_offset + 10U + pascal_size;
    }

    static void remove_resource(Bytes* psd, uint16_t id)
    {
        const size_t offset = find_resource(*psd, id);
        if (offset == std::numeric_limits<size_t>::max()) {
            return;
        }
        const uint8_t name_size  = byte_at(*psd, offset + 6U);
        const size_t pascal_size = (static_cast<size_t>(name_size) + 2U)
                                   & ~size_t { 1U };
        const size_t size_offset = offset + 6U + pascal_size;
        const uint32_t data_size = read_u32be(*psd, size_offset);
        const size_t record_size = 10U + pascal_size
                                   + ((static_cast<size_t>(data_size) + 1U)
                                      & ~size_t { 1U });
        psd->erase(psd->begin() + static_cast<std::ptrdiff_t>(offset),
                   psd->begin()
                       + static_cast<std::ptrdiff_t>(offset + record_size));
        const uint32_t resource_size = read_u32be(*psd, 30U);
        const uint32_t updated_size  = resource_size
                                      - static_cast<uint32_t>(record_size);
        update_resource_size(psd, updated_size);
    }

    TEST(PsdCreationWire, SelectedExifEditPreservesResourceNameAndOtherBytes)
    {
        constexpr std::array<std::byte, 3U> kOther = {
            std::byte { 0x31U },
            std::byte { 0x32U },
            std::byte { 0x33U },
        };
        constexpr std::array<std::byte, 3U> kExif = {
            std::byte { 0x01U },
            std::byte { 0x02U },
            std::byte { 0x03U },
        };
        constexpr std::array<std::byte, 1U> kAlternateExif = {
            std::byte { 0x04U },
        };
        constexpr std::array<std::byte, 2U> kXmp = {
            std::byte { '<' },
            std::byte { 'x' },
        };
        constexpr std::array<std::byte, 3U> kIptc = {
            std::byte { 0x1CU },
            std::byte { 0x02U },
            std::byte { 0x05U },
        };
        constexpr std::array<std::byte, 16U> kDigest {};
        constexpr std::array<std::byte, 1U> kLayer { std::byte { 0x77U } };
        Bytes resources;
        append_resource(&resources, 0x1234U, "keep", kOther);
        append_resource(&resources, 0x0422U, "camera", kExif);
        append_resource(&resources, 0x0423U, "alternate", kAlternateExif);
        append_resource(&resources, 0x0404U, "iptc", kIptc);
        append_resource(&resources, 0x0425U, "digest", kDigest);
        const Bytes before = make_psd(resources, kLayer);

        Bytes after              = before;
        const size_t exif_offset = find_resource(after, 0x0422U);
        ASSERT_NE(exif_offset, std::numeric_limits<size_t>::max());
        after[resource_data_offset(after, exif_offset)] = std::byte { 0xA1U };
        EXPECT_TRUE(psd_edit_internal::verify_creation(before, after, true,
                                                       false, false));

        Bytes changed_other       = after;
        const size_t other_offset = find_resource(changed_other, 0x1234U);
        ASSERT_NE(other_offset, std::numeric_limits<size_t>::max());
        changed_other[resource_data_offset(changed_other, other_offset)]
            = std::byte { 0xB1U };
        EXPECT_FALSE(psd_edit_internal::verify_creation(before, changed_other,
                                                        true, false, false));

        Bytes changed_other_padding   = after;
        const size_t padding_resource = find_resource(changed_other_padding,
                                                      0x1234U);
        ASSERT_NE(padding_resource, std::numeric_limits<size_t>::max());
        changed_other_padding[resource_data_offset(changed_other_padding,
                                                   padding_resource)
                              + kOther.size()]
            = std::byte { 0x55U };
        EXPECT_FALSE(psd_edit_internal::verify_creation(before,
                                                        changed_other_padding,
                                                        true, false, false));

        Bytes dropped_alternate = after;
        remove_resource(&dropped_alternate, 0x0423U);
        EXPECT_FALSE(psd_edit_internal::verify_creation(before,
                                                        dropped_alternate, true,
                                                        false, false));

        Bytes changed_name             = after;
        changed_name[exif_offset + 7U] = std::byte { 'C' };
        EXPECT_FALSE(psd_edit_internal::verify_creation(before, changed_name,
                                                        true, false, false));

        Bytes missing_exif = after;
        remove_resource(&missing_exif, 0x0422U);
        EXPECT_FALSE(psd_edit_internal::verify_creation(before, missing_exif,
                                                        true, false, false));

        Bytes duplicate_exif = after;
        insert_resource(&duplicate_exif, 0x0422U, "camera", kExif);
        EXPECT_FALSE(psd_edit_internal::verify_creation(before, duplicate_exif,
                                                        true, false, false));

        Bytes duplicate_input = before;
        insert_resource(&duplicate_input, 0x0422U, "camera", kExif);
        EXPECT_FALSE(psd_edit_internal::verify_creation(duplicate_input, after,
                                                        true, false, false));

        Bytes added_xmp = before;
        insert_resource(&added_xmp, 0x0424U, "xmp", kXmp);
        EXPECT_TRUE(psd_edit_internal::verify_creation(before, added_xmp, false,
                                                       true, false));

        Bytes changed_prefix = after;
        changed_prefix[25U]  = std::byte { 0U };
        EXPECT_FALSE(psd_edit_internal::verify_creation(before, changed_prefix,
                                                        true, false, false));

        Bytes changed_layer                             = after;
        changed_layer[resource_end(changed_layer) + 4U] = std::byte { 0x11U };
        EXPECT_FALSE(psd_edit_internal::verify_creation(before, changed_layer,
                                                        true, false, false));

        Bytes changed_composite = after;
        changed_composite[resource_end(changed_composite) + 7U]
            = std::byte { 0x12U };
        EXPECT_FALSE(psd_edit_internal::verify_creation(before,
                                                        changed_composite, true,
                                                        false, false));

        Bytes changed_iptc         = before;
        const size_t iptc_resource = find_resource(changed_iptc, 0x0404U);
        ASSERT_NE(iptc_resource, std::numeric_limits<size_t>::max());
        changed_iptc[resource_data_offset(changed_iptc, iptc_resource)]
            = std::byte { 0xFFU };
        remove_resource(&changed_iptc, 0x0425U);
        EXPECT_TRUE(psd_edit_internal::verify_creation(before, changed_iptc,
                                                       false, false, true));
    }

    TEST(PsdCreationWire, IptcDigestIsPreservedOrClearedByEditState)
    {
        constexpr std::array<std::byte, 3U> kIptc = {
            std::byte { 0x1CU },
            std::byte { 0x02U },
            std::byte { 0x05U },
        };
        constexpr std::array<std::byte, 16U> kDigest {};
        Bytes resources;
        append_resource(&resources, 0x0404U, "iptc", kIptc);
        append_resource(&resources, 0x0425U, "digest", kDigest);
        const Bytes before = make_psd(resources);
        EXPECT_TRUE(psd_edit_internal::verify_creation(before, before, false,
                                                       false, false));

        Bytes digest_dropped = before;
        remove_resource(&digest_dropped, 0x0425U);
        EXPECT_FALSE(psd_edit_internal::verify_creation(before, digest_dropped,
                                                        false, false, false));

        Bytes iptc_changed       = before;
        const size_t iptc_offset = find_resource(iptc_changed, 0x0404U);
        ASSERT_NE(iptc_offset, std::numeric_limits<size_t>::max());
        iptc_changed[resource_data_offset(iptc_changed, iptc_offset)]
            = std::byte { 0xFFU };
        remove_resource(&iptc_changed, 0x0425U);
        EXPECT_TRUE(psd_edit_internal::verify_creation(before, iptc_changed,
                                                       false, false, true));

        Bytes stale_digest_retained = before;
        const size_t retained_iptc  = find_resource(stale_digest_retained,
                                                    0x0404U);
        ASSERT_NE(retained_iptc, std::numeric_limits<size_t>::max());
        stale_digest_retained[resource_data_offset(stale_digest_retained,
                                                   retained_iptc)]
            = std::byte { 0xEEU };
        EXPECT_FALSE(psd_edit_internal::verify_creation(before,
                                                        stale_digest_retained,
                                                        false, false, true));

        constexpr std::array<std::byte, 15U> kUnusualDigest {};
        Bytes unusual_resources;
        append_resource(&unusual_resources, 0x0404U, "iptc", kIptc);
        append_resource(&unusual_resources, 0x0425U, "digest", kUnusualDigest);
        const Bytes unusual_before = make_psd(unusual_resources);
        Bytes unusual_after        = unusual_before;
        const size_t unusual_iptc  = find_resource(unusual_after, 0x0404U);
        ASSERT_NE(unusual_iptc, std::numeric_limits<size_t>::max());
        unusual_after[resource_data_offset(unusual_after, unusual_iptc)]
            = std::byte { 0xAAU };
        remove_resource(&unusual_after, 0x0425U);
        EXPECT_FALSE(psd_edit_internal::verify_creation(unusual_before,
                                                        unusual_after, false,
                                                        false, true));
    }

    TEST(PsdCreationWire, ValidatesMalformedAndPreservesZeroResourceTail)
    {
        constexpr std::array<std::byte, 2U> kTail = {
            std::byte { 0U },
            std::byte { 0U },
        };
        constexpr std::array<std::byte, 2U> kOther = {
            std::byte { 0x31U },
            std::byte { 0x32U },
        };
        Bytes resources;
        append_resource(&resources, 0x1234U, "keep", kOther);
        resources.insert(resources.end(), kTail.begin(), kTail.end());
        const Bytes before = make_psd(resources);
        EXPECT_TRUE(psd_edit_internal::verify_creation(before, before, false,
                                                       false, false));

        Bytes changed_tail                            = before;
        changed_tail[resource_end(changed_tail) - 1U] = std::byte { 1U };
        EXPECT_FALSE(psd_edit_internal::verify_creation(before, changed_tail,
                                                        false, false, false));

        Bytes malformed = before;
        malformed[34U]  = std::byte { 'X' };
        EXPECT_FALSE(psd_edit_internal::verify_creation(before, malformed,
                                                        false, false, false));
    }

}  // namespace
}  // namespace openmeta
