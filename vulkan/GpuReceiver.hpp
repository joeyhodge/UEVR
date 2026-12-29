#pragma once
#include "LiveGpu.hpp"

namespace uevr::vkprobe {
// The headset shader writes two contiguous output planes. Diagnostics
// use a separate pipeline with an optional host verification buffer.
struct GpuReceiver {
    LiveGpu link;
    VkBuffer ui{};
    VkDeviceMemory memory{};
    VkPipelineLayout layout{};
    VkPipeline pipeline{};
    VkDescriptorPool pool{};
    VkDescriptorSetLayout sets{};
    VkDescriptorSet set{};
    uint32_t bytes{};
    uint64_t validation_bytes{};
    unsigned verified{};
    bool translucent{};
    bool neutral{};
    bool color_matte{};
#ifdef UEVR_VK_HEADSET
    static constexpr bool display=true;
#else
    static constexpr bool display=false;
#endif
    bool bgra{};

    bool init(GpuOffer offer,VkPhysicalDevice gpu,VkDevice device,VkInstance instance,uint32_t api,
              const uint8_t* driver,uint32_t family,FrameHeader frame) noexcept {
#ifdef UEVR_VK_PREVIEW_SHADER
        if (!LiveFrame::supports(frame) || frame.width<144 || frame.height<32 ||
            !link.init(false,offer,gpu,device,instance,vkGetInstanceProcAddr,vkGetDeviceProcAddr,api,driver,family))
            return false;
        bytes=frame.bytes();
        VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        ci.size=display ? 2ull*bytes : bytes;
        ci.usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        ci.sharingMode=VK_SHARING_MODE_EXCLUSIVE;
        VkBuffer created{};
        if (vkCreateBuffer(device,&ci,nullptr,&created)!=VK_SUCCESS) return false;
        ui=created;
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device,ui,&req);
        VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        dedicated.buffer=ui;
        VkMemoryAllocateInfo mi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,&dedicated};
        mi.allocationSize=req.size;
        VkPhysicalDeviceMemoryProperties props{};
        vkGetPhysicalDeviceMemoryProperties(gpu,&props);
        for (;mi.memoryTypeIndex<props.memoryTypeCount;++mi.memoryTypeIndex) {
            const auto flags=props.memoryTypes[mi.memoryTypeIndex].propertyFlags;
            if ((req.memoryTypeBits & (1u<<mi.memoryTypeIndex)) && (flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) &&
                !(flags & (VK_MEMORY_PROPERTY_PROTECTED_BIT|VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT))) break;
        }
        if (mi.memoryTypeIndex==props.memoryTypeCount || vkAllocateMemory(device,&mi,nullptr,&memory)!=VK_SUCCESS ||
            vkBindBufferMemory(device,ui,memory,0)!=VK_SUCCESS) return false;

