// SPDX-License-Identifier: Apache-2.0

#include "openmeta/metadata_translation.h"

#include "metadata_ratio_internal.h"
#include "xmp_datetime_internal.h"

#include "openmeta/meta_edit.h"
#include "openmeta/meta_flags.h"
#include "openmeta/meta_key.h"
#include "openmeta/meta_value.h"
#include "openmeta/metadata_reconcile.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string_view>
#include <utility>

namespace openmeta {
namespace {

    static constexpr std::string_view kXmpNsExif
        = "http://ns.adobe.com/exif/1.0/";
    static constexpr std::string_view kXmpNsPhotoshop
        = "http://ns.adobe.com/photoshop/1.0/";
    static constexpr std::string_view kXmpNsTiff
        = "http://ns.adobe.com/tiff/1.0/";
    static constexpr std::string_view kXmpNsXmp = "http://ns.adobe.com/xap/1.0/";

    static std::string_view arena_text(const ByteArena& arena,
                                       ByteSpan span) noexcept
    {
        const std::span<const std::byte> bytes = arena.span(span);
        return std::string_view(reinterpret_cast<const char*>(bytes.data()),
                                bytes.size());
    }

    enum class NativeDateField : uint8_t {
        ExifDateTimeOriginal,
        ExifDateTimeDigitized,
        ExifOffsetTimeOriginal,
        ExifOffsetTimeDigitized,
        ExifSubSecTimeOriginal,
        ExifSubSecTimeDigitized,
        IptcDateCreated,
        IptcTimeCreated,
        IptcDigitalCreationDate,
        IptcDigitalCreationTime,
    };

    using detail::xmp_datetime::ascii_digit;
    using detail::xmp_datetime::decimal_digits;
    using detail::xmp_datetime::parse_xmp_datetime;
    using detail::xmp_datetime::ParsedXmpDateTime;

    struct PlannedField final {
        NativeDateField field = NativeDateField::ExifDateTimeOriginal;
        bool present          = false;
        std::array<char, 32U> value {};
        uint8_t value_size = 0U;
    };

    struct PlannedGroup final {
        MetadataDateTranslationMapping mapping
            = MetadataDateTranslationMapping::None;
        EntryId source_entry = kInvalidEntryId;
        std::array<PlannedField, 3U> fields {};
        uint8_t field_count = 0U;
        bool existing_any   = false;
        bool exact_match    = false;
        bool apply          = false;
    };

    struct SourceProperty final {
        bool found       = false;
        bool deleted     = false;
        EntryId entry_id = kInvalidEntryId;
        std::string_view text;
    };

    static void append_two_digits(uint32_t value, char* out) noexcept
    {
        out[0] = static_cast<char>('0' + ((value / 10U) % 10U));
        out[1] = static_cast<char>('0' + (value % 10U));
    }

    static void append_four_digits(uint32_t value, char* out) noexcept
    {
        out[0] = static_cast<char>('0' + ((value / 1000U) % 10U));
        out[1] = static_cast<char>('0' + ((value / 100U) % 10U));
        out[2] = static_cast<char>('0' + ((value / 10U) % 10U));
        out[3] = static_cast<char>('0' + (value % 10U));
    }

    static void set_exif_datetime_value(const ParsedXmpDateTime& parsed,
                                        PlannedField* field) noexcept
    {
        if (!field || !parsed.has_time) {
            return;
        }
        append_four_digits(parsed.year, field->value.data());
        field->value[4] = ':';
        append_two_digits(parsed.month, field->value.data() + 5U);
        field->value[7] = ':';
        append_two_digits(parsed.day, field->value.data() + 8U);
        field->value[10] = ' ';
        append_two_digits(parsed.hour, field->value.data() + 11U);
        field->value[13] = ':';
        append_two_digits(parsed.minute, field->value.data() + 14U);
        field->value[16] = ':';
        append_two_digits(parsed.second, field->value.data() + 17U);
        field->value_size = 19U;
        field->present    = true;
    }

    static void set_exif_offset_value(const ParsedXmpDateTime& parsed,
                                      PlannedField* field) noexcept
    {
        if (!field || !parsed.has_utc_offset) {
            return;
        }
        int32_t offset  = parsed.utc_offset_min;
        field->value[0] = parsed.utc_offset_negative ? '-' : '+';
        if (offset < 0) {
            offset = -offset;
        }
        append_two_digits(static_cast<uint32_t>(offset / 60),
                          field->value.data() + 1U);
        field->value[3] = ':';
        append_two_digits(static_cast<uint32_t>(offset % 60),
                          field->value.data() + 4U);
        field->value_size = 6U;
        field->present    = true;
    }

    static void set_exif_subsecond_value(const ParsedXmpDateTime& parsed,
                                         PlannedField* field) noexcept
    {
        if (!field || !parsed.has_subsecond) {
            return;
        }
        for (uint8_t i = 0U; i < parsed.subsecond_size; ++i) {
            field->value[i] = parsed.subsecond[i];
        }
        field->value_size = parsed.subsecond_size;
        field->present    = true;
    }

    static void set_iptc_date_value(const ParsedXmpDateTime& parsed,
                                    PlannedField* field) noexcept
    {
        if (!field) {
            return;
        }
        append_four_digits(parsed.year, field->value.data());
        append_two_digits(parsed.month, field->value.data() + 4U);
        append_two_digits(parsed.day, field->value.data() + 6U);
        field->value_size = 8U;
        field->present    = true;
    }

    static void set_iptc_time_value(const ParsedXmpDateTime& parsed,
                                    PlannedField* field) noexcept
    {
        if (!field || !parsed.has_time) {
            return;
        }
        append_two_digits(parsed.hour, field->value.data());
        append_two_digits(parsed.minute, field->value.data() + 2U);
        append_two_digits(parsed.second, field->value.data() + 4U);
        field->value_size = 6U;
        if (parsed.has_utc_offset) {
            int32_t offset  = parsed.utc_offset_min;
            field->value[6] = parsed.utc_offset_negative ? '-' : '+';
            if (offset < 0) {
                offset = -offset;
            }
            append_two_digits(static_cast<uint32_t>(offset / 60),
                              field->value.data() + 7U);
            append_two_digits(static_cast<uint32_t>(offset % 60),
                              field->value.data() + 9U);
            field->value_size = 11U;
        }
        field->present = true;
    }

    static bool xmp_key_matches(const MetaStore& store, const Entry& entry,
                                std::string_view schema_ns,
                                std::string_view property_path) noexcept
    {
        return entry.key.kind == MetaKeyKind::XmpProperty
               && arena_text(store.arena(),
                             entry.key.data.xmp_property.schema_ns)
                      == schema_ns
               && arena_text(store.arena(),
                             entry.key.data.xmp_property.property_path)
                      == property_path;
    }

    static MetadataDateTranslationStatus
    find_source_property(const MetaStore& store, std::string_view schema_ns,
                         std::string_view property_path,
                         MetadataDateTranslationSourceMode source_mode,
                         SourceProperty* out) noexcept
    {
        if (!out) {
            return MetadataDateTranslationStatus::InternalError;
        }
        *out                                 = SourceProperty {};
        const std::span<const Entry> entries = store.entries();
        for (EntryId id = 0U; id < entries.size(); ++id) {
            const Entry& entry = entries[id];
            if (!xmp_key_matches(store, entry, schema_ns, property_path)) {
                continue;
            }
            const bool dirty   = any(entry.flags, EntryFlags::Dirty);
            const bool deleted = any(entry.flags, EntryFlags::Deleted);
            if ((source_mode == MetadataDateTranslationSourceMode::DirtyOnly
                 && !dirty)
                || (deleted && !dirty)) {
                continue;
            }
            if (out->found) {
                return MetadataDateTranslationStatus::AmbiguousSource;
            }
            out->found    = true;
            out->deleted  = deleted;
            out->entry_id = id;
            if (deleted) {
                continue;
            }
            if (entry.value.kind != MetaValueKind::Text) {
                return MetadataDateTranslationStatus::InvalidSourceValue;
            }
            out->text = arena_text(store.arena(), entry.value.data.span);
            if (out->text.empty()) {
                return MetadataDateTranslationStatus::InvalidSourceValue;
            }
        }
        return MetadataDateTranslationStatus::Ok;
    }

    static PlannedGroup make_exif_group(MetadataDateTranslationMapping mapping,
                                        EntryId source_entry,
                                        const ParsedXmpDateTime& parsed,
                                        bool deleted, bool original) noexcept
    {
        PlannedGroup group;
        group.mapping         = mapping;
        group.source_entry    = source_entry;
        group.field_count     = 3U;
        group.fields[0].field = original
                                    ? NativeDateField::ExifDateTimeOriginal
                                    : NativeDateField::ExifDateTimeDigitized;
        group.fields[1].field = original
                                    ? NativeDateField::ExifOffsetTimeOriginal
                                    : NativeDateField::ExifOffsetTimeDigitized;
        group.fields[2].field = original
                                    ? NativeDateField::ExifSubSecTimeOriginal
                                    : NativeDateField::ExifSubSecTimeDigitized;
        if (!deleted) {
            set_exif_datetime_value(parsed, &group.fields[0]);
            set_exif_offset_value(parsed, &group.fields[1]);
            set_exif_subsecond_value(parsed, &group.fields[2]);
        }
        return group;
    }

    static PlannedGroup make_iptc_group(MetadataDateTranslationMapping mapping,
                                        EntryId source_entry,
                                        const ParsedXmpDateTime& parsed,
                                        bool deleted, bool digital) noexcept
    {
        PlannedGroup group;
        group.mapping         = mapping;
        group.source_entry    = source_entry;
        group.field_count     = 2U;
        group.fields[0].field = digital
                                    ? NativeDateField::IptcDigitalCreationDate
                                    : NativeDateField::IptcDateCreated;
        group.fields[1].field = digital
                                    ? NativeDateField::IptcDigitalCreationTime
                                    : NativeDateField::IptcTimeCreated;
        if (!deleted) {
            set_iptc_date_value(parsed, &group.fields[0]);
            set_iptc_time_value(parsed, &group.fields[1]);
        }
        return group;
    }

    static bool native_field_matches(const MetaStore& store, const Entry& entry,
                                     NativeDateField field) noexcept
    {
        if (field == NativeDateField::IptcDateCreated
            || field == NativeDateField::IptcTimeCreated
            || field == NativeDateField::IptcDigitalCreationDate
            || field == NativeDateField::IptcDigitalCreationTime) {
            if (entry.key.kind != MetaKeyKind::IptcDataset
                || entry.key.data.iptc_dataset.record != 2U) {
                return false;
            }
            uint16_t dataset = 55U;
            switch (field) {
            case NativeDateField::IptcDateCreated: dataset = 55U; break;
            case NativeDateField::IptcTimeCreated: dataset = 60U; break;
            case NativeDateField::IptcDigitalCreationDate: dataset = 62U; break;
            case NativeDateField::IptcDigitalCreationTime: dataset = 63U; break;
            default: break;
            }
            return entry.key.data.iptc_dataset.dataset == dataset;
        }

        if (entry.key.kind != MetaKeyKind::ExifTag
            || arena_text(store.arena(), entry.key.data.exif_tag.ifd)
                   != "exififd") {
            return false;
        }
        uint16_t tag = 0U;
        switch (field) {
        case NativeDateField::ExifDateTimeOriginal: tag = 0x9003U; break;
        case NativeDateField::ExifDateTimeDigitized: tag = 0x9004U; break;
        case NativeDateField::ExifOffsetTimeOriginal: tag = 0x9011U; break;
        case NativeDateField::ExifOffsetTimeDigitized: tag = 0x9012U; break;
        case NativeDateField::ExifSubSecTimeOriginal: tag = 0x9291U; break;
        case NativeDateField::ExifSubSecTimeDigitized: tag = 0x9292U; break;
        default: return false;
        }
        return entry.key.data.exif_tag.tag == tag;
    }

    static bool is_exif_timestamp_field(NativeDateField field) noexcept
    {
        switch (field) {
        case NativeDateField::ExifDateTimeOriginal:
        case NativeDateField::ExifDateTimeDigitized:
        case NativeDateField::ExifOffsetTimeOriginal:
        case NativeDateField::ExifOffsetTimeDigitized:
        case NativeDateField::ExifSubSecTimeOriginal:
        case NativeDateField::ExifSubSecTimeDigitized: return true;
        default: return false;
        }
    }

    static bool has_native_delete_intent(const MetaStore& store,
                                         NativeDateField field) noexcept
    {
        for (const Entry& entry : store.entries()) {
            if (any(entry.flags, EntryFlags::Dirty)
                && any(entry.flags, EntryFlags::Deleted)
                && native_field_matches(store, entry, field)) {
                return true;
            }
        }
        return false;
    }

    static EntryId
    find_native_clean_delete_intent(const MetaStore& store,
                                    NativeDateField field) noexcept
    {
        const std::span<const Entry> entries = store.entries();
        for (EntryId id = 0U; id < entries.size(); ++id) {
            const Entry& entry = entries[id];
            if (any(entry.flags, EntryFlags::Deleted)
                && !any(entry.flags, EntryFlags::Dirty)
                && native_field_matches(store, entry, field)) {
                return id;
            }
        }
        return kInvalidEntryId;
    }

    static bool entry_value_matches(const MetaStore& store, const Entry& entry,
                                    const PlannedField& field) noexcept
    {
        if (entry.value.kind != MetaValueKind::Text
            && entry.value.kind != MetaValueKind::Bytes) {
            return false;
        }
        std::span<const std::byte> bytes = store.arena().span(
            entry.value.data.span);
        while (!bytes.empty() && bytes.back() == std::byte { 0U }) {
            bytes = bytes.first(bytes.size() - 1U);
        }
        if (bytes.size() != field.value_size) {
            return false;
        }
        for (size_t i = 0U; i < bytes.size(); ++i) {
            if (bytes[i]
                != static_cast<std::byte>(
                    static_cast<uint8_t>(field.value[i]))) {
                return false;
            }
        }
        return true;
    }

    static MetaValue copy_exact_native_value(ByteArena& arena,
                                             const MetaStore& source,
                                             const Entry& entry) noexcept
    {
        MetaValue value = entry.value;
        value.data.span = arena.append(
            source.arena().span(entry.value.data.span));
        return value;
    }

    static void analyze_group(const MetaStore& store,
                              PlannedGroup* group) noexcept
    {
        if (!group) {
            return;
        }
        group->existing_any                  = false;
        group->exact_match                   = true;
        const std::span<const Entry> entries = store.entries();
        for (uint8_t f = 0U; f < group->field_count; ++f) {
            const PlannedField& field = group->fields[f];
            uint32_t active_count     = 0U;
            bool exact_value          = false;
            for (const Entry& entry : entries) {
                if (any(entry.flags, EntryFlags::Deleted)
                    || !native_field_matches(store, entry, field.field)) {
                    continue;
                }
                ++active_count;
                if (active_count == 1U) {
                    exact_value = entry_value_matches(store, entry, field);
                }
            }
            group->existing_any = group->existing_any || active_count > 0U;
            if (field.present) {
                group->exact_match = group->exact_match && active_count == 1U
                                     && exact_value;
            } else {
                group->exact_match = group->exact_match && active_count == 0U;
            }
        }
    }

    static uint32_t missing_group_additions(const MetaStore& store,
                                            const PlannedGroup& group) noexcept
    {
        uint32_t count                       = 0U;
        const std::span<const Entry> entries = store.entries();
        for (uint8_t f = 0U; f < group.field_count; ++f) {
            const PlannedField& field = group.fields[f];
            bool found                = false;
            for (const Entry& entry : entries) {
                if (!any(entry.flags, EntryFlags::Deleted)
                    && native_field_matches(store, entry, field.field)) {
                    found = true;
                    break;
                }
            }
            if (field.present && !found) {
                ++count;
            } else if (!field.present && !found
                       && is_exif_timestamp_field(field.field)
                       && !has_native_delete_intent(store, field.field)
                       && find_native_clean_delete_intent(store, field.field)
                              == kInvalidEntryId) {
                ++count;
            }
        }
        return count;
    }

