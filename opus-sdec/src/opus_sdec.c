/* QuickTime 6 / Mac OS 9 Sound Decompressor ('sdec', subtype 'Opus')
 * Powered by fixed-point libopus 1.5.2 (BSD-3-Clause).
 *
 * Self-contained single-file PowerPC CFM component:
 *   - Uses fixed-point libopus + static BSS pseudostack (no alloca, no FPU
 *     register clobbering at Deferred Task time, no malloc during decode).
 *   - Resolves Component Manager & Sound Manager entry points dynamically via
 *     InterfaceLib / SoundLib so it builds cleanly with Retro68 + Multiversal
 *     without proprietary SDK stub libraries.
 *   - Supports QuickTime 6 VBR ExtendedSoundComponentData (frameSizesArray,
 *     commonFrameSize, bufferSize, discontinuous seek reset) and 'dOps' atoms
 *     via siDecompressionParams ('wave').
 */
#include "opus_sdec.h"
#include "opus.h"

#include <stdbool.h>
#include <string.h>

#ifdef OPUS_SDEC_HOST_TEST
#include <stdlib.h>
#else
#include <Multiverse.h>

_Static_assert(sizeof(OpusSoundComponentData) == 28, "SoundComponentData must be 28 bytes");
_Static_assert(sizeof(OpusExtendedSoundComponentData) == 68, "ExtendedSoundComponentData must be 68 bytes");
_Static_assert(sizeof(OpusCompressionInfo) == 20, "CompressionInfo must be 20 bytes");
_Static_assert(sizeof(OpusRoutineDescriptor) == 32, "RoutineDescriptor must be 32 bytes");
#endif

/* Maximum single Opus packet output is 120 ms at 48 kHz = 5760 frames. */
#define OPUS_MAX_FRAME_SAMPLES 5760
#define OPUS_BATCH_TARGET      2880 /* ~60 ms per GetSourceData call */
#define OPUS_SAMPLE_RATE       48000
#define OPUS_SAMPLE_RATE_FIXED (48000UL << 16)
#define OPUS_DEC_MEM_BYTES     40960 /* > opus_decoder_get_size(2) (~26 KB) */

typedef struct OpusGlobals {
    OpusComponentInstance self;
    OpusComponentInstance target;
    OpusComponentInstance sourceComponent;
    OpusSoundSource       sourceID;

    OpusDOpsConfig        dops;
    int                   channels;
    uint16_t              samplesPerPacket;
    uint32_t              preSkipRemaining;

    /* Output SoundComponentData returned to downstream Sound Manager */
    OpusSoundComponentData outDesc;

    /* Current upstream compressed buffer cursor (valid until next pull) */
    OpusSoundComponentData *srcData;
    const uint8_t          *srcBase;
    int32_t                 srcFrameIdx;
    int32_t                 srcFrameCount;
    int32_t                 srcByteOff;
    int32_t                 srcBufSize;
    int32_t                 srcCommonSize;
    int32_t                *srcFrameSizes;
    int                     srcUsesCommon;
    int                     srcUsesArray;

    uint32_t                callsLogged;
    uint32_t                packetsDecoded;
    uint32_t                framesDecoded;

    /* Pre-allocated aligned OpusDecoder state + 16-bit PCM output buffer */
    uint64_t                decMem[OPUS_DEC_MEM_BYTES / sizeof(uint64_t)];
    OpusDecoder            *dec;
    int16_t                 pcmBuf[OPUS_MAX_FRAME_SAMPLES * 2];
} OpusGlobals;

/* ---- Big-endian helpers ---- */

static uint16_t rd_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t rd_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |  (uint32_t)p[3];
}

/* ---- Audio Atom ('wave' / siDecompressionParams) parser ---- */

static void parse_dops_payload(const uint8_t *p, uint32_t len, OpusDOpsConfig *cfg)
{
    if (len < 11)
        return;
    /* OpusSpecificBox: version(1), ch(1), preSkip(2), inputRate(4), gain(2), family(1) */
    int ch = (int)p[1];
    if (ch < 1)
        ch = 1;
    if (ch > 2)
        ch = 2; /* stereo downmix / clamp for classic Sound Manager */
    cfg->channels   = ch;
    cfg->preSkip    = rd_be16(p + 2);
    cfg->inputRate  = rd_be32(p + 4);
    cfg->outputGain = (int16_t)rd_be16(p + 8);
    cfg->valid      = 1;
}

