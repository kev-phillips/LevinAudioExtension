// levin_mixfx.h: Mix FX for Levin songs. Three effect slots fed by sends, and a master
// EQ (low cut, high cut) on the final mix. CPU-light on purpose: the kind of effects an
// instrument or a drum machine has, not a studio plug-in. No dependencies, no allocation
// after mixfx_init, so it can run on an audio thread (STÖRM's engine and LevinPlayer).
//
//   MixFx fx; mixfx_init(&fx, 48000);
//   mixfx_set_type(&fx, 0, MIXFX_REVERB);
//   mixfx_set(&fx, 0, MIXFX_LEVEL, 0.6f, 500);      // slot 0's level, gliding over 500 ms
//   mixfx_set(&fx, MIXFX_EQ, MIXFX_HIGHCUT, 0.2f, 50);
//   // per frame block: dry is interleaved L/R, bus is 3 interleaved stereo sends (6 per frame)
//   mixfx_process(&fx, dry, bus, frames);            // dry becomes the final mix (clipped to ±1)
//
// Every parameter is 0..1; the effect maps it to its own units (see the table in each
// effect). Changes glide over the time given, so a game can move from "outside" to "cave".
#ifndef LEVIN_MIXFX_H
#define LEVIN_MIXFX_H

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MIXFX_SLOTS 3
#define MIXFX_EQ MIXFX_SLOTS          // "slot" index for the master EQ in mixfx_set
#define MIXFX_PARAMS 5               // per slot: four of the effect's own, then its level
#define MIXFX_LEVEL 4

enum { MIXFX_OFF, MIXFX_REVERB, MIXFX_DELAY, MIXFX_CHORUS, MIXFX_FLANGER, MIXFX_GNARLY, MIXFX_AMP, MIXFX_UNDERTOW, MIXFX_NEBULOUS, MIXFX_TYPES };
// master EQ parameters
enum { MIXFX_LOWCUT, MIXFX_HIGHCUT, MIXFX_RESO, MIXFX_GAIN };

typedef struct { float cur, target, step; int left; } MixFxParam;

typedef struct {
    int type;
    MixFxParam p[MIXFX_PARAMS];
    float *mem; int mem_len;         // this slot's delay memory (sized at init)
    int pos;                         // write position in the delay lines
    float lp[16];                    // filter states (combs, loops)
    float ap_state[12];
    float guitar[2][4];              // interstage, speaker resonance and treble roll-off
    float phase;                     // LFO phase 0..1
    float hold_l, hold_r, hold_n;    // Gnârly's sample and hold
    float dtime;                     // delay: the time actually used (follows the target slowly)
    float k[32]; int kwait;          // cached effect coefficients
    MixFxParam wet;                  // 1, or 0 while bypassed (the editor's A/B): the return fades
    int sync;                        // time or rate in beats of the song
    MixFxParam amp_input;            // blend from level-following bus input to fixed guitar input
    int lfo_target;
    float lfo_phase, lfo_step, lfo_value;
    MixFxParam lfo_depth;
} MixFxSlot;

typedef struct {
    int rate;
    float inv_rate;
    MixFxSlot slot[MIXFX_SLOTS];
    MixFxSlot ghost;
    int song_tail, ghost_tail;
    float ghost_beat_s, ghost_quarters;
    int ghost_beats_per_bar;
    MixFxParam eq[4];
    float hp1[2], hp2[2], lp1[2], lp2[2];   // SVF states: [L, R]
    float hg, hk, ha, lg, lk, la;           // their coefficients
    int coef_wait;
    int tail;                        // frames of sound still ringing out after the last input
    float beat_s;                    // the song's beat in seconds now (0: not known), for synced slots
    int beats_per_bar;
    float quarters_per_beat;
} MixFx;

// ---- parameters ----------------------------------------------------------------------

static inline void mixfx__jump(MixFxParam *p, float v) { p->cur = p->target = v; p->left = 0; }
static inline void mixfx__glide(MixFxParam *p, float v, int frames)
{
    p->target = v;
    if (frames < 1) frames = 1;
    p->step = (v - p->cur) / (float)frames;
    p->left = frames;
}
static inline float mixfx__next(MixFxParam *p)
{
    if (p->left > 0) { p->cur += p->step; if (--p->left == 0) p->cur = p->target; }
    return p->cur;
}

// Modulate within the space on each side of the saved knob position. A knob
// already at 100% can still dip without clipping half the waveform.
static inline float mixfx__param(MixFxSlot *sl, int index)
{
    const float base = mixfx__next(&sl->p[index]);
    if (index != sl->lfo_target) return base;
    const float wave = sl->lfo_value;
    return base + wave * (wave < 0.f ? base : 1.f - base);
}

static inline void mixfx__lfo_next(MixFxSlot *sl)
{
    if (sl->lfo_depth.cur == 0.f && !sl->lfo_depth.left) return;
    const float depth = mixfx__next(&sl->lfo_depth);
    sl->lfo_value = depth * (1.f - 4.f * fabsf(sl->lfo_phase - 0.5f));
    sl->lfo_phase += sl->lfo_step;
    if (sl->lfo_phase >= 1.f) sl->lfo_phase -= 1.f;
}

// The defaults each type starts with (the last is the level).
static const float mixfx_defaults[MIXFX_TYPES][MIXFX_PARAMS] = {
    { 0, 0, 0, 0, 0 },
    { 0.55f, 0.5f, 0.1f, 0.5f, 0.5f },   // reverb: decay, tone, pre-delay, width, level
    { 0.35f, 0.4f, 0.5f, 0.5f, 0.4f },   // delay: time, feedback, tone, ping-pong, level
    { 0.3f, 0.5f, 0.6f, 0.0f, 0.6f },    // chorus: rate, depth, width, (unused), level
    { 0.2f, 0.6f, 0.6f, 0.5f, 0.6f },    // flanger: rate, depth, feedback, (centre), level
    { 0.5f, 0.4f, 0.3f, 0.0f, 0.6f },    // Gnârly: bits, downsample, drive, (unused), level
    { 0.6f, 0.4f, 0.5f, 0.5f, 0.5f },    // amp: drive, feedback, tone, cabinet, level
    { 0.5f, 0.85f, 0.2f, 0.4f, 0.8f },   // Ündertow: threshold, depth, attack, recovery, level
    { 0.38f, 0.38f, 0.22f, 0.35f, 0.55f }, // Nebulous Delay: time, scatter, warp, magnets, level
};

