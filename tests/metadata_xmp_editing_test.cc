// SPDX-License-Identifier: Apache-2.0

#include "openmeta/meta_flags.h"
#include "openmeta/meta_key.h"
#include "openmeta/meta_store.h"
#include "openmeta/meta_value.h"
#include "openmeta/metadata_xmp_editing.h"
#include "openmeta/xmp_decode.h"
#include "openmeta/xmp_dump.h"
#include "openmeta/xmp_structure.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace openmeta {
namespace {

    static constexpr std::string_view kIptcCore
        = "http://iptc.org/std/Iptc4xmpCore/1.0/xmlns/";
    static constexpr std::string_view kIptcExt
        = "http://iptc.org/std/Iptc4xmpExt/2008-02-29/";
    static constexpr std::string_view kPlus
        = "http://ns.useplus.org/ldf/xmp/1.0/";
    static constexpr std::string_view kDc
        = "http://purl.org/dc/elements/1.1/";
    static constexpr std::string_view kXmpRights
        = "http://ns.adobe.com/xap/1.0/rights/";
    static constexpr std::string_view kMwgRegions
        = "http://www.metadataworkinggroup.com/schemas/regions/";
    static constexpr std::string_view kStArea
        = "http://ns.adobe.com/xmp/sType/Area#";
    static constexpr std::string_view kDeviceDepth
        = "http://ns.google.com/photos/dd/1.0/device/";
    static constexpr std::string_view kDeviceProfile
        = "http://ns.google.com/photos/dd/1.0/profile/";
    static constexpr std::string_view kCustomFixture = "urn:example:safe";

    static void add_xmp_text(
        MetaStore* store, std::string_view schema, std::string_view path,
        std::string_view value, uint32_t order,
        EntryFlags flags = EntryFlags::None, BlockId block = kInvalidBlockId,
        WireType wire_type = {}, uint32_t wire_count = 0U)
    {
        Entry entry;
        entry.key = make_xmp_property_key(store->arena(), schema, path);
        entry.value = make_text(store->arena(), value, TextEncoding::Utf8);
        entry.origin.block          = block;
        entry.origin.order_in_block = order;
        entry.origin.wire_type      = wire_type;
        entry.origin.wire_count     = wire_count;
        entry.flags                 = flags;
        ASSERT_NE(store->add_entry(entry), kInvalidEntryId);
    }

    static MetadataAuthoringEntry authoring_text(std::string_view schema,
                                                 std::string_view path,
                                                 std::string_view value)
    {
        MetaKeyView key;
        key.kind = MetaKeyKind::XmpProperty;
        key.data.xmp_property.schema_ns     = schema;
        key.data.xmp_property.property_path = path;
        return MetadataAuthoringEntry {
            key,
            make_value_view_text(value, TextEncoding::Utf8),
            WireType {},
            0U,
        };
    }

    static MetadataXmpEditingOperation make_operation(
        MetadataXmpEditingOperationKind kind, std::string_view schema,
        std::string_view scope,
        std::span<const MetadataAuthoringEntry> entries = {})
    {
        MetadataXmpEditingOperation operation;
        operation.kind        = kind;
        operation.schema_ns  = schema;
        operation.property_path = scope;
        operation.entries    = entries;
        return operation;
    }

    static const Entry* find_any(const MetaStore& store,
                                 std::string_view schema,
                                 std::string_view path)
    {
        const std::span<const Entry> entries = store.entries();
        for (size_t i = 0U; i < entries.size(); ++i) {
            const Entry& entry = entries[i];
            if (entry.key.kind != MetaKeyKind::XmpProperty)
                continue;
            const std::span<const std::byte> entry_schema = store.arena().span(
                entry.key.data.xmp_property.schema_ns);
            const std::span<const std::byte> entry_path = store.arena().span(
                entry.key.data.xmp_property.property_path);
            if (entry_schema.size()
                    != entry.key.data.xmp_property.schema_ns.size
                || entry_path.size()
                       != entry.key.data.xmp_property.property_path.size)
                continue;
            const std::string_view schema_view(
                reinterpret_cast<const char*>(entry_schema.data()),
                entry_schema.size());
            const std::string_view path_view(
                reinterpret_cast<const char*>(entry_path.data()),
                entry_path.size());
            if (schema_view == schema && path_view == path)
                return &entry;
        }
        return nullptr;
    }

    static std::string_view active_value_for(const MetaStore& store,
                                             std::string_view schema,
                                             std::string_view path)
    {
        const MetaKeyView key = make_xmp_property_key_view(schema, path);
        const std::span<const EntryId> ids = store.find_all(key);
        if (ids.size() != 1U)
            return {};
        const Entry& entry = store.entry(ids[0]);
        const std::span<const std::byte> bytes
            = store.arena().span(entry.value.data.span);
        if (bytes.size() != entry.value.count || bytes.empty())
            return {};
        return std::string_view(reinterpret_cast<const char*>(bytes.data()),
                                bytes.size());
    }

    static void add_sentinel(MetaStore* store)
    {
        add_xmp_text(store, kIptcExt, "LocationShown[9]/City", "sentinel",
                     0U);
        store->finalize();
    }

    static void expect_sentinel(const MetaStore& store)
    {
        EXPECT_EQ(active_value_for(store, kIptcExt,
                                   "LocationShown[9]/City"),
                  "sentinel");
        EXPECT_EQ(store.entries().size(), 1U);
    }

    static std::string unknown_qualified_name(std::string_view schema,
                                              std::string_view local_name)
    {
        static constexpr char kHex[] = "0123456789abcdef";
        std::string path             = "nsu_";
        for (const char character : schema) {
            const uint8_t value = static_cast<uint8_t>(character);
            path.push_back(kHex[(value >> 4U) & 0x0fU]);
            path.push_back(kHex[value & 0x0fU]);
        }
        path.push_back(':');
        path.append(local_name);
        return path;
    }

    static std::string make_mwg_regions_packet(std::string_view container)
    {
        std::string packet
            = "<x:xmpmeta xmlns:x='adobe:ns:meta/' "
              "xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#' "
              "xmlns:mwg-rs='http://www.metadataworkinggroup.com/schemas/regions/' "
              "xmlns:stArea='http://ns.adobe.com/xmp/sType/Area#' "
              "xmlns:stDim='http://ns.adobe.com/xap/1.0/sType/Dimensions#' "
              "xmlns:test='urn:example:safe'><rdf:RDF><rdf:Description>"
              "<mwg-rs:Regions rdf:parseType='Resource'>"
              "<mwg-rs:AppliedToDimensions stDim:w='640' stDim:h='480' "
              "stDim:unit='pixel'/>"
              "<mwg-rs:RegionList><rdf:";
        packet.append(container);
        packet.append(">");
        for (int i = 1; i <= 3; ++i) {
            packet.append("<rdf:li><rdf:Description mwg-rs:Type='Person ");
            packet.append(std::to_string(i));
            packet.append("'><mwg-rs:Area stArea:x='0.");
            packet.append(std::to_string(2 * i - 1));
            packet.append("' stArea:y='0.");
            packet.append(std::to_string(2 * i));
            packet.append(
                "' stArea:w='0.2' stArea:h='0.3' stArea:unit='normalized'/>"
                "<mwg-rs:Extensions test:ConfidenceLevel='");
            packet.append(std::to_string(i));
            packet.append("'/></rdf:Description></rdf:li>");
        }
        packet.append("</rdf:");
        packet.append(container);
        packet.append("></mwg-rs:RegionList></mwg-rs:Regions>"
                      "</rdf:Description></rdf:RDF></x:xmpmeta>");
        return packet;
    }

