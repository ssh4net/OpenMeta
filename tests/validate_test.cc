// SPDX-License-Identifier: Apache-2.0

#include "openmeta/validate.h"
#include "openmeta/mapped_file.h"
#include "../src/openmeta/crt_file_compat.h"
#include "test_environment.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#    include <io.h>
#else
#    include <sys/stat.h>
#    include <sys/types.h>
#    include <unistd.h>
#endif

namespace openmeta {
namespace {

    class ScopedFile final {
    public:
        explicit ScopedFile(std::string path)
            : path_(std::move(path))
        {
        }

        ScopedFile(const ScopedFile&)            = delete;
        ScopedFile& operator=(const ScopedFile&) = delete;

        ScopedFile(ScopedFile&& other) noexcept
            : path_(std::move(other.path_))
        {
            other.path_.clear();
        }

        ScopedFile& operator=(ScopedFile&& other) noexcept
        {
            if (this != &other) {
                cleanup();
                path_ = std::move(other.path_);
                other.path_.clear();
            }
            return *this;
        }

        ~ScopedFile() { cleanup(); }

        const std::string& path() const noexcept { return path_; }

    private:
        void cleanup() noexcept
        {
            if (!path_.empty()) {
                (void)std::remove(path_.c_str());
                path_.clear();
            }
        }

        std::string path_;
    };


    static std::string temp_root()
    {
        std::string tmp = ::openmeta::test::environment_variable_value("TMPDIR");
        if (tmp.empty()) {
            tmp = ::openmeta::test::environment_variable_value("TEMP");
        }
        if (tmp.empty()) {
            tmp = ::openmeta::test::environment_variable_value("TMP");
        }
        return tmp.empty() ? "/tmp" : tmp;
    }


    static std::string make_temp_path(const char* suffix)
    {
        static uint64_t seq = 0;
        seq += 1U;

        const uint64_t now = static_cast<uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());

        std::string path = temp_root();
        if (!path.empty() && path.back() != '/' && path.back() != '\\') {
            path.push_back('/');
        }

        char name[160];
        std::snprintf(name, sizeof(name), "openmeta_validate_%llu_%llu%s",
                      static_cast<unsigned long long>(now),
                      static_cast<unsigned long long>(seq),
                      suffix ? suffix : "");
        path.append(name);
        return path;
    }


    static bool write_bytes_file(const std::string& path,
                                 std::span<const std::byte> bytes)
    {
        std::FILE* f = ::openmeta::detail::open_binary_file(path.c_str(), "wb");
        if (!f) {
            return false;
        }
        if (!bytes.empty()) {
            const size_t n = std::fwrite(bytes.data(), 1, bytes.size(), f);
            if (n != bytes.size()) {
                std::fclose(f);
                return false;
            }
        }
        return std::fclose(f) == 0;
    }


    static bool write_text_file(const std::string& path, std::string_view text)
    {
        std::FILE* f = ::openmeta::detail::open_binary_file(path.c_str(), "wb");
        if (!f) {
            return false;
        }
        if (!text.empty()) {
            const size_t n = std::fwrite(text.data(), 1, text.size(), f);
            if (n != text.size()) {
                std::fclose(f);
                return false;
            }
        }
        return std::fclose(f) == 0;
    }


    static bool write_sparse_file(const std::string& path, uint64_t size)
    {
        std::FILE* f = ::openmeta::detail::open_binary_file(path.c_str(), "wb");
        if (!f) {
            return false;
        }
        if (size == 0U) {
            return std::fclose(f) == 0;
        }

        const uint64_t last = size - 1U;
#if defined(_WIN32)
        if (last > static_cast<uint64_t>(std::numeric_limits<__int64>::max())
            || ::_fseeki64(f, static_cast<__int64>(last), SEEK_SET) != 0) {
            std::fclose(f);
            return false;
        }
#elif defined(_POSIX_VERSION)
        if (last > static_cast<uint64_t>(std::numeric_limits<off_t>::max())
            || ::fseeko(f, static_cast<off_t>(last), SEEK_SET) != 0) {
            std::fclose(f);
            return false;
        }
#else
        if (last > static_cast<uint64_t>(std::numeric_limits<long>::max())
            || std::fseek(f, static_cast<long>(last), SEEK_SET) != 0) {
            std::fclose(f);
            return false;
        }
#endif

        static constexpr unsigned char kZero = 0U;
        if (std::fwrite(&kZero, 1, 1, f) != 1U) {
            std::fclose(f);
            return false;
        }
        return std::fclose(f) == 0;
    }


    static std::vector<std::byte> make_minimal_jpeg()
    {
        return {
            std::byte { 0xFF },
            std::byte { 0xD8 },
            std::byte { 0xFF },
            std::byte { 0xD9 },
        };
    }


