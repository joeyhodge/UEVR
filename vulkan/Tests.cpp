#include "Probe.hpp"
#include "ImageNames.hpp"
#include "Readback.hpp"
#include "SlateTrace.hpp"
#include "VulkanComponent.hpp"
#include "VulkanHook.hpp"
#include "ClassicTrace.hpp"
#include "FactoryCamera.hpp"
#include "FactoryMarkers.hpp"
#include "TransferPlan.hpp"
#include "EyeTransfer.hpp"
#include "Startup.hpp"
#include "StereoStartup.hpp"
#include "HeadsetPolicy.hpp"
#include "SessionTiming.hpp"
#include "ViewportReceipt.hpp"
#include "SplitViewport.hpp"
#include <cstdio>
#include <cstdlib>
#include <memory>

using namespace uevr::vkprobe;
#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "Line %d: %s\n", __LINE__, #expr); return 1; } } while (false)

static int present_marker_tests() {
    using Stage=PresentTimeline::Stage;
    using Stamp=PresentTimeline::Stamp;
    const Stamp begin{Stage::start,10,41,7,0,true}, enter{Stage::enter,12,900,3,0,true};
    const Stamp leave{Stage::leave,12,900,3,0,true}, end{Stage::end,14,41,7,0,true};
    auto run=[](std::initializer_list<Stamp> events) {
        auto log=std::make_unique<PresentTimeline>();
        for (const auto& e:events) log->record(e);
        return log->finish();
    };
    // The GPU queue call need not happen on Slate's thread. Neither the
    // presentation serial nor the newest game pose is a frame counter.
    auto result=run({begin,enter,leave,end});
    CHECK(result.brackets==1 && result.matched==1 && result.handoffs==1 && !result.unreliable);
    CHECK(result.samples[0].frame==41 && result.samples[0].request==7 && result.samples[0].present==900);
    auto bad=enter;
    bad.recorded=40;
    CHECK(!run({begin,bad,leave,end}).matched);
    bad.recorded=41;
    CHECK(run({begin,bad,leave,end}).matched==1);
    bad=leave; bad.valid=false;
    CHECK(!run({begin,enter,bad,end}).matched);
    bad=leave; ++bad.key;
    CHECK(!run({begin,enter,bad,end}).matched);
    bad=leave; ++bad.thread;
    CHECK(!run({begin,enter,bad,end}).matched);
    bad=leave; ++bad.id;
    CHECK(!run({begin,enter,bad,end}).matched);
    bad=end; ++bad.id;
    CHECK(!run({begin,enter,leave,bad}).matched);
    bad=end; ++bad.key;
    CHECK(run({begin,enter,leave,bad}).absent_pose==1 && !run({begin,enter,leave,bad}).matched);
    bad=end; bad.key=0;
    CHECK(!run({begin,enter,leave,bad}).matched);
    CHECK(!run({enter,leave,end}).matched && !run({begin,enter,leave}).matched);
    CHECK(!run({begin,enter,end,leave}).matched && !run({begin,leave,enter,end}).matched);
    CHECK(!run({begin,begin,enter,leave,end}).matched);
    CHECK(!run({begin,enter,leave,enter,leave,end}).matched);
    CHECK(!run({begin,enter,leave,end,begin,enter,leave,end}).matched);
    auto log=std::make_unique<PresentTimeline>();
    log->count.store(1);
    CHECK(log->finish().unreliable); // writer reserved but did not publish
    log->count.store(PresentTimeline::capacity+1);
    CHECK(log->finish().unreliable);
    // A consumer can be inside a four-event bracket at ring rollover.
    log=std::make_unique<PresentTimeline>();
    log->count.store(PresentTimeline::capacity-2);
    auto token=log->record(begin);
    log->record({Stage::enter,10,900,3,0,true});
    log->record({Stage::leave,10,900,3,0,true});
    log->record({Stage::end,10,41,7,0,true});
    PresentTimeline::Match m{};
    CHECK(log->bracket(token+1,900,3,m));
    auto& slot=log->events[token%PresentTimeline::capacity];
    slot.busy.test_and_set();
    CHECK(!log->bracket(token+1,900,3,m));
    slot.busy.clear();
    for (unsigned i=0;i<PresentTimeline::capacity;++i) log->record(begin);
    CHECK(!log->bracket(token+1,900,3,m));

    CHECK(FactoryCamera::request_timeout(false)==300000);
    CHECK(FactoryCamera::request_timeout(true)==INFINITE);
    {
        FactoryCamera idle;
        idle.trigger=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        CHECK(idle.trigger);
        bool accepted=true;
        idle.worker=std::thread([&] { accepted=idle.wait_for_request(true); });
        idle.cancel();
        CHECK(WaitForSingleObject(idle.trigger,0)==WAIT_OBJECT_0);
        idle.worker.join();
        CHECK(!accepted && !idle.wait_for_request(true));
    }
    {
        FactoryCamera waiting;
        waiting.trigger=CreateEventW(nullptr,TRUE,TRUE,nullptr);
        CHECK(waiting.trigger && waiting.wait_for_request(true));
    }
    auto host=std::make_unique<LiveFrame>();
    CHECK(!host->negotiate(true,true));
    host->client_version=LiveFrame::openxr_version;
    CHECK(!host->negotiate(false,true) && !host->negotiate(true,true));
    host->pulse();
    CHECK(!host->negotiate(true,false) && host->negotiate(true,true));
    CHECK(!host->negotiate(true,true));
    CHECK(host->alive(host->heartbeat+9999) && !host->alive(host->heartbeat+10000));
    HeadsetPolicy policy{};
    CHECK(!policy.hold(1));
    TrackedPair pair1{};
    pair1.frame=42;
    auto& pose=pair1.sample;
    pose.sequence=11;
    pose.tick=300;
    pose.predicted=12345;
    pose.eyes[0]={-.03f,0,0,0,0,0,1,-.8f,.7f,.8f,-.7f};
    pose.eyes[1]=pose.eyes[0];
    pose.eyes[1].x=.03f;
    CHECK(policy.eligible(pair1,300) && !policy.eligible(pair1,451));
    policy.visible=pair1;
    policy.released=300;
    CHECK(policy.hold(390) && !policy.hold(391) && !policy.hold(299));
    policy.released=380;
    CHECK(policy.hold(450) && !policy.hold(451));
    policy.invalidate(11);
    CHECK(!policy.hold(301) && !policy.eligible(pair1,301));
    pose.sequence=12;
    CHECK(policy.eligible(pair1,301));
    pose.eyes[1].qw=0;
    CHECK(!policy.eligible(pair1,301));

    // A slow, pipelined game may still be waiting on the first export
    // when it asks for its second and third camera positions.
    {
        uint64_t elapsed{};
        int64_t times[3]{};
        unsigned requests{};
        const auto read_clock=[&]{return elapsed;};
        const auto open=[]{return false;};
        const auto issue=[&](int64_t time) {
            if (requests==3) return false;
            times[requests++]=time;
            return true;
        };
        const auto poll=[&] {
            if (elapsed==81) return true;
            elapsed=elapsed<21 ? elapsed+7 : 81;
            return false;
        };
        CHECK(HeadsetPolicy::first_pair(1000,10000000,poll,read_clock,issue,open));
        CHECK(requests==3 && times[0]==10001000 && times[1]==20001000 && times[2]==80001000);
        requests=0;
        elapsed=0;
        const auto no_pair=[&] { elapsed+=20; return false; };
        CHECK(!HeadsetPolicy::first_pair(1000,50000000,no_pair,read_clock,issue,open));
        CHECK(elapsed==HeadsetPolicy::startup_ms && requests==2);
        elapsed=requests=0;
        CHECK(!HeadsetPolicy::first_pair(1000,11000000,no_pair,read_clock,issue,[]{return true;}));
        CHECK(!requests && elapsed==20);
        CHECK(!HeadsetPolicy::first_pair(1000,11000000,no_pair,read_clock,[](int64_t){return false;},open));
        CHECK(elapsed==40);
        CHECK(HeadsetPolicy::first_pair(1000,11000000,[]{return true;},read_clock,issue,open) && !requests);
    }

    // Never overwrite a changed slot, including a lost race on slot two.
    int a{},b{},x{},y{},other{};
    void* table[]{&a,&other};
    auto set=[&](bool enable){return FactoryMarkers::exchange(table,&a,&b,&x,&y,enable);};
    CHECK(!set(true) && table[0]==&a && table[1]==&other);
    table[1]=&b;
    CHECK(set(true) && table[0]==&x && table[1]==&y);
    table[0]=&other;
    CHECK(!set(false) && table[0]==&other && table[1]==&b);
    table[0]=&a;
    CHECK(set(true) && set(false) && table[0]==&a && table[1]==&b);
    CHECK(!FactoryMarkers::verified(0,0,0,0));

    static uint64_t started{},ended{};
    FactoryMarkers::original_start=[](uint64_t id){started=id;};
    FactoryMarkers::original_end=[](uint64_t id){ended=id;};
    auto& t=NativeTracking::get();
    auto& pair=t.catalog[41%16].pair;
    pair.frame=41;
    pair.sample.sequence=7;
    pair.sample.tick=GetTickCount64();
    FactoryMarkers::recording.store(true);
    FactoryMarkers::start(41);
    FactoryMarkers::timeline.record(enter);
    FactoryMarkers::timeline.record(leave);
    FactoryMarkers::end(41);
    CHECK(started==41 && ended==41 && FactoryMarkers::timeline.finish().matched==1);
    pair.frame=57;
    pair.sample.tick=GetTickCount64()-151;
    FactoryMarkers::start(57);
    FactoryMarkers::timeline.record({Stage::enter,12,901,3,0,true});
    FactoryMarkers::timeline.record({Stage::leave,12,901,3,0,true});
    FactoryMarkers::end(57);
    CHECK(FactoryMarkers::timeline.finish().absent_pose==1 && FactoryMarkers::timeline.finish().matched==1);
    FactoryMarkers::recording.store(false);
    FactoryMarkers::start(58);
    FactoryMarkers::end(58);
    CHECK(started==58 && ended==58 && FactoryMarkers::timeline.count.load()==8);
    pair={};
    return 0;
}

static int startup_tests() {
    constexpr StartupModules sat{true,true,false,false,ActiveRhi::vulkan};
    const wchar_t* boot[]{L"Game.exe",L"-vulkan",L"-NoHMD",L"-sm6",L"-emulatestereo"};
    CHECK(LaunchFlags::parse(4,boot).live_development(true));
    CHECK(!LaunchFlags::parse(4,boot).live_development());
    CHECK(!LaunchFlags::parse(5,boot).live_development(true));
    CHECK(startup_route(sat,3,boot)==Startup::quarantine);
    CHECK(startup_route(sat,3,boot,true)==Startup::camera);
    CHECK(startup_route(sat,2,boot,true)==Startup::quarantine);
    CHECK(startup_route(sat,5,boot,true)==Startup::quarantine);
    for (auto flag : {L"-ini:Engine:[SystemSettings]:r.EnableStereoEmulation=1",
                       L"-ExecCmds=r.enablestereoemulation 1",L"/EmulateStereo",L"-emulatestereo=1"}) {
        const wchar_t* other[]{boot[0],boot[1],boot[2],boot[3],flag};
        CHECK(!LaunchFlags::parse(5,other).live_development(true));
        CHECK(startup_route(sat,5,other,true)==Startup::quarantine);
    }
    CHECK(startup_route({true,true,true,false,ActiveRhi::directx},3,boot,true)==Startup::quarantine);
    {
        volatile LONG data[2]{};
        bool restored{};
        int calls{};
        auto invoke=[&]() noexcept { ++calls; return data[0]==1 && data[1]==0; };
        CHECK(StereoStartup::request_device(data,invoke,restored));
        CHECK(restored && !data[0] && !data[1] && calls==1);
        CHECK(!StereoStartup::request_device(data,[]() noexcept { return false; },restored));
        CHECK(restored && !data[0]);
        data[1]=1;
        CHECK(!StereoStartup::request_device(data,invoke,restored));
        data[0]=1; data[1]=0;
        CHECK(!StereoStartup::request_device(data,invoke,restored));
        CHECK(calls==1 && data[0]==1 && !restored);
        data[0]=0;
        CHECK(StereoStartup::request_device(data,[&]() noexcept { data[0]=2; return true; },restored));
        CHECK(!restored && data[0]==2);
    }
    const wchar_t* vk[]{L"Game.exe",L"-VULKAN",L"-EmulateStereo",L"-NoHMD",L"-dx12"};
    const wchar_t* dx[]{L"Game.exe",L"-d3d11",L"-other=-vulkan"};
    const wchar_t* fixture[]{L"UnrealGame.exe",L"-Vulkan",L"-emulatestereo",L"-NoHMD",L"-SM5",L"-sm6"};
    for (int n = 0; n <= 6; ++n)
        CHECK(LaunchFlags::parse(n, fixture).live_development() == (n == 5));
    fixture[4] = L"-sm6";
    CHECK(LaunchFlags::parse(5, fixture).live_development());
    for (auto flag : {L"-d3d11",L"-dx12",L"-opengl",L"-vr",L"-nullrhi"}) {
        fixture[5] = flag;
        CHECK(!LaunchFlags::parse(6, fixture).live_development());
        CHECK(startup_route(sat,6,fixture)==Startup::quarantine);
    }
    fixture[5]=L"-sm5";
    CHECK(startup_route(sat,6,fixture)==Startup::quarantine);
    {
        FactoryCamera observer;
        DWORD thread=GetCurrentThreadId();
        uint64_t frame=212;
        observer.render_thread=&thread;
        observer.render_frame=&frame;
        CHECK(observer.owner_frame()==0);
        observer.active.store(true);
        CHECK(observer.owner_frame()==frame);
        uint64_t other=1;
        std::thread worker([&]{other=observer.owner_frame();});
        worker.join();
        CHECK(other==0);
        observer.cancel();
        CHECK(observer.owner_frame()==0);
    }
    CHECK(!LaunchFlags::parse(4, nullptr).live_development());
    CHECK(startup_route({},2,vk)==Startup::quarantine);
    CHECK(startup_route({true},4,vk)==Startup::quarantine);
    CHECK(startup_route(sat,1,vk)==Startup::quarantine);
    CHECK(startup_route(sat,2,vk)==Startup::quarantine);
    CHECK(startup_route(sat,3,vk)==Startup::quarantine);
    CHECK(startup_route(sat,4,vk)==Startup::camera);
    CHECK(startup_route(sat,5,vk)==Startup::quarantine);
    CHECK(startup_route({true,true},4,vk)==Startup::quarantine);
    CHECK(startup_route({true,true,true,false,ActiveRhi::vulkan},1,dx)==Startup::quarantine);
    CHECK(startup_route({true,true,true,false,ActiveRhi::vulkan},4,vk)==Startup::camera);
    CHECK(startup_route({true,true,true,false,ActiveRhi::directx},1,dx)==Startup::ordinary);
    CHECK(startup_route({true,true,true,false,ActiveRhi::directx},4,vk)==Startup::quarantine);
    const auto host = GetModuleHandleW(nullptr);
    const void* table = L"readonly";
    const void* object = &table;
    CHECK(active_rhi(&object,host,nullptr,nullptr)==ActiveRhi::vulkan);
    CHECK(active_rhi(&object,nullptr,host,nullptr)==ActiveRhi::directx);
    CHECK(active_rhi(&object,nullptr,nullptr,host)==ActiveRhi::directx);
    CHECK(active_rhi(nullptr,host,nullptr,nullptr)==ActiveRhi::unknown);
    table = &object;
    CHECK(active_rhi(&object,host,nullptr,nullptr)==ActiveRhi::unknown);
    object = nullptr;
    CHECK(active_rhi(&object,host,nullptr,nullptr)==ActiveRhi::unknown);
    CHECK(startup_route({true,true,true},4,vk)==Startup::quarantine);
    CHECK(startup_route({true,true,true},1,dx)==Startup::quarantine);
    CHECK(startup_route({true,true,false},3,dx)==Startup::quarantine);
    CHECK(startup_route({true,false,false,true},1,dx)==Startup::quarantine);
    CHECK(startup_route({true,true,false,true},4,vk)==Startup::quarantine);
    CHECK(startup_route({true,true,true},3,dx)==Startup::ordinary);
    CHECK(startup_route({true},3,dx)==Startup::ordinary);
    CHECK(startup_route({true},1,dx)==Startup::ordinary);
    CHECK(startup_route({},0,nullptr)==Startup::ordinary);
    CHECK(startup_route(sat,0,nullptr)==Startup::quarantine);
    return 0;
}

