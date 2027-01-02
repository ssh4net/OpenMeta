// SPDX-License-Identifier: Apache-2.0

#include "metadata_create_only_internal.h"

#include "jpeg_xmp_layout_internal.h"
#include "jpeg_xmp_read_internal.h"
#include "jpeg_xmp_split_internal.h"
#include "meta_edit_internal.h"
#include "meta_store_resource_internal.h"
#include "metadata_named_editing_internal.h"
#include "psd_edit_internal.h"
#include "transfer_xmp_internal.h"
#include "xmp_projection_internal.h"

#include "openmeta/container_payload.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace openmeta::detail {
namespace {

    using Bytes = std::span<const std::byte>;
    using Root  = std::pair<std::string_view, std::string_view>;
    constexpr Root kLink { "http://ns.adobe.com/xmp/note/", "HasExtendedXMP" };

    // Names borrow the packet layout, request, or live store, never a
    // temporary serializer buffer. Keep an entire structured root together.
    static Root root_of(const MetaKeyView& key) noexcept
    {
        const auto& prop = key.data.xmp_property;
        const auto path  = prop.property_path;
        return { prop.schema_ns, path.substr(0, path.find_first_of("/[")) };
    }

    static Root root_of(const JpegXmpProperty& prop) noexcept
    {
        return { prop.uri, prop.local };
    }

    static bool contains(std::span<const Root> sorted, Root name) noexcept
    {
        return std::binary_search(sorted.begin(), sorted.end(), name);
    }

    struct Packet final {
        Bytes bytes;
        JpegXmpLayout layout;
        std::vector<Root> selected;
        std::string replacement;
    };

    struct Packets final {
        Packet main;
        Packet extension;
        std::vector<ContainerBlockRef> chunks;
        std::vector<std::byte> assembled;
        JpegXmpGuid guid {};
        uint32_t guid_begin = 0U;
    };

    static Bytes app1_body(Bytes input, const ContainerBlockRef& block) noexcept
    {
        if (block.format != ContainerFormat::Jpeg || block.id != 0xFFE1U
            || block.outer_size < 4U || block.outer_offset > input.size()
            || block.outer_size > input.size() - block.outer_offset)
            return {};
        return input.subspan(static_cast<size_t>(block.outer_offset) + 4U,
                             static_cast<size_t>(block.outer_size) - 4U);
    }

    static Bytes jp2_packet(Bytes input,
                            const ContainerBlockRef& block) noexcept
    {
        if (block.format != ContainerFormat::Jp2
            || block.kind != ContainerBlockKind::Xmp
            || block.data_offset > input.size()
            || block.data_size > input.size() - block.data_offset)
            return {};
        return input.subspan(static_cast<size_t>(block.data_offset),
                             static_cast<size_t>(block.data_size));
    }

    // A PSD exposes the whole resource section and selected nested
    // carriers. Only the section owns the physical XMP resource.
    static Bytes
    psd_packet(Bytes input,
               std::span<const TransferSourceRawCarrier> carriers) noexcept
    {
        const TransferSourceRawCarrier* parent = nullptr;
        for (const auto& carrier : carriers) {
            if (carrier.semantic_kind == TransferBlockKind::Xmp
                || carrier.block.kind == ContainerBlockKind::Xmp
                || carrier.block.kind == ContainerBlockKind::XmpExtended
                || (carrier.block.kind == ContainerBlockKind::PhotoshopIrB
                    && carrier.semantic_kind != TransferBlockKind::PhotoshopIrb))
                return {};
            if (carrier.semantic_kind != TransferBlockKind::PhotoshopIrb)
                continue;
            if (parent)
                return {};
            parent = &carrier;
        }
        if (!parent || !parent->payload_preserved)
            return {};
        const auto& block = parent->block;
        if (block.format != ContainerFormat::Psd
            || block.kind != ContainerBlockKind::PhotoshopIrB
            || block.id != 0x3842494dU || block.outer_size < 4U
            || block.outer_offset > input.size()
            || block.outer_size > input.size() - block.outer_offset
            || block.data_offset != block.outer_offset + 4U
            || block.data_size != block.outer_size - 4U
            || static_cast<uint64_t>(parent->payload.size()) != block.data_size)
            return {};
        const Bytes resources
            = input.subspan(static_cast<size_t>(block.data_offset),
                            static_cast<size_t>(block.data_size));
        if (!std::equal(resources.begin(), resources.end(),
                        parent->payload.begin(), parent->payload.end()))
            return {};
        return psd_edit_internal::unique_xmp_payload(resources);
    }

