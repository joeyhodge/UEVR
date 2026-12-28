// Standalone hardware test. Uses test colors or one offline desktop frame;
// never opens the game's Vulkan device, resources or synchronization objects.
#include "Frame.hpp"
#include <vulkan/vulkan.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

namespace {
using uevr::vkprobe::FrameHeader;
void check(int result, const char* expression, int line) {
    if (result != 0) {
        std::fprintf(stderr, "Simulator test failed at %d: %s (%d)\n", line, expression, result);
        std::exit(1);
    }
}
#define REQUIRE(test) check((test) ? 0 : -1, #test, __LINE__)
#define OK(api) check(int(api), #api, __LINE__)

template<class T>
T resolve(XrInstance xr, const char* name) {
    PFN_xrVoidFunction proc{};
    OK(xrGetInstanceProcAddr(xr, name, &proc));
    REQUIRE(proc);
    return reinterpret_cast<T>(proc);
}

struct Replay {
    FrameHeader header{};
    bool split{};
    VkBuffer buffer{};
    VkDeviceMemory memory{};

    uint32_t eye_width() const noexcept { return split ? header.width / 2 : header.width; }

    void load(VkDevice device, VkPhysicalDevice gpu, VkFormat format) {
        auto path = std::make_unique<wchar_t[]>(32768);
        const auto len = GetEnvironmentVariableW(L"UEVR_VULKAN_REPLAY_FILE", path.get(), 32768);
        REQUIRE(len && len < 32768);
        const auto file = CreateFileW(path.get(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
        REQUIRE(file != INVALID_HANDLE_VALUE && GetFileType(file) == FILE_TYPE_DISK);
        DWORD count{};
        REQUIRE(ReadFile(file, &header, sizeof(header), &count, nullptr) && count == sizeof(header));
        const auto bytes = header.bytes();
        LARGE_INTEGER length{};
        REQUIRE(bytes && header.format == uint32_t(format) && GetFileSizeEx(file, &length) &&
                length.QuadPart == LONGLONG(sizeof(header) + bytes));
        REQUIRE(!split || (header.width % 2 == 0));
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        // One upload and a disjoint first-frame verification range per eye.
        bi.size = 3ull * bytes;
        bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        OK(vkCreateBuffer(device, &bi, nullptr, &buffer));
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device, buffer, &req);
        VkPhysicalDeviceMemoryProperties props{};
        vkGetPhysicalDeviceMemoryProperties(gpu, &props);
        constexpr auto wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        dedicated.buffer = buffer;
        VkMemoryAllocateInfo mi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &dedicated};
        mi.allocationSize = req.size;
        for (; mi.memoryTypeIndex < props.memoryTypeCount; ++mi.memoryTypeIndex) {
            const auto flags = props.memoryTypes[mi.memoryTypeIndex].propertyFlags;
            if ((req.memoryTypeBits & (1u << mi.memoryTypeIndex)) && (flags & wanted) == wanted &&
                !(flags & VK_MEMORY_PROPERTY_PROTECTED_BIT)) break;
        }
        REQUIRE(mi.memoryTypeIndex < props.memoryTypeCount);
        OK(vkAllocateMemory(device, &mi, nullptr, &memory));
        OK(vkBindBufferMemory(device, buffer, memory, 0));
        void* data{};
        OK(vkMapMemory(device, memory, 0, bi.size, 0, &data));
        REQUIRE(ReadFile(file, data, bytes, &count, nullptr) && count == bytes);
        auto* pixels = static_cast<unsigned char*>(data);
        std::memset(pixels + bytes, 0x55, bytes);
        std::memset(pixels + 2 * bytes, 0xaa, bytes);
        REQUIRE(CloseHandle(file));
        vkUnmapMemory(device, memory);
        std::printf("desktop replay extent=%ux%u format=%u bytes=%u\n",
                    header.width, header.height, header.format, bytes);
    }

    void verify(VkDevice device) const {
        const auto bytes = header.bytes();
        void* data{};
        OK(vkMapMemory(device, memory, 0, 3ull * bytes, 0, &data));
        const auto* pixels = static_cast<const unsigned char*>(data);
        if (split) {
            REQUIRE(uevr::vkprobe::matches_emulated_eyes(header, {pixels, bytes},
                    {pixels + bytes, bytes / 2}, {pixels + 2 * bytes, bytes / 2}));
        } else {
            REQUIRE(std::memcmp(pixels, pixels + bytes, bytes) == 0);
            REQUIRE(std::memcmp(pixels, pixels + 2 * bytes, bytes) == 0);
        }
        vkUnmapMemory(device, memory);
        std::puts(split ? "Verified first projection: distinct left and right images match their original desktop halves"
                        : "Verified first projection: both acquired images match the desktop bytes");
    }

