#pragma once
#include "TransferPlan.hpp"
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace uevr::vkprobe {
// The game owns its own instance and queues. Let the runtime select this
// device, then verify it against the game's adapter before importing anything.
struct VulkanXrDevice {
    XrInstance xr{};
    XrSystemId system{};
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    VkInstance instance{};
    VkPhysicalDevice gpu{};
    VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    uint32_t family = 0;
    float priority = 1.0f;
    VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    static constexpr const char* extensions_needed[]{VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME,
                                   VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME,VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME};
    VkPhysicalDeviceTimelineSemaphoreFeatures timeline{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
    VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &timeline};
    VkDevice device{};
    VkQueue queue{};
    XrSession session{};
    VulkanXrDevice()=default;
    VulkanXrDevice(const VulkanXrDevice&)=delete;
    VulkanXrDevice& operator=(const VulkanXrDevice&)=delete;

    static void check(int result,const char* name) {
        if (result!=0) {
            std::fprintf(stderr,"OpenXR Vulkan initialization failed: %s (%d)\n",name,result);
            throw std::runtime_error(name);
        }
    }
    template<class T> T resolve(const char* name) {
        PFN_xrVoidFunction fn{};
        check(xrGetInstanceProcAddr(xr,name,&fn),name);
        if (!fn) throw std::runtime_error(name);
        return reinterpret_cast<T>(fn);
    }
    void open(const char* expected,uint32_t minor,bool simulator,bool diagnostic,
              bool gpu_mode,bool shared=false,VkFormat format=VK_FORMAT_UNDEFINED) {
#define XR_DEVICE_OK(expression) check(int(expression),#expression)
#define XR_DEVICE_REQUIRE(test) check((test) ? 0 : -1,#test)
        XR_DEVICE_REQUIRE(!xr && expected && (!diagnostic || simulator));
        XrInstanceCreateInfo info{XR_TYPE_INSTANCE_CREATE_INFO};
        std::strcpy(info.applicationInfo.applicationName, diagnostic ? "UEVR Vulkan test" : "UEVR Vulkan");
        info.applicationInfo.apiVersion = diagnostic ? XR_CURRENT_API_VERSION : XR_MAKE_VERSION(1,0,0);
        const char* extension = XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME;
        info.enabledExtensionCount = 1;
        info.enabledExtensionNames = &extension;
        XR_DEVICE_OK(xrCreateInstance(&info, &xr));
        XrInstanceProperties runtime{XR_TYPE_INSTANCE_PROPERTIES};
        XR_DEVICE_OK(xrGetInstanceProperties(xr, &runtime));
        std::printf("runtime=%s\n", runtime.runtimeName);
        XR_DEVICE_REQUIRE(simulator == (std::strstr(runtime.runtimeName, "OpenXR Simulator")!=nullptr));
        XrSystemGetInfo system_info{XR_TYPE_SYSTEM_GET_INFO};
        system_info.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
        XR_DEVICE_OK(xrGetSystem(xr, &system_info, &system));

#define EXT(name) resolve<PFN_##name>(#name)
        XrGraphicsRequirementsVulkan2KHR requirements{XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN2_KHR};
        XR_DEVICE_OK(EXT(xrGetVulkanGraphicsRequirements2KHR)(xr, system, &requirements));
        if (!diagnostic && XR_VERSION_MAJOR(requirements.maxApiVersionSupported)==1)
            minor=std::min(minor,uint32_t(XR_VERSION_MINOR(requirements.maxApiVersionSupported)));
        XR_DEVICE_REQUIRE(minor>=1 && minor<=4);
        const auto version = XR_MAKE_VERSION(1, minor, 0);
        std::printf("OpenXR Vulkan range: %u.%u to %u.%u\n",
                    unsigned(XR_VERSION_MAJOR(requirements.minApiVersionSupported)),
                    unsigned(XR_VERSION_MINOR(requirements.minApiVersionSupported)),
                    unsigned(XR_VERSION_MAJOR(requirements.maxApiVersionSupported)),
                    unsigned(XR_VERSION_MINOR(requirements.maxApiVersionSupported)));
        XR_DEVICE_REQUIRE(requirements.minApiVersionSupported <= version && version <= requirements.maxApiVersionSupported);
        app.pApplicationName = diagnostic ? "UEVR Vulkan test" : "UEVR Vulkan";
        app.apiVersion = VK_MAKE_API_VERSION(0, 1, minor, 0);
        uint32_t loader{};
        XR_DEVICE_OK(vkEnumerateInstanceVersion(&loader));
        XR_DEVICE_REQUIRE(loader >= app.apiVersion);
        VkInstanceCreateInfo instance_info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        instance_info.pApplicationInfo = &app;
        XrVulkanInstanceCreateInfoKHR create{XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR};
        create.systemId = system;
        create.pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
        create.vulkanCreateInfo = &instance_info;
        VkResult result = VK_ERROR_INITIALIZATION_FAILED;
        XR_DEVICE_OK(EXT(xrCreateVulkanInstanceKHR)(xr, &create, &instance, &result));
        XR_DEVICE_OK(result);
        std::printf("Vulkan instance API requested: 1.%u\n", minor);
        XrVulkanGraphicsDeviceGetInfoKHR gpu_info{XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR};
        gpu_info.systemId = system;
        gpu_info.vulkanInstance = instance;
        XR_DEVICE_OK(EXT(xrGetVulkanGraphicsDevice2KHR)(xr, &gpu_info, &gpu));
        VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
        vkGetPhysicalDeviceProperties2(gpu, &props);
        char uuid[2 * VK_UUID_SIZE + 1]{};
        for (size_t n = 0; n < VK_UUID_SIZE; ++n) {
            sprintf_s(uuid + 2 * n, 3, "%02x", unsigned(id.deviceUUID[n]));
        }
        XR_DEVICE_REQUIRE(props.properties.apiVersion >= app.apiVersion);
        XR_DEVICE_REQUIRE(id.deviceLUIDValid && std::strcmp(uuid, expected) == 0);
        std::printf("GPU matched game probe: %s\n", props.properties.deviceName);

        VkPhysicalDeviceExternalBufferInfo bi{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO};
        bi.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
        bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        VkExternalBufferProperties bp{VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES};
        vkGetPhysicalDeviceExternalBufferProperties(gpu, &bi, &bp);
        VkPhysicalDeviceExternalSemaphoreInfo si{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO};
        si.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT;
        VkExternalSemaphoreProperties sp{VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
        vkGetPhysicalDeviceExternalSemaphoreProperties(gpu, &si, &sp);
        std::printf("Win32 opaque transfer buffer features=0x%x binary semaphore features=0x%x\n",
                    bp.externalMemoryProperties.externalMemoryFeatures, sp.externalSemaphoreFeatures);
        uint32_t count{};
        vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, nullptr);
        std::vector<VkQueueFamilyProperties> families(count);
        vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, families.data());
        const VkQueueFlags required = VK_QUEUE_GRAPHICS_BIT | (gpu_mode ? VK_QUEUE_COMPUTE_BIT : 0);
        while (family < count && (families[family].queueFlags & required)!=required) {
            ++family;
        }
        XR_DEVICE_REQUIRE(family < count);
        if (gpu_mode) XR_DEVICE_REQUIRE(families[family].queueFlags & VK_QUEUE_COMPUTE_BIT);
        q.queueFamilyIndex = family;
        q.queueCount = 1;
        q.pQueuePriorities = &priority;
        // The peer and the Win32 interop runtime can both use timeline semaphores.
        const bool needs_extension = app.apiVersion < VK_API_VERSION_1_2;
        const bool external=shared || gpu_mode;
        const unsigned extension_count=(external ? 2u : 0u) + unsigned(needs_extension);
        const auto extension_names=extensions_needed+(external ? 0 : 2);
        if (shared) {
            XR_DEVICE_REQUIRE(format==VK_FORMAT_A2B10G10R10_UNORM_PACK32);
            XR_DEVICE_REQUIRE(TransferPlan::supported(bp.externalMemoryProperties,sp));
        }
        if (extension_count) {
            uint32_t ext_count{};
            XR_DEVICE_OK(vkEnumerateDeviceExtensionProperties(gpu, nullptr, &ext_count, nullptr));
            std::vector<VkExtensionProperties> extensions(ext_count);
            XR_DEVICE_OK(vkEnumerateDeviceExtensionProperties(gpu, nullptr, &ext_count, extensions.data()));
            for (unsigned i=0;i<extension_count;++i)
                XR_DEVICE_REQUIRE(std::any_of(extensions.begin(), extensions.end(), [&](const auto& ext) {
                    return std::strcmp(ext.extensionName,extension_names[i])==0;
                }));
        }
        VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &timeline};
        vkGetPhysicalDeviceFeatures2(gpu, &features);
        XR_DEVICE_REQUIRE(timeline.timelineSemaphore);
        device_info.queueCreateInfoCount = 1;
        device_info.pQueueCreateInfos = &q;
        device_info.enabledExtensionCount=extension_count;
        device_info.ppEnabledExtensionNames=extension_count ? extension_names : nullptr;
        XrVulkanDeviceCreateInfoKHR make{XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR};
        make.systemId = system;
        make.pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
        make.vulkanPhysicalDevice = gpu;
        make.vulkanCreateInfo = &device_info;
        result = VK_ERROR_INITIALIZATION_FAILED;
        XR_DEVICE_OK(EXT(xrCreateVulkanDeviceKHR)(xr, &make, &device, &result));
        XR_DEVICE_OK(result);
        vkGetDeviceQueue(device, family, 0, &queue);
        XR_DEVICE_REQUIRE(queue);
        XrGraphicsBindingVulkan2KHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN2_KHR};
        binding.instance = instance;
        binding.physicalDevice = gpu;
        binding.device = device;
        binding.queueFamilyIndex = family;
        XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO, &binding};
        sci.systemId = system;
        XR_DEVICE_OK(xrCreateSession(xr, &sci, &session));
#undef EXT
#undef XR_DEVICE_OK
#undef XR_DEVICE_REQUIRE
    }

    XrResult close() noexcept {
        XrResult result=XR_SUCCESS;
        if (session) { result=xrDestroySession(session); session={}; }
        if (device) { vkDestroyDevice(device,nullptr); device={}; }
        if (instance) { vkDestroyInstance(instance,nullptr); instance={}; }
        if (xr) {
            const auto end=xrDestroyInstance(xr);
            if (result==XR_SUCCESS) result=end;
            xr={};
        }
        return result;
    }
    ~VulkanXrDevice() { close(); }
};
} // namespace uevr::vkprobe
