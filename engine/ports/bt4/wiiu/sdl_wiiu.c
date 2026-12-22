/* WiiU-PORT-LAB: the sound device and gamepads of BT4's SDL3 subset, on the Wii U. GPL-3.0.
 *
 * Built WITH the wpl-le pass, like platform/sdl_headless.c (which it completes on the Wii U) and the code that calls
 * it: what it stores through a caller's pointer, and the samples it hands to io_rt.c, are little-endian.
 *
 * Sound: the SDL3 model the port's sound code uses (gs/snd_adx.c, snd_se.c, snd_spatial.c, a11y.c): one device, and
 * audio streams bound to it, each with its own input format and a "get" callback that the device calls when it
 * needs more. The device here is io_rt.c's AX output (48 kHz, stereo, 16-bit); its sound thread calls mix() for each
 * piece. mix() asks every bound stream for what it needs (in bytes of the stream's input format, as SDL3 does),
 * converts it to 48 kHz stereo by linear interpolation, applies the stream's gain and adds it up; all in integers
 * (Q16), since float arithmetic in this soft-float code is a call per operation.
 * Supported input formats: 16-bit signed, 1 or 2 channels, any rate: what the port's code asks for. Others are
 * refused with an error (SDL_CreateAudioStream returns NULL), as SDL does for a format it cannot convert.
 * Locking as in SDL3: each stream has a recursive lock (SDL_LockAudioStream), held while its callback runs; the
 * device's lock is held for a whole mixing pass, and binding, unbinding and destroying take it, so a stream is
 * never freed while it is being mixed.
 *
 * Gamepads: io_rt.c's slots (the GamePad, then up to four Pro or Classic Controllers) as SDL gamepads with ids
 * slot + 1. Buttons and axes in SDL's terms, read by polling (the port's code polls; no gamepad events are sent).
 */
#define _GNU_SOURCE
#include <SDL3/SDL.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "io_rt.h"

/* ---- sound --------------------------------------------------------------------------------------------------- */
#define DEVICE_ID 2
#define MAX_BOUND 64

struct SDL_AudioStream {
    SDL_AudioSpec src;
    int bpf;                 /* bytes per input frame */
    uint32_t step;           /* input frames per output frame, Q16 */
    uint32_t frac;           /* position between input frames 0 and 1 of the queue, Q16 */
    int32_t gain;            /* Q16 */
    SDL_AudioStreamCallback get;
    void *getUser;
    uint8_t *buf;            /* queued input: bytes [rd, len) */
    size_t rd, len, cap;
    int bound;
    pthread_mutex_t lock;    /* recursive */
};

static pthread_mutex_t sDevLock = PTHREAD_MUTEX_INITIALIZER;
static SDL_AudioStream *sBound[MAX_BOUND];
static int sBoundCount;
static int sDevOpen;
static SDL_AudioPostmixCallback sPostmix;
static void *sPostmixUser;

static void stream_compact(SDL_AudioStream *s)
{
    if (s->rd == 0) {
        return;
    }
    memmove(s->buf, s->buf + s->rd, s->len - s->rd);
    s->len -= s->rd;
    s->rd = 0;
}

