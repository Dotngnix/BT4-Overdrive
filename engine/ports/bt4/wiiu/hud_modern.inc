/* WiiU-PORT-LAB: the "Modern" fight HUD drawn natively by the Wii U's renderer. GPL-3.0. Included by gs_gx2.c after
 * hud_gx2.inc (its triangles, lines, glows).
 *
 * The PC port (DBZ-BT4-Tag-Team-Decomp) has this HUD as a Lua script mod (mods/modern_hud/mod.lua, its "HUD Style:
 * Modern"): on the Wii U the script alone takes a fight from 30 to 6 pictures a second. This is the same layout,
 * colours and animation written in C, read from the fight panels' state (fight_panels.c PortPanels_Read) and drawn
 * as untextured triangles after the game's picture: curved health bars with one pip per reserve bar, the damage just
 * taken in red, ki cells with the max power gauge over them, the blast stock blade and count, the timer plate and
 * the combo plate with its event messages. Numbers and words are drawn with a small stroke font of its own (below),
 * leaning and outlined; no texture and no allocation per frame.
 *
 * This is one of the HUD's styles (the options' "Fight HUD", options_menu.inc; io_rt.c keeps the choice): the others are
 * in hud_styles.inc and share its numbers, animation, text and combo counter.
 *
 * While one is on, the game's own gauges, timer, combo counter and team reserves are hidden (gPortHudHide, patch
 * 0017).
 */
#include "fight_panels.h"

extern int Port_HudSwap(void);
extern int Port_GameProfileEnglish(void);
extern int iort_hud_style(void); /* io_rt.c: HUD_* below */
extern int gPortHudHide;
extern uint64_t SDL_GetTicks(void);
extern int Battle_GetMode(void); /* src/battle/battle_load.c: BattleRule.mode, 7 = the attract demo */ /* (sdl_headless.c: Uint64) */

/* The styles, by the number kept in the settings ("hud_style"; 0 and 1 are the old "modern_hud"'s values). */
enum { HUD_ORIGINAL, HUD_MODERN, HUD_LONG, HUD_COMPACT, HUD_ARENA, HUD_SCOUTER, HUD_STYLES };

/* ------------------------------------------------------------------------------------------------ maths (no libc) */
static float m_sin(float a) /* any angle, about 1e-4 accurate */
{
    float x, x2;
    int k;
    k = (int)(a * 0.15915494f + (a >= 0.0f ? 0.5f : -0.5f));
    x = a - (float)k * 6.2831853f; /* -pi..pi */
    if (x > 1.5707963f) {
        x = 3.1415927f - x;
    } else if (x < -1.5707963f) {
        x = -3.1415927f - x;
    }
    x2 = x * x;
    return x * (1.0f - x2 * (0.16666667f - x2 * (0.0083333310f - x2 * 0.00019840874f)));
}
static float m_cos(float a) { return m_sin(a + 1.5707963f); }
static float m_clamp01(float v) { return v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v; }
static float m_min(float a, float b) { return a < b ? a : b; }
static float m_max(float a, float b) { return a > b ? a : b; }

/* ------------------------------------------------------------------------------------------------ units and colour
 * Layout units: the picture's height is 940 (the PC mod's), the width 940 * its shape. */
static float sMx, sMy, sMW; /* units -> GS pixels; the width in units */
static float sAlphaAll = 1.0f;
static int sRight; /* drawing the right side: x mirrored */
static float sDx, sDy; /* a shake */

static float VX(float x) { return ((sRight ? sMW - x : x) + sDx) * sMx; }
static float VY(float y) { return (y + sDy) * sMy; }

static unsigned rgba(float r, float g, float b, float a)
{
    int A = (int)(255.0f * a * sAlphaAll + 0.5f), R = (int)r, G = (int)g, B = (int)b;
    A = A < 0 ? 0 : A > 255 ? 255 : A;
    R = R < 0 ? 0 : R > 255 ? 255 : R;
    G = G < 0 ? 0 : G > 255 ? 255 : G;
    B = B < 0 ? 0 : B > 255 ? 255 : B;
    return (unsigned)R << 24 | (unsigned)G << 16 | (unsigned)B << 8 | (unsigned)A;
}
static unsigned colk(const unsigned char *c, float k, float a)
{
    return rgba(m_min(255.0f, c[0] * k), m_min(255.0f, c[1] * k), m_min(255.0f, c[2] * k), a);
}
static unsigned cmix(unsigned a, unsigned b, float t)
{
    unsigned r = 0;
    int s;
    for (s = 0; s <= 24; s += 8) {
        float x = (float)((a >> s) & 255), y = (float)((b >> s) & 255);
        r |= ((unsigned)(int)(x + (y - x) * t + 0.5f) & 255u) << s;
    }
    return r;
}

/* a segment with a colour at each end (a band w GS pixels wide) */
static void m_line2(float x0, float y0, unsigned c0, float x1, float y1, unsigned c1, float w)
{
    float dx = x1 - x0, dy = y1 - y0, l = hud_sqrt(dx * dx + dy * dy), nx, ny, q[8];
    if (l < 1e-4f) {
        return;
    }
    nx = -dy / l * w * 0.5f;
    ny = dx / l * w * 0.5f;
    q[0] = x0 + nx; q[1] = y0 + ny; q[2] = x1 + nx; q[3] = y1 + ny;
    q[4] = x1 - nx; q[5] = y1 - ny; q[6] = x0 - nx; q[7] = y0 - ny;
    hud_quad4(q, c0, c1, c1, c0);
}

/* ------------------------------------------------------------------------------------------------ the curved strips */
#define M_STRIP 40
static float sTop[(M_STRIP + 1) * 2], sBot[(M_STRIP + 1) * 2];
static int sStripN;

static float m_curve(float x) { return 20.0f + 0.000105f * (x - 150.0f) * (x - 150.0f); }

/* mod.lua strip(): from x0 to x1 along the curve, its top `off` under it, th0 .. th1 thick, the top running cutL / cutR
   further than the bottom; colours top c0 / bottom c1, or c0 -> c1 along x (gx0 .. gx1) when `across` */
static void m_strip(float x0, float x1, float off, float th0, float th1, float cutL, float cutR, unsigned c0, unsigned c1,
                    int across, float gx0, float gx1)
{
    int n = (int)((x1 - x0) / 25.0f + 0.999f), i; /* (a segment every 25 units: the curve is gentle) */
    unsigned pt = c0, pb = c1;
    n = n < 1 ? 1 : n > M_STRIP ? M_STRIP : n;
    for (i = 0; i <= n; i++) {
        float t = (float)i / (float)n, xb = x0 + (x1 - x0) * t, xt = x0 + cutL + (x1 + cutR - x0 - cutL) * t;
        float th = th0 + (th1 - th0) * t;
        unsigned ct = c0, cb = c1;
        sTop[i * 2] = VX(xt);
        sTop[i * 2 + 1] = VY(m_curve(xt) + off);
        sBot[i * 2] = VX(xb);
        sBot[i * 2 + 1] = VY(m_curve(xb) + off + th);
        if (across) {
            float g = gx1 > gx0 ? m_clamp01((xb - gx0) / (gx1 - gx0)) : 0.0f;
            ct = cb = cmix(c0, c1, g);
        }
        if (i > 0) {
            float q[8];
            q[0] = sTop[i * 2 - 2]; q[1] = sTop[i * 2 - 1]; q[2] = sTop[i * 2]; q[3] = sTop[i * 2 + 1];
            q[4] = sBot[i * 2]; q[5] = sBot[i * 2 + 1]; q[6] = sBot[i * 2 - 2]; q[7] = sBot[i * 2 - 1];
            hud_quad4(q, pt, ct, cb, pb);
        }
        pt = ct;
        pb = cb;
    }
    sStripN = n + 1;
}

