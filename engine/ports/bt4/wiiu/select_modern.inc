/* WiiU-PORT-LAB: the modern character selects (versus, training, teams), drawn by the Wii U's renderer over the game's
 * picture. GPL-3.0. Included by gs_gx2.c after menu_modern.inc (its layout units, lettering and buttons' hints).
 *
 * The game's select (src/menu/menu_c_e.c, menu_e_b.c) runs as it always did: pads, cursors, choices, sounds, loading.
 * With the modern interface on it does not draw its movies, only the stage's picture, and hands over what they showed
 * (PortSelState, port/src/gs/menu_modern.h). Here that becomes: each side's fighter, large, with the name, the form and
 * the costume; between them the grid of fighters round the cursor; and over the grid the card of the step after it
 * (forms, item set, items, costume, the team). The stage and the music stay the game's own screen.
 *
 * The pictures are the player's own game data, as the game has them unpacked: the chips of the grid (64 x 64) go seven to
 * a texture, one texture for each row shown; the portraits (256 x 512) are made once each time the fighter changes. All
 * are made here, on the render thread, and let go when the select closes.
 */

/* ------------------------------------------------------------------------------------------------ the game's pictures */
#define SEL_CHIP 64
#define SEL_ROWS_MAX 24     /* chip textures kept (112 KB each): two grids of 9 rows, forms, teams */
#define SEL_ROWS_A_FRAME 1  /* made in one picture, so that a scroll costs a little in several and not a lot in one */
#define SEL_FACE_STEPS 8    /* pictures a portrait's making is spread over */

typedef struct SelRow {
    short id[PORT_SEL_COLS];
    GsTex tex;
    int ok;
    uint32_t used;
} SelRow;
static SelRow sSelRow[SEL_ROWS_MAX];
static int sSelMade;

typedef struct SelFace {
    GsTex tex[2]; /* the one shown and the one before it, which a picture in flight may still read */
    int cur, have;
    unsigned seq;
    float at; /* when it came */
} SelFace;
static SelFace sSelFace[2];
static int sSelFaceBusy; /* the side whose portrait is being made, + 1: one at a time */

/* the first texture of an unpacked texture file (include/sys/gfxm_b_b.h TexFile, TexEntry), w x h with a byte a texel and
   256 colours, as RGBA with the GS's alpha. Its texels are stored as the GS memory is laid out (written there as a
   32-bit picture of half the size): each block of 16 x 16 is a block of 8 x 8 words, in the same place, its bytes in the
   order of kMCol8First / kMCol32 (hud_modern.inc). Only the rows of blocks from `by` to before `end`. */
static void sel_decode(const void *file, int w, int by, int end, uint8_t *rgba, int pitch)
{
    static uint16_t order[256]; /* a texel of a block -> word row << 8 | byte in the row */
    static int have;
    const uint8_t *ent = *(const uint8_t *const *)((const uint8_t *)file + 0x10);
    const uint8_t *pix = *(const uint8_t *const *)(ent + 0x38) + 0x60, *clut = *(const uint8_t *const *)(ent + 0x3C) + 0x60;
    uint32_t pal[256];
    int i, bx, x, y;
    if (!have) {
        uint8_t place[64];
        for (y = 0; y < 8; y++) {
            for (x = 0; x < 8; x++) {
                place[kMCol32[y][x]] = (uint8_t)(y << 3 | x);
            }
        }
        for (i = 0; i < 256; i++) {
            uint32_t at = m_addr8(4, (uint32_t)i & 15, (uint32_t)i >> 4), word = place[at >> 2];
            order[i] = (uint16_t)((word >> 3) << 8 | (word & 7) << 2 | (at & 3));
        }
        have = 1;
    }
    for (i = 0; i < 256; i++) {
        uint8_t c[4];
        memcpy(c, clut + m_csm1(i) * 4, 4);
        c[3] = c[3] > 0x80 ? 0x80 : c[3];
        memcpy(&pal[i], c, 4);
    }
    for (; by < end; by++) {
        for (bx = 0; bx < w / 16; bx++) {
            const uint8_t *src = pix + by * 8 * w * 2 + bx * 32; /* (a row of words is w * 2 bytes) */
            uint32_t *out = (uint32_t *)(rgba + (by * 16 * pitch + bx * 16) * 4);
            for (y = 0; y < 16; y++, out += pitch) {
                const uint16_t *o = &order[y * 16];
                for (x = 0; x < 16; x++) {
                    out[x] = pal[src[(o[x] >> 8) * w * 2 + (o[x] & 0xFF)]];
                }
            }
        }
    }
}

/* puts the cell (a dark hexagon with a light edge, points left and right) behind a chip */
static void sel_cell(uint8_t *rgba, int pitch)
{
    static uint8_t cell[SEL_CHIP * SEL_CHIP][4];
    static int have;
    int x, y, k;
    if (!have) {
        for (y = 0; y < SEL_CHIP; y++) {
            for (x = 0; x < SEL_CHIP; x++) {
                float u = ((float)x + 0.5f) / (SEL_CHIP * 0.5f) - 1.0f, v = ((float)y + 0.5f) / (SEL_CHIP * 0.5f) - 1.0f, d, e, t = v * 0.5f + 0.5f;
                uint8_t *c = cell[y * SEL_CHIP + x];
                u = u < 0.0f ? -u : u;
                v = v < 0.0f ? -v : v;
                d = m_min(0.8660254f - v, (1.0f - u) * 0.8660254f - v * 0.5f) * SEL_CHIP * 0.5f; /* texels inside the edge */
                e = m_clamp01(2.4f - d) * 0.6f;                                                   /* the light edge */
                c[0] = (uint8_t)((38.0f - 24.0f * t) * (1.0f - e) + 150.0f * e);
                c[1] = (uint8_t)((60.0f - 36.0f * t) * (1.0f - e) + 184.0f * e);
                c[2] = (uint8_t)((112.0f - 58.0f * t) * (1.0f - e) + 240.0f * e);
                c[3] = (uint8_t)(118.0f * m_clamp01(d + 0.5f));
            }
        }
        have = 1;
    }
    for (y = 0; y < SEL_CHIP; y++) {
        uint8_t *p = rgba + y * pitch * 4;
        const uint8_t *c = cell[y * SEL_CHIP];
        for (x = 0; x < SEL_CHIP; x++, p += 4, c += 4) {
            int a = p[3], b = c[3] * (128 - a) >> 7, all = a + b; /* 0x80 is opaque */
            if (b == 0) {
                continue;
            }
            for (k = 0; k < 3; k++) {
                p[k] = (uint8_t)((p[k] * a + c[k] * b) / all);
            }
            p[3] = (uint8_t)all;
        }
    }
}

