// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "openmeta/c2pa_embedding.h"
#include "openmeta/container_scan.h"

namespace openmeta::detail {

// Share the transfer editor's bounded parsers, segment serializer and signed
// payload checks. The host-facing reservation exposes read-only access only.
struct C2paEmbeddingBuilder final {
    using Bytes  = std::span<const std::byte>;
    using Buffer = std::vector<std::byte>;
    using Result = C2paEmbeddingResult;
    using Plan   = PreparedC2paEmbedding;

    static Result reserve(Bytes image, TransferTargetFormat format,
                          uint32_t capacity, Plan* out,
                          const C2paEmbeddingLimits& limits) noexcept;
    static Result complete(const Plan& plan, Bytes signed_manifest,
                           Buffer* output) noexcept;
    static Result bmff_image(Bytes image, Bytes carrier, Plan* plan) noexcept;
    static bool existing_manifest(Bytes image,
                                  const ContainerBlockRef& block) noexcept;
    static Result jpeg_position(Bytes image, Plan* plan) noexcept;
    static Result tiff_directory(Bytes image, uint64_t limit,
                                 Plan* plan) noexcept;
    static bool jpeg_segments(Bytes logical, uint16_t instance,
                              Buffer* out) noexcept;
    static uint32_t png_crc(Bytes payload) noexcept;
    static Result validate(const Plan& plan, Bytes logical) noexcept;
    static Result wrap(const Plan& plan, Bytes logical,
                       Buffer* carrier) noexcept;
};

}  // namespace openmeta::detail
