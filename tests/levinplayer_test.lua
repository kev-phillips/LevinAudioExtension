-- Tests for levinplayer/levinplayer.lua using a fake native module.
-- Run from the repo root with any Lua 5.1+ (Defold uses LuaJIT):
--   lua tests/levinplayer_test.lua

package.path = "./?.lua;" .. package.path

local calls = {}
local metadata_text = nil
local muted = {}

local function record(name)
	return function(...)
		calls[#calls + 1] = { name, ... }
	end
end

levinplayer = {
	load_music_resource = record("load_music_resource"),
	load_music = record("load_music"),
	play_music = record("play_music"),
	stop_music_fade = record("stop_music_fade"),
	music_volume = record("music_volume"),
	music_pitch = record("music_pitch"),
	update_fades = function() end,
	set_channel_volume = record("set_channel_volume"),
	stop_channel_fade = function() end,
	fade_channel_volume = record("fade_channel_volume"),
	set_channel_muted = function(ch, m) muted[ch] = m; calls[#calls + 1] = { "set_channel_muted", ch, m } end,
	is_channel_muted = function(ch) return muted[ch] or false end,
	is_music_playing = function() return true end,
	is_music_fading = function() return false end,
	music_length = function() return 100 end,
	music_position = function() return 1 end,
	music_metadata = function() return metadata_text end,
	-- sections, as the engine would report them
	set_section = function(from, to) section = { from, to }; calls[#calls + 1] = { "set_section", from, to } end,
	queue_section = function(from, to, boundary, rows) waiting = { from, to, boundary, rows }; calls[#calls + 1] = { "queue_section", from, to, boundary, rows } end,
	section_from = function() return section[1] end,
	section_to = function() return section[2] end,
	is_section_waiting = function() return waiting ~= nil end,
	-- a project's songs (a game file from Export for games)
	music_song_count = function() return songs and #songs or 1 end,
	music_song_metadata = function(i) return songs and songs[i] or metadata_text end,
	select_song = function(i) calls[#calls + 1] = { "select_song", i }; if not songs or not songs[i] then return false end; metadata_text = songs[i]; return true end,
}
songs = nil
section = { -1, -1 }
waiting = nil
-- the engine reaching a waiting section's moment
local function engine_starts_waiting()
	if waiting then section = { waiting[1], waiting[1] >= 0 and waiting[2] or -1 }; waiting = nil end
end

local player = require("levinplayer.levinplayer")

local fixtures = {
	META = {
		title = "Whispers in the Attic",
		tags = { "level", "spooky" },
		channels = { drama = { 3 }, bass = { 2 }, mystery = { 7 } },
		start_volumes = { drama = 0.0, mystery = 0.25 },
		cues = { { id = "chorus", order = 4, row = 0 } },
	},
	PACK1 = { title = "Voyage", channels = { drums = { 1, 2 } } },
	PACK2 = { title = "Caves", channels = { drums = { 3 }, bass = { 4 } }, start_volumes = { bass = 0.0 } },
	SECTIONS = {
		title = "Caves",
		rows_per_bar = 16,
		sections = {
			{ name = "intro", from = 0, to = 1, next = "calm" },
			{ name = "calm", from = 2, to = 5 },
			{ name = "boss", from = 6, to = 7 },
		},
	},
}
player.set_json_decoder(function(text)
	local value = fixtures[text]
	if not value then error("bad json") end
	return value
end)

local passed, failed = 0, 0
local function test(name, fn)
	calls = {}
	muted = {}
	local ok, err = pcall(fn)
	if ok then passed = passed + 1 else failed = failed + 1; print("FAIL " .. name .. ": " .. tostring(err)) end
end

local function eq(a, b, msg)
	if a ~= b then error((msg or "") .. " expected " .. tostring(b) .. ", got " .. tostring(a), 2) end
end

local function find_calls(name)
	local out = {}
	for _, c in ipairs(calls) do if c[1] == name then out[#out + 1] = c end end
	return out
end

local function state(order, pattern, row) return { order = order, pattern = pattern, row = row } end

test("plain XM: groups come from define_track", function()
	metadata_text = nil
	player.define_track("plain", "/res/a.xm", { channels = { drums = { 1, 2 }, drama = { 5, 6 } } })
	player.play_track("plain")
	eq(player.metadata(), nil, "metadata")
	eq(table.concat(player.group_channels("drama"), ","), "5,6")
	eq(table.concat(player.group_names(), ","), "drama,drums")
end)

test("queued group fade waits for the pattern boundary", function()
	metadata_text = nil
	player.play_track("plain")
	player.update(0, state(0, 0, 0))
	eq(player.queue_group_fade("drama", 1.0, 2.0, "pattern"), 2, "channels touched")
	eq(player.pending_actions(), 2, "pending")
	player.update(0.016, state(0, 0, 1))
	eq(#find_calls("fade_channel_volume"), 0, "no fade on row change")
	player.update(0.016, state(1, 3, 0))
	local fades = find_calls("fade_channel_volume")
	eq(#fades, 2, "fades after pattern change")
	eq(fades[1][2] + fades[2][2], 11, "channels 5 and 6")
	eq(fades[1][3], 1.0) ; eq(fades[1][4], 2.0)
end)

test("unknown group touches nothing", function()
	metadata_text = nil
	player.play_track("plain")
	eq(player.fade_group_to("nope", 1, 1), 0)
	eq(#find_calls("fade_channel_volume"), 0)
end)

test("set_mix without a boundary fades now", function()
	metadata_text = nil
	player.play_track("plain")
	eq(player.set_mix({ drama = 0.5, drums = 0.0 }, { duration = 1.5 }), 4)
	eq(#find_calls("fade_channel_volume"), 4)
end)

test("set_mix with a boundary queues", function()
	metadata_text = nil
	player.play_track("plain")
	player.set_mix({ drama = 1.0 }, { duration = 1.0, boundary = "row" })
	eq(#find_calls("fade_channel_volume"), 0)
	eq(player.pending_actions(), 2)
end)

test("group mute and unmute", function()
	metadata_text = nil
	player.play_track("plain")
	player.set_group_mute("drums", true)
	eq(muted[1], true) ; eq(muted[2], true)
	player.set_group_mute("drums", false)
	eq(muted[1], false)
end)

test(".levinaudio metadata: merge, game overrides, start volumes", function()
	metadata_text = "META"
	player.define_track("attic", "/res/attic.levinaudio", { channels = { drama = { 5, 6 } } })
	local track = player.play_track("attic")
	eq(player.metadata().title, "Whispers in the Attic")
	eq(track.title, "Whispers in the Attic", "title filled from file")
	eq(track.tags[2], "spooky", "tags filled from file")
	eq(table.concat(player.group_channels("drama"), ","), "5,6", "game definition wins")
	eq(table.concat(player.group_channels("bass"), ","), "2", "file group used")
	local vols = {}
	for _, c in ipairs(find_calls("set_channel_volume")) do vols[c[2]] = c[3] end
	eq(vols[5], 0.0) ; eq(vols[6], 0.0) ; eq(vols[7], 0.25) ; eq(vols[3], nil, "overridden group not used")
	-- start volumes are applied before playback starts
	local first_vol, first_play
	for i, c in ipairs(calls) do
		if c[1] == "set_channel_volume" and not first_vol then first_vol = i end
		if c[1] == "play_music" and not first_play then first_play = i end
	end
	assert(first_vol < first_play, "start volumes before play")
end)

test("game-set title and tags are kept", function()
	metadata_text = "META"
	player.define_track("attic2", "/res/attic.levinaudio", { title = "Attic (menu)", tags = { "menu" } })
	local track = player.play_track("attic2")
	eq(track.title, "Attic (menu)") ; eq(track.tags[1], "menu") ; eq(#track.tags, 1)
end)

test("cues fire once on arrival", function()
	metadata_text = "META"
	player.play_track("attic")
	local hits, any = 0, 0
	local fn = player.on_cue("chorus", function(cue) hits = hits + 1; eq(cue.id, "chorus") end)
	local all = player.on_cue("*", function() any = any + 1 end)
	player.update(0, state(3, 2, 63))
	player.update(0, state(4, 1, 0))
	player.update(0, state(4, 1, 0)) -- same row again (several frames per row)
	player.update(0, state(4, 1, 1))
	eq(hits, 1, "chorus hits") ; eq(any, 1, "wildcard hits")
	player.update(0, state(4, 1, 0)) -- comes round again after a loop
	eq(hits, 2)
	player.remove_cue_listener("chorus", fn)
	player.remove_cue_listener("*", all)
	player.update(0, state(5, 0, 0)); player.update(0, state(4, 1, 0))
	eq(hits, 2, "removed listener")
end)

test("cues from define_track", function()
	metadata_text = nil
	player.define_track("cued", "/res/c.xm", { cues = { { id = "boss", order = 2, row = 16 } } })
	player.play_track("cued")
	local hit = false
	local fn = player.on_cue("boss", function() hit = true end)
	player.update(0, state(2, 5, 16))
	eq(hit, true)
	player.remove_cue_listener("boss", fn)
end)

test("bad metadata is ignored, music still plays", function()
	metadata_text = "not json"
	player.define_track("broken", "/res/b.levinaudio")
	local old_print = print
	local warned = false
	print = function() warned = true end
	player.play_track("broken")
	print = old_print
	eq(player.metadata(), nil) ; eq(warned, true) ; eq(#find_calls("play_music"), 1)
end)

test("older native binary without music_metadata", function()
	local saved = levinplayer.music_metadata
	levinplayer.music_metadata = nil
	player.play_track("plain")
	eq(player.metadata(), nil)
	eq(table.concat(player.group_channels("drama"), ","), "5,6")
	levinplayer.music_metadata = saved
end)

test("sections: listed from the file, play_section queues on the next bar", function()
	metadata_text = "SECTIONS"
	section = { -1, -1 }; waiting = nil
	player.define_track("caves", "/res/caves.levinaudio")
	player.play_track("caves")
	eq(table.concat(player.sections(), ","), "intro,calm,boss")
	eq(player.section("boss").from, 6)
	eq(player.play_section("boss"), true)
	local q = find_calls("queue_section")[1]
	eq(q[2], 6) ; eq(q[3], 7) ; eq(q[4], 2, "bar") ; eq(q[5], 16, "rows per bar")
	eq(player.is_section_waiting(), true)
	engine_starts_waiting()
	eq(player.current_section(), "boss")
end)

test("sections: boundaries, the whole song again, unknown names", function()
	player.play_section("calm", { boundary = "pattern" })
	eq(waiting[3], 3)
	player.play_section("calm", { boundary = "now" })
	eq(waiting[3], 1)
	player.play_section("calm", { boundary = "end" })
	eq(waiting[3], 4)
	player.play_section(nil)
	eq(waiting[1], -1)
	engine_starts_waiting()
	eq(player.current_section(), nil)
	local old_print = print
	local warned = false
	print = function() warned = true end
	eq(player.play_section("nope"), false)
	print = old_print
	eq(warned, true)
end)

test("sections: one with next queues it for when it comes round, and on_section hears", function()
	section = { -1, -1 }; waiting = nil
	player.play_track("caves")
	local heard = {}
	local fn = player.on_section(function(name) heard[#heard + 1] = tostring(name) end)
	player.update(0, state(0, 0, 0))
	player.play_section("intro", { boundary = "now" })
	engine_starts_waiting()
	player.update(0, state(0, 0, 1))
	eq(heard[1], "intro")
	eq(waiting and waiting[1], 2, "calm queued")
	eq(waiting[3], 4, "for when intro comes round")
	engine_starts_waiting()
	player.update(0, state(2, 2, 0))
	eq(heard[2], "calm")
	eq(waiting, nil, "calm loops: nothing queued")
	player.remove_section_listener(fn)
end)

test("sections: older native binary without them", function()
	local saved = levinplayer.queue_section
	levinplayer.queue_section = nil
	local old_print = print
	local warned = false
	print = function() warned = true end
	eq(player.play_section("calm"), false)
	print = old_print
	eq(warned, true)
	levinplayer.queue_section = saved
end)

test("songs: a game file's songs by name, each with its own groups and start volumes", function()
	songs = { "PACK1", "PACK2" }
	metadata_text = "PACK1"
	player.define_track("game", "/res/game.levinaudio")
	player.play_track("game")
	eq(table.concat(player.songs(), ","), "Voyage,Caves")
	eq(player.current_song(), "Voyage")
	eq(table.concat(player.group_channels("drums"), ","), "1,2")
	calls = {}
	eq(player.play_song("Caves"), true)
	eq(find_calls("select_song")[1][2], 2)
	eq(#find_calls("play_music"), 1, "plays")
	local name, index = player.current_song()
	eq(name, "Caves") ; eq(index, 2)
	eq(table.concat(player.group_channels("drums"), ","), "3", "its own groups")
	local quiet = false
	for _, c in ipairs(find_calls("set_channel_volume")) do if c[2] == 4 and c[3] == 0.0 then quiet = true end end
	eq(quiet, true, "its start volumes")
	eq(player.play_song(1), true)
	eq(player.current_song(), "Voyage")
end)

test("songs: an unknown song, and loading a track starts at its first song", function()
	local old_print = print
	local warned = false
	print = function() warned = true end
	eq(player.play_song("Nope"), false)
	eq(player.play_song(7), false)
	print = old_print
	eq(warned, true)
	player.play_song("Caves")
	metadata_text = "PACK1"
	player.play_track("game")
	eq(player.current_song(), "Voyage")
	songs = nil
end)

test("songs: an ordinary file is one song; an older native binary has no songs", function()
	metadata_text = "META"
	player.define_track("attic", "/res/attic.levinaudio")
	player.play_track("attic")
	eq(table.concat(player.songs(), ","), "Whispers in the Attic")
	local saved = levinplayer.select_song
	levinplayer.select_song = nil
	local old_print = print
	print = function() end
	eq(player.play_song("Whispers in the Attic"), false)
	print = old_print
	levinplayer.select_song = saved
end)

test("Mix FX: scenes by name, in milliseconds to the engine; another file's room", function()
	local scenes, now, env = { "default", "cave" }, "default", nil
	levinplayer.fx_scenes = function() return scenes end
	levinplayer.fx_current_scene = function() return now end
	levinplayer.fx_scene = function(name, ms) calls[#calls + 1] = { "fx_scene", name, ms }; for _, s in ipairs(scenes) do if s == name then now = name; return true end end; return false end
	levinplayer.fx_load_env = function(path, ms) calls[#calls + 1] = { "fx_load_env", path, ms }; env = path; return true end
	levinplayer.fx_clear_env = function(ms) calls[#calls + 1] = { "fx_clear_env", ms }; env = nil end
	calls = {}
	eq(table.concat(player.scenes(), ","), "default,cave")
	eq(player.set_scene("cave", { duration = 0.8 }), true)
	eq(find_calls("fx_scene")[1][3], 800)
	eq(player.current_scene(), "cave")
	eq(player.set_scene("cave"), true)
	eq(find_calls("fx_scene")[2][3], 0, "a jump by default")
	local old_print, warned = print, false
	print = function() warned = true end
	eq(player.set_scene("moon"), false)
	print = old_print
	eq(warned, true)
	eq(player.load_env("/music/cave.levinaudio"), true)
	eq(find_calls("fx_load_env")[1][3], 250)
	eq(env, "/music/cave.levinaudio")
	player.clear_env({ duration = 1 })
	eq(find_calls("fx_clear_env")[1][2], 1000)
	eq(env, nil)
	-- an older native binary
	local saved = levinplayer.fx_scene
	levinplayer.fx_scene = nil
	print = function() end
	eq(player.set_scene("cave"), false)
	print = old_print
	levinplayer.fx_scene = saved
end)

test("sound effects: the game's own levels over the scene's", function()
	levinplayer.sfx_mix = record("sfx_mix")
	eq(player.set_sfx_mix({ send1 = 0.9, highcut = 0.35 }, { duration = 0.1 }), true)
	eq(find_calls("sfx_mix")[1][2].highcut, 0.35)
	eq(find_calls("sfx_mix")[1][3], 100)
	player.set_sfx_mix(nil)
	eq(find_calls("sfx_mix")[2][2], nil)
	eq(find_calls("sfx_mix")[2][3], 250)
	eq(pcall(player.set_sfx_mix, { reverb = 1 }), false, "a level that doesn't exist")
	levinplayer.sfx_mix = nil
	local old_print = print
	print = function() end
	eq(player.set_sfx_mix({ dry = 1 }), false, "an older native binary")
	print = old_print
end)

print(string.format("%d passed, %d failed", passed, failed))
if failed > 0 then os.exit(1) end
