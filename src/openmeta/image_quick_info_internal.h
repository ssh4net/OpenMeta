// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "openmeta/image_quick_info.h"

namespace openmeta::quick_internal {

struct Reader final {
    RandomAccessSourceRange source;
    RandomAccessReadWindow window;
    RandomAccessReadState* input;
    RandomAccessReadLimits limits;
    RandomAccessReadWindowOptions options;
    QuickInfoStatus status = QuickInfoStatus::Ok;
    Reader* parent = nullptr;  // Reuse the file window for a bounded TIFF range.

    // The next read may invalidate the returned view.
    std::span<const std::byte> read(uint64_t offset, size_t count) noexcept;
    bool fail(QuickInfoStatus reason) noexcept;
};

ScanResult
scan_quick_boxes(Reader& reader, ContainerFormat& format,
                 std::span<ContainerBlockRef> blocks) noexcept;

enum class QuickIfd : uint8_t { Ifd0, Exif, Gps };

struct ExifRange final {
    uint64_t offset = 0U;
    uint64_t size   = 0U;
};

bool
read_quick_exif(Reader& reader, QuickInfoFields fields, QuickIfd root,
                ImageQuickInfo& info) noexcept;
bool
read_quick_header(Reader& reader, ContainerFormat format, bool check_dimensions,
                  bool find_exif, ImageDimensions& dimensions,
                  ExifRange& exif) noexcept;

}  // namespace openmeta::quick_internal
