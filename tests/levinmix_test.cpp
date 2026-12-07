// Mix FX in LevinPlayer (levinmix.h): reads STÖRM's BUSS chunk, plays the effects, keeps the
// room across songs and lets the song's own effect ring out.
//   g++ -std=c++11 -O2 -w -I levinplayer/include -I levinplayer/include/external tests/levinmix_test.cpp -o /tmp/levinmix_test
//   /tmp/levinmix_test tests/fixtures/mixfx-project.levinaudio [song.levinaudio out.f32]
// (mixfx-project: two songs exported by STÖRM: one room, each its own slot 3, a "scene 1")
// With a song and out.f32: renders 20 s of it (as the STÖRM editor does, for comparing).
#include <stdlib.h>
#include <stddef.h>
#include <stdio.h>
#define JAR_XM_IMPLEMENTATION
#include "jar_xm.h"
#include "levinaudio.h"
#include "levinmix.h"
#include <stdio.h>
#include <vector>

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { ++failures; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static std::vector<unsigned char> read_file(const char *path)
{
    std::vector<unsigned char> data;
    FILE *f = fopen(path, "rb");
    if (!f) return data;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    data.resize((size_t)n);
    if (fread(data.data(), 1, (size_t)n, f) != (size_t)n) data.clear();
    fclose(f);
    return data;
}

static jar_xm_context_t *load_xm(const unsigned char *xm, uint32_t size, int rate)
{
    jar_xm_context_t *ctx = 0;
    if (jar_xm_create_context_safe(&ctx, (const char *)xm, size, (uint32_t)rate) != 0) return 0;
    jar_xm_set_max_loop_count(ctx, 0);
    jar_xm_set_interpolation(ctx, 3);
    jar_xm_reset(ctx);
    return ctx;
}

static float peak(const float *b, int n) { float p = 0; for (int i = 0; i < n; ++i) p = fmaxf(p, fabsf(b[i])); return p; }

static float render(LevinMix *mix, jar_xm_context_t *xm, float seconds, FILE *out = 0)
{
    float buf[LEVINMIX_BLOCK * 2], p = 0;
    const long total = (long)(seconds * (mix->rate ? mix->rate : 48000));
    for (long done = 0; done < total; done += LEVINMIX_BLOCK)
    {
        const int n = (int)(total - done < LEVINMIX_BLOCK ? total - done : LEVINMIX_BLOCK);
        if (levinmix_active(mix)) levinmix_render(mix, xm, buf, n);
        else jar_xm_generate_samples(xm, buf, (size_t)n);
        p = fmaxf(p, peak(buf, n * 2));
        if (out) fwrite(buf, sizeof(float), (size_t)n * 2, out);
    }
    return p;
}

int main(int argc, char **argv)
{
    const int rate = 48000;
    if (argc >= 4)
    {
        // one song, rendered as the editor renders it
        std::vector<unsigned char> data = read_file(argv[2]);
        LevinAudioFile file;
        if (!levinaudio_parse(data.data(), (uint32_t)data.size(), &file)) { printf("can't read %s\n", argv[2]); return 1; }
        static LevinMix mix; levinmix_init(&mix);
        jar_xm_context_t *xm = load_xm(file.module, file.module_size, rate);
        levinmix_song(&mix, file.buss, file.buss_size, rate, 250);
        FILE *out = fopen(argv[3], "wb");
        render(&mix, xm, 20, out);
        fclose(out);
        jar_xm_free_context(xm);
        levinmix_free(&mix);
        return 0;
    }
    if (argc < 2) { printf("usage: %s project.levinaudio [song.levinaudio out.f32]\n", argv[0]); return 2; }

    // ---- the BUSS chunk ----
    std::vector<unsigned char> data = read_file(argv[1]);
    LevinAudioFile pack;
    CHECK(levinaudio_parse(data.data(), (uint32_t)data.size(), &pack), "parse the project");
    CHECK(pack.buss != 0 && pack.song_count >= 1, "a project with Mix FX");
    LevinBuss b;
    CHECK(levinmix_parse(pack.buss, pack.buss_size, &b), "parse BUSS");
    printf("song 1: slots %d %d %d, %d scenes (%s, %s)\n", b.types[0], b.types[1], b.types[2], b.scene_count, b.scene[0].name, b.scene_count > 1 ? b.scene[1].name : "-");
    LevinBuss newer;
    CHECK(!levinmix_parse((const unsigned char *)"\2abc", 4, &newer), "a newer BUSS is refused");

    // ---- no Mix FX: plain playback, nothing allocated ----
    static LevinMix plain; levinmix_init(&plain);
    levinmix_song(&plain, 0, 0, rate, 250);
    CHECK(!levinmix_active(&plain), "no effects without a BUSS");

    // ---- song 1, then song 2 of the project ----
    static LevinMix mix; levinmix_init(&mix);
    jar_xm_context_t *xm = load_xm(pack.module, pack.module_size, rate);
    levinmix_song(&mix, pack.buss, pack.buss_size, rate, 250);
    CHECK(levinmix_active(&mix), "effects on");
    const int song_type = mix.fx.slot[2].type;
    if (song_type == MIXFX_OFF) printf("(song 1 has no slot 3 effect: nothing to ring out)\n");
    CHECK(render(&mix, xm, 4) > 0.01f, "song 1 plays");
    const int sc = levinmix_find_scene(&mix, mix.now.scene_count > 1 ? mix.now.scene[1].name : "default");
    levinmix_scene(&mix, sc, 400);
    CHECK(mix.scene == sc, "scene set");
    render(&mix, xm, 1);

    // song 2: patterns + the first song's instruments, its own BUSS
    LevinAudioFile song2;
    CHECK(levinaudio_song(&pack, 1, &song2), "song 2");
    uint32_t size2 = 0;
    unsigned char *joined = levinaudio_join_xm(song2.module, song2.module_size, pack.module, pack.module_size, &size2);
    CHECK(joined != 0, "join song 2");
    const float *room_mem = mix.fx.slot[0].mem;
    const float room_before = room_mem ? peak(room_mem, mix.fx.slot[0].mem_len) : 0;
    jar_xm_free_context(xm);
    xm = load_xm(joined, size2, rate);
    levinmix_song(&mix, song2.buss, song2.buss_size, rate, 250);
    LevinBuss b2; levinmix_parse(song2.buss, song2.buss_size, &b2);
    CHECK(mix.fx.slot[2].type == b2.types[2], "song 2's own slot 3 (%d)", b2.types[2]);
    // (a project exported by STÖRM has one room in every song; an older export may not)
    const int same_room = b2.types[0] == b.types[0] && b2.types[1] == b.types[1];
    if (!same_room) printf("(song 2 has another room: exported before the Environment / Song split)\n");
    CHECK(mix.fx.slot[0].type == b2.types[0] && mix.fx.slot[1].type == b2.types[1], "song 2's room (%d %d)", mix.fx.slot[0].type, mix.fx.slot[1].type);
    CHECK(!same_room || room_before == 0 || peak(mix.fx.slot[0].mem, mix.fx.slot[0].mem_len) == room_before, "the room isn't reset (its tail is still there)");
    CHECK(mix.scene == sc, "still in the same scene (%d)", mix.scene);
    if (song_type != MIXFX_OFF && song_type != b2.types[2])
        CHECK(mix.fx.ghost_tail == 0 || mix.fx.ghost.type == song_type, "a ghost is song 1's slot 3");
    CHECK(render(&mix, xm, 2) > 0.01f, "song 2 plays");

    // song 2's echo, fed, then back to song 1: the echo rings out under it, then it's gone
    if (b2.types[2] == MIXFX_DELAY || b2.types[2] == MIXFX_REVERB || b2.types[2] == MIXFX_NEBULOUS)
    {
        for (int ch = 0; ch < 8; ++ch) levinmix__gain(&mix, ch, 2, 0.8f, 0);
        render(&mix, xm, 2);
        jar_xm_free_context(xm);
        xm = load_xm(pack.module, pack.module_size, rate);
        levinmix_song(&mix, pack.buss, pack.buss_size, rate, 250);
        CHECK(mix.fx.ghost.type == b2.types[2] && mix.fx.ghost_tail > 0, "song 2's echo rings out (%d, %d frames)", mix.fx.ghost.type, mix.fx.ghost_tail);
        CHECK(mix.fx.slot[2].type == song_type, "song 1's own slot 3 is back");
        render(&mix, xm, 1);
        CHECK(mix.fx.ghost_tail > 0, "still ringing at 1 s");
        render(&mix, xm, 14);
        CHECK(mix.fx.ghost_tail == 0, "gone");
        levinmix_song(&mix, song2.buss, song2.buss_size, rate, 250);
        CHECK(mix.fx.ghost_tail == 0, "a song 3 that got no sound leaves no ghost");
    }

    // ---- a room from elsewhere: its scenes, the song's slot 3 ----
    LevinBuss other = b;
    other.types[0] = MIXFX_CHORUS; other.types[1] = MIXFX_OFF;
    strcpy(other.scene[0].name, "outside");
    other.scene_count = 1;
    // write it as a minimal BUSS: version, types, one scene, no routes
    std::vector<unsigned char> buss;
    buss.push_back(1);
    for (int s = 0; s < 3; ++s) buss.push_back((unsigned char)other.types[s]);
    buss.push_back(1);
    buss.push_back(7); for (const char *c = "outside"; *c; ++c) buss.push_back((unsigned char)*c);
    for (int s = 0; s < 3; ++s) for (int k = 0; k < 5; ++k) { float v = mixfx_defaults[other.types[s]][k]; unsigned char *p = (unsigned char *)&v; buss.insert(buss.end(), p, p + 4); }
    for (int k = 0; k < 4; ++k) { float v = levinmix_flat_eq[k]; unsigned char *p = (unsigned char *)&v; buss.insert(buss.end(), p, p + 4); }
    buss.push_back(0);
    levinmix_set_env(&mix, buss.data(), (uint32_t)buss.size(), rate, 250);
    CHECK(mix.fx.slot[0].type == MIXFX_CHORUS && mix.fx.slot[1].type == MIXFX_OFF, "the other room");
    CHECK(mix.fx.slot[2].type == b2.types[2], "the song keeps its slot 3");
    CHECK(mix.now.scene_count == 1 && strcmp(mix.now.scene[0].name, "outside") == 0, "the other room's scenes");
    CHECK(levinmix_find_scene(&mix, "outside") == 0, "find its scene");
    render(&mix, xm, 1);
    levinmix_set_env(&mix, 0, 0, rate, 250);
    CHECK(mix.fx.slot[0].type == b2.types[0], "back to the song's room");

    // ---- a plain song after: no sends, the room keeps ringing ----
    levinmix_song(&mix, 0, 0, rate, 250);
    CHECK(levinmix_active(&mix) && mix.fx.slot[2].type == MIXFX_OFF, "a song without Mix FX: no slot 3");
    CHECK(mix.fx.slot[0].type == b2.types[0], "the room stays");

    free(joined);
    jar_xm_free_context(xm);
    levinmix_free(&mix);
    printf(failures ? "%d failed\n" : "levinmix: ok\n", failures);
    return failures ? 1 : 0;
}
