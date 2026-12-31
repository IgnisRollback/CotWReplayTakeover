// CotW Replay Takeover - standalone MinHook DLL for Fatal Fury: City of the Wolves
// (CotW-Win64-Shipping.exe). Modeled on WistfulHopes/UE4SSMods "Replay Takeover" (GGST).
//
//   F5  leave takeover (replay drives both players again, input goes back to the game)
//   F6  save state into the spare replay-seek snapshot slot + arm takeover (press again to re-save)
//   F7  take control of P1 (press again to hand P1 back to the replay)
//   F8  take control of P2 (press again to hand P2 back to the replay)
//   F9  reload the saved state through the replay seek (same mechanism as L1/R1)
//   F3  pause / play during a takeover, F1 one frame (held: keeps stepping); on a pad right stick down / right
//   F2  menu (hitboxes, frame meter, takeover); F4 hitboxes, F10 frame meter, F11 loop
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

#include <intrin.h>
#include <Windows.h>
#include <Psapi.h>
#include <Xinput.h>
#include <mmsystem.h>
#include <array>
#include <atomic>
#include <functional>
#include <climits>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <MinHook.h>

#include "box_labels.h"
#include "frame_meter.h"
#include "hitboxes.h"
#include "menu.h"
#include "menu_paint.h"
#include "status_paint.h"
#include "pause.h"
#include "pop_sound.h"

#pragma comment(lib, "Xinput.lib")
#pragma comment(lib, "Psapi.lib")
#pragma comment(lib, "Winmm.lib")
#pragma comment(lib, "Msimg32.lib")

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

    // What the Button Config (either side) and the training shortcuts use: pad buttons as bits, keyboard keys one by one.
    enum class Use : uint8_t { Free, Fight, Shortcut };
    static Use useOf(const Layout& l, const std::function<bool(uint8_t)>& is)
    {
        for (const auto& s : l.side)
            for (const auto* binds : {&s.pad, &s.kb})
                for (const auto& b : *binds)
                    if (is(b.key)) return Use::Fight;
        for (const uint8_t k : {l.saveKey, l.saveKey2, l.loadKey, l.loadKey2, l.repeatKey})
            if (k && is(k)) return Use::Shortcut;
        return Use::Free;
    }
    static uint64_t padTaken(const Layout& l)
    {
        uint64_t m = 0;
        useOf(l, [&m](uint8_t k) { m |= binds::bit(k); return false; });
        return m;
    }
    static Use keyUse(const Layout& l, int vk) { return useOf(l, [vk](uint8_t k) { return vkOf(k) == vk; }); }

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

// Battle keys that stay off until they are released: set when the game's Pause Menu closes, so the button that closed it
// isn't an attack as well.
static std::atomic<uint16_t> g_mutedKeys{0};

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
    if (uint16_t muted = g_mutedKeys)
    {
        k = playback::release(k, muted);
        g_mutedKeys = muted;
    }
    return k;
}

// ------------------------------------------------------------------ buttons for pause and single frames
namespace buttons
{
    static std::atomic<int> g_pad[binds::kActions], g_key[binds::kActions]; // chosen (ini [Takeover], F2 menu)

    static binds::Binds chosen()
    {
        binds::Binds b;
        for (int i = 0; i < binds::kActions; ++i) { b.pad[i] = g_pad[i]; b.key[i] = g_key[i]; }
        return b;
    }
    static void choose(const binds::Binds& b)
    {
        for (int i = 0; i < binds::kActions; ++i) { g_pad[i] = b.pad[i]; g_key[i] = b.key[i]; }
    }
    static binds::Now now() // what works with the Button Config as it is
    {
        const auto l = layout::current();
        return binds::resolve(chosen(), l ? layout::padTaken(*l) : 0, [&l](int vk) { return l && layout::keyUse(*l, vk) != layout::Use::Free; });
    }

    // Pressed? A stick's direction needs a clear push that isn't half another one.
    static bool padHeld(int code, const XINPUT_GAMEPAD& p)
    {
        if (code < binds::kStickUp || code > binds::kLastPad) return code != binds::kNone && layout::padKey(static_cast<uint8_t>(code), p);
        const int along[4] = {p.sThumbRY, -p.sThumbRY, p.sThumbRX, -p.sThumbRX}; // up, down, right, left
        const int i = code - binds::kStickUp;
        return along[i] > 20000 && abs(i < 2 ? p.sThumbRX : p.sThumbRY) < 16000;
    }
    static bool down(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }
    static bool keyHeld(int code, const binds::Now& all)
    {
        if (code == binds::kNone || !down(code & 0xFF)) return false;
        const bool shift = down(VK_SHIFT);
        if (code & binds::kShift) return shift;
        for (const int k : all.key) if (k == (code | binds::kShift)) return !shift; // Shift with this key is another button
        return true;
    }

    // The sign on a key whose name depends on the keyboard's language, 0 = none.
    static wchar_t character(int vk) { return static_cast<wchar_t>(MapVirtualKeyW(static_cast<UINT>(vk), MAPVK_VK_TO_CHAR) & 0x7FFF); }

    static void save(const wchar_t* ini)
    {
        static const wchar_t* const names[2][binds::kActions] = {{L"PausePad", L"ForwardPad", L"BackPad"}, {L"PauseKey", L"ForwardKey", L"BackKey"}};
        for (int i = 0; i < binds::kActions; ++i)
        {
            const std::string p = binds::padText(g_pad[i]), k = binds::keyText(g_key[i]);
            WritePrivateProfileStringW(L"Takeover", names[0][i], std::wstring(p.begin(), p.end()).c_str(), ini);
            WritePrivateProfileStringW(L"Takeover", names[1][i], std::wstring(k.begin(), k.end()).c_str(), ini);
        }
    }
    static void load(const wchar_t* ini)
    {
        static const wchar_t* const names[2][binds::kActions] = {{L"PausePad", L"ForwardPad", L"BackPad"}, {L"PauseKey", L"ForwardKey", L"BackKey"}};
        const auto get = [ini](const wchar_t* key)
        {
            wchar_t v[32];
            GetPrivateProfileStringW(L"Takeover", key, L"", v, 32, ini);
            std::string out;
            for (const wchar_t* c = v; *c; ++c) out += *c < 128 ? static_cast<char>(*c) : '?';
            return out;
        };
        binds::Binds b;
        for (int i = 0; i < binds::kActions; ++i) { b.pad[i] = binds::parsePad(get(names[0][i])); b.key[i] = binds::parseKey(get(names[1][i]), b.key[i]); }
        choose(b);
    }
}

namespace ownmeter { static void keep(); static void back(); } // the meter as it was at the save
namespace fmeter { static void keep(const uint8_t* a); static void back(uint8_t* a); } // and the game's recorder behind it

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
    // Set by the game's online rollback (exe+5450B32) while it runs frames again, so that they aren't heard or shown twice.
    constexpr uint32_t kAgain       = 0x8988C, kAgain2 = 0x11B7931;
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
    std::atomic<bool> holdIsolation{false};   // after leaving: hide pad and keyboard from the game until everything is released
    std::atomic<bool> played{false};          // somebody was taken over since the save (the replay no longer matches the battle)
    std::atomic<ULONGLONG> exitUntil{0};      // leaving takeover: keep trying to reload the save until this tick, 0 = not leaving
    std::atomic<ULONGLONG> roundOverAt{0};    // tick the round ended (K.O. / time up) during takeover, 0 = running
    std::atomic<int>  roundOverTries{0};      // automatic reloads requested since then
    std::atomic<bool> pauseMenu{false};       // the game's own Pause Menu is open (replays)
    std::atomic<bool> jumped{false};          // doLoad moved the battle: expected, unlike a jump made by the game
    playback::Control play;                   // pause and single frames during a takeover
    playback::History past;                   // what was pressed since the save, to go back a frame
    std::atomic<int> rewindTo{-1};            // one frame back: the save is loaded, play up to this battle frame
    std::atomic<bool> backAsked{false};       // one frame back: asked for, not done yet
    int returnTries = 0;                      // game thread: refused so far
    std::atomic<bool> returnAsked{false};     // back to the saved moment after a skip: asked for, not done yet
    std::atomic<bool> byPad{false};           // the controller was used last: the overlay names its buttons
    Saved snap;
} g;

static bool g_pickMenu = true;          // [Takeover] PickMenu: open the player-select menu after a save
static std::atomic<bool> g_noKo{true};  // [Takeover] NoKO: nobody can be knocked out during a takeover (menu: K.O.)

static std::atomic<int> g_countdownMs{1000};       // [Countdown] Seconds; 0 = no countdown
static int  g_overlayYPercent = 13;     // vertical position of the countdown, % of the game window height
static std::atomic<int> g_repeatFrames{300};       // [AutoRepeat] Seconds of control before the automatic reload (game time)
constexpr UINT WM_TAKEOVER_STATE = WM_APP + 0x51; // wParam = VK_F6 / VK_F9: save/load requested from another thread
constexpr WPARAM kFrameBack = 0x100;    // or this: one frame back
constexpr WPARAM kToSave = 0x101;       // or this: the game skipped away from the moment that was just saved
static bool g_freezeReady = false;      // battle driver hook installed

static bool countdownActive()
{
    const ULONGLONG u = g.countdownUntil;
    return u && GetTickCount64() < u;
}

// The fight waits on the saved moment (takeover menu, countdown), but it is at another one. Happens when the save shortcut
// is also the replay's Skip Backward or Forward: one press does both. A reload lets the battle step once or twice.
static bool awayFromSave(uint8_t* a)
{
    if (!g.armed || !g.snap.valid || !(g.picking || (g.takeover >= 0 && countdownActive() && g.settleFrame < 0))) return false;
    const int d = seek::i32(a, seek::kBattleFrame) - g.snap.battleFrame;
    return d < 0 || d > 2;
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
    logf("countdown %d ms (%s)", g_countdownMs.load(), why);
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
    g.past.start(s.battleFrame);
    g.returnTries = 0;
    ownmeter::keep();
    fmeter::keep(a);
    logf("saved: battle frame %d, replay frame %d (snapshot slot %d)", s.battleFrame, s.replayFrame, seek::kOurSlot);
    return true;
}

static bool doLoad(uint8_t* a, bool rewind = false)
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
    g.jumped = true;
    fmeter::back(a);
    if (rewind) { ownmeter::back(); return true; }
    g.rewindTo = -1;
    if (g.takeover >= 0 && g.play.paused())
    {
        // Paused: back to the moment and still paused, no countdown. One frame, so the characters on screen catch up.
        g.controlFrame = s.battleFrame;
        g.play.step();
        ownmeter::back();
    }
    else if (g.takeover >= 0)
    {
        // The seek restores the simulation at once, but the characters on screen only catch up when the
        // battle steps, so run one step from the loaded state before freezing.
        g.settleFrame = s.battleFrame + 1;
        startCountdown("F9");
    }
    logf("loaded: battle frame %d, replay frame %d (cursor %d)", seek::i32(a, seek::kBattleFrame), s.replayFrame, k);
    return true;
}

// Leave takeover completely: replay drives both players again, saved state dropped,
// pad/keyboard visible to the game again.
static void resetTakeover(const char* why)
{
    if (!g.armed && g.takeover < 0 && !g.picking) return;
    g.takeover = -1;
    g.armed = false;
    g.picking = false;
    g.played = false;
    g.exitUntil = 0;
    g.play.pause(false);
    g.rewindTo = -1;
    g.backAsked = g.returnAsked = false;
    g.snap.valid = false;
    cancelCountdown();
    logf("takeover reset (%s)", why);
}

// Start/F5, game thread: go back to the saved moment, then let the replay play on from it. If the game refuses the
// reload, nothing is dropped yet and hotkeyThread asks again until exitUntil.
static void finishExit(uint8_t* a)
{
    if (!g.exitUntil) return;
    g.takeover = -1;    // the replay drives both players from here on, and doLoad starts no countdown
    g.picking = false;
    g.play.pause(false);
    cancelCountdown();
    if (doLoad(a)) resetTakeover("left, back at the saved moment");
    else if (!g.snap.valid) resetTakeover("left, the saved moment can't be reloaded");
}