static int gpu_mailbox_tests() {
    CHECK(!SlatePreview::partial(0,1));
    CHECK(!SlatePreview::partial(0,0xc0000123));
    CHECK(!SlatePreview::partial(0x40000000,0x80000001));
    CHECK(!SlatePreview::partial(1023,0x40000000));
    CHECK(!SlatePreview::partial(0,0x400003ff));
    CHECK(!SlatePreview::partial(123,0x4000007b));
    CHECK(SlatePreview::partial(0,0x40000155)==0x55000055);
    CHECK(SlatePreview::partial(1023,0x80000155)==0xaa000000);
    CHECK(!SlatePreview::reproduces(0,0x40000155,0x55000056));
    // Every possible one-channel background and composite, both nontrivial
    // A2 buckets. Never return illegal premultiplied color or cross a bucket.
    for (unsigned a:{1u,2u}) {
        unsigned accepted{};
        for (unsigned x=0;x<1024;++x) for (unsigned y=0;y<1024;++y) {
            const auto base=x|(x<<10)|(x<<20);
            const auto out=y|(y<<10)|(y<<20)|(a<<30);
            const auto pixel=SlatePreview::partial(base,out);
            if (!pixel) continue;
            ++accepted;
            CHECK(((pixel>>24)+42)/85==a && SlatePreview::reproduces(base,out,pixel));
        }
        CHECK(accepted>100000);
    }
    CHECK(!GpuOffer::ready(0) && !GpuOffer::ready(1) && !GpuOffer::ready(UINT64_MAX));
    CHECK(!LiveGpu::expected(1,0,0,true) && !LiveGpu::expected(2,0,0,false));
    uint64_t writer{},reader{};
    for (uint64_t serial=2;serial<=92;++serial) {
        const auto value=GpuOffer::ready(serial);
        CHECK(LiveGpu::expected(serial,writer,reader,true));
        CHECK(!LiveGpu::expected(serial+1,writer,reader,true));
        CHECK(!LiveGpu::expected(serial,writer,reader+1,true));
        writer=value;
        CHECK(!LiveGpu::expected(serial,writer,reader,true));
        CHECK(LiveGpu::expected(serial,reader,writer,false));
        CHECK(!LiveGpu::expected(serial,reader,writer-1,false));
        reader=writer+1;
        CHECK(!LiveGpu::expected(serial,reader,writer,false));
    }
    VkMemoryRequirements req{LiveGpu::bytes,256,4};
    GpuOffer offer{req.size,req.alignment,2};
    uint8_t driver[VK_UUID_SIZE]{};
    CHECK(LiveGpu::accepts(offer,req,3,driver));
    CHECK(!LiveGpu::accepts(offer,req,2,driver));
    driver[1]=1;
    CHECK(!LiveGpu::accepts(offer,req,3,driver));
    driver[1]=0;
    offer.size-=4;
    CHECK(!LiveGpu::accepts(offer,req,3,driver));
    offer.size=req.size;
    offer.type=0;
    CHECK(!LiveGpu::accepts(offer,req,3,driver));
    const char* names[]{VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME,
        VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME,VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME};
    VkPhysicalDeviceTimelineSemaphoreFeatures t{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
    VkDeviceCreateInfo ci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,&t};
    ci.ppEnabledExtensionNames=names;
    ci.enabledExtensionCount=3;
    CHECK(!GpuPublisher::eligible(VK_API_VERSION_1_3,ci));
    t.timelineSemaphore=VK_TRUE;
    CHECK(GpuPublisher::eligible(VK_API_VERSION_1_1,ci));
    ci.enabledExtensionCount=2;
    CHECK(!GpuPublisher::eligible(VK_API_VERSION_1_1,ci));
    CHECK(GpuPublisher::eligible(VK_API_VERSION_1_3,ci));
    ci.enabledExtensionCount=1;
    CHECK(!GpuPublisher::eligible(VK_API_VERSION_1_3,ci));
    return 0;
}

static int tracking_tests() {
    for (unsigned minor=8; minor<=27; ++minor)
        CHECK(stereo_abi(4,minor)==(minor<18 ? StereoABI::pass_fov_float : StereoABI::pass_float));
    for (unsigned minor=0; minor<=9; ++minor) CHECK(stereo_abi(5,minor)==StereoABI::index_double);
    CHECK(stereo_abi(6,0)==StereoABI::unknown && stereo_abi(4,28)==StereoABI::unknown);
    const auto exe = uintptr_t(GetModuleHandleW(nullptr));
    CHECK(!StereoLayout::development(exe).ready());
    CHECK(!StereoLayout::factory(exe,exe,exe,exe).ready());
    CHECK(refresh_prediction(1000,11000000,10)==0);
    CHECK(refresh_prediction(1000,11000000,23)==22001000);
    CHECK(!refresh_prediction(1000,0,11) && !refresh_prediction(1000,-1,9));
    CHECK(!refresh_prediction(1000,11000000,150) && !refresh_prediction(INT64_MAX,1,1));
    CHECK(refresh_prediction(1000,11000000,150,true)==143001000);
    CHECK(!refresh_prediction(1000,11000000,250,true));
    TrackingSample s{1, 1000, 5000};
    CHECK(!fresh_pose(0,1) && !fresh_pose(1000,999) && !fresh_pose(1000,1151));
    CHECK(fresh_pose(1000,1000) && fresh_pose(1000,1150));
    for (unsigned i = 0; i != 2; ++i)
        s.eyes[i] = {i ? .032f : -.032f, 1.7f, 0, 0,0,0,1, -.9f,.7f,.8f,-.6f};
    s.origin[1] = 1.7f;
    CHECK(s.valid());
    Rotation r{};
    Location p{10,100,200};
    CHECK(transform_view(s, 0, 100, r, p));
    CHECK(std::abs(p.y-96.8)<1e-5 && p.x==10 && p.z==200 && r.yaw==0);
    r.yaw=90;
    CHECK(transform_view(s, 1, 50, r, p));
    CHECK(std::abs(p.x-8.4)<1e-5 && std::abs(r.yaw-90)<1e-5);
    CHECK(!transform_view(s, 2, 100, r, p) && !transform_view(s, 1, 0, r, p));
    auto turn = s;
    for (unsigned axis = 0; axis < 3; ++axis) {
        turn = s;
        auto& e = turn.eyes[0];
        e.qw = std::cos(glm::radians(15.f));
        (axis==0 ? e.qx : axis==1 ? e.qy : e.qz) = std::sin(glm::radians(15.f));
        r = {};
        CHECK(transform_view(turn, 0, 100, r, p));
        CHECK(std::abs((axis==0 ? r.pitch : axis==1 ? -r.yaw : -r.roll)-30)<1e-4);
    }
    Projection proj{};
    CHECK(!project_view(s, 0, proj));
    proj.m[2][3] = 1;
    proj.m[3][2] = 10;
    CHECK(project_view(s, 0, proj));
    CHECK(proj.m[2][3]==1 && proj.m[3][2]==10 && proj.m[2][0]>0 && proj.m[2][1]<0);
    CHECK(std::abs(std::tan(-.9)*proj.m[0][0]+proj.m[2][0]+1)<1e-6);
    CHECK(std::abs(std::tan(.8)*proj.m[1][1]+proj.m[2][1]-1)<1e-6);
    // Quest 3 simulator: a distant highlight can exit just one eye after
    // yaw. Verify optical axes and overlap, not identical screen pixels.
    {
        auto asymmetric=s;
        asymmetric.eyes[0].left=-.9425f;
        asymmetric.eyes[0].right=.6981f;
        asymmetric.eyes[1].left=-.6981f;
        asymmetric.eyes[1].right=.9425f;
        Projection l=proj, right=proj;
        CHECK(project_view(asymmetric,0,l) && project_view(asymmetric,1,right));
        const auto preview_x=[](const Projection& m,double tangent) {
            return 80.0*(1.0+m.m[2][0]+m.m[0][0]*tangent);
        };
        CHECK(std::abs(preview_x(l,0)-596.41/6)<.02);
        CHECK(std::abs(preview_x(right,0)-363.59/6)<.02);
        CHECK(std::abs(preview_x(l,.58)-preview_x(right,.58)-38.80)<.02);
        CHECK(preview_x(l,.88)>160 && preview_x(right,.88)<160);
        CHECK(l.m[3][2]==10 && right.m[3][2]==10);
    }
    for (int i=0; i<4; ++i) {
        auto bad = s;
        if (i==0) bad.eyes[0].qx = NAN;
        if (i==1) bad.eyes[1].up = 0;
        if (i==2) bad.eyes[0].x = bad.eyes[1].x;
        if (i==3) bad.origin[2] = INFINITY;
        CHECK(!bad.valid() && !transform_view(bad, 1, 100, r, p) && !project_view(bad, 0, proj));
    }
    PoseHistory history{};
    TrackedPair pair{s,42};
    CHECK(!history.accept(pair,1001));
    history.remember(s);
    CHECK(!history.accept(pair,999) && !history.accept(pair,1151));
    auto mixed = pair;
    mixed.sample.eyes[1].right += .01f;
    CHECK(!history.accept(mixed,1010));
    CHECK(history.accept(pair,1020) && !history.accept(pair,1021));
    ++pair.frame;
    s.sequence += 18;
    history.remember(s);
    CHECK(history.accept(pair,1149));
    ++pair.frame;
    s.sequence = pair.sample.sequence + PoseHistory::capacity;
    history.remember(s);
    CHECK(!history.accept(pair,1021));
    auto mailbox = std::make_unique<LiveFrame>();
    CHECK(mailbox->exchange_pose(s,true));
    TrackingSample copy{};
    CHECK(mailbox->exchange_pose(copy,false) && copy.sequence == s.sequence);
    mailbox->pose_lock = 1;
    CHECK(!mailbox->exchange_pose(copy,false));
    TrackedPair ack{};
    CHECK(mailbox->camera_pair(pair,true) && mailbox->camera_pair(ack,false));
    CHECK(ack.frame==pair.frame && !mailbox->rendered.frame && mailbox->state==LiveFrame::available);
    mailbox->camera_lock=1;
    CHECK(!mailbox->camera_pair(pair,true));
    return 0;
}

