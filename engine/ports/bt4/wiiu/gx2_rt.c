/* WiiU-PORT-LAB: the native GX2 layer under BT4's GX2 back end (ports/bt4/wiiu/gs_gx2.c). GPL-3.0.
 * Built WITHOUT the wpl-le pass and hard-float, by devkitPPC's GCC like WUT: every GX2 structure here is the
 * console's own (big-endian), and GX2 takes floats in floating-point registers. See gx2_rt.h.
 *
 * What it owns:
 *  - GX2 and the scan buffers: WUT's WHBGfx (TV + GamePad, double buffered). Not SDL2 as in the PoC: the decomp
 *    links its own SDL3 subset (platform/sdl_headless.c), whose SDL_* names collide with libSDL2's.
 *  - the shaders: BT4's own GLSL compiled offline by CafeGLSL (shaders_gx2.py), loaded from <dir>/<name>.gsh, plus
 *    present.frag (ports/bt4/wiiu/shaders), with one fetch shader per vertex layout;
 *  - the targets: per GS frame buffer an RGBA8 colour, an R8 aux (the GS alpha byte) and a 32-bit float depth with
 *    8-bit stencil, tiled, each also usable as a texture;
 *  - textures: RGBA8, linear-aligned, level 0 only (a mip chain is not kept: see gs_gx2.c);
 *  - the frame's streams (vertices, indices, constants), written by the LE side in the order the GPU reads;
 *  - state: recorded by the calls and applied before each draw (GX2's clears and copies replace the state, which
 *    is then restored from the context and applied again whole).
 *
 * Synchronisation: the GPU draws frame N while the game computes frame N + 1. The present does not wait for the GPU
 * (WHBGfxFinishRender's GX2DrawDone is left out: gx2rt_present). A picture is handed over while the GPU may still
 * draw the one before (BT4_GPU_AHEAD: what this file writes per picture has two copies, used in turn), and
 * gx2rt_frame_retire then waits for that one, before the game gets its vertex arrays back: one picture at most is
 * in flight while the game records the next. Meanwhile a texture the GPU may still read is not overwritten
 * (gx2rt_tex_upload waits) and not freed (its memory is freed after the wait), and targets are freed or resized only after a wait. Waiting at every present cost the
 * game thread the whole of the GPU's time each frame.
 */
#include "gx2_rt.h"

#include <coreinit/core.h>
#include <coreinit/thread.h>
#include <coreinit/cache.h>
#include <coreinit/debug.h>
#include <gx2/clear.h>
#include <gx2/context.h>
#include <gx2/display.h>
#include <gx2/draw.h>
#include <gx2/event.h>
#include <gx2/mem.h>
#include <gx2/registers.h>
#include <gx2/sampler.h>
#include <gx2/shaders.h>
#include <gx2/state.h>
#include <gx2/surface.h>
#include <gx2/swap.h>
#include <gx2/texture.h>
#include <gx2/utils.h>
#include <whb/gfx.h>
#include <proc_ui/procui.h>
#include <malloc.h>
#include <reent.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- problems: counted, each kind logged once (log.txt) -------------------------------------------------- */
static uint32_t sErrors;
static uint32_t sCurFrame;
static void gpu_wait(void); /* (the frame in flight, below) */
#define PRESENT_SLOTS 16
static uint8_t *sPresentBase, *sPresentU; /* (present_params) */
static int sPresentNext;
static uint32_t sTurn; /* (0 or 1: which copy of the streams and of the present's constants this picture uses) */
static void problem(const char *what, ...)
{
    static char seen[32][48];
    static int nseen;
    va_list ap;
    int i;
    sErrors++;
    for (i = 0; i < nseen; i++) {
        if (!strncmp(seen[i], what, sizeof seen[i] - 1)) {
            return;
        }
    }
    if (nseen < 32) {
        snprintf(seen[nseen++], sizeof seen[0], "%s", what);
    }
    printf("gx2: ");
    va_start(ap, what);
    vprintf(what, ap);
    va_end(ap);
    printf("\n");
}
uint32_t gx2rt_errors(void) { return sErrors; }
/* the core GX2 is used from, -1 before gx2rt_init (io_rt.c keeps the sound thread off it) */
static volatile int sGx2Core = -1;
/* An exit or HOME: ProcUI's release callback (park_cb) asks the drawing thread to stop; it stops at its next GX2
   call, not only at the end of a picture (a fight's picture takes ~200 ms on the console, and GX2 called while the
   system and Aroma's plugins release the foreground stopped the console). */
static volatile int sParkReq;
static void park_point(void);
#define PARK_NOW() do { if (sParkReq) park_point(); } while (0)
/* GX2 is the core's it was set up on: a call from another one hands the GPU an empty command buffer at address 0,
   which hangs it for a second ("CP invalid PM4 type 3 opcode"). Said once per place, with who called. */
static int off_core(const char *what, void *by)
{
    static unsigned shown;
    if (sGx2Core < 0 || (int)OSGetCoreId() == sGx2Core) {
        return 0;
    }
    if (shown++ < 16) {
        printf("gx2: %s from core %u, not GX2's %d: called by %08X (submitted %llu)\n", what, (unsigned)OSGetCoreId(), sGx2Core,
               (unsigned)(uintptr_t)by, (unsigned long long)GX2GetLastSubmittedTimeStamp());
    }
    return 1;
}
#define ON_CORE(what) off_core(what, __builtin_return_address(0))
int gx2rt_core(void) { return sGx2Core; }
/* for the watchdog: the GPU's command timestamps (submitted, finished) */
void gx2rt_gpu_stamps(unsigned long long *submitted, unsigned long long *retired)
{
    *submitted = GX2GetLastSubmittedTimeStamp();
    *retired = GX2GetRetiredTimeStamp();
}

/* the last step started, for wiiu_main.c's watchdog (a thread blocked in a Cafe OS call shows no useful PC) */
volatile const char *gx2rt_where = "none";
volatile uint32_t gx2rt_draws;
extern void wpl_fr(uint32_t name, uint32_t a, uint32_t b); /* wiiu_main.c: the flight recorder */
#define WHERE(s) (gx2rt_where = (s))
#define WHERE_FR(s) (gx2rt_where = (s), wpl_fr(0x47583220u, (uint32_t)(uintptr_t)gx2rt_where, sCurFrame))
/* what the next draw has to send (apply) */
static unsigned sDirty;
enum { D_PROG = 1, D_BLEND = 2, D_DEPTH = 4, D_SCISSOR = 8, D_PARAMS = 32, D_UNI = 64,
       D_TEX0 = 128, D_TEX = D_TEX0 * 7 /* a bit for each of the three units */, D_ALL = 1023 };

static void *gpu_alloc(uint32_t align, uint32_t size)
{
    void *p = memalign(align < 64 ? 64 : align, size);
    if (p == NULL) {
        problem("out of memory (%u bytes)", (unsigned)size);
    }
    return p;
}

static uint32_t le32f(float f)
{
    uint32_t u;
    memcpy(&u, &f, 4);
    return __builtin_bswap32(u);
}

/* ---- shaders and programs -------------------------------------------------------------------------------- */
typedef struct Prog {
    GX2VertexShader *vs;
    GX2PixelShader *ps;
    GX2FetchShader fetch;
    int stride;        /* of the vertex buffer, 0: none */
    int uLoc, uSize;   /* vertex stage: block U */
    int pLoc, pSize;   /* pixel stage: block Params */
    int samp[3];       /* locations of the samplers the slots 0..2 feed, -1: none */
} Prog;
static Prog sProg[GX2RT_PROGS];
static GX2VertexShader *sVs[5]; /* gs, vu0, vu4, vu6, fx */
static GX2PixelShader *sPs[8];  /* gs, gsnz, gswb, outline, alphakey, dclut, present */

static void *read_file(const char *path, uint32_t *size)
{
    FILE *f = fopen(path, "rb");
    void *buf = NULL;
    long n;
    if (f == NULL) {
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n > 0 && (buf = malloc((size_t)n)) != NULL && fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf);
        buf = NULL;
    }
    fclose(f);
    if (size) {
        *size = (uint32_t)n;
    }
    return buf;
}

static GX2VertexShader *load_vs(const char *dir, const char *name)
{
    char path[256];
    GX2VertexShader *s = NULL;
    void *file;
    snprintf(path, sizeof path, "%s/%s.vert.gsh", dir, name);
    if ((file = read_file(path, NULL)) != NULL) {
        s = WHBGfxLoadGFDVertexShader(0, file);
        free(file);
    }
    if (s == NULL) {
        problem("vertex shader %s not loaded", path);
    }
    return s;
}

static GX2PixelShader *load_ps(const char *dir, const char *name)
{
    char path[256];
    GX2PixelShader *s = NULL;
    void *file;
    snprintf(path, sizeof path, "%s/%s.frag.gsh", dir, name);
    if ((file = read_file(path, NULL)) != NULL) {
        s = WHBGfxLoadGFDPixelShader(0, file);
        free(file);
    }
    if (s == NULL) {
        problem("pixel shader %s not loaded", path);
    }
    return s;
}

/* The vertex layouts: gs.vert takes gs_draw.h's Vtx (28 bytes: float x y z, u8 r g b a, float s t q); the vertex
   programs take 3 vec4 per vertex (48 bytes), attribute location L at byte 16 L. Little-endian floats: no swap. */
static int make_fetch(Prog *p, int layout)
{
    GX2AttribStream a[4];
    uint32_t n = 0, i, size;
    uint8_t *buf;
    memset(a, 0, sizeof a);
    for (i = 0; layout != 0 && i < p->vs->attribVarCount && n < 4; i++) {
        const GX2AttribVar *v = &p->vs->attribVars[i];
        GX2AttribStream *s = &a[n];
        s->location = v->location;
        s->buffer = 0;
        s->type = GX2_ATTRIB_INDEX_PER_VERTEX;
        s->endianSwap = GX2_ENDIAN_SWAP_NONE;
        if (layout == 1) {
            if (!strcmp(v->name, "inPos")) {
                s->offset = 0, s->format = GX2_ATTRIB_FORMAT_FLOAT_32_32_32, s->mask = 0x00010205;
            } else if (!strcmp(v->name, "inColor")) {
                s->offset = 12, s->format = GX2_ATTRIB_FORMAT_UNORM_8_8_8_8, s->mask = 0x00010203;
            } else if (!strcmp(v->name, "inStq")) {
                s->offset = 16, s->format = GX2_ATTRIB_FORMAT_FLOAT_32_32_32, s->mask = 0x00010205;
            } else {
                problem("gs.vert: unknown attribute %s", v->name);
                return 0;
            }
        } else {
            if (v->location > 2) {
                problem("vertex program attribute %s at location %u", v->name, (unsigned)v->location);
                return 0;
            }
            s->offset = v->location * 16, s->format = GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32, s->mask = 0x00010203;
        }
        n++;
    }
    size = GX2CalcFetchShaderSizeEx(n, GX2_FETCH_SHADER_TESSELLATION_NONE, GX2_TESSELLATION_MODE_DISCRETE);
    if ((buf = gpu_alloc(GX2_SHADER_PROGRAM_ALIGNMENT, size)) == NULL) {
        return 0;
    }
    GX2InitFetchShaderEx(&p->fetch, buf, n, a, GX2_FETCH_SHADER_TESSELLATION_NONE, GX2_TESSELLATION_MODE_DISCRETE);
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER, buf, size);
    p->stride = layout == 1 ? 28 : layout == 2 ? 48 : 0;
    return 1;
}

static int block_loc(const GX2UniformBlock *b, uint32_t n, const char *name, int *size)
{
    uint32_t i;
    for (i = 0; i < n; i++) {
        if (!strcmp(b[i].name, name)) {
            *size = (int)b[i].size;
            return (int)b[i].offset;
        }
    }
    *size = 0;
    return -1;
}

static int sampler_loc(const GX2PixelShader *ps, const char *name)
{
    uint32_t i;
    for (i = 0; name != NULL && i < ps->samplerVarCount; i++) {
        if (!strcmp(ps->samplerVars[i].name, name)) {
            return (int)ps->samplerVars[i].location;
        }
    }
    return -1;
}

static int make_prog(int idx, GX2VertexShader *vs, GX2PixelShader *ps, int layout, const char *s0, const char *s1, const char *s2)
{
    Prog *p = &sProg[idx];
    if (vs == NULL || ps == NULL) {
        return 0;
    }
    p->vs = vs;
    p->ps = ps;
    if (!make_fetch(p, layout)) {
        return 0;
    }
    p->uLoc = block_loc(vs->uniformBlocks, vs->uniformBlockCount, "U", &p->uSize);
    p->pLoc = block_loc(ps->uniformBlocks, ps->uniformBlockCount, "Params", &p->pSize);
    p->samp[0] = sampler_loc(ps, s0);
    p->samp[1] = sampler_loc(ps, s1);
    p->samp[2] = sampler_loc(ps, s2);
    return 1;
}

/* ---- samplers, as gs_gl.c's 16: bit 0 linear, bit 1 clamp s, bit 2 clamp t, bit 3 mipmapped ---------------- */
static GX2Sampler sSamp[16];
static void samplers_init(void)
{
    int i;
    for (i = 0; i < 16; i++) {
        GX2TexXYFilterMode f = (i & 1) ? GX2_TEX_XY_FILTER_MODE_LINEAR : GX2_TEX_XY_FILTER_MODE_POINT;
        GX2InitSampler(&sSamp[i], GX2_TEX_CLAMP_MODE_WRAP, f);
        GX2InitSamplerClamping(&sSamp[i], (i & 2) ? GX2_TEX_CLAMP_MODE_CLAMP : GX2_TEX_CLAMP_MODE_WRAP,
                               (i & 4) ? GX2_TEX_CLAMP_MODE_CLAMP : GX2_TEX_CLAMP_MODE_WRAP, GX2_TEX_CLAMP_MODE_CLAMP);
        GX2InitSamplerXYFilter(&sSamp[i], f, (i & 8) ? GX2_TEX_XY_FILTER_MODE_LINEAR : f, GX2_TEX_ANISO_RATIO_NONE);
    }
}

/* ---- surfaces ------------------------------------------------------------------------------------------- */
static void surface_init(GX2Surface *s, uint32_t w, uint32_t h, GX2SurfaceFormat fmt, GX2SurfaceUse use, GX2TileMode tile)
{
    memset(s, 0, sizeof *s);
    s->dim = GX2_SURFACE_DIM_TEXTURE_2D;
    s->width = w;
    s->height = h;
    s->depth = 1;
    s->mipLevels = 1;
    s->format = fmt;
    s->aa = GX2_AA_MODE1X;
    s->use = use;
    s->tileMode = tile;
    GX2CalcSurfaceSizeAndAlignment(s);
}

/* a texture over a surface that exists (a target's attachment) or with its own image (image == NULL) */
static int texture_init(GX2Texture *t, const GX2Surface *s, uint32_t compMap)
{
    memset(t, 0, sizeof *t);
    t->surface = *s;
    t->surface.use = GX2_SURFACE_USE_TEXTURE;
    t->viewNumMips = 1;
    t->viewNumSlices = 1;
    t->compMap = compMap;
    GX2InitTextureRegs(t);
    return 1;
}
#define COMP_RGBA 0x00010203u
#define COMP_R001 0x00040405u /* R, 0, 0, 1 */