/* adds up to n frames of s, at 48 kHz stereo, into acc */
static void stream_mix(SDL_AudioStream *s, int32_t *acc, int n)
{
    size_t have = (s->len - s->rd) / (size_t)s->bpf, need = (size_t)((s->frac + (uint32_t)(n - 1) * s->step) >> 16) + 2;
    const int16_t *in;
    int o, ch = s->src.channels;
    if (have < need && s->get != NULL) {
        int bytes = (int)(need - have) * s->bpf;
        iort_call_get((void *)s->get, s->getUser, s, bytes, bytes); /* (puts into the queue, with the lock held: it is
                                                                        recursive; called as io_rt.h says) */
        have = (s->len - s->rd) / (size_t)s->bpf;
    }
    in = (const int16_t *)(s->buf + s->rd);
    for (o = 0; o < n; o++) {
        uint32_t i = s->frac >> 16, f = s->frac & 0xFFFF;
        int32_t l, r;
        if (f == 0 ? i >= have : i + 1 >= have) {
            break; /* (the stream has no more yet: the rest of this piece is silence from it) */
        }
        if (ch == 1) {
            l = in[i];
            if (f != 0) {
                l += ((in[i + 1] - l) * (int32_t)(f >> 1)) >> 15; /* (Q15: a 16-bit difference times it fits) */
            }
            r = l;
        } else {
            l = in[i * 2];
            r = in[i * 2 + 1];
            if (f != 0) {
                l += ((in[i * 2 + 2] - l) * (int32_t)(f >> 1)) >> 15;
                r += ((in[i * 2 + 3] - r) * (int32_t)(f >> 1)) >> 15;
            }
        }
        acc[o * 2] += (int32_t)(((int64_t)l * s->gain) >> 16);
        acc[o * 2 + 1] += (int32_t)(((int64_t)r * s->gain) >> 16);
        s->frac += s->step;
    }
    s->rd += (size_t)(s->frac >> 16) * (size_t)s->bpf;
    s->frac &= 0xFFFF;
    if (s->rd > s->len) { /* (a partial frame was never there to consume) */
        s->rd = s->len;
    }
    if (s->rd > 65536 && s->rd * 2 > s->len) {
        stream_compact(s);
    }
}

/* BT4_AUDIO_DUMP=<file>[,<seconds>] (env.txt): what goes to AX, raw (48 kHz stereo 16-bit little-endian), for the
   first <seconds> (30) of sound; the file is closed then (Cemu writes an SD file to the host only when it is closed) */
static void dump(const uint8_t *pcm, int frames)
{
    static FILE *fp;
    static int state; /* 0 not looked at, 1 writing, 2 done */
    static uint32_t left;
    if (state == 0) {
        const char *e = getenv("BT4_AUDIO_DUMP");
        char path[256];
        const char *comma;
        state = 2;
        if (e != NULL && *e != 0) {
            comma = strchr(e, ',');
            snprintf(path, sizeof path, "%.*s", comma != NULL ? (int)(comma - e) : (int)strlen(e), e);
            left = (uint32_t)(comma != NULL ? atoi(comma + 1) : 30) * IORT_RATE;
            if ((fp = fopen(path, "wb")) != NULL) {
                state = 1;
            }
        }
    }
    if (state != 1) {
        return;
    }
    if ((uint32_t)frames > left) {
        frames = (int)left;
    }
    fwrite(pcm, 4, (size_t)frames, fp);
    left -= (uint32_t)frames;
    if (left == 0) {
        fclose(fp);
        fp = NULL;
        state = 2;
        printf("BT4 Wii U: sound dump closed (%u underruns)\n", (unsigned)iort_audio_underruns());
    }
}

/* io_rt.c's sound thread: frames of 48 kHz stereo 16-bit, little-endian, into dst */
static int mix(uint8_t *dst, int frames)
{
    static int32_t *acc;
    static float *post;
    int16_t *out = (int16_t *)dst;
    int k;
    if (acc == NULL && ((acc = malloc(sizeof(int32_t) * IORT_CHUNK * 2)) == NULL ||
                        (post = malloc(sizeof(float) * IORT_CHUNK * 2)) == NULL)) {
        return 0;
    }
    if (frames > IORT_CHUNK) {
        frames = IORT_CHUNK;
    }
    memset(acc, 0, sizeof(int32_t) * (size_t)frames * 2);
    pthread_mutex_lock(&sDevLock);
    for (k = 0; k < sBoundCount; k++) {
        SDL_AudioStream *s = sBound[k];
        pthread_mutex_lock(&s->lock);
        stream_mix(s, acc, frames);
        pthread_mutex_unlock(&s->lock);
    }
    if (sPostmix != NULL) { /* SDL3's post-mix callback: the device's samples as floats, which it may change */
        SDL_AudioSpec spec = {SDL_AUDIO_F32, 2, IORT_RATE};
        for (k = 0; k < frames * 2; k++) {
            int32_t v = acc[k] > 32767 ? 32767 : acc[k] < -32768 ? -32768 : acc[k];
            post[k] = (float)v * (1.0f / 32768.0f);
        }
        iort_call_postmix((void *)sPostmix, sPostmixUser, &spec, post, frames * 2 * (int)sizeof(float));
        for (k = 0; k < frames * 2; k++) {
            float v = post[k] * 32768.0f;
            acc[k] = v >= 32767.0f ? 32767 : v <= -32768.0f ? -32768 : (int32_t)v;
        }
    }
    pthread_mutex_unlock(&sDevLock);
    for (k = 0; k < frames * 2; k++) {
        out[k] = (int16_t)(acc[k] > 32767 ? 32767 : acc[k] < -32768 ? -32768 : acc[k]);
    }
    dump(dst, frames);
    return frames;
}