static void m_outline(unsigned c, float w) /* round the last strip */
{
    int i, n = sStripN;
    float lw = w * sMy;
    for (i = 0; i + 1 < n; i++) {
        hud_line(sTop[i * 2], sTop[i * 2 + 1], sTop[i * 2 + 2], sTop[i * 2 + 3], lw, c);
        hud_line(sBot[i * 2], sBot[i * 2 + 1], sBot[i * 2 + 2], sBot[i * 2 + 3], lw, c);
    }
    hud_line(sTop[0], sTop[1], sBot[0], sBot[1], lw, c);
    hud_line(sTop[(n - 1) * 2], sTop[(n - 1) * 2 + 1], sBot[(n - 1) * 2], sBot[(n - 1) * 2 + 1], lw, c);
}

/* a four-cornered plate in units (already mirrored by the caller's VX), clockwise from top left */
static void m_plate(float ax, float ay, float bx, float by, float cx, float cy, float dx, float dy, unsigned ca, unsigned cb,
                    unsigned cc, unsigned cd)
{
    float q[8];
    q[0] = ax; q[1] = ay; q[2] = bx; q[3] = by; q[4] = cx; q[5] = cy; q[6] = dx; q[7] = dy;
    hud_quad4(q, ca, cb, cc, cd);
}

/* ------------------------------------------------------------------------------------------------ the stroke font
 * Each glyph on a 4 x 6 grid (y down): strokes of points as digit pairs "xy", strokes separated by spaces. An own
 * design (simple segments, leaning when drawn), not taken from any font. */
static const char *const kGlyph[128] = {
    ['0'] = "103041453616050110", ['1'] = "112026 1636", ['2'] = "01103041420646",
    ['3'] = "01103041423313 334445361605", ['4'] = "36300444", ['5'] = "4000033344453606",
    ['6'] = "30100105163645443303", ['7'] = "004016", ['8'] = "103041423313020110 133344453616050413",
    ['9'] = "43130201103041453616",
    ['A'] = "062046 1434", ['B'] = "06003041423303 3344453606", ['C'] = "4130100105163645", ['D'] = "00304145360600",
    ['E'] = "40000646 0333", ['F'] = "400006 0333", ['G'] = "41301001051636454323", ['H'] = "0006 4046 0343",
    ['I'] = "2026 1030 1636", ['J'] = "4045361605", ['K'] = "0006 4004 1346", ['L'] = "000646",
    ['M'] = "0600234046", ['N'] = "06004640", ['O'] = "103041453616050110", ['P'] = "06003041423303",
    ['Q'] = "103041453616050110 2446", ['R'] = "06003041423303 2346", ['S'] = "413010010213334445361605",
    ['T'] = "0040 2026", ['U'] = "000516364540", ['V'] = "002640", ['W'] = "0016233640", ['X'] = "0046 4006",
    ['Y'] = "0023 4023 2326", ['Z'] = "00400646", ['!'] = "2024 2526", ['/'] = "4006", ['.'] = "2526",
    [','] = "2527", [':'] = "2122 2526", ['-'] = "1333", ['+'] = "1333 2224",
};

/* the width of a string in grid units (5 a glyph, 3 a space) */
static float m_text_w(const char *t)
{
    float w = 0.0f;
    for (; *t; t++) {
        w += *t == ' ' ? 3.0f : 5.0f;
    }
    return w > 0.0f ? w - 1.0f : 0.0f;
}

/* one pass of a string: x at its start, y its baseline, s = units per grid step; colour from ctop (cap) to cbot
   (baseline); width w (units); the tilde of an N written as '~' after it */
static void m_text_pass(const char *t, float x, float y, float s, unsigned ctop, unsigned cbot, float w)
{
    const float lean = 0.16f;
    float lw = w * sMy;
    for (; *t; t++) {
        const char *g;
        unsigned char ch = (unsigned char)*t;
        if (ch == ' ') {
            x += 3.0f * s;
            continue;
        }
        if (ch >= 'a' && ch <= 'z') {
            ch = (unsigned char)(ch - 32);
        }
        if (ch == '~') { /* the tilde over the glyph before it */
            float gx = x - 5.0f * s;
            float y0 = y - 7.0f * s;
            m_line2((gx + 1.0f * s + lean * 7.0f * s) * sMx, y0 * sMy, ctop, (gx + 3.0f * s + lean * 7.0f * s) * sMx,
                    y0 * sMy, ctop, lw);
            continue;
        }
        g = ch < 128 ? kGlyph[ch] : NULL;
        if (g != NULL) {
            float px = 0, py = 0;
            unsigned pc = 0;
            int have = 0;
            for (; *g; g++) {
                if (*g == ' ') {
                    have = 0;
                    continue;
                }
                if (g[1] == '\0') {
                    break;
                }
                {
                    float gx = (float)(g[0] - '0'), gy = (float)(g[1] - '0');
                    float k = gy / 6.0f;
                    float qx = x + gx * s + lean * (6.0f - gy) * s, qy = y - (6.0f - gy) * s;
                    unsigned qc = cmix(ctop, cbot, k);
                    if (have) {
                        m_line2(px * sMx, py * sMy, pc, qx * sMx, qy * sMy, qc, lw);
                    }
                    px = qx;
                    py = qy;
                    pc = qc;
                    have = 1;
                }
                g++;
            }
        }
        x += 5.0f * s;
    }
}

/* a string at (x, y baseline) in square units, `size` its cap height; align 0 left, 1 centre, 2 right; outlined */
static void m_text(const char *t, float x, float y, float size, int align, unsigned ctop, unsigned cbot, unsigned line)
{
    float s = size / 6.0f, w = m_text_w(t) * s, stroke = size * 0.13f;
    if (align == 1) {
        x -= w * 0.5f;
    } else if (align == 2) {
        x -= w;
    }
    if ((line & 0xFF) != 0) {
        m_text_pass(t, x, y, s, line, line, stroke + size * 0.12f);
    }
    m_text_pass(t, x, y, s, ctop, cbot, stroke);
}

static void m_itoa(int v, char *out)
{
    char b[12];
    int n = 0, neg = v < 0, i = 0;
    unsigned u = neg ? (unsigned)(-v) : (unsigned)v;
    do {
        b[n++] = (char)('0' + u % 10u);
        u /= 10u;
    } while (u != 0 && n < 11);
    if (neg) {
        out[i++] = '-';
    }
    while (n > 0) {
        out[i++] = b[--n];
    }
    out[i] = '\0';
}


/* ------------------------------------------------------------------------------------------------ the portraits
 * The fighter's large character-select portrait (FpMember.path: a file of the game's data, BPE-packed, a 256 x 512
 * 8-bit picture and its palette as the PS2 stores them in GS memory), decoded here as the PC port's
 * fight_panels_ui.cpp does (bpe_decode, portrait_rgba), uploaded once per fighter as a texture and drawn placed by
 * its face, cut by a soft round mask (mods_ui.cpp portrait_face). The point of each portrait's face, by character
 * id, is the PC port's table (set by hand there from the portraits). */
