/*
 * nvcrt.c - memset, memcpy and memcmp for the MinGW-w64 cross build of the
 * RDC NVMe driver for Windows (tools\mingw\mkdrv.sh). The driver is built
 * with -mrtd (stdcall, like the DDK's /Gz) and without a C runtime, so
 * these are stdcall too; the source declares none of them.
 */
typedef unsigned int size_t;

void *memset(void *s, int c, size_t n)
{
    unsigned char *p = (unsigned char *)s;
    unsigned long long w = (unsigned char)c;

    w |= w << 8; w |= w << 16; w |= w << 32;

    while (n && ((unsigned long)p & 7)) { *p++ = (unsigned char)c; n--; }
    while (n >= 8) { *(unsigned long long *)p = w; p += 8; n -= 8; }
    while (n--) *p++ = (unsigned char)c;
    return s;
}

void *memcpy(void *d, const void *s, size_t n)
{
    unsigned char *dp = (unsigned char *)d;
    const unsigned char *sp = (const unsigned char *)s;

    if ((((unsigned long)dp ^ (unsigned long)sp) & 7) == 0) {
        while (n && ((unsigned long)dp & 7)) { *dp++ = *sp++; n--; }
        while (n >= 8) {
            *(unsigned long long *)dp = *(const unsigned long long *)sp;
            dp += 8; sp += 8; n -= 8;
        }
    }
    while (n) { *dp++ = *sp++; n--; }
    return d;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *p = (const unsigned char *)a;
    const unsigned char *q = (const unsigned char *)b;

    while (n) {
        if (*p != *q) return *p - *q;
        p++; q++; n--;
    }
    return 0;
}