SDL_AudioDeviceID SDL_OpenAudioDevice(SDL_AudioDeviceID devid, const SDL_AudioSpec *spec)
{
    (void)spec; /* (the device's format is AX's: 48 kHz stereo; the streams convert to it) */
    if (devid != SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK && devid != DEVICE_ID) {
        SDL_SetError("no such audio device");
        return 0;
    }
    if (!sDevOpen) {
        if (!iort_audio_start(mix)) {
            SDL_SetError("AX could not be started");
            return 0;
        }
        sDevOpen = 1;
    }
    return DEVICE_ID;
}

bool SDL_ResumeAudioDevice(SDL_AudioDeviceID devid) { return devid == DEVICE_ID && sDevOpen ? true : SDL_SetError("no such audio device"); }
const char *SDL_GetCurrentAudioDriver(void) { return sDevOpen ? "wiiu-ax" : NULL; }

bool SDL_SetAudioPostmixCallback(SDL_AudioDeviceID devid, SDL_AudioPostmixCallback callback, void *userdata)
{
    if (devid != DEVICE_ID || !sDevOpen) {
        return SDL_SetError("no such audio device");
    }
    pthread_mutex_lock(&sDevLock);
    sPostmix = callback;
    sPostmixUser = userdata;
    pthread_mutex_unlock(&sDevLock);
    return true;
}

SDL_AudioStream *SDL_CreateAudioStream(const SDL_AudioSpec *src, const SDL_AudioSpec *dst)
{
    SDL_AudioStream *s;
    pthread_mutexattr_t a;
    (void)dst; /* (the device's format when bound: the only output here) */
    if (src == NULL || src->format != SDL_AUDIO_S16 || src->channels < 1 || src->channels > 2 || src->freq < 1000 ||
        src->freq > 384000) {
        SDL_SetError("audio stream: only 16-bit, 1 or 2 channels are converted here");
        return NULL;
    }
    if ((s = calloc(1, sizeof *s)) == NULL) {
        SDL_SetError("out of memory");
        return NULL;
    }
    s->src = *src;
    s->bpf = 2 * src->channels;
    s->step = (uint32_t)(((uint64_t)src->freq << 16) / IORT_RATE);
    s->gain = 0x10000;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&s->lock, &a);
    pthread_mutexattr_destroy(&a);
    return s;
}

bool SDL_SetAudioStreamGetCallback(SDL_AudioStream *s, SDL_AudioStreamCallback callback, void *userdata)
{
    if (s == NULL) {
        return SDL_InvalidParamError("stream");
    }
    pthread_mutex_lock(&s->lock);
    s->get = callback;
    s->getUser = userdata;
    pthread_mutex_unlock(&s->lock);
    return true;
}

bool SDL_PutAudioStreamData(SDL_AudioStream *s, const void *data, int len)
{
    if (s == NULL || (data == NULL && len > 0) || len < 0) {
        return SDL_InvalidParamError("stream");
    }
    pthread_mutex_lock(&s->lock);
    if (s->len + (size_t)len > s->cap) {
        stream_compact(s);
        if (s->len + (size_t)len > s->cap) {
            size_t cap = s->cap ? s->cap : 16384;
            uint8_t *b;
            while (cap < s->len + (size_t)len) {
                cap *= 2;
            }
            if ((b = realloc(s->buf, cap)) == NULL) {
                pthread_mutex_unlock(&s->lock);
                return SDL_SetError("out of memory");
            }
            s->buf = b;
            s->cap = cap;
        }
    }
    memcpy(s->buf + s->len, data, (size_t)len);
    s->len += (size_t)len;
    pthread_mutex_unlock(&s->lock);
    return true;
}