/* the texture with these seven fighters' chips (-1: a gap), made the first time; 0 when it is not there yet */
static GsTex sel_row(const short *id)
{
    static uint8_t px[PORT_SEL_COLS * SEL_CHIP * SEL_CHIP * 4];
    const uint32_t *pack;
    SelRow *r = NULL;
    int i;
    for (i = 0; i < SEL_ROWS_MAX; i++) {
        if (sSelRow[i].ok && memcmp(sSelRow[i].id, id, sizeof(sSelRow[i].id)) == 0) {
            sSelRow[i].used = gGsFrame;
            return sSelRow[i].tex;
        }
    }
    if (sSelMade >= SEL_ROWS_A_FRAME) {
        return 0;
    }
    for (i = 0; i < SEL_ROWS_MAX; i++) { /* a free place, else the one unused the longest (not one of this picture) */
        if (!sSelRow[i].ok) {
            r = &sSelRow[i];
            break;
        }
        if (sSelRow[i].used != gGsFrame && (r == NULL || sSelRow[i].used < r->used)) {
            r = &sSelRow[i];
        }
    }
    if (r == NULL) {
        return 0;
    }
    sSelMade++;
    memset(px, 0, sizeof(px));
    PortSel_Lock();
    pack = PortSel_Chips();
    for (i = 0; pack != NULL && i < PORT_SEL_COLS; i++) {
        if (id[i] >= 0 && id[i] < 250 && id[i] != PORT_SEL_LOCKED && id[i] != PORT_SEL_EMPTY) {
            sel_decode((const uint8_t *)pack + (pack[id[i] + 1] & ~3u), SEL_CHIP, 0, SEL_CHIP / 16, px + i * SEL_CHIP * 4,
                       PORT_SEL_COLS * SEL_CHIP);
        }
    }
    PortSel_Unlock();
    if (pack == NULL) {
        return 0;
    }
    for (i = 0; i < PORT_SEL_COLS; i++) {
        if (id[i] >= 0 && id[i] != PORT_SEL_EMPTY) {
            sel_cell(px + i * SEL_CHIP * 4, PORT_SEL_COLS * SEL_CHIP);
        }
    }
    if (r->ok) {
        gx2rt_tex_free((uint32_t)r->tex);
        r->ok = 0;
    }
    r->tex = (GsTex)gx2rt_tex_create(PORT_SEL_COLS * SEL_CHIP, SEL_CHIP);
    if (r->tex == 0 || !gx2rt_tex_upload((uint32_t)r->tex, PORT_SEL_COLS * SEL_CHIP, SEL_CHIP, px)) {
        return 0;
    }
    memcpy(r->id, id, sizeof(r->id));
    r->used = gGsFrame;
    r->ok = 1;
    return r->tex;
}

/* a side's portrait as the game has it now, some pictures after it changed; 0 until then */
static GsTex sel_face(int side, float now)
{
    static uint8_t *px; /* the one being made */
    static int step;
    static unsigned making;
    SelFace *f = &sSelFace[side];
    const void *file;
    unsigned seq;
    const int rows = M_ART_H / 16 / SEL_FACE_STEPS;
    PortSel_Lock();
    file = PortSel_FaceFile(side, &seq);
    if (file == NULL || (f->have && f->seq == seq) || (sSelFaceBusy && sSelFaceBusy != side + 1)) {
        PortSel_Unlock();
        return f->have && f->seq == seq ? f->tex[f->cur] : 0;
    }
    if (px == NULL) { /* (512 KB, kept for the next) */
        px = malloc((size_t)M_ART_W * M_ART_H * 4);
    }
    if (px == NULL) {
        PortSel_Unlock();
        return 0;
    }
    if (making != seq || !sSelFaceBusy) {
        making = seq;
        step = 0;
        sSelFaceBusy = side + 1;
    }
    if (step < SEL_FACE_STEPS) {
        sel_decode(file, M_ART_W, step * rows, (step + 1) * rows, px, M_ART_W);
        step++;
        PortSel_Unlock();
        return 0; /* (the one before is another fighter's) */
    }
    PortSel_Unlock();
    sSelFaceBusy = 0;
    f->cur ^= 1;
    if (f->tex[f->cur] == 0) {
        f->tex[f->cur] = (GsTex)gx2rt_tex_create(M_ART_W, M_ART_H);
    }
    f->have = f->tex[f->cur] != 0 && gx2rt_tex_upload((uint32_t)f->tex[f->cur], M_ART_W, M_ART_H, px);
    f->seq = seq;
    f->at = now;
    return f->have ? f->tex[f->cur] : 0;
}

static void sel_free(void)
{
    int i;
    for (i = 0; i < SEL_ROWS_MAX; i++) {
        if (sSelRow[i].ok) {
            gx2rt_tex_free((uint32_t)sSelRow[i].tex);
        }
    }
    memset(sSelRow, 0, sizeof(sSelRow));
    for (i = 0; i < 4; i++) {
        if (sSelFace[i >> 1].tex[i & 1] != 0) {
            gx2rt_tex_free((uint32_t)sSelFace[i >> 1].tex[i & 1]);
        }
    }
    memset(sSelFace, 0, sizeof(sSelFace));
    sSelFaceBusy = 0;
}

/* ------------------------------------------------------------------------------------------------ shapes */
static const float kSelHex[12] = {1.0f, 0.0f, 0.5f, 0.8660254f, -0.5f, 0.8660254f, -1.0f, 0.0f, -0.5f, -0.8660254f, 0.5f, -0.8660254f};
static const unsigned char kSelTint[2][3] = {{255, 140, 30}, {64, 156, 255}}; /* the sides' colours */

static unsigned sel_tint(int side, float a) { return u_rgba(kSelTint[side][0], kSelTint[side][1], kSelTint[side][2], a); }

