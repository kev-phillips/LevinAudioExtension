// raudio.cpp
// Extension lib defines
#define LIB_NAME "levinplayer"
#define MODULE_NAME "levinplayer"

// include the Defold SDK
#include <dmsdk/sdk.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdint.h>
#undef PlaySound
#include "levinplayer_private.h"
#include "levinaudio.h"
#include "levinrecordings.h"

#define XM_NOTE_OFF 97
#define XM_NOTE_IS_VALID(n) ((n) > 0 && (n) < XM_NOTE_OFF)
#define FADE_CHANNEL_CAPACITY 64

typedef struct FadeState {
    bool active;
    float start;
    float target;
    float duration;
    float elapsed;
    bool stopWhenDone;
} FadeState;

static FadeState music_fade = { 0 };
static FadeState channel_fades[FADE_CHANNEL_CAPACITY] = {};
static float current_music_volume = 1.0f;

// Metadata from a loaded .levinaudio file. Points into resource_music_data,
// so it is only valid while that buffer is alive.
static const char *music_meta = 0;
static uint32_t music_meta_size = 0;

static float MaxFloat(float a, float b)
{
    return a > b ? a : b;
}

static float Clamp01(float value)
{
    if (value < 0.0f) return 0.0f;
    if (value > 1.0f) return 1.0f;
    return value;
}

static float LerpFloat(float a, float b, float t)
{
    return a + (b - a) * t;
}

static void ClearFadeState()
{
    memset(&music_fade, 0, sizeof(music_fade));
    memset(channel_fades, 0, sizeof(channel_fades));
}

static void ApplyMusicVolume(float volume)
{
    current_music_volume = MaxFloat(0.0f, volume);
    if (IsMusicReady(music))
    {
        SetMusicVolume(music, current_music_volume);
    }
}

static void UpdateFade(FadeState *fade, float dt, float *out_value, bool *out_done)
{
    if (!fade->active)
    {
        *out_done = false;
        return;
    }

    fade->elapsed += MaxFloat(0.0f, dt);
    float t = fade->duration <= 0.0f ? 1.0f : Clamp01(fade->elapsed / fade->duration);
    *out_value = LerpFloat(fade->start, fade->target, t);
    *out_done = t >= 1.0f;
    if (*out_done)
    {
        fade->active = false;
    }
}

static void UpdateFadeState(float dt)
{
    if (!IsMusicReady(music))
    {
        ClearFadeState();
        return;
    }

    float value = 0.0f;
    bool done = false;
    UpdateFade(&music_fade, dt, &value, &done);
    if (music_fade.active || done)
    {
        ApplyMusicVolume(value);
        if (done && music_fade.stopWhenDone)
        {
            StopMusicStream(music);
        }
    }

    for (int i = 0; i < FADE_CHANNEL_CAPACITY; ++i)
    {
        UpdateFade(&channel_fades[i], dt, &value, &done);
        if (channel_fades[i].active || done)
        {
            SetMusicChannelVolume(music, i + 1, value);
        }
    }
}

// A project's songs (Export for games): the parsed file (pointing into resource_music_data),
// and the song playing, built as its patterns with the project's instruments.
static LevinAudioFile music_pack;
static int music_pack_loaded = 0;
static int music_song = 0;
static unsigned char *music_song_xm = 0;

static void FreeResourceMusicData()
{
    music_meta = 0;
    music_meta_size = 0;
    music_pack_loaded = 0;
    music_song = 0;
    if (music_song_xm) { free(music_song_xm); music_song_xm = 0; }
    if (resource_music_data)
    {
        free(resource_music_data);
        resource_music_data = 0;
        resource_music_size = 0;
    }
}

static const char *GetFileExtension(const char *filePath)
{
    const char *dot = strrchr(filePath, '.');
    if (!dot || dot == filePath) return "";
    return dot;
}

static bool IsLevinAudioPath(const char *filePath)
{
    const char *ext = GetFileExtension(filePath);
    const char *want = ".levinaudio";
    if (strlen(ext) != strlen(want)) return false;
    for (size_t i = 0; want[i]; ++i)
    {
        char c = ext[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != want[i]) return false;
    }
    return true;
}

// Mix FX (1.5): a new song's BUSS chunk goes to the effects (levinmix.h, in raudio.cpp). The
// room isn't reset by a new song: what stays the same keeps ringing, the rest glides.
#define MIX_GLIDE_MS 250.f
static int MetaInt(const char *meta, uint32_t size, const char *key)
{
    if (!meta || !size) return 0;
    const size_t klen = strlen(key);
    for (uint32_t i = 0; i + klen + 2 < size; ++i)
    {
        if (meta[i] != '"' || memcmp(meta + i + 1, key, klen) != 0 || meta[i + 1 + klen] != '"') continue;
        uint32_t j = i + 2 + (uint32_t)klen;
        while (j < size && (meta[j] == ':' || meta[j] == ' ')) ++j;
        int v = 0;
        while (j < size && meta[j] >= '0' && meta[j] <= '9') v = v * 10 + (meta[j++] - '0');
        return v;
    }
    return 0;
}
static void MixForSong(const LevinAudioFile *file, const Music &m)
{
    if (!IsMusicReady(m)) return;
    LevinMixRowsPerBar(file ? MetaInt(file->meta, file->meta_size, "rows_per_bar") : 0);
    LevinMixSong(file ? file->buss : 0, file ? file->buss_size : 0, (int)m.stream.sampleRate, MIX_GLIDE_MS);
}

