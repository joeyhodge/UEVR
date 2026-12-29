#pragma once
#include "StereoLayout.hpp"
#include "Startup.hpp"
#include <atomic>
#include <intrin.h>

namespace uevr::vkprobe {
// Only the isolated Vulkan backend, before UEngine::Init. Ask Unreal to
// construct and own the stereo device at its normal game-thread boundary.
// Never fabricate a TSharedPtr, run engine startup on the camera worker,
// or replace an existing XR provider.
struct StereoStartup {
    enum class State : unsigned { idle, preparing, armed, refused, created, cancelled, starting };
    using Init = bool(*)(void*);
    std::atomic<State> state{};
    uintptr_t module{}, table{}, slot{}, caller{}, engine{}, cvar{}, stereo{}, manager{}, offset{};
    uintptr_t rhi{}, vk{};
    const DWORD* thread{};
    Init original{};
    void* target{};

    static StereoStartup& get() noexcept {
        static StereoStartup instance;
        return instance;
    }
    static bool requested() noexcept {
        wchar_t value[2]{};
        return GetEnvironmentVariableW(L"UEVR_VULKAN_ENGINE_STEREO",value,2)==1 && value[0]==L'1';
    }
    template<typename T> static T read(uintptr_t address) noexcept {
        T value{};
        SIZE_T size{};
        return address && ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<const void*>(address),
            &value,sizeof(T),&size) && size==sizeof(T) ? value : T{};
    }
    struct Owners { uintptr_t device, ref, system, system_ref; };
    static bool empty(uintptr_t address) noexcept {
        Owners value{};
        SIZE_T size{};
        return ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<void*>(address),&value,sizeof(value),&size) &&
               size==sizeof(value) && !value.device && !value.ref && !value.system && !value.system_ref;
    }
    bool owned(uintptr_t self) const noexcept {
        const auto dynamic=read<uintptr_t>(rhi);
        return self && read<uintptr_t>(engine)==self && read<uintptr_t>(self)==table &&
            (vk!=module || read<uintptr_t>(dynamic)==module+0x10624528) &&
            GetCurrentThreadId()==*thread && active_rhi(reinterpret_cast<void*>(rhi),
                reinterpret_cast<HMODULE>(vk),nullptr,nullptr)==ActiveRhi::vulkan;
    }
    bool replace(Init from,Init to) const noexcept {
        const auto ptr=reinterpret_cast<void**>(slot);
        MEMORY_BASIC_INFORMATION m{};
        if (VirtualQuery(ptr,&m,sizeof(m))!=sizeof(m) || m.State!=MEM_COMMIT || m.Type!=MEM_IMAGE ||
            uintptr_t(m.AllocationBase)!=module || m.Protect!=PAGE_READONLY) return false;
        DWORD old{},unused{};
        if (!VirtualProtect(ptr,sizeof(*ptr),PAGE_READWRITE,&old)) return false;
        auto* a=reinterpret_cast<void*>(from);
        auto* b=reinterpret_cast<void*>(to);
        const bool swapped=InterlockedCompareExchangePointer(ptr,b,a)==a;
        if (VirtualProtect(ptr,sizeof(*ptr),old,&unused)) return swapped;
        if (swapped && from==original) InterlockedCompareExchangePointer(ptr,a,b);
        VirtualProtect(ptr,sizeof(*ptr),old,&unused);
        return false;
    }

    // Both reviewed factories cache TConsoleVariableData<int32> during
    // their first call. Only borrow the zero game-thread value, not the
    // render mirror, CVar flags, command line or any persisted settings.
    template<class F> static bool request_device(volatile LONG* data,F init,bool& restored) noexcept {
        restored=false;
        MEMORY_BASIC_INFORMATION page{};
        if (!data || uintptr_t(data)%alignof(LONG) ||
            VirtualQuery(const_cast<LONG*>(data),&page,sizeof(page))!=sizeof(page) ||
            page.State!=MEM_COMMIT || page.Type!=MEM_PRIVATE || page.Protect!=PAGE_READWRITE ||
            uintptr_t(data)+2*sizeof(LONG)>uintptr_t(page.BaseAddress)+page.RegionSize ||
            data[1] || InterlockedCompareExchange(data,1,0)!=0) return false;
        const bool result=init();
        restored=InterlockedCompareExchange(data,0,1)==1;
        return result;
    }
    static __declspec(noinline) bool initialize(void* object) noexcept {
        auto& s=get();
        State expected=State::armed;
        if (!s.state.compare_exchange_strong(expected,State::starting)) return s.original(object);
        struct Finish {
            StereoStartup& startup;
            ~Finish() { if (!startup.target) startup.state.store(State::refused); }
        } finish{s};
        const bool detached=s.replace(&initialize,s.original);
        const auto self=uintptr_t(object);
        if (!detached || uintptr_t(_ReturnAddress())!=s.caller || !s.owned(self) ||
            !empty(self+s.offset)) return s.original(object);
        if (s.original(object)) return true;
        if (!s.owned(self) || !empty(self+s.offset)) return false;
        bool restored{};
        const auto data=read<volatile LONG*>(s.cvar);
        const bool result=request_device(data,[&]() noexcept { return s.original(object); },restored);
        if (!result || !restored || data!=read<volatile LONG*>(s.cvar) || !s.owned(self)) return result;
        const auto owner=read<Owners>(self+s.offset);
        struct Device { uintptr_t stereo,manager; unsigned char fields[20]; int views; bool layered; };
        static_assert(offsetof(Device,views)==0x24 && offsetof(Device,layered)==0x28);
        const auto device=read<Device>(owner.device);
        if (owner.device && owner.ref && !owner.system && !owner.system_ref &&
            device.stereo==s.stereo && device.manager==s.manager && device.views==2 && !device.layered) {
            s.target=reinterpret_cast<void*>(owner.device);
            s.state.store(State::created);
        }
        return result;
    }
    void cancel() noexcept {
        State expected=State::armed;
        if (state.compare_exchange_strong(expected,State::cancelled)) replace(&initialize,original);
    }
    bool accepts(void* device) const noexcept {
        const auto status=state.load(std::memory_order_acquire);
        return status==State::idle || (status==State::created && target==device);
    }
    bool arm(const StereoLayout& layout,uintptr_t base,bool epic) noexcept {
        State expected=State::idle;
        if (!layout.ready() || !base || !state.compare_exchange_strong(expected,State::preparing)) return false;
        thread=layout.thread;
        stereo=layout.vtable;
        if (epic) {
            // CL 588266: UFGGameEngine overrides Tick, but imports
            // UEngine::InitializeHMDDevice through its own virtual thunk.
            constexpr ImageIdentity game{0x1c4d000,{0xbc90f2b9,0xae86,0xf29a,{0x2f,0xd0,0x33,0x77,0x82,0x82,0xd2,0x1f}}};
            module=uintptr_t(GetModuleHandleW(L"FactoryGameEGS-FactoryGame-Win64-Shipping.dll"));
            const auto commands=GetModuleHandleW(L"FactoryGameEGS-RHI-Win64-Shipping.dll");
            vk=uintptr_t(GetModuleHandleW(L"FactoryGameEGS-VulkanRHI-Win64-Shipping.dll"));
            if (!commands || !vk || !game.matches(module) ||
                read<uintptr_t>(module+0xeffcb0)!=base+0x1680640 ||
                std::memcmp(reinterpret_cast<void*>(module+0xecf7dc),"\xff\x25\xce\x04\x03\x00",6) ||
                std::memcmp(reinterpret_cast<void*>(base+0x16807a6),"\x48\x8b\x35\xab\x06\xaf\x00",7)) return false;
            rhi=uintptr_t(GetProcAddress(commands,"?GDynamicRHI@@3PEAVFDynamicRHI@@EA"));
            table=module+0x10f7d88;
            slot=table+0x440;
            original=reinterpret_cast<Init>(module+0xecf7dc);
            caller=base+0x167d5af;
            engine=base+0x21707b8;
            cvar=base+0x2170e58;
            offset=0x1008;
            manager=base+0x1c70430;
        } else {
            if (StereoLayout::development(base).vtable!=stereo ||
                std::memcmp(reinterpret_cast<void*>(base+0x6533369),"\x48\x8b\x3d\x08\xf7\x9c\x0c",7)) return false;
            module=vk=base;
            rhi=base+0x12f27a68;
            table=base+0xfb4bb40;
            slot=table+0x430;
            original=reinterpret_cast<Init>(base+0x65332e0);
            caller=base+0x652f570;
            engine=base+0x12f02020;
            cvar=base+0x12f02a78;
            offset=0x1170;
            manager=base+0xff2c2d8;
        }
        const auto call=reinterpret_cast<const uint8_t*>(caller-6);
        HMODULE keep{};
        if (!rhi || call[0]!=0xff || call[1]!=0x90 || read<uint32_t>(caller-4)!=slot-table ||
            read<Init>(slot)!=original || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_PIN,reinterpret_cast<LPCWSTR>(&initialize),&keep)) return false;
        state.store(State::armed);
        if (replace(original,&initialize)) return true;
        state.store(State::refused);
        return false;
    }
};
} // namespace uevr::vkprobe
