// SPDX-License-Identifier: Apache-2.0

#include "metadata_container_test_fixture.h"
#include "../src/openmeta/crt_file_compat.h"

#include "openmeta/meta_flags.h"
#include "openmeta/meta_key.h"
#include "openmeta/meta_store.h"
#include "openmeta/meta_value.h"
#include "openmeta/metadata_authoring.h"
#include "openmeta/metadata_editing.h"
#include "openmeta/metadata_transfer.h"
#include "openmeta/metadata_xmp_editing.h"
#include "openmeta/xmp_decode.h"
#include "openmeta/xmp_structure.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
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

namespace openmeta {
namespace {

    static constexpr std::string_view kSchema
        = "urn:openmeta:test:xmp-provider:1";
    static constexpr std::string_view kOtherSchema
        = "urn:openmeta:test:xmp-provider:2";
    static constexpr std::string_view kDcSchema
        = "http://purl.org/dc/elements/1.1/";

    class TestDirectory final {
    public:
        TestDirectory() noexcept
        {
            std::error_code error;
            const std::filesystem::path base
                = std::filesystem::temp_directory_path(error);
            if (error)
                return;
            const uint64_t tick = static_cast<uint64_t>(
                std::chrono::steady_clock::now().time_since_epoch().count());
            for (uint32_t attempt = 0U; attempt < 128U; ++attempt) {
                const std::string name = "openmeta-xmp-provider-"
                                         + std::to_string(tick) + "-"
                                         + std::to_string(attempt);
                const std::filesystem::path candidate = base / name;
                error.clear();
                if (std::filesystem::create_directory(candidate, error)) {
                    path_ = candidate;
                    return;
                }
            }
        }

        ~TestDirectory()
        {
            if (path_.empty())
                return;
            std::error_code error;
            std::filesystem::remove_all(path_, error);
        }

        bool valid() const noexcept { return !path_.empty(); }
        std::filesystem::path file(std::string_view name) const
        {
            return path_ / std::string(name);
        }

    private:
        std::filesystem::path path_;
    };

