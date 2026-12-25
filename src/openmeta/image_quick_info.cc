// SPDX-License-Identifier: Apache-2.0

#include "image_quick_info_internal.h"

#include "jp2_metadata_internal.h"
#include "openmeta/container_payload.h"

#include <cerrno>
#include <cstring>

#if defined(_WIN32)
#    include "windows_path_internal.h"
#else
#    include <fcntl.h>
#    include <sys/stat.h>
#    include <unistd.h>
#endif

namespace openmeta {
namespace quick_internal {

    static QuickInfoStatus input_status(RandomAccessReadCode code) noexcept
    {
        switch (code) {
        case RandomAccessReadCode::Ok: return QuickInfoStatus::Ok;
        case RandomAccessReadCode::InvalidArgument:
            return QuickInfoStatus::InvalidArgument;
        case RandomAccessReadCode::OutOfRange:
            return QuickInfoStatus::Malformed;
        case RandomAccessReadCode::RequestTooLarge:
        case RandomAccessReadCode::RequestLimitExceeded:
        case RandomAccessReadCode::ByteLimitExceeded:
            return QuickInfoStatus::LimitExceeded;
        case RandomAccessReadCode::ScratchTooSmall:
            return QuickInfoStatus::ScratchTooSmall;
        default: return QuickInfoStatus::IoError;
        }
    }

    bool Reader::fail(QuickInfoStatus reason) noexcept
    {
        if (status == QuickInfoStatus::Ok) {
            status = reason;
        }
        return false;
    }

    std::span<const std::byte> Reader::read(uint64_t offset,
                                            size_t count) noexcept
    {
        if (status != QuickInfoStatus::Ok) {
            return {};
        }
        if (offset > source.size || count > source.size - offset) {
            fail(QuickInfoStatus::Malformed);
            return {};
        }
        if (parent) {
            const uint64_t base = source.source_offset
                                  - parent->source.source_offset;
            const auto bytes = parent->read(base + offset, count);
            status           = parent->status;
            return bytes;
        }
        const RandomAccessViewResult view
            = random_access_read_view(source, offset, count, &window, input,
                                      limits, options);
        status = input_status(view.code);
        return view.bytes;
    }

    static uint32_t be32(const std::byte* p) noexcept
    {
        return (static_cast<uint32_t>(p[0]) << 24U)
               | (static_cast<uint32_t>(p[1]) << 16U)
               | (static_cast<uint32_t>(p[2]) << 8U)
               | static_cast<uint32_t>(p[3]);
    }

    static bool detect(Reader& reader, ContainerFormat& format) noexcept
    {
        const auto bytes
            = reader.read(0, static_cast<size_t>(reader.source.size < 12U
                                                     ? reader.source.size
                                                     : 12U));
        const std::byte* p = bytes.data();
        if (bytes.size() >= 2U && p[0] == std::byte { 0xff }
            && p[1] == std::byte { 0xd8 }) {
            format = ContainerFormat::Jpeg;
        } else if (bytes.size() >= 4U
                   && (std::memcmp(p, "II", 2) == 0
                       || std::memcmp(p, "MM", 2) == 0)) {
            format = ContainerFormat::Tiff;
        } else if (bytes.size() >= 8U
                   && std::memcmp(p, "\x89PNG\r\n\x1a\n", 8) == 0) {
            format = ContainerFormat::Png;
        } else if (bytes.size() >= 4U && std::memcmp(p, "8BPS", 4) == 0) {
            format = ContainerFormat::Psd;
        } else if (bytes.size() >= 4U && std::memcmp(p, "\0MRM", 4) == 0) {
            format = ContainerFormat::Mrw;
        } else if (bytes.size() >= 4U && std::memcmp(p, "FOVb", 4) == 0) {
            format = ContainerFormat::X3f;
        } else if (bytes.size() >= 8U && std::memcmp(p, "FUJIFILM", 8) == 0) {
            format = ContainerFormat::Raf;
        } else if (bytes.size() == 12U && std::memcmp(p, "RIFF", 4) == 0
                   && std::memcmp(p + 8U, "WEBP", 4) == 0) {
            format = ContainerFormat::Webp;
        } else if (bytes.size() == 12U && std::memcmp(p + 4U, "jP  ", 4) == 0) {
            format = ContainerFormat::Jp2;
        } else if (bytes.size() == 12U && std::memcmp(p + 4U, "JXL ", 4) == 0) {
            format = ContainerFormat::Jxl;
        } else if (bytes.size() >= 8U
                   && (std::memcmp(p + 4U, "ftyp", 4) == 0
                       || std::memcmp(p + 4U, "free", 4) == 0
                       || std::memcmp(p + 4U, "skip", 4) == 0
                       || std::memcmp(p + 4U, "wide", 4) == 0)) {
            // The BMFF scanner classifies the major and compatible brands together.
            format = ContainerFormat::Unknown;
        } else {
            return reader.fail(QuickInfoStatus::Unsupported);
        }
        return true;
    }

