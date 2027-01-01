#pragma once
#include <Windows.h>
#include <atomic>
#include <cstring>
#include "QuadEngine.hpp"

namespace uevr::quadview::linked_detail {
inline std::atomic<Lighting> state{Lighting::disabled};

struct Array {
    uintptr_t data;
    int32_t count, capacity;
};
struct Driver {
    uintptr_t table, owner;
    float scale, upper;
};
static_assert(sizeof(Array)==16 && sizeof(Driver)==24);

template<class T> T field(uintptr_t p) {
    T value;
    std::memcpy(&value,reinterpret_cast<const void*>(p),sizeof(value));
    return value;
}
template<class T> void assign(uintptr_t p,const T& value) {
    std::memcpy(reinterpret_cast<void*>(p),&value,sizeof(value));
}

// Stack-local only. A batch of live game-thread views often shares one
// allocation region. Never retain its permissions across a call into UE.
struct WriteRegion {
    uintptr_t base{};
    size_t size{};
    bool covers(uintptr_t p, size_t n) {
        if (!p) { return false; }
        if (p-base >= size) {
            MEMORY_BASIC_INFORMATION info{};
            if (VirtualQuery(reinterpret_cast<void*>(p),&info,sizeof(info)) != sizeof(info) ||
                info.State != MEM_COMMIT || info.Protect != PAGE_READWRITE || info.Type != MEM_PRIVATE) { return false; }
            base = reinterpret_cast<uintptr_t>(info.BaseAddress);
            size = info.RegionSize;
        }
        return p-base < size && n <= size-(p-base);
    }
};

inline bool writable(uintptr_t p, size_t n) {
    return WriteRegion{}.covers(p,n);
}
} // namespace uevr::quadview::linked_detail