    static std::string make_packet(std::string_view properties)
    {
        std::string packet;
        packet.reserve(properties.size() + 400U);
        packet.append("<?xpacket begin=\"\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>");
        packet.append("<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">");
        packet.append(
            "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">");
        packet.append("<rdf:Description rdf:about=\"\" xmlns:a=\"");
        packet.append(kSchema);
        packet.append("\" xmlns:b=\"");
        packet.append(kOtherSchema);
        packet.append("\" xmlns:dc=\"");
        packet.append(kDcSchema);
        packet.append("\">");
        packet.append(properties);
        packet.append("</rdf:Description></rdf:RDF></x:xmpmeta>");
        packet.append("<?xpacket end=\"w\"?>");
        return packet;
    }

    static void append_ascii(std::vector<std::byte>* output,
                             std::string_view text)
    {
        for (const char value : text) {
            output->push_back(
                static_cast<std::byte>(static_cast<uint8_t>(value)));
        }
    }

    static void append_png_xmp(std::vector<std::byte>* png,
                               std::string_view packet)
    {
        std::vector<std::byte> itxt;
        append_ascii(&itxt, "XML:com.adobe.xmp");
        for (uint32_t i = 0U; i < 5U; ++i)
            itxt.push_back(std::byte { 0U });
        append_ascii(&itxt, packet);

        std::vector<std::byte> chunk;
        container_test::append_png_chunk(&chunk, fourcc('i', 'T', 'X', 't'),
                                         itxt);
        ASSERT_GE(png->size(), 12U);
        png->insert(png->end() - 12, chunk.begin(), chunk.end());
    }

    static std::vector<std::byte> make_png_with_xmp(std::string_view packet)
    {
        auto png = container_test::make_png_fixture();
        append_png_xmp(&png, packet);
        return png;
    }

    static bool write_bytes_file(const std::filesystem::path& path,
                                 std::span<const std::byte> bytes)
    {
        const std::string path_text = path.string();
        std::FILE* file = ::openmeta::detail::open_binary_file(
            path_text.c_str(), "wb");
        if (!file) {
            return false;
        }
        const size_t written   = std::fwrite(bytes.data(), 1U, bytes.size(),
                                             file);
        const int close_status = std::fclose(file);
        return written == bytes.size() && close_status == 0;
    }

    static bool write_text_file(const std::filesystem::path& path,
                                std::string_view text)
    {
        const std::span<const std::byte> bytes(
            reinterpret_cast<const std::byte*>(text.data()), text.size());
        return write_bytes_file(path, bytes);
    }

    static PrepareTransferFileOptions
    file_options(const std::filesystem::path& base_path,
                 XmpExistingSidecarPrecedence precedence)
    {
        PrepareTransferFileOptions options;
        options.prepare.target_format        = TransferTargetFormat::Jpeg;
        options.prepare.include_exif_app1    = false;
        options.prepare.include_icc_app2     = false;
        options.prepare.include_iptc_app13   = false;
        options.prepare.xmp_project_exif     = false;
        options.prepare.xmp_project_iptc     = false;
        options.prepare.xmp_include_existing = true;
        options.prepare.xmp_existing_namespace_policy
            = XmpExistingNamespacePolicy::PreserveCustom;
        options.xmp_existing_sidecar_mode
            = XmpExistingSidecarMode::MergeIfPresent;
        options.xmp_existing_sidecar_precedence = precedence;
        options.xmp_existing_sidecar_base_path  = base_path.string();
        options.preserve_custom_xmp_structures  = true;
        return options;
    }

    static bool decode_bundle_xmp(const PreparedTransferBundle& bundle,
                                  MetaStore* output)
    {
        if (!output)
            return false;
        for (const PreparedTransferBlock& block : bundle.blocks) {
            if (block.kind != TransferBlockKind::Xmp)
                continue;
            XmpDecodeOptions options;
            options.preserve_custom_structures = true;
            const XmpDecodeResult decoded      = decode_xmp_packet(
                std::span<const std::byte>(block.payload.data(),
                                                block.payload.size()),
                *output, EntryFlags::None, options);
            if (decoded.status != XmpDecodeStatus::Ok)
                return false;
            output->finalize();
            return true;
        }
        return false;
    }

    static const std::vector<std::byte>*
    find_xmp_payload(const PreparedTransferBundle& bundle) noexcept
    {
        for (const PreparedTransferBlock& block : bundle.blocks) {
            if (block.kind == TransferBlockKind::Xmp)
                return &block.payload;
        }
        return nullptr;
    }

    static bool same_xmp_payload(const PreparedTransferBundle& a,
                                 const PreparedTransferBundle& b) noexcept
    {
        const std::vector<std::byte>* payload_a = find_xmp_payload(a);
        const std::vector<std::byte>* payload_b = find_xmp_payload(b);
        return payload_a && payload_b && *payload_a == *payload_b;
    }

    static void expect_text(const MetaStore& store, std::string_view schema,
                            std::string_view path, std::string_view expected)
    {
        const std::span<const EntryId> ids = store.find_all(
            make_xmp_property_key_view(schema, path));
        ASSERT_EQ(ids.size(), 1U) << path;
        const Entry& entry = store.entry(ids.front());
        ASSERT_EQ(entry.value.kind, MetaValueKind::Text) << path;
        const std::span<const std::byte> bytes = store.arena().span(
            entry.value.data.span);
        EXPECT_EQ(std::string_view(reinterpret_cast<const char*>(bytes.data()),
                                   bytes.size()),
                  expected)
            << path;
    }

    static bool has_text_value(const MetaStore& store, MetaKeyView key,
                               std::string_view expected)
    {
        const std::span<const EntryId> ids = store.find_all(key);
        for (const EntryId id : ids) {
            const Entry& entry = store.entry(id);
            if (entry.value.kind != MetaValueKind::Text
                && (key.kind != MetaKeyKind::IptcDataset
                    || entry.value.kind != MetaValueKind::Bytes))
                continue;
            const std::span<const std::byte> bytes = store.arena().span(
                entry.value.data.span);
            const std::string_view value(reinterpret_cast<const char*>(
                                             bytes.data()),
                                         bytes.size());
            if (value == expected)
                return true;
        }
        return false;
    }

    static void expect_descriptive_native_values(const MetaStore& store,
                                                 std::string_view title,
                                                 std::string_view description,
                                                 std::string_view rights)
    {
        EXPECT_TRUE(
            has_text_value(store, make_iptc_dataset_key_view(2U, 5U), title));
        EXPECT_TRUE(has_text_value(store, make_iptc_dataset_key_view(2U, 120U),
                                   description));
        EXPECT_TRUE(has_text_value(store, make_iptc_dataset_key_view(2U, 116U),
                                   rights));
        EXPECT_TRUE(has_text_value(store,
                                   make_exif_tag_key_view("ifd0", 0x010EU),
                                   description));
        EXPECT_TRUE(has_text_value(store,
                                   make_exif_tag_key_view("ifd0", 0x8298U),
                                   rights));
    }

    static bool read_transfer_output(std::span<const std::byte> bytes,
                                     MetaStore* store)
    {
        if (!store)
            return false;
        ReadTransferSourceSnapshotOptions options;
        options.preserve_custom_xmp_structures = true;
        const ReadTransferSourceSnapshotBytesResult read
            = read_transfer_source_snapshot_bytes(bytes, options);
        if (read.status != TransferStatus::Ok)
            return false;
        *store = read.snapshot.store;
        return true;
    }

    static void expect_container(const MetaStore& store,
                                 std::string_view schema, std::string_view path,
                                 XmpContainerKind expected)
    {
        const std::span<const EntryId> ids = store.find_all(
            make_xmp_property_key_view(schema, path));
        ASSERT_EQ(ids.size(), 1U) << path;
        EXPECT_EQ(xmp_container_kind(store.entry(ids.front())), expected)
            << path;
    }

    static void expect_missing(const MetaStore& store, std::string_view schema,
                               std::string_view path)
    {
        EXPECT_TRUE(
            store.find_all(make_xmp_property_key_view(schema, path)).empty())
            << path;
    }

    static MetaStore make_clean_deleted_root(std::string_view schema,
                                             std::string_view path,
                                             XmpContainerKind kind)
    {
        MetaStore store;
        const BlockId block = store.add_block(BlockInfo {});
        const MetadataAuthoringEntry marker
            = make_xmp_container_entry(schema, path, kind);
        Entry deleted;
        deleted.key = make_xmp_property_key(store.arena(), schema, path);
        deleted.origin.block      = block;
        deleted.origin.wire_type  = marker.wire_type;
        deleted.origin.wire_count = marker.wire_count;
        deleted.flags             = EntryFlags::Deleted;
        (void)store.add_entry(deleted);
        store.finalize();
        return store;
    }

    static MetaStore make_duplicate_active_root(std::string_view schema,
                                                std::string_view path,
                                                XmpContainerKind kind)
    {
        MetaStore store;
        const BlockId block = store.add_block(BlockInfo {});
        const MetadataAuthoringEntry marker
            = make_xmp_container_entry(schema, path, kind);
        for (uint32_t order = 0U; order < 2U; ++order) {
            Entry entry;
            entry.key = make_xmp_property_key(store.arena(), schema, path);
            entry.origin.block          = block;
            entry.origin.order_in_block = order;
            entry.origin.wire_type      = marker.wire_type;
            entry.origin.wire_count     = marker.wire_count;
            (void)store.add_entry(entry);
        }
        store.finalize();
        return store;
    }

    static bool decode_packet_to_store(std::string_view packet,
                                       MetaStore* output,
                                       bool preserve_custom_structures = true)
    {
        if (!output)
            return false;
        XmpDecodeOptions options;
        options.preserve_custom_structures = preserve_custom_structures;
        const std::span<const std::byte> bytes(
            reinterpret_cast<const std::byte*>(packet.data()), packet.size());
        if (decode_xmp_packet(bytes, *output, EntryFlags::None, options).status
            != XmpDecodeStatus::Ok) {
            return false;
        }
        output->finalize();
        return true;
    }

    static bool make_dirty_standard_dc_language_snapshot(
        std::string_view tombstone_language, bool tombstone_live_language,
        TransferSourceSnapshot* snapshot)
    {
        if (!snapshot)
            return false;
        const std::string packet = make_packet(
            "<dc:title><rdf:Alt>"
            "<rdf:li xml:lang=\"en-US\">source-en</rdf:li>"
            "<rdf:li xml:lang=\"ja-JP\">source-ja</rdf:li>"
            "</rdf:Alt></dc:title>");
        MetaStore store;
        XmpDecodeOptions options;
        options.preserve_custom_structures = false;
        const std::span<const std::byte> packet_bytes(
            reinterpret_cast<const std::byte*>(packet.data()), packet.size());
        if (decode_xmp_packet(packet_bytes, store, EntryFlags::None, options)
                .status
            != XmpDecodeStatus::Ok) {
            return false;
        }

        Entry tombstone;
        bool found_template = false;
        for (const Entry& entry : store.entries()) {
            if (entry.key.kind != MetaKeyKind::XmpProperty
                || any(entry.flags, EntryFlags::Deleted)) {
                continue;
            }
            const std::span<const std::byte> schema_bytes = store.arena().span(
                entry.key.data.xmp_property.schema_ns);
            const std::span<const std::byte> path_bytes = store.arena().span(
                entry.key.data.xmp_property.property_path);
            const std::string_view schema_ns(reinterpret_cast<const char*>(
                                                 schema_bytes.data()),
                                             schema_bytes.size());
            const std::string_view path(reinterpret_cast<const char*>(
                                            path_bytes.data()),
                                        path_bytes.size());
            if (schema_ns != kDcSchema || path != "title[@xml:lang=en-US]") {
                continue;
            }
            tombstone      = entry;
            found_template = true;
            break;
        }
        if (!found_template)
            return false;

        const std::string tombstone_path
            = "title[@xml:lang=" + std::string(tombstone_language) + "]";
        tombstone.key = make_xmp_property_key(store.arena(), kDcSchema,
                                              tombstone_path);
        if (tombstone.key.kind != MetaKeyKind::XmpProperty)
            return false;
        tombstone.flags = EntryFlags::Deleted | EntryFlags::Dirty;
        if (tombstone_live_language) {
            tombstone.key = make_xmp_property_key(store.arena(), kDcSchema,
                                                  "title[@xml:lang=en-US]");
        }
        if (store.add_entry(tombstone) == kInvalidEntryId)
            return false;
        store.finalize();
        snapshot->store = std::move(store);
        return true;
    }

    static bool make_dirty_standard_dc_root_deletion_snapshot(
        TransferSourceSnapshot* snapshot)
    {
        if (!snapshot)
            return false;
        MetaStore deleted;
        Entry root_tombstone;
        root_tombstone.key   = make_xmp_property_key(deleted.arena(), kDcSchema,
                                                     "title");
        root_tombstone.flags = EntryFlags::Deleted | EntryFlags::Dirty;
        if (root_tombstone.key.kind != MetaKeyKind::XmpProperty
            || deleted.add_entry(root_tombstone) == kInvalidEntryId) {
            return false;
        }
        deleted.finalize();
        snapshot->store = std::move(deleted);
        return true;
    }

    static MetadataAuthoringEntry
    standard_dc_text_authoring(std::string_view path, std::string_view value)
    {
        MetaKeyView key;
        key.kind                            = MetaKeyKind::XmpProperty;
        key.data.xmp_property.schema_ns     = kDcSchema;
        key.data.xmp_property.property_path = path;
        return MetadataAuthoringEntry {
            key,
            make_value_view_text(value, TextEncoding::Utf8),
            WireType {},
            0U,
        };
    }

    static bool append_raw_standard_dc_text(MetaStore* store,
                                            std::string_view path,
                                            std::string_view text)
    {
        if (!store || path.empty() || text.size() > UINT32_MAX)
            return false;
        Entry entry;
        entry.key = make_xmp_property_key(store->arena(), kDcSchema, path);
        if (entry.key.kind != MetaKeyKind::XmpProperty)
            return false;
        entry.value.kind          = MetaValueKind::Text;
        entry.value.elem_type     = MetaElementType::U8;
        entry.value.text_encoding = TextEncoding::Utf8;
        entry.value.count         = static_cast<uint32_t>(text.size());
        entry.value.data.span     = store->arena().append_string(text);
        return (text.empty() || entry.value.data.span.size != 0U)
               && store->add_entry(entry) != kInvalidEntryId;
    }

    static bool
    make_standard_dc_language_snapshot(TransferSourceSnapshot* snapshot)
    {
        if (!snapshot)
            return false;
        const std::array<MetadataAuthoringEntry, 1U> entries = {
            standard_dc_text_authoring("title[@xml:lang=en-US]", "source-en"),
        };
        MetaStore store;
        if (!create_metadata_store(entries, &store).ok())
            return false;
        snapshot->store = std::move(store);
        return true;
    }

    static bool
    make_dirty_lang_alt_tombstone_snapshot(std::string_view schema,
                                           std::string_view root,
                                           TransferSourceSnapshot* snapshot)
    {
        if (!snapshot)
            return false;
        const std::string packet = make_packet(
            "<a:Caption><rdf:Alt><rdf:li xml:lang=\"en-US\">source-en</rdf:li>"
            "<rdf:li xml:lang=\"fr-FR\">source-fr</rdf:li></rdf:Alt></a:Caption>");
        MetaStore store;
        XmpDecodeOptions decode_options;
        decode_options.preserve_custom_structures = true;
        const std::span<const std::byte> packet_bytes(
            reinterpret_cast<const std::byte*>(packet.data()), packet.size());
        if (decode_xmp_packet(packet_bytes, store, EntryFlags::None,
                              decode_options)
                .status
            != XmpDecodeStatus::Ok) {
            return false;
        }

        const std::string fr_path = std::string(root) + "[@xml:lang=fr-FR]";
        Entry fr_tombstone;
        bool found_fr = false;
        for (const Entry& entry : store.entries()) {
            if (entry.key.kind != MetaKeyKind::XmpProperty)
                continue;
            const std::span<const std::byte> schema_bytes = store.arena().span(
                entry.key.data.xmp_property.schema_ns);
            const std::span<const std::byte> path_bytes = store.arena().span(
                entry.key.data.xmp_property.property_path);
            const std::string_view entry_schema(reinterpret_cast<const char*>(
                                                    schema_bytes.data()),
                                                schema_bytes.size());
            const std::string_view entry_path(reinterpret_cast<const char*>(
                                                  path_bytes.data()),
                                              path_bytes.size());
            if (entry_schema == schema && entry_path == fr_path
                && !any(entry.flags, EntryFlags::Deleted)) {
                fr_tombstone = entry;
                found_fr     = true;
                break;
            }
        }
        if (!found_fr)
            return false;
        fr_tombstone.flags = EntryFlags::Deleted | EntryFlags::Dirty;
        if (store.add_entry(fr_tombstone) == kInvalidEntryId)
            return false;

        Entry de_tombstone = fr_tombstone;
        de_tombstone.key   = make_xmp_property_key(store.arena(), schema,
                                                   std::string(root)
                                                       + "[@xml:lang=de-DE]");
        if (de_tombstone.key.kind != MetaKeyKind::XmpProperty
            || store.add_entry(de_tombstone) == kInvalidEntryId) {
            return false;
        }
        store.finalize();
        snapshot->store = std::move(store);
        return true;
    }

    static bool
    make_dirty_deleted_lang_alt_root_snapshot(std::string_view schema,
                                              std::string_view root,
                                              TransferSourceSnapshot* snapshot)
    {
        if (!snapshot)
            return false;
        const std::string packet = make_packet(
            "<a:Caption><rdf:Alt><rdf:li xml:lang=\"x-default\">source</rdf:li>"
            "</rdf:Alt></a:Caption>");
        MetaStore decoded_store;
        if (!decode_packet_to_store(packet, &decoded_store))
            return false;

        MetadataXmpEditingOperation remove;
        remove.kind          = MetadataXmpEditingOperationKind::Remove;
        remove.schema_ns     = schema;
        remove.property_path = root;
        const std::array<MetadataXmpEditingOperation, 1U> operations = {
            remove,
        };
        MetaStore deleted_store;
        if (!edit_metadata_xmp(decoded_store, operations, &deleted_store).ok())
            return false;
        snapshot->store = std::move(deleted_store);
        return true;
    }

    static bool
    make_dirty_deleted_tree_snapshot(std::string_view schema,
                                     std::string_view path,
                                     TransferSourceSnapshot* snapshot)
    {
        if (!snapshot)
            return false;
        const std::string packet = make_packet(
            "<a:DeletedTree rdf:parseType=\"Resource\"><a:Child>source-child</a:Child>"
            "<a:Nested rdf:parseType=\"Resource\"><a:Leaf>source-leaf</a:Leaf></a:Nested>"
            "</a:DeletedTree><a:KeepTree rdf:parseType=\"Resource\"><a:Name>keep-value</a:Name></a:KeepTree>");
        MetaStore decoded_store;
        if (!decode_packet_to_store(packet, &decoded_store))
            return false;

        MetadataXmpEditingOperation remove;
        remove.kind          = MetadataXmpEditingOperationKind::Remove;
        remove.schema_ns     = schema;
        remove.property_path = path;
        const std::array<MetadataXmpEditingOperation, 1U> operations = {
            remove,
        };
        MetaStore deleted_store;
        if (!edit_metadata_xmp(decoded_store, operations, &deleted_store).ok())
            return false;
        snapshot->store = std::move(deleted_store);
        return true;
    }

    static bool packet_store_shape(std::string_view packet, size_t* out_entries,
                                   uint64_t* out_arena_bytes)
    {
        if (!out_entries || !out_arena_bytes)
            return false;
        MetaStore store;
        if (!decode_packet_to_store(packet, &store))
            return false;
        *out_entries     = store.entries().size();
        *out_arena_bytes = store.arena().bytes().size();
        return true;
    }

    static bool
    make_dirty_deleted_scalar_snapshot(std::string_view schema,
                                       std::string_view path,
                                       TransferSourceSnapshot* snapshot)
    {
        if (!snapshot)
            return false;
        const std::string packet = make_packet(
            "<a:DeletedRoot>source-value</a:DeletedRoot>"
            "<a:KeepRoot>keep-value</a:KeepRoot>");
        MetaStore decoded_store;
        XmpDecodeOptions decode_options;
        decode_options.preserve_custom_structures = true;
        const std::span<const std::byte> packet_bytes(
            reinterpret_cast<const std::byte*>(packet.data()), packet.size());
        if (decode_xmp_packet(packet_bytes, decoded_store, EntryFlags::None,
                              decode_options)
                .status
            != XmpDecodeStatus::Ok) {
            return false;
        }
        decoded_store.finalize();

        MetadataTypedEditingOperation remove;
        remove.kind      = MetadataEditingOperationKind::Remove;
        remove.entry.key = make_xmp_property_key_view(schema, path);
        const std::array<MetadataTypedEditingOperation, 1U> operations = {
            remove,
        };
        MetaStore deleted_store;
        const MetadataTypedEditingResult edited
            = edit_metadata_typed(decoded_store, operations, &deleted_store);
        if (!edited.ok())
            return false;
        snapshot->store = std::move(deleted_store);
        return true;
    }

    static ExecutePreparedTransferSnapshotOptions
    snapshot_options(const std::filesystem::path& base_path,
                     XmpExistingSidecarPrecedence precedence)
    {
        ExecutePreparedTransferSnapshotOptions options;
        options.prepare.target_format        = TransferTargetFormat::Jpeg;
        options.prepare.include_exif_app1    = false;
        options.prepare.include_icc_app2     = false;
        options.prepare.include_iptc_app13   = false;
        options.prepare.xmp_project_exif     = false;
        options.prepare.xmp_project_iptc     = false;
        options.prepare.xmp_include_existing = true;
        options.prepare.xmp_existing_namespace_policy
            = XmpExistingNamespacePolicy::PreserveCustom;
        options.xmp_existing_sidecar_mode
            = XmpExistingSidecarMode::MergeIfPresent;
        options.xmp_existing_sidecar_precedence = precedence;
        options.xmp_existing_sidecar_base_path  = base_path.string();
        options.preserve_custom_xmp_structures  = true;
        return options;
    }

    TEST(XmpProviderPrecedence, RepeatedDecodedTreesShareOneProvider)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "Expat is required for XMP packet readback.";
#endif
        TestDirectory directory;
        ASSERT_TRUE(directory.valid());
        const auto path          = directory.file("two-packets.png");
        const std::string packet = make_packet(
            "<a:Record rdf:parseType=\"Resource\"><a:Name>one</a:Name></a:Record>");
        // Distinct packet bytes bypass exact-byte filtering at read time.
        std::string second = packet;
        second.insert(second.find("<a:Record"), "  ");
        auto png = make_png_with_xmp(packet);
        append_png_xmp(&png, second);
        ASSERT_TRUE(write_bytes_file(path, png));
        ASSERT_TRUE(write_text_file(directory.file("two-packets.xmp"),
                                    make_packet("<a:Other>sidecar</a:Other>")));
        const auto options
            = file_options(path, XmpExistingSidecarPrecedence::SidecarWins);
        const auto file
            = prepare_metadata_for_target_file(path.string().c_str(), options);
        ASSERT_EQ(file.prepare.status, TransferStatus::Ok)
            << file.prepare.message;
        ASSERT_EQ(file.file_status, TransferFileStatus::Ok);
        MetaStore output;
        ASSERT_TRUE(decode_bundle_xmp(file.bundle, &output));
        expect_text(output, kSchema, "Record/Name", "one");
        expect_text(output, kSchema, "Other", "sidecar");

        ReadTransferSourceSnapshotOptions read_options;
        read_options.preserve_custom_xmp_structures = true;
        const auto snapshot = read_transfer_source_snapshot_bytes(png,
                                                                  read_options);
        ASSERT_EQ(snapshot.status, TransferStatus::Ok);
        const auto replay = execute_prepared_transfer_snapshot(
            snapshot.snapshot,
            snapshot_options(path, XmpExistingSidecarPrecedence::SidecarWins));
        ASSERT_EQ(replay.prepared.prepare.status, TransferStatus::Ok)
            << replay.prepared.prepare.message;
        EXPECT_EQ(replay.prepared.bundle.generated_xmp_sidecar,
                  file.bundle.generated_xmp_sidecar);

        // Conflicting declarations in the same provider stay invalid.
        second.replace(second.find(">one<") + 1U, 3U, "two");
        png = make_png_with_xmp(packet);
        append_png_xmp(&png, second);
        ASSERT_TRUE(write_bytes_file(path, png));
        const auto conflict
            = prepare_metadata_for_target_file(path.string().c_str(), options);
        EXPECT_EQ(conflict.prepare.code, PrepareTransferCode::XmpPackFailed);
        EXPECT_TRUE(conflict.bundle.blocks.empty());
    }

    TEST(XmpProviderPrecedence,
         SidecarWinsWholeRootsAcrossAllKindsAndKeepsOtherUri)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "Expat is required for structured XMP providers.";
#endif
        TestDirectory directory;
        ASSERT_TRUE(directory.valid());
        const std::filesystem::path source_path  = directory.file("source.png");
        const std::filesystem::path sidecar_path = directory.file("source.xmp");
        const std::string source_packet          = make_packet(
            "<a:StructRoot rdf:parseType=\"Resource\"><a:Name>source-struct</a:Name></a:StructRoot>"
                     "<a:BagRoot><rdf:Bag><rdf:li>source-bag</rdf:li></rdf:Bag></a:BagRoot>"
                     "<a:SeqRoot><rdf:Seq><rdf:li>source-seq</rdf:li></rdf:Seq></a:SeqRoot>"
                     "<a:AltRoot><rdf:Alt><rdf:li xml:lang=\"x-default\">source-alt</rdf:li></rdf:Alt></a:AltRoot>"
                     "<b:StructRoot rdf:parseType=\"Resource\"><b:Name>other-uri-source</b:Name></b:StructRoot>");
        const std::string sidecar_packet = make_packet(
            "<a:StructRoot><rdf:Bag><rdf:li>sidecar-struct-one</rdf:li><rdf:li>sidecar-struct-two</rdf:li></rdf:Bag></a:StructRoot>"
            "<a:BagRoot><rdf:Seq><rdf:li>sidecar-bag</rdf:li></rdf:Seq></a:BagRoot>"
            "<a:SeqRoot><rdf:Alt><rdf:li xml:lang=\"x-default\">sidecar-seq-default</rdf:li><rdf:li xml:lang=\"en-US\">sidecar-seq-en</rdf:li></rdf:Alt></a:SeqRoot>"
            "<a:AltRoot rdf:parseType=\"Resource\"><a:Name>sidecar-alt-struct</a:Name></a:AltRoot>");
        const std::vector<std::byte> png = make_png_with_xmp(source_packet);
        ASSERT_TRUE(write_bytes_file(source_path, png));
        ASSERT_TRUE(write_text_file(sidecar_path, sidecar_packet));

        PrepareTransferFileOptions options
            = file_options(source_path,
                           XmpExistingSidecarPrecedence::SidecarWins);
        options.prepare.xmp_merge_custom_lang_alt = true;
        const PrepareTransferFileResult result
            = prepare_metadata_for_target_file(source_path.string().c_str(),
                                               options);
        ASSERT_EQ(result.file_status, TransferFileStatus::Ok)
            << result.prepare.message;
        ASSERT_EQ(result.prepare.status, TransferStatus::Ok)
            << result.prepare.message;
        ASSERT_TRUE(result.xmp_existing_sidecar_loaded);

        MetaStore output;
        ASSERT_TRUE(decode_bundle_xmp(result.bundle, &output));
        expect_container(output, kSchema, "StructRoot", XmpContainerKind::Bag);
        expect_text(output, kSchema, "StructRoot[1]", "sidecar-struct-one");
        expect_text(output, kSchema, "StructRoot[2]", "sidecar-struct-two");
        expect_missing(output, kSchema, "StructRoot/Name");
        expect_container(output, kSchema, "BagRoot", XmpContainerKind::Seq);
        expect_text(output, kSchema, "BagRoot[1]", "sidecar-bag");
        expect_container(output, kSchema, "SeqRoot", XmpContainerKind::LangAlt);
        expect_text(output, kSchema, "SeqRoot[@xml:lang=x-default]",
                    "sidecar-seq-default");
        expect_text(output, kSchema, "SeqRoot[@xml:lang=en-US]",
                    "sidecar-seq-en");
        expect_container(output, kSchema, "AltRoot", XmpContainerKind::Struct);
        expect_text(output, kSchema, "AltRoot/Name", "sidecar-alt-struct");
        expect_container(output, kOtherSchema, "StructRoot",
                         XmpContainerKind::Struct);
        expect_text(output, kOtherSchema, "StructRoot/Name",
                    "other-uri-source");
    }

    TEST(XmpProviderPrecedence, TopLevelLangAltMergeIsOptInAndUsesProviderOrder)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "Expat is required for structured XMP providers.";
#endif
        TestDirectory directory;
        ASSERT_TRUE(directory.valid());
        const std::filesystem::path source_path = directory.file(
            "lang-alt.png");
        const std::filesystem::path sidecar_path = directory.file(
            "lang-alt.xmp");
        const std::string source_packet = make_packet(
            "<a:Caption><rdf:Alt><rdf:li xml:lang=\"x-default\">source-default</rdf:li>"
            "<rdf:li xml:lang=\"en-US\">source-en</rdf:li></rdf:Alt></a:Caption>");
        const std::string sidecar_packet = make_packet(
            "<a:Caption><rdf:Alt><rdf:li xml:lang=\"EN-us\">sidecar-en</rdf:li>"
            "<rdf:li xml:lang=\"fr-FR\">sidecar-fr</rdf:li></rdf:Alt></a:Caption>");
        const std::vector<std::byte> png = make_png_with_xmp(source_packet);
        ASSERT_TRUE(write_bytes_file(source_path, png));
        ASSERT_TRUE(write_text_file(sidecar_path, sidecar_packet));

