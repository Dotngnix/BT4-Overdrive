/* WiiU-PORT-LAB: the native start-up of the BT4 decomp on the Wii U (Cafe OS, WUT). Built WITHOUT wpl-le.
 *
 *  - Constructors: run by __eabi() at the top of __wrap_main (clang does not insert the call GCC does).
 *  - Memory: Cafe OS has no mmap and cannot map the PS2 addresses. Before any other constructor (priority 100; the
 *    start-up fixups of wpl-le and of the data tables are 101) one block is taken from MEM2 for the game addresses
 *    [WPL_WIIU_GAME_LO, WPL_WIIU_GAME_HI) and the address window is set to it: game address A is host address
 *    wpl_window + A (ports/bt4/llvm/wpl_le.cpp -wpl-window). The decomp's plat_mem.c (patch 0005) puts the heap,
 *    the hardware and GS registers and the port's own region in it.
 *  - Files: the SD card. The program "is" fs:/vol/external01/bt4/bt4_wiiu (readlink("/proc/self/exe") is answered
 *    with that), so its table list is bt4/bt4_wiiu.dat and the game data bt4/gamedata.
 *    Installed as a title (wiiu/make-wup.sh: the game data in the package), the program "is" fs:/vol/content/bt4_wiiu
 *    instead: the table list, the game data and the PC package's resources are read from the title's content, and only
 *    what is written (log.txt, err.txt, saves, env.txt, shots) stays in bt4/ on the SD card.
 *  - The game's main runs on a thread of its own with a large stack, as on x86-64.
 *  - The game from its title screen (env.txt BT3_DEMO=1: the attract-mode demo fight), drawn by the GX2 back end
 *    (gs_gx2.c, BT3_GS=gpu BT3_GPU_API=gx2) at 1x, on the game's thread (no render thread, no in-between pictures);
 *    sound through AX and the GamePad / Pro / Classic Controllers (sdl_wiiu.c, io_rt.c). With the file bt4/headless on the card nothing
 *    is drawn (BT3_GS=none), as before. BT3_HASH=<file> (env.txt) logs the fight values per vblank.
 *    Variables can be set in bt4/env.txt (NAME=value lines). Output: stdout goes to bt4/log.txt, stderr to bt4/err.txt; pictures asked for go to bt4/shots.
 *  - ProcUI (WHBProc) on the main thread; WHBGfx's foreground callbacks run on the GX2 core, between pictures
 *    (gx2_rt.c proc_point): HOME and exit.
 */
#include <coreinit/alarm.h>
#include <coreinit/cache.h>
#include <coreinit/memory.h>
#include <coreinit/core.h>
#include <coreinit/debug.h>
#include <coreinit/exception.h>
#include <coreinit/memorymap.h>
#include <sysapp/launch.h>
#include <coreinit/memdefaultheap.h>
#include <coreinit/spinlock.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <whb/proc.h>
#include <proc_ui/procui.h>
#include <malloc.h>
#include <reent.h>
#include <pthread.h>
#include <sys/stat.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

#include "io_rt.h"

#ifndef WPL_WIIU_GAME_LO
#error "build with -DWPL_WIIU_GAME_LO=... -DWPL_WIIU_GAME_HI=... (ppc_headless.py --wiiu)"
#endif
#define ROOT "fs:/vol/external01/bt4"
#define CONTENT "fs:/vol/content"

/* Where the program and what it reads are: the title's content when the game data is in it (an installed package),
   else the SD card's bt4 folder (the .wuhb). */
static const char *home(void)
{
    static int installed = -1;
    if (installed < 0) {
        installed = access(CONTENT "/gamedata/disc", F_OK) == 0 && access(CONTENT "/bt4_wiiu.dat", F_OK) == 0;
    }
    return installed ? CONTENT : ROOT;
}

/* The game data's folder, set by the first constructor (wpl_wiiu_memory), before the decomp's constructors read it: plat_mem.c's Port_MapMemory (priority 101) loads
   the data and settles the language profile (game_profile.c), which takes BT3_DATA as it is then. Unset there, the
   profile chose the relative "gamedata", which only worked because main() goes to the SD card's bt4 folder. */
/* The player's settings (port/src/plat_settings.c): SD bt4/settings.txt, `name=number` lines. Made on the first
   start with the PC port's "Skip logos" and "Skip intro" on (src/menu/menu_i_c.c): the game opens on the title
   screen, where Continue loads the save; lines skip_logos=0 / skip_intro=0 there bring them back. env.txt
   BT3_SETTINGS= : no file, as the benchmarks run. The file is read again here (Port_SettingsReload): a constructor
   (plat_mem.c's game profile) asked for a setting before the SD card could be read. */
static void settings_file(void)
{
    extern void Port_SettingsReload(void);
    FILE *fp;
    if (getenv("BT3_SETTINGS") == NULL) {
        if (access(ROOT "/settings.txt", F_OK) != 0 && (fp = fopen(ROOT "/settings.txt", "w")) != NULL) {
            fputs("skip_logos=1\nskip_intro=1\n", fp);
            fclose(fp);
        }
        setenv("BT3_SETTINGS", ROOT "/settings.txt", 1);
    }
    Port_SettingsReload();
    printf("BT4 Wii U: settings %s\n", getenv("BT3_SETTINGS")[0] ? getenv("BT3_SETTINGS") : "(none)");
}
extern int pakrt_install(const char *dataRoot); /* pak_rt.c */
extern void pakrt_report(void);
static int sPakArchives;
static void data_root(void)
{
    char data[64];
    snprintf(data, sizeof data, "%s/gamedata", home());
    setenv("BT3_DATA", data, 0);
    /* the menus' fonts from the package (ppc_headless.py puts them there), on by default (task 10.4: the disc's
       lettering redrawn sharp; BT3_FONT_DEFAULT=0 in an env.txt keeps the disc's own) */
    setenv("BT3_FONTS", "fs:/vol/content/fonts", 0);
    setenv("BT3_FONT_DEFAULT", "1", 0);
    setenv("BT4_MOVE_BLUR", "0", 0); /* the scenery's blur while the view turns or moves fast: off (asked for by the user) */
    sPakArchives = pakrt_install(getenv("BT3_DATA")); /* the archives packed by make-pak.py, if they are (pak_rt.c) */
}
#define GAME_STACK (8u << 20)

unsigned wpl_window;
static char *sBlock;

__attribute__((constructor(100))) static void wpl_wiiu_memory(void)
{
    uint32_t size = WPL_WIIU_GAME_HI - WPL_WIIU_GAME_LO;
    sBlock = MEMAllocFromDefaultHeapEx(size, 0x10000);
    if (sBlock == NULL) {
        OSFatal("BT4: not enough memory for the game's addresses");
    }
    memset(sBlock, 0, size); /* (mmap gives zeroed pages: the game counts on it) */
    wpl_window = (unsigned)(uintptr_t)sBlock - WPL_WIIU_GAME_LO;
    data_root(); /* (here: the first constructor, before plat_mem.c's) */
}

/* /proc/self/exe: the program's place on the SD card (plat_mem.c reads <exe>.dat; SDL_GetBasePath its folder) */
ssize_t __real_readlink(const char *path, char *buf, size_t n);
ssize_t __wrap_readlink(const char *path, char *buf, size_t n)
{
    if (strcmp(path, "/proc/self/exe") == 0) {
        char exe[64];
        size_t k;
        snprintf(exe, sizeof exe, "%s/bt4_wiiu", home());
        k = strlen(exe) < n ? strlen(exe) : n;
        memcpy(buf, exe, k);
        return (ssize_t)k;
    }
    return __real_readlink(path, buf, n);
}

/* The table list (bt4_wiiu.dat, plat_mem.c with patch 0005): offsets from __wpl_dat_base, the start of the data
   (ppc_headless.py --wiiu), because the RPX loader decides where the data goes. Called from the game's code with an
   integer; returns a host pointer (a native function: no window conversion). */
extern char __wpl_dat_base[];
void *wpl_wiiu_dat_target(uint32_t off)
{
    return __wpl_dat_base + off;
}

/* 64-bit atomics: Espresso has no 64-bit atomic instruction and devkitPPC has no libatomic. llc calls these for
   the GS core's 64-bit atomic loads and stores (wpl-le has already byte-swapped around them: plain bits here). One
   lock across the three cores. */
static OSSpinLock sAtomic64;
uint64_t __atomic_load_8(const volatile void *p, int order)
{
    uint64_t v;
    (void)order;
    OSUninterruptibleSpinLock_Acquire(&sAtomic64);
    v = *(const volatile uint64_t *)p;
    OSUninterruptibleSpinLock_Release(&sAtomic64);
    return v;
}
void __atomic_store_8(volatile void *p, uint64_t v, int order)
{
    (void)order;
    OSUninterruptibleSpinLock_Acquire(&sAtomic64);
    *(volatile uint64_t *)p = v;
    OSUninterruptibleSpinLock_Release(&sAtomic64);
}

/* sysconf: only the processor count is asked for (sdl_headless.c SDL_GetNumLogicalCPUCores) */
long sysconf(int name)
{
    return name == _SC_NPROCESSORS_ONLN || name == _SC_NPROCESSORS_CONF ? 3 : -1;
}

/* _end: wut.ld defines no end-of-data symbol; only headless.c's memory dump (BT3_AT) reads it */
char _end[16];

/* bt4/env.txt on the card: one NAME=value per line, set before the defaults below (there is no shell to set them) */
/* Closes and reopens the logs, so that what was written reaches the SD card now (Cemu writes a file to the host
   only when it is closed): for traces that must survive a crash of the emulator (gs_gx2.c BT4_GX2_TRACE). */
/* ---- the game's threads, each fixed to one core from its creation ---------------------------------------------
   WUT's pthreads are Cafe OS threads that may run on any core (affinity 7); on the console one moves between cores
   while it runs, and OSSetThreadAffinity from the thread itself did not keep it on one: the sixth console run's
   render thread said "pinned to core 2" and was on core 0 a moment later (gx2rt_core(), io_rt.c's line), and GX2,
   set up on one core and used from another, stopped (all six runs stopped in GX2's first work; Cemu keeps a thread
   where it is). So every thread the game starts (platform/wpl_libc_le.c) runs its function on a Cafe OS thread
   created on one core, as the game's own thread (core 1) and the sound's are; the pthread around it only waits
   for it, and pthread_self() on it answers that pthread (gs_core.c compares it with the render thread's).
   Core 2 (the game's thread has core 1; the sound moves to core 0, io_rt.c); BT4_THREAD_CORE=<n>. */
