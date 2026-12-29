#include "Probe.hpp"
#include "ImageNames.hpp"
#include "Transfer.hpp"
#include "Readback.hpp"
#include "SlateTrace.hpp"
#include "ClassicTrace.hpp"
#include "VulkanHook.hpp"
#include "Target.hpp"
#ifdef UEVR_ENABLE_VULKAN
#include "FactoryCamera.hpp"
#include "FactoryMarkers.hpp"
#endif

#include <vulkan/vk_layer.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <memory>
#include <new>
#include <optional>

namespace {
using namespace uevr::vkprobe;

struct Guard {
    SRWLOCK& lock;
    explicit Guard(SRWLOCK& l) noexcept : lock{l} { AcquireSRWLockExclusive(&lock); }
    ~Guard() { ReleaseSRWLockExclusive(&lock); }
    Guard(const Guard&) = delete;
};

struct Log {
    SRWLOCK lock = SRWLOCK_INIT;
    HANDLE file{INVALID_HANDLE_VALUE};
    unsigned users{};
    std::unique_ptr<wchar_t[]> log_path;
    std::atomic_bool claimed{};

    bool attach() noexcept {
        if (!is_target()) {
            return false;
        }
        Guard guard{lock};
        if (!users) {
            // The loader can unload us between instances in one process.
            // A new file also scopes device/generation IDs to a single lifetime.
            std::unique_ptr<wchar_t[]> path{new (std::nothrow) wchar_t[32768]};
            if (!path) {
                return false;
            }
            const DWORD len = GetEnvironmentVariableW(L"UEVR_VULKAN_LOG_DIR", path.get(), 32768);
            LARGE_INTEGER now{};
            if (!len || len >= 32768 - 64 || !QueryPerformanceCounter(&now) ||
                swprintf_s(path.get() + len, 32768 - len, L"\\presentation-%lu-%020lld.log",
                           GetCurrentProcessId(), now.QuadPart) < 0) {
                return false;
            }
            file = CreateFileW(path.get(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                               CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE) {
                return false;
            }
            log_path = std::move(path);
        }
        ++users;
        return true;
    }

    void save(const Readback& capture, uint64_t id) noexcept {
        const auto& p = capture.proof;
        auto path = std::unique_ptr<wchar_t[]>{new (std::nothrow) wchar_t[32768]};
        if (!path || !log_path || swprintf_s(path.get(), 32768, L"%ls.%llu.%llu.vkf",
                                            log_path.get(), id, p.generation) < 0) return;
        const auto output = CreateFileW(path.get(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (output == INVALID_HANDLE_VALUE) return;
        DWORD count{};
        const auto bytes = capture.frame.bytes();
        const bool ok = WriteFile(output, &capture.frame, sizeof(FrameHeader), &count, nullptr) &&
            count == sizeof(FrameHeader) && WriteFile(output, capture.mapped, bytes, &count, nullptr) && count == bytes;
        if (CloseHandle(output) && ok) {
            write("event=frame device=%llu generation=%llu source=%llu extent=%ux%u format=%d bytes=%u completion=device_idle scene=composite_candidate\n",
                  id, p.generation, p.source, p.extent.width, p.extent.height, int(p.format), bytes);
        }
    }

    void detach() noexcept {
        Guard guard{lock};
        if (--users == 0) {
            CloseHandle(file);
            file = INVALID_HANDLE_VALUE;
        }
    }

    template<class... Args>
    void write(const char* format, Args... args) noexcept {
        char line[1024];
        const int n = _snprintf_s(line, sizeof(line), _TRUNCATE, format, args...);
        if (n > 0) {
            for (int i = 0; i < n - 1; ++i) {
                if (line[i] == '\r' || line[i] == '\n') {
                    line[i] = ' ';
                }
            }
            Guard guard{lock};
            DWORD written{};
            WriteFile(file, line, static_cast<DWORD>(n), &written, nullptr);
        }
    }
} trace;

std::atomic_uint64_t next_id{1};

// Vulkan dispatchable children share the parent's dispatch table pointer.
// Vulkan requires the application to keep the parent alive throughout a call.
// Link records only at creation/destruction; never hold locks into the loader.
template<class T>
struct Dispatch {
    inline static SRWLOCK lock = SRWLOCK_INIT;
    inline static T* head{};
    T* next{};
    const void* key{};

    static const void* dispatch_key(const void* object) noexcept {
        const void* result{};
        if (object) {
            std::memcpy(&result, object, sizeof(result));
        }
        return result;
    }

    static T* get(const void* object) noexcept {
        const auto k = dispatch_key(object);
        AcquireSRWLockShared(&lock);
        T* record = head;
        while (record && record->key != k) {
            record = record->next;
        }
        ReleaseSRWLockShared(&lock);
        return record;
    }

    void add(const void* object) noexcept {
        key = dispatch_key(object);
        Guard guard{lock};
        next = head;
        head = static_cast<T*>(this);
    }

    void remove() noexcept {
        Guard guard{lock};
        for (auto** it = &head; *it; it = &(*it)->next) {
            if (*it == this) {
                *it = next;
                break;
            }
        }
    }
};

struct Instance : Dispatch<Instance> {
    uint64_t id{};
    VkInstance instance{};
    PFN_vkGetInstanceProcAddr gipa{};
    PFN_GetPhysicalDeviceProcAddr physical{};
    PFN_vkDestroyInstance destroy{};
    std::atomic<PFN_vkSetDebugUtilsObjectNameEXT> debug_name{};
    std::atomic<PFN_vkDebugMarkerSetObjectNameEXT> marker_name{};
    uint32_t api{};
    bool legacy_identity{};
    bool observing{};
    bool track_images{};
    bool transfers{};
    bool trace_slate{};
    bool classic{};
#ifdef UEVR_ENABLE_VULKAN
    bool factory_camera{};
#endif
    std::atomic<PFN_vkCmdBeginRenderPass2KHR> pass2{};
    std::atomic<PFN_vkCreateRenderPass2KHR> create_pass2{};
#if defined(VK_VERSION_1_4)
    std::atomic<PFN_vkCmdBindIndexBuffer2> index2{}, index2_khr{};
#endif
    bool live{};
    std::atomic<PFN_vkCmdEndRendering> end_rendering{};
    std::atomic<PFN_vkCmdEndRenderingKHR> end_rendering_khr{};
    std::atomic<PFN_vkCmdBeginDebugUtilsLabelEXT> begin_label{};
    std::atomic<PFN_vkCmdEndDebugUtilsLabelEXT> end_label{};
    std::atomic<PFN_vkCmdBeginRendering> rendering{};
    std::atomic<PFN_vkCmdBeginRenderingKHR> rendering_khr{};
    uint32_t snapshot_after{};
};

struct Device : Dispatch<Device> {
    Instance* parent{};
    PFN_vkGetDeviceProcAddr gdpa{};
    PFN_vkDestroyDevice destroy{};
    PFN_vkCreateImage create_image{};
    PFN_vkDestroyImage destroy_image{};
    PFN_vkSetDebugUtilsObjectNameEXT debug_name{};
    PFN_vkDebugMarkerSetObjectNameEXT marker_name{};
    std::unique_ptr<ImageNames> names;
    std::unique_ptr<Transfer> transfers;
    std::unique_ptr<SlateTrace> slate;
    std::unique_ptr<ClassicTrace> classic;
#ifdef UEVR_ENABLE_VULKAN
    std::unique_ptr<FactoryCamera> camera;
#endif
    PFN_vkCreateFramebuffer create_fb{};
    PFN_vkDestroyFramebuffer destroy_fb{};
    PFN_vkCmdBeginRenderPass pass{};
    PFN_vkCmdBeginRenderPass2KHR pass2{};
    PFN_vkCmdEndRenderPass end_pass{};
    PFN_vkCmdBindPipeline bind_graphics{};
    PFN_vkCmdBindIndexBuffer index{};
#if defined(VK_VERSION_1_4)
    PFN_vkCmdBindIndexBuffer2 index2{}, index2_khr{};
#endif
    PFN_vkCreateGraphicsPipelines create_pipelines{};
    PFN_vkDestroyPipeline destroy_pipeline{};
    PFN_vkCreateRenderPass create_pass{};
    PFN_vkCreateRenderPass2KHR create_pass2{};
    PFN_vkDestroyRenderPass destroy_pass{};
    std::unique_ptr<VulkanHook> live;
    PFN_vkCmdEndRendering end_rendering{};
    PFN_vkCmdEndRenderingKHR end_rendering_khr{};
    PFN_vkCmdSetViewport viewport{};
    PFN_vkCmdSetScissor scissor{};
    PFN_vkCmdDrawIndexed indexed{};
    PFN_vkCmdDraw draw{};
    PFN_vkCreateImageView create_view{};
    PFN_vkDestroyImageView destroy_view{};
    PFN_vkCmdBeginDebugUtilsLabelEXT begin_label{};
    PFN_vkCmdEndDebugUtilsLabelEXT end_label{};
    PFN_vkCmdBeginRendering rendering{};
    PFN_vkCmdBeginRenderingKHR rendering_khr{};
    PFN_vkBeginCommandBuffer begin_command{};
    PFN_vkCmdCopyImage copy_image{};
    PFN_vkCmdBlitImage blit_image{};
    PFN_vkQueueSubmit submit{};
    PFN_vkDeviceWaitIdle wait_idle{};
    Readback readback{};
    PFN_vkGetDeviceQueue get_queue{};
    PFN_vkGetDeviceQueue2 get_queue2{};
    PFN_vkCreateSwapchainKHR create_chain{};
    PFN_vkDestroySwapchainKHR destroy_chain{};
    PFN_vkGetSwapchainImagesKHR get_images{};
    PFN_vkAcquireNextImageKHR acquire{};
    PFN_vkAcquireNextImage2KHR acquire2{};
#ifdef VK_KHR_swapchain_maintenance1
    PFN_vkReleaseSwapchainImagesKHR release_khr{};
#endif
#ifdef VK_EXT_swapchain_maintenance1
    PFN_vkReleaseSwapchainImagesEXT release_ext{};
#endif
    PFN_vkQueuePresentKHR present{};
    SRWLOCK observations = SRWLOCK_INIT;
    DeviceProbe probe{};
    bool observing{};

    void named(uint64_t handle, const char* label) noexcept {
        if (transfers && names) {
            Guard guard{observations};
            if (auto* r = names->slot(handle, false)) {
                r->rendering_back_buffer = label && std::strcmp(label, "RenderingBackBuffer") == 0;
            }
        }
        if (const auto* category = ImageNames::classify(label)) {
            Guard guard{observations};
            if (names && !probe.lost) {
                if (const auto* image = names->name(handle, category)) {
                    trace.write("event=image_label device=%llu image_id=%llu category=%s extent=%ux%u "
                                "format=%d layers=%u samples=%u usage=0x%x scene=unverified\n",
                                probe.id, image->id, category, image->extent.width, image->extent.height,
                                int(image->format), image->layers, unsigned(image->samples), image->usage);
                } else if (std::strcmp(category, "VulkanBackBuffer") == 0) {
                    if (const auto wsi = probe.label_wsi(handle)) {
                        trace.write("event=wsi_label device=%llu generation=%llu image=%u category=VulkanBackBuffer scene=unverified\n",
                                    probe.id, wsi.generation, wsi.index);
                    }
                }
            }
        }
    }

#ifdef UEVR_ENABLE_VULKAN
    // A verified export can become ready while the driver handles a
    // submission. Use the next already-serialized queue boundary, not a
    // worker submit, and never hold the observation lock across the driver.
    void pump_export(VkQueue q,FactoryGpu::Boundary where) noexcept {
        if (!camera || !camera->frames) return;
        auto& f=*camera->frames;
        if (f.output.phase.load(std::memory_order_relaxed)==FactoryGpu::Phase::queued &&
            camera->active.load() && !camera->stopping.load() && f.armed.load() && !f.failed.load())
            f.output.pump(q,where);
    }
#endif

    void event(Event e, uint64_t generation, VkResult result) noexcept {
        if (e == Event::none) {
            return;
        }
#ifdef UEVR_ENABLE_VULKAN
        if (camera && (e==Event::device_lost || camera->active.load())) camera->cancel();
#endif
        const char* text = e == Event::device_lost ? "device_lost" :
                           e == Event::retired ? "retired" :
                           e == Event::suboptimal ? "suboptimal" : "unmatched";
        trace.write("event=%s device=%llu generation=%llu result=%d\n", text, probe.id, generation, int(result));
    }

    void queue(Queue value) noexcept {
        Guard guard{observations};
        if (probe.register_queue(value)) {
            trace.write("event=queue device=%llu family=%u index=%u flags=0x%x\n",
                        probe.id, value.family, value.index, value.flags);
        }
    }

    void acquired(VkSwapchainKHR chain, VkResult result, const uint32_t* index, VkSemaphore semaphore) noexcept {
        Guard guard{observations};
        auto e = probe.acquire(chain, result, index);
        if (transfers && index && (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR)) {
            transfers->acquire(probe, chain, *index, semaphore);
        }
        if (e != Event::none) {
            auto* entry = probe.find(chain);
            event(e, entry ? entry->images.generation() : 0, result);
        }
    }

    void summary(const Chain& c) noexcept {
        trace.write("event=chain_end device=%llu generation=%llu images=%u presents=%llu matched=%llu retired=%u\n",
                    probe.id, c.images.generation(), c.images.count(), c.observed, c.matched, unsigned(c.images.retired()));
    }
};

template<class Info>
Info* link(const void* p, VkStructureType type) noexcept {
    for (auto* item = static_cast<const VkBaseInStructure*>(p); item; item = item->pNext) {
        if (item->sType == type) {
            auto* info = reinterpret_cast<const Info*>(item);
            if (info->function == VK_LAYER_LINK_INFO) {
                return const_cast<Info*>(info);
            }
        }
    }
    return nullptr;
}

VKAPI_ATTR VkResult VKAPI_CALL create_instance(const VkInstanceCreateInfo* info,
        const VkAllocationCallbacks* alloc, VkInstance* out) {
    auto* chain = link<VkLayerInstanceCreateInfo>(info->pNext, VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO);
    if (!chain || !chain->u.pLayerInfo) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    const auto* layer = chain->u.pLayerInfo;
    auto gipa = layer->pfnNextGetInstanceProcAddr;
    auto physical = layer->pfnNextGetPhysicalDeviceProcAddr;
    auto create = reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"));
    if (!create) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    auto* state = new (std::nothrow) Instance{};
    if (!state) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    state->observing = trace.attach();
    chain->u.pLayerInfo = layer->pNext;
    const auto result = create(info, alloc, out);
    if (result != VK_SUCCESS) {
        if (state->observing) {
            trace.write("event=instance_failed result=%d\n", int(result));
            trace.detach();
        }
        delete state;
        return result;
    }
    state->instance = *out;
    state->gipa = gipa;
    state->physical = physical;
    state->destroy = reinterpret_cast<PFN_vkDestroyInstance>(gipa(*out, "vkDestroyInstance"));
    state->api = info->pApplicationInfo ? info->pApplicationInfo->apiVersion : 0;
    if (state->observing) {
        state->legacy_identity = legacy_identity_enabled(*info);
        state->id = next_id.fetch_add(1, std::memory_order_relaxed);
        wchar_t enabled[2]{};
        state->track_images = GetEnvironmentVariableW(L"UEVR_VULKAN_IMAGE_NAMES", enabled, 2) == 1 && enabled[0] == L'1';
        state->transfers = state->track_images && GetEnvironmentVariableW(L"UEVR_VULKAN_TRANSFERS", enabled, 2) == 1 && enabled[0] == L'1';
        const char* engine = info->pApplicationInfo ? info->pApplicationInfo->pEngineName : nullptr;
        if (state->transfers && engine && std::strncmp(engine, "UnrealEngine", 12) == 0) {
            state->trace_slate = GetEnvironmentVariableW(L"UEVR_VULKAN_TRACE_SLATE", enabled, 2) == 1 && enabled[0] == L'1';
            state->classic = state->trace_slate && GetEnvironmentVariableW(L"UEVR_VULKAN_CLASSIC", enabled, 2) == 1 && enabled[0] == L'1';
            wchar_t value[9]{};
            const auto len = GetEnvironmentVariableW(L"UEVR_VULKAN_SNAPSHOT_AFTER", value, 9);
            if (len && len < 9 && std::wcsspn(value, L"0123456789") == len) {
                state->snapshot_after = wcstoul(value, nullptr, 10);
            }
            const auto* flag = std::wcsstr(GetCommandLineW(), L" -emulatestereo");
            bool stereo=flag && (flag[15] == 0 || flag[15] == L' ');
#ifdef UEVR_ENABLE_VULKAN
            if (StereoStartup::requested()) stereo=!flag && backend_layer_requested();
#endif
            state->live = state->trace_slate && !state->snapshot_after && !std::strcmp(engine, "UnrealEngine5.8") &&
                stereo &&
                GetEnvironmentVariableW(L"UEVR_VULKAN_LIVE", nullptr, 0) == 33;
#ifdef UEVR_ENABLE_VULKAN
            if (factory_observer_requested()) {
                state->snapshot_after=0;
                state->live=false;
                state->factory_camera=state->classic && !std::strcmp(engine,"UnrealEngine5.6");
            }
#endif
        }
        const auto version = state->api ? state->api : VK_API_VERSION_1_0;
        trace.write("event=instance id=%llu pid=%lu api=%u.%u.%u engine=%.96s source=unverified\n",
                    state->id, GetCurrentProcessId(), VK_API_VERSION_MAJOR(version), VK_API_VERSION_MINOR(version),
                    VK_API_VERSION_PATCH(version), engine ? engine : "unknown");
    }
    state->add(*out);
    return result;
}

VKAPI_ATTR void VKAPI_CALL destroy_instance(VkInstance instance, const VkAllocationCallbacks* alloc) {
    auto* state = Instance::get(instance);
    if (!state) {
        return;
    }
    state->remove();
    state->destroy(instance, alloc);
    if (state->observing) {
        trace.write("event=instance_end id=%llu\n", state->id);
        trace.detach();
    }
    delete state;
}

void log_adapter(const Instance& i, VkPhysicalDevice physical, uint64_t id, const VkDeviceCreateInfo& info,
                 char (&identity_text)[VK_UUID_SIZE*2+1]) {
    const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
        i.gipa(i.instance, "vkGetPhysicalDeviceProperties"));
    if (!properties) {
        return;
    }
    VkPhysicalDeviceProperties p{};
    properties(physical, &p);
    trace.write("event=device device=%llu instance=%llu gpu=%.255s vendor=0x%x model=0x%x api=%u.%u.%u driver=0x%x\n",
                id, i.id, p.deviceName, p.vendorID, p.deviceID, VK_API_VERSION_MAJOR(p.apiVersion),
                VK_API_VERSION_MINOR(p.apiVersion), VK_API_VERSION_PATCH(p.apiVersion), p.driverVersion);

    if (const auto* name = identity_query(i.api, p.apiVersion, i.legacy_identity)) {
        const auto query = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
            i.gipa(i.instance, name));
        if (query) {
            VkPhysicalDeviceIDProperties identity{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
            VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &identity};
            query(physical, &props);
            char uuid[2 * VK_UUID_SIZE + 1]{};
            for (size_t j = 0; j < VK_UUID_SIZE; ++j) {
                sprintf_s(uuid + 2 * j, 3, "%02x", unsigned(identity.deviceUUID[j]));
            }
            trace.write("event=adapter device=%llu uuid=%s\n", id, uuid);
            if (p.apiVersion>=VK_API_VERSION_1_3 && std::strspn(uuid,"0")!=VK_UUID_SIZE*2)
                std::memcpy(identity_text,uuid,sizeof(uuid));
        }
    }
    bool memory = false, semaphore = false;
    for (uint32_t j = 0; j < info.enabledExtensionCount; ++j) {
        const auto* name = info.ppEnabledExtensionNames[j];
        memory |= std::strcmp(name, "VK_KHR_external_memory_win32") == 0;
        semaphore |= std::strcmp(name, "VK_KHR_external_semaphore_win32") == 0;
    }
    trace.write("event=enabled device=%llu external_memory_win32=%u external_semaphore_win32=%u timeline=%s\n",
                id, unsigned(memory), unsigned(semaphore), timeline_request(info.pNext));

    // A presentation queue is not necessarily a graphics queue. Record what
    // the driver offered for each requested family without choosing one.
    const auto families = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
        i.gipa(i.instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
    if (families) {
        VkQueueFamilyProperties props[64]{};
        uint32_t count{};
        families(physical, &count, nullptr);
        if (count == 0 || count > 64) {
            return;
        }
        families(physical, &count, props);
        for (uint32_t j = 0; j < info.queueCreateInfoCount; ++j) {
            const auto& requested = info.pQueueCreateInfos[j];
            const auto family = requested.queueFamilyIndex;
            if (family < count) {
                trace.write("event=family device=%llu family=%u requested=%u capabilities=0x%x\n",
                            id, family, requested.queueCount, props[family].queueFlags);
            }
        }
    }
}

VKAPI_ATTR VkResult VKAPI_CALL create_device(VkPhysicalDevice physical, const VkDeviceCreateInfo* info,
        const VkAllocationCallbacks* alloc, VkDevice* out) {
    auto* parent = Instance::get(physical);
    auto* chain = link<VkLayerDeviceCreateInfo>(info->pNext, VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO);
    if (!parent || !chain || !chain->u.pLayerInfo) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    const auto* layer = chain->u.pLayerInfo;
    auto gdpa = layer->pfnNextGetDeviceProcAddr;
    auto create = reinterpret_cast<PFN_vkCreateDevice>(
        layer->pfnNextGetInstanceProcAddr(parent->instance, "vkCreateDevice"));
    if (!create || !gdpa) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    auto* d = new (std::nothrow) Device{};
    if (!d) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    chain->u.pLayerInfo = layer->pNext;
    const auto result = create(physical, info, alloc, out);
    if (result != VK_SUCCESS) {
        if (parent->observing) {
            trace.write("event=device_failed instance=%llu result=%d\n", parent->id, int(result));
        }
        delete d;
        return result;
    }
    d->gdpa = gdpa;
    d->parent = parent;
#define RESOLVE(field, name) d->field = reinterpret_cast<PFN_##name>(gdpa(*out, #name))
    RESOLVE(destroy, vkDestroyDevice);
    if (parent->track_images) {
        RESOLVE(create_image, vkCreateImage);
        RESOLVE(destroy_image, vkDestroyImage);
        RESOLVE(debug_name, vkSetDebugUtilsObjectNameEXT);
        RESOLVE(marker_name, vkDebugMarkerSetObjectNameEXT);
        // Never probe absent device extensions through the instance during vkCreateDevice:
        // the loader may not have finished constructing its device dispatch table.
        d->names.reset(new (std::nothrow) ImageNames{});
        if (parent->transfers) {
            RESOLVE(begin_command, vkBeginCommandBuffer);
            RESOLVE(copy_image, vkCmdCopyImage);
            RESOLVE(blit_image, vkCmdBlitImage);
            RESOLVE(submit, vkQueueSubmit);
            if (d->names) d->transfers.reset(new (std::nothrow) Transfer{});
            if (parent->trace_slate) {
                RESOLVE(create_view, vkCreateImageView);
                RESOLVE(destroy_view, vkDestroyImageView);
                RESOLVE(begin_label, vkCmdBeginDebugUtilsLabelEXT);
                RESOLVE(end_label, vkCmdEndDebugUtilsLabelEXT);
                RESOLVE(rendering, vkCmdBeginRendering);
                RESOLVE(rendering_khr, vkCmdBeginRenderingKHR);
                if (d->transfers && d->create_view && d->destroy_view) d->slate.reset(new (std::nothrow) SlateTrace{});
                if (parent->classic) {
                    RESOLVE(create_fb, vkCreateFramebuffer);
                    RESOLVE(destroy_fb, vkDestroyFramebuffer);
                    RESOLVE(pass, vkCmdBeginRenderPass);
                    RESOLVE(pass2, vkCmdBeginRenderPass2KHR);
                    RESOLVE(end_pass, vkCmdEndRenderPass);
                    RESOLVE(bind_graphics, vkCmdBindPipeline);
                    RESOLVE(index, vkCmdBindIndexBuffer);
#if defined(VK_VERSION_1_4)
                    RESOLVE(index2, vkCmdBindIndexBuffer2);
                    RESOLVE(index2_khr, vkCmdBindIndexBuffer2KHR);
#endif
                    RESOLVE(create_pipelines, vkCreateGraphicsPipelines);
                    RESOLVE(destroy_pipeline, vkDestroyPipeline);
                    RESOLVE(create_pass, vkCreateRenderPass);
                    RESOLVE(create_pass2, vkCreateRenderPass2KHR);
                    RESOLVE(destroy_pass, vkDestroyRenderPass);
                    RESOLVE(viewport, vkCmdSetViewport);
                    RESOLVE(scissor, vkCmdSetScissor);
                    RESOLVE(indexed, vkCmdDrawIndexed);
                    RESOLVE(draw, vkCmdDraw);
                    if (d->slate && d->viewport && d->scissor && d->indexed && d->draw && d->bind_graphics &&
                        d->begin_command && d->end_pass) d->classic.reset(new (std::nothrow) ClassicTrace{});
                }
                if (parent->live) {
                    RESOLVE(end_rendering, vkCmdEndRendering);
                    RESOLVE(end_rendering_khr, vkCmdEndRenderingKHR);
                    RESOLVE(viewport, vkCmdSetViewport);
                    RESOLVE(scissor, vkCmdSetScissor);
                    RESOLVE(indexed, vkCmdDrawIndexed);
                    if (d->slate && d->viewport && d->scissor && d->indexed && Readback::allowed(parent->api, *info)) {
                        std::unique_ptr<VulkanHook> live{new (std::nothrow) VulkanHook{}};
                        if (live && live->init(*out, physical, gdpa, parent->gipa, parent->instance, parent->api, *info)) {
#ifdef UEVR_ENABLE_VULKAN
                            trace.write("event=backend_tracking owner=UEVRBackend pid=%lu active=%u\n",
                                        GetCurrentProcessId(), unsigned(live->tracking));
#endif
                            d->slate->retain_parallel=live->continuous && live->tracking;
                            d->live = std::move(live);
                        } else trace.write("event=live_unavailable device=%llu gpu=%u\n",d->probe.id,unsigned(LiveGpu::requested()));
                    }
                }
            }
            if (parent->snapshot_after) {
                RESOLVE(wait_idle, vkDeviceWaitIdle);
                auto props = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
                    parent->gipa(parent->instance, "vkGetPhysicalDeviceProperties"));
                VkPhysicalDeviceProperties limits{};
                if (props) props(physical, &limits);
                if (d->transfers && d->wait_idle && limits.apiVersion >= VK_API_VERSION_1_1 &&
                    Readback::allowed(parent->api, *info)) {
                    d->transfers->after = parent->snapshot_after;
                    d->readback.device = *out;
                    d->readback.physical = physical;
                    d->readback.gdpa = gdpa;
                    d->readback.properties = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
                        parent->gipa(parent->instance, "vkGetPhysicalDeviceMemoryProperties"));
                }
            }
        }
    }
    RESOLVE(get_queue, vkGetDeviceQueue);
    RESOLVE(get_queue2, vkGetDeviceQueue2);
    RESOLVE(create_chain, vkCreateSwapchainKHR);
    RESOLVE(destroy_chain, vkDestroySwapchainKHR);
    RESOLVE(get_images, vkGetSwapchainImagesKHR);
    RESOLVE(acquire, vkAcquireNextImageKHR);
    RESOLVE(acquire2, vkAcquireNextImage2KHR);
#ifdef VK_KHR_swapchain_maintenance1
    RESOLVE(release_khr, vkReleaseSwapchainImagesKHR);
#endif
#ifdef VK_EXT_swapchain_maintenance1
    RESOLVE(release_ext, vkReleaseSwapchainImagesEXT);
#endif
    RESOLVE(present, vkQueuePresentKHR);
#undef RESOLVE
    d->observing = parent->observing;
    if (d->observing) {
        d->probe.id = next_id.fetch_add(1, std::memory_order_relaxed);
        char identity[VK_UUID_SIZE*2+1]{};
        log_adapter(*parent, physical, d->probe.id, *info,identity);
#ifdef UEVR_ENABLE_VULKAN
        if (parent->factory_camera && d->classic && !d->live && !parent->snapshot_after) {
            auto camera=std::unique_ptr<FactoryCamera>{new (std::nothrow) FactoryCamera{}};
            wchar_t option[2]{};
            const bool planes=GetEnvironmentVariableW(L"UEVR_VULKAN_FACTORY_PLANES",option,2)==1 && option[0]==L'1';
            const bool external=GetEnvironmentVariableW(L"UEVR_VULKAN_FACTORY_GPU",option,2)==1 && option[0]==L'1';
            if (planes && camera && identity[0] && parent->api==VK_API_VERSION_1_3 && d->submit &&
                Readback::allowed(parent->api,*info)) {
                auto f=std::unique_ptr<FactoryFrames>{new (std::nothrow) FactoryFrames{}};
                if (f && (!external || f->output.reserve(physical,*out,parent->instance,parent->gipa,gdpa,*info))) {
                    f->gpu.device=*out;
                    f->gpu.physical=physical;
                    f->gpu.gdpa=gdpa;
                    f->gpu.properties=reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
                        parent->gipa(parent->instance,"vkGetPhysicalDeviceMemoryProperties"));
                    f->submit=d->submit;
                    f->device=&d->probe;
                    f->observations=&d->observations;
                    std::memcpy(f->uuid,identity,sizeof(identity));
                    camera->frames=std::move(f);
                }
            }
            if (planes && camera && !camera->frames) camera.reset();
            if (camera && camera->prepare()) d->camera=std::move(camera);
            trace.write("event=backend_observer pid=%lu device=%llu ready=%u image_access=0\n",
                        GetCurrentProcessId(),d->probe.id,unsigned(bool(d->camera)));
            if (d->camera && d->camera->correlate)
                trace.write("event=present_marker_test armed=1 image_access=0\n");
            if (planes) trace.write("event=factory_planes available=%u armed=0\n",
                                    unsigned(d->camera && d->camera->frames && d->camera->correlate));
            if (external) trace.write("event=factory_gpu available=%u armed=0\n",
                                    unsigned(d->camera && d->camera->frames && d->camera->frames->output.enabled()));
            if (d->camera && external && LiveFrame::host_requested())
                trace.write("event=host_ready protocol=1\n");
        }
#endif
        if (parent->track_images) {
            trace.write("event=image_tracking device=%llu allocated=%u debug_utils=%u legacy_debug_marker=%u\n",
                        d->probe.id, unsigned(bool(d->names)), unsigned(d->debug_name != nullptr),
                        unsigned(d->marker_name != nullptr));
        }
    }
    d->add(*out);
    return result;
}

