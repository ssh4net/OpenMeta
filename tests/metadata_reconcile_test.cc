// SPDX-License-Identifier: Apache-2.0

#include "openmeta/metadata_reconcile.h"

#include "openmeta/meta_key.h"
#include "openmeta/meta_value.h"

#include <algorithm>
#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace openmeta {
namespace {

    static EntryId add_xmp_text(MetaStore* store, BlockId block,
                                std::string_view schema, std::string_view path,
                                std::string_view text,
                                EntryFlags flags = EntryFlags::Dirty,
                                uint32_t order   = 0U)
    {
        Entry entry;
        entry.key   = make_xmp_property_key(store->arena(), schema, path);
        entry.value = make_text(store->arena(), text, TextEncoding::Utf8);
        entry.origin.block          = block;
        entry.origin.order_in_block = order;
        entry.flags                 = flags;
        return store->add_entry(entry);
    }

    static EntryId add_iptc_text(MetaStore* store, BlockId block,
                                 uint8_t dataset, std::string_view text,
                                 uint32_t order = 0U)
    {
        Entry entry;
        entry.key = make_iptc_dataset_key(2U, dataset);
        entry.value
            = make_bytes(store->arena(),
                         std::span<const std::byte>(
                             reinterpret_cast<const std::byte*>(text.data()),
                             text.size()));
        entry.origin.block          = block;
        entry.origin.order_in_block = order;
        entry.flags                 = EntryFlags::Dirty;
        return store->add_entry(entry);
    }

    static EntryId add_exif_text(MetaStore* store, BlockId block, uint16_t tag,
                                 std::string_view text, uint16_t wire_type = 2U,
                                 TextEncoding encoding = TextEncoding::Ascii,
                                 EntryFlags flags      = EntryFlags::Dirty,
                                 std::string_view ifd  = "ifd0")
    {
        Entry entry;
        entry.key               = make_exif_tag_key(store->arena(), ifd, tag);
        entry.value            = make_text(store->arena(), text, encoding);
        entry.origin.block     = block;
        entry.origin.wire_type = { WireFamily::Tiff, wire_type };
        entry.origin.wire_count = entry.value.count + 1U;
        entry.flags             = flags;
        return store->add_entry(entry);
    }

    static std::string_view entry_text(const MetaStore& store,
                                       const Entry& entry)
    {
        const std::span<const std::byte> bytes = store.arena().span(
            entry.value.data.span);
        return std::string_view(reinterpret_cast<const char*>(bytes.data()),
                                bytes.size());
    }

    static std::string_view entry_path(const MetaStore& store,
                                       const Entry& entry)
    {
        const std::span<const std::byte> bytes = store.arena().span(
            entry.key.data.xmp_property.property_path);
        return std::string_view(reinterpret_cast<const char*>(bytes.data()),
                                bytes.size());
    }

    static std::string_view entry_schema(const MetaStore& store,
                                         const Entry& entry)
    {
        const std::span<const std::byte> bytes = store.arena().span(
            entry.key.data.xmp_property.schema_ns);
        return std::string_view(reinterpret_cast<const char*>(bytes.data()),
                                bytes.size());
    }

    static std::string_view entry_wire_type_name(const MetaStore& store,
                                                 const Entry& entry)
    {
        const std::span<const std::byte> bytes = store.arena().span(
            entry.origin.wire_type_name);
        return bytes.empty() ? std::string_view {}
                             : std::string_view(reinterpret_cast<const char*>(
                                                    bytes.data()),
                                                bytes.size());
    }

    static EntryId find_xmp(const MetaStore& store, std::string_view schema,
                            std::string_view path, bool include_deleted = false)
    {
        for (EntryId id = 0U; id < store.entries().size(); ++id) {
            const Entry& entry = store.entry(id);
            if (entry.key.kind != MetaKeyKind::XmpProperty
                || (!include_deleted && any(entry.flags, EntryFlags::Deleted)))
                continue;
            if (entry_schema(store, entry) == schema
                && entry_path(store, entry) == path)
                return id;
        }
        return kInvalidEntryId;
    }

    static EntryId find_iptc(const MetaStore& store, uint8_t dataset,
                             bool include_deleted = false)
    {
        for (EntryId id = 0U; id < store.entries().size(); ++id) {
            const Entry& entry = store.entry(id);
            if (entry.key.kind == MetaKeyKind::IptcDataset
                && entry.key.data.iptc_dataset.record == 2U
                && entry.key.data.iptc_dataset.dataset == dataset
                && (include_deleted || !any(entry.flags, EntryFlags::Deleted)))
                return id;
        }
        return kInvalidEntryId;
    }

    static EntryId find_exif(const MetaStore& store, uint16_t tag,
                             bool include_deleted = false)
    {
        for (EntryId id = 0U; id < store.entries().size(); ++id) {
            const Entry& entry = store.entry(id);
            if (entry.key.kind != MetaKeyKind::ExifTag
                || entry.key.data.exif_tag.tag != tag
                || (!include_deleted && any(entry.flags, EntryFlags::Deleted)))
                continue;
            const std::span<const std::byte> ifd = store.arena().span(
                entry.key.data.exif_tag.ifd);
            if (std::string_view(reinterpret_cast<const char*>(ifd.data()),
                                 ifd.size())
                == "ifd0")
                return id;
        }
        return kInvalidEntryId;
    }

    TEST(MetadataReconcile, MixedFamilyConflictLeavesOutputUnchanged)
    {
        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";
        MetaStore source;
        const BlockId source_block = source.add_block(BlockInfo {});
        ASSERT_NE(add_xmp_text(&source, source_block, kDc,
                               "title[@xml:lang=x-default]", "XMP title"),
                  kInvalidEntryId);
        Entry native_title;
        native_title.key = make_iptc_dataset_key(2U, 5U);
        static constexpr std::string_view kIptcTitle = "IPTC title";
        native_title.value                           = make_bytes(
            source.arena(),
            std::span<const std::byte>(reinterpret_cast<const std::byte*>(
                                           kIptcTitle.data()),
                                                                 kIptcTitle.size()));
        native_title.origin.block = source_block;
        native_title.flags        = EntryFlags::Dirty;
        ASSERT_NE(source.add_entry(native_title), kInvalidEntryId);
        source.finalize();

        MetaStore output;
        const BlockId output_block = output.add_block(BlockInfo {});
        ASSERT_NE(add_xmp_text(&output, output_block,
                               "https://example.test/custom/", "Note",
                               "sentinel"),
                  kInvalidEntryId);
        output.finalize();

        const MetadataReconcileResult result = reconcile_descriptive_metadata(
            source, MetadataReconcileOptions {}, &output);
        EXPECT_EQ(result.status, MetadataReconcileStatus::Conflict);
        EXPECT_EQ(result.failed_field, MetadataReconcileField::Title);
        EXPECT_EQ(result.failed_family, MetadataReconcileFamily::Iptc);
        EXPECT_EQ(result.failed_stage,
                  MetadataReconcileStage::ResolveAuthority);
        EXPECT_NE(result.failed_entry, kInvalidEntryId);
        EXPECT_EQ(result.entries_added, 0U);
        EXPECT_EQ(result.entries_updated, 0U);
        EXPECT_EQ(result.entries_removed, 0U);
        EXPECT_EQ(result.groups_reconciled, 0U);
        ASSERT_EQ(output.entries().size(), 1U);
        const Entry& retained = output.entry(0U);
        ASSERT_EQ(retained.key.kind, MetaKeyKind::XmpProperty);
        const std::span<const std::byte> schema_bytes = output.arena().span(
            retained.key.data.xmp_property.schema_ns);
        const std::span<const std::byte> path_bytes = output.arena().span(
            retained.key.data.xmp_property.property_path);
        const std::string_view output_schema(reinterpret_cast<const char*>(
                                                 schema_bytes.data()),
                                             schema_bytes.size());
        const std::string_view output_path(reinterpret_cast<const char*>(
                                               path_bytes.data()),
                                           path_bytes.size());
        EXPECT_EQ(output_schema, "https://example.test/custom/");
        EXPECT_EQ(output_path, "Note");
        const std::span<const std::byte> output_text = output.arena().span(
            retained.value.data.span);
        ASSERT_EQ(output_text.size(), 8U);
        EXPECT_EQ(std::string_view(reinterpret_cast<const char*>(
                                       output_text.data()),
                                   output_text.size()),
                  "sentinel");
        EXPECT_EQ(source.entries().size(), 2U);
    }

    TEST(MetadataReconcile, IptcAuthorityPreservesSparseCreatorEntryIds)
    {
        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";
        MetaStore store;
        const BlockId block = store.add_block(BlockInfo {});
        const EntryId first = add_xmp_text(&store, block, kDc, "creator[1]",
                                           "Old first");
        const EntryId tenth = add_xmp_text(&store, block, kDc, "creator[10]",
                                           "Old tenth");
        ASSERT_NE(first, kInvalidEntryId);
        ASSERT_NE(tenth, kInvalidEntryId);
        ASSERT_LT(first, tenth);

        Entry native_first;
        native_first.key = make_iptc_dataset_key(2U, 80U);
        static constexpr std::string_view kNewFirst = "New first";
        native_first.value                          = make_bytes(
            store.arena(),
            std::span<const std::byte>(reinterpret_cast<const std::byte*>(
                                           kNewFirst.data()),
                                                                kNewFirst.size()));
        native_first.origin.block          = block;
        native_first.origin.order_in_block = 1U;
        native_first.flags                 = EntryFlags::Dirty;
        ASSERT_NE(store.add_entry(native_first), kInvalidEntryId);

        Entry native_second;
        native_second.key = make_iptc_dataset_key(2U, 80U);
        static constexpr std::string_view kNewSecond = "New second";
        native_second.value                          = make_bytes(
            store.arena(),
            std::span<const std::byte>(reinterpret_cast<const std::byte*>(
                                           kNewSecond.data()),
                                                                kNewSecond.size()));
        native_second.origin.block          = block;
        native_second.origin.order_in_block = 2U;
        native_second.flags                 = EntryFlags::Dirty;
        ASSERT_NE(store.add_entry(native_second), kInvalidEntryId);
        store.finalize();

        MetadataReconcileOptions options;
        options.conflict_policy
            = MetadataReconcileConflictPolicy::PreferSourceOrder;
        options.family_priority = { MetadataReconcileFamily::Iptc,
                                    MetadataReconcileFamily::Xmp,
                                    MetadataReconcileFamily::Exif };
        const MetadataReconcileResult result
            = reconcile_descriptive_metadata(store, options, &store);

        ASSERT_EQ(result.status, MetadataReconcileStatus::Ok);
        EXPECT_EQ(result.entries_updated, 2U);
        EXPECT_EQ(result.entries_removed, 0U);
        EXPECT_EQ(result.entries_added, 0U);
        ASSERT_LT(first, store.entries().size());
        ASSERT_LT(tenth, store.entries().size());
        EXPECT_EQ(entry_text(store, store.entry(first)), kNewFirst);
        EXPECT_EQ(entry_text(store, store.entry(tenth)), kNewSecond);
        EXPECT_EQ(entry_path(store, store.entry(first)), "creator[1]");
        EXPECT_EQ(entry_path(store, store.entry(tenth)), "creator[10]");
    }

    TEST(MetadataReconcile, InvalidOriginDoesNotShareCharsetMarkerScope)
    {
        MetaStore source;
        const BlockId unrelated_block = source.add_block(BlockInfo {});
        Entry native_title;
        native_title.key = make_iptc_dataset_key(2U, 5U);
        static constexpr std::string_view kNonAscii = "caf\xc3\xa9";
        native_title.value                          = make_bytes(
            source.arena(),
            std::span<const std::byte>(reinterpret_cast<const std::byte*>(
                                           kNonAscii.data()),
                                                                kNonAscii.size()));
        native_title.origin.block = kInvalidBlockId;
        native_title.flags        = EntryFlags::Dirty;
        ASSERT_NE(source.add_entry(native_title), kInvalidEntryId);

        Entry marker;
        marker.key = make_iptc_dataset_key(1U, 90U);
        static constexpr std::array<std::byte, 3U> kUtf8Marker
            = { std::byte { 0x1bU }, std::byte { 0x25U }, std::byte { 0x47U } };
        marker.value        = make_bytes(source.arena(), kUtf8Marker);
        marker.origin.block = unrelated_block;
        marker.flags        = EntryFlags::Dirty;
        ASSERT_NE(source.add_entry(marker), kInvalidEntryId);
        source.finalize();

        MetaStore output;
        const BlockId output_block = output.add_block(BlockInfo {});
        ASSERT_NE(add_xmp_text(&output, output_block,
                               "https://example.test/custom/", "Note",
                               "sentinel"),
                  kInvalidEntryId);
        output.finalize();

        const MetadataReconcileResult result = reconcile_descriptive_metadata(
            source, MetadataReconcileOptions {}, &output);
        EXPECT_EQ(result.status,
                  MetadataReconcileStatus::SourceEncodingConflict);
        EXPECT_EQ(result.failed_field, MetadataReconcileField::Title);
        EXPECT_EQ(result.failed_family, MetadataReconcileFamily::Iptc);
        EXPECT_EQ(result.entries_added, 0U);
        EXPECT_EQ(result.entries_updated, 0U);
        EXPECT_EQ(result.entries_removed, 0U);
        ASSERT_EQ(output.entries().size(), 1U);
        EXPECT_EQ(entry_text(output, output.entry(0U)), "sentinel");
    }