// Something the player asked for worked: saved, reloaded, control given back. What doesn't work stays silent.
static void popSound()
{
    static const std::vector<uint8_t> wav = sound::pop(); // played from memory, so it has to stay
    PlaySoundW(reinterpret_cast<LPCWSTR>(wav.data()), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

// "Close the replay?" sets the same pause byte as the replay's Pause button, so the step flags can't tell them apart.
// Before a save or load on a paused replay, freeze::hk_fill looks behind the byte for one tick and posts the key again.
static std::atomic<WPARAM> g_askMenu{0};     // the key that waits for the answer
static bool replayPauseByte();               // set, and not by the mod

// F5/F6/F9, called from the game window procedure (game thread, between frames).
// how: a key, the automatic reload from auto-repeat (no sound; retried if the game refuses it), or a key whose question
// about the Pause Menu has been answered.
enum : LPARAM { kByKey = 0, kAutomatic = 1, kAnswered = 2 };
static void onStateKey(WPARAM vk, LPARAM how = kByKey)
{
    const bool quiet = how == kAutomatic;
    auto a = cotw::arena();
    if (!replayActive()) return;               // Replay mode only
    if (!seek::ready()) { logf("F6/F9 unavailable: seek functions not found"); return; }

    static bool loggedTid = false;
    if (!loggedTid)
    {
        loggedTid = true;
        logf("state keys on thread %lu, simulation thread %lu", GetCurrentThreadId(), static_cast<unsigned long>(g.simTid));
    }

    if (vk == VK_F5) { finishExit(a); return; }
    if (vk == kFrameBack) g.backAsked = false;
    if (vk == kToSave) g.returnAsked = false;
    if (g.exitUntil) return;                   // leaving takeover
    if (vk == kFrameBack)
    {
        const int to = g.past.back(seek::i32(a, seek::kBattleFrame));
        if (g.takeover >= 0 && g.play.paused() && !g.pauseMenu && g.rewindTo < 0 && to >= 0 && doLoad(a, true)) g.rewindTo = to;
        return;
    }
    if (vk == kToSave)
    {
        const int at = seek::i32(a, seek::kBattleFrame);
        if (!awayFromSave(a)) return;
        if (doLoad(a)) logf("the replay had skipped to frame %d with the save: back at the saved moment", at);
        // The fight is held here, so a refusal that lasts (a K.O. at that moment) would last forever.
        else if (++g.returnTries >= 30) resetTakeover("the replay skipped to a moment the game can't come back from, save again");
        return;
    }
    if (vk == VK_F9 && g.picking) return;      // choose a player first
    if (how == kByKey && replayPauseByte())
    {
        g_askMenu = vk;
        return;
    }
    if (g.pauseMenu)
    {
        // Its buttons belong to the game, and a takeover started under it would run behind the menu.
        if (quiet) g.controlFrame = seek::i32(a, seek::kBattleFrame) - g_repeatFrames; // the loop asks again once it is closed
        else logf("%s ignored: the game's Pause Menu is open", vk == VK_F6 ? "save" : "load");
        return;
    }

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
    if (ok && !quiet) popSound();
}

// ------------------------------------------------------------------ frame meter in replays
// The game's own training frame meter, shown in replays (and so during takeover too). Build of 2026-12-17:
//   - The battle records the meter in an object at arena+0x798E0, but only through a gate (exe+5423320) that checks
//     the game mode byte for training (3 or 0x14); replays are 4. Hooked: in a replay it records anyway.
//   - The UI is an AFrameMeter_Controller actor plus a WBP_04_03_01_FrameMeter widget. Training places both in its
//     level/layout; in a replay neither exists, so they are created here: spawn the actor, load and create the widget,
//     add it to the viewport, then the game's own controller open (exe+58EC060), buffer init (exe+5A61880) and reset
//     (exe+5A705D0). Engine calls go through UObject::ProcessEvent (vtable slot 76) with parameters found by reflection.
//   - The controller only shows its widget when its mode byte (+0x439) is training and the training setting
//     bVisibleFrameMeter (copy in the arena, +0x899C4) is on, so both are set while the meter is wanted.
//   - Placement copies the training layout: a 2560x1440 design scaled to fit the window, meter bottom-centred
//     120 design pixels above the bottom.
// Since the mod has a meter of its own (namespace ownmeter below) this one is only used with [FrameMeter] GameMeter=1,
// or if the other can't be drawn. The recorder is needed by both.
namespace ownmeter
{
    static void step(uint8_t* a, bool recorded, bool idle);
}

namespace fmeter
{
    constexpr uint32_t kOffMeter     = 0x798E0; // arena: frame meter recorder (checked by the RecordGate signature)
    constexpr uint32_t kOffShowMeter = 0x899C4; // arena: TrainingModeParam.bVisibleFrameMeter (checked by MeterUiUpdate)
    constexpr uint32_t kCtrlMode     = 0x439;   // controller: game mode byte copied at BeginPlay (checked by MeterUiUpdate)
    constexpr uint8_t  kModeTraining = 3;
    constexpr int      kCtrlSize     = 0x460;   // AFrameMeter_Controller size the offsets belong to
    constexpr int      kProcessEvent = 76;      // UObject vtable slot
    constexpr double   kDesignW = 2560, kDesignH = 1440, kBottomPad = 120; // training layout (WBP_04_03_01_Training_UI_Layout_View)
    constexpr double   kMeterW = 1744, kMeterH = 156;                       // meter widget's desired size
    static const wchar_t kWidgetPath[] =
        L"/Game/GameContent/UI/ArtWork/UMG/04_Offline/03_Practice/01_Training/_sub/WBP_04_03_01_FrameMeter.WBP_04_03_01_FrameMeter_C";

    using Gate_t = void (*)(uint8_t* arena);
    using Rec_t  = void (*)(void* meter);
    using Open_t = void* (*)(void* ctrl, void* view, void* param);
    using Fn_t   = void (*)(void* ctrl);
    using PE_t   = void (*)(void* obj, void* fn, void* parms);
    static Gate_t o_gate = nullptr;
    static Rec_t  record = nullptr;
    static Open_t open = nullptr;
    static Fn_t   init = nullptr, reset = nullptr;
    static bool   g_ready = false;              // signatures found and hooks installed
    static std::atomic<bool> g_show{true};      // [FrameMeter] Show, toggled with F10
    static bool   g_failed = false;             // creating it failed once: don't retry every frame
    static std::atomic<bool> g_own{true};       // the mod's own meter; false = the game's ([FrameMeter] GameMeter=1)
    using GameData_t = uint8_t* (*)();
    static GameData_t g_gameData = nullptr;     // the gate's getter: [ret+0x228]+0x1E0 = EGameMode
    static std::atomic<ULONGLONG> g_trainingAt{0}; // when offline training last stepped a battle

    static bool replayArena(uint8_t* a)
    {
        return a && seek::replayMode(a) && (cotw::inputSource(a, 0) == 4 || cotw::inputSource(a, 1) == 4);
    }

    // Offline training only: the gate's other mode (0x14, GAME_MODE_ROOMMATCH_TRAINING) is an online room.
    static bool trainingArena(uint8_t* a)
    {
        if (!a || !g_gameData || replayArena(a)) return false;
        const uint8_t* data = g_gameData();
        const uint8_t* mode = data ? ue::rd<uint8_t*>(data, 0x228) : nullptr;
        return mode && mode[0x1E0] == kModeTraining;
    }

    // From any thread: training is running (its battle stepped in the last half second).
    static bool trainingActive()
    {
        const ULONGLONG at = g_trainingAt;
        return at && GetTickCount64() - at < 500;
    }

    // The game's gate records only in training; in a replay record too (the recorder only reads the players).
    // The recorder isn't part of the game's snapshots and is off after a load. Saved during the freeze of a hit, the rest of that
    // freeze then looked as if both players were free (a false gap). Plain data: two arrays of cells, then +0x28 to +0x68.
    static struct { uint8_t state[0x40]; std::vector<uint8_t> cells[2]; bool valid = false; } g_kept;
    static void keep(const uint8_t* a)
    {
        const uint8_t* r = a + kOffMeter;
        g_kept.valid = false;
        for (int i = 0; i < 2; ++i)
        {
            const uint8_t* list = r + 8 + i * 0x10;
            const auto data = ue::rd<const uint8_t*>(list, 0);
            const int num = ue::rd<int>(list, 8);
            if (num < 0 || num > ue::rd<int>(list, 12) || (num && !data)) return;
            g_kept.cells[i].assign(data, data + num * 12);
        }
        std::memcpy(g_kept.state, r + 0x28, sizeof(g_kept.state));
        g_kept.valid = true;
    }
    static void back(uint8_t* a)
    {
        uint8_t* r = a + kOffMeter;
        if (!g_kept.valid) return;
        for (int i = 0; i < 2; ++i) // both or none, and only into the room the game has for them
        {
            const int num = static_cast<int>(g_kept.cells[i].size() / 12);
            if (num > ue::rd<int>(r + 8 + i * 0x10, 12) || (num && !ue::rd<uint8_t*>(r + 8 + i * 0x10, 0))) return;
        }
        for (int i = 0; i < 2; ++i)
        {
            uint8_t* list = r + 8 + i * 0x10;
            if (!g_kept.cells[i].empty()) std::memcpy(ue::rd<uint8_t*>(list, 0), g_kept.cells[i].data(), g_kept.cells[i].size());
            *reinterpret_cast<int*>(list + 8) = static_cast<int>(g_kept.cells[i].size() / 12);
        }
        std::memcpy(r + 0x28, g_kept.state, sizeof(g_kept.state));
    }

    static void hk_gate(uint8_t* a)
    {
        const bool replay = replayArena(a);
        if (!g_own || !(replay || trainingArena(a)))
        {
            if (g_show && replay) record(a + kOffMeter);
            else o_gate(a);
            return;
        }
        if (!replay) g_trainingAt = GetTickCount64();
        // Recorder: +0x28 = recording (0 while both players are neutral), +0x2C = frames recorded.
        const uint8_t* r = a + kOffMeter;
        const bool was = r[0x28] != 0;
        const int before = ue::rd<int>(r, 0x2C);
        record(a + kOffMeter);
        const bool now = r[0x28] != 0;
        ownmeter::step(a, now && (!was || ue::rd<int>(r, 0x2C) != before), !now);
    }

    // ---- objects and reflection (UE 5.6: UStruct +0x40 SuperStruct, +0x48 Children; UField +0x28 Next;
    // UStruct +0x58 PropertiesSize; FProperty +0x34 ElementSize, +0x44 Offset; UObject +0x20 Outer)
    static uint8_t* objectAt(int i)
    {
        auto chunks = ue::rd<uint8_t**>(ue::g_objArray, 0);
        uint8_t* chunk = chunks[i >> 16];
        return chunk ? *reinterpret_cast<uint8_t**>(chunk + (i & 0xFFFF) * 0x18) : nullptr;
    }

    // First object with this name (and class name, if given).
    static uint8_t* findObject(const char* name, const char* className = nullptr, const uint8_t* outer = nullptr)
    {
        if (!ue::g_objArray || !ue::g_namePool) return nullptr;
        const int num = ue::rd<int>(ue::g_objArray, 0x14);
        for (int i = 0; i < num; ++i)
        {
            uint8_t* o = objectAt(i);
            if (!o || !ue::nameIs(ue::rd<uint32_t>(o, 0x18), name)) continue;
            if (className)
            {
                auto cls = ue::rd<uint8_t*>(o, 0x10);
                if (!cls || !ue::nameIs(ue::rd<uint32_t>(cls, 0x18), className)) continue;
            }
            if (outer && ue::rd<uint8_t*>(o, 0x20) != outer) continue;
            return o;
        }
        return nullptr;
    }

    // First object whose class is called className, skipping class default objects (Default__...).
    static uint8_t* findInstance(const char* className, const uint8_t* outer = nullptr)
    {
        if (!ue::g_objArray || !ue::g_namePool) return nullptr;
        const int num = ue::rd<int>(ue::g_objArray, 0x14);
        for (int i = 0; i < num; ++i)
        {
            uint8_t* o = objectAt(i);
            if (!o) continue;
            auto cls = ue::rd<uint8_t*>(o, 0x10);
            if (!cls || !ue::nameIs(ue::rd<uint32_t>(cls, 0x18), className)) continue;
            if (ue::rd<uint32_t>(o, 0x8) & 0x10) continue; // RF_ClassDefaultObject
            if (outer && ue::rd<uint8_t*>(o, 0x20) != outer) continue;
            return o;
        }
        return nullptr;
    }

    // Still the same live object (its slot in the object array wasn't freed or reused by something else).
    static bool alive(uint8_t* o, int index, uint8_t* cls)
    {
        if (!o || index < 0 || index >= ue::rd<int>(ue::g_objArray, 0x14) || objectAt(index) != o) return false;
        return ue::rd<int>(o, 0xC) == index && ue::rd<uint8_t*>(o, 0x10) == cls;
    }

    static uint8_t* findFunction(uint8_t* cls, const char* name)
    {
        for (; cls; cls = ue::rd<uint8_t*>(cls, 0x40))
            for (auto f = ue::rd<uint8_t*>(cls, 0x48); f; f = ue::rd<uint8_t*>(f, 0x28))
                if (ue::nameIs(ue::rd<uint32_t>(f, 0x18), name)) return f;
        return nullptr;
    }

    // One UFunction call through ProcessEvent with a zeroed parameter block.
    struct Call
    {
        uint8_t* obj = nullptr;
        uint8_t* fn = nullptr;
        alignas(16) uint8_t parms[0x400]{};
        bool ok = false;

        Call(uint8_t* o, const char* name) : obj(o)
        {
            if (!o) return;
            fn = findFunction(ue::rd<uint8_t*>(o, 0x10), name);
            if (!fn) { logf("frame meter: function %s not found", name); return; }
            int size = 0;
            for (auto p = ue::rd<uint8_t*>(fn, 0x50); p; p = ue::rd<uint8_t*>(p, 0x18))
                size = (std::max)(size, ue::rd<int>(p, 0x44) + ue::rd<int>(p, 0x34));
            if (size > static_cast<int>(sizeof(parms))) { logf("frame meter: %s parameters too big (%d)", name, size); return; }
            ok = true;
        }
        // Parameter by name (nullptr if missing); size = expected ElementSize (0 = don't check).
        uint8_t* p(const char* name, int size = 0)
        {
            if (!ok) return nullptr;
            auto prop = ue::findProp(fn, name);
            if (!prop || (size && ue::rd<int>(prop, 0x34) != size))
            {
                logf("frame meter: parameter %s %s", name, prop ? "has an unexpected size" : "not found");
                ok = false;
                return nullptr;
            }
            return parms + ue::rd<int>(prop, 0x44);
        }
        int size(const char* name)
        {
            auto prop = ok ? ue::findProp(fn, name) : nullptr;
            return prop ? ue::rd<int>(prop, 0x34) : 0;
        }
        // Copy a parameter's bytes from another call's (shallow: nothing here is ever destroyed).
        bool copy(const char* name, Call& from, const char* fromName)
        {
            const int n = size(name);
            if (!n || n != from.size(fromName)) { logf("frame meter: %s / %s don't match", name, fromName); ok = false; return false; }
            std::memcpy(p(name), from.p(fromName), n);
            return true;
        }
        template <class T> Call& set(const char* name, T v)
        {
            if (auto q = p(name, sizeof(T))) std::memcpy(q, &v, sizeof(T));
            return *this;
        }
        Call& vec2(const char* name, double x, double y)
        {
            if (auto q = p(name, 16)) { std::memcpy(q, &x, 8); std::memcpy(q + 8, &y, 8); }
            return *this;
        }
        bool run()
        {
            if (!ok) return false;
            reinterpret_cast<PE_t>((*reinterpret_cast<void***>(obj))[kProcessEvent])(obj, fn, parms);
            return true;
        }
        template <class T> T ret()
        {
            T v{};
            if (auto q = p("ReturnValue", sizeof(T))) std::memcpy(&v, q, sizeof(T));
            return v;
        }
    };

    // ---- the meter of the current battle
    static struct
    {
        uint8_t* ctrl = nullptr; int ctrlIdx = -1; uint8_t* ctrlCls = nullptr;
        uint8_t* view = nullptr; int viewIdx = -1; uint8_t* viewCls = nullptr;
        uint8_t* world = nullptr;            // any actor of the battle level (world context)
        double vw = 0, vh = 0, dpi = 0;      // viewport the placement was computed for
        bool shown = false;
    } m;

    static uint8_t* cdo(const char* name)
    {
        // Class default objects of engine libraries live for the whole session: looked up once.
        struct Entry { const char* n; uint8_t* o; };
        static Entry cache[8]{};
        for (auto& e : cache)
        {
            if (e.n && strcmp(e.n, name) == 0) return e.o;
            if (!e.n)
            {
                e.o = findObject(name);
                if (e.o) e.n = name;
                return e.o;
            }
        }
        return findObject(name);
    }

    static uint8_t* loadWidgetClass(const char* className, const wchar_t* path_)
    {
        if (auto c = findObject(className, "WidgetBlueprintGeneratedClass")) return c;
        auto ksl = cdo("Default__KismetSystemLibrary");
        struct FStr { const wchar_t* data; int num, max; } path{path_, static_cast<int>(wcslen(path_) + 1),
                                                                static_cast<int>(wcslen(path_) + 1)};
        Call mk(ksl, "MakeSoftClassPath");
        mk.set("PathString", path);
        if (!mk.run()) return nullptr;
        Call conv(ksl, "Conv_SoftClassPathToSoftClassRef");          // FSoftClassPath -> TSoftClassPtr
        if (!conv.copy("SoftClassPath", mk, "ReturnValue") || !conv.run()) return nullptr;
        Call load(ksl, "LoadClassAsset_Blocking");
        if (!load.copy("AssetClass", conv, "ReturnValue") || !load.run()) return nullptr;
        auto cls = load.ret<uint8_t*>();
        logf("widget class %s %s", className, cls ? "loaded" : "NOT loaded");
        return cls;
    }

    // New widget of this class. World = any actor of the battle level.
    static uint8_t* newWidget(uint8_t* world, uint8_t* widgetClass)
    {
        Call pcCall(cdo("Default__GameplayStatics"), "GetPlayerController");
        pcCall.set("WorldContextObject", world).set<int>("PlayerIndex", 0);
        pcCall.run();
        Call mk(cdo("Default__WidgetBlueprintLibrary"), "Create");
        mk.set("WorldContextObject", world).set("WidgetType", widgetClass).set("OwningPlayer", pcCall.ret<uint8_t*>());
        return mk.run() ? mk.ret<uint8_t*>() : nullptr;
    }

    // The same, added to the viewport.
    static uint8_t* createWidget(uint8_t* world, uint8_t* widgetClass)
    {
        uint8_t* view = newWidget(world, widgetClass);
        if (!view) return nullptr;
        Call add(view, "AddToViewport");
        add.set<int>("ZOrder", 1).run();
        return view;
    }

    static void forget()
    {
        m.ctrl = m.view = m.world = m.ctrlCls = m.viewCls = nullptr;
        m.ctrlIdx = m.viewIdx = -1;
        m.vw = m.vh = m.dpi = 0;
        m.shown = false;
    }

    static bool fail(const char* why)
    {
        logf("frame meter: %s, frame meter disabled", why);
        g_failed = true;
        return false;
    }

    static bool create()
    {
        // World context: the replay UI controller placed in the battle level.
        uint8_t* world = findInstance("ReplayMode_Controller");
        if (!world) return false; // not loaded yet: try again next frame
        uint8_t* level = ue::rd<uint8_t*>(world, 0x20);

        auto ctrlClass = findObject("FrameMeter_Controller", "Class");
        if (!ctrlClass) return fail("AFrameMeter_Controller not found");
        if (ue::rd<int>(ctrlClass, 0x58) != kCtrlSize) return fail("AFrameMeter_Controller has another size (game updated?)");
        auto gs = cdo("Default__GameplayStatics");
        auto wbl = cdo("Default__WidgetBlueprintLibrary");
        if (!gs || !wbl || !cdo("Default__KismetSystemLibrary") || !cdo("Default__WidgetLayoutLibrary"))
            return fail("engine libraries not found");

        uint8_t* ctrl = findInstance("FrameMeter_Controller", level);
        if (!ctrl)
        {
            alignas(16) uint8_t xf[0x60]{}; // FTransform (doubles): rotation (0,0,0,1), translation 0, scale 1
            const double one = 1.0;
            std::memcpy(xf + 0x18, &one, 8);
            for (int i = 0; i < 3; ++i) std::memcpy(xf + 0x40 + i * 8, &one, 8);
            Call begin(gs, "BeginDeferredActorSpawnFromClass");
            begin.set("WorldContextObject", world).set("ActorClass", ctrlClass).set<uint8_t>("CollisionHandlingOverride", 1)
                 .set<uint8_t>("TransformScaleMethod", 1);
            if (auto t = begin.p("SpawnTransform", 0x60)) std::memcpy(t, xf, sizeof(xf));
            if (!begin.run() || !(ctrl = begin.ret<uint8_t*>())) return fail("spawning the controller failed");
            Call finish(gs, "FinishSpawningActor");
            finish.set("Actor", ctrl).set<uint8_t>("TransformScaleMethod", 1);
            if (auto t = finish.p("SpawnTransform", 0x60)) std::memcpy(t, xf, sizeof(xf));
            finish.run();
        }

        auto widgetClass = loadWidgetClass("WBP_04_03_01_FrameMeter_C", kWidgetPath);
        if (!widgetClass) return fail("widget class not available");
        uint8_t* view = createWidget(world, widgetClass);
        if (!view) return fail("creating the widget failed");

        alignas(16) uint8_t param[16]{};
        open(ctrl, view, param);      // the controller adopts the widget (as training does with its layout's meter)
        init(ctrl);                   // size its buffers from the widget
        reset(ctrl);                  // clear the widget's design-time cells
        ctrl[kCtrlMode] = kModeTraining;

        m.ctrl = ctrl; m.ctrlIdx = ue::rd<int>(ctrl, 0xC); m.ctrlCls = ue::rd<uint8_t*>(ctrl, 0x10);
        m.view = view; m.viewIdx = ue::rd<int>(view, 0xC); m.viewCls = ue::rd<uint8_t*>(view, 0x10);
        m.world = world;
        logf("frame meter: created (controller %p, widget %p)", static_cast<void*>(ctrl), static_cast<void*>(view));
        return true;
    }

    static bool viewport(uint8_t* world, double (&vs)[2], double& dpi)
    {
        auto wll = cdo("Default__WidgetLayoutLibrary");
        Call size(wll, "GetViewportSize");
        size.set("WorldContextObject", world);
        Call scale(wll, "GetViewportScale");
        scale.set("WorldContextObject", world);
        if (!size.run() || !scale.run()) return false;
        if (auto q = size.p("ReturnValue", 16)) std::memcpy(vs, q, 16);
        dpi = scale.ret<float>();
        return vs[0] > 0 && vs[1] > 0 && dpi > 0;
    }

    // Bottom-centred in the 2560x1440 layout, which is scaled to fit the window (as training's layout is).
    static void placeBottom(uint8_t* view, double w, double h, double bottomPad, const double (&vs)[2], double dpi)
    {
        const double fit = (std::min)(vs[0] / kDesignW, vs[1] / kDesignH);   // design pixel -> screen pixel
        const double bottom = (vs[1] - kDesignH * fit) / 2 + bottomPad * fit; // letterbox + layout padding
        Call(view, "SetAlignmentInViewport").vec2("Alignment", 0.5, 1.0).run();
        Call(view, "SetDesiredSizeInViewport").vec2("Size", w, h).run();
        Call(view, "SetPositionInViewport").vec2("Position", vs[0] / 2, vs[1] - bottom).set<uint8_t>("bRemoveDPIScale", 1).run();
        Call(view, "SetRenderTransformPivot").vec2("Pivot", 0.5, 1.0).run();
        Call(view, "SetRenderScale").vec2("Scale", fit / dpi, fit / dpi).run();
        logf("frame meter: placed for %.0fx%.0f (DPI scale %.3f, meter scale %.3f)", vs[0], vs[1], dpi, fit / dpi);
    }

    static void place()
    {
        double vs[2]{}, dpi = 0;
        if (!viewport(m.world, vs, dpi)) return;
        if (vs[0] == m.vw && vs[1] == m.vh && dpi == m.dpi) return;
        m.vw = vs[0]; m.vh = vs[1]; m.dpi = dpi;
        placeBottom(m.view, kMeterW, kMeterH, kBottomPad, vs, dpi);
    }

    static void tickInner(uint8_t* a)
    {
        if (!replayArena(a)) return;
        // Another replay loads a new level and the old objects are destroyed: drop them and make new ones.
        if (m.ctrl && (!alive(m.ctrl, m.ctrlIdx, m.ctrlCls) || !alive(m.view, m.viewIdx, m.viewCls))) forget();
        if (!g_show)
        {
            if (m.shown) { a[kOffShowMeter] = 0; m.shown = false; } // the controller collapses its widget
            return;
        }
        if (!m.ctrl && (g_failed || !create())) return;
        m.ctrl[kCtrlMode] = kModeTraining;
        a[kOffShowMeter] = 1;
        m.shown = true;
        place();
    }

    static void tickSafe(uint8_t* a)
    {
        __try { tickInner(a); }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            g_failed = true;
            forget();
            logf("frame meter: exception %08lX, frame meter disabled until the game restarts", GetExceptionCode());
        }
    }

    // Game thread, once per game tick (battle driver hook).
    static void tick(uint8_t* a)
    {
        if (g_ready && !g_failed && !g_own) tickSafe(a);
    }

    static void install(uintptr_t base)
    {
        auto one = [](const char* name, const char* ida) -> uintptr_t
        {
            auto h = sig::findAll(ida, 4);
            if (h.size() != 1) { logf("signature %s: %zu hits, frame meter disabled", name, h.size()); return 0; }
            return h[0];
        };
        // Recorder gate: game mode byte 3 or 0x14 -> lea rcx,[arena+798E0] ; jmp <record>
        const uintptr_t gate = one("FrameMeterGate", "40 53 48 83 EC 20 48 8B D9 E8 ?? ?? ?? ?? 48 8B 80 28 02 00 00 48 85 C0 74 ?? "
                                                     "0F B6 80 E0 01 00 00 3C 03 74 ?? 3C 14 75 ?? 48 8D 8B E0 98 07 00 48 83 C4 20 5B E9");
        const uintptr_t op = one("FrameMeterOpen", "40 55 53 57 48 8B EC 48 81 EC 80 00 00 00 48 8B FA 48 89 74 24 78 48 8B D9 48 8D 15 "
                                                   "?? ?? ?? ?? 48 8D 4D E0 49 8B F0 E8 ?? ?? ?? ?? 48 8B 4D E0 48 85 C9 74 ?? E8 ?? ?? ?? ?? "
                                                   "48 8B 06 48 89 45 D0 48 8B 46 08 48 89 45 D8 48 85 C0 74 ?? F0 FF 40 08 4C 8D 45 D0 "
                                                   "48 8B D7 48 8B CB E8 ?? ?? ?? ?? 48 83 BB 70 03 00 00 00");
        // Buffer init: ... call <count> ; test eax,eax ; js ; lea rcx,[rdi+410] ; mov edx,eax ; call ; mov byte [rdi+438],1
        const uintptr_t in = one("FrameMeterInit", "E8 ?? ?? ?? ?? 48 8B C8 E8 ?? ?? ?? ?? 85 C0 78 ?? 48 8D 8F 10 04 00 00 8B D0 "
                                                   "E8 ?? ?? ?? ?? C6 87 38 04 00 00 01");
        const uintptr_t rs = one("FrameMeterReset", "40 53 56 57 48 83 EC 60 48 8D 94 24 98 00 00 00 48 8B F9 E8 ?? ?? ?? ?? 48 8B C8 "
                                                    "E8 ?? ?? ?? ?? 33 F6 48 8B D8");
        // The controller's per-frame UI update: checks +0x438/+0x439 (through its interface at +0x380) and shows the
        // widget from the training settings at arena+0x899C3 (HUD) / +0x899C4 (frame meter). Only checked, not called.
        const uintptr_t ui = one("FrameMeterUiUpdate", "48 8B C4 57 48 81 EC 90 00 00 00 80 B9 B8 00 00 00 00 48 8B F9 0F 84 ?? ?? ?? ?? "
                                                       "48 89 58 10 48 89 68 18 48 89 70 20 40 32 F6 0F B6 81 B9 00 00 00 3C 03 74 ?? "
                                                       "3C 14 75 ?? E8 ?? ?? ?? ?? 40 38 B0 C3 99 08 00 74 ?? 40 38 B0 6A 9B 08 00 75 ?? "
                                                       "0F B6 B0 C4 99 08 00");
        if (!gate || !op || !in || !rs || !ui) return;
        static const uint8_t kInitStart[] = {0x40, 0x53, 0x56, 0x57, 0x48, 0x83, 0xEC, 0x20};
        const uintptr_t initFn = in - 0x139;
        if (std::memcmp(reinterpret_cast<void*>(initFn), kInitStart, sizeof(kInitStart)) != 0)
        {
            logf("frame meter: buffer init function not where expected, frame meter disabled");
            return;
        }
        record = reinterpret_cast<Rec_t>(sig::rip(gate + 0x35, 1, 5));
        g_gameData = reinterpret_cast<GameData_t>(sig::rip(gate + 9, 1, 5));
        open = reinterpret_cast<Open_t>(op);
        init = reinterpret_cast<Fn_t>(initFn);
        reset = reinterpret_cast<Fn_t>(rs);
        if (MH_CreateHook(reinterpret_cast<void*>(gate), reinterpret_cast<void*>(&hk_gate), reinterpret_cast<void**>(&o_gate)) != MH_OK ||
            MH_EnableHook(reinterpret_cast<void*>(gate)) != MH_OK)
        {
            logf("frame meter: gate hook failed, frame meter disabled");
            return;
        }
        g_ready = true;
        logf("frame meter ready (gate exe+%llX, record exe+%llX), %s", static_cast<unsigned long long>(gate - base),
             static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(record) - base), g_show ? "shown" : "hidden (F10 shows it)");
    }
}

