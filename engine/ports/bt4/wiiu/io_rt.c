/* WiiU-PORT-LAB: sound output (AX) and controllers (VPAD, KPAD) for BT4 on the Wii U. GPL-3.0. See io_rt.h.
 * Built WITHOUT the wpl-le pass, hard-float, by devkitPPC's GCC like WUT (as gx2_rt.c).
 *
 * Sound: two AX voices (left, right) play one ring of IORT_RING 16-bit samples each, looped, at the renderer's
 * 48 kHz (no sample-rate conversion in AX). A thread on core 0 (the game runs on core 1, the render thread on core 2)
 * keeps LEAD frames written
 * ahead of where the voices are, asking the mixer (sdl_wiiu.c) for them, and converts its little-endian interleaved
 * samples into the two big-endian rings. If the voices ever pass what was written (the thread was late), writing
 * starts again a little ahead of them (counted: iort_audio_underruns).
 * The approach follows SDL2's Wii U audio driver (zlib licence; studied in docs/PORT_RESEARCH.md), simplified to one
 * looping ring per voice instead of swapped buffers.
 *
 * Controllers: read when asked, at most every 4 ms per slot, and mapped to SDL3's gamepad buttons and axes.
 */
#include "io_rt.h"

#include <coreinit/cache.h>
#include <coreinit/core.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <padscore/kpad.h>
#include <padscore/wpad.h>
#include <sndcore2/core.h>
#include <sndcore2/device.h>
#include <sndcore2/voice.h>
#include <stdio.h>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
#include <vpad/input.h>

/* ---- sound --------------------------------------------------------------------------------------------------- */
#define IORT_RING 8192u /* frames per voice: 170 ms */
#define LEAD 2400u      /* frames kept written ahead of the voices: 50 ms */

static AXVoice *sVoice[2];
static int16_t *sRing[2];
static uint32_t sWrite;          /* the next frame to write, an index into the rings */
static uint32_t sUnderruns;
static iort_fill_fn sFill;
static OSThread sThread __attribute__((aligned(16)));
static uint8_t sStack[64 << 10] __attribute__((aligned(16)));

static uint32_t play_pos(void)
{
    AXVoiceOffsets o;
    AXGetVoiceOffsets(sVoice[0], &o);
    return o.currentOffset % IORT_RING;
}

static void ring_write(const uint8_t *le, uint32_t frames)
{
    uint32_t k, at = sWrite;
    for (k = 0; k < frames; k++, at = (at + 1) % IORT_RING) {
        sRing[0][at] = (int16_t)(le[k * 4] | le[k * 4 + 1] << 8);
        sRing[1][at] = (int16_t)(le[k * 4 + 2] | le[k * 4 + 3] << 8);
    }
    /* to memory, where AX reads (both pieces if it wrapped) */
    if (sWrite + frames <= IORT_RING) {
        DCStoreRange(sRing[0] + sWrite, frames * 2);
        DCStoreRange(sRing[1] + sWrite, frames * 2);
    } else {
        uint32_t first = IORT_RING - sWrite;
        DCStoreRange(sRing[0] + sWrite, first * 2);
        DCStoreRange(sRing[1] + sWrite, first * 2);
        DCStoreRange(sRing[0], (frames - first) * 2);
        DCStoreRange(sRing[1], (frames - first) * 2);
    }
    sWrite = at;
}