    // Account for every physical carrier. The JPEG reader validates a
    // linked group but can ignore other groups that a rewrite would erase.
    static bool collect_packets(Bytes input,
                                const TransferSourceSnapshot& source,
                                TransferTargetFormat target,
                                Packets* pair) noexcept
    {
        if (target == TransferTargetFormat::Psd) {
            pair->main.bytes = psd_packet(input, source.raw_carriers);
            return !pair->main.bytes.empty()
                   && index_jpeg_xmp_packet(pair->main.bytes,
                                            &pair->main.layout);
        }
        constexpr char standard[] = "http://ns.adobe.com/xap/1.0/";
        uint64_t size             = 0U;
        for (const auto& carrier : source.raw_carriers) {
            if (carrier.semantic_kind != TransferBlockKind::Xmp)
                continue;
            const auto& block = carrier.block;
            if (!carrier.payload_preserved || !block.data_size)
                return false;
            if (target == TransferTargetFormat::Jp2) {
                if (!pair->main.bytes.empty())
                    return false;
                pair->main.bytes = jp2_packet(input, block);
                if (pair->main.bytes.empty())
                    return false;
                continue;
            }
            const Bytes body  = app1_body(input, block);
            if (body.empty() || target != TransferTargetFormat::Jpeg)
                return false;
            if (block.kind == ContainerBlockKind::Xmp) {
                if (!pair->main.bytes.empty()
                    || body.size() != sizeof(standard) + block.data_size
                    || std::memcmp(body.data(), standard, sizeof(standard))
                           != 0)
                    return false;
                pair->main.bytes = body.subspan(sizeof(standard));
                continue;
            }
            JpegXmpGuid guid {};
            uint32_t length = 0U;
            uint32_t offset = 0U;
            if (block.kind != ContainerBlockKind::XmpExtended
                || !jpeg_xmp_extension_chunk_header(
                    input.subspan(static_cast<size_t>(block.outer_offset),
                                  static_cast<size_t>(block.outer_size)),
                    &guid, &length, &offset)
                || !jpeg_xmp_extension_chunk_fields_match(block, guid, length,
                                                          offset)
                || (!pair->chunks.empty()
                    && (guid != pair->guid
                        || length != pair->chunks.front().logical_size))
                || length > kMaxJpegExtendedXmpBytes
                || block.data_size > kMaxJpegExtendedXmpBytes - size
                || pair->chunks.size() >= PayloadLimits {}.max_parts)
                return false;
            size += block.data_size;
            pair->guid = guid;
            pair->chunks.push_back(block);
        }
        if (pair->main.bytes.empty()
            || !index_jpeg_xmp_packet(pair->main.bytes, &pair->main.layout))
            return false;
        if (pair->chunks.empty())
            return true;
        if (size != pair->chunks.front().logical_size)
            return false;
        pair->assembled.resize(static_cast<size_t>(size));
        std::vector<uint32_t> scratch(pair->chunks.size());
        const auto extracted = extract_payload(input, pair->chunks, 0U,
                                               pair->assembled, scratch, {});
        if (extracted.status != PayloadStatus::Ok || extracted.written != size)
            return false;
        pair->extension.bytes = pair->assembled;
        return index_jpeg_xmp_packet(pair->extension.bytes,
                                     &pair->extension.layout)
               && !pair->extension.layout.properties.empty()
               && pair->main.layout.about == pair->extension.layout.about;
    }

