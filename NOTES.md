# CotW Replay Takeover – reverse-engineering notes (game build of 2026-12-03)

## Verified in Cheat Engine
| What | Where |
|---|---|
| Battle arena singleton | `[exe+B79D910]`, 0x11B6F08 bytes, lazily created (getter inlined ~12x) |
| BattlePlayer | `[arena+0x18+idx*8]`, 0x18D0 bytes; +0x784 vital, +0x7A0 gauge2 (Q16.16), +0x8E8 action frame, +0xA0/+0xA4 X/Y float |
| **GetReplayKey** | `exe+5449380`: `uint16(void* rp = arena+0x8AE58, int idx)`; rp+0x40+idx*0x18 = vector<uint16>{begin,end,cap}; returns begin[[rp+0x78]] |
| Replay round frame | `arena+0x8AED0` (= rp+0x78) |
| Per-player input dispatcher | caller at `exe+550B460`. If `byte [arena+0x89878+idx*0xA] == 4` → replay keys, else live device `[arena+0x86FA0+idx*8]` vfuncs +0x58/+0x60 (both NULL during replays) |
| Key bits | 1=Left 2=Right 4=Up 8=Down (absolute screen side), buttons 0x10/0x20/0x40/0x80, extra 0x100/0x200 |
| Replay data | `UReplayData.ReplayList` (FReplayGameData, 0x108) only keeps CompressedKeyData; the playing round's keys are decompressed into separate buffers |
| UE globals | GUObjectArray 0x7FF70C846350 (from UE4SS.log), FNamePool block table at exe+B4A2810 |

Injection test: forcing keys through a detour on GetReplayKey moved/jumped P1 and P2 as expected.

## Save/Load status
Raw copy of arena + both BattlePlayers restores frame/position/actions correctly for a few
seconds, but **crashed the game** shortly after: AV reading 0x60 at `exe+543EB5F`, RBX = `arena+0x86F78`
(state outside the arena did not match). The DLL's F9 currently uses this raw copy → unsafe.
Next step: locate the game's own GGPO/rollback save & load (FDebugRollbackSavedata, offline rollback
replay exists) and call those instead.

## Game rollback (found statically, 2026-12-03) – target for a safe F9
| Function | RVA | Notes |
|---|---|---|
| RollbackCallbacks::SaveGameState(uint8** buf, int* len, ...) | `exe+5452F70` | buf = 4 bytes = `[arena+0x11B6E8C]` (frame count); then `exe+550F300(arena)` takes the real snapshot unless `byte [arena+0x11B6E99]` |
| RollbackCallbacks::LoadGameState(uint8* buf, int len) | `exe+544B9B0` | back = `[arena+0x11B6E8C]` - saved; only if back <= 11 → `exe+550C930(arena, back)` |
| Rollback N frames | `exe+550C930` | ring of 11 snapshots; `+0x11B6E8C` count, `+0x11B6E90` ring index, `+0x11B6EA4` frames rolled back, `+0x11B6EA8` rollback counter |
| Arena getter | `exe+5508B60` | |

Plan: let the game serialize into its ring (550F300), copy that ring slot out on F6; on F9 copy it back
and trigger a 1-frame rollback (Strive does the same with a dedicated backup slot 18).
Open: does the ring get filled during offline replays (check `+0x11B6E8C` advancing live)?

## Crashes from raw arena memcpy restore
- exe+543EB5F AV read 0x60 (RBX = arena+0x86F78)
- exe+13D6F7A AV (corrupted pointer in RSI) after several F9 loads

## Replay controls / isolation (2026-12-03, PID 28052 session)
- Game rollback ring (`arena+0x11B6E8C/E90`) stays 0 during offline replays: GGPO save/load is not running there.
- Replay frame advance: `exe+544FF30` (`++[rp+0x78]`), only called from battle input update `exe+550B0E0`.
- `exe+550B0E0` is called by `exe+543E6C0` and by the per-tick battle step `exe+55BE7A0(this, uint32* flags)`
  (virtual, no direct callers). Replay speed/pause/skip live above that (UI layer), not in the sim.