typedef struct Pinned {
    void *(*fn)(void *);
    void *arg, *ret;
    pthread_t host;
    void *stack;
    char name[24];
    OSThread th __attribute__((aligned(16)));
} Pinned;
#define PINNED_MAX 32
static Pinned *volatile sPinned[PINNED_MAX];

static int pinned_entry(int argc, void *argv)
{
    Pinned *p = argv;
    (void)argc;
    p->ret = p->fn(p->arg);
    return 0;
}

static void *pinned_host(void *a)
{
    Pinned *p = a;
    const char *c = getenv("BT4_THREAD_CORE");
    int core = c != NULL ? atoi(c) : 2, k, slot = -1;
    uint32_t size = 1u << 20;
    void *ret;
    p->host = pthread_self();
    if ((p->stack = memalign(16, size)) == NULL ||
        !OSCreateThread(&p->th, pinned_entry, 0, (char *)p, (uint8_t *)p->stack + size, size, 16,
                        core == 0 ? OS_THREAD_ATTRIB_AFFINITY_CPU0 : core == 1 ? OS_THREAD_ATTRIB_AFFINITY_CPU1
                                                                              : OS_THREAD_ATTRIB_AFFINITY_CPU2)) {
        printf("BT4 Wii U: no fixed-core thread; the game's thread runs on any core\n");
        free(p->stack);
        ret = p->fn(p->arg);
        free(p);
        return ret;
    }
    for (k = 0; k < PINNED_MAX; k++) {
        if (__sync_bool_compare_and_swap(&sPinned[k], NULL, p)) {
            slot = k;
            break;
        }
    }
    OSSetThreadRunQuantum(&p->th, 1000); /* (as WUT's pthreads) */
    snprintf(p->name, sizeof p->name, "pinned %08X", (unsigned)(uintptr_t)p->fn); /* (BT4_DIAG: the function, for addr2line) */
    OSSetThreadName(&p->th, p->name);
    OSResumeThread(&p->th);
    OSJoinThread(&p->th, NULL);
    if (slot >= 0) {
        sPinned[slot] = NULL;
    }
    ret = p->ret;
    free(p->stack);
    free(p);
    return ret;
}

int wpl_pthread_create_pinned(pthread_t *t, const pthread_attr_t *attr, void *(*fn)(void *), void *arg)
{
    Pinned *p = memalign(16, sizeof *p);
    int r;
    if (p == NULL) {
        return pthread_create(t, attr, fn, arg);
    }
    memset(p, 0, sizeof *p);
    p->fn = fn;
    p->arg = arg;
    if ((r = pthread_create(t, attr, pinned_host, p)) != 0) {
        free(p);
    }
    return r;
}

/* Port_ThreadCore0: fn(arg) on a thread of its own fixed to core 0 (the core the game leaves to the system and the
   sound), at the priority of the pinned threads, below the sound's. For helpers of the render thread (gs_core.c
   BT4_PREHASH). Returns 0 when it could not be made. The thread is never joined: fn runs until the program ends. */
static int core0_entry(int argc, void *argv)
{
    Pinned *p = (Pinned *)argv;
    (void)argc;
    p->fn(p->arg);
    return 0;
}

int Port_ThreadCore0(void *(*fn)(void *), void *arg)
{
    Pinned *p = memalign(16, sizeof *p);
    uint32_t size = 256u << 10;
    if (p == NULL) {
        return 0;
    }
    memset(p, 0, sizeof *p);
    p->fn = fn;
    p->arg = arg;
    if ((p->stack = memalign(16, size)) == NULL ||
        !OSCreateThread(&p->th, core0_entry, 0, (char *)p, (uint8_t *)p->stack + size, size, 16, OS_THREAD_ATTRIB_AFFINITY_CPU0)) {
        free(p->stack);
        free(p);
        return 0;
    }
    OSSetThreadRunQuantum(&p->th, 1000);
    snprintf(p->name, sizeof p->name, "core0 %08X", (unsigned)(uintptr_t)fn);
    OSSetThreadName(&p->th, p->name);
    OSResumeThread(&p->th);
    return 1;
}

/* Fresh memory comes zeroed, as on Cemu and on a PC (whose large allocations are new pages from the system): on the
   console the C library's heap (WUT's sbrk arena, in MEM2) holds what the programs before left there. Ninth console
   run: the game thread spun in Heap_FindBlock (the game's own heap, its block list going round in a circle), under
   Heap_Free from File_UpdateRequests, at the first load; Cemu with the same card's data and settings did not.
   Every piece the heap takes from the arena is cleared before malloc hands any of it out (BT4_SBRK_ZERO=0: not). */
struct _reent;
void *__real__sbrk_r(struct _reent *r, ptrdiff_t incr);
static int sSbrkZero = 1, sSbrkFill; /* (set from env.txt in main: getenv here would allocate, and come back) */
void *__wrap__sbrk_r(struct _reent *r, ptrdiff_t incr)
{
    void *p = __real__sbrk_r(r, incr);
    if (sSbrkZero && incr > 0 && p != (void *)-1) {
        memset(p, sSbrkFill, (size_t)incr); /* BT4_SBRK_FILL=<byte>: that instead (Cemu: the console's leftovers) */
    }
    return p;
}

/* getenv answered from a small cache (--wrap=getenv, setenv/unsetenv clear it). On the console newlib's getenv
   (a locked linear walk) took 12 % of the game thread in a fight: the game's code asks for its switches every
   frame (Battle_Loop, Battle_Draw, Port_Trace: the first console profile). */
char *__real_getenv(const char *name);
int __real_setenv(const char *name, const char *value, int overwrite);
int __real_unsetenv(const char *name);
#define ENV_CACHE 128
static struct { const char *key; char name[40]; char *value; } sEnvCache[ENV_CACHE]; /* by the name's address,
                                                                                      checked against a copy */
static volatile unsigned sEnvGen;
char *__wrap_getenv(const char *name)
{
    unsigned h = (unsigned)(((uintptr_t)name >> 2) % ENV_CACHE), gen = sEnvGen;
    char *v;
    if (sEnvCache[h].key == name && strcmp(sEnvCache[h].name, name) == 0) {
        return sEnvCache[h].value;
    }
    v = __real_getenv(name);
    if (gen == sEnvGen && strlen(name) < sizeof sEnvCache[h].name) {
        sEnvCache[h].key = NULL;
        strcpy(sEnvCache[h].name, name);
        sEnvCache[h].value = v;
        sEnvCache[h].key = name;
    }
    return v;
}
static void env_cache_clear(void)
{
    int k;
    sEnvGen++;
    for (k = 0; k < ENV_CACHE; k++) {
        sEnvCache[k].key = NULL;
    }
}
int __wrap_setenv(const char *name, const char *value, int overwrite)
{
    int r = __real_setenv(name, value, overwrite);
    env_cache_clear();
    return r;
}
int __wrap_unsetenv(const char *name)
{
    int r = __real_unsetenv(name);
    env_cache_clear();
    return r;
}

pthread_t __real_pthread_self(void);
pthread_t __wrap_pthread_self(void)
{
    OSThread *self = OSGetCurrentThread();
    int k;
    for (k = 0; k < PINNED_MAX; k++) {
        Pinned *p = sPinned[k];
        if (p != NULL && &p->th == self) {
            return p->host;
        }
    }
    return __real_pthread_self();
}

void wpl_log_sync(void)
{
    fflush(stdout);
    fflush(stderr);
    freopen(ROOT "/log.txt", "a", stdout);
    freopen(ROOT "/err.txt", "a", stderr);
    setvbuf(stdout, NULL, _IOLBF, 0); /* (a reopened file is fully buffered again: lines before a hang were lost) */
    setvbuf(stderr, NULL, _IONBF, 0);
}

/* BT4_MEMBENCH=1: memcpy's speed on this machine, once at the start (MB/s, in log.txt): sizes the game copies
   (a VU1 run, a vertex batch, a frame's vertices), from cache-sized and from large buffers. */
/* coreinit's locked cache (no header in wut): a part of the core's L1 data cache that a DMA engine fills from main
   memory in bursts, instead of a cache line at a time on misses */
extern BOOL LCHardwareIsAvailable(void);
extern void *LCAlloc(uint32_t bytes);
extern void LCDealloc(void *p);
extern BOOL LCEnableDMA(void);
extern void LCDisableDMA(void);
extern void LCLoadDMABlocks(void *lc, const void *mem, uint32_t blocks);
extern void LCWaitDMAQueue(uint32_t length);

/* reading 8 MB (a sum of its words): plainly, with dcbt ahead, and through the locked cache by DMA */
static void read_bench(void)
{
    uint32_t *a = memalign(64, 8u << 20), sum = 0, i, k;
    OSTime t0;
    uint64_t us;
    if (a == NULL) {
        return;
    }
    memset(a, 1, 8u << 20);
    DCFlushRange(a, 8u << 20); /* (out of the cache, as data the game wrote long before) */
    DCInvalidateRange(a, 8u << 20);
    t0 = OSGetTime();
    for (i = 0; i < (2u << 20); i += 8) {
        sum += a[i] + a[i + 1] + a[i + 2] + a[i + 3] + a[i + 4] + a[i + 5] + a[i + 6] + a[i + 7];
    }
    us = OSTicksToMicroseconds(OSGetTime() - t0);
    printf("BT4 Wii U: read 8 MB plainly: %u MB/s\n", (unsigned)(us ? (8ull << 20) / us : 0));
    DCInvalidateRange(a, 8u << 20);
    for (k = 2; k <= 32; k *= 4) {
        DCFlushRange(a, 8u << 20);
        DCInvalidateRange(a, 8u << 20);
        t0 = OSGetTime();
        for (i = 0; i < (2u << 20); i += 8) {
            __asm__ volatile("dcbt 0,%0" ::"r"(a + i + k * 8));
            sum += a[i] + a[i + 1] + a[i + 2] + a[i + 3] + a[i + 4] + a[i + 5] + a[i + 6] + a[i + 7];
        }
        us = OSTicksToMicroseconds(OSGetTime() - t0);
        printf("BT4 Wii U: read 8 MB with dcbt %u lines ahead: %u MB/s\n", (unsigned)k, (unsigned)(us ? (8ull << 20) / us : 0));
    }
    if (LCHardwareIsAvailable()) {
        uint32_t *lc;
        OSSetThreadAffinity(OSGetCurrentThread(), (OSThreadAttributes)(1u << OSGetCoreId()));
        OSYieldThread();
        lc = LCAlloc(16384);
        if (lc != NULL && LCEnableDMA()) {
            uint32_t chunk = 4096, nb = chunk / 32, off;
            DCFlushRange(a, 8u << 20);
            DCInvalidateRange(a, 8u << 20);
            t0 = OSGetTime();
            LCLoadDMABlocks(lc, a, nb & 127);
            for (off = 0; off < (8u << 20); off += chunk) {
                uint32_t *cur = lc + ((off / chunk) & 1) * (chunk / 4);
                if (off + chunk < (8u << 20)) {
                    LCLoadDMABlocks(lc + (((off / chunk) + 1) & 1) * (chunk / 4), (const uint8_t *)a + off + chunk, nb & 127);
                    LCWaitDMAQueue(1);
                } else {
                    LCWaitDMAQueue(0);
                }
                for (i = 0; i < chunk / 4; i += 8) {
                    sum += cur[i] + cur[i + 1] + cur[i + 2] + cur[i + 3] + cur[i + 4] + cur[i + 5] + cur[i + 6] + cur[i + 7];
                }
            }
            us = OSTicksToMicroseconds(OSGetTime() - t0);
            printf("BT4 Wii U: read 8 MB through the locked cache (DMA, 4 KB chunks): %u MB/s (sum %u)\n",
                   (unsigned)(us ? (8ull << 20) / us : 0), (unsigned)sum);
            LCDisableDMA();
        } else {
            printf("BT4 Wii U: locked cache: no (LCAlloc %p)\n", (void *)lc);
        }
        if (lc != NULL) {
            LCDealloc(lc);
        }
    } else {
        printf("BT4 Wii U: locked cache hardware not available\n");
    }
    free(a);
}

