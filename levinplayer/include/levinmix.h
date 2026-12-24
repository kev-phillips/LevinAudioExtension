#pragma once

// levinmix.h: STÖRM's Mix FX in LevinPlayer (1.5).
//
// A .levinaudio song can carry a "BUSS" chunk: three effect slots, a master EQ, each
// channel's sends, and named scenes (the knobs for "cave", "underwater"…). This plays it:
// jar_xm mixes each channel's sends into three buses as it renders, and levin_mixfx.h runs
// the effects over them, exactly as the STÖRM editor does (sample for sample).
//
// Slots 1 and 2 and the EQ are the Environment: the room. Slot 3 is the Song's own effect.
// When the music changes (another song of the project, another file) the room isn't reset:
// its effects keep ringing and glide to the new settings, in the same scene. The new song
// brings its own slot 3; the old one's tail (a reverb's or an echo's) rings out under it
// (mixfx_begin_song: the same ghost the STÖRM editor and app use).
// An environment can also come from another file (levinmix_set_env): a cave's room for
// whatever song plays there.
//
// No Defold or raylib here, so it can be tested on its own (tests/levinmix_test.cpp).
//
//   LevinMix mix; levinmix_init(&mix);            // (nothing allocated until a song has Mix FX)
//   levinmix_song(&mix, buss, buss_size, rate);   // each new song (buss may be 0: none)
//   levinmix_render(&mix, xm, out, frames);       // instead of jar_xm_generate_samples
//   levinmix_scene(&mix, levinmix_find_scene(&mix, "cave"), 800);

#include <stdint.h>
#include <string.h>
#include <math.h>
#include "levin_mixfx.h"

#define LEVINMIX_MAX_SCENES 32
#define LEVINMIX_CHANNELS 64
#define LEVINMIX_NAME 64
#define LEVINMIX_BLOCK 256

typedef struct
{
    char name[LEVINMIX_NAME];
    float p[MIXFX_SLOTS][MIXFX_PARAMS];
    float eq[4];
    int channels;                                 // routes given (the rest: no sends, dry)
    float route[LEVINMIX_CHANNELS][4];            // three sends, then the dry level
    float bank[4];                                // the same for the game's sound effects (levinsfx.h)
} LevinMixSceneData;

typedef struct
{
    int types[MIXFX_SLOTS];
    int sync[MIXFX_SLOTS];                        // 0 free, 1 beat sync (time-based), 2 the amp's guitar input
    int rpb;                                      // rows per beat, for synced slots
    int lfo_target[MIXFX_SLOTS];                  // -1: none
    float lfo_rate[MIXFX_SLOTS], lfo_depth[MIXFX_SLOTS];
    int scene_count;
    LevinMixSceneData scene[LEVINMIX_MAX_SCENES];
} LevinBuss;

typedef struct
{
    MixFx fx;
    int ok;                                       // effects allocated (a song had Mix FX)
    int rate;
    LevinBuss song;                               // the song's rack (slot 3, sends)
    LevinBuss env;                                // the room's (slots 1, 2, EQ, scenes)
    int has_song, own_env;                        // own_env: the room came from levinmix_set_env
    LevinBuss now;                                // the two together: what's playing
    int scene;                                    // in `now`
    int rows_per_bar;                             // the song's bar (META rows_per_bar), 0: 4 beats
    jar_xm_bus_route_t routes[LEVINMIX_CHANNELS];
    float bus[LEVINMIX_BLOCK * 6];
} LevinMix;

static const float levinmix_flat_eq[4] = { 0.f, 1.f, 0.f, 1.f };

// ---- the BUSS chunk (as STÖRM's web/mixfx.js writeBuss) -------------------------------

static inline float levinmix__f32(const unsigned char *p) { float v; memcpy(&v, p, 4); return v; }

