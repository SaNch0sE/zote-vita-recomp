# Renderer

Three layers, so that each can be checked against the one before:

1. `hle/host/gs_ref.c` (PC): the game's lists through an interpreted VU1 and a software GS. Exact but slow: the reference.
2. `zoe_draw.c` (portable): the same lists as draw calls. It knows the game's VU1 programs by their start address and does
   not run them. `zd_vertex` says in C what the vertex program has to do.
3. `tree/vita/zoe/zd_gxm.c` (Vita): those draw calls on sceGxm. The game's thread only queues where a list starts; core 1 reads the
   lists and works out each draw, core 2 passes the draws on to sceGxm. The context belongs to core 2 while a frame is open and draws are
   under way, to core 1 after `carried_out()`: it opens and closes the frames and makes the textures.

## What the game does
- A frame is a chain of short lists, each started when the one before ends, in one of two buffers that alternate.
  The game may write a buffer again once it comes round, so the game's thread waits only then.
- Models are strips of a few vertices with a texture each. Shiny ones are sent again for a reflection and a highlight.
- Textures are 4 or 8 bits with palettes, sent again every frame (about 370 KB), mostly unchanged.
- The new frame starts at the write to FRAME, before the clear.
- The state in front of a batch's vertices can be two packets in a row: texture and blending, then depth and alpha test. The menus
  need the second one: their windows hide each other by depth.

