#pragma once

// levinsfx.h: sound effects in the music's room (LevinPlayer 1.6).
//
// The game hands over sounds as PCM (made at run time from an FX Bank by STÖRM's levinfx.lua)
// and plays them here. They go through the same Mix FX as the music: the Environment's slots,
// its master EQ, and the FX Bank's own sends in each scene (the "FX Bank" row of STÖRM's Mix FX
// page). So a boot in the cave gets the cave.
//
// Sounds have a rack of their own, a copy of the music's that follows it scene by scene. It runs
// in the audio device's callback, so a sound is heard at once: the music is mixed well ahead.
// It works with no music playing (a room from fx_load_env), and costs nothing when nothing plays.
//
// The game can lean on it at any time (levinsfx_set_mix): more reverb after the bang, the highs
// gone with a visor full of custard, everything down for a line that matters.
//
// No Defold or raylib here (tests/levinsfx_test.cpp).

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "levinmix.h"

#define LEVINSFX_SOUNDS 1024
#define LEVINSFX_VOICES 32
#define LEVINSFX_BLOCK 256

enum { LEVINSFX_SEND1, LEVINSFX_SEND2, LEVINSFX_SEND3, LEVINSFX_DRY,
       LEVINSFX_LOWCUT, LEVINSFX_HIGHCUT, LEVINSFX_RESO, LEVINSFX_LEVEL, LEVINSFX_MIX_COUNT };

typedef struct { float cur, target, step; int left; } LevinSfxGlide;

typedef struct
{
    int16_t *pcm;           // mono
    int frames, rate, loop;
    int unload;             // freed when its last voice stops
} LevinSfxSound;

typedef struct
{
    uint32_t handle;        // 0: free
    int sound;
    double pos;
    LevinSfxGlide gain, speed, pan;
    float send[MIXFX_SLOTS]; // on top of the FX Bank's (the sound's own sends in STÖRM)
    int direct;             // round the room, not through it: buttons, menus
    int stopping;
} LevinSfxVoice;

typedef struct
{
    LevinSfxSound sound[LEVINSFX_SOUNDS + 1];     // from 1
    LevinSfxVoice voice[LEVINSFX_VOICES];
    uint32_t next_handle;
    LevinSfxGlide volume;
    LevinSfxGlide route[4];                       // three sends and dry, as they are now
    float given[LEVINSFX_MIX_COUNT];              // the game's own levels, where `held` says so
    unsigned held;
    int rate;
    MixFx fx;
    int fx_ok;
    float direct_out[LEVINSFX_BLOCK * 2], room_out[LEVINSFX_BLOCK * 2], bus[LEVINSFX_BLOCK * 6];
} LevinSfx;

static inline float levinsfx__unit(float x) { return isfinite(x) ? fminf(1.f, fmaxf(0.f, x)) : 0.f; }
static inline void levinsfx__glide(LevinSfxGlide *g, float target, int frames)
{
    if (frames <= 0) { g->cur = g->target = target; g->step = 0; g->left = 0; return; }
    if (g->target == target && g->left) return;
    g->target = target; g->left = frames; g->step = (target - g->cur) / (float)frames;
}
static inline float levinsfx__next(LevinSfxGlide *g)
{
    if (g->left) { g->cur += g->step; if (--g->left == 0) g->cur = g->target; }
    return g->cur;
}
static inline int levinsfx__frames(const LevinSfx *s, float ms) { return (int)(fminf(60000.f, fmaxf(0.f, isfinite(ms) ? ms : 0.f)) * (float)s->rate / 1000.f); }

static inline void levinsfx_init(LevinSfx *s, int rate)
{
    memset(s, 0, sizeof *s);
    s->rate = rate > 0 ? rate : 48000;
    levinsfx__glide(&s->volume, 1.f, 0);
    levinsfx__glide(&s->route[LEVINSFX_DRY], 1.f, 0);
}
static inline void levinsfx_free(LevinSfx *s)
{
    for (int i = 1; i <= LEVINSFX_SOUNDS; ++i) free(s->sound[i].pcm);
    if (s->fx_ok) mixfx_free(&s->fx);
    memset(s, 0, sizeof *s);
}

// ---- sounds -----------------------------------------------------------------------------

