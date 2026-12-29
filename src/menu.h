// The mod's menu (F2): its tabs, rows and settings, and the view the painter (menu_paint.h) draws. The layout is that of
// Ignis' training menu for KOF XV.
// Pure: no Windows, no game memory (tests/menu_tests.cpp).
#pragma once
#include <cstdio>
#include <iterator>
#include <string>
#include <vector>

#include "binds.h"
#include "frame_meter.h"
#include "hitboxes.h"

namespace menu
{
    // The box types in the menu's order.
    constexpr int kGroups = static_cast<int>(hitbox::Kind::Count);
    constexpr hitbox::Kind kGroupKind[kGroups] = {hitbox::Kind::Attack, hitbox::Kind::Throw, hitbox::Kind::Shot, hitbox::Kind::Hurt,
                                                  hitbox::Kind::Throwable, hitbox::Kind::Special, hitbox::Kind::Guard, hitbox::Kind::Push};
    constexpr const char* kGroupName[kGroups] = {"attack", "throw", "projectile", "hurt", "throwable", "armor", "guard", "push"}; // in the ini
    constexpr unsigned kAllGroups = (1u << kGroups) - 1;

    inline meter::Rgb colourOf(hitbox::Kind k)
    {
        switch (k)
        {
        case hitbox::Kind::Attack:    return {255, 45, 45};
        case hitbox::Kind::Throw:     return {255, 70, 200};
        case hitbox::Kind::Shot:      return {255, 140, 30};
        case hitbox::Kind::Hurt:      return {60, 140, 255};
        case hitbox::Kind::Throwable: return {70, 200, 110};
        case hitbox::Kind::Special:   return {200, 110, 255};
        case hitbox::Kind::Guard:     return {170, 175, 185};
        default:                      return {240, 220, 70}; // push
        }
    }
    inline int groupOf(hitbox::Kind k)
    {
        for (int i = 0; i < kGroups; ++i)
            if (kGroupKind[i] == k) return i;
        return 0;
    }

    struct Settings
    {
        bool boxes = false;
        int who = 0;                 // whose boxes: 0 both, 1 P1, 2 P2 (projectiles show with either)
        unsigned groups = kAllGroups;
        bool names = true;           // each box's name inside it
        int fill = 25;               // opacity in percent, 0 = outlines only
        int line = 2;                // outline in pixels at 1080p
        bool meter = true;           // frame meter and attack data
        bool attackData = true;      // the panels below the health bars, while the meter shows
        unsigned parts = meter::kDefaultParts;
        bool loop = true;
        int loopFrames = 300;        // 60 a second
        int waitMs = 1000;           // countdown before control
        bool ko = false;
        binds::Binds buttons;        // pause, one frame on, one frame back
    };
    constexpr int kFills[] = {0, 25, 45, 70}, kLines[] = {1, 2, 3}, kLoops[] = {180, 300, 600, 900}, kWaits[] = {0, 1000, 2000, 3000};

    // The step after `value` (dir 1) or before it (-1), round the ends. A value from the ini needn't be a step.
    template <size_t N> int nextStep(const int (&steps)[N], int value, int dir)
    {
        if (dir > 0)
        {
            for (size_t i = 0; i < N; ++i) if (steps[i] > value) return steps[i];
            return steps[0];
        }
        for (size_t i = N; i-- > 0;) if (steps[i] < value) return steps[i];
        return steps[N - 1];
    }

    // The loop as one choice, off included.
    inline void stepLoop(bool& on, int& frames, int dir)
    {
        if (!on) { on = true; frames = dir > 0 ? kLoops[0] : kLoops[std::size(kLoops) - 1]; return; }
        const int next = nextStep(kLoops, frames, dir);
        if (dir > 0 ? next < frames : next > frames) on = false; // round the end: off lies between
        else frames = next;
    }

