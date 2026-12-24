# LevinPlayer

Defold native extension for playing XM/MOD tracker music with lightweight tracker-state feedback for music-driven visuals and gameplay.

The reusable extension lives in `levinplayer/`. The rest of this repository is an example Defold project.

## Why Bother?

Defold already plays common audio formats such as WAV and Ogg Vorbis, and those are still the right choice for many sound effects, voice lines, and pre-rendered music tracks. This extension is for cases where tracker music is a better fit.

XM and MOD files can be much smaller than rendered audio because they store patterns, notes, instruments, and sample data rather than a full waveform for the entire song. That makes them useful when you want a lot of music in a small download, when your soundtrack needs to scale across many levels or variations, or when you want music data that can drive gameplay and visuals directly.

The other reason is flexibility. Tracker modules expose structure while they play: current order, pattern, row, channel notes, instruments, effects, volume, panning, triggers, and a lightweight audio spectrum. That gives you hooks for beat-reactive UI, note bursts, music-synced animation, debugging tools, or gameplay systems without baking that information into separate metadata files.

Try the included example project to see this in action. It loads sample XM and MOD files from `res/common/assets/` with `levinplayer.load_music_resource()`, plays them from Defold resources, and uses tracker/audio feedback to update the on-screen state and visuals.

The example also includes simple transport controls for testing playback state. The first line shows keyboard shortcuts: `P` toggles play/pause, `S` stops, `N`/`B` changes track, `R` toggles shuffle, left/right rewinds or fast-forwards by 10 seconds, `F`/`G` fade the whole song, `H`/`J` fade the first visible channel, `K` queues a mute toggle for the first visible channel on the next row, and `L` queues a channel fade on the next pattern. The second line shows transport, current track, bank, shuffle, queue, and time. The third line shows tracker counters. The `<` and `>` keys page the top channel debug rows, number keys `1` through `0` mute/unmute the visible channel slots, and the lower particle visual listens to all reported XM/MOD channels directly, up to 32.

## Installation

For a release dependency, package the `levinplayer/` folder at the root of a zip file and add that zip URL to your Defold project's dependencies.

If your game loads tracker files with `levinplayer.load_music_resource()`, add the folder containing those files to `game.project`:

```ini
[project]
custom_resources = res/common/assets
```

## Lua API

The extension registers a global Lua module named `levinplayer`.

```lua
levinplayer.master_volume(1.0)
levinplayer.music_buffer_size(8192)
levinplayer.load_music_resource("/res/common/assets/song.xm")
levinplayer.play_music()
levinplayer.pause_music()
levinplayer.resume_music()
levinplayer.seek_music(30.0)
levinplayer.set_channel_muted(1, true)
levinplayer.set_channel_volume(2, 0.5)
levinplayer.fade_music_volume(0.0, 3.0, true)
levinplayer.fade_channel_volume(1, 0.25, 1.5)
levinplayer.music_volume(1.0)
levinplayer.music_pitch(1.0)
```

Available functions:

- `levinplayer.master_volume(volume)`
- `levinplayer.music_buffer_size(frames)`
- `levinplayer.load_music(path)`
- `levinplayer.load_music_resource(resource_path)`
- `levinplayer.play_music()`
- `levinplayer.stop_music()`
- `levinplayer.pause_music()`
- `levinplayer.resume_music()`
- `levinplayer.seek_music(seconds)`
- `levinplayer.music_position()`
- `levinplayer.set_channel_muted(channel, muted)`
- `levinplayer.is_channel_muted(channel)`
- `levinplayer.set_channel_volume(channel, volume)`
- `levinplayer.get_channel_volume(channel)`
- `levinplayer.fade_music_volume(target, duration, stop_when_done)`
- `levinplayer.stop_music_fade()`
- `levinplayer.is_music_fading()`
- `levinplayer.fade_channel_volume(channel, target, duration)`
- `levinplayer.stop_channel_fade(channel)`
- `levinplayer.is_channel_fading(channel)`
- `levinplayer.update_fades(dt)`
- `levinplayer.music_volume(volume)`
- `levinplayer.music_pitch(pitch)`
- `levinplayer.music_length()`
- `levinplayer.is_music_playing()`
- `levinplayer.tracker_state()`
- `levinplayer.set_interpolation(mode)` / `levinplayer.get_interpolation()`
- `levinplayer.audio_spectrum()`
- `levinplayer.unload_music()`
- `levinplayer.music_metadata()` — JSON string from a loaded `.levinaudio` file, or `nil` for plain XM/MOD