    TEST(MetadataReconcile, SixPriorityPermutationsSelectXmpIptcOrExif)
    {
        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";
        static constexpr std::string_view kTiff
            = "http://ns.adobe.com/tiff/1.0/";
        const std::array<std::array<MetadataReconcileFamily, 3U>, 6U> orders
            = { {
                { MetadataReconcileFamily::Xmp, MetadataReconcileFamily::Iptc,
                  MetadataReconcileFamily::Exif },
                { MetadataReconcileFamily::Xmp, MetadataReconcileFamily::Exif,
                  MetadataReconcileFamily::Iptc },
                { MetadataReconcileFamily::Iptc, MetadataReconcileFamily::Xmp,
                  MetadataReconcileFamily::Exif },
                { MetadataReconcileFamily::Iptc, MetadataReconcileFamily::Exif,
                  MetadataReconcileFamily::Xmp },
                { MetadataReconcileFamily::Exif, MetadataReconcileFamily::Xmp,
                  MetadataReconcileFamily::Iptc },
                { MetadataReconcileFamily::Exif, MetadataReconcileFamily::Iptc,
                  MetadataReconcileFamily::Xmp },
            } };
        for (const auto& order : orders) {
            MetaStore source;
            const BlockId block = source.add_block(BlockInfo {});
            ASSERT_NE(add_xmp_text(&source, block, kDc,
                                   "description[@xml:lang=x-default]",
                                   "XMP description"),
                      kInvalidEntryId);
            ASSERT_NE(add_xmp_text(&source, block, kTiff, "ImageDescription",
                                   "XMP description"),
                      kInvalidEntryId);
            ASSERT_NE(add_iptc_text(&source, block, 120U, "IPTC caption"),
                      kInvalidEntryId);
            ASSERT_NE(add_exif_text(&source, block, 0x010eU, "EXIF caption"),
                      kInvalidEntryId);
            source.finalize();

            MetadataReconcileOptions options;
            options.enable_exif_bridge = true;
            options.conflict_policy
                = MetadataReconcileConflictPolicy::PreferSourceOrder;
            options.family_priority = order;
            MetaStore output;
            const MetadataReconcileResult result
                = reconcile_descriptive_metadata(source, options, &output);
            ASSERT_EQ(result.status, MetadataReconcileStatus::Ok);
            const std::string_view expected
                = order[0U] == MetadataReconcileFamily::Xmp
                      ? "XMP description"
                      : (order[0U] == MetadataReconcileFamily::Iptc
                             ? "IPTC caption"
                             : "EXIF caption");
            const EntryId dc    = find_xmp(output, kDc,
                                           "description[@xml:lang=x-default]");
            const EntryId alias = find_xmp(output, kTiff, "ImageDescription");
            const EntryId iptc  = find_iptc(output, 120U);
            const EntryId exif  = find_exif(output, 0x010eU);
            ASSERT_NE(dc, kInvalidEntryId);
            ASSERT_NE(alias, kInvalidEntryId);
            ASSERT_NE(iptc, kInvalidEntryId);
            ASSERT_NE(exif, kInvalidEntryId);
            EXPECT_EQ(entry_text(output, output.entry(dc)), expected);
            EXPECT_EQ(entry_text(output, output.entry(alias)), expected);
            EXPECT_EQ(entry_text(output, output.entry(iptc)), expected);
            EXPECT_EQ(entry_text(output, output.entry(exif)), expected);
        }
    }

    TEST(MetadataReconcile, CanonicalDcWinsAliasAndPreservesAliasNativeIds)
    {
        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";
        static constexpr std::string_view kTiff
            = "http://ns.adobe.com/tiff/1.0/";
        static constexpr std::string_view kCustom
            = "https://example.test/custom/";
        MetaStore store;
        const BlockId block = store.add_block(BlockInfo {});
        static constexpr std::string_view kDescription = "Caf\xc3\xa9";
        const EntryId canonical
            = add_xmp_text(&store, block, kDc,
                           "description[@xml:lang=x-default]", kDescription);
        const EntryId alias   = add_xmp_text(&store, block, kTiff,
                                             "ImageDescription", "stale alias");
        const EntryId sibling = add_xmp_text(&store, block, kDc,
                                             "description[@xml:lang=fr-FR]",
                                             "Bonjour");
        const EntryId custom  = add_xmp_text(&store, block, kCustom, "Note",
                                             "keep custom tree");
        Entry native_entry;
        native_entry.key   = make_exif_tag_key(store.arena(), "ifd0", 0x010eU);
        native_entry.value = make_text(store.arena(), "stale native",
                                       TextEncoding::Ascii);
        native_entry.origin.block          = block;
        native_entry.origin.order_in_block = 41U;
        native_entry.origin.wire_type      = { WireFamily::Tiff, 2U };
        native_entry.origin.wire_count     = native_entry.value.count + 1U;
        native_entry.origin.wire_type_name = store.arena().append_string(
            "original-ascii-hint");
        native_entry.origin.name_context_kind
            = EntryNameContextKind::SonyMainCompat;
        native_entry.origin.name_context_variant = 7U;
        native_entry.flags                       = EntryFlags::Dirty;
        const EntryId native = store.add_entry(native_entry);
        const EntryId native_tombstone
            = add_exif_text(&store, block, 0x010eU, "", 2U, TextEncoding::Ascii,
                            EntryFlags::Dirty | EntryFlags::Deleted);
        ASSERT_NE(canonical, kInvalidEntryId);
        ASSERT_NE(alias, kInvalidEntryId);
        ASSERT_NE(sibling, kInvalidEntryId);
        ASSERT_NE(custom, kInvalidEntryId);
        ASSERT_NE(native, kInvalidEntryId);
        ASSERT_NE(native_tombstone, kInvalidEntryId);
        store.finalize();

        MetadataReconcileOptions options;
        options.enable_exif_bridge = true;
        options.participate_iptc   = false;
        options.conflict_policy
            = MetadataReconcileConflictPolicy::PreferSourceOrder;
        for (const MetadataReconcileDeletionPolicy deletion_policy :
             { MetadataReconcileDeletionPolicy::Ignore,
               MetadataReconcileDeletionPolicy::PropagateDirty }) {
            options.deletion_policy = deletion_policy;
            MetaStore output        = store;
            const MetadataReconcileResult result
                = reconcile_descriptive_metadata(output, options, &output);
            ASSERT_EQ(result.status, MetadataReconcileStatus::Ok);
            ASSERT_LT(canonical, output.entries().size());
            ASSERT_LT(alias, output.entries().size());
            ASSERT_LT(sibling, output.entries().size());
            ASSERT_LT(custom, output.entries().size());
            ASSERT_LT(native, output.entries().size());
            ASSERT_LT(native_tombstone, output.entries().size());
            EXPECT_EQ(entry_text(output, output.entry(canonical)),
                      kDescription);
            EXPECT_EQ(entry_text(output, output.entry(alias)), kDescription);
            EXPECT_EQ(entry_text(output, output.entry(native)), kDescription);
            EXPECT_EQ(entry_text(output, output.entry(sibling)), "Bonjour");
            EXPECT_EQ(entry_text(output, output.entry(custom)),
                      "keep custom tree");

            const Entry& projected_native = output.entry(native);
            EXPECT_EQ(projected_native.key.data.exif_tag.tag, 0x010eU);
            EXPECT_EQ(projected_native.value.kind, MetaValueKind::Text);
            EXPECT_EQ(projected_native.value.elem_type, MetaElementType::U8);
            EXPECT_EQ(projected_native.value.text_encoding, TextEncoding::Utf8);
            EXPECT_EQ(projected_native.value.count, kDescription.size());
            EXPECT_EQ(projected_native.origin.wire_type.family,
                      WireFamily::Tiff);
            EXPECT_EQ(projected_native.origin.wire_type.code, 129U);
            EXPECT_EQ(projected_native.origin.wire_count,
                      kDescription.size() + 1U);
            EXPECT_EQ(projected_native.origin.block, block);
            EXPECT_EQ(projected_native.origin.order_in_block, 41U);
            EXPECT_EQ(projected_native.origin.name_context_kind,
                      EntryNameContextKind::SonyMainCompat);
            EXPECT_EQ(projected_native.origin.name_context_variant, 7U);
            EXPECT_TRUE(entry_wire_type_name(output, projected_native).empty());
            EXPECT_TRUE(
                any(output.entry(native_tombstone).flags, EntryFlags::Deleted));
            EXPECT_EQ(find_exif(output, 0x010eU), native);
        }
    }

    TEST(MetadataReconcile, ExifPriorityUsesAliasFallbackAndRetainsNativeId)
    {
        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";
        static constexpr std::string_view kTiff
            = "http://ns.adobe.com/tiff/1.0/";
        MetaStore store;
        const BlockId block  = store.add_block(BlockInfo {});
        const EntryId native = add_exif_text(&store, block, 0x010eU,
                                             "Caf\xc3\xa9", 129U,
                                             TextEncoding::Utf8);
        ASSERT_NE(native, kInvalidEntryId);
        store.finalize();

        MetadataReconcileOptions options;
        options.enable_exif_bridge = true;
        options.participate_iptc   = false;
        options.family_priority    = { MetadataReconcileFamily::Exif,
                                       MetadataReconcileFamily::Xmp,
                                       MetadataReconcileFamily::Iptc };
        MetaStore output;
        const MetadataReconcileResult result
            = reconcile_descriptive_metadata(store, options, &output);
        ASSERT_EQ(result.status, MetadataReconcileStatus::Ok);
        const EntryId dc    = find_xmp(output, kDc,
                                       "description[@xml:lang=x-default]");
        const EntryId alias = find_xmp(output, kTiff, "ImageDescription");
        ASSERT_NE(dc, kInvalidEntryId);
        ASSERT_NE(alias, kInvalidEntryId);
        EXPECT_EQ(entry_text(output, output.entry(dc)), "Caf\xc3\xa9");
        EXPECT_EQ(entry_text(output, output.entry(alias)), "Caf\xc3\xa9");
        EXPECT_EQ(find_exif(output, 0x010eU), native);
        EXPECT_EQ(output.entry(native).origin.wire_type.code, 129U);
    }

    TEST(MetadataReconcile, InvalidExifOriginCannotScopeProjectedUtf8)
    {
        MetaStore source;
        const EntryId native = add_exif_text(&source, kInvalidBlockId, 0x010eU,
                                             "Caf\xc3\xa9", 129U,
                                             TextEncoding::Utf8);
        ASSERT_NE(native, kInvalidEntryId);
        source.finalize();
        MetaStore output;
        const BlockId output_block = output.add_block(BlockInfo {});
        ASSERT_NE(add_xmp_text(&output, output_block,
                               "https://example.test/custom/", "Note",
                               "sentinel"),
                  kInvalidEntryId);
        output.finalize();
        MetadataReconcileOptions options;
        options.enable_exif_bridge = true;
        options.family_priority    = { MetadataReconcileFamily::Exif,
                                       MetadataReconcileFamily::Xmp,
                                       MetadataReconcileFamily::Iptc };
        const MetadataReconcileResult result
            = reconcile_descriptive_metadata(source, options, &output);
        EXPECT_EQ(result.status,
                  MetadataReconcileStatus::SourceEncodingConflict);
        EXPECT_EQ(result.failed_field, MetadataReconcileField::Description);
        EXPECT_EQ(result.failed_family, MetadataReconcileFamily::Xmp);
        EXPECT_EQ(result.entries_added, 0U);
        ASSERT_EQ(output.entries().size(), 1U);
        EXPECT_EQ(entry_text(output, output.entry(0U)), "sentinel");
    }

    TEST(MetadataReconcile, TiffAliasFallbackCreatesCanonicalDcAndNativeExif)
    {
        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";
        static constexpr std::string_view kTiff
            = "http://ns.adobe.com/tiff/1.0/";
        MetaStore source;
        const BlockId block = source.add_block(BlockInfo {});
        const EntryId alias = add_xmp_text(&source, block, kTiff,
                                           "ImageDescription", "Alias source");
        ASSERT_NE(alias, kInvalidEntryId);
        source.finalize();
        MetadataReconcileOptions options;
        options.enable_exif_bridge = true;
        options.participate_iptc   = false;
        MetaStore output;
        const MetadataReconcileResult result
            = reconcile_descriptive_metadata(source, options, &output);
        ASSERT_EQ(result.status, MetadataReconcileStatus::Ok);
        const EntryId canonical = find_xmp(output, kDc,
                                           "description[@xml:lang=x-default]");
        const EntryId exif      = find_exif(output, 0x010eU);
        ASSERT_NE(canonical, kInvalidEntryId);
        ASSERT_NE(exif, kInvalidEntryId);
        EXPECT_EQ(find_xmp(output, kTiff, "ImageDescription"), alias);
        EXPECT_EQ(entry_text(output, output.entry(canonical)), "Alias source");
        EXPECT_EQ(entry_text(output, output.entry(alias)), "Alias source");
        EXPECT_EQ(entry_text(output, output.entry(exif)), "Alias source");
    }

    TEST(MetadataReconcile, SingleCreatorAndScalarRightsSynchronize)
    {
        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";
        static constexpr std::string_view kTiff
            = "http://ns.adobe.com/tiff/1.0/";
        MetaStore source;
        const BlockId block   = source.add_block(BlockInfo {});
        const EntryId creator = add_xmp_text(&source, block, kDc, "creator[7]",
                                             "Alice");
        const EntryId artist_alias    = add_xmp_text(&source, block, kTiff,
                                                     "Artist", "Old artist");
        const EntryId artist          = add_exif_text(&source, block, 0x013bU,
                                                      "Old artist");
        const EntryId rights          = add_xmp_text(&source, block, kDc,
                                                     "rights[@xml:lang=x-default]",
                                                     "Owner");
        const EntryId copyright_alias = add_xmp_text(&source, block, kTiff,
                                                     "Copyright", "Old rights");
        const EntryId copyright       = add_exif_text(&source, block, 0x8298U,
                                                      "Old rights");
        ASSERT_NE(creator, kInvalidEntryId);
        ASSERT_NE(artist_alias, kInvalidEntryId);
        ASSERT_NE(artist, kInvalidEntryId);
        ASSERT_NE(rights, kInvalidEntryId);
        ASSERT_NE(copyright_alias, kInvalidEntryId);
        ASSERT_NE(copyright, kInvalidEntryId);
        source.finalize();
        MetadataReconcileOptions options;
        options.enable_exif_bridge = true;
        options.participate_iptc   = false;
        options.conflict_policy
            = MetadataReconcileConflictPolicy::PreferSourceOrder;
        MetaStore output;
        const MetadataReconcileResult result
            = reconcile_descriptive_metadata(source, options, &output);
        ASSERT_EQ(result.status, MetadataReconcileStatus::Ok);
        EXPECT_EQ(find_xmp(output, kTiff, "Artist"), artist_alias);
        EXPECT_EQ(find_exif(output, 0x013bU), artist);
        EXPECT_EQ(entry_text(output, output.entry(artist_alias)), "Alice");
        EXPECT_EQ(entry_text(output, output.entry(artist)), "Alice");
        EXPECT_EQ(find_xmp(output, kTiff, "Copyright"), copyright_alias);
        EXPECT_EQ(find_exif(output, 0x8298U), copyright);
        EXPECT_EQ(entry_text(output, output.entry(copyright_alias)), "Owner");
        EXPECT_EQ(entry_text(output, output.entry(copyright)), "Owner");
        EXPECT_EQ(entry_path(output, output.entry(creator)), "creator[7]");
        EXPECT_EQ(entry_text(output, output.entry(rights)), "Owner");
    }

