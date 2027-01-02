// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "openmeta/api.h"
#include "openmeta/metadata_named.h"
#include "openmeta/metadata_transfer.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

/**
 * \file metadata_create_only.h
 * \brief Create EXV sidecars and native text frames or add missing image metadata.
 */

OPENMETA_PUBLIC_BEGIN
namespace openmeta {

inline constexpr uint32_t kMetadataCreateOnlyContractVersion = 4U;

enum class MetadataCreateOnlyStatus : uint8_t {
    Ok,
    NullOutput,
    UnsupportedFormat,
    NamedCreationFailed,
    InputReadFailed,
    UnsafeCarrier,
    IncompatibleMetadata,
    PreparationFailed,
    EditFailed,
    VerificationFailed,
};

/**
 * Transaction result for EXV, native text framing or create-only image editing.
 *
 * Counts refer to native metadata entries, including generated companion
 * entries. `created` counts entries added to the target. `preserved` counts
 * existing entries matching a requested key or compound group. `rejected`
 * counts missing candidate or companion entries withheld by an occupied
 * compound group; exact existing-key matches are reported as preserved.
 */
struct MetadataCreateOnlyResult final {
    MetadataCreateOnlyStatus status = MetadataCreateOnlyStatus::Ok;
    uint32_t created                = 0U;
    uint32_t preserved              = 0U;
    uint32_t rejected               = 0U;
    uint32_t failed_field           = kInvalidMetadataCreationFieldIndex;
    MetadataNamedResult named;
    TransferStatus transfer_status = TransferStatus::Ok;

    bool ok() const noexcept { return status == MetadataCreateOnlyStatus::Ok; }
};

/**
 * Create a complete EXV metadata sidecar without a source image.
 *
 * Accepts EXIF, IPTC IIM, XMP and JPEG comments in the same request.
 * No JPEG frame or pixel data is created. The output vector stays unchanged
 * if any field cannot be represented.
 */
MetadataCreateOnlyResult
create_metadata_exv(std::span<const MetadataAssignment> fields,
                    std::vector<std::byte>* output,
                    const MetadataNamedOptions& options = {}) noexcept;

/**
 * Build an ordered sequence of JPEG COM markers or PNG iTXt chunks.
 *
 * Select ContainerFormat::Jpeg with only JPEG:Comment fields, or
 * ContainerFormat::Png with only PNG text fields. The result includes
 * lengths, type or marker bytes and applicable CRCs. It has no file
 * signature, pixel data or end marker. Place PNG chunks before IDAT.
 * On failure the output vector is unchanged.
 */
MetadataCreateOnlyResult
create_metadata_text_frames(ContainerFormat format,
                            std::span<const MetadataAssignment> fields,
                            std::vector<std::byte>* output,
                            const MetadataNamedOptions& options = {}) noexcept;

/**
 * Add missing metadata to JPEG, classic TIFF, PNG, still WebP, JP2 or PSD v1.
 *
 * The request is parsed before reading image metadata. A target can supply
 * an existing EXIF version, Artist or Software required by new EXIF fields.
 * An explicit conflicting EXIF version fails even in create-only mode. The
 * output is replaced only after the edited bytes pass readback verification.
 * Unsupported containers, unsafe carriers, or preservation failures leave the
 * caller's output unchanged. With synchronize enabled, selected existing
 * native groups must match the complete request. A conflicting value or an
 * incomplete existing list/group returns IncompatibleMetadata. An occupied
 * XMP record or list protects the complete root from partial insertions.
 * New EXIF subject coordinates, IPTC pixel coordinates and MWG dimensions
 * are checked against the encoded canvas or primary TIFF directory before
 * display orientation.
 * When a JPEG request selects only XMP or comments, the reader validates
 * the outer EXIF without interpreting private MakerNote fields. OpenMeta
 * compares all bytes outside the selected segments. Only the planned
 * size and offset changes in an MPF index are allowed. A single standard
 * XMP packet with verified empty RDF may receive new properties.
 * For JPEG and JP2, the editor can preserve unrelated XML in one
 * writable UTF-8 packet with one subject and unique property roots.
 * Retained image claims are not checked against the pixels or auxiliary
 * data. Validate them independently before use.
 * A JPEG with one complete Extended XMP group can receive new properties
 * when both UTF-8 packets describe one subject and each property root
 * has a single owner. Unchanged extension chunks keep their original bytes.
 * JPEG comments form a single ordered group, including any markers between
 * scans. PNG and WebP accept EXIF and XMP. A WebP with one bare VP8 or
 * VP8L frame receives a VP8X header on the first addition. Neither has
 * native IPTC IIM. Preferred group selection and synchronization use XMP
 * for mapped IPTC names. An explicit IIM assignment fails. PNG text can
 * accompany other assignments. Each keyword and language pair forms a
 * separate group. New PNG text uses uncompressed UTF-8 iTXt.
 *
 * JP2 writes EXIF and XMP UUID boxes and uses the same group selection as
 * WebP. Named JP2 edits treat a geographic TIFF UUID as a separate,
 * unselected box. PSD v1 supports EXIF, XMP and IPTC IIM image resources
 * but cannot add EXIF Orientation. The original image and layer bytes must
 * survive. A PSD XMP edit can retain a legacy exif:ColorSpace of -1 in
 * the original XML. IFD0 additions can retain padded WebP MakerNote text
 * or legacy PSD description and date encodings. They leave those values
 * unchanged and do not certify their accuracy.
 */
MetadataCreateOnlyResult
create_missing_metadata(std::span<const std::byte> input,
                        std::span<const MetadataAssignment> fields,
                        std::vector<std::byte>* output,
                        const MetadataNamedOptions& options = {}) noexcept;

const char*
metadata_create_only_status_name(MetadataCreateOnlyStatus status) noexcept;

}  // namespace openmeta
OPENMETA_PUBLIC_END
