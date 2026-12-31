// SPDX-License-Identifier: Apache-2.0

namespace {

struct PyNamedText final {
    const char* data = nullptr;
    size_t size      = 0U;
};

struct PyNamedFieldView final {
    PyNamedText name;
    PyNamedText value;
};

struct PyNamedCreationRequest final {
    std::vector<std::string> names;
    std::vector<std::string> values;
    std::vector<MetadataAssignment> assignments;
    std::vector<XmpNamespacePrefix> namespaces;
    std::vector<std::string> declaration_names;
    std::vector<MetadataNamedXmpField> declarations;
    MetadataNamedOptions options;
};

[[noreturn]] static void
named_creation_input_error(MetadataNamedStatus status, uint32_t field_index,
                           const char* detail)
{
    std::string message = "metadata named creation failed: ";
    message += metadata_named_status_name(status);
    if (field_index != kInvalidMetadataCreationFieldIndex) {
        message += " at field ";
        message += std::to_string(field_index);
    }
    if (detail && detail[0] != '\0') {
        message += ": ";
        message += detail;
    }
    throw std::invalid_argument(message);
}

static size_t
named_sequence_size(nb::handle sequence, uint32_t max_fields)
{
    if (!PyList_Check(sequence.ptr()) && !PyTuple_Check(sequence.ptr())) {
        named_creation_input_error(MetadataNamedStatus::InvalidValue, 0U,
                                   "fields must be a list or tuple");
    }
    const Py_ssize_t count = PyTuple_Check(sequence.ptr())
                                 ? PyTuple_Size(sequence.ptr())
                                 : PyList_Size(sequence.ptr());
    if (count < 0) {
        throw nb::python_error();
    }
    if (static_cast<uint64_t>(count) > max_fields) {
        named_creation_input_error(MetadataNamedStatus::LimitExceeded,
                                   max_fields,
                                   "field count exceeds max_fields");
    }
    return static_cast<size_t>(count);
}

static nb::handle
named_sequence_item(nb::handle sequence, size_t index)
{
    const Py_ssize_t py_index = static_cast<Py_ssize_t>(index);
    PyObject* item            = PyTuple_Check(sequence.ptr())
                                    ? PyTuple_GetItem(sequence.ptr(), py_index)
                                    : PyList_GetItem(sequence.ptr(), py_index);
    if (!item) {
        throw nb::python_error();
    }
    return nb::handle(item);
}

static void
named_pair_size(nb::handle pair, uint32_t field_index)
{
    if (!PyTuple_Check(pair.ptr()) && !PyList_Check(pair.ptr())) {
        named_creation_input_error(MetadataNamedStatus::InvalidValue,
                                   field_index,
                                   "each field must be a (name, value) pair");
    }
    const Py_ssize_t count = PyTuple_Check(pair.ptr())
                                 ? PyTuple_Size(pair.ptr())
                                 : PyList_Size(pair.ptr());
    if (count < 0) {
        throw nb::python_error();
    }
    if (count != 2) {
        named_creation_input_error(
            MetadataNamedStatus::InvalidValue, field_index,
            "each field must contain exactly two strings");
    }
}

static PyNamedText
named_python_text(nb::handle value, uint32_t field_index, size_t max_bytes,
                  const char* description)
{
    if (!PyUnicode_Check(value.ptr())) {
        named_creation_input_error(MetadataNamedStatus::InvalidValue,
                                   field_index, description);
    }
    const Py_ssize_t character_count = PyUnicode_GetLength(value.ptr());
    if (character_count < 0) {
        throw nb::python_error();
    }
    if (static_cast<uint64_t>(character_count) > max_bytes) {
        named_creation_input_error(MetadataNamedStatus::LimitExceeded,
                                   field_index, description);
    }
    Py_ssize_t byte_count = 0;
    const char* utf8      = PyUnicode_AsUTF8AndSize(value.ptr(), &byte_count);
    if (!utf8) {
        if (PyErr_ExceptionMatches(PyExc_UnicodeEncodeError)) {
            PyErr_Clear();
            named_creation_input_error(MetadataNamedStatus::InvalidValue,
                                       field_index,
                                       "field strings must be valid UTF-8");
        }
        throw nb::python_error();
    }
    if (byte_count < 0) {
        named_creation_input_error(MetadataNamedStatus::InvalidValue,
                                   field_index, description);
    }
    const size_t size = static_cast<size_t>(byte_count);
    if (size > max_bytes) {
        named_creation_input_error(MetadataNamedStatus::LimitExceeded,
                                   field_index, description);
    }
    return { utf8, size };
}

static uint64_t
prepare_named_xmp_schema(nb::handle namespaces, nb::handle fields,
                         PyNamedCreationRequest* request)
{
    request->namespaces             = python_xmp_prefixes(namespaces);
    request->options.xmp_namespaces = request->namespaces;
    uint64_t bytes                  = 0U;
    for (const auto& binding : request->namespaces)
        bytes += binding.uri.size() + binding.prefix.size();
    if (fields.is_none())
        return bytes;
    if (!PyDict_Check(fields.ptr()))
        throw std::invalid_argument(
            "xmp_fields must be a dict of qualified names to types");
    const Py_ssize_t count = PyDict_Size(fields.ptr());
    if (count < 0)
        throw nb::python_error();
    if (static_cast<size_t>(count) > kMetadataCreationMaxFields)
        throw std::invalid_argument("too many custom XMP declarations");
    request->declaration_names.reserve(static_cast<size_t>(count));
    request->declarations.reserve(static_cast<size_t>(count));
    Py_ssize_t position = 0;
    PyObject *name = nullptr, *type = nullptr;
    while (PyDict_Next(fields.ptr(), &position, &name, &type)) {
        XmpContainerKind kind;
        const auto spelling = python_bounded_utf8(nb::handle(type), 8U,
                                                  "XMP field type");
        if (!metadata_named_xmp_kind(spelling, &kind))
            throw std::invalid_argument(
                "expected text, struct, bag, seq or lang_alt in xmp_fields");
        request->declaration_names.push_back(
            python_bounded_utf8(nb::handle(name), kMetadataNamedMaxNameBytes,
                                "XMP field name"));
        bytes += request->declaration_names.back().size();
        request->declarations.push_back(
            { request->declaration_names.back(), kind });
    }
    request->options.xmp_fields = request->declarations;
    return bytes;
}

static void
prepare_named_creation_request(nb::handle fields, bool preferred,
                               bool synchronize, uint32_t max_fields,
                               uint64_t max_text_bytes,
                               nb::handle xmp_namespaces, nb::handle xmp_fields,
                               PyNamedCreationRequest* request)
{
    if (max_fields > kMetadataCreationMaxFields
        || max_text_bytes > kMetadataCreationMaxTotalTextBytes) {
        named_creation_input_error(
            MetadataNamedStatus::InvalidOptions,
            kInvalidMetadataCreationFieldIndex,
            "max_fields or max_text_bytes exceeds the native limit");
    }

    const size_t count        = named_sequence_size(fields, max_fields);
    uint64_t total_text_bytes = prepare_named_xmp_schema(xmp_namespaces,
                                                         xmp_fields, request);
    if (total_text_bytes > max_text_bytes)
        named_creation_input_error(MetadataNamedStatus::LimitExceeded,
                                   kInvalidMetadataCreationFieldIndex,
                                   "schema exceeds max_text_bytes");
    std::vector<PyNamedFieldView> field_views;
    field_views.reserve(count);
    for (size_t i = 0U; i < count; ++i) {
        const uint32_t field_index = static_cast<uint32_t>(i);
        const nb::handle pair      = named_sequence_item(fields, i);
        named_pair_size(pair, field_index);
        const PyNamedText name
            = named_python_text(named_sequence_item(pair, 0U), field_index,
                                kMetadataNamedMaxNameBytes,
                                "field name must be a string");
        const PyNamedText value
            = named_python_text(named_sequence_item(pair, 1U), field_index,
                                kMetadataCreationMaxTextBytesPerField,
                                "field value must be a string");
        if (static_cast<uint64_t>(name.size)
            > max_text_bytes - total_text_bytes) {
            named_creation_input_error(MetadataNamedStatus::LimitExceeded,
                                       field_index,
                                       "text exceeds max_text_bytes");
        }
        total_text_bytes += static_cast<uint64_t>(name.size);
        if (static_cast<uint64_t>(value.size)
            > max_text_bytes - total_text_bytes) {
            named_creation_input_error(MetadataNamedStatus::LimitExceeded,
                                       field_index,
                                       "text exceeds max_text_bytes");
        }
        total_text_bytes += static_cast<uint64_t>(value.size);
        field_views.push_back({ name, value });
    }

    request->names.reserve(count);
    request->values.reserve(count);
    request->assignments.reserve(count);
    for (const PyNamedFieldView& view : field_views) {
        request->names.emplace_back(view.name.data, view.name.size);
        request->values.emplace_back(view.value.data, view.value.size);
    }
    for (size_t i = 0U; i < count; ++i) {
        request->assignments.push_back(
            { std::string_view(request->names[i]),
              std::string_view(request->values[i]) });
    }

    request->options.synchronize    = synchronize;
    request->options.preferred      = preferred;
    request->options.max_fields     = max_fields;
    request->options.max_text_bytes = max_text_bytes;
}

static std::shared_ptr<PyDocument>
create_named_metadata_document(nb::handle fields, bool preferred,
                               bool synchronize, uint32_t max_fields,
                               uint64_t max_text_bytes,
                               nb::handle xmp_namespaces, nb::handle xmp_fields)
{
    PyNamedCreationRequest request;
    prepare_named_creation_request(fields, preferred, synchronize, max_fields,
                                   max_text_bytes, xmp_namespaces, xmp_fields,
                                   &request);

    MetaStore created;
    MetadataNamedResult result;
    {
        nb::gil_scoped_release gil_release;
        result = openmeta::create_named_metadata(request.assignments, &created,
                                                 request.options);
    }
    if (!result.ok()) {
        named_creation_input_error(result.status, result.failed_field, nullptr);
    }

    auto document                        = std::make_shared<PyDocument>();
    document->store                      = std::move(created);
    document->result.xmp.entries_decoded = active_xmp_entry_count(
        document->store);
    return document;
}

static nb::tuple
parse_metadata_template_python(nb::handle data, const std::string& format,
                               nb::handle source_file)
{
    if (format != "json" && format != "csv")
        throw std::invalid_argument(
            "metadata template invalid_format, expected json or csv");
    const auto kind  = format == "json" ? MetadataTemplateFormat::Json
                                        : MetadataTemplateFormat::Csv;
    const auto label = named_python_text(source_file,
                                         kInvalidMetadataCreationFieldIndex,
                                         kMetadataTemplateMaxInputBytes,
                                         "source_file must be a string");
    std::string_view source;
    if (PyBytes_Check(data.ptr())) {
        char* bytes     = nullptr;
        Py_ssize_t size = 0;
        if (PyBytes_AsStringAndSize(data.ptr(), &bytes, &size) < 0)
            throw nb::python_error();
        source = { bytes, static_cast<size_t>(size) };
    } else {
        const auto text
            = named_python_text(data, kInvalidMetadataCreationFieldIndex,
                                kMetadataTemplateMaxInputBytes,
                                "template data must be str or bytes");
        source = { text.data, text.size };
    }
    // The Python arguments own immutable strings/bytes until this call returns.
    MetadataTemplate parsed;
    MetadataTemplateResult result;
    {
        nb::gil_scoped_release gil_release;
        result = openmeta::parse_metadata_template(source, kind, &parsed,
                                                   { label.data, label.size });
    }
    if (!result.ok()) {
        std::string message = "metadata template ";
        message += metadata_template_status_name(result.status);
        message += " at byte ";
        message += std::to_string(result.offset);
        if (result.failed_field != kInvalidMetadataCreationFieldIndex) {
            message += " at field ";
            message += std::to_string(result.failed_field);
        }
        throw std::invalid_argument(message);
    }
    nb::list pairs;
    for (const auto& field : parsed.assignments())
        pairs.append(
            nb::make_tuple(sv_to_py(field.name), sv_to_py(field.value)));
    return nb::tuple(pairs);
}

static nb::bytes
create_metadata_exv_python(nb::handle fields, bool preferred, bool synchronize,
                           uint32_t max_fields, uint64_t max_text_bytes,
                           nb::handle xmp_namespaces, nb::handle xmp_fields)
{
    PyNamedCreationRequest request;
    prepare_named_creation_request(fields, preferred, synchronize, max_fields,
                                   max_text_bytes, xmp_namespaces, xmp_fields,
                                   &request);
    std::vector<std::byte> output;
    MetadataCreateOnlyResult result;
    {
        nb::gil_scoped_release gil_release;
        result = openmeta::create_metadata_exv(request.assignments, &output,
                                               request.options);
    }
    if (!result.named.ok())
        named_creation_input_error(result.named.status,
                                   result.named.failed_field, nullptr);
    if (!result.ok()) {
        std::string message = "metadata EXV creation failed: ";
        message += metadata_create_only_status_name(result.status);
        if (result.failed_field != kInvalidMetadataCreationFieldIndex) {
            message += " at field ";
            message += std::to_string(result.failed_field);
        }
        throw std::invalid_argument(message);
    }
    return nb::bytes(reinterpret_cast<const char*>(output.data()),
                     output.size());
}

static nb::bytes
create_metadata_text_frames_python(ContainerFormat format, nb::handle fields,
                                   uint32_t max_fields, uint64_t max_text_bytes)
{
    PyNamedCreationRequest request;
    prepare_named_creation_request(fields, false, false, max_fields,
                                   max_text_bytes, nb::none(), nb::none(),
                                   &request);
    std::vector<std::byte> output;
    MetadataCreateOnlyResult result;
    {
        nb::gil_scoped_release gil_release;
        result
            = openmeta::create_metadata_text_frames(format, request.assignments,
                                                    &output, request.options);
    }
    if (!result.named.ok())
        named_creation_input_error(result.named.status,
                                   result.named.failed_field, nullptr);
    if (!result.ok())
        throw std::invalid_argument(
            std::string("metadata text frames failed: ")
            + metadata_create_only_status_name(result.status));
    return nb::bytes(output.empty()
                         ? ""
                         : reinterpret_cast<const char*>(output.data()),
                     output.size());
}

// The caller holds this owned bytes reference across the GIL release.
static std::span<const std::byte>
named_input_bytes(const nb::object& bytes, const char* label)
{
    if (!PyBytes_Check(bytes.ptr()))
        throw std::invalid_argument(std::string(label)
                                    + " input must be bytes");
    char* data      = nullptr;
    Py_ssize_t size = 0;
    if (PyBytes_AsStringAndSize(bytes.ptr(), &data, &size) < 0)
        throw nb::python_error();
    if (size < 0 || (size != 0 && !data))
        throw std::invalid_argument(std::string(label)
                                    + " input has invalid bytes");
    return { reinterpret_cast<const std::byte*>(data),
             static_cast<size_t>(size) };
}

static std::pair<nb::bytes, nb::dict>
create_missing_metadata_document(nb::handle data, nb::handle fields,
                                 bool preferred, bool synchronize,
                                 uint32_t max_fields, uint64_t max_text_bytes,
                                 nb::handle xmp_namespaces,
                                 nb::handle xmp_fields)
{
    const auto keepalive = nb::borrow<nb::object>(data);
    const auto input     = named_input_bytes(keepalive, "metadata create-only");
    PyNamedCreationRequest request;
    prepare_named_creation_request(fields, preferred, synchronize, max_fields,
                                   max_text_bytes, xmp_namespaces, xmp_fields,
                                   &request);

    std::vector<std::byte> output;
    MetadataCreateOnlyResult result;
    {
        nb::gil_scoped_release gil_release;
        result = openmeta::create_missing_metadata(input, request.assignments,
                                                   &output, request.options);
    }
    if (!result.ok()) {
        std::string message = "metadata create-only failed: ";
        message += metadata_create_only_status_name(result.status);
        uint32_t failed_field = result.failed_field;
        if (failed_field == kInvalidMetadataCreationFieldIndex
            && result.named.failed_field
                   != kInvalidMetadataCreationFieldIndex) {
            failed_field = result.named.failed_field;
        }
        if (failed_field != kInvalidMetadataCreationFieldIndex) {
            message += " at field ";
            message += std::to_string(failed_field);
        }
        if (result.named.status != MetadataNamedStatus::Ok) {
            message += " (named status: ";
            message += metadata_named_status_name(result.named.status);
            message += ")";
        }
        throw std::invalid_argument(message);
    }

    nb::dict report;
    report["created"]   = nb::int_(result.created);
    report["preserved"] = nb::int_(result.preserved);
    report["rejected"]  = nb::int_(result.rejected);
    const char* output_data
        = output.empty() ? "" : reinterpret_cast<const char*>(output.data());
    return { nb::bytes(output_data, output.size()), std::move(report) };
}

static MetadataNamedEditMode
named_edit_mode_from_python(const std::string& mode)
{
    if (mode == "add")
        return MetadataNamedEditMode::Add;
    if (mode == "replace")
        return MetadataNamedEditMode::Replace;
    if (mode == "remove")
        return MetadataNamedEditMode::Remove;
    if (mode == "append")
        return MetadataNamedEditMode::Append;
    std::string message = "metadata named edit failed: ";
    message += metadata_named_edit_status_name(
        MetadataNamedEditStatus::InvalidRequest);
    message += ": mode must be add, replace, remove or append";
    throw std::invalid_argument(message);
}

[[noreturn]] static void
named_edit_result_error(const MetadataNamedEditResult& result)
{
    std::string message = "metadata named edit failed: ";
    message += metadata_named_edit_status_name(result.status);
    uint32_t failed_field = result.failed_field;
    if (failed_field == kInvalidMetadataCreationFieldIndex
        && result.named.failed_field != kInvalidMetadataCreationFieldIndex) {
        failed_field = result.named.failed_field;
    }
    if (failed_field != kInvalidMetadataCreationFieldIndex) {
        message += " at field ";
        message += std::to_string(failed_field);
    }
    if (!result.named.ok()) {
        message += " (named status: ";
        message += metadata_named_status_name(result.named.status);
        message += ")";
    }
    throw std::invalid_argument(message);
}

static std::pair<nb::bytes, nb::dict>
edit_named_metadata_bytes(nb::handle data, nb::handle fields,
                          const std::string& mode, bool preferred,
                          bool synchronize, uint32_t max_fields,
                          uint64_t max_text_bytes, nb::handle xmp_namespaces,
                          nb::handle xmp_fields)
{
    const MetadataNamedEditMode edit_mode = named_edit_mode_from_python(mode);
    const auto keepalive                  = nb::borrow<nb::object>(data);
    const auto input = named_input_bytes(keepalive, "metadata named edit");
    PyNamedCreationRequest request;
    prepare_named_creation_request(fields, preferred, synchronize, max_fields,
                                   max_text_bytes, xmp_namespaces, xmp_fields,
                                   &request);
    std::vector<std::byte> output;
    MetadataNamedEditResult result;
    {
        nb::gil_scoped_release gil_release;
        result = openmeta::edit_named_metadata(input, edit_mode,
                                               request.assignments, &output,
                                               request.options);
    }
    if (!result.ok())
        named_edit_result_error(result);

    nb::dict report;
    report["added"]   = nb::int_(result.added);
    report["removed"] = nb::int_(result.removed);
    const char* output_data
        = output.empty() ? "" : reinterpret_cast<const char*>(output.data());
    return { nb::bytes(output_data, output.size()), std::move(report) };
}

static std::shared_ptr<PyDocument>
edit_named_metadata_document(std::shared_ptr<PyDocument> source,
                             nb::handle fields, const std::string& mode,
                             bool preferred, bool synchronize,
                             uint32_t max_fields, uint64_t max_text_bytes,
                             nb::handle xmp_namespaces, nb::handle xmp_fields)
{
    const MetadataNamedEditMode edit_mode = named_edit_mode_from_python(mode);
    PyNamedCreationRequest request;
    prepare_named_creation_request(fields, preferred, synchronize, max_fields,
                                   max_text_bytes, xmp_namespaces, xmp_fields,
                                   &request);

    MetaStore edited;
    MetadataNamedEditResult result;
    {
        nb::gil_scoped_release gil_release;
        result = openmeta::edit_named_metadata(source->store, edit_mode,
                                               request.assignments, &edited,
                                               request.options);
    }
    if (!result.ok())
        named_edit_result_error(result);

    auto document                        = std::make_shared<PyDocument>();
    document->store                      = std::move(edited);
    document->result.xmp.entries_decoded = active_xmp_entry_count(
        document->store);
    return document;
}

static nb::list
metadata_creation_tags_python()
{
    nb::list result;
    for (const MetadataNamedTag& tag : openmeta::metadata_creation_tags()) {
        nb::dict entry;
        entry["name"]       = sv_to_py(tag.name);
        entry["alias"]      = sv_to_py(tag.alias);
        entry["type"]       = sv_to_py(tag.type);
        entry["repeatable"] = nb::bool_(tag.repeatable);
        entry["localized"]  = nb::bool_(tag.localized);

        nb::list choices;
        for (const MetadataNamedChoice& choice : tag.choices) {
            nb::dict item;
            item["value"] = nb::int_(choice.value);
            item["label"] = sv_to_py(choice.label);
            choices.append(std::move(item));
        }
        entry["choices"] = std::move(choices);
        result.append(std::move(entry));
    }
    return result;
}

static void
bind_named_creation(nb::module_& module)
{
    module.def(
        "parse_metadata_template", &parse_metadata_template_python, "data"_a,
        "format"_a, nb::kw_only(), "source_file"_a = "",
        "Parse UTF-8 JSON or CSV supplied as str or bytes. Return an ordered "
        "tuple of (name, value) pairs. source_file selects an exact SourceFile label.");
    module.def("create_metadata_exv", &create_metadata_exv_python, "fields"_a,
               nb::kw_only(), "preferred"_a = false, "synchronize"_a = false,
               "max_fields"_a     = kMetadataCreationMaxFields,
               "max_text_bytes"_a = kMetadataCreationMaxTotalTextBytes,
               "xmp_namespaces"_a = nb::none(), "xmp_fields"_a = nb::none(),
               "Create an EXV sidecar with EXIF, IPTC, XMP and JPEG comments.");
    module.def("create_metadata_text_frames",
               &create_metadata_text_frames_python, "format"_a, "fields"_a,
               nb::kw_only(), "max_fields"_a = kMetadataCreationMaxFields,
               "max_text_bytes"_a = kMetadataCreationMaxTotalTextBytes,
               "Build JPEG COM markers or PNG iTXt chunks for an encoder.");
    module.def(
        "create_named_metadata", &create_named_metadata_document, "fields"_a,
        nb::kw_only(), "preferred"_a = false, "synchronize"_a = false,
        "max_fields"_a     = kMetadataCreationMaxFields,
        "max_text_bytes"_a = kMetadataCreationMaxTotalTextBytes,
        "xmp_namespaces"_a = nb::none(), "xmp_fields"_a = nb::none(),
        "Create a detached metadata document from ordered named fields. "
        "Pass per-request URI-to-prefix and qualified-name-to-type dictionaries.");
    module.def(
        "create_missing_metadata", &create_missing_metadata_document, "data"_a,
        "fields"_a, nb::kw_only(), "preferred"_a = false,
        "synchronize"_a = false, "max_fields"_a = kMetadataCreationMaxFields,
        "max_text_bytes"_a = kMetadataCreationMaxTotalTextBytes,
        "xmp_namespaces"_a = nb::none(), "xmp_fields"_a = nb::none(),
        "Add missing metadata to JPEG, classic TIFF, PNG, still WebP, JP2 or PSD v1. "
        "PNG accepts text alongside EXIF and XMP. PSD cannot add Orientation. "
        "Preserve existing values.");
    module.def(
        "edit_named_metadata", &edit_named_metadata_bytes, "data"_a, "fields"_a,
        nb::kw_only(), "mode"_a, "preferred"_a = false, "synchronize"_a = false,
        "max_fields"_a     = kMetadataCreationMaxFields,
        "max_text_bytes"_a = kMetadataCreationMaxTotalTextBytes,
        "xmp_namespaces"_a = nb::none(), "xmp_fields"_a = nb::none(),
        "Edit named metadata in JPEG, classic TIFF, PNG, still WebP, JP2 or PSD v1. "
        "Mode is add, replace, remove or append. Return edited bytes and entry counts.");
    module.def("metadata_creation_tags", &metadata_creation_tags_python,
               "Return supported named metadata fields and their choices.");
}

}  // namespace
