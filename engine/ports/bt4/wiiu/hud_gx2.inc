/* WiiU-PORT-LAB: the script mods' HUD (port/src/gs/mods.c, e.g. the PC port's "Modern HUD" mod) drawn by the
 * Wii U's renderer. GPL-3.0. Included by gs_gx2.c.
 *
 * On the PC the shapes a mod asks for (Mods_HudRead: rectangles, lines, circles, gradients, polygons, strips, glows,
 * text, images, portraits) are drawn by Dear ImGui (port/src/gs/mods_ui.cpp), which this build does not have. Here
 * they become triangles in the frame's own vertex list (gsVerts) and draws (gsDraws) after the game's, into the
 * picture that is shown, through the same pipeline as the game's 2D: one alpha-blended, untextured triangle list
 * per clip rectangle. No texture, shader or allocation per frame.
 *
 * Coordinates: the scripts lay out in HUD units, MODS_HUD_H for the picture's height and sDraw.w for its width
 * (square units); the GS picture is 512 x 448 (HUD_PIC_W/H), so x * 512 / w, y * 448 / MODS_HUD_H.
 * Colours: 0xRRGGBBAA; an untextured GS draw takes the colour as it is and the alpha in the GS's scale
 * (0x80 = opaque), so the alpha is halved.
 *
 * Text is drawn over all the shapes, with the menus' letters (mods_menu.inc). Not drawn yet (counted once in err.txt):
 * images and portraits.
 */
#include "mods.h"

#define HUD_SEGS 24 /* a full circle's segments */
#define HUD_PIC_W 512.0f /* the picture drawn into (GS_W / GS_H are the GS memory's 1024 x 1024) */
#define HUD_PIC_H 448.0f

/* The unit circle in HUD_SEGS steps (cos, sin), and a square root, without the C library: its trigonometry is
   reached through the wpl-le boundary and faults (seen in Cemu inside the C library's cosine), and a table costs
   nothing per frame. */
static const float sCircle[HUD_SEGS * 2] = {1.0000000f,0.0000000f,0.9659258f,0.2588190f,0.8660254f,0.5000000f,0.7071068f,0.7071068f,0.5000000f,0.8660254f,0.2588190f,0.9659258f,0.0000000f,1.0000000f,-0.2588190f,0.9659258f,-0.5000000f,0.8660254f,-0.7071068f,0.7071068f,-0.8660254f,0.5000000f,-0.9659258f,0.2588190f,-1.0000000f,0.0000000f,-0.9659258f,-0.2588190f,-0.8660254f,-0.5000000f,-0.7071068f,-0.7071068f,-0.5000000f,-0.8660254f,-0.2588190f,-0.9659258f,-0.0000000f,-1.0000000f,0.2588190f,-0.9659258f,0.5000000f,-0.8660254f,0.7071068f,-0.7071068f,0.8660254f,-0.5000000f,0.9659258f,-0.2588190f};

static float hud_sqrt(float v)
{
    union { float f; uint32_t u; } x;
    int i;
    if (v <= 0.0f) {
        return 0.0f;
    }
    x.f = v;
    x.u = (x.u >> 1) + 0x1FC00000u; /* a first guess from the exponent, then Newton */
    for (i = 0; i < 3; i++) {
        x.f = 0.5f * (x.f + v / x.f);
    }
    return x.f;
}

static ModsHud sHud;
static void hud_mods_text(void); /* mods_menu.inc */
static float sHx, sHy;               /* HUD units -> GS pixels */
static uint32_t sHudVtx0;            /* the first vertex of the draw being filled (it was named sHudFirst, the
                                         same static as gs_gx2.c's first HUD draw: one variable for both) */
static GsDraw sHudDraw;              /* the draw being filled (its scissor is the clip) */
static int sHudOk;

static void hud_flush(void)
{
    if (gsVertCount > sHudVtx0 && gsDrawCount < MAX_DRAWS) {
        sHudDraw.first = sHudVtx0;
        sHudDraw.count = gsVertCount - sHudVtx0;
        gsDraws[gsDrawCount++] = sHudDraw;
    }
    sHudVtx0 = gsVertCount;
}

