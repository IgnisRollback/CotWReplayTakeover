#pragma once
// What the battle does on each game tick of a takeover: play, hold still, or play one frame.
// Pure: no Windows, no game memory (dllmain.cpp feeds it once per tick; tests/pause_tests.cpp runs it against a made-up
// game). Two pauses must not be mixed up:
//   - the game's Pause Menu ("Return to Match Start" ...): its pause is never overridden.
//   - the replay's Play/Pause button: a takeover has to play even if the replay was paused.
// Both raise the same step flags in the game, so the flags alone can't tell them apart.

#include <atomic>
#include <cstdint>

namespace playback
{
    constexpr uint32_t kStopBits = 0x8 | 0x200; // battle step flags while the game is paused

    enum class Run : uint8_t { Game,  // no takeover, or the Pause Menu is open: as the game wants
                               Play, Hold, Step };

    class Control
    {
    public:
        // From any thread.
        bool paused() const { return m_paused; }
        void pause(bool on) { m_steps = 0; m_paused = on; }
        void step() { if (m_paused && m_steps < 1) ++m_steps; } // one at a time: a held key never runs ahead of the picture

        // Once per game tick. takeover = somebody is taken over and the round is running.
        Run next(bool takeover, bool pauseMenu)
        {
            if (!takeover) { pause(false); return Run::Game; }
            if (pauseMenu) { m_steps = 0; return Run::Game; }
            if (!m_paused) return Run::Play;
            if (m_steps > 0) { --m_steps; return Run::Step; }
            return Run::Hold;
        }

    private:
        std::atomic<bool> m_paused{false};
        std::atomic<int> m_steps{0};
    };

    // The step flags the battle gets, from the ones the game made.
    inline uint32_t flags(Run r, uint32_t game)
    {
        return r == Run::Game ? game : r == Run::Hold ? game | kStopBits : game & ~kStopBits;
    }

    // Follows the Pause Menu and checks that the battle stands still under it.
    class MenuWatch
    {
    public:
        enum class Event : uint8_t { None, Opened, Moved, Closed };
        // After each game tick. frame = the battle's.
        Event tick(bool open, int frame)
        {
            if (!open)
            {
                if (!m_open) return Event::None;
                m_open = false;
                return Event::Closed;
            }
            if (!m_open)
            {
                m_open = true;
                m_moved = false;
                m_ticks = 0;
                m_frame = frame;
                return Event::Opened;
            }
            ++m_ticks;
            if (frame == m_frame || m_moved) return Event::None;
            m_moved = true;
            return Event::Moved;
        }
        int frame() const { return m_frame; }  // the one the menu opened on
        int ticks() const { return m_ticks; }  // how long it has been open
        bool moved() const { return m_moved; }

    private:
        bool m_open = false, m_moved = false;
        int m_frame = 0, m_ticks = 0;
    };

    // Buttons that were held when the player got control back do nothing until they are released once.
    inline uint16_t release(uint16_t keys, uint16_t& muted)
    {
        muted &= keys;
        return keys & static_cast<uint16_t>(~muted);
    }
}