    static std::string make_device_profiles_packet()
    {
        return "<x:xmpmeta xmlns:x='adobe:ns:meta/' "
               "xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#' "
               "xmlns:device='http://ns.google.com/photos/dd/1.0/device/' "
               "xmlns:profile='http://ns.google.com/photos/dd/1.0/profile/' "
               "xmlns:test='urn:example:safe'><rdf:RDF><rdf:Description>"
               "<device:Group rdf:parseType='Resource'>"
               "<device:Make>Depth lens</device:Make>"
               "<device:Profiles><rdf:Seq>"
               "<rdf:li rdf:parseType='Resource'><rdf:value "
               "rdf:parseType='Resource'><profile:Type>Wide</profile:Type>"
               "<profile:CameraIndices><rdf:Seq><rdf:li>0</rdf:li>"
               "<rdf:li>1</rdf:li></rdf:Seq></profile:CameraIndices>"
               "</rdf:value><rdf:type>test:DeviceProfile</rdf:type>"
               "</rdf:li>"
               "<rdf:li rdf:parseType='Resource'><rdf:value "
               "rdf:parseType='Resource'><profile:Type>Portrait</profile:Type>"
               "<profile:CameraIndices><rdf:Seq><rdf:li>4</rdf:li>"
               "<rdf:li>5</rdf:li><rdf:li>6</rdf:li></rdf:Seq>"
               "</profile:CameraIndices></rdf:value>"
               "<rdf:type>test:DeviceProfile</rdf:type></rdf:li>"
               "</rdf:Seq></device:Profiles></device:Group>"
               "</rdf:Description></rdf:RDF></x:xmpmeta>";
    }

    static bool decode_custom_packet(std::span<const std::byte> packet,
                                     MetaStore* store)
    {
        XmpDecodeOptions options;
        options.preserve_custom_structures = true;
        const auto result = decode_xmp_packet(packet, *store, EntryFlags::None,
                                              options);
        if (result.status != XmpDecodeStatus::Ok)
            return false;
        store->finalize();
        return true;
    }

    static bool roundtrip_custom_packet(const MetaStore& store,
                                        MetaStore* decoded)
    {
        XmpSidecarRequest request;
        request.format               = XmpSidecarFormat::Portable;
        request.include_existing_xmp = true;
        request.portable_existing_namespace_policy
            = XmpExistingNamespacePolicy::PreserveCustom;
        std::vector<std::byte> packet;
        return dump_xmp_sidecar(store, &packet, request).status
                   == XmpDumpStatus::Ok
               && decode_custom_packet(packet, decoded);
    }

    static XmpContainerKind active_container_kind(const MetaStore& store,
                                                  std::string_view schema,
                                                  std::string_view path)
    {
        const MetaKeyView key = make_xmp_property_key_view(schema, path);
        const std::span<const EntryId> ids = store.find_all(key);
        if (ids.size() != 1U)
            return XmpContainerKind::None;
        return xmp_container_kind(store.entry(ids[0]));
    }

    TEST(MetadataXmpEditing, DetachedXmpPreservesTreeDuplicatesAndHistory)
    {
        MetaStore source;
        const BlockId first  = source.add_block({});
        const BlockId second = source.add_block({});
        Entry invalid;
        invalid.key   = make_exif_tag_key(source.arena(), "exififd", 0x829dU);
        invalid.value = make_urational(1U, 0U);
        invalid.origin.block = first;
        ASSERT_NE(source.add_entry(invalid), kInvalidEntryId);
        Entry declaration;
        declaration.key = make_xmp_property_key(source.arena(), kCustomFixture,
                                                "Samples");
        declaration.origin.block = second;
        declaration.origin.wire_type
            = make_xmp_container_entry(kCustomFixture, "Samples",
                                       XmpContainerKind::Seq)
                  .wire_type;
        ASSERT_NE(source.add_entry(declaration), kInvalidEntryId);
        add_xmp_text(&source, kCustomFixture, "Samples[1]", "one", 1U,
                     EntryFlags::Dirty, second);
        add_xmp_text(&source, kCustomFixture, "Old", "gone", 2U,
                     EntryFlags::Deleted | EntryFlags::Dirty, second);
        add_xmp_text(&source, kCustomFixture, "Repeat", "first", 3U);
        add_xmp_text(&source, kCustomFixture, "Repeat", "second", 4U);
        source.finalize();
        ASSERT_FALSE(validate_store(source).ok());

        MetaStore selected;
        ASSERT_TRUE(extract_xmp_store(source, &selected).ok());
        EXPECT_EQ(source.entries().size(), 6U);
        EXPECT_EQ(source.block_count(), 2U);
        EXPECT_NE(source.arena().bytes().data(),
                  selected.arena().bytes().data());
        EXPECT_LT(selected.arena().bytes().size(),
                  source.arena().bytes().size());
        source = MetaStore {};
        ASSERT_EQ(selected.entries().size(), 5U);
        ASSERT_EQ(selected.block_count(), 1U);
        EXPECT_TRUE(selected.is_finalized());
        for (EntryId id = 0U; id < selected.entries().size(); ++id) {
            EXPECT_EQ(selected.entry(id).key.kind, MetaKeyKind::XmpProperty);
            EXPECT_EQ(selected.entry(id).origin.block, 0U);
            EXPECT_EQ(selected.entry(id).origin.order_in_block, id);
        }
        EXPECT_EQ(active_container_kind(selected, kCustomFixture, "Samples"),
                  XmpContainerKind::Seq);
        EXPECT_EQ(active_value_for(selected, kCustomFixture, "Samples[1]"),
                  "one");
        EXPECT_EQ(selected.entry(1U).flags, EntryFlags::Dirty);
        EXPECT_EQ(selected.entry(2U).flags,
                  EntryFlags::Deleted | EntryFlags::Dirty);
        EXPECT_TRUE(
            selected.find_all(make_xmp_property_key_view(kCustomFixture, "Old"))
                .empty());
        const auto repeat = selected.find_all(
            make_xmp_property_key_view(kCustomFixture, "Repeat"));
        ASSERT_EQ(repeat.size(), 2U);
        EXPECT_EQ(repeat[0], 3U);
        EXPECT_EQ(repeat[1], 4U);
        const auto replacement = authoring_text(kCustomFixture, "Samples[1]",
                                                "edited");
        const auto op = make_operation(MetadataXmpEditingOperationKind::Replace,
                                       kCustomFixture, "Samples[1]",
                                       { &replacement, 1U });
        MetaStore edited;
        ASSERT_TRUE(edit_metadata_xmp(selected, { &op, 1U }, &edited).ok());
        EXPECT_EQ(active_value_for(edited, kCustomFixture, "Samples[1]"),
                  "edited");
        EXPECT_EQ(active_value_for(selected, kCustomFixture, "Samples[1]"),
                  "one");
    }