// ------------------------------------------------------------------ training's attack data panel in replays
// The game's own panels (damage, total, max, startup, advantage, attack type), one per side. Build of 2026-12-17:
//   - Widget: WBP_20_00_AttackData (UBattleAttackDataWidget). Training's layout holds two of them; a replay has none,
//     so they are created here and placed where the training layout has them.
//   - Training's controller (exe+5EFADE0) reads the numbers from the battle every tick and passes each one to a setter of
//     the widget. The battle keeps those numbers in every game mode, so tick() does the same as that function.
//   - Damage rows: struct at BattlePlayer+0x820 of the player who was hit, so a side shows the other player's.
//   - Advantage: struct at BattlePlayer+0x8E0. +8 is set on the attacker at contact and cleared once both players can
//     act again; +0xC then holds the attacker's advantage.
//   - Startup: exe+53EAE50(out[8], player, -1) puts it in out[0]. +0x10 of the same struct is set while an attack
//     hasn't become active; the function may clear it, so it is put back to leave the battle untouched.
namespace numbers
{
    constexpr uint32_t kOffPending = 0x8E8, kOffAdvantage = 0x8EC, kOffStartup = 0x8F0; // BattlePlayer
    constexpr uint32_t kOffDamage = 0x820;     // BattlePlayer: damage taken (+0x18 hit, +0x1C total, +0x20 max, +0x5C type)
    constexpr uint32_t kOffSkip = 0x760;       // BattlePlayer flags: the panel isn't updated while bit 18 is set
    constexpr uint32_t kSkipBit = 1u << 18;
    constexpr int      kWidgetSize = 0x5A8;    // UBattleAttackDataWidget size the setters belong to
    constexpr double   kTop = 204;             // training layout: 204 design pixels below the top, against each side
    enum Row { kHit, kTotal, kMax, kStartup, kAdvantage, kType, kRows };
    // Before the first exchange. A new widget shows "0" and "--" for these; its setters would write the number.
    constexpr int kNoStartup = -1, kNoAdvantage = -999;
    static const wchar_t kWidgetPath[] =
        L"/Game/GameContent/UI/ArtWork/UMG/20_Battle/00_Battle_cmn/00_AttackData/_sub/WBP_20_00_AttackData.WBP_20_00_AttackData_C";

    using Startup_t = void* (*)(int* out, uint8_t* player, int index);
    using Set_t = void (*)(uint8_t* widget, int value);
    static Startup_t startupOf = nullptr;
    static Set_t setRow[kRows]{};
    static std::atomic<bool> g_on{true};       // [FrameMeter] Numbers
    static bool g_ready = false;               // signatures found, nothing failed so far

    static struct Panel
    {
        uint8_t* w = nullptr; int idx = -1; uint8_t* cls = nullptr;
        int drawn[kRows]{};
    } panel[2];
    static uint8_t* g_world = nullptr;
    static double g_vw = 0, g_vh = 0, g_dpi = 0; // viewport the placement was computed for
    static bool g_shown = false;
    static int  g_value[2][kRows]{};
    static int  g_seekTicks = 0;               // ticks the game has been seeking for

    static struct
    {
        uint8_t* player[2]{};
        int  frame = -1;
        bool startup[2]{};      // flags of the previous tick
        bool pending[2]{};
        bool wait = true;       // after a jump: ignore an exchange that was already under way
    } last;

    static void clear()
    {
        last.frame = -1;
        for (auto& v : g_value)
        {
            for (int& n : v) n = 0;
            v[kStartup] = kNoStartup;
            v[kAdvantage] = kNoAdvantage;
            v[kType] = -1; // blank
        }
    }

    static bool fail(const char* why)
    {
        logf("attack data: %s, panels disabled", why);
        g_ready = false;
        return false;
    }

    static bool create()
    {
        g_world = fmeter::findInstance("ReplayMode_Controller");
        if (!g_world) return false; // not loaded yet: try again next tick
        auto native = fmeter::findObject("BattleAttackDataWidget", "Class");
        if (!native) return fail("UBattleAttackDataWidget not found");
        if (ue::rd<int>(native, 0x58) != kWidgetSize) return fail("UBattleAttackDataWidget has another size (game updated?)");
        if (!fmeter::cdo("Default__GameplayStatics") || !fmeter::cdo("Default__WidgetBlueprintLibrary") ||
            !fmeter::cdo("Default__KismetSystemLibrary") || !fmeter::cdo("Default__WidgetLayoutLibrary"))
            return fail("engine libraries not found");
        auto cls = fmeter::loadWidgetClass("WBP_20_00_AttackData_C", kWidgetPath);
        if (!cls) return fail("widget class not available");
        for (int i = 0; i < 2; ++i)
        {
            auto w = fmeter::createWidget(g_world, cls);
            if (!w) return fail("creating the widget failed");
            panel[i].w = w;
            panel[i].idx = ue::rd<int>(w, 0xC);
            panel[i].cls = ue::rd<uint8_t*>(w, 0x10);
            for (int r = 0; r < kRows; ++r)
            {
                panel[i].drawn[r] = INT_MIN;                             // draw every row once
                *reinterpret_cast<int*>(w + 0x4F8 + r * 0x18) = INT_MIN; // the setters skip a value they already show
            }
            *reinterpret_cast<int*>(w + 0x4F8 + kStartup * 0x18) = kNoStartup;
            *reinterpret_cast<int*>(w + 0x4F8 + kAdvantage * 0x18) = kNoAdvantage;
        }
        g_vw = g_vh = g_dpi = 0;
        g_shown = true;
        logf("attack data: panels created (%p, %p)", static_cast<void*>(panel[0].w), static_cast<void*>(panel[1].w));
        return true;
    }

    static void place()
    {
        double vs[2]{}, dpi = 0;
        if (!fmeter::viewport(g_world, vs, dpi) || (vs[0] == g_vw && vs[1] == g_vh && dpi == g_dpi)) return;
        g_vw = vs[0]; g_vh = vs[1]; g_dpi = dpi;
        const double fit = (std::min)(vs[0] / fmeter::kDesignW, vs[1] / fmeter::kDesignH); // design pixel -> screen pixel
        const double left = (vs[0] - fmeter::kDesignW * fit) / 2, top = (vs[1] - fmeter::kDesignH * fit) / 2;
        for (int i = 0; i < 2; ++i)
        {
            auto w = panel[i].w;
            fmeter::Call(w, "SetAlignmentInViewport").vec2("Alignment", i, 0).run();
            fmeter::Call(w, "SetPositionInViewport").vec2("Position", i == 0 ? left : vs[0] - left, top + kTop * fit)
                .set<uint8_t>("bRemoveDPIScale", 1).run();
            fmeter::Call(w, "SetRenderTransformPivot").vec2("Pivot", i, 0).run();
            fmeter::Call(w, "SetRenderScale").vec2("Scale", fit / dpi, fit / dpi).run();
        }
        logf("attack data: placed for %.0fx%.0f (scale %.3f)", vs[0], vs[1], fit / dpi);
    }

    static void show(bool on)
    {
        if (on == g_shown) return;
        g_shown = on;
        for (auto& p : panel) fmeter::Call(p.w, "SetVisibility").set<uint8_t>("InVisibility", on ? 4 : 1).run(); // no hit test / collapsed
    }

    // Read the battle the way training's controller does.
    static void update(uint8_t* a)
    {
        uint8_t* p[2] = {cotw::player(a, 0), cotw::player(a, 1)};
        if (!p[0] || !p[1]) { clear(); return; }
        if (p[0] != last.player[0] || p[1] != last.player[1])
        {
            clear();
            last.player[0] = p[0];
            last.player[1] = p[1];
        }
        // During a round's intro the game runs the whole round once (seeking) and leaves the damage of that run in
        // the players. A skip or reload is over at once and keeps what is shown; blank the panels only if it lasts.
        if (a[seek::kSeeking])
        {
            if (++g_seekTicks > 30) clear();
            return;
        }
        g_seekTicks = 0;
        const int frame = seek::i32(a, seek::kBattleFrame);
        // The game never resets the max, so a round would start with the one of the last training session or match.
        if (frame <= 10)
            for (auto q : p)
                if (uint8_t* d = q + kOffDamage; !ue::rd<int>(d, 0x18) && !ue::rd<int>(d, 0x1C))
                    *reinterpret_cast<int*>(d + 0x20) = 0;
        for (auto q : p)
            if (*reinterpret_cast<const uint32_t*>(q + kOffSkip) & kSkipBit) return;

        for (int i = 0; i < 2; ++i)
        {
            const uint8_t* d = p[1 - i] + kOffDamage;
            g_value[i][kHit]   = ue::rd<int>(d, 0x18);
            g_value[i][kTotal] = ue::rd<int>(d, 0x1C);
            g_value[i][kMax]   = ue::rd<int>(d, 0x20);
            g_value[i][kType]  = ue::rd<int>(d, 0x5C);
        }

        // Reload, rewind or skip: the flags of the previous tick belong to another moment. Startup and advantage stay,
        // so the result of the last try can be read during the countdown.
        const bool jumped = last.frame < 0 || frame < last.frame || frame > last.frame + 30;
        last.frame = frame;

        bool pending[2]{};
        for (int i = 0; i < 2; ++i)
        {
            pending[i] = p[i][kOffPending] != 0;
            alignas(16) int out[8]{};
            const uint8_t saved = p[i][kOffStartup];
            startupOf(out, p[i], -1);
            const bool flag = p[i][kOffStartup] != 0;
            p[i][kOffStartup] = saved;
            if (!jumped && !flag && (last.startup[i] ? out[0] > 0 : out[0] == 1)) g_value[i][kStartup] = out[0];
            last.startup[i] = flag;
        }
        if (jumped) last.wait = true;
        if (!pending[0] && !pending[1])
        {
            if (!last.wait)
                for (int i = 0; i < 2; ++i)
                {
                    if (!last.pending[i]) continue;
                    const int adv = ue::rd<int>(p[i], kOffAdvantage);
                    g_value[i][kAdvantage] = adv;
                    g_value[1 - i][kAdvantage] = -adv;
                    break;
                }
            last.wait = false;
        }
        last.pending[0] = pending[0];
        last.pending[1] = pending[1];
    }

    static void tickInner(uint8_t* a)
    {
        if (!fmeter::replayArena(a)) { clear(); return; }
        update(a);
        // Another replay loads a new level and the old widgets are destroyed: drop them and make new ones.
        for (auto& p : panel)
            if (p.w && !fmeter::alive(p.w, p.idx, p.cls)) panel[0].w = panel[1].w = nullptr;
        const bool made = panel[0].w && panel[1].w;
        if (!fmeter::g_show || !g_on) { if (made) show(false); return; }
        if (!made && !create()) return;
        // Back to "nothing yet" (next round): only a new widget shows that.
        for (int i = 0; i < 2; ++i)
        {
            auto stale = [i](Row r, int none) { return g_value[i][r] == none && panel[i].drawn[r] != none && panel[i].drawn[r] != INT_MIN; };
            if (!stale(kStartup, kNoStartup) && !stale(kAdvantage, kNoAdvantage)) continue;
            for (auto& p : panel) { fmeter::Call(p.w, "RemoveFromParent").run(); p.w = nullptr; }
            return; // created again on the next tick
        }
        show(true);
        place();
        for (int i = 0; i < 2; ++i)
            for (int r = 0; r < kRows; ++r)
                if (panel[i].drawn[r] != g_value[i][r]) setRow[r](panel[i].w, panel[i].drawn[r] = g_value[i][r]);
    }

    // Game thread, once per game tick (battle driver hook).
    static void tick(uint8_t* a)
    {
        if (!g_ready) return;
        __try { tickInner(a); }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            g_ready = false;
            panel[0].w = panel[1].w = nullptr;
            logf("attack data: exception %08lX, panels disabled until the game restarts", GetExceptionCode());
        }
    }

    static void install(uintptr_t base)
    {
        auto one = [](const char* name, const char* ida) -> uintptr_t
        {
            auto h = sig::findAll(ida, 4);
            if (h.size() != 1) { logf("signature %s: %zu hits, attack data panels disabled", name, h.size()); return 0; }
            return h[0];
        };
        const uintptr_t fn = one("AttackStartup", "4C 8B DC 55 53 57 41 56 49 8D 6B C8 48 81 EC 18 01 00 00 48 8B 05 ?? ?? ?? ?? "
                                                  "48 33 C4 48 89 45 F0 48 89 4D 88 0F 57 C0");
        // Only checked: +0x8E8 = pending ; advantage = clamp(+0x8F8 - +0x8FC, 999)
        const uintptr_t adv = one("AttackAdvantage", "40 88 B7 E8 08 00 00 B9 E7 03 00 00 8B 87 F8 08 00 00 2B 87 FC 08 00 00");
        // The widget's setters: if (value == [this+4F8 + row*18]) return ; store it ; set the row's text
        const uintptr_t rows[kRows] = {
            one("SetDamage",      "48 89 5C 24 10 56 48 83 EC 40 8B DA 48 8B F1 3B 91 F8 04 00 00 0F 84"),
            one("SetTotalDamage", "48 89 5C 24 10 56 48 83 EC 40 8B DA 48 8B F1 3B 91 10 05 00 00 0F 84"),
            one("SetMaxDamage",   "48 89 5C 24 10 56 48 83 EC 40 8B DA 48 8B F1 3B 91 28 05 00 00 0F 84"),
            one("SetStartup",     "48 89 5C 24 10 56 48 83 EC 40 8B DA 48 8B F1 3B 91 40 05 00 00 0F 84"),
            one("SetAdvantage",   "48 8B C4 55 53 56 48 8B EC 48 81 EC 80 00 00 00 8B DA 48 8B F1 3B 91 58 05 00 00"),
            one("SetAttackType",  "48 89 5C 24 08 48 89 74 24 18 48 89 7C 24 20 55 48 8B EC 48 83 EC 50 44 8B 05 ?? ?? ?? ?? "
                                  "48 8B F1 65 48 8B 04 25 58 00 00 00 8B DA B9 ?? ?? ?? ?? 4A 8B 04 C0")};
        if (!fn || !adv) return;
        for (int r = 0; r < kRows; ++r)
        {
            if (!rows[r]) return;
            setRow[r] = reinterpret_cast<Set_t>(rows[r]);
        }
        startupOf = reinterpret_cast<Startup_t>(fn);
        clear();
        g_ready = true;
        logf("attack data panels ready (startup exe+%llX)", static_cast<unsigned long long>(fn - base));
    }
}

// ------------------------------------------------------------------ the mod's own frame meter
// Two rows of cells and a line of numbers per player, one exchange at a time, in replays (and so in takeovers) and in
// offline training. The logic is in frame_meter.h; here: what it is fed and how it is drawn. Build of 2026-12-17:
//   - Fed after every battle step from the game's recorder (arena+0x798E0): newest cell of each player, 12 bytes: +0
//     type bits, +4 frames of the current run. No new cell = a freeze both players share, or both neutral. The stun's
//     kind comes from the player's state (+0x1BC), the advantage from the game's own count (see namespace numbers).
//   - Drawn by the game itself: a bare UUserWidget whose tree is a canvas of images and text blocks, all made through
//     reflection. No drawing hook, and it shows in exclusive fullscreen too.
//   - Training has the game's meter in its layout: its controller only shows it while its mode byte is training's, so
//     that byte is changed while this one is up. The game's setting is left alone, and turns this one on and off.
namespace ownmeter
{
    using fmeter::Call;
    constexpr uint32_t kOffState = 0x1BC;        // BattlePlayer (checked by the MeterState signature)
    constexpr uint32_t kOffHud = 0x899C3, kOffHudOff = 0x89B6A; // arena: training's HUD setting / hidden for now (checked by MeterUiUpdate)
    constexpr uint8_t  kModeNone = 10;           // GAME_MODE_NONE
    // Layout in design pixels (2560x1440). 4/3 of whole pixels at 1080p, so the cells are even there too.
    constexpr double kPx = 4.0 / 3;
    constexpr double kW = 1308 * kPx, kH = 99 * kPx, kBottom = 112 * kPx;
    constexpr double kPitch = 16 * kPx, kCellW = 14 * kPx, kCellH = 19 * kPx, kLeft = 14 * kPx;
    constexpr double kRowY[2] = {28 * kPx, 52 * kPx}, kLineY[2] = {14 * kPx, 85 * kPx};
    constexpr double kMarkY[2] = {24 * kPx, 72 * kPx}, kMarkH = 3 * kPx, kSafeY[2] = {47 * kPx, 50 * kPx}, kSafeH = 2 * kPx;
    constexpr float  kLineFont = 17, kLabelFont = 13; // points: 4/3 pixels each