- Pad reaches the game as XInput via Steam Input: `xinput1_4!XInputGetState` starts with a jmp into Steam's hook.
- Injecting D-pad Right through an XInputGetState detour changed replay speed (20→30→60 frames/s), so
  hiding XInput from the game during takeover (what the DLL does) blocks the replay controls for Steam Input pads.
- Strive equivalent (skip `UpdateReplay` during takeover) would need the CotW replay-control handler; not found yet.

## Replay seek snapshots (L1/R1) – used by F6/F9 since 2026-12-03 17:42 build
| What | Where |
|---|---|
| Snapshot slots | 20 x 0x89530 at `arena+0x6FC660`, byte slot+8 = valid; cursor int `arena+0x11B6E20`; frames int[20] `arena+0x11B6E38` |
| TakeSnapshot | `exe+550F5A0` (from `exe+55A4200` when `(battleFrame-1) % 450 == 0`); returns if cursor == 19 → **slot 19 is never used by the game** |
| Snapshot = prep + save | `exe+5417900(arena)` then `exe+54534D0(slot, arena)` |
| Seek | `exe+550D090(arena, bool back)`: back=0 → cursor+1, back=1 → cursor or cursor-1; restores slot (`exe+544BAC0`/`544BE10`), sets replay frame = slotFrame+0xB4 via `exe+5454500` |
| L1 / R1 handlers | `exe+5DE46E0` / `exe+5DE45A0`: guards mode `[arena+0x8A2C0]==4`, `!byte 0x8A2C9`, `!byte 0x8A2C8`, `!exe+550BEF0(arena)`, `!exe+544B300(arena+0x857A0)`; then `byte 0x8A2C9=0`, `byte 0x8A2D8=1`, seek |
| Battle frame | `arena+0x857C8` (replay frame ≈ battle frame + 180) |
Crash 17:05: calling prep/save/seek from a CE thread with the game paused → AV `exe+543EB5F` (lock-free list `arena+0x86F78`,
same as the raw memcpy crash). Save/restore may dispatch parallel tasks (`byte [arena+0x11B6ECC]`), so it must run on
the game thread between frames. The DLL now runs F6/F9 inside the subclassed WndProc (WM_KEYDOWN), like the game's UI handler.

## Button layout from the game (2026-12-03)
- Live object: `SystemData` (USaveGame, class name and object name "SystemData"; a second empty copy exists) →
  `ButtonConfigSettingSaveData` (+0x398) → `m_KeyConfigUserData` (+0x8, CitrusKeyConfigUserData) →
  `m_ControlerUserDataMap` (+0x0) / `m_KeyboardUserDataMap` (+0x50): TMap<int side, CitrusFightKeyMap>, element stride 0x60.
  `CitrusFightKeyMap::m_FightingKeyMap`: TMap<uint8 E_CITRUS_FIGHTING_CONFIG_OPERATION, uint8 E_SNK_KEY_OPERATION>, element stride 12.
  The DLL resolves all these offsets by property name through reflection.
- UE 5.6 reflection in this build: UStruct+0x50 ChildProperties; FField +0x18 Next, +0x20 Name; FProperty +0x34 ElementSize,
  +0x44 Offset; Struct/Map key prop +0x70, map value prop +0x78; UEnum names TArray at +0x40.
- FNamePool at exe+B4A2800 (blocks +0x10); GUObjectArray.ObjObjects at exe+B586360 (chunks of 65536, item 0x18, NumElements +0x14).
- Key bits measured in training (live pad, menu names in brackets): LP 0x10, LK 0x20, HP 0x40, HK 0x80, HEAT [Rev Guard] 0x200,
  HEAT_HP [Dodge Attack] 0x240, HEAT_HK [Feint] 0x280, LK_HK 0xA0. Multi-button ops are ORs.
  Smart-style ops (SPECIAL, COMBO, EP, EK, SPG, THROW, AVOID, ...) not measured; skipped.
