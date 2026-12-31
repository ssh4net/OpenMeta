// SPDX-License-Identifier: Apache-2.0
#include "openmeta/metadata_template.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <string>
#include <utility>

namespace openmeta {
namespace {

    TEST(MetadataTemplate, ResolvesAliasesOnlyAtCreation)
    {
        MetadataTemplate parsed;
        for (const auto format :
             { MetadataTemplateFormat::Json, MetadataTemplateFormat::Csv }) {
            const std::string_view source
                = format == MetadataTemplateFormat::Json
                      ? R"({"PNG:PNGWarning":"one","PNG:Warning":"two"})"
                      : "PNG:PNGWarning,PNG:Warning\none,two\n";
            ASSERT_TRUE(parse_metadata_template(source, format, &parsed).ok());
            ASSERT_EQ(parsed.assignments().size(), 2U);
            EXPECT_EQ(parsed.assignments()[0].name, "PNG:PNGWarning");
            EXPECT_EQ(parsed.assignments()[1].name, "PNG:Warning");
            MetaStore target;
            const auto made = create_named_metadata(parsed.assignments(),
                                                    &target);
            EXPECT_EQ(made.status, MetadataNamedStatus::Duplicate);
            EXPECT_EQ(made.failed_field, 1U);
        }
        ASSERT_TRUE(parse_metadata_template(
                        "name,value\nJPEG:Comment,one\nFile:Comment,two\n",
                        MetadataTemplateFormat::Csv, &parsed)
                        .ok());
        MetaStore target;
        ASSERT_TRUE(create_named_metadata(parsed.assignments(), &target).ok());
        EXPECT_EQ(target.find_all(make_comment_key_view()).size(), 2U);
    }

    TEST(MetadataTemplate, SelectsMaximumWidthRecordsWithSourceFile)
    {
        std::string json   = R"({"SourceFile":"selected")";
        std::string csv    = "SourceFile";
        std::string values = "selected";
        for (uint32_t i = 0; i < kMetadataTemplateMaxFields; ++i) {
            const std::string name = "Field" + std::to_string(i);
            json += ",\"" + name + "\":\"v\"";
            csv += "," + name;
            values += ",v";
        }
        MetadataTemplate parsed;
        for (const auto format :
             { MetadataTemplateFormat::Json, MetadataTemplateFormat::Csv }) {
            const bool is_json  = format == MetadataTemplateFormat::Json;
            const auto at_limit = is_json ? json + "}" : csv + "\n" + values;
            ASSERT_TRUE(
                parse_metadata_template(at_limit, format, &parsed, "selected")
                    .ok());
            ASSERT_EQ(parsed.assignments().size(), kMetadataTemplateMaxFields);
            EXPECT_EQ(parsed.assignments().back().name,
                      "Field"
                          + std::to_string(kMetadataTemplateMaxFields - 1U));
            const auto too_many = is_json ? json + ",\"more\":1}"
                                          : csv + ",more\n" + values + ",1";
            EXPECT_EQ(parse_metadata_template(too_many, format, &parsed,
                                              "selected")
                          .status,
                      MetadataTemplateStatus::LimitExceeded);
            ASSERT_EQ(parsed.assignments().size(), kMetadataTemplateMaxFields);
            EXPECT_EQ(parsed.assignments().front().value, "v");
        }
    }

    TEST(MetadataTemplate, JsonOwnsOrderedDecodedAssignments)
    {
        MetadataTemplate parsed;
        {
            const std::string source
                = R"({"XMP-dc:Title":"A\u0020title","XMP-dc:Subject":["one","two"],"ExifIFD:ExposureTime":1.00e-3})";
            const MetadataTemplateResult result
                = parse_metadata_template(source, MetadataTemplateFormat::Json,
                                          &parsed);
            ASSERT_TRUE(result.ok())
                << metadata_template_status_name(result.status) << " at "
                << result.offset << " field " << result.failed_field;
        }
        const auto borrowed_before_move = parsed.assignments();
        MetadataTemplate moved(std::move(parsed));
        EXPECT_TRUE(parsed.assignments().empty());
        ASSERT_EQ(borrowed_before_move.size(), 4U);
        EXPECT_EQ(borrowed_before_move[0].value, "A title");
        const auto fields = moved.assignments();
        ASSERT_EQ(fields.size(), 4U);
        EXPECT_EQ(fields[0].name, "XMP-dc:Title");
        EXPECT_EQ(fields[0].value, "A title");
        EXPECT_EQ(fields[1].name, "XMP-dc:Subject");
        EXPECT_EQ(fields[1].value, "one");
        EXPECT_EQ(fields[2].name, "XMP-dc:Subject");
        EXPECT_EQ(fields[2].value, "two");
        EXPECT_EQ(fields[3].name, "ExifIFD:ExposureTime");
        EXPECT_EQ(fields[3].value, "1.00e-3");

        MetadataTemplate replacement;
        ASSERT_TRUE(parse_metadata_template(R"({"Before":"discarded"})",
                                            MetadataTemplateFormat::Json,
                                            &replacement)
                        .ok());
        const auto borrowed_before_assignment = moved.assignments();
        replacement                           = std::move(moved);
        EXPECT_TRUE(moved.assignments().empty());
        ASSERT_EQ(borrowed_before_assignment.size(), 4U);
        EXPECT_EQ(borrowed_before_assignment[2].value, "two");
        ASSERT_EQ(replacement.assignments().size(), 4U);
        EXPECT_EQ(replacement.assignments()[3].value, "1.00e-3");
    }

