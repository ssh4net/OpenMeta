// SPDX-License-Identifier: Apache-2.0

#include "gps_edit_internal.h"

#include <array>
#include <string_view>
#include <utility>

#if defined(OPENMETA_HAS_EXPAT) && OPENMETA_HAS_EXPAT
#    include <expat.h>
#endif

namespace openmeta::gps_edit_internal {
#if defined(OPENMETA_HAS_EXPAT) && OPENMETA_HAS_EXPAT
namespace {

    // Locations refer to the original packet, never a reserialized store.
    // Only the four selected simple EXIF properties may produce edits.
    struct Property final {
        size_t begin       = 0U;
        size_t end         = 0U;
        size_t value_begin = 0U;
        size_t value_end   = 0U;
        bool present       = false;
        std::string value;
    };

    struct Packet final {
        XML_Parser parser = nullptr;
        std::string_view xml;
        const GpsPositionEdit* edit = nullptr;
        std::array<Property, kProperties.size()> fields {};
        size_t active              = kProperties.size();
        uint32_t depth             = 0U;
        uint32_t rdf_depth         = 0U;
        uint32_t description_depth = 0U;
        bool saw_rdf               = false;
        bool primary               = false;
        bool wrapper               = false;
        GpsEditStatus status       = GpsEditStatus::Ok;
    };

    static void stop(Packet& packet, GpsEditStatus status)
    {
        packet.status = status;
        XML_StopParser(packet.parser, XML_FALSE);
    }

    static bool event_range(Packet& packet, size_t* begin, size_t* end)
    {
#    if XML_MAJOR_VERSION > 2 \
        || (XML_MAJOR_VERSION == 2 && XML_MINOR_VERSION >= 9)
        const int64_t offset = XML_GetCurrentByteIndex64(packet.parser);
        const uint64_t count = XML_GetCurrentByteCount64(packet.parser);
#    else
        const XML_Index offset = XML_GetCurrentByteIndex(packet.parser);
        const int count        = XML_GetCurrentByteCount(packet.parser);
#    endif
        if (offset < 0 || count == 0
            || static_cast<uint64_t>(offset) > packet.xml.size()
            || static_cast<uint64_t>(count)
                   > packet.xml.size() - static_cast<size_t>(offset)) {
            stop(packet, GpsEditStatus::Unsupported);
            return false;
        }
        *begin = static_cast<size_t>(offset);
        *end   = *begin + static_cast<size_t>(count);
        return true;
    }

    static constexpr std::string_view kExif = "http://ns.adobe.com/exif/1.0/";
    static constexpr std::string_view kRdf
        = "http://www.w3.org/1999/02/22-rdf-syntax-ns#";

    struct Name final {
        std::string_view uri;
        std::string_view local;
        std::string_view prefix;
    };

    static Name name_parts(std::string_view name)
    {
        const size_t first = name.find('|');
        if (first == std::string_view::npos) {
            return { {}, name, {} };
        }
        const std::string_view uri = name.substr(0U, first);
        name.remove_prefix(first + 1U);
        const size_t second = name.find('|');
        if (second == std::string_view::npos) {
            return { uri, name, {} };
        }
        return { uri, name.substr(0U, second), name.substr(second + 1U) };
    }

    static size_t selected_field(Packet& packet, const Name& name)
    {
        if (name.uri == kExif) {
            for (size_t i = 0U; i < kProperties.size(); ++i) {
                const GpsEditAction action = i < 2U ? packet.edit->position
                                                    : packet.edit->altitude;
                if (action != GpsEditAction::Keep
                    && name.local == kProperties[i]) {
                    return i;
                }
            }
            if (packet.edit->position != GpsEditAction::Keep
                && (name.local == "GPSLatitudeRef"
                    || name.local == "GPSLongitudeRef")) {
                stop(packet, GpsEditStatus::Unsupported);
            }
        }
        return kProperties.size();
    }

    static bool whitespace(char ch)
    {
        return ch == ' ' || ch == '\n' || ch == '\r' || ch == '\t';
    }