// A copy of `frames` of 16-bit mono (little-endian). Returns its number, or 0.
static inline int levinsfx_load(LevinSfx *s, const void *pcm, int frames, int rate, int loop)
{
    if (!pcm || frames < 2 || rate < 1000 || rate > 192000) return 0;
    for (int i = 1; i <= LEVINSFX_SOUNDS; ++i)
    {
        LevinSfxSound *so = &s->sound[i];
        if (so->pcm) continue;
        so->pcm = (int16_t *)malloc(sizeof(int16_t) * (size_t)frames);
        if (!so->pcm) return 0;
        memcpy(so->pcm, pcm, sizeof(int16_t) * (size_t)frames);
        so->frames = frames; so->rate = rate; so->loop = loop; so->unload = 0;
        return i;
    }
    return 0;
}
static inline void levinsfx__drop(LevinSfx *s, int id) { free(s->sound[id].pcm); memset(&s->sound[id], 0, sizeof s->sound[id]); }
static inline int levinsfx__used(const LevinSfx *s, int id)
{
    for (int i = 0; i < LEVINSFX_VOICES; ++i) if (s->voice[i].handle && s->voice[i].sound == id) return 1;
    return 0;
}
static inline LevinSfxVoice *levinsfx__voice(LevinSfx *s, uint32_t handle)
{
    if (handle) for (int i = 0; i < LEVINSFX_VOICES; ++i) if (s->voice[i].handle == handle) return &s->voice[i];
    return NULL;
}
static inline void levinsfx__end(LevinSfx *s, LevinSfxVoice *v)
{
    const int id = v->sound;
    memset(v, 0, sizeof *v);
    if (s->sound[id].unload && !levinsfx__used(s, id)) levinsfx__drop(s, id);
}
static inline int levinsfx_stop(LevinSfx *s, uint32_t handle, float ms)
{
    LevinSfxVoice *v = levinsfx__voice(s, handle);
    if (!v) return 0;
    v->stopping = 1;
    v->gain.left = 0;
    levinsfx__glide(&v->gain, 0.f, levinsfx__frames(s, fmaxf(ms, 4.f)));   // (never a click)
    return 1;
}
static inline void levinsfx_unload(LevinSfx *s, int id)
{
    if (id < 1 || id > LEVINSFX_SOUNDS || !s->sound[id].pcm) return;
    if (!levinsfx__used(s, id)) { levinsfx__drop(s, id); return; }
    s->sound[id].unload = 1;
    for (int i = 0; i < LEVINSFX_VOICES; ++i) if (s->voice[i].handle && s->voice[i].sound == id) levinsfx_stop(s, s->voice[i].handle, 20.f);
}

// Plays a sound. Returns a handle (never 0), or 0 if there's no such sound. With every voice
// busy the quietest one-shot gives way.
static inline uint32_t levinsfx_play(LevinSfx *s, int id, float gain, float speed, float pan, const float *send, int direct)
{
    if (id < 1 || id > LEVINSFX_SOUNDS || !s->sound[id].pcm || s->sound[id].unload) return 0;
    LevinSfxVoice *v = NULL;
    for (int i = 0; i < LEVINSFX_VOICES && !v; ++i) if (!s->voice[i].handle) v = &s->voice[i];
    if (!v)
    {
        for (int i = 0; i < LEVINSFX_VOICES; ++i)
            if (!s->sound[s->voice[i].sound].loop && (!v || s->voice[i].gain.cur < v->gain.cur)) v = &s->voice[i];
        if (!v) return 0;
        levinsfx__end(s, v);
    }
    memset(v, 0, sizeof *v);
    if (++s->next_handle >= 0x7fffffffu) s->next_handle = 1;
    v->handle = s->next_handle;
    v->sound = id;
    const float g = isfinite(gain) ? fminf(4.f, fmaxf(0.f, gain)) : 0.f;
    if (s->sound[id].loop) levinsfx__glide(&v->gain, g, levinsfx__frames(s, 8.f));   // (a loop may start anywhere on its wave)
    else levinsfx__glide(&v->gain, g, 0);
    levinsfx__glide(&v->speed, isfinite(speed) ? fminf(16.f, fmaxf(0.05f, speed)) : 1.f, 0);
    levinsfx__glide(&v->pan, isfinite(pan) ? fminf(1.f, fmaxf(-1.f, pan)) : 0.f, 0);
    for (int k = 0; k < MIXFX_SLOTS; ++k) v->send[k] = send ? levinsfx__unit(send[k]) : 0.f;
    v->direct = direct;
    return v->handle;
}
// NAN leaves a setting as it is.
static inline int levinsfx_set(LevinSfx *s, uint32_t handle, float gain, float speed, float pan, float ms)
{
    LevinSfxVoice *v = levinsfx__voice(s, handle);
    if (!v || v->stopping) return 0;
    const int frames = levinsfx__frames(s, fmaxf(ms, 4.f));
    if (isfinite(gain)) levinsfx__glide(&v->gain, fminf(4.f, fmaxf(0.f, gain)), frames);
    if (isfinite(speed)) levinsfx__glide(&v->speed, fminf(16.f, fmaxf(0.05f, speed)), frames);
    if (isfinite(pan)) levinsfx__glide(&v->pan, fminf(1.f, fmaxf(-1.f, pan)), frames);
    return 1;
}
static inline int levinsfx_playing(LevinSfx *s, uint32_t handle) { return levinsfx__voice(s, handle) != NULL; }
static inline void levinsfx_stop_all(LevinSfx *s, float ms) { for (int i = 0; i < LEVINSFX_VOICES; ++i) if (s->voice[i].handle) levinsfx_stop(s, s->voice[i].handle, ms); }
static inline void levinsfx_volume(LevinSfx *s, float gain, float ms) { levinsfx__glide(&s->volume, isfinite(gain) ? fminf(4.f, fmaxf(0.f, gain)) : 1.f, levinsfx__frames(s, ms)); }