    TEST(MetadataXmpEditing,
         DetachedXmpRejectsIncompleteOrInvalidStoreAtomically)
    {
        MetaStore output;
        add_sentinel(&output);
        MetaStore source;
        add_xmp_text(&source, kCustomFixture, "One", "value", 0U);
        add_xmp_text(&source, kCustomFixture, "Two", "second", 1U);
        EXPECT_EQ(extract_xmp_store(source, &output).status,
                  MetadataValidationStatus::InvalidMetadata);
        expect_sentinel(output);
        source.finalize();
        EXPECT_EQ(extract_xmp_store(source, nullptr).status,
                  MetadataValidationStatus::InvalidArgument);
        MetadataValidationOptions options;
        options.max_entries = 1U;
        EXPECT_EQ(extract_xmp_store(source, &source, options).status,
                  MetadataValidationStatus::LimitExceeded);
        ASSERT_EQ(source.entries().size(), 2U);
        EXPECT_EQ(active_value_for(source, kCustomFixture, "Two"), "second");
        options                 = {};
        options.max_value_bytes = 5U;
        EXPECT_EQ(extract_xmp_store(source, &output, options).status,
                  MetadataValidationStatus::LimitExceeded);
        expect_sentinel(output);
        options                 = {};
        options.max_arena_bytes = 8U;
        EXPECT_EQ(extract_xmp_store(source, &output, options).status,
                  MetadataValidationStatus::InvalidArgument);
        expect_sentinel(output);
        options.max_value_bytes = 8U;
        EXPECT_EQ(extract_xmp_store(source, &output, options).status,
                  MetadataValidationStatus::LimitExceeded);
        expect_sentinel(output);
        ASSERT_TRUE(extract_xmp_store(source, &source).ok());
        EXPECT_EQ(active_value_for(source, kCustomFixture, "One"), "value");

        MetaStore bad_origin;
        add_xmp_text(&bad_origin, kCustomFixture, "One", "value", 0U,
                     EntryFlags::None, 9U);
        bad_origin.finalize();
        EXPECT_EQ(extract_xmp_store(bad_origin, &output).status,
                  MetadataValidationStatus::InvalidMetadata);
        expect_sentinel(output);
        MetaStore malformed;
        add_xmp_text(&malformed, kCustomFixture, "Items", "wrong shape", 0U,
                     EntryFlags::None, kInvalidBlockId,
                     make_xmp_container_entry(kCustomFixture, "Items",
                                              XmpContainerKind::Seq)
                         .wire_type);
        malformed.finalize();
        EXPECT_EQ(extract_xmp_store(malformed, &output).status,
                  MetadataValidationStatus::InvalidMetadata);
        expect_sentinel(output);
        MetaStore empty;
        empty.finalize();
        ASSERT_TRUE(extract_xmp_store(empty, &output).ok());
        EXPECT_TRUE(output.is_finalized());
        EXPECT_TRUE(output.entries().empty());
        EXPECT_EQ(output.block_count(), 0U);
    }

    TEST(MetadataXmpEditing, ItemScopeOneDoesNotSelectItemTen)
    {
        MetaStore base;
        add_xmp_text(&base, kIptcExt, "LocationShown[1]/City", "First", 0U);
        add_xmp_text(&base, kIptcExt, "LocationShown[10]/City", "Tenth", 1U);
        base.finalize();

        const MetadataAuthoringEntry replacement = authoring_text(
            kIptcExt, "LocationShown[1]/City", "Edited first");
        const MetadataXmpEditingOperation operation = make_operation(
            MetadataXmpEditingOperationKind::Replace, kIptcExt,
            "LocationShown[1]", { &replacement, 1U });
        MetaStore edited;
        const MetadataXmpEditingResult result = edit_metadata_xmp(
            base, { &operation, 1U }, &edited);

        ASSERT_TRUE(result.ok())
            << metadata_xmp_editing_status_name(result.status);
        EXPECT_EQ(result.operations_applied, 1U);
        EXPECT_EQ(active_value_for(edited, kIptcExt,
                                   "LocationShown[1]/City"),
                  "Edited first");
        EXPECT_EQ(active_value_for(edited, kIptcExt,
                                   "LocationShown[10]/City"),
                  "Tenth");
    }

    TEST(MetadataXmpEditing, AcceptsEveryV1RootAndCoreNestedLeafShape)
    {
        std::array<MetadataAuthoringEntry, 13U> entries {
            authoring_text(kIptcCore,
                           "CreatorContactInfo/CiAdrRegion/CustomScalar",
                           "scalar"),
            authoring_text(kIptcCore,
                           "CreatorContactInfo/CiAdrRegion/ProvinceCode[1]",
                           "CA"),
            authoring_text(
                kIptcCore,
                "CreatorContactInfo/CiAdrRegion/ProvinceName[@xml:lang=en-US]",
                "California"),
            authoring_text(kIptcCore, "LocationCreated/City", "Kyoto"),
            authoring_text(kIptcExt,
                           "LocationShown[1]/xmp:Identifier[1]", "asset-id"),
            authoring_text(kIptcExt,
                           "LocationShown[1]/exif:GPSLatitude", "35.0"),
            authoring_text(kIptcExt, "LocationShown[1]/City", "Kyoto"),
            authoring_text(kPlus, "Licensee[1]/LicenseeName", "Archive"),
            authoring_text(kDc, "title[@xml:lang=en-US]", "Title"),
            authoring_text(kDc, "description[@xml:lang=en-US]", "Summary"),
            authoring_text(kDc, "rights[@xml:lang=en-US]", "Rights"),
            authoring_text(kXmpRights, "UsageTerms[@xml:lang=en-US]", "Use"),
            authoring_text(kXmpRights, "Owner[1]", "Owner name"),
        };
        std::array<MetadataXmpEditingOperation, 9U> operations {
            make_operation(MetadataXmpEditingOperationKind::Add, kIptcCore,
                           "CreatorContactInfo", { entries.data(), 3U }),
            make_operation(MetadataXmpEditingOperationKind::Add, kIptcCore,
                           "LocationCreated", { entries.data() + 3U, 1U }),
            make_operation(MetadataXmpEditingOperationKind::Add, kIptcExt,
                           "LocationShown[1]", { entries.data() + 4U, 3U }),
            make_operation(MetadataXmpEditingOperationKind::Add, kPlus,
                           "Licensee[1]", { entries.data() + 7U, 1U }),
            make_operation(MetadataXmpEditingOperationKind::Add, kDc, "title",
                           { entries.data() + 8U, 1U }),
            make_operation(MetadataXmpEditingOperationKind::Add, kDc,
                           "description", { entries.data() + 9U, 1U }),
            make_operation(MetadataXmpEditingOperationKind::Add, kDc, "rights",
                           { entries.data() + 10U, 1U }),
            make_operation(MetadataXmpEditingOperationKind::Add, kXmpRights,
                           "UsageTerms", { entries.data() + 11U, 1U }),
            make_operation(MetadataXmpEditingOperationKind::Add, kXmpRights,
                           "Owner", { entries.data() + 12U, 1U }),
        };
        MetaStore base;
        base.finalize();
        MetaStore edited;
        const MetadataXmpEditingResult result
            = edit_metadata_xmp(base, operations, &edited);

        ASSERT_TRUE(result.ok())
            << metadata_xmp_editing_status_name(result.status)
            << " op=" << result.failed_operation_index;
        EXPECT_EQ(result.operations_applied, operations.size());
        EXPECT_EQ(result.entries_added, entries.size());
        EXPECT_EQ(active_value_for(
                      edited, kIptcExt,
                      "LocationShown[1]/xmp:Identifier[1]"),
                  "asset-id");
        EXPECT_EQ(active_value_for(edited, kIptcExt,
                                   "LocationShown[1]/exif:GPSLatitude"),
                  "35.0");
        EXPECT_EQ(active_value_for(
                      edited, kIptcCore,
                      "CreatorContactInfo/CiAdrRegion/ProvinceName[@xml:lang=en-US]"),
                  "California");
    }