// Synced to the song's beat: the delay's Time knob picks a note length, the chorus's and
// flanger's Rate knob how many beats one sweep takes. The knob still runs 0..1, in steps.
#define MIXFX_DIVS 14
static const float mixfx_divs[MIXFX_DIVS] = {   // in quarter notes; last choice is one bar
    0.125f, 1.f / 6.f, 0.25f, 1.f / 3.f, 0.375f, 0.5f, 2.f / 3.f, 0.75f, 1.f, 4.f / 3.f, 1.5f, 2.f, 3.f, 4.f };
#define MIXFX_CYCLES 8
static const float mixfx_cycles[MIXFX_CYCLES] = { 8.f, 4.f, 2.f, 1.f, 2.f, 1.f, 0.5f, 0.25f };
static inline int mixfx_step(float v, int n) { int i = (int)(v * (float)(n - 1) + 0.5f); return i < 0 ? 0 : i >= n ? n - 1 : i; }
// Bypass a slot (the editor's A/B): its return fades out over 10 ms, and the effect keeps
// running, so its tail is there when it comes back. Not saved; a reset brings it back.
static inline void mixfx_bypass(MixFx *fx, int s, int on)
{
    if (s >= 0 && s < MIXFX_SLOTS) mixfx__glide(&fx->slot[s].wet, on ? 0.f : 1.f, fx->rate / 100);
}
enum { MIXFX_FREE, MIXFX_BEAT_SYNC, MIXFX_GUITAR_INPUT };

static inline void mixfx_set_sync(MixFx *fx, int s, int mode)
{
    if (s < 0 || s >= MIXFX_SLOTS) return;
    MixFxSlot *sl = &fx->slot[s];
    sl->sync = mode == MIXFX_BEAT_SYNC;
    if (sl->type == MIXFX_AMP)
        mixfx__glide(&sl->amp_input, mode == MIXFX_GUITAR_INPUT ? 1.f : 0.f, fx->rate / 100);
}
static inline void mixfx_set_beat(MixFx *fx, float seconds) { if (seconds > 0.01f && seconds < 10.f) fx->beat_s = seconds; }

static inline void mixfx_set_type(MixFx *fx, int s, int type)
{
    if (s < 0 || s >= MIXFX_SLOTS) return;
    if (type < 0 || type >= MIXFX_TYPES) type = MIXFX_OFF;
    MixFxSlot *sl = &fx->slot[s];
    if (sl->type == type) return;
    sl->type = type;
    if (sl->mem) memset(sl->mem, 0, sizeof(float) * (size_t)sl->mem_len);
    memset(sl->lp, 0, sizeof sl->lp); memset(sl->ap_state, 0, sizeof sl->ap_state);
    memset(sl->guitar, 0, sizeof sl->guitar);
    sl->pos = 0; sl->phase = 0; sl->hold_l = sl->hold_r = sl->hold_n = 0; sl->dtime = -1; sl->kwait = 0;
    sl->lfo_target = -1; sl->lfo_phase = 0.25f; sl->lfo_value = 0.f;
    mixfx__jump(&sl->lfo_depth, 0.f);
    mixfx__jump(&sl->amp_input, 0.f);
    for (int i = 0; i < MIXFX_PARAMS; ++i) mixfx__jump(&sl->p[i], mixfx_defaults[type][i]);
}

static inline void mixfx_set_lfo(MixFx *fx, int s, int target, float rate, float depth)
{
    if (s < 0 || s >= MIXFX_SLOTS) return;
    MixFxSlot *sl = &fx->slot[s];
    if (target < 0 || target >= MIXFX_PARAMS || sl->type == MIXFX_OFF) depth = 0.f;
    else {
        rate = fmaxf(0.f, fminf(1.f, rate));
        depth = fmaxf(0.f, fminf(1.f, depth));
        sl->lfo_step = (0.05f + 7.95f * rate * rate) * fx->inv_rate;
        if (sl->lfo_target != target) {
            sl->lfo_target = target;
            sl->lfo_phase = 0.25f;
            sl->lfo_value = 0.f;
            mixfx__jump(&sl->lfo_depth, 0.f);
            sl->kwait = 0;
        }
    }
    if (sl->lfo_depth.target != depth) {
        mixfx__glide(&sl->lfo_depth, depth, fx->rate / 40);
        sl->kwait = 0;
    }
}

// slot 0..2, or MIXFX_EQ; param 0..4 (EQ: 0..3); value 0..1; glide in milliseconds
static inline void mixfx_set(MixFx *fx, int s, int param, float v, float ms)
{
    if (v < 0) v = 0; else if (v > 1) v = 1;
    int frames = (int)(ms * (float)fx->rate / 1000.f);
    MixFxParam *p = NULL;
    if (s == MIXFX_EQ) { if (param >= 0 && param < 4) p = &fx->eq[param]; fx->coef_wait = 0; }
    else if (s >= 0 && s < MIXFX_SLOTS && param >= 0 && param < MIXFX_PARAMS)
    {
        MixFxSlot *sl = &fx->slot[s];
        p = &sl->p[param];
        if (sl->type == MIXFX_AMP && param < MIXFX_LEVEL) sl->kwait = 0;
        if (sl->type == MIXFX_UNDERTOW && (param == 0 || param == 2 || param == 3)) sl->kwait = 0;
    }
    if (!p) return;
    if (frames <= 0) mixfx__jump(p, v); else mixfx__glide(p, v, frames);
}
static inline float mixfx_get(const MixFx *fx, int s, int param)
{
    if (s == MIXFX_EQ) return param >= 0 && param < 4 ? fx->eq[param].target : 0;
    if (s < 0 || s >= MIXFX_SLOTS || param < 0 || param >= MIXFX_PARAMS) return 0;
    return fx->slot[s].p[param].target;
}

