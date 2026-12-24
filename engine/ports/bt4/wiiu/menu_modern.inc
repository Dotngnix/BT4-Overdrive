/* WiiU-PORT-LAB: the modern main menu, drawn by the Wii U's renderer over the game's picture. GPL-3.0. Included by
 * gs_gx2.c after hud_modern.inc (its triangles, colours and maths).
 *
 * The game's main menu (src/menu/menu_a.c) still runs as it always did: it reads the pad, moves its cursor, plays
 * its guides' voices and animates its backdrop. With the modern menu on it hides its own option plates, arrows,
 * dragon-ball row and message window, and hands over what they showed (port/src/gs/menu_modern.c: the entries, the
 * one under the cursor, the dragon balls, the fade). This file draws that at the screen's resolution: a dark panel
 * on the left, the title, the list with an animated selection bar, the entry's description, the dragon balls and
 * the buttons' hints. Letters come from an atlas baked at build time from free fonts (wiiu/ui/menu_font.py,
 * fs:/vol/content/menu_font.bin).
 *
 * Setting "modern_menu" (settings.txt, default 1), env BT4_MODERN_MENU=0/1.
 */
#include "menu_modern.h"

extern int Port_GameProfileEnglish(void);

/* ------------------------------------------------------------------------------------------------ the font atlas */
#define MF_FACES 3
#define MF_FIRST 32
#define MF_CODES 256
enum { MF_TITLE = 0, MF_ITEM = 1, MF_BODY = 2 };

typedef struct MfGlyph {
    uint16_t x, y, w, h;
    int16_t xoff, yoff;
    uint16_t adv4; /* advance * 4 */
    uint8_t have;
} MfGlyph;
typedef struct MfFace {
    float size, ascent, line;
    MfGlyph g[MF_CODES];
} MfFace;
static MfFace sMf[MF_FACES];
static GsTex sMfTex;
static float sMfW, sMfH;
static int sMfState; /* 0 not tried, 1 ready, -1 none */

static unsigned mf_u16(const uint8_t *p) { return (unsigned)p[0] | (unsigned)p[1] << 8; }

static int mf_load(void)
{
    FILE *fp;
    long len;
    uint8_t *d = NULL, *rgba = NULL;
    unsigned faces, aw, ah, f, i;
    size_t at;
    if (sMfState) {
        return sMfState > 0;
    }
    sMfState = -1;
    fp = fopen("fs:/vol/content/menu_font.bin", "rb");
    if (fp == NULL) {
        fprintf(stderr, "bt4: modern menu: no menu_font.bin in the package\n");
        return 0;
    }
    fseek(fp, 0, SEEK_END);
    len = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    d = len > 12 ? malloc((size_t)len) : NULL;
    if (d == NULL || fread(d, 1, (size_t)len, fp) != (size_t)len || memcmp(d, "WPLF", 4) != 0) {
        fclose(fp);
        free(d);
        return 0;
    }
    fclose(fp);
    faces = mf_u16(d + 6);
    aw = mf_u16(d + 8);
    ah = mf_u16(d + 10);
    at = 12;
    for (f = 0; f < faces && f < MF_FACES; f++) {
        unsigned n;
        if (at + 8 > (size_t)len) goto bad;
        sMf[f].size = (float)mf_u16(d + at);
        sMf[f].ascent = (float)mf_u16(d + at + 2);
        sMf[f].line = (float)mf_u16(d + at + 4);
        n = mf_u16(d + at + 6);
        at += 8;
        for (i = 0; i < n; i++, at += 16) {
            unsigned c;
            MfGlyph *g;
            if (at + 16 > (size_t)len) goto bad;
            c = mf_u16(d + at);
            if (c >= MF_CODES) continue;
            g = &sMf[f].g[c];
            g->x = (uint16_t)mf_u16(d + at + 2);
            g->y = (uint16_t)mf_u16(d + at + 4);
            g->w = (uint16_t)mf_u16(d + at + 6);
            g->h = (uint16_t)mf_u16(d + at + 8);
            g->xoff = (int16_t)mf_u16(d + at + 10);
            g->yoff = (int16_t)mf_u16(d + at + 12);
            g->adv4 = (uint16_t)mf_u16(d + at + 14);
            g->have = 1;
        }
    }
    if (at + (size_t)aw * ah > (size_t)len) goto bad;
    rgba = malloc((size_t)aw * ah * 4);
    if (rgba == NULL) goto bad;
    for (i = 0; i < aw * ah; i++) { /* white, the coverage as the GS's alpha (0x80 opaque) */
        rgba[i * 4] = rgba[i * 4 + 1] = rgba[i * 4 + 2] = 0xFF;
        rgba[i * 4 + 3] = (uint8_t)((d[at + i] * 128u + 127u) / 255u);
    }
    sMfTex = (GsTex)gx2rt_tex_create(aw, ah);
    if (sMfTex == 0 || !gx2rt_tex_upload((uint32_t)sMfTex, aw, ah, rgba)) goto bad;
    free(rgba);
    free(d);
    sMfW = (float)aw;
    sMfH = (float)ah;
    sMfState = 1;
    fprintf(stderr, "bt4: modern menu: lettering %u x %u, %u faces\n", aw, ah, faces);
    return 1;
bad:
    fprintf(stderr, "bt4: modern menu: menu_font.bin unreadable\n");
    free(rgba);
    free(d);
    return 0;
}

