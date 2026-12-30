// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "openmeta/mapped_file.h"
#include "openmeta/simple_meta.h"
#include "xmp_packet_read_internal.h"

#include <algorithm>
#include <array>
#include <string>

namespace openmeta::detail {

inline std::array<std::string, 2>
xmp_sidecar_candidates(const std::string& path)
{
    std::array<std::string, 2> result;
    const size_t sep = path.find_last_of("/\\");
    const size_t dot = path.find_last_of('.');
    if (dot != std::string::npos && (sep == std::string::npos || dot > sep)) {
        result[0] = path.substr(0U, dot) + ".xmp";
        result[1] = path + ".xmp";
    } else {
        result[0] = path + ".xmp";
    }
    return result;
}

inline bool
read_limit_reached(const SimpleMetaResult& read) noexcept
{
    return read.scan.status == ScanStatus::LimitExceeded
           || read.payload.status == PayloadStatus::LimitExceeded
           || read.xmp.status == XmpDecodeStatus::LimitExceeded
           || read.exif.status == ExifDecodeStatus::LimitExceeded
           || read.jumbf.status == JumbfDecodeStatus::LimitExceeded
           || read.exr.status == ExrDecodeStatus::LimitExceeded;
}

// A complete container scan can legitimately find no XMP. Conversely a
// standalone packet has no recognized image container. In structured mode
// a present, unsupported packet is reported as malformed during decode.
inline bool
structured_xmp_read_complete(const SimpleMetaResult& read) noexcept
{
    if (read_limit_reached(read) || read.payload.status != PayloadStatus::Ok)
        return false;
    if (read.scan.status == ScanStatus::Unsupported)
        return read.xmp.status == XmpDecodeStatus::Ok;
    return read.scan.status == ScanStatus::Ok
           && (read.xmp.status == XmpDecodeStatus::Ok
               || read.xmp.status == XmpDecodeStatus::Unsupported);
}

inline uint64_t
sidecar_byte_limit(const XmpDecodeLimits& limits, uint64_t file_limit) noexcept
{
    const uint64_t packet = limits.max_input_bytes != 0U
                                ? limits.max_input_bytes
                                : XmpDecodeLimits {}.max_input_bytes;
    return file_limit != 0U ? std::min(packet, file_limit) : packet;
}

// Same precedence as an embedded packet. A successful packet takes
// precedence over Unsupported when another decoder is unavailable.
inline unsigned
sidecar_status_rank(XmpDecodeStatus status) noexcept
{
    switch (status) {
    case XmpDecodeStatus::LimitExceeded: return 4U;
    case XmpDecodeStatus::Malformed: return 3U;
    case XmpDecodeStatus::OutputTruncated: return 2U;
    case XmpDecodeStatus::Ok: return 1U;
    case XmpDecodeStatus::Unsupported: return 0U;
    }
    return 0U;
}

inline XmpDecodeResult
decode_xmp_sidecar(std::span<const std::byte> data, MetaStore& store,
                   const SimpleMetaDecodeOptions& options,
                   SimpleMetaResult& read, XmpPacketReadState& packets) noexcept
{
    XmpDecodeOptions xmp = options.xmp;
    const uint64_t configured
        = options.payload.limits.max_total_decode_work_bytes;
    const uint64_t budget = configured != 0U
                                ? configured
                                : PayloadLimits {}.max_total_decode_work_bytes;
    XmpDecodeResult one;
    if (read_limit_reached(read) || read.decode_work_bytes >= budget
        || store.resource_limit_exceeded()) {
        one.status = XmpDecodeStatus::LimitExceeded;
    } else {
        uint64_t& work = xmp.limits.max_total_decode_work_bytes;
        work           = std::min(budget - read.decode_work_bytes,
                        work != 0U
                                      ? work
                                      : PayloadLimits {}.max_total_decode_work_bytes);
        const uint64_t before = work;
        // The caller can unmap the sidecar immediately after this call.
        const auto match = data.size() > sidecar_byte_limit(xmp.limits, 0U)
                               ? XmpPacketReadState::Match::Limit
                               : packets.observe(store.arena(), data, work, {},
                                                 true);
        const uint64_t compared = before - work;
        if (match == XmpPacketReadState::Match::Duplicate)
            one.status = read.xmp.status;
        else if (match == XmpPacketReadState::Match::Limit || work == 0U)
            one.status = XmpDecodeStatus::LimitExceeded;
        else
            one = decode_xmp_packet(data, store, EntryFlags::None, xmp);
        one.decode_work_bytes += compared;
        read.decode_work_bytes += one.decode_work_bytes;
        read.xmp.decode_work_bytes += one.decode_work_bytes;
        read.xmp.entries_decoded += one.entries_decoded;
    }
    if (xmp.preserve_custom_structures
        && one.status == XmpDecodeStatus::Unsupported) {
        one.status = XmpDecodeStatus::Malformed;
    }
    if (sidecar_status_rank(one.status)
        > sidecar_status_rank(read.xmp.status)) {
        read.xmp.status = one.status;
    }
    return one;
}

}  // namespace openmeta::detail