static inline void mixfx_reset(MixFx *fx)
{
    for (int s = 0; s < MIXFX_SLOTS; ++s) { fx->slot[s].type = -1; mixfx_set_type(fx, s, MIXFX_OFF); fx->slot[s].sync = 0; mixfx__jump(&fx->slot[s].wet, 1.f); }
    mixfx__jump(&fx->eq[MIXFX_LOWCUT], 0); mixfx__jump(&fx->eq[MIXFX_HIGHCUT], 1);
    mixfx__jump(&fx->eq[MIXFX_RESO], 0); mixfx__jump(&fx->eq[MIXFX_GAIN], 1);
    memset(fx->hp1, 0, sizeof fx->hp1); memset(fx->hp2, 0, sizeof fx->hp2);
    memset(fx->lp1, 0, sizeof fx->lp1); memset(fx->lp2, 0, sizeof fx->lp2);
    fx->coef_wait = 0; fx->tail = 0;
    fx->song_tail = fx->ghost_tail = 0;
}

// Each slot gets 2.2 s of stereo memory: the delay's longest time, or the reverb's lines.
static inline int mixfx_init(MixFx *fx, int rate)
{
    memset(fx, 0, sizeof *fx);
    fx->beats_per_bar = 4;
    fx->quarters_per_beat = 1.f;
    fx->rate = rate > 8000 ? rate : 48000;
    fx->inv_rate = 1.f / (float)fx->rate;
    for (int s = 0; s < MIXFX_SLOTS; ++s)
    {
        fx->slot[s].mem_len = (int)(2.2f * (float)fx->rate) * 2;
        fx->slot[s].mem = (float *)calloc((size_t)fx->slot[s].mem_len, sizeof(float));
        if (!fx->slot[s].mem) return 0;
    }
    mixfx_reset(fx);
    return 1;
}
static inline void mixfx_free(MixFx *fx)
{
    for (int s = 0; s < MIXFX_SLOTS; ++s) { free(fx->slot[s].mem); fx->slot[s].mem = NULL; }
    free(fx->ghost.mem); fx->ghost.mem = NULL;
}

// Called while the host has suspended rendering. Reuse a spare buffer so the
// outgoing song effect can drain without copying its delay lines.
static inline void mixfx_begin_song(MixFx *fx)
{
    MixFxSlot *song = &fx->slot[MIXFX_SLOTS - 1];
    if (fx->song_tail > 0 && song->wet.target > 0.f &&
        (song->type == MIXFX_REVERB || song->type == MIXFX_DELAY || song->type == MIXFX_NEBULOUS))
    {
        float *spare = fx->ghost.mem;
        if (!spare) spare = (float *)calloc((size_t)song->mem_len, sizeof(float));
        if (spare)
        {
            fx->ghost = *song;
            fx->ghost_tail = fx->song_tail;
            fx->ghost_beat_s = fx->beat_s;
            fx->ghost_quarters = fx->quarters_per_beat;
            fx->ghost_beats_per_bar = fx->beats_per_bar;
            song->mem = spare;
        }
    }
    mixfx_set_type(fx, MIXFX_SLOTS - 1, MIXFX_OFF);
    fx->song_tail = 0;
    for (int s = 0; s < MIXFX_SLOTS; ++s) mixfx_bypass(fx, s, 0);
}

// Is anything on (an effect, or the EQ away from flat)? If not, mixfx_process is a clip.
static inline int mixfx_active(const MixFx *fx)
{
    for (int s = 0; s < MIXFX_SLOTS; ++s) if (fx->slot[s].type != MIXFX_OFF) return 1;
    return fx->eq[MIXFX_LOWCUT].cur > 0.001f || fx->eq[MIXFX_HIGHCUT].cur < 0.999f
        || fx->eq[MIXFX_GAIN].cur != 1.f || fx->eq[MIXFX_LOWCUT].left || fx->eq[MIXFX_HIGHCUT].left
        || fx->eq[MIXFX_RESO].left || fx->eq[MIXFX_GAIN].left;
}
// Still ringing (a reverb or delay tail) after the input has stopped?
static inline int mixfx_ringing(const MixFx *fx) { return fx->tail > 0 || fx->ghost_tail > 0; }

// ---- the effects -----------------------------------------------------------------------

// Reverb: four combs a side (damped in the loop) into two allpasses, like a small Freeverb.
// The lines have fixed lengths (so nothing warbles when you turn it); decay is the feedback.
static const int mixfx_comb_ms10[8] = { 253, 269, 290, 307,   265, 281, 297, 316 };   // tenths of ms
static const int mixfx_ap_ms10[4] = { 50, 17, 53, 19 };

static inline void mixfx__reverb(MixFx *fx, MixFxSlot *sl, float inl, float inr, float *ol, float *or_)
{
    const float decay = mixfx__param(sl, 0), tone = mixfx__param(sl, 1),
                pre = mixfx__param(sl, 2), width = mixfx__param(sl, 3);
    const int r = fx->rate;
    // memory layout: pre-delay (0.25 s), then the 8 combs, then the 4 allpasses
    const int pre_len = r / 4;
    float *m = sl->mem;
    int off = pre_len;
    const float fb = 0.70f + 0.28f * decay;           // 0.70 .. 0.98
    const float damp = 0.05f + 0.6f * (1.f - tone);   // more damping = darker
    // pre-delay line
    const int pw = sl->pos % pre_len;
    float x = (inl + inr) * 0.5f;
    m[pw] = x;
    int pd = (int)(pre * 0.2f * (float)r);           // 0 .. 200 ms
    float xin = pd > 0 ? m[(pw - pd + pre_len) % pre_len] : x;
    xin *= 0.25f;
    float sum[2] = { 0, 0 };
    for (int c = 0; c < 8; ++c)
    {
        int len = mixfx_comb_ms10[c] * r / 10000;
        float *line = m + off; off += len;
        int i = sl->pos % len;
        float y = line[i];
        sl->lp[c] = y * (1.f - damp) + sl->lp[c] * damp;
        line[i] = xin + sl->lp[c] * fb;
        sum[c >> 2] += y;
    }
    for (int a = 0; a < 4; ++a)
    {
        int len = mixfx_ap_ms10[a] * r / 10000;
        float *line = m + off; off += len;
        int i = sl->pos % len;
        float *v = &sum[a >> 1];
        float b = line[i];
        line[i] = *v + b * 0.5f;
        *v = b - *v * 0.5f;
    }
    sl->pos++;
    if (sl->pos >= 1 << 30) sl->pos = 0;
    const float mid = (sum[0] + sum[1]) * 0.5f, side = (sum[0] - sum[1]) * 0.5f * width;
    *ol = mid + side; *or_ = mid - side;
}