static void mem_bench(void)
{
    read_bench();
    static const uint32_t sizes[] = {64, 768, 16384, 262144, 4u << 20};
    unsigned char *a = memalign(64, 8u << 20), *b = memalign(64, 8u << 20);
    unsigned i;
    if (a == NULL || b == NULL) {
        free(a);
        free(b);
        return;
    }
    memset(a, 1, 8u << 20);
    memset(b, 2, 8u << 20);
    for (i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        uint32_t n = sizes[i], reps = (32u << 20) / n, k;
        OSTime t0 = OSGetTime();
        for (k = 0; k < reps; k++) {
            memcpy(b + (k * n) % ((8u << 20) - n), a + 4 + (k * n) % ((8u << 20) - n - 4), n);
        }
        {
            uint64_t us = OSTicksToMicroseconds(OSGetTime() - t0);
            printf("BT4 Wii U: memcpy %u bytes x %u: %u MB/s, %u ns a call\n", (unsigned)n, (unsigned)reps,
                   (unsigned)(us ? (uint64_t)n * reps / us : 0), (unsigned)(us * 1000 / reps));
        }
    }
    free(a);
    free(b);
    {   /* the same walk over 8 MB with the system's OSBlockMove (console, 8 MB walks: memcpy ~108 MB/s,
           OSBlockMove ~187, a copy with dcbt/dcbz ~132: main memory's latency, not the copy loop, is the limit) */
        unsigned char *a2 = memalign(64, 8u << 20), *b2 = memalign(64, 8u << 20);
        if (a2 != NULL && b2 != NULL) {
            uint32_t n = 16384, reps = (32u << 20) / n, k;
            OSTime t0 = OSGetTime();
            for (k = 0; k < reps; k++) {
                OSBlockMove(b2 + (k * n) % ((8u << 20) - n), a2 + 4 + (k * n) % ((8u << 20) - n - 4), n, FALSE);
            }
            uint64_t us = OSTicksToMicroseconds(OSGetTime() - t0);
            printf("BT4 Wii U: OSBlockMove %u bytes over 8 MB: %u MB/s\n", (unsigned)n, (unsigned)(us ? (uint64_t)n * reps / us : 0));
        }
        free(a2);
        free(b2);
    }
    {   /* the CPU alone (a dependent add chain: ~1 cycle an add), then copies in memory of each kind */
        static unsigned char bssA[16384] __attribute__((aligned(64))), bssB[16384] __attribute__((aligned(64)));
        unsigned char stA[4096] __attribute__((aligned(64))), stB[4096] __attribute__((aligned(64)));
        volatile uint32_t sink;
        uint32_t x = 1, k;
        void *h1 = MEMAllocFromDefaultHeapEx(16384, 64), *h2 = MEMAllocFromDefaultHeapEx(16384, 64);
        OSTime t0 = OSGetTime();
        for (k = 0; k < 100000000u; k++) {
            x = x * 3u + k;
        }
        sink = x;
        (void)sink;
        printf("BT4 Wii U: 100M multiply-adds: %u ms (a 1.24 GHz core: ~250-400 ms)\n",
               (unsigned)OSTicksToMilliseconds(OSGetTime() - t0));
#define BENCH_COPY(name, dst, src, n)                                                                              \
        do {                                                                                                       \
            OSTime t1 = OSGetTime();                                                                               \
            for (k = 0; k < (32u << 20) / (n); k++) {                                                              \
                memcpy((dst), (src), (n));                                                                         \
                __asm__ volatile("" ::: "memory");                                                                 \
            }                                                                                                      \
            uint64_t us = OSTicksToMicroseconds(OSGetTime() - t1);                                                 \
            printf("BT4 Wii U: memcpy %s, %u bytes: %u MB/s\n", name, (unsigned)(n), (unsigned)(us ? (32ull << 20) / us : 0)); \
        } while (0)
        BENCH_COPY("stack", stB, stA, 4096u);
        BENCH_COPY("static", bssB, bssA, 16384u);
        if (h1 != NULL && h2 != NULL) {
            BENCH_COPY("system heap", h2, h1, 16384u);
        }
        {   /* a plain word loop (not memcpy) on the static arrays */
            OSTime t1 = OSGetTime();
            uint32_t r;
            for (r = 0; r < (32u << 20) / 16384u; r++) {
                uint32_t *d = (uint32_t *)bssB, *q = (uint32_t *)bssA, i;
                for (i = 0; i < 4096; i++) {
                    d[i] = q[i];
                }
                __asm__ volatile("" ::: "memory");
            }
            uint64_t us = OSTicksToMicroseconds(OSGetTime() - t1);
            printf("BT4 Wii U: word loop, static: %u MB/s\n", (unsigned)(us ? (32ull << 20) / us : 0));
        }
        if (h1 != NULL) MEMFreeToDefaultHeap(h1);
        if (h2 != NULL) MEMFreeToDefaultHeap(h2);
    }
}

static void env_read(const char *path);
/* env.txt on the SD card, then the package's own (fs:/vol/content/env.txt, BT4_PACKAGE_ENV at build time), which
   wins: a build sent with wiiload carries its measuring switches without touching the card in the console */
static void env_file(void)
{
    env_read(ROOT "/env.txt");
    env_read("fs:/vol/content/env.txt");
}

static void env_read(const char *path)
{
    char line[2048];
    FILE *f = fopen(path, "r");
    while (f != NULL && fgets(line, sizeof line, f) != NULL) {
        char *eq = strchr(line, '='), *end = line + strcspn(line, "\r\n");
        *end = 0;
        if (eq != NULL && eq != line && line[0] != '#') {
            *eq = 0;
            setenv(line, eq + 1, 1);
            printf("BT4 Wii U: %s: %s=%s\n", path, line, eq + 1);
        }
    }
    if (f != NULL) {
        fclose(f);
    }
}

static void env_default(const char *name, const char *value)
{
    if (getenv(name) == NULL) {
        setenv(name, value, 1);
    }
}

/* libgcc's EABI start-up: sets r2/r13 for the small-data areas, then calls __init, which runs the constructors (crtbegin's
   __do_global_ctors_aux). devkitPPC's GCC puts the call at the top of main; clang does not, so it is done here, first
   thing: without it no constructor runs, not even the window set-up above. */
extern void __eabi(void);

extern int __real_main(int argc, char **argv);
static char *sArgv[] = {ROOT "/bt4_wiiu", NULL};
static int sResult;

static int game_thread(int argc, void *argv)
{
    (void)argc;
    (void)argv;
    sResult = __real_main(1, sArgv);
    return sResult;
}

/* Watchdog: every 10 s the vblank count goes to log.txt. When the game's vblank counter has not moved for WATCH_SECONDS, the game thread is suspended (which saves
   its registers) and its PC, LR and the return addresses on its stack are written to log.txt, then it goes on. Look
   them up with powerpc-eabi-addr2line -f -e bt4_wiiu.elf (the RPX's code is at the ELF's addresses). Works the same on
   Cemu and on a console, where there is no debugger. */
#define WATCH_SECONDS 4
static OSThread sGame __attribute__((aligned(16)));
static volatile int sGameDone;
/* WiiU-PORT-LAB: 1 while the program is not in the foreground or is ending (HOME, the Menu, an exit): the core-0
   helper (gs_core.c prehash_thread) takes no job and leaves the one it walks. At an exit it went on hashing a list
   copy after ProcUI had begun to release the foreground: a DSI at 0xFFC00000 in hash_words, then the console
   hung in its root process ("ROOT: Issuing reboot"). Set here at an exit and by gx2_rt.c proc_point. */
volatile int gWplHold;

/* ---- the flight recorder ---------------------------------------------------------------------------------
   What each core was doing, always on: the last FR_N marks of each core (time, a name of four letters, two values),
   printed at a fault, a stall and for BT4_WATCH_TEST; wiiu/tools/report.py puts the three cores in one line of time.
   A mark is a few stores; the marks are per list, picture and phase, never per draw (the draw being sent is told by
   gx2rt_state_print). Names: PHAS a phase of the game's frame (Port_Phase's number, frame), LST+ / LST- a list
   run by the render thread (frame, draws), GX2 a step of gx2_rt.c (its name's address), HLP+ / HLP- a job of the
   core-0 helper (kind, size). */
