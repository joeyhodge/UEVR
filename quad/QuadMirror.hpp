#pragma once

#include "QuadProtocol.hpp"

namespace uevr::quadview {

// A single desktop draw samples the two rectangles of the selected eye from
// the engine's atlas. UVs are normalized within the cropped desktop, not XR.
struct MirrorBlend {
    std::array<float,4> wide, focus, transform, guard;
};
static_assert(sizeof(MirrorBlend) == 16*sizeof(float));

inline std::optional<MirrorBlend> mirror_blend(const Atlas& views, const std::array<XrFovf,4>& fovs,
                                              unsigned eye, Rect crop, uint32_t width, uint32_t height) {
    if (eye >= 2 || !crop.inside(width,height)) { return {}; }
    for (size_t i=0;i<views.size();++i) {
        const auto& r = views[i];
        if (!r.inside(width,height) || r.w < 64 || r.h < 64) { return {}; }
        for (size_t j=0;j<i;++j) { if (r.overlaps(views[j])) { return {}; } }
    }
    const auto& w = views[eye];
    const auto& f = views[eye+2];
    if (crop.x <= w.x || crop.y <= w.y || crop.x+crop.w >= w.x+w.w || crop.y+crop.h >= w.y+w.h) { return {}; }

    // The protocol already proved co-located, co-oriented eyes. Transform the
    // cropped wide ray through both asymmetric projections. NDC Y runs up.
    const auto a = projection(fovs[eye],1.);
    const auto b = projection(fovs[eye+2],1.);
    if (!a || !b) { return {}; }
    const double sx = (*b)[0]/(*a)[0], sy = (*b)[5]/(*a)[5];
    if (!(sx*f.w > w.w && sy*f.h > w.h)) { return {}; }
    const double dx = .5*(1.+(*b)[8] - sx*(1.+(*a)[8]));
    const double dy = .5*(1.-(*b)[9] - sy*(1.-(*a)[9]));
    const double x = dx + sx*(crop.x-w.x)/w.w, y = dy + sy*(crop.y-w.y)/w.h;
    const double extent_x = sx*crop.w/w.w, extent_y = sy*crop.h/w.h;
    if (!(dx <= .001 && dy <= .001 && dx+sx >= .999 && dy+sy >= .999 &&
          x < 1. && y < 1. && x+extent_x > 0. && y+extent_y > 0.)) { return {}; }
    const auto uv = [=](Rect s) {
        return std::array<float,4>{float(s.x)/width,float(s.y)/height,float(s.w)/width,float(s.h)/height};
    };
    const float gx = 1.5f/f.w, gy = 1.5f/f.h;
    return MirrorBlend{uv(crop),uv(f),{float(x),float(y),float(extent_x),float(extent_y)},
                       {gx,gy,1.f-gx,1.f-gy}};
}

} // namespace uevr::quadview