    static std::mutex g_lock;                    // the model: battle step / drawing
    static std::atomic<unsigned> g_parts{meter::kDefaultParts}; // [FrameMeter] Info
    static meter::Model g_model;
    static int  g_lastFrame = -1;
    static int  g_mismatches = 0;
    static meter::Model g_kept;                 // as it was at the save: what is played again is counted again
    static int  g_keptFrame = -1;
    static void keep()
    {
        const std::lock_guard<std::mutex> hold(g_lock);
        g_kept = g_model;
        g_keptFrame = g_lastFrame;
    }
    static void back()
    {
        const std::lock_guard<std::mutex> hold(g_lock);
        g_model.restore(g_kept);
        g_lastFrame = g_keptFrame;
    }

    // One engine setter, found once: UFunctions live for the whole session.
    struct Method
    {
        const char *cls, *name, *param; int size;
        uint8_t* fn = nullptr; int off = 0, ret = -1;
        bool find()
        {
            if (fn) return true;
            auto c = fmeter::findObject(cls, "Class");
            auto f = c ? fmeter::findFunction(c, name) : nullptr;
            auto p = f ? ue::findProp(f, param) : nullptr;
            if (!p || ue::rd<int>(p, 0x34) != size || ue::rd<int>(p, 0x44) + size > 0x80)
            {
                logf("frame meter: %s.%s not as expected", cls, name);
                return false;
            }
            off = ue::rd<int>(p, 0x44);
            if (auto r = ue::findProp(f, "ReturnValue")) ret = ue::rd<int>(r, 0x44);
            fn = f;
            return true;
        }
        uint8_t* call(uint8_t* obj, const void* value)
        {
            alignas(16) uint8_t parms[0x100]{};
            std::memcpy(parms + off, value, size);
            reinterpret_cast<fmeter::PE_t>((*reinterpret_cast<void***>(obj))[fmeter::kProcessEvent])(obj, fn, parms);
            return ret >= 0 && ret <= 0xF8 ? ue::rd<uint8_t*>(parms, ret) : nullptr;
        }
    };
    static Method mAdd{"CanvasPanel", "AddChildToCanvas", "Content", 8}, mPos{"CanvasPanelSlot", "SetPosition", "InPosition", 16},
        mSize{"CanvasPanelSlot", "SetSize", "InSize", 16}, mAlign{"CanvasPanelSlot", "SetAlignment", "InAlignment", 16},
        mAuto{"CanvasPanelSlot", "SetAutoSize", "InbAutoSize", 1}, mImage{"Image", "SetColorAndOpacity", "InColorAndOpacity", 16},
        mText{"TextBlock", "SetText", "InText", 16}, mTextColour{"TextBlock", "SetColorAndOpacity", "InColorAndOpacity", 0x14},
        mFont{"TextBlock", "SetFont", "InFontInfo", 0x60};

    static struct
    {
        uint8_t* world = nullptr; int worldIdx = -1; uint8_t* worldCls = nullptr;
        uint8_t* view = nullptr; int viewIdx = -1; uint8_t* viewCls = nullptr;
        uint8_t *cell[2][meter::kCells]{}, *mark[2][meter::kCells]{}, *safe[2][meter::kCells]{}, *label[2][meter::kCells]{}, *line[2]{};
        meter::Bar drawn;
        bool darkText[2][meter::kCells]{};
        std::string text[2];
        unsigned revision = 0, parts = 0;
        bool fresh = true;                       // nothing drawn on this widget yet
        bool shown = true;
        double vw = 0, vh = 0, dpi = 0;          // viewport the placement was computed for
    } u;
    static struct { uint8_t* o = nullptr; int idx = -1; uint8_t* cls = nullptr; } g_trainingMeter; // the game's own controller
    static int g_nextSearch = 0;                 // ticks until the battle level is searched again
    static std::map<std::string, std::array<uint8_t, 16>> g_texts; // every FText made: never freed, so made once each

    // ---- fed after each battle step
    static void stepInner(uint8_t* a, bool recorded, bool idle)
    {
        const std::lock_guard<std::mutex> hold(g_lock);
        // Seeking (reload, rewind, a round's intro) replays frames that aren't being played.
        const int frame = seek::i32(a, seek::kBattleFrame);
        if (a[seek::kSeeking] || g_lastFrame < 0 || frame < g_lastFrame || frame > g_lastFrame + 30)
        {
            g_model.jump();
            g_lastFrame = frame;
            if (a[seek::kSeeking]) return;
        }
        g_lastFrame = frame;
        if (!recorded && !idle) return;
        meter::Sample s[2];
        meter::GameAdvantage adv;
        for (int i = 0; i < 2; ++i)
        {
            const uint8_t* p = cotw::player(a, i);
            if (!p) return;
            adv.pending[i] = p[numbers::kOffPending] != 0;
            adv.value[i] = ue::rd<int>(p, numbers::kOffAdvantage);
            if (!recorded) continue;
            const uint8_t* cells = a + fmeter::kOffMeter + 8 + i * 0x10; // TArray: data, num, max
            const int num = ue::rd<int>(cells, 8);
            if (num <= 0) return;
            const uint8_t* c = ue::rd<uint8_t*>(cells, 0) + (num - 1) * 12;
            s[i].type = ue::rd<uint16_t>(c, 0);
            s[i].count = ue::rd<int>(c, 4);
            s[i].state = ue::rd<int>(p, kOffState);
            s[i].invul = c[2];
            hitbox::List boxes;
            hitbox::read(p, boxes);
            for (int b = 0; b < boxes.count; ++b)
                if (boxes.box[b].kind == hitbox::Kind::Special)
                    s[i].absorb |= boxes.box[b].type == 8 ? meter::kAbsorbCounter : boxes.box[b].type == 7 ? meter::kAbsorbGuardPoint :
                                   boxes.box[b].type == 5 || boxes.box[b].type == 6 ? meter::kAbsorbShots : 0;
        }
        const bool had = g_model.numbers(0).hasAdvantage;
        g_model.step(s[0], s[1], adv);
        int who = 0, counted = 0;
        if (!had && g_model.numbers(0).hasAdvantage && g_mismatches < 50 && g_model.counted(who, counted) &&
            counted != g_model.numbers(who).advantage)
        {
            ++g_mismatches;
            logf("frame meter: P%d's cells give an advantage of %+d, the game says %+d (battle frame %d)", who + 1, counted,
                 g_model.numbers(who).advantage, frame);
        }
    }

    static void step(uint8_t* a, bool recorded, bool idle)
    {
        __try { stepInner(a, recorded, idle); }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            fmeter::g_own = false;
            logf("frame meter: exception %08lX while reading the battle, using the game's meter", GetExceptionCode());
        }
    }

    // A hit is recorded one tick before the game says what stun it is, and the freeze that follows isn't recorded at all.
    // Without this the cell stayed blank until the freeze was over.
    static void nameContacts(uint8_t* a)
    {
        const std::lock_guard<std::mutex> hold(g_lock);
        for (int i = 0; i < 2; ++i)
            if (g_model.waiting(i))
                if (const uint8_t* p = cotw::player(a, i)) g_model.name(i, ue::rd<int>(p, kOffState));
    }

    // ---- drawing
    static bool fail(const char* why)
    {
        logf("frame meter: %s, using the game's meter", why);
        fmeter::g_own = false;
        return false;
    }

    static uint8_t* spawn(const char* cls, uint8_t* outer)
    {
        Call c(fmeter::cdo("Default__GameplayStatics"), "SpawnObject");
        c.set("ObjectClass", fmeter::findObject(cls, "Class")).set("Outer", outer);
        return c.run() ? c.ret<uint8_t*>() : nullptr;
    }

    // Pointer property of an object, by name.
    static uint8_t** pointerAt(uint8_t* obj, const char* cls, const char* name)
    {
        auto c = obj ? fmeter::findObject(cls, "Class") : nullptr;
        auto p = c ? ue::findProp(c, name) : nullptr;
        return p ? reinterpret_cast<uint8_t**>(obj + ue::rd<int>(p, 0x44)) : nullptr;
    }

    static void linear(meter::Rgb c, float (&out)[4], float alpha = 1)
    {
        const uint8_t v[3] = {c.r, c.g, c.b};
        for (int i = 0; i < 3; ++i)
        {
            const float x = v[i] / 255.0f;
            out[i] = x <= 0.04045f ? x / 12.92f : std::pow((x + 0.055f) / 1.055f, 2.4f);
        }
        out[3] = alpha;
    }
    static void paint(uint8_t* image, meter::Rgb c, float alpha = 1)
    {
        float v[4];
        linear(c, v, alpha);
        mImage.call(image, v);
    }
    static void textColour(uint8_t* text, meter::Rgb c)
    {
        float v[5]{}; // FSlateColor: colour, then the rule (0 = this colour)
        float rgba[4];
        linear(c, rgba);
        std::memcpy(v, rgba, sizeof(rgba));
        mTextColour.call(text, v);
    }
    static void setText(uint8_t* text, const std::string& s)
    {
        auto it = g_texts.find(s);
        if (it == g_texts.end())
        {
            std::wstring w(s.begin(), s.end());
            struct FStr { const wchar_t* data; int num, max; } str{w.c_str(), static_cast<int>(w.size() + 1), static_cast<int>(w.size() + 1)};
            Call c(fmeter::cdo("Default__KismetTextLibrary"), "Conv_StringToText");
            c.set("InString", str);
            if (!c.run() || c.size("ReturnValue") != 16) return;
            it = g_texts.emplace(s, c.ret<std::array<uint8_t, 16>>()).first;
        }
        mText.call(text, it->second.data());
    }

    // Child of the canvas at x, y. w = 0: as big as its content, with x, y being the point (ax, ay) of it.
    static bool put(uint8_t* canvas, uint8_t* child, double x, double y, double w, double h, double ax = 0, double ay = 0)
    {
        uint8_t* slot = child ? mAdd.call(canvas, &child) : nullptr;
        if (!slot) return false;
        const double pos[2] = {x, y}, size[2] = {w, h}, align[2] = {ax, ay};
        const uint8_t automatic = w == 0;
        mPos.call(slot, pos);
        if (automatic) mAuto.call(slot, &automatic);
        else mSize.call(slot, size);
        mAlign.call(slot, align);
        return true;
    }

    static uint8_t* newText(uint8_t* tree, float points, meter::Rgb colour)
    {
        uint8_t* t = spawn("TextBlock", tree);
        static int fontAt = -1, sizeAt = -1;
        if (fontAt < 0)
        {
            auto font = ue::findProp(fmeter::findObject("TextBlock", "Class"), "Font");
            auto info = fmeter::findObject("SlateFontInfo", "ScriptStruct");
            auto size = info ? ue::findProp(info, "Size") : nullptr;
            if (!font || !size || ue::rd<int>(font, 0x34) != 0x60 || ue::rd<int>(size, 0x44) > 0x5C) return nullptr;
            sizeAt = ue::rd<int>(size, 0x44);
            fontAt = ue::rd<int>(font, 0x44);
        }
        if (!t) return nullptr;
        alignas(16) uint8_t font[0x60];
        std::memcpy(font, t + fontAt, sizeof(font));
        std::memcpy(font + sizeAt, &points, 4);
        mFont.call(t, font);
        textColour(t, colour);
        return t;
    }

    static bool create(uint8_t* world)
    {
        for (auto m : {&mAdd, &mPos, &mSize, &mAlign, &mAuto, &mImage, &mText, &mTextColour, &mFont})
            if (!m->find()) return fail("the engine's widgets are not as expected");
        if (!fmeter::cdo("Default__GameplayStatics") || !fmeter::cdo("Default__WidgetBlueprintLibrary") ||
            !fmeter::cdo("Default__WidgetLayoutLibrary") || !fmeter::cdo("Default__KismetTextLibrary"))
            return fail("engine libraries not found");
        auto cls = fmeter::findObject("UserWidget", "Class");
        uint8_t* view = cls ? fmeter::newWidget(world, cls) : nullptr;
        if (!view) return fail("creating the widget failed");
        // Its tree has to be complete before the widget is first shown: that is when the engine builds it.
        auto tree = pointerAt(view, "UserWidget", "WidgetTree");
        if (tree && !*tree) *tree = spawn("WidgetTree", view);
        auto root = tree ? pointerAt(*tree, "WidgetTree", "RootWidget") : nullptr;
        if (!root || *root) return fail("the widget's tree is not as expected");
        uint8_t* canvas = spawn("CanvasPanel", *tree);
        if (!canvas) return fail("creating the canvas failed");
        *root = canvas;

        const meter::Rgb white{238, 240, 242}, names[2] = {{95, 215, 120}, {125, 175, 250}};
        uint8_t* card = spawn("Image", *tree);
        bool ok = put(canvas, card, 0, 0, kW, kH);
        if (ok) paint(card, {18, 21, 22}, 0.96f);
        for (int i = 0; i < 2 && ok; ++i)
        {
            for (int x = 0; x < meter::kCells && ok; ++x)
            {
                u.cell[i][x] = spawn("Image", *tree);
                ok = put(canvas, u.cell[i][x], kLeft + x * kPitch, kRowY[i], kCellW, kCellH);
                if (ok) paint(u.cell[i][x], meter::colour(meter::Kind::Free));
                // Thin lines along the row, the cells stay as they are: on the outside what the frame beats, between the
                // rows the protection from throws.
                u.mark[i][x] = spawn("Image", *tree);
                ok = ok && put(canvas, u.mark[i][x], kLeft + x * kPitch, kMarkY[i], kPitch, kMarkH);
                if (ok) paint(u.mark[i][x], meter::colour(meter::Mark::None), 0);
                u.safe[i][x] = spawn("Image", *tree);
                ok = ok && put(canvas, u.safe[i][x], kLeft + x * kPitch, kSafeY[i], kPitch, kSafeH);
                if (ok) paint(u.safe[i][x], meter::kThrowSafe, 0);
            }
        }
        for (int i = 0; i < 2 && ok; ++i) // after every cell: a number wider than its cell lies over the one before
        {
            for (int x = 0; x < meter::kCells && ok; ++x)
            {
                u.label[i][x] = newText(*tree, kLabelFont, white);
                u.darkText[i][x] = false;
                ok = put(canvas, u.label[i][x], kLeft + x * kPitch + kCellW - 1, kRowY[i] + kCellH / 2, 0, 0, 1, 0.5);
                if (ok) setText(u.label[i][x], "");
            }
            u.line[i] = newText(*tree, kLineFont, white);
            uint8_t* name = newText(*tree, kLineFont, names[i]);
            ok = ok && put(canvas, u.line[i], kLeft, kLineY[i], 0, 0, 0, 0.5) && put(canvas, name, kW - kLeft, kLineY[i], 0, 0, 1, 0.5);
            if (ok) setText(name, i == 0 ? "Player 1" : "Player 2");
        }
        if (!ok) return fail("filling the widget failed");

        Call add(view, "AddToViewport");
        add.set<int>("ZOrder", 1);
        if (!add.run()) return fail("showing the widget failed");
        Call(view, "SetVisibility").set<uint8_t>("InVisibility", 3).run(); // never takes the mouse
        u.view = view; u.viewIdx = ue::rd<int>(view, 0xC); u.viewCls = ue::rd<uint8_t*>(view, 0x10);
        u.world = world; u.worldIdx = ue::rd<int>(world, 0xC); u.worldCls = ue::rd<uint8_t*>(world, 0x10);
        u.drawn = {};
        u.text[0].clear();
        u.text[1].clear();
        u.fresh = u.shown = true;
        u.vw = u.vh = u.dpi = 0;
        logf("frame meter: created (widget %p)", static_cast<void*>(view));
        return true;
    }

    static void show(bool on)
    {
        if (!u.view || on == u.shown) return;
        u.shown = on;
        Call(u.view, "SetVisibility").set<uint8_t>("InVisibility", on ? 3 : 1).run();
    }

    static void place()
    {
        double vs[2]{}, dpi = 0;
        if (!fmeter::viewport(u.world, vs, dpi) || (vs[0] == u.vw && vs[1] == u.vh && dpi == u.dpi)) return;
        u.vw = vs[0]; u.vh = vs[1]; u.dpi = dpi;
        fmeter::placeBottom(u.view, kW, kH, kBottom, vs, dpi);
    }

    // Only what changed since the last frame.
    static void draw()
    {
        meter::Bar bar;
        std::string text[2];
        {
            const std::lock_guard<std::mutex> hold(g_lock);
            const unsigned parts = g_parts;
            if (!u.fresh && u.revision == g_model.revision() && u.parts == parts) return;
            u.revision = g_model.revision();
            u.parts = parts;
            bar = meter::layout(g_model.columns(), parts);
            const meter::Contact contact = meter::contactOf(g_model.columns());
            for (int i = 0; i < 2; ++i) text[i] = meter::line(g_model.numbers(i), contact, i, parts);
        }
        u.fresh = false;
        for (int i = 0; i < 2; ++i)
        {
            for (int x = 0; x < meter::kCells; ++x)
            {
                const meter::BarCell &now = bar.cell[i][x], &old = u.drawn.cell[i][x];
                if (now.kind != old.kind) paint(u.cell[i][x], meter::colour(now.kind));
                if (now.mark != old.mark) paint(u.mark[i][x], meter::colour(now.mark), now.mark == meter::Mark::None ? 0.0f : 1.0f);
                if (now.throwSafe != old.throwSafe) paint(u.safe[i][x], meter::kThrowSafe, now.throwSafe ? 1.0f : 0.0f);
                if (now.label && meter::darkLabel(now.kind) != u.darkText[i][x])
                {
                    u.darkText[i][x] = !u.darkText[i][x];
                    textColour(u.label[i][x], u.darkText[i][x] ? meter::Rgb{10, 14, 20} : meter::Rgb{238, 240, 242});
                }
                if (now.label != old.label) setText(u.label[i][x], now.label ? std::to_string(now.label) : std::string());
            }
            if (text[i] != u.text[i]) setText(u.line[i], u.text[i] = text[i]);
        }
        u.drawn = bar;
    }

    // Training: hide the game's own meter while this one is up, give it back otherwise.
    static void gameMeter(bool visible)
    {
        auto& t = g_trainingMeter;
        if (!t.o) return;
        if (!fmeter::alive(t.o, t.idx, t.cls)) { t.o = nullptr; return; }
        t.o[fmeter::kCtrlMode] = visible ? fmeter::kModeTraining : kModeNone;
    }

    // An actor of the battle level: the replay's controller, or training's frame meter controller.
    static uint8_t* findWorld(bool replay)
    {
        if (g_nextSearch > 0) { --g_nextSearch; return nullptr; }
        uint8_t* w = fmeter::findInstance(replay ? "ReplayMode_Controller" : "FrameMeter_Controller");
        if (!w) { g_nextSearch = 60; return nullptr; } // not loaded yet
        if (!replay)
        {
            if (ue::rd<int>(ue::rd<uint8_t*>(w, 0x10), 0x58) != fmeter::kCtrlSize)
            {
                fail("AFrameMeter_Controller has another size (game updated?)");
                return nullptr;
            }
            g_trainingMeter.o = w;
            g_trainingMeter.idx = ue::rd<int>(w, 0xC);
            g_trainingMeter.cls = ue::rd<uint8_t*>(w, 0x10);
        }
        return w;
    }

    static void tickInner(uint8_t* a)
    {
        // Another battle loads a new level and the old objects are destroyed.
        if (u.view && (!fmeter::alive(u.view, u.viewIdx, u.viewCls) || !fmeter::alive(u.world, u.worldIdx, u.worldCls)))
        {
            u.view = nullptr;
            const std::lock_guard<std::mutex> hold(g_lock);
            g_model.clear();
            g_lastFrame = -1;
        }
        const bool replay = fmeter::replayArena(a), training = !replay && fmeter::trainingArena(a);
        if (!replay && !training)
        {
            show(false);
            const std::lock_guard<std::mutex> hold(g_lock);
            if (g_lastFrame >= 0) g_model.clear();
            g_lastFrame = -1;
            return;
        }
        // In training the menu's own setting (and its HUD) counts too; the game hides its own meter by it.
        const bool on = replay || (a[kOffHud] && !a[kOffHudOff] && a[fmeter::kOffShowMeter]);
        const bool want = on && fmeter::g_show;
        uint8_t* world = on && (!u.view || (training && !g_trainingMeter.o)) ? findWorld(replay) : nullptr;
        if (training) gameMeter(false); // also while F10 hides this one
        if (want && !u.view && (!world || !create(world))) return;
        show(want);
        if (!want) return;
        nameContacts(a);
        place();
        draw();
    }

    // Game thread, once per game tick (battle driver hook).
    static void tick(uint8_t* a)
    {
        if (!fmeter::g_ready) return;
        __try
        {
            if (fmeter::g_own) { tickInner(a); if (fmeter::g_own) return; }
            if (g_trainingMeter.o || u.view) // it has just failed: back to the game's
            {
                gameMeter(true);
                show(false);
                g_trainingMeter.o = u.view = nullptr;
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            fmeter::g_own = false;
            u.view = nullptr;
            logf("frame meter: exception %08lX while drawing, using the game's meter", GetExceptionCode());
        }
    }

    // The layouts this reads must be the ones of the running build; if not, the game's meter is used.
    static void install()
    {
        if (!fmeter::g_ready || !fmeter::g_own) return;
        const std::pair<const char*, const char*> checks[] = {
            // recorder: ++[r13+2C] ; newest cell = [r13+8] + num*12 - 12
            {"MeterCells", "41 FF 45 2C 49 63 45 10 48 8D 0C 40 49 8B 45 08 66 83 7C 88 F4 00"},
            // type bits to cell types: 20 stun, 2 active, 80 shot, 40 parry, 8 recovery, 1 startup, 10 other
            {"MeterTypes", "A8 20 74 ?? C6 45 E0 05 EB ?? A8 02 74 ?? C6 45 E0 02 EB ?? 84 C0 79 ?? C6 45 E0 07 EB ?? A8 40 74 ?? "
                           "C6 45 E0 06 EB ?? A8 08 74 ?? C6 45 E0 03 EB ?? A8 01 74 ?? C6 45 E0 01"},
            // player state 20 or 21
            {"MeterState", "8B 81 BC 01 00 00 83 E8 20 83 F8 01 0F 96 C0 C3"},
            // +0x8E8 = pending ; advantage = clamp(+0x8F8 - +0x8FC, 999)
            {"MeterAdvantage", "40 88 B7 E8 08 00 00 B9 E7 03 00 00 8B 87 F8 08 00 00 2B 87 FC 08 00 00"}};
        for (const auto& c : checks)
        {
            const size_t hits = sig::findAll(c.second, 4).size();
            if (hits == 1) continue;
            logf("signature %s: %zu hits, using the game's frame meter", c.first, hits);
            fmeter::g_own = false;
            return;
        }
        logf("own frame meter ready (replays and offline training)");
    }
}