    void release(VkDevice device) {
        if (buffer) vkDestroyBuffer(device, buffer, nullptr);
        if (memory) vkFreeMemory(device, memory, nullptr);
    }
};

struct Eye {
    XrSwapchain chain{};
    std::vector<XrSwapchainImageVulkan2KHR> images;
    XrCompositionLayerProjectionView projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};

    void init(XrSession session, int64_t format, const XrViewConfigurationView& view, const Replay& replay) {
        XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
        info.format = format;
        info.width = (std::min)(view.recommendedImageRectWidth, 512u);
        info.height = (std::min)(view.recommendedImageRectHeight, 512u);
        if (replay.buffer) {
            info.usageFlags |= XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT;
            info.width = replay.eye_width();
            info.height = replay.header.height;
            REQUIRE(info.width <= view.maxImageRectWidth && info.height <= view.maxImageRectHeight);
        }
        info.mipCount = info.faceCount = info.arraySize = info.sampleCount = 1;
        OK(xrCreateSwapchain(session, &info, &chain));
        uint32_t count{};
        OK(xrEnumerateSwapchainImages(chain, 0, &count, nullptr));
        REQUIRE(count > 0);
        images.resize(count, XrSwapchainImageVulkan2KHR{XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR});
        OK(xrEnumerateSwapchainImages(chain, count, &count,
            reinterpret_cast<XrSwapchainImageBaseHeader*>(images.data())));
        REQUIRE(count == images.size());
        for (const auto& image : images) {
            REQUIRE(image.image);
        }
        projection.subImage.swapchain = chain;
        projection.subImage.imageRect.extent = {int32_t(info.width), int32_t(info.height)};
        std::printf("eye swapchain format=%lld size=%ux%u images=%u\n", format, info.width, info.height, count);
    }

    void record(VkCommandBuffer cmd, const XrView& view, const Replay& replay,
                uint32_t eye, bool first) {
        XrSwapchainImageAcquireInfo acquire{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
        XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
        wait.timeout = 5000000000ll;
        uint32_t index{};
        OK(xrAcquireSwapchainImage(chain, &acquire, &index));
        OK(xrWaitSwapchainImage(chain, &wait));
        REQUIRE(index < images.size());
        projection.pose = view.pose;
        projection.fov = view.fov;
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = images[index].image;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &barrier);
        if (replay.buffer) {
            VkBufferImageCopy copy{};
            copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            copy.imageExtent = {replay.eye_width(), replay.header.height, 1};
            if (replay.split) {
                copy.bufferRowLength = replay.header.width;
                copy.bufferOffset = eye * replay.eye_width() * 4ull;
            }
            vkCmdCopyBufferToImage(cmd, replay.buffer, barrier.image, barrier.newLayout, 1, &copy);
            if (first) {
                barrier.oldLayout = barrier.newLayout;
                barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                     0, 0, nullptr, 0, nullptr, 1, &barrier);
                copy.bufferOffset = (eye + 1) * replay.header.bytes();
                copy.bufferRowLength = 0;
                vkCmdCopyImageToBuffer(cmd, barrier.image, barrier.newLayout, replay.buffer, 1, &copy);
                VkBufferMemoryBarrier host{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
                host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
                host.srcQueueFamilyIndex = host.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                host.buffer = replay.buffer;
                host.offset = copy.bufferOffset;
                host.size = replay.header.bytes();
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                                     0, 0, nullptr, 1, &host, 0, nullptr);
            }
        } else {
            VkClearColorValue clear{{eye ? 0.05f : 0.55f, 0.08f, eye ? 0.55f : 0.05f, 1.0f}};
            vkCmdClearColorImage(cmd, barrier.image, barrier.newLayout, &clear, 1, &barrier.subresourceRange);
        }
        barrier.oldLayout = barrier.newLayout;
        barrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT;
        barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &barrier);
    }
};

constexpr auto stereo = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
constexpr auto opaque = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;