    // "all", "none" or a list like "attack,hurt".
    template <size_t N> std::string listText(const char* const (&names)[N], unsigned mask)
    {
        constexpr unsigned all = (1u << N) - 1;
        if ((mask & all) == all) return "all";
        std::string out;
        for (size_t i = 0; i < N; ++i)
            if (mask >> i & 1) out += (out.empty() ? "" : ",") + std::string(names[i]);
        return out.empty() ? "none" : out;
    }
    template <size_t N> unsigned parseList(const char* const (&names)[N], const std::string& text) // names it doesn't know are skipped
    {
        std::string t;
        for (char c : text) if (c != ' ') t += static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
        if (t.empty() || t == "all") return (1u << N) - 1;
        unsigned mask = 0;
        t = "," + t + ",";
        for (size_t i = 0; i < N; ++i)
            if (t.find("," + std::string(names[i]) + ",") != std::string::npos) mask |= 1u << i;
        return mask;
    }
    inline std::string groupsText(unsigned mask) { return listText(kGroupName, mask); }
    inline unsigned parseGroups(const std::string& text) { return parseList(kGroupName, text); }

    // The frame meter's pieces in the ini, by meter::Part.
    constexpr const char* kPartName[meter::kParts] = {"numbers", "invultext", "punishable", "advantage", "gap", "counts", "invul", "airinvul", "throwsafe"};
    inline std::string partsText(unsigned mask) { return listText(kPartName, mask); }
    inline unsigned parseParts(const std::string& text) { return parseList(kPartName, text); }

    enum Tab { kHitboxes, kMeter, kTakeover, kTabs };
    inline const wchar_t* tabName(int tab) { return tab == kHitboxes ? L"Hitboxes" : tab == kMeter ? L"Frame meter" : L"Takeover"; }
    inline int tabCount(bool replay) { return replay ? kTabs : kTakeover; } // there is no takeover in training

    enum class Item { Header, Boxes, Who, Group, Names, Fill, Line, Meter, AttackData, Part, Loop, Every, Wait, Ko,
                      Bind,     // a button to choose, for the controller and for the keyboard
                      Checks }; // a row of tick boxes, each an entry of its own
    struct Entry
    {
        Item item; int arg; const wchar_t* label; const wchar_t* help;
        std::vector<Entry> boxes = {}; // Checks: side by side at the right end of the row
    };
    // What the cursor is on: a Checks row's box, else the row itself.
    inline int columnsOf(const Entry& row) { return row.item == Item::Bind ? 2 : static_cast<int>(row.boxes.size()); }
    inline int columnOf(const Entry& row, int column) { return (std::max)(0, (std::min)(column, columnsOf(row) - 1)); }
    inline const Entry& at(const Entry& row, int column) { return row.boxes.empty() ? row : row.boxes[columnOf(row, column)]; }