    // The link may be a compact attribute or a property element. Only
    // replace a literal identifier in the indexed value, never another
    // occurrence in an unrelated property, comment or namespace.
    static bool locate_link(const JpegXmpProperty& prop, Packets* pair) noexcept
    {
        const Bytes bytes = pair->main.bytes.subspan(prop.begin,
                                                     prop.end - prop.begin);
        const std::string_view raw(reinterpret_cast<const char*>(bytes.data()),
                                   bytes.size());
        const bool element = raw.starts_with('<');
        const auto end     = element ? raw.rfind("</") : raw.size() - 1U;
        if (end == raw.npos || end <= pair->guid.size())
            return false;
        const auto begin = end - pair->guid.size();
        if (raw[begin - 1U] != (element ? '>' : raw.back())
            || raw.substr(begin, pair->guid.size())
                   != std::string_view(pair->guid.data(), pair->guid.size()))
            return false;
        pair->guid_begin = prop.begin + static_cast<uint32_t>(begin);
        return true;
    }

    static bool
    select_roots(const MetaStore& original,
                 std::span<const MetadataTypedEditingOperation> operations,
                 Packets* pair) noexcept
    {
        std::vector<Root> physical;
        for (const auto& prop : pair->extension.layout.properties) {
            if (root_of(prop) == kLink)
                return false;
            physical.push_back(root_of(prop));
        }
        std::sort(physical.begin(), physical.end());
        std::vector<Root> selected;
        for (const auto& op : operations) {
            if (op.entry.key.kind != MetaKeyKind::XmpProperty)
                continue;
            const Root name = root_of(op.entry.key);
            if (name == kLink || name.second.empty()
                || (image_bound_xmp(name.first, name.second)
                    && !creation_region(name.first, name.second)))
                return false;
            selected.push_back(name);
        }
        std::sort(selected.begin(), selected.end());
        selected.erase(std::unique(selected.begin(), selected.end()),
                       selected.end());
        if (selected.empty())
            return false;
        for (const Root& name : selected) {
            auto& target = contains(physical, name) ? pair->extension
                                                    : pair->main;
            target.selected.push_back(name);
        }
        for (const auto& prop : pair->main.layout.properties) {
            if (root_of(prop) == kLink
                && (pair->chunks.empty() || !locate_link(prop, pair)))
                return false;
            physical.push_back(root_of(prop));
        }
        std::sort(physical.begin(), physical.end());
        if ((!pair->chunks.empty() && !pair->guid_begin)
            || std::adjacent_find(physical.begin(), physical.end())
                   != physical.end())
            return false;

        // A vacant-looking key can still have an XML representation that
        // the logical reader cannot describe. Never overwrite it on creation.
        std::vector<uint8_t> decoded(selected.size(), 0U);
        for (const auto& entry : original.entries()) {
            if (entry.key.kind != MetaKeyKind::XmpProperty)
                continue;
            const Root name = root_of(
                named_key_view(entry.key, original.arena()));
            const auto pos = std::lower_bound(selected.begin(), selected.end(),
                                              name);
            if (pos != selected.end() && *pos == name)
                decoded[static_cast<size_t>(pos - selected.begin())] = 1U;
        }
        for (size_t i = 0U; i < selected.size(); ++i)
            if (contains(physical, selected[i]) != (decoded[i] != 0U))
                return false;
        return true;
    }

