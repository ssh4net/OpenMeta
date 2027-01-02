// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "openmeta/container_scan.h"
#include "openmeta/meta_store.h"

namespace openmeta::exif_internal {

// One-based, store-local identity of a TIFF root and its direct ExifIFD.
// The directories keep distinct origin blocks. Zero denotes no known link.
inline BlockInfo
primary_exif_info(BlockId root) noexcept
{
    return { static_cast<uint32_t>(ContainerFormat::Tiff),
             static_cast<uint32_t>(ContainerBlockKind::Exif), root + 1U };
}

inline bool
primary_exif_link(const MetaStore& store, BlockId root, BlockId child) noexcept
{
    if (child <= root || child >= store.block_count())
        return false;
    const BlockInfo expected = primary_exif_info(root);
    const BlockInfo& parent  = store.block_info(root);
    const BlockInfo& sub     = store.block_info(child);
    return parent.format == expected.format
           && parent.container == expected.container && parent.id == expected.id
           && sub.format == expected.format
           && sub.container == expected.container && sub.id == expected.id;
}

}  // namespace openmeta::exif_internal
