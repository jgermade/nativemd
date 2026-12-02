/* pack_load.c - an art pack from a directory (pack_load.h). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nativemd/nativemd.h"
#include "pack_load.h"

#define STBI_ONLY_PNG
#define STBI_NO_STDIO_WARNINGS
#define STB_IMAGE_IMPLEMENTATION
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wsign-conversion"
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wdouble-promotion"
#endif
#include "stb/stb_image.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

static char *copy_str(const char *s)
{
    size_t n = strlen(s) + 1;
    char *c = malloc(n);
    if (c) memcpy(c, s, n);
    return c;
}

static bool hex_pattern(const char *s, uint8_t out[32])
{
    if (strlen(s) != 64) return false;
    for (int i = 0; i < 32; i++) {
        unsigned v;
        if (sscanf(s + i * 2, "%2x", &v) != 1) return false;
        out[i] = (uint8_t)v;
    }
    return true;
}

static bool palette_line(const char *s, int *line)
{
    if (!strcmp(s, "*")) { *line = -1; return true; }
    if (s[0] >= '0' && s[0] <= '3' && !s[1]) { *line = s[0] - '0'; return true; }
    return false;
}

/* The pack's images, loaded once each. */
typedef struct { char *name; unsigned char *px; int w, h; } image;
static image *images;
static int nimages;

static const image *load_image(const char *dir, const char *name)
{
    for (int i = 0; i < nimages; i++)
        if (!strcmp(images[i].name, name)) return &images[i];
    char path[4096];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    int w, h, n;
    unsigned char *px = stbi_load(path, &w, &h, &n, 4);
    if (!px) { fprintf(stderr, "pack: %s: %s\n", path, stbi_failure_reason()); return NULL; }
    image *im = realloc(images, (size_t)(nimages + 1) * sizeof *im);
    if (!im) { stbi_image_free(px); return NULL; }
    images = im;
    images[nimages] = (image){ copy_str(name), px, w, h };
    return &images[nimages++];
}

bool nmd_pack_load(const char *dir)
{
    char path[4096];
    snprintf(path, sizeof path, "%s/pack.txt", dir);
    FILE *f = fopen(path, "r");
    if (!f) { perror(path); return false; }
    char line[1024];
    int n = 0, entries = 0;
    bool ok = true;
    while (ok && fgets(line, sizeof line, f)) {
        n++;
        char *hash = strchr(line, '#');
        if (hash) *hash = 0;
        char kind[16], pat[80], pal[8], file[512];
        int x, y, alpha = 255, k = sscanf(line, "%15s %79s %7s", kind, pat, pal);
        if (k <= 0) continue;
        uint8_t pattern[32];
        int pl;
        if (k < 3 || !hex_pattern(pat, pattern) || !palette_line(pal, &pl)) {
            fprintf(stderr, "%s:%d: expected KIND PATTERN(64 hex) LINE(0-3|*)\n", path, n);
            ok = false;
        } else if (!strcmp(kind, "alpha")) {
            if (sscanf(line, "%*s %*s %*s %d", &alpha) != 1 || alpha < 0 || alpha > 255) {
                fprintf(stderr, "%s:%d: alpha: 0-255\n", path, n);
                ok = false;
            } else {
                nmd_pack_alpha(pattern, pl, (uint8_t)alpha);
                entries++;
            }
        } else if (!strcmp(kind, "pattern")) {
            char hex2[80];
            uint8_t repl[32];
            if (sscanf(line, "%*s %*s %*s %79s", hex2) != 1 || !hex_pattern(hex2, repl)) {
                fprintf(stderr, "%s:%d: pattern PATTERN LINE REPLACEMENT(64 hex)\n", path, n);
                ok = false;
            } else {
                nmd_pack_pattern(pattern, pl, repl);
                entries++;
            }
        } else if (!strcmp(kind, "hblend")) {
            char lay[16] = "ABSW";                      /* plane A, plane B, sprites, window */
            sscanf(line, "%*s %*s %*s %15s", lay);
            unsigned m = 0;
            for (const char *c = lay; *c; c++)
                m |= *c == 'A' ? NMD_PACK_PLANE_A : *c == 'B' ? NMD_PACK_PLANE_B : *c == 'S' ? NMD_PACK_SPRITES :
                     *c == 'W' ? NMD_PACK_WINDOW : 0;
            nmd_pack_hblend(pattern, pl, m);
            entries++;
        } else if (!strcmp(kind, "alphas")) {
            int v[16], m = sscanf(line, "%*s %*s %*s %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d",
                                  &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7], &v[8], &v[9],
                                  &v[10], &v[11], &v[12], &v[13], &v[14], &v[15]);
            uint8_t a[16];
            bool good = m == 16;
            for (int i = 0; good && i < 16; i++) { good = v[i] >= 0 && v[i] <= 255; a[i] = (uint8_t)v[i]; }
            if (!good) {
                fprintf(stderr, "%s:%d: alphas: 16 values 0-255 (colour indices 0-15)\n", path, n);
                ok = false;
            } else {
                nmd_pack_alphas(pattern, pl, a);
                entries++;
            }
        } else if (!strcmp(kind, "image")) {
            int m = sscanf(line, "%*s %*s %*s %511s %d %d %d", file, &x, &y, &alpha);
            const image *im = m >= 3 ? load_image(dir, file) : NULL;
            if (m < 3 || alpha < 0 || alpha > 255) {
                fprintf(stderr, "%s:%d: image FILE X Y [ALPHA]\n", path, n);
                ok = false;
            } else if (!im) {
                ok = false;
            } else if (x < 0 || y < 0 || x + 8 > im->w || y + 8 > im->h) {
                fprintf(stderr, "%s:%d: (%d, %d) + 8x8 outside %s (%dx%d)\n", path, n, x, y, file, im->w, im->h);
                ok = false;
            } else {
                uint32_t argb[64];
                for (int r = 0; r < 8; r++)
                    for (int c = 0; c < 8; c++) {
                        const unsigned char *p = im->px + ((size_t)(y + r) * (size_t)im->w + (size_t)(x + c)) * 4;
                        unsigned a = (unsigned)p[3] * (unsigned)alpha / 255;
                        argb[r * 8 + c] = (uint32_t)a << 24 | (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
                    }
                nmd_pack_image(pattern, pl, argb);
                entries++;
            }
        } else {
            fprintf(stderr, "%s:%d: unknown entry '%s' (alpha, alphas, pattern, hblend, image)\n", path, n, kind);
            ok = false;
        }
    }
    fclose(f);
    for (int i = 0; i < nimages; i++) { stbi_image_free(images[i].px); free(images[i].name); }
    free(images);
    images = NULL;
    nimages = 0;
    if (ok) fprintf(stderr, "pack: %s: %d entries\n", dir, entries);
    return ok;
}