    static bool decode_range(Reader& reader, ExifRange range,
                             QuickInfoFields fields, QuickIfd root,
                             ImageQuickInfo& info) noexcept
    {
        if (range.offset > reader.source.size
            || range.size > reader.source.size - range.offset) {
            return reader.fail(QuickInfoStatus::Malformed);
        }
        Reader child { make_random_access_source_range(
                           reader.source.source,
                           reader.source.source_offset + range.offset,
                           range.size),
                       {},
                       reader.input,
                       reader.limits,
                       reader.options };
        child.parent = &reader;
        if (!read_quick_exif(child, fields, root, info)) {
            return reader.fail(child.status);
        }
        return true;
    }

    static bool read_mrw(Reader& reader, QuickInfoFields fields,
                         ImageQuickInfo& info) noexcept
    {
        const auto length = reader.read(4U, 4U);
        if (length.empty()) {
            return false;
        }
        const uint64_t end = 8ULL + be32(length.data());
        if (end > reader.source.size) {
            return reader.fail(QuickInfoStatus::Malformed);
        }
        uint64_t offset = 8U;
        for (uint32_t i = 0; offset < end; ++i) {
            if (i >= 65536U) {
                return reader.fail(QuickInfoStatus::LimitExceeded);
            }
            if (end - offset < 8U) {
                return reader.fail(QuickInfoStatus::Malformed);
            }
            const auto chunk = reader.read(offset, 8U);
            if (chunk.empty()) {
                return false;
            }
            offset += 8U;
            const uint32_t size = be32(chunk.data() + 4U);
            if (size > end - offset) {
                return reader.fail(QuickInfoStatus::Malformed);
            }
            if (std::memcmp(chunk.data(), "\0TTW", 4U) == 0) {
                return decode_range(reader, { offset, size }, fields,
                                    QuickIfd::Ifd0, info);
            }
            offset += size;
        }
        return true;
    }

    // Force the positional RAF/X3F paths even for memory sources. Their contiguous
    // counterparts can search image bodies for undeclared fallback signatures.
    // The same adapter charges reassembly reads to the original operation.
    static RandomAccessIoResult forward_read(void* context, uint64_t offset,
                                             std::span<std::byte> out) noexcept
    {
        Reader& reader = *static_cast<Reader*>(context);
        const RandomAccessReadCode code
            = random_access_read_exact(reader.source, offset, out, reader.input,
                                       reader.limits);
        if (code != RandomAccessReadCode::Ok) {
            reader.fail(input_status(code));
            return { RandomAccessIoCode::IoError, 0U };
        }
        return { RandomAccessIoCode::Ok, out.size() };
    }

    static RandomAccessSourceRange forward_source(Reader& reader) noexcept
    {
        reader.window.reset();
        return make_random_access_source_range(
            make_callback_random_access_source(reader.source.size, &reader,
                                               forward_read));
    }

    static constexpr uint32_t kBlockCapacity = 64U;

    static bool extract_exif(Reader& reader,
                             std::span<const ContainerBlockRef> blocks,
                             uint32_t index, const QuickInfoScratch& scratch,
                             QuickInfoFields fields,
                             ImageQuickInfo& info) noexcept
    {
        const bool compressed = blocks[index].compression
                                != BlockCompression::None;
        if (scratch.payload.empty()
            || (compressed && scratch.compressed.empty())) {
            return reader.fail(QuickInfoStatus::ScratchTooSmall);
        }
        std::array<uint32_t, kBlockCapacity> indices;
        const PayloadRandomAccessScratch buffers { reader.window.storage,
                                                   scratch.compressed,
                                                   reader.options };
        const PayloadRandomAccessResult result
            = extract_payload_random_access(forward_source(reader), blocks,
                                            index, scratch.payload, indices,
                                            buffers, {}, reader.limits);
        if (!result.input.ok()) {
            return reader.fail(input_status(result.input.code));
        }
        switch (result.payload.status) {
        case PayloadStatus::Ok: break;
        case PayloadStatus::OutputTruncated:
            return reader.fail(QuickInfoStatus::ScratchTooSmall);
        case PayloadStatus::Unsupported:
            return reader.fail(QuickInfoStatus::Unsupported);
        case PayloadStatus::Malformed:
            return reader.fail(QuickInfoStatus::Malformed);
        case PayloadStatus::LimitExceeded:
            return reader.fail(QuickInfoStatus::LimitExceeded);
        }
        std::span<const std::byte> bytes = scratch.payload.first(
            static_cast<size_t>(result.payload.written));
        if (compressed) {
            // JPEG XL Exif offset is relative to the end of the four-byte field.
            if (bytes.size() < 4U || be32(bytes.data()) > bytes.size() - 4U) {
                return reader.fail(QuickInfoStatus::Malformed);
            }
            bytes = bytes.subspan(4ULL + be32(bytes.data()));
        }
        Reader memory { make_random_access_source_range(
                            make_memory_random_access_source(bytes)),
                        {},
                        reader.input,
                        reader.limits,
                        reader.options };
        if (!read_quick_exif(memory, fields, QuickIfd::Ifd0, info)) {
            return reader.fail(memory.status);
        }
        return true;
    }

