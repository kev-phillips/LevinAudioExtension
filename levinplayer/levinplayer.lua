local M = {}

---@diagnostic disable-next-line: undefined-global
local native = levinplayer
local queued_actions = {}
local last_position = nil
local current_metadata = nil
local cue_listeners = {}
local last_cue_position = nil
local section_listeners = {}
local current_song = 1
local section_seen = { from = nil, to = nil }
local run_sections
local json_decoder = nil
local tracks = {}
local playlists = {}
local playgroups = {}
local stations = {}
local manager = {
	current_track = nil,
	current_playlist = nil,
	current_index = 0,
	shuffle = false,
	repeat_policy = "all",
	auto_advance = true,
	last_music_position = nil,
	transition = nil,
	transition_settings = {
		mode = "fade",
		lead_time = 2.0,
		fade_out = 1.5,
		fade_in = 1.5,
	},
}

local function clamp(value, min_value, max_value)
	return math.max(min_value, math.min(max_value, value))
end

local function same_position(a, b, key)
	return a and b and a[key] == b[key]
end

-- The editor supplies live values on the track. Games use the song's META.
local function state_config()
	return (manager.current_track and manager.current_track.state_config) or current_metadata
end

local function boundary_changed(boundary, previous, current)
	if not previous or not current then
		return false
	end

	if boundary == "order" then
		return not same_position(previous, current, "order")
	elseif boundary == "pattern" or boundary == "beat" or boundary == "bar" then
		if previous.order ~= current.order or previous.pattern ~= current.pattern then return true end
		if not previous.row or not current.row then return false end
		if current.row < previous.row then return true end
		if boundary == "pattern" then return false end
		local config = state_config()
		local meter = config and config.pattern_meters and config.pattern_meters[tostring(current.pattern)] or config
		local key = boundary == "beat" and "rows_per_beat" or "rows_per_bar"
		local rows = math.max(1, tonumber(meter and meter[key]) or (boundary == "beat" and 4 or 16))
		-- A game update can skip over the exact boundary row.
		return math.floor(current.row / rows) ~= math.floor(previous.row / rows)
	end

	return not same_position(previous, current, "order")
		or not same_position(previous, current, "pattern")
		or not same_position(previous, current, "row")
end

local function run_queued_actions(state)
	if not state then
		return 0
	end

	if not last_position then
		last_position = {
			order = state.order,
			pattern = state.pattern,
			row = state.row,
		}
		return 0
	end

	local executed = 0
	for i = #queued_actions, 1, -1 do
		local action = queued_actions[i]
		if boundary_changed(action.boundary, last_position, state) then
			table.remove(queued_actions, i)
			action.fn(state)
			executed = executed + 1
		end
	end

	last_position.order = state.order
	last_position.pattern = state.pattern
	last_position.row = state.row
	return executed
end

local function remove_channel_actions(channel)
	for i = #queued_actions, 1, -1 do
		if queued_actions[i].channel == channel then
			table.remove(queued_actions, i)
		end
	end
end

local function reset_channel_control(channel, reset_volume)
	remove_channel_actions(channel)
	native.stop_channel_fade(channel)
	if reset_volume then
		native.set_channel_volume(channel, 1.0)
	end
end

local function copy_array(values)
	local result = {}
	for i = 1, #(values or {}) do
		result[i] = values[i]
	end
	return result
end

local function option_or(options, key, fallback)
	if options and options[key] ~= nil then
		return options[key]
	end
	return fallback
end

local function copy_table(values)
	local result = {}
	for key, value in pairs(values or {}) do
		result[key] = value
	end
	return result
end

local function as_set(values)
	local result = {}
	for i = 1, #(values or {}) do
		result[values[i]] = true
	end
	return result
end

local function track_matches_tags(track, required_tags)
	if not required_tags or #required_tags == 0 then
		return true
	end

	local tags = track.tags
	if not tags then
		return false
	end

	local tag_set = tags[1] and as_set(tags) or tags
	for i = 1, #required_tags do
		if not tag_set[required_tags[i]] then
			return false
		end
	end
	return true
end

local function resolve_track(track)
	if type(track) == "string" then
		return tracks[track]
	end
	return track
end

local function resolve_playlist(playlist)
	if type(playlist) == "string" then
		return playlists[playlist]
	end
	return playlist
end

local function playlist_track_ids(playlist)
	return playlist and (playlist.tracks or playlist) or {}
end

local function find_track_index(playlist, track_id)
	local ids = playlist_track_ids(playlist)
	for i = 1, #ids do
		if ids[i] == track_id then
			return i
		end
	end
	return 0
end