`tracker_state()` returns `nil` when no supported tracker module is loaded. For XM and MOD playback it returns song position plus a `channels` table containing note, instrument, effect, volume, panning, trigger, mute, and channel gain data for each tracker channel. MOD files report the channel count from the module, so classic ProTracker files usually expose four channels.

Channel `note`, `instrument`, and `volume_column` values are latched playback-state values: they hold the last audible tracker event until the channel receives a new note or note-off. Raw pattern-cell values for the current row are exposed separately as `row_note`, `row_instrument`, `row_volume_column`, `row_effect_type`, and `row_effect_param`.

`set_interpolation(mode)` sets how XM samples are read between their points: `"linear"` (the default, as before), `"cubic"` (4-point, much cleaner on low notes, about twice linear's cost) or `"sinc"` (an 8-tap windowed sinc, as OpenMPT does by default: cleanest, about three times linear's cost), or `"none"`. It is kept across `load_music` calls. The difference is greatest on samples played well below their own pitch, where linear interpolation leaves a gritty haze. The Modern Tracker plays with the sinc unless you choose otherwise in Song › Playback quality. Sample positions are now kept as doubles, so long samples (recordings) play exactly in tune: as floats they drifted about 2 cents flat. MOD files are unaffected.

`audio_spectrum()` returns lightweight mixed-output spectral feedback for visualizers. It currently exposes 16 smoothed frequency bands plus mono `rms`/`peak` and stereo `left_rms`, `right_rms`, `left_peak`, and `right_peak`, derived from the generated PCM stream before it is submitted to Defold audio. This is intended for shader/UI feedback such as logo bars, beat-reactive effects, L/R meters, or future FFT-style visual development.

`seek_music(seconds)` moves the current song cursor to a time position in seconds. For XM and MOD modules this is implemented by resetting the tracker and fast-forwarding to the requested position, so occasional user-driven seeking is fine, but it should not be called every frame.

`set_channel_muted()` and `set_channel_volume()` apply to tracker channels for XM and MOD files. They do not rewrite pattern data; they add runtime mix controls on top of the module playback, which makes them suitable for adaptive arrangement changes.

`fade_music_volume()` and `fade_channel_volume()` ramp the same runtime gain controls over time. The included Lua helper module (`require("levinplayer.levinplayer")`) calls `update_fades(dt)` for you and wraps common transport, seek, mute, and fade operations so game scripts do not need to carry that boilerplate.

The helper module also supports timed musical actions by watching `tracker_state()` boundaries:

```lua
local player = require("levinplayer.levinplayer")

function update(self, dt)
	local state = levinplayer.tracker_state()
	player.update(dt, state)
end

player.queue_channel_mute(4, true, "row")
player.queue_channel_toggle_mute(4, "row")
player.queue_channel_fade(4, 0.0, 1.0, "pattern")
```

Immediate channel helper calls such as `toggle_channel_mute()` and `fade_channel_out()` cancel pending queued actions for that channel first, so manual controls can override scheduled changes cleanly. Immediate mute helpers also restore that channel's gain to `1.0`, which makes them useful as a clear manual reset after an adaptive fade.

The same helper module includes the music manager layer:

```lua
local player = require("levinplayer.levinplayer")

player.define_track("title", "/res/common/assets/title.xm", {
	title = "Title Theme",
	tags = { "menu", "ambient" },
	channels = {
		drums = { 1, 2 },
		bass = { 3 },
	}
})

player.define_playlist("level_1", { "title" }, {
	shuffle = false,
	repeat_policy = "all",
	transition = {
		mode = "fade",
		lead_time = 2.0,
		fade_out = 1.5,
		fade_in = 1.5,
	},
})

player.define_station("radio", {
	playlists = { "level_1" },
	shuffle = true,
})

player.play_playlist("level_1")
player.next_track()
player.toggle_shuffle()
player.set_auto_advance(true)
player.set_transition({ mode = "fade", fade_out = 1.0, fade_in = 1.0, lead_time = 1.0 })
```

## Channel Groups

Give channels musical names and control them together, so game code can say "bring in the drama" instead of tracking channel numbers:

```lua
player.define_track("attic", "/res/common/assets/attic.xm", {
	channels = { drums = { 1, 2 }, bass = { 3 }, drama = { 5, 6 }, mystery = { 7 } },
})

player.fade_group_in("drama", 2.0)                    -- now
player.queue_group_fade("drama", 1.0, 2.0, "pattern") -- on the next pattern
player.queue_group_mute("mystery", true, "row")
player.set_mix({ drama = 1.0, mystery = 0.0 }, { duration = 2.0, boundary = "pattern" })
```

Group functions: `group_channels(name)`, `group_names()`, `set_group_mute`, `set_group_volume`, `fade_group_to`, `fade_group_in`, `fade_group_out`, `queue_group_mute`, `queue_group_volume`, `queue_group_fade` and `set_mix(levels, options)`. Each acts on every channel in the group and returns how many channels it touched (0, with a warning, for an unknown name). A channel in two groups follows whichever group changed last.

## .levinaudio Files

A `.levinaudio` file is a normal XM or MOD module wrapped with metadata: channel groups, a starting mix, cues and tags. Load it exactly like an XM — `load_music_resource`, `load_music`, `define_track` and playlists all accept it — and the helper module applies the metadata automatically. Plain `.xm` and `.mod` files work as before.

The metadata adds about 200 bytes. Make one from an existing module with the included tool:

```sh
python3 tools/levinaudio.py pack attic.xm attic.json -o attic.levinaudio
python3 tools/levinaudio.py info attic.levinaudio
python3 tools/levinaudio.py unpack attic.levinaudio -o out/
```

`attic.json` (every key optional; channels count from 1):

```json
{
  "title": "Whispers in the Attic",
  "tags": ["level", "spooky"],
  "channels": { "drums": [1, 2], "bass": [3], "drama": [5, 6], "mystery": [7] },
  "start_volumes": { "drama": 0.0, "mystery": 0.0 },
  "cues": [ { "id": "chorus", "order": 4, "row": 0 } ]
}
```

On load the helper module:

- uses the file's `channels` as named groups (a group with the same name in `define_track` takes priority),
- sets each group in `start_volumes`, so a layer can start silent until the game brings it in,
- fills in `title` and `tags` if the game didn't set them,
- fires cues as playback reaches them:

```lua
player.on_cue("chorus", function(cue, state) flash_lights() end)
player.on_cue("*", function(cue) print("cue", cue.id) end)
```

Cues need `player.update(dt, levinplayer.tracker_state())` each frame, like queued actions. `player.metadata()` returns the decoded table (or `nil`); call `player.refresh_metadata()` if you load with the native functions directly. Station and tag filtering only sees file tags after a track has been loaded once, so give `define_track` tags you filter on.

### Sections

A section is a named part of a song's order list that loops on its own until the game moves on. STÖRM saves them in the metadata:

```json
"rows_per_bar": 16,
"sections": [
  { "name": "intro", "from": 0, "to": 1, "next": "calm" },
  { "name": "calm",  "from": 2, "to": 5 },
  { "name": "boss",  "from": 6, "to": 7 }
]
```

```lua
player.play_section("calm")                             -- on the next bar
player.play_section("boss", { boundary = "pattern" })   -- "now", "bar", "pattern" or "end"
player.play_section(nil)                                -- the whole song again, carrying on in place
player.on_section(function(name) print("now in", name) end)
```

### Songs

A STÖRM project holds several songs that share one set of instruments and recordings. **Export for games** writes it as one `.levinaudio` file: every song, the shared sounds stored once.

```lua
player.define_track("music", "/music/game.levinaudio")
player.play_track("music")      -- the first song
player.play_song("Caves")       -- another song in the file, by name (or number, from 1)
print(table.concat(player.songs(), ", "), player.current_song())
```

Each song brings its own groups, start volumes, cues, moods and sections. Switching builds the song from the file already loaded (its patterns with the shared instruments), so no file is read again; the recordings' slices fill the same instruments whichever song plays. The natives are `levinplayer.music_song_count()`, `music_song_metadata(i)`, `music_song()` and `select_song(i)` (songs from 1). An ordinary `.levinaudio` is one song; older players open a project file and play its first song.

### Mix FX