/* ------------------------------------------------------------------------------------------------ layout units
 * 1080 units are the picture's height, its width 1080 * its shape (1920 at 16:9). */
static float sUx, sUy, sUW, sUA = 1.0f;
static float UX(float x) { return x * sUx; }
static float UY(float y) { return y * sUy; }

static unsigned u_rgba(int r, int g, int b, float a)
{
    int A = (int)(255.0f * a * sUA + 0.5f);
    A = A < 0 ? 0 : A > 255 ? 255 : A;
    return (unsigned)r << 24 | (unsigned)g << 16 | (unsigned)b << 8 | (unsigned)A;
}

/* a rectangle, each corner its colour (top left, top right, bottom right, bottom left) */
static void u_rect4(float x0, float y0, float x1, float y1, unsigned tl, unsigned tr, unsigned br, unsigned bl)
{
    float q[8];
    q[0] = UX(x0); q[1] = UY(y0); q[2] = UX(x1); q[3] = UY(y0);
    q[4] = UX(x1); q[5] = UY(y1); q[6] = UX(x0); q[7] = UY(y1);
    hud_quad4(q, tl, tr, br, bl);
}
static void u_rect(float x0, float y0, float x1, float y1, unsigned c) { u_rect4(x0, y0, x1, y1, c, c, c, c); }

/* a filled circle (or a ring of width w when w > 0) */
static void u_circle(float cx, float cy, float r, float w, unsigned cin, unsigned cout)
{
    int i;
    for (i = 0; i < HUD_SEGS; i++) {
        int j = (i + 1) % HUD_SEGS;
        float c0 = sCircle[i * 2], s0 = sCircle[i * 2 + 1], c1 = sCircle[j * 2], s1 = sCircle[j * 2 + 1];
        if (w <= 0.0f) {
            hud_tri(UX(cx), UY(cy), cin, UX(cx + c0 * r), UY(cy + s0 * r), cout, UX(cx + c1 * r), UY(cy + s1 * r), cout);
        } else {
            float ri = r - w, q[8];
            q[0] = UX(cx + c0 * ri); q[1] = UY(cy + s0 * ri); q[2] = UX(cx + c1 * ri); q[3] = UY(cy + s1 * ri);
            q[4] = UX(cx + c1 * r); q[5] = UY(cy + s1 * r); q[6] = UX(cx + c0 * r); q[7] = UY(cy + s0 * r);
            hud_quad4(q, cin, cin, cout, cout);
        }
    }
}

/* ------------------------------------------------------------------------------------------------ text
 * Text is queued while the shapes are drawn and drawn after them in one textured draw. */
typedef struct UText {
    const char *s;
    float x, y, px, track;
    int face;
    unsigned col;
    float shadow; /* a dark copy this many units down and right, under it (0: none) */
} UText;
#define UTEXT_MAX 160 /* (the team select's grid has a number on each cell) */
static UText sUText[UTEXT_MAX];
static int sUTextN;

/* the next character of UTF-8 text as Latin-1 (others as '?') */
static unsigned u_next(const char **ps)
{
    const unsigned char *s = (const unsigned char *)*ps;
    unsigned c = s[0];
    if (c < 0x80) {
        *ps += 1;
        return c;
    }
    if ((c & 0xE0) == 0xC0 && (s[1] & 0xC0) == 0x80) {
        *ps += 2;
        c = (c & 0x1F) << 6 | (s[1] & 0x3F);
        return c < MF_CODES ? c : '?';
    }
    *ps += 1;
    while ((**ps & 0xC0) == 0x80) {
        *ps += 1;
    }
    return '?';
}