- Training mode also has `[arena+0x8A2C0] == 4`; replays are told apart by input source byte `arena+0x89878+idx*0xA == 4`.
- Human input in a match: `exe+5385480(arena+0x88D58 + (idx+0x79)*0x18, 0)` = newest entry of a per-player key ring.

## Countdown freeze (2026-12-04)
- Battle driver `exe+55A4C30(this)`, once per game tick: `if (arena[+0x7A778] < arena[+0x7A77C]) { ++[+0x7A778]; return; }`
  (replay slow-motion frame skip), else resets the counter and steps the battle via `exe+55A4200` (up to `[+0x7A768]` catch-up steps).
- Holding `+0x7A778` at -1000000 froze the battle (battle frame constant, UI alive); the DLL does it in a detour on the driver
  and sets it back to `[+0x7A77C]` to resume. GetReplayKey isn't called while frozen, so isolation also checks the countdown.
- Call chain seen: 55A4C30 -> 55A4200 -> 55B3B40 -> 55A9DE0 -> ... -> 550B0E0 (battle input update).
- CE warning: Lua `debug_setBreakpoint` callbacks plus `sleep` in the same evaluate_lua call froze the game until the breakpoints
  were removed via `debug_getBreakpointList`; the bridge's own set_breakpoint/get_breakpoint_hits worked fine.

## Player menu, input leaks, forced 1x play (2026-12-04)
- Save with nobody taken over opens a P1/P2 overlay menu; the battle stays frozen (same skip-counter freeze) until a choice.
- Isolation leaks found: (1) the game also gets the pad as raw input (WM_INPUT, RIM_TYPEHID) on its window: dropped in the
  WndProc while isolating; (2) a ~2 ms gap at countdown end (timer over, battle not stepped yet) let a held button through
  as a fresh press: isolation now checks `countdownUntil != 0` (cleared only when the freeze is released on the game thread).
- Start on the pad (or F5) leaves takeover: the save is reloaded on the game thread (WM_TAKEOVER_STATE, VK_F5; retried for
  1.5 s if refused), then everything is reset. Isolation is held until pad and keyboard have been neutral for 100 ms.
- Esc is isolated too: its "close the replay?" question can't be answered while input is hidden from the game.
- Replay pause: the driver's step flags (`[rsp+28]`, filled by `call` at driver+0x6C = `exe+55B3C50(mgr=[driver+0x10], flags*)`)
  are 0x208 when paused, 0 when playing. The DLL hooks that function and clears 0x208 for the battle manager during takeover.
  Speed: skip limit `arena+0x7A77C` and catch-up `arena+0x7A768` are 0 at 1x; set to 0 at takeover (not restored).
- `arena+0x7AB04` flips 0->1 on pause but writing 0 doesn't resume (UI state, not the gate).
- Real replay pause switch: battle step `exe+55A4200` does `call exe+5279070 ; cmp byte [rax+0x58E],0 ; jne skip-update`.
  Byte +0x58E = 1 while the replay is paused; writing 0 resumes play (frame 3 -> 33 in 0.5 s). The DLL clears it on takeover
  (sig `E8 ?? ?? ?? ?? 40 38 B0 8E 05 00 00 75 ?? 48 8B 4F 10 49 8B D6 E8`, unique). Clearing the 0x208 step flags alone wasn't enough.
- Distribution: `dsound.dll` proxy (game imports DSOUND by ordinal 1,3,6,8,11,12); Proton needs `WINEDLLOVERRIDES="dsound=n,b"`.
- Shortcuts: E_CITRUS_SHORTCUT_OPERATION REC=0, PLAY=1, REPEAT=2, SAVE_FRAME=4, LOAD_FRAME=5. Game defaults REC=L3, PLAY=R3,
  Save/Load Frame unbound. The mod uses REC/PLAY (or Save/Load Frame if bound) as save/load. Two SystemData objects exist; the
  live one is the one with a non-empty m_ControlerUserDataMap (the other kept stale REC=L3/PLAY=R3).

