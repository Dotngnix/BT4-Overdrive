/* WiiU-PORT-LAB: the BT4 Wii U port's copy loop for texture uploads into the emulated GS memory. GPL-3.0.
 *
 * Native code (devkitPPC GCC, hard-float, without the wpl-le pass), called from port/src/gs/gs_core.c transfer_data
 * (patch 0015) for the PSMCT32 uploads, where it stands in for its own eight-pixel loop: the same bytes to the same
 * places. A fight's heavy scenes upload ~2 MB of textures a tick; that loop was 14.5 % of the render thread.
 *
 * Eight pixels from x (a multiple of 8) are one row of a 32-bit block, whose words lie at +0 1 | 4 5 | 8 9 | 12 13
 * from the row's first (kCol32): four 8-byte pieces. Each is moved with one floating-point load and store (lfd /
 * stfd), as PowerPC memcpy routines do: they carry the 64 bits unchanged, NaN patterns included, and halve the
 * loads and stores of 32-bit word copies. The bytes are copied as they are, so the little-endian layout of the
 * emulated GS memory does not matter here. Only the column table, a uint16_t array in that layout, is read
 * byte-reversed.
 *
 *   vram   the emulated GS memory (1 M words)       base, x  the row's block base and first pixel, as gs_core.c
 *   in     the row's column table (64 entries)      q        the source pixels (4 bytes each), 4-byte aligned
 *   n8     how many groups of 8 pixels
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>


typedef double __attribute__((may_alias, aligned(4))) Piece;

volatile uint32_t gUploadCt32Bytes; /* (BT4_PERF: texture bytes through here, shown and reset each second) */

void Port_Ct32Run8(uint32_t *vram, uint32_t base, uint32_t x, const uint16_t *in, const uint8_t *q, uint32_t n8)
{
    gUploadCt32Bytes += n8 * 32;
    for (; n8 != 0; n8--, x += 8, q += 32) {
        Piece *d = (Piece *)&vram[(base + ((x >> 6) << 11) + __builtin_bswap16(in[x & 63])) & 0xFFFFF];
        const Piece *s = (const Piece *)q;
        Piece a = s[0], b = s[1], c = s[2], e = s[3];
        d[0] = a;
        d[2] = b;
        d[4] = c;
        d[6] = e;
    }
}


/* The lines wholly inside [dst, dst + n) claimed with dcbz (zeroed without reading them from memory): for an array
   the caller is about to fill there and has not written before this frame (the frame's index array, gs_draw.c
   GsGpu_DrawVu*: its stores were ~3 % of the render thread's time in drawn lists, each new line first read from
   memory). The lines only partly covered are left alone. MEM2 only, as Port_CopyFresh. */
void Port_ClaimFresh(void *dst, uint32_t n)
{
    uintptr_t d = (uintptr_t)dst, e = d + n, a = (d + 31u) & ~(uintptr_t)31u;
    if (n < 32 || d < 0x10000000u || e > 0x50000000u) {
        return;
    }
    for (; a + 32u <= e; a += 32u) {
        __asm__ volatile("dcbz 0,%0" ::"r"(a) : "memory");
    }
}

/* A copy into memory nobody has read yet this frame, appended to (the frame's vertex arrays, gs_draw.c
   GsGpu_DrawVu0/4): each destination line wholly inside the copy is claimed with dcbz, so the processor does not
   first read from memory the line it is about to overwrite (Espresso allocates on a write miss; there is no
   hardware prefetch). Lines only partly covered (the first and last, which may hold the vertices before) are left
   to the ordinary copy. Only for MEM2, which is cacheable (dcbz faults on uncached memory); the source must not
   overlap (it never does: VU memory into the frame's arrays). */
