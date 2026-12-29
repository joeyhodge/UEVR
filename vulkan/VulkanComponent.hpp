#pragma once
#include "LiveFrame.hpp"
#include "SlatePreview.hpp"
#if defined(_M_X64)
#include <emmintrin.h>
#endif

namespace uevr::vkprobe {
// OpenXR consumer: no direct access to Unreal, its command queues or its
// synchronization primitives. All metadata is copied under mailbox ownership.
struct VulkanComponent {
    LiveChannel channel;
    FrameHeader header{};
    char uuid[VK_UUID_SIZE * 2 + 1]{};
    uint32_t api{};
    LONG owner{};
    uint64_t generation{}, source{}, last{};
    uint64_t timestamp{};
    unsigned distinct{}, overlays{}, verified{}, covered_pixels{};
    bool dark{};
    bool tracking{};
    bool rgba_preview{};
    bool gpu_mode{};
    bool factory_preview{};
    uint64_t transfer_serial{};
    uint64_t fitted{}, matte_pixels{};
    GpuOffer offer{};
    uint64_t changed{},alpha_changed{},transparent_base{},partial_alpha{},reconstructed{};
    // Sampled diagnostics only. A2 cannot represent a full Slate alpha plane.
    bool inspect_alpha(const unsigned char* planes,unsigned char* expected=nullptr) noexcept {
        const auto bytes=header.bytes();
        for (uint32_t i=0;i<bytes;i+=4) {
            uint32_t before{},after{};
            std::memcpy(&before,planes+i,4);
            std::memcpy(&after,planes+bytes+i,4);
            if (!((before^after)&0x3fffffffu)) continue;
            ++changed;
            alpha_changed+=(before>>30)!=(after>>30);
            transparent_base+=(before>>30)==0;
            partial_alpha+=(after>>30)==1 || (after>>30)==2;
            if (expected) {
                const auto pixel=SlatePreview::partial(before,after);
                if (!pixel) continue;
                if (!SlatePreview::reproduces(before,after,pixel)) return false;
                ++reconstructed;
                std::memcpy(expected+i,&pixel,4);
            }
        }
        return true;
    }
    PoseHistory poses{};
    unsigned rejected{};
    bool send(TrackingSample& s,bool reset_origin=false) noexcept {
        s.sequence = poses.sequence + 1;
        s.tick = FrameClock::now(channel.frame->streaming_version());
        if (poses.sequence && !reset_origin) {
            std::memcpy(s.origin, poses.latest().origin, sizeof(s.origin));
        } else {
            s.origin[0] = (s.eyes[0].x + s.eyes[1].x) * .5f;
            s.origin[1] = (s.eyes[0].y + s.eyes[1].y) * .5f;
            s.origin[2] = (s.eyes[0].z + s.eyes[1].z) * .5f;
        }
        auto& f = *channel.frame;
        if (!s.valid() || f.stopped()) return false;
        for (unsigned retry = 0; retry != 3; ++retry) {
            if (f.exchange_pose(s, true)) {
                poses.remember(s);
                return true;
            }
            SwitchToThread();
        }
        return false;
    }

    // A changed pixel is the *composited* color, not an unblended Slate texel.
    // Only a simulator preview; translucent edges retain their original matte.
    static uint32_t preview(uint32_t scene, uint32_t composited) noexcept {
        return ((scene ^ composited) & 0x3fffffffu) ? composited | 0xc0000000u : 0u;
    }

    // Only for the optional RGBA8 overlay preview. 10-bit scene pixels
    // remain unchanged; this does not infer Slate alpha from RGB.
    static constexpr uint32_t rgba8(uint32_t packed) noexcept {
        const auto byte=[](uint32_t x) { return ((x&1023u)*255u+511u)/1023u; };
        return packed ? 0xff000000u | byte(packed) | (byte(packed>>10)<<8) | (byte(packed>>20)<<16) : 0;
    }

    static constexpr bool readback_required(bool sampled, unsigned index, unsigned count) noexcept {
        return index < count && (!sampled || index % 15 == 0 || index == count - 1);
    }

    // The simulator must send poses before there can be a first game
    // image. Pin the PID, device, API, generation and layout ahead of
    // time, then latch the source only from an accepted tracked pair.
    bool bind_factory(const char* id,bool external=false) noexcept {
        if (!id || std::strlen(id)!=sizeof(uuid)-1 ||
            std::strspn(id,"0123456789abcdef")!=sizeof(uuid)-1 ||
            !channel.frame || last || source || owner || gpu_mode) return false;
        const auto& f=*channel.frame;
        const auto size=f.header;
        const auto serial=f.generation;
        if (f.camera_test!=2 || !f.camera_pid || DWORD(f.owner)!=f.camera_pid || f.tracking!=1 ||
            f.factory_gpu!=unsigned(external) || bool(f.offer.size)!=external ||
            f.gpu_ready || f.transfer_serial || !serial || !LiveFrame::factory_extent(size)) return false;
        if (external) {
            gpu_mode=true;
            offer=f.offer;
            transfer_serial=1;
        }
        header=size;
        api=VK_API_VERSION_1_3;
        generation=serial;
        owner=f.owner;
        std::memcpy(uuid,id,sizeof(uuid));
        tracking=rgba_preview=factory_preview=true;
        return true;
    }

