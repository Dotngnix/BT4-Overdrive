/* WiiU-PORT-LAB: floating-point calling convention bridge for the Wii U build of BT4. GPL-3.0.
 *
 * The game's code is compiled -msoft-float (ppc_headless.py): its PS2 objects need it, because their float
 * arithmetic becomes calls (__addsf3, ...) that are renamed to the PS2 float unit's emulation (softfloat_ps2.c), and
 * one calling convention for the whole program follows. Under -msoft-float a float travels in one integer register,
 * a double in two (r3:r4, r5:r6, ...), results the same way.
 *
 * devkitPPC has no soft-float multilib: its libgcc, newlib and libm are hard-float (floats in f1, f2, ...). Every
 * call from the soft-float objects into them with a float or a double argument or result passes garbage: the IEEE
 * helpers of the port's own code (__adddf3, __mulsf3, __fixdfsi, ...; libgcc's take f1/f2) and the C library's
 * float functions (sqrt, sin, pow, strtod, atof, ...). This was found when the GX2 back end computed its target size
 * as 0 (GS_W * SCALE through libgcc's __mulsf3).
 *
 * This file is compiled HARD-float (devkitPPC GCC) and defines, for each such function F, wpl_sf_F with the
 * soft-float convention spelled out in integers: a float is its bits as uint32_t, a double its bits as uint64_t
 * (the 32-bit PowerPC ABI passes a uint64_t in the same register pair as soft-float passes a double). The link
 * (ppc_headless.py) renames F to wpl_sf_F in the soft-float objects only; libgcc and newlib stay what the
 * hard-float code (newlib itself, gx2_rt.c) calls.
 *
 * Arithmetic is the FPU's: IEEE 754, round to nearest, as compiler-rt's soft-float routines and x86-64's SSE give.
 * Built with -ffp-contract=off (no fused multiply-add). The 64-bit integer conversions are written out here instead
 * of with C casts: on 32-bit PowerPC those casts are themselves calls into libgcc (__fixdfdi, __floatdidf). The
 * build checks that this object calls no such helper.
 */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef uint32_t sf;  /* a float, as soft-float passes it */
typedef uint64_t sd;  /* a double, as soft-float passes it */

static inline float F(sf x) { float f; memcpy(&f, &x, 4); return f; }
static inline double D(sd x) { double d; memcpy(&d, &x, 8); return d; }
static inline sf SF(float f) { sf x; memcpy(&x, &f, 4); return x; }
static inline sd SD(double d) { sd x; memcpy(&x, &d, 8); return x; }

/* ---- the compiler's IEEE helpers ---------------------------------------------------------------------------- */
sd wpl_sf___adddf3(sd a, sd b) { return SD(D(a) + D(b)); }
sd wpl_sf___subdf3(sd a, sd b) { return SD(D(a) - D(b)); }
sd wpl_sf___muldf3(sd a, sd b) { return SD(D(a) * D(b)); }
sd wpl_sf___divdf3(sd a, sd b) { return SD(D(a) / D(b)); }
sd wpl_sf___negdf2(sd a) { return a ^ 0x8000000000000000ull; }
sf wpl_sf___addsf3(sf a, sf b) { return SF(F(a) + F(b)); }
sf wpl_sf___subsf3(sf a, sf b) { return SF(F(a) - F(b)); }
sf wpl_sf___mulsf3(sf a, sf b) { return SF(F(a) * F(b)); }
sf wpl_sf___divsf3(sf a, sf b) { return SF(F(a) / F(b)); }
sf wpl_sf___negsf2(sf a) { return a ^ 0x80000000u; }
sd wpl_sf___extendsfdf2(sf a) { return SD((double)F(a)); }
sf wpl_sf___truncdfsf2(sd a) { return SF((float)D(a)); }

