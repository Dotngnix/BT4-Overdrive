/* WiiU-PORT-LAB: the part of SDL3 the BT4 decomp's platform layer needs without a window, sound or pads, on the
 * C library alone. Used by the headless big-endian build (ports/bt4/ppc_headless.py), where no SDL3 exists, and
 * as the base the Wii U layer replaces piece by piece.
 *
 * Built WITH the wpl-le pass, like the code that calls it: every value it stores through a caller's pointer is
 * little-endian, as that code expects. Functions not here (GPU, windows, GL, audio devices, gamepads, ...) stay
 * undefined; the build's stub for each stops the program with its name.
 *
 * SDL_rand*: the same generator as SDL 3 (checked against libSDL3 on x86-64), so seeded sequences match the PC build.
 */
#define _GNU_SOURCE
#include <SDL3/SDL.h>
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* --- init, errors, log ---------------------------------------------------------------------------------------- */
static char sError[256];
bool SDL_Init(SDL_InitFlags f) { (void)f; return true; }
bool SDL_InitSubSystem(SDL_InitFlags f) { (void)f; return true; }
bool SDL_SetError(SDL_PRINTF_FORMAT_STRING const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(sError, sizeof sError, fmt, ap);
    va_end(ap);
    return false;
}
const char *SDL_GetError(void) { return sError; }
void SDL_Log(SDL_PRINTF_FORMAT_STRING const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

/* SDL_InitState: 0 uninitialized, 1 initializing, 2 initialized, 3 uninitializing (SDL_mutex.h) */
bool SDL_ShouldInit(SDL_InitState *s)
{
    for (;;)
    {
        if (SDL_CompareAndSwapAtomicInt(&s->status, SDL_INIT_STATUS_UNINITIALIZED, SDL_INIT_STATUS_INITIALIZING))
        {
            s->thread = SDL_GetCurrentThreadID();
            return true;
        }
        if (SDL_GetAtomicInt(&s->status) == SDL_INIT_STATUS_INITIALIZED || s->thread == SDL_GetCurrentThreadID())
            return false;
        SDL_Delay(1);
    }
}
void SDL_SetInitialized(SDL_InitState *s, bool initialized)
{
    s->thread = 0;
    SDL_SetAtomicInt(&s->status, initialized ? SDL_INIT_STATUS_INITIALIZED : SDL_INIT_STATUS_UNINITIALIZED);
}

/* --- time ------------------------------------------------------------------------------------------------------ */
static Uint64 now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (Uint64)t.tv_sec * 1000000000u + (Uint64)t.tv_nsec;
}
static Uint64 sStart;
__attribute__((constructor)) static void start_clock(void) { sStart = now_ns(); }
Uint64 SDL_GetTicksNS(void) { return now_ns() - sStart; }
Uint64 SDL_GetTicks(void) { return SDL_GetTicksNS() / 1000000u; }
Uint64 SDL_GetPerformanceCounter(void) { return now_ns(); }
Uint64 SDL_GetPerformanceFrequency(void) { return 1000000000u; }
static void sleep_ns(Uint64 ns)
{
    struct timespec t = {(time_t)(ns / 1000000000u), (long)(ns % 1000000000u)};
    while (nanosleep(&t, &t) != 0 && errno == EINTR)
    {
    }
}
void SDL_Delay(Uint32 ms) { sleep_ns((Uint64)ms * 1000000u); }
void SDL_DelayNS(Uint64 ns) { sleep_ns(ns); }
void SDL_DelayPrecise(Uint64 ns)
{
    Uint64 end = now_ns() + ns;
    if (ns > 2000000u)
        sleep_ns(ns - 1000000u);
    while (now_ns() < end)
    {
    }
}