// ------------------------------------------------------------------ hitboxes
// The boxes of both fighters and their shots, drawn over the battle with the engine's own widgets (like the frame
// meter). Replays, takeovers and offline training only.
namespace boxes
{
    using fmeter::Call;
    using hitbox::Kind;
    // Arena: the lists of battle objects, one per category. Node: +0 next, +8 previous, +0x10 object.
    constexpr uint32_t kOffListCount = 0x79544, kOffLists = 0x79550;
    constexpr uint32_t kObjActive = 0x18;  // battle object: 1 = in play
    constexpr int      kListCopies = 8;    // invisible copies of the fighters, left standing where they were (shots are in 7)
    constexpr double   kScale = 10;        // battle units -> world units
    constexpr int      kPool = 40;

    static std::atomic<bool> g_show{false}; // [Hitboxes] Show, toggled with F4
    static bool g_ready = false;
    static bool g_log = false;              // [Hitboxes] Log=1: write what is read to the log (development)

    // The menu's settings (menu.h).
    static std::atomic<int> g_who{0}, g_fill{25}, g_line{2};
    static std::atomic<unsigned> g_groups{menu::kAllGroups};
    static std::atomic<bool> g_names{true};

    // How solid a box is at 25%: the ones that say the most stand out.
    static constexpr float kFill[static_cast<int>(Kind::Count)] = {0.04f, 0.06f, 0.06f, 0.20f, 0.22f, 0.30f, 0.30f, 0.32f};

    struct Label { uint8_t *text = nullptr, *slot = nullptr; std::string shown; double x = -1, y = -1; };
    constexpr float kNameFont = 15;        // points in the 2560x1440 layout, 4/3 pixels each
    constexpr double kNameLine = 23;       // pixels there

    struct Item { uint8_t* image[5]{}; uint8_t* slot[5]{}; int kind = -1; float fill = -1; long rect[4]{}; long edge = 0; bool on = false; };
    static struct
    {
        uint8_t* world = nullptr; int worldIdx = -1; uint8_t* worldCls = nullptr;
        uint8_t* view = nullptr; int viewIdx = -1; uint8_t* viewCls = nullptr;
        uint8_t* pc = nullptr;
        Item item[kPool];
        Label label[kPool];
        double dpi = 0;
        bool shown = true;
    } u;
    static int g_nextSearch = 0;
    static ownmeter::Method mShadowAt{"TextBlock", "SetShadowOffset", "InShadowOffset", 16},
        mShadow{"TextBlock", "SetShadowColorAndOpacity", "InShadowColorAndOpacity", 16};

    // GameplayStatics.ProjectWorldToScreen, found once.
    static struct
    {
        uint8_t* fn = nullptr; int player = -1, world = -1, screen = -1, ret = -1;
        bool find()
        {
            if (fn) return true;
            auto o = fmeter::cdo("Default__GameplayStatics");
            auto f = o ? fmeter::findFunction(ue::rd<uint8_t*>(o, 0x10), "ProjectWorldToScreen") : nullptr;
            if (!f) return false;
            auto at = [&](const char* name, int size)
            {
                auto p = ue::findProp(f, name);
                return p && ue::rd<int>(p, 0x34) == size ? ue::rd<int>(p, 0x44) : -1;
            };
            player = at("Player", 8); world = at("WorldPosition", 24); screen = at("ScreenPosition", 16); ret = at("ReturnValue", 1);
            if (player < 0 || world < 0 || screen < 0 || ret < 0 || (std::max)({player, world, screen, ret}) > 0xC0) return false;
            fn = f;
            return true;
        }
        bool operator()(double x, double z, double (&out)[2])
        {
            alignas(16) uint8_t parms[0x100]{};
            const double at[3] = {x, 0, z};
            std::memcpy(parms + player, &u.pc, 8);
            std::memcpy(parms + world, at, sizeof(at));
            auto o = fmeter::cdo("Default__GameplayStatics");
            reinterpret_cast<fmeter::PE_t>((*reinterpret_cast<void***>(o))[fmeter::kProcessEvent])(o, fn, parms);
            std::memcpy(out, parms + screen, sizeof(out));
            return parms[ret] != 0;
        }
    } g_project;

    static bool fail(const char* why)
    {
        logf("hitboxes: %s, hitboxes disabled", why);
        g_ready = false;
        return false;
    }

    static bool create(uint8_t* world)
    {
        using namespace ownmeter;
        for (auto m : {&mAdd, &mPos, &mSize, &mAlign, &mAuto, &mImage, &mText, &mTextColour, &mFont, &mShadowAt, &mShadow})
            if (!m->find()) return boxes::fail("the engine's widgets are not as expected");
        if (!g_project.find()) return boxes::fail("ProjectWorldToScreen is not as expected");
        auto cls = fmeter::findObject("UserWidget", "Class");
        uint8_t* view = cls ? fmeter::newWidget(world, cls) : nullptr;
        auto tree = view ? pointerAt(view, "UserWidget", "WidgetTree") : nullptr;
        if (tree && !*tree) *tree = spawn("WidgetTree", view);
        auto root = tree ? pointerAt(*tree, "WidgetTree", "RootWidget") : nullptr;
        uint8_t* canvas = root && !*root ? spawn("CanvasPanel", *tree) : nullptr;
        if (!canvas) return boxes::fail("creating the widget failed");
        *root = canvas;
        const double zero[2]{};
        for (auto& it : boxes::u.item)
        {
            it = {};
            for (int k = 0; k < 5; ++k)
            {
                it.image[k] = spawn("Image", *tree);
                it.slot[k] = it.image[k] ? mAdd.call(canvas, &it.image[k]) : nullptr;
                if (!it.slot[k]) return boxes::fail("filling the widget failed");
                mSize.call(it.slot[k], zero);
            }
        }
        const double shadowAt[2] = {2, 2};
        const float shadow[4] = {0, 0, 0, 1};
        const uint8_t automatic = 1;
        for (auto& l : boxes::u.label) // after every box: the names lie on top
        {
            l = {};
            l.text = newText(*tree, kNameFont, {235, 238, 242});
            l.slot = l.text ? mAdd.call(canvas, &l.text) : nullptr;
            if (!l.slot) return boxes::fail("filling the widget failed");
            mAuto.call(l.slot, &automatic);
            mShadowAt.call(l.text, shadowAt);
            mShadow.call(l.text, shadow);
            setText(l.text, "");
        }
        Call add(view, "AddToViewport");
        add.set<int>("ZOrder", 0);
        if (!add.run()) return boxes::fail("showing the widget failed");
        Call(view, "SetVisibility").set<uint8_t>("InVisibility", 3).run(); // never takes the mouse
        auto& w = boxes::u;
        w.view = view; w.viewIdx = ue::rd<int>(view, 0xC); w.viewCls = ue::rd<uint8_t*>(view, 0x10);
        w.world = world; w.worldIdx = ue::rd<int>(world, 0xC); w.worldCls = ue::rd<uint8_t*>(world, 0x10);
        w.shown = true;
        logf("hitboxes: created (widget %p)", static_cast<void*>(view));
        return true;
    }

    static void show(bool on)
    {
        if (!u.view || on == u.shown) return;
        u.shown = on;
        Call(u.view, "SetVisibility").set<uint8_t>("InVisibility", on ? 3 : 1).run();
    }

    // Screen pixels. Item: the fill, then the four edges.
    static void place(Item& it, int kind, const long (&r)[4], long edge)
    {
        using namespace ownmeter;
        const float fill = (std::min)(0.9f, kFill[kind] * g_fill / 25);
        if (it.kind != kind || it.fill != fill)
        {
            it.kind = kind;
            it.fill = fill;
            for (int k = 0; k < 5; ++k) paint(it.image[k], menu::colourOf(static_cast<Kind>(kind)), k ? 0.95f : fill);
        }
        if (it.on && it.edge == edge && std::memcmp(it.rect, r, sizeof(r)) == 0) return;
        std::memcpy(it.rect, r, sizeof(r));
        it.edge = edge;
        it.on = true;
        const long w = r[2] - r[0], h = r[3] - r[1];
        const long part[5][4] = {{r[0], r[1], w, h}, {r[0], r[1], w, edge}, {r[0], r[3] - edge, w, edge},
                                 {r[0], r[1] + edge, edge, h - 2 * edge}, {r[2] - edge, r[1] + edge, edge, h - 2 * edge}};
        for (int k = 0; k < 5; ++k)
        {
            const double pos[2] = {part[k][0] / boxes::u.dpi, part[k][1] / boxes::u.dpi};
            const double size[2] = {(std::max)(0L, part[k][2]) / boxes::u.dpi, (std::max)(0L, part[k][3]) / boxes::u.dpi};
            mPos.call(it.slot[k], pos);
            mSize.call(it.slot[k], size);
        }
    }

    // Width of a name in the layout's pixels, asked from the widget once.
    static double widthOf(Label& l, const std::string& name)
    {
        static std::map<std::string, double> widths;
        const auto it = widths.find(name);
        if (it != widths.end()) return it->second;
        ownmeter::setText(l.text, l.shown = name);
        Call(l.text, "ForceLayoutPrepass").run();
        Call size(l.text, "GetDesiredSize");
        double v[2]{};
        if (size.run())
            if (auto q = size.p("ReturnValue", 16)) std::memcpy(v, q, 16);
        if (!(v[0] > 0)) v[0] = name.size() * kNameFont * 0.75;
        return widths[name] = v[0];
    }

    // The names, each in its box. screen = viewport size.
    struct Named { long rect[4]; const char* name; int rank; };
    static void drawNames(const std::vector<Named>& boxes, const double (&screen)[2])
    {
        std::vector<boxlabels::Label> labels;
        for (size_t i = 0; i < boxes.size(); ++i)
        {
            boxlabels::Label l;
            l.x0 = boxes[i].rect[0]; l.y0 = boxes[i].rect[1]; l.x1 = boxes[i].rect[2]; l.y1 = boxes[i].rect[3];
            l.width = widthOf(u.label[i], boxes[i].name) * u.dpi;
            l.rank = boxes[i].rank;
            for (size_t k = 0; k <= i; ++k)
                if (std::strcmp(boxes[k].name, boxes[i].name) == 0) { l.text = static_cast<int>(k); break; }
            labels.push_back(l);
        }
        boxlabels::place(labels, kNameLine * u.dpi, screen[0], screen[1]);
        for (int i = 0; i < kPool; ++i)
        {
            Label& w = u.label[i];
            const bool on = i < static_cast<int>(labels.size()) && labels[i].shown;
            const std::string name = on ? boxes[i].name : "";
            if (name != w.shown) ownmeter::setText(w.text, w.shown = name);
            if (!on || (labels[i].x == w.x && labels[i].y == w.y)) continue;
            w.x = labels[i].x;
            w.y = labels[i].y;
            const double at[2] = {w.x / u.dpi, w.y / u.dpi};
            ownmeter::mPos.call(w.slot, at);
        }
    }

    static bool readObject(const uint8_t* obj, hitbox::List& out)
    {
        const int before = out.count;
        __try { hitbox::read(obj, out); return true; }
        __except (EXCEPTION_EXECUTE_HANDLER) { out.count = before; return false; }
    }

    static void logBoxes(uint8_t* a, const uint8_t* obj, int list, const hitbox::List& l, int from)
    {
        static std::map<std::string, int> seen;
        for (int i = from; i < l.count; ++i)
        {
            const auto& b = l.box[i];
            char t[160];
            snprintf(t, sizeof(t), "list %d vt %llX kind %d type %d flags %X", list,
                     static_cast<unsigned long long>(ue::rd<uintptr_t>(obj, 0) - reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr))),
                     static_cast<int>(b.kind), b.type, b.flags);
            if (seen[t]++ > 2) continue;
            logf("hitboxes: %s | frame %d action %d/%d pos %.2f %.2f off %.2f %.2f facing %d | %.2f..%.2f, %.2f..%.2f", t,
                 seek::i32(a, seek::kBattleFrame), ue::rd<int>(obj, hitbox::kAction), ue::rd<int>(obj, hitbox::kFrame),
                 ue::rd<float>(obj, hitbox::kPos), ue::rd<float>(obj, hitbox::kPos + 4), ue::rd<float>(obj, hitbox::kPosOffset),
                 ue::rd<float>(obj, hitbox::kPosOffset + 4), ue::rd<int>(obj, hitbox::kFacing), b.x0, b.x1, b.y0, b.y1);
        }
    }

    static void collect(uint8_t* a, hitbox::List& out)
    {
        const uint8_t* fighter[2] = {cotw::player(a, 0), cotw::player(a, 1)};
        for (int i = 0; i < 2; ++i)
        {
            const auto p = fighter[i];
            const int from = out.count;
            if (p) readObject(p, out);
            for (int k = from; k < out.count; ++k) out.box[k].who = static_cast<int8_t>(i);
            if (p && g_log) logBoxes(a, p, -1, out, from);
        }
        const int lists = (std::min)(ue::rd<int>(a, kOffListCount), 32);
        const auto heads = ue::rd<uint8_t**>(a, kOffLists);
        for (int i = 0; heads && i < lists; ++i)
        {
            if (i == kListCopies) continue;
            int guard = 0;
            for (uint8_t* n = heads[i]; n && guard < 256; n = ue::rd<uint8_t*>(n, 0), ++guard)
            {
                const auto obj = ue::rd<uint8_t*>(n, 0x10);
                if (!obj || obj == fighter[0] || obj == fighter[1] || ue::rd<int>(obj, kObjActive) != 1) continue;
                const int from = out.count;
                readObject(obj, out);
                if (g_log) logBoxes(a, obj, i, out, from);
            }
        }
    }

    static void draw(uint8_t* a)
    {
        double vs[2]{}, dpi = 0;
        if (!fmeter::viewport(u.world, vs, dpi)) return;
        if (dpi != u.dpi)
        {
            u.dpi = dpi;
            for (auto& it : u.item) it.on = false;
            for (auto& l : u.label) l.x = l.y = -1;
        }
        Call pc(fmeter::cdo("Default__GameplayStatics"), "GetPlayerController");
        pc.set("WorldContextObject", u.world).set<int>("PlayerIndex", 0);
        if (!pc.run() || !(u.pc = pc.ret<uint8_t*>())) return;

        hitbox::List list;
        collect(a, list);
        std::stable_sort(list.box, list.box + list.count, [](const hitbox::Box& x, const hitbox::Box& y) { return x.kind < y.kind; });
        const long edge = (std::max)(1L, std::lround(vs[1] * g_line / 1080));
        const int who = g_who;
        const unsigned groups = g_groups;
        std::vector<Named> named;
        int n = 0;
        for (int i = 0; i < list.count && n < kPool; ++i)
        {
            const auto& b = list.box[i];
            if ((who && b.who >= 0 && b.who != who - 1) || !(groups >> menu::groupOf(b.kind) & 1)) continue;
            double p[2]{}, q[2]{};
            if (!g_project(b.x0 * kScale, b.y1 * kScale, p) || !g_project(b.x1 * kScale, b.y0 * kScale, q)) continue;
            const long in = b.kind == Kind::Push ? edge : 0; // it is often the same as the throwable box: keep both visible
            const long r[4] = {std::lround((std::min)(p[0], q[0])) + in, std::lround((std::min)(p[1], q[1])) + in,
                               std::lround((std::max)(p[0], q[0])) - in, std::lround((std::max)(p[1], q[1])) - in};
            place(u.item[n++], static_cast<int>(b.kind), r, edge);
            if (g_names) named.push_back({{r[0], r[1], r[2], r[3]}, hitbox::nameOf(b), static_cast<int>(Kind::Count) - static_cast<int>(b.kind)});
        }
        drawNames(named, vs);
        const double zero[2]{};
        for (; n < kPool; ++n)
        {
            if (!u.item[n].on) continue;
            u.item[n].on = false;
            for (auto s : u.item[n].slot) ownmeter::mSize.call(s, zero);
        }
    }

    static void tickInner(uint8_t* a)
    {
        // Another battle loads a new level and the old objects are destroyed.
        if (u.view && (!fmeter::alive(u.view, u.viewIdx, u.viewCls) || !fmeter::alive(u.world, u.worldIdx, u.worldCls)))
            u.view = nullptr;
        const bool replay = a && fmeter::replayArena(a), training = a && !replay && fmeter::trainingArena(a);
        const bool want = g_show && (replay || training);
        if (want && !u.view)
        {
            if (g_nextSearch > 0) { --g_nextSearch; return; }
            uint8_t* w = fmeter::findInstance(replay ? "ReplayMode_Controller" : "FrameMeter_Controller");
            if (!w) { g_nextSearch = 60; return; } // not loaded yet
            if (!create(w)) return;
        }
        show(want);
        if (want) draw(a);
    }

    // Game thread, after each game tick.
    static void tick(uint8_t* a)
    {
        if (!g_ready) return;
        __try { tickInner(a); }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            g_ready = false;
            u.view = nullptr;
            logf("hitboxes: exception %08lX, hitboxes disabled until the game restarts", GetExceptionCode());
        }
    }

    // From any thread: F4 does something now.
    static bool usable() { return g_ready && (replayActive() || fmeter::trainingActive()); }

    // The game's own code must still read these structures the way hitboxes.h does.
    static void install()
    {
        if (!fmeter::g_ready) { logf("hitboxes disabled (they need the frame meter's hooks)"); return; }
        const std::pair<const char*, const char*> checks[] = {
            // attack record = [table+20] + id*2AE
            {"BoxRecord", "48 69 C0 AE 02 00 00 49 03 40 20 8B 08 39 0F"},
            // push box rectangle at +1C
            {"BoxPush", "41 0F 10 47 1C 0F 11 45 00 41 0F 10 4E 1C 0F 11 4D 10"},
            // attack box rectangle at +C
            {"BoxAttack", "48 8B 03 0F 10 40 0C 0F 11 85 20 02 00 00"},
            // hurtbox rectangle at +1C, flags at +C
            {"BoxHurt", "48 8B 07 0F 10 40 1C 0F 11 45 B0 F7 40 0C 00 00 08 00"},
            // position offset at +DC unless flag 80000
            {"BoxOffset", "F7 43 34 00 00 08 00 75 13 48 8B 53 20 48 81 C2 DC 00 00 00"},
            // battle objects: lists at arena+79550, node+10 = object, object+18 = 1
            {"ObjectLists", "48 8B 9D 50 95 07 00 48 8B 1C FB 48 85 DB 74 ?? 48 8B 4B 10 83 79 18 01"}};
        for (const auto& c : checks)
        {
            if (!sig::findAll(c.second, 1).empty()) continue;
            logf("signature %s: not found, hitboxes disabled", c.first);
            return;
        }
        g_ready = true;
        logf("hitboxes ready (F4, replays and offline training)");
    }
}