/* comparisons, as libgcc / compiler-rt define them: eq/ne/lt/le give 1 when unordered, gt/ge give -1 */
static int cmp(double a, double b, int unordered) { return a != a || b != b ? unordered : a < b ? -1 : a > b ? 1 : 0; }
int wpl_sf___eqdf2(sd a, sd b) { return cmp(D(a), D(b), 1); }
int wpl_sf___nedf2(sd a, sd b) { return cmp(D(a), D(b), 1); }
int wpl_sf___ltdf2(sd a, sd b) { return cmp(D(a), D(b), 1); }
int wpl_sf___ledf2(sd a, sd b) { return cmp(D(a), D(b), 1); }
int wpl_sf___gtdf2(sd a, sd b) { return cmp(D(a), D(b), -1); }
int wpl_sf___gedf2(sd a, sd b) { return cmp(D(a), D(b), -1); }
int wpl_sf___unorddf2(sd a, sd b) { return D(a) != D(a) || D(b) != D(b); }
int wpl_sf___eqsf2(sf a, sf b) { return cmp(F(a), F(b), 1); }
int wpl_sf___nesf2(sf a, sf b) { return cmp(F(a), F(b), 1); }
int wpl_sf___ltsf2(sf a, sf b) { return cmp(F(a), F(b), 1); }
int wpl_sf___lesf2(sf a, sf b) { return cmp(F(a), F(b), 1); }
int wpl_sf___gtsf2(sf a, sf b) { return cmp(F(a), F(b), -1); }
int wpl_sf___gesf2(sf a, sf b) { return cmp(F(a), F(b), -1); }
int wpl_sf___unordsf2(sf a, sf b) { return F(a) != F(a) || F(b) != F(b); }

/* ---- conversions -------------------------------------------------------------------------------------------- */
static const double k2p31 = 2147483648.0, k2p32 = 4294967296.0;

/* truncation of 0 <= a < 2^32 to uint32 with the signed conversion only (fctiwz) */
static uint32_t trunc_u32(double a)
{
    return a >= k2p31 ? (uint32_t)(int32_t)(a - k2p31) + 0x80000000u : (uint32_t)(int32_t)a;
}
/* truncation of 0 <= a < 2^64 to uint64 */
static uint64_t trunc_u64(double a)
{
    double hi = (double)trunc_u32(a / k2p32); /* (a / 2^32 is exact; its integer part) */
    uint32_t h = trunc_u32(a / k2p32);
    return ((uint64_t)h << 32) | trunc_u32(a - hi * k2p32); /* (both exact) */
}
/* int64 / uint64 -> double, rounded once: hi * 2^32 and lo are exact doubles, one addition rounds */
static double from_parts(int32_t hi, uint32_t lo)
{
    double l = (double)(int32_t)(lo >> 1) * 2.0 + (double)(int32_t)(lo & 1); /* lo, exactly, by signed conversions */
    return (double)hi * k2p32 + l;
}
static double from_u64(uint64_t u)
{
    double h = (double)(int32_t)(uint32_t)(u >> 33) * 2.0 + (double)(int32_t)((u >> 32) & 1); /* u >> 32, exactly */
    uint32_t lo = (uint32_t)u;
    return h * k2p32 + ((double)(int32_t)(lo >> 1) * 2.0 + (double)(int32_t)(lo & 1));
}
/* 64-bit integer -> float without double rounding: above 2^53 the bits shifted out are kept as a sticky bit (round
   to odd), so the one rounding to 24 bits is correct */
static float u64_to_float(uint64_t u)
{
    int e = 0;
    uint64_t sticky = 0;
    if (u < (1ull << 53)) {
        return (float)from_u64(u); /* exact as a double: one rounding (the ldexp below was 3 % of the game thread) */
    }
    while (u >= (1ull << 53)) {
        sticky |= u & 1;
        u >>= 1;
        e++;
    }
    return (float)ldexp(from_u64(u | sticky), e);
}

