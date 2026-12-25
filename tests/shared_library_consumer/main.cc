// SPDX-License-Identifier: Apache-2.0

#include <openmeta/build_info.h>
#include <openmeta/exif_tiff_serialize.h>
#include <openmeta/gps_edit.h>
#include <openmeta/host_adoption.h>
#include <openmeta/icc_serialize.h>
#include <openmeta/mapped_file.h>
#include <openmeta/meta_key.h>
#include <openmeta/meta_value.h>
#include <openmeta/metadata_authoring.h>
#include <openmeta/metadata_creation.h>
#include <openmeta/metadata_editing.h>
#include <openmeta/metadata_patch.h>
#include <openmeta/metadata_reconcile.h>
#include <openmeta/metadata_transfer.h>
#include <openmeta/metadata_translation.h>
#include <openmeta/prepared_transfer_handoff.h>
#include <openmeta/simple_meta.h>
#include <openmeta/xmp_dump.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

static bool
bounded_reader_contract_matches()
{
    openmeta::MappedFile file;
    uint64_t observed = 1U;
    if (file.open_with_size(nullptr, 128U, observed)
            != openmeta::MappedFileStatus::OpenFailed
        || observed != 0U) {
        return false;
    }

    // A one-entry TIFF exercises automatic block and directory sizing.
    constexpr std::array<uint8_t, 26> tiff {
        0x49U, 0x49U, 42U, 0U, 8U, 0U, 0U, 0U, 1U, 0U,
        0x0FU, 1U, 2U, 0U, 4U, 0U, 0U, 0U, 'O', 'M',
    };
    openmeta::MetaStore store;
    std::vector<openmeta::ContainerBlockRef> blocks;
    std::vector<openmeta::ExifIfdRef> ifds;
    std::vector<std::byte> payload(128U);
    std::array<uint32_t, 8U> indices {};
    openmeta::SimpleMetaDecodeOptions options;
    options.payload.limits.max_total_decode_work_bytes = 4096U;
    if (!store.check_entry_capacity()) {
        return false;
    }
    const auto result = openmeta::simple_meta_read_growing(
        std::as_bytes(std::span(tiff)), store, blocks, ifds, payload, indices,
        options);
    return result.scan.status == openmeta::ScanStatus::Ok
           && result.exif.status == openmeta::ExifDecodeStatus::Ok
           && result.decode_passes >= 1U && result.decode_passes <= 4U
           && result.decode_work_bytes > 0U && result.decode_work_bytes <= 4096U
           && result.exif.entries_decoded == 1U && store.entries().size() == 1U;
}


static bool
gps_position_contract_matches()
{
    static_assert(openmeta::kGpsPositionEditContractVersion == 1U);
    static_assert(openmeta::kMetadataCreationContractVersion == 3U);
    static_assert(openmeta::kMetadataEditingContractVersion == 3U);
    const auto field = openmeta::make_metadata_creation_angle(
        openmeta::MetadataCreationFieldKind::GpsLatitude, 38.5, 7U);
    if (!field.gps_angle.valid || field.gps_angle.minutes != 30U) {
        return false;
    }
    // Little-endian TIFF with an empty primary directory at offset 8.
    constexpr std::array<uint8_t, 14> input { 0x49U, 0x49U, 42U, 0U, 8U };
    openmeta::GpsPositionEdit edit;
    edit.position        = openmeta::GpsEditAction::Set;
    edit.latitude_deg    = 38.5;
    edit.longitude_deg   = -9.0;
    edit.second_decimals = 7U;
    std::vector<std::byte> output;
    const auto first = openmeta::edit_gps_position(
        std::as_bytes(std::span(input)), edit, &output);
    if (!first.ok() || !first.changed || first.native_added != 5U) {
        return false;
    }
    const auto repeat = openmeta::edit_gps_position(output, edit, &output);
    return repeat.ok() && !repeat.changed && repeat.native_unchanged == 5U
           && std::string_view(openmeta::gps_edit_status_name(repeat.status))
                  == "ok";
}

static bool
descriptive_reconciliation_contract_matches()
{
    constexpr std::string_view dc = "http://purl.org/dc/elements/1.1/";
    const std::array entries {
        openmeta::MetadataAuthoringEntry {
            openmeta::make_xmp_property_key_view(
                dc, "description[@xml:lang=x-default]"),
            openmeta::make_value_view_text("Selected",
                                           openmeta::TextEncoding::Utf8) },
        openmeta::MetadataAuthoringEntry {
            openmeta::make_iptc_dataset_key_view(2U, 120U),
            openmeta::make_value_view_text("Previous",
                                           openmeta::TextEncoding::Utf8) }
    };
    openmeta::MetaStore store;
    if (!openmeta::create_metadata_store(entries, &store).ok())
        return false;
    openmeta::MetadataReconcileOptions options;
    options.enable_exif_bridge = true;
    options.conflict_policy
        = openmeta::MetadataReconcileConflictPolicy::PreferSourceOrder;
    const auto result = openmeta::reconcile_descriptive_metadata(store, options,
                                                                 &store);
    if (openmeta::kMetadataReconcileContractVersion != 1U
        || result.status != openmeta::MetadataReconcileStatus::Ok)
        return false;
    const auto ids = store.find_all(
        openmeta::make_exif_tag_key_view("ifd0", 0x010EU));
    for (openmeta::EntryId id : ids) {
        const auto& entry = store.entry(id);
        if ((entry.flags & openmeta::EntryFlags::Deleted)
            != openmeta::EntryFlags::None)
            continue;
        const auto bytes = store.arena().span(entry.value.data.span);
        if (std::string_view(reinterpret_cast<const char*>(bytes.data()),
                             bytes.size())
            == "Selected")
            return true;
    }
    return false;
}

static bool
primary_icc_removal_contract_matches()
{
    openmeta::MetaStore empty;
    empty.finalize();
    openmeta::PrepareTransferRequest request;
    request.target_format       = openmeta::TransferTargetFormat::Jpeg;
    request.include_exif_app1   = false;
    request.include_xmp_app1    = false;
    request.include_iptc_app13  = false;
    request.remove_existing_icc = true;
    openmeta::PreparedTransferBundle bundle;
    const openmeta::PrepareTransferResult prepared
        = openmeta::prepare_metadata_for_target(empty, request, &bundle);
    if (prepared.status != openmeta::TransferStatus::Ok
        || !bundle.remove_existing_icc || !bundle.blocks.empty())
        return false;
    openmeta::PreparedTransferAdapterView view;
    return openmeta::build_prepared_transfer_adapter_view(bundle, &view).status
           == openmeta::TransferStatus::Unsupported;
}

