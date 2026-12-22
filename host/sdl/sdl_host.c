/*
 * sdl_host.c - the desktop host (sdl_host.h). The engine calls present_frame once per
 * frame: the picture goes to a streaming texture, then the host waits for the frame's
 * time slot (59.92 Hz NTSC, 49.70 Hz PAL; none while fast-forwarding), handling window
 * events. poll_pad reads the keyboard and the first game controller.
 *
 * VSync: with the display's refresh within 1.5 % of the game's rate, presenting with
 * VSync paces the game (no tearing, no drift beyond that 1.5 %); at other refresh rates
 * (144 Hz, 50 Hz...) VSync only avoids tearing and the clock keeps the game's own rate.
 * A display at a multiple of the game's rate (120, 180, 240 Hz: within 1.5 % of 2-4 times
 * it) is paced the same way, each frame presented on that many refreshes (vsync_every):
 * the clock against a 120 Hz VSync would make a frame wait a refresh more now and then.
 * A present that returns without waiting (macOS does not wait for a window that is hidden,
 * occluded or on another desktop) would let the game run as fast as it can: a frame that
 * comes well before the refresh period is held by the clock instead.
 * The frame rate reached and the most the machine could run (the engine's time per frame,
 * waits excluded) show in the title; with Caps Lock on, a HUD drawn at the window's
 * resolution (Inter, antialiased: hud_text.c) shows them with the region and
 * rate, VSync, the display's refresh, pause / fast forward. The capacity is printed at exit.
 *
 * Frame delay (VSync pacing only; F toggles, NMD_FRAME_DELAY=0 starts with it off): see
 * frame_delay(). The HUD's Delay row shows the wait and the refreshes missed. V and F act
 * only with the HUD on (Caps Lock), which then shows them, with their state, at the bottom.
 *
 * Sound: the engine's samples (48 kHz stereo) go to an SDL audio queue (the device's own
 * buffer: 256 samples, ~5 ms). The engine makes a frame's sound at once (16.7 ms), so the
 * queue must hold that and a margin: it aims at 20 ms to start with (NMD_AUDIO_MS in the
 * environment sets another start) and at 5 ms more each time it runs dry (up to 60), and
 * 5 ms less after 15 s without a gap (down to the start): each machine settles at the
 * lowest depth it keeps without gaps, and a burst of gaps (a hitch, the window moved to
 * another desktop) does not keep the latency up for good. The video pacing and the
 * sound card's clock differ slightly, so each frame's samples are stretched or squeezed by
 * up to 0.5 % (linear) toward that depth, which no one hears; a queue that ran dry is
 * refilled with that much silence, and one far too deep (after a hitch) skips a frame's
 * samples. Nothing is queued while paused or fast-forwarding; M mutes. The HUD shows the
 * queue's depth now, its lowest over the last half second (the margin before a gap) and the
 * depth aimed at, and the gaps so far (dry: the queue ran out, a cut in the sound;
 * dropped: a frame's samples skipped); the window title counts them, and they are printed
 * at exit.
 *
 * The menu, made to be used with a 3-button Mega Drive pad (A, B, C, Start): holding Start
 * (or Enter) half a second opens it (a shorter press reaches the game as Start when it is
 * let go), or, with Graphic options' "Menu button" set to "START", a press of Start opens it
 * (C on the main page closes it with a START for the game); Esc and a controller's Back open it
 * at once, anywhere. Start does not while the game says no (nmd_game.menu_allowed: Sonic 1's
 * SEGA logo, title screen and demos): it is then the game's. The game holds while it is open,
 * the picture dimmed behind it. The main page: Continue; the savestate slots, five boxes in
 * a row (Left / Right choose one, each showing when it was saved or "empty"; A loads it and
 * returns to the game, B saves to it; nmd_savestate_*, when the player gave where:
 * nmd_sdl_set_savestates); Graphic options; Mods; Quit game. A enters a page or does the
 * item; B (away from the slots) continues. A page (Graphic options: window size,
 * fullscreen, VSync, frame delay, early display, smoothing (nmd_set_smoothing), the
 * statistics panel, and the game's "Graphics" options, e.g. widescreen; Mods: the game's
 * other options, nmd_game.options, under their sections): Up / Down choose, Left / Right (or
 * A) change, at once (an option's note says when one waits, e.g. for the next level); B
 * goes back to the main page; C shows the selected option alone in a bar at the bottom
 * (the picture uncovered, redrawn after each change: nmd_render_again), where Up / Down
 * step through the page's options (past its first or last: the page again) and C or B
 * return to the page. Keyboard: the arrows, A / Enter / Space (A), S (B), D (C); Esc,
 * Backspace and a controller's Back go back as B does (in the bar, START runs the game
 * under it: then C changes the value and START pauses again), but never save (on the main page
 * they continue), and Start (Enter held) closes it. It opens again as it was left. Buttons held when
 * it closes reach the game only once released. F5 / F9 save to / load from the current
 * slot while playing, with a message on the picture for 2 s. H shows or hides the game's
 * collision boxes (nmd_game.boxes; also Graphic options' "Collision boxes").
 *
 * In a browser (Emscripten): a present waits for the page's next animation frame, which is the
 * display's refresh (measured at the start: SDL does not know it), so VSync paces the game as
 * above; a tab in the background gets none, and the game holds. Every wait is made of those, as
 * the page is frozen while the program does not give it back control. There is no frame delay
 * (timers there are too coarse) and the sound's queue is deeper. The window is the page's canvas.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include <SDL.h>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

#include "sdl_host.h"
#include "hud_text.h"

#define SAVE_SLOTS_MAX 4
#define THUMB_W 160                  /* a slot's picture: the console's 320 x 224, halved */
#define THUMB_H 112
struct nmd_sdl {
    SDL_Window         *window;
    SDL_Renderer       *renderer;
    SDL_Texture        *texture;
    SDL_GameController *pad[2];              /* the players' (NULL: none) */
    int                 tex_w, tex_h;    /* the picture at the console's size (logical) */
    int                 tx_w, tx_h;      /* the texture's (the picture as given: x a smoothing scale) */
    double              frame_s;     /* seconds per frame */
    uint64_t            next;        /* performance counter of the next frame */
    bool                quit, paused, fullscreen;
    bool                vsync, vsync_paces, fast_forward;
    int                 vsync_every;         /* refreshes per frame when VSync paces (1-4) */
    int                 display_hz;
    char                region[8];
    char                title[96];
    uint64_t            fps_t0;      /* frame rate measurement */
    unsigned            fps_frames;
    double              fps;
    uint64_t            resumed;     /* when the engine got control back (end of present) */
    uint64_t            work, work_total;   /* emulation + drawing time, no waits */
    uint64_t            frames_total;
    double              capacity;    /* frames per second the machine could run */
    hud_font           *font;        /* the HUD's text at its current size */
    SDL_AudioDeviceID   audio;       /* 0: no sound */
    unsigned            audio_rate;
    bool                muted;
    int16_t            *abuf;        /* a frame's samples after rate control */
    size_t              abuf_cap;
    bool                audio_live;  /* queueing since the last start (dry = a real gap) */
    unsigned            audio_dry, audio_dropped;
    double              audio_ms, audio_min_ms, audio_min_shown;   /* queue depth */
    double              audio_target_s;  /* depth aimed at: starts low, +5 ms at each gap */
    double              audio_base_s;    /* the starting depth (the lowest aimed at) */
    uint64_t            audio_calm_t;    /* the last gap or step down (performance counter) */
    unsigned            audio_device_samples;
    /* Frame delay (VSync pacing): wait after each refresh, then sample the pad and compute. */
    bool                fd_on;
    double              fd_margin_ms;        /* safety before the next refresh; grows on a miss */
    double              fd_delay_ms;         /* the last wait */
    double              fd_cost_ms[60];      /* engine work + upload per frame, recent */
    unsigned            fd_cost_i, fd_misses, fd_good;
    uint64_t            fd_vblank;           /* when the last present returned */
    uint64_t            fd_upload;           /* this frame's texture upload (counter ticks) */
    uint64_t            present_ticks;       /* the last SDL_RenderPresent's time (counter ticks) */
    bool                unwaited;            /* VSync pacing, but presents do not wait: the clock */
    unsigned            unwaited_streak;     /* frames in a row well inside the period */
    /* The menu. */
    bool                menu_open, suppress_pad;
    bool                suppress_pad2;       /* the second player's, the same */
    int                 hud_mode;            /* the menu's Statistics: 0 off, 1 compact, 2 full */
    bool                menu_bar;            /* the selected option alone, at the bottom */
    int                 menu_page;           /* 0 the main page, 1 graphic options, 2 mods */
    int                 menu_main_sel;       /* the main page's item, kept while in a page */
    uint64_t            start_t0;            /* Start / Enter held since (0: not held; ~0: it opened the menu) */
    int                 start_pulse;         /* frames left of a Start for the game (a tap, the menu's C) */
    bool                menu_start_tap;      /* the menu opens on Start itself (else Start held) */
    bool                start_was_down;      /* (menu_start_tap) Start down at the last poll */
    bool                redraw;              /* an option changed: the picture drawn again */
    int                 menu_sel;
    /* The menu's places for the mouse, as last drawn (menu_hit): the later ones on top. */
    struct { SDL_FRect at; int what, item; } hit[80];
    int                 hits;
    SDL_Cursor         *hand;                /* the pointer over what a click does something on */
    bool                hand_on;
    float               wheel;               /* turned, less than an item yet */
    const nmd_option   *options;             /* the game's (nmd_sdl_set_options) */
    int                 option_count;
    /* Savestates: files save_base.N.nmsv (nmd_sdl_set_savestates; empty: none). */
    char                save_base[1024];
    int                 save_slot;           /* 1-5 */
    char                save_msg[224];       /* the last save / load's outcome */
    uint64_t            save_msg_until;      /* while playing: shown until (performance counter) */
    void              (*place)(char *out, size_t size);   /* the game's place (nmd_sdl_set_place) */
    bool              (*place_image)(uint32_t *argb, int max_w, int max_h, int *w, int *h, int *text_y, int *text_h);
    SDL_Texture        *place_tex;           /* the place as the game draws it, read when the menu opens */
    int               (*counters)(nmd_counter *out, int max);   /* nmd_sdl_set_counters */
    SDL_Texture        *slot_icon[SAVE_SLOTS_MAX + 1][2];   /* each slot's counters: icon, value */
    int                 slot_icon_w[SAVE_SLOTS_MAX + 1][2], slot_icon_h[SAVE_SLOTS_MAX + 1][2];
    int                 slot_value[SAVE_SLOTS_MAX + 1][2], slot_counters[SAVE_SLOTS_MAX + 1];
    bool                slot_used[SAVE_SLOTS_MAX + 1];   /* a save there (with or without its .thumb) */
    int                 place_w, place_h, place_text_y, place_text_h;
    SDL_Texture        *slot_tex[SAVE_SLOTS_MAX + 1];      /* each slot's picture (its .thumb), or NULL */
    char                slot_name[SAVE_SLOTS_MAX + 1][64];  /* each slot's place, "" if none */
    bool                slots_read;          /* slot_tex / slot_name read since the menu opened */
    SDL_Texture        *blur_tex;            /* the picture behind the menu, small and blurred */
    int                 blur_w, blur_h;
    uint64_t            close_t0;            /* when the menu closed: the overlay fades out */
    float               blur_dim;            /* the black over it (0..1): more for a bright picture */
    hud_font           *font_small;          /* the hints, the notes' small text */
    hud_font           *font_count;          /* the slots' counters: digits as tall as the icons */
    hud_font           *font_live;           /* the game's lives at the top right (no status image) */
    bool              (*status_image)(uint32_t *argb, int max_w, int max_h, int *w, int *h);
    bool              (*menu_allowed)(void);   /* Start opens the menu now, else it is the game's (NULL: always) */
    bool              (*two_players)(void);    /* two play now (NULL: never) */
    int               (*boxes)(nmd_box *out, int max);   /* the game's collision boxes (NULL: none) */
    bool                show_boxes;          /* the collision boxes drawn on the picture (H) */
    int                 confirm;             /* a slot's load ('l') or save ('s') waiting for A; 0 none */
    bool                bar_live;            /* the bar shown while the game runs (START in the bar) */
    SDL_Texture        *status_tex;          /* the game's status as it draws it, read when the menu opens */
    int                 status_w, status_h;
    SDL_Texture        *even_tex;            /* copy_even's */
    int                 even_w, even_h;
    SDL_Texture        *live_icon;
    int                 live_w, live_h;
    uint64_t            menu_t0;             /* the menu (or its page) shown since: its animation */
    uint64_t            open_t0;             /* the menu opened since: the overlay, the title and the status
                                              * come in once (not again with a page) */
    uint64_t            bar_t0;              /* the reduced bar shown or left since (0: never) */
    float               scroll_target, scroll_cur;   /* a page's rows scrolled by (pixels) */
    char                shot_path[512];      /* NMD_MENU_SHOT: the menu's picture to save (development) */
    double              shot_age;            /* ... at this age of the menu */
    /* Defaults (as the game was started, before the saved options): a value other than its
     * default is shown in yellow. */
    int                 def_scale, def_smoothing, def_hud;
    bool                def_fullscreen, def_vsync, def_fd, def_early, def_menu_start;
    int                 opt_def[64];
    bool                menu_was_open;       /* since the last nmd_sdl_take_menu_closed */
#ifdef __EMSCRIPTEN__
    double              web_period;          /* seconds between animation frames, as measured */
    uint64_t            web_refresh;         /* the last one waited for (performance counter) */
    bool                web_skipped;         /* the last present did not wait */
#endif
};

#define AUDIO_RATE     48000
#ifndef __EMSCRIPTEN__
#define AUDIO_DEPTH_S  0.02          /* queue depth aimed at, to start with (NMD_AUDIO_MS) */
#define AUDIO_DEPTH_STEP_S 0.005     /* added at each gap (the queue ran dry) */
#define AUDIO_DEPTH_MAX_S  0.06
#define AUDIO_DEVICE_SAMPLES 256     /* the device's buffer (~5 ms at 48 kHz) */
#else                                /* a browser: the sound's callback waits for the game's code */
#define AUDIO_DEPTH_S  0.05
#define AUDIO_DEPTH_STEP_S 0.005
#define AUDIO_DEPTH_MAX_S  0.1
#define AUDIO_DEVICE_SAMPLES 1024
#endif
#define AUDIO_CALM_S   15.0          /* this long without a gap: the depth 5 ms lower */
#define AUDIO_MAX_ADJ  0.005         /* most a frame's samples are stretched or squeezed */

/* The HUD is on while Caps Lock is; V and F (VSync, frame delay) act only then. */
static bool caps_on(void) { return (SDL_GetModState() & KMOD_CAPS) != 0; }
static nmd_sdl *the_host;                              /* the menu's "statistics" switch */
static bool hud_on(void) { return caps_on() || (the_host && the_host->hud_mode); }

/* ---- The HUD (Caps Lock on): Inter text drawn at the window's resolution over the picture -- */
/* The compact HUD (Statistics "compact"): one line at the top right, the frame rate, the
 * most the machine could run, the audio queue's depth and its gaps. */
static void draw_hud_compact(nmd_sdl *s)
{
    char seg[4][2][32];
    int n = 0;
#define SEG(label, ...) do { snprintf(seg[n][0], 32, "%s", label); snprintf(seg[n][1], 32, __VA_ARGS__); n++; } while (0)
    SEG("FPS", "%.1f", s->fps);
    if (s->capacity > 0) SEG("Max", "%.0f", s->capacity);
    if (s->audio && !s->muted) {
        SEG("Audio", "%.0f ms", s->audio_ms);
        if (s->audio_dry + s->audio_dropped) SEG("Gaps", "%u", s->audio_dry + s->audio_dropped);
    }
#undef SEG
    SDL_Renderer *r = s->renderer;
    SDL_RenderSetLogicalSize(r, 0, 0);                  /* window pixels from here */
    int ow, oh;
    SDL_GetRendererOutputSize(r, &ow, &oh);
    int px = oh / 48 > 11 ? oh / 48 : 11;
    s->font = hud_font_get(r, s->font, px);
    if (s->font) {
        float pad = (float)px * 0.5f, gap = (float)px * 0.35f, sep = (float)px * 1.0f, lh = hud_line_height(s->font);
        /* Each value as wide as its widest text, so the line keeps its size. */
        static const char *const widest[] = { "000.0", "0000", "000 ms", "000" };
        float w = 0, vw[4];
        for (int i = 0; i < n; i++) {
            vw[i] = hud_text_width(s->font, widest[i]);
            float b = hud_text_width(s->font, seg[i][1]);
            if (b > vw[i]) vw[i] = b;
            w += hud_text_width(s->font, seg[i][0]) + gap + vw[i] + (i ? sep : 0);
        }
        SDL_FRect panel = { (float)ow - w - 3 * pad, pad, w + 2 * pad, lh + pad };
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(r, 10, 12, 20, 180);
        SDL_RenderFillRectF(r, &panel);
        float x = panel.x + pad, y = panel.y + pad * 0.5f;
        for (int i = 0; i < n; i++) {
            if (i) x += sep;
            SDL_SetRenderDrawColor(r, 160, 170, 190, 255);                 /* label */
            hud_text_draw(r, s->font, x, y, seg[i][0]);
            x += hud_text_width(s->font, seg[i][0]) + gap;
            if (i == 0) SDL_SetRenderDrawColor(r, 255, 230, 90, 255);     /* the frame rate */
            else SDL_SetRenderDrawColor(r, 245, 245, 250, 255);
            hud_text_draw(r, s->font, x, y, seg[i][1]);
            x += vw[i];
        }
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
    }
    SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
    SDL_RenderSetLogicalSize(r, s->tex_w > 320 ? s->tex_w : 320, s->tex_h);
}

