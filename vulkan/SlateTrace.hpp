#pragma once

#include "Transfer.hpp"
#include <charconv>

namespace uevr::vkprobe {
// Development-only metadata. A debug label alone cannot authorize a copy.
// The simulator additionally needs matching view lifetimes, draws and WSI proof.
struct SlateTrace {
    enum class Kind { none, tone, slate, invalid };
    struct View {
        VkImageView handle{};
        uint64_t image{}, source{}, lifetime{};
        bool operator==(const View&) const = default;
    };
    struct Pass {
        Kind kind{};
        View view{};
        uint64_t ticket{};
        uint32_t eye{};
    };
    struct Recording {
        VkCommandBuffer command{};
        uint32_t depth{}, marker_depth{}, elements_depth{};
        Kind marker{};
        Pass pass{};
        VkExtent2D extent{};
        VkAttachmentLoadOp load{};
        uint32_t viewport{}, scissor{}, draws{};
        uint64_t frame{};
        bool displaced{};
    };
    struct Batch {
        std::array<Pass, 8> passes{};
        uint64_t frame{};
        bool ambiguous_frame{};
        uint64_t epoch{};
        uint32_t count{};
        bool invalid{};
    };
    struct Sequence {
        VkQueue queue{};
        View view{};
        bool slate{};
        uint32_t eyes{};
        uint64_t ticket{};
    } sequence;

    std::array<View, 2048> views{};
    std::array<Recording, 1024> recordings{};
    std::array<bool,1024> spilled{};
    bool retain_parallel{};
    uint64_t collisions{}, retained_eyes{}, retained_labels{}, exhausted{};
    uint64_t epoch{}, serial{}, copy_serial{}, copy_view{};
    uint64_t copy_ticket{};
    VkQueue tracking_queue{};
    uint64_t tracked_frame{}, copy_frame{};
    bool copy_pair{};
    uint64_t tone_scopes{}, slate_scopes{}, matches{}, last_generation{}, last_source{};
    uint64_t tone_labels{}, tone_attachments{}, slate_attachments{};
    unsigned reports{};

    View* lookup(VkImageView handle, bool insert = false) noexcept {
        if (!handle) return nullptr;
        const auto start = (reinterpret_cast<uint64_t>(handle) * 11400714819323198485ull) >> 53;
        View* vacant{};
        for (unsigned i = 0; i < 8; ++i) {
            auto& v = views[(start + i) % views.size()];
            if (v.handle == handle) return &v;
            if (!v.handle && !vacant) vacant = &v;
        }
        return insert ? vacant : nullptr;
    }

