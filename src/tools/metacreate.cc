// SPDX-License-Identifier: Apache-2.0

#include "../openmeta/atomic_file_internal.h"
#include "openmeta/build_info.h"
#include "openmeta/exif_tiff_serialize.h"
#include "openmeta/iptc_iim_serialize.h"
#include "openmeta/mapped_file.h"
#include "openmeta/metadata_create_only.h"
#include "openmeta/metadata_named.h"
#include "openmeta/xmp_dump.h"

#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace openmeta;

void
usage(FILE* stream)
{
    std::fputs(
        "metacreate --list\n"
        "metacreate --format exif|iptc|xmp --output NEW [--preferred] NAME=VALUE ...\n"
        "metacreate --input JPEG_OR_TIFF --output NEW [--preferred] [--synchronize] NAME=VALUE ...\n"
        "Use qualified names such as IFD0:Artist or XMP-dc:Title-fr.\n"
        "Repeat list fields for multiple items. Append # for numeric enum codes.\n"
        "--preferred also accepts names without a group. --input adds missing fields only.\n"
        "--synchronize reconciles supported fields across selected image carriers.\n"
        "Replace [] in a listed name with [1], [2], ... for successive records.\n"
        "--xmp-namespace PREFIX=URI binds a custom namespace for this request.\n"
        "--xmp-field XMP-PREFIX:PATH=TYPE declares text, struct, bag, seq or lang_alt.\n"
        "Output must be a new file. No metadata is read from a donor image.\n",
        stream);
}

void
print_text(std::string_view text)
{
    if (!text.empty())
        std::fwrite(text.data(), 1U, text.size(), stdout);
}

void
list_tags()
{
    std::puts("name\talias\ttype\trepeatable\tlocalized\tchoices");
    for (const auto& tag : metadata_creation_tags()) {
        print_text(tag.name);
        std::putchar('\t');
        print_text(tag.alias);
        std::putchar('\t');
        print_text(tag.type);
        std::printf("\t%d\t%d\t", tag.repeatable ? 1 : 0,
                    tag.localized ? 1 : 0);
        for (size_t i = 0; i < tag.choices.size(); ++i) {
            const auto& choice = tag.choices[i];
            if (i)
                std::putchar('|');
            std::printf("%u=", static_cast<unsigned>(choice.value));
            print_text(choice.label);
        }
        std::putchar('\n');
    }
}

bool
serialize(const MetaStore& store, std::string_view format,
          std::span<const XmpNamespacePrefix> namespaces,
          std::vector<std::byte>* output)
{
    const auto kind = format == "exif"   ? MetaKeyKind::ExifTag
                      : format == "iptc" ? MetaKeyKind::IptcDataset
                                         : MetaKeyKind::XmpProperty;
    for (const Entry& entry : store.entries())
        if (entry.key.kind != kind)
            return false;
    if (kind == MetaKeyKind::ExifTag) {
        const auto size = serialize_exif_tiff(store, {});
        if (size.status != ExifTiffSerializeStatus::OutputTruncated)
            return false;
        output->resize(static_cast<size_t>(size.needed));
        const auto result = serialize_exif_tiff(store, *output);
        return result.ok() && result.written == size.needed
               && result.entries_skipped == 0U;
    }
    if (kind == MetaKeyKind::IptcDataset) {
        const auto size = serialize_iptc_iim(store, {});
        if (size.status != IptcIimSerializeStatus::OutputTruncated)
            return false;
        output->resize(static_cast<size_t>(size.needed));
        const auto result = serialize_iptc_iim(store, *output);
        return result.ok() && result.written == size.needed
               && result.entries_serialized == store.entries().size();
    }
    XmpPortableOptions options;
    options.include_existing_xmp    = true;
    options.existing_namespace_policy
        = XmpExistingNamespacePolicy::PreserveCustom;
    options.preferred_prefixes.assign(namespaces.begin(), namespaces.end());
    options.include_exif            = false;
    options.include_iptc            = false;
    options.limits.max_output_bytes = 64ULL * 1024U * 1024U;
    const auto size                 = dump_xmp_portable(store, {}, options);
    if (size.status != XmpDumpStatus::OutputTruncated)
        return false;
    output->resize(static_cast<size_t>(size.needed));
    const auto result = dump_xmp_portable(store, *output, options);
    return result.status == XmpDumpStatus::Ok && result.written == size.needed;
}

struct Command final {
    const char* input  = nullptr;
    const char* output = nullptr;
    std::string_view format;
    MetadataNamedOptions options;
    std::vector<MetadataAssignment> fields;
    std::vector<XmpNamespacePrefix> namespaces;
    std::vector<MetadataNamedXmpField> schema;
};