    static uint32_t required_group_operations(const MetaStore& store,
                                              const PlannedGroup& group) noexcept
    {
        uint32_t count                       = 0U;
        const std::span<const Entry> entries = store.entries();
        for (uint8_t f = 0U; f < group.field_count; ++f) {
            const PlannedField& field = group.fields[f];
            uint32_t active_count     = 0U;
            bool first_matches        = false;
            bool first_dirty          = false;
            for (const Entry& entry : entries) {
                if (any(entry.flags, EntryFlags::Deleted)
                    || !native_field_matches(store, entry, field.field)) {
                    continue;
                }
                ++active_count;
                if (active_count == 1U) {
                    first_matches = entry_value_matches(store, entry, field);
                    first_dirty   = any(entry.flags, EntryFlags::Dirty);
                }
            }
            if (!field.present) {
                count += active_count;
                if (active_count == 0U && is_exif_timestamp_field(field.field)
                    && !has_native_delete_intent(store, field.field)) {
                    ++count;
                }
            } else if (active_count == 0U) {
                ++count;
            } else {
                count += active_count - 1U;
                if (!first_matches) {
                    ++count;
                } else if (is_exif_timestamp_field(field.field)
                           && !first_dirty) {
                    ++count;
                }
            }
        }
        return count;
    }

    static MetaKey make_native_key(ByteArena& arena,
                                   NativeDateField field) noexcept
    {
        switch (field) {
        case NativeDateField::ExifDateTimeOriginal:
            return make_exif_tag_key(arena, "exififd", 0x9003U);
        case NativeDateField::ExifDateTimeDigitized:
            return make_exif_tag_key(arena, "exififd", 0x9004U);
        case NativeDateField::ExifOffsetTimeOriginal:
            return make_exif_tag_key(arena, "exififd", 0x9011U);
        case NativeDateField::ExifOffsetTimeDigitized:
            return make_exif_tag_key(arena, "exififd", 0x9012U);
        case NativeDateField::ExifSubSecTimeOriginal:
            return make_exif_tag_key(arena, "exififd", 0x9291U);
        case NativeDateField::ExifSubSecTimeDigitized:
            return make_exif_tag_key(arena, "exififd", 0x9292U);
        case NativeDateField::IptcDateCreated:
            return make_iptc_dataset_key(2U, 55U);
        case NativeDateField::IptcTimeCreated:
            return make_iptc_dataset_key(2U, 60U);
        case NativeDateField::IptcDigitalCreationDate:
            return make_iptc_dataset_key(2U, 62U);
        case NativeDateField::IptcDigitalCreationTime:
            return make_iptc_dataset_key(2U, 63U);
        }
        return make_iptc_dataset_key(0U, 0U);
    }

    static MetaValue make_native_value(ByteArena& arena,
                                       const PlannedField& field) noexcept
    {
        const std::string_view text(field.value.data(), field.value_size);
        if (field.field == NativeDateField::IptcDateCreated
            || field.field == NativeDateField::IptcTimeCreated
            || field.field == NativeDateField::IptcDigitalCreationDate
            || field.field == NativeDateField::IptcDigitalCreationTime) {
            return make_bytes(arena, std::span<const std::byte>(
                                         reinterpret_cast<const std::byte*>(
                                             text.data()),
                                         text.size()));
        }
        return make_text(arena, text, TextEncoding::Ascii);
    }

    static bool append_native_entry(MetaEdit* edit, const MetaStore& source,
                                    const PlannedGroup& group,
                                    const PlannedField& field,
                                    uint32_t order_delta) noexcept
    {
        if (!edit || group.source_entry >= source.entries().size()) {
            return false;
        }
        Entry entry;
        entry.key    = make_native_key(edit->arena(), field.field);
        entry.value  = make_native_value(edit->arena(), field);
        entry.origin = source.entry(group.source_entry).origin;
        if (entry.origin.wire_type_name.size > 0U) {
            entry.origin.wire_type_name = edit->arena().append(
                source.arena().span(entry.origin.wire_type_name));
        }
        if (entry.origin.order_in_block
            <= std::numeric_limits<uint32_t>::max() - order_delta) {
            entry.origin.order_in_block += order_delta;
        } else {
            entry.origin.order_in_block = std::numeric_limits<uint32_t>::max();
        }
        entry.flags = EntryFlags::Dirty;
        if (edit->arena().limit_exceeded()) {
            return false;
        }
        edit->add_entry(entry);
        return true;
    }

    static bool append_native_delete_intent(MetaEdit* edit,
                                            const MetaStore& source,
                                            const PlannedGroup& group,
                                            const PlannedField& field,
                                            uint32_t order_delta) noexcept
    {
        if (!edit || group.source_entry >= source.entries().size()) {
            return false;
        }
        Entry entry;
        entry.key    = make_native_key(edit->arena(), field.field);
        entry.value  = make_native_value(edit->arena(), field);
        entry.origin = source.entry(group.source_entry).origin;
        if (entry.origin.wire_type_name.size > 0U) {
            entry.origin.wire_type_name = edit->arena().append(
                source.arena().span(entry.origin.wire_type_name));
        }
        if (entry.origin.order_in_block
            <= std::numeric_limits<uint32_t>::max() - order_delta) {
            entry.origin.order_in_block += order_delta;
        } else {
            entry.origin.order_in_block = std::numeric_limits<uint32_t>::max();
        }
        entry.flags = EntryFlags::Dirty | EntryFlags::Deleted;
        if (edit->arena().limit_exceeded()) {
            return false;
        }
        edit->add_entry(entry);
        return true;
    }

    static void apply_group(const MetaStore& source, const PlannedGroup& group,
                            MetaEdit* edit,
                            MetadataDateTranslationResult* result)
    {
        if (!edit || !result || !group.apply) {
            return;
        }
        const std::span<const Entry> entries = source.entries();
        for (uint8_t f = 0U; f < group.field_count; ++f) {
            const PlannedField& field = group.fields[f];
            EntryId first_active      = kInvalidEntryId;
            bool had_active           = false;
            for (EntryId id = 0U; id < entries.size(); ++id) {
                const Entry& entry = entries[id];
                if (any(entry.flags, EntryFlags::Deleted)
                    || !native_field_matches(source, entry, field.field)) {
                    continue;
                }
                had_active = true;
                if (!field.present || first_active != kInvalidEntryId) {
                    edit->tombstone(id);
                    ++result->entries_removed;
                    continue;
                }
                first_active = id;
                if (!entry_value_matches(source, entry, field)) {
                    const MetaValue value = make_native_value(edit->arena(),
                                                              field);
                    edit->set_value(id, value);
                    ++result->entries_updated;
                } else if (is_exif_timestamp_field(field.field)
                           && !any(entry.flags, EntryFlags::Dirty)) {
                    edit->set_value(id, copy_exact_native_value(edit->arena(),
                                                                source, entry));
                    ++result->entries_updated;
                }
            }
            if (!field.present && !had_active
                && is_exif_timestamp_field(field.field)
                && !has_native_delete_intent(source, field.field)) {
                const EntryId clean_delete
                    = find_native_clean_delete_intent(source, field.field);
                if (clean_delete != kInvalidEntryId) {
                    edit->tombstone(clean_delete);
                    ++result->entries_updated;
                } else if (append_native_delete_intent(edit, source, group,
                                                       field,
                                                       static_cast<uint32_t>(f)
                                                           + 1U)) {
                    ++result->entries_added;
                }
            }
            if (field.present && first_active == kInvalidEntryId) {
                if (append_native_entry(edit, source, group, field,
                                        static_cast<uint32_t>(f) + 1U)) {
                    ++result->entries_added;
                }
            }
        }
        ++result->groups_translated;
    }

    struct CreationTimestampCandidate final {
        bool present  = false;
        bool deleted  = false;
        EntryId entry = kInvalidEntryId;
        ParsedXmpDateTime value;
        std::string_view xmp_text;
    };

    struct CreationTimestampXmpState final {
        CreationTimestampCandidate candidate;
        EntryId active_entry       = kInvalidEntryId;
        bool has_dirty_delete      = false;
        EntryId dirty_delete_entry = kInvalidEntryId;
    };

    struct CreationTimestampNativeState final {
        CreationTimestampCandidate candidate;
        EntryId anchor_entry                   = kInvalidEntryId;
        EntryId primary_entry                  = kInvalidEntryId;
        std::array<EntryId, 3U> active_entries = {
            kInvalidEntryId,
            kInvalidEntryId,
            kInvalidEntryId,
        };
    };

    struct CreationTimestampFormatted final {
        std::array<char, 40U> text {};
        uint8_t size = 0U;
    };

    static MetadataReconcileResult creation_reconcile_failure(
        MetadataReconcileStatus status,
        MetadataReconcileFamily family = MetadataReconcileFamily::None,
        MetadataReconcileStage stage   = MetadataReconcileStage::None,
        EntryId entry                  = kInvalidEntryId) noexcept
    {
        MetadataReconcileResult result;
        result.status        = status;
        result.failed_field  = family == MetadataReconcileFamily::None
                                   ? MetadataReconcileField::None
                                   : MetadataReconcileField::CreationTimestamp;
        result.failed_family = family;
        result.failed_stage  = stage;
        result.failed_entry  = entry;
        return result;
    }

    static bool creation_timestamp_options_valid(
        const MetadataCreationTimestampReconcileOptions& options) noexcept
    {
        if (options.max_source_entries == 0U
            || options.max_source_entries > kMetadataReconcileMaxSourceEntries
            || options.max_source_arena_bytes == 0U
            || options.max_source_arena_bytes
                   > kMetadataReconcileMaxSourceArenaBytes
            || options.max_operations == 0U
            || options.max_operations > kMetadataReconcileMaxOperations
            || (options.conflict_policy
                    != MetadataReconcileConflictPolicy::FailOnConflict
                && options.conflict_policy
                       != MetadataReconcileConflictPolicy::PreferSourceOrder)
            || (options.deletion_policy
                    != MetadataReconcileDeletionPolicy::Ignore
                && options.deletion_policy
                       != MetadataReconcileDeletionPolicy::PropagateDirty)) {
            return false;
        }

        bool has_xmp  = false;
        bool has_exif = false;
        bool has_iptc = false;
        for (const MetadataReconcileFamily family : options.family_priority) {
            switch (family) {
            case MetadataReconcileFamily::Xmp:
                if (has_xmp) {
                    return false;
                }
                has_xmp = true;
                break;
            case MetadataReconcileFamily::Exif:
                if (has_exif) {
                    return false;
                }
                has_exif = true;
                break;
            case MetadataReconcileFamily::Iptc:
                if (has_iptc) {
                    return false;
                }
                has_iptc = true;
                break;
            case MetadataReconcileFamily::None: return false;
            }
        }
        return has_xmp && has_exif && has_iptc;
    }

    static MetadataReconcileStatus
    creation_read_ascii_value(const MetaStore& source, const Entry& entry,
                              bool strip_nul, std::string_view* out) noexcept
    {
        if (!out) {
            return MetadataReconcileStatus::InternalError;
        }
        *out = {};
        if (entry.value.kind != MetaValueKind::Text
            && entry.value.kind != MetaValueKind::Bytes) {
            return MetadataReconcileStatus::UnsupportedSourceShape;
        }
        if (entry.value.kind == MetaValueKind::Text
            && entry.value.text_encoding != TextEncoding::Unknown
            && entry.value.text_encoding != TextEncoding::Ascii
            && entry.value.text_encoding != TextEncoding::Utf8) {
            return MetadataReconcileStatus::UnsupportedSourceShape;
        }
        const std::span<const std::byte> bytes = source.arena().span(
            entry.value.data.span);
        if (entry.value.count != bytes.size()) {
            return MetadataReconcileStatus::UnsupportedSourceShape;
        }
        size_t size = bytes.size();
        if (strip_nul) {
            while (size > 0U && bytes[size - 1U] == std::byte { 0U }) {
                --size;
            }
        }
        for (size_t i = 0U; i < size; ++i) {
            const uint8_t value = static_cast<uint8_t>(bytes[i]);
            if (value < 0x20U || value > 0x7eU) {
                return MetadataReconcileStatus::UnsupportedSourceShape;
            }
        }
        *out = std::string_view(reinterpret_cast<const char*>(bytes.data()),
                                size);
        return MetadataReconcileStatus::Ok;
    }

    static MetadataReconcileStatus
    creation_parse_xmp_entry(const MetaStore& source, const Entry& entry,
                             ParsedXmpDateTime* value,
                             std::string_view* text) noexcept
    {
        if (!value || !text) {
            return MetadataReconcileStatus::InternalError;
        }
        if (entry.value.kind != MetaValueKind::Text) {
            return MetadataReconcileStatus::UnsupportedSourceShape;
        }
        if (entry.value.text_encoding != TextEncoding::Unknown
            && entry.value.text_encoding != TextEncoding::Ascii
            && entry.value.text_encoding != TextEncoding::Utf8) {
            return MetadataReconcileStatus::UnsupportedSourceShape;
        }
        const std::span<const std::byte> bytes = source.arena().span(
            entry.value.data.span);
        if (entry.value.count != bytes.size()) {
            return MetadataReconcileStatus::UnsupportedSourceShape;
        }
        *text = std::string_view(reinterpret_cast<const char*>(bytes.data()),
                                 bytes.size());
        if (text->empty() || !parse_xmp_datetime(*text, value, true)) {
            return MetadataReconcileStatus::InvalidSourceValue;
        }
        return MetadataReconcileStatus::Ok;
    }

    static bool creation_parse_exif_offset(std::string_view text,
                                           ParsedXmpDateTime* value) noexcept
    {
        if (!value || text.size() != 6U || (text[0] != '+' && text[0] != '-')
            || text[3] != ':' || !ascii_digit(text[1]) || !ascii_digit(text[2])
            || !ascii_digit(text[4]) || !ascii_digit(text[5])) {
            return false;
        }
        const uint32_t hours   = decimal_digits(text, 1U, 2U);
        const uint32_t minutes = decimal_digits(text, 4U, 2U);
        if (hours > 23U || minutes > 59U) {
            return false;
        }
        int32_t offset = static_cast<int32_t>(hours * 60U + minutes);
        value->utc_offset_negative = text[0] == '-';
        if (value->utc_offset_negative) {
            offset = -offset;
        }
        value->has_utc_offset = true;
        value->utc_offset_min = static_cast<int16_t>(offset);
        return true;
    }

    static MetadataReconcileStatus
    creation_parse_exif_group(const MetaStore& source,
                              const std::array<EntryId, 3U>& active_entries,
                              ParsedXmpDateTime* value) noexcept
    {
        if (!value || active_entries[0] == kInvalidEntryId) {
            return MetadataReconcileStatus::InternalError;
        }
        std::string_view text;
        MetadataReconcileStatus status
            = creation_read_ascii_value(source, source.entry(active_entries[0]),
                                        true, &text);
        if (status != MetadataReconcileStatus::Ok) {
            return status;
        }
        if (text.size() != 19U || text[4] != ':' || text[7] != ':'
            || text[10] != ' ' || text[13] != ':' || text[16] != ':') {
            return MetadataReconcileStatus::InvalidSourceValue;
        }
        std::array<char, 19U> xmp_text {};
        for (size_t i = 0U; i < text.size(); ++i) {
            xmp_text[i] = text[i];
        }
        xmp_text[4]  = '-';
        xmp_text[7]  = '-';
        xmp_text[10] = 'T';
        if (!parse_xmp_datetime(std::string_view(xmp_text.data(),
                                                 xmp_text.size()),
                                value, false)) {
            return MetadataReconcileStatus::InvalidSourceValue;
        }

        if (active_entries[1] != kInvalidEntryId) {
            status = creation_read_ascii_value(source,
                                               source.entry(active_entries[1]),
                                               true, &text);
            if (status != MetadataReconcileStatus::Ok) {
                return status;
            }
            if (!creation_parse_exif_offset(text, value)) {
                return MetadataReconcileStatus::InvalidSourceValue;
            }
        }
        if (active_entries[2] != kInvalidEntryId) {
            status = creation_read_ascii_value(source,
                                               source.entry(active_entries[2]),
                                               true, &text);
            if (status != MetadataReconcileStatus::Ok) {
                return status;
            }
            if (text.empty() || text.size() > value->subsecond.size()) {
                return MetadataReconcileStatus::InvalidSourceValue;
            }
            for (const char digit : text) {
                if (!ascii_digit(digit)) {
                    return MetadataReconcileStatus::InvalidSourceValue;
                }
            }
            value->has_subsecond  = true;
            value->subsecond_size = static_cast<uint8_t>(text.size());
            for (size_t i = 0U; i < text.size(); ++i) {
                value->subsecond[i] = text[i];
            }
        }
        return MetadataReconcileStatus::Ok;
    }

