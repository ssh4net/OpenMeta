// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "openmeta/container_scan.h"

namespace openmeta::detail {

/// For selective file edits, include JPEG segments between scans and reject
/// truncated framing or unrecognized signatures on metadata being edited.
ScanResult
scan_editable_metadata(ContainerFormat format, std::span<const std::byte> input,
                       std::span<ContainerBlockRef> blocks) noexcept;

}  // namespace openmeta::detail