int32_t wpl_sf___fixdfsi(sd a) { return (int32_t)D(a); }
uint32_t wpl_sf___fixunsdfsi(sd a) { double d = D(a); return d <= 0.0 ? 0 : trunc_u32(d); }
int32_t wpl_sf___fixsfsi(sf a) { return (int32_t)F(a); }
uint32_t wpl_sf___fixunssfsi(sf a) { double d = F(a); return d <= 0.0 ? 0 : trunc_u32(d); }
int64_t wpl_sf___fixdfdi(sd a) { double d = D(a); return d < 0.0 ? -(int64_t)trunc_u64(-d) : (int64_t)trunc_u64(d); }
uint64_t wpl_sf___fixunsdfdi(sd a) { double d = D(a); return d <= 0.0 ? 0 : trunc_u64(d); }
int64_t wpl_sf___fixsfdi(sf a) { return wpl_sf___fixdfdi(SD((double)F(a))); }
uint64_t wpl_sf___fixunssfdi(sf a) { return wpl_sf___fixunsdfdi(SD((double)F(a))); }
sd wpl_sf___floatsidf(int32_t i) { return SD((double)i); }
sd wpl_sf___floatunsidf(uint32_t u) { return SD((double)(int32_t)(u >> 1) * 2.0 + (double)(int32_t)(u & 1)); }
sf wpl_sf___floatsisf(int32_t i) { return SF((float)(double)i); } /* (an int32 is exact as a double: one rounding) */
sf wpl_sf___floatunsisf(uint32_t u) { return SF((float)D(wpl_sf___floatunsidf(u))); }
sd wpl_sf___floatdidf(int64_t i) { return SD(from_parts((int32_t)(i >> 32), (uint32_t)i)); }
sd wpl_sf___floatundidf(uint64_t u) { return SD(from_u64(u)); }
sf wpl_sf___floatdisf(int64_t i) { return SF(i < 0 ? -u64_to_float(0 - (uint64_t)i) : u64_to_float((uint64_t)i)); }
sf wpl_sf___floatundisf(uint64_t u) { return SF(u64_to_float(u)); }

/* ---- the C library's float functions ------------------------------------------------------------------------ */
#define D1(f) sd wpl_sf_##f(sd a) { return SD(f(D(a))); }
#define D2(f) sd wpl_sf_##f(sd a, sd b) { return SD(f(D(a), D(b))); }
#define F1(f) sf wpl_sf_##f(sf a) { return SF(f(F(a))); }
#define F2(f) sf wpl_sf_##f(sf a, sf b) { return SF(f(F(a), F(b))); }
D1(acos) D1(asin) D1(atan) D1(ceil) D1(cos) D1(cosh) D1(exp) D1(exp2) D1(fabs) D1(floor) D1(log) D1(log10) D1(log2)
D1(round) D1(sin) D1(sinh) D1(sqrt) D1(tan) D1(tanh) D1(trunc) D1(cbrt) D1(rint) D1(nearbyint)
D2(atan2) D2(fmax) D2(fmin) D2(fmod) D2(pow) D2(hypot) D2(copysign)
F1(acosf) F1(asinf) F1(atanf) F1(ceilf) F1(cosf) F1(expf) F1(exp2f) F1(fabsf) F1(floorf) F1(logf) F1(log10f) F1(log2f)
F1(roundf) F1(sinf) F1(sqrtf) F1(tanf) F1(truncf) F1(rintf)
F2(atan2f) F2(fmaxf) F2(fminf) F2(fmodf) F2(powf) F2(hypotf) F2(copysignf)
sd wpl_sf_frexp(sd a, int *e) { return SD(frexp(D(a), e)); }
sd wpl_sf_ldexp(sd a, int e) { return SD(ldexp(D(a), e)); }
sf wpl_sf_ldexpf(sf a, int e) { return SF(ldexpf(F(a), e)); }
sd wpl_sf_modf(sd a, sd *ip) { double i, r = modf(D(a), &i); *ip = SD(i); return SD(r); }
long wpl_sf_lround(sd a) { return lround(D(a)); }
long wpl_sf_lroundf(sf a) { return lroundf(F(a)); }
long wpl_sf_lrint(sd a) { return lrint(D(a)); }
long wpl_sf_lrintf(sf a) { return lrintf(F(a)); }
sd wpl_sf_atof(const char *s) { return SD(atof(s)); }
sd wpl_sf_strtod(const char *s, char **end) { return SD(strtod(s, end)); }
sf wpl_sf_strtof(const char *s, char **end) { return SF(strtof(s, end)); }
