// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "openmeta/api.h"

#include "openmeta/meta_store.h"
#include "openmeta/random_access_source.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

/**
 * \file exif_tiff_decode.h
 * \brief Decoder for TIFF-IFD tag streams (used by EXIF and TIFF/DNG).
 */

OPENMETA_PUBLIC_BEGIN
namespace openmeta {

/// EXIF/TIFF decode result status.
enum class ExifDecodeStatus : uint8_t {
    Ok,
    OutputTruncated,
    Unsupported,
    Malformed,
    LimitExceeded,
};

/// Best-effort name of the limit that ended a decode or skipped one part.
enum class ExifLimitReason : uint8_t {
    None,
    MaxIfds,
    MaxEntriesPerIfd,
    MaxTotalEntries,
    ValueCountTooLarge,
    MaxArenaBytes,
    MaxTotalDecodeWorkBytes,
};

/// Logical IFD kinds exposed by decode_exif_tiff().
enum class ExifIfdKind : uint8_t {
    Ifd,
    ExifIfd,
    GpsIfd,
    InteropIfd,
    SubIfd,
};

/// Reference to a decoded IFD within the input TIFF byte stream.
struct ExifIfdRef final {
    ExifIfdKind kind = ExifIfdKind::Ifd;
    uint32_t index   = 0;  // For Ifd/SubIfd; otherwise 0.
    uint64_t offset  = 0;
    BlockId block    = kInvalidBlockId;
};

/// Resource limits applied during decode to bound hostile inputs.
struct ExifDecodeLimits final {
    uint32_t max_ifds            = 128;
    uint32_t max_entries_per_ifd = 4096;
    uint32_t max_total_entries   = 200000;
    uint64_t max_value_bytes     = 16ULL * 1024ULL * 1024ULL;
    /// Cumulative bytes copied into the destination store by this decode and
    /// all nested decoders (0 = unlimited).
    uint64_t max_arena_bytes = 64ULL * 1024ULL * 1024ULL;
    /// Cumulative bytes examined by this decode and all nested decoders.
    /// Zero selects the safe default decode-work budget.
    uint64_t max_total_decode_work_bytes = 0U;
};

/// Token strings used to label decoded IFD blocks.
struct ExifIfdTokenPolicy final {
    /// Prefix used for generic IFD chain blocks (e.g. `ifd0`, `ifd1`).
    std::string_view ifd_prefix = "ifd";
    /// Prefix used for SubIFD blocks (e.g. `subifd0`, `subifd1`).
    std::string_view subifd_prefix = "subifd";
    /// Token used for the EXIF sub-IFD pointer directory.
    std::string_view exif_ifd_token = "exififd";
    /// Token used for the GPS sub-IFD pointer directory.
    std::string_view gps_ifd_token = "gpsifd";
    /// Token used for the Interop sub-IFD pointer directory.
    std::string_view interop_ifd_token = "interopifd";
};

/// Decoder options for \ref decode_exif_tiff.
struct ExifDecodeOptions final {
    /// If true, pointer tags are preserved as entries in addition to being followed.
    bool include_pointer_tags = true;
    /// If true, decode EXIF PrintIM (0xC4A5) into \ref MetaKeyKind::PrintImField.
    bool decode_printim = true;
    /// If true, decode GeoTIFF GeoKeyDirectoryTag (0x87AF) into
    /// \ref MetaKeyKind::GeotiffKey entries (best-effort).
    bool decode_geotiff = true;
    /// If true, attempt best-effort MakerNote decoding (vendor blocks).
    bool decode_makernote = false;
    /// If true, attempt best-effort decoding of embedded containers stored as
    /// EXIF tag byte blobs (for example, Panasonic RW2 `JpgFromRaw`).
    bool decode_embedded_containers = false;
    /// IFD token naming policy (affects emitted EXIF key IFD strings).
    ExifIfdTokenPolicy tokens;
    ExifDecodeLimits limits;
};

/// Aggregated decode statistics.
struct ExifDecodeResult final {
    ExifDecodeStatus status      = ExifDecodeStatus::Ok;
    /// Outer TIFF references stored in out_ifds, never more than its size.
    uint32_t ifds_written = 0;
    /// Slots needed for the outer TIFF. Private MakerNote directories count
    /// toward max_ifds but do not occupy output slots, even when measuring.
    uint32_t ifds_needed     = 0;
    uint32_t entries_decoded = 0;
    /// With \ref ExifDecodeStatus::LimitExceeded, the limit that ended the
    /// decode. With any other status, the first directory, table or value that
    /// was skipped because it exceeds a per-part limit. Decoding went on after
    /// it, and the other entries are valid.
    ExifLimitReason limit_reason = ExifLimitReason::None;
    uint64_t limit_ifd_offset    = 0;
    uint16_t limit_tag           = 0;
    /// Cumulative input bytes charged against max_total_decode_work_bytes.
    uint64_t decode_work_bytes = 0U;
};

/// Caller-owned buffers for callback-backed TIFF/DNG decoding.
struct ExifRandomAccessScratch final {
    /// Structural read cache. At least 20 bytes are required for BigTIFF.
    std::span<std::byte> read_window;
    /// Reusable storage for out-of-line values and nested MakerNote reads.
    /// Must not overlap read_window. Insufficient capacity is reported,
    /// never allocated; a nested read may need space in addition to its parent.
    std::span<std::byte> value;
    RandomAccessReadWindowOptions window_options;
};

/// Combined decode, source-I/O, and residual nested-payload result.
struct ExifRandomAccessDecodeResult final {
    ExifDecodeResult decode;
    RandomAccessReadState input;
    /// Largest total value-buffer capacity needed when caller scratch was too
    /// small, including any parent MakerNote retained during nested reads.
    /// Zero means no value was skipped for this reason.
    uint64_t value_scratch_needed = 0U;
    /// Nested vendor payloads or derived subtables not fully decoded by the
    /// callback-backed path. Zero is required before claiming nested parity.
    uint32_t nested_payloads_skipped = 0U;
    /// Number of the skipped nested payloads that are MakerNote paths.
    /// Current producers set this for every MakerNote-specific residual while
    /// leaving any future unclassified nested residuals in the aggregate only.
    uint32_t maker_note_paths_skipped = 0U;
    /// First known absolute source offset and TIFF tag for a skipped MakerNote
    /// path. The tag is zero when the producer cannot identify one.
    uint64_t maker_note_path_offset = 0U;
    uint16_t maker_note_path_tag = 0U;
    bool maker_note_path_location_known = false;