    // Expat has already validated the tag and resolved the qualified name.
    // Walk only its quoted attributes. Never search the entire XML string.
    static bool locate_attribute(std::string_view xml, const Name& name,
                                 size_t start, size_t end, Property* property)
    {
        size_t pos = start + 1U;
        while (pos < end && !whitespace(xml[pos])) {
            ++pos;
        }
        while (pos < end) {
            const size_t begin = pos;
            while (pos < end && whitespace(xml[pos])) {
                ++pos;
            }
            const size_t key = pos;
            while (pos < end && !whitespace(xml[pos]) && xml[pos] != '=') {
                ++pos;
            }
            const std::string_view token = xml.substr(key, pos - key);
            while (pos < end && whitespace(xml[pos])) {
                ++pos;
            }
            if (pos == end || xml[pos++] != '=') {
                return false;
            }
            while (pos < end && whitespace(xml[pos])) {
                ++pos;
            }
            if (pos == end || (xml[pos] != '"' && xml[pos] != '\'')) {
                return false;
            }
            const char quote   = xml[pos++];
            const size_t value = pos;
            while (pos < end && xml[pos] != quote) {
                ++pos;
            }
            if (pos == end) {
                return false;
            }
            const size_t colon = token.find(':');
            if (colon != std::string_view::npos
                && token.substr(0U, colon) == name.prefix
                && token.substr(colon + 1U) == name.local) {
                property->begin       = begin;
                property->end         = pos + 1U;
                property->value_begin = value;
                property->value_end   = pos;
                return true;
            }
            ++pos;
        }
        return false;
    }

    static void XMLCALL reject_doctype(void* user, const XML_Char*,
                                       const XML_Char*, const XML_Char*, int)
    {
        stop(*static_cast<Packet*>(user), GpsEditStatus::Malformed);
    }

    static void XMLCALL start_element(void* user, const XML_Char* name,
                                      const XML_Char** attrs)
    {
        Packet& packet = *static_cast<Packet*>(user);
        if (++packet.depth > 64U) {
            stop(packet, GpsEditStatus::LimitExceeded);
            return;
        }
        if (packet.active < kProperties.size()) {
            stop(packet, GpsEditStatus::Unsupported);
            return;
        }

        const Name element = name_parts(name);
        if (packet.depth == 1U && element.uri == "adobe:ns:meta/"
            && element.local == "xmpmeta") {
            packet.wrapper = true;
        }
        if (element.uri == kRdf && element.local == "RDF") {
            if (packet.saw_rdf || packet.depth != (packet.wrapper ? 2U : 1U)) {
                stop(packet, GpsEditStatus::Unsupported);
                return;
            }
            packet.rdf_depth = packet.depth;
            packet.saw_rdf   = true;
        }
        if (packet.rdf_depth != 0U && packet.depth == packet.rdf_depth + 1U
            && element.uri == kRdf && element.local == "Description") {
            packet.description_depth = packet.depth;
            packet.primary           = true;
            for (size_t i = 0U; attrs[i]; i += 2U) {
                const Name attr = name_parts(attrs[i]);
                if (attr.uri == kRdf && attr.local == "about"
                    && attrs[i + 1U][0]) {
                    packet.primary = false;
                }
            }
        }

        const size_t field = selected_field(packet, element);
        if (packet.status != GpsEditStatus::Ok) {
            return;
        }
        if (field < kProperties.size()) {
            Property& property = packet.fields[field];
            if (!packet.primary || packet.depth != packet.description_depth + 1U
                || property.present || attrs[0]) {
                stop(packet, GpsEditStatus::Unsupported);
                return;
            }
            if (!event_range(packet, &property.begin, &property.value_begin)) {
                return;
            }
            property.present = true;
            packet.active    = field;
        }
        for (size_t i = 0U; attrs[i]; i += 2U) {
            const Name attr         = name_parts(attrs[i]);
            const size_t attr_field = selected_field(packet, attr);
            if (packet.status != GpsEditStatus::Ok) {
                return;
            }
            if (attr_field == kProperties.size()) {
                continue;
            }
            Property& property = packet.fields[attr_field];
            if (!packet.primary || packet.depth != packet.description_depth
                || property.present) {
                stop(packet, GpsEditStatus::Unsupported);
                return;
            }
            size_t begin = 0U;
            size_t end   = 0U;
            if (!event_range(packet, &begin, &end)) {
                return;
            }
            if (!locate_attribute(packet.xml, attr, begin, end, &property)) {
                stop(packet, GpsEditStatus::Unsupported);
                return;
            }
            const std::string_view text(attrs[i + 1U]);
            if (text.size() > 128U) {
                stop(packet, GpsEditStatus::LimitExceeded);
                return;
            }
            property.value   = text;
            property.present = true;
        }
    }

