#pragma once
#include "TransferPlan.hpp"

namespace uevr::vkprobe {
// For isolated eye sources. No engine pointers or previous-frame images.
// The producer must supply the identities from the actual renderer
// transaction, not derive the eye from WSI, present parity or dimensions.
struct EyeTransfer {
    // A viewport/capture pair has a double-wide main target but only its
    // left half is valid. The right eye must come from the separate image.
    enum class Source { separate, sequential, viewport_capture };
    struct Stamp {
        Source source{};
        uint64_t generation{}, transaction{}, world_tick{}, pose{};
        constexpr bool operator==(const Stamp&) const noexcept = default;
        constexpr bool valid() const noexcept {
            return (source==Source::separate || source==Source::sequential || source==Source::viewport_capture) &&
                   generation && transaction && world_tick && pose;
        }
    };
    struct Origin {
        VkImage image{};
        uint64_t lifetime{}, draw{};
        bool operator==(const Origin&) const noexcept = default;
    };
    struct Sample {
        Stamp stamp{};
        unsigned eye{};
        Origin origin{};
        VkFormat format{};
        uint32_t width{}, height{};
        VkImageLayout layout{};
        VkImageUsageFlags usage{};
    };
    enum class State { none, left, right, complete };
    State state{};
    TransferPlan plan{};
    Stamp expected{};
    Origin origins[2]{};
    VkBuffer output{};
    uint64_t last{};

    bool begin(TransferPlan target, Stamp stamp, Origin a, Origin b) noexcept {
        const bool idle=state==State::none;
        state=State::none;
        if (!idle || !target.valid() || !stamp.valid() || stamp.transaction<=last ||
            !a.image || !b.image || !a.lifetime || !b.lifetime || !a.draw || !b.draw) return false;
        if (stamp.source!=Source::sequential) {
            if (a.image==b.image || a.draw!=b.draw) return false;
        } else if (a.draw>=b.draw || (a.image==b.image && a.lifetime!=b.lifetime)) return false;
        plan=target;
        expected=stamp;
        last=stamp.transaction;
        origins[0]=a;
        origins[1]=b;
        state=State::left;
        return true;
    }

    // Call at the end of each verified eye draw, while its image is
    // transfer-readable. The first image may be reused for the next draw.
    bool record(const Sample& sample, VkCommandBuffer command, VkBuffer destination,
                PFN_vkCmdCopyImageToBuffer copy) noexcept {
        const auto index=state==State::left ? 0u : state==State::right ? 1u : 2u;
        state=State::none;
        const bool viewport=index==0 && expected.source==Source::viewport_capture;
        if (index>1 || !command || !destination || (index && destination!=output) || !copy || sample.eye!=index ||
            sample.stamp!=expected || sample.origin!=origins[index] ||
            sample.format!=plan.scene.format || sample.width!=(viewport ? plan.scene.width : plan.scene.width/2) ||
            sample.height!=plan.scene.height || sample.layout!=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL ||
            !(sample.usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) return false;
        output=destination;
        const auto region=plan.region(index);
        copy(command,sample.origin.image,sample.layout,destination,1,&region);
        state=index ? State::complete : State::right;
        return true;
    }

    // Completing the pair allows the producer to submit it. Publishing
    // still requires the producer fence and exclusive consumer ownership.
    bool finish(Stamp current) noexcept {
        const bool ok=state==State::complete && current==expected;
        state=State::none;
        return ok;
    }
};
} // namespace uevr::vkprobe
