# Tools and other ports

## PS2RC-Vita
- Python translator, R5900 to C, one C function per game function; built with VitaSDK GCC. Runtime replaces the EE
  kernel, Sony libraries, disc, pad and memory card
- Reusable: translator, HLE core, IOP recompiler, SPU2 model, GXM device layer (`tree/vita/hle/gxv*.c`), render thread (`gxq.c`)
- San Andreas only: `hle_w3d*`, `hle_render.c`, `hle_bl.c`, `packs/SLUS-20946*`, title ID and data paths
- `hle_mmio.c` discards VIF/GIF/IPU data: there is no generic GS or VU1 path
- Prebuilt converter is Windows only. Source is Python + VitaSDK; Linux not tried by us
- Read first: PS2RC `docs/PORTING_GUIDE.md`, `docs/ARCHITECTURE.md`, `docs/GAME_PACK_FORMAT.md`; the agent kit
  universal-ps2-recompiler; its PR #2 (22 Vita hardware notes)

## Base choice
- **Recommended: PS2RC-Vita.** Its translator does more to shrink and speed up code (width analysis, ABI mode, layout)
- **Alternative: PS2Recomp**, reusing ZOE-Recompiled and Celosia code. Faster start, probably slower on the Vita

## Licences (our reading, not legal advice)
- PS2RC License 1.2: free of charge only, credit block in README and release pages, PS2RC code keeps its licence, no game data
- ZOE-Recompiled, Celosia, NFSCVita-PS2, RampageRE: GPL-3.0, which looks incompatible with it. Use documented facts;
  do not copy their code into a PS2RC fork

## Ports
| Project | State |
|---|---|
| ZOE-Recompiled (USA, PC, PS2Recomp) | Playable start to finish. Key file: `ZOE-Recompiled/docs/notes/02_zoe_internals.md` |
| Celosia (Shadow of the Colossus, Mac + Vita) | Runs on a real Vita; many performance write-ups in `docs/` |
| NFSCVita-PS2 (NFS Carbon) | Reaches loading screen; draws the GS on the CPU |
| RampageRE | Vita build exists, not tried on hardware |
| AstraRecomp | Research, no playable games |
| Unnamed RPG on PS2RC (bclarke123's PRs) | Source not found; numbers quoted in PRs and notes |
| tools-zoe (Joy-Division) | Extractors for ZOE.DAT, models, textures, sound, movies |

No ZOE decompilation was found.

- [celosia](https://github.com/HenryKun55/celosia) (GPL-3.0: facts only, no code): Shadow of the Colossus recompiled for macOS
  and the Vita, with its own renderer. Its notes, not measured by us: about 42 % of the game thread's time is cache misses;
  the Vita's hardware data prefetcher is off, so only explicit prefetch helps; core 3 through CapUnlocker is tried with a small
  test thread at the start, then takes sound, loading and the log. Our docs follow its layout: status page, guides, measurements.

## Versions read
| Repo | Commit |
|---|---|
| https://github.com/SandstoneDev/PS2RC-Vita | c4e289f |
| https://github.com/SandstoneDev/PS2RC | 8cd56bb |
| https://github.com/SandstoneDev/universal-ps2-recompiler | b3994a6; PR #2 at 50945f3 |
| https://github.com/ran-j/PS2Recomp | 5f8756a |
| https://github.com/Yaz-Myst/ZOE-Recompiled | b6a11d0 |
| https://github.com/HenryKun55/celosia | 2d53c9f |
| https://github.com/valentinorzusa/NFSCVita-PS2 | d626c8f |
| https://github.com/jjmhalew/RampageRE | 4d53b79 |
| https://github.com/mirou1611/AstraRecomp | 15a7df2 |
| https://github.com/Joy-Division/tools-zoe | dea4081 |
| https://github.com/SaNch0sE/azahar-vita-mh4u | b6d7fdb |
| https://github.com/SaNch0sE/sonic-adventure | 9e79e44 |