static inline float mixfx__delay_frames(const MixFx *fx, const MixFxSlot *sl, float t, float range)
{
    float want = (0.02f + range * t * t) * (float)fx->rate;
    if (sl->sync && fx->beat_s > 0) {
        const int division = mixfx_step(t, MIXFX_DIVS);
        const float beats = division == MIXFX_DIVS - 1
            ? (float)fx->beats_per_bar : mixfx_divs[division] / fx->quarters_per_beat;
        want = beats * fx->beat_s * (float)fx->rate;
    }
    return fminf(want, (float)(sl->mem_len / 2 - 4));
}

// Delay: time 20 ms .. 2 s, feedback with a low-pass in the loop, ping-pong amount.
static inline void mixfx__delay(MixFx *fx, MixFxSlot *sl, float inl, float inr, float *ol, float *or_)
{
    const float t = mixfx__param(sl, 0), fbk = mixfx__param(sl, 1),
                tone = mixfx__param(sl, 2), pp = mixfx__param(sl, 3);
    const int len = sl->mem_len / 2;
    float *L = sl->mem, *R = sl->mem + len;
    const float want = mixfx__delay_frames(fx, sl, t, 1.98f);
    if (sl->dtime < 0) sl->dtime = want;
    sl->dtime += (want - sl->dtime) * 0.0004f;                  // slides like tape, no clicks
    float rp = (float)sl->pos - sl->dtime;
    while (rp < 0) rp += (float)len;
    int i0 = (int)rp; float fr = rp - (float)i0; int i1 = i0 + 1 >= len ? 0 : i0 + 1;
    float yl = L[i0] + (L[i1] - L[i0]) * fr, yr = R[i0] + (R[i1] - R[i0]) * fr;
    const float k = 0.15f + 0.85f * tone;
    sl->lp[0] += (yl - sl->lp[0]) * k; sl->lp[1] += (yr - sl->lp[1]) * k;
    const float fb = fbk * 0.92f;
    // ping-pong: the input goes in on one side and each repeat crosses over
    float mono = (inl + inr) * 0.5f;
    float wl = inl * (1.f - pp) + mono * pp, wr = inr * (1.f - pp);
    L[sl->pos] = wl + (sl->lp[0] * (1.f - pp) + sl->lp[1] * pp) * fb;
    R[sl->pos] = wr + (sl->lp[1] * (1.f - pp) + sl->lp[0] * pp) * fb;
    if (++sl->pos >= len) sl->pos = 0;
    *ol = yl; *or_ = yr;
}

static inline float mixfx__tap(const float *line, int len, int pos, float back)
{
    float rp = (float)pos - back;
    while (rp < 0) rp += (float)len;
    int i0 = (int)rp; float fr = rp - (float)i0; int i1 = i0 + 1 >= len ? 0 : i0 + 1;
    return line[i0] + (line[i1] - line[i0]) * fr;
}
static inline float mixfx__tri(float ph) { ph -= floorf(ph); return ph < 0.5f ? ph * 4.f - 1.f : 3.f - ph * 4.f; }

typedef struct { float l, r; } MixFxStereo;

// Both channels share the tap time and interpolation weights.
static inline MixFxStereo mixfx__stereo_tap(const MixFxSlot *sl, int len, float back)
{
    if (back < 2.f) back = 2.f;
    else if (back > len - 4) back = (float)(len - 4);
    const int whole = (int)back;
    const float frac = back - (float)whole;
    int a = sl->pos - whole;
    if (a < 0) a += len;
    const int b = a ? a - 1 : len - 1;
    const float *l = sl->mem, *r = sl->mem + len;
    MixFxStereo out = { l[a] + (l[b] - l[a]) * frac, r[a] + (r[b] - r[a]) * frac };
    return out;
}

// Four taps on one stereo line. Scatter changes their spacing around the main tap;
// two offset triangle sweeps bend the taps without expensive oscillators.
static inline void mixfx__nebulous(MixFx *fx, MixFxSlot *sl, float inl, float inr, float *ol, float *or_)
{
    const float time = mixfx__param(sl, 0), scatter = mixfx__param(sl, 1),
                warp = mixfx__param(sl, 2), magnets = mixfx__param(sl, 3);
    const int len = sl->mem_len / 2;
    const float want = mixfx__delay_frames(fx, sl, time, 1.38f);
    if (sl->dtime < 0.f) sl->dtime = want;
    sl->dtime += (want - sl->dtime) * (18.f * fx->inv_rate);
    const float base = sl->dtime;
    float sweep = 0.f, skew = 0.f;
    if (warp > 0.f) {
        float depth = 0.016f * fx->rate * warp * warp;
        if (depth > base * 0.12f) depth = base * 0.12f;
        sl->phase += (0.22f + 1.65f * warp) * fx->inv_rate;
        if (sl->phase >= 1.f) sl->phase -= 1.f;
        float offset_phase = sl->phase + 0.31f;
        if (offset_phase >= 1.f) offset_phase -= 1.f;
        sweep = depth * (1.f - 4.f * fabsf(sl->phase - 0.5f));
        skew = depth * (1.f - 4.f * fabsf(offset_phase - 0.5f));
    }
    const MixFxStereo early = mixfx__stereo_tap(sl, len, base * (0.70f - 0.44f * scatter) + sweep);
    const MixFxStereo side = mixfx__stereo_tap(sl, len, base * (0.88f - 0.30f * scatter) - skew);
    const MixFxStereo main = mixfx__stereo_tap(sl, len, base + 0.33f * sweep);
    const MixFxStereo late = mixfx__stereo_tap(sl, len, base * (1.13f + 0.39f * scatter) + skew);
    *ol = early.l * 0.33f + early.r * 0.07f + side.l * 0.10f + main.l * 0.47f + late.r * 0.17f;
    *or_ = early.r * 0.10f + side.r * 0.34f + side.l * 0.06f + main.r * 0.47f + late.l * 0.17f;

    // Magnets pulls the tail across the stereo field and rounds off the feedback.
    // The filter and bounded gain keep the loop stable, even at full feedback.
    if (magnets > 0.f) {
        const float cross = 0.20f + 0.67f * magnets;
        const float loop_l = 0.82f * main.l + 0.18f * late.l;
        const float loop_r = 0.82f * main.r + 0.18f * late.r;
        const float k = 0.36f - 0.24f * magnets;
        sl->lp[0] += (loop_l + (loop_r - loop_l) * cross - sl->lp[0]) * k;
        sl->lp[1] += (loop_r + (loop_l - loop_r) * cross - sl->lp[1]) * k;
        const float feedback = 0.86f * magnets, drive = 0.65f * magnets;
        inl += feedback * sl->lp[0] / (1.f + drive * fabsf(sl->lp[0]));
        inr += feedback * sl->lp[1] / (1.f + drive * fabsf(sl->lp[1]));
    } else {
        sl->lp[0] = sl->lp[1] = 0.f;
    }
    sl->mem[sl->pos] = inl;
    sl->mem[len + sl->pos] = inr;
    if (++sl->pos >= len) sl->pos = 0;
}

