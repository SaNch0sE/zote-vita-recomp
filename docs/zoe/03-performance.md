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

## Measured on the Vita (2026-12-25)
PCH-2001, 444/222 MHz, `tree/vita/bare` (logic only: no drawing, no sound), fast translation, first level. Game states equal
the PC's at every checkpoint, three recorded inputs. Limit at 50 updates per second: 20 ms; goal for logic alone: 12 ms.

Passes 3001-3250, 3251-3500, 3501-3750, 3751-4000 and 4001-4250, median ms per pass:

| Step | | | | | |
|---|---|---|---|---|---|
| first run at 444 MHz | 23.5 | 20.5 | 15.9 | 18.6 | 14.3 |
| VU0 program without operand clamps | 21.6 | 18.7 | 14.9 | 17.3 | 13.1 |
| scratchpad flush as one native copy | 16.1 | 14.3 | 11.7 | 14.8 | 11.2 |
| scratchpad addresses resolved inline | 13.5 | 12.3 | 10.4 | 13.3 | 10.4 |

- Later in the level (passes 4251-6250): medians 7.7-12.6 ms, 95 % of passes under 16 ms, slowest single pass 26 ms
- Profile after these steps: VU0 program 26 %, 0x459968 12 %, hardware registers 3 %
- The PC's profile does not show this: on the PC the registers and the VU0 program look equally cheap. Use `--sample`
- With drawing, passes 3001-3250 and 3251-3500 (average, waiting for core 1 taken off): 19.1 and 17.2 ms
- 0x459968 writes the head of a material's packet into the scratchpad, 570 times a pass with 40 stores each: 23,500 of the 26,000
  scratchpad accesses that need a call. Written natively (`zoe_packet.c`): 15.9 and 14.8 ms. All 59 memory hashes of three runs are equal
- Not measured yet: Tempest, the fixed guest address

- Passes 3751-4000, the heaviest so far, sound in real time: core 0 works for about 20.5 ms (22.7 less 10 % of waiting), core 1 for 20.3, the GPU for 19: all
  three at the limit. VU0 program 17 %, no other function over 8 %. With `--snd 0` the sound driver's steps are on core 0 too and
  count for the sleeping thread (`fn_00489b40`, SleepThread): 10.5 % there, 4.7 % in real time

- VU0 program, 2026-12-26, worked out on the PC, **not yet measured on the Vita**: estimated 2.8 to 1.9 ms a pass (passes 3001-3250; the
  model says 2.8 for the old code, the profile about 3). Results are the same bits: 126,000 runs of the old and new ARM code
  in an emulator, and 25 memory hashes of the whole game. 5,500 calls a pass:
  - all 21 routines were one function: each call saved 25 registers and searched for its address. Now each is called directly
  - matrix push and pop (2,700 a pass) copied number by number; now a row at a time
  - matrix products (1,800 a pass): written for this processor, 330 to 160 cycles
  - box in view (660 a pass): shared sums made once, all corners' tests together (`zoe_vu0_box.c`)
  - flags for the next reader were worked out at each end; the game has no such reader
- Pieces of explosions, 2026-12-26, also **not yet measured on the Vita**: `fn_00433130` (sparks), `fn_00433e70` (spinning
  triangles), `fn_00432840` (flying ones) and the matrix product they call, 25 % of core 0 in passes 3751-4000: about 660 sparks
  and 860 spinning pieces a pass. Written natively (`zoe_debris.c`): model cycles a piece 1147 to 178, 1059 to 285, 189 to 152;
  at most 2.9 ms a pass. 3,000 runs on random memory (also infinities, NaN, -0) and 25 hashes of the game are equal
- `fn_00200370`, 5.8 % in the profiles, is no work of the game: `--timing` hashes the memory every 250 passes
- The city outside the hangar is one object of 1961 parts, walked every pass (`fn_00450308`): 911 have nothing to draw, 905 are out of view, about
  145 are drawn. The walk, its matrices and the test of each box were 27 % of core 0 there and nearly nothing in the first level. Written
  natively (`zoe_parts.c`): the matrix in use is a pointer, not a copy on a stack; whatever may be in view goes through the original. First
  fight outside, passes 10501-12500, average 21.2 to 20.3 ms a pass, core 0 waits 0.6 to 1.4 ms for core 1, which is the limit now. The
  memory is equal at 133 checks on the PC and, before and after, at all 50 on the Vita; only the virtual time differs (fewer loop ends)