void Port_CopyFresh(void *dst, const void *src, uint32_t n)
{
    uintptr_t d = (uintptr_t)dst, e = d + n, a = (d + 31u) & ~(uintptr_t)31u;
    if (n < 64 || d < 0x10000000u || e > 0x50000000u) {
        __builtin_memcpy(dst, src, n);
        return;
    }
    while (a + 32u <= e) {
        uintptr_t stop = a + 1024u < e ? a + 1024u : (e & ~(uintptr_t)31u), p;
        for (p = a; p < stop; p += 32u) {
            __asm__ volatile("dcbz 0,%0" ::"r"(p) : "memory");
        }
        a = stop;
        /* copy everything up to the claimed lines' end (from where the last copy stopped) */
        __builtin_memcpy((void *)d, (const char *)src + (d - (uintptr_t)dst), stop - d);
        d = stop;
    }
    if (d < e) {
        __builtin_memcpy((void *)d, (const char *)src + (d - (uintptr_t)dst), e - d);
    }
}

/* A 64-bit hash of n bytes (n a multiple of 4; gs_core.c's deferred texture uploads key their data on it): two
   32-bit lanes, even words in one and odd words in the other, the same value however the words are fed in.
   Large inputs are read through the locked cache, filled by DMA in 4 KB bursts: on the console reading 8 MB
   plainly runs at ~290 MB/s (a cache line at a time; dcbt ahead made it slower, ~170), through the locked cache at
   ~870. The locked cache is the core's, and DMA into it is set up for one thread: the first one to hash, when it
   is bound to a single core (the game thread). */
typedef struct { uint32_t a, b, odd; } Hash64;
static inline void hash_words(Hash64 *h, const uint32_t *w, uint32_t n)
{
    uint32_t a = h->a, b = h->b, k = 0;
    if (h->odd && n != 0) {
        b = (b ^ w[0]) * 2246822519u;
        k = 1;
    }
    for (; k + 8 <= n; k += 8) {
        a = (a ^ w[k]) * 16777619u;
        b = (b ^ w[k + 1]) * 2246822519u;
        a = (a ^ w[k + 2]) * 16777619u;
        b = (b ^ w[k + 3]) * 2246822519u;
        a = (a ^ w[k + 4]) * 16777619u;
        b = (b ^ w[k + 5]) * 2246822519u;
        a = (a ^ w[k + 6]) * 16777619u;
        b = (b ^ w[k + 7]) * 2246822519u;
    }
    for (; k + 2 <= n; k += 2) {
        a = (a ^ w[k]) * 16777619u;
        b = (b ^ w[k + 1]) * 2246822519u;
    }
    if (k < n) {
        a = (a ^ w[k]) * 16777619u;
    }
    h->a = a;
    h->b = b;
    h->odd = (h->odd + n) & 1;
}

/* (coreinit's, declared here: this file is built without the wut headers) */
extern int LCHardwareIsAvailable(void);
extern void *LCAlloc(uint32_t bytes);
extern void LCDealloc(void *p);
extern int LCEnableDMA(void);
extern void DCStoreRange(const void *p, uint32_t bytes);
extern void *OSGetCurrentThread(void);
extern uint32_t OSGetThreadAffinity(void *thread);
extern void LCLoadDMABlocks(void *lc, const void *mem, uint32_t blocks);
extern void LCWaitDMAQueue(uint32_t length);
extern uint32_t OSGetCoreId(void);
/* one per core (the locked cache is the core's), for the one thread bound to that core that asked first */
static uint32_t *sLcCore[3];
static void *sLcThread[3];
static int sLcState[3]; /* 0 not tried, 1 ready, -1 not available */
#define sLc sLcCore[OSGetCoreId() % 3]

static int lc_ready(void)
{
    uint32_t core = OSGetCoreId() % 3;
    if (sLcState[core] == 0) {
        void *t = OSGetCurrentThread();
        uint32_t aff = (uint32_t)OSGetThreadAffinity(t) & 7;
        sLcState[core] = -1;
        if ((getenv("BT4_LC") == NULL || atoi(getenv("BT4_LC")) != 0) && aff == (1u << core) && LCHardwareIsAvailable() &&
            (sLcCore[core] = LCAlloc(16384)) != NULL) {
            if (LCEnableDMA()) {
                sLcThread[core] = t;
                sLcState[core] = 1;
            } else {
                LCDealloc(sLcCore[core]);
                sLcCore[core] = NULL;
            }
        }
        printf("BT4 Wii U: locked cache on core %u: %s (thread affinity %u)\n", (unsigned)core, sLcState[core] > 0 ? "yes" : "no", (unsigned)aff);
    }
    return sLcState[core] > 0 && OSGetCurrentThread() == sLcThread[core];
}