// Chorus: a 7..27 ms delay swept by a slow triangle, the two sides a quarter-cycle apart.
// Flanger: the same with a 0.3..8 ms delay and feedback.
static inline void mixfx__mod(MixFx *fx, MixFxSlot *sl, float inl, float inr, float *ol, float *or_, int flange)
{
    const float rate = mixfx__param(sl, 0), depth = mixfx__param(sl, 1), third = mixfx__param(sl, 2);
    mixfx__param(sl, 3);
    const int len = (int)(0.05f * (float)fx->rate) + 4;
    float *L = sl->mem, *R = sl->mem + len;
    float hz = flange ? 0.05f + 2.0f * rate * rate : 0.1f + 3.0f * rate * rate;
    if (sl->sync && fx->beat_s > 0) {
        const int cycle = mixfx_step(rate, MIXFX_CYCLES);
        const float beats = mixfx_cycles[cycle] * (cycle < 4 ? fx->beats_per_bar
            : cycle < 6 ? 1.f : 1.f / fx->quarters_per_beat);
        hz = 1.f / (beats * fx->beat_s);
    }
    sl->phase += hz / (float)fx->rate;
    if (sl->phase >= 1.f) sl->phase -= 1.f;
    const float ms = (float)fx->rate / 1000.f;
    float base, span, spread;
    if (flange) { base = 0.3f * ms; span = 7.7f * ms * depth; spread = 0.25f; }
    else { base = 7.f * ms; span = 20.f * ms * depth; spread = 0.25f * (0.2f + third); }
    float dl = base + span * 0.5f * (1.f + mixfx__tri(sl->phase));
    float dr = base + span * 0.5f * (1.f + mixfx__tri(sl->phase + spread));
    float yl = mixfx__tap(L, len, sl->pos, dl), yr = mixfx__tap(R, len, sl->pos, dr);
    float fb = flange ? third * 0.85f : 0.f;
    L[sl->pos] = inl + yl * fb;
    R[sl->pos] = inr + yr * fb;
    if (++sl->pos >= len) sl->pos = 0;
    *ol = yl; *or_ = yr;
}

// Gnârly: a bit crusher. Bits 16 .. 2, sample-and-hold down to 1/40 of the rate, and drive.
static inline void mixfx__gnarly(MixFx *fx, MixFxSlot *sl, float inl, float inr, float *ol, float *or_)
{
    (void)fx;
    const float bits = mixfx__param(sl, 0), down = mixfx__param(sl, 1), drive = mixfx__param(sl, 2);
    mixfx__param(sl, 3);
    const float hold = 1.f + 39.f * down * down;
    sl->hold_n += 1.f;
    if (sl->hold_n >= hold)
    {
        sl->hold_n -= hold;
        const float g = 1.f + 8.f * drive * drive;
        float a = tanhf(inl * g), b = tanhf(inr * g);
        const float steps = powf(2.f, 2.f + 14.f * (1.f - bits)) * 0.5f;
        sl->hold_l = floorf(a * steps + 0.5f) / steps;
        sl->hold_r = floorf(b * steps + 0.5f) / steps;
    }
    *ol = sl->hold_l; *or_ = sl->hold_r;
}

// Amp ("Deäd Edd"): progressively driven stages, voiced cabinets and speaker feedback.
static inline float mixfx__lp1(float x, float *z, float k) { *z += (x - *z) * k; return *z; }
#define MIXFX_AMP_REF 0.25f

// Topology-preserving state variable filter; its band response is normalised at the centre.
static inline void mixfx__svf_coefs(float *c, float hz, float q, float rate)
{
    const float g = tanf(3.14159265f * fminf(hz, 0.45f * rate) / rate), k = 1.f / q;
    c[0] = 1.f / (1.f + g * (g + k)); c[1] = g * c[0]; c[2] = g * c[1]; c[3] = k;
}
enum { AMP_LOW, AMP_BAND, AMP_HIGH };
static inline float mixfx__svf2(float x, const float *c, float *s, int output)
{
    const float v3 = x - s[1], v1 = c[0] * s[0] + c[1] * v3, v2 = s[1] + c[1] * v1 + c[2] * v3;
    s[0] = 2.f * v1 - s[0]; s[1] = 2.f * v2 - s[1];
    if (output == AMP_BAND) return c[3] * v1;
    return output == AMP_HIGH ? x - c[3] * v1 - v2 : v2;
}

// Bounded cubic soft knee. Unit slope at zero and zero slope at either rail.
static inline float mixfx__valve(float x)
{
    x = fminf(1.5f, fmaxf(-1.5f, x));
    return x * (1.f - (4.f / 27.f) * x * x);
}