/* how wide text is at px units (track: extra units between letters) */
static float u_text_w(const char *s, int face, float px, float track)
{
    const MfFace *f = &sMf[face];
    float w = 0.0f, k = px / f->size;
    while (*s) {
        unsigned c = u_next(&s);
        if (c < MF_CODES && f->g[c].have) {
            w += f->g[c].adv4 * 0.25f * k + track;
        }
    }
    return w;
}

/* text with its top at y (units); align 0 left, 1 centre, 2 right */
static void u_text(const char *s, float x, float y, int face, float px, float track, int align, unsigned col)
{
    UText *t;
    if (sUTextN >= UTEXT_MAX || sMfState <= 0) {
        return;
    }
    if (align) {
        float w = u_text_w(s, face, px, track);
        x -= align == 1 ? w * 0.5f : w;
    }
    t = &sUText[sUTextN++];
    t->s = s;
    t->x = x;
    t->y = y;
    t->px = px;
    t->track = track;
    t->face = face;
    t->col = col;
    t->shadow = 0.0f;
}
static void u_text_sh(const char *s, float x, float y, int face, float px, float track, int align, unsigned col, float sh)
{
    u_text(s, x, y, face, px, track, align, col);
    if (sUTextN > 0 && sUText[sUTextN - 1].s == s) {
        sUText[sUTextN - 1].shadow = sh;
    }
}

static void u_text_draw(void)
{
    int n;
    GsDraw keep;
    if (sUTextN == 0 || sMfState <= 0) {
        sUTextN = 0;
        return;
    }
    hud_flush();
    keep = sHudDraw;
    sHudDraw.tex = sMfTex;
    sHudDraw.sampler = 7; /* linear, clamped */
    sHudDraw.mode[0] = 1; /* a texture with the GS's alpha (0x80 opaque) */
    sHudDraw.mode[1] = 0; /* modulated by the vertex colour (0x80 = as it is) */
    sHudDraw.mode[2] = 1;
    for (n = 0; n < sUTextN * 2; n++) { /* the shadows first, then the letters */
        const UText *t = &sUText[n % sUTextN];
        const MfFace *f = &sMf[t->face];
        const char *s = t->s;
        float k = t->px / f->size, pen = t->x, oy = 0.0f;
        /* the vertex colour in the GS's scale: 0x80 is the texture's own white */
        unsigned c = ((t->col >> 25) & 0x7F) << 24 | ((t->col >> 17) & 0x7F) << 16 | ((t->col >> 9) & 0x7F) << 8 | (t->col & 0xFF);
        if (n < sUTextN) {
            if (t->shadow <= 0.0f) {
                continue;
            }
            pen += t->shadow;
            oy = t->shadow;
            c = (c & 0xFF) * 55u / 100u; /* black, a little over half as opaque */
        }
        while (*s) {
            unsigned ch = u_next(&s);
            const MfGlyph *g = ch < MF_CODES ? &f->g[ch] : NULL;
            if (g == NULL || !g->have) {
                continue;
            }
            if (g->w && g->h) {
                float x0 = UX(pen + g->xoff * k), y0 = UY(t->y + oy + g->yoff * k);
                float x1 = UX(pen + (g->xoff + g->w) * k), y1 = UY(t->y + oy + (g->yoff + g->h) * k);
                float s0 = g->x / sMfW, t0 = g->y / sMfH, s1 = (g->x + g->w) / sMfW, t1 = (g->y + g->h) / sMfH;
                if (gsVertCount + 6 > MAX_VERTS) {
                    break;
                }
                hud_vtx(x0, y0, c); gsVerts[gsVertCount - 1].s = s0; gsVerts[gsVertCount - 1].t = t0;
                hud_vtx(x1, y0, c); gsVerts[gsVertCount - 1].s = s1; gsVerts[gsVertCount - 1].t = t0;
                hud_vtx(x1, y1, c); gsVerts[gsVertCount - 1].s = s1; gsVerts[gsVertCount - 1].t = t1;
                hud_vtx(x0, y0, c); gsVerts[gsVertCount - 1].s = s0; gsVerts[gsVertCount - 1].t = t0;
                hud_vtx(x1, y1, c); gsVerts[gsVertCount - 1].s = s1; gsVerts[gsVertCount - 1].t = t1;
                hud_vtx(x0, y1, c); gsVerts[gsVertCount - 1].s = s0; gsVerts[gsVertCount - 1].t = t1;
            }
            pen += g->adv4 * 0.25f * k + t->track;
        }
    }
    hud_flush();
    sHudDraw = keep;
    sUTextN = 0;
}