static bool
native_icc_authoring_contract_matches()
{
    const std::array<uint16_t, 6U> date { 2026U, 11U, 2U, 0U, 0U, 0U };
    const std::array<openmeta::SRational, 3U> illuminant {
        openmeta::SRational { 63190, 65536 },
        openmeta::SRational { 65536, 65536 },
        openmeta::SRational { 54061, 65536 }
    };
    const std::array<std::byte, 9U> tag { std::byte { 't' }, std::byte { 'e' },
                                          std::byte { 'x' }, std::byte { 't' },
                                          std::byte { 0 },   std::byte { 0 },
                                          std::byte { 0 },   std::byte { 0 },
                                          std::byte { 'A' } };
    const std::array entries {
        openmeta::MetadataAuthoringEntry {
            openmeta::make_icc_header_field_key_view(8U),
            openmeta::make_value_view_u32(0x04400000U) },
        openmeta::MetadataAuthoringEntry {
            openmeta::make_icc_header_field_key_view(12U),
            openmeta::make_value_view_u32(0x6D6E7472U) },
        openmeta::MetadataAuthoringEntry {
            openmeta::make_icc_header_field_key_view(16U),
            openmeta::make_value_view_u32(0x52474220U) },
        openmeta::MetadataAuthoringEntry {
            openmeta::make_icc_header_field_key_view(20U),
            openmeta::make_value_view_u32(0x58595A20U) },
        openmeta::MetadataAuthoringEntry {
            openmeta::make_icc_header_field_key_view(24U),
            openmeta::make_value_view_array(openmeta::MetaElementType::U16,
                                            std::as_bytes(std::span(date)),
                                            6U) },
        openmeta::MetadataAuthoringEntry {
            openmeta::make_icc_header_field_key_view(68U),
            openmeta::make_value_view_array(
                openmeta::MetaElementType::SRational,
                std::as_bytes(std::span(illuminant)), 3U) },
        openmeta::MetadataAuthoringEntry {
            openmeta::make_icc_tag_key_view(0x74657374U),
            openmeta::make_value_view_bytes(tag) }
    };
    openmeta::MetaStore store;
    if (!openmeta::create_metadata_store(entries, &store).ok())
        return false;
    const openmeta::MetadataTypedEditingOperation creator {
        openmeta::MetadataEditingOperationKind::Add,
        { openmeta::make_icc_header_field_key_view(80U),
          openmeta::make_value_view_u32(0x54455354U) }
    };
    if (!openmeta::edit_metadata_typed(store, { &creator, 1U }, &store).ok())
        return false;
    const openmeta::IccProfileSerializeResult measured
        = openmeta::serialize_icc_profile(store, {});
    if (measured.status != openmeta::IccProfileSerializeStatus::OutputTruncated
        || measured.needed != 156U)
        return false;
    std::vector<std::byte> profile(static_cast<size_t>(measured.needed));
    if (!openmeta::serialize_icc_profile(store, profile).ok())
        return false;
    const std::array<std::byte, 12U> fixed {
        std::byte { 0 },    std::byte { 0 },    std::byte { 0xF6 },
        std::byte { 0xD6 }, std::byte { 0 },    std::byte { 1 },
        std::byte { 0 },    std::byte { 0 },    std::byte { 0 },
        std::byte { 0 },    std::byte { 0xD3 }, std::byte { 0x2D }
    };
    for (size_t i = 0U; i < fixed.size(); ++i)
        if (profile[68U + i] != fixed[i])
            return false;
    for (size_t i = 84U; i < 100U; ++i)
        if (profile[i] != std::byte { 0 })
            return false;
    return openmeta::kIccProfileSerializeContractVersion == 1U
           && openmeta::kMetadataTypedEditingContractVersion == 4U
           && profile[80U] == std::byte { 'T' }
           && profile[81U] == std::byte { 'E' }
           && profile[82U] == std::byte { 'S' }
           && profile[83U] == std::byte { 'T' };
}

static bool
projection_contract_matches()
{
    using namespace openmeta;
    const auto key = make_exr_attribute_key_view(2U, "aperture");
    if (key.kind != MetaKeyKind::ExrAttribute
        || key.data.exr_attribute.part_index != 2U
        || key.data.exr_attribute.name != "aperture"
        || std::string_view(
               transfer_property_route_name(TransferPropertyRoute::Exr))
               != "exr"
        || std::string_view(
               transfer_omission_reason_name(TransferOmissionReason::Conflict))
               != "conflict")
        return false;
    const std::array entries { MetadataAuthoringEntry {
        key, make_value_view_f32_bits(0x40800000U) } };
    MetaStore store;
    if (!create_metadata_store(entries, &store).ok())
        return false;
    PrepareTransferRequest request;
    request.target_format = TransferTargetFormat::Exr;
    request.exr_mode      = TransferExrMode::Standard;
    request.loss_policy   = TransferLossPolicy::Strict;
    PreparedTransferBundle bundle;
    const auto result = prepare_metadata_for_target(store, request, &bundle);
    return result.status == TransferStatus::Ok
           && result.property_report.omitted == 0U && bundle.blocks.size() == 1U
           && bundle.blocks[0].route == "exr:attribute-typed";
}


static bool
native_iptc_patch_contract_matches()
{
    openmeta::MetadataAuthoringEntry entry;
    entry.key   = openmeta::make_iptc_dataset_key_view(2U, 5U);
    entry.value = openmeta::make_value_view_text("Before",
                                                 openmeta::TextEncoding::Utf8);
    openmeta::MetaStore store;
    if (!openmeta::create_metadata_store({ &entry, 1U }, &store).ok()) {
        return false;
    }
    openmeta::MetadataPatchRequest request;
    request.key      = entry.key;
    request.expected = { openmeta::MetaValueKind::Text,
                         openmeta::MetaElementType::U8,
                         openmeta::TextEncoding::Utf8, 6U };
    openmeta::MetadataPatchPlanOptions options { .plan_id = 2U };
    options.iptc.max_output_bytes = 64U;
    std::array<openmeta::MetadataPatchHandle, 1U> handles;
    openmeta::PreparedMetadataPatchPlan plan;
    const openmeta::MetadataPatchResult prepared
        = openmeta::prepare_metadata_patch_plan(store, { &request, 1U },
                                                options, handles, &plan);
    if (!prepared.ok()
        || prepared.iptc_status != openmeta::IptcIimSerializeStatus::Ok) {
        return false;
    }
    openmeta::PreparedMetadataPatchInstance worker;
    if (!openmeta::create_prepared_metadata_patch_instance(plan, &worker).ok()) {
        return false;
    }
    options.plan_id               = 3U;
    options.iptc.max_output_bytes = 10U;
    const openmeta::MetadataPatchResult limited
        = openmeta::prepare_metadata_patch_plan(store, { &request, 1U },
                                                options, handles, &plan);
    const openmeta::MetadataPatchUpdate update {
        handles[0],
        openmeta::make_value_view_text("After!", openmeta::TextEncoding::Utf8)
    };
    const openmeta::MetadataPatchResult patched
        = openmeta::patch_prepared_metadata_instance(&worker, { &update, 1U });
    const std::span<const std::byte> initial = plan.payload(
        openmeta::MetadataPatchPayload::IptcIim);
    const std::span<const std::byte> changed = worker.payload(
        openmeta::MetadataPatchPayload::IptcIim);
    return openmeta::metadata_patch_contract_version() == 2U
           && limited.code == openmeta::MetadataPatchCode::LimitExceeded
           && limited.iptc_status
                  == openmeta::IptcIimSerializeStatus::LimitExceeded
           && patched.ok() && initial.size() == 11U && changed.size() == 11U
           && std::string_view(reinterpret_cast<const char*>(initial.data()
                                                             + 5U),
                               6U)
                  == "Before"
           && std::string_view(reinterpret_cast<const char*>(changed.data()
                                                             + 5U),
                               6U)
                  == "After!";
}