/* Render targets' surfaces come from one block taken at start-up (BT4_TARGET_POOL_MB, 128 by default; 0: none),
   before the heap is cut up. After ~20 minutes of the demo loop the heap had 100-150 MB free but no piece as large as
   a target's surface: the menus draw at 2x (a 2048 x 2048 target: 16 MB colour, 4 MB aux, 32 MB depth), the fights at
   1x, and each change rebuilds every target ("target N: no memory for its attachments" from minute 22 on the console,
   then a crash where a song got no memory). In the block, freed ranges are joined again, so it serves both sizes.
   A surface that does not fit comes from the heap, as before. */
static uint8_t *sPool;
static uint32_t sPoolSize, sPoolUsed, sPoolPeak, sPoolMisses;
static struct { uint32_t at, size; } sPoolFree[64]; /* (free ranges, in address order) */
static int sPoolFreeCount;

static void pool_init(void)
{
    const char *e = getenv("BT4_TARGET_POOL_MB");
    uint32_t mb = e != NULL ? (uint32_t)atoi(e) : 128u;
    if (mb == 0 || (sPool = memalign(0x2000, (size_t)mb << 20)) == NULL) {
        printf("gx2: render targets from the heap (no pool of %u MB)\n", (unsigned)mb);
        return;
    }
    sPoolSize = mb << 20;
    sPoolFree[0].at = 0;
    sPoolFree[0].size = sPoolSize;
    sPoolFreeCount = 1;
    printf("gx2: render targets from a pool of %u MB at %p\n", (unsigned)mb, (void *)sPool);
}

static int in_pool(const void *p)
{
    return sPool != NULL && (const uint8_t *)p >= sPool && (const uint8_t *)p < sPool + sPoolSize;
}

static void *target_alloc(uint32_t align, uint32_t size)
{
    int k;
    size = (size + 255u) & ~255u;
    for (k = 0; k < sPoolFreeCount; k++) {
        uint32_t at = sPoolFree[k].at, end = at + sPoolFree[k].size;
        uint32_t start = (uint32_t)((((uintptr_t)sPool + at + align - 1) & ~(uintptr_t)(align - 1)) - (uintptr_t)sPool);
        if (start + size > end) {
            continue;
        }
        if (start + size < end && sPoolFreeCount < (int)(sizeof sPoolFree / sizeof sPoolFree[0])) { /* (the rest stays free) */
            memmove(&sPoolFree[k + 1], &sPoolFree[k], (size_t)(sPoolFreeCount - k) * sizeof sPoolFree[0]);
            sPoolFreeCount++;
            sPoolFree[k + 1].at = start + size;
            sPoolFree[k + 1].size = end - (start + size);
        } else if (start + size < end) {
            continue; /* (no room to note the rest: another range) */
        }
        if (start > at) { /* (the alignment gap stays free) */
            sPoolFree[k].size = start - at;
        } else {
            memmove(&sPoolFree[k], &sPoolFree[k + 1], (size_t)(sPoolFreeCount - k - 1) * sizeof sPoolFree[0]);
            sPoolFreeCount--;
        }
        sPoolUsed += size;
        if (sPoolUsed > sPoolPeak) {
            sPoolPeak = sPoolUsed;
            printf("gx2: render target pool: %u KB in use at most so far\n", (unsigned)(sPoolPeak >> 10));
        }
        return sPool + start;
    }
    if (sPool != NULL && sPoolMisses++ < 20) {
        printf("gx2: render target pool: no room for %u KB (%u KB in use), from the heap\n", (unsigned)(size >> 10), (unsigned)(sPoolUsed >> 10));
    }
    return gpu_alloc(align, size);
}

static void target_release(void *p, uint32_t size)
{
    uint32_t at;
    int k;
    if (p == NULL) {
        return;
    }
    if (!in_pool(p)) {
        free(p);
        return;
    }
    size = (size + 255u) & ~255u;
    at = (uint32_t)((uint8_t *)p - sPool);
    sPoolUsed -= size;
    for (k = 0; k < sPoolFreeCount && sPoolFree[k].at < at; k++) {
    }
    if (k > 0 && sPoolFree[k - 1].at + sPoolFree[k - 1].size == at) { /* (joins the range before) */
        sPoolFree[k - 1].size += size;
        if (k < sPoolFreeCount && at + size == sPoolFree[k].at) {
            sPoolFree[k - 1].size += sPoolFree[k].size;
            memmove(&sPoolFree[k], &sPoolFree[k + 1], (size_t)(sPoolFreeCount - k - 1) * sizeof sPoolFree[0]);
            sPoolFreeCount--;
        }
        return;
    }
    if (k < sPoolFreeCount && at + size == sPoolFree[k].at) { /* (joins the range after) */
        sPoolFree[k].at = at;
        sPoolFree[k].size += size;
        return;
    }
    if (sPoolFreeCount == (int)(sizeof sPoolFree / sizeof sPoolFree[0])) {
        printf("gx2: render target pool: too many free ranges; %u KB lost to it\n", (unsigned)(size >> 10));
        return;
    }
    memmove(&sPoolFree[k + 1], &sPoolFree[k], (size_t)(sPoolFreeCount - k) * sizeof sPoolFree[0]);
    sPoolFreeCount++;
    sPoolFree[k].at = at;
    sPoolFree[k].size = size;
}

static int sFromPool;

static int colour_init(GX2ColorBuffer *cb, GX2Texture *tex, uint32_t w, uint32_t h, GX2SurfaceFormat fmt, uint32_t comp)
{
    memset(cb, 0, sizeof *cb);
    surface_init(&cb->surface, w, h, fmt, (GX2SurfaceUse)(GX2_SURFACE_USE_TEXTURE | GX2_SURFACE_USE_COLOR_BUFFER),
                 GX2_TILE_MODE_DEFAULT);
    cb->viewNumSlices = 1;
    GX2InitColorBufferRegs(cb);
    if ((cb->surface.image = sFromPool ? target_alloc(cb->surface.alignment, cb->surface.imageSize)
                                        : gpu_alloc(cb->surface.alignment, cb->surface.imageSize)) == NULL) {
        return 0;
    }
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU, cb->surface.image, cb->surface.imageSize);
    texture_init(tex, &cb->surface, comp);
    return 1;
}

typedef struct Target {
    int live;
    GX2ColorBuffer col, aux;
    GX2DepthBuffer dep;
    GX2Texture colTex, auxTex, depTex;
    int mem1;            /* BT4_MAIN_MEM1: col and aux are in MEM1 now, their own images kept at m2col, m2aux */
    void *m2col, *m2aux;
    void *m2dep;         /* BT4_DEPTH_MEM1: the depth is in MEM1 too, its own image kept here (NULL: it is not) */
} Target;
static void mem1_drop(Target *t);
static Target sTgt[GX2RT_MAX_TARGETS];
static int sTgW = 1024, sTgH = 1024;
/* The rows of a target that have memory. The game draws in the top 448 of the 1024 rows of GS memory a target stands
   for (the console, story fights and the title: no scissor went lower), so a surface is made 512 rows tall (times the
   scale; BT4_TARGET_ROWS, 1024: as before) and half the memory is enough: at 1.25x two targets fit in MEM1 again.
   The textures over it keep saying 1024 rows (rows_view): a 2D-tiled address does not depend on the height, so every
   shader's coordinates stay as they are; the viewport stays too, and the scissor keeps draws inside the memory. */
static int sTgRows = 1024;

static int rows_of(int h)
{
    static int rows = -1;
    GX2Surface whole, part;
    int n;
    if (rows < 0) {
        const char *e = getenv("BT4_TARGET_ROWS");
        rows = e != NULL ? atoi(e) : 512;
        rows = rows < 448 || rows > 1024 ? 1024 : rows;
    }
    n = (h * rows / 1024 + 63) & ~63;
    if (n >= h) {
        return h;
    }
    surface_init(&whole, sTgW, h, GX2_SURFACE_FORMAT_UNORM_R8, (GX2SurfaceUse)(GX2_SURFACE_USE_TEXTURE | GX2_SURFACE_USE_COLOR_BUFFER), GX2_TILE_MODE_DEFAULT);
    surface_init(&part, sTgW, n, GX2_SURFACE_FORMAT_UNORM_R8, (GX2SurfaceUse)(GX2_SURFACE_USE_TEXTURE | GX2_SURFACE_USE_COLOR_BUFFER), GX2_TILE_MODE_DEFAULT);
    if (whole.tileMode != part.tileMode || whole.pitch != part.pitch) { /* (laid out differently: the whole surface) */
        printf("gx2: targets of %d rows are laid out differently from %d: whole ones\n", n, h);
        return h;
    }
    return n;
}

static void rows_view(GX2Texture *t)
{
    if (sTgRows != sTgH) {
        t->surface.height = (uint32_t)sTgH;
        GX2InitTextureRegs(t);
    }
}
static GX2ColorBuffer sCopy[2]; /* the DATE copy and the aux copy of the alpha bytes (R8) */
static GX2Texture sCopyTex[2];
static int sCopiesLive;

static void copies_free(void)
{
    int k;
    for (k = 0; k < 2 && sCopiesLive; k++) {
        target_release(sCopy[k].surface.image, sCopy[k].surface.imageSize);
    }
    sCopiesLive = 0;
}

static void copies_make(void)
{
    gpu_wait();
    copies_free();
    sFromPool = 1; /* (target-sized too: from the pool) */
    sCopiesLive = colour_init(&sCopy[0], &sCopyTex[0], sTgW, sTgRows, GX2_SURFACE_FORMAT_UNORM_R8, COMP_R001) &&
                  colour_init(&sCopy[1], &sCopyTex[1], sTgW, sTgRows, GX2_SURFACE_FORMAT_UNORM_R8, COMP_R001);
    sFromPool = 0;
    if (sCopiesLive) {
        rows_view(&sCopyTex[0]);
        rows_view(&sCopyTex[1]);
    }
}

/* ---- the frame in flight -------------------------------------------------------------------------------- */
static int sInFlight;                          /* a presented frame the GPU may still be drawing */
static uint32_t sTexFrame[GX2RT_MAX_TEX + 1];  /* the frame (sCurFrame) a texture was last bound in */
static struct { void *p; uint32_t frame; } sLater[512]; /* memory to free once the GPU is done with that frame */
static uint32_t sDoneFrame;                    /* the newest frame the GPU is known to be done with */
static int sRecording;                         /* between gx2rt_frame_begin and the present: sCurFrame is not handed over yet */
static OSTime sStamp[2];                       /* the GPU's time stamp of the last picture's draws and of the one before's */
static int sLaterCount;

/* BT4_GPU_STATS=1: every 30 pictures, the render thread's time waiting for the GPU at the start of a picture (the
   picture before's GX2DrawDone) and in the swap and flush, in microseconds a picture */
static uint64_t sGsWaitUs, sGsSwapUs, sGsFrameUs, sGsFlipUs, sGsPresUs;
static uint32_t sGsN;
static OSTime sGsLast;
static int gpu_stats_on(void)
{
    static int on = -1;
    if (on < 0) {
        on = getenv("BT4_GPU_STATS") != NULL && atoi(getenv("BT4_GPU_STATS")) != 0;
    }
    return on;
}

/* what waited for frames up to `frame`: the GPU is done with them */
static void frames_done(uint32_t frame)
{
    int k, n = 0;
    if (frame > sDoneFrame) {
        sDoneFrame = frame;
    }
    for (k = 0; k < sLaterCount; k++) {
        if (sLater[k].frame <= sDoneFrame) {
            free(sLater[k].p);
        } else {
            sLater[n++] = sLater[k];
        }
    }
    sLaterCount = n;
}

/* BT4_GPU_MARKS=1: the GPU writes its own clock as it finishes each run of draws of one kind (gx2rt_mark), without
   being waited for; every 60 pictures the time by kind, in microseconds a picture. A mark's time is from the mark
   before it to its own. gs_gx2.c names the kinds 0-13; 14 TV, 15 GamePad, 16 swap, 17 what lies before the first draw,
   18 the picture onto a screen, 19 the game's own HUD over it (14 and 15 are then the rest of each screen) */
extern void GX2SampleBottomGPUCycle(uint64_t *at);
extern OSTime GX2GPUTimeToCPUTime(uint64_t cycles);
#define MARKS 1024
static uint64_t sMark[2][MARKS] __attribute__((aligned(64)));
static uint8_t sMarkKind[2][MARKS];
static char (*sMarkNote[2])[96]; /* BT4_GPU_MARKS=2: what each run was; one picture in 120 told run by run */
static uint32_t sMarkN[2], sMarkPic, sMarkLost, sMarkWait;
int gx2rt_marks_on(void)
{
    static int on = -1;
    if (on < 0) {
        on = getenv("BT4_GPU_MARKS") != NULL ? atoi(getenv("BT4_GPU_MARKS")) : 0;
        if (on == 2 && ((sMarkNote[0] = calloc(MARKS, 96)) == NULL || (sMarkNote[1] = calloc(MARKS, 96)) == NULL)) {
            on = 1;
        }
    }
    return on;
}
void gx2rt_mark(int kind)
{
    uint32_t n = sMarkN[sMarkPic];
    if (!gx2rt_marks_on()) {
        return;
    }
    if (n >= MARKS) {
        sMarkLost++;
        return;
    }
    sMarkKind[sMarkPic][n] = (uint8_t)kind;
    sMarkN[sMarkPic] = n + 1;
    GX2SampleBottomGPUCycle(&sMark[sMarkPic][n]);
}
void gx2rt_mark_note(const char *what) /* (of the run the next mark ends) */
{
    if (sMarkN[sMarkPic] < MARKS) {
        snprintf(sMarkNote[sMarkPic][sMarkN[sMarkPic]], 96, "%s", what);
    }
}
/* (after gx2rt_frame_retire's wait: the picture before the one just handed over is done, its swap may not be) */
static void marks_take(void)
{
    static uint64_t us[20], waitUs;
    static uint32_t cnt[20], pics, bad;
    static OSTime last;
    uint32_t pic = sMarkPic ^ 1, k;
    if (!gx2rt_marks_on()) {
        return;
    }
    DCInvalidateRange(sMark[pic], sizeof sMark[pic]);
    for (k = 0; k < sMarkN[pic]; k++) {
        OSTime t = GX2GPUTimeToCPUTime(sMark[pic][k]);
        int64_t d = last != 0 ? (int64_t)OSTicksToMicroseconds(t - last) : 0;
        if (d < 0 || d > 1000000) {
            if (bad++ < 4) {
                printf("gpu marks: mark %u of kind %u reads %016llX\n", (unsigned)k, sMarkKind[pic][k], (unsigned long long)sMark[pic][k]);
            }
            d = 0;
        }
        if (sMarkNote[0] != NULL) {
            static uint32_t told;
            told += k == 0;
            if (told % 120 == 60 && d >= 100) {
                printf("gpu run: kind %u %u us %s\n", sMarkKind[pic][k], (unsigned)d, sMarkNote[pic][k]);
            }
            sMarkNote[pic][k][0] = 0;
        }
        us[sMarkKind[pic][k]] += (uint64_t)d;
        cnt[sMarkKind[pic][k]]++;
        last = t;
    }
    waitUs += sMarkWait;
    sMarkWait = 0;
    if (++pics == 60) {
        printf("gpu marks (us/runs a picture), waited for the GPU %u:", (unsigned)(waitUs / 60));
        for (k = 0; k < 20; k++) {
            if (cnt[k] != 0) {
                printf(" %u:%u/%u", (unsigned)k, (unsigned)(us[k] / 60), (unsigned)((cnt[k] + 30) / 60));
            }
        }
        printf("; lost %u, bad %u\n", (unsigned)sMarkLost, (unsigned)bad);
        memset(us, 0, sizeof us);
        memset(cnt, 0, sizeof cnt);
        waitUs = 0;
        pics = 0;
    }
    memset(sMark[pic], 0, sizeof sMark[pic]);
    DCFlushRange(sMark[pic], sizeof sMark[pic]);
    sMarkN[pic] = 0;
    sMarkPic = pic;
}

