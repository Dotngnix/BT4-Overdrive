/* WiiU-PORT-LAB: the fight HUD's other styles, chosen in the port's options ("Fight HUD"). GPL-3.0. Included by
 * hud_modern.inc, whose numbers (MView), portraits, letters and combo counter they share.
 *
 *   HUD_LONG     after the PC port's "Extended health bars": framed bars from the corner to the timer
 *   HUD_COMPACT  small and unframed, to leave the picture free
 *   HUD_ARENA    slanted, thick and coloured by side, after today's arena fighters
 *   HUD_SCOUTER  the health as a ring round the fighter, with a scouter's readout beside it
 *
 * All of it is straight quads and arcs of plain colours: fewer vertices than the modern style's curved strips. It can
 * be made on core 0 (fe_thread, gs_gx2.c): nothing here makes a texture but m_art, or uses menu_modern.inc.
 */

/* ------------------------------------------------------------------------------------------------ shapes
 * In layout units, x from the side's own edge (VX mirrors it). */

/* a slanted box: x0..x1 at the bottom, the top `cut` further in; a colour for each corner */
static void s_box4(float x0, float x1, float y, float h, float cut, unsigned tl, unsigned tr, unsigned br, unsigned bl)
{
    m_plate(VX(x0 + cut), VY(y), VX(x1 + cut), VY(y), VX(x1), VY(y + h), VX(x0), VY(y + h), tl, tr, br, bl);
}
static void s_box(float x0, float x1, float y, float h, float cut, unsigned top, unsigned bottom)
{
    s_box4(x0, x1, y, h, cut, top, top, bottom, bottom);
}

/* a line w units thick whichever way it goes (hud_line's w is in GS pixels, wider than high) */
static void s_line(float x0, float y0, float x1, float y1, float w, unsigned c0, unsigned c1)
{
    float dx = x1 - x0, dy = y1 - y0, l = hud_sqrt(dx * dx + dy * dy), nx, ny;
    if (l < 1e-3f) {
        return;
    }
    nx = -dy / l * w * 0.5f;
    ny = dx / l * w * 0.5f;
    m_plate(VX(x0 + nx), VY(y0 + ny), VX(x1 + nx), VY(y1 + ny), VX(x1 - nx), VY(y1 - ny), VX(x0 - nx), VY(y0 - ny), c0, c1, c1, c0);
}

/* a convex shape of n points, and its edge */
static void s_poly(const float *p, int n, unsigned top, unsigned bottom)
{
    float y0 = p[1], y1 = p[1];
    unsigned c[16];
    int i;
    for (i = 1; i < n; i++) {
        y0 = m_min(y0, p[i * 2 + 1]);
        y1 = m_max(y1, p[i * 2 + 1]);
    }
    for (i = 0; i < n; i++) {
        c[i] = cmix(top, bottom, (p[i * 2 + 1] - y0) / m_max(y1 - y0, 1.0f));
    }
    for (i = 1; i + 1 < n; i++) {
        hud_tri(VX(p[0]), VY(p[1]), c[0], VX(p[i * 2]), VY(p[i * 2 + 1]), c[i], VX(p[i * 2 + 2]), VY(p[i * 2 + 3]), c[i + 1]);
    }
}
static void s_edge(const float *p, int n, float w, unsigned c)
{
    int i;
    for (i = 0; i < n; i++) {
        int j = (i + 1) % n;
        s_line(p[i * 2], p[i * 2 + 1], p[j * 2], p[j * 2 + 1], w, c, c);
    }
}

/* a ring's part between the radii r0 and r1, from the angle a0 to a1 (0: inwards, a quarter turn: down), a colour at
   each end */
