#pragma once

#include <array>
#include <cstdint>

// Pose hand-over for the Slate worker when RenderTexture_RenderThread receives the frame's FRDGBuilder
// (stock UE 5.6+; 5.5.4 still passes the immediate command list). Opt-in (VR_Compatibility_SlateRDGPoseHandoff),
// only on builds with a verified RDG contract (SlateRDGContracts.hpp).
//
// The runtime pairs a Present with the frame number published last (one slot, last writer wins). A frame's poses are
// published either by a queued command of the immediate list when the RHI thread executes it (ordered between the
// previous Present and this frame's), or directly from the render thread (unordered, upstream's default).
//
// Rules:
// - A repeated call for a frame a command already carries is skipped. Nothing else is deduplicated: without a
//   command every call behaves as the direct path always did.
// - A command already hooked and still queued is never relabelled with a newer frame (a delayed worker drain); the
//   newer frame is dropped and counted.
// - While a hooked command has not run yet, a newer frame is never published directly: it would be overwritten by
//   the older command's publication or overtake it. It is dropped and counted; that Present repeats the older poses
//   instead of leading.
// - A command that runs after a newer frame was published by this path does not publish (stale).
// - A hooked command that never runs (its list discarded) stops counting as pending after LOST_AFTER_FRAMES. A command
//   counted lost never publishes, even if it runs later.
// - The engine's frame number starts again (from 1) when a level loads. A frame more than RESET_DISTANCE behind the
//   newest frame seen starts a new sequence: what was published before no longer makes later frames stale. Without
//   this, every frame until the number climbs past the old one is stale and nothing is published (seconds at 60 fps).
//   A smaller step back (a late or repeated callback) is not a reset: the rules above apply (stale). A wrap of the
//   32-bit number goes forward, never back.
// - Commands hooked before a reset (old sequence) still run in order before their own Presents: such a command
//   publishes its frame only while nothing of the new sequence has been published, and never makes new frames stale.
//   Once a new frame was published, an old command that runs is stale. Old commands block direct publication like any
//   pending command and are counted lost LOST_AFTER_FRAMES after the reset. A callback for an old frame that arrives
//   after the reset (far ahead of the new sequence, near the frame before the reset) is dropped: not hooked, not
//   published, and not taken for another reset.

