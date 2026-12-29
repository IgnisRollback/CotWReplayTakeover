#pragma once
// The buttons that pause a takeover and move it one frame on or back: the player's choice (F2, Takeover), or the first ones
// that the game's Button Config leaves free.
// Pure: no Windows, no game memory (tests/menu_tests.cpp).
#include <cstdint>
#include <cstdlib>
#include <string>

namespace binds
{
    enum Action { kPause, kForward, kBackOne, kActions };
    constexpr int kAuto = 0, kNone = -1;

    // Controller: the game's own numbers for its buttons (E_SNK_KEY_OPERATION).
    constexpr int kFirstPad = 8, kL3 = 8, kR3 = 9, kShare = 10, kStart = 13, kStickUp = 30, kStickRight = 32, kStickLeft = 33, kLastPad = 33;
    constexpr uint64_t bit(int code) { return code >= 0 && code < 64 ? uint64_t{1} << code : 0; }
    // Never free: two numbers without a button, Start (leaves the takeover), the D-pad and the left stick (they move the fighter).
    constexpr uint64_t kFixed = bit(11) | bit(12) | bit(kStart) | uint64_t{0xFF} << 22;

    // Keyboard: virtual key codes, with kShift when Shift has to be held.
    constexpr int kShift = 0x100, kF1 = 0x70, kF2 = 0x71, kF3 = 0x72;

    struct Binds
    {
        int pad[kActions] = {kAuto, kAuto, kAuto};
        int key[kActions] = {kF3, kF1, kF1 | kShift};
        bool operator==(const Binds& o) const
        {
            for (int i = 0; i < kActions; ++i)
                if (pad[i] != o.pad[i] || key[i] != o.key[i]) return false;
            return true;
        }
    };

    // What works right now: a choice that the Button Config or a shortcut took since gives way to a free button.
    struct Now
    {
        int pad[kActions] = {kNone, kNone, kNone}, key[kActions] = {kNone, kNone, kNone};
        bool operator==(const Now& o) const
        {
            for (int i = 0; i < kActions; ++i)
                if (pad[i] != o.pad[i] || key[i] != o.key[i]) return false;
            return true;
        }
    };
    template <class KeyTaken> Now resolve(const Binds& b, uint64_t padTaken, KeyTaken keyTaken)
    {
        constexpr int kTry[kActions][6] = {{kR3, kL3, kShare, kStickUp + 1, kStickUp, kNone},
                                             {kStickRight, kR3, kL3, kShare, kStickUp, kStickUp + 1},
                                             {kStickLeft, kR3, kL3, kShare, kStickUp + 1, kStickUp}};
        Now n;
        uint64_t used = padTaken | kFixed;
        const auto take = [&](int action, int code)
        {
            if (n.pad[action] != kNone || code < kFirstPad || code > kLastPad || (used & bit(code))) return;
            n.pad[action] = code;
            used |= bit(code);
        };
        for (int i = 0; i < kActions; ++i) take(i, b.pad[i]);
        for (int i = 0; i < kActions; ++i)
            for (int code : kTry[i]) take(i, code);
        const auto free = [&](int code)
        {
            if (code <= 0 || keyTaken(code & 0xFF)) return false;
            for (int k : n.key) if (k == code) return false;
            return true;
        };
        const Binds d;
        for (int i = 0; i < kActions; ++i)
            if (free(b.key[i])) n.key[i] = b.key[i];
        for (int i = 0; i < kActions; ++i)
            if (n.key[i] == kNone && free(d.key[i])) n.key[i] = d.key[i];
        return n;
    }

    // Keys that always do something else: the mod's own, Esc, and Shift, Ctrl, Alt and Windows by themselves.
    constexpr bool keyReserved(int vk)
    {
        return vk < 8 || vk > 254 || vk == 0x1B || vk == kF2 || (vk >= 0x73 && vk <= 0x7A) || (vk >= 0x10 && vk <= 0x12) ||
               (vk >= 0xA0 && vk <= 0xA5) || vk == 0x5B || vk == 0x5C;
    }

