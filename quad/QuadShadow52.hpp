#pragma once

#include <cstdint>
#include <optional>

namespace uevr::quadview::shadow52 {

// Only the unmodified UE5.2 constructor default. Scalability may also
// set Preview at registration. Do not displace any other priority.
struct Value {
    uintptr_t object{}, table{}, backing{};
    uint32_t flags{};
    int32_t value{};
    bool operator==(const Value&) const = default;
    bool available() const {
        return object && table && backing && value == -1 && (flags == 0x60 || flags == 0x160);
    }
};

enum class Status { idle, limited, declined, pending, restored, external };

// Game-thread only. No lookup in steady state. Reacquire the console object on
// both edges; an address alone is not evidence that we still own this value.
struct Lease {
    std::optional<Value> owned;
    bool requested{};
    unsigned retries{};
    Status status{};

    template<class Read, class Set>
    Status tick(bool enable, Read&& read, Set&& set) {
        if (requested == enable && (enable || !owned || !retries)) { return status; }
        requested = enable;
        if (!enable && !owned) { return status = Status::idle; }
        if (enable && !owned) {
            const auto original = read();
            if (!original || !original->available()) { return status = Status::declined; }
            auto applied = *original;
            applied.value = 0;
            // Track a possible successful write even if the immediate readback fails.
            owned = applied;
            retries = 3;
            if (!set(*original,0)) {
                owned.reset();
                return status = Status::declined;
            }
            const auto after = read();
            if (!after) { return status = Status::pending; }
            if (*after == applied) { return status = Status::limited; }
            owned.reset();
            return status = Status::declined;
        }
        const auto current = read();
        if (!current) {
            if (retries) { --retries; }
            return status = Status::pending;
        }
        if (*current != *owned) {
            owned.reset();
            return status = Status::external;
        }
        if (enable) { return status = Status::limited; }
        if (retries) { --retries; }
        set(*current,-1);
        const auto after = read();
        if (!after || *after == *owned) { return status = Status::pending; }
        auto original = *owned;
        original.value = -1;
        owned.reset();
        return status = *after == original ? Status::restored : Status::external;
    }
};

bool tick(bool enable);
const char* status_text();

} // namespace uevr::quadview::shadow52
