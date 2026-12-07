#pragma once

// .levinaudio container reader.
//
// A .levinaudio file wraps a normal XM or MOD module together with extra
// metadata (named channel groups, start volumes, cues, tags) and, optionally,
// editor project data. The player only needs the module and the metadata;
// anything else is skipped, so newer files keep loading in older players.
//
// Layout (all integers little-endian):
//
//   offset 0   "LVNA"            magic
//   offset 4   uint16 version    currently 1
//   offset 6   uint16 flags      reserved, 0
//   offset 8   chunks...         until end of file
//
//   chunk:     char id[4], uint32 size, size bytes of data (no padding)
//
//   "META"  UTF-8 JSON metadata                      (optional, at most one)
//   "XM  "  a complete .xm module                    (exactly one module chunk)
//   "MOD "  a complete .mod module
//   "RECD"  a recording (LevinPlayer 1.3): uint8 index 0..7, 3 reserved bytes,
//           then an Ogg Vorbis file. Up to 8.
//   "SLCS"  slices of the recordings (LevinPlayer 1.3): uint16 count, then per slice
//           20 bytes: uint8 instrument (1-based), uint8 sample (0-based),
//           uint8 recording, uint8 loop (0 none, 1 forward, 2 ping-pong),
//           uint32 start, uint32 frames, uint32 loop start, uint32 loop length
//           (all in frames of that recording). Each slice fills a placeholder
//           (empty) sample in the module, decoded when the file is loaded.
//   "SONG"  another song of a project (LevinPlayer 1.4): a whole .levinaudio container of its
//           own (its META, and an XM with patterns and no instruments). The XM chunk above is
//           the first song, holding every instrument the project's songs share. Up to 64.
//           A song is played as its patterns with those instruments: levinaudio_join_xm.
//   "BUSS"  Mix FX (LevinPlayer 1.5): effect slots, master EQ, each channel's sends and named
//           scenes, as STÖRM writes them (web/mixfx.js writeBuss). Played by levinmix.h.
//   other   ignored (e.g. "EDIT" holds editor project data)
//
// This header has no Defold or raylib dependencies so it can be unit tested
// on its own.

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define LEVINAUDIO_VERSION 1
#define LEVINAUDIO_MAX_RECORDINGS 8
#define LEVINAUDIO_MAX_SONGS 64

typedef struct LevinAudioFile
{
    const unsigned char *module;      // points into the source buffer
    uint32_t module_size;
    const char *module_ext;           // ".xm" or ".mod"
    const char *meta;                 // points into the source buffer, NOT null-terminated
    uint32_t meta_size;               // 0 when there is no META chunk
    uint16_t version;
    const unsigned char *recording[LEVINAUDIO_MAX_RECORDINGS];   // Ogg Vorbis files, or 0
    uint32_t recording_size[LEVINAUDIO_MAX_RECORDINGS];
    const unsigned char *slices;      // SLCS entries (20 bytes each), or 0
    uint16_t slice_count;
    const unsigned char *song[LEVINAUDIO_MAX_SONGS];   // the project's other songs (SONG chunks)
    uint32_t song_size[LEVINAUDIO_MAX_SONGS];
    uint16_t song_count;
    const unsigned char *buss;        // Mix FX (BUSS), or 0
    uint32_t buss_size;
} LevinAudioFile;

static inline uint32_t levinaudio_read_u32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// True when the buffer starts with the .levinaudio magic.
static inline int levinaudio_is_container(const unsigned char *data, uint32_t size)
{
    return data != 0 && size >= 8 && memcmp(data, "LVNA", 4) == 0;
}