static void wait_count(OSTime t0)
{
    uint32_t us = (uint32_t)OSTicksToMicroseconds(OSGetTime() - t0);
    sGsWaitUs += us;
    sMarkWait += us;
    if (us > 100000) { /* (the console: a GPU that does not finish shows here) */
        static unsigned shown;
        if (shown++ < 20) {
            printf("gx2: the GPU took %u ms to finish frame %u (submitted %llu, retired %llu)\n", (unsigned)(us / 1000),
                   (unsigned)sCurFrame, (unsigned long long)GX2GetLastSubmittedTimeStamp(),
                   (unsigned long long)GX2GetRetiredTimeStamp());
        }
    }
}

/* everything handed over, the swap too */
static void gpu_wait(void)
{
    ON_CORE("gpu_wait");
    if (sInFlight) {
        OSTime t0 = OSGetTime();
        GX2DrawDone();
        sInFlight = 0;
        wait_count(t0);
    }
    frames_done(sCurFrame - (sRecording ? 1u : 0u));
}

/* BT4_GPU_AHEAD (on unless =0; 2: checked): a picture's draws are handed over while the GPU may still be at the
   picture before's. Before, GX2DrawDone stood at the start of every frame end: 3 to 9 ms a picture of the render
   thread in a story fight, with the scan-buffer swap in it, and the GPU without work until the draws were recorded. */
static int gpu_ahead(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("BT4_GPU_AHEAD");
        on = e == NULL ? 1 : atoi(e);
    }
    return on;
}

/* frees memory now if the GPU cannot be using it (last used in `frame`), after that frame otherwise */
static void free_after_gpu(void *p, uint32_t frame)
{
    if (p == NULL) {
        return;
    }
    if (frame > sDoneFrame && sLaterCount == (int)(sizeof sLater / sizeof sLater[0])) {
        GX2DrawDone();
        sInFlight = 0;
        frames_done(sCurFrame);
        sDoneFrame = sCurFrame - (sRecording ? 1u : 0u);
    } else if (frame > sDoneFrame) {
        sLater[sLaterCount].p = p;
        sLater[sLaterCount++].frame = frame;
        return;
    }
    free(p);
}

void gx2rt_target_free(int i)
{
    ON_CORE("target_free");
    Target *t = &sTgt[i];
    if (i < 0 || i >= GX2RT_MAX_TARGETS || !t->live) {
        return;
    }
    gpu_wait(); /* (rare: a target evicted or the size changed) */
    mem1_drop(t);
    target_release(t->col.surface.image, t->col.surface.imageSize);
    target_release(t->aux.surface.image, t->aux.surface.imageSize);
    target_release(t->dep.surface.image, t->dep.surface.imageSize);
    memset(t, 0, sizeof *t);
}

/* WiiU-PORT-LAB: BT4_DEPTH_VIEW (on unless =0): the texture over a target's depth keeps the surface's depth-buffer
   use, so GX2InitTextureRegs describes the depth unit's tiling. texture_init marks every view a plain texture: read
   that way the depth came out scrambled in a regular brick pattern, and the fog made from it (dclut.frag) laid that
   pattern over the whole picture (the user's "wavy filter", worst on hazy stages). */
static int depth_tiled_view(void)
{
    static int on = -1;
    if (on < 0) {
        on = getenv("BT4_DEPTH_VIEW") == NULL || atoi(getenv("BT4_DEPTH_VIEW")) != 0;
    }
    return on;
}

int gx2rt_target_create(int i)
{
    ON_CORE("target_create");
    PARK_NOW();
    WHERE("target_create");
    Target *t;
    if (i < 0 || i >= GX2RT_MAX_TARGETS) {
        problem("target %d out of range", i);
        return 0;
    }
    gx2rt_target_free(i);
    t = &sTgt[i];
    sFromPool = 1;
    if (!colour_init(&t->col, &t->colTex, sTgW, sTgRows, GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8, COMP_RGBA) ||
        !colour_init(&t->aux, &t->auxTex, sTgW, sTgRows, GX2_SURFACE_FORMAT_UNORM_R8, COMP_R001)) {
        sFromPool = 0;
        target_release(t->col.surface.image, t->col.surface.imageSize);
        target_release(t->aux.surface.image, t->aux.surface.imageSize);
        memset(t, 0, sizeof *t);
        return 0;
    }
    sFromPool = 0;
    memset(&t->dep, 0, sizeof t->dep);
    surface_init(&t->dep.surface, sTgW, sTgRows, GX2_SURFACE_FORMAT_FLOAT_X8_X24,
                 (GX2SurfaceUse)(GX2_SURFACE_USE_DEPTH_BUFFER | GX2_SURFACE_USE_TEXTURE), GX2_TILE_MODE_DEFAULT);
    t->dep.viewNumSlices = 1;
    t->dep.depthClear = 0.0f;
    GX2InitDepthBufferRegs(&t->dep);
    if ((t->dep.surface.image = target_alloc(t->dep.surface.alignment, t->dep.surface.imageSize)) == NULL) {
        target_release(t->col.surface.image, t->col.surface.imageSize);
        target_release(t->aux.surface.image, t->aux.surface.imageSize);
        memset(t, 0, sizeof *t);
        return 0;
    }
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU, t->dep.surface.image, t->dep.surface.imageSize);
    texture_init(&t->depTex, &t->dep.surface, COMP_R001);
    if (depth_tiled_view()) {
        t->depTex.surface.use = (GX2SurfaceUse)(GX2_SURFACE_USE_DEPTH_BUFFER | GX2_SURFACE_USE_TEXTURE);
        GX2InitTextureRegs(&t->depTex);
    }
    rows_view(&t->colTex);
    rows_view(&t->auxTex);
    rows_view(&t->depTex);
    t->live = 1;
    return 1;
}

void gx2rt_targets_resize(int w, int h)
{
    sTgW = w;
    sTgH = h;
    sTgRows = rows_of(h);
    copies_make();
}

/* ---- textures -------------------------------------------------------------------------------------------- */
static GX2Texture *sTex[GX2RT_MAX_TEX + 1];
static int sTexUsed;
static GX2Texture sWhite;
static GX2Texture sFb[2];

/* WiiU-PORT-LAB: a new texture's image zeroed with dcbz (each line zeroed in the cache, not first read from memory):
   the memset of new textures was ~2 % of the render thread in the heavy demo's drawn lists. The same zeros; the
   upload's GX2Invalidate writes the whole image back before the GPU reads it, as before. */
static void zero_fresh(void *p, uint32_t n)
{
    uintptr_t a = (uintptr_t)p, e = a + n, l = (a + 31u) & ~(uintptr_t)31u;
    if (n < 64 || a < 0x10000000u || e > 0x50000000u) { /* (cacheable MEM2 only: dcbz faults elsewhere) */
        memset(p, 0, n);
        return;
    }
    memset(p, 0, l - a);
    for (; l + 32u <= e; l += 32u) {
        __asm__ volatile("dcbz 0,%0" ::"r"(l) : "memory");
    }
    memset((void *)l, 0, e - l);
}

static int linear_texture(GX2Texture *t, uint32_t w, uint32_t h)
{
    GX2Surface s;
    surface_init(&s, w, h, GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8, GX2_SURFACE_USE_TEXTURE, GX2_TILE_MODE_LINEAR_ALIGNED);
    texture_init(t, &s, COMP_RGBA);
    if ((t->surface.image = gpu_alloc(t->surface.alignment, t->surface.imageSize)) == NULL) {
        return 0;
    }
    zero_fresh(t->surface.image, t->surface.imageSize);
    return 1;
}

static void linear_fill(GX2Texture *t, uint32_t w, uint32_t h, const void *rgba)
{
    uint32_t y;
    for (y = 0; y < h && y < t->surface.height; y++) {
        memcpy((uint8_t *)t->surface.image + (size_t)y * t->surface.pitch * 4, (const uint8_t *)rgba + (size_t)y * w * 4,
               (size_t)(w < t->surface.width ? w : t->surface.width) * 4);
    }
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, t->surface.image, t->surface.imageSize);
}

uint32_t gx2rt_tex_create(uint32_t w, uint32_t h)
{
    ON_CORE("tex_create");
    PARK_NOW();
    WHERE("tex_create");
    uint32_t i;
    GX2Texture *t;
    if (w == 0 || h == 0 || w > 8192 || h > 8192) {
        problem("texture size %ux%u refused", (unsigned)w, (unsigned)h);
        return 0;
    }
    {   /* (test) BT4_TEX_FAIL=n: from the 2000th on, no memory for every n-th texture */
        static int nth = -1;
        static unsigned made;
        if (nth < 0) {
            nth = getenv("BT4_TEX_FAIL") != NULL ? atoi(getenv("BT4_TEX_FAIL")) : 0;
        }
        if (nth > 0 && ++made > 2000 && made % (unsigned)nth == 0) {
            problem("out of memory (BT4_TEX_FAIL)");
            return 0;
        }
    }
    for (i = 1; i <= GX2RT_MAX_TEX && sTex[i] != NULL; i++) {
    }
    if (i > GX2RT_MAX_TEX || (t = malloc(sizeof *t)) == NULL) {
        problem("no texture slot left");
        return 0;
    }
    if (!linear_texture(t, w, h)) {
        free(t);
        return 0;
    }
    sTex[i] = t;
    sDirty |= D_TEX;
    sTexUsed++;
    return i;
}

int gx2rt_tex_upload(uint32_t tex, uint32_t w, uint32_t h, const void *rgba)
{
    ON_CORE("tex_upload");
    PARK_NOW();
    if (tex == 0 || tex > GX2RT_MAX_TEX || sTex[tex] == NULL) {
        return 0;
    }
    if (sInFlight && sTexFrame[tex] > sDoneFrame) {
        gpu_wait(); /* new contents for a texture the frame in flight reads (menus' previews, a movie) */
    }
    linear_fill(sTex[tex], w, h, rgba);
    return 1;
}

void gx2rt_tex_free(uint32_t tex)
{
    ON_CORE("tex_free");
    if (tex == 0 || tex > GX2RT_MAX_TEX || sTex[tex] == NULL) {
        return;
    }
    free_after_gpu(sTex[tex]->surface.image, sTexFrame[tex]);
    free(sTex[tex]); /* (the GPU has the texture's registers in its commands; only the image is read) */
    sTex[tex] = NULL;
    sDirty |= D_TEX;
    sTexFrame[tex] = 0;
    sTexUsed--;
}

int gx2rt_tex_slots_left(void) { return GX2RT_MAX_TEX - sTexUsed; }

static GX2Texture *texture_of(uint32_t h)
{
    uint32_t kind = h & 3, i = (h >> 2) & 0xFFFF;
    if (h >= 1 && h <= GX2RT_MAX_TEX) {
        return sTex[h] != NULL ? sTex[h] : &sWhite;
    }
    if ((h & 0xF0000000u) == 0x40000000u && i < GX2RT_MAX_TARGETS && sTgt[i].live) {
        return kind == 0 ? &sTgt[i].colTex : kind == 1 ? &sTgt[i].auxTex : &sTgt[i].depTex;
    }
    if ((h == GX2RT_DATE_COPY || h == GX2RT_AUX_COPY) && sCopiesLive) {
        return &sCopyTex[h & 1];
    }
    if ((h & 0xF0000000u) == 0x60000000u && (h & 1) == (h & 0xF) && sFb[h & 1].surface.image != NULL) {
        return &sFb[h & 1];
    }
    if (h != 0 && h != GX2RT_WHITE) {
        problem("unknown texture handle %08X", (unsigned)h);
    }
    return &sWhite;
}

/* BT4_HEAP_CHECK=1 (test only): the C library's free lists (newlib's malloc: __malloc_av_, 128 bins of fd / bk
   pointers, a chunk's fd at +8 and bk at +12) walked at marked points, every pointer checked before it is followed.
   The first bad one is reported with the point that found it, and checking stops: nothing faults here. Returns 0
   when the heap is damaged (the watchdog then leaves out its mallinfo, which would fault). */
extern void *__malloc_av_[];
extern void __malloc_lock(struct _reent *r);
extern void __malloc_unlock(struct _reent *r);
static volatile int sHeapBad;
static int heap_ptr_ok(uintptr_t p)
{
    return p >= 0x10000000u && p < 0x50000000u && (p & 7u) == 0;
}
int __attribute__((noinline)) Port_HeapProbe(int where)
{
    static int on = -1;
    int i, ok = 1;
    if (on < 0) {
        on = getenv("BT4_HEAP_CHECK") != NULL && atoi(getenv("BT4_HEAP_CHECK")) != 0;
    }
    if (sHeapBad) {
        return 0;
    }
    if (!on) {
        return 1;
    }
    __malloc_lock(_REENT);
    for (i = 1; i < 128; i++) { /* (each bin both ways: mallinfo follows bk, malloc fd) */
        int dir;
        for (dir = 0; dir < 2; dir++) {
            uintptr_t bin = (uintptr_t)&__malloc_av_[2 * i + 2] - 8u, prev = bin, p; /* (newlib: bin_at(i) = &av_[2i + 2] - 8) */
            uint32_t off = dir == 0 ? 8u : 12u;
            unsigned steps = 0;
            p = *(const uintptr_t *)(bin + off);
            while (p != bin && steps++ < 200000u) {
                if (!heap_ptr_ok(p)) {
                    ok = 0;
                    break;
                }
                prev = p;
                p = *(const uintptr_t *)(p + off);
            }
            if (!ok) {
                sHeapBad = 1;
                __malloc_unlock(_REENT);
                printf("gx2: HEAP DAMAGED, found at point %d: bin %d, chunk %08X has %s %08X (size word %08X, words after the link %08X %08X %08X %08X)\n",
                       where, i, (unsigned)prev, dir == 0 ? "fd" : "bk", (unsigned)p,
                       prev != bin ? (unsigned)*(const uint32_t *)(prev + 4u) : 0u,
                       prev != bin ? (unsigned)*(const uint32_t *)(prev + 16u) : 0u, prev != bin ? (unsigned)*(const uint32_t *)(prev + 20u) : 0u,
                       prev != bin ? (unsigned)*(const uint32_t *)(prev + 24u) : 0u, prev != bin ? (unsigned)*(const uint32_t *)(prev + 28u) : 0u);
                fflush(stdout);
                return 0;
            }
        }
    }
    __malloc_unlock(_REENT);
    return 1;
}

void gx2rt_frame_begin(void)
{
    ON_CORE("frame_begin");
    Port_HeapProbe(1);
    PARK_NOW();
    WHERE_FR("frame_begin");
    if (!gpu_ahead()) {
        gpu_wait();
    }
    sTurn ^= 1;
    sPresentNext = 0;
    sCurFrame++;
    sRecording = 1;
}