    static TransferStatus
    render_selected(const MetaStore& merged,
                    std::span<const XmpNamespacePrefix> prefixes,
                    Packet* packet) noexcept
    {
        if (packet->selected.empty())
            return TransferStatus::Ok;
        MetaStore subset;
        MetaStoreResourceAccess::inherit(merged, subset);
        constexpr XmpDecodeLimits limits;
        subset.constrain_resources(limits.max_properties,
                                   limits.max_arena_bytes);
        const BlockId block = subset.add_block({});
        bool have_fields    = false;
        for (const auto& entry : merged.entries()) {
            if (entry.key.kind != MetaKeyKind::XmpProperty
                || any(entry.flags, EntryFlags::Deleted))
                continue;
            const auto name = root_of(
                named_key_view(entry.key, merged.arena()));
            const bool subject = xmp_rdf_subject(name.first, name.second);
            if (!subject && !contains(packet->selected, name))
                continue;
            have_fields |= !subject;
            Entry copy;
            if (block == kInvalidBlockId || !subset.check_entry_capacity()
                || !copy_entry_to_arena(entry, merged.arena(), subset.arena(),
                                        &copy))
                return TransferStatus::LimitExceeded;
            copy.origin.block          = block;
            copy.origin.order_in_block = static_cast<uint32_t>(
                subset.entries().size());
            if (subset.add_entry(copy) == kInvalidEntryId)
                return TransferStatus::LimitExceeded;
        }
        if (!have_fields)
            return TransferStatus::Ok;
        subset.finalize();
        XmpSidecarRequest request;
        request.format               = XmpSidecarFormat::Portable;
        request.include_exif         = false;
        request.include_iptc         = false;
        request.include_existing_xmp = true;
        request.portable_existing_namespace_policy
            = XmpExistingNamespacePolicy::PreserveCustom;
        request.portable_existing_standard_namespace_policy
            = XmpExistingStandardNamespacePolicy::PreserveAll;
        request.portable_profile = xmp_profile_for_existing_names(subset);
        request.portable_preferred_prefixes.assign(prefixes.begin(),
                                                   prefixes.end());
        request.limits.max_output_bytes = kMaxJpegExtendedXmpBytes;
        std::vector<std::byte> portable;
        std::vector<ProjectionOutcome> outcomes(subset.entries().size());
        const auto result = dump_xmp_sidecar_tracked(subset, &portable, request,
                                                     outcomes);
        if (result.status == XmpDumpStatus::LimitExceeded)
            return TransferStatus::LimitExceeded;
        if (result.status != XmpDumpStatus::Ok || result.text_sanitized
            || !jpeg_xmp_description(portable, &packet->replacement))
            return TransferStatus::Unsupported;
        for (const auto outcome : outcomes)
            if (outcome != ProjectionOutcome::Emitted
                && outcome != ProjectionOutcome::Equivalent)
                return TransferStatus::Unsupported;
        return TransferStatus::Ok;
    }

    struct Cut final {
        uint32_t begin;
        uint32_t end;
    };

    struct Rewrite final {
        std::vector<Cut> cuts;
        size_t retained = 0U;
    };

    static bool whitespace(Bytes bytes) noexcept
    {
        for (const auto b : bytes)
            if (b != std::byte { ' ' } && b != std::byte { '\n' }
                && b != std::byte { '\r' } && b != std::byte { '\t' })
                return false;
        return true;
    }

    // A later replace/remove must not leave an extra empty description
    // after every edit. Retire a fully selected wrapper only if nothing
    // else (including a comment or processing instruction) is inside it.
    static Rewrite plan_rewrite(const Packet& packet, bool remove_link) noexcept
    {
        Rewrite plan;
        for (const auto& desc : packet.layout.descriptions) {
            const auto first = plan.cuts.size();
            size_t cursor    = desc.open_end;
            bool vacant      = desc.count != 0U;
            for (uint32_t i = 0; i < desc.count; ++i) {
                const auto& property = packet.layout.properties[desc.first + i];
                const auto name      = root_of(property);
                if (!contains(packet.selected, name)
                    && !(remove_link && name == kLink)) {
                    vacant = false;
                    continue;
                }
                if (property.begin >= desc.open_end) {
                    vacant &= whitespace(
                        packet.bytes.subspan(cursor, property.begin - cursor));
                    cursor = property.end;
                }
                plan.cuts.push_back({ property.begin, property.end });
            }
            // A nonempty rdf:about is itself metadata. Keep a description
            // for it even when the last property disappears.
            const bool keep_subject
                = remove_link && !packet.layout.about.empty()
                  && packet.replacement.empty()
                  && &desc == &packet.layout.descriptions.front();
            if (vacant && !keep_subject
                && whitespace(
                    packet.bytes.subspan(cursor, desc.close_begin - cursor))) {
                plan.cuts.resize(first);
                plan.cuts.push_back({ desc.begin, desc.end });
            }
        }
        plan.retained = packet.bytes.size();
        for (const auto& cut : plan.cuts)
            plan.retained -= cut.end - cut.begin;
        return plan;
    }