/* ------------------------------------------------------------------------------------------------ the main menu */
#define MM_ENTRIES 12
static const char *const kMmName[2][MM_ENTRIES] = {
    {"Historia Dragón", "Nido del Tiempo", "Gira Mundial", "Duelo", "Tag Team", "Evolución Z", "Entrenamiento",
     "Fusión de Discos", "Referencia de Personajes", "Opciones", "Shenron", "Tenkaichi Budokai Online"},
    {"Dragon History", "Ultimate Battle", "World Tour", "Duel", "Tag Team", "Evolution Z", "Training",
     "Disc Fusion", "Character Reference", "Options", "Shenron", "Tenkaichi Budokai Online"},
};
static const char *const kMmDesc[2][MM_ENTRIES] = {
    {"Revive las batallas más épicas de la historia de Dragon Ball.",
     "Compite en diversas pruebas de batalla. ¡Llega a la cima del modo Ranking!",
     "Participa en el torneo mundial de artes marciales.",
     "Combate libremente: elige a los personajes y el escenario.",
     "Organiza dos equipos para combates simultáneos con jugadores y CPU.",
     "Personaliza los objetos Z y fortalece a tus personajes.",
     "Aprende los controles y practica tus técnicas.",
     "Fusiona datos de discos para conseguir contenido adicional.",
     "Consulta los datos y perfiles de los personajes.",
     "Ajusta el sonido, la pantalla y los controles.",
     "Reúne las siete esferas del dragón e invoca a Shenron.",
     "¡Compite en línea con jugadores de lugares lejanos!"},
    {"Relive the most epic battles in the history of Dragon Ball.",
     "Take on a range of battle trials. Reach the top of the Ranking mode!",
     "Enter the World Martial Arts Tournament.",
     "Fight freely: choose the characters and the stage.",
     "Form two teams for simultaneous fights with players and the CPU.",
     "Customise Z items and power up your characters.",
     "Learn the controls and practise your techniques.",
     "Fuse data from discs to unlock extra content.",
     "Look up the characters' data and profiles.",
     "Adjust sound, display and controls.",
     "Gather the seven Dragon Balls and summon Shenron.",
     "Fight online against players from far away!"},
};

#define MM_X 96.0f        /* the list's left edge */
#define MM_TOP 248.0f     /* the first row's top */
static float sMmRow = 58.0f;
#define MM_ROW sMmRow     /* a row's height (less with more than 11 entries: the list stays above the description) */
#define MM_BAR_W 720.0f   /* the selection bar's width */

static void mm_desc(const char *s, float x, float y, float maxw, float px, unsigned col)
{
    /* word-wrapped into at most three lines; each line a slice of a static copy */
    static char buf[3][160];
    const char *p = s;
    int line = 0;
    while (*p && line < 3) {
        const char *best = NULL, *q = p;
        char tmp[160];
        size_t n;
        while (*q) {
            const char *e = q;
            while (*e && *e != ' ') e++;
            n = (size_t)(e - p) < sizeof(tmp) - 1 ? (size_t)(e - p) : sizeof(tmp) - 1;
            memcpy(tmp, p, n);
            tmp[n] = '\0';
            if (best != NULL && u_text_w(tmp, MF_BODY, px, 0.0f) > maxw) break;
            best = e;
            q = *e ? e + 1 : e;
        }
        if (best == NULL) best = q;
        n = (size_t)(best - p) < sizeof(buf[0]) - 1 ? (size_t)(best - p) : sizeof(buf[0]) - 1;
        memcpy(buf[line], p, n);
        buf[line][n] = '\0';
        u_text_sh(buf[line], x, y + line * px * 1.3f, MF_BODY, px, 0.0f, 0, col, 2.0f);
        line++;
        p = *best ? best + 1 : best;
    }
}