static void draw_hud(nmd_sdl *s)
{
    if (!caps_on() && s->hud_mode == 1) { draw_hud_compact(s); return; }   /* Caps Lock: always the full one */
    char rows[10][2][40];
    int n = 0;
    double rate = 1.0 / s->frame_s;
#define ROW(label, ...) do { snprintf(rows[n][0], 40, "%s", label); snprintf(rows[n][1], 40, __VA_ARGS__); n++; } while (0)
    ROW("FPS", "%.1f / %.2f", s->fps, rate);
    if (s->capacity > 0) ROW("Max", "%.0f fps (%.1fx)", s->capacity, s->capacity / rate);
    ROW("Region", "%s, %s Hz", s->region, rate < 55 ? "50" : "60");
    if (s->vsync_paces && s->vsync_every > 1) ROW("VSync", "on (1 frame / %d refreshes)", s->vsync_every);
    else ROW("VSync", "%s", !s->vsync ? "off" : s->vsync_paces ? "on" : "on (clock paces)");
    ROW("Display", "%d Hz", s->display_hz);
    if (!s->vsync_paces) ROW("Delay", "%s", s->fd_on ? "on, idle (needs VSync pacing)" : "off");
    else if (s->fd_on) ROW("Delay", "%.1f ms, %u missed", s->fd_delay_ms, s->fd_misses);
    else ROW("Delay", "off, %u missed", s->fd_misses);
    if (s->audio && !s->muted) {
        if (s->audio_min_shown < 1e8)
            ROW("Audio", "%.0f ms (min %.0f) / %.0f", s->audio_ms, s->audio_min_shown, s->audio_target_s * 1000);
        else ROW("Audio", "%.0f ms / %.0f", s->audio_ms, s->audio_target_s * 1000);
        ROW("Gaps", "%u dry, %u dropped", s->audio_dry, s->audio_dropped);
    } else ROW("Audio", "%s", s->audio ? "muted" : "none");
    ROW("", "%s", s->paused ? "Paused" : s->fast_forward ? "Fast forward" : "");   /* always a row */
#undef ROW
    /* A fixed size: the widest text each column can show (so the panel does not change
     * size with its content). */
    static const char *const label_widest[] = { "Display", "Region", "VSync" };
    static const char *const value_widest[] = { "000.0 / 00.00", "0000 fps (00.0x)", "Europe, 00 Hz",
                                                "on (clock paces)", "000 Hz", "Fast forward",
                                                "000 ms (min 000) / 00", "000 dry, 000 dropped",
                                                "00.0 ms, 000 missed", "on, idle (needs VSync pacing)" };

    SDL_Renderer *r = s->renderer;
    SDL_RenderSetLogicalSize(r, 0, 0);                  /* window pixels from here */
    int ow, oh;
    SDL_GetRendererOutputSize(r, &ow, &oh);
    int px = oh / 36 > 12 ? oh / 36 : 12;
    s->font = hud_font_get(r, s->font, px);
    if (s->font) {
        float lw = 0, vw = 0, gap = (float)px * 0.8f, pad = (float)px * 0.7f, lh = hud_line_height(s->font);
        for (size_t i = 0; i < sizeof label_widest / sizeof *label_widest; i++) {
            float a = hud_text_width(s->font, label_widest[i]);
            if (a > lw) lw = a;
        }
        for (size_t i = 0; i < sizeof value_widest / sizeof *value_widest; i++) {
            float b = hud_text_width(s->font, value_widest[i]);
            if (b > vw) vw = b;
        }
        for (int i = 0; i < n; i++) {                   /* (a value wider than its template) */
            float b = hud_text_width(s->font, rows[i][1]);
            if (b > vw) vw = b;
        }
        float w = lw + gap + vw + 2 * pad, h = (float)n * lh + 2 * pad - lh * 0.15f;
        SDL_FRect panel = { (float)ow - w - pad, pad, w, h };
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(r, 10, 12, 20, 180);
        SDL_RenderFillRectF(r, &panel);
        for (int i = 0; i < n; i++) {
            float y = panel.y + pad + (float)i * lh;
            SDL_SetRenderDrawColor(r, 160, 170, 190, 255);                 /* labels */
            hud_text_draw(r, s->font, panel.x + pad, y, rows[i][0]);
            if (i == 0) SDL_SetRenderDrawColor(r, 255, 230, 90, 255);     /* the frame rate */
            else SDL_SetRenderDrawColor(r, 245, 245, 250, 255);
            hud_text_draw(r, s->font, panel.x + pad + lw + gap, y, rows[i][1]);
        }
        /* The legend, at the bottom: the keys that act only with the HUD on, and their state. */
        char legend[2][64];
        snprintf(legend[0], sizeof legend[0], "V  VSync: %s", s->vsync ? "on" : "off");
        snprintf(legend[1], sizeof legend[1], "F  Frame delay: %s", !s->fd_on ? "off" :
                 s->vsync_paces ? "on" : "on, idle (needs VSync pacing)");
        float sep = (float)px * 1.6f, tw = 0;
        for (int i = 0; i < 2; i++) tw += hud_text_width(s->font, legend[i]);
        tw += sep;
        SDL_FRect bar = { ((float)ow - tw) / 2 - pad, (float)oh - lh - 3 * pad, tw + 2 * pad, lh + pad };
        SDL_SetRenderDrawColor(r, 10, 12, 20, 180);
        SDL_RenderFillRectF(r, &bar);
        float x = bar.x + pad;
        for (int i = 0; i < 2; i++) {
            SDL_SetRenderDrawColor(r, 255, 230, 90, 255);                  /* the key */
            hud_text_draw(r, s->font, x, bar.y + pad * 0.5f, legend[i][0] == 'V' ? "V" : "F");
            SDL_SetRenderDrawColor(r, 245, 245, 250, 255);
            hud_text_draw(r, s->font, x + hud_text_width(s->font, "V  "), bar.y + pad * 0.5f, legend[i] + 3);
            x += hud_text_width(s->font, legend[i]) + sep;
        }
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
    }
    SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
    SDL_RenderSetLogicalSize(r, s->tex_w > 320 ? s->tex_w : 320, s->tex_h);
}

static void measure_fps(nmd_sdl *s)
{
    uint64_t now = SDL_GetPerformanceCounter(), freq = SDL_GetPerformanceFrequency();
    if (!s->fps_t0) s->fps_t0 = now;
    s->fps_frames++;
    if (now - s->fps_t0 >= freq / 2) {                  /* twice a second */
        s->fps = s->fps_frames * (double)freq / (double)(now - s->fps_t0);
        s->capacity = s->work ? s->fps_frames * (double)freq / (double)s->work : 0;
        s->fps_t0 = now;
        s->fps_frames = 0;
        s->work = 0;
        s->audio_min_shown = s->audio_min_ms;           /* the queue's lowest over that time */
        s->audio_min_ms = 1e9;
        char t[200], gaps[48] = "";
        if (s->audio_dry || s->audio_dropped)
            snprintf(gaps, sizeof gaps, ", audio gaps %u", s->audio_dry + s->audio_dropped);
        snprintf(t, sizeof t, "%s - %.1f fps (max %.0f)%s%s", s->title, s->fps, s->capacity,
                 s->vsync ? " vsync" : "", gaps);
        SDL_SetWindowTitle(s->window, t);
    }
}

#ifdef __EMSCRIPTEN__
/* The page's next animation frame; its time in ms. */
EM_ASYNC_JS(double, web_animation_frame, (void), { return await new Promise(r => requestAnimationFrame(r)); });

/* The refresh period: the mean of the intervals near their median, without the hitches of a
 * page that has just started (some browsers round the times to whole ms: the mean, then). */
static int by_value(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}
static void web_measure_refresh(nmd_sdl *s)
{
    enum { FRAMES = 31 };
    double dt[FRAMES], sum = 0, last = web_animation_frame();
    int n = 0;
    for (int i = 0; i < FRAMES; i++) {
        double t = web_animation_frame();
        dt[i] = t - last;
        last = t;
    }
    qsort(dt, FRAMES, sizeof *dt, by_value);
    for (int i = 0; i < FRAMES; i++)
        if (fabs(dt[i] - dt[FRAMES / 2]) <= dt[FRAMES / 2] * 0.2) { sum += dt[i]; n++; }
    s->web_period = n && sum > 0 ? sum / n / 1000.0 : 1.0 / 60;
}
#endif

static void set_vsync(nmd_sdl *s, bool on)
{
#ifdef __EMSCRIPTEN__
    (void)s; (void)on;                                  /* show() waits */
#else
    SDL_RenderSetVSync(s->renderer, on ? 1 : 0);
#endif
}

static int display_refresh(const nmd_sdl *s)
{
#ifdef __EMSCRIPTEN__
    return (int)lround(1.0 / s->web_period);
#else
    SDL_DisplayMode m;
    return SDL_GetCurrentDisplayMode(SDL_GetWindowDisplayIndex(s->window), &m) == 0 ? m.refresh_rate : 0;
#endif
}

/* The picture drawn goes to the display. */
static void show(nmd_sdl *s)
{
    SDL_RenderPresent(s->renderer);
#ifdef __EMSCRIPTEN__
    /* Wait for the refresh, but when fast-forwarding (as many frames as fit in one) or, paced
     * by the clock, more than a frame late (a display slower than the game): never twice. */
    uint64_t now = SDL_GetPerformanceCounter(), freq = SDL_GetPerformanceFrequency();
    bool skip = s->fast_forward ? now - s->web_refresh < (uint64_t)(0.012 * (double)freq)
                                : !s->web_skipped && !s->vsync_paces && s->next &&
                                  now > s->next + (uint64_t)(0.75 * s->frame_s * (double)freq);
    s->web_skipped = skip;
    if (skip) return;
    web_animation_frame();
    s->web_refresh = SDL_GetPerformanceCounter();
#endif
}

/* Wait until a time (performance counter); the time now. In a browser, to the refresh nearest
 * to it: at least one present has given the page control in every frame. */
static uint64_t hold_until(const nmd_sdl *s, uint64_t until)
{
    uint64_t now, freq = SDL_GetPerformanceFrequency();
#ifdef __EMSCRIPTEN__
    uint64_t half = (uint64_t)(s->web_period / 2 * (double)freq);
    while ((now = SDL_GetPerformanceCounter()) + half < until) web_animation_frame();
#else
    (void)s;
    while ((now = SDL_GetPerformanceCounter()) < until) {
        uint64_t left_ms = (until - now) * 1000 / freq;
        if (left_ms > 2) SDL_Delay((uint32_t)(left_ms - 1));
    }
#endif
    return now;
}

/* Whether VSync can pace the game: the display's refresh close to the game's rate. */
static void update_vsync(nmd_sdl *s)
{
    set_vsync(s, s->vsync);
    int hz = display_refresh(s);
    double rate = 1.0 / s->frame_s;
    s->vsync_paces = false;
    s->vsync_every = 1;
    for (int k = 1; k <= 4 && s->vsync && hz > 0; k++)
        if (fabs(hz - k * rate) / (k * rate) < 0.015) { s->vsync_paces = true; s->vsync_every = k; break; }
    s->display_hz = hz;
    s->unwaited = false;
    s->unwaited_streak = 0;
    fprintf(stderr, "nativemd: vsync %s (display %d Hz, game %.2f Hz%s", s->vsync ? "on" : "off", hz, rate,
            s->vsync_paces ? ": vsync paces the game" : s->vsync ? ": the clock paces the game" : "");
    if (s->vsync_paces && s->vsync_every > 1) fprintf(stderr, ", each frame on %d refreshes", s->vsync_every);
    fprintf(stderr, ")\n");
}