    inline const std::vector<Entry>& entries(int tab)
    {
        static const std::vector<Entry> boxes = {
            {Item::Boxes, 0, L"Show hitboxes", L"Boxes over the fight: where each fighter can be hit, and where attacks hit."},
            {Item::Who, 0, L"Players", L"Whose boxes show. Projectiles show with either player."},
            {Item::Header, 0, L"What to show", L""},
            {Item::Group, 0, L"Attacks", L"Where a strike hits."},
            {Item::Group, 1, L"Throws", L"How far a throw reaches."},
            {Item::Group, 2, L"Projectiles", L"Where a projectile hits."},
            {Item::Group, 3, L"Hurtboxes", L"Where a fighter can be hit."},
            {Item::Group, 4, L"Throw hurtboxes", L"Where a fighter can be thrown."},
            {Item::Group, 5, L"Armor and counters", L"Armor, counters, and boxes that stop or reflect projectiles."},
            {Item::Group, 6, L"Guard boxes", L"Where a guard stops an attack."},
            {Item::Group, 7, L"Push boxes", L"The bodies: they push each other and never overlap."},
            {Item::Header, 0, L"Look", L""},
            {Item::Names, 0, L"Names in the boxes", L"What each box is, written inside it."},
            {Item::Fill, 0, L"Fill opacity", L"How solid the boxes are. Off leaves the outlines only."},
            {Item::Line, 0, L"Outline width", L"How thick the outlines are."}};
        static const std::vector<Entry> meter = {
            {Item::Checks, 0, L"Show", L"", {
                {Item::Meter, 0, L"Meter", L"The last moves frame by frame, and who recovers first."},
                {Item::AttackData, 0, L"Attack data", L"Replays: damage, startup and advantage below the health bars. They show with the meter."}}},
            {Item::Checks, 0, L"Last move", L"", {
                {Item::Part, meter::kPartNumbers, L"Numbers", L"Startup, active, recovery and total of the last move."},
                {Item::Part, meter::kPartInvulText, L"Invincible", L"Which of its frames are invincible, a counter or a guard point."},
                {Item::Part, meter::kPartPunish, L"Punishable", L"A blocked move that leaves time to be hit. Frames only, not the distance."}}},
            {Item::Checks, 0, L"Exchange", L"", {
                {Item::Part, meter::kPartAdvantage, L"Advantage", L"Who recovers first, and by how many frames."},
                {Item::Part, meter::kPartGap, L"Gap", L"The free frames between the last two hits or blocks."}}},
            {Item::Checks, 0, L"On the bars", L"", {
                {Item::Part, meter::kPartCounts, L"Counts", L"How many frames each color lasts, on its last frame."},
                {Item::Part, meter::kPartInvul, L"Invincible", L"A line beside invincible, counter and guard point frames."}}},
            {Item::Checks, 0, L"", L"", {
                {Item::Part, meter::kPartAirInvul, L"Anti-air", L"An orange line beside the frames that attacks from the air miss."},
                {Item::Part, meter::kPartThrowSafe, L"Throw safe", L"A pale line beside the frames that no throw can catch, and their numbers."}}}};
        static const std::vector<Entry> takeover = {
            {Item::Loop, 0, L"Loop", L"Loads the saved moment again by itself."},
            {Item::Every, 0, L"Load every", L"How long you play before it loads again."},
            {Item::Wait, 0, L"Wait before control", L"The countdown before you get control."},
            {Item::Ko, 0, L"K.O.", L"Off: nobody can be knocked out during a takeover."},
            {Item::Header, 1, L"Buttons in a takeover", L""},
            {Item::Bind, binds::kPause, L"Pause / play", L"Stops the takeover, and lets it go on."},
            {Item::Bind, binds::kForward, L"Next frame", L"While paused: one frame on. Held, it goes on."},
            {Item::Bind, binds::kBackOne, L"Previous frame", L"While paused: one frame back. Held, it goes on."}};
        return tab == kHitboxes ? boxes : tab == kMeter ? meter : takeover;
    }

    // The next row up (-1) or down (1), headers passed over, round the ends.
    inline int moveRow(int tab, int row, int dir)
    {
        const auto& e = entries(tab);
        const int n = static_cast<int>(e.size());
        do row = (row + dir + n) % n;
        while (e[row].item == Item::Header);
        return row;
    }

    inline void step(Settings& s, const Entry& e, int dir)
    {
        switch (e.item)
        {
        case Item::Header: case Item::Checks: case Item::Bind: break;
        case Item::Boxes: s.boxes = !s.boxes; break;
        case Item::Who:   s.who = (s.who + dir + 3) % 3; break;
        case Item::Group: s.groups ^= 1u << e.arg; break;
        case Item::Names: s.names = !s.names; break;
        case Item::Fill:  s.fill = nextStep(kFills, s.fill, dir); break;
        case Item::Line:  s.line = nextStep(kLines, s.line, dir); break;
        case Item::Meter: s.meter = !s.meter; break;
        case Item::AttackData: s.attackData = !s.attackData; break;
        case Item::Part:  s.parts ^= 1u << e.arg; break;
        case Item::Loop:  s.loop = !s.loop; break;
        case Item::Every: s.loopFrames = nextStep(kLoops, s.loopFrames, dir); break;
        case Item::Wait:  s.waitMs = nextStep(kWaits, s.waitMs, dir); break;
        case Item::Ko:    s.ko = !s.ko; break;
        }
    }

