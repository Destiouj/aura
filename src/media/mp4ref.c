/* Portable MP4 box scanner and QuickTime 6 reference movie (.mov) rewriter.
 * See mp4ref.h. */
#include "mp4ref.h"

#include <stdio.h>
#include <string.h>

enum {
    ST_HDR = 0,
    ST_SKIP = 1,
    ST_MOOV = 2,
    ST_DONE = 3,
    ST_ERR = 4
};

#define AU_MP4_MAX_MOOV (8u * 1024u * 1024u) /* 8 MB cap for Mac OS 9 safety */
#define AU_MP4_SKIP_MAX 65536u               /* read through tiny boxes; Range-jump bigger ones */
#define AU_MP4_MAX_TOP_BOXES 256
#define AU_MP4_MAX_NEST_DEPTH 16
#define AU_MP4_AAC_SPP 1024u
#define AU_MP4_VAR_COMP ((uint16_t)0xFFFEu) /* -2 as uint16_t */

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t rd32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static uint64_t rd64(const uint8_t *p)
{
    return ((uint64_t)rd32(p) << 32) | (uint64_t)rd32(p + 4);
}

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static bool is_type(const uint8_t *t, const char name[4])
{
    return memcmp(t, name, 4) == 0;
}

static bool is_container(const uint8_t *t)
{
    return is_type(t, "moov") || is_type(t, "trak") || is_type(t, "mdia") || is_type(t, "minf") ||
           is_type(t, "dinf") || is_type(t, "stbl") || is_type(t, "edts") || is_type(t, "udta");
}

static bool is_plausible_first_box(const uint8_t *t)
{
    return is_type(t, "ftyp") || is_type(t, "moov") || is_type(t, "mdat") || is_type(t, "free") ||
           is_type(t, "skip") || is_type(t, "wide") || is_type(t, "pnot");
}

static void set_err(AuMp4MoovScan *s, const char *msg)
{
    s->state = ST_ERR;
    snprintf(s->error, sizeof s->error, "%s", msg ? msg : "MP4 error");
}

void au_mp4_scan_init(AuMp4MoovScan *s, uint64_t start_pos)
{
    memset(s, 0, sizeof *s);
    au_buf_init(&s->moov);
    s->pos = start_pos;
    s->hdr_need = 8;
    s->state = ST_HDR;
}

void au_mp4_scan_seek(AuMp4MoovScan *s, uint64_t range_start)
{
    s->pos = range_start;
    s->box_end = 0;
    s->next_offset = 0;
    s->hdr_len = 0;
    s->hdr_need = 8;
    s->moov_target = 0;
    s->moov.len = 0;
    s->state = ST_HDR;
    s->error[0] = 0;
}

void au_mp4_scan_free(AuMp4MoovScan *s)
{
    if (!s)
        return;
    au_buf_free(&s->moov);
    memset(s, 0, sizeof *s);
}

