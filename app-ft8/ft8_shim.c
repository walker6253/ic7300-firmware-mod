/* Small libc shim for the ft8_lib build on top of the homebrew SDK.
 *
 * The SDK is freestanding (-nostdlib): it provides memset/memcpy/strlen in libc.c and
 * hb_malloc/hb_calloc/hb_free/hb_realloc in heap.c. ft8_lib calls the standard names, so map
 * them here, and stub out the few debug printf()s. `__errno` satisfies newlib's libm when we
 * link -lm for sinf/cosf/log10f/expf/sqrtf. */
#include <stddef.h>
#include <stdarg.h>

#include "hb/heap.h"

int __errno;
void *_impure_ptr;                      /* satisfy newlib's fprintf path (stubbed below) */

void *malloc(size_t n)          { return hb_malloc(n); }
void free(void *p)              { hb_free(p); }
void *calloc(size_t c, size_t s){ return hb_calloc(c, s); }
void *realloc(void *p, size_t n){ return hb_realloc(p, n); }

int printf(const char *fmt, ...) { (void)fmt; return 0; }
int vprintf(const char *fmt, va_list ap) { (void)fmt; (void)ap; return 0; }
int fprintf(void *stream, const char *fmt, ...) { (void)stream; (void)fmt; return 0; }
void exit(int code) { (void)code; for (;;) { } }

void *memmove(void *dst, const void *src, size_t n)
{
    unsigned char *d = dst;
    const unsigned char *s = src;
    if (d < s) {
        while (n--)
            *d++ = *s++;
    } else {
        d += n;
        s += n;
        while (n--)
            *--d = *--s;
    }
    return dst;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *x = a, *y = b;
    while (n--) {
        if (*x != *y)
            return *x - *y;
        x++;
        y++;
    }
    return 0;
}

char *strcpy(char *dst, const char *src)
{
    char *d = dst;
    while ((*d++ = *src++))
        ;
    return dst;
}

char *strncpy(char *dst, const char *src, size_t n)
{
    char *d = dst;
    while (n && (*d++ = *src++))
        --n;
    while (n--)
        *d++ = 0;
    return dst;
}

char *stpcpy(char *dst, const char *src)
{
    while ((*dst++ = *src++))
        ;
    return dst - 1;
}

char *strcat(char *dst, const char *src)
{
    char *d = dst;
    while (*d)
        d++;
    while ((*d++ = *src++))
        ;
    return dst;
}

int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return (unsigned char)*a - (unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t n)
{
    while (n && *a && *a == *b)
        a++, b++, --n;
    return n ? (unsigned char)*a - (unsigned char)*b : 0;
}

char *strchr(const char *s, int c)
{
    while (*s) {
        if (*s == (char)c)
            return (char *)s;
        s++;
    }
    return (char)0;
}

int atoi(const char *s)
{
    int sign = 1;
    int v = 0;
    while (*s == ' ' || *s == '\t')
        s++;
    if (*s == '-') {
        sign = -1;
        s++;
    } else if (*s == '+') {
        s++;
    }
    while (*s >= '0' && *s <= '9') {
        v = v * 10 + (*s - '0');
        s++;
    }
    return sign * v;
}

size_t strnlen(const char *s, size_t max)
{
    size_t n = 0;
    while (n < max && s[n])
        n++;
    return n;
}