## Round end and K.O. (2026-12-12)
- BattlePlayer +0x784 vital is Q16.16; +0x17C8 status flags: bit 13 (0x2000) = cannot die (getter vtable+0x1C90 =
  `exe+5F95830`, only used by the K.O. path at `exe+53BAA5D`, which then leaves 1 HP; one move state, +0x148 == 0x6F, dies anyway).
- Forcing play (pause byte +0x58E, step flags 0x208) through the round end left the screen black after the fade; the mod
  stops forcing once a player is at 0 HP or the round is over.
- The replay seek is refused during a K.O. (seeking flags 1/1, players busy), so a save cannot be reloaded after one.

## Game update of 2026-12-17 (exe dated 2026-12-17 03:01) - offsets re-checked statically
The update grew the arena by 0xA50 and BattlePlayer by 0x18, so the arena signature (which contained the size)
stopped matching and the mod quit at startup. Found by disassembling the new exe (no game running):
| What | Old | New |
|---|---|---|
| Arena size / global | 0x11B6F08 / exe+B79D910 | 0x11B7958 / exe+B7F0600 |
| BattlePlayer size | 0x18D0 | 0x18E8 (alloc at exe+5410702) |
| BattlePlayer vital (Q16.16) | +0x784 | +0x788 (K.O. path exe+53CBF8E: `cmp [r15+788],10000`, leaves 1 HP at 53CC02F) |
| BattlePlayer flags (bit 13 cannot die) | +0x17C8, getter vtable+0x1C90 | +0x17E0, getter vtable+0x1C98 = exe+5FCA3D0 |
| Seek slots / slot size | arena+0x6FC660 / 0x89530 | arena+0x6FCA70 / 0x89580 |
| Slot cursor / frames | 0x11B6E20 / 0x11B6E38 | 0x11B7870 / 0x11B7888 |
| TakeSnapshot (periodic) | exe+550F5A0 | exe+55221C0, still returns at cursor 19; new per-slot "taken" bytes at 0x11B7874 |
| Snapshot prep (SnapshotAlt sig) | `lea rcx,[rbx+..30]` | exe+5522150, `lea rcx,[rbx+0x6734F0]`; prep = exe+54297C0 |
| Seek / save slot / busy / round | | exe+551FCB0 / 54656D0 / 551EB10 / 545D590 (same code) |
| L1/R1 handlers | inline checks | exe+5E17BF0 area; checks moved into tiny getters (mode 0x8A2C0, 0x8A2C9, 0x8A2C8: unchanged) |
| Input dispatcher | exe+550B460 | exe+551DD00(this = arena+0x88D58); source byte this+0xB20+idx*0xA, but +0xB23 if byte +0xB26 set |
Unchanged: players arena+0x18, replay player 0x8AE58 (+0x40 vectors, +0x78 frame), battle frame 0x857C8, round 0x857A0,
skip counter/limit 0x7A778/0x7A77C, catch-up 0x7A768, pause byte +0x58E, step-flags call at driver+0x67, dsound ordinals.
The DLL now refuses to start (with a log line) if the arena or BattlePlayer size differs from the verified build.

## Frame meter in replays (2026-12-21, build of 2026-12-17)
- Recorder: object at arena+0x798E0 (vtable; +0x798F8 data, +0x7990C current counter, -1 = not recording; flags +0x79908,
  +0x79912). Per-frame gate exe+5423320(arena) reads the game mode byte `[[exe+4701440()]+0x228]+0x1E0` and only for
  3 (training) or 0x14 jumps to the record function exe+542A7C0(arena+0x798E0); replays are 4, so nothing is recorded.
  The record function loops over both players (arena+0x18 / +0x20). The mod hooks the gate and records in replays.
