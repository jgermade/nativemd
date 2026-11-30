/* host_null.c - headless host with optional scripted input and WAV output. */
#include "nativemd/host.h"

static void null_present(void *user, uint64_t frame, const uint32_t *argb, int w, int h)
{
    (void)frame; (void)argb; (void)w; (void)h;
    ((nmd_null_host *)user)->frames_presented++;
}

static uint16_t null_poll(void *user, int port, uint64_t frame)
{
    nmd_null_host *s = user;
    if (port < 0 || port > 1 || !s->script[port] || s->script_len[port] == 0) return 0;
    size_t i = frame < s->script_len[port] ? (size_t)frame : s->script_len[port] - 1;
    return s->script[port][i];
}

#define DEFAULT_AUDIO_RATE 48000u

static void put_le(FILE *f, uint32_t v, int bytes)
{
    for (int i = 0; i < bytes; i++) fputc((int)((v >> (8 * i)) & 0xFF), f);
}

static void wav_header(FILE *f, unsigned rate, uint64_t frames)
{
    uint32_t data = (uint32_t)(frames * 4);
    fwrite("RIFF", 1, 4, f); put_le(f, 36 + data, 4); fwrite("WAVE", 1, 4, f);
    fwrite("fmt ", 1, 4, f); put_le(f, 16, 4); put_le(f, 1, 2); put_le(f, 2, 2);
    put_le(f, rate, 4); put_le(f, rate * 4, 4); put_le(f, 4, 2); put_le(f, 16, 2);
    fwrite("data", 1, 4, f); put_le(f, data, 4);
}

static void null_audio(void *user, const int16_t *samples, size_t frames)
{
    nmd_null_host *s = user;
    if (!s->wav) return;
    for (size_t i = 0; i < frames * 2; i++) put_le(s->wav, (uint16_t)samples[i], 2);
    s->wav_frames += frames;
}

static unsigned wav_rate;

bool nmd_null_host_wav_open(nmd_null_host *state, nmd_host *h, const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    wav_rate = h->audio_rate ? h->audio_rate : DEFAULT_AUDIO_RATE;
    wav_header(f, wav_rate, 0);
    state->wav = f;
    state->wav_frames = 0;
    h->push_audio = null_audio;
    return true;
}

bool nmd_null_host_wav_close(nmd_null_host *state)
{
    if (!state->wav) return true;
    FILE *f = state->wav;
    state->wav = NULL;
    bool ok = fseek(f, 0, SEEK_SET) == 0;
    if (ok) wav_header(f, wav_rate, state->wav_frames);
    ok = !ferror(f) && ok;
    return fclose(f) == 0 && ok;
}

nmd_host nmd_null_host_make(nmd_null_host *state)
{
    nmd_host h = {0};
    h.user = state;
    h.present_frame = null_present;
    h.poll_pad = null_poll;
    return h;
}