bool SDL_ClearAudioStream(SDL_AudioStream *s)
{
    if (s == NULL) {
        return SDL_InvalidParamError("stream");
    }
    pthread_mutex_lock(&s->lock);
    s->rd = s->len = 0;
    s->frac = 0;
    pthread_mutex_unlock(&s->lock);
    return true;
}

bool SDL_SetAudioStreamGain(SDL_AudioStream *s, float gain)
{
    if (s == NULL || !(gain >= 0.0f)) {
        return SDL_InvalidParamError(s == NULL ? "stream" : "gain");
    }
    pthread_mutex_lock(&s->lock);
    s->gain = gain >= 32767.0f ? 0x7FFFFFFF : (int32_t)(gain * 65536.0f);
    pthread_mutex_unlock(&s->lock);
    return true;
}

bool SDL_LockAudioStream(SDL_AudioStream *s)
{
    if (s == NULL) {
        return SDL_InvalidParamError("stream");
    }
    pthread_mutex_lock(&s->lock);
    return true;
}

bool SDL_UnlockAudioStream(SDL_AudioStream *s)
{
    if (s == NULL) {
        return SDL_InvalidParamError("stream");
    }
    pthread_mutex_unlock(&s->lock);
    return true;
}

bool SDL_BindAudioStream(SDL_AudioDeviceID devid, SDL_AudioStream *s)
{
    if (s == NULL) {
        return SDL_InvalidParamError("stream");
    }
    if (devid != DEVICE_ID || !sDevOpen) {
        return SDL_SetError("no such audio device");
    }
    pthread_mutex_lock(&sDevLock);
    if (s->bound) {
        pthread_mutex_unlock(&sDevLock);
        return SDL_SetError("audio stream already bound");
    }
    if (sBoundCount == MAX_BOUND) {
        pthread_mutex_unlock(&sDevLock);
        return SDL_SetError("too many audio streams bound");
    }
    sBound[sBoundCount++] = s;
    s->bound = 1;
    pthread_mutex_unlock(&sDevLock);
    return true;
}

void SDL_UnbindAudioStream(SDL_AudioStream *s)
{
    int k;
    if (s == NULL) {
        return;
    }
    pthread_mutex_lock(&sDevLock);
    for (k = 0; k < sBoundCount && sBound[k] != s; k++) {
    }
    if (k < sBoundCount) {
        sBound[k] = sBound[--sBoundCount];
    }
    s->bound = 0;
    pthread_mutex_unlock(&sDevLock);
}

void SDL_DestroyAudioStream(SDL_AudioStream *s)
{
    if (s == NULL) {
        return;
    }
    SDL_UnbindAudioStream(s); /* (after this the sound thread does not touch it) */
    pthread_mutex_destroy(&s->lock);
    free(s->buf);
    free(s);
}

/* ---- gamepads ------------------------------------------------------------------------------------------------ */
struct SDL_Gamepad {
    int slot;
    int open;
    SDL_PropertiesID props;
};
static SDL_Gamepad *sPads; /* IORT_PADS of them, on the heap: handed to the caller (see mix) */

static int pads_ready(void)
{
    return sPads != NULL || (sPads = calloc(IORT_PADS, sizeof *sPads)) != NULL;
}

SDL_JoystickID *SDL_GetGamepads(int *count)
{
    static int seen[IORT_PADS];
    SDL_JoystickID *ids = SDL_malloc(sizeof(SDL_JoystickID) * (IORT_PADS + 1));
    int n = 0, k;
    if (ids != NULL) {
        for (k = 1; k <= IORT_PADS; k++) {
            /* the order the game numbers players in: the Pro / Classic Controllers (slots 1..4), then the GamePad
               (slot 0, given as k = IORT_PADS): a Pro Controller is player 1 when there is one, the GamePad when
               it is alone. (Cemu reports a GamePad even when only a Pro Controller is set up.) */
            int slot = k % IORT_PADS, kind = iort_pad_kind(slot);
            if (kind != seen[slot]) { /* (log.txt: which controllers the game sees) */
                static const char *const name[] = {"none", "GamePad", "Pro Controller", "Classic Controller"};
                printf("BT4 Wii U: %s %d: %s\n", slot == 0 ? "GamePad" : "controller", slot == 0 ? 1 : slot, name[kind]);
                seen[slot] = kind;
            }
            if (kind != IORT_KIND_NONE) {
                ids[n++] = (SDL_JoystickID)(slot + 1);
            }
        }
        ids[n] = 0;
    }
    if (count != NULL) {
        *count = n;
    }
    return ids;
}

