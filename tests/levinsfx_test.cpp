// Sound effects in the music's room (levinsfx.h).
//   g++ -std=c++11 -O2 -w -I levinplayer/include -I levinplayer/include/external tests/levinsfx_test.cpp -o /tmp/levinsfx_test && /tmp/levinsfx_test
#include <stdlib.h>
#include <stddef.h>
#include <stdio.h>
#include <vector>
#include <time.h>
#define JAR_XM_IMPLEMENTATION
#include "jar_xm.h"
#include "levinsfx.h"

static int failures = 0;
#define CHECK(x, what) do { if (!(x)) { printf("FAILED: %s\n", what); ++failures; } } while (0)

static double energy(const std::vector<float> &x, size_t from = 0, size_t to = 0)
{ double e = 0; if (!to) to = x.size(); for (size_t i = from; i < to; ++i) e += (double)x[i] * x[i]; return e; }
static double edges(const std::vector<float> &x) { double e = 0; for (size_t i = 2; i < x.size(); ++i) { double d = x[i] - x[i - 2]; e += d * d; } return e; }
static std::vector<float> run(LevinSfx *s, const LevinMix *m, int frames, int step = 480)
{ std::vector<float> out((size_t)frames * 2); for (int f = 0; f < frames; f += step) levinsfx_mix(s, m, &out[2 * f], frames - f < step ? frames - f : step); return out; }

static void f32(std::vector<unsigned char> &b, float v) { unsigned char *p = (unsigned char *)&v; b.insert(b.end(), p, p + 4); }
// two scenes: "outside" (sounds dry) and "cave" (a reverb, the FX Bank sent to it, highs cut)
static std::vector<unsigned char> room()
{
    std::vector<unsigned char> b = { 1, MIXFX_REVERB, 0, 0, 2 };
    const char *names[2] = { "outside", "cave" };
    for (int i = 0; i < 2; ++i)
    {
        b.push_back((unsigned char)strlen(names[i])); for (const char *c = names[i]; *c; ++c) b.push_back((unsigned char)*c);
        for (int s = 0; s < 3; ++s) for (int k = 0; k < 5; ++k) f32(b, mixfx_defaults[s ? 0 : MIXFX_REVERB][k]);
        f32(b, 0); f32(b, i ? 0.35f : 1.f); f32(b, 0); f32(b, 1);
    }
    b.push_back(0);
    const char *t = "RTE1"; b.insert(b.end(), t, t + 4); b.push_back(0);
    t = "FXR1"; b.insert(b.end(), t, t + 4);
    f32(b, 0); f32(b, 0); f32(b, 0); f32(b, 1);
    f32(b, 0.8f); f32(b, 0); f32(b, 0); f32(b, 0.6f);
    return b;
}