    // ---- names. The arrows are drawn by the painter: the font has none.
    inline std::wstring padName(int code)
    {
        static const wchar_t* const n[] = {L"L3", L"R3", L"View", L"?", L"?", L"Start", L"A", L"B", L"X", L"Y", L"L1", L"R1", L"L2", L"R2",
                                           L"\x2191", L"\x2193", L"\x2192", L"\x2190", L"L \x2191", L"L \x2193", L"L \x2192", L"L \x2190",
                                           L"R \x2191", L"R \x2193", L"R \x2192", L"R \x2190"};
        return code >= kFirstPad && code <= kLastPad ? n[code - kFirstPad] : L"None";
    }
    inline std::wstring keyName(int code, wchar_t (*character)(int vk) = nullptr)
    {
        if (code <= 0) return L"None";
        const int vk = code & 0xFF;
        std::wstring t = code & kShift ? L"Shift " : L"";
        if (vk >= 0x70 && vk <= 0x87) return t + L"F" + std::to_wstring(vk - 0x6F);
        if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) return t + static_cast<wchar_t>(vk);
        if (vk >= 0x60 && vk <= 0x69) return t + L"Num " + static_cast<wchar_t>(L'0' + vk - 0x60);
        static const struct { int vk; const wchar_t* name; } n[] = {
            {0x08, L"Backspace"}, {0x09, L"Tab"}, {0x0D, L"Enter"}, {0x13, L"Pause"}, {0x14, L"Caps Lock"}, {0x20, L"Space"},
            {0x21, L"Page Up"}, {0x22, L"Page Down"}, {0x23, L"End"}, {0x24, L"Home"}, {0x25, L"\x2190"}, {0x26, L"\x2191"},
            {0x27, L"\x2192"}, {0x28, L"\x2193"}, {0x2D, L"Insert"}, {0x2E, L"Delete"}, {0x6A, L"Num *"}, {0x6B, L"Num +"},
            {0x6D, L"Num -"}, {0x6E, L"Num ."}, {0x6F, L"Num /"}};
        for (const auto& e : n) if (e.vk == vk) return t + e.name;
        if (const wchar_t c = character ? character(vk) : 0; c > L' ') return t + c; // depends on the keyboard's language
        return t + L"Key " + std::to_wstring(vk);
    }

    // ---- in the ini: "auto" or "r3"; "F3", "Shift+F1", "K", or "#186" for any other key
    constexpr const char* kPadIni[kLastPad - kFirstPad + 1] = {
        "l3", "r3", "view", "", "", "start", "a", "b", "x", "y", "l1", "r1", "l2", "r2", "up", "down", "right", "left",
        "ls-up", "ls-down", "ls-right", "ls-left", "rs-up", "rs-down", "rs-right", "rs-left"};
    inline std::string lower(const std::string& t)
    {
        std::string o;
        for (char c : t) if (c != ' ') o += static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
        return o;
    }
    inline std::string padText(int code) { return code >= kFirstPad && code <= kLastPad ? kPadIni[code - kFirstPad] : "auto"; }
    inline int parsePad(const std::string& text) // anything else, or a button that is never free: auto
    {
        const std::string t = lower(text);
        for (int c = kFirstPad; c <= kLastPad; ++c)
            if (!t.empty() && t == kPadIni[c - kFirstPad]) return kFixed & bit(c) ? kAuto : c;
        return kAuto;
    }
    inline std::string keyText(int code)
    {
        const int vk = code & 0xFF;
        const std::string t = code & kShift ? "Shift+" : "";
        if (vk >= 0x70 && vk <= 0x87) return t + "F" + std::to_string(vk - 0x6F);
        if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) return t + static_cast<char>(vk);
        return t + "#" + std::to_string(vk);
    }
    inline int parseKey(const std::string& text, int otherwise)
    {
        std::string t = lower(text);
        int shift = 0, vk = 0;
        if (t.rfind("shift+", 0) == 0) { shift = kShift; t.erase(0, 6); }
        const auto number = [&](size_t from) { return t.find_first_not_of("0123456789", from) == std::string::npos ? std::atoi(t.c_str() + from) : 0; };
        if (t.size() > 1 && t[0] == 'f') { const int n = number(1); vk = n >= 1 && n <= 24 ? 0x6F + n : 0; }
        else if (t.size() > 1 && t[0] == '#') vk = number(1);
        else if (t.size() == 1 && t[0] >= 'a' && t[0] <= 'z') vk = t[0] - 32;
        else if (t.size() == 1 && t[0] >= '0' && t[0] <= '9') vk = t[0];
        return keyReserved(vk) ? otherwise : vk | shift;
    }
}
