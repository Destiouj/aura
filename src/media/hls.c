/* HLS (.m3u8) playlist parser and MPEG-TS (H.264 + ADTS AAC) to QuickTime 6
 * self-contained .mov remuxer. See hls.h. */
#include "hls.h"

#include "core/core.h"
#include "url/url.h"

#include <stdlib.h>
#include <string.h>

/* ---- Helpers ---- */

static bool has_ci_ext(const char *url, const char *ext)
{
    if (!url || !ext)
        return false;
    size_t n = 0;
    while (url[n] && url[n] != '?' && url[n] != '#')
        n++;
    size_t el = strlen(ext);
    if (n < el)
        return false;
    return au_ieq(url + n - el, el, ext, el);
}

bool au_hls_is_playlist(const char *mime, const char *url)
{
    if (mime && mime[0]) {
        size_t mlen = 0;
        while (mime[mlen] && mime[mlen] != ';' && mime[mlen] != ' ')
            mlen++;
        if (au_ieq(mime, mlen, "application/vnd.apple.mpegurl", 29) ||
            au_ieq(mime, mlen, "application/x-mpegurl", 21) ||
            au_ieq(mime, mlen, "audio/mpegurl", 13) ||
            au_ieq(mime, mlen, "audio/x-mpegurl", 15))
            return true;
    }
    return has_ci_ext(url, ".m3u8");
}

static char *resolve_uri(const char *base_url, const char *rel, size_t rlen)
{
    if (!rel || rlen == 0)
        return NULL;
    char *tmp = au_strndup(rel, rlen);
    if (!tmp)
        return NULL;
    char *res = au_url_resolve_str((base_url && base_url[0]) ? base_url : NULL, tmp);
    if (!res)
        return tmp;
    au_free(tmp);
    return res;
}

static bool extract_quoted_attr(const char *attrs, const char *key, char *out, size_t cap)
{
    size_t klen = strlen(key);
    const char *p = attrs;
    while ((p = strstr(p, key)) != NULL) {
        if (p != attrs && p[-1] != ',' && p[-1] != ':' && p[-1] != ' ') {
            p += klen;
            continue;
        }
        p += klen;
        if (*p != '=')
            continue;
        p++;
        if (*p == '"') {
            p++;
            const char *q = strchr(p, '"');
            if (!q)
                return false;
            size_t n = (size_t)(q - p);
            if (n >= cap)
                n = cap - 1;
            memcpy(out, p, n);
            out[n] = 0;
            return true;
        }
        const char *q = p;
        while (*q && *q != ',' && *q != ' ' && *q != '\t')
            q++;
        size_t n = (size_t)(q - p);
        if (n >= cap)
            n = cap - 1;
        memcpy(out, p, n);
        out[n] = 0;
        return true;
    }
    return false;
}

/* ---- HLS playlist parser ---- */

void au_hls_playlist_free(AuHlsPlaylist *pl)
{
    if (!pl)
        return;
    au_free(pl->best_variant_url);
    au_free(pl->map_url);
    for (int i = 0; i < pl->nsegs; i++)
        au_free(pl->segs[i].url);
    memset(pl, 0, sizeof *pl);
}

static int score_variant(uint32_t bw, uint32_t w, uint32_t h, const char *codecs)
{
    /* Reject codecs Mac OS 9 / H264 Classic 1.1 cannot decode (HEVC/VP9/AV1). */
    if (codecs && codecs[0]) {
        if (strstr(codecs, "hvc1") || strstr(codecs, "hev1") || strstr(codecs, "dvh1") ||
            strstr(codecs, "vp09") || strstr(codecs, "av01"))
            return -1000000;
    }
    /* Prefer ~270p–480p H.264 streams (ideal for PowerPC G3/G4 + H264 Classic 1.1). */
    int score = 0;
    if (codecs && strstr(codecs, "avc1"))
        score += 50000;
    if (codecs && strstr(codecs, "mp4a"))
        score += 10000;
    if (h > 0) {
        if (h >= 240 && h <= 360)
            score += 40000 - (int)(h - 240) * 20; /* sweet spot: 270p-360p */
        else if (h > 360 && h <= 480)
            score += 25000 - (int)(h - 360) * 30;
        else if (h < 240)
            score += 15000 + (int)h * 20;
        else
            score += 5000 - (int)(h - 480) * 20; /* penalize 720p/1080p */
    } else if (bw > 0) {
        /* Prefer ~400-1000 kbps when resolution isn't declared. */
        if (bw >= 300000 && bw <= 1100000)
            score += 30000 - (int)(bw / 1000);
        else if (bw < 300000)
            score += 15000 + (int)(bw / 1000);
        else
            score += 5000 - (int)(bw / 10000);
    }
    (void)w;
    return score;
}

