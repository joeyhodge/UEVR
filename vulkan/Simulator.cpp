// Standalone hardware test. Uses test colors, an offline frame or a live mailbox;
// never opens the game's Vulkan device, resources or synchronization objects.
#include "Frame.hpp"
#include "VulkanComponent.hpp"
#include "SimulatorOverlay.hpp"
#include "GpuControl.hpp"
#include "GpuReceiver.hpp"
#include <vulkan/vulkan.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

namespace {
using uevr::vkprobe::FrameHeader;
using uevr::vkprobe::VulkanComponent;
using uevr::vkprobe::SimulatorOverlay;
using uevr::vkprobe::GpuControl;
using uevr::vkprobe::GpuReceiver;
using uevr::vkprobe::TransferPlan;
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
    unsigned char* mapped{};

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
        allocate(device, gpu, false);
        REQUIRE(ReadFile(file, mapped, bytes, &count, nullptr) && count == bytes);
        REQUIRE(CloseHandle(file));
        std::printf("desktop replay extent=%ux%u format=%u bytes=%u\n",
                    header.width, header.height, header.format, bytes);
    }

    void allocate(VkDevice device, VkPhysicalDevice gpu, bool live, bool gpu_input=false) {
        const auto bytes = header.bytes();
        REQUIRE(bytes);
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        // Scene upload, disjoint eye readbacks, optional UI upload + readback.
        bi.size = (gpu_input ? 7ull : live ? 5ull : 3ull) * bytes;
        bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        OK(vkCreateBuffer(device, &bi, nullptr, &buffer));
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device, buffer, &req);
        VkPhysicalDeviceMemoryProperties props{};
        vkGetPhysicalDeviceMemoryProperties(gpu, &props);
        const auto wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
            (live ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT : 0);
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
        if (live) std::printf("live staging memory type=%u flags=0x%x\n", mi.memoryTypeIndex,
                              props.memoryTypes[mi.memoryTypeIndex].propertyFlags);
        OK(vkAllocateMemory(device, &mi, nullptr, &memory));
        OK(vkBindBufferMemory(device, buffer, memory, 0));
        void* data{};
        OK(vkMapMemory(device, memory, 0, bi.size, 0, &data));
        mapped = static_cast<unsigned char*>(data);
        std::memset(mapped + bytes, 0x55, bytes);
        std::memset(mapped + 2 * bytes, 0xaa, bytes);
        if (live) std::memset(mapped + 4 * bytes, 0x55, bytes);
    }

    void verify() const {
        const auto bytes = header.bytes();
        const auto* pixels = mapped;
        if (split) {
            REQUIRE(uevr::vkprobe::matches_emulated_eyes(header, {pixels, bytes},
                    {pixels + bytes, bytes / 2}, {pixels + 2 * bytes, bytes / 2}));
        } else {
            REQUIRE(std::memcmp(pixels, pixels + bytes, bytes) == 0);
            REQUIRE(std::memcmp(pixels, pixels + 2 * bytes, bytes) == 0);
        }
        std::puts(split ? "Verified first projection: distinct left and right images match their original desktop halves"
                        : "Verified first projection: both acquired images match the desktop bytes");
    }

    void release(VkDevice device) {
        if (mapped) vkUnmapMemory(device, memory);
        if (buffer) vkDestroyBuffer(device, buffer, nullptr);
        if (memory) vkFreeMemory(device, memory, nullptr);
    }
};

