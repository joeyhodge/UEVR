#pragma once
#include <cstdint>

namespace uevr::vkprobe {
// Approximation only. The original 10-bit target has two alpha bits. A
// transparent destination plus a partial stored alpha provides a bucket,
// not a unique solution. Reject an implausible or non-premultiplied result.
struct SlatePreview {
    static constexpr uint32_t channel(uint32_t x,unsigned shift) noexcept {
        return (x>>shift)&1023u;
    }
    static constexpr unsigned minimum(uint32_t base,uint32_t out) noexcept {
        if (base==out) return 0;
        const auto delta=out>base ? out-base : base-out;
        const auto span=out>base ? 1023u-base : base;
        return (255u*delta+span-1)/span;
    }
    // Zero means keep the ordinary binary-coverage fallback.
    static constexpr uint32_t partial(uint32_t scene,uint32_t final) noexcept {
        const auto bucket=(final>>30)*85u;
        if ((scene>>30) || !bucket || bucket==255 || !((scene^final)&0x3fffffffu)) return 0;
        auto alpha=bucket;
        for (unsigned i=0;i<3;++i) {
            const auto least=minimum(channel(scene,10*i),channel(final,10*i));
            if (least>alpha) alpha=least;
        }
        if (alpha>bucket+42) return 0;
        auto packed=alpha<<24;
        for (unsigned i=0;i<3;++i) {
            const auto b=channel(scene,10*i), c=channel(final,10*i);
            const auto value=(255u*c-(255u-alpha)*b+511u)/1023u;
            if (value>alpha) return 0;
            packed|=value<<(8*i);
        }
        return packed;
    }

    static constexpr bool reproduces(uint32_t scene,uint32_t final,uint32_t pixel) noexcept {
        const auto alpha=pixel>>24;
        if (!alpha || alpha>=255) return false;
        for (unsigned i=0;i<3;++i) {
            const auto v=(pixel>>(8*i))&255;
            const auto c=channel(final,10*i);
            const auto replay=(1023u*v+(255u-alpha)*channel(scene,10*i)+127u)/255u;
            if (v>alpha || replay>c+2 || replay+2<c) return false;
        }
        return true;
    }
};
} // namespace uevr::vkprobe
