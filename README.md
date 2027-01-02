# Zone of the Enders for PS Vita

The PS2 game *Zone of the Enders*, running natively on the PS Vita. It is a static recompilation: the game's program is translated
to code for the Vita ahead of time, so there is no emulator.

> **You need your own disc.** A script builds the app and the game's data on your computer from your disc image.
> This repository contains no game files.

**[Install guide](docs/zoe/INSTALL.md)** · [What works](docs/zoe/STATUS.md) · [Report a problem](https://github.com/SaNch0sE/zote-vita-recomp/issues) · [Technical notes](docs/zoe/README.md)

## State of the port

The game can be played from start to end, with sound, saves and movies: a player has finished it, without a crash.
An automatic test player goes through every area before each release.

| | |
| --- | --- |
| Speed | 50 FPS most of the time. It drops in the largest fights and when buildings collapse |
| Picture | the PS2's effects, including heat haze and blur; 3D in real 16:9 |
| Sound | music, effects and voices |
| Movies | played through the Vita's own video decoder |
| Saves | work like a PS2 memory card, stored on the Vita |

### Known problems
- Short stutters when many new things appear at once, mostly at the start of an area
- Menus and the display in fights are stretched to 16:9
- Once, a movie showed only its upper half. If you see that, please send the log

## What you need

- **The European version of the game** (SLES-50111), as an `.iso` of your own disc. The American version does not work yet
- **A PS Vita that runs homebrew**, with VitaShell and 1 GB of free space
- **A computer with Linux** to build it. Windows with WSL may work, but nobody has tried
- *Optional:* the [CapUnlocker](https://github.com/GrapheneCt/CapUnlocker) plugin. With it the game also uses the Vita's fourth CPU core

## Getting started

```
git clone https://github.com/SaNch0sE/zote-vita-recomp
cd zote-vita-recomp
python3 -m venv venv && . venv/bin/activate
pip install -r docs/zoe/requirements.txt
python3 zoe.py check
python3 zoe.py all "path/to/your disc.iso"
```

1. `check` tells you what is still missing on your computer.
2. `all` builds the app (a VPK) and the game's data into the folder `out`. It takes about ten minutes.
3. Install the VPK with VitaShell and copy the folder `zoe-vita` to `ux0:data/`.

The [install guide](docs/zoe/INSTALL.md) explains each step, the settings, and what to do if something goes wrong.

**Keep the files you build to yourself:** they contain the game.

## Controls

Everything is where it was on the PS2, except for the four buttons the Vita does not have:

| Vita | Action |
| --- | --- |
| **L** | lock on, change target |
| **R** | dash; burst while standing still |
| **Rear touch panel**, held | guard |
| **Left third of the screen** | cancel lock-on |

On the first Vita (OLED) only the middle of the rear panel guards, so you can hold the console normally.
On the Vita Slim the whole rear panel does. More in [04-controls.md](docs/zoe/04-controls.md).

## Reporting a problem

[Open an issue](https://github.com/SaNch0sE/zote-vita-recomp/issues), say where in the game it happened, and add the file
`ux0:data/zoe-vita/log.txt`. If you have started the game again since, add `log_before.txt` instead.

## For developers

| | |
| --- | --- |
| [Status](docs/zoe/STATUS.md) | progress by area, and every speed measurement |
| [Technical notes](docs/zoe/README.md) | how the game works, the renderer, performance, testing on a PC |
| [`tree/src/games/SLES-50111_v1.00`](tree/src/games/SLES-50111_v1.00) | the code for this game |
| [`tree/vita/zoe`](tree/vita/zoe) | drawing, sound, movies and controls on the Vita |
| [PS2RC-Vita's README](README-PS2RC.md) | the recompiler this is built on; its original text, unchanged |

The branch `zoe` is this port. The branch `main` is PS2RC-Vita as it was when the port began.

## Credits and licence

This is a fork of [PS2RC-Vita](https://github.com/SandstoneDev/PS2RC-Vita), the recompiler by SandstoneDev that makes it possible.

```
Based on PS2RC by SandstoneDev
https://github.com/SandstoneDev/PS2RC
Community: https://discord.gg/wV8x46ZTDu
```

Facts about the game came from the notes of [ZOE-Recompiled](https://github.com/Yaz-Myst/ZOE-Recompiled) and
[ZoneOfTheEnders-Recompiled](https://github.com/almost-drowned-rat/ZoneOfTheEnders-Recompiled); none of their code is used.
All projects this port learned from are on the [credits page](docs/zoe/CREDITS.md).

Free of charge, under PS2RC's [LICENSE](LICENSE). Third-party parts: [NOTICE.md](NOTICE.md).

*Zone of the Enders* belongs to Konami. This is a fan project, not connected with Konami or Sony.