SDL_Gamepad *SDL_OpenGamepad(SDL_JoystickID id)
{
    int slot = (int)id - 1, kind = iort_pad_kind(slot);
    SDL_Gamepad *g;
    if (kind == IORT_KIND_NONE || !pads_ready()) {
        SDL_SetError("no gamepad %u", (unsigned)id);
        return NULL;
    }
    g = &sPads[slot];
    g->slot = slot;
    g->open = 1;
    if (g->props == 0) {
        g->props = SDL_CreateProperties();
    }
    SDL_SetBooleanProperty(g->props, SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, kind != IORT_KIND_CLASSIC);
    return g;
}

SDL_Gamepad *SDL_GetGamepadFromID(SDL_JoystickID id)
{
    int slot = (int)id - 1;
    return sPads != NULL && slot >= 0 && slot < IORT_PADS && sPads[slot].open ? &sPads[slot] : NULL;
}

void SDL_CloseGamepad(SDL_Gamepad *g)
{
    if (g != NULL && g->open) {
        iort_pad_rumble(g->slot, 0, 0);
        g->open = 0;
    }
}

bool SDL_GetGamepadButton(SDL_Gamepad *g, SDL_GamepadButton b)
{
    if (g == NULL || !g->open || (int)b < 0 || (int)b > SDL_GAMEPAD_BUTTON_DPAD_RIGHT) {
        return false;
    }
    {
        bool on = (iort_pad_buttons(g->slot) >> (int)b) & 1u;
        static int log = -1;
        static uint32_t last;
        if (log < 0) {
            log = getenv("BT4_PAD_LOG") != NULL;
        }
        if (log && on != ((last >> (int)b) & 1u)) { /* BT4_PAD_LOG=1: each change the game sees (log.txt) */
            last ^= 1u << (int)b;
            printf("sdl_wiiu: controller %d button %d %s\n", g->slot, (int)b, on ? "down" : "up");
        }
        return on;
    }
}

Sint16 SDL_GetGamepadAxis(SDL_Gamepad *g, SDL_GamepadAxis a)
{
    if (g == NULL || !g->open || (int)a < 0 || (int)a >= SDL_GAMEPAD_AXIS_COUNT) {
        return 0;
    }
    return (Sint16)iort_pad_axis(g->slot, (int)a);
}

const char *SDL_GetGamepadName(SDL_Gamepad *g)
{
    switch (g != NULL ? iort_pad_kind(g->slot) : IORT_KIND_NONE) {
    case IORT_KIND_GAMEPAD: return "Wii U GamePad";
    case IORT_KIND_PRO: return "Wii U Pro Controller";
    case IORT_KIND_CLASSIC: return "Classic Controller";
    default: return NULL;
    }
}

SDL_GamepadType SDL_GetGamepadType(SDL_Gamepad *g) { return g != NULL ? SDL_GAMEPAD_TYPE_STANDARD : SDL_GAMEPAD_TYPE_UNKNOWN; }
SDL_GamepadType SDL_GetRealGamepadType(SDL_Gamepad *g) { return SDL_GetGamepadType(g); }
SDL_PropertiesID SDL_GetGamepadProperties(SDL_Gamepad *g) { return g != NULL ? g->props : 0; }

bool SDL_RumbleGamepad(SDL_Gamepad *g, Uint16 low, Uint16 high, Uint32 ms)
{
    if (g == NULL || !g->open) {
        return SDL_InvalidParamError("gamepad");
    }
    /* one motor, on or off: the two strengths only say whether */
    if (!iort_pad_rumble(g->slot, (low | high) != 0, (low | high) != 0 ? ms : 0)) {
        return SDL_Unsupported();
    }
    return true;
}
