# Where it stands

*Updated 2026-12-28. Made from `status.json` by `scripts/status.py`.*

The game runs on a real Vita, with sound, saves, movies and controls. A robot player went through all 32 places on 2026-12-28 without a crash: 49.9 pictures a second on average, at full speed. The heaviest part, a building that falls down in the Tempest fight, has 48 to 49; in the largest fight of Town 2, where a player had 34 to 47, a robot's crowd now has 50, a player has not tried it since; when many new things come into view there are single hitches of up to a quarter of a second. A person has played the first areas and the Tempest fight, not yet the whole game.

**12 of 22 areas done, 9 in progress, 1 to do.** Areas are not equal in size, so this is no percentage of the work.

## Program

| Area | State | Notes |
| --- | --- | --- |
| Translation of all 6,823 functions and the VU0 program | ✅ done |  |
| PC test build | ✅ done | boots, menu, first level's scenes, first fight, training menu, free flight in the hangar, pause |
| Same results on the Vita as on the PC | 🔶 in progress | with drawing and sound (`--snd 0`): every state compared is equal, up to pass 4751 (first level and first fight) |
| Tempest fight reached and timed | ✅ done | played by hand up to it; `--stage 1b42` starts there, `--script 3000:476` at its second half, `3000:354` at the scene after it; all parts under 20 ms in the middle but one of the second half (21.0) (2026-12-27) |
| USA version | ⬜ to do | after PAL |
| Collisions with walls | ✅ done | since 2026-12-26: VU0 flags; first fight checked on the PC and the Vita |

## Picture

| Area | State | Notes |
| --- | --- | --- |
| Exact reference renderer (PC) | ✅ done | to compare with |
| Display lists as draw calls | ✅ done | 0.00 to 0.26 % of pixels off in the places compared |
| Menus, 2D | ✅ done | on the Vita: title, pause menu, saving, loading; the menu's other pages on the PC only |
| Models, lights, reflections | ✅ done | on the Vita, six places compared by eye |
| Particles, beams, HUD | 🔶 in progress | a fight and the cockpit compared on the Vita, six places by eye |
| Effects that read the picture (heat haze, blur) | ✅ done | on the Vita since 2026-12-28: haze, blur, glow and trails compared in three places, about 0.1 FPS; two more kinds are left out, none came in the 32 places |
| Widescreen | 🔶 in progress | `--wide 1`: 3D in real 16:9, 2D still stretched; on the Vita in the pause menu and the first fight outside (0.85 ms a pass more than 4:3) |

## Speed

| Area | State | Notes |
| --- | --- | --- |
| Game logic on core 0 | 🔶 in progress | 10 to 15.3 ms per update with drawing, waiting not counted |
| Drawing on cores 1 and 2 | 🔶 in progress | core 1 finds what a draw needs, core 2 does the rest and tells the GPU: outside 14 and 13 ms per frame (medians of parts); the GPU 9 to 15, up to 23 in thick smoke; goal 20 |
| Core 3 (CapUnlocker) | ✅ done | optional: with the plugin the sound, its disc reads and the checks ahead run there, without it on core 2 as before (2026-12-26) |
| Profile-guided build | ✅ done | tried 2026-12-26: no gain, not kept |

## Rest

