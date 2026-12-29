// SPDX-License-Identifier: Apache-2.0

// Shared with typed metadata conversion. Check Python lengths before
// allocating a C++ string or releasing the GIL.
static std::string
python_bounded_utf8(nb::handle value, uint32_t max_bytes,
                    const char* description);

static std::vector<XmpNamespacePrefix>
python_xmp_prefixes(nb::handle value)
{
    if (value.is_none())
        return {};
    if (!PyDict_Check(value.ptr()))
        throw std::invalid_argument(
            "preferred prefixes must be a dict of URI to prefix");
    const Py_ssize_t count = PyDict_Size(value.ptr());
    if (count < 0)
        throw nb::python_error();
    if (static_cast<size_t>(count) > kMaxXmpNamespacePrefixes)
        throw std::invalid_argument(
            "too many preferred XMP namespace prefixes");
    std::vector<XmpNamespacePrefix> result;
    result.reserve(static_cast<size_t>(count));
    Py_ssize_t position = 0;
    PyObject* uri       = nullptr;
    PyObject* prefix    = nullptr;
    while (PyDict_Next(value.ptr(), &position, &uri, &prefix)) {
        result.push_back(
            { python_bounded_utf8(nb::handle(uri), kMaxXmpNamespaceUriBytes,
                                  "XMP namespace URI"),
              python_bounded_utf8(nb::handle(prefix),
                                  kMaxXmpNamespacePrefixBytes,
                                  "XMP namespace prefix") });
    }
    return result;
}

// Included from the binding's anonymous namespace. Copy all host options
// before releasing the GIL. Native preparation never retains a Python object.
struct PyTransferProjectionOptions final {
    XmpPortableProfile xmp_portable_profile = XmpPortableProfile::Compatibility;
    TransferLossPolicy loss_policy          = TransferLossPolicy::Report;
    uint32_t max_omission_details           = 64U;
    TransferExrMode exr_mode                = TransferExrMode::FlatText;
    uint32_t exr_target_part                = 0U;
    bool exr_subject_distance_is_focus      = false;
    bool exr_focal_length_is_pinhole        = false;
    bool omit_gps                           = false;
    bool omit_personal                      = false;
    bool remove_missing_exif                = false;
    bool remove_missing_xmp                 = false;
    bool jpeg_remove_missing_exif           = false;
    bool jpeg_remove_missing_xmp            = false;
    bool jpeg_remove_missing_iptc           = false;
    bool jpeg_inferred_target_facts         = false;
    TransferExifRequirements exif_requirements;
    std::vector<XmpNamespacePrefix> xmp_preferred_prefixes;
    bool emit_empty_xmp = false;
    uint32_t jpeg_extended_xmp_max_bytes = 0U;
    bool xmp_image_data_unchanged        = false;
};

static void
apply_projection(PrepareTransferRequest& request,
                 const PyTransferProjectionOptions* options) noexcept
{
    if (!options)
        return;
    request.xmp_portable_profile   = options->xmp_portable_profile;
    request.xmp_preferred_prefixes = options->xmp_preferred_prefixes;
    request.emit_empty_xmp         = options->emit_empty_xmp;
    request.jpeg_extended_xmp_max_bytes = options->jpeg_extended_xmp_max_bytes;
    request.xmp_image_data_unchanged    = options->xmp_image_data_unchanged;
    request.loss_policy            = options->loss_policy;
    request.max_omission_details   = options->max_omission_details;
    request.exr_mode               = options->exr_mode;
    request.exr_target_part        = options->exr_target_part;
    request.exr_subject_distance_is_focus
        = options->exr_subject_distance_is_focus;
    request.exr_focal_length_is_pinhole = options->exr_focal_length_is_pinhole;
    request.omit_gps                    = options->omit_gps;
    request.omit_personal               = options->omit_personal;
    request.remove_missing_exif         = options->remove_missing_exif;
    request.remove_missing_xmp          = options->remove_missing_xmp;
    request.jpeg_remove_missing_exif    = options->jpeg_remove_missing_exif;
    request.jpeg_remove_missing_xmp     = options->jpeg_remove_missing_xmp;
    request.jpeg_remove_missing_iptc    = options->jpeg_remove_missing_iptc;
    request.jpeg_inferred_target_facts  = options->jpeg_inferred_target_facts;
    request.exif_requirements           = options->exif_requirements;
}