static void toggle_fullscreen(nmd_sdl *s)
{
    s->fullscreen = !s->fullscreen;
    SDL_SetWindowFullscreen(s->window, s->fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
}

/* The controllers, as they come: the first is player 1's, the next one player 2's. */
static void open_pads(nmd_sdl *s)
{
    for (int i = 0; i < SDL_NumJoysticks(); i++) {
        if (!SDL_IsGameController(i)) continue;
        SDL_GameController *c = SDL_GameControllerFromInstanceID(SDL_JoystickGetDeviceInstanceID(i));
        if (c && (c == s->pad[0] || c == s->pad[1])) continue;
        int p = !s->pad[0] ? 0 : !s->pad[1] ? 1 : -1;
        if (p < 0) return;
        if ((s->pad[p] = SDL_GameControllerOpen(i)))
            fprintf(stderr, "nativemd: controller, player %d: %s\n", p + 1, SDL_GameControllerName(s->pad[p]));
    }
}

/* Two play now (nmd_game.two_players): the keyboard is shared, its keys not the host's. */
static bool two_players(const nmd_sdl *s) { return s->two_players && s->two_players(); }

/* ---- The menu ------------------------------------------------------------------------ */
enum { M_CONTINUE, M_SCALE, M_FULLSCREEN, M_VSYNC, M_DELAY, M_EARLY, M_STATS, M_OPTION, M_QUIT, M_HEADER,
       M_SLOTS, M_SMOOTH, M_GRAPHICS, M_MODS, M_MENUKEY, M_BOXES };
#define SAVE_SLOTS 4
typedef struct { int kind, option; const char *text; } menu_item;

static const char *option_section(const nmd_option *o) { return o->section ? o->section : "Game"; }

/* The items of the page open: the main page (Continue, the slots, the two pages, Quit),
 * Graphic options (the host's video settings and the game's "Graphics" options) or Mods
 * (the game's other options, a header for each section when there are several). Headers are
 * not selectable. */
static int menu_items(const nmd_sdl *s, menu_item *it)
{
    int n = 0;
    if (s->menu_page == 0) {
        it[n++] = (menu_item){ M_CONTINUE, -1, NULL };
        if (s->save_base[0]) it[n++] = (menu_item){ M_SLOTS, -1, NULL };
        it[n++] = (menu_item){ M_GRAPHICS, -1, NULL };
        it[n++] = (menu_item){ M_MODS, -1, NULL };
        it[n++] = (menu_item){ M_QUIT, -1, NULL };
        return n;
    }
    if (s->menu_page == 1) {
#ifdef __EMSCRIPTEN__                /* the page has the window's size, and its refresh paces */
        static const int video[] = { M_FULLSCREEN, M_EARLY, M_SMOOTH, M_STATS, M_MENUKEY };
#else
        static const int video[] = { M_SCALE, M_FULLSCREEN, M_VSYNC, M_DELAY, M_EARLY, M_SMOOTH, M_STATS, M_MENUKEY };
#endif
        for (size_t i = 0; i < sizeof video / sizeof *video; i++) it[n++] = (menu_item){ video[i], -1, NULL };
        if (s->boxes) it[n++] = (menu_item){ M_BOXES, -1, NULL };   /* the game reports them */
        for (int i = 0; i < s->option_count; i++)
            if (!strcmp(option_section(&s->options[i]), "Graphics")) it[n++] = (menu_item){ M_OPTION, i, NULL };
        return n;
    }
    int sections = 0;
    for (int i = 0; i < s->option_count; i++) {
        const char *sec = option_section(&s->options[i]);
        bool first = strcmp(sec, "Graphics") != 0;
        for (int j = 0; j < i && first; j++) if (!strcmp(option_section(&s->options[j]), sec)) first = false;
        sections += first;
    }
    for (int i = 0; i < s->option_count; i++) {
        const char *sec = option_section(&s->options[i]);
        bool first = strcmp(sec, "Graphics") != 0;
        for (int j = 0; j < i && first; j++) if (!strcmp(option_section(&s->options[j]), sec)) first = false;
        if (!first) continue;
        if (sections > 1) it[n++] = (menu_item){ M_HEADER, -1, sec };
        for (int j = i; j < s->option_count && n < 94; j++)
            if (!strcmp(option_section(&s->options[j]), sec)) it[n++] = (menu_item){ M_OPTION, j, NULL };
    }
    return n;
}

static int window_scale(const nmd_sdl *s)
{
    int w, h;
    SDL_GetWindowSize(s->window, &w, &h);
    int k = (h + 112) / 224;
    return k < 1 ? 1 : k > 8 ? 8 : k;
}

static void set_window_scale(nmd_sdl *s, int k)
{
    if (s->fullscreen) return;
    int lw = s->tex_w > 320 ? s->tex_w : 320;
    SDL_SetWindowSize(s->window, lw * k, 224 * k);
    SDL_SetWindowPosition(s->window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
}

static const char *const off_on[] = { "off", "on" };

/* ---- Savestates ------------------------------------------------------------------------ */

static void slot_path(const nmd_sdl *s, int slot, char *path, size_t size)
{
    snprintf(path, size, "%s.%d.nmsv", s->save_base, slot);
}

static void say(nmd_sdl *s, const char *msg)
{
    snprintf(s->save_msg, sizeof s->save_msg, "%s", msg);
    s->save_msg_until = SDL_GetPerformanceCounter() + 2 * SDL_GetPerformanceFrequency();
}

/*
 * A slot's picture and place, in BASE.N.thumb next to its .nmsv: "NMTH", width and height
 * (16 bits each, big-endian), the place's length (a byte) and text, then RGB pixels. The
 * picture is the console's 320 x 224 (a wide picture's middle; any smoothing averaged
 * away), halved.
 */
static void thumb_path(const nmd_sdl *s, int slot, char *path, size_t size)
{
    snprintf(path, size, "%s.%d.thumb", s->save_base, slot);
}

static void thumb_write(nmd_sdl *s, int slot)
{
    int w, h;
    const uint32_t *fb = nmd_framebuffer(&w, &h);
    unsigned stride = nmd_framebuffer_stride();
    int vw, vh;
    nmd_framebuffer_view(&vw, &vh);
    if (!fb || w <= 0 || h <= 0) return;
    int cw = vw > 320 && vw <= (int)NMD_WIDTH_MAX ? 320 * (w / vw) : w, x0 = (w - cw) / 2;   /* the middle 320 of a wide one */
    char path[1100], name[64] = "";
    if (s->place) s->place(name, sizeof name);
    thumb_path(s, slot, path, sizeof path);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    size_t nl = strlen(name);
    uint8_t head[9] = { 'N', 'M', 'T', 'H', THUMB_W >> 8, THUMB_W & 255, THUMB_H >> 8, THUMB_H & 255, (uint8_t)nl };
    fwrite(head, 1, sizeof head, f);
    fwrite(name, 1, nl, f);
    static uint8_t px[THUMB_W * THUMB_H * 3];
    for (int ty = 0; ty < THUMB_H; ty++)
        for (int tx = 0; tx < THUMB_W; tx++) {
            int sx0 = x0 + tx * cw / THUMB_W, sx1 = x0 + (tx + 1) * cw / THUMB_W;
            int sy0 = ty * h / THUMB_H, sy1 = (ty + 1) * h / THUMB_H;
            unsigned sum[3] = { 0, 0, 0 }, n = 0;
            for (int y = sy0; y < sy1; y++)
                for (int x = sx0; x < sx1; x++) {
                    uint32_t c = fb[(size_t)y * stride + (unsigned)x];
                    sum[0] += c >> 16 & 255; sum[1] += c >> 8 & 255; sum[2] += c & 255; n++;
                }
            uint8_t *o = &px[(ty * THUMB_W + tx) * 3];
            for (int c = 0; c < 3; c++) o[c] = (uint8_t)(n ? sum[c] / n : 0);
        }
    fwrite(px, 1, sizeof px, f);
    /* then the counters (nmd_game.counters): their number, each: width, height, the value
     * (16 bits), the icon's ARGB pixels */
    static nmd_counter c[2];
    int nc = s->counters ? s->counters(c, 2) : 0;
    fputc(nc, f);
    for (int i = 0; i < nc; i++) {
        uint8_t h4[4] = { (uint8_t)c[i].w, (uint8_t)c[i].h, (uint8_t)(c[i].value >> 8), (uint8_t)c[i].value };
        fwrite(h4, 1, 4, f);
        for (int j = 0; j < c[i].w * c[i].h; j++) {
            uint32_t v = c[i].icon[j];
            uint8_t q[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
            fwrite(q, 1, 4, f);
        }
    }
    fclose(f);
}

/* Each slot's picture and place, for the menu (again after a save). */
static void slots_read(nmd_sdl *s)
{
    if (s->slots_read || !s->save_base[0]) return;
    s->slots_read = true;
    for (int k = 1; k <= SAVE_SLOTS_MAX; k++) {
        if (s->slot_tex[k]) { SDL_DestroyTexture(s->slot_tex[k]); s->slot_tex[k] = NULL; }
        for (int i = 0; i < 2; i++)
            if (s->slot_icon[k][i]) { SDL_DestroyTexture(s->slot_icon[k][i]); s->slot_icon[k][i] = NULL; }
        s->slot_counters[k] = 0;
        s->slot_used[k] = false;
        s->slot_name[k][0] = 0;
        char path[1100], save[1100];
        struct stat st;
        slot_path(s, k, save, sizeof save);
        if (stat(save, &st) != 0) continue;             /* an empty slot (a stale .thumb ignored) */
        s->slot_used[k] = true;
        thumb_path(s, k, path, sizeof path);
        FILE *f = fopen(path, "rb");
        if (!f) continue;
        uint8_t head[9];
        if (fread(head, 1, 9, f) == 9 && !memcmp(head, "NMTH", 4)) {
            int w = head[4] << 8 | head[5], h = head[6] << 8 | head[7], nl = head[8];
            char name[256];
            if ((int)fread(name, 1, (size_t)nl, f) == nl) {
                name[nl] = 0;
                snprintf(s->slot_name[k], sizeof s->slot_name[k], "%.63s", name);
            }
            if (w > 0 && h > 0 && w <= 640 && h <= 480) {
                uint8_t *rgb = malloc((size_t)w * h * 3);
                if (rgb && fread(rgb, 1, (size_t)w * h * 3, f) == (size_t)w * h * 3) {
                    s->slot_tex[k] = SDL_CreateTexture(s->renderer, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STATIC, w, h);
                    if (s->slot_tex[k]) SDL_UpdateTexture(s->slot_tex[k], NULL, rgb, w * 3);
                }
                free(rgb);
                int nc = fgetc(f);                      /* the counters (absent in older files) */
                for (int i = 0; i < nc && i < 2; i++) {
                    uint8_t h4[4];
                    static uint32_t icon[16 * 24];
                    if (fread(h4, 1, 4, f) != 4 || h4[0] > 16 || h4[1] > 24) break;
                    int iw = h4[0], ih = h4[1];
                    bool ok = true;
                    for (int j = 0; j < iw * ih && ok; j++) {
                        uint8_t q[4];
                        if (fread(q, 1, 4, f) != 4) ok = false;
                        else icon[j] = (uint32_t)q[0] << 24 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 8 | q[3];
                    }
                    if (!ok) break;
                    s->slot_icon[k][i] = SDL_CreateTexture(s->renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, iw, ih);
                    if (s->slot_icon[k][i]) {
                        SDL_UpdateTexture(s->slot_icon[k][i], NULL, icon, iw * 4);
                        SDL_SetTextureBlendMode(s->slot_icon[k][i], SDL_BLENDMODE_BLEND);
                    }
                    s->slot_icon_w[k][i] = iw;
                    s->slot_icon_h[k][i] = ih;
                    s->slot_value[k][i] = h4[2] << 8 | h4[3];
                    s->slot_counters[k] = i + 1;
                }
            }
        }
        fclose(f);
    }
}

/* Between frames (the menu, F5 / F9): true if it worked. */
static bool savestate(nmd_sdl *s, bool load)
{
    char path[1100], msg[160], text[200];
    slot_path(s, s->save_slot, path, sizeof path);
    struct stat st;
    if (load && stat(path, &st) != 0) {
        snprintf(text, sizeof text, "Slot %d is empty", s->save_slot);
        say(s, text);
        return false;
    }
    bool ok = load ? nmd_savestate_load(path, msg, sizeof msg) : nmd_savestate_save(path, msg, sizeof msg);
    if (ok && !load) { thumb_write(s, s->save_slot); s->slots_read = false; }   /* its picture and place */
    if (ok) snprintf(text, sizeof text, "%s slot %d", load ? "Loaded" : "Saved to", s->save_slot);
    else snprintf(text, sizeof text, "Cannot %s: %s", load ? "load" : "save", msg);
    say(s, text);
    if (ok && load) {
        s->redraw = true;                               /* paused (P): the loaded picture */
        if (s->audio) SDL_ClearQueuedAudio(s->audio);
    }
    return ok;
}

/* An item's label and value text; returns the value count (0: an action). */
static int menu_text(const nmd_sdl *s, menu_item m, const char **label, char *value, size_t vsize)
{
    switch (m.kind) {
    case M_HEADER:     *label = m.text; value[0] = 0; return 0;
    case M_CONTINUE:   *label = "Continue"; value[0] = 0; return 0;
    case M_QUIT:       *label = "Quit game"; value[0] = 0; return 0;
    case M_GRAPHICS:   *label = "Graphic options"; value[0] = 0; return 0;
    case M_MODS:       *label = "Mods"; value[0] = 0; return 0;
    case M_SLOTS:      *label = "Savestates"; value[0] = 0; return 0;
    case M_MENUKEY:    *label = "Menu button"; snprintf(value, vsize, "%s", s->menu_start_tap ? "START" : "hold START"); return 2;
    case M_SCALE:      *label = "Window size";
        if (s->fullscreen) snprintf(value, vsize, "fullscreen");
        else snprintf(value, vsize, "%dx", window_scale(s));
        return 8;
    case M_FULLSCREEN: *label = "Fullscreen";  snprintf(value, vsize, "%s", off_on[s->fullscreen]); return 2;
    case M_VSYNC:      *label = "VSync";       snprintf(value, vsize, "%s", off_on[s->vsync]); return 2;
    case M_DELAY:      *label = "Frame delay";
        snprintf(value, vsize, "%s", !s->fd_on ? "off" : s->vsync_paces ? "on" : "on (idle: needs VSync pacing)");
        return 2;
    case M_BOXES:      *label = "Collision boxes"; snprintf(value, vsize, "%s", off_on[s->show_boxes]); return 2;
    case M_EARLY:      *label = "Early display"; snprintf(value, vsize, "%s", off_on[nmd_get_early_display()]); return 2;
    case M_STATS: {
        static const char *const names[] = { "off", "compact", "full" };
        *label = "Statistics";
        snprintf(value, vsize, "%s", names[s->hud_mode]);
        return 3;
    }
    case M_SMOOTH: {
        static const char *const names[] = { "off", "soft edges", "smooth 2x", "smooth 3x", "smooth 4x",
                                             "xBR 2x", "xBR 3x", "xBR 4x", "soft edges (xBR)" };
        *label = "Smoothing";
        snprintf(value, vsize, "%s", names[nmd_get_smoothing()]);
        return 9;
    }
    default: {
        const nmd_option *o = &s->options[m.option];
        int v = o->get ? o->get() : 0, count = o->count > 0 ? o->count : 2;
        const char *const *vals = o->values ? o->values : off_on;
        *label = o->label ? o->label : o->name;
        snprintf(value, vsize, "%s", v >= 0 && v < count ? vals[v] : "?");
        return count;
    }
    }
}

/* Left / right (dir -1 / +1) on an item; Enter = +1. */
static void menu_change(nmd_sdl *s, menu_item m, int dir)
{
    switch (m.kind) {
    case M_HEADER:   break;
    case M_CONTINUE: s->close_t0 = SDL_GetPerformanceCounter(); s->menu_open = false; return;
    case M_QUIT:     s->quit = true; s->menu_open = false; return;
    case M_SCALE: {
        int k = window_scale(s) + dir;
        set_window_scale(s, k < 1 ? 1 : k > 8 ? 8 : k);
        break;
    }
    case M_FULLSCREEN: toggle_fullscreen(s); break;
    case M_VSYNC:      s->vsync = !s->vsync; update_vsync(s); break;
    case M_DELAY:      s->fd_on = !s->fd_on; break;
    case M_EARLY:      nmd_set_early_display(!nmd_get_early_display()); break;
    case M_BOXES:      s->show_boxes = !s->show_boxes; break;
    case M_STATS:      s->hud_mode = ((s->hud_mode + dir) % 3 + 3) % 3; break;
    case M_SMOOTH:     nmd_set_smoothing(((nmd_get_smoothing() + dir) % 9 + 9) % 9); break;
    case M_GRAPHICS: case M_MODS: case M_SLOTS: return;
    case M_MENUKEY:  s->menu_start_tap = !s->menu_start_tap; return;
    default: {
        const nmd_option *o = &s->options[m.option];
        int count = o->count > 0 ? o->count : 2, v = o->get ? o->get() : 0;
        if (o->set) o->set(((v + dir) % count + count) % count);
        break;
    }
    }
    s->redraw = true;
}

/* Whether an item's value is its default (shown white; another value yellow). */
static bool menu_default(const nmd_sdl *s, menu_item m)
{
    switch (m.kind) {
    case M_SCALE:      return s->fullscreen ? s->def_fullscreen : window_scale(s) == s->def_scale;
    case M_FULLSCREEN: return s->fullscreen == s->def_fullscreen;
    case M_VSYNC:      return s->vsync == s->def_vsync;
    case M_DELAY:      return s->fd_on == s->def_fd;
    case M_EARLY:      return nmd_get_early_display() == s->def_early;
    case M_SMOOTH:     return nmd_get_smoothing() == s->def_smoothing;
    case M_STATS:      return s->hud_mode == s->def_hud;
    case M_MENUKEY:    return s->menu_start_tap == s->def_menu_start;
    case M_BOXES:      return !s->show_boxes;
    case M_OPTION: {
        const nmd_option *o = &s->options[m.option];
        return !o->get || o->get() == s->opt_def[m.option];
    }
    default: return true;
    }
}

/* The first selectable item of the page from i in direction step (no wrap), or -1. */
static int menu_next(const menu_item *it, int n, int i, int step)
{
    do i += step; while (i >= 0 && i < n && it[i].kind == M_HEADER);
    return i >= 0 && i < n ? i : -1;
}

static bool menu_allowed(const nmd_sdl *s) { return !s->menu_allowed || s->menu_allowed(); }

static void menu_close(nmd_sdl *s)
{
    if (s->menu_open && !s->bar_live) s->close_t0 = SDL_GetPerformanceCounter();
    s->menu_open = false;
    s->bar_live = false;
    s->confirm = 0;
    nmd_set_overlay_hidden(false);
    nmd_set_status_hidden(false);
}

/* The game's status (nmd_game.status_image) as it draws it now, into status_tex. */
static void read_status(nmd_sdl *s)
{
    static uint32_t img[320 * 160];
    int w, h;
    if (s->status_image && s->status_image(img, 320, 160, &w, &h)) {
        if (s->status_tex && (w != s->status_w || h != s->status_h)) { SDL_DestroyTexture(s->status_tex); s->status_tex = NULL; }
        if (!s->status_tex) {
            s->status_tex = SDL_CreateTexture(s->renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, w, h);
            if (s->status_tex) SDL_SetTextureBlendMode(s->status_tex, SDL_BLENDMODE_BLEND);
        }
        if (s->status_tex) {
            SDL_UpdateTexture(s->status_tex, NULL, img, w * 4);
            s->status_w = w;
            s->status_h = h;
        }
    } else if (s->status_tex) { SDL_DestroyTexture(s->status_tex); s->status_tex = NULL; }
}

/* The menu opens on its main page, Continue selected; the slots read again. */
static void menu_open(nmd_sdl *s)
{
    s->menu_open = s->menu_was_open = true;
    s->menu_page = 0;
    s->menu_sel = 0;
    s->menu_bar = false;
    s->bar_live = false;
    s->confirm = 0;
    s->bar_t0 = 0;
    s->slots_read = false;
    s->menu_t0 = s->open_t0 = SDL_GetPerformanceCounter();
    s->close_t0 = 0;
    nmd_set_overlay_hidden(true);                       /* the picture behind without the game's HUD */
    nmd_set_status_hidden(false);
    s->redraw = true;
    if (s->place_tex) { SDL_DestroyTexture(s->place_tex); s->place_tex = NULL; }
    static uint32_t img[320 * 160];
    int w, h;
    read_status(s);
    int ty = 0, th = 0;
    if (s->place_image && s->place_image(img, 320, 160, &w, &h, &ty, &th)) {   /* the game's own title */
        s->place_text_y = ty;
        s->place_text_h = th;
        /* 4x with whole pixels, then drawn at any size with linear filtering: a scale
         * between whole ones (1.5x) without uneven pixels */
        static uint32_t big[320 * 4 * 160 * 4];
        for (int y = 0; y < h * 4; y++)
            for (int x = 0; x < w * 4; x++) big[y * w * 4 + x] = img[(y / 4) * w + x / 4];
        s->place_tex = SDL_CreateTexture(s->renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, w * 4, h * 4);
        if (s->place_tex) {
            SDL_UpdateTexture(s->place_tex, NULL, big, w * 16);
            SDL_SetTextureBlendMode(s->place_tex, SDL_BLENDMODE_BLEND);
            SDL_SetTextureScaleMode(s->place_tex, SDL_ScaleModeLinear);
            s->place_w = w;
            s->place_h = h;
        }
    }
}

/* Seconds since the menu or its page was shown; an ease-out (0-1) of t after delay d over
 * duration u. */
static double menu_age(const nmd_sdl *s)
{
    return (double)(SDL_GetPerformanceCounter() - s->menu_t0) / (double)SDL_GetPerformanceFrequency();
}
/* Seconds since the menu was opened (a page shown keeps it). */
static double open_age(const nmd_sdl *s)
{
    return (double)(SDL_GetPerformanceCounter() - s->open_t0) / (double)SDL_GetPerformanceFrequency();
}
static float ease(double t, double d, double u)
{
    double x = (t - d) / u;
    x = x < 0 ? 0 : x > 1 ? 1 : x;
    return (float)(1 - (1 - x) * (1 - x) * (1 - x));
}

/* How far the page is turned into the reduced bar (0 the page, 1 the bar), animated. */
static float bar_progress(const nmd_sdl *s)
{
    if (!s->bar_t0) return s->menu_bar ? 1.0f : 0.0f;
    float t = ease((double)(SDL_GetPerformanceCounter() - s->bar_t0) / (double)SDL_GetPerformanceFrequency(), 0, 0.3);
    return s->menu_bar ? t : 1.0f - t;
}

/* The reduced bar on or off: animated; the game's HUD shown with it (the picture uncovered). */
static void set_bar(nmd_sdl *s, bool on)
{
    if (s->menu_bar == on) return;
    s->menu_bar = on;
    s->bar_live = false;
    s->bar_t0 = SDL_GetPerformanceCounter();
    nmd_set_overlay_hidden(!on);                        /* the HUD shown, but for the status: */
    nmd_set_status_hidden(on);                          /* the menu's own is at the top right */
    s->redraw = true;
}

/* 'u' 'd' 'l' 'r', 'a' (A, Enter), 'b' (B, back), 'c' (C: the bar), 's' (Start: continue),
 * 'e' (Esc, Backspace, a controller's Back: back only, never B's save on the slots) */
static void menu_key(nmd_sdl *s, int key)
{
    if (s->confirm) {                                   /* a slot's load or save: A does it, */
        int what = s->confirm;                          /* any other key leaves it */
        s->confirm = 0;
        s->save_msg[0] = 0;
        if (key == 'a') {
            if (what == 'l') { if (savestate(s, true)) menu_close(s); }   /* loaded: back to the game */
            else savestate(s, false);
        }
        return;
    }
    if (s->menu_page && s->menu_bar && key == 's') {    /* the bar: START runs or holds the game */
        s->bar_live = !s->bar_live;
        if (s->bar_live) s->suppress_pad = true;        /* the keys held now wait for a release */
        return;
    }
    if (key == 'e') {                                   /* the main page: continue; a page: as B */
        if (s->menu_page == 0) { s->save_msg[0] = 0; menu_close(s); return; }
        key = 'b';
    }
    menu_item it[96];
    int n = menu_items(s, it);
    if (s->menu_sel >= n) s->menu_sel = n - 1;
    if (s->menu_sel < 0 || it[s->menu_sel].kind == M_HEADER) s->menu_sel = menu_next(it, n, -1, 1);
    menu_item m = it[s->menu_sel];
    if (key != 'a' && key != 'b') s->save_msg[0] = 0;   /* a message lasts until the next key */
    if (key == 's') { menu_close(s); goto done; }
    if (s->menu_page == 0) {                            /* the main page */
        switch (key) {
        case 'u': case 'd': {
            int i = menu_next(it, n, s->menu_sel, key == 'u' ? -1 : 1);
            if (i < 0) i = key == 'u' ? menu_next(it, n, n, -1) : menu_next(it, n, -1, 1);   /* wrap */
            s->menu_sel = i;
            break;
        }
        case 'l': case 'r':
            if (m.kind == M_SLOTS) {
                s->save_slot = (s->save_slot - 1 + (key == 'l' ? -1 : 1) + SAVE_SLOTS) % SAVE_SLOTS + 1;
                s->save_msg[0] = 0;
            }
            break;
        case 'a':
            if (m.kind == M_SLOTS) {                    /* load, once confirmed (an empty slot: says so) */
                if (s->slot_used[s->save_slot]) s->confirm = 'l';
                else savestate(s, true);
            }
            else if (m.kind == M_GRAPHICS || m.kind == M_MODS) {
                s->menu_main_sel = s->menu_sel;
                s->menu_page = m.kind == M_GRAPHICS ? 1 : 2;
                s->menu_bar = false;
                s->bar_t0 = 0;
                s->scroll_target = s->scroll_cur = 0;
                s->menu_t0 = SDL_GetPerformanceCounter();   /* the page's animation */
                s->menu_sel = -1;                       /* the page's first item (next key) */
                menu_item pit[96];
                int pn = menu_items(s, pit);
                s->menu_sel = menu_next(pit, pn, -1, 1);
                if (s->menu_sel < 0) { s->menu_page = 0; s->menu_sel = s->menu_main_sel; }   /* empty */
            } else menu_change(s, m, +1);               /* Continue, Quit */
            break;
        case 'b':
            if (m.kind == M_SLOTS) s->confirm = 's';    /* B: save to the slot, once confirmed */
            else menu_close(s);
            break;
        case 'c':                                       /* C: back to the game with a START */
            s->start_pulse = 4;                         /* (4 frames, once the pad is let go) */
            menu_close(s);
            break;
        default: break;
        }
        goto done;
    }
    switch (key) {                                      /* a page */
    case 'u': case 'd': {
        int i = menu_next(it, n, s->menu_sel, key == 'u' ? -1 : 1);
        if (s->menu_bar) {                              /* the bar: past the ends, the page */
            if (i < 0) set_bar(s, false);
            else s->menu_sel = i;
            break;
        }
        if (i < 0) i = key == 'u' ? menu_next(it, n, n, -1) : menu_next(it, n, -1, 1);   /* wrap */
        s->menu_sel = i;
        break;
    }
    case 'l': menu_change(s, m, -1); break;
    case 'r': case 'a': menu_change(s, m, +1); break;
    case 'c': set_bar(s, !s->menu_bar); break;
    case 'b':
        if (s->menu_bar) set_bar(s, false);             /* the bar: the page again */
        else { s->menu_page = 0; s->menu_sel = s->menu_main_sel; s->menu_t0 = SDL_GetPerformanceCounter(); }
        break;
    default: break;
    }
done:
    if (!s->menu_open) { s->suppress_pad = true; s->menu_bar = false; }   /* held buttons wait for a release */
}

/* A savestate's outcome while playing (F5 / F9): a line at the bottom left. */
static void draw_toast(nmd_sdl *s)
{
    SDL_Renderer *r = s->renderer;
    SDL_RenderSetLogicalSize(r, 0, 0);
    int ow, oh;
    SDL_GetRendererOutputSize(r, &ow, &oh);
    int px = oh / 30 > 12 ? oh / 30 : 12;
    s->font = hud_font_get(r, s->font, px);
    if (s->font) {
        float lh = hud_line_height(s->font), pad = (float)px * 0.6f;
        float w = hud_text_width(s->font, s->save_msg) + 2 * pad;
        SDL_FRect box = { pad, (float)oh - lh - 3 * pad, w, lh + 2 * pad };
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(r, 14, 16, 26, 220);
        SDL_RenderFillRectF(r, &box);
        SDL_SetRenderDrawColor(r, 255, 230, 90, 255);
        hud_text_draw(r, s->font, box.x + pad, box.y + pad, s->save_msg);
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
    }
    SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
    SDL_RenderSetLogicalSize(r, s->tex_w > 320 ? s->tex_w : 320, s->tex_h);
}

/* The keys of the page open, at the bottom. */
static const char *menu_hints(const nmd_sdl *s, menu_item m)
{
    /* the buttons between '*' (drawn in yellow: hints_mid) */
    if (s->confirm) return "*A* yes    *B* no";
    if (s->menu_page && s->menu_bar)
        return s->bar_live ? "*START* pause" : "*A* change    *START* play    *C / B* back";   /* no arrows: */
    if (s->menu_page) return "*A* change    *B* back    *C* bar";                      /* plain to see */
    if (m.kind == M_SLOTS) return "*A* load    *B* save    *C* send START";
    return "*A* choose    *B* continue    *C* send START";
}

/* Text centred on x. */
static void text_mid(SDL_Renderer *r, hud_font *f, float x, float y, const char *t)
{
    hud_text_draw(r, f, x - hud_text_width(f, t) / 2, y, t);
}

/*
 * A place of the menu for the mouse, in the window's pixels. what: 0 an item (its row), 'l' / 'r'
 * its arrows, 1-4 a slot, 'k' a key of the bottom line (item: menu_key's letter).
 */
static void menu_hit(nmd_sdl *s, float x, float y, float w, float h, int what, int item)
{
    if (s->hits >= (int)(sizeof s->hit / sizeof s->hit[0]) || w <= 0 || h <= 0) return;
    s->hit[s->hits].at = (SDL_FRect){ x, y, w, h };
    s->hit[s->hits].what = what;
    s->hit[s->hits++].item = item;
}

/* The keys line centred on x: its parts between '*' (the buttons) yellow, the rest grey,
 * at alpha a. */
static void hints_mid(nmd_sdl *s, hud_font *f, float x, float y, const char *t, Uint8 a)
{
    SDL_Renderer *r = s->renderer;
    char part[16][64];
    bool key[16];
    int n = 0;
    float w = 0;
    for (const char *p = t; *p && n < 16;) {
        bool k = *p == '*';
        if (k) p++;
        size_t len = 0;
        while (p[len] && p[len] != '*' && len < 63) len++;
        memcpy(part[n], p, len);
        part[n][len] = 0;
        key[n] = k;
        w += hud_text_width(f, part[n]);
        n++;
        p += len;
        if (k && *p == '*') p++;                        /* a button's end */
    }
    float px = x - w / 2;
    for (int i = 0; i < n; i++) {
        if (key[i]) SDL_SetRenderDrawColor(r, 255, 230, 90, a);
        else SDL_SetRenderDrawColor(r, 150, 160, 185, a);
        hud_text_draw(r, f, px, y, part[i]);
        if (key[i]) {                                   /* the button and what it does: a click is it */
            const char *k = part[i];
            float hh = hud_line_height(f), hw = hud_text_width(f, k) + (i + 1 < n ? hud_text_width(f, part[i + 1]) : 0);
            menu_hit(s, px - hh * 0.3f, y - hh * 0.4f, hw, hh * 1.8f, 'k',
                     !strncmp(k, "START", 5) ? 's' : k[0] == 'A' ? 'a' : k[0] == 'B' || strchr(k, '/') ? 'b' : 'c');
        }
        px += hud_text_width(f, part[i]);
    }
}

/* A slot's caption fitting w: the place, cut with "..." if it is too long. */
static void fit_text(hud_font *f, const char *in, float w, char *out, size_t size)
{
    snprintf(out, size, "%s", in);
    size_t n = strlen(out);
    while (n > 3 && hud_text_width(f, out) > w) {
        out[--n] = 0;
        if (n > 3) { out[n - 1] = '.'; out[n - 2] = '.'; out[n - 3] = '.'; }
    }
}

/*
 * The menu over the blurred, darkened picture (drawn again without the game's HUD:
 * nmd_set_overlay_hidden): no panel. At the top, in the middle, the place being played (nmd_game.place). The page's
 * items in a centred column: the selected one between yellow arrows (around its value, or
 * its label for an action); a value is yellow when it is not its default. The slots: five
 * pictures in the console's proportion (each slot's picture when it was saved, or empty),
 * the place below; the current slot framed (yellow while the row is selected). The note of
 * the selected option, then the keys, at the bottom.
 */
static void draw_menu(nmd_sdl *s)
{
    SDL_Renderer *r = s->renderer;
    SDL_RenderSetLogicalSize(r, 0, 0);
    int ow, oh;
    SDL_GetRendererOutputSize(r, &ow, &oh);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    int px = oh / 28 > 12 ? oh / 28 : 12;
    s->font = hud_font_get(r, s->font, px);
    s->font_small = hud_font_get(r, s->font_small, px * 3 / 4 > 10 ? px * 3 / 4 : 10);
    s->hits = 0;
    double age = menu_age(s), oage = open_age(s);   /* the page's elements; the title and status (once) */
    float an = 1, dy = 0;                               /* the element drawn: its fade and drop */
    float pb = s->menu_page ? bar_progress(s) : 0, fa = 1;   /* into the bar; an element's fade for it */
#define SETC(R_, G_, B_, A_) SDL_SetRenderDrawColor(r, R_, G_, B_, (Uint8)((A_) * an * fa))
#define ANIM(delay) do { an = ease(age, (delay), 0.14); dy = -(1 - an) * (float)px * 0.9f; } while (0)
#define ANIM_OPEN(delay) do { an = ease(oage, (delay), 0.14); dy = -(1 - an) * (float)px * 0.9f; } while (0)
    if (s->font && s->font_small) {
        slots_read(s);
        menu_item it[96];
        int n = menu_items(s, it);
        if (s->menu_sel < 0 || s->menu_sel >= n) s->menu_sel = menu_next(it, n, -1, 1);
        float lh = hud_line_height(s->font) * 1.75f, pad = (float)px, sl = hud_line_height(s->font_small);
        char value[64], text[96];
        const char *label;
        /* the place, top centre */
        if (s->place_tex) {                             /* the game's title, top left, at its scale */
            ANIM_OPEN(0.03);
            /* its main text as tall as the status at the right (drawn at the game's whole
             * scale), their tops level; else half the game's scale */
            float k = (float)oh / 224.0f / 2.0f, top = pad;
            if (s->status_tex && s->place_text_h > 0) {
                float ks = floorf((float)oh / 224.0f + 0.5f);
                if (ks < 1) ks = 1;
                k = (float)s->status_h * ks / (float)s->place_text_h;
                top = pad - (float)s->place_text_y * k;
            }
            SDL_FRect b = { pad, top + dy, (float)s->place_w * k, (float)s->place_h * k };
            SDL_SetTextureAlphaMod(s->place_tex, (Uint8)(255 * an * (1 - pb)));
            SDL_RenderCopyF(r, s->place_tex, NULL, &b);
        } else if (s->place) {
            char place[64] = "";
            s->place(place, sizeof place);
            if (place[0]) {                             /* fading in, coming down */
                ANIM_OPEN(0.03);
                SETC(255, 230, 90, 255);
                text_mid(r, s->font, (float)ow / 2, pad * 0.8f + dy, place);
            }
        }
        /* the game being played: its first counter (Sonic 1: the lives) at the top right,
         * the icon and the number as tall, as the slots show them */
        if (s->status_tex) {                            /* as the game draws it, at its size */
            ANIM_OPEN(0.03);
            float k = floorf((float)oh / 224.0f + 0.5f);
            if (k < 1) k = 1;
            SDL_FRect b = { (float)ow - pad - (float)s->status_w * k, pad + dy, (float)s->status_w * k, (float)s->status_h * k };
            SDL_SetTextureAlphaMod(s->status_tex, (Uint8)(255 * an));   /* kept in the bar too */
            SDL_RenderCopyF(r, s->status_tex, NULL, &b);
        } else if (s->counters) {
            static nmd_counter now[2];
            int nc = menu_allowed(s) ? s->counters(now, 2) : 0;      /* no lives on a logo, a title, a demo */
            if (nc > 0) {
                float ik = floorf((float)oh / 224.0f / 1.5f);
                if (ik < 1) ik = 1;
                if (!s->live_icon || s->live_w != now[0].w || s->live_h != now[0].h) {
                    if (s->live_icon) SDL_DestroyTexture(s->live_icon);
                    s->live_icon = SDL_CreateTexture(r, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, now[0].w, now[0].h);
                    if (s->live_icon) SDL_SetTextureBlendMode(s->live_icon, SDL_BLENDMODE_BLEND);
                    s->live_w = now[0].w;
                    s->live_h = now[0].h;
                }
                if (s->live_icon) SDL_UpdateTexture(s->live_icon, NULL, now[0].icon, now[0].w * 4);
                s->font_live = hud_font_get(r, s->font_live, (int)((float)now[0].h * ik / 0.72f));
                if (s->live_icon && s->font_live) {
                    ANIM_OPEN(0.03);
                    char v[16];
                    snprintf(v, sizeof v, "%d", now[0].value);
                    float iw = (float)now[0].w * ik, ih = (float)now[0].h * ik, gw = pad * 0.4f;
                    float nw = hud_text_width(s->font_live, v), x = (float)ow - pad - nw - gw - iw;
                    SDL_FRect ib = { x, pad + dy, iw, ih };
                    SDL_SetTextureAlphaMod(s->live_icon, (Uint8)(255 * an));
                    SDL_RenderCopyF(r, s->live_icon, NULL, &ib);
                    SETC(245, 245, 250, 255);
                    hud_text_draw(r, s->font_live, x + iw + gw, pad + dy + (ih - hud_line_height(s->font_live)) / 2, v);
                }
            }
        }
        /* the column */
        float lw = 0, vw = 0;
        for (int i = 0; i < n; i++) {
            menu_text(s, it[i], &label, value, sizeof value);
            float a = hud_text_width(s->font, label), b = hud_text_width(s->font, value);
            if (a > lw) lw = a;
            if (b > vw) vw = b;
        }
        float arrow = hud_text_width(s->font, "<") + pad * 0.6f, gap = pad * 2.5f;
        float colw = lw + gap + vw + 2 * arrow;
        if (s->menu_page) {                             /* a page's table: a fixed width, values in its right half */
            colw = (float)ow * 0.64f;
            vw = colw * 0.5f - 2 * arrow;
        }
        bool has_slots = false;
        for (int i = 0; i < n; i++) has_slots |= it[i].kind == M_SLOTS;
        float sgap = pad * 1.2f, tw = ((float)ow * 0.8f - (SAVE_SLOTS - 1) * sgap) / SAVE_SLOTS, th;
        if (tw > (float)oh * 0.2f * 320 / 224) tw = (float)oh * 0.2f * 320 / 224;
        th = tw * 224 / 320;
        float slots_h = lh * 0.95f + th + sl * 0.4f + 16.0f * (floorf(tw / 120.0f) < 1 ? 1 : floorf(tw / 120.0f));   /* place, picture, counters */
        int headers = 0;
        for (int i = 0; i < n; i++) headers += it[i].kind == M_HEADER;
        float title_h = s->menu_page ? lh * 1.6f : 0;
        float h = title_h + (float)(n - (has_slots ? 1 : 0)) * lh + (float)headers * lh * 0.2f + (has_slots ? slots_h + lh * 1.2f : 0);
        float y = ((float)oh - h) / 2, cx = ((float)ow - colw) / 2;
        if (y < pad * 2.5f) y = pad * 2.5f;
        /*
         * A page: its title below the game's title card and status, then its rows between
         * two white lines, scrolled (smoothly) so that the selected one is in view. Into the
         * reduced bar the lines close on the selected row as it moves down to its place above
         * the note, and fade; the others move with it and fade, as does everything but the bar,
         * the note, the keys and the status (top right); the bar's dark ground grows to the
         * window's width and down to its bottom, under the note and the keys. What is outside
         * the lines is cut. Out of the bar, the same backwards.
         */
        /* the keys and the note at the bottom; in the bar closer together and lower (a low bar) */
        float by0 = (float)oh - pad - sl * 1.2f, by1 = (float)oh - pad * 0.5f - sl * 1.1f;
        float by = by0 + (by1 - by0) * pb;
        float note0 = by0 - lh * 1.1f, note1 = (float)oh - pad * 0.6f - lh * 0.7f;   /* the bar: no keys below */
        float note_y = note0 + (note1 - note0) * pb;
        if (s->menu_page) {
            float ks = floorf((float)oh / 224.0f + 0.5f);
            if (ks < 1) ks = 1;
            float ytitle = pad + (s->status_tex ? (float)s->status_h * ks : lh) + pad * 1.2f;
            float top0 = ytitle + lh * 0.95f, bot0 = note0 - lh * 0.45f;
            float vtop = top0 + lh * 0.4f, vbot = bot0 - lh * 0.15f, vh = vbot - vtop;
            float pos[96], acc = 0;
            for (int i = 0; i < n && i < 96; i++) { pos[i] = acc; acc += it[i].kind == M_HEADER ? lh * 1.2f : lh; }
            int sel = s->menu_sel < 96 ? s->menu_sel : 0;
            float tgt = s->scroll_target;
            if (pos[sel] < tgt) tgt = pos[sel];
            if (pos[sel] + lh > tgt + vh) tgt = pos[sel] + lh - vh;
            if (tgt > acc - vh) tgt = acc - vh;
            if (tgt < 0) tgt = 0;
            s->scroll_target = tgt;
            s->scroll_cur += (tgt - s->scroll_cur) * 0.3f;   /* eased toward it, frame by frame */
            if (fabsf(tgt - s->scroll_cur) < 0.5f) s->scroll_cur = tgt;
            float ybar = note1 - lh * 0.85f;            /* the selected row's place in the bar */
            float shift = (ybar - (vtop + pos[sel] - s->scroll_cur)) * pb;
            float ltop = top0 + (ybar - lh * 0.2f - top0) * pb, lbot = bot0 + (ybar + lh * 0.75f - bot0) * pb;
            ANIM(0.05);
            fa = 1 - pb;
            SETC(255, 230, 90, 255);
            text_mid(r, s->font, (float)ow / 2, ytitle + dy, s->menu_page == 1 ? "Graphic options" : "Mods");
            fa = 1;
            if (pb > 0) {                               /* the bar's ground, for reading it on the game: */
                SDL_SetRenderDrawColor(r, 10, 12, 24, (Uint8)(170 * pb));   /* to the window's width */
                float bx = (cx - pad * 0.5f) * (1 - pb), bw = (colw + pad) + ((float)ow - colw - pad) * pb;
                float bb = lbot + ((float)oh - lbot) * pb;   /* and down to its bottom: the note and the keys on it */
                SDL_FRect band = { bx, ltop, bw, bb - ltop };
                SDL_RenderFillRectF(r, &band);
            }
            fa = 1 - pb;                                /* the white lines: not in the bar */
            SETC(245, 245, 250, 255);
            SDL_FRect l1 = { cx - pad * 0.5f, ltop + dy, colw + pad, 1.5f }, l2 = { cx - pad * 0.5f, lbot, colw + pad, 1.5f };
            SDL_RenderFillRectF(r, &l1);
            SDL_RenderFillRectF(r, &l2);
            fa = 1;
            SDL_Rect clip = { 0, (int)(ltop + 2), ow, (int)(lbot - ltop - 2) };   /* the rows within them */
            if (clip.h > 0) SDL_RenderSetClipRect(r, &clip);
            for (int i = 0; i < n; i++) {
                bool isel = i == s->menu_sel;
                ANIM(0.07 + 0.02 * i);
                fa = isel ? 1 : 1 - pb;
                float yy = vtop + (i < 96 ? pos[i] : 0) - s->scroll_cur + shift + dy;
                if (yy < ltop - lh * 2 || yy > lbot + lh) continue;
                if (it[i].kind == M_HEADER) {
                    SETC(150, 160, 185, 255);
                    hud_text_draw(r, s->font, cx, yy + lh * 0.2f, it[i].text);
                    continue;
                }
                menu_text(s, it[i], &label, value, sizeof value);
                float rt = yy - lh * 0.15f, rb = rt + lh;   /* the row, as far as it shows */
                if (rt < ltop) rt = ltop;
                if (rb > lbot) rb = lbot;
                if (isel || !s->menu_bar) menu_hit(s, cx - pad * 0.5f, rt, colw + pad, rb - rt, 0, i);
                if (isel) {                             /* on the oval's light blue, dark text */
                    float lw2 = hud_text_width(s->font, label), fh = hud_line_height(s->font);
                    SETC(146, 146, 255, 255);
                    SDL_FRect bg = { cx - pad * 0.4f, yy - fh * 0.08f, lw2 + pad * 0.8f, fh * 1.12f };
                    SDL_RenderFillRectF(r, &bg);
                    SETC(16, 18, 60, 255);
                } else SETC(245, 245, 250, 255);
                hud_text_draw(r, s->font, cx, yy, label);
                float vx = cx + colw - arrow - vw;
                if (menu_default(s, it[i])) SETC(245, 245, 250, 255);   /* white: the default */
                else SETC(255, 230, 90, 255);
                text_mid(r, s->font, vx + vw / 2, yy, value);
                if (isel) {                             /* yellow arrows pointing outwards */
                    float w = hud_text_width(s->font, value), mx = vx + vw / 2;
                    if (s->bar_live) SETC(245, 245, 250, 255);   /* white: the game runs, they do nothing */
                    else SETC(255, 230, 90, 255);
                    hud_text_draw(r, s->font, mx - w / 2 - arrow, yy, "<");
                    hud_text_draw(r, s->font, mx + w / 2 + pad * 0.6f, yy, ">");
                    menu_hit(s, mx - w / 2 - arrow - pad * 0.5f, rt, arrow + pad * 0.5f, rb - rt, 'l', i);
                    menu_hit(s, mx + w / 2, rt, arrow + pad * 0.5f, rb - rt, 'r', i);
                }
            }
            SDL_RenderSetClipRect(r, NULL);
            fa = 1;
        } else
        for (int i = 0; i < n; i++) {
            bool sel = i == s->menu_sel;
            ANIM(0.07 + 0.02 * i);                     /* each in turn, top to bottom */
            y += dy;
            if (it[i].kind == M_HEADER) {
                SETC(150, 160, 185, 255);
                hud_text_draw(r, s->font, cx, y + lh * 0.2f, it[i].text);
                y += lh * 1.2f - dy;
                continue;
            }
            if (it[i].kind == M_SLOTS) {                /* the slots: the place, the picture, the counters */
                y += lh * 0.6f;
                float x = ((float)ow - (SAVE_SLOTS * tw + (SAVE_SLOTS - 1) * sgap)) / 2;
                float ty = y + lh * 0.95f;                  /* the pictures' top, the place above */
                float ik = floorf(tw / 120.0f);             /* the icons' scale: small, two fit a slot */
                if (ik < 1) ik = 1;
                s->font_count = hud_font_get(r, s->font_count, (int)(16 * ik / 0.72f));   /* digits as tall */
                for (int k = 1; k <= SAVE_SLOTS; k++, x += tw + sgap) {
                    bool cur = k == s->save_slot;
                    /* above: the zone (its name without "Zone" and the act) at the left, the
                     * act's number at the right; white, yellow while selected */
                    char zone[64], act[8] = "";
                    snprintf(zone, sizeof zone, "%s", s->slot_name[k]);
                    char *a = strstr(zone, ", act ");
                    if (a) { snprintf(act, sizeof act, "%s", a + 6); *a = 0; }
                    size_t zl = strlen(zone);
                    if (zl > 5 && !strcmp(zone + zl - 5, " Zone")) zone[zl - 5] = 0;
                    if (cur && sel) SETC(255, 230, 90, 255);
                    else SETC(245, 245, 250, 255);
                    float aw = act[0] ? hud_text_width(s->font, act) + pad * 0.5f : 0;
                    fit_text(s->font, zone, tw - aw, text, sizeof text);
                    hud_text_draw(r, s->font, x, y, text);
                    if (act[0]) hud_text_draw(r, s->font, x + tw - hud_text_width(s->font, act), y, act);
                    SDL_FRect b = { x, ty, tw, th };
                    if (s->slot_tex[k]) {
                        SDL_SetTextureAlphaMod(s->slot_tex[k], (Uint8)(255 * an));
                        SDL_RenderCopyF(r, s->slot_tex[k], NULL, &b);
                    } else {
                        SETC(20, 22, 34, 200);
                        SDL_RenderFillRectF(r, &b);
                        SETC(120, 130, 150, 255);
                        text_mid(r, s->font_small, x + tw / 2, ty + (th - sl) / 2, s->slot_used[k] ? "saved" : "empty");
                    }
                    menu_hit(s, x, y, tw, slots_h, k, i);
                    float t = cur && sel ? 3.0f : 1.0f;
                    if (cur && sel) SETC(255, 230, 90, 255);
                    else if (cur) SETC(200, 205, 220, 200);
                    else SETC(90, 96, 120, 200);
                    for (float d = 0; d < t; d += 1) {
                        SDL_FRect fr = { b.x - d - 1, b.y - d - 1, b.w + 2 * d + 2, b.h + 2 * d + 2 };
                        SDL_RenderDrawRectF(r, &fr);
                    }
                    char num[8];
                    snprintf(num, sizeof num, "%d", k);
                    SETC(245, 245, 250, 255);
                    hud_text_draw(r, s->font_small, b.x + sl * 0.3f, b.y + sl * 0.1f, num);
                    /* below: the first counter at the left (lives), the second at the right
                     * (continues): its icon and its number */
                    float cy = ty + th + sl * 0.4f;
                    for (int c = 0; c < s->slot_counters[k] && c < 2; c++) {
                        float iw = (float)s->slot_icon_w[k][c] * ik, ih = (float)s->slot_icon_h[k][c] * ik;
                        char v[16];
                        snprintf(v, sizeof v, "%d", s->slot_value[k][c]);
                        hud_font *cf = s->font_count ? s->font_count : s->font_small;
                        float nw = hud_text_width(cf, v), gw = pad * 0.4f;
                        /* the first: icon, number at the left; the second: number, icon at the right */
                        float ix = c == 0 ? x : x + tw - iw, nx = c == 0 ? x + iw + gw : x + tw - iw - gw - nw;
                        SDL_FRect ib = { ix, cy, iw, ih };
                        if (s->slot_icon[k][c]) {
                            SDL_SetTextureAlphaMod(s->slot_icon[k][c], (Uint8)(255 * an));
                            SDL_RenderCopyF(r, s->slot_icon[k][c], NULL, &ib);
                        }
                        SETC(245, 245, 250, 255);
                        hud_text_draw(r, cf, nx, cy + (ih - hud_line_height(cf)) / 2, v);
                    }
                }
                y += slots_h + lh * 0.6f - dy;
                continue;
            }
            int count = menu_text(s, it[i], &label, value, sizeof value);
            if (!count) {                               /* an action: the label centred */
                float w = hud_text_width(s->font, label), x = ((float)ow - w) / 2;
                if (sel) SETC(255, 230, 90, 255);       /* the selected one in yellow */
                else SETC(245, 245, 250, 255);
                hud_text_draw(r, s->font, x, y, label);
                menu_hit(s, x - pad, y - lh * 0.15f, w + 2 * pad, lh, 0, i);
                y += lh - dy;
                continue;
            }
            /* the selected option: its label on the title card's oval's light blue, its value
             * between yellow arrows pointing outwards */
            if (sel) {                                  /* on the oval's light blue, dark text */
                float lw2 = hud_text_width(s->font, label), fh = hud_line_height(s->font);
                SETC(146, 146, 255, 255);
                SDL_FRect bg = { cx - pad * 0.4f, y - fh * 0.08f, lw2 + pad * 0.8f, fh * 1.12f };
                SDL_RenderFillRectF(r, &bg);
                SETC(16, 18, 60, 255);
            } else SETC(245, 245, 250, 255);
            hud_text_draw(r, s->font, cx, y, label);
            float vx = cx + colw - arrow - vw;          /* the value, centred in its space */
            bool def = menu_default(s, it[i]);
            if (def) SETC(245, 245, 250, 255);          /* white: the default; yellow: another */
            else SETC(255, 230, 90, 255);
            text_mid(r, s->font, vx + vw / 2, y, value);
            if (sel) {
                float w = hud_text_width(s->font, value), mx = vx + vw / 2;
                SETC(255, 230, 90, 255);
                hud_text_draw(r, s->font, mx - w / 2 - arrow, y, "<");
                hud_text_draw(r, s->font, mx + w / 2 + pad * 0.6f, y, ">");
            }
            y += lh - dy;
        }
        an = ease(age, 0.07 + 0.02 * n, 0.14);         /* the note and the keys last */
        /* the note (or a save / load's outcome) and the keys, at the bottom */
        const char *note = it[s->menu_sel].kind == M_OPTION ? s->options[it[s->menu_sel].option].note : NULL;
        if (s->save_msg[0]) note = s->save_msg;
        static char ask[96];
        if (s->confirm) {
            if (s->confirm == 'l') snprintf(ask, sizeof ask, "Load slot %d? The game now is lost", s->save_slot);
            else if (s->slot_used[s->save_slot]) snprintf(ask, sizeof ask, "Save to slot %d? Its save is replaced", s->save_slot);
            else snprintf(ask, sizeof ask, "Save to slot %d?", s->save_slot);
            note = ask;
        }
        if (pb < 1)                                     /* the keys: not in the bar (fading out into it) */
            hints_mid(s, s->font_small, (float)ow / 2, by, menu_hints(s, it[s->menu_sel]), (Uint8)(255 * an * fa * (1 - pb)));
        if (note) {
            if (note == s->save_msg || s->confirm) {   /* an outcome or a question: yellow */
                SETC(255, 230, 90, 255);
                text_mid(r, s->font, (float)ow / 2, note_y, note);
            } else {                                    /* an option's description: soft blue, italic */
                SETC(150, 195, 240, 255);
                hud_text_draw_slant(r, s->font, (float)ow / 2 - hud_text_width(s->font, note) / 2, note_y, note, 0.2f);
            }
        }
    }
#undef SETC
#undef ANIM
#undef ANIM_OPEN
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
    SDL_RenderSetLogicalSize(r, s->tex_w > 320 ? s->tex_w : 320, s->tex_h);
}

/* The place of the menu under the mouse, or -1 */
static int menu_under(const nmd_sdl *s)
{
    int mx, my, ww, wh, ow, oh;                         /* not an event's: rounded to the console's pixels */
    SDL_GetMouseState(&mx, &my);
    SDL_GetWindowSize(s->window, &ww, &wh);
    if (ww <= 0 || wh <= 0 || SDL_GetRendererOutputSize(s->renderer, &ow, &oh) != 0) return -1;
    float x = ((float)mx + 0.5f) * (float)ow / (float)ww, y = ((float)my + 0.5f) * (float)oh / (float)wh;
    int h = s->hits - 1;
    while (h >= 0 && !(x >= s->hit[h].at.x && x < s->hit[h].at.x + s->hit[h].at.w &&
                       y >= s->hit[h].at.y && y < s->hit[h].at.y + s->hit[h].at.h)) h--;
    return h;
}
/* The pointer: a hand over what can be clicked (of a slot's question, its keys), else the arrow */
static void menu_pointer(nmd_sdl *s)
{
    bool on = false;
    if (s->menu_open && !s->bar_live) {
        int h = menu_under(s);
        on = h >= 0 && (!s->confirm || s->hit[h].what == 'k');
    }
    if (on == s->hand_on) return;
    s->hand_on = on;
    if (!s->hand) s->hand = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_HAND);
    if (s->hand) SDL_SetCursor(on ? s->hand : SDL_GetDefaultCursor());
}
/* The mouse on the menu: over an item (or a slot) it is the selected one; a click is Enter on it,
 * an arrow left or right, a key of the bottom line that key; the right button goes back. A slot's
 * question is answered by its keys only: a click anywhere else leaves it. */
static void menu_mouse(nmd_sdl *s, int button)          /* 0: moved */
{
    if (s->bar_live) { if (button) menu_key(s, 's'); return; }   /* the game runs: pause */
    if (button == SDL_BUTTON_RIGHT) { menu_key(s, 'e'); return; }
    if (button && button != SDL_BUTTON_LEFT) return;
    int h = menu_under(s);
    int what = h >= 0 ? s->hit[h].what : -1, item = h >= 0 ? s->hit[h].item : -1;
    if (what == 'k') {
        if (button) menu_key(s, item);
    } else if (s->confirm) {
        if (button) menu_key(s, 'b');
    } else if (h >= 0) {
        if (s->menu_sel != item || (what >= 1 && what <= SAVE_SLOTS && s->save_slot != what)) s->save_msg[0] = 0;
        s->menu_sel = item;
        if (what >= 1 && what <= SAVE_SLOTS) s->save_slot = what;
        if (button) menu_key(s, what == 'l' || what == 'r' ? what : 'a');
    }
    if (button) s->hits = 0;                            /* until drawn again: maybe another page */
}
/* The wheel: the item above or below, not round the ends */
static void menu_wheel(nmd_sdl *s, float turned)
{
    if (s->confirm || s->menu_bar) return;
    s->wheel += turned;
    int y = (int)s->wheel;
    s->wheel -= (float)y;
    menu_item it[96];
    int n = menu_items(s, it);
    for (; y; y += y > 0 ? -1 : 1)
        if (menu_next(it, n, s->menu_sel, y > 0 ? -1 : 1) >= 0) menu_key(s, y > 0 ? 'u' : 'd');
}

static void handle_events(nmd_sdl *s)
{
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        switch (e.type) {
        case SDL_QUIT: s->quit = true; break;
        case SDL_KEYDOWN:
            if (s->menu_open && s->bar_live) {          /* the bar with the game running: the game has */
                SDL_Keycode k = e.key.keysym.sym;       /* the keys but Enter (START) and Esc: pause, */
                if (!e.key.repeat && (k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_ESCAPE) &&
                    !(e.key.keysym.mod & (KMOD_ALT | KMOD_GUI)))
                    menu_key(s, 's');
                else if (!e.key.repeat && k == SDLK_d) menu_key(s, 'a');   /* and D (C): the next value */
                break;
            }
            if (s->menu_open && s->menu_page && s->menu_bar && !e.key.repeat &&   /* the bar: Enter is START */
                (e.key.keysym.sym == SDLK_RETURN || e.key.keysym.sym == SDLK_KP_ENTER)) {
                menu_key(s, 's');
                break;
            }
            if (s->menu_open) {                         /* the menu has the keys (repeat too) */
                switch (e.key.keysym.sym) {
                case SDLK_UP:    menu_key(s, 'u'); break;
                case SDLK_DOWN:  menu_key(s, 'd'); break;
                case SDLK_LEFT:  menu_key(s, 'l'); break;
                case SDLK_RIGHT: menu_key(s, 'r'); break;
                case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE: case SDLK_a:
                    if (!e.key.repeat) menu_key(s, 'a');
                    break;
                case SDLK_s:
                    if (!e.key.repeat) menu_key(s, 'b');
                    break;
                case SDLK_ESCAPE: case SDLK_BACKSPACE:     /* back, never a save */
                    if (!e.key.repeat) menu_key(s, 'e');
                    break;
                case SDLK_d: if (!e.key.repeat) menu_key(s, 'c'); break;
                default: break;
                }
                break;
            }
            if (e.key.repeat) break;
            if (e.key.keysym.sym == SDLK_ESCAPE) menu_open(s);     /* anywhere: not the game's key */
            else if ((e.key.keysym.sym == SDLK_RETURN || e.key.keysym.sym == SDLK_KP_ENTER) &&
                     (e.key.keysym.mod & (KMOD_ALT | KMOD_GUI)))
                toggle_fullscreen(s);                   /* Alt+Enter (Cmd+Enter on macOS) */
            else if (e.key.keysym.sym == SDLK_p && (s->paused || !two_players(s))) s->paused = !s->paused;   /* two: the game's Start */
            else if (e.key.keysym.sym == SDLK_h && s->boxes && !two_players(s)) s->show_boxes = !s->show_boxes;   /* collision boxes */
            else if ((e.key.keysym.sym == SDLK_F5 || e.key.keysym.sym == SDLK_F9) && s->save_base[0])
                savestate(s, e.key.keysym.sym == SDLK_F9);  /* the current slot */
            else if (e.key.keysym.sym == SDLK_f && hud_on() && !two_players(s)) s->fd_on = !s->fd_on;   /* frame delay */
            else if (e.key.keysym.sym == SDLK_m) {
                s->muted = !s->muted;
                if (s->audio && s->muted) SDL_ClearQueuedAudio(s->audio);
            }
            else if (e.key.keysym.sym == SDLK_v && hud_on()) { s->vsync = !s->vsync; update_vsync(s); }
            break;
        case SDL_MOUSEMOTION:     if (s->menu_open) menu_mouse(s, 0); break;
        case SDL_MOUSEBUTTONDOWN: if (s->menu_open) menu_mouse(s, e.button.button); break;
        case SDL_MOUSEWHEEL:      if (s->menu_open) menu_wheel(s, e.wheel.preciseY); break;
        case SDL_CONTROLLERBUTTONDOWN:
            if (!s->menu_open) {
                if (e.cbutton.button == SDL_CONTROLLER_BUTTON_BACK || e.cbutton.button == SDL_CONTROLLER_BUTTON_GUIDE)
                    menu_open(s);
                break;
            }
            if (s->bar_live) {                          /* the game has the pad but START (pause) and C */
                if (e.cbutton.button == SDL_CONTROLLER_BUTTON_START || e.cbutton.button == SDL_CONTROLLER_BUTTON_BACK ||
                    e.cbutton.button == SDL_CONTROLLER_BUTTON_GUIDE)
                    menu_key(s, 's');
                else if (e.cbutton.button == SDL_CONTROLLER_BUTTON_X) menu_key(s, 'a');   /* C: the next value */
                break;
            }
            switch (e.cbutton.button) {                 /* as the game's pad: A, B, X = C */
            case SDL_CONTROLLER_BUTTON_DPAD_UP:    menu_key(s, 'u'); break;
            case SDL_CONTROLLER_BUTTON_DPAD_DOWN:  menu_key(s, 'd'); break;
            case SDL_CONTROLLER_BUTTON_DPAD_LEFT:  menu_key(s, 'l'); break;
            case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: menu_key(s, 'r'); break;
            case SDL_CONTROLLER_BUTTON_A:          menu_key(s, 'a'); break;
            case SDL_CONTROLLER_BUTTON_B:          menu_key(s, 'b'); break;
            case SDL_CONTROLLER_BUTTON_X:          menu_key(s, 'c'); break;
            case SDL_CONTROLLER_BUTTON_START:      menu_key(s, 's'); break;
            case SDL_CONTROLLER_BUTTON_BACK: case SDL_CONTROLLER_BUTTON_GUIDE: menu_key(s, 'e'); break;
            default: break;
            }
            break;
        case SDL_CONTROLLERDEVICEADDED: open_pads(s); break;
        case SDL_CONTROLLERDEVICEREMOVED:
            for (int p = 0; p < 2; p++)                 /* the other player keeps theirs */
                if (s->pad[p] && !SDL_GameControllerGetAttached(s->pad[p])) {
                    SDL_GameControllerClose(s->pad[p]);
                    s->pad[p] = NULL;
                }
            open_pads(s);
            break;
        }
    }
#ifdef __EMSCRIPTEN__                                   /* the browser leaves fullscreen by itself (Esc) */
    s->fullscreen = (SDL_GetWindowFlags(s->window) & SDL_WINDOW_FULLSCREEN) != 0;
#endif
}

/* The width that fills the window (nmd_set_fit_width): its proportion x 224 lines, a
 * multiple of 16, 320 below 336, at most NMD_WIDTH_MAX & ~15. */
static unsigned fit_width(const nmd_sdl *s)
{
    int ow, oh;
    if (SDL_GetRendererOutputSize(s->renderer, &ow, &oh) != 0 || oh <= 0) return 0;
    unsigned w = (unsigned)((224.0 * ow / oh + 8) / 16) * 16, max = NMD_WIDTH_MAX & ~15u;
    return w < 336 ? 320 : w > max ? max : w;
}

/* The picture behind the menu: averaged down to a quarter of the console's size, then
 * blurred twice with a 3 x 3 box; drawn stretched with linear filtering (soft). Its
 * highlights are compressed (above 96 of luma, a third as steep) and the black drawn over
 * it (blur_dim) is set from its mean luma: 47% for a usual picture, more for a bright one
 * (a white flash, a special stage), so the menu's backdrop stays as dark and as muted
 * whatever is playing. */
static void draw_blur(nmd_sdl *s, const uint32_t *argb, int width, int height, int w1, int h1)
{
    unsigned stride = nmd_framebuffer_stride();
    int bw = w1 / 4, bh = h1 / 4, kx = width / w1, ky = height / h1;
    if (bw < 1 || bh < 1) return;
    if (bw != s->blur_w || bh != s->blur_h || !s->blur_tex) {
        if (s->blur_tex) SDL_DestroyTexture(s->blur_tex);
        s->blur_tex = SDL_CreateTexture(s->renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, bw, bh);
        if (!s->blur_tex) return;
        SDL_SetTextureScaleMode(s->blur_tex, SDL_ScaleModeLinear);
        s->blur_w = bw;
        s->blur_h = bh;
    }
    static float img[2][(NMD_INTERLACE_WIDTH / 4 + 2) * (240 / 4 + 2)][3];
    if (bw > NMD_INTERLACE_WIDTH / 4 + 2 || bh > 240 / 4 + 2) return;
    for (int y = 0; y < bh; y++)
        for (int x = 0; x < bw; x++) {
            float sum[3] = { 0, 0, 0 };
            for (int j = 0; j < 4; j++)                 /* every console pixel of the block */
                for (int i = 0; i < 4; i++) {
                    uint32_t c = argb[(size_t)((y * 4 + j) * ky) * stride + (unsigned)((x * 4 + i) * kx)];
                    sum[0] += (float)(c >> 16 & 255); sum[1] += (float)(c >> 8 & 255); sum[2] += (float)(c & 255);
                }
            for (int c = 0; c < 3; c++) img[0][y * bw + x][c] = sum[c] / 16.0f;
        }
    for (int pass = 0; pass < 2; pass++) {
        float (*a)[3] = img[pass & 1], (*b)[3] = img[(pass + 1) & 1];
        for (int y = 0; y < bh; y++)
            for (int x = 0; x < bw; x++) {
                float sum[3] = { 0, 0, 0 };
                int n = 0;
                for (int j = -1; j <= 1; j++)
                    for (int i = -1; i <= 1; i++) {
                        int X = x + i, Y = y + j;
                        if (X < 0 || Y < 0 || X >= bw || Y >= bh) continue;
                        for (int c = 0; c < 3; c++) sum[c] += a[Y * bw + X][c];
                        n++;
                    }
                for (int c = 0; c < 3; c++) b[y * bw + x][c] = sum[c] / (float)n;
            }
    }
    double mean = 0;
    for (int i = 0; i < bw * bh; i++) {                 /* highlights compressed, saturation kept */
        float *c = img[0][i];
        float l = 0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2];
        if (l > 96.0f) {
            float m = (96.0f + (l - 96.0f) / 3.0f) / l;
            for (int j = 0; j < 3; j++) c[j] *= m;
            l *= m;
        }
        mean += l;
    }
    mean /= (double)(bw * bh);
    float dim = 120.0f / 255.0f, target = 55.0f;        /* the backdrop's mean luma at most */
    if (mean > 0 && 1.0 - target / mean > dim) dim = (float)(1.0 - target / mean);
    s->blur_dim = dim > 0.85f ? 0.85f : dim;
    void *pixels;
    int pitch;
    if (SDL_LockTexture(s->blur_tex, NULL, &pixels, &pitch) != 0) return;
    for (int y = 0; y < bh; y++) {
        uint32_t *row = (uint32_t *)((uint8_t *)pixels + (size_t)y * (size_t)pitch);
        for (int x = 0; x < bw; x++) {
            const float *c = img[0][y * bw + x];
            row[x] = 0xFF000000u | (uint32_t)c[0] << 16 | (uint32_t)c[1] << 8 | (uint32_t)c[2];
        }
    }
    SDL_UnlockTexture(s->blur_tex);
}

