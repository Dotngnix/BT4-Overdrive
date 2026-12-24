/*
 * WiiU-PORT-LAB: Graphics Synthesizer, GX2 back end (Wii U). GPL-3.0.
 *
 * The BT4 decomp's renderer records each frame in gs_draw.c (every primitive as a GsDraw, the vertices, the
 * decoded textures) and hands it to a GsBackend (gs_draw.h). This is the GsBackend for the Wii U's GPU, written
 * after the decomp's OpenGL one (port/src/gs/gs_gl.c): the same replay of the list, the same pipeline keys, the
 * same shaders (BT4's GLSL, compiled offline for Latte by CafeGLSL: ports/bt4/wiiu/shaders_gx2.py).
 *
 * This file is built WITH the wpl-le pass, like gs_draw.c, because it reads the recorded frame, which lives in
 * little-endian memory. Every GX2 call is in gx2_rt.c (native); see gx2_rt.h for what crosses between the two.
 * The frame's vertices, indices and constants are copied to GPU memory as they are: Latte reads them
 * little-endian (docs/GX2_SHADERS.md).
 *
 * Differences from gs_gl.c, on purpose:
 *  - no window events, settings overlay (Ui_*), replay video or window screenshots: not on this console yet;
 *  - textures: RGBA8 only, level 0 only. A texture pack's compressed replacement (BC1..3) is refused (texCreate
 *    returns 0: the caller keeps the game's own texture); smaller levels of a chain are dropped (no mipmaps);
 *  - native effects other than outline (1), alpha key (2) and the table pass (3) are not drawn (gs_gl.c draws
 *    them as an outline); each one is reported once;
 *  - BT4_GX2_SHOT=<n>: every n-th frame's picture as shots/gx2_NNNNN.ppm (512 x 448) on the SD card, and a
 *    checksum of it in the log, to compare with the PC build (BT4_GX2_SHOT_FROM / _TO limit the frames).
 */
#include <stdio.h>
#include <stdlib.h>
#include <malloc.h>
#include <stddef.h>
#include <string.h>
#include <math.h>
#include "gs_internal.h"
#include "gs_draw.h"
#include "gx2_rt.h"
#include <pthread.h>

extern int Port_PageAspectMilli(void); /* plat_stub.c: the shape of the page shown now */

typedef struct GxParams { int32_t mode[4]; float misc[4], rect[4], orig[4], extra[4]; } GxParams; /* gs.frag's Params */

typedef struct Pipe { uint32_t key, bkey, wmask; int ztst, zwrite, topo, vu, fx, nz, wb, shadow; } Pipe;
static Pipe sPipes[1024];
static int sPipeCount;
static int sFbHave[2];
static unsigned sNativeSkipped;