static void s_arc(float cx, float cy, float r0, float r1, float a0, float a1, unsigned c0, unsigned c1)
{
    int i, n = (int)((a1 - a0) * 4.0f + 0.999f); /* (a step every 14 degrees: round at these sizes) */
    float px0 = 0.0f, py0 = 0.0f, px1 = 0.0f, py1 = 0.0f;
    unsigned pc = c0;
    n = n < 1 ? 1 : n;
    for (i = 0; i <= n; i++) {
        float t = (float)i / (float)n, a = a0 + (a1 - a0) * t, c = m_cos(a), s = m_sin(a);
        float x0 = VX(cx + c * r0), y0 = VY(cy + s * r0), x1 = VX(cx + c * r1), y1 = VY(cy + s * r1);
        unsigned k = cmix(c0, c1, t);
        if (i > 0) {
            m_plate(px1, py1, x1, y1, x0, y0, px0, py0, pc, k, k, pc);
        }
        px0 = x0; py0 = y0; px1 = x1; py1 = y1;
        pc = k;
    }
}

/* a disc (hud_circle's is one of GS pixels, not round on the screen) */
static void s_disc(float cx, float cy, float r, unsigned middle, unsigned edge)
{
    int i;
    for (i = 0; i < HUD_SEGS; i++) {
        int j = (i + 1) % HUD_SEGS;
        hud_tri(VX(cx), VY(cy), middle, VX(cx + sCircle[i * 2] * r), VY(cy + sCircle[i * 2 + 1] * r), edge,
                VX(cx + sCircle[j * 2] * r), VY(cy + sCircle[j * 2 + 1] * r), edge);
    }
}

/* text at x from the side's edge; align 0: from there inwards, 1: centred, 2: up to there */
static void s_text(const char *t, float x, float y, float size, int align, unsigned top, unsigned bottom)
{
    m_text(t, sRight ? sMW - x : x, y, size, sRight ? 2 - align : align, top, bottom, rgba(4, 10, 28, 0.95f));
}

/* the fighter's portrait, pw units wide, its face at (x, y), cut to a convex shape of n points */
static void s_portrait(const FpMember *m, float x, float y, float pw, const float *p, int n)
{
    GsTex tex = m_art(m->present ? m->path : NULL);
    int known = m->chara >= 0 && m->chara < (int)(sizeof(kMFace) / sizeof(kMFace[0])), i, k;
    float fu = (known ? kMFace[m->chara][0] : 128.0f) / M_ART_W, fv = (known ? kMFace[m->chara][1] : 150.0f) / M_ART_H;
    GsDraw keep = sHudDraw;
    if (tex == 0) {
        return;
    }
    m_tex_begin(tex);
    for (i = 1; i + 1 < n; i++) {
        const int at[3] = {0, i, i + 1};
        for (k = 0; k < 3; k++) {
            float px = p[at[k] * 2], py = p[at[k] * 2 + 1];
            hud_vtx(VX(px), VY(py), rgba(128, 128, 128, 1));
            gsVerts[gsVertCount - 1].s = m_clamp01(fu + (px - x) / pw); /* (VX mirrors it whole on the right side) */
            gsVerts[gsVertCount - 1].t = m_clamp01(fv + (py - y) / (pw * 2.0f));
        }
    }
    hud_flush();
    sHudDraw = keep;
}
#define S_ROUND 16
static void s_portrait_round(const FpMember *m, float cx, float cy, float r, float facedy, float pw)
{
    float p[S_ROUND * 2];
    int i;
    for (i = 0; i < S_ROUND; i++) {
        float a = 6.2831853f * (float)i / S_ROUND;
        p[i * 2] = cx + m_cos(a) * r;
        p[i * 2 + 1] = cy + m_sin(a) * r;
    }
    s_portrait(m, cx, cy + facedy, pw, p, S_ROUND);
}

/* ------------------------------------------------------------------------------------------------ gauges */

