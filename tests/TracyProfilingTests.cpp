#include <winsock2.h>
#include <windows.h>
#include <iphlpapi.h>
#include <iostream>
#include <vector>
#include <cstdint>

namespace {
// This process has no other listeners. Verify the actual socket, not just a
// configuration constant, before testing the DLL's process-lifetime policy.
int listeners() {
    DWORD bytes{};
    const auto first = GetExtendedTcpTable(nullptr, &bytes, FALSE, AF_INET, TCP_TABLE_OWNER_PID_LISTENER, 0);
    if (first != ERROR_INSUFFICIENT_BUFFER || bytes == 0) { return -1; }
    std::vector<uint64_t> storage;
    bool complete{};
    for (int attempt = 0; attempt < 5; ++attempt) {
        storage.resize((bytes + sizeof(uint64_t) - 1) / sizeof(uint64_t));
        const auto status = GetExtendedTcpTable(storage.data(), &bytes, FALSE, AF_INET, TCP_TABLE_OWNER_PID_LISTENER, 0);
        if (status == NO_ERROR) { complete = true; break; }
        if (status != ERROR_INSUFFICIENT_BUFFER) { return -1; }
    }
    if (!complete) { return -1; }
    const auto* table = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(storage.data());
    int count{};
    for (DWORD i = 0; i < table->dwNumEntries; ++i) {
        const auto& entry = table->table[i];
        if (entry.dwOwningPid != GetCurrentProcessId()) { continue; }
        if (entry.dwLocalAddr != 0x0100007f) { return -1; } // 127.0.0.1 in network byte order
        ++count;
    }
    return count;
}
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 2 && argc != 3) { return 1; }
    const auto module = LoadLibraryW(argv[1]);
    if (!module) { return 2; }
    const auto start = reinterpret_cast<int(*)()>(GetProcAddress(module, "fixture_start"));
    const auto frame = reinterpret_cast<void(*)()>(GetProcAddress(module, "fixture_frame"));
    if (!start || !frame || start() != 0) { return 3; }

    int count{};
    for (int i = 0; i < 200; ++i) {
        count = listeners();
        if (count < 0) { return 4; }
        if (!UEVR_EXPECT_TRACY || count > 0) { break; }
        Sleep(25);
    }
    if ((count > 0) != (UEVR_EXPECT_TRACY != 0)) { return 5; }

    // An optional argument keeps the synthetic workload alive for a real
    // capture/export smoke test. CTest always uses the short path.
    const DWORD deadline_ms = argc == 3 ? 15000 : 50;
    const auto deadline = GetTickCount64() + deadline_ms;
    do { frame(); } while (GetTickCount64() < deadline);

    if (!FreeLibrary(module)) { return 6; }
    HMODULE still_loaded{};
    const bool resident = GetModuleHandleExW(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(module), &still_loaded) != FALSE;
    if (resident != (UEVR_EXPECT_TRACY != 0)) { return 7; }

    std::cout << "Tracy fixture: " << (UEVR_EXPECT_TRACY ? "on-demand loopback, pinned" : "compiled out, no listener")
              << '\n';
    return 0;
}