namespace uevr::slate_rdg_handoff {

// a is newer than b, wrap-safe
inline bool newer(uint32_t a, uint32_t b) {
    return static_cast<int32_t>(a - b) > 0;
}

// How far back a frame must be to start a new sequence. Normal disorder is bounded by the pending window (MAX_PENDING
// hooked commands, each lost after LOST_AFTER_FRAMES), so a few frames back is never a reset; a level load goes back
// hundreds of frames (Hozy 416-1641 in our runs). 64 (about 1 s at 60 fps) is well clear of that;
// a reset shorter than that is handled as stale frames until the number passes the old one again (at most 64 frames).
inline constexpr uint32_t RESET_DISTANCE = 64;

// What the immediate list offers this frame.
enum class Candidate {
    None,          // no command (list empty, not found, failed validation)
    Available,     // a command we may hook
    AlreadyHooked, // the candidate is a command this path hooked and that has not run yet
};

enum class Action {
    Skip,          // a command already carries this frame
    HookCommand,   // hook the candidate, then call note_hook_result
    EnqueueDirect, // publish from the render thread now
    Drop,          // publish nothing for this frame (counted)
    Done,          // after note_hook_result: the command carries the frame
};

inline constexpr uint32_t LOST_AFTER_FRAMES = 4;
inline constexpr size_t MAX_PENDING = 8;

struct Counters {
    uint64_t hooked{};  // frames handed to a command
    uint64_t direct{};  // frames published directly
    uint64_t dropped{}; // frames neither (delayed drain, or a pending command)
    uint64_t lost{};    // hooked commands that never ran
    uint64_t stale{};   // hooked commands that ran after a newer publication (or after they were counted lost)
    uint64_t resets{};  // new sequences (the frame number went back by more than RESET_DISTANCE)
};

struct State {
    bool has_verified{};
    uint32_t verified_frame{};       // frame a command carries
    std::array<uint32_t, MAX_PENDING> pending_frames{}; // frames of hooked commands not run yet, oldest first
    size_t pending{};
    std::array<uint32_t, MAX_PENDING> old_frames{};     // hooked before the last reset and not run yet
    size_t old_pending{};
    bool has_published{};            // this sequence published a frame
    uint32_t last_published{};
    bool has_dropped{};
    uint32_t last_dropped_frame{};
    bool has_seen{};
    uint32_t last_seen{};            // newest frame decided in this sequence
    uint32_t reset_from{};           // last reset: newest frame before it, and the first frame after it
    uint32_t reset_frame{};
    Counters counters{};
};

inline bool is_carried(const State& s, uint32_t frame) {
    return s.has_verified && s.verified_frame == frame;
}

namespace detail {
inline void note_published(State& s, uint32_t frame) {
    if (!s.has_published || newer(frame, s.last_published)) {
        s.last_published = frame;
        s.has_published = true;
    }
}

inline Action drop(State& s, uint32_t frame) {
    if (!s.has_dropped || s.last_dropped_frame != frame) {
        ++s.counters.dropped;
        s.last_dropped_frame = frame;
        s.has_dropped = true;
    }
    return Action::Drop;
}

inline Action direct(State& s, uint32_t frame) {
    ++s.counters.direct;
    note_published(s, frame);
    return Action::EnqueueDirect;
}

inline void remove_pending_at(State& s, size_t i) {
    for (size_t j = i + 1; j < s.pending; ++j) {
        s.pending_frames[j - 1] = s.pending_frames[j];
    }
    --s.pending;
}

inline bool remove_pending(State& s, uint32_t frame) {
    for (size_t i = 0; i < s.pending; ++i) {
        if (s.pending_frames[i] == frame) {
            remove_pending_at(s, i);
            return true;
        }
    }
    return false;
}

inline void add_pending(State& s, uint32_t frame) {
    if (s.pending == MAX_PENDING) {
        ++s.counters.lost;
        remove_pending_at(s, 0);
    }
    s.pending_frames[s.pending++] = frame;
}

inline void expire_lost(State& s, uint32_t frame) {
    while (s.pending > 0 && newer(frame, s.pending_frames[0] + LOST_AFTER_FRAMES)) {
        ++s.counters.lost;
        remove_pending_at(s, 0);
    }
    if (s.old_pending > 0 && newer(frame, s.reset_frame + LOST_AFTER_FRAMES)) {
        s.counters.lost += s.old_pending;
        s.old_pending = 0;
    }
}

inline bool remove_old(State& s, uint32_t frame) {
    for (size_t i = 0; i < s.old_pending; ++i) {
        if (s.old_frames[i] == frame) {
            for (size_t j = i + 1; j < s.old_pending; ++j) {
                s.old_frames[j - 1] = s.old_frames[j];
            }
            --s.old_pending;
            return true;
        }
    }
    return false;
}

// The frame number went back by more than RESET_DISTANCE: start a new sequence. Pending commands become old ones
// (a reset while old ones are still waiting counts those lost). Nothing of the old sequence decides what is stale.
inline void start_sequence(State& s, uint32_t frame) {
    ++s.counters.resets;
    s.reset_from = s.last_seen;
    s.reset_frame = frame;
    s.counters.lost += s.old_pending;
    s.old_frames = s.pending_frames;
    s.old_pending = s.pending;
    s.pending = 0;
    s.has_published = false;
    s.has_verified = false;
    s.has_dropped = false;
}

// A callback of the old sequence that arrives after the reset: far ahead of this sequence and within RESET_DISTANCE
// of the newest frame before the reset. It is neither a new frame nor a reason for another reset.
inline bool is_late_old(const State& s, uint32_t frame) {
    if (s.counters.resets == 0 || !newer(frame, s.last_seen) || frame - s.last_seen <= RESET_DISTANCE) {
        return false;
    }
    const auto d = newer(frame, s.reset_from) ? frame - s.reset_from : s.reset_from - frame;
    return d <= RESET_DISTANCE;
}

inline void see(State& s, uint32_t frame) {
    if (s.has_seen && newer(s.last_seen, frame) && s.last_seen - frame > RESET_DISTANCE) {
        start_sequence(s, frame);
        s.last_seen = frame;
        return;
    }
    if (!s.has_seen || newer(frame, s.last_seen)) {
        s.last_seen = frame;
        s.has_seen = true;
    }
}
} // namespace detail

// Render thread, once per RenderTexture call. HookCommand counts the command as pending before it is hooked, so its
// execution on the RHI thread can never be seen before it; call note_hook_result right after hooking.
inline Action decide(State& s, uint32_t frame, Candidate candidate) {
    if (is_carried(s, frame)) {
        return Action::Skip;
    }
    if (detail::is_late_old(s, frame)) {
        return detail::drop(s, frame);
    }
    detail::see(s, frame);
    detail::expire_lost(s, frame);
    if (candidate == Candidate::AlreadyHooked) {
        return detail::drop(s, frame);
    }
    if (candidate == Candidate::Available) {
        detail::add_pending(s, frame);
        return Action::HookCommand;
    }
    if (s.pending + s.old_pending > 0) {
        return detail::drop(s, frame);
    }
    return detail::direct(s, frame);
}

// After HookCommand. carried = the command now carries the frame; otherwise (the hook rejected the command and
// published nothing) this decides as for no command: EnqueueDirect, or Drop while another command is pending.
inline Action note_hook_result(State& s, uint32_t frame, bool carried) {
    if (carried) {
        ++s.counters.hooked;
        s.has_verified = true;
        s.verified_frame = frame;
        return Action::Done;
    }
    detail::remove_pending(s, frame);
    if (s.pending + s.old_pending > 0) {
        return detail::drop(s, frame);
    }
    return detail::direct(s, frame);
}

// RHI thread, when a command this path hooked runs. Returns whether it publishes its frame.
// (A frame number cannot be both in this sequence's pending commands and in the old ones: the new sequence starts
// more than RESET_DISTANCE below the old frames, and the old ones are lost LOST_AFTER_FRAMES after the reset.)
inline bool on_command_executed(State& s, uint32_t frame) {
    if (detail::remove_pending(s, frame)) {
        if (s.has_published && newer(s.last_published, frame)) {
            ++s.counters.stale;
            return false;
        }
        detail::note_published(s, frame);
        return true;
    }
    if (detail::remove_old(s, frame)) {
        // before its own Present while the new sequence has published nothing; never the new sequence's reference
        if (s.has_published) {
            ++s.counters.stale;
            return false;
        }
        return true;
    }
    // counted lost (or never hooked by this path): never publishes
    ++s.counters.stale;
    return false;
}

} // namespace uevr::slate_rdg_handoff