bool au_hls_parse_playlist(const char *text, size_t len, const char *base_url, AuHlsPlaylist *out)
{
    if (!text || !len || !out)
        return false;
    memset(out, 0, sizeof *out);
    out->target_dur_s = 6;

    /* Strip optional UTF-8 BOM */
    size_t pos = 0;
    if (len >= 3 && (uint8_t)text[0] == 0xEF && (uint8_t)text[1] == 0xBB && (uint8_t)text[2] == 0xBF)
        pos = 3;

    bool saw_extm3u = false;
    bool pending_variant = false;
    int pending_vscore = -2000000;
    int best_vscore = -2000000;

    bool pending_seg = false;
    uint32_t pending_dur_ms = 0;
    uint64_t next_seq = 0;

    while (pos < len) {
        size_t eol = pos;
        while (eol < len && text[eol] != '\n' && text[eol] != '\r')
            eol++;
        size_t llen = eol - pos;
        while (llen > 0 && (text[pos] == ' ' || text[pos] == '\t')) {
            pos++;
            llen--;
        }
        while (llen > 0 && (text[pos + llen - 1] == ' ' || text[pos + llen - 1] == '\t'))
            llen--;

        if (llen > 0) {
            if (text[pos] == '#') {
                char line[512];
                size_t cl = llen < sizeof(line) - 1 ? llen : sizeof(line) - 1;
                memcpy(line, text + pos, cl);
                line[cl] = 0;

                if (strncmp(line, "#EXTM3U", 7) == 0) {
                    saw_extm3u = true;
                } else if (strncmp(line, "#EXT-X-STREAM-INF:", 18) == 0) {
                    out->is_master = true;
                    pending_variant = true;
                    char bw_s[32] = "", res_s[32] = "", cod_s[128] = "";
                    extract_quoted_attr(line + 18, "BANDWIDTH", bw_s, sizeof bw_s);
                    extract_quoted_attr(line + 18, "RESOLUTION", res_s, sizeof res_s);
                    extract_quoted_attr(line + 18, "CODECS", cod_s, sizeof cod_s);
                    uint32_t bw = (uint32_t)strtoul(bw_s, NULL, 10);
                    uint32_t w = 0, h = 0;
                    const char *x = strchr(res_s, 'x');
                    if (!x)
                        x = strchr(res_s, 'X');
                    if (x) {
                        w = (uint32_t)strtoul(res_s, NULL, 10);
                        h = (uint32_t)strtoul(x + 1, NULL, 10);
                    }
                    pending_vscore = score_variant(bw, w, h, cod_s);
                } else if (strncmp(line, "#EXT-X-TARGETDURATION:", 22) == 0) {
                    uint32_t d = (uint32_t)strtoul(line + 22, NULL, 10);
                    if (d > 0 && d < 120)
                        out->target_dur_s = d;
                } else if (strncmp(line, "#EXT-X-MEDIA-SEQUENCE:", 22) == 0) {
                    out->media_seq = (uint64_t)strtoull(line + 22, NULL, 10);
                    next_seq = out->media_seq;
                } else if (strncmp(line, "#EXT-X-ENDLIST", 14) == 0) {
                    out->is_vod = true;
                } else if (strncmp(line, "#EXT-X-KEY:", 11) == 0) {
                    char meth[32] = "";
                    if (extract_quoted_attr(line + 11, "METHOD", meth, sizeof meth) &&
                        !au_ieq(meth, strlen(meth), "NONE", 4))
                        out->encrypted = true;
                } else if (strncmp(line, "#EXT-X-MAP:", 11) == 0) {
                    char uri[384] = "";
                    if (extract_quoted_attr(line + 11, "URI", uri, sizeof uri) && uri[0] && !out->map_url)
                        out->map_url = resolve_uri(base_url, uri, strlen(uri));
                } else if (strncmp(line, "#EXTINF:", 8) == 0) {
                    double sec = strtod(line + 8, NULL);
                    if (sec < 0.0)
                        sec = 0.0;
                    pending_dur_ms = (uint32_t)(sec * 1000.0 + 0.5);
                    pending_seg = true;
                }
            } else if (pending_variant) {
                pending_variant = false;
                if (pending_vscore > best_vscore || !out->best_variant_url) {
                    char *u = resolve_uri(base_url, text + pos, llen);
                    if (u) {
                        au_free(out->best_variant_url);
                        out->best_variant_url = u;
                        best_vscore = pending_vscore;
                    }
                }
            } else if (pending_seg) {
                pending_seg = false;
                if (out->nsegs < AU_HLS_MAX_SEGS) {
                    char *u = resolve_uri(base_url, text + pos, llen);
                    if (u) {
                        AuHlsSeg *s = &out->segs[out->nsegs++];
                        s->url = u;
                        s->duration_ms = pending_dur_ms;
                        s->seq = next_seq++;
                    }
                } else {
                    /* Ring-shift for very long live playlists so we keep the latest segments */
                    au_free(out->segs[0].url);
                    memmove(&out->segs[0], &out->segs[1], sizeof(AuHlsSeg) * (AU_HLS_MAX_SEGS - 1));
                    char *u = resolve_uri(base_url, text + pos, llen);
                    if (u) {
                        AuHlsSeg *s = &out->segs[AU_HLS_MAX_SEGS - 1];
                        s->url = u;
                        s->duration_ms = pending_dur_ms;
                        s->seq = next_seq++;
                    } else {
                        out->nsegs--;
                    }
                }
            }
        }

        pos = eol;
        while (pos < len && (text[pos] == '\n' || text[pos] == '\r'))
            pos++;
    }

    if (!saw_extm3u && !out->is_master && out->nsegs == 0) {
        au_hls_playlist_free(out);
        return false;
    }
    return out->is_master ? (out->best_variant_url != NULL) : (out->nsegs > 0);
}

/* ---- Big-endian & bit-reader helpers for TS / SPS / QuickTime MOV ---- */

static void buf_u8(AuBuf *b, uint8_t v) { au_buf_append(b, &v, 1); }

static void buf_u16(AuBuf *b, uint16_t v)
{
    uint8_t d[2] = {(uint8_t)(v >> 8), (uint8_t)v};
    au_buf_append(b, d, 2);
}

