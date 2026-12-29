#pragma once
#include "ImageNames.hpp"

namespace uevr::vkprobe {
// Metadata only for Shipping RHIs without debug labels. A pair of half
// viewports is evidence of packing, not authorization to copy an image.
struct ClassicTrace {
    struct Target {
        VkImageView view{};
        uint64_t source{};
        VkFormat format{};
        VkExtent2D extent{};
        bool wsi{};
        uint64_t lifetime{};
        char slice{'?'};
        VkImage image{};
    };
    // Compare bindings within this one submit sequence only. Unreal can
    // suballocate different index streams from the same VkBuffer.
    struct Indices {
        VkBuffer buffer{};
        VkDeviceSize offset{};
        VkIndexType type{};
        explicit operator bool() const noexcept { return buffer != nullptr; }
        bool operator==(const Indices&) const noexcept = default;
    };
    struct Pipeline {
        char color{'?'}, alpha{'?'};
        bool dynamic_rect{};
        char vertices{'?'}, compositing{'?'};
    };
    struct Framebuffer { VkFramebuffer handle{}; Target target{}; unsigned count{}; };
    struct Pass {
        VkCommandBuffer cmd{};
        Framebuffer fb{};
        VkRect2D area{};
        unsigned flags{}, draws{}, paired_scissors{}, triangles{}, indexed{};
        VkRenderPass render_pass{};
        VkPipeline pipeline{};
        unsigned draw_count{};
        char attachment{'?'};
        char color{'?'};
        char alpha{'?'}, shape{'?'}, vertices{'?'};
        Indices next{}, indices{};
        char compositing{'?'};
        bool any_slate{}, other_vertices{};
    };
    // Submission order is not recording order. These observations alone
    // do not establish a Transfer::Proof or authorize a GPU read.
    struct Event {
        uint64_t source{};
        unsigned draws{}, triangles{}, indexed{};
        bool copy{};
        VkRenderPass render_pass{};
        VkPipeline pipeline{};
        unsigned draw_count{};
        char attachment{'?'};
        char color{'?'};
        char alpha{'?'}, shape{'?'};
        Indices indices{};
        uint64_t lifetime{};
        VkCommandBuffer command{};
        uint64_t owner_frame{};
        char vertices{'?'};
        char slice{'?'}, area{'?'}, compositing{'?'}, slate{'?'};
        uint64_t ticket{}, recording_id{};
    };
    struct Dynamic {
        VkViewport viewport{};
        VkRect2D scissor{};
        VkPipeline graphics{};
        bool has_viewport{}, has_scissor{};
        bool dynamic_rect{};
        char vertices{'?'}, compositing{'?'};
        Event events[12]{};
        unsigned used{};
        bool overflow{};
        uint64_t one_time_id{};
        void add(Event e) noexcept {
            e.recording_id=one_time_id;
            if (used == 12) overflow = true;
            else events[used++] = e;
        }
        bool same_recording(VkCommandBuffer cmd) const noexcept {
            if (!one_time_id || !cmd || !used || overflow) return false;
            const auto& e=events[used-1];
            return e.command==cmd && e.recording_id==one_time_id;
        }
    };
    struct Sequence {
        VkQueue queue{};
        uint64_t source{};
        unsigned halves{}, repeated{}, full_after{}, indexed_after{}, extra{}, pass_count{};
        char order[25]{}, pipelines[25]{}, passes[25]{}, counts[25]{}, loads[25]{}, colors[25]{};
        char alpha[25]{}, shapes[25]{}, streams[25]{}, views[25]{}, commands[25]{}, vertices[25]{};
        char slices[25]{}, areas[25]{}, compositing[25]{}, slate[25]{};
        VkPipeline pipeline_keys[24]{};
        VkRenderPass pass_keys[24]{};
        Indices bindings[24]{};
        uint64_t view_keys[24]{};
        VkCommandBuffer command_keys[24]{};
        unsigned used{};
        VkPipelineStageFlags rejected_stages{};
        bool copied{}, invalid{};
        // A repeated half is always invalid for generic pairing. Track
        // other losses separately for the opt-in whole-surface experiment.
        bool incomplete{};
        uint64_t scene_ticket{}, final_ticket{};
        uint64_t first_recording{}, second_recording{}, third_recording{};
        unsigned scene_position{};
        void reject() noexcept { invalid=incomplete=true; }
        uint64_t owner_frame{};
        unsigned tagged{};
        bool mixed_frames{};
        uint64_t recorded_frame() const noexcept {
            return pass_count && tagged==pass_count && !mixed_frames ? owner_frame : 0;
        }
        // Per-presentation equality only; never serialize handles or treat
        // identities from different frames as persistent shader identities.
        template<class H>
        static char key(H (&keys)[24], H object) noexcept {
            if (!object) return '-';
            for (unsigned i=0;i<24;++i) {
                if (!keys[i]) keys[i]=object;
                if (keys[i]==object) return char('A'+i);
            }
            return '?';
        }
        void note(char kind,const Event& e) noexcept {
            if (used>=sizeof(order)-1) { reject(); return; }
            if (e.ticket) {
                auto& slot=e.copy ? final_ticket : scene_ticket;
                if (slot) reject();
                if (!e.copy) scene_position=used+1;
                slot=e.ticket;
            }
            pipelines[used]=key(pipeline_keys,e.pipeline);
            passes[used]=key(pass_keys,e.render_pass);
            counts[used]=e.draw_count>=10 ? '+' : char('0'+e.draw_count);
            loads[used]=e.copy ? '-' : e.attachment;
            colors[used]=e.copy ? '-' : e.color;
            alpha[used]=e.copy ? '-' : e.alpha;
            shapes[used]=e.copy ? '-' : e.shape;
            vertices[used]=e.copy ? '-' : e.vertices;
            slices[used]=e.copy ? '-' : e.slice;
            areas[used]=e.copy ? '-' : e.area;
            compositing[used]=e.copy ? '-' : e.compositing;
            slate[used]=e.copy ? '-' : e.slate;
            streams[used]=key(bindings,e.indices);
            views[used]=key(view_keys,e.lifetime);
            commands[used]=key(command_keys,e.command);
            if (used==0) first_recording=e.recording_id;
            if (used==1) second_recording=e.recording_id;
            if (used==2) third_recording=e.recording_id;
            order[used++]=kind;
        }
        void append(VkQueue q, const Event& e) noexcept {
            if (!q || !e.source || (queue && q!=queue) || (source && source!=e.source) || copied) {
                reject();
                return;
            }
            queue=q;
            source=e.source;
            if (e.copy) { note('C',e); copied=true; return; }
            ++pass_count;
            if (e.owner_frame) {
                if (!tagged) owner_frame=e.owner_frame;
                ++tagged;
                mixed_frames |= e.owner_frame!=owner_frame;
            }
            if ((e.draws==1 || e.draws==2) && e.triangles==e.draws) {
                note(e.draws==1 ? 'L' : 'R',e);
                repeated |= halves & e.draws;
                if (repeated) invalid=true;
                halves |= e.draws;
            } else {
                note(e.draws==4 ? 'F' : 'X',e);
                if (e.draws==4 && halves==3) {
                    ++full_after;
                    indexed_after+=e.indexed;
                } else ++extra;
            }
        }
    } sequence;
    struct Summary {
        uint64_t begun{}, candidates{}, left{}, right{}, full{}, other{}, lost{};
    } stats;
    template<class H, class V, size_t N>
    struct Map {
        struct Item { H handle{}; V value{}; };
        std::array<Item, N> items{};
        V* find(H h, bool create = false) noexcept {
            if (!h) return nullptr;
            const auto i = (uint64_t(h) * 11400714819323198485ull) >> 40;
            Item* vacant{};
            for (unsigned j=0; j<16; ++j) {
                auto& x = items[(i+j)%N];
                if (x.handle==h) return &x.value;
                if (!x.handle && !vacant) vacant=&x;
            }
            if (!create || !vacant) return nullptr;
            *vacant={h,{}};
            return &vacant->value;
        }
        void drop(H h) noexcept {
            if (!h) return;
            const auto i = (uint64_t(h) * 11400714819323198485ull) >> 40;
            for (unsigned j=0; j<16; ++j) {
                auto& x = items[(i+j)%N];
                if (x.handle==h) { x={}; return; }
            }
        }
    };
    Map<VkImageView,Target,4096> views;
    Map<VkFramebuffer,Framebuffer,4096> buffers;
    Map<VkRenderPass,char,2048> attachments;
    // The PSO can have a compatible render pass with different load/store
    // operations. Track only the presence of a real color output there;
    // never infer an image's layout or permission to copy from this map.
    Map<VkRenderPass,bool,2048> color_passes;
    Map<VkPipeline,Pipeline,4096> blends;
    uint64_t pipelines{}, classified{}, missing_pass{}, unknown_extension{};
    Map<VkCommandBuffer,Pass,1024> active;
    Map<VkCommandBuffer,Dynamic,1024> dynamic;
    std::array<VkImage,32> images{};
    VkExtent2D extent{};
    unsigned reports{}, categories[16]{};
    unsigned summaries[3]{};
    uint64_t presents{}, view_serial{}, recording_serial{};

