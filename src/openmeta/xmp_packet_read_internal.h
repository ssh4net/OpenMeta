// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "openmeta/container_scan.h"
#include "openmeta/photoshop_irb_decode.h"
#include "openmeta/simple_meta.h"

#include <algorithm>
#include <functional>
#include <span>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace openmeta::detail {

inline void
merge_xmp_status(XmpDecodeStatus* out, XmpDecodeStatus in,
                 bool require_supported = false) noexcept
{
    if (!out) {
        return;
    }
    if (require_supported && in == XmpDecodeStatus::Unsupported)
        in = XmpDecodeStatus::Malformed;
    if (*out == XmpDecodeStatus::LimitExceeded) {
        return;
    }
    if (in == XmpDecodeStatus::LimitExceeded) {
        *out = in;
        return;
    }
    if (*out == XmpDecodeStatus::Malformed) {
        return;
    }
    if (in == XmpDecodeStatus::Malformed) {
        *out = in;
        return;
    }
    if (*out == XmpDecodeStatus::OutputTruncated) {
        return;
    }
    if (in == XmpDecodeStatus::OutputTruncated) {
        *out = in;
        return;
    }
    // `Unsupported` means "no usable XMP in this block".
    // Promote to the best status seen across all XMP blocks.
    if (*out == XmpDecodeStatus::Ok) {
        return;
    }
    if (in == XmpDecodeStatus::Ok) {
        *out = in;
        return;
    }
    if (*out == XmpDecodeStatus::Unsupported) {
        return;
    }
    if (in == XmpDecodeStatus::Unsupported) {
        *out = in;
    }
}


// Scope is a single image read. Never retain a pointer into a growing
// metadata arena or temporary payload buffer. An IRB resource already owns
// a copy in the arena, so its offset is sufficient to compare future copies.
struct XmpPacketReadState final {
    struct Packet final {
        std::span<const std::byte> file;
        ByteSpan resource {};
        std::vector<std::byte> owned;
    };
    std::unordered_multimap<size_t, Packet> packets;
    XmpDecodeStatus irb_status = XmpDecodeStatus::Unsupported;
    bool saw_irb_packet        = false;
    uint64_t irb_work_used     = 0U;

    // Other image items and independent TIFF pages can legitimately
    // carry the same fields. Only combine providers of one primary image.
    static bool is_xmp(const ContainerBlockRef& block) noexcept
    {
        return block.kind == ContainerBlockKind::Xmp
               || (block.format == ContainerFormat::Jxl
                   && block.kind == ContainerBlockKind::CompressedMetadata
                   && block.aux_u32 == 0x786D6C20U);  // brob of xml
    }

    static bool
    multiple_providers(std::span<const ContainerBlockRef> blocks) noexcept
    {
        if (blocks.size() < 2U)
            return false;
        switch (blocks.front().format) {
        case ContainerFormat::Jpeg:
        case ContainerFormat::Psd:
        case ContainerFormat::Webp:
        case ContainerFormat::Png:
        case ContainerFormat::Jp2:
        case ContainerFormat::Jxl: break;
        default: return false;
        }
        bool provider = false;
        for (const auto& block : blocks) {
            if (is_xmp(block)
                || block.kind == ContainerBlockKind::PhotoshopIrB) {
                if (provider)
                    return true;
                provider = true;
            }
        }
        return false;
    }

    enum class Match : uint8_t { First, Duplicate, Limit };

    // Charge each complete pass before touching the packet. A hash only
    // selects candidates. No packet is suppressed without exact comparison.
    Match observe(const ByteArena& arena, std::span<const std::byte> bytes,
                  uint64_t& remaining, ByteSpan resource = {},
                  bool scratch = false) noexcept
    {
        if (bytes.empty())
            return Match::First;
        const auto charge = [&] {
            if (bytes.size() > remaining)
                return false;
            remaining -= bytes.size();
            return true;
        };
        if (!charge())
            return Match::Limit;
        const auto hash = std::hash<std::string_view> {}(
            { reinterpret_cast<const char*>(bytes.data()), bytes.size() });
        const auto [first, end] = packets.equal_range(hash);
        for (auto it = first; it != end; ++it) {
            const Packet& other = it->second;
            auto prior = other.resource.size ? arena.span(other.resource)
                                             : other.file;
            if (!other.owned.empty())
                prior = other.owned;
            if (prior.size() != bytes.size())
                continue;
            if (!charge())
                return Match::Limit;
            if (std::equal(prior.begin(), prior.end(), bytes.begin()))
                return Match::Duplicate;
        }
        Packet packet;
        if (resource.size) {
            packet.resource = resource;
        } else if (scratch) {
            if (!charge())
                return Match::Limit;
            packet.owned.assign(bytes.begin(), bytes.end());
        } else {
            packet.file = bytes;
        }
        packets.emplace(hash, std::move(packet));
        return Match::First;
    }
};

// Leave the public read and tracked sidecar paths inclusive. An editor can
// select its own carriers after the complete, budgeted container scan.
using ExcludeMetadataBlock = bool (*)(std::span<const std::byte>,
                                      const ContainerBlockRef&) noexcept;

SimpleMetaResult
simple_meta_read_growing_selected(std::span<const std::byte> file_bytes,
                                  MetaStore& store,
                                  std::vector<ContainerBlockRef>& blocks,
                                  std::vector<ExifIfdRef>& ifds,
                                  std::vector<std::byte>& payload,
                                  std::span<uint32_t> payload_scratch_indices,
                                  const SimpleMetaDecodeOptions& options,
                                  XmpPacketReadState* sidecars,
                                  ExcludeMetadataBlock exclude);

// File readers that also accept sidecars share the successful decode pass
// until the last sidecar. The input file and the returned store must stay
// alive for that interval. Normal reads keep their state inside the library.
OPENMETA_API SimpleMetaResult
simple_meta_read_growing_tracked(std::span<const std::byte> file_bytes,
                                 MetaStore& store,
                                 std::vector<ContainerBlockRef>& blocks,
                                 std::vector<ExifIfdRef>& ifds,
                                 std::vector<std::byte>& payload,
                                 std::span<uint32_t> payload_scratch_indices,
                                 const SimpleMetaDecodeOptions& options,
                                 XmpPacketReadState* sidecars);

PhotoshopIrbDecodeResult
decode_photoshop_irb_tracked(std::span<const std::byte> bytes, MetaStore& store,
                             const PhotoshopIrbDecodeOptions& options,
                             XmpPacketReadState* packets) noexcept;

}  // namespace openmeta::detail
