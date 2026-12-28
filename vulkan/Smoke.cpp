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

namespace {
void require(bool ok, int line) {
    if (!ok) {
        std::fprintf(stderr, "Vulkan smoke check failed at line %d\n", line);
        std::exit(1);
    }
}
#define CHECK(x) require((x), __LINE__)
#define VK(x) CHECK((x) == VK_SUCCESS)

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
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &cmd;
        VK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
        VkResult per_chain = VK_NOT_READY;
        VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        pi.swapchainCount = 1;
        pi.pSwapchains = &chain;
        pi.pImageIndices = &index;
        pi.pResults = &per_chain;
        VK(present(queue, &pi));
        VK(per_chain);
        VK(vkQueueWaitIdle(queue));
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
