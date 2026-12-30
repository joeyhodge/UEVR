#pragma once

// Quad View through mbucchia's Quad-Views-Foveated OpenXR API layer (MIT).
// https://github.com/mbucchia/Quad-Views-Foveated
//
// UEVR still renders the four views and places the sharp windows (gaze,
// per-frame snapshot, atlas). With this option on it submits the four atlas
// rects as one XR_VARJO_quad_views projection layer and the API layer does the
// upscaling, blending and sharpening instead of UEVR's own compose.
//
// The layer is looked for in `quad-views-layer` next to UEVRBackend.dll, or as
// an installed copy. If anything is missing UEVR falls back to its own compose.
//
// This header is portable (unit tested); the Windows side is in the .cpp.

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>

namespace uevr::quadview::layer {
inline constexpr const char* NAME = "XR_APILAYER_MBUCCHIA_quad_views_foveated";
inline constexpr const char* MANIFEST = "XR_APILAYER_MBUCCHIA_quad_views_foveated.json";
inline constexpr const char* FOLDER = "quad-views-layer";
inline constexpr const char* CONFIG = "settings-quadviews.cfg";

struct Config {
    float sharpen{0.0f};       // 0..1, FidelityFX CAS on the sharp views
    float edge_blend{0.0f};    // share of the sharp view, 0..0.5
    float output_scale{1.0f};  // composed image size relative to the runtime's recommended size
};

// The bundled build of the layer reads this file once, when OpenXR starts.
inline std::string config_text(const Config& c) {
    return std::format(
        "# Written by UEVR each time OpenXR starts. Edits are overwritten.\n"
        "sharpen_focus_view={:.3f}\n"
        "smoothen_focus_view_edges={:.3f}\n"
        "focus_multiplier={:.3f}\n"
        // UEVR reads the gaze itself and submits each sharp view's real field of view.
        "force_no_eye_tracking=1\n",
        std::clamp(c.sharpen, 0.0f, 1.0f), std::clamp(c.edge_blend, 0.0f, 0.5f), std::clamp(c.output_scale, 0.1f, 4.0f));
}

// XR_API_LAYER_PATH with `dir` in front, keeping what was there. Safe to repeat.
inline std::wstring add_search_path(std::wstring_view existing, std::wstring_view dir) {
    if (existing.empty()) {
        return std::wstring{dir};
    }
    for (size_t start = 0; start <= existing.size();) {
        const auto end = (std::min)(existing.find(L';', start), existing.size());
        if (existing.substr(start, end - start) == dir) {
            return std::wstring{existing};
        }
        start = end + 1;
    }
    return std::wstring{dir} + L";" + std::wstring{existing};
}

// A quad views session only accepts projection layers with four views: wide L/R
// then sharp L/R. Frames without sharp views (another rendering method, menus)
// repeat the wide pair.
template <typename View>
std::array<View, 4> four_views(const View* wide, const View* sharp) {
    const auto* const s = sharp != nullptr ? sharp : wide;
    return {wide[0], wide[1], s[0], s[1]};
}

struct Startup {
    bool available{false};   // the layer can be used
    bool name_layer{false};  // bundled copy: must be named in xrCreateInstance
    std::string problem{};   // why not, for the panel and log
};

// Makes the bundled layer visible to the OpenXR loader and writes its settings.
// Call before xrCreateInstance.
Startup prepare(const std::filesystem::path& backend_dir, const Config& config);
}