/* --- atomics, spinlocks ------------------------------------------------------------------------------------------ */
bool SDL_CompareAndSwapAtomicInt(SDL_AtomicInt *a, int oldval, int newval)
{
    return __atomic_compare_exchange_n(&a->value, &oldval, newval, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}
int SDL_SetAtomicInt(SDL_AtomicInt *a, int v) { return __atomic_exchange_n(&a->value, v, __ATOMIC_SEQ_CST); }
int SDL_GetAtomicInt(SDL_AtomicInt *a) { return __atomic_load_n(&a->value, __ATOMIC_SEQ_CST); }
int SDL_AddAtomicInt(SDL_AtomicInt *a, int v) { return __atomic_fetch_add(&a->value, v, __ATOMIC_SEQ_CST); }
bool SDL_TryLockSpinlock(SDL_SpinLock *l) { return __atomic_exchange_n(l, 1, __ATOMIC_ACQUIRE) == 0; }
void SDL_LockSpinlock(SDL_SpinLock *l)
{
    while (!SDL_TryLockSpinlock(l))
        sched_yield();
}
void SDL_UnlockSpinlock(SDL_SpinLock *l) { __atomic_store_n(l, 0, __ATOMIC_RELEASE); }

/* --- threads, mutexes, conditions, TLS ---------------------------------------------------------------------------- */
struct SDL_Thread
{
    pthread_t t;
    SDL_ThreadFunction fn;
    void *data;
    int status;
};
static void *thread_main(void *p)
{
    SDL_Thread *t = p;
    t->status = t->fn(t->data);
    return NULL;
}
SDL_Thread *SDL_CreateThreadRuntime(SDL_ThreadFunction fn, const char *name, void *data, SDL_FunctionPointer begin,
                                    SDL_FunctionPointer end)
{
    (void)name, (void)begin, (void)end;
    SDL_Thread *t = calloc(1, sizeof *t);
    if (!t)
        return NULL;
    t->fn = fn;
    t->data = data;
    if (pthread_create(&t->t, NULL, thread_main, t) != 0)
    {
        free(t);
        return NULL;
    }
    return t;
}
void SDL_WaitThread(SDL_Thread *t, int *status)
{
    if (!t)
        return;
    pthread_join(t->t, NULL);
    if (status)
        *status = t->status;
    free(t);
}
void SDL_DetachThread(SDL_Thread *t)
{
    if (t)
        pthread_detach(t->t); /* (the small record is left: the thread may still be using it) */
}
SDL_ThreadID SDL_GetCurrentThreadID(void) { return (SDL_ThreadID)(uintptr_t)pthread_self(); }
bool SDL_SetCurrentThreadPriority(SDL_ThreadPriority p) { (void)p; return true; }

struct SDL_Mutex { pthread_mutex_t m; };
SDL_Mutex *SDL_CreateMutex(void)
{
    SDL_Mutex *m = calloc(1, sizeof *m);
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE); /* SDL mutexes are recursive */
    pthread_mutex_init(&m->m, &a);
    pthread_mutexattr_destroy(&a);
    return m;
}
void SDL_LockMutex(SDL_Mutex *m) { if (m) pthread_mutex_lock(&m->m); }
void SDL_UnlockMutex(SDL_Mutex *m) { if (m) pthread_mutex_unlock(&m->m); }
void SDL_DestroyMutex(SDL_Mutex *m)
{
    if (m)
    {
        pthread_mutex_destroy(&m->m);
        free(m);
    }
}
struct SDL_Condition { pthread_cond_t c; };
SDL_Condition *SDL_CreateCondition(void)
{
    SDL_Condition *c = calloc(1, sizeof *c);
    pthread_cond_init(&c->c, NULL);
    return c;
}
void SDL_DestroyCondition(SDL_Condition *c)
{
    if (c)
    {
        pthread_cond_destroy(&c->c);
        free(c);
    }
}
void SDL_SignalCondition(SDL_Condition *c) { pthread_cond_signal(&c->c); }
void SDL_BroadcastCondition(SDL_Condition *c) { pthread_cond_broadcast(&c->c); }
void SDL_WaitCondition(SDL_Condition *c, SDL_Mutex *m) { pthread_cond_wait(&c->c, &m->m); }
bool SDL_WaitConditionTimeout(SDL_Condition *c, SDL_Mutex *m, Sint32 ms)
{
    if (ms < 0)
    {
        pthread_cond_wait(&c->c, &m->m);
        return true;
    }
    struct timespec at;
    clock_gettime(CLOCK_REALTIME, &at);
    at.tv_sec += ms / 1000;
    at.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (at.tv_nsec >= 1000000000L)
    {
        at.tv_sec++;
        at.tv_nsec -= 1000000000L;
    }
    return pthread_cond_timedwait(&c->c, &m->m, &at) == 0;
}