void run(XrInstance xr, XrSystemId system, XrSession session, VkDevice device, VkQueue queue, uint32_t family,
         VkFormat format, const Replay& replay) {
    uint32_t count{};
    OK(xrEnumerateSwapchainFormats(session, 0, &count, nullptr));
    std::vector<int64_t> formats(count);
    OK(xrEnumerateSwapchainFormats(session, count, &count, formats.data()));
    std::printf("XR formats:");
    for (auto f : formats) {
        std::printf(" %lld", f);
    }
    std::puts("");
    REQUIRE(std::find(formats.begin(), formats.end(), format) != formats.end());
    XrViewConfigurationView config[2]{{XR_TYPE_VIEW_CONFIGURATION_VIEW}, {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
    OK(xrEnumerateViewConfigurationViews(xr, system, stereo, 2, &count, config));
    REQUIRE(count == 2);
    Eye eyes[2];
    for (int j = 0; j < 2; ++j) {
        eyes[j].init(session, format, config[j], replay);
    }
    XrReferenceSpaceCreateInfo space_info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    space_info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    space_info.poseInReferenceSpace.orientation.w = 1;
    XrSpace space{};
    OK(xrCreateReferenceSpace(session, &space_info, &space));
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.queueFamilyIndex = family;
    VkCommandPool pool{};
    OK(vkCreateCommandPool(device, &pi, nullptr, &pool));
    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc.commandPool = pool;
    alloc.commandBufferCount = 1;
    VkCommandBuffer cmd{};
    OK(vkAllocateCommandBuffers(device, &alloc, &cmd));
    VkFence fence{};
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    OK(vkCreateFence(device, &fi, nullptr, &fence));

    bool running{}, requested{}, ended{};
    // Simulator status is sampled, not flushed synchronously by xrEndFrame.
    // Leave a tail so the verifier can observe at least 60 full projections.
    constexpr uint32_t test_frames = 90;
    uint32_t frames{};
    const auto deadline = GetTickCount64() + 20000;
    while (!ended && GetTickCount64() < deadline) {
        XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
        auto polled = xrPollEvent(xr, &event);
        if (polled != XR_EVENT_UNAVAILABLE) {
            OK(polled);
            if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
                auto state = reinterpret_cast<XrEventDataSessionStateChanged*>(&event)->state;
                if (state == XR_SESSION_STATE_READY && !running) {
                    XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO};
                    begin.primaryViewConfigurationType = stereo;
                    OK(xrBeginSession(session, &begin));
                    running = true;
                }
                if (state == XR_SESSION_STATE_STOPPING && running) {
                    OK(xrEndSession(session));
                    ended = true;
                }
                REQUIRE(state != XR_SESSION_STATE_LOSS_PENDING && state != XR_SESSION_STATE_EXITING);
            }
            continue;
        }
        if (!running || requested) {
            Sleep(5);
            continue;
        }
        XrFrameWaitInfo wait{XR_TYPE_FRAME_WAIT_INFO};
        XrFrameState state{XR_TYPE_FRAME_STATE};
        OK(xrWaitFrame(session, &wait, &state));
        XrFrameBeginInfo begin{XR_TYPE_FRAME_BEGIN_INFO};
        OK(xrBeginFrame(session, &begin));
        XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};
        end.environmentBlendMode = opaque;
        end.displayTime = state.predictedDisplayTime;
        XrCompositionLayerProjection layer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        const auto* header = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&layer);
        XrCompositionLayerProjectionView projections[2]{};
        if (state.shouldRender) {
            XrViewLocateInfo locate{XR_TYPE_VIEW_LOCATE_INFO};
            locate.viewConfigurationType = stereo;
            locate.displayTime = state.predictedDisplayTime;
            locate.space = space;
            XrViewState views{XR_TYPE_VIEW_STATE};
            XrView view[2]{{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
            OK(xrLocateViews(session, &locate, &views, 2, &count, view));
            constexpr auto valid = XR_VIEW_STATE_ORIENTATION_VALID_BIT | XR_VIEW_STATE_POSITION_VALID_BIT;
            if (count == 2 && (views.viewStateFlags & valid) == valid) {
                OK(vkResetCommandPool(device, pool, 0));
                VkCommandBufferBeginInfo start{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
                OK(vkBeginCommandBuffer(cmd, &start));
                for (uint32_t i = 0; i < 2; ++i) eyes[i].record(cmd, view[i], replay, i, !frames);
                OK(vkEndCommandBuffer(cmd));
                VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
                submit.commandBufferCount = 1;
                submit.pCommandBuffers = &cmd;
                OK(vkQueueSubmit(queue, 1, &submit, fence));
                // Deliberately serialized for a finite standalone test only.
                OK(vkWaitForFences(device, 1, &fence, VK_TRUE, 5000000000ull));
                if (!frames && replay.buffer) replay.verify(device);
                OK(vkResetFences(device, 1, &fence));
                for (int j = 0; j < 2; ++j) {
                    XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
                    OK(xrReleaseSwapchainImage(eyes[j].chain, &release));
                    projections[j] = eyes[j].projection;
                }
                layer.space = space;
                layer.viewCount = 2;
                layer.views = projections;
                end.layerCount = 1;
                end.layers = &header;
            }
        }
        OK(xrEndFrame(session, &end));
        if (end.layerCount && ++frames == test_frames) {
            OK(xrRequestExitSession(session));
            requested = true;
        }
    }
    REQUIRE(ended && requested && frames == test_frames);
    std::printf("submitted %u %s frames\n", frames, replay.buffer ? "desktop replay" : "synthetic stereo");
    vkDestroyFence(device, fence, nullptr);
    vkDestroyCommandPool(device, pool, nullptr);
    OK(xrDestroySpace(space));
    for (auto& eye : eyes) {
        OK(xrDestroySwapchain(eye.chain));
    }
}
} // namespace

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    const auto* manifest = std::getenv("XR_RUNTIME_JSON");
    const bool split = argc == 5 && std::strcmp(argv[4], "split-emulated") == 0;
    REQUIRE(manifest && (argc == 3 || argc == 4 || split || (argc == 5 && std::strcmp(argv[4], "replay") == 0)));
    const char* api = argc >= 4 ? argv[3] : "1.2";
    REQUIRE(std::strlen(api) == 3 && api[0] == '1' && api[1] == '.' && api[2] >= '1' && api[2] <= '4');
    const uint32_t minor = uint32_t(api[2] - '0');
    const auto* filename = std::strrchr(manifest, '\\');
    REQUIRE(filename && _stricmp(filename + 1, "openxr_simulator.json") == 0);
    REQUIRE(std::strlen(argv[1]) == VK_UUID_SIZE * 2 && std::strspn(argv[1], "0123456789abcdef") == VK_UUID_SIZE * 2);
    REQUIRE(std::strlen(argv[2]) == 2 && std::strspn(argv[2], "0123456789") == 2);
    const auto format = static_cast<VkFormat>(std::atoi(argv[2]));
    REQUIRE(format == VK_FORMAT_R8G8B8A8_SRGB || format == VK_FORMAT_B8G8R8A8_SRGB ||
            format == VK_FORMAT_R8G8B8A8_UNORM || format == VK_FORMAT_B8G8R8A8_UNORM ||
            format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 || format == VK_FORMAT_R16G16B16A16_SFLOAT);
    XrInstanceCreateInfo info{XR_TYPE_INSTANCE_CREATE_INFO};
    std::strcpy(info.applicationInfo.applicationName, "UEVR Vulkan test");
    info.applicationInfo.apiVersion = XR_CURRENT_API_VERSION;
    const char* extension = XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME;
    info.enabledExtensionCount = 1;
    info.enabledExtensionNames = &extension;
    XrInstance xr{};
    OK(xrCreateInstance(&info, &xr));
    XrInstanceProperties runtime{XR_TYPE_INSTANCE_PROPERTIES};
    OK(xrGetInstanceProperties(xr, &runtime));
    std::printf("runtime=%s\n", runtime.runtimeName);
    REQUIRE(std::strstr(runtime.runtimeName, "OpenXR Simulator"));
    XrSystemGetInfo system_info{XR_TYPE_SYSTEM_GET_INFO};
    system_info.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    XrSystemId system{};
    OK(xrGetSystem(xr, &system_info, &system));