static int scale_milli(void) { return (int)(SCALE * 1000.0f + 0.5f); }
static uint32_t float_bits(float f)
{
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

/* ---- textures and targets ------------------------------------------------------------------------------- */
static void target_ensure(int i)
{
    if (!gx2rt_target_create(i)) {
        fprintf(stderr, "bt3: gx2: target %d: no memory for its attachments\n", i);
    }
}
static void target_drop(int i) { gx2rt_target_free(i); }
static GsTex target_color(int i) { return (GsTex)GX2RT_TARGET(i, 0); }
static GsTex target_aux(int i) { return (GsTex)GX2RT_TARGET(i, 1); }
static GsTex target_depth(int i) { return (GsTex)GX2RT_TARGET(i, 2); }

static GsTex tex_create(uint32_t w, uint32_t h, int format, int levels)
{
    static int told;
    (void)levels;
    if (format != GS_TEXFMT_RGBA8) {
        if (!told) {
            told = 1;
            fprintf(stderr, "bt3: gx2: compressed textures (texture packs) are not supported yet; the game's own are kept\n");
        }
        return 0;
    }
    return (GsTex)gx2rt_tex_create(w, h);
}

unsigned gGx2TexUploads, gGx2TexUploadPx; /* (BT4_DEFER_STATS: textures decoded and sent to the GPU) */
static int tex_upload(GsTex tex, int level, uint32_t w, uint32_t h, int format, const void *px, uint32_t bytes)
{
    int ok = 1;
    (void)bytes;
    gGx2TexUploads++;
    gGx2TexUploadPx += w * h;
    if (level == 0 && format == GS_TEXFMT_RGBA8) {
        ok = gx2rt_tex_upload((uint32_t)tex, w, h, px);
    }
    free((void *)px);
    return ok;
}

static void tex_destroy(GsTex tex) { gx2rt_tex_free((uint32_t)tex); }
static int tex_slots_left(void) { return gx2rt_tex_slots_left(); }
static GsTex white_tex(void) { return (GsTex)GX2RT_WHITE; }

static void scale_changed(void)
{
    int i;
    for (i = 0; i < gsTargetCount; i++) {
        target_drop(i);
    }
    gx2rt_targets_resize((int)(GS_W * SCALE), (int)(GS_H * SCALE));
}

/* ---- pipelines: gs_gl.c's key ---------------------------------------------------------------------------- */
static void pipe_decode(Pipe *p, uint32_t key)
{
    p->key = key;
    p->bkey = key & 0x3FF;
    p->ztst = (int)((key >> 10) & 3);
    p->zwrite = (int)((key >> 12) & 1);
    p->topo = (int)((key >> 13) & 3);
    p->vu = (int)((key >> 20) & 3);
    p->nz = (int)((key >> 23) & 1);
    p->wb = (int)((key >> 25) & 1);
    p->shadow = (int)((key >> 24) & 1);
    p->fx = (int)((key >> 22) & 1);
    p->wmask = (key >> 16) & 15;
}

static int pipe_get(uint32_t key)
{
    int i;
    for (i = 0; i < sPipeCount; i++) {
        if (sPipes[i].key == key) {
            return i;
        }
    }
    if (sPipeCount == 1024) {
        return 0;
    }
    pipe_decode(&sPipes[sPipeCount], key);
    return sPipeCount++;
}

static unsigned sCnt2d;   /* (BT4_GPU_TIME=2: 2D draws, and the area of their scissors in pixels) */
static uint64_t sArea2d, sTri2d[2];
static int sStats2d = -1;
static void set_pipe(int pipe)
{
    const Pipe *p = &sPipes[pipe];
    int prog = p->fx ? GX2RT_PROG_DCLUT : p->wb ? GX2RT_PROG_GSWB : p->vu + (p->nz ? 4 : 0);
    static int test = -1; /* BT4_GPU_TEST (test only, wrong pictures): 1 every draw without its own depth, 2 no second target written */
    if (test < 0) {
        test = getenv("BT4_GPU_TEST") != NULL ? atoi(getenv("BT4_GPU_TEST")) : 0;
    }
    if ((test & 1) && !p->fx && !p->wb) {
        prog = p->vu + 4;
    }
    {   /* (BT4_GPU_2D=512, test only: the 2D draws with present.frag, a pixel shader of one texture read) */
        static int t2d = -1;
        if (t2d < 0) {
            t2d = getenv("BT4_GPU_2D") != NULL ? atoi(getenv("BT4_GPU_2D")) : 0;
        }
        if ((t2d & 512) && p->vu == 0 && !p->fx && !p->wb) {
            prog = GX2RT_PROG_TEST;
        }
    }
    gx2rt_pipe(prog, p->bkey, (test & 2) ? (p->wmask & 7u) : p->wmask, p->ztst, p->zwrite, p->shadow, p->fx);
}

/* (BT4_FE_CORE0, below) */
static pthread_mutex_t sFeLock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t sFeWake = PTHREAD_COND_INITIALIZER, sFeCond = PTHREAD_COND_INITIALIZER;
static const char *volatile sFeArt;    /* a portrait core 0 needs made (a texture: the render thread's) */
static volatile int sFeOnCore0;        /* the HUD is being made there */
#include "hud_gx2.inc"
#include "hud_modern.inc"
#include "menu_modern.inc"
#include "select_modern.inc"
#include "mods_menu.inc"
#include "options_menu.inc"
extern uint64_t SDL_GetTicksNS(void);

/* the slot of a draw's constants: its own, or that of the draw it repeats (gs_draw.c GsGpu_VuRunAdd).
   BT4_PARAM_SHARE=0: each its own */
static uint32_t draw_slot(uint32_t n)
{
    static int on = -1;
    if (on < 0) {
        on = getenv("BT4_PARAM_SHARE") == NULL || atoi(getenv("BT4_PARAM_SHARE")) != 0;
    }
    return on && gsDraws[n].params != 0 ? gsDraws[n].params - 1 : n;
}
/* gs_gl.c draw_params: a draw's Params block (a native pass: its four values) */
static void draw_params(const GsDraw *d, GxParams *fu)
{
    memset(fu, 0, sizeof(*fu));
    if (d->native) {
        float values[4] = {0};
        if (d->native == 3) {
            values[0] = (float)d->src;
            values[1] = d->misc[0];
        } else {
            values[0] = 1333.333f / (float)Port_PageAspectMilli() / (float)GS_W; /* one PS2 pixel across, as wide as at 4:3 */
            values[1] = 1.0f / (float)GS_H;
            values[2] = 100.0f / 255.0f;
            values[3] = getenv("BT3_FX_DEBUG") != NULL ? 1.0f : 0.0f;
        }
        memcpy(fu, values, sizeof(values));
        return;
    }
    memcpy(fu->mode, d->mode, sizeof(fu->mode));
    memcpy(fu->misc, d->misc, sizeof(fu->misc));
    memcpy(fu->rect, d->rect, sizeof(fu->rect));
    memcpy(fu->orig, d->orig, sizeof(fu->orig));
    fu->extra[0] = d->vu ? (gsVuUni[d->uniform].misc[2] > 0.0f ? gsVuUni[d->uniform].misc[2] : 0.0f) : gsZMax;
    fu->extra[1] = (sPipes[d->pipeline].key & (1u << 9)) ? 1.0f : 0.0f;
    fu->extra[2] = d->portrait[0];
    fu->extra[3] = d->portrait[1];
}

/* ---- init ------------------------------------------------------------------------------------------------ */
static int gx2_init(void)
{
    const char *dir = getenv("BT4_GX2_SHADERS") != NULL ? getenv("BT4_GX2_SHADERS") : "fs:/vol/content/shaders";
    if (!gx2rt_init(dir)) {
        fprintf(stderr, "bt3: gx2: the GPU could not be set up (shaders from %s); see log.txt\n", dir);
        return 0;
    }
    gx2rt_targets_resize((int)(GS_W * SCALE), (int)(GS_H * SCALE));
    fprintf(stderr, "bt3: gx2: ready, targets %d x %d (scale %d/1000)\n", (int)(GS_W * SCALE), (int)(GS_H * SCALE), scale_milli());
    return 1;
}

/* ---- the frame ------------------------------------------------------------------------------------------- */
static int upload(int which, const void *src, uint32_t bytes)
{
    void *dst = gx2rt_stream(which, bytes);
    if (dst == NULL) {
        return bytes == 0;
    }
    if (bytes != 0) {
        memcpy(dst, src, bytes);
    }
    gx2rt_stream_done(which, bytes);
    return 1;
}

/* The frame's vertices and indices written straight into GPU-readable memory: two sets of the three arrays
   (gsVerts, gsVuVerts, gsVuIdx), aligned for the GPU, used in turn. A frame fills one set; frame_end draws from it
   and gives the game the other, which the GPU is done with (gx2rt_frame_retire waited for the frame before). On the
   console copying them into the GPU's buffers each frame took 21 % of the game thread in the demo fight (memcpy
   called from frame_end, the alarm profile). BT4_GX2_ZERO_COPY=0, or not enough memory: copied as before. */
/* (and the uniforms, gsVuUni: each Vu0Uniform is one GPU slot of GX2RT_U_STRIDE bytes on the Wii U, gs_draw.h; the
   copy of each into the GPU's stream at the frame's end was ~4 % of the render thread's drawn lists on the console) */
_Static_assert(sizeof(Vu0Uniform) == GX2RT_U_STRIDE, "Vu0Uniform must fill one uniform slot");
#define VU0_UNIFORM_USED ((uint32_t)(offsetof(Vu0Uniform, target) + sizeof(((Vu0Uniform *)0)->target)))
static void *sZc[2][4];
static int sZcSet = -1; /* the set the game is filling; -1 not set up yet, -2 off */
static const uint32_t kZcBytes[4] = {MAX_VERTS * (uint32_t)sizeof(Vtx), MAX_VU_VERTS * 48u, MAX_VU_IDX * 4u,
                                     MAX_VU_UNIFORMS * (uint32_t)sizeof(Vu0Uniform)};

static int zc_active(void)
{
    return sZcSet >= 0 && gsVerts == sZc[sZcSet][0] && gsVuVerts == sZc[sZcSet][1] && gsVuIdx == sZc[sZcSet][2] &&
           gsVuUni == sZc[sZcSet][3];
}

static void zc_next(void) /* at the end of frame_end: the game's arrays for the next frame */
{
    int k, i;
    if (sZcSet == -2) {
        return;
    }
    if (sZcSet == -1) {
        const char *e = getenv("BT4_GX2_ZERO_COPY");
        if (e != NULL && atoi(e) == 0) {
            sZcSet = -2;
            return;
        }
        for (k = 0; k < 2; k++) {
            for (i = 0; i < 4; i++) {
                sZc[k][i] = memalign(256, kZcBytes[i]);
            }
        }
        for (k = 0; k < 2; k++) {
            for (i = 0; i < 4; i++) {
                if (sZc[k][i] == NULL) {
                    for (k = 0; k < 2; k++) {
                        for (i = 0; i < 4; i++) {
                            free(sZc[k][i]);
                        }
                    }
                    sZcSet = -2;
                    fprintf(stderr, "bt3: gx2: not enough memory for the vertices without a copy: copied\n");
                    return;
                }
            }
        }
        free(gsVerts); /* (GsGpu_Init's: no longer used) */
        free(gsVuVerts);
        free(gsVuIdx);
        free(gsVuUni);
        printf("bt3: gx2: the frame's vertices and uniforms go to the GPU without a copy (%u MB in two sets)\n",
               (unsigned)(2 * (kZcBytes[0] + kZcBytes[1] + kZcBytes[2] + kZcBytes[3]) >> 20));
        sZcSet = 1;
    } else if (!zc_active()) {
        return; /* (the arrays were swapped by someone else this frame: BT3_INTERP's blend; left alone) */
    }
    sZcSet ^= 1;
    gsVerts = (Vtx *)sZc[sZcSet][0];
    gsVuVerts = (float *)sZc[sZcSet][1];
    gsVuIdx = (uint32_t *)sZc[sZcSet][2];
    gsVuUni = (Vu0Uniform *)sZc[sZcSet][3];
}

extern void Port_CopyFresh(void *dst, const void *src, uint32_t n); /* upload_rt.c */

/* WiiU-PORT-LAB: the chain cache's ring (gs_vu1.c): vertex program vertices kept from frame to frame, 384K of them
   (18 MB). A frame takes at most an eighth of it and a recording is used while the ring has not gone half way round
   since, so what a frame still in flight draws from is never written again. BT4_CHAIN_CACHE=0: none. */
/* (At 6 MB the models of a big fight, ~4.7 MB in story script 47, did not fit in the half that counts as kept: they
   pushed each other out and ~170 of 770 chains were walked again in every list) */
#define VU_POOL_VERTS (384u * 1024u)
static float *sVuPool;
static uint32_t sPoolLo = 0xFFFFFFFFu, sPoolHi;
#define RING_GUARD 4096u
static int ring_guard(void)
{
    static int on = -1;
    if (on < 0) {
        on = getenv("BT4_RING_GUARD") != NULL && atoi(getenv("BT4_RING_GUARD")) != 0;
    }
    return on;
}
static void ring_guard_check(void)
{
    static int told;
    const uint8_t *lo, *hi;
    uint32_t k;
    if (!ring_guard() || sVuPool == NULL || told) {
        return;
    }
    lo = (const uint8_t *)sVuPool - RING_GUARD;
    hi = (const uint8_t *)sVuPool + VU_POOL_VERTS * 48u;
    for (k = 0; k < RING_GUARD; k++) {
        if (lo[k] != 0xA5 || hi[k] != 0x5A) {
            told = 1;
            printf("bt3: gx2: RING GUARD broken: %s the ring, byte %u of its guard (%02X), frame %u\n",
                   lo[k] != 0xA5 ? "before" : "after", (unsigned)k, lo[k] != 0xA5 ? lo[k] : hi[k], gGsFrame);
            fflush(stdout);
            return;
        }
    }
}
float *Port_VuPool(uint32_t *verts)
{
    if (sVuPool == NULL) {
        const char *e = getenv("BT4_CHAIN_CACHE");
        if (e != NULL && atoi(e) == 0) {
            return NULL;
        }
        /* BT4_RING_GUARD=1 (test only): 4 KB of a known pattern before and after the ring, checked every frame
           (pool_flush): a write past either end is reported with its place */
        if (ring_guard()) {
            uint8_t *b = memalign(256, VU_POOL_VERTS * 48u + 2u * RING_GUARD);
            if (b != NULL) {
                memset(b, 0xA5, RING_GUARD);
                memset(b + RING_GUARD + VU_POOL_VERTS * 48u, 0x5A, RING_GUARD);
                sVuPool = (float *)(b + RING_GUARD);
            }
        } else {
            sVuPool = memalign(256, VU_POOL_VERTS * 48u);
        }
        if (sVuPool == NULL) {
            fprintf(stderr, "bt3: gx2: no memory for the chain cache's ring\n");
            return NULL;
        }
        gx2rt_pool_set(sVuPool, VU_POOL_VERTS * 48u);
        printf("bt3: gx2: chain cache ring of %u vertices\n", VU_POOL_VERTS);
    }
    *verts = VU_POOL_VERTS;
    return sVuPool;
}
void Port_VuPoolDirty(uint32_t first, uint32_t n)
{
    sPoolLo = first < sPoolLo ? first : sPoolLo;
    sPoolHi = first + n > sPoolHi ? first + n : sPoolHi;
}
static void pool_flush(void)
{
    ring_guard_check();
    if (sPoolHi > sPoolLo) {
        gx2rt_pool_flush(sPoolLo * 48u, (sPoolHi - sPoolLo) * 48u);
    }
    sPoolLo = 0xFFFFFFFFu;
    sPoolHi = 0;
}

/* (BT4_GPU_PROF, BT4_GPU_MARKS) 0 a picture of GS memory, 1 alpha bytes copied, 2 table pass, 3 other effects, 4 chain
   cache, 5 vertex programs, 6 2D; 7 more when not into the shown buffer */
static int draw_kind(const GsDraw *d)
{
    return d->native >= 100 ? 0 : (d->native == 5 || d->native == 4) ? 1 : d->native == 3 ? 2 : d->native ? 3 : d->pool ? 4 : d->vu ? 5 : 6;
}
/* BT4_RENDER_STATS=1: frame_end by part, every 60 pictures, in microseconds a picture: 0 begin + HUD, 1 streams
   (the frame's arrays to the GPU) + fb uploads, 2 the draws, 3 present, 4 the rest */
static uint64_t sFeNs[5], sFeT;
static uint64_t sStNs[3];
static uint32_t sStCnt[3]; /* (vertices, indices, uniforms) */
static int fe_on(void)
{
    static int on = -1;
    if (on < 0) on = getenv("BT4_RENDER_STATS") != NULL && atoi(getenv("BT4_RENDER_STATS")) != 0;
    return on;
}
static void fe_mark(int k)
{
    uint64_t t;
    if (!fe_on()) return;
    t = SDL_GetTicksNS();
    if (k >= 0) sFeNs[k] += t - sFeT;
    sFeT = t;
}

/* BT4_FE_CORE0 (on unless =0; 2: checked): two parts of a fight picture's end that need no GX2 call are made on core 0
   while the render thread sends the vertices and the draws: each draw's constants, then the fight's HUD. Each part belongs to
   whoever takes it first: if core 0 is busy the render thread does it itself, as before. */
enum { FE_NONE, FE_POSTED, FE_TAKEN, FE_DONE };
static volatile int sFePar, sFeHud;    /* the two parts' state */
static uint8_t *volatile sFeP;         /* the constants' stream */
static uint32_t sHudFirst, sHudEnd;
extern int gPortMenuMode;
static uint32_t sFeDraws, sFeVerts, sFeCap; /* the game's draws; vertices flushed by the render thread; the stream's slots */
static int sFeTarget;

static int fe_core0(void)
{
    static int on = -1;
    if (on < 0) {
        on = getenv("BT4_FE_CORE0") != NULL ? atoi(getenv("BT4_FE_CORE0")) : 1;
    }
    return on;
}
static void fe_params(uint8_t *p, uint32_t from, uint32_t to)
{
    uint32_t n;
    for (n = from; n < to; n++) { /* (stored little-endian by this code: as the GPU reads them) */
        if (draw_slot(n) != n) { /* (a fighter's layers, batch after batch: written once) */
            continue;
        }
        gx2rt_claim(p + n * GX2RT_PARAM_STRIDE, (sizeof(GxParams) + 31u) & ~31u); /* (written whole: not read first) */
        draw_params(&gsDraws[n], (GxParams *)(p + n * GX2RT_PARAM_STRIDE));
    }
}
static int fe_take(volatile int *part)
{
    int mine;
    pthread_mutex_lock(&sFeLock);
    mine = *part == FE_POSTED;
    if (mine) {
        *part = FE_TAKEN;
    }
    pthread_mutex_unlock(&sFeLock);
    return mine;
}
static void fe_set(volatile int *part, int v)
{
    pthread_mutex_lock(&sFeLock);
    *part = v;
    pthread_cond_broadcast(v == FE_POSTED ? &sFeWake : &sFeCond);
    pthread_mutex_unlock(&sFeLock);
}
static void hud_rest(int target);
extern void Port_TL(int id, int arg); /* gs_core.c: the flight recorder's mark */
static void *fe_thread(void *arg)
{
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&sFeLock);
        while (sFePar != FE_POSTED && sFeHud != FE_POSTED) {
            pthread_cond_wait(&sFeWake, &sFeLock);
        }
        pthread_mutex_unlock(&sFeLock);
        if (fe_take(&sFePar)) {
            Port_TL(40, 0);
            fe_params(sFeP, 0, sFeDraws);
            gx2rt_flush_slots(sFeP, sFeDraws, GX2RT_PARAM_STRIDE, (uint32_t)sizeof(GxParams));
            fe_set(&sFePar, FE_DONE);
            Port_TL(41, 0);
        }
        if (fe_take(&sFeHud)) {
            Port_TL(40, 1);
            sFeOnCore0 = 1;
            modern_append(sFeTarget);
            sFeOnCore0 = 0;
            gx2rt_flush_range(&gsVerts[sFeVerts], (gsVertCount - sFeVerts) * (uint32_t)sizeof(Vtx));
            fe_set(&sFeHud, FE_DONE);
            Port_TL(41, 1);
        }
    }
    return NULL;
}
static int fe_ready(void)
{
    static int made = -1;
    extern int Port_ThreadCore0(void *(*fn)(void *), void *arg);
    if (made < 0) {
        made = fe_core0() != 0 && Port_ThreadCore0(fe_thread, NULL);
    }
    return made;
}
/* the constants: ours if core 0 has not begun, else waited for; then the GPU's caches */
static void fe_params_join(void)
{
    if (sFePar == FE_NONE) {
        return;
    }
    if (fe_take(&sFePar)) {
        fe_params(sFeP, 0, sFeDraws);
        gx2rt_flush_slots(sFeP, sFeDraws, GX2RT_PARAM_STRIDE, (uint32_t)sizeof(GxParams));
    } else {
        pthread_mutex_lock(&sFeLock);
        while (sFePar != FE_DONE) {
            pthread_cond_wait(&sFeCond, &sFeLock);
        }
        pthread_mutex_unlock(&sFeLock);
    }
    sFePar = FE_NONE;
    if (fe_core0() == 2) {
        static unsigned checked, bad;
        GxParams want;
        uint32_t n;
        for (n = 0; n < sFeDraws; n++) {
            if (draw_slot(n) == n) {
                draw_params(&gsDraws[n], &want);
                checked++;
                bad += memcmp(&want, sFeP + n * GX2RT_PARAM_STRIDE, sizeof want) != 0;
            }
        }
        if (gGsFrame % 256 == 0) {
            printf("gx2: constants made on core 0: %u draws checked, %u differed\n", checked, bad);
        }
    }
    gx2rt_stream_gpu(GX2RT_S_PARAMS, sFeCap * GX2RT_PARAM_STRIDE);
}
/* the HUD: the same; a portrait it needs is made here meanwhile. Then its vertices and constants. */
static void fe_hud_join(void)
{
    uint32_t n;
    if (sFeHud == FE_NONE) {
        return;
    }
    if (fe_take(&sFeHud)) {
        modern_append(sFeTarget);
        gx2rt_flush_range(&gsVerts[sFeVerts], (gsVertCount - sFeVerts) * (uint32_t)sizeof(Vtx));
    } else {
        pthread_mutex_lock(&sFeLock);
        while (sFeHud != FE_DONE) {
            if (sFeArt != NULL) {
                const char *path = sFeArt;
                pthread_mutex_unlock(&sFeLock);
                m_art_get(path);
                pthread_mutex_lock(&sFeLock);
                sFeArt = NULL;
                pthread_cond_broadcast(&sFeCond);
                continue;
            }
            pthread_cond_wait(&sFeCond, &sFeLock);
        }
        pthread_mutex_unlock(&sFeLock);
    }
    sFeHud = FE_NONE;
    n = gsVertCount;
    hud_rest(sFeTarget);
    gx2rt_flush_range(&gsVerts[n], (gsVertCount - n) * (uint32_t)sizeof(Vtx));
    if (gsDrawCount > sFeCap) { /* (never seen: the HUD is a few draws) */
        gsDrawCount = sFeCap;
    }
    sHudEnd = gsDrawCount;
    for (n = sFeDraws; n < gsDrawCount; n++) {
        gsDraws[n].params = 0;
    }
    fe_params(sFeP, sFeDraws, gsDrawCount);
    gx2rt_flush_slots(sFeP + sFeDraws * GX2RT_PARAM_STRIDE, gsDrawCount - sFeDraws, GX2RT_PARAM_STRIDE, (uint32_t)sizeof(GxParams));
    gx2rt_stream_gpu(GX2RT_S_PARAMS, sFeCap * GX2RT_PARAM_STRIDE);
    gx2rt_stream_gpu(GX2RT_S_VERTS, gsVertCount * (uint32_t)sizeof(Vtx));
}

