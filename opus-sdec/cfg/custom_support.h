/* Custom memory/scratch hooks for libopus inside a Mac OS 9 QuickTime 6 'sdec'.
 * All decoder state is allocated once via opus_decoder_init() in pre-allocated
 * component storage; scratch space lives in a single static BSS pseudostack so
 * SoundComponentGetSourceData never calls malloc/NewPtr and never overflows
 * Mac OS 9's Sound Manager stack. */
#ifndef OPUS_SDEC_CUSTOM_SUPPORT_H
#define OPUS_SDEC_CUSTOM_SUPPORT_H

#include <stddef.h>

#define OVERRIDE_OPUS_ALLOC 1
#define OVERRIDE_OPUS_REALLOC 1
#define OVERRIDE_OPUS_FREE 1
#define OVERRIDE_OPUS_ALLOC_SCRATCH 1

extern void *opus_sdec_alloc_scratch(size_t size);

static OPUS_INLINE void *opus_alloc(size_t size)
{
    (void)size;
    return NULL;
}

static OPUS_INLINE void *opus_realloc(void *ptr, size_t size)
{
    (void)ptr;
    (void)size;
    return NULL;
}

static OPUS_INLINE void opus_free(void *ptr)
{
    (void)ptr;
}

static OPUS_INLINE void *opus_alloc_scratch(size_t size)
{
    return opus_sdec_alloc_scratch(size);
}

#endif /* OPUS_SDEC_CUSTOM_SUPPORT_H */
