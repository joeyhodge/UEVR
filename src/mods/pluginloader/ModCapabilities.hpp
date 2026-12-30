#pragma once

#include <cstddef>
#include <string_view>

namespace uevr::mod_capabilities {

constexpr bool is_read_only(std::string_view key) {
    return key == "VR_NativeStereoFixModularRendererSupported";
}

template <typename IsSupported>
bool read_if_known(std::string_view key, char* out_value, std::size_t max_size, const IsSupported& is_supported) {
    if (!is_read_only(key)) {
        return false;
    }

    if (out_value != nullptr && max_size != 0) {
        const std::string_view value = is_supported() ? "true" : "false";
        const auto size = value.copy(out_value, max_size - 1);
        out_value[size] = '\0';
    }

    return true;
}

} // namespace uevr::mod_capabilities