    static MetadataReconcileStatus
    creation_parse_iptc_group(const MetaStore& source,
                              const std::array<EntryId, 3U>& active_entries,
                              ParsedXmpDateTime* value) noexcept
    {
        if (!value || active_entries[0] == kInvalidEntryId) {
            return MetadataReconcileStatus::InternalError;
        }
        std::string_view date;
        MetadataReconcileStatus status
            = creation_read_ascii_value(source, source.entry(active_entries[0]),
                                        false, &date);
        if (status != MetadataReconcileStatus::Ok) {
            return status;
        }
        if (date.size() != 8U) {
            return MetadataReconcileStatus::InvalidSourceValue;
        }
        for (const char digit : date) {
            if (!ascii_digit(digit)) {
                return MetadataReconcileStatus::InvalidSourceValue;
            }
        }
        const uint32_t year  = decimal_digits(date, 0U, 4U);
        const uint32_t month = decimal_digits(date, 4U, 2U);
        const uint32_t day   = decimal_digits(date, 6U, 2U);
        std::array<char, 10U> xmp_date {};
        append_four_digits(year, xmp_date.data());
        size_t xmp_date_size = 4U;
        if (month == 0U && day == 0U) {
            xmp_date_size = 4U;
        } else if (month > 0U && month <= 12U && day == 0U) {
            xmp_date[4] = '-';
            append_two_digits(month, xmp_date.data() + 5U);
            xmp_date_size = 7U;
        } else if (month > 0U && month <= 12U && day > 0U) {
            xmp_date[4] = '-';
            append_two_digits(month, xmp_date.data() + 5U);
            xmp_date[7] = '-';
            append_two_digits(day, xmp_date.data() + 8U);
            xmp_date_size = 10U;
        } else {
            return MetadataReconcileStatus::InvalidSourceValue;
        }
        if (!parse_xmp_datetime(std::string_view(xmp_date.data(), xmp_date_size),
                                value, true)) {
            return MetadataReconcileStatus::InvalidSourceValue;
        }
        if (active_entries[1] == kInvalidEntryId) {
            return MetadataReconcileStatus::Ok;
        }
        if (!value->day) {
            return MetadataReconcileStatus::UnsupportedSourceShape;
        }
        std::string_view time;
        status = creation_read_ascii_value(source,
                                           source.entry(active_entries[1]),
                                           false, &time);
        if (status != MetadataReconcileStatus::Ok) {
            return status;
        }
        if ((time.size() != 6U && time.size() != 11U)) {
            return MetadataReconcileStatus::InvalidSourceValue;
        }
        for (size_t i = 0U; i < 6U; ++i) {
            if (!ascii_digit(time[i])) {
                return MetadataReconcileStatus::InvalidSourceValue;
            }
        }
        std::array<char, 26U> xmp_datetime {};
        for (size_t i = 0U; i < xmp_date_size; ++i) {
            xmp_datetime[i] = xmp_date[i];
        }
        size_t datetime_size          = xmp_date_size;
        xmp_datetime[datetime_size++] = 'T';
        xmp_datetime[datetime_size++] = time[0];
        xmp_datetime[datetime_size++] = time[1];
        xmp_datetime[datetime_size++] = ':';
        xmp_datetime[datetime_size++] = time[2];
        xmp_datetime[datetime_size++] = time[3];
        xmp_datetime[datetime_size++] = ':';
        xmp_datetime[datetime_size++] = time[4];
        xmp_datetime[datetime_size++] = time[5];
        if (time.size() == 11U) {
            if ((time[6] != '+' && time[6] != '-') || !ascii_digit(time[7])
                || !ascii_digit(time[8]) || !ascii_digit(time[9])
                || !ascii_digit(time[10])) {
                return MetadataReconcileStatus::InvalidSourceValue;
            }
            xmp_datetime[datetime_size++] = time[6];
            xmp_datetime[datetime_size++] = time[7];
            xmp_datetime[datetime_size++] = time[8];
            xmp_datetime[datetime_size++] = ':';
            xmp_datetime[datetime_size++] = time[9];
            xmp_datetime[datetime_size++] = time[10];
        }
        if (!parse_xmp_datetime(std::string_view(xmp_datetime.data(),
                                                 datetime_size),
                                value, true)) {
            return MetadataReconcileStatus::InvalidSourceValue;
        }
        return MetadataReconcileStatus::Ok;
    }

    static bool creation_timestamp_equal(const ParsedXmpDateTime& left,
                                         const ParsedXmpDateTime& right) noexcept
    {
        if (left.year != right.year || left.month != right.month
            || left.day != right.day || left.has_time != right.has_time
            || left.has_subsecond != right.has_subsecond
            || left.has_utc_offset != right.has_utc_offset) {
            return false;
        }
        if (left.has_time
            && (left.hour != right.hour || left.minute != right.minute
                || left.second != right.second)) {
            return false;
        }
        if (left.has_subsecond) {
            if (left.subsecond_size != right.subsecond_size) {
                return false;
            }
            for (uint8_t i = 0U; i < left.subsecond_size; ++i) {
                if (left.subsecond[i] != right.subsecond[i]) {
                    return false;
                }
            }
        }
        return !left.has_utc_offset
               || (left.utc_offset_min == right.utc_offset_min
                   && left.utc_offset_negative == right.utc_offset_negative);
    }

    static bool creation_format_xmp(const ParsedXmpDateTime& value,
                                    CreationTimestampFormatted* out) noexcept
    {
        if (!out || (value.has_time && value.day == 0U)) {
            return false;
        }
        *out            = CreationTimestampFormatted {};
        size_t position = 0U;
        append_four_digits(value.year, out->text.data() + position);
        position += 4U;
        if (value.month != 0U) {
            out->text[position++] = '-';
            append_two_digits(value.month, out->text.data() + position);
            position += 2U;
        }
        if (value.day != 0U) {
            out->text[position++] = '-';
            append_two_digits(value.day, out->text.data() + position);
            position += 2U;
        }
        if (value.has_time) {
            out->text[position++] = 'T';
            append_two_digits(value.hour, out->text.data() + position);
            position += 2U;
            out->text[position++] = ':';
            append_two_digits(value.minute, out->text.data() + position);
            position += 2U;
            out->text[position++] = ':';
            append_two_digits(value.second, out->text.data() + position);
            position += 2U;
        }
        if (value.has_subsecond) {
            out->text[position++] = '.';
            for (uint8_t i = 0U; i < value.subsecond_size; ++i) {
                out->text[position++] = value.subsecond[i];
            }
        }
        if (value.has_utc_offset) {
            if (value.utc_offset_min == 0 && !value.utc_offset_negative) {
                out->text[position++] = 'Z';
            } else {
                out->text[position++] = value.utc_offset_negative ? '-' : '+';
                int32_t offset        = value.utc_offset_min;
                if (offset < 0) {
                    offset = -offset;
                }
                append_two_digits(static_cast<uint32_t>(offset / 60),
                                  out->text.data() + position);
                position += 2U;
                out->text[position++] = ':';
                append_two_digits(static_cast<uint32_t>(offset % 60),
                                  out->text.data() + position);
                position += 2U;
            }
        }
        if (position > out->text.size()) {
            return false;
        }
        out->size = static_cast<uint8_t>(position);
        return true;
    }

    static MetadataReconcileStatus
    creation_collect_xmp(const MetaStore& source,
                         MetadataReconcileDeletionPolicy deletion_policy,
                         CreationTimestampXmpState* out,
                         MetadataReconcileResult* error) noexcept
    {
        if (!out || !error) {
            return MetadataReconcileStatus::InternalError;
        }
        *out                        = CreationTimestampXmpState {};
        *error                      = MetadataReconcileResult {};
        uint32_t active_count       = 0U;
        uint32_t dirty_delete_count = 0U;
        for (EntryId id = 0U; id < source.entries().size(); ++id) {
            const Entry& entry = source.entry(id);
            if (!xmp_key_matches(source, entry, kXmpNsXmp, "CreateDate")) {
                continue;
            }
            if (any(entry.flags, EntryFlags::Deleted)) {
                if (any(entry.flags, EntryFlags::Dirty)) {
                    out->has_dirty_delete   = true;
                    out->dirty_delete_entry = id;
                    if (deletion_policy
                        == MetadataReconcileDeletionPolicy::PropagateDirty) {
                        ++dirty_delete_count;
                    }
                }
                continue;
            }
            ++active_count;
            if (active_count == 1U) {
                out->active_entry = id;
            }
        }
        if (active_count > 1U) {
            *error = creation_reconcile_failure(
                MetadataReconcileStatus::AmbiguousSource,
                MetadataReconcileFamily::Xmp,
                MetadataReconcileStage::ResolveAuthority,
                active_count > 1U ? out->active_entry
                                  : out->dirty_delete_entry);
            return error->status;
        }
        if (active_count == 1U) {
            ParsedXmpDateTime parsed;
            std::string_view text;
            const MetadataReconcileStatus status = creation_parse_xmp_entry(
                source, source.entry(out->active_entry), &parsed, &text);
            if (status != MetadataReconcileStatus::Ok) {
                *error = creation_reconcile_failure(
                    status, MetadataReconcileFamily::Xmp,
                    MetadataReconcileStage::ResolveAuthority,
                    out->active_entry);
                return status;
            }
            out->candidate.present  = true;
            out->candidate.entry    = out->active_entry;
            out->candidate.value    = parsed;
            out->candidate.xmp_text = text;
        } else if (deletion_policy
                       == MetadataReconcileDeletionPolicy::PropagateDirty
                   && dirty_delete_count > 0U) {
            out->candidate.present = true;
            out->candidate.deleted = true;
            out->candidate.entry   = out->dirty_delete_entry;
        }
        return MetadataReconcileStatus::Ok;
    }

    static MetadataReconcileStatus
    creation_collect_native(const MetaStore& source,
                            MetadataReconcileFamily family,
                            const NativeDateField* fields, uint8_t field_count,
                            MetadataReconcileDeletionPolicy deletion_policy,
                            CreationTimestampNativeState* out,
                            MetadataReconcileResult* error) noexcept
    {
        if (!fields || field_count == 0U || field_count > 3U || !out
            || !error) {
            return MetadataReconcileStatus::InternalError;
        }
        *out   = CreationTimestampNativeState {};
        *error = MetadataReconcileResult {};
        std::array<uint32_t, 3U> active_counts {};
        uint32_t primary_delete_count = 0U;
        EntryId primary_delete_entry  = kInvalidEntryId;
        for (EntryId id = 0U; id < source.entries().size(); ++id) {
            const Entry& entry = source.entry(id);
            for (uint8_t f = 0U; f < field_count; ++f) {
                if (!native_field_matches(source, entry, fields[f])) {
                    continue;
                }
                if (any(entry.flags, EntryFlags::Deleted)) {
                    if (f == 0U && any(entry.flags, EntryFlags::Dirty)) {
                        ++primary_delete_count;
                        primary_delete_entry = id;
                    }
                    continue;
                }
                ++active_counts[f];
                if (active_counts[f] == 1U) {
                    out->active_entries[f] = id;
                }
            }
        }
        if (active_counts[0] > 1U || active_counts[1] > 1U
            || (field_count > 2U && active_counts[2] > 1U)) {
            *error = creation_reconcile_failure(
                MetadataReconcileStatus::AmbiguousSource, family,
                MetadataReconcileStage::ResolveAuthority,
                active_counts[0] > 1U
                    ? out->active_entries[0]
                    : (active_counts[1] > 1U ? out->active_entries[1]
                                             : primary_delete_entry));
            return error->status;
        }

        const bool deleted_candidate
            = active_counts[0] == 0U && primary_delete_count > 0U
              && deletion_policy
                     == MetadataReconcileDeletionPolicy::PropagateDirty;
        EntryId block_anchor = out->active_entries[0];
        if (block_anchor == kInvalidEntryId && deleted_candidate) {
            block_anchor = primary_delete_entry;
        }
        if (block_anchor == kInvalidEntryId) {
            for (uint8_t f = 1U; f < field_count; ++f) {
                if (out->active_entries[f] != kInvalidEntryId) {
                    block_anchor = out->active_entries[f];
                    break;
                }
            }
        }
        if (block_anchor == kInvalidEntryId && active_counts[0] == 0U
            && primary_delete_entry != kInvalidEntryId) {
            block_anchor = primary_delete_entry;
        }
        if (block_anchor != kInvalidEntryId) {
            const BlockId block = source.entry(block_anchor).origin.block;
            for (uint8_t f = 0U; f < field_count; ++f) {
                if (out->active_entries[f] != kInvalidEntryId
                    && source.entry(out->active_entries[f]).origin.block
                           != block) {
                    *error = creation_reconcile_failure(
                        MetadataReconcileStatus::UnsupportedSourceShape, family,
                        MetadataReconcileStage::ResolveAuthority,
                        out->active_entries[f]);
                    return error->status;
                }
            }
        }

        out->anchor_entry  = block_anchor;
        out->primary_entry = active_counts[0] > 0U
                                 ? out->active_entries[0]
                                 : (deleted_candidate ? block_anchor
                                                      : kInvalidEntryId);
        if (out->primary_entry == kInvalidEntryId) {
            return MetadataReconcileStatus::Ok;
        }
        out->candidate.present = true;
        out->candidate.entry   = out->primary_entry;
        out->candidate.deleted = deleted_candidate;
        if (deleted_candidate) {
            return MetadataReconcileStatus::Ok;
        }
        out->anchor_entry = out->primary_entry;
        ParsedXmpDateTime parsed;
        const MetadataReconcileStatus status
            = family == MetadataReconcileFamily::Exif
                  ? creation_parse_exif_group(source, out->active_entries,
                                              &parsed)
                  : creation_parse_iptc_group(source, out->active_entries,
                                              &parsed);
        if (status != MetadataReconcileStatus::Ok) {
            *error = creation_reconcile_failure(
                status, family, MetadataReconcileStage::ResolveAuthority,
                out->primary_entry);
            return status;
        }
        out->candidate.value = parsed;
        return MetadataReconcileStatus::Ok;
    }

    static bool
    creation_candidate_equal(const CreationTimestampCandidate& left,
                             const CreationTimestampCandidate& right) noexcept
    {
        if (left.deleted != right.deleted) {
            return false;
        }
        return left.deleted
               || creation_timestamp_equal(left.value, right.value);
    }

    static uint32_t
    creation_xmp_operations(const CreationTimestampXmpState& state,
                            const CreationTimestampCandidate& desired,
                            bool values_equal) noexcept
    {
        if (desired.deleted) {
            if (state.active_entry != kInvalidEntryId) {
                return 1U;
            }
            return state.has_dirty_delete ? 0U : 1U;
        }
        if (state.active_entry == kInvalidEntryId || !values_equal) {
            return 1U;
        }
        return 0U;
    }

    static bool creation_append_xmp_entry(MetaEdit* edit,
                                          const MetaStore& source,
                                          EntryId origin_entry,
                                          std::string_view text,
                                          bool deleted) noexcept
    {
        if (!edit || origin_entry >= source.entries().size()) {
            return false;
        }
        Entry entry;
        entry.key    = make_xmp_property_key(edit->arena(), kXmpNsXmp,
                                             "CreateDate");
        entry.value  = make_text(edit->arena(), text, TextEncoding::Utf8);
        entry.origin = source.entry(origin_entry).origin;
        if (entry.origin.wire_type_name.size > 0U) {
            entry.origin.wire_type_name = edit->arena().append(
                source.arena().span(entry.origin.wire_type_name));
        }
        entry.flags = EntryFlags::Dirty;
        if (deleted) {
            entry.flags |= EntryFlags::Deleted;
        }
        if (edit->arena().limit_exceeded()) {
            return false;
        }
        edit->add_entry(entry);
        return true;
    }

