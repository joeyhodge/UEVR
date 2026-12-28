#include "Probe.hpp"
#include "ImageNames.hpp"
#include "Readback.hpp"
#include "SlateTrace.hpp"
#include <cstdio>
#include <cstdlib>
#include <memory>

using namespace uevr::vkprobe;
#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "Line %d: %s\n", __LINE__, #expr); return 1; } } while (false)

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

int main() {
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