/*
 * The game's collision boxes (nmd_game.boxes; H or Graphic options' "Collision boxes") over
 * the picture: each filled faintly and outlined in its kind's colour, the player's green, an
 * enemy's orange, an item's yellow, what hurts red, the rest violet. The boxes are in the
 * view's pixels (w1 x h1 the console's picture: the view in its middle when it is wider),
 * drawn in the window's own pixels so the outlines stay one pixel thin at any scale.
 */
static void draw_boxes(nmd_sdl *s, int w1, int h1)
{
    static nmd_box box[256];
    int n = s->boxes(box, 256);
    if (n <= 0) return;
    static const uint8_t col[5][3] = { { 60, 230, 90 }, { 255, 150, 40 }, { 255, 225, 60 }, { 255, 50, 50 }, { 190, 110, 255 } };
    SDL_Renderer *r = s->renderer;
    SDL_Rect vp;
    float sx, sy;
    SDL_RenderGetViewport(r, &vp);                     /* the picture's place in the window */
    SDL_RenderGetScale(r, &sx, &sy);
    int lw = w1 > 320 ? w1 : 320, view = w1 >= 320 ? 320 : w1;
    float kx = (float)lw / (float)w1, off = (float)(w1 - view) / 2;   /* H32: stretched to 320 */
    SDL_RenderSetLogicalSize(r, 0, 0);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    float ox = (float)vp.x * sx, oy = (float)vp.y * sy, px = kx * sx, py = sy;
    for (int i = 0; i < n; i++) {
        int k = box[i].kind >= 0 && box[i].kind < 5 ? box[i].kind : NMD_BOX_SPECIAL;
        SDL_FRect b = { ox + ((float)box[i].x + off) * px, oy + (float)box[i].y * py,
                        (float)box[i].w * px, (float)box[i].h * py };
        SDL_SetRenderDrawColor(r, col[k][0], col[k][1], col[k][2], 50);
        SDL_RenderFillRectF(r, &b);
        SDL_SetRenderDrawColor(r, col[k][0], col[k][1], col[k][2], 230);
        SDL_RenderDrawRectF(r, &b);
    }
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
    SDL_RenderSetLogicalSize(r, lw, h1);
}

