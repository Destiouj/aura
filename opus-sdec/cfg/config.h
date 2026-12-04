/* libopus 1.5.2 configuration for Mac OS 9 PowerPC QuickTime 6 'sdec' component.
 * Fixed-point decode only, static pseudostack (no alloca / VLA stack overflow on
 * Mac OS 9's small Sound Manager stack, no FPU register usage at deferred-task time,
 * no libm / malloc dependencies). */
#ifndef OPUS_SDEC_CONFIG_H
#define OPUS_SDEC_CONFIG_H

#define OPUS_BUILD 1
#define FIXED_POINT 1
#define DISABLE_FLOAT_API 1
#define NONTHREADSAFE_PSEUDOSTACK 1
#define CUSTOM_SUPPORT 1
#define PACKAGE_VERSION "1.5.2"

#define HAVE_STDINT_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRING_H 1

/* #undef OPUS_HAVE_RTCD */

#if defined(__GNUC__) || defined(__clang__)
#define OPUS_RESTRICT __restrict__
#else
#define OPUS_RESTRICT
#endif

#endif /* OPUS_SDEC_CONFIG_H */