    static std::vector<std::byte> make_jpeg_with_truncated_exif_ifd()
    {
        // JPEG with APP1 Exif payload containing a TIFF header with a truncated
        // IFD entry count field.
        return {
            std::byte { 0xFF }, std::byte { 0xD8 }, std::byte { 0xFF },
            std::byte { 0xE1 }, std::byte { 0x00 }, std::byte { 0x11 },
            std::byte { 0x45 }, std::byte { 0x78 }, std::byte { 0x69 },
            std::byte { 0x66 }, std::byte { 0x00 }, std::byte { 0x00 },
            std::byte { 0x49 }, std::byte { 0x49 }, std::byte { 0x2A },
            std::byte { 0x00 }, std::byte { 0x08 }, std::byte { 0x00 },
            std::byte { 0x00 }, std::byte { 0x00 }, std::byte { 0x01 },
            std::byte { 0xFF }, std::byte { 0xD9 },
        };
    }


    static std::vector<std::byte>
    make_jpeg_with_oversized_printim(uint8_t entry_count)
    {
        const uint8_t printim_bytes = static_cast<uint8_t>(16U
                                                           + entry_count * 6U);
        const uint8_t header[]      = {
            0xFF,          0xD8,
            0xFF,          0xE1,
            0x00,          static_cast<uint8_t>(2U + 6U + 26U + printim_bytes),
            'E',           'x',
            'i',           'f',
            0x00,          0x00,
            'I',           'I',
            0x2A,          0x00,
            0x08,          0x00,
            0x00,          0x00,
            0x01,          0x00,
            0xA5,          0xC4,
            0x07,          0x00,
            printim_bytes, 0x00,
            0x00,          0x00,
            0x1A,          0x00,
            0x00,          0x00,
            0x00,          0x00,
            0x00,          0x00,
            'P',           'r',
            'i',           'n',
            't',           'I',
            'M',           0x00,
            '0',           '3',
            '0',           '0',
            0x00,          0x00,
            entry_count,   0x00,
        };
        std::vector<std::byte> out;
        for (size_t i = 0; i < sizeof(header); ++i) {
            out.push_back(std::byte { header[i] });
        }
        out.resize(out.size() + entry_count * 6U, std::byte { 0 });
        out.push_back(std::byte { 0xFF });
        out.push_back(std::byte { 0xD9 });
        return out;
    }


    static std::vector<std::byte> make_jpeg_with_com_segments(uint32_t count)
    {
        std::vector<std::byte> bytes;
        bytes.reserve(static_cast<size_t>(count) * 4U + 4U);
        bytes.push_back(std::byte { 0xFF });
        bytes.push_back(std::byte { 0xD8 });
        for (uint32_t i = 0; i < count; ++i) {
            bytes.push_back(std::byte { 0xFF });
            bytes.push_back(std::byte { 0xFE });
            bytes.push_back(std::byte { 0x00 });
            bytes.push_back(std::byte { 0x02 });
        }
        bytes.push_back(std::byte { 0xFF });
        bytes.push_back(std::byte { 0xD9 });
        return bytes;
    }


    static bool has_issue(const ValidateResult& result,
                          std::string_view category, std::string_view code)
    {
        for (size_t i = 0; i < result.issues.size(); ++i) {
            const ValidateIssue& issue = result.issues[i];
            if (issue.category == category && issue.code == code) {
                return true;
            }
        }
        return false;
    }

}  // namespace

TEST(MappedFileSecurity, RegularEmptyAndSymlinkFilesKeepTheirBehavior)
{
    const ScopedFile input(make_temp_path(".regular"));
    const std::vector<std::byte> bytes { std::byte { 'a' }, std::byte { 'b' } };
    ASSERT_TRUE(write_bytes_file(input.path(), bytes));
    MappedFile file;
    ASSERT_EQ(file.open(input.path().c_str()), MappedFileStatus::Ok);
    ASSERT_EQ(file.bytes().size(), 2U);
    EXPECT_EQ(file.bytes()[1], std::byte { 'b' });
    file.close();
    EXPECT_EQ(file.open(input.path().c_str(), 1U), MappedFileStatus::TooLarge);
    EXPECT_FALSE(file.is_open());
#if !defined(_WIN32)
    const ScopedFile link(make_temp_path(".link"));
    ASSERT_EQ(::symlink(input.path().c_str(), link.path().c_str()), 0);
    ASSERT_EQ(file.open(link.path().c_str()), MappedFileStatus::Ok);
    EXPECT_EQ(file.bytes().size(), 2U);
    file.close();
#endif
    ASSERT_TRUE(write_bytes_file(input.path(), {}));
    ASSERT_EQ(file.open(input.path().c_str()), MappedFileStatus::Ok);
    EXPECT_TRUE(file.is_open());
    EXPECT_EQ(file.size(), 0U);
    EXPECT_TRUE(file.bytes().empty());
}