    static void creation_apply_xmp(const MetaStore& source,
                                   const CreationTimestampXmpState& state,
                                   const CreationTimestampCandidate& desired,
                                   const CreationTimestampFormatted& formatted,
                                   bool values_equal, EntryId origin_entry,
                                   MetaEdit* edit,
                                   MetadataDateTranslationResult* result)
    {
        if (!edit || !result) {
            return;
        }
        if (desired.deleted) {
            if (state.active_entry != kInvalidEntryId) {
                edit->tombstone(state.active_entry);
                ++result->entries_removed;
            } else if (!state.has_dirty_delete
                       && creation_append_xmp_entry(edit, source, origin_entry,
                                                    {}, true)) {
                ++result->entries_added;
            }
            return;
        }
        if (state.active_entry != kInvalidEntryId) {
            if (!values_equal) {
                edit->set_value(state.active_entry,
                                make_text(edit->arena(),
                                          std::string_view(formatted.text.data(),
                                                           formatted.size),
                                          TextEncoding::Utf8));
                ++result->entries_updated;
            }
            return;
        }
        if (creation_append_xmp_entry(edit, source, origin_entry,
                                      std::string_view(formatted.text.data(),
                                                       formatted.size),
                                      false)) {
            ++result->entries_added;
        }
    }

    static uint32_t creation_relevant_key_bytes(const Entry& entry) noexcept
    {
        if (entry.key.kind == MetaKeyKind::XmpProperty) {
            return entry.key.data.xmp_property.schema_ns.size
                   + entry.key.data.xmp_property.property_path.size;
        }
        if (entry.key.kind == MetaKeyKind::ExifTag) {
            return entry.key.data.exif_tag.ifd.size
                   + static_cast<uint32_t>(sizeof(uint16_t));
        }
        if (entry.key.kind == MetaKeyKind::IptcDataset) {
            return static_cast<uint32_t>(sizeof(uint16_t) * 2U);
        }
        return 0U;
    }

    static bool creation_relevant_entry(
        const MetaStore& source, const Entry& entry,
        const MetadataCreationTimestampReconcileOptions& options) noexcept
    {
        if (xmp_key_matches(source, entry, kXmpNsXmp, "CreateDate")) {
            return true;
        }
        if (options.participate_exif
            && (native_field_matches(source, entry,
                                     NativeDateField::ExifDateTimeDigitized)
                || native_field_matches(source, entry,
                                        NativeDateField::ExifOffsetTimeDigitized)
                || native_field_matches(
                    source, entry, NativeDateField::ExifSubSecTimeDigitized))) {
            return true;
        }
        return options.participate_iptc
               && (native_field_matches(source, entry,
                                        NativeDateField::IptcDigitalCreationDate)
                   || native_field_matches(
                       source, entry, NativeDateField::IptcDigitalCreationTime));
    }

    static MetadataReconcileStatus creation_check_input_budget(
        const MetaStore& source,
        const MetadataCreationTimestampReconcileOptions& options,
        uint32_t* source_properties) noexcept
    {
        if (!source_properties) {
            return MetadataReconcileStatus::InternalError;
        }
        *source_properties             = 0U;
        uint64_t total_text_bytes      = 0U;
        uint64_t total_key_value_bytes = 0U;
        for (const Entry& entry : source.entries()) {
            if (!creation_relevant_entry(source, entry, options)) {
                continue;
            }
            const bool deleted = any(entry.flags, EntryFlags::Deleted);
            const bool dirty   = any(entry.flags, EntryFlags::Dirty);
            if (deleted
                && (!dirty
                    || options.deletion_policy
                           != MetadataReconcileDeletionPolicy::PropagateDirty
                    || (native_field_matches(
                            source, entry,
                            NativeDateField::ExifOffsetTimeDigitized)
                        || native_field_matches(
                            source, entry,
                            NativeDateField::ExifSubSecTimeDigitized)
                        || native_field_matches(
                            source, entry,
                            NativeDateField::IptcDigitalCreationTime)))) {
                continue;
            }
            if (*source_properties >= kMetadataReconcileMaxSourceProperties) {
                return MetadataReconcileStatus::SourceLimitExceeded;
            }
            ++*source_properties;
            uint64_t value_bytes = 0U;
            if (!deleted
                && (entry.value.kind == MetaValueKind::Text
                    || entry.value.kind == MetaValueKind::Bytes)) {
                value_bytes = source.arena().span(entry.value.data.span).size();
                if (value_bytes > kMetadataReconcileMaxTotalTextBytes
                    || total_text_bytes > kMetadataReconcileMaxTotalTextBytes
                                              - value_bytes) {
                    return MetadataReconcileStatus::SourceLimitExceeded;
                }
                total_text_bytes += value_bytes;
            }
            const uint64_t key_bytes = creation_relevant_key_bytes(entry);
            if (key_bytes > kMetadataReconcileMaxKeyBytes
                || value_bytes > kMetadataReconcileMaxTotalParticipatingBytes
                || key_bytes + value_bytes
                       > kMetadataReconcileMaxTotalParticipatingBytes
                || total_key_value_bytes
                       > kMetadataReconcileMaxTotalParticipatingBytes
                             - (key_bytes + value_bytes)) {
                return MetadataReconcileStatus::SourceLimitExceeded;
            }
            total_key_value_bytes += key_bytes + value_bytes;
        }
        return MetadataReconcileStatus::Ok;
    }

    static MetadataDateTranslationResult
    translation_error(MetadataDateTranslationStatus status,
                      MetadataDateTranslationMapping mapping
                      = MetadataDateTranslationMapping::None,
                      EntryId source_entry = kInvalidEntryId) noexcept
    {
        MetadataDateTranslationResult result;
        result.status              = status;
        result.failed_mapping      = mapping;
        result.failed_source_entry = source_entry;
        return result;
    }

    static void clear_committed_date_mutations(
        MetadataDateTranslationResult& result) noexcept
    {
        result.groups_translated = 0U;
        result.entries_added     = 0U;
        result.entries_updated   = 0U;
        result.entries_removed   = 0U;
    }

    static MetadataDateTranslationStatus append_source_groups(
        const MetaStore& source, const MetadataDateTranslationOptions& options,
        std::string_view schema_ns, std::string_view property_path,
        MetadataDateTranslationMapping mapping, bool add_exif,
        bool exif_original, bool add_iptc, bool iptc_digital,
        std::array<PlannedGroup, 4U>* groups, uint8_t* group_count,
        MetadataDateTranslationResult* result) noexcept
    {
        if (!groups || !group_count || !result) {
            return MetadataDateTranslationStatus::InternalError;
        }
        SourceProperty property;
        const MetadataDateTranslationStatus source_status
            = find_source_property(source, schema_ns, property_path,
                                   options.source_mode, &property);
        if (source_status != MetadataDateTranslationStatus::Ok) {
            result->failed_mapping      = mapping;
            result->failed_source_entry = property.entry_id;
            return source_status;
        }
        if (!property.found) {
            return MetadataDateTranslationStatus::Ok;
        }
        ++result->source_properties;

        ParsedXmpDateTime parsed;
        if (!property.deleted
            && !parse_xmp_datetime(property.text, &parsed, true)) {
            result->failed_mapping      = mapping;
            result->failed_source_entry = property.entry_id;
            return MetadataDateTranslationStatus::InvalidDateTime;
        }
        if (!property.deleted && add_exif && !parsed.has_time) {
            result->failed_mapping      = mapping;
            result->failed_source_entry = property.entry_id;
            return MetadataDateTranslationStatus::UnsupportedPrecision;
        }
        if (!property.deleted && add_iptc && parsed.has_subsecond) {
            result->failed_mapping      = mapping;
            result->failed_source_entry = property.entry_id;
            return MetadataDateTranslationStatus::UnsupportedPrecision;
        }
        if (add_exif) {
            if (*group_count >= groups->size()) {
                return MetadataDateTranslationStatus::InternalError;
            }
            (*groups)[(*group_count)++]
                = make_exif_group(mapping, property.entry_id, parsed,
                                  property.deleted, exif_original);
        }
        if (add_iptc) {
            if (*group_count >= groups->size()) {
                return MetadataDateTranslationStatus::InternalError;
            }
            (*groups)[(*group_count)++]
                = make_iptc_group(mapping, property.entry_id, parsed,
                                  property.deleted, iptc_digital);
        }
        return MetadataDateTranslationStatus::Ok;
    }

    enum class NativeTechnicalField : uint8_t {
        ExifDateTime,
        ExifOffsetTime,
        ExifSubSecTime,
        ExifMake,
        ExifModel,
        ExifSoftware,
        ExifSpectralSensitivity,
        ExifCameraOwnerName,
        ExifBodySerialNumber,
        ExifLensMake,
        ExifLensModel,
        ExifLensSerialNumber,
    };

    struct TechnicalPlannedField final {
        NativeTechnicalField field = NativeTechnicalField::ExifDateTime;
        bool present               = false;
        bool generated             = false;
        std::string_view source_value;
        std::array<char, 32U> generated_value {};
        uint8_t generated_size = 0U;
    };

    struct TechnicalPlannedGroup final {
        MetadataTechnicalTranslationMapping mapping
            = MetadataTechnicalTranslationMapping::None;
        EntryId source_entry = kInvalidEntryId;
        std::array<TechnicalPlannedField, 3U> fields {};
        uint8_t field_count = 0U;
        bool existing_any   = false;
        bool exact_match    = false;
        bool apply          = false;
    };

    static std::string_view
    technical_field_value(const TechnicalPlannedField& field) noexcept
    {
        if (field.generated) {
            return std::string_view(field.generated_value.data(),
                                    field.generated_size);
        }
        return field.source_value;
    }

    static MetadataTechnicalTranslationStatus find_technical_source_property(
        const MetaStore& store, std::string_view schema_ns,
        std::string_view property_path,
        MetadataTechnicalTranslationSourceMode source_mode,
        SourceProperty* out) noexcept
    {
        MetadataDateTranslationSourceMode date_source_mode
            = MetadataDateTranslationSourceMode::DirtyOnly;
        if (source_mode == MetadataTechnicalTranslationSourceMode::All) {
            date_source_mode = MetadataDateTranslationSourceMode::All;
        }
        const MetadataDateTranslationStatus status
            = find_source_property(store, schema_ns, property_path,
                                   date_source_mode, out);
        switch (status) {
        case MetadataDateTranslationStatus::Ok:
            return MetadataTechnicalTranslationStatus::Ok;
        case MetadataDateTranslationStatus::AmbiguousSource:
            return MetadataTechnicalTranslationStatus::AmbiguousSource;
        case MetadataDateTranslationStatus::InvalidSourceValue:
            return MetadataTechnicalTranslationStatus::InvalidSourceValue;
        default: return MetadataTechnicalTranslationStatus::InternalError;
        }
    }

    static bool valid_ascii_source(std::string_view text) noexcept
    {
        for (const char c : text) {
            const uint8_t byte = static_cast<uint8_t>(c);
            if (byte == 0U || byte > 0x7fU) {
                return false;
            }
        }
        return true;
    }

    static TechnicalPlannedGroup
    make_technical_datetime_group(EntryId source_entry,
                                  const ParsedXmpDateTime& parsed,
                                  bool deleted) noexcept
    {
        TechnicalPlannedGroup group;
        group.mapping      = MetadataTechnicalTranslationMapping::XmpModifyDate;
        group.source_entry = source_entry;
        group.field_count  = 3U;
        group.fields[0].field = NativeTechnicalField::ExifDateTime;
        group.fields[1].field = NativeTechnicalField::ExifOffsetTime;
        group.fields[2].field = NativeTechnicalField::ExifSubSecTime;
        if (deleted) {
            return group;
        }

        PlannedField date;
        set_exif_datetime_value(parsed, &date);
        group.fields[0].present         = date.present;
        group.fields[0].generated       = true;
        group.fields[0].generated_size  = date.value_size;
        group.fields[0].generated_value = date.value;

        PlannedField offset;
        set_exif_offset_value(parsed, &offset);
        group.fields[1].present         = offset.present;
        group.fields[1].generated       = true;
        group.fields[1].generated_size  = offset.value_size;
        group.fields[1].generated_value = offset.value;

        PlannedField subsecond;
        set_exif_subsecond_value(parsed, &subsecond);
        group.fields[2].present         = subsecond.present;
        group.fields[2].generated       = true;
        group.fields[2].generated_size  = subsecond.value_size;
        group.fields[2].generated_value = subsecond.value;
        return group;
    }

    static TechnicalPlannedGroup
    make_technical_text_group(MetadataTechnicalTranslationMapping mapping,
                              NativeTechnicalField field, EntryId source_entry,
                              std::string_view source_value,
                              bool deleted) noexcept
    {
        TechnicalPlannedGroup group;
        group.mapping         = mapping;
        group.source_entry    = source_entry;
        group.field_count     = 1U;
        group.fields[0].field = field;
        if (!deleted) {
            group.fields[0].present      = true;
            group.fields[0].source_value = source_value;
        }
        return group;
    }

    static bool
    technical_native_field_matches(const MetaStore& store, const Entry& entry,
                                   NativeTechnicalField field) noexcept
    {
        if (entry.key.kind != MetaKeyKind::ExifTag) {
            return false;
        }
        std::string_view ifd = "ifd0";
        uint16_t tag         = 0U;
        switch (field) {
        case NativeTechnicalField::ExifDateTime: tag = 0x0132U; break;
        case NativeTechnicalField::ExifOffsetTime:
            ifd = "exififd";
            tag = 0x9010U;
            break;
        case NativeTechnicalField::ExifSubSecTime:
            ifd = "exififd";
            tag = 0x9290U;
            break;
        case NativeTechnicalField::ExifMake: tag = 0x010fU; break;
        case NativeTechnicalField::ExifModel: tag = 0x0110U; break;
        case NativeTechnicalField::ExifSoftware: tag = 0x0131U; break;
        case NativeTechnicalField::ExifSpectralSensitivity:
            ifd = "exififd";
            tag = 0x8824U;
            break;
        case NativeTechnicalField::ExifCameraOwnerName:
            ifd = "exififd";
            tag = 0xa430U;
            break;
        case NativeTechnicalField::ExifBodySerialNumber:
            ifd = "exififd";
            tag = 0xa431U;
            break;
        case NativeTechnicalField::ExifLensMake:
            ifd = "exififd";
            tag = 0xa433U;
            break;
        case NativeTechnicalField::ExifLensModel:
            ifd = "exififd";
            tag = 0xa434U;
            break;
        case NativeTechnicalField::ExifLensSerialNumber:
            ifd = "exififd";
            tag = 0xa435U;
            break;
        }
        return entry.key.data.exif_tag.tag == tag
               && arena_text(store.arena(), entry.key.data.exif_tag.ifd) == ifd;
    }

    static bool is_technical_modify_date_timestamp_field(
        const TechnicalPlannedGroup& group,
        const TechnicalPlannedField& field) noexcept
    {
        return group.mapping
                   == MetadataTechnicalTranslationMapping::XmpModifyDate
               && (field.field == NativeTechnicalField::ExifDateTime
                   || field.field == NativeTechnicalField::ExifOffsetTime
                   || field.field == NativeTechnicalField::ExifSubSecTime);
    }

    static bool
    is_technical_lens_field(const TechnicalPlannedGroup& group,
                            const TechnicalPlannedField& field) noexcept
    {
        return (group.mapping
                    == MetadataTechnicalTranslationMapping::XmpLensMake
                && field.field == NativeTechnicalField::ExifLensMake)
               || (group.mapping
                       == MetadataTechnicalTranslationMapping::XmpLensModel
                   && field.field == NativeTechnicalField::ExifLensModel)
               || (group.mapping
                       == MetadataTechnicalTranslationMapping::XmpLensSerialNumber
                   && field.field
                          == NativeTechnicalField::ExifLensSerialNumber);
    }

    static bool requires_technical_delete_intent(
        const TechnicalPlannedGroup& group,
        const TechnicalPlannedField& field) noexcept
    {
        return is_technical_modify_date_timestamp_field(group, field)
               || is_technical_lens_field(group, field);
    }