    // Read the two mailbox planes once, writing directly to the two mapped
    // upload regions. Never read the upload allocation to compute the matte.
    template<bool rgba=false,bool neutral=false>
    void prepare(unsigned char* upload, const unsigned char* planes, uint32_t bytes) noexcept {
        static_assert(!neutral || rgba);
        auto* ui = upload + 3ull * bytes;
        covered_pixels = 0;
        uint32_t i = 0;
#if defined(_M_X64)
        const auto alpha = _mm_set1_epi32(-1073741824);
        auto count = _mm_setzero_si128();
        auto partial = _mm_setzero_si128();
        for (; i + 16 <= bytes; i += 16) {
            const auto pre = _mm_loadu_si128(reinterpret_cast<const __m128i*>(planes + i));
            const auto post = _mm_loadu_si128(reinterpret_cast<const __m128i*>(planes + bytes + i));
            const auto changed = _mm_andnot_si128(alpha, _mm_xor_si128(pre, post));
            const auto mask = _mm_cmpgt_epi32(changed, _mm_setzero_si128());
            _mm_storeu_si128(reinterpret_cast<__m128i*>(upload + i), pre);
            if constexpr (neutral) {
                // Most gameplay pixels have no HUD. Clear rather than reuse the last quad.
                if (!_mm_movemask_epi8(mask)) {
                    _mm_storeu_si128(reinterpret_cast<__m128i*>(ui + i),_mm_setzero_si128());
                    continue;
                }
            }
            count = _mm_sub_epi32(count, mask);
            auto color=_mm_or_si128(post,alpha);
            if constexpr (rgba) {
                const auto byte=[](__m128i v) {
                    v=_mm_and_si128(v,_mm_set1_epi32(1023));
                    // Exact rounded v*255/1023 for the 10-bit domain.
                    const auto x=_mm_add_epi32(_mm_sub_epi32(_mm_slli_epi32(v,8),v),_mm_set1_epi32(511));
                    return _mm_srli_epi32(_mm_add_epi32(_mm_add_epi32(x,_mm_set1_epi32(1)),
                                                         _mm_srli_epi32(x,10)),10);
                };
                const auto rg=_mm_or_si128(byte(post),_mm_slli_epi32(byte(_mm_srli_epi32(post,10)),8));
                const auto ba=_mm_or_si128(_mm_slli_epi32(byte(_mm_srli_epi32(post,20)),16),_mm_set1_epi32(-16777216));
                color=_mm_or_si128(rg,ba);
                if constexpr (neutral) {
                    const auto shade=SlatePreview::neutral4(pre,post);
                    const auto fallback=_mm_cmpeq_epi32(shade,_mm_setzero_si128());
                    color=_mm_or_si128(_mm_and_si128(fallback,color),shade);
                    partial=_mm_sub_epi32(partial,_mm_andnot_si128(fallback,mask));
                }
            }
            _mm_storeu_si128(reinterpret_cast<__m128i*>(ui + i), _mm_and_si128(mask,color));
        }
        count = _mm_add_epi32(count, _mm_srli_si128(count, 8));
        covered_pixels = _mm_cvtsi128_si32(_mm_add_epi32(count, _mm_srli_si128(count, 4)));
        if constexpr (neutral) {
            partial=_mm_add_epi32(partial,_mm_srli_si128(partial,8));
            fitted+=_mm_cvtsi128_si32(_mm_add_epi32(partial,_mm_srli_si128(partial,4)));
        }
#endif
        for (; i < bytes; i += 4) {
            uint32_t pre{}, post{};
            std::memcpy(&pre, planes + i, 4);
            std::memcpy(&post, planes + bytes + i, 4);
            auto pixel = preview(pre, post);
            if constexpr (rgba) pixel=rgba8(pixel);
            if constexpr (neutral) {
                if (const auto shade=SlatePreview::neutral(pre,post)) { pixel=shade; ++fitted; }
            }
            covered_pixels += pixel != 0;
            std::memcpy(upload + i, &pre, 4);
            std::memcpy(ui + i, &pixel, 4);
        }
        if constexpr (neutral) matte_pixels+=covered_pixels;
        uint32_t bright{};
        for (uint32_t offset = 0; offset < bytes; offset += 256) {
            uint32_t pre{};
            std::memcpy(&pre, planes + offset, 4);
            bright += (pre & 0x3c0f03c0u) != 0;
        }
        dark = bright < bytes / 25600;
    }

