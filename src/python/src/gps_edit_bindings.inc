// SPDX-License-Identifier: Apache-2.0

// Included in openmeta_module.cc after the owning Python field type.
static PyMetadataCreationField
gps_creation_field(const MetadataCreationField& value)
{
    if (!value.gps_angle.valid && !value.gps_altitude.valid
        && !value.gps_direction.valid) {
        throw std::invalid_argument(
            "invalid GPS value, reference or precision");
    }
    PyMetadataCreationField field;
    field.kind          = value.kind;
    field.value_kind    = value.value_kind;
    field.gps_angle     = value.gps_angle;
    field.gps_altitude  = value.gps_altitude;
    field.gps_direction = value.gps_direction;
    return field;
}

static PyMetadataCreationField
creation_angle(MetadataCreationFieldKind kind, double degrees,
               uint32_t second_decimals)
{
    return gps_creation_field(
        make_metadata_creation_angle(kind, degrees, second_decimals));
}

static PyMetadataCreationField
creation_angle_dms(MetadataCreationFieldKind kind, uint32_t degrees,
                   uint32_t minutes, uint32_t seconds_numer,
                   uint32_t seconds_denom, char hemisphere)
{
    return gps_creation_field(
        make_metadata_creation_angle_dms(kind, degrees, minutes, seconds_numer,
                                         seconds_denom, hemisphere));
}

static PyMetadataCreationField
creation_altitude(double metres, uint32_t decimal_digits)
{
    return gps_creation_field(
        make_metadata_creation_altitude(metres, decimal_digits));
}

static PyMetadataCreationField
creation_altitude_rational(uint32_t numer, uint32_t denom, uint8_t reference)
{
    return gps_creation_field(
        make_metadata_creation_altitude_rational(numer, denom, reference));
}

static PyMetadataCreationField
creation_direction(uint32_t numer, uint32_t denom, char reference)
{
    return gps_creation_field(
        make_metadata_creation_direction(numer, denom, reference));
}

static GpsPositionEdit
position_edit(std::optional<double> latitude, std::optional<double> longitude,
              std::optional<uint32_t> seconds, std::optional<double> altitude,
              std::optional<uint32_t> decimals, bool remove_position,
              bool remove_altitude, GpsXmpPolicy policy,
              uint64_t max_file_bytes, uint64_t max_output_bytes)
{
    if (latitude.has_value() != longitude.has_value()
        || latitude.has_value() != seconds.has_value()
        || (latitude && remove_position)) {
        throw std::invalid_argument(
            "supply latitude_deg, longitude_deg and second_decimals together or use remove_position");
    }
    if (altitude.has_value() != decimals.has_value()
        || (altitude && remove_altitude)) {
        throw std::invalid_argument(
            "supply altitude_above_sea_level_m and altitude_decimals together or use remove_altitude");
    }
    GpsPositionEdit edit;
    if (latitude) {
        edit.position        = GpsEditAction::Set;
        edit.latitude_deg    = *latitude;
        edit.longitude_deg   = *longitude;
        edit.second_decimals = *seconds;
    } else if (remove_position) {
        edit.position = GpsEditAction::Remove;
    }
    if (altitude) {
        edit.altitude                   = GpsEditAction::Set;
        edit.altitude_above_sea_level_m = *altitude;
        edit.altitude_decimals          = *decimals;
    } else if (remove_altitude) {
        edit.altitude = GpsEditAction::Remove;
    }
    edit.xmp_policy       = policy;
    edit.max_file_bytes   = max_file_bytes;
    edit.max_output_bytes = max_output_bytes;
    return edit;
}

