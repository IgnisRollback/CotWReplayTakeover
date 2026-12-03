// CotW Replay Takeover - standalone MinHook DLL for Fatal Fury: City of the Wolves
// (CotW-Win64-Shipping.exe). Modeled on WistfulHopes/UE4SSMods "Replay Takeover" (GGST).
//
//   F5  leave takeover (replay drives both players again, input goes back to the game)
//   F6  save state into the spare replay-seek snapshot slot + arm takeover (press again to re-save)
//   F7  take control of P1 (press again to hand P1 back to the replay)
//   F8  take control of P2 (press again to hand P2 back to the replay)
//   F9  reload the saved state through the replay seek (same mechanism as L1/R1)
//
// Everything runs only while a replay is feeding inputs: the hook below is only called by the
// game when a player's input source byte == 4 (replay), so outside Replay mode nothing happens.
//
// Reverse-engineered with Cheat Engine (build of 2026-12-03):
//   arena global      [exe+B79D910]            singleton, 0x11B6F08 bytes
//   BattlePlayer*     [arena+0x18+idx*8]       0x18D0 bytes each
//   GetReplayKey      exe+5449380              uint16(void* rp = arena+0x8AE58, int idx)
//       rp+0x40+idx*0x18 : vector<uint16> {begin,end,cap}   rp+0x78 : round frame index
//   input source      byte arena+0x89878+idx*0xA  (4 = replay)
//   key bits          1=Left 2=Right 4=Up 8=Down (absolute, not facing-relative), buttons 0x10+

#include <Windows.h>
#include <Psapi.h>
#include <Xinput.h>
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
    constexpr size_t   kPlayerSize        = 0x18D0;
    constexpr size_t   kArenaSize         = 0x11B6F08;
    constexpr uint32_t kOffPlayers        = 0x18;
    constexpr uint32_t kOffReplayPlayer   = 0x8AE58;
    constexpr uint32_t kOffReplayVecs     = kOffReplayPlayer + 0x40; // 2 x {begin,end,cap}
    constexpr uint32_t kOffReplayFrame    = kOffReplayPlayer + 0x78;

    uintptr_t* g_arenaPtr = nullptr;

    inline uint8_t* arena() { return g_arenaPtr ? reinterpret_cast<uint8_t*>(*g_arenaPtr) : nullptr; }
    inline uint8_t* player(uint8_t* a, int i) { return *reinterpret_cast<uint8_t**>(a + kOffPlayers + i * 8); }
    inline void* replayVecBegin(uint8_t* a, int i)
    {
        return *reinterpret_cast<void**>(a + kOffReplayVecs + i * 0x18);
    }
}

// ------------------------------------------------------------------ live input
// Bits verified in CE by injecting keys: 1=Left 2=Right 4=Up 8=Down.
// Buttons: replays use 0x10/0x20/0x40/0x80 (four attack buttons) and 0x100/0x200 (extra
// functions). The exact button <-> bit order is configurable in CotWReplayTakeover.ini.
struct Binding { WORD xinput; int vk; uint16_t bit; };

static uint16_t g_btn[6] = {0x10, 0x20, 0x40, 0x80, 0x100, 0x200};
static int      g_padIndex = -1; // -1 = first connected pad

// Real XInput reader. Once XInputGetState is hooked (to hide the pad from the game during takeover)
// this points at the MinHook trampoline, so the mod still sees the real pad.
using XInputGetState_t = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
static XInputGetState_t o_XInputGetState = nullptr;
static XInputGetState_t o_XInputGetStateEx = nullptr; // ordinal 100 (includes Guide button)

static DWORD realXInputGetState(DWORD i, XINPUT_STATE* st)
{
    return o_XInputGetState ? o_XInputGetState(i, st) : XInputGetState(i, st);
}