        PrepareTransferFileOptions default_options
            = file_options(source_path,
                           XmpExistingSidecarPrecedence::SourceWins);
        EXPECT_FALSE(default_options.prepare.xmp_merge_custom_lang_alt);
        const PrepareTransferFileResult default_result
            = prepare_metadata_for_target_file(source_path.string().c_str(),
                                               default_options);
        ASSERT_EQ(default_result.prepare.status, TransferStatus::Ok)
            << default_result.prepare.message;
        MetaStore default_output;
        ASSERT_TRUE(decode_bundle_xmp(default_result.bundle, &default_output));
        expect_text(default_output, kSchema, "Caption[@xml:lang=x-default]",
                    "source-default");
        expect_text(default_output, kSchema, "Caption[@xml:lang=en-US]",
                    "source-en");
        expect_missing(default_output, kSchema, "Caption[@xml:lang=fr-FR]");

        PrepareTransferFileOptions merge_options
            = file_options(source_path,
                           XmpExistingSidecarPrecedence::SourceWins);
        merge_options.prepare.xmp_merge_custom_lang_alt = true;
        const PrepareTransferFileResult merge_result
            = prepare_metadata_for_target_file(source_path.string().c_str(),
                                               merge_options);
        ASSERT_EQ(merge_result.prepare.status, TransferStatus::Ok)
            << merge_result.prepare.message;
        MetaStore merge_output;
        ASSERT_TRUE(decode_bundle_xmp(merge_result.bundle, &merge_output));
        expect_text(merge_output, kSchema, "Caption[@xml:lang=x-default]",
                    "source-default");
        expect_text(merge_output, kSchema, "Caption[@xml:lang=en-US]",
                    "source-en");
        expect_text(merge_output, kSchema, "Caption[@xml:lang=fr-FR]",
                    "sidecar-fr");

        PrepareTransferFileOptions bounded_options       = merge_options;
        bounded_options.prepare.xmp_structures.max_nodes = 3U;
        const PrepareTransferFileResult bounded_result
            = prepare_metadata_for_target_file(source_path.string().c_str(),
                                               bounded_options);
        EXPECT_EQ(bounded_result.prepare.status, TransferStatus::LimitExceeded)
            << bounded_result.prepare.message;
    }

    TEST(XmpProviderPrecedence,
         DescriptiveSyncUsesWinningDefaultForFileAndSnapshotTransfers)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "Expat is required for structured XMP providers.";
#endif
        TestDirectory directory;
        ASSERT_TRUE(directory.valid());
        const std::string source_packet = make_packet(
            "<dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">source-title</rdf:li>"
            "<rdf:li xml:lang=\"en-US\">source-title-en</rdf:li>"
            "</rdf:Alt></dc:title>"
            "<dc:description><rdf:Alt><rdf:li xml:lang=\"x-default\">source-description</rdf:li>"
            "</rdf:Alt></dc:description>"
            "<dc:rights><rdf:Alt><rdf:li xml:lang=\"x-default\">source-rights</rdf:li>"
            "</rdf:Alt></dc:rights>");
        const std::string sidecar_packet = make_packet(
            "<dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">sidecar-title</rdf:li>"
            "<rdf:li xml:lang=\"fr-FR\">sidecar-title-fr</rdf:li>"
            "</rdf:Alt></dc:title>"
            "<dc:description><rdf:Alt><rdf:li xml:lang=\"x-default\">sidecar-description</rdf:li>"
            "</rdf:Alt></dc:description>"
            "<dc:rights><rdf:Alt><rdf:li xml:lang=\"x-default\">sidecar-rights</rdf:li>"
            "</rdf:Alt></dc:rights>");

        const std::filesystem::path source_path = directory.file(
            "descriptive-sync.png");
        const std::filesystem::path sidecar_path = directory.file(
            "descriptive-sync.xmp");
        const std::filesystem::path target_path = directory.file(
            "descriptive-sync.jpg");
        ASSERT_TRUE(
            write_bytes_file(source_path, make_png_with_xmp(source_packet)));
        ASSERT_TRUE(write_text_file(sidecar_path, sidecar_packet));
        const container_test::JpegFixture target_fixture
            = container_test::make_jpeg_fixture();
        ASSERT_TRUE(write_bytes_file(target_path, target_fixture.bytes));

        ExecutePreparedTransferFileOptions file_options;
        file_options.prepare = ::openmeta::PrepareTransferFileOptions {};
        file_options.prepare.prepare.target_format = TransferTargetFormat::Jpeg;
        file_options.prepare.prepare.include_exif_app1              = true;
        file_options.prepare.prepare.include_iptc_app13             = true;
        file_options.prepare.prepare.xmp_sync_descriptive_to_native = true;
        file_options.prepare.prepare.xmp_project_exif               = true;
        file_options.prepare.prepare.xmp_project_iptc               = true;
        file_options.prepare.prepare.xmp_existing_namespace_policy
            = XmpExistingNamespacePolicy::PreserveCustom;
        file_options.prepare.preserve_custom_xmp_structures = true;
        file_options.prepare.xmp_existing_sidecar_mode
            = XmpExistingSidecarMode::MergeIfPresent;
        file_options.prepare.xmp_existing_sidecar_precedence
            = XmpExistingSidecarPrecedence::SidecarWins;
        file_options.prepare.xmp_existing_sidecar_base_path
            = source_path.string();
        file_options.edit_target_path       = target_path.string();
        file_options.execute.edit_requested = true;
        file_options.execute.edit_apply     = true;

        const ExecutePreparedTransferFileResult file_result
            = execute_prepared_transfer_file(source_path.string().c_str(),
                                             file_options);
        ASSERT_EQ(file_result.prepared.file_status, TransferFileStatus::Ok)
            << file_result.prepared.prepare.message;
        ASSERT_EQ(file_result.prepared.prepare.status, TransferStatus::Ok)
            << file_result.prepared.prepare.message;
        ASSERT_EQ(file_result.execute.edit_apply.status, TransferStatus::Ok)
            << file_result.execute.edit_apply.message;
        MetaStore file_readback;
        ASSERT_TRUE(read_transfer_output(file_result.execute.edited_output,
                                         &file_readback));
        expect_text(file_readback, kDcSchema, "title[@xml:lang=x-default]",
                    "sidecar-title");
        expect_text(file_readback, kDcSchema,
                    "description[@xml:lang=x-default]", "sidecar-description");
        expect_text(file_readback, kDcSchema, "rights[@xml:lang=x-default]",
                    "sidecar-rights");
        EXPECT_FALSE(
            has_text_value(file_readback,
                           make_xmp_property_key_view(kDcSchema,
                                                      "title[@xml:lang=en-US]"),
                           "source-title-en"));
        EXPECT_TRUE(
            has_text_value(file_readback,
                           make_xmp_property_key_view(kDcSchema,
                                                      "title[@xml:lang=fr-FR]"),
                           "sidecar-title-fr"));
        expect_descriptive_native_values(file_readback, "sidecar-title",
                                         "sidecar-description",
                                         "sidecar-rights");

        ExecutePreparedTransferFileOptions default_options = file_options;
        default_options.prepare.prepare.xmp_sync_descriptive_to_native = false;
        const ExecutePreparedTransferFileResult default_result
            = execute_prepared_transfer_file(source_path.string().c_str(),
                                             default_options);
        ASSERT_EQ(default_result.execute.edit_apply.status, TransferStatus::Ok)
            << default_result.execute.edit_apply.message;
        MetaStore default_readback;
        ASSERT_TRUE(read_transfer_output(default_result.execute.edited_output,
                                         &default_readback));
        expect_text(default_readback, kDcSchema,
                    "description[@xml:lang=x-default]", "sidecar-description");
        EXPECT_FALSE(
            has_text_value(default_readback,
                           make_xmp_property_key_view(kDcSchema,
                                                      "title[@xml:lang=en-US]"),
                           "source-title-en"));
        EXPECT_FALSE(has_text_value(default_readback,
                                    make_exif_tag_key_view("ifd0", 0x010EU),
                                    "sidecar-description"));

        PrepareTransferFileOptions explicit_merge_options = file_options.prepare;
        explicit_merge_options.prepare.xmp_merge_standard_lang_alt = true;
        const PrepareTransferFileResult explicit_merge_result
            = prepare_metadata_for_target_file(source_path.string().c_str(),
                                               explicit_merge_options);
        ASSERT_EQ(explicit_merge_result.prepare.status, TransferStatus::Ok)
            << explicit_merge_result.prepare.message;
        MetaStore explicit_merge_output;
        ASSERT_TRUE(decode_bundle_xmp(explicit_merge_result.bundle,
                                      &explicit_merge_output));
        expect_text(explicit_merge_output, kDcSchema, "title[@xml:lang=en-US]",
                    "source-title-en");
        expect_text(explicit_merge_output, kDcSchema, "title[@xml:lang=fr-FR]",
                    "sidecar-title-fr");

        MetaStore snapshot_store;
        ASSERT_TRUE(decode_packet_to_store(source_packet, &snapshot_store));
        TransferSourceSnapshot snapshot;
        snapshot.store                            = std::move(snapshot_store);
        const std::filesystem::path snapshot_base = directory.file(
            "descriptive-snapshot.jpg");
        const std::filesystem::path snapshot_sidecar = directory.file(
            "descriptive-snapshot.xmp");
        ASSERT_TRUE(write_text_file(snapshot_sidecar, sidecar_packet));
        ExecutePreparedTransferSnapshotOptions snapshot_options
            = ::openmeta::ExecutePreparedTransferSnapshotOptions {};
        snapshot_options.prepare.target_format     = TransferTargetFormat::Jpeg;
        snapshot_options.prepare.include_exif_app1 = true;
        snapshot_options.prepare.include_iptc_app13             = true;
        snapshot_options.prepare.xmp_sync_descriptive_to_native = true;
        snapshot_options.prepare.xmp_project_exif               = true;
        snapshot_options.prepare.xmp_project_iptc               = true;
        snapshot_options.prepare.xmp_existing_namespace_policy
            = XmpExistingNamespacePolicy::PreserveCustom;
        snapshot_options.preserve_custom_xmp_structures = true;
        snapshot_options.xmp_existing_sidecar_mode
            = XmpExistingSidecarMode::MergeIfPresent;
        snapshot_options.xmp_existing_sidecar_precedence
            = XmpExistingSidecarPrecedence::SidecarWins;
        snapshot_options.xmp_existing_sidecar_base_path = snapshot_base.string();
        snapshot_options.execute.edit_requested = true;
        snapshot_options.execute.edit_apply     = true;
        const ExecutePreparedTransferFileResult snapshot_result
            = execute_prepared_transfer_snapshot(snapshot, target_fixture.bytes,
                                                 snapshot_options);
        ASSERT_EQ(snapshot_result.prepared.file_status, TransferFileStatus::Ok)
            << snapshot_result.prepared.prepare.message;
        ASSERT_EQ(snapshot_result.prepared.prepare.status, TransferStatus::Ok)
            << snapshot_result.prepared.prepare.message;
        ASSERT_EQ(snapshot_result.execute.edit_apply.status, TransferStatus::Ok)
            << snapshot_result.execute.edit_apply.message;
        MetaStore snapshot_readback;
        ASSERT_TRUE(read_transfer_output(snapshot_result.execute.edited_output,
                                         &snapshot_readback));
        expect_text(snapshot_readback, kDcSchema, "title[@xml:lang=x-default]",
                    "sidecar-title");
        expect_descriptive_native_values(snapshot_readback, "sidecar-title",
                                         "sidecar-description",
                                         "sidecar-rights");

        const std::string conflict_sidecar_packet = make_packet(
            "<dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">"
            "sidecar-title</rdf:li></rdf:Alt></dc:title>");
        const std::filesystem::path conflict_source_path = directory.file(
            "descriptive-conflict.jpg");
        const std::filesystem::path conflict_sidecar_path = directory.file(
            "descriptive-conflict.xmp");
        ASSERT_TRUE(
            write_text_file(conflict_sidecar_path, conflict_sidecar_packet));
        MetaStore conflict_store;
        Entry scalar_title;
        scalar_title.key   = make_xmp_property_key(conflict_store.arena(),
                                                   kDcSchema, "title");
        scalar_title.value = make_text(conflict_store.arena(), "scalar-title",
                                       TextEncoding::Utf8);
        ASSERT_NE(conflict_store.add_entry(scalar_title), kInvalidEntryId);
        conflict_store.finalize();
        TransferSourceSnapshot conflict_snapshot;
        conflict_snapshot.store                     = std::move(conflict_store);
        PrepareTransferFileOptions conflict_options = file_options.prepare;
        conflict_options.prepare.xmp_merge_standard_lang_alt = true;
        conflict_options.xmp_existing_sidecar_precedence
            = XmpExistingSidecarPrecedence::SourceWins;
        conflict_options.xmp_existing_sidecar_base_path
            = conflict_source_path.string();
        ExecutePreparedTransferSnapshotOptions conflict_snapshot_options;
        conflict_snapshot_options.prepare = conflict_options.prepare;
        conflict_snapshot_options.prepare.target_format
            = TransferTargetFormat::Jpeg;
        conflict_snapshot_options.prepare.include_exif_app1              = true;
        conflict_snapshot_options.prepare.xmp_sync_descriptive_to_native = true;
        conflict_snapshot_options.prepare.include_iptc_app13             = true;
        conflict_snapshot_options.prepare.xmp_existing_namespace_policy
            = XmpExistingNamespacePolicy::PreserveCustom;
        conflict_snapshot_options.preserve_custom_xmp_structures = true;
        conflict_snapshot_options.xmp_existing_sidecar_mode
            = XmpExistingSidecarMode::MergeIfPresent;
        conflict_snapshot_options.xmp_existing_sidecar_precedence
            = XmpExistingSidecarPrecedence::SourceWins;
        conflict_snapshot_options.xmp_existing_sidecar_base_path
            = conflict_source_path.string();
        const ExecutePreparedTransferFileResult conflict_result
            = execute_prepared_transfer_snapshot(conflict_snapshot,
                                                 target_fixture.bytes,
                                                 conflict_snapshot_options);
        EXPECT_EQ(conflict_result.prepared.file_status,
                  TransferFileStatus::ReadFailed);
        EXPECT_EQ(conflict_result.prepared.prepare.status,
                  TransferStatus::Malformed)
            << conflict_result.prepared.prepare.message;
        EXPECT_TRUE(conflict_result.prepared.bundle.blocks.empty());

        MetaStore deleted_store;
        Entry deletion;
        deletion.key   = make_xmp_property_key(deleted_store.arena(), kDcSchema,
                                               "description[@xml:lang=X-DEFAULT]");
        deletion.flags = EntryFlags::Dirty | EntryFlags::Deleted;
        ASSERT_NE(deleted_store.add_entry(deletion), kInvalidEntryId);
        Entry stale_native;
        stale_native.key   = make_exif_tag_key(deleted_store.arena(), "ifd0",
                                               0x010EU);
        stale_native.value = make_text(deleted_store.arena(),
                                       "stale native description",
                                       TextEncoding::Utf8);
        ASSERT_NE(deleted_store.add_entry(stale_native), kInvalidEntryId);
        deleted_store.finalize();
        TransferSourceSnapshot deleted_snapshot;
        deleted_snapshot.store = std::move(deleted_store);

