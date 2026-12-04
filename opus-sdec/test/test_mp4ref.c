/* Host test for fragmented DASH MP4 and WebM Opus streaming in src/media/mp4ref.c.
 * Compiled on Linux CI with -std=c99 -Wall -Wextra -Werror alongside src/media/mp4ref.c. */
#include "media/mp4ref.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Minimal portable core.h shim for standalone host test ---- */

#undef au_alloc
#undef au_free
#undef au_buf_append
#undef au_buf_putc

void *au_alloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) {
        fprintf(stderr, "OOM\n");
        abort();
    }
    return p;
}

void au_free(void *p) { free(p); }

void au_buf_init(AuBuf *b)
{
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void au_buf_free(AuBuf *b)
{
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static void buf_grow(AuBuf *b, size_t extra)
{
    size_t need = b->len + extra + 1;
    if (need <= b->cap)
        return;
    size_t ncap = b->cap ? b->cap * 2 : 256;
    while (ncap < need)
        ncap *= 2;
    char *p = realloc(b->data, ncap);
    if (!p) {
        fprintf(stderr, "OOM\n");
        abort();
    }
    b->data = p;
    b->cap = ncap;
}

void au_buf_append(AuBuf *b, const void *p, size_t n)
{
    if (n == 0)
        return;
    buf_grow(b, n);
    memcpy(b->data + b->len, p, n);
    b->len += n;
}

void au_buf_putc(AuBuf *b, char c) { au_buf_append(b, &c, 1); }

bool au_ieq(const char *a, size_t alen, const char *b, size_t blen)
{
    if (alen != blen)
        return false;
    for (size_t i = 0; i < alen; i++) {
        if (au_lower((unsigned char)a[i]) != au_lower((unsigned char)b[i]))
            return false;
    }
    return true;
}

/* ---- Helpers ---- */

static uint16_t r16(const uint8_t *p) { return (uint16_t)(((uint16_t)p[0] << 8) | p[1]); }
static uint32_t r32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static void w32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint8_t *slurp(const char *path, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "FAIL: cannot open %s\n", path);
        exit(1);
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = malloc((size_t)sz);
    if (!buf || fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        fprintf(stderr, "FAIL: cannot read %s\n", path);
        exit(1);
    }
    fclose(f);
    *out_len = (size_t)sz;
    return buf;
}

typedef struct {
    int saw_mvex;
    int saw_stts;
    int saw_stsc;
    int saw_stsz;
    int saw_stco;
    int saw_opus_v1;
    int saw_mp4a_v1;
    uint16_t dops_preskip;
    uint8_t dops_ch;
    const uint8_t *stsz_body;
    size_t stsz_len;
    const uint8_t *stco_body;
    size_t stco_len;
    const uint8_t *stsc_body;
    size_t stsc_len;
} MoovCheck;

static void walk_moov(const uint8_t *b, size_t s, size_t e, MoovCheck *mc)
{
    size_t p = s;
    while (p + 8 <= e) {
        uint32_t sz = r32(b + p);
        if (sz < 8 || p + sz > e) {
            fprintf(stderr, "FAIL: malformed box in output moov at %lu (sz=%u)\n", (unsigned long)p, sz);
            exit(1);
        }
        const uint8_t *t = b + p + 4;
        size_t cs = p + 8, ce = p + sz;
        if (memcmp(t, "mvex", 4) == 0)
            mc->saw_mvex++;
        else if (memcmp(t, "moov", 4) == 0 || memcmp(t, "trak", 4) == 0 || memcmp(t, "mdia", 4) == 0 ||
                 memcmp(t, "minf", 4) == 0 || memcmp(t, "stbl", 4) == 0 || memcmp(t, "dinf", 4) == 0)
            walk_moov(b, cs, ce, mc);
        else if (memcmp(t, "stts", 4) == 0)
            mc->saw_stts++;
        else if (memcmp(t, "stsc", 4) == 0) {
            mc->saw_stsc++;
            mc->stsc_body = b + cs;
            mc->stsc_len = ce - cs;
        } else if (memcmp(t, "stsz", 4) == 0) {
            mc->saw_stsz++;
            mc->stsz_body = b + cs;
            mc->stsz_len = ce - cs;
        } else if (memcmp(t, "stco", 4) == 0) {
            mc->saw_stco++;
            mc->stco_body = b + cs;
            mc->stco_len = ce - cs;
        } else if (memcmp(t, "stsd", 4) == 0 && ce - cs >= 16) {
            size_t ep = cs + 8;
            while (ep + 8 <= ce) {
                uint32_t esz = r32(b + ep);
                if (esz < 8 || ep + esz > ce)
                    break;
                if (memcmp(b + ep + 4, "Opus", 4) == 0 && esz >= 52 && r16(b + ep + 16) == 1 &&
                    r16(b + ep + 28) == 0xFFFEu) {
                    mc->saw_opus_v1++;
                    size_t wp = ep + 52;
                    while (wp + 8 <= ep + esz) {
                        uint32_t wsz = r32(b + wp);
                        if (wsz < 8 || wp + wsz > ep + esz)
                            break;
                        if (memcmp(b + wp + 4, "wave", 4) == 0) {
                            size_t ip = wp + 8;
                            while (ip + 8 <= wp + wsz) {
                                uint32_t isz = r32(b + ip);
                                if (isz < 8 || ip + isz > wp + wsz)
                                    break;
                                if (memcmp(b + ip + 4, "dOps", 4) == 0 && isz >= 19) {
                                    mc->dops_ch = b[ip + 9];
                                    mc->dops_preskip = r16(b + ip + 10);
                                }
                                ip += isz;
                            }
                        }
                        wp += wsz;
                    }
                } else if (memcmp(b + ep + 4, "mp4a", 4) == 0 && esz >= 52 && r16(b + ep + 16) == 1 &&
                           r16(b + ep + 28) == 0xFFFEu) {
                    mc->saw_mp4a_v1++;
                }
                ep += esz;
            }
        }
        p += sz;
    }
}

/* Verifies every sample offset + size from stco/stsc/stsz lies within [0, file_len)
 * and optionally writes a host_test packets.bin file for Opus end-to-end decode. */
static uint32_t verify_samples(const MoovCheck *mc, const uint8_t *file_buf, size_t file_len,
                               const char *packets_out_path)
{
    if (!mc->stsz_body || mc->stsz_len < 12 || !mc->stco_body || mc->stco_len < 8 || !mc->stsc_body ||
        mc->stsc_len < 8) {
        fprintf(stderr, "FAIL: missing sample tables in output moov\n");
        exit(1);
    }
    uint32_t n_samples = r32(mc->stsz_body + 8);
    uint32_t n_chunks = r32(mc->stco_body + 4);
    uint32_t n_stsc = r32(mc->stsc_body + 4);
    if (n_samples == 0 || n_chunks == 0 || n_stsc == 0) {
        fprintf(stderr, "FAIL: empty sample tables (samples=%u chunks=%u stsc=%u)\n", n_samples, n_chunks, n_stsc);
        exit(1);
    }
    if (mc->stsz_len < 12 + (size_t)n_samples * 4 || mc->stco_len < 8 + (size_t)n_chunks * 4 ||
        mc->stsc_len < 8 + (size_t)n_stsc * 12) {
        fprintf(stderr, "FAIL: truncated sample tables\n");
        exit(1);
    }

    FILE *pf = NULL;
    if (packets_out_path) {
        pf = fopen(packets_out_path, "wb");
        if (!pf) {
            fprintf(stderr, "FAIL: cannot open %s\n", packets_out_path);
            exit(1);
        }
        uint8_t hdr[12];
        w32(hdr, mc->dops_preskip);
        w32(hdr + 4, mc->dops_ch ? mc->dops_ch : 2u);
        w32(hdr + 8, n_samples);
        fwrite(hdr, 1, 12, pf);
    }

    uint32_t sidx = 0;
    for (uint32_t ci = 0; ci < n_chunks; ci++) {
        uint32_t chunk_num = ci + 1u;
        uint32_t spc = r32(mc->stsc_body + 12);
        for (uint32_t j = 0; j < n_stsc; j++) {
            uint32_t fc = r32(mc->stsc_body + 8 + j * 12);
            if (chunk_num >= fc)
                spc = r32(mc->stsc_body + 12 + j * 12);
            else
                break;
        }
        uint64_t off = r32(mc->stco_body + 8 + ci * 4);
        for (uint32_t k = 0; k < spc && sidx < n_samples; k++, sidx++) {
            uint32_t sz = r32(mc->stsz_body + 12 + sidx * 4);
            if (sz == 0 || off + sz > (uint64_t)file_len) {
                fprintf(stderr, "FAIL: sample %u out of bounds (off=%lu sz=%u file=%lu)\n", sidx, (unsigned long)off,
                        sz, (unsigned long)file_len);
                exit(1);
            }
            if (pf) {
                uint8_t lbuf[4];
                w32(lbuf, sz);
                fwrite(lbuf, 1, 4, pf);
                fwrite(file_buf + off, 1, sz, pf);
            }
            off += sz;
        }
    }
    if (pf)
        fclose(pf);
    if (sidx != n_samples) {
        fprintf(stderr, "FAIL: chunk table covered %u of %u samples\n", sidx, n_samples);
        exit(1);
    }
    return n_samples;
}

static void write_self_mov_file(const char *path, const uint8_t *media, size_t media_len, const uint8_t *raw_moov,
                                size_t raw_moov_len)
{
    size_t self_len = 0;
    AuMp4RefInfo info;
    uint8_t *self_moov = au_mp4_build_self_mov(raw_moov, raw_moov_len, AU_MP4_SELF_MOV_HDR_LEN, &self_len, &info);
    if (!self_moov || self_len < 8 || info.dref_count < 1) {
        fprintf(stderr, "FAIL: au_mp4_build_self_mov failed for %s\n", path);
        exit(1);
    }
    uint8_t hdr[AU_MP4_SELF_MOV_HDR_LEN];
    au_mp4_write_self_mov_hdr(hdr, (uint32_t)media_len);
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(hdr, 1, sizeof hdr, f) != sizeof hdr || fwrite(media, 1, media_len, f) != media_len ||
        fwrite(self_moov, 1, self_len, f) != self_len) {
        fprintf(stderr, "FAIL: could not write %s\n", path);
        exit(1);
    }
    fclose(f);
    au_free(self_moov);
    printf("PASS self-contained .mov: %s (%lu bytes, dref=%d conv=%d)\n", path,
           (unsigned long)(sizeof hdr + media_len + self_len), info.dref_count, info.audio_converted);
}