    // Keep a separate, bounded sample budget for opening and closing menus
    // after an arbitrarily long idle run. Ignore single-frame hover effects.
    struct Topology {
        char order[25]{}, slate[25]{};
        bool matches(const Sequence& s) const noexcept {
            return !std::strcmp(order,s.order) && !std::strcmp(slate,s.slate);
        }
        void set(const Sequence& s) noexcept {
            std::memcpy(order,s.order,sizeof(order));
            std::memcpy(slate,s.slate,sizeof(slate));
        }
    } stable, pending;
    unsigned repeats{}, changes{};
    bool transition(const Sequence& s) noexcept {
        if (changes>=12) return false;
        if (s.halves!=3 || !s.copied || !s.used || stable.matches(s)) {
            repeats=0;
            return false;
        }
        if (!repeats || !pending.matches(s)) {
            pending.set(s);
            repeats=1;
            return false;
        }
        if (++repeats<3) return false;
        const bool changed=stable.order[0]!=0;
        stable=pending;
        repeats=0;
        if (changed) ++changes;
        return changed;
    }
    bool report(const Sequence& s) noexcept {
        if (transition(s)) return true;
        if (!s.source) return false;
        const auto kind=s.halves==3 ? 2 : s.halves ? 1 : 0;
        const unsigned limit=kind==2 ? 12 : 2;
        if (summaries[kind]>=limit || (summaries[kind]>=3 && presents%600)) return false;
        ++summaries[kind];
        return true;
    }

