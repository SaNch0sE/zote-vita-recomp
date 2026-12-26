# How the game talks to the PS2

Found by running the PC build and reading the modules on the disc. Addresses are for PAL SLES-50111 1.00.

## Frame
- Frame function 0x460BE0, called forever by the main function; it updates 9 lists of objects (0x4AAD50)

## IOP
- No SIF RPC for the game's own modules: SIF commands plus status blocks in EE memory. Disc service and stream clock:
  comments in `src/zoe_jsif.c`
- Sound status block, 32 bytes, sent every 5 ms (IOP_MAIN 0x1000): +4 flags, +12 bytes played per channel, +20 ticks of
  5 ms played. Flags: 0x80000000 set by the game with every command and gone when the driver has taken it; 0x2000 a
  stream block is being fetched, 0x40 a stream plays, 0x4000 a bank is being loaded
- `sent - played` below 18 KB makes the game send the next 16 KB; cutscene frames also follow the +20 clock

## Sound
- The game's own driver, `IOP_MAIN.IRX` (module "SOUND"), is translated to C like the game and runs unchanged on the IOP
  runtime (`src/zoe_sound.c`); no code of it is in this repository. Its clock is a 5 ms hardware timer = 240 samples
- Commands: one word, through JSIFMAN. `00...` effect, `01...` music and banks, `C0...` load a bank from a disc sector,
  `F2` stream size / 16, `F3` address / 16 of the next 16 KB, `F4` open a stream (channels, rate), `FA` volumes, `FF` control
- JSIFMAN functions it uses: 4 command handler, 9 (EE, IOP, bytes) IOP to EE, 17 (IOP, EE, bytes) EE to IOP, 12 release
- SPU2: 4-point interpolation, effect sends and the "hall" reverb (`tree/src/audio`). Not there: noise, pitch modulation, raw
  PCM streams (logged if the game ever starts one; not seen yet)
- Two clocks. In step with the game's time (PC, and `--snd 0` on the Vita): runs repeat bit for bit, `--snd-wav FILE` keeps
  the sound. Real time (Vita, the default): threads on core 2, `tree/vita/zoe/zoe_snd_vita.c`; the game is then paced
- The driver's loading times are now real, so scenes start a little later than before 2026-12-26: scripted input has to follow
- A movie that is not skipped stops after some seconds (17 blocks of sound in one test): there is no video decoder yet, and the game waits for the picture

## Stages
- 0x20E678 changes the stage: name buffers 0x48FCE0 (current), 0x48FD00 (before), 0x48FD20 (next). File lists per stage at
  0x48FDA0. New game: `title`, `init`, `fa1`, then `vr1`. `ta1` is the Tempest stage (it loads `tmpst_arm.mts`)
- Putting another name in 0x48FD20 loads that stage, but the story still plays the first scene: a later fight also needs
  the story state. Stages that expect earlier textures stop at 0x45A2F8 ("Cannot Find Texture")
- Stage programs are straight-line registration code loaded from the disc; a small strict interpreter runs them
  (`src/zoe_stage.c`)

## VU0
- One program of 0x658 bytes at VU0 0x800, chain at 0x4B1880, 21 entry points: 4x4 matrix products, clip tests, and a
  matrix stack in VU0 data memory with VI14 as the stack pointer
- It runs thousands of times per frame in a cutscene: a first candidate for hand optimisation

## Collisions
- The level's walls are a tree of boxes with polygons (root in 0x49EA2C); 0x4493F0 tests a body with a radius against it and keeps
  up to 4 contacts at 0x70003EE0, 0x448E38 turns them into the vector that pushes it out
- "Is the point inside the polygon" (0x446CA8, 0x446D78) reads the signs of four cross products from VU0's MAC register. The
  runtime did not have that register until 2026-12-26: every wall let everything through

## Testing on the PC
- `--timing 250` logs the real time per main-loop pass and hashes of the guest memory. The same input gives the same hashes
  every time, so they compare two builds; `--dump PASS:FILE` finds what differs
- `--memcard DIR` is needed: without a card the game stays on the memory card check
- `--pad` bits: Start 0008, Up 0010, Right 0020, Down 0040, Left 0080, L2 0100, R2 0200, L1 0400, R1 0800,
  Triangle 1000, Circle 2000, Cross 4000, Square 8000