/* ---- the frame's streams --------------------------------------------------------------------------------- */
static uint8_t *sStream[GX2RT_STREAMS];                /* what this picture's draws read */
static uint32_t sStreamLen[GX2RT_STREAMS];
static uint8_t *sOwn[2][GX2RT_STREAMS];                /* this file's buffers, a picture one, the next the other (sTurn) */
static uint32_t sOwnCap[2][GX2RT_STREAMS];

static void stream_set(int which, void *p)
{
    sStream[which] = p;
    sDirty |= D_PARAMS | D_UNI;
}

void *gx2rt_stream(int which, uint32_t bytes)
{
    if (which < 0 || which >= GX2RT_STREAMS) {
        return NULL;
    }
    if (bytes > sOwnCap[sTurn][which]) {
        uint32_t cap = bytes + bytes / 4 + 4096;
        free(sOwn[sTurn][which]); /* (last used two pictures ago: gx2rt_frame_retire) */
        sOwn[sTurn][which] = gpu_alloc(GX2_UNIFORM_BLOCK_ALIGNMENT, cap);
        sOwnCap[sTurn][which] = sOwn[sTurn][which] != NULL ? cap : 0;
    }
    stream_set(which, sOwn[sTurn][which]);
    return sStream[which];
}

void gx2rt_stream_use(int which, void *p)
{
    if (which >= 0 && which < GX2RT_STREAMS) {
        stream_set(which, p);
    }
}

/* The capture writes the indices little-endian. On the console they are drawn as GX2_INDEX_TYPE_U32_LE, as they are;
   Cemu 2.6 (LatteIndices_decode) maps only U16, U16_LE and U32 to an index type and left U32_LE's unset: its
   draw_execute stopped the emulator with SIGTRAP at the first draw where the stale value was not a valid type (the
   demo fight's frame 91). BT4_GX2_INDEX_SWAP=1 (run-cemu.sh sets it): drawn as GX2_INDEX_TYPE_U32, every index
   swapped at the frame's end (on the console that loop was 4.4 % of the render thread's drawn lists). */
static int index_swap(void)
{
    static int on = -1;
    if (on < 0) {
        on = getenv("BT4_GX2_INDEX_SWAP") != NULL && atoi(getenv("BT4_GX2_INDEX_SWAP")) != 0;
    }
    return on;
}

/* BT4_GPU_AHEAD=2: a sum of what the GPU reads of a picture, when it is handed over and when the GPU is done */
static struct { const uint8_t *p[GX2RT_STREAMS]; uint32_t len[GX2RT_STREAMS], sum; } sGaPic[2];
static uint32_t ga_sum(int turn)
{
    uint32_t sum = 0, k, w;
    for (k = 0; k < GX2RT_STREAMS; k++) {
        const uint32_t *x = (const uint32_t *)sGaPic[turn].p[k];
        for (w = 0; x != NULL && w < sGaPic[turn].len[k] / 4; w++) {
            sum = ((sum << 5) | (sum >> 27)) ^ x[w];
        }
    }
    return sum;
}
static void ga_note(void)
{
    if (gpu_ahead() == 2) {
        memcpy(sGaPic[sTurn].p, sStream, sizeof sStream);
        memcpy(sGaPic[sTurn].len, sStreamLen, sizeof sStreamLen);
        sGaPic[sTurn].sum = ga_sum((int)sTurn);
    }
}

/* after the present: the picture before the one just handed over is waited for (its draws, not its swap); its
   streams and vertex arrays may then be written again */
void gx2rt_frame_retire(void)
{
    if (sStamp[1] != 0 && GX2GetRetiredTimeStamp() < sStamp[1]) {
        OSTime t0 = OSGetTime();
        WHERE_FR("frame_retire");
        GX2WaitTimeStamp(sStamp[1]);
        wait_count(t0);
    }
    if (gpu_ahead() == 2 && sStamp[1] != 0) {
        static uint32_t checked, bad, early;
        early += GX2GetRetiredTimeStamp() < sStamp[1];
        bad += ga_sum((int)(sTurn ^ 1)) != sGaPic[sTurn ^ 1].sum;
        if (++checked % 256 == 0) {
            printf("gx2: pictures handed over ahead: %u checked, %u differed, %u not done after the wait\n", (unsigned)checked,
                   (unsigned)bad, (unsigned)early);
        }
    }
    frames_done(sCurFrame - 1);
    marks_take();
}

void gx2rt_stream_done(int which, uint32_t bytes)
{
    static const GX2InvalidateMode kMode[GX2RT_STREAMS] = {
        GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER,
        GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER,
        (GX2InvalidateMode)(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_UNIFORM_BLOCK),
        (GX2InvalidateMode)(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_UNIFORM_BLOCK)};
    if (which < 0 || which >= GX2RT_STREAMS || sStream[which] == NULL) {
        return;
    }
    sStreamLen[which] = bytes;
    if (which == GX2RT_S_VUIDX && index_swap()) { /* (see index_swap) */
        uint32_t *x = (uint32_t *)sStream[which], k;
        for (k = 0; k < bytes / 4; k++) {
            x[k] = __builtin_bswap32(x[k]);
        }
    }
    if (bytes != 0) {
        GX2Invalidate(kMode[which], sStream[which], bytes);
    }
}

void gx2rt_stream_done_slots(int which, uint32_t count, uint32_t stride, uint32_t used)
{
    static const GX2InvalidateMode kMode[GX2RT_STREAMS] = {
        GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER, GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER, GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER,
        GX2_INVALIDATE_MODE_UNIFORM_BLOCK, GX2_INVALIDATE_MODE_UNIFORM_BLOCK};
    uint32_t k;
    if (which < 0 || which >= GX2RT_STREAMS || sStream[which] == NULL || which == GX2RT_S_VUIDX) {
        return;
    }
    sStreamLen[which] = count * stride;
    if (count == 0) {
        return;
    }
    for (k = 0; k < count; k++) { /* (the slots' written bytes only: GX2Invalidate's CPU mode flushed every line) */
        DCFlushRangeNoSync(sStream[which] + k * stride, used);
    }
    __asm__ volatile("sync" ::: "memory");
    GX2Invalidate(kMode[which], sStream[which], count * stride); /* (the GPU's caches only) */
}

/* for gs_gx2.c's work on core 0 (BT4_FE_CORE0): the written bytes out of the core's cache (no GX2 call: any core) ... */
void gx2rt_flush_slots(const void *p, uint32_t count, uint32_t stride, uint32_t used)
{
    uint32_t k;
    for (k = 0; k < count; k++) {
        DCFlushRangeNoSync((const uint8_t *)p + k * stride, used);
    }
    __asm__ volatile("sync" ::: "memory");
}
void gx2rt_flush_range(const void *p, uint32_t bytes)
{
    if (bytes != 0) {
        DCFlushRange((void *)(uintptr_t)p, bytes);
    }
}
/* ... and then, on the render thread, the stream's length and the GPU's caches */
void gx2rt_stream_gpu(int which, uint32_t bytes)
{
    ON_CORE("stream_gpu");
    sStreamLen[which] = bytes;
    if (bytes != 0) {
        GX2Invalidate(which == GX2RT_S_PARAMS || which == GX2RT_S_U ? GX2_INVALIDATE_MODE_UNIFORM_BLOCK : GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER,
                      sStream[which], bytes);
    }
    sDirty |= D_PARAMS;
}

void gx2rt_claim(void *p, uint32_t bytes)
{
    uintptr_t a = (uintptr_t)p, e = a + bytes;
    if ((a & 31) != 0 || (bytes & 31) != 0 || a < 0x10000000u || e > 0x50000000u) {
        return;
    }
    for (; a < e; a += 32) {
        __asm__ volatile("dcbz 0,%0" ::"r"(a) : "memory");
    }
}

/* ---- state: recorded, applied before a draw -------------------------------------------------------------- */
static GX2ContextState *sCtx;
static int sCur = -1;              /* bound target */
static struct {
    int prog;
    uint32_t bkey, wmask;
    int ztst, zwrite, shadow, fx, native; /* native: an effect's fixed state (gx2rt_native) instead of the key */
    float blendc;
    int sc[4];
    uint32_t tex[3];
    int samp[3];
    uint32_t params, uni;
    int haveParams, haveUni;
} sWant;
/* the HUD drawn over the TV or GamePad picture at its own resolution (gx2rt_present, gx2rt_overlay) */
static int sOverlay, sOvW, sOvH;
static float sOvX, sOvY, sOvPW, sOvPH; /* the picture's rectangle on the screen's buffer (overlay_on) */
/* (not a function pointer: one stored by gs_gx2.c, built through wpl-le, sat in memory byte-swapped for this native
   code, which jumped to a heap address through it, "Core1 invalid instruction fetch" in present_to. A flag set by a
   call, and a direct call back) */
static int sOverlayWant;
extern void gs_hud_overlay(void); /* gs_gx2.c */
void gx2rt_overlay_set(int on) { sOverlayWant = on; }
/* BT4_GX2_MEMO (on unless =0): a texture unit, a constants slot or a uniform slot that is already set is not sent
   again (blend, depth and scissor never were): most draws differ from the one before only in one of them. What is
   behind a handle can change only with a texture made or freed, a target moved or a stream turned, which mark all
   of it. =2: what is left out is compared with what was sent last. */
static struct { const void *tex[3], *image[3], *samp[3], *params, *uni; } sSent;
static int memo_mode(void)
{
    static int mode = -1;
    if (mode < 0) {
        mode = getenv("BT4_GX2_MEMO") != NULL ? atoi(getenv("BT4_GX2_MEMO")) : 1;
    }
    return mode;
}

static void restore(void)
{
    GX2SetContextState(sCtx);
    GX2SetShaderMode(GX2_SHADER_MODE_UNIFORM_BLOCK);
    GX2SetRasterizerClipControlEx(TRUE, FALSE, TRUE); /* Vulkan's clip space: z in 0..w, not clipped (depth clamp) */
    GX2SetCullOnlyControl(GX2_FRONT_FACE_CCW, FALSE, FALSE);
    GX2SetPointSize(1.0f, 1.0f);
    GX2SetLineWidth(1.0f);
    GX2SetAlphaTest(FALSE, GX2_COMPARE_FUNC_ALWAYS, 0.0f);
    if (sCur >= 0 && sTgt[sCur].live) {
        GX2SetColorBuffer(&sTgt[sCur].col, GX2_RENDER_TARGET_0);
        GX2SetColorBuffer(&sTgt[sCur].aux, GX2_RENDER_TARGET_1);
        GX2SetDepthBuffer(&sTgt[sCur].dep);
        GX2SetViewport(0.0f, 0.0f, (float)sTgW, (float)sTgH, 0.0f, 1.0f);
    }
    sDirty = D_ALL;
}

/* what the GPU wrote into the bound target is read as a texture from here on (Latte's colour and texture caches
   are separate) */
static void target_done(int i)
{
    if (i < 0 || i >= GX2RT_MAX_TARGETS || !sTgt[i].live) {
        return;
    }
    GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_COLOR_BUFFER | GX2_INVALIDATE_MODE_TEXTURE),
                  sTgt[i].col.surface.image, sTgt[i].col.surface.imageSize);
    GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_COLOR_BUFFER | GX2_INVALIDATE_MODE_TEXTURE),
                  sTgt[i].aux.surface.image, sTgt[i].aux.surface.imageSize);
    GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_DEPTH_BUFFER | GX2_INVALIDATE_MODE_TEXTURE),
                  sTgt[i].dep.surface.image, sTgt[i].dep.surface.imageSize);
}

/* WiiU-PORT-LAB: BT4_MAIN_MEM1 (task 6.2; on unless =0). The 2D passes' pixels are most of the GPU's time a
   picture (docs/HARDWARE_TESTS.md, 2026-12-22), drawn into the shown buffer: its colour and alpha-byte surfaces
   (4 + 1 MB a target; depth stays) go to MEM1, the eDRAM, from libwhb's MEM1 heap, for the shown buffers (two:
   the game swaps them). The same surfaces (size, tiling, alignment) at another address, filled by a GPU copy of
   the target's own: the picture is the same. MEM1 is the foreground's: ProcUI's release (park_cb, the drawing
   stopped and the GPU idle) copies them back into the target's own images (kept for that) and leaves MEM1, whose
   heap libwhb's release callback frees whole (nothing of it freed here); after the foreground comes back (libwhb's
   TV buffer allocated again) a shown buffer goes to MEM1 again at its next picture. */
extern void *GfxHeapAllocMEM1(uint32_t size, uint32_t alignment); /* (libwhb's own heap of MEM1, wut's gfx_heap.c) */
extern void GfxHeapFreeMEM1(void *block);
static int sMem1Count, sRebind;
static uint32_t sMem1NoRoom; /* (a colour surface size MEM1 had no room for: not asked again for that size) */

static int main_mem1_on(void)
{
    static int on = -1;
    if (on < 0) {
        on = getenv("BT4_MAIN_MEM1") == NULL || atoi(getenv("BT4_MAIN_MEM1")) != 0; /* (on unless =0) */
    }
    return on;
}

static int whb_mem1_alive(void) /* (libwhb sets its TV colour buffer's image to NULL when it frees its MEM1 heap) */
{
    GX2ColorBuffer *cb = WHBGfxGetTVColourBuffer();
    return cb != NULL && cb->surface.image != NULL;
}

static void set_images(Target *t, void *col, void *aux)
{
    t->col.surface.image = col;
    t->colTex.surface.image = col;
    t->aux.surface.image = aux;
    t->auxTex.surface.image = aux;
}

/* BT4_DEPTH_MEM1 (on unless =0): a shown target's depth goes to MEM1 with its colours when there is room. It is not
   copied, either way: it is cleared as it goes in, and the game clears the depth it draws with in every picture (at
   most one picture is drawn without what was there, the first after a change of screen). */
static int depth_mem1_on(void)
{
    static int on = -1;
    if (on < 0) {
        on = getenv("BT4_DEPTH_MEM1") == NULL || atoi(getenv("BT4_DEPTH_MEM1")) != 0;
    }
    return on;
}

static void depth_image(Target *t, void *image)
{
    t->dep.surface.image = image;
    t->depTex.surface.image = image;
    GX2InitDepthBufferRegs(&t->dep);
}

static void depth_home(Target *t)
{
    if (t->m2dep != NULL) {
        depth_image(t, t->m2dep);
        t->m2dep = NULL;
    }
}

static void depths_to_mem1(void)
{
    int i;
    for (i = 0; i < GX2RT_MAX_TARGETS && depth_mem1_on(); i++) {
        Target *t = &sTgt[i];
        void *dep;
        if (!t->live || !t->mem1 || t->m2dep != NULL) {
            continue;
        }
        dep = GfxHeapAllocMEM1(t->dep.surface.imageSize, t->dep.surface.alignment);
        printf("gx2: MEM1: target %d's depth %s (%u KB)\n", i, dep != NULL ? "too" : "has no room", (unsigned)(t->dep.surface.imageSize >> 10));
        if (dep != NULL) {
            GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_DEPTH_BUFFER | GX2_INVALIDATE_MODE_TEXTURE),
                          t->dep.surface.image, t->dep.surface.imageSize);
            t->m2dep = t->dep.surface.image;
            depth_image(t, dep);
            GX2ClearDepthStencilEx(&t->dep, 0.0f, 0, GX2_CLEAR_FLAGS_BOTH);
        }
    }
}