void opus_parse_decompression_atoms(const uint8_t *atoms, OpusDOpsConfig *cfg)
{
    if (!atoms || !cfg)
        return;
    const uint8_t *p = atoms;
    /* Walk up to 32 sequential big-endian atoms, stopping at terminator or invalid size. */
    for (int i = 0; i < 32; i++) {
        uint32_t sz = rd_be32(p);
        uint32_t ty = rd_be32(p + 4);
        if (ty == kOpusAtomTerminator || sz < 8 || sz > 65536)
            break;
        if (ty == kOpusAtomWave) {
            /* Nested 'wave' container: walk its children. */
            const uint8_t *c = p + 8;
            const uint8_t *end = p + sz;
            while (c + 8 <= end) {
                uint32_t csz = rd_be32(c);
                uint32_t cty = rd_be32(c + 4);
                if (cty == kOpusAtomTerminator || csz < 8 || c + csz > end)
                    break;
                if (cty == kOpusAtomDOps)
                    parse_dops_payload(c + 8, csz - 8, cfg);
                c += csz;
            }
            p += sz;
            continue;
        }
        if (ty == kOpusAtomDOps) {
            parse_dops_payload(p + 8, sz - 8, cfg);
        }
        p += sz;
    }
}

/* ---- Mac OS 9 CFM runtime resolution & optional desktop logger ---- */

#ifndef OPUS_SDEC_HOST_TEST

typedef void (*SetCompStorageFn)(OpusComponentInstance, void *);
typedef OpusComponentResult (*CallCompWithStorageFn)(void *, OpusComponentParameters *, void *);
typedef OpusComponentResult (*DelegateCompCallFn)(OpusComponentParameters *, OpusComponentInstance);
typedef OpusComponentResult (*SoundGetSourceDataFn)(OpusComponentInstance, OpusSoundComponentData **);

static struct {
    int                   ready;
    SetCompStorageFn      setStorage;
    CallCompWithStorageFn callWithStorage;
    DelegateCompCallFn    delegateCall;
    SoundGetSourceDataFn  getSourceData;
    int                   logEnabled;
    FSSpec                logSpec;
} g_mac;

static void *find_sym(ConnectionID conn, const char *name)
{
    if (!conn)
        return NULL;
    Str255 pname;
    size_t n = strlen(name);
    if (n > 255)
        n = 255;
    pname[0] = (unsigned char)n;
    memcpy(pname + 1, name, n);
    Ptr addr = NULL;
    SymClass symClass = 0;
    if (FindSymbol(conn, pname, &addr, &symClass) == noErr)
        return (void *)addr;
    return NULL;
}

static void opus_log_str(const char *s)
{
    if (!g_mac.logEnabled || !s)
        return;
    short ref = 0;
    if (FSpOpenDF(&g_mac.logSpec, fsWrPerm, &ref) != noErr)
        return;
    long eof = 0;
    if (GetEOF(ref, &eof) == noErr)
        SetFPos(ref, fsFromStart, eof);
    long len = (long)strlen(s);
    FSWrite(ref, &len, s);
    FSClose(ref);
}

static void opus_log_hex(const char *prefix, uint32_t v)
{
    if (!g_mac.logEnabled)
        return;
    static const char hx[] = "0123456789ABCDEF";
    char buf[96];
    size_t i = 0;
    while (prefix[i] && i < 70) {
        buf[i] = prefix[i];
        i++;
    }
    buf[i++] = '0';
    buf[i++] = 'x';
    for (int sh = 28; sh >= 0; sh -= 4)
        buf[i++] = hx[(v >> sh) & 0xFU];
    buf[i++] = '\r';
    buf[i] = '\0';
    opus_log_str(buf);
}

static void resolve_mac_symbols(void)
{
    if (g_mac.ready)
        return;
    ConnectionID ifConn = 0;
    ConnectionID sndConn = 0;
    Ptr mainAddr = NULL;
    Str255 errName;

    if (GetSharedLibrary((ConstStr63Param)"\pInterfaceLib", kPowerPCArch,
                         kReferenceCFrag, &ifConn, &mainAddr, errName) == noErr) {
        g_mac.setStorage      = (SetCompStorageFn)find_sym(ifConn, "SetComponentInstanceStorage");
        g_mac.callWithStorage = (CallCompWithStorageFn)find_sym(ifConn, "CallComponentFunctionWithStorage");
        g_mac.delegateCall    = (DelegateCompCallFn)find_sym(ifConn, "DelegateComponentCall");
    }

    if (GetSharedLibrary((ConstStr63Param)"\pSoundLib", kPowerPCArch,
                         kReferenceCFrag, &sndConn, &mainAddr, errName) == noErr) {
        g_mac.getSourceData = (SoundGetSourceDataFn)find_sym(sndConn, "SoundComponentGetSourceData");
    }
    if (!g_mac.getSourceData && ifConn) {
        g_mac.getSourceData = (SoundGetSourceDataFn)find_sym(ifConn, "SoundComponentGetSourceData");
    }

    /* Check if Desktop:Opus Decoder Log exists (opt-in diagnostic log). */
    short vref = 0;
    long dir = 0;
    if (FindFolder(-32768 /* kOnSystemDisk */, 'desk' /* kDesktopFolderType */, false, &vref, &dir) == noErr) {
        if (FSMakeFSSpec(vref, dir, (ConstStr255Param)"\pOpus Decoder Log", &g_mac.logSpec) == noErr) {
            g_mac.logEnabled = 1;
            opus_log_str("=== Opus Decoder 1.0 loaded ===\r");
        }
    }

    g_mac.ready = 1;
}