static void buf_u32(AuBuf *b, uint32_t v)
{
    uint8_t d[4] = {(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v};
    au_buf_append(b, d, 4);
}

static void buf_fourcc(AuBuf *b, const char cc[4]) { au_buf_append(b, cc, 4); }

static void buf_zeros(AuBuf *b, size_t n)
{
    uint8_t z[32];
    memset(z, 0, sizeof z);
    while (n > 0) {
        size_t k = n < sizeof(z) ? n : sizeof(z);
        au_buf_append(b, z, k);
        n -= k;
    }
}

static size_t box_begin(AuBuf *b, const char cc[4])
{
    size_t off = b->len;
    buf_u32(b, 0);
    buf_fourcc(b, cc);
    return off;
}

static void box_end(AuBuf *b, size_t off)
{
    uint32_t sz = (uint32_t)(b->len - off);
    uint8_t *p = (uint8_t *)b->data + off;
    p[0] = (uint8_t)(sz >> 24);
    p[1] = (uint8_t)(sz >> 16);
    p[2] = (uint8_t)(sz >> 8);
    p[3] = (uint8_t)sz;
}

/* ---- Minimal H.264 SPS width/height parser ---- */

typedef struct BitReader {
    const uint8_t *p;
    size_t len;
    size_t bit;
} BitReader;

static uint32_t br_bits(BitReader *r, int n)
{
    uint32_t v = 0;
    for (int i = 0; i < n; i++) {
        if (r->bit >= r->len * 8)
            return v;
        v = (v << 1) | ((r->p[r->bit >> 3] >> (7 - (r->bit & 7))) & 1u);
        r->bit++;
    }
    return v;
}

static uint32_t br_ue(BitReader *r)
{
    int zeros = 0;
    while (r->bit < r->len * 8 && br_bits(r, 1) == 0 && zeros < 31)
        zeros++;
    if (zeros == 0)
        return 0;
    uint32_t rest = br_bits(r, zeros);
    return ((1u << zeros) - 1u) + rest;
}

static int32_t br_se(BitReader *r)
{
    uint32_t v = br_ue(r);
    return (v & 1u) ? (int32_t)((v + 1u) >> 1) : -(int32_t)(v >> 1);
}

static void skip_scaling_list(BitReader *r, int size)
{
    int last = 8, next = 8;
    for (int j = 0; j < size; j++) {
        if (next != 0)
            next = (last + br_se(r) + 256) % 256;
        last = (next == 0) ? last : next;
    }
}

static bool parse_sps_dims(const uint8_t *nal, size_t nal_len, uint16_t *out_w, uint16_t *out_h)
{
    if (!nal || nal_len < 5)
        return false;
    /* Strip Annex-B emulation prevention bytes (00 00 03 -> 00 00) after NAL header byte */
    uint8_t rbsp[256];
    size_t rlen = 0;
    int zeros = 0;
    for (size_t i = 1; i < nal_len && rlen < sizeof rbsp; i++) {
        uint8_t b = nal[i];
        if (zeros == 2 && b == 0x03) {
            zeros = 0;
            continue;
        }
        rbsp[rlen++] = b;
        zeros = (b == 0) ? (zeros + 1) : 0;
    }
    BitReader br = {rbsp, rlen, 0};
    uint32_t profile_idc = br_bits(&br, 8);
    br_bits(&br, 8); /* constraint flags */
    br_bits(&br, 8); /* level_idc */
    br_ue(&br);      /* seq_parameter_set_id */

    uint32_t chroma_format_idc = 1;
    if (profile_idc == 100 || profile_idc == 110 || profile_idc == 122 || profile_idc == 244 || profile_idc == 44 ||
        profile_idc == 83 || profile_idc == 86 || profile_idc == 118 || profile_idc == 128 || profile_idc == 138) {
        chroma_format_idc = br_ue(&br);
        if (chroma_format_idc == 3)
            br_bits(&br, 1); /* separate_colour_plane_flag */
        br_ue(&br);          /* bit_depth_luma_minus8 */
        br_ue(&br);          /* bit_depth_chroma_minus8 */
        br_bits(&br, 1);     /* qpprime_y_zero_transform_bypass_flag */
        if (br_bits(&br, 1)) {
            int cnt = (chroma_format_idc != 3) ? 8 : 12;
            for (int i = 0; i < cnt; i++) {
                if (br_bits(&br, 1))
                    skip_scaling_list(&br, i < 6 ? 16 : 64);
            }
        }
    }

    br_ue(&br); /* log2_max_frame_num_minus4 */
    uint32_t poc_type = br_ue(&br);
    if (poc_type == 0) {
        br_ue(&br); /* log2_max_pic_order_cnt_lsb_minus4 */
    } else if (poc_type == 1) {
        br_bits(&br, 1);
        br_se(&br);
        br_se(&br);
        uint32_t n = br_ue(&br);
        for (uint32_t i = 0; i < n && i < 256; i++)
            br_se(&br);
    }
    br_ue(&br);      /* max_num_ref_frames */
    br_bits(&br, 1); /* gaps_in_frame_num_value_allowed_flag */
    uint32_t pic_w_mbs = br_ue(&br) + 1u;
    uint32_t pic_h_map = br_ue(&br) + 1u;
    uint32_t frame_mbs_only = br_bits(&br, 1);
    if (!frame_mbs_only)
        br_bits(&br, 1); /* mb_adaptive_frame_field_flag */
    br_bits(&br, 1);     /* direct_8x8_inference_flag */

    uint32_t cl = 0, cr = 0, ct = 0, cb = 0;
    if (br_bits(&br, 1)) {
        cl = br_ue(&br);
        cr = br_ue(&br);
        ct = br_ue(&br);
        cb = br_ue(&br);
    }
    uint32_t sub_w = (chroma_format_idc == 1 || chroma_format_idc == 2) ? 2u : 1u;
    uint32_t sub_h = (chroma_format_idc == 1) ? 2u : 1u;
    uint32_t w = pic_w_mbs * 16u;
    uint32_t h = (2u - frame_mbs_only) * pic_h_map * 16u;
    uint32_t cx = (cl + cr) * sub_w;
    uint32_t cy = (ct + cb) * sub_h * (2u - frame_mbs_only);
    if (cx < w)
        w -= cx;
    if (cy < h)
        h -= cy;
    if (w < 16 || h < 16 || w > 4096 || h > 4096)
        return false;
    *out_w = (uint16_t)w;
    *out_h = (uint16_t)h;
    return true;
}

/* ---- MPEG-TS Demuxer + QuickTime 6 MOV Remuxer ---- */

typedef struct TsVideoSample {
    uint32_t size;
    int64_t pts;
    int64_t dts;
    bool is_idr;
} TsVideoSample;

typedef struct TsDemux {
    uint16_t pmt_pid;
    uint16_t vid_pid;
    uint16_t aud_pid;

    AuBuf v_pes;
    bool v_in_pes;
    AuBuf a_pes;
    bool a_in_pes;

    /* Collected video samples (AVCC length-prefixed) */
    AuBuf v_mdat;
    TsVideoSample *v_samps;
    uint32_t v_count;
    uint32_t v_cap;
    uint8_t sps[256];
    size_t sps_len;
    uint8_t pps[256];
    size_t pps_len;
    uint16_t width;
    uint16_t height;

    /* Collected raw ADTS-stripped AAC frames */
    AuBuf a_raw_stream; /* accumulated ADTS stream across PES packets */
    AuBuf a_mdat;
    uint32_t *a_sizes;
    uint32_t a_count;
    uint32_t a_cap;
    uint32_t a_sr;
    uint8_t a_sr_idx;
    uint8_t a_ch;
    uint8_t a_aot;
    bool a_have_pts;
    int64_t a_first_pts;
} TsDemux;

static int64_t parse_pes_ts(const uint8_t *p)
{
    int64_t a = (int64_t)((p[0] >> 1) & 0x07);
    int64_t b = (int64_t)p[1];
    int64_t c = (int64_t)((p[2] >> 1) & 0x7F);
    int64_t d = (int64_t)p[3];
    int64_t e = (int64_t)((p[4] >> 1) & 0x7F);
    return (a << 30) | (b << 22) | (c << 15) | (d << 7) | e;
}

static void flush_video_pes(TsDemux *dm)
{
    if (!dm->v_in_pes || dm->v_pes.len < 9) {
        dm->v_pes.len = 0;
        dm->v_in_pes = false;
        return;
    }
    const uint8_t *p = (const uint8_t *)dm->v_pes.data;
    size_t len = dm->v_pes.len;
    if (p[0] != 0x00 || p[1] != 0x00 || p[2] != 0x01) {
        dm->v_pes.len = 0;
        dm->v_in_pes = false;
        return;
    }
    uint8_t flags = p[7];
    uint8_t hdr_len = p[8];
    size_t pay_off = 9u + hdr_len;
    if (pay_off >= len) {
        dm->v_pes.len = 0;
        dm->v_in_pes = false;
        return;
    }

    int64_t pts = -1, dts = -1;
    if ((flags & 0xC0u) == 0xC0u && hdr_len >= 10) {
        pts = parse_pes_ts(p + 9);
        dts = parse_pes_ts(p + 14);
    } else if ((flags & 0x80u) == 0x80u && hdr_len >= 5) {
        pts = parse_pes_ts(p + 9);
        dts = pts;
    }

    /* Convert Annex-B NAL units into 4-byte length-prefixed AVCC sample */
    const uint8_t *es = p + pay_off;
    size_t es_len = len - pay_off;
    size_t mdat_start = dm->v_mdat.len;
    bool is_idr = false;

    size_t i = 0;
    while (i + 3 < es_len) {
        /* Find start code 00 00 01 or 00 00 00 01 */
        size_t sc_len = 0;
        if (es[i] == 0 && es[i + 1] == 0 && es[i + 2] == 1)
            sc_len = 3;
        else if (i + 4 <= es_len && es[i] == 0 && es[i + 1] == 0 && es[i + 2] == 0 && es[i + 3] == 1)
            sc_len = 4;
        if (sc_len == 0) {
            i++;
            continue;
        }
        size_t nal_start = i + sc_len;
        size_t j = nal_start;
        while (j + 2 < es_len) {
            if (es[j] == 0 && es[j + 1] == 0 && (es[j + 2] == 1 || (j + 3 < es_len && es[j + 2] == 0 && es[j + 3] == 1)))
                break;
            j++;
        }
        if (j + 2 >= es_len)
            j = es_len;
        size_t nal_len = j - nal_start;
        if (nal_len > 0) {
            uint8_t ntype = es[nal_start] & 0x1Fu;
            if (ntype == 7) {
                if (dm->sps_len == 0 && nal_len <= sizeof dm->sps) {
                    memcpy(dm->sps, es + nal_start, nal_len);
                    dm->sps_len = nal_len;
                    parse_sps_dims(dm->sps, dm->sps_len, &dm->width, &dm->height);
                }
            } else if (ntype == 8) {
                if (dm->pps_len == 0 && nal_len <= sizeof dm->pps) {
                    memcpy(dm->pps, es + nal_start, nal_len);
                    dm->pps_len = nal_len;
                }
            } else if (ntype != 9 && ntype != 12) {
                if (ntype == 5)
                    is_idr = true;
                buf_u32(&dm->v_mdat, (uint32_t)nal_len);
                au_buf_append(&dm->v_mdat, es + nal_start, nal_len);
            }
        }
        i = j;
    }

    size_t samp_sz = dm->v_mdat.len - mdat_start;
    if (samp_sz > 0) {
        if (dm->v_count >= dm->v_cap) {
            uint32_t ncap = dm->v_cap ? dm->v_cap * 2u : 256u;
            TsVideoSample *ns = au_alloc(ncap * sizeof(TsVideoSample));
            if (dm->v_samps) {
                memcpy(ns, dm->v_samps, dm->v_count * sizeof(TsVideoSample));
                au_free(dm->v_samps);
            }
            dm->v_samps = ns;
            dm->v_cap = ncap;
        }
        TsVideoSample *s = &dm->v_samps[dm->v_count++];
        s->size = (uint32_t)samp_sz;
        s->pts = pts;
        s->dts = dts;
        s->is_idr = is_idr;
    }

    dm->v_pes.len = 0;
    dm->v_in_pes = false;
}

static void flush_audio_pes(TsDemux *dm)
{
    if (!dm->a_in_pes || dm->a_pes.len < 9) {
        dm->a_pes.len = 0;
        dm->a_in_pes = false;
        return;
    }
    const uint8_t *p = (const uint8_t *)dm->a_pes.data;
    size_t len = dm->a_pes.len;
    if (p[0] == 0x00 && p[1] == 0x00 && p[2] == 0x01) {
        uint8_t flags = p[7];
        uint8_t hdr_len = p[8];
        size_t pay_off = 9u + hdr_len;
        if (pay_off < len) {
            if (!dm->a_have_pts && (flags & 0x80u) && hdr_len >= 5) {
                dm->a_first_pts = parse_pes_ts(p + 9);
                dm->a_have_pts = true;
            }
            au_buf_append(&dm->a_raw_stream, p + pay_off, len - pay_off);
        }
    }
    dm->a_pes.len = 0;
    dm->a_in_pes = false;
}

static void parse_adts_stream(TsDemux *dm)
{
    static const uint32_t kSr[16] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050,
                                     16000, 12000, 11025, 8000,  7350,  0,     0,     0};
    const uint8_t *d = (const uint8_t *)dm->a_raw_stream.data;
    size_t n = dm->a_raw_stream.len;
    size_t off = 0;
    while (off + 7 <= n) {
        if (d[off] != 0xFFu || (d[off + 1] & 0xF0u) != 0xF0u) {
            off++;
            continue;
        }
        bool no_crc = (d[off + 1] & 0x01u) != 0;
        size_t hlen = no_crc ? 7u : 9u;
        uint8_t profile_m1 = (uint8_t)((d[off + 2] >> 6) & 0x03u);
        uint8_t sr_idx = (uint8_t)((d[off + 2] >> 2) & 0x0Fu);
        uint8_t ch = (uint8_t)(((d[off + 2] & 0x01u) << 2) | ((d[off + 3] >> 6) & 0x03u));
        uint32_t flen = ((uint32_t)(d[off + 3] & 0x03u) << 11) | ((uint32_t)d[off + 4] << 3) |
                        ((uint32_t)(d[off + 5] >> 5) & 0x07u);
        if (flen <= hlen || off + flen > n || kSr[sr_idx] == 0) {
            off++;
            continue;
        }
        if (dm->a_sr == 0) {
            dm->a_sr = kSr[sr_idx];
            dm->a_sr_idx = sr_idx;
            dm->a_ch = ch ? ch : 2;
            dm->a_aot = (uint8_t)(profile_m1 + 1u);
            if (dm->a_aot != 2)
                dm->a_aot = 2; /* AAC-LC for QuickTime 6 */
        }
        uint32_t pay_len = (uint32_t)(flen - hlen);
        au_buf_append(&dm->a_mdat, d + off + hlen, pay_len);
        if (dm->a_count >= dm->a_cap) {
            uint32_t ncap = dm->a_cap ? dm->a_cap * 2u : 256u;
            uint32_t *ns = au_alloc(ncap * sizeof(uint32_t));
            if (dm->a_sizes) {
                memcpy(ns, dm->a_sizes, dm->a_count * sizeof(uint32_t));
                au_free(dm->a_sizes);
            }
            dm->a_sizes = ns;
            dm->a_cap = ncap;
        }
        dm->a_sizes[dm->a_count++] = pay_len;
        off += flen;
    }
}