A STÖRM song can carry Mix FX: three effect slots (reverb, delay, chorus, amp…), a master EQ, how much of each channel goes to each slot, and named scenes ("cave", "underwater") holding different settings. LevinPlayer plays them as the editor does (`levinplayer/include/levinmix.h`, with the effects in `levin_mixfx.h`).

Slots 1 and 2 and the EQ are the **room**; slot 3 is the **song's own** effect. The room isn't reset when the music changes: a new song (`play_song`, or another track) keeps the room ringing and in the same scene, brings its own slot 3 and sends, and the old song's slot 3 tail (reverb or echo) rings out under it.

```lua
player.set_scene("cave", { duration = 0.8 })     -- glide the room there (seconds; default: at once)
print(table.concat(player.scenes(), ", "), player.current_scene())
player.load_env("/music/cave.levinaudio")        -- another file's room, for whatever song plays
player.clear_env()                               -- back to the room the song came with
```

#### Sound effects in the room (1.6)

The game's sounds can play through the same rack, so a footstep in the cave gets the cave. Each scene has an **FX Bank** row on STÖRM's Mix FX page: how much of every sound goes to each slot, and how much is heard dry. LevinPlayer follows it, and the scene's EQ, with or without music playing.

```lua
local id = levinplayer.sfx_load(pcm, 32000, false)       -- 16-bit mono PCM in a string; true: a loop
local h = levinplayer.sfx_play(id, 0.5, 1, 0)            -- gain, speed, pan
levinplayer.sfx_play(button, 0.5, 1, 0, true)            -- true: round the room, for buttons and menus
levinplayer.sfx_set(h, 0.8, 1.2, nil, 100)               -- gain, speed, pan, over ms (nil: leave it)
levinplayer.sfx_stop(h, 200)                             -- fades over ms

player.set_sfx_mix({ send1 = 0.9, highcut = 0.35 }, { duration = 0.1 })   -- a bang went off
player.set_sfx_mix(nil, { duration = 2 })                                 -- ears recover: the scene's levels again
```

`sfx_play` can take three sends of the sound's own after `direct`. There are 32 voices; when they are all busy the quietest one-shot gives way. Also `sfx_unload(id)`, `sfx_stop_all(ms)`, `sfx_playing(h)` and `sfx_volume(gain, ms)`. `master_volume` turns everything; `music_gain(gain)` turns only the music.

Sounds are mixed in the audio callback, so they start at once (the music is mixed well ahead). They have a copy of the rack to themselves, which takes about 2.5 MB of memory once a sound and a room are both loaded, and no time when nothing is playing.

PCM can come from anywhere. STÖRM's `levinfx.lua` makes it at run time from the FX Bank in a `.levinaudio` file, so no recordings ship with the game.

The natives are `levinplayer.fx_scene(name, ms)`, `fx_scenes()`, `fx_current_scene()`, `fx_load_env(resource, ms)` and `fx_clear_env(ms)`. Songs without Mix FX play exactly as before (the effects aren't even set up until a song has them). XM only.

The byte layout is documented in `levinplayer/include/levinaudio.h`. Unknown chunks are skipped, so files with extra data (such as editor project data) still play in this player.

## Tests

```sh
g++ -std=c++11 -I levinplayer/include tests/levinaudio_test.cpp -o /tmp/levinaudio_test && /tmp/levinaudio_test
g++ -std=c++11 -O2 -w -I levinplayer/include -I levinplayer/include/external tests/levinmix_test.cpp -o /tmp/levinmix_test && /tmp/levinmix_test tests/fixtures/mixfx-project.levinaudio
lua tests/levinplayer_test.lua
```

## Notes

Known tested platforms: Windows, macOS, and Android.

The default music stream buffer is set to 8192 frames to reduce underruns when Defold's main update loop has short hitches. You can tune this per project with `levinplayer.music_buffer_size(frames)` before loading music.

## Credits

This extension builds on the work of two excellent open-source projects:

- **[defold-modplayer](https://github.com/selimanac/defold-modplayer)** by selimanac — the Defold native extension this project originated from.
- **[raudio](https://github.com/raysan5/raudio)** / **[raylib](https://github.com/raysan5/raylib)** by Ramon Santamaria (raysan5) — the underlying audio engine powering playback.

We updated and upgraded several internals and exposed additional functionality to Lua, but none of this would exist without their foundational work.