    TEST(MetadataReconcile, AliasConflictRollsBackAndDuplicateAliasIsAmbiguous)
    {
        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";
        static constexpr std::string_view kTiff
            = "http://ns.adobe.com/tiff/1.0/";
        MetaStore source;
        const BlockId block = source.add_block(BlockInfo {});
        ASSERT_NE(add_xmp_text(&source, block, kDc,
                               "description[@xml:lang=x-default]", "DC"),
                  kInvalidEntryId);
        ASSERT_NE(add_xmp_text(&source, block, kTiff, "ImageDescription",
                               "alias"),
                  kInvalidEntryId);
        source.finalize();
        MetaStore output;
        const BlockId out_block = output.add_block(BlockInfo {});
        ASSERT_NE(add_xmp_text(&output, out_block,
                               "https://example.test/custom/", "Note",
                               "sentinel"),
                  kInvalidEntryId);
        output.finalize();

        MetadataReconcileOptions options;
        options.enable_exif_bridge = true;
        options.participate_iptc   = false;
        const MetadataReconcileResult conflict
            = reconcile_descriptive_metadata(source, options, &output);
        EXPECT_EQ(conflict.status, MetadataReconcileStatus::Conflict);
        EXPECT_EQ(conflict.failed_field, MetadataReconcileField::Description);
        EXPECT_EQ(conflict.failed_family, MetadataReconcileFamily::Xmp);
        EXPECT_EQ(conflict.entries_added, 0U);
        ASSERT_EQ(output.entries().size(), 1U);
        EXPECT_EQ(entry_text(output, output.entry(0U)), "sentinel");

        MetaStore duplicate;
        const BlockId duplicate_block = duplicate.add_block(BlockInfo {});
        ASSERT_NE(add_xmp_text(&duplicate, duplicate_block, kTiff,
                               "ImageDescription", "one"),
                  kInvalidEntryId);
        ASSERT_NE(add_xmp_text(&duplicate, duplicate_block, kTiff,
                               "ImageDescription", "two"),
                  kInvalidEntryId);
        duplicate.finalize();
        const MetadataReconcileResult ambiguous
            = reconcile_descriptive_metadata(duplicate, options, &output);
        EXPECT_EQ(ambiguous.status, MetadataReconcileStatus::AmbiguousSource);
        EXPECT_EQ(ambiguous.failed_family, MetadataReconcileFamily::Xmp);
        EXPECT_EQ(output.entries().size(), 1U);
        EXPECT_EQ(entry_text(output, output.entry(0U)), "sentinel");
    }

    TEST(MetadataReconcile, DirtyAliasDeletionCreatesMissingNativeMarker)
    {
        static constexpr std::string_view kTiff
            = "http://ns.adobe.com/tiff/1.0/";
        MetaStore source;
        const BlockId block = source.add_block(BlockInfo {});
        const EntryId alias
            = add_xmp_text(&source, block, kTiff, "ImageDescription", "",
                           EntryFlags::Dirty | EntryFlags::Deleted, 37U);
        ASSERT_NE(alias, kInvalidEntryId);
        source.finalize();

        MetadataReconcileOptions options;
        options.enable_exif_bridge = true;
        options.participate_iptc   = false;
        options.deletion_policy
            = MetadataReconcileDeletionPolicy::PropagateDirty;
        MetaStore output;
        const MetadataReconcileResult result
            = reconcile_descriptive_metadata(source, options, &output);
        ASSERT_EQ(result.status, MetadataReconcileStatus::Ok);
        const EntryId native = find_exif(output, 0x010eU, true);
        ASSERT_NE(native, kInvalidEntryId);
        EXPECT_TRUE(any(output.entry(native).flags, EntryFlags::Dirty));
        EXPECT_TRUE(any(output.entry(native).flags, EntryFlags::Deleted));
        EXPECT_EQ(output.entry(native).origin.block, block);
        EXPECT_EQ(output.entry(native).origin.order_in_block, 37U);
        EXPECT_EQ(output.entry(native).value.kind, MetaValueKind::Text);
        EXPECT_EQ(output.entry(native).value.elem_type, MetaElementType::U8);
        EXPECT_EQ(output.entry(native).value.text_encoding,
                  TextEncoding::Ascii);
        EXPECT_EQ(output.entry(native).value.count, 0U);
        EXPECT_EQ(output.entry(native).origin.wire_type.family,
                  WireFamily::Tiff);
        EXPECT_EQ(output.entry(native).origin.wire_type.code, 2U);
        EXPECT_EQ(output.entry(native).origin.wire_count, 1U);
        const MetadataReconcileResult reapplied
            = reconcile_descriptive_metadata(output, options, &output);
        ASSERT_EQ(reapplied.status, MetadataReconcileStatus::Ok);
        EXPECT_EQ(reapplied.entries_added, 0U);
        EXPECT_EQ(reapplied.entries_updated, 0U);
        EXPECT_EQ(reapplied.entries_removed, 0U);
        EXPECT_EQ(find_exif(output, 0x010eU, true), native);
    }

    TEST(MetadataReconcile, DirtyAliasTombstoneConflictPreservesExactOutput)
    {
        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";
        static constexpr std::string_view kTiff
            = "http://ns.adobe.com/tiff/1.0/";
        MetaStore source;
        const BlockId source_block = source.add_block(BlockInfo {});
        ASSERT_NE(add_xmp_text(&source, source_block, kDc,
                               "description[@xml:lang=x-default]", "DC"),
                  kInvalidEntryId);
        ASSERT_NE(add_xmp_text(&source, source_block, kTiff, "ImageDescription",
                               "", EntryFlags::Dirty | EntryFlags::Deleted),
                  kInvalidEntryId);
        ASSERT_NE(add_exif_text(&source, source_block, 0x010eU, "native"),
                  kInvalidEntryId);
        source.finalize();

        MetaStore output;
        const BlockId output_block = output.add_block(BlockInfo {});
        const EntryId note         = add_xmp_text(&output, output_block,
                                                  "https://example.test/custom/",
                                                  "Note", "retain exact output");
        ASSERT_NE(note, kInvalidEntryId);
        output.finalize();
        const std::vector<std::byte> arena_before(output.arena().bytes().begin(),
                                                  output.arena().bytes().end());
        const Entry expected = output.entry(note);

        MetadataReconcileOptions options;
        options.enable_exif_bridge = true;
        options.participate_iptc   = false;
        options.deletion_policy
            = MetadataReconcileDeletionPolicy::PropagateDirty;
        const MetadataReconcileResult result
            = reconcile_descriptive_metadata(source, options, &output);
        EXPECT_EQ(result.status, MetadataReconcileStatus::Conflict);
        EXPECT_EQ(result.failed_family, MetadataReconcileFamily::Exif);
        EXPECT_EQ(result.entries_added, 0U);
        EXPECT_EQ(result.entries_updated, 0U);
        EXPECT_EQ(result.entries_removed, 0U);
        ASSERT_EQ(output.entries().size(), 1U);
        ASSERT_EQ(output.block_count(), 1U);
        EXPECT_EQ(output.entry(note).key.kind, expected.key.kind);
        EXPECT_EQ(output.entry(note).key.data.xmp_property.schema_ns.offset,
                  expected.key.data.xmp_property.schema_ns.offset);
        EXPECT_EQ(output.entry(note).key.data.xmp_property.property_path.offset,
                  expected.key.data.xmp_property.property_path.offset);
        EXPECT_EQ(output.entry(note).value.data.span.offset,
                  expected.value.data.span.offset);
        EXPECT_EQ(output.entry(note).value.data.span.size,
                  expected.value.data.span.size);
        EXPECT_EQ(output.entry(note).flags, expected.flags);
        EXPECT_EQ(output.arena().bytes().size(), arena_before.size());
        EXPECT_TRUE(std::equal(output.arena().bytes().begin(),
                               output.arena().bytes().end(),
                               arena_before.begin(), arena_before.end()));
    }

    TEST(MetadataReconcile, ExifProjectionIsIncludedInOperationBudget)
    {
        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";
        MetaStore source;
        const BlockId source_block = source.add_block(BlockInfo {});
        ASSERT_NE(add_xmp_text(&source, source_block, kDc,
                               "description[@xml:lang=x-default]", "caption"),
                  kInvalidEntryId);
        source.finalize();

        MetaStore output;
        const BlockId output_block = output.add_block(BlockInfo {});
        const EntryId note         = add_xmp_text(&output, output_block,
                                                  "https://example.test/custom/",
                                                  "Note", "unchanged");
        ASSERT_NE(note, kInvalidEntryId);
        output.finalize();
        const std::vector<std::byte> arena_before(output.arena().bytes().begin(),
                                                  output.arena().bytes().end());

        MetadataReconcileOptions options;
        options.enable_exif_bridge    = true;
        options.participate_iptc      = false;
        options.title                 = false;
        options.creators              = false;
        options.keywords              = false;
        options.copyright             = false;
        options.max_source_properties = 1U;
        options.max_operations        = 1U;
        const MetadataReconcileResult result
            = reconcile_descriptive_metadata(source, options, &output);
        EXPECT_EQ(result.status,
                  MetadataReconcileStatus::OperationLimitExceeded);
        EXPECT_EQ(result.entries_added, 0U);
        EXPECT_EQ(result.entries_updated, 0U);
        EXPECT_EQ(result.entries_removed, 0U);
        ASSERT_EQ(output.entries().size(), 1U);
        EXPECT_EQ(entry_text(output, output.entry(note)), "unchanged");
        ASSERT_EQ(output.arena().bytes().size(), arena_before.size());
        EXPECT_TRUE(std::equal(output.arena().bytes().begin(),
                               output.arena().bytes().end(),
                               arena_before.begin(), arena_before.end()));

        MetaStore oversized;
        const BlockId oversized_block = oversized.add_block(BlockInfo {});
        ASSERT_NE(add_xmp_text(&oversized, oversized_block,
                               "https://example.test/custom/", "Unrelated",
                               "keep"),
                  kInvalidEntryId);
        const std::string too_long(65537U, 'a');
        const EntryId oversized_caption
            = add_xmp_text(&oversized, oversized_block, kDc,
                           "description[@xml:lang=x-default]", too_long);
        ASSERT_NE(oversized_caption, kInvalidEntryId);
        oversized.finalize();
        options.max_operations = kMetadataReconcileMaxOperations;
        const auto rejected = reconcile_descriptive_metadata(oversized, options,
                                                             &output);
        EXPECT_EQ(rejected.status, MetadataReconcileStatus::ValueTooLong);
        EXPECT_EQ(rejected.failed_field, MetadataReconcileField::Description);
        EXPECT_EQ(rejected.failed_family, MetadataReconcileFamily::Xmp);
        EXPECT_EQ(rejected.failed_stage,
                  MetadataReconcileStage::ResolveAuthority);
        EXPECT_EQ(rejected.failed_entry, oversized_caption);
        EXPECT_EQ(rejected.entries_added + rejected.entries_updated
                      + rejected.entries_removed,
                  0U);
        ASSERT_EQ(output.entries().size(), 1U);
        EXPECT_EQ(entry_text(output, output.entry(note)), "unchanged");
        EXPECT_TRUE(std::equal(output.arena().bytes().begin(),
                               output.arena().bytes().end(),
                               arena_before.begin(), arena_before.end()));
    }

    TEST(MetadataReconcile, CreatorMultiValueAndLegacyCopyrightAreUnsupported)
    {
        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";
        MetaStore creators;
        const BlockId creator_block = creators.add_block(BlockInfo {});
        ASSERT_NE(add_xmp_text(&creators, creator_block, kDc, "creator[1]",
                               "Alice"),
                  kInvalidEntryId);
        ASSERT_NE(add_xmp_text(&creators, creator_block, kDc, "creator[2]",
                               "Bob"),
                  kInvalidEntryId);
        ASSERT_NE(add_exif_text(&creators, creator_block, 0x013bU, "Alice"),
                  kInvalidEntryId);
        creators.finalize();
        MetadataReconcileOptions options;
        options.enable_exif_bridge = true;
        options.participate_iptc   = false;
        MetaStore output;
        const MetadataReconcileResult creator_result
            = reconcile_descriptive_metadata(creators, options, &output);
        EXPECT_EQ(creator_result.status,
                  MetadataReconcileStatus::UnsupportedSourceShape);
        EXPECT_EQ(creator_result.failed_field, MetadataReconcileField::Creator);

        MetaStore copyright;
        const BlockId copyright_block = copyright.add_block(BlockInfo {});
        static constexpr char kLegacyCopyright[] = "Author\0Owner";
        ASSERT_NE(add_exif_text(&copyright, copyright_block, 0x8298U,
                                std::string_view(kLegacyCopyright,
                                                 sizeof(kLegacyCopyright) - 1U)),
                  kInvalidEntryId);
        copyright.finalize();
        const MetadataReconcileResult copyright_result
            = reconcile_descriptive_metadata(copyright, options, &output);
        EXPECT_EQ(copyright_result.status,
                  MetadataReconcileStatus::UnsupportedSourceShape);
        EXPECT_EQ(copyright_result.failed_field,
                  MetadataReconcileField::Rights);
    }

    TEST(MetadataReconcile, DirtyDeletionPropagatesAcrossAllThreeFamilies)
    {
        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";
        MetaStore source;
        const BlockId block = source.add_block(BlockInfo {});
        ASSERT_NE(add_xmp_text(&source, block, kDc,
                               "description[@xml:lang=x-default]", "",
                               EntryFlags::Dirty | EntryFlags::Deleted),
                  kInvalidEntryId);
        ASSERT_NE(add_iptc_text(&source, block, 120U, "remove me"),
                  kInvalidEntryId);
        ASSERT_NE(add_exif_text(&source, block, 0x010eU, "remove me"),
                  kInvalidEntryId);
        source.finalize();

        MetadataReconcileOptions options;
        options.enable_exif_bridge = true;
        options.conflict_policy
            = MetadataReconcileConflictPolicy::PreferSourceOrder;
        options.deletion_policy
            = MetadataReconcileDeletionPolicy::PropagateDirty;
        MetaStore output;
        const MetadataReconcileResult result
            = reconcile_descriptive_metadata(source, options, &output);
        ASSERT_EQ(result.status, MetadataReconcileStatus::Ok);
        const EntryId iptc = find_iptc(output, 120U, true);
        const EntryId exif = find_exif(output, 0x010eU, true);
        ASSERT_NE(iptc, kInvalidEntryId);
        ASSERT_NE(exif, kInvalidEntryId);
        EXPECT_TRUE(any(output.entry(iptc).flags, EntryFlags::Deleted));
        EXPECT_TRUE(any(output.entry(exif).flags, EntryFlags::Deleted));
    }

    TEST(MetadataReconcile, CreatorRemovalKeepsOneTiffArtistRecord)
    {
        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";
        static constexpr std::string_view kTiff
            = "http://ns.adobe.com/tiff/1.0/";
        for (const bool include_live_artist : { false, true }) {
            SCOPED_TRACE(include_live_artist ? "live TIFF artist"
                                             : "missing TIFF artist");
            MetaStore source;
            const BlockId block = source.add_block(BlockInfo {});
            ASSERT_NE(add_xmp_text(&source, block, kDc, "creator[1]", "",
                                   EntryFlags::Dirty | EntryFlags::Deleted, 0U),
                      kInvalidEntryId);
            if (include_live_artist) {
                ASSERT_NE(add_xmp_text(&source, block, kTiff, "Artist", "Alice",
                                       EntryFlags::None, 1U),
                          kInvalidEntryId);
            }
            source.finalize();

            MetadataReconcileOptions options;
            options.enable_exif_bridge = true;
            options.participate_iptc   = false;
            options.conflict_policy
                = MetadataReconcileConflictPolicy::PreferSourceOrder;
            options.deletion_policy
                = MetadataReconcileDeletionPolicy::PropagateDirty;
            MetaStore output;
            const MetadataReconcileResult first
                = reconcile_descriptive_metadata(source, options, &output);
            ASSERT_EQ(first.status, MetadataReconcileStatus::Ok);
            const EntryId artist = find_xmp(output, kTiff, "Artist", true);
            ASSERT_NE(artist, kInvalidEntryId);
            EXPECT_EQ(any(output.entry(artist).flags, EntryFlags::Deleted),
                      !include_live_artist);
            if (include_live_artist) {
                EXPECT_EQ(entry_text(output, output.entry(artist)), "Alice");
            }

            const size_t entries_after_first = output.entries().size();
            const MetadataReconcileResult repeated
                = reconcile_descriptive_metadata(output, options, &output);
            ASSERT_EQ(repeated.status, MetadataReconcileStatus::Ok);
            EXPECT_EQ(repeated.entries_added + repeated.entries_updated
                          + repeated.entries_removed,
                      0U);
            EXPECT_EQ(output.entries().size(), entries_after_first);
            EXPECT_EQ(find_xmp(output, kTiff, "Artist", true), artist);
        }
    }

