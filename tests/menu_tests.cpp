// The menu's settings and rows, and where the names in the boxes go.
// g++ -std=c++17 -Wall -Wextra tests/menu_tests.cpp -o menu_tests && ./menu_tests
#include "../src/box_labels.h"
#include "../src/menu.h"
#include "../src/status.h"

static int g_failed = 0, g_checks = 0;
#define CHECK(x) do { ++g_checks; if (!(x)) { ++g_failed; std::printf("FAILED line %d: %s\n", __LINE__, #x); } } while (0)

int main()
{
    using namespace menu;
    // The list of box types in the ini.
    CHECK(groupsText(kAllGroups) == "all" && parseGroups("all") == kAllGroups);
    CHECK(groupsText(0) == "none" && parseGroups("none") == 0);
    for (unsigned m = 0; m <= kAllGroups; ++m)
        if (parseGroups(groupsText(m)) != m) { CHECK(!"round trip"); break; }
    CHECK(parseGroups(" Attack , hurt, nonsense") == 0b1001);
    // Every kind of box belongs to one switch.
    for (int k = 0; k < kGroups; ++k) CHECK(kGroupKind[groupOf(static_cast<hitbox::Kind>(k))] == static_cast<hitbox::Kind>(k));
    // Steps, also from a value of the ini that is none.
    CHECK(nextStep(kLoops, 300, 1) == 600 && nextStep(kLoops, 300, -1) == 180 && nextStep(kLoops, 900, 1) == 180 && nextStep(kLoops, 180, -1) == 900);
    CHECK(nextStep(kLoops, 420, 1) == 600 && nextStep(kLoops, 420, -1) == 300);
    // The cursor passes headers and goes round.
    CHECK(moveRow(kHitboxes, 1, 1) == 3 && moveRow(kHitboxes, 3, -1) == 1 && moveRow(kHitboxes, 0, -1) == 14 && moveRow(kMeter, 0, 1) == 1);
    // One switch changes one group; the defaults leave the show switch alone.
    Settings s;
    s.boxes = true;
    step(s, entries(kHitboxes)[6], 1);
    CHECK(s.groups == (kAllGroups & ~(1u << 3)));
    resetTab(s, kHitboxes);
    CHECK(s.groups == kAllGroups && s.boxes);
    for (int tab = 0; tab < kTabs; ++tab)
    {
        const View v = view(s, tab, 0, true, true, L"");
        CHECK(v.rows.size() == entries(tab).size() && !v.help.empty() && v.tabs == 3);
    }
    // The frame meter's tick boxes: each piece has one box, a box changes one piece, the cursor stays on the row's boxes.
    CHECK(partsText(meter::kAllParts) == "all" && parseParts("none") == 0);
    for (unsigned m = 0; m <= meter::kAllParts; ++m)
        if (parseParts(partsText(m)) != m) { CHECK(!"parts round trip"); break; }
    unsigned seen = 0;
    for (const Entry& e : entries(kMeter))
        for (const Entry& b : e.boxes)
        {
            CHECK(b.help[0] != 0);
            if (b.item != Item::Part) continue;
            CHECK(!(seen >> b.arg & 1));
            seen |= 1u << b.arg;
            Settings one;
            step(one, b, 1);
            CHECK(one.parts == (meter::kDefaultParts ^ 1u << b.arg));
        }
    CHECK(seen == meter::kAllParts);
    const Entry& last = entries(kMeter)[1];
    CHECK(columnOf(last, 9) == 2 && columnOf(last, -1) == 0 && &at(last, 2) == &last.boxes[2] && &at(entries(kTakeover)[0], 5) == &entries(kTakeover)[0]);
    s.parts = 0;
    s.attackData = s.meter = false;
    CHECK(!view(s, kMeter, 1, true, true, L"", 1).rows[1].ticks[1].on && view(s, kMeter, 1, true, true, L"", 7).column == 2);
    resetTab(s, kMeter);
    CHECK(s.parts == meter::kDefaultParts && s.attackData && !s.meter);
    CHECK(view(s, kMeter, 1, true, true, L"", 0).help != view(s, kMeter, 1, true, true, L"", 1).help);
    CHECK(view(s, 0, 0, false, true, L"").tabs == 2);
    CHECK(view(s, 0, 0, false, true, L"").rows[6].swatch);

    // Names: the attack's first, another one a line lower, the same one once, none for a box off the picture.
    using boxlabels::Label;
    auto box = [](double x0, double y0, double x1, double y1, int text, int rank)
    { Label l; l.x0 = x0; l.y0 = y0; l.x1 = x1; l.y1 = y1; l.width = 50; l.text = text; l.rank = rank; return l; };
    std::vector<Label> n = {box(100, 100, 300, 300, 1, 5), box(100, 100, 200, 200, 2, 1), box(105, 102, 250, 250, 1, 5), box(-90, 0, -10, 50, 3, 0)};
    boxlabels::place(n, 20, 1000, 500);
    CHECK(n[1].shown && n[1].y == 101 && n[1].x == 103);
    CHECK(n[0].shown && n[0].y == 121);
    CHECK(!n[2].shown && !n[3].shown);

    // The buttons for pause and single frames.
    {
        using namespace binds;
        const auto freeKeys = [](int) { return false; };
        Now b = resolve(Binds{}, 0, freeKeys);
        CHECK(b.pad[kPause] == kR3 && b.pad[kForward] == kStickRight && b.pad[kBackOne] == kStickLeft);
        CHECK(b.key[kPause] == kF3 && b.key[kForward] == kF1 && b.key[kBackOne] == (kF1 | kShift));
        // R3 fights: L3. L3 saves too: View. The right stick is used: whatever is left, and no button twice.
        CHECK(resolve(Binds{}, bit(kR3), freeKeys).pad[kPause] == kL3);
        CHECK(resolve(Binds{}, bit(kR3) | bit(kL3), freeKeys).pad[kPause] == kShare);
        b = resolve(Binds{}, uint64_t{0xF} << kStickUp, freeKeys);
        CHECK(b.pad[kPause] == kR3 && b.pad[kForward] == kL3 && b.pad[kBackOne] == kShare);
        b = resolve(Binds{}, ~uint64_t{0}, freeKeys);
        CHECK(b.pad[kPause] == kNone && b.pad[kForward] == kNone && b.pad[kBackOne] == kNone && padName(b.pad[0]) == L"None");
        // A choice comes before the automatic ones, and gives way to a fight button, Start or a direction.
        Binds c;
        c.pad[kForward] = kR3;
        CHECK(resolve(c, 0, freeKeys).pad[kForward] == kR3 && resolve(c, 0, freeKeys).pad[kPause] == kL3);
        CHECK(resolve(c, bit(kR3), freeKeys).pad[kForward] == kStickRight);
        c.pad[kForward] = kStart;
        CHECK(resolve(c, 0, freeKeys).pad[kForward] == kStickRight);
        c.key[kPause] = 'K';
        CHECK(resolve(c, 0, freeKeys).key[kPause] == 'K' && resolve(c, 0, [](int vk) { return vk == 'K'; }).key[kPause] == kF3);
        // Whatever is chosen and taken: never a taken button, never one twice.
        for (int p = 0; p <= kLastPad; ++p)
            for (int f = 0; f <= kLastPad; ++f)
                for (uint64_t taken : {uint64_t{0}, bit(9) | bit(8), bit(32), bit(18) | bit(20) | bit(10), uint64_t{0xF} << 14})
                {
                    Binds x;
                    x.pad[kPause] = p;
                    x.pad[kForward] = f;
                    const Now o = resolve(x, taken, freeKeys);
                    for (int i = 0; i < kActions; ++i)
                        if (o.pad[i] == kNone || (bit(o.pad[i]) & (taken | kFixed)) || o.pad[i] == o.pad[(i + 1) % kActions]) { CHECK(!"buttons"); p = f = 99; }
                }
        // The ini.
        for (int p = kFirstPad; p <= kLastPad; ++p) CHECK(parsePad(padText(p)) == (kFixed & bit(p) ? kAuto : p));
        CHECK(padText(kAuto) == "auto" && parsePad("auto") == kAuto && parsePad("") == kAuto && parsePad(" R3 ") == kR3 && parsePad("nonsense") == kAuto);
        for (int vk = 0; vk < 256; ++vk)
            for (int shift : {0, kShift})
                if (parseKey(keyText(vk | shift), -7) != (keyReserved(vk) ? -7 : vk | shift)) CHECK(!"key round trip");
        CHECK(keyText(kF1 | kShift) == "Shift+F1" && parseKey("shift + f1", 0) == (kF1 | kShift) && parseKey("k", 0) == 'K' && parseKey("#186", 0) == 186);
        for (const char* bad : {"", "f25", "f2", "#", "#999", "#27", "esc", "shift+", "shift", "f1x"}) CHECK(parseKey(bad, 5) == 5);
        CHECK(keyName(kF1 | kShift) == L"Shift F1" && keyName(kNone) == L"None" && keyName(0x20) == L"Space" && keyName(186) == L"Key 186");
        CHECK(keyName(186, [](int) { return L';'; }) == L";" && padName(kStickLeft) == L"R \x2190" && padName(14) == L"A" && padName(21) == L"R2");

        // Their rows.
        int rows = 0;
        const auto& e = entries(kTakeover);
        for (int i = 0; i < static_cast<int>(e.size()); ++i)
        {
            if (e[i].item != Item::Bind) continue;
            ++rows;
            CHECK(columnOf(e[i], 5) == 1 && columnOf(e[i], -1) == 0 && &at(e[i], 1) == &e[i] && e[i].help[0]);
            const Now now = resolve(Binds{}, 0, freeKeys);
            const View v = view(s, kTakeover, i, true, true, L"", 1, now), w = view(s, kTakeover, i, true, true, L"", 1, now, true);
            CHECK(v.rows[i].cells.size() == 2 && v.rows[i].cells[0] == padName(now.pad[e[i].arg]) && v.rows[i].cells[1] == keyName(now.key[e[i].arg]));
            CHECK(v.column == 1 && w.waiting && w.rows[i].cells[1] == L"..." && w.rows[i].cells[0] == v.rows[i].cells[0] && !(v == w));
        }
        CHECK(rows == kActions);
        s.buttons = c;
        resetTab(s, kMeter);
        CHECK(s.buttons == c);
        resetTab(s, kTakeover);
        CHECK(s.buttons == Binds{});
    }

    // The takeover's bar and box.
    {
        using namespace status;
        CHECK(tenths(1000) == 10 && tenths(901) == 10 && tenths(900) == 9 && tenths(1) == 1 && tenths(0) == 0);
        CHECK(frameTenths(300) == 50 && frameTenths(1) == 1 && frameTenths(0) == 0 && frameTenths(-5) == 0 && decimal(47) == L"4.7");
        CHECK(status::seconds(300) == L"5 s" && status::seconds(150) == L"2.5 s" && status::seconds(900) == L"15 s");
        CHECK(position(52, 52) == L"52" && position(47, 52) == L"47 / 52" && position(53, 52) == L"53" && position(0, 52) == L"0 / 52");
        CHECK(dashes(300) == 5 && dashes(180) == 3 && dashes(900) == 15 && dashes(7200) == 15 && dashes(30) == 1 && dashes(150) == 3);
        CHECK(lit(300, 50) == 5 && lit(300, 41) == 5 && lit(300, 40) == 4 && lit(300, 1) == 1 && lit(300, 0) == 0 && lit(300, 99) == 5);
        CHECK(lit(7200, 1200) == 15 && lit(7200, 1) == 1 && lit(3, 1) == 1);
        // The loop's choices: off, 3, 5, 10, 15 s and round, both ways.
        bool on = false;
        int frames = 300;
        std::string walk;
        for (int i = 0; i < 6; ++i) { stepLoop(on, frames, 1); walk += on ? std::to_string(frames / 60) + " " : "off "; }
        CHECK(walk == "3 5 10 15 off 3 ");
        walk.clear();
        for (int i = 0; i < 6; ++i) { stepLoop(on, frames, -1); walk += on ? std::to_string(frames / 60) + " " : "off "; }
        CHECK(walk == "off 15 10 5 3 off ");
        on = true, frames = 240; // from the ini
        stepLoop(on, frames, 1);
        CHECK(on && frames == 300);
    }

    std::printf("%d of %d checks passed\n", g_checks - g_failed, g_checks);
    return g_failed != 0;
}
