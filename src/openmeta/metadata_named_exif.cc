// SPDX-License-Identifier: Apache-2.0

#include "metadata_named_exif_internal.h"
#include "openmeta/metadata_editing.h"

#include "metadata_development_fields_internal.h"
#include "metadata_exif_text_authoring_internal.h"
#include "metadata_learning_fields_internal.h"
#include "metadata_text_fields_internal.h"

#include <array>
#include <charconv>
#include <cstring>
#include <span>

namespace openmeta::detail {
namespace {

    using Status                = MetadataNamedStatus;
    constexpr uint32_t kMissing = kInvalidMetadataCreationFieldIndex;

    // Inserting the first EXIF 3 version must not silently reinterpret an old
    // UNICODE payload without a byte order mark. Retain opaque comments unchanged
    // only if their interpretation does not change.
    bool preserves_comment(const MetaStore& store, uint32_t version) noexcept
    {
        for (const auto& entry : store.entries()) {
            if (!primary_exif_entry(store.arena(), entry, 0x9286U))
                continue;
            if (entry.value.kind != MetaValueKind::Bytes)
                return false;
            const auto bytes = store.arena().span(entry.value.data.span);
            if (bytes.size() != entry.value.count)
                return false;
            constexpr std::string_view unicode("UNICODE\0", 8U);
            if (bytes.size() < unicode.size()
                || std::memcmp(bytes.data(), unicode.data(), unicode.size())
                       != 0)
                continue;
            UserCommentView old_view;
            UserCommentView new_view;
            if (!user_comment_value(store.arena(), entry.value, 0U, entry.flags,
                                    &old_view)
                || !user_comment_value(store.arena(), entry.value, version,
                                       entry.flags, &new_view)
                || old_view.encoding != new_view.encoding)
                return false;
        }
        return true;
    }

    bool companion(const MetaStore* target, uint16_t tag, bool supplied,
                   bool pending_image) noexcept
    {
        if (target
            && !target->find_all(make_exif_tag_key_view("ifd0", tag)).empty())
            return exif_text_companion_present(*target, tag);
        return supplied || pending_image;
    }

