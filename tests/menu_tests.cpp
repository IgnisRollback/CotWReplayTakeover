// The menu's settings and rows, and where the names in the boxes go.
// g++ -std=c++17 -Wall -Wextra tests/menu_tests.cpp -o menu_tests && ./menu_tests
#include "../src/box_labels.h"
#include "../src/menu.h"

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

    std::printf("%d of %d checks passed\n", g_checks - g_failed, g_checks);
    return g_failed != 0;
}