/* the bar being spent, over the next one's colour, with the damage just taken in red */
static void s_health(const MView *v, float x0, float x1, float y, float h, float cut)
{
    const float len = x1 - x0;
    s_box(x0, x1, y, h, cut, rgba(8, 14, 30, 0.85f), rgba(16, 26, 48, 0.85f));
    if (v->left > 1) {
        s_box(x0, x1, y, h, cut, colk(m_barcol(v->left - 1, 0), 0.62f, 1), colk(m_barcol(v->left - 1, 0), 0.4f, 1));
    }
    if (v->trailPart > v->barPart + 0.002f) {
        s_box(x0 + len * v->barPart, x0 + len * v->trailPart, y, h, cut, rgba(255, 70, 50, 1), M_LOST);
    }
    if (v->barPart > 0.002f) {
        float xe = x0 + len * v->barPart;
        s_box(x0, xe, y, h, cut, colk(m_barcol(v->left, 1), 1, 1), colk(m_barcol(v->left, 0), 0.9f, 1));
        s_box(x0 + cut * 0.62f, xe + cut * 0.62f, y, h * 0.38f, cut * 0.38f, rgba(255, 255, 255, 0.5f), rgba(255, 255, 255, 0.12f));
    }
}

/* the bars in reserve: one mark each, in its bar's colour while it is there */
static void s_pips(const MView *v, float x, float y, float step, float w, float h, float cut)
{
    int i;
    for (i = 1; i < v->bars; i++, x += step) {
        s_box(x - 1.5f, x + w + 1.5f, y - 1.5f, h + 3.0f, cut, rgba(0, 0, 0, 0.75f), rgba(0, 0, 0, 0.75f));
        if (i < v->left) {
            s_box(x, x + w, y, h, cut, colk(m_barcol(i, 1), 1, 1), colk(m_barcol(i, 0), 1, 1));
        }
    }
}

/* what ki cell i shows: how full it is, up to where it was just spent, and how far max power has filled over it */
static void s_ki_cell(const MView *v, int i, float *fill, float *lost, float *power)
{
    *fill = m_clamp01((v->mpOn ? v->mp : v->ki) - (float)i);
    *lost = v->mpOn ? 0.0f : m_clamp01(v->kiTrail - (float)i);
    *power = v->mpOn ? 0.0f : m_clamp01(v->mp - (float)i);
}
static void s_ki(const MView *v, float x, float y, float step, float w, float h, float cut)
{
    const unsigned char (*col)[3] = v->mpOn ? kMMp : kMKi;
    int i;
    for (i = 0; i < v->kiBars; i++, x += step) {
        float fill, lost, power;
        s_ki_cell(v, i, &fill, &lost, &power);
        s_box(x - 2.0f, x + w + 2.0f, y - 2.0f, h + 4.0f, cut, rgba(4, 10, 26, 0.8f), rgba(4, 10, 26, 0.8f));
        if (lost > fill + 0.01f) {
            s_box(x + w * fill, x + w * lost, y, h, cut, M_LOST, M_LOST);
        }
        if (fill > 0.01f) {
            s_box(x, x + w * fill, y, h, cut, colk(col[0], v->pulse, 1), colk(col[1], v->pulse, 1));
        }
        if (power > 0.01f) {
            s_box(x, x + w * power, y, h, cut, colk(kMMp[0], v->charge, 1), colk(kMMp[1], v->charge, 1));
        }
    }
}

/* how full blast stock i is (0..1), and how many there are to show */
static float s_stock(const MView *v, int i) { return i < v->stocks ? 1.0f : i == v->stocks && i < v->stockMost ? v->stockPart : 0.0f; }
static int s_stocks(const MView *v)
{
    int n = v->stockMost > v->stocks ? v->stockMost : v->stocks;
    return n < 1 ? 1 : n > 10 ? 10 : n;
}
static void s_diamonds(const MView *v, float x, float y, float step, float r)
{
    int i, n = s_stocks(v);
    for (i = 0; i < n; i++, x += step) {
        float k = s_stock(v, i), q = r * k, o = r + 2.5f;
        unsigned dark = rgba(4, 10, 26, 0.85f), c = k >= 1.0f ? rgba(90, 190, 255, 1) : rgba(50, 110, 190, 1);
        unsigned top = k >= 1.0f ? rgba(225, 250, 255, 1) : c;
        m_plate(VX(x), VY(y - o), VX(x + o), VY(y), VX(x), VY(y + o), VX(x - o), VY(y), dark, dark, dark, dark);
        if (k > 0.02f) {
            m_plate(VX(x), VY(y - q), VX(x + q), VY(y), VX(x), VY(y + q), VX(x - q), VY(y), top, c, c, c);
        }
    }
}