    static void append(std::vector<std::byte>* out, Bytes bytes) noexcept
    {
        out->insert(out->end(), bytes.begin(), bytes.end());
    }

    static void rewrite(const Packet& packet, const Rewrite& plan,
                        std::string_view extra,
                        std::vector<std::byte>* out) noexcept
    {
        out->reserve(plan.retained + packet.replacement.size() + extra.size());
        size_t cursor = 0U;
        for (const auto& cut : plan.cuts) {
            append(out, packet.bytes.subspan(cursor, cut.begin - cursor));
            cursor = cut.end;
        }
        append(out,
               packet.bytes.subspan(cursor, packet.layout.rdf_close - cursor));
        append(out, std::as_bytes(std::span(packet.replacement)));
        append(out, std::as_bytes(std::span(extra)));
        append(out, packet.bytes.subspan(packet.layout.rdf_close));
    }

    static TransferStatus
    prepare_packets(Bytes input, Packets* pair,
                    PreparedTransferBundle* bundle) noexcept
    {
        auto& main            = pair->main;
        const auto& extension = pair->extension;
        const bool vacant     = extension.selected.size()
                                == extension.layout.properties.size()
                            && extension.replacement.empty();
        Rewrite standard = plan_rewrite(main, vacant);
        if (bundle->target_format == TransferTargetFormat::Jp2
            || bundle->target_format == TransferTargetFormat::Psd) {
            if (standard.retained + main.replacement.size()
                > XmpDecodeLimits {}.max_input_bytes)
                return TransferStatus::LimitExceeded;
            // The JP2 writer wraps this block in a UUID box. The PSD
            // writer puts the same XML payload in an image resource.
            PreparedTransferBlock block;
            block.kind  = TransferBlockKind::Xmp;
            block.order = 110U;
            if (bundle->target_format == TransferTargetFormat::Jp2) {
                block.route    = "jp2:box-xml";
                block.box_type = { 'x', 'm', 'l', ' ' };
            } else {
                block.route = "psd:xmp";
            }
            rewrite(main, standard, {}, &block.payload);
            bundle->blocks.push_back(std::move(block));
            return TransferStatus::Ok;
        }
        std::string spill;
        if (standard.retained + main.replacement.size()
            > kStandardJpegXmpBytes) {
            if (pair->chunks.empty())
                return TransferStatus::LimitExceeded;
            spill = std::move(main.replacement);
            main.replacement.clear();
            if (vacant)
                standard = plan_rewrite(main, false);
        }
        if (standard.retained + main.replacement.size() > kStandardJpegXmpBytes)
            return TransferStatus::LimitExceeded;
        if (vacant && spill.empty() && extension.layout.has_other_markup)
            return TransferStatus::UnsafeData;
        JpegXmpPartition result;
        rewrite(main, standard, {}, &result.standard);
        const bool retain = extension.selected.empty() && spill.empty();
        if (!retain && (!vacant || !spill.empty())) {
            const Rewrite extended = plan_rewrite(extension, false);
            if (extended.retained + extension.replacement.size() + spill.size()
                > kMaxJpegExtendedXmpBytes)
                return TransferStatus::LimitExceeded;
            rewrite(extension, extended, spill, &result.extended);
            result.guid   = jpeg_extended_xmp_guid(result.extended);
            size_t offset = pair->guid_begin;
            for (const auto& cut : standard.cuts)
                if (cut.end <= pair->guid_begin)
                    offset -= cut.end - cut.begin;
            if (offset > result.standard.size()
                || result.guid.size() > result.standard.size() - offset
                || std::memcmp(result.standard.data() + offset,
                               pair->guid.data(), pair->guid.size()))
                return TransferStatus::UnsafeData;
            std::memcpy(result.standard.data() + offset, result.guid.data(),
                        result.guid.size());
        }
        if (!append_jpeg_xmp_packets(result, bundle))
            return TransferStatus::LimitExceeded;
        if (retain) {
            for (const auto& block : pair->chunks)
                append(&append_jpeg_xmp_block(bundle), app1_body(input, block));
        }
        return TransferStatus::Ok;
    }

}  // namespace

