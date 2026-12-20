// CotW Replay Takeover - standalone MinHook DLL for Fatal Fury: City of the Wolves
// (CotW-Win64-Shipping.exe). Modeled on WistfulHopes/UE4SSMods "Replay Takeover" (GGST).
//
//   F5  leave takeover (replay drives both players again, input goes back to the game)
//   F6  save state into the spare replay-seek snapshot slot + arm takeover (press again to re-save)
//   F7  take control of P1 (press again to hand P1 back to the replay)
//   F8  take control of P2 (press again to hand P2 back to the replay)
//   F9  reload the saved state through the replay seek (same mechanism as L1/R1)
//   After F7/F8 and every F9 load the battle freezes for a short countdown ([Countdown] Seconds), then you have control.
//
// Everything runs only while a replay is feeding inputs: the hook below is only called by the
// game when a player's input source byte == 4 (replay), so outside Replay mode nothing happens.
//
// Reverse-engineered with Cheat Engine (build of 2026-12-03), offsets re-checked statically on the build of 2026-12-17:
//   arena global      [exe+B7F0600]            singleton, 0x11B7958 bytes
//   BattlePlayer*     [arena+0x18+idx*8]       0x18E8 bytes each
//   GetReplayKey      exe+545B610              uint16(void* rp = arena+0x8AE58, int idx)
//       rp+0x40+idx*0x18 : vector<uint16> {begin,end,cap}   rp+0x78 : round frame index
//   input source      byte arena+0x89878+idx*0xA  (4 = replay; +3 instead when byte +6 is set)
//   key bits          1=Left 2=Right 4=Up 8=Down (absolute), LP 0x10 LK 0x20 HP 0x40 HK 0x80 HEAT 0x200
//   button layout     read live from SystemData.ButtonConfigSettingSaveData (the game's Button Config)

#include <Windows.h>
#include <Psapi.h>
#include <Xinput.h>
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <MinHook.h>

#pragma comment(lib, "Xinput.lib")
#pragma comment(lib, "Psapi.lib")

// ------------------------------------------------------------------ logging
static wchar_t g_dir[MAX_PATH];