static uint64_t hash_plain(const void *src, uint32_t n)
{
    Hash64 h = {2166136261u, 0x9E3779B9u ^ n, 0};
    hash_words(&h, (const uint32_t *)src, n / 4);
    h.b ^= h.a * 3266489917u;
    return (uint64_t)h.a << 32 | h.b;
}

uint64_t Port_Hash64(const void *src, uint32_t n)
{
    Hash64 h = {2166136261u, 0x9E3779B9u ^ n, 0};
    const uint8_t *p = (const uint8_t *)src;
    uint32_t head, mid, off, chunk = 4096;
    static int check = -1;
    if (n < 8192 || !lc_ready()) {
        return hash_plain(src, n);
    }
    head = (uint32_t)(-(uintptr_t)p & 31); /* (to a 32-byte boundary: DMA moves whole cache lines) */
    mid = (n - head) & ~31u;
    hash_words(&h, (const uint32_t *)p, head / 4);
    p += head;
    DCStoreRange(p, mid); /* (DMA reads memory: what the processor still holds dirty is written first) */
    LCLoadDMABlocks(sLc, p, mid >= chunk ? 0 : mid / 32);
    for (off = 0; off < mid; off += chunk) {
        uint32_t *cur = sLc + ((off / chunk) & 1) * (chunk / 4), len = mid - off < chunk ? mid - off : chunk;
        if (off + chunk < mid) {
            uint32_t next = mid - off - chunk < chunk ? mid - off - chunk : chunk;
            LCLoadDMABlocks(sLc + (((off / chunk) + 1) & 1) * (chunk / 4), p + off + chunk, next == chunk ? 0 : next / 32);
            LCWaitDMAQueue(1);
        } else {
            LCWaitDMAQueue(0);
        }
        hash_words(&h, cur, len / 4);
    }
    hash_words(&h, (const uint32_t *)(p + mid), (n - head - mid) / 4);
    h.b ^= h.a * 3266489917u;
    if (check < 0) {
        check = getenv("BT4_LC_CHECK") != NULL;
    }
    if (check) { /* BT4_LC_CHECK=1: each one against the plain loop */
        static unsigned calls, bad;
        uint64_t want = hash_plain(src, n), got = (uint64_t)h.a << 32 | h.b;
        bad += want != got;
        if ((++calls & 1023) == 0 || (want != got && bad < 10)) {
            printf("BT4 Wii U: locked-cache hash check: %u calls, %u differed\n", calls, bad);
        }
    }
    return (uint64_t)h.a << 32 | h.b;
}

/* the time base, in ticks (gs_core.c's BT4_DEFER_STATS times its parts with it) */
uint64_t Port_Ticks(void)
{
    uint32_t hi, lo, hi2;
    do {
        __asm__ volatile("mftbu %0" : "=r"(hi));
        __asm__ volatile("mftb %0" : "=r"(lo));
        __asm__ volatile("mftbu %0" : "=r"(hi2));
    } while (hi != hi2);
    return (uint64_t)hi << 32 | lo;
}

/* A copy whose source is in main memory and likely not in the cache (the models' vertices the VIF unpacks into the
   vertex unit's memory): the source's lines are brought into the locked cache by DMA, 4 KB at a time, and copied
   from there. Small ones (BT4_LC_COPY_MIN, 512 bytes by default), and any off the game thread, are plain memcpy.
   BT4_LC_CHECK=1 compares each with the source. */