#define FR_N 128u
typedef struct { uint32_t tick, name, a, b; } FrMark;
static FrMark sFr[3][FR_N];
static volatile uint32_t sFrPos[3];
void wpl_fr(uint32_t name, uint32_t a, uint32_t b)
{
    uint32_t c = OSGetCoreId(), i;
    if (c > 2) return;
    i = sFrPos[c]++ & (FR_N - 1);
    sFr[c][i].tick = (uint32_t)OSGetTick();
    sFr[c][i].name = name, sFr[c][i].a = a, sFr[c][i].b = b;
}
static void fr_dump(const char *why)
{
    uint32_t now = (uint32_t)OSGetTick(), c, k;
    extern void gx2rt_state_print(void);
    printf("BT4 FR: %s, build %s; the last marks of each core (us before now)\n", why,
           getenv("BT4_BUILD_ID") != NULL ? getenv("BT4_BUILD_ID") : "?");
    for (c = 0; c < 3; c++) {
        uint32_t end = sFrPos[c], n = end < FR_N ? end : FR_N;
        for (k = end - n; k != end; k++) {
            FrMark m = sFr[c][k & (FR_N - 1)];
            char t[5] = {(char)(m.name >> 24), (char)(m.name >> 16), (char)(m.name >> 8), (char)m.name, 0};
            if (m.name == 0x47583220u) { /* "GX2 ": the step's name */
                printf("BT4 FR core %u: -%u us GX2 %s %u\n", (unsigned)c, (unsigned)OSTicksToMicroseconds((uint32_t)(now - m.tick)),
                       (const char *)(uintptr_t)m.a, (unsigned)m.b);
            } else {
                printf("BT4 FR core %u: -%u us %s %u %u\n", (unsigned)c, (unsigned)OSTicksToMicroseconds((uint32_t)(now - m.tick)), t,
                       (unsigned)m.a, (unsigned)m.b);
            }
        }
    }
    gx2rt_state_print();
    printf("BT4 FR: end\n");
}

/* one thread's registers and return addresses. Not suspended (the eighth console run's log stopped at the first
   dump, which suspended the threads): a thread that waits (state 4) has its registers saved in its context; for a
   running one (state 2) they are those of its last switch. Each line goes onto the card at once. */
static void dump_thread(OSThread *t, const char *name)
{
    OSContext *c = &t->context;
    uint32_t sp, i;
    printf("BT4 Wii U watchdog: %s: state %d, priority %d, affinity %u: PC %08X LR %08X SP %08X CTR %08X\n  stack:",
           name, (int)t->state, (int)t->priority, (unsigned)t->attr & 7u,
           (unsigned)c->srr0, (unsigned)c->lr, (unsigned)c->gpr[1], (unsigned)c->ctr);
    sp = c->gpr[1];
    for (i = 0; i < 24 && sp >= 0x10000000u && (sp & 3) == 0; i++) {
        uint32_t next = *(volatile uint32_t *)(uintptr_t)sp;
        if (next == 0 || next <= sp || next - sp > 0x100000u) {
            break;
        }
        printf(" %08X", (unsigned)*(volatile uint32_t *)(uintptr_t)(next + 4));
        sp = next;
    }
    printf("\n");
    wpl_log_sync();
}

static void dump_game_thread(unsigned vblanks)
{
    int k;
    printf("BT4 Wii U watchdog: no vblank for %d s (at %u); dump_game_thread at %08X (to match the ELF)\n",
           WATCH_SECONDS, vblanks, (unsigned)(uintptr_t)dump_game_thread);
    wpl_log_sync();
    fr_dump("no vblank");
    dump_thread(&sGame, "game thread");
    for (k = 0; k < PINNED_MAX; k++) {
        Pinned *p = sPinned[k];
        if (p != NULL) {
            char name[48];
            snprintf(name, sizeof name, "thread of %08X", (unsigned)(uintptr_t)p->fn);
            dump_thread(&p->th, name);
        }
    }
    {
        extern OSThread *iort_sound_thread(void);
        if (iort_sound_thread() != NULL) {
            dump_thread(iort_sound_thread(), "sound");
        }
    }
    {   /* the main thread (ProcUI's loop, WHBProcIsRunning): an exit that hung after "ProcUI status 2" (release) and
           never reached status 3 (exit) left it waiting with the game and render threads parked */
        OSThread *m = OSGetDefaultThread(1);
        if (m != NULL) {
            dump_thread(m, "main");
        }
    }
    {
        extern volatile const char *gx2rt_where __attribute__((weak));
        extern volatile uint32_t gx2rt_draws __attribute__((weak));
        /* the GS capture's counters (gs_draw.c; little-endian in memory) */
        extern uint32_t gsDrawCount __attribute__((weak)), gsVertCount __attribute__((weak));
        extern int gsTargetCount __attribute__((weak)), gsTexCount __attribute__((weak));
        extern unsigned gGsFrame __attribute__((weak));
        if (&gx2rt_where != NULL) {
            printf("  GX2 layer: last step %s, %u draws so far\n", gx2rt_where, (unsigned)gx2rt_draws);
        }
        if (&gsDrawCount != NULL) {
            printf("  GS capture: frame %u, %u draws, %u vertices, %d targets, %d textures\n", __builtin_bswap32(gGsFrame),
                   __builtin_bswap32(gsDrawCount), __builtin_bswap32(gsVertCount), (int)__builtin_bswap32((uint32_t)gsTargetCount),
                   (int)__builtin_bswap32((uint32_t)gsTexCount));
        }
    }
    wpl_log_sync();
}

/* BT4_PROF=1 (env.txt): a sampling profiler. A thread on core 0 stops the game thread about every 2 ms, counts its
   PC and its LR (the caller, for a leaf function such as a float helper) and writes both counts to prof.txt on the
   SD card every 20 s: "pc <address> <count>" / "lr <address> <count>", to be read with addr2line on the host.
   For finding where the time goes only: each sample stops the game for a moment. */
#define PROF_SLOTS 16384u
static struct { uint32_t addr, n; } sProfPc[PROF_SLOTS], sProfLr[PROF_SLOTS];
static uint32_t sProfSamples;
/* and the call chains: the PC (to 64 bytes), the LR, then the return addresses the stack's back chain holds, PROF_DEPTH
   in all ("st <count> <pc> <lr> <ret>...") */
#define PROF_DEPTH 9
#define PROF_CHAINS 16384u
static struct { uint32_t a[PROF_DEPTH], n; } sProfSt[PROF_CHAINS];

static OSThread *sProf = &sGame; /* the thread sampled: the game's, or with BT4_PROF_RENDER=1 the GX2 thread */
extern OSThread *gx2rt_thread(void); /* gx2_rt.c: the thread that set up GX2 (the render thread) */

static void prof_chain_at(uint32_t pc, uint32_t lr, uint32_t sp)
{
    uint32_t a[PROF_DEPTH], h = 0, k, d;
    uint32_t lo = (uint32_t)sProf->stackEnd, hi = (uint32_t)sProf->stackStart;
    a[0] = pc & ~0x3Fu; /* where it was (to 64 bytes: the chains of a leaf function such as memcpy) */
    a[1] = lr;
    for (d = 2; d < PROF_DEPTH; d++) {
        a[d] = 0;
        if (sp < lo || sp >= hi || (sp & 3)) {
            continue;
        }
        sp = *(const uint32_t *)sp; /* the caller's frame */
        if (sp < lo || sp + 8 > hi || (sp & 3)) {
            sp = 0;
            continue;
        }
        a[d] = *(const uint32_t *)(sp + 4); /* its saved LR: where it returns to */
    }
    for (d = 0; d < PROF_DEPTH; d++) {
        h = (h ^ a[d]) * 16777619u;
    }
    for (k = 0; k < PROF_CHAINS; k++, h++) {
        uint32_t *e = sProfSt[h % PROF_CHAINS].a;
        if (sProfSt[h % PROF_CHAINS].n == 0 || memcmp(e, a, sizeof a) == 0) {
            memcpy(e, a, sizeof a);
            sProfSt[h % PROF_CHAINS].n++;
            return;
        }
    }
}

static void prof_chain(void)
{
    /* (Cemu: the suspended thread's srr0 read reversed, like the "pc" counts) */
    prof_chain_at(__builtin_bswap32(sProf->context.srr0), sProf->context.lr, sProf->context.gpr[1]);
}

static void prof_count(uint32_t (*t)[2], uint32_t addr)
{
    uint32_t h = (addr >> 2) * 2654435761u, k;
    for (k = 0; k < PROF_SLOTS; k++, h++) {
        uint32_t *e = t[h % PROF_SLOTS];
        if (e[0] == addr || e[0] == 0) {
            e[0] = addr;
            e[1]++;
            return;
        }
    }
}

static void prof_write(void)
{
    FILE *fp = fopen(ROOT "/prof.txt", "w");
    uint32_t k;
    if (fp == NULL) {
        return;
    }
    fprintf(fp, "samples %u\n", (unsigned)sProfSamples);
    for (k = 0; k < PROF_SLOTS; k++) {
        if (sProfPc[k].n) {
            fprintf(fp, "pc %08X %u\n", (unsigned)sProfPc[k].addr, (unsigned)sProfPc[k].n);
        }
        if (sProfLr[k].n) {
            fprintf(fp, "lr %08X %u\n", (unsigned)sProfLr[k].addr, (unsigned)sProfLr[k].n);
        }
    }
    for (k = 0; k < PROF_CHAINS; k++) {
        if (sProfSt[k].n) {
            int d;
            fprintf(fp, "st %u", (unsigned)sProfSt[k].n);
            for (d = 0; d < PROF_DEPTH; d++) {
                fprintf(fp, " %08X", (unsigned)sProfSt[k].a[d]);
            }
            fprintf(fp, "\n");
        }
    }
    fclose(fp);
}

void gx2rt_perf_take(uint32_t *presents, uint32_t *maxGapUs); /* gx2_rt.c */

/* On the console a thread running on another core is stopped by OSSuspendThread only when it next enters the
   kernel: every sample of the first console profiles was at the same kernel address (0103D2FC), the chains only
   the moments the game called the system (getenv's lock, the sound's mutex, file reads). Instead (the default;
   BT4_PROF_SUSPEND=1 for the old way, which suits Cemu): a periodic alarm on the sampled thread's core, every
   millisecond. Its callback runs in the timer interrupt with the interrupted context: the thread's true PC, LR and
   stack, wherever it was. Samples taken while another thread had the core (its stack outside the sampled one's)
   count as "other". */
static OSAlarm sProfAlarm;
static uint32_t sProfOther, sProfGated;
/* BT4_PROF_GATE=1: only the samples taken while gPortProfGate is 1 (gs_core.c sets it while the render thread
   runs a list that is drawn: the lists the game waits for); =2: only those while it is 2 (a list not drawn) */