    MetadataNamedResult
    check_named_exif_context(const NamedExifRequirements& req,
                             const MetaStore* target, bool pending_image,
                             uint32_t* effective_version) noexcept
    {
        if (req.version_field == kMissing && req.version3 == kMissing
            && req.development == kMissing && req.composite == kMissing
            && req.unicode_comment == kMissing)
            return {};
        uint32_t version = req.version;
        if (target) {
            const auto current = target->find_all(
                make_exif_tag_key_view("exififd", 0x9000U));
            if (!current.empty()) {
                const auto& entry = target->entry(current.front());
                if (current.size() != 1U
                    || any(entry.flags,
                           EntryFlags::Truncated | EntryFlags::Unreadable)
                    || !exif_version_value(target->arena(), entry.value,
                                           0x9000U, &version)
                    || (req.version_field != kMissing
                        && req.version != version)) {
                    const uint32_t field
                        = req.version_field != kMissing ? req.version_field
                          : req.version3 != kMissing    ? req.version3
                          : req.development != kMissing ? req.development
                          : req.composite != kMissing   ? req.composite
                                                        : req.unicode_comment;
                    return { Status::Conflict, field };
                }
            } else if (version >= 300U
                       && !preserves_comment(*target, version)) {
                return { Status::Conflict, req.version_field };
            }
        }
        if (!pending_image || req.version_field != kMissing) {
            if (req.version3 != kMissing && version < 300U) {
                // Preserve the previous diagnostic for an unversioned ASCII field.
                const bool legacy = req.version3_for_legacy_text
                                    && version == 0U;
                return { legacy ? Status::InvalidValue : Status::Conflict,
                         req.version3 };
            }
            if (req.development != kMissing && version != 300U
                && version != 310U)
                return { Status::Conflict, req.development };
            if (req.composite != kMissing && version != 0U && version < 232U)
                return { Status::Conflict, req.composite };
        }
        if (req.artist != kMissing
            && !companion(target, 0x013bU, req.supplies_artist, pending_image))
            return { Status::Conflict, req.artist };
        if (req.software != kMissing
            && !companion(target, 0x0131U, req.supplies_software, pending_image))
            return { Status::Conflict, req.software };
        *effective_version = version;
        return {};
    }
}  // namespace

MetadataNamedResult
check_named_exif_request(const NamedExifRequirements& req,
                         bool pending_image) noexcept
{
    uint32_t version = 0U;
    return check_named_exif_context(req, nullptr, pending_image, &version);
}

MetadataNamedResult
finish_named_exif_request(const NamedExifRequirements& req,
                          const MetaStore& target,
                          std::span<const MetadataAssignment> fields,
                          MetaStore* request) noexcept
{
    uint32_t version  = 0U;
    const auto result = check_named_exif_context(req, &target, false, &version);
    if (!result.ok() || version < 300U || req.version_field != kMissing
        || req.unicode_comment == kMissing)
        return result;
    // The standalone preflight encoded an unversioned comment with a UTF-16
    // BOM. The target supplied EXIF 3, so emit the version's UTF-8 payload.
    if (req.unicode_comment >= fields.size() || !request)
        return { Status::ValidationFailed, req.unicode_comment };
    std::vector<std::byte> bytes;
    encode_exif_user_comment(fields[req.unicode_comment].value, false, version,
                             &bytes);
    MetadataTypedEditingOperation op;
    op.kind        = MetadataEditingOperationKind::Set;
    op.entry.key   = make_exif_tag_key_view("exififd", 0x9286U);
    op.entry.value = make_value_view_bytes(bytes);
    if (!edit_metadata_typed(*request, std::span(&op, 1U), request).ok())
        return { Status::ValidationFailed, req.unicode_comment };
    return {};
}

MetadataNamedStatus
named_exif_words(uint16_t tag, std::string_view text,
                 std::vector<std::byte>* bytes, MetaValueView* value,
                 NamedSubject* geometry) noexcept
{
    // There are five distinct usage codes. The other inputs need at most
    // four words. A single delimiter avoids accepting empty cells.
    std::array<uint16_t, 10> words {};
    uint32_t count = 0U;
    while (!text.empty()) {
        if (count == words.size())
            return Status::OutOfRange;
        const auto split = text.find_first_of(" ,");
        const auto token = text.substr(0U, split);
        if (token.empty())
            return Status::InvalidValue;
        const auto parsed = std::from_chars(token.data(),
                                            token.data() + token.size(),
                                            words[count]);
        if (parsed.ec == std::errc::result_out_of_range)
            return Status::OutOfRange;
        if (parsed.ec != std::errc {}
            || parsed.ptr != token.data() + token.size())
            return Status::InvalidValue;
        ++count;
        if (split == text.npos)
            break;
        text.remove_prefix(split + 1U);
        if (text.empty())
            return Status::InvalidValue;
    }
    if (tag == 0xa40dU) {
        if (count != 1U && count != 2U)
            return Status::InvalidValue;
        if (count == 2U
            && (!development_type_choice(words[0])
                || !development_type_choice(words[1])))
            return Status::OutOfRange;
        const uint16_t code = count == 1U ? words[0]
                                          : static_cast<uint16_t>(
                                                (words[0] << 8U) | words[1]);
        if (!development_type_value_valid(code))
            return Status::OutOfRange;
        *value = make_value_view_u16(code);
        return Status::Ok;
    }
    if (tag == 0x9287U) {
        if (!count || (count & 1U))
            return Status::InvalidValue;
        bytes->reserve(2U + count * 2U);
        bytes->push_back(static_cast<std::byte>(count / 2U));
        bytes->push_back(std::byte { 0 });
        for (uint32_t i = 0U; i < count; ++i) {
            bytes->push_back(static_cast<std::byte>(words[i] & 255U));
            bytes->push_back(static_cast<std::byte>(words[i] >> 8U));
        }
        if (!learning_opt_out_in_bytes_valid(*bytes, true))
            return Status::InvalidValue;
        *value = make_value_view_bytes(*bytes);
        return Status::Ok;
    }
    if (!geometry || (tag != 0x9214U && tag != 0xa214U) || count < 2U
        || count > (tag == 0xa214U ? 2U : 4U))
        return Status::InvalidValue;
    const uint32_t w = count > 2U ? words[2] : 1U;
    const uint32_t h = count > 3U ? words[3] : w;
    if (!w || !h || words[0] < w / 2U || words[1] < h / 2U)
        return Status::OutOfRange;
    geometry->right  = words[0] + w - w / 2U;
    geometry->bottom = words[1] + h - h / 2U;
    const auto raw   = std::as_bytes(std::span(words).first(count));
    bytes->assign(raw.begin(), raw.end());
    *value = make_value_view_array(MetaElementType::U16, *bytes, count);
    return Status::Ok;
}

}  // namespace openmeta::detail
