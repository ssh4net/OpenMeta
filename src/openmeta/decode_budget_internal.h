// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "openmeta/container_payload.h"
#include "openmeta/jumbf_decode.h"
#include "openmeta/photoshop_irb_decode.h"
#include "xmp_packet_read_internal.h"

#include <algorithm>
#include <array>
#include <memory>
#include <new>

namespace openmeta::detail {

inline uint32_t
block_limit(const PayloadLimits& limits) noexcept
{
    return limits.max_container_blocks == 0U
               ? kMaxContainerBlocks
               : std::min(limits.max_container_blocks, kMaxContainerBlocks);
}

/// One instance per operation, shared by all its payloads and retries.
struct DecodeBudget final {
    explicit DecodeBudget(const PayloadLimits& limits) noexcept
        : work_left(limits.max_total_decode_work_bytes != 0U
                        ? limits.max_total_decode_work_bytes
                        : PayloadLimits {}.max_total_decode_work_bytes)
        , inflate_left(limits.max_total_decompressed_bytes != 0U
                           ? limits.max_total_decompressed_bytes
                           : PayloadLimits {}.max_total_decompressed_bytes)
    {
    }

    uint64_t work_left;
    uint64_t inflate_left;
    uint64_t work_bytes               = 0U;
    uint64_t inflated_bytes           = 0U;
    uint64_t semantic_work_used       = 0U;
    uint64_t cbor_key_path_bytes_used = 0U;
    bool stopped                      = false;

    uint64_t allowance(uint64_t requested) const noexcept
    {
        return std::min(work_left,
                        requested != 0U
                            ? requested
                            : PayloadLimits {}.max_total_decode_work_bytes);
    }

    bool charge(uint64_t bytes) noexcept
    {
        if (stopped || bytes > work_left) {
            stopped = true;
            return false;
        }
        work_left -= bytes;
        work_bytes += bytes;
        return true;
    }

    bool prepare(const ContainerBlockRef& block, size_t block_count,
                 PayloadOptions* options) noexcept
    {
        if ((block.part_count > 1U
             || block.chunking == BlockChunking::JpegXmpExtendedGuidOffset)
            && (block_count > kMaxContainerBlocks
                || !charge(block_count * sizeof(ContainerBlockRef)))) {
            stopped = true;
            return false;
        }
        if (!options->decompress
            || block.compression == BlockCompression::None) {
            return !stopped;
        }
        if (!charge(block.data_size) || work_left == 0U || inflate_left == 0U) {
            stopped = true;
            return false;
        }
        options->limits.max_total_decode_work_bytes  = work_left;
        options->limits.max_total_decompressed_bytes = inflate_left;
        return true;
    }

