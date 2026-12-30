// SPDX-License-Identifier: Apache-2.0
#include "c2pa_embedding_internal.h"

#include "bmff_metadata_internal.h"
#include "container_edit_scan_internal.h"
#include "jumbf_description_internal.h"
#include "openmeta/container_scan.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <utility>

namespace openmeta {
namespace {

    using Builder = detail::C2paEmbeddingBuilder;
    using Bytes   = Builder::Bytes;
    using Buffer  = Builder::Buffer;
    using Format  = TransferTargetFormat;
    using Result  = C2paEmbeddingResult;
    using Status  = TransferStatus;

    constexpr uint32_t kManifestLimit = 64U << 20;
    constexpr uint32_t kSlotPrefix    = 38U;
    constexpr uint32_t kMinSlot       = kSlotPrefix + 8U;
    constexpr size_t kUuidEnvelope    = 24U + detail::kBmffC2paManifestPrefix;
    constexpr std::array<uint8_t, 16> kStoreType { 0x63, 0x32, 0x70, 0x61,
                                                   0x00, 0x11, 0x00, 0x10,
                                                   0x80, 0x00, 0x00, 0xaa,
                                                   0x00, 0x38, 0x9b, 0x71 };
    constexpr auto kSuccess = Status::Ok;

    bool bmff(Format f) noexcept
    {
        return f == Format::Heif || f == Format::Avif;
    }

    bool tiff(Format f) noexcept
    {
        return f == Format::Tiff || f == Format::Dng;
    }

    // All callers check the outer header or field width before reading.
    uint32_t word(Bytes b, size_t off, bool little = false) noexcept
    {
        uint32_t v = 0;
        for (size_t i = 0; i < 4; ++i)
            v = (v << 8U)
                | std::to_integer<uint32_t>(b[off + (little ? 3U - i : i)]);
        return v;
    }

    void set_word(Buffer& out, size_t off, uint32_t v,
                  bool little = false) noexcept
    {
        for (size_t i = 0; i < 4; ++i) {
            out[off + (little ? i : 3U - i)] = static_cast<std::byte>(v
                                                                      & 0xffU);
            v >>= 8U;
        }
    }

    bool type_is(Bytes bytes, size_t offset, const char (&type)[5]) noexcept
    {
        return offset <= bytes.size() && bytes.size() - offset >= 4U
               && std::memcmp(bytes.data() + offset, type, 4U) == 0;
    }

    bool store_description(Bytes bytes) noexcept
    {
        if (bytes.size() < kSlotPrefix || !type_is(bytes, 4U, "jumb")
            || !type_is(bytes, 12U, "jumd"))
            return false;
        const uint32_t size = word(bytes, 8U);
        return size >= 30U && size <= bytes.size() - 8U
               && std::memcmp(bytes.data() + 16U, kStoreType.data(), 16U) == 0
               && detail::jumd_label(bytes.subspan(16U, size - 8U)) == "c2pa";
    }

    void placeholder(Buffer* out, uint32_t capacity) noexcept
    {
        out->resize(capacity);
        set_word(*out, 0U, capacity);
        std::memcpy(out->data() + 4U, "jumb", 4U);
        set_word(*out, 8U, 30U);
        std::memcpy(out->data() + 12U, "jumd", 4U);
        std::memcpy(out->data() + 16U, kStoreType.data(), kStoreType.size());
        (*out)[32U] = std::byte { 3U };
        std::memcpy(out->data() + 33U, "c2pa", 4U);
        set_word(*out, kSlotPrefix, capacity - kSlotPrefix);
        std::memcpy(out->data() + kSlotPrefix + 4U, "skip", 4U);
    }

    bool jpeg_logical(Bytes input, uint32_t limit, Buffer* joined) noexcept
    {
        uint32_t seq = 1U;
        while (!input.empty()) {
            if (input.size() <= 20U || input[0] != std::byte { 0xffU }
                || input[1] != std::byte { 0xebU }
                || input[4] != std::byte { 'J' }
                || input[5] != std::byte { 'P' } || word(input, 8U) != seq)
                return false;
            const size_t segment_size
                = 2U + (std::to_integer<size_t>(input[2]) << 8U)
                  + std::to_integer<size_t>(input[3]);
            if (segment_size <= 20U || segment_size > input.size())
                return false;
            const size_t skip = seq == 1U ? 12U : 20U;
            if (seq > 1U
                && (std::memcmp(input.data() + 12U, joined->data(), 8U) != 0))
                return false;
            if (segment_size - skip > limit - joined->size())
                return false;
            joined->insert(joined->end(),
                           input.begin() + static_cast<ptrdiff_t>(skip),
                           input.begin()
                               + static_cast<ptrdiff_t>(segment_size));
            if (segment_size != input.size()
                && (input.size() - segment_size < 8U
                    || input[6] != input[segment_size + 6U]
                    || input[7] != input[segment_size + 7U]))
                return false;
            input = input.subspan(segment_size);
            ++seq;
        }
        return !joined->empty();
    }