    static bool
    technical_has_delete_intent(const MetaStore& store,
                                const TechnicalPlannedField& field) noexcept
    {
        for (const Entry& entry : store.entries()) {
            if (any(entry.flags, EntryFlags::Dirty)
                && any(entry.flags, EntryFlags::Deleted)
                && technical_native_field_matches(store, entry, field.field)) {
                return true;
            }
        }
        return false;
    }

    static EntryId find_technical_clean_delete_intent(
        const MetaStore& store, const TechnicalPlannedField& field) noexcept
    {
        const std::span<const Entry> entries = store.entries();
        for (EntryId id = 0U; id < entries.size(); ++id) {
            const Entry& entry = entries[id];
            if (any(entry.flags, EntryFlags::Deleted)
                && !any(entry.flags, EntryFlags::Dirty)
                && technical_native_field_matches(store, entry, field.field)) {
                return id;
            }
        }
        return kInvalidEntryId;
    }

    static bool
    technical_entry_value_matches(const MetaStore& store, const Entry& entry,
                                  const TechnicalPlannedField& field) noexcept
    {
        if (field.field >= NativeTechnicalField::ExifSpectralSensitivity
            && (entry.value.kind != MetaValueKind::Text
                || (entry.value.text_encoding != TextEncoding::Ascii
                    && entry.value.text_encoding != TextEncoding::Utf8)))
            return false;
        if (entry.value.kind != MetaValueKind::Text
            && entry.value.kind != MetaValueKind::Bytes) {
            return false;
        }
        std::span<const std::byte> bytes = store.arena().span(
            entry.value.data.span);
        while (!bytes.empty() && bytes.back() == std::byte { 0U }) {
            bytes = bytes.first(bytes.size() - 1U);
        }
        const std::string_view expected = technical_field_value(field);
        return bytes.size() == expected.size()
               && std::string_view(reinterpret_cast<const char*>(bytes.data()),
                                   bytes.size())
                      == expected;
    }

    static void analyze_technical_group(const MetaStore& store,
                                        TechnicalPlannedGroup* group) noexcept
    {
        if (!group) {
            return;
        }
        group->existing_any                  = false;
        group->exact_match                   = true;
        const std::span<const Entry> entries = store.entries();
        for (uint8_t f = 0U; f < group->field_count; ++f) {
            const TechnicalPlannedField& field = group->fields[f];
            uint32_t active_count              = 0U;
            bool exact_value                   = false;
            for (const Entry& entry : entries) {
                if (any(entry.flags, EntryFlags::Deleted)
                    || !technical_native_field_matches(store, entry,
                                                       field.field)) {
                    continue;
                }
                ++active_count;
                if (active_count == 1U) {
                    exact_value = technical_entry_value_matches(store, entry,
                                                                field);
                }
            }
            group->existing_any = group->existing_any || active_count > 0U;
            if (field.present) {
                group->exact_match = group->exact_match && active_count == 1U
                                     && exact_value;
            } else {
                group->exact_match = group->exact_match && active_count == 0U;
            }
        }
    }

    static uint32_t
    missing_technical_fields(const MetaStore& store,
                             const TechnicalPlannedGroup& group) noexcept
    {
        uint32_t count = 0U;
        for (uint8_t f = 0U; f < group.field_count; ++f) {
            const TechnicalPlannedField& field = group.fields[f];
            uint32_t active_count              = 0U;
            for (const Entry& entry : store.entries()) {
                if (!any(entry.flags, EntryFlags::Deleted)
                    && technical_native_field_matches(store, entry,
                                                      field.field)) {
                    ++active_count;
                }
            }
            if (field.present && active_count == 0U) {
                ++count;
            } else if (!field.present && active_count == 0U
                       && requires_technical_delete_intent(group, field)
                       && !technical_has_delete_intent(store, field)
                       && find_technical_clean_delete_intent(store, field)
                              == kInvalidEntryId) {
                ++count;
            }
        }
        return count;
    }

    static uint32_t
    required_technical_operations(const MetaStore& store,
                                  const TechnicalPlannedGroup& group) noexcept
    {
        uint32_t count = 0U;
        for (uint8_t f = 0U; f < group.field_count; ++f) {
            const TechnicalPlannedField& field = group.fields[f];
            uint32_t active_count              = 0U;
            bool first_matches                 = false;
            bool first_dirty                   = false;
            for (const Entry& entry : store.entries()) {
                if (any(entry.flags, EntryFlags::Deleted)
                    || !technical_native_field_matches(store, entry,
                                                       field.field)) {
                    continue;
                }
                ++active_count;
                if (active_count == 1U) {
                    first_matches = technical_entry_value_matches(store, entry,
                                                                  field);
                    first_dirty   = any(entry.flags, EntryFlags::Dirty);
                }
            }
            if (!field.present) {
                count += active_count;
                if (active_count == 0U
                    && requires_technical_delete_intent(group, field)
                    && !technical_has_delete_intent(store, field)) {
                    ++count;
                }
            } else if (active_count == 0U) {
                ++count;
            } else {
                count += active_count - 1U;
                if (!first_matches) {
                    ++count;
                } else if (requires_technical_delete_intent(group, field)
                           && !first_dirty) {
                    ++count;
                }
            }
        }
        return count;
    }

    static MetaKey make_technical_native_key(ByteArena& arena,
                                             NativeTechnicalField field) noexcept
    {
        switch (field) {
        case NativeTechnicalField::ExifDateTime:
            return make_exif_tag_key(arena, "ifd0", 0x0132U);
        case NativeTechnicalField::ExifOffsetTime:
            return make_exif_tag_key(arena, "exififd", 0x9010U);
        case NativeTechnicalField::ExifSubSecTime:
            return make_exif_tag_key(arena, "exififd", 0x9290U);
        case NativeTechnicalField::ExifMake:
            return make_exif_tag_key(arena, "ifd0", 0x010fU);
        case NativeTechnicalField::ExifModel:
            return make_exif_tag_key(arena, "ifd0", 0x0110U);
        case NativeTechnicalField::ExifSoftware:
            return make_exif_tag_key(arena, "ifd0", 0x0131U);
        case NativeTechnicalField::ExifSpectralSensitivity:
            return make_exif_tag_key(arena, "exififd", 0x8824U);
        case NativeTechnicalField::ExifCameraOwnerName:
            return make_exif_tag_key(arena, "exififd", 0xa430U);
        case NativeTechnicalField::ExifBodySerialNumber:
            return make_exif_tag_key(arena, "exififd", 0xa431U);
        case NativeTechnicalField::ExifLensMake:
            return make_exif_tag_key(arena, "exififd", 0xa433U);
        case NativeTechnicalField::ExifLensModel:
            return make_exif_tag_key(arena, "exififd", 0xa434U);
        case NativeTechnicalField::ExifLensSerialNumber:
            return make_exif_tag_key(arena, "exififd", 0xa435U);
        }
        return make_exif_tag_key(arena, "ifd0", 0U);
    }

    static bool append_technical_entry(MetaEdit* edit, const MetaStore& source,
                                       const TechnicalPlannedGroup& group,
                                       const TechnicalPlannedField& field,
                                       uint32_t order_delta) noexcept
    {
        if (!edit || group.source_entry >= source.entries().size()) {
            return false;
        }
        Entry entry;
        entry.key    = make_technical_native_key(edit->arena(), field.field);
        entry.value  = make_text(edit->arena(), technical_field_value(field),
                                 TextEncoding::Ascii);
        entry.origin = source.entry(group.source_entry).origin;
        if (entry.origin.wire_type_name.size > 0U) {
            entry.origin.wire_type_name = edit->arena().append(
                source.arena().span(entry.origin.wire_type_name));
        }
        if (entry.origin.order_in_block
            <= std::numeric_limits<uint32_t>::max() - order_delta) {
            entry.origin.order_in_block += order_delta;
        } else {
            entry.origin.order_in_block = std::numeric_limits<uint32_t>::max();
        }
        entry.flags = EntryFlags::Dirty;
        if (edit->arena().limit_exceeded()) {
            return false;
        }
        edit->add_entry(entry);
        return true;
    }

    static bool
    append_technical_delete_intent(MetaEdit* edit, const MetaStore& source,
                                   const TechnicalPlannedGroup& group,
                                   const TechnicalPlannedField& field,
                                   uint32_t order_delta) noexcept
    {
        if (!edit || group.source_entry >= source.entries().size()) {
            return false;
        }
        Entry entry;
        entry.key    = make_technical_native_key(edit->arena(), field.field);
        entry.value  = make_text(edit->arena(), {}, TextEncoding::Ascii);
        entry.origin = source.entry(group.source_entry).origin;
        if (entry.origin.wire_type_name.size > 0U) {
            entry.origin.wire_type_name = edit->arena().append(
                source.arena().span(entry.origin.wire_type_name));
        }
        if (entry.origin.order_in_block
            <= std::numeric_limits<uint32_t>::max() - order_delta) {
            entry.origin.order_in_block += order_delta;
        } else {
            entry.origin.order_in_block = std::numeric_limits<uint32_t>::max();
        }
        entry.flags = EntryFlags::Dirty | EntryFlags::Deleted;
        if (edit->arena().limit_exceeded()) {
            return false;
        }
        edit->add_entry(entry);
        return true;
    }

    static void
    apply_technical_group(const MetaStore& source,
                          const TechnicalPlannedGroup& group, MetaEdit* edit,
                          MetadataTechnicalTranslationResult* result)
    {
        if (!edit || !result || !group.apply) {
            return;
        }
        const std::span<const Entry> entries = source.entries();
        for (uint8_t f = 0U; f < group.field_count; ++f) {
            const TechnicalPlannedField& field = group.fields[f];
            EntryId first_active               = kInvalidEntryId;
            bool had_active                    = false;
            for (EntryId id = 0U; id < entries.size(); ++id) {
                const Entry& entry = entries[id];
                if (any(entry.flags, EntryFlags::Deleted)
                    || !technical_native_field_matches(source, entry,
                                                       field.field)) {
                    continue;
                }
                had_active = true;
                if (!field.present || first_active != kInvalidEntryId) {
                    edit->tombstone(id);
                    ++result->entries_removed;
                    continue;
                }
                first_active = id;
                if (!technical_entry_value_matches(source, entry, field)) {
                    edit->set_value(id, make_text(edit->arena(),
                                                  technical_field_value(field),
                                                  TextEncoding::Ascii));
                    ++result->entries_updated;
                } else if (requires_technical_delete_intent(group, field)
                           && !any(entry.flags, EntryFlags::Dirty)) {
                    edit->set_value(id, copy_exact_native_value(edit->arena(),
                                                                source, entry));
                    ++result->entries_updated;
                }
            }
            if (!field.present && !had_active
                && requires_technical_delete_intent(group, field)
                && !technical_has_delete_intent(source, field)) {
                const EntryId clean_delete
                    = find_technical_clean_delete_intent(source, field);
                if (clean_delete != kInvalidEntryId) {
                    edit->tombstone(clean_delete);
                    ++result->entries_updated;
                } else if (append_technical_delete_intent(
                               edit, source, group, field,
                               static_cast<uint32_t>(f) + 1U)) {
                    ++result->entries_added;
                }
            }
            if (field.present && first_active == kInvalidEntryId
                && append_technical_entry(edit, source, group, field,
                                          static_cast<uint32_t>(f) + 1U)) {
                ++result->entries_added;
            }
        }
        ++result->groups_translated;
    }

    static MetadataTechnicalTranslationResult
    technical_translation_error(MetadataTechnicalTranslationStatus status,
                                MetadataTechnicalTranslationMapping mapping
                                = MetadataTechnicalTranslationMapping::None,
                                EntryId source_entry = kInvalidEntryId) noexcept
    {
        MetadataTechnicalTranslationResult result;
        result.status              = status;
        result.failed_mapping      = mapping;
        result.failed_source_entry = source_entry;
        return result;
    }

    static MetadataTechnicalTranslationStatus
    append_technical_group(const MetaStore& source,
                           const MetadataTechnicalTranslationOptions& options,
                           std::string_view schema_ns,
                           std::string_view property_path,
                           MetadataTechnicalTranslationMapping mapping,
                           NativeTechnicalField native_field, bool date_time,
                           std::array<TechnicalPlannedGroup, 4U>* groups,
                           uint8_t* group_count, uint64_t* total_text_bytes,
                           MetadataTechnicalTranslationResult* result) noexcept
    {
        if (!groups || !group_count || !total_text_bytes || !result
            || *group_count >= groups->size()) {
            return MetadataTechnicalTranslationStatus::InternalError;
        }
        SourceProperty property;
        const MetadataTechnicalTranslationStatus source_status
            = find_technical_source_property(source, schema_ns, property_path,
                                             options.source_mode, &property);
        if (source_status != MetadataTechnicalTranslationStatus::Ok) {
            result->failed_mapping      = mapping;
            result->failed_source_entry = property.entry_id;
            return source_status;
        }
        if (!property.found) {
            return MetadataTechnicalTranslationStatus::Ok;
        }
        ++result->source_properties;
        if (!property.deleted) {
            if (property.text.size() > options.max_text_bytes_per_property) {
                result->failed_mapping      = mapping;
                result->failed_source_entry = property.entry_id;
                return MetadataTechnicalTranslationStatus::ValueTooLong;
            }
            if (property.text.size() > options.max_total_text_bytes
                || *total_text_bytes
                       > options.max_total_text_bytes - property.text.size()) {
                result->failed_mapping      = mapping;
                result->failed_source_entry = property.entry_id;
                return MetadataTechnicalTranslationStatus::SourceLimitExceeded;
            }
            *total_text_bytes += property.text.size();
        }

        if (date_time) {
            ParsedXmpDateTime parsed;
            if (!property.deleted
                && !parse_xmp_datetime(property.text, &parsed, false)) {
                result->failed_mapping      = mapping;
                result->failed_source_entry = property.entry_id;
                return MetadataTechnicalTranslationStatus::InvalidDateTime;
            }
            if (!property.deleted && !parsed.has_time) {
                result->failed_mapping      = mapping;
                result->failed_source_entry = property.entry_id;
                return MetadataTechnicalTranslationStatus::UnsupportedPrecision;
            }
            (*groups)[(*group_count)++]
                = make_technical_datetime_group(property.entry_id, parsed,
                                                property.deleted);
            return MetadataTechnicalTranslationStatus::Ok;
        }

        if (!property.deleted && !valid_ascii_source(property.text)) {
            result->failed_mapping      = mapping;
            result->failed_source_entry = property.entry_id;
            return MetadataTechnicalTranslationStatus::NonAsciiSource;
        }
        (*groups)[(*group_count)++]
            = make_technical_text_group(mapping, native_field,
                                        property.entry_id, property.text,
                                        property.deleted);
        return MetadataTechnicalTranslationStatus::Ok;
    }