static bool
tiff_deletion_contract_matches()
{
    openmeta::MetaStore source;
    openmeta::Entry artist;
    artist.key   = openmeta::make_exif_tag_key(source.arena(), "ifd0", 0x013BU);
    artist.value = openmeta::make_text(source.arena(), "Old",
                                       openmeta::TextEncoding::Ascii);
    artist.flags = openmeta::EntryFlags::Dirty | openmeta::EntryFlags::Deleted;
    if (source.add_entry(artist) == openmeta::kInvalidEntryId) {
        return false;
    }
    source.finalize();
    openmeta::PrepareTransferRequest request;
    request.target_format      = openmeta::TransferTargetFormat::Tiff;
    request.include_xmp_app1   = false;
    request.include_icc_app2   = false;
    request.include_iptc_app13 = false;
    openmeta::PreparedTransferBundle bundle;
    if (openmeta::prepare_metadata_for_target(source, request, &bundle).status
            != openmeta::TransferStatus::Ok
        || bundle.tiff_ifd0_removals != std::vector<uint16_t> { 0x013BU }) {
        return false;
    }
    const std::array<std::byte, 26> input {
        std::byte { 'I' }, std::byte { 'I' },  std::byte { 42 },
        std::byte { 0 },   std::byte { 8 },    std::byte { 0 },
        std::byte { 0 },   std::byte { 0 },    std::byte { 1 },
        std::byte { 0 },   std::byte { 0x3b }, std::byte { 1 },
        std::byte { 2 },   std::byte { 0 },    std::byte { 4 },
        std::byte { 0 },   std::byte { 0 },    std::byte { 0 },
        std::byte { 'O' }, std::byte { 'l' },  std::byte { 'd' },
        std::byte { 0 },   std::byte { 0 },    std::byte { 0 },
        std::byte { 0 },   std::byte { 0 },
    };
    const openmeta::TiffEditPlan plan
        = openmeta::plan_prepared_bundle_tiff_edit(input, bundle);
    if (plan.status != openmeta::TransferStatus::Ok) {
        return false;
    }
    std::vector<std::byte> output;
    if (openmeta::apply_prepared_bundle_tiff_edit(input, bundle, plan, &output)
            .status
        != openmeta::TransferStatus::Ok) {
        return false;
    }
    std::array<openmeta::ContainerBlockRef, 8> blocks {};
    std::array<openmeta::ExifIfdRef, 8> ifds {};
    std::array<std::byte, 1024> payload {};
    std::array<uint32_t, 16> scratch {};
    openmeta::MetaStore decoded;
    const openmeta::SimpleMetaResult read
        = openmeta::simple_meta_read(output, decoded, blocks, ifds, payload,
                                     scratch, openmeta::ExifDecodeOptions {},
                                     openmeta::PayloadOptions {});
    decoded.finalize();
    return read.scan.status == openmeta::ScanStatus::Ok
           && read.exif.status == openmeta::ExifDecodeStatus::Ok
           && decoded
                  .find_all(openmeta::make_exif_tag_key_view("ifd0", 0x013BU))
                  .empty();
}