    // Compare XML character values, including character references. Keep
    // original byte ranges separately so untouched text stays byte-identical.
    static void XMLCALL character_data(void* user, const XML_Char* text,
                                       int length)
    {
        Packet& packet = *static_cast<Packet*>(user);
        if (packet.active == kProperties.size() || length <= 0) {
            return;
        }
        auto& value = packet.fields[packet.active].value;
        if (static_cast<size_t>(length) > 128U - value.size()) {
            stop(packet, GpsEditStatus::LimitExceeded);
            return;
        }
        value.append(text, static_cast<size_t>(length));
    }

    static void XMLCALL end_element(void* user, const XML_Char*)
    {
        Packet& packet = *static_cast<Packet*>(user);
        if (packet.active < kProperties.size()) {
            Property& property = packet.fields[packet.active];
            if (!event_range(packet, &property.value_end, &property.end)) {
                return;
            }
            if (property.value_begin > property.value_end) {
                stop(packet, GpsEditStatus::Malformed);
                return;
            }
            const auto text = packet.xml.substr(property.value_begin,
                                                property.value_end
                                                    - property.value_begin);
            if (text.find('<') != std::string_view::npos) {
                stop(packet, GpsEditStatus::Unsupported);
                return;
            }
            packet.active = kProperties.size();
        }
        if (packet.depth == packet.description_depth) {
            packet.description_depth = 0U;
            packet.primary           = false;
        }
        if (packet.depth == packet.rdf_depth) {
            packet.rdf_depth = 0U;
        }
        --packet.depth;
    }