/* SDL_TLSID: an SDL_AtomicInt that holds the pthread key + 1 */
void *SDL_GetTLS(SDL_TLSID *id)
{
    int k = SDL_GetAtomicInt(id);
    return k ? pthread_getspecific((pthread_key_t)(k - 1)) : NULL;
}
bool SDL_SetTLS(SDL_TLSID *id, const void *value, SDL_TLSDestructorCallback destructor)
{
    if (SDL_GetAtomicInt(id) == 0)
    {
        pthread_key_t k;
        if (pthread_key_create(&k, destructor) != 0)
            return false;
        if (!SDL_CompareAndSwapAtomicInt(id, 0, (int)k + 1))
            pthread_key_delete(k);
    }
    return pthread_setspecific((pthread_key_t)(SDL_GetAtomicInt(id) - 1), value) == 0;
}
bool SDL_RunOnMainThread(SDL_MainThreadCallback cb, void *data, bool wait)
{
    (void)wait;
    cb(data);
    return true;
}

/* --- system ------------------------------------------------------------------------------------------------------- */
int SDL_GetNumLogicalCPUCores(void)
{
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : 1;
}
int SDL_GetSystemRAM(void) { return 2048; }
SDL_Locale **SDL_GetPreferredLocales(int *count)
{
    if (count)
        *count = 0;
    return NULL;
}
char *SDL_GetClipboardText(void) { return SDL_strdup(""); }
bool SDL_SetClipboardText(const char *t) { (void)t; return false; }
bool SDL_OpenURL(const char *u) { (void)u; return SDL_SetError("no browser"); }
SDL_SharedObject *SDL_LoadObject(const char *f) { (void)f; SDL_SetError("no shared objects"); return NULL; }
SDL_FunctionPointer SDL_LoadFunction(SDL_SharedObject *h, const char *n) { (void)h, (void)n; return NULL; }
void SDL_UnloadObject(SDL_SharedObject *h) { (void)h; }
SDL_Process *SDL_CreateProcess(const char *const *args, bool pipe) { (void)args, (void)pipe; SDL_SetError("no processes"); return NULL; }
SDL_Process *SDL_CreateProcessWithProperties(SDL_PropertiesID p) { (void)p; SDL_SetError("no processes"); return NULL; }

/* --- events and input: none without a window ------------------------------------------------------------------------ */
bool SDL_PollEvent(SDL_Event *e) { (void)e; return false; }
void SDL_PumpEvents(void) {}
bool SDL_AddEventWatch(SDL_EventFilter f, void *u) { (void)f, (void)u; return true; }
const bool *SDL_GetKeyboardState(int *n)
{
    static bool keys[SDL_SCANCODE_COUNT];
    if (n)
        *n = SDL_SCANCODE_COUNT;
    return keys;
}
SDL_JoystickID *SDL_GetJoysticks(int *count)
{
    if (count)
        *count = 0;
    return NULL;
}
#ifndef WPL_SDL_WIIU /* (the Wii U's: ports/bt4/wiiu/sdl_wiiu.c) */
SDL_JoystickID *SDL_GetGamepads(int *count)
{
    if (count)
        *count = 0;
    return NULL;
}
#endif
void SDL_UpdateJoysticks(void) {}
int SDL_AddGamepadMappingsFromFile(const char *file) { (void)file; return 0; } /* no gamepads here: no mappings added */