    TEST(MetadataXmpEditing, RejectsUnreadableAndTruncatedSelectedBaseLeaves)
    {
        const std::array<EntryFlags, 2U> bad_flags {
            EntryFlags::Truncated,
            EntryFlags::Unreadable,
        };
        for (const EntryFlags flags : bad_flags) {
            MetaStore base;
            add_xmp_text(&base, kIptcExt, "LocationShown[1]/City", "partial",
                         0U, flags);
            base.finalize();
            const MetadataAuthoringEntry replacement = authoring_text(
                kIptcExt, "LocationShown[1]/City", "whole");
            const MetadataXmpEditingOperation operation = make_operation(
                MetadataXmpEditingOperationKind::Replace, kIptcExt,
                "LocationShown[1]", { &replacement, 1U });
            MetaStore output;
            add_sentinel(&output);

            const MetadataXmpEditingResult result = edit_metadata_xmp(
                base, { &operation, 1U }, &output);

            EXPECT_EQ(result.status,
                      MetadataXmpEditingStatus::UnsupportedSelectedEntry);
            EXPECT_EQ(result.failed_operation_index, 0U);
            expect_sentinel(output);
        }
    }

    TEST(MetadataXmpEditing, RejectsBaseAndInputResourceAncestorCollisions)
    {
        const MetadataAuthoringEntry replacement = authoring_text(
            kIptcCore, "CreatorContactInfo/City", "replacement");
        const MetadataXmpEditingOperation replace = make_operation(
            MetadataXmpEditingOperationKind::Replace, kIptcCore,
            "CreatorContactInfo", { &replacement, 1U });
        MetaStore colliding_base;
        add_xmp_text(&colliding_base, kIptcCore, "CreatorContactInfo/Foo",
                     "scalar", 0U);
        add_xmp_text(&colliding_base, kIptcCore,
                     "CreatorContactInfo/Foo/Bar", "nested", 1U);
        colliding_base.finalize();
        MetaStore base_output;
        add_sentinel(&base_output);

        const MetadataXmpEditingResult base_result = edit_metadata_xmp(
            colliding_base, { &replace, 1U }, &base_output);

        EXPECT_EQ(base_result.status, MetadataXmpEditingStatus::ShapeCollision);
        EXPECT_EQ(base_result.failed_operation_index, 0U);
        expect_sentinel(base_output);

        std::array<MetadataAuthoringEntry, 2U> colliding_input {
            authoring_text(kIptcCore, "CreatorContactInfo/Foo", "scalar"),
            authoring_text(kIptcCore, "CreatorContactInfo/Foo/Bar", "nested"),
        };
        const MetadataXmpEditingOperation add = make_operation(
            MetadataXmpEditingOperationKind::Add, kIptcCore,
            "CreatorContactInfo", colliding_input);
        MetaStore empty;
        empty.finalize();
        MetaStore input_output;
        add_sentinel(&input_output);

        const MetadataXmpEditingResult input_result
            = edit_metadata_xmp(empty, { &add, 1U }, &input_output);

        EXPECT_EQ(input_result.status, MetadataXmpEditingStatus::ShapeCollision);
        EXPECT_EQ(input_result.failed_operation_index, 0U);
        expect_sentinel(input_output);
    }

    TEST(MetadataXmpEditing, OrderedAddReplaceRemoveUpdatesThenTombstones)
    {
        const MetadataAuthoringEntry added = authoring_text(
            kIptcExt, "LocationShown[1]/City", "First");
        const std::array<MetadataAuthoringEntry, 2U> replacements {
            authoring_text(kIptcExt, "LocationShown[1]/City", "Updated"),
            authoring_text(kIptcExt, "LocationShown[1]/CountryCode", "JP"),
        };
        const std::array<MetadataXmpEditingOperation, 3U> operations {
            make_operation(MetadataXmpEditingOperationKind::Add, kIptcExt,
                           "LocationShown[1]", { &added, 1U }),
            make_operation(MetadataXmpEditingOperationKind::Replace, kIptcExt,
                           "LocationShown[1]", replacements),
            make_operation(MetadataXmpEditingOperationKind::Remove, kIptcExt,
                           "LocationShown[1]"),
        };
        MetaStore base;
        base.finalize();
        MetaStore edited;
        const MetadataXmpEditingResult result
            = edit_metadata_xmp(base, operations, &edited);

        ASSERT_TRUE(result.ok())
            << metadata_xmp_editing_status_name(result.status)
            << " op=" << result.failed_operation_index;
        EXPECT_EQ(result.operations_applied, 3U);
        EXPECT_EQ(result.expanded_operations, 5U);
        EXPECT_EQ(result.entries_added, 2U);
        EXPECT_EQ(result.entries_updated, 1U);
        EXPECT_EQ(result.entries_removed, 2U);
        EXPECT_EQ(active_value_for(edited, kIptcExt,
                                   "LocationShown[1]/City"), "");
        EXPECT_EQ(active_value_for(edited, kIptcExt,
                                   "LocationShown[1]/CountryCode"), "");
        const Entry* city = find_any(edited, kIptcExt,
                                     "LocationShown[1]/City");
        const Entry* country = find_any(edited, kIptcExt,
                                        "LocationShown[1]/CountryCode");
        ASSERT_NE(city, nullptr);
        ASSERT_NE(country, nullptr);
        EXPECT_TRUE(any(city->flags, EntryFlags::Deleted));
        EXPECT_TRUE(any(city->flags, EntryFlags::Dirty));
        EXPECT_TRUE(any(country->flags, EntryFlags::Deleted));
        EXPECT_TRUE(any(country->flags, EntryFlags::Dirty));
    }

    TEST(MetadataXmpEditing, FailedLaterOperationDoesNotChangeOutput)
    {
        const MetadataAuthoringEntry added = authoring_text(
            kIptcExt, "LocationShown[1]/City", "First");
        const std::array<MetadataXmpEditingOperation, 2U> operations {
            make_operation(MetadataXmpEditingOperationKind::Add, kIptcExt,
                           "LocationShown[1]", { &added, 1U }),
            make_operation(MetadataXmpEditingOperationKind::Remove, kIptcExt,
                           "LocationShown[2]"),
        };
        MetaStore base;
        base.finalize();
        MetaStore output;
        add_sentinel(&output);

        const MetadataXmpEditingResult result
            = edit_metadata_xmp(base, operations, &output);

        EXPECT_EQ(result.status, MetadataXmpEditingStatus::ScopeNotFound);
        EXPECT_EQ(result.failed_operation_index, 1U);
        expect_sentinel(output);
    }

