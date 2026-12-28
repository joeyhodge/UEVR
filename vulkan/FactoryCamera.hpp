#pragma once
#include "NativeTracking.hpp"
#include "PresentTimeline.hpp"
#include "FactoryFrames.hpp"
#include <atomic>
#include <memory>
#include <thread>

namespace uevr::vkprobe {
// Camera-only by default. Frame reads require a separate session and
// matching consumer opt-in as well as the verified marker imports.
bool factory_observer_requested() noexcept;

struct FactoryCamera {
    HANDLE trigger{};
    HMODULE core{};
    const volatile DWORD* render_thread{};
    const volatile uint64_t* render_frame{};
    std::atomic_bool stopping{}, active{};
    std::thread worker;
    unsigned reports{};
    bool correlate{};
    std::unique_ptr<FactoryFrames> frames;

    bool prepare() noexcept;
    static void report_startup(unsigned state) noexcept;
    static void report(const PresentTimeline::Report&,bool installed,bool restored) noexcept;
    static void results(const FactoryFrames&) noexcept;
    void cancel() noexcept {
        stopping.store(true);
        if (frames) frames->cancel();
        if (trigger) SetEvent(trigger);
    }
    uint64_t owner_frame() const noexcept {
        // An RHI worker can be several frames behind. Sampling the game
        // counter or the latest pose there would mislabel queued work.
        if (!active.load() || stopping.load() || !render_thread || !render_frame ||
            GetCurrentThreadId()!=*render_thread) return 0;
        return *render_frame;
    }
    ~FactoryCamera() {
        cancel();
        if (worker.joinable()) worker.join();
        if (trigger) CloseHandle(trigger);
        if (core) FreeLibrary(core);
    }
};
} // namespace uevr::vkprobe
