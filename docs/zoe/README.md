# Zone of the Enders (PS2, PAL SLES-50111) on PS Vita

Work in progress: a PC test build without picture or sound. There is no Vita build yet and nothing to install.

## State
- All 6,823 functions of the program and the VU0 program translate
- The PC build boots, passes the menu, plays the first level's in-engine cutscene to its end and loads the next area
- Movies must be skipped with Start: there is no video decoder in the PC build

## Next
1. Time the game logic on a real Vita with drawing off, in a normal fight and in the Tempest fight (`03-performance.md`)
2. Renderer on sceGxm: menus and 2D, then models, then effects
3. Real sound, controls (`04-controls.md`), saves, movies, then speed

## Files
- `01-game-facts.md` what is on the disc; `02-tools-and-ports.md` base, licences, other projects;
  `03-performance.md` frame budget; `04-controls.md` controls; `05-runtime.md` how the game talks to the PS2
- `scripts/` read-only scanners behind the facts
- The game pack: `tree/src/games/SLES-50111_v1.00`

Never commit or share game files, translated code, or a VPK built from the game.