static int slate_tests() {
    auto trace = std::make_unique<SlateTrace>();
    auto names = std::make_unique<ImageNames>();
    const auto image = reinterpret_cast<VkImage>(uintptr_t{10});
    const auto view = reinterpret_cast<VkImageView>(uintptr_t{11});
    const auto queue = reinterpret_cast<VkQueue>(uintptr_t{12});
    const auto other = reinterpret_cast<VkQueue>(uintptr_t{13});
    const auto tone = reinterpret_cast<VkCommandBuffer>(uintptr_t{14});
    const auto slate = reinterpret_cast<VkCommandBuffer>(uintptr_t{15});
    const auto present = reinterpret_cast<VkCommandBuffer>(uintptr_t{16});
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.extent = {1280,720,1};
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.mipLevels = ci.arrayLayers = 1;
    ci.format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    ci.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    names->create(10, ci);
    auto* src = names->slot(10, false);
    CHECK(src != nullptr);
    src->rendering_back_buffer = true;
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = ci.format;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    trace->create(*names, vi, view);
    {
        auto c = std::make_unique<ClassicTrace>();
        c->swapchain({1280,720},0,nullptr);
        CHECK(ClassicTrace::slice(*src,vi)=='0');
        auto alt=vi;
        alt.subresourceRange.levelCount=VK_REMAINING_MIP_LEVELS;
        alt.subresourceRange.layerCount=VK_REMAINING_ARRAY_LAYERS;
        alt.components.b=VK_COMPONENT_SWIZZLE_B;
        CHECK(ClassicTrace::slice(*src,alt)=='0');
        alt.components.b=VK_COMPONENT_SWIZZLE_R;
        CHECK(ClassicTrace::slice(*src,alt)=='V');
        alt=vi;
        alt.format=VK_FORMAT_B8G8R8A8_UNORM;
        CHECK(ClassicTrace::slice(*src,alt)=='V');
        alt=vi;
        alt.subresourceRange.baseArrayLayer=1;
        CHECK(ClassicTrace::slice(*src,alt)=='L');
        auto layered=*src;
        layered.layers=2;
        CHECK(ClassicTrace::slice(layered,vi)=='?');
        c->view(*names,vi,view);
        VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fb.attachmentCount=1;
        fb.pAttachments=&view;
        VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        info.framebuffer=reinterpret_cast<VkFramebuffer>(uintptr_t{77});
        info.renderArea.extent={1280,720};
        c->framebuffer(info.framebuffer,fb);
        const VkViewport left{0,720,640,-720,0,1}, right{640,720,640,-720,0,1};
        const VkRect2D crop0{{0,0},{640,720}}, crop1{{640,0},{640,720}};
        info.renderPass=reinterpret_cast<VkRenderPass>(uintptr_t{81});
        VkAttachmentDescription2 color{VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2};
        color.initialLayout=color.finalLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color.samples=VK_SAMPLE_COUNT_1_BIT;
        color.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
        color.loadOp=VK_ATTACHMENT_LOAD_OP_LOAD;
        VkAttachmentReference2 ref{VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2};
        ref.layout=color.initialLayout;
        VkSubpassDescription2 sub{VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2};
        sub.colorAttachmentCount=1;
        sub.pColorAttachments=&ref;
        VkRenderPassCreateInfo2 ci2{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2};
        ci2.attachmentCount=ci2.subpassCount=1;
        ci2.pAttachments=&color;
        ci2.pSubpasses=&sub;
        const auto pipeline=reinterpret_cast<VkPipeline>(uintptr_t{82});
        c->render_pass(info.renderPass,ci2);
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        VkPipelineColorBlendAttachmentState blend{};
        blend.colorWriteMask=15;
        VkPipelineColorBlendStateCreateInfo output{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        output.attachmentCount=1;
        output.pAttachments=&blend;
        VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        gp.renderPass=info.renderPass;
        gp.pRasterizationState=&raster;
        gp.pColorBlendState=&output;
        VkDynamicState states[]{VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dyn.dynamicStateCount=2;
        dyn.pDynamicStates=states;
        gp.pDynamicState=&dyn;
        c->graphics_pipeline(pipeline,gp);
        CHECK(c->blends.find(pipeline) && c->blends.find(pipeline)->color=='W');
        CHECK(c->blends.find(pipeline)->vertices=='?');
        VkPipelineShaderStageCreateInfo stages[2]{};
        for (auto& stage:stages) stage.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage=VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].stage=VK_SHADER_STAGE_MESH_BIT_EXT;
        gp.pStages=stages;
        gp.stageCount=2;
        // Ignored fields must not be dereferenced by the observer.
        gp.pVertexInputState=reinterpret_cast<const VkPipelineVertexInputStateCreateInfo*>(uintptr_t{1});
        c->graphics_pipeline(pipeline,gp);
        CHECK(c->blends.find(pipeline)->vertices=='?');
        stages[1].stage=VK_SHADER_STAGE_VERTEX_BIT;
        states[0]=VK_DYNAMIC_STATE_VERTEX_INPUT_EXT;
        c->graphics_pipeline(pipeline,gp);
        CHECK(!c->blends.find(pipeline));
        states[0]=VK_DYNAMIC_STATE_VIEWPORT;
        VkPipelineVertexInputStateCreateInfo inputs{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        gp.pVertexInputState=&inputs;
        CHECK(ClassicTrace::vertex_layout(gp)=='Z');
        VkVertexInputBindingDescription binding{0,44,VK_VERTEX_INPUT_RATE_VERTEX};
        VkVertexInputAttributeDescription attributes[]{
            {0,0,VK_FORMAT_R32G32B32A32_SFLOAT,0},{1,0,VK_FORMAT_R32G32_SFLOAT,16},
            {2,0,VK_FORMAT_R32G32_SFLOAT,24},{3,0,VK_FORMAT_B8G8R8A8_UNORM,32},
            {4,0,VK_FORMAT_B8G8R8A8_UNORM,36},{5,0,VK_FORMAT_R16G16_UINT,40}};
        inputs.vertexBindingDescriptionCount=1;
        inputs.pVertexBindingDescriptions=&binding;
        inputs.vertexAttributeDescriptionCount=6;
        inputs.pVertexAttributeDescriptions=attributes;
        CHECK(ClassicTrace::vertex_layout(gp)=='S');
        inputs.vertexAttributeDescriptionCount=4;
        CHECK(ClassicTrace::vertex_layout(gp)=='s');
        attributes[3].format=VK_FORMAT_R8G8B8A8_UNORM;
        CHECK(ClassicTrace::vertex_layout(gp)=='?');
        attributes[3].format=VK_FORMAT_B8G8R8A8_UNORM;
        inputs.vertexAttributeDescriptionCount=6;
        std::swap(attributes[3],attributes[5]);
        CHECK(ClassicTrace::vertex_layout(gp)=='S');
        attributes[3].location=63;
        CHECK(ClassicTrace::vertex_layout(gp)=='?');
        attributes[3].location=5;
        binding.inputRate=VK_VERTEX_INPUT_RATE_INSTANCE;
        CHECK(ClassicTrace::vertex_layout(gp)=='?');
        binding.inputRate=VK_VERTEX_INPUT_RATE_VERTEX;
        inputs.vertexAttributeDescriptionCount=2;
        CHECK(ClassicTrace::vertex_layout(gp)=='?');
        binding.stride=32;
        CHECK(ClassicTrace::vertex_layout(gp)=='F');
        inputs.vertexAttributeDescriptionCount=1;
        CHECK(ClassicTrace::vertex_layout(gp)=='p');
        ++attributes[0].offset;
        CHECK(ClassicTrace::vertex_layout(gp)=='?');
        --attributes[0].offset;
        inputs.vertexAttributeDescriptionCount=2;
        CHECK(ClassicTrace::composition(blend,'W')=='W');
        blend.blendEnable=VK_TRUE;
        blend.srcColorBlendFactor=VK_BLEND_FACTOR_ONE;
        blend.dstColorBlendFactor=VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        CHECK(ClassicTrace::composition(blend,'P')=='X');
        blend.srcAlphaBlendFactor=VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
        blend.dstAlphaBlendFactor=VK_BLEND_FACTOR_ONE;
        CHECK(ClassicTrace::composition(blend,'P')=='P');
        blend.srcAlphaBlendFactor=VK_BLEND_FACTOR_ONE;
        blend.dstAlphaBlendFactor=VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        CHECK(ClassicTrace::composition(blend,'A')=='A');
        blend.alphaBlendOp=VK_BLEND_OP_SUBTRACT;
        CHECK(ClassicTrace::composition(blend,'A')=='X');
        blend.alphaBlendOp=VK_BLEND_OP_ADD;
        CHECK(ClassicTrace::combine('P','A')=='B' && ClassicTrace::combine('B','A')=='B');
        CHECK(ClassicTrace::combine('W','A')=='X' && ClassicTrace::combine('B','?')=='?');
        c->graphics_pipeline(pipeline,gp);
        CHECK(c->blends.find(pipeline) && c->blends.find(pipeline)->color=='P');
        raster.rasterizerDiscardEnable=VK_TRUE;
        c->graphics_pipeline(pipeline,gp);
        CHECK(!c->blends.find(pipeline));
        raster.rasterizerDiscardEnable=VK_FALSE;
        blend.colorWriteMask=VK_COLOR_COMPONENT_A_BIT;
        c->graphics_pipeline(pipeline,gp);
        CHECK(c->blends.find(pipeline) && c->blends.find(pipeline)->color=='N');
        blend.colorWriteMask=15;
        blend.srcColorBlendFactor=VK_BLEND_FACTOR_SRC_ALPHA;
        c->graphics_pipeline(pipeline,gp);
        const ClassicTrace::Indices screen{reinterpret_cast<VkBuffer>(uintptr_t{400}),64,VK_INDEX_TYPE_UINT16};
        auto batch=screen;
        batch.offset+=256;
        CHECK(ClassicTrace::geometry(screen,3,1,true,6,0,0)=='T');
        CHECK(ClassicTrace::geometry({},3,1,true,6,0,0)=='?');
        CHECK(ClassicTrace::geometry(screen,3,1,true,0,0,0)=='I');
        CHECK(ClassicTrace::geometry(screen,3,1,true,6,1,0)=='I');
        CHECK(ClassicTrace::geometry(screen,3,1,true,6,0,1)=='I');
        CHECK(ClassicTrace::geometry(screen,3,2,true,6,0,0)=='I');
        CHECK(ClassicTrace::geometry({screen.buffer,64,VK_INDEX_TYPE_UINT32},3,1,true,6,0,0)=='I');
        c->recording(tone);
        c->bind(tone,pipeline);
        c->begin(tone,info);
        c->viewport(tone,&left);
        c->scissor(tone,&crop0);
        c->index(tone,screen);
        c->draw(tone,3,1,true,6);
        const auto left_pass=c->end(tone);
        CHECK(left_pass.attachment=='L' && left_pass.pipeline==pipeline && left_pass.draw_count==1);
        auto half=left_pass;
        half.area=crop0;
        CHECK(ClassicTrace::area(half)=='L');
        half.area=crop1;
        CHECK(ClassicTrace::area(half)=='R');
        half.area.offset.y=1;
        CHECK(ClassicTrace::area(half)=='X');
        c->begin(tone,info);
        c->viewport(tone,&right);
        c->scissor(tone,&crop1);
        c->index(tone,screen);
        c->draw(tone,3,1,true,6);
        CHECK(c->end(tone).pipeline==pipeline);
        VkSubmitInfo same{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        same.commandBufferCount=1;
        same.pCommandBuffers=&tone;
        c->submitting(queue,1,&same);
        auto pair=c->presenting(queue);
        CHECK(!std::strcmp(pair.colors,"AA"));
        CHECK(!std::strcmp(pair.shapes,"TT") && !std::strcmp(pair.streams,"AA") &&
              !std::strcmp(pair.views,"AA") && !std::strcmp(pair.commands,"AA") && !std::strcmp(pair.alpha,"YY"));
        CHECK(!std::strcmp(pair.order,"LR") && !std::strcmp(pair.loads,"LL") &&
              !std::strcmp(pair.counts,"11") && !std::strcmp(pair.pipelines,"AA"));
        CHECK(!std::strcmp(pair.vertices,"FF"));
        CHECK(!std::strcmp(pair.slices,"00") && !std::strcmp(pair.areas,"FF") &&
              !std::strcmp(pair.compositing,"AA") && !std::strcmp(pair.slate,".."));
        // A mixed pass cannot be called wholly Slate from the first PSO,
        // even when both use the same source-over factors.
        const auto ui=reinterpret_cast<VkPipeline>(uintptr_t{4000});
        *c->blends.find(ui,true)={'P','Y',true,'s','P'};
        c->recording(tone);
        c->begin(tone,info);
        c->bind(tone,ui);
        c->viewport(tone,&left);
        c->draw(tone,6,1,true);
        c->bind(tone,pipeline);
        c->draw(tone,3,1,true);
        c->end(tone);
        c->submitting(queue,1,&same);
        auto mixed_layout=c->presenting(queue);
        CHECK(!std::strcmp(mixed_layout.slate,"M") && !std::strcmp(mixed_layout.compositing,"B") &&
              !std::strcmp(mixed_layout.vertices,"?"));
        color.finalLayout=VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        c->render_pass(info.renderPass,ci2);
        CHECK(!c->attachments.find(info.renderPass));
        VkPipelineFragmentShadingRateStateCreateInfoKHR rate{
            VK_STRUCTURE_TYPE_PIPELINE_FRAGMENT_SHADING_RATE_STATE_CREATE_INFO_KHR};
        gp.pNext=&rate;
        c->graphics_pipeline(pipeline,gp);
        CHECK(c->blends.find(pipeline) && c->blends.find(pipeline)->color=='A');
        CHECK(!c->attachments.find(info.renderPass)); // PSO is not an attachment lifetime.
        rate.pNext=&output;
        c->graphics_pipeline(pipeline,gp);
        CHECK(!c->blends.find(pipeline) && c->unknown_extension==1);
        gp.pNext=nullptr;
        sub.colorAttachmentCount=0;
        c->render_pass(info.renderPass,ci2);
        c->graphics_pipeline(pipeline,gp);
        CHECK(!c->blends.find(pipeline) && c->missing_pass==1);
        sub.colorAttachmentCount=1;
        c->render_pass(info.renderPass,ci2);
        c->graphics_pipeline(pipeline,gp);
        const auto second=reinterpret_cast<VkPipeline>(uintptr_t{83});
        blend.colorWriteMask=7;
        binding.stride=44;
        inputs.vertexAttributeDescriptionCount=6;
        c->graphics_pipeline(second,gp);
        // Distinguish a different binding on the same VkBuffer, even if
        // every observed draw covers an identical right-eye rectangle.
        c->recording(tone);
        c->bind(tone,pipeline);
        c->viewport(tone,&left);
        c->scissor(tone,&crop0);
        c->begin(tone,info);
        c->index(tone,screen);
        c->draw(tone,3,1,true,6);
        c->end(tone);
        c->viewport(tone,&right);
        c->scissor(tone,&crop1);
        c->bind(tone,second);
        c->begin(tone,info);
        c->index(tone,batch);
        c->draw(tone,3,1,true,0);
        c->end(tone);
        c->bind(tone,pipeline);
        c->begin(tone,info);
        c->index(tone,screen);
        c->draw(tone,3,1,true,6);
        c->end(tone);
        c->submitting(queue,1,&same);
        const auto triple=c->presenting(queue);
        CHECK(!std::strcmp(triple.order,"LRR") && !std::strcmp(triple.shapes,"TIT") &&
              !std::strcmp(triple.streams,"ABA") && !std::strcmp(triple.alpha,"YNY"));
        CHECK(triple.invalid && triple.repeated==2);
        CHECK(!std::strcmp(triple.vertices,"FSF"));
        c->begin(tone,info);
        c->draw(tone,3,1,true,6);
        c->bind(tone,second);
        c->draw(tone,6,1,true);
        CHECK(c->end(tone).vertices=='?');
        c->bind(tone,pipeline);
        CHECK(!triple.recorded_frame());
        ClassicTrace::Sequence stamps{};
        ClassicTrace::Event draw{52,1,1,1};
        draw.owner_frame=27;
        stamps.append(queue,draw);
        draw.draws=draw.triangles=2;
        stamps.append(queue,draw);
        CHECK(stamps.recorded_frame()==27);
        auto gap=stamps;
        gap.append(queue,{52,4,0,12});
        CHECK(!gap.recorded_frame() && gap.tagged==2 && gap.pass_count==3);
        draw.owner_frame=28;
        stamps.append(queue,draw);
        CHECK(!stamps.recorded_frame() && stamps.mixed_frames);
        c->begin(tone,info);
        c->draw(tone,3,1,true,6);
        CHECK(c->end(tone).shape=='?');
        c->begin(tone,info);
        c->index(tone,screen);
        c->draw(tone,3,1,true,6);
        c->index(tone,batch);
        c->draw(tone,3,1,true,6);
        CHECK(!c->end(tone).indices);
        // A static PSO invalidates earlier dynamic viewport evidence.
        const auto fixed=reinterpret_cast<VkPipeline>(uintptr_t{84});
        gp.pDynamicState=nullptr;
        c->graphics_pipeline(fixed,gp);
        c->bind(tone,fixed);
        c->bind(tone,pipeline);
        c->begin(tone,info);
        c->draw(tone,3,1,true,6);
        CHECK(c->end(tone).draws==8);
        // Recycled view handles cannot revive the previous framebuffer.
        c->view(*names,vi,view);
        c->begin(tone,info);
        CHECK(!c->end(tone).cmd);
        c->framebuffer(info.framebuffer,fb);
        c->stats={};
        c->recording(tone);
        c->begin(tone,info);
        c->viewport(tone,&left);
        c->viewport(tone,&right);
        CHECK(c->end(tone).flags==3 && !c->end(tone).cmd);
        CHECK(c->stats.left==1 && c->stats.right==1 && !c->stats.full);
        c->recording(tone);
        c->bind(tone,pipeline);
        c->viewport(tone,&left);
        c->scissor(tone,&crop0);
        c->begin(tone,info);
        c->draw(tone,3,1,false);
        c->bind(tone,second);
        c->viewport(tone,&right);
        c->draw(tone,3,1,true);
        c->scissor(tone,&crop1);
        c->draw(tone,6,1,true);
        auto combined=c->end(tone);
        CHECK(combined.flags==2 && combined.draws==3 && combined.paired_scissors==3);
        CHECK(combined.triangles==1 && combined.indexed==2 && !combined.pipeline && combined.attachment=='?');
        for(unsigned i=0;i<4;++i) CHECK(c->report(combined));
        CHECK(!c->report(combined));
        c->recording(tone);
        c->begin(tone,info);
        c->draw(tone,3,1,false);
        CHECK(c->end(tone).draws==8);
        c->recording(present);
        c->copy(present,52);
        c->recording(slate);
        c->dynamic.find(slate)->add({52,4,0,35});
        c->recording(tone);
        c->dynamic.find(tone)->add({52,1,1,1});
        c->dynamic.find(tone)->add({52,2,2,1});
        VkCommandBuffer order[]{tone,slate,present};
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount=3;
        submit.pCommandBuffers=order;
        c->submitting(queue,1,&submit);
        const auto ordered=c->presenting(queue);
        CHECK(!ordered.invalid && ordered.halves==3 && ordered.copied &&
              ordered.full_after==1 && ordered.indexed_after==35 && !ordered.extra);
        CHECK(!ordered.repeated && !std::strcmp(ordered.order,"LRFC"));
        CHECK(!c->presenting(queue).source);
        // Same aggregate counts as the Epic menu. A second right pass
        // cannot be resolved just by choosing the last triangle.
        ClassicTrace::Sequence menu{};
        for (auto mask : {1u,2u,2u}) menu.append(queue,{52,mask,mask,1});
        for (auto n : {3u,17u,9u}) menu.append(queue,{52,4,0,n});
        for (unsigned i=0;i<3;++i) menu.append(queue,{52,8,0,1});
        menu.append(queue,{52,0,0,0,true});
        CHECK(menu.invalid && menu.repeated==2 && menu.pass_count==9 && menu.halves==3 &&
              menu.full_after==3 && menu.indexed_after==29 && menu.extra==3 && menu.copied);
        CHECK(!std::strcmp(menu.order,"LRRFFFXXXC"));
        ClassicTrace::Sequence intro{};
        intro.append(queue,{52,4,0,3});
        unsigned reports{};
        for (unsigned i=1;i<12000;++i) {
            c->presents=i;
            reports+=c->report(intro);
        }
        CHECK(reports==2 && c->report(menu));
        // An idle menu must not exhaust Options/return samples. The
        // repeated-right veto is independent of the diagnostic budget.
        for (unsigned i=0;i<12000;++i) {
            ++c->presents;
            c->report(menu);
        }
        CHECK(c->summaries[2]==12 && !c->changes);
        auto options=menu;
        options.slate[3]='S';
        CHECK(!c->report(options) && !c->report(menu));
        CHECK(!c->report(options) && !c->report(options) && !c->report(intro));
        for (unsigned i=0;i<16;++i) {
            const auto& next=(i%2) ? menu : options;
            CHECK(!c->report(next) && !c->report(next));
            CHECK(c->report(next)==(i<12));
            CHECK(!c->report(next) && next.invalid && next.repeated==2);
        }
        CHECK(c->changes==12);
        for (unsigned i=0;i<30;++i) intro.append(queue,{52,4,0,3});
        CHECK(intro.invalid && std::strlen(intro.order)==sizeof(intro.order)-1);
        std::swap(order[0],order[2]);
        c->submitting(queue,1,&submit);
        CHECK(c->presenting(queue).invalid);
        std::swap(order[0],order[2]);
        c->submitting(queue,1,&submit);
        CHECK(c->presenting(nullptr).invalid);
        c->recording(present);
        c->copy(present,53);
        c->submitting(queue,1,&submit);
        CHECK(c->presenting(queue).invalid);
        c->recording(present);
        for(unsigned k=0;k<13;++k) c->dynamic.find(slate)->add({52,4,0,1});
        c->submitting(queue,1,&submit);
        CHECK(c->presenting(queue).invalid);
        fb.flags=VK_FRAMEBUFFER_CREATE_IMAGELESS_BIT;
        c->framebuffer(info.framebuffer,fb);
        c->begin(tone,info);
        CHECK(!c->end(tone).cmd);
        c->swapchain({1280,720},1,&image);
        c->view(*names,vi,view);
        CHECK(c->views.find(view) && c->views.find(view)->wsi);
    }
    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = view;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.pColorAttachments = &color;
    ri.layerCount = ri.colorAttachmentCount = 1;
    ri.renderArea.extent = {1280,720};
    Transfer::Flight f{};
    f.command = present;
    f.queue = queue;
    f.serial = 22;
    f.proof.handle = 10;
    f.proof.source = src->id;
    f.proof.named = true;
    auto record = [&](VkCommandBuffer cmd, VkAttachmentLoadOp load = VK_ATTACHMENT_LOAD_OP_LOAD) {
        trace->begin(cmd, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT);
        trace->push(cmd, cmd == tone ? "Tonemap 1280x720" : "SlateUI Title = test");
        trace->push(cmd, cmd == tone ? "Nested" : "ElementBatch");
        color.loadOp = load;
        trace->rendering(*names, cmd, ri);
        trace->pop(cmd);
        trace->pop(cmd);
    };
    auto send = [&](VkCommandBuffer cmd, VkQueue q, VkResult result = VK_SUCCESS) {
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        info.commandBufferCount = 1;
        info.pCommandBuffers = &cmd;
        const auto batch = trace->collect(1, &info, present);
        trace->submitted(q, batch, cmd == present ? f : Transfer::Flight{}, result);
    };
    auto finish = [&] { send(present, queue); return trace->consume(f.serial); };
    auto eye = [&](int x, VkAttachmentLoadOp load, int scissor_x, bool duplicate = false) {
        trace->begin(tone, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT);
        trace->push(tone, "Tonemap 640x720");
        color.loadOp = load;
        trace->rendering(*names, tone, ri);
        VkViewport viewport{float(x), 720, 640, -720, 0, 1};
        VkRect2D scissor{{scissor_x,0},{640,720}};
        trace->viewport(tone, &viewport);
        trace->scissor(tone, &scissor);
        trace->indexed(tone, 3, 1);
        if (duplicate) trace->indexed(tone, 3, 1);
        trace->pop(tone);
        send(tone, queue);
    };
    auto pair = [&] {
        record(slate);
        trace->slot(slate).pass.ticket = 17;
        send(slate, queue);
        send(present, queue);
        const bool ok = trace->copy_pair && trace->copy_ticket == 17;
        return trace->consume(f.serial) && ok;
    };
    constexpr auto clear = VK_ATTACHMENT_LOAD_OP_CLEAR;
    constexpr auto load_right = VK_ATTACHMENT_LOAD_OP_LOAD;
    trace->tracking_queue = queue;
    auto label = [&](VkQueue q, const char* text) {
        trace->begin(tone, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT);
        trace->push(tone, text);
        send(tone,q);
    };
    auto framed = [&] {
        eye(0,clear,0); eye(640,load_right,640);
        record(slate); send(slate,queue); send(present,queue);
        const auto result = trace->copy_frame;
        trace->consume(f.serial);
        return result;
    };
    label(other,"Frame 1");
    CHECK(framed()==0);
    label(queue,"Frame 42"); label(other,"Frame 43");
    CHECK(framed()==42 && framed()==0);
    label(queue,"Frame 42"); label(queue,"Frame 43");
    CHECK(framed()==0);
    label(queue,"Frame 42 junk");
    CHECK(framed()==0);
    label(queue,"Frame 42"); trace->chain_change();
    CHECK(framed()==0);
    trace->tracking_queue = {};
    eye(0, clear, 0); eye(640, load_right, 640);
    CHECK(pair() && !trace->copy_pair && !trace->copy_ticket);
    eye(0, clear, 0); eye(640, clear, 640);
    CHECK(!pair());
    eye(0, clear, 0); eye(640, load_right, 0);
    CHECK(!pair());
    eye(0, clear, 0, true); eye(640, load_right, 640);
    CHECK(!pair());
    eye(640, load_right, 640); eye(0, clear, 0);
    CHECK(!pair());
    eye(0, clear, 0); trace->chain_change(); eye(640, load_right, 640);
    CHECK(!pair());
    eye(0, clear, 0); eye(640, load_right, 640); trace->destroy(view); trace->create(*names, vi, view);
    CHECK(!pair());
    CHECK(!SlateTrace::half({1280,720}, 0, 0, 1280, 720));
    CHECK(!SlateTrace::half({1281,720}, 0, 0, 640, 720));
    CHECK(SlateTrace::half({1280,720}, 640, 0, 640, 720) == 2);
    CHECK(!SlateTrace::half({1280,720}, 0, 1, 640, 720));
    record(slate);
    record(tone, VK_ATTACHMENT_LOAD_OP_DONT_CARE); // Parallel translation can finish out of order.
    send(tone, queue);
    send(slate, queue);
    CHECK(finish() && !finish());
    record(tone); record(slate);
    send(slate, queue); send(tone, queue);
    CHECK(!finish());
    record(tone); record(slate);
    send(tone, queue); send(slate, other);
    CHECK(!finish());
    record(tone); record(slate, VK_ATTACHMENT_LOAD_OP_CLEAR);
    send(tone, queue); send(slate, queue);
    CHECK(!finish());
    record(tone); record(slate);
    send(tone, queue); send(slate, queue, VK_ERROR_DEVICE_LOST);
    CHECK(!finish());
    record(tone); record(slate);
    send(tone, queue);
    trace->destroy(view);
    trace->create(*names, vi, view);
    send(slate, queue);
    CHECK(!finish());
    record(tone); record(slate);
    trace->begin(tone, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT);
    send(tone, queue); send(slate, queue);
    CHECK(!finish());
    record(tone); record(slate);
    send(tone, queue); send(slate, queue); send(present, queue);
    CHECK(!trace->consume(f.serial + 1) && !trace->consume(f.serial));
    record(tone); record(slate);
    send(tone, queue); send(slate, queue);
    trace->chain_change();
    CHECK(!finish());
    record(tone);
    trace->begin(slate, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT);
    trace->push(slate, "SlateUI");
    trace->push(slate, "DrawDebugCanvas");
    trace->rendering(*names, slate, ri);
    send(tone, queue); send(slate, queue);
    CHECK(!finish()); // Debug text alone does not prove an elements pass.
    record(tone); record(slate);
    trace->push(slate, "SlateUI");
    trace->push(slate, "DrawDebugCanvas");
    trace->rendering(*names, slate, ri);
    send(tone, queue); send(slate, queue);
    CHECK(finish()); // A later debug overlay does not replace the observed elements pass.
    record(tone);
    ri.renderArea.extent.width = 1279;
    record(slate);
    ri.renderArea.extent.width = 1280;
    send(tone, queue); send(slate, queue);
    CHECK(!finish());
    record(tone); record(slate);
    send(tone, queue); send(slate, queue);
    f.proof.blit = true;
    CHECK(!finish());
    f.proof.blit = false;
    record(tone); record(slate);
    send(tone, queue); send(slate, queue);
    ++f.proof.source;
    CHECK(!finish());
    return 0;
}

struct MockSplit {
    using R=ViewportReceipt;
    using S=SplitViewport;
    uintptr_t views[2]{};
    uintptr_t main{};
    uint64_t frame{111};
    unsigned copied{},destroyed{},seen{},offset{},pass{};
    bool alias{},advance{},share{},invalid{},wrong_scene{},wrong_tick{};
    static inline MockSplit* current{};
    static void* copy(void* dst,const void* src) {
        auto& t=*current;
        ++t.copied;
        const auto family=uintptr_t(dst);
        std::memcpy(dst,src,t.offset==0x160 ? 0x198 : 0x1b8);
        S::put(family,uintptr_t{567});
        std::memcpy(t.views,reinterpret_cast<void*>(R::field<uintptr_t>(t.main+8)),16);
        if (!t.alias) S::put(family+8,uintptr_t(t.views));
        return dst;
    }
    static void destroy(void* f) {
        auto& t=*current;
        ++t.destroyed;
        if (R::field<uintptr_t>(uintptr_t(f)+t.offset) ||
            R::field<uintptr_t>(uintptr_t(f)+t.offset+8) ||
            R::field<uintptr_t>(uintptr_t(f)+8)==R::field<uintptr_t>(t.main+8))
            t.invalid=true;
    }
    static void one(void* self,void*,void* input) {
        auto& t=*static_cast<MockSplit*>(self);
        const auto f=uintptr_t(input), v=R::field<uintptr_t>(R::field<uintptr_t>(f+8));
        const unsigned first=t.offset==0x160 ? 0xb6 : 0xb7;
        if (R::field<int>(f+0x10)!=1 || (f==t.main)!=(t.seen==0) ||
            R::field<unsigned char>(f+0xb0)!=t.seen || R::field<unsigned char>(f+first)!=1-t.seen ||
            R::field<unsigned char>(f+first+1) || R::field<unsigned char>(f+first+2)!=1 ||
            R::field<uintptr_t>(v+8)!=f || R::field<unsigned>(v+t.pass)!=1 ||
            R::field<unsigned>(v+t.pass+4)!=t.seen || R::field<uintptr_t>(v+16)!=10+t.seen)
            t.invalid=true;
        if (t.share) S::put(f+t.offset+8,uintptr_t{987});
        S::put(f+0xa0,44u+unsigned(t.seen && t.wrong_scene));
        S::put(f+0xa8,t.frame+unsigned(t.seen && t.wrong_tick));
        if (t.advance) ++t.frame;
        ++t.seen;
    }
    static void linked(void* self,void* canvas,const S::Families* families) {
        if (families->count!=2) { current->invalid=true; return; }
        for (int i=0;i<2;++i) one(self,canvas,families->data[i]);
    }
};

static int viewport_receipt_tests() {
    auto host=std::make_unique<LiveFrame>();
    host->pulse();
    host->client_version=17;
    CHECK(!host->negotiate(true,true));
    host->client_version=LiveFrame::receipt_version;
    CHECK(!host->negotiate(false,true) && !host->negotiate(true,false));
    CHECK(host->negotiate(true,true) && host->streaming_version());
    host->client_version=LiveFrame::openxr_version;
    CHECK(!host->streaming_version());
    for (auto v:{LiveFrame::linked_version, LiveFrame::sequential_version}) {
        host->client_version=v;
        CHECK(!host->permits_split(v));
        host->backend_version=v;
        CHECK(!host->permits_split(v));
        host->tracking=1;
        CHECK(host->permits_split(v) && !host->permits_split(LiveFrame::receipt_version));
        host->tracking=0;
    }
    host->tracking=1;
    host->close();
    CHECK(!host->permits_split(host->client_version));

    using R=ViewportReceipt;
    for (unsigned bits=0;bits<15;++bits) {
        auto mask=bits;
        CHECK(!R::enter(mask) && mask==bits);
    }
    unsigned draw=15;
    CHECK(R::enter(draw) && R::leave(draw,41,41,41));
    CHECK(!R::enter(draw) && !R::leave(draw,41,41,41));
    draw=15;
    CHECK(R::enter(draw) && !R::enter(draw) && !R::leave(draw,41,41,41));
    draw=15;
    CHECK(R::enter(draw) && !R::leave(draw,41,41,42) && !R::enter(draw));
    draw=15;
    CHECK(R::enter(draw) && !R::leave(draw,41,42,42) && draw==R::in_renderer);
    for (bool epic:{false,true}) {
        const R::Layout layout{0x1234,epic ? 0x380u : 0x390u,epic ? 0xdd0u : 0xe70u};
        unsigned char family[0x1b8]{}, views[2][0xe80]{};
        const auto context=uintptr_t(family);
        uintptr_t entries[]{uintptr_t(views[0]),uintptr_t(views[1])};
        auto set=[](unsigned char* p,auto value) {std::memcpy(p,&value,sizeof(value));};
        set(family,layout.family_table);
        set(family+8,uintptr_t(entries));
        set(family+0x10,2);
        set(family+0x14,2);
        set(family+0x30,uintptr_t{1});
        set(family+0x40,uintptr_t{2});
        const int half=epic ? 960 : 640, height=epic ? 1017 : 720;
        TrackedPair pair{};
        pair.frame=111;
        pair.sample.tick=GetTickCount64();
        pair.sample.sequence=23;
        for (int i=0;i<2;++i) {
            auto v=views[i];
            set(v+8,context);
            set(v+16,uintptr_t(10+i));
            pair.game_origin[i][1]=i ? 3.1 : -3.1;
            set(v+0x50,Location{0,pair.game_origin[i][1],0});
            const R::Rect rect{half*i,0,half*(i+1),height};
            set(v+layout.rect,rect);
            set(v+layout.rect+16,rect);
            set(v+layout.pass,i+1);
            set(v+layout.pass+4,i);
        }
        R before{},after{};
        auto read=[&]() { return after.read(layout,context,pair); };
        CHECK(before.read(layout,context,pair)==R::ok && read()==R::ok && before==after);
        CHECK(!before.eyes[0].rect.left && before.eyes[1].rect.right==2*half);
        for (const auto mode:{LiveFrame::linked_version,LiveFrame::sequential_version}) {
            ViewportAdapter viewport{};
            viewport.layout=layout;
            viewport.original=&MockSplit::one;
            const unsigned offset=epic ? 0x160 : 0x178;
            const unsigned first=epic ? 0xb6u : 0xb7u;
            SplitViewport split{mode,&MockSplit::linked,&MockSplit::copy,&MockSplit::destroy,
                                567,offset,epic ? 4u : 5u,first};
            family[first]=1;
            set(family+0xa0,UINT32_MAX);
            set(family+0xa8,uint64_t{});
            family[first+1]=1;
            family[first+2]=1;
            CHECK(!split.fresh(context));
            family[first+1]=0;
            family[first]=0;
            CHECK(!split.fresh(context));
            family[first]=1;
            set(family+offset,uintptr_t{123});
            for (int fault=0;fault<=6;++fault) {
                MockSplit t;
                MockSplit::current=&t;
                t.main=context;
                t.offset=offset;
                t.pass=layout.pass;
                t.alias=fault==1;
                t.advance=fault==2;
                t.share=fault==3;
                t.wrong_scene=fault==5;
                t.wrong_tick=fault==6;
                set(family+0xa0,UINT32_MAX);
                set(family+0xa8,uint64_t{});
                set(family+offset+8,uintptr_t(fault==4));
                unsigned calls=42;
                const auto result=split.draw(viewport,&t,nullptr,family,before,&t.frame,111,calls);
                CHECK(!t.invalid && t.copied==t.destroyed && t.copied==unsigned(fault!=4));
                CHECK(read()==R::ok && before==after);
                CHECK(R::field<uintptr_t>(context+offset)==123);
                if (t.alias) CHECK(result==R::clone && !calls && !t.seen);
                else if (fault==4) CHECK(result==R::consumed_family && !calls && !t.seen);
                else if (t.advance) CHECK(result==R::rendered && calls==1 &&
                    t.seen==(mode==LiveFrame::linked_version ? 2u : 1u));
                else CHECK(result==(t.share ? R::interfaces : fault>=5 ? R::rendered : R::ok) && t.seen==2 &&
                    calls==(mode==LiveFrame::linked_version ? 1u : 2u));
                MockSplit::current=nullptr;
            }
        }
        set(family+0x38,uintptr_t{2});
        CHECK(read()==R::ok && before!=after);
        set(family+0x40,uintptr_t{0});
        CHECK(read()==R::owner);
        set(family+0x40,uintptr_t{2});
        set(family+0x38,uintptr_t{0});
        set(family+0x30,uintptr_t{3});
        CHECK(read()==R::ok && before!=after);
        set(family+0x10,1);
        CHECK(read()==R::family);
        set(family+0x10,2);
        auto right=views[1];
        set(right+16,uintptr_t{10});
        CHECK(read()==R::identity);
        set(right+16,uintptr_t{11});
        set(right+layout.pass+8,1);
        CHECK(read()==R::identity);
        set(right+layout.pass+8,0);
        set(right+layout.pass+4,0);
        CHECK(read()==R::identity);
        set(right+layout.pass+4,1);
        set(right+layout.pass,1);
        CHECK(read()==R::identity);
        set(right+layout.pass,2);
        set(right+layout.rect,half-1);
        CHECK(read()==R::bounds);
        set(right+layout.rect+16,half-1);
        CHECK(read()==R::bounds);
        set(right+layout.rect,half);
        set(right+layout.rect+16,half);
        set(right+0x50,Location{});
        CHECK(read()==R::origin);
        set(right+8,uintptr_t{0});
        CHECK(read()==R::owner);
        NativeTracking t;
        t.current=pair;
        t.publish(2*half,height);
        TrackedPair output{};
        FrameHeader header{0x31464b56,unsigned(2*half),unsigned(height),VK_FORMAT_A2B10G10R10_UNORM_PACK32};
        CHECK(t.resolve(pair.frame,output,&header) && output.sample.sequence==23);
        ++header.height;
        CHECK(!t.resolve(pair.frame,output,&header));
        CHECK(!t.resolve(pair.frame+1,output));
    }
    return 0;
}

static int eye_transfer_tests() {
    constexpr TransferPlan plan{{0x31464b56,1280,720,VK_FORMAT_A2B10G10R10_UNORM_PACK32}};
    const auto cmd=reinterpret_cast<VkCommandBuffer>(uintptr_t{24});
    const auto dst=reinterpret_cast<VkBuffer>(uintptr_t{25});
    const auto copy=+[](VkCommandBuffer,VkImage,VkImageLayout,VkBuffer,uint32_t n,const VkBufferImageCopy* p) {
        if (n!=1 || p->imageOffset.x || p->imageExtent.width!=640 || p->bufferRowLength!=1280 ||
            (p->bufferOffset!=0 && p->bufferOffset!=2560)) std::abort();
    };
    for (auto source : {EyeTransfer::Source::separate,EyeTransfer::Source::viewport_capture,
                        EyeTransfer::Source::sequential}) {
        const bool same=source==EyeTransfer::Source::sequential;
        const bool viewport=source==EyeTransfer::Source::viewport_capture;
        const EyeTransfer::Stamp stamp{source,5,9,3,101};
        const EyeTransfer::Origin a{reinterpret_cast<VkImage>(uintptr_t{12}),8,42};
        const EyeTransfer::Origin b{same ? a.image : reinterpret_cast<VkImage>(uintptr_t{11}),
                                    same ? 8u : 9u,same ? 43u : 42u};
        EyeTransfer::Sample l{stamp,0,a,VK_FORMAT_A2B10G10R10_UNORM_PACK32,viewport ? 1280u : 640u,720,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
        auto r=l;
        r.eye=1;
        r.width=640;
        r.origin=b;
        EyeTransfer t;
        CHECK(!t.begin(plan,stamp,a,a));
        auto wrong=l;
        wrong.width=viewport ? 640 : 1280;
        EyeTransfer wrong_left;
        CHECK(wrong_left.begin(plan,stamp,a,b) && !wrong_left.record(wrong,cmd,dst,copy));
        CHECK(!wrong_left.finish(stamp));
        CHECK(t.begin(plan,stamp,a,b) && t.record(l,cmd,dst,copy) && t.record(r,cmd,dst,copy));
        CHECK(t.finish(stamp) && !t.finish(stamp) && !t.begin(plan,stamp,a,b));
        for (unsigned i=0;i<15;++i) {
            auto bad=r;
            auto buffer=dst;
            switch (i) {
                case 0: ++bad.stamp.pose; break;
                case 1: ++bad.stamp.generation; break;
                case 2: ++bad.stamp.world_tick; break;
                case 3: ++bad.stamp.transaction; break;
                case 4: ++bad.origin.lifetime; break;
                case 5: ++bad.origin.draw; break;
                case 6: bad.eye=0; break;
                case 7: bad.layout=VK_IMAGE_LAYOUT_PRESENT_SRC_KHR; break;
                case 8: bad.width=1280; break;
                case 9: bad.usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT; break;
                case 10: bad.format=VK_FORMAT_B8G8R8A8_UNORM; break;
                case 11: buffer=reinterpret_cast<VkBuffer>(uintptr_t{123}); break;
                case 12: bad.origin.image={}; break;
                case 13: bad.stamp.source=viewport ? EyeTransfer::Source::separate : EyeTransfer::Source::viewport_capture; break;
                case 14: ++bad.height; break;
            }
            EyeTransfer invalid;
            CHECK(invalid.begin(plan,stamp,a,b) && invalid.record(l,cmd,dst,copy));
            CHECK(!invalid.record(bad,cmd,buffer,copy) && !invalid.record(r,cmd,dst,copy) && !invalid.finish(stamp));
        }
        EyeTransfer interrupted;
        auto next=stamp;
        ++next.generation;
        CHECK(interrupted.begin(plan,stamp,a,b) && !interrupted.record(r,cmd,dst,copy));
        EyeTransfer expired;
        CHECK(expired.begin(plan,stamp,a,b) && expired.record(l,cmd,dst,copy) && expired.record(r,cmd,dst,copy));
        CHECK(!expired.finish(next) && !expired.finish(stamp));
    }
    return 0;
}

static int shared_transfer_tests() {
    TransferPlan plan{{0x31464b56,1280,720,VK_FORMAT_A2B10G10R10_UNORM_PACK32}};
    CHECK(plan.valid() && plan.bytes()==2ull*1280*720*4);
    const auto left=plan.region(0), right=plan.region(1), ui=plan.region(2);
    CHECK(!left.bufferOffset && left.imageExtent.width==640 && left.bufferRowLength==1280);
    CHECK(right.bufferOffset==640*4 && right.bufferRowLength==1280 && right.imageExtent.width==640);
    CHECK(ui.bufferOffset==1280*720*4 && ui.imageExtent.width==1280 && ui.imageExtent.height==720);
    CHECK(!plan.region(3).imageExtent.width);
    auto object=reinterpret_cast<VkBuffer>(uintptr_t{4});
    for (bool producer : {false,true}) {
        const auto a=plan.ownership(object,7,producer,true);
        const auto r=plan.ownership(object,7,producer,false);
        CHECK(a.buffer==object && r.buffer==object && a.size==plan.bytes() && a.size==r.size);
        CHECK(!a.srcAccessMask && !r.dstAccessMask && a.dstAccessMask==r.srcAccessMask);
        CHECK(a.dstAccessMask==(producer ? VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_TRANSFER_READ_BIT));
        CHECK(a.srcQueueFamilyIndex==VK_QUEUE_FAMILY_EXTERNAL && a.dstQueueFamilyIndex==7);
        CHECK(r.srcQueueFamilyIndex==7 && r.dstQueueFamilyIndex==VK_QUEUE_FAMILY_EXTERNAL);
    }
    plan.scene.width=1279;
    CHECK(!plan.valid() && !plan.bytes() && !plan.region(0).imageExtent.width);
    plan.scene.width=1280;
    plan.scene.format=VK_FORMAT_R8G8B8A8_SRGB;
    CHECK(!plan.valid());
    VkExternalMemoryProperties m{};
    VkExternalSemaphoreProperties s{VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
    m.externalMemoryFeatures=VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT|VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT;
    s.externalSemaphoreFeatures=VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT|VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT;
    CHECK(!TransferPlan::supported(m,s));
    s.compatibleHandleTypes=TransferPlan::semaphore_handle;
    m.compatibleHandleTypes=TransferPlan::memory_handle;
    CHECK(TransferPlan::supported(m,s));
    s.externalSemaphoreFeatures=VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT;
    CHECK(!TransferPlan::supported(m,s));
    s.externalSemaphoreFeatures|=VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT;
    m.externalMemoryFeatures=VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT;
    CHECK(!TransferPlan::supported(m,s));
    return 0;
}

static int transfer_tests() {
    const FrameHeader packed{0x31464b56, 2, 2, VK_FORMAT_B8G8R8A8_UNORM};
    const unsigned char desktop[] = {1,2,3,4, 5,6,7,8, 9,10,11,12, 13,14,15,16};
    const unsigned char left[] = {1,2,3,4, 9,10,11,12};
    const unsigned char right[] = {5,6,7,8, 13,14,15,16};
    const unsigned char flat[] = {1,2,3,4, 1,2,3,4, 9,10,11,12, 9,10,11,12};
    CHECK(matches_emulated_eyes(packed, desktop, left, right));
    CHECK(!matches_emulated_eyes(packed, desktop, right, left));
    CHECK(!matches_emulated_eyes(packed, flat, left, left));
    CHECK(!matches_emulated_eyes(packed, desktop, left, {}));
    auto odd = packed;
    odd.width = 1;
    odd.height = 4;
    CHECK(!matches_emulated_eyes(odd, desktop, left, right));
    FrameHeader header{};
    CHECK(!header.bytes());
    header.width = 1280;
    header.height = 720;
    header.format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    CHECK(header.bytes() == 3686400);
    header.height = UINT32_MAX;
    CHECK(!header.bytes());
    header.height = 720;
    header.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    CHECK(!header.bytes());
    header.format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    CHECK(!Readback::allowed(VK_API_VERSION_1_0, di));
    CHECK(Readback::allowed(VK_API_VERSION_1_1, di));
    VkPhysicalDeviceVulkan11Features f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    f.protectedMemory = VK_TRUE;
    di.pNext = &f;
    CHECK(!Readback::allowed(VK_API_VERSION_1_3, di));
    VkDeviceGroupDeviceCreateInfo group{VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO};
    di.pNext = &group;
    CHECK(!Readback::allowed(VK_API_VERSION_1_3, di));

    DeviceProbe device{4};
    auto names = std::make_unique<ImageNames>();
    const auto q = reinterpret_cast<VkQueue>(uintptr_t{2});
    const auto chain = reinterpret_cast<VkSwapchainKHR>(uintptr_t{3});
    const auto source = reinterpret_cast<VkImage>(uintptr_t{4});
    const auto dest = reinterpret_cast<VkImage>(uintptr_t{5});
    const auto cmd = reinterpret_cast<VkCommandBuffer>(uintptr_t{6});
    const auto acquired = reinterpret_cast<VkSemaphore>(uintptr_t{7});
    const auto signal = reinterpret_cast<VkSemaphore>(uintptr_t{8});
    VkSwapchainCreateInfoKHR sc{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    sc.imageArrayLayers = 1;
    sc.imageFormat = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    sc.imageExtent = {1280,720};
    CHECK(!Transfer::eligible(sc));
    sc.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    CHECK(Transfer::eligible(sc)); // No transfer-source usage on the WSI image.
    sc.flags = VK_SWAPCHAIN_CREATE_PROTECTED_BIT_KHR;
    CHECK(!Transfer::eligible(sc));
    CHECK(device.register_queue({q, 0, 0, 0}));
    auto* c = device.create(chain);
    CHECK(c && device.enumerate(chain, VK_SUCCESS, 1, &dest));
    c->transfer_extent = sc.imageExtent;
    c->transfer_format = sc.imageFormat;
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.extent = {1280,720,1};
    ci.mipLevels = ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.format = sc.imageFormat;
    ci.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    names->create(4, ci);
    auto* live = names->slot(4, false);
    CHECK(live && live->plain);
    live->rendering_back_buffer = true;
    VkImageCopy region{};
    region.extent = ci.extent;
    region.srcSubresource = region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = submit.signalSemaphoreCount = submit.waitSemaphoreCount = 1;
    submit.pCommandBuffers = &cmd;
    submit.pWaitDstStageMask = &stage;
    submit.pWaitSemaphores = &acquired;
    submit.pSignalSemaphores = &signal;
    Transfer t{};
    auto start = [&] {
        const uint32_t index{};
        device.acquire(chain, VK_SUCCESS, &index);
        t.acquire(device, chain, index, acquired);
        t.begin(cmd, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT);
    };
    auto copy = [&] {
        return t.copy(device, *names, cmd, source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                      dest, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    };
    auto send = [&](VkResult result = VK_SUCCESS) {
        const auto pending = t.submit(q, 1, &submit);
        t.submitted(pending, result);
    };
    auto present = [&](VkSemaphore wait) {
        const auto item = device.begin(q,chain,0);
        auto p = t.consume(item, live, wait);
        device.end(item, VK_SUCCESS);
        return p;
    };
    start();
    CHECK(copy() && !t.arm());
    send();
    auto p = present(signal);
    CHECK(p && t.finish(device, p, VK_SUCCESS));
    CHECK(t.stats.linked == 1 && !t.arm());
    start();
    CHECK(copy() && !t.arm()); // Default-off even after a valid chain.
    send();
    CHECK(!present(acquired)); // Wrong present wait.
    start();
    CHECK(copy());
    stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    send();
    CHECK(!present(signal));
    const auto rejected=t.stats.rejected_waits;
    start();
    CHECK(copy());
    stage = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
    send();
    CHECK(!present(signal) && t.stats.rejected_waits==rejected+1 && t.stats.last_rejected_mask==stage);
    stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    start();
    CHECK(copy());
    send(VK_ERROR_OUT_OF_HOST_MEMORY);
    CHECK(!present(signal));
    start();
    CHECK(copy());
    t.begin(cmd, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT);
    send();
    CHECK(!present(signal));
    start();
    t.begin(cmd, VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT);
    CHECK(!copy());
    start();
    region.extent.width = 1279;
    CHECK(!copy());
    region.extent.width = 1280;
    start();
    live->usage = 0;
    CHECK(!copy());
    live->usage = ci.usage;
    start();
    CHECK(copy() && !copy()); // Multiple writes are ambiguous.
    send();
    CHECK(!present(signal));
    start();
    CHECK(copy());
    send();
    names->destroy(4);
    names->create(4, ci);
    live = names->slot(4, false);
    CHECK(live && !present(signal)); // Same raw handle, different lifetime.
    t.after = 1;
    start();
    CHECK(copy() && !t.arm());
    live->rendering_back_buffer = true;
    start();
    CHECK(copy() && !t.arm()); // The previous source ID cannot authorize the new one.
    send();
    p = present(signal);
    CHECK(t.finish(device, p, VK_SUCCESS));
    start();
    VkImageBlit blit{};
    blit.srcSubresource = blit.dstSubresource = region.srcSubresource;
    blit.srcOffsets[1] = blit.dstOffsets[1] = {1280,720,1};
    CHECK(t.copy(device, *names, cmd, source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                 dest, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit));
    CHECK(!t.arm());
    send();
    p = present(signal);
    CHECK(p.blit && t.finish(device, p, VK_SUCCESS));
    start();
    CHECK(copy() && !t.arm()); // A linked blit cannot authorize a snapshot.
    send();
    p = present(signal);
    CHECK(!p.blit && t.finish(device, p, VK_SUCCESS));
    start();
    CHECK(copy() && t.arm() && !t.arm());
    t.flight.proof.snapshot = true;
    send();
    p = present(signal);
    CHECK(p.snapshot && !t.finish(device, p, VK_ERROR_OUT_OF_DATE_KHR));
    CHECK(t.finish(device, p, VK_SUCCESS));
    Readback capture{};
    capture.frame = header;
    capture.mapped = &header;
    capture.proof = p;
    capture.complete(false, VK_SUCCESS); // Idle began before the presentation.
    capture.complete(true, VK_ERROR_DEVICE_LOST);
    CHECK(!capture.ready(false));
    capture.complete(true, VK_SUCCESS);
    CHECK(capture.ready(false) && !capture.ready(true));
    device.destroy(chain);
    CHECK(device.create(chain) && !t.finish(device, p, VK_SUCCESS));
    return 0;
}

static bool local_slot(LiveChannel& channel) {
    channel.mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(LiveFrame), nullptr);
    if (!channel.mapping) return false;
    channel.frame = static_cast<LiveFrame*>(MapViewOfFile(channel.mapping, FILE_MAP_WRITE, 0, 0, sizeof(LiveFrame)));
    return channel.frame != nullptr;
}

static int live_tests() {
    const FrameHeader h{0x31464b56, 4, 1, VK_FORMAT_A2B10G10R10_UNORM_PACK32};
    CHECK(LiveFrame::supports(h));
    CHECK(!LiveFrame::supports({h.magic, 3, 1, h.format}));
    CHECK(!LiveFrame::supports({h.magic, 2050, 1, h.format}));
    CHECK(!LiveFrame::supports({h.magic, 4, 1, VK_FORMAT_R8G8B8A8_UNORM}));
    CHECK(!LiveFrame::supports({0, 4, 1, h.format}));
    CHECK(VulkanComponent::preview(1, 0xc0000001) == 0);
    CHECK(VulkanComponent::preview(1, 2) == 0xc0000002);

    VulkanComponent reader;
    unsigned readbacks{};
    for (unsigned k=0; k<90; ++k) {
        CHECK(VulkanComponent::readback_required(false,k,90));
        readbacks += VulkanComponent::readback_required(true,k,90);
    }
    CHECK(readbacks==7 && VulkanComponent::readback_required(true,0,90));
    CHECK(VulkanComponent::readback_required(true,89,90));
    CHECK(!VulkanComponent::readback_required(true,90,90));
    CHECK(!VulkanComponent::readback_required(false,0,0));
    // Exercise vector and scalar tails, including unaligned rows and alpha-only deltas.
    for (unsigned n=2; n<=74; n+=2) {
        uint32_t input[148]{}, output[4*74+2]{};
        unsigned changed{};
        for (unsigned i=0; i<n; ++i) {
            input[i] = i * 0x9e3779b9u;
            input[n+i] = input[i] ^ ((i%3) ? 0xc0000000u : (1u << (i%30)));
        }
        reader.prepare(reinterpret_cast<unsigned char*>(output+1),
                       reinterpret_cast<const unsigned char*>(input),4*n);
        for (unsigned i=0; i<n; ++i) {
            const auto pixel = VulkanComponent::preview(input[i],input[n+i]);
            CHECK(output[i+1]==input[i] && output[3*n+i+1]==pixel);
            CHECK(!output[n+i+1] && !output[2*n+i+1]);
            changed += pixel!=0;
        }
        CHECK(changed == reader.covered_pixels && !output[0] && !output[4*n+1]);
        reader.prepare<true>(reinterpret_cast<unsigned char*>(output+1),
                             reinterpret_cast<const unsigned char*>(input),4*n);
        CHECK(changed==reader.covered_pixels && !output[0] && !output[4*n+1]);
        for (unsigned i=0;i<n;++i) {
            CHECK(output[i+1]==input[i]);
            CHECK(output[3*n+i+1]==VulkanComponent::rgba8(VulkanComponent::preview(input[i],input[n+i])));
        }
    }
    for (unsigned i=0;i<1024;i+=4) {
        uint32_t in[8]{}, out[16]{};
        for (unsigned j=0;j<4;++j) {
            const auto x=i+j;
            in[j+4]=x|((1023-x)<<10)|(((x+317)%1024)<<20);
        }
        reader.prepare<true>(reinterpret_cast<unsigned char*>(out),reinterpret_cast<unsigned char*>(in),16);
        for (unsigned j=0;j<4;++j) CHECK(out[j+12]==VulkanComponent::rgba8(in[j+4]));
    }
    CHECK(VulkanComponent::rgba8(0)==0 && VulkanComponent::rgba8(0xc0000000)==0xff000000);
    CHECK(VulkanComponent::rgba8(0xc00003ff)==0xff0000ff);
    CHECK(VulkanComponent::rgba8(0xfff00000)==0xffff0000);
    CHECK(local_slot(reader.channel));
    auto& f = *reader.channel.frame;
    CHECK(f.take(LiveFrame::available, LiveFrame::writing));
    CHECK(!f.take(LiveFrame::available, LiveFrame::writing));
    f.owner = 1;
    f.generation = 2;
    f.source = 3;
    f.serial = 4;
    f.header = h;
    f.timestamp = GetTickCount64();
    f.api = VK_API_VERSION_1_3;
    std::memset(f.uuid, '1', VK_UUID_SIZE * 2);
    CHECK(f.take(LiveFrame::writing, LiveFrame::ready));
    CHECK(reader.acquire(nullptr, 100));
    CHECK(f.take(LiveFrame::available, LiveFrame::writing));
    ++f.serial;
    f.pixels[0] = 1;
    f.pixels[16] = 1;
    f.pixels[31] = 1;
    CHECK(f.take(LiveFrame::writing, LiveFrame::ready));
    unsigned char data[80]{};
    CHECK(reader.acquire(data, 100));
    CHECK(data[0] == 1 && reader.covered_pixels == 1 && data[63] == 0xc1);
    CHECK(!reader.verify(data));
    data[16] = 1;
    CHECK(!reader.verify(data));
    data[79] = 0xc1;
    CHECK(reader.verify(data) && reader.distinct == 1 && reader.overlays == 1);
    CHECK(f.take(LiveFrame::available, LiveFrame::ready));
    CHECK(!reader.acquire(data, 100) && f.stopped()); // Replayed serial

    {
        VulkanComponent client;
        CHECK(local_slot(client.channel));
        client.gpu_mode=client.tracking=true;
        auto& frame=*client.channel.frame;
        frame.owner=frame.tracking=1;
        frame.generation=2;
        frame.source=3;
        frame.serial=1;
        frame.header=h;
        frame.timestamp=GetTickCount64();
        frame.api=VK_API_VERSION_1_3;
        frame.offer={LiveGpu::bytes,256,2};
        std::memset(frame.uuid,'1',VK_UUID_SIZE*2);
        CHECK(frame.take(LiveFrame::available,LiveFrame::ready) && client.acquire(nullptr,100));
        frame.gpu_ready=1;
        frame.serial=2;
        TrackingSample sample{1,GetTickCount64(),1000};
        for (unsigned i=0;i<2;++i)
            sample.eyes[i]={i ? .032f : -.032f,0,0,0,0,0,1,-.8f,.8f,.8f,-.8f};
        client.poses.remember(sample);
        frame.rendered.sample=sample;
        frame.rendered.frame=32;
        std::memset(data,0x35,sizeof(data));
        CHECK(frame.take(LiveFrame::available,LiveFrame::ready) && client.acquire(data,100));
        CHECK(!frame.take(LiveFrame::available,LiveFrame::writing));
        for (auto b:data) CHECK(b==0x35); // No host pixels in GPU mode.
        CHECK(frame.take(LiveFrame::reading,LiveFrame::available));
        frame.serial=3;
        ++frame.rendered.frame;
        ++frame.offer.type;
        CHECK(frame.take(LiveFrame::available,LiveFrame::ready));
        CHECK(!client.acquire(data,100) && frame.stopped());
        uint32_t pixels[]={0,1,0xffffffffu,0,0x40000001u,1,0xfffffffeu,0xc0000000u};
        client.inspect_alpha(reinterpret_cast<unsigned char*>(pixels));
        CHECK(client.changed==2 && client.alpha_changed==1 && client.transparent_base==1 && client.partial_alpha==1);
    }

    VulkanHook hook;
    CHECK(local_slot(hook.channel));
    const auto queue = reinterpret_cast<VkQueue>(uintptr_t{12});
    Transfer::Proof proof{};
    proof.generation = 1;
    proof.source = 3;
    proof.named = true;
    proof.extent = {4, 1};
    proof.format = VkFormat(h.format);
    for (int i = 0; i < 3; ++i) CHECK(!hook.accept(queue, proof, 8, 0));
    CHECK(!hook.owner);
    ++proof.generation;
    for (int i = 0; i < 4; ++i) CHECK(!hook.accept(queue, proof, 9, 0));
    CHECK(hook.owner == queue && hook.generation == 2);
    hook.ticket = 6;
    hook.state = VulkanHook::State::recorded;
    const auto cmd = reinterpret_cast<VkCommandBuffer>(uintptr_t{14});
    hook.recording = cmd;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    CHECK(!hook.accept(queue, proof, 9, 6) && !hook.retire(false));
    hook.submitted_to(queue, 1, &submit, VK_SUCCESS);
    CHECK(hook.retire(false) && !hook.display && !hook.retire(true)); // Lost marker, retire without publishing.
    hook.state = VulkanHook::State::recorded;
    hook.submitted_to(queue, 1, &submit, VK_SUCCESS);
    CHECK(!hook.accept(queue, proof, 9, 5));
    CHECK(hook.accept(queue, proof, 9, 6));
    CHECK(hook.retire(true) && hook.display);
    CHECK(!hook.accept(queue, proof, 9, 6)); // One fence per ticket
    CHECK(!hook.accept(queue, proof, 10, 6) && hook.channel.frame->stopped());
    return 0;
}

static int retirement_tests() {
    std::unique_ptr<unsigned char[]> pixels{new unsigned char[VulkanHook::stride + 32]};
    std::memset(pixels.get(), 1, 32);
    std::memset(pixels.get() + VulkanHook::stride, 2, 32);
    VulkanHook hook;
    CHECK(local_slot(hook.channel));
    hook.header = {0x31464b56, 4, 1, VK_FORMAT_A2B10G10R10_UNORM_PACK32};
    hook.storage.mapped = pixels.get();
    hook.storage.unmap = [](VkDevice, VkDeviceMemory) {};
    hook.status = [](VkDevice, VkFence) { return VK_SUCCESS; };
    hook.reset = [](VkDevice, uint32_t, const VkFence*) { return VK_SUCCESS; };
    hook.wait = [](VkDevice, uint32_t, const VkFence*, VkBool32, uint64_t) { return VK_SUCCESS; };
    auto& dst = *hook.channel.frame;
    hook.occupied = 3;
    hook.slots[0] = {nullptr, 100, 10, true, true};
    hook.slots[1] = {nullptr, 130, 11, true, true};
    hook.presented(nullptr, false);
    CHECK(hook.occupied == 0 && hook.delivered == 11 && dst.pixels[0] == 2 && dst.pixels[31] == 2);
    CHECK(dst.take(LiveFrame::ready, LiveFrame::reading));
    hook.occupied = 1;
    hook.slots[0] = {nullptr, 140, 12, true, true};
    hook.presented(nullptr, false);
    CHECK(dst.pixels[0] == 2 && dst.serial == 1); // Consumer is still reading.
    CHECK(dst.take(LiveFrame::reading, LiveFrame::available));
    hook.occupied = 3;
    hook.slots[0] = {nullptr, 90, 9, true, true};
    hook.slots[1] = {nullptr, 160, 13, true, false};
    hook.status = [](VkDevice, VkFence) { return VK_NOT_READY; };
    hook.presented(nullptr, false);
    CHECK(hook.occupied == 3 && dst.state == LiveFrame::available);
    hook.status = [](VkDevice, VkFence) { return VK_SUCCESS; };
    hook.presented(nullptr, false);
    CHECK(hook.occupied == 0 && dst.state == LiveFrame::available && hook.discarded == 4);
    hook.occupied = 1;
    hook.slots[0] = {nullptr, 180, 14, true, true};
    hook.status = [](VkDevice, VkFence) { return VK_ERROR_DEVICE_LOST; };
    hook.presented(nullptr, false);
    CHECK(dst.stopped() && hook.failed == 1 && dst.serial == 1);
    VulkanHook threaded;
    CHECK(local_slot(threaded.channel));
    threaded.header=hook.header;
    threaded.storage.mapped=pixels.get();
    threaded.storage.unmap=hook.storage.unmap;
    threaded.status=[](VkDevice,VkFence){ return VK_SUCCESS; };
    threaded.reset=hook.reset;
    threaded.wait=hook.wait;
    threaded.slots[0]={nullptr,200,1,true,true};
    threaded.occupied=1;
    CHECK(threaded.start_worker());
    for (unsigned i=0; i<1000 && threaded.occupied; ++i) Sleep(1);
    threaded.finish_worker();
    CHECK(!threaded.worker.joinable() && !threaded.occupied && threaded.published==1);
    CHECK(threaded.channel.frame->stopped() && threaded.channel.frame->pixels[0]==1);
    VulkanHook late;
    CHECK(local_slot(late.channel));
    late.gpu_mode = late.display = true;
    late.published = 1;
    late.rendered.sample.tick = GetTickCount64() - 500;
    late.submit = [](VkQueue, uint32_t n, const VkSubmitInfo*, VkFence) {
        return !n ? VK_SUCCESS : VK_ERROR_DEVICE_LOST;
    };
    late.reset = hook.reset;
    late.status = threaded.status;
    late.wait = hook.wait;
    late.presented(nullptr, true);
    CHECK(!late.display && late.late_poses == 1 && !late.occupied && late.published == 1 &&
          late.gpu.link.last_signal == 0 && !late.channel.frame->stopped());
    return 0;
}

static int factory_frame_tests() {
    constexpr FrameHeader standard{0x31464b56,1280,720,VK_FORMAT_A2B10G10R10_UNORM_PACK32};
    constexpr FrameHeader maximized{0x31464b56,1920,1017,VK_FORMAT_A2B10G10R10_UNORM_PACK32};
    const auto rgb=[](unsigned r,unsigned g,unsigned b){return 0xc0000000u|r|(g<<10)|(b<<20);};
    const auto base=rgb(800,400,200), shade=rgb(400,200,100);
    CHECK(!SlatePreview::neutral(base,base));
    CHECK(!SlatePreview::neutral(base&0x3fffffffu,shade));
    CHECK(!SlatePreview::neutral(base,rgb(400,440,100)));
    CHECK(!SlatePreview::neutral(base,rgb(400,240,100)));
    CHECK(!SlatePreview::neutral(base,rgb(0,0,0)));
    const auto clear=base&0x3fffffffu, half=shade&0x3fffffffu;
    CHECK(SlatePreview::neutral(clear,half|0x40000000u)==0x7f000000u);
    CHECK(SlatePreview::neutral(clear,half|0x80000000u)==0x7f000000u);
    CHECK(!SlatePreview::neutral(clear,half));
    CHECK(!SlatePreview::neutral(clear,clear|0x40000000u));
    CHECK(!SlatePreview::neutral(clear|0x40000000u,half|0x80000000u));
    CHECK(!SlatePreview::neutral(base,half|0x80000000u));
    {
        uint32_t pre[24]{},post[24]{};
        auto tint=[&](unsigned i){return SlatePreview::tint(pre,post,i,8,24);};
        auto strip=[&](unsigned center,unsigned stride,unsigned keep) {
            for (int i=-1;i<=1;++i) {
                const unsigned slot=center+i*int(stride);
                pre[slot]=unsigned(240+i*100);
                post[slot]=unsigned(360+i*int(keep))|(220u<<10)|(180u<<20)|0x80000000u;
            }
        };
        strip(1,1,40);
        CHECK(tint(1)==153 && !tint(0));
        post[2]+=3u<<10;
        CHECK(!tint(1)); // unexplained green component
        strip(3,1,40);
        CHECK(!tint(3)); // right edge of the left eye
        strip(4,1,40);
        CHECK(!tint(4)); // left edge of the right eye
        strip(7,1,40);
        CHECK(!tint(7)); // row boundary
        strip(10,8,40);
        CHECK(tint(10)==153);
        strip(10,1,25);
        CHECK(!tint(10)); // two credible but inconsistent fits
        strip(10,1,40);
        CHECK(tint(10)==153);
        pre[10]|=3u<<30;
        CHECK(!tint(10)); // source already opaque
        pre[10]&=0x3fffffffu;
        post[10]^=1u<<30;
        CHECK(!tint(10)); // destination opaque
        CHECK(!SlatePreview::tint(pre,post,24,8,24) && !SlatePreview::tint(pre,post,1,7,24));
    }
    for (unsigned i=1;i<255;++i) {
        const auto shade8=[i](unsigned v){return (v*(255-i)+127)/255;};
        const auto c=rgb(shade8(800),shade8(400),shade8(200));
        const auto black=SlatePreview::neutral(base,c);
        CHECK(black==i<<24 && SlatePreview::reproduces(base,c,black));
        const auto white=SlatePreview::neutral(base^0x3fffffffu,c^0x3fffffffu);
        CHECK(white==i*0x01010101u && SlatePreview::reproduces(base^0x3fffffffu,c^0x3fffffffu,white));
        for (unsigned a=0;a<4;++a) {
            const auto hud=(c&0x3fffffffu)|(a<<30);
            const auto consistent=i+43>=85*a && 85*a+43>=i;
            CHECK(SlatePreview::neutral(clear,hud)==(consistent ? black : 0));
            CHECK(SlatePreview::neutral(clear^0x3fffffffu,hud^0x3fffffffu)==(consistent ? white : 0));
        }
    }
#if defined(_M_X64)
    // Random chroma, fringe values, ties, mixed opacity, and exact ramps.
    uint32_t seed=29;
    const auto random=[&]() { seed=seed*1664525u+1013904223u; return seed; };
    for (unsigned i=0;i<32768;++i) {
        uint32_t pre[4]{},post[4]{},result[4]{};
        pre[0]=random(); post[0]=random();
        pre[1]=random()|0xc0000000u; post[1]=random()|0xc0000000u;
        pre[2]=random()|0xc0000000u;
        const unsigned t=i%256;
        const auto f=[&](unsigned shift){return (SlatePreview::channel(pre[2],shift)*t+127)/255;};
        post[2]=rgb(f(0),f(10),f(20));
        if (i&256) {
            pre[2]&=0x3fffffffu;
            const auto bucket=(i&512) ? ((255-t+42)/85) : ((i>>10)&3);
            post[2]=(post[2]&0x3fffffffu)|(bucket<<30);
        }
        pre[3]=pre[2]^0x3fffffffu;
        post[3]=post[2]^0x3fffffffu;
        const auto simd=SlatePreview::neutral4(_mm_loadu_si128(reinterpret_cast<const __m128i*>(pre)),
                                               _mm_loadu_si128(reinterpret_cast<const __m128i*>(post)));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(result),simd);
        for (unsigned j=0;j<4;++j) {
            CHECK(result[j]==SlatePreview::neutral(pre[j],post[j]));
            CHECK(!result[j] || SlatePreview::reproduces(pre[j],post[j],result[j]));
        }
    }
#endif
    {
        VulkanComponent client;
        CHECK(local_slot(client.channel));
        auto& frame=*client.channel.frame;
        frame.owner=frame.tracking=1;
        frame.camera_pid=1;
        frame.camera_test=1;
        std::memset(frame.uuid,'1',VK_UUID_SIZE*2);
        CHECK(!client.bind_factory(frame.uuid));
        frame.camera_test=2;
        CHECK(!client.bind_factory(frame.uuid));
        frame.generation=2;
        frame.header=maximized;
        frame.header.width--;
        CHECK(!client.bind_factory(frame.uuid));
        frame.header=standard;
        CHECK(!client.bind_factory("1"));
        CHECK(!client.bind_factory(frame.uuid,true));
        CHECK(client.bind_factory(frame.uuid));
        CHECK(client.generation==2 && client.header.bytes()==standard.bytes());
        frame.source=3;
        frame.api=VK_API_VERSION_1_3;
        frame.serial=17;
        const auto bytes=frame.header.bytes();
        auto data=std::make_unique<unsigned char[]>(bytes*4);
        std::memcpy(frame.pixels,&base,4);
        std::memcpy(frame.pixels+bytes,&shade,4);
        TrackingSample sample{1,GetTickCount64(),1000};
        for (unsigned i=0;i<2;++i)
            sample.eyes[i]={i ? .032f : -.032f,0,0,0,0,0,1,-.8f,.8f,.8f,-.8f};
        client.poses.remember(sample);
        frame.rendered.sample=sample;
        frame.rendered.frame=32;
        frame.timestamp=sample.tick;
        CHECK(frame.take(LiveFrame::available,LiveFrame::ready) && client.acquire(data.get(),100));
        CHECK(client.source==3 && client.fitted==1 && client.matte_pixels==1);
        CHECK(!std::memcmp(data.get(),&base,4) && data[3*bytes+3]==127 && data[3*bytes+7]==0);
        // A disappeared cursor must clear all lanes, including an alpha-only change.
        std::memset(data.get()+3*bytes,0xff,bytes);
        std::memcpy(frame.pixels,&clear,4);
        std::memcpy(frame.pixels+bytes,&base,4);
        client.prepare<true,true>(data.get(),frame.pixels,bytes);
        CHECK(!client.covered_pixels && client.matte_pixels==1 && client.fitted==1);
        CHECK(std::all_of(data.get()+3*bytes,data.get()+4*bytes,[](auto p){return !p;}));
        ++frame.serial;
        ++frame.rendered.frame;
        ++frame.source;
        CHECK(frame.take(LiveFrame::available,LiveFrame::ready));
        CHECK(!client.acquire(data.get(),100) && frame.stopped());
    }
    using Stage=PresentTimeline::Stage;
    auto journal=std::make_unique<PresentTimeline>();
    PresentTimeline::Match m{};
    journal->record({Stage::start,3,9,25,0,true});
    unsigned stamp=journal->record({Stage::enter,3,400,1,0,true});
    journal->record({Stage::leave,3,400,1,0,true});
    CHECK(!journal->bracket(stamp,400,1,m));
    journal->record({Stage::end,3,9,25,0,true});
    CHECK(journal->bracket(stamp,400,1,m) && m.frame==9 && m.request==25);
    CHECK(!journal->bracket(stamp,401,1,m) && !journal->bracket(stamp,400,2,m));
    journal->events[3].stamp.thread=4;
    CHECK(!journal->bracket(stamp,400,1,m));
    journal->events[3].stamp.thread=3;
    journal->events[3].stamp.key=24;
    CHECK(!journal->bracket(stamp,400,1,m));
    CHECK(!journal->bracket(PresentTimeline::capacity,400,1,m));

    const auto queue=reinterpret_cast<VkQueue>(uintptr_t{5});
    const auto handle=[](unsigned i){return reinterpret_cast<VkCommandBuffer>(uintptr_t{i});};
    ClassicTrace::Sequence s{};
    ClassicTrace::Dynamic d{};
    ClassicTrace::Pass p{};
    p.cmd=handle(2);
    p.fb.count=1;
    p.fb.target={nullptr,14,VK_FORMAT_A2B10G10R10_UNORM_PACK32,{1280,720},false,8,'0',
                 reinterpret_cast<VkImage>(uintptr_t{6})};
    p.paired_scissors=2;
    p.area.extent={1280,720};
    for (unsigned i=0;i<4;++i) {
        const unsigned mask=i==0 ? 1u : i==3 ? 4u : 2u;
        ClassicTrace::Event e{14,mask,i==3 ? 0u : mask,1};
        e.pipeline=reinterpret_cast<VkPipeline>(uintptr_t{i==1?2u:1u});
        e.draw_count=1;
        e.attachment=i ? 'L' : 'C';
        e.shape=i==3 ? 'I' : 'T';
        e.indices={reinterpret_cast<VkBuffer>(uintptr_t{i==3?2u:1u}),0,VK_INDEX_TYPE_UINT16};
        e.lifetime=i==1 ? 9 : 8;
        e.command=handle(i==3 ? 3u : i ? 2u : 1u);
        e.vertices="pFps"[i];
        e.area='F'; e.slice='0';
        e.compositing=i==3 ? 'A' : 'W';
        e.slate=i==3 ? 'S' : '.';
        if (mask==2) {d.add(e); p.pipeline=e.pipeline;}
        if (i==2) e.ticket=8;
        s.append(queue,e);
    }
    using Layout=FactorySlate::Layout;
    CHECK(FactorySlate::scene_end(d,p,Layout::menu));
    CHECK(!FactorySlate::scene_end(d,p,Layout::hud));
    p.fb.target.wsi=true;
    CHECK(!FactorySlate::scene_end(d,p,Layout::menu));
    p.fb.target.wsi=false;
    d.events[1].attachment='?';
    CHECK(!FactorySlate::scene_end(d,p,Layout::menu));
    d.events[1].attachment='L';
    d.events[1].vertices='F';
    CHECK(!FactorySlate::scene_end(d,p,Layout::menu));
    ClassicTrace::Event copy{14,0,0,0,true};
    copy.command=handle(4);
    copy.ticket=12;
    CHECK(!FactorySlate::menu(s));
    s.append(queue,copy);
    CHECK(s.invalid && s.repeated==2 && FactorySlate::menu(s));
    CHECK(s.scene_ticket==8 && s.final_ticket==12);
    CHECK(FactorySlate::classify(s)==Layout::menu);
    auto early=s;
    early.scene_position=2;
    CHECK(FactorySlate::classify(early)==Layout::unknown);
    auto single=d;
    single.used=1;
    auto end=p;
    end.pipeline=single.events[0].pipeline;
    end.fb.target.lifetime=single.events[0].lifetime;
    CHECK(FactorySlate::scene_end(single,end,Layout::hud));
    CHECK(!FactorySlate::scene_end(single,end,Layout::menu));
    CHECK(!FactorySlate::scene_end(single,end,Layout::unknown));
    ClassicTrace::Sequence hud{};
    auto eye=single.events[0];
    eye.render_pass=reinterpret_cast<VkRenderPass>(uintptr_t{2});
    auto left=eye;
    left.command=handle(1);
    left.attachment='C';
    left.draws=left.triangles=1;
    left.render_pass=reinterpret_cast<VkRenderPass>(uintptr_t{1});
    hud.append(queue,left);
    eye.ticket=8;
    hud.append(queue,eye);
    auto widgets=eye;
    widgets.ticket=0;
    widgets.command=handle(3);
    widgets.draws=4;
    widgets.triangles=0;
    widgets.draw_count=widgets.indexed=29;
    widgets.compositing='A';
    widgets.shape='I';
    widgets.vertices='?';
    widgets.slate='S';
    widgets.pipeline={};
    widgets.indices={reinterpret_cast<VkBuffer>(uintptr_t{3}),0,VK_INDEX_TYPE_UINT16};
    hud.append(queue,widgets);
    CHECK(FactorySlate::classify(hud)==Layout::unknown);
    hud.append(queue,copy);
    CHECK(FactorySlate::classify(hud)==Layout::hud);
    {
        auto trace=std::make_unique<ClassicTrace>();
        Transfer transfer{};
        constexpr auto once=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        auto a=left.command;
        auto b=eye.command;
        auto c=copy.command;
        trace->recording(a,once);
        transfer.begin(a,once);
        auto* recording=trace->dynamic.find(a);
        CHECK(recording && !recording->same_recording(a));
        recording->add(left);
        CHECK(recording->same_recording(a) && !recording->same_recording(b));
        for (unsigned j=5;j<4096;++j) {
            if (&transfer.slot(handle(j))!=&transfer.slot(a)) continue;
            transfer.begin(handle(j),once);
            break;
        }
        CHECK(transfer.slot(a)!=a && recording->same_recording(a));
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount=1;
        submit.pCommandBuffers=&a;
        trace->submitting(queue,1,&submit);
        trace->recording(b,once);
        trace->dynamic.find(b)->add(eye);
        submit.pCommandBuffers=&b;
        trace->submitting(queue,1,&submit);
        const auto before=recording->one_time_id;
        auto recycled=widgets;
        recycled.command=a;
        trace->recording(a,once);
        CHECK(!recording->used && recording->one_time_id>before);
        recording->add(recycled);
        submit.pCommandBuffers=&a;
        trace->submitting(queue,1,&submit);
        trace->recording(c,once);
        trace->dynamic.find(c)->add(copy);
        submit.pCommandBuffers=&c;
        trace->submitting(queue,1,&submit);
        auto seq=trace->presenting(queue);
        CHECK(!std::strcmp(seq.commands,"ABAC") && !FactorySlate::hud(seq) && FactorySlate::hud(seq,true));
        auto stats=std::make_unique<FactoryFrames>();
        stats->continuous=stats->split=true;
        stats->armed.store(true);
        CHECK(stats->observe(seq,1).layout==Layout::hud && stats->recycled_hud.load()==1);
        seq.third_recording=before;
        CHECK(!FactorySlate::hud(seq,true));
        seq.third_recording=0;
        CHECK(!FactorySlate::hud(seq,true));
        trace->recording(a,VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT);
        recording->add(left);
        CHECK(!recording->same_recording(a));
        trace->recording(a,0);
        recording->add(left);
        CHECK(!recording->same_recording(a));
        trace->recording_serial=UINT64_MAX;
        trace->recording(a,once);
        recording->add(left);
        CHECK(!recording->same_recording(a));
    }
    {
        auto l=left,r=eye;
        l.command=r.command;
        r.ticket=0;
        ClassicTrace::Dynamic batched{};
        batched.add(l);
        batched.add(r);
        CHECK(!FactorySlate::scene_end(batched,end,Layout::hud));
        CHECK(FactorySlate::scene_end(batched,end,Layout::hud,true));
        CHECK(!FactorySlate::scene_end(batched,end,Layout::menu,true));
        for (unsigned fault=0;fault<9;++fault) {
            auto bad=batched;
            auto& a=bad.events[0];
            switch (fault) {
            case 0: a.triangles=0; break;
            case 1: a.draws=a.triangles=2; break;
            case 2: a.command=handle(1); break;
            case 3: a.render_pass=r.render_pass; break;
            case 4: a.lifetime++; break;
            case 5: a.attachment='L'; break;
            case 6: bad.events[1].attachment='C'; break;
            case 7: a.pipeline={}; break;
            case 8: a.indices={}; break;
            }
            CHECK(!FactorySlate::scene_end(bad,end,Layout::hud,true));
        }
        ClassicTrace::Sequence seq{};
        seq.append(queue,l);
        seq.append(queue,eye);
        seq.append(queue,widgets);
        seq.append(queue,copy);
        CHECK(!FactorySlate::hud(seq,true));
        seq.first_recording=2;
        seq.second_recording=1;
        CHECK(!FactorySlate::hud(seq,true));
        seq.second_recording=0;
        CHECK(!FactorySlate::hud(seq,true));
        auto stats=std::make_unique<FactoryFrames>();
        stats->continuous=stats->split=true;
        stats->armed.store(true);
        seq.second_recording=3;
        CHECK(!FactorySlate::hud(seq) && stats->observe(seq,1).layout==Layout::hud);
        CHECK(stats->recycled_eye.load()==1 && !stats->combined_eyes.load());
        seq.second_recording=2;
        CHECK(!FactorySlate::hud(seq) && FactorySlate::hud(seq,true));
        CHECK(stats->observe(seq,2).layout==Layout::hud && stats->combined_eyes.load()==1);
        seq.commands[2]='A';
        CHECK(stats->observe(seq,3).layout==Layout::unknown && stats->samples.load()==1);
        seq.commands[2]='B';
        seq.loads[1]='C';
        CHECK(!FactorySlate::hud(seq,true));
    }
    auto mixed=hud;
    mixed.scene_position=3;
    CHECK(FactorySlate::classify(mixed)==Layout::unknown);
    mixed=hud;
    mixed.slate[2]='M';
    CHECK(FactorySlate::classify(mixed)==Layout::unknown);
    mixed=hud;
    mixed.views[1]='B';
    CHECK(FactorySlate::classify(mixed)==Layout::unknown);
    mixed=hud;
    mixed.commands[1]='A';
    CHECK(FactorySlate::classify(mixed)==Layout::unknown);
    {
        auto log=std::make_unique<FactoryFrames>();
        log->remember(mixed,10);
        mixed.commands[1]='B';
        std::memset(mixed.order,'X',sizeof(mixed.order));
        for (unsigned i=11;i<24;++i) log->remember(mixed,i);
        CHECK(log->samples.load()==std::size(log->rejected));
        CHECK(log->rejected[0].present==10 && log->rejected[0].commands[1]=='A');
        CHECK(!std::strcmp(log->rejected[0].order,"LRFC"));
        CHECK(log->rejected[7].present==17 && std::strlen(log->rejected[7].order)==24);
    }
    for (unsigned i=0;i<4;++i) {
        auto other=s;
        other.slices[i]='L';
        CHECK(!FactorySlate::menu(other));
        other=s;
        other.loads[i]='?';
        CHECK(!FactorySlate::menu(other));
    }
    auto wrong=s;
    wrong.compositing[3]='X';
    CHECK(!FactorySlate::menu(wrong));
    wrong=s;
    wrong.reject();
    CHECK(!FactorySlate::menu(wrong));
    ImageNames::Record image{6,14,{1280,720,1},VK_FORMAT_A2B10G10R10_UNORM_PACK32,
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT,1,VK_SAMPLE_COUNT_1_BIT,nullptr,true};
    CHECK(FactorySlate::source(&image,14,standard) && !FactorySlate::source(&image,15,standard));
    CHECK(!FactorySlate::source(&image,14,maximized));
    image.usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    CHECK(!FactorySlate::source(&image,14,standard));
    {
        bool seen[32]{};
        for (unsigned pass=0;pass<2;++pass) {
            for (unsigned a=0;a<4;++a) for (unsigned b=4;b<8;++b) {
                const auto i=FactoryGpu::index(a,b,pass!=0);
                CHECK(i<32 && !seen[i]);
                seen[i]=true;
                CHECK(FactoryGpu::index(a,b-4,pass!=0)>=32);
                CHECK(FactoryGpu::index(b,a,pass!=0)>=32);
            }
        }
        FactoryGpu bridge;
        auto queue=reinterpret_cast<VkQueue>(uintptr_t(111));
        auto fence=reinterpret_cast<VkFence>(uintptr_t(444));
        bridge.commands[0]=reinterpret_cast<VkCommandBuffer>(uintptr_t(222));
        CHECK(!bridge.stage(queue,0,4,1,0,fence));
        CHECK(bridge.stage(queue,0,4,2,0,fence));
        CHECK(!bridge.stage(queue,0,4,2,0,fence));
        bridge.pump(reinterpret_cast<VkQueue>(uintptr_t(112)));
        CHECK(bridge.phase.load()==FactoryGpu::Phase::queued);
        bridge.pump(queue);
        CHECK(bridge.phase.load()==FactoryGpu::Phase::stale && !bridge.publisher.link.last_signal);
    }
    // A GPU receipt belongs to one presentation, not to the newest pose.
    // The private slots stay held across an incomplete export fence.
    for (int scenario=0;scenario<5;++scenario) {
        LiveChannel local;
        CHECK(local_slot(local));
        auto& frame=*local.frame;
        frame.factory_gpu=1;
        CHECK(frame.take(LiveFrame::available,LiveFrame::writing));
        FactoryFrames pending;
        pending.armed=true;
        pending.bound=52;
        pending.window.generation=2;
        auto& job=pending.jobs[1];
        job.pending=true;
        job.present=843;
        job.generation=2;
        job.source=52;
        job.post=7;
        pending.planes[1].busy=true;
        pending.planes[7].busy=true;
        pending.output.instance=reinterpret_cast<VkInstance>(uintptr_t(55));
        pending.output.phase=FactoryGpu::Phase::submitted;
        pending.output.plane=1;
        pending.output.serial=2;
        pending.staged.frame=228;
        pending.staged.sample.sequence=64;
        pending.staged.sample.tick=GetTickCount64();
        pending.status=[](VkDevice,VkFence){return VK_NOT_READY;};
        pending.poll(frame);
        CHECK(frame.state==LiveFrame::writing && job.pending && pending.planes[1].busy &&
              pending.planes[7].busy && !pending.published && !frame.stopped());
        pending.status=[](VkDevice,VkFence){return VK_SUCCESS;};
        pending.reset=[](VkDevice,uint32_t,const VkFence*){return VK_SUCCESS;};
        if (scenario==1) pending.cancel();
        if (scenario==2) ++pending.window.generation;
        if (scenario==3) ++pending.bound;
        if (scenario==4) pending.staged.sample.tick=0;
        pending.poll(frame);
        if (scenario) {
            CHECK(!pending.published && frame.stopped() && frame.state!=LiveFrame::ready);
        } else {
            CHECK(pending.published==1 && !job.pending && !pending.planes[1].busy && !pending.planes[7].busy);
            CHECK(frame.state==LiveFrame::ready && frame.serial==843 && frame.transfer_serial==2 &&
                  frame.rendered.frame==228 && pending.receipts[0].request==64);
        }
    }
    {
        VulkanComponent client;
        CHECK(local_slot(client.channel));
        auto& frame=*client.channel.frame;
        frame.owner=frame.tracking=1;
        frame.camera_pid=1;
        frame.camera_test=2;
        std::memset(frame.uuid,'2',VK_UUID_SIZE*2);
        frame.generation=3;
        frame.header=standard;
        frame.factory_gpu=1;
        CHECK(!client.bind_factory(frame.uuid,true));
        frame.offer.size=LiveGpu::bytes;
        CHECK(!client.bind_factory(frame.uuid));
        CHECK(client.bind_factory(frame.uuid,true));
        frame.api=VK_API_VERSION_1_3;
        frame.source=123;
        frame.gpu_ready=1;
        frame.serial=404;
        frame.transfer_serial=2;
        TrackingSample sample{1,GetTickCount64(),1000};
        for (unsigned i=0;i<2;++i)
            sample.eyes[i]={i ? .032f : -.032f,0,0,0,0,0,1,-.8f,.8f,.8f,-.8f};
        client.poses.remember(sample);
        frame.rendered.sample=sample;
        frame.rendered.frame=9;
        frame.timestamp=sample.tick;
        unsigned char untouched=0x76;
        CHECK(frame.take(LiveFrame::available,LiveFrame::ready) && client.acquire(&untouched,100));
        CHECK(untouched==0x76 && client.source==123 && client.last==404 && client.transfer_serial==2);
        CHECK(frame.take(LiveFrame::reading,LiveFrame::ready));
        frame.serial=410;
        frame.transfer_serial=4;
        ++frame.rendered.frame;
        CHECK(!client.acquire(&untouched,100) && frame.stopped());
    }
    FactoryFrames f;
    Pending item{};
    item.queue.handle=queue;
    item.generation=1;
    item.handle=reinterpret_cast<VkSwapchainKHR>(uintptr_t{32});
    DeviceProbe screen{};
    screen.id=1;
    const auto make_window=[&](FrameHeader h){
        auto* c=screen.create(item.handle);
        c->transfer_format=VkFormat(h.format);
        c->color_space=VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        c->transfer_extent={h.width,h.height};
        c->observed=c->matched=3;
        return c;
    };
    CHECK(!FactoryFrames::current(screen).handle);
    auto* chain=make_window(standard);
    f.window=FactoryFrames::current(screen);
    CHECK(f.window.generation==1 && f.window.matches(chain));
    screen.retire(item.handle);
    CHECK(!f.window.matches(chain) && !FactoryFrames::current(screen).handle);
    screen.destroy(item.handle);
    chain=make_window(maximized);
    auto second=FactoryFrames::current(screen);
    CHECK(second.matches(chain) && second.generation==2 && second.frame.bytes()==1920*1017*4);
    CHECK(!f.window.matches(chain));
    --chain->transfer_extent.width;
    CHECK(!second.matches(chain) && !FactoryFrames::current(screen).handle);
    chain->transfer_extent={1920,1200};
    CHECK(!FactoryFrames::current(screen).handle);
    chain->transfer_extent={2560,1080};
    CHECK(!FactoryFrames::current(screen).handle);
    screen.destroy(item.handle);
    chain=make_window(standard);
    CHECK(!second.matches(chain) && !f.window.matches(chain));
    CHECK(FactoryFrames::current(screen).generation==3);
    chain->color_space=VK_COLOR_SPACE_HDR10_ST2084_EXT;
    CHECK(!FactoryFrames::current(screen).handle);
    chain->color_space=VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    chain->suboptimal=true;
    CHECK(!FactoryFrames::current(screen).handle);
    chain->suboptimal=false;
    --chain->matched;
    CHECK(!FactoryFrames::current(screen).handle);
    ++chain->matched;
    CHECK(screen.create(reinterpret_cast<VkSwapchainKHR>(uintptr_t{33})));
    CHECK(!FactoryFrames::current(screen).handle);
    auto pair=FactoryFrames::inspect(s,400);
    CHECK(!f.presented(pair,item,stamp,true) && !f.warm);
    f.armed=true;
    const auto hud_pair=FactoryFrames::inspect(hud,398);
    for (unsigned i=0;i<3;++i) CHECK(!f.presented(hud_pair,item,stamp,true));
    CHECK(f.warm==3 && f.layout==Layout::hud);
    for (unsigned i=0;i<3;++i) CHECK(!f.presented(pair,item,stamp,true));
    CHECK(f.warm==3 && f.layout==Layout::menu);
    auto& a=f.planes[0];auto& b=f.planes[4];
    a.busy=true;b.busy=true;
    a.token=8;b.token=12;
    a.image=b.image=p.fb.target.image;
    a.cmd=handle(2);b.cmd=handle(4);
    b.proof={item.handle,1,14,6,item.image.index};
    CHECK(f.presented(pair,item,stamp,true)==&f.jobs[0]);
    f.continuous=true;
    auto orphan=pair;
    orphan.before=0;
    CHECK(f.presented(orphan,item,stamp,true)==&f.jobs[4] && f.jobs[4].retirement_only);
    CHECK(f.jobs[4].post==4 && b.busy && !f.published);
    f.release_planes(4);
    CHECK(a.busy && !b.busy);
    orphan=pair;
    orphan.after=0;
    CHECK(f.presented(orphan,item,stamp,true)==&f.jobs[0] && f.jobs[0].retirement_only);
    CHECK(f.jobs[0].post==0 && a.busy);
    f.release_planes(0);
    CHECK(!a.busy && !b.busy);
    a.busy=b.busy=true;
    CHECK(f.presented(pair,item,stamp,true)==&f.jobs[0] && !f.jobs[0].retirement_only);
    b.proof.index++;
    CHECK(!f.presented(pair,item,stamp,true) && f.failed.load());
    return 0;
}

// Same-queue overlap must not trade a completed presentation or a fence
// for lower latency. Emulate each possible order on the two private fences.
static int factory_overlap_tests() {
    {
        FactoryFrames f;
        unsigned order[FactoryFrames::slots*2]{};
        CHECK(!f.pending_order(order));
        f.jobs[0].present=40;
        f.jobs[2].present=43;
        f.jobs[3].present=41;
        f.jobs[1].present=45;
        f.jobs[1].retirement_only=true;
        for (unsigned i=0;i<4;++i) f.jobs[i].pending=true;
        CHECK(f.pending_order(order)==4 && !order[0] && order[1]==1 && order[2]==2 && order[3]==3);
        f.continuous=true;
        CHECK(f.pending_order(order)==4 && order[0]==2 && order[1]==3 && !order[2] && order[3]==1);
        f.jobs[2].pending=false;
        CHECK(f.pending_order(order)==3 && order[0]==3 && !order[1] && order[2]==1);
    }
    using Phase=FactoryGpu::Phase;
    using Stage=PresentTimeline::Stage;
    static VkResult capture_status{}, export_status{};
    static unsigned reset_count{};
    static const auto capture=reinterpret_cast<VkFence>(uintptr_t{1});
    static const auto exported=reinterpret_cast<VkFence>(uintptr_t{2});
    enum Case { first, second, expired, lost, cancelled, wrong_pose, missing_marker, generation };
    for (int scenario=first;scenario<=generation;++scenario) {
        LiveChannel local;
        CHECK(local_slot(local));
        auto& frame=*local.frame;
        frame.factory_gpu=1;
        frame.gpu_ready=1;
        FactoryFrames f;
        f.armed=true;
        f.continuous=true;
        f.bound=5;
        f.queue=reinterpret_cast<VkQueue>(uintptr_t{3});
        f.output.instance=reinterpret_cast<VkInstance>(uintptr_t{4});
        f.output.commands[0]=reinterpret_cast<VkCommandBuffer>(uintptr_t{5});
        f.window.generation=7;
        f.export_fence=exported;
        auto& job=f.jobs[0];
        job.fence=capture;
        job.post=4;
        job.pending=true;
        job.generation=7;
        job.source=5;
        job.present=100;
        f.planes[0].busy=true;
        f.planes[4].busy=true;
        f.planes[0].tick=FrameClock::now();
        capture_status=export_status=VK_NOT_READY;
        reset_count=0;
        f.destroy=[](VkDevice,VkFence,const VkAllocationCallbacks*){};
        f.status=[](VkDevice,VkFence x) {return x==capture ? capture_status : export_status;};
        f.reset=[](VkDevice,uint32_t n,const VkFence* v) {
            if (capture_status!=VK_SUCCESS ||
                !(n==1 ? v[0]==capture : n==2 && v[0]==exported && v[1]==capture && export_status==VK_SUCCESS))
                return VK_ERROR_DEVICE_LOST;
            reset_count+=n;
            return VK_SUCCESS;
        };
        auto& pair=NativeTracking::get().catalog[27%16].pair;
        pair.frame=27;
        pair.sample.sequence=scenario==wrong_pose ? 10 : 9;
        pair.sample.tick=f.planes[0].tick;
        auto& log=FactoryMarkers::timeline;
        log.record({Stage::start,12,27,9,0,true});
        job.stamp=log.record({Stage::enter,12,100,7,0,true});
        log.record({Stage::leave,12,100,7,0,true});
        f.poll(frame);
        CHECK(!reset_count && f.output.phase==Phase::idle && frame.state==LiveFrame::available);
        log.record({Stage::end,12,27,9,0,scenario!=missing_marker});
        f.poll(frame);
        pair={};
        if (scenario==wrong_pose || scenario==missing_marker) {
            CHECK(!reset_count && f.output.phase==Phase::idle && !f.early_exports && job.pending);
            capture_status=VK_SUCCESS;
            f.poll(frame);
            CHECK(!job.pending && reset_count==1 && !f.published && frame.state==LiveFrame::available);
            continue;
        }
        CHECK(f.output.phase==Phase::queued && f.output.fence==exported && f.early_exports==1);
        CHECK(!reset_count && job.pending && frame.state==LiveFrame::writing);
        f.output.phase=scenario==expired ? Phase::stale : Phase::submitted;
        if (scenario==first) capture_status=VK_SUCCESS;
        else if (scenario!=expired) export_status=VK_SUCCESS;
        f.poll(frame);
        CHECK(!reset_count && job.pending && frame.state==LiveFrame::writing && !f.published);
        CHECK(f.planes[0].busy && f.planes[4].busy);
        if (scenario==cancelled) f.cancel();
        if (scenario==generation) ++f.window.generation;
        capture_status=scenario==lost ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
        if (scenario!=expired) export_status=VK_SUCCESS;
        f.poll(frame);
        if (scenario==lost || scenario==cancelled || scenario==generation) {
            CHECK(frame.stopped() && !f.published && frame.state!=LiveFrame::ready);
        } else {
            CHECK(!f.failed && !frame.stopped() && !job.pending && !f.planes[0].busy && !f.planes[4].busy);
            if (scenario==expired) CHECK(reset_count==1 && !f.published && frame.state==LiveFrame::available);
            else CHECK(reset_count==2 && f.published==1 && frame.state==LiveFrame::ready &&
                       frame.transfer_serial==2 && frame.rendered.frame==27 && frame.rendered.sample.sequence==9);
        }
    }
    return 0;
}

static int parallel_recording_tests() {
    auto trace=std::make_unique<SlateTrace>();
    using S=SlateTrace;
    VkCommandBuffer commands[S::ways+1]{};
    const auto single=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    unsigned n=0;
    for (uintptr_t k=1;n<std::size(commands) && k<100000;++k) {
        const auto c=reinterpret_cast<VkCommandBuffer>(k);
        if (!n || S::home(commands[0])==S::home(c)) commands[n++]=c;
    }
    CHECK(n==std::size(commands));
    VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    info.commandBufferCount=1;
    info.pCommandBuffers=commands;
    auto record=[&] {
        trace->begin(commands[0],single);
        auto& left=trace->slot(commands[0]);
        left.pass.kind=S::Kind::tone;
        left.pass.eye=1;
        left.frame=11;
        trace->begin(commands[1],single);
        trace->slot(commands[1]).frame=12;
        return trace->collect(1,&info,nullptr);
    };
    // Reproduce direct-map loss. Only the live Development path opts in.
    CHECK(!record().count);
    trace->chain_change();
    trace->retain_parallel=true;
    auto batch=record();
    CHECK(batch.count==1 && batch.passes[0].eye==1 && batch.frame==11);
    CHECK(trace->retained_eyes==1 && trace->retained_labels==1 && trace->collisions==1);
    CHECK(trace->slot(commands[1]).frame==12);
    // A new Begin must invalidate a spill even with its home vacant.
    trace->begin(commands[1],single);
    CHECK(!trace->slot(commands[1]).frame);
    trace->begin(commands[1],0);
    CHECK(trace->slot(commands[1]).command!=commands[1]);
    for (auto c:commands) trace->begin(c,single);
    CHECK(trace->exhausted==1 && trace->slot(commands[S::ways]).command!=commands[S::ways]);
    for (unsigned i=0;i<S::ways;++i) CHECK(trace->slot(commands[i]).command==commands[i]);
    trace->chain_change();
    for (auto c:commands) CHECK(trace->slot(c).command!=c);
    return 0;
}

static int clock_and_timestamp_tests() {
    using C=FrameClock;
    const auto start=C::tag+1000000;
    CHECK(C::now() && C::precise(C::now()));
    CHECK(C::encode(10000000,10000000)==start && C::encode(2000011,2000000)==start+5);
    CHECK(!C::encode(0,1) && !C::encode(1,0) && !C::encode(UINT64_MAX,1));
    CHECK(!C::within(1000,start,150) && !C::within(start,1000,150));
    CHECK(!C::within(start,start-1,1) && !C::within(C::tag,start,1000));
    CHECK(C::ms(start,start+156200)==156);
    HeadsetPolicy policy;
    policy.visible.frame=77;
    policy.visible.sample.sequence=1;
    policy.visible.sample.tick=policy.released=start;
    CHECK(policy.hold(start+82089) && policy.hold(start+90000) && !policy.hold(start+90001));
    policy.released=start+100000;
    CHECK(policy.hold(start+144532) && policy.hold(start+150000) && !policy.hold(start+150001));
    auto packet=std::make_unique<LiveFrame>();
    packet->pulse();
    for (LONG v:{0x31525856,0x32525856,0x33525856,0x34525856}) {
        packet->client_version=v;
        CHECK(!packet->negotiate(true,true));
    }
    packet->client_version=LiveFrame::openxr_version;
    packet->timing=2;
    CHECK(!packet->negotiate(true,true));
    packet->timing=1;
    CHECK(packet->negotiate(true,true));
    auto timing=std::make_unique<SessionTiming>();
    packet->rendered=policy.visible;
    packet->timestamp=start+20000;
    packet->times={start+22000,start+25000,start+26000,33000};
    timing->issued_pose(1,100);
    timing->received(*packet,start+31000,start+33000,131);
    timing->decide(policy,false,true,start+144532,256,LiveFrame::writing);
    timing->finish();
    const auto& row=timing->rows[0];
    CHECK(row.frame==77 && row.held && !row.gap && row.pose==144532 && row.coarse_pose==156);
    CHECK(row.to_scene==20000 && row.stage==2000 && row.queued==3000 && row.completion==1000 &&
          row.published==5000 && row.release==2000 && row.gpu_export==33000);
    timing->count=unsigned(std::size(timing->rows));
    timing->finish();
    CHECK(timing->dropped==1 && !timing->current.frame);
    using T=GpuTiming;
    CHECK(!T::supported(4,0,1) && !T::supported(4,65,1) && !T::supported(4,64,0));
    CHECK(T::delta({(1ull<<36)-5,1},{1,1},36,2)==12);
    CHECK(T::delta({UINT64_MAX-3,1},{4,1},64,.5f)==4);
    CHECK(!T::delta({1,1},{5,0},64,1) && !T::delta({7,1},{4,1},64,1));
    T timer{};
    CHECK(!timer.completed().ns[0]);
    static bool bad=false;
    timer.pool=reinterpret_cast<VkQueryPool>(uintptr_t{1});
    timer.count=4;
    timer.bits=64;
    timer.period=1;
    timer.read=[](VkDevice,VkQueryPool,uint32_t first,uint32_t n,size_t bytes,void* data,
                  VkDeviceSize stride,VkQueryResultFlags flags) {
        bad|=first!=0 || n!=4 || bytes!=4*sizeof(T::Point) || stride!=sizeof(T::Point) ||
            flags!=(VK_QUERY_RESULT_64_BIT|VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
        if (bad) return VK_NOT_READY;
        auto p=static_cast<T::Point*>(data);
        p[0]={3,1}; p[1]={8,1}; p[2]={18,1}; p[3]={88,0};
        return VK_SUCCESS;
    };
    const auto durations=timer.completed();
    CHECK(!bad && durations.ns[0]==5 && durations.ns[1]==10 && !durations.ns[2]);
    timer.read=[](VkDevice,VkQueryPool,uint32_t,uint32_t,size_t,void*,VkDeviceSize,VkQueryResultFlags) {
        return VK_NOT_READY;
    };
    CHECK(!timer.completed().ns[0]);
    return 0;
}

int main() {
    CHECK(parallel_recording_tests()==0);
    CHECK(clock_and_timestamp_tests()==0);
    CHECK(factory_frame_tests()==0);
    CHECK(present_marker_tests()==0);
    CHECK(factory_overlap_tests()==0);
    CHECK(viewport_receipt_tests()==0);
    CHECK(eye_transfer_tests()==0);
    CHECK(shared_transfer_tests()==0);
    CHECK(startup_tests() == 0);
    CHECK(tracking_tests() == 0);
    CHECK(gpu_mailbox_tests() == 0);
    CHECK(retirement_tests() == 0);
    CHECK(live_tests() == 0);
    CHECK(transfer_tests() == 0);
    CHECK(slate_tests() == 0);
    VkInstanceCreateInfo instance{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    const char* extensions[]{VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,
                             VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME};
    CHECK(!legacy_identity_enabled(instance));
    instance.ppEnabledExtensionNames = extensions;
    instance.enabledExtensionCount = 1;
    CHECK(!legacy_identity_enabled(instance));
    instance.ppEnabledExtensionNames = extensions + 1;
    CHECK(!legacy_identity_enabled(instance));
    instance.ppEnabledExtensionNames = extensions;
    instance.enabledExtensionCount = 2;
    CHECK(legacy_identity_enabled(instance));
    CHECK(!identity_query(0, VK_API_VERSION_1_2, false));
    CHECK(!identity_query(VK_API_VERSION_1_0, VK_API_VERSION_1_1, false));
    CHECK(!identity_query(VK_API_VERSION_1_1, VK_API_VERSION_1_0, false));
    CHECK(std::strcmp(identity_query(VK_API_VERSION_1_0, VK_API_VERSION_1_1, true),
                      "vkGetPhysicalDeviceProperties2KHR") == 0);
    CHECK(std::strcmp(identity_query(VK_API_VERSION_1_1, VK_API_VERSION_1_1, true),
                      "vkGetPhysicalDeviceProperties2") == 0);
    CHECK(std::strcmp(timeline_request(nullptr), "absent") == 0);
    VkPhysicalDeviceTimelineSemaphoreFeatures sem{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &sem};
    CHECK(std::strcmp(timeline_request(&features), "disabled") == 0);
    sem.timelineSemaphore = VK_TRUE;
    CHECK(std::strcmp(timeline_request(&features), "enabled") == 0);
    VkPhysicalDeviceVulkan12Features core{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    features.pNext = &core;
    CHECK(std::strcmp(timeline_request(&features), "disabled") == 0);
    core.timelineSemaphore = VK_TRUE;
    CHECK(std::strcmp(timeline_request(&features), "enabled") == 0);
    features.pNext = &features;
    CHECK(std::strcmp(timeline_request(&features), "unknown") == 0);

    auto names = std::make_unique<ImageNames>();
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.extent = {640, 480, 1};
    const auto* scene = ImageNames::classify("Eye1.SceneColor.aux");
    CHECK(scene && !ImageNames::classify(nullptr) && !ImageNames::classify("ShadowMaps"));
    CHECK(std::strcmp(ImageNames::classify("RenderingBackBufferArr"), "RenderingBackBuffer") == 0);
    CHECK(std::strcmp(ImageNames::classify("VulkanBackBuffer"), "VulkanBackBuffer") == 0);
    CHECK(std::strcmp(ImageNames::classify("BackBuffer"), "BackBuffer") == 0);
    CHECK(!names->name(55, scene));
    names->create(55, ci);
    auto* named = names->name(55, scene);
    CHECK(named && named->extent.width == 640 && named->id == 1);
    CHECK(!names->name(55, scene));
    CHECK(names->destroy(55) == 1);
    CHECK(!names->name(55, scene));
    names->create(55, ci);
    named = names->name(55, ImageNames::classify("SlateUI"));
    CHECK(named && named->id == 2 && std::strcmp(named->reported, "Slate") == 0);
    CHECK(names->destroy(55) == 2);
    ci.imageType = VK_IMAGE_TYPE_3D;
    names->create(55, ci);
    CHECK(!names->name(55, scene));
    ci.imageType = VK_IMAGE_TYPE_2D;
    for (uint32_t j = 2; j < ImageNames::limit; ++j) {
        names->create(55, ci);
        CHECK(names->name(55, scene));
        names->destroy(55);
    }
    names->create(55, ci);
    CHECK(!names->name(55, scene));

    DeviceProbe d{1}, other{2};
    const auto a = reinterpret_cast<VkSwapchainKHR>(uintptr_t{100});
    const auto b = reinterpret_cast<VkSwapchainKHR>(uintptr_t{101});
    const auto q = reinterpret_cast<VkQueue>(uintptr_t{20});
    const auto unknown = reinterpret_cast<VkQueue>(uintptr_t{21});
    const VkImage images[]{reinterpret_cast<VkImage>(uintptr_t{300}), reinterpret_cast<VkImage>(uintptr_t{301})};
    const uint32_t i = 1;
    const VkResult results[]{VK_SUCCESS, VK_ERROR_OUT_OF_DATE_KHR};
    CHECK(chain_result(VK_ERROR_OUT_OF_DATE_KHR, results, 0) == VK_SUCCESS);
    CHECK(chain_result(VK_ERROR_OUT_OF_DATE_KHR, results, 1) == VK_ERROR_OUT_OF_DATE_KHR);
    CHECK(chain_result(VK_ERROR_DEVICE_LOST, results, 0) == VK_ERROR_DEVICE_LOST);
    CHECK(chain_result(VK_ERROR_OUT_OF_HOST_MEMORY, results, 0) == VK_ERROR_OUT_OF_HOST_MEMORY);
    CHECK(chain_result(VK_SUBOPTIMAL_KHR, nullptr, 0) == VK_SUBOPTIMAL_KHR);
    CHECK(d.register_queue({q, 3, 1, 0}));
    CHECK(!d.register_queue({q, 3, 1, 0}));
    CHECK(!d.find(a) && !d.begin(q, a, 0).image);
    auto* first = d.create(a);
    CHECK(first && !first->images.retired());
    CHECK(!d.enumerate(a, VK_SUCCESS, 2, nullptr));
    CHECK(!d.enumerate(a, VK_INCOMPLETE, 1, images));
    CHECK(!d.label_wsi(300));
    CHECK(!first->images.count());
    CHECK(d.enumerate(a, VK_SUCCESS, 2, images));
    CHECK(!d.begin(q, a, i).image);
    CHECK(!first->images.acquire(2));
    CHECK(d.acquire(a, VK_TIMEOUT, &i) == Event::none);
    CHECK(d.acquire(a, VK_NOT_READY, nullptr) == Event::none);
    CHECK(!d.begin(q, a, i).image);
    CHECK(d.acquire(a, VK_SUCCESS, &i) == Event::none);
    d.release(a, 1, &i);
    CHECK(!d.begin(q, a, i).image);
    CHECK(d.acquire(a, VK_SUCCESS, &i) == Event::none);
    CHECK(d.enumerate(a, VK_SUCCESS, 2, images));
    CHECK(!d.label_wsi(0) && !d.label_wsi(555));
    const auto label = d.label_wsi(301);
    CHECK(label && label.device == d.id && label.generation == first->images.generation() && label.index == 1);
    CHECK(!d.label_wsi(301));
    auto pending = d.begin(q, a, i);
    CHECK(pending.image && pending.image.index == 1 && pending.image.image.value == 301);
    CHECK(pending.queue.family == 3 && pending.queue.index == 1);
    CHECK(!d.begin(q, a, i).image);
    CHECK(d.acquire(a, VK_SUCCESS, &i) == Event::none);
    CHECK(d.end(pending, VK_SUCCESS) == Event::first_match);
    CHECK(d.end(d.begin(q, a, i), VK_SUCCESS) == Event::none);
    CHECK(first->matched == 2 && first->observed == 2);
    CHECK(d.acquire(a, VK_SUCCESS, &i) == Event::none);
    CHECK(d.end(d.begin(unknown, a, i), VK_SUCCESS) == Event::unmatched);
    CHECK(first->matched == 2 && first->observed == 3);

    auto* foreign = other.create(a);
    CHECK(foreign && other.enumerate(a, VK_SUCCESS, 2, images));
    CHECK(!foreign->images.owns(pending.image));
    auto* second = d.create(b);
    CHECK(second && d.enumerate(b, VK_SUCCESS, 2, images));
    CHECK(!d.label_wsi(300)); // Ambiguous across two live chains on the same device.
    CHECK(!second->images.owns(pending.image));
    CHECK(d.acquire(b, VK_SUBOPTIMAL_KHR, &i) == Event::suboptimal);
    CHECK(d.end(d.begin(q, b, i), VK_SUBOPTIMAL_KHR) == Event::first_match);
    CHECK(d.acquire(b, VK_ERROR_OUT_OF_DATE_KHR, nullptr) == Event::retired);
    CHECK(d.label_wsi(300).generation == first->images.generation());
    CHECK(!d.begin(q, b, i).image);
    CHECK(first->images.owns(pending.image));

    d.retire(a); // Including a failed replacement.
    CHECK(!d.label_wsi(300));
    CHECK(!first->images.owns(pending.image));
    d.destroy(a);
    first = d.create(a);
    CHECK(first && d.enumerate(a, VK_SUCCESS, 2, images));
    CHECK(d.label_wsi(301).generation == first->images.generation());
    CHECK(!first->images.owns(pending.image));
    CHECK(d.end(pending, VK_SUCCESS) == Event::none && first->matched == 0);
    CHECK(d.acquire(a, VK_SUCCESS, &i) == Event::none);
    CHECK(d.end(d.begin(q, a, i), VK_ERROR_DEVICE_LOST) == Event::device_lost);
    CHECK(d.lost && first->images.retired() && !d.create(a));
    CHECK(!d.label_wsi(300));
    CHECK(!other.lost && !foreign->images.retired());

    const VkImage changed[]{images[1], images[0]};
    CHECK(!other.enumerate(a, VK_SUCCESS, 2, changed));
    CHECK(foreign->images.retired());
    CHECK(other.create(b));
    const VkImage duplicate[]{images[0], images[0]};
    CHECK(!other.enumerate(b, VK_SUCCESS, 2, duplicate));
    CHECK(other.find(b)->images.retired());
    other.destroy(b);
    CHECK(other.create(b));
    CHECK(!other.enumerate(b, VK_SUCCESS, 33, images));
    CHECK(other.find(b)->images.retired());

    DeviceProbe full{3};
    for (uintptr_t n = 1; n <= DeviceProbe::max_chains; ++n) {
        CHECK(full.create(reinterpret_cast<VkSwapchainKHR>(n)));
    }
    CHECK(!full.create(a) && !full.find(a));
    CHECK(!full.create(nullptr));
    return 0;
}