        VkDescriptorSetLayoutBinding bindings[2]{};
        for (uint32_t i=0;i<2;++i)
            bindings[i]={i,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
        VkDescriptorSetLayoutCreateInfo ds{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        ds.bindingCount=2;
        ds.pBindings=bindings;
        if (vkCreateDescriptorSetLayout(device,&ds,nullptr,&sets)!=VK_SUCCESS) return false;
        VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT,0,2*sizeof(uint32_t)};
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount=1;
        pl.pSetLayouts=&sets;
        pl.pushConstantRangeCount=1;
        pl.pPushConstantRanges=&range;
        if (vkCreatePipelineLayout(device,&pl,nullptr,&layout)!=VK_SUCCESS) return false;
        VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,2};
        VkDescriptorPoolCreateInfo pc{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pc.maxSets=pc.poolSizeCount=1;
        pc.pPoolSizes=&size;
        if (vkCreateDescriptorPool(device,&pc,nullptr,&pool)!=VK_SUCCESS) return false;
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool=pool;
        ai.descriptorSetCount=1;
        ai.pSetLayouts=&sets;
        if (vkAllocateDescriptorSets(device,&ai,&set)!=VK_SUCCESS) return false;
        VkDescriptorBufferInfo buffers[]{{link.buffer,0,2ull*bytes},{ui,0,ci.size}};
        VkWriteDescriptorSet writes[2]{};
        for (uint32_t i=0;i<2;++i) {
            writes[i].sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet=set;
            writes[i].dstBinding=i;
            writes[i].descriptorCount=1;
            writes[i].descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[i].pBufferInfo=&buffers[i];
        }
        vkUpdateDescriptorSets(device,2,writes,0,nullptr);
        static constexpr uint32_t spirv[] =
#ifdef UEVR_VK_HEADSET
#include "DisplayShader.inc"
#else
#include "PreviewShader.inc"
#endif
        ;
        VkShaderModuleCreateInfo sc{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        sc.codeSize=sizeof(spirv);
        sc.pCode=spirv;
        VkShaderModule shader{};
        if (vkCreateShaderModule(device,&sc,nullptr,&shader)!=VK_SUCCESS) return false;
        VkComputePipelineCreateInfo pi{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        pi.layout=layout;
        pi.stage.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        pi.stage.stage=VK_SHADER_STAGE_COMPUTE_BIT;
        pi.stage.module=shader;
        pi.stage.pName="main";
        const auto result=vkCreateComputePipelines(device,VK_NULL_HANDLE,1,&pi,nullptr,&pipeline);
        vkDestroyShaderModule(device,shader,nullptr);
        return result==VK_SUCCESS;
#else
        return false;
#endif
    }

    void prepare(VkCommandBuffer cmd,VkBuffer verification,uint32_t width,bool inspect) noexcept {
        link.ownership(cmd,false,true);
        const bool fit=display && neutral && color_matte && width>=6 && !(width&1) &&
            width<=0xffffffu && (bytes/4)%width==0;
        const uint32_t args[]{bytes/4,(neutral ? 2u : uint32_t(translucent)) | (bgra ? 4u : 0u) |
            (fit ? (width<<8)|8u : 0u)};
        vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);
        vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,layout,0,1,&set,0,nullptr);
        vkCmdPushConstants(cmd,layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(args),args);
        vkCmdDispatch(cmd,(args[0]+127)/128,1,1);
        VkMemoryBarrier output{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        output.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;
        output.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0,1,&output,0,nullptr,0,nullptr);
        if (!verification) return;
        if (inspect) {
            VkBufferCopy both{0,5ull*bytes,2ull*bytes};
            vkCmdCopyBuffer(cmd,link.buffer,verification,1,&both);
            validation_bytes+=both.size;
        } else {
            // Preserve the exact pre-ImGui background for its alpha and
            // cursor-erasure checks, independent of the acquired image index.
            VkBufferCopy probes[3]{};
            const uint32_t xs[]{16,88,128};
            for (unsigned i=0;i<3;++i) {
                const auto at=4ull*(width*16+xs[i]);
                probes[i]={at,3ull*bytes+at,4};
            }
            vkCmdCopyBuffer(cmd,ui,verification,3,probes);
            validation_bytes+=12;
        }
        VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        host.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        host.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,
                             0,1,&host,0,nullptr,0,nullptr);
    }
    void release() noexcept {
        const auto dev=link.device;
        if (pipeline) vkDestroyPipeline(dev,pipeline,nullptr);
        if (pool) vkDestroyDescriptorPool(dev,pool,nullptr);
        if (layout) vkDestroyPipelineLayout(dev,layout,nullptr);
        if (sets) vkDestroyDescriptorSetLayout(dev,sets,nullptr);
        if (ui) vkDestroyBuffer(dev,ui,nullptr);
        if (memory) vkFreeMemory(dev,memory,nullptr);
        link.release();
        *this={};
    }
};
} // namespace uevr::vkprobe