TEST(MappedFileSecurity, RejectsNonRegularFilesWithoutBlocking)
{
    MappedFile file;
    EXPECT_EQ(file.open(temp_root().c_str()), MappedFileStatus::OpenFailed);
    EXPECT_FALSE(file.is_open());
#if defined(_WIN32)
    EXPECT_EQ(file.open("NUL"), MappedFileStatus::OpenFailed);
    EXPECT_FALSE(file.is_open());
#else
    EXPECT_EQ(file.open("/dev/null"), MappedFileStatus::OpenFailed);
    const ScopedFile fifo(make_temp_path(".fifo"));
    ASSERT_EQ(::mkfifo(fifo.path().c_str(), 0600), 0);
    // A regression must kill only the child, not hang the complete test suite.
    EXPECT_EXIT({
        ::alarm(3U);
        MappedFile child_file;
        const MappedFileStatus status = child_file.open(fifo.path().c_str());
        ::_exit(status == MappedFileStatus::OpenFailed ? 0 : 1);
    }, ::testing::ExitedWithCode(0), "");
    const ValidateResult result = validate_file(fifo.path().c_str(),
                                               ValidateOptions {});
    EXPECT_TRUE(has_issue(result, "file", "open_failed"));
#endif
}

TEST(ValidateFile, ReturnsOpenFailedForMissingPath)
{
    const std::string path = make_temp_path(".jpg");
    (void)std::remove(path.c_str());

    const ValidateResult result = validate_file(path.c_str(),
                                                ValidateOptions {});
    EXPECT_EQ(result.status, ValidateStatus::OpenFailed);
    EXPECT_TRUE(result.failed);
    EXPECT_GE(result.error_count, 1U);
    EXPECT_TRUE(has_issue(result, "file", "open_failed"));
}

TEST(ValidateFile, EnforcesMaxFileBytes)
{
    const std::string path = make_temp_path(".jpg");
    ASSERT_TRUE(write_bytes_file(path, make_minimal_jpeg()));
    const ScopedFile cleanup(path);

    ValidateOptions options;
    options.policy.max_file_bytes = 3U;
    const ValidateResult result   = validate_file(path.c_str(), options);
    EXPECT_EQ(result.status, ValidateStatus::TooLarge);
    EXPECT_TRUE(result.failed);
    EXPECT_EQ(result.file_size, 4U);
    EXPECT_GE(result.error_count, 1U);
    EXPECT_TRUE(has_issue(result, "file", "too_large"));
}

TEST(ValidateFile, ReportsMalformedExifAsError)
{
    const std::string path = make_temp_path(".jpg");
    ASSERT_TRUE(write_bytes_file(path, make_jpeg_with_truncated_exif_ifd()));
    const ScopedFile cleanup(path);

    const ValidateResult result = validate_file(path.c_str(),
                                                ValidateOptions {});
    EXPECT_EQ(result.status, ValidateStatus::Ok);
    EXPECT_EQ(result.read.exif.status, ExifDecodeStatus::Malformed);
    EXPECT_TRUE(result.failed);
    EXPECT_GE(result.error_count, 1U);
    EXPECT_TRUE(has_issue(result, "exif", "malformed"));
}


TEST(ValidateFile, ReportsSkippedExifPartAsWarning)
{
    const std::string path = make_temp_path(".jpg");
    ASSERT_TRUE(write_bytes_file(path, make_jpeg_with_oversized_printim(9U)));
    const ScopedFile cleanup(path);

    ValidateOptions options;
    const ValidateResult whole = validate_file(path.c_str(), options);
    EXPECT_EQ(whole.read.exif.status, ExifDecodeStatus::Ok);
    EXPECT_FALSE(has_issue(whole, "exif", "part_skipped"));

    options.policy.exif_limits.max_entries_per_ifd = 8U;
    const ValidateResult result = validate_file(path.c_str(), options);
    EXPECT_EQ(result.read.exif.status, ExifDecodeStatus::Ok);
    EXPECT_EQ(result.read.exif.limit_reason, ExifLimitReason::MaxEntriesPerIfd);
    EXPECT_FALSE(result.failed);
    EXPECT_EQ(result.error_count, 0U);
    EXPECT_TRUE(has_issue(result, "exif", "part_skipped"));
}