/* (sStNs, BT4_RENDER_STATS: streams' vertex arrays, params, uniforms) */
static void streams(void)
{
    uint32_t n;
    unsigned char *p;
    uint64_t t0 = fe_on() ? SDL_GetTicksNS() : 0, t1;
    if (zc_active()) {
        gx2rt_stream_use(GX2RT_S_VERTS, gsVerts);
        gx2rt_stream_done(GX2RT_S_VERTS, gsVertCount * (uint32_t)sizeof(Vtx));
        gx2rt_stream_use(GX2RT_S_VUVERTS, gsVuVerts);
        gx2rt_stream_done(GX2RT_S_VUVERTS, gsVuVertCount * 48u);
        gx2rt_stream_use(GX2RT_S_VUIDX, gsVuIdx);
        gx2rt_stream_done(GX2RT_S_VUIDX, gsVuIdxCount * (uint32_t)sizeof(uint32_t)); /* (swaps them in place) */
    } else if (!upload(GX2RT_S_VERTS, gsVerts, gsVertCount * (uint32_t)sizeof(Vtx)) ||
        !upload(GX2RT_S_VUVERTS, gsVuVerts, gsVuVertCount * 48u) ||
        !upload(GX2RT_S_VUIDX, gsVuIdx, gsVuIdxCount * (uint32_t)sizeof(uint32_t))) {
        fprintf(stderr, "bt3: gx2: no memory for the frame's vertices\n");
    }
    pool_flush();
    t1 = t0 ? SDL_GetTicksNS() : 0;
    sStNs[0] += t1 - t0;
    sStCnt[0] += gsVertCount + gsVuVertCount;
    sStCnt[1] += gsVuIdxCount;
    sStCnt[2] += gsVuUniCount;
    if (sFePar == FE_NONE && (p = gx2rt_stream(GX2RT_S_PARAMS, gsDrawCount * GX2RT_PARAM_STRIDE)) != NULL) {
        fe_params(p, 0, gsDrawCount);
        gx2rt_stream_done_slots(GX2RT_S_PARAMS, gsDrawCount, GX2RT_PARAM_STRIDE, (uint32_t)sizeof(GxParams));
    }
    t0 = t1 ? SDL_GetTicksNS() : 0;
    sStNs[1] += t0 - t1;
    if (zc_active()) {
        gx2rt_stream_use(GX2RT_S_U, gsVuUni);
        gx2rt_stream_done_slots(GX2RT_S_U, gsVuUniCount, GX2RT_U_STRIDE, VU0_UNIFORM_USED);
    } else if ((p = gx2rt_stream(GX2RT_S_U, gsVuUniCount * GX2RT_U_STRIDE)) != NULL) {
        for (n = 0; n < gsVuUniCount; n++) {
            Port_CopyFresh(p + n * GX2RT_U_STRIDE, &gsVuUni[n], VU0_UNIFORM_USED); /* (each line written whole: not read first) */
        }
        gx2rt_stream_done_slots(GX2RT_S_U, gsVuUniCount, GX2RT_U_STRIDE, VU0_UNIFORM_USED);
    }
    if (t0) sStNs[2] += SDL_GetTicksNS() - t0;
    fe_params_join();
}

