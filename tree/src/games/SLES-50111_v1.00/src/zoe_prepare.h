/* zoe_prepare.h - a part of zoe_draw.c: models written down before the game draws them.
 *
 * Where an encounter begins, or a building breaks, hundreds of lists are new in one frame, and writing them down takes longer than the frame has. Nearly all of them have lain in
 * the game's memory for seconds. So one thread looks through that memory, a piece in every frame, for what begins like a model's list: zd_find_lists(). The drawing thread writes
 * them down one by one while it has nothing else to do: zd_prepare().
 *
 * Nothing of it is taken on trust. What is prepared is only used if the list and all it points to are then as they were, like any kept model; and what was supposed here is looked
 * at when it is drawn for the first time (fits()). Else it is written down as if nothing had been prepared. A list may be half written when it is read: then it is another one
 * later. So it is followed with care, and whatever a model's list never does is not done here (rec_bad()). */
enum { FIND_FROM = 0x200000, FIND_TO = 0x1E00000,        /* after it come the lists of the frames */
       NFOUND = 2048, NSEEN = 16384, LONGEST = 256 << 10, QUICK = 250, LOADED = 200 << 10, WAITING = NGROUP / 2 };
int zd_prepare_on = 1, zd_prepare_here;             /* here: the PC sets it (host/zoe_ref.c) */
volatile int zd_preparing;
static uint32_t found[NFOUND];
static uint32_t found_in, found_out;
static struct { uint32_t a, sum; } seen_lists[NSEEN];    /* by address: what was there when it was last handed over */

static uint32_t list_end(uint32_t a)                     /* a's end if it is a list as models have them, else 0. By any thread */
{
    for (uint32_t at = a; at - a < LONGEST && at + 16 <= hle_ram_end;) {
        const uint32_t *w = (const uint32_t *)(const void *)(hle_ram + at), tag = w[0], n = tag & 0xFFFF, id = tag >> 28 & 7;
        at += 16;
        if (id == 3) { const uint32_t v = w[1]; if (!n || v >= hle_ram_end || 16 * n > hle_ram_end - v) return 0; }
        else if (id == 1 || id == 6) { if (16 * n > hle_ram_end - at) return 0; at += 16 * n; }
        else return 0;
        if (id == 6) return at;
    }
    return 0;
}
void zd_find_lists(uint32_t bytes)                       /* looks through the next so many */
{
    static uint32_t at = FIND_FROM, quick, read, lately;     /* quick: for so many calls more, after the game has loaded something. All cores are 4 % slower meanwhile */
    if (!zd_prepare_on) return;
    const uint32_t most = hle_ram_end < FIND_TO ? hle_ram_end : FIND_TO;
    const uint32_t now = zoe_files_read;
    lately += now - read; read = now;
    if (lately > LOADED) { quick = QUICK; lately = LOADED; }
    lately -= lately < LOADED / 100 ? lately : LOADED / 100;
    if (quick) quick--; else bytes /= 16;
    for (uint32_t done = 0; done < bytes;) {
        if (at + 64 > most) { at = FIND_FROM; return; }
        const uint32_t *w = (const uint32_t *)(const void *)(hle_ram + at);
        if (!(at & 31)) __builtin_prefetch((const char *)w + 256);
        uint32_t end;
        if (!((w[3] == 0x6C028000 && w[2] == 0x01000101 && w[0] >> 28 == 3) || (w[3] == 0x6C04001E && !w[2] && w[0] >> 28 == 1)) || !(end = list_end(at))) { at += 16; done += 16; continue; }
        const uint32_t sum = hash(w, end - at);
        uint32_t i = (at >> 4) * 0x9E3779B1u >> 18, k = 0;
        while (k < 8 && seen_lists[(i + k) % NSEEN].a && seen_lists[(i + k) % NSEEN].a != at) k++;
        i = (i + k % 8) % NSEEN;
        if (seen_lists[i].a != at || seen_lists[i].sum != sum) {
            const uint32_t in = found_in;
            if (in - __atomic_load_n(&found_out, __ATOMIC_ACQUIRE) == NFOUND) return;        /* they wait to be written down: this one the next time */
            seen_lists[i].a = at; seen_lists[i].sum = sum;
            found[in % NFOUND] = at;
            __atomic_store_n(&found_in, in + 1, __ATOMIC_RELEASE);
        }
        done += end - at;
        at = end;
    }
}

