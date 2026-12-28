// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "openmeta/meta_store.h"

namespace openmeta::detail {

// Copy all arena-backed fields into a distinct, unpublished store. A failed
// copy may have appended bytes to dst. Discard the candidate on failure.
bool
copy_entry_to_arena(const Entry& entry, const ByteArena& src, ByteArena& dst,
                    Entry* copied) noexcept;

}  // namespace openmeta::detail