volatile int gPortProfGate = 1;
static int sProfGate;
/* =3: only the samples taken while the game's fight frame is in its phase BT4_PROF_PHASE (default 4, Battle_Update)
   and has been for more than BT4_PROF_LONG ms (default 20): what the long frames do (gs_core.c Port_Phase sets these,
   little-endian) */
volatile uint32_t gPortPhaseNow = 0xFFFFFFFFu, gPortPhaseUs;
static uint32_t sProfPhase = 4, sProfLongUs = 20000;
static void prof_alarm(OSAlarm *alarm, OSContext *ctx)
{
    uint32_t sp = ctx->gpr[1];
    (void)alarm;
    uint32_t gate = (uint32_t)gPortProfGate;
    if (gate >= 0x1000000u) { /* (gs_core.c is built little-endian: its stores land byte-swapped) */
        gate = __builtin_bswap32(gate);
    }
    if (sProfGate == 3) { /* (no clock here, in the alarm: the samples in a row that saw the same phase mark) */
        static uint32_t lastMark, inRow;
        uint32_t ph = __builtin_bswap32(gPortPhaseNow), mark = gPortPhaseUs;
        inRow = mark == lastMark ? inRow + 1 : 0;
        lastMark = mark;
        if (ph != sProfPhase || inRow * 1000u < sProfLongUs) { /* (the alarm: every 1 ms) */
            sProfGated++;
            return;
        }
    } else if (sProfGate && gate != (uint32_t)sProfGate) {
        sProfGated++;
        return;
    }
    if (sp < (uint32_t)sProf->stackEnd || sp >= (uint32_t)sProf->stackStart) {
        sProfOther++;
        return;
    }
    prof_count((uint32_t (*)[2])sProfPc, ctx->srr0);
    prof_count((uint32_t (*)[2])sProfLr, ctx->lr);
    prof_chain_at(ctx->srr0, ctx->lr, sp);
    sProfSamples++;
}

static int prof_alarm_host(int argc, void *argv)
{
    (void)argc;
    (void)argv;
    OSCreateAlarm(&sProfAlarm);
    OSSetPeriodicAlarm(&sProfAlarm, OSGetTime() + OSMillisecondsToTicks(1), OSMillisecondsToTicks(1), prof_alarm);
    printf("BT4 Wii U: profiler: a 1 ms alarm on core %u\n", (unsigned)OSGetCoreId());
    while (!sGameDone) {
        OSSleepTicks(OSSecondsToTicks(1));
    }
    OSCancelAlarm(&sProfAlarm);
    return 0;
}

/* BT4_CORE_SPARE=1: a thread of the lowest priority on each core counts while nothing else wants the core; every
   10 s it says how many millions of rounds it made a second (a core with nothing else to do: the most there is).
   For finding a core with time to spare only. */
static volatile uint32_t sSpare[3], sSpareNew[3];
static int spare_thread(int core, void *argv)
{
    OSTime next = OSGetTime() + OSSecondsToTicks(10);
    uint32_t n = 0;
    (void)argv;
    while (!sGameDone) {
        uint32_t k;
        for (k = 0; k < 65536; k++) {
            __asm__ volatile("" ::: "memory");
        }
        n++;
        if (OSGetTime() >= next) {
            sSpare[core] = n * 65536u / 10u; /* (printed by the main loop: no lock taken at this priority) */
            sSpareNew[core] = 1;
            n = 0;
            next += OSSecondsToTicks(10);
        }
    }
    return 0;
}

static int profiler(int argc, void *argv)
{
    OSTime next = OSGetTime() + OSSecondsToTicks(20);
    int from = atoi(getenv("BT4_PROF"));
    (void)argc;
    (void)argv;
    if (from > 1) { /* BT4_PROF=<s> (more than 1): sampling starts that many seconds after the start */
        OSSleepTicks(OSSecondsToTicks(from));
        next = OSGetTime() + OSSecondsToTicks(20);
    }
    sProfGate = getenv("BT4_PROF_GATE") != NULL ? atoi(getenv("BT4_PROF_GATE")) : 0;
    if (getenv("BT4_PROF_PHASE") != NULL) {
        sProfPhase = (uint32_t)atoi(getenv("BT4_PROF_PHASE"));
    }
    if (getenv("BT4_PROF_LONG") != NULL) {
        sProfLongUs = (uint32_t)atoi(getenv("BT4_PROF_LONG")) * 1000u;
    }
    if (getenv("BT4_PROF_RENDER") != NULL && gx2rt_thread() != NULL) {
        sProf = gx2rt_thread();
        printf("BT4 Wii U: profiling the GX2 thread\n");
    }
    if (getenv("BT4_PROF_SUSPEND") == NULL || atoi(getenv("BT4_PROF_SUSPEND")) == 0) {
        static OSThread host __attribute__((aligned(16)));
        static uint8_t hostStack[8 << 10] __attribute__((aligned(16)));
        /* (the alarm fires on the core it was set on: the sampled thread's) */
        uint32_t aff = sProf->attr & OS_THREAD_ATTRIB_AFFINITY_ANY;
        if (OSCreateThread(&host, prof_alarm_host, 0, NULL, hostStack + sizeof hostStack, sizeof hostStack, 12,
                           (OSThreadAttributes)(aff ? aff : OS_THREAD_ATTRIB_AFFINITY_CPU1))) {
            OSResumeThread(&host);
        }
        while (!sGameDone) {
            OSSleepTicks(OSSecondsToTicks(20));
            printf("BT4 Wii U: profiler: %u samples, %u with another thread on the core, %u outside the gate\n", (unsigned)sProfSamples,
                   (unsigned)sProfOther, (unsigned)sProfGated);
            prof_write();
        }
        return 0;
    }
    while (!sGameDone) {
        int i;
        OSSleepTicks(OSMicrosecondsToTicks(2000));
        OSSuspendThread(sProf);
        for (i = 0; i < 50 && !OSIsThreadSuspended(sProf); i++) {
            OSSleepTicks(OSMicrosecondsToTicks(100));
        }
        if (OSIsThreadSuspended(sProf)) {
            prof_count((uint32_t (*)[2])sProfPc, sProf->context.srr0);
            prof_count((uint32_t (*)[2])sProfLr, sProf->context.lr);
            prof_chain();
            sProfSamples++;
        }
        OSResumeThread(sProf);
        if (OSGetTime() >= next) {
            prof_write();
            next = OSGetTime() + OSSecondsToTicks(20);
        }
    }
    prof_write();
    return 0;
}

/* BT4_FREE_CHECK=1 (test only): freed blocks are kept back for a while (a ring of up to 4096 blocks / 12 MB, blocks
   of up to 1 MB), filled with a pattern; when one leaves the ring, at each watchdog second and at a fault, the
   pattern is checked. A block written after it was freed is reported with its size, the first word changed and the
   two return addresses of its free (the code that let it go, so the code still using it is near). The game's own
   free calls come here (--wrap=free, ppc_headless.py); the C library's internal ones (realloc) do not. */
extern void __real_free(void *p);
#define FQ_N 4096u
#define FQ_BYTES (12u << 20)
#define FQ_PAT 0xFEEDF00Du
typedef struct { uint32_t *p; uint32_t words, by0, by1; } FqEnt;
static FqEnt sFq[FQ_N];
static uint32_t sFqHead, sFqCount, sFqBytes, sFqReports;
static int sFqOn = -1;
static void fq_check(const FqEnt *e, int where)
{
    uint32_t k, first = 0xFFFFFFFFu, changed = 0;
    for (k = 0; k < e->words; k++) {
        if (e->p[k] != FQ_PAT) {
            changed++;
            if (first == 0xFFFFFFFFu) {
                first = k;
            }
        }
    }
    if (changed != 0 && sFqReports++ < 40) {
        OSReport("BT4 Wii U: FREE CHECK (%d): block %08X of %u bytes written after its free: %u words, first +%u = %08X; freed by %08X < %08X\n",
                 where, (unsigned)(uintptr_t)e->p, (unsigned)e->words * 4u, (unsigned)changed, (unsigned)first * 4u,
                 (unsigned)e->p[first], (unsigned)e->by0, (unsigned)e->by1);
    }
}
void Port_FreeCheckAll(int where)
{
    uint32_t i;
    if (sFqOn <= 0) {
        return;
    }
    __malloc_lock(_REENT);
    for (i = 0; i < sFqCount; i++) {
        fq_check(&sFq[(sFqHead + FQ_N - 1u - i) % FQ_N], where);
    }
    __malloc_unlock(_REENT);
}
void __wrap_free(void *p)
{
    uint32_t size, k;
    FqEnt *e;
    if (sFqOn < 0) {
        const char *v = getenv("BT4_FREE_CHECK");
        sFqOn = v != NULL && atoi(v) != 0;
    }
    if (sFqOn == 0 || p == NULL) {
        __real_free(p);
        return;
    }
    size = (uint32_t)malloc_usable_size(p) & ~3u;
    if (size == 0 || size > (1u << 20)) {
        __real_free(p);
        return;
    }
    __malloc_lock(_REENT);
    while (sFqCount != 0 && (sFqCount == FQ_N || sFqBytes + size > FQ_BYTES)) { /* (the oldest leaves, checked) */
        FqEnt *o = &sFq[(sFqHead + FQ_N - sFqCount) % FQ_N];
        fq_check(o, 0);
        sFqBytes -= o->words * 4u;
        sFqCount--;
        __real_free(o->p);
    }
    for (k = 0; k < size / 4u; k++) {
        ((uint32_t *)p)[k] = FQ_PAT;
    }
    e = &sFq[sFqHead];
    e->p = (uint32_t *)p;
    e->words = size / 4u;
    e->by0 = (uint32_t)(uintptr_t)__builtin_return_address(0);
    e->by1 = (uint32_t)(uintptr_t)__builtin_return_address(1);
    sFqHead = (sFqHead + 1u) % FQ_N;
    sFqCount++;
    sFqBytes += size;
    __malloc_unlock(_REENT);
}

/* WiiU-PORT-LAB: a fault (DSI, ISI, program) in any of the program's threads: the registers and the stack's return
   addresses go to the log and the program asks to go back to the Wii U Menu (the same request as HOME > close), so a
   crash ends the program instead of stopping the console on the system's crash screen. The faulting thread is sent
   on to crash_park (no printing inside the exception itself: the thread may hold the log's lock... then the line is
   lost, the exit still asked for by the watchdog thread). BT4_CRASH_EXIT=0: the system's own handling. */
