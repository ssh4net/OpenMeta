// SPDX-License-Identifier: Apache-2.0

#include "../openmeta/atomic_file_internal.h"
#include "openmeta/build_info.h"
#include "openmeta/exif_tiff_serialize.h"
#include "openmeta/iptc_iim_serialize.h"
#include "openmeta/mapped_file.h"
#include "openmeta/metadata_create_only.h"
#include "openmeta/metadata_named.h"
#include "openmeta/metadata_named_editing.h"
#include "openmeta/metadata_template.h"
#include "openmeta/xmp_dump.h"

#include <cstdio>
#include <optional>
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
        "metacreate --format exif|iptc|xmp|jpeg-com|png-text --output NEW [--preferred] FIELDS\n"
        "metacreate --format exv --output NEW [--preferred] [--synchronize] FIELDS\n"
        "metacreate --input IMAGE --output NEW [--preferred] [--synchronize] FIELDS\n"
        "metacreate --input IMAGE --output NEW --edit add|replace|remove|append [--preferred] [--synchronize] FIELDS\n"
        "IMAGE accepts JPEG, classic TIFF, PNG, still WebP, JP2 or PSD v1.\n"
        "PNG, WebP and JP2 accept EXIF and XMP. PNG also accepts native text.\n"
        "PSD v1 accepts EXIF except Orientation, XMP and IPTC IIM.\n"
        "FIELDS accepts NAME=VALUE arguments or one --json FILE or --csv FILE.\n"
        "Use --source-file LABEL to select an exact SourceFile row without opening that path.\n"
        "Template fields precede command-line assignments. Repeating a singleton fails.\n"
        "jpeg-com and png-text emit only COM markers and iTXt chunks, respectively.\n"
        "exv combines EXIF, IPTC, XMP and JPEG comments in one sidecar.\n"
        "Use qualified names such as IFD0:Artist or XMP-dc:Title-fr.\n"
        "Repeat list fields for multiple items. Append # for numeric enum codes.\n"
        "--preferred also accepts names without a group. --input adds missing fields only unless --edit is supplied.\n"
        "--edit requires an explicit mode. Remove fields are bare names without values.\n"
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
    const char* template_path              = nullptr;
    const char* source_file                = nullptr;
    MetadataTemplateFormat template_format = MetadataTemplateFormat::Json;
    MetadataTemplate imported;
    std::string_view format;
    std::optional<MetadataNamedEditMode> edit_mode;
    MetadataNamedOptions options;
    std::vector<MetadataAssignment> fields;
    std::vector<XmpNamespacePrefix> namespaces;
    std::vector<MetadataNamedXmpField> schema;
};

bool
has_option_value(int argc, const char* const* argv, int index)
{
    if (index + 1 >= argc)
        return false;
    const std::string_view value(argv[index + 1]);
    return !value.empty() && !value.starts_with("--");
}