        PrepareTransferRequest jpeg_delete_request;
        jpeg_delete_request.target_format      = TransferTargetFormat::Jpeg;
        jpeg_delete_request.include_exif_app1  = true;
        jpeg_delete_request.include_xmp_app1   = false;
        jpeg_delete_request.include_icc_app2   = false;
        jpeg_delete_request.include_iptc_app13 = false;
        jpeg_delete_request.xmp_sync_descriptive_to_native = true;
        PreparedTransferBundle jpeg_delete_bundle;
        const PrepareTransferResult jpeg_delete
            = prepare_metadata_for_target_snapshot(deleted_snapshot,
                                                   jpeg_delete_request,
                                                   &jpeg_delete_bundle);
        EXPECT_EQ(jpeg_delete.status, TransferStatus::Unsupported)
            << jpeg_delete.message;
        EXPECT_TRUE(jpeg_delete_bundle.blocks.empty());

        PrepareTransferRequest tiff_delete_request = jpeg_delete_request;
        tiff_delete_request.target_format          = TransferTargetFormat::Tiff;
        PreparedTransferBundle tiff_delete_bundle;
        const PrepareTransferResult tiff_delete
            = prepare_metadata_for_target_snapshot(deleted_snapshot,
                                                   tiff_delete_request,
                                                   &tiff_delete_bundle);
        ASSERT_EQ(tiff_delete.status, TransferStatus::Ok)
            << tiff_delete.message;
        EXPECT_NE(std::find(tiff_delete_bundle.tiff_ifd0_removals.begin(),
                            tiff_delete_bundle.tiff_ifd0_removals.end(),
                            0x010EU),
                  tiff_delete_bundle.tiff_ifd0_removals.end());

        MetaStore no_xmp_authority_store;
        Entry native_only_deletion;
        native_only_deletion.key
            = make_exif_tag_key(no_xmp_authority_store.arena(), "ifd0",
                                0x010EU);
        native_only_deletion.flags = EntryFlags::Dirty | EntryFlags::Deleted;
        ASSERT_NE(no_xmp_authority_store.add_entry(native_only_deletion),
                  kInvalidEntryId);
        no_xmp_authority_store.finalize();
        TransferSourceSnapshot no_xmp_authority_snapshot;
        no_xmp_authority_snapshot.store = std::move(no_xmp_authority_store);
        PrepareTransferRequest no_authority_request = jpeg_delete_request;
        no_authority_request.xmp_sync_descriptive_to_native = false;
        PreparedTransferBundle no_authority_baseline_bundle;
        const PrepareTransferResult no_authority_baseline
            = prepare_metadata_for_target_snapshot(
                no_xmp_authority_snapshot, no_authority_request,
                &no_authority_baseline_bundle);
        no_authority_request.xmp_sync_descriptive_to_native = true;
        PreparedTransferBundle no_authority_sync_bundle;
        const PrepareTransferResult no_authority_sync
            = prepare_metadata_for_target_snapshot(no_xmp_authority_snapshot,
                                                   no_authority_request,
                                                   &no_authority_sync_bundle);
        EXPECT_EQ(no_authority_sync.status, no_authority_baseline.status);
        EXPECT_EQ(no_authority_sync.message.find(
                      "descriptive XMP deletion requires"),
                  std::string::npos);
        EXPECT_EQ(no_authority_sync_bundle.blocks.empty(),
                  no_authority_baseline_bundle.blocks.empty());
    }

    TEST(XmpProviderPrecedence, DescriptiveSyncEditsDestinationOnlyNativeFields)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "Expat is required for structured XMP providers.";
#endif
        MetaStore native;
        Entry entry;
        entry.origin.block = native.add_block(BlockInfo {});
        for (const uint8_t dataset : { uint8_t { 5U }, uint8_t { 120U },
                                       uint8_t { 116U }, uint8_t { 25U } }) {
            entry.key   = make_iptc_dataset_key(2U, dataset);
            entry.value = make_text(native.arena(), "original",
                                    TextEncoding::Ascii);
            ASSERT_NE(native.add_entry(entry), kInvalidEntryId);
        }
        for (const uint16_t tag : { uint16_t { 0x010EU }, uint16_t { 0x8298U },
                                    uint16_t { 0x013BU } }) {
            entry.key   = make_exif_tag_key(native.arena(), "ifd0", tag);
            entry.value = make_text(native.arena(), "original",
                                    TextEncoding::Ascii);
            ASSERT_NE(native.add_entry(entry), kInvalidEntryId);
        }
        native.finalize();
        const TransferSourceSnapshot seed = build_transfer_source_snapshot(
            native);

        TransferSourceSnapshot donor;
        ASSERT_TRUE(decode_packet_to_store(
            make_packet(
                "<dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">new-title</rdf:li>"
                "</rdf:Alt></dc:title>"
                "<dc:description><rdf:Alt><rdf:li xml:lang=\"x-default\">new-description</rdf:li>"
                "<rdf:li xml:lang=\"de-DE\">keep-de</rdf:li></rdf:Alt></dc:description>"
                "<dc:rights><rdf:Alt><rdf:li xml:lang=\"x-default\">new-rights</rdf:li>"
                "</rdf:Alt></dc:rights>"),
            &donor.store));
        TransferSourceSnapshot removal = donor;
        constexpr auto remove       = MetadataXmpEditingOperationKind::Remove;
        const std::array operations = {
            MetadataXmpEditingOperation {
                remove, kDcSchema, "title[@xml:lang=x-default]", {} },
            MetadataXmpEditingOperation {
                remove, kDcSchema, "description[@xml:lang=x-default]", {} },
            MetadataXmpEditingOperation {
                remove, kDcSchema, "rights[@xml:lang=x-default]", {} },
        };
        ASSERT_EQ(
            edit_metadata_xmp(removal.store, operations, &removal.store).status,
            MetadataXmpEditingStatus::Ok);

        for (const auto target :
             { TransferTargetFormat::Jpeg, TransferTargetFormat::Tiff }) {
            SCOPED_TRACE(static_cast<unsigned>(target));
            const std::vector<std::byte> encoded
                = target == TransferTargetFormat::Jpeg
                      ? container_test::make_jpeg_fixture().bytes
                      : container_test::make_tiff_fixture({});
            ExecutePreparedTransferSnapshotOptions options;
            options.prepare.target_format    = target;
            options.prepare.include_icc_app2 = false;
            options.prepare.include_xmp_app1 = false;
            options.execute.edit_requested   = true;
            options.execute.edit_apply       = true;
            const auto seeded
                = execute_prepared_transfer_snapshot(seed, encoded, options);
            ASSERT_EQ(seeded.execute.edit_apply.status, TransferStatus::Ok)
                << seeded.execute.edit_apply.message;

            options.prepare.include_xmp_app1               = true;
            options.prepare.xmp_sync_descriptive_to_native = true;
            const auto set = execute_prepared_transfer_snapshot(
                donor, seeded.execute.edited_output, options);
            ASSERT_EQ(set.execute.edit_apply.status, TransferStatus::Ok)
                << set.prepared.prepare.message
                << set.execute.edit_apply.message;
            MetaStore written;
            ASSERT_TRUE(
                read_transfer_output(set.execute.edited_output, &written));
            expect_descriptive_native_values(written, "new-title",
                                             "new-description", "new-rights");
            EXPECT_TRUE(has_text_value(written,
                                       make_iptc_dataset_key_view(2U, 25U),
                                       "original"));
            EXPECT_TRUE(has_text_value(written,
                                       make_exif_tag_key_view("ifd0", 0x013BU),
                                       "original"));

            const auto erased = execute_prepared_transfer_snapshot(
                removal, set.execute.edited_output, options);
            ASSERT_EQ(erased.execute.edit_apply.status, TransferStatus::Ok)
                << erased.prepared.prepare.message
                << erased.execute.edit_apply.message;
            MetaStore after_removal;
            ASSERT_TRUE(read_transfer_output(erased.execute.edited_output,
                                             &after_removal));
            for (const uint8_t dataset :
                 { uint8_t { 5U }, uint8_t { 120U }, uint8_t { 116U } }) {
                EXPECT_TRUE(
                    after_removal
                        .find_all(make_iptc_dataset_key_view(2U, dataset))
                        .empty());
            }
            EXPECT_TRUE(
                after_removal.find_all(make_exif_tag_key_view("ifd0", 0x010EU))
                    .empty());
            EXPECT_TRUE(
                after_removal.find_all(make_exif_tag_key_view("ifd0", 0x8298U))
                    .empty());
            EXPECT_TRUE(has_text_value(after_removal,
                                       make_iptc_dataset_key_view(2U, 25U),
                                       "original"));
            EXPECT_TRUE(has_text_value(after_removal,
                                       make_exif_tag_key_view("ifd0", 0x013BU),
                                       "original"));
            expect_text(after_removal, kDcSchema,
                        "description[@xml:lang=de-DE]", "keep-de");
        }
    }

    TEST(XmpProviderPrecedence, LangAltMergeScalesAcrossManyBoundedRoots)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "Expat is required for structured XMP providers.";
#endif
        constexpr uint32_t root_count = 1000U;
        std::string source_properties;
        std::string sidecar_properties;
        source_properties.reserve(root_count * 80U);
        sidecar_properties.reserve(root_count * 80U);
        for (uint32_t index = 0U; index < root_count; ++index) {
            const std::string name = "R" + std::to_string(index);
            source_properties += "<a:" + name
                                 + "><rdf:Alt><rdf:li xml:lang=\"en-US\">s"
                                 + std::to_string(index)
                                 + "</rdf:li></rdf:Alt></a:" + name + ">";
            sidecar_properties += "<a:" + name
                                  + "><rdf:Alt><rdf:li xml:lang=\"fr-FR\">d"
                                  + std::to_string(index)
                                  + "</rdf:li></rdf:Alt></a:" + name + ">";
        }

        TestDirectory directory;
        ASSERT_TRUE(directory.valid());
        const std::filesystem::path source_path = directory.file(
            "many-lang-alt.png");
        const std::filesystem::path sidecar_path = directory.file(
            "many-lang-alt.xmp");
        ASSERT_TRUE(write_bytes_file(source_path, make_png_with_xmp(make_packet(
                                                      source_properties))));
        ASSERT_TRUE(
            write_text_file(sidecar_path, make_packet(sidecar_properties)));

        PrepareTransferFileOptions options
            = file_options(source_path,
                           XmpExistingSidecarPrecedence::SourceWins);
        options.prepare.xmp_merge_custom_lang_alt = true;
        const PrepareTransferFileResult result
            = prepare_metadata_for_target_file(source_path.string().c_str(),
                                               options);
        ASSERT_EQ(result.prepare.status, TransferStatus::Ok)
            << result.prepare.message;
        MetaStore output;
        ASSERT_TRUE(decode_bundle_xmp(result.bundle, &output));
        for (const uint32_t index : { 0U, root_count - 1U }) {
            const std::string root = "R" + std::to_string(index);
            expect_text(output, kSchema, root + "[@xml:lang=en-US]",
                        "s" + std::to_string(index));
            expect_text(output, kSchema, root + "[@xml:lang=fr-FR]",
                        "d" + std::to_string(index));
        }
    }

    TEST(XmpProviderPrecedence,
         LangAltMergeHandlesDirtyLanguageTombstonesInSnapshot)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "Expat is required for structured XMP providers.";
#endif
        TestDirectory directory;
        ASSERT_TRUE(directory.valid());
        const std::filesystem::path base_path = directory.file(
            "lang-tombstone.jpg");
        const std::filesystem::path sidecar_path = directory.file(
            "lang-tombstone.xmp");
        const std::string sidecar_packet = make_packet(
            "<a:Caption><rdf:Alt><rdf:li xml:lang=\"en-us\">sidecar-en</rdf:li>"
            "<rdf:li xml:lang=\"FR-fr\">sidecar-fr</rdf:li>"
            "<rdf:li xml:lang=\"de-DE\">sidecar-de</rdf:li>"
            "<rdf:li xml:lang=\"it-IT\">sidecar-it</rdf:li></rdf:Alt></a:Caption>");
        ASSERT_TRUE(write_text_file(sidecar_path, sidecar_packet));

        TransferSourceSnapshot snapshot;
        ASSERT_TRUE(make_dirty_lang_alt_tombstone_snapshot(kSchema, "Caption",
                                                           &snapshot));
        ExecutePreparedTransferSnapshotOptions options
            = snapshot_options(base_path,
                               XmpExistingSidecarPrecedence::SourceWins);
        options.prepare.xmp_merge_custom_lang_alt = true;
        const ExecutePreparedTransferFileResult result
            = execute_prepared_transfer_snapshot(snapshot, options);
        ASSERT_EQ(result.prepared.prepare.status, TransferStatus::Ok)
            << result.prepared.prepare.message;
        MetaStore output;
        ASSERT_TRUE(decode_bundle_xmp(result.prepared.bundle, &output));
        expect_container(output, kSchema, "Caption", XmpContainerKind::LangAlt);
        expect_text(output, kSchema, "Caption[@xml:lang=en-US]", "source-en");
        expect_text(output, kSchema, "Caption[@xml:lang=fr-FR]", "source-fr");
        expect_missing(output, kSchema, "Caption[@xml:lang=de-DE]");
        expect_text(output, kSchema, "Caption[@xml:lang=it-IT]", "sidecar-it");

        ExecutePreparedTransferSnapshotOptions bounded_options
            = snapshot_options(directory.file("no-sidecar.jpg"),
                               XmpExistingSidecarPrecedence::SourceWins);
        bounded_options.prepare.xmp_merge_custom_lang_alt = true;
        bounded_options.prepare.xmp_structures.max_nodes  = 3U;
        const ExecutePreparedTransferFileResult bounded
            = execute_prepared_transfer_snapshot(snapshot, bounded_options);
        EXPECT_EQ(bounded.prepared.prepare.status, TransferStatus::LimitExceeded)
            << bounded.prepared.prepare.message;
    }

    TEST(XmpProviderPrecedence,
         LangAltMergeDoesNotApplyToMixedNestedOrOtherContainerRoots)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "Expat is required for structured XMP providers.";
#endif
        TestDirectory directory;
        ASSERT_TRUE(directory.valid());
        const std::filesystem::path source_path = directory.file(
            "mixed-lang-alt.png");
        const std::filesystem::path sidecar_path = directory.file(
            "mixed-lang-alt.xmp");
        const std::string source_packet = make_packet(
            "<a:Mixed><rdf:Alt><rdf:li xml:lang=\"en-US\">source-mixed</rdf:li></rdf:Alt></a:Mixed>"
            "<a:Sequence><rdf:Seq><rdf:li>source-sequence</rdf:li></rdf:Seq></a:Sequence>"
            "<a:Nested rdf:parseType=\"Resource\"><a:Label><rdf:Alt>"
            "<rdf:li xml:lang=\"en-US\">source-nested</rdf:li></rdf:Alt></a:Label></a:Nested>");
        const std::string sidecar_packet = make_packet(
            "<a:Mixed><rdf:Bag><rdf:li>sidecar-mixed</rdf:li></rdf:Bag></a:Mixed>"
            "<a:Sequence><rdf:Seq><rdf:li>sidecar-sequence</rdf:li>"
            "<rdf:li>sidecar-sequence-two</rdf:li></rdf:Seq></a:Sequence>"
            "<a:Nested rdf:parseType=\"Resource\"><a:Label><rdf:Alt>"
            "<rdf:li xml:lang=\"fr-FR\">sidecar-nested</rdf:li></rdf:Alt></a:Label></a:Nested>");
        const std::vector<std::byte> png = make_png_with_xmp(source_packet);
        ASSERT_TRUE(write_bytes_file(source_path, png));
        ASSERT_TRUE(write_text_file(sidecar_path, sidecar_packet));

        PrepareTransferFileOptions options
            = file_options(source_path,
                           XmpExistingSidecarPrecedence::SourceWins);
        options.prepare.xmp_merge_custom_lang_alt = true;
        const PrepareTransferFileResult result
            = prepare_metadata_for_target_file(source_path.string().c_str(),
                                               options);
        ASSERT_EQ(result.prepare.status, TransferStatus::Ok)
            << result.prepare.message;
        MetaStore output;
        ASSERT_TRUE(decode_bundle_xmp(result.bundle, &output));
        expect_container(output, kSchema, "Mixed", XmpContainerKind::LangAlt);
        expect_text(output, kSchema, "Mixed[@xml:lang=en-US]", "source-mixed");
        expect_missing(output, kSchema, "Mixed[1]");
        expect_container(output, kSchema, "Sequence", XmpContainerKind::Seq);
        expect_text(output, kSchema, "Sequence[1]", "source-sequence");
        expect_missing(output, kSchema, "Sequence[2]");
        expect_container(output, kSchema, "Nested", XmpContainerKind::Struct);
        expect_container(output, kSchema, "Nested/Label",
                         XmpContainerKind::LangAlt);
        expect_text(output, kSchema, "Nested/Label[@xml:lang=en-US]",
                    "source-nested");
        expect_missing(output, kSchema, "Nested/Label[@xml:lang=fr-FR]");
    }

    TEST(XmpProviderPrecedence,
         DirtyLangAltRootDeletionKeepsWholeRootPrecedenceWhenOptedIn)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "Expat is required for structured XMP providers.";
