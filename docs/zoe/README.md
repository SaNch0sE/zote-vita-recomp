# Zone of the Enders (PS2, PAL SLES-50111) on PS Vita

Work in progress. **[Where it stands](STATUS.md)**: what works, what is next, speed measured on the console.

There is a test build for the Vita, but nothing to install or play yet.

## Files
| File | What is in it |
| --- | --- |
| [STATUS.md](STATUS.md) | progress by area (from `status.json`) |
| [01-game-facts.md](01-game-facts.md) | what is on the disc and in the program |
| [02-tools-and-ports.md](02-tools-and-ports.md) | base, licences, other projects |
| [03-performance.md](03-performance.md) | frame budget, measurements, ideas |
| [04-controls.md](04-controls.md) | controls on the Vita |
| [05-runtime.md](05-runtime.md) | how the game talks to the PS2, testing on the PC |
| [06-renderer.md](06-renderer.md) | how it draws |
| [CREDITS.md](CREDITS.md) | every project used for code, ideas or facts; keep it up to date |
| `scripts/` | read-only scanners behind the facts; `status.py` |

The game pack is in `tree/src/games/SLES-50111_v1.00`, the Vita's drawing in `tree/vita/zoe`.

Never commit or share game files, translated code, or a VPK built from the game.