static void logf(const char* fmt, ...)
{
    wchar_t path[MAX_PATH];
    swprintf_s(path, L"%sCotWReplayTakeover.log", g_dir);
    FILE* f = nullptr;
    if (_wfopen_s(&f, path, L"a") != 0 || !f) return;
    SYSTEMTIME t; GetLocalTime(&t);
    fprintf(f, "[%02d:%02d:%02d.%03d] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list ap; va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap);
    fputc('\n', f);
    fclose(f);
}

// ------------------------------------------------------------------ sigscan
namespace sig
{
    static std::vector<uintptr_t> findAll(const char* ida, size_t maxHits = 64)
    {
        auto mod = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
        MODULEINFO mi{};
        GetModuleInformation(GetCurrentProcess(), reinterpret_cast<HMODULE>(mod), &mi, sizeof(mi));

        std::vector<int> pat;
        for (const char* p = ida; *p;)
        {
            if (*p == ' ') { ++p; continue; }
            if (*p == '?') { pat.push_back(-1); while (*p == '?') ++p; continue; }
            pat.push_back(static_cast<int>(strtoul(p, const_cast<char**>(&p), 16)));
        }
        std::vector<uintptr_t> hits;
        const size_t n = mi.SizeOfImage - pat.size();
        for (size_t i = 0; i < n && hits.size() < maxHits; ++i)
        {
            if (mod[i] != pat[0]) continue;
            size_t k = 1;
            for (; k < pat.size(); ++k)
                if (pat[k] != -1 && mod[i + k] != pat[k]) break;
            if (k == pat.size()) hits.push_back(reinterpret_cast<uintptr_t>(mod + i));
        }
        return hits;
    }
    static uintptr_t rip(uintptr_t insn, int dispOff, int len)
    {
        return insn + len + *reinterpret_cast<int32_t*>(insn + dispOff);
    }
}

// ------------------------------------------------------------------ game layout
namespace cotw
{
    // Game build of 2026-12-17. Both sizes are checked at startup: if an update changes them, the fields
    // below may have moved, so the mod stays off instead of writing at stale offsets.
    constexpr uint32_t kPlayerSize        = 0x18E8;    // 0x18D0 before 2026-12-17
    constexpr uint32_t kArenaSize         = 0x11B7958; // 0x11B6F08 before 2026-12-17
    constexpr uint32_t kOffPlayers        = 0x18;
    constexpr uint32_t kOffVital          = 0x788;   // BattlePlayer: health (Q16.16), <= 0 = knocked out (0x784 before)
    constexpr uint32_t kOffFlags          = 0x17E0;  // BattlePlayer: status flags (0x17C8 before)
    constexpr uint32_t kFlagCannotDie     = 0x2000;  // a lethal hit leaves 1 HP (the game's own switch)
    constexpr uint32_t kOffReplayPlayer   = 0x8AE58;
    constexpr uint32_t kOffReplayVecs     = kOffReplayPlayer + 0x40; // 2 x {begin,end,cap}
    constexpr uint32_t kOffReplayFrame    = kOffReplayPlayer + 0x78;
    // Input source record per player (stride 0xA) inside the object at arena+0x89870: byte +0 = source
    // (4 = replay keys); if byte +6 is set the game reads the source from byte +3 instead (dispatcher exe+551DD00).
    constexpr uint32_t kOffInputSource    = 0x89878;
    constexpr uint32_t kInputSourceStride = 0xA;
    inline uint8_t inputSource(const uint8_t* a, int i)
    {
        const uint8_t* r = a + kOffInputSource + i * kInputSourceStride;
        return r[6] ? r[3] : r[0];
    }

    uintptr_t* g_arenaPtr = nullptr;

    inline uint8_t* arena() { return g_arenaPtr ? reinterpret_cast<uint8_t*>(*g_arenaPtr) : nullptr; }
    inline uint8_t* player(uint8_t* a, int i) { return *reinterpret_cast<uint8_t**>(a + kOffPlayers + i * 8); }
    inline void* replayVecBegin(uint8_t* a, int i)
    {
        return *reinterpret_cast<void**>(a + kOffReplayVecs + i * 0x18);
    }
}

// ------------------------------------------------------------------ live input
// Battle key bits (measured in training with the game's own input path):
//   1=Left 2=Right 4=Up 8=Down (absolute), LP=0x10 LK=0x20 HP=0x40 HK=0x80, HEAT=0x200.
// The player's button layout is read from the game itself (see namespace layout below), so the
// takeover uses exactly the buttons configured in the game's Button Config menu.
static int g_padIndex = -1; // -1 = first connected pad
// The game's two layouts belong to controller 1 / controller 2 (local versus), not to the screen side:
// your own layout follows you to either side. So by default the 1P layout drives whichever character you take.
static int g_layoutSlot = 0; // [Input] Layout: 1 = 1P layout (default), 2 = 2P layout, 0 = per side (-1 here)

// Real XInput reader. Once XInputGetState is hooked (to hide the pad from the game during takeover)
// this points at the MinHook trampoline, so the mod still sees the real pad.
using XInputGetState_t = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
static XInputGetState_t o_XInputGetState = nullptr;
static XInputGetState_t o_XInputGetStateEx = nullptr; // ordinal 100 (includes Guide button)

static DWORD realXInputGetState(DWORD i, XINPUT_STATE* st)
{
    return o_XInputGetState ? o_XInputGetState(i, st) : XInputGetState(i, st);
}

// ------------------------------------------------------------------ UE reflection helpers
// UE 5.6 layouts (verified in CE): UObject +0x10 Class, +0x18 Name (FName index);
// UStruct +0x50 ChildProperties; FField +0x18 Next, +0x20 Name; FProperty +0x44 Offset;
// FStructProperty/FMapProperty +0x70 Struct / KeyProp, FMapProperty +0x78 ValueProp.
namespace ue
{
    uint8_t* g_namePool = nullptr;  // FNamePool, block table at +0x10
    uint8_t* g_objArray = nullptr;  // FChunkedFixedUObjectArray: Objects** +0, NumElements +0x14

    template <class T> inline T rd(const uint8_t* p, size_t off) { return *reinterpret_cast<const T*>(p + off); }

    static bool nameIs(uint32_t idx, const char* s)
    {
        const uint32_t blk = idx >> 16;
        if (blk >= 8192) return false;
        auto blocks = reinterpret_cast<uint8_t**>(g_namePool + 0x10);
        const uint8_t* e = blocks[blk];
        if (!e) return false;
        e += (idx & 0xFFFF) * 2;
        const uint16_t h = *reinterpret_cast<const uint16_t*>(e);
        const size_t len = h >> 6;
        return !(h & 1) && len == strlen(s) && memcmp(e + 2, s, len) == 0;
    }

    static uint8_t* findProp(uint8_t* ustruct, const char* name)
    {
        for (auto f = rd<uint8_t*>(ustruct, 0x50); f; f = rd<uint8_t*>(f, 0x18))
            if (nameIs(rd<uint32_t>(f, 0x20), name)) return f;
        return nullptr;
    }

    // Calls fn(element) for every allocated element of a TSet/TMap (TSparseArray + TBitArray).
    template <class Fn> static void forEachSetElement(uint8_t* set, size_t stride, Fn fn)
    {
        auto data = rd<uint8_t*>(set, 0);
        const int num = rd<int>(set, 8);
        auto bits = rd<uint32_t*>(set, 0x20);
        if (!bits) bits = reinterpret_cast<uint32_t*>(set + 0x10);
        for (int i = 0; i < num; ++i)
            if ((bits[i >> 5] >> (i & 31)) & 1) fn(data + i * stride);
    }
}

// ------------------------------------------------------------------ game button layout
// SystemData (USaveGame) -> ButtonConfigSettingSaveData -> m_KeyConfigUserData (CitrusKeyConfigUserData)
//   m_ControlerUserDataMap / m_KeyboardUserDataMap : TMap<int side, CitrusFightKeyMap>
//   CitrusFightKeyMap::m_FightingKeyMap            : TMap<E_CITRUS_FIGHTING_CONFIG_OPERATION, E_SNK_KEY_OPERATION>
namespace layout
{
    // E_CITRUS_FIGHTING_CONFIG_OPERATION -> battle key bits. 0 = not a plain button combination
    // (Smart-style SPECIAL/COMBO etc. were not measured; they are skipped and logged).
    constexpr uint16_t LP = 0x10, LK = 0x20, HP = 0x40, HK = 0x80, HEAT = 0x200;
    static const uint16_t kOpBits[35] = {
        4, 8, 1, 2,                                        // DIR_U DIR_D DIR_L DIR_R
        LP, HP, LK, HK,                                    // LP HP LK HK
        LP | HP, LP | LK, LP | HK, HP | LK, HP | HK, LK | HK,
        LP | HP | LK, LP | HP | HK, LP | LK | HK, HP | LK | HK, LP | HP | LK | HK,
        0, 0, 0, 0,                                        // SPECIAL COMBO EP EK
        HEAT,                                              // HEAT (Rev Guard in the menu)
        0, 0, 0, 0, 0, 0, 0,                               // SPG THROW AVOID COMBO_HEAT SP_EP SP_COMBO SP_EP_HEAT
        HEAT | HP, HEAT | HK,                              // HEAT_HP (Dodge Attack), HEAT_HK (Feint)
        0, 0};                                             // HEAT_SP MAX

    struct Bind { uint8_t key; uint16_t bits; uint8_t op = 0xFF; }; // key = E_SNK_KEY_OPERATION, op = E_CITRUS_FIGHTING_CONFIG_OPERATION
    struct Side { std::vector<Bind> pad, kb; bool padDirs = false, kbDirs = false; };
    // Training shortcuts (E_CITRUS_SHORTCUT_OPERATION) reused in replays; value = E_SNK_KEY_OPERATION, 0 = unbound.
    // E_CITRUS_SHORTCUT_OPERATION. The training Record / Play shortcuts (game defaults L3 / R3) act as save / load in
    // replays; Save Frame / Load Frame (unbound by default) do too if bound.
    enum : uint8_t { kShortcutRec = 0, kShortcutPlay = 1, kShortcutRepeat = 2, kShortcutSave = 4, kShortcutLoad = 5 };
    // The game only stores shortcuts the player changed; unchanged ones use its defaults (L3 save, R3 load).
    constexpr uint8_t kKeyL3 = 8, kKeyR3 = 9;
    struct Layout
    {
        Side side[2];
        uint8_t saveKey = kKeyL3, loadKey = kKeyR3, repeatKey = 0; // Record / Play / Repeat
        uint8_t saveKey2 = 0, loadKey2 = 0;                        // Save Frame / Load Frame
        bool fromGame = false;
    };

    static std::shared_ptr<const Layout> g_cur;            // read by the simulation thread
    static std::shared_ptr<const Layout> current() { return std::atomic_load(&g_cur); }

    static Layout fallback()
    {
        // Used only if the game's layout cannot be read: classic Xbox X/Y/A/B = LP/HP/LK/HK, WASD + U/I/J/K.
        Layout l;
        for (auto& s : l.side)
        {
            s.pad = {{16, LP}, {17, HP}, {14, LK}, {15, HK}, {21, HEAT}};
            s.kb = {{85, 4}, {81, 8}, {63, 1}, {66, 2}, {83, LP}, {71, HP}, {72, LK}, {73, HK}, {74, HEAT}};
            s.kbDirs = true;
        }
        return l;
    }

    static const char* const kOpNames[35] = {
        "UP", "DOWN", "LEFT", "RIGHT", "LP", "HP", "LK", "HK", "LP+HP", "LP+LK", "LP+HK", "HP+LK", "HP+HK", "LK+HK",
        "LP+HP+LK", "LP+HP+HK", "LP+LK+HK", "HP+LK+HK", "LP+HP+LK+HK", "SPECIAL", "COMBO", "EP", "EK", "HEAT", "SPG",
        "THROW", "AVOID", "COMBO_HEAT", "SP_EP", "SP_COMBO", "SP_EP_HEAT", "HEAT_HP", "HEAT_HK", "HEAT_SP", "MAX"};

    // E_SNK_KEY_OPERATION name for the log (pad keys spelled the Xbox way; keyboard keys as their code).
    static std::string keyName(uint8_t k)
    {
        static const char* const pad[] = {"L3", "R3", "Back/Share", "?11", "?12", "Start/Options", "A/Cross",
            "B/Circle", "X/Square", "Y/Triangle", "LB/L1", "RB/R1", "LT/L2", "RT/R2", "DpadUp", "DpadDown",
            "DpadRight", "DpadLeft", "LStickUp", "LStickDown", "LStickRight", "LStickLeft", "RStickUp", "RStickDown",
            "RStickRight", "RStickLeft"};
        if (k >= 8 && k <= 33) return pad[k - 8];
        char b[16];
        sprintf_s(b, "key%u", k);
        return b;
    }

    static std::string describe(const std::vector<Bind>& v)
    {
        std::string out;
        for (const auto& b : v)
        {
            if (!out.empty()) out += ", ";
            out += b.op < 35 ? kOpNames[b.op] : "?";
            out += "=" + keyName(b.key);
        }
        return out.empty() ? "(none)" : out;
    }

    static void readSide(uint8_t* mapSet, size_t fightOff, bool kb, Layout& out, int& unknown)
    {
        ue::forEachSetElement(mapSet, 0x60, [&](uint8_t* el) {
            const int sideIdx = ue::rd<int>(el, 0);
            if (sideIdx < 0 || sideIdx > 1)
            {
                logf("button layout: ignored %s entry with side key %d", kb ? "keyboard" : "pad", sideIdx);
                return;
            }
            Side& s = out.side[sideIdx];
            auto& v = kb ? s.kb : s.pad;
            v.clear();
            ue::forEachSetElement(el + 8 + fightOff, 12, [&](uint8_t* kv) {
                const uint8_t op = kv[0], key = kv[1];
                if (!key || op >= 35) return;
                if (!kOpBits[op]) { ++unknown; logf("button layout: side %d %s %s=%s not supported (Smart-style)", sideIdx, kb ? "keyboard" : "pad", kOpNames[op], keyName(key).c_str()); return; }
                v.push_back({key, kOpBits[op], op});
                if (op < 4) (kb ? s.kbDirs : s.padDirs) = true;
            });
        });
    }

    // Find the live SystemData object and parse both sides. Returns false if anything is missing.
    static bool readFromGame(Layout& out, int& unknown)
    {
        if (!ue::g_namePool || !ue::g_objArray) return false;
        auto chunks = ue::rd<uint8_t**>(ue::g_objArray, 0);
        const int num = ue::rd<int>(ue::g_objArray, 0x14);
        static int hint = -1; // index where SystemData was found last time: checked first (re-read every ~2 s)
        for (int n = -1; n < num; ++n)
        {
            const int i = n < 0 ? hint : n;
            if (i < 0 || i >= num || (n >= 0 && i == hint)) continue;
            uint8_t* chunk = chunks[i >> 16];
            if (!chunk) continue;
            auto obj = *reinterpret_cast<uint8_t**>(chunk + (i & 0xFFFF) * 0x18);
            if (!obj) continue;
            auto cls = ue::rd<uint8_t*>(obj, 0x10);
            if (!cls || !ue::nameIs(ue::rd<uint32_t>(cls, 0x18), "SystemData") ||
                !ue::nameIs(ue::rd<uint32_t>(obj, 0x18), "SystemData"))
                continue; // skips Default__SystemData too

            auto pSave = ue::findProp(cls, "ButtonConfigSettingSaveData");
            if (!pSave) continue;
            auto sSave = ue::rd<uint8_t*>(pSave, 0x70);
            auto pKey = ue::findProp(sSave, "m_KeyConfigUserData");
            if (!pKey) continue;
            auto sKey = ue::rd<uint8_t*>(pKey, 0x70);
            auto pCtl = ue::findProp(sKey, "m_ControlerUserDataMap");
            auto pKb = ue::findProp(sKey, "m_KeyboardUserDataMap");
            if (!pCtl || !pKb) continue;
            auto sFight = ue::rd<uint8_t*>(ue::rd<uint8_t*>(pCtl, 0x78), 0x70); // value prop -> CitrusFightKeyMap
            auto pFight = ue::findProp(sFight, "m_FightingKeyMap");
            if (!pFight) continue;

            uint8_t* key = obj + ue::rd<int>(pSave, 0x44) + ue::rd<int>(pKey, 0x44);
            uint8_t* ctl = key + ue::rd<int>(pCtl, 0x44);
            if (ue::rd<int>(ctl, 8) <= 0) continue; // an empty/temporary SystemData; keep looking

            Layout l;
            unknown = 0;
            readSide(ctl, ue::rd<int>(pFight, 0x44), false, l, unknown);
            readSide(key + ue::rd<int>(pKb, 0x44), ue::rd<int>(pFight, 0x44), true, l, unknown);

            // m_ShortcutUserDataMap.m_ShortcutKeyMap : TMap<E_CITRUS_SHORTCUT_OPERATION, E_SNK_KEY_OPERATION>
            // Only changed shortcuts are stored; a missing Record / Play keeps the game default (L3 / R3),
            // an entry with key 0 means the player unbound it.
            if (auto pSc = ue::findProp(sKey, "m_ShortcutUserDataMap"))
                if (auto pScMap = ue::findProp(ue::rd<uint8_t*>(pSc, 0x70), "m_ShortcutKeyMap"))
                    ue::forEachSetElement(key + ue::rd<int>(pSc, 0x44) + ue::rd<int>(pScMap, 0x44), 12, [&](uint8_t* kv) {
                        switch (kv[0])
                        {
                        case kShortcutRec:    l.saveKey = kv[1]; break;
                        case kShortcutPlay:   l.loadKey = kv[1]; break;
                        case kShortcutRepeat: l.repeatKey = kv[1]; break;
                        case kShortcutSave:   l.saveKey2 = kv[1]; break;
                        case kShortcutLoad:   l.loadKey2 = kv[1]; break;
                        }
                    });
            l.fromGame = true;
            out = std::move(l);
            hint = i;
            return true;
        }
        return false;
    }

    static bool readFromGameSafe(Layout& out, int& unknown)
    {
        __try { return readFromGame(out, unknown); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }

    // quiet: background re-read (every ~2 s): failures are ignored and the layout is only logged when it changed,
    // so a shortcut rebound in Button Config works without saving with the old button first.
    static void refresh(bool quiet = false)
    {
        auto l = std::make_shared<Layout>();
        int unknown = 0;
        if (readFromGameSafe(*l, unknown))
        {
            static std::string lastSig;
            std::string sig = describe(l->side[0].pad) + "|" + describe(l->side[1].pad) + "|" +
                              std::to_string(l->side[0].kb.size()) + "|" + std::to_string(l->side[1].kb.size()) + "|" +
                              std::to_string(l->saveKey) + "," + std::to_string(l->loadKey) + "," + std::to_string(l->repeatKey) +
                              "," + std::to_string(l->saveKey2) + "," + std::to_string(l->loadKey2);
            const bool changed = sig != lastSig;
            lastSig = std::move(sig);
            if (quiet && !changed && current() && current()->fromGame) return; // nothing new
            if (changed) // the same layout isn't logged again on every save
            {
                logf("button layout read from the game: P1 pad %zu / keyboard %zu binds, P2 pad %zu / keyboard %zu%s",
                     l->side[0].pad.size(), l->side[0].kb.size(), l->side[1].pad.size(), l->side[1].kb.size(),
                     unknown ? " (some Smart-style functions are not supported and were skipped)" : "");
                for (int i = 0; i < 2; ++i)
                    logf("  P%d pad: %s%s", i + 1, describe(l->side[i].pad).c_str(), l->side[i].padDirs ? "" : " (+ D-pad/left stick for directions)");
                auto nm = [](uint8_t k) { return k ? keyName(k) : std::string("unbound"); };
                logf("training shortcuts used in replays: save = Record %s / Save Frame %s, load = Play %s / Load Frame %s, "
                     "loop on/off = Repeat %s",
                     nm(l->saveKey).c_str(), nm(l->saveKey2).c_str(), nm(l->loadKey).c_str(), nm(l->loadKey2).c_str(),
                     nm(l->repeatKey).c_str());
            }
        }
        else
        {
            if (quiet) return; // keep what we have
            *l = fallback();
            logf("could not read the game's button layout, using the default layout");
        }
        std::atomic_store(&g_cur, std::shared_ptr<const Layout>(l));
    }

    // E_SNK_KEY_OPERATION -> pressed?
    static bool padKey(uint8_t k, const XINPUT_GAMEPAD& p)
    {
        constexpr SHORT dz = 12000;
        switch (k)
        {
        case 8:  return p.wButtons & XINPUT_GAMEPAD_LEFT_THUMB;
        case 9:  return p.wButtons & XINPUT_GAMEPAD_RIGHT_THUMB;
        case 10: return p.wButtons & XINPUT_GAMEPAD_BACK;
        case 13: return p.wButtons & XINPUT_GAMEPAD_START;
        case 14: return p.wButtons & XINPUT_GAMEPAD_A;
        case 15: return p.wButtons & XINPUT_GAMEPAD_B;
        case 16: return p.wButtons & XINPUT_GAMEPAD_X;
        case 17: return p.wButtons & XINPUT_GAMEPAD_Y;
        case 18: return p.wButtons & XINPUT_GAMEPAD_LEFT_SHOULDER;
        case 19: return p.wButtons & XINPUT_GAMEPAD_RIGHT_SHOULDER;
        case 20: return p.bLeftTrigger > 64;
        case 21: return p.bRightTrigger > 64;
        case 22: return p.wButtons & XINPUT_GAMEPAD_DPAD_UP;
        case 23: return p.wButtons & XINPUT_GAMEPAD_DPAD_DOWN;
        case 24: return p.wButtons & XINPUT_GAMEPAD_DPAD_RIGHT;
        case 25: return p.wButtons & XINPUT_GAMEPAD_DPAD_LEFT;
        case 26: return p.sThumbLY > dz;
        case 27: return p.sThumbLY < -dz;
        case 28: return p.sThumbLX > dz;
        case 29: return p.sThumbLX < -dz;
        case 30: return p.sThumbRY > dz;
        case 31: return p.sThumbRY < -dz;
        case 32: return p.sThumbRX > dz;
        case 33: return p.sThumbRX < -dz;
        }
        return false;
    }

    // E_SNK_KEY_OPERATION -> virtual key (0 = unsupported)
    static int vkOf(uint8_t k)
    {
        if (k >= 53 && k <= 62) return '0' + (k - 53);
        if (k >= 63 && k <= 88) return 'A' + (k - 63);
        if (k >= 89 && k <= 98) return VK_NUMPAD0 + (k - 89);
        if (k >= 104 && k <= 115) return VK_F1 + (k - 104);
        static const struct { uint8_t k; int vk; } t[] = {
            {36, VK_BACK}, {37, VK_TAB}, {38, VK_RETURN}, {39, VK_PAUSE}, {40, VK_CAPITAL}, {41, VK_ESCAPE},
            {42, VK_SPACE}, {43, VK_PRIOR}, {44, VK_NEXT}, {45, VK_END}, {46, VK_HOME}, {47, VK_LEFT},
            {48, VK_UP}, {49, VK_RIGHT}, {50, VK_DOWN}, {51, VK_INSERT}, {52, VK_DELETE}, {99, VK_MULTIPLY},
            {100, VK_ADD}, {101, VK_SUBTRACT}, {102, VK_DECIMAL}, {103, VK_DIVIDE}, {116, VK_NUMLOCK},
            {117, VK_SCROLL}, {118, VK_LSHIFT}, {119, VK_RSHIFT}, {120, VK_LCONTROL}, {121, VK_RCONTROL},
            {122, VK_LMENU}, {123, VK_RMENU}, {126, VK_OEM_1}, {127, VK_OEM_PLUS}, {128, VK_OEM_COMMA},
            {129, VK_OEM_MINUS}, {130, VK_OEM_MINUS}, {131, VK_OEM_PERIOD}, {132, VK_OEM_2}, {133, VK_OEM_3},
            {134, VK_OEM_4}, {135, VK_OEM_5}, {136, VK_OEM_6}, {137, VK_OEM_7}, {158, VK_LBUTTON},
            {159, VK_RBUTTON}, {160, VK_MBUTTON}, {161, VK_XBUTTON1}, {162, VK_XBUTTON2}};
        for (auto& e : t) if (e.k == k) return e.vk;
        return 0;
    }

    // A shortcut key (pad button or keyboard key) is held. pad may be null.
    static bool keyHeld(uint8_t k, const XINPUT_GAMEPAD* pad)
    {
        if (!k) return false;
        if (pad && padKey(k, *pad)) return true;
        const int vk = vkOf(k);
        return vk && (GetAsyncKeyState(vk) & 0x8000);
    }
}

// Reads the configured pad (or the first connected one) without the isolation scrub.
static bool readPad(XINPUT_STATE& st)
{
    if (g_padIndex >= 0) return realXInputGetState(g_padIndex, &st) == ERROR_SUCCESS;
    for (DWORD i = 0; i < 4; ++i)
        if (realXInputGetState(i, &st) == ERROR_SUCCESS) return true;
    return false;
}

static uint16_t readLive(int side)
{
    auto l = layout::current();
    if (!l) return 0;
    const auto& s = l->side[g_layoutSlot >= 0 ? g_layoutSlot : (side & 1)];
    uint16_t k = 0;

    XINPUT_STATE st{};
    DWORD r = ERROR_DEVICE_NOT_CONNECTED;
    if (g_padIndex >= 0) r = realXInputGetState(g_padIndex, &st);
    else
        for (DWORD i = 0; i < 4 && r != ERROR_SUCCESS; ++i) r = realXInputGetState(i, &st);
    if (r == ERROR_SUCCESS)
    {
        const auto& p = st.Gamepad;
        if (!s.padDirs) // the pad layout has no direction entries: D-pad and left stick
        {
            constexpr SHORT dz = 12000;
            if ((p.wButtons & XINPUT_GAMEPAD_DPAD_LEFT)  || p.sThumbLX < -dz) k |= 0x1;
            if ((p.wButtons & XINPUT_GAMEPAD_DPAD_RIGHT) || p.sThumbLX >  dz) k |= 0x2;
            if ((p.wButtons & XINPUT_GAMEPAD_DPAD_UP)    || p.sThumbLY >  dz) k |= 0x4;
            if ((p.wButtons & XINPUT_GAMEPAD_DPAD_DOWN)  || p.sThumbLY < -dz) k |= 0x8;
        }
        for (const auto& b : s.pad)
            if (layout::padKey(b.key, p)) k |= b.bits;
    }

    for (const auto& b : s.kb)
        if (int vk = layout::vkOf(b.key); vk && (GetAsyncKeyState(vk) & 0x8000)) k |= b.bits;

    // Cancel opposing directions the way a real stick can't produce them.
    if ((k & 0x3) == 0x3) k &= ~0x3;
    if ((k & 0xC) == 0xC) k &= ~0xC;
    return k;
}

// ------------------------------------------------------------------ takeover state
// Save/load uses the replay's own seek snapshots (the ones L1/R1 restore). The arena holds 20 slots of
// 0x89530 bytes at arena+0x6FC660; the game fills slots 0..18 every 450 battle frames and never writes
// slot 19 (TakeSnapshot exe+550F5A0 returns once the slot cursor reaches 19). F6 stores into slot 19 with
// the game's own snapshot routine, F9 seeks to it with the game's own seek routine (exe+550D090).
// Both run on the game thread from the window procedure, the same place the game handles L1/R1:
// doing it mid-simulation or from another thread corrupts the worker list at arena+0x86F78.
namespace seek
{
    // Build of 2026-12-17 (before: cursor 0x11B6E20, frames 0x11B6E38, slots 0x6FC660, slot size 0x89530).
    constexpr uint32_t kSlotCursor  = 0x11B7870;  // int: current snapshot slot
    constexpr uint32_t kSlotFrames  = 0x11B7888;  // int[20]: battle frame of each slot
    constexpr uint32_t kSlots       = 0x6FCA70;   // 20 x 0x89580, byte +8 = slot valid
    constexpr uint32_t kSlotSize    = 0x89580;
    constexpr uint32_t kBattleFrame = 0x857C8;
    constexpr uint32_t kMode        = 0x8A2C0;    // 4 = replay
    constexpr uint32_t kSeeking     = 0x8A2C8;    // L1/R1 refuse while set
    constexpr uint32_t kSeekFlag    = 0x8A2C9;    // cleared by the L1/R1 handler before seeking
    constexpr uint32_t kSeeked      = 0x8A2D8;    // set by the L1/R1 handler before seeking
    constexpr uint32_t kRoundState  = 0x857A0;
    constexpr int      kOurSlot     = 19;

    using Prep_t     = void (*)(void* arena);               // exe+5417900, runs before every snapshot
    using SaveSlot_t = void (*)(void* slot, void* arena);   // exe+54534D0
    using Seek_t     = bool (*)(void* arena, uint8_t back); // exe+550D090, back=0 -> slot cursor+1
    using Check_t    = bool (*)(void* p);                   // exe+550BEF0(arena), exe+544B300(arena+0x857A0)

    Prep_t prep = nullptr;
    SaveSlot_t saveSlot = nullptr;
    Seek_t seekTo = nullptr;
    Check_t playersBusy = nullptr, roundBlocked = nullptr;

    inline bool ready() { return prep && saveSlot && seekTo && playersBusy && roundBlocked; }
    inline int& i32(uint8_t* a, uint32_t off) { return *reinterpret_cast<int*>(a + off); }
    inline uint8_t* slot(uint8_t* a, int i) { return a + kSlots + i * kSlotSize; }
    inline bool replayMode(uint8_t* a) { return i32(a, kMode) == 4; }
}

struct Saved
{
    uint8_t* arenaAddr = nullptr;
    uint8_t* playerAddr[2]{};
    void*    vecBegin[2]{};   // replay key buffers of the round that was saved
    int      battleFrame = 0;
    int      replayFrame = 0;
    std::atomic<bool> valid{false};
};

static struct
{
    std::atomic<int>  takeover{-1};     // -1 none, 0 = P1, 1 = P2
    std::atomic<bool> armed{false};     // F6 pressed in this replay
    std::atomic<ULONGLONG> lastHookTick{0};
    std::atomic<DWORD> simTid{0};       // thread that runs the battle simulation
    std::atomic<ULONGLONG> countdownUntil{0}; // pre-takeover countdown deadline (GetTickCount64), 0 = none
    std::atomic<ULONGLONG> goUntil{0};        // "GO!" stays on screen until this tick
    std::atomic<int>  settleFrame{-1};        // after F9: let the battle step until this frame so the screen shows the loaded state
    std::atomic<int>  controlFrame{-1};       // battle frame the player got control at (auto-repeat counts from it)
    std::atomic<bool> autoRepeat{false};
    std::atomic<ULONGLONG> toastUntil{0};     // auto-repeat ON/OFF message
    std::atomic<bool> picking{false};         // player-select menu open (after a save with nobody taken over)
    std::atomic<int>  pickSel{0};             // side chosen in the menu
    std::atomic<int>  pickRow{0};             // highlighted menu row: 0 = player, 1 = loop, 2 = K.O.
    std::atomic<bool> holdIsolation{false};   // after Start-exit: keep the pad hidden until all buttons are up
    std::atomic<ULONGLONG> roundOverAt{0};    // tick the round ended (K.O. / time up) during takeover, 0 = running
    std::atomic<int>  roundOverTries{0};      // automatic reloads requested since then
    Saved snap;
} g;

static bool g_pickMenu = true;          // [Takeover] PickMenu: open the player-select menu after a save
static std::atomic<bool> g_noKo{true};  // [Takeover] NoKO: nobody can be knocked out during a takeover (menu: K.O.)

static int  g_countdownMs = 2000;       // [Countdown] Seconds; 0 = no countdown
static int  g_overlayYPercent = 13;     // vertical position of the countdown, % of the game window height
static int  g_repeatFrames = 300;       // [AutoRepeat] Seconds of control before the automatic reload (game time)
constexpr UINT WM_TAKEOVER_STATE = WM_APP + 0x51; // wParam = VK_F6 / VK_F9: save/load requested from another thread
static bool g_freezeReady = false;      // battle driver hook installed

static bool countdownActive()
{
    const ULONGLONG u = g.countdownUntil;
    return u && GetTickCount64() < u;
}

// K.O. or time up: the game is about to run its round-end sequence and move to the next round.
static bool roundOver(uint8_t* a)
{
    for (int i = 0; i < 2; ++i)
    {
        const auto p = cotw::player(a, i);
        if (p && *reinterpret_cast<const int*>(p + cotw::kOffVital) <= 0) return true;
    }
    return seek::roundBlocked && seek::roundBlocked(a + seek::kRoundState);
}

// Freeze the battle for g_countdownMs, then hand control over (see namespace freeze).
static void startCountdown(const char* why)
{
    g.controlFrame = -1;
    if (g_countdownMs <= 0 || !g_freezeReady)
    {
        // no countdown: control starts right away
        if (auto a = cotw::arena()) g.controlFrame = *reinterpret_cast<int*>(a + 0x857C8);
        return;
    }
    g.goUntil = 0;
    g.countdownUntil = GetTickCount64() + g_countdownMs;
    logf("countdown %d ms (%s)", g_countdownMs, why);
}

static void cancelCountdown()
{
    g.countdownUntil = 0;
    g.goUntil = 0;
    g.settleFrame = -1;
    g.controlFrame = -1;
    g.roundOverAt = 0;
}

// True while a replay battle is loaded (works while paused, unlike lastHookTick).
static bool replayActive()
{
    auto a = cotw::arena();
    if (!a || !cotw::player(a, 0) || !cotw::player(a, 1) || !seek::replayMode(a)) return false;
    // Training mode also uses mode 4; only a replay feeds players from recorded keys (source 4).
    return cotw::inputSource(a, 0) == 4 || cotw::inputSource(a, 1) == 4;
}

static bool doSave(uint8_t* a)
{
    auto& s = g.snap;
    if (roundOver(a)) { logf("save refused: the round is already over"); return false; } // would reload forever
    s.valid = false;
    seek::prep(a);
    seek::saveSlot(seek::slot(a, seek::kOurSlot), a);
    s.battleFrame = seek::i32(a, seek::kBattleFrame);
    s.replayFrame = *reinterpret_cast<int*>(a + cotw::kOffReplayFrame);
    seek::i32(a, seek::kSlotFrames + seek::kOurSlot * 4) = s.battleFrame;
    s.arenaAddr = a;
    for (int i = 0; i < 2; ++i)
    {
        s.playerAddr[i] = cotw::player(a, i);
        s.vecBegin[i] = cotw::replayVecBegin(a, i);
    }
    s.valid = true;
    logf("saved: battle frame %d, replay frame %d (snapshot slot %d)", s.battleFrame, s.replayFrame, seek::kOurSlot);
    return true;
}

static bool doLoad(uint8_t* a)
{
    auto& s = g.snap;
    if (!s.valid) { logf("load ignored: nothing saved (press F6 first)"); return false; }
    if (a != s.arenaAddr || cotw::player(a, 0) != s.playerAddr[0] || cotw::player(a, 1) != s.playerAddr[1] ||
        cotw::replayVecBegin(a, 0) != s.vecBegin[0] || cotw::replayVecBegin(a, 1) != s.vecBegin[1])
    {
        logf("load refused: round or replay changed since the save");
        s.valid = false;
        return false;
    }
    if (!seek::slot(a, seek::kOurSlot)[8]) { logf("load refused: snapshot slot was cleared"); s.valid = false; return false; }
    // Same guards as the game's L1/R1 handler (exe+5DE46E0).
    if (a[seek::kSeeking] || a[seek::kSeekFlag] || seek::playersBusy(a) || seek::roundBlocked(a + seek::kRoundState))
    {
        logf("load refused: replay is busy (seeking %d/%d, players %d, round %d), try again", a[seek::kSeeking],
             a[seek::kSeekFlag], seek::playersBusy(a), seek::roundBlocked(a + seek::kRoundState));
        return false;
    }

    int& cursor = seek::i32(a, seek::kSlotCursor);
    const int oldCursor = cursor;
    a[seek::kSeekFlag] = 0;
    a[seek::kSeeked] = 1;
    cursor = seek::kOurSlot - 1;                 // "forward one slot" from 18 -> slot 19
    if (!seek::seekTo(a, 0))
    {
        cursor = oldCursor;
        logf("load failed: game seek refused slot %d", seek::kOurSlot);
        return false;
    }
    // Put the cursor where a normal seek to this frame would leave it, so L1/R1 and the game's own
    // periodic snapshots keep working, and restore the exact replay read position.
    int k = 0;
    for (int i = 0; i < seek::kOurSlot; ++i)
    {
        const int f = seek::i32(a, seek::kSlotFrames + i * 4);
        if (seek::slot(a, i)[8] && f > 0 && f <= s.battleFrame) k = i;
    }
    cursor = k;
    *reinterpret_cast<int*>(a + cotw::kOffReplayFrame) = s.replayFrame;
    g.roundOverAt = 0;
    if (g.takeover >= 0)
    {
        // The seek restores the simulation at once, but the characters on screen only catch up when the
        // battle steps, so run one step from the loaded state before freezing.
        g.settleFrame = s.battleFrame + 1;
        startCountdown("F9");
    }
    logf("loaded: battle frame %d, replay frame %d (cursor %d)", seek::i32(a, seek::kBattleFrame), s.replayFrame, k);
    return true;
}

// F6/F9, called from the game window procedure (game thread, between frames).
// quiet = automatic reload from auto-repeat (no beep; retried if the game refuses it).
static void onStateKey(WPARAM vk, bool quiet = false)
{
    auto a = cotw::arena();
    if (!replayActive()) return;               // Replay mode only
    if (!seek::ready()) { logf("F6/F9 unavailable: seek functions not found"); MessageBeep(MB_ICONHAND); return; }

    static bool loggedTid = false;
    if (!loggedTid)
    {
        loggedTid = true;
        logf("state keys on thread %lu, simulation thread %lu", GetCurrentThreadId(), static_cast<unsigned long>(g.simTid));
    }

    if (vk == VK_F9 && g.picking) return;      // choose a player first

    bool ok;
    if (vk == VK_F6)
    {
        ok = doSave(a);
        if (ok)
        {
            g.armed = true;
            if (g_pickMenu && g.takeover < 0 && !g.picking)
            {
                g.pickRow = 0;
                g.picking = true; // battle stays frozen on the saved frame until a player is chosen
                logf("player-select menu open");
            }
        }
    }
    else
    {
        ok = doLoad(a);
        if (!ok && quiet && g.autoRepeat && !g.roundOverAt && g.takeover >= 0 && g.snap.valid)
            g.controlFrame = seek::i32(a, seek::kBattleFrame) - g_repeatFrames + 30; // retry in ~0.5 s
    }
    if (!quiet || !ok) MessageBeep(ok ? MB_OK : MB_ICONHAND);
}

// ------------------------------------------------------------------ hook
using GetReplayKey_t = uint16_t (*)(void* rp, int idx);
static GetReplayKey_t o_GetReplayKey = nullptr;

// Called on the simulation thread for each replay-driven player every battle frame (idx 0 then 1).
static uint16_t hk_GetReplayKey(void* rp, int idx)
{
    g.lastHookTick = GetTickCount64();
    if (idx == 0) g.simTid = GetCurrentThreadId();
    if (g.armed && g.takeover == idx) return readLive(idx);
    return o_GetReplayKey(rp, idx);
}

// ------------------------------------------------------------------ input isolation
// While a player is taken over, the game must not see the pad/keyboard (otherwise the same presses
// also drive the replay UI: pause, playback speed, rewind, ...).
static bool isolating()
{
    // countdownUntil (not countdownActive): it stays set until the freeze is actually released on the game
    // thread, so there's no gap between the timer running out and the first battle step (a held button would
    // otherwise reach the replay UI as a fresh press in that frame).
    return g.holdIsolation ||
           (g.armed && (g.picking || (g.takeover >= 0 && (g.countdownUntil != 0 || GetTickCount64() - g.lastHookTick < 500))));
}

static void scrub(XINPUT_STATE* st)
{
    // Keep the pad "connected" (no disconnect popup) and the packet number moving, but neutral.
    std::memset(&st->Gamepad, 0, sizeof(st->Gamepad));
}

// A shortcut on a replay button (Triangle, L1, ...) does both: the replay's action and the mod's.
static DWORD WINAPI hk_XInputGetState(DWORD i, XINPUT_STATE* st)
{
    DWORD r = o_XInputGetState(i, st);
    if (r == ERROR_SUCCESS && st && isolating()) scrub(st);
    return r;
}

static DWORD WINAPI hk_XInputGetStateEx(DWORD i, XINPUT_STATE* st)
{
    DWORD r = o_XInputGetStateEx(i, st);
    if (r == ERROR_SUCCESS && st && isolating()) scrub(st);
    return r;
}

static void hookXInput()
{
    HMODULE xi = GetModuleHandleW(L"xinput1_4.dll");
    if (!xi) xi = LoadLibraryW(L"xinput1_4.dll");
    if (!xi) { logf("xinput1_4.dll not found, pad isolation disabled"); return; }

    if (auto f = GetProcAddress(xi, "XInputGetState"))
        if (MH_CreateHook(f, &hk_XInputGetState, reinterpret_cast<void**>(&o_XInputGetState)) == MH_OK)
            MH_EnableHook(f);
    if (auto f = GetProcAddress(xi, MAKEINTRESOURCEA(100)))
        if (MH_CreateHook(f, &hk_XInputGetStateEx, reinterpret_cast<void**>(&o_XInputGetStateEx)) == MH_OK)
            MH_EnableHook(f);
    logf("XInput isolation hooks: GetState=%d GetStateEx=%d", o_XInputGetState != nullptr, o_XInputGetStateEx != nullptr);
}

static WNDPROC o_WndProc = nullptr;
static HWND    g_hwnd = nullptr;

static LRESULT CALLBACK hk_WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_KEYDOWN && (wp == VK_F6 || wp == VK_F9) && !(lp & (1 << 30))) onStateKey(wp);
    if (msg == WM_TAKEOVER_STATE) { onStateKey(wp, lp == 1); return 0; }
    if (msg == WM_INPUT)
    {
        // Raw input bypasses the XInput scrub and the WM_KEYDOWN filter: drop pad (HID) and keyboard
        // packets for the game while isolating. Mouse passes. DefWindowProc still frees the packet.
        RAWINPUTHEADER hdr{};
        UINT sz = sizeof(hdr);
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_HEADER, &hdr, &sz, sizeof(hdr)) == sizeof(hdr) &&
            hdr.dwType != RIM_TYPEMOUSE && isolating())
            return DefWindowProcW(h, msg, wp, lp);
    }
    if (isolating())
    {
        switch (msg)
        {
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            // Let Escape and our own hotkeys through; key-ups always pass so nothing stays "held".
            // (Escape cancels the player-select menu instead of opening the game's pause menu.)
            if ((wp != VK_ESCAPE || g.picking) && !(wp >= VK_F5 && wp <= VK_F11)) return 0;
            break;
        case WM_CHAR:
        case WM_SYSCHAR:
        case WM_DEADCHAR:
            return 0;
        }
    }
    return CallWindowProcW(o_WndProc, h, msg, wp, lp);
}

