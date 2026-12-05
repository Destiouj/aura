/* HLS (.m3u8) playlist parser and MPEG-TS (H.264 + ADTS AAC) to QuickTime 6
 * self-contained .mov remuxer.
 *
 * Pure portable C with no platform dependencies, enabling live and VOD HLS
 * playback over HTTP and HTTPS directly inside QuickTime 6 on Mac OS 9
 * (requiring QuickTime 6.0.3 + H264 Classic 1.1). */
#ifndef AURA_MEDIA_HLS_H
#define AURA_MEDIA_HLS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AU_HLS_MAX_SEGS 256

typedef struct AuHlsSeg {
    char *url;
    uint32_t duration_ms;
    uint64_t seq;
} AuHlsSeg;

typedef struct AuHlsPlaylist {
    bool is_master;
    bool is_vod;
    bool encrypted;
    uint32_t target_dur_s;
    uint64_t media_seq;
    char *best_variant_url; /* populated when is_master == true */
    char *map_url;          /* #EXT-X-MAP init segment (fMP4 HLS, if any) */
    AuHlsSeg segs[AU_HLS_MAX_SEGS];
    int nsegs;
} AuHlsPlaylist;

typedef struct AuTsMovInfo {
    uint16_t width;
    uint16_t height;
    uint32_t video_frames;
    uint32_t audio_frames;
    uint32_t audio_sr;
    uint16_t audio_ch;
    uint32_t duration_ms;
} AuTsMovInfo;

/* True if the MIME type or URL indicates an HLS (.m3u8) playlist. */
bool au_hls_is_playlist(const char *mime, const char *url);

/* Parse an HLS master or media playlist. Resolves relative URIs against
 * base_url. Caller must call au_hls_playlist_free() on out. */
bool au_hls_parse_playlist(const char *text, size_t len, const char *base_url, AuHlsPlaylist *out);

void au_hls_playlist_free(AuHlsPlaylist *pl);

/* Remux an MPEG-TS (.ts) segment containing H.264 Annex-B video and/or ADTS
 * AAC audio into a self-contained QuickTime 6 .mov (ftyp + mdat + moov)
 * allocated with au_alloc(). Returns NULL on error (no valid tracks found). */
uint8_t *au_ts_to_mov(const uint8_t *ts, size_t ts_len, size_t *out_len, AuTsMovInfo *info);

#endif