    // Normalize SDK-composed output to one logical JUMBF superbox. No
    // container bytes supplied by the signer are written into the image.
    Result unpack(Bytes data, Format format, uint32_t limit, Buffer* joined,
                  Bytes* logical) noexcept
    {
        const auto malformed = []() -> Result {
            return {
                Status::Malformed,
                "expected one C2PA manifest store or its matching container envelope"
            };
        };
        if (data.size() < 8U)
            return malformed();
        if (!type_is(data, 4U, "jumb")) {
            if (format == Format::Jpeg) {
                if (!jpeg_logical(data, limit, joined))
                    return malformed();
                data = *joined;
            } else if (format == Format::Png && data.size() >= 12U
                       && type_is(data, 4U, "caBX")
                       && word(data, 0U) == data.size() - 12U) {
                const auto inside = data.subspan(8U, data.size() - 12U);
                if (inside.size() > limit)
                    return { Status::LimitExceeded,
                             "PNG manifest exceeds reservation" };
                if (Builder::png_crc(inside) != word(data, data.size() - 4U))
                    return malformed();
                data = inside;
            } else if (format == Format::Webp && type_is(data, 0U, "C2PA")) {
                const size_t length = word(data, 4U, true);
                if (length > data.size() - 8U
                    || data.size() - 8U - length != (length & 1U)
                    || ((length & 1U) && data.back() != std::byte { 0 }))
                    return malformed();
                data = data.subspan(8U, length);
            } else if (bmff(format) && data.size() >= kUuidEnvelope
                       && type_is(data, 4U, "uuid")
                       && word(data, 0U) == data.size()
                       && std::memcmp(data.data() + 8U,
                                      detail::kBmffC2paUuid.data(), 16U)
                              == 0
                       && word(data, 24U) == 0U
                       && std::memcmp(data.data() + 28U, "manifest", 9U) == 0
                       && word(data, 37U) == 0U && word(data, 41U) == 0U) {
                data = data.subspan(kUuidEnvelope);
            } else
                return malformed();
        }
        if (data.size() > limit)
            return { Status::LimitExceeded,
                     "manifest exceeds the logical reservation" };
        if (!store_description(data))
            return malformed();
        const auto length = word(data, 0U);
        if (length < kSlotPrefix || length > data.size()
            || !std::all_of(data.begin() + length, data.end(),
                            [](std::byte b) { return b == std::byte { 0 }; }))
            return malformed();
        *logical = data;
        return { kSuccess, {} };
    }

    Result check_before_insert(Bytes image, Format format) noexcept
    {
        const auto scan = [&](std::span<ContainerBlockRef> blocks) {
            if (format == Format::Png)
                return detail::scan_editable_metadata(ContainerFormat::Png,
                                                      image, blocks);
            if (format == Format::Webp)
                return scan_webp(image, blocks);
            if (format == Format::Jxl)
                return scan_jxl(image, blocks);
            if (bmff(format))
                return scan_bmff(image, blocks);
            return ScanResult { ScanStatus::Unsupported };
        };
        std::vector<ContainerBlockRef> blocks(32U);
        auto s = scan(blocks);
        if (s.status == ScanStatus::OutputTruncated
            && s.needed <= kMaxContainerBlocks) {
            blocks.resize(s.needed);
            s = scan(blocks);
        }
        if (s.status == ScanStatus::LimitExceeded
            || s.status == ScanStatus::OutputTruncated)
            return { Status::LimitExceeded,
                     "too many metadata blocks for embedding" };
        if (s.status != ScanStatus::Ok)
            return { s.status == ScanStatus::Unsupported ? Status::Unsupported
                                                         : Status::Malformed,
                     "unrecognized or incomplete target image" };
        for (size_t i = 0; i < s.written; ++i) {
            if (Builder::existing_manifest(image, blocks[i]))
                return {
                    Status::Unsupported,
                    "target already contains C2PA or an opaque manifest carrier"
                };
        }
        return { kSuccess, {} };
    }

