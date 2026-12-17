# Game pack SLUS-20946 v3.00

This pack converts the PS2 version of Grand Theft Auto: San Andreas (NTSC disc SLUS-20946, version 3.00).
This project is not affiliated with, authorized or endorsed by Rockstar Games, Take-Two Interactive or Sony Interactive Entertainment.

The pack holds only our own code and the facts needed to work with that disc (addresses, sizes, checksums, file
names). It holds no game code and no game data: the converter makes everything game-derived on your PC, from
your own disc, and it never leaves your PC and your own PS Vita.
Third-party notices of the pack: [NOTICE.md](NOTICE.md).

## What you need

- A disc image of **your own** NTSC disc SLUS-20946, **version 3.00** (made with a PC drive; an ISO). Another
  version or region is refused with a message: the boot program's size and SHA-256 are checked. The check only
  tells the version; it does not prove ownership.
- A PS Vita or PS TV that runs homebrew.
- `libshacccg.suprx` in `ur0:data/` on the PS Vita.
- About 4 GB free on the memory card (the disc files the game reads, with all sound files).
- The converter (the repository's README: download the release, or build from source). Version 1.0 runs on
  Windows.

## Convert

Window: start the converter, pick the disc image and an output folder, press Convert.

Command line (from the repository folder):

```
python convert.py <your disc image> --out <output folder>
```

The converter makes a `.vpk` and a data folder. Install the `.vpk` with a homebrew file manager and copy the data
folder to `ux0:data/`, or let the converter upload both to your PS Vita over your local network (the upload
page asks for the console's address). The intro movies are not converted in version 1.0.

The settings file `ps2rc.cfg` in the data folder explains every setting (draw distance, fog, detail,
population, frame cap, anti-aliasing, controls, sound). The defaults follow the look of the PS2 original; the
frames-per-second counter is off. `session.log` in the same folder shows what is in effect.

## Saved games

Your saved games are kept in `ux0:data/PS2RCC001-saves/`, apart from the game's data folder
`ux0:data/PS2RCC001/`. The data folder can be replaced at any time (convert again, copy it anew, let the converter
upload it) without touching your saves. Do not delete `ux0:data/PS2RCC001-saves/`: that deletes your saved games.
To keep a backup, copy that folder to your PC.

## The public build compared with the developer build

The converter's build profile leaves out every module of the developer build that re-implements a function of
the game by hand. In their place:

- the game's sound driver and its VU0 micro program are translated from **your** disc on your PC by generic
  translators of PS2RC (the result is the same sound and the same arithmetic);
- the game's start-up code runs from facts in `pack.toml` instead of a hand-made copy;
- the game's own world update runs as translated;
- the native fast paths of some hot game functions and native versions of the render driver's state setters
  are not built.

Effects: the public build is **slower** than the developer build; everything in the settings file works the same.
The GPU programs are compiled on your PS Vita at the first start (it takes a moment once) and kept in a cache on
the memory card.

## Controls

The PS Vita has both sticks but no L2, R2, L3 and R3: the touch panels stand in for them.

| PS Vita | PS2 |
|---|---|
| Cross, Circle, Square, Triangle | the same |
| L / R | L1 / R1 |
| START / SELECT | START / SELECT |
| D-pad | D-pad |
| left stick / right stick | left stick / right stick |
| rear touch panel, top half, left / right | L2 / R2 |
| front touch screen, bottom half, left / right | L3 / R3 (stick clicks) |

The bottom half of the rear panel does nothing, so your fingers can rest there. Touches close to the left and
right edges are ignored (palms).

Port functions: **SELECT + L** shows or hides the frames-per-second counter (`show_fps` in the settings file sets
it at start). SELECT + R is reserved by the port. While these combinations are held they do not reach the game.
The PS button returns to the LiveArea.

### Change the controls

In the converter (page **Controls**) or later in `ps2rc.cfg` (section CONTROLS):

- `front_touch_triggers=1` - L2 / R2 on the top half of the front touch screen instead of the rear panel;
- `pad_touch_l3r3=rear` - L3 / R3 on the bottom half of the rear panel (left / right) instead of the front;
- `touch_x_margin` - the width of the ignored edge strips (panel units, default 100);
- `pad_deadzone` - the dead zone of the sticks (0 to 127, default 32);
- `pad_combo_block=0` - pass SELECT + L and SELECT + R to the game as well;
- `pad_layout=0` - the older layout: the four quarters of the rear panel are L2, R2, L3 and R3, no dead zone.

`session.log` shows the layout in effect.

### What the game's button prompts mean on the PS Vita

The game shows PS2 buttons. The PS2 actions below follow the public PS2 control lists of the game (game guides,
PlayStation section); the PS Vita column is this port's mapping.

| Action | PS2 | PS Vita |
|---|---|---|
| fire / attack | Circle | Circle |
| aim weapon, lock on | R1 | R |
| sprint / jump / enter or exit a vehicle | Cross / Square / Triangle | the same |
| crouch | L3 | front touch, bottom left |
| previous / next weapon or target | L2 / R2 | rear touch, top left / top right |
| look behind | R3 | front touch, bottom right |
| move the camera | right stick | right stick |
| accelerate / brake, reverse | Cross / Square | the same |
| handbrake | R1 | R |
| vehicle weapon / fire | L1 | L |
| look left / look right in a vehicle | L2 / R2 | rear touch, top left / top right |
| look behind in a vehicle | L2 + R2 | rear touch, top left and top right together |
| horn | L3 | front touch, bottom left |
| start / stop a side mission, landing gear | R3 | front touch, bottom right |
| radio station | D-pad Up / Down | D-pad Up / Down |
| special control (hydraulics, turret, tow truck arm) | right stick | right stick |
| rudder left / right in aircraft | L2 / R2 | rear touch, top left / top right |
| change the camera view / pause menu | SELECT / START | SELECT / START |

Every PS2 control of the game is reachable on the PS Vita. Cars with hydraulics and the bounce contest use the
right stick, as on the PS2.

## Licence

PS2RC License 1.2, see [LICENSE](../../../../LICENSE).
Never share a converted VPK or data folder, an `eboot.bin` built from the game, or any file from the disc - every
player converts their own disc.
