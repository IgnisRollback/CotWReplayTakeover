// Made-up exchanges played through the frame meter's logic.
// g++ -std=c++17 -Wall -Wextra tests/frame_meter_tests.cpp -o frame_meter_tests && ./frame_meter_tests
#include "../src/frame_meter.h"
#include <cstring>

using namespace meter;
static int g_failed = 0, g_checks = 0;
#define CHECK(x) do { ++g_checks; if (!(x)) { ++g_failed; std::printf("FAILED line %d: %s\n", __LINE__, #x); } } while (0)

// Drives the model the way the game does: types, states, run counts and its own advantage counters.
struct Game
{
    Model m;
    int count[2]{};
    char prev[2]{'.', '.'};
    GameAdvantage adv;
    int freed[2]{};

    // s startup, a active, r recovery, b block, h hit, d down, u getting up, m movement, c contact not named yet,
    // . free. A capital letter starts a new run.
    static Sample sample(char k)
    {
        switch (k)
        {
        case 's': return {kBitStartup | kBitAction, 0x23, 0};
        case 'a': return {kBitActive, 0x23, 0};
        case 'r': return {kBitRecovery, 0x23, 0};
        case 'b': return {kBitStun, kStateBlock, 0};
        case 'h': return {kBitStun, 0x2D, 0};
        case 'd': return {kBitStun, kStateLying, 0};
        case 'u': return {kBitStun, kStateRise, 0};
        case 'm': return {kBitAction, 0x0D, 0};
        case 'c': return {kBitStun, 0, 0};
        }
        return {};
    }
    static int group(char k) { return std::strchr("sar", k) ? 1 : std::strchr("bhduc", k) ? 2 : k == 'm' ? 3 : 0; }

    void play(const char* p1, const char* p2)
    {
        const size_t n = (std::max)(std::strlen(p1), std::strlen(p2));
        const char* row[2] = {p1, p2};
        for (size_t f = 0; f < n; ++f)
        {
            Sample s[2];
            char now[2];
            bool contact[2]{};
            for (int i = 0; i < 2; ++i)
            {
                const char raw = f < std::strlen(row[i]) ? row[i][f] : '.';
                const char k = now[i] = static_cast<char>(raw >= 'A' && raw <= 'Z' ? raw + 32 : raw);
                const bool fresh = k != raw || group(k) != group(prev[i]);
                contact[i] = fresh && group(k) == 2;
                count[i] = group(k) == 0 ? 0 : fresh ? 1 : count[i] + 1;
                s[i] = sample(k);
                s[i].count = count[i];
                prev[i] = k;
            }
            for (int i = 0; i < 2; ++i)
                if (contact[1 - i]) { adv.pending[i] = true; freed[0] = freed[1] = 0; }
            for (int i = 0; i < 2; ++i)
            {
                if (!adv.pending[i]) continue;
                const bool a = !group(now[i]) || group(now[i]) == 3, d = !group(now[1 - i]) || group(now[1 - i]) == 3;
                if (a && d) { adv.pending[i] = false; adv.value[i] = freed[0] - freed[1]; }
                else if (a) ++freed[0];
                else if (d) ++freed[1];
            }
            m.step(s[0], s[1], adv);
        }
    }
    void wait(int frames) { play(std::string(frames, '.').c_str(), ""); }
};

static std::string rowText(const Bar& b, int side)
{
    std::string t;
    for (const auto& c : b.cell[side]) t += ".msarbhdu?gF"[static_cast<int>(c.kind)];
    while (!t.empty() && t.back() == '.') t.pop_back();
    return t;
}
static std::string labels(const Bar& b, int side)
{
    std::string t;
    for (const auto& c : b.cell[side]) if (c.label) t += (t.empty() ? "" : " ") + std::to_string(c.label);
    return t;
}