    static bool read_blocks(Reader& reader, ContainerFormat& format,
                            QuickInfoFields fields,
                            const QuickInfoScratch& scratch,
                            ImageQuickInfo& info) noexcept
    {
        std::array<ContainerBlockRef, kBlockCapacity> storage;
        ScanResult scan;
        const bool embedded = format == ContainerFormat::Raf
                              || format == ContainerFormat::X3f;
        if (embedded) {
            const ContainerRandomAccessScratch buffers { reader.window.storage,
                                                         reader.options };
            const auto source = forward_source(reader);
            const ContainerRandomAccessScanResult nested
                = format == ContainerFormat::Raf
                      ? scan_raf_random_access(source, storage, buffers,
                                               reader.limits)
                      : scan_x3f_random_access(source, storage, buffers,
                                               reader.limits);
            if (!nested.input.ok()) {
                return reader.fail(input_status(nested.input.code));
            }
            scan = nested.scan;
        } else {
            scan = scan_quick_boxes(reader, format, storage);
        }
        if (!reader.input->ok()) {
            return reader.fail(input_status(reader.input->code));
        }
        switch (scan.status) {
        case ScanStatus::Ok: break;
        case ScanStatus::Unsupported:
            return reader.fail(QuickInfoStatus::Unsupported);
        case ScanStatus::Malformed:
            return reader.fail(QuickInfoStatus::Malformed);
        case ScanStatus::LimitExceeded:
        case ScanStatus::OutputTruncated:
            return reader.fail(QuickInfoStatus::LimitExceeded);
        }

        const auto blocks = std::span<const ContainerBlockRef>(storage).first(
            scan.written);
        uint32_t selected    = kBlockCapacity;
        uint32_t canon_roots = 0U;
        for (uint32_t i = 0; i < scan.written; ++i) {
            const ContainerBlockRef& block = blocks[i];
            const bool brob                = block.kind
                                  == ContainerBlockKind::CompressedMetadata
                              && block.aux_u32 == fourcc('E', 'x', 'i', 'f');
            if ((!brob && block.kind != ContainerBlockKind::Exif)
                || block.part_index != 0U) {
                continue;
            }
            if (block.chunking == BlockChunking::Jp2UuidPayload) {
                // The scanner also labels GeoJP2 TIFF as EXIF. Only accept the
                // photographic EXIF UUID here, even if the GeoTIFF appears first.
                if (block.outer_size < 24U) {
                    return reader.fail(QuickInfoStatus::Malformed);
                }
                const auto first = reader.read(block.outer_offset, 4U);
                if (first.empty()) {
                    return false;
                }
                const uint64_t header = be32(first.data()) == 1U ? 16U : 8U;
                if (block.outer_size < header + 16U) {
                    return reader.fail(QuickInfoStatus::Malformed);
                }
                const auto uuid = reader.read(block.outer_offset + header, 16U);
                if (uuid.empty()) {
                    return false;
                }
                if (std::memcmp(uuid.data(), detail::kJp2UuidExif.data(), 16U)
                    != 0) {
                    continue;
                }
            }
            if (format == ContainerFormat::Cr3
                && block.id != fourcc('E', 'x', 'i', 'f')) {
                QuickIfd root = QuickIfd::Ifd0;
                if (block.id == fourcc('C', 'M', 'T', '2')) {
                    root = QuickIfd::Exif;
                } else if (block.id == fourcc('C', 'M', 'T', '4')) {
                    if (!has_quick_info_fields(fields, QuickInfoFields::Gps)) {
                        continue;
                    }
                    root = QuickIfd::Gps;
                } else if (block.id != fourcc('C', 'M', 'T', '1')) {
                    continue;
                }
                const uint32_t bit = 1U << static_cast<uint8_t>(root);
                if ((canon_roots & bit) != 0U) {
                    return reader.fail(QuickInfoStatus::Ambiguous);
                }
                canon_roots |= bit;
                if (!decode_range(reader,
                                  { block.data_offset, block.data_size },
                                  fields, root, info)) {
                    return false;
                }
                continue;
            }
            if (selected != kBlockCapacity) {
                return reader.fail(QuickInfoStatus::Ambiguous);
            }
            selected = i;
            if (embedded) {
                break;  // Declared preview EXIF takes precedence over FujiIFD.
            }
        }
        // Canon CMT directories describe the capture. Never merge them
        // with a separate EXIF item belonging to a rendered image.
        if (selected == kBlockCapacity || canon_roots != 0U) {
            return true;
        }
        const ContainerBlockRef& block = blocks[selected];
        if (block.part_count > 1U
            || block.compression != BlockCompression::None) {
            return extract_exif(reader, blocks, selected, scratch, fields,
                                info);
        }
        return decode_range(reader, { block.data_offset, block.data_size },
                            fields, QuickIfd::Ifd0, info);
    }