static volatile int sCrashType;
static volatile uint32_t sCrashReg[6], sCrashStack[12], sCrashThread;
/* (the C library's heap lock, wut's: an uninterruptible spin lock, which keeps the core's interrupts off while it is
   held. A thread that faults inside malloc / free / mallinfo still holds it: its core then never takes another
   interrupt, the system's heartbeat on it fails and the whole console stops (2026-12-22: "PPC Core 0 Heartbeat
   Failed!" after a fault in mallinfo). The faulting thread, sent on to crash_park / crash_quiet, gives it back first.
   The lock is static in wut_thread.o; its address is read from __syscall_malloc_lock's own lis / addi, which the
   loader has relocated) */
extern void __syscall_malloc_lock(void *reent);
static int crash_heap_unlock(void)
{
    const uint32_t *code = (const uint32_t *)(uintptr_t)__syscall_malloc_lock;
    OSSpinLock *lock;
    int n = 0;
    if ((code[0] & 0xFFFF0000u) != 0x3C600000u || (code[1] & 0xFFFF0000u) != 0x38630000u) {
        return -1; /* (not the code expected: left alone) */
    }
    lock = (OSSpinLock *)(uintptr_t)(((code[0] & 0xFFFFu) << 16) + (int32_t)(int16_t)(code[1] & 0xFFFFu));
    while (lock->owner == (uint32_t)(uintptr_t)OSGetCurrentThread() && n < 64) {
        OSUninterruptibleSpinLock_Release(lock);
        n++;
    }
    return n;
}
static void crash_park(void)
{
    int i, unlocked = crash_heap_unlock();
    OSReport("BT4 Wii U: EXCEPTION %s in thread %08X: pc %08X lr %08X dar %08X (OSReport)\n",
             sCrashType == 2 ? "DSI" : sCrashType == 3 ? "ISI" : "program", (unsigned)sCrashThread, (unsigned)sCrashReg[0],
             (unsigned)sCrashReg[1], (unsigned)sCrashReg[3]);
    printf("BT4 Wii U: EXCEPTION %s in thread %08X: pc %08X lr %08X sp %08X dar %08X dsisr %08X\n",
           sCrashType == 2 ? "DSI" : sCrashType == 3 ? "ISI" : "program", (unsigned)sCrashThread, (unsigned)sCrashReg[0],
           (unsigned)sCrashReg[1], (unsigned)sCrashReg[2], (unsigned)sCrashReg[3], (unsigned)sCrashReg[4]);
    if (unlocked != 0) {
        printf("BT4 Wii U: EXCEPTION: the heap's lock was held by the faulting thread (%d): given back\n", unlocked);
    }
    {   /* (BT4_FREE_CHECK: what the quarantine of freed blocks holds that was written since) */
        extern void Port_FreeCheckAll(int where);
        Port_FreeCheckAll(9);
    }
    printf("BT4 Wii U: EXCEPTION stack:");
    for (i = 0; i < 12 && sCrashStack[i] != 0; i++) {
        printf(" %08X", (unsigned)sCrashStack[i]);
    }
    printf("\n");
    fr_dump("exception");
    fflush(stdout);
    SYSLaunchMenu();
    for (;;) {
        OSSleepTicks(OSSecondsToTicks(1));
    }
}
/* (a fault after the first: parked without printing or asking again. Sending each one to crash_park printed the first
   report again for every fault and, a thread faulting there again, the faults went round until the system itself
   stopped: the console needed a restart, 2026-12-17) */
static void crash_quiet(void)
{
    crash_heap_unlock();
    for (;;) {
        OSSleepTicks(OSSecondsToTicks(1));
    }
}
static BOOL crash_any(int type, OSContext *ctx)
{
    uint32_t sp = ctx->gpr[1];
    int i;
    if (sCrashType != 0) { /* (a second fault, the first one's thread or another: park it too) */
        ctx->srr0 = (uint32_t)(uintptr_t)crash_quiet;
        ctx->gpr[1] = (ctx->gpr[1] - 1024) & ~15u;
        return TRUE;
    }
    sCrashType = type;
    sCrashThread = (uint32_t)(uintptr_t)OSGetCurrentThread();
    sCrashReg[0] = ctx->srr0;
    sCrashReg[1] = ctx->lr;
    sCrashReg[2] = sp;
    sCrashReg[3] = ctx->dar;
    sCrashReg[4] = ctx->dsisr;
    for (i = 0; i < 12 && (sp & 3) == 0 && OSIsAddressValid(sp); i++) { /* (as dump_thread: the caller's frame holds it) */
        uint32_t next = *(const uint32_t *)(uintptr_t)sp;
        if (next <= sp || next - sp > 0x100000u || !OSIsAddressValid(next + 4)) {
            break;
        }
        sCrashStack[i] = *(const uint32_t *)(uintptr_t)(next + 4);
        sp = next;
    }
    ctx->srr0 = (uint32_t)(uintptr_t)crash_park;
    ctx->gpr[1] = (ctx->gpr[1] - 1024) & ~15u; /* (below the faulting frame, which the dump read) */
    return TRUE;
}
static BOOL crash_dsi(OSContext *ctx) { return crash_any(2, ctx); }
static BOOL crash_isi(OSContext *ctx) { return crash_any(3, ctx); }
static BOOL crash_prog(OSContext *ctx) { return crash_any(6, ctx); }
static void crash_init(void)
{
    if (getenv("BT4_CRASH_EXIT") != NULL && atoi(getenv("BT4_CRASH_EXIT")) == 0) {
        return;
    }
    OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_DSI, crash_dsi);
    OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_ISI, crash_isi);
    OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_PROGRAM, crash_prog);
}

/* BT4_DIAG=<s>: which threads use the cores. A sampler thread on core 0 looks, every millisecond, at the state of each
   thread of the program (the process's list of active threads, the system's own in it: GX2's, sound's, ProcUI's):
   running (on a core now) or ready (wanting a core and not given one: the core is contended). Nothing is stopped:
   the state is only read. Every <s> seconds the watchdog prints the shares: running % is the thread's use of a core,
   ready % its time held back. (The system's coreTimeConsumedNs was tried first: it did not count the game's thread.)
   Read with the host's diag.py. The walk is not under the scheduler's lock: threads come and go rarely in a fight,
   and it stops at anything that does not look like a thread. */
#define DIAG_MAX 64
static struct { OSThread *t; uint32_t run, ready; } sDiag[DIAG_MAX];
static volatile int sDiagN;
static volatile uint32_t sDiagSamples;
static int diag_list(OSThread **list)
{
    OSThread *t = OSGetCurrentThread();
    int n = 0, guard;
    for (guard = 0; guard < DIAG_MAX && t->activeLink.prev != NULL && OSIsAddressValid((uint32_t)(uintptr_t)t->activeLink.prev); guard++) {
        t = t->activeLink.prev; /* (to the list's start) */
    }
    for (; t != NULL && n < DIAG_MAX && OSIsAddressValid((uint32_t)(uintptr_t)t) && t->tag == OS_THREAD_TAG; t = t->activeLink.next) {
        list[n++] = t;
    }
    return n;
}
static int diag_sampler(int argc, void *argv)
{
    OSThread *list[DIAG_MAX];
    int n = 0, i, k, round = 0;
    (void)argc;
    (void)argv;
    while (!sGameDone) {
        if ((round++ & 1023) == 0) {
            n = diag_list(list); /* (again every second: threads made since) */
            for (i = 0; i < n; i++) {
                for (k = 0; k < sDiagN && sDiag[k].t != list[i]; k++) {
                }
                if (list[i] == OSGetCurrentThread()) { /* (not itself: it runs whenever it looks) */
                    continue;
                }
                if (k == sDiagN && sDiagN < DIAG_MAX) {
                    sDiag[k].t = list[i];
                    sDiagN = k + 1;
                }
            }
        }
        for (k = 0; k < sDiagN; k++) {
            int st = sDiag[k].t->state;
            sDiag[k].run += st == OS_THREAD_STATE_RUNNING;
            sDiag[k].ready += st == OS_THREAD_STATE_READY;
        }
        sDiagSamples++;
        OSSleepTicks(OSMicrosecondsToTicks(1000));
    }
    return 0;
}
static void diag_report(unsigned tick)
{
    uint32_t samples = sDiagSamples, core[4] = {0, 0, 0, 0};
    int k, n = sDiagN;
    sDiagSamples = 0;
    printf("diag: %u s, %d threads, %u samples\n", tick, n, (unsigned)samples);
    for (k = 0; k < n; k++) {
        OSThread *th = sDiag[k].t;
        uint32_t run = sDiag[k].run, ready = sDiag[k].ready;
        unsigned aff = (unsigned)th->attr & 7u;
        const char *name = th->name != NULL && OSIsAddressValid((uint32_t)(uintptr_t)th->name) ? th->name : "-";
        sDiag[k].run = sDiag[k].ready = 0;
        if (samples == 0 || (run == 0 && ready == 0)) {
            continue;
        }
        core[aff == 1 ? 0 : aff == 2 ? 1 : aff == 4 ? 2 : 3] += run;
        printf("diag thread %08X entry %08X name %s core-mask %u prio %d: running %u %% ready %u %%\n",
               (unsigned)(uintptr_t)th, (unsigned)(uintptr_t)th->entryPoint, name, aff, (int)th->priority,
               (unsigned)(run * 100u / samples), (unsigned)(ready * 100u / samples));
    }
    if (samples != 0) {
        printf("diag cores: core0 %u %%, core1 %u %%, core2 %u %%, any-core threads %u %% (of one core)\n",
               (unsigned)(core[0] * 100u / samples), (unsigned)(core[1] * 100u / samples), (unsigned)(core[2] * 100u / samples),
               (unsigned)(core[3] * 100u / samples));
    }
    wpl_log_sync();
}
static void diag_init(void)
{
    static OSThread th __attribute__((aligned(16)));
    static uint8_t stack[16 << 10] __attribute__((aligned(16)));
    if (getenv("BT4_DIAG") == NULL || atoi(getenv("BT4_DIAG")) <= 0) {
        return;
    }
    if (OSCreateThread(&th, diag_sampler, 0, NULL, stack + sizeof stack, sizeof stack, 10, OS_THREAD_ATTRIB_AFFINITY_CPU0)) {
        OSSetThreadName(&th, "diag sampler");
        OSResumeThread(&th);
    }
}