/* --- properties: a small list per group ------------------------------------------------------------------------------- */
typedef struct Prop
{
    struct Prop *next;
    char *name;
    SDL_PropertyType type;
    void *ptr;
    char *str;
    Sint64 num;
    bool flag;
} Prop;
enum { MAX_GROUPS = 256 };
static Prop *sGroups[MAX_GROUPS];
static bool sUsed[MAX_GROUPS];
SDL_PropertiesID SDL_CreateProperties(void)
{
    for (int i = 1; i < MAX_GROUPS; i++)
        if (!sUsed[i])
        {
            sUsed[i] = true;
            return (SDL_PropertiesID)i;
        }
    return 0;
}
void SDL_DestroyProperties(SDL_PropertiesID id)
{
    if (id == 0 || id >= MAX_GROUPS)
        return;
    for (Prop *p = sGroups[id], *n; p; p = n)
    {
        n = p->next;
        free(p->name);
        free(p->str);
        free(p);
    }
    sGroups[id] = NULL;
    sUsed[id] = false;
}
static Prop *prop(SDL_PropertiesID id, const char *name, bool create)
{
    if (id == 0 || id >= MAX_GROUPS || !name)
        return NULL;
    for (Prop *p = sGroups[id]; p; p = p->next)
        if (strcmp(p->name, name) == 0)
            return p;
    if (!create)
        return NULL;
    Prop *p = calloc(1, sizeof *p);
    p->name = strdup(name);
    p->next = sGroups[id];
    sGroups[id] = p;
    return p;
}
bool SDL_SetPointerProperty(SDL_PropertiesID id, const char *name, void *v)
{
    Prop *p = prop(id, name, true);
    if (!p)
        return false;
    p->type = SDL_PROPERTY_TYPE_POINTER;
    p->ptr = v;
    return true;
}
bool SDL_SetStringProperty(SDL_PropertiesID id, const char *name, const char *v)
{
    Prop *p = prop(id, name, true);
    if (!p)
        return false;
    free(p->str);
    p->type = SDL_PROPERTY_TYPE_STRING;
    p->str = v ? strdup(v) : NULL;
    return true;
}
bool SDL_SetNumberProperty(SDL_PropertiesID id, const char *name, Sint64 v)
{
    Prop *p = prop(id, name, true);
    if (!p)
        return false;
    p->type = SDL_PROPERTY_TYPE_NUMBER;
    p->num = v;
    return true;
}
bool SDL_SetBooleanProperty(SDL_PropertiesID id, const char *name, bool v)
{
    Prop *p = prop(id, name, true);
    if (!p)
        return false;
    p->type = SDL_PROPERTY_TYPE_BOOLEAN;
    p->flag = v;
    return true;
}
const char *SDL_GetStringProperty(SDL_PropertiesID id, const char *name, const char *def)
{
    Prop *p = prop(id, name, false);
    return p && p->type == SDL_PROPERTY_TYPE_STRING ? p->str : def;
}
Sint64 SDL_GetNumberProperty(SDL_PropertiesID id, const char *name, Sint64 def)
{
    Prop *p = prop(id, name, false);
    return p && p->type == SDL_PROPERTY_TYPE_NUMBER ? p->num : def;
}
bool SDL_GetBooleanProperty(SDL_PropertiesID id, const char *name, bool def)
{
    Prop *p = prop(id, name, false);
    return p && p->type == SDL_PROPERTY_TYPE_BOOLEAN ? p->flag : def;
}