/* libwhb keeps a depth buffer for each screen in MEM1 (5 MB), and nothing here draws with depth over a screen: their
   MEM1 goes back to its heap for the targets, and they stand on one block of MEM2 instead (an address that is real
   memory, should the GPU ever look). libwhb's release callback frees what their image names, so whb_depths_home
   leaves none before it runs; it makes them again when the foreground comes back. */
static void *sWhbDepth;
static void whb_depths_out(void)
{
    GX2DepthBuffer *d[2] = {WHBGfxGetTVDepthBuffer(), WHBGfxGetDRCDepthBuffer()};
    int k;
    if (!depth_mem1_on() || d[0] == NULL || d[1] == NULL || d[0]->surface.image == NULL || d[0]->surface.image == sWhbDepth) {
        return;
    }
    if (sWhbDepth == NULL) {
        uint32_t size = d[0]->surface.imageSize > d[1]->surface.imageSize ? d[0]->surface.imageSize : d[1]->surface.imageSize;
        if ((sWhbDepth = target_alloc(d[0]->surface.alignment > d[1]->surface.alignment ? d[0]->surface.alignment : d[1]->surface.alignment, size)) == NULL) {
            return;
        }
    }
    gpu_wait();
    for (k = 0; k < 2; k++) {
        if (d[k]->surface.image != NULL && d[k]->surface.image != sWhbDepth) {
            GfxHeapFreeMEM1(d[k]->surface.image);
            d[k]->surface.image = sWhbDepth;
        }
    }
    printf("gx2: MEM1: the screens' own depth buffers out of it (%u + %u KB)\n", (unsigned)(d[0]->surface.imageSize >> 10),
           (unsigned)(d[1]->surface.imageSize >> 10));
}

static void whb_depths_home(void) /* (before libwhb's release callback) */
{
    GX2DepthBuffer *d[2] = {WHBGfxGetTVDepthBuffer(), WHBGfxGetDRCDepthBuffer()};
    int k;
    for (k = 0; k < 2; k++) {
        if (sWhbDepth != NULL && d[k] != NULL && d[k]->surface.image == sWhbDepth) {
            d[k]->surface.image = NULL;
        }
    }
}

/* a target freed while in MEM1 (gx2rt_target_free, the GPU idle): its MEM1 back to libwhb's heap if it is still
   there, its own images in place again */
static void mem1_drop(Target *t)
{
    if (!t->mem1) {
        return;
    }
    if (whb_mem1_alive()) {
        GfxHeapFreeMEM1(t->col.surface.image);
        GfxHeapFreeMEM1(t->aux.surface.image);
        if (t->m2dep != NULL) {
            GfxHeapFreeMEM1(t->dep.surface.image);
        }
    }
    depth_home(t);
    set_images(t, t->m2col, t->m2aux);
    t->mem1 = 0;
    sMem1Count--;
}

void gx2rt_target_mem1(int i)
{
    Target *t;
    GX2Surface c, a;
    if (!main_mem1_on() || i < 0 || i >= GX2RT_MAX_TARGETS || !sTgt[i].live || sTgt[i].mem1 || sMem1Count >= 2 ||
        sTgt[i].col.surface.imageSize == sMem1NoRoom || sParkReq || !whb_mem1_alive()) {
        return;
    }
    t = &sTgt[i];
    whb_depths_out();
    c = t->col.surface;
    a = t->aux.surface;
    if ((c.image = GfxHeapAllocMEM1(c.imageSize, c.alignment)) == NULL ||
        (a.image = GfxHeapAllocMEM1(a.imageSize, a.alignment)) == NULL) {
        if (c.image != NULL) {
            GfxHeapFreeMEM1(c.image);
        }
        sMem1NoRoom = c.imageSize; /* (the menus' 2x targets: 16 MB; the fights' 1x ones still go) */
        printf("gx2: MEM1: no room for target %d (%u + %u KB); it stays in MEM2\n", i, (unsigned)(c.imageSize >> 10),
               (unsigned)(a.imageSize >> 10));
        return;
    }
    target_done(i); /* (what the GPU drew into it so far, written back before it is copied) */
    GX2CopySurface(&t->col.surface, 0, 0, &c, 0, 0);
    GX2CopySurface(&t->aux.surface, 0, 0, &a, 0, 0);
    t->m2col = t->col.surface.image;
    t->m2aux = t->aux.surface.image;
    set_images(t, c.image, a.image);
    t->mem1 = 1;
    sMem1Count++;
    if (sMem1Count == 2) { /* (the colours of both first: at 1.25x a depth took the second one's room) */
        depths_to_mem1();
    }
    target_done(i);
    if (sCur >= 0) {
        restore(); /* (the bound one's buffers set again at their new address) */
    }
    printf("gx2: MEM1: target %d's colour at %p, alpha bytes at %p (%d in MEM1)\n", i, c.image, a.image, sMem1Count);
}

/* ProcUI's release (park_cb): every target in MEM1 copied back into its own images, by the CPU (no GX2 call in a
   release callback: see park_point), and left there. The drawing thread sets its buffers again when it goes on. */
static void mem1_give_back(void)
{
    OSTime t0 = OSGetTime();
    int i, n = 0;
    for (i = 0; i < GX2RT_MAX_TARGETS; i++) {
        Target *t = &sTgt[i];
        if (!t->live || !t->mem1) {
            continue;
        }
        DCInvalidateRange(t->col.surface.image, t->col.surface.imageSize);
        DCInvalidateRange(t->aux.surface.image, t->aux.surface.imageSize);
        memcpy(t->m2col, t->col.surface.image, t->col.surface.imageSize);
        memcpy(t->m2aux, t->aux.surface.image, t->aux.surface.imageSize);
        DCFlushRange(t->m2col, t->col.surface.imageSize);
        DCFlushRange(t->m2aux, t->aux.surface.imageSize);
        set_images(t, t->m2col, t->m2aux);
        depth_home(t);
        t->mem1 = 0;
        n++;
    }
    sMem1Count = 0;
    whb_depths_home();
    if (n > 0) {
        sRebind = 1;
        printf("gx2: MEM1: %d targets copied back to MEM2 for the release (%u ms)\n", n,
               (unsigned)OSTicksToMilliseconds(OSGetTime() - t0));
    }
}

void gx2rt_bind_target(int i, int clear, int magenta)
{
    PARK_NOW();
    if (i < 0 || i >= GX2RT_MAX_TARGETS || !sTgt[i].live) {
        problem("bind of target %d without attachments", i);
        return;
    }
    if (sCur != i) {
        target_done(sCur);
    }
    sCur = i;
    WHERE("bind_target");
    if (clear) {
        /* as the Vulkan back end clears: colour and alpha 0 (alpha 1 only with the magenta aid), the alpha byte 0 */
        GX2ClearColor(&sTgt[i].col, magenta ? 1.0f : 0.0f, 0.0f, magenta ? 1.0f : 0.0f, magenta ? 1.0f : 0.0f);
        GX2ClearColor(&sTgt[i].aux, 0.0f, 0.0f, 0.0f, 0.0f);
        GX2ClearDepthStencilEx(&sTgt[i].dep, 0.0f, 0, GX2_CLEAR_FLAGS_BOTH);
    }
    restore();
}

void gx2rt_pipe(int prog, uint32_t bkey, uint32_t wmask, int ztst, int zwrite, int shadow, int fx)
{
    if (sWant.native || sWant.prog != prog || sWant.bkey != bkey || sWant.wmask != wmask) {
        sDirty |= D_PROG | D_BLEND;
    }
    if (sWant.native || sWant.ztst != ztst || sWant.zwrite != zwrite || sWant.shadow != shadow || sWant.fx != fx) {
        sDirty |= D_DEPTH;
    }
    sWant.prog = prog, sWant.bkey = bkey, sWant.wmask = wmask, sWant.ztst = ztst, sWant.zwrite = zwrite;
    sWant.shadow = shadow, sWant.fx = fx, sWant.native = 0;
}

void gx2rt_native(int effect)
{
    sWant.native = effect;
    sWant.prog = effect == 2 ? GX2RT_PROG_KEY : GX2RT_PROG_OUTLINE;
    sDirty |= D_PROG | D_BLEND | D_DEPTH;
}

void gx2rt_blend_color(uint32_t bits)
{
    float c;
    memcpy(&c, &bits, 4);
    if (c != sWant.blendc) {
        sWant.blendc = c;
        sDirty |= D_BLEND;
    }
}

void gx2rt_scissor(int x, int y, int w, int h)
{
    if (memcmp(sWant.sc, (int[4]){x, y, w, h}, sizeof sWant.sc) != 0) {
        sWant.sc[0] = x, sWant.sc[1] = y, sWant.sc[2] = w, sWant.sc[3] = h;
        sDirty |= D_SCISSOR;
    }
}

void gx2rt_textures(uint32_t t0, int s0, uint32_t t1, int s1, uint32_t t2, int s2)
{
    const uint32_t t[3] = {t0, t1, t2};
    const int sa[3] = {s0 & 15, s1 & 15, s2 & 15};
    int k;
    for (k = 0; k < 3; k++) {
        /* (a render target read as a texture: always sent, its image can move to MEM1) */
        if (sWant.tex[k] != t[k] || sWant.samp[k] != sa[k] || (t[k] & 0xF0000000u) == 0x40000000u || memo_mode() == 0) {
            sWant.tex[k] = t[k];
            sWant.samp[k] = sa[k];
            sDirty |= D_TEX0 << k;
        }
    }
}

void gx2rt_params(uint32_t slot)
{
    if (sWant.params != slot || !sWant.haveParams || memo_mode() == 0) {
        sWant.params = slot;
        sWant.haveParams = 1;
        sDirty |= D_PARAMS;
    }
}

void gx2rt_uniform(uint32_t slot)
{
    if (sWant.uni != slot || !sWant.haveUni || memo_mode() == 0) {
        sWant.uni = slot;
        sWant.haveUni = 1;
        sDirty |= D_UNI;
    }
}

int gx2rt_test_noblend; /* (BT4_GPU_2D=256, test only: no blending, one target written) */
void gx2rt_blend_dirty(void) { sDirty |= D_BLEND; }
static GX2BlendMode blend_factor(int k, GX2BlendMode fc, GX2BlendMode fi)
{
    return k == 0 ? GX2_BLEND_MODE_ZERO : (k == 1 || k == 5) ? GX2_BLEND_MODE_ONE : k == 4 ? fi : fc;
}