static void hud_vtx(float x, float y, unsigned c)
{
    Vtx *v;
    if (gsVertCount >= MAX_VERTS) {
        sHudOk = 0;
        return;
    }
    v = &gsVerts[gsVertCount++];
    v->x = x;
    v->y = y;
    v->z = 0.0f;
    v->r = (uint8_t)(c >> 24);
    v->g = (uint8_t)(c >> 16);
    v->b = (uint8_t)(c >> 8);
    v->a = (uint8_t)(((c & 0xFF) * 128 + 127) / 255);
    v->s = v->t = 0.0f;
    v->q = 1.0f;
}

static void hud_tri(float x0, float y0, unsigned c0, float x1, float y1, unsigned c1, float x2, float y2, unsigned c2)
{
    if (gsVertCount + 3 > MAX_VERTS) {
        sHudOk = 0;
        return;
    }
    hud_vtx(x0, y0, c0);
    hud_vtx(x1, y1, c1);
    hud_vtx(x2, y2, c2);
}

/* a quad a b c d (in order round it), each corner its colour */
static void hud_quad4(const float *p, unsigned ca, unsigned cb, unsigned cc, unsigned cd)
{
    hud_tri(p[0], p[1], ca, p[2], p[3], cb, p[4], p[5], cc);
    hud_tri(p[0], p[1], ca, p[4], p[5], cc, p[6], p[7], cd);
}

/* a segment as a band `w` pixels wide */
static void hud_line(float x0, float y0, float x1, float y1, float w, unsigned c)
{
    float dx = x1 - x0, dy = y1 - y0, l = hud_sqrt(dx * dx + dy * dy), nx, ny, q[8];
    if (l < 1e-4f) {
        return;
    }
    nx = -dy / l * w * 0.5f;
    ny = dx / l * w * 0.5f;
    q[0] = x0 + nx; q[1] = y0 + ny; q[2] = x1 + nx; q[3] = y1 + ny;
    q[4] = x1 - nx; q[5] = y1 - ny; q[6] = x0 - nx; q[7] = y0 - ny;
    hud_quad4(q, c, c, c, c);
}

static unsigned hud_alpha(unsigned c, float k)
{
    unsigned a = (unsigned)((float)(c & 0xFF) * k + 0.5f);
    return (c & 0xFFFFFF00u) | (a > 255 ? 255 : a);
}

/* a rectangle's outline of points round its corners (rounding r), clockwise from the top left */
static int hud_round_rect(float x0, float y0, float x1, float y1, float r, float *out)
{
    static const int start[4] = {12, 18, 0, 6}; /* each corner's quarter of sCircle */
    float cx[4], cy[4];
    int n = 0, k, j;
    float m = (x1 - x0 < y1 - y0 ? x1 - x0 : y1 - y0) * 0.5f;
    if (r > m) {
        r = m;
    }
    if (r <= 0.5f) {
        out[0] = x0; out[1] = y0; out[2] = x1; out[3] = y0; out[4] = x1; out[5] = y1; out[6] = x0; out[7] = y1;
        return 4;
    }
    cx[0] = x0 + r; cy[0] = y0 + r;
    cx[1] = x1 - r; cy[1] = y0 + r;
    cx[2] = x1 - r; cy[2] = y1 - r;
    cx[3] = x0 + r; cy[3] = y1 - r;
    for (k = 0; k < 4; k++) {
        for (j = 0; j <= 6; j += 2) {
            int a = (start[k] + j) % HUD_SEGS;
            out[n * 2] = cx[k] + sCircle[a * 2] * r;
            out[n * 2 + 1] = cy[k] + sCircle[a * 2 + 1] * r;
            n++;
        }
    }
    return n;
}

static void hud_fan(const float *p, int n, unsigned c) /* a convex polygon */
{
    int i;
    for (i = 1; i + 1 < n; i++) {
        hud_tri(p[0], p[1], c, p[i * 2], p[i * 2 + 1], c, p[i * 2 + 2], p[i * 2 + 3], c);
    }
}