int main()
{
    const int rate = 48000;
    std::vector<int16_t> click(3200), hum(320);
    for (size_t i = 0; i < click.size(); ++i) click[i] = (int16_t)(12000 * sin(i * 0.9) * exp(-(double)i / 500));
    for (size_t i = 0; i < hum.size(); ++i) hum[i] = (int16_t)(9000 * sin(2 * M_PI * i / 32));

    static LevinSfx s; static LevinMix m;
    levinsfx_init(&s, rate); levinmix_init(&m);
    levinsfx_follow(&s, &m, 0);
    CHECK(!s.fx_ok && levinsfx_quiet(&s), "nothing allocated until there's a room");

    // ---- plain playing: heard from the first frame, ends, and leaves silence ----
    const int c = levinsfx_load(&s, click.data(), (int)click.size(), 32000, 0), h = levinsfx_load(&s, hum.data(), (int)hum.size(), 32000, 1);
    CHECK(c && h && c != h, "loaded");
    CHECK(!levinsfx_play(&s, 99, 1, 1, 0, 0, 0) && !levinsfx_play(&s, 0, 1, 1, 0, 0, 0), "no such sound");
    uint32_t a = levinsfx_play(&s, c, 1, 1, 0, 0, 0);
    std::vector<float> x = run(&s, &m, 4000), dry = run(&s, &m, 2000);
    CHECK(energy(x, 0, 96) > 0.1, "in the first millisecond");
    dry.insert(dry.begin(), x.begin(), x.end());
    CHECK(!levinsfx_playing(&s, a) && levinsfx_quiet(&s) && energy(run(&s, &m, 4800)) == 0, "over, and silent");
    levinsfx_play(&s, c, 1, 2, -1, 0, 0);
    x = run(&s, &m, 6000);
    double right = 0; for (size_t i = 1; i < x.size(); i += 2) right += fabs(x[i]);
    CHECK(right == 0 && energy(x, 4900) == 0 && energy(x, 0, 4700) > 0, "left only, twice as fast");

    // ---- a loop: goes on, moves without a jump, fades ----
    uint32_t l = levinsfx_play(&s, h, 0.5f, 1, 0, 0, 0);
    x = run(&s, &m, rate);
    CHECK(energy(x, x.size() - 9600) > 1, "still going");
    levinsfx_set(&s, l, 1, 1.5f, 0.5f, 50);
    std::vector<float> y = run(&s, &m, rate);
    double step = 0; for (size_t i = 2; i < y.size(); ++i) step = fmax(step, fabs(y[i] - y[i - 2]));
    CHECK(step < 0.10, "no jump as it changes");
    CHECK(levinsfx_stop(&s, l, 100) && !levinsfx_set(&s, l, 1, 1, 0, 0), "stopping");
    run(&s, &m, 4700); CHECK(levinsfx_playing(&s, l), "fading"); run(&s, &m, 300); CHECK(!levinsfx_playing(&s, l), "gone");

    // ---- the room, with no music playing at all ----
    std::vector<unsigned char> buss = room();
    levinmix_set_env(&m, buss.data(), (uint32_t)buss.size(), rate, 0);
    levinsfx_follow(&s, &m, 0);
    CHECK(s.fx_ok && s.fx.slot[0].type == MIXFX_REVERB && s.fx.slot[0].mem != m.fx.slot[0].mem, "a rack of its own");
    levinsfx_play(&s, c, 1, 1, 0, 0, 0);
    std::vector<float> outside = run(&s, &m, rate);
    double off = 0; for (size_t i = 0; i < dry.size(); ++i) off += fabs(outside[i] - dry[i]);
    CHECK(off < 1e-3, "outside: exactly the dry sound");
    levinmix_scene(&m, levinmix_find_scene(&m, "cave"), 0); levinsfx_follow(&s, &m, 0);
    levinsfx_play(&s, c, 1, 1, 0, 0, 0);
    std::vector<float> cave = run(&s, &m, 2 * rate);
    CHECK(energy(cave, 12000, 40000) > 1e-3 && energy(outside, 12000) == 0, "the cave rings after the sound has ended");
    CHECK(edges(cave) / energy(cave) < 0.5 * edges(outside) / energy(outside), "the cave's EQ takes the highs off a sound");
    run(&s, &m, 4 * rate);
    levinsfx_play(&s, c, 1, 1, 0, 0, 1);
    std::vector<float> button = run(&s, &m, 6000);
    off = 0; for (size_t i = 0; i < button.size(); ++i) off += fabs(button[i] - dry[i]);
    CHECK(off < 1e-3, "a button goes round the room");

    // ---- the game's own levels ----
    levinsfx_set_mix(&s, LEVINSFX_SEND1, 0); levinsfx_set_mix(&s, LEVINSFX_HIGHCUT, 1); levinsfx_set_mix(&s, LEVINSFX_DRY, 1); levinsfx_follow(&s, &m, 0);
    levinsfx_play(&s, c, 1, 1, 0, 0, 0);
    x = run(&s, &m, rate); off = 0; for (size_t i = 0; i < dry.size(); ++i) off += fabs(x[i] - dry[i]);
    CHECK(off < 1e-3, "the game took the room away");
    run(&s, &m, 4 * rate);
    levinmix_scene(&m, 0, 0); levinmix_scene(&m, 1, 0); levinsfx_follow(&s, &m, 0);
    CHECK(s.route[LEVINSFX_SEND1].cur == 0, "held through a change of scene");
    levinsfx_release_mix(&s); levinsfx_follow(&s, &m, 0);
    CHECK(fabs(s.route[LEVINSFX_SEND1].cur - 0.8f) < 1e-6, "and back to the scene's");
    levinsfx_play(&s, h, 1, 1, 0, 0, 0); run(&s, &m, 4800);
    levinsfx_set_mix(&s, LEVINSFX_SEND1, 0.1f); levinsfx_follow(&s, &m, 200);
    run(&s, &m, 4800); CHECK(s.route[0].cur < 0.79f && s.route[0].cur > 0.11f, "gliding"); run(&s, &m, 6000); CHECK(fabs(s.route[0].cur - 0.1f) < 1e-6, "there");
    levinsfx_stop_all(&s, 0); run(&s, &m, 9 * rate);

    // ---- too many at once; unloading while one plays ----
    uint32_t loop = levinsfx_play(&s, h, 0.2f, 1, 0, 0, 0), first = levinsfx_play(&s, c, 0.1f, 1, 0, 0, 0);
    for (int i = 0; i < 60; ++i) CHECK(levinsfx_play(&s, c, 0.5f, 1, 0, 0, 0), "always room for another");
    CHECK(levinsfx_playing(&s, loop) && !levinsfx_playing(&s, first), "the quietest one-shot gave way, never a loop");
    levinsfx_unload(&s, c); levinsfx_unload(&s, h);
    CHECK(s.sound[c].pcm && !levinsfx_play(&s, c, 1, 1, 0, 0, 0), "kept until it stops, not played again");
    x = run(&s, &m, rate); for (size_t i = 0; i < x.size(); ++i) CHECK(isfinite(x[i]), "finite");
    CHECK(!s.sound[c].pcm && !s.sound[h].pcm, "freed");

    // ---- cost ----
    const int c2 = levinsfx_load(&s, hum.data(), (int)hum.size(), 32000, 1);
    for (int i = 0; i < 8; ++i) levinsfx_play(&s, c2, 0.1f, 1 + i * 0.1f, 0, 0, 0);
    clock_t t = clock(); run(&s, &m, 20 * rate); 
    printf("8 sounds in a reverb: %.2f%% of one core; rack %zu KB\n", 100.0 * (clock() - t) / CLOCKS_PER_SEC / 20,
           (size_t)(s.fx.slot[0].mem_len + s.fx.slot[1].mem_len + s.fx.slot[2].mem_len) * 4 / 1024);
    levinsfx_free(&s); levinmix_free(&m);
    printf(failures ? "%d failed\n" : "levinsfx: ok\n", failures);
    return failures ? 1 : 0;
}
