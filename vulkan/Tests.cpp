#include "Probe.hpp"
#include "ImageNames.hpp"
#include <cstdio>
#include <cstdlib>
#include <memory>

using namespace uevr::vkprobe;
#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "Line %d: %s\n", __LINE__, #expr); return 1; } } while (false)

int main() {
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
