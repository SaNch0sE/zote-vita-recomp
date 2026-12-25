# Where it stands

*Updated 2026-12-26. Made from `status.json` by `scripts/status.py`.*

The game runs on a real Vita (test build) up to the first fight and draws the title menu and that fight. Much too slow yet, no sound, no real controls; nothing to install.

**6 of 21 areas done, 5 in progress, 10 to do.** Areas are not equal in size, so this is no percentage of the work.

## Program

| Area | State | Notes |
| --- | --- | --- |
| Translation of all 6,823 functions and the VU0 program | ✅ done |  |
| PC test build | ✅ done | boots, menu, first level's scenes, first fight, next area |
| Same results on the Vita as on the PC | 🔶 in progress | checked without drawing; not yet again with it |
| Tempest fight reached and timed | ⬜ to do |  |
| USA version | ⬜ to do | after PAL |

## Picture

| Area | State | Notes |
| --- | --- | --- |
| Exact reference renderer (PC) | ✅ done | to compare with |
| Display lists as draw calls | ✅ done | 0.00 to 0.26 % of pixels off in the places compared |
| Title menu, 2D | ✅ done | on the Vita |
| Models, lights, reflections | ✅ done | on the Vita, six places compared by eye |
| Particles, beams, HUD | 🔶 in progress | a fight and the cockpit compared on the Vita, six places by eye |
| Effects that read the picture (heat haze, blur) | ⬜ to do | skipped on the Vita |
| Widescreen | ⬜ to do | stretched to 16:9 now |

## Speed

| Area | State | Notes |
| --- | --- | --- |
| Game logic on core 0 | 🔶 in progress | first level 7.7 to 13.5 ms per update without drawing |
| Drawing on core 1 | 🔶 in progress | 13 to 25 ms per frame in the first level, the GPU about 22; goal 20 |
| Core 3 (CapUnlocker) | ⬜ to do | optional; sound, disc and log there |
| Profile-guided build | ⬜ to do |  |

## Rest

| Area | State | Notes |
| --- | --- | --- |
| Sound | ⬜ to do |  |
| Controls | ⬜ to do | layout chosen, see 04-controls.md; tests use scripted input |
| Saves | 🔶 in progress | memory card as files, not tried by hand |
| Movies | ⬜ to do | skipped |
| Converter for the player's own disc, installer | ⬜ to do |  |

## Speed measured on the Vita

444 MHz. One frame has 20 ms at 50 fps, 40 ms at 25 fps; each core has that much.

| Date | Where | Core | Time per frame | Build |
| --- | --- | --- | --- | --- |
| 2026-12-25 | title menu | core 1 | 249 ms | 4d103eb |
| 2026-12-25 | title menu | core 1 | 20 ms | pictures by blocks |
| 2026-12-25 | first level, passes 3000-3500 | core 1 | 75 ms | first 3D |
| 2026-12-26 | first level, passes 3000-3500 | core 1 | 60 ms | aee90dc: vertex buffers swapped, not copied |
| 2026-12-26 | first level, passes 3000-3500 | core 1 | 58-62 ms | 88c368c: data read where it lies |
| 2026-12-26 | first level, passes 2750-3000 | core 1 | 40 ms | f61d7a9: models kept |
| 2026-12-26 | first level, passes 2750-3000 | core 1 | 23 ms | shiny models kept too |
| 2026-12-26 | first level, passes 3000-3500 | core 1 | 47 ms, 17-20 of it waiting for the GPU | shiny models kept too |
| 2026-12-26 | first level, passes 3000-3500 | GPU | 34-37 to 21-22 ms | ec6d789: a leaner pixel program |
| 2026-12-26 | first level, passes 3000-3500 | core 1 | 21.5-24.5 ms | core 2 checks ahead |
| 2026-12-26 | cockpit scene, passes 5250-6250 | core 1 | 13.4-16.6 ms | small transfers in rows |
| 2026-12-25 | first level, passes 3001-4250, nothing drawn | core 0 | 10.4 to 13.5 ms | medians |