#define EXT(name) resolve<PFN_##name>(xr, #name)
    XrGraphicsRequirementsVulkan2KHR requirements{XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN2_KHR};
    OK(EXT(xrGetVulkanGraphicsRequirements2KHR)(xr, system, &requirements));
    const auto version = XR_MAKE_VERSION(1, minor, 0);
    std::printf("OpenXR Vulkan range: %u.%u to %u.%u\n",
                unsigned(XR_VERSION_MAJOR(requirements.minApiVersionSupported)),
                unsigned(XR_VERSION_MINOR(requirements.minApiVersionSupported)),
                unsigned(XR_VERSION_MAJOR(requirements.maxApiVersionSupported)),
                unsigned(XR_VERSION_MINOR(requirements.maxApiVersionSupported)));
    REQUIRE(requirements.minApiVersionSupported <= version && version <= requirements.maxApiVersionSupported);
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "UEVR Vulkan test";
    app.apiVersion = VK_MAKE_API_VERSION(0, 1, minor, 0);
    uint32_t loader{};
    OK(vkEnumerateInstanceVersion(&loader));
    REQUIRE(loader >= app.apiVersion);
    VkInstanceCreateInfo instance_info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    instance_info.pApplicationInfo = &app;
    XrVulkanInstanceCreateInfoKHR create{XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR};
    create.systemId = system;
    create.pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
    create.vulkanCreateInfo = &instance_info;
    VkInstance instance{};
    VkResult result = VK_ERROR_INITIALIZATION_FAILED;
    OK(EXT(xrCreateVulkanInstanceKHR)(xr, &create, &instance, &result));
    OK(result);
    std::printf("Vulkan instance API requested: %s\n", api);
    XrVulkanGraphicsDeviceGetInfoKHR gpu_info{XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR};
    gpu_info.systemId = system;
    gpu_info.vulkanInstance = instance;
    VkPhysicalDevice gpu{};
    OK(EXT(xrGetVulkanGraphicsDevice2KHR)(xr, &gpu_info, &gpu));
    VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
    vkGetPhysicalDeviceProperties2(gpu, &props);
    char uuid[2 * VK_UUID_SIZE + 1]{};
    for (size_t n = 0; n < VK_UUID_SIZE; ++n) {
        sprintf_s(uuid + 2 * n, 3, "%02x", unsigned(id.deviceUUID[n]));
    }
    REQUIRE(props.properties.apiVersion >= app.apiVersion);
    REQUIRE(id.deviceLUIDValid && std::strcmp(uuid, argv[1]) == 0);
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
    uint32_t family = 0;
    while (family < count && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
        ++family;
    }
    REQUIRE(family < count);
    float priority = 1.0f;
    VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    q.queueFamilyIndex = family;
    q.queueCount = 1;
    q.pQueuePriorities = &priority;
    // Simulator 1.7 imports a D3D12 fence as a timeline semaphore on this device.
    const char* timeline_extension = VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME;
    const bool needs_extension = app.apiVersion < VK_API_VERSION_1_2;
    if (needs_extension) {
        uint32_t ext_count{};
        OK(vkEnumerateDeviceExtensionProperties(gpu, nullptr, &ext_count, nullptr));
        std::vector<VkExtensionProperties> extensions(ext_count);
        OK(vkEnumerateDeviceExtensionProperties(gpu, nullptr, &ext_count, extensions.data()));
        REQUIRE(std::any_of(extensions.begin(), extensions.end(), [&](const auto& ext) {
            return std::strcmp(ext.extensionName, timeline_extension) == 0;
        }));
    }
    VkPhysicalDeviceTimelineSemaphoreFeatures timeline{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &timeline};
    vkGetPhysicalDeviceFeatures2(gpu, &features);
    REQUIRE(timeline.timelineSemaphore);
    VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &timeline};
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &q;
    if (needs_extension) {
        device_info.enabledExtensionCount = 1;
        device_info.ppEnabledExtensionNames = &timeline_extension;
    }
    XrVulkanDeviceCreateInfoKHR make{XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR};
    make.systemId = system;
    make.pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
    make.vulkanPhysicalDevice = gpu;
    make.vulkanCreateInfo = &device_info;
    VkDevice device{};
    result = VK_ERROR_INITIALIZATION_FAILED;
    OK(EXT(xrCreateVulkanDeviceKHR)(xr, &make, &device, &result));
    OK(result);
    VkQueue queue{};
    vkGetDeviceQueue(device, family, 0, &queue);
    REQUIRE(queue);
    XrGraphicsBindingVulkan2KHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN2_KHR};
    binding.instance = instance;
    binding.physicalDevice = gpu;
    binding.device = device;
    binding.queueFamilyIndex = family;
    XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO, &binding};
    sci.systemId = system;
    XrSession session{};
    OK(xrCreateSession(xr, &sci, &session));
    Replay replay{};
    replay.split = split;
    if (argc == 5) replay.load(device, gpu, format);
    run(xr, system, session, device, queue, family, format, replay);
    replay.release(device);
    OK(xrDestroySession(session));
    vkDestroyDevice(device, nullptr);
    vkDestroyInstance(instance, nullptr);
    OK(xrDestroyInstance(xr));
    std::puts("Simulator teardown complete");
    return 0;
}