#define M_ART_W 256
#define M_ART_H 512
static const short kMFace[][2] = {
    {115,170}, {130,142}, {138,162}, {123,152}, {139,155}, {126,156}, {135,142}, {124,160}, {134,154}, {145,145},
    {121,145}, {127,158}, {125,170}, {130,165}, {123,148}, {125,150}, {138,141}, {125,136}, {145,160}, {134,150},
    {131,162}, {110,165}, {128,160}, {128,160}, {128,160}, {127,93}, {115,155}, {125,106}, {100,150}, {122,136},
    {115,160}, {124,138}, {126,101}, {115,160}, {121,139}, {106,139}, {120,170}, {129,130}, {113,136}, {122,138},
    {133,128}, {116,136}, {114,143}, {119,113}, {127,146}, {128,147}, {127,158}, {130,147}, {126,145}, {110,165},
    {132,147}, {124,144}, {131,150}, {95,155}, {124,152}, {125,151}, {130,152}, {115,140}, {130,165}, {130,155},
    {100,160}, {100,140}, {90,160}, {105,150}, {133,138}, {135,115}, {128,102}, {138,121}, {115,140}, {100,150},
    {135,118}, {122,130}, {115,165}, {125,176}, {140,175}, {113,151}, {125,180}, {119,122}, {125,185}, {128,160},
    {129,104}, {135,160}, {115,170}, {120,175}, {130,170}, {130,165}, {100,165}, {115,160}, {120,160}, {120,165},
    {130,165}, {110,160}, {90,170}, {110,165}, {115,160}, {130,155}, {75,165}, {110,165}, {140,160}, {120,170},
    {122,132}, {129,147}, {130,89}, {150,160}, {110,155}, {120,165}, {115,160}, {110,160}, {115,175}, {100,170},
    {110,160}, {125,160}, {120,170}, {110,160}, {120,190}, {115,165}, {120,195}, {115,190}, {115,165}, {110,160},
    {90,170}, {100,154}, {128,190}, {140,165}, {155,170}, {90,145}, {120,165}, {110,160}, {130,165}, {130,165},
    {110,170}, {144,157}, {125,175}, {128,139}, {140,165}, {115,180}, {125,175}, {110,170}, {130,175}, {130,165},
    {140,135}, {126,139}, {107,148}, {110,175}, {130,134}, {115,170}, {110,170}, {115,170}, {118,142}, {110,170},
    {115,165}, {130,175}, {130,160}, {110,170}, {110,160}, {130,165}, {120,160}, {110,170}, {133,118}, {128,140},
    {128,151},
};
static const uint8_t kMBlock32[4][8] = {{0, 1, 4, 5, 16, 17, 20, 21}, {2, 3, 6, 7, 18, 19, 22, 23}, {8, 9, 12, 13, 24, 25, 28, 29}, {10, 11, 14, 15, 26, 27, 30, 31}};
static const uint8_t kMCol32[8][8] = {{0, 1, 4, 5, 8, 9, 12, 13}, {2, 3, 6, 7, 10, 11, 14, 15}, {16, 17, 20, 21, 24, 25, 28, 29}, {18, 19, 22, 23, 26, 27, 30, 31},
                                     {32, 33, 36, 37, 40, 41, 44, 45}, {34, 35, 38, 39, 42, 43, 46, 47}, {48, 49, 52, 53, 56, 57, 60, 61}, {50, 51, 54, 55, 58, 59, 62, 63}};
static const uint8_t kMCol8First[4][16] = {{0, 4, 16, 20, 32, 36, 48, 52, 2, 6, 18, 22, 34, 38, 50, 54}, {8, 12, 24, 28, 40, 44, 56, 60, 10, 14, 26, 30, 42, 46, 58, 62},
                                          {33, 37, 49, 53, 1, 5, 17, 21, 35, 39, 51, 55, 3, 7, 19, 23}, {41, 45, 57, 61, 9, 13, 25, 29, 43, 47, 59, 63, 11, 15, 27, 31}};


static uint32_t m_addr32(uint32_t bw, uint32_t x, uint32_t y)
{
    return (((y & ~0x1Fu) * bw + ((x >> 1) & ~0x1Fu) + kMBlock32[(y >> 3) & 3][(x >> 3) & 7]) << 6) + kMCol32[y & 7][x & 7];
}
static uint32_t m_addr8(uint32_t bw, uint32_t x, uint32_t y)
{
    uint32_t col = (y & 15) >> 2, sx = (col & 1) ? ((x & 15) ^ 4) : (x & 15);
    return ((((y >> 1) & ~0x1Fu) * (bw >> 1) + ((x >> 2) & ~0x1Fu) + kMBlock32[(y >> 4) & 3][(x >> 4) & 7]) << 8) +
           kMCol8First[y & 3][sx] + col * 64;
}
static int m_csm1(int i) { return (i & 0x18) == 8 ? i + 8 : (i & 0x18) == 16 ? i - 8 : i; }

static uint8_t *m_bpe(const uint8_t *d, long len, uint32_t *size)
{
    uint32_t total, pack, n = 0;
    const uint8_t *p, *end;
    uint8_t *out;
    int ok = 1;
    uint64_t steps = 0, budget;
    if (len < 8) {
        return NULL;
    }
    memcpy(&total, d, 4);
    memcpy(&pack, d + 4, 4);
    if (total == 0 || total > (8u << 20) || (uint64_t)pack + 8 > (uint64_t)len || (out = malloc(total + 16)) == NULL) {
        return NULL;
    }
    p = d + 8;
    end = p + pack;
    budget = (uint64_t)total * 512 + (1u << 20);
#define TAKE(v) (p < end ? ((v) = *p++, 1) : 0)
    while (ok && p < end && n < total) {
        static uint8_t left[256], right[256], stack[512];
        int c = 0, count, sp = 0, i, size16, v, hi, lo;
        for (i = 0; i < 256; i++) {
            left[i] = (uint8_t)i;
            right[i] = 0;
        }
        ok = TAKE(count);
        while (ok) {
            if (count > 127) {
                c += count - 127;
                count = 0;
            }
            if (c >= 256) {
                break;
            }
            for (i = 0; ok && i <= count && c < 256; i++, c++) {
                ok = TAKE(v);
                left[c] = (uint8_t)v;
                if (ok && c != left[c]) {
                    ok = TAKE(v);
                    right[c] = (uint8_t)v;
                }
            }
            if (!ok || c >= 256) {
                break;
            }
            ok = TAKE(count);
        }
        if (!ok || !TAKE(hi) || !TAKE(lo)) {
            ok = 0;
            break;
        }
        size16 = hi * 256 + lo;
        for (;;) {
            int ch;
            if (++steps > budget) {
                ok = 0;
                break;
            }
            if (sp > 0) {
                ch = stack[--sp];
            } else {
                if (size16-- == 0) {
                    break;
                }
                if (!TAKE(ch)) {
                    ok = 0;
                    break;
                }
            }
            if (ch == left[ch]) {
                if (n < total) {
                    out[n++] = (uint8_t)ch;
                }
            } else if (sp < 510) {
                stack[sp++] = right[ch];
                stack[sp++] = left[ch];
            }
        }
    }
#undef TAKE
    if (!ok) {
        free(out);
        return NULL;
    }
    *size = total;
    return out;
}