#endif
        TestDirectory directory;
        ASSERT_TRUE(directory.valid());
        const std::filesystem::path base_path = directory.file(
            "deleted-lang-alt.jpg");
        const std::filesystem::path sidecar_path = directory.file(
            "deleted-lang-alt.xmp");
        ASSERT_TRUE(write_text_file(
            sidecar_path,
            make_packet("<a:Caption><rdf:Alt>"
                        "<rdf:li xml:lang=\"x-default\">sidecar-default</rdf:li>"
                        "<rdf:li xml:lang=\"fr-FR\">sidecar-fr</rdf:li>"
                        "</rdf:Alt></a:Caption>")));
        TransferSourceSnapshot snapshot;
        ASSERT_TRUE(make_dirty_deleted_lang_alt_root_snapshot(kSchema,
                                                              "Caption",
                                                              &snapshot));
        ExecutePreparedTransferSnapshotOptions options
            = snapshot_options(base_path,
                               XmpExistingSidecarPrecedence::SourceWins);
        options.prepare.xmp_merge_custom_lang_alt = true;
        const ExecutePreparedTransferFileResult result
            = execute_prepared_transfer_snapshot(snapshot, options);
        ASSERT_EQ(result.prepared.prepare.status, TransferStatus::Ok)
            << result.prepared.prepare.message;
        MetaStore output;
        ASSERT_TRUE(decode_bundle_xmp(result.prepared.bundle, &output));
        expect_missing(output, kSchema, "Caption");
        expect_missing(output, kSchema, "Caption[@xml:lang=fr-FR]");
    }

    TEST(XmpProviderPrecedence, EmptyLiveRootClaimsAndCleanDeletedRootDoesNot)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "Expat is required for structured XMP providers.";
#endif
        TestDirectory directory;
        ASSERT_TRUE(directory.valid());
        const std::filesystem::path source_path  = directory.file("empty.png");
        const std::filesystem::path sidecar_path = directory.file("empty.xmp");
        const std::string source_packet          = make_packet(
            "<a:EmptyRoot><rdf:Bag/></a:EmptyRoot>");
        const std::string sidecar_packet = make_packet(
            "<a:EmptyRoot><rdf:Seq><rdf:li>sidecar-item</rdf:li></rdf:Seq></a:EmptyRoot>");
        const std::vector<std::byte> png = make_png_with_xmp(source_packet);
        ASSERT_TRUE(write_bytes_file(source_path, png));
        ASSERT_TRUE(write_text_file(sidecar_path, sidecar_packet));

        const PrepareTransferFileResult file_result
            = prepare_metadata_for_target_file(
                source_path.string().c_str(),
                file_options(source_path,
                             XmpExistingSidecarPrecedence::SourceWins));
        ASSERT_EQ(file_result.file_status, TransferFileStatus::Ok)
            << file_result.prepare.message;
        ASSERT_EQ(file_result.prepare.status, TransferStatus::Ok)
            << file_result.prepare.message;
        MetaStore empty_output;
        ASSERT_TRUE(decode_bundle_xmp(file_result.bundle, &empty_output));
        expect_container(empty_output, kSchema, "EmptyRoot",
                         XmpContainerKind::Bag);
        expect_missing(empty_output, kSchema, "EmptyRoot[1]");

        const std::filesystem::path snapshot_base = directory.file(
            "snapshot-source.jpg");
        const std::filesystem::path snapshot_sidecar = directory.file(
            "snapshot-source.xmp");
        ASSERT_TRUE(write_text_file(snapshot_sidecar, sidecar_packet));
        TransferSourceSnapshot snapshot;
        snapshot.store = make_clean_deleted_root(kSchema, "EmptyRoot",
                                                 XmpContainerKind::Bag);
        const ExecutePreparedTransferFileResult snapshot_result
            = execute_prepared_transfer_snapshot(
                snapshot,
                snapshot_options(snapshot_base,
                                 XmpExistingSidecarPrecedence::SourceWins));
        ASSERT_EQ(snapshot_result.prepared.file_status, TransferFileStatus::Ok)
            << snapshot_result.prepared.prepare.message;
        ASSERT_EQ(snapshot_result.prepared.prepare.status, TransferStatus::Ok)
            << snapshot_result.prepared.prepare.message;
        MetaStore snapshot_output;
        ASSERT_TRUE(decode_bundle_xmp(snapshot_result.prepared.bundle,
                                      &snapshot_output));
        expect_container(snapshot_output, kSchema, "EmptyRoot",
                         XmpContainerKind::Seq);
        expect_text(snapshot_output, kSchema, "EmptyRoot[1]", "sidecar-item");
    }

    TEST(XmpProviderPrecedence,
         RootScalarAndDirtyDeletionTakeWholeProviderPrecedence)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "Expat is required for structured XMP providers.";
#endif
        TestDirectory directory;
        ASSERT_TRUE(directory.valid());
        const std::filesystem::path source_path  = directory.file("scalar.png");
        const std::filesystem::path sidecar_path = directory.file("scalar.xmp");
        const std::string source_packet          = make_packet(
            "<a:ScalarRoot>source-scalar</a:ScalarRoot>");
        const std::string sidecar_packet = make_packet(
            "<a:ScalarRoot rdf:parseType=\"Resource\"><a:Child>sidecar-child</a:Child></a:ScalarRoot>");
        const std::vector<std::byte> png = make_png_with_xmp(source_packet);
        ASSERT_TRUE(write_bytes_file(source_path, png));
        ASSERT_TRUE(write_text_file(sidecar_path, sidecar_packet));

        const PrepareTransferFileResult file_result
            = prepare_metadata_for_target_file(
                source_path.string().c_str(),
                file_options(source_path,
                             XmpExistingSidecarPrecedence::SourceWins));
        ASSERT_EQ(file_result.file_status, TransferFileStatus::Ok)
            << file_result.prepare.message;
        ASSERT_EQ(file_result.prepare.status, TransferStatus::Ok)
            << file_result.prepare.message;
        MetaStore scalar_output;
        ASSERT_TRUE(decode_bundle_xmp(file_result.bundle, &scalar_output));
        expect_text(scalar_output, kSchema, "ScalarRoot", "source-scalar");
        expect_missing(scalar_output, kSchema, "ScalarRoot/Child");

        const std::filesystem::path snapshot_base = directory.file(
            "deleted-source.jpg");
        const std::filesystem::path snapshot_sidecar = directory.file(
            "deleted-source.xmp");
        TransferSourceSnapshot snapshot;
        ASSERT_TRUE(make_dirty_deleted_scalar_snapshot(kSchema, "DeletedRoot",
                                                       &snapshot));
        const std::string deleted_sidecar_packet = make_packet(
            "<a:DeletedRoot rdf:parseType=\"Resource\"><a:Child>sidecar-child</a:Child></a:DeletedRoot>");
        ASSERT_TRUE(write_text_file(snapshot_sidecar, deleted_sidecar_packet));
        const ExecutePreparedTransferFileResult snapshot_result
            = execute_prepared_transfer_snapshot(
                snapshot,
                snapshot_options(snapshot_base,
                                 XmpExistingSidecarPrecedence::SourceWins));
        ASSERT_EQ(snapshot_result.prepared.file_status, TransferFileStatus::Ok)
            << snapshot_result.prepared.prepare.message;
        ASSERT_EQ(snapshot_result.prepared.prepare.status, TransferStatus::Ok)
            << snapshot_result.prepared.prepare.message;
        MetaStore deleted_output;
        ASSERT_TRUE(decode_bundle_xmp(snapshot_result.prepared.bundle,
                                      &deleted_output));
        expect_missing(deleted_output, kSchema, "DeletedRoot");
        expect_missing(deleted_output, kSchema, "DeletedRoot/Child");
        expect_text(deleted_output, kSchema, "KeepRoot", "keep-value");

        const std::filesystem::path tree_snapshot_base = directory.file(
            "deleted-tree-source.jpg");
        const std::filesystem::path tree_snapshot_sidecar = directory.file(
            "deleted-tree-source.xmp");
        TransferSourceSnapshot tree_snapshot;
        ASSERT_TRUE(make_dirty_deleted_tree_snapshot(kSchema, "DeletedTree",
                                                     &tree_snapshot));
        ASSERT_TRUE(write_text_file(
            tree_snapshot_sidecar,
            make_packet("<a:DeletedTree><rdf:Bag><rdf:li>sidecar-child</rdf:li>"
                        "</rdf:Bag></a:DeletedTree>")));
        const ExecutePreparedTransferFileResult tree_result
            = execute_prepared_transfer_snapshot(
                tree_snapshot,
                snapshot_options(tree_snapshot_base,
                                 XmpExistingSidecarPrecedence::SourceWins));
        ASSERT_EQ(tree_result.prepared.file_status, TransferFileStatus::Ok)
            << tree_result.prepared.prepare.message;
        ASSERT_EQ(tree_result.prepared.prepare.status, TransferStatus::Ok)
            << tree_result.prepared.prepare.message;
        MetaStore tree_output;
        ASSERT_TRUE(
            decode_bundle_xmp(tree_result.prepared.bundle, &tree_output));
        expect_missing(tree_output, kSchema, "DeletedTree");
        expect_missing(tree_output, kSchema, "DeletedTree[1]");
        expect_missing(tree_output, kSchema, "DeletedTree/Child");
        expect_missing(tree_output, kSchema, "DeletedTree/Nested/Leaf");
        expect_text(tree_output, kSchema, "KeepTree/Name", "keep-value");

        const std::filesystem::path retained_snapshot_base = directory.file(
            "declared-snapshot-source.jpg");
        const std::filesystem::path retained_snapshot_sidecar = directory.file(
            "declared-snapshot-source.xmp");
        TransferSourceSnapshot retained_snapshot;
        ASSERT_TRUE(decode_packet_to_store(
            make_packet("<a:DeclaredRoot><rdf:Bag><rdf:li>snapshot-item</rdf:li>"
                        "</rdf:Bag></a:DeclaredRoot>"),
            &retained_snapshot.store));
        ASSERT_TRUE(write_text_file(
            retained_snapshot_sidecar,
            make_packet("<a:DeclaredRoot>legacy-scalar</a:DeclaredRoot>")));
        ExecutePreparedTransferSnapshotOptions legacy_read_options
            = snapshot_options(retained_snapshot_base,
                               XmpExistingSidecarPrecedence::SourceWins);
        legacy_read_options.preserve_custom_xmp_structures = false;
        const ExecutePreparedTransferFileResult retained_result
            = execute_prepared_transfer_snapshot(retained_snapshot,
                                                 legacy_read_options);
        ASSERT_EQ(retained_result.prepared.prepare.status, TransferStatus::Ok)
            << retained_result.prepared.prepare.message;
        MetaStore retained_output;
        ASSERT_TRUE(decode_bundle_xmp(retained_result.prepared.bundle,
                                      &retained_output));
        expect_container(retained_output, kSchema, "DeclaredRoot",
                         XmpContainerKind::Bag);
        expect_text(retained_output, kSchema, "DeclaredRoot[1]",
                    "snapshot-item");
    }

    TEST(XmpProviderPrecedence, MalformedLosingSourceProviderIsStillRejected)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "Expat is required for structured XMP providers.";
#endif
        TestDirectory directory;
        ASSERT_TRUE(directory.valid());
        const std::filesystem::path source_path  = directory.file("bad.png");
        const std::filesystem::path sidecar_path = directory.file("bad.xmp");
        const std::string source_packet          = make_packet(
            "<a:Root rdf:parseType=\"Resource\"><a:Name>first</a:Name><a:Name>duplicate</a:Name></a:Root>");
        const std::string sidecar_packet = make_packet(
            "<a:Root rdf:parseType=\"Resource\"><a:Name>sidecar</a:Name></a:Root>");
        const std::vector<std::byte> png = make_png_with_xmp(source_packet);
        ASSERT_TRUE(write_bytes_file(source_path, png));
        ASSERT_TRUE(write_text_file(sidecar_path, sidecar_packet));

        PrepareTransferFileOptions options
            = file_options(source_path,
                           XmpExistingSidecarPrecedence::SidecarWins);
        options.prepare.xmp_merge_custom_lang_alt = true;
        const PrepareTransferFileResult result
            = prepare_metadata_for_target_file(source_path.string().c_str(),
                                               options);
        EXPECT_EQ(result.file_status, TransferFileStatus::ReadFailed);
        EXPECT_EQ(result.prepare.status, TransferStatus::Malformed);
        EXPECT_EQ(result.read.xmp.status, XmpDecodeStatus::Malformed);

        const std::filesystem::path snapshot_base = directory.file(
            "bad-snapshot-source.jpg");
        const std::filesystem::path snapshot_sidecar = directory.file(
            "bad-snapshot-source.xmp");
        ASSERT_TRUE(write_text_file(
            snapshot_sidecar,
            make_packet(
                "<a:Root rdf:parseType=\"Resource\"><a:Name>sidecar</a:Name>"
                "</a:Root>")));
        TransferSourceSnapshot malformed_snapshot;
        malformed_snapshot.store
            = make_duplicate_active_root(kSchema, "Root",
                                         XmpContainerKind::Struct);
        const size_t original_entries
            = malformed_snapshot.store.entries().size();
        ExecutePreparedTransferSnapshotOptions malformed_snapshot_options
            = snapshot_options(snapshot_base,
                               XmpExistingSidecarPrecedence::SidecarWins);
        malformed_snapshot_options.prepare.xmp_merge_custom_lang_alt = true;
        const ExecutePreparedTransferFileResult malformed_snapshot_result
            = execute_prepared_transfer_snapshot(malformed_snapshot,
                                                 malformed_snapshot_options);
        EXPECT_EQ(malformed_snapshot_result.prepared.prepare.status,
                  TransferStatus::InvalidArgument);
        EXPECT_EQ(malformed_snapshot_result.prepared.prepare.code,
                  PrepareTransferCode::XmpPackFailed);
        EXPECT_TRUE(malformed_snapshot_result.prepared.bundle.blocks.empty());
        EXPECT_EQ(malformed_snapshot.store.entries().size(), original_entries);
        EXPECT_EQ(malformed_snapshot.store
                      .find_all(make_xmp_property_key_view(kSchema, "Root"))
                      .size(),
                  2U);

        ExecutePreparedTransferSnapshotOptions ignored_options
            = snapshot_options(snapshot_base,
                               XmpExistingSidecarPrecedence::SidecarWins);
        ignored_options.xmp_existing_sidecar_mode
            = XmpExistingSidecarMode::Ignore;
        ignored_options.prepare.xmp_include_existing = false;
        const ExecutePreparedTransferFileResult ignored_result
            = execute_prepared_transfer_snapshot(malformed_snapshot,
                                                 ignored_options);
        EXPECT_EQ(ignored_result.prepared.prepare.status, TransferStatus::Ok)
            << ignored_result.prepared.prepare.message;
    }

    TEST(XmpProviderPrecedence, CallerStructureBoundsApplyToEachProvider)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "Expat is required for structured XMP providers.";