/* a team's others: a small health bar each, an arrow over the one a switch would bring in, red when beaten */
static void s_team(const MView *v, float x, float y, float step, float w, float h, float cut)
{
    const FpSide *f = v->f;
    int i;
    for (i = 0; i < f->count && i < FP_MEMBERS; i++) {
        const FpMember *m = &f->m[i];
        float part = m_clamp01((float)m->hp / (m->hpMax > 0 ? (float)m->hpMax : 10000.0f));
        if (i == f->active || !m->present) {
            continue;
        }
        s_box(x - 2.0f, x + w + 2.0f, y - 2.0f, h + 4.0f, cut, m->hp > 0 ? rgba(4, 10, 26, 0.85f) : rgba(110, 12, 12, 0.85f),
              rgba(4, 10, 26, 0.85f));
        if (m->hp > 0) {
            int bar = (m->hp + 9999) / 10000;
            s_box(x, x + w * part, y, h, cut, colk(m_barcol(bar, 1), 1, 1), colk(m_barcol(bar, 0), 1, 1));
        }
        if (i == f->next) {
            unsigned c = rgba(255, 230, 120, 1);
            float mid = x + w * 0.5f + cut;
            hud_tri(VX(mid - 6.0f), VY(y - 12.0f), c, VX(mid + 6.0f), VY(y - 12.0f), c, VX(mid), VY(y - 5.0f), c);
        }
        x += step;
    }
}

/* ------------------------------------------------------------------------------------------------ long bars */
static void s_long_side(const MView *v)
{
    /* the timer's plate (m_timer) leans 14 over 62: the frame's end follows it */
    const float end = sMW * 0.5f - 74.0f, low = 150.0f + (end - 150.0f) * 0.62f;
    const float hex[12] = {14, 82, 50, 18, 124, 18, 160, 82, 124, 146, 50, 146};
    const float in[12] = {23, 82, 55, 26, 119, 26, 151, 82, 119, 138, 55, 138};
    const float up[8] = {122, 10, end, 10, end + 12, 64, 122, 64}, dn[8] = {122, 64, low, 64, low - 22, 92, 122, 92};
    unsigned steel = rgba(132, 178, 232, 0.95f), top = rgba(30, 58, 112, 0.92f), bot = rgba(8, 18, 44, 0.92f);
    char buf[12];

    s_poly(up, 4, top, bot);
    s_poly(dn, 4, bot, bot);
    s_line(122, 10, end, 10, 2.5f, steel, steel);
    s_line(end, 10, end + 12, 64, 2.5f, steel, steel);
    s_line(low, 64, end + 12, 64, 2.5f, steel, steel);
    s_line(low, 64, low - 22, 92, 2.5f, steel, steel);
    s_line(low - 22, 92, 130, 92, 2.5f, steel, steel);

    m_shake(v);
    s_pips(v, 166, 18, 34, 27, 7, -2);
    s_health(v, 160, end + 3, 31, 24, -5);
    sDx = sDy = 0.0f;
    s_ki(v, 162, 70, (low - 190.0f) / (float)v->kiBars, (low - 190.0f) / (float)v->kiBars - 7.0f, 14, 5);

    s_poly(hex, 6, rgba(200, 226, 255, 1), rgba(70, 110, 176, 1));
    s_poly(in, 6, rgba(44, 84, 150, 1), rgba(8, 16, 40, 1));
    s_portrait(v->m, 87, 84, 190, in, 6);

    s_diamonds(v, 176, 112, 25, 9);
    m_itoa(v->stocks, buf);
    s_text(buf, 143, 158, 36, 1, rgba(255, 255, 255, 1), rgba(120, 206, 255, 1));
    s_team(v, 172, 136, 66, 56, 9, 3);
}