/* The texture to dst when its lines do not fit the window's a whole number of times (448 in
 * 1120): enlarged past it with whole pixels, then drawn at its size with linear filtering, so
 * that no line is thicker than another. */
static void copy_even(nmd_sdl *s, const SDL_Rect *src, const SDL_Rect *dst)
{
    SDL_Renderer *r = s->renderer;
    float sx, sy;
    SDL_RenderGetScale(r, &sx, &sy);
    int pw = (int)((float)dst->w * sx + 0.5f), ph = (int)((float)dst->h * sy + 0.5f);
    int w = (pw + src->w - 1) / src->w * src->w, h = (ph + src->h - 1) / src->h * src->h;
    if (w == pw && h == ph) { SDL_RenderCopy(r, s->texture, src, dst); return; }
    if (!s->even_tex || w != s->even_w || h != s->even_h) {
        if (s->even_tex) SDL_DestroyTexture(s->even_tex);
        s->even_tex = SDL_CreateTexture(r, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, w, h);
        if (s->even_tex) SDL_SetTextureScaleMode(s->even_tex, SDL_ScaleModeLinear);
        s->even_w = w;
        s->even_h = h;
    }
    if (!s->even_tex || SDL_SetRenderTarget(r, s->even_tex) != 0) { SDL_RenderCopy(r, s->texture, src, dst); return; }
    SDL_RenderCopy(r, s->texture, src, NULL);
    SDL_SetRenderTarget(r, NULL);                       /* the logical size and viewport come back */
    SDL_RenderCopy(r, s->even_tex, NULL, dst);
}