int main()
{
    const std::string s7(7, 's'), r18(18, 'r');
    {   // the approved picture: 8 startup, 3 active, 18 recovery, -6 on block
        Game g;
        g.play((s7 + "aaa" + r18).c_str(), (std::string(8, '.') + std::string(14, 'b')).c_str());
        g.wait(5);
        CHECK(line(g.m.numbers(0)) == "Startup 8F  /  Active 3  /  Recovery 18  /  Total 28F  /  Advantage -6");
        CHECK(line(g.m.numbers(1)) == "Startup --  /  Active --  /  Recovery --  /  Total --  /  Advantage +6");
        const Bar b = layout(g.m.columns());
        CHECK(rowText(b, 0) == s7 + "aaa" + r18);
        CHECK(rowText(b, 1) == std::string(8, '.') + std::string(14, 'b'));
        CHECK(labels(b, 0) == "7 3 18");
        CHECK(labels(b, 1) == "14");
        CHECK(b.cell[0][6].label == 7 && b.cell[0][27].label == 18);
        int who = -1, adv = 0;
        CHECK(g.m.counted(who, adv) && who == 0 && adv == -6);
        // It stays until the next exchange, which starts at the left again. Moving about doesn't start one.
        g.wait(100);
        g.play("mmmmmmmm", "");
        g.wait(60);
        CHECK(g.m.columns().size() == 28 && g.m.numbers(0).total == 28);
        g.play("ssar", "");
        CHECK(rowText(layout(g.m.columns()), 0) == "ssar");
        CHECK(!g.m.numbers(0).hasAdvantage && g.m.numbers(0).startup == 3);
    }
    {   // startup shows as soon as the move is active, the rest when it is over
        Game g;
        g.play("ssss", "");
        CHECK(line(g.m.numbers(0)) == "Startup --  /  Active --  /  Recovery --  /  Total --  /  Advantage --");
        g.play("aarr", "");
        CHECK(g.m.numbers(0).startup == 5 && g.m.numbers(0).active == -1 && g.m.numbers(0).total == -1);
        g.wait(1);
        CHECK(g.m.numbers(0).active == 2 && g.m.numbers(0).recovery == 2 && g.m.numbers(0).total == 8);
    }
    {   // even on hit, and a multi-hit move's active frames run from the first to the last
        Game g;
        g.play("ssarrarrr", "..hhhhhhh");
        g.wait(3);
        CHECK(g.m.numbers(0).startup == 3 && g.m.numbers(0).active == 4 && g.m.numbers(0).recovery == 3);
        CHECK(line(g.m.numbers(0)).find("Advantage 0") != std::string::npos);
        CHECK(line(g.m.numbers(1)).find("Advantage 0") != std::string::npos);
    }
    {   // a gap in a block string, with its length; both runs of blockstun counted apart
        Game g;
        g.play("ssarrrSsarrrr", "...bbbb..bbbbbb");
        g.wait(2);
        const Bar b = layout(g.m.columns());
        CHECK(rowText(b, 1) == "...bbbbggbbbbbb");
        CHECK(labels(b, 1) == "4 2 6");
        CHECK(g.m.numbers(0).total == 7);
    }
    {   // no gap: the second block starts a run of its own
        Game g;
        g.play("ssarSarrr", "..bbbBbbbb");
        CHECK(labels(layout(g.m.columns()), 1) == "3 5");
    }
    {   // free for longer than a gap, or attacking in between, is no gap
        Game g;
        g.play("ssarrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrSarr", "..bb.......................................hhh");
        CHECK(rowText(layout(g.m.columns()), 1).find('g') == std::string::npos);
        Game h;
        h.play("ssarrrssarrr", "..bb.ssshhhh");
        CHECK(rowText(layout(h.m.columns()), 1) == "..bb.ssshhhh");
    }
    {   // both free for a moment: still the same exchange, and that moment is on the bar
        Game g;
        g.play("ssarr", "..bbb");
        g.wait(4);
        g.play("ssarr", "..bbb");
        CHECK(rowText(layout(g.m.columns()), 0) == "ssarr....ssarr");
        CHECK(rowText(layout(g.m.columns()), 1) == "..bbbggggggbbb");
        g.wait(kQuietFrames);
        CHECK(!g.m.open());
        CHECK(g.m.columns().size() == 14);
    }
    {   // the jump before an attack is kept, what came before it isn't
        Game g;
        g.play("mmmm", "");
        g.wait(3);
        g.play("mmmmmmssaam", "........hhhhhh");
        CHECK(rowText(layout(g.m.columns()), 0) == "mmmmmmssaam");
        CHECK(g.m.numbers(0).startup == 3 && g.m.numbers(0).total == 4);
    }
    {   // the stun's first frame isn't named: not drawn until it is, then like the rest
        Game g;
        g.play("ssa", "..c");
        CHECK(rowText(layout(g.m.columns()), 1) == "");
        g.play("rrr", "bbb");
        CHECK(rowText(layout(g.m.columns()), 1) == "..bbbb");
        CHECK(labels(layout(g.m.columns()), 1) == "4");
    }
    {   // a knockdown: long stretches fold, nothing scrolls off, the numbers count every frame
        Game g;
        g.play(("ssssaarrrrrrrr" + std::string(90, '.')).c_str(), ("...." + std::string(20, 'h') + std::string(60, 'd') + std::string(20, 'u')).c_str());
        g.wait(3);
        const Bar b = layout(g.m.columns());
        const std::string t = rowText(b, 1);
        CHECK(t.size() == static_cast<size_t>(kCells));
        CHECK(t.substr(0, 5) == "....h" && t.find('F') != std::string::npos);
        CHECK(rowText(b, 0).substr(0, 14) == "ssssaarrrrrrrr");
        CHECK(labels(b, 1) == "20 60 20");
        CHECK(g.m.numbers(0).advantage == 90);
    }
    {   // too busy to fold: the newest cells stay
        Game g;
        std::string p;
        for (int i = 0; i < 40; ++i) p += "Sar";
        g.play(p.c_str(), "");
        CHECK(rowText(layout(g.m.columns()), 0).size() == static_cast<size_t>(kCells));
        CHECK(rowText(layout(g.m.columns()), 0).substr(77) == "sar");
    }
    {   // a reload keeps the last try on the bar, and an advantage from before it isn't taken over
        Game g;
        g.play("ssarrrrr", "..bbb");
        g.m.jump();
        CHECK(g.m.columns().size() == 8);
        g.wait(3);
        CHECK(g.m.columns().size() == 8);
        CHECK(!g.m.numbers(0).hasAdvantage);
        CHECK(g.m.numbers(0).total == -1); // cut short by the reload: its length isn't known
        g.play("ssarr", "..bbbb");
        g.wait(1);
        CHECK(g.m.columns().size() == 6 && g.m.numbers(0).advantage == 1);
    }
    {   // reloaded into a wake-up: the frame shown during the countdown doesn't take the last try away, playing on does
        Game g;
        g.play("ssarrrrr", "..bbb");
        g.wait(2);
        g.m.jump();
        g.play("", "u");
        CHECK(g.m.columns().size() == 8 && g.m.numbers(0).total == 8 && g.m.numbers(0).advantage == -3);
        g.play("ssarrr", "uuuuuhhhh");
        g.wait(2);
        CHECK(rowText(layout(g.m.columns()), 1) == "uuuuuuhhhh" && rowText(layout(g.m.columns()), 0) == ".ssarrr");
        CHECK(g.m.numbers(0).startup == 3 && g.m.numbers(0).total == 6);
    }
    {   // reloaded in the middle of a move: the game's count gives the frames before; past startup nothing is made up
        Model m;
        const GameAdvantage none;
        for (int c = 4; c <= 6; ++c) m.step({kBitStartup, 0x23, c}, {}, none);
        m.step({kBitActive, 0x23, 7}, {}, none);
        m.step({kBitRecovery, 0x23, 8}, {}, none);
        m.step({}, {}, none);
        CHECK(m.numbers(0).startup == 7 && m.numbers(0).total == 8);
        m.jump();
        m.step({kBitActive, 0x23, 7}, {}, none);
        for (int c = 8; c <= 14; ++c) m.step({kBitRecovery, 0x23, c}, {}, none);
        CHECK(m.numbers(0).startup == -1);
        m.step({}, {}, none);
        CHECK(m.numbers(0).total == -1);
    }
    {   // type and state to kind
        CHECK(kindOf({kBitStun | kBitActive, kStateGuardCrushed, 1}) == Kind::Block);
        CHECK(kindOf({kBitShot | kBitRecovery, 0x28, 1}) == Kind::Active);
        CHECK(kindOf({kBitParry | kBitStartup, 0x28, 1}) == Kind::Startup);
        CHECK(kindOf({kBitStun, kStateFalling, 1}) == Kind::Down && kindOf({kBitStun, kStateRise2, 1}) == Kind::Rise);
        CHECK(kindOf({}) == Kind::Free);
    }
    {   // a counter is never active and a throw has a frame before its active one: startup as the game counts it
        Game g;
        g.play("ssrrrrrr", "");
        g.wait(1);
        CHECK(line(g.m.numbers(0)) == "Startup 3F  /  Active --  /  Recovery --  /  Total 8F  /  Advantage --");
        g.play("Ssrarrr", "");
        g.wait(1);
        CHECK(g.m.numbers(0).startup == 3 && g.m.numbers(0).active == 1 && g.m.numbers(0).total == 7);
    }
    {   // a new hit takes the last one's advantage off the lines, a move that touches nothing doesn't
        Game g;
        g.play("ssarrrrr", "..bbb");
        g.wait(2);
        g.play("ssar", "");
        CHECK(g.m.numbers(0).hasAdvantage && g.m.numbers(0).advantage == -3);
        g.wait(2);
        g.play("ssa", "..h");
        CHECK(!g.m.numbers(0).hasAdvantage && !g.m.numbers(1).hasAdvantage);
    }
    {   // a combo's short stretches are never folded
        Game g;
        std::string a, b;
        for (int i = 0; i < 12; ++i) { a += "Ssssaaarrrrrrrrr"; b += "hhhhhhhhhhhhhhhh"; }
        g.play(a.c_str(), b.c_str());
        CHECK(rowText(layout(g.m.columns()), 0).find('F') == std::string::npos);
    }
    {   // what a move beats: its frames in the text, a line beside the cells, and the cells themselves as before
        Model m;
        const GameAdvantage none;
        auto move = [&](const char* kinds, const std::vector<uint8_t>& invul, uint8_t absorb = 0)
        {
            for (int f = 0; kinds[f]; ++f)
            {
                Sample s = Game::sample(kinds[f]);
                s.count = f + 1;
                s.invul = f < static_cast<int>(invul.size()) ? invul[f] : 0;
                s.absorb = f < 2 ? absorb : 0;
                m.step(s, {}, none);
            }
            m.step({}, {}, none);
        };
        // As recorded in the game: Ken's action 335, full and throw on 1-4, still full while active.
        move("ssssaaaarrr", {9, 9, 9, 9, 9, 9, 9, 9});
        CHECK(line(m.numbers(0)) == "Startup 5F  /  Active 4  /  Recovery 3  /  Total 11F  /  Advantage --  /  Invul 1-8");
        Bar b = layout(m.columns());
        CHECK(rowText(b, 0) == "ssssaaaarrr" && labels(b, 0) == "4 4 3");
        CHECK(b.cell[0][0].mark == Mark::Invul && b.cell[0][7].mark == Mark::Invul && b.cell[0][8].mark == Mark::None);
        CHECK(b.cell[0][7].throwSafe && !b.cell[0][8].throwSafe && b.cell[1][0].mark == Mark::None);
        // His 337: to air attacks only; and a move with none after it shows none.
        move("sssar", {2, 2, 2, 2});
        CHECK(line(m.numbers(0)).find("Air invul 1-4") != std::string::npos);
        move("Ssar", {});
        CHECK(line(m.numbers(0)).find("nvul") == std::string::npos);
        move("ssar", {0, kInvulAllButThrow, kInvulStrike});
        CHECK(line(m.numbers(0)).find("Strike invul 2-3") != std::string::npos);
        move("ssar", {kInvulThrow, kInvulShot}, kAbsorbGuardPoint);
        CHECK(line(m.numbers(0)).find("Projectile invul 2  /  Throw invul 1  /  Guard point 1-2") != std::string::npos);
        // A counter: the recorder's own bit is enough. Free frames have no line, but are shown safe from throws.
        m.step({kBitParry | kBitRecovery, 0x28, 1}, {0, 0, 0, kInvulThrow | kInvulFull, 0}, none);
        b = layout(m.columns());
        int last = kCells - 1;
        while (last > 0 && b.cell[0][last].kind == Kind::Free) --last;
        CHECK(b.cell[0][last].mark == Mark::Counter && b.cell[1][last].mark == Mark::None && b.cell[1][last].throwSafe);
    }
    {   // a projectile: the move goes on in a second action after its startup, and is still one move
        Game g;
        g.play("ssssssssARrrrr", "");
        g.wait(1);
        CHECK(g.m.numbers(0).startup == 9 && g.m.numbers(0).active == 1 && g.m.numbers(0).recovery == 5 && g.m.numbers(0).total == 14);
        g.play("SsarSsar", ""); // two moves in a row are still two
        g.wait(1);
        CHECK(g.m.numbers(0).startup == 3 && g.m.numbers(0).total == 4);
    }
    {   // each piece can be left out; the cells never change
        Model m;
        const GameAdvantage none;
        const uint8_t bits[] = {kInvulFull | kInvulThrow, kInvulAir, kInvulThrow, 0};
        for (int f = 0; f < 4; ++f) m.step({kBitStartup, 0x23, f + 1, bits[f], 0}, {}, none);
        m.step({}, {}, none);
        auto without = [&](Part p) { return kAllParts & ~(1u << p); };
        const Bar all = layout(m.columns()), nothing = layout(m.columns(), 0);
        CHECK(rowText(all, 0) == "ssss" && rowText(nothing, 0) == "ssss" && labels(all, 0) == "4" && labels(nothing, 0).empty());
        CHECK(nothing.cell[0][0].mark == Mark::None && nothing.cell[0][1].mark == Mark::None && !nothing.cell[0][2].throwSafe);
        const Bar noInvul = layout(m.columns(), without(kPartInvul)), noAir = layout(m.columns(), without(kPartAirInvul)), noThrow = layout(m.columns(), without(kPartThrowSafe));
        CHECK(noInvul.cell[0][0].mark == Mark::None && noInvul.cell[0][1].mark == Mark::AirInvul && noInvul.cell[0][2].throwSafe);
        CHECK(noAir.cell[0][0].mark == Mark::Invul && noAir.cell[0][1].mark == Mark::None);
        CHECK(!noThrow.cell[0][0].throwSafe && noThrow.cell[0][0].mark == Mark::Invul);
        const Numbers& n = m.numbers(0);
        CHECK(line(n, {}, 0, 0).empty() && line(n, {}, 0, 1u << kPartAdvantage) == "Advantage --");
        CHECK(line(n, {}, 0, 1u << kPartInvulText) == "Invul 1  /  Air invul 2");
        CHECK(line(n, {}, 0, 1u << kPartInvulText | 1u << kPartThrowSafe) == "Invul 1  /  Air invul 2  /  Throw invul 3");
        CHECK(line(n, {}, 0, without(kPartNumbers)).find("Startup") == std::string::npos);
    }
    {   // what the exchange was, on the attacker's line
        Game g;
        g.play("ssarrrrrrrrr", "..bbbb");
        g.wait(3);
        Contact c = contactOf(g.m.columns());
        CHECK(c.hit == 1 && c.blocked && !c.down && !c.gap);
        CHECK(line(g.m.numbers(0), c, 0).find("Advantage -6 (block)  /  Punishable (6F or faster)") != std::string::npos);
        CHECK(line(g.m.numbers(1), c, 1).find("Advantage +6 (block)") != std::string::npos && line(g.m.numbers(1), c, 1).find("Punish") == std::string::npos);
        Game h;
        h.play("ssarrrSsarrrr", "...bbbb..hhhhhh");
        h.wait(2);
        c = contactOf(h.m.columns());
        CHECK(c.hit == 1 && !c.blocked && c.gap == 2);
        CHECK(line(h.m.numbers(0), c, 0).find("(hit)  /  Gap 2") != std::string::npos);
        Game d;
        d.play("ssarrr", "..hhhhdddddduuuu");
        d.wait(2);
        c = contactOf(d.m.columns());
        CHECK(c.hit == 1 && c.down && line(d.m.numbers(0), c, 0).find("KD Advantage +10") != std::string::npos);
        CHECK(contactOf({}).hit == -1);
    }
    {   // a hit whose stun is named during the freeze: coloured at once, for the one that waits only
        Game g;
        g.play("ssa", "..c");
        CHECK(g.m.waiting(1) && !g.m.waiting(0));
        const unsigned before = g.m.revision();
        g.m.name(1, 0x05); // still the state from before the hit
        CHECK(g.m.waiting(1) && g.m.revision() == before);
        g.m.name(1, kStateBlock);
        CHECK(!g.m.waiting(1) && g.m.revision() != before && rowText(layout(g.m.columns()), 1) == "..b");
    }
    {   // nothing at all, and a very long exchange stays bounded
        Game g;
        CHECK(rowText(layout(g.m.columns()), 0).empty());
        for (int i = 0; i < 500; ++i) g.play("Ssaarrrrrr", "");
        CHECK(g.m.columns().size() <= kMaxColumns);
        g.m.clear();
        CHECK(g.m.columns().empty() && g.m.numbers(0).total == -1);
    }
    {   // back to the meter of the saved moment, and the same moves again: the same picture, and it is drawn again
        Game g;
        g.play("ssarr", "..hhhhh");
        const Model kept = g.m;
        const std::string then = rowText(layout(kept.columns()), 0);
        g.play("Ssaarrrr", "");
        const std::string later = rowText(layout(g.m.columns()), 0);
        const unsigned before = g.m.revision();
        g.m.restore(kept);
        CHECK(g.m.revision() != before && rowText(layout(g.m.columns()), 0) == then && later != then);
        g.play("Ssaarrrr", "");
        CHECK(rowText(layout(g.m.columns()), 0) == later);
    }
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
