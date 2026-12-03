# CotW Replay Takeover

Replay takeover for **Fatal Fury: City of the Wolves** (`CotW-Win64-Shipping.exe`): while watching a replay,
save the state, take control of P1 or P2 and replay the situation as many times as you like.
Inspired by [WistfulHopes/UE4SSMods](https://github.com/WistfulHopes/UE4SSMods) (GGST replay takeover).

Standalone DLL (MinHook), no UE4SS required. Active only in Replay mode.

## Hotkeys
| Key | Action |
|---|---|
| F6 | Save state (into the replay's spare seek snapshot) and arm takeover. Press again to re-save |
| F7 | Take control of P1 (press again to hand P1 back to the replay) |
| F8 | Take control of P2 (press again to hand P2 back to the replay) |
| F9 | Reload the saved state (same mechanism the replay uses for L1/R1 skip) |
| F5 | Leave takeover: the replay drives both players again |

While a player is taken over, the pad/keyboard is hidden from the game so it doesn't also drive the replay UI.
Takeover resets automatically when the replay ends or another one starts.

### Controls during takeover
The takeover uses **your own button layout from the game's Button Config** (pad and keyboard, separately for
the P1 and P2 side), read live from the game every time you press F6. Change it in the game menu, press F6 again,
and the new layout applies. On a pad, directions are the D-pad and left stick.

All Arcade-style functions work (LP/LK/HP/HK, two-button shortcuts, Throw, Rev Blow, Rev Guard, Dodge Attack,
Feint). Smart-style functions (Special, Auto-Combo) are not supported yet.

`CotWReplayTakeover.ini` (created next to the DLL) only has `PadIndex` (-1 = first connected pad).

## Usage
1. Put `CotWReplayTakeover.dll` and `CotWInject.exe` in the same folder.
2. Start the game and open a replay.
3. Run `CotWInject.exe` (it loads the DLL into the running game).
4. A log, `CotWReplayTakeover.log`, is written next to the DLL.

## Building
Requires Visual Studio 2022 (or Build Tools) with the C++ x64 toolset.

```
git clone --recursive <this repo>
build.bat
```
Output goes to `bin\`. If the game is running with the DLL loaded, rename the loaded DLL before rebuilding.

## How it works
See [NOTES.md](NOTES.md) for the reverse-engineering notes. In short:
- Replay inputs are read through one function (`GetReplayKey`); the DLL detours it and returns live input for the taken-over player.
- Save/load use the game's own replay seek snapshots: the game fills slots 0-18 every 450 frames for L1/R1,
  slot 19 is never used, so F6 snapshots into it and F9 seeks to it, on the game thread.
- All addresses are found by signature scan at startup.

## Credits
- [MinHook](https://github.com/TsudaKageyu/minhook) by Tsuda Kageyu (BSD 2-Clause), included as a submodule.
- Design based on WistfulHopes' Strive replay takeover.