/* --- files and paths ------------------------------------------------------------------------------------------------- */
static char *sBase;
const char *SDL_GetBasePath(void)
{
    if (!sBase)
    {
        char exe[1024];
        ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
        if (n <= 0)
            return SDL_SetError("no /proc/self/exe"), NULL;
        exe[n] = 0;
        char *slash = strrchr(exe, '/');
        if (slash)
            slash[1] = 0;
        sBase = strdup(exe);
    }
    return sBase;
}
bool SDL_GetPathInfo(const char *path, SDL_PathInfo *info)
{
    struct stat st;
    if (stat(path, &st) != 0)
    {
        if (info)
            memset(info, 0, sizeof *info);
        return SDL_SetError("%s: %s", path, strerror(errno));
    }
    if (info)
    {
        info->type = S_ISREG(st.st_mode) ? SDL_PATHTYPE_FILE : S_ISDIR(st.st_mode) ? SDL_PATHTYPE_DIRECTORY : SDL_PATHTYPE_OTHER;
        info->size = (Uint64)st.st_size;
        info->create_time = (SDL_Time)st.st_ctim.tv_sec * 1000000000 + st.st_ctim.tv_nsec;
        info->modify_time = (SDL_Time)st.st_mtim.tv_sec * 1000000000 + st.st_mtim.tv_nsec;
        info->access_time = (SDL_Time)st.st_atim.tv_sec * 1000000000 + st.st_atim.tv_nsec;
    }
    return true;
}
bool SDL_CreateDirectory(const char *path)
{
    char buf[1024];
    snprintf(buf, sizeof buf, "%s", path);
    for (char *p = buf + 1; *p; p++)
        if (*p == '/')
        {
            *p = 0;
            mkdir(buf, 0777);
            *p = '/';
        }
    return mkdir(buf, 0777) == 0 || errno == EEXIST ? true : SDL_SetError("%s: %s", path, strerror(errno));
}
bool SDL_RemovePath(const char *path)
{
    return remove(path) == 0 || errno == ENOENT ? true : SDL_SetError("%s: %s", path, strerror(errno));
}
bool SDL_RenamePath(const char *a, const char *b) { return rename(a, b) == 0 ? true : SDL_SetError("%s", strerror(errno)); }
bool SDL_EnumerateDirectory(const char *path, SDL_EnumerateDirectoryCallback cb, void *user)
{
    DIR *d = opendir(path);
    if (!d)
        return SDL_SetError("%s: %s", path, strerror(errno));
    char dir[1024];
    size_t n = strlen(path);
    snprintf(dir, sizeof dir, "%s%s", path, n && path[n - 1] == '/' ? "" : "/");
    SDL_EnumerationResult r = SDL_ENUM_CONTINUE;
#ifdef WPL_SDL_WIIU
    /* struct dirent is the C library's (devkitPPC's newlib), not the layout this code was compiled with: the name is
       copied out natively (platform/wpl_libc_le.c). The callback is a program function that native code calls back
       (protos.txt: native, host pointers), but this file is built as the program's code, so the pass hands the
       arguments of a call through a pointer over as game addresses (host - wpl_window): + wpl_window first. */
    extern int wpl_readdir_name(DIR *d, char *out, int size);
    extern uint32_t wpl_window;
    char name[256];
    while (r == SDL_ENUM_CONTINUE && wpl_readdir_name(d, name, sizeof name))
        if (strcmp(name, ".") != 0 && strcmp(name, "..") != 0)
            r = cb(user, (const char *)((uintptr_t)dir + wpl_window), (const char *)((uintptr_t)name + wpl_window));
#else
    for (struct dirent *e; r == SDL_ENUM_CONTINUE && (e = readdir(d)) != NULL;)
        if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0)
            r = cb(user, dir, e->d_name);
#endif
    closedir(d);
    return r != SDL_ENUM_FAILURE;
}