    TEST(MetadataReconcile,
         CreatorHistoryIgnoresRepeatedDeletesAndRejectsLiveDuplicates)
    {
        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";
        static constexpr std::string_view kTiff
            = "http://ns.adobe.com/tiff/1.0/";
        MetaStore source;
        const BlockId block = source.add_block(BlockInfo {});
        ASSERT_NE(add_xmp_text(&source, block, kDc, "creator[1]", "",
                               EntryFlags::Dirty | EntryFlags::Deleted, 0U),
                  kInvalidEntryId);
        ASSERT_NE(add_xmp_text(&source, block, kDc, "creator[1]", "",
                               EntryFlags::Dirty | EntryFlags::Deleted, 1U),
                  kInvalidEntryId);
        source.finalize();

        MetadataReconcileOptions options;
        options.enable_exif_bridge = true;
        options.participate_iptc   = false;
        options.conflict_policy
            = MetadataReconcileConflictPolicy::PreferSourceOrder;
        options.deletion_policy
            = MetadataReconcileDeletionPolicy::PropagateDirty;
        MetaStore output;
        const MetadataReconcileResult result
            = reconcile_descriptive_metadata(source, options, &output);
        ASSERT_EQ(result.status, MetadataReconcileStatus::Ok);
        const EntryId artist = find_xmp(output, kTiff, "Artist", true);
        ASSERT_NE(artist, kInvalidEntryId);
        EXPECT_TRUE(any(output.entry(artist).flags, EntryFlags::Deleted));
        size_t aliases_after_first = 0U;
        for (EntryId id = 0U; id < output.entries().size(); ++id) {
            const Entry& entry = output.entry(id);
            if (entry.key.kind == MetaKeyKind::XmpProperty
                && entry_schema(output, entry) == kTiff
                && entry_path(output, entry) == "Artist")
                ++aliases_after_first;
        }
        EXPECT_EQ(aliases_after_first, 1U);
        const size_t entries_after_first = output.entries().size();
        const MetadataReconcileResult repeated
            = reconcile_descriptive_metadata(output, options, &output);
        ASSERT_EQ(repeated.status, MetadataReconcileStatus::Ok);
        EXPECT_EQ(repeated.entries_added + repeated.entries_updated
                      + repeated.entries_removed,
                  0U);
        EXPECT_EQ(output.entries().size(), entries_after_first);
        size_t aliases_after_repeat = 0U;
        for (EntryId id = 0U; id < output.entries().size(); ++id) {
            const Entry& entry = output.entry(id);
            if (entry.key.kind == MetaKeyKind::XmpProperty
                && entry_schema(output, entry) == kTiff
                && entry_path(output, entry) == "Artist")
                ++aliases_after_repeat;
        }
        EXPECT_EQ(aliases_after_repeat, aliases_after_first);

        MetaStore ambiguous;
        const BlockId ambiguous_block = ambiguous.add_block(BlockInfo {});
        ASSERT_NE(add_xmp_text(&ambiguous, ambiguous_block, kDc, "creator[1]",
                               "Alice", EntryFlags::Dirty, 0U),
                  kInvalidEntryId);
        ASSERT_NE(add_xmp_text(&ambiguous, ambiguous_block, kDc, "creator[1]",
                               "Bob", EntryFlags::Dirty, 1U),
                  kInvalidEntryId);
        ambiguous.finalize();
        options.enable_exif_bridge = false;
        EXPECT_EQ(
            reconcile_descriptive_metadata(ambiguous, options, &output).status,
            MetadataReconcileStatus::AmbiguousSource);
    }

    TEST(MetadataReconcile, IgnoreDeletionKeepsActiveIptcAndExifValues)
    {
        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";
        MetaStore source;
        const BlockId block = source.add_block(BlockInfo {});
        ASSERT_NE(add_xmp_text(&source, block, kDc,
                               "description[@xml:lang=x-default]", "",
                               EntryFlags::Dirty | EntryFlags::Deleted),
                  kInvalidEntryId);
        ASSERT_NE(add_iptc_text(&source, block, 120U, "keep"), kInvalidEntryId);
        ASSERT_NE(add_exif_text(&source, block, 0x010eU, "keep"),
                  kInvalidEntryId);
        source.finalize();
        MetadataReconcileOptions options;
        options.enable_exif_bridge = true;
        options.deletion_policy    = MetadataReconcileDeletionPolicy::Ignore;
        MetaStore output;
        const MetadataReconcileResult result
            = reconcile_descriptive_metadata(source, options, &output);
        ASSERT_EQ(result.status, MetadataReconcileStatus::Ok);
        const EntryId iptc = find_iptc(output, 120U);
        const EntryId exif = find_exif(output, 0x010eU);
        ASSERT_NE(iptc, kInvalidEntryId);
        ASSERT_NE(exif, kInvalidEntryId);
        EXPECT_FALSE(any(output.entry(iptc).flags, EntryFlags::Deleted));
        EXPECT_FALSE(any(output.entry(exif).flags, EntryFlags::Deleted));
        EXPECT_EQ(entry_text(output, output.entry(iptc)), "keep");
        EXPECT_EQ(entry_text(output, output.entry(exif)), "keep");
    }

    TEST(MetadataReconcile,
         AliasDirtyTombstonesRespectActivePrecedenceAndIgnore)
    {
        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";
        static constexpr std::string_view kTiff
            = "http://ns.adobe.com/tiff/1.0/";
        for (const MetadataReconcileDeletionPolicy policy :
             { MetadataReconcileDeletionPolicy::Ignore,
               MetadataReconcileDeletionPolicy::PropagateDirty }) {
            MetaStore source;
            const BlockId block = source.add_block(BlockInfo {});
            const EntryId dc    = add_xmp_text(&source, block, kDc,
                                               "description[@xml:lang=x-default]",
                                               "keep");
            const EntryId alias_tombstone
                = add_xmp_text(&source, block, kTiff, "ImageDescription", "",
                               EntryFlags::Dirty | EntryFlags::Deleted);
            const EntryId alias_active
                = policy == MetadataReconcileDeletionPolicy::PropagateDirty
                      ? add_xmp_text(&source, block, kTiff, "ImageDescription",
                                     "keep")
                      : kInvalidEntryId;
            const EntryId native = add_exif_text(&source, block, 0x010eU,
                                                 "old native");
            ASSERT_NE(dc, kInvalidEntryId);
            ASSERT_NE(alias_tombstone, kInvalidEntryId);
            ASSERT_NE(native, kInvalidEntryId);
            if (policy == MetadataReconcileDeletionPolicy::PropagateDirty) {
                ASSERT_NE(alias_active, kInvalidEntryId);
            }
            source.finalize();

            MetadataReconcileOptions options;
            options.enable_exif_bridge = true;
            options.participate_iptc   = false;
            options.deletion_policy    = policy;
            options.conflict_policy
                = MetadataReconcileConflictPolicy::PreferSourceOrder;
            MetaStore output;
            const MetadataReconcileResult result
                = reconcile_descriptive_metadata(source, options, &output);
            ASSERT_EQ(result.status, MetadataReconcileStatus::Ok);
            const EntryId active_alias  = find_xmp(output, kTiff,
                                                   "ImageDescription");
            const EntryId active_native = find_exif(output, 0x010eU);
            ASSERT_NE(active_alias, kInvalidEntryId);
            ASSERT_NE(active_native, kInvalidEntryId);
            EXPECT_EQ(entry_text(output, output.entry(active_alias)), "keep");
            EXPECT_EQ(entry_text(output, output.entry(active_native)), "keep");
            EXPECT_TRUE(
                any(output.entry(alias_tombstone).flags, EntryFlags::Deleted));
            if (alias_active != kInvalidEntryId) {
                EXPECT_EQ(find_xmp(output, kTiff, "ImageDescription"),
                          alias_active);
            }
        }
    }

    TEST(MetadataReconcile, AliasOnlyDirtyDeletionReachesExif)
    {
        static constexpr std::string_view kTiff
            = "http://ns.adobe.com/tiff/1.0/";
        MetaStore source;
        const BlockId block = source.add_block(BlockInfo {});
        const EntryId alias
            = add_xmp_text(&source, block, kTiff, "ImageDescription", "",
                           EntryFlags::Dirty | EntryFlags::Deleted);
        Entry native_entry;
        native_entry.key   = make_exif_tag_key(source.arena(), "ifd0", 0x010eU);
        native_entry.value = make_text(source.arena(), "inactive clean value",
                                       TextEncoding::Ascii);
        native_entry.origin.block          = block;
        native_entry.origin.order_in_block = 51U;
        native_entry.origin.wire_type      = { WireFamily::Tiff, 2U };
        native_entry.origin.wire_count     = native_entry.value.count + 1U;
        native_entry.origin.wire_type_name = source.arena().append_string(
            "clean-native-hint");
        native_entry.origin.name_context_kind
            = EntryNameContextKind::SonyMainCompat;
        native_entry.origin.name_context_variant = 9U;
        native_entry.flags                       = EntryFlags::Deleted;
        const EntryId native = source.add_entry(native_entry);
        ASSERT_NE(alias, kInvalidEntryId);
        ASSERT_NE(native, kInvalidEntryId);
        source.finalize();
        MetadataReconcileOptions options;
        options.enable_exif_bridge = true;
        options.participate_iptc   = false;
        options.deletion_policy
            = MetadataReconcileDeletionPolicy::PropagateDirty;
        options.conflict_policy
            = MetadataReconcileConflictPolicy::PreferSourceOrder;
        MetaStore output;
        const MetadataReconcileResult result
            = reconcile_descriptive_metadata(source, options, &output);
        ASSERT_EQ(result.status, MetadataReconcileStatus::Ok);
        const EntryId output_native = find_exif(output, 0x010eU, true);
        ASSERT_NE(output_native, kInvalidEntryId);
        EXPECT_EQ(output_native, native);
        EXPECT_EQ(output.entries().size(), source.entries().size() + 1U);
        EXPECT_TRUE(
            any(output.entry(output_native).flags, EntryFlags::Deleted));
        EXPECT_TRUE(any(output.entry(output_native).flags, EntryFlags::Dirty));
        EXPECT_EQ(output.entry(output_native).origin.block, block);
        EXPECT_EQ(output.entry(output_native).origin.order_in_block, 51U);
        EXPECT_EQ(output.entry(output_native).origin.wire_type.code, 2U);
        EXPECT_EQ(output.entry(output_native).origin.wire_count,
                  native_entry.origin.wire_count);
        EXPECT_EQ(output.entry(output_native).origin.name_context_kind,
                  EntryNameContextKind::SonyMainCompat);
        EXPECT_EQ(output.entry(output_native).origin.name_context_variant, 9U);
        EXPECT_EQ(entry_wire_type_name(output, output.entry(output_native)),
                  "clean-native-hint");
    }

    TEST(MetadataReconcile,
         OnePropertyOneOperationSucceedsAndLowerLimitsRollback)
    {
        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";
        MetaStore source;
        const BlockId block = source.add_block(BlockInfo {});
        ASSERT_NE(add_xmp_text(&source, block, kDc,
                               "title[@xml:lang=x-default]", "Title"),
                  kInvalidEntryId);
        source.finalize();

        MetadataReconcileOptions options;
        options.description           = false;
        options.creators              = false;
        options.keywords              = false;
        options.copyright             = false;
        options.max_source_properties = 1U;
        options.max_operations        = 1U;
        MetaStore output;
        const MetadataReconcileResult one_op
            = reconcile_descriptive_metadata(source, options, &output);
        ASSERT_EQ(one_op.status, MetadataReconcileStatus::Ok);
        EXPECT_EQ(one_op.entries_added, 1U);
        EXPECT_EQ(find_iptc(output, 5U), 1U);

        MetadataReconcileOptions none_selected;
        none_selected.title       = false;
        none_selected.description = false;
        none_selected.creators    = false;
        none_selected.keywords    = false;
        none_selected.copyright   = false;
        const MetadataReconcileResult no_fields
            = reconcile_descriptive_metadata(source, none_selected, &output);
        EXPECT_EQ(no_fields.status, MetadataReconcileStatus::InvalidOptions);

        MetaStore two_values;
        const BlockId two_block = two_values.add_block(BlockInfo {});
        ASSERT_NE(add_xmp_text(&two_values, two_block, kDc,
                               "title[@xml:lang=x-default]", "Title"),
                  kInvalidEntryId);
        ASSERT_NE(add_xmp_text(&two_values, two_block, kDc,
                               "description[@xml:lang=x-default]",
                               "Description"),
                  kInvalidEntryId);
        two_values.finalize();
        MetadataReconcileOptions lower_ops;
        lower_ops.max_operations = 1U;
        MetaStore sentinel;
        const BlockId sentinel_block = sentinel.add_block(BlockInfo {});
        ASSERT_NE(add_xmp_text(&sentinel, sentinel_block,
                               "https://example.test/custom/", "Note",
                               "retain"),
                  kInvalidEntryId);
        sentinel.finalize();
        const MetadataReconcileResult rejected
            = reconcile_descriptive_metadata(two_values, lower_ops, &sentinel);
        EXPECT_EQ(rejected.status,
                  MetadataReconcileStatus::OperationLimitExceeded);
        EXPECT_EQ(rejected.entries_added, 0U);
        ASSERT_EQ(sentinel.entries().size(), 1U);
        EXPECT_EQ(entry_text(sentinel, sentinel.entry(0U)), "retain");

        lower_ops                       = MetadataReconcileOptions {};
        lower_ops.max_source_properties = 1U;
        const MetadataReconcileResult property_rejected
            = reconcile_descriptive_metadata(two_values, lower_ops, &sentinel);
        EXPECT_EQ(property_rejected.status,
                  MetadataReconcileStatus::SourceLimitExceeded);
        ASSERT_EQ(sentinel.entries().size(), 1U);
        EXPECT_EQ(entry_text(sentinel, sentinel.entry(0U)), "retain");
    }