AuMp4ScanStatus au_mp4_scan_feed(AuMp4MoovScan *s, const uint8_t *data, size_t len)
{
    if (s->state == ST_DONE)
        return AU_MP4_HAVE_MOOV;
    if (s->state == ST_ERR)
        return AU_MP4_ERROR;

    size_t i = 0;
    while (i < len) {
        if (s->state == ST_HDR) {
            size_t want = s->hdr_need - s->hdr_len;
            size_t take = (len - i) < want ? (len - i) : want;
            memcpy(s->hdr + s->hdr_len, data + i, take);
            s->hdr_len += take;
            s->pos += take;
            i += take;

            if (s->hdr_len < s->hdr_need)
                continue;

            uint32_t sz32 = rd32(s->hdr);
            if (sz32 == 1 && s->hdr_need == 8) {
                s->hdr_need = 16;
                continue;
            }

            s->boxes_seen++;
            if (s->boxes_seen > AU_MP4_MAX_TOP_BOXES) {
                set_err(s, "Too many top-level MP4 boxes");
                return AU_MP4_ERROR;
            }
            if (s->boxes_seen == 1 && !is_plausible_first_box(s->hdr + 4)) {
                set_err(s, "Not an MP4 or QuickTime movie");
                return AU_MP4_ERROR;
            }

            uint64_t box_size = 0;
            uint64_t box_start = s->pos - (uint64_t)s->hdr_need;
            if (sz32 == 1) {
                box_size = rd64(s->hdr + 8);
                if (box_size < 16) {
                    set_err(s, "Malformed 64-bit MP4 box size");
                    return AU_MP4_ERROR;
                }
            } else if (sz32 == 0) {
                /* Box extends to EOF. */
                box_size = 0;
            } else {
                if (sz32 < 8) {
                    set_err(s, "Malformed MP4 box size");
                    return AU_MP4_ERROR;
                }
                box_size = (uint64_t)sz32;
            }

            if (is_type(s->hdr + 4, "moov")) {
                if (box_size > (uint64_t)AU_MP4_MAX_MOOV) {
                    set_err(s, "Movie index ('moov') exceeds 8 MB limit");
                    return AU_MP4_ERROR;
                }
                s->moov.len = 0;
                au_buf_append(&s->moov, s->hdr, s->hdr_need);
                s->moov_target = box_size;
                s->state = ST_MOOV;
                if (box_size != 0 && (uint64_t)s->moov.len >= box_size) {
                    s->state = ST_DONE;
                    return AU_MP4_HAVE_MOOV;
                }
                continue;
            }

            if (box_size == 0) {
                set_err(s, "Movie index ('moov') not found before end of stream");
                return AU_MP4_ERROR;
            }
            if (box_start > UINT64_MAX - box_size) {
                set_err(s, "MP4 box offset overflow");
                return AU_MP4_ERROR;
            }
            uint64_t end = box_start + box_size;
            uint64_t remain = end - s->pos;

            /* Jump over mdat or any large non-moov box via HTTP Range. */
            if (is_type(s->hdr + 4, "mdat") || remain > (uint64_t)AU_MP4_SKIP_MAX) {
                s->next_offset = end;
                s->hdr_len = 0;
                s->hdr_need = 8;
                return AU_MP4_NEED_RANGE;
            }

            s->box_end = end;
            s->hdr_len = 0;
            s->hdr_need = 8;
            if (remain == 0) {
                s->state = ST_HDR;
            } else {
                s->state = ST_SKIP;
            }
        } else if (s->state == ST_SKIP) {
            uint64_t remain = s->box_end - s->pos;
            uint64_t avail = (uint64_t)(len - i);
            size_t take = avail < remain ? (size_t)avail : (size_t)remain;
            s->pos += take;
            i += take;
            if (s->pos >= s->box_end) {
                s->state = ST_HDR;
                s->hdr_len = 0;
                s->hdr_need = 8;
            }
        } else if (s->state == ST_MOOV) {
            size_t avail = len - i;
            size_t take = avail;
            if (s->moov_target != 0) {
                size_t need = (size_t)(s->moov_target - (uint64_t)s->moov.len);
                if (take > need)
                    take = need;
            } else if (s->moov.len + take > (size_t)AU_MP4_MAX_MOOV) {
                set_err(s, "Movie index ('moov') exceeds 8 MB limit");
                return AU_MP4_ERROR;
            }
            au_buf_append(&s->moov, data + i, take);
            s->pos += take;
            i += take;
            if (s->moov_target != 0 && (uint64_t)s->moov.len >= s->moov_target) {
                s->state = ST_DONE;
                return AU_MP4_HAVE_MOOV;
            }
        }
    }
    return AU_MP4_MORE;
}

AuMp4ScanStatus au_mp4_scan_eof(AuMp4MoovScan *s)
{
    if (s->state == ST_DONE)
        return AU_MP4_HAVE_MOOV;
    if (s->state == ST_MOOV && s->moov_target == 0 && s->moov.len >= 8) {
        /* Patch size=0 header to exact byte length. */
        if (s->moov.len <= 0xFFFFFFFFu) {
            wr32((uint8_t *)s->moov.data, (uint32_t)s->moov.len);
            s->state = ST_DONE;
            return AU_MP4_HAVE_MOOV;
        }
    }
    set_err(s, "Movie index ('moov') not found");
    return AU_MP4_ERROR;
}

/* ---- Reference movie rewriter ---- */

static bool box_at(const uint8_t *b, size_t off, size_t end, size_t *hdr_len, size_t *box_len)
{
    if (off + 8 > end)
        return false;
    uint32_t n32 = rd32(b + off);
    size_t h = 8;
    size_t n = 0;
    if (n32 == 1) {
        if (off + 16 > end)
            return false;
        if (rd32(b + off + 8) != 0)
            return false; /* >4 GB inside moov: refuse */
        n = (size_t)rd32(b + off + 12);
        h = 16;
    } else if (n32 == 0) {
        n = end - off;
    } else {
        n = (size_t)n32;
    }
    if (n < h || n > end - off)
        return false;
    *hdr_len = h;
    *box_len = n;
    return true;
}