// ---- the room ------------------------------------------------------------------------------

static inline int levinsfx_quiet(const LevinSfx *s)
{
    for (int i = 0; i < LEVINSFX_VOICES; ++i) if (s->voice[i].handle) return 0;
    return !s->fx_ok || !mixfx_ringing(&s->fx);
}

// The levels that apply now: the scene's, except where the game holds its own.
static inline void levinsfx__levels(LevinSfx *s, const LevinMix *m, float ms)
{
    const LevinMixSceneData *sc = m && m->ok && m->now.scene_count ? &m->now.scene[m->scene < m->now.scene_count ? m->scene : 0] : NULL;
    if (levinsfx_quiet(s)) ms = 0;   // (nothing to hear it glide)
    for (int k = 0; k < 4; ++k)
    {
        const float x = s->held & (1u << k) ? s->given[k] : sc ? sc->bank[k] : k == LEVINSFX_DRY ? 1.f : 0.f;
        levinsfx__glide(&s->route[k], levinsfx__unit(x), levinsfx__frames(s, ms));
    }
    if (!s->fx_ok) return;
    for (int k = 0; k < 4; ++k)
        mixfx_set(&s->fx, MIXFX_EQ, k, s->held & (1u << (LEVINSFX_LOWCUT + k)) ? s->given[LEVINSFX_LOWCUT + k] : sc ? sc->eq[k] : levinmix_flat_eq[k], ms);
}

// Match the music's rack: call when its song, room or scene changes. (Allocates the first time
// there is a room or the game sets a level; until then sounds simply play.)
static inline void levinsfx_follow(LevinSfx *s, const LevinMix *m, float ms)
{
    const int room = m && m->ok && m->now.scene_count;
    if (!s->fx_ok)
    {
        if (!room && !s->held) return;
        s->fx_ok = mixfx_init(&s->fx, s->rate);
        if (!s->fx_ok) return;
        for (int k = 0; k < 4; ++k) mixfx_set(&s->fx, MIXFX_EQ, k, levinmix_flat_eq[k], 0);
    }
    if (room)
    {
        const LevinMixSceneData *sc = &m->now.scene[m->scene < m->now.scene_count ? m->scene : 0];
        const float glide = levinsfx_quiet(s) ? 0.f : ms;
        for (int k = 0; k < MIXFX_SLOTS; ++k)
        {
            const int fresh = s->fx.slot[k].type != m->now.types[k];
            if (fresh) mixfx_set_type(&s->fx, k, m->now.types[k]);
            for (int p = 0; p < MIXFX_PARAMS; ++p) mixfx_set(&s->fx, k, p, sc->p[k][p], fresh ? 0.f : glide);
            mixfx_set_sync(&s->fx, k, m->now.sync[k]);
            mixfx_set_lfo(&s->fx, k, m->now.lfo_target[k], m->now.lfo_rate[k], m->now.lfo_depth[k]);
        }
    }
    levinsfx__levels(s, m, ms);
}