/* gs_core.c (patch 0009): a row of a 32-bit buffer, alpha 0xFF */
extern void Gs_VramReadRow32(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t n, uint32_t *out);

static void fb_uploads(void)
{
    int i;
    for (i = 0; i < 2; i++) {
        uint32_t *px, x, y, fbp = i ? 0x70 : 0;
        if (!(gGsFbUploads & (1u << i)) || (px = malloc((size_t)GS_W * GS_H * 4)) == NULL) {
            continue;
        }
        for (y = 0; y < GS_H; y++) { /* (bytes R G B A in memory, alpha 0xFF) */
            Gs_VramReadRow32(fbp * 32, 8, 0, y, GS_W, &px[y * GS_W]);
        }
        sFbHave[i] = gx2rt_fb_upload(i, px);
        free(px);
    }
    gGsFbUploads = 0;
}

static void shot(int best)
{
    static int every = -1, from, to;
    static uint8_t rgba[512 * 448 * 4];
    char name[64];
    FILE *fp;
    uint32_t crc = 2166136261u;
    int i;
    if (every < 0) {
        every = getenv("BT4_GX2_SHOT") != NULL ? atoi(getenv("BT4_GX2_SHOT")) : 0;
        from = getenv("BT4_GX2_SHOT_FROM") != NULL ? atoi(getenv("BT4_GX2_SHOT_FROM")) : 0;
        to = getenv("BT4_GX2_SHOT_TO") != NULL ? atoi(getenv("BT4_GX2_SHOT_TO")) : 0x7FFFFFFF;
    }
    if (every > 0 && gGsFrame % (unsigned)every == 0 && (int)gGsFrame >= from && (int)gGsFrame <= to &&
        getenv("BT4_GX2_SHOT_TV") != NULL) { /* BT4_GX2_SHOT_TV=1: the TV's picture as shown (with the HUD) */
        static uint8_t *tv;
        int wh = 0, w, h;
        if ((tv != NULL || (tv = malloc(1920 * 1080 * 4)) != NULL) && (wh = gx2rt_read_tv(tv, 1920, 1080)) != 0) {
            w = wh >> 16;
            h = wh & 0xFFFF;
            snprintf(name, sizeof(name), "shots/tv_%05u.ppm", gGsFrame);
            if ((fp = fopen(name, "wb")) != NULL) {
                fprintf(fp, "P6\n%d %d\n255\n", w, h);
                for (i = 0; i < w * h; i++) {
                    fwrite(&tv[i * 4], 1, 3, fp);
                }
                fclose(fp);
            }
        }
        return;
    }
    if (every <= 0 || gGsFrame % (unsigned)every != 0 || (int)gGsFrame < from || (int)gGsFrame > to || best < 0 ||
        !gsTargets[best].cleared || !gx2rt_read(best, rgba, scale_milli())) {
        return;
    }
    for (i = 0; i < 512 * 448 * 4; i++) {
        if ((i & 3) != 3) {
            crc = (crc ^ rgba[i]) * 16777619u;
        }
    }
    printf("gx2: frame %u picture %08X (target %d, fbp %d)\n", gGsFrame, crc, best, gGsMainFbp);
    if (getenv("BT4_GX2_SHOT_CRC") != NULL) { /* BT4_GX2_SHOT_CRC=1: the picture's CRC in the log only, no file */
        return;
    }
    snprintf(name, sizeof(name), "shots/gx2_%05u.ppm", gGsFrame);
    if ((fp = fopen(name, "wb")) != NULL) {
        fprintf(fp, "P6\n512 448\n255\n");
        for (i = 0; i < 512 * 448; i++) {
            fwrite(&rgba[i * 4], 1, 3, fp);
        }
        fclose(fp);
    }
}