static int watchdog(int argc, void *argv)
{
    extern unsigned gPortVBlanks; /* plat_stub.c (stored little-endian by the game's code: only compared here) */
    unsigned last = gPortVBlanks, still = 0, tick = 0;
    (void)argc;
    (void)argv;
    int perf = getenv("BT4_PERF") != NULL && atoi(getenv("BT4_PERF")) != 0;
    /* BT4_LOG_REOPEN=0: the logs are not reopened every 5 s (see below) */
    int reopen = getenv("BT4_LOG_REOPEN") == NULL || atoi(getenv("BT4_LOG_REOPEN")) != 0;
    /* BT4_PERF_END=<s>: the perf lines are kept in memory and written to perf.txt once, at that second (with the
       reopening off, nothing else touches the SD card's files from this thread while the game is measured) */
    unsigned perfEnd = getenv("BT4_PERF_END") != NULL ? (unsigned)atoi(getenv("BT4_PERF_END")) : 0;
    static char perfBuf[16384];
    size_t perfLen = 0;
    uint32_t perfVb = 0;
    /* BT4_STALL_EXIT=<s>: the game's vblanks still, or no picture shown (with BT4_PERF), for that many seconds: the
       game is taken for stuck, and the program asks to go back to the Wii U Menu (for unattended test runs: a long
       stall then ends the run instead of holding the console). Off by default. */
    unsigned stallExit = getenv("BT4_STALL_EXIT") != NULL ? (unsigned)atoi(getenv("BT4_STALL_EXIT")) : 0, noPicture = 0;
    int exitAsked = 0;
    unsigned diag = getenv("BT4_DIAG") != NULL ? (unsigned)atoi(getenv("BT4_DIAG")) : 0;
    OSSetThreadName(OSGetCurrentThread(), "watchdog");
    while (!sGameDone) {
        OSSleepTicks(OSSecondsToTicks(1));
        if (reopen && tick % 5 == 4) { /* Cemu writes a file of its SD card to the host only when it is closed: reopen the logs */
            freopen(ROOT "/log.txt", "a", stdout);
            freopen(ROOT "/err.txt", "a", stderr);
            setvbuf(stdout, NULL, _IOLBF, 0);
            setvbuf(stderr, NULL, _IONBF, 0);
        }
        if (perf) { /* BT4_PERF=1: every second, pictures shown, vblanks counted by the game (60 = full speed), the
                       longest wait between two pictures */
            uint32_t presents, gap, vb = __builtin_bswap32(gPortVBlanks);
            gx2rt_perf_take(&presents, &gap);
            noPicture = presents == 0 && tick > 20 ? noPicture + 1 : 0; /* (the first seconds: the logos load) */
            if (perfEnd == 0) {
                extern volatile uint32_t gUploadCt32Bytes; /* upload_rt.c */
                uint32_t up = gUploadCt32Bytes;
                gUploadCt32Bytes = 0;
                printf("perf: %u s: %u pictures, %u vblanks, longest gap %u.%u ms, %u sound underruns, %u KB of 32-bit textures\n",
                       tick + 1, (unsigned)presents, (unsigned)(vb - perfVb), (unsigned)(gap / 1000),
                       (unsigned)(gap / 100 % 10), (unsigned)iort_audio_underruns(), (unsigned)(up >> 10));
                {   /* plat_fastvec.c: the matrix products done in the processor's arithmetic, compared (BT4_FASTVEC_CHECK=1) */
                    extern unsigned gFastvecChecked, gFastvecDiffer, gFastvecWide, gFastvecMtxChecked, gFastvecMtxDiffer;
                    extern int gFastvecCheck;
                    if (gFastvecCheck && (tick + 1) % 10 == 0) {
                        printf("fastvec: %u compared, %u differed, %u the double way; Mtx_Mul: %u compared (the VU0 state after it too), %u differed\n",
                               __builtin_bswap32(gFastvecChecked), __builtin_bswap32(gFastvecDiffer), __builtin_bswap32(gFastvecWide),
                               __builtin_bswap32(gFastvecMtxChecked), __builtin_bswap32(gFastvecMtxDiffer)); /* (the game's memory is little-endian) */
                    }
                }
            } else if (perfLen < sizeof perfBuf - 128) {
                perfLen += (size_t)snprintf(perfBuf + perfLen, sizeof perfBuf - perfLen,
                                            "perf: %u s: %u pictures, %u vblanks, longest gap %u.%u ms, %u sound underruns\n",
                                            tick + 1, (unsigned)presents, (unsigned)(vb - perfVb), (unsigned)(gap / 1000),
                                            (unsigned)(gap / 100 % 10), (unsigned)iort_audio_underruns());
            }
            perfVb = vb;
            if (perfEnd != 0 && tick + 1 == perfEnd) {
                FILE *fp = fopen(ROOT "/perf.txt", "w");
                if (fp != NULL) {
                    fwrite(perfBuf, 1, perfLen, fp);
                    fclose(fp);
                }
            }
        }
        if (++tick % 10 == 0 || tick <= 60) { /* progress, every 10 s (every second for the first minute) */
            extern volatile const char *gx2rt_where; /* gx2_rt.c: where the GX2 thread last was */
            extern volatile uint32_t gx2rt_draws;
            extern void gx2rt_gpu_stamps(unsigned long long *submitted, unsigned long long *retired);
            unsigned long long sub, ret;
            gx2rt_gpu_stamps(&sub, &ret);
            extern int Port_HeapProbe(int where);
            struct mallinfo mi;
            Port_FreeCheckAll(6);
            if (Port_HeapProbe(6)) { /* (BT4_HEAP_CHECK: a damaged heap is not walked by mallinfo, which would fault) */
                mi = mallinfo(); /* (the C library's heap: the game's malloc and GX2's buffers; a leak shows here) */
            } else {
                memset(&mi, 0, sizeof mi);
            }
            printf("BT4 Wii U: %u s, vblank %u, gx2 at %s, %u draws, GPU submitted %llu retired %llu, heap %u KB in use, %u KB free of %u KB\n", tick,
                   __builtin_bswap32(gPortVBlanks), (const char *)gx2rt_where, (unsigned)gx2rt_draws, sub, ret,
                   (unsigned)mi.uordblks >> 10, (unsigned)mi.fordblks >> 10, (unsigned)mi.arena >> 10);
            if (tick <= 60) { /* (onto the card now: a console that stops still leaves this) */
                fflush(stdout);
                freopen(ROOT "/log.txt", "a", stdout);
                setvbuf(stdout, NULL, _IOLBF, 0);
            }
        }
        if (getenv("BT4_WATCH_TEST") != NULL && tick == (unsigned)atoi(getenv("BT4_WATCH_TEST"))) {
            dump_game_thread(__builtin_bswap32(gPortVBlanks)); /* (BT4_WATCH_TEST=<s>: one dump then, to check it) */
        }
        if (gPortVBlanks != last) {
            last = gPortVBlanks;
            still = 0;
        } else if (++still == WATCH_SECONDS) {
            dump_game_thread(__builtin_bswap32(last));
        }
        if (diag != 0 && (tick % diag) == 0) {
            diag_report(tick);
        }
        if (getenv("BT4_CRASH_TEST") != NULL && tick == (unsigned)atoi(getenv("BT4_CRASH_TEST"))) {
            printf("BT4 Wii U: crash test: a store to address 0\n"); /* (BT4_CRASH_TEST=<s>: checks crash_init) */
            fflush(stdout);
            *(volatile uint32_t *)(uintptr_t)0 = 0;
        }
        if (sCrashType != 0 && !exitAsked) { /* (crash_park asks too; this in case its thread could not print) */
            exitAsked = 1;
            OSReport("BT4 Wii U: EXCEPTION type %d pc %08X: exit asked for by the watchdog\n", sCrashType, (unsigned)sCrashReg[0]);
            printf("BT4 Wii U: EXCEPTION: exit asked for by the watchdog\n");
            fflush(stdout);
            SYSLaunchMenu();
        }
        if (stallExit != 0 && !exitAsked && (still >= stallExit || noPicture >= stallExit)) {
            exitAsked = 1;
            OSReport("BT4 Wii U: STALL\n");
            if (still < stallExit) { /* (no picture, the game going on: not dumped above) */
                dump_game_thread(__builtin_bswap32(gPortVBlanks));
            }
            printf("BT4 Wii U: STALL: %s for %u s: exit asked for\n", still >= stallExit ? "vblanks still" : "no picture",
                   still >= stallExit ? still : noPicture);
            fflush(stdout);
            SYSLaunchMenu();
        }
    }
    return 0;
}

/* exit() from the game's thread (a test's end, the demo fight's end with BT3_DEMO): only that thread ends, and the
   main thread returns as when the game returns. Called there, the C library's exit shut ProcUI down while the main
   thread was still asking it for messages: on the console an OSPanic in procui.c (line 641) and a system error that
   needed the console restarted. From any other thread: the library's own exit. */
void __real_exit(int code) __attribute__((noreturn));
void __wrap_exit(int code)
{
    if (OSGetCurrentThread() == &sGame) {
        sResult = code;
        fflush(stdout);
        fflush(stderr);
        OSExitThread(code);
    }
    __real_exit(code);
}

