#pragma once
#include <imgui.h>
#include <backends/imgui_impl_vulkan.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace uevr::vkprobe {
// Standalone OpenXR fixture only. No Win32 input hook, game swapchain, or
// dependency on the active UEVR ImGui context. Reuse its pinned renderer.
struct SimulatorOverlay {
    static constexpr auto format = VK_FORMAT_R8G8B8A8_UNORM;
    struct Attachment { VkImageView view{}; VkFramebuffer fb{}; unsigned draws{}; };
    std::vector<Attachment> images;
    VkExtent2D size{};
    VkRenderPass pass{};
    VkDescriptorPool pool{};
    VkBuffer readback{};
    VkDeviceMemory memory{};
    const unsigned char* pixels{};
    bool uploaded{}, clicked{};
    unsigned previous_x{};

    bool init(VkInstance instance, VkPhysicalDevice gpu, VkDevice device, VkQueue queue,
              uint32_t family, VkExtent2D extent, const std::vector<XrSwapchainImageVulkan2KHR>& chain,
              bool fresh_layer = false) {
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

        // Four one-pixel probes, never a full-frame diagnostic readback.
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size=16;
        bi.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (vkCreateBuffer(device,&bi,nullptr,&readback)!=VK_SUCCESS) return false;
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device,readback,&req);
        VkPhysicalDeviceMemoryProperties props{};
        vkGetPhysicalDeviceMemoryProperties(gpu,&props);
        constexpr auto flags=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        alloc.allocationSize=req.size;
        while (alloc.memoryTypeIndex<props.memoryTypeCount &&
              (!(req.memoryTypeBits & (1u<<alloc.memoryTypeIndex)) ||
               (props.memoryTypes[alloc.memoryTypeIndex].propertyFlags & flags)!=flags)) ++alloc.memoryTypeIndex;
        if (alloc.memoryTypeIndex==props.memoryTypeCount ||
            vkAllocateMemory(device,&alloc,nullptr,&memory)!=VK_SUCCESS ||
            vkBindBufferMemory(device,readback,memory,0)!=VK_SUCCESS) return false;
        void* mapped{};
        if (vkMapMemory(device,memory,0,16,0,&mapped)!=VK_SUCCESS) return false;
        pixels=static_cast<const unsigned char*>(mapped);
        if (!IMGUI_CHECKVERSION() || !ImGui::CreateContext()) return false;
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
            if (r!=VK_SUCCESS) { std::fprintf(stderr,"ImGui Vulkan test failed: %d\n",int(r)); std::exit(1); }
        };
        return ImGui_ImplVulkan_Init(&renderer,pass);
    }

    bool draw(VkCommandBuffer cmd, VkImage image, unsigned index, unsigned frame) {
        if (index>=images.size()) return false;
        if (!uploaded && !ImGui_ImplVulkan_CreateFontsTexture(cmd)) return false;
        uploaded=true;
        auto& io=ImGui::GetIO();
        io.DeltaTime=1.f/90.f;
        io.AddMousePosEvent(84,105);
        if (frame==8 || frame==10) io.AddMouseButtonEvent(0,frame==8);
        ImGui_ImplVulkan_NewFrame();
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({20,54});
        ImGui::SetNextWindowSize({270,104});
        ImGui::Begin("UEVR Vulkan",nullptr,ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove);
        ImGui::TextUnformatted("OpenXR / Vulkan   |   Alpha check");
        ImGui::SetCursorScreenPos({36,94});
        if (ImGui::Button("Test input",{126,28})) clicked=true;
        ImGui::SameLine();
        ImGui::TextUnformatted(clicked ? "Received" : "Waiting");
        ImGui::End();
        auto* draw=ImGui::GetForegroundDrawList();
        draw->AddRectFilled({8,8},{32,32},IM_COL32(255,0,0,128));
        draw->AddRectFilled({40,8},{64,32},IM_COL32(0,255,0,255));
        // Alternate on *this image's* next use, even with an even-length
        // swapchain. Alternating by frame could leave the same cursor here.
        const auto which=images[index].draws++ & 1u;
        const float x=which ? 120.f : 80.f;
        draw->AddRectFilled({x,8},{x+24,32},IM_COL32(0,0,255,255));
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
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.image=image;
        b.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        b.oldLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        b.newLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        b.srcAccessMask=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        b.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0,0,nullptr,0,nullptr,1,&b);
        VkBufferImageCopy probes[4]{};
        const int positions[]{16,48,which ? 128 : 88,which ? 88 : 128};
        previous_x=unsigned(positions[3]);
        for (unsigned i=0;i<4;++i) {
            probes[i].bufferOffset=i*4;
            probes[i].imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
            probes[i].imageOffset={positions[i],16,0};
            probes[i].imageExtent={1,1,1};
        }
        vkCmdCopyImageToBuffer(cmd,image,b.newLayout,readback,4,probes);
        b.oldLayout=b.newLayout;
        b.newLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        b.srcAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
        b.dstAccessMask=VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        host.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        host.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_HOST_BIT,0,1,&host,0,nullptr,1,&b);
        return true;
    }

    bool verify(uint32_t under=0, uint32_t previous=0) const noexcept {
        // Red at half alpha over the incoming premultiplied layer. UNORM
        // rounding can differ by one; opaque and untouched probes are exact.
        for (unsigned i=0;i<4;++i) {
            const int base=(under>>(8*i))&255;
            const int expected=(i==0 || i==3 ? 128 : 0) + (127*base+127)/255;
            if (std::abs(int(pixels[i])-expected)>(under ? 1 : 0) ||
                pixels[12+i]!=((previous>>(8*i))&255)) return false;
        }
        constexpr unsigned char opaque[]{0,255,0,255, 0,0,255,255};
        return !std::memcmp(pixels+4,opaque,sizeof(opaque));
    }

    void shutdown(VkDevice device) {
        ImGui_ImplVulkan_Shutdown();
        ImGui::DestroyContext();
        vkUnmapMemory(device,memory);
        vkDestroyBuffer(device,readback,nullptr);
        vkFreeMemory(device,memory,nullptr);
        for (auto& a:images) {
            vkDestroyFramebuffer(device,a.fb,nullptr);
            vkDestroyImageView(device,a.view,nullptr);
        }
        vkDestroyRenderPass(device,pass,nullptr);
        vkDestroyDescriptorPool(device,pool,nullptr);
    }
};
} // namespace uevr::vkprobe
