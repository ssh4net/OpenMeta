// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "openmeta/metadata_transfer.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

/**
 * \file c2pa_embedding.h
 * \brief Reserve a fixed manifest location in the final image for an external signer.
 * \par API Stability
 * Experimental host-facing API.
 */
OPENMETA_PUBLIC_BEGIN
namespace openmeta {

enum class C2paBindingKind : uint8_t { DataHash, BmffHash };

struct C2paByteRange final {
    uint64_t offset = 0;
    uint64_t size   = 0;
};

struct C2paEmbeddingLimits final {
    /// Maximum size of the finished image including all carrier framing.
    uint64_t max_output_bytes = 1ULL << 30;
    /// Maximum logical JUMBF bytes including the outer header. Hard limit 64 MiB.
    uint32_t max_manifest_bytes = 64U << 20;
};

struct C2paEmbeddingResult final {
    TransferStatus status = TransferStatus::InvalidArgument;
    std::string message;
    bool ok() const noexcept { return status == TransferStatus::Ok; }
};

namespace detail {
    struct C2paEmbeddingBuilder;
}

/// Owned, read-only asset. Keep it alive until the signer and embedding finish.
/// A default or moved-from reservation cannot be completed.
class PreparedC2paEmbedding final {
public:
    /// The complete image to hash, including an unsigned placeholder.
    std::span<const std::byte> image() const noexcept { return image_; }
    TransferTargetFormat format() const noexcept { return format_; }
    /// The complete replaceable carrier, including any RIFF padding.
    C2paByteRange carrier() const noexcept { return carrier_; }
    /// Logical JUMBF capacity, excluding container headers.
    uint32_t manifest_bytes() const noexcept { return manifest_bytes_; }
    C2paBindingKind binding() const noexcept { return binding_; }
    /// Empty for BmffHash. Use the signer's BMFF-aware stream operation there.
    std::span<const C2paByteRange> data_hash_exclusions() const noexcept
    {
        return exclusion_.size ? std::span(&exclusion_, 1U)
                               : std::span<const C2paByteRange> {};
    }

private:
    friend struct detail::C2paEmbeddingBuilder;
    std::vector<std::byte> image_;
    TransferTargetFormat format_ = TransferTargetFormat::Jpeg;
    C2paBindingKind binding_     = C2paBindingKind::DataHash;
    C2paByteRange carrier_;
    C2paByteRange exclusion_;
    uint32_t manifest_bytes_ = 0;
    uint16_t jpeg_instance_  = 0;
};

/// Reserve a logical JUMBF size in the finished, unsigned target. Complete all
/// pixel and metadata edits first. Embedded manifests are refused. On failure
/// output is unchanged. Input may refer to an earlier output's image.
C2paEmbeddingResult
reserve_c2pa_manifest(std::span<const std::byte> image,
                      TransferTargetFormat format, uint64_t manifest_bytes,
                      PreparedC2paEmbedding* output,
                      const C2paEmbeddingLimits& limits = {}) noexcept;

/// Accept an external signer's placeholder in logical or container-wrapped
/// form. Only its logical capacity is used. Hash the returned image.
C2paEmbeddingResult
reserve_c2pa_manifest(std::span<const std::byte> image,
                      TransferTargetFormat format,
                      std::span<const std::byte> placeholder,
                      PreparedC2paEmbedding* output,
                      const C2paEmbeddingLimits& limits = {}) noexcept;

/// Accept one logical manifest store or its matching container envelope.
/// Only the reserved carrier can change. The output stays unchanged on failure.
/// Structural checks do not verify the signature, trust chain or asset binding.
C2paEmbeddingResult
embed_c2pa_manifest(const PreparedC2paEmbedding& reservation,
                    std::span<const std::byte> signed_manifest,
                    std::vector<std::byte>* output) noexcept;

}  // namespace openmeta
OPENMETA_PUBLIC_END
