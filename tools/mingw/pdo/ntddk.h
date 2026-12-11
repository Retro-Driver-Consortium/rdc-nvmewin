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
#include_next <ntddk.h>
#endif
