// SPDX-License-Identifier: Apache-2.0

#include "openmeta/validate.h"

#include "xmp_sidecar_read_internal.h"
#include "openmeta/mapped_file.h"
#include "openmeta/xmp_decode.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string_view>

namespace openmeta {
namespace {

    static const char* ccm_issue_code_name(CcmIssueCode code) noexcept
    {
        switch (code) {
        case CcmIssueCode::DecodeFailed: return "decode_failed";
        case CcmIssueCode::NonFiniteValue: return "non_finite_value";
        case CcmIssueCode::UnexpectedCount: return "unexpected_count";
        case CcmIssueCode::MatrixCountNotDivisibleBy3:
            return "matrix_count_not_divisible_by_3";
        case CcmIssueCode::NonPositiveValue: return "non_positive_value";
        case CcmIssueCode::AsShotConflict: return "as_shot_conflict";
        case CcmIssueCode::MissingCompanionTag: return "missing_companion_tag";
        case CcmIssueCode::TripleIlluminantRule:
            return "triple_illuminant_rule";
        case CcmIssueCode::CalibrationSignatureMismatch:
            return "calibration_signature_mismatch";
        case CcmIssueCode::MissingIlluminantData:
            return "missing_illuminant_data";
        case CcmIssueCode::InvalidIlluminantCode:
            return "invalid_illuminant_code";
        case CcmIssueCode::WhiteXYOutOfRange: return "white_xy_out_of_range";
        }
        return "unknown";
    }


    static void add_issue(ValidateResult* out, ValidateIssueSeverity severity,
                          std::string_view category, std::string_view code,
                          std::string_view message, std::string_view ifd = {},
                          std::string_view name = {}, uint16_t tag = 0)
    {
        if (!out) {
            return;
        }
        ValidateIssue issue;
        issue.severity = severity;
        issue.category.assign(category.data(), category.size());
        issue.code.assign(code.data(), code.size());
        issue.ifd.assign(ifd.data(), ifd.size());
        issue.name.assign(name.data(), name.size());
        issue.tag = tag;
        issue.message.assign(message.data(), message.size());
        out->issues.push_back(std::move(issue));
    }


    static void tally_issues(ValidateResult* out) noexcept
    {
        if (!out) {
            return;
        }
        out->warning_count = 0;
        out->error_count   = 0;
        for (size_t i = 0; i < out->issues.size(); ++i) {
            if (out->issues[i].severity == ValidateIssueSeverity::Error) {
                out->error_count += 1U;
            } else {
                out->warning_count += 1U;
            }
        }
    }


    static constexpr uint64_t kMaxValidateBlocksHardCap = kMaxContainerBlocks;

    static uint64_t
    validate_block_retry_cap(const OpenMetaResourcePolicy& policy) noexcept
    {
        uint64_t cap = static_cast<uint64_t>(policy.payload_limits.max_parts);
        if (cap == 0U) {
            cap = 1ULL << 14;
        }
        if (cap > UINT64_MAX / 8ULL) {
            cap = UINT64_MAX;
        } else {
            cap *= 8ULL;
        }
        if (cap < 4096ULL) {
            cap = 4096ULL;
        }
        if (cap > kMaxValidateBlocksHardCap) {
            cap = kMaxValidateBlocksHardCap;
        }
        return cap;
    }


    static void fail_validate_retry_growth(ValidateResult* out,
                                           std::string_view category,
                                           uint64_t needed, uint64_t cap,
                                           std::string_view detail) noexcept
    {
        if (!out) {
            return;
        }

        char message[192];
        std::snprintf(message, sizeof(message),
                      "%.*s scratch growth exceeds validate cap (%llu > %llu)",
                      static_cast<int>(detail.size()), detail.data(),
                      static_cast<unsigned long long>(needed),
                      static_cast<unsigned long long>(cap));

        out->status = ValidateStatus::ReadFailed;
        add_issue(out, ValidateIssueSeverity::Error, category,
                  "scratch_limit_exceeded", message);
        tally_issues(out);
        out->failed = true;
    }


    static bool read_jumbf_field_text(const MetaStore& store,
                                      std::string_view field, std::string* out)
    {
        if (out) {
            out->clear();
        }
        if (!out) {
            return false;
        }

        MetaKeyView key_view;
        key_view.kind                   = MetaKeyKind::JumbfField;
        key_view.data.jumbf_field.field = field;

        const std::span<const EntryId> ids = store.find_all(key_view);
        if (ids.empty()) {
            return false;
        }

        const Entry& entry = store.entry(ids.back());
        if (entry.value.kind != MetaValueKind::Text) {
            return false;
        }

        const std::span<const std::byte> text = store.arena().span(
            entry.value.data.span);
        out->assign(reinterpret_cast<const char*>(text.data()), text.size());
        return true;
    }


