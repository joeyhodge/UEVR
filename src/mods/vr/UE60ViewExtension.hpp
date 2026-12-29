#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <sdk/UE6Contracts.hpp>

namespace uevr::ue60 {
struct FamilyEvidence { uint32_t frame{}; uintptr_t target{}, scene{}; };

template<class Read, class Polymorphic>
std::optional<FamilyEvidence> read_family(uintptr_t address, uint32_t frame_offset,
    sdk::ue6::ExtensionLayout layout, Read&& read, Polymorphic&& polymorphic)
{
    const auto pointer = [](uintptr_t p) { return p >= 0x10000 && p % 8 == 0; };
    if (!sdk::ue6::extension_frame_offset(layout, frame_offset) || !pointer(address) ||
        address > UINTPTR_MAX - frame_offset - sizeof(uint32_t)) { return {}; }
    std::array<uint8_t, 0x70> before{}, after{};
    if (!read(address, before.data(), before.size()) || !polymorphic(address)) { return {}; }
    uintptr_t views{}, target{};
    int32_t count{}, capacity{};
    uint32_t frame{};
    std::memcpy(&views, before.data() + sdk::ue6::family_views, 8);
    std::memcpy(&count, before.data() + 16, 4);
    std::memcpy(&capacity, before.data() + 20, 4);
    std::memcpy(&target, before.data() + sdk::ue6::family_render_target, 8);
    if (!pointer(views) || count < 1 || count > 8 || capacity < count || capacity > 16 ||
        !pointer(target) || !polymorphic(target) || !read(address + frame_offset, &frame, sizeof(frame)) ||
        frame < 10 || frame == UINT32_MAX) { return {}; }
    uintptr_t scene_owner{};
    uint32_t scene_offset{};
    for (const auto offset : sdk::ue6::family_scene_candidates) {
        uintptr_t scene{};
        std::memcpy(&scene, before.data() + offset, 8);
        if (pointer(scene) && polymorphic(scene)) {
            if (scene_owner) { return {}; }
            scene_owner = scene;
            scene_offset = offset;
        }
    }
    if (!scene_owner) { return {}; }
    if (layout == sdk::ue6::ExtensionLayout::december &&
        scene_offset != ((frame_offset & 0xff) == 0xa8 ? 0x60 : 0x68)) { return {}; }
    std::array<uintptr_t, 8> entries{};
    const size_t bytes = static_cast<size_t>(count) * sizeof(uintptr_t);
    if (views > UINTPTR_MAX - bytes || !read(views, entries.data(), bytes)) { return {}; }
    for (int32_t i{}; i < count; ++i) {
        uintptr_t family{};
        if (!pointer(entries[i]) || entries[i] > UINTPTR_MAX - 16 || !polymorphic(entries[i]) ||
            !read(entries[i] + 8, &family, sizeof(family)) || family != address) { return {}; }
    }
    // Discovery observes identities, not retained ownership. Discard racing
    // snapshots; do not turn a callback counter or RDG builder into a family.
    uint32_t after_frame{};
    if (!read(address, after.data(), after.size()) || before != after ||
        !read(address + frame_offset, &after_frame, sizeof(after_frame)) || after_frame != frame) { return {}; }
    return FamilyEvidence{frame, target, scene_owner};
}

template<class Read, class Polymorphic>
bool valid_family(uintptr_t address, uint32_t frame_offset, Read&& read, Polymorphic&& polymorphic) {
    return read_family(address, frame_offset, sdk::ue6::ExtensionLayout::november, read, polymorphic).has_value();
}

class DecemberFrameProof {
public:
    template<class Read>
    std::optional<uint32_t> observe(bool begin, Read&& read) {
        std::optional<uint32_t> candidate;
        bool ambiguous{};
        for (size_t i = 0; i < sdk::ue6::december_frame_offsets.size(); ++i) {
            const auto offset = sdk::ue6::december_frame_offsets[i];
            auto& pair = m_observations[i];
            auto& phase = pair[begin ? 0 : 1];
            if (const auto sample = read(offset); sample) {
                if (phase.latest.target != sample->target || phase.latest.scene != sample->scene ||
                    (sample->frame > phase.latest.frame && sample->frame - phase.latest.frame > 64)) {
                    phase = {};
                }
                phase.observations += phase.observations < 6;
                if (sample->frame > phase.latest.frame) {
                    phase.advances += phase.latest.frame && phase.advances < 2;
                    phase.latest = *sample;
                }
            } else {
                phase = {};
            }
            const auto& a = pair[0];
            const auto& b = pair[1];
            const auto delta = static_cast<int64_t>(a.latest.frame) - b.latest.frame;
            if (a.observations >= 6 && b.observations >= 6 && a.advances >= 2 && b.advances >= 2 &&
                a.latest.target == b.latest.target && a.latest.scene == b.latest.scene &&
                delta >= -3 && delta <= 3) {
                ambiguous |= candidate.has_value();
                candidate = offset;
            }
        }
        return ambiguous ? std::nullopt : candidate;
    }

private:
    struct Phase { FamilyEvidence latest{}; uint8_t observations{}, advances{}; };
    std::array<std::array<Phase, 2>, sdk::ue6::december_frame_offsets.size()> m_observations{};
};
} // namespace uevr::ue60