static BOOL CALLBACK findGameWindow(HWND h, LPARAM out)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    wchar_t cls[64]{};
    GetClassNameW(h, cls, 64);
    if (pid == GetCurrentProcessId() && IsWindowVisible(h) && wcscmp(cls, L"UnrealWindow") == 0)
    {
        *reinterpret_cast<HWND*>(out) = h;
        return FALSE;
    }
    return TRUE;
}

static void hookWindowIfNeeded()
{
    if (g_hwnd && IsWindow(g_hwnd)) return;
    HWND h = nullptr;
    EnumWindows(findGameWindow, reinterpret_cast<LPARAM>(&h));
    if (!h) return;
    g_hwnd = h;
    o_WndProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(h, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&hk_WndProc)));
    logf("keyboard isolation: subclassed game window %p", static_cast<void*>(h));
}

// ------------------------------------------------------------------ hotkeys
static bool gameFocused()
{
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

// Leave takeover completely: replay drives both players again, saved state dropped,
// pad/keyboard visible to the game again.
static void resetTakeover(const char* why)
{
    if (!g.armed && g.takeover < 0 && !g.picking) return;
    g.takeover = -1;
    g.armed = false;
    g.picking = false;
    g.snap.valid = false;
    cancelCountdown();
    logf("takeover reset (%s)", why);
}

// True while a battle is loaded (the BattlePlayer pointers are cleared when a replay/battle ends).
static bool battleLoaded()
{
    auto a = cotw::arena();
    return a && cotw::player(a, 0) && cotw::player(a, 1);
}

// Hand player `who` to the local pad/keyboard (F7/F8 or the player-select menu).
static void beginTakeover(int who, const char* why)
{
    g.takeover = who;
    int slot = -1;
    XINPUT_STATE st{};
    if (g_padIndex >= 0) { if (realXInputGetState(g_padIndex, &st) == ERROR_SUCCESS) slot = g_padIndex; }
    else
        for (DWORD i = 0; i < 4 && slot < 0; ++i)
            if (realXInputGetState(i, &st) == ERROR_SUCCESS) slot = static_cast<int>(i);
    const int lay = g_layoutSlot >= 0 ? g_layoutSlot : who;
    if (slot >= 0) logf("taking over P%d via %s (XInput pad %d, %dP button layout)", who + 1, why, slot, lay + 1);
    else logf("taking over P%d via %s - no XInput pad found: only the keyboard layout works "
              "(PlayStation/DirectInput pads need Steam Input or another XInput wrapper)", who + 1, why);
    startCountdown(why);
    g.pickSel = who;    // the menu remembers the last choice
    g.picking = false;  // after the countdown is set, so the freeze never lets a frame through
}

static DWORD WINAPI hotkeyThread(LPVOID)
{
    // F6/F9 are handled in hk_WndProc (they must run on the game thread).
    bool prev[3]{};
    const int keys[3] = {VK_F5, VK_F7, VK_F8};
    for (int tick = 0;; ++tick)
    {
        Sleep(8);
        if (tick % 125 == 0) hookWindowIfNeeded(); // ~1s: window can be recreated on mode changes
        const bool inReplay = replayActive();
        // Button Config can't be changed during a replay, so the layout and shortcuts are read when one starts.
        {
            static bool wasReplay = false;
            if (inReplay && !wasReplay) layout::refresh();
            wasReplay = inReplay;
        }

        // A new replay always goes through a battle teardown, so this also covers "started another replay".
        if (!battleLoaded()) resetTakeover("battle ended / replay closed");

        // The game's training Save Frame / Load Frame shortcuts (pad or keyboard) act as F6 / F9 in replays,
        // and its Repeat shortcut or F11 toggles auto-repeat. Save/load are posted to the game thread.
        {
            static bool prevSave = false, prevLoad = false, prevRepeat = false;
            auto l = layout::current();
            XINPUT_STATE st{};
            const bool focused = gameFocused();
            const XINPUT_GAMEPAD* pad = focused && readPad(st) ? &st.Gamepad : nullptr;
            const bool save = focused && l && (layout::keyHeld(l->saveKey, pad) || layout::keyHeld(l->saveKey2, pad));
            const bool load = focused && l && (layout::keyHeld(l->loadKey, pad) || layout::keyHeld(l->loadKey2, pad));
            const bool rep = focused && ((l && layout::keyHeld(l->repeatKey, pad)) || (GetAsyncKeyState(VK_F11) & 0x8000));
            if (inReplay && g_hwnd)
            {
                if (save && !prevSave) PostMessageW(g_hwnd, WM_TAKEOVER_STATE, VK_F6, 0);
                if (load && !prevLoad) PostMessageW(g_hwnd, WM_TAKEOVER_STATE, VK_F9, 0);
                if (rep && !prevRepeat)
                {
                    g.autoRepeat = !g.autoRepeat;
                    g.toastUntil = GetTickCount64() + 1500;
                    logf("auto-repeat %s (%d frames of control per rep)", g.autoRepeat ? "ON" : "OFF", g_repeatFrames);
                }
            }
            prevSave = save;
            prevLoad = load;
            prevRepeat = rep;

            // Takeover menu: Up/Down pick a row (player, loop, K.O.), Left/Right change it,
            // A/Enter/Space start, B/Esc/Backspace close.
            static int prevDir = 0, prevVert = 0;
            static bool prevOk = false, prevBack = false;
            auto key = [&](int vk) { return focused && (GetAsyncKeyState(vk) & 0x8000) != 0; };
            const WORD btn = pad ? pad->wButtons : 0;
            int dir = 0;
            if ((btn & XINPUT_GAMEPAD_DPAD_LEFT) || (pad && pad->sThumbLX < -16000) || key(VK_LEFT)) dir = -1;
            else if ((btn & XINPUT_GAMEPAD_DPAD_RIGHT) || (pad && pad->sThumbLX > 16000) || key(VK_RIGHT)) dir = 1;
            int vert = 0;
            if ((btn & XINPUT_GAMEPAD_DPAD_UP) || (pad && pad->sThumbLY > 16000) || key(VK_UP)) vert = -1;
            else if ((btn & XINPUT_GAMEPAD_DPAD_DOWN) || (pad && pad->sThumbLY < -16000) || key(VK_DOWN)) vert = 1;
            const bool ok = (btn & XINPUT_GAMEPAD_A) || key(VK_RETURN) || key(VK_SPACE);
            const bool back = (btn & XINPUT_GAMEPAD_B) || key(VK_ESCAPE) || key(VK_BACK);
            if (g.picking && inReplay)
            {
                if (vert && vert != prevVert) g.pickRow = (std::min)(2, (std::max)(0, g.pickRow + vert));
                else if (dir && dir != prevDir) // Left = P1 / YES, Right = P2 / NO
                {
                    if (g.pickRow == 0) g.pickSel = dir < 0 ? 0 : 1;
                    else if (g.pickRow == 1) g.autoRepeat = dir < 0;
                    else g_noKo = dir > 0;
                }
                else if (ok && !prevOk) beginTakeover(g.pickSel, "menu");
                else if (back && !prevBack)
                {
                    g.picking = false;
                    logf("player-select menu closed (F7/F8 or Save Frame still work)");
                }
            }
            prevDir = dir;
            prevVert = vert;
            prevOk = ok;
            prevBack = back;

            // Start on the pad leaves takeover (like F5). The pad stays hidden from the game until every button
            // is released, so the same Start press doesn't also open the game's pause menu.
            static bool prevStart = false;
            const bool start = (btn & XINPUT_GAMEPAD_START) != 0;
            if (start && !prevStart && (g.armed || g.takeover >= 0))
            {
                g.holdIsolation = true;
                resetTakeover("Start");
                MessageBeep(MB_ICONASTERISK);
            }
            prevStart = start;
            if (g.holdIsolation && !btn) g.holdIsolation = false;
        }

        // Auto-repeat: after g_repeatFrames of control, reload the saved state (which starts a new countdown).
        if (inReplay && g.autoRepeat && g.armed && g.takeover >= 0 && g.snap.valid && !countdownActive() && g_hwnd)
        {
            const int start = g.controlFrame;
            auto a = cotw::arena();
            if (start >= 0 && a)
            {
                const int bf = seek::i32(a, seek::kBattleFrame);
                if (bf < start) g.controlFrame = bf; // battle went back on its own (round change)
                else if (bf - start >= g_repeatFrames)
                {
                    g.controlFrame = -1;
                    PostMessageW(g_hwnd, WM_TAKEOVER_STATE, VK_F9, 1); // lParam 1 = automatic
                }
            }
        }

        for (int i = 0; i < 3; ++i)
        {
            const bool down = gameFocused() && (GetAsyncKeyState(keys[i]) & 0x8000);
            const bool pressed = down && !prev[i];
            prev[i] = down;
            if (!pressed) continue;

            if (keys[i] == VK_F5) // works even while paused
            {
                if (g.armed || g.takeover >= 0) { resetTakeover("F5"); MessageBeep(MB_ICONASTERISK); }
                continue;
            }
            if (!inReplay) continue;

            switch (keys[i])
            {
            case VK_F7:
            case VK_F8:
            {
                if (!g.armed) { MessageBeep(MB_ICONHAND); break; }
                const int who = keys[i] == VK_F7 ? 0 : 1;
                if (g.takeover == who) // same key again: hand the player back to the replay
                {
                    g.takeover = -1;
                    cancelCountdown();
                    logf("released P%d (replay drives it again)", who + 1);
                    MessageBeep(MB_ICONASTERISK);
                    break;
                }
                beginTakeover(who, who == 0 ? "F7" : "F8");
                break;
            }
            }
        }
    }
}

// ------------------------------------------------------------------ countdown freeze
// Battle driver exe+55A4C30 (once per game tick). Before stepping the battle it does
//   if (arena[+0x7A778] < arena[+0x7A77C]) { ++arena[+0x7A778]; return; }   // replay slow-motion
// so holding +0x7A778 very negative freezes the battle the way slow replay speeds skip frames
// (UI keeps running). Done in a detour so it happens on the game thread, between frames.
namespace freeze
{
    constexpr uint32_t kSkipCounter = 0x7A778;
    constexpr uint32_t kSkipLimit   = 0x7A77C;
    using Tick_t = void (*)(void* self);
    static Tick_t o_tick = nullptr;
    static bool g_frozen = false;

    // Play at 1x during takeover, whatever the replay UI's pause/speed was (nothing is restored afterwards).
    constexpr uint32_t kCatchUp = 0x7A768;          // extra steps per tick (fast speeds)
    constexpr uint32_t kStopBits = 0x8 | 0x200;     // step flags while the replay is paused (measured: 0x208 paused, 0 playing)
    using Fill_t = void (*)(void* mgr, uint32_t* flags);
    static Fill_t o_fill = nullptr;
    static bool g_playReady = false;
    static void* g_battleMgr = nullptr;             // driver->+0x10, the manager whose flags gate the battle step

    // Not once the round is over: the round-end sequence pauses and stops the battle by itself, and overriding
    // that leaves the screen black after the fade to the next round.
    static bool forcePlay()
    {
        auto a = cotw::arena();
        return g.armed && g.takeover >= 0 && a && !roundOver(a);
    }

    // During a takeover nobody can die, so a K.O. doesn't end the round. Cleared again when the replay drives
    // both players (also after a rewind to a snapshot that was taken with the flag on).
    static void applyNoKo(uint8_t* a)
    {
        static bool used = false;
        const bool want = g_noKo && g.armed && g.takeover >= 0;
        if (!a || (!want && !(used && replayActive()))) return;
        for (int i = 0; i < 2; ++i)
        {
            const auto p = cotw::player(a, i);
            if (!p) continue;
            auto& flags = *reinterpret_cast<uint32_t*>(p + cotw::kOffFlags);
            flags = want ? flags | cotw::kFlagCannotDie : flags & ~cotw::kFlagCannotDie;
        }
        used |= want;
    }

    // K.O. during takeover (NoKO off, or a move that kills anyway) or time up: reload the save before the game moves on to the next round (the snapshot only
    // belongs to this round). If the reload doesn't happen and the next round starts, leave takeover.
    constexpr ULONGLONG kKoDelayMs = 1200, kKoRetryMs = 400;
    constexpr int kKoMaxTries = 4;
    static void watchRoundEnd(uint8_t* a)
    {
        if (!a || !g.armed || g.takeover < 0 || countdownActive() || g.settleFrame >= 0) return;
        const ULONGLONG since = g.roundOverAt, now = GetTickCount64();
        if (!roundOver(a))
        {
            if (since) resetTakeover("round ended");
            return;
        }
        if (!since)
        {
            g.roundOverAt = now;
            g.roundOverTries = 0;
            g.controlFrame = -1; // the auto-repeat timer doesn't run during the round end
            logf("round over during takeover (battle frame %d)", seek::i32(a, seek::kBattleFrame));
            return;
        }
        const int tries = g.roundOverTries;
        if (tries < kKoMaxTries && g.snap.valid && g_hwnd && now - since >= kKoDelayMs + tries * kKoRetryMs)
        {
            g.roundOverTries = tries + 1;
            PostMessageW(g_hwnd, WM_TAKEOVER_STATE, VK_F9, 1);
        }
    }

    // Replay pause switch: the battle step (exe+55A4200) skips the battle update while byte +0x58E of the object
    // returned by this getter is set; clearing it is the same as pressing play.
    using GetObj_t = uint8_t* (*)();
    static GetObj_t g_pauseOwner = nullptr;
    constexpr uint32_t kPausedByte = 0x58E;

    static void unpause()
    {
        if (!g_pauseOwner) return;
        uint8_t* o = g_pauseOwner();
        if (o && o[kPausedByte])
        {
            o[kPausedByte] = 0;
            logf("replay was paused: play resumed for takeover");
        }
    }

    static void hk_fill(void* mgr, uint32_t* flags)
    {
        o_fill(mgr, flags);
        if (flags && mgr == g_battleMgr && forcePlay()) *flags &= ~kStopBits;
    }

    static void applySpeed(uint8_t* a)
    {
        if (!a || !forcePlay()) return;
        unpause();
        if (seek::i32(a, kSkipLimit) || seek::i32(a, kCatchUp))
        {
            logf("replay speed set to 1x for takeover (was skip %d, catch-up %d)", seek::i32(a, kSkipLimit), seek::i32(a, kCatchUp));
            seek::i32(a, kSkipLimit) = 0;
            seek::i32(a, kCatchUp) = 0;
        }
    }

    // What was chosen and what the players actually have, to tell a setting from a failure in the log.
    static void logOptions(uint8_t* a)
    {
        int hp[2]{}, cannotDie[2]{};
        for (int i = 0; i < 2; ++i)
            if (const auto p = cotw::player(a, i))
            {
                hp[i] = *reinterpret_cast<const int*>(p + cotw::kOffVital) >> 16;
                cannotDie[i] = (*reinterpret_cast<const uint32_t*>(p + cotw::kOffFlags) & cotw::kFlagCannotDie) != 0;
            }
        logf("  options: loop %s, K.O. %s; health P1 %d P2 %d; can't-die flag P1 %d P2 %d",
             g.autoRepeat ? "YES" : "NO", g_noKo ? "NO" : "YES", hp[0], hp[1], cannotDie[0], cannotDie[1]);
    }

    static void hk_tick(void* self)
    {
        auto a = cotw::arena();
        if (self) g_battleMgr = *reinterpret_cast<void**>(static_cast<uint8_t*>(self) + 0x10);
        applyNoKo(a);
        watchRoundEnd(a);
        applySpeed(a);
        const int settle = g.settleFrame;
        if (settle >= 0 && a && g.armed && g.takeover >= 0 && countdownActive())
        {
            if (seek::i32(a, seek::kBattleFrame) < settle)
            {
                if (g_frozen) // F9 during a running countdown: unblock the skip counter for this step
                {
                    seek::i32(a, kSkipCounter) = seek::i32(a, kSkipLimit);
                    g_frozen = false;
                }
                o_tick(self); // still showing the pre-load picture: let this step run
                return;
            }
            g.settleFrame = -1;
            g.countdownUntil = GetTickCount64() + g_countdownMs; // full countdown from the moment it's visible
        }
        // Frozen during the countdown, and while the player-select menu is open.
        const bool want = a && g.armed && (g.picking || (g.takeover >= 0 && countdownActive()));
        if (want)
            seek::i32(a, kSkipCounter) = -1000000;
        else if (g_frozen)
        {
            if (a) seek::i32(a, kSkipCounter) = seek::i32(a, kSkipLimit); // step right away
            if (g.countdownUntil && g.takeover >= 0) g.goUntil = GetTickCount64() + 700;
            if (a && g.takeover >= 0) g.controlFrame = seek::i32(a, seek::kBattleFrame);
            g.lastHookTick = GetTickCount64(); // keeps input isolation on until the first step (see isolating())
            g.countdownUntil = 0;
            if (g.takeover >= 0)
            {
                logf("countdown over, control handed to P%d", g.takeover + 1);
                if (a) logOptions(a);
            }
            else logf("battle resumed");
        }
        g_frozen = want;
        o_tick(self);
    }
}

// ------------------------------------------------------------------ countdown overlay
// A click-through, topmost, layered window that follows the game window (no renderer hook needed).
// Shows "P1  READY  1.4" while the battle is frozen, then "GO!". Not visible in exclusive fullscreen.
namespace overlay
{
    constexpr COLORREF kKey = RGB(255, 0, 255); // transparent color
    static HFONT g_font = nullptr;
    static int   g_fontPx = 0;
    static wchar_t g_text[64] = L"";
    static int   g_who = 0;

    // One choice in the takeover menu: filled when it is the current value.
    static void drawCell(HDC dc, RECT cell, const wchar_t* label, bool on, COLORREF color, int radius)
    {
        if (on)
        {
            HBRUSH fill = CreateSolidBrush(color);
            auto ob = SelectObject(dc, fill);
            auto op = SelectObject(dc, GetStockObject(NULL_PEN));
            RoundRect(dc, cell.left, cell.top, cell.right, cell.bottom, radius, radius);
            SelectObject(dc, ob);
            SelectObject(dc, op);
            DeleteObject(fill);
        }
        SetTextColor(dc, on ? RGB(255, 255, 255) : RGB(110, 110, 120));
        DrawTextW(dc, label, -1, &cell, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    // Takeover menu: player, loop and K.O. rows (text = "PICK" side loop ko row) and a button hint.
    static void drawMenu(HDC dc, const RECT& rc, int radius)
    {
        const int side = g_text[4] - L'0', loop = g_text[5] - L'0', ko = g_text[6] - L'0', row = g_text[7] - L'0';
        const int pad = (std::max)(4, g_fontPx / 5), rowH = (rc.bottom - 2 * pad) / 4;
        const int mid = rc.right / 2, labelW = (rc.right - 2 * pad) * 2 / 5;
        const int cellW = (rc.right - 2 * pad - labelW) / 2;
        for (int r = 0; r < 3; ++r)
        {
            const int top = pad + r * rowH, bottom = top + rowH - 2;
            if (r == row) // highlighted row
            {
                HBRUSH frame = CreateSolidBrush(RGB(235, 235, 240));
                RECT whole{pad - 2, top - 1, rc.right - pad + 2, bottom + 1};
                FrameRect(dc, &whole, frame);
                DeleteObject(frame);
            }
            if (r == 0)
            {
                drawCell(dc, {pad, top, mid - pad / 2, bottom}, side == 0 ? L"< P1" : L"P1", side == 0,
                         RGB(235, 70, 60), radius);
                drawCell(dc, {mid + pad / 2, top, rc.right - pad, bottom}, side == 1 ? L"P2 >" : L"P2", side == 1,
                         RGB(60, 140, 240), radius);
                continue;
            }
            const bool yes = (r == 1 ? loop : ko) != 0;
            const COLORREF on = r == row ? RGB(70, 150, 90) : RGB(70, 70, 82);
            RECT label{pad, top, pad + labelW, bottom};
            SetTextColor(dc, r == row ? RGB(255, 255, 255) : RGB(170, 170, 180));
            DrawTextW(dc, r == 1 ? L"LOOP" : L"K.O.", -1, &label, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            drawCell(dc, {pad + labelW, top, pad + labelW + cellW, bottom}, L"YES", yes, on, radius);
            drawCell(dc, {pad + labelW + cellW, top, rc.right - pad, bottom}, L"NO", !yes, on, radius);
        }
        RECT hint{pad, pad + 3 * rowH, rc.right - pad, rc.bottom - pad};
        SetTextColor(dc, RGB(150, 150, 160));
        DrawTextW(dc, L"A START  B CLOSE", -1, &hint, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    static void ensureFont(int px)
    {
        if (g_font && px == g_fontPx) return;
        if (g_font) DeleteObject(g_font);
        g_fontPx = px;
        g_font = CreateFontW(-px, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                             CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Consolas");
    }

    static LRESULT CALLBACK wndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
    {
        switch (msg)
        {
        case WM_NCHITTEST: return HTTRANSPARENT;
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        case WM_ERASEBKGND: return 1;
        case WM_PAINT:
        {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            RECT rc;
            GetClientRect(h, &rc);
            HDC mem = CreateCompatibleDC(dc);
            HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
            auto oldBmp = SelectObject(mem, bmp);

            HBRUSH key = CreateSolidBrush(kKey);
            FillRect(mem, &rc, key);
            DeleteObject(key);

            // Dark box with a P1 (red) / P2 (blue) accent border.
            const COLORREF accent = g_who < 0 ? RGB(200, 200, 200) : g_who == 0 ? RGB(235, 70, 60) : RGB(60, 140, 240);
            HBRUSH box = CreateSolidBrush(RGB(18, 18, 22));
            HPEN pen = CreatePen(PS_SOLID, (std::max)(2, g_fontPx / 12), accent);
            auto ob = SelectObject(mem, box);
            auto op = SelectObject(mem, pen);
            const int r = g_fontPx / 2;
            RoundRect(mem, 1, 1, rc.right - 1, rc.bottom - 1, r, r);
            SelectObject(mem, ob);
            SelectObject(mem, op);
            DeleteObject(box);
            DeleteObject(pen);

            auto of = SelectObject(mem, g_font);
            SetBkMode(mem, TRANSPARENT);
            if (wcsncmp(g_text, L"PICK", 4) == 0) drawMenu(mem, rc, r);
            else
            {
                SetTextColor(mem, RGB(245, 245, 245));
                DrawTextW(mem, g_text, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            }
            SelectObject(mem, of);

            BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
            SelectObject(mem, oldBmp);
            DeleteObject(bmp);
            DeleteDC(mem);
            EndPaint(h, &ps);
            return 0;
        }
        }
        return DefWindowProcW(h, msg, wp, lp);
    }

    static void tick(HWND w)
    {
        wchar_t text[64] = L"";
        const int who = g.takeover;
        const ULONGLONG now = GetTickCount64();
        if (g.armed && who >= 0)
        {
            const ULONGLONG until = g.countdownUntil;
            if (until && now < until)
            {
                const ULONGLONG left = until - now;            // ms
                const ULONGLONG tenths = (left + 99) / 100;     // round up: never shows 0.0 while frozen
                swprintf_s(text, L"P%d  READY  %llu.%llu", who + 1, tenths / 10, tenths % 10);
            }
            else if (now < g.goUntil)
                swprintf_s(text, L"P%d  GO!", who + 1);
            else if (g.autoRepeat && g.controlFrame >= 0)
                if (auto a = cotw::arena())
                {
                    const int left = (std::max)(0, g_repeatFrames - (seek::i32(a, seek::kBattleFrame) - g.controlFrame));
                    const int tenths = (left * 10 + 59) / 60;
                    swprintf_s(text, L"P%d  AUTO  %d.%d", who + 1, tenths / 10, tenths % 10);
                }
        }
        if (now < g.toastUntil)
            swprintf_s(text, g.autoRepeat ? L"AUTO-REPEAT ON" : L"AUTO-REPEAT OFF");
        if (g.picking) // side, loop, K.O. allowed, highlighted row
            swprintf_s(text, L"PICK%d%d%d%d", g.pickSel.load(), g.autoRepeat ? 1 : 0, g_noKo ? 0 : 1, g.pickRow.load());
        const bool show = text[0] && g_hwnd && IsWindow(g_hwnd) && !IsIconic(g_hwnd) && GetForegroundWindow() == g_hwnd;
        if (!show)
        {
            if (IsWindowVisible(w)) ShowWindow(w, SW_HIDE);
            return;
        }

        RECT cr;
        GetClientRect(g_hwnd, &cr);
        POINT tl{0, 0};
        ClientToScreen(g_hwnd, &tl);
        const int cw = cr.right, ch = cr.bottom;
        if (cw <= 0 || ch <= 0) return;

        const bool changed = wcscmp(text, g_text) != 0 || who != g_who;
        wcscpy_s(g_text, text);
        g_who = who;

        ensureFont((std::max)(11, ch * 3 / 70)); // 60% of the first version's ch/14
        // Fixed width so the box doesn't jump between "READY" and "GO!".
        HDC dc = GetDC(w);
        auto of = SelectObject(dc, g_font);
        SIZE sz{};
        GetTextExtentPoint32W(dc, L"AUTO-REPEAT OFF", 15, &sz);
        SelectObject(dc, of);
        ReleaseDC(w, dc);
        const int bw = sz.cx + g_fontPx;
        const int bh = g.picking ? 4 * (sz.cy + g_fontPx / 3) + g_fontPx / 2 : sz.cy + g_fontPx / 2;
        const int x = tl.x + (cw - bw) / 2, y = tl.y + ch * g_overlayYPercent / 100;

        SetWindowPos(w, HWND_TOPMOST, x, y, bw, bh, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        if (changed) InvalidateRect(w, nullptr, FALSE);
    }

    static DWORD WINAPI thread(LPVOID)
    {
        WNDCLASSW wc{};
        wc.lpfnWndProc = wndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"CotWTakeoverCountdown";
        RegisterClassW(&wc);
        HWND w = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                 wc.lpszClassName, L"", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, wc.hInstance, nullptr);
        if (!w) { logf("countdown overlay: CreateWindowEx failed (%lu)", GetLastError()); return 0; }
        SetLayeredWindowAttributes(w, kKey, 0, LWA_COLORKEY);
        SetTimer(w, 1, 16, nullptr);
        logf("countdown overlay ready");

        MSG m;
        while (GetMessageW(&m, nullptr, 0, 0) > 0)
        {
            if (m.message == WM_TIMER && m.hwnd == w) { tick(w); continue; }
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        return 0;
    }
}

// ------------------------------------------------------------------ config
static void loadConfig()
{
    wchar_t ini[MAX_PATH];
    swprintf_s(ini, L"%sCotWReplayTakeover.ini", g_dir);
    if (GetFileAttributesW(ini) == INVALID_FILE_ATTRIBUTES)
        WritePrivateProfileStringW(L"Input", L"PadIndex", L"-1", ini);
    // Buttons come from the game's own Button Config; only the pad slot is configurable here.
    g_padIndex = static_cast<int>(GetPrivateProfileIntW(L"Input", L"PadIndex", -1, ini));
    if (GetPrivateProfileIntW(L"Input", L"Layout", -1, ini) == static_cast<UINT>(-1))
        WritePrivateProfileStringW(L"Input", L"Layout", L"1", ini);
    switch (GetPrivateProfileIntW(L"Input", L"Layout", 1, ini))
    {
    case 0:  g_layoutSlot = -1; break; // per side (old behaviour)
    case 2:  g_layoutSlot = 1; break;
    default: g_layoutSlot = 0; break;
    }

    // Pre-takeover countdown; keys are added to an existing ini on first run.
    wchar_t buf[32]{};
    if (!GetPrivateProfileStringW(L"Countdown", L"Seconds", L"", buf, 32, ini))
    {
        WritePrivateProfileStringW(L"Countdown", L"Seconds", L"2", ini);
        WritePrivateProfileStringW(L"Countdown", L"YPercent", L"13", ini);
        wcscpy_s(buf, L"2");
    }
    const double secs = _wtof(buf);
    g_countdownMs = secs > 0 && secs <= 30 ? static_cast<int>(secs * 1000 + 0.5) : 0;
    if (!GetPrivateProfileStringW(L"AutoRepeat", L"Seconds", L"", buf, 32, ini))
    {
        WritePrivateProfileStringW(L"AutoRepeat", L"Seconds", L"5", ini);
        WritePrivateProfileStringW(L"AutoRepeat", L"StartOn", L"1", ini);
        wcscpy_s(buf, L"5");
    }
    const double rs = _wtof(buf);
    g_repeatFrames = rs > 0 && rs <= 60 ? static_cast<int>(rs * 60 + 0.5) : 300;
    g.autoRepeat = GetPrivateProfileIntW(L"AutoRepeat", L"StartOn", 1, ini) != 0;
    if (GetPrivateProfileIntW(L"Takeover", L"PickMenu", -1, ini) == static_cast<UINT>(-1))
        WritePrivateProfileStringW(L"Takeover", L"PickMenu", L"1", ini);
    g_pickMenu = GetPrivateProfileIntW(L"Takeover", L"PickMenu", 1, ini) != 0;
    if (GetPrivateProfileIntW(L"Takeover", L"NoKO", -1, ini) == static_cast<UINT>(-1))
        WritePrivateProfileStringW(L"Takeover", L"NoKO", L"1", ini);
    g_noKo = GetPrivateProfileIntW(L"Takeover", L"NoKO", 1, ini) != 0;
    g_overlayYPercent = static_cast<int>(GetPrivateProfileIntW(L"Countdown", L"YPercent", 13, ini));
    if (g_overlayYPercent < 0 || g_overlayYPercent > 95) g_overlayYPercent = 13;
}

// ------------------------------------------------------------------ init
static DWORD WINAPI initThread(LPVOID)
{
    // Once per process: dsound.dll (loaded at startup) and CotWReplayTakeover.dll (injected) are the same mod.
    wchar_t mtx[64];
    swprintf_s(mtx, L"Local\\CotWReplayTakeover_%lu", GetCurrentProcessId());
    CreateMutexW(nullptr, FALSE, mtx);
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;

    loadConfig();

    // As dsound.dll the mod starts with the process. Wait for the game window so the engine (and Steam's XInput
    // hook, which must sit below ours so the mod still sees Steam Input pads) is up before anything is hooked.
    {
        HWND h = nullptr;
        while (!h)
        {
            EnumWindows(findGameWindow, reinterpret_cast<LPARAM>(&h));
            if (!h) Sleep(500);
        }
        Sleep(3000);
    }

    // Arena singleton getter (inlined ~12x, all reference the same global):
    //   mov ecx,<arena size> ; call operator new ; ... ; mov [rip+X],r8
    auto arenaHits = sig::findAll("B9 ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 85 C0 74 0D 48 8B C8 E8 ?? ?? ?? ?? "
                                  "4C 8B C0 EB 03 45 33 C0 4C 89 05");
    // GetReplayKey: xor r10d,r10d ; lea r9,[rcx+40] ; cmp edx,1 ; ja ; movsxd r8,[r9+38] ...
    auto keyHits = sig::findAll("45 33 D2 4C 8D 49 40 83 FA 01 77 ?? 4D 63 41 38 48 63 C2 48 8D 0C 40 49 8B 14 C9");

    if (arenaHits.empty() || keyHits.size() != 1)
    {
        logf("signature scan failed (arena hits %zu, GetReplayKey hits %zu)", arenaHits.size(), keyHits.size());
        return 0;
    }
    // The arena and BattlePlayer sizes identify the game build the offsets were verified on.
    {
        const uint32_t arenaSize = *reinterpret_cast<const uint32_t*>(arenaHits[0] + 1);
        const uint8_t* ps = reinterpret_cast<const uint8_t*>(&cotw::kPlayerSize);
        char playerSig[32];
        sprintf_s(playerSig, "B9 %02X %02X %02X %02X E8", ps[0], ps[1], ps[2], ps[3]); // mov ecx,size ; call new
        const size_t playerHits = sig::findAll(playerSig, 4).size();
        if (arenaSize != cotw::kArenaSize || playerHits == 0)
        {
            logf("unsupported game build: arena size 0x%X (mod expects 0x%X), BattlePlayer size 0x%X %s. "
                 "The game was probably updated; the mod stays off until it is updated too.",
                 arenaSize, cotw::kArenaSize, cotw::kPlayerSize, playerHits ? "found" : "NOT found");
            return 0;
        }
    }
    cotw::g_arenaPtr = reinterpret_cast<uintptr_t*>(sig::rip(arenaHits[0] + 0x1F, 3, 7));
    for (auto h : arenaHits)
        if (sig::rip(h + 0x1F, 3, 7) != reinterpret_cast<uintptr_t>(cotw::g_arenaPtr))
            logf("warning: arena getter at %p points elsewhere", reinterpret_cast<void*>(h));

    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    logf("arena global exe+%llX, GetReplayKey exe+%llX",
         static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(cotw::g_arenaPtr) - base),
         static_cast<unsigned long long>(keyHits[0] - base));

    if (MH_Initialize() != MH_OK ||
        MH_CreateHook(reinterpret_cast<void*>(keyHits[0]), reinterpret_cast<void*>(&hk_GetReplayKey),
                      reinterpret_cast<void**>(&o_GetReplayKey)) != MH_OK ||
        MH_EnableHook(reinterpret_cast<void*>(keyHits[0])) != MH_OK)
    {
        logf("MinHook failed");
        return 0;
    }

    auto one = [](const char* name, const char* ida) -> uintptr_t
    {
        auto h = sig::findAll(ida, 4);
        if (h.size() != 1) { logf("signature %s: %zu hits, F6/F9 disabled", name, h.size()); return 0; }
        return h[0];
    };
    const uintptr_t seekFn  = one("ReplaySeek", "48 89 5C 24 08 48 89 6C 24 18 56 57 41 54 41 56 41 57 48 83 EC 30 0F B6 EA 48 8B F1 BA 0B 00 00 00");
    const uintptr_t saveFn  = one("SaveSnapshot", "48 89 5C 24 08 57 48 83 EC 20 48 8B DA C6 41 08 01");
    const uintptr_t snapFn2 = one("SnapshotAlt", "48 89 5C 24 08 57 48 83 EC 20 48 8B D9 E8 ?? ?? ?? ?? 48 8B D3 48 8D 8B ?? ?? ?? ?? "
                                              "E8 ?? ?? ?? ?? 44 0F B6 83");
    const uintptr_t busyFn  = one("PlayersBusy", "48 89 5C 24 08 57 48 83 EC 20 33 D2 48 8B D9 E8 ?? ?? ?? ?? BA");
    const uintptr_t roundFn = one("RoundBlocked", "83 79 1C 00 7C 09 83 79 14 00");
    if (seekFn && saveFn && snapFn2 && busyFn && roundFn)
    {
        seek::seekTo       = reinterpret_cast<seek::Seek_t>(seekFn);
        seek::saveSlot     = reinterpret_cast<seek::SaveSlot_t>(saveFn);
        seek::prep         = reinterpret_cast<seek::Prep_t>(sig::rip(snapFn2 + 0xD, 1, 5));
        seek::playersBusy  = reinterpret_cast<seek::Check_t>(busyFn);
        seek::roundBlocked = reinterpret_cast<seek::Check_t>(roundFn);
        logf("seek exe+%llX, save exe+%llX, prep exe+%llX",
             static_cast<unsigned long long>(seekFn - base), static_cast<unsigned long long>(saveFn - base),
             static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(seek::prep) - base));
    }

    // FNamePool: lea rcx,[pool] ; call FNamePool ctor ; mov rsi,rax ; mov byte [init],1
    if (auto h = sig::findAll("48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 8B F0 C6 05 ?? ?? ?? ?? 01", 4); h.size() == 1)
        ue::g_namePool = reinterpret_cast<uint8_t*>(sig::rip(h[0], 3, 7));
    // GUObjectArray.ObjObjects: mov rax,[Objects] ; mov rcx,[rax+rcx*8] ; lea rax,[rcx+rdx*8]
    {
        auto h = sig::findAll("48 8B 05 ?? ?? ?? ?? 48 8B 0C C8 48 8D 04 D1", 16);
        if (!h.empty())
        {
            const uintptr_t t = sig::rip(h[0], 3, 7);
            bool same = true;
            for (auto x : h) same &= sig::rip(x, 3, 7) == t;
            if (same) ue::g_objArray = reinterpret_cast<uint8_t*>(t);
        }
    }
    logf("name pool %s, object array %s", ue::g_namePool ? "found" : "NOT found", ue::g_objArray ? "found" : "NOT found");
    layout::refresh();

    hookXInput();
    CreateThread(nullptr, 0, hotkeyThread, nullptr, 0, nullptr);
    // Battle driver (exe+55A4C30), only hooked if its slow-motion skip still uses the offsets above.
    if (const uintptr_t drv = one("BattleDriver", "40 53 55 56 41 56 48 81 EC B8 00 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 "
                                                  "48 89 84 24 A8 00 00 00 48 8B E9 E8 ?? ?? ?? ?? 4C 8B F0 E8"))
    {
        static const uint8_t kCmp[] = {0x41, 0x8B, 0x86, 0x78, 0xA7, 0x07, 0x00, 0x41, 0x3B, 0x86, 0x7C, 0xA7, 0x07, 0x00, 0x0F, 0x8C};
        bool found = false;
        for (size_t i = 0; i < 0x200 && !found; ++i) found = std::memcmp(reinterpret_cast<void*>(drv + i), kCmp, sizeof(kCmp)) == 0;
        if (!found)
            logf("battle driver: skip counter check not found, countdown disabled");
        else if (MH_CreateHook(reinterpret_cast<void*>(drv), reinterpret_cast<void*>(&freeze::hk_tick),
                               reinterpret_cast<void**>(&freeze::o_tick)) == MH_OK &&
                 MH_EnableHook(reinterpret_cast<void*>(drv)) == MH_OK)
        {
            g_freezeReady = true;
            logf("battle driver exe+%llX hooked (countdown %d ms)", static_cast<unsigned long long>(drv - base), g_countdownMs);
        }
        else
            logf("battle driver hook failed, countdown disabled");

        // Driver +0x67: lea rdx,[rsp+28] ; call <fill step flags>(mgr, flags) - replay pause shows up there.
        const uint8_t* c = reinterpret_cast<const uint8_t*>(drv + 0x67);
        static const uint8_t kLea[] = {0x48, 0x8D, 0x54, 0x24, 0x28, 0xE8};
        if (g_freezeReady && std::memcmp(c, kLea, sizeof(kLea)) == 0)
        {
            void* fill = const_cast<uint8_t*>(c + 10 + *reinterpret_cast<const int32_t*>(c + 6));
            if (MH_CreateHook(fill, reinterpret_cast<void*>(&freeze::hk_fill), reinterpret_cast<void**>(&freeze::o_fill)) == MH_OK &&
                MH_EnableHook(fill) == MH_OK)
            {
                freeze::g_playReady = true;
                logf("step flags exe+%llX hooked (takeover forces play at 1x)",
                     static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(fill) - base));
            }
        }
        if (!freeze::g_playReady) logf("step flags hook not installed: a paused replay stays paused during takeover");

        // Battle step: call <getter> ; cmp [rax+58E],sil ; jne ; mov rcx,[rdi+10] ; mov rdx,r14 ; call
        if (const uintptr_t p = one("ReplayPause", "E8 ?? ?? ?? ?? 40 38 B0 8E 05 00 00 75 ?? 48 8B 4F 10 49 8B D6 E8"))
        {
            freeze::g_pauseOwner = reinterpret_cast<freeze::GetObj_t>(sig::rip(p, 1, 5));
            logf("replay pause switch found (takeover unpauses)");
        }
    }
    CreateThread(nullptr, 0, overlay::thread, nullptr, 0, nullptr);
    logf("ready: F6 save+arm, F7 P1, F8 P2, F9 load");
    return 0;
}

BOOL APIENTRY DllMain(HMODULE mod, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(mod);
        GetModuleFileNameW(mod, g_dir, MAX_PATH);
        if (auto slash = wcsrchr(g_dir, L'\\')) slash[1] = 0;
        CreateThread(nullptr, 0, initThread, nullptr, 0, nullptr);
    }
    return TRUE;
}