bool
parse(int argc, const char* const* argv, Command* command)
{
    std::vector<std::string_view> raw_fields;
    raw_fields.reserve(kMetadataCreationMaxFields);
    for (int i = 1; i < argc; ++i) {
        std::string_view arg(argv[i]);
        if (arg == "--input" && has_option_value(argc, argv, i)
            && !command->input)
            command->input = argv[++i];
        else if (arg == "--output" && has_option_value(argc, argv, i)
                 && !command->output)
            command->output = argv[++i];
        else if ((arg == "--json" || arg == "--csv")
                 && has_option_value(argc, argv, i)
                 && !command->template_path) {
            command->template_path   = argv[++i];
            command->template_format = arg == "--json"
                                           ? MetadataTemplateFormat::Json
                                           : MetadataTemplateFormat::Csv;
        } else if (arg == "--source-file" && has_option_value(argc, argv, i)
                   && !command->source_file)
            command->source_file = argv[++i];
        else if (arg == "--edit" && has_option_value(argc, argv, i)
                 && !command->edit_mode) {
            const std::string_view mode(argv[++i]);
            if (mode == "add")
                command->edit_mode = MetadataNamedEditMode::Add;
            else if (mode == "replace")
                command->edit_mode = MetadataNamedEditMode::Replace;
            else if (mode == "remove")
                command->edit_mode = MetadataNamedEditMode::Remove;
            else if (mode == "append")
                command->edit_mode = MetadataNamedEditMode::Append;
            else
                return false;
        } else if (arg == "--format" && has_option_value(argc, argv, i)
                   && command->format.empty()) {
            command->format = argv[++i];
            if (command->format != "exif" && command->format != "iptc"
                && command->format != "xmp" && command->format != "jpeg-com"
                && command->format != "png-text" && command->format != "exv")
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
            if (arg.empty() || raw_fields.size() == kMetadataCreationMaxFields)
                return false;
            raw_fields.push_back(arg);
        }
    }
    command->fields.reserve(raw_fields.size());
    for (const std::string_view field : raw_fields) {
        const size_t eq = field.find('=');
        if (command->edit_mode == MetadataNamedEditMode::Remove) {
            if (eq != std::string_view::npos)
                return false;
            command->fields.push_back({ field, {} });
        } else {
            if (eq == 0U || eq == std::string_view::npos)
                return false;
            command->fields.push_back(
                { field.substr(0U, eq), field.substr(eq + 1U) });
        }
    }
    command->options.xmp_namespaces = command->namespaces;
    command->options.xmp_fields     = command->schema;
    return (!command->options.synchronize || command->input
            || command->format == "exv")
           && command->output && *command->output
           && (!command->source_file
               || (command->template_path && *command->source_file))
           && (command->edit_mode != MetadataNamedEditMode::Remove
               || !command->template_path)
           && (!command->edit_mode || command->input)
           && (command->template_path ? *command->template_path != '\0'
                                      : !command->fields.empty())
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

int
report_named_edit_error(const MetadataNamedEditResult& result)
{
    std::string message = metadata_named_edit_status_name(result.status);
    if (!result.named.ok()) {
        message += ": ";
        message += metadata_named_status_name(result.named.status);
    }
    uint32_t failed_field = result.failed_field;
    if (failed_field == kInvalidMetadataCreationFieldIndex)
        failed_field = result.named.failed_field;
    return report_error(message.c_str(), failed_field);
}

int
load_template(Command* command)
{
    MappedFile file;
    const auto opened = file.open(command->template_path,
                                  kMetadataTemplateMaxInputBytes);
    if (opened != MappedFileStatus::Ok)
        return report_error(opened == MappedFileStatus::TooLarge
                                ? "template limit_exceeded"
                                : "cannot open template",
                            kInvalidMetadataCreationFieldIndex);
    const auto bytes  = file.bytes();
    const auto* text  = bytes.empty()
                            ? ""
                            : reinterpret_cast<const char*>(bytes.data());
    const auto result = parse_metadata_template(
        { text, bytes.size() }, command->template_format, &command->imported,
        command->source_file ? command->source_file : "");
    if (!result.ok()) {
        std::fprintf(stderr, "metacreate: template %s at byte %zu",
                     metadata_template_status_name(result.status),
                     result.offset);
        if (result.failed_field != kInvalidMetadataCreationFieldIndex)
            std::fprintf(stderr, " at field %u",
                         static_cast<unsigned>(result.failed_field));
        std::fputc('\n', stderr);
        return 1;
    }
    const auto imported = command->imported.assignments();
    if (imported.size() > kMetadataCreationMaxFields - command->fields.size())
        return report_error("limit_exceeded", kMetadataCreationMaxFields);
    command->fields.insert(command->fields.begin(), imported.begin(),
                           imported.end());
    return 0;
}

int
run(int argc, const char* const* argv)
{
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
    if (command.template_path && load_template(&command) != 0)
        return 1;
    std::vector<std::byte> output;
    uint32_t created   = 0U;
    uint32_t preserved = 0U;
    uint32_t rejected  = 0U;
    uint32_t removed   = 0U;
    if (command.edit_mode) {
        MappedFile input;
        if (input.open(command.input) != MappedFileStatus::Ok)
            return report_error("cannot open input",
                                kInvalidMetadataCreationFieldIndex);
        const auto result
            = edit_named_metadata(input.bytes(), *command.edit_mode,
                                  command.fields, &output, command.options);
        if (!result.ok())
            return report_named_edit_error(result);
        created = result.added;
        removed = result.removed;
    } else if (command.input || command.format == "exv"
               || command.format == "jpeg-com"
               || command.format == "png-text") {
        MetadataCreateOnlyResult result;
        if (command.input) {
            MappedFile input;
            if (input.open(command.input) != MappedFileStatus::Ok)
                return report_error("cannot open input",
                                    kInvalidMetadataCreationFieldIndex);
            result = create_missing_metadata(input.bytes(), command.fields,
                                             &output, command.options);
        } else if (command.format == "exv") {
            result = create_metadata_exv(command.fields, &output,
                                         command.options);
        } else {
            const auto format = command.format == "jpeg-com"
                                    ? ContainerFormat::Jpeg
                                    : ContainerFormat::Png;
            result = create_metadata_text_frames(format, command.fields,
                                                 &output, command.options);
        }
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
    if (command.edit_mode)
        std::printf("added=%u removed=%u\n", static_cast<unsigned>(created),
                    static_cast<unsigned>(removed));
    else
        std::printf("created=%u preserved=%u rejected=%u\n",
                    static_cast<unsigned>(created),
                    static_cast<unsigned>(preserved),
                    static_cast<unsigned>(rejected));
    return 0;
}

}  // namespace

#if defined(_WIN32)
int
wmain(int argc, wchar_t** wide_argv)
{
    // Keep the UTF-8 backing storage alive for all views held by Command.
    std::vector<std::string> args(static_cast<size_t>(argc));
    std::vector<const char*> argv(args.size() + 1U, nullptr);
    for (size_t i = 0; i < args.size(); ++i) {
        const int count = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
                                                wide_argv[i], -1, nullptr, 0,
                                                nullptr, nullptr);
        if (count <= 0) {
            std::fputs("Invalid Unicode command-line argument.\n", stderr);
            return 2;
        }
        auto& arg = args[i];
        arg.resize(static_cast<size_t>(count));
        if (::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide_argv[i],
                                  -1, arg.data(), count, nullptr, nullptr)
            != count) {
            std::fputs("Cannot convert command-line argument to UTF-8.\n",
                       stderr);
            return 2;
        }
        arg.pop_back();  // The count includes the terminator.
        argv[i] = arg.c_str();
    }
    return run(argc, argv.data());
}
#else
int
main(int argc, char** argv)
{
    return run(argc, argv);
}
#endif