static inline void mixfx__amp(MixFx *fx, MixFxSlot *sl, float inl, float inr, float *ol, float *or_)
{
    const float drive = mixfx__param(sl, 0), feedback = mixfx__param(sl, 1),
                tone = mixfx__param(sl, 2), cab = mixfx__param(sl, 3);
    float *k = sl->k;
    if (--sl->kwait <= 0)
    {
        const float rate = (float)fx->rate, tw = 6.2831853f / rate;
        // Corner frequencies, mid centre, mid gain and level trim for 4×12, 1×12 and Tiny.
        static const float cabs[3][5] = {
            { 68.f, 4300.f, 430.f, -0.22f, 1.12f },
            { 115.f, 4900.f, 850.f, 0.58f, 0.95f },
            { 280.f, 2450.f, 1300.f, 1.15f, 0.82f },
        };
        const int cabIndex = cab < 0.5f ? 0 : 1;
        const float blend = 2.f * cab - (float)cabIndex;
        float voice[5];
        for (int i = 0; i < 5; ++i)
            voice[i] = cabs[cabIndex][i] + blend * (cabs[cabIndex + 1][i] - cabs[cabIndex][i]);
        const float drive2 = drive * drive;
        k[0] = 1.f - expf(-tw * (60.f + 290.f * drive2));            // tighten the low end into the clipper
        k[1] = 0.75f + 30.f * drive2 + 60.f * drive2 * drive;       // clean at the bottom, grunge from the middle
        k[2] = 1.f - expf(-tw * (1700.f + 11200.f * tone * tone));
        k[3] = 1.f - expf(-tw * 1500.f);
        k[4] = 1.f - expf(-tw * 380.f);
        k[5] = 0.25f + 1.9f * drive;                               // drive the mids harder
        k[6] = 0.10f + 0.55f * drive;
        const float fuzz = fmaxf(0.f, (drive - 0.82f) / 0.18f);
        k[7] = fuzz;
        k[8] = feedback * (0.85f + 0.15f * feedback);
        mixfx__svf_coefs(k + 9, voice[1], 0.8f, rate);
        mixfx__svf_coefs(k + 13, voice[0], 1.15f, rate);
        mixfx__svf_coefs(k + 17, voice[2], 1.05f, rate);
        k[21] = voice[3];
        k[22] = 1.f - expf(-tw * 2900.f);                          // damping in the feedback loop
        k[23] = 1.f - expf(-1.f / (rate * 0.055f));                 // swell on sustained notes
        // Gain staging lets the distorted return hold its own in a parallel mix.
        k[24] = voice[4] * (0.59f + 0.77f / (1.f + 36.f * drive2));
        const float eleven = fmaxf(0.f, (drive - 0.96f) / (1.f - 0.96f));
        k[25] = eleven * eleven;
        k[24] *= 1.f - 0.18f * k[25];                             // trim the restored note body
        // Pick attack through the preamp, then a narrow speaker presence band.
        k[26] = 1.f - expf(-tw * (6100.f - 2900.f * drive));
        k[27] = 1.f - expf(-tw * (voice[1] * 0.85f));
        mixfx__svf_coefs(k + 28, 2350.f + 950.f * cab, 1.8f, rate);
        const int moving = sl->p[0].left || sl->p[1].left || sl->p[2].left || sl->p[3].left ||
            sl->lfo_depth.cur > 0.f || sl->lfo_depth.left;
        sl->kwait = moving ? 32 : 1 << 30;
    }

    // A short, damped loop excited by the cabinet. Recycle only its filtered
    // return below unity so it can ring without the nonlinear amp running away.
    const int delay = fx->rate / 650;
    const int write = 2 * sl->pos;
    const float input[2] = { inl, inr };
    float output[2], level[2];
    for (int c = 0; c < 2; ++c)
    {
        float *env = c ? &sl->hold_r : &sl->hold_l;
        const float a = fabsf(input[c]);
        *env += (a - *env) * (a > *env ? 0.05f : 0.0004f);
        level[c] = fmaxf(*env, 1e-4f);
    }
    const float active = k[8] > 0.f && fmaxf(sl->hold_l, sl->hold_r) > 1e-4f ? 1.f : 0.f;
    sl->hold_n += (active - sl->hold_n) * k[23];
    const float bloom = k[8] * sl->hold_n;
    const float guitar = mixfx__next(&sl->amp_input);

    for (int c = 0; c < 2; ++c)
    {
        float *z = sl->lp + 8 * c, *sv = sl->ap_state + 6 * c;

        // Bus mode tracks the send's level. Guitar input uses unity gain into the
        // nonlinear stages, so quieter picks stay cleaner with the same Drive.
        float input_gain = 1.f, output_gain = 1.f;
        if (guitar < 1.f)
        {
            input_gain = MIXFX_AMP_REF / level[c];
            output_gain = level[c] / MIXFX_AMP_REF;
            if (guitar > 0.f)
            {
                input_gain += (1.f - input_gain) * guitar;
                output_gain += (1.f - output_gain) * guitar;
            }
        }
        float x = input[c] * input_gain + 1e-20f;
        x -= mixfx__lp1(x, &z[0], k[0]);
        const float band = mixfx__lp1(x, &z[1], k[3]);
        x += (band - mixfx__lp1(band, &z[2], k[4])) * k[5];

        const float clean = x * 1.05f;
        const float gain = k[1] / (1.f + k[6] * z[6]);
        const float pre = x * gain;
        // Keep the original bus transfer. Crossfade only during an input switch.
        float driven = 0.f, sag = 0.f;
        if (guitar < 1.f)
        {
            driven = tanhf(pre + 0.22f) - 0.2165181f;
            sag = fabsf(driven);
            const float hard = fmaxf(-0.56f, fminf(0.87f, pre));
            driven += (hard - driven) * fmaxf(0.f, (drive - 0.2f) / 0.8f);
        }
        float *speaker = sl->guitar[c];
        if (guitar > 0.f)
        {
            // A biased first stage rounds hard picks. Filter its harmonics before
            // driving the second stage, instead of hard clipping the full band.
            const float push = 0.32f + 1.5f * drive * drive;
            const float first = mixfx__valve(pre * push + 0.32f) - mixfx__valve(0.32f);
            const float power = mixfx__valve(3.25f * mixfx__lp1(first, speaker, k[26]));
            driven += (power - driven) * guitar;
            sag += (fabsf(power) - sag) * guitar;
        }
        z[6] += (sag - z[6]) * (sag > z[6] ? 0.002f : 0.0002f);
        if (k[7] > 0.f)
        {
            // Play the rectified octave against the clipped fundamental.
            const float oct = fminf(1.f, 1.35f * fabsf(pre)) - 0.55f;
            float fuzz = fmaxf(-0.8f, fminf(1.f, driven * 0.35f + 1.6f * oct));
            if (k[25] > 0.f)
            {
                // The clipped input spends most of its time at the rectifier's ceiling.
                // At 11 derive the octave before clipping and keep the clipped note underneath.
                const float octave = fminf(0.65f, 1.7f * fabsf(x));
                const float body = fmaxf(-0.9f, fminf(1.f, driven + 0.65f * octave));
                fuzz += (body - fuzz) * k[25];
            }
            driven += (fuzz - driven) * k[7];
        }
        x = clean + (driven - clean) * fminf(1.f, drive * 3.2f);
        x -= mixfx__lp1(x, &z[3], 0.0015f);
        x = mixfx__lp1(x, &z[4], k[2]);
        x = mixfx__svf2(x, k + 13, sv + 2, AMP_HIGH);
        x += k[21] * mixfx__svf2(x, k + 17, sv + 4, AMP_BAND);
        x = mixfx__svf2(x, k + 9, sv, AMP_LOW);

        if (guitar > 0.f)
        {
            const float cone = x + 1.1f * mixfx__svf2(x, k + 28, speaker + 1, AMP_BAND);
            x += (mixfx__lp1(cone, speaker + 3, k[27]) - x) * guitar;
        }

        if (bloom > 1e-5f)
        {
            const float damped = mixfx__lp1(sl->mem[write + c], &z[7], k[22]);
            const float ring = damped - mixfx__lp1(damped, &z[5], 0.025f);
            sl->mem[write + c] = x * 0.60f + (0.55f + 0.30f * bloom) * ring;
            // Saturate the added ring softly while the loop gain remains below unity.
            x += (1.8f + 2.1f * k[25]) * bloom * ring / (1.f + fabsf(ring));
        }
        else
        {
            sl->mem[write + c] = z[5] = z[7] = 0.f;
        }
        output[c] = x * k[24] * output_gain;
    }
    if (++sl->pos >= delay) sl->pos = 0;
    *ol = output[0]; *or_ = output[1];
}

