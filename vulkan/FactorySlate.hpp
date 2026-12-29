#pragma once

#include "ClassicTrace.hpp"
#include "Transfer.hpp"

namespace uevr::vkprobe {
// Epic 588266 simulator fixture, not a generic eye or shader classifier.
// Capture a single packed surface after its last scene pass, never an
// individual R rectangle. Keep the generic duplicate-eye rejection intact.
struct FactorySlate {
    enum class Layout { unknown, menu, hud };
    static bool source(const ImageNames::Record* r,uint64_t id,const FrameHeader& header) noexcept {
        constexpr auto usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        return r && id && r->id==id && r->handle && r->plain && r->layers==1 &&
            r->samples==VK_SAMPLE_COUNT_1_BIT && r->format==header.format &&
            r->extent.width==header.width && r->extent.height==header.height && r->extent.depth==1 &&
            (r->usage&usage)==usage && !(r->usage&VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT);
    }
    static bool scene_end(const ClassicTrace::Dynamic& d,const ClassicTrace::Pass& p,Layout layout,
                          bool split=false) noexcept {
        const bool game=layout==Layout::hud;
        const bool together=game && split && d.used==2;
        if (layout==Layout::unknown || d.overflow || d.used!=(game && !together ? 1u : 2u) ||
            p.fb.count!=1 || !p.fb.target.image || p.fb.target.wsi ||
            !p.fb.target.source || p.fb.target.format!=VK_FORMAT_A2B10G10R10_UNORM_PACK32 || !p.fb.target.lifetime ||
            p.fb.target.slice!='0' || !p.cmd || !p.pipeline || p.paired_scissors!=2 ||
            ClassicTrace::area(p)!='F') return false;
        const auto& a=d.events[0];
        const auto& last=d.events[d.used-1];
        if (!a.pipeline || !a.lifetime || !a.indices || a.vertices!='F' ||
            last.pipeline!=p.pipeline || last.lifetime!=p.fb.target.lifetime) return false;
        if (!game && (a.pipeline==last.pipeline || a.lifetime==last.lifetime ||
            a.indices!=last.indices || last.vertices!='p')) return false;
        // Epic can batch both singleton families on the same command.
        // Require clear-left/load-right on one view, not two right filters.
        if (together && (a.pipeline!=last.pipeline || a.lifetime!=last.lifetime ||
            a.indices!=last.indices || last.vertices!='F' || !a.render_pass ||
            !last.render_pass || a.render_pass==last.render_pass)) return false;
        for (unsigned i=0;i<d.used;++i) {
            const auto* e=&d.events[i];
            const bool left=together && !i;
            const unsigned eye=left ? 1u : 2u;
            if (e->copy || e->ticket || e->source!=p.fb.target.source || e->command!=p.cmd ||
                e->draws!=eye || e->triangles!=eye || e->indexed!=1 || e->draw_count!=1 ||
                e->shape!='T' || e->compositing!='W' || e->attachment!=(left ? 'C' : 'L') ||
                e->slice!='0' || e->area!='F' || e->slate!='.') return false;
        }
        return true;
    }

    // The presentation must independently corroborate the two recorded
    // events, including L, both R passes, widget batches, backdrop effects
    // and the original application copy. Do not accept partial sequences.
    static bool menu(const ClassicTrace::Sequence& s) noexcept {
        const unsigned n=s.pass_count;
        if (!s.source || !s.queue || s.incomplete || !s.copied || s.mixed_frames ||
            (s.scene_ticket && s.scene_position!=3) ||
            s.repeated!=2 || s.halves!=3 || n<4 || n>=24 || s.used!=n+1 ||
            std::strncmp(s.order,"LRRF",4) || s.order[n]!='C' ||
            std::strncmp(s.commands,"ABBC",4) || std::strncmp(s.pipelines,"ABA",3) ||
            std::strncmp(s.vertices,"pFp",3) || std::strncmp(s.counts,"111",3) ||
            std::strncmp(s.streams,"AAAB",4) || std::strncmp(s.shapes,"TTTI",4) ||
            std::strncmp(s.compositing,"WWW",3) || std::strncmp(s.slate,"...S",4)) return false;
        for (unsigned i=0;i<n;++i) {
            if (s.slices[i]!='0' || s.areas[i]!='F' || s.views[i]!=(i==1?'B':'A') ||
                s.loads[i]!=(i?'L':'C')) return false;
            if (i<3) continue;
            if (s.commands[i]<'C' || s.commands[i]>=s.commands[n]) return false;
            if (s.slate[i]=='S') {
                if (s.order[i]!='F' || s.shapes[i]!='I' ||
                    (s.compositing[i]!='A' && s.compositing[i]!='P' && s.compositing[i]!='B')) return false;
            } else if (s.slate[i]!='.' || s.vertices[i]!='F' || s.shapes[i]!='T' ||
                       s.compositing[i]!='W' || (s.order[i]!='X' && s.order[i]!='F')) return false;
        }
        return s.commands[n]<='X';
    }
    static bool hud_commands(const ClassicTrace::Sequence& s,bool split) noexcept {
        if (!std::memcmp(s.commands,"ABCD",4)) return true;
        if (!split) return false;
        // A repeated handle can be one recording (scene_end checks
        // both events), or a new Begin after the left submission.
        if (!std::memcmp(s.commands,"AABC",4))
            return s.first_recording && s.second_recording>=s.first_recording;
        // Unreal can recycle the first command handle for Slate.
        // It must have been begun again after the submitted left pass.
        return !std::memcmp(s.commands,"ABAC",4) && s.first_recording &&
               s.third_recording>s.first_recording;
    }
    // Stable outdoor gameplay in the same Shipping build uses two
    // identical screen filters and ONE indexed HUD pass. Neither the
    // loading overlay nor a truncated LRR menu is this layout.
    static bool hud(const ClassicTrace::Sequence& s,bool split=false) noexcept {
        return s.source && s.queue && !s.incomplete && !s.invalid && !s.mixed_frames &&
            s.copied && s.halves==3 && !s.repeated && s.pass_count==3 && s.used==4 &&
            (!s.scene_ticket || s.scene_position==2) && s.indexed_after>=10 &&
            !std::memcmp(s.order,"LRFC",4) &&
            hud_commands(s,split) &&
            !std::memcmp(s.pipelines,"AA-",3) && !std::memcmp(s.passes,"ABB",3) &&
            !std::memcmp(s.vertices,"FF",2) && !std::memcmp(s.counts,"11+",3) &&
            !std::memcmp(s.streams,"AAB",3) && !std::memcmp(s.shapes,"TTI",3) &&
            !std::memcmp(s.views,"AAA",3) && !std::memcmp(s.loads,"CLL",3) &&
            !std::memcmp(s.slices,"000",3) && !std::memcmp(s.areas,"FFF",3) &&
            !std::memcmp(s.compositing,"WWA",3) && !std::memcmp(s.slate,"..S",3);
    }
    static Layout classify(const ClassicTrace::Sequence& s,bool split=false) noexcept {
        if (hud(s,split)) return Layout::hud;
        return menu(s) ? Layout::menu : Layout::unknown;
    }
};
} // namespace uevr::vkprobe