    TEST(MetadataXmpEditing, PreservesWireOriginAndFlagsForCommonKeys)
    {
        MetaStore base;
        const BlockId block = base.add_block(BlockInfo { 1U, 2U, 3U });
        const WireType original_wire { WireFamily::Tiff, 2U };
        add_xmp_text(&base, kIptcExt, "LocationShown[1]/City", "old", 17U,
                     EntryFlags::Derived, block, original_wire, 1U);
        add_xmp_text(&base, kIptcExt, "LocationShown[1]/CountryName", "old",
                     18U, EntryFlags::Derived, block, original_wire, 5U);
        base.finalize();

        const std::array<MetadataAuthoringEntry, 2U> replacement_entries {
            authoring_text(kIptcExt, "LocationShown[1]/City", "new"),
            authoring_text(kIptcExt, "LocationShown[1]/WorldRegion", "North"),
        };
        const MetadataXmpEditingOperation operation = make_operation(
            MetadataXmpEditingOperationKind::Replace, kIptcExt,
            "LocationShown[1]", replacement_entries);
        MetaStore edited;
        const MetadataXmpEditingResult result = edit_metadata_xmp(
            base, { &operation, 1U }, &edited);

        ASSERT_TRUE(result.ok())
            << metadata_xmp_editing_status_name(result.status);
        const Entry* city = find_any(edited, kIptcExt,
                                     "LocationShown[1]/City");
        const Entry* removed = find_any(edited, kIptcExt,
                                        "LocationShown[1]/CountryName");
        const Entry* added = find_any(edited, kIptcExt,
                                      "LocationShown[1]/WorldRegion");
        ASSERT_NE(city, nullptr);
        ASSERT_NE(removed, nullptr);
        ASSERT_NE(added, nullptr);
        EXPECT_EQ(city->origin.block, block);
        EXPECT_EQ(city->origin.order_in_block, 17U);
        EXPECT_EQ(city->origin.wire_type.family, WireFamily::Tiff);
        EXPECT_EQ(city->origin.wire_type.code, 2U);
        EXPECT_EQ(city->origin.wire_count, 1U);
        EXPECT_TRUE(any(city->flags, EntryFlags::Derived));
        EXPECT_TRUE(any(city->flags, EntryFlags::Dirty));
        EXPECT_FALSE(any(city->flags, EntryFlags::Deleted));
        EXPECT_EQ(removed->origin.block, block);
        EXPECT_EQ(removed->origin.order_in_block, 18U);
        EXPECT_EQ(removed->origin.wire_count, 5U);
        EXPECT_TRUE(any(removed->flags, EntryFlags::Derived));
        EXPECT_TRUE(any(removed->flags, EntryFlags::Dirty));
        EXPECT_TRUE(any(removed->flags, EntryFlags::Deleted));
        EXPECT_EQ(added->origin.block, kInvalidBlockId);
        EXPECT_EQ(added->origin.wire_type.family, WireFamily::None);
        EXPECT_EQ(added->origin.wire_count, 0U);
        EXPECT_TRUE(any(added->flags, EntryFlags::Dirty));
        EXPECT_FALSE(any(added->flags, EntryFlags::Deleted));
    }

    TEST(MetadataXmpEditing, LanguageSelectorsAreExactAndKeepSiblings)
    {
        const std::array<MetadataAuthoringEntry, 2U> initial {
            authoring_text(kDc, "title[@xml:lang=en]", "English"),
            authoring_text(kDc, "title[@xml:lang=fr]", "Francais"),
        };
        const MetadataAuthoringEntry english = authoring_text(
            kDc, "title[@xml:lang=en]", "Updated English");
        const std::array<MetadataXmpEditingOperation, 2U> operations {
            make_operation(MetadataXmpEditingOperationKind::Add, kDc, "title",
                           initial),
            make_operation(MetadataXmpEditingOperationKind::Replace, kDc,
                           "title[@xml:lang=en]", { &english, 1U }),
        };
        MetaStore base;
        base.finalize();
        MetaStore edited;

        const MetadataXmpEditingResult result
            = edit_metadata_xmp(base, operations, &edited);

        ASSERT_TRUE(result.ok())
            << metadata_xmp_editing_status_name(result.status);
        EXPECT_EQ(active_value_for(edited, kDc, "title[@xml:lang=en]"),
                  "Updated English");
        EXPECT_EQ(active_value_for(edited, kDc, "title[@xml:lang=fr]"),
                  "Francais");
    }

    TEST(MetadataXmpEditing, RejectsDuplicateInputAndBaseKeysTransactionally)
    {
        const std::array<MetadataAuthoringEntry, 2U> duplicate_input {
            authoring_text(kIptcExt, "LocationShown[1]/City", "one"),
            authoring_text(kIptcExt, "LocationShown[1]/City", "two"),
        };
        const MetadataXmpEditingOperation add = make_operation(
            MetadataXmpEditingOperationKind::Add, kIptcExt,
            "LocationShown[1]", duplicate_input);
        MetaStore empty;
        empty.finalize();
        MetaStore output;
        add_sentinel(&output);

        const MetadataXmpEditingResult input_result
            = edit_metadata_xmp(empty, { &add, 1U }, &output);

        EXPECT_EQ(input_result.status, MetadataXmpEditingStatus::DuplicateEntry);
        expect_sentinel(output);

        MetaStore duplicate_base;
        add_xmp_text(&duplicate_base, kIptcExt, "LocationShown[1]/City", "one",
                     0U);
        add_xmp_text(&duplicate_base, kIptcExt, "LocationShown[1]/City", "two",
                     1U);
        duplicate_base.finalize();
        const MetadataAuthoringEntry replacement = authoring_text(
            kIptcExt, "LocationShown[1]/City", "new");
        const MetadataXmpEditingOperation replace = make_operation(
            MetadataXmpEditingOperationKind::Replace, kIptcExt,
            "LocationShown[1]", { &replacement, 1U });
        MetaStore base_output;
        add_sentinel(&base_output);

        const MetadataXmpEditingResult base_result = edit_metadata_xmp(
            duplicate_base, { &replace, 1U }, &base_output);

        EXPECT_EQ(base_result.status, MetadataXmpEditingStatus::DuplicateEntry);
        expect_sentinel(base_output);
    }

    TEST(MetadataXmpEditing, RejectsMalformedOperationForms)
    {
        MetaStore base;
        base.finalize();
        const MetadataAuthoringEntry entry = authoring_text(
            kIptcExt, "LocationShown[1]/City", "value");
        MetaStore output;
        add_sentinel(&output);

        const MetadataXmpEditingOperation empty_add = make_operation(
            MetadataXmpEditingOperationKind::Add, kIptcExt,
            "LocationShown[1]");
        EXPECT_EQ(edit_metadata_xmp(base, { &empty_add, 1U }, &output).status,
                  MetadataXmpEditingStatus::EmptyEntries);
        expect_sentinel(output);

        const MetadataXmpEditingOperation remove_with_entries = make_operation(
            MetadataXmpEditingOperationKind::Remove, kIptcExt,
            "LocationShown[1]", { &entry, 1U });
        EXPECT_EQ(edit_metadata_xmp(base, { &remove_with_entries, 1U }, &output)
                      .status,
                  MetadataXmpEditingStatus::UnexpectedEntries);
        expect_sentinel(output);

        MetadataXmpEditingOperation invalid_kind = empty_add;
        invalid_kind.kind = static_cast<MetadataXmpEditingOperationKind>(255U);
        EXPECT_EQ(edit_metadata_xmp(base, { &invalid_kind, 1U }, &output).status,
                  MetadataXmpEditingStatus::InvalidOperation);
        expect_sentinel(output);

        const MetadataAuthoringEntry wrong_item = authoring_text(
            kIptcExt, "LocationShown[10]/City", "wrong item");
        const MetadataXmpEditingOperation wrong_scope = make_operation(
            MetadataXmpEditingOperationKind::Add, kIptcExt,
            "LocationShown[1]", { &wrong_item, 1U });
        EXPECT_EQ(edit_metadata_xmp(base, { &wrong_scope, 1U }, &output).status,
                  MetadataXmpEditingStatus::InvalidEntry);
        expect_sentinel(output);

        MetaStore present;
        add_xmp_text(&present, kIptcExt, "LocationShown[1]/City", "existing",
                     0U);
        present.finalize();
        const MetadataAuthoringEntry new_leaf = authoring_text(
            kIptcExt, "LocationShown[1]/CountryCode", "JP");
        const MetadataXmpEditingOperation add_existing = make_operation(
            MetadataXmpEditingOperationKind::Add, kIptcExt,
            "LocationShown[1]", { &new_leaf, 1U });
        EXPECT_EQ(edit_metadata_xmp(present, { &add_existing, 1U }, &output)
                      .status,
                  MetadataXmpEditingStatus::ScopeAlreadyExists);
        expect_sentinel(output);
    }

