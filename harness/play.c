/* play.c - play a game interactively (play.h). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "play.h"
#include "pack_load.h"
#include "oracle/oracle.h"
#include "sdl/sdl_host.h"

static void fatal_handler(const char *msg)
{
    fprintf(stderr, "nativemd: fatal: %s (frame %llu)\n", msg, (unsigned long long)nmd_frame_count());
    exit(3);
}

int nmd_play_main(int argc, char **argv, const nmd_game *game, const char *default_idle)
{
    const char *pack_dir = NULL, *rom_path = NULL, *idle = default_idle, *syms[4];
    int nsyms = 0, scale = 3;
    bool fullscreen = false, vsync = true, overseas = true;
    nmd_video video = NMD_VIDEO_NTSC;
    const char *region = "us";
    uint64_t frames = 0, max_cycles = 0;
    bool native = false;
    bool early = true;                                  /* early display: a frame less input lag */
    int width = 0;                                      /* --width: nmd_config.width */                                /* --native: no oracle, missing C is fatal */
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        if      (!strcmp(a, "--idle") && v)       { idle = v; i++; }
        else if (!strcmp(a, "--sym") && v)        {
            if (nsyms == 4) { fprintf(stderr, "more than 4 --sym\n"); return 2; }
            syms[nsyms++] = v; i++;
        }
        else if (!strcmp(a, "--scale") && v)      { scale = atoi(v); i++; }
        else if (!strcmp(a, "--fullscreen"))      fullscreen = true;
        else if (!strcmp(a, "--pal"))             region = "eu";
        else if (!strcmp(a, "--region") && v)     { region = v; i++; }
        else if (!strcmp(a, "--no-vsync"))        vsync = false;
        else if (!strcmp(a, "--frames") && v)     { frames = strtoull(v, NULL, 10); i++; }
        else if (!strcmp(a, "--max-cycles") && v) { max_cycles = strtoull(v, NULL, 10); i++; }
        else if (!strcmp(a, "--native"))         native = true;
        else if (!strcmp(a, "--late-display"))   early = false;   /* the contract's frame order */
        else if (!strcmp(a, "--width") && v)      { width = atoi(v); i++; }   /* a wide picture (mod) */
        else if (!strcmp(a, "--mod") && v)        i++;      /* a game mod's switch: the game reads it */
        else if (!strcmp(a, "--pack") && v)       { pack_dir = v; i++; }   /* an art pack (mod) */
        else if (a[0] != '-' && !rom_path)        rom_path = a;
        else { rom_path = NULL; break; }
    }
    if      (!strcmp(region, "jp")) { overseas = false; video = NMD_VIDEO_NTSC; }   /* 60 Hz */
    else if (!strcmp(region, "us")) { overseas = true;  video = NMD_VIDEO_NTSC; }   /* 60 Hz */
    else if (!strcmp(region, "eu")) { overseas = true;  video = NMD_VIDEO_PAL; }    /* 50 Hz */
    else rom_path = NULL;
    if (!rom_path || !idle) {
        fprintf(stderr, "usage: %s ROM [--region jp|us|eu] [--pal] [--no-vsync] [--scale N] [--fullscreen] "
                        "[--idle START:END] [--sym FILE] [--frames N] [--max-cycles N] [--native] [--late-display] [--width N] [--mod NAME[=VALUE]]...\n"
                        "  --region  jp (60 Hz, Japan), us (60 Hz, default), eu (50 Hz; --pal)\n"
                        "keys: arrows, A/S/D = A/B/C, Z/X/C = X/Y/Z, Enter = Start, P = pause, "
                        "Tab = fast forward, Caps Lock = HUD (FPS, vsync, rate), V = vsync, F = frame delay (both with the HUD on), M = mute, Alt+Enter (Cmd+Enter) = fullscreen, "
                        "Esc = menu (savestates, video, mods, quit), F5 / F9 = save / load the current slot\n", argv[0]);
        return 2;
    }
    FILE *f = fopen(rom_path, "rb");
    if (!f) { perror(rom_path); return 2; }
    fseek(f, 0, SEEK_END);
    size_t rom_size = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *rom = malloc(rom_size);
    if (!rom || fread(rom, 1, rom_size, f) != rom_size) { perror(rom_path); return 2; }
    fclose(f);

    char title[96];
    snprintf(title, sizeof title, "%s - nativemd", game->name);
    nmd_sdl *sdl = nmd_sdl_open(title, region, scale, fullscreen, vsync, video);
    if (!sdl) return 2;
    if (width && (width <= 320 || width > NMD_WIDTH_MAX)) { fprintf(stderr, "--width: 321-%d\n", NMD_WIDTH_MAX); return 2; }
    /* A game whose "width" option starts at "auto" (its widescreen follows the window): with
     * no --width, the window opens at the display's proportion, which auto then fills. */
    for (size_t i = 0; !width && i < game->option_count; i++) {
        const nmd_option *o = &game->options[i];
        if (!strcmp(o->name, "width") && o->values && o->get && o->get() >= 0 && o->get() < o->count &&
            !strcmp(o->values[o->get()], "auto"))
            nmd_sdl_set_width(sdl, nmd_sdl_display_fit_width(sdl));
    }
    nmd_sdl_set_width(sdl, width);
    nmd_config cfg = { .video = video, .overseas = overseas, .host = nmd_sdl_host(sdl), .early_display = early,
                       .width = (unsigned)width };
    if (!nmd_init(&cfg, game, rom, rom_size)) return 2;
    if (pack_dir && !nmd_pack_load(pack_dir)) return 2;
    nmd_sdl_set_options(sdl, game->options, game->option_count);
    if (game->resume) {                                 /* savestates next to the ROM */
        char base[1024];
        snprintf(base, sizeof base, "%s", rom_path);
        char *dot = strrchr(base, '.'), *sep = strrchr(base, '/');
        if (dot && (!sep || dot > sep)) *dot = 0;
        nmd_sdl_set_savestates(sdl, base);
    }
    nmd_set_fatal_handler(fatal_handler);

    oracle_setup();
    for (int i = 0; i < nsyms; i++)
        if (!oracle_load_syms(syms[i])) { perror(syms[i]); return 2; }
    char lo[64], hi[64] = "";
    uint32_t start, end;
    if (sscanf(idle, "%63[^:]:%63s", lo, hi) != 2 || !oracle_resolve(lo, &start, NULL, NULL) ||
        !oracle_resolve(hi, &end, NULL, NULL)) {
        fprintf(stderr, "%s: bad --idle '%s' (START:END, labels or hex)\n", argv[0], idle);
        return 2;
    }
    oracle_set_idle(start, end);
    if (!native) oracle_install_hybrid(max_cycles);   /* --native: the engine alone */
    fprintf(stderr, "%s: %zu routine(s) in C, %s; region %s (%s, %s Hz); %s display\n",
            game->name, game->routine_count, native ? "the engine alone" : "the rest as original code", region, overseas ? "overseas" : "domestic",
            video == NMD_VIDEO_PAL ? "50" : "60", early ? "early" : "late (contract order)");

    while (!nmd_sdl_quit_requested(sdl) && !nmd_game_finished() && (!frames || nmd_frame_count() < frames))
        nmd_run_frames(1);
    nmd_shutdown();
    nmd_sdl_close(sdl);
    free(rom);
    return 0;
}
