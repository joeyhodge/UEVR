// Optional hardware exercise. Only this test creates images or submits GPU work.
#define VK_USE_PLATFORM_WIN32_KHR
#include <vulkan/vulkan.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <vector>
#include "FactoryFrames.hpp"

namespace {
void require(bool ok, int line) {
    if (!ok) {
        std::fprintf(stderr, "Vulkan smoke check failed at line %d\n", line);
        std::exit(1);
    }
}
#define CHECK(x) require((x), __LINE__)
#define VK(x) CHECK((x) == VK_SUCCESS)

// Exercise both observations of a single app-owned image under synchronization
// validation. The smoke executable, not the injected layer, owns the test fence.
void check_planes(VkDevice device,VkPhysicalDevice gpu,VkQueue queue,VkCommandPool pool,VkExtent2D extent) {
    uevr::vkprobe::FactoryFrames frames{};
    frames.gpu.device=device;
    frames.gpu.gdpa=vkGetDeviceProcAddr;
    frames.gpu.physical=gpu;
    frames.gpu.properties=vkGetPhysicalDeviceMemoryProperties;
    frames.submit=vkQueueSubmit;
    frames.uuid[0]='1';
    CHECK(frames.init({0x31464b56,extent.width,extent.height,VK_FORMAT_A2B10G10R10_UNORM_PACK32}));
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType=VK_IMAGE_TYPE_2D;
    info.format=VkFormat(frames.header.format);
    info.extent={frames.header.width,frames.header.height,1};
    info.mipLevels=info.arrayLayers=1;
    info.samples=VK_SAMPLE_COUNT_1_BIT;
    info.usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    VkImage image{};
    VK(vkCreateImage(device,&info,nullptr,&image));
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(device,image,&req);
    VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    alloc.allocationSize=req.size;
    CHECK(req.memoryTypeBits);
    while (!(req.memoryTypeBits&(1u<<alloc.memoryTypeIndex))) ++alloc.memoryTypeIndex;
    VkDeviceMemory memory{};
    VK(vkAllocateMemory(device,&alloc,nullptr,&memory));
    VK(vkBindImageMemory(device,image,memory,0));
    VkCommandBufferAllocateInfo ci{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ci.commandPool=pool;
    ci.commandBufferCount=1;
    VkCommandBuffer cmd{};
    VK(vkAllocateCommandBuffers(device,&ci,&cmd));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK(vkBeginCommandBuffer(cmd,&begin));
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.image=image;
    b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    b.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    const auto transition=[&](VkImageLayout to,VkAccessFlags dst) {
        b.newLayout=to;
        b.dstAccessMask=dst;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             0,0,nullptr,0,nullptr,1,&b);
        b.oldLayout=to;
        b.srcAccessMask=dst;
    };
    for (unsigned i=0;i<2;++i) {
        transition(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_ACCESS_TRANSFER_WRITE_BIT);
        VkClearColorValue color{};
        color.float32[i]=1.0f;
        vkCmdClearColorImage(cmd,image,b.oldLayout,&color,1,&b.subresourceRange);
        if (!i) transition(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
        else transition(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_ACCESS_TRANSFER_READ_BIT);
        frames.record({cmd,image,i*frames.slots});
    }
    VK(vkEndCommandBuffer(cmd));
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount=1;
    submit.pCommandBuffers=&cmd;
    VK(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE));
    frames.signal(queue,frames.jobs[0]);
    CHECK(!frames.failed.load());
    VK(vkWaitForFences(device,1,&frames.jobs[0].fence,VK_TRUE,5000000000ull));
    const auto* data=static_cast<const uint32_t*>(frames.gpu.mapped);
    for (unsigned i=0;i<frames.bytes/4;++i) {
        CHECK(data[i]==0x3ff && data[i+frames.slots*frames.bytes/4]==0xffc00);
    }
    vkFreeCommandBuffers(device,pool,1,&cmd);
    vkDestroyImage(device,image,nullptr);
    vkFreeMemory(device,memory,nullptr);
    std::puts("Application image planes verified");
}

struct Window {
    HWND hwnd{};
    VkSurfaceKHR surface{};
    VkDevice device{};
    VkQueue queue{};
    VkCommandPool pool{};
    VkSwapchainKHR chain{};
    PFN_vkQueuePresentKHR present{};
    PFN_vkAcquireNextImage2KHR acquire2{};
    PFN_vkSetDebugUtilsObjectNameEXT set_name{};

    void name(VkImage image, const char* text) {
        VkDebugUtilsObjectNameInfoEXT label{VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT};
        label.objectType = VK_OBJECT_TYPE_IMAGE;
        label.objectHandle = reinterpret_cast<uint64_t>(image);
        label.pObjectName = text;
        VK(set_name(device, &label));
    }