/* a hexagon as the chips' (points left and right): filled, or a ring w wide inside r */
static void sel_hex(float cx, float cy, float r, float w, unsigned top, unsigned bottom)
{
    int i;
    for (i = 0; i < 6; i++) {
        int j = (i + 1) % 6;
        float x0 = kSelHex[i * 2], y0 = kSelHex[i * 2 + 1], x1 = kSelHex[j * 2], y1 = kSelHex[j * 2 + 1], k = r - w, q[8];
        unsigned c0 = cmix(top, bottom, y0 * 0.577f + 0.5f), c1 = cmix(top, bottom, y1 * 0.577f + 0.5f);
        if (w <= 0.0f) {
            hud_tri(UX(cx), UY(cy), cmix(top, bottom, 0.5f), UX(cx + x0 * r), UY(cy + y0 * r), c0, UX(cx + x1 * r), UY(cy + y1 * r), c1);
            continue;
        }
        q[0] = UX(cx + x0 * k); q[1] = UY(cy + y0 * k); q[2] = UX(cx + x1 * k); q[3] = UY(cy + y1 * k);
        q[4] = UX(cx + x1 * r); q[5] = UY(cy + y1 * r); q[6] = UX(cx + x0 * r); q[7] = UY(cy + y0 * r);
        hud_quad4(q, c0, c1, c1, c0);
    }
}

/* the cursor's ring: a glow, the ring, a light edge */
static void sel_ring(float cx, float cy, float r, int side, float beat, float a)
{
    sel_hex(cx, cy, r + 12.0f + 4.0f * beat, 13.0f + 4.0f * beat, sel_tint(side, 0.30f * a), sel_tint(side, 0.30f * a));
    sel_hex(cx, cy, r + 5.0f, 7.0f, sel_tint(side, a), sel_tint(side, a));
    sel_hex(cx, cy, r + 5.0f, 2.0f, u_rgba(255, 255, 255, 0.85f * a), u_rgba(255, 236, 190, 0.6f * a));
}

static void sel_padlock(float cx, float cy, float s, unsigned c)
{
    u_circle(cx, cy - 0.30f * s, 0.34f * s, 0.12f * s, c, c);
    u_rect(cx - 0.46f * s, cy - 0.22f * s, cx + 0.46f * s, cy + 0.52f * s, c);
}

/* textured quads: one draw from here to sel_tex_end */
static GsDraw sSelKeep;
static void sel_tex(GsTex tex)
{
    hud_flush();
    sSelKeep = sHudDraw;
    sHudDraw.tex = tex;
    sHudDraw.sampler = 7; /* linear, clamped */
    sHudDraw.mode[0] = 1; /* a texture with the GS's alpha (0x80 opaque) */
    sHudDraw.mode[1] = 0; /* modulated by the vertex colour (0x80 = as it is) */
    sHudDraw.mode[2] = 1;
}
static void sel_tex_end(void)
{
    hud_flush();
    sHudDraw = sSelKeep;
}
/* light: 0..1, 1 the picture as it is; at, ab the alpha at its top and bottom */
static void sel_quad(float x0, float y0, float x1, float y1, float s0, float t0, float s1, float t1, float light, float at, float ab)
{
    const float x[4] = {x0, x1, x1, x0}, y[4] = {y0, y0, y1, y1}, s[4] = {s0, s1, s1, s0}, t[4] = {t0, t0, t1, t1};
    static const int idx[6] = {0, 1, 2, 0, 2, 3};
    unsigned l = (unsigned)(128.0f * light);
    int i;
    if (gsVertCount + 6 > MAX_VERTS) {
        return;
    }
    for (i = 0; i < 6; i++) {
        int k = idx[i];
        unsigned a = (unsigned)(255.0f * sUA * (k < 2 ? at : ab));
        hud_vtx(UX(x[k]), UY(y[k]), l << 24 | l << 16 | l << 8 | a);
        gsVerts[gsVertCount - 1].s = s[k];
        gsVerts[gsVertCount - 1].t = t[k];
    }
}

/* a line of chips: seven ids, the first's centre, the step between centres, the hexagons' radius */
static void sel_chips(const short *id, float x, float y, float step, float r, float a, float light, const unsigned *dim, int first)
{
    GsTex tex = sel_row(id);
    int i;
    if (tex != 0) {
        sel_tex(tex);
        for (i = 0; i < PORT_SEL_COLS; i++) {
            float cx = x + (float)i * step, l = light;
            if (id[i] == PORT_SEL_EMPTY || id[i] < 0) {
                continue;
            }
            if (dim != NULL && dim[(first + i) >> 5] >> ((first + i) & 31) & 1) {
                l *= 0.36f;
            }
            sel_quad(cx - r, y - r, cx + r, y + r, ((float)i * SEL_CHIP + 0.5f) / (PORT_SEL_COLS * SEL_CHIP), 0.5f / SEL_CHIP,
                     ((float)(i + 1) * SEL_CHIP - 0.5f) / (PORT_SEL_COLS * SEL_CHIP), 1.0f - 0.5f / SEL_CHIP, l, a, a);
        }
        sel_tex_end();
    }
    for (i = 0; i < PORT_SEL_COLS; i++) {
        if (id[i] == PORT_SEL_LOCKED) {
            sel_padlock(x + (float)i * step, y, r * 0.62f, u_rgba(150, 168, 210, 0.5f * a));
        }
    }
}

/* text no wider than maxw: smaller when it would be */
static void sel_text(const char *s, float x, float y, int face, float px, float maxw, int align, unsigned col)
{
    float w = u_text_w(s, face, px, 0.5f);
    if (w > maxw) {
        y += px * (1.0f - maxw / w) * 0.6f;
        px *= maxw / w;
    }
    u_text_sh(s, x, y, face, px, 0.5f, align, col, 2.5f);
}

/* ------------------------------------------------------------------------------------------------ a side */
/* what is kept of a side from one picture to the next: where its cursors were drawn, and the words queued */
typedef struct SelView {
    float cx, cy, top;     /* the grid's cursor (cells) and first row shown */
    float px;              /* the card's cursor (forms, rows) */
    float cardAt, moveAt;  /* when the card came, when the cursor last moved */
    int step, col, row, chara;
    char name[64], costume[96], points[32], tag[24], title[48], count[24], value[PORT_SEL_ITEMS][16];
} SelView;
static SelView sSelView[2];
static PortSelState sSelSt;
static int sSelEn;

static const char *sel_tr(const char *es, const char *en) { return sSelEn ? en : es; }

static float sel_ease(float from, float to, float k) { return from + (to - from) * k; }

