# How the game talks to the PS2

Found by running the PC build and reading the modules on the disc. Addresses are for PAL SLES-50111 1.00.

## Frame
- Frame function 0x460BE0, called forever by the main function; it updates 9 lists of objects (0x4AAD50)

## IOP
- No SIF RPC for the game's own modules: SIF commands plus status blocks in EE memory. Disc service and stream clock:
  comments in `src/zoe_jsif.c`
- On the Vita a thread (`zoe_read`, `zoe_snd_vita.c`) reads each piece of a file from the moment the game asks for it; when it is due, `disc_piece()` only copies it. With real sound a piece
  that is not there yet comes a millisecond later, again and again; with `--snd 2` the game waits, so that it stays the same each time. Reads over 50 ms are in the log (`disc: ... took`)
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
  the sound. Real time (Vita, the default): threads on the fourth core, or on core 2 without it (`--core3 0`), `tree/vita/zoe/zoe_snd_vita.c`; the game is then paced
- The driver's loading times are now real, so scenes start a little later than before 2026-12-26: scripted input has to follow
- Voices and movies stream in blocks of 16 KB. Before each block the game compares the voice's clock (+20, 5 ms ticks) with its own count
  of frames, and waits while the voice is more than 100 ms ahead. So a game slower than real time makes voices stutter: a block then
  comes 51 to 61 frames after the last one, not 32 or 33. Seen on the Vita in the cockpit scene, and on the PC with 22 ms charged per frame
- The cause was the pacing: of a frame more than 20 ms late, the rest was given up, and those losses added up. Now all of it
  is made up, but for stops over 300 ms (`tree/vita/bare/pace.h`, `tests/test_pace.py`). The log names blocks that come too late

- A block that comes late could stop a scene for good (cockpit, passes 5300-6100, three test runs of three on the Vita). It is a fault of the driver: a voice of
  one channel plays from two halves of 2 KB, its data is counted in pieces of 4 KB from the first half on. Dry for an odd number of halves, it loses 2 KB of
  the next block, and at the end of a voice waits for them without end (flag 0x40 stays, "played" stands 2 or 4 KB before the size). Now such a block is
  handed over when the first half is next. On the PC, with the last block made 0 to 950 ms late: stuck at 720 and 760 before, all 12 delays go on now
- `--timing 250` makes blocks late itself: every 250 passes it reads all memory for the STATE line and stops the game for a while. 7-17 late blocks a run with it,
  none in 12500 passes without it. So: no `--timing` to judge voices

## Movies
- 24 of the 535 `.pss` have video: MPEG-2, 512x384, 25 pictures a second, 22 different ones. The rest is voices and cutscene data
- The game's own player reads the file, takes it apart, asks Sony's sceMpeg for one picture at a time, uploads it as blocks of 16 x 16 and draws
  it with subtitles and fades. Only two functions of sceMpeg are ours, `sceMpegGetPicture` and `sceMpegAddBs` (`src/zoe_movie.c`)
- The pictures come from H.264 files that `tools/movies.py ZOE.DAT OUT` makes on the player's computer: 146 MB for all, SSIM 0.988 and 0.991
  in the two compared. Named after the first 16 KB of video; five movies share their first 4 KB. `--movies DIR` says where they are; without
  a file the picture is black and the rest goes on
- Vita: `tree/vita/zoe/zoe_movie_vita.c`, the hardware decoder, 4 pictures ahead. PC: an ffmpeg program
- The game uploads each picture twice (every pass), 768 blocks of 1 KB, in two halves of 192 lines to the same place. On the Vita the blocks
  hold only a stamp; the drawing knows it and lets the GPU read the decoder's picture. Reading video memory with the CPU took 100 ms each
- The game has two buffers for pictures and fills one again as soon as its upload is reported done, which is at once. Core 1 reads it later:
  the lower half showed the next picture but one. Now the game's thread waits for core 1 before a picture goes in (about 1 ms each); the log
  says so if halves differ
- A movie, voice or subtitle that has not begun after 50 passes without a disc read is given up (0x4397E0, state 9 at +36). The movie after
  the opening of a new game starts with 2 s of one dark colour, and its first 16 KB, which name the file, take longer than that: the
  screen stayed dark for good. Until the name is known the game now gets pictures of that colour, then the file catches up, two at a time
- The decoder keeps five pictures back: the first units give none, and the last five never come. The one before them stays for that 0.2 s
- The player's thread (0x435C68) calls its step function over and over, 730,000 times a frame when each turn counts 8 cycles: it is in
  `wait_loops`, as are its two waits for the DMA. Before: 107 ms a pass on the Vita. Now 20.0 (50 passes a second), cores at 10 to 20 %
- The player's queue of time stamps has 1,024 places and is emptied by where the video chip reads (D4_MADR): without that every movie
  stops after 40 s
- A replaced function gets only the arguments that the original reads: the translation leaves out the others

## Stages
- 0x20E678 changes the stage: name buffers 0x48FCE0 (current), 0x48FD00 (before), 0x48FD20 (next). File lists per stage at
  0x48FDA0. New game: `title`, `init`, `fa1`, then `vr1`. `ta1` is the Tempest stage (it loads `tmpst_arm.mts`)
- `--stage 1b42` (a test aid, PC and Vita) starts a new game in the Tempest fight: `init.scx` still has the makers' list of stages, routines that set the story,
  the weapons and the stage; the option makes it call the one at that offset. Others: 1ae9 `ta2`, 1b81 `fa2`, 1bc7 `gl1`, 11bc-1b80 the rest,
  all in `scripts/tour.py`
