# Game facts

**[scan]** = our own scan of the PAL disc. **[ZR]** = ZOE-Recompiled's notes, USA version, not checked by us.

## Disc [scan]
- Disc: Zone of the Enders (Europe) (En,Fr,De,It), an ISO of the user's own copy
- `SLES_501.11`, VER 1.00, PAL. 3,013,592 bytes,
  SHA-256 `1422981a965199f3b1bd43903c7336d0b0492ada5842e82fde1c072435de1830`
- `ZOE.DAT` at LBA 298 (USA: 300 [ZR]): 783 files. 535 `.pss` = 1,681 MB, `.pak` 198 MB, `.sdx` 36 MB, 22 stage `.bin`
- Of the `.pss`, 24 have a picture: 22 movies, 1,203 MB of MPEG-2. The others are voices only. The game itself never looks at the
  MPEG-2 data, only Sony's library does, so the port leaves it out (`tools/cut.py`, `src/zoe_cut.c`)

## Executable [scan]
- One segment 0x200000-0x4EB5CC, entry 0x200008, stripped, ee-gcc. `.text` 0x28F684 bytes (2.6 MB)
- 5,809 `jr ra` (roughly the function count), 2,845 direct call targets, 111 `jalr`, 245 other `jr` (likely switches)
- 359 VU0 macro instructions, 691 MMI
- PCSX2 GameIndex: only graphics settings for this game, no CPU/FPU clamp or timing fixes

## Stage overlays [scan]
- `stage/*/*.bin`, 1.5-3.6 KB. Straight-line code: one call to 0x43CF68, then N calls to 0x43C210(hash, function)
- Not PS2RC's Metrowerks `MWo3` overlay format. Handle natively by reading the (hash, function) pairs
- USA equivalents [ZR]: 0x43C8E8 and 0x43BB90. Both differ from PAL by +0x680; do not assume that offset elsewhere

## Graphics
- 8 VU1 microcode blocks in `.vudata` (0x4ADD20, 0x41D0 bytes) [scan]
- VU0 program, 0x658 bytes loaded at VU0 0x800, about 20 entry points [scan]. Matrix maths with a matrix stack in VU0
  data memory [ZR]. PS2RC's `vu/micro_gen.py` refuses VU data memory: extend it or hand-write it
- VU1 flow [ZR]: header UNPACK, MSCAL loads constants, jumps to the chosen renderer, then UNPACK + MSCNT per batch
- Draw pass is one actor (`DG_DAEMON1`, USA 0x44C980): a candidate hook boundary [ZR]
- Two 512x224 interlaced buffers [ZR]

## Frame loop [ZR, from static reading]
- KCEJ actor system, 9 priority levels; whole frame = USA 0x460350
- Pacing (USA 0x44C7D0, PAL 0x44CF30) skips drawing, not logic, when vblanks were missed. The display thread (PAL 0x44CE80) counts them at 0x49EA40; is that above 0 once
  a pass, one picture is left out and the pass does not wait. Vblanks must therefore be delivered in real time, or a slow scene becomes slow motion: `zoe_pace.c`
- Tempest boss: about 134 actors on one level

## Sound and streaming
- `IOP_MAIN.IRX` (189 KB) = Konami sound driver; `JSIFMAN` = messaging; `CDBIOS` = disc
- `IOP_MAIN` runs translated; the four `jsifman` functions it uses are our own code: 05-runtime.md, "Sound"
- `.pss` files also carry voice and cutscene camera/motion data [ZR], so they cannot just be skipped. PS2RC drops
  IPU (video decoder) data; the movies: 05-runtime.md, "Movies"

## Scripts
    7z x ISO SLES_501.11 MODULES          # into a scratch folder, not here
    python3 -I scripts/scan.py SLES_501.11     # instruction counts (offsets fixed for this ELF)
    python3 -I scripts/vu.py SLES_501.11       # VU blocks (rough: LQ counts include NOP-like words)
    python3 -I scripts/irx.py MODULES/*.IRX    # IOP module imports
    python3 -I scripts/dat.py ISO 298          # ZOE.DAT listing
    python3 -I scripts/ovl.py ISO              # stage overlays (LBA 298 built in)