    TEST(MetadataReconcile, BlockOnlySourceLimitAndIdempotentExifNoop)
    {
        MetaStore block_only;
        block_only.add_block(BlockInfo {});
        block_only.add_block(BlockInfo {});
        block_only.finalize();
        MetadataReconcileOptions limited;
        limited.max_source_entries = 1U;
        MetaStore output;
        const MetadataReconcileResult block_limit
            = reconcile_descriptive_metadata(block_only, limited, &output);
        EXPECT_EQ(block_limit.status,
                  MetadataReconcileStatus::SourceLimitExceeded);

        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";
        static constexpr std::string_view kTiff
            = "http://ns.adobe.com/tiff/1.0/";
        MetaStore synchronized;
        const BlockId block         = synchronized.add_block(BlockInfo {});
        const std::string_view text = "same value";
        const EntryId dc            = add_xmp_text(&synchronized, block, kDc,
                                                   "description[@xml:lang=x-default]",
                                                   text);
        const EntryId alias         = add_xmp_text(&synchronized, block, kTiff,
                                                   "ImageDescription", text);
        const EntryId exif = add_exif_text(&synchronized, block, 0x010eU, text);
        ASSERT_NE(dc, kInvalidEntryId);
        ASSERT_NE(alias, kInvalidEntryId);
        ASSERT_NE(exif, kInvalidEntryId);
        synchronized.finalize();
        MetadataReconcileOptions options;
        options.enable_exif_bridge = true;
        options.participate_iptc   = false;
        const MetadataReconcileResult first
            = reconcile_descriptive_metadata(synchronized, options,
                                             &synchronized);
        ASSERT_EQ(first.status, MetadataReconcileStatus::Ok);
        EXPECT_EQ(first.entries_added + first.entries_updated
                      + first.entries_removed,
                  0U);
        const MetadataReconcileResult second
            = reconcile_descriptive_metadata(synchronized, options,
                                             &synchronized);
        EXPECT_EQ(second.status, MetadataReconcileStatus::Ok);
        EXPECT_EQ(second.entries_added + second.entries_updated
                      + second.entries_removed,
                  0U);
        EXPECT_EQ(find_xmp(synchronized, kDc,
                           "description[@xml:lang=x-default]"),
                  dc);
        EXPECT_EQ(find_xmp(synchronized, kTiff, "ImageDescription"), alias);
        EXPECT_EQ(find_exif(synchronized, 0x010eU), exif);
    }

    TEST(MetadataReconcile, KeywordEqualityUsesMultisetAndPreservesDuplicates)
    {
        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";
        MetaStore source;
        const BlockId block = source.add_block(BlockInfo {});
        ASSERT_NE(add_xmp_text(&source, block, kDc, "subject[1]", "red"),
                  kInvalidEntryId);
        ASSERT_NE(add_xmp_text(&source, block, kDc, "subject[2]", "red"),
                  kInvalidEntryId);
        ASSERT_NE(add_xmp_text(&source, block, kDc, "subject[3]", "blue"),
                  kInvalidEntryId);
        ASSERT_NE(add_iptc_text(&source, block, 25U, "blue", 1U),
                  kInvalidEntryId);
        ASSERT_NE(add_iptc_text(&source, block, 25U, "red", 2U),
                  kInvalidEntryId);
        ASSERT_NE(add_iptc_text(&source, block, 25U, "red", 3U),
                  kInvalidEntryId);
        source.finalize();
        MetadataReconcileOptions options;
        options.title       = false;
        options.description = false;
        options.creators    = false;
        options.copyright   = false;
        MetaStore output;
        const MetadataReconcileResult equal
            = reconcile_descriptive_metadata(source, options, &output);
        ASSERT_EQ(equal.status, MetadataReconcileStatus::Ok);
        EXPECT_EQ(equal.entries_added + equal.entries_updated
                      + equal.entries_removed,
                  0U);

        MetaStore mismatch;
        const BlockId mismatch_block = mismatch.add_block(BlockInfo {});
        ASSERT_NE(add_xmp_text(&mismatch, mismatch_block, kDc, "subject[1]",
                               "red"),
                  kInvalidEntryId);
        ASSERT_NE(add_xmp_text(&mismatch, mismatch_block, kDc, "subject[2]",
                               "red"),
                  kInvalidEntryId);
        ASSERT_NE(add_xmp_text(&mismatch, mismatch_block, kDc, "subject[3]",
                               "blue"),
                  kInvalidEntryId);
        ASSERT_NE(add_iptc_text(&mismatch, mismatch_block, 25U, "blue", 1U),
                  kInvalidEntryId);
        ASSERT_NE(add_iptc_text(&mismatch, mismatch_block, 25U, "red", 2U),
                  kInvalidEntryId);
        ASSERT_NE(add_iptc_text(&mismatch, mismatch_block, 25U, "blue", 3U),
                  kInvalidEntryId);
        mismatch.finalize();
        const MetadataReconcileResult unequal
            = reconcile_descriptive_metadata(mismatch, options, &output);
        EXPECT_EQ(unequal.status, MetadataReconcileStatus::Conflict);
        EXPECT_EQ(unequal.failed_field, MetadataReconcileField::Keywords);
        EXPECT_EQ(unequal.entries_added, 0U);
    }

    TEST(MetadataReconcile, RepeatedKeywordsAcrossBlocksUseStableOrder)
    {
        constexpr std::string_view dc = "http://purl.org/dc/elements/1.1/";
        constexpr std::array<std::string_view, 4U> words = { "red", "green",
                                                             "blue", "red" };
        for (const bool split : { false, true }) {
            SCOPED_TRACE(split);
            MetaStore store;
            const BlockId first  = store.add_block(BlockInfo {});
            const BlockId second = split ? store.add_block(BlockInfo {})
                                         : first;
            for (uint32_t i = 0U; i < words.size(); ++i) {
                const BlockId block  = i < 2U ? first : second;
                const uint32_t order = (split ? i % 2U : i) + 1U;
                ASSERT_NE(add_iptc_text(&store, block, 25U, words[i], order),
                          kInvalidEntryId);
            }
            store.finalize();
            MetadataReconcileOptions options;
            // Four scratch projections plus four final additions.
            options.max_operations = 7U;
            const auto limited = reconcile_descriptive_metadata(store, options,
                                                                &store);
            EXPECT_EQ(limited.status,
                      MetadataReconcileStatus::OperationLimitExceeded);
            EXPECT_EQ(limited.entries_added + limited.entries_updated
                          + limited.entries_removed,
                      0U);
            ASSERT_EQ(store.entries().size(), words.size());
            options.max_operations = 8U;
            const auto result = reconcile_descriptive_metadata(store, options,
                                                               &store);
            ASSERT_EQ(result.status, MetadataReconcileStatus::Ok);
            EXPECT_EQ(result.entries_added, words.size());
            for (uint32_t i = 0U; i < words.size(); ++i) {
                const std::string path = "subject[" + std::to_string(i + 1U)
                                         + "]";
                const EntryId id = find_xmp(store, dc, path);
                ASSERT_NE(id, kInvalidEntryId);
                const Entry& entry = store.entry(id);
                EXPECT_EQ(entry_text(store, entry), words[i]);
                EXPECT_EQ(entry.origin.block, i < 2U ? first : second);
                EXPECT_EQ(entry.origin.order_in_block,
                          (split ? i % 2U : i) + 1U);
            }
        }
    }

    TEST(MetadataReconcile, IptcWinsAndReplacesKeywordsAcrossBlocks)
    {
        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";
        MetaStore source;
        const BlockId xmp_first   = source.add_block(BlockInfo {});
        const BlockId xmp_second  = source.add_block(BlockInfo {});
        const BlockId iptc_first  = source.add_block(BlockInfo {});
        const BlockId iptc_second = source.add_block(BlockInfo {});
        ASSERT_NE(add_xmp_text(&source, xmp_first, kDc, "subject[1]", "old-a"),
                  kInvalidEntryId);
        ASSERT_NE(add_xmp_text(&source, xmp_second, kDc, "subject[2]", "old-b"),
                  kInvalidEntryId);
        ASSERT_NE(add_iptc_text(&source, iptc_first, 25U, "new-a", 1U),
                  kInvalidEntryId);
        ASSERT_NE(add_iptc_text(&source, iptc_second, 25U, "new-b", 1U),
                  kInvalidEntryId);
        source.finalize();

        MetadataReconcileOptions options;
        options.family_priority = { MetadataReconcileFamily::Iptc,
                                    MetadataReconcileFamily::Xmp,
                                    MetadataReconcileFamily::Exif };
        options.conflict_policy
            = MetadataReconcileConflictPolicy::PreferSourceOrder;
        MetaStore output;
        const MetadataReconcileResult result
            = reconcile_descriptive_metadata(source, options, &output);
        ASSERT_EQ(result.status, MetadataReconcileStatus::Ok);
        EXPECT_EQ(result.entries_added, 0U);
        EXPECT_EQ(result.entries_updated, 2U);
        EXPECT_EQ(result.entries_removed, 0U);
        const EntryId first  = find_xmp(output, kDc, "subject[1]");
        const EntryId second = find_xmp(output, kDc, "subject[2]");
        ASSERT_NE(first, kInvalidEntryId);
        ASSERT_NE(second, kInvalidEntryId);
        EXPECT_EQ(entry_text(output, output.entry(first)), "new-a");
        EXPECT_EQ(entry_text(output, output.entry(second)), "new-b");
    }

    TEST(MetadataReconcile, XmpWinsAndReplacesKeywordsAcrossBlocks)
    {
        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";
        static constexpr std::array<std::string_view, 4U> kValues
            = { "fresh-a", "fresh-b", "fresh-a", "fresh-d" };
        MetaStore source;
        const BlockId xmp_block         = source.add_block(BlockInfo {});
        const BlockId first_iptc_block  = source.add_block(BlockInfo {});
        const BlockId second_iptc_block = source.add_block(BlockInfo {});
        for (size_t i = 0U; i < kValues.size(); ++i) {
            const std::string path = "subject[" + std::to_string(i + 1U) + "]";
            ASSERT_NE(add_xmp_text(&source, xmp_block, kDc, path, kValues[i]),
                      kInvalidEntryId);
        }
        // One value already matches in block order. A global sort by
        // rank alone would move it and require a fourth update.
        const std::array<EntryId, 4U> targets
            = { add_iptc_text(&source, first_iptc_block, 25U, "old-a", 1U),
                add_iptc_text(&source, first_iptc_block, 25U, "fresh-b", 2U),
                add_iptc_text(&source, second_iptc_block, 25U, "old-c", 1U),
                add_iptc_text(&source, second_iptc_block, 25U, "old-d", 2U) };
        for (const EntryId id : targets) {
            ASSERT_NE(id, kInvalidEntryId);
        }
        source.finalize();

        MetadataReconcileOptions options;
        options.family_priority = { MetadataReconcileFamily::Xmp,
                                    MetadataReconcileFamily::Iptc,
                                    MetadataReconcileFamily::Exif };
        options.conflict_policy
            = MetadataReconcileConflictPolicy::PreferSourceOrder;
        MetaStore output;
        const MetadataReconcileResult result
            = reconcile_descriptive_metadata(source, options, &output);
        ASSERT_EQ(result.status, MetadataReconcileStatus::Ok);
        EXPECT_EQ(result.entries_added, 0U);
        EXPECT_EQ(result.entries_updated, 3U);
        EXPECT_EQ(result.entries_removed, 0U);
        ASSERT_EQ(output.entries().size(), source.entries().size());
        for (size_t i = 0U; i < targets.size(); ++i) {
            const Entry& entry = output.entry(targets[i]);
            EXPECT_FALSE(any(entry.flags, EntryFlags::Deleted));
            EXPECT_EQ(entry_text(output, entry), kValues[i]);
            EXPECT_EQ(entry.origin.block,
                      i < 2U ? first_iptc_block : second_iptc_block);
            EXPECT_EQ(entry.origin.order_in_block, i % 2U + 1U);
        }

        const MetadataReconcileResult second
            = reconcile_descriptive_metadata(output, options, &output);
        ASSERT_EQ(second.status, MetadataReconcileStatus::Ok);
        EXPECT_EQ(second.entries_added + second.entries_updated
                      + second.entries_removed,
                  0U);
    }

    static EntryId add_utf8_marker(MetaStore* store, BlockId block)
    {
        constexpr std::array<std::byte, 3U> marker
            = { std::byte { 0x1bU }, std::byte { 0x25U }, std::byte { 0x47U } };
        Entry entry;
        entry.key          = make_iptc_dataset_key(1U, 90U);
        entry.value        = make_bytes(store->arena(), marker);
        entry.origin.block = block;
        entry.flags        = EntryFlags::Dirty;
        return store->add_entry(entry);
    }

