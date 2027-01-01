#include <Windows.h>
#include <array>
#include <atomic>
#include <sdk/CVar.hpp>
#include <sdk/DiscoveryMemory.hpp>
#include <spdlog/spdlog.h>
#include "QuadShadow52.hpp"

namespace uevr::quadview::shadow52 {
namespace {
std::atomic<Status> published{};

bool image(uintptr_t address, size_t n, DWORD protection) {
    MEMORY_BASIC_INFORMATION m{};
    if (!address || !VirtualQuery(reinterpret_cast<void*>(address),&m,sizeof(m)) ||
        m.AllocationBase != GetModuleHandleW(nullptr) || m.State != MEM_COMMIT || m.Type != MEM_IMAGE ||
        (m.Protect & (PAGE_GUARD|PAGE_NOACCESS)) || !(m.Protect & protection)) { return false; }
    const auto offset = address-reinterpret_cast<uintptr_t>(m.BaseAddress);
    return offset < m.RegionSize && n <= m.RegionSize-offset;
}

std::optional<Value> read() {
    try {
        auto* manager = sdk::FConsoleManager::get();
        if (!manager) { return {}; }
        const auto map = manager->get_console_objects();
        if (!map.elements || !map.count || map.count > map.capacity || map.capacity > 1'000'000) { return {}; }
        const auto p = reinterpret_cast<uintptr_t>(manager->find(L"r.Shadow.MaxNumSpotShadowCacheUpdatesPerFrame"));
        const auto memory = sdk::discovery::process_memory();
        Value result{p};
        std::array<uintptr_t,19> slots{};
        if (p < 0x10000 || p%8 || p > UINTPTR_MAX-0x58 || !memory.load(p,result.table) ||
            !image(result.table,sizeof(slots),PAGE_READONLY) || !memory.load(result.table,slots)) { return {}; }
        // Reviewed UE5.2 FConsoleVariableRef<int>. Confirm GetFlags, AsCommand,
        // Set's game-thread store and GetInt. Never read or write the render
        // thread's referenced variable directly. Set queues the engine update.
        const auto matches = [&](unsigned slot, unsigned offset, const auto& bytes) {
            auto actual = bytes;
            return image(slots[slot],offset+sizeof(actual),PAGE_EXECUTE_READ) &&
                memory.load(slots[slot]+offset,actual) && actual==bytes;
        };
        if (!matches(3,0,std::array<uint8_t,4>{0x8b,0x41,0x18,0xc3}) ||
            !matches(14,0,std::array<uint8_t,3>{0x33,0xc0,0xc3}) ||
            !matches(16,0x0f,std::array<uint8_t,13>{0x48,0x8b,0xea,0x41,0x8b,0xf8,0x41,0x8b,0xd0,0x48,0x8b,0xd9,0xe8}) ||
            !matches(16,0x37,std::array<uint8_t,4>{0x89,0x43,0x50,0xe8}) ||
            !matches(16,0x43,std::array<uint8_t,12>{0x44,0x8b,0x43,0x18,0x48,0x8d,0x53,0x50,0x48,0x8b,0x4b,0x48}) ||
            !matches(18,0,std::array<uint8_t,4>{0x8b,0x41,0x50,0xc3}) ||
            !memory.load(p+0x18,result.flags) || !memory.load(p+0x48,result.backing) ||
            !image(result.backing,4,PAGE_READWRITE|PAGE_WRITECOPY) || !memory.load(p+0x50,result.value)) { return {}; }
        return result;
    } catch (...) { return {}; }
}

bool set(const Value& expected, int value) {
    try {
        if (read() != expected) { return false; }
        auto* variable = reinterpret_cast<sdk::IConsoleVariable*>(expected.object);
        return variable->Set(value ? L"-1" : L"0",0); // preserve SetByConstructor
    } catch (...) { return false; }
}
} // namespace

bool tick(bool enable) {
    static Lease lease{};
    if (!enable && !lease.requested && !lease.owned) { return false; }
    const auto previous = lease.status;
    const auto next = lease.tick(enable,read,set);
    if (previous != next) {
        published.store(next);
        SPDLOG_INFO("[QuadViews] UE5.2 spot shadow cache: {}",status_text());
    }
    return lease.requested || (lease.owned && lease.retries);
}

const char* status_text() {
    switch (published.load()) {
    case Status::limited: return "Spotlight cache resize limit applied.";
    case Status::declined: return "No change: existing override or unverified shadow control.";
    case Status::pending: return "Shadow control readback or restoration pending.";
    case Status::external: return "External shadow setting change detected; left untouched.";
    case Status::restored: return "Original spotlight cache setting restored.";
    default: return "Requires active linked Quad.";
    }
}
} // namespace uevr::quadview::shadow52
