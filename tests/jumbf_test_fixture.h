// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <string_view>
#include <vector>

namespace openmeta::jumbf_test {

inline std::vector<std::byte>
cbor_description(std::string_view label)
{
    // CBOR content type, requestable, with a label.
    std::vector<std::byte> data = {
        std::byte { 0x63 }, std::byte { 0x62 }, std::byte { 0x6F },
        std::byte { 0x72 }, std::byte { 0x00 }, std::byte { 0x11 },
        std::byte { 0x00 }, std::byte { 0x10 }, std::byte { 0x80 },
        std::byte { 0x00 }, std::byte { 0x00 }, std::byte { 0xAA },
        std::byte { 0x00 }, std::byte { 0x38 }, std::byte { 0x9B },
        std::byte { 0x71 }, std::byte { 0x03 },
    };
    for (char c : label)
        data.push_back(static_cast<std::byte>(c));
    data.push_back(std::byte {});
    return data;
}

}  // namespace openmeta::jumbf_test
