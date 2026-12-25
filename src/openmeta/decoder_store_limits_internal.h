// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "openmeta/meta_store.h"

#include <cstdint>

namespace openmeta::decoder_store_limits_internal {

inline constexpr uint32_t kDefaultMaxTotalEntries = 200000U;
inline constexpr uint64_t kDefaultMaxArenaBytes   = 64ULL * 1024ULL * 1024ULL;

inline uint32_t
effective_max_total_entries(uint32_t requested) noexcept
{
    return requested == 0U ? kDefaultMaxTotalEntries : requested;
}

inline uint64_t
effective_max_arena_bytes(uint64_t requested) noexcept
{
    return requested == 0U ? kDefaultMaxArenaBytes : requested;
}

inline uint32_t
min_max_total_entries(uint32_t left, uint32_t right) noexcept
{
    const uint32_t effective_left  = effective_max_total_entries(left);
    const uint32_t effective_right = effective_max_total_entries(right);
    return effective_left < effective_right ? effective_left : effective_right;
}

inline uint64_t
min_max_arena_bytes(uint64_t left, uint64_t right) noexcept
{
    const uint64_t effective_left  = effective_max_arena_bytes(left);
    const uint64_t effective_right = effective_max_arena_bytes(right);
    return effective_left < effective_right ? effective_left : effective_right;
}

inline bool
constrain_store(MetaStore& store, uint32_t max_total_entries,
                uint64_t max_arena_bytes) noexcept
{
    store.constrain_resources(effective_max_total_entries(max_total_entries),
                              effective_max_arena_bytes(max_arena_bytes));
    return !store.resource_limit_exceeded();
}

}  // namespace openmeta::decoder_store_limits_internal