// Loads music from resource_music_data, which the caller has already filled.
// Plain XM/MOD/OGG/etc. use `ext`; a .levinaudio container (detected by its
// magic bytes, whatever the file is called) is unwrapped first and its
// metadata kept for music_metadata().
// Decoded recordings of the current .levinaudio file (its slices point into them).
// Freed whenever the music is unloaded.
static LevinRecordings music_recordings = {};

static Music LoadMusicFromResourceData(const char *ext, const char *label)
{
    const unsigned char *bytes = (const unsigned char *)resource_music_data;
    if (levinaudio_is_container(bytes, resource_music_size))
    {
        LevinAudioFile file;
        if (levinaudio_parse(bytes, resource_music_size, &file))
        {
            music_meta = file.meta;
            music_meta_size = file.meta_size;
            music_pack = file;
            music_pack_loaded = 1;
            music_song = 0;
            Music m = LoadMusicStreamFromMemory(file.module_ext, file.module, (int)file.module_size);
            // Recordings (1.3): decode the Ogg audio once and lend its slices to the module's samples
            if (IsMusicReady(m) && file.slice_count && file.module_ext[1] == 'x')
            {
                levinrecordings_free(&music_recordings);
                int attached = levinrecordings_attach(&music_recordings, &file, (jar_xm_context_t *)m.ctxData);
                if (attached < file.slice_count)
                    dmLogWarning("levinplayer: '%s': %d of %d recording slices could not be loaded.", label, file.slice_count - attached, file.slice_count);
            }
            MixForSong(&file, m);
            return m;
        }
        if (IsLevinAudioPath(label))
        {
            dmLogError("levinplayer: '%s' is not a valid .levinaudio file (or needs a newer player).", label);
            return Music();
        }
        // Not ours after all (e.g. a MOD whose title happens to start with "LVNA"): load it normally.
    }
    Music plain = LoadMusicStreamFromMemory(ext, bytes, (int)resource_music_size);
    MixForSong(0, plain);
    return plain;
}

// Reads a whole file into resource_music_data. Used for .levinaudio files
// loaded by path, since raylib's path loader doesn't know the container.
static bool ReadFileIntoResourceData(const char *filePath)
{
    FILE *f = fopen(filePath, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0)
    {
        fclose(f);
        return false;
    }
    resource_music_data = malloc((size_t)size);
    if (!resource_music_data)
    {
        fclose(f);
        return false;
    }
    size_t got = fread(resource_music_data, 1, (size_t)size, f);
    fclose(f);
    if (got != (size_t)size)
    {
        FreeResourceMusicData();
        return false;
    }
    resource_music_size = (uint32_t)size;
    return true;
}

static void patch_path()
{
    #if defined(DM_PLATFORM_LINUX) || defined(DM_PLATFORM_WINDOWS) || defined(DM_PLATFORM_OSX) || defined(DM_PLATFORM_IOS) // #ifndef DM_PLATFORM_ANDROID
    char *bundlePath = new char[strlen(path) + strlen(asset_path) + 1];
    strcpy(bundlePath, path);
    strcat(bundlePath, asset_path);
    path = bundlePath;
    dmLogInfo("Patched: %s", path);
    #endif
}

// How XM samples are read between their points, kept across songs: 1 linear (as before),
// 2 cubic, 3 8-tap windowed sinc, 0 none. Set with levinplayer.set_interpolation().
static int interpolation_mode = 1;
static void ApplyInterpolation()
{
    if (IsMusicReady(music)) SetMusicInterpolation(music, interpolation_mode);
}

static int setinterpolation(lua_State *L)
{
    int mode = -1;
    if (lua_type(L, 1) == LUA_TSTRING)
    {
        const char *name = lua_tostring(L, 1);
        if (strcmp(name, "none") == 0) mode = 0;
        else if (strcmp(name, "linear") == 0) mode = 1;
        else if (strcmp(name, "cubic") == 0) mode = 2;
        else if (strcmp(name, "sinc") == 0) mode = 3;
    }
    else mode = (int)luaL_checkinteger(L, 1);
    if (mode < 0 || mode > 3) return luaL_error(L, "set_interpolation: use \"linear\", \"cubic\", \"sinc\" or \"none\"");
    interpolation_mode = mode;
    ApplyInterpolation();
    return 0;
}

static int getinterpolation(lua_State *L)
{
    static const char *names[] = { "none", "linear", "cubic", "sinc" };
    lua_pushstring(L, names[interpolation_mode]);
    return 1;
}

static int buildpath(lua_State *L)
{
    const char *build_path = luaL_checkstring(L, 1);
    if (build_path != NULL && build_path[0] != '\0')
    {
        path = build_path;
        dmLogInfo("Music Base Path for Defold Editor: %s", path);
        return 0;
    }
    else
    {
        dmLogError("build_path cannot be empty. Please provide a full path of your project folder when building on Defold Editor.");
        return 0;
    }
}

static int mastervolume(lua_State *L)
{
    double volume = luaL_checknumber(L, 1);
    SetMasterVolume(volume);
    return 0;
}


// The music's level, leaving sound effects alone: levinplayer.music_gain(0.8)
static int musicgain(lua_State *L)
{
    SetMusicGain((float)luaL_checknumber(L, 1));
    return 0;
}