    void create(ImageNames& names, const VkImageViewCreateInfo& info, VkImageView handle) noexcept {
        const auto& sub = info.subresourceRange;
        auto* image = names.slot(reinterpret_cast<uint64_t>(info.image), false);
        if (auto* previous = lookup(handle)) *previous = {};
        if (!image || !image->plain || image->samples != VK_SAMPLE_COUNT_1_BIT || image->layers != 1 ||
            !(image->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) || !(image->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ||
            info.viewType != VK_IMAGE_VIEW_TYPE_2D || info.format != image->format || sub.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT ||
            sub.baseMipLevel || sub.baseArrayLayer || (sub.levelCount != 1 && sub.levelCount != VK_REMAINING_MIP_LEVELS) ||
            (sub.layerCount != 1 && sub.layerCount != VK_REMAINING_ARRAY_LAYERS) || serial == UINT64_MAX) return;
        if (auto* view = lookup(handle, true)) *view = {handle, image->handle, image->id, ++serial};
    }

    void destroy(VkImageView handle) noexcept {
        if (auto* v = lookup(handle)) *v = {};
    }

    static constexpr unsigned ways=8;
    static unsigned home(VkCommandBuffer cmd) noexcept {
        return unsigned((reinterpret_cast<uint64_t>(cmd)*11400714819323198485ull)>>54);
    }
    Recording& slot(VkCommandBuffer cmd) noexcept {
        const auto at=home(cmd);
        auto& direct=recordings[at];
        if (!retain_parallel || direct.command==cmd || !spilled[at]) return direct;
        for (unsigned i=1;i<ways;++i) {
            auto& other=recordings[(at+i)%recordings.size()];
            if (other.command==cmd) return other;
        }
        return direct; // All callers require exact command identity.
    }
    void begin(VkCommandBuffer cmd, VkCommandBufferUsageFlags flags) noexcept {
        const bool single=flags==VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        const auto at=home(cmd);
        auto& direct=recordings[at];
        if (!retain_parallel || direct.command==cmd || (!direct.command && !spilled[at])) {
            direct=single ? Recording{cmd} : Recording{};
            return;
        }
        // Parallel translation can begin another recording between the
        // eye's last draw and its submit. Never replace a different live
        // handle or resurrect a re-recorded one after a slot becomes free.
        Recording* free{};
        for (unsigned i=0;i<ways;++i) {
            auto& r=recordings[(at+i)%recordings.size()];
            if (r.command==cmd) { r=single ? Recording{cmd} : Recording{}; return; }
            if (!r.command && !free) free=&r;
            if (r.command && home(r.command)==at && !r.displaced) {
                ++collisions;
                r.displaced=true;
            }
        }
        if (!single) return;
        if (free) {
            if (free!=&direct) spilled[at]=true;
            *free=Recording{cmd};
        }
        else ++exhausted;
    }
    void push(VkCommandBuffer cmd, const char* name) noexcept {
        const bool tone = name && (!std::strcmp(name, "Tonemap") || !std::strncmp(name, "Tonemap ", 8));
        if (tone) ++tone_labels;
        auto& r = slot(cmd);
        if (r.command != cmd) return;
        if (r.depth >= 128) { r = {}; return; }
        ++r.depth;
        if (!name) return;
        if (tracking_queue && !std::strncmp(name, "Frame ", 6)) {
            const auto* end = name + std::strlen(name);
            uint64_t frame{};
            const auto result = std::from_chars(name + 6, end, frame);
            r.frame = result.ec == std::errc{} && result.ptr == end && frame &&
                frame <= INT32_MAX && !r.frame && r.pass.kind == Kind::none ? frame : UINT64_MAX;
        }
        Kind kind{};
        if (tone) kind = Kind::tone;
        if (r.marker == Kind::slate && !std::strcmp(name, "ElementBatch")) r.elements_depth = r.depth;
        if (!std::strcmp(name, "SlateUI") || !std::strncmp(name, "SlateUI Title = ", 16)) kind = Kind::slate;
        if (kind == Kind::none) return;
        if (r.marker_depth) { r = {}; return; }
        r.marker_depth = r.depth;
        r.marker = kind;
    }
    void pop(VkCommandBuffer cmd) noexcept {
        auto& r = slot(cmd);
        if (r.command != cmd || !r.depth) return;
        if (r.depth == r.elements_depth) r.elements_depth = 0;
        if (r.depth-- == r.marker_depth) {
            r.marker_depth = 0;
            r.marker = Kind::none;
        }
    }

    void rendering(ImageNames& names, VkCommandBuffer cmd, const VkRenderingInfo& info) noexcept {
        auto& r = slot(cmd);
        if (r.command != cmd || r.marker == Kind::none) return;
        // DrawDebugCanvas can open another rendering scope in the same SlateUI label.
        if (r.marker == Kind::slate && !r.elements_depth) return;
        if (r.marker == Kind::tone) ++tone_scopes;
        else ++slate_scopes;
        // Reject combined, secondary, partial, cleared UI or resolved scopes.
        const bool duplicate = r.pass.kind != Kind::none;
        r.pass = {Kind::invalid};
        if (duplicate || info.flags || info.pNext || info.viewMask || info.layerCount != 1 ||
            info.renderArea.offset.x || info.renderArea.offset.y || !info.colorAttachmentCount ||
            !info.pColorAttachments || (r.marker == Kind::slate && info.colorAttachmentCount != 1)) return;
        const auto& color = info.pColorAttachments[0];
        if (color.pNext || color.imageLayout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL ||
            color.resolveMode != VK_RESOLVE_MODE_NONE || color.storeOp != VK_ATTACHMENT_STORE_OP_STORE ||
            (r.marker == Kind::slate && color.loadOp != VK_ATTACHMENT_LOAD_OP_LOAD)) return;
        auto* v = lookup(color.imageView);
        auto* image = v ? names.slot(v->image, false) : nullptr;
        if (!image || image->id != v->source || !image->rendering_back_buffer ||
            image->extent.width != info.renderArea.extent.width || image->extent.height != info.renderArea.extent.height) return;
        r.pass = {r.marker, *v};
        r.extent = info.renderArea.extent;
        r.load = color.loadOp;
        if (r.marker == Kind::tone) ++tone_attachments;
        else ++slate_attachments;
    }

    // Emulation control only: two full-height, non-overlapping half-width
    // viewport/scissor pairs, each used by one indexed tonemap triangle.
    static uint32_t half(VkExtent2D e, float x, float y, float w, float h) noexcept {
        if (!e.width || !e.height || e.width % 2 || w != float(e.width / 2) ||
            !((y == 0 && h == float(e.height)) || (y == float(e.height) && h == -float(e.height)))) return 0;
        return x == 0 ? 1 : (x == w ? 2 : 0);
    }
    void viewport(VkCommandBuffer cmd, const VkViewport* v) noexcept {
        auto& r = slot(cmd);
        if (r.command == cmd && r.marker == Kind::tone)
            r.viewport = v ? half(r.extent, v->x, v->y, v->width, v->height) : 0;
    }
    void scissor(VkCommandBuffer cmd, const VkRect2D* v) noexcept {
        auto& r = slot(cmd);
        if (r.command == cmd && r.marker == Kind::tone)
            r.scissor = v ? half(r.extent, float(v->offset.x), float(v->offset.y), float(v->extent.width), float(v->extent.height)) : 0;
    }
    void indexed(VkCommandBuffer cmd, uint32_t indices, uint32_t instances) noexcept {
        auto& r = slot(cmd);
        if (r.command != cmd || r.marker != Kind::tone || r.pass.kind != Kind::tone) return;
        const bool load = r.viewport == 1 ? (r.load == VK_ATTACHMENT_LOAD_OP_CLEAR || r.load == VK_ATTACHMENT_LOAD_OP_DONT_CARE)
                                          : r.load == VK_ATTACHMENT_LOAD_OP_LOAD;
        r.pass.eye = ++r.draws == 1 && indices == 3 && instances == 1 && load && r.viewport == r.scissor ? r.viewport : 0;
    }

    // Command buffers can be translated in parallel. Reconstruct only their
    // order within successful direct submits, never the recording timestamps.
    Batch collect(uint32_t count, const VkSubmitInfo* submits, VkCommandBuffer copy) noexcept {
        Batch b{};
        b.epoch = epoch;
        if (count > 64 || (count && !submits)) { b.invalid = true; return b; }
        bool seen_copy{};
        for (uint32_t i = 0; i < count; ++i) {
            const auto& s = submits[i];
            if (s.commandBufferCount > 1024 || (s.commandBufferCount && !s.pCommandBuffers)) {
                b.invalid = true;
                break;
            }
            for (uint32_t j = 0; j < s.commandBufferCount; ++j) {
                const auto cmd = s.pCommandBuffers[j];
                auto& r = slot(cmd);
                seen_copy |= cmd == copy;
                if (r.command != cmd) continue;
                if (r.displaced) {
                    retained_eyes+=r.pass.kind==Kind::tone && r.pass.eye;
                    retained_labels+=r.frame && r.frame!=UINT64_MAX;
                }
                if (r.frame) {
                    if (r.frame == UINT64_MAX || b.frame || b.count || seen_copy) b.ambiguous_frame = true;
                    b.frame = r.frame;
                }
                if (r.pass.kind != Kind::none) {
                    if (seen_copy || b.count == b.passes.size()) b.invalid = true;
                    else b.passes[b.count++] = r.pass;
                }
                r = {};
            }
        }
        return b;
    }

    void submitted(VkQueue queue, const Batch& batch, const Transfer::Flight& copy, VkResult result) noexcept {
        if (batch.invalid || batch.epoch != epoch || result != VK_SUCCESS) {
            reset();
            return;
        }
        // A parallel compute queue can carry an identical Frame N label.
        // Only the proven graphics queue may associate a pose with a copy.
        if (tracking_queue && queue == tracking_queue) {
            if (batch.ambiguous_frame || (batch.frame && (tracked_frame || sequence.view.handle)))
                tracked_frame = UINT64_MAX;
            else if (batch.frame) tracked_frame = batch.frame;
        }
        for (uint32_t i = 0; i < batch.count; ++i) {
            const auto& pass = batch.passes[i];
            const auto* v = lookup(pass.view.handle);
            if (pass.kind == Kind::invalid || !v || *v != pass.view) sequence = {};
            else if (pass.kind == Kind::tone) {
                const bool right = sequence.eyes == 1 && sequence.queue == queue && sequence.view == *v &&
                                   !sequence.slate && pass.eye == 2;
                sequence = {queue, *v, false, right ? 3u : (pass.eye == 1 ? 1u : 0u)};
            } else if (!sequence.slate && sequence.queue == queue && sequence.view == *v) {
                sequence.slate = true;
                sequence.ticket = pass.ticket;
            }
            else sequence = {};
        }
        if (copy.queue) {
            const auto& p = copy.proof;
            const auto* v = lookup(sequence.view.handle);
            if (copy.queue == queue && sequence.queue == queue && sequence.slate && v && *v == sequence.view &&
                p && p.named && !p.blit && p.source == v->source && p.handle == v->image) {
                copy_view = v->lifetime;
                copy_serial = copy.serial;
                copy_pair = sequence.eyes == 3;
                copy_ticket = sequence.ticket;
                copy_frame = tracked_frame == UINT64_MAX ? 0 : tracked_frame;
            } else {
                reset();
            }
            sequence = {};
        }
    }

    void reset() noexcept {
        sequence = {};
        copy_serial = copy_view = copy_ticket = tracked_frame = copy_frame = 0;
        copy_pair = false;
    }
    void chain_change() noexcept {
        ++epoch;
        reset();
        recordings.fill({});
        spilled.fill(false);
    }
    uint64_t consume(uint64_t flight) noexcept {
        const auto matched = flight && flight == copy_serial ? copy_view : 0;
        reset();
        return matched;
    }
};
} // namespace uevr::vkprobe