    void open(VkInstance instance, VkPhysicalDevice gpu, uint32_t family, bool via_instance, bool legacy) {
        hwnd = CreateWindowW(L"STATIC", L"UEVR Vulkan test", WS_POPUP, 0, 0, 256, 144,
                             nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        CHECK(hwnd != nullptr);
        VkWin32SurfaceCreateInfoKHR win{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
        win.hinstance = GetModuleHandleW(nullptr);
        win.hwnd = hwnd;
        VK(vkCreateWin32SurfaceKHR(instance, &win, nullptr, &surface));
        VkBool32 supported{};
        VK(vkGetPhysicalDeviceSurfaceSupportKHR(gpu, family, surface, &supported));
        CHECK(supported == VK_TRUE);
        float priority = 1.0f;
        VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        q.queueFamilyIndex = family;
        q.queueCount = 1;
        q.pQueuePriorities = &priority;
        const char* swap = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
        VkDeviceCreateInfo dev{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        dev.queueCreateInfoCount = 1;
        dev.pQueueCreateInfos = &q;
        dev.enabledExtensionCount = 1;
        dev.ppEnabledExtensionNames = &swap;
        VK(vkCreateDevice(gpu, &dev, nullptr, &device));
        VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ii.imageType = VK_IMAGE_TYPE_2D;
        ii.format = VK_FORMAT_R8G8B8A8_UNORM;
        ii.extent = {128, 64, 1};
        ii.mipLevels = 1;
        ii.arrayLayers = 1;
        ii.samples = VK_SAMPLE_COUNT_1_BIT;
        ii.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        VkImage image{};
        VK(vkCreateImage(device, &ii, nullptr, &image));
        set_name = reinterpret_cast<PFN_vkSetDebugUtilsObjectNameEXT>(
            via_instance ? vkGetInstanceProcAddr(instance, "vkSetDebugUtilsObjectNameEXT") :
                           vkGetDeviceProcAddr(device, "vkSetDebugUtilsObjectNameEXT"));
        CHECK(set_name != nullptr);
        name(image, "SceneColor.ProbeOnly");
        vkDestroyImage(device, image, nullptr);
        VK(vkCreateImage(device, &ii, nullptr, &image));
        name(image, "RenderingBackBuffer");
        vkDestroyImage(device, image, nullptr);
        if (via_instance || legacy) {
            vkGetDeviceQueue(device, family, 0, &queue);
            present = reinterpret_cast<PFN_vkQueuePresentKHR>(vkGetInstanceProcAddr(instance, "vkQueuePresentKHR"));
        } else {
            VkDeviceQueueInfo2 qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_INFO_2};
            qi.queueFamilyIndex = family;
            vkGetDeviceQueue2(device, &qi, &queue);
            acquire2 = reinterpret_cast<PFN_vkAcquireNextImage2KHR>(vkGetDeviceProcAddr(device, "vkAcquireNextImage2KHR"));
            CHECK(acquire2 != nullptr);
            present = reinterpret_cast<PFN_vkQueuePresentKHR>(vkGetDeviceProcAddr(device, "vkQueuePresentKHR"));
        }
        CHECK(queue && present);
        VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        cp.queueFamilyIndex = family;
        VK(vkCreateCommandPool(device, &cp, nullptr, &pool));
        if (!legacy && !via_instance && std::getenv("UEVR_VULKAN_SMOKE_PLANES")) {
            check_planes(device,gpu,queue,pool,{1280,720});
            check_planes(device,gpu,queue,pool,{1920,1017});
        }
    }

    void render(VkPhysicalDevice gpu) {
        if (chain) {
            CHECK(SetWindowPos(hwnd, nullptr, 0, 0, 384, 216, SWP_NOZORDER | SWP_NOACTIVATE) != FALSE);
        }
        VkSurfaceCapabilitiesKHR caps{};
        VK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, surface, &caps));
        uint32_t n{};
        VK(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &n, nullptr));
        CHECK(n > 0);
        std::vector<VkSurfaceFormatKHR> formats(n);
        VK(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &n, formats.data()));
        VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
        ci.surface = surface;
        ci.minImageCount = caps.minImageCount;
        ci.imageFormat = formats.front().format;
        ci.imageColorSpace = formats.front().colorSpace;
        ci.imageExtent = caps.currentExtent;
        ci.imageArrayLayers = 1;
        ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        ci.preTransform = caps.currentTransform;
        ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        ci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
        ci.oldSwapchain = chain;
        VK(vkCreateSwapchainKHR(device, &ci, nullptr, &chain));
        vkDestroySwapchainKHR(device, ci.oldSwapchain, nullptr);