static void apply(void)
{
    const Prog *p = &sProg[sWant.prog];
    if (sDirty & D_PROG) {
        GX2SetFetchShader(&p->fetch);
        GX2SetVertexShader(p->vs);
        GX2SetPixelShader(p->ps);
        sDirty |= D_TEX | D_PARAMS | D_UNI;
    }
    if (sDirty & D_BLEND) {
        if (sWant.native) { /* gs_gl.c set_native: the colour only; key: alpha blend, outline: dst - src */
            if (sWant.native == 2) {
                GX2SetBlendControl(GX2_RENDER_TARGET_0, GX2_BLEND_MODE_SRC_ALPHA, GX2_BLEND_MODE_INV_SRC_ALPHA,
                                   GX2_BLEND_COMBINE_MODE_ADD, TRUE, GX2_BLEND_MODE_ONE, GX2_BLEND_MODE_ZERO, GX2_BLEND_COMBINE_MODE_ADD);
            } else {
                GX2SetBlendControl(GX2_RENDER_TARGET_0, GX2_BLEND_MODE_ONE, GX2_BLEND_MODE_ONE, GX2_BLEND_COMBINE_MODE_REV_SUB,
                                   TRUE, GX2_BLEND_MODE_ONE, GX2_BLEND_MODE_ZERO, GX2_BLEND_COMBINE_MODE_ADD);
            }
            GX2SetColorControl(GX2_LOGIC_OP_COPY, 0x01, FALSE, TRUE);
            GX2SetTargetChannelMasks(GX2_CHANNEL_MASK_RGB, (GX2ChannelMask)0, (GX2ChannelMask)0, (GX2ChannelMask)0,
                                     (GX2ChannelMask)0, (GX2ChannelMask)0, (GX2ChannelMask)0, (GX2ChannelMask)0);
        } else if (sWant.prog == GX2RT_PROG_PRESENT) { /* a picture copied into a target: colour only, no blend */
            GX2SetColorControl(GX2_LOGIC_OP_COPY, 0x00, FALSE, TRUE);
            GX2SetTargetChannelMasks(GX2_CHANNEL_MASK_RGBA, (GX2ChannelMask)0, (GX2ChannelMask)0, (GX2ChannelMask)0,
                                     (GX2ChannelMask)0, (GX2ChannelMask)0, (GX2ChannelMask)0, (GX2ChannelMask)0);
        } else { /* gs_gl.c apply_blend / apply_masks */
            uint32_t b = sWant.bkey, w = sWant.wmask;
            int k0 = (int)((b >> 1) & 7), k1 = (int)((b >> 4) & 7), C = (int)((b >> 7) & 3);
            GX2BlendMode fc = C == 0 ? GX2_BLEND_MODE_SRC_ALPHA : C == 1 ? GX2_BLEND_MODE_DST_ALPHA : GX2_BLEND_MODE_BLEND_FACTOR;
            GX2BlendMode fi = C == 0 ? GX2_BLEND_MODE_INV_SRC_ALPHA : C == 1 ? GX2_BLEND_MODE_INV_DST_ALPHA : GX2_BLEND_MODE_INV_BLEND_FACTOR;
            GX2BlendMode f0 = blend_factor(k0, fc, fi), f1 = blend_factor(k1, fc, fi);
            if (b & (1u << 9)) {
                f0 = GX2_BLEND_MODE_ONE; /* (the shader scaled the source by its alpha: gs_draw.c, blend_key) */
            }
            GX2SetBlendControl(GX2_RENDER_TARGET_0, f0, f1,
                               k0 == 3 ? GX2_BLEND_COMBINE_MODE_REV_SUB : k1 == 3 ? GX2_BLEND_COMBINE_MODE_SUB : GX2_BLEND_COMBINE_MODE_ADD,
                               TRUE, GX2_BLEND_MODE_ONE, GX2_BLEND_MODE_ZERO, GX2_BLEND_COMBINE_MODE_ADD);
            GX2SetColorControl(GX2_LOGIC_OP_COPY, (b & 1) && !gx2rt_test_noblend ? 0x01 : 0x00, FALSE, TRUE);
            GX2SetTargetChannelMasks((GX2ChannelMask)(w & 15), (w & 8) && !gx2rt_test_noblend ? GX2_CHANNEL_MASK_R : (GX2ChannelMask)0,
                                     (GX2ChannelMask)0, (GX2ChannelMask)0, (GX2ChannelMask)0, (GX2ChannelMask)0,
                                     (GX2ChannelMask)0, (GX2ChannelMask)0);
        }
        GX2SetBlendConstantColor(sWant.blendc, sWant.blendc, sWant.blendc, sWant.blendc);
    }
    if (sOverlay && (sDirty & D_BLEND)) { /* (no second target over the screen's buffer) */
        GX2SetTargetChannelMasks((GX2ChannelMask)(sWant.wmask & 15), (GX2ChannelMask)0, (GX2ChannelMask)0, (GX2ChannelMask)0,
                                 (GX2ChannelMask)0, (GX2ChannelMask)0, (GX2ChannelMask)0, (GX2ChannelMask)0);
    }
    if (sDirty & D_DEPTH) {
        if (sWant.native || sWant.fx || sWant.prog == GX2RT_PROG_PRESENT || sOverlay) {
            GX2SetDepthStencilControl(FALSE, FALSE, GX2_COMPARE_FUNC_ALWAYS, FALSE, FALSE, GX2_COMPARE_FUNC_ALWAYS,
                                      GX2_STENCIL_FUNCTION_KEEP, GX2_STENCIL_FUNCTION_KEEP, GX2_STENCIL_FUNCTION_KEEP,
                                      GX2_COMPARE_FUNC_ALWAYS, GX2_STENCIL_FUNCTION_KEEP, GX2_STENCIL_FUNCTION_KEEP,
                                      GX2_STENCIL_FUNCTION_KEEP);
        } else {
            static const GX2CompareFunction kZ[4] = {GX2_COMPARE_FUNC_NEVER, GX2_COMPARE_FUNC_ALWAYS, GX2_COMPARE_FUNC_GEQUAL,
                                                     GX2_COMPARE_FUNC_GREATER};
            /* a flat shadow: each pixel once (stencil 0 passes, then counts up), gs_gl.c set_pipe */
            GX2SetDepthStencilControl(TRUE, sWant.zwrite ? TRUE : FALSE, kZ[sWant.ztst & 3], sWant.shadow ? TRUE : FALSE, FALSE,
                                      GX2_COMPARE_FUNC_EQUAL, GX2_STENCIL_FUNCTION_INCR_CLAMP, GX2_STENCIL_FUNCTION_KEEP,
                                      GX2_STENCIL_FUNCTION_KEEP, GX2_COMPARE_FUNC_EQUAL, GX2_STENCIL_FUNCTION_INCR_CLAMP,
                                      GX2_STENCIL_FUNCTION_KEEP, GX2_STENCIL_FUNCTION_KEEP);
            GX2SetStencilMask(0xFF, 0xFF, 0, 0xFF, 0xFF, 0);
        }
    }
    if ((sDirty & D_SCISSOR) && sOverlay) {
        /* over a screen: all of it, or a game draw's own scissor (target pixels, the picture being the top-left
           512 x 448 at the targets' scale) put on the picture's rectangle there */
        if (sWant.sc[2] == 0 && sWant.sc[3] == 0) {
            GX2SetScissor(0, 0, (uint32_t)sOvW, (uint32_t)sOvH);
        } else {
            float kx = sOvPW / (512.0f * (float)sTgW / 1024.0f), ky = sOvPH / (448.0f * (float)sTgH / 1024.0f);
            int x0 = (int)(sOvX + (float)sWant.sc[0] * kx), y0 = (int)(sOvY + (float)sWant.sc[1] * ky);
            int x1 = (int)(sOvX + (float)(sWant.sc[0] + sWant.sc[2]) * kx + 0.999f);
            int y1 = (int)(sOvY + (float)(sWant.sc[1] + sWant.sc[3]) * ky + 0.999f);
            x0 = x0 < 0 ? 0 : x0, y0 = y0 < 0 ? 0 : y0;
            x1 = x1 > sOvW ? sOvW : x1, y1 = y1 > sOvH ? sOvH : y1;
            if (x1 <= x0 || y1 <= y0) {
                x0 = y0 = x1 = y1 = 0;
            }
            GX2SetScissor((uint32_t)x0, (uint32_t)y0, (uint32_t)(x1 - x0), (uint32_t)(y1 - y0));
        }
    } else if (sDirty & D_SCISSOR) {
        int x = sWant.sc[0], y = sWant.sc[1], w = sWant.sc[2], h = sWant.sc[3];
        if (x < 0) { w += x; x = 0; }
        if (y < 0) { h += y; y = 0; }
        if (x + w > sTgW) { w = sTgW - x; }
        if (y + h > sTgRows) { h = sTgRows - y; }
        if (w < 0 || x >= sTgW) { x = 0, w = 0; }
        if (h < 0 || y >= sTgRows) { y = 0, h = 0; }
        GX2SetScissor((uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h);
    }
    {
        const uint8_t *params = p->pLoc >= 0 && sWant.haveParams && sStream[GX2RT_S_PARAMS] != NULL
                                    ? sStream[GX2RT_S_PARAMS] + sWant.params * GX2RT_PARAM_STRIDE : NULL;
        const uint8_t *uni = p->uLoc >= 0 && sWant.haveUni && sStream[GX2RT_S_U] != NULL
                                 ? sStream[GX2RT_S_U] + sWant.uni * GX2RT_U_STRIDE : NULL;
        int k;
        if (memo_mode() == 2) { /* (before anything is sent: is what is left out what was sent last?) */
            static unsigned checked, bad;
            for (k = 0; k < 3; k++) {
                if (p->samp[k] >= 0 && !(sDirty & (D_TEX0 << k))) {
                    GX2Texture *t = texture_of(sWant.tex[k]);
                    bad += sSent.tex[k] != t || sSent.image[k] != t->surface.image || sSent.samp[k] != &sSamp[sWant.samp[k]];
                }
            }
            bad += params != NULL && !(sDirty & D_PARAMS) && sSent.params != params;
            bad += uni != NULL && !(sDirty & D_UNI) && sSent.uni != uni;
            if ((++checked & 0x3FFF) == 0) {
                printf("gx2 state memo: %u draws checked, %u differed\n", checked, bad);
            }
        }
        for (k = 0; k < 3; k++) {
            if ((sDirty & (D_TEX0 << k)) && p->samp[k] >= 0) {
                GX2Texture *t = texture_of(sWant.tex[k]);
                if (sWant.tex[k] >= 1 && sWant.tex[k] <= GX2RT_MAX_TEX) {
                    sTexFrame[sWant.tex[k]] = sCurFrame;
                }
                GX2SetPixelTexture(t, (uint32_t)p->samp[k]);
                GX2SetPixelSampler(&sSamp[sWant.samp[k]], (uint32_t)p->samp[k]);
                sSent.tex[k] = t, sSent.image[k] = t->surface.image, sSent.samp[k] = &sSamp[sWant.samp[k]];
            }
        }
        if ((sDirty & D_PARAMS) && params != NULL) {
            GX2SetPixelUniformBlock((uint32_t)p->pLoc, (uint32_t)p->pSize, params);
            sSent.params = params;
        }
        if ((sDirty & D_UNI) && uni != NULL) {
            GX2SetVertexUniformBlock((uint32_t)p->uLoc, (uint32_t)p->uSize, uni);
            sSent.uni = uni;
        }
    }
    sDirty = 0;
}

/* (wiiu_main.c's flight recorder: the draw being sent) */
void gx2rt_state_print(void)
{
    printf("BT4 FR gx2: picture %u, step %s, target %d, draw %u, program %d, blend %08X, textures %u %u %u, scissor %d %d %d %d, %u draws so far\n",
           (unsigned)sCurFrame, (const char *)gx2rt_where, sCur, (unsigned)sWant.params, sWant.prog, (unsigned)sWant.bkey,
           (unsigned)sWant.tex[0], (unsigned)sWant.tex[1], (unsigned)sWant.tex[2], sWant.sc[0], sWant.sc[1], sWant.sc[2], sWant.sc[3],
           (unsigned)gx2rt_draws);
}

void gx2rt_stencil_clear(void)
{
    if (sCur < 0) {
        return;
    }
    GX2ClearDepthStencilEx(&sTgt[sCur].dep, 0.0f, 0, GX2_CLEAR_FLAGS_STENCIL);
    restore();
}

/* The chain cache's ring of vertices (gs_gx2.c Port_VuPool, gs_vu1.c): kept from frame to frame; what a frame
   wrote into it is flushed for the GPU before its draws (gx2rt_pool_flush). */
/* (sRing, not sPool: the same name as the render targets' pool, line ~327, made one variable of the two, two static
   definitions at file scope being one in C: setting the ring moved the targets' pool onto it, the targets made after
   then lay over the ring and the heap past it and their clears zeroed the heap; the console stopped when the title
   screen's attract demo began, 2026-12-22) */
static uint8_t *sRing;
static uint32_t sRingBytes;
void gx2rt_pool_set(void *p, uint32_t bytes)
{
    sRing = p;
    sRingBytes = bytes;
}
void gx2rt_pool_flush(uint32_t off, uint32_t bytes)
{
    if (sRing == NULL || bytes == 0 || off + bytes > sRingBytes) {
        return;
    }
    DCFlushRange(sRing + off, bytes);
    GX2Invalidate(GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER, sRing + off, bytes);
}
void gx2rt_draw_pool(uint32_t first, uint32_t count)
{
    PARK_NOW();
    WHERE("draw_pool");
    gx2rt_draws++;
    if ((sCur < 0 && !sOverlay) || count == 0) {
        return;
    }
    apply();
    if (sRing == NULL || sStream[GX2RT_S_VUIDX] == NULL || (first + count) * 4 > sStreamLen[GX2RT_S_VUIDX]) {
        problem("chain cache draw past its streams");
        return;
    }
    GX2SetAttribBuffer(0, sRingBytes, 48, sRing);
    GX2DrawIndexedEx(GX2_PRIMITIVE_MODE_TRIANGLES, count, index_swap() ? GX2_INDEX_TYPE_U32 : GX2_INDEX_TYPE_U32_LE, sStream[GX2RT_S_VUIDX] + first * 4, 0, 1);
}

int gx2rt_test_nodraw; /* (BT4_GPU_2D=4, test only: the draw's state is sent, the draw is not made) */
void gx2rt_draw(int vu, int topo, uint32_t first, uint32_t count)
{
    PARK_NOW();
    WHERE("draw");
    gx2rt_draws++;
    if ((sCur < 0 && !sOverlay) || count == 0) {
        return;
    }
    apply();
    if (gx2rt_test_nodraw) {
        return;
    }
    if (vu) {
        if (sStream[GX2RT_S_VUVERTS] == NULL || sStream[GX2RT_S_VUIDX] == NULL ||
            (first + count) * 4 > sStreamLen[GX2RT_S_VUIDX]) {
            problem("vertex program draw past its streams");
            return;
        }
        GX2SetAttribBuffer(0, sStreamLen[GX2RT_S_VUVERTS], 48, sStream[GX2RT_S_VUVERTS]);
        GX2DrawIndexedEx(GX2_PRIMITIVE_MODE_TRIANGLES, count, index_swap() ? GX2_INDEX_TYPE_U32 : GX2_INDEX_TYPE_U32_LE, sStream[GX2RT_S_VUIDX] + first * 4, 0, 1);
    } else {
        if (sStream[GX2RT_S_VERTS] == NULL || (first + count) * 28 > sStreamLen[GX2RT_S_VERTS]) {
            problem("draw past the vertex stream");
            return;
        }
        GX2SetAttribBuffer(0, sStreamLen[GX2RT_S_VERTS], 28, sStream[GX2RT_S_VERTS]);
        GX2DrawEx(topo == 0 ? GX2_PRIMITIVE_MODE_TRIANGLES : topo == 1 ? GX2_PRIMITIVE_MODE_LINES : GX2_PRIMITIVE_MODE_POINTS,
                  count, first, 1);
    }
}

void gx2rt_draw_fx(void)
{
    PARK_NOW();
    if (sCur < 0) {
        return;
    }
    apply();
    GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLES, 3, 0, 1);
}

/* ---- copies ---------------------------------------------------------------------------------------------- */
/* WiiU-PORT-LAB: a GPU copy only between surfaces of one size. After a change of the internal resolution (the
   menus' 2x, the fights' 1x: gx2rt_targets_resize) the alpha-byte copies are made at the new size at once, while a
   target of the old size may still be drawn into for a few frames: GX2CopySurface wrote a 2048 x 2048 surface into
   a 1024 x 1024 copy, past its block of the heap (the heap faults seen at the title's demo fight, 2026-12-22). Such
   a copy is left out (counted in the log). */
static int copy_fits(const GX2Surface *src, const GX2Surface *dst, const char *what)
{
    static unsigned told;
    if (src->width == dst->width && src->height == dst->height) {
        return 1;
    }
    if (told++ < 20) {
        printf("gx2: %s left out: %u x %u into %u x %u\n", what, (unsigned)src->width, (unsigned)src->height,
               (unsigned)dst->width, (unsigned)dst->height);
    }
    return 0;
}

void gx2rt_copy_aux(int target, int toDate, int x, int y, int w, int h)
{
    PARK_NOW();
    GX2Rect r;
    GX2Point at;
    if (target < 0 || target >= GX2RT_MAX_TARGETS || !sTgt[target].live || !sCopiesLive ||
        !copy_fits(&sTgt[target].aux.surface, &sCopy[toDate ? 0 : 1].surface, "alpha-byte copy")) {
        return;
    }
    target_done(target);
    r.left = x, r.top = y, r.right = x + w, r.bottom = y + h;
    at.x = x, at.y = y;
    WHERE("copy_aux");
    /* The whole surface, not the rectangle asked for: GX2CopySurfaceEx with a part of a tiled R8 surface came out
       scrambled (seen in Cemu: the fight's health and ki bars, drawn through the DATE mask of this copy, were grain
       instead of solid colour). An R8 copy of the target is small. */
    (void)r;
    (void)at;
    GX2CopySurface(&sTgt[target].aux.surface, 0, 0, &sCopy[toDate ? 0 : 1].surface, 0, 0);
    GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_COLOR_BUFFER | GX2_INVALIDATE_MODE_TEXTURE),
                  sCopy[toDate ? 0 : 1].surface.image, sCopy[toDate ? 0 : 1].surface.imageSize);
    restore();
}

void gx2rt_target_copy(int src, int dst)
{
    PARK_NOW();
    if (src < 0 || dst < 0 || src >= GX2RT_MAX_TARGETS || dst >= GX2RT_MAX_TARGETS || !sTgt[src].live || !sTgt[dst].live ||
        !copy_fits(&sTgt[src].col.surface, &sTgt[dst].col.surface, "target copy")) {
        return;
    }
    target_done(src);
    GX2CopySurface(&sTgt[src].col.surface, 0, 0, &sTgt[dst].col.surface, 0, 0);
    target_done(dst);
    restore();
}

int gx2rt_fb_upload(int k, const void *rgba)
{
    PARK_NOW();
    if (k < 0 || k > 1) {
        return 0;
    }
    if (sFb[k].surface.image == NULL && !linear_texture(&sFb[k], 1024, 1024)) {
        return 0;
    }
    gpu_wait(); /* (one copy: the picture in flight may read it) */
    linear_fill(&sFb[k], 1024, 1024, rgba);
    return 1;
}

/* present.frag's Params: vec4 (uv scale x, y, 0, 0), little-endian. One 256-byte slot per use in a frame (frame
   buffer blits, then the present): each of two pictures in turn has its own slots (sTurn): the GPU
   reads one when it reaches the draw, not when the draw is recorded. */
/* (PRESENT_SLOTS, sPresentBase, sPresentU, sPresentNext: at the top) */