    /// True when source I/O and supported nested paths had no scratch/residual
    /// gap. The TIFF payload can still be malformed or unsupported; inspect
    /// `decode.status` separately.
    bool complete() const noexcept
    {
        return input.ok() && value_scratch_needed == 0U
               && nested_payloads_skipped == 0U;
    }
};

/**
 * \brief Decodes a TIFF header + IFD chain and appends tags into \p store.
 *
 * The decoded entries use:
 * - \ref MetaKeyKind::ExifTag
 * - an IFD token string such as `"ifd0"`, `"exififd"`, `"gpsifd"`, `"subifd0"`
 * - the numeric TIFF tag id.
 *
 * Provenance is recorded in \ref Origin (block + order + wire type/count).
 *
 * \param tiff_bytes TIFF header + IFD stream (from an EXIF blob or a TIFF/DNG file).
 * \param store Destination \ref MetaStore (entries are appended).
 * \param out_ifds Optional output array for decoded IFD references (may be empty).
 * \param options Decode options + limits.
 */
ExifDecodeResult
decode_exif_tiff(std::span<const std::byte> tiff_bytes, MetaStore& store,
                 std::span<ExifIfdRef> out_ifds,
                 const ExifDecodeOptions& options) noexcept;

/**
 * \brief Decodes TIFF/DNG metadata through a bounded positional source.
 *
 * Contiguous source ranges retain the complete existing decoder behavior.
 * Callback sources use caller-owned scratch, never materialize the complete
 * source, and report vendor payloads or derived subtables that still require
 * callback-reader conversion.
 *
 * \par API Stability
 * Experimental host-facing API.
 */
ExifRandomAccessDecodeResult
decode_exif_tiff_random_access(const RandomAccessSourceRange& tiff,
                               MetaStore& store, std::span<ExifIfdRef> out_ifds,
                               const ExifRandomAccessScratch& scratch,
                               const ExifDecodeOptions& options,
                               const RandomAccessReadLimits& read_limits
                               = RandomAccessReadLimits {}) noexcept;

/**
 * \brief Estimates EXIF/TIFF decode counts using the same limits/options.
 *
 * This function performs a bounded decode pass into an internal scratch store
 * and returns the same status/counter model as \ref decode_exif_tiff.
 * Callers can use this to preflight entry counts before full decode/export.
 */
ExifDecodeResult
measure_exif_tiff(std::span<const std::byte> tiff_bytes,
                  const ExifDecodeOptions& options
                  = ExifDecodeOptions {}) noexcept;

}  // namespace openmeta
OPENMETA_PUBLIC_END
