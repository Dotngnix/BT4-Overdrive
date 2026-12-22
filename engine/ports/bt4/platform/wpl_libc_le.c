/* WiiU-PORT-LAB: C library calls for code built with the wpl-le pass (ports/bt4/llvm/wpl_le.cpp).
 *
 * Code built with wpl-le keeps every value in memory little-endian, as on the PS2. The C library is native
 * (big-endian on PowerPC). A call that only passes values and byte buffers needs nothing. A call that writes or
 * reads integers, pointers or structs through the caller's memory is renamed by the pass to wpl_le_<name> and
 * lands here. This file is compiled WITHOUT the pass: it calls the library natively and converts each field.
 *
 * Only the calls the headless build reaches are implemented. Any other renamed call stays undefined, and the build's
 * stub for it stops the program with its name (ports/bt4/ppc_headless.py).
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>

/* The renamed names are the IR's: musl's time64 symbols on 32-bit Linux, the plain ones with newlib (devkitPPC). */
#ifdef __NEWLIB__
#define T64(plain, musl) wpl_le_##plain
#else
#define T64(plain, musl) wpl_le_##musl
#endif

/* -wpl-window builds (wpl_le.cpp): a pointer stored in memory is a game address, host - wpl_window (null stays 0).
   Weak: without the window there is no such variable and pointers are stored as they are. */
extern uint32_t wpl_window __attribute__((weak));
static uint64_t ptr_out(const void *p)
{
    uint32_t v = (uint32_t)(uintptr_t)p;
    return v != 0 && &wpl_window != NULL ? v - wpl_window : v;
}

/* --- LE memory access from native code --------------------------------------------------------------------- */
static void put_le(void *p, uint64_t v, unsigned size)
{
    unsigned char *b = p;
    for (unsigned i = 0; i < size; i++)
        b[i] = (unsigned char)(v >> (8 * i));
}
static uint64_t get_le(const void *p, unsigned size)
{
    const unsigned char *b = p;
    uint64_t v = 0;
    for (unsigned i = 0; i < size; i++)
        v |= (uint64_t)b[i] << (8 * i);
    return v;
}
/* a field of a native struct `n` into the same field of the LE struct `*o` (same C type, so the same layout) */
#define OUT(o, n, f) put_le(&(o)->f, (uint64_t)(n).f, sizeof((n).f))
#define IN(n, o, f) ((n).f = (__typeof__((n).f))get_le(&(o)->f, sizeof((n).f)))

static void timespec_out(struct timespec *o, struct timespec n) { OUT(o, n, tv_sec); OUT(o, n, tv_nsec); }
static struct timespec timespec_in(const struct timespec *o)
{
    struct timespec n;
    IN(n, o, tv_sec);
    IN(n, o, tv_nsec);
    return n;
}

/* --- time --------------------------------------------------------------------------------------------------- */
int T64(clock_gettime, __clock_gettime64)(clockid_t clk, struct timespec *ts)
{
    struct timespec n;
    int r = clock_gettime(clk, &n);
    if (r == 0 && ts)
        timespec_out(ts, n);
    return r;
}

int T64(gettimeofday, __gettimeofday_time64)(struct timeval *tv, void *tz)
{
    struct timeval n;
    int r = gettimeofday(&n, tz);
    if (r == 0 && tv)
    {
        OUT(tv, n, tv_sec);
        OUT(tv, n, tv_usec);
    }
    return r;
}

time_t T64(time, __time64)(time_t *t)
{
    time_t n = time(NULL);
    if (t)
        put_le(t, (uint64_t)n, sizeof n);
    return n;
}

int T64(nanosleep, __nanosleep_time64)(const struct timespec *req, struct timespec *rem)
{
    struct timespec n = timespec_in(req), left;
    int r = nanosleep(&n, &left);
    if (rem)
        timespec_out(rem, left);
    return r;
}

