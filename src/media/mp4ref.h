/* Portable MP4 box scanner and QuickTime 6 reference movie (.mov) rewriter.
 *
 * Scans top-level ISO BMFF / MP4 boxes from a streaming HTTP response so
 * Aura can download ONLY the 'moov' box (jumping over 'mdat' with an HTTP
 * Range request when 'mdat' comes first), then rewrites 'moov' into a
 * QuickTime 6 reference movie whose 'dref' entries point at the remote
 * http:// URL and whose ISO AAC 'mp4a' sample descriptions are converted
 * to QuickTime's version-1 'wave'+'esds' layout.
 *
 * H.264 'avc1' + 'avcC' sample descriptions are preserved verbatim so
 * H264 Decoder 1.0 + AVCDecLib (h264-classic) decodes them inside
 * QuickTime 6 on Mac OS 9.
 *
 * Based on the MIT-licensed H264Stream.c / MP4Fix.c transform from
 * smithwicks-red/h264-classic. */
#ifndef AURA_MEDIA_MP4REF_H
#define AURA_MEDIA_MP4REF_H

#include "core/core.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    AU_MP4_MORE = 0,       /* feed more bytes from the current stream */
    AU_MP4_NEED_RANGE = 1, /* skip forward: reopen stream at Range: bytes=next_offset- */
    AU_MP4_HAVE_MOOV = 2,  /* complete raw 'moov' box is ready in scan->moov */
    AU_MP4_ERROR = -1      /* not an MP4, truncated, or exceeds limits */
} AuMp4ScanStatus;

typedef struct AuMp4MoovScan {
    uint64_t pos;         /* current byte offset in the remote file */
    uint64_t box_end;     /* end offset of the box currently being skipped/read */
    uint64_t next_offset; /* target offset when AU_MP4_NEED_RANGE is returned */
    uint8_t hdr[16];      /* partial top-level box header */
    size_t hdr_len;       /* bytes currently in hdr[] */
    size_t hdr_need;      /* 8 or 16 */
    int state;            /* internal parser state */
    int boxes_seen;       /* guard against malicious zero-progress streams */
    bool is_mov_hint;     /* saw ftyp brand 'qt  ' */
    AuBuf moov;           /* collected raw 'moov' box (including its 8/16-byte header) */
    uint64_t moov_target; /* expected byte length of moov */
    char error[128];
} AuMp4MoovScan;

typedef struct AuMp4RefInfo {
    int dref_count;
    int audio_converted;
    int heaac_downgraded;
    int iods_dropped;
    int width;  /* visual track width in pixels, or 0 if unknown */
    int height; /* visual track height in pixels, or 0 if unknown */
} AuMp4RefInfo;

/* Starts or resets a top-level box scan beginning at remote byte offset start_pos. */
void au_mp4_scan_init(AuMp4MoovScan *s, uint64_t start_pos);
/* Continues scanning after opening a new HTTP Range response at range_start. */
void au_mp4_scan_seek(AuMp4MoovScan *s, uint64_t range_start);
/* Releases internal buffers owned by the scanner. */
void au_mp4_scan_free(AuMp4MoovScan *s);

/* Feeds a chunk of HTTP response body bytes into the scanner. */
AuMp4ScanStatus au_mp4_scan_feed(AuMp4MoovScan *s, const uint8_t *data, size_t len);
/* Signals end-of-stream on the current HTTP response (resolves size==0 boxes). */
AuMp4ScanStatus au_mp4_scan_eof(AuMp4MoovScan *s);

/* Rewrites a raw 'moov' box into a QuickTime 6 reference movie (.mov)
 * pointing at stream_url. Returns an au_alloc()-allocated buffer of *out_len
 * bytes, or NULL on error. info may be NULL. */
uint8_t *au_mp4_build_ref_mov(const uint8_t *moov, size_t moov_len, const char *stream_url, size_t *out_len,
                              AuMp4RefInfo *info);

/* Returns true when mime or url looks like an MP4/MOV video Aura can stream
 * through QuickTime 6. */
bool au_mp4_is_video_type(const char *mime, const char *url);

#endif