/* ------------------------------------------------------------------------------------------------ compact */
static void s_compact_side(const MView *v)
{
    unsigned dark = rgba(0, 0, 0, 0.5f), none = rgba(0, 0, 0, 0), ring = rgba(255, 255, 255, 0.9f);
    char buf[12];

    s_box4(66, 470, 30, 54, 0, dark, none, none, dark);
    m_shake(v);
    s_pips(v, 126, 37, 19, 14, 5, 0);
    s_health(v, 124, 424, 48, 11, 0);
    sDx = sDy = 0.0f;
    s_ki(v, 124, 67, 300.0f / (float)v->kiBars, 300.0f / (float)v->kiBars - 5.0f, 6, 0);

    s_disc(68, 66, 45, rgba(24, 34, 54, 0.95f), rgba(8, 12, 22, 0.95f));
    s_portrait_round(v->m, 68, 66, 43, 2, 128);
    s_arc(68, 66, 42, 45, 0.0f, 6.2831853f, ring, ring);
    /* the stock's badge: its rim fills up to the next */
    s_disc(102, 100, 19, rgba(10, 18, 36, 1), rgba(10, 18, 36, 1));
    if (v->stockPart > 0.01f) {
        s_arc(102, 100, 15.5f, 19, -1.5707963f, -1.5707963f + 6.2831853f * v->stockPart, rgba(70, 170, 255, 1), rgba(200, 240, 255, 1));
    }
    m_itoa(v->stocks, buf);
    s_text(buf, 100, 108, 17, 1, rgba(255, 255, 255, 1), rgba(190, 228, 255, 1));
    s_team(v, 132, 90, 44, 36, 5, 0);
}

static void s_compact_timer(const FpState *st, float now)
{
    float cx = sMW * 0.5f;
    unsigned mid = rgba(255, 255, 255, 0.85f), end = rgba(255, 255, 255, 0);
    m_timer_text(st, cx, 58, 32.0f, now);
    s_line(cx - 46, 70, cx, 70, 2.5f, end, mid);
    s_line(cx, 70, cx + 46, 70, 2.5f, mid, end);
}

/* ------------------------------------------------------------------------------------------------ arena */
static const unsigned char kSArena[2][2][3] = {{{255, 150, 40}, {236, 56, 24}}, {{70, 190, 255}, {30, 84, 232}}}; /* left, right */

static void s_arena_side(const MView *v)
{
    /* everything leans as the portrait's edge does: 44 across in 150 down */
#define LEAN(h) ((h) * (44.0f / 150.0f))
    const unsigned char (*side)[3] = kSArena[sRight];
    const float end = m_min(780.0f, sMW * 0.5f - 112.0f), kiW = m_min(420.0f, end - 250.0f) / (float)v->kiBars;
    const float face[8] = {0, 0, 214, 0, 170, 150, 0, 150};
    unsigned dark = rgba(6, 8, 16, 0.82f), none = rgba(6, 8, 16, 0.0f);
    float x;
    char buf[12];
    int i, n = s_stocks(v);

    s_box4(150, end + 60, 14, 86, LEAN(86), dark, none, none, dark);
    s_poly(face, 4, colk(side[1], 0.55f, 1), rgba(10, 10, 18, 1));
    s_portrait(v->m, 98, 82, 300, face, 4);
    s_box(170, 183, 0, 150, 44, colk(side[0], 1, 1), colk(side[1], 1, 1));
    s_box(0, 170, 144, 6, LEAN(6), colk(side[1], 1, 1), colk(side[1], 1, 1));

    m_shake(v);
    s_pips(v, 226, 21, 38, 32, 8, LEAN(8));
    s_box(212, end + 4, 34, 36, LEAN(36), rgba(255, 255, 255, 0.95f), rgba(190, 200, 220, 0.95f));
    s_health(v, 216, end, 37, 30, LEAN(30));
    if (v->barPart > 0.002f) { /* the bar's end, lit */
        x = 216 + (end - 216) * v->barPart;
        s_box(m_max(216, x - 5), x, 37, 30, LEAN(30), rgba(255, 255, 255, 0.95f), rgba(255, 255, 255, 0.75f));
    }
    sDx = sDy = 0.0f;
    s_ki(v, 206, 78, kiW, kiW - 8.0f, 15, LEAN(15));

    /* the stock: its number by the portrait, a slab for each */
    m_itoa(v->stocks, buf);
    s_text(buf, 208, 143, 38, 1, rgba(255, 255, 255, 1), colk(side[0], 1, 1));
    for (i = 0, x = 240; i < n; i++, x += 27) {
        float k = s_stock(v, i);
        s_box(x - 2, x + 22, 106, 14, LEAN(14), rgba(6, 8, 16, 0.85f), rgba(6, 8, 16, 0.85f));
        if (k > 0.02f) {
            float b = k >= 1.0f ? 1.0f : 0.6f;
            s_box(x, x + 20 * k, 108, 10, LEAN(10), rgba(200 * b, 245 * b, 255 * b, 1), rgba(60 * b, 160 * b, 255 * b, 1));
        }
    }
    s_team(v, 240, 134, 74, 64, 10, LEAN(10));
#undef LEAN
}