static void draw(nmd_sdl *s, const uint32_t *argb, int width, int height)
{
    unsigned fit = fit_width(s);
    nmd_set_fit_width(fit);
    /* width x height: the picture as given (a smoothing scale k makes it k times the
     * console's, both fields of an interlaced one twice its lines); tex_w x tex_h: the
     * console's size (the logical size, the menu's). */
    int w1, h1;
    nmd_framebuffer_view(&w1, &h1);
    bool sides = w1 > (int)NMD_WIDTH_MAX;               /* two views side by side: the window as it is */
    if (width != s->tx_w || height != s->tx_h) {
        if (s->texture) SDL_DestroyTexture(s->texture);
        s->texture = SDL_CreateTexture(s->renderer, SDL_PIXELFORMAT_ARGB8888,
                                       SDL_TEXTUREACCESS_STREAMING, width, height);
        s->tx_w = width;
        s->tx_h = height;
    }
    if (w1 != s->tex_w || h1 != s->tex_h) {
        int ks = s->tex_w ? window_scale(s) : 0;         /* a new width (widescreen): the same scale */
        bool wider = s->tex_w && !sides && s->tex_w <= (int)NMD_WIDTH_MAX && (w1 > 320 ? w1 : 320) != (s->tex_w > 320 ? s->tex_w : 320) &&
                     (unsigned)(w1 > 320 ? w1 : 320) != fit;   /* not when it follows the window */
        s->tex_w = w1;
        s->tex_h = h1;
        if (wider && ks) set_window_scale(s, ks);
        SDL_RenderSetLogicalSize(s->renderer, w1 > 320 ? w1 : 320, h1);   /* H32 stretched to 320 */
    }
    uint64_t t0 = SDL_GetPerformanceCounter();
    SDL_UpdateTexture(s->texture, NULL, argb, (int)(nmd_framebuffer_stride() * sizeof *argb));
    SDL_RenderClear(s->renderer);
    int lw = w1 > 320 ? w1 : 320;
    SDL_Rect src = { 0, 0, width, height }, dst = { 0, 0, lw, h1 };
    if (height / h1 == 2 && width == w1) copy_even(s, &src, &dst);
    else SDL_RenderCopy(s->renderer, s->texture, &src, &dst);
    if (s->show_boxes && s->boxes && !sides && (!s->menu_open || s->bar_live)) draw_boxes(s, w1, h1);
    float pb = s->menu_open && s->menu_page ? bar_progress(s) : 0, fade = 0;
    if (s->menu_open && pb < 1)                         /* the overlay fading in (out into the bar) */
        fade = ease(open_age(s), 0, 0.25) * (1 - pb);
    else if (!s->menu_open && s->close_t0) {            /* closed: fading out */
        double t = (double)(SDL_GetPerformanceCounter() - s->close_t0) / (double)SDL_GetPerformanceFrequency();
        fade = 1 - ease(t, 0, 0.16);
        if (fade <= 0) s->close_t0 = 0;
    }
    if (fade > 0) {                                     /* behind the menu: the picture blurred, */
        s->blur_dim = 120.0f / 255.0f;                  /* draw_blur sets it from the picture */
        draw_blur(s, argb, width, height, w1, h1);
        if (s->blur_tex) {                              /* zooming out to rest as it comes in */
            float z = 1 + 0.06f * (1 - fade);
            SDL_FRect zd = { (float)lw * (1 - z) / 2, (float)h1 * (1 - z) / 2, (float)lw * z, (float)h1 * z };
            SDL_SetTextureBlendMode(s->blur_tex, SDL_BLENDMODE_BLEND);
            SDL_SetTextureAlphaMod(s->blur_tex, (Uint8)(255 * fade));
            SDL_RenderCopyF(s->renderer, s->blur_tex, NULL, &zd);
        }
        SDL_SetRenderDrawBlendMode(s->renderer, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(s->renderer, 0, 0, 0, (Uint8)(255 * s->blur_dim * fade));   /* darker */
        SDL_RenderFillRect(s->renderer, NULL);
        SDL_SetRenderDrawBlendMode(s->renderer, SDL_BLENDMODE_NONE);
    }
    if (hud_on()) draw_hud(s);                          /* Caps Lock on: the HUD */
    if (s->menu_open) draw_menu(s);
    else if (s->save_msg[0] && SDL_GetPerformanceCounter() < s->save_msg_until) draw_toast(s);
    s->fd_upload = SDL_GetPerformanceCounter() - t0;
    if (s->shot_path[0] && s->menu_open && menu_age(s) >= s->shot_age) {   /* NMD_MENU_SHOT */
        int ow, oh;
        SDL_RenderSetLogicalSize(s->renderer, 0, 0);
        SDL_GetRendererOutputSize(s->renderer, &ow, &oh);
        SDL_Surface *shot = SDL_CreateRGBSurfaceWithFormat(0, ow, oh, 32, SDL_PIXELFORMAT_ARGB8888);
        if (shot && SDL_RenderReadPixels(s->renderer, NULL, SDL_PIXELFORMAT_ARGB8888, shot->pixels, shot->pitch) == 0)
            SDL_SaveBMP(shot, s->shot_path);
        if (shot) SDL_FreeSurface(shot);
        s->shot_path[0] = 0;
        s->quit = true;
    }
    uint64_t tp = SDL_GetPerformanceCounter();
    show(s);
    s->present_ticks = SDL_GetPerformanceCounter() - tp;   /* how long it waited (VSync) */
}

static void pace(nmd_sdl *s, const uint32_t *argb, int width, int height);

static void present(void *user, uint64_t frame, const uint32_t *argb, int width, int height)
{
    (void)frame;
    nmd_sdl *s = user;
    uint64_t now = SDL_GetPerformanceCounter();
    if (s->resumed) {                                   /* the engine's work for this frame */
        s->fd_cost_ms[s->fd_cost_i++ % 60] = (double)(now - s->resumed) * 1000.0 / (double)SDL_GetPerformanceFrequency();
        s->work += now - s->resumed;
        s->work_total += now - s->resumed;
        s->frames_total++;
    }
    measure_fps(s);
    pace(s, argb, width, height);
    s->resumed = SDL_GetPerformanceCounter();
}

/*
 * Frame delay, with VSync pacing: the present just returned at a refresh. Waiting here
 * for most of the refresh period, then reading the pad and computing the next frame
 * (~1 ms) just before the next refresh, shows a press up to a period sooner. The wait is
 * the period less the costliest frame of the last 60 (engine work and upload, x1.5) and a
 * margin; a refresh missed (a frame shown twice) adds 1 ms to the margin, 10 s without one
 * takes 0.5 ms off (down to 2 ms).
 */
static void frame_delay(nmd_sdl *s, uint64_t now)
{
    uint64_t freq = SDL_GetPerformanceFrequency();
    double period_ms = s->display_hz > 0 ? 1000.0 / s->display_hz : s->frame_s * 1000.0;
    if (s->fd_vblank) {
        double since = (double)(now - s->fd_vblank) * 1000.0 / (double)freq;
        /* since the last frame's last present: vsync_every refreshes when none is missed */
        if (since > period_ms * (s->vsync_every - 1 + 1.5)) {   /* missed a refresh */
            s->fd_misses++;
            s->fd_good = 0;
            if (s->fd_margin_ms < period_ms - 2) s->fd_margin_ms += 1.0;
        } else if (++s->fd_good >= 600 && s->fd_margin_ms > 2.0) {
            s->fd_good = 0;
            s->fd_margin_ms -= 0.5;
        }
    }
    s->fd_vblank = now;
    s->fd_delay_ms = 0;
#ifdef __EMSCRIPTEN__
    s->fd_on = false;                                   /* not in a browser (F, with the HUD) */
#endif
    if (!s->fd_on) return;
    double cost = 0;
    for (int i = 0; i < 60; i++) if (s->fd_cost_ms[i] > cost) cost = s->fd_cost_ms[i];
    cost = cost * 1.5 + (double)s->fd_upload * 1000.0 / (double)freq;
    double wait = period_ms - cost - s->fd_margin_ms;
    if (wait < 1.0) return;
    s->fd_delay_ms = wait;
    hold_until(s, now + (uint64_t)(wait / 1000.0 * (double)freq));
    handle_events(s);                                   /* the pad as it is now */
}

/* Show the frame, handle events and pause, then wait for the frame's time slot. */
static void pace(nmd_sdl *s, const uint32_t *argb, int width, int height)
{
    /* NMD_MENU_SHOT=FRAME:FILE.bmp[:load=N][:save][:page=1|2][:t=SECONDS] (development: the
     * menu's look without a display): slot N loaded 60 frames before; at that frame (save
     * to slot 1 first), the menu opens; its picture at that age (0.6 s by default) is saved
     * and the player quits. */
    static bool shot_parsed;
    static long shot_frame = -1;
    static int shot_page, shot_load;
    static bool shot_save, shot_bar;
    if (!shot_parsed) {
        shot_parsed = true;
        const char *e = getenv("NMD_MENU_SHOT");
        if (e) {
            char buf[600], *part[8];
            int parts = 0;
            snprintf(buf, sizeof buf, "%s", e);
            for (char *p = buf; p && parts < 8;) {      /* the fields between ':' */
                part[parts++] = p;
                p = strchr(p, ':');
                if (p) *p++ = 0;
            }
            if (parts > 0) shot_frame = atol(part[0]);
            if (parts > 1) snprintf(s->shot_path, sizeof s->shot_path, "%s", part[1]);
            s->shot_age = 0.6;
            for (int i = 2; i < parts; i++) {
                if (!strcmp(part[i], "save")) shot_save = true;
                else if (!strncmp(part[i], "page=", 5)) shot_page = atoi(part[i] + 5);
                else if (!strncmp(part[i], "t=", 2)) s->shot_age = atof(part[i] + 2);
                else if (!strncmp(part[i], "load=", 5)) shot_load = atoi(part[i] + 5);
                else if (!strcmp(part[i], "bar")) shot_bar = true;
            }
        }
    }
    if (shot_load && shot_frame >= 60 && (long)s->frames_total == shot_frame - 60 && s->save_base[0]) {
        s->save_slot = shot_load;                       /* load=N: that slot 60 frames before */
        savestate(s, true);
        s->save_msg[0] = 0;
    }
    if (shot_frame >= 0 && (long)s->frames_total == shot_frame) {
        if (shot_save && s->save_base[0]) { s->save_slot = 1; savestate(s, false); s->save_msg[0] = 0; }
        menu_open(s);
        if (shot_page == 1 || shot_page == 2) {
            s->menu_page = shot_page;
            menu_item it[96];
            int n = menu_items(s, it);
            s->menu_sel = menu_next(it, n, -1, 1);
            if (shot_bar) menu_key(s, 'c');             /* bar: the reduced bar (animated from now) */
        }
    }
    draw(s, argb, width, height);
    handle_events(s);
    menu_pointer(s);
    if (s->bar_live) {                                  /* the bar while the game runs: */
        if (!menu_allowed(s)) menu_close(s);            /* a screen without the menu: gone */
        else read_status(s);                            /* the status as it is now */
    }
    while ((s->paused || (s->menu_open && !s->bar_live)) && !s->quit) {   /* P or the menu: hold the game */
#ifndef __EMSCRIPTEN__
        SDL_Delay(16);                                  /* a browser: drawing waits */
#endif
        handle_events(s);
        if (s->redraw) {                                /* an option changed: its effect shown */
            s->redraw = false;
            nmd_render_again();
            argb = nmd_framebuffer(&width, &height);
        }
        draw(s, argb, width, height);
        menu_pointer(s);
    }
    menu_pointer(s);
    if (!s->menu_open) {                                /* the menu closed: the HUD drawn again */
        nmd_set_overlay_hidden(false);
        nmd_set_status_hidden(false);
    }
    s->redraw = false;
    const uint8_t *keys = SDL_GetKeyboardState(NULL);
    uint64_t freq = SDL_GetPerformanceFrequency(), now = SDL_GetPerformanceCounter();
    uint64_t step = (uint64_t)(s->frame_s * (double)freq);
    bool ff = keys[SDL_SCANCODE_TAB] != 0;
    if (ff != s->fast_forward) {                        /* no VSync while fast-forwarding */
        s->fast_forward = ff;
        set_vsync(s, s->vsync && !ff);
    }
    if (ff) { s->next = now; return; }
    if (s->vsync_paces) {                               /* SDL_RenderPresent waited for it */
        /* Unless it does not (macOS: the window hidden, occluded, on another desktop):
         * three frames in a row well inside the refresh period, and the clock holds each
         * frame to the period until a present waits again. */
        double period = s->display_hz > 0 ? 1.0 / s->display_hz : s->frame_s;   /* a refresh */
        bool fast = s->fd_vblank && now - s->fd_vblank < (uint64_t)(period * 0.85 * (double)freq);
        s->unwaited_streak = fast ? s->unwaited_streak + 1 : 0;
        if (s->unwaited && s->present_ticks > (uint64_t)(period * 0.25 * (double)freq)) s->unwaited = false;
        else if (s->unwaited_streak >= 3) s->unwaited = true;
        if (s->unwaited) {
            s->fd_vblank = hold_until(s, s->fd_vblank + (uint64_t)(s->frame_s * (double)freq));
            s->next = 0;
            return;
        }
        for (int i = 1; i < s->vsync_every; i++) draw(s, argb, width, height);   /* the same frame again */
        if (s->vsync_every > 1) now = SDL_GetPerformanceCounter();
        s->next = 0;
        frame_delay(s, now);
        return;
    }
    if (s->next == 0 || now > s->next + 4 * step) s->next = now;   /* late: resynchronise */
    s->next += step;
    hold_until(s, s->next);
}

static void push_audio(void *user, const int16_t *in, size_t frames)
{
    nmd_sdl *s = user;
    if (!s->audio || s->fast_forward || s->paused || s->muted || frames == 0) {
        s->audio_live = false;                          /* the next start is not a gap */
        return;
    }
    double depth = s->audio_rate * s->audio_target_s;
    double queued = SDL_GetQueuedAudioSize(s->audio) / 4.0;
    s->audio_ms = queued * 1000.0 / s->audio_rate;
    if (s->audio_ms < s->audio_min_ms) s->audio_min_ms = s->audio_ms;
    if (queued > 3 * depth && s->audio_live) {          /* too deep: skip this frame's samples */
        s->audio_dropped++;
        return;
    }
    uint64_t now = SDL_GetPerformanceCounter(), freq = SDL_GetPerformanceFrequency();
    if (!s->audio_live || !s->audio_calm_t) s->audio_calm_t = now;
    else if (now - s->audio_calm_t > (uint64_t)(AUDIO_CALM_S * (double)freq) &&
             s->audio_target_s > s->audio_base_s + 1e-9) {   /* calm for a while: back down */
        s->audio_target_s -= AUDIO_DEPTH_STEP_S;
        if (s->audio_target_s < s->audio_base_s) s->audio_target_s = s->audio_base_s;
        depth = s->audio_rate * s->audio_target_s;
        s->audio_calm_t = now;
    }
    if (queued == 0) {                                  /* ran dry (or starting): that much silence */
        if (s->audio_live) {
            s->audio_dry++;
            s->audio_calm_t = now;
            if (s->audio_target_s + AUDIO_DEPTH_STEP_S <= AUDIO_DEPTH_MAX_S + 1e-9) {
                s->audio_target_s += AUDIO_DEPTH_STEP_S;            /* this machine needs more */
                depth = s->audio_rate * s->audio_target_s;
            }
        }
        s->audio_live = true;
        size_t n = (size_t)depth;
        int16_t *z = calloc(n * 2, sizeof *z);
        if (z) { SDL_QueueAudio(s->audio, z, (uint32_t)(n * 4)); free(z); }
        queued = (double)n;
    }
    double adj = (depth - queued) / depth * AUDIO_MAX_ADJ;
    if (adj > AUDIO_MAX_ADJ) adj = AUDIO_MAX_ADJ;
    if (adj < -AUDIO_MAX_ADJ) adj = -AUDIO_MAX_ADJ;
    size_t out = (size_t)lround((double)frames * (1.0 + adj));
    if (out < 1) out = 1;
    if (out > s->abuf_cap) {
        int16_t *b = realloc(s->abuf, out * 2 * sizeof *b);
        if (!b) return;
        s->abuf = b;
        s->abuf_cap = out;
    }
    for (size_t i = 0; i < out; i++) {                 /* linear, end to end */
        double pos = out > 1 ? (double)i * (double)(frames - 1) / (double)(out - 1) : 0;
        size_t j = (size_t)pos;
        double f = pos - (double)j;
        size_t k = j + 1 < frames ? j + 1 : j;
        for (int c = 0; c < 2; c++)
            s->abuf[i * 2 + c] = (int16_t)lround(in[j * 2 + c] * (1 - f) + in[k * 2 + c] * f);
    }
    SDL_QueueAudio(s->audio, s->abuf, (uint32_t)(out * 4));
}

static void open_audio(nmd_sdl *s)
{
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        fprintf(stderr, "nativemd: no sound (SDL audio: %s)\n", SDL_GetError());
        return;
    }
    SDL_AudioSpec want = { .freq = AUDIO_RATE, .format = AUDIO_S16SYS, .channels = 2,
                           .samples = AUDIO_DEVICE_SAMPLES }, have;
    s->audio = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (!s->audio) {
        fprintf(stderr, "nativemd: no sound (%s)\n", SDL_GetError());
        return;
    }
    s->audio_rate = (unsigned)have.freq;
    s->audio_device_samples = have.samples;
    s->audio_min_ms = s->audio_min_shown = 1e9;
    s->audio_target_s = AUDIO_DEPTH_S;
    const char *ms = getenv("NMD_AUDIO_MS");                /* a starting depth of one's own */
    if (ms && atoi(ms) >= 5 && atoi(ms) <= 200) s->audio_target_s = atoi(ms) / 1000.0;
    s->audio_base_s = s->audio_target_s;
    SDL_PauseAudioDevice(s->audio, 0);
}