/* SDL_IOStream over a FILE or a memory block */
struct SDL_IOStream
{
    FILE *f;
    const Uint8 *mem;
    size_t size, pos;
    SDL_IOStatus status;
};
SDL_IOStream *SDL_IOFromFile(const char *file, const char *mode)
{
    FILE *f = fopen(file, mode);
    if (!f)
        return SDL_SetError("%s: %s", file, strerror(errno)), NULL;
    SDL_IOStream *s = calloc(1, sizeof *s);
    s->f = f;
    return s;
}
SDL_IOStream *SDL_IOFromConstMem(const void *mem, size_t size)
{
    SDL_IOStream *s = calloc(1, sizeof *s);
    s->mem = mem;
    s->size = size;
    return s;
}
Sint64 SDL_GetIOSize(SDL_IOStream *s)
{
    if (!s->f)
        return (Sint64)s->size;
    long at = ftell(s->f);
    fseek(s->f, 0, SEEK_END);
    long n = ftell(s->f);
    fseek(s->f, at, SEEK_SET);
    return n;
}
Sint64 SDL_SeekIO(SDL_IOStream *s, Sint64 off, SDL_IOWhence whence)
{
    if (s->f)
        return fseek(s->f, (long)off, whence == SDL_IO_SEEK_SET ? SEEK_SET : whence == SDL_IO_SEEK_CUR ? SEEK_CUR : SEEK_END) == 0
                   ? ftell(s->f) : -1;
    Sint64 base = whence == SDL_IO_SEEK_SET ? 0 : whence == SDL_IO_SEEK_CUR ? (Sint64)s->pos : (Sint64)s->size;
    if (base + off < 0 || base + off > (Sint64)s->size)
        return -1;
    s->pos = (size_t)(base + off);
    return (Sint64)s->pos;
}
size_t SDL_ReadIO(SDL_IOStream *s, void *p, size_t n)
{
    size_t got;
    if (s->f)
        got = fread(p, 1, n, s->f);
    else
    {
        got = n < s->size - s->pos ? n : s->size - s->pos;
        memcpy(p, s->mem + s->pos, got);
        s->pos += got;
    }
    s->status = got < n ? SDL_IO_STATUS_EOF : SDL_IO_STATUS_READY;
    return got;
}
size_t SDL_WriteIO(SDL_IOStream *s, const void *p, size_t n)
{
    if (!s->f)
    {
        s->status = SDL_IO_STATUS_READONLY;
        return 0;
    }
    size_t put = fwrite(p, 1, n, s->f);
    s->status = put < n ? SDL_IO_STATUS_ERROR : SDL_IO_STATUS_READY;
    return put;
}
size_t SDL_IOprintf(SDL_IOStream *s, SDL_PRINTF_FORMAT_STRING const char *fmt, ...)
{
    char *buf = NULL;
    va_list ap;
    va_start(ap, fmt);
    int n = SDL_vasprintf(&buf, fmt, ap);
    va_end(ap);
    size_t r = n > 0 ? SDL_WriteIO(s, buf, (size_t)n) : 0;
    free(buf);
    return r;
}
SDL_IOStatus SDL_GetIOStatus(SDL_IOStream *s) { return s->status; }
bool SDL_CloseIO(SDL_IOStream *s)
{
    bool ok = true;
    if (s && s->f)
        ok = fclose(s->f) == 0;
    free(s);
    return ok;
}
void *SDL_LoadFile(const char *file, size_t *size)
{
    FILE *f = fopen(file, "rb");
    if (!f)
        return SDL_SetError("%s: %s", file, strerror(errno)), NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *p = malloc((size_t)n + 1);
    size_t got = p ? fread(p, 1, (size_t)n, f) : 0;
    fclose(f);
    if (!p)
        return NULL;
    p[got] = 0; /* (SDL adds a terminator) */
    if (size)
        *size = got;
    return p;
}
bool SDL_SaveFile(const char *file, const void *data, size_t size)
{
    FILE *f = fopen(file, "wb");
    if (!f)
        return SDL_SetError("%s: %s", file, strerror(errno));
    bool ok = fwrite(data, 1, size, f) == size;
    return fclose(f) == 0 && ok;
}

