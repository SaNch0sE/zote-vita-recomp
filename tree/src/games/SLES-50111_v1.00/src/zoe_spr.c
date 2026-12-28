/* zoe_spr.c - drawing packets are built in one of two scratchpad buffers and copied to RAM by DMA, about 500 times per
 * main-loop pass. The game waits for channel 8 and writes five of its registers each time; here the copy is always
 * finished at once, so only its effects are left. Virtual time: 50 cycles per register access, as before. */
#include "hle.h"

static uint32_t buffer(uint32_t i) { return gw(HLE_SYM_spr_buffers + 4 * i); }

/* a0 = quadwords filled; copies them, returns the other buffer. 0: returns the current one */
HLE_FN(zoeSprFlush)
{
    HLE_FID_SCOPE(5);
    uint32_t n = (uint32_t)c->r[4].d[0], i = gw(HLE_SYM_spr_index), to = gw(HLE_SYM_packet_end);
    if (c->r[4].d[0] == 0) { RET(buffer(i)); return; }
    sw_(HLE_SYM_spr_index, i ^ 1);
    sw_(HLE_SYM_packet_end, to + 16 * n);
    hle_dma_from_spr(c, buffer(i), to, (n + 7) & 0xFFF8);
    if (!hle_in_intr) hle_safe_point(c, 7 * 50);
    RET(buffer(i ^ 1));
}

/* the current buffer, once the last copy is finished */
HLE_FN(zoeSprBuffer)
{
    HLE_FID_SCOPE(6);
    if (!hle_in_intr) hle_safe_point(c, 50);
    RET(buffer(gw(HLE_SYM_spr_index)));
}

/* The game keeps its drawing lists in a queue, 200 a pass, and starts the next one when the interrupt says that the last is done */
void GUEST_FN(sceDmaSend)(R5900Ctx *c);
HLE_FN(sceDmaSend)
{
    if (!hle_dma_send(c, (uint32_t)c->r[4].d[0], (uint32_t)c->r[5].d[0])) GUEST_FN(sceDmaSend)(c);
}