    TEST(MetadataXmpEditing, SupportsAliasedBaseOutput)
    {
        MetaStore store;
        add_xmp_text(&store, kIptcExt, "LocationShown[1]/City", "before", 0U);
        store.finalize();
        const MetadataAuthoringEntry replacement = authoring_text(
            kIptcExt, "LocationShown[1]/City", "after");
        const MetadataXmpEditingOperation operation = make_operation(
            MetadataXmpEditingOperationKind::Replace, kIptcExt,
            "LocationShown[1]", { &replacement, 1U });

        const MetadataXmpEditingResult result = edit_metadata_xmp(
            store, { &operation, 1U }, &store);

        ASSERT_TRUE(result.ok())
            << metadata_xmp_editing_status_name(result.status);
        EXPECT_EQ(active_value_for(store, kIptcExt,
                                   "LocationShown[1]/City"),
                  "after");
    }

    TEST(MetadataXmpEditing, RejectsNoncanonicalAliasesAndIndexOverflow)
    {
        const std::array<std::string_view, 5U> invalid_scopes {
            "Iptc4xmpExt:LocationShown[1]",
            "LocationShown[01]",
            "LocationShown[65536]",
            "LocationShown/Address/City",
            "LocationShown[1]/Address/City",
        };
        MetaStore base;
        base.finalize();
        for (const std::string_view scope : invalid_scopes) {
            const MetadataXmpEditingOperation operation = make_operation(
                MetadataXmpEditingOperationKind::Add, kIptcExt, scope,
                {});
            MetaStore output;
            add_sentinel(&output);

            const MetadataXmpEditingResult result = edit_metadata_xmp(
                base, { &operation, 1U }, &output);

            EXPECT_EQ(result.status, MetadataXmpEditingStatus::InvalidScope)
                << scope;
            expect_sentinel(output);
        }

        const std::array<std::string_view, 4U> invalid_leaves {
            "LocationShown[1]/Iptc4xmpExt:City",
            "LocationShown[1]/Identifier[1]",
            "LocationShown[1]/unregistered:City",
            "LocationShown[1]/Address/City",
        };
        for (const std::string_view path : invalid_leaves) {
            const MetadataAuthoringEntry entry
                = authoring_text(kIptcExt, path, "value");
            const MetadataXmpEditingOperation operation = make_operation(
                MetadataXmpEditingOperationKind::Add, kIptcExt,
                "LocationShown[1]", { &entry, 1U });
            MetaStore output;
            add_sentinel(&output);

            const MetadataXmpEditingResult result = edit_metadata_xmp(
                base, { &operation, 1U }, &output);

            EXPECT_EQ(result.status, MetadataXmpEditingStatus::UnsupportedPath)
                << path;
            expect_sentinel(output);
        }
    }

    TEST(MetadataXmpEditing, AcceptsMaximumArrayIndexAndRejectsNextIndex)
    {
        MetaStore base;
        base.finalize();
        const MetadataAuthoringEntry last = authoring_text(
            kIptcExt, "LocationShown[65535]/City", "last");
        const MetadataXmpEditingOperation accepted = make_operation(
            MetadataXmpEditingOperationKind::Add, kIptcExt,
            "LocationShown[65535]", { &last, 1U });
        MetaStore output;

        const MetadataXmpEditingResult accepted_result
            = edit_metadata_xmp(base, { &accepted, 1U }, &output);

        ASSERT_TRUE(accepted_result.ok())
            << metadata_xmp_editing_status_name(accepted_result.status);
        EXPECT_EQ(active_value_for(output, kIptcExt,
                                   "LocationShown[65535]/City"),
                  "last");
    }

    TEST(MetadataXmpEditing, EnforcesOptionsAndPreparationBounds)
    {
        MetaStore base;
        base.finalize();
        MetaStore output;
        add_sentinel(&output);
        MetadataXmpEditingOptions invalid_options;
        invalid_options.max_operations = 0U;
        const MetadataXmpEditingResult invalid_result
            = edit_metadata_xmp(base, {}, &output, invalid_options);
        EXPECT_EQ(invalid_result.status, MetadataXmpEditingStatus::InvalidOptions);
        expect_sentinel(output);

        MetadataXmpEditingOptions above_hard_limit;
        above_hard_limit.max_scope_entries
            = kMetadataXmpEditingMaxScopeEntries + 1U;
        const MetadataXmpEditingResult hard_limit_result
            = edit_metadata_xmp(base, {}, &output, above_hard_limit);
        EXPECT_EQ(hard_limit_result.status,
                  MetadataXmpEditingStatus::InvalidOptions);
        expect_sentinel(output);

        const std::array<MetadataXmpEditingOperation, 2U> operations {
            make_operation(MetadataXmpEditingOperationKind::Remove, kIptcExt,
                           "LocationShown[1]"),
            make_operation(MetadataXmpEditingOperationKind::Remove, kIptcExt,
                           "LocationShown[2]"),
        };
        MetadataXmpEditingOptions one_operation;
        one_operation.max_operations = 1U;
        const MetadataXmpEditingResult too_many = edit_metadata_xmp(
            base, operations, &output, one_operation);
        EXPECT_EQ(too_many.status, MetadataXmpEditingStatus::TooManyOperations);
        expect_sentinel(output);

        const std::array<MetadataAuthoringEntry, 2U> two_leaves {
            authoring_text(kIptcExt, "LocationShown[1]/City", "city"),
            authoring_text(kIptcExt, "LocationShown[1]/CountryCode", "JP"),
        };
        const MetadataXmpEditingOperation add = make_operation(
            MetadataXmpEditingOperationKind::Add, kIptcExt,
            "LocationShown[1]", two_leaves);
        MetadataXmpEditingOptions one_expansion;
        one_expansion.max_expanded_operations = 1U;
        const MetadataXmpEditingResult expansion_limit = edit_metadata_xmp(
            base, { &add, 1U }, &output, one_expansion);
        EXPECT_EQ(expansion_limit.status, MetadataXmpEditingStatus::LimitExceeded);
        expect_sentinel(output);

        MetadataXmpEditingOptions one_scope_entry;
        one_scope_entry.max_scope_entries = 1U;
        const MetadataXmpEditingResult input_limit = edit_metadata_xmp(
            base, { &add, 1U }, &output, one_scope_entry);
        EXPECT_EQ(input_limit.status, MetadataXmpEditingStatus::LimitExceeded);
        expect_sentinel(output);

        MetaStore represented_items;
        add_xmp_text(&represented_items, kIptcExt,
                     "LocationShown[1]/City", "one", 0U);
        add_xmp_text(&represented_items, kIptcExt,
                     "LocationShown[10]/City", "ten", 1U);
        represented_items.finalize();
        const MetadataAuthoringEntry replace_entry = authoring_text(
            kIptcExt, "LocationShown[1]/City", "updated");
        const MetadataXmpEditingOperation replace = make_operation(
            MetadataXmpEditingOperationKind::Replace, kIptcExt,
            "LocationShown[1]", { &replace_entry, 1U });
        const MetadataXmpEditingResult tracked_limit = edit_metadata_xmp(
            represented_items, { &replace, 1U }, &output, one_scope_entry);
        EXPECT_EQ(tracked_limit.status,
                  MetadataXmpEditingStatus::LimitExceeded);
        expect_sentinel(output);

        MetaStore represented_roots;
        add_xmp_text(&represented_roots, kIptcCore,
                     "LocationCreated/City", "Kyoto", 0U);
        add_xmp_text(&represented_roots, kDc,
                     "title[@xml:lang=en]", "Title", 1U);
        represented_roots.finalize();
        const MetadataAuthoringEntry core_replacement = authoring_text(
            kIptcCore, "LocationCreated/City", "Osaka");
        const MetadataAuthoringEntry dc_replacement = authoring_text(
            kDc, "title[@xml:lang=en]", "Name");
        const std::array<MetadataXmpEditingOperation, 2U> root_replacements {
            make_operation(MetadataXmpEditingOperationKind::Replace, kIptcCore,
                           "LocationCreated", { &core_replacement, 1U }),
            make_operation(MetadataXmpEditingOperationKind::Replace, kDc,
                           "title", { &dc_replacement, 1U }),
        };
        const MetadataXmpEditingResult roots_limit = edit_metadata_xmp(
            represented_roots, root_replacements, &output, one_scope_entry);
        EXPECT_EQ(roots_limit.status, MetadataXmpEditingStatus::LimitExceeded);
        expect_sentinel(output);
    }