    TEST(MetadataTemplate, JsonSelectsUniqueRecordAndRejectsEscapedDuplicate)
    {
        MetadataTemplate parsed;
        const std::string_view source
            = R"([{"SourceFile":"a.jpg","Title":"first"},{"SourceFile":"b.jpg","Title":"second"}])";
        const MetadataTemplateResult selected
            = parse_metadata_template(source, MetadataTemplateFormat::Json,
                                      &parsed, "b.jpg");
        ASSERT_TRUE(selected.ok())
            << metadata_template_status_name(selected.status);
        ASSERT_EQ(parsed.assignments().size(), 1U);
        EXPECT_EQ(parsed.assignments()[0].value, "second");

        const MetadataTemplateResult duplicate
            = parse_metadata_template(R"({"Title":"a","Ti\u0074le":"b"})",
                                      MetadataTemplateFormat::Json, &parsed);
        EXPECT_EQ(duplicate.status, MetadataTemplateStatus::DuplicateKey);
        ASSERT_EQ(parsed.assignments().size(), 1U);
        EXPECT_EQ(parsed.assignments()[0].value, "second");
    }

    TEST(MetadataTemplate, CsvPairsPreserveOrderEmptyValuesAndQuotedNewlines)
    {
        MetadataTemplate parsed;
        const std::string source
            = "name,value\r\nTitle,first\r\nTitle,\"A, title\"\r\n"
              "Description,\"line one\r\nline two\"\r\nEmpty,\r\n"
              "Quoted,\"say \"\"hello\"\"\"\r\n"
              "Spacing,\"  keep spaces  \"\r\n";
        const MetadataTemplateResult result
            = parse_metadata_template(source, MetadataTemplateFormat::Csv,
                                      &parsed);
        ASSERT_TRUE(result.ok()) << metadata_template_status_name(result.status)
                                 << " at " << result.offset;
        const auto fields = parsed.assignments();
        ASSERT_EQ(fields.size(), 6U);
        EXPECT_EQ(fields[0].name, "Title");
        EXPECT_EQ(fields[0].value, "first");
        EXPECT_EQ(fields[1].name, "Title");
        EXPECT_EQ(fields[1].value, "A, title");
        EXPECT_EQ(fields[2].name, "Description");
        EXPECT_EQ(fields[2].value, "line one\r\nline two");
        EXPECT_EQ(fields[3].name, "Empty");
        EXPECT_TRUE(fields[3].value.empty());
        EXPECT_EQ(fields[4].value, "say \"hello\"");
        EXPECT_EQ(fields[5].value, "  keep spaces  ");
    }

    TEST(MetadataTemplate, CsvWideRowsAreSparseAndSelectByExactSourceFile)
    {
        MetadataTemplate parsed;
        const std::string_view source = "SourceFile,Title,Description\r\n"
                                        "first.jpg,first,\r\n"
                                        "\"second,2.jpg\",second,selected\r\n";
        const MetadataTemplateResult selected
            = parse_metadata_template(source, MetadataTemplateFormat::Csv,
                                      &parsed, "second,2.jpg");
        ASSERT_TRUE(selected.ok())
            << metadata_template_status_name(selected.status) << " at "
            << selected.offset;
        ASSERT_EQ(parsed.assignments().size(), 2U);
        EXPECT_EQ(parsed.assignments()[0].name, "Title");
        EXPECT_EQ(parsed.assignments()[0].value, "second");
        EXPECT_EQ(parsed.assignments()[1].name, "Description");
        EXPECT_EQ(parsed.assignments()[1].value, "selected");

        const MetadataTemplateResult missing
            = parse_metadata_template(source, MetadataTemplateFormat::Csv,
                                      &parsed, "absent.jpg");
        EXPECT_EQ(missing.status, MetadataTemplateStatus::SelectionNotFound);
        ASSERT_EQ(parsed.assignments().size(), 2U);
        EXPECT_EQ(parsed.assignments()[1].value, "selected");

        const MetadataTemplateResult wrong_case
            = parse_metadata_template(source, MetadataTemplateFormat::Csv,
                                      &parsed, "SECOND,2.jpg");
        EXPECT_EQ(wrong_case.status, MetadataTemplateStatus::SelectionNotFound);

        const MetadataTemplateResult no_selector
            = parse_metadata_template("SourceFile,Title\nfirst,a\nsecond,b\n",
                                      MetadataTemplateFormat::Csv, &parsed);
        EXPECT_EQ(no_selector.status,
                  MetadataTemplateStatus::AmbiguousSelection);
    }

