// Finding and configuring the Quad-Views-Foveated API layer. See QuadViewLayer.hpp.

#include <fstream>
#include <system_error>

#include <Windows.h>
#include <spdlog/spdlog.h>

#include <openxr/openxr.h>

#include "QuadViewLayer.hpp"

namespace uevr::quadview::layer {
namespace {
constexpr const wchar_t* PATH_VARIABLE = L"XR_API_LAYER_PATH";

std::wstring read_variable(const wchar_t* name) {
    const auto size = GetEnvironmentVariableW(name, nullptr, 0);
    if (size == 0) {
        return {};
    }
    std::wstring value(size, L'\0');
    value.resize(GetEnvironmentVariableW(name, value.data(), size));
    return value;
}
}

Startup prepare(const std::filesystem::path& backend_dir, const Config& config) {
    Startup out{};
    const auto folder = backend_dir / FOLDER;
    std::error_code ec{};
    const bool bundled = std::filesystem::exists(folder / MANIFEST, ec);

    if (bundled) {
        std::ofstream file{folder / CONFIG, std::ios::trunc};
        file << config_text(config);
        file.close();
        if (!file) {
            spdlog::warn("[QuadView][Layer] Could not write {}; the layer uses its defaults", CONFIG);
        }
        const auto path = add_search_path(read_variable(PATH_VARIABLE), folder.wstring());
        SetEnvironmentVariableW(PATH_VARIABLE, path.c_str());
    }

    uint32_t count{};
    const bool found = XR_SUCCEEDED(xrEnumerateInstanceExtensionProperties(NAME, 0, &count, nullptr)) && count > 0;
    out.available = found;
    out.name_layer = found && bundled;

    if (!found) {
        // The loader ignores XR_API_LAYER_PATH in a process run as administrator.
        out.problem = bundled ? "The Quad-Views-Foveated layer did not load. Do not run the game as administrator, then restart it."
                              : "The Quad-Views-Foveated layer is missing. Put the quad-views-layer folder next to UEVRBackend.dll, then restart the game.";
    }
    spdlog::info("[QuadView][Layer] bundled={} found={} {}", bundled, found, out.problem);
    return out;
}
}
