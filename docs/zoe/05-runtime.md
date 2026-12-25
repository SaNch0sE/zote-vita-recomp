# How the game talks to the PS2

Found by running the PC build and reading the modules on the disc. Addresses are for PAL SLES-50111 1.00.

## Frame
- Frame function 0x460BE0, called forever by the main function; it updates 9 lists of objects (0x4AAD50)

## IOP
- No SIF RPC for the game's own modules: SIF commands plus status blocks in EE memory. Disc service and stream clock:
  comments in `src/zoe_jsif.c`
- Sound status block, 32 bytes, sent every 5 ms (IOP_MAIN 0x1000): +4 flags, +12 bytes played per channel, +20 ticks of
  5 ms played
- `sent - played` below 18 KB makes the game send the next 16 KB; cutscene frames also follow the +20 clock

## Stages
- Stage programs are straight-line registration code loaded from the disc; a small strict interpreter runs them
  (`src/zoe_stage.c`)

## VU0
- One program of 0x658 bytes at VU0 0x800, chain at 0x4B1880, 21 entry points: 4x4 matrix products, clip tests, and a
  matrix stack in VU0 data memory with VI14 as the stack pointer
- It runs thousands of times per frame in a cutscene: a first candidate for hand optimisation

## Testing on the PC
- `--memcard DIR` is needed: without a card the game stays on the memory card check
- `--pad` bits: Start 0008, Up 0010, Right 0020, Down 0040, Left 0080, L2 0100, R2 0200, L1 0400, R1 0800,
  Triangle 1000, Circle 2000, Cross 4000, Square 8000
- After a change of the pack's `defines`, delete the old objects: make does not see the change
