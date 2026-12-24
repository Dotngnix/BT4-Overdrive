/* WiiU-PORT-LAB: the BT4 Wii U port's vector kernels in the processor's paired singles. GPL-3.0.
 *
 * Native code (devkitPPC GCC, hard-float, without the wpl-le pass). The game's memory is little-endian: compiled with
 * the pass, each float went lwbrx / stw / lfs one at a time and back, waiting for the store each time; the matrix
 * product was 850 instructions for 112 operations. Here the operands are all read (lwbrx) into a native copy on the
 * stack, then computed two components at a time, then all written back (stwbrx).
 *
 * Exact, for the reason given at Port_FastMtxApply (port/src/plat_fastvec.c): the PS2 cuts each product and sum at 24
 * bits, which is what this processor does rounding toward zero (FPSCR RN = 1), as long as nothing leaves the ordinary
 * range; every operand is checked first, in integers, to be a true zero or of exponent 96..180. Anything else: 0 is
 * returned, nothing written, and the caller goes its long way. No fused multiply-adds: they would cut once, not twice.
 * BT4_FASTVEC_CHECK=1: the callers run both ways and compare. BT4_PS_VEC=0: never used (BT4_RZ=0, Cemu, implies it).
 *
 * Only f0-f13 are used (volatile): the ABI's callee-saved registers keep just their first single.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static int vec_ready(void)
{
    static int ready = -1;
    if (ready < 0) {
        const char *ps = getenv("BT4_PS_VEC"), *rz = getenv("BT4_RZ");
        uint32_t gqr0 = 1;
        if ((ps != NULL && atoi(ps) == 0) || (rz != NULL && atoi(rz) == 0)) {
            ready = 0;
            return 0;
        }
        __asm__ volatile("mfspr %0,896" : "=r"(gqr0)); /* UGQR0: psq_l / psq_st with it move plain singles when it is 0 */
        ready = gqr0 == 0;
        printf("BT4 Wii U: paired-single vectors %s (GQR0 %08X)\n", ready ? "on" : "OFF", (unsigned)gqr0);
    }
    return ready;
}

/* n little-endian words to native ones; 0 if all are true zeros or of exponent 96..180 */
static inline __attribute__((always_inline)) uint32_t take(uint32_t *d, const uint32_t *s, uint32_t n)
{
    uint32_t bad = 0, i;
#pragma GCC unroll 4
    for (i = 0; i < n; i++) {
        uint32_t w = __builtin_bswap32(s[i]), t = w << 1;
        d[i] = w;
        bad |= t & (0u - (uint32_t)(t - (96u << 24) >= (85u << 24))); /* (a zero adds nothing) */
    }
    return bad;
}

static inline __attribute__((always_inline)) void give(uint32_t *d, const uint32_t *s, uint32_t n)
{
    uint32_t i;
#pragma GCC unroll 4
    for (i = 0; i < n; i++) {
        d[i] = __builtin_bswap32(s[i]);
    }
}

#define FREGS "fr0", "fr1", "fr2", "fr3", "fr4", "fr5", "fr6", "fr7", "fr8", "fr9", "fr10", "fr11", "fr12", "fr13"

/* f0-f7: the four rows (xy, zw); %1 + o: a vector; to %2 + o: ((r0 * x + r1 * y) + r2 * z) + r3 * w */
#define ROWS "psq_l 0,0(%0),0,0\n psq_l 1,8(%0),0,0\n psq_l 2,16(%0),0,0\n psq_l 3,24(%0),0,0\n" \
             "psq_l 4,32(%0),0,0\n psq_l 5,40(%0),0,0\n psq_l 6,48(%0),0,0\n psq_l 7,56(%0),0,0\n"
#define APPLY(o, p)                                                                                    \
    "psq_l 8," #o "(%1),0,0\n psq_l 9," #p "(%1),0,0\n"                                                \
    "ps_muls0 10,0,8\n ps_muls0 11,1,8\n ps_muls1 12,2,8\n ps_muls1 13,3,8\n"                          \
    "ps_add 10,10,12\n ps_add 11,11,13\n ps_muls0 12,4,9\n ps_muls0 13,5,9\n"                          \
    "ps_add 10,10,12\n ps_add 11,11,13\n ps_muls1 12,6,9\n ps_muls1 13,7,9\n"                          \
    "ps_add 10,10,12\n ps_add 11,11,13\n psq_st 10," #o "(%2),0,0\n psq_st 11," #p "(%2),0,0\n"

/* Mtx_MulVec4's product (src/port/vu0_b.c mtx_apply): r four rows, v and out four singles; out may be v or a row */
int Port_VecMtxApply(const uint32_t *r, const uint32_t *v, uint32_t *out)
{
    uint32_t m[16] __attribute__((aligned(8))), x[4] __attribute__((aligned(8))), o[4] __attribute__((aligned(8)));
    if (!vec_ready() || (take(m, r, 16) | take(x, v, 4))) {
        return 0;
    }
    __asm__ volatile("mtfsfi 7,1\n" ROWS APPLY(0, 8) "mtfsfi 7,0" : : "b"(m), "b"(x), "b"(o) : "memory", FREGS);
    give(out, o, 4);
    return 1;
}

