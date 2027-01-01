// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace openmeta::detail {

// Half-open byte ranges in the original UTF-8 packet, in document order.
// Each entry covers one compact attribute or one complete child element.
struct JpegXmpProperty final {
    std::string uri;
    std::string local;
    uint32_t begin = 0U;
    uint32_t end   = 0U;
};

struct JpegXmpDescription final {
    uint32_t begin       = 0U;
    uint32_t open_end    = 0U;
    uint32_t close_begin = 0U;
    uint32_t end         = 0U;
    uint32_t first       = 0U;
    uint32_t count       = 0U;
};

struct JpegXmpLayout final {
    std::vector<JpegXmpProperty> properties;
    std::vector<JpegXmpDescription> descriptions;
    std::string about;
    uint32_t rdf_close = 0U;
    // Comments and other markup outside the selected property ranges
    // would be lost if the last edit removed the enclosing packet.
    bool has_other_markup = false;
};

bool
index_jpeg_xmp_packet(std::span<const std::byte> packet,
                      JpegXmpLayout* out) noexcept;

}  // namespace openmeta::detail
