/* QuickTime 6 / Mac OS 9 Sound Decompressor ('sdec') definitions for Opus.
 * Clean-room structs & constants matching Apple Sound Manager 3.x / QuickTime 6
 * binary ABI on PowerPC Mac OS 9, with zero dependency on proprietary SDK headers. */
#ifndef OPUS_SDEC_H
#define OPUS_SDEC_H

#include <stdint.h>
#include <stddef.h>

#define OPUS_FOURCC(a, b, c, d) \
    (((uint32_t)(uint8_t)(a) << 24) | ((uint32_t)(uint8_t)(b) << 16) | \
     ((uint32_t)(uint8_t)(c) << 8)  |  (uint32_t)(uint8_t)(d))

/* Component identity */
#define kOpusComponentType         OPUS_FOURCC('s', 'd', 'e', 'c')
#define kOpusComponentSubType      OPUS_FOURCC('O', 'p', 'u', 's')
#define kOpusComponentManufacturer OPUS_FOURCC('O', 'p', 'u', 's')
#define kOpusComponentVersion      0x00010000L

/* Common Mac OS error codes */
enum {
    kOpusNoErr                = 0,
    kOpusParamErr             = -50,
    kOpusMemFullErr           = -108,
    kOpusUnimpErr             = -4,
    kOpusSiUnknownInfoType    = -231,
    kOpusBadComponentSelector = (int32_t)0x80008002UL
};

/* Standard Component Manager selectors */
enum {
    kOpusComponentOpenSelect       = -1,
    kOpusComponentCloseSelect      = -2,
    kOpusComponentCanDoSelect      = -3,
    kOpusComponentVersionSelect    = -4,
    kOpusComponentRegisterSelect   = -5,
    kOpusComponentTargetSelect     = -6,
    kOpusComponentUnregisterSelect = -7
};

/* Sound Component selectors (Sound.h) */
enum {
    kOpusSoundInitOutputDeviceSelect = 0x0001,
    kOpusSoundSetSourceSelect        = 0x0002,
    kOpusSoundGetSourceSelect        = 0x0003,
    kOpusSoundGetSourceDataSelect    = 0x0004,
    kOpusSoundSetOutputSelect        = 0x0005,
    kOpusSoundAddSourceSelect        = 0x0101,
    kOpusSoundRemoveSourceSelect     = 0x0102,
    kOpusSoundGetInfoSelect          = 0x0103,
    kOpusSoundSetInfoSelect          = 0x0104,
    kOpusSoundStartSourceSelect      = 0x0105,
    kOpusSoundStopSourceSelect       = 0x0106,
    kOpusSoundPauseSourceSelect      = 0x0107,
    kOpusSoundPlaySourceBufferSelect = 0x0108
};

/* Audio formats */
#define kOpusFormatTwos            OPUS_FOURCC('t', 'w', 'o', 's') /* 16-bit big-endian PCM */
#define kOpusFormatSowt            OPUS_FOURCC('s', 'o', 'w', 't') /* 16-bit little-endian PCM */
#define kOpusFormatNone            OPUS_FOURCC('N', 'O', 'N', 'E')
#define kOpusFormatRaw             OPUS_FOURCC('r', 'a', 'w', ' ')
#define kOpusFormatOpus            OPUS_FOURCC('O', 'p', 'u', 's')

/* Sound info selectors */
#define kOpusSiCompressionFactor      OPUS_FOURCC('c', 'm', 'f', 'a')
#define kOpusSiCompressionMaxPktSize  OPUS_FOURCC('c', 'm', 'x', 'p')
#define kOpusSiDecompressionParams    OPUS_FOURCC('w', 'a', 'v', 'e')
#define kOpusSiNumberChannels         OPUS_FOURCC('c', 'h', 'a', 'n')
#define kOpusSiSampleRate             OPUS_FOURCC('s', 'r', 'a', 't')
#define kOpusSiSampleSize             OPUS_FOURCC('s', 's', 'i', 'z')
#define kOpusSiSourceIsExhausted      OPUS_FOURCC('s', 'r', 'c', 'x')

/* Atom types inside siDecompressionParams */
#define kOpusAtomFrma              OPUS_FOURCC('f', 'r', 'm', 'a')
#define kOpusAtomWave              OPUS_FOURCC('w', 'a', 'v', 'e')
#define kOpusAtomDOps              OPUS_FOURCC('d', 'O', 'p', 's')
#define kOpusAtomTerminator        0x00000000UL

/* SoundComponentData.flags */
#define kOpusExtendedSoundData     (1L << 14)

/* ExtendedSoundComponentData.extendedFlags */
enum {
    kOpusExtSampleCountNotValid  = (1L << 0),
    kOpusExtBufferSizeValid      = (1L << 1),
    kOpusExtFrameSizesValid      = (1L << 2),
    kOpusExtCommonFrameSizeValid = (1L << 3),
    kOpusExtExtensionsValid      = (1L << 4),
    kOpusExtBufferFlagsValid     = (1L << 5)
};

/* ExtendedSoundComponentData.bufferFlags */
enum {
    kOpusExtBufferIsDiscontinuous = (1L << 0),
    kOpusExtBufferIsFirstBuffer   = (1L << 1)
};