static int sound_thread(int argc, void *argv)
{
    static uint8_t chunk[IORT_CHUNK * 4];
    int log = getenv("BT4_AUDIO_LOG") != NULL;
    OSTime next = OSGetTime(), mixT0 = OSGetTime();
    uint64_t mixUs = 0, mixFrames = 0;
    int moved = getenv("BT4_SOUND_CORE") != NULL, reported = 0;
    extern int gx2rt_core(void); /* gx2_rt.c */
    (void)argc;
    (void)argv;
    for (;;) {
        if (!moved && gx2rt_core() >= 0) { /* off the GX2 thread's core, known once GX2 is set up (it is the core
                                              the render thread started on: 0 or 2 on the console, run by run) */
            moved = 1;
            if (gx2rt_core() == (int)OSGetCoreId()) {
                OSSetThreadAffinity(OSGetCurrentThread(),
                                    gx2rt_core() == 2 ? OS_THREAD_ATTRIB_AFFINITY_CPU0 : OS_THREAD_ATTRIB_AFFINITY_CPU2);
                OSSleepTicks(OSMillisecondsToTicks(1));
            }
            printf("io_rt: the sound thread on core %u (GX2 on core %d)\n", (unsigned)OSGetCoreId(), gx2rt_core());
        }
        if (!reported && mixFrames >= 48000 * 5) { /* once: the mixer's cost against the sound it made (over 100 %:
                                                     slower than real time, the voices underrun) */
            reported = 1;
            printf("io_rt: mixing %u ms of sound took %u ms of this thread's time (%u s since start)\n",
                   (unsigned)(mixFrames / 48), (unsigned)(mixUs / 1000),
                   (unsigned)OSTicksToSeconds(OSGetTime() - mixT0));
        }
        uint32_t play = play_pos(), ahead = (sWrite + IORT_RING - play) % IORT_RING, want;
        if (log && OSGetTime() >= next) { /* BT4_AUDIO_LOG=1: the voices' state every 2 s (log.txt) */
            AXVoiceOffsets o;
            AXGetVoiceOffsets(sVoice[0], &o);
            printf("io_rt: sound: play %u write %u underruns %u, voice 0: state %d current %u loop %u end %u data %p\n",
                   (unsigned)play, (unsigned)sWrite, (unsigned)sUnderruns, (int)sVoice[0]->state,
                   (unsigned)o.currentOffset, (unsigned)o.loopOffset, (unsigned)o.endOffset, o.data);
            next = OSGetTime() + OSSecondsToTicks(2);
        }
        if (ahead > LEAD + IORT_CHUNK) { /* the voices passed the written part: start again ahead of them */
            sUnderruns++;
            sWrite = (play + 256) % IORT_RING;
            ahead = 256;
        }
        want = LEAD - (ahead < LEAD ? ahead : LEAD);
        if (want < 256) {
            OSSleepTicks(OSMillisecondsToTicks(2));
            continue;
        }
        if (want > IORT_CHUNK) {
            want = IORT_CHUNK;
        }
        OSTime took;
        {
            OSTime t0 = OSGetTime();
            int got = sFill(chunk, (int)want);
            if (got < 0) {
                got = 0;
            }
            memset(chunk + got * 4, 0, (want - (uint32_t)got) * 4);
            took = OSGetTime() - t0;
            mixUs += OSTicksToMicroseconds(took);
            mixFrames += want;
        }
        ring_write(chunk, want);
        /* A pause after every chunk, so this thread (priority 12) never holds its core whole: on the console a
           mixer slower than real time never got "ahead" and starved the threads below it on the same core (the
           fifth console run: GX2 stuck in its set-up on the sound's core). At least as long as the mixing took:
           half the core at most; slower than real time, the sound underruns instead. */
        OSSleepTicks(took > OSMicrosecondsToTicks(500) ? took : OSMicrosecondsToTicks(500));
    }
    return 0;
}

