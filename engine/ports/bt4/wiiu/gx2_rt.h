/* WiiU-PORT-LAB: the native GX2 layer under BT4's GX2 back end (gs_gx2.c). GPL-3.0.
 *
 * gs_gx2.c is built WITH the wpl-le pass, like the rest of the GS code, because it reads the frame the capture
 * recorded (gsDraws, gsVerts, ...), which is little-endian in memory. GX2's own structures (GX2Texture, GX2Surface,
 * shaders) are big-endian, so every GX2 call is made in gx2_rt.c, built WITHOUT the pass. Between the two only
 * plain values cross (ints, handles) and pointers to bytes the other side copies as they are; no struct, and no float
 * by value: the game's code is built soft-float (its arguments in integer registers), WUT and this layer hard-float.
 *
 * Byte order the GPU wants: Latte reads uniform blocks and vertex attributes (with GX2_ENDIAN_SWAP_NONE) in
 * little-endian order (docs/GX2_SHADERS.md). The LE code stores exactly that, so the frame's vertices and constants
 * go to the GPU as the capture wrote them. The 32-bit indices are swapped to big-endian in gx2rt_stream_done and drawn
 * as GX2_INDEX_TYPE_U32 (Cemu 2.6 does not handle GX2_INDEX_TYPE_U32_LE; see there).
 *
 * Handles (GsTex): a texture is 1..GX2RT_MAX_TEX; the attachments of a target and the back end's own textures are
 * GX2RT_TARGET(i, kind), GX2RT_DATE_COPY, GX2RT_AUX_COPY, GX2RT_FB(k). 0 is none.
 */
#ifndef WPL_GX2_RT_H
#define WPL_GX2_RT_H
#include <stdint.h>

#define GX2RT_MAX_TEX 8192
#define GX2RT_MAX_TARGETS 24
#define GX2RT_TARGET(i, kind) (0x40000000u | ((uint32_t)(i) << 2) | (uint32_t)(kind)) /* kind: 0 colour, 1 aux, 2 depth */
#define GX2RT_DATE_COPY 0x50000000u
#define GX2RT_AUX_COPY 0x50000001u
#define GX2RT_FB(k) (0x60000000u | (uint32_t)(k))
#define GX2RT_WHITE 0x70000000u /* the 1x1 white texture (0, none, samples it too) */

/* programs: the vertex stage + gs.frag for vu 0..3 (gs.vert, vu0, vu4, vu6); + 4: gsnz.frag; then the others */
enum { GX2RT_PROG_GSWB = 8, GX2RT_PROG_OUTLINE, GX2RT_PROG_KEY, GX2RT_PROG_DCLUT, GX2RT_PROG_PRESENT, GX2RT_PROG_TEST, GX2RT_PROGS }; /* (TEST: gs.vert with present.frag, BT4_GPU_2D=512 only) */

/* per-frame streams the LE side fills (gx2rt_stream): their slot sizes are GPU alignments */
enum { GX2RT_S_VERTS, GX2RT_S_VUVERTS, GX2RT_S_VUIDX, GX2RT_S_PARAMS, GX2RT_S_U, GX2RT_STREAMS };
#define GX2RT_PARAM_STRIDE 256u /* GX2_UNIFORM_BLOCK_ALIGNMENT; one Params block (80 bytes) per draw */
#define GX2RT_U_STRIDE 512u     /* one Vu0Uniform (320 bytes) per slot */

int gx2rt_init(const char *shaderDir);            /* GX2 + scan buffers (WHBGfx), shaders, samplers; 0 = failed */
void gx2rt_targets_resize(int w, int h);          /* the size of every target from now on (GS_W * SCALE, ...) */
void gx2rt_target_mem1(int i); /* (BT4_MAIN_MEM1: the shown buffer's colour into MEM1) */
int gx2rt_target_create(int i);
void gx2rt_target_free(int i);
uint32_t gx2rt_tex_create(uint32_t w, uint32_t h);
int gx2rt_tex_upload(uint32_t tex, uint32_t w, uint32_t h, const void *rgba); /* level 0, RGBA8 bytes */
void gx2rt_tex_free(uint32_t tex);
int gx2rt_tex_slots_left(void);