// Stereo-linked ducking. The dry mix keys the detector; only this return gets quieter.
static inline void mixfx__undertow(MixFx *fx, MixFxSlot *sl, float key,
                                  float inl, float inr, float *ol, float *or_)
{
    const int moving = sl->p[0].left || sl->p[2].left || sl->p[3].left ||
        ((sl->lfo_depth.cur > 0.f || sl->lfo_depth.left) &&
         (sl->lfo_target == 0 || sl->lfo_target == 2 || sl->lfo_target == 3));
    const float threshold = mixfx__param(sl, 0), depth = mixfx__param(sl, 1),
                attack = mixfx__param(sl, 2), recovery = mixfx__param(sl, 3);
    if (--sl->kwait <= 0)
    {
        const float frames_ms = (float)fx->rate / 1000.f;
        sl->k[0] = powf(10.f, (-36.f + 30.f * threshold) / 20.f);
        sl->k[1] = 1.f / (1.f + frames_ms * (1.f + 39.f * attack * attack));
        sl->k[2] = 1.f / (1.f + frames_ms * (35.f + 765.f * recovery * recovery));
        sl->kwait = moving ? 32 : 1 << 30;
    }
    float *envelope = &sl->lp[0];
    mixfx__lp1(key, envelope, key > *envelope ? sl->k[1] : sl->k[2]);
    const float gain = *envelope > sl->k[0] ? 1.f - depth * (1.f - sl->k[0] / *envelope) : 1.f;
    *ol = inl * gain;
    *or_ = inr * gain;
}

// ---- master EQ: TPT state-variable filters, two per side ---------------------------------

static inline void mixfx__eq_coefs(MixFx *fx)
{
    const float lo = fx->eq[MIXFX_LOWCUT].cur, hi = fx->eq[MIXFX_HIGHCUT].cur, q = fx->eq[MIXFX_RESO].cur;
    const float nyq = 0.45f * (float)fx->rate;
    float fl = 20.f * powf(150.f, lo);          // 20 Hz .. 3 kHz
    float fh = 100.f * powf(200.f, hi);         // 100 Hz .. 20 kHz
    if (fl > nyq) fl = nyq; if (fh > nyq) fh = nyq;
    const float k = 2.f - 1.85f * q;            // 2 (gentle) .. 0.15 (ringing)
    fx->hg = tanf(3.14159265f * fl / (float)fx->rate); fx->hk = k;
    fx->lg = tanf(3.14159265f * fh / (float)fx->rate); fx->lk = k;
    fx->ha = 1.f / (1.f + fx->hg * (fx->hg + k));
    fx->la = 1.f / (1.f + fx->lg * (fx->lg + k));
}

static inline float mixfx__svf(float x, float g, float k, float a1, float *s1, float *s2, int high)
{
    const float v1 = a1 * (*s1 + g * (x - *s2));
    const float v2 = *s2 + g * v1;
    *s1 = 2.f * v1 - *s1; *s2 = 2.f * v2 - *s2;
    return high ? x - k * v1 - v2 : v2;
}

static inline float mixfx__clip(float x) { return x > 1.f ? 1.f : x < -1.f ? -1.f : x; }

// ---- process ------------------------------------------------------------------------------

