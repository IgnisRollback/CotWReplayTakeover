# CotW Replay Takeover

Replay takeover for **Fatal Fury: City of the Wolves** (`CotW-Win64-Shipping.exe`): while watching a replay,
save the state, take control of P1 or P2 and replay the situation as many times as you like.
Inspired by [WistfulHopes/UE4SSMods](https://github.com/WistfulHopes/UE4SSMods) (GGST replay takeover).

A single drop-in `dsound.dll` (no injector, no UE4SS needed). Works on Windows and, through Proton, on
Linux / Steam Deck. The takeover works in replays; the hitboxes and the frame meter also in offline training. Never active online.

## What it does
- **Takeover:** save a moment of a replay, play on from it as P1 or P2, and reload it with one button or in a loop.
- **Pause and frame by frame:** stop a takeover and go one frame forward or back.
- **Hitboxes** (F4) and a **frame meter** (F10) with startup, advantage, invulnerable frames and more.
- **Attack data:** training mode's damage and advantage panels, in replays too.
- **A menu** (F2) for the settings, and your own buttons for pause and single frames.

What changed in each version is on the [releases page](../../releases).

## Install
1. Download `CotWReplayTakeover-vX.Y.Z.zip` from the [latest release](../../releases/latest) and unzip it.
2. Copy `dsound.dll` into the game's executable folder, next to `CotW-Win64-Shipping.exe`:
   `<Steam library>\steamapps\common\CotW\CotW\Binaries\Win64\`
   (Steam → right-click the game → Manage → Browse local files, then `CotW\Binaries\Win64`).
3. **Windows:** start the game normally.
   **Linux / Steam Deck (Proton):** also set the game's launch options (Steam → Properties → General) to
   `WINEDLLOVERRIDES="dsound=n,b" %command%` so Proton loads the mod's `dsound.dll` instead of its own.

The mod starts with the game. The settings file `CotWReplayTakeover.ini` and a log, `CotWReplayTakeover.log`,
are created in the same folder. To uninstall, delete `dsound.dll` (and remove the launch option on Linux).
`dsound.dll` only adds the mod: every DirectSound call is passed on to the system's real `dsound.dll`.

**Updating:** close the game and replace `dsound.dll` with the new one. Your settings in `CotWReplayTakeover.ini` are kept.
From v1.0.0, also delete `CotWInject.exe` and `CotWReplayTakeover.dll`; they're no longer needed.

## Controls
Everything can be done from the pad. The save/load/repeat buttons are the game's own **training mode shortcuts**
(Button Config → shortcuts: Record, Play, Repeat; Save Frame / Load Frame also work if you bind them), so whatever you bound there works in replays too.
The keyboard keys do the same things.

| Action | Pad | Keyboard |
|---|---|---|
| Save the current moment (opens the takeover menu if nobody is taken over; press again to re-save) | **Record** shortcut (default **L3**) or Save Frame | F6 |
| Takeover menu: pick a row (player, Loop, K.O.) | **D-pad / left stick Up/Down** | ↑ / ↓ |
| Takeover menu: change it | **D-pad / left stick Left/Right** | ← / → |
| Takeover menu: start (countdown begins) | **A** (Cross) | Enter / Space |
| Takeover menu: close without taking over | **B** (Circle) | Esc / Backspace |
| Take control of P1 / P2 directly (press again to hand the player back) | – | F7 / F8 |
| Reload the saved moment | **Play** shortcut (default **R3**) or Load Frame | F9 |
| Turn the loop (auto-repeat) on/off | **Repeat** shortcut (unbound by default) | F11 |
| Pause / play during a takeover | **View** (Share) with the game's default shortcuts; **R3** if your Button Config leaves it free | F3 |
| One frame forward (pauses first; hold to keep going) | **Right stick right** | F1 |
| One frame back (pauses first; hold to keep going) | **Right stick left** | Shift + F1 |
| Leave takeover (back to the saved moment, and the replay plays on from there) | **Start** (Options) | F5 |
| Show/hide the frame meter and the attack data | – | F10 |
| Show/hide the hitboxes | – | F4 |
| Open/close the mod's menu | – | F2 |

Typical use: pause or watch the replay, press **L3** at the moment you want, pick a side with **Left/Right**
(and set Loop and K.O.), confirm with **A**, wait for `GO!` and play. The moment reloads by itself every 5 seconds (or press **R3** to
reload sooner). Press **Start** when you're done.

If a shortcut is on a button the replay also uses (Triangle play/pause, Circle close, Square inputs, L1/R1 skip,
L2/R2 HUD/UI), that button does both: the replay's action and the mod's.
The shortcuts and your button layout are read from the game each time a replay starts, so changes made in Button
Config apply from the next replay. Taking over always plays the battle at 1x, even if the replay was paused or
slowed before.

### Takeover menu
After a save with nobody taken over, the battle stays frozen on the saved moment and a menu appears:

| Row | Choices |
|---|---|
| Player | **P1** or **P2** |
| Loop | **3, 5, 10** or **15 s**: the moment reloads by itself after that time. **Off**: you play on until you reload |
| K.O. | **Off**: nobody can be knocked out. **On**: K.O.s happen as usual; the round ends and so does the takeover |

Pick a row with Up/Down, change it with Left/Right and press **A** to start. It remembers your last choices while
the game is running; the starting values come from `[AutoRepeat] StartOn` and `[Takeover] NoKO`.
`[Takeover] PickMenu=0` turns the menu off (then use F7/F8).

### Loop (auto-repeat)
While the loop is on, after `[AutoRepeat] Seconds` (default 5, game time) of control the saved moment is reloaded
automatically, with the countdown, so a situation repeats hands-free. The bar below the round timer shows the time left, with a dash for each second.
It's on from the start (`StartOn=1`); set `StartOn=0` to start with single runs.

### No K.O.
During a takeover nobody can be knocked out: a lethal hit leaves them on 1 HP, so the round goes on and the moment
can be looped as long as you like. With the loop off you keep playing until you reload. Set `[Takeover] NoKO=0` to
allow K.O.s: the round then ends as usual and the takeover with it, because the game refuses to reload during a
K.O. The round timer still runs.

### Countdown before you get control
After you take over, and after every reload, the battle freezes on that moment for a short countdown
(`P1 READY 0.7`), then shows `GO!` and you have control. The freeze uses the
game's own frame skip (the one behind slow replay speeds), so nothing else changes.
Set it in the ini: `[Countdown] Seconds=1` (0 = no countdown, decimals allowed), `YPercent=13` (vertical
position, % of window height). The bar is a separate click-through window on top of the game, so it
shows in borderless/windowed mode but not in exclusive fullscreen (the freeze works either way). On Steam Deck /
gamescope it may not be visible either (not tested yet); everything else still works.

While a player is taken over, the pad/keyboard is hidden from the game so it doesn't also drive the replay UI.
That includes Esc, so a slip can't open the "close the replay?" question in the middle of a takeover.

### Pause and frame by frame
**F3** pauses a takeover, **F1** goes one frame forward and **Shift + F1** one frame back. On a pad, push the right
stick right or left to step, and press View (Share) to pause, or R3 if your Button Config leaves it free (by default it loads the saved moment). Hold a direction or a button while you step forward and the move comes out as if you had pressed it in time.
Hitboxes, frame meter and attack data show the frame on screen, and the loop's clock stands still. **F9** goes back to the saved
moment and stays paused.

The bar shows where you are, counted from the saved moment: `47 / 52` is frame 47 of the 52 you have played. Going forward
again shows the same frames as before; after the newest one your buttons count again. If you press Play on an earlier
frame, you take over from there and the later frames are gone. You can't go back past the saved moment.
Sparks and flashes can look different after going back; the numbers and the frame meter don't.

**Your own buttons:** open the menu (F2), Takeover, **Buttons in a takeover**. Pick a cell for the controller or the keyboard,
press Enter / A, then the new button. Buttons that fight in your Button Config, its save, load and loop shortcuts, Start, the
D-pad and the left stick are refused. Until you choose, the mod takes buttons that your Button Config leaves free, and it does that again
if you later give a chosen button to an attack. The menu and the bar always name the ones that work.
In the ini: `[Takeover] PausePad`, `ForwardPad`, `BackPad` (`auto`, `r3`, `l3`, `view`, `rs-right`...) and `PauseKey`, `ForwardKey`, `BackKey` (`F3`, `Shift+F1`, `K`...).

The game's own Pause Menu always stops the fight. While it is open the mod's shortcuts do nothing.

### Leaving a takeover
**Start** or **F5** reloads the saved moment and hands both players back to the replay, which plays on from there as
it really happened. The game sees your pad and keyboard again once you've let go of everything, so a held direction
doesn't change the replay's speed; from then on Esc closes the replay as usual. If the game refuses the reload (during
a K.O.), the takeover just ends where it is. If you saved again *during* a takeover, that later moment is where
you return to, and the replay's inputs no longer fit it.
Takeover resets automatically when the replay ends or another one starts.

A short pop tells you that a save, a reload, or leaving a takeover worked. Automatic reloads are silent.

### Frame meter
Replays, takeovers and offline training show a **frame meter** at the bottom of the screen, in place of the game's own.
Each player has a row of cells, one per frame, and a line with **startup, active, recovery, total and advantage**.
- One exchange at a time: it starts at the left and stays until the next one starts. A reload keeps the last try up.
- Each run's length is written on its last cell. Colours: startup teal, active red, recovery blue, blockstun yellow,
  hitstun orange, knocked down purple, getting up light purple, jumps and dashes grey, and pink for a **gap**: frames the
  defender was free between two hits or blocks.
- Thin lines beside the cells (above player 1's, below player 2's) show what the frame beats: white **invulnerable**, orange only to
  attacks from the air, cyan only to projectiles, pink a counter, blue a guard point, violet a box that stops projectiles. A pale line between the two rows means safe
  from throws. The text has the frames of the move, for example `Invul 1-8`.
- The text also says whether the advantage was on hit, on block or after a knockdown (`KD Advantage`), the last `Gap`, and
  `Punishable (6F or faster)` after a block. That counts frames only, not the distance.
- Freeze frames that both players share are left out, and long stretches where nothing changes are shortened (a light
  cell marks the cut; the numbers still count every frame).

The menu (**F2**, Frame meter) has a tick box for each of these; the throw line starts unticked. In the ini that is `[FrameMeter] Info`:
`all`, `none`, or a list of `numbers,invultext,punishable,advantage,gap,counts,invul,airinvul,throwsafe`.

**F10** shows/hides it; `[FrameMeter] Show=0` starts with it hidden. In training, the training menu's frame meter setting
turns it on and off as well. `[FrameMeter] GameMeter=1` brings back the game's own meter, in replays and in training. It is
never active online.

### Menu
**F2** opens the mod's menu in replays, takeovers and offline training. The fight waits while it is open, and a preview shows
every change on the fight behind it. The tabs are **Hitboxes** (which boxes to show, whose, their names, fill and outline),
**Frame meter** (tick boxes for each piece of information) and, in replays, **Takeover** (loop, countdown, K.O. and the buttons for pause and single frames). Everything is saved to the ini at once.

Keys: arrows to move and change, Enter to switch, Q/E for the tabs, R for the tab's defaults, hold V to see the fight, Esc or
F2 to close. Once it is open a pad works too: D-pad or stick, A, B, L1/R1, View for the defaults, L2 to see the fight.

### Hitboxes
**F4** shows the boxes of both players and their projectiles in replays, takeovers and offline training. They are the
game's own boxes for the frame on screen, so pause a replay to look at one moment. Each box has its name inside, and each kind
can be switched off in the menu (F2).

| Colour | Box |
|---|---|
| Red | attack |
| Orange | a projectile's attack |
| Pink | throw |
| Blue | can be hit |
| Green | can be thrown |
| Yellow | push box |
| Purple | counter, armor, and boxes that stop or reflect projectiles |
| Grey | guarding |

They start hidden; `[Hitboxes] Show=1` starts with them shown. The menu's other settings are `Players` (`both`, `p1`, `p2`),
`Types` (`all`, `none`, or a list of `attack,throw,projectile,hurt,throwable,armor,guard,push`), `Names`, `Fill` (percent)
and `Line` (outline width). Boxes that cover the whole stage (the hits of a throw or
super that has already connected) are left out. They are never active online. After a game update the hitboxes turn
themselves off if the game's code no longer matches.

### Attack data (startup, advantage)
Below the health bars, replays also show training mode's own **attack data** panels: damage, total and max damage,
**startup**, frame **advantage** and attack type for each side. They keep running during a takeover, and startup and
advantage stay up through a reload, so you can read the last try during the countdown. F10 hides them together
with the frame meter; `[FrameMeter] Numbers=0` turns them off.

### Controls during takeover
The takeover uses **your own button layout from the game's Button Config** (pad and keyboard), read from
the game when the replay starts. Your **1P** layout is used whichever character you take over, the same way your
layout follows you to either side in a match (the game's 2P layout belongs to a second local controller).
`[Input] Layout=2` uses the 2P layout instead, `Layout=0` the layout of the side being taken over. Changes made in the game menu
apply from the next replay. On a pad, directions are the D-pad and left stick.

All Arcade-style functions work (LP/LK/HP/HK, two-button shortcuts, Throw, Rev Blow, Rev Guard, Dodge Attack,
Feint). Smart-style functions (Special, Auto-Combo) are not supported yet.

`CotWReplayTakeover.ini` (created next to `dsound.dll`): `[Input] PadIndex` (-1 = first connected pad), `[Input] Layout` (see above), `[Takeover] PickMenu`, `[Takeover] NoKO` (see No K.O.), the takeover's buttons (see Pause and frame by frame), `[FrameMeter]` (`Show`, `GameMeter`, `Numbers`), `[Hitboxes]` (see Hitboxes), `[AutoRepeat]` and the `[Countdown]` settings (see Countdown before you get control).

## Building
Requires Visual Studio 2022 (or Build Tools) with the C++ x64 toolset.

```
git clone --recursive <this repo>
build.bat
```
Output goes to `bin\`: `dsound.dll` is the release file. `CotWReplayTakeover.dll` (the same binary) and
`CotWInject.exe` are development helpers: the injector loads the DLL into an already running game, so you can test a
build without restarting (the mod only ever runs once per game process). If the game is running with the DLL loaded,
rename the loaded DLL before rebuilding.

## How it works
See [NOTES.md](NOTES.md) for the reverse-engineering notes. In short:
- Replay inputs are read through one function (`GetReplayKey`); the DLL detours it and returns live input for the taken-over player.
- Save/load use the game's own replay seek snapshots: the game fills slots 0-18 every 450 frames for L1/R1,
  slot 19 is never used, so a save snapshots into it and a reload seeks to it, on the game thread.
- The frame meter reads the game's own frame recorder, which is gated to training mode: the DLL lets it record in replays
  too. The logic is in `src/frame_meter.h` (tests in `tests/`), and it is drawn with the game's own UI widgets.
- All addresses are found by signature scan at startup.

## Credits
- [MinHook](https://github.com/TsudaKageyu/minhook) by Tsuda Kageyu (BSD 2-Clause), included as a submodule.
- Design based on [WistfulHopes' Strive replay takeover](https://github.com/WistfulHopes/UE4SSMods).
- The hitboxes started from [473671866's KOF XV hitbox viewer](https://github.com/473671866/hitbox) (MIT, [notice](docs/licenses/473671866-hitbox.txt)).