    TEST(MetadataTemplate,
         CsvRejectsDuplicateHeadersAmbiguityAndBadTrailingRows)
    {
        MetadataTemplate parsed;
        const MetadataTemplateResult duplicate_header
            = parse_metadata_template("Title,\"Title\"\r\nfirst,second\r\n",
                                      MetadataTemplateFormat::Csv, &parsed);
        EXPECT_EQ(duplicate_header.status,
                  MetadataTemplateStatus::DuplicateKey);

        const MetadataTemplateResult duplicate_source
            = parse_metadata_template("SourceFile,Title\nfirst,a\nfirst,b\n",
                                      MetadataTemplateFormat::Csv, &parsed,
                                      "first");
        EXPECT_EQ(duplicate_source.status,
                  MetadataTemplateStatus::AmbiguousSelection);

        const MetadataTemplateResult bad_tail = parse_metadata_template(
            "SourceFile,Title\nfirst,selected\nsecond,extra,field\n",
            MetadataTemplateFormat::Csv, &parsed, "first");
        EXPECT_EQ(bad_tail.status, MetadataTemplateStatus::InvalidShape);

        const MetadataTemplateResult all_empty
            = parse_metadata_template("Title,Description\n,\n",
                                      MetadataTemplateFormat::Csv, &parsed);
        EXPECT_EQ(all_empty.status, MetadataTemplateStatus::InvalidShape);

        const MetadataTemplateResult no_data
            = parse_metadata_template("name,value\n",
                                      MetadataTemplateFormat::Csv, &parsed);
        EXPECT_EQ(no_data.status, MetadataTemplateStatus::InvalidShape);
    }

    TEST(MetadataTemplate, JsonRejectsEmptyRecordsNullsAndInvalidText)
    {
        MetadataTemplate parsed;
        EXPECT_EQ(parse_metadata_template("{}", MetadataTemplateFormat::Json,
                                          &parsed)
                      .status,
                  MetadataTemplateStatus::InvalidShape);
        EXPECT_EQ(parse_metadata_template(R"({"SourceFile":"a.jpg"})",
                                          MetadataTemplateFormat::Json, &parsed)
                      .status,
                  MetadataTemplateStatus::InvalidShape);
        EXPECT_EQ(parse_metadata_template(R"({"Title":null})",
                                          MetadataTemplateFormat::Json, &parsed)
                      .status,
                  MetadataTemplateStatus::InvalidShape);
        EXPECT_EQ(parse_metadata_template(R"({"Title":"\u0000"})",
                                          MetadataTemplateFormat::Json, &parsed)
                      .status,
                  MetadataTemplateStatus::InvalidSyntax);
        EXPECT_EQ(parse_metadata_template(R"({"":"value"})",
                                          MetadataTemplateFormat::Json, &parsed)
                      .status,
                  MetadataTemplateStatus::InvalidShape);
        const std::string invalid_utf8 = std::string("{\"Title\":\"")
                                         + static_cast<char>(0xff) + "\"}";
        EXPECT_EQ(parse_metadata_template(invalid_utf8,
                                          MetadataTemplateFormat::Json, &parsed)
                      .status,
                  MetadataTemplateStatus::InvalidUtf8);
    }