int iort_audio_start(iort_fill_fn fill)
{
    AXInitParams params = {.renderer = AX_INIT_RENDERER_48KHZ, .pipeline = AX_INIT_PIPELINE_SINGLE};
    AXVoiceVeData ve = {.volume = 0x8000};
    int k;
    if (sFill != NULL || fill == NULL) {
        return sFill != NULL;
    }
    if (!AXIsInit()) {
        AXInitWithParams(&params);
    }
    for (k = 0; k < 2; k++) {
        AXVoiceDeviceMixData mix[6];
        AXVoiceOffsets o;
        if ((sRing[k] = memalign(64, IORT_RING * 2)) == NULL || (sVoice[k] = AXAcquireVoice(31, NULL, NULL)) == NULL) {
            printf("io_rt: no AX voice or no memory\n");
            return 0;
        }
        memset(sRing[k], 0, IORT_RING * 2);
        DCStoreRange(sRing[k], IORT_RING * 2);
        AXVoiceBegin(sVoice[k]);
        AXSetVoiceType(sVoice[k], 0);
        AXSetVoiceVe(sVoice[k], &ve);
        memset(mix, 0, sizeof mix);
        mix[k].bus[0].volume = 0x8000; /* voice 0 -> channel 0 (left), voice 1 -> channel 1 (right) */
        AXSetVoiceDeviceMix(sVoice[k], AX_DEVICE_TYPE_TV, 0, mix);
        AXSetVoiceDeviceMix(sVoice[k], AX_DEVICE_TYPE_DRC, 0, mix);
        AXSetVoiceSrcRatio(sVoice[k], 1.0f);
        AXSetVoiceSrcType(sVoice[k], AX_VOICE_SRC_TYPE_NONE);
        memset(&o, 0, sizeof o);
        o.dataType = AX_VOICE_FORMAT_LPCM16;
        o.loopingEnabled = AX_VOICE_LOOP_ENABLED;
        o.loopOffset = 0;
        o.endOffset = IORT_RING - 1;
        o.currentOffset = 0;
        o.data = sRing[k];
        AXSetVoiceOffsets(sVoice[k], &o);
        AXVoiceEnd(sVoice[k]);
    }
    /* both start together, so the two rings stay in step */
    AXVoiceBegin(sVoice[0]);
    AXVoiceBegin(sVoice[1]);
    AXSetVoiceState(sVoice[0], AX_VOICE_STATE_PLAYING);
    AXSetVoiceState(sVoice[1], AX_VOICE_STATE_PLAYING);
    AXVoiceEnd(sVoice[1]);
    AXVoiceEnd(sVoice[0]);
    sFill = fill;
    sWrite = 256;
    {
        const char *c = getenv("BT4_SOUND_CORE");
        /* Not on the render thread's core: there the mixer (the game's, ADX and effects) takes its time from the
           thread that sets the frame rate in fights. The render thread is on core 2 (wiiu_main.c BT4_THREAD_CORE),
           the game's on core 1: the sound goes to core 0. Console, demo fight looped, two runs each (BT4_DIAG): on
           core 2 47.6 / 46.9 vblanks/s, 10.56 / 10.68 pictures/s, the render thread held back 12.6 % of the time;
           on core 0 51.9 / 51.2, 11.20 / 11.39, held back 1.0 %. (Before, it was made on core 2 and was to move off
           the GX2 thread's core below; on the console that move never took: the logs all said core 2.)
           BT4_SOUND_CORE=<n>. */
        int core = c != NULL ? atoi(c) : 0;
        if (!OSCreateThread(&sThread, sound_thread, 0, NULL, sStack + sizeof sStack, sizeof sStack, 12,
                            core == 0 ? OS_THREAD_ATTRIB_AFFINITY_CPU0 : core == 1 ? OS_THREAD_ATTRIB_AFFINITY_CPU1
                                                                                  : OS_THREAD_ATTRIB_AFFINITY_CPU2)) {
            printf("io_rt: no sound thread\n");
            sFill = NULL;
            return 0;
        }
    }
    OSSetThreadName(&sThread, "BT4 sound");
    OSResumeThread(&sThread);
    return 1;
}

uint32_t iort_audio_underruns(void) { return sUnderruns; }
OSThread *iort_sound_thread(void) { return sFill != NULL ? &sThread : NULL; }

void iort_call_get(void *fn, void *user, void *stream, int additional, int total)
{
    ((void (*)(void *, void *, int, int))fn)(user, stream, additional, total);
}

void iort_call_postmix(void *fn, void *user, const void *spec, void *buffer, int bytes)
{
    ((void (*)(void *, const void *, void *, int))fn)(user, spec, buffer, bytes);
}

/* ---- controllers --------------------------------------------------------------------------------------------- */
enum { B_SOUTH, B_EAST, B_WEST, B_NORTH, B_BACK, B_GUIDE, B_START, B_LSTICK, B_RSTICK, B_LSHOULDER, B_RSHOULDER,
       B_UP, B_DOWN, B_LEFT, B_RIGHT };
#define BIT(b) (1u << (b))