/* BT4_GX2_TRACE=1: one line per frame, after the GPU has finished it (the present waits for it), written to the SD
   card at once: the last line names the last frame the GPU got through. */
static void trace(int best)
{
    extern void wpl_log_sync(void);
    static int on = -1;
    if (on < 0) {
        on = getenv("BT4_GX2_TRACE") != NULL && atoi(getenv("BT4_GX2_TRACE")) != 0;
    }
    if (!on) {
        return;
    }
    printf("gx2 trace: frame %u done: %u draws, %u + %u vertices, %u indices, %d targets, %d textures, target %d, %u problems\n",
           gGsFrame, gsDrawCount, gsVertCount, gsVuVertCount, gsVuIdxCount, gsTargetCount, gsTexCount, best, gx2rt_errors());
    wpl_log_sync();
}

/* The HUD's draws of this frame (hud_modern.inc, hud_gx2.inc): drawn over the TV's and the GamePad's picture at
   their resolution (gx2rt_overlay), not into the GS picture: there they were rasterised at 512 x 448 and scaled up
   with it, and text and bars came out soft and stepped (reported). BT4_HUD_IN_PICTURE=1: into the picture, as
   before (to compare). */

/* BT4_HUD_SHARP (on unless =0): the game's own 2D HUD and text (draws the game marks as HUD, gs_draw.c's d.hud:
   gauges' leftovers, pause menu, captions, subtitles, notices) drawn over the screens at their resolution too, in
   their order and with their own scissor, instead of into the 512 x 448 picture that is then scaled up: the text
   came out soft and unevenly spaced (reported 2026-12-22). Only plain textured or flat 2D draws into the shown
   buffer; ones reading a target, vertex-program and native draws stay in the picture. */
static int sSharpTarget = -1; /* the shown buffer's target this frame, or -1: none moved */
static int hud_sharp_on(void)
{
    static int on = -1;
    if (on < 0) {
        on = getenv("BT4_HUD_SHARP") == NULL || atoi(getenv("BT4_HUD_SHARP")) != 0;
    }
    return on;
}
/* BT4_FLAT_LOW (on unless =0): the plain layers over the whole picture that come before the rest of the game's HUD (three in
   every picture of a story fight, their alpha 0 most of the time) stay in the 512 x 448 picture, at their place in the game's order: over the TV's and
   the GamePad's pixels they were 11 ms of the GPU's time a picture, and one colour is the same scaled up. One that has
   letters or gauges before it (a fade over them) still goes over the screens, after them. */
static uint32_t sSharpFrom; /* the first draw that may go over the screens */
static int hud_sharp(const GsDraw *d)
{
    return sSharpTarget >= 0 && d >= gsDraws + sSharpFrom && d->hud != 0 && d->target == sSharpTarget && !d->vu && !d->pool && !d->native &&
           !d->tex_is_target && !d->wall;
}
static int flat_layer(const GsDraw *d)
{
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f, area = 0.0f;
    uint32_t k;
    if (d->tex != white_tex() || sPipes[d->pipeline].topo != 0 || d->count < 6 || d->count > 192 || d->scissor[0] > 0 || d->scissor[1] > 0) {
        return 0;
    }
    for (k = 0; k + 2 < d->count; k += 3) {
        const Vtx *a = &gsVerts[d->first + k], *b = a + 1, *c = a + 2;
        float cr = (b->x - a->x) * (c->y - a->y) - (c->x - a->x) * (b->y - a->y);
        area += (cr < 0.0f ? -cr : cr) * 0.5f;
        x0 = m_min(x0, m_min(a->x, m_min(b->x, c->x)));
        y0 = m_min(y0, m_min(a->y, m_min(b->y, c->y)));
        x1 = m_max(x1, m_max(a->x, m_max(b->x, c->x)));
        y1 = m_max(y1, m_max(a->y, m_max(b->y, c->y)));
    }
    return x0 <= 0.0f && y0 <= 0.0f && x1 >= 511.0f && y1 >= 447.0f && area >= 0.99f * (x1 - x0) * (y1 - y0);
}
static void sharp_from(void)
{
    static int on = -1;
    if (on < 0) {
        on = getenv("BT4_FLAT_LOW") == NULL || atoi(getenv("BT4_FLAT_LOW")) != 0;
    }
    sSharpFrom = 0;
    if (on && sSharpTarget >= 0) {
        while (sSharpFrom < gsDrawCount && (!hud_sharp(&gsDraws[sSharpFrom]) || flat_layer(&gsDraws[sSharpFrom]))) {
            sSharpFrom++;
        }
    }
}
void gs_hud_overlay(void) /* (gx2_rt.c's present calls it, over each screen, after gx2rt_overlay_set(1)) */
{
    uint32_t n;
    for (n = 0; sSharpTarget >= 0 && n < sHudFirst && n < gsDrawCount; n++) { /* the game's HUD, in its order */
        const GsDraw *d = &gsDraws[n];
        if (!hud_sharp(d)) {
            continue;
        }
        set_pipe(d->pipeline);
        gx2rt_params(n);
        gx2rt_textures((uint32_t)d->tex, d->sampler, GX2RT_DATE_COPY, 6, 0, 6);
        gx2rt_blend_color(float_bits(d->blendc));
        gx2rt_scissor(d->scissor[0], d->scissor[1], d->scissor[2] > 0 ? d->scissor[2] : 1, d->scissor[3] > 0 ? d->scissor[3] : 1);
        gx2rt_draw(0, sPipes[d->pipeline].topo, d->first, d->count);
    }
    if (gx2rt_marks_on()) {
        gx2rt_mark(19);
    }
    for (n = sHudFirst; n < sHudEnd && n < gsDrawCount; n++) {
        const GsDraw *d = &gsDraws[n];
        if (d->native || d->vu) {
            continue;
        }
        set_pipe(d->pipeline);
        gx2rt_params(n);
        gx2rt_textures((uint32_t)d->tex, d->sampler, GX2RT_DATE_COPY, 6, 0, 6);
        gx2rt_blend_color(float_bits(d->blendc));
        gx2rt_scissor(0, 0, 0, 0); /* (over the screen's buffer: all of it) */
        gx2rt_draw(0, sPipes[d->pipeline].topo, d->first, d->count);
    }
}