static int loadmusic(lua_State *L)
{
    const char *str = luaL_checkstring(L, 1);
    if (IsMusicReady(music))
    {
        if (IsMusicStreamPlaying(music)) FadeOutAudioOutput();
        StopMusicStream(music);
        UnloadMusicStream(music);
        RestoreAudioOutput(false);
        levinrecordings_free(&music_recordings);
        music = Music();
    }
    FreeResourceMusicData();
    ClearFadeState();

    char *bundlePath = new char[strlen(path) + strlen(str) + 1];
    strcpy(bundlePath, path);
    strcat(bundlePath, str);

    #if defined(DM_PLATFORM_HTML5)
        std::regex pattern(".*(?=\/)[/]");
        std::string result = std::regex_replace(bundlePath, pattern, "");
        char *cstr = new char[result.length() + 1];
        strcpy(cstr, result.c_str());
        bundlePath = cstr;
        dmLogInfo("File for HTML: %s", bundlePath);
    #endif

    music_count++;
    if (IsLevinAudioPath(bundlePath))
    {
        if (ReadFileIntoResourceData(bundlePath))
        {
            music = LoadMusicFromResourceData(".levinaudio", bundlePath);
        }
        else
        {
            dmLogError("load_music: could not read '%s'.", bundlePath);
        }
    }
    else
    {
        music = LoadMusicStream(bundlePath);
        MixForSong(0, music);
    }

    if (music.isLoaded)
    {
        ApplyInterpolation();
        dmLogInfo("\nMusic locked and loaded.\n");
    }
    else
    {
        dmLogInfo("\nMusic not loaded\n");
    }
            
    return 0;
}

static int loadmusic_resource(lua_State *L)
{
    const char *resource_path = luaL_checkstring(L, 1);
    if (resource_path == NULL || resource_path[0] == '\0')
    {
        dmLogError("load_music_resource: resource path cannot be empty.");
        return 0;
    }

    if (resource_factory == 0)
    {
        dmLogError("load_music_resource: resource factory not available.");
        return 0;
    }

    void *raw_data = 0;
    uint32_t raw_size = 0;
    dmResource::Result result = dmResource::GetRaw(resource_factory, resource_path, &raw_data, &raw_size);
    if (result != dmResource::RESULT_OK || raw_data == 0 || raw_size == 0)
    {
        dmLogError("load_music_resource: failed to load '%s' (result=%d).", resource_path, result);
        return 0;
    }

    if (IsMusicReady(music))
    {
        if (IsMusicStreamPlaying(music)) FadeOutAudioOutput();
        StopMusicStream(music);
        UnloadMusicStream(music);
        RestoreAudioOutput(false);
        levinrecordings_free(&music_recordings);
        music = Music();
    }
    FreeResourceMusicData();
    ClearFadeState();

    resource_music_data = malloc(raw_size);
    if (!resource_music_data)
    {
        dmLogError("load_music_resource: out of memory for '%s'.", resource_path);
        return 0;
    }

    memcpy(resource_music_data, raw_data, raw_size);
    resource_music_size = raw_size;
    // dmResource::GetRaw returns resource data managed by Defold; do not release raw_data here.
    const char *ext = GetFileExtension(resource_path);
    music = LoadMusicFromResourceData(ext, resource_path);
    ApplyInterpolation();

    if (!IsMusicReady(music))
    {
        dmLogError("load_music_resource: could not load music data for '%s'.", resource_path);
    }

    return 0;
}

static int ismusicplaying(lua_State *L)
{
    bool playing = IsMusicReady(music) && IsMusicStreamPlaying(music);
    lua_pushboolean(L, playing);
    return 1;
}

// Returns the JSON metadata string from a loaded .levinaudio file, or nil
// for plain XM/MOD files (or when nothing is loaded).
static int musicmetadata(lua_State *L)
{
    if (!IsMusicReady(music) || music_meta == 0 || music_meta_size == 0)
    {
        lua_pushnil(L);
        return 1;
    }
    lua_pushlstring(L, music_meta, music_meta_size);
    return 1;
}