static void run_dash_case(const uint8_t *buf, size_t len, bool with_content_length, const char *self_mov_out)
{
    AuMp4MoovScan scan;
    au_mp4_scan_init(&scan, 0);
    if (with_content_length)
        scan.total_size = (uint64_t)len;

    size_t cur = 0;
    int jumps = 0;
    AuMp4ScanStatus st = AU_MP4_MORE;
    while (st != AU_MP4_HAVE_MOOV) {
        if (cur >= len) {
            st = au_mp4_scan_eof(&scan);
            if (st != AU_MP4_HAVE_MOOV) {
                fprintf(stderr, "FAIL(dash cl=%d): EOF error: %s\n", with_content_length, scan.error);
                exit(1);
            }
            break;
        }
        size_t chunk = (len - cur > 137) ? 137 : (len - cur);
        st = au_mp4_scan_feed(&scan, buf + cur, chunk);
        cur += chunk;
        if (st == AU_MP4_NEED_RANGE) {
            jumps++;
            if (jumps > 256) {
                fprintf(stderr, "FAIL(dash): too many range jumps\n");
                exit(1);
            }
            cur = (size_t)scan.next_offset;
            if (cur >= len) {
                /* Simulate HTTP 416 Range Not Satisfiable at EOF */
                st = au_mp4_scan_eof(&scan);
                if (st != AU_MP4_HAVE_MOOV) {
                    fprintf(stderr, "FAIL(dash cl=%d): 416 EOF error: %s\n", with_content_length, scan.error);
                    exit(1);
                }
                break;
            }
            au_mp4_scan_seek(&scan, scan.next_offset);
        } else if (st == AU_MP4_ERROR) {
            fprintf(stderr, "FAIL(dash cl=%d): %s\n", with_content_length, scan.error);
            exit(1);
        }
    }

    if (!scan.dash_mode || scan.sample_count < 200 || jumps < 2) {
        fprintf(stderr, "FAIL(dash cl=%d): expected dash_mode=1, >=200 samples, >=2 jumps (got %u samples, %d jumps)\n",
                with_content_length, scan.sample_count, jumps);
        exit(1);
    }

    if (self_mov_out)
        write_self_mov_file(self_mov_out, buf, len, (const uint8_t *)scan.moov.data, scan.moov.len);

    size_t ref_len = 0;
    AuMp4RefInfo info;
    uint8_t *ref = au_mp4_build_ref_mov((const uint8_t *)scan.moov.data, scan.moov.len,
                                        "http://example.test/dash.m4a", &ref_len, &info);
    au_mp4_scan_free(&scan);
    if (!ref || info.dref_count != 1 || info.audio_converted != 1) {
        fprintf(stderr, "FAIL(dash cl=%d): build_ref_mov failed (ref=%p dref=%d conv=%d)\n", with_content_length,
                (void *)ref, info.dref_count, info.audio_converted);
        exit(1);
    }

    MoovCheck mc;
    memset(&mc, 0, sizeof mc);
    walk_moov(ref, 0, ref_len, &mc);
    if (mc.saw_mvex != 0 || mc.saw_mp4a_v1 != 1 || mc.saw_stts != 1 || mc.saw_stsc != 1 || mc.saw_stsz != 1 ||
        mc.saw_stco != 1) {
        fprintf(stderr, "FAIL(dash cl=%d): bad moov structure (mvex=%d mp4a=%d stts=%d stsc=%d stsz=%d stco=%d)\n",
                with_content_length, mc.saw_mvex, mc.saw_mp4a_v1, mc.saw_stts, mc.saw_stsc, mc.saw_stsz, mc.saw_stco);
        exit(1);
    }
    uint32_t ns = verify_samples(&mc, buf, len, NULL);
    printf("PASS DASH MP4 (content_length=%d): %u samples flattened, %d Range jumps, ref_mov=%lu bytes\n",
           with_content_length, ns, jumps, (unsigned long)ref_len);
    au_free(ref);
}