    Result jxl_position(Bytes image, uint64_t* at) noexcept
    {
        if (image.size() < 12U || word(image, 0U) != 12U
            || !type_is(image, 4U, "JXL ") || word(image, 8U) != 0x0d0a870aU)
            return { Status::Unsupported,
                     "JPEG XL embedding requires a box container" };
        size_t pos = 12U;
        for (uint32_t n = 0;
             n < kMaxContainerBlocks && image.size() - pos >= 8U; ++n) {
            const auto box = image.subspan(pos);
            uint64_t count = word(box, 0U);
            if (count == 1U) {
                if (box.size() < 16U)
                    break;
                count = (static_cast<uint64_t>(word(box, 8U)) << 32U)
                        | word(box, 12U);
                if (count < 16U)
                    break;
            } else if (count == 0U)
                count = box.size();
            if (count < 8U || count > box.size())
                break;
            if (type_is(box, 4U, "jxlc") || type_is(box, 4U, "jxlp")) {
                *at = pos;
                return { kSuccess, {} };
            }
            pos += static_cast<size_t>(count);
        }
        return { Status::Malformed, "missing JPEG XL codestream box" };
    }
}  // namespace

namespace detail {
    C2paEmbeddingResult C2paEmbeddingBuilder::wrap(const Plan& plan,
                                                   Bytes logical,
                                                   Buffer* carrier) noexcept
    {
        const auto format = plan.format_;
        const auto size   = static_cast<uint32_t>(logical.size());
        if (format == Format::Jpeg) {
            if (!jpeg_segments(logical, plan.jpeg_instance_, carrier))
                return { Status::Malformed,
                         "cannot frame C2PA APP11 sequence" };
            return { kSuccess, {} };
        }
        if (format == Format::Png) {
            carrier->resize(8U);
            set_word(*carrier, 0U, size);
            std::memcpy(carrier->data() + 4U, "caBX", 4U);
        } else if (format == Format::Webp) {
            carrier->resize(8U);
            std::memcpy(carrier->data(), "C2PA", 4U);
            set_word(*carrier, 4U, size, true);
        } else if (bmff(format)) {
            carrier->resize(kUuidEnvelope);
            set_word(*carrier, 0U, static_cast<uint32_t>(kUuidEnvelope + size));
            std::memcpy(carrier->data() + 4U, "uuid", 4U);
            std::memcpy(carrier->data() + 8U, kBmffC2paUuid.data(), 16U);
            std::memcpy(carrier->data() + 28U, "manifest", 8U);
        } else if (!tiff(format) && format != Format::Jxl)
            return { Status::Unsupported, "unsupported C2PA target" };
        carrier->insert(carrier->end(), logical.begin(), logical.end());
        if (format == Format::Png) {
            carrier->resize(carrier->size() + 4U);
            set_word(*carrier, carrier->size() - 4U, png_crc(logical));
        } else if (format == Format::Webp && (size & 1U) != 0U)
            carrier->push_back(std::byte { 0 });
        return { kSuccess, {} };
    }

    C2paEmbeddingResult
    C2paEmbeddingBuilder::reserve(Bytes image, Format format, uint32_t capacity,
                                  Plan* out,
                                  const C2paEmbeddingLimits& limits) noexcept
    {
        if (!out || image.empty() || capacity < kMinSlot)
            return { Status::InvalidArgument,
                     "missing image, output or usable manifest size" };
        const uint64_t limit = std::min<uint64_t>(
            limits.max_output_bytes,
            static_cast<uint64_t>(std::numeric_limits<ptrdiff_t>::max()));
        if (capacity > kManifestLimit || capacity > limits.max_manifest_bytes
            || image.size() > limit || capacity > limit - image.size())
            return { Status::LimitExceeded,
                     "C2PA reservation exceeds configured byte limits" };
        Plan plan;
        plan.format_         = format;
        plan.manifest_bytes_ = capacity;
        Result r { kSuccess, {} };
        if (format == Format::Jpeg)
            r = jpeg_position(image, &plan);
        else if (tiff(format))
            r = tiff_directory(image, limit, &plan);
        else {
            r = check_before_insert(image, format);
            if (!r.ok())
                return r;
            if (format == Format::Png)
                plan.carrier_.offset = 33U;  // signature and IHDR
            if (format == Format::Webp) {
                if (image.size() < 12U
                    || word(image, 4U, true) != image.size() - 8U)
                    return { Status::Malformed,
                             "inconsistent WebP RIFF length" };
                plan.carrier_.offset = image.size();
            }
            if (format == Format::Jxl)
                r = jxl_position(image, &plan.carrier_.offset);
        }
        if (!r.ok())
            return r;
        Buffer logical, carrier;
        placeholder(&logical, capacity);
        r = wrap(plan, logical, &carrier);
        if (!r.ok())
            return r;
        if (carrier.size() > limit - image.size())
            return { Status::LimitExceeded,
                     "C2PA framing exceeds the output limit" };
        plan.carrier_.size = carrier.size();
        if (bmff(format)) {
            r = bmff_image(image, carrier, &plan);
            if (!r.ok())
                return r;
        } else {
            if (tiff(format)) {
                plan.image_.insert(plan.image_.end(), carrier.begin(),
                                   carrier.end());
            } else {
                const auto pos = static_cast<size_t>(plan.carrier_.offset);
                if (pos > image.size())
                    return { Status::Malformed, "invalid insertion point" };
                plan.image_.reserve(image.size() + carrier.size());
                const auto cut = image.begin() + static_cast<ptrdiff_t>(pos);
                plan.image_.insert(plan.image_.end(), image.begin(), cut);
                plan.image_.insert(plan.image_.end(), carrier.begin(),
                                   carrier.end());
                plan.image_.insert(plan.image_.end(), cut, image.end());
            }
            plan.exclusion_ = plan.carrier_;
            if (format == Format::Webp) {
                if (plan.image_.size() - 8U > UINT32_MAX)
                    return { Status::LimitExceeded,
                             "WebP C2PA reservation exceeds RIFF capacity" };
                set_word(plan.image_, 4U,
                         static_cast<uint32_t>(plan.image_.size() - 8U), true);
                plan.exclusion_.size -= capacity & 1U;
            }
        }
        *out = std::move(plan);
        return { kSuccess, {} };
    }

