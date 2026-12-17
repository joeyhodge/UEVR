#include "mods/vr/SlateRDGPoseHandoff.hpp"
#include "mods/vr/SlateRDGContracts.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <vector>

using namespace uevr::slate_rdg_handoff;

static int g_failures = 0;

static void expect(bool ok, const char* message) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++g_failures;
    }
}

// ---- policy, call by call -----------------------------------------------------------------------------------------

// One RenderTexture call: decide, and when told to hook, report whether the hook took the command.
static Action call(State& s, uint32_t frame, Candidate c, bool hook_ok = true) {
    const auto a = decide(s, frame, c);
    if (a == Action::HookCommand) {
        return note_hook_result(s, frame, hook_ok);
    }
    return a;
}

static void test_dedup_verified_only() {
    State s{};
    expect(call(s, 10, Candidate::Available) == Action::Done, "hooked");
    expect(call(s, 10, Candidate::Available) == Action::Skip, "repeat of a carried frame skipped");
    expect(call(s, 10, Candidate::None) == Action::Skip, "repeat without a command skipped");

    State d{};
    expect(call(d, 10, Candidate::None) == Action::EnqueueDirect, "no command: direct");
    expect(call(d, 10, Candidate::None) == Action::EnqueueDirect, "repeat without a command: direct again");
    expect(d.counters.direct == 2, "both direct publications counted");
}

static void test_rejected_hook() {
    State s{};
    expect(call(s, 10, Candidate::Available, false) == Action::EnqueueDirect, "rejected, nothing pending: direct");
    expect(s.pending == 0, "rejected command is not pending");
    expect(call(s, 10, Candidate::Available) == Action::Done, "same frame retried and hooked");

    State p{};
    expect(call(p, 10, Candidate::Available) == Action::Done, "frame 10 hooked");
    expect(call(p, 11, Candidate::Available, false) == Action::Drop, "rejected while 10 pending: dropped");
    expect(p.pending == 1, "only frame 10 pending");
}

static void test_already_hooked_drops() {
    State s{};
    expect(call(s, 10, Candidate::Available) == Action::Done, "frame 10 hooked");
    expect(call(s, 11, Candidate::AlreadyHooked) == Action::Drop, "delayed drain: frame 11 dropped, no relabel");
    expect(call(s, 11, Candidate::AlreadyHooked) == Action::Drop, "repeat of a dropped frame dropped");
    expect(s.counters.dropped == 1, "a dropped frame counts once");
}

static void test_pending_blocks_direct() {
    State s{};
    expect(call(s, 10, Candidate::Available) == Action::Done, "frame 10 hooked");
    expect(call(s, 11, Candidate::None) == Action::Drop, "no command while 10 pending: dropped, not direct");
    expect(on_command_executed(s, 10), "command 10 publishes");
    expect(call(s, 12, Candidate::None) == Action::EnqueueDirect, "nothing pending: direct");
}

static void test_render_ahead_hooks_next() {
    // Normal render-ahead: frame 10's command was dispatched but has not run when frame 11's RenderTexture finds a new
    // command on the immediate list. Both are hooked; they run in order.
    State s{};
    expect(call(s, 10, Candidate::Available) == Action::Done, "frame 10 hooked");
    expect(call(s, 11, Candidate::Available) == Action::Done, "frame 11 hooked while 10 pending");
    expect(s.pending == 2, "two pending");
    expect(on_command_executed(s, 10), "10 publishes");
    expect(on_command_executed(s, 11), "11 publishes");
    expect(s.pending == 0, "none pending");
}

static void test_stale_command() {
    State s{};
    expect(call(s, 10, Candidate::Available) == Action::Done, "frame 10 hooked");
    // 10's command is discarded and never runs; after LOST_AFTER_FRAMES it stops blocking direct publication
    for (uint32_t f = 11; f <= 10 + LOST_AFTER_FRAMES; ++f) {
        expect(call(s, f, Candidate::None) == Action::Drop, "blocked while 10 counts as pending");
    }
    expect(call(s, 11 + LOST_AFTER_FRAMES, Candidate::None) == Action::EnqueueDirect, "10 counted lost, direct again");
    expect(s.counters.lost == 1, "one lost");
    expect(!on_command_executed(s, 10), "a late run of 10 does not publish over the newer frame");
    expect(s.counters.stale == 1, "counted stale");
}