static GpsPositionEditResult
position_file(const std::string& path, const std::string& output_path,
              std::optional<double> latitude, std::optional<double> longitude,
              std::optional<uint32_t> seconds, std::optional<double> altitude,
              std::optional<uint32_t> decimals, bool remove_position,
              bool remove_altitude, GpsXmpPolicy policy,
              uint64_t max_file_bytes, uint64_t max_output_bytes,
              bool overwrite)
{
    if (path.find('\0') != std::string::npos
        || output_path.find('\0') != std::string::npos) {
        throw std::invalid_argument("GPS file paths cannot contain NUL");
    }
    const auto edit = position_edit(latitude, longitude, seconds, altitude,
                                    decimals, remove_position, remove_altitude,
                                    policy, max_file_bytes, max_output_bytes);
    nb::gil_scoped_release release;
    return edit_gps_position_file(path.c_str(), output_path.c_str(), edit,
                                  overwrite);
}

static std::pair<nb::bytes, GpsPositionEditResult>
position_bytes(const nb::bytes& input, std::optional<double> latitude,
               std::optional<double> longitude, std::optional<uint32_t> seconds,
               std::optional<double> altitude, std::optional<uint32_t> decimals,
               bool remove_position, bool remove_altitude, GpsXmpPolicy policy,
               uint64_t max_file_bytes, uint64_t max_output_bytes)
{
    const auto edit = position_edit(latitude, longitude, seconds, altitude,
                                    decimals, remove_position, remove_altitude,
                                    policy, max_file_bytes, max_output_bytes);
    // The binding holds a strong reference to immutable bytes during the call.
    const auto bytes = std::as_bytes(std::span(input.c_str(), input.size()));
    GpsPositionEditResult result;
    std::vector<std::byte> output;
    {
        nb::gil_scoped_release release;
        result = edit_gps_position(bytes, edit, &output);
    }
    return { nb::bytes(output.data(), output.size()), std::move(result) };
}

static const char*
gps_status_text(const GpsPositionEditResult& result) noexcept
{
    return gps_edit_status_name(result.status);
}

