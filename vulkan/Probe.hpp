#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <vulkan/vulkan.h>
#include <sdk/VulkanPresentation.hpp>

namespace uevr::vkprobe {
using sdk::vulkan::ImageId;
using sdk::vulkan::PresentationImage;
using sdk::vulkan::PresentationImages;

// On 1.0 the properties query and the ID structure both need an enabled
// instance extension. Never enable either on behalf of the application.
inline bool legacy_identity_enabled(const VkInstanceCreateInfo& info) noexcept {
    bool query{}, identity{};
    for (uint32_t i = 0; i < info.enabledExtensionCount; ++i) {
        const auto* name = info.ppEnabledExtensionNames[i];
        query |= std::strcmp(name, VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME) == 0;
        identity |= std::strcmp(name, VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME) == 0;
    }
    return query && identity;
}

inline const char* identity_query(uint32_t api, uint32_t physical_api, bool legacy_enabled) noexcept {
    if (api >= VK_API_VERSION_1_1 && physical_api >= VK_API_VERSION_1_1) {
        return "vkGetPhysicalDeviceProperties2";
    }
    return legacy_enabled ? "vkGetPhysicalDeviceProperties2KHR" : nullptr;
}

// A capable driver doesn't imply the application enabled timeline semaphores.
// Inspect only the creation chain, never any submitted work.
inline const char* timeline_request(const void* chain) noexcept {
    auto* item = static_cast<const VkBaseInStructure*>(chain);
    for (unsigned i = 0; item && i < 64; ++i, item = item->pNext) {
        if (item->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES) {
            return reinterpret_cast<const VkPhysicalDeviceTimelineSemaphoreFeatures*>(item)->timelineSemaphore
                ? "enabled" : "disabled";
        }
        if (item->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES) {
            return reinterpret_cast<const VkPhysicalDeviceVulkan12Features*>(item)->timelineSemaphore
                ? "enabled" : "disabled";
        }
    }
    return item ? "unknown" : "absent";
}

inline VkResult chain_result(VkResult overall, const VkResult* results, uint32_t i) noexcept {
    // These failures still enqueue the set of operations. Other chains can
    // succeed. On device loss / failed enqueue the outputs may not be valid.
    switch (overall) {
    case VK_SUCCESS:
    case VK_SUBOPTIMAL_KHR:
    case VK_ERROR_OUT_OF_DATE_KHR:
    case VK_ERROR_SURFACE_LOST_KHR:
#ifdef VK_EXT_full_screen_exclusive
    case VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT:
#endif
#ifdef VK_EXT_present_timing
    case VK_ERROR_PRESENT_TIMING_QUEUE_FULL_EXT:
#endif
        return results ? results[i] : overall;
    default:
        return overall;
    }
}

struct Queue {
    VkQueue handle{};
    uint32_t family{};
    uint32_t index{};
    VkDeviceQueueCreateFlags flags{};
};

struct Chain {
    VkSwapchainKHR handle{};
    PresentationImages images;
    uint64_t observed{};
    uint64_t matched{};
    bool warned{};
    bool suboptimal{};
    uint32_t labeled{};
    VkExtent2D transfer_extent{};
    VkFormat transfer_format{};
    VkColorSpaceKHR color_space{VK_COLOR_SPACE_MAX_ENUM_KHR};
};

struct Pending {
    VkSwapchainKHR handle{};
    PresentationImage image{};
    Queue queue{};
    uint64_t generation{};
};

enum class Event { none, first_match, unmatched, suboptimal, retired, device_lost };

// Bounded observation only. Running out of slots never changes the driver's
// result, modifies the game's create info or selects a different swapchain.
struct DeviceProbe {
    static constexpr size_t max_chains = 32;
    uint64_t id{};
    uint64_t serial{};
    std::array<Queue, 64> queues{};
    std::array<Chain, max_chains> chains{};
    bool lost{};

    bool register_queue(Queue value) noexcept {
        if (!value.handle || lost) {
            return false;
        }
        for (auto& entry : queues) {
            if (entry.handle == value.handle) {
                return false;
            }
            if (!entry.handle) {
                entry = value;
                return true;
            }
        }
        return false;
    }

    Chain* find(VkSwapchainKHR handle) noexcept {
        if (handle) {
            for (auto& entry : chains) {
                if (entry.handle == handle) {
                    return &entry;
                }
            }
        }
        return nullptr;
    }

    void retire(VkSwapchainKHR handle) noexcept {
        if (auto* entry = find(handle)) {
            entry->images.retire();
        }
    }