    static void add_c2pa_chain_trust_issues(ValidateResult* out,
                                            const ValidateOptions& options,
                                            const MetaStore& store)
    {
        if (!out || !options.verify_c2pa
            || options.verify_require_trusted_chain) {
            return;
        }
        if (out->read.jumbf.verify_status
            != C2paVerifyStatus::SignatureVerifiedOnly) {
            return;
        }

        std::string chain_status;
        if (!read_jumbf_field_text(store, "c2pa.verify.chain_status",
                                   &chain_status)) {
            return;
        }
        if (chain_status == "pass") {
            return;
        }

        std::string chain_reason;
        (void)read_jumbf_field_text(store, "c2pa.verify.chain_reason",
                                    &chain_reason);

        std::string message(
            "signature verified but certificate chain is not trusted");
        if (!chain_reason.empty()) {
            message.append(": ");
            message.append(chain_reason);
        }
        add_issue(out, ValidateIssueSeverity::Warning, "c2pa",
                  "untrusted_chain", message);
    }


    static void add_decode_status_issues(ValidateResult* out,
                                         const ValidateOptions& options)
    {
        if (!out) {
            return;
        }

        if (out->read.scan.status == ScanStatus::OutputTruncated) {
            add_issue(out, ValidateIssueSeverity::Warning, "scan",
                      "output_truncated", "output_truncated");
        } else if (out->read.scan.status == ScanStatus::LimitExceeded) {
            add_issue(out, ValidateIssueSeverity::Error, "scan",
                      "limit_exceeded", "limit_exceeded");
        } else if (out->read.scan.status == ScanStatus::Malformed) {
            add_issue(out, ValidateIssueSeverity::Error, "scan", "malformed",
                      "malformed");
        }

        if (out->read.payload.status == PayloadStatus::OutputTruncated) {
            add_issue(out, ValidateIssueSeverity::Warning, "payload",
                      "output_truncated", "output_truncated");
        } else if (out->read.payload.status == PayloadStatus::Malformed) {
            add_issue(out, ValidateIssueSeverity::Error, "payload", "malformed",
                      "malformed");
        } else if (out->read.payload.status == PayloadStatus::LimitExceeded) {
            add_issue(out, ValidateIssueSeverity::Error, "payload",
                      "limit_exceeded", "limit_exceeded");
        }

        if (out->read.exif.status == ExifDecodeStatus::OutputTruncated) {
            add_issue(out, ValidateIssueSeverity::Warning, "exif",
                      "output_truncated", "output_truncated");
        } else if (out->read.exif.status == ExifDecodeStatus::Malformed) {
            add_issue(out, ValidateIssueSeverity::Error, "exif", "malformed",
                      "malformed");
        } else if (out->read.exif.status == ExifDecodeStatus::LimitExceeded) {
            add_issue(out, ValidateIssueSeverity::Error, "exif",
                      "limit_exceeded", "limit_exceeded");
        } else if (out->read.exif.limit_reason != ExifLimitReason::None) {
            add_issue(out, ValidateIssueSeverity::Warning, "exif",
                      "part_skipped",
                      "an oversized directory, table or value was skipped");
        }

        if (out->read.xmp.status == XmpDecodeStatus::OutputTruncated) {
            add_issue(out, ValidateIssueSeverity::Warning, "xmp",
                      "output_truncated", "output_truncated");
            add_issue(
                out, ValidateIssueSeverity::Warning, "xmp",
                "invalid_or_malformed_xml_text",
                "xmp output was truncated due malformed XML or unsafe text");
        } else if (out->read.xmp.status == XmpDecodeStatus::Malformed) {
            add_issue(out, ValidateIssueSeverity::Error, "xmp", "malformed",
                      "malformed");
        } else if (out->read.xmp.status == XmpDecodeStatus::LimitExceeded) {
            add_issue(out, ValidateIssueSeverity::Error, "xmp",
                      "limit_exceeded", "limit_exceeded");
        }

        if (out->read.exr.status == ExrDecodeStatus::Malformed) {
            add_issue(out, ValidateIssueSeverity::Error, "exr", "malformed",
                      "malformed");
        } else if (out->read.exr.status == ExrDecodeStatus::LimitExceeded) {
            add_issue(out, ValidateIssueSeverity::Error, "exr",
                      "limit_exceeded", "limit_exceeded");
        }

        if (out->read.jumbf.status == JumbfDecodeStatus::Malformed) {
            add_issue(out, ValidateIssueSeverity::Error, "jumbf", "malformed",
                      "malformed");
        } else if (out->read.jumbf.status == JumbfDecodeStatus::LimitExceeded) {
            add_issue(out, ValidateIssueSeverity::Error, "jumbf",
                      "limit_exceeded", "limit_exceeded");
        }

        if (options.verify_c2pa) {
            switch (out->read.jumbf.verify_status) {
            case C2paVerifyStatus::InvalidSignature:
                add_issue(out, ValidateIssueSeverity::Error, "c2pa",
                          "invalid_signature", "invalid_signature");
                break;
            case C2paVerifyStatus::VerificationFailed:
                add_issue(out, ValidateIssueSeverity::Error, "c2pa",
                          "verification_failed", "verification_failed");
                break;
            case C2paVerifyStatus::BackendUnavailable:
                add_issue(out, ValidateIssueSeverity::Error, "c2pa",
                          "backend_unavailable", "backend_unavailable");
                break;
            case C2paVerifyStatus::DisabledByBuild:
                add_issue(out, ValidateIssueSeverity::Error, "c2pa",
                          "disabled_by_build", "disabled_by_build");
                break;
            case C2paVerifyStatus::NoSignatures:
                add_issue(out, ValidateIssueSeverity::Error, "c2pa",
                          "no_signatures", "no_signatures");
                break;
            case C2paVerifyStatus::NotImplemented:
                add_issue(out, ValidateIssueSeverity::Error, "c2pa",
                          "not_implemented", "not_implemented");
                break;
            case C2paVerifyStatus::NotRequested:
                add_issue(out, ValidateIssueSeverity::Error, "c2pa",
                          "not_requested", "not_requested");
                break;
            case C2paVerifyStatus::SignatureVerifiedOnly:
                add_issue(out, ValidateIssueSeverity::Error, "c2pa",
                          "signature_verified_only", "signature_verified_only");
                break;
            case C2paVerifyStatus::Verified: break;
            }
        }
    }

}  // namespace


ValidateResult
validate_file(const char* path, const ValidateOptions& options) noexcept
{
    ValidateResult out;

    if (!path || !*path) {
        out.status = ValidateStatus::OpenFailed;
        add_issue(&out, ValidateIssueSeverity::Error, "file", "open_failed",
                  "open_failed");
        tally_issues(&out);
        out.failed = true;
        return out;
    }

    MappedFile file;
    const MappedFileStatus map_status
        = file.open_with_size(path, options.policy.max_file_bytes,
                              out.file_size);
    if (map_status != MappedFileStatus::Ok) {
        if (map_status == MappedFileStatus::TooLarge) {
            out.status = ValidateStatus::TooLarge;
            add_issue(&out, ValidateIssueSeverity::Error, "file", "too_large",
                      "too_large");
        } else if (map_status == MappedFileStatus::OpenFailed) {
            out.status = ValidateStatus::OpenFailed;
            add_issue(&out, ValidateIssueSeverity::Error, "file", "open_failed",
                      "open_failed");
        } else {
            out.status = ValidateStatus::ReadFailed;
            add_issue(&out, ValidateIssueSeverity::Error, "file", "read_failed",
                      "read_failed");
        }
        tally_issues(&out);
        out.failed = true;
        return out;
    }

    out.status = ValidateStatus::Ok;

    SimpleMetaDecodeOptions decode_options;
    apply_resource_policy(options.policy, &decode_options.exif,
                          &decode_options.payload);
    apply_resource_policy(options.policy, &decode_options.xmp,
                          &decode_options.exr, &decode_options.jumbf,
                          &decode_options.icc, &decode_options.iptc,
                          &decode_options.photoshop_irb);
    decode_options.xmp.malformed_mode = XmpDecodeMalformedMode::OutputTruncated;
    decode_options.exif.include_pointer_tags = options.include_pointer_tags;
    decode_options.exif.decode_makernote     = options.decode_makernote;
    decode_options.exif.decode_printim       = options.decode_printim;
    decode_options.exif.decode_embedded_containers = true;
    decode_options.payload.decompress              = options.decompress;
    decode_options.jumbf.verify_c2pa               = options.verify_c2pa;
    decode_options.jumbf.verify_backend            = options.verify_backend;
    decode_options.jumbf.verify_require_trusted_chain
        = options.verify_require_trusted_chain;
    decode_options.jumbf.verify_require_resolved_references
        = options.verify_require_resolved_references;

    OpenMetaResourcePolicy normalized_policy = options.policy;
    normalize_resource_policy(&normalized_policy);
    const uint64_t max_block_retry = std::min<uint64_t>(
        normalized_policy.payload_limits.max_container_blocks,
        validate_block_retry_cap(normalized_policy));
    decode_options.payload.limits.max_container_blocks = static_cast<uint32_t>(
        max_block_retry);
    const uint64_t max_ifd_retry = static_cast<uint64_t>(
        normalized_policy.exif_limits.max_ifds);
    const uint64_t max_payload_retry
        = normalized_policy.payload_limits.max_output_bytes;

    std::vector<ContainerBlockRef> blocks(128);
    std::vector<ExifIfdRef> ifd_refs(256);
    std::vector<std::byte> payload(1024 * 1024);
    std::vector<uint32_t> payload_parts(16384);

    MetaStore store;
    detail::XmpPacketReadState packets;
    out.read = detail::simple_meta_read_growing_tracked(
        file.bytes(), store, blocks, ifd_refs, payload, payload_parts,
        decode_options, options.include_xmp_sidecar ? &packets : nullptr);
    if (out.read.scan.status == ScanStatus::LimitExceeded
        && out.read.scan.needed > max_block_retry) {
        fail_validate_retry_growth(&out, "scan", out.read.scan.needed,
                                   max_block_retry, "scan");
        return out;
    }
    if (out.read.exif.status == ExifDecodeStatus::LimitExceeded
        && out.read.exif.ifds_needed > ifd_refs.size()
        && out.read.exif.ifds_needed > max_ifd_retry) {
        fail_validate_retry_growth(&out, "exif", out.read.exif.ifds_needed,
                                   max_ifd_retry, "ifd scratch");
        return out;
    }
    if (out.read.payload.status == PayloadStatus::LimitExceeded
        && max_payload_retry != 0U && out.read.payload.needed > payload.size()
        && out.read.payload.needed > max_payload_retry) {
        fail_validate_retry_growth(&out, "payload", out.read.payload.needed,
                                   max_payload_retry, "payload scratch");
        return out;
    }

    if (options.include_xmp_sidecar && !detail::read_limit_reached(out.read)) {
        const uint64_t cap
            = detail::sidecar_byte_limit(decode_options.xmp.limits,
                                         options.policy.max_file_bytes);
        for (const std::string& sp : detail::xmp_sidecar_candidates(path)) {
            if (sp.empty())
                continue;
            MappedFile sidecar;
            const MappedFileStatus st = sidecar.open(sp.c_str(), cap);
            if (st == MappedFileStatus::OpenFailed)
                continue;
            if (st == MappedFileStatus::TooLarge) {
                add_issue(&out, ValidateIssueSeverity::Error, "xmp_sidecar",
                          "too_large", "too_large");
                continue;
            }
            if (st != MappedFileStatus::Ok) {
                add_issue(&out, ValidateIssueSeverity::Error, "xmp_sidecar",
                          "read_failed", "read_failed");
                continue;
            }
            const XmpDecodeResult one
                = detail::decode_xmp_sidecar(sidecar.bytes(), store,
                                             decode_options, out.read, packets);
            if (one.status == XmpDecodeStatus::LimitExceeded)
                break;
        }
    }

    store.finalize();
    out.entries = static_cast<uint32_t>(store.entries().size());

    add_decode_status_issues(&out, options);
    add_c2pa_chain_trust_issues(&out, options, store);

    std::vector<CcmField> ccm_fields;
    std::vector<CcmIssue> ccm_issues;
    out.ccm        = collect_dng_ccm_fields(store, &ccm_fields, options.ccm,
                                            &ccm_issues);
    out.ccm_fields = static_cast<uint32_t>(ccm_fields.size());

    if (out.ccm.status == CcmQueryStatus::LimitExceeded) {
        add_issue(&out, ValidateIssueSeverity::Warning, "ccm", "limit_exceeded",
                  "limit_exceeded");
    }

    for (size_t i = 0; i < ccm_issues.size(); ++i) {
        const CcmIssue& issue = ccm_issues[i];
        add_issue(&out,
                  issue.severity == CcmIssueSeverity::Error
                      ? ValidateIssueSeverity::Error
                      : ValidateIssueSeverity::Warning,
                  "ccm", ccm_issue_code_name(issue.code), issue.message,
                  issue.ifd, issue.name, issue.tag);
    }

    tally_issues(&out);
    out.failed = (out.error_count != 0U)
                 || (options.warnings_as_errors && out.warning_count != 0U);
    return out;
}

}  // namespace openmeta
