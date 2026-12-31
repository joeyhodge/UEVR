#pragma once

#include "QuadProtocol.hpp"
#include <algorithm>
#include <cmath>

namespace uevr::quadview::baseball {

// Crowd visibility uses one frustum. The marker pass samples its center
// by normalized UV, but uses integer Load for its neighbors. Both angular
// coverage AND the pixel grid must match before selecting the XR windows.
struct Windows {
    XrFovf common{};
    Atlas visible{};
};

inline bool equal(const XrFovf& a, const XrFovf& b) {
    return a.angleLeft == b.angleLeft && a.angleRight == b.angleRight &&
           a.angleUp == b.angleUp && a.angleDown == b.angleDown;
}

// Cropping cannot compensate for a rotation between the two optical axes.
inline bool parallel(const Views& v) {
    const auto& a = v[0].pose.orientation;
    for (const auto& eye : v) {
        const auto& b = eye.pose.orientation;
        const auto sign = a.x*b.x + a.y*b.y + a.z*b.z + a.w*b.w < 0 ? -1.f : 1.f;
        if (!(std::abs(a.x-sign*b.x) < .00001f && std::abs(a.y-sign*b.y) < .00001f &&
              std::abs(a.z-sign*b.z) < .00001f && std::abs(a.w-sign*b.w) < .00001f)) { return false; }
    }
    return true;
}

struct Plan {
    std::array<XrFovf,4> requested{};
    Atlas raster{};
    Windows windows{};

    bool matches(const Views& v) const {
        for (size_t i=0; i<v.size(); ++i) {
            if (!equal(requested[i],v[i].fov)) { return false; }
        }
        return true;
    }

    bool accepts(const Windows& w) const {
        return equal(w.common,windows.common) && w.visible == windows.visible;
    }
};

// Split the existing allocation, not the display FOV. A live scale reduction
// applies to all four views: independent sizes reintroduce the second outline.
inline std::optional<Plan> make_plan(const Views& views, const Atlas& original, const Atlas& current,
                                     uint32_t width, uint32_t height) {
    if (!width || width > 16384 || !height || height > 16384 ||
        !valid(views, XR_VIEW_STATE_POSITION_VALID_BIT | XR_VIEW_STATE_ORIENTATION_VALID_BIT) ||
        !parallel(views)) { return {}; }
    Plan p{};
    uint32_t grid_w = width/2, grid_h = height/2;
    for (unsigned i=0; i<4; ++i) {
        if (!original[i].inside(width,height) || !current[i].inside(width,height) ||
            original[i].w < 64 || original[i].h < 64 || current[i].w < 64 || current[i].h < 64) { return {}; }
        grid_w = (std::min)(grid_w, (width/2)*current[i].w/original[i].w);
        grid_h = (std::min)(grid_h, (height/2)*current[i].h/original[i].h);
        p.requested[i] = views[i].fov;
    }
    grid_w &= ~7u;
    grid_h &= ~7u;
    if (grid_w < 64 || grid_h < 64) { return {}; }
    const auto& left = p.requested[0];
    const auto& right = p.requested[1];
    const float radius = (std::max)({-left.angleLeft,left.angleRight,-right.angleLeft,right.angleRight});
    p.windows.common = {-radius,radius,(std::max)(left.angleUp,right.angleUp),
                                      (std::min)(left.angleDown,right.angleDown)};
    const auto outer = projection(p.windows.common,1.);
    if (!outer || !(left.angleLeft < 0 && left.angleRight > 0 && right.angleLeft < 0 &&
        right.angleRight > 0 && left.angleUp > 0 && right.angleUp > 0 &&
        left.angleDown < 0 && right.angleDown < 0)) { return {}; }

    for (unsigned i=0; i<4; ++i) {
        const auto m = projection(p.requested[i],1.);
        if (!m) { return {}; }
        // Map the angular edges of the requested frustum into the common
        // render in tangent space. Y grows downwards in the image.
        const double sx = (*outer)[0]/(*m)[0], sy = (*outer)[5]/(*m)[5];
        const double x = .5*(1.+(*outer)[8] - sx*(1.+(*m)[8]));
        const double y = .5*(1.-(*outer)[9] - sy*(1.-(*m)[9]));
        if (!(sx>0. && sy>0. && x>=-1.e-6 && y>=-1.e-6 &&
              x+sx<=1.000001 && y+sy<=1.000001)) { return {}; }
        auto& r = p.raster[i];
        r = {(i&1u)*grid_w, (i/2u)*grid_h, grid_w, grid_h};
        if (!r.inside(width,height)) { return {}; }
        const auto x0 = uint32_t(x*r.w+.5), x1 = uint32_t((x+sx)*r.w+.5);
        const auto y0 = uint32_t(y*r.h+.5), y1 = uint32_t((y+sy)*r.h+.5);
        if (x1<x0+64 || y1<y0+64 || x1>r.w || y1>r.h) { return {}; }
        p.windows.visible[i] = {r.x+x0,r.y+y0,x1-x0,y1-y0};
    }
    return p;
}

} // namespace uevr::quadview::baseball
