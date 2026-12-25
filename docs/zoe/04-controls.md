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

## Vita layout (chosen by the user 2026-12-23, untested)
| Vita | PS2 |
|---|---|
| L / R | L2 lock-on / R2 dash, burst |
| Rear touch, centred 1:1 box, held | R1 guard |
| Front touch, left third | L1 cancel lock-on |
| Front touch, right third: upper / lower half | L3 / R3 (our placement, just in case) |
| Everything else | unchanged |

- Rear box: square, side = full active height, centred; the strips left and right of it are dead so fingers can rest there
  (matters most on the OLED model). Compute it from `sceTouchGetPanelInfo`, do not hard-code it
- Guard is on while any rear touch is inside the box. To try: count only touches that start inside it
- L1 on the left: the thumb leaves the stick, so the player stops and cancels lock-on in one motion.
  Moving while cancelling is therefore not possible by default; that is intended
- Zone sizes adjustable in settings
- Optional preset without touch: tap L = L2 (sent on release), L + Square = R1, L + Circle = L1
- Optional: a light-press modifier for the pressure weapon
- Do this in the pad layer (replacement for libpad), not in game code