static void
bind_gps_editing(nb::module_& m)
{
    m.attr("GPS_POSITION_EDIT_CONTRACT_VERSION") = nb::int_(
        kGpsPositionEditContractVersion);
    nb::enum_<GpsXmpPolicy>(m, "GpsXmpPolicy")
        .value("FailOnConflict", GpsXmpPolicy::FailOnConflict)
        .value("SyncExisting", GpsXmpPolicy::SyncExisting)
        .value("PreserveExisting", GpsXmpPolicy::PreserveExisting);
    nb::enum_<GpsEditStatus>(m, "GpsEditStatus")
        .value("Ok", GpsEditStatus::Ok)
        .value("InvalidArgument", GpsEditStatus::InvalidArgument)
        .value("Unsupported", GpsEditStatus::Unsupported)
        .value("Malformed", GpsEditStatus::Malformed)
        .value("LimitExceeded", GpsEditStatus::LimitExceeded)
        .value("XmpConflict", GpsEditStatus::XmpConflict)
        .value("OpenFailed", GpsEditStatus::OpenFailed)
        .value("OutputExists", GpsEditStatus::OutputExists)
        .value("WriteFailed", GpsEditStatus::WriteFailed)
        .value("UnsafeTarget", GpsEditStatus::UnsafeTarget)
        .value("InternalError", GpsEditStatus::InternalError);
    using Result = GpsPositionEditResult;
    nb::class_<Result>(m, "GpsPositionEditResult")
        .def_prop_ro("ok", &Result::ok)
        .def_ro("status", &Result::status)
        .def_prop_ro("status_name", &gps_status_text)
        .def_ro("message", &Result::message)
        .def_ro("changed", &Result::changed)
        .def_ro("output_size", &Result::output_size)
        .def_ro("native_added", &Result::native_added)
        .def_ro("native_updated", &Result::native_updated)
        .def_ro("native_removed", &Result::native_removed)
        .def_ro("native_unchanged", &Result::native_unchanged)
        .def_ro("xmp_updated", &Result::xmp_updated)
        .def_ro("xmp_removed", &Result::xmp_removed)
        .def_ro("xmp_unchanged", &Result::xmp_unchanged)
        .def_ro("xmp_conflicts", &Result::xmp_conflicts);

    nb::class_<URational>(m, "URational")
        .def_ro("numer", &URational::numer)
        .def_ro("denom", &URational::denom);
    using Angle = MetadataCreationGpsAngle;
    nb::class_<Angle>(m, "MetadataCreationGpsAngle")
        .def_ro("degrees", &Angle::degrees)
        .def_ro("minutes", &Angle::minutes)
        .def_ro("seconds", &Angle::seconds)
        .def_ro("hemisphere", &Angle::hemisphere)
        .def_ro("valid", &Angle::valid);
    using Altitude = MetadataCreationGpsAltitude;
    nb::class_<Altitude>(m, "MetadataCreationGpsAltitude")
        .def_ro("magnitude", &Altitude::magnitude)
        .def_ro("reference", &Altitude::reference)
        .def_ro("valid", &Altitude::valid);
    using Direction = MetadataCreationGpsDirection;
    nb::class_<Direction>(m, "MetadataCreationGpsDirection")
        .def_ro("degrees", &Direction::degrees)
        .def_ro("reference", &Direction::reference)
        .def_ro("valid", &Direction::valid);

    m.def(
        "metadata_creation_angle", &creation_angle, "kind"_a, "degrees"_a,
        "second_decimals"_a,
        "Encode signed latitude or longitude. Round once to 0 to 7 decimal places of an arcsecond, ties to even.");
    m.def(
        "metadata_creation_angle_dms", &creation_angle_dms, "kind"_a,
        "degrees"_a, "minutes"_a, "seconds_numer"_a, "seconds_denom"_a,
        "hemisphere"_a,
        "Encode exact DMS with N, S, E or W. Reject seconds that cannot be expressed exactly as decimal XMP.");
    m.def(
        "metadata_creation_altitude", &creation_altitude,
        "altitude_above_sea_level_m"_a, "altitude_decimals"_a,
        "Encode signed metres relative to sea level with 0 to 7 decimal places.");
    m.def(
        "metadata_creation_altitude_rational", &creation_altitude_rational,
        "numer"_a, "denom"_a, "reference"_a,
        "Encode exact altitude in metres. Reference 0 means above sea level and 1 means below.");
    m.def(
        "metadata_creation_direction", &creation_direction, "numer"_a,
        "denom"_a, "reference"_a,
        "Encode an exact camera bearing in degrees, referenced to true (T) or magnetic (M) north.");

    m.def(
        "edit_gps_position_file", &position_file, "path"_a, nb::kw_only(),
        "output_path"_a, "latitude_deg"_a = nb::none(),
        "longitude_deg"_a = nb::none(), "second_decimals"_a = nb::none(),
        "altitude_above_sea_level_m"_a = nb::none(),
        "altitude_decimals"_a = nb::none(), "remove_position"_a = false,
        "remove_altitude"_a = false,
        "xmp_policy"_a      = GpsXmpPolicy::FailOnConflict,
        "max_file_bytes"_a = 0ULL, "max_output_bytes"_a = 0ULL,
        "overwrite_output"_a = false,
        "Update selected EXIF GPS fields in a JPEG, PNG or TIFF. Supply both coordinates and explicit "
        "precision. Omitted altitude stays unchanged. Conflicting embedded XMP fails by default. "
        "Check result.ok before using the output. Overwriting a file requires overwrite_output=True.");
    m.def("edit_gps_position_bytes", &position_bytes, "data"_a, nb::kw_only(),
          "latitude_deg"_a = nb::none(), "longitude_deg"_a = nb::none(),
          "second_decimals"_a            = nb::none(),
          "altitude_above_sea_level_m"_a = nb::none(),
          "altitude_decimals"_a = nb::none(), "remove_position"_a = false,
          "remove_altitude"_a = false,
          "xmp_policy"_a      = GpsXmpPolicy::FailOnConflict,
          "max_file_bytes"_a = 0ULL, "max_output_bytes"_a = 0ULL,
          "Edit immutable JPEG, PNG or TIFF bytes under the same policy as edit_gps_position_file. "
          "Return (edited_bytes, result). The bytes are empty on failure.");
}