static void hud_outline(const float *p, int n, int closed, float w, unsigned c)
{
    int i;
    for (i = 0; i + 1 < n; i++) {
        hud_line(p[i * 2], p[i * 2 + 1], p[i * 2 + 2], p[i * 2 + 3], w, c);
    }
    if (closed && n > 2) {
        hud_line(p[(n - 1) * 2], p[(n - 1) * 2 + 1], p[0], p[1], w, c);
    }
}

static void hud_circle(float x, float y, float r, int filled, float w, unsigned c)
{
    float p[HUD_SEGS * 2];
    int i;
    for (i = 0; i < HUD_SEGS; i++) {
        p[i * 2] = x + sCircle[i * 2] * r;
        p[i * 2 + 1] = y + sCircle[i * 2 + 1] * r;
    }
    if (filled) {
        hud_fan(p, HUD_SEGS, c);
    } else {
        hud_outline(p, HUD_SEGS, 1, w, c);
    }
}

/* mods_ui.cpp glow(): solid `inner` in the middle, `mid` half way out, nothing at the edge */
static void hud_glow(float x, float y, float r, unsigned inner, unsigned mid)
{
    int i;
    unsigned edge = mid & 0xFFFFFF00u;
    for (i = 0; i < HUD_SEGS; i++) {
        int i1 = (i + 1) % HUD_SEGS;
        float c0 = sCircle[i * 2], s0 = sCircle[i * 2 + 1], c1 = sCircle[i1 * 2], s1 = sCircle[i1 * 2 + 1], h = r * 0.5f, q[8];
        hud_tri(x, y, inner, x + c0 * h, y + s0 * h, mid, x + c1 * h, y + s1 * h, mid);
        q[0] = x + c0 * h; q[1] = y + s0 * h; q[2] = x + c0 * r; q[3] = y + s0 * r;
        q[4] = x + c1 * r; q[5] = y + s1 * r; q[6] = x + c1 * h; q[7] = y + s1 * h;
        hud_quad4(q, mid, edge, edge, mid);
    }
}

static void hud_clip(int on, float x0, float y0, float x1, float y1)
{
    int sx = 0, sy = 0, sw = (int)(GS_W * SCALE), sh = (int)(GS_H * SCALE);
    hud_flush();
    if (on) {
        int a = (int)(x0 * SCALE), b = (int)(y0 * SCALE), c = (int)(x1 * SCALE + 0.999f), d = (int)(y1 * SCALE + 0.999f);
        sx = a > 0 ? a : 0;
        sy = b > 0 ? b : 0;
        sw = (c < sw ? c : sw) - sx;
        sh = (d < sh ? d : sh) - sy;
        if (sw < 0) sw = 0;
        if (sh < 0) sh = 0;
    }
    sHudDraw.scissor[0] = sx;
    sHudDraw.scissor[1] = sy;
    sHudDraw.scissor[2] = sw;
    sHudDraw.scissor[3] = sh;
}