static void test_pending_capacity() {
    State s{};
    for (uint32_t f = 0; f < MAX_PENDING + 2; ++f) {
        expect(call(s, f, Candidate::Available) == Action::Done, "hooked");
    }
    // none ran: the oldest expire as lost once they are LOST_AFTER_FRAMES behind; the count stays bounded
    expect(s.pending <= LOST_AFTER_FRAMES + 1 && s.pending <= MAX_PENDING, "pending stays bounded");
    expect(s.counters.lost + s.pending == MAX_PENDING + 2, "every hooked frame is pending or counted lost");
}

static void test_wraparound() {
    State s{};
    expect(call(s, UINT32_MAX, Candidate::Available) == Action::Done, "hooked at UINT32_MAX");
    expect(on_command_executed(s, UINT32_MAX), "published");
    expect(call(s, 0, Candidate::None) == Action::EnqueueDirect, "0 follows UINT32_MAX");
    expect(!on_command_executed(s, UINT32_MAX), "UINT32_MAX is older than 0");
}

// ---- frame number restarts (level loads) -------------------------------------------------------------------------

// frames from..to hooked and run in order (to may be UINT32_MAX, so the loop ends on f == to, not f <= to)
static void run_frames(State& s, uint32_t from, uint32_t to) {
    for (uint32_t f = from;; ++f) {
        call(s, f, Candidate::Available);
        on_command_executed(s, f);
        if (f == to) {
            break;
        }
    }
}

static void test_reset_new_sequence() {
    State s{};
    run_frames(s, 400, 436);
    expect(call(s, 1, Candidate::Available) == Action::Done, "frame 1 after 436: hooked");
    expect(s.counters.resets == 1, "the step back from 436 to 1 starts a new sequence");
    expect(on_command_executed(s, 1), "frame 1 publishes (not stale against 436)");
    run_frames(s, 2, 10);
    expect(s.counters.stale == 0, "nothing stale after the reset");
    expect(s.last_published == 10, "the new sequence publishes as usual");
}

static void test_reset_distance_boundary() {
    State a{};
    run_frames(a, 100, 164);
    call(a, 164 - RESET_DISTANCE, Candidate::Available);
    expect(a.counters.resets == 0, "exactly RESET_DISTANCE back is not a reset");
    expect(!on_command_executed(a, 164 - RESET_DISTANCE), "and that frame is stale");

    State b{};
    run_frames(b, 100, 164);
    call(b, 164 - RESET_DISTANCE - 1, Candidate::Available);
    expect(b.counters.resets == 1, "one more frame back is a reset");
}

static void test_small_reversal_still_stale() {
    State s{};
    run_frames(s, 10, 11);
    expect(call(s, 9, Candidate::Available) == Action::Done, "a late callback for 9 after 11: hooked");
    expect(s.counters.resets == 0, "two frames back is not a reset");
    expect(!on_command_executed(s, 9), "9 is stale against 11");
    expect(s.counters.stale == 1, "counted stale");
}

static void test_wrap_is_not_reset() {
    State s{};
    run_frames(s, UINT32_MAX - 3, UINT32_MAX);
    run_frames(s, 0, 3);
    expect(s.counters.resets == 0, "a 32-bit wrap goes forward");
    expect(s.counters.stale == 0, "nothing stale across the wrap");
    expect(s.last_published == 3, "frames after the wrap publish");
}