## Choices
- GS memory in 256-byte blocks, each with a number made from its contents. The same number: the same texture.
- A block stays in the order it was sent until something reads it in another format.
- Palettes are kept apart from the texels, because the game fades with palettes.
- Many materials repeat one tile of a sheet (the GS's "region repeat"): the tile becomes a texture of its own.
- Of a 2D picture only the lines used count: below them may be something else.
- Alpha is stored doubled, so that the GS's 128 is 1.0 and blending by the frame's alpha works as it is.
- Alpha test "colour only" for those that fail: two draws, one for each side.

- The menu's preview (weapons) is drawn into a third buffer (FRAME 0x1C0), its depth cleared by drawing into the depth buffer, then laid
  over the picture. Here it goes straight into the picture, the overlay is left out. Differences: the background does not shine through
  at a quarter, the preview is a third brighter. Only 0 and 0x40 count as a new picture: before, the menu would have shown half pictures
- The preview's clearing area, the pause menu's map and its selection lines are larger than their windows and cut by SCISSOR, elsewhere that is
  the whole picture. The Vita's own clipping knows only tiles of 32 x 32, so the window goes into the stencil (`window()` in `zd_gxm.c`) and
  what follows is drawn only there. The GPU's mask for single pixels is no way here: it needs a depth buffer of the format DF32M. Until
  2026-12-28 the map covered the picture from top to bottom. The preview with a weapon in it has not been seen on the Vita since
- A line between two points is sent in the very packet of a sprite (two corners); only the kind in the tag (word 49) differs. The quick ways for
  sprites took the guide line to a place on the map for one until 2026-12-28: a large see-through sheet beside the player. 18,945 pixels off, now 24
- After the preview the same memory (0x3800) holds the font: the overlay is known by address, width and format together

## Effects that read the picture
- Blur, glow, heat haze and the trails of lights all take the picture *before* this one, never the one being drawn: with two buffers taking turns,
  the texture is always the other one (TBP 0 while FRAME is 0x40, TBP 0x800 while it is 0). All 48,303 such draws in the 32 places of
  `scripts/tour.py` do. So the Vita hands the GPU the display buffer that is on the screen as a texture (`gxv_shown_tex()`), nothing is copied
- Which buffer that is, only core 2 knows, when it draws: core 1 marks the draw (`BEFORE` in `zd_gxm.c`)
- Three ways to mix: ALPHA 0x44 laid over (a sprite, or 256 lines each moved to a side by its own: haze), 0x48 added (glow),
  0x64 where the old picture's alpha is 0 (trails)
- Those lines are one row of the PS2's picture high. The Vita has more rows, so `rows_of()` makes a strip of each; as lines, half the rows stayed empty
- The trails' test counts on the GS cutting to whole numbers: the blur leaves alpha 1 everywhere, and 1 * 64 / 128 has to be 0
- `--behind 0` leaves them all out, to compare. The DRAW line in the log counts them ("from the picture before")
- Core 1 sends core 2 only what is new since the last draw. So what `lay()` changes in a draw, `job_do()` has to put back: with `lines` forgotten there,
  the lines after the first haze went out as triangles. A test with that ended in a GPU crash that took the console down, most likely by this:
  with it put back, the same place runs through (2026-12-28, never in a release).
  `one_pass()` now leaves out draws whose number of indices does not fit, and says so in the log
- Invisible enemies (`ZD_BEND`, Town 3 with story 26 and the scene of Factory 2) show the picture behind them, moved by their normals. At the end of a frame the game copies the whole picture to block 0x3800, and the
  next frame's enemies are drawn with that. Copied pixel by pixel in the GS's memory it took core 1 up to 200 ms, for a picture that never was there. Now the GPU copies it (`grab_now()`), into a
  texture of 480x272: the frame's scene is split, as for the small picture, so the depth has to be kept, which is decided a frame before. If the game leaves a picture out, the copy before is used
- The virus (from Factory 2 on) is a black sheet over the picture with a write mask, FRAME's FBMSK, that grows from 010101 to E0E0E0: only the lower bits of each colour are cleared, for 59 frames, again and again.
  Written whole it was a black screen. The GPU has no such mask, and the shader compiler on the console does not know `FRAGCOLOR`, so the frame's scene is split and each pixel reads itself from the
  frame's own memory (`bits_now()`)
- `ZD_BEND_EDGE` is not drawn; it never came

## Shiny metal
- Robots are drawn strip by strip, and each strip twice: its own texture, then a reflection laid over it (0x44). In that order no two draws go together:
  one part of a robot was 66 draws of three to nine corners, the largest 83
- If every strip covers what is behind it, all strips may come first and all reflections after them. What is hidden is hidden by its depth, and a reflection has the
  depth of its own strip, so it passes only where that is the one seen. 66 draws become 6 (`shiny()` in `zoe_draw.c`)
- The strips are sent as blended, too. They cover all the same: the palettes' alpha is 127 or 128 of 128, or 0, which the alpha test leaves out. 127 is at most 2 of 255 off
- While a model fades (alpha of constant 39 below 128) it is drawn in its own order. `--shiny 0`: always

## What core 1 leaves out
- A list is kept as a model while its contents stay the same. If only its texture changes, as in a film, TEX0 is read anew each time (`moves`, after the third change)
- Sprites go to core 2 in runs: smoke (3db) and fire (399). 399 without a texture, or drawn elsewhere than into the picture, is read command by command
- The transfers of a frame are remembered (`place()`): where from, where to, size. Those under 16 blocks, mostly the letters of a text, have a table of their own
- A model's leftovers in the VU's memory are written when something reads or writes there (`tail_put()`): the next model mostly covers them. New code that touches `vum`
  from 0x40 on has to call it first
- What is kept (models, their groups, lists, constants, vertices) stands on eight shelves (`shelf[]`), filled in turn. The shelf after the one being filled is emptied ahead of
  time: what is still in use there is recorded again, one model a frame, and the rest goes when nothing on it was used for four frames, so the GPU is done with it. Only if
  hundreds of new models leave no shelf free is everything forgotten, as it always was before. The `DRAW` lines say `moved` and `all forgotten`
- A sheet is read only as large as it was sent (`sheet_sent[]`): 168x132 is called 512x512, too, and what lies behind it are other sheets, which change. This holds while all
  coordinates of a draw stay inside. Such a texture is no power of two, so it is clamped, not repeated. `--sent 0`: as large as it is called

## Half a line up and down
The game draws every second picture (buffer 0) half a line higher, by the fraction in XYOFFSET, for interlaced televisions. The Vita part
drops the fraction, so nothing trembles there. The PC's pictures have it: compare only passes that are an even number apart

## Widescreen
- `--wide 1`: each camera's horizontal scale (+548, set in the constructor 0x451590) times 3/4, so more is in view at the sides
- 2D (HUD, text, the cockpit's lines) stays pulled wide; the lock-on markers follow the 3D
- Cost, PC run to pass 8350: 62,331 batches against 62,418 without it, so the game sends about the same. Vita: not measured
- PCSX2's patch is switched off for stripes in heavy charged attacks. None seen here in one charged attack (passes 8180-8530)

## Checking
- PC, exact pictures: `--shots FROM-TO/STEP:PREFIX`; the draw calls instead: add `--draw 1`; `--draw 2` checks textures too
- Vita: `bare/build.py ... --draw zoe`, then `--draw 1` and `--shots` in `args.txt`; the log has `DRAW` lines
