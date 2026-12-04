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
| F5 / pad Start | Leave takeover: the replay drives both players again |

Taking over always plays the battle at 1x, even if the replay was paused or slowed before.

### Pad shortcuts
The game's own training shortcuts work in replays too, read live from Button Config: **Save Frame** = F6,
**Load Frame** = F9 (L3/R3 by default on pad, or whatever you set). They're read when the DLL loads and on every F6.

### Choosing a player from the pad
When nobody is taken over yet, a save (F6 or Save Frame) freezes the battle on the saved moment and opens a
player-select box: **Left/Right** (D-pad, left stick or arrow keys) picks P1 or P2, **A** (Cross) / Enter / Space
confirms and starts the countdown, **B** (Circle) / Esc / Backspace closes it (F7/F8 still work, and Save Frame
opens it again). The menu starts on the player you chose last. `[Takeover] PickMenu=0` turns it off.

### Auto-repeat
**F11** (or the game's training **Repeat** shortcut, if bound) toggles auto-repeat. While it's on, after
`[AutoRepeat] Seconds` (default 5, game time) of control the saved state is reloaded automatically, with the
countdown, so a situation loops hands-free. The box shows the time left (`P1  AUTO  2.1`).
It's on from the start (`StartOn=1`); set `StartOn=0` to start with single runs.

### Countdown before you get control
After F7/F8, and after every F9 load, the battle freezes on that moment for a short countdown
(`P1  READY  1.4`, red border = P1, blue = P2), then shows `GO!` and you have control. The freeze uses the
game's own frame skip (the one behind slow replay speeds), so nothing else changes.
Set it in the ini: `[Countdown] Seconds=2` (0 = no countdown, decimals allowed), `YPercent=13` (vertical
position, % of window height). The countdown box is a separate click-through window on top of the game, so it
shows in borderless/windowed mode but not in exclusive fullscreen (the freeze works either way).

While a player is taken over, the pad/keyboard is hidden from the game so it doesn't also drive the replay UI.
Takeover resets automatically when the replay ends or another one starts.

### Controls during takeover
The takeover uses **your own button layout from the game's Button Config** (pad and keyboard), read live from
the game every time you press F6. Your **1P** layout is used whichever character you take over, the same way your
layout follows you to either side in a match (the game's 2P layout belongs to a second local controller).
`[Input] Layout=2` uses the 2P layout instead, `Layout=0` the layout of the side being taken over. Change it in the game menu, press F6 again,
and the new layout applies. On a pad, directions are the D-pad and left stick.

All Arcade-style functions work (LP/LK/HP/HK, two-button shortcuts, Throw, Rev Blow, Rev Guard, Dodge Attack,
Feint). Smart-style functions (Special, Auto-Combo) are not supported yet.

`CotWReplayTakeover.ini` (created next to the DLL): `[Input] PadIndex` (-1 = first connected pad), `[Input] Layout` (see above), `[Takeover] PickMenu`, `[AutoRepeat]` and the `[Countdown]` settings (see Countdown before you get control).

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