// dry: frames × 2 (interleaved), in and out. bus: frames × 6, the three sends; read, then
// left as it was (the caller clears it). Either may hold anything; the result is clipped.
static inline void mixfx_process(MixFx *fx, float *dry, const float *bus, int frames)
{
    if (!mixfx_active(fx) && fx->ghost_tail == 0)
    {
        for (int i = 0; i < 2 * frames; ++i) dry[i] = mixfx__clip(dry[i]);
        fx->tail = 0;
        return;
    }
    unsigned input_slots = 0;
    MixFx ghost_clock;
    if (fx->ghost_tail > 0)
    {
        ghost_clock.rate = fx->rate;
        ghost_clock.inv_rate = fx->inv_rate;
        ghost_clock.beat_s = fx->ghost_beat_s;
        ghost_clock.quarters_per_beat = fx->ghost_quarters;
        ghost_clock.beats_per_bar = fx->ghost_beats_per_bar;
    }
    for (int f = 0; f < frames; ++f)
    {
        float l = dry[2 * f], r = dry[2 * f + 1];
        for (int s = 0; s < MIXFX_SLOTS; ++s)
        {
            MixFxSlot *sl = &fx->slot[s];
            if (sl->type == MIXFX_OFF) continue;
            float il = bus ? bus[6 * f + 2 * s] : 0.f, ir = bus ? bus[6 * f + 2 * s + 1] : 0.f;
            if (il != 0.f || ir != 0.f) input_slots |= 1u << s;
            mixfx__lfo_next(sl);
            float ol = 0, or_ = 0;
            switch (sl->type)
            {
            case MIXFX_REVERB: mixfx__reverb(fx, sl, il, ir, &ol, &or_); break;
            case MIXFX_DELAY: mixfx__delay(fx, sl, il, ir, &ol, &or_); break;
            case MIXFX_NEBULOUS: mixfx__nebulous(fx, sl, il, ir, &ol, &or_); break;
            case MIXFX_CHORUS: mixfx__mod(fx, sl, il, ir, &ol, &or_, 0); break;
            case MIXFX_FLANGER: mixfx__mod(fx, sl, il, ir, &ol, &or_, 1); break;
            case MIXFX_GNARLY: mixfx__gnarly(fx, sl, il, ir, &ol, &or_); break;
            case MIXFX_AMP: mixfx__amp(fx, sl, il, ir, &ol, &or_); break;
            case MIXFX_UNDERTOW:
                mixfx__undertow(fx, sl, fmaxf(fabsf(dry[2 * f]), fabsf(dry[2 * f + 1])), il, ir, &ol, &or_);
                break;
            }
            const float lv = mixfx__param(sl, MIXFX_LEVEL) * mixfx__next(&sl->wet);
            l += ol * lv; r += or_ * lv;
        }
        if (fx->ghost_tail > 0)
        {
            MixFxSlot *sl = &fx->ghost;
            float ol = 0.f, or_ = 0.f;
            mixfx__lfo_next(sl);
            switch (sl->type)
            {
            case MIXFX_REVERB: mixfx__reverb(&ghost_clock, sl, 0.f, 0.f, &ol, &or_); break;
            case MIXFX_DELAY: mixfx__delay(&ghost_clock, sl, 0.f, 0.f, &ol, &or_); break;
            case MIXFX_NEBULOUS: mixfx__nebulous(&ghost_clock, sl, 0.f, 0.f, &ol, &or_); break;
            }
            const float fade = fminf(1.f, (float)fx->ghost_tail * fx->inv_rate * 20.f);
            const float lv = mixfx__param(sl, MIXFX_LEVEL) * mixfx__next(&sl->wet) * fade;
            l += ol * lv; r += or_ * lv;
            fx->ghost_tail--;
        }
        // master EQ: coefficients follow a glide every 16 frames
        const int eq_moving = fx->eq[0].left || fx->eq[1].left || fx->eq[2].left;
        for (int i = 0; i < 4; ++i) mixfx__next(&fx->eq[i]);
        if (fx->coef_wait <= 0) { mixfx__eq_coefs(fx); fx->coef_wait = eq_moving ? 16 : 1 << 30; }
        else fx->coef_wait--;
        if (fx->eq[MIXFX_LOWCUT].cur > 0.001f)
        {
            l = mixfx__svf(l, fx->hg, fx->hk, fx->ha, &fx->hp1[0], &fx->hp2[0], 1);
            r = mixfx__svf(r, fx->hg, fx->hk, fx->ha, &fx->hp1[1], &fx->hp2[1], 1);
        }
        if (fx->eq[MIXFX_HIGHCUT].cur < 0.999f)
        {
            l = mixfx__svf(l, fx->lg, fx->lk, fx->la, &fx->lp1[0], &fx->lp2[0], 0);
            r = mixfx__svf(r, fx->lg, fx->lk, fx->la, &fx->lp1[1], &fx->lp2[1], 0);
        }
        const float g = fx->eq[MIXFX_GAIN].cur;
        dry[2 * f] = mixfx__clip(l * g); dry[2 * f + 1] = mixfx__clip(r * g);
    }
    // Give the longer magnetic repeats time to ring even after the transport stops.
    fx->tail = fx->tail > frames ? fx->tail - frames : 0;
    fx->song_tail = fx->song_tail > frames ? fx->song_tail - frames : 0;
    if (input_slots && fx->tail < 3 * fx->rate) fx->tail = 3 * fx->rate;
    if ((input_slots & (1u << (MIXFX_SLOTS - 1))) && fx->song_tail < 3 * fx->rate)
        fx->song_tail = 3 * fx->rate;
    for (int s = 0; s < MIXFX_SLOTS; ++s)
    {
        const MixFxSlot *sl = &fx->slot[s];
        if ((input_slots & (1u << s)) && sl->type == MIXFX_NEBULOUS) {
            float magnets = sl->p[3].cur;
            if (sl->lfo_target == 3) magnets += (1.f - magnets) * sl->lfo_depth.target;
            const int tail = (int)fminf(12.f * fx->rate, sl->dtime * (1.6f + 7.5f * magnets));
            if (fx->tail < tail) fx->tail = tail;
            if (s == MIXFX_SLOTS - 1 && fx->song_tail < tail) fx->song_tail = tail;
        }
    }
}

#endif