// ------------------------------------------------------------------ menu
// F2 in a replay or offline training: the battle is held (namespace freeze), the game doesn't get the input (isolating())
// and the overlay thread draws the menu over the game's window. Settings apply and are saved at once.
namespace menu
{
    static std::atomic<bool> g_open{false};
    static std::atomic<bool> g_live{false};      // V / L2 held: the menu is hidden and the held fight in view
    static std::atomic<ULONGLONG> g_changedAt{0};
    static std::mutex g_lock;                    // the rest: hotkeyThread / overlay thread
    static bool g_replay = false, g_keyboard = true;
    static int  g_tab = 0, g_row[kTabs] = {}, g_column = 0;
    static std::wstring g_note;
    enum class Wait { No, Release, Press, Done }; // for a new button: until all is released, for the press, until that is released
    static std::atomic<Wait> g_wait{Wait::No};
    static ULONGLONG g_waitUntil = 0;            // hotkeyThread only

    static Settings current()
    {
        Settings s;
        s.boxes = boxes::g_show;
        s.who = boxes::g_who;
        s.groups = boxes::g_groups;
        s.names = boxes::g_names;
        s.fill = boxes::g_fill;
        s.line = boxes::g_line;
        s.meter = fmeter::g_show;
        s.attackData = numbers::g_on;
        s.parts = ownmeter::g_parts;
        s.loop = g.autoRepeat;
        s.loopFrames = g_repeatFrames;
        s.waitMs = g_countdownMs;
        s.ko = !g_noKo;
        s.buttons = buttons::chosen();
        return s;
    }

    static void saveBoxes(const Settings& s, const wchar_t* ini)
    {
        auto put = [ini](const wchar_t* key, const std::string& v)
        { WritePrivateProfileStringW(L"Hitboxes", key, std::wstring(v.begin(), v.end()).c_str(), ini); };
        put(L"Show", s.boxes ? "1" : "0");
        put(L"Players", s.who == 1 ? "p1" : s.who == 2 ? "p2" : "both");
        put(L"Types", groupsText(s.groups));
        put(L"Names", s.names ? "1" : "0");
        put(L"Fill", std::to_string(s.fill));
        put(L"Line", std::to_string(s.line));
    }

    static void apply(const Settings& s, int tab)
    {
        boxes::g_show = s.boxes;
        boxes::g_who = s.who;
        boxes::g_groups = s.groups;
        boxes::g_names = s.names;
        boxes::g_fill = s.fill;
        boxes::g_line = s.line;
        fmeter::g_show = s.meter;
        numbers::g_on = s.attackData;
        ownmeter::g_parts = s.parts;
        g.autoRepeat = s.loop;
        g_repeatFrames = s.loopFrames;
        g_countdownMs = s.waitMs;
        g_noKo = !s.ko;
        buttons::choose(s.buttons);

        wchar_t ini[MAX_PATH], v[32];
        swprintf_s(ini, L"%sCotWReplayTakeover.ini", g_dir);
        if (tab == kHitboxes) saveBoxes(s, ini);
        else if (tab == kMeter)
        {
            const std::string info = partsText(s.parts);
            WritePrivateProfileStringW(L"FrameMeter", L"Show", s.meter ? L"1" : L"0", ini);
            WritePrivateProfileStringW(L"FrameMeter", L"Numbers", s.attackData ? L"1" : L"0", ini);
            WritePrivateProfileStringW(L"FrameMeter", L"Info", std::wstring(info.begin(), info.end()).c_str(), ini);
        }
        else
        {
            WritePrivateProfileStringW(L"AutoRepeat", L"StartOn", s.loop ? L"1" : L"0", ini);
            swprintf_s(v, L"%g", s.loopFrames / 60.0);
            WritePrivateProfileStringW(L"AutoRepeat", L"Seconds", v, ini);
            swprintf_s(v, L"%g", s.waitMs / 1000.0);
            WritePrivateProfileStringW(L"Countdown", L"Seconds", v, ini);
            WritePrivateProfileStringW(L"Takeover", L"NoKO", s.ko ? L"0" : L"1", ini);
            buttons::save(ini);
        }
        g_changedAt = GetTickCount64();
    }

    static View snapshot()
    {
        const std::lock_guard<std::mutex> hold(g_lock);
        return view(current(), g_tab, g_row[g_tab], g_replay, g_keyboard, g_note, g_column, buttons::now(), g_wait == Wait::Press, buttons::character);
    }

    // What is held, keyboard and pad together.
    enum Nav : unsigned { kUp = 1, kDown = 2, kLeft = 4, kRight = 8, kPick = 16, kBack_ = 32, kPrev = 64, kNext = 128, kReset = 256, kLiveView = 512 };
    static unsigned g_was = 0;                   // hotkeyThread only
    static ULONGLONG g_repeatAt = 0;

    static void open(bool replay, unsigned held)
    {
        {
            const std::lock_guard<std::mutex> hold(g_lock);
            g_replay = replay;
            if (g_tab >= tabCount(replay)) g_tab = 0;
            g_note.clear();
        }
        g_was = held;                            // what is held as it opens does nothing here
        g_wait = Wait::No;
        g_live = false;
        g_changedAt = GetTickCount64();
        g_open = true;
        logf("menu opened");
    }

    static void close(const char* why)
    {
        if (!g_open) return;
        g.holdIsolation = true;                  // before it closes: the game must not see this press
        g_open = g_live = false;
        logf("menu closed (%s)", why);
    }

    static bool waiting() { return g_open && g_wait != Wait::No; }

    // The new button for a Bind row, 0 = none pressed. On the controller the one furthest along wins on a stick.
    static int pressedPad(const XINPUT_GAMEPAD* pad)
    {
        if (!pad) return 0;
        for (int c = binds::kFirstPad; c < 26; ++c)
            if (layout::padKey(static_cast<uint8_t>(c), *pad)) return c;
        for (int c = binds::kStickUp; c <= binds::kLastPad; ++c)
            if (buttons::padHeld(c, *pad)) return c;
        return 0;
    }
    static int pressedKey()
    {
        for (int vk = 8; vk < 255; ++vk)
            if (buttons::down(vk) && !(vk >= VK_SHIFT && vk <= VK_MENU) && !(vk >= VK_LSHIFT && vk <= VK_RMENU))
                return vk | (buttons::down(VK_SHIFT) ? binds::kShift : 0);
        return 0;
    }
    // Why a button can't be taken, empty = it can.
    static std::wstring refusal(int action, bool keyboard, int code)
    {
        const auto l = layout::current();
        const std::wstring name = keyboard ? binds::keyName(code, buttons::character) : binds::padName(code);
        const int vk = code & 0xFF;
        if (keyboard ? binds::keyReserved(vk) : (binds::kFixed & binds::bit(code)) != 0) return name + L" always does something else here. Not changed.";
        const auto use = !l ? layout::Use::Free : keyboard ? layout::keyUse(*l, vk) : layout::useOf(*l, [code](uint8_t k) { return k == code; });
        if (use == layout::Use::Fight) return name + L" is a fight button in your Button Config. Not changed.";
        if (use == layout::Use::Shortcut) return name + L" is a shortcut in your Button Config (save, load or loop). Not changed.";
        const binds::Now n = buttons::now();
        for (const Entry& e : entries(kTakeover))
            if (e.item == Item::Bind && e.arg != action && (keyboard ? n.key[e.arg] : n.pad[e.arg]) == code)
                return name + L" is already \"" + e.label + L"\". Not changed.";
        return L"";
    }
    // hotkeyThread, instead of step() while waiting(). held = anything is pressed.
    static void capture(const XINPUT_GAMEPAD* pad, bool focused, bool held)
    {
        const ULONGLONG now = GetTickCount64();
        const std::lock_guard<std::mutex> hold(g_lock);
        const Entry& e = entries(g_tab)[g_row[g_tab]];
        const bool keyboard = g_column == 1;
        const auto finish = [&](const std::wstring& note)
        {
            g_note = note;
            g_wait = Wait::Done;
            g_changedAt = now;
        };
        if (g_wait == Wait::Done) // the press must not do anything else here
        {
            g_was = ~0u;
            if (!held) g_wait = Wait::No;
            return;
        }
        if (g_wait == Wait::Release)
        {
            if (held && now < g_waitUntil) return;
            g_wait = Wait::Press;
            g_waitUntil = now + 6000;
            g_note = (keyboard ? L"Press the key for \"" : L"Press the controller's button for \"") + std::wstring(e.label) + L"\", or wait to cancel.";
            return;
        }
        if (now >= g_waitUntil || !focused || buttons::down(VK_ESCAPE)) { finish(L"Not changed."); return; }
        const int code = keyboard ? pressedKey() : pressedPad(pad);
        if (!code) return;
        if (const std::wstring no = refusal(e.arg, keyboard, code); !no.empty()) { finish(no); return; }
        Settings s = current();
        (keyboard ? s.buttons.key : s.buttons.pad)[e.arg] = code;
        apply(s, g_tab);
        logf("takeover buttons: %s %d is now code %d", keyboard ? "key" : "pad", e.arg, code);
        finish(L"");
    }

    // hotkeyThread, while the menu is open.
    static void step(unsigned held, bool keyboard)
    {
        const ULONGLONG now = GetTickCount64();
        unsigned press = held & ~g_was;
        g_was = held;
        const bool live = (held & kLiveView) != 0;
        if (live || g_live) { g_live = live; return; }
        const unsigned vertical = held & (kUp | kDown);
        if (press & (kUp | kDown)) g_repeatAt = now + 350;
        else if (vertical && now >= g_repeatAt) { press |= vertical; g_repeatAt = now + 90; }
        if (!press) return;
        if (press & kBack_) { close("back"); return; }
        const std::lock_guard<std::mutex> hold(g_lock);
        g_keyboard = keyboard;
        g_note.clear();
        if (press & (kPrev | kNext))
        {
            const int n = tabCount(g_replay);
            g_tab = (g_tab + (press & kPrev ? n - 1 : 1)) % n;
            g_column = 0;
            return;
        }
        int& row = g_row[g_tab];
        if (press & (kUp | kDown)) row = moveRow(g_tab, row, press & kUp ? -1 : 1);
        else if (press & kReset)
        {
            Settings s = current();
            resetTab(s, g_tab);
            apply(s, g_tab);
            g_note = std::wstring(tabName(g_tab)) + L": defaults";
        }
        else if (press & (kPick | kLeft | kRight))
        {
            const Entry& e = entries(g_tab)[row];
            g_column = columnOf(e, g_column);
            if (!e.boxes.empty() && !(press & kPick)) // left and right go from box to box, Enter / A ticks
            {
                g_column = columnOf(e, g_column + (press & kLeft ? -1 : 1));
                return;
            }
            if (e.item == Item::Bind)
            {
                if (!(press & kPick)) { g_column = columnOf(e, g_column + (press & kLeft ? -1 : 1)); return; }
                g_wait = Wait::Release;
                g_waitUntil = now + 3000; // something that is never released (a drifting stick) must not hold this up
                return;
            }
            Settings s = current();
            menu::step(s, at(e, g_column), press & kLeft ? -1 : 1);
            apply(s, g_tab);
        }
    }
}

// ------------------------------------------------------------------ hook
using GetReplayKey_t = uint16_t (*)(void* rp, int idx);
static GetReplayKey_t o_GetReplayKey = nullptr;

// Called on the simulation thread for each replay-driven player every battle frame (idx 0 then 1).
static uint16_t hk_GetReplayKey(void* rp, int idx)
{
    g.lastHookTick = GetTickCount64();
    if (idx == 0) g.simTid = GetCurrentThreadId();
    if (!g.armed) return o_GetReplayKey(rp, idx);
    const auto a = cotw::arena();
    const int frame = a ? seek::i32(a, seek::kBattleFrame) : 0;
    if (g.play.paused() && g.past.knows(idx, frame)) // played before: the same again
    {
        const int k = g.past.key(idx, frame);
        return k == playback::History::kReplay ? o_GetReplayKey(rp, idx) : static_cast<uint16_t>(k);
    }
    const bool taken = g.takeover == idx;
    const uint16_t k = taken ? readLive(idx) : o_GetReplayKey(rp, idx);
    g.past.put(idx, frame, taken ? k : playback::History::kReplay);
    return k;
}

// ------------------------------------------------------------------ input isolation
// While a player is taken over, the game must not see the pad/keyboard (otherwise the same presses
// also drive the replay UI: pause, playback speed, rewind, ...).
static bool isolating()
{
    if (g.pauseMenu) return false; // the game's Pause Menu needs the input to be closed
    // countdownUntil (not countdownActive): it stays set until the freeze is actually released on the game
    // thread, so there's no gap between the timer running out and the first battle step (a held button would
    // otherwise reach the replay UI as a fresh press in that frame).
    return g.holdIsolation || g.exitUntil || menu::g_open ||
           (g.armed && (g.picking || (g.takeover >= 0 && (g.countdownUntil != 0 || g.play.paused() || GetTickCount64() - g.lastHookTick < 500))));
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
    if (msg == WM_KEYDOWN && (wp == VK_F6 || wp == VK_F9) && !(lp & (1 << 30)) && !menu::g_open) onStateKey(wp);
    if (msg == WM_TAKEOVER_STATE) { onStateKey(wp, lp); return 0; }
    // F10 (frame meter on/off) arrives as a system key: keep it from Windows' menu-key handling where it is used.
    if ((msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP) && wp == VK_F10 && (replayActive() || fmeter::trainingActive())) return 0;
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
            // Only our own hotkeys pass; key-ups always do, so nothing stays "held". Escape is blocked as well:
            // it would open the game's "close the replay?" question, which can't be answered while isolating.
            if (!(wp >= VK_F5 && wp <= VK_F11)) return 0;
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

// Start/F5: leave takeover. If somebody was taken over, the saved moment is reloaded first, so the replay goes on
// from there instead of playing its inputs against a battle that went another way.
constexpr ULONGLONG kExitTryMs = 1500, kExitRetryMs = 100;
static ULONGLONG g_exitNextTry = 0; // hotkeyThread only
static void leaveTakeover(const char* why)
{
    if (g.exitUntil || (!g.armed && g.takeover < 0)) return;
    g.holdIsolation = true; // first: the game must not see this press, or a direction that is still held
    logf("leaving takeover (%s)", why);
    if (g.played && g.snap.valid && g_hwnd && replayActive())
    {
        const ULONGLONG now = GetTickCount64();
        g.exitUntil = now + kExitTryMs;
        g_exitNextTry = now + kExitRetryMs;
        PostMessageW(g_hwnd, WM_TAKEOVER_STATE, VK_F5, 0);
    }
    else resetTakeover(why);
    popSound();
}

// Anything pressed on the pad (sticks and triggers too) or on the keyboard.
static bool anythingOnPad(const XINPUT_GAMEPAD& pad)
{
    if (pad.wButtons || pad.bLeftTrigger > 40 || pad.bRightTrigger > 40) return true;
    for (const int v : {pad.sThumbLX, pad.sThumbLY, pad.sThumbRX, pad.sThumbRY})
        if (v > 12000 || v < -12000) return true;
    return false;
}
static int firstHeldKey()
{
    for (int vk = VK_BACK; vk <= VK_RMENU; ++vk) // every keyboard key; mouse buttons come before
    {
        // Skip unassigned/reserved ranges, IME keys, Windows/Apps/Sleep, and toggle/system keys.
        if (vk == 0x0A || vk == 0x0B || vk == 0x0E || vk == 0x0F ||
            vk == VK_CAPITAL || vk == VK_KANA || vk == 0x16 || vk == VK_JUNJA ||
            vk == VK_FINAL || vk == VK_KANJI || vk == 0x1A ||
            (vk >= VK_CONVERT && vk <= VK_MODECHANGE) ||
            vk == VK_SNAPSHOT || (vk >= 0x3A && vk <= 0x40) ||
            (vk >= VK_LWIN && vk <= VK_SLEEP) ||
            (vk >= 0x88 && vk <= 0x9F))
            continue;
        if (GetAsyncKeyState(vk) & 0x8000) return vk;
    }
    return 0;
}
static bool anythingOnKeyboard() { return firstHeldKey() != 0; }
static bool anythingHeld(const XINPUT_GAMEPAD* pad) { return (pad && anythingOnPad(*pad)) || anythingOnKeyboard(); }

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
    g.played = true;
    startCountdown(why);
    g.pickSel = who;    // the menu remembers the last choice
    g.picking = false;  // after the countdown is set, so the freeze never lets a frame through
}