    static MetadataTechnicalTranslationResult apply_technical_groups(
        const MetaStore& source, std::span<TechnicalPlannedGroup> groups,
        MetadataTechnicalTranslationConflictPolicy conflict_policy,
        uint32_t max_added_entries, uint32_t max_operations,
        MetadataTechnicalTranslationResult result, MetaStore* out_store)
    {
        uint32_t added_entries   = 0U;
        uint32_t operation_count = 0U;
        for (uint8_t i = 0U; i < groups.size(); ++i) {
            TechnicalPlannedGroup& group = groups[i];
            analyze_technical_group(source, &group);
            const uint32_t group_operations
                = required_technical_operations(source, group);
            const bool unchanged = group.exact_match && group_operations == 0U;
            switch (conflict_policy) {
            case MetadataTechnicalTranslationConflictPolicy::PreserveExisting:
                if (group.existing_any) {
                    ++result.groups_preserved;
                } else if (is_technical_lens_field(group, group.fields[0])
                           && unchanged) {
                    ++result.groups_unchanged;
                } else {
                    group.apply = true;
                }
                break;
            case MetadataTechnicalTranslationConflictPolicy::FailOnConflict:
                if (group.existing_any && !group.exact_match) {
                    result.status
                        = MetadataTechnicalTranslationStatus::NativeConflict;
                    result.failed_mapping      = group.mapping;
                    result.failed_source_entry = group.source_entry;
                    return result;
                }
                if (unchanged) {
                    ++result.groups_unchanged;
                } else {
                    group.apply = true;
                }
                break;
            case MetadataTechnicalTranslationConflictPolicy::ReplaceExisting:
                if (unchanged) {
                    ++result.groups_unchanged;
                } else {
                    group.apply = true;
                }
                break;
            }
            if (group.apply) {
                added_entries += missing_technical_fields(source, group);
                operation_count += group_operations;
            }
        }
        if (added_entries > max_added_entries
            || source.entries().size() > static_cast<size_t>(kInvalidEntryId)
            || static_cast<size_t>(added_entries)
                   > static_cast<size_t>(kInvalidEntryId)
                         - source.entries().size()) {
            result.status
                = MetadataTechnicalTranslationStatus::EntryLimitExceeded;
            return result;
        }
        if (operation_count > max_operations) {
            result.status
                = MetadataTechnicalTranslationStatus::OperationLimitExceeded;
            return result;
        }

        MetaEdit edit;
        edit.reserve_ops(operation_count);
        for (uint8_t i = 0U; i < groups.size(); ++i) {
            apply_technical_group(source, groups[i], &edit, &result);
        }
        if (edit.ops().size() != operation_count
            || edit.arena().limit_exceeded()
            || result.entries_added != added_entries) {
            result.status = MetadataTechnicalTranslationStatus::InternalError;
            return result;
        }
        MetaStore candidate = commit(source, std::span<const MetaEdit>(&edit, 1U));
        if (candidate.resource_limit_exceeded()) {
            MetadataTechnicalTranslationResult failure;
            failure.status = MetadataTechnicalTranslationStatus::InternalError;
            return failure;
        }
        *out_store = std::move(candidate);
        return result;
    }

    struct PrintResolutionDescriptor final {
        std::string_view path;
        MetadataTechnicalTranslationMapping mapping;
        uint16_t native_tag;
        bool rational;
    };

    static constexpr std::array<PrintResolutionDescriptor, 3U>
        kPrintResolutionDescriptors = { {
            { "XResolution",
              MetadataTechnicalTranslationMapping::TiffXResolution, 0x011aU,
              true },
            { "YResolution",
              MetadataTechnicalTranslationMapping::TiffYResolution, 0x011bU,
              true },
            { "ResolutionUnit",
              MetadataTechnicalTranslationMapping::TiffResolutionUnit, 0x0128U,
              false },
        } };

    struct PrintResolutionField final {
        EntryId source        = kInvalidEntryId;
        EntryId nested        = kInvalidEntryId;
        EntryId first_active  = kInvalidEntryId;
        EntryId clean_delete  = kInvalidEntryId;
        uint32_t active_count = 0U;
        bool dirty_delete     = false;
        bool duplicate        = false;
        bool first_equal      = false;
        MetaValue desired;
    };

    static bool print_resolution_xmp_member(const MetaStore& store,
                                            const Entry& entry,
                                            uint8_t* out_field,
                                            bool* out_nested) noexcept
    {
        if (!out_field || !out_nested
            || entry.key.kind != MetaKeyKind::XmpProperty
            || arena_text(store.arena(), entry.key.data.xmp_property.schema_ns)
                   != kXmpNsTiff) {
            return false;
        }
        const std::string_view path
            = arena_text(store.arena(),
                         entry.key.data.xmp_property.property_path);
        for (uint8_t i = 0U; i < kPrintResolutionDescriptors.size(); ++i) {
            const std::string_view root = kPrintResolutionDescriptors[i].path;
            if (path == root) {
                *out_field  = i;
                *out_nested = false;
                return true;
            }
            if (path.size() > root.size() && path.starts_with(root)
                && (path[root.size()] == '[' || path[root.size()] == '/'
                    || path[root.size()] == '?')) {
                *out_field  = i;
                *out_nested = true;
                return true;
            }
        }
        return false;
    }

    static bool print_resolution_native_member(const MetaStore& store,
                                               const Entry& entry,
                                               uint8_t* out_field) noexcept
    {
        if (!out_field || entry.key.kind != MetaKeyKind::ExifTag
            || arena_text(store.arena(), entry.key.data.exif_tag.ifd)
                   != "ifd0") {
            return false;
        }
        for (uint8_t i = 0U; i < kPrintResolutionDescriptors.size(); ++i) {
            if (entry.key.data.exif_tag.tag
                == kPrintResolutionDescriptors[i].native_tag) {
                *out_field = i;
                return true;
            }
        }
        return false;
    }

    static bool print_resolution_equal(const Entry& native,
                                       const MetaValue& expected) noexcept
    {
        const auto& actual = native.value;
        if (any(native.flags, EntryFlags::Truncated | EntryFlags::Unreadable)
            || actual.kind != MetaValueKind::Scalar || actual.count != 1U
            || actual.elem_type != expected.elem_type)
            return false;
        if (expected.elem_type == MetaElementType::U16)
            return actual.data.u64 == expected.data.u64;
        const URational a = actual.data.ur;
        const URational b = expected.data.ur;
        return a.denom != 0U
               && static_cast<uint64_t>(a.numer) * b.denom
                      == static_cast<uint64_t>(b.numer) * a.denom;
    }

    static MetadataTechnicalTranslationStatus parse_print_resolution(
        const MetaStore& store, const MetaValue& value, bool rational,
        const MetadataPrintResolutionTranslationOptions& limits,
        uint64_t* total_text, MetaValue* out) noexcept
    {
        using Status = MetadataTechnicalTranslationStatus;
        using Number = detail::capture::NumericParseStatus;
        detail::capture::ExactRatio ratio;
        if (value.kind == MetaValueKind::Text) {
            if (value.text_encoding != TextEncoding::Unknown
                && value.text_encoding != TextEncoding::Ascii
                && value.text_encoding != TextEncoding::Utf8)
                return Status::InvalidSourceValue;
            const auto text = arena_text(store.arena(), value.data.span);
            if (value.count != text.size())
                return Status::InvalidSourceValue;
            if (text.size() > limits.max_text_bytes_per_property)
                return Status::ValueTooLong;
            *total_text += text.size();
            if (*total_text > limits.max_total_text_bytes)
                return Status::SourceLimitExceeded;
            if (rational) {
                const auto parsed
                    = detail::capture::parse_exact_ratio(text, false, &ratio);
                if (parsed == Number::OutOfRange)
                    return Status::UnsupportedPrecision;
                if (parsed != Number::Ok)
                    return Status::InvalidSourceValue;
            } else if (detail::capture::parse_digits(text, &ratio.numerator)
                       != Number::Ok) {
                return Status::InvalidSourceValue;
            }
        } else if (value.kind == MetaValueKind::Scalar && value.count == 1U) {
            switch (value.elem_type) {
            case MetaElementType::U8:
            case MetaElementType::U16:
            case MetaElementType::U32:
            case MetaElementType::U64: ratio.numerator = value.data.u64; break;
            case MetaElementType::URational:
                if (!rational)
                    return Status::InvalidSourceValue;
                ratio.numerator   = value.data.ur.numer;
                ratio.denominator = value.data.ur.denom;
                break;
            default: return Status::InvalidSourceValue;
            }
        } else {
            return Status::InvalidSourceValue;
        }
        if (ratio.numerator == 0U || ratio.denominator == 0U)
            return Status::InvalidSourceValue;
        if (!rational) {
            if (ratio.numerator > 3U)
                return Status::InvalidSourceValue;
            *out = make_u16(static_cast<uint16_t>(ratio.numerator));
            return Status::Ok;
        }
        const uint64_t divisor = detail::capture::gcd_u64(ratio.numerator,
                                                          ratio.denominator);
        ratio.numerator /= divisor;
        ratio.denominator /= divisor;
        if (ratio.numerator > UINT32_MAX || ratio.denominator > UINT32_MAX)
            return Status::UnsupportedPrecision;
        *out = make_urational(static_cast<uint32_t>(ratio.numerator),
                              static_cast<uint32_t>(ratio.denominator));
        return Status::Ok;
    }