    TEST(MetadataReconcile, Utf8ProjectionAcceptsMarkerInCompatibleBlock)
    {
        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";
        static constexpr std::string_view kTitle = "Caf\xc3\xa9";
        const BlockInfo compatible_info {};

        MetaStore source;
        const BlockId title_block  = source.add_block(compatible_info);
        const BlockId marker_block = source.add_block(compatible_info);
        ASSERT_NE(add_xmp_text(&source, title_block, kDc,
                               "title[@xml:lang=x-default]", kTitle),
                  kInvalidEntryId);
        ASSERT_NE(add_utf8_marker(&source, marker_block), kInvalidEntryId);
        source.finalize();

        MetadataReconcileOptions options;
        options.description = false;
        options.creators    = false;
        options.keywords    = false;
        options.copyright   = false;
        MetaStore output;
        const MetadataReconcileResult result
            = reconcile_descriptive_metadata(source, options, &output);
        ASSERT_EQ(result.status, MetadataReconcileStatus::Ok);
        const EntryId title = find_iptc(output, 5U);
        ASSERT_NE(title, kInvalidEntryId);
        EXPECT_EQ(entry_text(output, output.entry(title)), kTitle);
        EXPECT_EQ(output.entry(title).origin.block, title_block);

        EntryId output_marker = kInvalidEntryId;
        for (EntryId id = 0U; id < output.entries().size(); ++id) {
            const Entry& entry = output.entry(id);
            if (entry.key.kind == MetaKeyKind::IptcDataset
                && entry.key.data.iptc_dataset.record == 1U
                && entry.key.data.iptc_dataset.dataset == 90U
                && !any(entry.flags, EntryFlags::Deleted))
                output_marker = id;
        }
        ASSERT_NE(output_marker, kInvalidEntryId);
        EXPECT_EQ(output.entry(output_marker).origin.block, marker_block);

        MetaStore native_source;
        const BlockId native_title_block = native_source.add_block(
            compatible_info);
        const BlockId native_marker_block = native_source.add_block(
            compatible_info);
        ASSERT_NE(add_iptc_text(&native_source, native_title_block, 5U, kTitle,
                                7U),
                  kInvalidEntryId);
        ASSERT_NE(add_utf8_marker(&native_source, native_marker_block),
                  kInvalidEntryId);
        native_source.finalize();
        // Charge the original IPTC title, original and scratch markers, and
        // both the scratch and final XMP titles.
        constexpr uint64_t kMarkerBytes = 4U + 3U;
        constexpr uint64_t kXmpTitleBytes
            = kDc.size() + std::string_view("title[@xml:lang=x-default]").size()
              + kTitle.size();
        MetadataReconcileOptions native_options = options;
        native_options.max_total_participating_bytes
            = 4U + kTitle.size() + 2U * (kMarkerBytes + kXmpTitleBytes);
        MetaStore native_output;
        const MetadataReconcileResult native_result
            = reconcile_descriptive_metadata(native_source, native_options,
                                             &native_output);
        ASSERT_EQ(native_result.status, MetadataReconcileStatus::Ok);
        const EntryId native_xmp = find_xmp(native_output, kDc,
                                            "title[@xml:lang=x-default]");
        ASSERT_NE(native_xmp, kInvalidEntryId);
        EXPECT_EQ(entry_text(native_output, native_output.entry(native_xmp)),
                  kTitle);
        EXPECT_EQ(native_output.entry(native_xmp).origin.block,
                  native_title_block);
        EXPECT_EQ(native_output.entry(native_xmp).origin.order_in_block, 7U);

        MetadataReconcileOptions native_limit = options;
        native_limit.max_operations           = 2U;
        MetaStore native_sentinel;
        const BlockId native_sentinel_block = native_sentinel.add_block(
            BlockInfo {});
        ASSERT_NE(add_xmp_text(&native_sentinel, native_sentinel_block,
                               "https://example.test/custom/", "Note",
                               "retain"),
                  kInvalidEntryId);
        native_sentinel.finalize();
        const MetadataReconcileResult native_limited
            = reconcile_descriptive_metadata(native_source, native_limit,
                                             &native_sentinel);
        EXPECT_EQ(native_limited.status,
                  MetadataReconcileStatus::OperationLimitExceeded);
        ASSERT_EQ(native_sentinel.entries().size(), 1U);
        EXPECT_EQ(entry_text(native_sentinel, native_sentinel.entry(0U)),
                  "retain");

        --native_options.max_total_participating_bytes;
        const MetadataReconcileResult byte_limited
            = reconcile_descriptive_metadata(native_source, native_options,
                                             &native_sentinel);
        EXPECT_EQ(byte_limited.status,
                  MetadataReconcileStatus::SourceLimitExceeded);
        EXPECT_EQ(byte_limited.failed_stage, MetadataReconcileStage::Preflight);
        EXPECT_EQ(byte_limited.entries_added, 0U);
        ASSERT_EQ(native_sentinel.entries().size(), 1U);
        EXPECT_EQ(entry_text(native_sentinel, native_sentinel.entry(0U)),
                  "retain");

        MetaStore incompatible;
        const BlockId incompatible_title_block = incompatible.add_block(
            compatible_info);
        const BlockId incompatible_marker_block = incompatible.add_block(
            BlockInfo { 1U, 2U, 4U });
        ASSERT_NE(add_xmp_text(&incompatible, incompatible_title_block, kDc,
                               "title[@xml:lang=x-default]", kTitle),
                  kInvalidEntryId);
        ASSERT_NE(add_utf8_marker(&incompatible, incompatible_marker_block),
                  kInvalidEntryId);
        incompatible.finalize();

        MetaStore sentinel;
        const BlockId sentinel_block = sentinel.add_block(BlockInfo {});
        ASSERT_NE(add_xmp_text(&sentinel, sentinel_block,
                               "https://example.test/custom/", "Note",
                               "retain"),
                  kInvalidEntryId);
        sentinel.finalize();
        const MetadataReconcileResult rejected
            = reconcile_descriptive_metadata(incompatible, options, &sentinel);
        EXPECT_EQ(rejected.status,
                  MetadataReconcileStatus::SourceEncodingConflict);
        ASSERT_EQ(sentinel.entries().size(), 1U);
        EXPECT_EQ(entry_text(sentinel, sentinel.entry(0U)), "retain");
    }

    TEST(MetadataReconcile, CompatibleCharsetMarkersStayBlockLocal)
    {
        MetaStore source;
        const BlockId first_block  = source.add_block(BlockInfo {});
        const BlockId second_block = source.add_block(BlockInfo {});
        ASSERT_NE(add_utf8_marker(&source, first_block), kInvalidEntryId);
        ASSERT_NE(add_utf8_marker(&source, second_block), kInvalidEntryId);
        ASSERT_NE(add_iptc_text(&source, first_block, 25U, "Caf\xc3\xa9", 1U),
                  kInvalidEntryId);
        ASSERT_NE(add_iptc_text(&source, second_block, 25U, "Ni\xc3\xb1o", 1U),
                  kInvalidEntryId);
        source.finalize();

        MetaStore output;
        const MetadataReconcileResult result = reconcile_descriptive_metadata(
            source, MetadataReconcileOptions {}, &output);
        ASSERT_EQ(result.status, MetadataReconcileStatus::Ok);
        const EntryId first  = find_xmp(output,
                                        "http://purl.org/dc/elements/1.1/",
                                        "subject[1]");
        const EntryId second = find_xmp(output,
                                        "http://purl.org/dc/elements/1.1/",
                                        "subject[2]");
        ASSERT_NE(first, kInvalidEntryId);
        ASSERT_NE(second, kInvalidEntryId);
        EXPECT_EQ(entry_text(output, output.entry(first)), "Caf\xc3\xa9");
        EXPECT_EQ(entry_text(output, output.entry(second)), "Ni\xc3\xb1o");
        EXPECT_EQ(output.entry(first).origin.block, first_block);
        EXPECT_EQ(output.entry(second).origin.block, second_block);
        uint32_t active_markers = 0U;
        for (const Entry& entry : output.entries()) {
            if (entry.key.kind == MetaKeyKind::IptcDataset
                && entry.key.data.iptc_dataset.record == 1U
                && entry.key.data.iptc_dataset.dataset == 90U
                && !any(entry.flags, EntryFlags::Deleted))
                ++active_markers;
        }
        EXPECT_EQ(active_markers, 2U);

        MetaStore ambiguous;
        const BlockId marker_first  = ambiguous.add_block(BlockInfo {});
        const BlockId marker_second = ambiguous.add_block(BlockInfo {});
        const BlockId value_block   = ambiguous.add_block(BlockInfo {});
        ASSERT_NE(add_utf8_marker(&ambiguous, marker_first), kInvalidEntryId);
        ASSERT_NE(add_utf8_marker(&ambiguous, marker_second), kInvalidEntryId);
        ASSERT_NE(add_iptc_text(&ambiguous, value_block, 25U, "Caf\xc3\xa9", 1U),
                  kInvalidEntryId);
        ambiguous.finalize();
        MetaStore unchanged;
        const BlockId sentinel_block = unchanged.add_block(BlockInfo {});
        ASSERT_NE(add_xmp_text(&unchanged, sentinel_block,
                               "https://example.test/custom/", "Note", "keep"),
                  kInvalidEntryId);
        unchanged.finalize();
        const MetadataReconcileResult rejected = reconcile_descriptive_metadata(
            ambiguous, MetadataReconcileOptions {}, &unchanged);
        EXPECT_EQ(rejected.status,
                  MetadataReconcileStatus::SourceEncodingConflict);
        EXPECT_EQ(rejected.failed_stage, MetadataReconcileStage::Preflight);
        ASSERT_EQ(unchanged.entries().size(), 1U);
        EXPECT_EQ(entry_text(unchanged, unchanged.entry(0U)), "keep");
    }

    TEST(MetadataReconcile, Utf8ProjectionKeepsMarkerInSourceBlockAndReapplies)
    {
        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";
        MetaStore source;
        const BlockId block = source.add_block(BlockInfo {});
        ASSERT_NE(add_xmp_text(&source, block, kDc,
                               "title[@xml:lang=x-default]", "Caf\xc3\xa9"),
                  kInvalidEntryId);
        source.finalize();
        MetadataReconcileOptions options;
        options.description = false;
        options.creators    = false;
        options.keywords    = false;
        options.copyright   = false;
        MetaStore projected;
        const MetadataReconcileResult first
            = reconcile_descriptive_metadata(source, options, &projected);
        ASSERT_EQ(first.status, MetadataReconcileStatus::Ok);
        const EntryId title = find_iptc(projected, 5U);
        ASSERT_NE(title, kInvalidEntryId);
        EXPECT_EQ(projected.entry(title).origin.block, block);
        EntryId marker = kInvalidEntryId;
        for (EntryId id = 0U; id < projected.entries().size(); ++id) {
            const Entry& entry = projected.entry(id);
            if (entry.key.kind == MetaKeyKind::IptcDataset
                && entry.key.data.iptc_dataset.record == 1U
                && entry.key.data.iptc_dataset.dataset == 90U
                && !any(entry.flags, EntryFlags::Deleted))
                marker = id;
        }
        ASSERT_NE(marker, kInvalidEntryId);
        EXPECT_EQ(projected.entry(marker).origin.block, block);
        const MetadataReconcileResult second
            = reconcile_descriptive_metadata(projected, options, &projected);
        EXPECT_EQ(second.status, MetadataReconcileStatus::Ok);
        EXPECT_EQ(second.entries_added + second.entries_updated
                      + second.entries_removed,
                  0U);
        EXPECT_EQ(find_iptc(projected, 5U), title);
        EXPECT_EQ(projected.entry(marker).origin.block, block);
    }

    TEST(MetadataReconcile, FinalValidationFailureRollsBackExactOutputStore)
    {
        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";
        MetaStore source;
        const BlockId source_block = source.add_block(BlockInfo {});
        ASSERT_NE(add_xmp_text(&source, source_block, kDc,
                               "title[@xml:lang=x-default]", "will stage"),
                  kInvalidEntryId);
        ASSERT_NE(add_xmp_text(&source, source_block,
                               "https://example.test/custom/", "Bad[",
                               "invalid custom path"),
                  kInvalidEntryId);
        source.finalize();

        MetaStore output;
        const BlockId output_block = output.add_block(BlockInfo {});
        const EntryId sentinel     = add_xmp_text(&output, output_block,
                                                  "https://example.test/custom/",
                                                  "Note", "exact output");
        ASSERT_NE(sentinel, kInvalidEntryId);
        output.finalize();
        const uint32_t old_entry_count = static_cast<uint32_t>(
            output.entries().size());

        const MetadataReconcileResult result = reconcile_descriptive_metadata(
            source, MetadataReconcileOptions {}, &output);
        EXPECT_EQ(result.status,
                  MetadataReconcileStatus::UnsupportedSourceShape);
        EXPECT_EQ(result.failed_stage, MetadataReconcileStage::Publish);
        EXPECT_EQ(result.entries_added, 0U);
        EXPECT_EQ(result.entries_updated, 0U);
        EXPECT_EQ(result.entries_removed, 0U);
        ASSERT_EQ(output.entries().size(), old_entry_count);
        ASSERT_LT(sentinel, output.entries().size());
        EXPECT_EQ(entry_text(output, output.entry(sentinel)), "exact output");
        EXPECT_EQ(find_iptc(output, 5U), kInvalidEntryId);
    }

    TEST(MetadataReconcile, UnrelatedInvalidWireHintDoesNotBlockProjection)
    {
        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";
        MetaStore source;
        const BlockId block = source.add_block(BlockInfo {});
        ASSERT_NE(add_xmp_text(&source, block, kDc,
                               "title[@xml:lang=x-default]", "kept title"),
                  kInvalidEntryId);

        Entry unrelated;
        unrelated.key   = make_exif_tag_key(source.arena(), "ifd0", 0x010fU);
        unrelated.value = make_text(source.arena(), "opaque make",
                                    TextEncoding::Utf8);
        unrelated.origin.block      = block;
        unrelated.origin.wire_type  = { WireFamily::Tiff, 2U };
        unrelated.origin.wire_count = static_cast<uint32_t>(
            unrelated.value.count + 1U);
        const EntryId unrelated_id = source.add_entry(unrelated);
        ASSERT_NE(unrelated_id, kInvalidEntryId);
        source.finalize();

        MetaStore output;
        const MetadataReconcileResult result = reconcile_descriptive_metadata(
            source, MetadataReconcileOptions {}, &output);
        ASSERT_EQ(result.status, MetadataReconcileStatus::Ok);
        const EntryId title = find_xmp(output, kDc,
                                       "title[@xml:lang=x-default]");
        ASSERT_NE(title, kInvalidEntryId);
        EXPECT_EQ(entry_text(output, output.entry(title)), "kept title");
        const auto make_ids = output.find_all(
            make_exif_tag_key_view("ifd0", 0x010fU));
        ASSERT_EQ(make_ids.size(), 1U);
        EXPECT_EQ(entry_text(output, output.entry(make_ids.front())),
                  "opaque make");
    }

    TEST(MetadataReconcile, UnrelatedInvalidRationalDoesNotBlockProjection)
    {
        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";
        MetaStore source;
        const BlockId block = source.add_block(BlockInfo {});
        ASSERT_NE(add_xmp_text(&source, block, kDc,
                               "title[@xml:lang=x-default]", "kept title"),
                  kInvalidEntryId);

        Entry unrelated;
        unrelated.key   = make_exif_tag_key(source.arena(), "exififd", 0x829aU);
        unrelated.value = make_urational(1U, 0U);
        unrelated.origin.block      = block;
        unrelated.origin.wire_type  = { WireFamily::Tiff, 5U };
        unrelated.origin.wire_count = 1U;
        const EntryId unrelated_id  = source.add_entry(unrelated);
        ASSERT_NE(unrelated_id, kInvalidEntryId);
        source.finalize();

        MetaStore output;
        const MetadataReconcileResult result = reconcile_descriptive_metadata(
            source, MetadataReconcileOptions {}, &output);
        ASSERT_EQ(result.status, MetadataReconcileStatus::Ok);
        EXPECT_NE(find_iptc(output, 5U), kInvalidEntryId);
        const auto rational_ids = output.find_all(
            make_exif_tag_key_view("exififd", 0x829aU));
        ASSERT_EQ(rational_ids.size(), 1U);
        const Entry& retained = output.entry(rational_ids.front());
        ASSERT_EQ(retained.value.kind, MetaValueKind::Scalar);
        ASSERT_EQ(retained.value.elem_type, MetaElementType::URational);
        EXPECT_EQ(retained.value.data.ur.numer, 1U);
        EXPECT_EQ(retained.value.data.ur.denom, 0U);
    }

    TEST(MetadataReconcile, SelectedInvalidRationalStillBlocksProjection)
    {
        MetaStore source;
        const BlockId block = source.add_block(BlockInfo {});
        Entry selected;
        selected.key              = make_xmp_property_key(source.arena(),
                                                          "http://purl.org/dc/elements/1.1/",
                                                          "title[@xml:lang=x-default]");
        selected.value            = make_urational(1U, 0U);
        selected.origin.block     = block;
        const EntryId selected_id = source.add_entry(selected);
        ASSERT_NE(selected_id, kInvalidEntryId);
        source.finalize();

        MetaStore output;
        const BlockId output_block = output.add_block(BlockInfo {});
        const EntryId sentinel     = add_xmp_text(&output, output_block,
                                                  "https://example.test/custom/",
                                                  "Note", "unchanged");
        ASSERT_NE(sentinel, kInvalidEntryId);
        output.finalize();
        const size_t original_entries = output.entries().size();

        const MetadataReconcileResult result = reconcile_descriptive_metadata(
            source, MetadataReconcileOptions {}, &output);
        EXPECT_EQ(result.status, MetadataReconcileStatus::InvalidSourceValue);
        EXPECT_EQ(result.failed_field, MetadataReconcileField::Title);
        EXPECT_EQ(result.failed_family, MetadataReconcileFamily::Xmp);
        ASSERT_EQ(output.entries().size(), original_entries);
        ASSERT_LT(sentinel, output.entries().size());
        EXPECT_EQ(entry_text(output, output.entry(sentinel)), "unchanged");
    }