local function choose_next_index(playlist, direction)
	local ids = playlist_track_ids(playlist)
	local count = #ids
	if count == 0 then
		return 0
	end

	if manager.shuffle and count > 1 and direction >= 0 then
		local next_index = math.random(count)
		if next_index == manager.current_index then
			next_index = next_index % count + 1
		end
		return next_index
	end

	local next_index = manager.current_index + direction
	if next_index > count then
		return manager.repeat_policy == "all" and 1 or 0
	elseif next_index < 1 then
		return manager.repeat_policy == "all" and count or 0
	end
	return next_index
end

local function merged_transition_settings(track, playlist)
	local settings = copy_table(manager.transition_settings)
	for key, value in pairs(playlist and playlist.transition or {}) do
		settings[key] = value
	end
	for key, value in pairs(track and track.transition or {}) do
		settings[key] = value
	end
	return settings
end

-- .levinaudio metadata -------------------------------------------------------

local function decode_json(text)
	if json_decoder then
		return json_decoder(text)
	end
	---@diagnostic disable-next-line: undefined-global
	if json and json.decode then
		---@diagnostic disable-next-line: undefined-global
		return json.decode(text)
	end
	error("no JSON decoder available")
end

-- Reads metadata from the loaded file. Plain XM/MOD files have none.
local function read_native_metadata()
	if not native.music_metadata then
		return nil
	end
	local text = native.music_metadata()
	if not text or text == "" then
		return nil
	end
	local ok, meta = pcall(decode_json, text)
	if not ok or type(meta) ~= "table" then
		print("levinplayer: could not read .levinaudio metadata: " .. tostring(meta))
		return nil
	end
	return meta
end

-- Channel groups for the current track: the file's groups, overridden by any
-- group of the same name passed to define_track (so game code always wins).
local function current_groups()
	local groups = {}
	for name, channels in pairs(current_metadata and current_metadata.channels or {}) do
		groups[name] = channels
	end
	local track = manager.current_track
	for name, channels in pairs(track and track.channels or {}) do
		groups[name] = channels
	end
	return groups
end