static void put_bytes(uint8_t *out, size_t *at, const void *src, size_t n)
{
    if (out && n > 0)
        memcpy(out + *at, src, n);
    *at += n;
}

static void put32(uint8_t *out, size_t *at, uint32_t v)
{
    if (out)
        wr32(out + *at, v);
    *at += 4;
}

static void put16(uint8_t *out, size_t *at, uint16_t v)
{
    if (out)
        wr16(out + *at, v);
    *at += 2;
}

static void put_type(uint8_t *out, size_t *at, const char t[4])
{
    put_bytes(out, at, t, 4);
}

/* MPEG-4 sampling frequency index table (ISO/IEC 14496-3). */
static const uint32_t kAacSampleRates[13] = {
    96000u, 88200u, 64000u, 48000u, 44100u, 32000u, 24000u, 22050u, 16000u, 12000u, 11025u, 8000u, 7350u
};

/* Parses an MPEG-4 descriptor tag + 7-bit expandable length at in[off..end).
 * Advances *off to the descriptor's payload and sets *pay_len. */
static bool read_mp4_desc(const uint8_t *in, size_t end, size_t *off, uint8_t *tag, size_t *pay_len)
{
    if (*off + 2 > end)
        return false;
    *tag = in[(*off)++];
    size_t len = 0;
    for (int i = 0; i < 4; i++) {
        if (*off >= end)
            return false;
        uint8_t b = in[(*off)++];
        len = (len << 7) | (size_t)(b & 0x7Fu);
        if (!(b & 0x80u))
            break;
    }
    if (len > end - *off)
        return false;
    *pay_len = len;
    return true;
}

/* QuickTime 6.0.3 (2002) predates HE-AAC / SBR (audioObjectType 5 or 29) and
 * produces silence when esds advertises AOT=5. Because HE-AAC frames carry a
 * backwards-compatible AAC-LC core (half sample rate, 1024 core samples per
 * frame), rewriting the esds DecoderSpecificInfo down to 2-byte AAC-LC (AOT=2)
 * lets QuickTime 6 decode the AAC-LC core natively.
 *
 * Returns rewritten esds length (always 39 bytes) into out_esds[39] and sets
 * *core_sr_hz when an explicit HE-AAC config was downgraded; returns 0 if esds
 * should be kept verbatim. */