    TEST(MetadataReconcile, UnrelatedRationalDoesNotMaskOtherStoreError)
    {
        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";
        MetaStore source;
        const BlockId block = source.add_block(BlockInfo {});
        ASSERT_NE(add_xmp_text(&source, block, kDc,
                               "title[@xml:lang=x-default]", "kept title"),
                  kInvalidEntryId);

        Entry unrelated_rational;
        unrelated_rational.key   = make_exif_tag_key(source.arena(), "exififd",
                                                     0x829aU);
        unrelated_rational.value = make_urational(1U, 0U);
        unrelated_rational.origin.block      = block;
        unrelated_rational.origin.wire_type  = { WireFamily::Tiff, 5U };
        unrelated_rational.origin.wire_count = 1U;
        ASSERT_NE(source.add_entry(unrelated_rational), kInvalidEntryId);

        Entry malformed_unrelated_xmp;
        malformed_unrelated_xmp.key
            = make_xmp_property_key(source.arena(),
                                    "https://example.test/custom/", "Bad[");
        malformed_unrelated_xmp.value = make_text(source.arena(), "opaque",
                                                  TextEncoding::Utf8);
        malformed_unrelated_xmp.origin.block = block;
        ASSERT_NE(source.add_entry(malformed_unrelated_xmp), kInvalidEntryId);
        source.finalize();

        MetaStore output;
        const BlockId output_block = output.add_block(BlockInfo {});
        const EntryId sentinel     = add_xmp_text(&output, output_block,
                                                  "https://example.test/custom/",
                                                  "Note", "unchanged");
        ASSERT_NE(sentinel, kInvalidEntryId);
        output.finalize();
        const size_t original_entries = output.entries().size();

        const MetadataReconcileResult result = reconcile_descriptive_metadata(
            source, MetadataReconcileOptions {}, &output);
        EXPECT_EQ(result.status,
                  MetadataReconcileStatus::UnsupportedSourceShape);
        EXPECT_EQ(result.validation_issue,
                  MetadataValidationIssueCode::InvalidXmpPropertyPath);
        EXPECT_EQ(result.failed_family, MetadataReconcileFamily::Xmp);
        EXPECT_EQ(result.failed_stage, MetadataReconcileStage::Publish);
        ASSERT_EQ(output.entries().size(), original_entries);
        ASSERT_LT(sentinel, output.entries().size());
        EXPECT_EQ(entry_text(output, output.entry(sentinel)), "unchanged");
    }

    TEST(MetadataReconcile, IssueLimitStillRejectsUnrelatedRationalErrors)
    {
        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";
        MetaStore source;
        const BlockId block = source.add_block(BlockInfo {});
        ASSERT_NE(add_xmp_text(&source, block, kDc,
                               "title[@xml:lang=x-default]", "kept title"),
                  kInvalidEntryId);

        Entry unrelated_rational;
        unrelated_rational.key   = make_exif_tag_key(source.arena(), "exififd",
                                                     0x829aU);
        unrelated_rational.value = make_urational(1U, 0U);
        unrelated_rational.origin.block      = block;
        unrelated_rational.origin.wire_type  = { WireFamily::Tiff, 5U };
        unrelated_rational.origin.wire_count = 1U;
        ASSERT_NE(source.add_entry(unrelated_rational), kInvalidEntryId);

        Entry malformed_unrelated_xmp;
        malformed_unrelated_xmp.key
            = make_xmp_property_key(source.arena(),
                                    "https://example.test/custom/", "Bad[");
        malformed_unrelated_xmp.value = make_text(source.arena(), "opaque",
                                                  TextEncoding::Utf8);
        malformed_unrelated_xmp.origin.block = block;
        ASSERT_NE(source.add_entry(malformed_unrelated_xmp), kInvalidEntryId);
        source.finalize();

        MetaStore output;
        const BlockId output_block = output.add_block(BlockInfo {});
        const EntryId sentinel     = add_xmp_text(&output, output_block,
                                                  "https://example.test/custom/",
                                                  "Note", "unchanged");
        ASSERT_NE(sentinel, kInvalidEntryId);
        output.finalize();
        const size_t original_entries = output.entries().size();

        MetadataReconcileOptions options;
        options.validation.max_issues = 1U;
        const MetadataReconcileResult result
            = reconcile_descriptive_metadata(source, options, &output);
        EXPECT_EQ(result.status, MetadataReconcileStatus::SourceLimitExceeded);
        EXPECT_EQ(result.failed_stage, MetadataReconcileStage::Publish);
        ASSERT_EQ(output.entries().size(), original_entries);
        ASSERT_LT(sentinel, output.entries().size());
        EXPECT_EQ(entry_text(output, output.entry(sentinel)), "unchanged");
    }

    TEST(MetadataReconcile, SelectedExifWireHintsFollowCallerPolicy)
    {
        MetaStore source;
        const BlockId block = source.add_block(BlockInfo {});
        Entry description_entry;
        description_entry.key   = make_exif_tag_key(source.arena(), "ifd0",
                                                    0x010eU);
        description_entry.value = make_text(source.arena(), "selected caption",
                                            TextEncoding::Ascii);
        description_entry.origin.block      = block;
        description_entry.origin.wire_type  = { WireFamily::Tiff, 2U };
        description_entry.origin.wire_count = description_entry.value.count;
        const EntryId description = source.add_entry(description_entry);
        ASSERT_NE(description, kInvalidEntryId);
        source.finalize();

        MetadataReconcileOptions strict;
        strict.enable_exif_bridge = true;
        strict.participate_iptc   = false;
        strict.title              = false;
        strict.creators           = false;
        strict.keywords           = false;
        strict.copyright          = false;

        MetaStore output;
        const BlockId output_block = output.add_block(BlockInfo {});
        const EntryId sentinel     = add_xmp_text(&output, output_block,
                                                  "https://example.test/custom/",
                                                  "Note", "preserved output");
        ASSERT_NE(sentinel, kInvalidEntryId);
        output.finalize();
        const size_t old_entry_count = output.entries().size();

        const MetadataReconcileResult rejected
            = reconcile_descriptive_metadata(source, strict, &output);
        EXPECT_EQ(rejected.status, MetadataReconcileStatus::InvalidSourceValue);
        EXPECT_EQ(rejected.validation_issue,
                  MetadataValidationIssueCode::InvalidWireCount);
        EXPECT_EQ(rejected.failed_field, MetadataReconcileField::Description);
        EXPECT_EQ(rejected.failed_family, MetadataReconcileFamily::Exif);
        EXPECT_EQ(rejected.failed_stage, MetadataReconcileStage::Preflight);
        EXPECT_EQ(rejected.entries_added, 0U);
        ASSERT_EQ(output.entries().size(), old_entry_count);
        ASSERT_LT(sentinel, output.entries().size());
        EXPECT_EQ(entry_text(output, output.entry(sentinel)),
                  "preserved output");

        MetadataReconcileOptions wire_only   = strict;
        wire_only.validation.validate_schema = false;
        const MetadataReconcileResult wire_rejected
            = reconcile_descriptive_metadata(source, wire_only, &output);
        EXPECT_EQ(wire_rejected.status,
                  MetadataReconcileStatus::InvalidSourceValue);
        EXPECT_EQ(wire_rejected.validation_issue,
                  MetadataValidationIssueCode::InvalidWireCount);
        ASSERT_EQ(output.entries().size(), old_entry_count);
        EXPECT_EQ(entry_text(output, output.entry(sentinel)),
                  "preserved output");

        MetadataReconcileOptions relaxed       = strict;
        relaxed.validation.validate_wire_hints = false;
        MetaStore relaxed_output;
        const MetadataReconcileResult accepted
            = reconcile_descriptive_metadata(source, relaxed, &relaxed_output);
        ASSERT_EQ(accepted.status, MetadataReconcileStatus::Ok);
        const EntryId projected = find_xmp(relaxed_output,
                                           "http://ns.adobe.com/tiff/1.0/",
                                           "ImageDescription");
        ASSERT_NE(projected, kInvalidEntryId);
        EXPECT_EQ(entry_text(relaxed_output, relaxed_output.entry(projected)),
                  "selected caption");
    }

    TEST(MetadataReconcile, StageEntryLimitFailurePreservesOutput)
    {
        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";
        MetaStore source;
        const BlockId source_block = source.add_block(BlockInfo {});
        ASSERT_NE(add_xmp_text(&source, source_block, kDc,
                               "title[@xml:lang=x-default]", "bounded title"),
                  kInvalidEntryId);
        source.finalize();

        MetaStore output;
        const BlockId output_block = output.add_block(BlockInfo {});
        const EntryId sentinel     = add_xmp_text(&output, output_block,
                                                  "https://example.test/custom/",
                                                  "Note", "unchanged");
        ASSERT_NE(sentinel, kInvalidEntryId);
        output.finalize();
        const size_t old_entry_count = output.entries().size();

        MetadataReconcileOptions options;
        options.validation.max_entries = 1U;
        const MetadataReconcileResult result
            = reconcile_descriptive_metadata(source, options, &output);
        EXPECT_EQ(result.status, MetadataReconcileStatus::SourceLimitExceeded);
        EXPECT_EQ(result.failed_stage, MetadataReconcileStage::Preflight);
        EXPECT_EQ(result.entries_added, 0U);
        ASSERT_EQ(output.entries().size(), old_entry_count);
        ASSERT_LT(sentinel, output.entries().size());
        EXPECT_EQ(entry_text(output, output.entry(sentinel)), "unchanged");
    }

    TEST(MetadataReconcile, TitleAndKeywordsHaveNoExifProjection)
    {
        static constexpr std::string_view kDc
            = "http://purl.org/dc/elements/1.1/";
        MetaStore source;
        const BlockId block   = source.add_block(BlockInfo {});
        const EntryId title   = add_xmp_text(&source, block, kDc,
                                             "title[@xml:lang=x-default]",
                                             "Title");
        const EntryId keyword = add_xmp_text(&source, block, kDc, "subject[1]",
                                             "keyword");
        ASSERT_NE(title, kInvalidEntryId);
        ASSERT_NE(keyword, kInvalidEntryId);
        source.finalize();
        MetadataReconcileOptions options;
        options.enable_exif_bridge = true;
        options.participate_iptc   = false;
        options.description        = false;
        options.creators           = false;
        options.copyright          = false;
        MetaStore output;
        const MetadataReconcileResult result
            = reconcile_descriptive_metadata(source, options, &output);
        ASSERT_EQ(result.status, MetadataReconcileStatus::Ok);
        for (const Entry& entry : output.entries())
            EXPECT_NE(entry.key.kind, MetaKeyKind::ExifTag);
        EXPECT_EQ(find_xmp(output, kDc, "title[@xml:lang=x-default]"), title);
        EXPECT_EQ(find_xmp(output, kDc, "subject[1]"), keyword);
    }

    static constexpr std::string_view kCreationXmpNs
        = "http://ns.adobe.com/xap/1.0/";

    static void expect_creation_text(const MetaStore& store,
                                     const MetaKeyView& key,
                                     std::string_view expected)
    {
        const std::span<const EntryId> ids = store.find_all(key);
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(entry_text(store, store.entry(ids.front())), expected);
    }

    TEST(CreationTimestampReconcile, ExifAuthorityPreservesOffsetAndFraction)
    {
        MetaStore source;
        const BlockId block = source.add_block(BlockInfo {});
        const EntryId date
            = add_exif_text(&source, block, 0x9004U, "2024:02:29 03:04:05", 2U,
                            TextEncoding::Ascii, EntryFlags::None, "exififd");
        add_exif_text(&source, block, 0x9012U, "-00:00", 2U,
                      TextEncoding::Ascii, EntryFlags::None, "exififd");
        add_exif_text(&source, block, 0x9292U, "0100", 2U, TextEncoding::Ascii,
                      EntryFlags::None, "exififd");
        const EntryId unrelated = add_xmp_text(&source, block, kCreationXmpNs,
                                               "ModifyDate", "unrelated");
        source.finalize();

        MetadataCreationTimestampReconcileOptions options;
        EXPECT_EQ(reconcile_creation_timestamp(source, options, &source).status,
                  MetadataReconcileStatus::UnsupportedPrecision);
        EXPECT_EQ(source.entries().size(), 4U);
        options.participate_iptc = false;
        const MetadataReconcileResult result
            = reconcile_creation_timestamp(source, options, &source);
        ASSERT_EQ(result.status, MetadataReconcileStatus::Ok);
        EXPECT_EQ(result.groups_reconciled, 1U);
        const MetaKeyView xmp = make_xmp_property_key_view(kCreationXmpNs,
                                                           "CreateDate");
        expect_creation_text(source, xmp, "2024-02-29T03:04:05.0100-00:00");
        EXPECT_TRUE(any(source.entry(date).flags, EntryFlags::Dirty));
        EXPECT_EQ(entry_text(source, source.entry(unrelated)), "unrelated");

        const MetadataReconcileResult repeated
            = reconcile_creation_timestamp(source, options, &source);
        ASSERT_EQ(repeated.status, MetadataReconcileStatus::Ok);
        EXPECT_EQ(repeated.entries_added + repeated.entries_updated
                      + repeated.entries_removed,
                  0U);
    }

