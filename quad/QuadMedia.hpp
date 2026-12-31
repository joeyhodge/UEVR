#pragma once

#include <openxr/openxr.h>
#include <cstdint>
#include <span>
#include <vector>

namespace uevr::quadview {

// The renderer can omit its normal stereo projection without disqualifying
// an independently copied, opaque movie. A toggle alone is not a receipt.
constexpr bool media_session(uint64_t ticket, uint64_t epoch, bool ready, bool visible, bool blocked) {
    return ticket && ticket == epoch && ready && visible && !blocked;
}

// Only the checked opaque layer can replace the scene. In particular, the
// raw submitted layer vector can still contain a movie whose owner changed.
inline void compose(std::vector<XrCompositionLayerBaseHeader*>& layers,
                    std::span<XrCompositionLayerBaseHeader* const> extras,
                    XrCompositionLayerProjection* projection, XrSwapchain reserved,
                    const XrCompositionLayerQuad* movie) {
    layers.clear();
    if (movie && reserved && movie->subImage.swapchain == reserved) {
        layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader*>(
            const_cast<XrCompositionLayerQuad*>(movie)));
    } else if (projection) {
        layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader*>(projection));
    } else {
        return;
    }
    for (auto* layer : extras) {
        if (!layer) { continue; }
        if (layer->type == XR_TYPE_COMPOSITION_LAYER_QUAD) {
            if (reserved && reinterpret_cast<const XrCompositionLayerQuad*>(layer)->subImage.swapchain == reserved) { continue; }
        } else if (layer->type == XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR) {
            if (reserved && reinterpret_cast<const XrCompositionLayerCylinderKHR*>(layer)->subImage.swapchain == reserved) { continue; }
        } else { continue; }
        layers.push_back(layer);
    }
}

} // namespace uevr::quadview