int __wrap_main(int argc, char **argv)
{
    static OSThread watch __attribute__((aligned(16)));
    static uint8_t watchStack[16 << 10] __attribute__((aligned(16)));
    OSThread *thread = &sGame;
    uint8_t *stack;
    (void)argc;
    (void)argv;

    __eabi();
    OSInitSpinLock(&sAtomic64);
    if (wpl_window == 0) {
        OSFatal("BT4: the constructors did not run (no address window)");
    }
    mkdir(ROOT, 0777); /* (an installed title: the card may have no bt4 folder yet) */
    mkdir(ROOT "/saves", 0777);
    if (chdir(ROOT) != 0) {
        OSReport("BT4: no folder %s on the SD card\n", ROOT);
    }
    freopen(ROOT "/log.txt", "w", stdout);
    freopen(ROOT "/err.txt", "w", stderr); /* (not log.txt: two FILEs on one file write over each other) */
    setvbuf(stdout, NULL, _IOLBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    printf("BT4 Wii U: window 0x%08X, game block %p (%u MB)\n", wpl_window, (void *)sBlock,
           (unsigned)((WPL_WIIU_GAME_HI - WPL_WIIU_GAME_LO) >> 20));
    env_file();
    printf("BT4 Wii U: build %s\n", getenv("BT4_BUILD_ID") != NULL ? getenv("BT4_BUILD_ID") : "?");
    if (getenv("BT4_MEMBENCH") != NULL && atoi(getenv("BT4_MEMBENCH")) != 0) {
        mem_bench();
    }
    sSbrkZero = getenv("BT4_SBRK_ZERO") == NULL || atoi(getenv("BT4_SBRK_ZERO")) != 0;
    sSbrkFill = getenv("BT4_SBRK_FILL") != NULL ? (int)strtol(getenv("BT4_SBRK_FILL"), NULL, 0) : 0;
    printf("BT4 Wii U: program and game data in %s (BT3_DATA %s), %d of 4 archives from packs\n", home(),
           getenv("BT3_DATA"), sPakArchives);
    pakrt_report();
    env_default("BT3_SAVES", ROOT "/saves");
    /* the game itself, from its title screen (sound and controllers: sdl_wiiu.c); env.txt BT3_DEMO=1 runs the attract-mode
       demo fight instead (no controller needed: the speed and checksum runs) */
    settings_file();
    if (access(ROOT "/headless", F_OK) == 0) {
        env_default("BT3_GS", "none");
    }
    env_default("BT3_GS", "gpu");
    env_default("BT3_GPU_API", "gx2");
    /* The render thread (gs_core.c): the GS list, the back end and GX2 on a thread of their own, pinned to core 2 by
       gx2_rt.c, while the game computes the next tick on core 1. Attract fight in Cemu: 13 -> 17-19 pictures a second.
       It needed the condition-variable waits of platform/wpl_libc_le.c (wut's lost wake-ups in Cemu's multi-core
       mode). On the console it was slower at first (menus 13 pictures a second): the copy of each frame's list for
       the thread, by memcpy, took 60 % of the game thread; by DMA (upload_rt.c Port_DmaCopy) the menus run at 60 and
       the demo fight gains ~15 % over one thread. HOME and exit stop it safely (gx2_rt.c park_cb). On by default;
       env.txt BT3_GS_THREAD=0: everything on the game's thread. */
    env_default("BT3_GS_THREAD", "1");
    {
        extern int gFastvecCheck; /* plat_fastvec.c */
        gFastvecCheck = getenv("BT4_FASTVEC_CHECK") != NULL && atoi(getenv("BT4_FASTVEC_CHECK")) != 0;
    }
    /* Texture decoding on the game thread. With gs_draw.c's decode workers (pthreads) the game thread waits for
       good in pthread_cond_wait(sDecDone) in Cemu's multi-core mode, at a random job, although the worker has counted
       sDecBusy down to 0 and signalled under the mutex (checked in the compiled code and in wut's __syscall_cond_*; Cemu's
       OSWaitCond releases the mutex and sleeps under one scheduler lock). Not seen in Cemu's single-core mode; the cause
       is not found yet (docs/PROJECT_STATE.md). env.txt BT3_TEX_THREADS=n turns the workers back on. */
    env_default("BT3_TEX_THREADS", "0");
    env_default("BT3_INTERP", "0");
    /* two list slots (gs_core.c): the game's next tick goes on while a drawn list (~60 ms) is drawn; the list copied
       whole at the hand-over. Console A/B: fight 40.1 -> 41.9 vblanks/s, 9.1 -> 10.05 pictures/s. =0: one slot */
    env_default("BT4_LIST_AHEAD", "1");
    /* the pad read does not wait for the render thread's last list (plat_stub.c scePad2Read): 22-33 ms on most ticks that
       were on time. Heavy demo: game frames over 40 ms 240 -> 39. =1: as on a PC */
    env_default("BT4_PAD_LIST_WAIT", "0");
    { /* the fights' resolution, chosen in the options (io_rt.c) */
        extern int iort_scale(void);
        char scale[16];
        snprintf(scale, sizeof scale, "%d.%02d", iort_scale() / 100, iort_scale() % 100);
        env_default("BT3_SCALE", scale);
    }
    /* The menus as the PC port shows them on a 16:9 screen: its widescreen menu layout (backdrops across the
       width, 2D at its true shape) at twice the console's resolution. Fights are 16:9 too, at BT3_SCALE (measured
       in Cemu: 29.0 / 28.2 fps against 29.5 / 28.5 at 4:3). env.txt BT3_WIDE=0 / BT3_MENU_SCALE=0 turn each part
       off; BT3_FIGHT_43=1 keeps fights 4:3. */
    env_default("BT3_WIDE", "1");
    env_default("BT3_FIGHT_43", "0");
    env_default("BT3_MENU_SCALE", "2");
    /* The decoded textures kept (gs_draw.c's working set; 192 MB on a PC): 128 MB here. The C library's heap is
       ~840 MB, and with the render targets' pool (gx2_rt.c, 128 MB) a 30-minute demo loop left ~35 MB free, in
       pieces: songs of 3-5 MB could not be loaded. */
    env_default("BT3_TEXTURE_CACHE_MB", "128");
    mkdir(ROOT "/shots", 0777);
    /* sound: AX through wiiu/sdl_wiiu.c + io_rt.c (env.txt BT3_NOSOUND=1 turns it off) */
    env_default("BT4_MUSIC_NO_CACHE", "1");
    /* BT3_HASH (the per-vblank state checksum, to compare with x86-64) is not on by default: hashing the whole
       game memory every vblank took 78 % of the game thread (BT4_PROF). env.txt BT3_HASH=fs:/vol/external01/bt4/hash.txt. */

    stack = MEMAllocFromDefaultHeapEx(GAME_STACK, 16);
    if (stack == NULL || !OSCreateThread(thread, game_thread, 0, NULL, stack + GAME_STACK, GAME_STACK, 16,
                                         OS_THREAD_ATTRIB_AFFINITY_CPU1)) {
        OSFatal("BT4: cannot start the game thread");
    }
    if (getenv("BT4_PROF") != NULL && atoi(getenv("BT4_PROF")) != 0) {
        static OSThread prof __attribute__((aligned(16)));
        static uint8_t profStack[16 << 10] __attribute__((aligned(16)));
        if (OSCreateThread(&prof, profiler, 0, NULL, profStack + sizeof profStack, sizeof profStack, 14,
                           OS_THREAD_ATTRIB_AFFINITY_CPU0)) {
            OSSetThreadName(&prof, "profiler");
            OSResumeThread(&prof);
            printf("BT4 Wii U: profiler on (prof.txt)\n");
        }
    }
    if (getenv("BT4_CORE_SPARE") != NULL && atoi(getenv("BT4_CORE_SPARE")) != 0) {
        static OSThread spare[3] __attribute__((aligned(16)));
        static uint8_t spareStack[3][4 << 10] __attribute__((aligned(16)));
        int c;
        for (c = 0; c < 3; c++) {
            if (OSCreateThread(&spare[c], spare_thread, c, NULL, spareStack[c] + sizeof spareStack[c], sizeof spareStack[c], 31,
                               c == 0 ? OS_THREAD_ATTRIB_AFFINITY_CPU0 : c == 1 ? OS_THREAD_ATTRIB_AFFINITY_CPU1 : OS_THREAD_ATTRIB_AFFINITY_CPU2)) {
                OSResumeThread(&spare[c]);
            }
        }
    }
    /* (core 2 at a high priority: on core 0 with the GX2 thread it wrote nothing once the console's GPU stalled) */
    if (OSCreateThread(&watch, watchdog, 0, NULL, watchStack + sizeof watchStack, sizeof watchStack, 10,
                       OS_THREAD_ATTRIB_AFFINITY_CPU2)) {
        OSResumeThread(&watch);
    }
    crash_init();
    diag_init();
    WHBProcInit();
    OSSetThreadName(thread, "game");
    OSSetThreadName(OSGetCurrentThread(), "main");
    OSResumeThread(thread);
    int procRunning = 1; /* (ProcUI not yet shut down by WHBProcIsRunning: calling it after that is an OSPanic) */
    while (!sGameDone && (procRunning = WHBProcIsRunning()) != 0) {
        extern void gx2rt_unpark(void);
        if (OSIsThreadTerminated(thread)) {
            break;
        }
        if (ProcUIInForeground()) {
            gx2rt_unpark();
        }
        if (sSpareNew[0] && sSpareNew[1] && sSpareNew[2]) {
            printf("BT4 Wii U: spare rounds a second (M): core 0 %u.%02u, core 1 %u.%02u, core 2 %u.%02u\n",
                   (unsigned)(sSpare[0] / 1000000u), (unsigned)(sSpare[0] / 10000u % 100u), (unsigned)(sSpare[1] / 1000000u),
                   (unsigned)(sSpare[1] / 10000u % 100u), (unsigned)(sSpare[2] / 1000000u), (unsigned)(sSpare[2] / 10000u % 100u));
            sSpareNew[0] = sSpareNew[1] = sSpareNew[2] = 0;
        }
        OSSleepTicks(OSMillisecondsToTicks(50));
    }
    if (!OSIsThreadTerminated(thread)) {
        /* Exit asked for (the Menu, HOME > close): WHBProcIsRunning has shut ProcUI down. The game does not end by
           itself: wait until the thread that draws has stopped at its next picture (gx2_rt.c, so the GPU is idle
           and nothing draws into freed scan buffers), then end the program with the game thread still in it. */
        extern int gx2rt_proc_parked(void);
        int k;
        gWplHold = 1;
        printf("BT4 Wii U: exit asked for\n");
        fflush(stdout);
        for (k = 0; k < 100 && !gx2rt_proc_parked(); k++) {
            OSSleepTicks(OSMillisecondsToTicks(20));
        }
        sGameDone = 1;
        printf("BT4 Wii U: exit (the drawing thread %s)\n", gx2rt_proc_parked() ? "stopped" : "did not stop in 2 s");
        fflush(stdout);
        return 0;
    }
    OSJoinThread(thread, NULL);
    printf("BT4 Wii U: the game returned %d\n", sResult);
    fflush(stdout);
    /* (an application of the console does not just return: the system then waits in its root process, "WAITING IN
       ROOT", and the console needed restarting. Ask for the Wii U Menu and go on with ProcUI until it says exit.) */
    if (procRunning) {
        SYSLaunchMenu();
        while (WHBProcIsRunning()) {
            OSSleepTicks(OSMillisecondsToTicks(20));
        }
    }
    sGameDone = 1;
    printf("BT4 Wii U: back to the Wii U Menu\n");
    fflush(stdout);
    return sResult;
}

/* gs_core.c's render_stop (at exit): the render thread stopped for an exit or HOME (gx2_rt.c) never finishes its list,
   so the program's end must not wait for it */
int Port_RenderParked(void)
{
    extern int gx2rt_proc_parked(void);
    return gx2rt_proc_parked();
}
