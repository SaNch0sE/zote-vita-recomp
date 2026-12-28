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