static OpusComponentResult pull_upstream(OpusComponentInstance src, OpusSoundComponentData **out)
{
    if (!src || !g_mac.getSourceData)
        return kOpusParamErr;
    return g_mac.getSourceData(src, out);
}

#else /* OPUS_SDEC_HOST_TEST */

static void opus_log_str(const char *s) { (void)s; }
static void opus_log_hex(const char *p, uint32_t v) { (void)p; (void)v; }

static OpusComponentResult pull_upstream(OpusComponentInstance src, OpusSoundComponentData **out)
{
    return opus_host_pull_source_data(src, out);
}

#endif /* OPUS_SDEC_HOST_TEST */

/* ---- Decoder state helpers ---- */

static void clear_source_cursor(OpusGlobals *g)
{
    g->srcData       = NULL;
    g->srcBase       = NULL;
    g->srcFrameIdx   = 0;
    g->srcFrameCount = 0;
    g->srcByteOff    = 0;
    g->srcBufSize    = 0;
    g->srcCommonSize = 0;
    g->srcFrameSizes = NULL;
    g->srcUsesCommon = 0;
    g->srcUsesArray  = 0;
}

static void exhaust_upstream_buffer(OpusGlobals *g)
{
    OpusSoundComponentData *src = g->srcData;
    if (!src)
        return;
    src->sampleCount = 0;
    if (src->flags & kOpusExtendedSoundData) {
        OpusExtendedSoundComponentData *ext = (OpusExtendedSoundComponentData *)src;
        if (ext->extendedFlags & kOpusExtBufferSizeValid)
            ext->bufferSize = 0;
        if (ext->extendedFlags & kOpusExtFrameSizesValid)
            ext->frameCount = 0;
    }
    g->srcFrameIdx = g->srcFrameCount;
}

static void consume_upstream_packet(OpusGlobals *g, int32_t pktLen, int32_t decodedFrames)
{
    OpusSoundComponentData *src = g->srcData;
    g->srcByteOff += pktLen;
    g->srcFrameIdx++;
    if (!src)
        return;

    /* Advance the upstream descriptor in place per Apple's Sound Manager 3.x /
     * QuickTime 6 VBR contract so SoundComponentGetSourceData knows we consumed
     * these bytes/frames and loads the NEXT chunk instead of repeating! */
    if (src->buffer)
        src->buffer += pktLen;

    if (src->flags & kOpusExtendedSoundData) {
        OpusExtendedSoundComponentData *ext = (OpusExtendedSoundComponentData *)src;
        int32_t eflags = ext->extendedFlags;
        if (eflags & kOpusExtBufferSizeValid)
            ext->bufferSize = (ext->bufferSize > pktLen) ? (ext->bufferSize - pktLen) : 0;
        if (eflags & kOpusExtFrameSizesValid) {
            if (ext->frameCount > 0)
                ext->frameCount--;
            if (ext->frameSizesArray)
                ext->frameSizesArray++;
        }
        if (g->srcFrameIdx >= g->srcFrameCount) {
            exhaust_upstream_buffer(g);
        } else if (src->sampleCount > 0) {
            int32_t dec = (src->sampleCount <= g->srcFrameCount) ? 1 : decodedFrames;
            src->sampleCount = (src->sampleCount > dec) ? (src->sampleCount - dec) : 0;
        }
    } else {
        src->sampleCount = 0;
    }
}

static int init_opus_decoder(OpusGlobals *g, int channels)
{
    if (channels < 1)
        channels = 1;
    if (channels > 2)
        channels = 2;
    int need = opus_decoder_get_size(channels);
    if (need <= 0 || (size_t)need > sizeof(g->decMem))
        return -1;
    memset(g->decMem, 0, (size_t)need);
    g->dec = (OpusDecoder *)g->decMem;
    if (opus_decoder_init(g->dec, OPUS_SAMPLE_RATE, channels) != OPUS_OK) {
        g->dec = NULL;
        return -1;
    }
    g->channels = channels;
    if (g->dops.valid && g->dops.outputGain != 0) {
        opus_decoder_ctl(g->dec, OPUS_SET_GAIN(g->dops.outputGain));
    }
    g->outDesc.flags       = 0;
    g->outDesc.format      = kOpusFormatTwos;
    g->outDesc.numChannels = (int16_t)channels;
    g->outDesc.sampleSize  = 16;
    g->outDesc.sampleRate  = OPUS_SAMPLE_RATE_FIXED;
    g->outDesc.sampleCount = 0;
    g->outDesc.buffer      = (uint8_t *)g->pcmBuf;
    g->outDesc.reserved    = 0;
    return 0;
}