TransferStatus
prepare_indexed_xmp(Bytes input, const TransferSourceSnapshot& source,
                    std::span<const MetadataTypedEditingOperation> operations,
                    const MetaStore& merged,
                    std::span<const XmpNamespacePrefix> prefixes,
                    bool remove_packet, PreparedTransferBundle* bundle) noexcept
{
    if (bundle->target_format == TransferTargetFormat::Psd && remove_packet)
        return TransferStatus::UnsafeData;
    Packets pair;
    if (!collect_packets(input, source, bundle->target_format, &pair)
        || !select_roots(source.store, operations, &pair))
        return TransferStatus::UnsafeData;
    // Never remove a raw property that wasn't selected, even when the
    // logical store has no remaining fields.
    if (remove_packet)
        return !pair.main.layout.has_other_markup
                       && !pair.extension.layout.has_other_markup
                       && pair.main.selected.size()
                                  + (pair.chunks.empty() ? 0U : 1U)
                              == pair.main.layout.properties.size()
                       && pair.extension.selected.size()
                              == pair.extension.layout.properties.size()
                   ? TransferStatus::Ok
                   : TransferStatus::UnsafeData;
    for (auto* packet : { &pair.main, &pair.extension }) {
        const auto status = render_selected(merged, prefixes, packet);
        if (status != TransferStatus::Ok)
            return status;
    }
    return prepare_packets(input, &pair, bundle);
}

bool
verify_indexed_xmp(Bytes staged,
                   const ReadTransferSourceSnapshotBytesResult& after,
                   const PreparedTransferBundle& bundle,
                   bool remove_packet) noexcept
{
    // JP2 passes removal to the package writer separately. In both
    // formats only an explicit whole-packet deletion permits absent XMP.
    if (after.read.scan.status != ScanStatus::Ok
        || after.read.payload.status != PayloadStatus::Ok
        || (after.read.xmp.status != XmpDecodeStatus::Ok
            && !(remove_packet
                 && after.read.xmp.status == XmpDecodeStatus::Unsupported)))
        return false;
    if (bundle.target_format == TransferTargetFormat::Psd) {
        const Bytes packet = psd_packet(staged, after.snapshot.raw_carriers);
        if (remove_packet || packet.empty())
            return false;
        const PreparedTransferBlock* expected = nullptr;
        for (const auto& block : bundle.blocks) {
            if (block.kind != TransferBlockKind::Xmp)
                continue;
            if (expected || block.route != "psd:xmp")
                return false;
            expected = &block;
        }
        return expected && packet.size() == expected->payload.size()
               && std::equal(packet.begin(), packet.end(),
                             expected->payload.begin(),
                             expected->payload.end());
    }
    // The logical reader does not expose the link or orphan chunks. Also
    // compare the physical sequence against the exact prepared payloads.
    size_t next = 0U;
    for (const auto& carrier : after.snapshot.raw_carriers) {
        if (carrier.semantic_kind != TransferBlockKind::Xmp)
            continue;
        if (remove_packet)
            return false;
        while (next < bundle.blocks.size()
               && bundle.blocks[next].kind != TransferBlockKind::Xmp)
            ++next;
        if (next == bundle.blocks.size())
            return false;
        const Bytes actual   = bundle.target_format == TransferTargetFormat::Jp2
                                   ? jp2_packet(staged, carrier.block)
                                   : app1_body(staged, carrier.block);
        const auto& expected = bundle.blocks[next++].payload;
        if (actual.empty()
            || !std::equal(actual.begin(), actual.end(), expected.begin(),
                           expected.end()))
            return false;
    }
    for (; next < bundle.blocks.size(); ++next)
        if (bundle.blocks[next].kind == TransferBlockKind::Xmp)
            return false;
    return true;
}

}  // namespace openmeta::detail