/* Mtx_Mul (src/port/vu0_a.c): row i of dst = a applied to row i of b; dst may be a or b */
int Port_VecMtxMul(uint32_t *dst, const uint32_t *a, const uint32_t *b)
{
    uint32_t m[16] __attribute__((aligned(8))), x[16] __attribute__((aligned(8))), o[16] __attribute__((aligned(8)));
    if (!vec_ready() || (take(m, a, 16) | take(x, b, 16))) {
        return 0;
    }
    __asm__ volatile("mtfsfi 7,1\n" ROWS APPLY(0, 8) APPLY(16, 24) APPLY(32, 40) APPLY(48, 56) "mtfsfi 7,0"
                     : : "b"(m), "b"(x), "b"(o) : "memory", FREGS);
    give(dst, o, 16);
    return 1;
}

/* out[i] = Vec3_LengthSq(p - q[i]), n <= 8: (dx * dx + dy * dy) + dz * dz. (A difference that is not zero is at least
   2^-54, so its square is an ordinary number.) */
int Port_VecDistSq(const uint32_t *p, const uint32_t *q, uint32_t n, uint32_t *out)
{
    uint32_t a[4] __attribute__((aligned(8))), b[32] __attribute__((aligned(8))), o[8], i, bad;
    const uint32_t *s = b;
    uint32_t *d = o;
    if (n == 0 || n > 8 || !vec_ready()) {
        return 0;
    }
    bad = take(a, p, 3);
    for (i = 0; i < n; i++) {
        bad |= take(b + 4 * i, q + 4 * i, 3);
    }
    if (bad) {
        return 0;
    }
    __asm__ volatile("mtctr %3\n mtfsfi 7,1\n psq_l 0,0(%2),0,0\n lfs 1,8(%2)\n"
                     "1: psq_l 2,0(%0),0,0\n lfs 3,8(%0)\n addi %0,%0,16\n"
                     "ps_sub 2,0,2\n fsubs 3,1,3\n ps_mul 2,2,2\n fmuls 3,3,3\n"
                     "ps_sum0 2,2,2,2\n fadds 2,2,3\n stfs 2,0(%1)\n addi %1,%1,4\n bdnz 1b\n mtfsfi 7,0"
                     : "+b"(s), "+b"(d) : "b"(a), "r"(n) : "memory", "ctr", "fr0", "fr1", "fr2", "fr3");
    give(out, o, n);
    return 1;
}

/* a single's order as the PS2 compares it: a signed integer, both zeros equal */
static inline int32_t order(uint32_t u)
{
    return (int32_t)u < 0 ? -(int32_t)(u & 0x7FFFFFFFu) : (int32_t)u;
}

/* BtlObj_UpdateBounds (src/battle/btl_obj.c): the eight corners (+-e.x, +-e.y, +-e.z, 1) through the matrix of rows
   m[0..2] and translation c, each added to the box (min xyz, max xyz) in the game's order, as ColBox_AddPoint does:
   a side changes only for a point strictly beyond it. The corners share their nine products. */
int Port_VecBoxCorners(uint32_t *box, const uint32_t *m, const uint32_t *c, const uint32_t *e)
{
    uint32_t r[16] __attribute__((aligned(8))), x[4] __attribute__((aligned(8))), o[32] __attribute__((aligned(8)));
    uint32_t i, k;
    if (!vec_ready() || (take(r, m, 12) | take(r + 12, c, 4) | take(x, e, 3))) {
        return 0;
    }
    x[3] = 0;
    /* f0/1, f2/3, f4/5: the products with e.x, e.y, e.z (xy, zw); f8/9: (+-x) + (+-y); f10/11 + z, f12/13 - z */
#define SIGNS(o0, o1, o2, o3)                                                                          \
    "ps_add 10,8,4\n ps_add 11,9,5\n ps_sub 12,8,4\n ps_sub 13,9,5\n"                                  \
    "ps_add 10,10,6\n ps_add 11,11,7\n ps_add 12,12,6\n ps_add 13,13,7\n"                              \
    "psq_st 10," #o0 "(%2),0,0\n psq_st 11," #o1 "(%2),0,0\n psq_st 12," #o2 "(%2),0,0\n psq_st 13," #o3 "(%2),0,0\n"
    __asm__ volatile("mtfsfi 7,1\n" ROWS "psq_l 8,0(%1),0,0\n psq_l 9,8(%1),0,0\n"
                     "ps_muls0 0,0,8\n ps_muls0 1,1,8\n ps_muls1 2,2,8\n ps_muls1 3,3,8\n ps_muls0 4,4,9\n ps_muls0 5,5,9\n"
                     "ps_add 8,0,2\n ps_add 9,1,3\n" SIGNS(0, 8, 64, 72)      /* + + */
                     "ps_sub 8,2,0\n ps_sub 9,3,1\n" SIGNS(16, 24, 80, 88)    /* - + */
                     "ps_sub 8,0,2\n ps_sub 9,1,3\n" SIGNS(32, 40, 96, 104)   /* + - */
                     "ps_neg 0,0\n ps_neg 1,1\n ps_sub 8,0,2\n ps_sub 9,1,3\n" SIGNS(48, 56, 112, 120) /* - - */
                     "mtfsfi 7,0" : : "b"(r), "b"(x), "b"(o) : "memory", FREGS);
#undef SIGNS
    for (k = 0; k < 3; k++) {
        uint32_t lo = __builtin_bswap32(box[k]), hi = __builtin_bswap32(box[3 + k]);
        int32_t kl = order(lo), kh = order(hi);
        for (i = 0; i < 8; i++) {
            uint32_t u = o[4 * i + k];
            int32_t ku = order(u);
            if (ku < kl) {
                kl = ku;
                lo = u;
            }
            if (kh < ku) {
                kh = ku;
                hi = u;
            }
        }
        box[k] = __builtin_bswap32(lo);
        box[3 + k] = __builtin_bswap32(hi);
    }
    return 1;
}