/* a side's half: its colour, the fighter, the name plate */
static void sel_side(int side, float now)
{
    const PortSelSide *s = &sSelSt.side[side];
    SelView *v = &sSelView[side];
    float out = side ? sUW : 0.0f, dir = side ? -1.0f : 1.0f, q[8], x, shown, wait;
    int align = side ? 2 : 0, busy = s->input && s->step != PSEL_DONE;
    GsTex tex;

    /* a slanted field of the side's colour behind the fighter */
    q[0] = UX(out); q[1] = 0.0f; q[2] = UX(out + dir * 600.0f); q[3] = 0.0f;
    q[4] = UX(out + dir * 420.0f); q[5] = UY(1080.0f); q[6] = UX(out); q[7] = UY(1080.0f);
    hud_quad4(q, sel_tint(side, busy ? 0.10f : 0.04f), sel_tint(side, 0.02f), sel_tint(side, busy ? 0.20f : 0.08f), sel_tint(side, busy ? 0.50f : 0.22f));
    q[0] = UX(out + dir * 600.0f); q[2] = UX(out + dir * 605.0f); q[4] = UX(out + dir * 425.0f); q[6] = UX(out + dir * 420.0f);
    hud_quad4(q, sel_tint(side, 0.0f), sel_tint(side, 0.0f), sel_tint(side, 0.95f), sel_tint(side, 0.95f));

    tex = s->face ? sel_face(side, now) : 0;
    if (!s->face && sSelFaceBusy == side + 1) {
        sSelFaceBusy = 0; /* (the fighter changed meanwhile) */
    }
    if (tex != 0) {
        shown = m_clamp01((now - sSelFace[side].at) / 0.22f);
        shown = 1.0f - (1.0f - shown) * (1.0f - shown);
        wait = sSelSt.twoPads || s->input || s->step == PSEL_DONE ? 1.0f : 0.42f; /* (its turn has not come) */
        x = out + dir * ((sSelSt.twoPads ? 205.0f : 275.0f) - 60.0f * (1.0f - shown)); /* (two grids need more room) */
        sel_tex(tex);
        sel_quad(x - 250.0f, 96.0f, x + 250.0f, 846.0f, 0.0f, 0.0f, 1.0f, 0.75f, wait, shown, shown);
        sel_quad(x - 250.0f, 846.0f, x + 250.0f, 1016.0f, 0.0f, 0.75f, 1.0f, 0.92f, wait, shown, 0.0f);
        sel_tex_end();
    }

    /* the name plate */
    u_rect4(side ? sUW - 640.0f : 0.0f, 770.0f, side ? sUW : 640.0f, 1080.0f, u_rgba(4, 7, 18, 0.0f), u_rgba(4, 7, 18, 0.0f),
            u_rgba(4, 7, 18, side ? 0.92f : 0.0f), u_rgba(4, 7, 18, side ? 0.0f : 0.92f));
    x = out + dir * 56.0f;
    mm_upper(v->name, sizeof(v->name), s->name);
    sel_text(v->name, x, 838.0f, MF_TITLE, 66.0f, 500.0f, align, u_rgba(255, 255, 255, 1.0f));
    u_rect(side ? x - 110.0f : x, 926.0f, side ? x : x + 110.0f, 931.0f, sel_tint(side, 1.0f));
    if (s->formName[0] && strcmp(s->formName, s->name) != 0) {
        sel_text(s->formName, x, 938.0f, MF_ITEM, 34.0f, 480.0f, align, u_rgba(255, 214, 110, 1.0f));
    }
    if (s->costumes > 0 && s->costumeName[0]) {
        snprintf(v->costume, sizeof(v->costume), "%s %d/%d  ·  %s", sel_tr("Traje", "Costume"), s->costume + 1, s->costumes, s->costumeName);
        sel_text(v->costume, x, 986.0f, MF_BODY, 28.0f, 470.0f, align, u_rgba(214, 224, 244, 0.9f));
    }
    if (sSelSt.dpMax) {
        snprintf(v->points, sizeof(v->points), "%s %d / %d", sel_tr("PD", "DP"), s->cost, sSelSt.dpMax);
        sel_text(v->points, x, 160.0f, MF_ITEM, 36.0f, 300.0f, align, s->cost > sSelSt.dpMax ? u_rgba(255, 96, 80, 1.0f) : u_rgba(255, 214, 110, 1.0f));
    }

    /* who it is, and whether the choice is made */
    snprintf(v->tag, sizeof(v->tag), s->kind == 2 ? "%s" : "%s %d", s->kind == 2 ? "CPU" : sel_tr("JUGADOR", "PLAYER"), s->kind + 1);
    {
        const char *ready = sel_tr("LISTO", "READY");
        float w = u_text_w(v->tag, MF_ITEM, 34.0f, 1.0f) + 48.0f, x0 = side ? x - w : x, rw;
        u_rect4(x0, 98.0f, x0 + w, 148.0f, sel_tint(side, 0.95f), sel_tint(side, 0.95f), sel_tint(side, 0.70f), sel_tint(side, 0.70f));
        u_text_sh(v->tag, x0 + w * 0.5f, 101.0f, MF_ITEM, 34.0f, 1.0f, 1, u_rgba(255, 255, 255, 1.0f), 2.0f);
        if (s->step == PSEL_DONE) {
            rw = u_text_w(ready, MF_ITEM, 34.0f, 1.0f) + 40.0f;
            x0 = side ? x0 - 10.0f - rw : x0 + w + 10.0f;
            u_rect(x0, 98.0f, x0 + rw, 148.0f, u_rgba(38, 176, 92, 0.95f));
            u_text_sh(ready, x0 + rw * 0.5f, 101.0f, MF_ITEM, 34.0f, 1.0f, 1, u_rgba(255, 255, 255, 1.0f), 2.0f);
        }
    }

    /* the team, over the name */
    if (sSelSt.team) {
        short id[PORT_SEL_COLS];
        int i;
        for (i = 0; i < PORT_SEL_COLS; i++) {
            id[i] = (short)(i < PORT_SEL_TEAM ? s->memberId[side ? PORT_SEL_TEAM - 1 - i : i] : -1);
        }
        x = side ? sUW - 56.0f - 4.0f * 92.0f - 40.0f : 96.0f;
        for (i = 0; i < PORT_SEL_TEAM; i++) {
            if (id[i] < 0) {
                sel_hex(x + (float)i * 92.0f, 782.0f, 40.0f, 0.0f, u_rgba(8, 14, 34, 0.6f), u_rgba(8, 14, 34, 0.6f));
                sel_hex(x + (float)i * 92.0f, 782.0f, 40.0f, 2.5f, u_rgba(150, 184, 240, 0.35f), u_rgba(150, 184, 240, 0.25f));
            }
        }
        sel_chips(id, x, 782.0f, 92.0f, 40.0f, 1.0f, 1.0f, NULL, 0);
        if (s->cur < PORT_SEL_TEAM && busy) {
            sel_ring(x + (float)(side ? PORT_SEL_TEAM - 1 - s->cur : s->cur) * 92.0f, 782.0f, 40.0f, side, 0.0f, s->step == PSEL_TEAM ? 1.0f : 0.6f);
        }
    }
}