        VK(vkGetSwapchainImagesKHR(device, chain, &n, nullptr));
        std::vector<VkImage> images(n);
        if (n > 1) {
            uint32_t partial = 1;
            CHECK(vkGetSwapchainImagesKHR(device, chain, &partial, images.data()) == VK_INCOMPLETE);
        }
        VK(vkGetSwapchainImagesKHR(device, chain, &n, images.data()));
        VkFence fence{};
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VK(vkCreateFence(device, &fi, nullptr, &fence));
        VkAcquireNextImageInfoKHR ai{VK_STRUCTURE_TYPE_ACQUIRE_NEXT_IMAGE_INFO_KHR};
        ai.swapchain = chain;
        ai.timeout = 5000000000ull;
        ai.fence = fence;
        ai.deviceMask = 1;
        uint32_t index{};
        VK(acquire2 ? acquire2(device, &ai, &index) :
                      vkAcquireNextImageKHR(device, chain, ai.timeout, VK_NULL_HANDLE, fence, &index));
        VK(vkWaitForFences(device, 1, &fence, VK_TRUE, ai.timeout));
        vkDestroyFence(device, fence, nullptr);
        name(images[index], "VulkanBackBuffer");
        name(images[index], "VulkanBackBuffer"); // Exactly one WSI record, no consumed acquire.

        VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        allocate.commandPool = pool;
        allocate.commandBufferCount = 1;
        VkCommandBuffer cmd{};
        VK(vkAllocateCommandBuffers(device, &allocate, &cmd));
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        VK(vkBeginCommandBuffer(cmd, &begin));
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = images.at(index);
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &barrier);
        VK(vkEndCommandBuffer(cmd));
        VkSemaphoreCreateInfo semaphore_info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkSemaphore ready{};
        VK(vkCreateSemaphore(device,&semaphore_info,nullptr,&ready));
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &cmd;
        submit.signalSemaphoreCount=1;
        submit.pSignalSemaphores=&ready;
        VK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
        VkResult per_chain = VK_NOT_READY;
        VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        pi.waitSemaphoreCount=1;
        pi.pWaitSemaphores=&ready;
        pi.swapchainCount = 1;
        pi.pSwapchains = &chain;
        pi.pImageIndices = &index;
        pi.pResults = &per_chain;
        VK(present(queue, &pi));
        VK(per_chain);
        VK(vkQueueWaitIdle(queue));
        vkDestroySemaphore(device,ready,nullptr);
        vkFreeCommandBuffers(device, pool, 1, &cmd);
    }

    void close(VkInstance instance) {
        vkDestroyCommandPool(device, pool, nullptr);
        vkDestroySwapchainKHR(device, chain, nullptr);
        vkDestroyDevice(device, nullptr);
        vkDestroySurfaceKHR(instance, surface, nullptr);
        DestroyWindow(hwnd);
    }
};

void verify_runtime() {
    wchar_t system[MAX_PATH]{}, actual[MAX_PATH]{};
    const auto len = GetSystemDirectoryW(system, MAX_PATH);
    CHECK(len && len < MAX_PATH && !wcscat_s(system, L"\\vulkan-1.dll"));
    const auto loader = GetModuleHandleW(L"vulkan-1.dll");
    CHECK(loader);
    const auto n = GetModuleFileNameW(loader, actual, MAX_PATH);
    CHECK(n && n < MAX_PATH && !_wcsicmp(system, actual));
    CHECK(!GetModuleHandleW(L"VkLayer_khronos_validation.dll"));
    CHECK(GetModuleHandleW(L"UEVRVulkanProbe.dll"));
}

void exercise(bool legacy, bool runtime_only) {
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = legacy ? VK_API_VERSION_1_0 : VK_API_VERSION_1_1;
    app.pEngineName = "UEVR smoke";
    const char* names[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME,
                           VK_EXT_DEBUG_UTILS_EXTENSION_NAME,
                           VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,
                           VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME};
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pApplicationInfo = &app;
    ci.enabledExtensionCount = legacy ? 5 : 3;
    ci.ppEnabledExtensionNames = names;
    VkInstance instance{};
    VK(vkCreateInstance(&ci, nullptr, &instance));
    uint32_t n{};
    VK(vkEnumeratePhysicalDevices(instance, &n, nullptr));
    CHECK(n > 0);
    std::vector<VkPhysicalDevice> physical(n);
    VK(vkEnumeratePhysicalDevices(instance, &n, physical.data()));
    auto gpu = physical.front();
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &n, nullptr);
    std::vector<VkQueueFamilyProperties> queues(n);
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &n, queues.data());
    uint32_t family = 0;
    while (family < n && (!(queues[family].queueFlags & VK_QUEUE_GRAPHICS_BIT) ||
           !vkGetPhysicalDeviceWin32PresentationSupportKHR(gpu, family))) {
        ++family;
    }
    CHECK(family < n);
    Window a, b;
    a.open(instance, gpu, family, true, legacy);
    b.open(instance, gpu, family, false, legacy);
    if (runtime_only) verify_runtime();
    a.render(gpu);
    b.render(gpu);
    a.render(gpu);
    a.close(instance);
    b.render(gpu);
    b.close(instance);
    vkDestroyInstance(instance, nullptr);
}
} // namespace

int main(int argc, char** argv) {
    const bool runtime_only = argc == 2 && !std::strcmp(argv[1], "--runtime-only");
    CHECK(argc == 1 || runtime_only);
    exercise(true, runtime_only);
    exercise(false, runtime_only);
    return 0;
}