static void present_params(float sx, float sy)
{
    uint32_t *u;
    if (sPresentNext == PRESENT_SLOTS) {
        GX2DrawDone(); /* (more uses in one frame than slots: the GPU must be done with them) */
        sPresentNext = 0;
    }
    sPresentU = sPresentBase + 256 * (sTurn * PRESENT_SLOTS + (uint32_t)sPresentNext++);
    u = (uint32_t *)sPresentU;
    u[0] = le32f(sx), u[1] = le32f(sy), u[2] = 0, u[3] = 0;
    GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_UNIFORM_BLOCK), sPresentU, 256);
}

/* the frame buffer picture into a target, over all of it, filtered (gs_gl.c glBlitFramebuffer, GL_LINEAR) */
void gx2rt_fb_blit(int k, int target)
{
    PARK_NOW();
    WHERE("fb_blit");
    const Prog *p = &sProg[GX2RT_PROG_PRESENT];
    if (k < 0 || k > 1 || sFb[k].surface.image == NULL || target < 0 || target >= GX2RT_MAX_TARGETS || !sTgt[target].live) {
        return;
    }
    if (sCur != target) {
        target_done(sCur);
        sCur = target;
        restore();
    }
    present_params(1.0f, 1.0f);
    GX2SetFetchShader(&p->fetch);
    GX2SetVertexShader(p->vs);
    GX2SetPixelShader(p->ps);
    GX2SetColorControl(GX2_LOGIC_OP_COPY, 0x00, FALSE, TRUE);
    GX2SetTargetChannelMasks(GX2_CHANNEL_MASK_RGBA, (GX2ChannelMask)0, (GX2ChannelMask)0, (GX2ChannelMask)0,
                             (GX2ChannelMask)0, (GX2ChannelMask)0, (GX2ChannelMask)0, (GX2ChannelMask)0);
    GX2SetDepthOnlyControl(FALSE, FALSE, GX2_COMPARE_FUNC_ALWAYS);
    GX2SetScissor(0, 0, (uint32_t)sTgW, (uint32_t)sTgRows);
    GX2SetPixelTexture(&sFb[k], (uint32_t)p->samp[0]);
    GX2SetPixelSampler(&sSamp[7], (uint32_t)p->samp[0]);
    GX2SetPixelUniformBlock((uint32_t)p->pLoc, (uint32_t)p->pSize, sPresentU);
    GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLES, 3, 0, 1);
    sDirty = D_ALL;
}

/* ---- present --------------------------------------------------------------------------------------------- */
static void overlay_on(GX2ColorBuffer *cb, float x, float y, float w, float h)
{
    /* The picture's GS coordinates (gs.vert: x / 512 - 1 across the 1024 of GS memory, of which the picture is the
       top-left 512 x 448) put over the picture's rectangle on the screen's buffer: the HUD's triangles rasterised
       at the screen's resolution, not at the picture's and then scaled up with it. */
    sOverlay = 1;
    sOvW = (int)cb->surface.width;
    sOvH = (int)cb->surface.height;
    sOvX = x, sOvY = y, sOvPW = w, sOvPH = h;
    GX2SetShaderMode(GX2_SHADER_MODE_UNIFORM_BLOCK);
    GX2SetRasterizerClipControlEx(TRUE, FALSE, TRUE);
    GX2SetCullOnlyControl(GX2_FRONT_FACE_CCW, FALSE, FALSE);
    GX2SetAlphaTest(FALSE, GX2_COMPARE_FUNC_ALWAYS, 0.0f);
    GX2SetViewport(x, y, w * 1024.0f / 512.0f, h * 1024.0f / 448.0f, 0.0f, 1.0f);
    sDirty = D_ALL;
    gs_hud_overlay();
    sOverlay = 0;
    sDirty = D_ALL;
}

static void present_to(GX2ColorBuffer *cb, const GX2Texture *pic, int aspectMilli)
{
    const Prog *p = &sProg[GX2RT_PROG_PRESENT];
    float want = (float)aspectMilli / 1000.0f, sw = (float)cb->surface.width, sh = (float)cb->surface.height;
    float w = sw, h = sh;
    if (sw > sh * want) {
        w = sh * want;
    } else {
        h = sw / want;
    }
    GX2SetShaderMode(GX2_SHADER_MODE_UNIFORM_BLOCK);
    GX2SetFetchShader(&p->fetch);
    GX2SetVertexShader(p->vs);
    GX2SetPixelShader(p->ps);
    GX2SetColorControl(GX2_LOGIC_OP_COPY, 0x00, FALSE, TRUE);
    GX2SetTargetChannelMasks(GX2_CHANNEL_MASK_RGBA, (GX2ChannelMask)0, (GX2ChannelMask)0, (GX2ChannelMask)0,
                             (GX2ChannelMask)0, (GX2ChannelMask)0, (GX2ChannelMask)0, (GX2ChannelMask)0);
    GX2SetDepthOnlyControl(FALSE, FALSE, GX2_COMPARE_FUNC_ALWAYS);
    GX2SetViewport((sw - w) / 2, (sh - h) / 2, w, h, 0.0f, 1.0f);
    GX2SetScissor(0, 0, cb->surface.width, cb->surface.height);
    GX2SetPixelTexture(pic, (uint32_t)p->samp[0]);
    GX2SetPixelSampler(&sSamp[7], (uint32_t)p->samp[0]); /* linear, clamped */
    GX2SetPixelUniformBlock((uint32_t)p->pLoc, (uint32_t)p->pSize, sPresentU);
    GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLES, 3, 0, 1);
    gx2rt_mark(18);
    if (sOverlayWant) {
        overlay_on(cb, (sw - w) / 2, (sh - h) / 2, w, h);
    }
}

/* BT4_PERF: pictures presented and the longest gap between two, since the last gx2rt_perf_take */
static volatile uint32_t sPerfPresents, sPerfMaxGap;
static OSTime sPerfLast;

void gx2rt_perf_take(uint32_t *presents, uint32_t *maxGapUs)
{
    *presents = sPerfPresents;
    *maxGapUs = sPerfMaxGap;
    sPerfPresents = 0;
    sPerfMaxGap = 0;
}

/* ProcUI on the core GX2 was set up on. WHBGfxInit registered its foreground callbacks (free the scan buffers on
   release, allocate them again on acquire) from that thread, so ProcUI runs them on that core, and only inside
   ProcUISubProcessMessages there (wut's WHBProcIsRunning does that on a second core). Nothing called it: the HOME
   menu left a black screen and an exit request (the Menu, wiiu-remote's stop) ended in ProcUI's panic, the main
   core waiting for core 2's callbacks. Here, once a picture, between frames: in the background the thread waits
   inside it until the foreground is back (the game, waiting for its pictures, waits with it); on exit it stops
   for good, and the main thread ends the program (wiiu_main.c). */
static int sTvOn; /* GX2SetTVEnable done (again after the foreground comes back) */
static volatile int sProcParked;
static volatile int sParked;

/* GX2 on the main core (BT3_GS_THREAD=0): WHBGfx's callbacks run on the main thread, inside WHBProcIsRunning,
   while the game thread may be drawing. A release callback of ours, registered before and after WHBGfx's
   (priorities 1000 and 0: which order ProcUI runs them in is not documented), stops the drawing thread at its next
   picture with the GPU idle before the scan buffers are freed; wiiu_main.c lets it go on when the foreground is
   back (gx2rt_unpark). On exit it stays stopped. */
/* sInProc: the drawing thread is inside ProcUISubProcessMessages (gx2rt_present's proc_point), which does not return
   while this core's release callbacks run: it cannot reach a park point, and is not drawing either. The callback
   then makes the GPU idle itself (sDrained) and the thread stops at its park point on the way out, without a GX2
   call (the third HOME of the console's run hit this: both waited 3 s, then the thread drew in the background). */
static volatile int sInProc, sDrained, sIdle;

/* gs_core.c's render thread: waiting for a list (1) or not (0). The idle loop's window events and held picture
   (Gs_HoldFrame) do not reach here on the Wii U. */
void Port_RenderIdle(int idle)
{
    sIdle = idle;
}

/* Stopped for an exit or HOME? Waiting for a list with the stop asked for and the GPU made idle counts too: a list that comes
   after stops at its first GX2 call (PARK_NOW). While the game loads it sends none: an exit then waited 2 s for nothing,
   and the program's end (gs_core.c render_stop) for the render thread, which stopped on its way out: the console hung. */
int gx2rt_proc_parked(void)
{
    return sProcParked || sParked || (sParkReq && sDrained && sIdle);
}

/* the GPU's work sent so far finished, waited for at most `ms` (no GX2 call: from a callback on this core too) */
static int gpu_retired(unsigned ms)
{
    OSTime t0 = OSGetTime();
    uint64_t want = GX2GetLastSubmittedTimeStamp();
    while (GX2GetRetiredTimeStamp() < want && OSGetTime() - t0 < OSMillisecondsToTicks(ms)) {
        OSSleepTicks(OSMillisecondsToTicks(1));
    }
    return GX2GetRetiredTimeStamp() >= want;
}

static uint32_t park_cb(void *arg)
{
    int k;
    printf("gx2: ProcUI release (callback priority %u, core %u, thread %p)%s\n", (unsigned)(uintptr_t)arg, (unsigned)OSGetCoreId(),
           (void *)OSGetCurrentThread(), sParkReq ? ", already stopped" : "");
    if (!sParkReq) {
        sParkReq = 1;
        for (k = 0; k < 150 && !sParked && !sProcParked && !sInProc && !sIdle; k++) { /* (in ProcUI or idle: not drawing) */
            OSSleepTicks(OSMillisecondsToTicks(20));
        }
        if (!sParked && !sProcParked && (sInProc || sIdle) && !sDrained) {
            int idleGpu = gpu_retired(1000);
            sInFlight = 0;
            sDrained = 1;
            printf("gx2: drawing stopped (%s; GPU %s)\n", sInProc ? "in ProcUI" : "waiting for a list", idleGpu ? "idle" : "NOT idle in 1 s");
        } else {
            printf("gx2: drawing %s\n", sParked || sProcParked ? "stopped" : "did NOT stop in 3 s");
        }
    }
    mem1_give_back(); /* (BT4_MAIN_MEM1: MEM1 left before libwhb frees its heap, or before the next owner uses it) */
    fflush(stdout);
    return 0;
}

void gx2rt_unpark(void)
{
    if (sParkReq) {
        sParkReq = 0;
        printf("gx2: ProcUI: foreground again, drawing goes on\n");
    }
}

static void park_point(void)
{
    if (!sParkReq) {
        return;
    }
    if (!sDrained) { /* (idle already when park_cb made it so: no GX2 call after the release) */
        /* Not GX2DrawDone: on the render thread's core, with a release under way, it did not return (the console's
           HOME run: 3 s inside it, then the foreground went and it crashed). The work is sent, then waited for at
           most 1 s; whether it finished goes to the log. */
        OSTime t0 = OSGetTime();
        int idleGpu;
        GX2Flush();
        idleGpu = gpu_retired(1000);
        printf("gx2: park: GPU %s in %u ms\n", idleGpu ? "idle" : "NOT idle", (unsigned)OSTicksToMilliseconds(OSGetTime() - t0));
    }
    sInFlight = 0;
    sParked = 1;
    while (sParkReq) {
        OSSleepTicks(OSMillisecondsToTicks(5));
    }
    sParked = 0;
    sDrained = 0;
    sTvOn = 0;
    GX2SetContextState(sCtx); /* (stopped mid-picture: the state it was drawing with) */
    if (sRebind) { /* (BT4_MAIN_MEM1: the bound target's buffers moved back to MEM2) */
        sRebind = 0;
        restore();
    }
}

static void proc_point(void)
{
    static ProcUIStatus last = PROCUI_STATUS_IN_FOREGROUND;
    static int timed;
    ProcUIStatus st;
    OSTime t0;
    if (sGx2Core < 0 || (int)OSGetCoreId() != sGx2Core || sGx2Core == (int)OSGetMainCoreId()) {
        return;
    }
    t0 = OSGetTime();
    sInProc = 1;
    st = ProcUISubProcessMessages(TRUE);
    if (!timed) {
        timed = 1;
        printf("gx2: ProcUI on core %d: %u us a call\n", sGx2Core, (unsigned)OSTicksToMicroseconds(OSGetTime() - t0));
    }
    while (st != PROCUI_STATUS_IN_FOREGROUND) {
        extern volatile int gWplHold;
        gWplHold = 1; /* (the core-0 helper stops: wiiu_main.c) */
        if (st != last) {
            printf("gx2: ProcUI status %d (1 release, 2 exit)\n", (int)st);
            fflush(stdout);
            last = st;
        }
        if (!sDrained) { /* (seen before the callbacks ran: still in the foreground, the GPU made idle now) */
            GX2DrawDone();
            sInFlight = 0;
            sDrained = 1;
        }
        if (st == PROCUI_STATUS_EXITING) {
            sProcParked = 1;
            for (;;) {
                OSSleepTicks(OSSecondsToTicks(1));
            }
        }
        sProcParked = 1; /* (waiting here it does not touch GX2: park_cb and an exit need not wait for it) */
        OSSleepTicks(OSMillisecondsToTicks(5));
        st = ProcUISubProcessMessages(TRUE);
    }
    sInProc = 0;
    sProcParked = 0;
    if (last != PROCUI_STATUS_IN_FOREGROUND) {
        extern volatile int gWplHold;
        gWplHold = 0;
        printf("gx2: ProcUI: back in the foreground\n");
        last = PROCUI_STATUS_IN_FOREGROUND;
        sTvOn = 0;
        if (!sParkReq) {
            sDrained = 0;
        }
        if (sRebind && !sParkReq) { /* (BT4_MAIN_MEM1: the bound target's buffers moved back to MEM2) */
            sRebind = 0;
            restore();
        }
    }
}

static OSTime sFpsStart;
static int sFpsCount, sFpsLast;
int gx2rt_fps(void)
{
    return sFpsLast;
}

