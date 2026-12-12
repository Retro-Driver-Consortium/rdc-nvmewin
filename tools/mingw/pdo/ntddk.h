/* MinGW-w64 build prelude for nvmepdo.c (tools\mingw\mkdrv.sh): MinGW's wdm.h uses SYSTEM_POWER_STATE_CONTEXT
   in IO_STACK_LOCATION but defines it only for Vista and later */
#ifndef _BINC2_NTDDK_H_
#define _BINC2_NTDDK_H_
typedef struct _SYSTEM_POWER_STATE_CONTEXT {
  __extension__ union {
    __extension__ struct {
      unsigned long Reserved1:8, TargetSystemState:4, EffectiveSystemState:4, CurrentSystemState:4,
                    IgnoreHibernationPath:1, PseudoTransition:1, Reserved2:10;
    };
    unsigned long ContextAsUlong;
  };
} SYSTEM_POWER_STATE_CONTEXT, *PSYSTEM_POWER_STATE_CONTEXT;
/* tools\mingw\nvcrt.c builds memset/memcpy/memcmp/memmove with -mrtd (callee pops). MinGW's
   string.h declares them __cdecl, so a call compiled against that prototype leaves the
   arguments on the stack the callee already removed (ESP 12 bytes off per call: a double
   fault on XP). Hide its declarations, as inc\miniport.h does, and declare them plainly
   (-mrtd); a later __cdecl declaration is then a compile error, not a wrong call. */
#define memset __binc_memset_decl
#define memcpy __binc_memcpy_decl
#define memcmp __binc_memcmp_decl
#define memmove __binc_memmove_decl
#include_next <ntddk.h>
#undef memset
#undef memcpy
#undef memcmp
#undef memmove
void *memset(void *s, int c, size_t n);
void *memcpy(void *d, const void *s, size_t n);
int memcmp(const void *a, const void *b, size_t n);

/* The other PnP/ISA interfaces are supplied by MinGW's DDK headers. */
NTSYSAPI NTSTATUS NTAPI RtlUnicodeToMultiByteN(PCHAR MultiByteString, ULONG MaxBytesInMultiByteString,
                                              PULONG BytesInMultiByteString, PCWCH UnicodeString,
                                              ULONG BytesInUnicodeString);
#endif