// Returns 1 and fills `out`, or 0 if it's not a BUSS this player reads.
static inline int levinmix_parse(const unsigned char *b, uint32_t size, LevinBuss *out)
{
    memset(out, 0, sizeof *out);
    out->rpb = 4;
    for (int s = 0; s < MIXFX_SLOTS; ++s) { out->lfo_target[s] = -1; out->lfo_rate[s] = 0.30f; out->lfo_depth[s] = 0.35f; }
    if (!b || size < 5 || b[0] != 1) return 0;
    uint32_t o = 1;
#define NEED(n) do { if (size - o < (uint32_t)(n)) return 0; } while (0)
    for (int s = 0; s < MIXFX_SLOTS; ++s) { int t = b[o++]; out->types[s] = t < MIXFX_TYPES ? t : 0; }
    const int n = b[o++];
    int kept = 0;
    for (int i = 0; i < n; ++i)
    {
        NEED(1);
        const int len = b[o++];
        NEED(len + 19 * 4);
        LevinMixSceneData tmp, *sc = kept < LEVINMIX_MAX_SCENES ? &out->scene[kept] : &tmp;
        memset(sc, 0, sizeof *sc);
        const int keep = len < LEVINMIX_NAME - 1 ? len : LEVINMIX_NAME - 1;
        memcpy(sc->name, b + o, (size_t)keep); o += (uint32_t)len;
        for (int s = 0; s < MIXFX_SLOTS; ++s) for (int k = 0; k < MIXFX_PARAMS; ++k) { sc->p[s][k] = levinmix__f32(b + o); o += 4; }
        for (int k = 0; k < 4; ++k) { sc->eq[k] = levinmix__f32(b + o); o += 4; }
        if (kept < LEVINMIX_MAX_SCENES) ++kept;
    }
    if (!kept)
    {
        strcpy(out->scene[0].name, "default");
        memcpy(out->scene[0].eq, levinmix_flat_eq, sizeof levinmix_flat_eq);
        for (int s = 0; s < MIXFX_SLOTS; ++s) for (int k = 0; k < MIXFX_PARAMS; ++k) out->scene[0].p[s][k] = mixfx_defaults[out->types[s]][k];
        kept = 1;
    }
    out->scene_count = kept;
    // a route table: u8 channels, then f32 × 4 each (three sends, dry)
    #define TABLE(sc) do { NEED(1); const int ch = b[o++]; NEED(ch * 16); \
        (sc)->channels = ch < LEVINMIX_CHANNELS ? ch : LEVINMIX_CHANNELS; \
        for (int c = 0; c < ch; ++c) { for (int k = 0; k < 4; ++k) { if (c < LEVINMIX_CHANNELS) (sc)->route[c][k] = levinmix__f32(b + o); o += 4; } } } while (0)
    TABLE(&out->scene[0]);
    if (size - o >= 4 && memcmp(b + o, "RTE1", 4) == 0)
    {
        o += 4;
        for (int i = 1; i < n; ++i) { LevinMixSceneData tmp, *sc = i < kept ? &out->scene[i] : &tmp; TABLE(sc); }
    }
    else
        for (int i = 1; i < kept; ++i) { out->scene[i].channels = out->scene[0].channels; memcpy(out->scene[i].route, out->scene[0].route, sizeof out->scene[0].route); }
    #undef TABLE
    for (int i = 0; i < kept; ++i) out->scene[i].bank[3] = 1.f;                   // the FX Bank's routing: none, so dry
    if (size - o >= 4 && memcmp(b + o, "FXR1", 4) == 0)
    {
        o += 4; NEED(n * 16);
        for (int i = 0; i < n; ++i) for (int k = 0; k < 4; ++k) { if (i < kept) out->scene[i].bank[k] = levinmix__f32(b + o); o += 4; }
    }
    if (size - o >= 4 && memcmp(b + o, "SYN1", 4) == 0)
    {
        o += 4; NEED(4);
        out->rpb = b[o] ? b[o] : 4; o++;
        for (int s = 0; s < MIXFX_SLOTS; ++s) { const int mode = b[o++]; out->sync[s] = mode <= MIXFX_GUITAR_INPUT ? mode : MIXFX_FREE; }
    }
    if (size - o >= 4 + MIXFX_SLOTS * 9 && memcmp(b + o, "LFO1", 4) == 0)
    {
        o += 4;
        for (int s = 0; s < MIXFX_SLOTS; ++s)
        {
            out->lfo_target[s] = (int)b[o++] - 1;
            out->lfo_rate[s] = levinmix__f32(b + o); o += 4;
            out->lfo_depth[s] = levinmix__f32(b + o); o += 4;
        }
    }
#undef NEED
    return 1;
}

// ---- the room and the song together (as mixfx.js joinMix) ------------------------------