struct Eye {
    XrSwapchain chain{};
    std::vector<XrSwapchainImageVulkan2KHR> images;
    XrCompositionLayerProjectionView projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};

    void init(XrSession session, int64_t format, const XrViewConfigurationView& view, const Replay& replay,
              bool ui = false, bool overlay = false, bool shared = false) {
        XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
        if (overlay && !shared && !replay.buffer)
            info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT;
        info.format = format;
        info.width = (std::min)(view.recommendedImageRectWidth, 512u);
        info.height = (std::min)(view.recommendedImageRectHeight, 512u);
        if (replay.buffer || shared) {
            info.usageFlags |= XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT;
            info.width = ui ? replay.header.width : replay.eye_width();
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

    uint32_t acquire() const {
        XrSwapchainImageAcquireInfo acquire{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
        XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
        wait.timeout = 5000000000ll;
        uint32_t index{};
        OK(xrAcquireSwapchainImage(chain, &acquire, &index));
        OK(xrWaitSwapchainImage(chain, &wait));
        REQUIRE(index < images.size());
        return index;
    }

    uint32_t record(VkCommandBuffer cmd, const XrView& view, const Replay& replay,
                    uint32_t eye, bool verify, const GpuControl* shared = nullptr,
                    const GpuReceiver* input=nullptr) {
        const auto index=acquire();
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
        if (shared) {
            const auto copy=shared->layout.region(eye);
            vkCmdCopyBufferToImage(cmd,shared->link.consumer.buffer,barrier.image,barrier.newLayout,1,&copy);
            barrier.oldLayout=barrier.newLayout;
            barrier.newLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            barrier.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
            barrier.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
            vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 0,0,nullptr,0,nullptr,1,&barrier);
            shared->sample(cmd,barrier.image,eye);
        } else if (replay.buffer) {
            VkBufferImageCopy copy{};
            copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            copy.imageExtent = {replay.eye_width(), replay.header.height, 1};
            if (eye == 2) {
                copy.imageExtent.width = replay.header.width;
                copy.bufferOffset = input ? 0 : 3ull * replay.header.bytes();
            } else if (replay.split) {
                copy.bufferRowLength = replay.header.width;
                copy.bufferOffset = eye * replay.eye_width() * 4ull;
            }
            const auto source=input ? (eye==2 ? input->ui : input->link.buffer) : replay.buffer;
            vkCmdCopyBufferToImage(cmd, source, barrier.image, barrier.newLayout, 1, &copy);
            if (verify) {
                barrier.oldLayout = barrier.newLayout;
                barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                     0, 0, nullptr, 0, nullptr, 1, &barrier);
                copy.bufferOffset = (eye == 2 ? 4 : eye + 1) * replay.header.bytes();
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
        return index;
    }
};

constexpr auto stereo = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
constexpr auto opaque = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;

uevr::vkprobe::TrackingSample from_views(const XrView (&view)[2], XrTime predicted) noexcept {
    uevr::vkprobe::TrackingSample sample{};
    sample.predicted = predicted;
    for (unsigned i = 0; i < 2; ++i) {
        const auto& p = view[i].pose.position;
        const auto& q = view[i].pose.orientation;
        const auto& f = view[i].fov;
        sample.eyes[i] = {p.x,p.y,p.z,q.x,q.y,q.z,q.w,f.angleLeft,f.angleRight,f.angleUp,f.angleDown};
    }
    return sample;
}

void report_optics(const uevr::vkprobe::TrackingSample& sample,unsigned width,unsigned height) {
    for (unsigned i=0;i<2;++i) {
        const auto& e=sample.eyes[i];
        const double left=std::tan(e.left), right=std::tan(e.right);
        const double up=std::tan(e.up), down=std::tan(e.down);
        std::printf("optics eye=%u extent=%ux%u forward_px=(%.2f,%.2f) fov_rad=(%.4f,%.4f,%.4f,%.4f)\n",
            i,width,height,width*(-left)/(right-left),height*up/(up-down),e.left,e.right,e.up,e.down);
    }
}

bool retire_camera(uevr::vkprobe::LiveFrame& f) noexcept {
    f.close();
    const auto retire_by=GetTickCount64()+2000;
    while (InterlockedCompareExchange(&f.tracking,0,0)==1 && GetTickCount64()<retire_by) Sleep(5);
    return InterlockedCompareExchange(&f.tracking,0,0)==2;
}

// Closed-loop camera test: no fabricated image, no desktop capture. A
// successful report requires complete game-thread acknowledgements.
bool camera_control(XrInstance xr, XrSession session, VulkanComponent& client,const char* expected) {
    auto& f = *client.channel.frame;
    XrReferenceSpaceCreateInfo ci{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    ci.poseInReferenceSpace.orientation.w = 1;
    ci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    XrSpace space{};
    OK(xrCreateReferenceSpace(session, &ci, &space));
    bool running{}, exit{}, ended{};
    unsigned planes{}, saved{};
    uint64_t serial{}, source{};
    unsigned centered{}, moved{}, returned{};
    const auto deadline = GetTickCount64()+15000;
    while (!ended && GetTickCount64() < deadline+3000) {
        XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
        auto result = xrPollEvent(xr,&event);
        if (result!=XR_EVENT_UNAVAILABLE) {
            OK(result);
            if (event.type!=XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) continue;
            const auto state = reinterpret_cast<const XrEventDataSessionStateChanged*>(&event)->state;
            if (state==XR_SESSION_STATE_READY && !running) {
                XrSessionBeginInfo info{XR_TYPE_SESSION_BEGIN_INFO};
                info.primaryViewConfigurationType=stereo;
                OK(xrBeginSession(session,&info));
                running=true;
            } else if (state==XR_SESSION_STATE_STOPPING && running) {
                OK(xrEndSession(session));
                ended=true;
            } else if (state==XR_SESSION_STATE_LOSS_PENDING || state==XR_SESSION_STATE_EXITING) break;
            continue;
        }
        if (!running || exit) { Sleep(5); continue; }
        if (f.stopped() || GetTickCount64()>=deadline || returned>=10) {
            OK(xrRequestExitSession(session));
            exit=true;
            continue;
        }
        XrFrameWaitInfo wait{XR_TYPE_FRAME_WAIT_INFO};
        XrFrameState state{XR_TYPE_FRAME_STATE};
        OK(xrWaitFrame(session,&wait,&state));
        XrFrameBeginInfo begin{XR_TYPE_FRAME_BEGIN_INFO};
        OK(xrBeginFrame(session,&begin));
        XrViewLocateInfo locate{XR_TYPE_VIEW_LOCATE_INFO};
        locate.viewConfigurationType=stereo;
        locate.displayTime=state.predictedDisplayTime;
        locate.space=space;
        XrViewState views{XR_TYPE_VIEW_STATE};
        XrView view[2]{{XR_TYPE_VIEW},{XR_TYPE_VIEW}};
        uint32_t count{};
        OK(xrLocateViews(session,&locate,&views,2,&count,view));
        constexpr auto valid=XR_VIEW_STATE_ORIENTATION_VALID_BIT|XR_VIEW_STATE_POSITION_VALID_BIT;
        if (count==2 && (views.viewStateFlags & valid)==valid) {
            auto s = from_views(view,state.predictedDisplayTime);
            client.send(s);
        }
        XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};
        end.environmentBlendMode=opaque;
        end.displayTime=state.predictedDisplayTime;
        OK(xrEndFrame(session,&end));
        if (f.camera_test==2 && f.take(uevr::vkprobe::LiveFrame::ready,uevr::vkprobe::LiveFrame::reading)) {
            REQUIRE(f.header.width==client.header.width && f.header.height==client.header.height &&
                    f.header.format==client.header.format && f.header.bytes()==client.header.bytes() &&
                    f.generation==client.generation && f.source && f.serial>serial &&
                    (!source || f.source==source) && !std::memcmp(f.uuid,expected,sizeof(f.uuid)));
            serial=f.serial;
            source=f.source;
            // Independently validate the exact historical sample. Reading
            // the camera acknowledgment must not consume this pose twice.
            auto history=client.poses;
            history.last={};
            if (history.accept(f.rendered,GetTickCount64())) {
                if (!planes) report_optics(f.rendered.sample,f.header.width/2,f.header.height);
                ++planes;
                const auto& sample=f.rendered.sample;
                const bool moving=std::abs(sample.eyes[0].qy)>.07f;
                const auto phase=moving ? 1u : moved ? 2u : 0u;
                if (!(saved&(1u<<phase))) {
                    const char* file=phase==0 ? "center.vkpair" : phase==1 ? "motion.vkpair" : "return.vkpair";
                    FILE* stream{};
                    REQUIRE(!fopen_s(&stream,file,"wbx") && stream);
                    REQUIRE(std::fwrite(&client.header,sizeof(client.header),1,stream)==1 &&
                            std::fwrite(f.pixels,client.header.bytes(),2,stream)==2 && !std::fclose(stream));
                    std::printf("planes present=%llu game=%llu request=%llu file=%s\n",
                                f.serial,f.rendered.frame,sample.sequence,file);
                    saved|=1u<<phase;
                }
            }
            InterlockedExchange(&f.state,uevr::vkprobe::LiveFrame::available);
        }
        uevr::vkprobe::TrackedPair pair{};
        if (f.camera_pair(pair,false) && client.poses.accept(pair, GetTickCount64())) {
            const auto& left=pair.sample.eyes[0];
            const auto dx=(left.x+pair.sample.eyes[1].x)*.5f-pair.sample.origin[0];
            const bool home=std::abs(dx)<.01f && std::abs(left.qy)<.01f;
            if (home && !moved) ++centered;
            if (centered && std::abs(dx)>.05f && std::abs(left.qy)>.07f) ++moved;
            if (moved && home) ++returned;
            std::printf("ack frame=%llu request=%llu dx=%.4f qy=%.4f yaw=%.3f left=(%.2f,%.2f,%.2f) right=(%.2f,%.2f,%.2f)\n",
                pair.frame,pair.sample.sequence,dx,left.qy,pair.yaw,
                pair.game_origin[0][0],pair.game_origin[0][1],pair.game_origin[0][2],
                pair.game_origin[1][0],pair.game_origin[1][1],pair.game_origin[1][2]);
        }
    }
    const bool retired=retire_camera(f);
    OK(xrDestroySpace(space));
    if (f.camera_test==2) std::printf("App surfaces matched=%u saved_mask=%u\n",planes,saved);
    std::printf("camera only centered=%u moved=%u returned=%u projections=0 restored=%d\n",centered,moved,returned,retired);
    return ended && centered && moved && returned>=10 && retired;
}

void run(XrInstance xr, XrSystemId system, XrSession session, VkInstance instance, VkPhysicalDevice gpu,
         VkDevice device, VkQueue queue, uint32_t family, VkFormat format, const Replay& replay,
         VulkanComponent* live, bool test_overlay, bool sampled, GpuControl* shared,GpuReceiver* input) {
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
    Eye eyes[3];
    for (int j = 0; j < 2; ++j) {
        eyes[j].init(session, format, config[j], replay,false,false,shared!=nullptr);
    }
    XrReferenceSpaceCreateInfo space_info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    space_info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    space_info.poseInReferenceSpace.orientation.w = 1;
    XrSpace space{};
    OK(xrCreateReferenceSpace(session, &space_info, &space));
    XrCompositionLayerQuad ui{XR_TYPE_COMPOSITION_LAYER_QUAD};
    SimulatorOverlay overlay;
    const bool have_ui = live || test_overlay || shared;
    if (have_ui) {
        XrSystemProperties properties{XR_TYPE_SYSTEM_PROPERTIES};
        OK(xrGetSystemProperties(xr, system, &properties));
        REQUIRE(properties.graphicsProperties.maxLayerCount >= 2);
        const auto ui_format=(test_overlay || shared || (live && live->rgba_preview)) ? SimulatorOverlay::format : format;
        REQUIRE(std::find(formats.begin(),formats.end(),ui_format)!=formats.end());
        eyes[2].init(session, ui_format, config[0], replay, true, test_overlay,shared!=nullptr);
        const auto size=eyes[2].projection.subImage.imageRect.extent;
        if (test_overlay) REQUIRE(overlay.init(instance,gpu,device,queue,family,
            {uint32_t(size.width),uint32_t(size.height)},eyes[2].images,shared || live));
        space_info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
        OK(xrCreateReferenceSpace(session, &space_info, &ui.space));
        ui.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
        ui.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
        ui.subImage = eyes[2].projection.subImage;
        ui.pose.orientation.w = 1;
        ui.pose.position.z = -1.5f;
        ui.size = {1.6f, 1.6f * size.height / size.width};
    }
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
    unsigned submitted_copies{};
    const bool tracking = live && live->tracking;
    uint64_t awaiting_since{};
    unsigned missed{};
    unsigned refreshed{};
    unsigned moved{}, returned{};
    const auto deadline = GetTickCount64() + (live ? 75000 : 20000);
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
        const auto started = live ? GetTickCount64() : 0;
        if (live && !tracking && !live->acquire(replay.mapped, 3000)) {
            OK(xrRequestExitSession(session));
            requested = true;
            continue;
        }
        const auto received = live ? GetTickCount64() : 0;
        XrFrameWaitInfo wait{XR_TYPE_FRAME_WAIT_INFO};
        XrFrameState state{XR_TYPE_FRAME_STATE};
        OK(xrWaitFrame(session, &wait, &state));
        XrFrameBeginInfo begin{XR_TYPE_FRAME_BEGIN_INFO};
        OK(xrBeginFrame(session, &begin));
        const auto began = live ? GetTickCount64() : 0;
        using Clock=std::chrono::steady_clock;
        const auto begin_work=live ? Clock::now() : Clock::time_point{};
        auto matched_at=begin_work, submitted_at=begin_work, retired_at=begin_work;
        XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};
        end.environmentBlendMode = opaque;
        end.displayTime = state.predictedDisplayTime;
        XrCompositionLayerProjection layer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        const XrCompositionLayerBaseHeader* layers[]{
            reinterpret_cast<const XrCompositionLayerBaseHeader*>(&layer),
            reinterpret_cast<const XrCompositionLayerBaseHeader*>(&ui)};
        XrCompositionLayerProjectionView projections[2]{};
        bool retire_after_end{};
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
                if (tracking) {
                    auto sample = from_views(view,state.predictedDisplayTime);
                    // Let Unreal consume the prediction before waiting for the
                    // first rendered pair. Never label lagged images with it.
                    if (!awaiting_since) awaiting_since = GetTickCount64();
                    bool matched = false;
                    const auto period = state.predictedDisplayPeriod;
                    const uint64_t slice_ms = period > 0 ? std::clamp<int64_t>(period/1000000,8,150) : 150;
                    // At startup the first tracked work still has to drain
                    // earlier untracked game commands. This is a bootstrap
                    // deadline only; every received pose still expires at 150 ms.
                    const auto budget = uevr::vkprobe::pair_wait_ms(frames == 0);
                    bool issued = live->send(sample);
                    unsigned expired_previews{};
                    while (issued && !live->channel.frame->stopped()) {
                        const auto elapsed = GetTickCount64() - began;
                        if (elapsed >= budget) break;
                        if (live->acquire(replay.mapped, (std::min)(slice_ms, uint64_t(budget - elapsed)))) {
                            // The CPU reference matte can cross the freshness
                            // boundary. Discard it and use the remaining budget
                            // for a new prediction; never relabel the old pair.
                            if (!live->factory_preview || (!live->channel.frame->stopped() &&
                                uevr::vkprobe::fresh_pose(live->poses.last.sample.tick,GetTickCount64()))) {
                                matched = true;
                                break;
                            }
                            // A shared GPU offer cannot be discarded and recycled
                            // like a CPU snapshot without returning ownership.
                            if (live->gpu_mode) { live->channel.frame->close(); break; }
                            ++expired_previews;
                        }
                        // Don't strand a slow GPU behind a single old request.
                        // Locate a new pair for the game; the compositor still
                        // gets exactly the pair acknowledged for this image.
                        const auto next = uevr::vkprobe::refresh_prediction(state.predictedDisplayTime, period,
                            GetTickCount64() - began, frames == 0);
                        if (next <= locate.displayTime || live->channel.frame->stopped()) continue;
                        locate.displayTime = next;
                        OK(xrLocateViews(session, &locate, &views, 2, &count, view));
                        if (count != 2 || (views.viewStateFlags & valid) != valid) break;
                        sample = from_views(view, next);
                        issued = live->send(sample);
                        refreshed += issued;
                    }
                    if (!matched) {
                        // Never wait two seconds on one prediction that expires
                        // after 150 ms. End empty and locate fresh views instead.
                        OK(xrEndFrame(session, &end));
                        if (live->factory_preview && missed<4)
                            std::printf("No fresh pair after=%u elapsed_ms=%llu issued=%u expired_preview=%u last=%llu\n",
                                frames,GetTickCount64()-began,unsigned(issued),expired_previews,live->last);
                        ++missed;
                        if (live->channel.frame->stopped() || GetTickCount64()-awaiting_since >= 2000) {
                            // Signal the game before any XR teardown or test
                            // assertion. It must not keep copying for a dead peer.
                            live->channel.frame->close();
                            std::fprintf(stderr, "No verified pose/image pair for request %llu (valid=%u)\n",
                                sample.sequence, unsigned(sample.valid()));
                            OK(xrRequestExitSession(session));
                            requested = true;
                        }
                        continue;
                    }
                    awaiting_since = 0;
                    const auto& pair = live->poses.last;
                    if (!frames && live->factory_preview)
                        report_optics(pair.sample,replay.eye_width(),replay.header.height);
                    for (unsigned i = 0; i < 2; ++i) {
                        const auto& e = pair.sample.eyes[i];
                        view[i].pose = {{e.qx,e.qy,e.qz,e.qw}, {e.x,e.y,e.z}};
                        view[i].fov = {e.left,e.right,e.up,e.down};
                    }
                    const auto& l = pair.sample.eyes[0];
                    const auto dx = .5f * (l.x + pair.sample.eyes[1].x) - pair.sample.origin[0];
                    if (std::abs(dx) > .05f && std::abs(l.qy) > .07f) ++moved;
                    if (moved && std::abs(dx) < .01f && std::abs(l.qy) < .01f) ++returned;
                    if (!(frames % 10)) {
                        std::printf("tracked game=%llu pose=%llu age_ms=%llu dx=%.4f qy=%.4f yaw=%.3f "
                            "left=(%.2f %.2f %.2f) right=(%.2f %.2f %.2f)\n", pair.frame, pair.sample.sequence,
                            GetTickCount64()-pair.sample.tick, dx, l.qy, pair.yaw,
                            pair.game_origin[0][0], pair.game_origin[0][1], pair.game_origin[0][2],
                            pair.game_origin[1][0], pair.game_origin[1][1], pair.game_origin[1][2]);
                    }
                }
                if (live) matched_at=Clock::now();
                OK(vkResetCommandPool(device, pool, 0));
                VkCommandBufferBeginInfo start{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
                OK(vkBeginCommandBuffer(cmd, &start));
                const bool readback = live ? VulkanComponent::readback_required(sampled, frames, test_frames) : !frames;
                if (shared) {
                    REQUIRE(shared->submit(frames));
                    shared->link.barrier(cmd,false,true);
                }
                if (input) input->prepare(cmd,replay.buffer,replay.header.width,readback);
                for (uint32_t i = 0; i < 2; ++i) eyes[i].record(cmd, view[i], replay, i, readback,shared,input);
                if (have_ui) {
                    const auto index=(live || shared) ? eyes[2].record(cmd,view[0],replay,2,readback,shared,input)
                                                      : eyes[2].acquire();
                    if (test_overlay) REQUIRE(overlay.draw(cmd,eyes[2].images[index].image,index,frames));
                }
                if (shared) shared->finish(cmd);
                if (input) input->link.ownership(cmd,false,false);
                OK(vkEndCommandBuffer(cmd));
                VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
                submit.commandBufferCount = 1;
                submit.pCommandBuffers = &cmd;
                if (shared) shared->link.synchronize(submit,false);
                if (input) REQUIRE(input->link.send(false,queue,cmd,fence,live->transfer_serial));
                else OK(vkQueueSubmit(queue, 1, &submit, fence));
                if (live) submitted_at=Clock::now();
                // The bound graphics queue is also the sole submission queue.
                // All commands (including the layout restores) are submitted
                // before release. Only CPU readback needs a fence here.
                retire_after_end = live && !input && !test_overlay && !readback;
                if (!retire_after_end) {
                    OK(vkWaitForFences(device, 1, &fence, VK_TRUE, 5000000000ull));
                    if (live) retired_at=Clock::now();
                    if (input) {
                        // The GPU has released both source planes. It no longer
                        // needs the offer; verification uses local copies only.
                        if (frames+1==test_frames) live->channel.frame->close();
                        else REQUIRE(live->channel.frame->take(uevr::vkprobe::LiveFrame::reading,
                                                               uevr::vkprobe::LiveFrame::available));
                        ++input->verified;
                        if (readback) {
                            const auto* planes=replay.mapped+5ull*replay.header.bytes();
                            if (input->neutral) live->prepare<true,true>(replay.mapped,planes,replay.header.bytes());
                            else live->prepare<true>(replay.mapped,planes,replay.header.bytes());
                            REQUIRE(live->inspect_alpha(planes,input->translucent ?
                                    replay.mapped+3ull*replay.header.bytes() : nullptr));
                        }
                    }
                    if (test_overlay) {
                        const auto pixel=[&](unsigned x) -> uint32_t {
                            if (!live) return shared ? GpuControl::value(frames,2) : 0;
                            uint32_t value{};
                            const auto offset=3ull*replay.header.bytes()+4ull*(16*replay.header.width+x);
                            std::memcpy(&value,replay.mapped+offset,sizeof(value));
                            return value;
                        };
                        REQUIRE(overlay.verify(pixel(16),pixel(overlay.previous_x)));
                    }
                    if (shared) REQUIRE(shared->verify(frames));
                    if (live && readback) REQUIRE(live->verify(replay.mapped));
                    else if (!frames && replay.buffer) replay.verify();
                    OK(vkResetFences(device, 1, &fence));
                }
                if (live) ++submitted_copies;
                for (int j = 0; j < (have_ui ? 3 : 2); ++j) {
                    XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
                    OK(xrReleaseSwapchainImage(eyes[j].chain, &release));
                    if (j < 2) projections[j] = eyes[j].projection;
                }
                layer.space = space;
                layer.viewCount = 2;
                layer.views = projections;
                end.layerCount = have_ui ? 2 : 1;
                end.layers = layers;
            }
        }
        const auto copied = live ? GetTickCount64() : 0;
        OK(xrEndFrame(session, &end));
        if (live && live->factory_preview && end.layerCount==2) {
            const auto& pair=live->poses.last;
            const auto& s=pair.sample;
            const auto dx=(s.eyes[0].x+s.eyes[1].x)*.5f-s.origin[0];
            std::printf("ack frame=%llu request=%llu dx=%.4f qy=%.4f present=%llu\n",
                        pair.frame,s.sequence,dx,s.eyes[0].qy,live->last);
        }
        if (retire_after_end) {
            // No CPU overwrite, command pool reset or teardown before retirement.
            OK(vkWaitForFences(device, 1, &fence, VK_TRUE, 5000000000ull));
            retired_at=Clock::now();
            OK(vkResetFences(device, 1, &fence));
        }
        if (live && end.layerCount && (input ? VulkanComponent::readback_required(true,frames,test_frames)
                                             : live->dark || !(frames % 15))) {
            const auto ms=[](auto x) { return std::chrono::duration<double,std::milli>(x).count(); };
            std::printf("live frame=%u serial=%llu tick=%llu age_ms=%llu dark_before_slate=%u ui_pixels=%u "
                        "receive_ms=%llu wait_ms=%llu pair_ms=%.3f record_submit_ms=%.3f retire_ms=%.3f end_ms=%llu\n",
                        frames + 1, live->last, live->timestamp, GetTickCount64() - live->timestamp,
                        unsigned(live->dark), live->covered_pixels, received - started, began - received,
                        ms(matched_at-begin_work),ms(submitted_at-matched_at),ms(retired_at-submitted_at),
                        GetTickCount64() - copied);
        }
        if (end.layerCount && ++frames == test_frames) {
            OK(xrRequestExitSession(session));
            requested = true;
        }
    }
    REQUIRE(ended && requested);
    std::printf("submitted %u %s frames\n", frames, tracking ? "live tracked" :
        live ? "live emulated" : replay.buffer ? "desktop replay" : "synthetic stereo");
    if (tracking) std::printf("tracking moved=%u returned=%u\n", moved, returned);
    if (tracking) std::printf("tracking empty=%u rejected=%u refreshed=%u\n", missed, live->rejected, refreshed);
    if (live) std::printf("live verified=%u distinct=%u with_ui=%u last_serial=%llu\n",
                          live->verified, live->distinct, live->overlays, live->last);
    if (live) std::printf("transfer mode=%s copies=%u readbacks=%u readback_bytes=%llu\n",
        sampled ? "sampled" : "full", submitted_copies, live->verified, 2ull * live->verified * replay.header.bytes());
    vkDestroyFence(device, fence, nullptr);
    vkDestroyCommandPool(device, pool, nullptr);
    if (test_overlay) {
        REQUIRE(overlay.clicked && frames == test_frames &&
            std::any_of(overlay.images.begin(),overlay.images.end(),[](const auto& a){ return a.draws > 1; }));
        overlay.shutdown(device);
        std::printf("ImGui verified alpha/clear/input=%u\n",frames);
    }
    OK(xrDestroySpace(space));
    if (ui.space) OK(xrDestroySpace(ui.space));
    for (auto& eye : eyes) {
        if (eye.chain) OK(xrDestroySwapchain(eye.chain));
    }
    REQUIRE(frames == test_frames);
}
} // namespace

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    const auto* manifest = std::getenv("XR_RUNTIME_JSON");
    // check() terminates on hard validation failures via std::exit.
    // Static storage also closes the channel on that exit path.
    static VulkanComponent component;
    const bool factory = argc==5 && !std::strcmp(argv[4],"factory-live");
    const bool ui_sampled = factory || (argc == 2 && !std::strcmp(argv[1], "--live-ui-sampled"));
    const bool live_ui = ui_sampled || (argc == 2 && !std::strcmp(argv[1], "--live-ui"));
    const bool sampled = ui_sampled || (argc == 2 && !std::strcmp(argv[1], "--live-sampled"));
    const bool live = live_ui || sampled || (argc == 2 && !std::strcmp(argv[1], "--live"));
    const bool camera = argc == 5 && !std::strcmp(argv[4],"camera");
    const bool combined = argc == 5 && !std::strcmp(argv[4],"gpu-overlay");
    const bool overlay = live_ui || combined || (argc == 5 && !std::strcmp(argv[4],"overlay"));
    const bool shared = combined || (argc == 5 && !std::strcmp(argv[4],"gpu-transfer"));
    const bool split = argc == 5 && std::strcmp(argv[4], "split-emulated") == 0;
    REQUIRE(manifest && (camera || overlay || shared || live || argc == 3 || argc == 4 || split || (argc == 5 && std::strcmp(argv[4], "replay") == 0)));
    if (camera || factory) {
        REQUIRE(component.channel.open());
        auto& f=*component.channel.frame;
        const auto* target = std::getenv("UEVR_VULKAN_CAMERA_PID");
        REQUIRE(target && *target && std::strlen(target)<=10 && !target[std::strspn(target,"0123456789")]);
        const auto pid = std::strtoull(target,nullptr,10);
        REQUIRE(pid && pid<=MAXDWORD);
        f.camera_pid=DWORD(pid);
        const char* planes=std::getenv("UEVR_VULKAN_FACTORY_PLANES");
        const LONG mode=planes && !std::strcmp(planes,"1") ? 2 : 1;
        REQUIRE(!factory || (mode==2 && !std::strcmp(argv[2],"64") && !std::strcmp(argv[3],"1.3")));
        REQUIRE(factory || !uevr::vkprobe::LiveGpu::requested());
        f.factory_gpu=unsigned(factory && uevr::vkprobe::LiveGpu::requested());
        REQUIRE(!f.owner && !f.tracking && !f.stopped() && !InterlockedCompareExchange(&f.camera_test,mode,0));
        std::puts("Camera mailbox ready; waiting for UEVRBackend.");
        const auto end = GetTickCount64()+240000;
        while (!f.tracking && !f.stopped() && GetTickCount64()<end) Sleep(25);
        REQUIRE(InterlockedCompareExchange(&f.tracking,0,0)==1 && DWORD(f.owner)==pid && !f.stopped());
        std::printf("UEVRBackend camera owner=%lu\n",DWORD(f.owner));
    }
    if (factory || (camera && component.channel.frame->camera_test==2)) {
        REQUIRE(component.bind_factory(argv[1],factory && uevr::vkprobe::LiveGpu::requested()));
        std::printf("Factory surface generation=%llu extent=%ux%u\n",
            component.generation,component.header.width,component.header.height);
    } else if (live) {
        wchar_t track[2]{};
        component.rgba_preview=live_ui;
        component.gpu_mode=uevr::vkprobe::LiveGpu::requested();
        component.tracking = GetEnvironmentVariableW(L"UEVR_VULKAN_TRACK", track, 2) == 1 && track[0] == L'1';
        REQUIRE(!component.gpu_mode || (component.tracking && ui_sampled));
        REQUIRE(component.channel.open() && component.acquire(nullptr, 75000));
    }
    const char* api = live ? (component.api == VK_API_VERSION_1_1 ? "1.1" : "1.3") : argc >= 4 ? argv[3] : "1.2";
    REQUIRE(std::strlen(api) == 3 && api[0] == '1' && api[1] == '.' && api[2] >= '1' && api[2] <= '4');
    const uint32_t minor = uint32_t(api[2] - '0');
    const auto* filename = std::strrchr(manifest, '\\');
    REQUIRE(filename && _stricmp(filename + 1, "openxr_simulator.json") == 0);
    const auto* expected = live ? component.uuid : argv[1];
    REQUIRE(std::strlen(expected) == VK_UUID_SIZE * 2 && std::strspn(expected, "0123456789abcdef") == VK_UUID_SIZE * 2);
    REQUIRE(live || (std::strlen(argv[2]) == 2 && std::strspn(argv[2], "0123456789") == 2));
    const auto format = static_cast<VkFormat>(live ? component.header.format : std::atoi(argv[2]));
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
    REQUIRE(id.deviceLUIDValid && std::strcmp(uuid, expected) == 0);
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
    if (component.gpu_mode) REQUIRE(families[family].queueFlags & VK_QUEUE_COMPUTE_BIT);
    float priority = 1.0f;
    VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    q.queueFamilyIndex = family;
    q.queueCount = 1;
    q.pQueuePriorities = &priority;
    // Simulator 1.7 imports a D3D12 fence as a timeline semaphore on this device.
    const char* timeline_extension = VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME;
    const bool needs_extension = app.apiVersion < VK_API_VERSION_1_2;
    const char* extensions_needed[]{VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME,
                                   VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME,timeline_extension};
    const bool external=shared || component.gpu_mode;
    const unsigned extension_count=(external ? 2u : 0u) + unsigned(needs_extension);
    const auto extension_names=extensions_needed+(external ? 0 : 2);
    if (shared) {
        REQUIRE(format==VK_FORMAT_A2B10G10R10_UNORM_PACK32);
        REQUIRE(TransferPlan::supported(bp.externalMemoryProperties,sp));
    }
    if (extension_count) {
        uint32_t ext_count{};
        OK(vkEnumerateDeviceExtensionProperties(gpu, nullptr, &ext_count, nullptr));
        std::vector<VkExtensionProperties> extensions(ext_count);
        OK(vkEnumerateDeviceExtensionProperties(gpu, nullptr, &ext_count, extensions.data()));
        for (unsigned i=0;i<extension_count;++i)
            REQUIRE(std::any_of(extensions.begin(), extensions.end(), [&](const auto& ext) {
                return std::strcmp(ext.extensionName,extension_names[i])==0;
            }));
    }
    VkPhysicalDeviceTimelineSemaphoreFeatures timeline{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &timeline};
    vkGetPhysicalDeviceFeatures2(gpu, &features);
    REQUIRE(timeline.timelineSemaphore);
    VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &timeline};
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &q;
    device_info.enabledExtensionCount=extension_count;
    device_info.ppEnabledExtensionNames=extension_count ? extension_names : nullptr;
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
    replay.split = live || split || shared;
    GpuControl control;
    auto input_shape=GpuControl::Shape::packed;
    const char* source_name="packed";
    if (shared) {
        if (const auto* source=std::getenv("UEVR_VULKAN_TEST_SOURCE")) {
            if (!std::strcmp(source,"separate")) input_shape=GpuControl::Shape::separate;
            else if (!std::strcmp(source,"sequential")) input_shape=GpuControl::Shape::sequential;
            else REQUIRE(!std::strcmp(source,"packed"));
            source_name=source;
        }
    }
    GpuReceiver input;
    if (shared) {
        replay.header=GpuControl::layout.scene;
        REQUIRE(control.init(gpu,device,device_info,family,input_shape));
    }
    if (live) {
        replay.header = component.header;
        replay.allocate(device,gpu,true,component.gpu_mode);
        if (component.gpu_mode) {
            wchar_t option[2]{};
            input.neutral=factory;
            input.translucent=!factory && GetEnvironmentVariableW(L"UEVR_VULKAN_ALPHA",option,2)==1 && option[0]==L'1';
            REQUIRE(input.init(component.offer,gpu,device,instance,app.apiVersion,id.driverUUID,family,replay.header));
            InterlockedExchange(&component.channel.frame->gpu_ready,1);
        }
    }
    bool verified=true;
    if (camera) verified=camera_control(xr,session,component,expected);
    else {
        if (argc == 5 && !overlay && !shared) replay.load(device, gpu, format);
        const char* debug=std::getenv("UEVR_VULKAN_FACTORY_IMGUI");
        const bool draw_test=factory ? (debug && !std::strcmp(debug,"1")) : overlay;
        run(xr, system, session, instance, gpu, device, queue, family, format, replay,
            live ? &component : nullptr,draw_test,sampled,shared ? &control : nullptr,
            component.gpu_mode ? &input : nullptr);
        if (factory) {
            const bool restored=retire_camera(*component.channel.frame);
            std::printf("Factory simulator matte=%llu opaque=%llu restored=%u\n",
                component.fitted,component.matte_pixels-component.fitted,unsigned(restored));
            verified=restored && component.fitted && component.verified==7 &&
                component.distinct==component.verified && component.overlays==component.verified;
        }
    }
    if (component.gpu_mode) {
        component.channel.frame->close();
        std::printf("Sampled A2 changed_rgb=%llu changed_alpha=%llu transparent_base=%llu partial_output=%llu\n",
                    component.changed,component.alpha_changed,component.transparent_base,component.partial_alpha);
        if (input.translucent)
            std::printf("Translucent preview verified=%llu fallback=%llu\n",component.reconstructed,
                        component.partial_alpha-component.reconstructed);
        std::printf("Live GPU frames=%u cpu_pixel_mailbox_bytes=0 input_verification_bytes=%llu\n",
                    input.verified,input.validation_bytes);
        input.release();
    }
    if (shared) {
        REQUIRE(control.shutdown());
        std::printf("Synthetic eye source=%s verified=%u\n",source_name,control.verified);
        std::printf("GPU handoff verified=%u planes=3 readback_bytes=%u\n",control.verified,
                    control.verified*GpuControl::sample_bytes);
    }
    replay.release(device);
    OK(xrDestroySession(session));
    vkDestroyDevice(device, nullptr);
    vkDestroyInstance(instance, nullptr);
    OK(xrDestroyInstance(xr));
    std::puts("Simulator teardown complete");
    return verified ? 0 : 1;
}