    // One tab's settings back to the defaults. What is shown at all (boxes, meter) stays as it is.
    inline void resetTab(Settings& s, int tab)
    {
        const Settings d;
        if (tab == kHitboxes) { s.who = d.who; s.groups = d.groups; s.names = d.names; s.fill = d.fill; s.line = d.line; }
        else if (tab == kMeter) { s.attackData = d.attackData; s.parts = d.parts; }
        else if (tab == kTakeover) { s.loop = d.loop; s.loopFrames = d.loopFrames; s.waitMs = d.waitMs; s.ko = d.ko; s.buttons = d.buttons; }
    }

    // ---- what is drawn
    struct Tick
    {
        const wchar_t* label;
        bool on;
        bool operator==(const Tick& o) const { return label == o.label && on == o.on; }
    };
    struct Row
    {
        bool header = false;
        std::wstring label, hint, value; // hint: the key that does the same in the fight
        bool off = false;                // the value reads as off: muted
        int permille = -1;               // a bar under the value (0 to 1000), -1 = none
        bool swatch = false;
        meter::Rgb colour{};
        std::vector<Tick> ticks;
        std::vector<std::wstring> cells; // controller and keyboard: the buttons, or on a header the columns' names
        bool operator==(const Row& o) const
        {
            return header == o.header && label == o.label && value == o.value && off == o.off && permille == o.permille && ticks == o.ticks &&
                   cells == o.cells;
        }
    };
    struct Key { const wchar_t* name; meter::Rgb colour; };
    struct View
    {
        int tab = 0, tabs = 0, cursor = 0, column = 0;
        bool keyboard = true; // the hints name the keyboard's keys
        bool waiting = false; // for the button of the cell the cursor is on
        std::vector<Row> rows;
        std::vector<Key> keys;
        std::wstring help;
        bool operator==(const View& o) const
        {
            return tab == o.tab && tabs == o.tabs && cursor == o.cursor && column == o.column && keyboard == o.keyboard && waiting == o.waiting && rows == o.rows && help == o.help;
        }
    };

    inline std::wstring seconds(double s)
    {
        wchar_t t[24];
        swprintf(t, 24, L"%g s", s);
        return t;
    }