void gx2rt_present(int target, int pageAspectMilli)
{
    proc_point(); /* (WHBGfx's release callback waits for the GPU itself: GX2DrawDone) */
    park_point();
    if ((int)OSGetCoreId() != sGx2Core) { /* (GX2 is the core's it was set up on: the console stopped when not) */
        static unsigned shown;
        if (shown++ < 5) {
            printf("gx2: present on core %u, GX2 set up on core %d\n", (unsigned)OSGetCoreId(), sGx2Core);
        }
    }
    {   /* (the on-screen counter, gx2rt_fps) */
        OSTime now = OSGetTime();
        if (sFpsStart == 0 || now - sFpsStart >= OSSecondsToTicks(1)) {
            sFpsLast = sFpsStart != 0 && now - sFpsStart < OSSecondsToTicks(2) ? sFpsCount : 0;
            sFpsStart = now;
            sFpsCount = 0;
        }
        sFpsCount++;
    }
    {
        OSTime now = OSGetTime();
        uint32_t gap = sPerfLast != 0 ? (uint32_t)OSTicksToMicroseconds(now - sPerfLast) : 0;
        sPerfLast = now;
        sPerfPresents++;
        if (gap > sPerfMaxGap) {
            sPerfMaxGap = gap;
        }
    }
    int have = target >= 0 && target < GX2RT_MAX_TARGETS && sTgt[target].live;
    target_done(sCur);
    if (have) {
        target_done(target);
    }
    present_params(512.0f / (float)1024, 448.0f / (float)1024); /* the GS picture: the target's top-left 512 x 448 */
    WHERE_FR("present: WHBGfxBeginRender");
    OSTime tp0 = OSGetTime();
    {   /* BT4_FLIP_AHEAD (on unless =0): WHBGfxBeginRender waits until the last picture handed over has been
           flipped onto the screen (up to a vertical blank: 1.7-4.6 ms of every picture of the render thread in a
           fight). The copy into the scan buffer below runs on the GPU only after this picture's draws, by when that
           flip has long happened; one picture is let wait for its flip, a second is not. */
        static int ahead = -1;
        if (ahead < 0) {
            const char *e = getenv("BT4_FLIP_AHEAD");
            ahead = e == NULL || atoi(e) != 0;
        }
        if (ahead) {
            uint32_t swaps, flips, waits = 0;
            OSTime lastFlip, lastVsync;
            for (;;) {
                GX2GetSwapStatus(&swaps, &flips, &lastFlip, &lastVsync);
                if (flips + 1 >= swaps || waits++ >= 10) {
                    break;
                }
                GX2WaitForFlip();
            }
        } else {
            WHBGfxBeginRender();
        }
    }
    sGsFlipUs += (uint32_t)OSTicksToMicroseconds(OSGetTime() - tp0);
    WHERE("present: TV");
    WHBGfxBeginRenderTV();
    if (have) {
        present_to(WHBGfxGetTVColourBuffer(), &sTgt[target].colTex, pageAspectMilli);
    }
    WHBGfxFinishRenderTV();
    gx2rt_mark(14);
    WHBGfxBeginRenderDRC();
    if (have) {
        present_to(WHBGfxGetDRCColourBuffer(), &sTgt[target].colTex, pageAspectMilli);
    }
    WHBGfxFinishRenderDRC();
    gx2rt_mark(15);
    WHERE_FR("present: swap");
    /* WHBGfxFinishRender without its GX2DrawDone (see the top of this file) */
    {
        OSTime t0 = OSGetTime();
        sGsPresUs += (uint32_t)OSTicksToMicroseconds(t0 - tp0);
        ga_note();
        GX2Flush(); /* (the draws' own time stamp: the swap after it is not waited for, gx2rt_frame_retire) */
        sStamp[1] = sStamp[0];
        sStamp[0] = GX2GetLastSubmittedTimeStamp();
        GX2SwapScanBuffers();
        gx2rt_mark(16);
        GX2Flush();
        sGsSwapUs += (uint32_t)OSTicksToMicroseconds(OSGetTime() - t0);
        if (sGsLast != 0) {
            sGsFrameUs += (uint32_t)OSTicksToMicroseconds(t0 - sGsLast);
        }
        sGsLast = t0;
        if (++sGsN == 30) {
            if (gpu_stats_on()) {
                printf("gx2 stats (us a picture): between presents %u, waiting for the GPU at the start %u, swap + flush %u, present %u (of it the flip wait %u)\n",
                       (unsigned)(sGsFrameUs / 30), (unsigned)(sGsWaitUs / 30), (unsigned)(sGsSwapUs / 30), (unsigned)(sGsPresUs / 30), (unsigned)(sGsFlipUs / 30));
                sGsPresUs = sGsFlipUs = 0;
            }
            sGsN = 0;
            sGsWaitUs = sGsSwapUs = sGsFrameUs = 0;
        }
    }
    sInFlight = 1;
    sRecording = 0;
    {   /* BT4_GPU_TIME=1 (test only: serializes the GPU with the render thread): the GPU's time from the present's
           flush until it is done, for the picture just handed over (the time the frame's draws had queued before the
           flush is not counted), with BT4_GPU_STATS's line */
        static int gt = -1;
        static uint64_t sum;
        static uint32_t n;
        if (gt < 0) {
            gt = getenv("BT4_GPU_TIME") != NULL && atoi(getenv("BT4_GPU_TIME")) == 1;
        }
        if (gt) {
            OSTime g0 = OSGetTime();
            GX2DrawDone();
            sInFlight = 0;
            sum += OSTicksToMicroseconds(OSGetTime() - g0);
            if (++n == 30) {
                printf("gx2 time: the GPU worked %u us a picture after the present's flush\n", (unsigned)(sum / 30));
                sum = 0;
                n = 0;
            }
        }
    }
    if (!sTvOn) {
        GX2SetTVEnable(TRUE);
        GX2SetDRCEnable(TRUE);
        sTvOn = 1;
    }
    WHERE_FR("present: done");
    sCur = -1;
    sDirty = D_ALL;
    restore();
}

/* ---- read-back ------------------------------------------------------------------------------------------- */
static void *sReadBuf; /* (gx2rt_read's linear copy) */
static uint32_t sReadSize;
int gx2rt_read(int target, uint8_t *rgba, int scaleMilli)
{
    float scale = (float)scaleMilli / 1000.0f;
    GX2Surface lin;
    int x, y;
    if (target < 0 || target >= GX2RT_MAX_TARGETS || !sTgt[target].live) {
        return 0;
    }
    gpu_wait(); /* the frame in flight first: in Cemu the copy below does not wait for the draws queued before it
                   (without this, the shots of an overlapped frame lacked its last draws: sprites, the HUD) */
    target_done(target);
    /* the mode Cemu writes back to memory (as gx2gl reads); tiled -> linear by the GPU */
    surface_init(&lin, sTgt[target].col.surface.width, sTgt[target].col.surface.height, GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8,
                 GX2_SURFACE_USE_TEXTURE, GX2_TILE_MODE_LINEAR_SPECIAL); /* (the target's own size: see copy_fits) */
    /* (one block kept for every read: a block of 4 MB taken and given back every few pictures, with the heap
       nearly full, was followed by a heap fault in the render thread, 2026-12-22) */
    if (sReadSize < lin.imageSize) {
        free(sReadBuf);
        sReadSize = 0;
        if ((sReadBuf = gpu_alloc(lin.alignment, lin.imageSize)) == NULL) {
            return 0;
        }
        sReadSize = lin.imageSize;
    }
    lin.image = sReadBuf;
    WHERE("read: copy + GX2DrawDone");
    GX2CopySurface(&sTgt[target].col.surface, 0, 0, &lin, 0, 0);
    GX2DrawDone();
    WHERE("read: done");
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU, lin.image, lin.imageSize);
    for (y = 0; y < 448; y++) {
        const uint8_t *row = (const uint8_t *)lin.image + (size_t)((y + .5f) * scale) * lin.pitch * 4;
        for (x = 0; x < 512; x++) {
            memcpy(rgba + (y * 512 + x) * 4, row + (size_t)((x + .5f) * scale) * 4, 4);
        }
    }
    restore();
    return 1;
}

/* the TV's last picture as shown (the HUD included), RGBA into rgba (at most maxW x maxH): width << 16 | height, 0 if
   none (returned, not through pointers: the caller is little-endian code) */
int gx2rt_read_tv(uint8_t *rgba, int maxW, int maxH)
{
    int w0, h0, *w = &w0, *h = &h0;
    GX2ColorBuffer *cb = WHBGfxGetTVColourBuffer();
    GX2Surface lin;
    int y;
    if (cb == NULL || (int)cb->surface.width > maxW || (int)cb->surface.height > maxH) {
        return 0;
    }
    gpu_wait();
    surface_init(&lin, (int)cb->surface.width, (int)cb->surface.height, GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8,
                 GX2_SURFACE_USE_TEXTURE, GX2_TILE_MODE_LINEAR_SPECIAL);
    if ((lin.image = gpu_alloc(lin.alignment, lin.imageSize)) == NULL) {
        return 0;
    }
    GX2CopySurface(&cb->surface, 0, 0, &lin, 0, 0);
    GX2DrawDone();
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU, lin.image, lin.imageSize);
    *w = (int)cb->surface.width;
    *h = (int)cb->surface.height;
    for (y = 0; y < *h; y++) {
        memcpy(rgba + (size_t)y * *w * 4, (const uint8_t *)lin.image + (size_t)y * lin.pitch * 4, (size_t)*w * 4);
    }
    free(lin.image);
    restore();
    return w0 << 16 | h0;
}

/* ---- init ------------------------------------------------------------------------------------------------ */
static OSThread *sGx2Thread; /* the thread that set up GX2 (BT4_PROF_RENDER) */
OSThread *gx2rt_thread(void)
{
    return sGx2Thread;
}

int gx2rt_init(const char *dir)
{
    static const uint32_t white = 0xFFFFFFFFu;
    static const char *const kVs[5] = {"gs", "vu0", "vu4", "vu6", "fx"};
    static const char *const kPs[7] = {"gs", "gsnz", "gswb", "outline", "alphakey", "dclut", "present"};
    int i, ok = 1;

    {   /* GX2 is used from the core it was set up on. The render thread (BT3_GS_THREAD=1, a pthread) may run on any
           core: it is pinned to core 2 first (the game's thread is on core 1). A thread already on one core (the
           game's, without the render thread) stays where it is. Unpinned, the GX2 work went to whichever core the
           thread was on: pictures came out black or with most of their draws missing. */
        OSThread *self = OSGetCurrentThread();
        sGx2Thread = self;
        if (OSGetThreadAffinity(self) == OS_THREAD_ATTRIB_AFFINITY_ANY) {
            /* Pinned to the core it is on (core 0 on the console, the game's thread being on core 1), and GX2 set up
               there. On the console a thread moves to another core only when it is next scheduled: asked to go to
               core 2, it set GX2 up on core 0 and then used it from core 2 (1.5 vblanks a second); made to wait
               until it was on core 2, the console stopped in GX2's set-up (first two runs on a Wii U, their logs).
               BT4_GX2_CORE=<n>: another core, waited for. */
            const char *want = getenv("BT4_GX2_CORE");
            int core = want != NULL ? atoi(want) : (int)OSGetCoreId(), tries;
            if (want == NULL && core == 1) { /* not with the game's thread (Cemu, a run started there: 12.8 fps) */
                core = 2;
            }
            OSSetThreadAffinity(self, core == 0 ? OS_THREAD_ATTRIB_AFFINITY_CPU0 : core == 1 ? OS_THREAD_ATTRIB_AFFINITY_CPU1
                                                                                         : OS_THREAD_ATTRIB_AFFINITY_CPU2);
            for (tries = 0; tries < 200 && (int)OSGetCoreId() != core; tries++) {
                OSSleepTicks(OSMillisecondsToTicks(1));
            }
            printf("gx2_rt: the GX2 thread pinned to core %u, priority %d\n", (unsigned)OSGetCoreId(),
                   (int)OSGetThreadPriority(self));
        }
        sGx2Core = (int)OSGetCoreId();
        printf("gx2_rt: GX2 set up on core %d (thread %p, affinity %u)\n", sGx2Core, (void *)self, (unsigned)OSGetThreadAffinity(self));
    }
    WHERE("init: WHBGfxInit");
    if (!WHBGfxInit()) {
        problem("WHBGfxInit failed");
        return 0;
    }
    pool_init();
    for (i = 0; i < 5; i++) {
        ok &= (sVs[i] = load_vs(dir, kVs[i])) != NULL;
    }
    for (i = 0; i < 7; i++) {
        ok &= (sPs[i] = load_ps(dir, kPs[i])) != NULL;
    }
    if (!ok) {
        return 0;
    }
    for (i = 0; i < 4; i++) { /* gs.vert / vu0 / vu4 / vu6 with gs.frag, then with gsnz.frag */
        ok &= make_prog(i, sVs[i], sPs[0], i == 0 ? 1 : 2, "tex", "dateTex", NULL);
        ok &= make_prog(i + 4, sVs[i], sPs[1], i == 0 ? 1 : 2, "tex", "dateTex", NULL);
    }
    ok &= make_prog(GX2RT_PROG_GSWB, sVs[0], sPs[2], 1, "tex", "dateTex", NULL);
    ok &= make_prog(GX2RT_PROG_OUTLINE, sVs[4], sPs[3], 0, "aux", NULL, NULL);
    ok &= make_prog(GX2RT_PROG_KEY, sVs[4], sPs[4], 0, "aux", NULL, NULL);
    ok &= make_prog(GX2RT_PROG_DCLUT, sVs[4], sPs[5], 0, "depthTex", "auxTex", "clutTex");
    ok &= make_prog(GX2RT_PROG_PRESENT, sVs[4], sPs[6], 0, "src", NULL, NULL);
    ok &= make_prog(GX2RT_PROG_TEST, sVs[0], sPs[6], 1, "src", NULL, NULL); /* (test only: a trivial pixel shader for gs.vert's draws) */
    if (!ok || sProg[GX2RT_PROG_PRESENT].pLoc < 0 || sProg[GX2RT_PROG_PRESENT].samp[0] < 0) {
        problem("programs incomplete");
        return 0;
    }
    samplers_init();
    if (!linear_texture(&sWhite, 1, 1) || (sPresentBase = gpu_alloc(GX2_UNIFORM_BLOCK_ALIGNMENT, 2 * 256 * PRESENT_SLOTS)) == NULL) {
        return 0;
    }
    linear_fill(&sWhite, 1, 1, &white);
    if ((sCtx = gpu_alloc(GX2_CONTEXT_STATE_ALIGNMENT, sizeof *sCtx)) == NULL) {
        return 0;
    }
    GX2SetupContextStateEx(sCtx, TRUE);
    copies_make();
    memset(&sWant, 0, sizeof sWant);
    restore();
    /* (with GX2 on another core too: the render thread, BT3_GS_THREAD=1. ProcUI runs that core's release callbacks
       there by themselves, not inside the thread's ProcUISubProcessMessages, and releases the foreground right after
       them: without this the thread drew on and the console crashed on HOME and on exit, in GX2DrawDone or
       GX2Invalidate) */
    ProcUIRegisterCallbackCore(PROCUI_CALLBACK_RELEASE, park_cb, (void *)1000, 1000, (uint32_t)sGx2Core);
    ProcUIRegisterCallbackCore(PROCUI_CALLBACK_RELEASE, park_cb, (void *)0, 0, (uint32_t)sGx2Core);
    printf("gx2: ready: %d programs, TV %ux%u, GamePad %ux%u\n", GX2RT_PROGS, (unsigned)WHBGfxGetTVColourBuffer()->surface.width,
           (unsigned)WHBGfxGetTVColourBuffer()->surface.height, (unsigned)WHBGfxGetDRCColourBuffer()->surface.width,
           (unsigned)WHBGfxGetDRCColourBuffer()->surface.height);
    return sCopiesLive;
}

/* waits until the GPU has done everything sent so far (traces: BT4_GX2_TRACE_FRAME, gs_gx2.c) */
/* (BT4_GPU_PROF: waits for the GPU, microseconds waited; the state is sent again) */
uint32_t gx2rt_drain(void)
{
    OSTime t0 = OSGetTime();
    GX2DrawDone();
    restore();
    return (uint32_t)OSTicksToMicroseconds(OSGetTime() - t0);
}

void gx2rt_finish(void)
{
    OSTime t0 = OSGetTime();
    uint32_t us;
    GX2DrawDone();
    us = (uint32_t)OSTicksToMicroseconds(OSGetTime() - t0);
    printf("gx2 trace: the GPU finished in %u us (submitted %llu, retired %llu)\n", (unsigned)us,
           (unsigned long long)GX2GetLastSubmittedTimeStamp(), (unsigned long long)GX2GetRetiredTimeStamp());
    {
        extern void wpl_log_sync(void); /* wiiu_main.c: onto the card now (a GPU that hangs can stop the console) */
        wpl_log_sync();
    }
    restore();
}