- UI: AFrameMeter_Controller (ASnkUiPhaseController, size 0x460, vtable exe+9C5F5C8) + widget
  `/Game/GameContent/UI/ArtWork/UMG/04_Offline/03_Practice/01_Training/_sub/WBP_04_03_01_FrameMeter.WBP_04_03_01_FrameMeter_C`
  (embedded in WBP_04_03_01_Training_UI_Layout_View in training). Training links them in exe+57A26B0:
  open exe+58EC060(ctrl, view, &zero16) (sets ctrl+0x2D8 = view, calls vtable slot 241).
- Controller vtable: slot 239 BeginPlay-like (registers interface ctrl+0x380, copies the mode byte to ctrl+0x439),
  slot 243 = init exe+5A61880 (asks the view for the bar count, 72; sizes ctrl+0x410 count / +0x418 P1 / +0x428 P2
  arrays of 12-byte {type, frame, flags}; sets ctrl+0x438 = 1). Type = EFrameMeterActionType (0 neutral, 1 startup,
  2 attack, 3 recovery, 4 action stun, 5 hit stun, 6 parry, 7 shot). Reset/clear widget: exe+5A705D0(ctrl).
- Each battle step the manager broadcast exe+524FCA0 calls interface slot 151 = exe+5A6AF90 (this = ctrl+0x380):
  needs ctrl+0x438; visible only if ctrl+0x439 is 3/0x14, arena+0x899C3 (bVisibleHud) != 0, arena+0x89B6A == 0 and
  arena+0x899C4 (bVisibleFrameMeter); else the view is collapsed. Then updates cells (exe+5A759E0).
  arena+0x899B0 looks like a copy of TrainingModeParam.
- The mod (namespace fmeter): spawns the controller (GameplayStatics BeginDeferredActorSpawnFromClass /
  FinishSpawningActor, world context = ReplayMode_Controller), loads the widget class (MakeSoftClassPath ->
  Conv_SoftClassPathToSoftClassRef -> LoadClassAsset_Blocking), WidgetBlueprintLibrary::Create + AddToViewport,
  then open / init / reset, ctrl+0x439 = 3 and arena+0x899C4 = 1 (0 hides it, F10). All UFunctions through
  ProcessEvent (vtable slot 76) with parameter offsets from reflection.
- Placement copies the training layout (ScaleBox ScaleToFit of a 2560x1440 SizeBox, meter bottom-centred, 120 px bottom
  padding, desired size 1744x156): alignment (0.5,1), desired size 1744x156, position (vw/2, vh - bottom) with
  bRemoveDPIScale, render pivot (0.5,1), render scale fit/DPI, fit = min(vw/2560, vh/1440),
  bottom = (vh - 1440*fit)/2 + 120*fit. Recomputed when the viewport size or DPI scale changes.
  SetAnchorsInViewport did nothing from Lua; anchors are left at the default.

## Attack data panels (build of 2026-12-17)
Training's layout (WBP_04_03_01_Training_UI_Layout_View, 2560x1440 in a ScaleBox) holds two `WBP_20_00_AttackData`
(`UBattleAttackDataWidget`, size 0x5A8), L at (0, 204) and R right-aligned at y 204. A replay has none, so the mod creates them.
- Widget rows from +0x4E8, 0x18 each: label, value TextBlock, int shown. Setters (widget, int), chosen by exe+5F20460:
  exe+5900FB0 damage, +5903EA0 total, +5902BA0 max, +5901BA0 startup, +59018F0 advantage, +5900930 attack type (0-4, else blank).
- Training calls them every tick from exe+5F1FAF0 -> exe+5EFADE0(ctrl, player0, player1). The battle keeps the data in every mode.
- BattlePlayer+0x820 (of the player who was hit): +0x18 damage, +0x1C total, +0x20 max, +0x5C attack type.
- BattlePlayer+0x8E0: +8 byte pending (set on the attacker at contact, cleared when both can act), +0xC int advantage
  (clamped to +-999), +0x10 byte attack startup pending.