/* the portrait file as RGBA, 256 x 512, the alpha in the GS's scale (0x80 opaque: drawn as a GS texture) */
static int m_portrait_rgba(const char *path, uint8_t *rgba)
{
    FILE *fp = fopen(path, "rb");
    long len;
    uint8_t *pk, *raw, *mem;
    uint32_t size = 0, f[2];
    int ok = 0;
    if (fp == NULL) {
        return 0;
    }
    fseek(fp, 0, SEEK_END);
    len = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    pk = len > 0 ? malloc((size_t)len) : NULL;
    if (pk == NULL || fread(pk, 1, (size_t)len, fp) != (size_t)len) {
        free(pk);
        fclose(fp);
        return 0;
    }
    fclose(fp);
    raw = m_bpe(pk, len, &size);
    free(pk);
    if (raw == NULL) {
        return 0;
    }
    mem = calloc(1, 1 << 20);
    if (mem != NULL && size >= 0x60) {
        memcpy(f, raw + 0x20, sizeof(f));
        if ((uint64_t)f[0] * 4 + 0x60 + 131072 <= size && (uint64_t)f[1] * 4 + 0x60 + 1024 <= size) {
            const uint8_t *data = raw + f[0] * 4 + 0x60, *clut = raw + f[1] * 4 + 0x60;
            uint8_t pal[1024];
            uint32_t x, y;
            int i;
            for (i = 0; i < 256; i++) {
                memcpy(&pal[i * 4], clut + m_csm1(i) * 4, 4);
                pal[i * 4 + 3] = pal[i * 4 + 3] > 0x80 ? 0x80 : pal[i * 4 + 3];
            }
            for (y = 0; y < 256; y++) {
                for (x = 0; x < 128; x++) {
                    memcpy(&mem[(m_addr32(2, x, y) * 4) & 0xFFFFC], &data[(y * 128 + x) * 4], 4);
                }
            }
            for (y = 0; y < M_ART_H; y++) {
                for (x = 0; x < M_ART_W; x++) {
                    memcpy(rgba + (y * M_ART_W + x) * 4, &pal[mem[m_addr8(4, x, y) & 0xFFFFF] * 4], 4);
                }
            }
            ok = 1;
        }
    }
    free(mem);
    free(raw);
    return ok;
}

typedef struct MArt {
    char path[FP_PATH];
    GsTex tex;
    int ok;
    uint32_t used;
} MArt;
static MArt sMArt[4];

/* the texture of the portrait at path, decoded and uploaded the first time (0: none) */
static GsTex m_art_get(const char *path)
{
    MArt *slot = NULL;
    uint8_t *px;
    int i;
    if (path == NULL || path[0] == '\0') {
        return 0;
    }
    for (i = 0; i < 4; i++) {
        if (sMArt[i].path[0] != '\0' && strcmp(sMArt[i].path, path) == 0) {
            sMArt[i].used = gGsFrame;
            return sMArt[i].ok ? sMArt[i].tex : 0;
        }
    }
    for (i = 0; i < 4; i++) { /* a free place, else the one unused the longest (not one of this frame) */
        if (sMArt[i].path[0] == '\0') {
            slot = &sMArt[i];
            break;
        }
        if (sMArt[i].used != gGsFrame && (slot == NULL || sMArt[i].used < slot->used)) {
            slot = &sMArt[i];
        }
    }
    if (slot == NULL) {
        return 0;
    }
    if (slot->ok) {
        gx2rt_tex_free((uint32_t)slot->tex);
    }
    memset(slot, 0, sizeof(*slot));
    snprintf(slot->path, sizeof(slot->path), "%s", path);
    slot->used = gGsFrame;
    px = malloc((size_t)M_ART_W * M_ART_H * 4);
    if (px == NULL || !m_portrait_rgba(path, px)) {
        free(px);
        fprintf(stderr, "bt4: modern HUD: no portrait in %s\n", path);
        return 0;
    }
    {   /* shrunk once to about the size it is drawn at (a quarter at 1x, a half at 2x): drawn from the whole 256 x 512
           without mipmaps, the picture sparkled. Each texel the average of its block, weighted by its alpha (no dark
           fringe round the figure). */
        int f = SCALE >= 2.0f ? 2 : 4, w = M_ART_W / f, h = M_ART_H / f, x, y, u, v;
        for (y = 0; y < h; y++) {
            for (x = 0; x < w; x++) {
                unsigned r = 0, g = 0, b = 0, a = 0;
                uint8_t *o = px + (y * w + x) * 4;
                for (v = 0; v < f; v++) {
                    for (u = 0; u < f; u++) {
                        const uint8_t *q = px + ((y * f + v) * M_ART_W + x * f + u) * 4;
                        r += q[0] * q[3];
                        g += q[1] * q[3];
                        b += q[2] * q[3];
                        a += q[3];
                    }
                }
                o[0] = (uint8_t)(a ? r / a : 0); /* (o is at or before every texel it reads: done in place) */
                o[1] = (uint8_t)(a ? g / a : 0);
                o[2] = (uint8_t)(a ? b / a : 0);
                o[3] = (uint8_t)(a / (unsigned)(f * f));
            }
        }
        slot->tex = (GsTex)gx2rt_tex_create((uint32_t)w, (uint32_t)h);
        slot->ok = slot->tex != 0 && gx2rt_tex_upload((uint32_t)slot->tex, (uint32_t)w, (uint32_t)h, px);
    }
    free(px);
    return slot->ok ? slot->tex : 0;
}

/* (on core 0 a portrait not made yet is the render thread's to make: BT4_FE_CORE0, gs_gx2.c) */
static GsTex m_art(const char *path)
{
    int i, have = 0;
    for (i = 0; path != NULL && i < 4; i++) {
        have |= sMArt[i].path[0] != '\0' && strcmp(sMArt[i].path, path) == 0;
    }
    if (sFeOnCore0 && path != NULL && path[0] != '\0' && !have) {
        pthread_mutex_lock(&sFeLock);
        sFeArt = path;
        pthread_cond_broadcast(&sFeCond);
        while (sFeArt != NULL) {
            pthread_cond_wait(&sFeCond, &sFeLock);
        }
        pthread_mutex_unlock(&sFeLock);
    }
    return m_art_get(path);
}

/* from here on the draws are of a texture (until hud_flush and the draw kept from before) */
static void m_tex_begin(GsTex tex)
{
    hud_flush();
    sHudDraw.tex = tex;
    sHudDraw.sampler = 7; /* linear, clamped */
    sHudDraw.mode[0] = 1; /* a texture with the GS's alpha (0x80 opaque) */
    sHudDraw.mode[1] = 0; /* modulated by the vertex colour (0x80 grey = as it is) */
    sHudDraw.mode[2] = 1; /* its alpha used */
}

/* mods_ui.cpp portrait_face: the portrait pw units wide (1 x 2), its face point at (x, y), seen through the window
   wx0..wx1, wy0..wy1 (units), faded out from r0 to r1 round (mx, my) and at the window's edges */