/* a button's round face with its letter */
static float mm_hint(float x, float y, const char *letter, const char *label)
{
    u_circle(x + 22.0f, y + 22.0f, 22.0f, 0.0f, u_rgba(235, 238, 245, 0.95f), u_rgba(205, 210, 222, 0.95f));
    u_text(letter, x + 22.0f, y + 2.0f, MF_ITEM, 34.0f, 0.0f, 1, u_rgba(20, 24, 40, 1.0f));
    u_text(label, x + 54.0f, y + 4.0f, MF_BODY, 32.0f, 0.0f, 0, u_rgba(235, 240, 250, 0.92f));
    return 54.0f + u_text_w(label, MF_BODY, 32.0f, 0.0f) + 40.0f;
}

/* UTF-8 to upper case, for the Latin-1 letters the lettering has (a title given in mixed case) */
static void mm_upper(char *out, size_t cap, const char *s)
{
    size_t n = 0;
    while (*s && n + 2 < cap) {
        unsigned char c = (unsigned char)*s++;
        if (c >= 'a' && c <= 'z') {
            out[n++] = (char)(c - 32);
        } else if (c == 0xC3 && *s) {
            unsigned char d = (unsigned char)*s++;
            out[n++] = (char)c;
            out[n++] = (char)(d >= 0xA0 && d <= 0xBE && d != 0xB7 ? d - 0x20 : d);
        } else {
            out[n++] = (char)c;
        }
    }
    out[n] = '\0';
}

/* who made the port: in the main menu whatever the interface */
static void mm_credit(void)
{
    u_text_sh("Ported by @Dotngnix · GitHub", sUW - 96.0f, 48.0f, MF_ITEM, 34.0f, 1.0f, 2, u_rgba(255, 255, 255, 1.0f), 3.0f);
}