#endif
        TestDirectory directory;
        ASSERT_TRUE(directory.valid());
        const std::filesystem::path source_path = directory.file("limited.png");
        const std::string source_packet         = make_packet(
            "<a:Root rdf:parseType=\"Resource\"><a:Child>value</a:Child></a:Root>");
        const std::vector<std::byte> png = make_png_with_xmp(source_packet);
        ASSERT_TRUE(write_bytes_file(source_path, png));

        PrepareTransferFileOptions options
            = file_options(source_path,
                           XmpExistingSidecarPrecedence::SourceWins);
        options.prepare.xmp_merge_custom_lang_alt = true;
        options.prepare.xmp_structures.max_nodes = 1U;
        const PrepareTransferFileResult result
            = prepare_metadata_for_target_file(source_path.string().c_str(),
                                               options);
        EXPECT_EQ(result.file_status, TransferFileStatus::Ok);
        EXPECT_EQ(result.prepare.status, TransferStatus::LimitExceeded);
        EXPECT_EQ(result.read.xmp.status, XmpDecodeStatus::Ok);

        const std::filesystem::path losing_source_path = directory.file(
            "losing-provider.png");
        const std::filesystem::path winning_sidecar_path = directory.file(
            "losing-provider.xmp");
        const std::vector<std::byte> losing_png = make_png_with_xmp(make_packet(
            "<a:Root rdf:parseType=\"Resource\"><a:Child>losing-value</a:Child>"
            "</a:Root>"));
        ASSERT_TRUE(write_bytes_file(losing_source_path, losing_png));
        ASSERT_TRUE(
            write_text_file(winning_sidecar_path,
                            make_packet("<a:Root><rdf:Bag/></a:Root>")));
        PrepareTransferFileOptions losing_options
            = file_options(losing_source_path,
                           XmpExistingSidecarPrecedence::SidecarWins);
        losing_options.prepare.xmp_merge_custom_lang_alt = true;
        losing_options.prepare.xmp_structures.max_nodes = 1U;
        const PrepareTransferFileResult losing_result
            = prepare_metadata_for_target_file(
                losing_source_path.string().c_str(), losing_options);
        EXPECT_EQ(losing_result.file_status, TransferFileStatus::Ok);
        EXPECT_EQ(losing_result.prepare.status, TransferStatus::LimitExceeded);

        const std::filesystem::path union_source_path = directory.file(
            "union-provider.png");
        const std::filesystem::path union_sidecar_path = directory.file(
            "union-provider.xmp");
        const std::vector<std::byte> union_png = make_png_with_xmp(
            make_packet("<a:SourceEmpty><rdf:Bag/></a:SourceEmpty>"));
        ASSERT_TRUE(write_bytes_file(union_source_path, union_png));
        ASSERT_TRUE(write_text_file(
            union_sidecar_path,
            make_packet("<a:SidecarEmpty><rdf:Seq/></a:SidecarEmpty>")));
        PrepareTransferFileOptions union_options
            = file_options(union_source_path,
                           XmpExistingSidecarPrecedence::SidecarWins);
        union_options.prepare.xmp_merge_custom_lang_alt = true;
        union_options.prepare.xmp_structures.max_nodes = 1U;
        const PrepareTransferFileResult union_result
            = prepare_metadata_for_target_file(
                union_source_path.string().c_str(), union_options);
        EXPECT_EQ(union_result.file_status, TransferFileStatus::Ok);
        EXPECT_EQ(union_result.read.xmp.status, XmpDecodeStatus::Ok);
        EXPECT_EQ(union_result.prepare.status, TransferStatus::LimitExceeded);
    }

    TEST(XmpProviderPrecedence,
         StandardLangAltIsOptInAndIndependentFromCustomMerge)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "Expat is required for structured XMP providers.";
#endif
        TestDirectory directory;
        ASSERT_TRUE(directory.valid());
        const std::filesystem::path base_path = directory.file("standard.jpg");
        const std::filesystem::path sidecar_path = directory.file(
            "standard.xmp");
        const std::string sidecar_packet = make_packet(
            "<dc:title><rdf:Alt>"
            "<rdf:li xml:lang=\"fr-FR\">sidecar-fr</rdf:li>"
            "<rdf:li xml:lang=\"de-DE\">sidecar-de</rdf:li>"
            "</rdf:Alt></dc:title>");
        ASSERT_TRUE(write_text_file(sidecar_path, sidecar_packet));

        TransferSourceSnapshot snapshot;
        ASSERT_TRUE(make_dirty_standard_dc_language_snapshot("fr-FR", false,
                                                             &snapshot));
        ExecutePreparedTransferSnapshotOptions default_options
            = snapshot_options(base_path,
                               XmpExistingSidecarPrecedence::SourceWins);
        EXPECT_FALSE(default_options.prepare.xmp_merge_standard_lang_alt);
        const ExecutePreparedTransferFileResult default_result
            = execute_prepared_transfer_snapshot(snapshot, default_options);
        ASSERT_EQ(default_result.prepared.prepare.status, TransferStatus::Ok)
            << default_result.prepared.prepare.message;
        MetaStore default_output;
        ASSERT_TRUE(
            decode_bundle_xmp(default_result.prepared.bundle, &default_output));
        expect_text(default_output, kDcSchema, "title[@xml:lang=en-US]",
                    "source-en");
        expect_text(default_output, kDcSchema, "title[@xml:lang=ja-JP]",
                    "source-ja");
        expect_missing(default_output, kDcSchema, "title[@xml:lang=fr-FR]");
        expect_missing(default_output, kDcSchema, "title[@xml:lang=de-DE]");

        ExecutePreparedTransferSnapshotOptions custom_only_options
            = default_options;
        custom_only_options.prepare.xmp_merge_custom_lang_alt = true;
        const ExecutePreparedTransferFileResult custom_only_result
            = execute_prepared_transfer_snapshot(snapshot, custom_only_options);
        ASSERT_EQ(custom_only_result.prepared.prepare.status, TransferStatus::Ok)
            << custom_only_result.prepared.prepare.message;
        MetaStore custom_only_output;
        ASSERT_TRUE(decode_bundle_xmp(custom_only_result.prepared.bundle,
                                      &custom_only_output));
        expect_text(custom_only_output, kDcSchema, "title[@xml:lang=en-US]",
                    "source-en");
        expect_text(custom_only_output, kDcSchema, "title[@xml:lang=ja-JP]",
                    "source-ja");
        expect_missing(custom_only_output, kDcSchema, "title[@xml:lang=fr-FR]");
        expect_missing(custom_only_output, kDcSchema, "title[@xml:lang=de-DE]");

        ExecutePreparedTransferSnapshotOptions standard_only_options
            = default_options;
        standard_only_options.prepare.xmp_merge_standard_lang_alt = true;
        const ExecutePreparedTransferFileResult standard_only_result
            = execute_prepared_transfer_snapshot(snapshot,
                                                 standard_only_options);
        ASSERT_EQ(standard_only_result.prepared.prepare.status,
                  TransferStatus::Ok)
            << standard_only_result.prepared.prepare.message;
        MetaStore standard_only_output;
        ASSERT_TRUE(decode_bundle_xmp(standard_only_result.prepared.bundle,
                                      &standard_only_output));
        expect_text(standard_only_output, kDcSchema, "title[@xml:lang=en-US]",
                    "source-en");
        expect_text(standard_only_output, kDcSchema, "title[@xml:lang=ja-JP]",
                    "source-ja");
        expect_missing(standard_only_output, kDcSchema,
                       "title[@xml:lang=fr-FR]");
        expect_text(standard_only_output, kDcSchema, "title[@xml:lang=de-DE]",
                    "sidecar-de");

        const std::filesystem::path source_path = directory.file(
            "independent.png");
        const std::filesystem::path file_sidecar_path = directory.file(
            "independent.xmp");
        const std::string source_packet = make_packet(
            "<dc:title><rdf:Alt><rdf:li xml:lang=\"en-US\">source-title</rdf:li>"
            "</rdf:Alt></dc:title>"
            "<a:Caption><rdf:Alt><rdf:li xml:lang=\"en-US\">source-caption</rdf:li>"
            "</rdf:Alt></a:Caption>");
        const std::string file_sidecar_packet = make_packet(
            "<dc:title><rdf:Alt><rdf:li xml:lang=\"fr-FR\">sidecar-title</rdf:li>"
            "</rdf:Alt></dc:title>"
            "<a:Caption><rdf:Alt><rdf:li xml:lang=\"fr-FR\">sidecar-caption</rdf:li>"
            "</rdf:Alt></a:Caption>");
        ASSERT_TRUE(
            write_bytes_file(source_path, make_png_with_xmp(source_packet)));
        ASSERT_TRUE(write_text_file(file_sidecar_path, file_sidecar_packet));
        PrepareTransferFileOptions file_options_value
            = file_options(source_path,
                           XmpExistingSidecarPrecedence::SourceWins);
        file_options_value.prepare.xmp_merge_standard_lang_alt = true;
        const PrepareTransferFileResult file_result
            = prepare_metadata_for_target_file(source_path.string().c_str(),
                                               file_options_value);
        ASSERT_EQ(file_result.prepare.status, TransferStatus::Ok)
            << file_result.prepare.message;
        MetaStore file_output;
        ASSERT_TRUE(decode_bundle_xmp(file_result.bundle, &file_output));
        expect_text(file_output, kDcSchema, "title[@xml:lang=fr-FR]",
                    "sidecar-title");
        expect_missing(file_output, kSchema, "Caption[@xml:lang=fr-FR]");
    }

    TEST(XmpProviderPrecedence,
         StandardLangAltMergesAllDirectDcRootsInProviderOrder)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "Expat is required for structured XMP providers.";
#endif
        TestDirectory directory;
        ASSERT_TRUE(directory.valid());
        const std::filesystem::path source_path = directory.file(
            "all-dc-roots.png");
        const std::filesystem::path sidecar_path = directory.file(
            "all-dc-roots.xmp");
        const std::string source_packet = make_packet(
            "<dc:title><rdf:Alt>"
            "<rdf:li xml:lang=\"x-default\">source-title-default</rdf:li>"
            "<rdf:li xml:lang=\"en-US\">source-title-en</rdf:li>"
            "</rdf:Alt></dc:title>"
            "<dc:description><rdf:Alt>"
            "<rdf:li xml:lang=\"x-default\">source-description-default</rdf:li>"
            "<rdf:li xml:lang=\"de-DE\">source-description-de</rdf:li>"
            "</rdf:Alt></dc:description>"
            "<dc:rights><rdf:Alt>"
            "<rdf:li xml:lang=\"x-default\">source-rights-default</rdf:li>"
            "</rdf:Alt></dc:rights>");
        const std::string sidecar_packet = make_packet(
            "<dc:title><rdf:Alt>"
            "<rdf:li xml:lang=\"EN-us\">sidecar-title-en</rdf:li>"
            "<rdf:li xml:lang=\"fr-FR\">sidecar-title-fr</rdf:li>"
            "</rdf:Alt></dc:title>"
            "<dc:description><rdf:Alt>"
            "<rdf:li xml:lang=\"x-default\">sidecar-description-default</rdf:li>"
            "<rdf:li xml:lang=\"it-IT\">sidecar-description-it</rdf:li>"
            "</rdf:Alt></dc:description>"
            "<dc:rights><rdf:Alt>"
            "<rdf:li xml:lang=\"x-default\">sidecar-rights-default</rdf:li>"
            "<rdf:li xml:lang=\"fr-FR\">sidecar-rights-fr</rdf:li>"
            "</rdf:Alt></dc:rights>");
        ASSERT_TRUE(
            write_bytes_file(source_path, make_png_with_xmp(source_packet)));
        ASSERT_TRUE(write_text_file(sidecar_path, sidecar_packet));

        PrepareTransferFileOptions sidecar_wins_options
            = file_options(source_path,
                           XmpExistingSidecarPrecedence::SidecarWins);
        sidecar_wins_options.prepare.xmp_merge_standard_lang_alt = true;
        const PrepareTransferFileResult sidecar_wins
            = prepare_metadata_for_target_file(source_path.string().c_str(),
                                               sidecar_wins_options);
        ASSERT_EQ(sidecar_wins.prepare.status, TransferStatus::Ok)
            << sidecar_wins.prepare.message;
        MetaStore sidecar_output;
        ASSERT_TRUE(decode_bundle_xmp(sidecar_wins.bundle, &sidecar_output));
        expect_text(sidecar_output, kDcSchema, "title[@xml:lang=EN-us]",
                    "sidecar-title-en");
        expect_text(sidecar_output, kDcSchema, "title[@xml:lang=fr-FR]",
                    "sidecar-title-fr");
        expect_text(sidecar_output, kDcSchema,
                    "description[@xml:lang=x-default]",
                    "sidecar-description-default");
        expect_text(sidecar_output, kDcSchema, "description[@xml:lang=de-DE]",
                    "source-description-de");
        expect_text(sidecar_output, kDcSchema, "rights[@xml:lang=x-default]",
                    "sidecar-rights-default");
        expect_text(sidecar_output, kDcSchema, "rights[@xml:lang=fr-FR]",
                    "sidecar-rights-fr");

        PrepareTransferFileOptions source_wins_options
            = file_options(source_path,
                           XmpExistingSidecarPrecedence::SourceWins);
        source_wins_options.prepare.xmp_merge_standard_lang_alt = true;
        const PrepareTransferFileResult source_wins
            = prepare_metadata_for_target_file(source_path.string().c_str(),
                                               source_wins_options);
        ASSERT_EQ(source_wins.prepare.status, TransferStatus::Ok)
            << source_wins.prepare.message;
        MetaStore source_output;
        ASSERT_TRUE(decode_bundle_xmp(source_wins.bundle, &source_output));
        expect_text(source_output, kDcSchema, "title[@xml:lang=en-US]",
                    "source-title-en");
        expect_text(source_output, kDcSchema, "title[@xml:lang=fr-FR]",
                    "sidecar-title-fr");
        expect_text(source_output, kDcSchema,
                    "description[@xml:lang=x-default]",
                    "source-description-default");
        expect_text(source_output, kDcSchema, "description[@xml:lang=it-IT]",
                    "sidecar-description-it");
        expect_text(source_output, kDcSchema, "rights[@xml:lang=x-default]",
                    "source-rights-default");
        expect_text(source_output, kDcSchema, "rights[@xml:lang=fr-FR]",
                    "sidecar-rights-fr");
        const PrepareTransferFileResult source_repeat
            = prepare_metadata_for_target_file(source_path.string().c_str(),
                                               source_wins_options);
        ASSERT_EQ(source_repeat.prepare.status, TransferStatus::Ok)
            << source_repeat.prepare.message;
        EXPECT_TRUE(same_xmp_payload(source_wins.bundle, source_repeat.bundle));
    }

    TEST(XmpProviderPrecedence,
         StandardLangAltSnapshotTombstonesBoundsAndDeterminism)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "Expat is required for structured XMP providers.";
