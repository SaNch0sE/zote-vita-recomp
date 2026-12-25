# Performance

## Budget
Logic appears to run every vblank and only drawing is skipped, so on the main thread (PAL):

    50 x logic ms + drawn fps x draw ms < 1000 ms per second

| Logic per update | Left per drawn frame at 30 fps | Verdict |
|---|---|---|
| 8 ms | 20 ms | comfortable |
| 12 ms | 13 ms | feasible with a good native renderer |
| 16 ms | 6.7 ms | very tight |
| 20 ms | 0 | needs logic rewritten |

- ZOE's real number is unknown. **Measure it first.** The verdicts are our judgement
- 30 does not divide evenly into 50: consider a locked 25, or the USA version (60, but 20% more logic work per second)
- Half-rate logic would touch movement, animation, AI and timers: last resort

## Evidence (reported by each project, not measured by us)
| Port | Result |
|---|---|
| San Andreas, PS2RC-Vita 1.0 | 15-20 fps in the city, no hand-written native functions |
| Celosia, riding, real Vita at 444 MHz | 42-54 ms per frame; game thread 35-44 ms CPU |
| Unnamed RPG on PS2RC, real Vita | 63-74% game speed, 68-81% with PGO |
| ZOE-Recompiled 1.1.0, i7-1165G7 | 50-59 fps in normal fights, 30-37 in Tempest (emulates more of the PS2) |

The original ran at 60 fps according to 2001 reviews; we have no measurement.

## Optimization ideas, in rough order
1. VU1 renderers as GXM vertex shaders; hook at the draw pass; cache converted meshes and textures
2. Native versions of hot functions, chosen from device profiles
3. Whole-build PGO (PS2RC-Vita PR #2): +5 to +7 points of game speed in the RPG port
4. Code size and layout: translator levers, cold/hot ordering
5. Threads: game on core 0, rendering on another core. Extra workers often lost speed in the RPG port; measure each

## Rules from the Vita notes
- Game-visible floats: VFP in round-to-zero + flush-to-zero. NEON rounds differently; use it for render-only data
- Do not read GPU memory from the CPU (about 100 MB/s)
- Each GXM scene costs about 0.5 ms of GPU time: merge render passes
- Alpha-test discard and stacked transparent layers are expensive (explosions, beams, glow)
- An emulator (Vita3K) proves correctness, not speed

## From our own ports
- Azahar: GPU knowledge (`docs/sgxd/`), CPU counters, late-frame skip. Native execution does not carry over (MIPS, not ARM)
- Sonic Adventure: GXM, pacing, settings and maker-kit code; also the path from recompilation to decompiled code