- exe+53EAE50(int out[8], player, -1): out[0] = startup. It can clear +0x8F0, so the mod puts that byte back.
- Startup is shown when +0x8F0 is 0 and (it was 1 on the last tick and startup > 0, or it was 0 and startup == 1).
- Advantage is shown when neither player is pending and one was on the last tick: +adv for that player, -adv for the other.
- Not updated while bit 18 of BattlePlayer+0x760 is set (vtable +0x10C8).
- Before the first exchange the widget holds startup -1 (shows "0"), advantage -999 ("--") and type -1 (blank). "0" and "--" are
  the text of a new widget: calling the setters with -1 / -999 writes those numbers, so the mod makes new widgets to go back.
- Checked in training on 2026-12-26 with a build that compared the mod's values with the game's widgets every tick: damage,
  total, max, startup and advantage were equal at every change. The attack type setter stores no number to compare.
- During a round's intro the game runs the round once: arena+0x8A2C8 (seeking) stays 1 and the players keep the damage of that
  run until battle frame 1. The max (+0x20) isn't reset between modes or rounds; the mod zeroes it at the start of a round.

## The mod's own frame meter (namespace ownmeter + src/frame_meter.h, build of 2026-12-17)
Read from the exe, then checked in the game on 2026-12-26 (a replay and offline training): it draws, block / hit / knockdown /
getting up take the right colours, and startup and advantage were equal to the attack data panels.
- The game counts startup to the first frame past the startup cells, active or not: a throw has one frame before its active
  cell, a counter has no active cell at all.
- Recorder R = arena+0x798E0: +8 / +0x18 TArray of 12-byte cells per player, newest last (exe+541AED0 returns it); +0x28 byte
  recording (0 while both are neutral), +0x2C frames recorded. A step that adds no cell with +0x28 set is a shared freeze.
- Cell: u16 type bits, u8 invincibility bits, u8, i32 frames of the current run (1 = new move / stun), u8 new-run flag.
- Type bits, in the order the UI tests them (exe+53A25B0): 0x20 stun, 0x02 active (a live attack box), 0x80 a shot comes out,
  0x40 parry, 0x08 recovery, 0x01 startup (BattlePlayer+0x760 bit 5), 0x10 other action (jumps, dashes).
- Invincibility bits: 1 full, 0x10 all but throws, 0x20 physical, 4 shots, 2 air, 8 throws. Drawn as lines
  beside the cells since 2026-12-28; counter, guard point and shot-stopping boxes come from the hurtboxes (types 8, 7, 5 / 6).