/* ------------------------------------------------------------------------------------------------ the grid */
/* the grid of fighters: x0 its left edge, `shown` rows of cells `step` wide from y0; side: whose cursor it follows;
   alone: only that side's cursor is drawn (each side has its grid); what the card hides, from c0 to c1, is left out */
static void sel_grid(int side, float x0, float y0, float step, int shown, int alone, float a, float c0, float c1, float now, float dt)
{
    static char dp[2][64][4];
    SelView *v = &sSelView[side];
    const PortSelSide *s = &sSelSt.side[side];
    int rows = (sSelSt.cells + PORT_SEL_COLS - 1) / PORT_SEL_COLS, top, r, i, n = 0;
    float r0 = step * 0.47f, k = m_clamp01(dt * 18.0f), beat = 0.5f + 0.5f * m_sin(now * 5.0f), flash;

    top = s->row - shown / 2;
    top = top > rows - shown ? rows - shown : top;
    top = top < 0 ? 0 : top;
    if (v->top < 0.0f || v->top - (float)top > (float)shown || (float)top - v->top > (float)shown) {
        v->top = (float)top; /* (from one end of the list to the other: not through all of it) */
        v->cy = (float)s->row;
        v->cx = (float)s->col;
    }
    v->top = sel_ease(v->top, (float)top, k);
    v->cx = sel_ease(v->cx, (float)s->col, k);
    v->cy = sel_ease(v->cy, (float)s->row, k);

    for (r = (int)v->top; r <= (int)v->top + shown && r < rows; r++) {
        float at = (float)r - v->top, y = y0 + (at + 0.5f) * step, edge = m_min(at + 1.0f, (float)shown - at), ra = a * m_clamp01(edge);
        short id[PORT_SEL_COLS];
        if (ra <= 0.01f || (y - 0.5f * step >= c0 && y + 0.5f * step <= c1)) {
            continue;
        }
        for (i = 0; i < PORT_SEL_COLS; i++) {
            id[i] = r * PORT_SEL_COLS + i < sSelSt.cells ? sSelSt.cell[r * PORT_SEL_COLS + i] : PORT_SEL_EMPTY;
        }
        sel_chips(id, x0 + 0.5f * step, y, step, r0, ra, 1.0f, s->dim, r * PORT_SEL_COLS);
        for (i = 0; i < PORT_SEL_COLS; i++) {
            int c = r * PORT_SEL_COLS + i, p, forms = c < sSelSt.cells ? sSelSt.forms[c] : 0;
            float cx = x0 + ((float)i + 0.5f) * step;
            for (p = 0; p < forms && forms > 1 && a > 0.4f; p++) { /* a dot for each form it has, on a dark strip */
                float px = cx + ((float)p - (float)(forms - 1) * 0.5f) * step * 0.085f, py = y + r0 * 0.90f, d = step * 0.032f;
                if (p == 0) {
                    u_rect(px - d - 2.0f, py - d - 2.0f, 2.0f * cx - px + d + 2.0f, py + d + 2.0f, u_rgba(6, 10, 26, 0.9f * ra));
                }
                u_rect(px - d, py - d, px + d, py + d, u_rgba(255, 206, 92, ra));
            }
            if (sSelSt.dpMax && c < sSelSt.cells && sSelSt.dp[c] && a > 0.4f && n < 64) {
                snprintf(dp[side][n], sizeof(dp[side][n]), "%d", sSelSt.dp[c]);
                u_text_sh(dp[side][n++], cx + r0 * 0.62f, y - r0 * 0.98f, MF_ITEM, step * 0.26f, 0.0f, 1, u_rgba(255, 226, 140, ra), 2.0f);
            }
        }
    }

    /* the cursors: the other side's (its choice, or where it will start), then this one's */
    for (i = alone ? 1 : 0; i < 2; i++) {
        int who = i ? side : side ^ 1;
        const PortSelSide *o = &sSelSt.side[who];
        float cx = i ? v->cx : (float)o->col, cy = (i ? v->cy : (float)o->row) - v->top, ca = i ? a : 0.75f * a;
        if (cy < -0.4f || cy > (float)shown - 0.6f || (!i && o->step != PSEL_DONE)) {
            continue;
        }
        flash = i && s->input && s->step == PSEL_GRID ? beat + 1.6f * (1.0f - m_clamp01((now - v->moveAt) / 0.25f)) : 0.0f;
        sel_ring(x0 + (cx + 0.5f) * step, y0 + (cy + 0.5f) * step, r0, who, flash, ca);
    }

    /* how far down the list it is */
    if (rows > shown) {
        float x = x0 + PORT_SEL_COLS * step + 12.0f, h = (float)shown * step, y = y0 + h * v->top / (float)rows;
        u_rect(x, y0, x + 6.0f, y0 + h, u_rgba(255, 255, 255, 0.12f * a));
        u_rect(x, y, x + 6.0f, y + h * (float)shown / (float)rows, sel_tint(side, 0.95f * a));
    }
}

/* ------------------------------------------------------------------------------------------------ the card of a step */
/* a row of a card's list; returns its text's top */
static float sel_line(int side, float x, float y, float w, float h, float at)
{
    float d = m_clamp01(1.0f - (at < 0.0f ? -at : at));
    u_rect(x, y, x + w, y + h - 6.0f, u_rgba(255, 255, 255, 0.045f));
    if (d > 0.0f) {
        u_rect4(x, y, x + w, y + h - 6.0f, sel_tint(side, 0.95f * d), sel_tint(side, 0.20f * d), sel_tint(side, 0.12f * d), sel_tint(side, 0.80f * d));
        u_rect(x, y, x + 8.0f, y + h - 6.0f, u_rgba(255, 232, 170, d));
    }
    return y + (h - 6.0f) * 0.5f;
}

