// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <cstdlib>
#include <memory>
#include <string>

namespace openmeta::test {

inline std::string environment_variable_value(const char* variable)
{
#if defined(_MSC_VER)
    char* value = nullptr;
    std::size_t value_size = 0U;
    const int status = ::_dupenv_s(&value, &value_size, variable);
    const std::unique_ptr<char, decltype(&std::free)> owned_value(
        value, &std::free);
    if (status != 0 || !owned_value) {
        return {};
    }
    return std::string(owned_value.get());
#else
    const char* value = std::getenv(variable);
    return value ? std::string(value) : std::string();
#endif
}

}  // namespace openmeta::test