    // In streaming mode no CPU upload area exists. A late GPU offer must
    // still be acquired and returned, without displaying either plane.
    bool discard_only{};
    bool acquire(unsigned char* upload, uint64_t timeout,bool streaming=false) noexcept {
        auto& f = *channel.frame;
        if (streaming && (!gpu_mode || !tracking || upload ||
            !f.streaming_version())) return false;
        const bool receiving=streaming || upload;
        discard_only=false;
        const auto start = GetTickCount64();
        while (!f.stopped() && (!timeout || GetTickCount64() - start < timeout)) {
            if (!f.take(LiveFrame::ready, LiveFrame::reading)) {
                if (!timeout) break;
                Sleep(1); continue;
            }
            const auto frame = f.header;
            const bool initial=factory_preview && !source;
            if ((f.tracking != LONG(tracking)) || !LiveFrame::supports(frame) ||
                (factory_preview && (!receiving || f.camera_test!=2 || f.camera_pid!=DWORD(owner) ||
                    f.factory_gpu!=unsigned(gpu_mode) || f.gpu_ready!=LONG(gpu_mode) ||
                    (gpu_mode ? f.transfer_serial!=transfer_serial+1 : f.transfer_serial!=0))) ||
                gpu_mode != (f.offer.size!=0) || (gpu_mode && (!tracking || (!factory_preview && f.serial!=last+1))) ||
                !f.owner || !f.source || !f.generation || f.serial <= last ||
                f.uuid[sizeof(uuid) - 1] || std::strspn(f.uuid, "0123456789abcdef") != sizeof(uuid) - 1 ||
                (f.api != VK_API_VERSION_1_1 && f.api != VK_API_VERSION_1_3)) {
                f.close();
                return false;
            }
            if (!receiving) {
                header = frame;
                source = f.source;
                generation = f.generation;
                api = f.api;
                owner = f.owner;
                offer = f.offer;
                std::memcpy(uuid, f.uuid, sizeof(uuid));
            } else if (f.owner != owner || f.generation != generation || (!initial && f.source != source) ||
                       (gpu_mode && (f.gpu_ready!=1 || f.offer.size!=offer.size ||
                        f.offer.alignment!=offer.alignment || f.offer.type!=offer.type ||
                        std::memcmp(f.offer.driver,offer.driver,VK_UUID_SIZE))) ||
                       f.api != api || std::memcmp(uuid, f.uuid, sizeof(uuid)) ||
                       frame.width != header.width || frame.height != header.height || frame.format != header.format) {
                f.close();
                return false;
            }
            last = f.serial;
            if (gpu_mode) transfer_serial=factory_preview ? f.transfer_serial : last;
            const auto now = FrameClock::now(f.streaming_version());
            if (!FrameClock::within(f.timestamp,now,250) || (receiving && tracking && !poses.accept(f.rendered, now))) {
                if (tracking && ++rejected <= 6) std::fprintf(stderr,
                    "Discard serial=%llu game=%llu pose=%llu image_ms=%llu pose_ms=%llu\n",
                    f.serial, f.rendered.frame, f.rendered.sample.sequence, FrameClock::ms(f.timestamp,now),
                    FrameClock::ms(f.rendered.sample.tick,now));
                if (streaming && FrameClock::ordered(f.timestamp,now) &&
                    FrameClock::ordered(f.rendered.sample.tick,now) &&
                    !fresh_pose(f.rendered.sample.tick,now)) {
                    discard_only=true;
                    return true;
                }
                // A skipped GPU serial cannot be recycled through the CPU
                // mailbox. Close, rather than issuing an unsatisfied wait.
                if (gpu_mode) { f.close(); return false; }
                InterlockedExchange(&f.state, LiveFrame::available);
                continue;
            }
            if (receiving) {
                if (initial) source=f.source;
                if (gpu_mode) {
                    timestamp=f.timestamp;
                    return !f.stopped(); // Hold reading through return fence.
                }
                if (factory_preview) {
                    prepare<true,true>(upload,f.pixels,frame.bytes());
                } else if (rgba_preview) prepare<true>(upload, f.pixels, frame.bytes());
                else prepare(upload, f.pixels, frame.bytes());
                timestamp = f.timestamp;
            }
            InterlockedExchange(&f.state, LiveFrame::available);
            return !f.stopped();
        }
        return false;
    }
    bool verify(const unsigned char* memory) noexcept {
        const auto bytes = header.bytes();
        const auto* left = memory + bytes;
        const auto* right = memory + 2 * bytes;
        if (!matches_emulated_eyes(header, {memory, bytes}, {left, bytes / 2}, {right, bytes / 2}, false) ||
            std::memcmp(memory + 3 * bytes, memory + 4 * bytes, bytes)) return false;
        distinct += (std::memcmp(left, right, bytes / 2) != 0);
        overlays += covered_pixels != 0;
        ++verified;
        return true;
    }
    ~VulkanComponent() { if (channel.frame) channel.frame->close(); }
};
} // namespace uevr::vkprobe