    Chain* create(VkSwapchainKHR handle) noexcept {
        if (!handle || lost || !id || serial == UINT64_MAX) {
            return nullptr;
        }
        if (auto* old = find(handle)) {
            old->images.retire();
            return nullptr;
        }
        for (auto& entry : chains) {
            if (!entry.handle) {
                entry = Chain{handle, PresentationImages{id, ++serial}};
                return &entry;
            }
        }
        return nullptr;
    }

    void destroy(VkSwapchainKHR handle) noexcept {
        if (auto* entry = find(handle)) {
            *entry = {};
        }
    }

    // WSI images aren't created by the application's vkCreateImage. Correlate
    // a debug label with a unique live enumeration, never with an acquire.
    PresentationImage label_wsi(uint64_t handle) noexcept {
        static_assert(PresentationImages::capacity <= 32);
        if (!handle || lost) {
            return {};
        }
        PresentationImage match{};
        Chain* owner{};
        for (auto& entry : chains) {
            if (!entry.handle || entry.images.retired()) {
                continue;
            }
            for (uint32_t i = 0; i < entry.images.count(); ++i) {
                PresentationImage image{id, entry.images.generation(), i, ImageId{handle}};
                if (entry.images.owns(image)) {
                    if (owner || (entry.labeled & (1u << i))) {
                        return {};
                    }
                    owner = &entry;
                    match = image;
                }
            }
        }
        if (owner) {
            owner->labeled |= 1u << match.index;
        }
        return match;
    }

    bool enumerate(VkSwapchainKHR handle, VkResult result, uint32_t count, const VkImage* raw) noexcept {
        // Count queries and partial enumerations are not complete image sets.
        if (!raw || result != VK_SUCCESS) {
            return false;
        }
        auto* entry = find(handle);
        if (!entry || lost) {
            return false;
        }
        if (!count || count > PresentationImages::capacity) {
            entry->images.retire();
            return false;
        }
        ImageId ids[PresentationImages::capacity];
        for (uint32_t i = 0; i < count; ++i) {
            ids[i] = ImageId{reinterpret_cast<uint64_t>(raw[i])};
        }
        return entry->images.enumerate(ids, count);
    }

    Event status(Chain* entry, VkResult result) noexcept {
        if (result == VK_ERROR_DEVICE_LOST && !lost) {
            lost = true;
            for (auto& chain : chains) {
                chain.images.retire();
            }
            return Event::device_lost;
        }
        if (!entry || lost || entry->images.retired()) {
            return Event::none;
        }
        if (result < 0) {
            entry->images.retire();
            return Event::retired;
        }
        if (result == VK_SUBOPTIMAL_KHR && !entry->suboptimal) {
            entry->suboptimal = true;
            return Event::suboptimal;
        }
        return Event::none;
    }

    Event acquire(VkSwapchainKHR handle, VkResult result, const uint32_t* index) noexcept {
        auto* entry = find(handle);
        auto event = status(entry, result);
        if (entry && index && (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR)) {
            entry->images.acquire(*index);
        }
        return event;
    }

    void release(VkSwapchainKHR handle, uint32_t count, const uint32_t* indices) noexcept {
        if (auto* entry = find(handle)) {
            for (uint32_t i = 0; i < count; ++i) {
                entry->images.take(indices[i]);
            }
        }
    }

    // Consume before forwarding: a different thread may reacquire the same
    // index as soon as the driver accepts this present.
    Pending begin(VkQueue queue, VkSwapchainKHR handle, uint32_t index) noexcept {
        auto* entry = find(handle);
        if (!entry || lost || entry->images.retired()) {
            return {};
        }
        Pending pending{handle, entry->images.take(index), {}, entry->images.generation()};
        for (auto& value : queues) {
            if (value.handle == queue) {
                pending.queue = value;
                break;
            }
        }
        return pending;
    }

    Event end(const Pending& pending, VkResult result) noexcept {
        auto* entry = find(pending.handle);
        if (!entry || entry->images.generation() != pending.generation || entry->images.retired()) {
            return status(nullptr, result);
        }
        ++entry->observed;
        auto event = status(entry, result);
        if (lost || (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR)) {
            return event;
        }
        if (pending.queue.handle && entry->images.owns(pending.image)) {
            if (++entry->matched == 1) {
                return Event::first_match;
            }
        } else if (!entry->warned) {
            entry->warned = true;
            return Event::unmatched;
        }
        return event;
    }
};
} // namespace uevr::vkprobe