    static bool append_print_resolution_entry(MetaEdit* edit,
                                              const MetaStore& source,
                                              const PrintResolutionField& state,
                                              uint8_t field,
                                              bool deleted) noexcept
    {
        Entry entry;
        entry.key
            = make_exif_tag_key(edit->arena(), "ifd0",
                                kPrintResolutionDescriptors[field].native_tag);
        entry.value  = deleted ? (kPrintResolutionDescriptors[field].rational
                                      ? make_urational(0U, 1U)
                                      : make_u16(0U))
                               : state.desired;
        entry.origin = source.entry(state.source).origin;
        const uint32_t order_delta = static_cast<uint32_t>(field) + 1U;
        if (entry.origin.order_in_block <= UINT32_MAX - order_delta) {
            entry.origin.order_in_block += order_delta;
        } else {
            entry.origin.order_in_block = UINT32_MAX;
        }
        if (entry.origin.wire_type_name.size > 0U) {
            entry.origin.wire_type_name = edit->arena().append(
                source.arena().span(entry.origin.wire_type_name));
        }
        entry.flags = deleted ? EntryFlags::Dirty | EntryFlags::Deleted
                              : EntryFlags::Dirty;
        if (edit->arena().limit_exceeded()) {
            return false;
        }
        edit->add_entry(entry);
        return true;
    }


}  // namespace

MetadataDateTranslationResult
translate_xmp_creation_dates(const MetaStore& source,
                             const MetadataDateTranslationOptions& options,
                             MetaStore* out_store)
{
    if (!out_store) {
        return translation_error(MetadataDateTranslationStatus::NullOutput);
    }
    if (!source.is_finalized()) {
        return translation_error(
            MetadataDateTranslationStatus::SourceNotFinalized);
    }
    if (options.max_added_entries == 0U
        || options.max_added_entries > kMetadataDateTranslationMaxAddedEntries
        || options.max_operations == 0U
        || options.max_operations > kMetadataDateTranslationMaxOperations
        || (options.source_mode != MetadataDateTranslationSourceMode::DirtyOnly
            && options.source_mode != MetadataDateTranslationSourceMode::All)
        || (options.conflict_policy
                != MetadataDateTranslationConflictPolicy::PreserveExisting
            && options.conflict_policy
                   != MetadataDateTranslationConflictPolicy::FailOnConflict
            && options.conflict_policy
                   != MetadataDateTranslationConflictPolicy::ReplaceExisting)
        || (!options.create_date_to_exif_digitized
            && !options.create_date_to_iptc_digital_creation
            && !options.date_created_to_iptc_created
            && !options.date_time_original_to_exif_original)) {
        return translation_error(MetadataDateTranslationStatus::InvalidOptions);
    }

    std::array<PlannedGroup, 4U> groups {};
    uint8_t group_count = 0U;
    MetadataDateTranslationResult result;

    MetadataDateTranslationStatus status
        = append_source_groups(source, options, kXmpNsXmp, "CreateDate",
                               MetadataDateTranslationMapping::XmpCreateDate,
                               options.create_date_to_exif_digitized, false,
                               options.create_date_to_iptc_digital_creation,
                               true, &groups, &group_count, &result);
    if (status == MetadataDateTranslationStatus::Ok
        && options.date_created_to_iptc_created) {
        status = append_source_groups(
            source, options, kXmpNsPhotoshop, "DateCreated",
            MetadataDateTranslationMapping::PhotoshopDateCreated, false, false,
            true, false, &groups, &group_count, &result);
    }
    if (status == MetadataDateTranslationStatus::Ok
        && options.date_time_original_to_exif_original) {
        status = append_source_groups(
            source, options, kXmpNsExif, "DateTimeOriginal",
            MetadataDateTranslationMapping::XmpDateTimeOriginal, true, true,
            false, false, &groups, &group_count, &result);
    }
    if (status != MetadataDateTranslationStatus::Ok) {
        result.status = status;
        return result;
    }

    uint32_t added_entries   = 0U;
    uint32_t operation_count = 0U;
    for (uint8_t i = 0U; i < group_count; ++i) {
        PlannedGroup& group = groups[i];
        analyze_group(source, &group);
        const uint32_t group_operations = required_group_operations(source,
                                                                    group);
        const bool unchanged = group.exact_match && group_operations == 0U;
        switch (options.conflict_policy) {
        case MetadataDateTranslationConflictPolicy::PreserveExisting:
            if (group.existing_any) {
                ++result.groups_preserved;
            } else {
                group.apply = true;
            }
            break;
        case MetadataDateTranslationConflictPolicy::FailOnConflict:
            if (group.existing_any && !group.exact_match) {
                result.status = MetadataDateTranslationStatus::NativeConflict;
                result.failed_mapping      = group.mapping;
                result.failed_source_entry = group.source_entry;
                return result;
            }
            if (unchanged) {
                ++result.groups_unchanged;
            } else {
                group.apply = true;
            }
            break;
        case MetadataDateTranslationConflictPolicy::ReplaceExisting:
            if (unchanged) {
                ++result.groups_unchanged;
            } else {
                group.apply = true;
            }
            break;
        }
        if (group.apply) {
            added_entries += missing_group_additions(source, group);
            operation_count += group_operations;
        }
    }
    if (added_entries > options.max_added_entries
        || source.entries().size() > static_cast<size_t>(kInvalidEntryId)
        || static_cast<size_t>(added_entries)
               > static_cast<size_t>(kInvalidEntryId)
                     - source.entries().size()) {
        result.status = MetadataDateTranslationStatus::EntryLimitExceeded;
        return result;
    }
    if (operation_count > options.max_operations) {
        result.status = MetadataDateTranslationStatus::OperationLimitExceeded;
        return result;
    }

    MetaEdit edit;
    edit.reserve_ops(operation_count);
    for (uint8_t i = 0U; i < group_count; ++i) {
        apply_group(source, groups[i], &edit, &result);
    }
    if (edit.ops().size() != operation_count || edit.arena().limit_exceeded()
        || result.entries_added != added_entries) {
        result.status = MetadataDateTranslationStatus::InternalError;
        clear_committed_date_mutations(result);
        return result;
    }

    MetaStore staged = commit(source, std::span<const MetaEdit>(&edit, 1U));
    if (staged.resource_limit_exceeded()) {
        result.status = MetadataDateTranslationStatus::InternalError;
        clear_committed_date_mutations(result);
        return result;
    }
    *out_store = std::move(staged);
    return result;
}

MetadataReconcileResult
reconcile_creation_timestamp(
    const MetaStore& source,
    const MetadataCreationTimestampReconcileOptions& options,
    MetaStore* out_store) noexcept
{
    if (!out_store) {
        return creation_reconcile_failure(MetadataReconcileStatus::NullOutput);
    }
    if (!source.is_finalized()) {
        return creation_reconcile_failure(
            MetadataReconcileStatus::SourceNotFinalized,
            MetadataReconcileFamily::None, MetadataReconcileStage::Preflight);
    }
    if (!creation_timestamp_options_valid(options)) {
        return creation_reconcile_failure(
            MetadataReconcileStatus::InvalidOptions,
            MetadataReconcileFamily::None, MetadataReconcileStage::Preflight);
    }
    if (source.entries().size() > options.max_source_entries
        || source.block_count() > options.max_source_entries
        || source.arena().bytes().size() > options.max_source_arena_bytes
        || source.resource_limit_exceeded()) {
        return creation_reconcile_failure(
            MetadataReconcileStatus::SourceLimitExceeded,
            MetadataReconcileFamily::None, MetadataReconcileStage::Preflight);
    }

    uint32_t source_properties = 0U;
    MetadataReconcileStatus status
        = creation_check_input_budget(source, options, &source_properties);
    if (status != MetadataReconcileStatus::Ok) {
        return creation_reconcile_failure(status, MetadataReconcileFamily::None,
                                          MetadataReconcileStage::Preflight);
    }

    CreationTimestampXmpState xmp_state;
    MetadataReconcileResult error;
    status = creation_collect_xmp(source, options.deletion_policy, &xmp_state,
                                  &error);
    if (status != MetadataReconcileStatus::Ok) {
        return error;
    }

    static constexpr std::array<NativeDateField, 3U> kExifFields = {
        NativeDateField::ExifDateTimeDigitized,
        NativeDateField::ExifOffsetTimeDigitized,
        NativeDateField::ExifSubSecTimeDigitized,
    };
    static constexpr std::array<NativeDateField, 2U> kIptcFields = {
        NativeDateField::IptcDigitalCreationDate,
        NativeDateField::IptcDigitalCreationTime,
    };
    CreationTimestampNativeState exif_state;
    if (options.participate_exif) {
        status = creation_collect_native(
            source, MetadataReconcileFamily::Exif, kExifFields.data(),
            static_cast<uint8_t>(kExifFields.size()), options.deletion_policy,
            &exif_state, &error);
        if (status != MetadataReconcileStatus::Ok) {
            return error;
        }
    }
    CreationTimestampNativeState iptc_state;
    if (options.participate_iptc) {
        status = creation_collect_native(
            source, MetadataReconcileFamily::Iptc, kIptcFields.data(),
            static_cast<uint8_t>(kIptcFields.size()), options.deletion_policy,
            &iptc_state, &error);
        if (status != MetadataReconcileStatus::Ok) {
            return error;
        }
    }

    const std::array<CreationTimestampCandidate, 3U> candidates = {
        xmp_state.candidate,
        exif_state.candidate,
        iptc_state.candidate,
    };
    const std::array<MetadataReconcileFamily, 3U> candidate_families = {
        MetadataReconcileFamily::Xmp,
        MetadataReconcileFamily::Exif,
        MetadataReconcileFamily::Iptc,
    };
    std::array<const CreationTimestampCandidate*, 3U> ordered_candidates {};
    std::array<MetadataReconcileFamily, 3U> ordered_families {};
    uint8_t candidate_count = 0U;
    for (const MetadataReconcileFamily priority : options.family_priority) {
        for (size_t i = 0U; i < candidate_families.size(); ++i) {
            if (candidate_families[i] == priority && candidates[i].present) {
                ordered_candidates[candidate_count] = &candidates[i];
                ordered_families[candidate_count]   = priority;
                ++candidate_count;
                break;
            }
        }
    }

    CreationTimestampCandidate desired;
    MetadataReconcileFamily authority_family = MetadataReconcileFamily::None;
    if (candidate_count > 0U) {
        desired          = *ordered_candidates[0];
        authority_family = ordered_families[0];
        for (uint8_t i = 1U; i < candidate_count; ++i) {
            if (!creation_candidate_equal(desired, *ordered_candidates[i])
                && options.conflict_policy
                       == MetadataReconcileConflictPolicy::FailOnConflict) {
                return creation_reconcile_failure(
                    MetadataReconcileStatus::Conflict, ordered_families[i],
                    MetadataReconcileStage::ResolveAuthority,
                    ordered_candidates[i]->entry);
            }
        }
    }

    CreationTimestampFormatted formatted;
    if (candidate_count > 0U && !desired.deleted) {
        if (!creation_format_xmp(desired.value, &formatted)) {
            return creation_reconcile_failure(
                MetadataReconcileStatus::InternalError, authority_family,
                MetadataReconcileStage::ResolveAuthority, desired.entry);
        }
        if (options.participate_exif && !desired.value.has_time) {
            return creation_reconcile_failure(
                MetadataReconcileStatus::UnsupportedPrecision,
                MetadataReconcileFamily::Exif,
                MetadataReconcileStage::ProjectExif, desired.entry);
        }
        if (options.participate_iptc && desired.value.has_subsecond) {
            return creation_reconcile_failure(
                MetadataReconcileStatus::UnsupportedPrecision,
                MetadataReconcileFamily::Iptc,
                MetadataReconcileStage::ProjectIptc, desired.entry);
        }
    }

    const bool xmp_values_equal
        = candidate_count > 0U && !desired.deleted
          && xmp_state.active_entry != kInvalidEntryId
          && xmp_state.candidate.present && !xmp_state.candidate.deleted
          && creation_timestamp_equal(xmp_state.candidate.value, desired.value);
    const uint32_t xmp_operations
        = candidate_count > 0U
              ? creation_xmp_operations(xmp_state, desired, xmp_values_equal)
              : 0U;

    PlannedGroup exif_group;
    uint32_t exif_operations = 0U;
    if (candidate_count > 0U && options.participate_exif) {
        const EntryId donor = exif_state.anchor_entry != kInvalidEntryId
                                  ? exif_state.anchor_entry
                                  : desired.entry;
        exif_group
            = make_exif_group(MetadataDateTranslationMapping::XmpCreateDate,
                              donor, desired.value, desired.deleted, false);
        analyze_group(source, &exif_group);
        exif_operations = required_group_operations(source, exif_group);
    }
    PlannedGroup iptc_group;
    uint32_t iptc_operations = 0U;
    if (candidate_count > 0U && options.participate_iptc) {
        const EntryId donor = iptc_state.anchor_entry != kInvalidEntryId
                                  ? iptc_state.anchor_entry
                                  : desired.entry;
        iptc_group
            = make_iptc_group(MetadataDateTranslationMapping::XmpCreateDate,
                              donor, desired.value, desired.deleted, true);
        analyze_group(source, &iptc_group);
        iptc_operations = required_group_operations(source, iptc_group);
    }

    const uint64_t operation_count = static_cast<uint64_t>(xmp_operations)
                                     + exif_operations + iptc_operations;
    if (operation_count > options.max_operations
        || operation_count > kMetadataReconcileMaxOperations) {
        return creation_reconcile_failure(
            MetadataReconcileStatus::OperationLimitExceeded,
            MetadataReconcileFamily::None, MetadataReconcileStage::Publish);
    }
    uint64_t added_entries = 0U;
    if (xmp_operations > 0U
        && ((desired.deleted && xmp_state.active_entry == kInvalidEntryId
             && !xmp_state.has_dirty_delete)
            || (!desired.deleted
                && xmp_state.active_entry == kInvalidEntryId))) {
        ++added_entries;
    }
    if (exif_operations > 0U) {
        added_entries += missing_group_additions(source, exif_group);
    }
    if (iptc_operations > 0U) {
        added_entries += missing_group_additions(source, iptc_group);
    }
    if (source.entries().size() > options.max_source_entries
        || added_entries > static_cast<uint64_t>(options.max_source_entries)
                               - source.entries().size()
        || source.entries().size() + added_entries
               > static_cast<uint64_t>(kInvalidEntryId)) {
        return creation_reconcile_failure(
            MetadataReconcileStatus::EntryLimitExceeded,
            MetadataReconcileFamily::None, MetadataReconcileStage::Publish);
    }

    MetaEdit edit;
    edit.reserve_ops(static_cast<size_t>(operation_count));
    MetadataDateTranslationResult native_result;
    MetadataDateTranslationResult xmp_result;
    if (xmp_operations > 0U) {
        const EntryId donor = xmp_state.active_entry == kInvalidEntryId
                                      && xmp_state.dirty_delete_entry
                                             != kInvalidEntryId
                                  ? xmp_state.dirty_delete_entry
                                  : desired.entry;
        creation_apply_xmp(source, xmp_state, desired, formatted,
                           xmp_values_equal, donor, &edit, &xmp_result);
    }
    if (exif_operations > 0U) {
        exif_group.apply = true;
        apply_group(source, exif_group, &edit, &native_result);
    }
    if (iptc_operations > 0U) {
        iptc_group.apply = true;
        apply_group(source, iptc_group, &edit, &native_result);
    }
    if (edit.ops().size() != operation_count || edit.arena().limit_exceeded()
        || xmp_result.entries_added + xmp_result.entries_updated
                   + xmp_result.entries_removed
               != xmp_operations
        || native_result.entries_added + native_result.entries_updated
                   + native_result.entries_removed
               != exif_operations + iptc_operations) {
        return creation_reconcile_failure(MetadataReconcileStatus::InternalError,
                                          MetadataReconcileFamily::None,
                                          MetadataReconcileStage::Publish);
    }

    MetaStore staged = commit(source, std::span<const MetaEdit>(&edit, 1U));
    if (staged.resource_limit_exceeded()) {
        return creation_reconcile_failure(
            MetadataReconcileStatus::SourceLimitExceeded,
            MetadataReconcileFamily::None, MetadataReconcileStage::Publish);
    }
    if (staged.entries().size() > options.max_source_entries
        || staged.block_count() > options.max_source_entries
        || staged.arena().bytes().size() > options.max_source_arena_bytes) {
        return creation_reconcile_failure(
            MetadataReconcileStatus::SourceLimitExceeded,
            MetadataReconcileFamily::None, MetadataReconcileStage::Publish);
    }

    *out_store = std::move(staged);
    MetadataReconcileResult result;
    result.source_properties = source_properties;
    result.groups_reconciled = candidate_count > 0U ? 1U : 0U;
    result.translator_passes = static_cast<uint32_t>(xmp_operations > 0U)
                               + static_cast<uint32_t>(exif_operations > 0U)
                               + static_cast<uint32_t>(iptc_operations > 0U);
    result.entries_added = xmp_result.entries_added
                           + native_result.entries_added;
    result.entries_updated = xmp_result.entries_updated
                             + native_result.entries_updated;
    result.entries_removed = xmp_result.entries_removed
                             + native_result.entries_removed;
    return result;
}

const char*
metadata_date_translation_status_name(
    MetadataDateTranslationStatus status) noexcept
{
    switch (status) {
    case MetadataDateTranslationStatus::Ok: return "ok";
    case MetadataDateTranslationStatus::NullOutput: return "null_output";
    case MetadataDateTranslationStatus::SourceNotFinalized:
        return "source_not_finalized";
    case MetadataDateTranslationStatus::InvalidOptions:
        return "invalid_options";
    case MetadataDateTranslationStatus::AmbiguousSource:
        return "ambiguous_source";
    case MetadataDateTranslationStatus::InvalidSourceValue:
        return "invalid_source_value";
    case MetadataDateTranslationStatus::InvalidDateTime:
        return "invalid_date_time";
    case MetadataDateTranslationStatus::UnsupportedPrecision:
        return "unsupported_precision";
    case MetadataDateTranslationStatus::NativeConflict:
        return "native_conflict";
    case MetadataDateTranslationStatus::EntryLimitExceeded:
        return "entry_limit_exceeded";
    case MetadataDateTranslationStatus::OperationLimitExceeded:
        return "operation_limit_exceeded";
    case MetadataDateTranslationStatus::InternalError: return "internal_error";
    }
    return "unknown";
}

const char*
metadata_date_translation_mapping_name(
    MetadataDateTranslationMapping mapping) noexcept
{
    switch (mapping) {
    case MetadataDateTranslationMapping::None: return "none";
    case MetadataDateTranslationMapping::XmpCreateDate:
        return "xmp_create_date";
    case MetadataDateTranslationMapping::PhotoshopDateCreated:
        return "photoshop_date_created";
    case MetadataDateTranslationMapping::XmpDateTimeOriginal:
        return "xmp_date_time_original";
    }
    return "unknown";
}

MetadataTechnicalTranslationResult
translate_xmp_technical_metadata(
    const MetaStore& source, const MetadataTechnicalTranslationOptions& options,
    MetaStore* out_store)
{
    if (!out_store) {
        return technical_translation_error(
            MetadataTechnicalTranslationStatus::NullOutput);
    }
    if (!source.is_finalized()) {
        return technical_translation_error(
            MetadataTechnicalTranslationStatus::SourceNotFinalized);
    }
    if (options.max_added_entries == 0U
        || options.max_added_entries
               > kMetadataTechnicalTranslationMaxAddedEntries
        || options.max_operations == 0U
        || options.max_operations > kMetadataTechnicalTranslationMaxOperations
        || options.max_text_bytes_per_property == 0U
        || options.max_text_bytes_per_property
               > kMetadataTechnicalTranslationMaxTextBytesPerProperty
        || options.max_total_text_bytes == 0U
        || options.max_total_text_bytes
               > kMetadataTechnicalTranslationMaxTotalTextBytes
        || (options.source_mode
                != MetadataTechnicalTranslationSourceMode::DirtyOnly
            && options.source_mode
                   != MetadataTechnicalTranslationSourceMode::All)
        || (options.conflict_policy
                != MetadataTechnicalTranslationConflictPolicy::PreserveExisting
            && options.conflict_policy
                   != MetadataTechnicalTranslationConflictPolicy::FailOnConflict
            && options.conflict_policy
                   != MetadataTechnicalTranslationConflictPolicy::ReplaceExisting)
        || (!options.modify_date_to_exif_datetime && !options.make_to_exif_make
            && !options.model_to_exif_model
            && !options.creator_tool_to_exif_software)) {
        return technical_translation_error(
            MetadataTechnicalTranslationStatus::InvalidOptions);
    }

    std::array<TechnicalPlannedGroup, 4U> groups {};
    uint8_t group_count       = 0U;
    uint64_t total_text_bytes = 0U;
    MetadataTechnicalTranslationResult result;
    MetadataTechnicalTranslationStatus status
        = MetadataTechnicalTranslationStatus::Ok;
    if (options.modify_date_to_exif_datetime) {
        status = append_technical_group(
            source, options, kXmpNsXmp, "ModifyDate",
            MetadataTechnicalTranslationMapping::XmpModifyDate,
            NativeTechnicalField::ExifDateTime, true, &groups, &group_count,
            &total_text_bytes, &result);
    }
    if (status == MetadataTechnicalTranslationStatus::Ok
        && options.make_to_exif_make) {
        status = append_technical_group(
            source, options, kXmpNsTiff, "Make",
            MetadataTechnicalTranslationMapping::TiffMake,
            NativeTechnicalField::ExifMake, false, &groups, &group_count,
            &total_text_bytes, &result);
    }
    if (status == MetadataTechnicalTranslationStatus::Ok
        && options.model_to_exif_model) {
        status = append_technical_group(
            source, options, kXmpNsTiff, "Model",
            MetadataTechnicalTranslationMapping::TiffModel,
            NativeTechnicalField::ExifModel, false, &groups, &group_count,
            &total_text_bytes, &result);
    }
    if (status == MetadataTechnicalTranslationStatus::Ok
        && options.creator_tool_to_exif_software) {
        status = append_technical_group(
            source, options, kXmpNsXmp, "CreatorTool",
            MetadataTechnicalTranslationMapping::XmpCreatorTool,
            NativeTechnicalField::ExifSoftware, false, &groups, &group_count,
            &total_text_bytes, &result);
    }
    if (status != MetadataTechnicalTranslationStatus::Ok) {
        result.status = status;
        return result;
    }

    return apply_technical_groups(source, std::span(groups.data(), group_count),
                                  options.conflict_policy,
                                  options.max_added_entries,
                                  options.max_operations, result, out_store);
}

MetadataTechnicalTranslationResult
translate_xmp_print_resolution_metadata(
    const MetaStore& source,
    const MetadataPrintResolutionTranslationOptions& options,
    MetaStore* out_store)
{
    using Status = MetadataTechnicalTranslationStatus;
    using Mode   = MetadataTechnicalTranslationSourceMode;
    using Policy = MetadataTechnicalTranslationConflictPolicy;
    if (!out_store) {
        return technical_translation_error(Status::NullOutput);
    }
    if (!source.is_finalized()) {
        return technical_translation_error(Status::SourceNotFinalized);
    }
    if (source.resource_limit_exceeded()) {
        return technical_translation_error(Status::SourceLimitExceeded);
    }
    if ((options.source_mode != Mode::DirtyOnly
         && options.source_mode != Mode::All)
        || (options.conflict_policy != Policy::PreserveExisting
            && options.conflict_policy != Policy::FailOnConflict
            && options.conflict_policy != Policy::ReplaceExisting)
        || options.max_added_entries == 0U
        || options.max_added_entries
               > kMetadataPrintResolutionTranslationMaxAddedEntries
        || options.max_operations == 0U
        || options.max_operations > kMetadataTechnicalTranslationMaxOperations
        || options.max_text_bytes_per_property == 0U
        || options.max_text_bytes_per_property
               > kMetadataTechnicalTranslationMaxTextBytesPerProperty
        || options.max_total_text_bytes == 0U
        || options.max_total_text_bytes
               > kMetadataTechnicalTranslationMaxTotalTextBytes) {
        return technical_translation_error(Status::InvalidOptions);
    }

    // One dirty member selects its clean companions. Collect all three
    // before deciding which source properties and native fields participate.
    std::array<PrintResolutionField, kPrintResolutionDescriptors.size()>
        fields {};
    EntryId selected = kInvalidEntryId;
    for (EntryId id = 0U; id < source.entries().size(); ++id) {
        const Entry& entry = source.entry(id);
        uint8_t field      = 0U;
        bool nested        = false;
        const bool deleted = any(entry.flags, EntryFlags::Deleted);
        const bool dirty   = any(entry.flags, EntryFlags::Dirty);
        if (print_resolution_xmp_member(source, entry, &field, &nested)) {
            if (deleted && !dirty)
                continue;
            auto& state = fields[field];
            if (nested) {
                if (state.nested == kInvalidEntryId)
                    state.nested = id;
            } else if (state.source == kInvalidEntryId) {
                state.source = id;
            } else {
                state.duplicate = true;
            }
            if (selected == kInvalidEntryId
                && (options.source_mode == Mode::All || dirty))
                selected = id;
        } else if (print_resolution_native_member(source, entry, &field)) {
            auto& state = fields[field];
            if (!deleted) {
                if (!state.active_count)
                    state.first_active = id;
                ++state.active_count;
            } else if (dirty) {
                state.dirty_delete = true;
            } else if (state.clean_delete == kInvalidEntryId) {
                state.clean_delete = id;
            }
        }
    }
    MetadataTechnicalTranslationResult result;
    if (selected == kInvalidEntryId) {
        *out_store = source;
        return result;
    }

    const Entry& anchor = source.entry(selected);
    const bool deleting = any(anchor.flags, EntryFlags::Deleted);
    uint64_t total_text = 0U;
    bool existing       = false;
    size_t conflict     = fields.size();
    for (size_t i = 0U; i < fields.size(); ++i) {
        auto& state             = fields[i];
        const auto& description = kPrintResolutionDescriptors[i];
        const auto mapping      = description.mapping;
        if (state.nested != kInvalidEntryId)
            return technical_translation_error(Status::UnsupportedSourceShape,
                                               mapping, state.nested);
        if (state.source == kInvalidEntryId)
            return technical_translation_error(Status::UnsupportedSourceShape,
                                               mapping, selected);
        const Entry& member = source.entry(state.source);
        if (any(member.flags, EntryFlags::Unreadable | EntryFlags::Truncated)
            || (member.origin.block != kInvalidBlockId
                && member.origin.block >= source.block_count()))
            return technical_translation_error(Status::InvalidSourceValue,
                                               mapping, state.source);
        if (state.duplicate || member.origin.block != anchor.origin.block)
            return technical_translation_error(Status::AmbiguousSource, mapping,
                                               state.source);
        if (any(member.flags, EntryFlags::Deleted) != deleting)
            return technical_translation_error(Status::UnsupportedSourceShape,
                                               mapping, state.source);
        if (!deleting) {
            const auto parsed = parse_print_resolution(source, member.value,
                                                       description.rational,
                                                       options, &total_text,
                                                       &state.desired);
            if (parsed != Status::Ok)
                return technical_translation_error(parsed, mapping,
                                                   state.source);
            if (state.active_count)
                state.first_equal
                    = print_resolution_equal(source.entry(state.first_active),
                                             state.desired);
        }
        existing |= state.active_count != 0U || state.dirty_delete;
        const bool equal = deleting
                               ? !state.active_count && state.dirty_delete
                               : state.active_count == 1U && state.first_equal;
        if (!equal && conflict == fields.size())
            conflict = i;
    }
    result.source_properties = static_cast<uint32_t>(fields.size());
    if (existing && options.conflict_policy == Policy::PreserveExisting) {
        result.groups_preserved = 1U;
        *out_store              = source;
        return result;
    }
    if (conflict == fields.size()) {
        result.groups_unchanged = 1U;
        *out_store              = source;
        return result;
    }
    if (existing && options.conflict_policy == Policy::FailOnConflict)
        return technical_translation_error(
            Status::NativeConflict,
            kPrintResolutionDescriptors[conflict].mapping,
            fields[conflict].source);

    // Count native updates, duplicate retirement and tombstone reuse before
    // allocating edit storage. A deletion with no native entry needs a marker.
    uint32_t operations = 0U;
    uint32_t additions  = 0U;
    for (const auto& state : fields) {
        if (state.active_count) {
            operations += state.active_count
                          - static_cast<uint32_t>(state.first_equal);
        } else if (!deleting || !state.dirty_delete) {
            ++operations;
            if (!deleting || state.clean_delete == kInvalidEntryId)
                ++additions;
        }
    }
    if (additions > options.max_added_entries
        || source.entries().size() > static_cast<size_t>(kInvalidEntryId)
        || static_cast<size_t>(additions) > static_cast<size_t>(kInvalidEntryId)
                                                - source.entries().size()) {
        result.status = Status::EntryLimitExceeded;
        return result;
    }
    if (operations > options.max_operations) {
        result.status = Status::OperationLimitExceeded;
        return result;
    }

    MetaEdit edit;
    edit.reserve_ops(operations);
    for (EntryId id = 0U; id < source.entries().size(); ++id) {
        const Entry& entry = source.entry(id);
        uint8_t field      = 0U;
        if (!print_resolution_native_member(source, entry, &field)
            || any(entry.flags, EntryFlags::Deleted)) {
            continue;
        }
        const auto& state = fields[field];
        if (deleting || id != state.first_active) {
            edit.tombstone(id);
            ++result.entries_removed;
        } else if (!state.first_equal) {
            edit.set_value(id, state.desired, WireType {}, 0U);
            ++result.entries_updated;
        }
    }
    for (uint8_t i = 0U; i < fields.size(); ++i) {
        const auto& state = fields[i];
        if (state.active_count || (deleting && state.dirty_delete))
            continue;
        if (deleting && state.clean_delete != kInvalidEntryId) {
            edit.tombstone(state.clean_delete);
            ++result.entries_updated;
        } else {
            if (!append_print_resolution_entry(&edit, source, state, i,
                                               deleting))
                return technical_translation_error(Status::InternalError);
            ++result.entries_added;
        }
    }
    if (edit.ops().size() != operations || edit.arena().limit_exceeded()
        || result.entries_added != additions
        || result.entries_added + result.entries_updated
                   + result.entries_removed
               != operations) {
        return technical_translation_error(Status::InternalError);
    }
    MetaStore candidate = commit(source, std::span<const MetaEdit>(&edit, 1U));
    if (candidate.resource_limit_exceeded()) {
        return technical_translation_error(Status::InternalError);
    }
    *out_store               = std::move(candidate);
    result.groups_translated = 1U;
    return result;
}

MetadataTechnicalTranslationResult
translate_xmp_camera_text_metadata(
    const MetaStore& source,
    const MetadataCameraTextTranslationOptions& options, MetaStore* out_store)
{
    using Status = MetadataTechnicalTranslationStatus;
    using Mode   = MetadataTechnicalTranslationSourceMode;
    using Policy = MetadataTechnicalTranslationConflictPolicy;
    if (!out_store)
        return technical_translation_error(Status::NullOutput);
    if (!source.is_finalized())
        return technical_translation_error(Status::SourceNotFinalized);
    if ((options.source_mode != Mode::DirtyOnly
         && options.source_mode != Mode::All)
        || (options.conflict_policy != Policy::PreserveExisting
            && options.conflict_policy != Policy::FailOnConflict
            && options.conflict_policy != Policy::ReplaceExisting)
        || options.max_added_entries == 0U
        || options.max_added_entries
               > kMetadataCameraTextTranslationMaxAddedEntries
        || options.max_operations == 0U
        || options.max_operations > kMetadataTechnicalTranslationMaxOperations
        || options.max_text_bytes_per_property == 0U
        || options.max_text_bytes_per_property
               > kMetadataTechnicalTranslationMaxTextBytesPerProperty
        || options.max_total_text_bytes == 0U
        || options.max_total_text_bytes
               > kMetadataCameraTextTranslationMaxTotalTextBytes
        || (!options.spectral_sensitivity_to_exif
            && !options.camera_owner_name_to_exif
            && !options.body_serial_number_to_exif && !options.lens_make_to_exif
            && !options.lens_model_to_exif
            && !options.lens_serial_number_to_exif))
        return technical_translation_error(Status::InvalidOptions);

    struct Mapping final {
        bool enabled;
        std::string_view path;
        NativeTechnicalField field;
        MetadataTechnicalTranslationMapping mapping;
    };
    const std::array<Mapping, 6> mappings = { {
        { options.spectral_sensitivity_to_exif, "SpectralSensitivity",
          NativeTechnicalField::ExifSpectralSensitivity,
          MetadataTechnicalTranslationMapping::XmpSpectralSensitivity },
        { options.camera_owner_name_to_exif, "CameraOwnerName",
          NativeTechnicalField::ExifCameraOwnerName,
          MetadataTechnicalTranslationMapping::XmpCameraOwnerName },
        { options.body_serial_number_to_exif, "BodySerialNumber",
          NativeTechnicalField::ExifBodySerialNumber,
          MetadataTechnicalTranslationMapping::XmpBodySerialNumber },
        { options.lens_make_to_exif, "LensMake",
          NativeTechnicalField::ExifLensMake,
          MetadataTechnicalTranslationMapping::XmpLensMake },
        { options.lens_model_to_exif, "LensModel",
          NativeTechnicalField::ExifLensModel,
          MetadataTechnicalTranslationMapping::XmpLensModel },
        { options.lens_serial_number_to_exif, "LensSerialNumber",
          NativeTechnicalField::ExifLensSerialNumber,
          MetadataTechnicalTranslationMapping::XmpLensSerialNumber },
    } };
    std::array<TechnicalPlannedGroup, 6> groups {};
    size_t group_count        = 0U;
    uint64_t total_text_bytes = 0U;
    MetadataTechnicalTranslationResult result;
    for (const Mapping& mapping : mappings) {
        if (!mapping.enabled)
            continue;
        SourceProperty property;
        for (EntryId id = 0U; id < source.entries().size(); ++id) {
            const Entry& entry = source.entry(id);
            if (entry.key.kind != MetaKeyKind::XmpProperty)
                continue;
            const auto ns = arena_text(source.arena(),
                                       entry.key.data.xmp_property.schema_ns);
            if (ns != kXmpNsExif
                && (mapping.field
                        == NativeTechnicalField::ExifSpectralSensitivity
                    || ns != "http://cipa.jp/exif/1.0/"))
                continue;
            const bool dirty   = any(entry.flags, EntryFlags::Dirty);
            const bool deleted = any(entry.flags, EntryFlags::Deleted);
            if ((!dirty && options.source_mode == Mode::DirtyOnly)
                || (deleted && !dirty))
                continue;
            const auto path
                = arena_text(source.arena(),
                             entry.key.data.xmp_property.property_path);
            if (path != mapping.path) {
                if (path.starts_with(mapping.path)
                    && path.size() > mapping.path.size()
                    && (path[mapping.path.size()] == '['
                        || path[mapping.path.size()] == '/'))
                    return technical_translation_error(
                        Status::UnsupportedSourceShape, mapping.mapping, id);
                continue;
            }
            if (property.found)
                return technical_translation_error(Status::AmbiguousSource,
                                                   mapping.mapping, id);
            property = { true, deleted, id, {} };
            if (deleted)
                continue;
            if (entry.value.kind != MetaValueKind::Text
                || (entry.value.text_encoding != TextEncoding::Ascii
                    && entry.value.text_encoding != TextEncoding::Utf8))
                return technical_translation_error(Status::InvalidSourceValue,
                                                   mapping.mapping, id);
            property.text = arena_text(source.arena(), entry.value.data.span);
            if (property.text.empty())
                return technical_translation_error(Status::InvalidSourceValue,
                                                   mapping.mapping, id);
            if (property.text.size() > options.max_text_bytes_per_property)
                return technical_translation_error(Status::ValueTooLong,
                                                   mapping.mapping, id);
            if (property.text.size() > options.max_total_text_bytes
                || total_text_bytes
                       > options.max_total_text_bytes - property.text.size())
                return technical_translation_error(Status::SourceLimitExceeded,
                                                   mapping.mapping, id);
            for (const char c : property.text) {
                const uint8_t byte = static_cast<uint8_t>(c);
                if (byte < 0x20U || byte > 0x7eU)
                    return technical_translation_error(Status::NonAsciiSource,
                                                       mapping.mapping, id);
            }
            total_text_bytes += property.text.size();
        }
        if (property.found) {
            ++result.source_properties;
            groups[group_count++]
                = make_technical_text_group(mapping.mapping, mapping.field,
                                            property.entry_id, property.text,
                                            property.deleted);
        }
    }
    return apply_technical_groups(source, std::span(groups.data(), group_count),
                                  options.conflict_policy,
                                  options.max_added_entries,
                                  options.max_operations, result, out_store);
}

const char*
metadata_technical_translation_status_name(
    MetadataTechnicalTranslationStatus status) noexcept
{
    switch (status) {
    case MetadataTechnicalTranslationStatus::UnsupportedSourceShape:
        return "unsupported_source_shape";
    case MetadataTechnicalTranslationStatus::Ok: return "ok";
    case MetadataTechnicalTranslationStatus::NullOutput: return "null_output";
    case MetadataTechnicalTranslationStatus::SourceNotFinalized:
        return "source_not_finalized";
    case MetadataTechnicalTranslationStatus::InvalidOptions:
        return "invalid_options";
    case MetadataTechnicalTranslationStatus::AmbiguousSource:
        return "ambiguous_source";
    case MetadataTechnicalTranslationStatus::InvalidSourceValue:
        return "invalid_source_value";
    case MetadataTechnicalTranslationStatus::InvalidDateTime:
        return "invalid_date_time";
    case MetadataTechnicalTranslationStatus::UnsupportedPrecision:
        return "unsupported_precision";
    case MetadataTechnicalTranslationStatus::NonAsciiSource:
        return "non_ascii_source";
    case MetadataTechnicalTranslationStatus::ValueTooLong:
        return "value_too_long";
    case MetadataTechnicalTranslationStatus::SourceLimitExceeded:
        return "source_limit_exceeded";
    case MetadataTechnicalTranslationStatus::NativeConflict:
        return "native_conflict";
    case MetadataTechnicalTranslationStatus::EntryLimitExceeded:
        return "entry_limit_exceeded";
    case MetadataTechnicalTranslationStatus::OperationLimitExceeded:
        return "operation_limit_exceeded";
    case MetadataTechnicalTranslationStatus::InternalError:
        return "internal_error";
    }
    return "unknown";
}

const char*
metadata_technical_translation_mapping_name(
    MetadataTechnicalTranslationMapping mapping) noexcept
{
    switch (mapping) {
    case MetadataTechnicalTranslationMapping::XmpSpectralSensitivity:
        return "xmp_spectral_sensitivity";
    case MetadataTechnicalTranslationMapping::XmpCameraOwnerName:
        return "xmp_camera_owner_name";
    case MetadataTechnicalTranslationMapping::XmpBodySerialNumber:
        return "xmp_body_serial_number";
    case MetadataTechnicalTranslationMapping::XmpLensMake:
        return "xmp_lens_make";
    case MetadataTechnicalTranslationMapping::XmpLensModel:
        return "xmp_lens_model";
    case MetadataTechnicalTranslationMapping::XmpLensSerialNumber:
        return "xmp_lens_serial_number";
    case MetadataTechnicalTranslationMapping::None: return "none";
    case MetadataTechnicalTranslationMapping::XmpModifyDate:
        return "xmp_modify_date";
    case MetadataTechnicalTranslationMapping::TiffMake: return "tiff_make";
    case MetadataTechnicalTranslationMapping::TiffModel: return "tiff_model";
    case MetadataTechnicalTranslationMapping::XmpCreatorTool:
        return "xmp_creator_tool";
    case MetadataTechnicalTranslationMapping::TiffXResolution:
        return "tiff_x_resolution";
    case MetadataTechnicalTranslationMapping::TiffYResolution:
        return "tiff_y_resolution";
    case MetadataTechnicalTranslationMapping::TiffResolutionUnit:
        return "tiff_resolution_unit";
    }
    return "unknown";
}

}  // namespace openmeta
