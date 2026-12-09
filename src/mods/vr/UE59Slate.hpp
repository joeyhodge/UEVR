#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>

namespace uevr::ue59_slate {
struct Rect { int32_t left{}, top{}, right{}, bottom{}; };
struct Screenshot {
    Rect rect;
    uintptr_t viewport{}, colors{}, hdr_colors{};
};
struct DrawInputs {
    // Read-only prefix, never the complete engine object or an array stride.
    uintptr_t renderer{}, elements{}, window{}, viewport{};
    Screenshot screenshot;
    std::array<int32_t,2> cursor{};
    Rect scene;
    float scale{};
};
struct ViewportSnapshotInputs {
    uintptr_t renderer{}, elements{}, window{}, window_viewport{}, viewport_info{};
    Screenshot screenshot;
    std::array<int32_t, 2> cursor{};
    Rect scene;
    float scale{};
};
enum class InputLayout : uint8_t { unobserved, screenshot, viewport_snapshot };

struct LayoutProbe {
    uintptr_t renderer{}, elements{}, window{}, viewport_slot[2]{};
};

static_assert(sizeof(Screenshot) == 0x28);
static_assert(offsetof(DrawInputs, screenshot) == 0x20 && offsetof(DrawInputs, cursor) == 0x48 &&
    offsetof(DrawInputs, scene) == 0x50 && offsetof(DrawInputs, scale) == 0x60 && sizeof(DrawInputs) == 0x68);
static_assert(offsetof(ViewportSnapshotInputs, window_viewport) == 0x18 &&
    offsetof(ViewportSnapshotInputs, viewport_info) == 0x20 &&
    offsetof(ViewportSnapshotInputs, screenshot) == 0x28 && offsetof(ViewportSnapshotInputs, cursor) == 0x50 &&
    offsetof(ViewportSnapshotInputs, scene) == 0x58 && offsetof(ViewportSnapshotInputs, scale) == 0x68 &&
    sizeof(ViewportSnapshotInputs) == 0x70 && sizeof(LayoutProbe) == 0x28);

inline InputLayout observe_layout(const LayoutProbe& in, uintptr_t renderer, uintptr_t sret,
    uintptr_t returned, uintptr_t viewport_info) noexcept
{
    if (!renderer || in.renderer != renderer || !in.window ||
        !sret || sret != returned || !viewport_info) { return InputLayout::unobserved; }
    const bool screenshot = in.viewport_slot[0] == viewport_info;
    const bool viewport_snapshot = in.viewport_slot[1] == viewport_info;
    if (screenshot == viewport_snapshot) { return InputLayout::unobserved; }
    return screenshot ? InputLayout::screenshot : InputLayout::viewport_snapshot;
}

inline size_t prefix_size(InputLayout layout) noexcept {
    switch (layout) {
    case InputLayout::screenshot: return sizeof(DrawInputs);
    case InputLayout::viewport_snapshot: return sizeof(ViewportSnapshotInputs);
    default: return 0;
    }
}

inline std::optional<DrawInputs> decode(std::span<const uint8_t> bytes, uintptr_t renderer, InputLayout layout) {
    const auto size = prefix_size(layout);
    if (!renderer || !size || bytes.size() < size) { return {}; }
    DrawInputs input{};
    if (layout == InputLayout::viewport_snapshot) {
        ViewportSnapshotInputs snapshot{};
        std::memcpy(&snapshot, bytes.data(), sizeof(snapshot));
        input = {snapshot.renderer, snapshot.elements, snapshot.window, snapshot.viewport_info,
            snapshot.screenshot, snapshot.cursor, snapshot.scene, snapshot.scale};
    } else {
        std::memcpy(&input, bytes.data(), sizeof(input));
    }
    if (input.renderer != renderer || !input.window || !input.viewport) { return {}; }
    // Screenshot pointers are an engine-owned snapshot, not a source texture,
    // rectangle, or permission to dereference any of its arrays.
    return input;
}
} // namespace uevr::ue59_slate
