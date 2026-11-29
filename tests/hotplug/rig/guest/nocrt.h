#include <stddef.h>

#ifdef NV31_COMPAT
/* NT 3.1 exports lstrcpyA but has no bounded lstrcpynA. */
static void nv_copy_text(char *dest, const char *source, size_t capacity)
{
    while (capacity > 1 && *source) {
        *dest++ = *source++;
        --capacity;
    }
    if (capacity) *dest = 0;
}
#define lstrcpynA nv_copy_text
#endif

#pragma function(memset)
void * __cdecl memset(void *dest, int value, size_t length)
{
    volatile unsigned char *out = (volatile unsigned char *)dest;
    while (length--) *out++ = (unsigned char)value;
    return dest;
}