static void parse_pat(TsDemux *dm, const uint8_t *pay, size_t len)
{
    if (len < 1)
        return;
    size_t off = 1u + pay[0]; /* skip pointer_field */
    if (off + 8 > len || pay[off] != 0x00)
        return;
    uint16_t sec_len = (uint16_t)(((pay[off + 1] & 0x0Fu) << 8) | pay[off + 2]);
    size_t end = off + 3u + sec_len;
    if (end > len)
        end = len;
    if (end >= 4)
        end -= 4; /* CRC32 */
    for (size_t i = off + 8u; i + 4 <= end; i += 4) {
        uint16_t prog = (uint16_t)((pay[i] << 8) | pay[i + 1]);
        uint16_t pid = (uint16_t)(((pay[i + 2] & 0x1Fu) << 8) | pay[i + 3]);
        if (prog != 0 && dm->pmt_pid == 0) {
            dm->pmt_pid = pid;
            break;
        }
    }
}

static void parse_pmt(TsDemux *dm, const uint8_t *pay, size_t len)
{
    if (len < 1)
        return;
    size_t off = 1u + pay[0];
    if (off + 12 > len || pay[off] != 0x02)
        return;
    uint16_t sec_len = (uint16_t)(((pay[off + 1] & 0x0Fu) << 8) | pay[off + 2]);
    size_t end = off + 3u + sec_len;
    if (end > len)
        end = len;
    if (end >= 4)
        end -= 4;
    uint16_t prog_info_len = (uint16_t)(((pay[off + 10] & 0x0Fu) << 8) | pay[off + 11]);
    size_t i = off + 12u + prog_info_len;
    while (i + 5 <= end) {
        uint8_t stype = pay[i];
        uint16_t epid = (uint16_t)(((pay[i + 1] & 0x1Fu) << 8) | pay[i + 2]);
        uint16_t es_info_len = (uint16_t)(((pay[i + 3] & 0x0Fu) << 8) | pay[i + 4]);
        if (stype == 0x1B && dm->vid_pid == 0) /* H.264 */
            dm->vid_pid = epid;
        else if (stype == 0x0F && dm->aud_pid == 0) /* ADTS AAC */
            dm->aud_pid = epid;
        i += 5u + es_info_len;
    }
}