typedef struct Pad {
    OSTime when;
    int kind;
    uint32_t buttons;
    int axis[6];
    OSTime rumbleUntil, rumbleIssued; /* (the GamePad's motor takes at most 1 s at a time: issued again) */
} Pad;
static Pad sReal[IORT_PADS]; /* what the controllers have */
static Pad sPad[IORT_PADS];  /* what the game is given: the same, with the pad script's presses on slot 1 */
static int sPadsInit;

/* BT4_PAD_SCRIPT=<file> (env.txt): presses for controller 1 (slot 1, as a Pro Controller), added to what it really
   has, for trying the game without hands. Lines "<ms from start> <names joined by +> <ms held>", '#' comments.
   Names: the SDL buttons (south east west north back guide start lstick rstick lshoulder rshoulder up down left
   right), the triggers lt rt, and the left stick pushed fully: lx- lx+ ly- ly+ (ly- is up). */
typedef struct Press {
    uint32_t at, until, buttons;
    int axis[6];
} Press;
static Press *sScript;
static int sScriptCount, sScriptOn = -1;
static OSTime sStart;

static void script_load(void)
{
    static const char *const names[] = {"south", "east", "west", "north", "back", "guide", "start", "lstick", "rstick",
                                        "lshoulder", "rshoulder", "up", "down", "left", "right"};
    const char *path = getenv("BT4_PAD_SCRIPT");
    char line[256];
    FILE *fp;
    sScriptOn = 0;
    sStart = OSGetTime();
    if (path == NULL || (fp = fopen(path, "r")) == NULL) {
        return;
    }
    while (fgets(line, sizeof line, fp) != NULL) {
        unsigned at, hold;
        char what[200], *tok, *save;
        Press *n, p;
        if (line[0] == '#' || sscanf(line, "%u %199s %u", &at, what, &hold) != 3) {
            continue;
        }
        memset(&p, 0, sizeof p);
        p.at = at;
        p.until = at + hold;
        for (tok = strtok_r(what, "+", &save); tok != NULL; tok = strtok_r(NULL, "+", &save)) {
            unsigned k;
            for (k = 0; k < sizeof names / sizeof names[0] && strcmp(tok, names[k]) != 0; k++) {
            }
            if (k < sizeof names / sizeof names[0]) {
                p.buttons |= 1u << k;
            } else if (!strcmp(tok, "lt") || !strcmp(tok, "rt")) {
                p.axis[tok[0] == 'l' ? 4 : 5] = 32767;
            } else if (strlen(tok) == 3 && tok[0] == 'l' && (tok[1] == 'x' || tok[1] == 'y') && (tok[2] == '-' || tok[2] == '+')) {
                p.axis[tok[1] == 'x' ? 0 : 1] = tok[2] == '+' ? 32767 : -32768;
            } else {
                printf("io_rt: pad script: unknown name %s\n", tok);
            }
        }
        if ((n = realloc(sScript, sizeof *sScript * (size_t)(sScriptCount + 1))) == NULL) {
            break;
        }
        sScript = n;
        sScript[sScriptCount++] = p;
    }
    fclose(fp);
    sScriptOn = sScriptCount > 0;
    printf("io_rt: pad script %s: %d presses\n", path, sScriptCount);
}

static void script_apply(Pad *p)
{
    uint32_t ms = (uint32_t)OSTicksToMilliseconds(OSGetTime() - sStart);
    int k, a;
    for (k = 0; k < sScriptCount; k++) {
        if (ms >= sScript[k].at && ms < sScript[k].until) {
            static int told = -1;
            if (told != k) { /* (log.txt: each press once, when it starts) */
                told = k;
                printf("io_rt: pad script: press %d (buttons %X) at %u ms\n", k, (unsigned)sScript[k].buttons, (unsigned)ms);
            }
            p->kind = p->kind == IORT_KIND_NONE ? IORT_KIND_PRO : p->kind;
            p->buttons |= sScript[k].buttons;
            for (a = 0; a < 6; a++) {
                if (sScript[k].axis[a] != 0) {
                    p->axis[a] = sScript[k].axis[a];
                }
            }
        }
    }
    if (sScriptOn && p->kind == IORT_KIND_NONE) {
        p->kind = IORT_KIND_PRO; /* (present from the start, so the game numbers it player 1) */
    }
}