int T64(pthread_cond_timedwait, __pthread_cond_timedwait_time64)(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *at)
{
    struct timespec n = timespec_in(at);
#ifdef __NEWLIB__
    /* The Wii U (wut): its timed wait arms an OSAlarm before waiting on the condition, and the alarm's signal (from
       an interrupt) is lost if it fires in between; with the game's wake-up lost in the same window, both threads
       waited for good (BT3_GS_THREAD=1 stopped at vblank 90 in Gs_SyncPath). Instead: the mutex is let go for a
       quarter of a millisecond and taken again, and the call returns 0 (a spurious wake-up, which POSIX allows:
       callers check their condition again) or ETIMEDOUT once the time is reached. No alarm, no lost wake-up. */
    {
        extern void OSSleepTicks(int64_t ticks); /* coreinit (wut's nanosleep faulted on the render thread: r13 = 0) */
        struct timespec now;
        clock_gettime(CLOCK_REALTIME, &now);
        if (now.tv_sec > n.tv_sec || (now.tv_sec == n.tv_sec && now.tv_nsec >= n.tv_nsec)) {
            return ETIMEDOUT;
        }
        pthread_mutex_unlock(m);
        OSSleepTicks(248600 / 16); /* a quarter of a millisecond (the timer runs at 248.6 MHz / 4 = 62.15 MHz) */
        pthread_mutex_lock(m);
        clock_gettime(CLOCK_REALTIME, &now);
        return now.tv_sec > n.tv_sec || (now.tv_sec == n.tv_sec && now.tv_nsec >= n.tv_nsec) ? ETIMEDOUT : 0;
    }
#else
    return pthread_cond_timedwait(c, m, &n);
#endif
}

#ifdef __NEWLIB__
/* The Wii U: every pthread_cond_wait (the link's --wrap=pthread_cond_wait, ppc_headless.py) lets the mutex go for a
   tenth of a millisecond, takes it again and returns: a spurious wake-up, which POSIX allows (callers wait in a loop
   on their condition). wut's wait (OSFastCond_Wait) lost wake-ups in Cemu's multi-core mode: the texture decode
   workers' waits (BT3_TEX_THREADS) and the render thread's (BT3_GS_THREAD) both ended with a thread waiting for good
   although the other had signalled under the mutex. */
extern void OSSleepTicks(int64_t ticks);
int __wrap_pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m)
{
    (void)c;
    pthread_mutex_unlock(m);
    OSSleepTicks(62150 / 10); /* 0.1 ms (the timer: 62.15 MHz) */
    pthread_mutex_lock(m);
    return 0;
}
#endif

static void tm_out(struct tm *o, const struct tm *n)
{
    OUT(o, *n, tm_sec); OUT(o, *n, tm_min); OUT(o, *n, tm_hour); OUT(o, *n, tm_mday); OUT(o, *n, tm_mon);
    OUT(o, *n, tm_year); OUT(o, *n, tm_wday); OUT(o, *n, tm_yday); OUT(o, *n, tm_isdst);
#ifndef __NEWLIB__ /* (newlib's struct tm has neither) */
    OUT(o, *n, tm_gmtoff);
    put_le(&o->tm_zone, ptr_out(n->tm_zone), sizeof o->tm_zone);
#endif
}
static struct tm tm_in(const struct tm *o)
{
    struct tm n;
    memset(&n, 0, sizeof n);
    IN(n, o, tm_sec); IN(n, o, tm_min); IN(n, o, tm_hour); IN(n, o, tm_mday); IN(n, o, tm_mon);
    IN(n, o, tm_year); IN(n, o, tm_wday); IN(n, o, tm_yday); IN(n, o, tm_isdst);
    return n;
}
static struct tm sTm; /* the LE copy that localtime()/gmtime() hand out */
struct tm *T64(localtime, __localtime64)(const time_t *t)
{
    time_t n = (time_t)get_le(t, sizeof n);
    struct tm *r = localtime(&n);
    if (!r)
        return NULL;
    tm_out(&sTm, r);
    return &sTm;
}
struct tm *T64(gmtime, __gmtime64)(const time_t *t)
{
    time_t n = (time_t)get_le(t, sizeof n);
    struct tm *r = gmtime(&n);
    if (!r)
        return NULL;
    tm_out(&sTm, r);
    return &sTm;
}
struct tm *T64(localtime_r, __localtime64_r)(const time_t *t, struct tm *out)
{
    time_t n = (time_t)get_le(t, sizeof n);
    struct tm r;
    if (!localtime_r(&n, &r))
        return NULL;
    tm_out(out, &r);
    return out;
}
struct tm *T64(gmtime_r, __gmtime64_r)(const time_t *t, struct tm *out)
{
    time_t n = (time_t)get_le(t, sizeof n);
    struct tm r;
    if (!gmtime_r(&n, &r))
        return NULL;
    tm_out(out, &r);
    return out;
}
time_t T64(mktime, __mktime64)(struct tm *t)
{
    struct tm n = tm_in(t);
    time_t r = mktime(&n);
    tm_out(t, &n);
    return r;
}