void Port_CopyIn(void *dst, const void *src, uint32_t n)
{
    static uint32_t min = 0;
    static int check = -1;
    const uint8_t *s = (const uint8_t *)src, *a;
    uint8_t *d = (uint8_t *)dst;
    uint32_t lead, span, off, chunk = 4096;
    if (min == 0) {
        min = getenv("BT4_LC_COPY_MIN") != NULL ? (uint32_t)atoi(getenv("BT4_LC_COPY_MIN")) : 512;
        min = min < 64 ? 64 : min;
        check = getenv("BT4_LC_CHECK") != NULL;
    }
    if (n < min || !lc_ready()) {
        __builtin_memcpy(dst, src, n);
        return;
    }
    a = (const uint8_t *)((uintptr_t)s & ~(uintptr_t)31); /* (whole lines: DMA moves 32-byte lines) */
    lead = (uint32_t)(s - a);
    span = (lead + n + 31) & ~31u;
    DCStoreRange(a, span);
    LCLoadDMABlocks(sLc, a, span >= chunk ? 0 : span / 32);
    for (off = 0; off < span; off += chunk) {
        const uint8_t *cur = (const uint8_t *)(sLc + ((off / chunk) & 1) * (chunk / 4));
        uint32_t from = off == 0 ? lead : 0, to = span - off < chunk ? span - off : chunk, done = off + from - lead;
        if (off + chunk < span) {
            uint32_t next = span - off - chunk < chunk ? span - off - chunk : chunk;
            LCLoadDMABlocks(sLc + (((off / chunk) + 1) & 1) * (chunk / 4), a + off + chunk, next == chunk ? 0 : next / 32);
            LCWaitDMAQueue(1);
        } else {
            LCWaitDMAQueue(0);
        }
        if (to > lead + n - off) {
            to = lead + n - off; /* (the last chunk: up to the copy's end) */
        }
        __builtin_memcpy(d + done, cur + from, to - from);
    }
    if (check) {
        static unsigned calls, bad;
        bad += __builtin_memcmp(dst, src, n) != 0;
        if ((++calls & 4095) == 0 || (bad != 0 && bad < 10 && __builtin_memcmp(dst, src, n) != 0)) {
            printf("BT4 Wii U: locked-cache copy check: %u copies, %u differed\n", calls, bad);
        }
    }
}

/* A copy done entirely by DMA, main memory -> locked cache -> main memory, 4 KB at a time through four buffers:
   the processor only queues the transfers (gs_core.c's copy of a frame's list for the render thread, ~4-5 MB a
   frame in a fight: by memcpy that was 60 % of the game thread on the console). dst and src on 32-byte lines,
   span a multiple of 32. The source's lines the processor holds modified are written first; the destination's
   lines are dropped from every cache (dcbi), so that nothing older is written back over the copy and the render
   thread's core reads it from memory. Not done (0): too small, or not on the game thread. Port_DmaWait before
   the copy is read. BT4_LC_CHECK=1 compares each one. */
extern void LCStoreDMABlocks(void *mem, const void *lc, uint32_t blocks);
extern uint32_t LCGetDMAQueueLength(void);
extern void DCInvalidateRange(void *p, uint32_t bytes);
extern void DCStoreRangeNoSync(const void *p, uint32_t bytes);
extern void DCFlushRange(const void *p, uint32_t bytes);