#endif
        TestDirectory directory;
        ASSERT_TRUE(directory.valid());
        const std::filesystem::path base_path = directory.file(
            "dc-snapshot.jpg");
        const std::filesystem::path sidecar_path = directory.file(
            "dc-snapshot.xmp");
        ASSERT_TRUE(
            write_text_file(sidecar_path,
                            make_packet(
                                "<dc:title><rdf:Alt>"
                                "<rdf:li xml:lang=\"fr-FR\">sidecar-fr</rdf:li>"
                                "<rdf:li xml:lang=\"de-DE\">sidecar-de</rdf:li>"
                                "</rdf:Alt></dc:title>")));

        TransferSourceSnapshot snapshot;
        ASSERT_TRUE(make_dirty_standard_dc_language_snapshot("fr-FR", false,
                                                             &snapshot));
        const size_t original_entries = snapshot.store.entries().size();
        ExecutePreparedTransferSnapshotOptions options
            = snapshot_options(base_path,
                               XmpExistingSidecarPrecedence::SourceWins);
        options.prepare.xmp_merge_standard_lang_alt = true;
        const ExecutePreparedTransferFileResult result
            = execute_prepared_transfer_snapshot(snapshot, options);
        ASSERT_EQ(result.prepared.prepare.status, TransferStatus::Ok)
            << result.prepared.prepare.message;
        MetaStore output;
        ASSERT_TRUE(decode_bundle_xmp(result.prepared.bundle, &output));
        expect_text(output, kDcSchema, "title[@xml:lang=en-US]", "source-en");
        expect_text(output, kDcSchema, "title[@xml:lang=ja-JP]", "source-ja");
        expect_missing(output, kDcSchema, "title[@xml:lang=fr-FR]");
        expect_text(output, kDcSchema, "title[@xml:lang=de-DE]", "sidecar-de");

        const ExecutePreparedTransferFileResult repeated
            = execute_prepared_transfer_snapshot(snapshot, options);
        ASSERT_EQ(repeated.prepared.prepare.status, TransferStatus::Ok)
            << repeated.prepared.prepare.message;
        EXPECT_TRUE(
            same_xmp_payload(result.prepared.bundle, repeated.prepared.bundle));

        ExecutePreparedTransferSnapshotOptions bounded_options = options;
        bounded_options.prepare.xmp_structures.max_nodes       = 1U;
        const ExecutePreparedTransferFileResult bounded
            = execute_prepared_transfer_snapshot(snapshot, bounded_options);
        EXPECT_EQ(bounded.prepared.prepare.status, TransferStatus::LimitExceeded)
            << bounded.prepared.prepare.message;
        EXPECT_TRUE(bounded.prepared.bundle.blocks.empty());
        EXPECT_EQ(snapshot.store.entries().size(), original_entries);
        expect_text(snapshot.store, kDcSchema, "title[@xml:lang=en-US]",
                    "source-en");

        TransferSourceSnapshot same_provider_snapshot;
        ASSERT_TRUE(
            make_dirty_standard_dc_language_snapshot("en-US", true,
                                                     &same_provider_snapshot));
        const std::filesystem::path same_provider_sidecar = directory.file(
            "dc-live-tombstone.xmp");
        const std::filesystem::path same_provider_base = directory.file(
            "dc-live-tombstone.jpg");
        ASSERT_TRUE(
            write_text_file(same_provider_sidecar,
                            make_packet(
                                "<dc:title><rdf:Alt>"
                                "<rdf:li xml:lang=\"en-US\">sidecar-en</rdf:li>"
                                "<rdf:li xml:lang=\"fr-FR\">sidecar-fr</rdf:li>"
                                "</rdf:Alt></dc:title>")));
        ExecutePreparedTransferSnapshotOptions same_provider_options
            = snapshot_options(same_provider_base,
                               XmpExistingSidecarPrecedence::SourceWins);
        same_provider_options.prepare.xmp_merge_standard_lang_alt = true;
        const ExecutePreparedTransferFileResult same_provider_result
            = execute_prepared_transfer_snapshot(same_provider_snapshot,
                                                 same_provider_options);
        ASSERT_EQ(same_provider_result.prepared.prepare.status,
                  TransferStatus::Ok)
            << same_provider_result.prepared.prepare.message;
        MetaStore same_provider_output;
        ASSERT_TRUE(decode_bundle_xmp(same_provider_result.prepared.bundle,
                                      &same_provider_output));
        expect_text(same_provider_output, kDcSchema, "title[@xml:lang=en-US]",
                    "source-en");
        expect_text(same_provider_output, kDcSchema, "title[@xml:lang=fr-FR]",
                    "sidecar-fr");
    }

    TEST(XmpProviderPrecedence,
         StandardLangAltEnforcesProviderAndMergedOutputLimits)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "Expat is required for structured XMP providers.";
#endif
        TestDirectory directory;
        ASSERT_TRUE(directory.valid());

        const std::string over_limit_source_packet = make_packet(
            "<dc:title><rdf:Alt>"
            "<rdf:li xml:lang=\"x-default\">source-default</rdf:li>"
            "<rdf:li xml:lang=\"en-US\">source-en</rdf:li>"
            "<rdf:li xml:lang=\"de-DE\">source-de</rdf:li>"
            "<rdf:li xml:lang=\"fr-FR\">source-fr</rdf:li>"
            "<rdf:li xml:lang=\"ja-JP\">source-ja</rdf:li>"
            "<rdf:li xml:lang=\"it-IT\">source-it</rdf:li>"
            "</rdf:Alt></dc:title>");
        const std::string one_leaf_sidecar_packet = make_packet(
            "<dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">sidecar-default</rdf:li>"
            "</rdf:Alt></dc:title>");
        MetaStore over_limit_source_store;
        MetaStore one_leaf_sidecar_store;
        ASSERT_TRUE(decode_packet_to_store(over_limit_source_packet,
                                           &over_limit_source_store));
        ASSERT_TRUE(decode_packet_to_store(one_leaf_sidecar_packet,
                                           &one_leaf_sidecar_store));
        const size_t old_global_node_cap = 5U * 2U;
        ASSERT_GT(over_limit_source_store.entries().size(), 5U);
        ASSERT_LT(over_limit_source_store.entries().size()
                      + one_leaf_sidecar_store.entries().size(),
                  old_global_node_cap);

        TransferSourceSnapshot over_limit_source;
        over_limit_source.store = std::move(over_limit_source_store);
        const size_t original_source_entries
            = over_limit_source.store.entries().size();
        const std::filesystem::path provider_base = directory.file(
            "dc-provider-limit.jpg");
        const std::filesystem::path provider_sidecar = directory.file(
            "dc-provider-limit.xmp");
        ASSERT_TRUE(write_text_file(provider_sidecar, one_leaf_sidecar_packet));
        ExecutePreparedTransferSnapshotOptions provider_options
            = snapshot_options(provider_base,
                               XmpExistingSidecarPrecedence::SourceWins);
        provider_options.prepare.xmp_merge_standard_lang_alt = true;
        provider_options.prepare.xmp_structures.max_nodes    = 5U;
        const ExecutePreparedTransferFileResult provider_result
            = execute_prepared_transfer_snapshot(over_limit_source,
                                                 provider_options);
        EXPECT_EQ(provider_result.prepared.prepare.status,
                  TransferStatus::LimitExceeded)
            << provider_result.prepared.prepare.message;
        EXPECT_TRUE(provider_result.prepared.bundle.blocks.empty());
        EXPECT_EQ(over_limit_source.store.entries().size(),
                  original_source_entries);
        expect_text(over_limit_source.store, kDcSchema,
                    "title[@xml:lang=en-US]", "source-en");

        const std::string merged_source_packet = make_packet(
            "<dc:title><rdf:Alt>"
            "<rdf:li xml:lang=\"x-default\">source-default</rdf:li>"
            "<rdf:li xml:lang=\"en-US\">source-en</rdf:li>"
            "</rdf:Alt></dc:title>");
        const std::string merged_sidecar_packet = make_packet(
            "<dc:title><rdf:Alt>"
            "<rdf:li xml:lang=\"fr-FR\">sidecar-fr</rdf:li>"
            "<rdf:li xml:lang=\"de-DE\">sidecar-de</rdf:li>"
            "</rdf:Alt></dc:title>");
        MetaStore merged_source_store;
        MetaStore merged_sidecar_store;
        ASSERT_TRUE(
            decode_packet_to_store(merged_source_packet, &merged_source_store));
        ASSERT_TRUE(decode_packet_to_store(merged_sidecar_packet,
                                           &merged_sidecar_store));
        ASSERT_LE(merged_source_store.entries().size(), 3U);
        ASSERT_LE(merged_sidecar_store.entries().size(), 3U);
        TransferSourceSnapshot merged_source;
        merged_source.store = std::move(merged_source_store);
        const size_t original_merged_entries
            = merged_source.store.entries().size();
        const std::filesystem::path merged_base = directory.file(
            "dc-final-limit.jpg");
        const std::filesystem::path merged_sidecar = directory.file(
            "dc-final-limit.xmp");
        ASSERT_TRUE(write_text_file(merged_sidecar, merged_sidecar_packet));
        ExecutePreparedTransferSnapshotOptions merged_options
            = snapshot_options(merged_base,
                               XmpExistingSidecarPrecedence::SourceWins);
        merged_options.prepare.xmp_merge_standard_lang_alt = true;
        merged_options.prepare.xmp_structures.max_nodes    = 3U;
        const ExecutePreparedTransferFileResult merged_result
            = execute_prepared_transfer_snapshot(merged_source, merged_options);
        EXPECT_EQ(merged_result.prepared.prepare.status,
                  TransferStatus::LimitExceeded)
            << merged_result.prepared.prepare.message;
        EXPECT_TRUE(merged_result.prepared.bundle.blocks.empty());
        EXPECT_EQ(merged_source.store.entries().size(),
                  original_merged_entries);
        expect_text(merged_source.store, kDcSchema, "title[@xml:lang=en-US]",
                    "source-en");

        TransferSourceSnapshot request_bytes_source;
        ASSERT_TRUE(make_standard_dc_language_snapshot(&request_bytes_source));
        const size_t original_request_entries
            = request_bytes_source.store.entries().size();
        const std::filesystem::path request_base = directory.file(
            "dc-request-limit.jpg");
        const std::filesystem::path request_sidecar = directory.file(
            "dc-request-limit.xmp");
        ASSERT_TRUE(write_text_file(request_sidecar, merged_sidecar_packet));
        ExecutePreparedTransferSnapshotOptions request_options
            = snapshot_options(request_base,
                               XmpExistingSidecarPrecedence::SourceWins);
        request_options.prepare.xmp_merge_standard_lang_alt      = true;
        request_options.prepare.xmp_structures.max_request_bytes = 1U;
        const ExecutePreparedTransferFileResult request_result
            = execute_prepared_transfer_snapshot(request_bytes_source,
                                                 request_options);
        EXPECT_EQ(request_result.prepared.prepare.status,
                  TransferStatus::LimitExceeded)
            << request_result.prepared.prepare.message;
        EXPECT_TRUE(request_result.prepared.bundle.blocks.empty());
        EXPECT_EQ(request_bytes_source.store.entries().size(),
                  original_request_entries);
        expect_text(request_bytes_source.store, kDcSchema,
                    "title[@xml:lang=en-US]", "source-en");
    }

    TEST(XmpProviderPrecedence,
         StandardLangAltUsesWholeRootPrecedenceForDeletionAndOtherShapes)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "Expat is required for structured XMP providers.";
#endif
        TestDirectory directory;
        ASSERT_TRUE(directory.valid());

        const std::filesystem::path deleted_base = directory.file(
            "dc-deleted.jpg");
        const std::filesystem::path deleted_sidecar = directory.file(
            "dc-deleted.xmp");
        ASSERT_TRUE(write_text_file(
            deleted_sidecar,
            make_packet("<dc:title><rdf:Alt>"
                        "<rdf:li xml:lang=\"x-default\">sidecar-default</rdf:li>"
                        "<rdf:li xml:lang=\"fr-FR\">sidecar-fr</rdf:li>"
                        "</rdf:Alt></dc:title>")));
        TransferSourceSnapshot deleted_snapshot;
        ASSERT_TRUE(
            make_dirty_standard_dc_root_deletion_snapshot(&deleted_snapshot));
        ExecutePreparedTransferSnapshotOptions deleted_options
            = snapshot_options(deleted_base,
                               XmpExistingSidecarPrecedence::SourceWins);
        deleted_options.prepare.xmp_merge_standard_lang_alt = true;
        const ExecutePreparedTransferFileResult deleted_result
            = execute_prepared_transfer_snapshot(deleted_snapshot,
                                                 deleted_options);
        ASSERT_EQ(deleted_result.prepared.prepare.status, TransferStatus::Ok)
            << deleted_result.prepared.prepare.message;
        MetaStore deleted_output;
        ASSERT_TRUE(
            decode_bundle_xmp(deleted_result.prepared.bundle, &deleted_output));
        expect_missing(deleted_output, kDcSchema, "title");
        expect_missing(deleted_output, kDcSchema, "title[@xml:lang=x-default]");
        expect_missing(deleted_output, kDcSchema, "title[@xml:lang=fr-FR]");

        const std::filesystem::path fallback_base = directory.file(
            "dc-fallback.jpg");
        const std::filesystem::path sidecar_path = directory.file(
            "dc-fallback.xmp");
        MetaStore source_store;
        ASSERT_TRUE(append_raw_standard_dc_text(&source_store, "title",
                                                "source-scalar"));
        ASSERT_TRUE(append_raw_standard_dc_text(&source_store, "description[1]",
                                                "source-indexed"));
        ASSERT_TRUE(append_raw_standard_dc_text(&source_store, "rights/creator",
                                                "source-nested"));
        source_store.finalize();
        TransferSourceSnapshot fallback_snapshot;
        fallback_snapshot.store          = std::move(source_store);
        const std::string sidecar_packet = make_packet(
            "<dc:title><rdf:Alt><rdf:li xml:lang=\"fr-FR\">sidecar-title-fr</rdf:li>"
            "</rdf:Alt></dc:title>"
            "<dc:description><rdf:Alt><rdf:li xml:lang=\"fr-FR\">sidecar-description-fr</rdf:li>"
            "</rdf:Alt></dc:description>"
            "<dc:rights><rdf:Alt><rdf:li xml:lang=\"fr-FR\">sidecar-rights-fr</rdf:li>"
            "</rdf:Alt></dc:rights>");
        ASSERT_TRUE(write_text_file(sidecar_path, sidecar_packet));
        ExecutePreparedTransferSnapshotOptions options
            = snapshot_options(fallback_base,
                               XmpExistingSidecarPrecedence::SourceWins);
        options.prepare.xmp_merge_standard_lang_alt = true;
        const ExecutePreparedTransferFileResult result
            = execute_prepared_transfer_snapshot(fallback_snapshot, options);
        ASSERT_EQ(result.prepared.prepare.status, TransferStatus::Ok)
            << result.prepared.prepare.message;
        MetaStore output;
        ASSERT_TRUE(decode_bundle_xmp(result.prepared.bundle, &output));
        expect_text(output, kDcSchema, "title[@xml:lang=x-default]",
                    "source-scalar");
        expect_missing(output, kDcSchema, "title[@xml:lang=fr-FR]");
        expect_missing(output, kDcSchema, "description[@xml:lang=fr-FR]");
        expect_missing(output, kDcSchema, "rights[@xml:lang=fr-FR]");
    }

    TEST(XmpProviderPrecedence, DefaultProfileSelectsCompleteStandardLists)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "Expat is required for XMP packet readback.";
#endif
        TestDirectory directory;
        ASSERT_TRUE(directory.valid());
        const auto source  = directory.file("publishers.png");
        const auto sidecar = directory.file("publishers.xmp");
        ASSERT_TRUE(write_bytes_file(
            source, make_png_with_xmp(make_packet(
                        "<dc:publisher><rdf:Bag><rdf:li>one</rdf:li>"
                        "<rdf:li>one</rdf:li></rdf:Bag></dc:publisher>"))));
        ASSERT_TRUE(write_text_file(
            sidecar,
            make_packet(
                "<dc:publisher><rdf:Bag><rdf:li>two</rdf:li></rdf:Bag></dc:publisher>"
                "<dc:contributor><rdf:Bag><rdf:li>other</rdf:li></rdf:Bag></dc:contributor>")));
        for (const bool prefer_source : { false, true }) {
            SCOPED_TRACE(prefer_source);
            auto options
                = file_options(source,
                               prefer_source
                                   ? XmpExistingSidecarPrecedence::SourceWins
                                   : XmpExistingSidecarPrecedence::SidecarWins);
            options.preserve_custom_xmp_structures = false;
            options.prepare.xmp_existing_namespace_policy
                = XmpExistingNamespacePolicy::KnownPortableOnly;
            const auto result
                = prepare_metadata_for_target_file(source.string().c_str(),
                                                   options);
            ASSERT_EQ(result.prepare.status, TransferStatus::Ok)
                << result.prepare.message;
            MetaStore output;
            ASSERT_TRUE(decode_bundle_xmp(result.bundle, &output));
            expect_text(output, kDcSchema, "publisher[1]",
                        prefer_source ? "one" : "two");
            if (prefer_source)
                expect_text(output, kDcSchema, "publisher[2]", "one");
            else
                expect_missing(output, kDcSchema, "publisher[2]");
            expect_missing(output, kDcSchema, "publisher[3]");
            expect_text(output, kDcSchema, "contributor[1]", "other");
        }
    }

    TEST(XmpProviderPrecedence, StandardLangAltMergesFourProviderLocalRoots)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "Expat is required for structured XMP providers.";