/* The mods' HUD of the last blank, after the game's draws, into target `target` (the picture shown). */
static void hud_append(int target)
{
    static unsigned told;
    int i, texts = 0;
    unsigned skipped = 0;
    static int draw = -1; /* BT4_HUD_DRAW=0: the scripts run, nothing of theirs is drawn (to measure) */
    if (draw < 0) {
        draw = getenv("BT4_HUD_DRAW") == NULL || atoi(getenv("BT4_HUD_DRAW")) != 0;
    }
    if (!draw || target < 0 || !Mods_HudRead(&sHud) || sHud.w <= 0.0f || gsDrawCount >= MAX_DRAWS) {
        return;
    }
    sHx = HUD_PIC_W / sHud.w;
    sHy = HUD_PIC_H / (float)MODS_HUD_H;
    memset(&sHudDraw, 0, sizeof(sHudDraw));
    sHudDraw.target = target;
    sHudDraw.tex = white_tex();
    /* blend: (source - destination) * source alpha + destination (GS ALPHA 0x44); depth test "always", no depth
       write; triangles; colour channels only (the picture's alpha is the game's: later passes read it) */
    sHudDraw.pipeline = pipe_get(1u | 2u << 1 | 4u << 4 | 1u << 10 | 0u << 13 | 7u << 16 | 1u << 23);
    sHudVtx0 = gsVertCount;
    sHudOk = 1;
    hud_clip(0, 0, 0, 0, 0);
#define X(v) ((v) * sHx)
#define Y(v) ((v) * sHy)
    for (i = 0; i < sHud.count && sHudOk; i++) {
        const ModsCmd *c = &sHud.cmd[i];
        float x = X(c->f[0]), y = Y(c->f[1]), w = c->f[2] * sHx, h = c->f[3] * sHy, p[64];
        unsigned cc = c->color;
        switch (c->kind) {
        case MODS_CMD_FILL: {
            int n = hud_round_rect(x, y, x + w, y + h, c->f[4] * sHy, p);
            hud_fan(p, n, cc);
            break;
        }
        case MODS_CMD_RECT: {
            int n = hud_round_rect(x, y, x + w, y + h, c->f[5] * sHy, p);
            hud_outline(p, n, 1, c->f[4] > 0.0f ? c->f[4] * sHy : 1.0f, cc);
            break;
        }
        case MODS_CMD_LINE:
            hud_line(x, y, X(c->f[2]), Y(c->f[3]), c->f[4] > 0.0f ? c->f[4] * sHy : 1.0f, cc);
            break;
        case MODS_CMD_CIRCLE:
            hud_circle(x, y, c->f[2] * sHy, 0, c->f[3] > 0.0f ? c->f[3] * sHy : 1.0f, cc);
            break;
        case MODS_CMD_DISC:
            hud_circle(x, y, c->f[2] * sHy, 1, 0.0f, cc);
            break;
        case MODS_CMD_GRADIENT: /* top-left, top-right, bottom-right, bottom-left */
            p[0] = x; p[1] = y; p[2] = x + w; p[3] = y; p[4] = x + w; p[5] = y + h; p[6] = x; p[7] = y + h;
            hud_quad4(p, cc, c->color2, c->color3, c->color4);
            break;
        case MODS_CMD_POLY:
        case MODS_CMD_PATH: {
            static float pts[MODS_HUD_POINTS * 2];
            unsigned j;
            if (c->at + c->n > sHud.points || c->n < 2) {
                break;
            }
            for (j = 0; j < c->n; j++) {
                pts[j * 2] = X(sHud.pts[(c->at + j) * 2]);
                pts[j * 2 + 1] = Y(sHud.pts[(c->at + j) * 2 + 1]);
            }
            if (c->kind == MODS_CMD_POLY) {
                hud_fan(pts, (int)c->n, cc);
            } else {
                hud_outline(pts, (int)c->n, (c->flags & MODS_F_CLOSED) != 0, c->f[0] > 0.0f ? c->f[0] * sHy : 1.0f, cc);
            }
            break;
        }
        case MODS_CMD_BAND: { /* a strip between the top edge (n points) and the bottom one, colours per point */
            unsigned j;
            if (c->at + c->n * 2 > sHud.points || c->i0 < 0 || (unsigned)c->i0 + c->n * 2 > sHud.colours || c->n < 2) {
                break;
            }
            for (j = 0; j + 1 < c->n; j++) {
                const float *t0 = &sHud.pts[(c->at + j) * 2], *b0 = &sHud.pts[(c->at + c->n + j) * 2];
                float q[8];
                q[0] = X(t0[0]); q[1] = Y(t0[1]); q[2] = X(t0[2]); q[3] = Y(t0[3]);
                q[4] = X(b0[2]); q[5] = Y(b0[3]); q[6] = X(b0[0]); q[7] = Y(b0[1]);
                hud_quad4(q, sHud.cols[c->i0 + j], sHud.cols[c->i0 + j + 1], sHud.cols[c->i0 + c->n + j + 1],
                          sHud.cols[c->i0 + c->n + j]);
            }
            break;
        }
        case MODS_CMD_GLOW:
            hud_glow(x, y, c->f[2] * sHy, cc, c->color2);
            break;
        case MODS_CMD_CLIP:
            hud_clip(1, x, y, x + w, y + h);
            break;
        case MODS_CMD_UNCLIP:
            hud_clip(0, 0, 0, 0, 0);
            break;
        case MODS_CMD_TEXT:
            texts++;
            break;
        case MODS_CMD_IMAGE:
        case MODS_CMD_PORTRAIT:
            skipped |= 1u << c->kind;
            break;
        default: /* placement and anchors (the Tag Team panes): not in this renderer yet */
            break;
        }
    }
#undef X
#undef Y
    (void)hud_alpha;
    hud_clip(0, 0, 0, 0, 0);
    if (texts) {
        hud_mods_text();
    }
    if ((skipped & ~told) != 0) {
        told |= skipped;
        fprintf(stderr, "bt3: gx2: mods' HUD: images and portraits are not drawn yet (kinds %08X)\n", skipped);
    }
}