static void test_reset_old_command_runs_first() {
    // 435 and 436 hooked, not run yet; the level load restarts the number; the old commands run before frame 1's
    State s{};
    run_frames(s, 400, 434);
    call(s, 435, Candidate::Available);
    call(s, 436, Candidate::Available);
    expect(call(s, 1, Candidate::Available) == Action::Done, "frame 1 hooked");
    expect(s.old_pending == 2 && s.pending == 1, "435 and 436 are old, 1 is pending");
    expect(on_command_executed(s, 435), "old 435 runs before anything new was published: publishes (its own Present)");
    expect(on_command_executed(s, 436), "old 436 likewise");
    expect(on_command_executed(s, 1), "1 is not stale against the old 436");
    run_frames(s, 2, 5);
    expect(s.counters.stale == 0, "nothing stale");
    expect(s.last_published == 5, "the new sequence goes on");
}

static void test_reset_old_command_runs_after_new() {
    // an old command that runs after the new sequence published must not publish its old poses
    State s{};
    run_frames(s, 400, 435);
    call(s, 436, Candidate::Available);
    call(s, 1, Candidate::Available);
    expect(on_command_executed(s, 1), "1 publishes");
    expect(!on_command_executed(s, 436), "old 436 after 1: stale");
    expect(s.last_published == 1, "436 does not become the reference");
    run_frames(s, 2, 5);
    expect(s.counters.stale == 1, "only 436 stale");
    expect(s.last_published == 5, "the new sequence goes on");
}

static void test_reset_old_command_lost() {
    // an old command that never runs is lost; if it runs much later it still publishes nothing
    State s{};
    run_frames(s, 400, 435);
    call(s, 436, Candidate::Available);
    for (uint32_t f = 1; f <= 1 + LOST_AFTER_FRAMES; ++f) {
        expect(call(s, f, Candidate::None) == Action::Drop, "direct blocked while old 436 is pending");
    }
    expect(call(s, 2 + LOST_AFTER_FRAMES, Candidate::None) == Action::EnqueueDirect, "436 lost, direct again");
    expect(s.counters.lost == 1, "one lost");
    expect(!on_command_executed(s, 436), "a lost command never publishes");
    expect(call(s, 3 + LOST_AFTER_FRAMES, Candidate::None) == Action::EnqueueDirect, "direct goes on");
    expect(s.last_published == 3 + LOST_AFTER_FRAMES, "436 never became the reference");
}

static void test_late_old_callback() {
    // the worker drains a callback for the old frame 437 after the reset: dropped, no second reset
    State s{};
    run_frames(s, 400, 436);
    run_frames(s, 1, 2);
    expect(call(s, 437, Candidate::Available) == Action::Drop, "late old callback dropped");
    expect(s.pending == 0, "not hooked");
    run_frames(s, 3, 6);
    expect(s.counters.resets == 1, "still one reset");
    expect(s.counters.stale == 0, "nothing stale");
    expect(s.last_published == 6, "the new sequence goes on");
}

static void test_second_reset() {
    State s{};
    run_frames(s, 400, 436);
    run_frames(s, 1, 1641);
    run_frames(s, 1, 10);
    expect(s.counters.resets == 2, "two level loads, two resets");
    expect(s.counters.stale == 0, "nothing stale");
}

// ---- sequences: what each Present gets ----------------------------------------------------------------------------

// A tiny model of the RHI thread: commands queued for execution in order, Presents, and the runtime's one slot.
struct Model {
    State s{};
    bool has_slot{};
    uint32_t slot{};
    std::vector<uint32_t> queued;   // hooked commands dispatched or still on the list, in RHI order
    std::vector<uint32_t> outcomes; // per Present: frame number the runtime paired with it

    void render_texture(uint32_t frame, Candidate c, bool hook_ok = true) {
        switch (decide(s, frame, c)) {
        case Action::HookCommand:
            if (note_hook_result(s, frame, hook_ok) == Action::EnqueueDirect) {
                publish(frame);
            } else if (hook_ok) {
                queued.push_back(frame);
            }
            break;
        case Action::EnqueueDirect:
            publish(frame);
            break;
        default:
            break;
        }
    }
    void publish(uint32_t frame) { slot = frame; has_slot = true; }
    // RHI thread runs every queued command, then presents
    void present() {
        for (auto f : queued) {
            if (on_command_executed(s, f)) {
                publish(f);
            }
        }
        queued.clear();
        outcomes.push_back(has_slot ? slot : UINT32_MAX);
    }
};