/* --- files -------------------------------------------------------------------------------------------------- */
static void stat_out(struct stat *o, const struct stat *n)
{
    OUT(o, *n, st_dev); OUT(o, *n, st_ino); OUT(o, *n, st_mode); OUT(o, *n, st_nlink); OUT(o, *n, st_uid);
    OUT(o, *n, st_gid); OUT(o, *n, st_rdev); OUT(o, *n, st_size); OUT(o, *n, st_blksize); OUT(o, *n, st_blocks);
    timespec_out(&o->st_atim, n->st_atim);
    timespec_out(&o->st_mtim, n->st_mtim);
    timespec_out(&o->st_ctim, n->st_ctim);
}
int T64(stat, __stat_time64)(const char *path, struct stat *st)
{
    struct stat n;
    int r = stat(path, &n);
    if (r == 0)
        stat_out(st, &n);
    return r;
}
int T64(lstat, __lstat_time64)(const char *path, struct stat *st)
{
    struct stat n;
    int r = lstat(path, &n);
    if (r == 0)
        stat_out(st, &n);
    return r;
}
int T64(fstat, __fstat_time64)(int fd, struct stat *st)
{
    struct stat n;
    int r = fstat(fd, &n);
    if (r == 0)
        stat_out(st, &n);
    return r;
}

/* --- numbers ------------------------------------------------------------------------------------------------ */
#define END_OUT(endp, e) do { if (endp) put_le((endp), ptr_out(e), sizeof(char *)); } while (0)
long wpl_le_strtol(const char *s, char **endp, int base) { char *e; long r = strtol(s, &e, base); END_OUT(endp, e); return r; }
unsigned long wpl_le_strtoul(const char *s, char **endp, int base) { char *e; unsigned long r = strtoul(s, &e, base); END_OUT(endp, e); return r; }
long long wpl_le_strtoll(const char *s, char **endp, int base) { char *e; long long r = strtoll(s, &e, base); END_OUT(endp, e); return r; }
unsigned long long wpl_le_strtoull(const char *s, char **endp, int base) { char *e; unsigned long long r = strtoull(s, &e, base); END_OUT(endp, e); return r; }
double wpl_le_strtod(const char *s, char **endp) { char *e; double r = strtod(s, &e); END_OUT(endp, e); return r; }
float wpl_le_strtof(const char *s, char **endp) { char *e; float r = strtof(s, &e); END_OUT(endp, e); return r; }
double wpl_le_frexp(double x, int *e) { int n; double r = frexp(x, &n); put_le(e, (uint32_t)n, sizeof n); return r; }

/* scanf: the library stores each converted value natively; afterwards every assigned target is turned to LE.
   The arguments are walked again with the format's own length modifiers. %s/%c/%[ are bytes: left alone. */