static int stick(float v, int invert)
{
    float s = (invert ? -v : v) * 32767.0f;
    return s > 32767.0f ? 32767 : s < -32768.0f ? -32768 : (int)s;
}

/* Wii U Pro and Classic Controller buttons (the same bits for the ones both have) */
static uint32_t wpad_buttons(uint32_t h, int pro)
{
    uint32_t b = 0;
    b |= (h & WPAD_PRO_BUTTON_B) ? BIT(B_SOUTH) : 0;
    b |= (h & WPAD_PRO_BUTTON_A) ? BIT(B_EAST) : 0;
    b |= (h & WPAD_PRO_BUTTON_Y) ? BIT(B_WEST) : 0;
    b |= (h & WPAD_PRO_BUTTON_X) ? BIT(B_NORTH) : 0;
    b |= (h & WPAD_PRO_BUTTON_MINUS) ? BIT(B_BACK) : 0;
    b |= (h & WPAD_PRO_BUTTON_HOME) ? BIT(B_GUIDE) : 0;
    b |= (h & WPAD_PRO_BUTTON_PLUS) ? BIT(B_START) : 0;
    b |= (h & WPAD_PRO_BUTTON_L) ? BIT(B_LSHOULDER) : 0;
    b |= (h & WPAD_PRO_BUTTON_R) ? BIT(B_RSHOULDER) : 0;
    b |= (h & WPAD_PRO_BUTTON_UP) ? BIT(B_UP) : 0;
    b |= (h & WPAD_PRO_BUTTON_DOWN) ? BIT(B_DOWN) : 0;
    b |= (h & WPAD_PRO_BUTTON_LEFT) ? BIT(B_LEFT) : 0;
    b |= (h & WPAD_PRO_BUTTON_RIGHT) ? BIT(B_RIGHT) : 0;
    if (pro) {
        b |= (h & WPAD_PRO_BUTTON_STICK_L) ? BIT(B_LSTICK) : 0;
        b |= (h & WPAD_PRO_BUTTON_STICK_R) ? BIT(B_RSTICK) : 0;
    }
    return b;
}