static int fits(const Model *m)                          /* the first time it is drawn: 0, it has to be written down again */
{
    int second = 0;
    uint64_t known = 0;
    for (const Group *g = groups + m->first, *e = g + m->n; g < e; g++) {
        if (g->kind == ZD_ENV_POS || g->kind == ZD_ENV_NORMAL) { second = 1; continue; }
        if (!m->shiny) continue;
        ZdDraw d;
        memset(&d, 0, sizeof d);
        const int cx = g->prim >> 9 & 1;
        uint64_t r[4];
        for (int i = 0; i < 4; i++) r[i] = g->own >> (2 * i + cx) & 1 ? g->r[i] : gr[KEPT[2 * i + cx]];
        d.kind = g->kind; d.flat = g->flat; d.prim = g->prim; d.tex0 = r[0]; d.alpha = r[2]; d.test = r[3]; d.zbuf = gr[0x4E + cx];
        if (known && d.tex0 == known) d.prim &= ~0x10u;  /* its palette was looked at */
        if (!covers(&d)) return 0;
        known = d.tex0;
    }
    return m->shiny || !second;                          /* reflections, but not in order: perhaps only for what was supposed */
}
static void away(Model *m)                               /* out of the tables. What it had on its shelf stays there */
{
    const uint32_t i = (uint32_t)(m - models);
    uint16_t *p = &first_of[number_of(m->a, m->family)];
    while (*p && *p != 1 + i) p = &next_of[*p - 1];
    if (*p) *p = next_of[i];
    if (stands[i]) shelf[stands[i] - 1].models--;
    if (m->guess) waiting -= m->n;
    m->a = 0; m->guess = 0; stands[i] = 0; places_free[nfree++] = (uint16_t)i;
}
static int kept_already(uint32_t a)                      /* or refused, with what is there now */
{
    for (uint32_t k = 0; k < 2; k++) {
        const uint32_t fam = 0x800u + (k ? ZD_TINT : ZD_LIT);
        uint32_t i = first_of[number_of(a, fam)];
        while (i && (models[i - 1].a != a || models[i - 1].family != fam)) i = next_of[i - 1];
        if (!i) continue;
        Model *m = &models[i - 1];
        if (m->c.done + 2 >= frame_no || !m->state || contents(m) == m->h) return 1;         /* in use: it is looked at anyway */
        away(m);
    }
    return 0;
}
static void decode(uint32_t a, uint32_t end)             /* as kick() does */
{
    for (uint32_t at = a; at < end && !rec.bad;) {
        const uint32_t *w = qmem(at), tag = w[0], n = tag & 0xFFFF, id = tag >> 28 & 7, v = id == 3 ? w[1] : at + 16;
        if (v >= hle_ram_end || 16 * n > hle_ram_end - v) { rec_bad(); return; }
        vif_words(w + 2, 2);
        if (n) vif_words(qmem(v), 4 * n);
        at += 16 + (id == 3 ? 0 : 16 * n);
        if (id == 6) return;
    }
}
static void write_down(Model *m, uint32_t end)
{
    static Q vum_was[1024] __attribute__((aligned(16)));
    static ZdConst k_was;
    static ZdDraw last_was;
    static union Verts own[2];
    static uint64_t gr_was[NKEPT];
    union Verts *const cur_was = pcur, *const prev_was = pprev;
    tail_put();
    memcpy(vum_was, vum, sizeof vum); k_was = K; last_was = last;
    for (int r = 0; r < NKEPT; r++) gr_was[r] = gr[KEPT[r]];
    const __typeof__(vif) vif_was = vif;
    const struct ZdStats stats_was = zd_stats;
    const uint64_t new_was = zd_const_new;
    const uint32_t gen_was = const_gen, prog_was = main_prog, skip_was = skip, n_was = last_n, last_seen_was = last_seen;
    const int old_was = k_old;
    const uint8_t at_was = zd_at;
    pcur = &own[0]; pprev = &own[1];
    last_n = 0; skip = 0; main_prog = 0x017; last_n = 0;
    vif.cl = vif.wl = 1; vif.mode = 0; vif.dbf = 0; vif.tops = vif.base;
    preparing = zd_preparing = 1;
    rec_begin(0);
    holding = 1;
    decode(m->a, end);
    part.need = 0;
    holding = 0;
    rec_end(m);
    m->family = family(main_prog);
    preparing = 0;
    pcur = cur_was; pprev = prev_was;
    memcpy(vum, vum_was, sizeof vum); K = k_was; last = last_was;
    for (int r = 0; r < NKEPT; r++) gr[KEPT[r]] = gr_was[r];
    vif = vif_was; zd_stats = stats_was; zd_const_new = new_was; const_gen = gen_was; main_prog = prog_was; skip = skip_was; last_n = n_was; last_seen = last_seen_was; k_old = old_was; zd_at = at_was;
    zd_preparing = 0;
}
int zd_prepare_waits(void)
{
    if (!zd_prepare_on || zd_no_models || found_out == __atomic_load_n(&found_in, __ATOMIC_ACQUIRE) || !models_ready || models_full || recording || part.need || vif.mode) return 0;
    return is_empty((filling + 1) % ZD_SHELVES) && nfree >= NMODEL / 8 && waiting <= WAITING;      /* nothing in use goes for what may be needed */
}
int zd_prepare(void)                                     /* between two lists of the drawing thread: one model; how many batches, 0: there is nothing to do */
{
    const uint32_t out = found_out;
    if (!zd_prepare_waits()) return 0;
    const uint32_t a = found[out % NFOUND];
    __atomic_store_n(&found_out, out + 1, __ATOMIC_RELEASE);
    const uint32_t end = list_end(a);
    if (!end || kept_already(a)) return 1;
    Model *m = &models[places_free[--nfree]];
    memset(m, 0, sizeof *m);
    m->a = a; m->family = 0x800u + ZD_LIT; m->since = frame_no;
    uint32_t nb = 0;
    m->len = list_len(a, m);
    if (m->len) { m->h = m->c.h = contents(m); write_down(m, end); nb = rec.nb; }
    models_full = 0;                                     /* (then only this one is not kept) */
    if (m->state != 1) { away(m); return 1 + (int)nb; }
    uint16_t *const from = &first_of[number_of(a, m->family)];
    next_of[m - models] = *from; *from = (uint16_t)(1 + (m - models));
    m->guess = 1; waiting += m->n;
    m->c.done = 0;                                       /* looked at when it is drawn, whenever that is */
    shelf[stands[m - models] - 1].used = frame_no;
    zd_stats.prepared++; zd_stats.prepared_batches += nb;
    return 1 + (int)nb;
}
