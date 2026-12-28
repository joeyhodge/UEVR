#pragma once

#include "Probe.hpp"
#include "ImageNames.hpp"
#include "Frame.hpp"
#include <type_traits>

namespace uevr::vkprobe {
// A diagnostic for the delayed-acquire path, not a general-purpose resource
// tracker. Follow one direct copy and one submit at a time; never infer an
// image from size, label, frame count, or a previous successful presentation.
struct Transfer {
    struct Proof {
        VkSwapchainKHR chain{};
        uint64_t generation{}, source{}, handle{};
        uint32_t index{};
        VkExtent2D extent{};
        VkFormat format{};
        bool blit{}, named{}, snapshot{};
        explicit operator bool() const noexcept { return source != 0; }
    };

    struct Flight {
        Proof proof{};
        VkSemaphore acquired{};
        VkCommandBuffer command{};
        VkQueue queue{};
        std::array<VkSemaphore, 8> signals{};
        uint32_t count{};
        uint64_t serial{};
    } flight;

    struct Stats {
        uint64_t acquired{}, recorded{}, submitted{}, presented{}, linked{};
        uint64_t last_source{}, last_generation{};
        bool named_copy{};
        uint64_t rejected_waits{};
        VkPipelineStageFlags last_rejected_mask{};
    } stats;

    uint64_t serial{};
    uint64_t after{};
    bool attempted{};
    uint32_t reports{};
    bool changed{};
    std::array<VkCommandBuffer, 512> one_time{};