/* CompressionInfo.compressionID */
#define kOpusVariableCompression   (-2)

/* SoundComponentData (32 bytes, natural 4-byte alignment) */
typedef struct OpusSoundComponentData {
    int32_t  flags;
    uint32_t format;
    int16_t  numChannels;
    int16_t  sampleSize;
    uint32_t sampleRate;   /* UnsignedFixed 16.16 */
    int32_t  sampleCount;  /* sample frames (per-channel) */
    uint8_t *buffer;
    int32_t  reserved;
} OpusSoundComponentData;

/* QuickTime 6 ExtendedSoundComponentData (72 bytes) */
typedef struct OpusExtendedSoundComponentData {
    OpusSoundComponentData desc;
    int32_t  recordSize;
    int32_t  extendedFlags;
    int32_t  bufferSize;
    int32_t  frameCount;
    int32_t *frameSizesArray;
    int32_t  commonFrameSize;
    void    *extensionsPtr;
    int32_t  extensionsSize;
    uint32_t bufferFlags;
    uint32_t bufferFlagsMask;
} OpusExtendedSoundComponentData;

/* CompressionInfo (20 bytes) */
typedef struct OpusCompressionInfo {
    int32_t  recordSize;
    uint32_t format;
    int16_t  compressionID;
    uint16_t samplesPerPacket;
    uint16_t bytesPerPacket;
    uint16_t bytesPerFrame;
    uint16_t bytesPerSample;
    uint16_t futureUse1;
} OpusCompressionInfo;

/* Component Manager types */
typedef void *OpusComponentInstance;
typedef void *OpusSoundSource;
typedef int32_t OpusComponentResult;

typedef struct OpusComponentParameters {
    uint8_t  flags;
    uint8_t  paramSize;
    int16_t  what;
    uint32_t params[1];
} OpusComponentParameters;

/* Classic Mac OS MixedMode RoutineDescriptor (32 bytes on PPC) */
#define OPUS_MIXED_MODE_MAGIC 0xAAFEU
#define OPUS_RD_VERSION       7
#define OPUS_PPC_ISA          1
#define OPUS_RD_FLAGS_NATIVE  4 /* kProcDescriptorIsAbsolute | kFragmentIsPrepared | kUseNativeISA */

#define OPUS_SZ_NONE 0UL
#define OPUS_SZ_1    1UL
#define OPUS_SZ_2    2UL
#define OPUS_SZ_4    3UL

#define OPUS_PASCAL_RESULT(sz)      ((uint32_t)(sz) << 4)
#define OPUS_PASCAL_PARAM(idx, sz)  ((uint32_t)(sz) << (6 + (((idx) - 1) * 2)))

typedef struct OpusRoutineRecord {
    uint32_t procInfo;
    int8_t   reserved1;
    int8_t   ISA;
    uint16_t routineFlags;
    void    *procDescriptor;
    uint32_t reserved2;
    uint32_t selector;
} OpusRoutineRecord;

typedef struct OpusRoutineDescriptor {
    uint16_t goMixedModeTrap;
    int8_t   version;
    uint8_t  routineDescriptorFlags;
    uint32_t reserved1;
    uint8_t  reserved2;
    uint8_t  selectorInfo;
    uint16_t routineCount;
    OpusRoutineRecord routineRecords[1];
} OpusRoutineDescriptor;

#define OPUS_BUILD_RD(pinfo, fn) \
    { \
        OPUS_MIXED_MODE_MAGIC, \
        OPUS_RD_VERSION, \
        0, \
        0, \
        0, \
        0, \
        0, \
        { { (pinfo), 0, OPUS_PPC_ISA, OPUS_RD_FLAGS_NATIVE, (void *)(fn), 0, 0 } } \
    }

/* Parsed OpusSpecificBox ('dOps') parameters */
typedef struct OpusDOpsConfig {
    int      valid;
    int      channels;    /* 1 or 2 */
    uint16_t preSkip;     /* samples at 48 kHz to discard at stream start/seek */
    uint32_t inputRate;   /* informational original sample rate */
    int16_t  outputGain;  /* Q7.8 dB */
} OpusDOpsConfig;

/* Parse an Audio Atom list (siDecompressionParams) looking for a 'dOps' atom. */
void opus_parse_decompression_atoms(const uint8_t *atoms, OpusDOpsConfig *cfg);

#ifdef OPUS_SDEC_HOST_TEST
/* Host-test entry points (bypass Component Manager & MixedMode). */
void *opus_sdec_host_open(OpusComponentInstance source);
void  opus_sdec_host_close(void *g);
OpusComponentResult opus_sdec_host_set_info(void *g, uint32_t selector, void *infoPtr);
OpusComponentResult opus_sdec_host_get_info(void *g, uint32_t selector, void *infoPtr);
OpusComponentResult opus_sdec_host_set_output(void *g, OpusSoundComponentData *req, OpusSoundComponentData **act);
OpusComponentResult opus_sdec_host_get_source_data(void *g, OpusSoundComponentData **outData);
OpusComponentResult opus_sdec_host_stop(void *g);
/* Callback implemented by the host test harness. */
extern OpusComponentResult opus_host_pull_source_data(OpusComponentInstance src, OpusSoundComponentData **out);
#endif

#endif /* OPUS_SDEC_H */
