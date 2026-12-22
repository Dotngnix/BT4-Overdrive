/* WiiU-PORT-LAB: the SDL3 surfaces the BT4 decomp's port code uses (PNG pictures: stage art, emblems, texture packs),
 * for the builds without SDL3 (ports/bt4/ppc_headless.py: big-endian headless and the Wii U). GPL-3.0.
 *
 * Built WITH the wpl-le pass, like platform/sdl_headless.c and its callers. Only what the port asks for:
 *   SDL_LoadPNG / SDL_LoadPNG_IO -> an RGBA32 surface (bytes R, G, B, A), decoded by stb_image (the decomp's own
 *   copy, port/third_party/stb, public domain / MIT; PNG only, its functions static to this file);
 *   SDL_CreateSurface (RGBA32), SDL_ConvertSurface (RGBA32 to RGBA32: a copy), SDL_ScaleSurface (nearest or linear),
 *   SDL_DestroySurface. Any other pixel format is refused with an error, as SDL does for a conversion it lacks.
 * Without this, the first PNG the game wanted (the stage select's art) ran into the build's stub, which stops the
 * program: the screen stayed black after "load".
 */
#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_NO_THREAD_LOCALS /* (RPX has no thread-local storage relocations) */
#include "stb_image.h"

SDL_Surface *SDL_CreateSurface(int w, int h, SDL_PixelFormat format)
{
    SDL_Surface *s;
    if (format != SDL_PIXELFORMAT_RGBA32) {
        SDL_SetError("surface: only RGBA32 here");
        return NULL;
    }
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384) {
        SDL_SetError("surface: bad size %d x %d", w, h);
        return NULL;
    }
    if ((s = calloc(1, sizeof *s)) == NULL || (s->pixels = calloc((size_t)w * (size_t)h, 4)) == NULL) {
        free(s);
        SDL_SetError("out of memory");
        return NULL;
    }
    s->format = format;
    s->w = w;
    s->h = h;
    s->pitch = w * 4;
    s->refcount = 1;
    return s;
}

void SDL_DestroySurface(SDL_Surface *s)
{
    if (s != NULL && --s->refcount <= 0) {
        free(s->pixels);
        free(s);
    }
}

static SDL_Surface *from_png(const unsigned char *data, size_t size)
{
    int w, h, n;
    unsigned char *px;
    SDL_Surface *s;
    if (size > 0x7FFFFFFF || (px = stbi_load_from_memory(data, (int)size, &w, &h, &n, 4)) == NULL) {
        SDL_SetError("PNG: %s", stbi_failure_reason() != NULL ? stbi_failure_reason() : "unreadable");
        return NULL;
    }
    if ((s = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_RGBA32)) != NULL) {
        memcpy(s->pixels, px, (size_t)w * (size_t)h * 4);
    }
    stbi_image_free(px);
    return s;
}

SDL_Surface *SDL_LoadPNG_IO(SDL_IOStream *io, bool closeio)
{
    Sint64 size;
    unsigned char *data;
    SDL_Surface *s = NULL;
    if (io == NULL) {
        SDL_SetError("PNG: no stream");
        return NULL;
    }
    size = SDL_GetIOSize(io);
    if (size <= 0 || size > (64 << 20) || (data = malloc((size_t)size)) == NULL) {
        SDL_SetError("PNG: size %lld", (long long)size);
    } else {
        if (SDL_ReadIO(io, data, (size_t)size) == (size_t)size) {
            s = from_png(data, (size_t)size);
        } else {
            SDL_SetError("PNG: short read");
        }
        free(data);
    }
    if (closeio) {
        SDL_CloseIO(io);
    }
    return s;
}

SDL_Surface *SDL_LoadPNG(const char *file)
{
    SDL_IOStream *io = SDL_IOFromFile(file, "rb");
    return io != NULL ? SDL_LoadPNG_IO(io, true) : NULL;
}

SDL_Surface *SDL_ConvertSurface(SDL_Surface *s, SDL_PixelFormat format)
{
    SDL_Surface *d;
    int y;
    if (s == NULL || s->format != SDL_PIXELFORMAT_RGBA32 || format != SDL_PIXELFORMAT_RGBA32) {
        SDL_SetError("surface: only RGBA32 to RGBA32 here");
        return NULL;
    }
    if ((d = SDL_CreateSurface(s->w, s->h, format)) != NULL) {
        for (y = 0; y < s->h; y++) {
            memcpy((unsigned char *)d->pixels + y * d->pitch, (const unsigned char *)s->pixels + y * s->pitch, (size_t)s->w * 4);
        }
    }
    return d;
}

/* linear: each output pixel from the 2 x 2 input pixels around its centre, weights in 1/256 (integers: this code is
   soft-float) */
SDL_Surface *SDL_ScaleSurface(SDL_Surface *s, int w, int h, SDL_ScaleMode mode)
{
    SDL_Surface *d;
    int x, y, c;
    if (s == NULL || s->format != SDL_PIXELFORMAT_RGBA32) {
        SDL_SetError("surface: only RGBA32 here");
        return NULL;
    }
    if ((d = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_RGBA32)) == NULL) {
        return NULL;
    }
    for (y = 0; y < h; y++) {
        unsigned char *out = (unsigned char *)d->pixels + y * d->pitch;
        /* source position of the centre, in 1/256 pixel: ((y + 0.5) * sh / h - 0.5) */
        int64_t sy = (((int64_t)(2 * y + 1) * s->h * 256) / (2 * h)) - 128;
        int y0, y1, fy;
        if (sy < 0) {
            sy = 0;
        }
        y0 = (int)(sy >> 8);
        fy = (int)(sy & 255);
        if (y0 >= s->h - 1) {
            y0 = s->h - 1;
            fy = 0;
        }
        y1 = y0 + 1 < s->h ? y0 + 1 : y0;
        for (x = 0; x < w; x++) {
            int64_t sx = (((int64_t)(2 * x + 1) * s->w * 256) / (2 * w)) - 128;
            int x0, x1, fx;
            const unsigned char *r0, *r1;
            if (sx < 0) {
                sx = 0;
            }
            x0 = (int)(sx >> 8);
            fx = (int)(sx & 255);
            if (x0 >= s->w - 1) {
                x0 = s->w - 1;
                fx = 0;
            }
            x1 = x0 + 1 < s->w ? x0 + 1 : x0;
            r0 = (const unsigned char *)s->pixels + y0 * s->pitch;
            r1 = (const unsigned char *)s->pixels + y1 * s->pitch;
            if (mode == SDL_SCALEMODE_NEAREST) {
                int nx = (int)(((int64_t)x * s->w) / w), ny = (int)(((int64_t)y * s->h) / h);
                memcpy(out + x * 4, (const unsigned char *)s->pixels + ny * s->pitch + nx * 4, 4);
                continue;
            }
            for (c = 0; c < 4; c++) {
                int top = r0[x0 * 4 + c] * (256 - fx) + r0[x1 * 4 + c] * fx;
                int bot = r1[x0 * 4 + c] * (256 - fx) + r1[x1 * 4 + c] * fx;
                out[x * 4 + c] = (unsigned char)((top * (256 - fy) + bot * fy + 32768) >> 16);
            }
        }
    }
    return d;
}
