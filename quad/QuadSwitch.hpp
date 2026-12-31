#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>

namespace uevr::quadview {

// A game-thread Draw may finish after Present has retired its session.
// Keep the proof and generation in one word so a late writer can't win.
class PairProof {
public:
    uint64_t ticket() const { return m_word.load(std::memory_order_acquire); }
    bool load() const { return (ticket() & 1u) != 0; }
    bool ready() const { return (ticket() & 3u) == 3u; }
    uint64_t pending() const {
        const auto word = ticket();
        return (word & 3u) == 1u ? word : 0;
    }
    bool confirm(uint64_t word) {
        return m_word.compare_exchange_strong(word, word | 1u, std::memory_order_acq_rel);
    }
    bool presented(uint64_t word) {
        return (word & 3u) == 1u &&
            m_word.compare_exchange_strong(word, word | 2u, std::memory_order_acq_rel);
    }
    void retire() {
        auto word = ticket();
        while (!m_word.compare_exchange_weak(word, (word | 3u) + 1u, std::memory_order_acq_rel)) {}
    }
private:
    // bit 0: game-thread eye pair, bit 1: submitted packed projection.
    std::atomic<uint64_t> m_word{4};
};

// XR session retirement doesn't flush the Unreal render queue. Don't let a
// late four-view atlas become the first side-by-side image after a return.
class NativeReturn {
public:
    void arm() {
        std::scoped_lock guard{m_mutex};
        m_frames = {};
        m_ticket.store(++m_serial);
    }
    uint64_t ticket() const { return m_ticket.load(std::memory_order_acquire); }
    void rendered(uint64_t ticket, uint32_t frame, uintptr_t viewport, uint64_t generation, bool pair) {
        std::scoped_lock guard{m_mutex};
        if (!ticket || ticket != m_ticket.load() || !viewport) { return; }
        auto& echo = m_frames[frame % m_frames.size()];
        if (echo.viewport && echo.frame == frame) { echo.pair = false; return; }
        echo = {frame, viewport, generation, pair};
    }
    bool accept(uint32_t frame, uintptr_t viewport, uint64_t generation) {
        std::scoped_lock guard{m_mutex};
        const auto& echo = m_frames[frame % m_frames.size()];
        if (!ticket() || !viewport || !echo.pair || echo.viewport != viewport ||
            echo.frame != frame || echo.generation != generation) { return false; }
        m_ticket.store(0, std::memory_order_release);
        return true;
    }
private:
    struct Echo {
        uint32_t frame{};
        uintptr_t viewport{};
        uint64_t generation{};
        bool pair{};
    };
    std::mutex m_mutex;
    std::array<Echo, 4> m_frames{};
    uint64_t m_serial{};
    std::atomic<uint64_t> m_ticket{};
};

// No mode change in a running XrSession. Only the presentation owner consumes
// requests. An unsolicited STOPPING, EXITING or loss is NOT a user request.
enum class Change : uint8_t { idle, to_quad, to_native, exiting, stopped, drained, starting, failed };

class Switch {
public:
    Change phase() const { return m_phase.load(std::memory_order_acquire); }
    bool request(bool quad) {
        auto from = Change::idle;
        return m_phase.compare_exchange_strong(from, quad ? Change::to_quad : Change::to_native);
    }
    bool requested() const { return phase() == Change::to_quad || phase() == Change::to_native; }
    bool leaving(bool accepted) {
        const auto from = phase();
        if (!requested()) { return false; }
        m_destination = accepted && from == Change::to_quad;
        m_phase.store(accepted ? Change::exiting : Change::idle);
        return accepted;
    }
    bool stopped(bool success) {
        if (phase() != Change::exiting) { return false; }
        m_phase.store(success ? Change::stopped : Change::failed);
        return success;
    }
    bool exited() {
        if (phase() != Change::stopped) {
            if (phase() == Change::exiting) { fail(); }
            return false;
        }
        m_phase.store(Change::drained);
        return true;
    }
    bool starting() {
        if (phase() != Change::drained) { return false; }
        m_phase.store(Change::starting);
        return true;
    }
    bool destination() const { return m_destination; }
    void began(bool success) {
        if (phase() == Change::starting) { m_phase.store(success ? Change::idle : Change::failed); }
    }
    void fail() { m_phase.store(Change::failed); }
    bool input_available() const {
        const auto p = phase();
        return p == Change::idle || p == Change::to_native || p == Change::to_quad;
    }
    std::recursive_mutex input_mutex;
private:
    std::atomic<Change> m_phase{Change::idle};
    bool m_destination{}; // Accessed on the presentation thread only.
};

// Non-blocking input readers, including XInput callbacks outside the frame loop.
class Input {
public:
    explicit Input(Switch* change) {
        if (change) {
            lock = std::unique_lock{change->input_mutex, std::try_to_lock};
            allowed = lock.owns_lock() && change->input_available();
        }
    }
    explicit operator bool() const { return allowed; }
private:
    bool allowed{true};
    std::unique_lock<std::recursive_mutex> lock;
};

} // namespace uevr::quadview