static bool never_leads(const Model& m, uint32_t first_frame) {
    for (size_t i = 0; i < m.outcomes.size(); ++i) {
        const auto presented = first_frame + static_cast<uint32_t>(i);
        if (m.outcomes[i] != UINT32_MAX && newer(m.outcomes[i], presented)) {
            return false;
        }
    }
    return true;
}

static void test_sequence_steady() {
    Model m{};
    for (uint32_t f = 100; f < 110; ++f) {
        m.render_texture(f, Candidate::Available);
        m.present();
    }
    for (size_t i = 0; i < m.outcomes.size(); ++i) {
        expect(m.outcomes[i] == 100 + i, "steady: every Present carries its own frame");
    }
}

static void test_sequence_render_ahead() {
    // the render thread reaches frame k+1's RenderTexture before Present k
    Model m{};
    m.render_texture(100, Candidate::Available);
    for (uint32_t f = 101; f < 110; ++f) {
        m.render_texture(f, Candidate::Available);
        // RHI thread: runs frame f-1's command, presents f-1. Frame f's command stays queued.
        const auto keep = m.queued.back();
        m.queued.pop_back();
        m.present();
        m.queued.push_back(keep);
    }
    for (size_t i = 0; i < m.outcomes.size(); ++i) {
        expect(m.outcomes[i] == 100 + i, "render ahead: every Present carries its own frame");
    }
}

static void test_sequence_delayed_drain() {
    // the worker drains frame 101 before frame 100's list was dispatched: the candidate is 100's own hooked command
    Model m{};
    m.render_texture(100, Candidate::Available);
    m.render_texture(101, Candidate::AlreadyHooked);
    m.present(); // Present 100
    m.present(); // Present 101: nothing new was published for 101
    m.render_texture(102, Candidate::Available);
    m.present();
    expect(m.outcomes[0] == 100, "Present 100 carries 100");
    expect(m.outcomes[1] == 100, "Present 101 repeats 100 (dropped), never 101's poses early");
    expect(m.outcomes[2] == 102, "Present 102 carries 102");
    expect(never_leads(m, 100), "delayed drain never leads");
    expect(m.s.counters.dropped == 1, "one dropped frame");
}

static void test_sequence_duplicate_callbacks() {
    // two RenderTexture calls per frame with the same number (a title that renders twice)
    Model m{};
    for (uint32_t f = 100; f < 105; ++f) {
        m.render_texture(f, Candidate::Available);
        m.render_texture(f, Candidate::Available);
        m.present();
    }
    for (size_t i = 0; i < m.outcomes.size(); ++i) {
        expect(m.outcomes[i] == 100 + i, "duplicate callbacks: one hand-over per frame");
    }
    expect(m.s.counters.hooked == 5, "five frames hooked, repeats skipped");
}

static void test_sequence_fallback() {
    // discovery failing, disabled or the list empty: every call publishes directly, as before
    Model m{};
    for (uint32_t f = 100; f < 105; ++f) {
        m.render_texture(f, Candidate::None);
        m.render_texture(f, Candidate::None);
        m.present();
    }
    expect(m.s.counters.direct == 10, "fallback: every call publishes directly");
    expect(m.outcomes.back() == 104, "fallback: newest frame published");
}

static void test_sequence_fallback_midway() {
    // commands carry frames, then discovery fails (no command) while the last hooked command is still queued
    Model m{};
    m.render_texture(100, Candidate::Available);
    m.present();
    m.render_texture(101, Candidate::Available);
    m.render_texture(102, Candidate::None); // 101's command not run yet: dropped, not published over it
    m.present();                            // Present 101
    m.present();                            // Present 102
    m.render_texture(103, Candidate::None); // nothing pending: direct
    m.present();
    expect(m.outcomes[0] == 100 && m.outcomes[1] == 101, "100 and 101 carry their own frames");
    expect(m.outcomes[2] == 101, "102 repeats 101");
    expect(m.outcomes[3] == 103, "103 direct");
    expect(never_leads(m, 100), "fallback midway never leads");
}

