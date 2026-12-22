/*
 * sdl_host.h - the desktop host (SDL2): a window with the engine's picture, keyboard and
 * game controllers as pad 1, frame pacing at the video rate, sound (SDL audio queue). Optional: built only when
 * SDL2 is found. Everything platform-specific stays here, outside the engine.
 *
 * Keys: arrows = D-pad, A / S / D = A / B / C, Z / X / C = X / Y / Z, Enter = Start,
 * Alt+Enter (Cmd+Enter on macOS) = fullscreen, P = pause, Tab (held) = fast forward,
 * Caps Lock on = HUD (frame rate, region and rate, VSync, display refresh; the frame rate is
 * always in the title), V = VSync on / off and F = frame delay on / off (both with the HUD on), M = mute, Esc = the menu
 * (savestates, video options, the game's options and mods, quit), F5 / F9 = save / load
 * the current savestate slot. X / Y / Z / Mode reach games once io.c has the 6-button protocol.
 * Controllers: D-pad or left stick, A / B / X = A / B / C, LB / Y / RB = X / Y / Z,
 * Back = Mode, Start.
 */
#ifndef NMD_SDL_HOST_H
#define NMD_SDL_HOST_H

#include <stdbool.h>

#include "nativemd/nativemd.h"

typedef struct nmd_sdl nmd_sdl;

/* Opens the window (scale: window size in multiples of 320x224). video sets the pacing:
 * 59.92 Hz NTSC, 49.70 Hz PAL; region is a label for the HUD ("us"). NULL on failure
 * (message on stderr). */
nmd_sdl *nmd_sdl_open(const char *title, const char *region, int scale, bool fullscreen, bool vsync,
                      nmd_video video);
/* A wide picture (nmd_config.width > 320): the window's width for it at the same scale. */
void     nmd_sdl_set_width(nmd_sdl *s, int width);
/* The picture width that fills the desktop display (320, or 336-416). */
int      nmd_sdl_display_fit_width(const nmd_sdl *s);
nmd_host nmd_sdl_host(nmd_sdl *s);        /* present_frame, poll_pad, time_us, push_audio */
/* The game's options (nmd_game.options), listed in the menu (Esc). */
void     nmd_sdl_set_options(nmd_sdl *s, const nmd_option *options, size_t count);
/* Savestates in the menu (and F5 / F9): slot N in the file BASE.N.nmsv (e.g. the ROM's path
 * without its extension: next to the ROM). Not called (or NULL): no savestate items. */
void     nmd_sdl_set_savestates(nmd_sdl *s, const char *base);
/* The game's place for a slot's caption (nmd_game.place); NULL: none. */
void     nmd_sdl_set_place(nmd_sdl *s, void (*place)(char *out, size_t size));
/* The place as the game draws it (nmd_game.place_image); NULL: the text. */
void     nmd_sdl_set_place_image(nmd_sdl *s, bool (*place_image)(uint32_t *argb, int max_w, int max_h, int *w, int *h, int *text_y, int *text_h));
/* The counters saved with each slot (nmd_game.counters); NULL: none. */
void     nmd_sdl_set_counters(nmd_sdl *s, int (*counters)(nmd_counter *out, int max));
/* The game's status image for the menu's top right (nmd_game.status_image); NULL: none. */
void     nmd_sdl_set_boxes(nmd_sdl *s, int (*boxes)(nmd_box *out, int max));   /* nmd_game.boxes */
void     nmd_sdl_set_two_players(nmd_sdl *s, bool (*two_players)(void));     /* nmd_game.two_players */
void     nmd_sdl_set_menu_allowed(nmd_sdl *s, bool (*menu_allowed)(void));   /* nmd_game.menu_allowed */
void     nmd_sdl_set_status_image(nmd_sdl *s, bool (*status_image)(uint32_t *argb, int max_w, int max_h, int *w, int *h));
/* The defaults of what the window was opened with (a value other than its default is yellow in the
 * menu); after nmd_sdl_set_options, which takes the values then in use for the defaults. */
void     nmd_sdl_set_window_defaults(nmd_sdl *s, int scale, bool fullscreen, bool vsync, bool early_display);
bool     nmd_sdl_quit_requested(const nmd_sdl *s);
/* Whether the menu was opened and closed since the last call (its options may have changed). */
bool     nmd_sdl_take_menu_closed(nmd_sdl *s);
/* Settings kept between runs: keys "scale", "fullscreen", "vsync", "frame-delay",
 * "statistics", "slot" (nmd_sdl_setting_key(0..), NULL past the last), values as integers. */
const char *nmd_sdl_setting_key(int i);
bool     nmd_sdl_get_setting(nmd_sdl *s, const char *key, char *value, size_t size);
bool     nmd_sdl_apply_setting(nmd_sdl *s, const char *key, const char *value);
void     nmd_sdl_close(nmd_sdl *s);

#endif
