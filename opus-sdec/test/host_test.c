/* Host verification test for Opus Decoder 'sdec' + vendored fixed-point libopus 1.5.2.
 * Tests:
 *   1. opus_decoder_get_size(2) fits inside OPUS_DEC_MEM_BYTES
 *   2. siDecompressionParams ('wave' -> 'frma' + 'dOps' + terminator) parsing
 *   3. SetOutput negotiation (44.1 kHz -> paramErr + actual=48 kHz 'twos'; 48 kHz 'twos' -> noErr)
 *   4. GetInfo(siCompressionFactor) returns variableCompression (-2)
 *   5. ExtendedSoundComponentData VBR framing (frameSizesArray across multi-frame chunks)
 *   6. Real Opus packets decoded into non-silent 16-bit PCM with preSkip trimming & seek reset
 */
#include "opus_sdec.h"
#include "opus.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct FakeSource {
    const uint8_t *data;
    const int32_t *sizes;
    int32_t        totalFrames;
    int32_t        cursorFrame;
    int32_t        cursorByte;
    int32_t        chunkFrames;
    OpusExtendedSoundComponentData ext;
} FakeSource;

OpusComponentResult opus_host_pull_source_data(OpusComponentInstance src,
                                               OpusSoundComponentData **out)
{
    FakeSource *fs = (FakeSource *)src;
    if (!fs)
        return kOpusParamErr;

    /* Enforce real Apple Sound Manager / QuickTime 6 VBR contract: if the
     * decompressor did not consume the previous upstream buffer down to 0,
     * return the SAME unconsumed buffer again (catching infinite-loop bugs!). */
    if (fs->ext.frameCount > 0 || fs->ext.bufferSize > 0 || fs->ext.desc.sampleCount > 0) {
        *out = &fs->ext.desc;
        return kOpusNoErr;
    }

    if (fs->cursorFrame >= fs->totalFrames) {
        fs->ext.desc.flags = kOpusExtendedSoundData;
        fs->ext.desc.sampleCount = 0;
        fs->ext.desc.buffer = NULL;
        fs->ext.extendedFlags = kOpusExtBufferSizeValid;
        fs->ext.bufferSize = 0;
        fs->ext.frameCount = 0;
        fs->ext.frameSizesArray = NULL;
        *out = &fs->ext.desc;
        return kOpusNoErr;
    }

    int32_t n = fs->totalFrames - fs->cursorFrame;
    if (n > fs->chunkFrames)
        n = fs->chunkFrames;

    int32_t bytes = 0;
    for (int32_t i = 0; i < n; i++)
        bytes += fs->sizes[fs->cursorFrame + i];

    memset(&fs->ext, 0, sizeof(fs->ext));
    fs->ext.desc.flags       = kOpusExtendedSoundData;
    fs->ext.desc.format      = kOpusFormatOpus;
    fs->ext.desc.numChannels = 2;
    fs->ext.desc.sampleSize  = 16;
    fs->ext.desc.sampleRate  = 48000UL << 16;
    fs->ext.desc.sampleCount = n; /* non-zero so we test clearing sampleCount too */
    fs->ext.desc.buffer      = (uint8_t *)(fs->data + fs->cursorByte);
    fs->ext.recordSize       = (int32_t)sizeof(fs->ext);
    fs->ext.extendedFlags    = kOpusExtSampleCountNotValid | kOpusExtBufferSizeValid |
                               kOpusExtFrameSizesValid;
    fs->ext.bufferSize       = bytes;
    fs->ext.frameCount       = n;
    fs->ext.frameSizesArray  = (int32_t *)(fs->sizes + fs->cursorFrame);

    fs->cursorFrame += n;
    fs->cursorByte  += bytes;
    *out = &fs->ext.desc;
    return kOpusNoErr;
}