VKAPI_ATTR void VKAPI_CALL destroy_device(VkDevice device, const VkAllocationCallbacks* alloc) {
    auto* d = Device::get(device);
    if (!d) {
        return;
    }
#ifdef UEVR_ENABLE_VULKAN
    if (d->live || d->camera) {
        auto& startup=StereoStartup::get();
        startup.cancel();
        if (StereoStartup::requested())
            trace.write("event=engine_stereo verified=%u state=%u\n",
                unsigned(startup.state.load()==StereoStartup::State::created),unsigned(startup.state.load()));
    }
    d->camera.reset();
#endif
    if (d->readback.ready(d->probe.lost)) {
        trace.save(d->readback, d->probe.id);
    }
    d->readback.release();
    if (auto* l = d->live.get()) {
        l->finish_worker();
        if (l->tracking) {
            const bool restored = l->retire_tracking();
            trace.write("event=tracking_end restored=%u late_poses=%llu\n",unsigned(restored),l->late_poses);
            if (l->measured)
                trace.write("event=tracking_age n=%llu min_ms=%llu max_ms=%llu to_slate_sum_ms=%llu to_present_sum_ms=%llu\n",
                    l->measured,l->min_age,l->max_age,l->recording_ms,l->present_ms);
            auto& t = NativeTracking::get();
            trace.write("event=tracking_summary offsets=%llu projections=%llu pairs=%llu labels=%llu matched=%llu\n",
                        t.offsets.load(), t.projections.load(), t.completed.load(), l->labels, l->matched);
        }
        trace.write("event=live_summary device=%llu pairs=%llu tickets=%llu discarded=%llu published=%llu failed=%llu\n",
                    d->probe.id, l->pairs, l->ticket, l->discarded, l->published.load(), l->failed.load());
        if (l->gpu_mode)
            trace.write("event=live_gpu device=%llu sent=%llu cpu_pixel_mailbox_bytes=0\n",
                        d->probe.id,(l->gpu.link.last_signal+1)/2);
        d->live.reset();
    }
    d->remove();
    d->destroy(device, alloc);
    if (d->observing) {
        if (d->classic) {
            const auto& s = d->classic->stats;
            trace.write("event=classic_pipelines total=%llu classified=%llu missing_pass=%llu unknown_extension=%llu\n",
                d->classic->pipelines,d->classic->classified,d->classic->missing_pass,d->classic->unknown_extension);
            trace.write("event=classic_summary passes=%llu candidates=%llu left=%llu right=%llu full=%llu other=%llu lost=%llu\n",
                s.begun,s.candidates,s.left,s.right,s.full,s.other,s.lost);
        }
        if (const auto* t = d->transfers.get()) {
            const auto& s = t->stats;
            trace.write("event=transfer_summary device=%llu acquired=%llu recorded=%llu submitted=%llu presented=%llu linked=%llu\n",
                d->probe.id, s.acquired, s.recorded, s.submitted, s.presented, s.linked);
        }
        if (const auto* s = d->slate.get()) {
            if (s->retain_parallel)
                trace.write("event=slate_slots collisions=%llu retained_eyes=%llu retained_frames=%llu exhausted=%llu\n",
                            s->collisions,s->retained_eyes,s->retained_labels,s->exhausted);
            trace.write("event=slate_summary device=%llu tone_labels=%llu tone_scopes=%llu slate_scopes=%llu "
                        "tone_attachments=%llu slate_attachments=%llu shared_presentations=%llu\n",
                        d->probe.id, s->tone_labels, s->tone_scopes, s->slate_scopes,
                        s->tone_attachments, s->slate_attachments, s->matches);
        }
        if (d->names) {
            trace.write("event=image_summary device=%llu candidates=%u skipped=%llu limit=%u\n",
                        d->probe.id, d->names->reported, d->names->skipped, ImageNames::limit);
        }
        for (auto& entry : d->probe.chains) {
            if (entry.handle) {
                d->summary(entry);
            }
        }
        trace.write("event=device_end device=%llu\n", d->probe.id);
    }
    delete d;
}

