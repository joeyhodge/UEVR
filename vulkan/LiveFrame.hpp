#pragma once
#include "Frame.hpp"
#include "Tracking.hpp"
#include <windows.h>
#include <cstddef>
#include <cwchar>

namespace uevr::vkprobe {
struct GpuOffer {
    uint64_t size{}, alignment{};
    uint32_t type{};
    unsigned char driver[VK_UUID_SIZE]{};
    static constexpr uint64_t ready(uint64_t serial) noexcept {
        // Serial 1 carries only the immutable device and format negotiation.
        return serial>=2 && serial<=UINT64_MAX/2 ? 2*serial-3 : 0;
    }
};

// Private, one-producer/one-consumer mailbox. Created by the launcher for
// one test only. No pointers, game handles or command buffers cross processes.
struct LiveFrame {
    static constexpr uint32_t capacity = 2048 * 1152 * 4;
    enum : LONG { available, writing, ready, reading };
    volatile LONG state{}, stop{}, owner{};
    uint32_t api{};
    char uuid[2 * VK_UUID_SIZE + 1]{};
    FrameHeader header{};
    uint64_t generation{}, source{}, serial{}, timestamp{};
    volatile LONG pose_lock{}, tracking{};
    TrackingSample requested{};
    TrackedPair rendered{};
    // The camera-only Shipping test has no image authority. Its pose
    // acknowledgement cannot be confused with a captured frame.
    volatile LONG camera_test{}, camera_lock{};
    DWORD camera_pid{};
    TrackedPair acknowledged{};
    bool camera_pair(TrackedPair& pair, bool write) noexcept {
        if (InterlockedCompareExchange(&camera_lock,1,0)) return false;
        if (write) acknowledged = pair;
        else pair = acknowledged;
        InterlockedExchange(&camera_lock,0);
        return true;
    }
    bool exchange_pose(TrackingSample& sample, bool write) noexcept {
        if (InterlockedCompareExchange(&pose_lock, 1, 0)) return false;
        if (write) requested = sample;
        else sample = requested;
        InterlockedExchange(&pose_lock, 0);
        return true;
    }
    alignas(64) unsigned char pixels[capacity * 2];
    GpuOffer offer{};
    volatile LONG gpu_ready{};
    // Factory presentations are not contiguous. Never use their serial
    // as a shared semaphore value, nor a semaphore value as a pose ID.
    uint32_t factory_gpu{};
    uint64_t transfer_serial{};
    // A long-running host must negotiate on both sides and renew its
    // lease. The original short exercises leave these fields at zero.
    // A VXR1-4 peer would interpret microseconds as uptime milliseconds.
    static constexpr LONG openxr_version=0x35525856; // VXR5
    volatile LONG client_version{}, backend_version{};
    alignas(8) volatile LONG64 heartbeat{};
    // Append only. VXR5 clients do not request or assert renderer evidence.
    static constexpr LONG receipt_version=0x36525856; // VXR6
    volatile LONG verified_draws{}, refused_draws{}, last_refusal{};
    // Split modes are separate contracts, not a bit on an ordinary pose.
    // Never fall back to accepting a packed unsplit draw on an older peer.
    static constexpr LONG linked_version=0x37525856, sequential_version=0x38525856;
    volatile LONG split_draws{}, renderer_calls{};
    volatile LONG timing{};
    // One writer under mailbox ownership. Never a source of display authority.
    struct Timing {
        uint64_t staged{}, submit{}, published{}, export_ns{};
    } times{};
    static constexpr bool split(LONG v) noexcept {
        return v==linked_version || v==sequential_version;
    }
    static constexpr bool receipts(LONG v) noexcept { return v==receipt_version || split(v); }
    bool permits_split(LONG version) noexcept {
        return split(version) && client_version==version && backend_version==version &&
               tracking==1 && !stopped();
    }
    bool streaming_version() const noexcept {
        return backend_version==client_version &&
               (client_version==openxr_version || receipts(client_version));
    }
    static bool host_requested() noexcept {
        wchar_t option[2]{};
        return GetEnvironmentVariableW(L"UEVR_VULKAN_OPENXR",option,2)==1 && option[0]==L'1';
    }
    void pulse() noexcept { InterlockedExchange64(&heartbeat,LONG64(GetTickCount64())); }
    bool alive(uint64_t now) noexcept {
        const auto t=uint64_t(InterlockedCompareExchange64(&heartbeat,0,0));
        return t && (t<=now ? now-t<10000 : t-now<=50);
    }
    bool negotiate(bool requested,bool gpu) noexcept {
        if (backend_version || stopped()) return false;
        const auto version=InterlockedCompareExchange(&client_version,0,0);
        if (!requested) return !version && !timing;
        if (!gpu || (version!=openxr_version && !receipts(version)) ||
            !alive(GetTickCount64()) || !FrameClock::now() || (timing!=0 && timing!=1) ||
            verified_draws || refused_draws || last_refusal || split_draws || renderer_calls) return false;
        if (split(version)) {
            wchar_t value[2]{};
            if (GetEnvironmentVariableW(L"UEVR_VULKAN_ALLOW_SPLIT",value,2)!=1 || value[0]!=L'1') return false;
        }
        return InterlockedCompareExchange(&backend_version,version,0)==0;
    }

    static bool supports(FrameHeader h) noexcept {
        return h.bytes() && h.width <= 2048 && h.height <= 1152 && !(h.width & 1) &&
               h.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    }
    static bool factory_extent(FrameHeader h) noexcept {
        // Each packed eye must fit, including odd client heights after maximize.
        return supports(h) && h.width>=640 && h.height>=360 && h.bytes()<=capacity;
    }
    bool take(LONG from, LONG to) noexcept {
        return InterlockedCompareExchange(&state, to, from) == from;
    }
    bool stopped() noexcept { return InterlockedCompareExchange(&stop, 0, 0) != 0; }
    void close() noexcept { InterlockedExchange(&stop, 1); }
};
static_assert(sizeof(LiveFrame) <= 20 * 1024 * 1024);
// The launcher can only signal stop if interrupted before the host exits.
static_assert(offsetof(LiveFrame,stop)==4 && sizeof(LONG)==4);

struct LiveChannel {
    HANDLE mapping{};
    LiveFrame* frame{};
    wchar_t lease[33]{};
    LiveChannel() = default;
    LiveChannel(const LiveChannel&) = delete;
    ~LiveChannel() {
        if (frame) UnmapViewOfFile(frame);
        if (mapping) CloseHandle(mapping);
    }
    bool open() noexcept {
        wchar_t nonce[33]{};
        if (GetEnvironmentVariableW(L"UEVR_VULKAN_LIVE",nonce,33)!=32) return false;
        return open(nonce);
    }
    bool open(const wchar_t* nonce) noexcept {
        wchar_t name[80]{};
        if (mapping || !nonce || std::wcslen(nonce)!=32 ||
            std::wcsspn(nonce, L"0123456789abcdef") != 32) return false;
        swprintf_s(name, L"Local\\UEVR_Vulkan_%ls", nonce);
        mapping = OpenFileMappingW(FILE_MAP_WRITE, FALSE, name);
        if (mapping) frame = static_cast<LiveFrame*>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, sizeof(LiveFrame)));
        if (frame) std::memcpy(lease,nonce,sizeof(lease));
        return frame != nullptr;
    }
};
} // namespace uevr::vkprobe