static void reset_stream(OpusGlobals *g)
{
    exhaust_upstream_buffer(g);
    clear_source_cursor(g);
    g->outDesc.sampleCount = 0;
    g->outDesc.buffer      = (uint8_t *)g->pcmBuf;
    if (g->dec)
        opus_decoder_ctl(g->dec, OPUS_RESET_STATE);
    g->preSkipRemaining = g->dops.valid ? (uint32_t)g->dops.preSkip : 0;
}

/* ---- Core Sound Component handlers ---- */

static OpusComponentResult OpusOpen(OpusGlobals *unused, OpusComponentInstance self)
{
    (void)unused;
#ifndef OPUS_SDEC_HOST_TEST
    OpusGlobals *g = (OpusGlobals *)NewPtrClear((Size)sizeof(OpusGlobals));
#else
    OpusGlobals *g = (OpusGlobals *)calloc(1, sizeof(OpusGlobals));
#endif
    if (!g)
        return kOpusMemFullErr;

    g->self             = self;
    g->target           = self;
    g->samplesPerPacket = 960; /* default 20 ms at 48 kHz */
    if (init_opus_decoder(g, 2) != 0) {
#ifndef OPUS_SDEC_HOST_TEST
        DisposePtr((Ptr)g);
#else
        free(g);
#endif
        return kOpusMemFullErr;
    }

#ifndef OPUS_SDEC_HOST_TEST
    if (g_mac.setStorage)
        g_mac.setStorage(self, (void *)g);
#endif
    opus_log_hex("Open OK, decSize=", (uint32_t)opus_decoder_get_size(2));
    return kOpusNoErr;
}

static OpusComponentResult OpusClose(OpusGlobals *g, OpusComponentInstance self)
{
    (void)self;
    if (g) {
        opus_log_hex("Close, pkts=", g->packetsDecoded);
        opus_log_hex("Close, frames=", g->framesDecoded);
#ifndef OPUS_SDEC_HOST_TEST
        DisposePtr((Ptr)g);
#else
        free(g);
#endif
    }
    return kOpusNoErr;
}

static OpusComponentResult OpusCanDo(OpusGlobals *g, int16_t selector)
{
    (void)g;
    switch (selector) {
    case kOpusComponentOpenSelect:
    case kOpusComponentCloseSelect:
    case kOpusComponentCanDoSelect:
    case kOpusComponentVersionSelect:
    case kOpusComponentRegisterSelect:
    case kOpusComponentTargetSelect:
    case kOpusSoundSetSourceSelect:
    case kOpusSoundGetSourceSelect:
    case kOpusSoundGetSourceDataSelect:
    case kOpusSoundSetOutputSelect:
    case kOpusSoundGetInfoSelect:
    case kOpusSoundSetInfoSelect:
    case kOpusSoundStartSourceSelect:
    case kOpusSoundStopSourceSelect:
    case kOpusSoundPauseSourceSelect:
    case kOpusSoundPlaySourceBufferSelect:
        return 1;
    default:
        return 0;
    }
}

static OpusComponentResult OpusTarget(OpusGlobals *g, OpusComponentInstance target)
{
    if (g)
        g->target = target;
    return kOpusNoErr;
}

static OpusComponentResult OpusSetSource(OpusGlobals *g, OpusSoundSource sourceID,
                                         OpusComponentInstance source)
{
    if (!g)
        return kOpusParamErr;
    g->sourceID        = sourceID;
    g->sourceComponent = source;
    reset_stream(g);
    opus_log_hex("SetSource src=", (uint32_t)(uintptr_t)source);
    return kOpusNoErr;
}

static OpusComponentResult OpusGetSource(OpusGlobals *g, OpusSoundSource sourceID,
                                         OpusComponentInstance *source)
{
    (void)sourceID;
    if (!g || !source)
        return kOpusParamErr;
    *source = g->sourceComponent;
    return kOpusNoErr;
}