static size_t maybe_downgrade_heaac_esds(const uint8_t *esds, size_t esds_len, uint8_t out_esds[39],
                                         uint32_t *core_sr_hz)
{
    if (esds_len < 20)
        return 0;
    size_t off = 12; /* box header(8) + version/flags(4) */
    uint8_t tag = 0;
    size_t es_len = 0;
    if (!read_mp4_desc(esds, esds_len, &off, &tag, &es_len) || tag != 0x03)
        return 0;
    size_t es_end = off + es_len;
    if (off + 3 > es_end)
        return 0;
    uint16_t es_id = rd16(esds + off);
    uint8_t es_flags = esds[off + 2];
    off += 3;
    if (es_flags & 0x80u) { /* streamDependenceFlag */
        if (off + 2 > es_end)
            return 0;
        off += 2;
    }
    if (es_flags & 0x40u) { /* URL_Flag */
        if (off + 1 > es_end)
            return 0;
        size_t ulen = esds[off++];
        if (off + ulen > es_end)
            return 0;
        off += ulen;
    }
    if (es_flags & 0x20u) { /* OCRstreamFlag */
        if (off + 2 > es_end)
            return 0;
        off += 2;
    }

    size_t dcd_len = 0;
    if (!read_mp4_desc(esds, es_end, &off, &tag, &dcd_len) || tag != 0x04)
        return 0;
    size_t dcd_end = off + dcd_len;
    if (off + 13 > dcd_end)
        return 0;
    uint8_t obj_type_ind = esds[off];
    if (obj_type_ind != 0x40) /* MPEG-4 Audio */
        return 0;
    uint32_t max_br = rd32(esds + off + 5);
    uint32_t avg_br = rd32(esds + off + 9);
    off += 13;

    size_t dsi_len = 0;
    if (!read_mp4_desc(esds, dcd_end, &off, &tag, &dsi_len) || tag != 0x05)
        return 0;
    const uint8_t *asc = esds + off;

    uint8_t aot = (dsi_len >= 1) ? (uint8_t)(asc[0] >> 3) : 0;
    uint8_t core_sr_idx = 0;
    uint8_t chan_cfg = 0;
    bool downgrade = false;

    if ((aot == 5 || aot == 29) && dsi_len >= 3) {
        /* Explicit hierarchical SBR / PS: AOT(5) core_sr(4) chan(4) ext_sr(4) ext_aot(5). */
        core_sr_idx = (uint8_t)(((asc[0] & 0x07u) << 1) | (asc[1] >> 7));
        chan_cfg = (uint8_t)((asc[1] >> 3) & 0x0Fu);
        uint8_t ext_aot = (uint8_t)((asc[2] >> 2) & 0x1Fu);
        if (ext_aot == 2 && core_sr_idx < 13 && chan_cfg >= 1 && chan_cfg <= 7)
            downgrade = true;
    } else if (aot == 2 && dsi_len >= 5) {
        /* Explicit backwards-compatible SBR: 2-byte AAC-LC + 11-bit 0x2b7 sync + 5-bit AOT=5 + sbrPresent=1. */
        if (asc[2] == 0x56 && asc[3] == 0xE5 && (asc[4] & 0x80u)) {
            core_sr_idx = (uint8_t)(((asc[0] & 0x07u) << 1) | (asc[1] >> 7));
            chan_cfg = (uint8_t)((asc[1] >> 3) & 0x0Fu);
            if (core_sr_idx < 13 && chan_cfg >= 1 && chan_cfg <= 7)
                downgrade = true;
        }
    }

    if (!downgrade)
        return 0;

    uint8_t asc0 = (uint8_t)((2u << 3) | (core_sr_idx >> 1));
    uint8_t asc1 = (uint8_t)(((core_sr_idx & 1u) << 7) | (chan_cfg << 3));

    /* Emit clean 39-byte esds box with 2-byte AAC-LC AudioSpecificConfig. */
    size_t at = 0;
    put32(out_esds, &at, 39);
    put_type(out_esds, &at, "esds");
    put32(out_esds, &at, 0);          /* version + flags */
    out_esds[at++] = 0x03;            /* ES_DescrTag */
    out_esds[at++] = 25;              /* ES payload length */
    put16(out_esds, &at, es_id ? es_id : 2);
    out_esds[at++] = 0x00;            /* flags */
    out_esds[at++] = 0x04;            /* DecoderConfigDescrTag */
    out_esds[at++] = 17;              /* DCD payload length */
    out_esds[at++] = 0x40;            /* MPEG-4 Audio */
    out_esds[at++] = 0x15;            /* AudioStream */
    out_esds[at++] = 0x00;
    out_esds[at++] = 0x00;
    out_esds[at++] = 0x00;            /* bufferSizeDB */
    put32(out_esds, &at, max_br ? max_br : 64000u);
    put32(out_esds, &at, avg_br ? avg_br : 48000u);
    out_esds[at++] = 0x05;            /* DecSpecificInfoTag */
    out_esds[at++] = 2;               /* 2-byte AAC-LC ASC */
    out_esds[at++] = asc0;
    out_esds[at++] = asc1;
    out_esds[at++] = 0x06;            /* SLConfigDescrTag */
    out_esds[at++] = 1;
    out_esds[at++] = 0x02;

    if (core_sr_hz)
        *core_sr_hz = kAacSampleRates[core_sr_idx];
    return at;
}

/* Converts an ISO version-0 'mp4a' sample entry into QuickTime's version-1
 * layout with a 'wave' atom wrapping 'frma' + 'mp4a' + 'esds' + terminator.
 * Also downgrades explicit HE-AAC (AOT=5/29) esds to its AAC-LC core so
 * QuickTime 6.0.3 decodes it with sound.
 * Returns emitted byte count, or 0 if it should be copied verbatim. */