// Parses a .levinaudio buffer. Returns 1 on success and fills `out` with
// pointers into `data`, so `data` must outlive any use of `out`.
// Returns 0 for anything malformed: bad magic, unsupported version, a chunk
// running past the end, no module, or more than one module/META chunk.
static inline int levinaudio_parse(const unsigned char *data, uint32_t size, LevinAudioFile *out)
{
    if (out == 0 || !levinaudio_is_container(data, size)) return 0;
    memset(out, 0, sizeof(*out));

    out->version = (uint16_t)(data[4] | (data[5] << 8));
    if (out->version == 0 || out->version > LEVINAUDIO_VERSION) return 0;

    uint32_t pos = 8;
    int modules = 0;
    int metas = 0;
    while (pos < size)
    {
        if (size - pos < 8) return 0;                       // truncated chunk header
        const unsigned char *id = data + pos;
        uint32_t chunk_size = levinaudio_read_u32(data + pos + 4);
        pos += 8;
        if (chunk_size > size - pos) return 0;              // chunk runs past the end
        const unsigned char *body = data + pos;

        if (memcmp(id, "META", 4) == 0)
        {
            if (++metas > 1) return 0;
            out->meta = (const char *)body;
            out->meta_size = chunk_size;
        }
        else if (memcmp(id, "XM  ", 4) == 0 || memcmp(id, "MOD ", 4) == 0)
        {
            if (++modules > 1 || chunk_size == 0) return 0;
            out->module = body;
            out->module_size = chunk_size;
            out->module_ext = (id[0] == 'X') ? ".xm" : ".mod";
        }
        else if (memcmp(id, "RECD", 4) == 0)
        {
            if (chunk_size > 4 && body[0] < LEVINAUDIO_MAX_RECORDINGS)
            {
                out->recording[body[0]] = body + 4;
                out->recording_size[body[0]] = chunk_size - 4;
            }
        }
        else if (memcmp(id, "SLCS", 4) == 0)
        {
            if (chunk_size >= 2)
            {
                uint16_t n = (uint16_t)(body[0] | (body[1] << 8));
                if ((uint32_t)n * 20u <= chunk_size - 2) { out->slices = body + 2; out->slice_count = n; }
            }
        }
        else if (memcmp(id, "SONG", 4) == 0)
        {
            if (out->song_count < LEVINAUDIO_MAX_SONGS && levinaudio_is_container(body, chunk_size))
            {
                out->song[out->song_count] = body;
                out->song_size[out->song_count] = chunk_size;
                out->song_count++;
            }
        }
        else if (memcmp(id, "BUSS", 4) == 0)
        {
            out->buss = body;
            out->buss_size = chunk_size;
        }
        // Unknown chunks (EDIT, future additions) are skipped.

        pos += chunk_size;
    }

    return modules == 1;
}

// ---- songs of a project (Export for games) ----

// How many songs: 1 for an ordinary file, more for a project.
static inline int levinaudio_song_count(const LevinAudioFile *file)
{
    return file ? 1 + file->song_count : 0;
}

// Song `index` (0 = the first) as a file of its own: its META and its XM. For 0 that's the
// file itself; the others have patterns but no instruments (see levinaudio_join_xm).
static inline int levinaudio_song(const LevinAudioFile *file, int index, LevinAudioFile *out)
{
    if (!file || !out || index < 0 || index >= levinaudio_song_count(file)) return 0;
    if (index == 0) { *out = *file; return 1; }
    return levinaudio_parse(file->song[index - 1], file->song_size[index - 1], out);
}

// Where an XM's instruments start (after its header and patterns), or 0 if it's malformed.
static inline uint32_t levinaudio_xm_instruments_at(const unsigned char *xm, uint32_t size)
{
    if (!xm || size < 80 || memcmp(xm, "Extended Module: ", 17) != 0) return 0;
    uint32_t pos = 60 + levinaudio_read_u32(xm + 60);
    const uint16_t patterns = (uint16_t)(xm[70] | (xm[71] << 8));
    for (uint16_t p = 0; p < patterns; ++p)
    {
        if (pos > size || size - pos < 9) return 0;
        const uint32_t header = levinaudio_read_u32(xm + pos);
        const uint16_t packed = (uint16_t)(xm[pos + 7] | (xm[pos + 8] << 8));
        if (header > size - pos || packed > size - pos - header) return 0;
        pos += header + packed;
    }
    return pos <= size ? pos : 0;
}

// A song's XM with the project's instruments: the song's header and patterns, then the
// instruments of the first song's XM (the pool). Returns a new buffer (free() it), or 0.
static inline unsigned char *levinaudio_join_xm(const unsigned char *song_xm, uint32_t song_size,
                                                const unsigned char *pool_xm, uint32_t pool_size, uint32_t *out_size)
{
    const uint32_t song_end = levinaudio_xm_instruments_at(song_xm, song_size);
    const uint32_t pool_from = levinaudio_xm_instruments_at(pool_xm, pool_size);
    if (!song_end || !pool_from) return 0;
    const uint32_t size = song_end + (pool_size - pool_from);
    unsigned char *out = (unsigned char *)malloc(size);
    if (!out) return 0;
    memcpy(out, song_xm, song_end);
    memcpy(out + song_end, pool_xm + pool_from, pool_size - pool_from);
    out[72] = pool_xm[72];   // the number of instruments: the pool's
    out[73] = pool_xm[73];
    if (out_size) *out_size = size;
    return out;
}