static void s_arena_timer(const FpState *st, float now)
{
    float cx = sMW * 0.5f;
    const float plate[8] = {cx - 92, 0, cx + 92, 0, cx + 68, 80, cx - 68, 80};
    int k;
    s_poly(plate, 4, rgba(24, 26, 40, 0.95f), rgba(6, 8, 16, 0.95f));
    for (k = 0; k < 2; k++) { /* each half's edge in its side's colour */
        float s = k ? 1.0f : -1.0f;
        unsigned c0 = colk(kSArena[k][0], 1, 1), c1 = colk(kSArena[k][1], 1, 1);
        s_line(cx + s * 92, 0, cx + s * 68, 80, 6.0f, c0, c1);
        s_line(cx + s * 70, 80, cx + s * 3, 80, 6.0f, c1, c0);
    }
    m_timer_text(st, cx, 64, 48.0f, now);
}

/* ------------------------------------------------------------------------------------------------ scouter */
#define SC_A0 2.3561945f /* the ring's opening is at the bottom: from down and out, over the top, to down and in */
#define SC_SPAN 4.712389f
static void s_scouter_side(const MView *v)
{
    const float cx = 116, cy = 116;
    unsigned line = rgba(120, 255, 170, 0.9f), faint = rgba(120, 255, 170, 0.35f), glass = rgba(8, 46, 30, 0.72f);
    unsigned dark = rgba(3, 18, 12, 0.85f);
    float a, turn;
    char buf[16];
    int i;

    s_box4(150, 560, 24, 104, 0, glass, rgba(8, 46, 30, 0), rgba(8, 46, 30, 0), glass);
    s_disc(cx, cy, 104, rgba(18, 84, 54, 0.9f), rgba(4, 24, 16, 0.75f));
    s_portrait_round(v->m, cx, cy, 70, 0, 200);

    /* the health's ring; round it, the bars in reserve */
    m_shake(v);
    s_arc(cx, cy, 71, 91, SC_A0, SC_A0 + SC_SPAN, dark, dark);
    if (v->left > 1) {
        s_arc(cx, cy, 73, 89, SC_A0, SC_A0 + SC_SPAN, colk(m_barcol(v->left - 1, 0), 0.5f, 1), colk(m_barcol(v->left - 1, 0), 0.62f, 1));
    }
    if (v->trailPart > v->barPart + 0.002f) {
        s_arc(cx, cy, 73, 89, SC_A0 + SC_SPAN * v->barPart, SC_A0 + SC_SPAN * v->trailPart, M_LOST, M_LOST);
    }
    if (v->barPart > 0.002f) {
        s_arc(cx, cy, 73, 89, SC_A0, SC_A0 + SC_SPAN * v->barPart, colk(m_barcol(v->left, 0), 1, 1), colk(m_barcol(v->left, 1), 1, 1));
    }
    a = SC_SPAN / (float)(v->bars > 1 ? v->bars - 1 : 1);
    for (i = 1; i < v->bars; i++) {
        float from = SC_A0 + a * (float)(i - 1);
        unsigned c = i < v->left ? colk(m_barcol(i, 0), 1, 1) : dark;
        s_arc(cx, cy, 95, 101, from + 0.04f, from + a - 0.04f, c, i < v->left ? colk(m_barcol(i, 1), 1, 1) : dark);
    }
    sDx = sDy = 0.0f;
    /* the reticle: a sweep going round it, and its marks */
    turn = v->now * 0.8f;
    turn -= 6.2831853f * (float)(int)(turn * 0.15915494f);
    s_arc(cx, cy, 105, 108, turn, turn + 1.1f, rgba(120, 255, 170, 0), line);
    s_arc(cx, cy, 105, 108, turn + 3.1415927f, turn + 4.2415927f, rgba(120, 255, 170, 0), line);

    /* the stock, in the ring's opening */
    m_itoa(v->stocks, buf);
    s_text(buf, cx, cy + 104, 34, 1, rgba(235, 255, 242, 1), rgba(120, 255, 170, 1));

    /* the readout: the health as a number, ki, stocks */
    s_line(222, 28, 222, 126, 2.5f, line, line);
    s_line(222, 28, 236, 28, 2.5f, line, line);
    s_line(222, 126, 236, 126, 2.5f, line, line);
    m_thousands(v->hp, buf);
    s_text(buf, 238, 60, 24, 0, rgba(235, 255, 242, 1), v->left > 1 ? line : rgba(255, 120, 90, 1));
    s_line(238, 70, 520, 70, 2.0f, line, faint);
    s_ki(v, 240, 80, 276.0f / (float)v->kiBars, 276.0f / (float)v->kiBars - 7.0f, 11, 0);
    s_diamonds(v, 249, 111, 24, 8);
    s_team(v, 238, 144, 56, 46, 7, 0);
}