static void m_portrait(GsTex tex, int chara, int flip, float x, float y, float pw, float wx0, float wy0, float wx1, float wy1,
                       float mx, float my, float r0, float r1)
{
    enum { G = 10 }; /* (16: 1,500 vertices a portrait; 10 looks the same) */
    static float vx[(G + 1) * (G + 1)], vy[(G + 1) * (G + 1)], vu[(G + 1) * (G + 1)], vv[(G + 1) * (G + 1)];
    static unsigned char va[(G + 1) * (G + 1)];
    float fx = 128.0f, fy = 150.0f, ph = pw * 2.0f, fu, fv, left, top;
    GsDraw keep;
    int i, j;
    if (chara >= 0 && chara < (int)(sizeof(kMFace) / sizeof(kMFace[0]))) {
        fx = kMFace[chara][0];
        fy = kMFace[chara][1];
    }
    fu = fx / M_ART_W;
    fv = fy / M_ART_H;
    left = x - (flip ? 1.0f - fu : fu) * pw;
    top = y - fv * ph;
    for (j = 0; j <= G; j++) {
        for (i = 0; i <= G; i++) {
            int k = j * (G + 1) + i;
            float px = wx0 + (wx1 - wx0) * i / G, py = wy0 + (wy1 - wy0) * j / G, a = 1.0f, edge, fe, uu, v2;
            if (r1 > r0) {
                float d = hud_sqrt((px - mx) * (px - mx) + (py - my) * (py - my)), t = m_clamp01((d - r0) / (r1 - r0));
                a = 1.0f - t * t * (3.0f - 2.0f * t);
            }
            edge = m_min(m_min(px - wx0, wx1 - px), m_min(py - wy0, wy1 - py));
            fe = m_clamp01(edge / 8.0f);
            a *= fe * fe * (3.0f - 2.0f * fe);
            uu = (px - left) / pw;
            v2 = (py - top) / ph;
            if (uu < 0.0f || uu > 1.0f || v2 < 0.0f || v2 > 1.0f) {
                a = 0.0f;
            }
            uu = m_clamp01(uu);
            vu[k] = flip ? 1.0f - uu : uu;
            vv[k] = m_clamp01(v2);
            vx[k] = px * sMx;
            vy[k] = py * sMy;
            va[k] = (unsigned char)(255.0f * a * sAlphaAll);
        }
    }
    keep = sHudDraw;
    m_tex_begin(tex);
    for (j = 0; j < G; j++) {
        for (i = 0; i < G; i++) {
            int a = j * (G + 1) + i, b = a + 1, c = a + G + 1, d = c + 1, q, idx[6];
            idx[0] = a; idx[1] = b; idx[2] = d; idx[3] = a; idx[4] = d; idx[5] = c;
            if (!va[a] && !va[b] && !va[c] && !va[d]) {
                continue;
            }
            for (q = 0; q < 6; q++) {
                int k = idx[q];
                hud_vtx(vx[k], vy[k], 0x80808000u | va[k]);
                gsVerts[gsVertCount - 1].s = vu[k];
                gsVerts[gsVertCount - 1].t = vv[k];
            }
        }
    }
    hud_flush();
    sHudDraw = keep;
}

/* ------------------------------------------------------------------------------------------------ colours (mod.lua) */
static const unsigned char kMBar[7][2][3] = {
    {{232, 52, 40}, {255, 128, 92}}, {{245, 132, 20}, {255, 196, 90}}, {{236, 202, 30}, {255, 240, 130}},
    {{40, 200, 70}, {170, 255, 130}}, {{30, 196, 180}, {150, 255, 236}}, {{40, 140, 245}, {150, 210, 255}},
    {{150, 90, 245}, {214, 180, 255}},
};
static const unsigned char kMMp[2][3] = {{130, 210, 255}, {40, 110, 255}};
static const unsigned char kMKi[2][3] = {{255, 222, 84}, {240, 168, 10}};
static const unsigned char kMMsg[5][3] = {{255, 120, 30}, {40, 160, 255}, {255, 170, 30}, {235, 70, 40}, {255, 140, 20}};
static const char *const kMMsgText[2][5] = {{"CONTRAATAQUE!", "MAX POWER!", "FIJADO", "PRIMER GOLPE!", "BOOST!"},
                                            {"COUNTER!", "MAX POWER!", "LOCKED ON", "FIRST HIT!", "BOOST!"}};

#define M_OUTLINE rgba(0, 0, 0, 0.9f)
#define M_LOST rgba(228, 28, 28, 0.95f)

/* ------------------------------------------------------------------------------------------------ a side's animation */
typedef struct MAnim {
    int key;
    float trail, lastHp, ki, kiTrail, lastKi, blast, mp, hitAt, kiAt;
    unsigned hitSeq, msgSeq;
    int haveSeq, comboOn, hits, msg;
    float comboAt, comboOutAt, popAt, msgAt;
    float dmgFrom, dmgTo, dmgAt, dmgFor;
} MAnim;
static MAnim sMAnim[2];

static const unsigned char *m_barcol(int n, int light)
{
    n = n < 1 ? 1 : n > 7 ? 7 : n;
    return kMBar[n - 1][light];
}

/* the blast stock's blade (mod.lua blade): an arc round the count, t of it */
static void m_blade(float t, int lit)
{
    const float cx = 60.0f, cy = 236.0f, r = 64.0f, a0 = -1.5707963f - 0.25f, a1 = 0.15f;
    int i, n = 24;
    for (i = 0; i <= n; i++) {
        float k = (float)i / (float)n * t, a = a0 + (a1 - a0) * k;
        float w = 1.2f + 8.0f * m_sin(3.1415927f * m_min(1.0f, k * 1.1f));
        sTop[i * 2] = VX(cx + m_cos(a) * r);
        sTop[i * 2 + 1] = VY(cy + m_sin(a) * r);
        sBot[i * 2] = VX(cx + m_cos(a) * (r - w));
        sBot[i * 2 + 1] = VY(cy + m_sin(a) * (r - w));
        if (i > 0) {
            float q[8];
            unsigned c0 = lit ? cmix(rgba(70, 170, 255, 1), rgba(215, 250, 255, 1), (float)(i - 1) / n * t) : rgba(6, 16, 40, 0.85f);
            unsigned c1 = lit ? cmix(rgba(70, 170, 255, 1), rgba(215, 250, 255, 1), (float)i / n * t) : c0;
            q[0] = sTop[i * 2 - 2]; q[1] = sTop[i * 2 - 1]; q[2] = sTop[i * 2]; q[3] = sTop[i * 2 + 1];
            q[4] = sBot[i * 2]; q[5] = sBot[i * 2 + 1]; q[6] = sBot[i * 2 - 2]; q[7] = sBot[i * 2 - 1];
            hud_quad4(q, c0, c1, c1, c0);
        }
    }
    sStripN = n + 1;
}

/* where a style has its combo counter: its corner, its size (1: the modern style's) and what is behind it */
enum { COMBO_PLATE, COMBO_BARE, COMBO_BRACKET };
typedef struct MComboLook {
    float x, y, k;
    int back;
    unsigned char edge[3];
} MComboLook;

/* a number with the thousands parted (a dot in Spanish, a comma in English) */
static void m_thousands(int v, char *out)
{
    char b[12];
    int n = 0;
    m_itoa(v, b);
    if (v >= 1000) {
        m_itoa(v / 1000, out);
        n = (int)strlen(out);
        m_itoa(v % 1000 + 1000, b);
        b[0] = Port_GameProfileEnglish() ? ',' : '.';
    }
    strcpy(out + n, b);
}