static inline int levinmix__scene_named(const LevinBuss *b, const char *name)
{
    for (int i = 0; i < b->scene_count; ++i) if (strcmp(b->scene[i].name, name) == 0) return i;
    return -1;
}
static inline void levinmix__join(const LevinBuss *env, const LevinBuss *song, LevinBuss *out)
{
    *out = *env;
    const int song_slot = MIXFX_SLOTS - 1;
    out->types[song_slot] = song->types[song_slot];
    out->sync[song_slot] = song->sync[song_slot];
    out->lfo_target[song_slot] = song->lfo_target[song_slot];
    out->lfo_rate[song_slot] = song->lfo_rate[song_slot];
    out->lfo_depth[song_slot] = song->lfo_depth[song_slot];
    for (int i = 0; i < out->scene_count; ++i)
    {
        LevinMixSceneData *sc = &out->scene[i];
        int from = levinmix__scene_named(song, sc->name);
        if (from < 0) from = env->scene_count == song->scene_count ? i : 0;   // renamed; or the song's default
        const LevinMixSceneData *ss = &song->scene[from < song->scene_count ? from : 0];
        memcpy(sc->p[song_slot], song->scene[0].p[song_slot], sizeof sc->p[song_slot]);   // not moved by scenes
        sc->channels = ss->channels;
        memcpy(sc->route, ss->route, sizeof sc->route);
    }
}

// ---- playing it ---------------------------------------------------------------------------

static inline void levinmix_init(LevinMix *m) { memset(m, 0, sizeof *m); }
static inline void levinmix_free(LevinMix *m) { if (m->ok) mixfx_free(&m->fx); m->ok = 0; }

static inline void levinmix__gain(LevinMix *m, int ch, int slot, float amount, float ms)
{
    const float unit = fminf(1.f, fmaxf(0.f, isfinite(amount) ? amount : 0.f));
    const float target = slot == MIXFX_SLOTS ? 1.f - unit : unit;
    jar_xm_bus_route_t *route = &m->routes[ch];
    jar_xm_bus_gain_t *gain = &route->gain[slot];
    const int frames = (int)(fminf(60000.f, fmaxf(0.f, ms)) * (float)m->rate / 1000.f);
    if (frames > 0 && gain->target == target) return;
    gain->target = target;
    if (frames > 0 && gain->cur != target)
    {
        gain->step = (target - gain->cur) / (float)frames;
        gain->left = frames;
        route->moving |= 1u << slot;
    }
    else
    {
        gain->cur = target;
        gain->left = 0;
        route->moving &= ~(1u << slot);
    }
}

// Glide to scene `i` of what's playing (knobs, EQ, sends) over `ms`.
static inline void levinmix_scene(LevinMix *m, int i, float ms)
{
    if (!m->ok || i < 0 || i >= m->now.scene_count) return;
    m->scene = i;
    const LevinMixSceneData *sc = &m->now.scene[i];
    for (int s = 0; s < MIXFX_SLOTS; ++s)
        for (int k = 0; k < MIXFX_PARAMS; ++k) mixfx_set(&m->fx, s, k, sc->p[s][k], ms);
    for (int k = 0; k < 4; ++k) mixfx_set(&m->fx, MIXFX_EQ, k, sc->eq[k], ms);
    for (int ch = 0; ch < LEVINMIX_CHANNELS; ++ch)
    {
        const int given = ch < sc->channels;
        for (int s = 0; s < MIXFX_SLOTS; ++s) levinmix__gain(m, ch, s, given ? sc->route[ch][s] : 0.f, ms);
        levinmix__gain(m, ch, MIXFX_SLOTS, given ? sc->route[ch][3] : 1.f, ms);
    }
}