static void write_matrix(AuBuf *b)
{
    /* Standard identity 3x3 fixed-point matrix */
    buf_u32(b, 0x00010000u);
    buf_u32(b, 0);
    buf_u32(b, 0);
    buf_u32(b, 0);
    buf_u32(b, 0x00010000u);
    buf_u32(b, 0);
    buf_u32(b, 0);
    buf_u32(b, 0);
    buf_u32(b, 0x40000000u);
}

static void write_dinf_alis(AuBuf *b)
{
    size_t dinf = box_begin(b, "dinf");
    size_t dref = box_begin(b, "dref");
    buf_u32(b, 0); /* version + flags */
    buf_u32(b, 1); /* entry count */
    buf_u32(b, 12);
    buf_fourcc(b, "alis");
    buf_u32(b, 1); /* self-contained flag */
    box_end(b, dref);
    box_end(b, dinf);
}

static void write_hdlr(AuBuf *b, const char type[4], const char sub[4], const char *name)
{
    size_t h = box_begin(b, "hdlr");
    buf_u32(b, 0);
    buf_fourcc(b, type);
    buf_fourcc(b, sub);
    buf_zeros(b, 12);
    size_t nl = strlen(name);
    buf_u8(b, (uint8_t)nl);
    au_buf_append(b, name, nl);
    box_end(b, h);
}