static void m_combo(const FpSide *f, MAnim *an, float now, const MComboLook *lk)
{
    float inK, msgT;
    int msgOn;
    const float x0 = lk->x, y0 = lk->y, z = lk->k;
    const int en = Port_GameProfileEnglish() != 0;
    float keep = sAlphaAll;
    char buf[16];

    if (!an->haveSeq || f->hitSeq != an->hitSeq) {
        if (an->haveSeq) {
            if (f->hudHits >= 2) {
                if (!an->comboOn) {
                    an->comboAt = now;
                }
                an->comboOn = 1;
                an->hits = f->hudHits;
                an->popAt = now;
            } else if (an->comboOn) {
                an->comboOn = 0;
                an->comboOutAt = now;
            }
        }
        an->hitSeq = f->hitSeq;
    }
    if (f->hudDamage >= 0 && (float)f->hudDamage != an->dmgTo) {
        float tt = an->dmgFor > 0.0f ? m_clamp01((now - an->dmgAt) / an->dmgFor) : 1.0f;
        float shown = an->dmgFrom + (an->dmgTo - an->dmgFrom) * tt, diff;
        an->dmgFrom = (an->comboOn && (float)f->hudDamage > an->dmgTo) ? shown : 0.0f;
        an->dmgTo = (float)f->hudDamage;
        an->dmgAt = now;
        diff = an->dmgTo - an->dmgFrom;
        an->dmgFor = diff > 6000.0f ? m_min(1.5f, diff / 9500.0f) : 0.6f;
    }
    if (!an->haveSeq || f->msgSeq != an->msgSeq) {
        if (an->haveSeq) {
            an->msg = f->msg >= 0 && f->msg < 5 ? f->msg : 0;
            an->msgAt = now;
        }
        an->msgSeq = f->msgSeq;
    }
    an->haveSeq = 1;
    inK = an->comboOn ? m_clamp01((now - an->comboAt) / 0.15f) : 1.0f - m_clamp01((now - an->comboOutAt) / 0.25f);
    msgT = now - an->msgAt;
    msgOn = an->msgAt > 0.0f && msgT < 1.4f;
    if (inK <= 0.0f && !msgOn) {
        return;
    }
    if (inK > 0.0f) {
        float slide = (1.0f - inK) * -40.0f, pop, x = x0 + slide;
        unsigned d0, d1, edge;
        int dir = sRight ? 2 : 0;
        sAlphaAll = keep * inK;
        d0 = rgba(5, 12, 32, 0.7f);
        d1 = rgba(5, 12, 32, 0.0f);
        edge = rgba(lk->edge[0], lk->edge[1], lk->edge[2], 0.95f);
        if (lk->back != COMBO_BARE) {
            m_plate(VX(x + 14 * z), VY(y0), VX(x + 236 * z), VY(y0), VX(x + 222 * z), VY(y0 + 86 * z), VX(x), VY(y0 + 86 * z), d0, d1,
                    d1, d0);
        }
        if (lk->back == COMBO_PLATE) {
            m_plate(VX(x + 14 * z), VY(y0), VX(x + 20 * z), VY(y0), VX(x + 6 * z), VY(y0 + 86 * z), VX(x), VY(y0 + 86 * z), edge,
                    edge, edge, edge);
        } else if (lk->back == COMBO_BRACKET) {
            hud_line(VX(x + 14 * z), VY(y0), VX(x), VY(y0), 2.0f * sMy, edge);
            hud_line(VX(x), VY(y0), VX(x), VY(y0 + 86 * z), 2.0f * sMy, edge);
            hud_line(VX(x), VY(y0 + 86 * z), VX(x + 14 * z), VY(y0 + 86 * z), 2.0f * sMy, edge);
        }
        pop = 1.0f + 0.22f * (1.0f - m_clamp01((now - an->popAt) / 0.18f));
        m_itoa(an->hits > 999 ? 999 : an->hits, buf);
        {
            float size = 46.0f * z * pop, tx = sRight ? sMW - (x + 26 * z) : x + 26 * z;
            float wnum = m_text_w(buf) * size / 6.0f;
            m_text(buf, tx, y0 + 54 * z, size, dir, rgba(255, 246, 200, 1), rgba(255, 178, 30, 1), rgba(40, 14, 4, 0.95f));
            m_text(en ? "HITS" : "GOLPES", sRight ? tx - wnum - 10.0f * z : tx + wnum + 10.0f * z, y0 + 52 * z, 20.0f * z, dir,
                   rgba(255, 255, 255, 1), rgba(255, 210, 122, 1), rgba(40, 14, 4, 0.95f));
        }
        if (an->dmgTo > 0.0f) {
            float tt = an->dmgFor > 0.0f ? m_clamp01((now - an->dmgAt) / an->dmgFor) : 1.0f;
            int dmg = (int)(an->dmgFrom + (an->dmgTo - an->dmgFrom) * tt + 0.5f);
            float tx = sRight ? sMW - (x + 30 * z) : x + 30 * z, wnum;
            m_thousands(dmg > 99999 ? 99999 : dmg, buf);
            wnum = m_text_w(buf) * 18.0f * z / 6.0f;
            m_text(buf, tx, y0 + 80 * z, 18.0f * z, dir, rgba(255, 255, 255, 1), rgba(169, 226, 255, 1), rgba(4, 10, 28, 0.95f));
            m_text(en ? "DAMAGE" : "DAN~O", sRight ? tx - wnum - 8.0f * z : tx + wnum + 8.0f * z, y0 + 79 * z, 16.0f * z, dir,
                   rgba(207, 232, 255, 1), rgba(143, 184, 232, 1), rgba(4, 10, 28, 0.95f));
        }
    }
    if (msgOn) { /* the event banner: in 0.1 s, held 1.2 s, out 0.1 s */
        float a = msgT < 0.1f ? msgT / 0.1f : msgT > 1.3f ? (1.4f - msgT) / 0.1f : 1.0f;
        float x = x0 + (1.0f - m_clamp01(msgT / 0.1f)) * -30.0f, by = y0 + 98 * z, bw = 250 * z;
        const unsigned char *c = kMMsg[an->msg];
        sAlphaAll = keep * m_clamp01(a);
        m_plate(VX(x + 10 * z), VY(by), VX(x + bw), VY(by), VX(x + bw - 10 * z), VY(by + 34 * z), VX(x), VY(by + 34 * z),
                colk(c, 1, 0.95f), colk(c, 1, 0), colk(c, 1, 0), colk(c, 1, 0.95f));
        m_text(kMMsgText[en][an->msg], sRight ? sMW - (x + 18 * z) : x + 18 * z, by + 26 * z, 19.0f * z, sRight ? 2 : 0,
               rgba(255, 255, 255, 1), rgba(255, 241, 200, 1), rgba(30, 8, 4, 0.9f));
    }
    sAlphaAll = keep;
}

/* What a side's gauges show now, worked out once for whichever style draws them. */
typedef struct MView {
    const FpSide *f;
    const FpMember *m;       /* the member fighting */
    float now, hitAt;        /* hitAt: the last loss of health */
    int hp, bars, left;      /* its health; its bars; those not empty (the one being spent included) */
    float barPart, trailPart; /* of the bar being spent: what is left, and with the damage just taken */
    int kiBars, mpOn;        /* ki cells; powered up (the cells show the time left of it) */
    float ki, kiTrail, mp;   /* in cells */
    float pulse, charge;     /* brightness: powered up; the max power filling */
    int stocks, stockMost;   /* blast stocks, and the most it can hold */
    float stockPart;         /* of the next one */
} MView;