// What's playing changed (the song or the room): the slots take the new effects, keeping
// those that stay the same type (so they don't restart), the song's slot letting its old
// effect ring out; then the scene of the same name (or the first) over `ms`.
static inline void levinmix__apply(LevinMix *m, float ms)
{
    char name[LEVINMIX_NAME];
    strcpy(name, m->now.scene_count ? m->now.scene[m->scene < m->now.scene_count ? m->scene : 0].name : "");
    if (m->own_env) levinmix__join(&m->env, m->has_song ? &m->song : &m->env, &m->now);
    else if (m->has_song) levinmix__join(&m->song, &m->song, &m->now);
    else { static LevinBuss none; levinmix_parse(0, 0, &none); levinmix__join(&m->env, &none, &m->now); }   // (static: it's big)
    for (int s = 0; s < MIXFX_SLOTS; ++s)
    {
        const int t = m->now.types[s];
        if (m->fx.slot[s].type != t)
        {
            if (s == MIXFX_SLOTS - 1) mixfx_begin_song(&m->fx);   // the old one's tail rings out
            mixfx_set_type(&m->fx, s, t);
            for (int k = 0; k < MIXFX_PARAMS; ++k) mixfx_set(&m->fx, s, k, m->now.scene[0].p[s][k], 0);
        }
        mixfx_set_sync(&m->fx, s, m->now.sync[s]);
        mixfx_set_lfo(&m->fx, s, m->now.lfo_target[s], m->now.lfo_rate[s], m->now.lfo_depth[s]);
    }
    const int same = levinmix__scene_named(&m->now, name);
    levinmix_scene(m, same >= 0 ? same : 0, ms);
}

static inline int levinmix__ready(LevinMix *m, int rate)
{
    if (m->ok && m->rate == rate) return 1;
    if (m->ok) mixfx_free(&m->fx);
    m->ok = mixfx_init(&m->fx, rate);
    m->rate = rate;
    memset(m->routes, 0, sizeof m->routes);
    return m->ok;
}

// A new song: its BUSS chunk (0: none). The first song with Mix FX turns them on; after
// that they stay on (a song without them plays dry, while the room's tails ring out).
// `glide_ms`: how long the room takes to reach a new song's settings (0 at the start).
static inline void levinmix_song(LevinMix *m, const unsigned char *buss, uint32_t size, int rate, float glide_ms)
{
    LevinBuss b;
    const int has = buss && levinmix_parse(buss, size, &b);
    if (!has && !m->ok) { m->has_song = 0; return; }   // never had Mix FX: plain playback
    if (!levinmix__ready(m, rate)) return;
    const int first = !m->has_song && !m->own_env && !m->now.scene_count;
    m->has_song = has;
    if (has) m->song = b;
    if (!m->own_env && has) m->env = b;
    levinmix__apply(m, first ? 0.f : glide_ms);
}

// A room from another file (its BUSS's slots 1, 2, EQ and scenes), for whatever song plays.
// 0: back to the song's own room.
static inline void levinmix_set_env(LevinMix *m, const unsigned char *buss, uint32_t size, int rate, float glide_ms)
{
    LevinBuss b;
    if (!buss) { if (!m->own_env) return; m->own_env = 0; if (m->has_song) m->env = m->song; levinmix__apply(m, glide_ms); return; }
    if (!levinmix_parse(buss, size, &b) || !levinmix__ready(m, rate)) return;
    m->env = b;
    m->own_env = 1;
    levinmix__apply(m, glide_ms);
}

static inline int levinmix_find_scene(const LevinMix *m, const char *name) { return name ? levinmix__scene_named(&m->now, name) : -1; }
static inline int levinmix_active(const LevinMix *m) { return m->ok; }

// Renders frames (≤ LEVINMIX_BLOCK) of the song through the effects: interleaved stereo,
// clipped, as jar_xm_generate_samples would give without them.
static inline void levinmix_render(LevinMix *m, jar_xm_context_t *xm, float *out, int frames)
{
    memset(m->bus, 0, sizeof(float) * (size_t)frames * 6);
    xm->no_clip = true;
    xm->bus_routes = m->routes;
    xm->bus_route_count = LEVINMIX_CHANNELS;
    xm->bus_out = m->bus;
    jar_xm_generate_samples(xm, out, (size_t)frames);
    xm->bus_out = NULL;
    uint16_t bpm = 0, tempo = 0;
    jar_xm_get_playing_speed(xm, &bpm, &tempo);
    const int rpb = m->now.rpb > 0 ? m->now.rpb : 4;
    m->fx.beats_per_bar = m->rows_per_bar >= rpb ? m->rows_per_bar / rpb : 4;
    if (bpm) mixfx_set_beat(&m->fx, (float)tempo * 2.5f / (float)bpm * (float)m->now.rpb);
    mixfx_process(&m->fx, out, m->bus, frames);
}