/* The frames-per-second counter (turned on and off in the options, options_menu.inc; BT4_FPS=1: on at the start): pictures shown in the last whole second, top left, as
   seven-segment digits made of quads (this renderer has no text yet). A dozen quads a frame. */
static void fps_rect(float x, float y, float w, float h, unsigned c)
{
    float p[8] = {x, y, x + w, y, x + w, y + h, x, y + h};
    hud_quad4(p, c, c, c, c);
}

static void fps_digit(float x, float y, int d, unsigned c)
{
    static const unsigned char kSeg[10] = {0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F};
    const float w = 9.0f, h = 8.0f, t = 2.0f; /* a digit 9 wide, 2 x 8 high, strokes 2 thick */
    unsigned m = kSeg[d % 10];
    if (m & 0x01) fps_rect(x, y, w, t, c);                       /* a top */
    if (m & 0x02) fps_rect(x + w - t, y, t, h + t / 2, c);       /* b upper right */
    if (m & 0x04) fps_rect(x + w - t, y + h, t, h, c);           /* c lower right */
    if (m & 0x08) fps_rect(x, y + 2 * h - t, w, t, c);           /* d bottom */
    if (m & 0x10) fps_rect(x, y + h, t, h, c);                   /* e lower left */
    if (m & 0x20) fps_rect(x, y, t, h + t / 2, c);               /* f upper left */
    if (m & 0x40) fps_rect(x, y + h - t / 2, w, t, c);           /* g middle */
}

static void fps_overlay(int target)
{
    extern int iort_fps_on(void);
    int fps, n = 0, k, dig[3];
    unsigned col;
    if (!iort_fps_on() || target < 0 || gsDrawCount + 2 >= MAX_DRAWS || gsVertCount + 200 >= MAX_VERTS) {
        return;
    }
    fps = gx2rt_fps();
    fps = fps > 999 ? 999 : fps;
    do {
        dig[n++] = fps % 10;
        fps /= 10;
    } while (fps > 0 && n < 3);
    memset(&sHudDraw, 0, sizeof(sHudDraw));
    sHudDraw.target = target;
    sHudDraw.tex = white_tex();
    sHudDraw.pipeline = pipe_get(1u | 2u << 1 | 4u << 4 | 1u << 10 | 0u << 13 | 7u << 16 | 1u << 23); /* as hud_append */
    sHudVtx0 = gsVertCount;
    sHudOk = 1;
    hud_clip(0, 0, 0, 0, 0);
    fps = gx2rt_fps();
    col = fps >= 55 ? 0x50FF50FFu : fps >= 28 ? 0xFFE040FFu : 0xFF5040FFu; /* green 60, yellow 30, red below */
    fps_rect(6.0f, 6.0f, 8.0f + 12.0f * (float)n, 24.0f, 0x000000A0u);
    for (k = 0; k < n; k++) {
        fps_digit(10.0f + 12.0f * (float)(n - 1 - k), 10.0f, dig[k], col);
    }
    hud_flush();
}