    TEST(MetadataXmpEditing, RequestByteLimitPrecedesScanningLaterPayloads)
    {
        const std::string_view path = "LocationShown[1]/City";
        const MetadataAuthoringEntry initial
            = authoring_text(kIptcExt, path, "a");
        const char invalid_utf8_byte = static_cast<char>(0xffU);
        const MetadataAuthoringEntry invalid_replacement
            = authoring_text(kIptcExt, path,
                             std::string_view(&invalid_utf8_byte, 1U));
        const std::array<MetadataXmpEditingOperation, 2U> operations {
            make_operation(MetadataXmpEditingOperationKind::Add, kIptcExt,
                           "LocationShown[1]", { &initial, 1U }),
            make_operation(MetadataXmpEditingOperationKind::Replace, kIptcExt,
                           "LocationShown[1]", { &invalid_replacement, 1U }),
        };
        MetaStore base;
        base.finalize();
        MetaStore output;
        add_sentinel(&output);

        MetadataXmpEditingOptions limited;
        limited.typed.max_request_bytes
            = static_cast<uint64_t>(kIptcExt.size() + path.size() + 1U);
        const MetadataXmpEditingResult limited_result = edit_metadata_xmp(
            base, operations, &output, limited);

        EXPECT_EQ(limited_result.status, MetadataXmpEditingStatus::LimitExceeded);
        EXPECT_EQ(limited_result.failed_operation_index, 1U);
        expect_sentinel(output);

        const MetadataXmpEditingResult invalid_result
            = edit_metadata_xmp(base, operations, &output);
        EXPECT_EQ(invalid_result.status, MetadataXmpEditingStatus::InvalidEntry);
        EXPECT_EQ(invalid_result.failed_operation_index, 1U);
        expect_sentinel(output);
    }

    TEST(MetadataXmpEditing,
         EditsMwgRegionsAndPortableRoundtripPreservesMembers)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "Expat is required for structured decode readback.";
#endif
        static constexpr std::array<std::string_view, 2U> kContainerNames {
            "Seq",
            "Bag",
        };
        static constexpr std::array<XmpContainerKind, 2U> kContainerKinds {
            XmpContainerKind::Seq,
            XmpContainerKind::Bag,
        };
        const std::string area_x    = unknown_qualified_name(kStArea, "x");
        const std::string area_y    = unknown_qualified_name(kStArea, "y");
        const std::string area_unit = unknown_qualified_name(kStArea, "unit");
        const std::string confidence
            = unknown_qualified_name(kCustomFixture, "ConfidenceLevel");
        const std::string review = unknown_qualified_name(kCustomFixture,
                                                          "ReviewNote");

        for (size_t index = 0U; index < kContainerNames.size(); ++index) {
            const std::string packet_text = make_mwg_regions_packet(
                kContainerNames[index]);
            MetaStore base;
            ASSERT_TRUE(
                decode_custom_packet(std::as_bytes(std::span(packet_text)),
                                     &base));
            ASSERT_EQ(active_container_kind(base, kMwgRegions,
                                            "Regions/RegionList"),
                      kContainerKinds[index]);

            const std::string item_1         = "Regions/RegionList[1]";
            const std::string item_2         = "Regions/RegionList[2]";
            const std::string item_3         = "Regions/RegionList[3]";
            const std::string review_path    = item_2 + "/Extensions/" + review;
            const std::string updated_x_path = item_3 + "/Area/" + area_x;
            const MetadataAuthoringEntry added_review
                = authoring_text(kMwgRegions, review_path, "reviewed");
            const MetadataAuthoringEntry updated_x
                = authoring_text(kMwgRegions, updated_x_path, "0.75");
            const std::array<MetadataXmpEditingOperation, 3U> operations {
                make_operation(MetadataXmpEditingOperationKind::Add,
                               kMwgRegions, review_path, { &added_review, 1U }),
                make_operation(MetadataXmpEditingOperationKind::Replace,
                               kMwgRegions, updated_x_path, { &updated_x, 1U }),
                make_operation(MetadataXmpEditingOperationKind::Remove,
                               kMwgRegions, item_1),
            };
            MetaStore edited;
            const MetadataXmpEditingResult edit_result
                = edit_metadata_xmp(base, operations, &edited);
            ASSERT_TRUE(edit_result.ok())
                << metadata_xmp_editing_status_name(edit_result.status)
                << " op=" << edit_result.failed_operation_index
                << " container=" << kContainerNames[index];
            EXPECT_EQ(edit_result.operations_applied, 3U);

            MetaStore roundtrip;
            ASSERT_TRUE(roundtrip_custom_packet(edited, &roundtrip));
            EXPECT_EQ(active_container_kind(roundtrip, kMwgRegions,
                                            "Regions/RegionList"),
                      kContainerKinds[index]);
            EXPECT_EQ(active_container_kind(roundtrip, kMwgRegions, item_1),
                      XmpContainerKind::Struct);
            EXPECT_EQ(active_container_kind(roundtrip, kMwgRegions, item_2),
                      XmpContainerKind::Struct);
            EXPECT_EQ(find_any(roundtrip, kMwgRegions, item_3), nullptr);
            EXPECT_EQ(active_value_for(roundtrip, kMwgRegions,
                                       "Regions/AppliedToDimensions/stDim:w"),
                      "640");
            const std::string item_1_type = item_1 + "/Type";
            const std::string item_2_type = item_2 + "/Type";
            const auto item_1_value = active_value_for(roundtrip, kMwgRegions,
                                                       item_1_type);
            const auto item_2_value = active_value_for(roundtrip, kMwgRegions,
                                                       item_2_type);
            ASSERT_TRUE(
                (item_1_value == "Person 2" && item_2_value == "Person 3")
                || (item_1_value == "Person 3" && item_2_value == "Person 2"))
                << item_1_value << ", " << item_2_value;
            const std::string person_2 = item_1_value == "Person 2" ? item_1
                                                                    : item_2;
            const std::string person_3 = item_1_value == "Person 3" ? item_1
                                                                    : item_2;
            EXPECT_EQ(active_value_for(roundtrip, kMwgRegions,
                                       person_2 + "/Extensions/" + review),
                      "reviewed");
            EXPECT_EQ(active_value_for(roundtrip, kMwgRegions,
                                       person_3 + "/Area/" + area_x),
                      "0.75");
            EXPECT_EQ(active_value_for(roundtrip, kMwgRegions,
                                       person_3 + "/Area/" + area_y),
                      "0.6");
            EXPECT_EQ(active_value_for(roundtrip, kMwgRegions,
                                       person_3 + "/Area/" + area_unit),
                      "normalized");
            EXPECT_EQ(active_value_for(roundtrip, kMwgRegions,
                                       person_3 + "/Extensions/" + confidence),
                      "3");
            if (kContainerKinds[index] == XmpContainerKind::Seq) {
                EXPECT_EQ(item_1_value, "Person 2");
                EXPECT_EQ(item_2_value, "Person 3");
            }
        }
    }

    TEST(MetadataXmpEditing,
         EditsGoogleDynamicDepthProfilesAndKeepsQualifiedSiblings)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "Expat is required for structured decode readback.";
