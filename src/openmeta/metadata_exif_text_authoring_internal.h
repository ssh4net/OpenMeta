// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace openmeta {
class MetaStore;
namespace detail {

    /// Input has passed exif_text_valid. EXIF 3 uses UTF-8 after UNICODE.
    /// A legacy non-ASCII comment carries its own byte-order mark.
    void encode_exif_user_comment(std::string_view text, bool ascii,
                                  uint32_t version,
                                  std::vector<std::byte>* out);

    bool exif_text_companion_present(const MetaStore& source,
                                     uint16_t tag) noexcept;

}  // namespace detail
}  // namespace openmeta