// ---- Mix FX (1.5) ----------------------------------------------------------------------
// Scenes: the room's settings for a place ("cave", "underwater"), glided to over ms.
//   levinplayer.fx_scene("cave", 800) -> true, or false if there's no scene of that name
static int fxscene(lua_State *L)
{
    const char *name = luaL_checkstring(L, 1);
    const float ms = (float)luaL_optnumber(L, 2, 0);
    lua_pushboolean(L, LevinMixScene(name, ms));
    return 1;
}
static int fxscenes(lua_State *L)
{
    lua_newtable(L);
    for (int i = 0; i < LevinMixSceneCount(); ++i)
    {
        lua_pushstring(L, LevinMixSceneName(i));
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}
static int fxcurrentscene(lua_State *L)
{
    const char *name = LevinMixSceneName(LevinMixCurrentScene());
    if (name) lua_pushstring(L, name); else lua_pushnil(L);
    return 1;
}
// A room from another .levinaudio file (its Mix FX slots 1, 2, EQ and scenes), for whatever
// song plays: levinplayer.fx_load_env("/music/cave.levinaudio", 600). The file isn't kept.
static int fxloadenv(lua_State *L)
{
    const char *resource_path = luaL_checkstring(L, 1);
    const float ms = (float)luaL_optnumber(L, 2, MIX_GLIDE_MS);
    void *raw = 0; uint32_t size = 0;
    if (resource_factory == 0 || dmResource::GetRaw(resource_factory, resource_path, &raw, &size) != dmResource::RESULT_OK || !raw)
    {
        dmLogError("fx_load_env: could not load '%s'.", resource_path);
        lua_pushboolean(L, 0);
        return 1;
    }
    LevinAudioFile file;
    if (!levinaudio_parse((const unsigned char *)raw, size, &file) || !file.buss)
    {
        dmLogError("fx_load_env: '%s' has no Mix FX.", resource_path);
        lua_pushboolean(L, 0);
        return 1;
    }
    LevinMixSetEnv(file.buss, file.buss_size, ms);
    lua_pushboolean(L, 1);
    return 1;
}
// Back to the room the song came with.
static int fxclearenv(lua_State *L)
{
    LevinMixSetEnv(0, 0, (float)luaL_optnumber(L, 1, MIX_GLIDE_MS));
    return 0;
}

// ---- Sound effects in the room (1.6, levinsfx.h) -------------------------------------------
// Sounds are PCM strings (STÖRM's levinfx.lua makes them from an FX Bank at run time).
//   local id = levinplayer.sfx_load(pcm, rate, loop)      -- 16-bit mono; nil if it can't
//   local h = levinplayer.sfx_play(id, gain, speed, pan, direct, send1, send2, send3)
//   levinplayer.sfx_set(h, gain, speed, pan, ms)          -- nil leaves a setting alone
//   levinplayer.sfx_mix({ send1 = 0.5, highcut = 0.3 }, ms)   -- the game's own levels; nil: the scene's
static float OptNumber(lua_State *L, int at, float otherwise) { return lua_isnoneornil(L, at) ? otherwise : (float)luaL_checknumber(L, at); }
static int sfxload(lua_State *L)
{
    size_t size = 0;
    const char *pcm = luaL_checklstring(L, 1, &size);
    const int id = LevinSfxLoad(pcm, (int)(size / 2), (int)luaL_checkinteger(L, 2), lua_toboolean(L, 3));
    if (id) lua_pushinteger(L, id); else lua_pushnil(L);
    return 1;
}
static int sfxunload(lua_State *L) { LevinSfxUnload((int)luaL_checkinteger(L, 1)); return 0; }
static int sfxplay(lua_State *L)
{
    const float sends[3] = { OptNumber(L, 6, 0), OptNumber(L, 7, 0), OptNumber(L, 8, 0) };
    const unsigned int handle = LevinSfxPlay((int)luaL_checkinteger(L, 1), OptNumber(L, 2, 1), OptNumber(L, 3, 1), OptNumber(L, 4, 0), sends, lua_toboolean(L, 5));
    if (handle) lua_pushinteger(L, (lua_Integer)handle); else lua_pushnil(L);
    return 1;
}
static int sfxset(lua_State *L)
{
    lua_pushboolean(L, LevinSfxSet((unsigned int)luaL_checkinteger(L, 1), OptNumber(L, 2, NAN), OptNumber(L, 3, NAN), OptNumber(L, 4, NAN), OptNumber(L, 5, 40)));
    return 1;
}
static int sfxstop(lua_State *L) { lua_pushboolean(L, LevinSfxStop((unsigned int)luaL_checkinteger(L, 1), OptNumber(L, 2, 0))); return 1; }
static int sfxstopall(lua_State *L) { LevinSfxStopAll(OptNumber(L, 1, 60)); return 0; }
static int sfxplaying(lua_State *L) { lua_pushboolean(L, LevinSfxPlaying((unsigned int)luaL_checkinteger(L, 1))); return 1; }
static int sfxvolume(lua_State *L) { LevinSfxVolume((float)luaL_checknumber(L, 1), OptNumber(L, 2, 0)); return 0; }
static int sfxmix(lua_State *L)
{
    static const char *names[8] = { "send1", "send2", "send3", "dry", "lowcut", "highcut", "reso", "level" };
    const float ms = OptNumber(L, 2, 0);
    if (lua_isnoneornil(L, 1)) { LevinSfxMix(0, ms); return 0; }
    luaL_checktype(L, 1, LUA_TTABLE);
    float levels[8];
    for (int k = 0; k < 8; ++k)
    {
        lua_getfield(L, 1, names[k]);
        levels[k] = lua_isnil(L, -1) ? NAN : (float)luaL_checknumber(L, -1);
        lua_pop(L, 1);
    }
    LevinSfxMix(levels, ms);
    return 0;
}

// Sections: a stretch of the song's order list (orders from 0) that loops on its own, and
// moving to another at the next boundary: 1 row, 2 bar, 3 pattern, 4 when the playing section
// (or the song) comes round. The helper's player.play_section(name) uses these. XM only.
static int setsection(lua_State *L)
{
    int from = (int)luaL_checkinteger(L, 1);
    int to = (int)luaL_optinteger(L, 2, from);
    if (!IsMusicReady(music)) { dmLogWarning("set_section: no music loaded."); return 0; }
    SetMusicSection(music, from, to);
    return 0;
}

static int queuesection(lua_State *L)
{
    int from = (int)luaL_checkinteger(L, 1);
    int to = (int)luaL_optinteger(L, 2, from);
    int boundary = (int)luaL_optinteger(L, 3, 2);
    int rows_per_bar = (int)luaL_optinteger(L, 4, 16);
    if (!IsMusicReady(music)) { dmLogWarning("queue_section: no music loaded."); return 0; }
    QueueMusicSection(music, from, to, boundary, rows_per_bar);
    return 0;
}

static int sectionfrom(lua_State *L)
{
    int from = -1;
    if (IsMusicReady(music)) GetMusicSection(music, &from, NULL);
    lua_pushinteger(L, from);
    return 1;
}

static int sectionto(lua_State *L)
{
    int to = -1;
    if (IsMusicReady(music)) GetMusicSection(music, NULL, &to);
    lua_pushinteger(L, to);
    return 1;
}

static int issectionwaiting(lua_State *L)
{
    lua_pushboolean(L, IsMusicReady(music) && GetMusicSection(music, NULL, NULL) != 0);
    return 1;
}

// ---- the songs of a project (a game file from STÖRM's Export for games) ----
// music_song_count(): how many songs the loaded file holds (1 for an ordinary file, 0 for none
// or a plain XM/MOD). music_song_metadata(i): song i's metadata (JSON), from 1. select_song(i):
// make song i the music (stopped, ready for play_music), its metadata music_metadata().
static int musicsongcount(lua_State *L)
{
    lua_pushinteger(L, IsMusicReady(music) && music_pack_loaded ? levinaudio_song_count(&music_pack) : 0);
    return 1;
}

static int musicsongmetadata(lua_State *L)
{
    const int index = (int)luaL_checkinteger(L, 1) - 1;
    LevinAudioFile song;
    if (!music_pack_loaded || !levinaudio_song(&music_pack, index, &song) || !song.meta_size)
    {
        lua_pushnil(L);
        return 1;
    }
    lua_pushlstring(L, song.meta, song.meta_size);
    return 1;
}

static int musicsong(lua_State *L)
{
    lua_pushinteger(L, music_pack_loaded ? music_song + 1 : 0);
    return 1;
}

static int selectsong(lua_State *L)
{
    const int index = (int)luaL_checkinteger(L, 1) - 1;
    LevinAudioFile song;
    if (!music_pack_loaded || !levinaudio_song(&music_pack, index, &song) || song.module_ext[1] != 'x')
    {
        dmLogWarning("select_song: no song %d in the loaded music.", index + 1);
        lua_pushboolean(L, 0);
        return 1;
    }
    // the song's patterns with the project's instruments (the first song is already whole)
    unsigned char *joined = 0;
    uint32_t size = song.module_size;
    if (index > 0)
    {
        joined = levinaudio_join_xm(song.module, song.module_size, music_pack.module, music_pack.module_size, &size);
        if (!joined)
        {
            dmLogError("select_song: song %d could not be read.", index + 1);
            lua_pushboolean(L, 0);
            return 1;
        }
    }
    if (IsMusicReady(music))
    {
        if (IsMusicStreamPlaying(music)) FadeOutAudioOutput();
        StopMusicStream(music);
        UnloadMusicStream(music);
        RestoreAudioOutput(false);
        levinrecordings_free(&music_recordings);
        music = Music();
    }
    ClearFadeState();
    if (music_song_xm) free(music_song_xm);
    music_song_xm = joined;
    music = LoadMusicStreamFromMemory(".xm", joined ? joined : song.module, (int)size);
    music_meta = song.meta;
    music_meta_size = song.meta_size;
    music_song = index;
    // the recordings' slices fill the project's instruments, whichever song plays them
    if (IsMusicReady(music) && music_pack.slice_count)
    {
        int attached = levinrecordings_attach(&music_recordings, &music_pack, (jar_xm_context_t *)music.ctxData);
        if (attached < music_pack.slice_count)
            dmLogWarning("select_song: %d of %d recording slices could not be loaded.", music_pack.slice_count - attached, music_pack.slice_count);
    }
    MixForSong(&song, music);   // the room stays; the song brings its own slot 3 and sends
    ApplyInterpolation();
    lua_pushboolean(L, IsMusicReady(music));
    return 1;
}

static int unloadmusic(lua_State *L)
{
    if (IsMusicReady(music))
    {
        if (IsMusicStreamPlaying(music)) FadeOutAudioOutput();
        StopMusicStream(music);
        UnloadMusicStream(music);
        RestoreAudioOutput(false);
        levinrecordings_free(&music_recordings);
        music = Music();
    }
    FreeResourceMusicData();
    ClearFadeState();
    return 0;
}

static int playmusic(lua_State *L)
{
    if (!IsMusicReady(music))
    {
        dmLogWarning("play_music: no music loaded.");
        return 0;
    }

    RestoreAudioOutput(false);   // (full level, even if a pause had faded the output away)
    PlayMusicStream(music);    
    return 0;
}

static int stopmusic(lua_State *L)
{
    if (!IsMusicReady(music))
    {
        dmLogWarning("stop_music: no music loaded.");
        return 0;
    }

    if (IsMusicStreamPlaying(music)) FadeOutAudioOutput();
    StopMusicStream(music);
    RestoreAudioOutput(false);
    ClearFadeState();
    return 0;
}

static int pausemusic(lua_State *L)
{
    if (!IsMusicReady(music))
    {
        dmLogWarning("pause_music: no music loaded.");
        return 0;
    }

    if (IsMusicStreamPlaying(music)) FadeOutAudioOutput();
    PauseMusicStream(music);
    return 0;
}

static int resumemusic(lua_State *L)
{
    if (!IsMusicReady(music))
    {
        dmLogWarning("resume_music: no music loaded.");
        return 0;
    }

    RestoreAudioOutput(true);   // (rises from the silence the pause faded to)
    ResumeMusicStream(music);
    return 0;
}

static int musicvolume(lua_State *L)
{
    double volume = luaL_checknumber(L, 1);
    music_fade.active = false;
    ApplyMusicVolume((float)volume);
    return 0;
}

static int musicpitch(lua_State *L)
{
    double pitch = luaL_checknumber(L, 1);
    SetMusicPitch(music, pitch);
    return 0;
}

static int setchannelmuted(lua_State *L)
{
    int channel = luaL_checkinteger(L, 1);
    bool muted = lua_toboolean(L, 2);
    if (!IsMusicReady(music))
    {
        dmLogWarning("set_channel_muted: no music loaded.");
        return 0;
    }

    SetMusicChannelMuted(music, channel, muted);
    return 0;
}

static int ischannelmuted(lua_State *L)
{
    int channel = luaL_checkinteger(L, 1);
    bool muted = IsMusicReady(music) && IsMusicChannelMuted(music, channel);
    lua_pushboolean(L, muted);
    return 1;
}

static int setchannelvolume(lua_State *L)
{
    int channel = luaL_checkinteger(L, 1);
    double volume = luaL_checknumber(L, 2);
    if (!IsMusicReady(music))
    {
        dmLogWarning("set_channel_volume: no music loaded.");
        return 0;
    }

    if (channel >= 1 && channel <= FADE_CHANNEL_CAPACITY)
    {
        channel_fades[channel - 1].active = false;
    }
    SetMusicChannelVolume(music, channel, (float)volume);
    return 0;
}

static int getchannelvolume(lua_State *L)
{
    int channel = luaL_checkinteger(L, 1);
    double volume = IsMusicReady(music) ? GetMusicChannelVolume(music, channel) : 1.0;
    lua_pushnumber(L, volume);
    return 1;
}

static int musiclength(lua_State *L)
{    
    double length = IsMusicReady(music) ? GetMusicTimeLength(music) : 0.0;
    lua_pushnumber(L, length);
    return 1;
}

static int musicposition(lua_State *L)
{
    double position = IsMusicReady(music) ? GetMusicTimePlayed(music) : 0.0;
    lua_pushnumber(L, position);
    return 1;
}

static int seekmusic(lua_State *L)
{
    double position = luaL_checknumber(L, 1);
    if (!IsMusicReady(music))
    {
        dmLogWarning("seek_music: no music loaded.");
        return 0;
    }

    if (position < 0.0) position = 0.0;
    double length = GetMusicTimeLength(music);
    if (length > 0.0 && position > length) position = length;

    SeekMusicStream(music, (float)position);
    return 0;
}

static int fademusicvolume(lua_State *L)
{
    double target = luaL_checknumber(L, 1);
    double duration = luaL_optnumber(L, 2, 0.0);
    bool stop_when_done = lua_toboolean(L, 3);

    if (!IsMusicReady(music))
    {
        dmLogWarning("fade_music_volume: no music loaded.");
        return 0;
    }

    music_fade.active = true;
    music_fade.start = current_music_volume;
    music_fade.target = MaxFloat(0.0f, (float)target);
    music_fade.duration = MaxFloat(0.0f, (float)duration);
    music_fade.elapsed = 0.0f;
    music_fade.stopWhenDone = stop_when_done;
    UpdateFadeState(0.0f);
    return 0;
}

static int stopmusicfade(lua_State *L)
{
    music_fade.active = false;
    return 0;
}

static int ismusicfading(lua_State *L)
{
    lua_pushboolean(L, music_fade.active);
    return 1;
}

static int fadechannelvolume(lua_State *L)
{
    int channel = luaL_checkinteger(L, 1);
    double target = luaL_checknumber(L, 2);
    double duration = luaL_optnumber(L, 3, 0.0);

    if (!IsMusicReady(music))
    {
        dmLogWarning("fade_channel_volume: no music loaded.");
        return 0;
    }

    if (channel < 1 || channel > FADE_CHANNEL_CAPACITY)
    {
        dmLogWarning("fade_channel_volume: channel %d is outside supported range 1-%d.", channel, FADE_CHANNEL_CAPACITY);
        return 0;
    }

    FadeState *fade = &channel_fades[channel - 1];
    fade->active = true;
    fade->start = GetMusicChannelVolume(music, channel);
    fade->target = MaxFloat(0.0f, (float)target);
    fade->duration = MaxFloat(0.0f, (float)duration);
    fade->elapsed = 0.0f;
    fade->stopWhenDone = false;
    UpdateFadeState(0.0f);
    return 0;
}

static int stopchannelfade(lua_State *L)
{
    int channel = luaL_checkinteger(L, 1);
    if (channel >= 1 && channel <= FADE_CHANNEL_CAPACITY)
    {
        channel_fades[channel - 1].active = false;
    }
    return 0;
}

static int ischannelfading(lua_State *L)
{
    int channel = luaL_checkinteger(L, 1);
    bool active = channel >= 1 && channel <= FADE_CHANNEL_CAPACITY && channel_fades[channel - 1].active;
    lua_pushboolean(L, active);
    return 1;
}

static int updatefades(lua_State *L)
{
    double dt = luaL_optnumber(L, 1, 0.0);
    UpdateFadeState((float)dt);
    return 0;
}

static int musicbuffersize(lua_State *L)
{
    int size = luaL_checkinteger(L, 1);
    if (size < 256)
    {
        dmLogWarning("music_buffer_size: clamping %d to 256 frames.", size);
        size = 256;
    }
    SetAudioStreamBufferSizeDefault(size);
    return 0;
}

static const char *XmNoteName(uint8_t note, char *buffer, size_t buffer_size)
{
    if (note == 0) return "...";
    if (note == XM_NOTE_OFF) return "===";
    if (!XM_NOTE_IS_VALID(note)) return "???";

    static const char *names[] = {
        "C-", "C#", "D-", "D#", "E-", "F-", "F#", "G-", "G#", "A-", "A#", "B-"
    };
    uint8_t note_index = note - 1;
    snprintf(buffer, buffer_size, "%s%d", names[note_index % 12], note_index / 12 + 1);
    return buffer;
}

static const char *XmEffectName(uint8_t effect)
{
    switch (effect)
    {
        case 0: return "0";
        case 1: return "1";
        case 2: return "2";
        case 3: return "3";
        case 4: return "4";
        case 5: return "5";
        case 6: return "6";
        case 7: return "7";
        case 8: return "8";
        case 9: return "9";
        case 0xA: return "A";
        case 0xB: return "B";
        case 0xC: return "C";
        case 0xD: return "D";
        case 0xE: return "E";
        case 0xF: return "F";
        case 16: return "G";
        case 17: return "H";
        case 21: return "L";
        case 25: return "P";
        case 27: return "R";
        case 29: return "T";
        case 33: return "X";
        default: return "?";
    }
}

static void PushIntegerField(lua_State *L, const char *key, lua_Integer value)
{
    lua_pushinteger(L, value);
    lua_setfield(L, -2, key);
}

static void PushNumberField(lua_State *L, const char *key, lua_Number value)
{
    lua_pushnumber(L, value);
    lua_setfield(L, -2, key);
}

static void PushStringField(lua_State *L, const char *key, const char *value)
{
    lua_pushstring(L, value);
    lua_setfield(L, -2, key);
}

static int trackerstate(lua_State *L)
{
    MusicTrackerChannel channels[64];
    MusicTrackerState state;
    if (!IsMusicReady(music) || !GetMusicTrackerState(music, &state, channels, 64))
    {
        lua_pushnil(L);
        return 1;
    }

    lua_newtable(L);
    PushIntegerField(L, "order", state.order);
    PushIntegerField(L, "pattern", state.pattern);
    PushIntegerField(L, "row", state.row);
    PushIntegerField(L, "tick", state.tick);
    PushIntegerField(L, "bpm", state.bpm);
    PushIntegerField(L, "tempo", state.tempo);
    PushIntegerField(L, "channels_count", state.channelsCount);
    PushIntegerField(L, "module_length", state.moduleLength);
    PushIntegerField(L, "patterns_count", state.patternsCount);
    PushNumberField(L, "samples", state.samples);
    PushNumberField(L, "time", state.time);

    lua_newtable(L);
    for (int i = 0; i < state.channelsReturned; ++i)
    {
        MusicTrackerChannel *channel = channels + i;

        lua_newtable(L);
        PushIntegerField(L, "index", channel->index);
        PushNumberField(L, "volume", channel->volume);
        PushNumberField(L, "actual_volume", channel->actualVolume);
        PushNumberField(L, "panning", channel->panning);
        PushNumberField(L, "latest_trigger", channel->latestTrigger);
        lua_pushboolean(L, IsMusicChannelMuted(music, channel->index));
        lua_setfield(L, -2, "muted");
        PushNumberField(L, "channel_volume", GetMusicChannelVolume(music, channel->index));

        char note_name[4];
        char text[32];
        const char *name = XmNoteName((uint8_t)channel->note, note_name, sizeof(note_name));
        const char *effect = XmEffectName((uint8_t)channel->effectType);
        snprintf(text, sizeof(text), "%s %02X %02X %s%02X",
            name,
            channel->instrument,
            channel->volumeColumn,
            effect,
            channel->effectParam);

        PushIntegerField(L, "note", channel->note);
        PushStringField(L, "note_name", name);
        PushIntegerField(L, "instrument", channel->instrument);
        PushIntegerField(L, "volume_column", channel->volumeColumn);
        PushIntegerField(L, "effect_type", channel->effectType);
        PushIntegerField(L, "effect_param", channel->effectParam);
        PushIntegerField(L, "row_note", channel->rowNote);
        PushIntegerField(L, "row_instrument", channel->rowInstrument);
        PushIntegerField(L, "row_volume_column", channel->rowVolumeColumn);
        PushIntegerField(L, "row_effect_type", channel->rowEffectType);
        PushIntegerField(L, "row_effect_param", channel->rowEffectParam);
        PushStringField(L, "effect", effect);
        PushStringField(L, "text", text);

        lua_rawseti(L, -2, i + 1);
    }
    lua_setfield(L, -2, "channels");

    return 1;
}

static int audiospectrum(lua_State *L)
{
    MusicAudioSpectrum spectrum;
    if (!GetMusicAudioSpectrum(music, &spectrum))
    {
        lua_pushnil(L);
        return 1;
    }

    lua_newtable(L);
    PushNumberField(L, "rms", spectrum.rms);
    PushNumberField(L, "peak", spectrum.peak);
    PushNumberField(L, "left_rms", spectrum.leftRms);
    PushNumberField(L, "right_rms", spectrum.rightRms);
    PushNumberField(L, "left_peak", spectrum.leftPeak);
    PushNumberField(L, "right_peak", spectrum.rightPeak);

    lua_newtable(L);
    for (int i = 0; i < 16; ++i)
    {
        lua_pushnumber(L, spectrum.bands[i]);
        lua_rawseti(L, -2, i + 1);
    }
    lua_setfield(L, -2, "bands");

    return 1;
}

// Functions exposed to Lua
static const luaL_reg Module_methods[] =
{
    {"is_music_playing", ismusicplaying},
    {"music_length", musiclength},
    {"music_position", musicposition},
    {"music_buffer_size", musicbuffersize},
    {"tracker_state", trackerstate},
    {"set_interpolation", setinterpolation},
    {"get_interpolation", getinterpolation},
    {"audio_spectrum", audiospectrum},
    {"music_pitch", musicpitch},
    {"music_volume", musicvolume},
    {"set_channel_muted", setchannelmuted},
    {"is_channel_muted", ischannelmuted},
    {"set_channel_volume", setchannelvolume},
    {"get_channel_volume", getchannelvolume},
    {"fade_music_volume", fademusicvolume},
    {"stop_music_fade", stopmusicfade},
    {"is_music_fading", ismusicfading},
    {"fade_channel_volume", fadechannelvolume},
    {"stop_channel_fade", stopchannelfade},
    {"is_channel_fading", ischannelfading},
    {"update_fades", updatefades},
    {"play_music", playmusic},
    {"stop_music", stopmusic},
    {"pause_music", pausemusic},
    {"resume_music", resumemusic},
    {"seek_music", seekmusic},
    {"load_music", loadmusic},
    {"load_music_resource", loadmusic_resource},
    {"music_metadata", musicmetadata},
    {"music_song_count", musicsongcount},
    {"music_song_metadata", musicsongmetadata},
    {"music_song", musicsong},
    {"select_song", selectsong},
    {"set_section", setsection},
    {"fx_scene", fxscene},
    {"fx_scenes", fxscenes},
    {"fx_current_scene", fxcurrentscene},
    {"fx_load_env", fxloadenv},
    {"fx_clear_env", fxclearenv},
    {"queue_section", queuesection},
    {"section_from", sectionfrom},
    {"section_to", sectionto},
    {"is_section_waiting", issectionwaiting},
    {"unload_music", unloadmusic},
    {"build_path", buildpath},
    {"sfx_load", sfxload},
    {"sfx_unload", sfxunload},
    {"sfx_play", sfxplay},
    {"sfx_set", sfxset},
    {"sfx_stop", sfxstop},
    {"sfx_stop_all", sfxstopall},
    {"sfx_playing", sfxplaying},
    {"sfx_volume", sfxvolume},
    {"sfx_mix", sfxmix},
    {"master_volume", mastervolume},
    {"music_gain", musicgain},
    {0, 0}
};

static void LuaInit(lua_State* L)
{
    int top = lua_gettop(L);

    // Register lua names
    luaL_register(L, MODULE_NAME, Module_methods);

    lua_pop(L, 1);
    assert(top == lua_gettop(L));
}

static dmExtension::Result AppInitializeRAudio(dmExtension::AppParams* params)
{
    dmLogInfo("AppInitializeLevinPlayer");
    InitAudioDevice();
    SetAudioStreamBufferSizeDefault(8192);
    return dmExtension::RESULT_OK;
}

static dmExtension::Result InitializeRAudio(dmExtension::Params* params)
{
    resource_factory = params->m_ResourceFactory;
    // Init Lua
    LuaInit(params->m_L);
    dmLogInfo("Registered %s Extension", MODULE_NAME);
    path = levinplayer_init();
    patch_path();
    dmLogInfo("Music Base Path: %s", path);
    return dmExtension::RESULT_OK;
}

static dmExtension::Result AppFinalizeRAudio(dmExtension::AppParams* params)
{
    return dmExtension::RESULT_OK;
}

static dmExtension::Result FinalizeRAudio(dmExtension::Params* params)
{
    if (IsMusicReady(music))
    {
        if (IsMusicStreamPlaying(music)) FadeOutAudioOutput();
        StopMusicStream(music);
        UnloadMusicStream(music);
        RestoreAudioOutput(false);
        levinrecordings_free(&music_recordings);
        music = Music();
    }
    FreeResourceMusicData();
    ClearFadeState();
    CloseAudioDevice();
    LevinSfxFree();
    LevinMixFree();
    return dmExtension::RESULT_OK;
}

static dmExtension::Result OnUpdateRAudio(dmExtension::Params* params)
{
    if (IsMusicReady(music) && IsMusicStreamPlaying(music))
    {
        UpdateMusicStream(music);
    }
    return dmExtension::RESULT_OK;
}

// Defold SDK uses a macro for setting up extension entry points:
//
// DM_DECLARE_EXTENSION(symbol, name, app_init, app_final, init, update, on_event, final)

// RAudio is the C++ symbol that holds all relevant extension data.
// It must match the name field in the `ext.manifest`
DM_DECLARE_EXTENSION(LevinPlayer, LIB_NAME, AppInitializeRAudio, AppFinalizeRAudio, InitializeRAudio, OnUpdateRAudio, nullptr, FinalizeRAudio)