#endif
        TestDirectory directory;
        ASSERT_TRUE(directory.valid());
        const std::filesystem::path base_path = directory.file(
            "dc-three-provider.jpg");
        const std::filesystem::path sidecar_path = directory.file(
            "dc-three-provider.xmp");
        const std::filesystem::path second_sidecar_path = directory.file(
            "dc-three-provider.jpg.xmp");
        const std::filesystem::path embedded_path = directory.file(
            "dc-three-provider.png");
        ASSERT_TRUE(
            write_text_file(sidecar_path,
                            make_packet(
                                "<dc:title><rdf:Alt>"
                                "<rdf:li xml:lang=\"fr-FR\">sidecar-fr</rdf:li>"
                                "</rdf:Alt></dc:title>")));
        ASSERT_TRUE(write_text_file(
            second_sidecar_path,
            make_packet("<dc:title><rdf:Alt>"
                        "<rdf:li xml:lang=\"fr-FR\">second-sidecar-fr</rdf:li>"
                        "<rdf:li xml:lang=\"es-ES\">sidecar-es</rdf:li>"
                        "</rdf:Alt></dc:title>")));
        ASSERT_TRUE(write_bytes_file(
            embedded_path, make_png_with_xmp(make_packet(
                               "<dc:title><rdf:Alt>"
                               "<rdf:li xml:lang=\"de-DE\">embedded-de</rdf:li>"
                               "</rdf:Alt></dc:title>"))));

        TransferSourceSnapshot snapshot;
        ASSERT_TRUE(make_standard_dc_language_snapshot(&snapshot));
        ExecutePreparedTransferSnapshotOptions options
            = snapshot_options(base_path,
                               XmpExistingSidecarPrecedence::SourceWins);
        options.xmp_existing_destination_embedded_mode
            = XmpExistingDestinationEmbeddedMode::MergeIfPresent;
        options.xmp_existing_destination_embedded_precedence
            = XmpExistingDestinationEmbeddedPrecedence::DestinationWins;
        options.xmp_existing_destination_embedded_path = embedded_path.string();
        options.prepare.xmp_merge_standard_lang_alt    = true;
        const ExecutePreparedTransferFileResult result
            = execute_prepared_transfer_snapshot(snapshot, options);
        ASSERT_EQ(result.prepared.prepare.status, TransferStatus::Ok)
            << result.prepared.prepare.message;
        ASSERT_EQ(result.prepared.xmp_existing_sidecar_status,
                  TransferStatus::Ok);
        ASSERT_EQ(result.xmp_existing_destination_embedded_status,
                  TransferStatus::Ok);
        MetaStore output;
        ASSERT_TRUE(decode_bundle_xmp(result.prepared.bundle, &output));
        expect_text(output, kDcSchema, "title[@xml:lang=en-US]", "source-en");
        expect_text(output, kDcSchema, "title[@xml:lang=fr-FR]", "sidecar-fr");
        EXPECT_FALSE(
            has_text_value(output,
                           make_xmp_property_key_view(kDcSchema,
                                                      "title[@xml:lang=fr-FR]"),
                           "second-sidecar-fr"));
        EXPECT_EQ(output
                      .find_all(
                          make_xmp_property_key_view(kDcSchema,
                                                     "title[@xml:lang=fr-FR]"))
                      .size(),
                  1U);
        expect_text(output, kDcSchema, "title[@xml:lang=es-ES]", "sidecar-es");
        expect_text(output, kDcSchema, "title[@xml:lang=de-DE]", "embedded-de");
    }

    TEST(XmpProviderPrecedence, ReadsBothSidecarsAndRejectsMalformedSecond)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "Expat is required for structured XMP providers.";
#endif
        TestDirectory directory;
        ASSERT_TRUE(directory.valid());
        const std::filesystem::path base_path   = directory.file("both.jpg");
        const std::filesystem::path first_path  = directory.file("both.xmp");
        const std::filesystem::path second_path = directory.file(
            "both.jpg.xmp");
        ASSERT_TRUE(
            write_text_file(first_path,
                            make_packet(
                                "<dc:title><rdf:Alt>"
                                "<rdf:li xml:lang=\"fr-FR\">first-fr</rdf:li>"
                                "</rdf:Alt></dc:title>")));
        ASSERT_TRUE(
            write_text_file(second_path,
                            make_packet(
                                "<dc:title><rdf:Alt>"
                                "<rdf:li xml:lang=\"de-DE\">second-de</rdf:li>"
                                "</rdf:Alt></dc:title>")));

        TransferSourceSnapshot snapshot;
        ASSERT_TRUE(make_standard_dc_language_snapshot(&snapshot));
        ExecutePreparedTransferSnapshotOptions options
            = snapshot_options(base_path,
                               XmpExistingSidecarPrecedence::SourceWins);
        options.prepare.xmp_merge_standard_lang_alt = true;
        const auto valid = execute_prepared_transfer_snapshot(snapshot,
                                                              options);
        ASSERT_EQ(valid.prepared.prepare.status, TransferStatus::Ok)
            << valid.prepared.prepare.message;
        MetaStore merged;
        ASSERT_TRUE(decode_bundle_xmp(valid.prepared.bundle, &merged));
        expect_text(merged, kDcSchema, "title[@xml:lang=fr-FR]", "first-fr");
        expect_text(merged, kDcSchema, "title[@xml:lang=de-DE]", "second-de");

        ASSERT_TRUE(write_text_file(second_path, "<x:xmpmeta><broken"));
        const auto malformed = execute_prepared_transfer_snapshot(snapshot,
                                                                  options);
        EXPECT_EQ(malformed.prepared.prepare.status, TransferStatus::Malformed)
            << malformed.prepared.prepare.message;
        EXPECT_EQ(malformed.prepared.prepare.errors, 1U);
        EXPECT_TRUE(malformed.prepared.bundle.blocks.empty());
        EXPECT_TRUE(malformed.prepared.bundle.generated_xmp_sidecar.empty());
        EXPECT_NE(malformed.prepared.xmp_existing_sidecar_message.find(
                      "decode failed"),
                  std::string::npos);
    }

    TEST(XmpProviderPrecedence,
         ExtensionlessSidecarBaseDoesNotDuplicateSameCandidatePath)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "Expat is required for structured XMP providers.";
#endif
        TestDirectory directory;
        ASSERT_TRUE(directory.valid());
        const std::filesystem::path source_path = directory.file(
            "extensionless-source.png");
        const std::filesystem::path base_path = directory.file(
            "extensionless-base");
        const std::filesystem::path sidecar_path = directory.file(
            "extensionless-base.xmp");
        const std::string sidecar_packet = make_packet(
            "<dc:subject><rdf:Bag><rdf:li>same</rdf:li>"
            "<rdf:li>same</rdf:li></rdf:Bag></dc:subject>");
        ASSERT_TRUE(
            write_bytes_file(source_path, make_png_with_xmp(make_packet(""))));
        ASSERT_TRUE(write_text_file(sidecar_path, sidecar_packet));

        PrepareTransferFileOptions options
            = file_options(base_path, XmpExistingSidecarPrecedence::SourceWins);
        const PrepareTransferFileResult result
            = prepare_metadata_for_target_file(source_path.string().c_str(),
                                               options);
        ASSERT_EQ(result.file_status, TransferFileStatus::Ok)
            << result.prepare.message;
        ASSERT_EQ(result.prepare.status, TransferStatus::Ok)
            << result.prepare.message;
        EXPECT_TRUE(result.xmp_existing_sidecar_loaded);
        EXPECT_EQ(result.xmp_existing_sidecar_path, sidecar_path.string());

        MetaStore output;
        ASSERT_TRUE(decode_bundle_xmp(result.bundle, &output));
        expect_text(output, kDcSchema, "subject[1]", "same");
        expect_text(output, kDcSchema, "subject[2]", "same");

        const std::filesystem::path control_base_path = directory.file(
            "single-candidate.jpg");
        const std::filesystem::path control_sidecar_path = directory.file(
            "single-candidate.xmp");
        ASSERT_TRUE(write_text_file(control_sidecar_path, sidecar_packet));
        PrepareTransferFileOptions control_options
            = file_options(control_base_path,
                           XmpExistingSidecarPrecedence::SourceWins);
        const PrepareTransferFileResult control
            = prepare_metadata_for_target_file(source_path.string().c_str(),
                                               control_options);
        ASSERT_EQ(control.file_status, TransferFileStatus::Ok)
            << control.prepare.message;
        ASSERT_EQ(control.prepare.status, TransferStatus::Ok)
            << control.prepare.message;
        EXPECT_EQ(result.entry_count, control.entry_count);
    }

    TEST(XmpProviderPrecedence, MalformedDestinationEmbeddedXmpFailsClosed)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "Expat is required for structured XMP providers.";
#endif
        TestDirectory directory;
        ASSERT_TRUE(directory.valid());
        const std::filesystem::path target_path = directory.file(
            "damaged-target.png");
        ASSERT_TRUE(write_bytes_file(target_path, make_png_with_xmp(make_packet(
                                                      "<dc:title><rdf:Alt>"))));

        TransferSourceSnapshot snapshot;
        ASSERT_TRUE(make_standard_dc_language_snapshot(&snapshot));
        ExecutePreparedTransferSnapshotOptions options;
        options.prepare.target_format        = TransferTargetFormat::Jpeg;
        options.prepare.include_exif_app1    = false;
        options.prepare.include_icc_app2     = false;
        options.prepare.include_iptc_app13   = false;
        options.prepare.xmp_include_existing = true;
        options.prepare.xmp_existing_namespace_policy
            = XmpExistingNamespacePolicy::PreserveCustom;
        options.preserve_custom_xmp_structures = true;
        options.edit_target_path               = target_path.string();
        options.xmp_existing_destination_embedded_mode
            = XmpExistingDestinationEmbeddedMode::MergeIfPresent;
        options.xmp_existing_destination_embedded_path = target_path.string();

        const auto result = execute_prepared_transfer_snapshot(snapshot,
                                                               options);
        EXPECT_EQ(result.xmp_existing_destination_embedded_status,
                  TransferStatus::Malformed);
        EXPECT_EQ(result.prepared.prepare.status, TransferStatus::Malformed)
            << result.prepared.prepare.message;
        EXPECT_EQ(result.prepared.prepare.errors, 1U);
        EXPECT_TRUE(result.prepared.bundle.blocks.empty());
        EXPECT_TRUE(result.prepared.bundle.generated_xmp_sidecar.empty());
    }

    TEST(XmpProviderPrecedence, ProviderStoreResourceCapsRemainCumulative)
    {
#if !defined(OPENMETA_HAS_EXPAT) || !OPENMETA_HAS_EXPAT
        GTEST_SKIP() << "Expat is required for structured XMP providers.";
#endif
        TestDirectory directory;
        ASSERT_TRUE(directory.valid());
        const std::filesystem::path source_path = directory.file(
            "resource-source.png");
        const std::filesystem::path sidecar_path = directory.file(
            "resource-source.xmp");
        const std::string source_packet = make_packet(
            "<a:SourceRoot><rdf:Bag><rdf:li>source-item</rdf:li>"
            "</rdf:Bag></a:SourceRoot>");
        const std::string sidecar_packet = make_packet(
            "<a:SidecarRoot><rdf:Seq><rdf:li>sidecar-itm</rdf:li>"
            "</rdf:Seq></a:SidecarRoot>");
        const std::vector<std::byte> png = make_png_with_xmp(source_packet);
        ASSERT_TRUE(write_bytes_file(source_path, png));
        ASSERT_TRUE(write_text_file(sidecar_path, sidecar_packet));

        size_t source_entries        = 0U;
        size_t sidecar_entries       = 0U;
        uint64_t source_arena_bytes  = 0U;
        uint64_t sidecar_arena_bytes = 0U;
        ReadTransferSourceSnapshotOptions source_read_options;
        source_read_options.preserve_custom_xmp_structures = true;
        const ReadTransferSourceSnapshotBytesResult source_shape
            = read_transfer_source_snapshot_bytes(png, source_read_options);
        ASSERT_EQ(source_shape.status, TransferStatus::Ok);
        source_entries     = source_shape.snapshot.store.entries().size();
        source_arena_bytes = source_shape.snapshot.store.arena().bytes().size();
        ASSERT_TRUE(packet_store_shape(sidecar_packet, &sidecar_entries,
                                       &sidecar_arena_bytes));
        const size_t per_provider_entry_cap = (source_entries > sidecar_entries
                                                   ? source_entries
                                                   : sidecar_entries);
        ASSERT_GT(source_entries + sidecar_entries, per_provider_entry_cap);
        ASSERT_LE(per_provider_entry_cap, static_cast<size_t>(UINT32_MAX));
        const uint64_t per_provider_arena_cap = source_arena_bytes
                                                        > sidecar_arena_bytes
                                                    ? source_arena_bytes
                                                    : sidecar_arena_bytes;
        ASSERT_GT(per_provider_arena_cap, 0U);
        ASSERT_GT(source_arena_bytes + sidecar_arena_bytes,
                  per_provider_arena_cap);

        PrepareTransferFileOptions entry_limited_options
            = file_options(source_path,
                           XmpExistingSidecarPrecedence::SourceWins);
        entry_limited_options.policy.xmp_limits.max_properties
            = static_cast<uint32_t>(per_provider_entry_cap);
        const PrepareTransferFileResult entry_limited_result
            = prepare_metadata_for_target_file(source_path.string().c_str(),
                                               entry_limited_options);
        EXPECT_EQ(entry_limited_result.file_status,
                  TransferFileStatus::ReadFailed);
        EXPECT_EQ(entry_limited_result.xmp_existing_sidecar_status,
                  TransferStatus::LimitExceeded);
        EXPECT_FALSE(entry_limited_result.xmp_existing_sidecar_loaded);
        EXPECT_EQ(entry_limited_result.prepare.status,
                  TransferStatus::LimitExceeded)
            << entry_limited_result.prepare.message;
        EXPECT_TRUE(entry_limited_result.bundle.blocks.empty());
        EXPECT_TRUE(entry_limited_result.bundle.generated_xmp_sidecar.empty());

        PrepareTransferFileOptions arena_limited_options
            = file_options(source_path,
                           XmpExistingSidecarPrecedence::SourceWins);
        arena_limited_options.policy.xmp_limits.max_arena_bytes
            = per_provider_arena_cap;
        const PrepareTransferFileResult arena_limited_result
            = prepare_metadata_for_target_file(source_path.string().c_str(),
                                               arena_limited_options);
        EXPECT_EQ(arena_limited_result.file_status,
                  TransferFileStatus::ReadFailed);
        EXPECT_EQ(arena_limited_result.xmp_existing_sidecar_status,
                  TransferStatus::LimitExceeded);
        EXPECT_FALSE(arena_limited_result.xmp_existing_sidecar_loaded);
        EXPECT_EQ(arena_limited_result.prepare.status,
                  TransferStatus::LimitExceeded)
            << arena_limited_result.prepare.message;
        EXPECT_TRUE(arena_limited_result.bundle.blocks.empty());
        EXPECT_TRUE(arena_limited_result.bundle.generated_xmp_sidecar.empty());
    }

}  // namespace
}  // namespace openmeta