    bool finish(const ContainerBlockRef& block, const PayloadOptions& options,
                const PayloadResult& result) noexcept
    {
        if (options.decompress && block.compression != BlockCompression::None) {
            // Include discarded bytes on a truncated measurement and output
            // produced before a stream error. The decoder can probe one byte
            // past its cap to tell an exact fit from an oversized payload.
            const uint64_t used = std::min(result.needed, inflate_left);
            inflate_left -= used;
            inflated_bytes += used;
            if (!charge(used) || used != result.needed) {
                stopped = true;
            }
        } else if (block.part_count > 1U
                   || block.chunking == BlockChunking::GifSubBlocks
                   || block.chunking
                          == BlockChunking::JpegXmpExtendedGuidOffset) {
            (void)charge(result.written);
        }
        if (result.status == PayloadStatus::LimitExceeded) {
            stopped = true;
        }
        return !stopped;
    }
};


// Use both the per-packet and whole-read allowance. Never forward a
// depleted allowance to a decoder where zero restores the default.
inline XmpPacketReadState::Match
observe_xmp_packet(XmpPacketReadState& packets, const ByteArena& arena,
                   std::span<const std::byte> data, bool scratch,
                   XmpDecodeOptions& options, XmpDecodeResult& xmp,
                   DecodeBudget& budget) noexcept
{
    using Match           = XmpPacketReadState::Match;
    uint64_t& left        = options.limits.max_total_decode_work_bytes;
    const uint64_t before = left;
    const uint64_t cap    = options.limits.max_input_bytes;
    const auto match      = cap && data.size() > cap
                                ? Match::Limit
                                : packets.observe(arena, data, left, {}, scratch);
    xmp.decode_work_bytes += before - left;
    if (!budget.charge(before - left) || match == Match::Limit
        || (match == Match::First && !left)) {
        budget.stopped = true;
        xmp.status     = XmpDecodeStatus::LimitExceeded;
        return Match::Limit;
    }
    return match;
}

// A zero limit in the standalone decoder means "use the default". Do not
// pass a depleted reader budget to it as a fresh zero-valued allowance.
inline JumbfDecodeResult
decode_jumbf_with_remaining(std::span<const std::byte> bytes, MetaStore& store,
                            JumbfDecodeOptions options, uint64_t used,
                            uint64_t path_bytes_used) noexcept
{
    uint64_t& limit = options.limits.max_semantic_work;
    if (limit == 0U)
        limit = JumbfDecodeLimits::kDefaultMaxSemanticWork;
    uint64_t& paths = options.limits.max_total_cbor_key_path_bytes;
    if (paths == 0U)
        paths = JumbfDecodeLimits {}.max_total_cbor_key_path_bytes;
    if (used >= limit || path_bytes_used >= paths) {
        JumbfDecodeResult result;
        result.status = JumbfDecodeStatus::LimitExceeded;
        return result;
    }
    limit -= used;
    paths -= path_bytes_used;
    return decode_jumbf_payload(bytes, store, EntryFlags::None, options);
}

inline PhotoshopIrbDecodeResult
decode_irb_with_remaining(std::span<const std::byte> bytes, MetaStore& store,
                          PhotoshopIrbDecodeOptions options,
                          uint64_t remaining_xmp_work,
                          XmpPacketReadState* packets = nullptr) noexcept
{
    if (remaining_xmp_work == 0U) {
        PhotoshopIrbDecodeResult result;
        result.status = PhotoshopIrbDecodeStatus::LimitExceeded;
        return result;
    }
    uint64_t& limit = options.xmp.limits.max_total_decode_work_bytes;
    if (limit == 0U)
        limit = PayloadLimits {}.max_total_decode_work_bytes;
    const uint64_t used = packets ? packets->irb_work_used : 0U;
    // A depleted allowance must not be interpreted as a fresh default by
    // the standalone decoder. Non-XMP resources remain available.
    limit = used < limit ? std::min(remaining_xmp_work, limit - used) : 0U;
    const auto result = decode_photoshop_irb_tracked(bytes, store, options,
                                                     packets);
    if (packets)
        packets->irb_work_used += result.xmp_decode_work_bytes;
    return result;
}


inline bool
consumed_brob(uint32_t type) noexcept
{
    return type == 0x45786966U      // Exif
           || type == 0x786D6C20U   // xml
           || type == 0x6A756D62U   // jumb
           || type == 0x63327061U;  // c2pa
}


inline bool
has_tiff_order(std::span<const std::byte> data, uint64_t offset) noexcept
{
    return offset < data.size() && data.size() - offset >= 4U
           && ((data[offset] == std::byte { 'I' }
                && data[offset + 1U] == std::byte { 'I' })
               || (data[offset] == std::byte { 'M' }
                   && data[offset + 1U] == std::byte { 'M' }));
}

// Apply the same Exif offset convention as uncompressed boxes. Older
// producers also use an absolute offset including the four-byte field.
inline bool
unpack_brob(ContainerBlockRef* block, std::span<const std::byte>* data) noexcept
{
    if (block->aux_u32 == 0x45786966U) {  // Exif
        block->kind = ContainerBlockKind::Exif;
        if (data->size() < 4U)
            return false;
        uint64_t offset = 0U;
        for (size_t i = 0U; i < 4U; ++i) {
            offset = (offset << 8U) | static_cast<uint8_t>((*data)[i]);
        }
        if (has_tiff_order(*data, 4U + offset)) {
            offset += 4U;
        } else if (offset < 4U || !has_tiff_order(*data, offset)) {
            return false;
        }
        *data = data->subspan(static_cast<size_t>(offset));
    } else if (block->aux_u32 == 0x786D6C20U) {
        block->kind = ContainerBlockKind::Xmp;
    } else if (block->aux_u32 == 0x6A756D62U || block->aux_u32 == 0x63327061U) {
        block->kind = ContainerBlockKind::Jumbf;
    } else {
        return false;
    }
    block->compression = BlockCompression::None;
    return true;
}

/// Logical BMFF items may map to exactly the same physical metadata. Keep
/// every descriptor in file order, but decode only the first copy of a range.
struct RepeatedItems final {
    std::array<uint64_t, kMaxContainerBlocks / 64U> skipped {};

    struct RangeOrder final {
        std::span<const ContainerBlockRef> blocks;

        bool operator()(uint32_t a, uint32_t b) const noexcept
        {
            const ContainerBlockRef& x = blocks[a];
            const ContainerBlockRef& y = blocks[b];
            if (x.data_offset != y.data_offset)
                return x.data_offset < y.data_offset;
            if (x.data_size != y.data_size)
                return x.data_size < y.data_size;
            if (x.kind != y.kind)
                return x.kind < y.kind;
            if (x.id != y.id)
                return x.id < y.id;
            if (x.format != y.format)
                return x.format < y.format;
            return a < b;
        }
    };

    bool index(std::span<const ContainerBlockRef> blocks,
               std::span<uint32_t> scratch) noexcept
    {
        if (blocks.size() > kMaxContainerBlocks)
            return false;
        if (blocks.size() < 2U)
            return true;
        const ContainerFormat format = blocks.front().format;
        if (format != ContainerFormat::Heif && format != ContainerFormat::Avif
            && format != ContainerFormat::Cr3) {
            return true;
        }
        std::unique_ptr<uint32_t[]> owned;
        if (scratch.size() < blocks.size()) {
            owned.reset(new (std::nothrow) uint32_t[blocks.size()]);
            if (!owned)
                return false;
            scratch = { owned.get(), blocks.size() };
        }
        uint32_t n = 0U;
        for (uint32_t i = 0; i < blocks.size(); ++i) {
            if (blocks[i].part_count <= 1U)
                scratch[n++] = i;
        }
        const auto order = scratch.first(n);
        std::sort(order.begin(), order.end(), RangeOrder { blocks });
        for (uint32_t i = 1U; i < n; ++i) {
            const ContainerBlockRef& a = blocks[order[i - 1U]];
            const ContainerBlockRef& b = blocks[order[i]];
            if (a.data_offset == b.data_offset && a.data_size == b.data_size
                && a.kind == b.kind && a.id == b.id && a.format == b.format) {
                skipped[order[i] / 64U] |= uint64_t { 1U } << (order[i] % 64U);
            }
        }
        return true;
    }

    bool contains(uint32_t index) const noexcept
    {
        return (skipped[index / 64U] & (uint64_t { 1U } << (index % 64U)))
               != 0U;
    }
};

}  // namespace openmeta::detail