static OpusComponentResult OpusSetOutput(OpusGlobals *g,
                                         OpusSoundComponentData *requested,
                                         OpusSoundComponentData **actual)
{
    if (!g || !requested || !actual)
        return kOpusParamErr;

    /* If we have not yet received dOps, adopt caller's requested channel count (1 or 2). */
    int wantCh = g->dops.valid ? g->dops.channels : (int)requested->numChannels;
    if (wantCh < 1)
        wantCh = 1;
    if (wantCh > 2)
        wantCh = 2;

    if (wantCh != g->channels || !g->dec) {
        if (init_opus_decoder(g, wantCh) != 0)
            return kOpusMemFullErr;
    }

    g->outDesc.flags       = 0;
    g->outDesc.format      = kOpusFormatTwos;
    g->outDesc.numChannels = (int16_t)g->channels;
    g->outDesc.sampleSize  = 16;
    g->outDesc.sampleRate  = OPUS_SAMPLE_RATE_FIXED;
    g->outDesc.sampleCount = 0;
    g->outDesc.buffer      = (uint8_t *)g->pcmBuf;
    g->outDesc.reserved    = 0;
    *actual = &g->outDesc;

    opus_log_hex("SetOutput reqFmt=", requested->format);
    opus_log_hex("SetOutput reqRate=", requested->sampleRate);

    /* If caller asked for a different format, bit depth, channel count, or rate
     * (e.g. Mac hardware 44.1 kHz), return paramErr so Sound Manager inserts
     * Apple's built-in rate/format converter downstream. */
    if (requested->format != kOpusFormatTwos ||
        requested->sampleSize != 16 ||
        requested->numChannels != g->outDesc.numChannels ||
        requested->sampleRate != OPUS_SAMPLE_RATE_FIXED) {
        return kOpusParamErr;
    }
    return kOpusNoErr;
}

static OpusComponentResult OpusGetInfo(OpusGlobals *g, OpusSoundSource sourceID,
                                       uint32_t selector, void *infoPtr)
{
    (void)sourceID;
    if (!g || !infoPtr)
        return kOpusParamErr;

    switch (selector) {
    case kOpusSiCompressionFactor: {
        OpusCompressionInfo *ci = (OpusCompressionInfo *)infoPtr;
        ci->recordSize       = (int32_t)sizeof(OpusCompressionInfo);
        ci->format           = kOpusFormatOpus;
        ci->compressionID    = kOpusVariableCompression;
        ci->samplesPerPacket = g->samplesPerPacket;
        ci->bytesPerPacket   = 0; /* VBR */
        ci->bytesPerFrame    = 0; /* VBR */
        ci->bytesPerSample   = 2; /* 16-bit PCM output */
        ci->futureUse1       = 0;
        return kOpusNoErr;
    }
    case kOpusSiCompressionMaxPktSize:
        *(uint32_t *)infoPtr = 4000;
        return kOpusNoErr;
    case kOpusSiNumberChannels:
        *(int16_t *)infoPtr = (int16_t)g->channels;
        return kOpusNoErr;
    case kOpusSiSampleRate:
        *(uint32_t *)infoPtr = OPUS_SAMPLE_RATE_FIXED;
        return kOpusNoErr;
    case kOpusSiSampleSize:
        *(int16_t *)infoPtr = 16;
        return kOpusNoErr;
    default:
        return kOpusSiUnknownInfoType;
    }
}

static OpusComponentResult OpusSetInfo(OpusGlobals *g, OpusSoundSource sourceID,
                                       uint32_t selector, void *infoPtr)
{
    (void)sourceID;
    if (!g)
        return kOpusParamErr;

    if (selector == kOpusSiDecompressionParams && infoPtr) {
        OpusDOpsConfig cfg;
        memset(&cfg, 0, sizeof(cfg));
        opus_parse_decompression_atoms((const uint8_t *)infoPtr, &cfg);
        if (cfg.valid) {
            g->dops = cfg;
            opus_log_hex("SetInfo dOps ch=", (uint32_t)cfg.channels);
            opus_log_hex("SetInfo dOps preSkip=", (uint32_t)cfg.preSkip);
            if (cfg.channels != g->channels || !g->dec) {
                if (init_opus_decoder(g, cfg.channels) != 0)
                    return kOpusMemFullErr;
            } else if (g->dec) {
                opus_decoder_ctl(g->dec, OPUS_SET_GAIN(cfg.outputGain));
            }
            g->preSkipRemaining = (uint32_t)cfg.preSkip;
        }
        return kOpusNoErr;
    }

    return kOpusSiUnknownInfoType;
}