TEST(ValidateFile, ExplicitC2paVerificationFailsWhenNoManifestWasEvaluated)
{
    const std::string path = make_temp_path(".jpg");
    ASSERT_TRUE(write_bytes_file(path, make_minimal_jpeg()));
    const ScopedFile cleanup(path);

    ValidateOptions options;
    options.verify_c2pa         = true;
    const ValidateResult result = validate_file(path.c_str(), options);

    EXPECT_EQ(result.status, ValidateStatus::Ok);
    EXPECT_EQ(result.read.jumbf.verify_status, C2paVerifyStatus::NotRequested);
    EXPECT_TRUE(result.failed);
    EXPECT_GE(result.error_count, 1U);
    EXPECT_TRUE(has_issue(result, "c2pa", "not_requested"));
}

TEST(ValidateFile, ReportsLargeSparseFileSize)
{
    const std::string path                = make_temp_path(".bin");
    static constexpr uint64_t kSparseSize = 0x80000010ULL;
    ASSERT_TRUE(write_sparse_file(path, kSparseSize));
    const ScopedFile cleanup(path);

    ValidateOptions options;
    options.policy.max_file_bytes = 1U;

    const ValidateResult result = validate_file(path.c_str(), options);
    EXPECT_EQ(result.status, ValidateStatus::TooLarge);
    EXPECT_TRUE(result.failed);
    EXPECT_EQ(result.file_size, kSparseSize);
    EXPECT_TRUE(has_issue(result, "file", "too_large"));
}

TEST(ValidateFile, EnforcesPacketLimitWhenOpeningSidecars)
{
    const std::string jpeg = make_temp_path(".jpg");
    ASSERT_TRUE(write_bytes_file(jpeg, make_minimal_jpeg()));
    const ScopedFile cleanup_jpeg(jpeg);
    const std::string sidecar = jpeg + ".xmp";
    ASSERT_TRUE(write_text_file(sidecar, "<xmpmeta/>"));
    const ScopedFile cleanup_sidecar(sidecar);

    ValidateOptions options;
    options.include_xmp_sidecar               = true;
    options.policy.xmp_limits.max_input_bytes = 9U;
    const ValidateResult rejected = validate_file(jpeg.c_str(), options);
    EXPECT_TRUE(rejected.failed);
    EXPECT_TRUE(has_issue(rejected, "xmp_sidecar", "too_large"));
    options.policy.xmp_limits.max_input_bytes = 10U;
    const ValidateResult fit = validate_file(jpeg.c_str(), options);
    EXPECT_FALSE(has_issue(fit, "xmp_sidecar", "too_large"));
}

TEST(ValidateFile, WarningsAsErrorsPromotesFailure)
{
    const std::string jpeg_path = make_temp_path(".jpg");
    ASSERT_TRUE(write_bytes_file(jpeg_path, make_minimal_jpeg()));
    const ScopedFile cleanup_jpeg(jpeg_path);

    const std::string sidecar_path = jpeg_path.substr(0, jpeg_path.size() - 4)
                                     + ".xmp";
    ASSERT_TRUE(write_text_file(sidecar_path, "<x:xmpmeta><rdf:RDF>"));
    const ScopedFile cleanup_sidecar(sidecar_path);

    ValidateOptions loose;
    loose.include_xmp_sidecar        = true;
    const ValidateResult warn_result = validate_file(jpeg_path.c_str(), loose);
    EXPECT_EQ(warn_result.status, ValidateStatus::Ok);
    EXPECT_FALSE(warn_result.failed);
    EXPECT_EQ(warn_result.error_count, 0U);
    EXPECT_GE(warn_result.warning_count, 1U);
    EXPECT_EQ(warn_result.read.xmp.status, XmpDecodeStatus::OutputTruncated);
    EXPECT_TRUE(has_issue(warn_result, "xmp", "output_truncated"));
    EXPECT_TRUE(has_issue(warn_result, "xmp", "invalid_or_malformed_xml_text"));

    ValidateOptions strict             = loose;
    strict.warnings_as_errors          = true;
    const ValidateResult strict_result = validate_file(jpeg_path.c_str(),
                                                       strict);
    EXPECT_EQ(strict_result.status, ValidateStatus::Ok);
    EXPECT_TRUE(strict_result.failed);
    EXPECT_EQ(strict_result.error_count, 0U);
    EXPECT_GE(strict_result.warning_count, 1U);
}

TEST(ValidateFile, RejectsExcessiveScanScratchGrowth)
{
    const std::string path = make_temp_path(".jpg");
    ASSERT_TRUE(write_bytes_file(path, make_jpeg_with_com_segments(131073U)));
    const ScopedFile cleanup(path);

    const ValidateResult result = validate_file(path.c_str(),
                                                ValidateOptions {});
    EXPECT_EQ(result.status, ValidateStatus::ReadFailed);
    EXPECT_TRUE(result.failed);
    EXPECT_GE(result.error_count, 1U);
    EXPECT_TRUE(has_issue(result, "scan", "scratch_limit_exceeded"));
}

}  // namespace openmeta