    C2paEmbeddingResult C2paEmbeddingBuilder::complete(const Plan& plan,
                                                       Bytes data,
                                                       Buffer* output) noexcept
    {
        if (!output || plan.image_.empty() || data.empty())
            return { Status::InvalidArgument,
                     "missing C2PA reservation, manifest or output" };
        Buffer joined;
        Bytes logical;
        auto r = unpack(data, plan.format_, plan.manifest_bytes_, &joined,
                        &logical);
        if (!r.ok())
            return r;
        const uint32_t declared = word(logical, 0U);
        logical                 = logical.first(declared);
        r                       = validate(plan, logical);
        if (!r.ok())
            return r;
        Buffer padded;
        if (declared < plan.manifest_bytes_) {
            const uint32_t left = plan.manifest_bytes_ - declared;
            padded.assign(logical.begin(), logical.end());
            padded.resize(plan.manifest_bytes_);
            set_word(padded, 0U, plan.manifest_bytes_);
            if (left >= 8U) {
                set_word(padded, declared, left);
                std::memcpy(padded.data() + declared + 4U, "skip", 4U);
            }
            logical = padded;
        }
        Buffer carrier;
        r = wrap(plan, logical, &carrier);
        if (!r.ok())
            return r;
        const auto& slot = plan.carrier_;
        if (carrier.size() != slot.size || slot.offset > plan.image_.size()
            || slot.size > plan.image_.size() - slot.offset)
            return { Status::InternalError,
                     "C2PA carrier size changed during signing" };
        auto image = plan.image_;
        std::memcpy(image.data() + slot.offset, carrier.data(), carrier.size());
        *output = std::move(image);
        return { kSuccess, {} };
    }
}  // namespace detail

C2paEmbeddingResult
reserve_c2pa_manifest(Bytes image, Format format, uint64_t capacity,
                      PreparedC2paEmbedding* output,
                      const C2paEmbeddingLimits& limits) noexcept
{
    if (capacity > kManifestLimit)
        return { Status::LimitExceeded,
                 "C2PA manifest exceeds the logical size limit" };
    return Builder::reserve(image, format, static_cast<uint32_t>(capacity),
                            output, limits);
}

C2paEmbeddingResult
reserve_c2pa_manifest(Bytes image, Format format, Bytes external_placeholder,
                      PreparedC2paEmbedding* output,
                      const C2paEmbeddingLimits& limits) noexcept
{
    if (!output || image.empty() || external_placeholder.empty())
        return { Status::InvalidArgument,
                 "missing image, placeholder or output" };
    Buffer joined;
    Bytes logical;
    auto result = unpack(external_placeholder, format,
                         std::min(kManifestLimit, limits.max_manifest_bytes),
                         &joined, &logical);
    if (!result.ok())
        return result;
    return Builder::reserve(image, format,
                            static_cast<uint32_t>(logical.size()), output,
                            limits);
}

C2paEmbeddingResult
embed_c2pa_manifest(const PreparedC2paEmbedding& reservation,
                    Bytes signed_manifest, Buffer* output) noexcept
{
    return Builder::complete(reservation, signed_manifest, output);
}

}  // namespace openmeta