    static bool probe(Reader& reader, const QuickInfoOptions& options,
                      const QuickInfoScratch& scratch,
                      QuickInfoResult& result) noexcept
    {
        if (!detect(reader, result.format)) {
            return false;
        }
        const bool find_exif = options.mode != QuickInfoMode::HeaderOnly;
        const bool check
            = !find_exif
              || (options.mode == QuickInfoMode::CheckHeader
                  && has_quick_info_fields(options.fields,
                                           QuickInfoFields::Dimensions));
        ImageQuickInfo& info         = result.info;
        const ContainerFormat format = result.format;
        if (format == ContainerFormat::Jpeg || format == ContainerFormat::Png
            || format == ContainerFormat::Webp || format == ContainerFormat::Psd
            || (format == ContainerFormat::Jp2 && check)) {
            ExifRange range;
            if (!read_quick_header(reader, format, check,
                                   find_exif && format != ContainerFormat::Jp2,
                                   info.header_dimensions, range)) {
                return false;
            }
            if (range.size != 0U
                && !decode_range(reader, range, options.fields, QuickIfd::Ifd0,
                                 info)) {
                return false;
            }
            if (format == ContainerFormat::Jp2 && find_exif
                && !read_blocks(reader, result.format, options.fields, scratch,
                                info)) {
                return false;
            }
        } else if (!find_exif) {
            return reader.fail(QuickInfoStatus::Unsupported);
        } else if (format == ContainerFormat::Tiff) {
            if (!read_quick_exif(reader, options.fields, QuickIfd::Ifd0, info)) {
                return false;
            }
        } else if (format == ContainerFormat::Mrw) {
            if (!read_mrw(reader, options.fields, info)) {
                return false;
            }
        } else if (!read_blocks(reader, result.format, options.fields, scratch,
                                info)) {
            return false;
        }
        if (info.dimensions().valid()) {
            info.present = info.present | QuickInfoFields::Dimensions;
        }
        if (check) {
            const ImageDimensions header = info.header_dimensions;
            const ImageDimensions hint   = info.exif_dimensions.valid()
                                               ? info.exif_dimensions
                                               : info.ifd0_dimensions;
            if (!header.valid()) {
                result.header_check = QuickHeaderCheck::Unavailable;
            } else if (!hint.valid()) {
                result.header_check = QuickHeaderCheck::HeaderOnly;
            } else {
                result.header_check = header.width == hint.width
                                              && header.height == hint.height
                                          ? QuickHeaderCheck::Match
                                          : QuickHeaderCheck::Mismatch;
            }
        }
        return true;
    }

    static bool overlaps(std::span<const std::byte> a,
                         std::span<const std::byte> b) noexcept
    {
        if (a.empty() || b.empty()) {
            return false;
        }
        const uintptr_t x = reinterpret_cast<uintptr_t>(a.data());
        const uintptr_t y = reinterpret_cast<uintptr_t>(b.data());
        return x <= y ? y - x < a.size() : x - y < b.size();
    }

    static bool valid_buffers(const RandomAccessSourceRange& range,
                              const QuickInfoScratch& scratch) noexcept
    {
        const auto w = scratch.read_window;
        const auto p = scratch.payload;
        const auto c = scratch.compressed;
        if (overlaps(w, p) || overlaps(w, c) || overlaps(p, c)) {
            return false;
        }
        if (range.source.contiguous_data == nullptr) {
            return true;
        }
        const std::span<const std::byte> source(
            range.source.contiguous_data
                + static_cast<size_t>(range.source_offset),
            static_cast<size_t>(range.size));
        return !overlaps(source, w) && !overlaps(source, p)
               && !overlaps(source, c);
    }

#if defined(_WIN32)
    using FileHandle = HANDLE;
#else
    using FileHandle = int;
#endif

