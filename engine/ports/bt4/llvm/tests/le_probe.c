/* WiiU-PORT-LAB: wpl-le regression probe. Prints values that depend on byte order; the output of the PPC32
   build with the wpl-le pass must equal the x86 output. `le_probe w FILE` writes the LE data file it reads. */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef struct { unsigned short a; short b; unsigned int c; float f; double d; long long q; } Rec;
typedef union { unsigned int w; unsigned char b[4]; float f; } Word;

static int gInts[4] = {1, 0x12345678, -2, 0x7FFF};
static float gFloats[2] = {1.5f, -0.25f};
static const char *gNames[3] = {"goku", "vegeta", "piccolo"};
static int *gIntPtr = &gInts[1];
struct Node { int id; struct Node *next; const char *name; };
static struct Node gN2 = {2, 0, "two"};
static struct Node gN1 = {1, &gN2, "one"};
static unsigned short gHalf[3] = {0xABCD, 1, 0xFFFE};

static unsigned sum(int n, ...) {
    va_list ap; unsigned s = 0; int i;
    va_start(ap, n);
    for (i = 0; i < n; i++) s = s * 31u + (unsigned)va_arg(ap, int);
    va_end(ap);
    return s;
}
static double dsum(int n, ...) {
    va_list ap; double s = 0; int i;
    va_start(ap, n);
    for (i = 0; i < n; i++) s += va_arg(ap, double);
    va_end(ap);
    return s;
}

int main(int argc, char **argv) {
    static const unsigned char raw[] = { /* Rec in PS2 (LE) order */
        0x34,0x12, 0xFE,0xFF, 0x78,0x56,0x34,0x12, 0x00,0x00,0xC0,0x3F, 0,0,0,0, 0,0,0,0,0,0,0xF0,0x3F,
        0x08,0x07,0x06,0x05,0x04,0x03,0x02,0x01};
    Rec r; Word w; FILE *fp; struct Node *n; char buf[64]; int i; unsigned h = 0;
    if (argc > 2 && !strcmp(argv[1], "w")) { fp = fopen(argv[2], "wb"); fwrite(raw, 1, sizeof(raw), fp); fclose(fp); return 0; }
    memset(&r, 0, sizeof r);
    if (argc > 1 && (fp = fopen(argv[1], "rb")) != NULL) { /* layout: a b c f [pad] d q on both targets? read field-wise */
        unsigned char d[sizeof(raw)]; fread(d, 1, sizeof d, fp); fclose(fp);
        memcpy(&r.a, d, 2); memcpy(&r.b, d + 2, 2); memcpy(&r.c, d + 4, 4); memcpy(&r.f, d + 8, 4);
        memcpy(&r.d, d + 16, 8); memcpy(&r.q, d + 24, 8);
    }
    printf("rec a=%04x b=%d c=%08x f=%g d=%g q=%016llx\n", r.a, r.b, r.c, r.f, r.d, (unsigned long long)r.q);
    w.w = 0x11223344u; printf("union b0=%02x b3=%02x\n", w.b[0], w.b[3]);
    w.b[0] = 0; w.b[1] = 0; w.b[2] = 0x80; w.b[3] = 0x3F; printf("union f=%g\n", w.f);
    printf("ints %d %x %d %x ptr=%x\n", gInts[0], gInts[1], gInts[2], gInts[3], *gIntPtr);
    printf("floats %g %g half %x %x %x\n", gFloats[0], gFloats[1], gHalf[0], gHalf[1], gHalf[2]);
    for (i = 0; i < 3; i++) printf("name%d %s\n", i, gNames[i]);
    for (n = &gN1; n; n = n->next) printf("node %d %s\n", n->id, n->name);
    printf("vsum %u dsum %g\n", sum(4, 1, -2, 300000, 7), dsum(3, 0.5, 1.25, -4.0));
    snprintf(buf, sizeof buf, "%d/%s/%.2f", 42, "x", 3.5); printf("snprintf %s\n", buf);
    for (i = 0; i < (int)sizeof(raw); i++) h = h * 131u + ((unsigned char *)&r)[i % sizeof r] * 0u + raw[i];
    printf("hash %08x\n", h);
    return 0;
}