static void sel_arrows(float x0, float x1, float cy, float now, unsigned c)
{
    float bob = 4.0f * m_sin(now * 6.0f);
    hud_tri(UX(x0 - bob), UY(cy - 14.0f), c, UX(x0 - bob), UY(cy + 14.0f), c, UX(x0 - 20.0f - bob), UY(cy), c);
    hud_tri(UX(x1 + bob), UY(cy - 14.0f), c, UX(x1 + bob), UY(cy + 14.0f), c, UX(x1 + 20.0f + bob), UY(cy), c);
}

/* the card's height in each step (PSEL_ order); 0: no card */
static const float kSelCardH[] = {0.0f, 330.0f, 418.0f, 678.0f, 678.0f, 300.0f, 390.0f, 250.0f, 0.0f};

static void sel_card(int side, float x, float w, float yc, float now, float dt)
{
    static char set[2][4][24];
    const PortSelSide *s = &sSelSt.side[side];
    SelView *v = &sSelView[side];
    float k = m_clamp01((now - v->cardAt) / 0.18f), h, y, keep = sUA, step, mid, pad = 32.0f, cw, move = m_clamp01(dt * 18.0f);
    const char *title;
    unsigned white = 0, grey = 0;
    int i, rows = 0, cur = 0;

    k = 1.0f - (1.0f - k) * (1.0f - k);
    sUA = keep * k;
    h = kSelCardH[s->step];
    white = u_rgba(255, 255, 255, 1.0f);
    grey = u_rgba(206, 218, 242, 0.80f);
    cw = w - 2.0f * pad;
    switch (s->step) {
    case PSEL_FORM:
        title = sel_tr("TRANSFORMACIONES", "TRANSFORMATIONS");
        cur = s->form;
        break;
    case PSEL_CUSTOM:
        title = sel_tr("PERSONALIZADOS", "CUSTOM FIGHTERS");
        cur = s->customCol;
        break;
    case PSEL_ITEMSET:
        title = sel_tr("PERSONALIZACIÓN", "CUSTOMIZATION");
        rows = 4;
        cur = s->set;
        break;
    case PSEL_ITEMS:
    case PSEL_ITEMINFO:
        title = sel_tr("OBJETOS", "ITEMS");
        rows = PORT_SEL_ITEMS;
        cur = s->itemCur;
        break;
    case PSEL_COSTUME:
        title = sel_tr("TRAJE", "COSTUME");
        cur = s->costume;
        break;
    case PSEL_TEAM:
        title = sel_tr("EQUIPO", "TEAM");
        break;
    default:
        sUA = keep;
        return;
    }
    if (v->px < 0.0f) {
        v->px = (float)cur;
    }
    v->px = sel_ease(v->px, (float)cur, move);
    y = yc - h * 0.5f + 30.0f * (1.0f - k);
    mid = x + w * 0.5f;

    u_rect(x - 10.0f, y - 10.0f, x + w + 10.0f, y + h + 10.0f, u_rgba(0, 0, 0, 0.35f));
    u_rect4(x, y, x + w, y + h, u_rgba(20, 34, 72, 1.0f), u_rgba(20, 34, 72, 1.0f), u_rgba(7, 11, 28, 1.0f), u_rgba(7, 11, 28, 1.0f));
    u_rect(x, y, x + w, y + 6.0f, sel_tint(side, 1.0f));
    sel_text(title, x + pad, y + 20.0f, MF_TITLE, 54.0f, cw * 0.72f, 0, white);
    v->count[0] = '\0';

    if (s->step == PSEL_FORM) {
        step = m_min(cw / (float)PORT_SEL_COLS, 104.0f);
        {
            float x0 = mid - (float)(s->forms - 1) * 0.5f * step;
            sel_chips(s->formId, x0, y + 172.0f, step, step * 0.47f, 1.0f, 1.0f, NULL, 0);
            sel_ring(x0 + v->px * step, y + 172.0f, step * 0.47f, side, 0.5f + 0.5f * m_sin(now * 5.0f), 1.0f);
        }
        snprintf(v->count, sizeof(v->count), "%d / %d", s->form + 1, s->forms);
        sel_text(s->formName[0] ? s->formName : s->name, mid, y + 252.0f, MF_ITEM, 40.0f, cw, 1, u_rgba(255, 220, 128, 1.0f));
    } else if (s->step == PSEL_CUSTOM) {
        step = m_min(cw / (float)PORT_SEL_COLS, 104.0f);
        {
            float x0 = mid - 3.0f * step;
            sel_chips(s->customId, x0, y + 162.0f, step, step * 0.47f, 1.0f, 1.0f, NULL, 0);
            sel_chips(s->customId + PORT_SEL_COLS, x0, y + 162.0f + step, step, step * 0.47f, 1.0f, 1.0f, NULL, 0);
            sel_ring(x0 + v->px * step, y + 162.0f + (float)s->customRow * step, step * 0.47f, side, 0.5f + 0.5f * m_sin(now * 5.0f), 1.0f);
        }
        sel_text(s->name, mid, y + h - 72.0f, MF_ITEM, 38.0f, cw, 1, u_rgba(255, 220, 128, 1.0f));
    } else if (s->step == PSEL_ITEMSET) {
        for (i = 0; i < rows; i++) {
            float ty = sel_line(side, x + pad, y + 110.0f + (float)i * 66.0f, cw, 66.0f, (float)i - v->px) - 25.0f;
            unsigned c = i >= s->sets ? u_rgba(206, 218, 242, 0.25f) : i == cur ? white : grey;
            if (i == 0) {
                snprintf(set[side][i], sizeof(set[side][i]), "%s", sel_tr("Normal", "Normal"));
            } else {
                snprintf(set[side][i], sizeof(set[side][i]), "%s %d", sel_tr("Opción", "Custom"), i);
            }
            sel_text(set[side][i], x + pad + 30.0f, ty, MF_ITEM, 38.0f, cw - 80.0f, 0, c);
            if (i == cur && i > 0 && s->chara != PORT_SEL_RANDOM) { /* towards the middle of the screen: its items */
                float ax = x + w - pad - 34.0f, ay = ty + 25.0f, f = side ? -1.0f : 1.0f;
                hud_tri(UX(ax), UY(ay - 13.0f), white, UX(ax), UY(ay + 13.0f), white, UX(ax + f * 18.0f), UY(ay), white);
            }
        }
    } else if (s->step == PSEL_ITEMS || s->step == PSEL_ITEMINFO) {
        for (i = 0; i < rows; i++) {
            float ty = sel_line(side, x + pad, y + 104.0f + (float)i * 50.0f, cw, 50.0f, (float)i - v->px) - 19.0f;
            int usable = i < s->itemSlots || i == PORT_SEL_ITEMS - 1;
            unsigned c = !usable ? u_rgba(206, 218, 242, 0.25f) : i == cur ? white : s->item[i][0] ? grey : u_rgba(206, 218, 242, 0.45f);
            sel_text(s->item[i][0] ? s->item[i] : usable ? sel_tr("Vacío", "Empty") : "- - -", x + pad + 24.0f, ty, MF_ITEM, 29.0f, cw - 110.0f, 0, c);
            if (s->itemCost[i] > 0) {
                snprintf(v->value[i], sizeof(v->value[i]), "%d", s->itemCost[i]);
                sel_text(v->value[i], x + w - pad - 24.0f, ty, MF_ITEM, 29.0f, 60.0f, 2, u_rgba(255, 214, 110, 1.0f));
            }
        }
        snprintf(v->count, sizeof(v->count), "%d / %d", s->itemUsed, s->itemLimit);
        u_rect(x + pad, y + 520.0f, x + w - pad, y + 522.0f, s->step == PSEL_ITEMINFO ? sel_tint(side, 1.0f) : u_rgba(255, 255, 255, 0.18f));
        if (s->itemDesc[0] && (!sSelSt.twoPads || side == 0 || !sSelSt.side[0].itemDesc[0])) {
            mm_desc(s->itemDesc, x + pad, y + 534.0f, cw, 27.0f, u_rgba(225, 232, 246, s->step == PSEL_ITEMINFO ? 1.0f : 0.7f));
        }
    } else if (s->step == PSEL_COSTUME) {
        const char *name = s->costumeName[0] ? s->costumeName : sel_tr("Traje", "Costume");
        float tw = m_min(u_text_w(name, MF_ITEM, 48.0f, 0.5f), cw - 90.0f);
        sel_text(name, mid, y + 128.0f, MF_ITEM, 48.0f, cw - 90.0f, 1, white);
        sel_arrows(mid - tw * 0.5f - 24.0f, mid + tw * 0.5f + 24.0f, y + 160.0f, now, u_rgba(255, 226, 140, 1.0f));
        for (i = 0; i < s->costumes && i < 12; i++) {
            float dx = mid + ((float)i - (float)(s->costumes - 1) * 0.5f) * 40.0f;
            u_circle(dx, y + 238.0f, i == cur ? 11.0f : 7.0f, 0.0f, i == cur ? sel_tint(side, 1.0f) : u_rgba(255, 255, 255, 0.35f),
                     i == cur ? sel_tint(side, 1.0f) : u_rgba(255, 255, 255, 0.35f));
        }
        snprintf(v->count, sizeof(v->count), "%d / %d", s->costume + 1, s->costumes);
    } else { /* the team: its places are over the name; here what the button does */
        const char *what = s->cur >= PORT_SEL_TEAM ? sel_tr("Equipo completo", "Team complete")
                         : s->cur < s->members ? s->name : sel_tr("Añadir personaje", "Add a fighter");
        sel_line(side, x + pad, y + 112.0f, cw, 84.0f, 0.0f);
        sel_text(what, mid, y + 124.0f, MF_ITEM, 42.0f, cw - 90.0f, 1, white);
        sel_arrows(x + pad - 8.0f, x + w - pad + 8.0f, y + 151.0f, now, u_rgba(255, 226, 140, 1.0f));
        for (i = 0; i <= PORT_SEL_TEAM; i++) {
            float dx = mid + ((float)i - 2.5f) * 40.0f;
            int on = i == s->cur;
            unsigned c = on ? sel_tint(side, 1.0f) : u_rgba(255, 255, 255, i <= s->members || i == PORT_SEL_TEAM ? 0.45f : 0.15f);
            u_circle(dx, y + 218.0f, on ? 11.0f : 7.0f, 0.0f, c, c);
        }
        snprintf(v->count, sizeof(v->count), "%d / %d", s->members, PORT_SEL_TEAM);
    }
    if (v->count[0]) {
        u_text_sh(v->count, x + w - pad, y + 34.0f, MF_ITEM, 34.0f, 0.5f, 2, u_rgba(255, 214, 110, 1.0f), 2.0f);
    }
    sUA = keep;
}

