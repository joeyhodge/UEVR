#pragma once

#include <cstdint>
#include <memory>
#include <type_traits>

namespace uevr::quadview::shipping427 {
// The engine destroys the TArray with FMemory even when UEVR was the first
// to register an extension. Never publish a new[] buffer or move a live list.
template<class Entry, class Allocate>
bool reserve_extension(Entry*& data, int32_t count, int32_t& capacity, Allocate allocate) {
    static_assert(sizeof(Entry) == 16 && std::is_trivially_destructible_v<Entry>);
    if (data) {
        return count >= 0 && count < capacity && capacity <= 4096 &&
            reinterpret_cast<uintptr_t>(data) % alignof(Entry) == 0;
    }
    if (count || capacity) { return false; }
    constexpr int32_t initial = 32;
    auto* buffer = static_cast<Entry*>(allocate(initial * sizeof(Entry)));
    if (!buffer) { return false; }
    for (int32_t i=0; i<initial; ++i) { std::construct_at(buffer+i); }
    data = buffer;
    capacity = initial;
    return true;
}
} // namespace uevr::quadview::shipping427