/* The keyboard as a pad: the game's only player, or in a two-player game (nmd_game.two_players)
 * each at a side, the buttons at the left hand and the directions at the right one. By place
 * on the keyboard, as a US one names it. *start apart: the menu's for the first player. */
static uint16_t keyboard_pad(int player, bool two, bool *start)
{
    static const struct { uint8_t key; uint16_t button; } keys[3][10] = {
        { { SDL_SCANCODE_UP, NMD_PAD_UP }, { SDL_SCANCODE_DOWN, NMD_PAD_DOWN }, { SDL_SCANCODE_LEFT, NMD_PAD_LEFT },
          { SDL_SCANCODE_RIGHT, NMD_PAD_RIGHT }, { SDL_SCANCODE_A, NMD_PAD_A }, { SDL_SCANCODE_S, NMD_PAD_B },
          { SDL_SCANCODE_D, NMD_PAD_C }, { SDL_SCANCODE_Z, NMD_PAD_X }, { SDL_SCANCODE_X, NMD_PAD_Y },
          { SDL_SCANCODE_C, NMD_PAD_Z } },              /* X, Y, Z: io.c has no 6-button protocol yet */
        { { SDL_SCANCODE_R, NMD_PAD_UP }, { SDL_SCANCODE_F, NMD_PAD_DOWN }, { SDL_SCANCODE_D, NMD_PAD_LEFT },
          { SDL_SCANCODE_G, NMD_PAD_RIGHT }, { SDL_SCANCODE_Q, NMD_PAD_A }, { SDL_SCANCODE_A, NMD_PAD_B },
          { SDL_SCANCODE_Z, NMD_PAD_C }, { SDL_SCANCODE_W, NMD_PAD_X }, { SDL_SCANCODE_S, NMD_PAD_Y },
          { SDL_SCANCODE_X, NMD_PAD_Z } },
        { { SDL_SCANCODE_UP, NMD_PAD_UP }, { SDL_SCANCODE_DOWN, NMD_PAD_DOWN }, { SDL_SCANCODE_LEFT, NMD_PAD_LEFT },
          { SDL_SCANCODE_RIGHT, NMD_PAD_RIGHT }, { SDL_SCANCODE_J, NMD_PAD_A }, { SDL_SCANCODE_K, NMD_PAD_B },
          { SDL_SCANCODE_L, NMD_PAD_C }, { SDL_SCANCODE_U, NMD_PAD_X }, { SDL_SCANCODE_I, NMD_PAD_Y },
          { SDL_SCANCODE_O, NMD_PAD_Z } },
    };
    if (player && !two) return 0;
    const uint8_t *k = SDL_GetKeyboardState(NULL);
    uint16_t b = 0;
    for (int i = 0; i < 10; i++)
        if (k[keys[two ? 1 + player : 0][i].key]) b |= keys[two ? 1 + player : 0][i].button;
    bool fullscreen_combo = (SDL_GetModState() & (KMOD_ALT | KMOD_GUI)) != 0;
    if (two && !player) *start |= k[SDL_SCANCODE_1] != 0;
    else *start |= (k[SDL_SCANCODE_RETURN] || k[SDL_SCANCODE_KP_ENTER]) && !fullscreen_combo;
    return b;
}

