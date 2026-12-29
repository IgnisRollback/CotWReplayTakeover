#pragma once
// The frame meter's logic: what each frame was, one exchange at a time, and what the bar and its two lines show.
// Pure: no Windows, no game memory (dllmain.cpp fills a Sample per player after each battle step and draws the Bar;
// tests/frame_meter_tests.cpp plays made-up exchanges through it).
//
// Terms:
//   - column: one battle frame, a cell per player. Freeze frames both players share are never passed in (the game's
//     own recorder leaves them out), so a hit doesn't stretch a move.
//   - exchange: from the first attack to both players being settled for kQuietFrames. It stays on the bar until the
//     next one starts. Jumping or dashing alone doesn't start one, but the movement right before an attack is kept.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace meter
{
    // Type bits of a recorded cell, tested in the order the game's own meter does (exe+53A25B0).
    enum TypeBit : uint16_t { kBitStartup = 0x01, kBitActive = 0x02, kBitRecovery = 0x08, kBitAction = 0x10,
                              kBitStun = 0x20, kBitParry = 0x40, kBitShot = 0x80 };

    // BattlePlayer states inside a stun. Same order as KOF XV's, whose numbers are known: 26 blockstun is 28 here,
    // 47 hitstun is 45, 51 / 52 down is 49 / 50, 53 getting up is 51, 61 / 62 guard crush is 59 / 60.
    enum State : int { kStateBlock = 0x1C, kStateQuickRise = 0x21, kStateStunFirst = 0x2D, kStateFalling = 0x31,
                       kStateLying = 0x32, kStateRise = 0x33, kStateRise2 = 0x36, kStateStunLast = 0x39,
                       kStateGuardCrush = 0x3B, kStateGuardCrushed = 0x3C };

    enum class Kind : uint8_t { Free, Move, Startup, Active, Recovery, Block, Hit, Down, Rise,
                                Contact, // hit or blocked, the stun's state isn't set yet: settled by the next frame
                                Gap,     // free between two hits or blocks (only on the bar)
                                Fold };  // stands for frames left out of a long stretch (only on the bar)

    // One player after a battle step.
    struct Sample
    {
        uint16_t type = 0; // the game's type bits
        int state = 0;     // BattlePlayer state
        int count = 0;     // frames the game's current run has lasted; 1 = a new move or a new stun
    };

    // The game's own advantage: pending from contact until both can act, then the attacker's value.
    struct GameAdvantage
    {
        bool pending[2]{};
        int value[2]{};
    };

    struct Cell
    {
        Kind kind = Kind::Free;
        bool start = false; // first frame of a new move or stun
        int count = 0;
    };

    struct Numbers
    {
        int startup = -1, active = -1, recovery = -1, total = -1; // -1 = nothing to show
        bool hasAdvantage = false;
        int advantage = 0;
    };

    constexpr int kCells = 80;        // cells per row
    constexpr int kQuietFrames = 30;  // both settled this long: the exchange is over
    constexpr int kLeadFrames = 45;   // movement kept from before the first attack (a whole jump)
    constexpr int kHoldFrames = 5;    // a reload steps the battle a little before the countdown: not a new exchange yet
    constexpr int kGapMax = 30;       // free frames between two stuns that still count as a gap
    constexpr int kFoldMin = 20;      // a stretch this long may fold (a combo has none: it scrolls instead)
    constexpr int kFoldKeep = 5;      // cells it keeps at least: two, the fold, two
    constexpr size_t kMaxColumns = 3000;

    inline bool isStun(Kind k)
    {
        return k == Kind::Block || k == Kind::Hit || k == Kind::Down || k == Kind::Rise || k == Kind::Contact;
    }
    inline bool isAttack(Kind k) { return k == Kind::Startup || k == Kind::Active || k == Kind::Recovery; }
    inline bool isSettled(Kind k) { return k == Kind::Free || k == Kind::Move; }

    inline Kind kindOf(const Sample& s)
    {
        if (s.type & kBitStun)
        {
            switch (s.state)
            {
            case kStateBlock: case kStateGuardCrush: case kStateGuardCrushed: return Kind::Block;
            case kStateFalling: case kStateLying: return Kind::Down;
            case kStateQuickRise: case kStateRise: case kStateRise2: return Kind::Rise;
            }
            return s.state >= kStateStunFirst && s.state <= kStateStunLast ? Kind::Hit : Kind::Contact;
        }
        if (s.type & (kBitActive | kBitShot)) return Kind::Active;
        if (s.type & kBitRecovery) return Kind::Recovery;
        if (s.type & kBitStartup) return Kind::Startup;
        return s.type & (kBitAction | kBitParry) ? Kind::Move : Kind::Free;
    }

    class Model
    {
    public:
        struct Column { Cell cell[2]; };

        // One battle frame.
        void step(const Sample& p1, const Sample& p2, const GameAdvantage& game)
        {
            const Sample* s[2] = {&p1, &p2};
            Column c;
            for (int i = 0; i < 2; ++i)
            {
                c.cell[i].kind = kindOf(*s[i]);
                c.cell[i].count = s[i]->count;
                c.cell[i].start = c.cell[i].kind != Kind::Free && s[i]->count == 1;
            }
            const bool settled = isSettled(c.cell[0].kind) && isSettled(c.cell[1].kind);
            if (m_hold && !settled && static_cast<int>(m_held.size()) < kHoldFrames)
            {
                m_held.push_back(c);
                if (!game.pending[0] && !game.pending[1]) m_waitAdvantage = false;
                m_pending[0] = game.pending[0];
                m_pending[1] = game.pending[1];
                return;
            }
            if (m_hold && !settled)
                for (const auto& held : m_held) busy(held);
            m_hold = false;
            m_held.clear();
            if (settled) idle(c);
            else busy(c);
            readAdvantage(game);
            ++m_revision;
        }

        // The newest frame is a hit or block whose stun wasn't known when it was recorded.
        bool waiting(int side) const { return m_idle.empty() && !m_columns.empty() && m_columns.back().cell[side].kind == Kind::Contact; }
        // The player's state since then.
        void name(int side, int state)
        {
            const Kind k = kindOf(Sample{kBitStun, state, 0});
            if (k == Kind::Contact || !waiting(side)) return;
            for (size_t c = m_columns.size(); c-- > 0 && m_columns[c].cell[side].kind == Kind::Contact;) m_columns[c].cell[side].kind = k;
            ++m_revision;
        }

        // The battle jumped (reload, rewind, skip, new round): what follows doesn't belong to this exchange.
        // What is on the bar stays until the next one.
        void jump()
        {
            m_open = false;
            m_idle.clear();
            m_hold = true;
            m_held.clear();
            m_waitAdvantage = true;
            for (auto& s : m_side) s.inMove = false; // cut short: its length is never known
        }

        void clear()
        {
            jump();
            m_columns.clear();
            for (auto& s : m_side) s = {};
            ++m_revision;
        }

        const std::vector<Column>& columns() const { return m_columns; }
        const Numbers& numbers(int side) const { return m_side[side].shown; }
        bool open() const { return m_open; }
        unsigned revision() const { return m_revision; } // changes when there may be something new to draw

        // Advantage counted on the bar's own columns, to compare with the game's: first free frame of the last player
        // hit or blocked minus the attacker's. False while one of them is still busy.
        bool counted(int& attacker, int& advantage) const
        {
            int hit = -1, last = -1;
            const int n = static_cast<int>(m_columns.size());
            for (int c = n - 1; c >= 0 && last < 0; --c)
                for (int i = 0; i < 2; ++i)
                    if (isStun(m_columns[c].cell[i].kind)) { last = c; hit = i; }
            if (hit < 0 || (last + 1 >= n && m_open && m_idle.empty())) return false;
            int contact = last;
            while (contact > 0 && isStun(m_columns[contact - 1].cell[hit].kind) && !m_columns[contact].cell[hit].start) --contact;
            attacker = 1 - hit;
            int freeAt = contact;
            while (freeAt < n && !isSettled(m_columns[freeAt].cell[attacker].kind)) ++freeAt;
            if (freeAt == n && m_open && m_idle.empty()) return false;
            advantage = last + 1 - freeAt;
            return true;
        }

    private:
        struct Side
        {
            Numbers shown;
            bool inMove = false;
            int before = 0;             // frames of the move that had passed when it was first seen (after a reload)
            bool whole = true;          // seen from its startup: its numbers can be told
            int frames = 0, first = -1, last = -1; // frames so far, first and last active one (0-based)
            int out = -1;               // first frame past startup: active, except in throws (one frame earlier) and counters (never)
        };

        std::vector<Column> m_columns; // the exchange on the bar
        std::vector<Column> m_idle;    // settled frames since: part of it only if it goes on
        std::vector<Column> m_held;    // the first frames after a jump, until it is clear that the battle runs
        Side m_side[2];
        bool m_hold = false;
        bool m_open = false;
        bool m_waitAdvantage = true;   // skip an exchange that was already under way
        bool m_pending[2]{};
        unsigned m_revision = 0;

        void idle(const Column& c)
        {
            for (int i = 0; i < 2; ++i) finish(i);
            m_idle.push_back(c);
            if (m_open && static_cast<int>(m_idle.size()) >= kQuietFrames) m_open = false;
            if (!m_open && m_idle.size() > kLeadFrames) m_idle.erase(m_idle.begin());
        }

        void busy(const Column& c)
        {
            if (!m_open)
            {
                m_open = true;
                m_columns.clear();
                for (auto& s : m_side) s = {};
                // Only the movement that leads straight into it.
                size_t from = m_idle.size();
                while (from > 0 && (m_idle[from - 1].cell[0].kind == Kind::Move || m_idle[from - 1].cell[1].kind == Kind::Move)) --from;
                m_idle.erase(m_idle.begin(), m_idle.begin() + from);
            }
            m_columns.insert(m_columns.end(), m_idle.begin(), m_idle.end());
            m_idle.clear();
            if (m_columns.size() >= kMaxColumns) m_columns.erase(m_columns.begin(), m_columns.begin() + kMaxColumns / 2);
            m_columns.push_back(c);
            for (int i = 0; i < 2; ++i)
            {
                settleContact(i);
                track(i, c.cell[i]);
            }
        }

        // Frames whose stun wasn't named yet take the kind of the stun that follows.
        void settleContact(int side)
        {
            const Kind now = m_columns.back().cell[side].kind;
            if (now == Kind::Contact) return;
            for (size_t c = m_columns.size() - 1; c-- > 0 && m_columns[c].cell[side].kind == Kind::Contact;)
                m_columns[c].cell[side].kind = isStun(now) ? now : Kind::Hit;
        }

        void track(int side, const Cell& c)
        {
            Side& s = m_side[side];
            if (!isAttack(c.kind) || c.start) finish(side);
            if (!isAttack(c.kind)) return;
            if (!s.inMove)
            {
                s.inMove = true;
                s.whole = c.kind == Kind::Startup || c.count <= 1;
                s.before = s.whole && c.count > 1 ? c.count - 1 : 0;
                s.frames = 0;
                s.first = s.last = s.out = -1;
            }
            if (c.kind != Kind::Startup && s.out < 0)
            {
                s.out = s.frames;
                s.shown.startup = s.whole ? s.before + s.out + 1 : -1; // counts the first frame past startup, as the game does
                s.shown.active = s.shown.recovery = s.shown.total = -1;
            }
            if (c.kind == Kind::Active)
            {
                s.last = s.frames;
                if (s.first < 0) s.first = s.frames;
            }
            ++s.frames;
        }

        void finish(int side)
        {
            Side& s = m_side[side];
            if (!s.inMove) return;
            s.inMove = false;
            if (!s.whole) { s.shown.startup = s.shown.active = s.shown.recovery = s.shown.total = -1; return; }
            s.shown.startup = s.out < 0 ? -1 : s.before + s.out + 1;
            s.shown.active = s.first < 0 ? -1 : s.last - s.first + 1;
            s.shown.recovery = s.first < 0 ? -1 : s.frames - s.last - 1;
            s.shown.total = s.before + s.frames;
        }

        void readAdvantage(const GameAdvantage& game)
        {
            // A new hit or block: the last one's advantage is over.
            if ((game.pending[0] && !m_pending[0]) || (game.pending[1] && !m_pending[1]))
                for (auto& s : m_side) s.shown.hasAdvantage = false;
            if (!game.pending[0] && !game.pending[1])
            {
                for (int i = 0; i < 2 && !m_waitAdvantage; ++i)
                {
                    if (!m_pending[i]) continue;
                    m_side[i].shown.hasAdvantage = m_side[1 - i].shown.hasAdvantage = true;
                    m_side[i].shown.advantage = game.value[i];
                    m_side[1 - i].shown.advantage = -game.value[i];
                    break;
                }
                m_waitAdvantage = false;
            }
            m_pending[0] = game.pending[0];
            m_pending[1] = game.pending[1];
        }
    };

    // ---- what is drawn
    struct BarCell
    {
        Kind kind = Kind::Free;
        int label = 0; // run length, on the run's last cell (0 = none)
        bool operator==(const BarCell& o) const { return kind == o.kind && label == o.label; }
    };
    struct Bar { BarCell cell[2][kCells]; };

    // The kinds of one player's row, with the gaps between stuns marked.
    inline std::vector<Kind> rowKinds(const std::vector<Model::Column>& cols, int side)
    {
        std::vector<Kind> row(cols.size());
        int freeFrom = -1; // first free frame since a stun (-1 = none, or the player did something else)
        for (int c = 0; c < static_cast<int>(cols.size()); ++c)
        {
            const Kind k = cols[c].cell[side].kind;
            row[c] = k == Kind::Contact ? Kind::Free : k; // drawn once it is known
            if (k == Kind::Free)
            {
                if (freeFrom < 0 && c > 0 && isStun(cols[c - 1].cell[side].kind)) freeFrom = c;
                continue;
            }
            if (isStun(k) && freeFrom >= 0 && c - freeFrom <= kGapMax)
                for (int g = freeFrom; g < c; ++g) row[g] = Kind::Gap;
            freeFrom = -1;
        }
        return row;
    }

    // The exchange fitted into the bar: as it is if it fits, else the longest stretches where neither player changes
    // are folded, as little as needed. Still too long (a long combo): the oldest cells go.
    inline Bar layout(const std::vector<Model::Column>& cols)
    {
        Bar bar;
        const int n = static_cast<int>(cols.size());
        const std::vector<Kind> row[2] = {rowKinds(cols, 0), rowKinds(cols, 1)};
        auto breaks = [&](int c, int side) { return c == 0 || row[side][c] != row[side][c - 1] || cols[c].cell[side].start; };

        struct Stretch { int from, length, cut; };
        std::vector<Stretch> stretches;
        for (int c = 0; c < n; ++c)
        {
            if (breaks(c, 0) || breaks(c, 1)) stretches.push_back({c, 0, 0});
            ++stretches.back().length;
        }
        std::vector<size_t> order;
        for (size_t i = 0; i < stretches.size(); ++i)
            if (stretches[i].length >= kFoldMin) order.push_back(i);
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return stretches[a].length > stretches[b].length; });
        int excess = n - kCells;
        for (size_t i : order)
        {
            if (excess <= 0) break;
            stretches[i].cut = (std::min)(stretches[i].length - kFoldKeep, excess);
            excess -= stretches[i].cut;
        }

        struct Shown { int column; bool fold; };
        std::vector<Shown> shown;
        for (const auto& s : stretches)
        {
            const int keep = s.length - s.cut, head = s.cut ? (keep - 1) / 2 : keep, tail = s.cut ? keep - 1 - head : 0;
            for (int k = 0; k < head; ++k) shown.push_back({s.from + k, false});
            if (s.cut) shown.push_back({s.from + head, true});
            for (int k = 0; k < tail; ++k) shown.push_back({s.from + s.length - tail + k, false});
        }
        if (shown.size() > static_cast<size_t>(kCells)) shown.erase(shown.begin(), shown.end() - kCells);

        for (int side = 0; side < 2; ++side)
        {
            std::vector<int> length(n); // frames of the run up to each column
            for (int c = 0; c < n; ++c) length[c] = breaks(c, side) ? 1 : length[c - 1] + 1;
            for (size_t x = 0; x < shown.size(); ++x)
            {
                const int c = shown[x].column;
                BarCell& out = bar.cell[side][x];
                out.kind = shown[x].fold ? Kind::Fold : row[side][c];
                if (!shown[x].fold && row[side][c] != Kind::Free && (c + 1 == n || breaks(c + 1, side))) out.label = length[c];
            }
        }
        return bar;
    }

    // "Startup 8F  /  Active 3  /  Recovery 18  /  Total 28F  /  Advantage -6", "--" where there is nothing.
    inline std::string line(const Numbers& n)
    {
        auto value = [](int v, const char* unit) { return v < 0 ? std::string("--") : std::to_string(v) + unit; };
        char adv[16] = "--";
        if (n.hasAdvantage) std::snprintf(adv, sizeof(adv), n.advantage ? "%+d" : "%d", n.advantage);
        return "Startup " + value(n.startup, "F") + "  /  Active " + value(n.active, "") + "  /  Recovery " + value(n.recovery, "") +
               "  /  Total " + value(n.total, "F") + "  /  Advantage " + adv;
    }

    struct Rgb { uint8_t r, g, b; };
    inline Rgb colour(Kind k)
    {
        switch (k)
        {
        case Kind::Startup:  return {32, 165, 165};
        case Kind::Active:   return {235, 75, 75};
        case Kind::Recovery: return {60, 125, 235};
        case Kind::Block:    return {228, 200, 55};
        case Kind::Hit:      return {240, 150, 40};
        case Kind::Down:     return {130, 80, 200};
        case Kind::Rise:     return {170, 130, 230};
        case Kind::Gap:      return {255, 80, 200};
        case Kind::Move:     return {96, 104, 112};
        case Kind::Fold:     return {200, 210, 222};
        default:             return {46, 50, 52};
        }
    }
    // Numbers on the light colours are dark.
    inline bool darkLabel(Kind k) { return k == Kind::Block || k == Kind::Hit || k == Kind::Gap; }
}