/* --- C library forwards -------------------------------------------------------------------------------------------------- */
void *SDL_malloc(size_t n) { return malloc(n); }
void *SDL_calloc(size_t a, size_t b) { return calloc(a, b); }
void *SDL_realloc(void *p, size_t n) { return realloc(p, n); }
void SDL_free(void *p) { free(p); }
const char *SDL_getenv(const char *n) { return getenv(n); }
int SDL_setenv_unsafe(const char *n, const char *v, int o) { return setenv(n, v, o); }
int SDL_unsetenv_unsafe(const char *n) { return unsetenv(n); }
int SDL_atoi(const char *s) { return atoi(s); }
long long SDL_strtoll(const char *s, char **end, int base) { return strtoll(s, end, base); }
double SDL_fabs(double x) { return __builtin_fabs(x); }
double SDL_sin(double x) { extern double sin(double); return sin(x); }
int SDL_memcmp(const void *a, const void *b, size_t n) { return memcmp(a, b, n); }
size_t SDL_strlen(const char *s) { return strlen(s); }
int SDL_strcmp(const char *a, const char *b) { return strcmp(a, b); }
int SDL_strncmp(const char *a, const char *b, size_t n) { return strncmp(a, b, n); }
int SDL_strcasecmp(const char *a, const char *b) { return strcasecmp(a, b); }
char *SDL_strchr(const char *s, int c) { return strchr(s, c); }
char *SDL_strstr(const char *a, const char *b) { return strstr(a, b); }
char *SDL_strdup(const char *s) { return strdup(s); }
size_t SDL_strlcpy(char *d, const char *s, size_t n)
{
    size_t len = strlen(s);
    if (n)
    {
        size_t k = len < n - 1 ? len : n - 1;
        memcpy(d, s, k);
        d[k] = 0;
    }
    return len;
}
size_t SDL_strlcat(char *d, const char *s, size_t n)
{
    size_t dl = strnlen(d, n);
    return dl == n ? n + strlen(s) : dl + SDL_strlcpy(d + dl, s, n - dl);
}
int SDL_snprintf(char *b, size_t n, SDL_PRINTF_FORMAT_STRING const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(b, n, fmt, ap);
    va_end(ap);
    return r;
}
int SDL_vasprintf(char **out, SDL_PRINTF_FORMAT_STRING const char *fmt, va_list ap)
{
    va_list again;
    va_copy(again, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    char *b = n >= 0 ? malloc((size_t)n + 1) : NULL;
    if (b)
        vsnprintf(b, (size_t)n + 1, fmt, again);
    va_end(again);
    *out = b; /* (an LE store: this file is built with wpl-le, as its callers are) */
    return b ? n : -1;
}
int SDL_asprintf(char **out, SDL_PRINTF_FORMAT_STRING const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = SDL_vasprintf(out, fmt, ap);
    va_end(ap);
    return r;
}

/* SDL 3's generator (SDL_stdlib.c): a 64-bit LCG, the high 32 bits out; checked against libSDL3 */
static Uint64 sRand;
static bool sRandSeeded;
void SDL_srand(Uint64 seed)
{
    sRand = seed ? seed : SDL_GetPerformanceCounter();
    sRandSeeded = true;
}
Uint32 SDL_rand_bits_r(Uint64 *state)
{
    if (!state)
        return 0;
    *state = *state * 0xff1cd035ull + 0x05;
    return (Uint32)(*state >> 32);
}
Sint32 SDL_rand_r(Uint64 *state, Sint32 n)
{
    return (Sint32)(((Sint64)SDL_rand_bits_r(state) * n) >> 32);
}
Uint32 SDL_rand_bits(void)
{
    if (!sRandSeeded)
        SDL_srand(0);
    return SDL_rand_bits_r(&sRand);
}
Sint32 SDL_rand(Sint32 n)
{
    if (!sRandSeeded)
        SDL_srand(0);
    return SDL_rand_r(&sRand, n);
}
