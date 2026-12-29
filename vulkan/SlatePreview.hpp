#pragma once
#include <cstdint>
#if defined(_M_X64)
#include <emmintrin.h>
#endif

namespace uevr::vkprobe {
// Approximation only. The original 10-bit target has two alpha bits. A
// transparent destination plus a partial stored alpha provides a bucket,
// not a unique solution. Reject an implausible or non-premultiplied result.
struct SlatePreview {
    static constexpr uint32_t channel(uint32_t x,unsigned shift) noexcept {
        return (x>>shift)&1023u;
    }
    // In the menu A2 stays opaque. In gameplay A2 starts clear, so the
    // final A2 bucket must corroborate the fit (half a bucket plus half
    // an RGBA8 step). Do not derive a matte from A2 alone.
    static constexpr bool coverage_matches(unsigned pre,unsigned post,unsigned coverage) noexcept {
        if (pre==3) return post==3;
        const unsigned bucket=post*85;
        return !pre && coverage<=bucket+43 && bucket<=coverage+43;
    }
    // Fit ONLY a neutral black shade or white glyph to the current
    // pixel. Use the channel with the most headroom, then require the
    // unrounded ratio to explain all three channels to 1/1023. Allow
    // up to 2/1023 after quantizing the premultiplied result to RGBA8.
    // This is a simulator matte, not a claim to know the original alpha.
    static constexpr uint32_t neutral(uint32_t base,uint32_t out) noexcept {
        const unsigned pre=base>>30, post=out>>30;
        base&=0x3fffffffu;
        out&=0x3fffffffu;
        if (base==out) return 0;
        const bool white=out>base;
        if (white) { base=~base; out=~out; }
        const auto r=channel(base,0), g=channel(base,10), b=channel(base,20);
        const auto x=channel(out,0), y=channel(out,10), z=channel(out,20);
        if (x>r || y>g || z>b) return 0;
        const unsigned span=r>=g && r>=b ? r : g>=b ? g : b;
        const unsigned result=span==r ? x : span==g ? y : z;
        if (!span) return 0;
        const unsigned t=(255*result+span/2)/span;
        if (!t || t==255 || !coverage_matches(pre,post,255-t)) return 0;
        const auto fits=[=](unsigned a,unsigned c) {
            if (a*result>c*span+span || c*span>a*result+span) return false;
            const auto value=(a*t+127)/255;
            return value<=c+2 && c<=value+2;
        };
        if (!fits(r,x) || !fits(g,y) || !fits(b,z)) return 0;
        return (255-t)*(white ? 0x01010101u : 0x01000000u);
    }
    // Scalar reference for the optional display shader (offline checks
    // only). Zero means "use opaque", not a transparent pixel.
    static constexpr unsigned tint(const uint32_t* scene,const uint32_t* composite,
                                   unsigned n,unsigned width,unsigned pixels) noexcept {
        if (!scene || !composite || width<6 || width%2 || pixels%width || n>=pixels) return 0;
        const auto a=scene[n],b=composite[n],bucket=b>>30;
        if (a>>30 || !bucket || bucket==3 || !((a^b)&0x3fffffffu) || neutral(a,b)) return 0;
        const auto mag=[](int x){return x<0 ? -x : x;};
        const auto fit=[&](unsigned step) -> int {
            const auto l=n-step,r=n+step;
            if ((scene[l]|scene[r])>>30 || composite[l]>>30!=bucket || composite[r]>>30!=bucket) return 0;
            int dx=0,dy=0;
            bool left=false,right=false;
            for (unsigned k=0;k<30;k+=10) {
                const int x=channel(scene[l],k),y=channel(scene[r],k),z=channel(a,k);
                left|=mag(x-z)>=3;
                right|=mag(y-z)>=3;
                if (mag(x-y)>dx) {
                    dx=mag(x-y);
                    dy=(x>y ? 1 : -1)*(int(channel(composite[l],k))-int(channel(composite[r],k)));
                }
            }
            if (!left || !right || dx<48 || dy<=0 || dy>=dx) return 0;
            const int opacity=((dx-dy)*255+dx/2)/dx;
            if (!coverage_matches(0,bucket,opacity)) return 0;
            for (unsigned k=0;k<30;k+=10) {
                const auto ink=[&](unsigned i){return dx*int(channel(composite[i],k))-dy*int(channel(scene[i],k));};
                const int f=ink(n),error=3*dx/2;
                if (f< -error || f>(dx-dy)*1023+error ||
                    mag(f-ink(l))>error || mag(f-ink(r))>error) return 0;
            }
            return opacity;
        };
        const unsigned x=n%(width/2);
        const int h=x && x+1<width/2 ? fit(1) : 0;
        const int v=n>=width && n<pixels-width ? fit(width) : 0;
        return h && v && mag(h-v)>4 ? 0u : unsigned(h>v ? h : v);
    }
#if defined(_M_X64)
    // Four copies of neutral() for the live simulator. Each 10-bit
    // operand occupies one half of a zero-extended 32-bit lane, so
    // madd performs a full-width product even on baseline x64.
    static __m128i neutral4(__m128i base,__m128i out) noexcept {
        const auto pick=[](__m128i mask,__m128i a,__m128i b) {
            return _mm_or_si128(_mm_and_si128(mask,a),_mm_andnot_si128(mask,b));
        };
        const auto rgb=_mm_set1_epi32(0x3fffffff);
        const auto white=_mm_cmpgt_epi32(_mm_and_si128(out,rgb),_mm_and_si128(base,rgb));
        const auto before=_mm_xor_si128(base,white), after=_mm_xor_si128(out,white);
        const auto bits=_mm_set1_epi32(1023);
        const auto r=_mm_and_si128(before,bits), x=_mm_and_si128(after,bits);
        const auto g=_mm_and_si128(_mm_srli_epi32(before,10),bits), y=_mm_and_si128(_mm_srli_epi32(after,10),bits);
        const auto b=_mm_and_si128(_mm_srli_epi32(before,20),bits), z=_mm_and_si128(_mm_srli_epi32(after,20),bits);
        const auto span=_mm_max_epi16(r,_mm_max_epi16(g,b));
        const auto result=pick(_mm_cmpeq_epi32(span,r),x,pick(_mm_cmpeq_epi32(span,g),y,z));
        const auto full=_mm_set1_epi32(255);
        const auto numerator=_mm_add_epi32(_mm_madd_epi16(result,full),_mm_srli_epi32(span,1));
        // Exact integer quotient: all inputs fit in 18 bits and a
        // non-integral quotient is at least 1/1023 from an integer.
        const auto t=_mm_cvttps_epi32(_mm_div_ps(_mm_cvtepi32_ps(numerator),
            _mm_cvtepi32_ps(_mm_max_epi16(span,_mm_set1_epi32(1)))));
        const auto fits=[&](__m128i a,__m128i c) {
            const auto within=[](__m128i delta,__m128i limit) {
                return _mm_and_si128(_mm_cmpgt_epi32(limit,delta),
                    _mm_cmpgt_epi32(limit,_mm_sub_epi32(_mm_setzero_si128(),delta)));
            };
            const auto error=_mm_sub_epi32(_mm_madd_epi16(a,result),_mm_madd_epi16(c,span));
            const auto rounded=_mm_sub_epi32(_mm_madd_epi16(a,t),_mm_madd_epi16(c,full));
            return _mm_andnot_si128(_mm_cmpgt_epi32(c,a),_mm_and_si128(
                within(error,_mm_add_epi32(span,_mm_set1_epi32(1))),
                within(rounded,_mm_set1_epi32(2*255+128))));
        };
        const auto pre=_mm_srli_epi32(base,30), post=_mm_srli_epi32(out,30);
        const auto opaque=_mm_cmpeq_epi32(_mm_and_si128(pre,post),_mm_set1_epi32(3));
        const auto fit=_mm_sub_epi32(full,t);
        const auto delta=_mm_sub_epi32(fit,_mm_madd_epi16(post,_mm_set1_epi32(85)));
        const auto hud=_mm_and_si128(_mm_cmpeq_epi32(pre,_mm_setzero_si128()),
            _mm_and_si128(_mm_cmpgt_epi32(delta,_mm_set1_epi32(-44)),_mm_cmpgt_epi32(_mm_set1_epi32(44),delta)));
        const auto range=_mm_and_si128(_mm_cmpgt_epi32(t,_mm_setzero_si128()),_mm_cmpgt_epi32(full,t));
        const auto match=_mm_and_si128(fits(r,x),_mm_and_si128(fits(g,y),fits(b,z)));
        const auto coverage=_mm_and_si128(fit,_mm_and_si128(range,_mm_and_si128(match,_mm_or_si128(opaque,hud))));
        const auto twice=_mm_or_si128(coverage,_mm_slli_epi32(coverage,8));
        return _mm_and_si128(_mm_or_si128(white,_mm_set1_epi32(-16777216)),
                             _mm_or_si128(twice,_mm_slli_epi32(twice,16)));
    }
#endif
    static constexpr unsigned minimum(uint32_t base,uint32_t out) noexcept {
        if (base==out) return 0;
        const auto delta=out>base ? out-base : base-out;
        const auto span=out>base ? 1023u-base : base;
        return (255u*delta+span-1)/span;
    }
    // Zero means keep the ordinary binary-coverage fallback.
    static constexpr uint32_t partial(uint32_t scene,uint32_t final) noexcept {
        const auto bucket=(final>>30)*85u;
        if ((scene>>30) || !bucket || bucket==255 || !((scene^final)&0x3fffffffu)) return 0;
        auto alpha=bucket;
        for (unsigned i=0;i<3;++i) {
            const auto least=minimum(channel(scene,10*i),channel(final,10*i));
            if (least>alpha) alpha=least;
        }
        if (alpha>bucket+42) return 0;
        auto packed=alpha<<24;
        for (unsigned i=0;i<3;++i) {
            const auto b=channel(scene,10*i), c=channel(final,10*i);
            const auto value=(255u*c-(255u-alpha)*b+511u)/1023u;
            if (value>alpha) return 0;
            packed|=value<<(8*i);
        }
        return packed;
    }

    static constexpr bool reproduces(uint32_t scene,uint32_t final,uint32_t pixel) noexcept {
        const auto alpha=pixel>>24;
        if (!alpha || alpha>=255) return false;
        for (unsigned i=0;i<3;++i) {
            const auto v=(pixel>>(8*i))&255;
            const auto c=channel(final,10*i);
            const auto replay=(1023u*v+(255u-alpha)*channel(scene,10*i)+127u)/255u;
            if (v>alpha || replay>c+2 || replay+2<c) return false;
        }
        return true;
    }
};
} // namespace uevr::vkprobe