// The game's own level for one of LEVINSFX_SEND1…LEVINSFX_LEVEL (0 to 1, as the knobs), held
// through scene changes until levinsfx_release_mix.
static inline void levinsfx_set_mix(LevinSfx *s, int which, float value)
{
    if (which < 0 || which >= LEVINSFX_MIX_COUNT || !isfinite(value)) return;
    s->held |= 1u << which;
    s->given[which] = levinsfx__unit(value);
}
static inline void levinsfx_release_mix(LevinSfx *s) { s->held = 0; }

// ---- playing --------------------------------------------------------------------------------

// Adds `frames` of everything playing to `out` (interleaved stereo). `m`: the music's rack, for
// the beat its synced effects follow (or 0).
static inline void levinsfx_mix(LevinSfx *s, const LevinMix *m, float *out, int frames)
{
    if (levinsfx_quiet(s)) return;
    if (s->fx_ok && m && m->ok) { mixfx_set_beat(&s->fx, m->fx.beat_s); s->fx.beats_per_bar = m->fx.beats_per_bar; }
    while (frames > 0)
    {
        const int n = frames < LEVINSFX_BLOCK ? frames : LEVINSFX_BLOCK;
        memset(s->direct_out, 0, sizeof(float) * (size_t)n * 2);
        memset(s->room_out, 0, sizeof(float) * (size_t)n * 2);
        memset(s->bus, 0, sizeof(float) * (size_t)n * 6);
        LevinSfxGlide route[4];
        for (int i = 0; i < LEVINSFX_VOICES; ++i)
        {
            LevinSfxVoice *v = &s->voice[i];
            if (!v->handle) continue;
            const LevinSfxSound *so = &s->sound[v->sound];
            const double step = (double)so->rate / (double)s->rate;
            memcpy(route, s->route, sizeof route);
            int over = 0;
            for (int f = 0; f < n; ++f)
            {
                int j = (int)v->pos;
                if (j >= so->frames)
                {
                    if (!so->loop) { over = 1; break; }
                    v->pos = fmod(v->pos, (double)so->frames);
                    j = (int)v->pos;
                }
                const float a = so->pcm[j], b = j + 1 < so->frames ? so->pcm[j + 1] : so->loop ? so->pcm[0] : 0.f;
                const float g = levinsfx__next(&v->gain), pan = levinsfx__next(&v->pan);
                const float x = (a + (b - a) * (float)(v->pos - j)) * (g / 32768.f);
                v->pos += step * levinsfx__next(&v->speed);
                const float l = x * (pan > 0 ? 1.f - pan : 1.f), r = x * (pan < 0 ? 1.f + pan : 1.f);
                if (v->direct) { s->direct_out[2 * f] += l; s->direct_out[2 * f + 1] += r; }
                else
                {
                    const float dry = levinsfx__next(&route[LEVINSFX_DRY]);
                    s->room_out[2 * f] += l * dry; s->room_out[2 * f + 1] += r * dry;
                    for (int k = 0; k < MIXFX_SLOTS; ++k)
                    {
                        const float send = levinsfx__next(&route[k]) + v->send[k];
                        if (send > 0.f) { s->bus[6 * f + 2 * k] += l * send; s->bus[6 * f + 2 * k + 1] += r * send; }
                    }
                }
                if (v->stopping && !v->gain.left) { over = 1; break; }
            }
            if (over) levinsfx__end(s, v);
        }
        for (int k = 0; k < 4; ++k) for (int f = 0; f < n && s->route[k].left; ++f) levinsfx__next(&s->route[k]);
        if (s->fx_ok) mixfx_process(&s->fx, s->room_out, s->bus, n);
        for (int f = 0; f < n; ++f)
        {
            const float g = levinsfx__next(&s->volume);
            out[2 * f] += (s->room_out[2 * f] + s->direct_out[2 * f]) * g;
            out[2 * f + 1] += (s->room_out[2 * f + 1] + s->direct_out[2 * f + 1]) * g;
        }
        out += 2 * n; frames -= n;
    }
}
