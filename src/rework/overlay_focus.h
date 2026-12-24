#pragma once
// When the minimap may be drawn while the player is in another window, and which keys count.
// Pure logic, one instance per use, no locking. Tests: tests/tracking_test.cpp.
//
// The mouse pointer is system-wide. While another window is in front it belongs to that window, and
// Windows hides it while the player types there, so a "pointer hidden" rule makes the map blink.
#include <cstdint>

namespace MinimapFocus
{
    constexpr std::uint32_t kPositionMaxAgeMs = 15000;
    constexpr std::uint32_t kNoPosition = 0xFFFFFFFFu;         // position age when there is none
    // The game opens its menu (with a pointer) just before it loses the front.
    constexpr std::uint32_t kLossLeadMs = 300;

    enum class Overlay
    {
        Draw,
        Cursor,                                               // world map or another cursor UI
        NoPosition,
        Background                                            // not in front, and not drawn before that
    };

    struct OverlayState
    {
        static constexpr int kMaxChanges = 16;
        struct Change { std::uint32_t at = 0; bool draw = false; };

        std::uint32_t nowMs = 0;                              // set by the caller before each call
        std::uint64_t epoch = 0;                              // set by the caller: session, world and renderer changes

        // Kept by DecideOverlay.
        std::uint64_t seenEpoch = 0;
        std::uint32_t focusedMs = 0;                          // last call in front
        bool wasFocused = false;
        bool held = false;                                    // the decision while not in front
        Change changes[kMaxChanges];                          // decisions in front, oldest first
        int count = 0;
    };

    inline void ForgetDecisions(OverlayState& state)
    {
        state.wasFocused = false;
        state.held = false;
        state.count = 0;
    }

    // The decision that was in force kLossLeadMs before the last call in front.
    inline bool DecisionBeforeLoss(const OverlayState& state)
    {
        bool draw = state.count != 0 && state.changes[0].draw;
        for (int i = 1; i < state.count; ++i)
            if (static_cast<std::int32_t>(state.focusedMs - kLossLeadMs - state.changes[i].at) >= 0)
                draw = state.changes[i].draw;
        return draw;
    }

    // In front: draw while the pointer is hidden and the position is not older than 15 s.
    // Not in front: the pointer and the age mean nothing; the last decision in front holds until
    // the epoch changes.
    inline Overlay DecideOverlay(bool focused, bool cursorVisible, std::uint32_t positionAgeMs, OverlayState& state)
    {
        if (state.epoch != state.seenEpoch)
        {
            ForgetDecisions(state);
            state.seenEpoch = state.epoch;
        }
        if (!focused)
        {
            if (state.wasFocused)
            {
                state.held = DecisionBeforeLoss(state);
                state.wasFocused = false;
                // A short return to the front starts from the held decision.
                state.changes[0] = { state.nowMs, state.held };
                state.count = 1;
            }
            return state.held ? Overlay::Draw : Overlay::Background;
        }

        const Overlay result = cursorVisible ? Overlay::Cursor : positionAgeMs > kPositionMaxAgeMs ? Overlay::NoPosition : Overlay::Draw;
        const bool draw = result == Overlay::Draw;
        if (state.count == 0 || state.changes[state.count - 1].draw != draw)
        {
            if (state.count == OverlayState::kMaxChanges)
            {
                for (int i = 1; i < state.count; ++i)
                    state.changes[i - 1] = state.changes[i];
                --state.count;
            }
            state.changes[state.count++] = { state.nowMs, draw };
        }
        state.focusedMs = state.nowMs;
        state.wasFocused = true;
        return result;
    }

    // Polled keys (GetAsyncKeyState & 1, "pressed since the last call"). Not in front: no key counts.
    // Back in front: the caller reads every key once and ignores it, because that bit may come
    // from typing in the other window.
    enum class Keys { Ignore, Discard, Read };

    struct KeyGate { bool away = true; };

    inline Keys StepKeyGate(KeyGate& gate, bool focused)
    {
        const bool back = focused && gate.away;
        gate.away = !focused;
        return !focused ? Keys::Ignore : back ? Keys::Discard : Keys::Read;
    }
}