static void m_view(const FpSide *f, MAnim *an, float now, float dt, MView *v)
{
    const FpMember *m = &f->m[f->active >= 0 && f->active < FP_MEMBERS ? f->active : 0];
    float hpMax = m->hpMax > 0 ? (float)m->hpMax : 10000.0f, hp = m_min(m_max((float)m->hp, 0.0f), hpMax), stock;
    int bars = ((int)hpMax + 9999) / 10000, left = hp > 0 ? ((int)hp + 9999) / 10000 : 0, key;

    bars = bars < 1 ? 1 : bars > 7 ? 7 : bars;
    key = f->active << 16 | (m->chara + 1);
    if (key != an->key) {
        an->key = key;
        an->trail = an->lastHp = hp;
        an->ki = an->kiTrail = an->lastKi = (float)f->ki;
        an->blast = (float)f->blast;
        an->mp = (float)f->maxPower / 30000.0f;
    }
    if (hp < an->lastHp) {
        an->hitAt = now;
    }
    an->lastHp = hp;
    if (hp < an->trail - 0.5f) {
        if (now - an->hitAt > 0.45f) {
            an->trail = m_max(an->trail - m_max(2500.0f, (an->trail - hp) * 3.0f) * dt, hp);
        }
    } else {
        an->trail = hp;
    }
    an->ki += ((float)f->ki - an->ki) * m_clamp01(dt * 14.0f);
    if ((float)f->ki < an->lastKi) {
        an->kiAt = now;
    }
    an->lastKi = (float)f->ki;
    if ((float)f->ki < an->kiTrail - 0.5f) {
        if (now - an->kiAt > 0.9f) {
            an->kiTrail = m_max(an->kiTrail - m_max(15000.0f, (an->kiTrail - (float)f->ki) * 3.0f) * dt, (float)f->ki);
        }
    } else {
        an->kiTrail = (float)f->ki;
    }
    an->blast += ((float)f->blast - an->blast) * m_clamp01(dt * 10.0f);
    an->mp += (m_clamp01((float)f->maxPower / 30000.0f) - an->mp) * m_clamp01(dt * 14.0f);

    v->f = f;
    v->m = m;
    v->now = now;
    v->hitAt = an->hitAt;
    v->hp = (int)hp;
    v->bars = bars;
    v->left = left;
    v->barPart = left > 0 ? m_clamp01((hp - (float)(left - 1) * 10000.0f) / 10000.0f) : 0.0f;
    v->trailPart = left > 0 ? m_clamp01((an->trail - (float)(left - 1) * 10000.0f) / 10000.0f) : 0.0f;
    v->kiBars = f->kiMax > 0 ? (f->kiMax + 19999) / 20000 : 5;
    v->kiBars = v->kiBars < 1 ? 1 : v->kiBars > 8 ? 8 : v->kiBars;
    v->ki = an->ki / 20000.0f;
    v->kiTrail = an->kiTrail / 20000.0f;
    v->mp = an->mp * (float)v->kiBars;
    v->mpOn = f->poweredUp != 0;
    v->pulse = v->mpOn ? 0.85f + 0.15f * m_sin(now * 8.0f) : 1.0f;
    v->charge = (!v->mpOn && an->mp > 0.004f) ? 0.8f + 0.2f * m_sin(now * 14.0f) : 1.0f;
    stock = an->blast / 100000.0f;
    v->stocks = (int)(stock + 0.001f);
    v->stockMost = f->blastMax / 100000;
    v->stockPart = (v->stocks >= v->stockMost && v->stockMost > 0) ? 1.0f : m_clamp01(stock - (float)v->stocks);
    v->stocks = v->stocks < 0 ? 0 : v->stocks > 99 ? 99 : v->stocks;
}

/* the shake of the health for a moment after a hit (until sDx = sDy = 0) */
static void m_shake(const MView *v)
{
    float shake = v->now - v->hitAt < 0.25f ? (1.0f - (v->now - v->hitAt) / 0.25f) * 3.0f : 0.0f;
    if (shake > 0.0f) {
        sDx = m_cos(v->now * 70.0f) * shake * 0.4f * (sRight ? -1.0f : 1.0f);
        sDy = m_sin(v->now * 90.0f) * shake * 0.6f;
    }
}

static void m_side(const MView *v)
{
    const FpMember *m = v->m;
    const float kBarX0 = 206, kBarX1 = 606, kPipX = 214, kPipStep = 22, kPipW = 17, kKiX = 196, kKiStep = 70, kKiW = 67;
    const float len = kBarX1 - kBarX0, barPart = v->barPart, trailPart = v->trailPart;
    const int bars = v->bars, left = v->left;
    int i;
    char buf[12];

    /* the corner's shade, so the parts read over a bright sky */
    hud_glow(VX(80), VY(40), 620.0f * sMy, rgba(5, 12, 32, 0.55f), rgba(5, 12, 32, 0.22f));

    /* the fighter (mod.lua: face placed at kFaceX 100, kFaceY 92, 236 wide, window 0..230 x 0..210) */
    {
        GsTex tex = m_art(m->present ? m->path : NULL);
        if (tex != 0) {
            float a0 = sRight ? sMW - 230.0f : 0.0f, a1 = sRight ? sMW : 230.0f;
            m_portrait(tex, m->chara, sRight, sRight ? sMW - 100.0f : 100.0f, 92.0f, 236.0f, a0, 0.0f, a1, 210.0f,
                       sRight ? sMW - 108.0f : 108.0f, 82.0f, 52.0f, 116.0f);
        }
    }

    /* blast stock: the count under the fighter, the blade round it lit as the next stock fills */
    m_blade(1.0f, 0);
    m_outline(M_OUTLINE, 1.0f);
    if (v->stockPart > 0.01f) {
        m_blade(v->stockPart, 1);
    }
    m_itoa(v->stocks, buf);
    m_text(buf, sRight ? sMW - 58 : 58, 258, 48.0f, 1, rgba(255, 255, 255, 1), rgba(169, 226, 255, 1), rgba(4, 10, 28, 0.95f));

    m_shake(v);
    /* the reserve bars: one pip per bar after the one being spent, each in its bar's colour */
    for (i = 0; i <= bars - 2; i++) {
        float x = kPipX + i * kPipStep;
        int n = i + 1;
        if (n < left) {
            m_strip(x, x + kPipW, 4, 8, 8, 4, 4, colk(m_barcol(n, 1), 1, 1), colk(m_barcol(n, 0), 1, 1), 0, 0, 0);
        } else {
            m_strip(x, x + kPipW, 4, 8, 8, 4, 4, rgba(8, 18, 40, 0.85f), rgba(8, 18, 40, 0.85f), 0, 0, 0);
        }
        m_outline(M_OUTLINE, 1.0f);
    }
    /* the health bar: the bar being spent over the next one's colour, the damage just taken in red */
#define THICK(x) (16.0f - 6.0f * ((x) - kBarX0) / len)
    m_strip(kBarX0 - 3, kBarX1 + 3, 15, 22, 16, 10, 14, rgba(4, 10, 26, 0.9f), rgba(4, 10, 26, 0.9f), 0, 0, 0);
    m_outline(M_OUTLINE, 1.2f);
    if (left > 1) {
        m_strip(kBarX0, kBarX1, 18, THICK(kBarX0), THICK(kBarX1), 8, 12, colk(m_barcol(left - 1, 0), 0.72f, 1),
                colk(m_barcol(left - 1, 1), 0.8f, 1), 1, kBarX0, kBarX1);
    }
    if (trailPart > barPart + 0.002f) {
        float xe = kBarX0 + len * trailPart;
        m_strip(kBarX0, xe, 18, THICK(kBarX0), THICK(xe), 8, 8, M_LOST, M_LOST, 0, 0, 0);
    }
    if (barPart > 0.002f && left > 0) {
        float xe = kBarX0 + len * barPart, s0 = 5, s1 = 4, c0 = 8 * s0 / THICK(kBarX0), c1 = 8 * s1 / THICK(xe);
        m_strip(kBarX0, xe, 18, THICK(kBarX0), THICK(xe), 8, 8, colk(m_barcol(left, 0), 1, 1), colk(m_barcol(left, 1), 1, 1), 1,
                kBarX0, kBarX1);
        m_strip(kBarX0 + 8 - c0, xe + 8 - c1, 18, s0, s1, c0, c1, rgba(255, 255, 255, 0.35f), rgba(255, 255, 255, 0.35f), 0, 0, 0);
    }
#undef THICK
    /* ki: one cell per bar, then the max power gauge over the full cells (its time when powered up) */
    for (i = 0; i < v->kiBars; i++) {
        float x = kKiX + i * kKiStep;
        float fill = v->mpOn ? m_clamp01(v->mp - i) : m_clamp01(v->ki - i);
        float g = v->mpOn ? 0.0f : m_clamp01(v->mp - i), lost;
        const unsigned char *k0 = v->mpOn ? kMMp[0] : kMKi[0], *k1 = v->mpOn ? kMMp[1] : kMKi[1];
        m_strip(x, x + kKiW, 44, 12, 12, 6, 6, rgba(6, 14, 34, 0.85f), rgba(6, 14, 34, 0.85f), 0, 0, 0);
        m_outline(M_OUTLINE, (fill >= 0.999f || g > 0.0f) ? 2.0f : 1.2f);
        lost = v->mpOn ? 0.0f : m_clamp01(v->kiTrail - i);
        if (lost > fill + 0.01f) {
            m_strip(x + 2.5f, x + 2.5f + (kKiW - 5) * lost, 46.5f, 7, 7, 5, 5, M_LOST, M_LOST, 0, 0, 0);
        }
        if (fill > 0.01f) {
            m_strip(x + 2.5f, x + 2.5f + (kKiW - 5) * fill, 46.5f, 7, 7, 5, 5, colk(k0, v->pulse, 1), colk(k1, v->pulse, 1), 0, 0, 0);
        }
        if (g > 0.01f) {
            m_strip(x + 2.5f, x + 2.5f + (kKiW - 5) * g, 46.5f, 7, 7, 5, 5, colk(kMMp[0], v->charge, 1), colk(kMMp[1], v->charge, 1), 0, 0, 0);
        }
    }
    sDx = sDy = 0.0f;
}

