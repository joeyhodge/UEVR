#pragma once
#include "SharedTransfer.hpp"
#include "EyeTransfer.hpp"
#include <cstring>
#include <utility>

namespace uevr::vkprobe {
// The isolated simulator's producer renders distinguishable changing data to
// a packed 10-bit scene and a separate RGBA8 surface. Only six verification
// pixels return to the CPU, after reading the three actual XR images.
struct GpuControl {
    enum class Shape { packed, separate, sequential, viewport_capture };
    Shape shape{};
    EyeTransfer pair;
    TransferPlan layout{{0x31464b56,1280,720,VK_FORMAT_A2B10G10R10_UNORM_PACK32}};
    static constexpr uint32_t samples=6;
    static constexpr uint32_t sample_bytes=samples*sizeof(uint32_t);
    SharedTransfer link;
    VkDevice source{}, xr{};
    VkQueue queue{};
    VkCommandPool pool{};
    VkCommandBuffer cmd{}, redraw{};
    VkFence fence{};
    VkBuffer pattern{}, probes{};
    VkImage scene{}, right{}, ui{};
    VkDeviceMemory pattern_memory{}, probe_memory{}, scene_memory{}, right_memory{}, ui_memory{};
    void* mapped{};
    unsigned produced{}, verified{};

    static bool allocate(VkPhysicalDevice gpu,VkDevice device,VkBuffer buffer,VkImage image,
                         VkMemoryPropertyFlags flags,VkDeviceMemory& memory) noexcept {
        VkMemoryRequirements req{};
        if (buffer) vkGetBufferMemoryRequirements(device,buffer,&req);
        else vkGetImageMemoryRequirements(device,image,&req);
        VkPhysicalDeviceMemoryProperties props{};
        vkGetPhysicalDeviceMemoryProperties(gpu,&props);
        VkMemoryDedicatedAllocateInfo dedicate{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        dedicate.buffer=buffer;
        dedicate.image=image;
        VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,&dedicate};
        info.allocationSize=req.size;
        for (uint32_t i=0;i<props.memoryTypeCount;++i) {
            const auto available=props.memoryTypes[i].propertyFlags;
            if (!(req.memoryTypeBits & (1u<<i)) || (available & flags)!=flags ||
                (available & (VK_MEMORY_PROPERTY_PROTECTED_BIT | VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT))) continue;
            info.memoryTypeIndex=i;
            if (vkAllocateMemory(device,&info,nullptr,&memory)!=VK_SUCCESS) return false;
            return (buffer ? vkBindBufferMemory(device,buffer,memory,0) :
                             vkBindImageMemory(device,image,memory,0))==VK_SUCCESS;
        }
        return false;
    }
    bool surface(VkPhysicalDevice gpu,VkFormat format,VkImage& image,VkDeviceMemory& memory,bool half=false) noexcept {
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ci.imageType=VK_IMAGE_TYPE_2D;
        ci.format=format;
        ci.extent={half ? layout.scene.width/2 : layout.scene.width,layout.scene.height,1};
        ci.mipLevels=ci.arrayLayers=1;
        ci.samples=VK_SAMPLE_COUNT_1_BIT;
        ci.tiling=VK_IMAGE_TILING_OPTIMAL;
        ci.usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        VkImageFormatProperties limits{};
        if (vkGetPhysicalDeviceImageFormatProperties(gpu,format,ci.imageType,ci.tiling,ci.usage,0,&limits)!=VK_SUCCESS ||
            limits.maxExtent.width<ci.extent.width || limits.maxExtent.height<ci.extent.height) return false;
        return vkCreateImage(source,&ci,nullptr,&image)==VK_SUCCESS &&
            allocate(gpu,source,{},image,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,memory);
    }
    bool init(VkPhysicalDevice gpu,VkDevice device,const VkDeviceCreateInfo& info,uint32_t family,Shape input) noexcept {
        xr=device;
        shape=input;
        if (vkCreateDevice(gpu,&info,nullptr,&source)!=VK_SUCCESS) return false;
        vkGetDeviceQueue(source,family,0,&queue);
        const bool viewport=shape==Shape::viewport_capture;
        if (!queue || !link.init(gpu,source,xr,family,layout) ||
            !surface(gpu,VK_FORMAT_A2B10G10R10_UNORM_PACK32,scene,scene_memory,shape!=Shape::packed && !viewport) ||
            ((shape==Shape::separate || viewport) && !surface(gpu,VK_FORMAT_A2B10G10R10_UNORM_PACK32,right,right_memory,true)) ||
            !surface(gpu,VK_FORMAT_R8G8B8A8_UNORM,ui,ui_memory)) return false;
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size=layout.bytes();
        bi.usage=TransferPlan::usage;
        if (vkCreateBuffer(source,&bi,nullptr,&pattern)!=VK_SUCCESS ||
            !allocate(gpu,source,pattern,{},VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,pattern_memory)) return false;
        bi.size=sample_bytes;
        if (vkCreateBuffer(xr,&bi,nullptr,&probes)!=VK_SUCCESS ||
            !allocate(gpu,xr,probes,{},VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,probe_memory) ||
            vkMapMemory(xr,probe_memory,0,sample_bytes,0,&mapped)!=VK_SUCCESS) return false;
        VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pi.queueFamilyIndex=family;
        if (vkCreateCommandPool(source,&pi,nullptr,&pool)!=VK_SUCCESS) return false;
        VkCommandBufferAllocateInfo a{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        a.commandPool=pool;
        a.commandBufferCount=1;
        a.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        return vkAllocateCommandBuffers(source,&a,&cmd)==VK_SUCCESS &&
               (shape!=Shape::sequential || vkAllocateCommandBuffers(source,&a,&redraw)==VK_SUCCESS) &&
               vkCreateFence(source,&fi,nullptr,&fence)==VK_SUCCESS;
    }
    static constexpr uint32_t value(unsigned frame,unsigned half) noexcept {
        const auto serial=frame+1u;
        if (half<2) return (half ? 0xe0034000u : 0xc2034200u) | serial;
        // Alternate the covered half of the quad. The old half must clear.
        return (half-2)==(frame&1u) ? 0x80104000u | serial : 0;
    }
    void transition(bool to_source) const noexcept {
        VkImageMemoryBarrier barriers[3]{};
        const auto n=right ? 3u : 2u;
        for (unsigned i=0;i<n;++i) {
            auto& b=barriers[i];
            b.sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
            b.image=i==2 ? right : i ? ui : scene;
            b.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
            b.oldLayout=to_source ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
            b.newLayout=to_source ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            b.srcAccessMask=to_source ? VK_ACCESS_TRANSFER_WRITE_BIT : 0;
            b.dstAccessMask=to_source ? VK_ACCESS_TRANSFER_READ_BIT : VK_ACCESS_TRANSFER_WRITE_BIT;
        }
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0,0,nullptr,0,nullptr,n,barriers);
    }
    // Two separate targets in one draw, or two draws into one reused
    // target. In both cases stage left before accepting any right image.
    bool eye_sources(unsigned frame,const VkBufferImageCopy (&halves)[2],VkCommandBuffer& last) noexcept {
        const bool viewport=shape==Shape::viewport_capture;
        const auto kind=redraw ? EyeTransfer::Source::sequential :
                        viewport ? EyeTransfer::Source::viewport_capture : EyeTransfer::Source::separate;
        const uint64_t first=2ull*frame+1;
        const EyeTransfer::Stamp stamp{kind,1,frame+1u,frame+1u,frame+1u};
        const EyeTransfer::Origin a{scene,1,first};
        const EyeTransfer::Origin b{right ? right : scene,right ? 2u : 1u,redraw ? first+1 : first};
        if (!pair.begin(layout,stamp,a,b)) return false;
        const auto stage=[&](unsigned eye,EyeTransfer::Origin origin) {
            const EyeTransfer::Sample sample{stamp,eye,origin,VK_FORMAT_A2B10G10R10_UNORM_PACK32,
                viewport && !eye ? layout.scene.width : layout.scene.width/2,
                layout.scene.height,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT};
            return pair.record(sample,last,link.producer.buffer,vkCmdCopyImageToBuffer);
        };
        if (!stage(0,a)) return false;
        if (redraw) {
            if (vkEndCommandBuffer(cmd)!=VK_SUCCESS) return false;
            last=redraw;
            VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            if (vkBeginCommandBuffer(last,&begin)!=VK_SUCCESS) return false;
            VkImageMemoryBarrier image{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            image.srcQueueFamilyIndex=image.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
            image.image=scene;
            image.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
            image.oldLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            image.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            image.srcAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
            image.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
            vkCmdPipelineBarrier(last,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 0,0,nullptr,0,nullptr,1,&image);
            vkCmdCopyBufferToImage(last,pattern,scene,image.newLayout,1,halves+1);
            std::swap(image.oldLayout,image.newLayout);
            std::swap(image.srcAccessMask,image.dstAccessMask);
            vkCmdPipelineBarrier(last,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 0,0,nullptr,0,nullptr,1,&image);
        }
        // The strided writes have disjoint pixels, but overlap as buffer ranges.
        VkMemoryBarrier order{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        order.srcAccessMask=order.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(last,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0,1,&order,0,nullptr,0,nullptr);
        return stage(1,b) && pair.finish(stamp);
    }
    bool submit(unsigned frame) noexcept {
        if (produced!=frame || verified!=frame || frame>=90) return false;
        if (frame && (vkWaitForFences(source,1,&fence,VK_TRUE,5000000000ull)!=VK_SUCCESS ||
                      vkResetFences(source,1,&fence)!=VK_SUCCESS)) return false;
        if (vkResetCommandPool(source,pool,0)!=VK_SUCCESS) return false;
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (vkBeginCommandBuffer(cmd,&begin)!=VK_SUCCESS) return false;
        if (frame) link.barrier(cmd,true,true);
        const auto plane_bytes=layout.scene.bytes();
        for (unsigned i=0;i<4;++i)
            vkCmdFillBuffer(cmd,pattern,i*(plane_bytes/2),plane_bytes/2,value(frame,i));
        VkMemoryBarrier filled{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        filled.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        filled.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0,1,&filled,0,nullptr,0,nullptr);
        transition(false);
        VkBufferImageCopy halves[2]{};
        for (unsigned i=0;i<2;++i) {
            halves[i]=layout.region(i);
            halves[i].bufferOffset=i*(plane_bytes/2);
            halves[i].bufferRowLength=0;
            halves[i].imageOffset.x=shape==Shape::packed ? i*layout.scene.width/2 : 0;
        }
        // A missing right capture must be detectable. Give the unused
        // viewport half the left pattern, never the expected right pixels.
        auto unused=halves[0];
        unused.imageOffset.x=layout.scene.width/2;
        vkCmdCopyBufferToImage(cmd,pattern,scene,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,shape==Shape::packed ? 2 : 1,halves);
        if (shape==Shape::viewport_capture)
            vkCmdCopyBufferToImage(cmd,pattern,scene,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&unused);
        if (right) vkCmdCopyBufferToImage(cmd,pattern,right,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,halves+1);
        auto whole=layout.region(2);
        vkCmdCopyBufferToImage(cmd,pattern,ui,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&whole);
        transition(true);
        vkCmdCopyImageToBuffer(cmd,ui,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,link.producer.buffer,1,&whole);
        auto last=cmd;
        if (shape==Shape::packed) {
            whole.bufferOffset=0;
            vkCmdCopyImageToBuffer(cmd,scene,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,link.producer.buffer,1,&whole);
        } else if (!eye_sources(frame,halves,last)) return false;
        link.barrier(last,true,false);
        if (vkEndCommandBuffer(last)!=VK_SUCCESS) return false;
        VkSubmitInfo batch[2]{{VK_STRUCTURE_TYPE_SUBMIT_INFO},{VK_STRUCTURE_TYPE_SUBMIT_INFO}};
        batch[0].commandBufferCount=1;
        batch[0].pCommandBuffers=&cmd;
        link.synchronize(batch[0],true,frame==0);
        if (redraw) {
            batch[1].commandBufferCount=1;
            batch[1].pCommandBuffers=&redraw;
            batch[1].signalSemaphoreCount=batch[0].signalSemaphoreCount;
            batch[1].pSignalSemaphores=batch[0].pSignalSemaphores;
            batch[0].signalSemaphoreCount=0;
        }
        if (vkQueueSubmit(queue,redraw ? 2 : 1,batch,fence)!=VK_SUCCESS) return false;
        ++produced;
        return true;
    }
    void sample(VkCommandBuffer target,VkImage image,unsigned plane) const noexcept {
        const auto extent=layout.region(plane).imageExtent;
        VkBufferImageCopy points[2]{};
        for (unsigned j=0;j<2;++j) {
            auto& p=points[j];
            p.bufferOffset=(plane*2+j)*sizeof(uint32_t);
            p.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
            p.imageExtent={1,1,1};
            if (j) p.imageOffset={int32_t(extent.width-1),int32_t(extent.height-1),0};
        }
        vkCmdCopyImageToBuffer(target,image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,probes,2,points);
    }
    void finish(VkCommandBuffer target) const noexcept {
        link.barrier(target,false,false);
        VkBufferMemoryBarrier host{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        host.srcQueueFamilyIndex=host.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        host.buffer=probes;
        host.size=sample_bytes;
        host.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        host.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(target,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,
                             0,0,nullptr,1,&host,0,nullptr);
    }
    bool verify(unsigned frame) noexcept {
        if (frame!=verified || produced!=frame+1) return false;
        uint32_t pixels[samples]{};
        std::memcpy(pixels,mapped,sizeof(pixels));
        for (unsigned i=0;i<samples;++i)
            if (pixels[i]!=value(frame,i<4 ? i/2 : i-2)) return false;
        ++verified;
        return true;
    }
    // Called after the XR submission fence, including the final release.
    bool shutdown() noexcept {
        if (vkWaitForFences(source,1,&fence,VK_TRUE,5000000000ull)!=VK_SUCCESS) return false;
        vkDestroyFence(source,fence,nullptr);
        vkDestroyCommandPool(source,pool,nullptr);
        vkUnmapMemory(xr,probe_memory);
        vkDestroyBuffer(xr,probes,nullptr);
        vkFreeMemory(xr,probe_memory,nullptr);
        vkDestroyBuffer(source,pattern,nullptr);
        vkFreeMemory(source,pattern_memory,nullptr);
        vkDestroyImage(source,scene,nullptr);
        vkDestroyImage(source,ui,nullptr);
        vkFreeMemory(source,scene_memory,nullptr);
        if (right) {
            vkDestroyImage(source,right,nullptr);
            vkFreeMemory(source,right_memory,nullptr);
        }
        vkFreeMemory(source,ui_memory,nullptr);
        link.destroy();
        vkDestroyDevice(source,nullptr);
        return verified==90;
    }
};
} // namespace uevr::vkprobe