VKAPI_ATTR VkResult VKAPI_CALL create_image(VkDevice device, const VkImageCreateInfo* info,
        const VkAllocationCallbacks* alloc, VkImage* out) {
    auto* d = Device::get(device);
    if (!d || !d->create_image) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    const auto result = d->create_image(device, info, alloc, out);
    if (result == VK_SUCCESS && d->names) {
        Guard guard{d->observations};
        d->names->create(reinterpret_cast<uint64_t>(*out), *info);
    }
    return result;
}

VKAPI_ATTR void VKAPI_CALL destroy_image(VkDevice device, VkImage image, const VkAllocationCallbacks* alloc) {
    auto* d = Device::get(device);
    if (!d || !d->destroy_image) {
        return;
    }
    if (d->names) {
        Guard guard{d->observations};
        if (auto id = d->names->destroy(reinterpret_cast<uint64_t>(image))) {
            trace.write("event=image_end device=%llu image_id=%llu\n", d->probe.id, id);
        }
    }
    d->destroy_image(device, image, alloc);
}

VKAPI_ATTR VkResult VKAPI_CALL debug_name(VkDevice device, const VkDebugUtilsObjectNameInfoEXT* info) {
    auto* d = Device::get(device);
    auto next = d ? d->debug_name : nullptr;
    if (!next && d) {
        next = d->parent->debug_name.load(std::memory_order_acquire);
    }
    if (!next) {
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    }
    const auto result = next(device, info);
    if (result == VK_SUCCESS && info->objectType == VK_OBJECT_TYPE_IMAGE) {
        d->named(info->objectHandle, info->pObjectName);
    }
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL marker_name(VkDevice device, const VkDebugMarkerObjectNameInfoEXT* info) {
    auto* d = Device::get(device);
    auto next = d ? d->marker_name : nullptr;
    if (!next && d) {
        next = d->parent->marker_name.load(std::memory_order_acquire);
    }
    if (!next) {
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    }
    const auto result = next(device, info);
    if (result == VK_SUCCESS && info->objectType == VK_DEBUG_REPORT_OBJECT_TYPE_IMAGE_EXT) {
        d->named(info->object, info->pObjectName);
    }
    return result;
}

VKAPI_ATTR void VKAPI_CALL get_queue(VkDevice device, uint32_t family, uint32_t index, VkQueue* out) {
    auto* d = Device::get(device);
    if (d && d->get_queue) {
        d->get_queue(device, family, index, out);
        if (d->observing) {
            d->queue({*out, family, index, 0});
        }
    }
}

VKAPI_ATTR void VKAPI_CALL get_queue2(VkDevice device, const VkDeviceQueueInfo2* info, VkQueue* out) {
    auto* d = Device::get(device);
    if (d && d->get_queue2) {
        d->get_queue2(device, info, out);
        if (d->observing) {
            d->queue({*out, info->queueFamilyIndex, info->queueIndex, info->flags});
        }
    }
}

VKAPI_ATTR VkResult VKAPI_CALL create_chain(VkDevice device, const VkSwapchainCreateInfoKHR* info,
        const VkAllocationCallbacks* alloc, VkSwapchainKHR* out) {
    auto* d = Device::get(device);
    if (!d || !d->create_chain) {
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    }
    uint64_t old{};
    if (d->observing && info->oldSwapchain) {
        // The old chain retires even if creation of its replacement fails.
        Guard guard{d->observations};
        if (auto* entry = d->probe.find(info->oldSwapchain)) {
            old = entry->images.generation();
            d->probe.retire(info->oldSwapchain);
#ifdef UEVR_ENABLE_VULKAN
            if (d->camera && d->camera->active.load()) d->camera->cancel();
#endif
        }
    }
    const auto result = d->create_chain(device, info, alloc, out);
    if (d->observing) {
        Guard guard{d->observations};
        if (d->slate) d->slate->chain_change();
        if (d->live && d->live->owner) d->live->stop();
#ifdef UEVR_ENABLE_VULKAN
        if (d->camera && d->camera->active.load()) d->camera->cancel();
        if ((d->camera || d->live) && StereoStartup::requested())
            trace.write("event=engine_startup state=%u\n",unsigned(StereoStartup::get().state.load()));
#endif
        auto* entry = result == VK_SUCCESS ? d->probe.create(*out) : nullptr;
        if (!entry) {
            d->event(d->probe.status(nullptr, result), old, result);
            trace.write("event=chain_untracked device=%llu old=%llu result=%d\n", d->probe.id, old, int(result));
        } else {
            if (d->transfers && Transfer::eligible(*info)) {
                entry->transfer_extent = info->imageExtent;
                entry->transfer_format = info->imageFormat;
                entry->color_space = info->imageColorSpace;
            }
            if (d->classic) d->classic->swapchain(info->imageExtent,0,nullptr);
            trace.write("event=chain device=%llu generation=%llu old=%llu extent=%ux%u format=%d colorspace=%d "
                        "layers=%u mode=%d sharing=%d flags=0x%x usage=0x%x transfer_src=%u\n",
                        d->probe.id, entry->images.generation(), old, info->imageExtent.width, info->imageExtent.height,
                        int(info->imageFormat), int(info->imageColorSpace), info->imageArrayLayers, int(info->presentMode),
                        int(info->imageSharingMode), info->flags, info->imageUsage,
                        unsigned((info->imageUsage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0));
        }
    }
    return result;
}

VKAPI_ATTR void VKAPI_CALL destroy_chain(VkDevice device, VkSwapchainKHR handle, const VkAllocationCallbacks* alloc) {
    auto* d = Device::get(device);
    if (!d || !d->destroy_chain) {
        return;
    }
    if (d->observing) {
        Guard guard{d->observations};
        if (auto* entry = d->probe.find(handle)) {
            if (d->slate) d->slate->chain_change();
            if (d->classic && !entry->images.retired()) d->classic->swapchain({},0,nullptr);
#ifdef UEVR_ENABLE_VULKAN
            if (d->camera && d->camera->active.load()) d->camera->cancel();
#endif
            if (d->live && d->live->generation == entry->images.generation()) d->live->stop();
            d->summary(*entry);
            d->probe.destroy(handle);
        }
    }
    d->destroy_chain(device, handle, alloc);
}

VKAPI_ATTR VkResult VKAPI_CALL get_images(VkDevice device, VkSwapchainKHR handle, uint32_t* count, VkImage* out) {
    auto* d = Device::get(device);
    if (!d || !d->get_images) {
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    }
    const auto result = d->get_images(device, handle, count, out);
    if (d->observing) {
        Guard guard{d->observations};
        auto* entry = d->probe.find(handle);
        d->event(d->probe.status(entry, result), entry ? entry->images.generation() : 0, result);
        if (entry && result == VK_SUCCESS && out) {
            if (d->classic) d->classic->swapchain(d->classic->extent, *count, out);
            const auto before = entry->images.count();
            const bool known = d->probe.enumerate(handle, result, *count, out);
            if (!before || !known) {
                trace.write("event=images device=%llu generation=%llu count=%u tracked=%u\n",
                            d->probe.id, entry->images.generation(), *count, unsigned(known));
            }
        }
    }
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL acquire(VkDevice device, VkSwapchainKHR chain, uint64_t timeout,
        VkSemaphore semaphore, VkFence fence, uint32_t* index) {
    auto* d = Device::get(device);
    if (!d || !d->acquire) {
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    }
    const auto result = d->acquire(device, chain, timeout, semaphore, fence, index);
    if (d->observing) {
        d->acquired(chain, result, index, semaphore);
    }
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL acquire2(VkDevice device, const VkAcquireNextImageInfoKHR* info, uint32_t* index) {
    auto* d = Device::get(device);
    if (!d || !d->acquire2) {
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    }
    const auto result = d->acquire2(device, info, index);
    if (d->observing) {
        d->acquired(info->swapchain, result, index, info->semaphore);
    }
    return result;
}

template<class Info, auto Member>
VKAPI_ATTR VkResult VKAPI_CALL release_images(VkDevice device, const Info* info) {
    auto* d = Device::get(device);
    if (!d || !(d->*Member)) {
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    }
    if (d->observing) {
        Guard guard{d->observations};
        d->probe.release(info->swapchain, info->imageIndexCount, info->pImageIndices);
        if (d->transfers) d->transfers->flight = {};
    }
    const auto result = (d->*Member)(device, info);
    if (result < 0 && d->observing) {
        Guard guard{d->observations};
        auto* entry = d->probe.find(info->swapchain);
        d->event(d->probe.status(entry, result), entry ? entry->images.generation() : 0, result);
    }
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL create_view(VkDevice device, const VkImageViewCreateInfo* info,
        const VkAllocationCallbacks* alloc, VkImageView* out) {
    auto* d = Device::get(device);
    if (!d || !d->create_view) return VK_ERROR_INITIALIZATION_FAILED;
    const auto result = d->create_view(device, info, alloc, out);
    if (d->slate && result == VK_SUCCESS) {
        Guard guard{d->observations};
        d->slate->create(*d->names, *info, *out);
        if (d->classic) d->classic->view(*d->names,*info,*out);
    }
    return result;
}

VKAPI_ATTR void VKAPI_CALL destroy_view(VkDevice device, VkImageView view, const VkAllocationCallbacks* alloc) {
    auto* d = Device::get(device);
    if (!d || !d->destroy_view) return;
    if (d->slate) {
        Guard guard{d->observations};
        d->slate->destroy(view);
        if (d->classic) d->classic->views.drop(view);
    }
    d->destroy_view(device, view, alloc);
}

VKAPI_ATTR VkResult VKAPI_CALL create_pipelines(VkDevice device,VkPipelineCache cache,uint32_t n,
        const VkGraphicsPipelineCreateInfo* infos,const VkAllocationCallbacks* alloc,VkPipeline* out) {
    auto* d=Device::get(device);
    if (!d || !d->create_pipelines) return VK_ERROR_INITIALIZATION_FAILED;
    const auto result=d->create_pipelines(device,cache,n,infos,alloc,out);
    if (result==VK_SUCCESS && d->classic && n<=256 && d->destroy_pipeline) {
        Guard guard{d->observations};
        for (uint32_t j=0;j<n;++j) d->classic->graphics_pipeline(out[j],infos[j]);
    }
    return result;
}
VKAPI_ATTR void VKAPI_CALL destroy_pipeline(VkDevice device,VkPipeline pipeline,const VkAllocationCallbacks* alloc) {
    auto* d=Device::get(device);
    if (!d || !d->destroy_pipeline) return;
    if (d->classic) {
        Guard guard{d->observations};
        d->classic->blends.drop(pipeline);
    }
    d->destroy_pipeline(device,pipeline,alloc);
}

VKAPI_ATTR VkResult VKAPI_CALL create_pass(VkDevice device, const VkRenderPassCreateInfo* info,
        const VkAllocationCallbacks* alloc, VkRenderPass* out) {
    auto* d=Device::get(device);
    if (!d || !d->create_pass) return VK_ERROR_INITIALIZATION_FAILED;
    const auto result=d->create_pass(device,info,alloc,out);
    if (d->classic && result==VK_SUCCESS) {
        Guard guard{d->observations};
        d->classic->render_pass(*out,*info);
    }
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL create_pass2(VkDevice device, const VkRenderPassCreateInfo2* info,
        const VkAllocationCallbacks* alloc, VkRenderPass* out) {
    auto* d=Device::get(device);
    if (!d) return VK_ERROR_INITIALIZATION_FAILED;
    auto next=d->create_pass2 ? d->create_pass2 : d->parent->create_pass2.load();
    if (!next) return VK_ERROR_EXTENSION_NOT_PRESENT;
    const auto result=next(device,info,alloc,out);
    if (d->classic && result==VK_SUCCESS) {
        Guard guard{d->observations};
        d->classic->render_pass(*out,*info);
    }
    return result;
}

VKAPI_ATTR void VKAPI_CALL destroy_pass(VkDevice device,VkRenderPass handle,const VkAllocationCallbacks* alloc) {
    auto* d=Device::get(device);
    if (!d || !d->destroy_pass) return;
    if (d->classic) {
        Guard guard{d->observations};
        d->classic->attachments.drop(handle);
        d->classic->color_passes.drop(handle);
    }
    d->destroy_pass(device,handle,alloc);
}

VKAPI_ATTR VkResult VKAPI_CALL create_fb(VkDevice device, const VkFramebufferCreateInfo* info,
        const VkAllocationCallbacks* alloc, VkFramebuffer* out) {
    auto* d = Device::get(device);
    if (!d || !d->create_fb) return VK_ERROR_INITIALIZATION_FAILED;
    const auto result = d->create_fb(device,info,alloc,out);
    if (d->classic && result == VK_SUCCESS) {
        Guard guard{d->observations};
        d->classic->framebuffer(*out,*info);
    }
    return result;
}

VKAPI_ATTR void VKAPI_CALL destroy_fb(VkDevice device, VkFramebuffer fb, const VkAllocationCallbacks* alloc) {
    auto* d = Device::get(device);
    if (!d || !d->destroy_fb) return;
    if (d->classic) {
        Guard guard{d->observations};
        d->classic->buffers.drop(fb);
    }
    d->destroy_fb(device,fb,alloc);
}

VKAPI_ATTR void VKAPI_CALL pass(VkCommandBuffer cmd, const VkRenderPassBeginInfo* info, VkSubpassContents contents) {
    auto* d = Device::get(cmd);
    if (!d || !d->pass) return;
    d->pass(cmd,info,contents);
    if (d->classic) {
        Guard guard{d->observations};
        d->classic->begin(cmd,*info);
    }
}

VKAPI_ATTR void VKAPI_CALL pass2(VkCommandBuffer cmd, const VkRenderPassBeginInfo* info, const VkSubpassBeginInfo* begin) {
    auto* d = Device::get(cmd);
    if (!d) return;
    auto next = d->pass2 ? d->pass2 : d->parent->pass2.load();
    if (!next) return;
    next(cmd,info,begin);
    if (d->classic) {
        Guard guard{d->observations};
        d->classic->begin(cmd,*info);
    }
}

VKAPI_ATTR void VKAPI_CALL end_pass(VkCommandBuffer cmd) {
    auto* d = Device::get(cmd);
    if (!d || !d->end_pass) return;
    d->end_pass(cmd);
#ifdef UEVR_ENABLE_VULKAN
    FactoryFrames::Copy reading{};
#endif
    if (d->classic) {
        Guard guard{d->observations};
        auto& c = *d->classic;
        uint64_t frame{};
#ifdef UEVR_ENABLE_VULKAN
        if (d->camera && c.active.find(cmd)) frame=d->camera->owner_frame();
#endif
        const auto p = c.end(cmd,frame);
#ifdef UEVR_ENABLE_VULKAN
        if (d->camera && d->camera->frames && p.cmd && p.draws==2)
            reading=d->camera->frames->plan(c,*d->names,*d->transfers,d->probe,cmd,&p);
#endif
        if (c.report(p)) trace.write("event=classic_pass source=%llu wsi=%u format=%d attachments=%u area=%d,%d,%ux%u "
                    "viewports=%u draws=%u scissors=%u triangles=%u indexed=%u\n",
                    p.fb.target.source, unsigned(p.fb.target.wsi), int(p.fb.target.format), p.fb.count,
                    p.area.offset.x, p.area.offset.y,p.area.extent.width,p.area.extent.height,p.flags,
                    p.draws,p.paired_scissors,p.triangles,p.indexed);
    }
#ifdef UEVR_ENABLE_VULKAN
    if (reading.cmd) d->camera->frames->record(reading);
#endif
}

VKAPI_ATTR void VKAPI_CALL begin_label(VkCommandBuffer cmd, const VkDebugUtilsLabelEXT* info) {
    auto* d = Device::get(cmd);
    if (!d) return;
    auto next = d->begin_label ? d->begin_label : d->parent->begin_label.load(std::memory_order_acquire);
    if (!next) return;
    next(cmd, info);
    if (d->slate) {
        Guard guard{d->observations};
        d->slate->push(cmd, info->pLabelName);
    }
}

VKAPI_ATTR void VKAPI_CALL end_label(VkCommandBuffer cmd) {
    auto* d = Device::get(cmd);
    if (!d) return;
    auto next = d->end_label ? d->end_label : d->parent->end_label.load(std::memory_order_acquire);
    if (!next) return;
    next(cmd);
    if (d->slate) {
        Guard guard{d->observations};
        d->slate->pop(cmd);
    }
}

template<bool KHR>
VKAPI_ATTR void VKAPI_CALL begin_rendering(VkCommandBuffer cmd, const VkRenderingInfo* info) {
    auto* d = Device::get(cmd);
    if (!d) return;
    auto next = KHR ? d->rendering_khr : d->rendering;
    if (!next) next = (KHR ? d->parent->rendering_khr : d->parent->rendering).load(std::memory_order_acquire);
    if (!next) return;
    bool arm{};
    if (d->slate) {
        Guard guard{d->observations};
        d->slate->rendering(*d->names, cmd, *info);
        if (d->live) arm = d->live->arm(*d->slate, cmd);
    }
    if (arm) d->live->capture(cmd, false);
    next(cmd, info);
}

template<bool KHR>
VKAPI_ATTR void VKAPI_CALL end_rendering(VkCommandBuffer cmd) {
    auto* d = Device::get(cmd);
    if (!d) return;
    auto next = KHR ? d->end_rendering_khr : d->end_rendering;
    if (!next) next = (KHR ? d->parent->end_rendering_khr : d->parent->end_rendering).load(std::memory_order_acquire);
    if (!next) return;
    next(cmd);
    if (d->live && d->live->state.load() == VulkanHook::State::capturing && d->live->recording.load() == cmd)
        d->live->capture(cmd, true);
}

VKAPI_ATTR void VKAPI_CALL set_viewport(VkCommandBuffer cmd, uint32_t first, uint32_t count, const VkViewport* values) {
    auto* d = Device::get(cmd);
    if (!d || !d->viewport) return;
    d->viewport(cmd, first, count, values);
    if (d->classic) {
        Guard guard{d->observations};
        d->classic->viewport(cmd,!first && count==1 ? values : nullptr);
    }
    if (d->live) {
        Guard guard{d->observations};
        d->slate->viewport(cmd, !first && count == 1 ? values : nullptr);
    }
}

VKAPI_ATTR void VKAPI_CALL set_scissor(VkCommandBuffer cmd, uint32_t first, uint32_t count, const VkRect2D* values) {
    auto* d = Device::get(cmd);
    if (!d || !d->scissor) return;
    d->scissor(cmd, first, count, values);
    if (d->classic) {
        Guard guard{d->observations};
        d->classic->scissor(cmd, !first && count==1 ? values : nullptr);
    }
    if (d->live) {
        Guard guard{d->observations};
        d->slate->scissor(cmd, !first && count == 1 ? values : nullptr);
    }
}

VKAPI_ATTR void VKAPI_CALL bind_graphics(VkCommandBuffer cmd,VkPipelineBindPoint point,VkPipeline pipeline) {
    auto* d=Device::get(cmd);
    if (!d || !d->bind_graphics) return;
    d->bind_graphics(cmd,point,pipeline);
    if (d->classic && point==VK_PIPELINE_BIND_POINT_GRAPHICS) {
        Guard guard{d->observations};
        d->classic->bind(cmd,pipeline);
    }
}

VKAPI_ATTR void VKAPI_CALL bind_index(VkCommandBuffer cmd,VkBuffer buffer,VkDeviceSize offset,VkIndexType type) {
    auto* d=Device::get(cmd);
    if (!d || !d->index) return;
    d->index(cmd,buffer,offset,type);
    if (d->classic) {
        Guard guard{d->observations};
        d->classic->index(cmd,{buffer,offset,type});
    }
}

#if defined(VK_VERSION_1_4)
template<bool KHR>
VKAPI_ATTR void VKAPI_CALL bind_index2(VkCommandBuffer cmd,VkBuffer buffer,VkDeviceSize offset,
                                       VkDeviceSize size,VkIndexType type) {
    auto* d=Device::get(cmd);
    if (!d) return;
    auto next=KHR ? d->index2_khr : d->index2;
    if (!next) next=(KHR ? d->parent->index2_khr : d->parent->index2).load();
    if (!next) return;
    next(cmd,buffer,offset,size,type);
    if (d->classic) {
        Guard guard{d->observations};
        d->classic->index(cmd,{buffer,offset,type});
    }
}
#endif

VKAPI_ATTR void VKAPI_CALL draw(VkCommandBuffer cmd, uint32_t vertices, uint32_t instances,
                                uint32_t first, uint32_t start) {
    auto* d = Device::get(cmd);
    if (!d || !d->draw) return;
    d->draw(cmd, vertices, instances, first, start);
    if (d->classic) {
        Guard guard{d->observations};
        d->classic->draw(cmd,vertices,instances,false);
    }
}

VKAPI_ATTR void VKAPI_CALL draw_indexed(VkCommandBuffer cmd, uint32_t indices, uint32_t instances,
                                        uint32_t first, int32_t offset, uint32_t start) {
    auto* d = Device::get(cmd);
    if (!d || !d->indexed) return;
    d->indexed(cmd, indices, instances, first, offset, start);
    if (d->classic) {
        Guard guard{d->observations};
        d->classic->draw(cmd,indices,instances,true,first,offset,start);
    }
    if (d->live) {
        Guard guard{d->observations};
        d->slate->indexed(cmd, indices, instances);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL begin_command(VkCommandBuffer cmd, const VkCommandBufferBeginInfo* info) {
    auto* d = Device::get(cmd);
    if (!d || !d->begin_command) return VK_ERROR_INITIALIZATION_FAILED;
    const auto flags=info ? info->flags : 0u;
    const auto result=d->begin_command(cmd, info);
    if (d->transfers) {
        Guard guard{d->observations};
        const auto usage=result==VK_SUCCESS ? flags : 0u;
        d->transfers->begin(cmd,usage);
        if (d->classic) d->classic->recording(cmd,usage);
        if (d->slate) {
            d->slate->begin(cmd,usage);
            if (d->live && d->slate->exhausted) d->live->stop();
        }
    }
    return result;
}

template<class Region>
void observe_copy(Device& d, VkCommandBuffer cmd, VkImage src, VkImageLayout sl,
                  VkImage dst, VkImageLayout dl, uint32_t n, const Region* regions) noexcept {
    if (!d.transfers) return;
    Transfer::Flight capture{};
#ifdef UEVR_ENABLE_VULKAN
    FactoryFrames::Copy reading{};
#endif
    {
        Guard guard{d.observations};
        if (!d.transfers->copy(d.probe, *d.names, cmd, src, sl, dst, dl, n, regions)) return;
        if (d.classic) d.classic->copy(cmd,d.transfers->flight.proof.source);
#ifdef UEVR_ENABLE_VULKAN
        if (d.camera && d.camera->frames)
            reading=d.camera->frames->plan(*d.classic,*d.names,*d.transfers,d.probe,cmd,nullptr);
#endif
        if (d.transfers->arm() && !trace.claimed.exchange(true)) capture=d.transfers->flight;
    }
#ifdef UEVR_ENABLE_VULKAN
    if (reading.cmd) d.camera->frames->record(reading);
#endif
    if (!capture.command) return;
    const bool recorded = d.readback.record(cmd, src, capture.proof);
    {
        Guard guard{d.observations};
        if (recorded && d.transfers->flight.serial == capture.serial) {
            d.transfers->flight.proof.snapshot = true;
        }
        trace.write("event=snapshot device=%llu generation=%llu source=%llu recorded=%u\n",
                    d.probe.id, capture.proof.generation, capture.proof.source, unsigned(recorded));
    }
}

VKAPI_ATTR void VKAPI_CALL copy_image(VkCommandBuffer cmd, VkImage src, VkImageLayout sl,
        VkImage dst, VkImageLayout dl, uint32_t n, const VkImageCopy* regions) {
    auto* d = Device::get(cmd);
    if (!d || !d->copy_image) return;
    d->copy_image(cmd, src, sl, dst, dl, n, regions);
    observe_copy(*d, cmd, src, sl, dst, dl, n, regions);
}

VKAPI_ATTR void VKAPI_CALL blit_image(VkCommandBuffer cmd, VkImage src, VkImageLayout sl,
        VkImage dst, VkImageLayout dl, uint32_t n, const VkImageBlit* regions, VkFilter filter) {
    auto* d = Device::get(cmd);
    if (!d || !d->blit_image) return;
    d->blit_image(cmd, src, sl, dst, dl, n, regions, filter);
    observe_copy(*d, cmd, src, sl, dst, dl, n, regions);
}

VKAPI_ATTR VkResult VKAPI_CALL submit(VkQueue queue, uint32_t count, const VkSubmitInfo* submits, VkFence fence) {
    auto* d = Device::get(queue);
    if (!d || !d->submit) return VK_ERROR_INITIALIZATION_FAILED;
#ifdef UEVR_ENABLE_VULKAN
    d->pump_export(queue,FactoryGpu::Boundary::submit);
#endif
    Transfer::Flight observation{};
    std::optional<SlateTrace::Batch> batch;
    if (d->transfers) {
        Guard guard{d->observations};
        const auto& stats=d->transfers->stats;
        const auto previous=stats.rejected_waits;
        observation = d->transfers->submit(queue, count, submits);
        if (auto* c=d->classic.get()) {
            c->submitting(queue,count,submits);
            if (previous != stats.rejected_waits) {
                c->sequence.rejected_stages=stats.last_rejected_mask;
                if (previous < 3) trace.write("event=classic_wait_rejected stage=0x%x\n",stats.last_rejected_mask);
            }
        }
        if (d->slate) batch = d->slate->collect(count, submits, observation.command);
    }
    const auto result = d->submit(queue, count, submits, fence);
#ifdef UEVR_ENABLE_VULKAN
    if (result==VK_SUCCESS) d->pump_export(queue,FactoryGpu::Boundary::submitted);
#endif
    if (d->slate || observation.queue || result == VK_ERROR_DEVICE_LOST || (d->classic && result!=VK_SUCCESS)) {
        Guard guard{d->observations};
        if (d->transfers) d->transfers->submitted(observation, result);
        if (d->classic && result!=VK_SUCCESS) d->classic->sequence.reject();
        if (d->live) d->live->submitted_to(queue, count, submits, result);
        if (batch) d->slate->submitted(queue, *batch, observation, result);
        d->event(d->probe.status(nullptr, result), 0, result);
    }
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL wait_idle(VkDevice device) {
    auto* d = Device::get(device);
    if (!d || !d->wait_idle) return VK_ERROR_INITIALIZATION_FAILED;
    bool pending{};
    {
        Guard guard{d->observations};
        pending = d->readback.proof && !d->readback.idle;
    }
    const auto result = d->wait_idle(device);
    if (pending || result == VK_ERROR_DEVICE_LOST) {
        Guard guard{d->observations};
        d->event(d->probe.status(nullptr, result), 0, result);
        d->readback.complete(pending, result);
    }
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL present(VkQueue queue, const VkPresentInfoKHR* info) {
    auto* d = Device::get(queue);
    if (!d || !d->present) {
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    }
    if (!d->observing) {
        return d->present(queue, info);
    }
#ifdef UEVR_ENABLE_VULKAN
    d->pump_export(queue,FactoryGpu::Boundary::present);
#endif
    // No writes to pResults, waits, command buffers or submitted images.
    Pending pending[DeviceProbe::max_chains];
    Transfer::Proof proof{};
    uint64_t shared_view{}, ticket{}, frame{};
#ifdef UEVR_ENABLE_VULKAN
    PresentTimeline::Stamp marker{};
    FactoryFrames::Submit frame_read{};
    FactoryFrames::Job* frame_job{};
    uint64_t stamp=PresentTimeline::invalid;
#endif
    bool pair{}, authorized{}, enqueue{}, pump{};
    const auto count = info->swapchainCount;
    {
        Guard guard{d->observations};
        if (auto* c=d->classic.get()) {
            const auto s=c->presenting(queue);
            bool report=c->report(s);
#ifdef UEVR_ENABLE_VULKAN
            if (d->camera && d->camera->correlate && d->camera->active.load() && FactoryMarkers::recording.load()) {
                // Generic pairing still rejects a repeated R. The opt-in
                // packed-surface exercise has its own sequence and tickets.
                marker={PresentTimeline::Stage::enter,GetCurrentThreadId(),c->presents,0,s.owner_frame,
                    count==1 && s.halves==3 && s.copied && !s.mixed_frames && s.source && s.queue==queue};
                if (auto* f=d->camera->frames.get()) frame_read=f->observe(s,c->presents);
            }
            if (auto* camera=d->camera.get(); camera && camera->active.load() &&
                s.halves==3 && camera->reports<16 && (!camera->reports || !(c->presents%5))) {
                ++camera->reports;
                // A match links a render-thread label to a camera pair,
                // not to GPU execution, UI provenance or a completed Present.
                TrackedPair pair{};
                const auto id=s.recorded_frame();
                const bool matched=id && NativeTracking::get().resolve(id,pair);
                trace.write("event=classic_camera present=%llu tagged=%u passes=%u mixed=%u render_frame=%llu "
                            "request=%llu matched_pose=%u image_access=0\n",
                            c->presents,s.tagged,s.pass_count,unsigned(s.mixed_frames),id,
                            matched ? pair.sample.sequence : 0ull,unsigned(matched));
                report=true;
            }
#endif
            if (report) {
                trace.write("event=classic_sequence present=%llu source=%llu passes=%u triangles=%u full_after=%u "
                    "indexed_after=%u extra=%u copy=%u rejected_stage=0x%x ambiguous=%u repeated=%u order=%s "
                    "pipelines=%s render_passes=%s draw_counts=%s loads=%s rgb=%s "
                    "alpha=%s shape=%s indices=%s views=%s commands=%s vertices=%s "
                    "slices=%s areas=%s compositing=%s slate=%s\n",
                    c->presents,s.source,s.pass_count,s.halves,s.full_after,s.indexed_after,s.extra,
                    unsigned(s.copied),s.rejected_stages,unsigned(s.invalid || count!=1),s.repeated,s.order,
                    s.pipelines,s.passes,s.counts,s.loads,s.colors,s.alpha,s.shapes,s.streams,s.views,s.commands,s.vertices,
                    s.slices,s.areas,s.compositing,s.slate);
            }
        }
        for (uint32_t i = 0; i < count; ++i) {
            const auto item = d->probe.begin(queue, info->pSwapchains[i], info->pImageIndices[i]);
            if (i < DeviceProbe::max_chains) {
                pending[i] = item;
            } else {
                d->probe.retire(item.handle);
            }
        }
        if (auto* t = d->transfers.get()) {
            if (d->slate) {
                pair = d->slate->copy_pair;
                ticket = d->slate->copy_ticket;
                frame = d->slate->copy_frame;
                shared_view = d->slate->consume(t->flight.serial);
            }
            if (count == 1 && info->waitSemaphoreCount == 1) {
                proof = t->consume(pending[0], d->names->slot(t->flight.proof.handle, false), info->pWaitSemaphores[0]);
            } else {
                t->flight = {};
            }
        }
    }
#ifdef UEVR_ENABLE_VULKAN
    if (marker.id) {
        if (count==1) marker.key=pending[0].generation;
        stamp=FactoryMarkers::timeline.record(marker);
    }
#endif
    const auto result = d->present(queue, info);
    {
        Guard guard{d->observations};
        for (uint32_t i = 0; i < count && i < DeviceProbe::max_chains; ++i) {
            const auto r = chain_result(result, info->pResults, i);
            const auto& item = pending[i];
            const auto e = d->probe.end(item, r);
#ifdef UEVR_ENABLE_VULKAN
            if (marker.id && !i) {
                const auto* chain=d->probe.find(item.handle);
                const bool valid=count==1 && result==VK_SUCCESS && r==VK_SUCCESS &&
                    (e==Event::none || e==Event::first_match) && chain && !d->probe.lost &&
                    item.queue.handle==queue && chain->images.owns(item.image);
                FactoryMarkers::timeline.record({PresentTimeline::Stage::leave,GetCurrentThreadId(),
                    marker.id,item.generation,0,valid});
                if (d->camera->frames)
                    frame_job=d->camera->frames->presented(frame_read,item,stamp,
                        valid && marker.valid && d->probe.serial==item.generation && !chain->suboptimal);
            }
#endif
            if (proof && d->transfers->finish(d->probe, proof, r)) {
                if (shared_view) {
                    auto& s = *d->slate;
                    if (d->live && pair) authorized = d->live->accept(queue, proof, shared_view, ticket, item.queue.family);
                    ++s.matches;
                    if (s.reports < 16 && (s.last_source != proof.source || s.last_generation != proof.generation)) {
                        ++s.reports;
                        s.last_source = proof.source;
                        s.last_generation = proof.generation;
                        trace.write("event=slate_attachment device=%llu generation=%llu source=%llu view_id=%llu order=tonemap_slate_copy scene=composite_candidate\n",
                            d->probe.id, proof.generation, proof.source, shared_view);
                    }
                }
                if (proof.snapshot) d->readback.proof = proof;
                if (d->transfers->changed) {
                    trace.write("event=transfer device=%llu generation=%llu source=%llu named=%u op=%s extent=%ux%u format=%d synced=acquire_submit_present scene=unverified\n",
                        d->probe.id, proof.generation, proof.source, unsigned(proof.named), proof.blit ? "blit" : "copy",
                        proof.extent.width, proof.extent.height, int(proof.format));
                }
            }
            if (e == Event::first_match) {
                trace.write("event=present renderer=vulkan_wsi device=%llu generation=%llu image=%u "
                            "family=%u index=%u result=%d scene=unverified\n",
                            d->probe.id, item.generation, item.image.index,
                            item.queue.family, item.queue.index, int(r));
            } else {
                d->event(e, item.generation, r);
            }
        }
        if (d->live && d->live->owner == queue) {
            if (d->probe.lost || result != VK_SUCCESS) d->live->stop();
            if (d->live->tracking) d->slate->tracking_queue = queue;
            enqueue = d->live->retire(authorized, frame);
            pump = true;
        }
    }
#ifdef UEVR_ENABLE_VULKAN
    if (frame_job) d->camera->frames->signal(queue,*frame_job);
#endif
    if (pump) d->live->presented(queue, enqueue);
    return result;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL gdpa(VkDevice device, const char* name);

PFN_vkVoidFunction intercept(const char* name, PFN_vkVoidFunction next, bool track_images, bool transfers, bool snapshot, bool slate, bool live, bool classic) noexcept {
    if (!next) {
        return nullptr;
    }
#define HOOK(api, fn) if (std::strcmp(name, #api) == 0) return reinterpret_cast<PFN_vkVoidFunction>(static_cast<PFN_##api>(fn))
    HOOK(vkGetDeviceProcAddr, gdpa);
    HOOK(vkDestroyDevice, destroy_device);
    if (classic) {
        HOOK(vkCreateGraphicsPipelines, create_pipelines);
        HOOK(vkDestroyPipeline, destroy_pipeline);
        HOOK(vkCreateFramebuffer, create_fb);
        HOOK(vkCreateRenderPass, create_pass);
        HOOK(vkCreateRenderPass2KHR, create_pass2);
        HOOK(vkDestroyRenderPass, destroy_pass);
        HOOK(vkDestroyFramebuffer, destroy_fb);
        HOOK(vkCmdBeginRenderPass, pass);
        HOOK(vkCmdBeginRenderPass2KHR, pass2);
        HOOK(vkCmdEndRenderPass, end_pass);
        HOOK(vkCmdBindPipeline, bind_graphics);
        HOOK(vkCmdBindIndexBuffer, bind_index);
#if defined(VK_VERSION_1_4)
        HOOK(vkCmdBindIndexBuffer2, bind_index2<false>);
        HOOK(vkCmdBindIndexBuffer2KHR, bind_index2<true>);
#endif
        HOOK(vkCmdSetViewport, set_viewport);
        HOOK(vkCmdSetScissor, set_scissor);
        HOOK(vkCmdDrawIndexed, draw_indexed);
        HOOK(vkCmdDraw, draw);
    }
    if (live) {
        HOOK(vkCmdEndRendering, end_rendering<false>);
        HOOK(vkCmdEndRenderingKHR, end_rendering<true>);
        HOOK(vkCmdSetViewport, set_viewport);
        HOOK(vkCmdSetScissor, set_scissor);
        HOOK(vkCmdDrawIndexed, draw_indexed);
    }
    if (slate) {
        HOOK(vkCreateImageView, create_view);
        HOOK(vkDestroyImageView, destroy_view);
        HOOK(vkCmdBeginDebugUtilsLabelEXT, begin_label);
        HOOK(vkCmdEndDebugUtilsLabelEXT, end_label);
        HOOK(vkCmdBeginRendering, begin_rendering<false>);
        HOOK(vkCmdBeginRenderingKHR, begin_rendering<true>);
    }
    if (snapshot) {
        HOOK(vkDeviceWaitIdle, wait_idle);
    }
    if (transfers) {
        HOOK(vkBeginCommandBuffer, begin_command);
        HOOK(vkCmdCopyImage, copy_image);
        HOOK(vkCmdBlitImage, blit_image);
        HOOK(vkQueueSubmit, submit);
    }
    if (track_images) {
        HOOK(vkCreateImage, create_image);
        HOOK(vkDestroyImage, destroy_image);
        HOOK(vkSetDebugUtilsObjectNameEXT, debug_name);
        HOOK(vkDebugMarkerSetObjectNameEXT, marker_name);
    }
    HOOK(vkGetDeviceQueue, get_queue);
    HOOK(vkGetDeviceQueue2, get_queue2);
    HOOK(vkCreateSwapchainKHR, create_chain);
    HOOK(vkDestroySwapchainKHR, destroy_chain);
    HOOK(vkGetSwapchainImagesKHR, get_images);
    HOOK(vkAcquireNextImageKHR, acquire);
    HOOK(vkAcquireNextImage2KHR, acquire2);
#ifdef VK_KHR_swapchain_maintenance1
    HOOK(vkReleaseSwapchainImagesKHR, (release_images<VkReleaseSwapchainImagesInfoKHR, &Device::release_khr>));
#endif
#ifdef VK_EXT_swapchain_maintenance1
    HOOK(vkReleaseSwapchainImagesEXT, (release_images<VkReleaseSwapchainImagesInfoEXT, &Device::release_ext>));
#endif
    HOOK(vkQueuePresentKHR, present);
#undef HOOK
    return next;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL gdpa(VkDevice device, const char* name) {
    auto* d = Device::get(device);
    return d && name ? intercept(name, d->gdpa(device, name), d->names != nullptr, d->transfers != nullptr,
                                 d->wait_idle != nullptr, d->slate != nullptr, d->live != nullptr, d->classic != nullptr) : nullptr;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL gipa(VkInstance instance, const char* name) {
    if (!name) {
        return nullptr;
    }
    if (std::strcmp(name, "vkGetInstanceProcAddr") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(gipa);
    }
    if (std::strcmp(name, "vkCreateInstance") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(create_instance);
    }
    auto* i = Instance::get(instance);
    if (!i) {
        return nullptr;
    }
    const auto next = i->gipa(instance, name);
    // Only cache instance-level extension entry points actually resolved by
    // the app. Some loaders expose debug utilities through GIPA but not GDPA.
    if (i->track_images && next) {
        if (std::strcmp(name, "vkSetDebugUtilsObjectNameEXT") == 0) {
            i->debug_name.store(reinterpret_cast<PFN_vkSetDebugUtilsObjectNameEXT>(next), std::memory_order_release);
        } else if (std::strcmp(name, "vkDebugMarkerSetObjectNameEXT") == 0) {
            i->marker_name.store(reinterpret_cast<PFN_vkDebugMarkerSetObjectNameEXT>(next), std::memory_order_release);
        }
    }
    if (i->trace_slate && next) {
        if (i->classic && !std::strcmp(name, "vkCmdBeginRenderPass2KHR"))
            i->pass2.store(reinterpret_cast<PFN_vkCmdBeginRenderPass2KHR>(next));
        if (i->classic && !std::strcmp(name, "vkCreateRenderPass2KHR"))
            i->create_pass2.store(reinterpret_cast<PFN_vkCreateRenderPass2KHR>(next));
#if defined(VK_VERSION_1_4)
        if (i->classic && !std::strcmp(name, "vkCmdBindIndexBuffer2"))
            i->index2.store(reinterpret_cast<PFN_vkCmdBindIndexBuffer2>(next));
        if (i->classic && !std::strcmp(name, "vkCmdBindIndexBuffer2KHR"))
            i->index2_khr.store(reinterpret_cast<PFN_vkCmdBindIndexBuffer2KHR>(next));
#endif
        if (!std::strcmp(name, "vkCmdBeginDebugUtilsLabelEXT"))
            i->begin_label.store(reinterpret_cast<PFN_vkCmdBeginDebugUtilsLabelEXT>(next), std::memory_order_release);
        else if (!std::strcmp(name, "vkCmdEndDebugUtilsLabelEXT"))
            i->end_label.store(reinterpret_cast<PFN_vkCmdEndDebugUtilsLabelEXT>(next), std::memory_order_release);
        else if (!std::strcmp(name, "vkCmdBeginRendering"))
            i->rendering.store(reinterpret_cast<PFN_vkCmdBeginRendering>(next), std::memory_order_release);
        else if (!std::strcmp(name, "vkCmdBeginRenderingKHR"))
            i->rendering_khr.store(reinterpret_cast<PFN_vkCmdBeginRenderingKHR>(next), std::memory_order_release);
        else if (!std::strcmp(name, "vkCmdEndRendering"))
            i->end_rendering.store(reinterpret_cast<PFN_vkCmdEndRendering>(next), std::memory_order_release);
        else if (!std::strcmp(name, "vkCmdEndRenderingKHR"))
            i->end_rendering_khr.store(reinterpret_cast<PFN_vkCmdEndRenderingKHR>(next), std::memory_order_release);
    }
    if (next && std::strcmp(name, "vkCreateDevice") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(create_device);
    }
    if (next && std::strcmp(name, "vkDestroyInstance") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(destroy_instance);
    }
    return intercept(name, next, i->track_images, i->transfers, i->snapshot_after != 0, i->trace_slate, i->live, i->classic);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL get_physical(VkInstance instance, const char* name) {
    auto* i = Instance::get(instance);
    return i && i->physical && name ? i->physical(instance, name) : nullptr;
}
} // namespace

#ifdef UEVR_ENABLE_VULKAN
void uevr::vkprobe::FactoryCamera::report(const PresentTimeline::Report& r,bool installed,bool restored) noexcept {
    // Bounded control-thread export, after both callbacks have been restored.
    if (installed && restored && !r.unreliable) {
        for (unsigned i=0;i<r.matched && i<r.max_samples;++i) {
            const auto& m=r.samples[i];
            trace.write("event=present_pose present=%llu frame=%llu request=%llu generation=%llu handoff=%u image_access=0\n",
                m.present,m.frame,m.request,m.generation,unsigned(m.handoff));
        }
    }
    trace.write("event=present_markers installed=%u restored=%u unreliable=%u starts=%u ends=%u entered=%u returned=%u "
                "brackets=%u absent_pose=%u rejected=%u matched=%u handoffs=%u image_access=0\n",
                unsigned(installed),unsigned(restored),unsigned(r.unreliable),r.starts,r.ends,r.entered,r.returned,
                r.brackets,r.absent_pose,r.rejected,r.matched,r.handoffs);
}
void uevr::vkprobe::FactoryCamera::report_startup(unsigned state) noexcept {
    trace.write("event=factory_engine state=%u verified=%u\n",state,
                unsigned(state==unsigned(StereoStartup::State::created)));
}
void uevr::vkprobe::FactoryCamera::results(const FactoryFrames& f,bool restored) noexcept {
    if (f.continuous) {
        trace.write("event=host_retired restored=%u\n",unsigned(restored));
        trace.write("event=host_recording scene_slot_collisions=%u scene_unproven=%u combined_eyes=%u "
                    "recycled_eye=%u recycled_hud=%u\n",f.scene_collisions.load(),f.scene_unproven.load(),
                    f.combined_eyes.load(),f.recycled_eye.load(),f.recycled_hud.load());
        trace.write("event=host_timing measured=%u early_exports=%u pose_to_record_sum_ms=%llu "
                    "record_to_stage_sum_ms=%llu stage_to_publish_sum_ms=%llu after_submit=%u before_present=%u\n",
                    f.timed,f.early_exports,f.pose_to_record/1000,f.record_to_stage/1000,f.stage_to_publish/1000,
                    f.after_submit,f.before_present);
        const auto n=f.samples.load(std::memory_order_acquire);
        for (unsigned i=0;i<n;++i) {
            const auto& x=f.rejected[i];
            trace.write("event=host_layout_rejected present=%llu frame=%llu indexed=%u scene=%u mixed=%u incomplete=%u "
                        "invalid=%u order=%s commands=%s passes=%s pipelines=%s vertices=%s counts=%s loads=%s "
                        "streams=%s views=%s shapes=%s compositing=%s slate=%s slices=%s areas=%s\n",
                        x.present,x.frame,x.indexed,x.scene,x.mixed,x.incomplete,x.invalid,x.order,x.commands,
                        x.passes,x.pipelines,x.vertices,x.counts,x.loads,x.streams,x.views,x.shapes,x.compositing,
                        x.slate,x.slices,x.areas);
        }
    }
    for (unsigned i=0;!f.continuous && i<f.published.load() && i<std::size(f.receipts);++i) {
        const auto& x=f.receipts[i];
        trace.write("event=factory_pair present=%llu frame=%llu request=%llu generation=%llu\n",
                    x.present,x.frame,x.request,x.generation);
    }
    trace.write("event=factory_retire gpu=%u aged=%u unpaired=%u order=%u pose=%u occupied=%u late_export=%u\n",
                unsigned(f.output.enabled()),f.aged,f.unpaired,f.out_of_order,f.stale_pose,f.occupied,f.late_export);
    trace.write("event=factory_capture scene=%u composite=%u fenced=%u published=%u "
                "unsuitable=%u exhausted=%u expired=%u failed=%u wsi_reads=0\n",
                f.recorded.load(),f.composites.load(),f.fenced.load(),f.published.load(),
                f.unsuitable.load(),f.exhausted.load(),f.expired.load(),unsigned(f.failed.load()));
}
#endif

extern "C" VKAPI_ATTR VkResult VKAPI_CALL
vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* version) {
#ifdef UEVR_ENABLE_VULKAN
    if (!uevr::vkprobe::backend_layer_requested()) return VK_ERROR_INITIALIZATION_FAILED;
#endif
    if (!version || version->sType != LAYER_NEGOTIATE_INTERFACE_STRUCT ||
        version->loaderLayerInterfaceVersion < 2) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    version->loaderLayerInterfaceVersion = 2;
    version->pfnGetInstanceProcAddr = gipa;
    version->pfnGetDeviceProcAddr = gdpa;
    version->pfnGetPhysicalDeviceProcAddr = get_physical;
    return VK_SUCCESS;
}