static int fetch_next_source_buffer(OpusGlobals *g)
{
    exhaust_upstream_buffer(g);
    clear_source_cursor(g);
    OpusSoundComponentData *src = NULL;
    OpusComponentResult err = pull_upstream(g->sourceComponent, &src);
    if (err != kOpusNoErr || !src)
        return -1;

    /* Check for QuickTime 6 ExtendedSoundComponentData */
    if (src->flags & kOpusExtendedSoundData) {
        OpusExtendedSoundComponentData *ext = (OpusExtendedSoundComponentData *)src;
        int32_t eflags = ext->extendedFlags;

        if ((eflags & kOpusExtBufferFlagsValid) &&
            (ext->bufferFlags & kOpusExtBufferIsDiscontinuous)) {
            if (g->dec)
                opus_decoder_ctl(g->dec, OPUS_RESET_STATE);
            g->preSkipRemaining = g->dops.valid ? (uint32_t)g->dops.preSkip : 0;
        }

        if (g->callsLogged < 5) {
            opus_log_hex("GetSrc extFlags=", (uint32_t)eflags);
            opus_log_hex("GetSrc bufSize=", (uint32_t)ext->bufferSize);
            opus_log_hex("GetSrc frameCnt=", (uint32_t)ext->frameCount);
            g->callsLogged++;
        }

        if (!src->buffer || ((eflags & kOpusExtBufferSizeValid) && ext->bufferSize <= 0))
            return 0; /* EOF */

        g->srcData    = src;
        g->srcBase    = src->buffer;
        g->srcBufSize = (eflags & kOpusExtBufferSizeValid) ? ext->bufferSize : 0;

        if ((eflags & kOpusExtFrameSizesValid) && ext->frameSizesArray && ext->frameCount > 0) {
            g->srcUsesArray  = 1;
            g->srcFrameCount = ext->frameCount;
            g->srcFrameSizes = ext->frameSizesArray;
            return 1;
        }
        if ((eflags & kOpusExtCommonFrameSizeValid) && ext->commonFrameSize > 0 && g->srcBufSize > 0) {
            g->srcUsesCommon = 1;
            g->srcCommonSize = ext->commonFrameSize;
            g->srcFrameCount = g->srcBufSize / ext->commonFrameSize;
            return g->srcFrameCount > 0 ? 1 : 0;
        }
        if (g->srcBufSize > 0) {
            /* Single Opus packet in buffer */
            g->srcFrameCount = 1;
            return 1;
        }
        return 0;
    }

    /* Non-extended SoundComponentData fallback */
    if (!src->buffer || src->sampleCount <= 0)
        return 0;
    g->srcData       = src;
    g->srcBase       = src->buffer;
    g->srcBufSize    = src->sampleCount;
    g->srcFrameCount = 1;
    return 1;
}

static OpusComponentResult OpusGetSourceData(OpusGlobals *g, OpusSoundComponentData **sourceData)
{
    if (!g || !sourceData)
        return kOpusParamErr;

    /* If downstream Sound Manager hasn't finished consuming our previous PCM
     * buffer yet, return the remaining frames untouched. */
    if (g->outDesc.sampleCount > 0) {
        *sourceData = &g->outDesc;
        return kOpusNoErr;
    }

    if (!g->dec && init_opus_decoder(g, g->channels > 0 ? g->channels : 2) != 0)
        return kOpusMemFullErr;

    int32_t outFrames = 0;

    while (outFrames < OPUS_BATCH_TARGET) {
        /* Pull a fresh upstream buffer if we have consumed the current one. */
        if (!g->srcData || g->srcFrameIdx >= g->srcFrameCount) {
            int got = fetch_next_source_buffer(g);
            if (got <= 0) {
                /* EOF or error: flush any frames already decoded first. */
                break;
            }
        }

        /* Determine the next Opus packet pointer and byte length. */
        int32_t pktLen = 0;
        if (g->srcUsesArray) {
            pktLen = g->srcFrameSizes[g->srcFrameIdx];
        } else if (g->srcUsesCommon) {
            pktLen = g->srcCommonSize;
        } else {
            pktLen = g->srcBufSize - g->srcByteOff;
        }

        if (pktLen <= 0 || (g->srcBufSize > 0 && g->srcByteOff + pktLen > g->srcBufSize)) {
            exhaust_upstream_buffer(g);
            continue;
        }

        const uint8_t *pkt = g->srcBase + g->srcByteOff;
        int avail = OPUS_MAX_FRAME_SAMPLES - outFrames;

        /* Check packet duration before decoding so we never overflow pcmBuf. */
        int pktSamples = opus_packet_get_nb_samples(pkt, pktLen, OPUS_SAMPLE_RATE);
        if (pktSamples > 0 && pktSamples > avail) {
            if (outFrames > 0)
                break; /* Return what we have; decode this packet next call. */
        }

        int decoded = opus_decode(g->dec, pkt, pktLen,
                                  g->pcmBuf + outFrames * g->channels,
                                  avail, 0);

        consume_upstream_packet(g, pktLen, decoded > 0 ? decoded : 960);
        g->packetsDecoded++;

        if (decoded < 0) {
            /* Corrupted packet: emit 20 ms silence rather than halting playback. */
            int sil = (avail >= 960) ? 960 : avail;
            memset(g->pcmBuf + outFrames * g->channels, 0,
                   (size_t)(sil * g->channels) * sizeof(int16_t));
            decoded = sil;
        } else if (decoded > 0) {
            g->samplesPerPacket = (uint16_t)decoded;
        }

        /* Apply RFC 7845 / MP4 dOps pre-skip cleanly without returning 0 frames. */
        if (g->preSkipRemaining > 0 && decoded > 0) {
            if ((uint32_t)decoded <= g->preSkipRemaining) {
                g->preSkipRemaining -= (uint32_t)decoded;
                continue;
            }
            int32_t drop = (int32_t)g->preSkipRemaining;
            int32_t keep = decoded - drop;
            memmove(g->pcmBuf + outFrames * g->channels,
                    g->pcmBuf + (outFrames + drop) * g->channels,
                    (size_t)(keep * g->channels) * sizeof(int16_t));
            g->preSkipRemaining = 0;
            decoded = keep;
        }

        outFrames += decoded;
        g->framesDecoded += (uint32_t)decoded;

        /* If we've finished the upstream buffer and already have PCM, return now
         * instead of blocking on another upstream I/O pull. */
        if (g->srcFrameIdx >= g->srcFrameCount && outFrames > 0)
            break;
    }

    g->outDesc.flags       = 0;
    g->outDesc.format      = kOpusFormatTwos;
    g->outDesc.numChannels = (int16_t)g->channels;
    g->outDesc.sampleSize  = 16;
    g->outDesc.sampleRate  = OPUS_SAMPLE_RATE_FIXED;
    g->outDesc.sampleCount = outFrames;
    g->outDesc.buffer      = (uint8_t *)g->pcmBuf;
    g->outDesc.reserved    = 0;
    *sourceData = &g->outDesc;
    return kOpusNoErr;
}

