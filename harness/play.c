/* play.c - play a game interactively (play.h). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "play.h"
#include "pack_load.h"
#include "oracle/oracle.h"
#include "sdl/sdl_host.h"
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

/*
 * The options file (docs/harness.md, "Playing"): ROM-without-extension.options, text lines
 * "option.NAME=VALUE LABEL" (the game's options) and "host.KEY=VALUE" (the window's settings,
 * nmd_sdl_setting_key), plus "host.early-display". Read at start, written at exit. What the
 * command line names wins: a --mod NAME[=...] (or --width, for "width") keeps that option as
 * given, --scale / --fullscreen / --no-vsync / --late-display those settings. A saved value
 * the game refuses now (e.g. a mod whose file was not given) is written back as it was, so a
 * run without it does not lose it.
 */
#define MAX_SAVED 64
static struct { char key[64], value[96]; } saved[MAX_SAVED];
static int nsaved;

static void options_read(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[200];
    while (nsaved < MAX_SAVED && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *eq = strchr(line, '=');
        if (!eq || line[0] == '#' || eq - line >= 64) continue;
        *eq = 0;
        memcpy(saved[nsaved].key, line, (size_t)(eq - line) + 1);   /* under 64, with its NUL */
        snprintf(saved[nsaved].value, sizeof saved[nsaved].value, "%s", eq + 1);
        nsaved++;
    }
    fclose(f);
}

static const char *saved_value(const char *key)
{
    for (int i = 0; i < nsaved; i++) if (!strcmp(saved[i].key, key)) return saved[i].value;
    return NULL;
}

/* --mod NAME or --mod NAME=... on the command line (and --width for "width"). */
static bool named_on_command_line(int argc, char **argv, const char *name)
{
    size_t n = strlen(name);
    for (int i = 1; i + 1 < argc; i++) {
        if (!strcmp(argv[i], "--width") && !strcmp(name, "width")) return true;
        if (!strcmp(argv[i], "--mod") && !strncmp(argv[i + 1], name, n) &&
            (argv[i + 1][n] == 0 || argv[i + 1][n] == '=')) return true;
    }
    return false;
}

static const char *const off_on[] = { "off", "on" };
static const char *value_label(const nmd_option *o, int v)
{
    const char *const *vals = o->values ? o->values : off_on;
    return v >= 0 && v < (o->count > 0 ? o->count : 2) ? vals[v] : NULL;
}

static int  kept[MAX_SAVED];                            /* options whose saved value was refused */
static int  kept_value[MAX_SAVED];

static void options_apply(int argc, char **argv, const nmd_game *game)
{
    for (size_t i = 0; i < game->option_count && i < MAX_SAVED; i++) {
        const nmd_option *o = &game->options[i];
        char key[80];
        snprintf(key, sizeof key, "option.%s", o->name);
        const char *v = saved_value(key);
        kept[i] = 0;
        if (!v || !o->set || !o->get || named_on_command_line(argc, argv, o->name)) continue;
        int want = -1;
        for (int k = 0; k < (o->count > 0 ? o->count : 2); k++)
            if (!strcmp(value_label(o, k), v)) want = k;
        if (want < 0) continue;
        o->set(want);
        if (o->get() != want) { kept[i] = 1; kept_value[i] = o->get(); }
    }
}

static void options_write(const char *path, const nmd_game *game, nmd_sdl *sdl)
{
    FILE *f = fopen(path, "w");
    if (!f) { fprintf(stderr, "nativemd: cannot write %s\n", path); return; }
    fprintf(f, "# nativemd: %s's options and the window's settings (written at exit)\n", game->name);
    for (size_t i = 0; i < game->option_count; i++) {
        const nmd_option *o = &game->options[i];
        if (!o->get) continue;
        char key[80];
        snprintf(key, sizeof key, "option.%s", o->name);
        const char *v = i < MAX_SAVED && kept[i] && o->get() == kept_value[i] ? saved_value(key)
                                                                              : value_label(o, o->get());
        if (v) fprintf(f, "%s=%s\n", key, v);
    }
    char value[32];
    for (int i = 0; nmd_sdl_setting_key(i); i++)
        if (nmd_sdl_get_setting(sdl, nmd_sdl_setting_key(i), value, sizeof value))
            fprintf(f, "host.%s=%s\n", nmd_sdl_setting_key(i), value);
    fprintf(f, "host.early-display=%d\n", nmd_get_early_display());
    fclose(f);
}