static uint16_t readPad()
{
    XINPUT_STATE st{};
    DWORD r = ERROR_DEVICE_NOT_CONNECTED;
    if (g_padIndex >= 0) r = realXInputGetState(g_padIndex, &st);
    else
        for (DWORD i = 0; i < 4 && r != ERROR_SUCCESS; ++i) r = realXInputGetState(i, &st);
    if (r != ERROR_SUCCESS) return 0;

    const auto& g = st.Gamepad;
    uint16_t k = 0;
    constexpr SHORT dz = 12000;
    if ((g.wButtons & XINPUT_GAMEPAD_DPAD_LEFT)  || g.sThumbLX < -dz) k |= 0x1;
    if ((g.wButtons & XINPUT_GAMEPAD_DPAD_RIGHT) || g.sThumbLX >  dz) k |= 0x2;
    if ((g.wButtons & XINPUT_GAMEPAD_DPAD_UP)    || g.sThumbLY >  dz) k |= 0x4;
    if ((g.wButtons & XINPUT_GAMEPAD_DPAD_DOWN)  || g.sThumbLY < -dz) k |= 0x8;
    if (g.wButtons & XINPUT_GAMEPAD_X) k |= g_btn[0];
    if (g.wButtons & XINPUT_GAMEPAD_A) k |= g_btn[1];
    if (g.wButtons & XINPUT_GAMEPAD_Y) k |= g_btn[2];
    if (g.wButtons & XINPUT_GAMEPAD_B) k |= g_btn[3];
    if (g.wButtons & XINPUT_GAMEPAD_RIGHT_SHOULDER) k |= g_btn[4];
    if (g.bRightTrigger > 64)                       k |= g_btn[5];
    return k;
}

static uint16_t readKeyboard()
{
    auto d = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; };
    uint16_t k = 0;
    if (d('A')) k |= 0x1;
    if (d('D')) k |= 0x2;
    if (d('W')) k |= 0x4;
    if (d('S')) k |= 0x8;
    if (d('U')) k |= g_btn[0];
    if (d('J')) k |= g_btn[1];
    if (d('I')) k |= g_btn[2];
    if (d('K')) k |= g_btn[3];
    if (d('O')) k |= g_btn[4];
    if (d('L')) k |= g_btn[5];
    return k;
}

static uint16_t readLive()
{
    uint16_t k = readPad() | readKeyboard();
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
    constexpr uint32_t kSlotCursor  = 0x11B6E20;  // int: current snapshot slot
    constexpr uint32_t kSlotFrames  = 0x11B6E38;  // int[20]: battle frame of each slot
    constexpr uint32_t kSlots       = 0x6FC660;   // 20 x 0x89530, byte +8 = slot valid
    constexpr uint32_t kSlotSize    = 0x89530;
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
    Saved snap;
} g;

// True while a replay battle is loaded (works while paused, unlike lastHookTick).
static bool replayActive()
{
    auto a = cotw::arena();
    return a && cotw::player(a, 0) && cotw::player(a, 1) && seek::replayMode(a);
}

static bool doSave(uint8_t* a)
{
    auto& s = g.snap;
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
        logf("load refused: replay is busy (round transition or seek in progress), try again");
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
    logf("loaded: battle frame %d, replay frame %d (cursor %d)", seek::i32(a, seek::kBattleFrame), s.replayFrame, k);
    return true;
}

// F6/F9, called from the game window procedure (game thread, between frames).
static void onStateKey(WPARAM vk)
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

    bool ok;
    if (vk == VK_F6)
    {
        ok = doSave(a);
        if (ok) g.armed = true;
    }
    else
        ok = doLoad(a);
    MessageBeep(ok ? MB_OK : MB_ICONHAND);
}

// ------------------------------------------------------------------ hook
using GetReplayKey_t = uint16_t (*)(void* rp, int idx);
static GetReplayKey_t o_GetReplayKey = nullptr;

// Called on the simulation thread for each replay-driven player every battle frame (idx 0 then 1).
static uint16_t hk_GetReplayKey(void* rp, int idx)
{
    g.lastHookTick = GetTickCount64();
    if (idx == 0) g.simTid = GetCurrentThreadId();
    if (g.armed && g.takeover == idx) return readLive();
    return o_GetReplayKey(rp, idx);
}

// ------------------------------------------------------------------ input isolation
// While a player is taken over, the game must not see the pad/keyboard (otherwise the same presses
// also drive the replay UI: pause, playback speed, rewind, ...).
static bool isolating()
{
    return g.armed && g.takeover >= 0 && GetTickCount64() - g.lastHookTick < 500;
}