static size_t emit_qt_audio_entry(const uint8_t *old, size_t old_len, uint8_t *out, size_t at0, uint32_t *heaac_core_sr)
{
    if (heaac_core_sr)
        *heaac_core_sr = 0;
    if (old_len < 36)
        return 0;
    if (rd16(old + 16) != 0)
        return 0; /* already version 1+ */

    const uint8_t *esds = NULL;
    size_t esds_len = 0;
    size_t off = 36;
    while (off + 8 <= old_len) {
        uint32_t sz = rd32(old + off);
        if (sz < 8 || (size_t)sz > old_len - off)
            break;
        if (is_type(old + off + 4, "esds")) {
            esds = old + off;
            esds_len = (size_t)sz;
        }
        off += (size_t)sz;
    }
    if (!esds)
        return 0;

    uint8_t lc_esds[39];
    uint32_t core_sr = 0;
    size_t lc_len = maybe_downgrade_heaac_esds(esds, esds_len, lc_esds, &core_sr);
    if (lc_len > 0) {
        esds = lc_esds;
        esds_len = lc_len;
        if (heaac_core_sr)
            *heaac_core_sr = core_sr;
    }

    /* wave = header(8) + frma(12) + mp4a(12) + esds + terminator(8) */
    size_t wave_len = 8u + 12u + 12u + esds_len + 8u;
    size_t new_len = 8u + 6u + 2u + 2u + 2u + 4u + 2u + 2u + 2u + 2u + 4u + 16u + wave_len;
    if (new_len > 0xFFFFFFFFu || wave_len > 0xFFFFFFFFu)
        return 0;

    size_t at = at0;
    put32(out, &at, (uint32_t)new_len);
    put_type(out, &at, "mp4a");
    put32(out, &at, 0);
    put16(out, &at, 0);                 /* reserved[6] */
    put_bytes(out, &at, old + 14, 2);   /* data ref index */
    put16(out, &at, 1);                 /* version 1 */
    put16(out, &at, 0);                 /* revision */
    put32(out, &at, 0);                 /* vendor */
    put_bytes(out, &at, old + 24, 2);   /* channels */
    put_bytes(out, &at, old + 26, 2);   /* sample size */
    put16(out, &at, AU_MP4_VAR_COMP);
    put16(out, &at, 0);                 /* packet size */
    if (core_sr > 0 && core_sr <= 65535u)
        put32(out, &at, core_sr << 16); /* core sample rate (16.16 fixed) */
    else
        put_bytes(out, &at, old + 32, 4); /* sample rate (16.16 fixed) */
    put32(out, &at, AU_MP4_AAC_SPP);
    put32(out, &at, 0);                 /* bytesPerPacket */
    put32(out, &at, 0);                 /* bytesPerFrame */
    put32(out, &at, 2);                 /* bytesPerSample */
    put32(out, &at, (uint32_t)wave_len);
    put_type(out, &at, "wave");
    put32(out, &at, 12);
    put_type(out, &at, "frma");
    put_type(out, &at, "mp4a");
    put32(out, &at, 12);
    put_type(out, &at, "mp4a");
    put32(out, &at, 0);
    put_bytes(out, &at, esds, esds_len);
    put32(out, &at, 8);
    put32(out, &at, 0);                 /* terminator */

    return at - at0;
}

/* Converts an ISO/MOV 'Opus' sample entry into QuickTime 6's version-1 VBR
 * SoundDescription layout with compressionID = -2 (variableCompression),
 * 48000 Hz sample rate, 960 samplesPerPacket, and a 'wave' atom wrapping
 * 'frma'('Opus') + 'dOps' + terminator so our Opus 'sdec' receives dOps via
 * SoundComponentSetInfo(siDecompressionParams). */