/* ---- Mac OS 9 Component Manager Dispatcher & RoutineDescriptors ---- */

#ifndef OPUS_SDEC_HOST_TEST

#define PINFO_R4             (OPUS_PASCAL_RESULT(OPUS_SZ_4))
#define PINFO_4              (PINFO_R4 | OPUS_PASCAL_PARAM(1, OPUS_SZ_4))
#define PINFO_4_4            (PINFO_4  | OPUS_PASCAL_PARAM(2, OPUS_SZ_4))
#define PINFO_4_2            (PINFO_4  | OPUS_PASCAL_PARAM(2, OPUS_SZ_2))
#define PINFO_4_4_4          (PINFO_4_4 | OPUS_PASCAL_PARAM(3, OPUS_SZ_4))
#define PINFO_4_4_4_4        (PINFO_4_4_4 | OPUS_PASCAL_PARAM(4, OPUS_SZ_4))

static OpusRoutineDescriptor g_rdOpen          = OPUS_BUILD_RD(PINFO_4_4,     OpusOpen);
static OpusRoutineDescriptor g_rdClose         = OPUS_BUILD_RD(PINFO_4_4,     OpusClose);
static OpusRoutineDescriptor g_rdCanDo         = OPUS_BUILD_RD(PINFO_4_2,     OpusCanDo);
static OpusRoutineDescriptor g_rdTarget        = OPUS_BUILD_RD(PINFO_4_4,     OpusTarget);
static OpusRoutineDescriptor g_rdSetSource     = OPUS_BUILD_RD(PINFO_4_4_4,   OpusSetSource);
static OpusRoutineDescriptor g_rdGetSource     = OPUS_BUILD_RD(PINFO_4_4_4,   OpusGetSource);
static OpusRoutineDescriptor g_rdGetSourceData = OPUS_BUILD_RD(PINFO_4_4,     OpusGetSourceData);
static OpusRoutineDescriptor g_rdSetOutput     = OPUS_BUILD_RD(PINFO_4_4_4,   OpusSetOutput);
static OpusRoutineDescriptor g_rdGetInfo       = OPUS_BUILD_RD(PINFO_4_4_4_4, OpusGetInfo);
static OpusRoutineDescriptor g_rdSetInfo       = OPUS_BUILD_RD(PINFO_4_4_4_4, OpusSetInfo);

