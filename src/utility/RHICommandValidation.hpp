#pragma once

#include "SceneStateImagePages.hpp"

namespace utility::rhi_command_validation {
// Called only after validating the writable command itself. A pending
// command may already point into UEVR, so validate each address afresh.
template<class Readable, class ModuleOwned, class Executable>
bool check_dispatch(uintptr_t table, const char*& reason,
    const scene_state_validation::ImagePages& pages,
    Readable readable, ModuleOwned module_owned, Executable executable) {
    const bool image_slot = pages.query && pages.resident(table, false);
    if ((!image_slot && !readable(table, sizeof(uintptr_t))) || !module_owned(table)) {
        reason = "vtable is not module-owned";
        return false;
    }

    uintptr_t execute{};
    if (image_slot) {
        // Do not retry a failed protected read with a raw dereference.
        SIZE_T copied{};
        if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(table),
                &execute, sizeof(execute), &copied) || copied != sizeof(execute)) {
            reason = "could not read first vtable entry";
            return false;
        }
    } else {
        execute = *reinterpret_cast<const uintptr_t*>(table);
    }
    if (!(pages.query && pages.resident(execute, true)) && !executable(execute, 1)) {
        reason = "first vtable entry is not executable";
        return false;
    }
    reason = nullptr;
    return true;
}
}