    static RandomAccessIoResult file_read(void* context, uint64_t offset,
                                          std::span<std::byte> out) noexcept
    {
        const FileHandle file = *static_cast<FileHandle*>(context);
        size_t done           = 0;
        while (done < out.size()) {
            const uint64_t pos     = offset + done;
            const size_t remaining = out.size() - done;
            const size_t count     = remaining > 0x40000000U ? 0x40000000U
                                                             : remaining;
#if defined(_WIN32)
            OVERLAPPED at {};
            at.Offset     = static_cast<DWORD>(pos);
            at.OffsetHigh = static_cast<DWORD>(pos >> 32U);
            DWORD n       = 0;
            if (!::ReadFile(file, out.data() + done, static_cast<DWORD>(count),
                            &n, &at)) {
                return { RandomAccessIoCode::IoError, done };
            }
#else
            const ssize_t n = ::pread(file, out.data() + done, count,
                                      static_cast<off_t>(pos));
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return { RandomAccessIoCode::IoError, done };
            }
#endif
            if (n == 0) {
                return { RandomAccessIoCode::SourceChanged, done };
            }
            done += static_cast<size_t>(n);
        }
        return { RandomAccessIoCode::Ok, done };
    }

}  // namespace quick_internal

QuickInfoResult
read_image_quick_info(const RandomAccessSourceRange& source,
                      const QuickInfoOptions& options,
                      const QuickInfoScratch& scratch) noexcept
{
    QuickInfoResult result;
    if (!random_access_source_range_valid(source)
        || !quick_internal::valid_buffers(source, scratch)
        || options.mode > QuickInfoMode::HeaderOnly
        || (options.mode != QuickInfoMode::HeaderOnly
            && (options.fields == QuickInfoFields::None
                || options.fields > QuickInfoFields::All))) {
        result.status = QuickInfoStatus::InvalidArgument;
        return result;
    }
    if (!scratch.read_window.empty() && scratch.read_window.size() < 1024U) {
        result.status = QuickInfoStatus::ScratchTooSmall;
        return result;
    }
    std::array<std::byte, 4096> local;
    RandomAccessReadWindow window;
    window.storage = scratch.read_window.empty() ? std::span<std::byte>(local)
                                                 : scratch.read_window;
    quick_internal::Reader reader { source, window, &result.input,
                                    options.limits, options.window_options };
    if (!quick_internal::probe(reader, options, scratch, result)
        || reader.status != QuickInfoStatus::Ok || !result.input.ok()) {
        result.info         = {};
        result.header_check = QuickHeaderCheck::NotRequested;
        result.status       = reader.status;
        if (result.status == QuickInfoStatus::Ok) {
            result.status = result.input.ok() ? QuickInfoStatus::Malformed
                                              : quick_internal::input_status(
                                                    result.input.code);
        }
    }
    return result;
}

QuickInfoResult
read_image_quick_info(const char* path, const QuickInfoOptions& options,
                      const QuickInfoScratch& scratch) noexcept
{
    QuickInfoResult result;
    if (!path || !*path) {
        result.status = QuickInfoStatus::InvalidArgument;
        return result;
    }
    result.status = QuickInfoStatus::IoError;
#if defined(_WIN32)
    const detail::WindowsPath native(path);
    if (!native.get())
        return result;
    HANDLE file = ::CreateFileW(native.get(), GENERIC_READ, FILE_SHARE_READ,
                                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                                nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return result;
    }
    LARGE_INTEGER length {};
    const bool regular = ::GetFileType(file) == FILE_TYPE_DISK
                         && ::GetFileSizeEx(file, &length)
                         && length.QuadPart >= 0;
    const uint64_t size = static_cast<uint64_t>(length.QuadPart);
#else
    int file = ::open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (file < 0) {
        return result;
    }
    struct stat st {};
    const bool regular = ::fstat(file, &st) == 0 && S_ISREG(st.st_mode)
                         && st.st_size >= 0;
    const uint64_t size = static_cast<uint64_t>(st.st_size);
#endif
    if (regular) {
        const auto source
            = make_callback_random_access_source(size, &file,
                                                 quick_internal::file_read);
        result = read_image_quick_info(make_random_access_source_range(source),
                                       options, scratch);
    }
#if defined(_WIN32)
    ::CloseHandle(file);
#else
    ::close(file);
#endif
    return result;
}

}  // namespace openmeta