static OpusComponentResult OpusSdecDispatch(OpusComponentParameters *params, void *storage)
{
    if (!params)
        return kOpusParamErr;

    if (!g_mac.ready)
        resolve_mac_symbols();

    OpusGlobals *g = (OpusGlobals *)storage;
    int16_t what = params->what;

    if (what == kOpusComponentVersionSelect)
        return kOpusComponentVersion;
    if (what == kOpusComponentRegisterSelect)
        return 0; /* 0 = register component */

    if (!g_mac.callWithStorage)
        return kOpusUnimpErr;

    switch (what) {
    case kOpusComponentOpenSelect:
        return g_mac.callWithStorage(storage, params, &g_rdOpen);
    case kOpusComponentCloseSelect:
        return g_mac.callWithStorage(storage, params, &g_rdClose);
    case kOpusComponentCanDoSelect:
        return g_mac.callWithStorage(storage, params, &g_rdCanDo);
    case kOpusComponentTargetSelect:
        return g_mac.callWithStorage(storage, params, &g_rdTarget);
    case kOpusSoundSetSourceSelect:
        return g_mac.callWithStorage(storage, params, &g_rdSetSource);
    case kOpusSoundGetSourceSelect:
        return g_mac.callWithStorage(storage, params, &g_rdGetSource);
    case kOpusSoundGetSourceDataSelect:
        return g_mac.callWithStorage(storage, params, &g_rdGetSourceData);
    case kOpusSoundSetOutputSelect:
        return g_mac.callWithStorage(storage, params, &g_rdSetOutput);
    case kOpusSoundGetInfoSelect: {
        OpusComponentResult r = g_mac.callWithStorage(storage, params, &g_rdGetInfo);
        if (r == kOpusSiUnknownInfoType && g && g->sourceComponent && g_mac.delegateCall)
            return g_mac.delegateCall(params, g->sourceComponent);
        return r;
    }
    case kOpusSoundSetInfoSelect: {
        OpusComponentResult r = g_mac.callWithStorage(storage, params, &g_rdSetInfo);
        if (r == kOpusSiUnknownInfoType && g && g->sourceComponent && g_mac.delegateCall)
            return g_mac.delegateCall(params, g->sourceComponent);
        return r;
    }
    case kOpusSoundStopSourceSelect:
    case kOpusSoundPlaySourceBufferSelect:
        if (g)
            reset_stream(g);
        if (g && g->sourceComponent && g_mac.delegateCall)
            return g_mac.delegateCall(params, g->sourceComponent);
        return kOpusNoErr;
    case kOpusSoundStartSourceSelect:
    case kOpusSoundPauseSourceSelect:
    case kOpusSoundAddSourceSelect:
    case kOpusSoundRemoveSourceSelect:
        if (g && g->sourceComponent && g_mac.delegateCall)
            return g_mac.delegateCall(params, g->sourceComponent);
        return kOpusNoErr;
    default:
        if (what > 0 && g && g->sourceComponent && g_mac.delegateCall)
            return g_mac.delegateCall(params, g->sourceComponent);
        return kOpusBadComponentSelector;
    }
}

/* Main entry RoutineDescriptor exported by opus_sdec.exp and patched as the
 * PEF loader header's main symbol by tools/pack_opus_component.py (Layout B1). */
OpusRoutineDescriptor OpusSdecDispatchRD = OPUS_BUILD_RD(PINFO_4_4, OpusSdecDispatch);

#else /* OPUS_SDEC_HOST_TEST */

void *opus_sdec_host_open(OpusComponentInstance source)
{
    OpusGlobals *g = (OpusGlobals *)calloc(1, sizeof(OpusGlobals));
    if (!g)
        return NULL;
    g->samplesPerPacket = 960;
    if (init_opus_decoder(g, 2) != 0) {
        free(g);
        return NULL;
    }
    g->sourceComponent = source;
    return g;
}

void opus_sdec_host_close(void *g)
{
    OpusClose((OpusGlobals *)g, NULL);
}

OpusComponentResult opus_sdec_host_set_info(void *g, uint32_t selector, void *infoPtr)
{
    return OpusSetInfo((OpusGlobals *)g, NULL, selector, infoPtr);
}

OpusComponentResult opus_sdec_host_get_info(void *g, uint32_t selector, void *infoPtr)
{
    return OpusGetInfo((OpusGlobals *)g, NULL, selector, infoPtr);
}

OpusComponentResult opus_sdec_host_set_output(void *g, OpusSoundComponentData *req,
                                              OpusSoundComponentData **act)
{
    return OpusSetOutput((OpusGlobals *)g, req, act);
}

OpusComponentResult opus_sdec_host_get_source_data(void *g, OpusSoundComponentData **outData)
{
    return OpusGetSourceData((OpusGlobals *)g, outData);
}

OpusComponentResult opus_sdec_host_stop(void *g)
{
    if (g)
        reset_stream((OpusGlobals *)g);
    return kOpusNoErr;
}

#endif /* OPUS_SDEC_HOST_TEST */