static size_t emit_qt_opus_entry(const uint8_t *old, size_t old_len, uint8_t *out, size_t at0)
{
    if (old_len < 36)
        return 0;
    uint16_t ver = rd16(old + 16);
    size_t hdr_end = (ver == 0) ? 36u : (ver == 1 ? 52u : (ver == 2 ? 72u : 0u));
    if (hdr_end == 0 || hdr_end > old_len)
        return 0;

    const uint8_t *dops = NULL;
    size_t dops_len = 0;
    size_t off = hdr_end;
    while (off + 8 <= old_len) {
        uint32_t sz = rd32(old + off);
        if (sz < 8 || (size_t)sz > old_len - off)
            break;
        if (is_type(old + off + 4, "dOps")) {
            dops = old + off;
            dops_len = (size_t)sz;
            break;
        }
        if (is_type(old + off + 4, "wave")) {
            size_t woff = off + 8u;
            size_t wend = off + (size_t)sz;
            while (woff + 8u <= wend) {
                uint32_t wsz = rd32(old + woff);
                if (wsz < 8u || (size_t)wsz > wend - woff)
                    break;
                if (is_type(old + woff + 4, "dOps")) {
                    dops = old + woff;
                    dops_len = (size_t)wsz;
                    break;
                }
                woff += (size_t)wsz;
            }
            if (dops)
                break;
        }
        off += (size_t)sz;
    }

    uint16_t channels = rd16(old + 24);
    if (dops && dops_len >= 19u) {
        uint8_t dch = dops[9];
        if (dch >= 1 && dch <= 2)
            channels = (uint16_t)dch;
    }
    if (channels < 1)
        channels = 1;
    if (channels > 2)
        channels = 2;

    /* wave = header(8) + frma(12) + [dOps] + terminator(8) */
    size_t wave_len = 8u + 12u + dops_len + 8u;
    size_t new_len = 52u + wave_len;
    if (new_len > 0xFFFFFFFFu || wave_len > 0xFFFFFFFFu)
        return 0;

    size_t at = at0;
    put32(out, &at, (uint32_t)new_len);
    put_type(out, &at, "Opus");
    put32(out, &at, 0);
    put16(out, &at, 0);                 /* reserved[6] */
    put_bytes(out, &at, old + 14, 2);   /* data ref index */
    put16(out, &at, 1);                 /* version 1 */
    put16(out, &at, 0);                 /* revision */
    put32(out, &at, 0);                 /* vendor */
    put16(out, &at, channels);          /* channels */
    put16(out, &at, 16);                /* sample size */
    put16(out, &at, AU_MP4_VAR_COMP);   /* compressionID = -2 (VBR) */
    put16(out, &at, 0);                 /* packet size */
    put32(out, &at, 48000u << 16);      /* sample rate = 48000.0 (16.16 fixed) */
    put32(out, &at, 960u);              /* samplesPerPacket (20 ms @ 48 kHz) */
    put32(out, &at, 0);                 /* bytesPerPacket (VBR) */
    put32(out, &at, 0);                 /* bytesPerFrame (VBR) */
    put32(out, &at, 2);                 /* bytesPerSample (16-bit PCM) */
    put32(out, &at, (uint32_t)wave_len);
    put_type(out, &at, "wave");
    put32(out, &at, 12);
    put_type(out, &at, "frma");
    put_type(out, &at, "Opus");
    if (dops && dops_len > 0)
        put_bytes(out, &at, dops, dops_len);
    put32(out, &at, 8);
    put32(out, &at, 0);                 /* terminator */

    return at - at0;
}

typedef struct Frame {
    size_t off;
    size_t end;
    size_t size_at; /* output offset of enclosing box's 4-byte size field */
    bool has_size;
} Frame;

#define AU_MP4_MAX_TRAKS 16