static uint32_t rd_u32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |  (uint32_t)p[3];
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s PACKETS.bin [OUT.pcm]\n", argv[0]);
        return 2;
    }

    int decSz = opus_decoder_get_size(2);
    printf("opus_decoder_get_size(2) = %d bytes\n", decSz);
    if (decSz <= 0 || decSz > 40960) {
        fprintf(stderr, "FAIL: decSz %d out of bounds\n", decSz);
        return 1;
    }

    /* Packet dump format: [u32 preSkip][u32 channels][u32 nPackets][u32 len0][pkt0]... */
    FILE *f = fopen(argv[1], "rb");
    if (!f) {
        perror("fopen");
        return 1;
    }
    fseek(f, 0, SEEK_END);
    long fsz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *raw = (uint8_t *)malloc((size_t)fsz);
    if (!raw || fread(raw, 1, (size_t)fsz, f) != (size_t)fsz) {
        fprintf(stderr, "FAIL: read %s\n", argv[1]);
        return 1;
    }
    fclose(f);

    uint32_t preSkip  = rd_u32(raw + 0);
    uint32_t channels = rd_u32(raw + 4);
    uint32_t nPkts    = rd_u32(raw + 8);
    int32_t *sizes    = (int32_t *)malloc(nPkts * sizeof(int32_t));
    uint8_t *pkts     = (uint8_t *)malloc((size_t)fsz);
    size_t pos = 12, outByte = 0;
    for (uint32_t i = 0; i < nPkts; i++) {
        uint32_t len = rd_u32(raw + pos);
        pos += 4;
        sizes[i] = (int32_t)len;
        memcpy(pkts + outByte, raw + pos, len);
        pos += len;
        outByte += len;
    }

    FakeSource fs;
    memset(&fs, 0, sizeof(fs));
    fs.data        = pkts;
    fs.sizes       = sizes;
    fs.totalFrames = (int32_t)nPkts;
    fs.chunkFrames = 7; /* exercise multi-packet chunks & partial consumption */

    void *comp = opus_sdec_host_open(&fs);
    if (!comp) {
        fprintf(stderr, "FAIL: open\n");
        return 1;
    }

    /* 1. Build classic QuickTime 'wave' atom list with 'frma' + 'dOps' + terminator */
    uint8_t atoms[64];
    memset(atoms, 0, sizeof(atoms));
    /* 'frma' (12 bytes) */
    atoms[3] = 12;
    memcpy(atoms + 4, "frmaOpus", 8);
    /* 'dOps' (19 bytes: 8 hdr + 11 payload) */
    atoms[12 + 3] = 19;
    memcpy(atoms + 12 + 4, "dOps", 4);
    atoms[12 + 8]  = 0; /* version */
    atoms[12 + 9]  = (uint8_t)channels;
    atoms[12 + 10] = (uint8_t)(preSkip >> 8);
    atoms[12 + 11] = (uint8_t)(preSkip & 0xFF);
    atoms[12 + 12] = 0; atoms[12 + 13] = 0; atoms[12 + 14] = 0xBB; atoms[12 + 15] = 0x80; /* 48000 */
    atoms[12 + 16] = 0; atoms[12 + 17] = 0; /* gain = 0 */
    atoms[12 + 18] = 0; /* mapping family 0 */
    /* Terminator (8 bytes) */
    atoms[31 + 3] = 8;

    if (opus_sdec_host_set_info(comp, kOpusSiDecompressionParams, atoms) != kOpusNoErr) {
        fprintf(stderr, "FAIL: SetInfo siDecompressionParams\n");
        return 1;
    }

    /* 2. Check GetInfo(siCompressionFactor) */
    OpusCompressionInfo ci;
    memset(&ci, 0, sizeof(ci));
    if (opus_sdec_host_get_info(comp, kOpusSiCompressionFactor, &ci) != kOpusNoErr ||
        ci.compressionID != kOpusVariableCompression || ci.format != kOpusFormatOpus) {
        fprintf(stderr, "FAIL: GetInfo siCompressionFactor\n");
        return 1;
    }

    /* 3. Check SetOutput negotiation: 44.1 kHz must return paramErr + actual=48 kHz 'twos' */
    OpusSoundComponentData req, *act = NULL;
    memset(&req, 0, sizeof(req));
    req.format      = kOpusFormatTwos;
    req.numChannels = (int16_t)channels;
    req.sampleSize  = 16;
    req.sampleRate  = 44100UL << 16;
    if (opus_sdec_host_set_output(comp, &req, &act) != kOpusParamErr ||
        !act || act->sampleRate != (48000UL << 16) || act->format != kOpusFormatTwos) {
        fprintf(stderr, "FAIL: SetOutput 44.1 kHz negotiation\n");
        return 1;
    }
    req.sampleRate = 48000UL << 16;
    if (opus_sdec_host_set_output(comp, &req, &act) != kOpusNoErr) {
        fprintf(stderr, "FAIL: SetOutput 48 kHz match\n");
        return 1;
    }

    /* 4. Pull & decode all packets (simulating real Sound Manager consumption!) */
    FILE *pcmOut = (argc >= 3) ? fopen(argv[2], "wb") : NULL;
    int64_t totalFrames = 0;
    double sumSq = 0.0;
    int32_t peak = 0;
    int iters = 0;
    for (;;) {
        if (++iters > 50000) {
            fprintf(stderr, "FAIL: infinite loop detected in GetSourceData!\n");
            return 1;
        }
        OpusSoundComponentData *out = NULL;
        if (opus_sdec_host_get_source_data(comp, &out) != kOpusNoErr || !out) {
            fprintf(stderr, "FAIL: GetSourceData\n");
            return 1;
        }
        if (out->sampleCount == 0)
            break;
        /* Consume half on even iterations to verify partial-buffer resume */
        int32_t take = (iters % 2 == 0 && out->sampleCount > 1) ? (out->sampleCount / 2) : out->sampleCount;
        const int16_t *s = (const int16_t *)out->buffer;
        int32_t nSamp = take * out->numChannels;
        for (int32_t i = 0; i < nSamp; i++) {
            int32_t v = s[i];
            if (abs(v) > peak) peak = abs(v);
            sumSq += (double)v * (double)v;
        }
        if (pcmOut)
            fwrite(s, sizeof(int16_t), (size_t)nSamp, pcmOut);
        totalFrames += take;
        out->buffer      += take * out->numChannels * 2;
        out->sampleCount -= take;
    }
    if (pcmOut)
        fclose(pcmOut);

    double rms = totalFrames > 0 ? sqrt(sumSq / (double)(totalFrames * channels)) : 0.0;
    printf("Decoded %lld frames (%u ch), peak=%d, rms=%.1f\n",
           (long long)totalFrames, channels, peak, rms);

    if (totalFrames < (int64_t)(nPkts * 960 - preSkip - 960) || peak < 1000) {
        fprintf(stderr, "FAIL: unexpected frame count or silent output\n");
        return 1;
    }

    /* 5. Verify stop + re-decode works cleanly */
    opus_sdec_host_stop(comp);
    fs.cursorFrame = 0;
    fs.cursorByte  = 0;
    OpusSoundComponentData *out2 = NULL;
    if (opus_sdec_host_get_source_data(comp, &out2) != kOpusNoErr || !out2 || out2->sampleCount <= 0) {
        fprintf(stderr, "FAIL: re-decode after stop\n");
        return 1;
    }

    opus_sdec_host_close(comp);
    free(sizes);
    free(pkts);
    free(raw);
    printf("ALL OPUS SDEC HOST TESTS PASSED!\n");
    return 0;
}