| Area | State | Notes |
| --- | --- | --- |
| Sound | 🔶 in progress | music, effects, speech on the Vita, confirmed by ear; voices: no late block in 12500 passes, a scene that could stop for good fixed (2026-12-26); not there: noise, pitch modulation, raw PCM streams |
| Controls | 🔶 in progress | buttons, sticks and touch zones in the test build, played by hand up to the Tempest fight (2026-12-26); the guard zone by console model since then, not yet tried by hand; no settings |
| Saves | ✅ done | memory card as files; saved and loaded again on the Vita, with the real date (2026-12-26; the menu opened by a test aid: the story allows it later) |
| Movies | 🔶 in progress | on the Vita with the hardware decoder at full speed: the intro and the 4.4 minutes before the first level from start to end, skipping, three in a row. Open: once (2026-12-28) only the upper half of one was seen, not reproduced so far; the log now says so if it happens |
| Converter for the player's own disc, installer | 🔶 in progress | `zoe.py` makes the app and the data from the disc image (Linux; [how to](INSTALL.md)). Tried in a clean container: the app is byte for byte the one tested. Not tried: Windows with WSL |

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
| 2026-12-26 | first level, passes 3000-3500 | GPU | 14.9-18.2 ms | b902759: draws that change nothing left out |
| 2026-12-26 | first level, passes 3000-3500 | core 0 | 14.2-15.3 ms (was 17.2-19.1) | material packets native; core 1 woken only when it sleeps |
| 2026-12-26 | first level, passes 3000-3500 | whole update | 19.5-21.9 ms (was 24.9-26.6) | medians |
| 2026-12-26 | fight, passes 4500-5250 | whole update | 16.2-20.7 ms | medians |
| 2026-12-26 | cockpit scene, passes 5250-6250 | whole update | 13.4-14.0 ms | medians |
| 2026-12-26 | title and scenes, passes 1-3000, with sound | whole update | 20.0 ms, paced | medians |
| 2026-12-26 | first level, passes 3000-4500, with sound | whole update | 20.0-25.5 ms, paced | medians; other scripted input than above |
| 2026-12-26 | fight and cockpit, passes 4500-6250, with sound | whole update | 20.0-20.2 ms, paced | medians |
| 2026-12-26 | menu to cockpit, passes 1-6360 | sound, core 2 | 1.2 ms per 5 ms on average, 3.4 at most | never ran dry |
| 2026-12-25 | first level, passes 3001-4250, nothing drawn | core 0 | 10.4 to 13.5 ms | medians |
| 2026-12-26 | first fight with walls, passes 4251-4500 | core 1 | 21.5 ms | 526fd78: walls are solid |
| 2026-12-26 | first fight with walls, passes 4251-4500 | core 1 | 19 ms | 19d1bfa |
| 2026-12-26 | scene before the fight, passes 3751-4000 | core 1 | 30 to 22 ms | 526fd78 to 19d1bfa |
| 2026-12-26 | scene before the fight, passes 3751-4000 | GPU | 24.6 to 19 ms | 526fd78 to 19d1bfa |
| 2026-12-26 | scenes and first fight, sound in real time | whole update | 20 ms (full speed), 21.9 in passes 3751-4000 | core 2 tells the GPU |
| 2026-12-26 | first fight, passes 4001-4750, sound in real time | whole update | 20 ms (full speed), 95 % under 21.9 | core 2 tells the GPU |
| 2026-12-26 | intro movie, passes 1501-2000 | whole update | 107 to 20 ms | f7eeabf: pictures drawn from where the decoder puts them |
| 2026-12-26 | scene before the fight, passes 3751-4000 | core 0 | 3.6 ms less work; now waits 5.5 ms for core 1 (was 1.9) | 1f73f0a: VU0 program and debris |
| 2026-12-26 | first fight outside, passes 10501-12500, 4:3, test speed | whole update | 21.2 to 19.2 ms | 41019b8 to 7e20296 |
| 2026-12-26 | the same in 16:9 with sound in real time | whole update | 20-20.8 ms in half of it, 22.5-24.9 in the rest | 7e20296: core 1 21-25 ms there, core 0 waits 4-7.5 |
| 2026-12-26 | first fight outside, passes 10501-12500, 16:9, core 2 as busy as with sound | whole update | median 21.3 to 18.2 ms, 95 % under 26.8 to 22.7 | 153f145 to a571579 |
| 2026-12-26 | the same with sound in real time, passes 10501-12250 | whole update | 20.0-20.1 ms (full speed) in five of seven parts, 20.4 and 21.2 in the others | averages; not the same play as above |
| 2026-12-26 | first fight outside, passes 10501-12500, 16:9, a load as large as the sound | whole update | 95 % under 23.5 to 21.9 ms, median 18.2 to 18.3; explosion (12252-12255) 29.0-34.5 to 24.0-30.4 | a571579 to 6114782: sound on core 3, drawing shared by cores 1 and 2 |
| 2026-12-26 | pause menu outside | whole update | 21.2 to 16.6 ms | 2d15ea2: its map is kept |
| 2026-12-26 | start of the app | until the first logo | 14.7 to 2.6 s, with a loading picture | c1b6a8d, 0840a6f |
| 2026-12-27 | Tempest fight, passes 4501-5500, 16:9, core 2 as busy as with sound | whole update | 33-35.5 to 16.5-20.8 ms | medians; what is hit flashes, and is kept all the same |
| 2026-12-27 | scene after the Tempest fight, its start (fire), passes 3251-3500 | half-size picture for heavy effects | 43.1 to 20.2 ms | 95 % of the passes; the whole update |
| 2026-12-27 | scene after the Tempest fight, the talk, passes 3751-4250 | loudness of speech, box test of the parts | 19.4 to 15.4 ms | medians |
| 2026-12-27 | second half of the Tempest fight, its slowest part, passes 3501-3750 | part trees kept, box test of the parts | 22.9 to 21.0 ms | median; single frames of 42-43 ms at explosions are gone (texture sheets mended) |
| 2026-12-27 | second half of the Tempest fight with sound in real time, passes 2751-5500 | whole update | 20.0-20.1 ms (full speed) in all eleven parts | medians; 95 % under 24.6 in the slowest; single frames of 30-60 ms at cuts of the camera are left |
| 2026-12-27 | the same fight with sound in real time, passes 2751-5500 | whole update | 20.0-20.6 ms (full speed) but for 24.2 and 21.7 in passes 3251-3750 | averages; explosions and a building that breaks |
| 2026-12-27 | first half of the Tempest fight with sound, a building falls down, passes 3345-3409 | pictures are left out when the game is late, as on the PS2 | 67 to 97 % of full speed | 30.0 to 20.6 ms a pass; no more slow motion, but about 30 pictures a second as before |
| 2026-12-27 | the same, passes 3345-3409, pictures a second with sound | texture transfers kept, parts under six pixels left out | 31.9 to 33.6 | 44.7 over passes 3256-3489; goal not reached |
| 2026-12-28 | the same | pieces, lists and kept models asked for ahead of time | 33.6 to 35.0-35.7 | 45.6 over passes 3256-3489 |
| 2026-12-28 | the same | a quarter of what stays the same is checked in each frame, not all | 35.0-35.7 to 37.6-37.8 | 46.4 over passes 3256-3489; goal not reached |
| 2026-12-28 | the same passes over and over (`--loop 3345-3409`), sound's load as a test load, ms a pass | smoke, limbs and what stands still natively; core 3 judges parts with core 0 | 25.1 to 22.3 | a test that repeats to 0.1 ms |
| 2026-12-28 | the same loop, core 0 | lists started and copied in one step; core 3 does large part trees, fire and smoke ahead of time | 22.3 to 18.9 ms | with sound 44.3 pictures a second: core 1 was the limit then (20.6 ms) |
| 2026-12-28 | the same loop, cores 0, 1 and 2 | flying stones as one mesh, sprites handed on by address, no small picture without need | 18.8, 18.5 and 17.1 ms | a pass 20.8 to 19.3 ms |
| 2026-12-28 | the same loop with sound in real time, pictures a second | all of that | 44.3 to 49.0 | 20 of 63 passes are still over 20 ms, most by less than one |
| 2026-12-28 | first half of the Tempest fight as played, sound in real time, passes 2800-4500, pictures a second | all of that | 49.8, full speed | passes 3256-3489: 46.4 to 49.2; 3345-3409, the building falls: 37.7 to 47.4, 4 of 64 pictures left out |
| 2026-12-28 | the same as played, passes 3345-3409, pictures a second | a new model drawn once; new models watched for 8 frames, not 64 | 47.4 to 48.2-48.8 | 2 of 64 left out; passes 3256-3489: 49.2 to 49.4-49.6 |
| 2026-12-28 | all 32 places, played by the robot, with sound | haze, blur, glow and trails drawn | 49.9 pictures a second, full speed | 1.2 % of the passes over 25 ms, longest 239 ms; see 03-performance.md |
| 2026-12-28 | first visit to Town 2, a crowd of enemies, passes 5800-5999, sound in real time | a robot's metal first, then its reflections | core 2 19.1 to 14.7 ms | 2,243 to 1,459 draws; passes 2400-6099: 327 to 127 over 25 ms; core 1 still 19.6 ms |
| 2026-12-28 | the same place, passes 2400-6099, the same game twice (--snd 2) | fire, changing textures, text, corners asked for ahead, leftovers | core 1 14.3 to 11.8 ms | passes 5900-6099: 21.5 to 17.4 ms; 41 to 23 passes over 25 ms |
| 2026-12-28 | the same | kept models go shelf by shelf, not all at once when a table is full | two passes of 109 and 67 ms gone | 23 to 19 passes over 25 ms; this happened 9 times in a player's hour |
| 2026-12-28 | the same | texture sheets read as large as they were sent, not as they are called | 184 to 90 ms for all new textures | 19 to 15 passes over 25 ms |
| 2026-12-28 | the same | files are read by another thread before they are due | game stood still 6-10 ms for each 32 KB, now not | 11 to 7 passes over 25 ms; with real sound 40 to 23, together with the two above |
| 2026-12-28 | Town 2, three enemies close by, passes 3740-3779, the same game each run | what small transfers leave is remembered, and copied only when read | core 1 21.0 to 17.7 ms | the frame 21.1 to 20.3 ms, then held up by core 0; with real sound 20.0 ms |
| 2026-12-28 | Town 2, 1,789 passes of fighting and firing, sound in real time | the game waits for the sound driver in short steps, not until the next VBlank | 8 to 0 idle passes of 37-39 ms | 23 to 17 passes over 25 ms; left: up to 53 ms in 3 or 4 passes when an encounter begins, 1,500 batches of new models at once |
| 2026-12-29 | Town 2, 2,600 passes of fighting and firing, counted on the PC | one kept model for both programs of a pair, with and without clipping | batches decoded for new models 17,881 to 8,081 | passes with over 300 of them 7 to 4; the first encounter 5,533 to 3,322; not measured on the Vita yet |
| 2026-12-29 | the data for the Vita | ZOE.DAT without the old movie pictures, which only the converted movies replace | 2.07 GB to 0.87 GB | PC: pictures and sound of four movie scenes and of the tour the same, memory differs only where the old pictures were; Vita: three movies the same speed, no voice late |
| 2026-12-29 | movies on the Vita | the lower half of a movie showed the upper one: its arrival is counted now | every frame of a movie to none | three movies, looked at and counted; it began with the faster sprites of 2026-12-28 |
| 2026-12-29 | 18 minutes played by hand, 54,000 passes, sound in real time | the source that became 1.0.0 | 50 passes a second | no crash, saved without a problem |
| 2027-01-02 | Factory 1, passes 2300-5800, the same game twice (--snd 2) | models are written down before they are drawn, while core 1 waits | three frames of 51, 58 and 58 ms to 25, 30 and 26 ms | Town 2, the first encounter: 35, 32, 33 to 32, 26 ms; 37 places on the PC the same |
| 2027-01-02 | Town 3, invisible enemies (camo-tc1), sound in real time | the GPU copies the picture, not core 1 pixel by pixel; the enemies are drawn now | 28.6 to 20.0 ms | 313 to 4 passes over 30 ms, the longest in play 230 to 31 ms; reported by a player |
| 2027-01-02 | Factory 2, the virus (s-fb1) | only the lower bits of the colours are cleared | a black screen for 1.2 s to false colours, as in the original | 50 pictures a second; compared with the exact renderer; reported by a player |