static void s_scouter_timer(const FpState *st, float now)
{
    float cx = sMW * 0.5f, turn = now * 1.2f;
    unsigned line = rgba(120, 255, 170, 0.9f), clear = rgba(120, 255, 170, 0);
    s_disc(cx, 54, 46, rgba(18, 84, 54, 0.9f), rgba(4, 24, 16, 0.8f));
    s_arc(cx, 54, 44, 47, 0.0f, 6.2831853f, line, line);
    turn -= 6.2831853f * (float)(int)(turn * 0.15915494f);
    s_arc(cx, 54, 37, 41, turn, turn + 1.4f, clear, line);
    m_timer_text(st, cx, 67, 27.0f, now);
}

/* ------------------------------------------------------------------------------------------------ the style chosen */
static const MComboLook kSCombo[HUD_STYLES] = {
    [HUD_MODERN] = {214.0f, 188.0f, 1.0f, COMBO_PLATE, {150, 235, 255}},
    [HUD_LONG] = {40.0f, 182.0f, 1.0f, COMBO_PLATE, {132, 178, 232}},
    [HUD_COMPACT] = {30.0f, 134.0f, 0.8f, COMBO_BARE, {255, 255, 255}},
    [HUD_ARENA] = {24.0f, 300.0f, 1.5f, COMBO_PLATE, {255, 255, 255}},
    [HUD_SCOUTER] = {240.0f, 168.0f, 0.9f, COMBO_BRACKET, {120, 255, 170}},
};

/* (a switch, not a table of functions: a call through a pointer converts its pointers in the wpl-le code) */
static void m_style_side(int style, const FpSide *f, MAnim *an, float now, float dt)
{
    MView v;
    m_view(f, an, now, dt, &v);
    switch (style) {
    case HUD_LONG: s_long_side(&v); break;
    case HUD_COMPACT: s_compact_side(&v); break;
    case HUD_ARENA: s_arena_side(&v); break;
    case HUD_SCOUTER: s_scouter_side(&v); break;
    default: style = HUD_MODERN; m_side(&v); break;
    }
    m_combo(f, an, now, &kSCombo[style]);
}
static void m_style_timer(int style, const FpState *st, float now)
{
    switch (style) {
    case HUD_COMPACT: s_compact_timer(st, now); break;
    case HUD_ARENA: s_arena_timer(st, now); break;
    case HUD_SCOUTER: s_scouter_timer(st, now); break;
    default: m_timer(st, now); break;
    }
}