/* Iterative two-pass rewriter (out == NULL measures; out != NULL writes). */
static bool rebuild_moov(const uint8_t *in, size_t start, size_t end, uint8_t *out, size_t *at, const char *url,
                         size_t url_len, AuMp4RefInfo *info, uint32_t heaac_sr[AU_MP4_MAX_TRAKS],
                         bool heaac_halved[AU_MP4_MAX_TRAKS])
{
    Frame stack[AU_MP4_MAX_NEST_DEPTH];
    int sp = 0;
    int trak_idx = -1;
    stack[0].off = start;
    stack[0].end = end;
    stack[0].size_at = 0;
    stack[0].has_size = false;

    while (sp >= 0) {
        Frame *f = &stack[sp];
        if (f->off + 8 > f->end) {
            if (f->has_size && out) {
                size_t box_sz = *at - f->size_at;
                if (box_sz > 0xFFFFFFFFu)
                    return false;
                wr32(out + f->size_at, (uint32_t)box_sz);
            }
            sp--;
            continue;
        }

        size_t h = 0, n = 0;
        if (!box_at(in, f->off, f->end, &h, &n))
            return false;

        const uint8_t *t = in + f->off + 4;
        size_t body_start = f->off + h;
        size_t box_end = f->off + n;
        f->off = box_end;

        if (is_type(t, "iods")) {
            if (!out && info)
                info->iods_dropped++;
            continue;
        }

        size_t size_at = *at;
        put32(out, at, 0); /* patched on exit */
        put_bytes(out, at, t, 4);

        if (is_container(t)) {
            if (is_type(t, "trak"))
                trak_idx++;
            if (sp + 1 >= AU_MP4_MAX_NEST_DEPTH)
                return false;
            sp++;
            stack[sp].off = body_start;
            stack[sp].end = box_end;
            stack[sp].size_at = size_at;
            stack[sp].has_size = true;
            continue;
        }

        if (is_type(t, "dref")) {
            /* version/flags 0, count 1, 'url ' flags 0 + C-string URL */
            put32(out, at, 0);
            put32(out, at, 1);
            put32(out, at, (uint32_t)(12u + url_len + 1u));
            put_type(out, at, "url ");
            put32(out, at, 0);
            put_bytes(out, at, url, url_len);
            put_bytes(out, at, "", 1);
            if (!out && info)
                info->dref_count++;
        } else if (is_type(t, "stsd") && n - h >= 8) {
            size_t e = body_start + 8;
            put_bytes(out, at, in + body_start, 8);
            while (e + 8 <= box_end) {
                size_t eh = 0, en = 0;
                if (!box_at(in, e, box_end, &eh, &en))
                    break;
                size_t w = 0;
                if (is_type(in + e + 4, "mp4a")) {
                    uint32_t core_sr = 0;
                    w = emit_qt_audio_entry(in + e, en, out, *at, &core_sr);
                    if (w > 0 && !out) {
                        if (info)
                            info->audio_converted++;
                        if (core_sr > 0) {
                            if (info)
                                info->heaac_downgraded++;
                            if (trak_idx >= 0 && trak_idx < AU_MP4_MAX_TRAKS)
                                heaac_sr[trak_idx] = core_sr;
                        }
                    }
                } else if (is_type(in + e + 4, "Opus")) {
                    w = emit_qt_opus_entry(in + e, en, out, *at);
                    if (w > 0 && !out && info)
                        info->audio_converted++;
                }
                if (w > 0)
                    *at += w;
                else
                    put_bytes(out, at, in + e, en);
                e += en;
            }
            if (e < box_end)
                put_bytes(out, at, in + e, box_end - e);
        } else if (is_type(t, "mdhd") && out && trak_idx >= 0 && trak_idx < AU_MP4_MAX_TRAKS &&
                   heaac_sr[trak_idx] > 0 && n - h >= 24) {
            /* If HE-AAC track mdhd uses the 2x SBR output rate (e.g. 44100
             * for a 22050 Hz AAC-LC core), halve timescale & duration so
             * QuickTime 6's Sound Media Handler matches 1024-sample AAC-LC. */
            size_t body_len = n - h;
            size_t body_out = *at;
            put_bytes(out, at, in + body_start, body_len);
            uint8_t ver = out[body_out];
            if (ver == 0 && body_len >= 20) {
                uint32_t ts = rd32(out + body_out + 12);
                uint32_t dur = rd32(out + body_out + 16);
                if (ts == heaac_sr[trak_idx] * 2u) {
                    wr32(out + body_out + 12, heaac_sr[trak_idx]);
                    wr32(out + body_out + 16, dur / 2u);
                    heaac_halved[trak_idx] = true;
                }
            } else if (ver == 1 && body_len >= 32) {
                uint32_t ts = rd32(out + body_out + 20);
                uint64_t dur = rd64(out + body_out + 24);
                if (ts == heaac_sr[trak_idx] * 2u) {
                    wr32(out + body_out + 20, heaac_sr[trak_idx]);
                    uint64_t hdur = dur / 2u;
                    wr32(out + body_out + 24, (uint32_t)(hdur >> 32));
                    wr32(out + body_out + 28, (uint32_t)(hdur & 0xFFFFFFFFu));
                    heaac_halved[trak_idx] = true;
                }
            }
        } else if (is_type(t, "stts") && out && trak_idx >= 0 && trak_idx < AU_MP4_MAX_TRAKS &&
                   heaac_halved[trak_idx] && n - h >= 8) {
            size_t body_len = n - h;
            size_t body_out = *at;
            put_bytes(out, at, in + body_start, body_len);
            uint32_t cnt = rd32(out + body_out + 4);
            size_t max_entries = (body_len - 8u) / 8u;
            if ((size_t)cnt > max_entries)
                cnt = (uint32_t)max_entries;
            for (uint32_t i = 0; i < cnt; i++) {
                size_t eoff = body_out + 8u + (size_t)i * 8u + 4u;
                uint32_t delta = rd32(out + eoff);
                if (delta >= 2u)
                    wr32(out + eoff, delta / 2u);
            }
        } else {
            /* Extract visual track dimensions from tkhd if available. */
            if (!out && info && is_type(t, "tkhd") && n - h >= 84) {
                uint8_t ver = in[body_start];
                size_t wh_off = (ver == 1) ? 88u : 76u;
                if (n - h >= wh_off + 8u) {
                    int w = (int)(rd32(in + body_start + wh_off) >> 16);
                    int ht = (int)(rd32(in + body_start + wh_off + 4) >> 16);
                    if (w > 0 && ht > 0 && w <= 4096 && ht <= 4096 && info->width == 0) {
                        info->width = w;
                        info->height = ht;
                    }
                }
            }
            put_bytes(out, at, in + body_start, n - h);
        }

        if (out) {
            size_t box_sz = *at - size_at;
            if (box_sz > 0xFFFFFFFFu)
                return false;
            wr32(out + size_at, (uint32_t)box_sz);
        }
    }
    return true;
}

