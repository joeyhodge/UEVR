#pragma once

#include <cstdint>

namespace uevr::ue60 {

enum class MissingSlate { Legacy, Retry, RecoverPublished };

constexpr MissingSlate missing_slate(bool managed_openxr, uint64_t generation) noexcept {
    if (!managed_openxr) { return MissingSlate::Legacy; }
    return generation ? MissingSlate::RecoverPublished : MissingSlate::Retry;
}

// First binding has nothing to retire. A same-size replacement and a repair
// of missing views both destroy descriptor heaps, even without a resize.
constexpr bool replacing_borrowed_scene(const void* bound, const void* incoming, bool views_ready) noexcept {
    return bound && (bound != incoming || !views_ready);
}

enum class PendingTarget { None, Scene, Slate };

template<class Retired>
PendingTarget pending_target(bool replace_scene, bool replace_slate, Retired&& retired) {
    if ((!replace_scene && !replace_slate) || retired()) { return PendingTarget::None; }
    return replace_scene ? PendingTarget::Scene : PendingTarget::Slate;
}

} // namespace uevr::ue60
