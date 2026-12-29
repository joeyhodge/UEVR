#pragma once
#include <cstdint>
#include <windows.h>

namespace uevr::vkprobe {
// VXR5-8 carry QPC microseconds, not XrTime. Short, non-streaming
// diagnostics still carry uptime milliseconds. Never mix the two.
struct FrameClock {
    static constexpr uint64_t tag=uint64_t{1}<<63;
    static constexpr bool precise(uint64_t t) noexcept { return (t&tag)!=0; }
    static constexpr uint64_t encode(uint64_t ticks,uint64_t hz) noexcept {
        constexpr uint64_t scale=1000000;
        if (!ticks || !hz || hz>UINT64_MAX/scale || ticks/hz>=(tag/scale)) return 0;
        const auto us=(ticks/hz)*scale+((ticks%hz)*scale)/hz;
        return us ? tag|us : 0;
    }
    static uint64_t now(bool stream=true) noexcept {
        if (!stream) return GetTickCount64();
        static const uint64_t hz=[] {
            LARGE_INTEGER f{};
            return QueryPerformanceFrequency(&f) && f.QuadPart>0 ? uint64_t(f.QuadPart) : uint64_t{};
        }();
        LARGE_INTEGER t{};
        return QueryPerformanceCounter(&t) && t.QuadPart>0 ? encode(uint64_t(t.QuadPart),hz) : 0;
    }
    static constexpr bool ordered(uint64_t start,uint64_t end) noexcept {
        return start && start!=tag && start<=end && precise(start)==precise(end);
    }
    static constexpr bool within(uint64_t start,uint64_t end,uint32_t ms) noexcept {
        return ordered(start,end) && end-start<=uint64_t(ms)*(precise(end) ? 1000 : 1);
    }
    static constexpr uint64_t ms(uint64_t start,uint64_t end) noexcept {
        return ordered(start,end) ? (end-start)/(precise(end) ? 1000 : 1) : 0;
    }
};
} // namespace uevr::vkprobe