static void scrub(XINPUT_STATE* st)
{
    // Keep the pad "connected" (no disconnect popup) and the packet number moving, but neutral.
    std::memset(&st->Gamepad, 0, sizeof(st->Gamepad));
}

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
    if (isolating())
    {
        switch (msg)
        {
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            // Let Escape and our own hotkeys through; key-ups always pass so nothing stays "held".
            if (wp != VK_ESCAPE && !(wp >= VK_F6 && wp <= VK_F9)) return 0;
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
    if (!g.armed && g.takeover < 0) return;
    g.takeover = -1;
    g.armed = false;
    g.snap.valid = false;
    logf("takeover reset (%s)", why);
}

// True while a battle is loaded (the BattlePlayer pointers are cleared when a replay/battle ends).
static bool battleLoaded()
{
    auto a = cotw::arena();
    return a && cotw::player(a, 0) && cotw::player(a, 1);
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

        // A new replay always goes through a battle teardown, so this also covers "started another replay".
        if (!battleLoaded()) resetTakeover("battle ended / replay closed");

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
                    logf("released P%d (replay drives it again)", who + 1);
                    MessageBeep(MB_ICONASTERISK);
                    break;
                }
                g.takeover = who;
                logf("taking over P%d", who + 1);
                break;
            }
            }
        }
    }
}

// ------------------------------------------------------------------ config
static void loadConfig()
{
    wchar_t ini[MAX_PATH];
    swprintf_s(ini, L"%sCotWReplayTakeover.ini", g_dir);
    if (GetFileAttributesW(ini) == INVALID_FILE_ATTRIBUTES)
    {
        WritePrivateProfileStringW(L"Input", L"PadIndex", L"-1", ini);
        WritePrivateProfileStringW(L"Input", L"; Bits sent for X/U, A/J, Y/I, B/K, RB/O, RT/L", nullptr, ini);
        const wchar_t* def[6] = {L"0x10", L"0x20", L"0x40", L"0x80", L"0x100", L"0x200"};
        for (int i = 0; i < 6; ++i)
        {
            wchar_t k[16]; swprintf_s(k, L"Button%d", i + 1);
            WritePrivateProfileStringW(L"Input", k, def[i], ini);
        }
    }
    g_padIndex = static_cast<int>(GetPrivateProfileIntW(L"Input", L"PadIndex", -1, ini));
    for (int i = 0; i < 6; ++i)
    {
        wchar_t k[16], v[32]; swprintf_s(k, L"Button%d", i + 1);
        GetPrivateProfileStringW(L"Input", k, L"", v, 32, ini);
        if (*v) g_btn[i] = static_cast<uint16_t>(wcstoul(v, nullptr, 0));
    }
}

// ------------------------------------------------------------------ init
static DWORD WINAPI initThread(LPVOID)
{
    loadConfig();

    // Arena singleton getter (inlined ~12x, all reference the same global):
    //   mov ecx,11B6F08 ; call operator new ; ... ; mov [rip+X],r8
    auto arenaHits = sig::findAll("B9 08 6F 1B 01 E8 ?? ?? ?? ?? 48 85 C0 74 0D 48 8B C8 E8 ?? ?? ?? ?? "
                                  "4C 8B C0 EB 03 45 33 C0 4C 89 05");
    // GetReplayKey: xor r10d,r10d ; lea r9,[rcx+40] ; cmp edx,1 ; ja ; movsxd r8,[r9+38] ...
    auto keyHits = sig::findAll("45 33 D2 4C 8D 49 40 83 FA 01 77 ?? 4D 63 41 38 48 63 C2 48 8D 0C 40 49 8B 14 C9");

    if (arenaHits.empty() || keyHits.size() != 1)
    {
        logf("signature scan failed (arena hits %zu, GetReplayKey hits %zu)", arenaHits.size(), keyHits.size());
        return 0;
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
    const uintptr_t snapFn2 = one("SnapshotAlt", "48 89 5C 24 08 57 48 83 EC 20 48 8B D9 E8 ?? ?? ?? ?? 48 8B D3 48 8D 8B 30");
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

    hookXInput();
    CreateThread(nullptr, 0, hotkeyThread, nullptr, 0, nullptr);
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
