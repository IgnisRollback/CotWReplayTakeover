// The takeover's pause against a made-up game that pauses the way the real one was measured to.
// g++ -std=c++17 -Wall -Wextra tests/pause_tests.cpp -o pause_tests && ./pause_tests
#include "../src/pause.h"
#include <cstdio>

using namespace playback;
static int g_failed = 0, g_checks = 0;
#define CHECK(x) do { ++g_checks; if (!(x)) { ++g_failed; std::printf("FAILED line %d: %s\n", __LINE__, #x); } } while (0)

// exe+55C37C0: paused = replay's pause byte or Pause Menu; the stop flags follow one tick later, going up and coming down.
// exe+55B7A10: the battle steps unless the byte or a stop flag is set.
struct Game
{
    Control c;
    MenuWatch watch;
    bool byte = false, menu = false, takeover = false, was = false;
    int frame = 100, moved = 0;

    void tick(int n = 1)
    {
        for (; n > 0; --n)
        {
            const Run r = c.next(takeover, menu);
            if (r == Run::Hold) byte = true;
            else if (r != Run::Game) byte = false;
            const bool now = byte || menu;
            const uint32_t f = flags(r, (was ? kStopBits : 0) | 0x400);
            was = now;
            CHECK(f & 0x400); // other flags are none of its business
            if (!byte && !(f & kStopBits)) ++frame;
            if (r == Run::Step) byte = true;
            if (watch.tick(menu, frame) == MenuWatch::Event::Moved) ++moved;
        }
    }
};

int main()
{
    {   // The bug: a takeover that runs on under the Pause Menu.
        Game g;
        g.takeover = true;
        g.tick(10);
        CHECK(g.frame == 110);
        g.menu = true;
        g.tick(1);                       // the tick it opens on is still played
        const int at = g.frame;
        g.tick(600);
        CHECK(g.frame == at && g.moved == 0 && g.watch.frame() == at);
        g.menu = false;
        g.tick(10);
        CHECK(g.frame == at + 10);
    }
    {   // A takeover plays although the replay was paused.
        Game g;
        g.byte = true;
        g.tick(5);
        CHECK(g.frame == 100);
        g.takeover = true;
        g.tick(5);
        CHECK(g.frame == 105);
    }
    {   // Pause, single frames, play.
        Game g;
        g.takeover = true;
        g.tick(3);
        g.c.pause(true);
        g.tick(200);
        CHECK(g.frame == 103);
        for (int i = 1; i <= 20; ++i)
        {
            g.c.step();
            g.tick(1);
            CHECK(g.frame == 103 + i);
            g.tick(i % 4);
            CHECK(g.frame == 103 + i);
        }
        g.c.step(); g.c.step(); g.c.step(); // three presses before the next tick: one frame
        g.tick(5);
        CHECK(g.frame == 124);
        g.c.pause(false);
        g.tick(4);
        CHECK(g.frame == 128);
        g.c.step();                         // does nothing while playing
        g.tick(2);
        CHECK(g.frame == 130);
    }
    {   // The Pause Menu over a paused takeover: a step asked for under it is dropped, and the pause is still there after.
        Game g;
        g.takeover = true;
        g.c.pause(true);
        g.tick(2);
        const int at = g.frame;
        g.menu = true;
        g.tick(3);
        g.c.step();
        g.tick(3);
        g.menu = false;
        g.tick(5);
        CHECK(g.frame == at && g.c.paused() && g.moved == 0);
    }
    {   // Leaving: the pause goes with the takeover.
        Game g;
        g.takeover = true;
        g.c.pause(true);
        g.tick(5);
        g.takeover = false;
        g.tick(1);
        CHECK(!g.c.paused());
        CHECK(g.c.next(false, false) == Run::Game && flags(Run::Game, kStopBits) == kStopBits);
    }
    {   // The check itself notices a battle that moves under the menu, once.
        MenuWatch w;
        CHECK(w.tick(false, 5) == MenuWatch::Event::None);
        CHECK(w.tick(true, 5) == MenuWatch::Event::Opened);
        CHECK(w.tick(true, 5) == MenuWatch::Event::None);
        CHECK(w.tick(true, 6) == MenuWatch::Event::Moved);
        CHECK(w.tick(true, 7) == MenuWatch::Event::None && w.moved());
        CHECK(w.tick(false, 8) == MenuWatch::Event::Closed && w.ticks() == 3);
        CHECK(w.tick(true, 8) == MenuWatch::Event::Opened && !w.moved());
    }
    {   // B closes the Pause Menu: it isn't a kick until it is pressed again.
        uint16_t muted = 0xFFFF;
        CHECK(release(0x82, muted) == 0);
        CHECK(release(0x92, muted) == 0x10);
        CHECK(release(0x02, muted) == 0);
        CHECK(release(0x80, muted) == 0x80);
        CHECK(release(0x02, muted) == 0x02);
    }
    {   // What was pressed since the save, to play it again up to the frame before.
        History h;
        CHECK(!h.knows(0, 0) && h.back(0) == -1 && h.key(0, 5) == History::kReplay);
        h.start(100);
        CHECK(h.first() == 100 && h.end() == 100 && !h.knows(0, 100) && h.back(100) == -1);
        for (int f = 100; f < 110; ++f)
        {
            CHECK(!h.knows(0, f) && !h.knows(1, f)); // the sides are asked one after the other
            h.put(0, f, f);
            CHECK(h.knows(0, f) && !h.knows(1, f));
            h.put(1, f, History::kReplay);
        }
        CHECK(h.end() == 110 && h.key(0, 104) == 104 && h.key(1, 104) == History::kReplay && !h.knows(0, 110) && !h.knows(0, 99));
        // One frame back at a time, down to the first frame after the saved one.
        int f = 110, steps = 0;
        while (h.back(f) >= 0) { CHECK(h.back(f) == f - 1); f = h.back(f); ++steps; }
        CHECK(f == 101 && steps == 9);
        // Played on from an earlier frame: what came after it is gone.
        h.put(0, 105, 7);
        CHECK(h.end() == 106 && h.key(0, 105) == 7 && h.key(0, 104) == 104 && !h.knows(0, 106));
        h.put(1, 105, 8);
        CHECK(h.key(1, 105) == 8 && !h.knows(1, 106));
        h.put(0, 99, 1); // before the save: not kept
        CHECK(h.end() == 106 && !h.knows(0, 99));
        h.start(50);
        CHECK(h.first() == 50 && h.end() == 50 && !h.knows(0, 50) && !h.knows(0, 104));
    }
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