uint8_t *au_mp4_build_ref_mov(const uint8_t *moov, size_t moov_len, const char *stream_url, size_t *out_len,
                              AuMp4RefInfo *info)
{
    if (!moov || moov_len < 8 || !stream_url || !stream_url[0] || !out_len)
        return NULL;
    size_t url_len = strlen(stream_url);
    if (url_len > 8192)
        return NULL;

    size_t h = 0, n = 0;
    if (!box_at(moov, 0, moov_len, &h, &n) || !is_type(moov + 4, "moov"))
        return NULL;

    AuMp4RefInfo local_info;
    memset(&local_info, 0, sizeof local_info);
    uint32_t heaac_sr[AU_MP4_MAX_TRAKS];
    bool heaac_halved[AU_MP4_MAX_TRAKS];
    memset(heaac_sr, 0, sizeof heaac_sr);
    memset(heaac_halved, 0, sizeof heaac_halved);

    size_t len = 8;
    if (!rebuild_moov(moov, h, n, NULL, &len, stream_url, url_len, &local_info, heaac_sr, heaac_halved))
        return NULL;
    if (len < 8 || len > (size_t)AU_MP4_MAX_MOOV + 1024u * 1024u)
        return NULL;

    uint8_t *out = au_alloc(len);
    if (!out)
        return NULL;

    size_t at = 8;
    if (!rebuild_moov(moov, h, n, out, &at, stream_url, url_len, NULL, heaac_sr, heaac_halved) || at != len) {
        au_free(out);
        return NULL;
    }
    wr32(out, (uint32_t)at);
    memcpy(out + 4, "moov", 4);

    *out_len = len;
    if (info)
        *info = local_info;
    return out;
}

static bool has_ci_suffix(const char *s, const char *sfx)
{
    if (!s || !sfx)
        return false;
    /* Strip query / fragment before checking extension. */
    size_t slen = 0;
    while (s[slen] && s[slen] != '?' && s[slen] != '#')
        slen++;
    size_t xlen = strlen(sfx);
    if (slen < xlen)
        return false;
    return au_ieq(s + slen - xlen, xlen, sfx, xlen);
}

bool au_mp4_is_video_type(const char *mime, const char *url)
{
    if (mime && mime[0]) {
        /* Match up to ';' parameter separator. */
        size_t mlen = 0;
        while (mime[mlen] && mime[mlen] != ';' && mime[mlen] != ' ')
            mlen++;
        if (au_ieq(mime, mlen, "video/mp4", 9) || au_ieq(mime, mlen, "video/x-m4v", 11) ||
            au_ieq(mime, mlen, "video/quicktime", 15) || au_ieq(mime, mlen, "audio/mp4", 9) ||
            au_ieq(mime, mlen, "audio/x-m4a", 11))
            return true;
    }
    if (url && (has_ci_suffix(url, ".mp4") || has_ci_suffix(url, ".m4v") || has_ci_suffix(url, ".mov") ||
                has_ci_suffix(url, ".m4a")))
        return true;
    return false;
}