static void test_pkt_sink(void *ctx, const uint8_t *data, size_t len)
{
    AuBuf *b = (AuBuf *)ctx;
    au_buf_append(b, data, len);
}

static void run_webm_case(const uint8_t *buf, size_t len, const char *packets_out, const char *self_mov_out)
{
    /* 1. Test contiguous pure-Opus packet demuxing (the exact path Milla uses on Mac OS 9!) */
    AuBuf pure_opus;
    au_buf_init(&pure_opus);
    AuMp4MoovScan scan;
    au_mp4_scan_init(&scan, 0);
    scan.total_size = (uint64_t)len;
    scan.webm_pkt_write = test_pkt_sink;
    scan.webm_pkt_ctx = &pure_opus;

    size_t cur = 0;
    while (cur < len) {
        /* Odd tiny chunks (113 B) force splits inside VINTs, headers, and Opus payloads. */
        size_t chunk = (len - cur > 113) ? 113 : (len - cur);
        AuMp4ScanStatus st = au_mp4_scan_feed(&scan, buf + cur, chunk);
        cur += chunk;
        if (st == AU_MP4_ERROR) {
            fprintf(stderr, "FAIL(webm): %s\n", scan.error);
            exit(1);
        }
    }
    AuMp4ScanStatus st = au_mp4_scan_eof(&scan);
    if (st != AU_MP4_HAVE_MOOV || !scan.webm_mode || scan.sample_count < 80 || pure_opus.len == 0) {
        fprintf(stderr, "FAIL(webm): eof=%d webm=%d samples=%u pure=%lu err=%s\n", (int)st, scan.webm_mode,
                scan.sample_count, (unsigned long)pure_opus.len, scan.error);
        exit(1);
    }

    if (self_mov_out)
        write_self_mov_file(self_mov_out, (const uint8_t *)pure_opus.data, pure_opus.len,
                            (const uint8_t *)scan.moov.data, scan.moov.len);

    size_t ref_len = 0;
    AuMp4RefInfo info;
    uint8_t *ref = au_mp4_build_ref_mov((const uint8_t *)scan.moov.data, scan.moov.len,
                                        "http://example.test/audio.webm", &ref_len, &info);
    au_mp4_scan_free(&scan);
    if (!ref || info.dref_count != 1 || info.audio_converted != 1) {
        fprintf(stderr, "FAIL(webm): build_ref_mov failed (ref=%p dref=%d conv=%d)\n", (void *)ref, info.dref_count,
                info.audio_converted);
        exit(1);
    }

    MoovCheck mc;
    memset(&mc, 0, sizeof mc);
    walk_moov(ref, 0, ref_len, &mc);
    if (mc.saw_opus_v1 != 1 || mc.dops_ch != 2 || mc.saw_stts != 1 || mc.saw_stsc != 1 || mc.saw_stsz != 1 ||
        mc.saw_stco != 1) {
        fprintf(stderr, "FAIL(webm): bad moov structure (opus=%d ch=%u stts=%d stsc=%d stsz=%d stco=%d)\n",
                mc.saw_opus_v1, mc.dops_ch, mc.saw_stts, mc.saw_stsc, mc.saw_stsz, mc.saw_stco);
        exit(1);
    }
    uint32_t n_chunks = r32(mc.stco_body + 4);
    if (n_chunks > 10) {
        fprintf(stderr, "FAIL(webm): expected coalesced 50-sample chunks, got %u chunks\n", n_chunks);
        exit(1);
    }
    uint32_t ns = verify_samples(&mc, (const uint8_t *)pure_opus.data, pure_opus.len, packets_out);
    printf("PASS WebM Opus: %u packets demuxed into %u contiguous chunks (%lu pure Opus bytes, ch=%u preSkip=%u)\n", ns,
           n_chunks, (unsigned long)pure_opus.len, mc.dops_ch, mc.dops_preskip);
    au_free(ref);
    au_buf_free(&pure_opus);
}

int main(int argc, char **argv)
{
    if (argc != 6) {
        fprintf(stderr, "usage: %s DASH.m4a AUDIO.webm OUT_PACKETS.bin OUT_DASH.mov OUT_WEBM.mov\n", argv[0]);
        return 2;
    }

    if (!au_mp4_is_video_type("audio/webm; codecs=opus", "http://x/stream_audio?format=opus") ||
        !au_mp4_is_video_type("audio/mp4", "http://x/stream_audio") ||
        !au_mp4_is_video_type("application/octet-stream", "http://x/clip.webm")) {
        fprintf(stderr, "FAIL: au_mp4_is_video_type rejected DASH/WebM\n");
        return 1;
    }

    size_t dash_len = 0;
    uint8_t *dash_buf = slurp(argv[1], &dash_len);
    run_dash_case(dash_buf, dash_len, true, argv[4]);
    run_dash_case(dash_buf, dash_len, false, NULL);
    free(dash_buf);

    size_t webm_len = 0;
    uint8_t *webm_buf = slurp(argv[2], &webm_len);
    run_webm_case(webm_buf, webm_len, argv[3], argv[5]);
    free(webm_buf);

    return 0;
}
