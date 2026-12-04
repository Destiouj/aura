/* Minimal freestanding libc + static pseudostack for the Mac OS 9 Opus 'sdec'.
 * Compiled with -fno-builtin -fno-tree-loop-distribute-patterns so GCC does
 * not turn memcpy/memset loops back into self-calls. */
#include <stddef.h>
#include <stdint.h>

/* 128 KB static scratch buffer for libopus NONTHREADSAFE_PSEUDOSTACK
 * (GLOBAL_STACK_SIZE in libopus 1.5.2 is 99532 bytes). */
static uint64_t g_opus_scratch_buf[131072 / sizeof(uint64_t)];

void *opus_sdec_alloc_scratch(size_t size)
{
    if (size > sizeof(g_opus_scratch_buf))
        return NULL;
    return (void *)g_opus_scratch_buf;
}

#ifndef OPUS_SDEC_HOST_TEST

void *memcpy(void *dst, const void *src, size_t n)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    if ((((uintptr_t)d | (uintptr_t)s) & 3U) == 0) {
        uint32_t *dw = (uint32_t *)d;
        const uint32_t *sw = (const uint32_t *)s;
        while (n >= 16) {
            dw[0] = sw[0];
            dw[1] = sw[1];
            dw[2] = sw[2];
            dw[3] = sw[3];
            dw += 4;
            sw += 4;
            n -= 16;
        }
        while (n >= 4) {
            *dw++ = *sw++;
            n -= 4;
        }
        d = (unsigned char *)dw;
        s = (const unsigned char *)sw;
    }
    while (n--)
        *d++ = *s++;
    return dst;
}

void *memmove(void *dst, const void *src, size_t n)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    if (d == s || n == 0)
        return dst;
    if (d < s || d >= s + n)
        return memcpy(dst, src, n);
    d += n;
    s += n;
    while (n--)
        *--d = *--s;
    return dst;
}

void *memset(void *dst, int c, size_t n)
{
    unsigned char *d = (unsigned char *)dst;
    unsigned char b = (unsigned char)c;
    while (n && ((uintptr_t)d & 3U)) {
        *d++ = b;
        n--;
    }
    if (n >= 4) {
        uint32_t w = (uint32_t)b * 0x01010101U;
        uint32_t *dw = (uint32_t *)d;
        while (n >= 16) {
            dw[0] = w;
            dw[1] = w;
            dw[2] = w;
            dw[3] = w;
            dw += 4;
            n -= 16;
        }
        while (n >= 4) {
            *dw++ = w;
            n -= 4;
        }
        d = (unsigned char *)dw;
    }
    while (n--)
        *d++ = b;
    return dst;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *x = (const unsigned char *)a;
    const unsigned char *y = (const unsigned char *)b;
    for (; n; n--, x++, y++) {
        if (*x != *y)
            return (int)*x - (int)*y;
    }
    return 0;
}

size_t strlen(const char *s)
{
    const char *p = s;
    while (*p)
        p++;
    return (size_t)(p - s);
}

int abs(int x)
{
    return x < 0 ? -x : x;
}

void abort(void)
{
    __builtin_trap();
}

#endif /* !OPUS_SDEC_HOST_TEST */