uint64_t Port_Ticks(void);
int Port_DmaCopy(void *dst, const void *src, uint32_t span)
{
    static int check = -1;
    uint32_t off, i;
    if (span < 256 || ((uintptr_t)dst & 31) || ((uintptr_t)src & 31) || (span & 31) || !lc_ready()) {
        return 0;
    }
    if (check < 0) {
        check = getenv("BT4_LC_CHECK") != NULL;
    }
    {
        static int st = -1;
        static uint64_t tS, tI, tQ, bytes;
        static uint32_t calls;
        uint64_t t0 = 0, t1 = 0, t2 = 0;
        if (st < 0) {
            st = getenv("BT4_DMA_STATS") != NULL && atoi(getenv("BT4_DMA_STATS")) != 0;
        }
        if (st) t0 = Port_Ticks();
        DCStoreRange(src, span);
        if (st) t1 = Port_Ticks();
        DCInvalidateRange(dst, span);
        if (st) t2 = Port_Ticks();
        {
            /* WiiU-PORT-LAB: while the DMA queue is full the processor copies too, 4 KB at a time from the span's end
               (each destination line claimed with dcbz, so not read first; 8-byte loads and stores), the DMA going
               on from the start, until they meet. On the console the copies waited for the queue ~6 ms a tick (the
               DMA moves ~500 MB/s). BT4_DMA_SHARE=0: the processor only waits, as before. */
            static int share = -1;
            uint32_t end = span; /* (the processor's copies took [end, span)) */
            if (share < 0) {
                share = getenv("BT4_DMA_SHARE") == NULL || atoi(getenv("BT4_DMA_SHARE")) != 0;
            }
            for (off = 0, i = 0; off < end; off += 4096, i++) {
                uint32_t len = end - off < 4096 ? end - off : 4096, blocks = len == 4096 ? 0 : len / 32;
                uint32_t *buf = sLc + (i & 3) * 1024;
                while (LCGetDMAQueueLength() > 6) {
                    if (share && end - off > 8192) {
                        uint32_t from = (end - 4096) & ~31u, k;
                        const Piece *sp = (const Piece *)((const uint8_t *)src + from);
                        Piece *dp = (Piece *)((uint8_t *)dst + from);
                        if (from < off + 4096) {
                            break;
                        }
                        for (k = 0; k < (end - from) / 32; k++, sp += 4, dp += 4) {
                            Piece a = sp[0], b = sp[1], c = sp[2], e = sp[3];
                            __asm__ volatile("dcbz 0,%0" ::"r"(dp) : "memory");
                            dp[0] = a;
                            dp[1] = b;
                            dp[2] = c;
                            dp[3] = e;
                        }
                        end = from;
                        if (len > end - off) { /* (the chunk now ends where the processor's copies start) */
                            len = end - off;
                            blocks = len == 4096 ? 0 : len / 32;
                        }
                    } else {
                        LCWaitDMAQueue(6);
                        break;
                    }
                }
                if (len == 0) {
                    break;
                }
                LCLoadDMABlocks(buf, (const uint8_t *)src + off, blocks);
                LCStoreDMABlocks((uint8_t *)dst + off, buf, blocks);
            }
            if (end != span) {
                DCStoreRangeNoSync((uint8_t *)dst + end, span - end); /* (the processor's copies to memory, as the DMA's are: the
                                                                        render thread reads the list from another core) */
            }
        }
        if (st) { /* BT4_DMA_STATS=1: the three parts' time (store, invalidate, queueing), every 4096 copies */
            uint64_t t3 = Port_Ticks();
            tS += t1 - t0; tI += t2 - t1; tQ += t3 - t2; bytes += span;
            if ((++calls & 4095) == 0) {
                printf("BT4 Wii U: DMA copy: %u copies, %u KB: store %u us, invalidate %u us, queued %u us\n", (unsigned)calls,
                       (unsigned)(bytes >> 10), (unsigned)(tS / 62), (unsigned)(tI / 62), (unsigned)(tQ / 62));
                tS = tI = tQ = bytes = 0; calls = 0;
            }
        }
    }
    if (check) {
        static unsigned calls, bad;
        LCWaitDMAQueue(0);
        bad += __builtin_memcmp(dst, src, span) != 0;
        if ((++calls & 1023) == 0 || (bad != 0 && bad < 10 && __builtin_memcmp(dst, src, span) != 0)) {
            printf("BT4 Wii U: DMA copy check: %u copies, %u differed\n", calls, bad);
        }
    }
    return 1;
}

void Port_DmaWait(void)
{
    if (lc_ready()) {
        LCWaitDMAQueue(0);
    }
}

/* memory the DMA copies will write: nothing of it left modified in the processor's cache (heap memory used before) */
void Port_DmaPrepare(void *p, uint32_t bytes)
{
    DCFlushRange(p, bytes);
}