static void test_sequence_level_load() {
    // render ahead across a level load: ... 435, 436, then the number restarts at 1. Every Present carries its own
    // frame; before the fix, every Present after the load repeated 436 until the number passed 436 again.
    Model m{};
    std::vector<uint32_t> frames;
    for (uint32_t f = 420; f <= 436; ++f) { frames.push_back(f); }
    for (uint32_t f = 1; f <= 20; ++f) { frames.push_back(f); }
    m.render_texture(frames[0], Candidate::Available);
    for (size_t i = 1; i < frames.size(); ++i) {
        m.render_texture(frames[i], Candidate::Available);
        const auto keep = m.queued.back();
        m.queued.pop_back();
        m.present(); // Present frames[i - 1]
        m.queued.push_back(keep);
    }
    bool ok = true;
    for (size_t i = 0; i < m.outcomes.size(); ++i) {
        ok = ok && m.outcomes[i] == frames[i];
    }
    expect(ok, "level load: every Present carries its own frame");
    expect(m.s.counters.resets == 1 && m.s.counters.stale == 0, "one reset, nothing stale");
}

// ---- RDG contracts (SlateRDGContracts.hpp) ------------------------------------------------------------------------

namespace contracts {
namespace c = uevr::slate_rdg_contract;
namespace p = uevr::paradoxdrive_rhi;

constexpr size_t MODULE = 0x8000;

struct Memory {
    uintptr_t base{0x100000};
    std::vector<uint8_t> bytes = std::vector<uint8_t>(MODULE);
    bool readable{true};
    size_t reads{};
    sdk::discovery::Memory view() {
        return {this, [](void* context, uintptr_t address, void* output, size_t size) {
            auto& m = *static_cast<Memory*>(context);
            ++m.reads;
            if (!m.readable || address < m.base || address - m.base > m.bytes.size() ||
                size > m.bytes.size() - (address - m.base)) { return false; }
            std::memcpy(output, m.bytes.data() + address - m.base, size);
            return true;
        }, [](void* context, uintptr_t address, size_t size) {
            auto& m = *static_cast<Memory*>(context);
            return address >= m.base && address - m.base < m.bytes.size() && size <= m.bytes.size() - (address - m.base);
        }};
    }
    template<size_t N> void put(uintptr_t address, const std::array<uint8_t, N>& value) {
        std::memcpy(bytes.data() + address - base, value.data(), N);
    }
};

struct Fixture {
    Memory memory{};
    uintptr_t render{}, builder{}, other{};
    size_t render_size{}, builder_size{};
    uint32_t version{};
    bool two_builders{};