static void pad_read_real(int slot)
{
    Pad *p = &sReal[slot];
    OSTime now = OSGetSystemTime();
    if (p->when != 0 && now - p->when < (OSTime)OSMillisecondsToTicks(4)) {
        return;
    }
    p->when = now;
    if (!sPadsInit) {
        sPadsInit = 1;
        KPADInit();
        WPADEnableURCC(TRUE); /* the Pro Controller */
    }
    if (p->rumbleUntil != 0) {
        if (now >= p->rumbleUntil) {
            iort_pad_rumble(slot, 0, 0);
        } else if (slot == 0 && now - p->rumbleIssued > (OSTime)OSMillisecondsToTicks(900)) {
            iort_pad_rumble(slot, 1, (uint32_t)OSTicksToMilliseconds(p->rumbleUntil - now));
        }
    }
    if (slot == 0) {
        VPADStatus s;
        VPADReadError e = VPAD_READ_SUCCESS;
        uint32_t h;
        if (VPADRead(VPAD_CHAN_0, &s, 1, &e) < 1 || e != VPAD_READ_SUCCESS) {
            if (e != VPAD_READ_NO_SAMPLES) { /* (no new sample: as it was) */
                p->kind = IORT_KIND_NONE;
                p->buttons = 0;
                memset(p->axis, 0, sizeof p->axis);
            }
            return;
        }
        h = s.hold;
        p->kind = IORT_KIND_GAMEPAD;
        p->buttons = 0;
        p->buttons |= (h & VPAD_BUTTON_B) ? BIT(B_SOUTH) : 0;
        p->buttons |= (h & VPAD_BUTTON_A) ? BIT(B_EAST) : 0;
        p->buttons |= (h & VPAD_BUTTON_Y) ? BIT(B_WEST) : 0;
        p->buttons |= (h & VPAD_BUTTON_X) ? BIT(B_NORTH) : 0;
        p->buttons |= (h & VPAD_BUTTON_MINUS) ? BIT(B_BACK) : 0;
        p->buttons |= (h & VPAD_BUTTON_HOME) ? BIT(B_GUIDE) : 0;
        p->buttons |= (h & VPAD_BUTTON_PLUS) ? BIT(B_START) : 0;
        p->buttons |= (h & VPAD_BUTTON_STICK_L) ? BIT(B_LSTICK) : 0;
        p->buttons |= (h & VPAD_BUTTON_STICK_R) ? BIT(B_RSTICK) : 0;
        p->buttons |= (h & VPAD_BUTTON_L) ? BIT(B_LSHOULDER) : 0;
        p->buttons |= (h & VPAD_BUTTON_R) ? BIT(B_RSHOULDER) : 0;
        p->buttons |= (h & VPAD_BUTTON_UP) ? BIT(B_UP) : 0;
        p->buttons |= (h & VPAD_BUTTON_DOWN) ? BIT(B_DOWN) : 0;
        p->buttons |= (h & VPAD_BUTTON_LEFT) ? BIT(B_LEFT) : 0;
        p->buttons |= (h & VPAD_BUTTON_RIGHT) ? BIT(B_RIGHT) : 0;
        p->axis[0] = stick(s.leftStick.x, 0);
        p->axis[1] = stick(s.leftStick.y, 1); /* (up is + on the Wii U, - in SDL) */
        p->axis[2] = stick(s.rightStick.x, 0);
        p->axis[3] = stick(s.rightStick.y, 1);
        p->axis[4] = (h & VPAD_BUTTON_ZL) ? 32767 : 0; /* (digital triggers) */
        p->axis[5] = (h & VPAD_BUTTON_ZR) ? 32767 : 0;
    } else {
        KPADStatus s;
        KPADError e = KPAD_ERROR_OK;
        memset(&s, 0, sizeof s);
        if (KPADReadEx((KPADChan)(slot - 1), &s, 1, &e) < 1 || e != KPAD_ERROR_OK) {
            WPADExtensionType ext;
            /* no new sample: as it was, while it is still connected with a usable extension */
            if (e != KPAD_ERROR_NO_SAMPLES || WPADProbe((WPADChan)(slot - 1), &ext) != 0 ||
                (ext != WPAD_EXT_PRO_CONTROLLER && ext != WPAD_EXT_CLASSIC)) {
                p->kind = IORT_KIND_NONE;
                p->buttons = 0;
                memset(p->axis, 0, sizeof p->axis);
            }
            return;
        }
        p->kind = IORT_KIND_NONE;
        p->buttons = 0;
        memset(p->axis, 0, sizeof p->axis);
        if (s.extensionType == WPAD_EXT_PRO_CONTROLLER) {
            p->kind = IORT_KIND_PRO;
            p->buttons = wpad_buttons(s.pro.hold, 1);
            p->axis[0] = stick(s.pro.leftStick.x, 0);
            p->axis[1] = stick(s.pro.leftStick.y, 1);
            p->axis[2] = stick(s.pro.rightStick.x, 0);
            p->axis[3] = stick(s.pro.rightStick.y, 1);
            p->axis[4] = (s.pro.hold & WPAD_PRO_TRIGGER_ZL) ? 32767 : 0;
            p->axis[5] = (s.pro.hold & WPAD_PRO_TRIGGER_ZR) ? 32767 : 0;
        } else if (s.extensionType == WPAD_EXT_CLASSIC) {
            p->kind = IORT_KIND_CLASSIC;
            p->buttons = wpad_buttons(s.classic.hold, 0);
            p->axis[0] = stick(s.classic.leftStick.x, 0);
            p->axis[1] = stick(s.classic.leftStick.y, 1);
            p->axis[2] = stick(s.classic.rightStick.x, 0);
            p->axis[3] = stick(s.classic.rightStick.y, 1);
            p->axis[4] = (s.classic.hold & WPAD_CLASSIC_BUTTON_ZL) ? 32767 : 0;
            p->axis[5] = (s.classic.hold & WPAD_CLASSIC_BUTTON_ZR) ? 32767 : 0;
        }
    }
}