#endif
        const std::string packet_text = make_device_profiles_packet();
        MetaStore base;
        ASSERT_TRUE(
            decode_custom_packet(std::as_bytes(std::span(packet_text)), &base));
        ASSERT_EQ(active_container_kind(base, kDeviceDepth, "Group/Profiles"),
                  XmpContainerKind::Seq);

        const std::string profile_type = unknown_qualified_name(kDeviceProfile,
                                                                "Type");
        const std::string profile_role = unknown_qualified_name(kDeviceProfile,
                                                                "Role");
        const std::string camera_indices
            = unknown_qualified_name(kDeviceProfile, "CameraIndices");
        const std::string profile_2       = "Group/Profiles[2]";
        const std::string role_path       = profile_2 + "/" + profile_role;
        const std::string type_path       = profile_2 + "/" + profile_type;
        const MetadataAuthoringEntry role = authoring_text(kDeviceDepth,
                                                           role_path, "main");
        const MetadataAuthoringEntry type
            = authoring_text(kDeviceDepth, type_path, "Edited portrait");
        const std::array<MetadataXmpEditingOperation, 3U> operations {
            make_operation(MetadataXmpEditingOperationKind::Add, kDeviceDepth,
                           role_path, { &role, 1U }),
            make_operation(MetadataXmpEditingOperationKind::Replace,
                           kDeviceDepth, type_path, { &type, 1U }),
            make_operation(MetadataXmpEditingOperationKind::Remove,
                           kDeviceDepth, "Group/Profiles[1]"),
        };
        MetaStore edited;
        const MetadataXmpEditingResult edit_result
            = edit_metadata_xmp(base, operations, &edited);
        ASSERT_TRUE(edit_result.ok())
            << metadata_xmp_editing_status_name(edit_result.status)
            << " op=" << edit_result.failed_operation_index;
        EXPECT_EQ(edit_result.operations_applied, operations.size());

        MetaStore roundtrip;
        ASSERT_TRUE(roundtrip_custom_packet(edited, &roundtrip));
        EXPECT_EQ(active_container_kind(roundtrip, kDeviceDepth,
                                        "Group/Profiles"),
                  XmpContainerKind::Seq);
        EXPECT_EQ(active_container_kind(roundtrip, kDeviceDepth,
                                        "Group/Profiles[1]"),
                  XmpContainerKind::Struct);
        EXPECT_EQ(find_any(roundtrip, kDeviceDepth, "Group/Profiles[2]"),
                  nullptr);
        EXPECT_EQ(active_value_for(roundtrip, kDeviceDepth, "Group/Make"),
                  "Depth lens");
        const std::string profile_1 = "Group/Profiles[1]";
        EXPECT_EQ(active_value_for(roundtrip, kDeviceDepth,
                                   profile_1 + "/" + profile_type),
                  "Edited portrait");
        EXPECT_EQ(active_value_for(roundtrip, kDeviceDepth,
                                   profile_1 + "/" + profile_role),
                  "main");
        EXPECT_EQ(active_value_for(roundtrip, kDeviceDepth,
                                   profile_1 + "/?rdf:type"),
                  "test:DeviceProfile");
        const std::string camera_indices_path = profile_1 + "/"
                                                + camera_indices;
        EXPECT_EQ(active_container_kind(roundtrip, kDeviceDepth,
                                        camera_indices_path),
                  XmpContainerKind::Seq);
        EXPECT_EQ(active_value_for(roundtrip, kDeviceDepth,
                                   camera_indices_path + "[1]"),
                  "4");
        EXPECT_EQ(active_value_for(roundtrip, kDeviceDepth,
                                   camera_indices_path + "[2]"),
                  "5");
        EXPECT_EQ(active_value_for(roundtrip, kDeviceDepth,
                                   camera_indices_path + "[3]"),
                  "6");
        EXPECT_EQ(find_any(roundtrip, kDeviceDepth, camera_indices_path + "[4]"),
                  nullptr);
    }

    TEST(MetadataXmpEditing, MalformedLaterCustomOperationKeepsPriorOutput)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "Expat is required for structured decode readback.";
#endif
        const std::string packet_text = make_mwg_regions_packet("Seq");
        MetaStore base;
        ASSERT_TRUE(
            decode_custom_packet(std::as_bytes(std::span(packet_text)), &base));

        const std::string area_x       = unknown_qualified_name(kStArea, "x");
        const std::string first_area_x = "Regions/RegionList[1]/Area/" + area_x;
        const std::string mismatched_area_x = "Regions/RegionList[3]/Area/"
                                              + area_x;
        const std::string second_area_scope = "Regions/RegionList[2]/Area";
        const MetadataAuthoringEntry first_replacement
            = authoring_text(kMwgRegions, first_area_x, "would-not-publish");
        const MetadataAuthoringEntry mismatched_replacement
            = authoring_text(kMwgRegions, mismatched_area_x, "wrong-item");
        const std::array<MetadataXmpEditingOperation, 2U> operations {
            make_operation(MetadataXmpEditingOperationKind::Replace,
                           kMwgRegions, first_area_x,
                           { &first_replacement, 1U }),
            make_operation(MetadataXmpEditingOperationKind::Replace,
                           kMwgRegions, second_area_scope,
                           { &mismatched_replacement, 1U }),
        };
        MetaStore output;
        add_sentinel(&output);

        const MetadataXmpEditingResult result
            = edit_metadata_xmp(base, operations, &output);

        EXPECT_EQ(result.status, MetadataXmpEditingStatus::InvalidEntry);
        EXPECT_EQ(result.failed_operation_index, 1U);
        expect_sentinel(output);
    }

    TEST(MetadataXmpEditing, EmptyTextIsRepresentable)
    {
        MetaStore base;
        base.finalize();
        const MetadataAuthoringEntry empty = authoring_text(
            kDc, "title[@xml:lang=en]", "");
        const MetadataXmpEditingOperation operation = make_operation(
            MetadataXmpEditingOperationKind::Add, kDc, "title",
            { &empty, 1U });
        MetaStore edited;

        const MetadataXmpEditingResult result = edit_metadata_xmp(
            base, { &operation, 1U }, &edited);

        ASSERT_TRUE(result.ok())
            << metadata_xmp_editing_status_name(result.status);
        const Entry* entry = find_any(edited, kDc,
                                      "title[@xml:lang=en]");
        ASSERT_NE(entry, nullptr);
        EXPECT_EQ(entry->value.kind, MetaValueKind::Text);
        EXPECT_EQ(entry->value.count, 0U);
    }

}  // namespace
}  // namespace openmeta