/* WiiU-PORT-LAB: where a group of the game's HUD is moved (gs_draw.c, include/hud_placement.h; the PC port's
   placement editor, which this build does not have). The technique names (HUD_PLACE_CAPTION, src/battle/hud_c_b.c)
   come under the faces, where the modern HUD has its reserve counters and their arcs: while it stands in for the
   game's gauges (gPortHudHide) they go 44 GS pixels lower, below them (reported 2026-12-22: the name was behind
   the HUD). The drawn letters are moved, so the name stays whole. */
void Port_HudGetOffset(int group, int *x, int *y)
{
    *x = 0;
    *y = group == 11 /* HUD_PLACE_CAPTION */ && gPortHudHide ? 44 : 0;
}

extern int Port_HeapProbe(int where);
/* what goes over the picture after the fight's HUD (it can make textures: the render thread's) */
static void hud_rest(int target)
{
    menu_append(target);   /* menu_modern.inc */
    {   /* select_modern.inc (BT4_HUD_TIME=1: its own time, as modern_append's below) */
        static int timeIt = -1;
        static uint32_t n, spent, most, verts;
        uint64_t t0;
        uint32_t v0 = gsVertCount, us;
        if (timeIt < 0) timeIt = getenv("BT4_HUD_TIME") != NULL;
        t0 = timeIt ? SDL_GetTicksNS() : 0;
        select_append(target);
        if (timeIt && gsVertCount != v0) {
            us = (uint32_t)((SDL_GetTicksNS() - t0) / 1000u);
            spent += us;
            most = us > most ? us : most;
            verts += gsVertCount - v0;
            if (++n == 60) {
                fprintf(stderr, "bt4: modern select: %u us a frame on average, %u us at most, %u vertices a frame\n", spent / 60u, most, verts / 60u);
                n = spent = most = verts = 0;
            }
        }
    }
    hud_append(target);    /* the mods' HUD (hud_gx2.inc) */
    fps_overlay(target);
    options_append(target); /* options_menu.inc: over all of it */
}

/* the most a list has needed of its arrays (gs_draw.h MAX_VERTS ...): said each time it grows by a sixteenth of them */
static void lists_peak(void)
{
    static uint32_t peak[4];
    static const uint32_t cap[4] = {MAX_VERTS, MAX_VU_VERTS, MAX_VU_IDX, MAX_VU_UNIFORMS};
    const uint32_t now[4] = {gsVertCount, gsVuVertCount, gsVuIdxCount, gsVuUniCount};
    int k, said = 0;
    for (k = 0; k < 4; k++) {
        if (now[k] > peak[k] + cap[k] / 16u) {
            peak[k] = now[k];
            said = 1;
        }
    }
    if (said) {
        printf("gx2: the most in a list so far: %u%% of the vertices, %u%% of the vertex programs', %u%% of their indices, %u%% of their constants\n",
               peak[0] * 100u / cap[0], peak[1] * 100u / cap[1], peak[2] * 100u / cap[2], peak[3] * 100u / cap[3]);
    }
}

