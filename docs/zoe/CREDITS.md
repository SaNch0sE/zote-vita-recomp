# Credits

Every project this port took something from: code, an idea, or facts. **A new source gets its line here in the same commit
that uses it.** "Facts" and "idea" mean that none of its code is here.

## Code in this repository
| Project | By | Licence | What |
|---|---|---|---|
| [PS2RC-Vita](https://github.com/SandstoneDev/PS2RC-Vita), [PS2RC](https://github.com/SandstoneDev/PS2RC) | SandstoneDev | PS2RC License 1.2 | the base of all this: translator, runtime, sound chip model, the Vita's GPU layer |

What PS2RC itself builds on is in [NOTICE.md](../../NOTICE.md).

## Facts and ideas
| Project | By | Licence | What we use |
|---|---|---|---|
| [ZOE-Recompiled](https://github.com/Yaz-Myst/ZOE-Recompiled) | Yaz-Myst | GPL-3.0 | facts: names of the game's Sony library functions, notes on how the game works, marked [ZR] in our notes |
| [ZoneOfTheEnders-Recompiled](https://github.com/almost-drowned-rat/ZoneOfTheEnders-Recompiled) | almost-drowned-rat | GPL-3.0 | facts: its notes about the game, for the USA version |
| [Celosia](https://github.com/HenryKun55/celosia) | HenryKun55 | GPL-3.0 | ideas: the layout of these docs and the status page; core 3 through CapUnlocker (used since 2026-12-26 for the sound); which code is slow on the Vita's processor (`docs/a9_sweep.md`). Facts: its measurements on a Vita |
| [PSVident](https://github.com/Freakler/vita-PSVident) | Freakler | see the repository | facts: which hardware code is which Vita model |
| [CapUnlocker](https://github.com/GrapheneCt/CapUnlocker) | GrapheneCt | MIT | optional, not included: the plugin that lets a game use the Vita's fourth core |
| [universal-ps2-recompiler](https://github.com/SandstoneDev/universal-ps2-recompiler) | SandstoneDev; PR #2 by bclarke123 | see the repository | facts: guide for porting a game, Vita hardware notes of PR #2 |
| [PCSX2](https://github.com/PCSX2/pcsx2) | PCSX2 team | GPL-3.0 | facts: how the PS2 behaves, the settings it needs for this game |
| [ps2sdk](https://github.com/ps2dev/ps2sdk) | ps2dev | AFL-2.0 | facts: the result codes of the memory card library, what an empty slot answers |
| [pcsx2_patches](https://github.com/PCSX2/pcsx2_patches) | PCSX2 community | none stated | facts: where the camera's constructor sets the horizontal scale (widescreen) |
| [azahar-vita-mh4u](https://github.com/SaNch0sE/azahar-vita-mh4u), a fork of [Azahar](https://github.com/azahar-emu/azahar) | SaNch0sE; Azahar team | GPL-2.0 | facts: notes on the Vita's GPU |
| [mh3-wii](https://github.com/Grarak/mh3-wii) with its copy of [Aurora](https://github.com/encounter/aurora) | Grarak; Luke Street | Aurora: MIT | facts: the Vita GPU's pixel mask takes the stencil test's result and needs a DF32M depth buffer |
| [sonic-adventure](https://github.com/SaNch0sE/sonic-adventure) | SaNch0sE | see the repository | ideas: asking for 444/222 MHz at the start, pacing, building with a profile (planned) |

## Read, nothing used so far
| Project | By | Why |
|---|---|---|
| [PS2Recomp](https://github.com/ran-j/PS2Recomp) | ran-j | the other possible base; PS2RC has its method of finding library functions from it |
| [tools-zoe](https://github.com/Joy-Division/tools-zoe) | Joy-Division | extractors for the game's files |
| [NFSCVita-PS2](https://github.com/valentinorzusa/NFSCVita-PS2), [RampageRE](https://github.com/jjmhalew/RampageRE), [AstraRecomp](https://github.com/mirou1611/AstraRecomp) | valentinorzusa, jjmhalew, mirou1611 | other PS2 recompilations |
| [daytona-arcade-recomp](https://github.com/alphanu1/daytona-arcade-recomp), [repentogxm](https://github.com/0xl0cal/repentogxm) | alphanu1, 0xl0cal | recompilations that run on a Vita; compared their speed |
| [vita-moonlight](https://github.com/xyzz/vita-moonlight) | xyzz and the Moonlight developers (GPL-3.0) | the Vita's H.264 decoder is started without loading a module |

## Tools
| Tool | Licence | For |
|---|---|---|
| [QEMU](https://www.qemu.org) | GPL-2.0 | running ARM code on the PC to compare results |
| [LLVM](https://llvm.org) (`llvm-mca`) | Apache-2.0 with LLVM exceptions | estimating cycles on the Vita's processor |
| [VitaSDK](https://vitasdk.org) | several, see NOTICE.md | building for the Vita |
| [FFmpeg](https://ffmpeg.org) with [x264](https://www.videolan.org/developers/x264.html) | GPL | converting the movies on the player's computer; a separate program, not included |
