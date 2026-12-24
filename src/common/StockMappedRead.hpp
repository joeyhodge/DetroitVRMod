#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(_MSC_VER) && defined(_M_X64)
#include <intrin.h>
#include <smmintrin.h>
#endif

namespace detroitvr {
// The caller owns the mapping, synchronization and range checks. Never
// widen a small selector read or touch another suballocation for alignment.
inline void copy_mapped_input(void* output,const void* input,size_t bytes) noexcept {
#if defined(_MSC_VER) && defined(_M_X64)
    if(bytes>=256) {
        static const bool sse41=[] {
            int info[4]{};
            __cpuid(info,1);
            return (info[2] & (1<<19))!=0;
        }();
        if(sse41) {
            auto* dst=static_cast<std::byte*>(output);
            auto* src=static_cast<const std::byte*>(input);
            // MOVNTDQA can fetch a complete WC line instead of paying
            // uncached latency for every load. Consume the line in order.
            const size_t prefix=(64-(reinterpret_cast<uintptr_t>(src)&63u))&63u;
            _mm_mfence();
            if(prefix) std::memcpy(dst,src,prefix);
            size_t pos=prefix;
            for(;bytes-pos>=64;pos+=64) {
                auto* in=reinterpret_cast<__m128i*>(const_cast<std::byte*>(src+pos));
                const auto a=_mm_stream_load_si128(in);
                const auto b=_mm_stream_load_si128(in+1);
                const auto c=_mm_stream_load_si128(in+2);
                const auto d=_mm_stream_load_si128(in+3);
                auto* out=reinterpret_cast<__m128i*>(dst+pos);
                _mm_storeu_si128(out,a);
                _mm_storeu_si128(out+1,b);
                _mm_storeu_si128(out+2,c);
                _mm_storeu_si128(out+3,d);
            }
            if(pos<bytes) std::memcpy(dst+pos,src+pos,bytes-pos);
            _mm_mfence();
            return;
        }
    }
#endif
    std::memcpy(output,input,bytes);
}
}