    TEST(CreationTimestampReconcile,
         PriorityResolvesConflictAndKeepsFamilyBlock)
    {
        MetaStore source;
        const BlockId xmp_block    = source.add_block(BlockInfo {});
        const BlockId native_block = source.add_block(BlockInfo {});
        add_xmp_text(&source, xmp_block, kCreationXmpNs, "CreateDate",
                     "2024-02-29T03:04:05Z");
        const EntryId date = add_exif_text(&source, native_block, 0x9004U,
                                           "2020:02:29 03:04:05", 2U,
                                           TextEncoding::Ascii,
                                           EntryFlags::None, "exififd");
        source.finalize();

        MetaStore output = source;
        MetadataCreationTimestampReconcileOptions options;
        const MetadataReconcileResult conflict
            = reconcile_creation_timestamp(source, options, &output);
        EXPECT_EQ(conflict.status, MetadataReconcileStatus::Conflict);
        EXPECT_EQ(conflict.entries_added + conflict.entries_updated
                      + conflict.entries_removed,
                  0U);
        EXPECT_EQ(entry_text(output, output.entry(date)),
                  "2020:02:29 03:04:05");

        options.conflict_policy
            = MetadataReconcileConflictPolicy::PreferSourceOrder;
        options.max_operations = 1U;
        EXPECT_EQ(reconcile_creation_timestamp(source, options, &output).status,
                  MetadataReconcileStatus::OperationLimitExceeded);
        EXPECT_EQ(entry_text(output, output.entry(date)),
                  "2020:02:29 03:04:05");

        options.max_operations = kMetadataReconcileMaxOperations;
        ASSERT_EQ(reconcile_creation_timestamp(source, options, &output).status,
                  MetadataReconcileStatus::Ok);
        const MetaKeyView offset = make_exif_tag_key_view("exififd", 0x9012U);
        expect_creation_text(output, offset, "+00:00");
        expect_creation_text(output, make_iptc_dataset_key_view(2U, 63U),
                             "030405+0000");
        const std::span<const EntryId> offsets = output.find_all(offset);
        ASSERT_EQ(offsets.size(), 1U);
        EXPECT_EQ(output.entry(offsets.front()).origin.block, native_block);

        options.conflict_policy
            = MetadataReconcileConflictPolicy::FailOnConflict;
        EXPECT_EQ(reconcile_creation_timestamp(output, options, &output).status,
                  MetadataReconcileStatus::Ok);
    }

    TEST(CreationTimestampReconcile, PartialDigitalDateCanExcludeExif)
    {
        MetaStore source;
        const BlockId block = source.add_block(BlockInfo {});
        add_iptc_text(&source, block, 62U, "20240200");
        source.finalize();
        MetadataCreationTimestampReconcileOptions options;
        MetaStore output;
        EXPECT_EQ(reconcile_creation_timestamp(source, options, &output).status,
                  MetadataReconcileStatus::UnsupportedPrecision);
        options.participate_exif = false;
        ASSERT_EQ(reconcile_creation_timestamp(source, options, &output).status,
                  MetadataReconcileStatus::Ok);
        expect_creation_text(output,
                             make_xmp_property_key_view(kCreationXmpNs,
                                                        "CreateDate"),
                             "2024-02");
        EXPECT_TRUE(
            output.find_all(make_exif_tag_key_view("exififd", 0x9004U)).empty());
    }

    TEST(CreationTimestampReconcile, ExplicitDeletionOwnsNativeCompanions)
    {
        MetaStore source;
        const BlockId block = source.add_block(BlockInfo {});
        add_xmp_text(&source, block, kCreationXmpNs, "CreateDate", "",
                     EntryFlags::Dirty | EntryFlags::Deleted);
        const EntryId iptc_date = add_iptc_text(&source, block, 62U,
                                                "20240229");
        const EntryId iptc_time = add_iptc_text(&source, block, 63U, "030405");
        source.finalize();
        MetadataCreationTimestampReconcileOptions options;
        MetaStore output;
        ASSERT_EQ(reconcile_creation_timestamp(source, options, &output).status,
                  MetadataReconcileStatus::Ok);
        EXPECT_FALSE(any(output.entry(iptc_date).flags, EntryFlags::Deleted));
        options.deletion_policy
            = MetadataReconcileDeletionPolicy::PropagateDirty;
        options.conflict_policy
            = MetadataReconcileConflictPolicy::PreferSourceOrder;
        ASSERT_EQ(reconcile_creation_timestamp(source, options, &output).status,
                  MetadataReconcileStatus::Ok);
        EXPECT_TRUE(any(output.entry(iptc_date).flags, EntryFlags::Deleted));
        EXPECT_TRUE(any(output.entry(iptc_time).flags, EntryFlags::Deleted));
        for (uint16_t tag :
             { uint16_t(0x9004), uint16_t(0x9012), uint16_t(0x9292) }) {
            bool intent = false;
            for (const Entry& entry : output.entries()) {
                if (entry.key.kind == MetaKeyKind::ExifTag
                    && entry.key.data.exif_tag.tag == tag
                    && any(entry.flags, EntryFlags::Deleted)
                    && any(entry.flags, EntryFlags::Dirty))
                    intent = true;
            }
            EXPECT_TRUE(intent) << tag;
        }
    }

    TEST(CreationTimestampReconcile,
         OffsetPresenceAndFractionPrecisionRemainSignificant)
    {
        MetadataCreationTimestampReconcileOptions options;
        options.participate_iptc = false;

        MetaStore absent_offset;
        const BlockId absent_xmp_block  = absent_offset.add_block(BlockInfo {});
        const BlockId absent_exif_block = absent_offset.add_block(BlockInfo {});
        add_xmp_text(&absent_offset, absent_xmp_block, kCreationXmpNs,
                     "CreateDate", "2024-02-29T03:04:05Z");
        add_exif_text(&absent_offset, absent_exif_block, 0x9004U,
                      "2024:02:29 03:04:05", 2U, TextEncoding::Ascii,
                      EntryFlags::None, "exififd");
        absent_offset.finalize();
        MetaStore output = absent_offset;
        EXPECT_EQ(reconcile_creation_timestamp(absent_offset, options, &output)
                      .status,
                  MetadataReconcileStatus::Conflict);
        EXPECT_EQ(output.entries().size(), absent_offset.entries().size());

        MetaStore zero_offset;
        const BlockId zero_xmp_block  = zero_offset.add_block(BlockInfo {});
        const BlockId zero_exif_block = zero_offset.add_block(BlockInfo {});
        add_xmp_text(&zero_offset, zero_xmp_block, kCreationXmpNs, "CreateDate",
                     "2024-02-29T03:04:05Z");
        add_exif_text(&zero_offset, zero_exif_block, 0x9004U,
                      "2024:02:29 03:04:05", 2U, TextEncoding::Ascii,
                      EntryFlags::None, "exififd");
        add_exif_text(&zero_offset, zero_exif_block, 0x9012U, "+00:00", 2U,
                      TextEncoding::Ascii, EntryFlags::None, "exififd");
        zero_offset.finalize();
        ASSERT_EQ(
            reconcile_creation_timestamp(zero_offset, options, &output).status,
            MetadataReconcileStatus::Ok);

        MetaStore negative_zero;
        const BlockId negative_xmp_block = negative_zero.add_block(
            BlockInfo {});
        const BlockId negative_exif_block = negative_zero.add_block(
            BlockInfo {});
        add_xmp_text(&negative_zero, negative_xmp_block, kCreationXmpNs,
                     "CreateDate", "2024-02-29T03:04:05Z");
        add_exif_text(&negative_zero, negative_exif_block, 0x9004U,
                      "2024:02:29 03:04:05", 2U, TextEncoding::Ascii,
                      EntryFlags::None, "exififd");
        add_exif_text(&negative_zero, negative_exif_block, 0x9012U, "-00:00",
                      2U, TextEncoding::Ascii, EntryFlags::None, "exififd");
        negative_zero.finalize();
        EXPECT_EQ(reconcile_creation_timestamp(negative_zero, options, &output)
                      .status,
                  MetadataReconcileStatus::Conflict);

        MetaStore fraction_precision;
        const BlockId fraction_xmp_block = fraction_precision.add_block(
            BlockInfo {});
        const BlockId fraction_exif_block = fraction_precision.add_block(
            BlockInfo {});
        add_xmp_text(&fraction_precision, fraction_xmp_block, kCreationXmpNs,
                     "CreateDate", "2024-02-29T03:04:05.010");
        add_exif_text(&fraction_precision, fraction_exif_block, 0x9004U,
                      "2024:02:29 03:04:05", 2U, TextEncoding::Ascii,
                      EntryFlags::None, "exififd");
        add_exif_text(&fraction_precision, fraction_exif_block, 0x9292U, "0100",
                      2U, TextEncoding::Ascii, EntryFlags::None, "exififd");
        fraction_precision.finalize();
        EXPECT_EQ(reconcile_creation_timestamp(fraction_precision, options,
                                               &output)
                      .status,
                  MetadataReconcileStatus::Conflict);
    }

    TEST(CreationTimestampReconcile,
         RecreatedActivePrimarySupersedesDirtyDeleteHistory)
    {
        MetaStore source;
        const BlockId block = source.add_block(BlockInfo {});
        add_xmp_text(&source, block, kCreationXmpNs, "CreateDate", "",
                     EntryFlags::Dirty | EntryFlags::Deleted);
        add_xmp_text(&source, block, kCreationXmpNs, "CreateDate",
                     "2024-02-29T03:04:05Z");
        add_exif_text(&source, block, 0x9004U, "2024:02:29 03:04:05", 2U,
                      TextEncoding::Ascii, EntryFlags::None, "exififd");
        add_exif_text(&source, block, 0x9012U, "+00:00", 2U,
                      TextEncoding::Ascii, EntryFlags::None, "exififd");
        source.finalize();

        MetadataCreationTimestampReconcileOptions options;
        options.participate_iptc = false;
        options.deletion_policy
            = MetadataReconcileDeletionPolicy::PropagateDirty;
        const MetadataReconcileResult result
            = reconcile_creation_timestamp(source, options, &source);
        ASSERT_EQ(result.status, MetadataReconcileStatus::Ok);
        const MetaKeyView key = make_xmp_property_key_view(kCreationXmpNs,
                                                           "CreateDate");
        const std::span<const EntryId> ids = source.find_all(key);
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_FALSE(any(source.entry(ids.front()).flags, EntryFlags::Deleted));
        expect_creation_text(source, key, "2024-02-29T03:04:05Z");

        const MetadataReconcileResult repeated
            = reconcile_creation_timestamp(source, options, &source);
        EXPECT_EQ(repeated.status, MetadataReconcileStatus::Ok);
        EXPECT_EQ(repeated.entries_added + repeated.entries_updated
                      + repeated.entries_removed,
                  0U);
    }

    TEST(CreationTimestampReconcile, IptcCompanionInheritsExistingPrimaryBlock)
    {
        MetaStore source;
        const BlockId xmp_block  = source.add_block(BlockInfo {});
        const BlockId iptc_block = source.add_block(BlockInfo {});
        add_xmp_text(&source, xmp_block, kCreationXmpNs, "CreateDate",
                     "2024-02-29T03:04:05Z");
        add_iptc_text(&source, iptc_block, 62U, "20240229");
        source.finalize();

        MetadataCreationTimestampReconcileOptions options;
        options.participate_exif = false;
        options.conflict_policy
            = MetadataReconcileConflictPolicy::PreferSourceOrder;
        MetaStore output;
        ASSERT_EQ(reconcile_creation_timestamp(source, options, &output).status,
                  MetadataReconcileStatus::Ok);
        const MetaKeyView time = make_iptc_dataset_key_view(2U, 63U);
        expect_creation_text(output, time, "030405+0000");
        const std::span<const EntryId> ids = output.find_all(time);
        ASSERT_EQ(ids.size(), 1U);
        EXPECT_EQ(output.entry(ids.front()).origin.block, iptc_block);
    }

    TEST(CreationTimestampReconcile,
         DuplicateAuthorityRollsBackAndOrphanCompanionsAreRepaired)
    {
        MetaStore duplicate;
        const BlockId duplicate_block = duplicate.add_block(BlockInfo {});
        add_xmp_text(&duplicate, duplicate_block, kCreationXmpNs, "CreateDate",
                     "2024-02-29T03:04:05Z");
        add_xmp_text(&duplicate, duplicate_block, kCreationXmpNs, "CreateDate",
                     "2024-02-29T03:04:05Z");
        duplicate.finalize();
        MetaStore unchanged;
        const BlockId sentinel_block = unchanged.add_block(BlockInfo {});
        add_xmp_text(&unchanged, sentinel_block, kCreationXmpNs, "ModifyDate",
                     "sentinel");
        unchanged.finalize();
        MetadataCreationTimestampReconcileOptions options;
        EXPECT_EQ(
            reconcile_creation_timestamp(duplicate, options, &unchanged).status,
            MetadataReconcileStatus::AmbiguousSource);
        EXPECT_EQ(unchanged.entries().size(), 1U);
        EXPECT_EQ(entry_text(unchanged, unchanged.entry(0U)), "sentinel");

        MetaStore repair;
        const BlockId xmp_block  = repair.add_block(BlockInfo {});
        const BlockId exif_block = repair.add_block(BlockInfo {});
        add_xmp_text(&repair, xmp_block, kCreationXmpNs, "CreateDate",
                     "2024-02-29T03:04:05.010+02:30");
        add_exif_text(&repair, exif_block, 0x9012U, "-07:00", 2U,
                      TextEncoding::Ascii, EntryFlags::None, "exififd");
        add_exif_text(&repair, exif_block, 0x9292U, "9", 2U,
                      TextEncoding::Ascii, EntryFlags::None, "exififd");
        repair.finalize();
        options.participate_iptc = false;
        MetaStore repaired;
        ASSERT_EQ(
            reconcile_creation_timestamp(repair, options, &repaired).status,
            MetadataReconcileStatus::Ok);
        expect_creation_text(repaired,
                             make_exif_tag_key_view("exififd", 0x9004U),
                             "2024:02:29 03:04:05");
        expect_creation_text(repaired,
                             make_exif_tag_key_view("exififd", 0x9012U),
                             "+02:30");
        expect_creation_text(repaired,
                             make_exif_tag_key_view("exififd", 0x9292U), "010");
        for (const uint16_t tag :
             { uint16_t(0x9004), uint16_t(0x9012), uint16_t(0x9292) }) {
            const std::span<const EntryId> ids = repaired.find_all(
                make_exif_tag_key_view("exififd", tag));
            ASSERT_EQ(ids.size(), 1U);
            EXPECT_EQ(repaired.entry(ids.front()).origin.block, exif_block);
            EXPECT_TRUE(
                any(repaired.entry(ids.front()).flags, EntryFlags::Dirty));
        }
    }

    TEST(CreationTimestampReconcile,
         NativeComponentsFromDifferentBlocksAreRejectedTransactionally)
    {
        MetaStore source;
        const BlockId date_block   = source.add_block(BlockInfo {});
        const BlockId offset_block = source.add_block(BlockInfo {});
        add_exif_text(&source, date_block, 0x9004U, "2024:02:29 03:04:05", 2U,
                      TextEncoding::Ascii, EntryFlags::None, "exififd");
        add_exif_text(&source, offset_block, 0x9012U, "+09:30", 2U,
                      TextEncoding::Ascii, EntryFlags::None, "exififd");
        source.finalize();

        MetaStore output;
        const BlockId output_block = output.add_block(BlockInfo {});
        add_xmp_text(&output, output_block, kCreationXmpNs, "ModifyDate",
                     "sentinel");
        output.finalize();
        MetadataCreationTimestampReconcileOptions options;
        const MetadataReconcileResult result
            = reconcile_creation_timestamp(source, options, &output);
        EXPECT_EQ(result.status,
                  MetadataReconcileStatus::UnsupportedSourceShape);
        EXPECT_EQ(result.failed_family, MetadataReconcileFamily::Exif);
        ASSERT_EQ(output.entries().size(), 1U);
        EXPECT_EQ(entry_text(output, output.entry(0U)), "sentinel");
    }

}  // namespace
}  // namespace openmeta