- BattlePlayer: +0x170 action, +0x180 its frame, +0x1BC state, +0x1C0 previous state. States (KOF XV's order, shifted):
  0x1C blockstun, 0x21 quick rise, 0x23-0x2C attacks, 0x2D-0x39 hit (0x31 falling, 0x32 lying, 0x33 / 0x36 getting up,
  0x34 thrown), 0x3B / 0x3C guard crush. Bits 12 / 13 of +0x758 are "hit by the player / by a shot", not hit / block.
- Mode byte (EGameMode): 3 training, 4 replay, 0x14 room match training, which is online: the mod's meter stays out of it.
- Drawing: WidgetBlueprintLibrary::Create with the bare UserWidget class, then WidgetTree.RootWidget = a CanvasPanel from
  GameplayStatics::SpawnObject, before AddToViewport builds it. 80 x 2 Images and TextBlocks. FTexts are cached for good,
  because nothing here can release one.
- Training's own meter: controller +0x439 = 10 (GAME_MODE_NONE) collapses it without touching the training setting.
- A reload steps the battle once or twice before the countdown, so the model holds the first 5 busy frames after a jump back:
  otherwise a moment saved during a wake-up would wipe the last try.
- The log gets a line when the advantage counted on the cells differs from the game's (+0x8EC), at most 50 per session.
  Seen 2026-12-26: battle frame 695 of a replay, a normal cancelled into a special: the game settles the advantage at the cancel.
  The meter shows the game's number, never the counted one. The game's count (exe+5FD2352, each step while +0x8E8 is set): +0x8F8
  goes up while only the attacker can act, +0x8FC while only the other can, and each starts over when its player can't act. Both
  can act: advantage = +0x8F8 - +0x8FC. So an attacker who acts again before the other recovers gets a smaller number than the
  cells count from the first free frame. "Can act" is exe+5FE0E30 (by state), not the cell type.

## Hitboxes (2026-12-27, `src/hitboxes.h`, `namespace boxes`)
Read from the game's code (build of 2026-12-17) and checked in the game. The first map came from 473671866's KOF XV viewer.

| What | Where |
|---|---|
| Battle object | +0x38 action table, +0x68 attack records, +0xA0/+0xA4 x, y, +0xDC/+0xE0 offset, +0x154 mirrored, +0x170 action, +0x180 its frame |
| Tables | +0x1C count, +0x20 entries; action entry 0x30 bytes (+0x24 collections, +0x28 -> 0x10 each: count, type, boxes), attack record 0x2AE bytes (+0 type) |
| Collection types | 3 push, 4 hurt, 5 attack (others: effects, movement... not used) |
| Box, 0x34 bytes | +0 frame, +4 id (0 = nothing), hurt +8 type, +0xC flags; rectangle x, top, width, height (floats) at +0xC in attack boxes, +0x1C in the others |
| To the battle | mirrored: x = -x - w; then + position, + offset (not with flag 0x80000); bottom = top - h; world = battle * 10, y -> Z |
| Hurt types | 1 hurt (flags: partial invincibility), 2 can be thrown, 3 guard, 4 lying, 5 stops shots, 6 reflects, 7 guard point, 8 counter, 11-13 hurt |
| Attack types | 0 strike, 1 shot, 2 throw, 3 seen on a ground follow-up, 5 proximity guard (as in KOF XV, not shown) |
| Object lists | arena+0x79550 heads (+0x79544 count), node next, previous, object; object+0x18 = 1 in play. List 7 shots, 8 invisible copies of the fighters |

`[Hitboxes] Log=1` writes the boxes read to the log, a few of each sort.

Not found: where an attack record says how it must be blocked (Mid, Overhead, Low). KOF XV has it at +0x54; the logged values there did not follow the panel's attack type.

Names in the boxes: `src/box_labels.h` places them (from Ignis), one TextBlock per box in the same widget. The game's own
attack data panels lie above them.

## Menu (2026-12-27, `src/menu.h`, `src/menu_paint.h`, `namespace menu`)
Layout, sizes and font of Ignis' training menu. `menu.h` is pure (rows, steps, defaults, tests in `tests/menu_tests.cpp`),
`menu_paint.h` draws with GDI into a layered window over the game's picture, shown only while the game is in front. The
preview is a PrintWindow of the game. While it is open the battle tick is held and the game gets no input; boxes are still drawn, so a
switch shows at once.

## Pause Menu, pause and single frames (2026-12-28, `src/pause.h`, `namespace freeze`)
- Who pauses: phase function `exe+55C37C0` (called for each battle phase by `exe+55C7460`, the step-flags fill) ORs the replay's
  pause byte (+0x58E) with its own bytes (+0x4D, +0x40), the mode's open menus (`exe+55C2030`) and open dialogs (`exe+58897C0`), calls the engine's
  SetPause with the result, keeps it at phase +0x4C and raises step flags 0x208 when it was already set on the last tick. So flags 0x208 after a
  tick whose byte was 0 mean a menu. Phase +0x40 stays 0 with the Pause Menu open.
- The fill runs on every tick, before the skip counter check, so this also works while the countdown holds the battle.
- The Pause Menu clears +0x58E when it opens over a paused replay. "Close the replay?" sets it, like the Pause button. Before a
  save or load on a paused replay the byte is hidden from the phase function for one tick; the next tick's flags give the answer.
- The old bug: during a takeover 0x208 was erased on every tick, the Pause Menu's too, and the save shortcut worked under the menu.
- A paused takeover sets +0x58E and forces 0x208, a single frame clears both for one tick. This is the engine's pause, so
  effects stand still; holding the skip counter (countdown, F2 menu) lets them play on. Music goes on, as with the replay's own pause.
- The game has no frame step in replays: with the replay paused, D-pad, sticks, L3 / R3 and X move nothing.
- Order within a tick: decide, `o_tick` (flags, battle step), then everything drawn, then the Pause Menu check. Meter and
  attack data were drawn before `o_tick` until 2026-12-28 and so were one frame late.
- A hit is recorded one tick before BattlePlayer+0x1BC has the stun's state, and the shared freeze after it isn't recorded. The cell
  stayed blank for the whole freeze (11 ticks on average); now the state is read again on every tick until it is known.

## One frame back, the takeover's bar and its buttons (2026-12-29)
The game can't step back and has no frame step in replays; its own Skip Backward only loads one of the moments it keeps every 450 frames.
- One frame back = load the saved moment (slot 19), then play the recorded inputs of both sides up to the frame before, all in one
  game tick (`playback::History`, `hk_tick`). All frames but the last run as catch-up frames (arena+0x7A768) in a tick of their own; the last
  one is a normal step. 140 frames fit in the usual tick or two, 1053 frames took about 140 ms.
- Replayed state: usually 20 to 300 of 7.3 million arena bytes differ (1300 at most, in one moment) and up to 23 of a player's 0x18E8. In the
  moments looked at these were pointers, serial numbers, counters and unused slots of the object table (arena+0x2CAC0, 0x5B0 each).
- **Sound.** The replayed hits all sounded at once (peak 1.00, music alone 0.2). What does not help: arena+0x11B7934 (the unseen run before the
  intro), the online rollback's flags +0x8988C and +0x11B7931, UWorld's bAllowAudioPlayback, FAudioDevice's AddNewActiveSound. The game's
  audio is Wwise (PostEvent exe+825F3C0), and the battle only queues: the events are posted 30 to 50 ms later, partly on other threads.
- The battle's sound functions (exe+5462220 to 5463E50) first ask for the sound manager (exe+5199560) and do nothing without one. The
  mod hooks that getter and returns null while it replays frames, only on that thread and only to callers whose next instructions test the
  result: 332 of 871 callers do so at once, and many of the others would crash.
- The bar and the takeover menu: `src/status.h` (pure) and `src/status_paint.h`, after Ignis' `PaintTakeBar` and `PaintReplayMenu`.
- The flicker with F2 open: the bar's and the menu's windows were both put on top about 60 times a second. The bar is hidden now while the menu
  covers it, and is raised only when it moves or every 250 ms.
- Buttons: `src/binds.h` (pure) resolves the choice against the Button Config; `namespace buttons` reads and saves them.
- A save shortcut on L1 / R1 also triggers the replay's skip, sometimes after the save. While the takeover menu or the countdown holds the
  fight, `awayFromSave` notices that the battle is at another frame and the saved moment is loaded again.
- If that load is refused for 30 ticks (the skip landed on a K.O.), the save is dropped: the fight is held there, so it would never end.
- **Frame meter.** The game's recorder (arena+0x798E0: two lists of cells at +8 and +0x18, plain data from +0x28 to +0x68) isn't in the
  snapshots and is off after a load. Saved during the freeze of a hit, the rest of the freeze then counted as both players free: a false
  gap. `fmeter::keep` and `back` save and restore it. This also covers reloads.
- **Screen animations.** With low health the life bar (`gauge_base_red_loop`) stops and starts its endless animation on every battle frame.
  Started and stopped before it was drawn once, it stays in UserWidget+0x278 (0x110 each) as stopped, and every later start adds a copy that
  never ends. 2000 copies cost 10 ms a tick, 6900 almost 200 ms, until the game is restarted. `hk_playAnim` (exe+3857BC0) and
  `hk_stopAnim` (exe+378CC70): in replays an endless animation starts at most once per tick, and a stop for it waits for the next tick.
- Effects (sparks, flashes, smoke) aren't part of the snapshots, so after going back they can look different. Numbers and bars don't.