    struct Replacement final {
        size_t begin;
        size_t end;
        std::string_view value;
    };

}  // namespace
#endif

bool
update_xmp(std::span<const std::byte> packet, const GpsPositionEdit& edit,
           const Values& values, std::vector<std::byte>* rewritten,
           GpsPositionEditResult* result)
{
    if (packet.empty() || edit.xmp_policy == GpsXmpPolicy::PreserveExisting) {
        return true;
    }
#if defined(OPENMETA_HAS_EXPAT) && OPENMETA_HAS_EXPAT
    if (packet.size() > 16U * 1024U * 1024U) {
        result->status  = GpsEditStatus::LimitExceeded;
        result->message = "embedded XMP exceeds GPS edit limit";
        return false;
    }
    Packet parsed;
    parsed.edit = &edit;
    parsed.xml  = { reinterpret_cast<const char*>(packet.data()),
                    packet.size() };
    while (!parsed.xml.empty() && parsed.xml.back() == '\0') {
        parsed.xml.remove_suffix(1U);
    }
    if (parsed.xml.find('\0') != std::string_view::npos) {
        result->status  = GpsEditStatus::Unsupported;
        result->message = "GPS synchronization requires a UTF-8 XMP packet";
        return false;
    }
    parsed.parser = XML_ParserCreateNS("UTF-8", '|');
    if (!parsed.parser) {
        result->status  = GpsEditStatus::InternalError;
        result->message = "cannot create XMP parser";
        return false;
    }
    XML_SetUserData(parsed.parser, &parsed);
    XML_SetReturnNSTriplet(parsed.parser, 1);
    XML_SetElementHandler(parsed.parser, &start_element, &end_element);
    XML_SetCharacterDataHandler(parsed.parser, &character_data);
    XML_SetStartDoctypeDeclHandler(parsed.parser, &reject_doctype);
    (void)XML_SetParamEntityParsing(parsed.parser,
                                    XML_PARAM_ENTITY_PARSING_NEVER);
    const XML_Status status = XML_Parse(parsed.parser, parsed.xml.data(),
                                        static_cast<int>(parsed.xml.size()),
                                        XML_TRUE);
    XML_ParserFree(parsed.parser);
    if (status != XML_STATUS_OK || !parsed.saw_rdf) {
        result->status = parsed.status == GpsEditStatus::Ok
                             ? GpsEditStatus::Malformed
                             : parsed.status;
        result->message = "cannot safely identify primary GPS properties in XMP";
        return false;
    }
    if (edit.position == GpsEditAction::Set
        && parsed.fields[0].present != parsed.fields[1].present) {
        result->status        = GpsEditStatus::XmpConflict;
        result->message       = "incomplete XMP latitude and longitude pair";
        result->xmp_conflicts = 1U;
        return false;
    }
    if (edit.altitude == GpsEditAction::Set
        && parsed.fields[2].present != parsed.fields[3].present) {
        result->status        = GpsEditStatus::XmpConflict;
        result->message       = "incomplete XMP altitude and reference pair";
        result->xmp_conflicts = 1U;
        return false;
    }

    std::array<Replacement, kProperties.size()> patches {};
    size_t count = 0U;
    for (size_t i = 0U; i < parsed.fields.size(); ++i) {
        const Property& property = parsed.fields[i];
        if (!property.present) {
            continue;
        }
        const bool remove = (i < 2U ? edit.position : edit.altitude)
                            == GpsEditAction::Remove;
        if (!remove && xmp_value_matches(i, property.value, values.text[i])) {
            ++result->xmp_unchanged;
            continue;
        }
        if (edit.xmp_policy == GpsXmpPolicy::FailOnConflict) {
            ++result->xmp_conflicts;
        } else if (remove) {
            patches[count++] = { property.begin, property.end, {} };
            ++result->xmp_removed;
        } else {
            patches[count++] = { property.value_begin, property.value_end,
                                 values.text[i] };
            ++result->xmp_updated;
        }
    }
    if (result->xmp_conflicts != 0U) {
        result->status  = GpsEditStatus::XmpConflict;
        result->message = "embedded XMP disagrees with the requested GPS edit";
        return false;
    }
    if (count != 0U) {
        // There are at most four fields, in arbitrary document order.
        for (size_t i = 1U; i < count; ++i) {
            size_t j = i;
            while (j && patches[j].begin < patches[j - 1U].begin) {
                std::swap(patches[j], patches[j - 1U]);
                --j;
            }
        }
        size_t pos = 0U;
        for (size_t i = 0U; i < count; ++i) {
            const Replacement& patch = patches[i];
            if (patch.begin < pos || patch.end < patch.begin
                || patch.end > packet.size()) {
                result->status  = GpsEditStatus::Malformed;
                result->message = "overlapping XMP property ranges";
                return false;
            }
            const auto keep = packet.subspan(pos, patch.begin - pos);
            rewritten->insert(rewritten->end(), keep.begin(), keep.end());
            const auto bytes = std::as_bytes(std::span(patch.value));
            rewritten->insert(rewritten->end(), bytes.begin(), bytes.end());
            pos = patch.end;
        }
        const auto rest = packet.subspan(pos);
        rewritten->insert(rewritten->end(), rest.begin(), rest.end());
    }
    return true;
#else
    (void)values;
    (void)rewritten;
    result->status = GpsEditStatus::Unsupported;
    result->message
        = "editing a file with embedded XMP requires the XMP decoder or explicit preservation";
    return false;
#endif
}

}  // namespace openmeta::gps_edit_internal