    c::Build classify() {
        const auto size = [&](uintptr_t address) -> size_t {
            return address == render ? render_size : address == builder || address == other ? builder_size : 0;
        };
        const auto scan = [&](uintptr_t cursor, size_t, const char*) -> std::optional<uintptr_t> {
            if (cursor <= builder) { return builder; }
            if (two_builders && cursor <= other) { return other; }
            return std::nullopt;
        };
        return c::classify(memory.view(), version, memory.base, MODULE, render, scan, size);
    }
};

Fixture ue561() {
    Fixture f{};
    f.render = f.memory.base + 0x400;
    f.builder = f.memory.base + 0x1000;
    f.other = f.memory.base + 0x3000;
    f.render_size = c::contract::ue561_render_texture_code.size();
    f.builder_size = c::ue561_builder_function_size;
    f.version = 0x50006;
    f.memory.put(f.render, c::contract::ue561_render_texture_code);
    f.memory.put(f.builder, c::contract::ue561_builder_prefix_code);
    f.memory.put(f.other, c::contract::ue561_builder_prefix_code);
    return f;
}

// a 5.7 build whose RenderTexture callback has the stock 5.8.4 shape (upstream's ParadoxDrive contract): not covered
Fixture ue57() {
    Fixture f{};
    f.render = f.memory.base + 0x400;
    f.builder = f.memory.base + 0x1000;
    f.other = f.memory.base + 0x3000;
    f.render_size = p::contract::render_texture_code.size();
    f.builder_size = c::ue561_builder_function_size;
    f.version = 0x50007;
    f.memory.put(f.render, p::contract::render_texture_code);
    f.memory.put(f.builder, c::contract::ue561_builder_prefix_code);
    return f;
}

// every unmasked byte flipped rejects; masked (image-relative) bytes are ignored
template<size_t N>
void mutate(Fixture f, uintptr_t address, const std::array<uint8_t, N>& mask, c::Build expected, const char* what) {
    bool ok = true;
    for (size_t i = 0; i < N; ++i) {
        f.memory.bytes[address - f.memory.base + i] ^= 1;
        if ((f.classify() == expected) != (mask[i] == 0)) { ok = false; }
        f.memory.bytes[address - f.memory.base + i] ^= 1;
    }
    expect(ok, what);
}

void test() {
    {
        auto f = ue561();
        expect(f.classify() == c::Build::UE561, "5.6.1 callback and unique constructor verify");
        mutate(f, f.render, c::contract::ue561_render_texture_mask, c::Build::UE561,
            "5.6.1 callback: only relative operands are ignored");
        mutate(f, f.builder, c::contract::ue561_builder_prefix_mask, c::Build::UE561,
            "5.6.1 constructor through the +0xc0 store: only relative operands are ignored");
        auto g = f; g.two_builders = true;
        expect(g.classify() == c::Build::None, "two matching constructors reject");
        auto h = f; h.render_size -= 1;
        expect(h.classify() == c::Build::None, "a different callback extent rejects");
        auto k = f; k.builder_size -= 1;
        expect(k.classify() == c::Build::None, "a different constructor extent rejects");
        for (const auto version : {0u, 0x50005u, 0x50007u, 0x50008u}) {
            auto v = f; v.version = version; v.memory.reads = 0;
            const auto result = v.classify();
            expect(result == c::Build::None, "5.6.1 bytes verify only as a 5.6 build");
            expect(v.memory.reads == 0, "other engine versions read nothing");
        }
        auto u = f; u.memory.readable = false;
        expect(u.classify() == c::Build::None, "unreadable code rejects");
    }
    {
        // 5.7 builds have no contract: no code is read and the hand-over stays direct
        auto f = ue57();
        expect(f.classify() == c::Build::None && f.memory.reads == 0, "a 5.7 build gets no contract and reads nothing");
        auto v = f; v.version = 0x50006;
        expect(v.classify() == c::Build::None, "a 5.8.4-shape callback does not verify as a 5.6 build");
    }
    // the constructor prefix ends with the store of the immediate list at +0xc0 (mov [rdi+0xc0], r14)
    const std::array<uint8_t, 7> store{0x4c, 0x89, 0xb7, 0xc0, 0x00, 0x00, 0x00};
    expect(std::memcmp(c::contract::ue561_builder_prefix_code.data() + c::contract::ue561_builder_prefix_code.size() - 7,
        store.data(), 7) == 0, "5.6.1 prefix ends at the +0xc0 store");
}
} // namespace contracts

int main() {
    contracts::test();
    test_dedup_verified_only();
    test_rejected_hook();
    test_already_hooked_drops();
    test_pending_blocks_direct();
    test_render_ahead_hooks_next();
    test_stale_command();
    test_pending_capacity();
    test_wraparound();
    test_reset_new_sequence();
    test_reset_distance_boundary();
    test_small_reversal_still_stale();
    test_wrap_is_not_reset();
    test_reset_old_command_runs_first();
    test_reset_old_command_runs_after_new();
    test_reset_old_command_lost();
    test_late_old_callback();
    test_second_reset();
    test_sequence_steady();
    test_sequence_render_ahead();
    test_sequence_delayed_drain();
    test_sequence_duplicate_callbacks();
    test_sequence_fallback();
    test_sequence_fallback_midway();
    test_sequence_level_load();

    if (g_failures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("slate-rdg-pose-handoff-tests: all passed\n");
    return 0;
}