void gx2rt_frame_begin(void);                     /* a new picture: its own copy of the streams */
void *gx2rt_stream(int which, uint32_t bytes);    /* writable GPU memory for this frame, NULL if out of memory */
void gx2rt_stream_done(int which, uint32_t bytes);
/* the same for a stream of `count` slots of `stride` bytes of which only the first `used` were written: only those
   bytes are written back from the processor's cache (the rest of each slot is padding the GPU never reads) */
void gx2rt_stream_done_slots(int which, uint32_t count, uint32_t stride, uint32_t used);
/* lines [p, p + bytes) of a stream about to be written whole: claimed in the cache without reading memory (dcbz) */
void gx2rt_claim(void *p, uint32_t bytes);
int gx2rt_fps(void); /* pictures presented in the last whole second */
void gx2rt_stream_use(int which, void *p);       /* the frame's data already in GPU-readable memory (no copy) */
void gx2rt_overlay_set(int on); /* on: gs_hud_overlay (gs_gx2.c) is called after the picture is drawn on the TV and on
                                   the GamePad, to draw over it at their resolution (the HUD) with gx2rt_draw */
int gx2rt_read_tv(uint8_t *rgba, int maxW, int maxH); /* the TV's last picture (shots): width << 16 | height */
void gx2rt_bind_target(int i, int clear, int magenta);
void gx2rt_pipe(int prog, uint32_t bkey, uint32_t wmask, int ztst, int zwrite, int shadow, int fx);
void gx2rt_native(int effect);
void gx2rt_blend_color(uint32_t floatBits);     /* the constant, as the bits of a float */
void gx2rt_scissor(int x, int y, int w, int h);
void gx2rt_textures(uint32_t t0, int s0, uint32_t t1, int s1, uint32_t t2, int s2);
void gx2rt_params(uint32_t slot);                 /* Params of the pixel stage = slot of GX2RT_S_PARAMS */
void gx2rt_uniform(uint32_t slot);                /* U of the vertex stage = slot of GX2RT_S_U */
void gx2rt_stencil_clear(void);
void gx2rt_draw(int vu, int topo, uint32_t first, uint32_t count);
void gx2rt_draw_pool(uint32_t first, uint32_t count); /* the chain cache's ring (gs_gx2.c Port_VuPool) */
void gx2rt_pool_set(void *p, uint32_t bytes);
void gx2rt_pool_flush(uint32_t off, uint32_t bytes);
void gx2rt_draw_fx(void);                         /* one full-screen triangle (fx.vert) */
void gx2rt_copy_aux(int target, int toDate, int x, int y, int w, int h);
int gx2rt_fb_upload(int k, const void *rgba);     /* a 1024 x 1024 RGBA8 picture of GS memory (frame buffer k) */
void gx2rt_fb_blit(int k, int target);
void gx2rt_present(int target, int pageAspectMilli); /* the target's 512 x 448 picture to the TV and the GamePad */
void gx2rt_mark_note(const char *what); /* BT4_GPU_MARKS=2: a word on the run the next mark ends */
int gx2rt_marks_on(void); /* BT4_GPU_MARKS: the GPU's own time by kind of draw */
void gx2rt_mark(int kind);
void gx2rt_flush_slots(const void *p, uint32_t count, uint32_t stride, uint32_t used); /* (any core) */
void gx2rt_flush_range(const void *p, uint32_t bytes);                                  /* (any core) */
void gx2rt_stream_gpu(int which, uint32_t bytes); /* a stream flushed so: its length, and the GPU's caches */
void gx2rt_frame_retire(void);                    /* after it: waits for the picture before the one presented */
int gx2rt_read(int target, uint8_t *rgba, int scaleMilli); /* its picture as 512 x 448 RGBA bytes, top row first */
void gx2rt_target_copy(int src, int dst);
uint32_t gx2rt_drain(void);                      /* BT4_GPU_PROF: waits for the GPU, us waited */
void gx2rt_finish(void);                         /* waits for the GPU (traces only) */
uint32_t gx2rt_errors(void);                      /* problems counted so far (logged once each) */

/* BT4_PERF (wiiu_main.c): pictures presented and the longest gap between two (microseconds) since the last call */
void gx2rt_perf_take(uint32_t *presents, uint32_t *maxGapUs);

#endif
