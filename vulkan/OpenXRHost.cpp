// The OpenXR endpoint owns its Vulkan device and ImGui context. It never
// drives a game's queue or submits an unacknowledged camera prediction.
#include "VulkanComponent.hpp"
#include "GpuReceiver.hpp"
#include "VulkanXrDevice.hpp"
#include "VulkanOverlay.hpp"
#include "HeadsetPolicy.hpp"
#include "SessionTiming.hpp"
#include <chrono>
#include <memory>

using namespace uevr::vkprobe;
namespace {
#define XR_OK(f) VulkanXrDevice::check(int(f),#f)
#define NEED(t) do { if (!(t)) throw std::runtime_error(#t); } while(false)
constexpr auto stereo=XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
constexpr auto opaque=XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
constexpr auto valid=XR_VIEW_STATE_ORIENTATION_VALID_BIT | XR_VIEW_STATE_POSITION_VALID_BIT;

struct Surface {
    XrSwapchain chain{};
    std::vector<XrSwapchainImageVulkan2KHR> images;
    XrSwapchainSubImage sub{};
    uint32_t index{};
    bool waited{};

    void init(XrSession session,VkFormat format,uint32_t width,uint32_t height) {
        XrSwapchainCreateInfo ci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        ci.usageFlags=XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
        ci.width=width;
        ci.height=height;
        ci.arraySize=ci.sampleCount=ci.mipCount=ci.faceCount=1;
        ci.format=format;
        XR_OK(xrCreateSwapchain(session,&ci,&chain));
        uint32_t n{};
        XR_OK(xrEnumerateSwapchainImages(chain,0,&n,nullptr));
        NEED(n>0 && n<=64);
        images.resize(n,{XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR});
        XR_OK(xrEnumerateSwapchainImages(chain,n,&n,reinterpret_cast<XrSwapchainImageBaseHeader*>(images.data())));
        NEED(n==images.size());
        for (auto& image:images) NEED(image.image);
        sub.swapchain=chain;
        sub.imageRect.extent={int32_t(width),int32_t(height)};
    }
    void acquire() {
        NEED(!waited);
        XrSwapchainImageAcquireInfo info{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
        XR_OK(xrAcquireSwapchainImage(chain,&info,&index));
        XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
        wait.timeout=100000000;
        XrResult result=XR_TIMEOUT_EXPIRED;
        for (unsigned n=0;n<10 && result==XR_TIMEOUT_EXPIRED;++n)
            result=xrWaitSwapchainImage(chain,&wait);
        // A timed-out image is never written to or released as if waited.
        XR_OK(result);
        waited=true;
        NEED(index<images.size());
    }
    void release() {
        NEED(waited);
        XrSwapchainImageReleaseInfo info{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        XR_OK(xrReleaseSwapchainImage(chain,&info));
        waited=false;
    }
    VkImageMemoryBarrier barrier(bool restore) const noexcept {
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.image=images[index].image;
        b.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        b.oldLayout=restore ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout=restore ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.srcAccessMask=restore ? VK_ACCESS_TRANSFER_WRITE_BIT : 0;
        b.dstAccessMask=restore ? VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
                                : VK_ACCESS_TRANSFER_WRITE_BIT;
        return b;
    }
};

// Read only explicit controls while the owning game window is in front.
// Nothing is injected into the game's input stream or persisted to a profile.
struct Panel {
    VulkanOverlay overlay;
    enum class Hud { neutral, opaque, tinted };
    Hud hud{Hud::neutral};
    LONG split_version{};
    bool open{},center{},exit{};
    bool held[9]{};
    float distance{1.5f}, width{1.6f};
    uint64_t last{};
    unsigned draws{};
    void input(DWORD pid) noexcept {
        DWORD active{};
        GetWindowThreadProcessId(GetForegroundWindow(),&active);
        const auto pressed=[&](unsigned n,int key) {
            const bool down=active==pid && (GetAsyncKeyState(key)&0x8000);
            const bool was=held[n];
            held[n]=down;
            return down && !was;
        };
        if (pressed(0,VK_INSERT)) open=!open;
        if (!open) return;
        if (pressed(1,VK_F5)) center=true;
        if (pressed(2,VK_F6))
            hud=hud==Hud::neutral ? Hud::opaque : hud==Hud::opaque ? Hud::tinted : Hud::neutral;
        if (pressed(3,VK_F7)) width=std::max(.6f,width-.1f);
        if (pressed(4,VK_F8)) width=std::min(3.0f,width+.1f);
        if (pressed(5,VK_F9)) distance=std::max(.6f,distance-.1f);
        if (pressed(6,VK_F10)) distance=std::min(4.0f,distance+.1f);
        if (pressed(7,VK_END)) exit=true;
    }
    void record(VkCommandBuffer cmd,unsigned index,const TrackedPair& pair) {
        if (!open) return;
        NEED(overlay.begin(cmd,index));
        auto& io=ImGui::GetIO();
        const auto now=FrameClock::now();
        io.DeltaTime=last && now>=last ? std::clamp(float(now-last)*.000001f,.001f,.2f) : 1.f/60;
        last=now;
        ImGui_ImplVulkan_NewFrame();
        ImGui::NewFrame();
        const float scale=std::clamp(float(overlay.size.height)/540.f,1.f,2.f);
        ImGui::SetNextWindowSize({370*scale,181*scale});
        ImGui::SetNextWindowPos({io.DisplaySize.x*.5f,io.DisplaySize.y*.5f},ImGuiCond_Always,{.5f,.5f});
        ImGui::SetNextWindowBgAlpha(.94f);
        ImGui::Begin("UEVR Vulkan",nullptr,ImGuiWindowFlags_NoDecoration|ImGuiWindowFlags_NoInputs);
        ImGui::SetWindowFontScale(scale);
        const char* mode=split_version==LiveFrame::linked_version ? "Native Fix" :
                         split_version==LiveFrame::sequential_version ? "Synced" : "Native Stereo";
        ImGui::TextColored({.25f,.84f,.65f,1.f},"UEVR  /  Vulkan     %s",mode);
        ImGui::Text("Game frame %llu  |  pose age %llu ms",pair.frame,FrameClock::ms(pair.sample.tick,now));
        ImGui::Separator();
        ImGui::Text("F5         Recenter");
        ImGui::Text("F6         HUD: %s",hud==Hud::neutral ? "Neutral alpha" :
                    hud==Hud::opaque ? "Opaque changes" : "Tint fit (test)");
        ImGui::Text("F7 / F8    HUD width       %.1f m",width);
        ImGui::Text("F9 / F10   HUD distance    %.1f m",distance);
        ImGui::TextUnformatted("Insert     Hide     |     End   Stop VR");
        ImGui::End();
        overlay.render(cmd,index);
        ++draws;
    }
};

struct Host {
    VulkanComponent client;
    VulkanXrDevice xr;
    GpuReceiver receiver;
    Surface surfaces[3];
    Panel panel;
    HeadsetPolicy policy;
    std::unique_ptr<SessionTiming> timing;
    GpuTiming gpu_times;
    VkCommandPool pool{};
    VkCommandBuffer cmd{};
    VkFence fence{};
    XrSpace local{},centered{},view{};
    HANDLE process{};
    bool pending{},running{},ending{},begun{},lost{};
    unsigned frames{}, submitted{}, missed{}, retired{}, moved{}, returned{};
    uint64_t end_start{}, last_frame{}, last_report{}, last_begin{}, last_render{};
    unsigned gap_reports{};
    uint64_t fresh_age_sum{}, fresh_age_max{};
    unsigned fresh_over_100ms{};
    XrTime prior_display{};
    bool simulation{};
    bool verify_draw{};
    LONG split_version{};
    uint64_t initial_wait_ms{}, initial_requests{};
    DWORD pid{};
    unsigned limit{};

    LiveFrame& channel() noexcept { return *client.channel.frame; }

    void connect(unsigned factory,const char* id) {
        NEED(client.channel.open());
        auto& f=channel();
        NEED(!f.owner && !f.tracking && !f.stopped() && !f.client_version && !f.backend_version &&
             !f.camera_test && !f.gpu_ready && !f.serial && f.state==LiveFrame::available);
        f.pulse();
        if (factory) {
            // Pin this exact process before signalling readiness. A slow
            // level load happens before attach, not during this handshake.
            process=OpenProcess(SYNCHRONIZE,FALSE,factory);
            NEED(process && WaitForSingleObject(process,0)==WAIT_TIMEOUT);
            f.camera_pid=factory;
            f.factory_gpu=1;
            InterlockedExchange(&f.camera_test,2);
        }
        const LONG version=split_version ? split_version : verify_draw ? LiveFrame::receipt_version : LiveFrame::openxr_version;
        NEED(FrameClock::now() && !f.timing);
        if (timing) InterlockedExchange(&f.timing,1);
        InterlockedExchange(&f.client_version,version);
        std::puts("UEVR OpenXR mailbox ready");
        client.tracking=true;
        client.rgba_preview=true;
        auto start=GetTickCount64();
        while (!f.stopped() && GetTickCount64()-start<(factory ? 15000 : 120000)) {
            if (factory) NEED(WaitForSingleObject(process,0)==WAIT_TIMEOUT);
            f.pulse();
            if (InterlockedCompareExchange(&f.backend_version,0,0)==version &&
                InterlockedCompareExchange(&f.tracking,0,0)==1) {
                if (factory) {
                    NEED(f.owner==LONG(factory) && client.bind_factory(id,true));
                    break;
                }
                client.gpu_mode=true;
                if (client.acquire(nullptr,10)) break;
            }
            Sleep(5);
        }
        NEED(f.backend_version==version && f.client_version==version && client.gpu_mode && client.owner &&
             f.owner==client.owner && f.tracking==1 && !f.stopped() && client.offer.size &&
             (factory || (!f.camera_test && client.last==1 && !f.transfer_serial)) &&
             LiveFrame::factory_extent(client.header));
        pid=DWORD(client.owner);
        if (!process) process=OpenProcess(SYNCHRONIZE,FALSE,pid);
        NEED(process && WaitForSingleObject(process,0)==WAIT_TIMEOUT);
        std::printf("UEVR Vulkan connected pid=%lu generation=%llu extent=%ux%u\n",
                    pid,client.generation,client.header.width,client.header.height);
    }

    void init() {
        auto& f=channel();
        f.pulse();
        xr.open(client.uuid,VK_API_VERSION_MINOR(client.api),simulation,false,true);
        f.pulse();
        XrSystemProperties props{XR_TYPE_SYSTEM_PROPERTIES};
        XR_OK(xrGetSystemProperties(xr.xr,xr.system,&props));
        const auto h=client.header;
        NEED(props.graphicsProperties.maxLayerCount>=2 &&
             props.graphicsProperties.maxSwapchainImageWidth>=h.width &&
             props.graphicsProperties.maxSwapchainImageHeight>=h.height);
        uint32_t n{};
        XrEnvironmentBlendMode blends[16]{};
        XR_OK(xrEnumerateEnvironmentBlendModes(xr.xr,xr.system,stereo,16,&n,blends));
        NEED(n<=16 && std::find(blends,blends+n,opaque)!=blends+n);
        XrViewConfigurationView views[2]{{XR_TYPE_VIEW_CONFIGURATION_VIEW},{XR_TYPE_VIEW_CONFIGURATION_VIEW}};
        XR_OK(xrEnumerateViewConfigurationViews(xr.xr,xr.system,stereo,2,&n,views));
        NEED(n==2);
        for (const auto& v:views) NEED(v.maxImageRectWidth>=h.width/2 && v.maxImageRectHeight>=h.height);

        XR_OK(xrEnumerateSwapchainFormats(xr.session,0,&n,nullptr));
        NEED(n && n<4096);
        std::vector<int64_t> formats(n);
        XR_OK(xrEnumerateSwapchainFormats(xr.session,n,&n,formats.data()));
        auto chosen=std::find_if(formats.begin(),formats.end(),[](auto fmt) {
            return fmt==VK_FORMAT_R8G8B8A8_SRGB || fmt==VK_FORMAT_B8G8R8A8_SRGB;
        });
        NEED(chosen!=formats.end());
        const auto fmt=static_cast<VkFormat>(*chosen);
        receiver.bgra=fmt==VK_FORMAT_B8G8R8A8_SRGB;
        std::printf("OpenXR SDR format=%u, packed=%ux%u, eyes=%ux%u\n",fmt,h.width,h.height,h.width/2,h.height);
        for (unsigned i=0;i<3;++i) surfaces[i].init(xr.session,fmt,i<2 ? h.width/2 : h.width,h.height);
        NEED(panel.overlay.initialize(xr.instance,xr.gpu,xr.device,xr.queue,xr.family,
                                      {h.width,h.height},surfaces[2].images,fmt,true));
        NEED(receiver.init(client.offer,xr.gpu,xr.device,xr.instance,xr.app.apiVersion,
                           xr.id.driverUUID,xr.family,h));
        XrReferenceSpaceCreateInfo ref{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
        ref.poseInReferenceSpace.orientation.w=1;
        ref.referenceSpaceType=XR_REFERENCE_SPACE_TYPE_LOCAL;
        XR_OK(xrCreateReferenceSpace(xr.session,&ref,&local));
        ref.referenceSpaceType=XR_REFERENCE_SPACE_TYPE_VIEW;
        XR_OK(xrCreateReferenceSpace(xr.session,&ref,&view));
        VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pi.queueFamilyIndex=xr.family;
        XR_OK(vkCreateCommandPool(xr.device,&pi,nullptr,&pool));
        VkCommandBufferAllocateInfo ci{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ci.commandPool=pool;
        ci.commandBufferCount=1;
        XR_OK(vkAllocateCommandBuffers(xr.device,&ci,&cmd));
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        XR_OK(vkCreateFence(xr.device,&fi,nullptr,&fence));
        if (timing) gpu_times.init(xr.instance,xr.gpu,xr.device,xr.family,vkGetInstanceProcAddr,vkGetDeviceProcAddr,4);
        NEED(!f.stopped() && InterlockedCompareExchange(&f.gpu_ready,1,0)==0);
    }

    // Work in a recentered LOCAL space. Keep the exact XR poses in the
    // frame receipt for projection submission, including canted views.
    bool predict(XrTime time) {
        if (!centered || panel.center) {
            XrSpaceLocation head{XR_TYPE_SPACE_LOCATION};
            XR_OK(xrLocateSpace(view,local,time,&head));
            constexpr auto mask=XR_SPACE_LOCATION_ORIENTATION_VALID_BIT|XR_SPACE_LOCATION_POSITION_VALID_BIT;
            if ((head.locationFlags&mask)!=mask) return false;
            const auto& q=head.pose.orientation;
            const float a=2*(q.x*q.z+q.y*q.w), b=1-2*(q.x*q.x+q.y*q.y);
            if (!(a*a+b*b>.0001f)) return false;
            const float half=.5f*std::atan2(a,b);
            XrReferenceSpaceCreateInfo ref{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
            ref.referenceSpaceType=XR_REFERENCE_SPACE_TYPE_LOCAL;
            ref.poseInReferenceSpace={{0,std::sin(half),0,std::cos(half)},head.pose.position};
            policy.invalidate(client.poses.sequence);
            if (centered) { XR_OK(xrDestroySpace(centered)); centered={}; }
            XR_OK(xrCreateReferenceSpace(xr.session,&ref,&centered));
            panel.center=false;
        }
        XrViewLocateInfo where{XR_TYPE_VIEW_LOCATE_INFO};
        where.viewConfigurationType=stereo;
        where.displayTime=time;
        where.space=centered;
        XrView views[2]{{XR_TYPE_VIEW},{XR_TYPE_VIEW}};
        XrViewState state{XR_TYPE_VIEW_STATE};
        uint32_t count{};
        XR_OK(xrLocateViews(xr.session,&where,&state,2,&count,views));
        if (count!=2 || (state.viewStateFlags&valid)!=valid) return false;
        TrackingSample sample{};
        sample.predicted=time;
        for (unsigned i=0;i<2;++i) {
            const auto& v=views[i];
            const auto& p=v.pose.position;
            const auto& q=v.pose.orientation;
            const auto& f=v.fov;
            sample.eyes[i]={p.x,p.y,p.z,q.x,q.y,q.z,q.w,f.angleLeft,f.angleRight,f.angleUp,f.angleDown};
        }
        const auto coarse=timing ? GetTickCount64() : 0;
        if (!client.send(sample,policy.minimum>client.poses.sequence)) return false;
        if (timing) timing->issued_pose(sample.sequence,coarse);
        return true;
    }

    void copy() {
        const auto h=client.header;
        VkImageMemoryBarrier barriers[3]{};
        for (unsigned i=0;i<3;++i) barriers[i]=surfaces[i].barrier(false);
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0,0,nullptr,0,nullptr,3,barriers);
        for (unsigned i=0;i<3;++i) {
            const auto& surface=surfaces[i];
            VkBufferImageCopy region{};
            region.bufferOffset=i==2 ? h.bytes() : i*2ull*h.width;
            region.bufferRowLength=h.width;
            region.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
            region.imageExtent={i==2 ? h.width : h.width/2,h.height,1};
            vkCmdCopyBufferToImage(cmd,receiver.ui,barriers[i].image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&region);
            barriers[i]=surface.barrier(true);
        }
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                             0,0,nullptr,0,nullptr,3,barriers);
        gpu_times.mark(cmd,2);
        panel.record(cmd,surfaces[2].index,client.poses.last);
        gpu_times.mark(cmd,3);
    }

    bool receive(bool& render,const XrFrameState& state) {
        if (!render || frames) return client.acquire(nullptr,0,true);
        if (!client.factory_preview) return client.acquire(nullptr,65,true);
        if (client.poses.sequence!=1) return client.acquire(nullptr,0,true);
        using namespace std::chrono;
        const auto start=steady_clock::now();
        const auto elapsed=[&] {
            return uint64_t(duration_cast<milliseconds>(steady_clock::now()-start).count());
        };
        const bool acquired=HeadsetPolicy::first_pair(state.predictedDisplayTime,state.predictedDisplayPeriod,
            [&] { return client.acquire(nullptr,1,true); },elapsed,
            [&](XrTime target) {
                render=predict(target);
                if (!render) policy.invalidate(client.poses.sequence);
                return render;
            },[&] { return channel().stopped(); });
        initial_wait_ms=elapsed();
        initial_requests=client.poses.sequence;
        return acquired;
    }

    bool consume(bool& can_display,const XrFrameState& state) {
        if (!receive(can_display,state)) return false;
        const auto& pair=client.poses.last;
        const auto acquired=FrameClock::now();
        bool show=can_display && !client.discard_only && policy.eligible(pair,acquired);
        if (show) for (auto& s:surfaces) s.acquire();
        XR_OK(vkResetCommandPool(xr.device,pool,0));
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        XR_OK(vkBeginCommandBuffer(cmd,&bi));
        if (show) {
            receiver.neutral=panel.hud!=Panel::Hud::opaque;
            receiver.color_matte=panel.hud==Panel::Hud::tinted;
            gpu_times.begin(cmd);
            receiver.prepare(cmd,VK_NULL_HANDLE,client.header.width,false);
            gpu_times.mark(cmd,1);
            copy();
        } else {
            // Complete the timeline handoff even on loss of tracking or
            // when a pre-recenter result arrived after the new prediction.
            receiver.link.ownership(cmd,false,true);
        }
        receiver.link.ownership(cmd,false,false);
        XR_OK(vkEndCommandBuffer(cmd));
        NEED(receiver.link.send(false,xr.queue,cmd,fence,client.transfer_serial));
        pending=true;
        if (!show) { ++retired; return false; }
        for (auto& s:surfaces) s.release();
        const auto released=FrameClock::now();
        if (!policy.eligible(pair,released) || channel().stopped()) {
            // The released images have changed. Never label them with an
            // older projection even if its original pose is still fresh.
            policy.visible={};
            ++retired;
            return false;
        }
        NEED(pair.frame>last_frame);
        last_frame=pair.frame;
        policy.visible=pair;
        policy.released=released;
        if (timing) timing->received(channel(),acquired,released,GetTickCount64());
        // Host-side receipt age, not GPU time or motion-to-photon latency.
        const uint64_t age=released-pair.sample.tick;
        fresh_age_sum+=age;
        fresh_age_max=std::max(fresh_age_max,age);
        fresh_over_100ms+=unsigned(age>100000);
        ++frames;
        const auto& l=pair.sample.eyes[0];
        const float dx=(l.x+pair.sample.eyes[1].x)*.5f-pair.sample.origin[0];
        if (std::abs(dx)>.05f && std::abs(l.qy)>.07f) ++moved;
        if (moved && std::abs(dx)<.01f && std::abs(l.qy)<.01f) ++returned;
        return true;
    }

    void retire(bool fresh) {
        if (!pending) return;
        // Never wait on an unsignaled consumer value on the game queue.
        // This is only the host's own command, after xrEndFrame.
        XR_OK(vkWaitForFences(xr.device,1,&fence,VK_TRUE,2000000000ull));
        pending=false;
        if (timing && fresh) {
            const auto result=gpu_times.completed();
            timing->current.gpu_prepare=result.ns[0];
            timing->current.gpu_copy=result.ns[1];
            timing->current.gpu_panel=panel.open ? result.ns[2] : 0;
        }
        XR_OK(vkResetFences(xr.device,1,&fence));
        NEED(channel().take(LiveFrame::reading,LiveFrame::available));
    }

    void frame(bool exiting) {
        XrFrameWaitInfo wait{XR_TYPE_FRAME_WAIT_INFO};
        XrFrameState state{XR_TYPE_FRAME_STATE};
        const auto waiting=timing ? FrameClock::now() : 0;
        XR_OK(xrWaitFrame(xr.session,&wait,&state));
        const auto now=FrameClock::now();
        const auto interval=SessionTiming::us(last_begin,now);
        if (timing) {
            timing->current.refresh=interval;
            timing->current.wait=SessionTiming::us(waiting,now);
        }
        last_begin=now;
        XrFrameBeginInfo begin{XR_TYPE_FRAME_BEGIN_INFO};
        const auto began=xrBeginFrame(xr.session,&begin);
        if (began!=XR_FRAME_DISCARDED) XR_OK(began);
        begun=true;
        const auto time=state.predictedDisplayTime;
        NEED(time>prior_display);
        prior_display=time;
        XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};
        end.displayTime=time;
        end.environmentBlendMode=opaque;
        XrCompositionLayerProjectionView eyes[2]{{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                                  {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
        XrCompositionLayerProjection scene{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        XrCompositionLayerQuad ui{XR_TYPE_COMPOSITION_LAYER_QUAD};
        const XrCompositionLayerBaseHeader* layers[]={
            reinterpret_cast<const XrCompositionLayerBaseHeader*>(&scene),
            reinterpret_cast<const XrCompositionLayerBaseHeader*>(&ui)};
        bool render=!exiting && state.shouldRender && !channel().stopped() && predict(time);
        if (!render) policy.invalidate(client.poses.sequence);
        const bool fresh=!exiting && !channel().stopped() && consume(render,state);
        const auto decision=FrameClock::now();
        const bool show=render && !channel().stopped() && policy.hold(decision);
        if (timing && render) {
            timing->decide(policy,fresh,show,decision,GetTickCount64(),
                           InterlockedCompareExchange(&channel().state,0,0));
            timing->current.verified=InterlockedCompareExchange(&channel().verified_draws,0,0);
        }
        if (show) {
            for (unsigned i=0;i<2;++i) {
                const auto& e=policy.visible.sample.eyes[i];
                eyes[i].pose={{e.qx,e.qy,e.qz,e.qw},{e.x,e.y,e.z}};
                eyes[i].fov={e.left,e.right,e.up,e.down};
                eyes[i].subImage=surfaces[i].sub;
            }
            if (!fresh) ++policy.reused;
            scene.space=centered;
            scene.viewCount=2;
            scene.views=eyes;
            ui.space=view;
            ui.layerFlags=XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            ui.eyeVisibility=XR_EYE_VISIBILITY_BOTH;
            ui.subImage=surfaces[2].sub;
            ui.pose.orientation.w=1;
            ui.pose.position.z=-panel.distance;
            ui.size={panel.width,panel.width*client.header.height/client.header.width};
            end.layers=layers;
            end.layerCount=2;
            ++submitted;
        } else if (render) {
            ++missed;
            if (gap_reports++<6) {
                std::printf("OpenXR gap refresh=%llu game=%llu pose_ms=%.3f released_ms=%.3f "
                            "refresh_ms=%.3f mailbox=%ld retired=%u rejected=%u\n",
                            uint64_t(submitted)+missed,policy.visible.frame,
                            SessionTiming::us(policy.visible.sample.tick,decision)/1000.,
                            SessionTiming::us(policy.released,decision)/1000.,interval/1000.,
                            InterlockedCompareExchange(&channel().state,0,0),retired,client.rejected);
            }
        }
        if (fresh || !render) last_render=GetTickCount64();
        begun=false;
        const auto before_end=timing ? FrameClock::now() : 0;
        XR_OK(xrEndFrame(xr.session,&end));
        const auto after_end=timing ? FrameClock::now() : 0;
        retire(fresh);
        if (timing && render) {
            timing->current.end=SessionTiming::us(before_end,after_end);
            timing->current.retire=SessionTiming::us(after_end,FrameClock::now());
            timing->finish();
        }
    }

    bool events() {
        for (;;) {
            XrEventDataBuffer e{XR_TYPE_EVENT_DATA_BUFFER};
            const auto result=xrPollEvent(xr.xr,&e);
            if (result==XR_EVENT_UNAVAILABLE) return true;
            XR_OK(result);
            if (e.type==XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) { lost=true; return false; }
            if (e.type==XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) {
                // A new LOCAL basis can invalidate queued projections. Do
                // not resume until a fresh, explicitly centered session.
                panel.exit=true;
            }
            if (e.type!=XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) continue;
            const auto& change=reinterpret_cast<const XrEventDataSessionStateChanged&>(e);
            NEED(change.session==xr.session);
            if (change.state==XR_SESSION_STATE_LOSS_PENDING) { lost=true; return false; }
            if (change.state==XR_SESSION_STATE_EXITING) return false;
            if (change.state==XR_SESSION_STATE_STOPPING) {
                if (running) XR_OK(xrEndSession(xr.session));
                running=false;
                return false;
            }
            if (change.state==XR_SESSION_STATE_READY && !running) {
                XrSessionBeginInfo info{XR_TYPE_SESSION_BEGIN_INFO};
                info.primaryViewConfigurationType=stereo;
                XR_OK(xrBeginSession(xr.session,&info));
                running=true;
            }
        }
    }

    void loop() {
        const auto start=GetTickCount64();
        last_render=start;
        bool timeout=false;
        while (events()) {
            auto& f=channel();
            f.pulse();
            panel.input(pid);
            const auto now=GetTickCount64();
            if (!ending && ((!running && now-start>=30000) || now-last_render>=30000)) timeout=true;
            const bool refused=verify_draw && InterlockedCompareExchange(&f.refused_draws,0,0)!=0;
            const bool stop=panel.exit || refused || f.stopped() || f.tracking!=1 || WaitForSingleObject(process,0)!=WAIT_TIMEOUT ||
                timeout || (limit && frames>=limit) || (simulation && now-start>90000);
            if (stop && !ending) {
                f.close();
                if (!running) break;
                XR_OK(xrRequestExitSession(xr.session));
                end_start=now;
                ending=true;
                // The runtime may enqueue STOPPING immediately. Drain
                // events before starting any further wait/begin pair.
                continue;
            }
            if (ending && now-end_start>2000) break;
            if (!running) { Sleep(10); continue; }
            frame(ending);
            if (!ending && now-last_report>=3000) {
                std::printf("OpenXR fresh=%u submitted=%u held=%u empty=%u frame=%llu overlay=%u\n",
                            frames,submitted,policy.reused,missed,last_frame,panel.draws);
                last_report=now;
            }
        }
        channel().close();
        // Acknowledge the worker's camera restoration even if the game
        // remains at its menu. Never block the rendering/game thread.
        const auto wait_start=GetTickCount64();
        LONG status{};
        while ((status=InterlockedCompareExchange(&channel().tracking,0,0))==1 &&
               GetTickCount64()-wait_start<2500 && WaitForSingleObject(process,10)==WAIT_TIMEOUT) {}
        const bool exited=WaitForSingleObject(process,0)==WAIT_OBJECT_0;
        if (initial_requests)
            std::printf("OpenXR first offer wait_ms=%llu issued=%llu\n",initial_wait_ms,initial_requests);
        if (verify_draw) {
            const auto& f=channel();
            std::printf("OpenXR viewport verified=%ld refused=%ld last_reason=%ld\n",
                        f.verified_draws,f.refused_draws,f.last_refusal);
        }
        if (frames) {
            report_optics(client.poses.last.sample,client.header.width/2,client.header.height);
            std::printf("OpenXR fresh pose to release: mean_ms=%.2f max_ms=%.3f over_100ms=%u samples=%u\n",
                        double(fresh_age_sum)/(1000.*frames),fresh_age_max/1000.,fresh_over_100ms,frames);
        }
        std::printf("OpenXR teardown tracking=%ld exited=%u timeout=%u\n",status,unsigned(exited),unsigned(timeout));
        std::printf("OpenXR finished fresh=%u submitted=%u held=%u empty=%u retired=%u rejected=%u "
                    "moved=%u returned=%u overlay=%u verification_bytes=%llu lost=%u\n",frames,submitted,
                    policy.reused,missed,retired,client.rejected,moved,returned,panel.draws,receiver.validation_bytes,unsigned(lost));
        if (timing) NEED(timing->save());
        NEED(!timeout && !lost && (status==2 || (exited && !simulation)) && (!simulation || frames==limit));
        NEED(!verify_draw || (channel().verified_draws>=LONG(frames) && !channel().refused_draws));
        if (split_version) {
            const bool sequential=split_version==LiveFrame::sequential_version;
            std::printf("OpenXR split mode=%s draws=%ld calls=%ld\n",sequential ? "Synced" : "NativeFix",
                        channel().split_draws,channel().renderer_calls);
            NEED(channel().split_draws==channel().verified_draws &&
                 channel().renderer_calls==(sequential ? 2 : 1)*channel().split_draws);
        }
    }

    ~Host() noexcept {
        if (client.channel.frame) channel().close();
        if (process) CloseHandle(process);
        if (!xr.device) return;
        if (pending) {
            const auto r=vkWaitForFences(xr.device,1,&fence,VK_TRUE,2000000000ull);
            if (r!=VK_SUCCESS && r!=VK_ERROR_DEVICE_LOST) {
                // Avoid freeing submitted work or hanging the game on a
                // wedged driver. Only this isolated client is terminating.
                std::fprintf(stderr,"Vulkan host fence did not retire (%d)\n",int(r));
                std::_Exit(2);
            }
        }
        for (auto& s:surfaces) if (s.waited) {
            XrSwapchainImageReleaseInfo info{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
            xrReleaseSwapchainImage(s.chain,&info);
        }
        if (begun && prior_display) {
            XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};
            end.displayTime=prior_display;
            end.environmentBlendMode=opaque;
            xrEndFrame(xr.session,&end);
        }
        panel.overlay.shutdown(xr.device);
        if (pool) vkDestroyCommandPool(xr.device,pool,nullptr);
        gpu_times.release();
        if (fence) vkDestroyFence(xr.device,fence,nullptr);
        receiver.release();
        for (auto& s:surfaces) if (s.chain) xrDestroySwapchain(s.chain);
        if (centered) xrDestroySpace(centered);
        if (view) xrDestroySpace(view);
        if (local) xrDestroySpace(local);
    }
};
} // namespace

int main(int argc,char** argv) {
    setvbuf(stdout,nullptr,_IONBF,0);
    try {
        Host host;
        const char* manifest=std::getenv("XR_RUNTIME_JSON");
        NEED(argc==6 && LiveFrame::host_requested() && LiveGpu::requested());
        host.simulation=!std::strcmp(argv[1],"--simulator");
        if (const auto* t=std::getenv("UEVR_VULKAN_TIMING")) {
            NEED(host.simulation && !std::strcmp(t,"1"));
            host.timing=std::make_unique<SessionTiming>();
        }
        if (const auto* option=std::getenv("UEVR_VULKAN_VERIFY_DRAW")) {
            NEED(host.simulation && !std::strcmp(option,"1"));
            host.verify_draw=true;
        }
        if (const auto* mode=std::getenv("UEVR_VULKAN_SPLIT")) {
            NEED(host.simulation && host.verify_draw);
            if (!std::strcmp(mode,"NativeFix")) host.split_version=LiveFrame::linked_version;
            else if (!std::strcmp(mode,"Synced")) host.split_version=LiveFrame::sequential_version;
            else NEED(false);
        }
        if (host.simulation) {
            const auto* name=manifest ? std::strrchr(manifest,'\\') : nullptr;
            NEED(name && !_stricmp(name+1,"openxr_simulator.json"));
            host.limit=unsigned(std::strtoul(argv[4],nullptr,10));
            NEED(host.limit>=30 && host.limit<=1800);
        } else {
            NEED(!std::strcmp(argv[1],"--headset") && !manifest && !std::strcmp(argv[4],"0"));
        }
        NEED(!std::strcmp(argv[5],"0") || !std::strcmp(argv[5],"1"));
        host.panel.open=argv[5][0]=='1';
        host.panel.split_version=host.split_version;
        if (const auto* matte=std::getenv("UEVR_VULKAN_COLOR_MATTE")) {
            NEED(!std::strcmp(matte,"1"));
            host.panel.hud=Panel::Hud::tinted;
        }
        const auto factory=std::strtoul(argv[2],nullptr,10);
        NEED(*argv[2] && std::strlen(argv[2])<=10 && !argv[2][std::strspn(argv[2],"0123456789")]);
        NEED(factory ? std::strlen(argv[3])==32 && std::strspn(argv[3],"0123456789abcdef")==32
                     : !std::strcmp(argv[3],"-"));
        host.connect(factory,argv[3]);
        host.init();
        host.loop();
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr,"UEVR Vulkan stopped: %s\n",e.what());
        return 1;
    }
}
