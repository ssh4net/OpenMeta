// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "openmeta/meta_flags.h"
#include "openmeta/meta_value.h"

#include <cstddef>
#include <cstdint>
#include <span>

namespace openmeta::detail {

inline constexpr uint16_t kLearningOptOutInTag = 0x9287U;
inline constexpr uint32_t kLearningOptOutInHardMaxSets = 64U;

enum class LearningOptOutInFailure : uint8_t {
    None,
    InvalidLimit,
    ShortData,
    OddSize,
    SetCount,
    PayloadSize,
    DefaultUsage,
    InvalidSetting,
    DuplicateUsage,
    ValueType,
    LengthMismatch,
};

inline uint16_t learning_opt_out_in_u16(std::span<const std::byte> bytes,
                                        size_t offset,
                                        bool little) noexcept
{
    const uint16_t first = std::to_integer<uint8_t>(bytes[offset]);
    const uint16_t second = std::to_integer<uint8_t>(bytes[offset + 1U]);
    return little ? static_cast<uint16_t>(first | (second << 8U))
                  : static_cast<uint16_t>((first << 8U) | second);
}

inline LearningOptOutInFailure
learning_opt_out_in_bytes_failure(std::span<const std::byte> bytes, bool little,
                                  uint32_t max_sets
                                  = kLearningOptOutInHardMaxSets) noexcept
{
    if (max_sets == 0U || max_sets > kLearningOptOutInHardMaxSets)
        return LearningOptOutInFailure::InvalidLimit;
    if (bytes.size() < 6U)
        return LearningOptOutInFailure::ShortData;
    if ((bytes.size() & 1U) != 0U)
        return LearningOptOutInFailure::OddSize;
    const uint32_t sets = learning_opt_out_in_u16(bytes, 0U, little);
    if (sets == 0U || sets > max_sets)
        return LearningOptOutInFailure::SetCount;
    if (bytes.size() != static_cast<size_t>(sets) * 4U + 2U)
        return LearningOptOutInFailure::PayloadSize;

    // The first usage value describes all usage types not listed separately.
    if (learning_opt_out_in_u16(bytes, 2U, little) != 0U)
        return LearningOptOutInFailure::DefaultUsage;
    uint32_t usage_mask = 0U;
    for (uint32_t i = 0U; i < sets; ++i) {
        const size_t offset = 2U + static_cast<size_t>(i) * 4U;
        const uint16_t usage = learning_opt_out_in_u16(bytes, offset, little);
        const uint16_t intention
            = learning_opt_out_in_u16(bytes, offset + 2U, little);
        if (usage > 4U || intention > 2U)
            return LearningOptOutInFailure::InvalidSetting;
        if ((usage_mask & (1U << usage)) != 0U)
            return LearningOptOutInFailure::DuplicateUsage;
        usage_mask |= 1U << usage;
    }
    return LearningOptOutInFailure::None;
}

inline bool
learning_opt_out_in_bytes_valid(std::span<const std::byte> bytes, bool little,
                                uint32_t max_sets
                                = kLearningOptOutInHardMaxSets) noexcept
{
    return learning_opt_out_in_bytes_failure(bytes, little, max_sets)
           == LearningOptOutInFailure::None;
}

inline bool
learning_opt_out_in_swap_words(std::span<std::byte> bytes, bool from_little,
                               bool to_little,
                               uint32_t max_sets
                               = kLearningOptOutInHardMaxSets) noexcept
{
    const std::span<const std::byte> source(bytes.data(), bytes.size());
    if (!learning_opt_out_in_bytes_valid(source, from_little, max_sets)) {
        return false;
    }
    if (from_little == to_little) {
        return true;
    }
    for (size_t i = 0U; i < bytes.size(); i += 2U) {
        const std::byte first = bytes[i];
        bytes[i] = bytes[i + 1U];
        bytes[i + 1U] = first;
    }
    return true;
}

inline LearningOptOutInFailure
learning_opt_out_in_value_failure(const ByteArena& arena,
                                  const MetaValue& value, EntryFlags flags,
                                  uint32_t max_sets
                                  = kLearningOptOutInHardMaxSets) noexcept
{
    if (max_sets == 0U || max_sets > kLearningOptOutInHardMaxSets)
        return LearningOptOutInFailure::InvalidLimit;
    if (value.kind != MetaValueKind::Bytes)
        return LearningOptOutInFailure::ValueType;
    if (value.count != value.data.span.size)
        return LearningOptOutInFailure::LengthMismatch;
    const std::span<const std::byte> bytes = arena.span(value.data.span);
    if (bytes.size() != value.count)
        return LearningOptOutInFailure::LengthMismatch;
    return learning_opt_out_in_bytes_failure(
        bytes, !any(flags, EntryFlags::ValueBigEndian), max_sets);
}

inline bool
learning_opt_out_in_value_valid(const ByteArena& arena, const MetaValue& value,
                                EntryFlags flags,
                                uint32_t max_sets
                                = kLearningOptOutInHardMaxSets) noexcept
{
    return learning_opt_out_in_value_failure(arena, value, flags, max_sets)
           == LearningOptOutInFailure::None;
}

}  // namespace openmeta::detail