- View test: outside, 230-320 of 1100-1350 draws a frame are wholly beyond an edge of the picture (more than half of the effects, a tenth of the
  models' groups). Leaving them out (`--cull`, on) saves core 1 only 0.2 ms, because an effect's corners must be read to know, and core 2
  0.4 ms; the pass 20.9 to 20.75 ms. Four pictures with and without: two equal, two with 39 and 62 pixels 1 to 11 levels (of 255) off
- A recorded model's groups were 360 bytes each, and a thousand are read every frame. With only what is not of the moment they are 128 bytes
  (four cache lines): draws 0.2 ms, state 0.1 ms less on core 1, the pass 0.2 ms. 21 pictures on the PC equal
- Four big transfers a frame send texture sheets that take turns in the same GS memory (320 KB), and nobody reads three of them: the textures
  made of them are known by version. A sheet that comes a second time is kept once (8 places of 200 KB) and its blocks only say where they are;
  the bytes follow when something reads them. Uploads 1.70 to 0.91 ms on core 1, the pass 0.5 ms. A sheet in use is not replaced: without
  that rule a busier part of the fight got slower. 21 pictures equal
- Core 2 looks at the models and sheets of the frame before ahead of the drawing (8.7 ms of work a frame), but both started at the first one and
  went on side by side: of 236, 36 were done twice and 70 by core 1. Marking what is taken changed nothing. Now the big sheets come first and the
  rest an eighth of the way in, and it goes on ahead when the drawing is close: checks on core 1 2.17 to 1.83 ms, the pass 0.1 ms
- The native walk over the city's parts still took 21 % of core 0: the arithmetic is little, but the next part's place stands in this one, so the
  memory is waited for 1961 times. The tree is the same every frame and all matrices are ready, so the order is kept, every link is
  checked again with the next eight on their way, and only the parts with something to draw are tested. Core 0 1.3 ms less a frame (0.9 of
  it now waits for core 1), the pass 19.6 to 19.2 ms. Memory equal at 133 checks on the PC and all 50 on the Vita
- Profile-guided build of the translated code (GCC, `-fprofile-use`, recorded on the Vita from the title to the end of this fight): nothing, 19.62
  and 19.63 ms, with 14 % more code. Not kept. Counters written with `__gcov_info_to_gcda` have an empty summary, and GCC then takes all code
  for busy: it must be filled in before such a comparison means anything
- Slow memory path, counted in passes 3751-4750: 3,260 scratchpad accesses and 890 hardware registers a pass; 750 of the
  latter are `fn_00469860` starting DMA. Too little to be worth the work now
- How: `qemu-arm` runs both versions on the same input; its trace goes through `llvm-mca -mcpu=cortex-a9`. It knows neither
  cache misses nor the wait when a number moves from the float to the integer side: good for comparing, not for promises

## Drawing on core 1

First level, passes 3000-3500, 444 MHz; `--draw 2` logs what the thread is doing, sampled from core 2.

- A frame has about 3100 batches of 5 vertices, 12000 unpack commands and 14000 DMA tags. The cost is per batch, not per vertex
- 77 to 60 ms: a 9 KB buffer was copied for each batch; now two buffers change places
- About 1.7 ms: unpacked data is read where it lies
- No gain, removed again: NEON for the vertices, fetching the next list piece ahead (`pld`)
- The processor's own counters cannot be used: `libScePerf` does not load on a retail console
- About 87 % of the batches are in called model lists, and 99.9 % of their bytes are the same as the time before. They are
  decoded once and kept in vertex buffers, one draw per material: 3100 batches a frame to 170-700, 2500 draws to 800-1200
- Kept lists and textures are checked by a hash of all their bytes, once a frame. The reflection's matrix changes every frame and is
  read anew. Fetching ahead (`pld`) helps here: 11 to 7 ms
- Core 2 does those checks: when a frame starts it hashes what the frame before used, and is ahead of the drawing 99 % of the time.
  24-27 to 21-24 ms; `--ahead 0` turns it off
- Subtitles and small marks come as transfers of about 180 bytes that start inside a block. They went pixel by pixel and always counted
  as new textures (230 in 250 frames). Now in rows, with a version made from the block's contents: 21-25 to 13-17 ms in the cockpit scene
- With walls (since 2026-12-26) the first fight is heavier: 19.1-19.5 ms a pass (median), core 1 busy for 21.5; 27.2 and 30.2 before it
- A sheet is sent, others are laid over parts of it, and it is sent again in the next frame. So nearly every texture was examined block by
  block after each transfer, 7000-11000 blocks a frame, and 99.9 % were as before. Now each page has a sum over its blocks' versions that
  comes back when they do: textures 2.0-2.3 to 0.6-0.8 ms
- A transfer whose memory is still as it left it is skipped, and the places of the blocks of the last 32 are kept: 0.2-0.3 ms
- The library's small calls add up at 1000 draws a frame: vertex constants written directly, a texture's words kept for each palette and
  mode, the next group fetched ahead (`pld`). First fight: core 1 20.1 to 18.6 ms, a pass 17.4 to 15.8 (median)
- Corners of smoke and light, 5700 a frame at worst: each read and placed in one go (NEON, the same bits): 4.7 of 28.5 ms to 3.6
- Single sprites of smoke come as ten commands in 0x150 bytes each, in runs of up to 240: a run is read in one loop, all but its first and
  last two. 180-360 a frame in passes 3001-3500: core 1 15.2 and 17.2 to 14.4 and 16.3 ms
- All of this together with the GPU's part below, core 1 busy (ms per frame) in passes 3001-3250, 3251-3500, 3751-4000, 4251-4500: 18.1, 18.8,
  30.2, 21.5 to 15.2, 14.2, 22.3, 19.0; a pass (median) 18.7, 20.1, 25.9, 19.1 to 17.2, 17.3, 22.7, 16.3
- The two files that draw are built with `-O3` as ARM code (the rest is `-O2` Thumb): core 1 0.5 to 0.8 ms less in all five parts
- With sound core 2 has little time for the checks ahead: core 1 did up to 244 of 285 a frame itself. The game's thread now does some while it waits
  for core 1: this frame's from the end, then those the next frame will ask for. First fight outside, 16:9, `--snd 2`, passes 10501-12500: average
  21.5 to 20.2 ms a pass, 95 % under 26.8 to 24.9, core 1's own checks 2.8 to 1.7 ms (`--ahead 2` and without)
- Outside, most single sprites come each in a transfer of its own (0x180 bytes apart), so no run was seen; and word 7 of each, which no program reads,
  counts up, which ended other runs early. Now one that is like the one before it goes straight to the back end: 150-210 a frame, the same test 20.2 to
  19.9 ms, all 21 pictures the same on the PC
- Large copies out of the lists (144 quadwords for a batch of effects, 200-270 KB a frame outside) fetch ahead while they copy, not only at the start:
  2.2 to 1.5 ms, a pass 19.9 to 19.7 (`--snd 2`, 16:9)
- No gain, left out: the vertex constants written to one memory instead of two; the last palette of a place tried before the search
- A megabyte of models a frame was read outside to see whether they are the same. One that has been the same for 64 frames and was drawn in the last
  one too did not change once in 8800 drawn frames (a run of 11800 passes); those are looked at in every fourth frame (120-207 of 218-294 checks). Median of a pass 19.3 to 18.1 ms,
  core 1's own checks 2.2 to 0.9 ms (`--snd 2`, 16:9). 21 pictures are the same on the PC
- The steps of an animated texture are small pictures, each called 512x512, and a new one took 4 to 6 ms to read, two a frame at the start of the fight.
  Of a texture of 65536 texels or more only the part is read that the coordinates reach, if that is a 16th or less (powers of two from 64). Two runs of the
  build before differ by 0.02 ms in the median; against them (`--snd 2`, 16:9): 95 % under 0.35-0.39 ms less, 30.8 to 27.4 at the start of the fight; the
  median 0.06-0.08 ms more, for the part is worked out for each draw. Textures in use: 15-16 MB to 2-3.5. Four Vita pictures: at most 15 pixels differ, one
  by more than 8 of 255; 21 on the PC are the same
- The same with the coordinates rounded to 1/128: 12 draws a frame more, because models that share a sheet get parts of different sizes and are not merged
- Tried and left out: the settings worked out from a model's registers (texture, palette, blending, tests) kept in a table. 69 % of the draws found
  theirs, 1,000,000 compared, none wrong; but core 1 was 0.2 to 0.35 ms slower: reading the table costs more than working them out
- Core 1 works out what a draw needs, core 2 tells the GPU (`zd_gxm.c`, a ring of 1024 draws). The same build with `--split 0` (core 1 does both) and
  without: core 1 14.2, 13.4, 22.7, 14.1, 17.7 to 13.6, 12.6, 21.1, 13.1, 16.4 ms (passes 3001-3500, 3751-4500); core 2 has 2.3-3.9 ms of it. States
  and three pictures are the same. Core 1's other work gets slower by up to 1 ms, probably because both share the memory (not examined)
- With the fourth core for the sound and the checks ahead, core 2 does more than tell the GPU: core 1 reads the list and finds the textures, which has to
  follow the list, and hands each draw on as a copy (`later()`, `job_do()` in `zd_gxm.c`; of the constants only the rows that have changed); core 2 looks
  whether it is in the picture, works out state, constants and corners. Outside, 16:9, `--snd 2`, passes 10501-12500: core 1 busy 19.2 to 14.8 ms,
  core 2 6.5 to 13.1; 95 % of the passes under 23.5 to 21.9 ms, the median as before (18.2, 18.3), for that is the game's own time. The frames with
  most new models: 34.5, 29.9, 29.0 to 29.6, 25.3, 23.2. Six Vita pictures are the same with and without it (`--staged 0`)
- The queue between them is 128 KB, not more, since all cores share the second level cache, and the place of the next draw is fetched ahead: median and
  95 % 0.2 and 0.3 ms less than with 256 KB and without
- Order: solid batches may go to any group; blended and second passes stay behind the batch they followed
- Smoke and sparks: one batch per sprite, each with its own matrix, 720 of the 760 batches left at pass 3400. Their corners are put in
  place on the processor, so they need no constants and join: 1195 to 612 draws a frame
- The game sends about 200 lists a frame, all at once. Core 1 is woken only when it sleeps: 1 ms a pass on both cores
- What a function costs may be somewhere else: the sampler counts a native helper for its caller unless it has a name of its own

- The Tempest fight (`--stage 1b42`, 16:9, `--snd 2`): from pass 4500 on a pass took 33 to 35.5 ms, with 3200 draws a frame. What is hit flashes: the colour of its
  material goes to 8, 0, 0 and back in six frames. Each step made the model another one, and after 20 changes it was given up for good and decoded from then on: 47 lists,
  1858 batches of a few corners. Now the material is read anew at each drawing, as the matrices are, and does not count as a change. Passes 4501-5500, medians: 33-35.5
  to 16.5-20.8 ms, core 1 33-37 to 15.5-19.3, core 2 27-30 to 11-14; before pass 4250 as it was. 20 pictures on the PC, the flash too, against all lists decoded:
  at most 28 of 393231 bytes differ, where solid parts of one depth come in another order
- 24 lists of one or two batches still change in nearly every frame (a texture that moves) and are decoded
- The same fight with the sound in real time: 20.0-20.3 ms (full speed) in nine of eleven parts, the output never ran dry. Not in passes 3251-3500 and 3501-3750,
  averages 24.2 and 21.7: a volley of fire, columns of explosions and a building that breaks, 2000-3100 draws in the worst frames, 13 new textures in one of them
  (58 ms). A shorter burst at 4895-4902: 29 ms on core 1
- The GPU alone takes 12.5-13.9 ms there. On core 0 the largest part is the walk over the city's 1790 parts (953 view tests, all by the last order): 14.5 % of
  the samples. It has no name of its own in the sampler and counts for its caller, `fn_00450990`
- The scene after that fight (`--script 3000:354`), in the cockpit: 18.2-19.4 ms on core 0 while the others waited. While someone speaks the game decodes the speech
  once more, on the EE, to measure how loud it is in three bands, and turns each sample into a float with the compiler's library for doubles: seven functions, 18 % of the
  samples. As one native function (`zoe_voice.c`; the same bits, 2,013,228 samples on the PC): passes 3501-4250 18.2, 19.4, 19.3 to 15.9, 15.9, 16.0 ms (medians)

## Sound on core 2

- 70 s up to the first level: 0.8 ms per 5 ms step on average, 2.8 at most. 126 s with the fight and the cockpit: 1.2 and 3.4 ms,
  37 voices. 30 ms are kept ready; the output never ran dry
- It comes before the drawing's work there. With sound in real time, passes 2751-4250: 1.1 ms per step, 3.4 at most, never dry; telling the GPU takes
  3.3-5.8 ms a frame with the interruptions, core 1 waits 0.4-0.9 ms for it. A pass takes 20 ms (full speed), 21.9 in passes 3751-4000 (medians)
- The reverb's filters in NEON, and a voice's samples stored without the way through a core register (the A9 waits about 20 cycles for that):
  outside, 1.56 to 1.37 ms per 5 ms step (two runs in real time, so not the same play). The filters give the same samples as before: 180,000 on ARM code (Unicorn), 2,400,000 on the PC
- Speed tests use `--snd 0`: not paced, repeatable; the driver then runs on core 0, without mixing
- Outside, up to 39 voices, it is 1.56 ms per 5 ms step: 31 % of core 2. Runs with sound in real time do not play the same twice, so builds are
  compared with `--snd 2`: as `--snd 0`, with a thread that keeps core 2 busy for as long as the sound would. That alone makes a pass outside
  1.4 ms longer (16:9, passes 10501-12500)

- The fourth core is the system's, and with the CapUnlocker plugin a game may use it. `vita_spare_core()` finds out by starting a thread there; with it the
  sound and its disc reads move there, without it all stays on core 2. Core 2 then tells the GPU in 5.0 instead of 6.5 ms a frame; a pass is as long as
  before (`--snd 2`), for core 2 was not what it waited for. 12500 passes with sound in real time: never ran dry, 1.51 ms a step on average (core 2: 1.37)
- There the system's threads come first at the usual priority: 1082 of 50046 steps took over 5 ms, one 13.1. With priorities 80 (sound) and 112 (disc reads):
  314 of 50140, 6.8 ms at most, no voice block late. (64 to 191 as they are; counted from the default only 32 up or down are allowed)

## The GPU

First level, passes 3000-3500, GPU at 222 MHz; `--draw 3` measures it alone.

- Geometry costs almost nothing; the time goes to layers of smoke and light over each other: 750-930 of 1050-1200 draws are blended
- 34 and 37 to 21 and 22 ms: the pixel program in half precision, its scaling moved to the vertex program, no clamp where the output
  clamps anyway
- By leaving kinds out in turn, frame by frame in one run (22 ms in all): smoke 9.5, blended models 5, alpha test 3.5 (2 of it the second
  pass), all solid things 6
- Half of that smoke has alpha 0 at every corner. Draws that change nothing are left out: 21.4 and 22.4 to 14.9 and 18.2 ms
- Measured again with walls, passes 3751-4000: 24.6 ms. One texture of smoke (64x64, two versions) is 13 of them, what lies under the black
  bars 3; all other effects together less than 2
- The bars of a scene are drawn near its end. The tiles the last frame's bars covered are left out until they come; and triangles with alpha
  0 at all corners, one of them as large as the screen, are left out of their batches: 14.4, 17.5, 24.6 to 12.2, 15.0, 20.9 ms
- The bars' rows that are not whole tiles get the nearest depth first: 11.8, 14.3 and 20.1 ms
- The rim of the smoke texture, 30 % of it, has alpha 0: squares that show a whole texture are drawn as an outline of eight corners, found
  once for each texture and palette (80 % of the square): 14.3 and 20.1 to 13.6-14.0 and 19.0 ms. Up to 1 % of the pixels differ, by 1 or 2 of 255
- Fire and smoke close to the eye, passes 3256-3300 of the scene after the Tempest fight (`--stage 1b42 --script 3000:354`): 47 ms with 280 draws. They covered the
  screen up to 88 times, 66 of it one smoke texture of 64x64. A run of such effects is now held back until it ends; if it covers more than 30 screens it goes into a
  picture of 480x272 (about what the PS2 drew), tested against a copy of the depth so far, and that is laid over the frame once. Colour is kept multiplied by alpha
  and alpha is what is covered, so the layers come to the same: four pictures differ by 0.8-1.0 of 255 on average, 0.5 % of the pixels by more than 16, edges and thin
  arcs. Passes 3251-3500: 95 % 43.1 to 20.7 ms, average 20.1 to 18.3, median 16.9 to 18.2: storing the depth and one more scene cost about 1.5 ms, so runs below 30 screens
  stay as they were. `--small N` sets that number, 0 turns it off
- Single slow frames when an explosion starts: the game calls its texture sheets 512x512, and they reach over other textures behind them. When one of those is loaded,
  2 to 95 of a sheet's blocks are new, but all of it was read again: three sheets, about 20 ms. Now the number of each block is remembered for sheets from 256x256, and only new blocks are
  written into the texture there is, unless this frame drew with it already. Second half of the Tempest fight (`--stage 1b42 --script 3000:476`), passes 3639, 4427 and 4532:
  42-43 ms before, no longer among the slow frames; pass 3509: 71.0 to 50.7 ms (278 new models are left). Checked on the console with a test build: 31 mended sheets of
  passes 2701-4600, not a byte other than a full read. A frame the GPU has not finished may show the new blocks early, only where a model uses that part of the sheet
- The kept order of the walk over parts (`zoe_parts.c`) was of one tree. In the second half of the Tempest fight a second object of 277 parts is walked in each frame, not
  all with a matrix, and it wiped out the order of the city's 1791: both went the slow way. Four trees now, a new one is written down in a spare place first. Passes 3501-3750:
  median 22.9 to 21.3 ms, 95 % 26.7 to 25.4. Memory hashes of 46 states over two runs of 5800 passes are the same as before
- `vcgtq_f32` and the other comparisons of floats are not one instruction: without `-funsafe-math-optimizations` GCC makes four comparisons of the VFP of each, takes the
  numbers over one by one and waits for the flags. In the test of a part's box that was most of 600 cycles, for 954 parts a frame, and half the arithmetic less changed nothing.
  Now `vcgt.f32` in a line of assembly. Also: of those 954 matrices only 29 differ in more than the place, so the view times the turn is worked out once for each; no corner
  is multiplied out any more. Second half of the Tempest fight, passes 2751-4501, seven parts: median 0.42 ms less on average (16.4 to 16.1, 18.3 to 17.8, 21.3 to 21.0),
  memory hashes on the console and of 46 states on the PC the same
  The same in the renderer's test of what is out of view (`away` in `zd_gxm.c`), there for each vertex: core 2 has 0.5 ms a frame less to do
- No gain, removed again: half of that walk for the fourth core. The system takes that core away again and again: core 0 waited 1.3 ms for pieces that were interrupted, and the passes became
  0.5 ms longer. It is good for what is done ahead, not for what core 0 has to wait for
- No gain, removed again: textures in the GPU's own (swizzled) order
- Smoke outside was brighter than on the PS2. The GS cuts texture alpha * colour alpha / 128 to a whole number, and then what it adds to the picture; the GPU
  keeps the fractions, and up to 29 layers of smoke add them up. Draws with an alpha under 64 now get 1/128 less (`FAINT`). Pass 11366, mean blue: 65.5 before, 63.1
  now, 58.8 on the PC (a slightly different moment). To cut exactly takes the GPU 30-44 % longer; this takes 3-4 %
- To make up for that, outlines follow how faint the smoke is: where the texture has less than 128 / the colour's alpha there is nothing. One scan of a texture gives
  the outlines for 16 steps of it, for parts of a sheet too (explosions), with a hole for rings. GPU alone, 16:9, before / outlines / with `FAINT` too: passes
  11001-11250 22.0 / 22.0 / 22.9, 11251-11500 20.3 / 20.1 / 20.8, 12001-12250 (explosion) 14.9 / 14.6 / 15.0 ms. A pass takes as long as before (median +0.1,
  95 % +0.0 ms); one frame at the start of the explosion takes 31 instead of 28 ms
- New textures come in bursts, 512x512 ones took 4-8 ms each to put in lines, a table lookup per pixel. With NEON eight at a time (`zoe_blocks.h`), the next block
  fetched ahead: 23 textures in pass 12431 18.4 to 11.3 ms, that frame 49.1 to 42.2. Same bytes as before on emulated ARM code (Unicorn), same pictures
- The pause menu outdoors stood at the limit though nothing moves in it: its map is one list with 1064 references, and lists with more than 1024 were not kept but
  decoded each time, 532 batches. With room for 4096 it is one draw. Pass 21.2 to 16.6 ms, core 1 23.2 to 18.5 (16:9, core 2 as busy as with sound); pictures the same
- Heavy scenes ran in slow motion, which the PS2 never does: it leaves pictures out (01-game-facts.md, "Frame loop"). Here a VBlank came only when the game had nothing left to
  do, so it never missed one. `zoe_pace.c` lets one go by when the game is 40 ms or more behind real time; the game's own code does the rest, one picture for each. First half of
  the Tempest fight, a building falls down (`--stage 1b42 --snd 1 --draw 2`), passes 3345-3409, `--skip 0` / with it: 67 / 96 % of full speed, 30.0 / 20.7 ms a pass, at most
  641 / 72 ms behind. It makes nothing faster: about 30 pictures a second are drawn there, as before. A game in time is not touched: memory hashes of 116 states on the PC are the same.
  `--late N` tells every Nth pass that it is late, for tests on the PC
- When a building breaks its pieces are drawn one by one: 290 to 660 models a pass, and core 0 went from 18 to 28 ms. The whole path of a part in the picture (0x450308: exact box
  test, light, packet head) is native now, passes 3345-3409, core 0's own work: 28.2 to 27.1 ms. The matrix product (0x45CE20) and the places of loose pieces
  (0x453560, 0x4532B8) too, and a loose piece goes to the exact test at once: 27.1 to 26.4. The pass only became 0.5 ms shorter (30.5 to 30.0), core 0 waits for core 1 there.
  The product must leave its copy below the stack pointer as the original does: callers copy an unset fourth number from there into memory that stays
- Fire on buildings did not take the short way of smoke (runs of single sprites): its depth is moved by 20 towards the eye (word 42 of the 0x150 bytes), and only 0 was known there. So in
  passes 3345-3409 most of about 560 sprites a pass were decoded one by one. Now the short way moves the depth, too. The pass 30.0 to 29.4 ms, core 0 waits 0.9 ms less for core 1.
  38 pictures on the PC are the same byte for byte, three on the console but for the numbers of the overlay
- Texture sheets lie over each other in the GS's memory and are all sent again in every frame (688 KB, 11 transfers in a heavy one). Each pushed others out, so 2600 blocks got new
  numbers and about 175 at the edges were turned from one order of pixels into the other and back, for the same bytes as in the frame before. Now what a transfer leaves is kept
  (`again_as_before` in `zoe_draw.c`): the same transfer on the same memory only gets that result. Blocks written in seven frames 1225 to 126; core 1 busy in passes 3251-3500 of the Tempest
  fight 24.3 to 18.3 ms a frame, a pass while the building falls 28.2 to 27.6. 34 pictures and 30127 textures checked on the PC are the same
- While much is drawn (250 parts in the pass before) a part whose box is under 6 of the 960 pixels is left out, `--tiny N`. Its depth and "in view" are noted before that, so the game
  does not know: of the memory only packets and pointers to them differ. In the falling building 137 of 420 parts, 200 of them of one object with 235 single strips that never shows a
  pixel there; pictures at three moments are the same. A pass 29.4 to 28.2 ms
- No gain in the falling building, removed again (a pass 27.6 to 27.7 ms each time, the runs repeat within 0.1 to 0.2): the translated code laid out by how often each branch was taken
  in four scenes (`layout_apply.py --branches`, 27.6), and a quick test for parts well inside the picture in place of the eight corners (27.7). So neither the order of the code nor these sums
  hold core 0 up. What does is open: probably the memory
- Do not call `scePerfArmPmonReset` and its like on a retail console (3.74): the program crashed there, and after that no program could be started or installed until a restart
- Pictures a second with real sound while the building falls, passes 3345-3409: 31.9 before the last three changes, 33.6 with them; passes 3256-3489: 44.7. A pass that is drawn takes 26.5 ms,
  one that is left out 6.9
- What core 0 waits for is the memory. The same passes at 444 and at 333 MHz (`--clock 333`): its work goes from 26.6 to 32.4 ms, so about 17 ms are computing and 9 do not get longer with
  the clock. Core 1: 17 and 10. Nothing else takes core 0 (the system's count of its running time: 26.8 of 27.3 ms). A line that is not in the caches takes about 350 ns, one of
  several asked for ahead about 100; one or two items ahead is best, 8 or 16 ahead is slower again. The tables of addresses are no limit: reads over 400 pages cost no more than over 16
- So the falling pieces, which stand one behind the other, are asked for two ahead (0x4532B8): a pass 27.4 to 27.0 ms. The list and the kept models of core 1 too, the models in the
  order of the frame before (97 % come as foreseen): unpacking 3.4 to 2.6 ms, core 1 25.9 to 25.2 to 25.7 in several runs. With real sound, passes 3345-3409: 33.6 to 35.0 and 35.7 pictures a
  second. Memory hashes of 116 states and 18 pictures on the PC are the same
- No gain, removed again: a thread on core 3 that reads the 500 KB of code of this scene again and again to keep it in the shared cache; sending core 2 only what is different from the draw before
  (comparing costs more, 4.1 to 5.2 ms); the packets of the 420 parts recognised as a whole on core 1
- Core 0 without any drawing: 20.3 instead of 24.1 ms (profile). About 3.3 ms are the price of the memory and the cache it shares with the others
- Who fills the memory's time showed valgrind on the PC build, with caches as the Vita's (`--tool=callgrind --cache-sim=yes --I1=32768,4,32 --D1=32768,4,32 --LL=2097152,16,32
  --toggle-collect=zd_kick`; two runs, up to the scene and to its end, and the difference): of 78,000 lines a pass from the memory 49,000 were for "is it the same as before?", 1.5 MB a frame
  through a cache of 2 MB that all cores share. The sampled time did not show it: most of it ran on other cores, and what it cost was everybody's next look at the memory
- Now what was the same eight times has a quarter of it looked at in each frame, every time the next (`Check` in `zoe_draw.c`); if that differs all is read. 43,000 lines a pass. Passes 3345-3409:
  a pass 26.8 to 25.8 ms, core 1 25.5 to 23.7, and core 0, whose code is the same, 1 ms less. With real sound 35.0-35.7 to 37.6-37.8 pictures a second. A change of a few bytes could be seen up
  to three frames late (models older than 64 frames: about eight); in 4.5 million looks in eight runs (first level, outside, the ore, all parts of the Tempest fight) none was missed. Palettes
  and all else under 4 KB that is sent are read in full: there 985 small changes would have been. 48 pictures and 116 states are the same
- `--loop FROM-TO` (test aid, `zoe_stage.c`) plays the passes FROM to TO over and over: at the start of the main loop the main thread always stands at the same spot, so its registers and the
  32 MB of memory are all that is put back, and the buttons of `--pad` come again. With `--loop 3345-3409` the building falls for as long as it is to be measured. Two runs of ten rounds, the last
  five measured, without the passes that rewind: 25.07 and 25.07 ms (single runs through the scene: 25.8, and up to half a millisecond apart). Models and textures are all known by then, so it
  is 0.7 ms better than the first time through
- The walk over the parts was 5 to 6 ms of core 0 in the falling building: 2 or 3 objects of 1,200 to 1,500 parts in all, 300 to 700 of them not clearly out of view. Now what is found out
  about a part is apart from what is written: bunches of 24 parts are judged by core 0 and a thread on core 3 (`zoe_mate_vita.c`, only with CapUnlocker), each taking the next one; then core 0
  writes packets and results in the old order. The mate starts within 20 us, is as fast as core 0, but the system has the core for about a millisecond now and then: in a third of the
  walks it helps late or not at all. So nobody waits for it: a bunch that is not done is judged again. It writes only to memory of its own, so a late one spoils nothing
- By itself that won nothing: 1 ms from the mate, 1 ms lost by keeping the results. What then helped: the links are checked by both too, a part that is clearly inside the picture needs no
  eight corners (the test for "clearly outside" knows), and a piece too small to draw is dropped before its matrix is made. 25.07 to 24.48 ms (`--mate 0`: 25.41); 116 states, 48 pictures the same
- Fire and smoke are lists of single sprites, up to 870 a pass, each with some ten small functions and a packet of 336 bytes, of which all but 68 are as in the one before. Now the list is walked
  natively (`zoe_effects.c`), and in a run only a short form is written, 96 bytes at the place where the whole packet would be: the matrix and where the corners are. The drawing takes it as it
  is, or fills in the rest from the last whole one. 24.48 to 23.77 ms; 116 states, 48 pictures the same
- Most of those sprites come in pairs, the second as the first, then a pair with another texture: 490 of 800 in a pass went through all twenty commands, three programs and `batch()`. The
  layout of such a packet is fixed, so `lone_sprite()` now sets what they would have set: core 1 22.2 to 21.2 ms, 48 pictures the same
- Judging a part was calculation, not waiting for memory: a second go at the same bunch, all of it in the cache, took 52 of 66 us. In cycles: 600 to find that a part is out of view, 3,400 for one
  that is drawn, 1,150 to 1,600 of them to look through 13 lights in a list. Of the city's 954 parts none moves and 830 are out of view. So the box round each part is kept with a number made of
  its matrix, and four at a time are held against the sides of the picture; the lights are written down before a walk and looked through four at a time (300 to 400 cycles). 23.64 to 23.30 ms
- How deep a part out of view is and whether it is far is then not written. Is that ever asked? With other numbers put there in every pass (4 million times) the game's memory after 9,000
  passes of the Tempest fight and 12,000 of the first level was the same but for those numbers. The tests without a picture still have them right, to compare all of the memory
- `--loop` found a mistake that the PC could not: the draws in a pass were 1706.6, not 1714.7, because the NEON version read a table that had changed its shape. The number of draws has to stay
- The test over four parts now also says which are in view as a whole, which are far, and which are too small to be drawn, and takes parts that move too. Checked by doing every part again the
  old way: 3.4 million on the PC and 1.2 million on the Vita (its NEON half exists only there), no answer differed. Nothing reads the depth of the parts left out for their size either: with
  other numbers in it, the memory after 5,100 passes was the same but for those numbers. 23.30 to 23.14 ms
- The robots are trees of limbs, 152 in the test scene: some fifteen small functions for each are one now (`zoe_limbs.c`), with the VU0's own routines and every callback in the old order. It saves
  only 0.12 ms: what the profile showed as the function's own time was the VU0's maths, not the calls
- Four large trees are walked in a pass and there was room for three: each pushed out the one that came next. There are six places now, pieces that are hidden and shown again no longer make a tree a
  new one, a changed one is written down without a slow walk, and a walk no longer waits for the fourth core to finish the one before. 0.05 ms: a building that falls apart is in view with nearly all
  of its 277 pieces, and to draw a piece costs the same either way. That is what is left to make cheaper: about 2,500 cycles for each piece drawn, most of it matrices, one number at a time
- Two traps. The block that CAMERA points at is the start of the scratchpad, so what looks like a passing note of the box test is the next function's input. And the game now and then copies a word that
  a finished function left on the stack: the native code leaves the same words there, or no comparison of the memory would be worth anything
- What only the packet of a part is made of (its matrix to the picture, the light and the eye as it sees them) is calculated four numbers at a time once there is a picture. NEON rounds another
  way than the VU0: 262,000 parts were done both ways on the Vita, the largest difference is 5 in a million, no decision differs. It gained nothing at all, which was the lesson: a loop that does one
  part 2,000 times has everything in the cache and measures the maths, the walk waits for the memory
- So the city's walk reads less. Its 1,790 parts take four lines of the cache each, 200 KB in every pass, to find that nothing has changed. Now the box that is kept says first if a part can be in
  view; one that cannot, and that was at rest, is looked at in every eighth pass. 22.96 to 22.32 ms
- Late by up to eight passes was seen at once in the pictures: a building began to fall and was gone for a moment. It leaves the city by one link of a part with nothing to draw, and its pieces come as
  a new tree in the same pass. So the links of such parts are looked at in every pass, one line each, and all of it is for a while after a new tree. All 48 pictures are the same again. Without a
  picture everything is looked at every time, as before
- The game keeps its 200 drawing lists of a pass in a queue, and the interrupt of one that is done starts the next: six accesses to registers of the DMA controller, each through the general way that
  first finds out what the address is. In an interrupt no virtual time passes for them, so `sceDmaSend` does all six at once there. 22.32 to 21.75 ms on core 0. That the third core has to be woken for the
  lists was the first guess, and wrong: to let it look for them by itself gained nothing
- The 500 packets of a pass that are built in the scratchpad went through the general DMA code, made for every kind of transfer. One piece to plain RAM is now one copy: 21.76 to 21.59 ms. To fetch the
  place of the next packet into the cache ahead of time made it 0.3 ms slower and is not in
- The fourth core was handed a walk at the moment the game's thread wanted it, so the two shared it at best. A pass walks the same trees as the one before, and all the game's own work is done before its
  first walk, a small one. So the large ones are handed over there: 0.5 ms before the city is wanted, 4 ms before the building that falls. What they were judged with is kept (the view, the eye, the
  lights, the matrix above them); a walk where any of it is another is done as before. Every part was judged again at the moment of use on the PC: 1.6 million, none differs. 21.59 to 20.81 ms on core 0
- It still began 1.7 ms late on average, in half of the passes up to 6 ms. Its priority was 164, and the system's own threads on that core have 160. It is 96 now, after the sound (80). The test load that
  stands for the sound has the sound's priority too, and its length of today: 950 of every 5000 us, it was 1560. With the real sound 37.4 to 38.2 pictures a second
- Core 1's time was read wrongly for a while: it is noted when that core has nothing to do, and once it always has, the notes come in lumps of many passes. Over whole rounds it is 20.9 ms a pass, before
  and after all of this: it is the limit now, as much as core 0
- Each of the 1,560 draws of a pass was handed to core 2 with all that describes it, 240 bytes, most of it as in the draw before. Now core 2 keeps the last one and gets the 16-byte parts that differ, 3.7
  of 15. 1,058 to 797 KB a pass; core 2 18.75 to 18.42 ms, core 1 waits 0.3 instead of 0.9 ms for room, and spends most of that on the comparison. Checked with a sum of all of it on both sides: 1.4
  million draws, none wrong. That core 1 asks for core 2's progress less often gained nothing and is not in
- Up to 560 single sprites of fire, smoke and dust in a pass, 336 bytes of packet each. Now the fourth core makes the packets of all the lists of the pass before, from the first walk on, in a place of
  our own; the game's thread writes one tag that says where they are and how many. It is a tag no PS2 knows, the reader of the lists is ours. The fourth core writes nothing of the game's: what a particle
  notes about itself is noted when its list is used, so a wrong guess leaves no trace, and of a list that is half done the first half is used. Each packet was made again at the moment of use on the PC:
  83,000, none differs by a byte. Core 0 20.41 to 18.93 ms, core 1 20.5 to 19.5
- The first try gave the same pictures and did nothing at all: two lists are drawn before the first walk, and the note of the last pass was gone by then. A test has to say how often the new way was taken
- The time of core 1 in `--each` was noted only when it had nothing to do. It now counts what is going on, too: two runs differ by 0.01 ms, before by up to 2. It is 20.65 ms of a pass of 20.86
- The fourth core, which makes the packets of fire and smoke, now also leaves a note of four bytes for each: which material it has, whether it looks up the texture just as the one before, whether it is drawn at all. Core 1 goes by the notes: what a material comes to is found out once in a run, and sprites that are alike go to core 2 together, as two addresses instead of 160 bytes each. Core 1's part of these lists: 3.34 -> 1.97 ms a pass, its whole time 20.64 -> 19.97. With real sound this does not yet show: 44.3 pictures a second as before, core 1 is still busy all the time
- Effects that cover more than 30 screens go through a picture of half the size. 30 was a guess: at 42 screens this costs the GPU 2.3 ms more than it saves (17.9 and 15.7 ms a frame) and slows all cores through the memory. It is 50 now; smoke right before the eye (88 to 185 screens) is as fast as it was: median 13.9 ms, 95 % within 18.4
- Core 1 spent 5 ms of a pass on 230 packets that nobody had looked at: stones, shells and trails, drawn as a sprite is but with up to 60 corners. A hundred of them are flying stones, one and the same mesh, sent again for each because the VU has no room to keep it; and cut in two, as it takes 48 corners at a time. The corners are now converted once in a frame, both pieces to one draw, and stay where they are for core 2; what a material comes to is kept, too. What the way round the VU would have left in its memory is put there when something else follows. Core 1 20.1 -> 19.4 ms, core 2 18.5 -> 18.2, a pass 20.6 -> 20.2; more shows once the check for the small picture is right (next). 116 states and 48 pictures are the same
- Whether smoke goes through the small picture is decided by how many times it covers the screen, and that was wrong: two large meshes wholly behind the eye counted 2 screens for each triangle, 36 of the 42 "screens" in the scene of the falling building. So the depth was stored in every frame for nothing. Behind the eye is 0 now, the limit is 30 again (with the right numbers the best of 20, 30 and 50), the depth is stored from 27 on, and far below that only every fourth frame is looked at. The falling building: core 1 19.4 -> 18.4 ms, core 2 18.2 -> 17.1, a pass 20.2 -> 19.4. Smoke right before the eye: median 13.9 -> 13.1 ms, 95 % within 18.1 (18.4)
- What has more than 48 corners has a longer packet, and the fourth core left it to the game's thread. Its further pieces now go to a place of their own, and the DMA's tag "go on there" leads to them and back, so every reader of the list understands it. About 80 of 100 stones come from there. Core 0 19.0 -> 18.8 ms: less than hoped, as five lists of a pass are not begun when they are needed. 116 states and 48 pictures are the same
- In the fight as it is played, not in the loop, most of the frames that are late wait for core 1, and the two worst are those in which a building is changed for its pieces: about 200 new models in one frame
  (39 ms), 125 in another. The loop never shows it, for there they are known after the first round. A new model was drawn batch by batch while it was written down. Now those draws are held back, and it is
  drawn once at its end from what has been made of it, as in every frame after; if it cannot be kept, or something comes that has its place among the draws, those so far are drawn first, in their order.
  The three worst frames 38-42, 39 and 31-32 ms to 37, 36 and 31, with 1,931, 1,576 and 2,062 draws for 2,949, 2,465 and 2,152: less than hoped, most of the time is the reading. Pictures a second the same (47.8).
  Tested on the PC with every model new in every frame: 11 pictures the same as with kept ones; broken off 129,784 times: 21 the same as without holding back. In the usual check 47 of 48 are the same, one has 6 pixels
  that differ by up to 7 of 255 (the frame a model is new in)
Batches of a new model are held back while it is written down, and it is drawn
once from the finished groups. Worst frames of the Tempest fight 1 to 3 ms
shorter, up to a third fewer draws in them; pictures a second unchanged.
- After such a change the new models were compared in full in every frame for 64 frames, up to 360 of them by core 1 itself: just while the building comes down. 64 had been a guess on the safe side. Counted on the PC in four
  scenes, 1.9 million looks: of 5,912 changes of models that were there in the last frame too, 5,911 came in the first frame after they were written down, one after more than 32 frames, none between; those that come back after
  a gap are always compared. So it is 8 frames now. As played with sound, passes 3345-3409, two runs: 62 of 64 pictures drawn, before 60; 48.8 and 48.2 pictures a second, before 47.4; frames over 22 ms 13 and 9, before 15
  (with the change above, which alone made no difference there)
New models are compared in full for 8 frames, not 64: of 5,912 changes counted
in 1.9 million looks one came later than the first frame. Falling building as
played: 47.4 to 48.2-48.8 pictures a second, 62 of 64 drawn instead of 60.

## Models written down ahead (2027-01-02)

- Where an encounter begins, hundreds of lists are new in one frame, and writing them down took up to 50 ms. Nearly all have lain in the game's memory for seconds. Now core 3 (2 without the plugin) looks
  through that memory for what begins like a model's list, and core 1 writes them down while it waits for the next list (`zoe_prepare.h`). Nothing is taken on trust: the contents are compared when it is drawn
  for the first time, like those of any kept model, and what had to be supposed (solid palettes, depth written) is looked at then
- Factory 1 (`fa2`), the same game twice (`--snd 2`), passes 2300-5800: pass 3462 50.7 to 24.7 ms, 5567 58.5 to 29.6, 2464 57.6 to 26.2. Town 2 with real sound: the first encounter 35, 32, 33 to 32, 26 ms; what is
  left there are textures and uploads. The first frame of a place is not helped, the data is too new
- The search costs all cores 4 % while it runs at 512 KB a frame: it goes through a 2 MB cache that all share. So only for 250 frames after the game has loaded more than 200 KB, which voices do not reach; else
  32 KB a frame, which cannot be measured
- PC: `--prepare N` batches a frame (40 by default), 0 for none; `--new N`: a line for each pass with more batches than that written down when drawn. Vita: `--prepare 0`, `--find KB`; the last two numbers of an
  `EACH` line are those batches and core 1's time for what was prepared

## All places (2026-12-28)
Each of the 32 places of `scripts/tour.py` for 50 seconds of play by the robot (its story scenes, `s-`: 94), on the Vita at 444 MHz with sound, 16:9 and
the effects that read the picture. No crash, and all together **49.9 pictures a second at full speed**, 1.2 % of the passes over 25 ms. The robot flies, shoots and
fights, but not as well as a person: a player can meet heavier moments, such as the falling building in the Tempest fight (above).

| run | where | pictures a second | speed | over 25 ms | longest, ms |
| --- | --- | --- | --- | --- | --- |
| bs1 | bs1 play | 50.1 | 100 % | 0.2 % | 44 |
| bs1 | bs1 menu | 50.1 | 100 % | 0.0 % | 21 |
| ca1 | ca1 play | 49.9 | 100 % | 0.7 % | 49 |
| cb1 | cb1 play | 49.8 | 100 % | 0.9 % | 69 |
| ending | ending play | 50.1 | 100 % | 0.0 % | 20 |
| ending | ending scene | 50.1 | 100 % | 0.1 % | 222 |
| fa1 | fa1 play | 50.1 | 100 % | 0.6 % | 33 |
| fa1 | vr1 play | 50.1 | 100 % | 0.1 % | 103 |
| fa2 | fa2 play | 50.0 | 100 % | 0.7 % | 67 |
| fb1 | fb1 play | 49.6 | 100 % | 2.4 % | 81 |
| fb1 | fb1 scene | 49.0 | 99 % | 2.5 % | 137 |
| fb1 | fb1 over | 50.2 | 100 % | 0.3 % | 40 |
| gl1 | gl1 play | 50.1 | 100 % | 0.0 % | 55 |
| mt1 | mt1 play | 50.1 | 100 % | 0.3 % | 38 |
| mt2 | mt2 play | 49.4 | 100 % | 0.7 % | 96 |
| pk1 | pk1 play | 49.6 | 100 % | 6.0 % | 129 |
| ra1 | ra1 play | 50.0 | 100 % | 0.1 % | 62 |
| rb1 | rb1 play | 50.0 | 100 % | 0.1 % | 71 |
| rescue-ca | ca1 play | 49.9 | 100 % | 0.9 % | 49 |
| rescue-cb | cb1 play | 49.9 | 100 % | 0.7 % | 76 |
| rescue-cb | cb1 over | 49.9 | 100 % | 0.5 % | 50 |
| rescue-ta | ta2 play | 50.0 | 100 % | 1.1 % | 69 |
| rescue-tb | tb1 play | 49.6 | 100 % | 2.7 % | 77 |
| rescue-tc | tc1 play | 49.4 | 99 % | 8.1 % | 168 |
| s-fa1 | fa1 scene | 50.1 | 100 % | 0.0 % | 69 |
| s-fa2 | fa2 play | 49.9 | 100 % | 0.8 % | 115 |
| s-fa2 | fa2 scene | 49.9 | 100 % | 0.9 % | 98 |
| sh1 | bs1 scene | 49.9 | 100 % | 1.0 % | 64 |
| sh1 | bs1 play | 49.9 | 100 % | 0.4 % | 63 |
| s-mt2 | mt2 play | 49.3 | 100 % | 1.3 % | 30 |
| s-mt2 | mt2 scene | 49.9 | 100 % | 0.7 % | 80 |
| s-pk1 | pk1 play | 49.7 | 100 % | 4.7 % | 112 |
| s-pk1 | pk1 scene | 49.8 | 100 % | 0.8 % | 91 |
| s-sh1 | sh1 scene | 50.0 | 100 % | 0.1 % | 239 |
| s-st1 | st1 play | 50.1 | 100 % | 0.0 % | 22 |
| s-st1 | st1 scene | 50.1 | 100 % | 0.2 % | 221 |
| st1 | st1 play | 49.9 | 100 % | 1.3 % | 147 |
| s-ta1 | ta1 scene | 49.9 | 100 % | 0.4 % | 238 |
| ta1 | ta1 play | 49.3 | 100 % | 2.7 % | 99 |
| ta2 | ta2 play | 49.8 | 100 % | 1.6 % | 136 |
| tb1 | tb1 play | 49.8 | 100 % | 1.6 % | 152 |
| tc1 | tc1 play | 49.8 | 100 % | 3.1 % | 106 |
| vr1 | vr1 play | 50.1 | 100 % | 0.0 % | 22 |

The longest passes are mostly those in which many models and textures are new, often just after an area starts: core 1 has several hundred to get ready at once,
and core 0 waits for it (rescue-tc: 137 of 168 ms). The one in the ending (222 ms) is something else, core 1 does nothing in it. The 221 ms in s-ta1 are a black screen: an area is
loaded or a film begins (3 draws, no batches); those in s-st1 and s-sh1 are as long and probably the same. To make the table again: `args PLACE` for the settings, then `speed` with the logs.
