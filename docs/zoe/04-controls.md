# Controls (2026-12-23)

**[web]** = search summaries of GameFAQs guides; the pages block automated reading, so check in PCSX2 or the manual.
**[ZR]** = ZOE-Recompiled notes, USA version. **[scan]** = our PAL disc.

## Original layout [web]
| Input | Action |
|---|---|
| Left stick / right stick | move / camera (mainly outside battle) |
| Square | shot, or slash up close (chosen by distance) |
| Circle | sub-weapon, or grab/throw up close |
| Triangle / Cross | ascend / descend |
| L2 | lock on, change target |
| L1 | cancel lock-on, shrink radar; camera when not locked |
| R1 | guard |
| R2 | dash while moving, burst while still |
| D-pad | choose sub-weapon (one guide) |

## L3 / R3
- The yes/no replies to ADA belong to The 2nd Runner (Dingo is its pilot). No source shows them in the first game
- Known first-game use: results-screen codes [web]. Not proven unused elsewhere: watch the pad word in PCSX2

## Pressure
- Weapon text: "How strong the button is pressed changes firing range" (rapid-fire energy weapon) [scan]
- Only Square and Circle pressure is read, in sub-weapon attacks; shots and slashes ignore it [ZR]
- If the pad has no pressure mode the game itself fills in 0xFF, i.e. a full press [ZR]. So a Vita pad works, at full strength only

## Vita layout (chosen by the user 2026-12-23, in the test build since 2026-12-26)
| Vita | PS2 |
|---|---|
| L / R | L2 lock-on / R2 dash, burst |
| Rear touch, held (which part: below) | R1 guard |
| Front touch, left third | L1 cancel lock-on |
| Front touch, right third: upper / lower half | L3 / R3 (our placement, just in case) |
| Everything else | unchanged |

- Guard zone (user, 2026-12-27; before that a square in the middle): on the PCH-1000 (OLED) the middle of the rear panel, 3/5 of its width and of its
  height, for the fingers hold the console there; on the PCH-2000, whose panel is smaller, all of it; on any other or unknown one 2/3.
  Computed from `sceTouchGetPanelInfo`, not hard-coded
- Guard is on while any rear touch is inside the box. To try: count only touches that start inside it
- L1 on the left: the thumb leaves the stick, so the player stops and cancels lock-on in one motion.
  Moving while cancelling is therefore not possible by default; that is intended
- Zone sizes adjustable in settings
- Optional preset without touch: tap L = L2 (sent on release), L + Square = R1, L + Circle = L1
- Optional: a light-press modifier for the pressure weapon
- Do this in the pad layer (replacement for libpad), not in game code

## As built (`tree/vita/zoe/zoe_pad.c`)
- Used whenever no `--pad` script is given. The zones know nothing of the Vita and are tested on the PC (`tests/test_zoe_pad.py`)
- L and R need no change: the Vita reports them with the numbers the PS2 has for L2 and R2
- Which console it is says `_vshSysconGetHardwareInfo` (SceVshBridge), third byte: 40 and 60 PCH-1000, 80 and 82 PCH-2000, 70 and 72 PS TV (codes: PSVident).
  A "safe" eboot does not get it (0x80010058), so ours is no longer one, and VitaShell asks once more when it installs the app. Tried on a PCH-2000 (00822238);
  the PCH-1000 only in the PC test
- Rear panel of the PCH-2000: 0..1919 x 108..889. On the PCH-1000 the zone would be 384..1535 x 264..733
- Sticks: 20 of 127 around the middle count as the middle, from there on evenly to the edge. The game has its own dead part on top (not measured)
- While the system has the buttons (PS button, dialogs) the game sees none
- Checked on the console with buttons and touches sent by a tool: every zone, both sides of the first guard box, both sticks; lock-on, dash and slash
  in the first fight. The tool's L and R arrive only as L2/R2 of a pad with four shoulder buttons (`sceCtrlPeekBufferPositive2`), which count too;
  the console's own L and R are still to be tried by hand
- Not there yet: zone sizes in settings, the preset without touch, a light press