/* the timer's number, centred at cx, its baseline at y; red and beating in the last ten seconds */
static void m_timer_text(const FpState *st, float cx, float y, float size, float now)
{
    char buf[8];
    int t = st->timer > 999 ? 999 : st->timer < 0 ? 0 : st->timer;
    m_itoa(t, buf);
    if (st->timerClock && t < 10) {
        float p = 0.75f + 0.25f * m_sin(now * 9.0f);
        m_text(buf, cx, y, size, 1, rgba(255, 210, 200, p), rgba(255, 90, 60, p), rgba(4, 10, 28, 0.95f));
    } else {
        m_text(buf, cx, y, size, 1, rgba(255, 255, 255, 1), rgba(169, 226, 255, 1), rgba(4, 10, 28, 0.95f));
    }
}

static void m_timer(const FpState *st, float now)
{
    float cx = sMW * 0.5f, w = 132, h = 62, sl = 14, top = 6;
    unsigned sh = rgba(0, 0, 0, 0.35f), lc = rgba(140, 190, 255, 0.7f);
    float ax = (cx - w / 2) * sMx, bx = (cx + w / 2) * sMx, cxp = (cx + w / 2 - sl) * sMx, dxp = (cx - w / 2 + sl) * sMx;
    float t0 = top * sMy, t1 = (top + h) * sMy, d4 = 4 * sMy;
    m_plate(ax, t0 + d4, bx, t0 + d4, cxp, t1 + d4, dxp, t1 + d4, sh, sh, sh, sh);
    m_plate(ax, t0, bx, t0, cxp, t1, dxp, t1, rgba(30, 60, 118, 0.95f), rgba(30, 60, 118, 0.95f), rgba(7, 16, 38, 0.95f),
            rgba(7, 16, 38, 0.95f));
    hud_line(ax, t0, bx, t0, 1.4f * sMy, lc);
    hud_line(bx, t0, cxp, t1, 1.4f * sMy, lc);
    hud_line(cxp, t1, dxp, t1, 1.4f * sMy, lc);
    hud_line(dxp, t1, ax, t0, 1.4f * sMy, lc);
    hud_line((cx - w / 2 + sl + 6) * sMx, (top + h + 5) * sMy, (cx + w / 2 - sl - 6) * sMx, (top + h + 5) * sMy, 2.5f * sMy,
             rgba(150, 235, 255, 0.9f));
    m_timer_text(st, cx, 56, 40.0f, now);
}

#include "hud_styles.inc"

/* The HUD of the chosen style, of the last blank, into target `target` (the picture shown); sets which of the game's HUD pieces
   are hidden for the next frame. */
static void modern_append(int target)
{
    static FpState st;
    static float enterAt, leaveAt = -10.0f, lastNow;
    static int wasOn;
    float now = (float)SDL_GetTicks() / 1000.0f, dt = lastNow > 0.0f ? now - lastNow : 0.0f, fade;
    int on, place, swap, style;

    lastNow = now;
    if (target < 0 || !PortPanels_Read(&st)) {
        gPortHudHide = 0;
        return;
    }
    if (st.battle && Battle_GetMode() == 7) {
        /* the attract demo (BTL_MODE_DEMO: the title screen's CPU against CPU fight) is shown without a HUD, the
           game's or this one (asked for by the user), whichever HUD is chosen */
        gPortHudHide = 1 | 2 | 4 | 16;
        wasOn = 0;
        return;
    }
    style = iort_hud_style();
    if (style == HUD_ORIGINAL) {
        gPortHudHide = 0;
        wasOn = 0; /* (another one chosen in this fight starts afresh) */
        return;
    }
    on = st.battle && st.gauges;
    if (on && !wasOn) {
        enterAt = now;
        memset(sMAnim, 0, sizeof(sMAnim));
    }
    if (!on && wasOn) {
        leaveAt = now;
    }
    wasOn = on;
    gPortHudHide = st.battle ? (1 | 2 | 4 | 16) : 0; /* the game's gauges, timer, combo and reserves */
    if (on) {
        fade = m_clamp01((now - enterAt) / 0.25f);
        /* the game slides its gauges away for story mode's events in a fight (cutscenes): this HUD fades with
           them, and is not drawn while they are away */
        fade *= 1.0f - st.slide;
        if (fade <= 0.001f) {
            return;
        }
    } else if (now - leaveAt < 0.2f) {
        fade = 1.0f - (now - leaveAt) / 0.2f;
    } else {
        return;
    }
    if (gsDrawCount >= MAX_DRAWS) {
        return;
    }
    {
        float aspect = (float)Port_PageAspectMilli() / 1000.0f;
        sMy = HUD_PIC_H / 940.0f;
        sMW = 940.0f * aspect;
        sMx = HUD_PIC_W / sMW;
    }
    memset(&sHudDraw, 0, sizeof(sHudDraw));
    sHudDraw.target = target;
    sHudDraw.tex = white_tex();
    sHudDraw.pipeline = pipe_get(1u | 2u << 1 | 4u << 4 | 1u << 10 | 0u << 13 | 7u << 16 | 1u << 23);
    sHudVtx0 = gsVertCount;
    sHudOk = 1;
    hud_clip(0, 0, 0, 0, 0);
    sAlphaAll = fade;
    swap = Port_HudSwap() ? 1 : 0;
    for (place = 0; place < 2; place++) {
        int side = place ^ swap;
        if (st.side[side].found) {
            sRight = place == 1;
            m_style_side(style, &st.side[side], &sMAnim[side], now, dt > 0.1f ? 0.1f : dt);
        }
    }
    sRight = 0;
    if (st.timerSet && !(st.timerClock && st.timer < 0)) { /* (a fight without a time limit shows no clock) */
        m_style_timer(style, &st, now);
    }
    sAlphaAll = 1.0f;
    hud_flush();
}