/* ------------------------------------------------------------------------------------------------ the screen */
static void sel_hints(void)
{
    const PortSelSide *s = &sSelSt.side[!sSelSt.twoPads && sSelSt.side[1].input];
    const char *ok = s->step == PSEL_DONE || s->step == PSEL_ITEMINFO || (s->step == PSEL_ITEMS && !s->item[s->itemCur & 7][0]) ? NULL
                   : s->step == PSEL_ITEMS ? sel_tr("Detalles", "Details") : sel_tr("Aceptar", "Select");
    const char *back = !sSelSt.twoPads && s->step == PSEL_TEAM ? sel_tr("Quitar", "Remove") : sel_tr("Volver", "Back");
    float w = 54.0f + u_text_w(back, MF_BODY, 32.0f, 0.0f), x;
    if (ok != NULL) {
        w += 54.0f + u_text_w(ok, MF_BODY, 32.0f, 0.0f) + 40.0f;
    }
    x = (sUW - w) * 0.5f;
    /* (the game's cross is the GamePad's B, its triangle the X: io_rt.c, gs_input.c) */
    if (ok != NULL) {
        x += mm_hint(x, 1006.0f, "B", ok);
    }
    mm_hint(x, 1006.0f, "X", back);
}

static void select_append(int target)
{
    static float lastNow, shownAt, stageAt = -1.0f;
    static unsigned lastTick;
    static int was, stale;
    float now = (float)SDL_GetTicks() / 1000.0f, dt = m_clamp01(now - lastNow), alpha, mid;
    int i, on;

    lastNow = now;
    on = target >= 0 && PortMenuModern_On() && PortSel_Read(&sSelSt);
    if (on) {
        stale = sSelSt.tick == lastTick ? stale + 1 : 0; /* (closed without saying so) */
        lastTick = sSelSt.tick;
        on = stale < 60;
    }
    if (!on || (sSelSt.stage && stageAt >= 0.0f && now - stageAt > 0.3f)) {
        /* closed, or on to the stage: the game's own screen, and none of the pictures kept */
        if (was) {
            sel_free();
            was = 0;
        }
        if (!on) {
            stageAt = -1.0f;
        }
        return;
    }
    if (!sSelSt.stage) {
        if (stageAt >= 0.0f) { /* back from the stage */
            shownAt = now;
        }
        stageAt = -1.0f;
    } else if (stageAt < 0.0f) {
        stageAt = now;
    }
    if (!mf_load() || gsDrawCount + 128 >= MAX_DRAWS || gsVertCount + 40000 >= MAX_VERTS) {
        return;
    }
    if (!was) {
        was = 1;
        shownAt = now;
        for (i = 0; i < 2; i++) {
            sSelView[i].top = sSelView[i].px = -1.0f;
            sSelView[i].step = -1;
        }
    }
    alpha = (1.0f - (float)sSelSt.fade / 128.0f) * m_clamp01((now - shownAt) / 0.25f);
    if (stageAt >= 0.0f) {
        alpha *= 1.0f - m_clamp01((now - stageAt) / 0.25f);
    }
    if (alpha <= 0.002f) {
        return;
    }
    sSelEn = sSelSt.english;
    sSelMade = 0;
    for (i = 0; i < 2; i++) {
        SelView *v = &sSelView[i];
        const PortSelSide *s = &sSelSt.side[i];
        if (v->step != s->step) {
            if (!(v->step == PSEL_ITEMS && s->step == PSEL_ITEMINFO) && !(v->step == PSEL_ITEMINFO && s->step == PSEL_ITEMS)) {
                v->cardAt = now;
                v->px = -1.0f;
            }
            v->step = s->step;
        }
        if (v->col != s->col || v->row != s->row) {
            v->moveAt = now;
            v->col = s->col;
            v->row = s->row;
        }
    }

    sUW = 1080.0f * (float)Port_PageAspectMilli() / 1000.0f;
    sUy = HUD_PIC_H / 1080.0f;
    sUx = HUD_PIC_W / sUW;
    mid = sUW * 0.5f;
    memset(&sHudDraw, 0, sizeof(sHudDraw));
    sHudDraw.target = target;
    sHudDraw.tex = white_tex();
    sHudDraw.pipeline = pipe_get(1u | 2u << 1 | 4u << 4 | 1u << 10 | 0u << 13 | 7u << 16 | 1u << 23); /* as hud_append */
    sHudVtx0 = gsVertCount;
    sHudOk = 1;
    hud_clip(0, 0, 0, 0, 0);
    sUA = alpha;
    sUTextN = 0;

    /* the stage's picture stays, dark, behind everything */
    u_rect4(0.0f, 0.0f, sUW, 1080.0f, u_rgba(12, 22, 48, 0.86f), u_rgba(12, 22, 48, 0.86f), u_rgba(5, 8, 20, 0.90f), u_rgba(5, 8, 20, 0.90f));
    for (i = 0; i < 2; i++) {
        sel_side(i, now);
    }

    /* the heading */
    u_rect4(mid - 560.0f, 0.0f, mid, 176.0f, u_rgba(4, 7, 18, 0.0f), u_rgba(4, 7, 18, 0.7f), u_rgba(4, 7, 18, 0.0f), u_rgba(4, 7, 18, 0.0f));
    u_rect4(mid, 0.0f, mid + 560.0f, 176.0f, u_rgba(4, 7, 18, 0.7f), u_rgba(4, 7, 18, 0.0f), u_rgba(4, 7, 18, 0.0f), u_rgba(4, 7, 18, 0.0f));
    u_text(sSelSt.training ? sel_tr("ENTRENAMIENTO  »", "TRAINING  »") : sSelSt.dpMax ? sel_tr("DUELO  »  BATALLA PD", "DUEL  »  DP BATTLE")
           : sSelSt.team ? sel_tr("DUELO  »  EQUIPOS", "DUEL  »  TEAMS") : sel_tr("DUELO  »", "DUEL  »"),
           mid, 34.0f, MF_ITEM, 24.0f, 3.0f, 1, u_rgba(255, 200, 90, 0.95f));
    u_text_sh(sel_tr("ELIGE A TU LUCHADOR", "CHOOSE YOUR FIGHTER"), mid, 58.0f, MF_TITLE, 66.0f, 2.0f, 1, u_rgba(255, 255, 255, 1.0f), 4.0f);
    u_rect(mid - 60.0f, 148.0f, mid + 60.0f, 154.0f, u_rgba(255, 140, 30, 1.0f));

    if (sSelSt.twoPads) { /* a grid and a card for each side */
        for (i = 0; i < 2; i++) {
            const float step = 68.0f, w = PORT_SEL_COLS * step;
            float x0 = i ? mid + 22.0f : mid - 40.0f - w;
            int card = sSelSt.side[i].step != PSEL_GRID && sSelSt.side[i].step != PSEL_DONE;
            float half = card && now - sSelView[i].cardAt > 0.2f ? kSelCardH[sSelSt.side[i].step] * 0.5f : 0.0f;
            u_rect4(x0 - 14.0f, 182.0f, x0 + w + 24.0f, 810.0f, u_rgba(9, 15, 36, 0.88f), u_rgba(9, 15, 36, 0.88f), u_rgba(6, 9, 24, 0.88f), u_rgba(6, 9, 24, 0.88f));
            sel_grid(i, x0, 190.0f, step, 9, 1, card ? 0.22f : sSelSt.side[i].step == PSEL_DONE ? 0.5f : 1.0f, 496.0f - half, 496.0f + half, now, dt);
            sel_card(i, x0, w, 496.0f, now, dt);
        }
    } else { /* one grid, for the side being chosen */
        const float step = 106.0f, w = PORT_SEL_COLS * step;
        int side = sSelSt.side[1].input, card = sSelSt.side[side].step != PSEL_GRID && sSelSt.side[side].step != PSEL_DONE;
        float half = card && now - sSelView[side].cardAt > 0.2f ? kSelCardH[sSelSt.side[side].step] * 0.5f : 0.0f;
        sel_grid(side, mid - w * 0.5f, 186.0f, step, 7, 0, card ? 0.22f : 1.0f, 550.0f - half, 550.0f + half, now, dt);
        sel_card(side, mid - w * 0.5f, w, 550.0f, now, dt);
    }
    sel_hints();

    hud_flush();
    u_text_draw();
    sUA = 1.0f;
}
