#pragma once
#include <imgui.h>
#include <backends/imgui_impl_vulkan.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <cstdio>
#include <stdexcept>
#include <cstring>
#include <vector>

namespace uevr::vkprobe {
// Dedicated Vulkan context in the OpenXR process. LOAD is only legal
// after this frame's full-plane copy into this same acquired image.
struct VulkanOverlay {
    struct Attachment { VkImageView view{}; VkFramebuffer fb{}; unsigned draws{}; };
    std::vector<Attachment> images;
    VkExtent2D size{};
    VkRenderPass pass{};
    VkDescriptorPool pool{};
    bool uploaded{}, context{}, renderer_ready{};
    bool initialize(VkInstance instance, VkPhysicalDevice gpu, VkDevice device, VkQueue queue,
              uint32_t family, VkExtent2D extent, const std::vector<XrSwapchainImageVulkan2KHR>& chain,
              VkFormat format, bool fresh_layer) {
        if (chain.size()<2 || extent.width<320 || extent.height<240 || ImGui::GetCurrentContext()) return false;
        size=extent;
        VkAttachmentDescription target{};
        target.format=format;
        target.samples=VK_SAMPLE_COUNT_1_BIT;
        // Only LOAD after a full transfer to this acquired image in this
        // command buffer. Otherwise clear the previous panel and cursor.
        target.loadOp=fresh_layer ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
        target.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
        target.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        target.stencilStoreOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;
        target.initialLayout=fresh_layer ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
        target.finalLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        VkAttachmentReference color{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{};
        sub.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount=1;
        sub.pColorAttachments=&color;
        VkSubpassDependency acquire{VK_SUBPASS_EXTERNAL,0,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,0,
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT};
        VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        rp.attachmentCount=rp.subpassCount=rp.dependencyCount=1;
        rp.pAttachments=&target;
        rp.pSubpasses=&sub;
        rp.pDependencies=&acquire;
        if (vkCreateRenderPass(device,&rp,nullptr,&pass)!=VK_SUCCESS) return false;
        images.resize(chain.size());
        for (size_t i=0;i<images.size();++i) {
            auto& a=images[i];
            VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vi.image=chain[i].image;
            vi.viewType=VK_IMAGE_VIEW_TYPE_2D;
            vi.format=format;
            vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
            if (vkCreateImageView(device,&vi,nullptr,&a.view)!=VK_SUCCESS) return false;
            VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fi.renderPass=pass;
            fi.attachmentCount=1;
            fi.pAttachments=&a.view;
            fi.width=size.width;
            fi.height=size.height;
            fi.layers=1;
            if (vkCreateFramebuffer(device,&fi,nullptr,&a.fb)!=VK_SUCCESS) return false;
        }
        VkDescriptorPoolSize type{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,2};
        VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dp.flags=VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
        dp.maxSets=2;
        dp.poolSizeCount=1;
        dp.pPoolSizes=&type;
        if (vkCreateDescriptorPool(device,&dp,nullptr,&pool)!=VK_SUCCESS) return false;

        if (!IMGUI_CHECKVERSION() || !ImGui::CreateContext()) return false;
        context=true;
        auto& io=ImGui::GetIO();
        io.IniFilename=io.LogFilename=nullptr;
        io.DisplaySize={float(size.width),float(size.height)};
        ImGui_ImplVulkan_InitInfo renderer{};
        renderer.Instance=instance;
        renderer.PhysicalDevice=gpu;
        renderer.Device=device;
        renderer.QueueFamily=family;
        renderer.Queue=queue;
        renderer.MinImageCount=2;
        renderer.ImageCount=uint32_t(chain.size());
        renderer.DescriptorPool=pool;
        renderer.MSAASamples=VK_SAMPLE_COUNT_1_BIT;
        renderer.CheckVkResultFn=[](VkResult r) {
            if (r!=VK_SUCCESS) throw std::runtime_error("ImGui Vulkan resource failure");
        };
        renderer_ready=ImGui_ImplVulkan_Init(&renderer,pass);
        return renderer_ready;
    }

    bool begin(VkCommandBuffer cmd,unsigned index) {
        if (index>=images.size()) return false;
        if (!uploaded && !ImGui_ImplVulkan_CreateFontsTexture(cmd)) return false;
        uploaded=true;
        return true;
    }
    void render(VkCommandBuffer cmd,unsigned index) {
        ImGui::Render();
        VkClearValue transparent{};
        VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        begin.renderPass=pass;
        begin.framebuffer=images[index].fb;
        begin.renderArea.extent=size;
        begin.clearValueCount=1;
        begin.pClearValues=&transparent;
        vkCmdBeginRenderPass(cmd,&begin,VK_SUBPASS_CONTENTS_INLINE);
        ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(),cmd);
        vkCmdEndRenderPass(cmd);
    }
    void shutdown(VkDevice device) {
        if (renderer_ready) ImGui_ImplVulkan_Shutdown();
        if (context) ImGui::DestroyContext();
        for (auto& a:images) {
            vkDestroyFramebuffer(device,a.fb,nullptr);
            vkDestroyImageView(device,a.view,nullptr);
        }
        vkDestroyRenderPass(device,pass,nullptr);
        vkDestroyDescriptorPool(device,pool,nullptr);
    }
};
} // namespace uevr::vkprobe