static void frame_end(void)
{
    int cur = -1, best, i, inPicture, ahead;
    uint32_t n;
    fe_mark(-1);

    GsGpu_TitlePoll();
    if (getenv("BT3_GS_VERBOSE") != NULL && gGsFrame % 30 == 0) {
        fprintf(stderr, "gpu: frame %u: %u draws, %u vertices, %d targets, %d textures, %d pipelines, %u primitives of PS2-only passes dropped, %u native effects\n",
                gGsFrame, gsDrawCount, gsVertCount + gsVuVertCount, gsTargetCount, gsTexCount, sPipeCount, gsSkipped, gsNative);
    }
    gx2rt_frame_begin();
    sOptions = iort_options_open();
    lists_peak();
    sHudFirst = sHudEnd = gsDrawCount;
    {
        static int v = -1;
        if (v < 0) {
            /* Over the screens at their resolution (gs_hud_overlay) unless BT4_HUD_IN_PICTURE=1. (It was into the
               picture on the console: the overlay was a function pointer stored by this wpl-le code, byte-swapped
               for gx2_rt.c, which jumped to a heap address through it; now a flag set by a call, 2026-12-22) */
            v = getenv("BT4_HUD_IN_PICTURE") != NULL && atoi(getenv("BT4_HUD_IN_PICTURE")) != 0;
        }
        inPicture = v;
    }
    /* (the menus' text makes textures and the GPU's tests look at the whole list: those pictures as before) */
    ahead = zc_active() && !inPicture && !gPortMenuMode && !sOptions && gGsMainFbp >= 0 && fe_ready() && getenv("BT4_GPU_PROF") == NULL &&
            getenv("BT4_GX2_TRACE_FRAME") == NULL && getenv("BT4_HUD_TIME") == NULL;
    if (ahead) {
        sFeTarget = GsDraw_TargetGet((uint32_t)gGsMainFbp, 0);
        sFeDraws = gsDrawCount;
        sFeVerts = gsVertCount;
        sFeCap = gsDrawCount + 128u < MAX_DRAWS ? gsDrawCount + 128u : MAX_DRAWS;
        ahead = (sFeP = gx2rt_stream(GX2RT_S_PARAMS, sFeCap * GX2RT_PARAM_STRIDE)) != NULL;
    }
    if (ahead) {
        fe_set(&sFePar, FE_POSTED);
    }
    if (!ahead && gGsMainFbp >= 0) { /* the HUD over the shown picture */
        {   /* (BT4_HUD_TIME=1: the HUD's own time, in err.txt every 300 frames) */
            static int timeIt = -1;
            static uint64_t spent, most;
            static uint32_t n, verts;
            uint64_t t0 = 0, dt;
            uint32_t v0 = gsVertCount;
            if (timeIt < 0) timeIt = getenv("BT4_HUD_TIME") != NULL;
            if (timeIt) t0 = SDL_GetTicksNS();
            modern_append(GsDraw_TargetGet((uint32_t)gGsMainFbp, 0)); /* hud_modern.inc */
            if (timeIt) {
                dt = SDL_GetTicksNS() - t0;
                spent += dt;
                most = dt > most ? dt : most;
                verts += gsVertCount - v0;
                if (++n == 300) {
                    fprintf(stderr, "bt4: modern HUD: %u us a frame on average, %u us at most, %u vertices a frame\n",
                            (unsigned)(spent / 300000u), (unsigned)(most / 1000u), verts / 300u);
                    spent = most = 0;
                    n = verts = 0;
                }
            }
        }
        hud_rest(GsDraw_TargetGet((uint32_t)gGsMainFbp, 0));
    }
    sHudEnd = inPicture ? sHudFirst : gsDrawCount;
    sSharpTarget = !inPicture && hud_sharp_on() && gGsMainFbp >= 0 ? GsDraw_TargetGet((uint32_t)gGsMainFbp, 0) : -1;
    sharp_from();
    fe_mark(0);
    streams();
    fb_uploads();
    if (ahead) { /* (only now: the HUD's vertices and draws go after the game's, whose counts streams() read) */
        fe_set(&sFeHud, FE_POSTED);
    }
    fe_mark(1);

    static int traceFrame = -2;
    if (traceFrame == -2) {
        traceFrame = getenv("BT4_GX2_TRACE_FRAME") != NULL ? atoi(getenv("BT4_GX2_TRACE_FRAME")) : -1;
    }
    /* BT4_GPU_PROF=1 (test only: the GPU waited for after every draw): the GPU's time by kind of draw, every 30
       pictures in log.txt. Kinds: 0 frame buffer picture, 1 alpha copy, 2 table pass, 3 outline / alpha key,
       4 chain-cache draw, 5 vertex-program draw, 6 other draw; +7 when not into the shown buffer; 14 the rest
       (before the first, the present not counted). */
    static int gprof = -1;
    static uint64_t gpAcc[15];
    static uint32_t gpCnt[15], gpFrames;
    int gpPrev = 14, gpMain = gGsMainFbp >= 0 ? GsDraw_TargetGet((uint32_t)gGsMainFbp, 0) : -1;
    if (gpMain >= 0) {
        gx2rt_target_mem1(gpMain); /* (BT4_MAIN_MEM1, else nothing) */
    }
    int markKind = -1;
    if (gprof < 0) {
        gprof = getenv("BT4_GPU_PROF") != NULL && atoi(getenv("BT4_GPU_PROF")) != 0;
    }
    if (gprof) {
        gpAcc[14] += gx2rt_drain();
        cur = -1;
    }
    if (gx2rt_marks_on()) {
        gx2rt_mark(17);
    }
    for (n = 0; n < (ahead ? sFeDraws : gsDrawCount); n++) {
        const GsDraw *d = &gsDraws[n];
        int shadowStart;
        if ((n >= sHudFirst && n < sHudEnd) || hud_sharp(d)) { /* (the HUD: over the screens, gs_hud_overlay) */
            continue;
        }
        if (gx2rt_marks_on()) {
            int k = draw_kind(d) + (d->target == gpMain ? 0 : 7);
            int each = gx2rt_marks_on() == 2 && (!d->vu && !d->pool); /* (every 2D draw on its own) */
            if (markKind >= 0 && (k != markKind || each)) {
                gx2rt_mark(markKind);
            }
            markKind = k;
            if (each) {
                char note[96];
                snprintf(note, sizeof note, "%u: tgt %d tex %d(%d) %u v, sc %dx%d, key %X bkey %X native %d mode %d %d %d %d", n, d->target,
                         (int)d->tex, d->tex_is_target, d->count, d->scissor[2], d->scissor[3], (unsigned)sPipes[d->native ? 0 : d->pipeline].key,
                         (unsigned)sPipes[d->native ? 0 : d->pipeline].bkey, d->native, (int)d->mode[0], (int)d->mode[1], (int)d->mode[2], (int)d->mode[3]);
                gx2rt_mark_note(note);
            }
        }
        if (gprof) {
            int k = draw_kind(d);
            if (n > 0) {
                uint32_t us = gx2rt_drain();
                const GsDraw *e = &gsDraws[n - 1];
                gpAcc[gpPrev] += us;
                cur = -1;
                if (gpFrames == 29 && us > 150) { /* (the dear ones of one picture) */
                    printf("gpu prof: draw %u kind %d %u us: pipe %d key %08X bkey %08X topo %d fx %d tex %d (target %d) sampler %d count %u scissor %dx%d tgt %d\n",
                           n - 1, gpPrev, (unsigned)us, e->pipeline, (unsigned)sPipes[e->pipeline].key, (unsigned)sPipes[e->pipeline].bkey,
                           sPipes[e->pipeline].topo, sPipes[e->pipeline].fx, (int)e->tex, e->tex_is_target, e->sampler, e->count,
                           e->scissor[2], e->scissor[3], e->target);
                }
            }
            gpPrev = k + (d->target == gpMain ? 0 : 7);
            gpCnt[gpPrev]++;
        }
        if ((int)gGsFrame == traceFrame) { /* the GPU has finished the draw before; this one next */
            extern void wpl_log_sync(void);
            gx2rt_finish();
            uint32_t lo = 0xFFFFFFFFu, hi = 0, k;
            for (k = 0; d->vu && k < d->count && d->first + k < gsVuIdxCount; k++) {
                uint32_t x = gsVuIdx[d->first + k];
                lo = x < lo ? x : lo;
                hi = x > hi ? x : hi;
            }
            printf("gx2 trace: draw %u: native %d target %d tex %d sampler %d pipeline %d vu %d first %u count %u (indices %u..%u of %u vertices)\n",
                   n, d->native, d->target, (int)d->tex, d->sampler, d->pipeline, d->vu, d->first, d->count, lo, hi, gsVuVertCount);
            wpl_log_sync();
            cur = -1; /* (gx2rt_finish rebinds the target; the state is sent again) */
        }
        if (d->native >= 100) { /* a picture of GS memory, scaled into the target (GsGpu_FbUpload) */
            if (d->native - 100 > 1 || !sFbHave[d->native - 100]) {
                continue;
            }
            gx2rt_fb_blit(d->native - 100, d->target);
            gsTargets[d->target].cleared = 1;
            cur = -1;
            continue;
        }
        if (d->native == 5 || d->native == 4) { /* the alpha bytes copied: 5 for the DATE test, 4 for the passes */
            int rx = 0, ry = 0, rw = (int)(GS_W * SCALE), rh = (int)(GS_H * SCALE);
            if (!gsTargets[d->target].cleared) {
                continue;
            }
            if (d->native == 5 && !GsDraw_DateRegion(n, &rx, &ry, &rw, &rh)) {
                continue;
            }
            gx2rt_copy_aux(d->target, d->native == 5, rx, ry, rw, rh);
            cur = -1;
            continue;
        }
        if (d->native == 3) { /* a table pass (dclut.frag) */
            if (!gsTargets[d->target].cleared) {
                continue;
            }
            if (cur != d->target) {
                gx2rt_bind_target(d->target, 0, 0);
                cur = d->target;
            }
            set_pipe(d->pipeline);
            gx2rt_textures(GX2RT_TARGET(d->target, 2), 6, GX2RT_AUX_COPY, 6, (uint32_t)d->tex, 6);
            gx2rt_params(n);
            gx2rt_blend_color(float_bits(d->blendc));
            gx2rt_scissor(d->scissor[0], d->scissor[1], d->scissor[2], d->scissor[3]);
            gx2rt_draw_fx();
            continue;
        }
        if (d->native) { /* outline (1), alpha key (2) */
            if (!gsTargets[d->target].cleared) {
                continue;
            }
            if (d->native != 1 && d->native != 2) {
                if (!(sNativeSkipped & (1u << (d->native & 31)))) {
                    sNativeSkipped |= 1u << (d->native & 31);
                    fprintf(stderr, "bt3: gx2: native effect %d is not drawn yet\n", d->native);
                }
                continue;
            }
            if (cur != d->target) {
                gx2rt_bind_target(d->target, 0, 0);
                cur = d->target;
            }
            gx2rt_native(d->native);
            gx2rt_textures(GX2RT_AUX_COPY, 6, 0, 6, 0, 6);
            gx2rt_params(n);
            gx2rt_scissor(d->scissor[0], d->scissor[1], d->scissor[2], d->scissor[3]);
            gx2rt_draw_fx();
            continue;
        }
        /* an ordinary primitive */
        shadowStart = sPipes[d->pipeline].shadow &&
                      (n == 0 || gsDraws[n - 1].native || gsDraws[n - 1].target != d->target || !sPipes[gsDraws[n - 1].pipeline].shadow);
        if (cur != d->target) {
            gx2rt_bind_target(d->target, !gsTargets[d->target].cleared, getenv("BT3_GPU_MAGENTA") != NULL);
            gsTargets[d->target].cleared = 1;
            cur = d->target;
        } else if (!gsTargets[d->target].cleared) {
            gsTargets[d->target].cleared = 1;
        }
        if (shadowStart) { /* one bit per pixel blocks every later triangle of this flat-shadow run */
            gx2rt_stencil_clear();
        }
        {   /* WiiU-PORT-LAB: BT4_GPU_2D (test only, wrong pictures): the 2D draws (not vertex programs, not the chain
               cache): 4 their state sent but not drawn, 8 left out whole (the target bound as before); bits 16 a
               1 x 1 scissor, 64 the first triangle only, 256 no blending and no second target */
            static int t2d = -1;
            extern int gx2rt_test_nodraw;
            if (t2d < 0) {
                t2d = getenv("BT4_GPU_2D") != NULL ? atoi(getenv("BT4_GPU_2D")) : 0;
            }
            extern int gx2rt_test_noblend;
            extern void gx2rt_blend_dirty(void);
            gx2rt_test_nodraw = 0;
            if ((t2d & 256) && gx2rt_test_noblend != (!d->vu && !d->pool)) {
                gx2rt_test_noblend = !d->vu && !d->pool;
                gx2rt_blend_dirty(); /* (the blend state sent again) */
            }
            if (sStats2d < 0) {
                sStats2d = getenv("BT4_GPU_TIME") != NULL && atoi(getenv("BT4_GPU_TIME")) == 2;
            }
            if (sStats2d && !d->vu && !d->pool) { /* (BT4_GPU_TIME=2's report: how many 2D draws, the area of their scissors and
                                         of their triangles, by kind of target) */
                int w = d->scissor[2], h = d->scissor[3];
                double tri = 0.0, sc = (double)(w > 0 ? w : 0) * (double)(h > 0 ? h : 0);
                uint32_t k;
                sCnt2d++;
                sArea2d += (uint64_t)sc;
                if (sPipes[d->pipeline].topo == 0) {
                    for (k = 0; k + 2 < d->count; k += 3) {
                        const Vtx *a = &gsVerts[d->first + k], *b = a + 1, *c = a + 2;
                        double cr = ((double)b->x - a->x) * ((double)c->y - a->y) - ((double)c->x - a->x) * ((double)b->y - a->y);
                        tri += (cr < 0 ? -cr : cr) * 0.5;
                    }
                }
                if (tri > sc) {
                    tri = sc;
                }
                sTri2d[d->target == gpMain ? 0 : 1] += (uint64_t)(tri * SCALE * SCALE);
            }
            if (t2d != 0 && !d->vu && !d->pool) {
                if (t2d == 8) {
                    continue;
                }
                gx2rt_test_nodraw = t2d == 4;
            }
            set_pipe(d->pipeline);
            if (d->vu) {
                gx2rt_uniform((uint32_t)d->uniform);
            }
            gx2rt_params(draw_slot(n));
            gx2rt_textures((uint32_t)d->tex, d->sampler, GX2RT_DATE_COPY, 6, 0, 6);
            gx2rt_blend_color(float_bits(d->blendc));
            if ((t2d & 16) && !d->vu && !d->pool) {
                gx2rt_scissor(d->scissor[0], d->scissor[1], 1, 1);
            } else {
                gx2rt_scissor(d->scissor[0], d->scissor[1], d->scissor[2], d->scissor[3]);
            }
            if (d->pool) {
                gx2rt_draw_pool(d->first, d->count);
            } else {
                gx2rt_draw(d->vu, sPipes[d->pipeline].topo, d->first, (t2d & 64) && !d->vu && d->count > 3 ? 3 : d->count);
            }
        }
    }

    if (markKind >= 0) {
        gx2rt_mark(markKind);
    }
    if (gprof) {
        int k;
        gpAcc[gpPrev] += gx2rt_drain();
        cur = -1;
        if (++gpFrames == 30) {
            printf("gpu prof (us / draws a picture):");
            for (k = 0; k < 15; k++) {
                if (gpCnt[k] != 0 || gpAcc[k] != 0) {
                    printf(" %d:%u/%u", k, (unsigned)(gpAcc[k] / 30), gpCnt[k] / 30);
                }
            }
            printf("\n");
            memset(gpAcc, 0, sizeof gpAcc);
            memset(gpCnt, 0, sizeof gpCnt);
            gpFrames = 0;
        }
    }
    {   /* BT4_GPU_TIME=2 (test only): the GPU waited for before the present instead (its draws without the swap) */
        static int gt2 = -1;
        static uint64_t sum;
        static uint32_t cnt;
        if (gt2 < 0) {
            gt2 = getenv("BT4_GPU_TIME") != NULL && atoi(getenv("BT4_GPU_TIME")) == 2;
        }
        if (gt2) {
            sum += gx2rt_drain();
            cur = -1;
            if (++cnt == 30) {
                printf("gx2 time: the GPU worked %u us a picture after the draws were queued (present not counted); 2D draws %u a picture, scissor area %u kpx a picture, triangles %u kpx into the shown buffer + %u kpx into others\n",
                       (unsigned)(sum / 30), sCnt2d / 30, (unsigned)(sArea2d / 30 / 1000), (unsigned)(sTri2d[0] / 30 / 1000),
                       (unsigned)(sTri2d[1] / 30 / 1000));
                sCnt2d = 0;
                sArea2d = 0;
                sTri2d[0] = sTri2d[1] = 0;
                sum = 0;
                cnt = 0;
            }
        }
    }
    fe_hud_join();
    fe_mark(2);
    /* the shown buffer: the one sceGsSwapDBuff set up for this frame, else the first target */
    best = gGsMainFbp >= 0 ? GsDraw_TargetGet((uint32_t)gGsMainFbp, 0) : -1;
    for (i = 0; best < 0 && i < gsTargetCount; i++) {
        best = i;
    }
    {   /* (log.txt: each change of the picture's shape and resolution, menus 16:9 at 2x, fights 4:3) */
        static int shownAspect, shownScale;
        int aspect = Port_PageAspectMilli();
        if (aspect != shownAspect || scale_milli() != shownScale) {
            shownAspect = aspect;
            shownScale = scale_milli();
            printf("gx2: frame %u: picture %d:1000 wide, scale %d/1000\n", gGsFrame, aspect, shownScale);
        }
        gx2rt_overlay_set(sHudEnd > sHudFirst || sSharpTarget >= 0);
        if ((int)gGsFrame == traceFrame) { /* (the draws done; the present next) */
            extern void wpl_log_sync(void);
            gx2rt_finish();
            printf("gx2 trace: present next (target %d)\n", best);
            wpl_log_sync();
        }
        gx2rt_present(best >= 0 && gsTargets[best].cleared ? best : -1, aspect);
        if ((int)gGsFrame == traceFrame) {
            extern void wpl_log_sync(void);
            gx2rt_finish();
            printf("gx2 trace: present done\n");
            wpl_log_sync();
        }
        gx2rt_overlay_set(0);
    }
    fe_mark(3);
    shot(best);
    trace(best);

    for (i = 0; i < gsTargetCount; i++) {
        gsTargets[i].draws = 0;
    }
    gx2rt_frame_retire(); /* (the set zc_next gives back is the picture before's) */
    zc_next();
    gsVertCount = 0;
    gsVuVertCount = 0;
    gsVuIdxCount = 0;
    gsVuUniCount = 0;
    gsDrawCount = 0;
    gsAnchor = 0;
    gsSkipped = 0;
    gsNative = 0;
    fe_mark(4);
    if (fe_on()) {
        static unsigned pics, draws;
        draws += n;
        if (++pics == 60) {
            fprintf(stderr, "render stats: frame end (us a picture): begin + HUD %u, streams %u, draws %u (%u a picture), present %u, rest %u\n",
                    (unsigned)(sFeNs[0] / 60000), (unsigned)(sFeNs[1] / 60000), (unsigned)(sFeNs[2] / 60000), draws / 60,
                    (unsigned)(sFeNs[3] / 60000), (unsigned)(sFeNs[4] / 60000));
            fprintf(stderr, "render stats: streams (us a picture): vertex arrays %u (%u vertices, %u indices), params %u, uniforms %u (%u)\n",
                    (unsigned)(sStNs[0] / 60000), sStCnt[0] / 60, sStCnt[1] / 60, (unsigned)(sStNs[1] / 60000), (unsigned)(sStNs[2] / 60000), sStCnt[2] / 60);
            memset(sStNs, 0, sizeof sStNs);
            memset(sStCnt, 0, sizeof sStCnt);
            memset(sFeNs, 0, sizeof sFeNs);
            pics = draws = 0;
        }
    }
    Port_HeapProbe(2);
}

static int target_read(int i, uint8_t *rgba) { return gx2rt_read(i, rgba, scale_milli()); }
static void target_copy(int src, int dst) { gx2rt_target_copy(src, dst); }

GsBackend sGx2Backend = {
    "gx2", gx2_init, frame_end, scale_changed, white_tex, tex_create, tex_upload, tex_destroy, tex_slots_left,
    target_ensure, target_drop, target_color, target_aux, target_depth, pipe_get, target_read, target_copy,
};