bool
parse(int argc, char** argv, Command* command)
{
    command->fields.reserve(kMetadataCreationMaxFields);
    for (int i = 1; i < argc; ++i) {
        std::string_view arg(argv[i]);
        if (arg == "--input" && i + 1 < argc && !command->input)
            command->input = argv[++i];
        else if (arg == "--output" && i + 1 < argc && !command->output)
            command->output = argv[++i];
        else if (arg == "--format" && i + 1 < argc && command->format.empty()) {
            command->format = argv[++i];
            if (command->format != "exif" && command->format != "iptc"
                && command->format != "xmp")
                return false;
        } else if (arg == "--preferred")
            command->options.preferred = true;
        else if (arg == "--synchronize")
            command->options.synchronize = true;
        else if ((arg == "--xmp-namespace" || arg == "--xmp-field")
                 && i + 1 < argc) {
            const std::string_view spec(argv[++i]);
            const size_t sep = spec.find('=');
            if (sep == 0U || sep == std::string_view::npos
                || sep + 1U == spec.size())
                return false;
            const auto name  = spec.substr(0U, sep);
            const auto value = spec.substr(sep + 1U);
            if (arg == "--xmp-namespace") {
                if (command->namespaces.size() >= kMaxXmpNamespacePrefixes
                    || name.size() > kMaxXmpNamespacePrefixBytes
                    || value.size() > kMaxXmpNamespaceUriBytes)
                    return false;
                command->namespaces.push_back(
                    { std::string(value), std::string(name) });
            } else {
                XmpContainerKind kind;
                if (command->schema.size() >= kMetadataCreationMaxFields
                    || !metadata_named_xmp_kind(value, &kind))
                    return false;
                command->schema.push_back({ name, kind });
            }
        } else {
            if (arg.starts_with("--"))
                return false;
            if (arg.starts_with('-'))
                arg.remove_prefix(1U);
            const size_t eq = arg.find('=');
            if (eq == 0U || eq == std::string_view::npos
                || command->fields.size() == kMetadataCreationMaxFields)
                return false;
            command->fields.push_back(
                { arg.substr(0U, eq), arg.substr(eq + 1U) });
        }
    }
    command->options.xmp_namespaces = command->namespaces;
    command->options.xmp_fields     = command->schema;
    return (!command->options.synchronize || command->input) && command->output
           && *command->output && !command->fields.empty()
           && (command->input ? (*command->input && command->format.empty())
                              : !command->format.empty());
}

int
report_error(const char* message, uint32_t index)
{
    std::fprintf(stderr, "metacreate: %s", message);
    if (index != kInvalidMetadataCreationFieldIndex)
        std::fprintf(stderr, " at field %u", static_cast<unsigned>(index));
    std::fputc('\n', stderr);
    return 1;
}

}  // namespace

int
main(int argc, char** argv)
{
    using namespace openmeta;
    if (argc == 2 && std::string_view(argv[1]) == "--version") {
        std::string version;
        std::string compiler;
        format_build_info_lines(build_info(), &version, &compiler);
        std::puts(version.c_str());
        std::puts(compiler.c_str());
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--list") {
        list_tags();
        return std::ferror(stdout) ? 1 : 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        usage(stdout);
        return 0;
    }
    Command command;
    if (!parse(argc, argv, &command)) {
        usage(stderr);
        return 2;
    }
    std::vector<std::byte> output;
    uint32_t created   = 0U;
    uint32_t preserved = 0U;
    uint32_t rejected  = 0U;
    if (command.input) {
        MappedFile input;
        if (input.open(command.input) != MappedFileStatus::Ok)
            return report_error("cannot open input",
                                kInvalidMetadataCreationFieldIndex);
        const auto result = create_missing_metadata(input.bytes(),
                                                    command.fields, &output,
                                                    command.options);
        if (!result.ok())
            return report_error(
                result.named.ok()
                    ? metadata_create_only_status_name(result.status)
                    : metadata_named_status_name(result.named.status),
                result.failed_field);
        created   = result.created;
        preserved = result.preserved;
        rejected  = result.rejected;
    } else {
        MetaStore store;
        const auto result = create_named_metadata(command.fields, &store,
                                                  command.options);
        if (!result.ok())
            return report_error(metadata_named_status_name(result.status),
                                result.failed_field);
        if (!serialize(store, command.format, command.namespaces, &output))
            return report_error("cannot represent all fields in selected format",
                                kInvalidMetadataCreationFieldIndex);
        created = result.entries_created;
    }
    const auto status = detail::atomic_write_file_bytes(command.output, output,
                                                        false);
    if (status != detail::AtomicWriteStatus::Ok)
        return report_error(status == detail::AtomicWriteStatus::Exists
                                ? "output already exists"
                                : "cannot publish output",
                            kInvalidMetadataCreationFieldIndex);
    std::printf("created=%u preserved=%u rejected=%u\n",
                static_cast<unsigned>(created),
                static_cast<unsigned>(preserved),
                static_cast<unsigned>(rejected));
    return 0;
}
