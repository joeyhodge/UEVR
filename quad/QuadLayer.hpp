#pragma once

#include "QuadProtocol.hpp"
#include <filesystem>

namespace uevr::quadview {

// Lifetime is limited to loader discovery and xrCreateInstance. Never install a
// machine-wide layer, change XR_RUNTIME_JSON, or replace someone else's path.
class LayerScope final {
public:
    LayerScope() = default;
    ~LayerScope();
    LayerScope(const LayerScope&) = delete;
    LayerScope& operator=(const LayerScope&) = delete;

    bool prepare(const std::filesystem::path& directory) noexcept;
    LayerSupport discover() const;
    void reset() noexcept;
    bool owns_path() const noexcept;
private:
    std::wstring m_path;
    bool m_owns_mask{};
};

struct Candidate {
    XrInstance instance{};
    XrSystemId system{};
    Config config{};
    bool view_changes{};
};
const Runtime& loader();
// Only returns an instance after exact layer, system, configuration and size checks.
// The caller owns a successful result; errors do not alter the stereo descriptor.
std::optional<Candidate> create_candidate(LayerScope& scope, const XrInstanceCreateInfo& stereo,
                                          bool simulator = false);
} // namespace uevr::quadview