static nb::dict
property_report_to_python(const TransferPropertyReport& report)
{
    nb::dict out;
    out["omitted"]            = nb::int_(report.omitted);
    out["affected_entries"]   = nb::int_(report.affected_entries);
    out["filtered"]           = nb::int_(report.filtered);
    out["target_image"]       = nb::int_(report.target_image);
    out["reindexed"]          = nb::int_(report.reindexed);
    out["retained_elsewhere"] = nb::int_(report.retained_elsewhere);
    out["truncated"]          = nb::bool_(report.truncated);
    nb::list details;
    for (const auto& item : report.details) {
        nb::dict one;
        one["source_entry"] = nb::int_(item.source_entry);
        one["route"]        = nb::str(transfer_property_route_name(item.route));
        one["reason"] = nb::str(transfer_omission_reason_name(item.reason));
        one["key"]    = nb::str(item.key.data(), item.key.size());
        one["output_key"] = nb::str(item.output_key.data(),
                                    item.output_key.size());
        one["retained_elsewhere"] = nb::bool_(item.retained_elsewhere);
        details.append(std::move(one));
    }
    out["details"] = std::move(details);
    return out;
}

static nb::list
exr_attributes_to_python(const ExrAdapterBatch& batch, bool values)
{
    nb::list attributes;
    for (const auto& attr : batch.attributes) {
        nb::dict one;
        one["part_index"] = nb::int_(attr.part_index);
        one["name"]       = nb::str(attr.name.c_str(), attr.name.size());
        one["type_name"]  = nb::str(attr.type_name.c_str(),
                                    attr.type_name.size());
        one["is_opaque"]  = nb::bool_(attr.is_opaque);
        one["bytes"]      = nb::int_(static_cast<uint64_t>(attr.value.size()));
        if (values) {
            one["value"]
                = nb::bytes(reinterpret_cast<const char*>(attr.value.data()),
                            attr.value.size());
        } else {
            one["value"] = nb::none();
        }
        attributes.append(std::move(one));
    }
    return attributes;
}

static nb::dict
prepare_exr_attributes_to_python(const MetaStore& store,
                                 const PyTransferProjectionOptions* options,
                                 bool include_values)
{
    PrepareTransferRequest request;
    request.target_format = TransferTargetFormat::Exr;
    apply_projection(request, options);
    PrepareTransferResult prepared;
    ExrAdapterBatch batch;
    ExrAdapterResult adapter;
    {
        nb::gil_scoped_release release;
        PreparedTransferBundle bundle;
        prepared = prepare_metadata_for_target(store, request, &bundle);
        if (prepared.status == TransferStatus::Ok)
            adapter = build_prepared_exr_attribute_batch(bundle, &batch);
        else
            adapter.status = ExrAdapterStatus::Unsupported;
    }
    nb::dict out;
    out["prepare_status"]      = prepared.status;
    out["prepare_status_name"] = nb::str(transfer_status_name(prepared.status));
    out["prepare_code"]        = prepared.code;
    out["prepare_code_name"]   = nb::str(
        prepare_transfer_code_name(prepared.code));
    out["prepare_message"]         = nb::str(prepared.message.data(),
                                             prepared.message.size());
    out["prepare_warnings"]        = nb::int_(prepared.warnings);
    out["prepare_errors"]          = nb::int_(prepared.errors);
    out["prepare_property_report"] = property_report_to_python(
        prepared.property_report);
    out["exr_attribute_batch_status"]      = adapter.status;
    out["exr_attribute_batch_status_name"] = nb::str(
        exr_adapter_status_name(adapter.status));
    out["exr_attribute_batch_message"]  = nb::str(adapter.message.data(),
                                                  adapter.message.size());
    out["exr_attribute_batch_exported"] = nb::int_(adapter.exported);
    out["exr_attribute_batch_skipped"]  = nb::int_(adapter.skipped);
    if (adapter.status == ExrAdapterStatus::Ok)
        out["exr_attribute_batch"] = exr_attributes_to_python(batch,
                                                              include_values);
    else
        out["exr_attribute_batch"] = nb::none();
    return out;
}