    static bool eligible(const VkSwapchainCreateInfoKHR& c) noexcept {
        return !c.flags && c.imageArrayLayers == 1 && c.imageExtent.width && c.imageExtent.height &&
            c.imageExtent.width <= 4096 && c.imageExtent.height <= 4096 && FrameHeader::supported(c.imageFormat) &&
            c.imageSharingMode == VK_SHARING_MODE_EXCLUSIVE && (c.imageUsage & VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    }

    void acquire(DeviceProbe& probe, VkSwapchainKHR chain, uint32_t index, VkSemaphore semaphore) noexcept {
        flight = {};
        auto* c = probe.find(chain);
        if (!c || !semaphore || probe.lost || c->suboptimal || c->images.retired() || index >= c->images.count() ||
            !c->transfer_extent.width || serial == UINT64_MAX) {
            return;
        }
        for (const auto& entry : probe.chains) {
            if (entry.handle && &entry != c && !entry.images.retired()) {
                return;
            }
        }
        ++stats.acquired;
        flight.serial = ++serial;
        flight.proof = {chain, c->images.generation(), 0, 0, index, c->transfer_extent, c->transfer_format};
        flight.acquired = semaphore;
    }

    // Collisions only discard candidates. Re-recording a command invalidates
    // its pending observation even if its dispatchable handle was recycled.
    VkCommandBuffer& slot(VkCommandBuffer command) noexcept {
        return one_time[(reinterpret_cast<uint64_t>(command) * 11400714819323198485ull) >> 55];
    }
    void begin(VkCommandBuffer command, VkCommandBufferUsageFlags flags) noexcept {
        if (flight.command == command && !flight.queue) {
            flight = {};
        }
        slot(command) = (flags == VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT) ? command : VK_NULL_HANDLE;
    }

    static bool base(const VkImageSubresourceLayers& sub) noexcept {
        return sub.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT && sub.mipLevel == 0 &&
            sub.baseArrayLayer == 0 && sub.layerCount == 1;
    }
    static bool zero(VkOffset3D o) noexcept { return !o.x && !o.y && !o.z; }
    static bool full(const VkImageCopy& r, VkExtent3D src, VkExtent2D dst) noexcept {
        return zero(r.srcOffset) && zero(r.dstOffset) && r.extent.depth == 1 &&
            r.extent.width == src.width && r.extent.height == src.height &&
            src.width == dst.width && src.height == dst.height;
    }
    static bool full(const VkImageBlit& r, VkExtent3D src, VkExtent2D dst) noexcept {
        return zero(r.srcOffsets[0]) && zero(r.dstOffsets[0]) &&
            r.srcOffsets[1].x == int32_t(src.width) && r.srcOffsets[1].y == int32_t(src.height) &&
            r.srcOffsets[1].z == 1 && r.dstOffsets[1].x == int32_t(dst.width) &&
            r.dstOffsets[1].y == int32_t(dst.height) && r.dstOffsets[1].z == 1;
    }

    template<class Region>
    bool copy(DeviceProbe& probe, ImageNames& names, VkCommandBuffer cmd, VkImage src, VkImageLayout sl,
              VkImage dst, VkImageLayout dl, uint32_t count, const Region* region) noexcept {
        auto& p = flight.proof;
        if (!p.chain || probe.lost) return false;
        auto* c = probe.find(p.chain);
        if (!c || c->suboptimal || !c->images.owns({probe.id, p.generation, p.index, ImageId{reinterpret_cast<uint64_t>(dst)}})) {
            return false;
        }
        for (const auto& other : probe.chains) {
            if (other.handle && &other != c && !other.images.retired()) {
                flight = {};
                return false;
            }
        }
        const auto handle = reinterpret_cast<uint64_t>(src);
        const auto* image = names.slot(handle, false);
        if (flight.command || !cmd || slot(cmd) != cmd || src == dst || !image || !image->plain ||
            image->format != p.format || image->samples != VK_SAMPLE_COUNT_1_BIT || image->layers != 1 ||
            !(image->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) || image->extent.depth != 1 ||
            !image->extent.width || !image->extent.height || image->extent.width > 4096 || image->extent.height > 4096 ||
            sl != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL || dl != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL ||
            count != 1 || !region || !base(region->srcSubresource) || !base(region->dstSubresource) ||
            !full(*region, image->extent, p.extent)) {
            flight = {};
            return false;
        }
        ++stats.recorded;
        p.source = image->id;
        p.handle = handle;
        p.named = image->rendering_back_buffer;
        p.blit = std::is_same_v<Region, VkImageBlit>;
        p.extent = {image->extent.width, image->extent.height};
        flight.command = cmd;
        return true;
    }

    bool arm() noexcept {
        const auto& p = flight.proof;
        if (!after || attempted || !p || p.blit || !p.named || !stats.named_copy ||
            stats.linked < after || stats.last_generation != p.generation || stats.last_source != p.source) {
            return false;
        }
        attempted = true;
        return true;
    }

    // Snapshot the submit description before forwarding. Only a direct submit
    // waiting at the transfer stage and signaling the present wait qualifies.
    Flight submit(VkQueue queue, uint32_t count, const VkSubmitInfo* submits) noexcept {
        if (!flight.command || flight.queue || !queue || !count) return {};
        if (!submits || count > 64) {
            flight = {};
            return {};
        }
        Flight found{};
        for (uint32_t i = 0; i < count; ++i) {
            const auto& s = submits[i];
            if (s.commandBufferCount > 1024 || (s.commandBufferCount && !s.pCommandBuffers)) {
                flight = {};
                return {};
            }
            for (uint32_t j = 0; j < s.commandBufferCount; ++j) {
                if (s.pCommandBuffers[j] != flight.command) continue;
                if (found.queue || !s.pSignalSemaphores || !s.pWaitSemaphores || !s.pWaitDstStageMask ||
                    !s.signalSemaphoreCount || s.signalSemaphoreCount > found.signals.size() ||
                    !s.waitSemaphoreCount || s.waitSemaphoreCount > 64) {
                    flight = {};
                    return {};
                }
                VkPipelineStageFlags stages{};
                for (uint32_t k = 0; k < s.waitSemaphoreCount; ++k) {
                    if (s.pWaitSemaphores[k] == flight.acquired) stages |= s.pWaitDstStageMask[k];
                }
                if (!(stages & (VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_ALL_COMMANDS_BIT))) {
                    ++stats.rejected_waits;
                    stats.last_rejected_mask=stages;
                    flight = {};
                    return {};
                }
                found = flight;
                found.queue = queue;
                found.count = s.signalSemaphoreCount;
                for (uint32_t k = 0; k < found.count; ++k) found.signals[k] = s.pSignalSemaphores[k];
            }
        }
        return found;
    }

    void submitted(const Flight& f, VkResult r) noexcept {
        if (!f.queue || !flight.command || flight.serial != f.serial) return;
        if (r != VK_SUCCESS) {
            flight = {};
            return;
        }
        flight = f;
        ++stats.submitted;
    }

    Proof consume(const Pending& pending, const ImageNames::Record* live, VkSemaphore wait) noexcept {
        auto f = flight;
        flight = {};
        const auto& p = f.proof;
        if (!p || !f.queue || !wait || !live || live->handle != p.handle || live->id != p.source ||
            !pending.image || pending.handle != p.chain || pending.queue.handle != f.queue || pending.queue.flags ||
            pending.image.generation != p.generation || pending.image.index != p.index) return {};
        for (uint32_t i = 0; i < f.count; ++i) {
            if (wait == f.signals[i]) {
                ++stats.presented;
                return p;
            }
        }
        return {};
    }

    bool finish(DeviceProbe& probe, const Proof& p, VkResult result) noexcept {
        auto* c = probe.find(p.chain);
        if (!p || result != VK_SUCCESS || probe.lost || !c || c->suboptimal || c->images.retired() ||
            p.generation != c->images.generation()) return false;
        changed = reports < 32 && (p.generation != stats.last_generation || p.source != stats.last_source);
        if (changed) ++reports;
        ++stats.linked;
        stats.last_generation = p.generation;
        stats.last_source = p.source;
        stats.named_copy = p.named && !p.blit;
        return true;
    }
};
} // namespace uevr::vkprobe