/* + and - together (START and SELECT) show or hide the frames-per-second counter (hud_gx2.inc), once a press, and the game sees
   neither until both are let go. As two fingers never land on the same instant, one of them alone reaches the game 80 ms
   late (a shorter tap: whole, after it), or the first would have opened the pause menu. */
static volatile int sFpsOn = -1;

int iort_fps_on(void)
{
    if (sFpsOn < 0) {
        sFpsOn = getenv("BT4_FPS") == NULL || atoi(getenv("BT4_FPS")) != 0;
    }
    return sFpsOn;
}

typedef struct {
    int combo;         /* both were down: nothing until neither is */
    uint32_t held;     /* down now (one of the two, or none) */
    OSTime since, tap; /* since when; until when a short tap is given */
    uint32_t tapped;
} Combo;

static uint32_t combo_filter(Combo *c, uint32_t buttons, OSTime now)
{
    const uint32_t both = BIT(B_START) | BIT(B_BACK), down = buttons & both;
    const OSTime wait = (OSTime)OSMillisecondsToTicks(80);
    uint32_t out = 0;
    if (down == both) {
        if (!c->combo) {
            sFpsOn = !iort_fps_on();
        }
        c->combo = 1;
        c->held = c->tapped = 0;
    } else if (c->combo) {
        c->combo = down != 0;
    } else {
        if (down != c->held) {
            if (c->held != 0 && now - c->since < wait) {
                c->tapped = c->held;
                c->tap = now + wait;
            }
            c->held = down;
            c->since = now;
        }
        out = down != 0 && now - c->since >= wait ? down : 0;
        if (c->tapped != 0) {
            if (now < c->tap) {
                out |= c->tapped;
            } else {
                c->tapped = 0;
            }
        }
    }
    return (buttons & ~both) | out;
}

static void pad_read(int slot)
{
    static Combo combo[IORT_PADS];
    if (sScriptOn < 0) {
        script_load();
    }
    pad_read_real(slot);
    sPad[slot] = sReal[slot];
    if (slot == 1 && sScriptOn) {
        script_apply(&sPad[slot]);
    }
    sPad[slot].buttons = combo_filter(&combo[slot], sPad[slot].buttons, OSGetSystemTime());
}

int iort_pad_kind(int slot)
{
    if (slot < 0 || slot >= IORT_PADS) {
        return IORT_KIND_NONE;
    }
    pad_read(slot);
    return sPad[slot].kind;
}

uint32_t iort_pad_buttons(int slot)
{
    if (slot < 0 || slot >= IORT_PADS) {
        return 0;
    }
    pad_read(slot);
    return sPad[slot].buttons;
}

int iort_pad_axis(int slot, int axis)
{
    if (slot < 0 || slot >= IORT_PADS || axis < 0 || axis > 5) {
        return 0;
    }
    pad_read(slot);
    return sPad[slot].axis[axis];
}

int iort_pad_rumble(int slot, int on, uint32_t ms)
{
    static const uint8_t pattern[15] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    Pad *p;
    if (slot < 0 || slot >= IORT_PADS || sReal[slot].kind == IORT_KIND_NONE || sReal[slot].kind == IORT_KIND_CLASSIC) {
        return 0;
    }
    p = &sReal[slot];
    if (on && ms != 0) {
        if (slot == 0) {
            uint32_t bits = ms * 120u / 1000u; /* (one bit per 1/120 s, at most 120) */
            VPADControlMotor(VPAD_CHAN_0, pattern, (uint8_t)(bits < 1 ? 1 : bits > 120 ? 120 : bits));
        } else {
            WPADControlMotor((WPADChan)(slot - 1), TRUE);
        }
        p->rumbleIssued = OSGetSystemTime();
        p->rumbleUntil = p->rumbleIssued + (OSTime)OSMillisecondsToTicks(ms);
    } else {
        if (slot == 0) {
            VPADStopMotor(VPAD_CHAN_0);
        } else {
            WPADControlMotor((WPADChan)(slot - 1), FALSE);
        }
        p->rumbleUntil = 0;
    }
    return 1;
}