local function current_cues()
	local cues = {}
	for _, cue in ipairs(current_metadata and current_metadata.cues or {}) do
		cues[#cues + 1] = cue
	end
	local track = manager.current_track
	for _, cue in ipairs(track and track.cues or {}) do
		cues[#cues + 1] = cue
	end
	return cues
end

-- Sections for the current track: the file's, overridden by any of the same name passed
-- to define_track (game code wins), as with groups.
local function current_sections()
	local list, at = {}, {}
	for _, section in ipairs(current_metadata and current_metadata.sections or {}) do
		list[#list + 1] = section
		at[section.name] = #list
	end
	local track = manager.current_track
	for _, section in ipairs(track and track.sections or {}) do
		if at[section.name] then
			list[at[section.name]] = section
		else
			list[#list + 1] = section
			at[section.name] = #list
		end
	end
	return list
end

local function find_section(name)
	for _, section in ipairs(current_sections()) do
		if section.name == name then
			return section
		end
	end
	return nil
end

local function emit_cue(cue, state)
	for _, key in ipairs({ cue.id or "", "*" }) do
		local listeners = cue_listeners[key]
		if listeners then
			for i = 1, #listeners do
				listeners[i](cue, state)
			end
		end
	end
end

local function run_cues(state)
	if not state then
		return
	end
	local previous = last_cue_position
	if previous and previous.order == state.order and previous.row == state.row then
		return
	end
	last_cue_position = { order = state.order, row = state.row }
	local config = state_config()
	local actions = config and config.cue_actions
	if next(cue_listeners) == nil and not actions then
		return
	end
	for _, cue in ipairs(current_cues()) do
		if cue.order == state.order and (cue.row or 0) == state.row then
			-- Optional score automation. The cue itself supplies the musical boundary.
			local action = type(actions) == "table" and actions[cue.id]
			if type(action) == "table" then
				if type(action.state) == "string" then M.set_state(action.state, { boundary = "now" }) end
				if type(action.scene) == "string" and native.fx_scene then
					M.set_scene(action.scene, { duration = clamp(tonumber(action.glide) or 0, 0, 30) })
				end
			end
			emit_cue(cue, state)
		end
	end
end

local function apply_metadata(track)
	current_metadata = read_native_metadata()
	last_cue_position = nil
	if not current_metadata then
		return
	end
	-- Fill in anything the game didn't define itself.
	if current_metadata.title and (track.title == nil or track.title == track.id) then
		track.title = current_metadata.title
	end
	if track.tags == nil and current_metadata.tags then
		track.tags = copy_array(current_metadata.tags)
	end
	-- Starting mix, e.g. { drama = 0.0 } keeps the drama layer silent until the game brings it in.
	local groups = current_groups()
	for name, volume in pairs(current_metadata.start_volumes or {}) do
		for _, channel in ipairs(groups[name] or {}) do
			native.set_channel_volume(channel, volume)
		end
	end
end

local function load_track(track, options)
	options = options or {}
	M.clear_queue()
	last_position = nil
	manager.last_music_position = nil
	if not options.keep_transition then
		manager.transition = nil
	end
	native.stop_music_fade()
	if track.resource_path or track.resource ~= false then
		native.load_music_resource(track.resource_path or track.path)
	else
		native.load_music(track.path)
	end
	manager.current_track = track
	apply_metadata(track)
	section_seen = { from = nil, to = nil }
	current_song = 1
	native.play_music()
	native.music_volume(options.volume ~= nil and options.volume or track.volume or 1.0)
	native.music_pitch(track.pitch or 1.0)
	return track
end

local function play_track_at_index(index, options)
	local playlist = resolve_playlist(manager.current_playlist)
	local track_id = playlist_track_ids(playlist)[index]
	local track = resolve_track(track_id)
	if not track then
		return nil
	end

	manager.current_index = index
	return load_track(track, options)
end

local function finish_playlist_transition()
	local transition = manager.transition
	if not transition then
		return false
	end

	local next_track = play_track_at_index(transition.next_index, {
		volume = 0.0,
		keep_transition = true,
	})
	if not next_track then
		manager.transition = nil
		return false
	end
	native.fade_music_volume(next_track.volume or 1.0, transition.fade_in or 0.0, false)
	manager.transition = nil
	return true
end

local function start_playlist_transition(next_index, settings)
	if manager.transition then
		return false
	end

	if settings.mode == "none" or (settings.fade_out or 0) <= 0 and (settings.fade_in or 0) <= 0 then
		return play_track_at_index(next_index) ~= nil
	end

	manager.transition = {
		next_index = next_index,
		timer = 0.0,
		fade_out = settings.fade_out or 0.0,
		fade_in = settings.fade_in or 0.0,
	}
	native.fade_music_volume(0.0, manager.transition.fade_out, false)
	return true
end

local function update_auto_advance(dt)
	if not manager.auto_advance or not manager.current_track or not manager.current_playlist then
		manager.last_music_position = nil
		return false
	end

	if manager.transition then
		manager.transition.timer = manager.transition.timer + (dt or 0)
		if manager.transition.timer >= manager.transition.fade_out or not native.is_music_fading() then
			return finish_playlist_transition()
		end
		return false
	end

	if not native.is_music_playing() then
		manager.last_music_position = native.music_position()
		return false
	end

	local length = native.music_length()
	local position = native.music_position()
	local previous = manager.last_music_position
	manager.last_music_position = position

	if not previous or length <= 0 then
		return false
	end

	local playlist = resolve_playlist(manager.current_playlist)
	local settings = merged_transition_settings(manager.current_track, playlist)
	local next_index = choose_next_index(playlist, 1)
	if next_index == 0 then
		return false
	end

	local lead_time = settings.mode == "none" and 0.0 or (settings.lead_time or settings.fade_out or 0.0)
	if position >= length - lead_time then
		return start_playlist_transition(next_index, settings)
	end

	if previous > 1.0 and position < 0.5 and previous > length - 2.0 then
		return start_playlist_transition(next_index, settings)
	end

	return false
end

function M.update(dt, state)
	native.update_fades(dt or 0)
	local executed = run_queued_actions(state)
	run_cues(state)
	run_sections()
	if update_auto_advance(dt or 0) then
		executed = executed + 1
	end
	return executed
end

function M.play()
	native.stop_music_fade()
	native.play_music()
	return "PLAYING"
end

function M.pause()
	native.stop_music_fade()
	native.pause_music()
	return "PAUSED"
end

function M.resume()
	native.stop_music_fade()
	native.resume_music()
	return "PLAYING"
end

function M.stop()
	M.clear_queue()
	manager.transition = nil
	native.stop_music()
	return "STOPPED"
end

function M.toggle_play_pause(current_state)
	if native.is_music_playing() then
		return M.pause()
	elseif current_state == "STOPPED" then
		return M.play()
	end

	return M.resume()
end

function M.seek_relative(delta)
	local length = native.music_length()
	local position = native.music_position()
	local target = position + delta
	if length > 0 then
		target = clamp(target, 0, length)
	else
		target = math.max(0, target)
	end
	native.seek_music(target)
	last_position = nil
	manager.last_music_position = nil
	manager.transition = nil
	M.clear_queue()
	return target
end

function M.toggle_channel_mute(channel)
	reset_channel_control(channel, true)
	local muted = not native.is_channel_muted(channel)
	native.set_channel_muted(channel, muted)
	return muted
end

function M.set_channel_mute(channel, muted)
	reset_channel_control(channel, true)
	native.set_channel_muted(channel, muted)
	return muted
end

function M.set_channel_volume(channel, volume)
	reset_channel_control(channel, false)
	native.set_channel_volume(channel, volume)
	return volume
end

function M.fade_music_to(volume, duration, stop_when_done)
	native.stop_music_fade()
	native.fade_music_volume(volume, duration or 0, stop_when_done or false)
end

function M.fade_music_in(duration, target_volume)
	native.stop_music_fade()
	native.play_music()
	native.fade_music_volume(target_volume or 1.0, duration or 0, false)
	return "PLAYING"
end

function M.fade_music_out(duration, stop_when_done)
	native.stop_music_fade()
	native.fade_music_volume(0.0, duration or 0, stop_when_done ~= false)
end

function M.fade_channel_to(channel, volume, duration)
	remove_channel_actions(channel)
	native.stop_channel_fade(channel)
	native.fade_channel_volume(channel, volume, duration or 0)
end

function M.fade_channel_in(channel, duration, target_volume)
	remove_channel_actions(channel)
	native.stop_channel_fade(channel)
	native.fade_channel_volume(channel, target_volume or 1.0, duration or 0)
end

function M.fade_channel_out(channel, duration)
	remove_channel_actions(channel)
	native.stop_channel_fade(channel)
	native.fade_channel_volume(channel, 0.0, duration or 0)
end

function M.queue(boundary, fn, metadata)
	assert(type(fn) == "function", "queued musical action requires a function")
	local action = metadata or {}
	action.boundary = boundary or action.boundary or "row"
	action.fn = fn
	queued_actions[#queued_actions + 1] = action
	return #queued_actions
end

function M.queue_channel_toggle_mute(channel, boundary)
	remove_channel_actions(channel)
	return M.queue(boundary or "row", function()
		native.stop_channel_fade(channel)
		native.set_channel_muted(channel, not native.is_channel_muted(channel))
	end, {
		channel = channel,
		kind = "mute",
	})
end

function M.queue_channel_mute(channel, muted, boundary)
	remove_channel_actions(channel)
	return M.queue(boundary or "row", function()
		native.stop_channel_fade(channel)
		native.set_channel_muted(channel, muted)
	end, {
		channel = channel,
		kind = "mute",
	})
end

function M.queue_channel_volume(channel, volume, boundary)
	remove_channel_actions(channel)
	return M.queue(boundary or "row", function()
		native.stop_channel_fade(channel)
		native.set_channel_volume(channel, volume)
	end, {
		channel = channel,
		kind = "volume",
	})
end

function M.queue_channel_fade(channel, volume, duration, boundary)
	remove_channel_actions(channel)
	return M.queue(boundary or "row", function()
		native.stop_channel_fade(channel)
		native.fade_channel_volume(channel, volume, duration or 0)
	end, {
		channel = channel,
		kind = "fade",
	})
end

function M.clear_channel_actions(channel)
	reset_channel_control(channel, false)
end

function M.queue_next_row(fn)
	return M.queue("row", fn)
end

function M.queue_next_pattern(fn)
	return M.queue("pattern", fn)
end

function M.queue_next_order(fn)
	return M.queue("order", fn)
end

function M.clear_queue()
	queued_actions = {}
end

function M.pending_actions()
	return #queued_actions
end

-- Named channel groups ---------------------------------------------------------
--
-- Groups come from the loaded .levinaudio file's "channels" metadata and/or the
-- `channels` option passed to define_track (define_track wins on a clash):
--
--   player.define_track("attic", "/res/common/assets/attic.xm", {
--       channels = { drums = { 1, 2 }, drama = { 5, 6 } },
--   })
--   player.queue_group_fade("drama", 1.0, 2.0, "pattern")
--
-- Each group function acts on every channel in the group and returns how many
-- channels it touched (0, with a warning, for an unknown group). A channel in
-- several groups takes whichever group was changed last.

local function group_channels_or_warn(name)
	local channels = current_groups()[name]
	if not channels or #channels == 0 then
		print("levinplayer: no channel group named '" .. tostring(name) .. "' in the current track")
		return {}
	end
	return channels
end

local function for_group(name, fn)
	local channels = group_channels_or_warn(name)
	for i = 1, #channels do
		fn(channels[i])
	end
	return #channels
end

function M.group_channels(name)
	return copy_array(current_groups()[name])
end

function M.group_names()
	local names = {}
	for name in pairs(current_groups()) do
		names[#names + 1] = name
	end
	table.sort(names)
	return names
end

function M.set_group_mute(name, muted)
	return for_group(name, function(channel) M.set_channel_mute(channel, muted) end)
end

function M.set_group_volume(name, volume)
	return for_group(name, function(channel) M.set_channel_volume(channel, volume) end)
end

function M.fade_group_to(name, volume, duration)
	return for_group(name, function(channel) M.fade_channel_to(channel, volume, duration) end)
end

function M.fade_group_in(name, duration, target_volume)
	return for_group(name, function(channel) M.fade_channel_in(channel, duration, target_volume) end)
end

function M.fade_group_out(name, duration)
	return for_group(name, function(channel) M.fade_channel_out(channel, duration) end)
end

function M.queue_group_mute(name, muted, boundary)
	return for_group(name, function(channel) M.queue_channel_mute(channel, muted, boundary) end)
end

function M.queue_group_volume(name, volume, boundary)
	return for_group(name, function(channel) M.queue_channel_volume(channel, volume, boundary) end)
end

function M.queue_group_fade(name, volume, duration, boundary)
	return for_group(name, function(channel) M.queue_channel_fade(channel, volume, duration, boundary) end)
end

-- Sets several groups at once from a game state, e.g.
--   player.set_mix({ drama = 1.0, mystery = 0.0 }, { duration = 2.0, boundary = "pattern" })
-- With a boundary the change waits for the next row/pattern/order; without one
-- it starts now. duration 0 (the default) jumps straight to the level.
function M.set_mix(levels, options)
	local duration = option_or(options, "duration", 0)
	local boundary = option_or(options, "boundary", nil)
	local touched = 0
	for name, volume in pairs(levels or {}) do
		if boundary then
			touched = touched + M.queue_group_fade(name, volume, duration, boundary)
		else
			touched = touched + M.fade_group_to(name, volume, duration)
		end
	end
	return touched
end

-- Recall a named music state. Explicit options override its saved transition.
function M.set_state(name, options)
	local config = state_config()
	local levels = config and config.mixes and config.mixes[name]
	if type(levels) ~= "table" then return 0 end
	local saved = config.state_transitions and config.state_transitions[name]
	local boundary = option_or(options, "boundary", option_or(saved, "boundary", "now"))
	local duration = option_or(options, "duration", option_or(saved, "duration", 0))
	if boundary == "now" then boundary = nil end
	return M.set_mix(levels, { boundary = boundary, duration = duration })
end

-- .levinaudio metadata and cues ------------------------------------------------

-- The decoded metadata table of the current .levinaudio file, or nil for a
-- plain XM/MOD file.
function M.metadata()
	return current_metadata
end

-- Re-reads metadata after loading with the native functions directly
-- (play_track and playlists do this for you).
function M.refresh_metadata()
	local track = manager.current_track or {}
	apply_metadata(track)
	return current_metadata
end

-- ---- songs ------------------------------------------------------------------------
-- A game file from STÖRM's Export for games holds a project's songs, their sounds stored once:
--   player.define_track("music", "/music/game.levinaudio")
--   player.play_track("music")             -- the first song
--   player.play_song("Caves")              -- another song in it, by name (or number, from 1)
-- Each song brings its own groups, start volumes, cues, moods and sections. Switching songs
-- builds the new one from the file already loaded (no file is read again).
local function song_names()
	local names = {}
	if not native.music_song_count then
		return names
	end
	for i = 1, native.music_song_count() do
		local text = native.music_song_metadata and native.music_song_metadata(i)
		local ok, meta = false, nil
		if text then
			ok, meta = pcall(decode_json, text)
		end
		names[i] = ok and type(meta) == "table" and meta.title or ("Song " .. i)
	end
	return names
end

function M.songs()
	return song_names()
end

function M.current_song()
	if not manager.current_track then
		return nil
	end
	return song_names()[current_song], current_song
end

function M.play_song(song, options)
	options = options or {}
	if not native.select_song then
		print("levinplayer: songs need a LevinPlayer with select_song (update the extension).")
		return false
	end
	local names, index = song_names(), nil
	if type(song) == "number" then
		index = names[song] and song or nil
	else
		for i, name in ipairs(names) do
			if name == song then
				index = i
				break
			end
		end
	end
	if not index then
		print("levinplayer: no song called " .. tostring(song) .. " in the music loaded" .. (#names > 0 and (" (it has: " .. table.concat(names, ", ") .. ")") or "") .. ".")
		return false
	end
	M.clear_queue()
	last_position = nil
	manager.last_music_position = nil
	native.stop_music_fade()
	if not native.select_song(index) then
		return false
	end
	current_song = index
	apply_metadata(manager.current_track or {})
	section_seen = { from = nil, to = nil }
	local track = manager.current_track or {}
	native.play_music()
	native.music_volume(options.volume ~= nil and options.volume or track.volume or 1.0)
	native.music_pitch(track.pitch or 1.0)
	return true
end

-- ---- Mix FX: the room (scenes and environments) ----------------------------------------
-- A song with Mix FX (STÖRM's effect slots) plays through them. Slots 1 and 2 and the EQ are
-- the room; slot 3 is the song's own effect. The room isn't reset when the music changes: a
-- new song (play_song, or another track) brings its own slot 3 and sends, and the old song's
-- slot 3 rings out under it.
--   player.set_scene("cave", { duration = 0.8 })   -- glide the room to the song's "cave"
--   player.scenes()                                -- { "default", "cave", ... }
--   player.current_scene()                         -- "cave"
--   player.load_env("/music/cave.levinaudio")      -- another file's room, whatever song plays
--   player.clear_env()                             -- back to the room the song came with
--   player.set_sfx_mix({ highcut = 0.4 }, { duration = 0.3 })  -- the game's own levels for its
--                                                   sound effects, over the scene's (1.6)
--   player.set_sfx_mix(nil, { duration = 2 })      -- back to the scene's
-- duration in seconds (default: a jump for scenes, a quarter second for rooms).
local function fx_needed(what)
	if native.fx_scene then
		return true
	end
	print("levinplayer: " .. what .. " needs a LevinPlayer with Mix FX (1.5; update the extension).")
	return false
end

function M.set_scene(name, options)
	options = options or {}
	if not fx_needed("set_scene") then
		return false
	end
	if native.fx_scene(name, (options.duration or 0) * 1000) then
		return true
	end
	local names = native.fx_scenes()
	print("levinplayer: no Mix FX scene called " .. tostring(name) .. (#names > 0 and (" (there are: " .. table.concat(names, ", ") .. ")") or " (this music has no Mix FX)") .. ".")
	return false
end

-- Sound effects (levinplayer.sfx_play) go through the room, as the FX Bank does on STÖRM's Mix FX
-- page. These lean on that for as long as the game likes, whatever the scene; all 0 to 1:
--   send1, send2, send3   how much goes to each effect slot
--   dry                   how much is heard without them
--   lowcut, highcut, reso, level   the EQ, on sound effects only (highcut 1: off)
-- Anything not given stays the scene's.
local SFX_LEVELS = { send1 = true, send2 = true, send3 = true, dry = true, lowcut = true, highcut = true, reso = true, level = true }
function M.set_sfx_mix(levels, options)
	if not native.sfx_mix then
		print("levinplayer: set_sfx_mix needs LevinPlayer 1.6.")
		return false
	end
	for name, value in pairs(levels or {}) do
		assert(SFX_LEVELS[name], "set_sfx_mix: no level called " .. tostring(name))
		assert(type(value) == "number", "set_sfx_mix: " .. name .. " needs a number")
	end
	native.sfx_mix(levels, ((options or {}).duration or 0.25) * 1000)
	return true
end

function M.scenes()
	return native.fx_scenes and native.fx_scenes() or {}
end

function M.current_scene()
	return native.fx_current_scene and native.fx_current_scene() or nil
end

function M.load_env(path, options)
	options = options or {}
	if not fx_needed("load_env") then
		return false
	end
	return native.fx_load_env(path, (options.duration or 0.25) * 1000)
end

function M.clear_env(options)
	options = options or {}
	if fx_needed("clear_env") then
		native.fx_clear_env((options.duration or 0.25) * 1000)
	end
end

-- ---- sections ---------------------------------------------------------------------
-- A section is a named stretch of the song's order list that loops on its own until the
-- game moves on (the file's "sections" metadata: { name, from, to, next }, orders from 0).
--   player.play_section("calm")                            -- starts on the next bar
--   player.play_section("boss", { boundary = "pattern" })
--   player.play_section(nil)                               -- the whole song again, in place
-- boundary: "now" (the next row), "bar" (default), "pattern", or "end" (when the playing
-- section, or the song, comes round). A section with `next` goes on to it when it comes
-- round: an intro into its loop, a stinger back to the groove. The loop and the switch happen
-- in the engine, exactly on the row; update() only follows them.
local SECTION_BOUNDARY = { now = 1, row = 1, bar = 2, pattern = 3, order = 3, ["end"] = 4 }

function M.sections()
	local names = {}
	for _, section in ipairs(current_sections()) do
		names[#names + 1] = section.name
	end
	return names
end

function M.section(name)
	return find_section(name)
end

function M.play_section(name, options)
	options = options or {}
	if not native.queue_section then
		print("levinplayer: sections need a LevinPlayer with queue_section (update the extension).")
		return false
	end
	if name == nil then
		native.queue_section(-1, -1, 1, 0)
		return true
	end
	local section = find_section(name)
	if not section then
		print("levinplayer: no section called " .. tostring(name) .. ".")
		return false
	end
	local boundary = SECTION_BOUNDARY[options.boundary or "bar"]
	if not boundary then
		print("levinplayer: play_section boundary is now, bar, pattern or end (not " .. tostring(options.boundary) .. ").")
		boundary = 2
	end
	local rows = options.rows_per_bar or (current_metadata and current_metadata.rows_per_bar) or 16
	native.queue_section(section.from, section.to or section.from, boundary, rows)
	return true
end

-- The section playing (its name), or nil for the whole song.
function M.current_section()
	if not native.section_from then
		return nil
	end
	local from, to = native.section_from(), native.section_to()
	if from < 0 then
		return nil
	end
	for _, section in ipairs(current_sections()) do
		if section.from == from and (section.to or section.from) == to then
			return section.name
		end
	end
	return nil
end

function M.is_section_waiting()
	return native.is_section_waiting ~= nil and native.is_section_waiting() or false
end

-- Calls fn(name) when a section starts (nil: the whole song again). Requires player.update.
function M.on_section(fn)
	assert(type(fn) == "function", "on_section requires a function")
	section_listeners[#section_listeners + 1] = fn
	return fn
end

function M.remove_section_listener(fn)
	for i = #section_listeners, 1, -1 do
		if section_listeners[i] == fn or fn == nil then
			table.remove(section_listeners, i)
		end
	end
end

-- Follows the engine: tells on_section, and queues a section's `next` for when it comes round.
run_sections = function()
	if not native.section_from or not manager.current_track then
		return
	end
	local from, to = native.section_from(), native.section_to()
	if from == section_seen.from and to == section_seen.to then
		return
	end
	local first = section_seen.from == nil and from < 0
	section_seen = { from = from, to = to }
	if first then
		return
	end
	local name = M.current_section()
	local section = name and find_section(name)
	if section and section["next"] and find_section(section["next"]) and not M.is_section_waiting() then
		M.play_section(section["next"], { boundary = "end" })
	end
	for i = 1, #section_listeners do
		section_listeners[i](name)
	end
end

-- Calls fn(cue, state) when playback reaches a cue. Cues come from the file's
-- "cues" metadata and/or a `cues` option on define_track:
--   { id = "chorus", order = 4, row = 0 }
-- Pass "*" as the id to hear every cue. Requires player.update(dt, state).
function M.on_cue(id, fn)
	assert(type(fn) == "function", "on_cue requires a function")
	cue_listeners[id] = cue_listeners[id] or {}
	table.insert(cue_listeners[id], fn)
	return fn
end

function M.remove_cue_listener(id, fn)
	local listeners = cue_listeners[id]
	if not listeners then
		return false
	end
	for i = #listeners, 1, -1 do
		if listeners[i] == fn or fn == nil then
			table.remove(listeners, i)
		end
	end
	if #listeners == 0 then
		cue_listeners[id] = nil
	end
	return true
end

-- Only needed outside Defold (Defold provides json.decode).
function M.set_json_decoder(fn)
	json_decoder = fn
end

function M.define_track(id, path_or_track, options)
	assert(id, "track id is required")
	local track = {}
	if type(path_or_track) == "table" then
		for key, value in pairs(path_or_track) do
			track[key] = value
		end
	else
		track.path = path_or_track
	end

	for key, value in pairs(options or {}) do
		track[key] = value
	end

	track.id = track.id or id
	track.title = track.title or track.id
	tracks[id] = track
	return track
end

function M.define_playlist(id, track_ids, options)
	assert(id, "playlist id is required")
	local playlist = {}
	for key, value in pairs(options or {}) do
		playlist[key] = value
	end
	playlist.id = playlist.id or id
	playlist.title = playlist.title or playlist.id
	playlist.tracks = copy_array(track_ids)
	playlists[id] = playlist
	return playlist
end

function M.define_playgroup(id, playlist_ids, options)
	assert(id, "playgroup id is required")
	local playgroup = {}
	for key, value in pairs(options or {}) do
		playgroup[key] = value
	end
	playgroup.id = playgroup.id or id
	playgroup.title = playgroup.title or playgroup.id
	playgroup.playlists = copy_array(playlist_ids)
	playgroups[id] = playgroup
	return playgroup
end

function M.define_station(id, options)
	assert(id, "station id is required")
	local station = {}
	for key, value in pairs(options or {}) do
		station[key] = value
	end
	station.id = station.id or id
	station.title = station.title or station.id
	stations[id] = station
	return station
end

function M.track(id)
	return tracks[id]
end

function M.playlist(id)
	return playlists[id]
end

function M.playgroup(id)
	return playgroups[id]
end

function M.station(id)
	return stations[id]
end

function M.find_tracks(required_tags)
	local result = {}
	for _, track in pairs(tracks) do
		if track_matches_tags(track, required_tags) then
			result[#result + 1] = track.id
		end
	end
	table.sort(result)
	return result
end

function M.play_track(track_or_id)
	local track = resolve_track(track_or_id)
	assert(track, "track not found")
	local playlist = resolve_playlist(manager.current_playlist)
	manager.current_index = playlist and find_track_index(playlist, track.id) or 0
	load_track(track)
	return track
end

function M.play_playlist(playlist_or_id, options)
	local playlist = resolve_playlist(playlist_or_id)
	assert(playlist, "playlist not found")
	manager.current_playlist = playlist
	manager.current_index = (options and options.index) or 1
	manager.shuffle = option_or(options, "shuffle", playlist.shuffle or false)
	manager.repeat_policy = option_or(options, "repeat_policy", playlist.repeat_policy or "all")
	manager.auto_advance = option_or(options, "auto_advance", playlist.auto_advance ~= false)
	manager.transition = nil

	local track_id = playlist_track_ids(playlist)[manager.current_index]
	assert(track_id, "playlist has no track at selected index")
	return M.play_track(track_id)
end

function M.next_track()
	local playlist = resolve_playlist(manager.current_playlist)
	if not playlist then
		return nil
	end

	manager.transition = nil
	local next_index = choose_next_index(playlist, 1)
	if next_index == 0 then
		return nil
	end

	return play_track_at_index(next_index)
end

function M.previous_track()
	local playlist = resolve_playlist(manager.current_playlist)
	if not playlist then
		return nil
	end

	manager.transition = nil
	local previous_index = choose_next_index(playlist, -1)
	if previous_index == 0 then
		return nil
	end

	return play_track_at_index(previous_index)
end

function M.set_shuffle(enabled)
	manager.shuffle = enabled and true or false
	return manager.shuffle
end

function M.toggle_shuffle()
	manager.shuffle = not manager.shuffle
	return manager.shuffle
end

function M.set_repeat_policy(policy)
	manager.repeat_policy = policy or "all"
	return manager.repeat_policy
end

function M.set_auto_advance(enabled)
	manager.auto_advance = enabled ~= false
	manager.last_music_position = nil
	manager.transition = nil
	return manager.auto_advance
end

function M.set_transition(settings)
	manager.transition_settings = copy_table(settings or {})
	manager.transition_settings.mode = manager.transition_settings.mode or "fade"
	manager.transition_settings.lead_time = manager.transition_settings.lead_time or manager.transition_settings.fade_out or 0.0
	manager.transition_settings.fade_out = manager.transition_settings.fade_out or 0.0
	manager.transition_settings.fade_in = manager.transition_settings.fade_in or 0.0
	manager.transition = nil
	return manager.transition_settings
end

function M.current_track()
	return manager.current_track
end

function M.current_playlist()
	return resolve_playlist(manager.current_playlist)
end

function M.manager_state()
	local track = manager.current_track
	local playlist = resolve_playlist(manager.current_playlist)
	return {
		track = track,
		playlist = playlist,
		index = manager.current_index,
		shuffle = manager.shuffle,
		repeat_policy = manager.repeat_policy,
		auto_advance = manager.auto_advance,
		transition = manager.transition,
	}
end

function M.play_playgroup(playgroup_or_id, playlist_id, options)
	local playgroup = type(playgroup_or_id) == "string" and playgroups[playgroup_or_id] or playgroup_or_id
	assert(playgroup, "playgroup not found")
	local selected_playlist_id = playlist_id or playgroup.default_playlist or playgroup.playlists[1]
	return M.play_playlist(selected_playlist_id, options)
end

function M.play_station(station_or_id, required_tags, options)
	local station = type(station_or_id) == "string" and stations[station_or_id] or station_or_id
	assert(station, "station not found")

	local track_ids = {}
	local seen = {}
	local source_playlists = copy_array(station.playlists)
	for _, playgroup_id in ipairs(station.playgroups or {}) do
		local playgroup = playgroups[playgroup_id]
		for _, playlist_id in ipairs(playgroup and playgroup.playlists or {}) do
			source_playlists[#source_playlists + 1] = playlist_id
		end
	end

	for i = 1, #source_playlists do
		local playlist = resolve_playlist(source_playlists[i])
		for _, track_id in ipairs(playlist_track_ids(playlist)) do
			local track = tracks[track_id]
			if track and not seen[track_id] and track_matches_tags(track, required_tags or station.tags) then
				track_ids[#track_ids + 1] = track_id
				seen[track_id] = true
			end
		end
	end

	for _, track_id in ipairs(station.tracks or {}) do
		local track = tracks[track_id]
		if track and not seen[track_id] and track_matches_tags(track, required_tags or station.tags) then
			track_ids[#track_ids + 1] = track_id
			seen[track_id] = true
		end
	end

	assert(#track_ids > 0, "station has no tracks for selected tags")
	local playlist = M.define_playlist("__station_" .. station.id, track_ids, {
		title = station.title,
		shuffle = option_or(options, "shuffle", station.shuffle),
		repeat_policy = option_or(options, "repeat_policy", station.repeat_policy or "all"),
	})
	return M.play_playlist(playlist, options)
end

return M