    // buttons: the ones that work now.
    inline View view(const Settings& s, int tab, int cursor, bool replay, bool keyboard, const std::wstring& note, int column = 0,
                     const binds::Now& buttons = {}, bool waiting = false, wchar_t (*character)(int vk) = nullptr)
    {
        View v;
        v.waiting = waiting;
        v.column = columnOf(entries(tab)[cursor], column);
        v.tab = tab;
        v.tabs = tabCount(replay);
        v.cursor = cursor;
        v.keyboard = keyboard;
        for (const Entry& e : entries(tab))
        {
            Row r;
            r.label = e.label;
            const auto onOff = [&r](bool on) { r.value = on ? L"ON" : L"OFF"; r.off = !on; };
            switch (e.item)
            {
            case Item::Header:
                r.header = true;
                if (e.arg) r.cells = {L"Controller", L"Keyboard"};
                break;
            case Item::Bind:
                r.cells = {binds::padName(buttons.pad[e.arg]), binds::keyName(buttons.key[e.arg], character)};
                if (waiting && &e == &entries(tab)[cursor]) r.cells[static_cast<size_t>(v.column)] = L"...";
                break;
            case Item::Boxes:  onOff(s.boxes); r.hint = L"F4"; break;
            case Item::Who:    r.value = s.who == 1 ? L"P1 only" : s.who == 2 ? L"P2 only" : L"Both"; break;
            case Item::Group:  onOff((s.groups >> e.arg & 1) != 0); r.swatch = true; r.colour = colourOf(kGroupKind[e.arg]); break;
            case Item::Names:  onOff(s.names); break;
            case Item::Fill:
                r.value = s.fill ? std::to_wstring(s.fill) + L"%" : std::wstring(L"OFF");
                r.off = !s.fill;
                r.permille = s.fill * 10;
                break;
            case Item::Line:   r.value = std::to_wstring(s.line) + L" px"; r.permille = s.line * 1000 / 3; break;
            case Item::Checks:
                for (const Entry& b : e.boxes)
                {
                    r.ticks.push_back({b.label, b.item == Item::Meter ? s.meter : b.item == Item::AttackData ? s.attackData : (s.parts >> b.arg & 1) != 0});
                    if (b.item == Item::Meter) r.hint = L"F10";
                }
                break;
            case Item::Meter: case Item::AttackData: case Item::Part: break; // only in a Checks row
            case Item::Loop:   onOff(s.loop); r.hint = L"F11"; break;
            case Item::Every:  r.value = seconds(s.loopFrames / 60.0); break;
            case Item::Wait:   r.value = s.waitMs ? seconds(s.waitMs / 1000.0) : std::wstring(L"OFF"); r.off = !s.waitMs; break;
            case Item::Ko:     onOff(s.ko); break;
            }
            v.rows.push_back(r);
        }
        v.help = note.empty() ? at(entries(tab)[cursor], column).help : note;
        if (tab == kHitboxes)
        {
            static constexpr const wchar_t* names[kGroups] = {L"Attack", L"Throw", L"Projectile", L"Hurt", L"Throw hurt", L"Armor / counter", L"Guard", L"Push"};
            for (int g = 0; g < kGroups; ++g) v.keys.push_back({names[g], colourOf(kGroupKind[g])});
        }
        else if (tab == kMeter)
        {
            using meter::Kind;
            for (const auto& k : {std::pair<const wchar_t*, Kind>{L"Startup", Kind::Startup}, {L"Active", Kind::Active}, {L"Recovery", Kind::Recovery},
                                  {L"Blockstun", Kind::Block}, {L"Hitstun", Kind::Hit}, {L"Knocked down", Kind::Down}, {L"Getting up", Kind::Rise},
                                  {L"Jump / dash", Kind::Move}, {L"Gap", Kind::Gap}})
                v.keys.push_back({k.first, meter::colour(k.second)});
            using meter::Mark;
            for (const auto& k : {std::pair<const wchar_t*, Mark>{L"Line: invulnerable", Mark::Invul}, {L"Line: to air attacks", Mark::AirInvul},
                                  {L"Line: to projectiles", Mark::ShotInvul}, {L"Line: counter", Mark::Counter}, {L"Line: guard point", Mark::GuardPoint},
                                  {L"Line: stops projectiles", Mark::Shots}})
                v.keys.push_back({k.first, meter::colour(k.second)});
            v.keys.push_back({L"Line: safe from throws", meter::kThrowSafe});
        }
        return v;
    }

    // The layout's unit and the preview in a w x h picture. The pane has the picture's own shape.
    inline int unit(int w, int h) { return (std::max)(10, (std::min)(w / 64, h / 36)); }
    struct Pane { int l, t, r, b; };
    inline Pane previewPane(int w, int h)
    {
        const int u = unit(w, h), left = (w - (std::min)(w, u * 64)) / 2 + u * 81 / 2, top = u * 6, most = u * 23 / 2;
        int pw = u * 41 / 2, ph = pw * h / w;
        if (ph > most) { ph = most; pw = ph * w / h; }
        return {left, top, left + pw, top + ph};
    }
    // The part of the picture the pane shows: all of it, or closer on the meter.
    struct Crop { double x0, y0, x1, y1; };
    inline Crop previewCrop(int tab) { return tab == kMeter ? Crop{0.14, 0.26, 0.86, 0.98} : Crop{0, 0, 1, 1}; }
}