- `--story N` (a test aid, with `--stage`): the state of the story the routine sets, instead of its own. A place picks its scene, squads and enemies by it (0x200D10 reads it): `--stage 1a9d --story 10`
  is the first visit to Town 2, a scene of 64 s and 5 squads, up to 490 models a pass on the PC; the routine's own 16 gives 6 squads and at most about 390
- `--script PASS:OFFSET` (a test aid too) runs a routine of the stage's script at that pass, as the game would (0x43C958): what follows a fight without
  winning it. In `ta1`: 476 the second half of the Tempest fight, 354 the scene after it. `scx` offsets are those the script passes as routines
- `--robot 1` plays by itself (`zoe_robot.c`): skips scenes, answers questions, flies about and attacks, never loses energy; `--robot 2` watches the scenes; `--robot 3` never attacks, so a crowd gathers
  (`crowd-tb1`: the first visit to Town 2, the heaviest fight known). `--robot 4`: the same, with the pause menu open from pass 5850 on (`menu-tb1`). `--robot 5`: a crowd first, then
  from pass 4600 on it is fired at, low over the houses (`war-tb1`): encounters, fire, houses that break.
  It goes by 0x48F870 (byte, 1: a scene runs), 0x49C01C (pause menu open), 0x49C884 (GAME OVER) and the player's object at 0x48F814 (energy: float at 0xCAC)
- **All places at once, before every release and after every bigger change:** `docs/zoe/scripts/tour.py run` plays 32 places on the PC (84 s with 10 cores) and says
  which stop, stay black or never load (39 places since 2027-01-02, with invisible enemies, `camo-tc1`, and the virus, `s-fb1`); `compare` finds what is no longer the same as in an earlier run, bit by bit; `speed` makes the table of pictures a second
  from logs of the Vita. Not covered: what only a won mission leads to, and the movies between places
- Putting another name in 0x48FD20 loads that stage, but the story still plays the first scene: a later fight also needs
  the story state. Stages that expect earlier textures stop at 0x45A2F8 ("Cannot Find Texture")
- Stage programs are straight-line registration code loaded from the disc; a small strict interpreter runs them
  (`src/zoe_stage.c`)
- They must not go through the cache of `rc_dispatch`: one function serves every address, and the cache hands out the function without
  the lookup that notes the address. A stage loaded where it had been before then ran the program of the stage in between. After the
  training the first hangar had the training's list of object types: no item box, so no Metatron Ore, no arrow and no way out
- What happens in a stage is in its script, `stage/<x>/<x>.scx`: a stack machine (0x43C9C8). Commands are hashes, looked up in the list that
  the stage program made (0x49E8B0, number at 0x49E8AA); one that is not in the list is skipped without a word (0x43C250)
- First hangar: item box at (-500, 150, -1000), then the exit, a sphere of 1,000 around (510, 1500, 1540), the hole in the ceiling

## VU0
- One program of 0x658 bytes at VU0 0x800, chain at 0x4B1880, 21 entry points: 4x4 matrix products, clip tests, and a
  matrix stack in VU0 data memory with VI14 as the stack pointer
- It runs thousands of times per frame in a cutscene: a first candidate for hand optimisation

## Collisions
- The level's walls are a tree of boxes with polygons (root in 0x49EA2C); 0x4493F0 tests a body with a radius against it and keeps
  up to 4 contacts at 0x70003EE0, 0x448E38 turns them into the vector that pushes it out
- "Is the point inside the polygon" (0x446CA8, 0x446D78) reads the signs of four cross products from VU0's MAC register. The
  runtime did not have that register until 2026-12-26: every wall let everything through

## The start
- Up to the first logo the game makes about 180 reads, nearly all of 2 KB, and looks for each only once a frame: 650 frames, 13 s, in which nothing is
  computed or shown. Until the game's first texture is drawn it is therefore not held to its clock (`vita_hurry`), and the sound driver runs by the
  game's clock instead of the real one, unheard. What the game does is the same. Each frame waits until the driver has done its steps and
  its reads (`vita_hurry_wait`), or the game would go round hundreds of times more, waiting. Logo 2.6 s after the start, before that 14.7 s
- Meanwhile `tree/vita/zoe/zoe_load.h` is shown, shapes only; `docs/zoe/scripts/loadpic.c` draws it on the PC. The graphics start before the program is read
- The LiveArea's pictures are drawn with the same shapes: `docs/zoe/scripts/livearea.py` makes `tree/vita/zoe/livearea/*.png`, and `build.py --draw zoe` packs them.
  What the Vita shows before the program runs (`pic0`) is the loading picture at its start
- A page that is open on the Vita stays as it was when the app is installed again: close it (peel it off) and open it anew. `content-rev` in `livearea/template.xml` counts the changes

## Testing on the PC
- `--timing 250` logs the real time per main-loop pass and hashes of the guest memory. The same input gives the same hashes
  every time, so they compare two builds; `--dump PASS:FILE` finds what differs
- `--memcard DIR` is needed: without a card the game stays on the memory card check
- `--date 1` gives the game the real date (PC and Vita; `--clock` is the Vita's processor speed); without it every run has 26/10/2005, 12:00 in Japan
- An empty card slot answers -11. The game takes -10 for "card changed" and closes its save window then (every 15 passes it asks)
- Start is a plain pause until bit 10 of 0x48F8A4 is set (later in the story), then the menu. SAVE there needs area 1 (0x48F891)
- `--pad` bits: Start 0008, Up 0010, Right 0020, Down 0040, Left 0080, L2 0100, R2 0200, L1 0400, R1 0800,
  Triangle 1000, Circle 2000, Cross 4000, Square 8000