static void scanf_fix(const char *fmt, int assigned, va_list ap)
{
    for (const char *p = fmt; *p; p++)
    {
        if (*p != '%')
            continue;
        if (*++p == '%')
            continue;
        int skip = *p == '*';
        p += skip;
        while (isdigit((unsigned char)*p))
            p++;
        char mod = 0; /* h H(hh) l q(ll) L j z t */
        if (*p == 'h')
            mod = p[1] == 'h' ? (p++, 'H') : 'h';
        else if (*p == 'l')
            mod = p[1] == 'l' ? (p++, 'q') : 'l';
        else if (strchr("Ljzt", *p))
            mod = *p;
        if (mod)
            p++;
        char conv = *p;
        if (conv == '[')
        { /* the set: ']' first (or after '^') belongs to it */
            p++;
            if (*p == '^')
                p++;
            if (*p == ']')
                p++;
            while (*p && *p != ']')
                p++;
        }
        if (skip)
            continue;
        if (conv != 'n' && assigned-- <= 0)
            break; /* the conversions after the last one assigned left their targets untouched */
        void *arg = va_arg(ap, void *);
        unsigned size;
        if (conv == 's' || conv == 'c' || conv == '[')
            continue; /* bytes */
        if (strchr("feEgGaAF", conv))
            size = mod == 'l' ? sizeof(double) : mod == 'L' ? sizeof(long double) : sizeof(float);
        else if (conv == 'p')
        { /* a pointer: as the window wants it in memory */
            put_le(arg, ptr_out(*(void **)arg), sizeof(void *));
            continue;
        }
        else
            size = mod == 'H' ? 1 : mod == 'h' ? 2 : mod == 'l' ? sizeof(long) : mod == 'q' || mod == 'j' ? 8
                 : mod == 'z' || mod == 't' ? sizeof(size_t) : sizeof(int);
        uint64_t v = size == 1 ? *(uint8_t *)arg : size == 2 ? *(uint16_t *)arg : size == 8 ? *(uint64_t *)arg : *(uint32_t *)arg;
        put_le(arg, v, size);
    }
}
int wpl_le_sscanf(const char *s, const char *fmt, ...)
{
    va_list ap, again;
    va_start(ap, fmt);
    va_copy(again, ap);
    int r = vsscanf(s, fmt, ap);
    scanf_fix(fmt, r, again);
    va_end(again);
    va_end(ap);
    return r;
}
int wpl_le_fscanf(FILE *f, const char *fmt, ...)
{
    va_list ap, again;
    va_start(ap, fmt);
    va_copy(again, ap);
    int r = vfscanf(f, fmt, ap);
    scanf_fix(fmt, r, again);
    va_end(again);
    va_end(ap);
    return r;
}

/* --- threads ------------------------------------------------------------------------------------------------ */
/* a platform's own way to start a thread (the Wii U: wiiu_main.c, a thread fixed to one core) */
int wpl_pthread_create_pinned(pthread_t *t, const pthread_attr_t *attr, void *(*fn)(void *), void *arg) __attribute__((weak));
int wpl_le_pthread_create(pthread_t *t, const pthread_attr_t *attr, void *(*fn)(void *), void *arg)
{
    pthread_t n;
    int r = wpl_pthread_create_pinned != NULL ? wpl_pthread_create_pinned(&n, attr, fn, arg) : pthread_create(&n, attr, fn, arg);
    if (r == 0)
        put_le(t, ptr_out((const void *)n), sizeof n);
    return r;
}
int wpl_le_pthread_attr_getschedparam(const pthread_attr_t *a, struct sched_param *p)
{
    struct sched_param n;
    int r = pthread_attr_getschedparam(a, &n);
    if (r == 0)
        OUT(p, n, sched_priority);
    return r;
}
int wpl_le_pthread_attr_setschedparam(pthread_attr_t *a, const struct sched_param *p)
{
    struct sched_param n;
    memset(&n, 0, sizeof n);
    IN(n, p, sched_priority);
    return pthread_attr_setschedparam(a, &n);
}
int wpl_le_pthread_join(pthread_t t, void **ret)
{
    void *n = NULL;
    int r = pthread_join(t, &n);
    if (r == 0 && ret)
        put_le(ret, ptr_out(n), sizeof n);
    return r;
}

/* The next entry's name of a folder, copied into out (a byte buffer: the same in LE code): 0 at the end. For
   platform/sdl_headless.c, which is built with another C library's struct dirent. */
int wpl_readdir_name(DIR *d, char *out, int size)
{
    struct dirent *e = readdir(d);
    if (e == NULL || size <= 0) {
        return 0;
    }
    snprintf(out, (size_t)size, "%s", e->d_name);
    return 1;
}
