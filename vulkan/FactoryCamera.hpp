#pragma once
#include "NativeTracking.hpp"
#include "PresentTimeline.hpp"
#include <atomic>
#include <thread>

namespace uevr::vkprobe {
// Only the reserved backend may combine camera control with passive
// presentation metadata. This mode has no VulkanHook or pixel mailbox.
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

    bool prepare() noexcept;
    static void report(const PresentTimeline::Report&,bool installed,bool restored) noexcept;
    void cancel() noexcept {
        stopping.store(true);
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