static DWORD WINAPI hotkeyThread(LPVOID)
{
    // F6/F9 are handled in hk_WndProc (they must run on the game thread).
    bool prev[6]{};
    const int keys[6] = {VK_F5, VK_F7, VK_F8, VK_F10, VK_F4, VK_F2};
    for (int tick = 0;; ++tick)
    {
        Sleep(8);
        if (tick % 125 == 0) hookWindowIfNeeded(); // ~1s: window can be recreated on mode changes
        const bool inReplay = replayActive();
        unsigned nav = 0;
        bool navKeyboard = false;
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
            if (inReplay && g_hwnd && !menu::g_open && !g.pauseMenu)
            {
                if (save && !prevSave) PostMessageW(g_hwnd, WM_TAKEOVER_STATE, VK_F6, 0);
                if (load && !prevLoad) PostMessageW(g_hwnd, WM_TAKEOVER_STATE, VK_F9, 0);
                if (rep && !prevRepeat)
                {
                    g.autoRepeat = !g.autoRepeat;
                    g.toastUntil = GetTickCount64() + 1500;
                    logf("auto-repeat %s (%d frames of control per rep)", g.autoRepeat ? "ON" : "OFF", g_repeatFrames.load());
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
            if (g.picking && inReplay && !g.pauseMenu)
            {
                if (vert && vert != prevVert) g.pickRow = (std::min)(2, (std::max)(0, g.pickRow + vert));
                else if (dir && dir != prevDir)
                {
                    if (g.pickRow == 0) g.pickSel = 1 - g.pickSel;
                    else if (g.pickRow == 1)
                    {
                        bool on = g.autoRepeat;
                        int frames = g_repeatFrames;
                        menu::stepLoop(on, frames, dir);
                        g_repeatFrames = frames;
                        g.autoRepeat = on;
                    }
                    else g_noKo = !g_noKo;
                }
                else if (ok && !prevOk) beginTakeover(g.pickSel, "menu");
                else if (back && !prevBack)
                {
                    g.holdIsolation = true; // before the menu goes: B/Esc would otherwise close the replay as well
                    g.picking = false;
                    logf("player-select menu closed (F7/F8 or Save Frame still work)");
                }
            }
            nav = (vert < 0 ? menu::kUp : vert > 0 ? menu::kDown : 0) | (dir < 0 ? menu::kLeft : dir > 0 ? menu::kRight : 0) |
                  (ok ? menu::kPick : 0) | (back ? menu::kBack_ : 0) |
                  ((btn & XINPUT_GAMEPAD_LEFT_SHOULDER) || key('Q') ? menu::kPrev : 0) |
                  ((btn & XINPUT_GAMEPAD_RIGHT_SHOULDER) || key('E') ? menu::kNext : 0) |
                  ((btn & XINPUT_GAMEPAD_BACK) || key('R') ? menu::kReset : 0) |
                  ((pad && pad->bLeftTrigger >= 100) || key('V') ? menu::kLiveView : 0);
            navKeyboard = key(VK_UP) || key(VK_DOWN) || key(VK_LEFT) || key(VK_RIGHT) || key(VK_RETURN) || key(VK_SPACE) || key(VK_ESCAPE) ||
                          key(VK_BACK) || key('Q') || key('E') || key('R');
            if (menu::g_open)
            {
                if (!inReplay && !fmeter::trainingActive()) menu::close("the battle ended");
                else if (menu::waiting()) menu::capture(pad, focused, anythingHeld(pad));
                else menu::step(nav, navKeyboard);
            }
            if (g.armed && focused) // the overlay names the buttons of what was used last
            {
                if (pad && anythingOnPad(*pad)) g.byPad = true;
                else if (g.byPad && anythingOnKeyboard()) g.byPad = false;
            }
            prevDir = dir;
            prevVert = vert;
            prevOk = ok;
            prevBack = back;

            // Start on the pad leaves takeover (like F5). Pad and keyboard stay hidden from the game until everything
            // has been released for a moment, so the Start press doesn't also open the game's pause menu and a
            // direction that is still held doesn't change the replay's speed.
            static bool prevStart = false;
            const bool start = (btn & XINPUT_GAMEPAD_START) != 0;
            if (start && !prevStart && !menu::g_open && !g.pauseMenu) leaveTakeover("Start");
            prevStart = start;

            // Pause and single frames while a player is taken over (namespace buttons). A held step repeats.
            {
                static bool prevPause = false, prevOn = false, prevBackOne = false;
                static ULONGLONG nextStep = 0;
                const binds::Now b = buttons::now();
                const auto held = [&](int action)
                { return focused && ((pad && buttons::padHeld(b.pad[action], *pad)) || buttons::keyHeld(b.key[action], b)); };
                const bool pause = held(binds::kPause), on = held(binds::kForward), backOne = held(binds::kBackOne) && !on;
                const bool can = inReplay && g.armed && g.takeover >= 0 && g.controlFrame >= 0 && !g.countdownUntil && !g.exitUntil &&
                                 !g.picking && !g.pauseMenu && !menu::g_open;
                const ULONGLONG t = GetTickCount64();
                const auto one = [&]
                {
                    if (!backOne) g.play.step();
                    else if (g.rewindTo < 0 && !g.backAsked.exchange(true)) PostMessageW(g_hwnd, WM_TAKEOVER_STATE, kFrameBack, 0);
                };
                if (can && ((pause && !prevPause) || (on && !prevOn) || (backOne && !prevBackOne)))
                {
                    if (!g.play.paused())
                    {
                        g.play.pause(true);
                        logf("takeover paused");
                    }
                    else if (pause && !prevPause)
                    {
                        g.lastHookTick = t; // keeps the input isolated until the first step (see isolating())
                        g.play.pause(false);
                        logf("takeover plays on");
                    }
                    else one();
                    nextStep = t + 350;
                }
                else if (can && (on || backOne) && g.play.paused() && t >= nextStep)
                {
                    one();
                    nextStep = t + 50;
                }
                prevPause = pause;
                prevOn = on;
                prevBackOne = backOne;
            }

            const ULONGLONG now = GetTickCount64(), exitUntil = g.exitUntil;
            if (exitUntil && now >= exitUntil) resetTakeover("left, the game refused the reload");
            else if (exitUntil && now >= g_exitNextTry)
            {
                g_exitNextTry = now + kExitRetryMs;
                PostMessageW(g_hwnd, WM_TAKEOVER_STATE, VK_F5, 0);
            }

            constexpr ULONGLONG kMaxHoldMs = 1000, kHoldLogMs = 500;
            static ULONGLONG holdStart = 0, heldAt = 0;
            static bool holdLogged = false;
            if (!g.holdIsolation || g.exitUntil)
            {
                holdStart = heldAt = now;
                holdLogged = false;
            }
            else
            {
                const bool padHeld = pad && anythingOnPad(*pad);
                const int vkHeld = focused ? firstHeldKey() : 0;
                const bool held = padHeld || vkHeld != 0;
                if (held)
                {
                    heldAt = now;
                    if (!holdLogged && now - holdStart >= kHoldLogMs)
                    {
                        holdLogged = true;
                        logf("input isolation still held after %llu ms (vk=0x%02X, pad=0x%04X, LT=%u, RT=%u)",
                             static_cast<unsigned long long>(now - holdStart), vkHeld,
                             pad ? pad->wButtons : 0, pad ? pad->bLeftTrigger : 0, pad ? pad->bRightTrigger : 0);
                    }
                }
                if (!held && now - heldAt >= 100)
                {
                    g.holdIsolation = false;
                    logf("input isolation released after %llu ms", static_cast<unsigned long long>(now - holdStart));
                }
                else if (now - holdStart >= kMaxHoldMs)
                {
                    g.holdIsolation = false;
                    logf("input isolation force-released after %llu ms timeout (vk=0x%02X, pad=0x%04X, LT=%u, RT=%u)",
                         static_cast<unsigned long long>(now - holdStart), vkHeld,
                         pad ? pad->wButtons : 0, pad ? pad->bLeftTrigger : 0, pad ? pad->bRightTrigger : 0);
                }
            }
        }

        // Auto-repeat: after g_repeatFrames of control, reload the saved state (which starts a new countdown).
        if (inReplay && !menu::g_open && g.autoRepeat && g.armed && g.takeover >= 0 && g.snap.valid && !countdownActive() && g_hwnd)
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
                    PostMessageW(g_hwnd, WM_TAKEOVER_STATE, VK_F9, kAutomatic);
                }
            }
        }

        for (int i = 0; i < 6; ++i)
        {
            const bool down = gameFocused() && (GetAsyncKeyState(keys[i]) & 0x8000);
            const bool pressed = down && !prev[i];
            prev[i] = down;
            if (!pressed || menu::waiting()) continue; // it may be the new button

            if (keys[i] == VK_F2)
            {
                if (menu::g_open) menu::close("F2");
                else if (g_freezeReady && (inReplay || fmeter::trainingActive()) && !g.picking && !g.exitUntil && !g.countdownUntil && !g.pauseMenu)
                    menu::open(inReplay, nav);
                continue;
            }
            if (menu::g_open || g.pauseMenu) continue; // the game's Pause Menu: nothing may start behind it
            if (keys[i] == VK_F5) // works even while paused
            {
                leaveTakeover("F5");
                continue;
            }
            const bool ownInTraining = fmeter::g_own && fmeter::trainingActive();
            if (keys[i] == VK_F10 && ((inReplay && !g.exitUntil) || ownInTraining))
            {
                fmeter::g_show = !fmeter::g_show;
                logf("frame meter and attack data %s", fmeter::g_show ? "shown" : "hidden");
                continue;
            }
            if (keys[i] == VK_F4)
            {
                if (!boxes::usable() || (GetAsyncKeyState(VK_MENU) & 0x8000)) continue; // Alt+F4 closes the game
                boxes::g_show = !boxes::g_show;
                logf("hitboxes %s", boxes::g_show ? "shown" : "hidden");
                continue;
            }
            if (!inReplay || g.exitUntil) continue;

            switch (keys[i])
            {
            case VK_F7:
            case VK_F8:
            {
                if (!g.armed) break;
                const int who = keys[i] == VK_F7 ? 0 : 1;
                if (g.takeover == who) // same key again: hand the player back to the replay
                {
                    g.holdIsolation = true;
                    g.takeover = -1;
                    cancelCountdown();
                    logf("released P%d (replay drives it again)", who + 1);
                    popSound();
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
namespace overlay { static void poke(); }

namespace freeze
{
    constexpr uint32_t kSkipCounter = 0x7A778;
    constexpr uint32_t kSkipLimit   = 0x7A77C;
    using Tick_t = void (*)(void* self);
    static Tick_t o_tick = nullptr;
    static bool g_frozen = false;

    // Play at 1x during takeover, whatever the replay UI's pause/speed was (nothing is restored afterwards).
    constexpr uint32_t kCatchUp = 0x7A768;          // extra steps per tick (fast speeds)
    // Step flags 0x208 = paused, see pause.h.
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
            PostMessageW(g_hwnd, WM_TAKEOVER_STATE, VK_F9, kAutomatic);
        }
    }

    // Replay pause switch: the battle step (exe+55A4200) skips the battle update while byte +0x58E of the object
    // returned by this getter is set; clearing it is the same as pressing play.
    using GetObj_t = uint8_t* (*)();
    static GetObj_t g_pauseOwner = nullptr;
    constexpr uint32_t kPausedByte = 0x58E;

    // Who paused? The game (exe+55C37C0) ORs the replay's pause byte with everything else that pauses it (the Pause Menu,
    // its dialogs) and raises 0x208 on the next tick. So 0x208 after a tick whose byte was 0 is a menu.
    static playback::Run g_run = playback::Run::Game; // what this tick does
    static bool g_byteWas = false;                    // the pause byte as the game saw it on the last tick
    static bool g_ours = false;                       // the byte is set for a paused takeover
    static playback::MenuWatch g_menuWatch;

    static void setPauseByte(bool on)
    {
        uint8_t* o = g_pauseOwner ? g_pauseOwner() : nullptr;
        if (!o) return;
        if (on)
        {
            // Cleared by somebody else: opening the Pause Menu does that. Leave it for a tick, so hk_fill can tell.
            const bool taken = g_ours && !o[kPausedByte];
            g_ours = !taken;
            if (!taken) o[kPausedByte] = 1;
            return;
        }
        if (o[kPausedByte] && !g_ours) logf("replay was paused: play resumed for takeover");
        o[kPausedByte] = 0;
        g_ours = false;
    }

    static bool byteOf(bool ours)
    {
        const uint8_t* o = g_pauseOwner ? g_pauseOwner() : nullptr;
        return o && o[kPausedByte] && g_ours == ours;
    }

    static void hk_fill(void* mgr, uint32_t* flags)
    {
        const bool mine = flags && mgr == g_battleMgr;
        uint8_t* o = mine && g_pauseOwner ? g_pauseOwner() : nullptr;
        const bool byte = o && o[kPausedByte];
        static bool asked = false;
        if (g_askMenu && !asked && byte && !g_ours)
        {
            asked = true;
            o[kPausedByte] = 0;
            o_fill(mgr, flags);
            o[kPausedByte] = 1;
            g_byteWas = false; // so the next tick's flags are the answer
            *flags |= playback::kStopBits;
            return;
        }
        o_fill(mgr, flags);
        if (!mine) return;
        const bool stopped = (*flags & playback::kStopBits) == playback::kStopBits;
        if (!replayActive()) g.pauseMenu = false;
        else if (!g_byteWas) g.pauseMenu = stopped; // else the flags say nothing new
        g_byteWas = byte;
        if (const WPARAM key = g_askMenu.exchange(0)) PostMessageW(g_hwnd, WM_TAKEOVER_STATE, key, kAnswered);
        asked = false;
        *flags = playback::flags(g.pauseMenu ? playback::Run::Game : g_run, *flags);
    }

    // Before the tick: play, hold or one frame.
    static void decide(uint8_t* a)
    {
        using playback::Run;
        const bool taken = a && forcePlay();
        // While the battle is held in another way (countdown, menus) a step has to wait for it.
        const bool waiting = taken && g.play.paused() && (menu::g_open || g.picking || countdownActive());
        const bool back = taken && g.play.paused() && g.rewindTo >= 0 && !g.pauseMenu;
        g_run = back ? Run::Step : waiting ? Run::Hold : g.play.next(taken, g.pauseMenu);
        if (g_run == Run::Game)
        {
            if (g_ours && !g.pauseMenu) setPauseByte(false); // left while paused: the replay plays on
            else if (g.pauseMenu) g_ours = false;            // the game's now
            return;
        }
        setPauseByte(g_run == Run::Hold);
    }

    // After the tick: nothing may move under the Pause Menu. A choice in it (Restart Round ...) does move the battle, and
    // what was taken over is then another moment.
    static void watchMenu(uint8_t* a)
    {
        using Event = playback::MenuWatch::Event;
        const int frame = a ? seek::i32(a, seek::kBattleFrame) : -1;
        switch (g_menuWatch.tick(g.pauseMenu, frame))
        {
        case Event::Opened:
            logf("Pause Menu open: battle held at frame %d", frame);
            break;
        case Event::Moved:
            logf("the battle moved under the Pause Menu: frame %d -> %d after %d ticks", g_menuWatch.frame(), frame, g_menuWatch.ticks());
            if (g.takeover >= 0 && !g.jumped) resetTakeover("the Pause Menu moved the replay");
            break;
        case Event::Closed:
            g_mutedKeys = 0xFFFF;
            g.lastHookTick = GetTickCount64();
            logf("Pause Menu closed after %d ticks: %s", g_menuWatch.ticks(), g_menuWatch.moved() ? "the battle moved" : "the battle stood still");
            break;
        case Event::None: break;
        }
        g.jumped = false;
    }

    // Everything drawn over the battle shows the frame that was just played, not the one before.
    static void drawAll(uint8_t* a)
    {
        ownmeter::tick(a);
        fmeter::tick(a);
        numbers::tick(a);
        boxes::tick(a);
    }

    static void applySpeed(uint8_t* a)
    {
        if (!a || !forcePlay()) return;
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

    // The game's battle sound manager. The battle asks for it for each sound and queues the sound there; other threads play
    // it a little later. While frames are played again there is none, or all hits since the save would be heard at once.
    using Sounds_t = void* (*)();
    static Sounds_t o_sounds = nullptr;
    static DWORD g_silent = 0;                      // the thread that plays frames again (0 = none)

    // Half of the callers use the manager without a look: only those that test it at once (mov reg,rax; test rax,rax; je)
    // can be told that there is none.
    static bool testsResult(const uint8_t* code)
    {
        if ((code[0] == 0x48 || code[0] == 0x4C) && code[1] == 0x8B && (code[2] & 0xC7) == 0xC0) code += 3;
        return code[0] == 0x48 && code[1] == 0x85 && code[2] == 0xC0 && (code[3] == 0x74 || (code[3] == 0x0F && code[4] == 0x84));
    }
    static void* hk_sounds()
    {
        if (g_silent && g_silent == GetCurrentThreadId() && testsResult(static_cast<const uint8_t*>(_ReturnAddress()))) return nullptr;
        return o_sounds();
    }

    // The screen's animations. With low health the life bar stops and starts the same endless one on every battle frame. An
    // animation that is started and stopped before it was drawn once stays in the engine's list as stopped, and from then on
    // every start adds another one that never ends: the game gets slower for good. Normal play has one frame per picture, but
    // going back, reloads and the replay's own skips have more. So in replays, from one tick to the next, an endless animation
    // starts at most once, and a stop for it waits until the next tick.
    // UserWidget +0x278 = its animations (0x110 each: +0 which one, +0x10 the same 16 bytes as the handle a start gives:
    // the widget as a weak pointer, place in the list, serial number).
    struct Started { uint8_t* widget; void* anim; float from; int mode; float speed; uint8_t restore; bool stopped; uint8_t handle[16]; };
    static DWORD g_animThread = 0;                  // the game thread while a replay is on (0 = not in a replay)
    static std::vector<Started> g_started;
    using PlayAnim_t = void* (*)(void*, void*, void*, float, int, int, float, uint8_t);
    using StopAnim_t = void* (*)(void*);
    static PlayAnim_t o_playAnim = nullptr;
    static StopAnim_t o_stopAnim = nullptr;
    static void* hk_playAnim(void* widget, void* handle, void* anim, float from, int loops, int mode, float speed, uint8_t restore)
    {
        const bool mine = g_animThread && g_animThread == GetCurrentThreadId() && loops == 0; // 0 = endless; others end by themselves
        if (mine)
            for (auto& s : g_started)
                if (s.widget == widget && s.anim == anim && s.from == from && s.mode == mode && s.speed == speed && s.restore == restore)
                {
                    s.stopped = false;
                    std::memcpy(handle, s.handle, sizeof(s.handle));
                    return handle;
                }
        void* r = o_playAnim(widget, handle, anim, from, loops, mode, speed, restore);
        if (mine)
        {
            Started s{static_cast<uint8_t*>(widget), anim, from, mode, speed, restore, false, {}};
            std::memcpy(s.handle, handle, sizeof(s.handle));
            g_started.push_back(s);
        }
        return r;
    }
    static void* hk_stopAnim(void* state)
    {
        bool later = false;
        if (g_animThread && g_animThread == GetCurrentThreadId())
            for (auto& s : g_started)
                if (s.anim == *static_cast<void**>(state) && std::memcmp(static_cast<uint8_t*>(state) + 0x10, s.handle, 8) == 0)
                    s.stopped = later = true;
        return later ? nullptr : o_stopAnim(state);
    }
    // Start of a tick: what was started before it has been drawn by now.
    static void nextPicture(bool replay)
    {
        g_animThread = 0;
        for (const auto& s : g_started)
        {
            if (!s.stopped) continue;
            const int at = ue::rd<int>(s.handle, 8);
            uint8_t* list = ue::rd<uint8_t*>(s.widget, 0x278);
            if (!list || at < 0 || at >= ue::rd<int>(s.widget, 0x280)) continue;
            uint8_t* state = list + at * size_t{0x110};
            if (ue::rd<void*>(state, 0) == s.anim && std::memcmp(state + 0x10, s.handle, sizeof(s.handle)) == 0) o_stopAnim(state);
        }
        g_started.clear();
        if (replay) g_animThread = GetCurrentThreadId();
    }

    static void hk_tick(void* self)
    {
        auto a = cotw::arena();
        nextPicture(a && fmeter::replayArena(a));
        if (self) g_battleMgr = *reinterpret_cast<void**>(static_cast<uint8_t*>(self) + 0x10);
        applyNoKo(a);
        watchRoundEnd(a);
        if (a && awayFromSave(a) && !g.returnAsked.exchange(true)) PostMessageW(g_hwnd, WM_TAKEOVER_STATE, kToSave, 0);
        decide(a);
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
                drawAll(a);
                watchMenu(a);
                return;
            }
            g.settleFrame = -1;
            g.countdownUntil = GetTickCount64() + g_countdownMs; // full countdown from the moment it's visible
        }
        // Frozen during the countdown, and while the player-select menu or the mod's menu is open.
        const bool held = menu::g_open && a && (fmeter::replayArena(a) || fmeter::trainingArena(a));
        if (held && fmeter::trainingArena(a)) fmeter::g_trainingAt = GetTickCount64(); // held, not over
        const bool want = held || (a && g.armed && (g.picking || (g.takeover >= 0 && countdownActive())));
        if (want)
            seek::i32(a, kSkipCounter) = -1000000;
        else if (g_frozen)
        {
            if (a) seek::i32(a, kSkipCounter) = seek::i32(a, kSkipLimit); // step right away
            const bool handed = g.takeover >= 0 && (g.countdownUntil || g.controlFrame < 0); // else the menu was open during a takeover
            if (g.countdownUntil && handed) g.goUntil = GetTickCount64() + 700;
            if (a && handed) g.controlFrame = seek::i32(a, seek::kBattleFrame);
            g.lastHookTick = GetTickCount64(); // keeps input isolation on until the first step (see isolating())
            g.countdownUntil = 0;
            if (handed)
            {
                logf("countdown over, control handed to P%d", g.takeover + 1);
                if (a) logOptions(a);
            }
            else logf("battle resumed");
        }
        g_frozen = want;
        // One frame back: from the save to that frame within this tick.
        const int to = g.rewindTo;
        const bool back = a && to >= 0 && g_run == playback::Run::Step;
        if (back)
            if (const int before = to - 1 - seek::i32(a, seek::kBattleFrame); before > 0) // all but the one that will be on screen
            {
                g_silent = GetCurrentThreadId();
                a[seek::kAgain] = a[seek::kAgain2] = 1;
                seek::i32(a, kCatchUp) = before - 1;
                o_tick(self);
                seek::i32(a, kCatchUp) = 0;
                a[seek::kAgain] = a[seek::kAgain2] = 0;
                g_silent = 0;
            }
        o_tick(self);
        if (back)
        {
            if (seek::i32(a, seek::kBattleFrame) != to) logf("one frame back: at %d instead of %d", seek::i32(a, seek::kBattleFrame), to);
            g.rewindTo = -1;
        }
        a = cotw::arena();
        drawAll(a);
        watchMenu(a);
        overlay::poke();
    }
}

static bool replayPauseByte() { return freeze::byteOf(false); }

// ------------------------------------------------------------------ countdown overlay
// A click-through, topmost, layered window that follows the game window (no renderer hook needed).
// Shows "P1  READY  1.4" while the battle is frozen, then "GO!". Not visible in exclusive fullscreen.
namespace overlay
{
    constexpr COLORREF kKey = RGB(255, 0, 255); // transparent color
    static menu::StatusPainter g_painter;
    static status::Bar g_bar;                    // what the window shows: the box if g_boxed, else the bar
    static status::Box g_box;
    static bool g_boxed = false;
    static int  g_height = 0;                    // the game picture's
    static std::atomic<HWND> g_window{nullptr};
    static std::atomic<bool> g_poked{false};     // one request at a time
    constexpr UINT WM_POKE = WM_APP + 1;

    // Game thread, after each battle tick: show the new time left now instead of at the next timer tick.
    static void poke()
    {
        if (!g.armed || g.takeover < 0 || !g_window || g_poked.exchange(true)) return;
        PostMessageW(g_window, WM_POKE, 0, 0);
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

            if (g_boxed) g_painter.box(mem, g_height, g_box, true);
            else g_painter.bar(mem, g_height, g_bar, true);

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

    // What there is to say now.
    static status::Bar barNow()
    {
        using Kind = status::Bar::Kind;
        status::Bar b;
        const ULONGLONG now = GetTickCount64(), until = g.countdownUntil;
        const int who = g.takeover;
        if (now < g.toastUntil)
        {
            b.kind = Kind::Switched;
            b.on = g.autoRepeat;
            return b;
        }
        if (!g.armed || who < 0) return b;
        b.player = who;
        const auto a = cotw::arena();
        if (until && now < until)
        {
            b.kind = Kind::Ready;
            b.tenths = status::tenths(static_cast<long long>(until - now));
        }
        else if (now < g.goUntil) b.kind = Kind::Go;
        else if (g.play.paused() && a)
        {
            const int to = g.rewindTo, first = g.past.first(); // on the way back the battle is somewhere before the frame it goes to
            b.kind = Kind::Paused;
            b.at = (std::max)(0, (to >= 0 ? to : seek::i32(a, seek::kBattleFrame)) - first);
            b.newest = (std::max)(b.at, g.past.end() - first);
            b.keyboard = !g.byPad;
            b.buttons = buttons::now();
        }
        else if (g.autoRepeat && g.controlFrame >= 0 && a)
        {
            b.kind = Kind::Loop;
            b.loopFrames = g_repeatFrames;
            b.tenths = status::frameTenths(g_repeatFrames - (seek::i32(a, seek::kBattleFrame) - g.controlFrame));
        }
        return b;
    }

    static void tick(HWND w)
    {
        const bool boxed = g.picking;
        status::Bar bar;
        status::Box box;
        if (!boxed) bar = barNow();
        else
        {
            box.row = g.pickRow;
            box.player = g.pickSel;
            box.loopFrames = g.autoRepeat ? g_repeatFrames.load() : 0;
            box.ko = !g_noKo;
            box.keyboard = !g.byPad;
        }
        // Under the F2 menu there is nothing to see: two windows that both want to be on top would take turns.
        const bool covered = menu::g_open && !menu::g_live;
        const bool show = (boxed || bar.kind != status::Bar::Kind::None) && !covered && g_hwnd && IsWindow(g_hwnd) && !IsIconic(g_hwnd) &&
                          GetForegroundWindow() == g_hwnd;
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

        const bool changed = boxed != g_boxed || ch != g_height || (boxed ? !(box == g_box) : !(bar == g_bar));
        g_boxed = boxed;
        g_height = ch;
        g_bar = bar;
        g_box = box;
        HDC dc = GetDC(w);
        const SIZE size = boxed ? g_painter.box(dc, ch, box, false) : g_painter.bar(dc, ch, bar, false);
        ReleaseDC(w, dc);
        const int u = (std::max)(12, ch / 50); // the bar just below the round timer, the box where Ignis has its own
        const RECT want{tl.x + (cw - size.cx) / 2, tl.y + ch * g_overlayYPercent / 100 + (boxed ? u * 4 : u * 13 / 10), size.cx, size.cy};
        static RECT is{};
        static ULONGLONG raised = 0;
        const ULONGLONG now = GetTickCount64();
        if (!EqualRect(&want, &is) || !IsWindowVisible(w) || now - raised >= 250) // now and then: another window may have come on top
        {
            SetWindowPos(w, HWND_TOPMOST, want.left, want.top, want.right, want.bottom, SWP_NOACTIVATE | SWP_SHOWWINDOW);
            is = want;
            raised = now;
        }
        if (!changed) return;
        InvalidateRect(w, nullptr, FALSE);
        UpdateWindow(w);
    }

    // ---- the menu (F2): a window of its own over the whole game window
    static HWND g_menu = nullptr;
    static struct { HBITMAP bmp = nullptr; int w = 0, h = 0; bool ok = false; ULONGLONG at = 0; } g_preview;

    // The game's own picture, without the windows over it.
    static void takePreview(int w, int h)
    {
        HDC screen = GetDC(nullptr);
        if (!g_preview.bmp || w != g_preview.w || h != g_preview.h)
        {
            if (g_preview.bmp) DeleteObject(g_preview.bmp);
            g_preview.bmp = CreateCompatibleBitmap(screen, w, h);
            g_preview.w = w;
            g_preview.h = h;
        }
        HDC dc = CreateCompatibleDC(screen);
        ReleaseDC(nullptr, screen);
        const HGDIOBJ old = SelectObject(dc, g_preview.bmp);
        constexpr UINT kClientOnly = 1, kFullContent = 2;
        g_preview.ok = PrintWindow(g_hwnd, dc, kClientOnly | kFullContent) != FALSE;
        if (g_preview.ok) // black = this Windows can't give the picture
        {
            bool any = false;
            for (int i = 1; i < 16 && !any; ++i)
                for (int k = 1; k < 9 && !any; ++k) any = (GetPixel(dc, w * i / 16, h * k / 9) & 0xFFFFFF) != 0;
            g_preview.ok = any;
        }
        SelectObject(dc, old);
        DeleteDC(dc);
        g_preview.at = GetTickCount64();
    }

    static void tickMenu()
    {
        static menu::Painter painter;
        static menu::View drawn;
        static bool up = false;
        const bool show = menu::g_open && !menu::g_live && g_hwnd && IsWindow(g_hwnd) && !IsIconic(g_hwnd) && GetForegroundWindow() == g_hwnd;
        if (!show)
        {
            if (up) ShowWindow(g_menu, SW_HIDE);
            up = false;
            return;
        }
        RECT cr;
        GetClientRect(g_hwnd, &cr);
        POINT tl{0, 0};
        ClientToScreen(g_hwnd, &tl);
        const int w = cr.right, h = cr.bottom;
        if (w <= 0 || h <= 0) return;
        // The picture follows a change within a moment; otherwise the fight stands still.
        const ULONGLONG now = GetTickCount64(), changed = menu::g_changedAt;
        const bool fresh = !up || w != g_preview.w || h != g_preview.h || now - g_preview.at >= (now - changed < 600 ? 60u : 1000u);
        if (fresh) takePreview(w, h);
        const menu::View v = menu::snapshot();
        if (!up || fresh || !(v == drawn))
        {
            drawn = v;
            HDC dc = GetDC(g_menu), mem = CreateCompatibleDC(dc);
            HBITMAP bmp = CreateCompatibleBitmap(dc, w, h);
            const HGDIOBJ old = SelectObject(mem, bmp);
            painter.paint(mem, w, h, v, g_preview.ok ? g_preview.bmp : nullptr, g_preview.w, g_preview.h);
            SetWindowPos(g_menu, HWND_TOPMOST, tl.x, tl.y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
            BitBlt(dc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
            SelectObject(mem, old);
            DeleteObject(bmp);
            DeleteDC(mem);
            ReleaseDC(g_menu, dc);
        }
        else SetWindowPos(g_menu, HWND_TOPMOST, tl.x, tl.y, w, h, SWP_NOACTIVATE);
        up = true;
    }

    static LRESULT CALLBACK menuProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
    {
        switch (msg)
        {
        case WM_NCHITTEST: return HTTRANSPARENT;
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        case WM_ERASEBKGND: return 1;
        }
        return DefWindowProcW(h, msg, wp, lp);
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
        wc.lpfnWndProc = menuProc;
        wc.lpszClassName = L"CotWTakeoverMenu";
        RegisterClassW(&wc);
        g_menu = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                 wc.lpszClassName, L"", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, wc.hInstance, nullptr);
        if (g_menu) SetLayeredWindowAttributes(g_menu, 0, 255, LWA_ALPHA);
        else logf("menu: CreateWindowEx failed (%lu)", GetLastError());
        g_painter.character = buttons::character;
        g_window = w;
        SetTimer(w, 1, 16, nullptr);
        logf("countdown overlay ready");

        MSG m;
        while (GetMessageW(&m, nullptr, 0, 0) > 0)
        {
            if (m.message == WM_POKE && m.hwnd == w)
            {
                g_poked = false;
                tick(w);
                continue;
            }
            if (m.message == WM_TIMER && m.hwnd == w)
            {
                tick(w);
                if (g_menu) tickMenu();
                continue;
            }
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
        WritePrivateProfileStringW(L"Countdown", L"Seconds", L"1", ini);
        WritePrivateProfileStringW(L"Countdown", L"YPercent", L"13", ini);
        wcscpy_s(buf, L"1");
    }
    // Up to v1.3.0 the default was 2 and got written to the ini: move those files to the new default, once.
    if (!GetPrivateProfileIntW(L"Countdown", L"DefaultIs1", 0, ini))
    {
        if (wcscmp(buf, L"2") == 0)
        {
            WritePrivateProfileStringW(L"Countdown", L"Seconds", L"1", ini);
            wcscpy_s(buf, L"1");
        }
        WritePrivateProfileStringW(L"Countdown", L"DefaultIs1", L"1", ini);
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
    if (GetPrivateProfileIntW(L"FrameMeter", L"Show", -1, ini) == static_cast<UINT>(-1))
        WritePrivateProfileStringW(L"FrameMeter", L"Show", L"1", ini);
    fmeter::g_show = GetPrivateProfileIntW(L"FrameMeter", L"Show", 1, ini) != 0;
    if (GetPrivateProfileIntW(L"FrameMeter", L"GameMeter", -1, ini) == static_cast<UINT>(-1))
        WritePrivateProfileStringW(L"FrameMeter", L"GameMeter", L"0", ini);
    fmeter::g_own = GetPrivateProfileIntW(L"FrameMeter", L"GameMeter", 0, ini) == 0;
    if (GetPrivateProfileIntW(L"FrameMeter", L"Numbers", -1, ini) == static_cast<UINT>(-1))
        WritePrivateProfileStringW(L"FrameMeter", L"Numbers", L"1", ini);
    numbers::g_on = GetPrivateProfileIntW(L"FrameMeter", L"Numbers", 1, ini) != 0;
    if (wchar_t info[160]; GetPrivateProfileStringW(L"FrameMeter", L"Info", L"", info, 160, ini))
    {
        std::string list;
        for (const wchar_t* c = info; *c; ++c) list += static_cast<char>(*c < 128 ? *c : '?');
        ownmeter::g_parts = menu::parseParts(list);
    }
    if (GetPrivateProfileIntW(L"Hitboxes", L"Show", -1, ini) == static_cast<UINT>(-1))
        WritePrivateProfileStringW(L"Hitboxes", L"Show", L"0", ini);
    boxes::g_show = GetPrivateProfileIntW(L"Hitboxes", L"Show", 0, ini) != 0;
    boxes::g_log = GetPrivateProfileIntW(L"Hitboxes", L"Log", 0, ini) != 0;
    GetPrivateProfileStringW(L"Hitboxes", L"Players", L"both", buf, 32, ini);
    boxes::g_who = _wcsicmp(buf, L"p1") == 0 ? 1 : _wcsicmp(buf, L"p2") == 0 ? 2 : 0;
    wchar_t types[128];
    GetPrivateProfileStringW(L"Hitboxes", L"Types", L"all", types, 128, ini);
    std::string list;
    for (const wchar_t* c = types; *c; ++c) list += static_cast<char>(*c < 128 ? *c : '?');
    boxes::g_groups = menu::parseGroups(list);
    boxes::g_names = GetPrivateProfileIntW(L"Hitboxes", L"Names", 1, ini) != 0;
    boxes::g_fill = (std::min)(100, (std::max)(0, static_cast<int>(GetPrivateProfileIntW(L"Hitboxes", L"Fill", 25, ini))));
    boxes::g_line = (std::min)(10, (std::max)(1, static_cast<int>(GetPrivateProfileIntW(L"Hitboxes", L"Line", 2, ini))));
    g_overlayYPercent = static_cast<int>(GetPrivateProfileIntW(L"Countdown", L"YPercent", 13, ini));
    buttons::load(ini);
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

    if (const uintptr_t sounds = one("battle sound manager", "48 89 5C 24 10 57 48 83 EC 20 80 3D ? ? ? ? 00 0F 85 9F 00 00 00 E8 ? ? ? ? 48 85 C0 0F 84 91 00 00 00 33 C9 E8");
        !sounds || MH_CreateHook(reinterpret_cast<void*>(sounds), reinterpret_cast<void*>(&freeze::hk_sounds), reinterpret_cast<void**>(&freeze::o_sounds)) != MH_OK ||
        MH_EnableHook(reinterpret_cast<void*>(sounds)) != MH_OK)
        logf("battle sound manager not hooked: going back a frame can be loud");
    {
        const uintptr_t stop = one("StopAnimation", "48 8B C4 55 56 48 8D 68 A1 48 81 EC F8 00 00 00 83 B9 94 00 00 00 00 48 8B F1 0F 84");
        const uintptr_t play = one("PlayAnimation", "40 53 56 57 48 81 EC 80 00 00 00 0F 29 74 24 70 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 68 "
                                                    "48 8B DA 0F 28 F3 49 8B D0 48 8B F1 E8 ?? ?? ?? ?? 48 8B F8 48 85 C0 0F 84 ?? ?? ?? ?? "
                                                    "8B 84 24 C0 00 00 00 48 8D 54 24 20 0F B6 8C 24 D8 00 00 00");
        const auto hook = [](uintptr_t at, void* to, void** old)
        {
            return MH_CreateHook(reinterpret_cast<void*>(at), to, old) == MH_OK && MH_EnableHook(reinterpret_cast<void*>(at)) == MH_OK;
        };
        // Stop first: starts are only held back while stops are seen.
        if (!stop || !play || !hook(stop, reinterpret_cast<void*>(&freeze::hk_stopAnim), reinterpret_cast<void**>(&freeze::o_stopAnim)) ||
            !hook(play, reinterpret_cast<void*>(&freeze::hk_playAnim), reinterpret_cast<void**>(&freeze::o_playAnim)))
            logf("screen animations not hooked: going back or reloading a lot at low health can slow the game down");
    }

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
            logf("battle driver exe+%llX hooked (countdown %d ms)", static_cast<unsigned long long>(drv - base), g_countdownMs.load());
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
        // The frame meter is created and placed from the battle driver hook (game thread), and needs the object array.
        if (g_freezeReady && ue::g_objArray && ue::g_namePool) fmeter::install(base);
        else logf("frame meter disabled (battle driver hook or object array missing)");
        ownmeter::install();
        boxes::install();
        if (g_freezeReady && ue::g_objArray && ue::g_namePool) numbers::install(base);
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
