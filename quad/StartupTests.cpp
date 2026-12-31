#define NOMINMAX
#include <Windows.h>
#include <safetyhook.hpp>
#include <atomic>
#include <barrier>
#include <cstdio>
#include <thread>

namespace {
// Only exercise installation on this test's own functions. Don't execute any
// hook while testing: a bad final protection must result in a test failure.
__declspec(noinline) int first(int x) { return (x + 11) * (x - 5); }
__declspec(noinline) int second(int x) { return (x + 13) * (x - 7); }
__declspec(noinline) int unused(int x) { return x; }

DWORD protection(const void* p) {
    MEMORY_BASIC_INFORMATION info{};
    return VirtualQuery(p, &info, sizeof(info)) == sizeof(info) ? info.Protect : 0;
}
}

int main() {
    using Hook = safetyhook::InlineHook;
    const auto make = [](int (*fn)(int)) {
        return Hook::create(reinterpret_cast<void*>(fn), reinterpret_cast<void*>(&unused), Hook::StartDisabled);
    };
    auto a = make(first);
    auto b = make(second);
    if (!a || !b) { return 1; }

    const auto* left = a->trampoline().data();
    const auto* right = b->trampoline().data();
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    const auto page = [&](const void* p) { return reinterpret_cast<uintptr_t>(p) / info.dwPageSize; };
    const auto original = protection(left);
    if (page(left) != page(right) || original != protection(right) ||
        (original != PAGE_EXECUTE_READ && original != PAGE_EXECUTE_READWRITE)) {
        std::fputs("expected two fixtures sharing one executable page\n", stderr);
        return 2;
    }

    std::barrier phase{2};
    std::atomic<bool> ok{true};
    const auto cycle = [&](Hook& hook) {
        for (unsigned i = 0; i < 256; ++i) {
            phase.arrive_and_wait();
            if (!hook.enable()) { ok = false; }
            phase.arrive_and_wait();
            if (!hook.disable()) { ok = false; }
            phase.arrive_and_wait();
            if (protection(left) != original || protection(right) != original) { ok = false; }
        }
    };
    std::jthread other{[&] { cycle(*b); }};
    cycle(*a);
    other.join();
    if (!ok) { std::fputs("shared page protection was not restored\n", stderr); return 3; }
    return 0;
}