uint8_t *au_ts_to_mov(const uint8_t *ts, size_t ts_len, size_t *out_len, AuTsMovInfo *info)
{
    if (out_len)
        *out_len = 0;
    if (info)
        memset(info, 0, sizeof *info);
    if (!ts || ts_len < 188)
        return NULL;

    /* Find first 0x47 sync byte aligned to 188-byte packets */
    size_t start = 0;
    while (start + 188 <= ts_len) {
        if (ts[start] == 0x47 && (start + 376 > ts_len || ts[start + 188] == 0x47))
            break;
        start++;
    }
    if (start + 188 > ts_len)
        return NULL;

    TsDemux dm;
    memset(&dm, 0, sizeof dm);
    au_buf_init(&dm.v_pes);
    au_buf_init(&dm.a_pes);
    au_buf_init(&dm.v_mdat);
    au_buf_init(&dm.a_raw_stream);
    au_buf_init(&dm.a_mdat);

    /* Pass 1: discover PAT/PMT if present (scan first 64 packets) */
    for (size_t off = start, k = 0; off + 188 <= ts_len && k < 64; off += 188, k++) {
        const uint8_t *pkt = ts + off;
        if (pkt[0] != 0x47)
            continue;
        bool pusi = (pkt[1] & 0x40u) != 0;
        uint16_t pid = (uint16_t)(((pkt[1] & 0x1Fu) << 8) | pkt[2]);
        uint8_t afc = (uint8_t)((pkt[3] >> 4) & 0x03u);
        if (!(afc & 1u))
            continue;
        size_t pay = 4;
        if (afc & 2u) {
            pay += 1u + pkt[4];
            if (pay >= 188)
                continue;
        }
        if (pid == 0 && pusi)
            parse_pat(&dm, pkt + pay, 188 - pay);
        else if (dm.pmt_pid && pid == dm.pmt_pid && pusi)
            parse_pmt(&dm, pkt + pay, 188 - pay);
    }

    /* Pass 2: demux video + audio PES packets */
    for (size_t off = start; off + 188 <= ts_len; off += 188) {
        const uint8_t *pkt = ts + off;
        if (pkt[0] != 0x47)
            continue;
        bool pusi = (pkt[1] & 0x40u) != 0;
        uint16_t pid = (uint16_t)(((pkt[1] & 0x1Fu) << 8) | pkt[2]);
        uint8_t afc = (uint8_t)((pkt[3] >> 4) & 0x03u);
        if (!(afc & 1u))
            continue;
        size_t pay = 4;
        if (afc & 2u) {
            pay += 1u + pkt[4];
            if (pay >= 188)
                continue;
        }
        const uint8_t *pd = pkt + pay;
        size_t plen = 188 - pay;

        if (pid == 0 && pusi && dm.pmt_pid == 0) {
            parse_pat(&dm, pd, plen);
            continue;
        }
        if (dm.pmt_pid && pid == dm.pmt_pid && pusi && (dm.vid_pid == 0 || dm.aud_pid == 0)) {
            parse_pmt(&dm, pd, plen);
            continue;
        }

        /* Fallback PID detection if PAT/PMT absent */
        if (pusi && plen >= 4 && pd[0] == 0 && pd[1] == 0 && pd[2] == 1) {
            if (dm.vid_pid == 0 && pd[3] >= 0xE0 && pd[3] <= 0xEF)
                dm.vid_pid = pid;
            else if (dm.aud_pid == 0 && pd[3] >= 0xC0 && pd[3] <= 0xDF)
                dm.aud_pid = pid;
        }

        if (dm.vid_pid && pid == dm.vid_pid) {
            if (pusi) {
                flush_video_pes(&dm);
                dm.v_in_pes = true;
            }
            if (dm.v_in_pes)
                au_buf_append(&dm.v_pes, pd, plen);
        } else if (dm.aud_pid && pid == dm.aud_pid) {
            if (pusi) {
                flush_audio_pes(&dm);
                dm.a_in_pes = true;
            }
            if (dm.a_in_pes)
                au_buf_append(&dm.a_pes, pd, plen);
        }
    }
    flush_video_pes(&dm);
    flush_audio_pes(&dm);
    parse_adts_stream(&dm);

    bool has_vid = (dm.v_count > 0 && dm.sps_len >= 4 && dm.pps_len > 0 && dm.v_mdat.len > 0);
    bool has_aud = (dm.a_count > 0 && dm.a_sr > 0 && dm.a_mdat.len > 0);
    if (!has_vid && !has_aud) {
        au_buf_free(&dm.v_pes);
        au_buf_free(&dm.a_pes);
        au_buf_free(&dm.v_mdat);
        au_buf_free(&dm.a_raw_stream);
        au_buf_free(&dm.a_mdat);
        au_free(dm.v_samps);
        au_free(dm.a_sizes);
        return NULL;
    }

    uint16_t vw = dm.width ? dm.width : 480;
    uint16_t vh = dm.height ? dm.height : 270;

    /* Compute video durations (90 kHz timescale) and optional ctts */
    uint32_t *v_deltas = NULL;
    int64_t *v_ctts = NULL;
    uint32_t v_dur_90k = 0;
    bool need_ctts = false;
    int64_t min_ctts = 0;

    if (has_vid) {
        v_deltas = au_alloc(dm.v_count * sizeof(uint32_t));
        v_ctts = au_alloc(dm.v_count * sizeof(int64_t));
        uint32_t def_delta = 3600; /* 25 fps fallback */
        for (uint32_t i = 0; i < dm.v_count; i++) {
            uint32_t d = def_delta;
            if (i + 1 < dm.v_count && dm.v_samps[i].dts >= 0 && dm.v_samps[i + 1].dts >= 0) {
                int64_t diff = dm.v_samps[i + 1].dts - dm.v_samps[i].dts;
                if (diff < 0)
                    diff += (1LL << 33);
                if (diff > 0 && diff < 90000) {
                    d = (uint32_t)diff;
                    def_delta = d;
                }
            }
            v_deltas[i] = d;
            v_dur_90k += d;

            int64_t co = 0;
            if (dm.v_samps[i].pts >= 0 && dm.v_samps[i].dts >= 0) {
                co = dm.v_samps[i].pts - dm.v_samps[i].dts;
                if (co < -(1LL << 32))
                    co += (1LL << 33);
                else if (co > (1LL << 32))
                    co -= (1LL << 33);
                if (co < -90000 || co > 90000)
                    co = 0;
            }
            v_ctts[i] = co;
            if (co != 0)
                need_ctts = true;
            if (co < min_ctts)
                min_ctts = co;
        }
    }

    uint32_t a_dur_sr = has_aud ? dm.a_count * 1024u : 0;
    uint32_t a_dur_90k = has_aud ? (uint32_t)(((uint64_t)a_dur_sr * 90000ull) / dm.a_sr) : 0;
    uint32_t movie_dur_90k = v_dur_90k > a_dur_90k ? v_dur_90k : a_dur_90k;
    if (movie_dur_90k == 0)
        movie_dur_90k = 90000;

    /* Assemble self-contained QuickTime 6 .mov:
     *   [0..19]   ftyp ('qt  ', 20 bytes)
     *   [20..27]  mdat header (8 bytes)
     *   [28..]    video mdat (v_mdat.len), then audio mdat (a_mdat.len)
     *   [..]      moov
     */
    AuBuf mov;
    au_buf_init(&mov);
    size_t v_mdat_off = 28;
    size_t a_mdat_off = 28 + (has_vid ? dm.v_mdat.len : 0);
    uint32_t mdat_total = (uint32_t)(8u + (has_vid ? dm.v_mdat.len : 0) + (has_aud ? dm.a_mdat.len : 0));

    /* ftyp (20 bytes) */
    buf_u32(&mov, 20);
    buf_fourcc(&mov, "ftyp");
    buf_fourcc(&mov, "qt  ");
    buf_u32(&mov, 0x20050300u);
    buf_fourcc(&mov, "qt  ");

    /* mdat */
    buf_u32(&mov, mdat_total);
    buf_fourcc(&mov, "mdat");
    if (has_vid)
        au_buf_append(&mov, dm.v_mdat.data, dm.v_mdat.len);
    if (has_aud)
        au_buf_append(&mov, dm.a_mdat.data, dm.a_mdat.len);

    /* moov */
    size_t moov = box_begin(&mov, "moov");

    /* mvhd (108 bytes) */
    size_t mvhd = box_begin(&mov, "mvhd");
    buf_u32(&mov, 0); /* version 0 */
    buf_u32(&mov, 0); /* creation */
    buf_u32(&mov, 0); /* modification */
    buf_u32(&mov, 90000);
    buf_u32(&mov, movie_dur_90k);
    buf_u32(&mov, 0x00010000u); /* rate 1.0 */
    buf_u16(&mov, 0x0100u);     /* volume 1.0 */
    buf_zeros(&mov, 10);
    write_matrix(&mov);
    buf_zeros(&mov, 24);
    buf_u32(&mov, (has_vid && has_aud) ? 3u : 2u); /* next_track_id */
    box_end(&mov, mvhd);

    uint32_t next_tid = 1;

    /* Video track */
    if (has_vid) {
        size_t trak = box_begin(&mov, "trak");

        size_t tkhd = box_begin(&mov, "tkhd");
        buf_u32(&mov, 0x0000000Fu); /* enabled | in_movie | in_preview | in_poster */
        buf_u32(&mov, 0);
        buf_u32(&mov, 0);
        buf_u32(&mov, next_tid++);
        buf_u32(&mov, 0);
        buf_u32(&mov, v_dur_90k);
        buf_zeros(&mov, 8);
        buf_u16(&mov, 0); /* layer */
        buf_u16(&mov, 0); /* alt group */
        buf_u16(&mov, 0); /* volume */
        buf_u16(&mov, 0);
        write_matrix(&mov);
        buf_u32(&mov, (uint32_t)vw << 16);
        buf_u32(&mov, (uint32_t)vh << 16);
        box_end(&mov, tkhd);

        size_t mdia = box_begin(&mov, "mdia");
        size_t mdhd = box_begin(&mov, "mdhd");
        buf_u32(&mov, 0);
        buf_u32(&mov, 0);
        buf_u32(&mov, 0);
        buf_u32(&mov, 90000);
        buf_u32(&mov, v_dur_90k);
        buf_u16(&mov, 0);
        buf_u16(&mov, 0);
        box_end(&mov, mdhd);

        write_hdlr(&mov, "mhlr", "vide", "VideoHandler");

        size_t minf = box_begin(&mov, "minf");
        size_t vmhd = box_begin(&mov, "vmhd");
        buf_u32(&mov, 1); /* flags=1 */
        buf_u16(&mov, 0);
        buf_u16(&mov, 0);
        buf_u16(&mov, 0);
        buf_u16(&mov, 0);
        box_end(&mov, vmhd);

        write_hdlr(&mov, "dhlr", "alis", "DataHandler");
        write_dinf_alis(&mov);

        size_t stbl = box_begin(&mov, "stbl");

        /* stsd -> avc1 + avcC */
        size_t stsd = box_begin(&mov, "stsd");
        buf_u32(&mov, 0);
        buf_u32(&mov, 1);
        size_t avc1 = box_begin(&mov, "avc1");
        buf_zeros(&mov, 6);
        buf_u16(&mov, 1); /* data_ref_index */
        buf_u16(&mov, 0); /* version */
        buf_u16(&mov, 0); /* revision */
        buf_zeros(&mov, 12);
        buf_u16(&mov, vw);
        buf_u16(&mov, vh);
        buf_u32(&mov, 0x00480000u); /* 72 dpi */
        buf_u32(&mov, 0x00480000u);
        buf_u32(&mov, 0);
        buf_u16(&mov, 1); /* frame count */
        buf_zeros(&mov, 32); /* compressor name */
        buf_u16(&mov, 24);
        buf_u16(&mov, 0xFFFFu);

        size_t avcc = box_begin(&mov, "avcC");
        buf_u8(&mov, 1);          /* configurationVersion */
        buf_u8(&mov, dm.sps[1]);  /* AVCProfileIndication */
        buf_u8(&mov, dm.sps[2]);  /* profile_compatibility */
        buf_u8(&mov, dm.sps[3]);  /* AVCLevelIndication */
        buf_u8(&mov, 0xFFu);      /* lengthSizeMinusOne = 3 (4-byte NAL lengths) */
        buf_u8(&mov, 0xE1u);      /* numOfSequenceParameterSets = 1 */
        buf_u16(&mov, (uint16_t)dm.sps_len);
        au_buf_append(&mov, dm.sps, dm.sps_len);
        buf_u8(&mov, 1);          /* numOfPictureParameterSets = 1 */
        buf_u16(&mov, (uint16_t)dm.pps_len);
        au_buf_append(&mov, dm.pps, dm.pps_len);
        box_end(&mov, avcc);
        box_end(&mov, avc1);
        box_end(&mov, stsd);

        /* stts (RLE compressed) */
        size_t stts = box_begin(&mov, "stts");
        buf_u32(&mov, 0);
        size_t stts_cnt_off = mov.len;
        buf_u32(&mov, 0);
        uint32_t stts_entries = 0;
        for (uint32_t i = 0; i < dm.v_count;) {
            uint32_t d = v_deltas[i], run = 1;
            while (i + run < dm.v_count && v_deltas[i + run] == d)
                run++;
            buf_u32(&mov, run);
            buf_u32(&mov, d);
            stts_entries++;
            i += run;
        }
        {
            uint8_t *cp = (uint8_t *)mov.data + stts_cnt_off;
            cp[0] = (uint8_t)(stts_entries >> 24);
            cp[1] = (uint8_t)(stts_entries >> 16);
            cp[2] = (uint8_t)(stts_entries >> 8);
            cp[3] = (uint8_t)stts_entries;
        }
        box_end(&mov, stts);

        /* ctts (if B-frames present) */
        if (need_ctts) {
            size_t ctts = box_begin(&mov, "ctts");
            buf_u32(&mov, 0);
            size_t ctts_cnt_off = mov.len;
            buf_u32(&mov, 0);
            uint32_t ctts_entries = 0;
            for (uint32_t i = 0; i < dm.v_count;) {
                uint32_t off_v = (uint32_t)(v_ctts[i] - min_ctts);
                uint32_t run = 1;
                while (i + run < dm.v_count && (uint32_t)(v_ctts[i + run] - min_ctts) == off_v)
                    run++;
                buf_u32(&mov, run);
                buf_u32(&mov, off_v);
                ctts_entries++;
                i += run;
            }
            {
                uint8_t *cp = (uint8_t *)mov.data + ctts_cnt_off;
                cp[0] = (uint8_t)(ctts_entries >> 24);
                cp[1] = (uint8_t)(ctts_entries >> 16);
                cp[2] = (uint8_t)(ctts_entries >> 8);
                cp[3] = (uint8_t)ctts_entries;
            }
            box_end(&mov, ctts);
        }

        /* stss (IDR keyframes) */
        uint32_t idr_cnt = 0;
        for (uint32_t i = 0; i < dm.v_count; i++)
            if (dm.v_samps[i].is_idr)
                idr_cnt++;
        if (idr_cnt > 0 && idr_cnt < dm.v_count) {
            size_t stss = box_begin(&mov, "stss");
            buf_u32(&mov, 0);
            buf_u32(&mov, idr_cnt);
            for (uint32_t i = 0; i < dm.v_count; i++)
                if (dm.v_samps[i].is_idr)
                    buf_u32(&mov, i + 1u);
            box_end(&mov, stss);
        }

        /* stsc: 1 contiguous chunk containing all video samples */
        size_t stsc = box_begin(&mov, "stsc");
        buf_u32(&mov, 0);
        buf_u32(&mov, 1);
        buf_u32(&mov, 1);
        buf_u32(&mov, dm.v_count);
        buf_u32(&mov, 1);
        box_end(&mov, stsc);

        /* stsz */
        size_t stsz = box_begin(&mov, "stsz");
        buf_u32(&mov, 0);
        buf_u32(&mov, 0);
        buf_u32(&mov, dm.v_count);
        for (uint32_t i = 0; i < dm.v_count; i++)
            buf_u32(&mov, dm.v_samps[i].size);
        box_end(&mov, stsz);

        /* stco */
        size_t stco = box_begin(&mov, "stco");
        buf_u32(&mov, 0);
        buf_u32(&mov, 1);
        buf_u32(&mov, (uint32_t)v_mdat_off);
        box_end(&mov, stco);

        box_end(&mov, stbl);
        box_end(&mov, minf);
        box_end(&mov, mdia);
        box_end(&mov, trak);
    }

    /* Audio track (QuickTime 6 v1 mp4a + wave/frma/esds) */
    if (has_aud) {
        size_t trak = box_begin(&mov, "trak");

        size_t tkhd = box_begin(&mov, "tkhd");
        buf_u32(&mov, 0x0000000Fu);
        buf_u32(&mov, 0);
        buf_u32(&mov, 0);
        buf_u32(&mov, next_tid++);
        buf_u32(&mov, 0);
        buf_u32(&mov, a_dur_90k);
        buf_zeros(&mov, 8);
        buf_u16(&mov, 0);
        buf_u16(&mov, 1);       /* alt group */
        buf_u16(&mov, 0x0100u); /* volume 1.0 */
        buf_u16(&mov, 0);
        write_matrix(&mov);
        buf_u32(&mov, 0);
        buf_u32(&mov, 0);
        box_end(&mov, tkhd);

        size_t mdia = box_begin(&mov, "mdia");
        size_t mdhd = box_begin(&mov, "mdhd");
        buf_u32(&mov, 0);
        buf_u32(&mov, 0);
        buf_u32(&mov, 0);
        buf_u32(&mov, dm.a_sr);
        buf_u32(&mov, a_dur_sr);
        buf_u16(&mov, 0);
        buf_u16(&mov, 0);
        box_end(&mov, mdhd);

        write_hdlr(&mov, "mhlr", "soun", "SoundHandler");

        size_t minf = box_begin(&mov, "minf");
        size_t smhd = box_begin(&mov, "smhd");
        buf_u32(&mov, 0);
        buf_u16(&mov, 0);
        buf_u16(&mov, 0);
        box_end(&mov, smhd);

        write_hdlr(&mov, "dhlr", "alis", "DataHandler");
        write_dinf_alis(&mov);

        size_t stbl = box_begin(&mov, "stbl");

        /* QuickTime 6 v1 mp4a + wave(frma + mp4a + esds + term) */
        size_t stsd = box_begin(&mov, "stsd");
        buf_u32(&mov, 0);
        buf_u32(&mov, 1);
        size_t mp4a = box_begin(&mov, "mp4a");
        buf_zeros(&mov, 6);
        buf_u16(&mov, 1);                /* data_ref_index */
        buf_u16(&mov, 1);                /* QuickTime sound version 1 */
        buf_u16(&mov, 0);                /* revision */
        buf_u32(&mov, 0);                /* vendor */
        buf_u16(&mov, dm.a_ch);          /* channels */
        buf_u16(&mov, 16);               /* sample size */
        buf_u16(&mov, 0xFFFEu);          /* compressionID = -2 (variable) */
        buf_u16(&mov, 0);                /* packet size */
        buf_u32(&mov, dm.a_sr << 16);    /* 16.16 fixed sample rate */
        buf_u32(&mov, 1024);             /* samplesPerPacket */
        buf_u32(&mov, 0);                /* bytesPerPacket */
        buf_u32(&mov, 0);                /* bytesPerFrame */
        buf_u32(&mov, 2);                /* bytesPerSample */

        size_t wave = box_begin(&mov, "wave");
        buf_u32(&mov, 12);
        buf_fourcc(&mov, "frma");
        buf_fourcc(&mov, "mp4a");
        buf_u32(&mov, 12);
        buf_fourcc(&mov, "mp4a");
        buf_u32(&mov, 0);

        /* 39-byte esds with 2-byte AAC-LC AudioSpecificConfig */
        uint8_t asc0 = (uint8_t)((dm.a_aot << 3) | (dm.a_sr_idx >> 1));
        uint8_t asc1 = (uint8_t)(((dm.a_sr_idx & 1u) << 7) | (dm.a_ch << 3));
        buf_u32(&mov, 39);
        buf_fourcc(&mov, "esds");
        buf_u32(&mov, 0);     /* version + flags */
        buf_u8(&mov, 0x03);   /* ES_DescrTag */
        buf_u8(&mov, 25);     /* length */
        buf_u16(&mov, 2);     /* ES_ID */
        buf_u8(&mov, 0x00);   /* flags */
        buf_u8(&mov, 0x04);   /* DecoderConfigDescrTag */
        buf_u8(&mov, 17);     /* length */
        buf_u8(&mov, 0x40);   /* MPEG-4 Audio */
        buf_u8(&mov, 0x15);   /* AudioStream */
        buf_u8(&mov, 0x00);
        buf_u8(&mov, 0x00);
        buf_u8(&mov, 0x00);   /* bufferSizeDB */
        buf_u32(&mov, 128000);
        buf_u32(&mov, 64000);
        buf_u8(&mov, 0x05);   /* DecSpecificInfoTag */
        buf_u8(&mov, 2);
        buf_u8(&mov, asc0);
        buf_u8(&mov, asc1);
        buf_u8(&mov, 0x06);   /* SLConfigDescrTag */
        buf_u8(&mov, 1);
        buf_u8(&mov, 0x02);

        buf_u32(&mov, 8);
        buf_u32(&mov, 0); /* wave terminator */
        box_end(&mov, wave);
        box_end(&mov, mp4a);
        box_end(&mov, stsd);

        /* stts: 1 entry for all AAC frames (1024 samples each) */
        size_t stts = box_begin(&mov, "stts");
        buf_u32(&mov, 0);
        buf_u32(&mov, 1);
        buf_u32(&mov, dm.a_count);
        buf_u32(&mov, 1024);
        box_end(&mov, stts);

        /* Chunk AAC frames into ~1 s (48-frame) groups so Classic Mac OS 9
         * Sound Manager buffers stay well below 64 KB. */
        enum { kAacSpc = 48u };
        uint32_t a_nchunks = (dm.a_count + kAacSpc - 1u) / kAacSpc;
        uint32_t a_tail = dm.a_count - (a_nchunks - 1u) * kAacSpc;

        size_t stsc = box_begin(&mov, "stsc");
        buf_u32(&mov, 0);
        if (a_nchunks <= 1u || a_tail == kAacSpc) {
            buf_u32(&mov, 1);
            buf_u32(&mov, 1);
            buf_u32(&mov, a_nchunks <= 1u ? dm.a_count : kAacSpc);
            buf_u32(&mov, 1);
        } else {
            buf_u32(&mov, 2);
            buf_u32(&mov, 1);
            buf_u32(&mov, kAacSpc);
            buf_u32(&mov, 1);
            buf_u32(&mov, a_nchunks);
            buf_u32(&mov, a_tail);
            buf_u32(&mov, 1);
        }
        box_end(&mov, stsc);

        /* stsz */
        size_t stsz = box_begin(&mov, "stsz");
        buf_u32(&mov, 0);
        buf_u32(&mov, 0);
        buf_u32(&mov, dm.a_count);
        for (uint32_t i = 0; i < dm.a_count; i++)
            buf_u32(&mov, dm.a_sizes[i]);
        box_end(&mov, stsz);

        /* stco */
        size_t stco = box_begin(&mov, "stco");
        buf_u32(&mov, 0);
        buf_u32(&mov, a_nchunks);
        uint32_t run_off = (uint32_t)a_mdat_off;
        for (uint32_t i = 0; i < dm.a_count; i++) {
            if ((i % kAacSpc) == 0)
                buf_u32(&mov, run_off);
            run_off += dm.a_sizes[i];
        }
        box_end(&mov, stco);

        box_end(&mov, stbl);
        box_end(&mov, minf);
        box_end(&mov, mdia);
        box_end(&mov, trak);
    }

    box_end(&mov, moov);

    if (info) {
        info->width = has_vid ? vw : 0;
        info->height = has_vid ? vh : 0;
        info->video_frames = has_vid ? dm.v_count : 0;
        info->audio_frames = has_aud ? dm.a_count : 0;
        info->audio_sr = has_aud ? dm.a_sr : 0;
        info->audio_ch = has_aud ? dm.a_ch : 0;
        info->duration_ms = (uint32_t)((uint64_t)movie_dur_90k / 90u);
    }

    au_free(v_deltas);
    au_free(v_ctts);
    au_buf_free(&dm.v_pes);
    au_buf_free(&dm.a_pes);
    au_buf_free(&dm.v_mdat);
    au_buf_free(&dm.a_raw_stream);
    au_buf_free(&dm.a_mdat);
    au_free(dm.v_samps);
    au_free(dm.a_sizes);

    uint8_t *ret = au_alloc(mov.len);
    memcpy(ret, mov.data, mov.len);
    if (out_len)
        *out_len = mov.len;
    au_buf_free(&mov);
    return ret;
}