    TEST(MetadataTemplate, LimitsAndBomOffsetsUseOriginalInputBytes)
    {
        MetadataTemplate parsed;
        const std::string bom      = "\xef\xbb\xbf";
        const std::string bad_json = bom + "x";
        const MetadataTemplateResult json_result
            = parse_metadata_template(bad_json, MetadataTemplateFormat::Json,
                                      &parsed);
        EXPECT_EQ(json_result.status, MetadataTemplateStatus::InvalidShape);
        EXPECT_EQ(json_result.offset, 3U);
        EXPECT_EQ(json_result.failed_field, kInvalidMetadataCreationFieldIndex);

        const std::string bad_csv = bom + "\"unterminated";
        const MetadataTemplateResult csv_result
            = parse_metadata_template(bad_csv, MetadataTemplateFormat::Csv,
                                      &parsed);
        EXPECT_EQ(csv_result.status, MetadataTemplateStatus::InvalidSyntax);
        EXPECT_EQ(csv_result.offset, bad_csv.size());

        std::string large_value(kMetadataTemplateMaxValueBytes + 1U, 'v');
        const std::string over_value = "{\"Title\":\"" + large_value + "\"}";
        const MetadataTemplateResult value_limit
            = parse_metadata_template(over_value, MetadataTemplateFormat::Json,
                                      &parsed);
        EXPECT_EQ(value_limit.status, MetadataTemplateStatus::LimitExceeded);
        EXPECT_EQ(value_limit.failed_field, 0U);

        std::string too_many_values = "{\"Title\":[";
        for (std::size_t i = 0U; i < kMetadataTemplateMaxFields + 1U; ++i) {
            if (i != 0U)
                too_many_values += ',';
            too_many_values += "\"x\"";
        }
        too_many_values += "]}";
        const MetadataTemplateResult field_limit
            = parse_metadata_template(too_many_values,
                                      MetadataTemplateFormat::Json, &parsed);
        EXPECT_EQ(field_limit.status, MetadataTemplateStatus::LimitExceeded);
        EXPECT_EQ(field_limit.failed_field, kMetadataTemplateMaxFields);

        const std::string one_megabyte(kMetadataTemplateMaxValueBytes, 'x');
        std::string total_limit = "{\"V\":[";
        for (std::size_t i = 0U; i < 8U; ++i) {
            if (i != 0U)
                total_limit += ',';
            total_limit += '"';
            total_limit += one_megabyte;
            total_limit += '"';
        }
        total_limit += "]}";
        const MetadataTemplateResult total
            = parse_metadata_template(total_limit, MetadataTemplateFormat::Json,
                                      &parsed);
        EXPECT_EQ(total.status, MetadataTemplateStatus::LimitExceeded);
        EXPECT_EQ(total.failed_field, 7U);

        const std::string too_long_name(kMetadataNamedMaxNameBytes + 1U, 'n');
        const std::string name_limit = "{\"" + too_long_name + "\":\"v\"}";
        EXPECT_EQ(parse_metadata_template(name_limit,
                                          MetadataTemplateFormat::Json, &parsed)
                      .status,
                  MetadataTemplateStatus::LimitExceeded);

        const std::string raw_limit(kMetadataTemplateMaxInputBytes + 1U, ' ');
        const MetadataTemplateResult input_limit
            = parse_metadata_template(raw_limit, MetadataTemplateFormat::Json,
                                      &parsed);
        EXPECT_EQ(input_limit.status, MetadataTemplateStatus::LimitExceeded);
        EXPECT_EQ(input_limit.offset, kMetadataTemplateMaxInputBytes);
    }

    TEST(MetadataTemplate, JsonValidatesUnselectedRecordsAndRejectsAmbiguity)
    {
        MetadataTemplate parsed;
        const MetadataTemplateResult bad_tail = parse_metadata_template(
            R"([{"SourceFile":"chosen","Title":"ok"},{"SourceFile":"other","Title":{}}])",
            MetadataTemplateFormat::Json, &parsed, "chosen");
        EXPECT_EQ(bad_tail.status, MetadataTemplateStatus::InvalidShape);

        const MetadataTemplateResult duplicate_source = parse_metadata_template(
            R"([{"SourceFile":"same","Title":"a"},{"SourceFile":"same","Title":"b"}])",
            MetadataTemplateFormat::Json, &parsed, "same");
        EXPECT_EQ(duplicate_source.status,
                  MetadataTemplateStatus::AmbiguousSelection);
    }

    TEST(MetadataTemplate, JsonAndCsvPreserveEmptyPairValuesAndRejectNul)
    {
        MetadataTemplate parsed;
        const MetadataTemplateResult json
            = parse_metadata_template(R"({"Title":"","Keyword":["","word"]})",
                                      MetadataTemplateFormat::Json, &parsed);
        ASSERT_TRUE(json.ok()) << metadata_template_status_name(json.status);
        ASSERT_EQ(parsed.assignments().size(), 3U);
        EXPECT_TRUE(parsed.assignments()[0].value.empty());
        EXPECT_TRUE(parsed.assignments()[1].value.empty());
        EXPECT_EQ(parsed.assignments()[2].value, "word");

        const std::string nul_csv = std::string("name,value\nTitle,ab")
                                    + static_cast<char>(0) + "cd\n";
        const MetadataTemplateResult csv
            = parse_metadata_template(nul_csv, MetadataTemplateFormat::Csv,
                                      &parsed);
        EXPECT_EQ(csv.status, MetadataTemplateStatus::InvalidSyntax);

        const std::string invalid_utf8_csv = std::string("name,value\nTitle,")
                                             + static_cast<char>(0xff) + "\n";
        const MetadataTemplateResult invalid_utf8
            = parse_metadata_template(invalid_utf8_csv,
                                      MetadataTemplateFormat::Csv, &parsed);
        EXPECT_EQ(invalid_utf8.status, MetadataTemplateStatus::InvalidUtf8);
    }

}  // namespace
}  // namespace openmeta