static void
bind_projection_options(nb::module_& m)
{
    nb::enum_<TransferExrMode>(m, "TransferExrMode")
        .value("FlatText", TransferExrMode::FlatText)
        .value("Standard", TransferExrMode::Standard)
        .value("StandardWithText", TransferExrMode::StandardWithText);
    nb::enum_<TransferLossPolicy>(m, "TransferLossPolicy")
        .value("Ignore", TransferLossPolicy::Ignore)
        .value("Report", TransferLossPolicy::Report)
        .value("Strict", TransferLossPolicy::Strict)
        .value("Exact", TransferLossPolicy::Exact)
        .value("Preserve", TransferLossPolicy::Preserve);
    nb::enum_<XmpPortableProfile>(m, "XmpPortableProfile")
        .value("Compatibility", XmpPortableProfile::Compatibility)
        .value("Standard", XmpPortableProfile::Standard);
    nb::enum_<MetadataTargetProfile>(m, "MetadataTargetProfile")
        .value("Disabled", MetadataTargetProfile::None)
        .value("ExifJpeg", MetadataTargetProfile::ExifJpeg)
        .value("ExifTiffRgbChunky", MetadataTargetProfile::ExifTiffRgbChunky)
        .value("ExifTiffRgbPlanar", MetadataTargetProfile::ExifTiffRgbPlanar)
        .value("ExifTiffYCbCr", MetadataTargetProfile::ExifTiffYCbCr);
    nb::class_<TransferExifRequirements>(
        m, "TransferExifRequirements",
        "Explicit version and chroma facts for a fresh EXIF block. Supply dimensions, sample and color facts in target_image_spec.")
        .def(nb::init<>())
        .def_rw("profile", &TransferExifRequirements::profile)
        .def_rw("version", &TransferExifRequirements::version)
        .def_rw("ycbcr_positioning",
                &TransferExifRequirements::ycbcr_positioning)
        .def_prop_rw(
            "ycbcr_subsampling",
            [](const TransferExifRequirements& req) {
                return std::pair { req.ycbcr_subsampling[0],
                                   req.ycbcr_subsampling[1] };
            },
            [](TransferExifRequirements& req,
               std::pair<uint16_t, uint16_t> values) {
                req.ycbcr_subsampling = { values.first, values.second };
            });
    using Options = PyTransferProjectionOptions;
    nb::class_<Options>(
        m, "TransferProjectionOptions",
        "Per-call XMP and EXR projection, EXIF assembly, privacy and omission policy. Strict rejects unplanned omissions before publication.")
        .def(nb::init<>())
        .def_rw("xmp_portable_profile", &Options::xmp_portable_profile)
        .def_rw("emit_empty_xmp", &Options::emit_empty_xmp)
        .def_rw(
            "xmp_image_data_unchanged", &Options::xmp_image_data_unchanged,
            "Retain image-bound custom XMP only when the JPEG image, geometry, orientation and referenced auxiliary data are unchanged. Requires compatible portable transfer with PreserveCustom.")
        .def_rw(
            "jpeg_extended_xmp_max_bytes",
            &Options::jpeg_extended_xmp_max_bytes,
            "Portable JPEG XMP byte limit. Set 1 to 67108864 to allow Extended XMP, or 0 for ordinary APP1 only.")
        .def_prop_rw(
            "xmp_preferred_prefixes",
            [](const Options& options) {
                nb::dict result;
                for (const auto& item : options.xmp_preferred_prefixes)
                    result[nb::str(item.uri.data(), item.uri.size())]
                        = nb::str(item.prefix.data(), item.prefix.size());
                return result;
            },
            [](Options& options, nb::object value) {
                options.xmp_preferred_prefixes = python_xmp_prefixes(value);
            },
            "A copy of the custom URI-to-prefix preferences. Assign a dictionary to change them. This does not enable PreserveCustom.")
        .def_rw("loss_policy", &Options::loss_policy)
        .def_rw("max_omission_details", &Options::max_omission_details)
        .def_rw("exr_mode", &Options::exr_mode)
        .def_rw("exr_target_part", &Options::exr_target_part)
        .def_rw("exr_subject_distance_is_focus",
                &Options::exr_subject_distance_is_focus)
        .def_rw("exr_focal_length_is_pinhole",
                &Options::exr_focal_length_is_pinhole)
        .def_rw("omit_gps", &Options::omit_gps)
        .def_rw("omit_personal", &Options::omit_personal)
        .def_rw("remove_missing_exif", &Options::remove_missing_exif)
        .def_rw("remove_missing_xmp", &Options::remove_missing_xmp)
        .def_rw("jpeg_remove_missing_exif", &Options::jpeg_remove_missing_exif)
        .def_rw("jpeg_remove_missing_xmp", &Options::jpeg_remove_missing_xmp)
        .def_rw("jpeg_remove_missing_iptc", &Options::jpeg_remove_missing_iptc)
        .def_rw("jpeg_inferred_target_facts",
                &Options::jpeg_inferred_target_facts)
        .def_rw("exif_requirements", &Options::exif_requirements);
}