    void swapchain(VkExtent2D size, unsigned n, const VkImage* list) noexcept {
        if (!list) {
            sequence={};
            stable={};
            repeats=0;
            views.items.fill({});
            buffers.items.fill({});
            active.items.fill({});
            dynamic.items.fill({});
        }
        extent=size;
        images.fill({});
        if (list && n<=images.size()) for (unsigned i=0;i<n;++i) images[i]=list[i];
    }
    // Two different VkImageView objects can select exactly the same pixels.
    // This compares view metadata only; it says nothing about synchronization.
    static char slice(const ImageNames::Record& r, const VkImageViewCreateInfo& info) noexcept {
        const auto& range=info.subresourceRange;
        if (range.baseArrayLayer || range.baseMipLevel) return 'L';
        if (!r.plain || r.extent.depth!=1 || r.layers!=1 || r.samples!=VK_SAMPLE_COUNT_1_BIT ||
            (range.levelCount!=1 && range.levelCount!=VK_REMAINING_MIP_LEVELS) ||
            (range.layerCount!=1 && range.layerCount!=VK_REMAINING_ARRAY_LAYERS)) return '?';
        const auto& c=info.components;
        const auto same=[](VkComponentSwizzle a,VkComponentSwizzle b) {
            return a==VK_COMPONENT_SWIZZLE_IDENTITY || a==b;
        };
        return info.format==r.format && same(c.r,VK_COMPONENT_SWIZZLE_R) && same(c.g,VK_COMPONENT_SWIZZLE_G) &&
            same(c.b,VK_COMPONENT_SWIZZLE_B) && same(c.a,VK_COMPONENT_SWIZZLE_A) ? '0' : 'V';
    }
    void view(ImageNames& names, const VkImageViewCreateInfo& info, VkImageView handle) noexcept {
        views.drop(handle);
        if (!extent.width || !info.image || info.viewType!=VK_IMAGE_VIEW_TYPE_2D ||
            info.subresourceRange.baseMipLevel || info.subresourceRange.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT) return;
        Target t{handle,0,info.format,extent};
        for (auto image:images) t.wsi |= image==info.image;
        if (!t.wsi) {
            const auto* r = names.slot(uint64_t(info.image),false);
            if (!r || r->extent.width!=extent.width || r->extent.height!=extent.height ||
                !(r->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) return;
            t.source=r->id;
            t.slice=slice(*r,info);
            t.image=info.image;
        }
        if (view_serial==UINT64_MAX) { ++stats.lost; return; }
        t.lifetime=++view_serial;
        if (auto* entry=views.find(handle,true)) *entry=t;
        else ++stats.lost;
    }
    void framebuffer(VkFramebuffer fb, const VkFramebufferCreateInfo& info) noexcept {
        buffers.drop(fb);
        if (!info.attachmentCount || (info.flags & VK_FRAMEBUFFER_CREATE_IMAGELESS_BIT) || !info.pAttachments) return;
        if (auto* v=views.find(info.pAttachments[0])) {
            if (auto* entry=buffers.find(fb,true)) *entry={fb,*v,info.attachmentCount};
            else ++stats.lost;
        }
    }
    // Use the pass supplied to Begin, not the compatible render pass used
    // to create the framebuffer: the load/store operations may differ.
    template<class Info>
    void render_pass(VkRenderPass handle,const Info& ci) noexcept {
        attachments.drop(handle);
        color_passes.drop(handle);
        if (ci.attachmentCount!=1 || ci.subpassCount!=1 || !ci.pAttachments || !ci.pSubpasses) return;
        const auto& s=ci.pSubpasses[0];
        if (s.pipelineBindPoint!=VK_PIPELINE_BIND_POINT_GRAPHICS || s.colorAttachmentCount!=1 ||
            !s.pColorAttachments || s.pColorAttachments[0].attachment!=0) return;
        if (auto* item=color_passes.find(handle,true)) *item=true;
        else ++stats.lost;
        if (s.pColorAttachments[0].layout!=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) return;
        const auto& a=ci.pAttachments[0];
        if (a.samples!=VK_SAMPLE_COUNT_1_BIT || a.storeOp!=VK_ATTACHMENT_STORE_OP_STORE ||
            a.initialLayout!=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL ||
            a.finalLayout!=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) return;
        if (auto* t=attachments.find(handle,true))
            *t=a.loadOp==VK_ATTACHMENT_LOAD_OP_LOAD ? 'L' : a.loadOp==VK_ATTACHMENT_LOAD_OP_CLEAR ? 'C' : 'D';
        else ++stats.lost;
    }
    // After excluding libraries and extended dynamic state, require the
    // ordinary vertex/fragment pair before reading pVertexInputState. A
    // mesh pipeline can legally ignore that pointer. These are only layout
    // signatures from CL 588266, not shader IDs or permission to access UI.
    static char vertex_layout(const VkGraphicsPipelineCreateInfo& ci) noexcept {
        if (ci.stageCount!=2 || !ci.pStages) return '?';
        const auto stages=ci.pStages[0].stage | ci.pStages[1].stage;
        if (stages!=(VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT)) return '?';
        const auto* v=ci.pVertexInputState;
        if (!v || v->sType!=VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO || v->pNext || v->flags)
            return '?';
        if (!v->vertexBindingDescriptionCount && !v->vertexAttributeDescriptionCount) return 'Z';
        if (v->vertexBindingDescriptionCount!=1 || !v->pVertexBindingDescriptions ||
            !v->vertexAttributeDescriptionCount || v->vertexAttributeDescriptionCount>6 ||
            !v->pVertexAttributeDescriptions) return '?';
        const auto& b=v->pVertexBindingDescriptions[0];
        if (b.binding || b.inputRate!=VK_VERTEX_INPUT_RATE_VERTEX || (b.stride!=44 && b.stride!=32)) return '?';
        constexpr VkFormat formats[]{VK_FORMAT_R32G32B32A32_SFLOAT,VK_FORMAT_R32G32_SFLOAT,
            VK_FORMAT_R32G32_SFLOAT,VK_FORMAT_B8G8R8A8_UNORM,VK_FORMAT_B8G8R8A8_UNORM,VK_FORMAT_R16G16_UINT};
        constexpr uint32_t offsets[]{0,16,24,32,36,40};
        unsigned mask{};
        for (uint32_t i=0;i<v->vertexAttributeDescriptionCount;++i) {
            const auto& a=v->pVertexAttributeDescriptions[i];
            const auto l=a.location;
            if (a.binding || l>=6 || a.format!=formats[l] || a.offset!=offsets[l] || (mask&(1u<<l))) return '?';
            mask|=1u<<l;
        }
        if (b.stride==32) return mask==3 ? 'F' : mask==1 ? 'p' : '?';
        // Vulkan can prune inputs the shader doesn't use. Still require
        // the UV, position and primary color at their exact Slate locations.
        return mask==63 ? 'S' : (mask&13)==13 ? 's' : '?';
    }

    // Slate can switch PSOs in a single pass. Record source-over only if
    // the RGB AND alpha equations agree; a color write mask isn't enough.
    static char composition(const VkPipelineColorBlendAttachmentState& a,char rgb) noexcept {
        if (!(a.colorWriteMask & VK_COLOR_COMPONENT_A_BIT)) return 'X';
        if (!a.blendEnable) return rgb=='W' ? 'W' : 'X';
        if ((rgb!='A' && rgb!='P') || a.alphaBlendOp!=VK_BLEND_OP_ADD) return 'X';
        if ((a.srcAlphaBlendFactor==VK_BLEND_FACTOR_ONE &&
             a.dstAlphaBlendFactor==VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA) ||
            (a.srcAlphaBlendFactor==VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA &&
             a.dstAlphaBlendFactor==VK_BLEND_FACTOR_ONE)) return rgb;
        return 'X';
    }
    static char combine(char a,char b) noexcept {
        if (a==b) return a;
        if (a=='?' || b=='?') return '?';
        const auto over=[](char c){return c=='A' || c=='P' || c=='B';};
        return over(a) && over(b) ? 'B' : 'X';
    }
    // Only inspect fixed blend state when it must be present. Library,
    // discarded, dynamic and non-color pipelines can omit the structure
    // or leave the corresponding fields undefined. This is not shader proof.
    void graphics_pipeline(VkPipeline h,const VkGraphicsPipelineCreateInfo& ci) noexcept {
        blends.drop(h);
        ++pipelines;
        if (!h || ci.subpass || (ci.flags & VK_PIPELINE_CREATE_LIBRARY_BIT_KHR)) return;
        if (!color_passes.find(ci.renderPass)) { ++missing_pass; return; }
        // UE 5.6 can attach a fragment shading rate to an otherwise
        // ordinary full pipeline. Unknown chains are not safe to inspect.
        if (const auto* p=static_cast<const VkBaseInStructure*>(ci.pNext)) {
            if (p->pNext || p->sType!=VK_STRUCTURE_TYPE_PIPELINE_FRAGMENT_SHADING_RATE_STATE_CREATE_INFO_KHR) {
                ++unknown_extension;
                return;
            }
        }
        bool viewport_dynamic{},scissor_dynamic{};
        if (const auto* d=ci.pDynamicState) {
            if (d->pNext || d->dynamicStateCount>32 || (d->dynamicStateCount && !d->pDynamicStates)) return;
            for (uint32_t i=0;i<d->dynamicStateCount;++i) {
                if (d->pDynamicStates[i]>VK_DYNAMIC_STATE_STENCIL_REFERENCE) return;
                viewport_dynamic |= d->pDynamicStates[i]==VK_DYNAMIC_STATE_VIEWPORT;
                scissor_dynamic |= d->pDynamicStates[i]==VK_DYNAMIC_STATE_SCISSOR;
            }
        }
        if (!ci.pRasterizationState || ci.pRasterizationState->rasterizerDiscardEnable) return;
        const auto* b=ci.pColorBlendState;
        if (!b || b->pNext || b->logicOpEnable || b->attachmentCount!=1 || !b->pAttachments) return;
        const auto& a=b->pAttachments[0];
        constexpr auto rgb=VK_COLOR_COMPONENT_R_BIT|VK_COLOR_COMPONENT_G_BIT|VK_COLOR_COMPONENT_B_BIT;
        char mode='B';
        if (!(a.colorWriteMask & rgb)) mode='N';
        else if ((a.colorWriteMask & rgb)!=rgb) mode='M';
        else if (!a.blendEnable) mode='W';
        else if (a.colorBlendOp==VK_BLEND_OP_ADD && a.dstColorBlendFactor==VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA) {
            if (a.srcColorBlendFactor==VK_BLEND_FACTOR_ONE) mode='P';
            if (a.srcColorBlendFactor==VK_BLEND_FACTOR_SRC_ALPHA) mode='A';
        }
        const char alpha=(a.colorWriteMask & VK_COLOR_COMPONENT_A_BIT) ? 'Y' : 'N';
        if (auto* v=blends.find(h,true)) {
            *v={mode,alpha,viewport_dynamic && scissor_dynamic,vertex_layout(ci),composition(a,mode)};
            ++classified;
        }
        else ++stats.lost;
    }
    void begin(VkCommandBuffer cmd, const VkRenderPassBeginInfo& info) noexcept {
        ++stats.begun;
        active.drop(cmd);
        if (auto* fb=buffers.find(info.framebuffer)) {
            const auto* current=views.find(fb->target.view);
            if (!current || current->lifetime!=fb->target.lifetime) { ++stats.lost; return; }
            ++stats.candidates;
            if (auto* r=active.find(cmd,true)) {
                *r={cmd,*fb,info.renderArea};
                r->render_pass=info.renderPass;
                if (auto* load=attachments.find(info.renderPass)) r->attachment=*load;
            }
            else ++stats.lost;
        }
    }
    // Unreal may set the first viewport before vkCmdBeginRenderPass, then
    // reuse it across passes. Never inherit state across recordings.
    void recording(VkCommandBuffer cmd,VkCommandBufferUsageFlags flags=0) noexcept {
        active.drop(cmd);
        auto* d=dynamic.find(cmd,true);
        if (!d) { ++stats.lost; return; }
        *d={};
        if (flags==VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT && recording_serial!=UINT64_MAX)
            d->one_time_id=++recording_serial;
    }
    static unsigned classify(VkExtent2D e, const VkViewport& v) noexcept {
        if (!e.width || !e.height || !((v.y==0 && v.height==e.height) ||
            (v.y==e.height && v.height==-float(e.height)))) return 8;
        if (v.width==e.width && v.x==0) return 4;
        if (!(e.width&1u) && v.width*2==e.width && (v.x==0 || v.x==v.width)) return v.x==0 ? 1 : 2;
        return 8;
    }
    void viewport(VkCommandBuffer cmd, const VkViewport* v) noexcept {
        if (auto* d=dynamic.find(cmd)) {
            d->has_viewport=v!=nullptr;
            if (v) d->viewport=*v;
        }
        if (auto* p=active.find(cmd)) p->flags |= v ? classify(p->fb.target.extent,*v) : 8;
    }
    void scissor(VkCommandBuffer cmd, const VkRect2D* s) noexcept {
        if (auto* d=dynamic.find(cmd)) {
            d->has_scissor=s!=nullptr;
            if (s) d->scissor=*s;
        }
    }
    void bind(VkCommandBuffer cmd,VkPipeline pipeline) noexcept {
        if (auto* d=dynamic.find(cmd)) {
            d->graphics=pipeline;
            const auto* mode=blends.find(pipeline);
            d->dynamic_rect=mode && mode->dynamic_rect;
            d->vertices=mode ? mode->vertices : '?';
            d->compositing=mode ? mode->compositing : '?';
            // A static pipeline can invalidate prior dynamic values.
            if (!d->dynamic_rect) d->has_viewport=d->has_scissor=false;
        }
    }
    void index(VkCommandBuffer cmd,Indices indices) noexcept {
        if (auto* p=active.find(cmd)) p->next=indices;
    }
    // UE 5.6.1 FPixelShaderUtils::DrawFullscreenTriangle uses the uint16
    // screen rectangle at index 6. This identifies a shape, NOT a shader.
    static char geometry(Indices b,uint32_t count,uint32_t instances,bool indexed,
                         uint32_t first,int32_t offset,uint32_t start) noexcept {
        if (!indexed) return 'D';
        if (!b) return '?';
        if (b.type==VK_INDEX_TYPE_UINT16 && count==3 && instances==1 && first==6 && !offset && !start)
            return 'T';
        return 'I';
    }
    void draw(VkCommandBuffer cmd, uint32_t count, uint32_t instances, bool indexed,
              uint32_t first=0, int32_t offset=0, uint32_t start=0) noexcept {
        auto* p=active.find(cmd);
        if (!p) return;
        // Require a fresh in-pass bind for each indexed draw, as in
        // FVulkanCommandListContext::RHIDrawIndexedPrimitive. Do not carry
        // a previous draw's binding across unsupported commands or passes.
        const auto binding=indexed ? p->next : Indices{};
        p->next={};
        if (!count || !instances) return;
        const char shape=geometry(binding,count,instances,indexed,first,offset,start);
        const auto* d=dynamic.find(cmd);
        const bool slate=d && (d->vertices=='s' || d->vertices=='S');
        p->any_slate |= slate;
        p->other_vertices |= !slate;
        const char equation=d ? d->compositing : '?';
        p->compositing=p->draw_count ? combine(p->compositing,equation) : equation;
        if (!p->draw_count++) {
            p->pipeline=d ? d->graphics : nullptr;
            p->indices=binding;
            p->shape=shape;
            p->vertices=d ? d->vertices : '?';
            if (auto* mode=blends.find(p->pipeline)) { p->color=mode->color; p->alpha=mode->alpha; }
        } else {
            if (p->indices!=binding) p->indices={};
            if (p->shape!=shape) p->shape='?';
            if (!d || p->vertices!=d->vertices) p->vertices='?';
            if (!d || d->graphics!=p->pipeline) {
                p->pipeline={};
                p->color=p->alpha='?';
            }
        }
        if (indexed) ++p->indexed;
        if (!d || !d->dynamic_rect || !d->has_viewport) { p->draws|=8; return; }
        const auto extent=p->fb.target.extent;
        const unsigned flag=classify(extent,d->viewport);
        p->draws|=flag;
        if (!d->has_scissor || flag==8) return;
        const auto& s=d->scissor;
        if (s.offset.x!=d->viewport.x || s.offset.y || s.extent.width!=d->viewport.width ||
            s.extent.height!=extent.height) return;
        p->paired_scissors|=flag;
        if (count==3 && instances==1) p->triangles|=flag;
    }
    bool report(const Pass& p) noexcept {
        if (!p.cmd || reports>=48 || categories[p.draws&15u]>=4) return false;
        ++categories[p.draws&15u];
        ++reports;
        return true;
    }
    void copy(VkCommandBuffer cmd, uint64_t source) noexcept {
        if (auto* d=dynamic.find(cmd)) {
            Event e{source,0,0,0,true};
            e.command=cmd;
            d->add(e);
        }
        else ++stats.lost;
    }
    void submitting(VkQueue q, uint32_t n, const VkSubmitInfo* info) noexcept {
        if (n>64 || (n && !info)) { sequence.reject(); return; }
        for (uint32_t i=0; i<n; ++i) {
            const auto& s=info[i];
            if (s.commandBufferCount>1024 || (s.commandBufferCount && !s.pCommandBuffers)) {
                sequence.reject();
                return;
            }
            for (uint32_t j=0; j<s.commandBufferCount; ++j) {
                const auto* d=dynamic.find(s.pCommandBuffers[j]);
                if (!d) { sequence.reject(); continue; }
                if (d->overflow) sequence.reject();
                for (unsigned k=0; k<d->used; ++k) sequence.append(q,d->events[k]);
            }
        }
    }
    Sequence presenting(VkQueue q) noexcept {
        auto result=sequence;
        sequence={};
        if (!q || result.queue!=q) result.reject();
        ++presents;
        return result;
    }
    static char area(const Pass& pass) noexcept {
        const auto& a=pass.area;
        const auto& e=pass.fb.target.extent;
        if (a.offset.y || a.extent.height!=e.height || !e.width || !e.height) return 'X';
        if (!a.offset.x && a.extent.width==e.width) return 'F';
        if ((e.width&1u) || a.extent.width!=e.width/2) return 'X';
        return !a.offset.x ? 'L' : a.offset.x==int32_t(e.width/2) ? 'R' : 'X';
    }
    Pass end(VkCommandBuffer cmd,uint64_t owner_frame=0) noexcept {
        const auto* p=active.find(cmd);
        if (!p) return {};
        const auto pass=*p;
        active.drop(cmd);
        if (pass.fb.target.source && pass.draws) {
            if (auto* d=dynamic.find(cmd))
                d->add({pass.fb.target.source,pass.draws,pass.triangles,pass.indexed,false,
                        pass.render_pass,pass.pipeline,pass.draw_count,pass.attachment,pass.color,
                        pass.alpha,pass.shape,pass.indices,pass.fb.target.lifetime,cmd,owner_frame,pass.vertices,
                        pass.fb.target.slice,area(pass),pass.compositing,
                        pass.any_slate ? (pass.other_vertices ? 'M' : 'S') : '.'});
        }
        stats.left += !!(pass.flags&1);
        stats.right += !!(pass.flags&2);
        stats.full += !!(pass.flags&4);
        stats.other += !pass.flags || !!(pass.flags&8);
        return pass;
    }
};
} // namespace uevr::vkprobe