static void fatal_handler(const char *msg)
{
    fprintf(stderr, "nativemd: fatal: %s (frame %llu)\n", msg, (unsigned long long)nmd_frame_count());
    exit(3);
}

static const char *const *defaults;                     /* nmd_play_set_defaults */
void nmd_play_set_defaults(const char *const *settings) { defaults = settings; }
static const char *default_value(const char *key)
{
    size_t n = strlen(key);
    for (int i = 0; defaults && defaults[i]; i++)
        if (!strncmp(defaults[i], key, n) && defaults[i][n] == '=') return defaults[i] + n + 1;
    return NULL;
}

static int play(int argc, char **argv, const nmd_game *game, const char *default_idle)
{
    const char *pack_dir = NULL, *rom_path = NULL, *idle = default_idle, *syms[4], *line_wait = NULL;
    int nsyms = 0, scale = 3;
    bool fullscreen = false, vsync = true, overseas = true;
    nmd_video video = NMD_VIDEO_NTSC;
    const char *region = "us";
    uint64_t frames = 0, max_cycles = 0;
    bool native = false;
    bool scale_given = false, fullscreen_given = false, vsync_given = false, early_given = false;
    bool early = true;                                  /* early display: a frame less input lag */
    int width = 0;                                      /* --width: nmd_config.width */                                /* --native: no oracle, missing C is fatal */
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        if      (!strcmp(a, "--idle") && v)       { idle = v; i++; }
        else if (!strcmp(a, "--line-wait") && v)  { line_wait = v; i++; }
        else if (!strcmp(a, "--sym") && v)        {
            if (nsyms == 4) { fprintf(stderr, "more than 4 --sym\n"); return 2; }
            syms[nsyms++] = v; i++;
        }
        else if (!strcmp(a, "--scale") && v)      { scale = atoi(v); scale_given = true; i++; }
        else if (!strcmp(a, "--fullscreen"))      { fullscreen = true; fullscreen_given = true; }
        else if (!strcmp(a, "--windowed"))        { fullscreen = false; fullscreen_given = true; }
        else if (!strcmp(a, "--pal"))             region = "eu";
        else if (!strcmp(a, "--region") && v)     { region = v; i++; }
        else if (!strcmp(a, "--no-vsync"))        { vsync = false; vsync_given = true; }
        else if (!strcmp(a, "--frames") && v)     { frames = strtoull(v, NULL, 10); i++; }
        else if (!strcmp(a, "--max-cycles") && v) { max_cycles = strtoull(v, NULL, 10); i++; }
        else if (!strcmp(a, "--native"))         native = true;
        else if (!strcmp(a, "--late-display"))   { early = false; early_given = true; }   /* the contract's frame order */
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
        fprintf(stderr, "usage: %s ROM [--region jp|us|eu] [--pal] [--no-vsync] [--scale N] [--fullscreen|--windowed] "
                        "[--idle START:END] [--line-wait START:END] [--sym FILE] [--frames N] [--max-cycles N] [--native] [--late-display] [--width N] [--mod NAME[=VALUE]]...\n"
                        "  --region  jp (60 Hz, Japan), us (60 Hz, default), eu (50 Hz; --pal)\n"
                        "keys: arrows, A/S/D = A/B/C, Z/X/C = X/Y/Z, Enter = Start (two players: R/D/F/G, Q/A/Z, W/S/X, 1 and arrows, J/K/L, U/I/O, Enter), P = pause, "
                        "Tab = fast forward, Caps Lock = HUD (FPS, vsync, rate), V = vsync, F = frame delay (both with the HUD on), M = mute, Alt+Enter (Cmd+Enter) = fullscreen, "
                        "Esc = menu (savestates, video, mods, quit), F5 / F9 = save / load the current slot, H = collision boxes (games that report them)\n", argv[0]);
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

    char base[1024], options_path[1100];                /* ROM path without its extension */
    snprintf(base, sizeof base, "%s", rom_path);
    char *dot = strrchr(base, '.'), *sep = strrchr(base, '/');
    if (dot && (!sep || dot > sep)) *dot = 0;
    snprintf(options_path, sizeof options_path, "%s.options", base);
    options_read(options_path);
    const char *sv;
    if (!scale_given && (sv = default_value("scale"))) scale = atoi(sv);
    if (!fullscreen_given && (sv = default_value("fullscreen"))) fullscreen = atoi(sv) != 0;
    if (!vsync_given && (sv = default_value("vsync"))) vsync = atoi(sv) != 0;
    int def_scale = scale;
    bool def_fullscreen = fullscreen, def_vsync = vsync, def_early = early;
    if (!scale_given && (sv = saved_value("host.scale"))) scale = atoi(sv);
    if (!fullscreen_given && (sv = saved_value("host.fullscreen"))) fullscreen = atoi(sv) != 0;
    if (!vsync_given && (sv = saved_value("host.vsync"))) vsync = atoi(sv) != 0;
    if (!early_given && (sv = saved_value("host.early-display"))) early = atoi(sv) != 0;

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
    for (int i = 0; nmd_sdl_setting_key(i); i++) {      /* the game's defaults for the rest */
        const char *k = nmd_sdl_setting_key(i);
        if (!strcmp(k, "scale") || !strcmp(k, "fullscreen") || !strcmp(k, "vsync")) continue;
        if ((sv = default_value(k))) nmd_sdl_apply_setting(sdl, k, sv);
    }
    nmd_sdl_set_options(sdl, game->options, game->option_count);
    nmd_sdl_set_window_defaults(sdl, def_scale, def_fullscreen, def_vsync, def_early);
    if (game->resume) nmd_sdl_set_savestates(sdl, base);   /* savestates next to the ROM */
    nmd_sdl_set_place(sdl, game->place);
    nmd_sdl_set_place_image(sdl, game->place_image);
    nmd_sdl_set_counters(sdl, game->counters);
    nmd_sdl_set_status_image(sdl, game->status_image);
    nmd_sdl_set_two_players(sdl, game->two_players);
    nmd_sdl_set_menu_allowed(sdl, game->menu_allowed);
    nmd_sdl_set_boxes(sdl, game->boxes);
    for (int i = 0; nmd_sdl_setting_key(i); i++) {      /* the rest of the window's settings */
        const char *k = nmd_sdl_setting_key(i);
        char key[64];
        snprintf(key, sizeof key, "host.%s", k);
        if (!strcmp(k, "scale") || !strcmp(k, "fullscreen") || !strcmp(k, "vsync")) continue;
        if ((sv = saved_value(key))) nmd_sdl_apply_setting(sdl, k, sv);
    }
    options_apply(argc, argv, game);                    /* the game's saved options */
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
    if (line_wait) {                                    /* --line-wait START:END */
        char llo[64], lhi[64] = "";
        uint32_t ls, le;
        if (sscanf(line_wait, "%63[^:]:%63s", llo, lhi) != 2 || !oracle_resolve(llo, &ls, NULL, NULL) ||
            !oracle_resolve(lhi, &le, NULL, NULL)) {
            fprintf(stderr, "bad --line-wait '%s' (START:END, labels or hex)\n", line_wait);
            return 2;
        }
        oracle_set_line_wait(ls, le);
    }
    if (!native) oracle_install_hybrid(max_cycles);   /* --native: the engine alone */
    fprintf(stderr, "%s: %zu routine(s) in C, %s; region %s (%s, %s Hz); %s display\n",
            game->name, game->routine_count, native ? "the engine alone" : "the rest as original code", region, overseas ? "overseas" : "domestic",
            video == NMD_VIDEO_PAL ? "50" : "60", early ? "early" : "late (contract order)");

    while (!nmd_sdl_quit_requested(sdl) && !nmd_game_finished() && (!frames || nmd_frame_count() < frames)) {
        nmd_run_frames(1);
#ifdef __EMSCRIPTEN__                /* a page is closed without an exit: saved when the menu closes */
        if (nmd_sdl_take_menu_closed(sdl)) options_write(options_path, game, sdl);
#endif
    }
    options_write(options_path, game, sdl);
    nmd_shutdown();
    nmd_sdl_close(sdl);
    free(rom);
    return 0;
}

int nmd_play_main(int argc, char **argv, const nmd_game *game, const char *default_idle)
{
    int rc = play(argc, argv, game, default_idle);
#ifdef __EMSCRIPTEN__                /* main was suspended: its caller, the page, is long gone */
    emscripten_force_exit(rc);
#endif
    return rc;
}