static void menu_append(int target)
{
    static PortMenuState st;
    static float barY = -1.0f, lastNow, shownAt, leftAt = -1.0f, pulse, levelAt;
    static int lastCur = -1, wasOn, lastScreen, lastLevel, staleFrames;
    static unsigned lastTick;
    float now = (float)SDL_GetTicks() / 1000.0f, dt = lastNow > 0.0f ? now - lastNow : 0.0f, alpha, k, slide;
    int lang, i, on, sub;

    lastNow = now;
    on = target >= 0 && PortMenuModern_Read(&st) && (st.screen == 3 || ((st.screen == 1 || st.screen == 2) && st.count > 0));
    if (on) {
        /* a screen the game stopped drawing (it left without saying so): gone after a few pictures */
        staleFrames = st.tick == lastTick ? staleFrames + 1 : 0;
        lastTick = st.tick;
        on = staleFrames < 4;
    }
    if (!on) {
        wasOn = 0;
        barY = -1.0f;
        return;
    }
    sub = st.screen == 2;
    if (wasOn && (st.screen != lastScreen || (sub && st.level != lastLevel))) {
        /* another list in the same place: its rows slide in, the bar goes straight to its row */
        levelAt = now;
        barY = -1.0f;
    }
    lastScreen = st.screen;
    lastLevel = st.level;
    if (!mf_load() || gsDrawCount >= MAX_DRAWS) {
        return;
    }
    if (!wasOn) {
        shownAt = now;
        levelAt = now - 1.0f;
        leftAt = -1.0f;
        lastCur = -1;
    }
    wasOn = 1;
    if (st.leaving && leftAt < 0.0f) {
        leftAt = now;
    } else if (!st.leaving && leftAt >= 0.0f) {
        /* the next menu came with no picture in between (a quick load): it comes in, not stays faded out as the last one */
        leftAt = -1.0f;
        shownAt = now;
    }
    dt = dt > 0.1f ? 0.1f : dt;
    lang = st.english ? 1 : 0;
    sMmRow = st.count > 11 ? 640.0f / (float)st.count : 58.0f;

    {
        float aspect = (float)Port_PageAspectMilli() / 1000.0f;
        sUW = 1080.0f * aspect;
        sUy = HUD_PIC_H / 1080.0f;
        sUx = HUD_PIC_W / sUW;
    }
    /* the game's black fade (drawn under this), and this one's own on the way in and out */
    alpha = 1.0f - (float)st.fade / 128.0f;
    alpha *= m_clamp01((now - shownAt) / 0.3f);
    if (leftAt >= 0.0f) {
        alpha *= 1.0f - m_clamp01((now - leftAt) / 0.25f);
    }
    if (alpha <= 0.002f) {
        return;
    }

    memset(&sHudDraw, 0, sizeof(sHudDraw));
    sHudDraw.target = target;
    sHudDraw.tex = white_tex();
    sHudDraw.pipeline = pipe_get(1u | 2u << 1 | 4u << 4 | 1u << 10 | 0u << 13 | 7u << 16 | 1u << 23);
    sHudVtx0 = gsVertCount;
    sHudOk = 1;
    hud_clip(0, 0, 0, 0, 0);
    sUA = alpha;
    sUTextN = 0;
    if (st.screen == 3) { /* the original main menu, with the port's credit over it */
        mm_credit();
        hud_flush();
        u_text_draw();
        sUA = 1.0f;
        return;
    }

    /* the panel: dark on the left, clear by the middle; a darker band along the bottom */
    /* a solid sidebar (it also covers the dragon-ball row painted into the game's backdrop), clearing to the right */
    u_rect4(0.0f, 0.0f, 600.0f, 1080.0f, u_rgba(12, 22, 48, 1.0f), u_rgba(12, 22, 48, 1.0f), u_rgba(5, 8, 20, 1.0f),
            u_rgba(5, 8, 20, 1.0f));
    u_rect4(600.0f, 0.0f, 1200.0f, 1080.0f, u_rgba(12, 22, 48, 1.0f), u_rgba(12, 22, 48, 0.0f), u_rgba(5, 8, 20, 0.0f),
            u_rgba(5, 8, 20, 1.0f));
    u_rect4(0.0f, 880.0f, sUW, 1080.0f, u_rgba(4, 6, 16, 0.0f), u_rgba(4, 6, 16, 0.0f), u_rgba(4, 6, 16, 0.78f),
            u_rgba(4, 6, 16, 0.78f));

    /* the title; over it, the game's name or (a mode's menu) where it is */
    slide = m_clamp01((now - levelAt) / 0.22f);
    slide = 1.0f - (1.0f - slide) * (1.0f - slide);
    if (sub) {
        static char crumb[64], title[48]; /* (queued text is drawn later: they must outlive this block) */
        mm_upper(crumb, sizeof(crumb), st.crumb);
        mm_upper(title, sizeof(title), st.title);
        strncat(crumb, "  \xc2\xbb", sizeof(crumb) - strlen(crumb) - 1);
        u_text(crumb, MM_X, 52.0f, MF_ITEM, 24.0f, 3.0f, 0, u_rgba(255, 200, 90, 0.95f));
        u_text_sh(title, MM_X + 30.0f * (1.0f - slide), 78.0f, MF_TITLE, 84.0f, 2.0f, 0,
                  u_rgba(255, 255, 255, slide), 4.0f);
    } else {
        u_text("DRAGON BALL Z  ·  BUDOKAI TENKAICHI 4", MM_X, 52.0f, MF_ITEM, 24.0f, 3.0f, 0, u_rgba(255, 200, 90, 0.95f));
        mm_credit();
        u_text_sh(lang ? "MAIN MENU" : "MENÚ PRINCIPAL", MM_X, 78.0f, MF_TITLE, 84.0f, 2.0f, 0, u_rgba(255, 255, 255, 1.0f), 4.0f);
    }
    u_rect(MM_X, 188.0f, MM_X + 120.0f, 194.0f, u_rgba(255, 140, 30, 1.0f));
    u_rect4(MM_X + 120.0f, 190.0f, MM_X + 820.0f, 192.0f, u_rgba(255, 255, 255, 0.35f), u_rgba(255, 255, 255, 0.0f),
            u_rgba(255, 255, 255, 0.0f), u_rgba(255, 255, 255, 0.35f));

    /* the selection bar, sliding to the entry under the cursor */
    {
        float target_y = MM_TOP + st.cur * MM_ROW;
        if (barY < 0.0f) {
            barY = target_y;
        }
        barY += (target_y - barY) * m_clamp01(dt * 16.0f);
        if (st.cur != lastCur) {
            pulse = now;
            lastCur = st.cur;
        }
        k = 1.0f - m_clamp01((now - pulse) / 0.35f); /* a flash as it arrives */
        if (leftAt >= 0.0f) {
            k = 0.5f + 0.5f * m_sin((now - leftAt) * 40.0f); /* chosen: it blinks */
        }
        {   /* a slanted bar: orange to clear, a light sheen on its top half, a gold edge on the left */
            float y0 = barY, y1 = barY + MM_ROW - 6.0f, sk = 18.0f, q[8];
            q[0] = UX(MM_X - 24.0f + sk); q[1] = UY(y0); q[2] = UX(MM_X + MM_BAR_W + sk); q[3] = UY(y0);
            q[4] = UX(MM_X + MM_BAR_W); q[5] = UY(y1); q[6] = UX(MM_X - 24.0f); q[7] = UY(y1);
            hud_quad4(q, u_rgba(255, 128, 24, 0.95f), u_rgba(255, 150, 40, 0.0f), u_rgba(255, 150, 40, 0.0f),
                      u_rgba(225, 84, 8, 0.95f));
            q[5] = q[7] = UY(y0 + (y1 - y0) * 0.5f);
            q[4] = UX(MM_X + MM_BAR_W * 0.7f + sk * 0.5f); q[6] = UX(MM_X - 24.0f + sk * 0.5f);
            q[2] = UX(MM_X + MM_BAR_W * 0.7f + sk);
            hud_quad4(q, u_rgba(255, 255, 255, 0.16f + 0.25f * k), u_rgba(255, 255, 255, 0.0f), u_rgba(255, 255, 255, 0.0f),
                      u_rgba(255, 255, 255, 0.04f + 0.1f * k));
            q[0] = UX(MM_X - 24.0f + sk); q[1] = UY(y0); q[2] = UX(MM_X - 16.0f + sk); q[3] = UY(y0);
            q[4] = UX(MM_X - 16.0f); q[5] = UY(y1); q[6] = UX(MM_X - 24.0f); q[7] = UY(y1);
            hud_quad4(q, u_rgba(255, 224, 130, 1.0f), u_rgba(255, 224, 130, 1.0f), u_rgba(255, 190, 70, 1.0f),
                      u_rgba(255, 190, 70, 1.0f));
        }
    }

    /* the entries (a mode's menu: its rows, with their values at the bar's end) */
    for (i = 0; i < st.count; i++) {
        int id = st.items[i];
        const char *name = sub ? st.rows[i].name : id >= 0 && id < MM_ENTRIES ? kMmName[lang][id] : "?";
        float y = MM_TOP + i * MM_ROW, d = (y - barY) / MM_ROW, near = 1.0f - m_clamp01(d < 0.0f ? -d : d);
        float px = 38.0f + 6.0f * near, shift = 14.0f * near - 40.0f * (1.0f - slide);
        float a = sub && (st.dim >> i & 1) ? 0.32f : i == st.cur ? 1.0f : 0.78f;
        float ty = y + (MM_ROW - 6.0f - px * 1.25f) * 0.5f;
        unsigned col = i == st.cur ? u_rgba(255, 255, 255, a * slide) : u_rgba(220, 228, 245, a * slide);
        u_text_sh(name, MM_X + shift, ty, MF_ITEM, px, 0.5f, 0, col, 2.5f);
        if (sub && st.rows[i].value[0]) {
            int editing = st.edit && i == st.cur;
            float vx = MM_X + MM_BAR_W - 40.0f + shift, vpx = 32.0f + 4.0f * near;
            unsigned vcol = editing ? u_rgba(255, 226, 140, slide) : u_rgba(235, 240, 250, (i == st.cur ? 0.95f : 0.6f) * slide);
            u_text_sh(st.rows[i].value, vx, ty + (px - vpx) * 0.6f, MF_BODY, vpx, 0.0f, 2, vcol, 2.0f);
            if (editing && st.edit == 2) {
                /* left and right change it: arrows on both sides */
                float w = u_text_w(st.rows[i].value, MF_BODY, vpx, 0.0f), cy = y + (MM_ROW - 6.0f) * 0.5f;
                float bob = 3.0f * m_sin(now * 6.0f), lx = vx - w - 16.0f - bob, rx = vx + 16.0f + bob;
                unsigned tc = u_rgba(255, 226, 140, 1.0f);
                hud_tri(UX(lx), UY(cy - 9.0f), tc, UX(lx), UY(cy + 9.0f), tc, UX(lx - 12.0f), UY(cy), tc);
                hud_tri(UX(rx), UY(cy - 9.0f), tc, UX(rx), UY(cy + 9.0f), tc, UX(rx + 12.0f), UY(cy), tc);
            } else if (editing) {
                /* up and down change it */
                float cx = vx + 22.0f, cy = y + (MM_ROW - 6.0f) * 0.5f, bob = 3.0f * m_sin(now * 6.0f);
                unsigned tc = u_rgba(255, 226, 140, 1.0f);
                hud_tri(UX(cx - 9.0f), UY(cy - 6.0f - bob), tc, UX(cx + 9.0f), UY(cy - 6.0f - bob), tc, UX(cx), UY(cy - 18.0f - bob), tc);
                hud_tri(UX(cx - 9.0f), UY(cy + 6.0f + bob), tc, UX(cx + 9.0f), UY(cy + 6.0f + bob), tc, UX(cx), UY(cy + 18.0f + bob), tc);
            }
        }
    }

    /* the description of the entry under the cursor (a mode's menu: the guide's line) */
    {
        int id = st.items[st.cur];
        u_rect(MM_X, 918.0f, MM_X + 60.0f, 922.0f, u_rgba(255, 214, 110, 0.9f));
        if (sub) {
            mm_desc(st.desc, MM_X, 940.0f, 1180.0f, 34.0f, u_rgba(225, 232, 246, 0.95f));
        } else if (id >= 0 && id < MM_ENTRIES) {
            mm_desc(kMmDesc[lang][id], MM_X, 940.0f, 1180.0f, 34.0f, u_rgba(225, 232, 246, 0.95f));
        }
    }

    /* the dragon balls found: a dark pill at the bottom right, under the flying fighters */
    if (!sub) {
        float x1 = sUW - 96.0f, x0 = x1 - 400.0f, y0 = 880.0f, y1 = 944.0f, q[64];
        u_text_sh(lang ? "DRAGON BALLS" : "ESFERAS DEL DRAGÓN", x1 - 16.0f, 846.0f, MF_ITEM, 24.0f, 3.0f, 2,
                  u_rgba(255, 210, 110, 1.0f), 2.0f);
        int n = hud_round_rect(UX(x0), UY(y0), UX(x1), UY(y1), UY(32.0f), q), j;
        for (j = 1; j + 1 < n; j++) {
            hud_tri(q[0], q[1], u_rgba(8, 12, 28, 0.82f), q[j * 2], q[j * 2 + 1], u_rgba(8, 12, 28, 0.82f),
                    q[j * 2 + 2], q[j * 2 + 3], u_rgba(8, 12, 28, 0.82f));
        }
        for (j = 0; j < n; j++) {
            int k2 = (j + 1) % n;
            hud_line(q[j * 2], q[j * 2 + 1], q[k2 * 2], q[k2 * 2 + 1], UY(2.0f), u_rgba(255, 214, 110, 0.55f));
        }
        for (i = 0; i < 7; i++) {
            float cx = x0 + 48.0f + i * 50.0f, cy = (y0 + y1) * 0.5f;
            if (st.unlock & (1 << i)) {
                u_circle(cx, cy, 18.0f, 0.0f, u_rgba(255, 204, 84, 1.0f), u_rgba(240, 118, 18, 1.0f));
                u_circle(cx - 6.0f, cy - 6.0f, 6.0f, 0.0f, u_rgba(255, 255, 240, 0.75f), u_rgba(255, 255, 240, 0.0f));
            } else {
                u_circle(cx, cy, 18.0f, 0.0f, u_rgba(255, 255, 255, 0.06f), u_rgba(255, 255, 255, 0.06f));
                u_circle(cx, cy, 18.0f, 2.5f, u_rgba(255, 255, 255, 0.38f), u_rgba(255, 255, 255, 0.38f));
            }
        }
    }

    /* the buttons, bottom right */
    {
        const char *ok = lang ? "Select" : "Aceptar", *back = lang ? "Back" : "Volver";
        float w = 54.0f + u_text_w(ok, MF_BODY, 32.0f, 0.0f) + 40.0f + 54.0f + u_text_w(back, MF_BODY, 32.0f, 0.0f);
        float x = sUW - 96.0f - w;
        /* the GamePad's B is the game's cross (confirm) and its X the triangle (back): io_rt.c, gs_input.c */
        x += mm_hint(x, 990.0f, "B", ok);
        mm_hint(x, 990.0f, "X", back);
    }

    hud_flush();
    u_text_draw();
    sUA = 1.0f;
}