int
main()
{
    const bool tiff_deletion_matches = tiff_deletion_contract_matches();
    std::string line1;
    std::string line2;
    openmeta::format_build_info_lines(&line1, &line2);
    const bool profile_matches = openmeta::host_adoption_profile_matches(
        openmeta::kHostAdoptionProfileV1);
    const bool handoff_contract_matches
        = openmeta::prepared_transfer_handoff_contract_version()
          == openmeta::kPreparedTransferHandoffContractVersion;
    const bool instance_contract_matches
        = openmeta::prepared_transfer_handoff_instance_contract_version()
          == openmeta::kPreparedTransferHandoffInstanceContractVersion;
    openmeta::MetaStore translation_source;
    translation_source.finalize();
    openmeta::MetaStore translated;
    const openmeta::MetadataDateTranslationResult translation
        = openmeta::translate_xmp_creation_dates(
            translation_source, openmeta::MetadataDateTranslationOptions {},
            &translated);
    const bool translation_contract_matches
        = openmeta::kMetadataDateTranslationContractVersion == 3U
          && translation.status == openmeta::MetadataDateTranslationStatus::Ok
          && translated.is_finalized();
    openmeta::MetaStore descriptive_translated;
    const openmeta::MetadataDescriptiveTranslationResult descriptive_translation
        = openmeta::translate_xmp_descriptive_metadata(
            translation_source,
            openmeta::MetadataDescriptiveTranslationOptions {},
            &descriptive_translated);
    const bool descriptive_translation_contract_matches
        = openmeta::kMetadataDescriptiveTranslationContractVersion == 1U
          && descriptive_translation.status
                 == openmeta::MetadataDescriptiveTranslationStatus::Ok
          && descriptive_translated.is_finalized();
    const openmeta::MetadataAuthoringEntry orientation {
        openmeta::make_exif_tag_key_view("ifd0", 0x0112U),
        openmeta::make_value_view_u16(1U),
        openmeta::WireType { openmeta::WireFamily::Tiff, 3U },
        1U,
    };
    const openmeta::MetadataAuthoringEntry location {
        openmeta::make_xmp_property_key_view(
            "http://ns.adobe.com/photoshop/1.0/", "City"),
        openmeta::make_value_view_text("Kyoto", openmeta::TextEncoding::Utf8),
    };
    openmeta::MetaStore location_source;
    const auto location_authored = openmeta::create_metadata_store(
        std::span<const openmeta::MetadataAuthoringEntry>(&location, 1U),
        &location_source);
    openmeta::MetaStore location_translated;
    const auto location_translation = openmeta::translate_xmp_location_metadata(
        location_source, openmeta::MetadataLocationTranslationOptions {},
        &location_translated);
    const bool location_contract_matches
        = location_authored.ok()
          && openmeta::kMetadataLocationTranslationContractVersion == 1U
          && location_translation.status
                 == openmeta::MetadataDescriptiveTranslationStatus::Ok
          && location_translation.entries_added == 1U
          && location_translated.is_finalized();
    const openmeta::MetadataAuthoringEntry editorial {
        openmeta::make_xmp_property_key_view(
            "http://ns.adobe.com/photoshop/1.0/", "Headline"),
        openmeta::make_value_view_text("Garden opens",
                                       openmeta::TextEncoding::Utf8),
    };
    openmeta::MetaStore editorial_source;
    const auto editorial_authored = openmeta::create_metadata_store(
        std::span<const openmeta::MetadataAuthoringEntry>(&editorial, 1U),
        &editorial_source);
    openmeta::MetaStore editorial_translated;
    const auto editorial_translation
        = openmeta::translate_xmp_editorial_metadata(
            editorial_source, openmeta::MetadataEditorialTranslationOptions {},
            &editorial_translated);
    const bool editorial_contract_matches
        = editorial_authored.ok()
          && openmeta::kMetadataEditorialTranslationContractVersion == 1U
          && editorial_translation.status
                 == openmeta::MetadataDescriptiveTranslationStatus::Ok
          && editorial_translation.entries_added == 1U
          && editorial_translated.is_finalized();
    const openmeta::MetadataAuthoringEntry iptc {
        openmeta::make_xmp_property_key_view(
            "http://ns.adobe.com/photoshop/1.0/", "Urgency"),
        openmeta::make_value_view_u8(5U),
    };
    openmeta::MetaStore iptc_source;
    const auto iptc_authored = openmeta::create_metadata_store(
        std::span<const openmeta::MetadataAuthoringEntry>(&iptc, 1U),
        &iptc_source);
    openmeta::MetaStore iptc_translated;
    const auto iptc_translation = openmeta::translate_xmp_iptc_metadata(
        iptc_source, openmeta::MetadataIptcTranslationOptions {},
        &iptc_translated);
    const bool iptc_contract_matches
        = iptc_authored.ok()
          && openmeta::kMetadataIptcTranslationContractVersion == 1U
          && iptc_translation.status
                 == openmeta::MetadataDescriptiveTranslationStatus::Ok
          && iptc_translation.entries_added == 1U
          && iptc_translated.is_finalized();
    const openmeta::MetadataAuthoringEntry native_title {
        openmeta::make_iptc_dataset_key_view(2U, 5U),
        openmeta::make_value_view_text("Native title",
                                       openmeta::TextEncoding::Ascii),
    };
    openmeta::MetaStore native_title_source;
    const auto native_title_authored = openmeta::create_metadata_store(
        std::span<const openmeta::MetadataAuthoringEntry>(&native_title, 1U),
        &native_title_source);
    openmeta::MetaStore native_title_translated;
    const auto native_title_translation
        = openmeta::translate_iptc_to_xmp(native_title_source,
                                          openmeta::MetadataIptcToXmpOptions {},
                                          &native_title_translated);
    const bool native_title_contract_matches
        = native_title_authored.ok()
          && openmeta::kMetadataIptcToXmpContractVersion == 1U
          && native_title_translation.status
                 == openmeta::MetadataIptcToXmpStatus::Ok
          && native_title_translation.entries_added == 1U
          && native_title_translated.is_finalized();
    const openmeta::MetadataAuthoringEntry native_date {
        openmeta::make_iptc_dataset_key_view(2U, 55U),
        openmeta::make_value_view_text("20261000",
                                       openmeta::TextEncoding::Ascii),
    };
    openmeta::MetaStore native_date_source;
    const auto native_date_authored = openmeta::create_metadata_store(
        std::span<const openmeta::MetadataAuthoringEntry>(&native_date, 1U),
        &native_date_source);
    openmeta::MetaStore native_date_translated;
    const auto native_date_translation = openmeta::translate_iptc_dates_to_xmp(
        native_date_source, openmeta::MetadataIptcDateToXmpOptions {},
        &native_date_translated);
    const bool native_date_contract_matches
        = native_date_authored.ok()
          && openmeta::kMetadataIptcDateToXmpContractVersion == 1U
          && native_date_translation.status
                 == openmeta::MetadataIptcDateToXmpStatus::Ok
          && native_date_translation.entries_added == 1U
          && native_date_translated.is_finalized();
    openmeta::MetaStore authored;
    const openmeta::MetadataAuthoringEntry gps {
        openmeta::make_xmp_property_key_view("http://ns.adobe.com/exif/1.0/",
                                             "GPSLatitude"),
        openmeta::make_value_view_text("35,48.125N",
                                       openmeta::TextEncoding::Utf8),
    };
    openmeta::MetaStore gps_source;
    const auto gps_authored = openmeta::create_metadata_store(
        std::span<const openmeta::MetadataAuthoringEntry>(&gps, 1U),
        &gps_source);
    openmeta::MetaStore gps_translated;
    const auto gps_translation = openmeta::translate_xmp_gps_metadata(
        gps_source, openmeta::MetadataGpsTranslationOptions {},
        &gps_translated);
    const bool gps_contract_matches
        = gps_authored.ok()
          && openmeta::kMetadataGpsTranslationContractVersion == 2U
          && gps_translation.status
                 == openmeta::MetadataGpsTranslationStatus::Ok
          && gps_translation.entries_added == 3U
          && gps_translated.is_finalized();
    const openmeta::MetadataAuthoringEntry structured_location {
        openmeta::make_xmp_property_key_view(
            "http://iptc.org/std/Iptc4xmpExt/2008-02-29/",
            "LocationShown[1]/City"),
        openmeta::make_value_view_text("Kyoto", openmeta::TextEncoding::Utf8),
    };
    openmeta::MetaStore structured_location_source;
    const auto structured_location_authored = openmeta::create_metadata_store(
        std::span<const openmeta::MetadataAuthoringEntry>(&structured_location,
                                                          1U),
        &structured_location_source);
    openmeta::MetaStore structured_location_translated;
    const auto structured_location_result
        = openmeta::translate_xmp_structured_location_metadata(
            structured_location_source,
            openmeta::MetadataStructuredLocationTranslationOptions {},
            &structured_location_translated);
    const bool structured_location_contract_matches
        = structured_location_authored.ok()
          && openmeta::kMetadataStructuredLocationTranslationContractVersion
                 == 1U
          && structured_location_result.status
                 == openmeta::MetadataDescriptiveTranslationStatus::Ok
          && structured_location_result.entries_added == 2U
          && structured_location_translated.is_finalized();
    const openmeta::MetadataAuthoringEntry navigation_timestamp {
        openmeta::make_xmp_property_key_view("http://ns.adobe.com/exif/1.0/",
                                             "GPSTimeStamp"),
        openmeta::make_value_view_text("2024-03-01T00:30:12.125+01:00",
                                       openmeta::TextEncoding::Utf8),
    };
    openmeta::MetaStore navigation_source;
    const auto navigation_authored = openmeta::create_metadata_store(
        std::span<const openmeta::MetadataAuthoringEntry>(&navigation_timestamp,
                                                          1U),
        &navigation_source);
    openmeta::MetaStore navigation_translated;
    const auto navigation_result
        = openmeta::translate_xmp_gps_navigation_metadata(
            navigation_source,
            openmeta::MetadataGpsNavigationTranslationOptions {},
            &navigation_translated);
    const bool navigation_contract_matches
        = navigation_authored.ok()
          && openmeta::kMetadataGpsNavigationTranslationContractVersion == 2U
          && navigation_result.status
                 == openmeta::MetadataGpsTranslationStatus::Ok
          && navigation_result.entries_added == 3U
          && navigation_translated.is_finalized();
    const openmeta::MetadataAuthoringEntry destination_latitude {
        openmeta::make_xmp_property_key_view("http://ns.adobe.com/exif/1.0/",
                                             "GPSDestLatitude"),
        openmeta::make_value_view_text("35,48.125S",
                                       openmeta::TextEncoding::Utf8),
    };
    openmeta::MetaStore destination_source;
    const auto destination_authored = openmeta::create_metadata_store(
        std::span<const openmeta::MetadataAuthoringEntry>(&destination_latitude,
                                                          1U),
        &destination_source);
    openmeta::MetaStore destination_translated;
    const auto destination_result
        = openmeta::translate_xmp_gps_destination_metadata(
            destination_source,
            openmeta::MetadataGpsDestinationTranslationOptions {},
            &destination_translated);
    const bool destination_contract_matches
        = destination_authored.ok()
          && openmeta::kMetadataGpsDestinationTranslationContractVersion == 2U
          && destination_result.status
                 == openmeta::MetadataGpsTranslationStatus::Ok
          && destination_result.entries_added == 3U
          && destination_translated.is_finalized();
    const openmeta::MetadataAuthoringEntry quality_dop {
        openmeta::make_xmp_property_key_view("http://ns.adobe.com/exif/1.0/",
                                             "GPSDOP"),
        openmeta::make_value_view_text("7/3", openmeta::TextEncoding::Utf8),
    };
    openmeta::MetaStore quality_source;
    const auto quality_authored = openmeta::create_metadata_store(
        std::span<const openmeta::MetadataAuthoringEntry>(&quality_dop, 1U),
        &quality_source);
    openmeta::MetaStore quality_translated;
    const auto quality_result = openmeta::translate_xmp_gps_quality_metadata(
        quality_source, openmeta::MetadataGpsQualityTranslationOptions {},
        &quality_translated);
    const bool quality_contract_matches
        = quality_authored.ok()
          && openmeta::kMetadataGpsQualityTranslationContractVersion == 2U
          && quality_result.status == openmeta::MetadataGpsTranslationStatus::Ok
          && quality_result.entries_added == 2U
          && quality_translated.is_finalized();
    const openmeta::MetadataAuthoringEntry gps_text_method {
        openmeta::make_xmp_property_key_view("http://ns.adobe.com/exif/1.0/",
                                             "GPSProcessingMethod"),
        openmeta::make_value_view_text("GPS", openmeta::TextEncoding::Utf8),
    };
    openmeta::MetaStore gps_text_source;
    const auto gps_text_authored = openmeta::create_metadata_store(
        std::span<const openmeta::MetadataAuthoringEntry>(&gps_text_method, 1U),
        &gps_text_source);
    openmeta::MetaStore gps_text_translated;
    const auto gps_text_result = openmeta::translate_xmp_gps_text_metadata(
        gps_text_source, openmeta::MetadataGpsTextTranslationOptions {},
        &gps_text_translated);
    const bool gps_text_contract_matches
        = gps_text_authored.ok()
          && openmeta::kMetadataGpsTextTranslationContractVersion == 2U
          && gps_text_result.status
                 == openmeta::MetadataGpsTranslationStatus::Ok
          && gps_text_result.entries_added == 2U
          && gps_text_translated.is_finalized();
    const openmeta::MetadataAuthoringEntry setting_entry {
        openmeta::make_xmp_property_key_view("http://ns.adobe.com/exif/1.0/",
                                             "WhiteBalance"),
        openmeta::make_value_view_text("Manual", openmeta::TextEncoding::Utf8),
    };
    openmeta::MetaStore setting_source;
    const auto setting_authored
        = openmeta::create_metadata_store(std::span(&setting_entry, 1U),
                                          &setting_source);
    openmeta::MetaStore setting_output;
    const auto setting_result
        = openmeta::translate_xmp_capture_settings_metadata(setting_source, {},
                                                            &setting_output);
    const bool setting_contract_matches
        = setting_authored.ok()
          && setting_result.status
                 == openmeta::MetadataCaptureTranslationStatus::Ok
          && setting_result.entries_added == 1U;
    const openmeta::MetadataAuthoringEntry location_entry {
        openmeta::make_xmp_property_key_view(
            "http://ns.adobe.com/photoshop/1.0/", "City"),
        openmeta::make_value_view_text("Kyoto", openmeta::TextEncoding::Utf8),
    };
    openmeta::MetaStore location_creation_source;
    const auto location_creation_authored
        = openmeta::create_metadata_store(std::span(&location_entry, 1U),
                                          &location_creation_source);
    openmeta::MetadataLocationCreationTranslationOptions location_options;
    location_options.location_kind
        = openmeta::MetadataStructuredLocationKind::Shown;
    location_options.location_index = 1U;
    openmeta::MetaStore location_output;
    const auto location_result
        = openmeta::translate_xmp_location_to_structured_metadata(
            location_creation_source, location_options, &location_output);
    const bool location_creation_contract_matches
        = location_creation_authored.ok()
          && location_result.status
                 == openmeta::MetadataDescriptiveTranslationStatus::Ok
          && location_result.entries_added == 1U;
    const openmeta::MetadataAuthoringEntry capture_rational_entry {
        openmeta::make_xmp_property_key_view("http://ns.adobe.com/exif/1.0/",
                                             "SubjectDistance"),
        openmeta::make_value_view_text("Infinity",
                                       openmeta::TextEncoding::Ascii),
    };
    openmeta::MetaStore capture_rational_source;
    const auto capture_rational_authored = openmeta::create_metadata_store(
        std::span(&capture_rational_entry, 1U), &capture_rational_source);
    openmeta::MetaStore capture_rational_output;
    const auto capture_rational_result
        = openmeta::translate_xmp_capture_rational_metadata(
            capture_rational_source, {}, &capture_rational_output);
    const bool capture_rational_contract_matches
        = openmeta::kMetadataCaptureAdditionalTranslationContractVersion == 2U
          && openmeta::kMetadataEnvironmentTranslationContractVersion == 2U
          && openmeta::kMetadataCaptureRationalTranslationContractVersion == 2U
          && capture_rational_authored.ok()
          && capture_rational_result.status
                 == openmeta::MetadataCaptureTranslationStatus::Ok
          && capture_rational_result.entries_added == 1U;
    const openmeta::MetadataAuthoringEntry flash_entry {
        openmeta::make_xmp_property_key_view("http://ns.adobe.com/exif/1.0/",
                                             "Flash"),
        openmeta::make_value_view_text("95", openmeta::TextEncoding::Ascii),
    };
    openmeta::MetaStore flash_source;
    const auto flash_authored
        = openmeta::create_metadata_store(std::span(&flash_entry, 1U),
                                          &flash_source);
    openmeta::MetaStore flash_output;
    const auto flash_result
        = openmeta::translate_xmp_flash_metadata(flash_source, {},
                                                 &flash_output);
    const bool flash_contract_matches
        = flash_authored.ok()
          && flash_result.status
                 == openmeta::MetadataCaptureTranslationStatus::Ok
          && flash_result.entries_added == 1U;
    const openmeta::MetadataAuthoringEntry light_source_entry {
        openmeta::make_xmp_property_key_view("http://ns.adobe.com/exif/1.0/",
                                             "LightSource"),
        openmeta::make_value_view_text("25", openmeta::TextEncoding::Ascii),
    };
    openmeta::MetaStore light_source_source;
    const auto light_source_authored
        = openmeta::create_metadata_store(std::span(&light_source_entry, 1U),
                                          &light_source_source);
    openmeta::MetaStore light_source_output;
    const auto light_source_result
        = openmeta::translate_xmp_light_source_metadata(light_source_source, {},
                                                        &light_source_output);
    const bool light_source_contract_matches
        = light_source_authored.ok()
          && light_source_result.status
                 == openmeta::MetadataCaptureTranslationStatus::Ok
          && light_source_result.entries_added == 1U;
    const std::array<openmeta::MetadataAuthoringEntry, 3> sensitivity_entries
        = { {
            { openmeta::make_xmp_property_key_view("http://cipa.jp/exif/1.0/",
                                                   "PhotographicSensitivity"),
              openmeta::make_value_view_text("65535",
                                             openmeta::TextEncoding::Ascii) },
            { openmeta::make_xmp_property_key_view("http://cipa.jp/exif/1.0/",
                                                   "SensitivityType"),
              openmeta::make_value_view_text("3",
                                             openmeta::TextEncoding::Ascii) },
            { openmeta::make_xmp_property_key_view("http://cipa.jp/exif/1.0/",
                                                   "ISOSpeed"),
              openmeta::make_value_view_text("102400",
                                             openmeta::TextEncoding::Ascii) },
        } };
    openmeta::MetaStore sensitivity_source;
    const auto sensitivity_authored
        = openmeta::create_metadata_store(sensitivity_entries,
                                          &sensitivity_source);
    const auto sensitivity_result
        = openmeta::translate_xmp_sensitivity_metadata(sensitivity_source, {},
                                                       &sensitivity_source);
    const bool sensitivity_contract_matches
        = sensitivity_authored.ok()
          && sensitivity_result.status
                 == openmeta::MetadataCaptureTranslationStatus::Ok
          && sensitivity_result.entries_added == 7U
          && sensitivity_result.groups_translated == 1U;
    const std::array<openmeta::MetadataAuthoringEntry, 6> camera_text_entries
        = { {
            { openmeta::make_xmp_property_key_view(
                  "http://ns.adobe.com/exif/1.0/", "SpectralSensitivity"),
              openmeta::make_value_view_text("ASCII 001",
                                             openmeta::TextEncoding::Utf8) },
            { openmeta::make_xmp_property_key_view("http://cipa.jp/exif/1.0/",
                                                   "CameraOwnerName"),
              openmeta::make_value_view_text("ASCII 001",
                                             openmeta::TextEncoding::Utf8) },
            { openmeta::make_xmp_property_key_view("http://cipa.jp/exif/1.0/",
                                                   "BodySerialNumber"),
              openmeta::make_value_view_text("ASCII 001",
                                             openmeta::TextEncoding::Utf8) },
            { openmeta::make_xmp_property_key_view("http://cipa.jp/exif/1.0/",
                                                   "LensMake"),
              openmeta::make_value_view_text("ASCII 001",
                                             openmeta::TextEncoding::Utf8) },
            { openmeta::make_xmp_property_key_view("http://cipa.jp/exif/1.0/",
                                                   "LensModel"),
              openmeta::make_value_view_text("ASCII 001",
                                             openmeta::TextEncoding::Utf8) },
            { openmeta::make_xmp_property_key_view("http://cipa.jp/exif/1.0/",
                                                   "LensSerialNumber"),
              openmeta::make_value_view_text("ASCII 001",
                                             openmeta::TextEncoding::Utf8) },
        } };
    openmeta::MetaStore camera_text_source;
    const auto camera_text_authored
        = openmeta::create_metadata_store(camera_text_entries,
                                          &camera_text_source);
    const auto camera_text_result
        = openmeta::translate_xmp_camera_text_metadata(camera_text_source, {},
                                                       &camera_text_source);
    const bool camera_text_contract_matches
        = camera_text_authored.ok()
          && camera_text_result.status
                 == openmeta::MetadataTechnicalTranslationStatus::Ok
          && camera_text_result.entries_added == 6U
          && camera_text_result.groups_translated == 6U;
    const std::array<openmeta::MetadataAuthoringEntry, 5> apex_entries = { {
        { openmeta::make_xmp_property_key_view("http://ns.adobe.com/exif/1.0/",
                                               "ShutterSpeedValue"),
          openmeta::make_value_view_text("-7/3",
                                         openmeta::TextEncoding::Ascii) },
        { openmeta::make_xmp_property_key_view("http://ns.adobe.com/exif/1.0/",
                                               "ApertureValue"),
          openmeta::make_value_view_text("0", openmeta::TextEncoding::Ascii) },
        { openmeta::make_xmp_property_key_view("http://ns.adobe.com/exif/1.0/",
                                               "BrightnessValue"),
          openmeta::make_value_view_text("-0.5",
                                         openmeta::TextEncoding::Ascii) },
        { openmeta::make_xmp_property_key_view("http://ns.adobe.com/exif/1.0/",
                                               "ExposureBiasValue"),
          openmeta::make_value_view_text("1/3", openmeta::TextEncoding::Ascii) },
        { openmeta::make_xmp_property_key_view("http://ns.adobe.com/exif/1.0/",
                                               "MaxApertureValue"),
          openmeta::make_value_view_text("4294967295/2",
                                         openmeta::TextEncoding::Ascii) },
    } };
    openmeta::MetaStore apex_source;
    const auto apex_authored = openmeta::create_metadata_store(apex_entries,
                                                               &apex_source);
    const auto apex_result
        = openmeta::translate_xmp_apex_metadata(apex_source, {}, &apex_source);
    const bool apex_contract_matches
        = apex_authored.ok()
          && openmeta::kMetadataApexTranslationContractVersion == 2U
          && apex_result.status
                 == openmeta::MetadataCaptureTranslationStatus::Ok
          && apex_result.entries_added == 5U
          && apex_result.groups_translated == 5U
          && openmeta::validate_store(apex_source).ok();
    constexpr std::array<uint16_t, 4> subject_area = { 0U, 65535U, 12U, 34U };
    const std::array<openmeta::MetadataAuthoringEntry, 5> spatial_entries = { {
        { openmeta::make_xmp_property_key_view("http://ns.adobe.com/exif/1.0/",
                                               "FocalPlaneXResolution"),
          openmeta::make_value_view_text("10000/3",
                                         openmeta::TextEncoding::Ascii) },
        { openmeta::make_xmp_property_key_view("http://ns.adobe.com/exif/1.0/",
                                               "FocalPlaneYResolution"),
          openmeta::make_value_view_text("2500",
                                         openmeta::TextEncoding::Ascii) },
        { openmeta::make_xmp_property_key_view("http://ns.adobe.com/exif/1.0/",
                                               "FocalPlaneResolutionUnit"),
          openmeta::make_value_view_text("cm", openmeta::TextEncoding::Ascii) },
        { openmeta::make_xmp_property_key_view("http://ns.adobe.com/exif/1.0/",
                                               "SubjectArea"),
          openmeta::make_value_view_array(openmeta::MetaElementType::U16,
                                          std::as_bytes(std::span(subject_area)),
                                          4U) },
        { openmeta::make_xmp_property_key_view("http://ns.adobe.com/exif/1.0/",
                                               "SubjectLocation"),
          openmeta::make_value_view_array(
              openmeta::MetaElementType::U16,
              std::as_bytes(std::span(subject_area.data(), 2U)), 2U) },
    } };
    openmeta::MetaStore spatial_source;
    const auto spatial_authored
        = openmeta::create_metadata_store(spatial_entries, &spatial_source);
    const auto spatial_result
        = openmeta::translate_xmp_capture_spatial_metadata(spatial_source, {},
                                                           &spatial_source);
    const bool spatial_contract_matches
        = spatial_authored.ok()
          && openmeta::kMetadataCaptureSpatialTranslationContractVersion == 2U
          && spatial_result.status
                 == openmeta::MetadataCaptureTranslationStatus::Ok
          && spatial_result.entries_added == 5U
          && spatial_result.groups_translated == 3U
          && openmeta::validate_store(spatial_source).ok();
    const std::array<openmeta::MetadataAuthoringEntry, 6> capture_sync_entries
        = { {
            { openmeta::make_exif_tag_key_view("exififd", 0x829dU),
              openmeta::make_value_view_urational(17U, 6U) },
            { openmeta::make_exif_tag_key_view("exififd", 0x920aU),
              openmeta::make_value_view_urational(50U, 3U) },
            { openmeta::make_exif_tag_key_view("exififd", 0xa404U),
              openmeta::make_value_view_urational(1U, 3U) },
            { openmeta::make_exif_tag_key_view("exififd", 0x8827U),
              openmeta::make_value_view_u16(400U) },
            { openmeta::make_exif_tag_key_view("exififd", 0x8830U),
              openmeta::make_value_view_u16(0U) },
            { openmeta::make_xmp_property_key_view(
                  "http://ns.adobe.com/exif/1.0/", "ISO"),
              openmeta::make_value_view_text("100",
                                             openmeta::TextEncoding::Ascii) },
        } };
    openmeta::MetaStore capture_sync_source;
    const auto capture_sync_authored
        = openmeta::create_metadata_store(capture_sync_entries,
                                          &capture_sync_source);
    openmeta::XmpPortableOptions capture_sync_options;
    capture_sync_options.include_existing_xmp = true;
    capture_sync_options.conflict_policy
        = openmeta::XmpConflictPolicy::ExistingWins;
    capture_sync_options.existing_standard_namespace_policy
        = openmeta::XmpExistingStandardNamespacePolicy::CanonicalizeManaged;
    std::array<std::byte, 4096> capture_sync_bytes {};
    const auto capture_sync_dumped
        = openmeta::dump_xmp_portable(capture_sync_source, capture_sync_bytes,
                                      capture_sync_options);
    const std::string_view capture_sync_packet(reinterpret_cast<const char*>(
                                                   capture_sync_bytes.data()),
                                               capture_sync_dumped.written);
    const bool capture_sync_contract_matches
        = capture_sync_authored.ok()
          && capture_sync_dumped.status == openmeta::XmpDumpStatus::Ok
          && capture_sync_packet.find("<exif:FNumber>17/6</exif:FNumber>")
                 != std::string_view::npos
          && capture_sync_packet.find(
                 "<exif:FocalLength>50/3</exif:FocalLength>")
                 != std::string_view::npos
          && capture_sync_packet.find(
                 "<exif:DigitalZoomRatio>1/3</exif:DigitalZoomRatio>")
                 != std::string_view::npos
          && capture_sync_packet.find(
                 "<exifEX:PhotographicSensitivity>400</exifEX:PhotographicSensitivity>")
                 != std::string_view::npos
          && capture_sync_packet.find("<exif:ISO>") == std::string_view::npos;
    openmeta::MetaStore typed_source;
    typed_source.finalize();
    std::array<openmeta::MetadataTypedEditingOperation, 10> typed_operations {};
    typed_operations[0].entry.key
        = openmeta::make_xmp_property_key_view("http://ns.adobe.com/exif/1.0/",
                                               "FileSource");
    typed_operations[0].entry.value = openmeta::make_value_view_u16(2U);
    typed_operations[1].entry.key
        = openmeta::make_xmp_property_key_view("http://cipa.jp/exif/1.0/",
                                               "WaterDepth");
    typed_operations[1].entry.value = openmeta::make_value_view_srational(-7,
                                                                          -1);
    typed_operations[2].entry.key
        = openmeta::make_xmp_property_key_view("http://cipa.jp/exif/1.0/",
                                               "Gamma");
    typed_operations[2].entry.value = openmeta::make_value_view_urational(0U,
                                                                          7U);
    typed_operations[3].entry.key
        = openmeta::make_xmp_property_key_view("http://cipa.jp/exif/1.0/",
                                               "CompositeImage");
    typed_operations[3].entry.value = openmeta::make_value_view_u16(2U);
    typed_operations[4].entry.key
        = openmeta::make_xmp_property_key_view("http://ns.adobe.com/exif/1.0/",
                                               "CFAPattern/Columns");
    typed_operations[4].entry.value = openmeta::make_value_view_u16(2U);
    typed_operations[5].entry.key
        = openmeta::make_xmp_property_key_view("http://ns.adobe.com/exif/1.0/",
                                               "CFAPattern/Rows");
    typed_operations[5].entry.value        = openmeta::make_value_view_u16(2U);
    const std::array<uint8_t, 4> cfa_codes = { 0U, 1U, 1U, 2U };
    typed_operations[6].entry.key
        = openmeta::make_xmp_property_key_view("http://ns.adobe.com/exif/1.0/",
                                               "CFAPattern/Values");
    typed_operations[6].entry.value = openmeta::make_value_view_array(
        openmeta::MetaElementType::U8, std::as_bytes(std::span(cfa_codes)), 4U);
    typed_operations[7].entry.key
        = openmeta::make_xmp_property_key_view("http://ns.adobe.com/exif/1.0/",
                                               "ExifVersion");
    typed_operations[7].entry.value
        = openmeta::make_value_view_text("0300", openmeta::TextEncoding::Ascii);
    typed_operations[8].entry.key
        = openmeta::make_xmp_property_key_view("http://ns.adobe.com/exif/1.0/",
                                               "UserComment");
    typed_operations[8].entry.value
        = openmeta::make_value_view_text("Unicode \xe6\x97\xa5\xe6\x9c\xac",
                                         openmeta::TextEncoding::Utf8);
    typed_operations[9].entry.key
        = openmeta::make_xmp_property_key_view("http://cipa.jp/exif/1.0/",
                                               "ImageTitle");
    typed_operations[9].entry.value
        = openmeta::make_value_view_text("Image title",
                                         openmeta::TextEncoding::Ascii);
    const auto typed_edited = openmeta::edit_metadata_typed(typed_source,
                                                            typed_operations,
                                                            &typed_source);
    const auto additional_result
        = openmeta::translate_xmp_capture_additional_metadata(typed_source, {},
                                                              &typed_source);
    const auto environment_result
        = openmeta::translate_xmp_environment_metadata(typed_source, {},
                                                       &typed_source);
    const auto encoding_result
        = openmeta::translate_xmp_image_encoding_metadata(typed_source, {},
                                                          &typed_source);
    const auto composite_result
        = openmeta::translate_xmp_composite_metadata(typed_source, {},
                                                     &typed_source);
    const auto structured_result
        = openmeta::translate_xmp_structured_capture_metadata(typed_source, {},
                                                              &typed_source);
    const auto text_result
        = openmeta::translate_xmp_exif_text_metadata(typed_source, {},
                                                     &typed_source);
    const auto typed_dumped = openmeta::dump_xmp_portable(typed_source,
                                                          capture_sync_bytes,
                                                          capture_sync_options);
    const std::string_view typed_packet(reinterpret_cast<const char*>(
                                            capture_sync_bytes.data()),
                                        typed_dumped.written);
    const bool typed_contract_matches
        = typed_edited.ok()
          && text_result.status
                 == openmeta::MetadataCaptureTranslationStatus::Ok
          && text_result.entries_added == 3U
          && typed_packet.find(
                 "<exifEX:ImageTitle>Image title</exifEX:ImageTitle>")
                 != std::string_view::npos
          && typed_packet.find("xml:lang=\"x-default\"")
                 != std::string_view::npos
          && structured_result.status
                 == openmeta::MetadataCaptureTranslationStatus::Ok
          && structured_result.entries_added == 1U
          && typed_packet.find("<exif:CFAPattern rdf:parseType=\"Resource\">")
                 != std::string_view::npos
          && encoding_result.status
                 == openmeta::MetadataCaptureTranslationStatus::Ok
          && composite_result.status
                 == openmeta::MetadataCaptureTranslationStatus::Ok
          && typed_packet.find("<exifEX:Gamma>0/7</exifEX:Gamma>")
                 != std::string_view::npos
          && typed_packet.find(
                 "<exifEX:CompositeImage>2</exifEX:CompositeImage>")
                 != std::string_view::npos
          && additional_result.status
                 == openmeta::MetadataCaptureTranslationStatus::Ok
          && environment_result.status
                 == openmeta::MetadataCaptureTranslationStatus::Ok
          && openmeta::validate_store(typed_source).ok()
          && typed_dumped.status == openmeta::XmpDumpStatus::Ok
          && typed_packet.find("<exif:FileSource>2</exif:FileSource>")
                 != std::string_view::npos
          && typed_packet.find("<exifEX:WaterDepth>-7/-1</exifEX:WaterDepth>")
                 != std::string_view::npos;
    constexpr std::array<openmeta::URational, 4> identity_lens = {
        openmeta::URational { 24U, 1U }, { 70U, 1U }, { 14U, 5U }, { 0U, 0U }
    };
    const std::array<openmeta::MetadataAuthoringEntry, 2> identity_entries = {
        { { openmeta::make_xmp_property_key_view("http://cipa.jp/exif/1.0/",
                                                 "LensSpecification"),
            openmeta::make_value_view_array(
                openmeta::MetaElementType::URational,
                std::as_bytes(std::span(identity_lens)), 4U) },
          { openmeta::make_xmp_property_key_view("http://ns.adobe.com/exif/1.0/",
                                                 "ImageUniqueID"),
            openmeta::make_value_view_text("00112233445566778899aAbBcCdDeEfF",
                                           openmeta::TextEncoding::Ascii) } }
    };
    openmeta::MetaStore identity_source;
    const auto identity_authored
        = openmeta::create_metadata_store(identity_entries, &identity_source);
    const auto identity_result
        = openmeta::translate_xmp_identity_metadata(identity_source, {},
                                                    &identity_source);
    const bool identity_contract_matches
        = openmeta::kMetadataIdentityTranslationContractVersion == 2U
          && identity_authored.ok()
          && identity_result.status
                 == openmeta::MetadataCaptureTranslationStatus::Ok
          && identity_result.entries_added == 2U
          && identity_result.groups_translated == 2U;
    const openmeta::MetadataAuthoringResult authoring
        = openmeta::create_metadata_store(
            std::span<const openmeta::MetadataAuthoringEntry>(&orientation, 1U),
            &authored);
    const openmeta::MetadataValidationResult validation
        = openmeta::validate_store(authored);
    const openmeta::ExifTiffSerializeResult measured
        = openmeta::serialize_exif_tiff(authored, {});
    std::vector<std::byte> exif(static_cast<size_t>(measured.needed));
    const openmeta::ExifTiffSerializeResult serialized
        = openmeta::serialize_exif_tiff(authored, exif);
    const bool authoring_contract_matches
        = openmeta::kMetadataAuthoringContractVersion == 4U
          && openmeta::kMetadataValidationContractVersion == 2U
          && openmeta::kExifTiffSerializeContractVersion == 1U && authoring.ok()
          && validation.ok()
          && measured.status
                 == openmeta::ExifTiffSerializeStatus::OutputTruncated
          && measured.needed != 0U && serialized.ok()
          && serialized.written == measured.needed;
    openmeta::MetadataPatchRequest patch_request;
    patch_request.key = openmeta::make_exif_tag_key_view("ifd0", 0x0112U);
    patch_request.expected.kind      = openmeta::MetaValueKind::Scalar;
    patch_request.expected.elem_type = openmeta::MetaElementType::U16;
    patch_request.expected.count     = 1U;
    openmeta::MetadataPatchRequest xmp_patch_request;
    xmp_patch_request.key
        = openmeta::make_xmp_property_key_view("http://ns.adobe.com/tiff/1.0/",
                                               "Orientation");
    xmp_patch_request.escaped_width = 1U;
    const std::array patch_requests = { patch_request, xmp_patch_request };
    std::array<openmeta::MetadataPatchHandle, 2> patch_handles;
    openmeta::PreparedMetadataPatchPlan patch_plan;
    const openmeta::MetadataPatchResult patch_prepared
        = openmeta::prepare_metadata_patch_plan(authored, patch_requests,
                                                { .plan_id = 1U },
                                                patch_handles, &patch_plan);
    openmeta::PreparedMetadataPatchInstance patch_instance;
    const openmeta::MetadataPatchResult patch_instance_created
        = openmeta::create_prepared_metadata_patch_instance(patch_plan,
                                                            &patch_instance);
    const std::array<openmeta::MetadataPatchUpdate, 2> patch_updates = { {
        { patch_handles[0], openmeta::make_value_view_u16(3U) },
        { patch_handles[1],
          openmeta::make_value_view_text("3", openmeta::TextEncoding::Utf8) },
    } };
    const openmeta::MetadataPatchResult canonical_patched
        = openmeta::patch_prepared_metadata_instance(&patch_instance,
                                                     patch_updates);
    const bool canonical_patch_contract_matches
        = openmeta::metadata_patch_contract_version()
              == openmeta::kMetadataPatchContractVersion
          && patch_prepared.ok() && patch_instance_created.ok()
          && canonical_patched.ok() && canonical_patched.patched_handles == 2U
          && patch_plan.valid() && patch_instance.valid()
          && patch_plan.payload(openmeta::MetadataPatchPayload::ExifTiff).size()
                 == patch_instance
                        .payload(openmeta::MetadataPatchPayload::ExifTiff)
                        .size()
          && !patch_instance.payload(openmeta::MetadataPatchPayload::Xmp).empty()
          && patch_plan.payload(openmeta::MetadataPatchPayload::Xmp).size()
                 == patch_instance.payload(openmeta::MetadataPatchPayload::Xmp)
                        .size();
    openmeta::PreparedTransferHandoff handoff;
    openmeta::PreparedTransferHandoffInstance instance;
    openmeta::PreparedTransferHandoffTimePatchFieldView field;
    const openmeta::PreparedTransferHandoffResult created
        = openmeta::create_prepared_transfer_handoff_instance(handoff,
                                                              &instance);
    const openmeta::PreparedTransferHandoffPatchResult described
        = openmeta::prepared_transfer_handoff_instance_time_patch_field(
            instance, openmeta::TimePatchField::DateTime, &field);
    const openmeta::PreparedTransferHandoffPatchResult patched
        = openmeta::patch_prepared_transfer_handoff_instance(
            &instance, std::span<const openmeta::TimePatchView> {});
    openmeta::PreparedTransferHandoffOperationView operation;
    const openmeta::PreparedTransferHandoffResult resolved
        = openmeta::prepared_transfer_handoff_instance_operation(instance, 0U,
                                                                 &operation);
    const openmeta::PreparedTransferHandoffResult replayed
        = openmeta::replay_prepared_transfer_handoff_instance(instance, nullptr,
                                                              nullptr);
    return line1.empty() || line2.empty() || !profile_matches
                   || !handoff_contract_matches || !instance_contract_matches
                   || !translation_contract_matches
                   || !descriptive_translation_contract_matches
                   || !location_contract_matches || !editorial_contract_matches
                   || !iptc_contract_matches || !native_title_contract_matches
                   || !native_date_contract_matches || !gps_contract_matches
                   || !structured_location_contract_matches
                   || !navigation_contract_matches
                   || !destination_contract_matches || !quality_contract_matches
                   || !gps_text_contract_matches || !setting_contract_matches
                   || !capture_rational_contract_matches
                   || !flash_contract_matches || !light_source_contract_matches
                   || !sensitivity_contract_matches
                   || !camera_text_contract_matches || !apex_contract_matches
                   || !spatial_contract_matches || !identity_contract_matches
                   || !capture_sync_contract_matches || !typed_contract_matches
                   || !location_creation_contract_matches
                   || !authoring_contract_matches
                   || !bounded_reader_contract_matches()
                   || !gps_position_contract_matches()
                   || !descriptive_reconciliation_contract_matches()
                   || !primary_icc_removal_contract_matches()
                   || !native_icc_authoring_contract_matches()
                   || !canonical_patch_contract_matches
                   || !projection_contract_matches()
                   || !native_iptc_patch_contract_matches()
                   || !tiff_deletion_matches || handoff.valid()
                   || instance.valid()
                   || created.code
                          != openmeta::PreparedTransferHandoffCode::InvalidState
                   || described.code
                          != openmeta::PreparedTransferHandoffPatchCode::InvalidState
                   || patched.code
                          != openmeta::PreparedTransferHandoffPatchCode::InvalidState
                   || resolved.code
                          != openmeta::PreparedTransferHandoffCode::InvalidState
                   || replayed.code
                          != openmeta::PreparedTransferHandoffCode::NullReplayCallback
               ? 1
               : 0;
}
