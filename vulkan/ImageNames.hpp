#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <vulkan/vulkan.h>

namespace uevr::vkprobe {
// Optional Development diagnostics, not a texture selector. A label alone
// cannot establish a final stereo source, valid memory, layout or queue owner.
struct ImageNames {
    struct Record {
        uint64_t handle{};
        uint64_t id{};
        VkExtent3D extent{};
        VkFormat format{};
        VkImageUsageFlags usage{};
        uint32_t layers{};
        VkSampleCountFlagBits samples{};
        const char* reported{};
        bool plain{};
        bool rendering_back_buffer{};
    };

    static constexpr uint32_t limit = 128;
    std::array<Record, 8192> records{};
    uint64_t serial{};
    uint64_t skipped{};
    uint32_t reported{};

    static const char* classify(const char* label) noexcept {
        if (label && *label) {
            for (auto name : {"RenderingBackBuffer", "VulkanBackBuffer",
                              "SceneColor", "SceneColour", "Slate", "BackBuffer", "Backbuffer",
                              "Viewport", "Stereo", "SceneCapture", "FinalColor", "EyeTexture"}) {
                if (std::strstr(label, name)) {
                    return name;
                }
            }
        }
        return nullptr;
    }

    // No growth, long linear searches or eviction of a live image on overflow.
    Record* slot(uint64_t handle, bool insert) noexcept {
        if (!handle) {
            return nullptr;
        }
        const size_t base = (handle * 11400714819323198485ull) >> 51;
        Record* empty{};
        for (size_t i = 0; i < 8; ++i) {
            auto& r = records[(base + i) % records.size()];
            if (r.handle == handle) {
                return &r;
            }
            if (insert && !r.handle && !empty) {
                empty = &r;
            }
        }
        return empty;
    }

    void create(uint64_t handle, const VkImageCreateInfo& info) noexcept {
        if (info.imageType != VK_IMAGE_TYPE_2D || reported >= limit) {
            return;
        }
        auto* r = slot(handle, true);
        if (!r || r->handle || serial == UINT64_MAX) {
            if (r) {
                *r = {};
            }
            ++skipped;
            return;
        }
        *r = Record{handle, ++serial, info.extent, info.format, info.usage, info.arrayLayers, info.samples};
        r->plain = info.tiling == VK_IMAGE_TILING_OPTIMAL && info.mipLevels == 1 &&
            info.sharingMode == VK_SHARING_MODE_EXCLUSIVE &&
            !(info.flags & (VK_IMAGE_CREATE_PROTECTED_BIT | VK_IMAGE_CREATE_SPARSE_BINDING_BIT |
                            VK_IMAGE_CREATE_DISJOINT_BIT | VK_IMAGE_CREATE_SPLIT_INSTANCE_BIND_REGIONS_BIT));
    }

    Record* name(uint64_t handle, const char* category) noexcept {
        if (category && reported < limit) {
            auto* r = slot(handle, false);
            if (r && !r->reported) {
                r->reported = category;
                ++reported;
                return r;
            }
        }
        return nullptr;
    }

    uint64_t destroy(uint64_t handle) noexcept {
        if (auto* r = slot(handle, false)) {
            const auto id = r->reported ? r->id : 0;
            *r = {};
            return id;
        }
        return 0;
    }
};
} // namespace uevr::vkprobe
