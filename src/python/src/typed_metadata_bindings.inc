// SPDX-License-Identifier: Apache-2.0

namespace {

inline constexpr uint32_t kPyMetadataTypedMaxKeyBytes   = 4096U;
inline constexpr uint64_t kPyMetadataTypedMaxValueBytes = 64ULL * 1024ULL
                                                          * 1024ULL;

struct PyMetadataTypedKey final {
    MetaKeyKind kind = MetaKeyKind::ExifTag;
    std::string ifd;
    uint16_t tag = 0U;
    uint32_t part_index = 0U;
    std::string name;
    uint16_t iptc_record       = 0U;
    uint16_t iptc_dataset      = 0U;
    uint32_t icc_header_offset = 0U;
    uint32_t icc_tag_signature = 0U;
    std::string schema_ns;
    std::string property_path;
    std::string png_keyword;
    std::string png_field;
};

struct PyMetadataTypedValue final {
    MetaValueKind kind         = MetaValueKind::Empty;
    MetaElementType elem_type  = MetaElementType::U8;
    TextEncoding text_encoding = TextEncoding::Unknown;
    uint32_t count             = 0U;
    uint64_t unsigned_value    = 0U;
    int64_t signed_value       = 0;
    URational urational {};
    SRational srational {};
    std::string text;
    std::vector<std::byte> payload;
};

struct PyMetadataTypedEntry final {
    std::shared_ptr<PyMetadataTypedKey> key;
    std::shared_ptr<PyMetadataTypedValue> value;
    WireType wire_type {};
    uint32_t wire_count = 0U;
};

struct PyMetadataTypedEditOperation final {
    MetadataEditingOperationKind kind = MetadataEditingOperationKind::Add;
    PyMetadataTypedEntry entry;
    uint32_t occurrence = kMetadataTypedEditingUniqueOccurrence;
};

static nb::object
metadata_typed_key_png_keyword(const PyMetadataTypedKey& key)
{
    if (key.kind != MetaKeyKind::PngText)
        return nb::none();
    return png_keyword_to_py(key.png_keyword);
}

static nb::object
metadata_typed_key_png_field(const PyMetadataTypedKey& key)
{
    if (key.kind != MetaKeyKind::PngText)
        return nb::none();
    return sv_to_py(key.png_field);
}

static nb::object
metadata_typed_key_iptc_record(const PyMetadataTypedKey& key)
{
    if (key.kind != MetaKeyKind::IptcDataset)
        return nb::none();
    return nb::int_(key.iptc_record);
}

static nb::object
metadata_typed_key_iptc_dataset(const PyMetadataTypedKey& key)
{
    if (key.kind != MetaKeyKind::IptcDataset)
        return nb::none();
    return nb::int_(key.iptc_dataset);
}

static nb::object
metadata_typed_key_icc_header_offset(const PyMetadataTypedKey& key)
{
    if (key.kind != MetaKeyKind::IccHeaderField)
        return nb::none();
    return nb::int_(key.icc_header_offset);
}

static nb::object
metadata_typed_key_icc_tag_signature(const PyMetadataTypedKey& key)
{
    if (key.kind != MetaKeyKind::IccTag)
        return nb::none();
    return nb::int_(key.icc_tag_signature);
}

static std::string
python_bounded_utf8(nb::handle value, uint32_t max_bytes,
                    const char* description)
{
    if (!PyUnicode_Check(value.ptr())) {
        throw std::invalid_argument(std::string(description)
                                    + " must be a string");
    }
    const Py_ssize_t characters = PyUnicode_GetLength(value.ptr());
    if (characters < 0) {
        throw nb::python_error();
    }
    if (static_cast<uint64_t>(characters) > max_bytes) {
        throw std::invalid_argument(std::string(description)
                                    + " exceeds the byte limit");
    }
    Py_ssize_t byte_count = 0;
    const char* utf8      = PyUnicode_AsUTF8AndSize(value.ptr(), &byte_count);
    if (!utf8) {
        throw nb::python_error();
    }
    if (byte_count < 0 || static_cast<uint64_t>(byte_count) > max_bytes) {
        throw std::invalid_argument(std::string(description)
                                    + " exceeds the byte limit");
    }
    return std::string(utf8, static_cast<size_t>(byte_count));
}

static uint64_t
python_unsigned_integer(nb::handle value, uint64_t max_value,
                        const char* description)
{
    if (!PyLong_Check(value.ptr()) || PyBool_Check(value.ptr())) {
        throw std::invalid_argument(std::string(description)
                                    + " must be an integer");
    }
    const unsigned long long parsed = PyLong_AsUnsignedLongLong(value.ptr());
    if (PyErr_Occurred()) {
        throw nb::python_error();
    }
    if (static_cast<uint64_t>(parsed) > max_value) {
        throw std::invalid_argument(std::string(description)
                                    + " is out of range");
    }
    return static_cast<uint64_t>(parsed);
}

static int64_t
python_signed_integer(nb::handle value, int64_t min_value, int64_t max_value,
                      const char* description)
{
    if (!PyLong_Check(value.ptr()) || PyBool_Check(value.ptr())) {
        throw std::invalid_argument(std::string(description)
                                    + " must be an integer");
    }
    const long long parsed = PyLong_AsLongLong(value.ptr());
    if (PyErr_Occurred()) {
        throw nb::python_error();
    }
    if (static_cast<int64_t>(parsed) < min_value
        || static_cast<int64_t>(parsed) > max_value) {
        throw std::invalid_argument(std::string(description)
                                    + " is out of range");
    }
    return static_cast<int64_t>(parsed);
}

static size_t
python_sequence_length(nb::handle value, const char* description,
                       uint64_t max_count)
{
    if (!PyList_Check(value.ptr()) && !PyTuple_Check(value.ptr())) {
        throw std::invalid_argument(std::string(description)
                                    + " must be a list or tuple");
    }
    // Use the same storage for the size and the items. A subclass may
    // override __len__ independently of the underlying list or tuple.
    const Py_ssize_t length = PyTuple_Check(value.ptr())
                                  ? PyTuple_Size(value.ptr())
                                  : PyList_Size(value.ptr());
    if (length < 0) {
        throw nb::python_error();
    }
    if (static_cast<uint64_t>(length) > max_count) {
        throw std::invalid_argument(std::string(description)
                                    + " exceeds the element limit");
    }
    return static_cast<size_t>(length);
}

static nb::handle
python_sequence_item(nb::handle sequence, size_t index)
{
    const auto i   = static_cast<Py_ssize_t>(index);
    PyObject* item = PyTuple_Check(sequence.ptr())
                         ? PyTuple_GetItem(sequence.ptr(), i)
                         : PyList_GetItem(sequence.ptr(), i);
    if (!item) {
        throw nb::python_error();
    }
    return nb::handle(item);
}

static std::shared_ptr<PyMetadataTypedKey>
metadata_typed_exif_key(nb::handle ifd, nb::handle tag, uint32_t max_key_bytes)
{
    if (max_key_bytes > kPyMetadataTypedMaxKeyBytes) {
        throw std::invalid_argument("max_key_bytes exceeds the Python limit");
    }
    auto key  = std::make_shared<PyMetadataTypedKey>();
    key->kind = MetaKeyKind::ExifTag;
    key->ifd  = python_bounded_utf8(ifd, max_key_bytes, "IFD name");
    key->tag  = static_cast<uint16_t>(
        python_unsigned_integer(tag, 0xffffU, "EXIF tag"));
    if (key->ifd.empty()) {
        throw std::invalid_argument("IFD name must not be empty");
    }
    return key;
}

static std::shared_ptr<PyMetadataTypedKey>
metadata_typed_exr_key(nb::handle part, nb::handle name, uint32_t max_key_bytes)
{
    if (max_key_bytes > kPyMetadataTypedMaxKeyBytes)
        throw std::invalid_argument("max_key_bytes exceeds the Python limit");
    auto key        = std::make_shared<PyMetadataTypedKey>();
    key->kind       = MetaKeyKind::ExrAttribute;
    key->part_index = static_cast<uint32_t>(
        python_unsigned_integer(part, UINT32_MAX, "EXR part index"));
    key->name = python_bounded_utf8(name, std::min(max_key_bytes, 255U),
                                    "EXR name");
    if (key->name.empty() || key->name.find('\0') != std::string::npos)
        throw std::invalid_argument("invalid EXR name");
    return key;
}

static std::shared_ptr<PyMetadataTypedValue>
metadata_typed_float(MetaElementType element_type, nb::handle value)
{
    if ((!PyFloat_Check(value.ptr()) && !PyLong_Check(value.ptr()))
        || PyBool_Check(value.ptr()))
        throw std::invalid_argument("expected a floating point number");
    const double number = PyFloat_AsDouble(value.ptr());
    if (PyErr_Occurred())
        throw nb::python_error();
    if (!std::isfinite(number))
        throw std::invalid_argument("value must be finite");
    auto typed       = std::make_shared<PyMetadataTypedValue>();
    typed->kind      = MetaValueKind::Scalar;
    typed->elem_type = element_type;
    typed->count     = 1U;
    if (element_type == MetaElementType::F32) {
        if (std::abs(number) > std::numeric_limits<float>::max())
            throw std::invalid_argument("value exceeds the F32 range");
        const float narrowed = static_cast<float>(number);
        if (number != 0.0 && narrowed == 0.0F)
            throw std::invalid_argument("value underflows F32");
        typed->unsigned_value = std::bit_cast<uint32_t>(narrowed);
    } else if (element_type == MetaElementType::F64) {
        typed->unsigned_value = std::bit_cast<uint64_t>(number);
    } else {
        throw std::invalid_argument("expected F32 or F64");
    }
    return typed;
}

static std::shared_ptr<PyMetadataTypedKey>
metadata_typed_xmp_key(nb::handle schema_ns, nb::handle property_path,
                       uint32_t max_key_bytes)
{
    if (max_key_bytes > kPyMetadataTypedMaxKeyBytes) {
        throw std::invalid_argument("max_key_bytes exceeds the Python limit");
    }
    auto key           = std::make_shared<PyMetadataTypedKey>();
    key->kind          = MetaKeyKind::XmpProperty;
    key->schema_ns     = python_bounded_utf8(schema_ns, max_key_bytes,
                                             "XMP namespace URI");
    key->property_path = python_bounded_utf8(property_path, max_key_bytes,
                                             "XMP property path");
    if (key->schema_ns.empty() || key->property_path.empty()) {
        throw std::invalid_argument(
            "XMP namespace URI and property path must not be empty");
    }
    return key;
}

static std::shared_ptr<PyMetadataTypedKey>
metadata_typed_comment_key()
{
    auto key  = std::make_shared<PyMetadataTypedKey>();
    key->kind = MetaKeyKind::Comment;
    return key;
}

static std::shared_ptr<PyMetadataTypedKey>
metadata_typed_png_text_key(nb::handle keyword, nb::handle field)
{
    if (!PyUnicode_Check(keyword.ptr()))
        throw std::invalid_argument("PNG keyword must be a string");
    const auto count = PyUnicode_GetLength(keyword.ptr());
    if (count < 0)
        throw nb::python_error();
    if (count == 0 || count > 79)
        throw std::invalid_argument(
            "PNG keyword must contain 1 to 79 Latin-1 characters");
    // The native key must compare equal to the original PNG keyword bytes.
    PyObject* latin1 = PyUnicode_AsLatin1String(keyword.ptr());
    if (!latin1)
        throw nb::python_error();
    const auto bytes = nb::steal<nb::bytes>(nb::handle(latin1));
    auto key         = std::make_shared<PyMetadataTypedKey>();
    key->kind        = MetaKeyKind::PngText;
    key->png_keyword.assign(bytes.c_str(), bytes.size());
    key->png_field = python_bounded_utf8(field, 18U, "PNG field");
    return key;
}

static std::shared_ptr<PyMetadataTypedKey>
metadata_typed_iptc_key(nb::handle record, nb::handle dataset)
{
    auto key         = std::make_shared<PyMetadataTypedKey>();
    key->kind        = MetaKeyKind::IptcDataset;
    key->iptc_record = static_cast<uint16_t>(
        python_unsigned_integer(record, UINT8_MAX, "IPTC record"));
    key->iptc_dataset = static_cast<uint16_t>(
        python_unsigned_integer(dataset, UINT8_MAX, "IPTC dataset"));
    return key;
}

static std::shared_ptr<PyMetadataTypedKey>
metadata_typed_icc_header_key(nb::handle offset)
{
    auto key               = std::make_shared<PyMetadataTypedKey>();
    key->kind              = MetaKeyKind::IccHeaderField;
    key->icc_header_offset = static_cast<uint32_t>(
        python_unsigned_integer(offset, UINT32_MAX, "ICC header offset"));
    return key;
}

static std::shared_ptr<PyMetadataTypedKey>
metadata_typed_icc_tag_key(nb::handle signature)
{
    auto key               = std::make_shared<PyMetadataTypedKey>();
    key->kind              = MetaKeyKind::IccTag;
    key->icc_tag_signature = static_cast<uint32_t>(
        python_unsigned_integer(signature, UINT32_MAX, "ICC tag signature"));
    return key;
}

static std::shared_ptr<PyMetadataTypedValue>
metadata_typed_integer(MetaElementType element_type, nb::handle value)
{
    auto typed       = std::make_shared<PyMetadataTypedValue>();
    typed->kind      = MetaValueKind::Scalar;
    typed->elem_type = element_type;
    switch (element_type) {
    case MetaElementType::U8:
        typed->unsigned_value = python_unsigned_integer(value, UINT8_MAX,
                                                        "U8 value");
        break;
    case MetaElementType::U16:
        typed->unsigned_value = python_unsigned_integer(value, UINT16_MAX,
                                                        "U16 value");
        break;
    case MetaElementType::U32:
        typed->unsigned_value = python_unsigned_integer(value, UINT32_MAX,
                                                        "U32 value");
        break;
    case MetaElementType::U64:
        typed->unsigned_value = python_unsigned_integer(value, UINT64_MAX,
                                                        "U64 value");
        break;
    case MetaElementType::I8:
        typed->signed_value = python_signed_integer(value, INT8_MIN, INT8_MAX,
                                                    "I8 value");
        break;
    case MetaElementType::I16:
        typed->signed_value = python_signed_integer(value, INT16_MIN, INT16_MAX,
                                                    "I16 value");
        break;
    case MetaElementType::I32:
        typed->signed_value = python_signed_integer(value, INT32_MIN, INT32_MAX,
                                                    "I32 value");
        break;
    case MetaElementType::I64:
        typed->signed_value = python_signed_integer(value, INT64_MIN, INT64_MAX,
                                                    "I64 value");
        break;
    default:
        throw std::invalid_argument(
            "integer values require an integer element type");
    }
    typed->count = 1U;
    return typed;
}

static std::shared_ptr<PyMetadataTypedValue>
metadata_typed_urational(nb::handle numer, nb::handle denom)
{
    auto typed             = std::make_shared<PyMetadataTypedValue>();
    typed->kind            = MetaValueKind::Scalar;
    typed->elem_type       = MetaElementType::URational;
    typed->urational.numer = static_cast<uint32_t>(
        python_unsigned_integer(numer, UINT32_MAX, "rational numerator"));
    typed->urational.denom = static_cast<uint32_t>(
        python_unsigned_integer(denom, UINT32_MAX, "rational denominator"));
    typed->count = 1U;
    return typed;
}

static std::shared_ptr<PyMetadataTypedValue>
metadata_typed_srational(nb::handle numer, nb::handle denom)
{
    auto typed             = std::make_shared<PyMetadataTypedValue>();
    typed->kind            = MetaValueKind::Scalar;
    typed->elem_type       = MetaElementType::SRational;
    typed->srational.numer = static_cast<int32_t>(
        python_signed_integer(numer, INT32_MIN, INT32_MAX,
                              "rational numerator"));
    typed->srational.denom = static_cast<int32_t>(
        python_signed_integer(denom, INT32_MIN, INT32_MAX,
                              "rational denominator"));
    typed->count = 1U;
    return typed;
}

static std::shared_ptr<PyMetadataTypedValue>
metadata_typed_text(nb::handle text, TextEncoding encoding, uint64_t max_bytes)
{
    if (max_bytes > kPyMetadataTypedMaxValueBytes) {
        throw std::invalid_argument("max_bytes exceeds the Python limit");
    }
    if (encoding != TextEncoding::Ascii && encoding != TextEncoding::Utf8) {
        throw std::invalid_argument(
            "Python text requires the Ascii or Utf8 encoding");
    }
    auto typed  = std::make_shared<PyMetadataTypedValue>();
    typed->text = python_bounded_utf8(text, static_cast<uint32_t>(max_bytes),
                                      "text value");
    if (encoding == TextEncoding::Ascii) {
        for (size_t i = 0U; i < typed->text.size(); ++i) {
            if (static_cast<unsigned char>(typed->text[i]) > 0x7fU) {
                throw std::invalid_argument(
                    "Ascii text contains a non-ASCII byte");
            }
        }
    }
    if (typed->text.size() > UINT32_MAX) {
        throw std::invalid_argument("text value exceeds count range");
    }
    typed->kind          = MetaValueKind::Text;
    typed->text_encoding = encoding;
    typed->count         = static_cast<uint32_t>(typed->text.size());
    return typed;
}

static std::shared_ptr<PyMetadataTypedValue>
metadata_typed_bytes(nb::handle value, uint64_t max_bytes)
{
    if (max_bytes > kPyMetadataTypedMaxValueBytes) {
        throw std::invalid_argument("max_bytes exceeds the Python limit");
    }
    if (!PyBytes_Check(value.ptr())) {
        throw std::invalid_argument("byte value must be bytes");
    }
    char* bytes           = nullptr;
    Py_ssize_t byte_count = 0;
    if (PyBytes_AsStringAndSize(value.ptr(), &bytes, &byte_count) < 0) {
        throw nb::python_error();
    }
    if (byte_count < 0 || static_cast<uint64_t>(byte_count) > max_bytes
        || static_cast<uint64_t>(byte_count) > UINT32_MAX) {
        throw std::invalid_argument("byte value exceeds the byte limit");
    }
    auto typed       = std::make_shared<PyMetadataTypedValue>();
    typed->kind      = MetaValueKind::Bytes;
    typed->elem_type = MetaElementType::U8;
    typed->count     = static_cast<uint32_t>(byte_count);
    typed->payload.resize(static_cast<size_t>(byte_count));
    if (byte_count != 0) {
        std::memcpy(typed->payload.data(), bytes,
                    static_cast<size_t>(byte_count));
    }
    return typed;
}

template<class Value>
static void
append_typed_array_value(PyMetadataTypedValue& typed, Value value)
{
    const size_t offset = typed.payload.size();
    typed.payload.resize(offset + sizeof(Value));
    std::memcpy(typed.payload.data() + offset, &value, sizeof(Value));
}

static std::shared_ptr<PyMetadataTypedValue>
metadata_typed_array(MetaElementType element_type, nb::handle values,
                     uint64_t max_bytes)
{
    if (max_bytes > kPyMetadataTypedMaxValueBytes) {
        throw std::invalid_argument("max_bytes exceeds the Python limit");
    }
    size_t element_size = 0U;
    switch (element_type) {
    case MetaElementType::U8: element_size = sizeof(uint8_t); break;
    case MetaElementType::I8: element_size = sizeof(int8_t); break;
    case MetaElementType::U16: element_size = sizeof(uint16_t); break;
    case MetaElementType::I16: element_size = sizeof(int16_t); break;
    case MetaElementType::U32: element_size = sizeof(uint32_t); break;
    case MetaElementType::I32: element_size = sizeof(int32_t); break;
    case MetaElementType::U64: element_size = sizeof(uint64_t); break;
    case MetaElementType::I64: element_size = sizeof(int64_t); break;
    case MetaElementType::URational: element_size = sizeof(URational); break;
    case MetaElementType::SRational: element_size = sizeof(SRational); break;
    default:
        throw std::invalid_argument(
            "arrays require an integer or rational element type");
    }
    const uint64_t max_count = max_bytes / element_size;
    const size_t count       = python_sequence_length(values, "array values",
                                                      max_count);
    auto typed               = std::make_shared<PyMetadataTypedValue>();
    typed->payload.reserve(count * element_size);
    for (size_t i = 0U; i < count; ++i) {
        const nb::handle item = python_sequence_item(values, i);
        switch (element_type) {
        case MetaElementType::U8:
            append_typed_array_value(
                *typed, static_cast<uint8_t>(
                            python_unsigned_integer(item, UINT8_MAX,
                                                    "U8 array value")));
            break;
        case MetaElementType::I8:
            append_typed_array_value(
                *typed, static_cast<int8_t>(
                            python_signed_integer(item, INT8_MIN, INT8_MAX,
                                                  "I8 array value")));
            break;
        case MetaElementType::U16:
            append_typed_array_value(
                *typed, static_cast<uint16_t>(
                            python_unsigned_integer(item, UINT16_MAX,
                                                    "U16 array value")));
            break;
        case MetaElementType::I16:
            append_typed_array_value(
                *typed, static_cast<int16_t>(
                            python_signed_integer(item, INT16_MIN, INT16_MAX,
                                                  "I16 array value")));
            break;
        case MetaElementType::U32:
            append_typed_array_value(
                *typed, static_cast<uint32_t>(
                            python_unsigned_integer(item, UINT32_MAX,
                                                    "U32 array value")));
            break;
        case MetaElementType::I32:
            append_typed_array_value(
                *typed, static_cast<int32_t>(
                            python_signed_integer(item, INT32_MIN, INT32_MAX,
                                                  "I32 array value")));
            break;
        case MetaElementType::U64:
            append_typed_array_value(*typed,
                                     python_unsigned_integer(item, UINT64_MAX,
                                                             "U64 array value"));
            break;
        case MetaElementType::I64:
            append_typed_array_value(*typed,
                                     python_signed_integer(item, INT64_MIN,
                                                           INT64_MAX,
                                                           "I64 array value"));
            break;
        case MetaElementType::URational:
        case MetaElementType::SRational: {
            if (python_sequence_length(item, "rational array item", 2U) != 2U) {
                throw std::invalid_argument(
                    "rational array items must contain exactly two integers");
            }
            const nb::handle numer = python_sequence_item(item, 0U);
            const nb::handle denom = python_sequence_item(item, 1U);
            if (element_type == MetaElementType::URational) {
                const URational rational {
                    static_cast<uint32_t>(
                        python_unsigned_integer(numer, UINT32_MAX,
                                                "rational numerator")),
                    static_cast<uint32_t>(
                        python_unsigned_integer(denom, UINT32_MAX,
                                                "rational denominator")),
                };
                append_typed_array_value(*typed, rational);
            } else {
                const SRational rational {
                    static_cast<int32_t>(
                        python_signed_integer(numer, INT32_MIN, INT32_MAX,
                                              "rational numerator")),
                    static_cast<int32_t>(
                        python_signed_integer(denom, INT32_MIN, INT32_MAX,
                                              "rational denominator")),
                };
                append_typed_array_value(*typed, rational);
            }
            break;
        }
        default: throw std::invalid_argument("unsupported array element type");
        }
    }
    if (count > UINT32_MAX) {
        throw std::invalid_argument("array count exceeds the 32-bit limit");
    }
    typed->kind      = MetaValueKind::Array;
    typed->elem_type = element_type;
    typed->count     = static_cast<uint32_t>(count);
    return typed;
}

static MetaKeyView
metadata_typed_key_view(const PyMetadataTypedKey& key)
{
    if (key.kind == MetaKeyKind::ExifTag) {
        return make_exif_tag_key_view(key.ifd, key.tag);
    }
    if (key.kind == MetaKeyKind::ExrAttribute)
        return make_exr_attribute_key_view(key.part_index, key.name);
    if (key.kind == MetaKeyKind::Comment)
        return make_comment_key_view();
    if (key.kind == MetaKeyKind::PngText)
        return make_png_text_key_view(key.png_keyword, key.png_field);
    if (key.kind == MetaKeyKind::IptcDataset)
        return make_iptc_dataset_key_view(key.iptc_record, key.iptc_dataset);
    if (key.kind == MetaKeyKind::IccHeaderField)
        return make_icc_header_field_key_view(key.icc_header_offset);
    if (key.kind == MetaKeyKind::IccTag)
        return make_icc_tag_key_view(key.icc_tag_signature);
    if (key.kind == MetaKeyKind::XmpProperty)
        return make_xmp_property_key_view(key.schema_ns, key.property_path);
    return MetaKeyView {};
}

static MetaValueView
metadata_typed_value_view(const PyMetadataTypedValue& value)
{
    if (value.kind == MetaValueKind::Text) {
        return make_value_view_text(value.text, value.text_encoding);
    }
    if (value.kind == MetaValueKind::Array) {
        return make_value_view_array(value.elem_type, value.payload,
                                     value.count);
    }
    if (value.kind == MetaValueKind::Bytes) {
        return make_value_view_bytes(value.payload);
    }
    if (value.kind != MetaValueKind::Scalar) {
        return MetaValueView {};
    }
    switch (value.elem_type) {
    case MetaElementType::U8:
        return make_value_view_u8(static_cast<uint8_t>(value.unsigned_value));
    case MetaElementType::I8:
        return make_value_view_i8(static_cast<int8_t>(value.signed_value));
    case MetaElementType::U16:
        return make_value_view_u16(static_cast<uint16_t>(value.unsigned_value));
    case MetaElementType::I16:
        return make_value_view_i16(static_cast<int16_t>(value.signed_value));
    case MetaElementType::U32:
        return make_value_view_u32(static_cast<uint32_t>(value.unsigned_value));
    case MetaElementType::I32:
        return make_value_view_i32(static_cast<int32_t>(value.signed_value));
    case MetaElementType::U64: return make_value_view_u64(value.unsigned_value);
    case MetaElementType::I64: return make_value_view_i64(value.signed_value);
    case MetaElementType::F32:
        return make_value_view_f32_bits(
            static_cast<uint32_t>(value.unsigned_value));
    case MetaElementType::F64:
        return make_value_view_f64_bits(value.unsigned_value);
    case MetaElementType::URational:
        return make_value_view_urational(value.urational.numer,
                                         value.urational.denom);
    case MetaElementType::SRational:
        return make_value_view_srational(value.srational.numer,
                                         value.srational.denom);
    default: return MetaValueView {};
    }
}

static MetadataAuthoringEntry
metadata_typed_authoring_entry(const PyMetadataTypedEntry& entry)
{
    if (!entry.key || !entry.value) {
        throw std::invalid_argument("typed entry requires a key and value");
    }
    MetadataAuthoringEntry result;
    result.key        = metadata_typed_key_view(*entry.key);
    result.value      = metadata_typed_value_view(*entry.value);
    result.wire_type  = entry.wire_type;
    result.wire_count = entry.wire_count;
    return result;
}

static PyMetadataTypedEntry
metadata_typed_entry(std::shared_ptr<PyMetadataTypedKey> key,
                     std::shared_ptr<PyMetadataTypedValue> value,
                     WireFamily wire_family, uint16_t wire_type_code,
                     uint32_t wire_count)
{
    PyMetadataTypedEntry entry;
    entry.key        = std::move(key);
    entry.value      = std::move(value);
    entry.wire_type  = { wire_family, wire_type_code };
    entry.wire_count = wire_count;
    return entry;
}

static PyMetadataTypedEntry
metadata_typed_xmp_container(nb::handle schema_ns, nb::handle property_path,
                             XmpContainerKind kind, uint32_t max_key_bytes)
{
    const uint8_t kind_value = static_cast<uint8_t>(kind);
    if (kind_value < static_cast<uint8_t>(XmpContainerKind::Struct)
        || kind_value > static_cast<uint8_t>(XmpContainerKind::LangAlt)) {
        throw std::invalid_argument(
            "custom XMP container kind must be Struct, Bag, Seq, or LangAlt");
    }
    const std::shared_ptr<PyMetadataTypedKey> key
        = metadata_typed_xmp_key(schema_ns, property_path, max_key_bytes);
    const MetadataAuthoringEntry declaration
        = make_xmp_container_entry(key->schema_ns, key->property_path, kind);
    auto value = std::make_shared<PyMetadataTypedValue>();
    return metadata_typed_entry(key, std::move(value),
                                declaration.wire_type.family,
                                declaration.wire_type.code,
                                declaration.wire_count);
}

static PyMetadataTypedEditOperation
metadata_typed_add(const PyMetadataTypedEntry& entry)
{
    PyMetadataTypedEditOperation operation;
    operation.kind  = MetadataEditingOperationKind::Add;
    operation.entry = entry;
    return operation;
}

static PyMetadataTypedEditOperation
metadata_typed_set(const PyMetadataTypedEntry& entry, uint32_t occurrence)
{
    PyMetadataTypedEditOperation operation;
    operation.kind       = MetadataEditingOperationKind::Set;
    operation.entry      = entry;
    operation.occurrence = occurrence;
    return operation;
}

static PyMetadataTypedEditOperation
metadata_typed_remove(std::shared_ptr<PyMetadataTypedKey> key,
                      uint32_t occurrence)
{
    PyMetadataTypedEditOperation operation;
    operation.kind       = MetadataEditingOperationKind::Remove;
    operation.entry.key  = std::move(key);
    operation.occurrence = occurrence;
    return operation;
}

static PyMetadataTypedEditOperation
metadata_typed_remove_all(std::shared_ptr<PyMetadataTypedKey> key)
{
    return metadata_typed_remove(std::move(key),
                                 kMetadataEditingAllOccurrences);
}

static std::shared_ptr<PyDocument>
create_metadata_store_python(nb::handle entries, uint32_t max_entries,
                             uint32_t max_key_bytes, uint64_t max_arena_bytes,
                             uint64_t max_value_bytes,
                             MetadataAuthoringDuplicatePolicy duplicate_policy,
                             bool validate)
{
    if (max_entries > 200000U || max_key_bytes > kPyMetadataTypedMaxKeyBytes
        || max_arena_bytes > 64ULL * 1024ULL * 1024ULL
        || max_value_bytes > kPyMetadataTypedMaxValueBytes) {
        throw std::invalid_argument(
            "typed authoring limit exceeds the Python limit");
    }
    const size_t count = python_sequence_length(entries, "entries",
                                                max_entries);
    std::vector<MetadataAuthoringEntry> request_entries;
    request_entries.reserve(count);
    std::vector<std::shared_ptr<PyMetadataTypedKey>> keep_keys;
    std::vector<std::shared_ptr<PyMetadataTypedValue>> keep_values;
    keep_keys.reserve(count);
    keep_values.reserve(count);
    for (size_t i = 0U; i < count; ++i) {
        const PyMetadataTypedEntry& entry
            = nb::cast<const PyMetadataTypedEntry&>(
                python_sequence_item(entries, i));
        if (!entry.key || !entry.value) {
            throw std::invalid_argument("typed entry requires a key and value");
        }
        keep_keys.push_back(entry.key);
        keep_values.push_back(entry.value);
        request_entries.push_back(metadata_typed_authoring_entry(entry));
    }

    MetadataAuthoringOptions options;
    options.max_entries      = max_entries;
    options.max_key_bytes    = max_key_bytes;
    options.max_arena_bytes  = max_arena_bytes;
    options.max_value_bytes  = max_value_bytes;
    options.duplicate_policy = duplicate_policy;
    options.validate         = validate;
    MetaStore created;
    MetadataAuthoringResult result;
    {
        nb::gil_scoped_release gil_release;
        result = create_metadata_store(request_entries, &created, options);
    }
    if (!result.ok()) {
        std::string message = "typed metadata creation failed: ";
        message += metadata_authoring_status_name(result.status);
        if (result.failed_entry != kInvalidMetadataAuthoringEntry) {
            message += " at entry ";
            message += std::to_string(result.failed_entry);
        }
        throw std::invalid_argument(message);
    }

    auto document                        = std::make_shared<PyDocument>();
    document->store                      = std::move(created);
    document->result.xmp.entries_decoded = active_xmp_entry_count(
        document->store);
    return document;
}

static void
validate_metadata_serialization_limit(uint64_t max_output_bytes)
{
    if (max_output_bytes == 0U
        || max_output_bytes > kPyMetadataTypedMaxValueBytes
        || max_output_bytes > UINT32_MAX
        || max_output_bytes
               > static_cast<uint64_t>(std::numeric_limits<size_t>::max())) {
        throw std::invalid_argument(
            "max_output_bytes is outside the Python serialization limit");
    }
}

static nb::bytes
serialize_iptc_iim_python(std::shared_ptr<PyDocument> document,
                          uint64_t max_output_bytes)
{
    validate_metadata_serialization_limit(max_output_bytes);
    IptcIimSerializeOptions options;
    options.max_output_bytes = max_output_bytes;
    IptcIimSerializeResult measured;
    {
        nb::gil_scoped_release gil_release;
        measured = serialize_iptc_iim(document->store, std::span<std::byte> {},
                                      options);
    }
    if (measured.status == IptcIimSerializeStatus::NoIptcData) {
        return nb::bytes("", 0U);
    }
    if (measured.status != IptcIimSerializeStatus::OutputTruncated) {
        std::string message = "IPTC-IIM serialization failed: ";
        message += iptc_iim_serialize_status_name(measured.status);
        throw std::runtime_error(message);
    }
    if (measured.needed == 0U || measured.needed > max_output_bytes
        || measured.needed
               > static_cast<uint64_t>(std::numeric_limits<size_t>::max())) {
        throw std::runtime_error(
            "IPTC-IIM serializer returned an invalid size");
    }
    std::vector<std::byte> output(static_cast<size_t>(measured.needed));
    IptcIimSerializeResult serialized;
    {
        nb::gil_scoped_release gil_release;
        serialized = serialize_iptc_iim(document->store,
                                        std::span<std::byte>(output.data(),
                                                             output.size()),
                                        options);
    }
    if (!serialized.ok() || serialized.written != measured.needed
        || serialized.needed != measured.needed) {
        std::string message = "IPTC-IIM serialization failed: ";
        message += iptc_iim_serialize_status_name(serialized.status);
        throw std::runtime_error(message);
    }
    return nb::bytes(reinterpret_cast<const char*>(output.data()),
                     static_cast<size_t>(serialized.written));
}

static nb::bytes
serialize_icc_profile_python(std::shared_ptr<PyDocument> document,
                             uint64_t max_output_bytes)
{
    validate_metadata_serialization_limit(max_output_bytes);
    IccProfileSerializeOptions options;
    options.max_output_bytes  = max_output_bytes;
    options.profile_id_policy = IccProfileIdPolicy::Clear;
    IccProfileSerializeResult measured;
    {
        nb::gil_scoped_release gil_release;
        measured = serialize_icc_profile(document->store,
                                         std::span<std::byte> {}, options);
    }
    if (measured.status != IccProfileSerializeStatus::OutputTruncated) {
        std::string message = "ICC profile serialization failed: ";
        message += icc_profile_serialize_status_name(measured.status);
        throw std::runtime_error(message);
    }
    if (measured.needed == 0U || measured.needed > max_output_bytes
        || measured.needed
               > static_cast<uint64_t>(std::numeric_limits<size_t>::max())) {
        throw std::runtime_error("ICC serializer returned an invalid size");
    }
    std::vector<std::byte> output(static_cast<size_t>(measured.needed));
    IccProfileSerializeResult serialized;
    {
        nb::gil_scoped_release gil_release;
        serialized = serialize_icc_profile(document->store,
                                           std::span<std::byte>(output.data(),
                                                                output.size()),
                                           options);
    }
    if (!serialized.ok() || serialized.written != measured.needed
        || serialized.needed != measured.needed) {
        std::string message = "ICC profile serialization failed: ";
        message += icc_profile_serialize_status_name(serialized.status);
        throw std::runtime_error(message);
    }
    return nb::bytes(reinterpret_cast<const char*>(output.data()),
                     static_cast<size_t>(serialized.written));
}

static std::shared_ptr<PyDocument>
xmp_only_document(std::shared_ptr<PyDocument> source)
{
    if (!document_xmp_read_complete(*source)) {
        throw std::invalid_argument(
            "XMP extraction requires a complete scan, payload and XMP decode");
    }
    auto document = std::make_shared<PyDocument>();
    MetadataValidationResult result;
    {
        nb::gil_scoped_release gil_release;
        result = extract_xmp_store(source->store, &document->store);
        if (result.ok())
            document->result.xmp.entries_decoded = active_xmp_entry_count(
                document->store);
    }
    if (!result.ok()) {
        std::string message = "XMP extraction failed: ";
        message += metadata_validation_status_name(result.status);
        throw std::invalid_argument(message);
    }
    return document;
}

static std::shared_ptr<PyDocument>
edit_metadata_typed_document(std::shared_ptr<PyDocument> source,
                             nb::handle operations,
                             MetadataTypedEditingAddPolicy add_policy,
                             uint32_t max_operations, uint32_t max_entries,
                             uint32_t max_key_bytes, uint64_t max_arena_bytes,
                             uint64_t max_value_bytes,
                             uint64_t max_request_bytes, bool validate)
{
    if (max_operations > kMetadataTypedEditingMaxOperations
        || max_entries > 200000U || max_key_bytes > kPyMetadataTypedMaxKeyBytes
        || max_arena_bytes > 64ULL * 1024ULL * 1024ULL
        || max_value_bytes > kPyMetadataTypedMaxValueBytes
        || max_request_bytes > 8ULL * 1024ULL * 1024ULL) {
        throw std::invalid_argument(
            "typed editing limit exceeds the Python limit");
    }
    const size_t count = python_sequence_length(operations, "operations",
                                                max_operations);
    std::vector<MetadataTypedEditingOperation> request_operations;
    request_operations.reserve(count);
    std::vector<std::shared_ptr<PyMetadataTypedKey>> keep_keys;
    std::vector<std::shared_ptr<PyMetadataTypedValue>> keep_values;
    keep_keys.reserve(count);
    keep_values.reserve(count);
    for (size_t i = 0U; i < count; ++i) {
        const PyMetadataTypedEditOperation& operation
            = nb::cast<const PyMetadataTypedEditOperation&>(
                python_sequence_item(operations, i));
        if (!operation.entry.key) {
            throw std::invalid_argument(
                "typed editing operation requires a key");
        }
        keep_keys.push_back(operation.entry.key);
        MetadataTypedEditingOperation converted;
        converted.kind      = operation.kind;
        converted.entry.key = metadata_typed_key_view(*operation.entry.key);
        if (operation.kind != MetadataEditingOperationKind::Remove) {
            if (!operation.entry.value) {
                throw std::invalid_argument(
                    "typed add and set operations require a value");
            }
            keep_values.push_back(operation.entry.value);
            converted.entry.value = metadata_typed_value_view(
                *operation.entry.value);
        }
        converted.entry.wire_type  = operation.entry.wire_type;
        converted.entry.wire_count = operation.entry.wire_count;
        converted.occurrence       = operation.occurrence;
        request_operations.push_back(converted);
    }

    MetadataTypedEditingOptions options;
    options.add_policy                     = add_policy;
    options.max_operations                 = max_operations;
    options.max_entries                    = max_entries;
    options.max_key_bytes                  = max_key_bytes;
    options.max_arena_bytes                = max_arena_bytes;
    options.max_value_bytes                = max_value_bytes;
    options.max_request_bytes              = max_request_bytes;
    options.validation.validate_schema     = validate;
    options.validation.validate_wire_hints = validate;
    MetaStore edited;
    MetadataTypedEditingResult result;
    {
        nb::gil_scoped_release gil_release;
        result = edit_metadata_typed(source->store, request_operations, &edited,
                                     options);
    }
    if (!result.ok()) {
        std::string message = "typed metadata editing failed: ";
        message += metadata_typed_editing_status_name(result.status);
        if (result.validation_issue != MetadataValidationIssueCode::None) {
            message += " (";
            message += metadata_validation_issue_code_name(
                result.validation_issue);
            message += ")";
        }
        if (result.failed_operation_index
            != kInvalidMetadataEditingOperationIndex) {
            message += " at operation ";
            message += std::to_string(result.failed_operation_index);
        }
        throw std::invalid_argument(message);
    }

    auto document                        = std::make_shared<PyDocument>();
    document->store                      = std::move(edited);
    document->result.xmp.entries_decoded = active_xmp_entry_count(
        document->store);
    return document;
}

static void
bind_typed_metadata(nb::module_& module)
{
    nb::enum_<MetadataAuthoringDuplicatePolicy>(
        module, "MetadataAuthoringDuplicatePolicy")
        .value("Allow", MetadataAuthoringDuplicatePolicy::Allow)
        .value("RejectExactKeys",
               MetadataAuthoringDuplicatePolicy::RejectExactKeys);

    nb::enum_<MetadataTypedEditingAddPolicy>(module,
                                             "MetadataTypedEditingAddPolicy")
        .value("FailIfPresent", MetadataTypedEditingAddPolicy::FailIfPresent)
        .value("Append", MetadataTypedEditingAddPolicy::Append);

    nb::class_<PyMetadataTypedKey>(module, "MetadataTypedKey")
        .def_prop_ro("kind",
                     [](const PyMetadataTypedKey& key) { return key.kind; })
        .def_prop_ro("ifd",
                     [](const PyMetadataTypedKey& key) -> nb::object {
                         if (key.kind != MetaKeyKind::ExifTag) {
                             return nb::none();
                         }
                         return nb::str(key.ifd.c_str(), key.ifd.size());
                     })
        .def_prop_ro("tag",
                     [](const PyMetadataTypedKey& key) -> nb::object {
                         if (key.kind != MetaKeyKind::ExifTag) {
                             return nb::none();
                         }
                         return nb::int_(key.tag);
                     })
        .def_prop_ro("part_index",
                     [](const PyMetadataTypedKey& key) -> nb::object {
                         if (key.kind != MetaKeyKind::ExrAttribute)
                             return nb::none();
                         return nb::int_(key.part_index);
                     })
        .def_prop_ro("name",
                     [](const PyMetadataTypedKey& key) -> nb::object {
                         if (key.kind != MetaKeyKind::ExrAttribute)
                             return nb::none();
                         return nb::str(key.name.c_str(), key.name.size());
                     })
        .def_prop_ro("png_text_keyword", &metadata_typed_key_png_keyword)
        .def_prop_ro("png_text_field", &metadata_typed_key_png_field)
        .def_prop_ro("iptc_record", &metadata_typed_key_iptc_record)
        .def_prop_ro("iptc_dataset", &metadata_typed_key_iptc_dataset)
        .def_prop_ro("icc_header_offset", &metadata_typed_key_icc_header_offset)
        .def_prop_ro("icc_tag_signature", &metadata_typed_key_icc_tag_signature)
        .def_prop_ro("schema_ns",
                     [](const PyMetadataTypedKey& key) -> nb::object {
                         if (key.kind != MetaKeyKind::XmpProperty) {
                             return nb::none();
                         }
                         return nb::str(key.schema_ns.c_str(),
                                        key.schema_ns.size());
                     })
        .def_prop_ro("property_path",
                     [](const PyMetadataTypedKey& key) -> nb::object {
                         if (key.kind != MetaKeyKind::XmpProperty) {
                             return nb::none();
                         }
                         return nb::str(key.property_path.c_str(),
                                        key.property_path.size());
                     });

    nb::class_<PyMetadataTypedValue>(module, "MetadataTypedValue")
        .def_prop_ro("kind",
                     [](const PyMetadataTypedValue& value) {
                         return value.kind;
                     })
        .def_prop_ro("elem_type",
                     [](const PyMetadataTypedValue& value) {
                         return value.elem_type;
                     })
        .def_prop_ro("text_encoding",
                     [](const PyMetadataTypedValue& value) {
                         return value.text_encoding;
                     })
        .def_prop_ro("count", [](const PyMetadataTypedValue& value) {
            return value.count;
        });

    nb::class_<PyMetadataTypedEntry>(module, "MetadataTypedEntry")
        .def_prop_ro("key",
                     [](const PyMetadataTypedEntry& entry) { return entry.key; })
        .def_prop_ro("value",
                     [](const PyMetadataTypedEntry& entry) {
                         return entry.value;
                     })
        .def_prop_ro("wire_family",
                     [](const PyMetadataTypedEntry& entry) {
                         return entry.wire_type.family;
                     })
        .def_prop_ro("wire_type_code",
                     [](const PyMetadataTypedEntry& entry) {
                         return entry.wire_type.code;
                     })
        .def_prop_ro("wire_count", [](const PyMetadataTypedEntry& entry) {
            return entry.wire_count;
        });

    nb::class_<PyMetadataTypedEditOperation>(module,
                                             "MetadataTypedEditOperation")
        .def_prop_ro("kind",
                     [](const PyMetadataTypedEditOperation& operation) {
                         return operation.kind;
                     })
        .def_prop_ro("occurrence",
                     [](const PyMetadataTypedEditOperation& operation) {
                         return operation.occurrence;
                     });

    module.def("metadata_typed_exif_key", &metadata_typed_exif_key, "ifd"_a,
               "tag"_a, "max_key_bytes"_a = kPyMetadataTypedMaxKeyBytes,
               "Create an exact EXIF/TIFF IFD and tag key.");
    module.def("metadata_typed_exr_key", &metadata_typed_exr_key,
               "part_index"_a, "name"_a, "max_key_bytes"_a = 255U,
               "Create a part-specific EXR attribute key.");
    module.def("metadata_typed_comment_key", &metadata_typed_comment_key,
               "Create a native comment key for a detached store.");
    module.def("metadata_typed_png_text_key", &metadata_typed_png_text_key,
               "keyword"_a, "field"_a = "text",
               "Create a detached PNG text key with a Latin-1 keyword.");
    module.def("metadata_typed_iptc_key", &metadata_typed_iptc_key, "record"_a,
               "dataset"_a, "Create an 8-bit IPTC-IIM record and dataset key.");
    module.def("metadata_typed_icc_header_key", &metadata_typed_icc_header_key,
               "offset"_a, "Create a bounded ICC header-field offset key.");
    module.def("metadata_typed_icc_tag_key", &metadata_typed_icc_tag_key,
               "signature"_a,
               "Create an ICC tag key from its unsigned 32-bit signature.");
    module.def("metadata_typed_float", &metadata_typed_float, "element_type"_a,
               "value"_a, "Create a finite F32 or F64 scalar.");
    module.def("metadata_typed_xmp_key", &metadata_typed_xmp_key, "schema_ns"_a,
               "property_path"_a,
               "max_key_bytes"_a = kPyMetadataTypedMaxKeyBytes,
               "Create an exact namespace URI and property path key.");
    module.def("metadata_typed_integer", &metadata_typed_integer,
               "element_type"_a, "value"_a,
               "Create a bounded typed integer scalar.");
    module.def("metadata_typed_urational", &metadata_typed_urational, "numer"_a,
               "denom"_a, "Create an unsigned rational scalar.");
    module.def("metadata_typed_srational", &metadata_typed_srational, "numer"_a,
               "denom"_a, "Create a signed rational scalar.");
    module.def("metadata_typed_array", &metadata_typed_array, "element_type"_a,
               "values"_a, "max_bytes"_a = kPyMetadataTypedMaxValueBytes,
               "Create a bounded integer or rational array. "
               "Rational items are exact two-integer pairs.");
    module.def("metadata_typed_text", &metadata_typed_text, "value"_a,
               "encoding"_a  = TextEncoding::Utf8,
               "max_bytes"_a = kPyMetadataTypedMaxValueBytes,
               "Create bounded UTF-8 or ASCII text.");
    module.def("metadata_typed_bytes", &metadata_typed_bytes, "value"_a,
               "max_bytes"_a = kPyMetadataTypedMaxValueBytes,
               "Copy a bounded Python bytes value into owned metadata storage.");
    module.def("metadata_typed_entry", &metadata_typed_entry, "key"_a,
               "value"_a, "wire_family"_a = WireFamily::None,
               "wire_type_code"_a = 0U, "wire_count"_a = 0U,
               "Pair an exact key and typed value with optional wire hints.");
    module.def(
        "metadata_typed_xmp_container", &metadata_typed_xmp_container,
        "schema_ns"_a, "property_path"_a, "kind"_a,
        "max_key_bytes"_a = kPyMetadataTypedMaxKeyBytes,
        "Create an explicit custom XMP Struct, Bag, Seq, or LangAlt declaration.");
    module.def("metadata_typed_add", &metadata_typed_add, "entry"_a);
    module.def("metadata_typed_set", &metadata_typed_set, "entry"_a,
               "occurrence"_a = kMetadataTypedEditingUniqueOccurrence);
    module.def("metadata_typed_remove", &metadata_typed_remove, "key"_a,
               "occurrence"_a = kMetadataTypedEditingUniqueOccurrence);
    module.def("metadata_typed_remove_all", &metadata_typed_remove_all,
               "key"_a);
    module.def("create_metadata_store", &create_metadata_store_python,
               "entries"_a, "max_entries"_a = 200000U,
               "max_key_bytes"_a    = kPyMetadataTypedMaxKeyBytes,
               "max_arena_bytes"_a  = 64ULL * 1024ULL * 1024ULL,
               "max_value_bytes"_a  = kPyMetadataTypedMaxValueBytes,
               "duplicate_policy"_a = MetadataAuthoringDuplicatePolicy::Allow,
               "validate"_a         = true,
               "Create a detached typed EXIF/XMP/IPTC-IIM/ICC/EXR store. "
               "Entries are validated and copied into owned storage.");
}

}  // namespace
