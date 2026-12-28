#pragma once

#include "Transfer.hpp"

namespace uevr::vkprobe {
// Development-only metadata. Relate labeled dynamic rendering scopes to the
// actual presentation source. Never use this observation to authorize a copy.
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
    };
    struct Recording {
        VkCommandBuffer command{};
        uint32_t depth{}, marker_depth{}, elements_depth{};
        Kind marker{};
        Pass pass{};
    };
    struct Batch {
        std::array<Pass, 8> passes{};
        uint64_t epoch{};
        uint32_t count{};
        bool invalid{};
    };
    struct Sequence {
        VkQueue queue{};
        View view{};
        bool slate{};
    } sequence;

    std::array<View, 2048> views{};
    std::array<Recording, 1024> recordings{};
    uint64_t epoch{}, serial{}, copy_serial{}, copy_view{};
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

    Recording& slot(VkCommandBuffer cmd) noexcept {
        return recordings[(reinterpret_cast<uint64_t>(cmd) * 11400714819323198485ull) >> 54];
    }
    void begin(VkCommandBuffer cmd, VkCommandBufferUsageFlags flags) noexcept {
        slot(cmd) = flags == VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT ? Recording{cmd} : Recording{};
    }
    void push(VkCommandBuffer cmd, const char* name) noexcept {
        const bool tone = name && (!std::strcmp(name, "Tonemap") || !std::strncmp(name, "Tonemap ", 8));
        if (tone) ++tone_labels;
        auto& r = slot(cmd);
        if (r.command != cmd) return;
        if (r.depth >= 128) { r = {}; return; }
        ++r.depth;
        if (!name) return;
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
        if (r.marker == Kind::tone) ++tone_attachments;
        else ++slate_attachments;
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
        for (uint32_t i = 0; i < batch.count; ++i) {
            const auto& pass = batch.passes[i];
            const auto* v = lookup(pass.view.handle);
            if (pass.kind == Kind::invalid || !v || *v != pass.view) sequence = {};
            else if (pass.kind == Kind::tone) sequence = {queue, *v};
            else if (!sequence.slate && sequence.queue == queue && sequence.view == *v) sequence.slate = true;
            else sequence = {};
        }
        if (copy.queue) {
            const auto& p = copy.proof;
            const auto* v = lookup(sequence.view.handle);
            if (copy.queue == queue && sequence.queue == queue && sequence.slate && v && *v == sequence.view &&
                p && p.named && !p.blit && p.source == v->source && p.handle == v->image) {
                copy_view = v->lifetime;
                copy_serial = copy.serial;
            } else {
                copy_view = copy_serial = 0;
            }
            sequence = {};
        }
    }

    void reset() noexcept { sequence = {}; copy_serial = copy_view = 0; }
    void chain_change() noexcept {
        ++epoch;
        reset();
        recordings.fill({});
    }
    uint64_t consume(uint64_t flight) noexcept {
        const auto matched = flight && flight == copy_serial ? copy_view : 0;
        reset();
        return matched;
    }
};
} // namespace uevr::vkprobe
