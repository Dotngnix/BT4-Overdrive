/* WiiU-PORT-LAB: bitfields over little-endian memory (shapes taken from the BT4 decomp headers). On big-endian the
   structs are declared as bitfields_le.py rewrites them; with wpl-le the bytes and values must equal x86. */
#include <stdio.h>
#include <string.h>
typedef unsigned char u8; typedef unsigned int u32; typedef unsigned long long u64;

#ifndef __BIG_ENDIAN__
typedef struct { u32 flags : 31; u32 bound : 1; } Gfx;                  /* gfxm_e.h */
typedef struct { u8 lo : 7; u8 hi : 1; } Capi;                           /* btl_capi_b.h */
typedef struct { u64 x : 16; u64 y : 16; u64 z : 24; u64 f : 8; } Pos; /* eft_t.h */
typedef struct { u32 bit0 : 1; u32 visible : 1; u32 bit2 : 1; u32 fade : 1; u32 bits4 : 12; u32 color : 1;
                 u32 rest : 15; } Obj;                                   /* btl_obj.h (shortened) */
typedef struct { u8 dead : 1; u8 updated : 1; u8 pad; short s; } Task; /* eft_ae.h: a partial unit */

#else /* the form ports/bt4/llvm/bitfields_le.py writes for the PPC build */
typedef struct { u32 bound : 1; u32 flags : 31; } Gfx;
typedef struct { u8 hi : 1; u8 lo : 7; } Capi;
typedef struct { u32 y : 16; u32 x : 16; u32 f : 8; u32 z : 24; } Pos; /* 64-bit unit split in two 32-bit units */
typedef struct { u32 rest : 15; u32 color : 1; u32 bits4 : 12; u32 fade : 1; u32 bit2 : 1; u32 visible : 1; u32 bit0 : 1; } Obj;
typedef struct { u8 : 6; u8 updated : 1; u8 dead : 1; u8 pad; short s; } Task; /* hole -> anonymous padding */
#endif

static void dump(const char *n, const void *p, size_t k) {
    size_t i; printf("%s", n); for (i = 0; i < k; i++) printf(" %02x", ((const unsigned char *)p)[i]); printf("\n");
}

int main(void) {
    static const unsigned char raw[8] = {0x01, 0x02, 0x83, 0x84, 0x05, 0x86, 0x07, 0x88};
    Gfx g; Capi c; Pos p; Obj o; Task t;
    memcpy(&g, raw, sizeof g); memcpy(&c, raw + 2, sizeof c); memcpy(&p, raw, sizeof p); memcpy(&o, raw + 4, sizeof o);
    memcpy(&t, raw, sizeof t);
    printf("read gfx %x %u capi %u %u pos %x %x %x %x\n", g.flags, g.bound, c.lo, c.hi,
           (unsigned)p.x, (unsigned)p.y, (unsigned)p.z, (unsigned)p.f);
    printf("read obj %u %u %u %u %x %u %x task %u %u %u %d\n", o.bit0, o.visible, o.bit2, o.fade, o.bits4, o.color,
           o.rest, t.dead, t.updated, t.pad, t.s);
    memset(&g, 0, sizeof g); g.flags = 0x1234567; g.bound = 1; dump("write gfx", &g, sizeof g);
    memset(&p, 0, sizeof p); p.x = 0xA1B2; p.y = 3; p.z = 0xC0FFEE; p.f = 0x7E; dump("write pos", &p, sizeof p);
    memset(&o, 0, sizeof o); o.visible = 1; o.bits4 = 0xABC; o.rest = 0x4001; dump("write obj", &o, sizeof o);
    memset(&t, 0, sizeof t); t.updated = 1; t.s = -3; dump("write task", &t, sizeof t);
    return 0;
}