static uint16_t controller_pad(SDL_GameController *c, bool *start)
{
    static const struct { SDL_GameControllerButton from; uint16_t button; } map[] = {
        { SDL_CONTROLLER_BUTTON_DPAD_UP, NMD_PAD_UP }, { SDL_CONTROLLER_BUTTON_DPAD_DOWN, NMD_PAD_DOWN },
        { SDL_CONTROLLER_BUTTON_DPAD_LEFT, NMD_PAD_LEFT }, { SDL_CONTROLLER_BUTTON_DPAD_RIGHT, NMD_PAD_RIGHT },
        { SDL_CONTROLLER_BUTTON_A, NMD_PAD_A }, { SDL_CONTROLLER_BUTTON_B, NMD_PAD_B },
        { SDL_CONTROLLER_BUTTON_X, NMD_PAD_C }, { SDL_CONTROLLER_BUTTON_Y, NMD_PAD_Y },
        { SDL_CONTROLLER_BUTTON_LEFTSHOULDER, NMD_PAD_X }, { SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, NMD_PAD_Z },
        { SDL_CONTROLLER_BUTTON_BACK, NMD_PAD_MODE },
    };
    if (!c) return 0;
    const int dead = 12000;
    int ax = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTX);
    int ay = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTY);
    uint16_t b = (uint16_t)((ay < -dead ? NMD_PAD_UP : ay > dead ? NMD_PAD_DOWN : 0) |
                            (ax < -dead ? NMD_PAD_LEFT : ax > dead ? NMD_PAD_RIGHT : 0));
    for (size_t i = 0; i < sizeof map / sizeof *map; i++)
        if (SDL_GameControllerGetButton(c, map[i].from)) b |= map[i].button;
    if (SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_START)) *start = true;
    return b;
}

static uint16_t poll_pad(void *user, int port, uint64_t frame)
{
    (void)frame;
    nmd_sdl *s = user;
    if (port < 0 || port > 1) return 0;
    if (s->menu_open && !s->bar_live) { s->suppress_pad2 = true; return 0; }
    bool start = false;
    uint16_t b = keyboard_pad(port, two_players(s), &start);
    b |= controller_pad(s->pad[port], &start);
    if (port == 1) {                                    /* the second player: Start is the game's */
        if (start) b |= NMD_PAD_START;
        if (!b) s->suppress_pad2 = false;               /* after the menu: until all released */
        return s->suppress_pad2 ? 0 : b;
    }
    /* Start (Enter) and the menu. "hold START": held half a second it opens the menu (the
     * game never sees it); let go sooner, the game gets Start for 4 frames from then.
     * "START": a press opens the menu (C on its main page gives the game one). */
    uint64_t now = SDL_GetPerformanceCounter(), half = SDL_GetPerformanceFrequency() / 2;
    if (s->bar_live) {                                  /* the bar with the game running: START and C */
        b &= (uint16_t)~NMD_PAD_C;                      /* are the bar's (the events), never the game's */
        s->start_was_down = start;
        s->start_t0 = start ? ~0ull : 0;
    } else if (!menu_allowed(s)) {                             /* no menu now (the game's logo, title): */
        if (start) b |= NMD_PAD_START;                  /* Start is the game's, as it is held */
        s->start_was_down = start;                      /* held on into a screen with the menu: */
        s->start_t0 = start ? ~0ull : 0;                /* neither opens it nor taps */
    } else if (s->menu_start_tap) {
        if (start && !s->start_was_down && !s->suppress_pad) { menu_open(s); s->start_was_down = true; return 0; }
        s->start_was_down = start;
    } else if (start) {
        if (!s->start_t0) s->start_t0 = now;
        else if (s->start_t0 != ~0ull && now - s->start_t0 >= half && !s->suppress_pad) {
            s->start_t0 = ~0ull;                        /* opened: its release is not a tap */
            menu_open(s);
            return 0;
        }
    } else {
        if (s->start_t0 && s->start_t0 != ~0ull && !s->suppress_pad) s->start_pulse = 4;   /* a tap */
        s->start_t0 = 0;
    }
    if (s->suppress_pad) {                              /* after the menu: until all released */
        if (b || start) return 0;                       /* (a pulse waits: it is not held) */
        s->suppress_pad = false;
    }
    if (s->start_pulse > 0) { b |= NMD_PAD_START; s->start_pulse--; }
    return b;
}

static uint64_t time_us(void *user)
{
    (void)user;
    return SDL_GetPerformanceCounter() * 1000000u / SDL_GetPerformanceFrequency();
}

#ifdef __EMSCRIPTEN__
#define WINDOW_FLAGS SDL_WINDOW_ALLOW_HIGHDPI           /* the canvas at the display's own pixels */
#else
#define WINDOW_FLAGS 0
#endif

nmd_sdl *nmd_sdl_open(const char *title, const char *region, int scale, bool fullscreen, bool vsync,
                      nmd_video video)
{
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS) != 0) {
        fprintf(stderr, "nativemd: SDL_Init: %s\n", SDL_GetError());
        return NULL;
    }
    nmd_sdl *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    if (scale < 1) scale = 3;
#ifdef __EMSCRIPTEN__
    SDL_SetHint(SDL_HINT_EMSCRIPTEN_ASYNCIFY, "0");     /* SDL does not wait by itself: show() does */
    web_measure_refresh(s);
#endif
    s->frame_s = video == NMD_VIDEO_PAL ? 1.0 / 49.701 : 1.0 / 59.922;
    s->window = SDL_CreateWindow(title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                 320 * scale, 224 * scale, SDL_WINDOW_RESIZABLE | WINDOW_FLAGS);
    if (!s->window) {
        fprintf(stderr, "nativemd: SDL_CreateWindow: %s\n", SDL_GetError());
        free(s);
        return NULL;
    }
    s->renderer = SDL_CreateRenderer(s->window, -1, SDL_RENDERER_ACCELERATED);
    if (!s->renderer) s->renderer = SDL_CreateRenderer(s->window, -1, SDL_RENDERER_SOFTWARE);
    if (!s->renderer) {
        fprintf(stderr, "nativemd: SDL_CreateRenderer: %s\n", SDL_GetError());
        SDL_DestroyWindow(s->window);
        free(s);
        return NULL;
    }
    /* No text input: SDL starts it by default, and on macOS holding a letter key (A / S / D
     * are pad buttons) then opens the accent picker, which takes the keyboard's focus. */
    SDL_StopTextInput();
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "nearest");
    SDL_RenderSetIntegerScale(s->renderer, SDL_FALSE);
    snprintf(s->title, sizeof s->title, "%s", title);
    for (int i = 0; i < 7 && region && region[i]; i++)
        s->region[i] = (char)(region[i] >= 'a' && region[i] <= 'z' ? region[i] - 32 : region[i]);
    if (!strcmp(s->region, "US")) snprintf(s->region, sizeof s->region, "USA");
    else if (!strcmp(s->region, "JP")) snprintf(s->region, sizeof s->region, "Japan");
    else if (!strcmp(s->region, "EU")) snprintf(s->region, sizeof s->region, "Europe");
    s->vsync = vsync;
    update_vsync(s);
    if (fullscreen) toggle_fullscreen(s);
    open_pads(s);
    open_audio(s);
    s->fd_margin_ms = 2.0;
    const char *fd = getenv("NMD_FRAME_DELAY");
    s->fd_on = !(fd && !strcmp(fd, "0"));
#ifdef __EMSCRIPTEN__
    s->fd_on = false;
#endif
    the_host = s;
    return s;
}

/* The host's settings kept between runs (play's options file). */
static const char *const setting_keys[] = { "scale", "fullscreen", "vsync", "frame-delay", "statistics", "slot", "menu-start",
                                            "smoothing" };

const char *nmd_sdl_setting_key(int i)
{
    return i >= 0 && i < (int)(sizeof setting_keys / sizeof *setting_keys) ? setting_keys[i] : NULL;
}

bool nmd_sdl_get_setting(nmd_sdl *s, const char *key, char *value, size_t size)
{
    int v;
    if      (!strcmp(key, "scale"))       v = window_scale(s);
    else if (!strcmp(key, "fullscreen"))  v = s->fullscreen;
    else if (!strcmp(key, "vsync"))       v = s->vsync;
    else if (!strcmp(key, "frame-delay")) v = s->fd_on;
    else if (!strcmp(key, "statistics"))  v = s->hud_mode == 2 ? 1 : s->hud_mode == 1 ? 2 : 0;   /* saved: 1 full (as before), 2 compact */
    else if (!strcmp(key, "menu-start"))  v = s->menu_start_tap;
    else if (!strcmp(key, "slot"))        v = s->save_slot ? s->save_slot : 1;
    else if (!strcmp(key, "smoothing"))   v = nmd_get_smoothing();
    else return false;
    snprintf(value, size, "%d", v);
    return true;
}

bool nmd_sdl_apply_setting(nmd_sdl *s, const char *key, const char *value)
{
    char *end;
    long v = strtol(value, &end, 10);
    if (*end || end == value) return false;
    if      (!strcmp(key, "scale"))       { if (v < 1 || v > 8) return false; if (v != window_scale(s)) set_window_scale(s, (int)v); }
    else if (!strcmp(key, "fullscreen"))  { if ((v != 0) != s->fullscreen) toggle_fullscreen(s); }
    else if (!strcmp(key, "vsync"))       { s->vsync = v != 0; update_vsync(s); }
#ifndef __EMSCRIPTEN__
    else if (!strcmp(key, "frame-delay")) s->fd_on = v != 0;
#endif
    else if (!strcmp(key, "statistics"))  s->hud_mode = v == 1 ? 2 : v == 2 ? 1 : 0;
    else if (!strcmp(key, "menu-start"))  s->menu_start_tap = v != 0;
    else if (!strcmp(key, "slot"))        { if (v < 1 || v > SAVE_SLOTS) return false; s->save_slot = (int)v; }
    else if (!strcmp(key, "smoothing"))   { if (v < 0 || v > 8) return false; nmd_set_smoothing((int)v); }
    else return false;
    return true;
}

nmd_host nmd_sdl_host(nmd_sdl *s)
{
    nmd_host h = { .user = s, .time_us = time_us, .present_frame = present, .poll_pad = poll_pad,
                   .push_audio = push_audio, .audio_rate = s->audio ? s->audio_rate : AUDIO_RATE };
    return h;
}

bool nmd_sdl_quit_requested(const nmd_sdl *s) { return s->quit; }

bool nmd_sdl_take_menu_closed(nmd_sdl *s)
{
    if (!s->menu_was_open || s->menu_open) return false;
    s->menu_was_open = false;
    return true;
}

void nmd_sdl_set_options(nmd_sdl *s, const nmd_option *options, size_t count)
{
    s->options = options;
    s->option_count = (int)(count > 48 ? 48 : count);
    /* The defaults: the values now, before play applies the saved settings and options. */
    s->def_scale = window_scale(s);
    s->def_fullscreen = s->fullscreen;
    s->def_vsync = s->vsync;
    s->def_fd = s->fd_on;
    s->def_early = nmd_get_early_display();
    s->def_smoothing = nmd_get_smoothing();
    s->def_hud = s->hud_mode;
    s->def_menu_start = s->menu_start_tap;
    for (int i = 0; i < s->option_count; i++) s->opt_def[i] = options[i].get ? options[i].get() : 0;
}

void nmd_sdl_set_window_defaults(nmd_sdl *s, int scale, bool fullscreen, bool vsync, bool early_display)
{
    s->def_scale = scale;
    s->def_fullscreen = fullscreen;
    s->def_vsync = vsync;
    s->def_early = early_display;
}

void nmd_sdl_set_place(nmd_sdl *s, void (*place)(char *out, size_t size)) { s->place = place; }
void nmd_sdl_set_counters(nmd_sdl *s, int (*counters)(nmd_counter *out, int max)) { s->counters = counters; }
void nmd_sdl_set_boxes(nmd_sdl *s, int (*boxes)(nmd_box *out, int max)) { s->boxes = boxes; }
void nmd_sdl_set_two_players(nmd_sdl *s, bool (*two)(void)) { s->two_players = two; }
void nmd_sdl_set_menu_allowed(nmd_sdl *s, bool (*allowed)(void)) { s->menu_allowed = allowed; }
void nmd_sdl_set_status_image(nmd_sdl *s, bool (*status_image)(uint32_t *argb, int max_w, int max_h, int *w, int *h))
{
    s->status_image = status_image;
}
void nmd_sdl_set_place_image(nmd_sdl *s, bool (*place_image)(uint32_t *argb, int max_w, int max_h, int *w, int *h, int *text_y, int *text_h))
{
    s->place_image = place_image;
}

void nmd_sdl_set_savestates(nmd_sdl *s, const char *base)
{
    snprintf(s->save_base, sizeof s->save_base, "%s", base ? base : "");
    if (!s->save_slot) s->save_slot = 1;
}

/* The width that fills the desktop display (as fit_width for the window): for a game whose
 * widescreen starts in "auto", the window opens at the screen's proportion. */
int nmd_sdl_display_fit_width(const nmd_sdl *s)
{
    SDL_DisplayMode m;
    if (SDL_GetDesktopDisplayMode(SDL_GetWindowDisplayIndex(s->window), &m) != 0 || m.h <= 0) return 320;
    unsigned w = (unsigned)((224.0 * m.w / m.h + 8) / 16) * 16, max = NMD_WIDTH_MAX & ~15u;
    return (int)(w < 336 ? 320 : w > max ? max : w);
}

void nmd_sdl_set_width(nmd_sdl *s, int width)
{
    if (width <= 320 || s->fullscreen) return;
    int w, h;
    SDL_GetWindowSize(s->window, &w, &h);
    SDL_SetWindowSize(s->window, w * width / 320, h);
    SDL_SetWindowPosition(s->window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
}

void nmd_sdl_close(nmd_sdl *s)
{
    if (!s) return;
    if (s->frames_total)
        fprintf(stderr, "nativemd: %llu frames; the machine could run %.0f frames per second (%.1fx)\n",
                (unsigned long long)s->frames_total,
                (double)s->frames_total * (double)SDL_GetPerformanceFrequency() / (double)s->work_total,
                (double)s->frames_total * (double)SDL_GetPerformanceFrequency() / (double)s->work_total * s->frame_s);
    if (s->vsync_paces)
        fprintf(stderr, "nativemd: frame delay %s; %u refresh(es) missed, margin %.1f ms\n",
                s->fd_on ? "on" : "off", s->fd_misses, s->fd_margin_ms);
    if (s->audio)
        fprintf(stderr, "nativemd: audio: %u gap(s) (queue ran dry), %u drop(s) (too deep); "
                        "queue aimed at %.0f ms at the end, device buffer %u samples at %u Hz\n",
                s->audio_dry, s->audio_dropped, s->audio_target_s * 1000, s->audio_device_samples, s->audio_rate);
    for (int p = 0; p < 2; p++) if (s->pad[p]) SDL_GameControllerClose(s->pad[p]);
    if (s->audio) SDL_CloseAudioDevice(s->audio);
    free(s->abuf);
    hud_font_free(s->font);
    if (s->texture) SDL_DestroyTexture(s->texture);
    if (s->hand) SDL_FreeCursor(s->hand);
    if (s->renderer) SDL_DestroyRenderer(s->renderer);
    if (s->window) SDL_DestroyWindow(s->window);
    free(s);
    SDL_Quit();
}
