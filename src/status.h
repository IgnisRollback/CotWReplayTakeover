#pragma once
// What the takeover's bar and its start box say (drawn by status_paint.h). Style and sizes: Ignis' takeover bar and replay menu.
// Pure: no Windows, no game memory (tests/menu_tests.cpp).
#include <algorithm>
#include <string>

#include "binds.h"

namespace status
{
    struct Bar
    {
        enum class Kind { None, Ready, Go, Loop, Paused, Switched };
        Kind kind = Kind::None;
        int player = 0;               // 0 = P1
        int tenths = 0;               // Ready, Loop: time left
        int loopFrames = 0;           // Loop: how long one is
        int at = 0, newest = 0;       // Paused: frames since the saved moment, shown and played
        bool on = false;              // Switched: the loop, now
        bool keyboard = false;        // which buttons Paused names
        binds::Now buttons;
        bool operator==(const Bar& o) const
        {
            return kind == o.kind && player == o.player && tenths == o.tenths && loopFrames == o.loopFrames && at == o.at && newest == o.newest &&
                   on == o.on && keyboard == o.keyboard && buttons == o.buttons;
        }
    };
    struct Box // before a takeover: who, loop, K.O.
    {
        int row = 0, player = 0, loopFrames = 0; // loopFrames 0 = off
        bool ko = false, keyboard = false;
        bool operator==(const Box& o) const
        {
            return row == o.row && player == o.player && loopFrames == o.loopFrames && ko == o.ko && keyboard == o.keyboard;
        }
    };

    inline int tenths(long long ms) { return static_cast<int>((ms + 99) / 100); }     // rounded up: 0.0 only when it is over
    inline int frameTenths(int frames) { return ((std::max)(0, frames) * 10 + 59) / 60; }
    inline std::wstring decimal(int tenths) { return std::to_wstring(tenths / 10) + L"." + std::to_wstring(tenths % 10); }
    inline std::wstring seconds(int frames) // 5 s, 2.5 s
    {
        const int t = frames * 10 / 60;
        return (t % 10 ? decimal(t) : std::to_wstring(t / 10)) + L" s";
    }
    // "52", or "47 / 52" when frames after this one have been played.
    inline std::wstring position(int at, int newest)
    {
        return at >= newest ? std::to_wstring(at) : std::to_wstring(at) + L" / " + std::to_wstring(newest);
    }
    // The loop's dashes: one a second, fewer for long loops. Returns how many are lit.
    inline int dashes(int loopFrames) { return (std::max)(1, (std::min)(15, (loopFrames + 59) / 60)); }
    inline int lit(int loopFrames, int tenthsLeft)
    {
        const int n = dashes(loopFrames), all = (std::max)(1, loopFrames / 6);
        return (std::max)(0, (std::min)(n, (tenthsLeft * n + all - 1) / all));
    }
}
