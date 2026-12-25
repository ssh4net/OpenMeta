// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "jpeg_xmp_guid_internal.h"

#include "openmeta/container_scan.h"
#include "openmeta/xmp_decode.h"

#include <cstdint>
#include <span>

namespace openmeta::detail {

struct JpegXmpLink final {
    JpegXmpGuid guid {};
    bool present   = false;
    bool valid     = false;
    bool duplicate = false;
};

uint64_t
jpeg_xmp_guid_group(const JpegXmpGuid& guid) noexcept;

bool
jpeg_xmp_extension_chunk_header(std::span<const std::byte> prefix,
                                JpegXmpGuid* guid, uint32_t* full_length,
                                uint32_t* chunk_offset) noexcept;

bool
jpeg_xmp_extension_chunk_fields_match(const ContainerBlockRef& block,
                                      const JpegXmpGuid& guid,
                                      uint32_t full_length,
                                      uint32_t chunk_offset) noexcept;

XmpDecodeResult
decode_jpeg_xmp_main_packet(std::span<const std::byte> packet, MetaStore& store,
                            EntryFlags flags, const XmpDecodeOptions& options,
                            JpegXmpLink* link) noexcept;

XmpDecodeResult
decode_jpeg_xmp_extension_packet(std::span<const std::byte> packet,
                                 MetaStore& store, EntryFlags flags,
                                 const XmpDecodeOptions& options) noexcept;

}  // namespace openmeta::detail
