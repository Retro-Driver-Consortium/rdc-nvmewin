#ifndef NVME_INFO_H
#define NVME_INFO_H

#ifdef NVMEWIN_W9X
#include "nvmediag9x.h"
#endif

typedef struct _NVMEWIN_INFO {
    ULONG Version;                                  // NVMEWIN_DRIVER_VERSION
    ULONG NvmeVersion;                              // controller VS register
    ULONG Flags;                                    // NVMEWIN_INFO_xxx
    ULONG LunCount;
    ULONG PowerState;                               // current NVMe power state
    ULONG MaxTransfer;                              // bytes
    ULONG QueueDepthMax;
    ULONG InterruptCount;
    ULONG NamespaceId[NVMEWIN_INFO_LUNS];            // the first eight
    ULONG BlockSize[NVMEWIN_INFO_LUNS];
    ULONGLONG SizeInBlocks[NVMEWIN_INFO_LUNS];
    // 3.3: only when the buffer has room for them
    ULONG IoQueues;                                 // I/O queue pairs in use
    ULONG IoQueueEntries;                           // entries per queue
#ifdef NVMEWIN_W9X
    NVME_SRB_SIZES9X SrbSizes;
    NVME_SPLIT_STATS9X SplitStats;
#endif
} NVMEWIN_INFO, *PNVMEWIN_INFO;
#define NVMEWIN_INFO_SIZE_V1             ((ULONG)FIELD_OFFSET(NVMEWIN_INFO, IoQueues))

#ifdef NVMEWIN_W9X
#define NVMEWIN_INFO_SIZE_QUEUES ((ULONG)FIELD_OFFSET(NVMEWIN_INFO, SrbSizes))

#define NVMEWIN_INFO_SIZE_C1 ((ULONG)FIELD_OFFSET(NVMEWIN_INFO, SplitStats))

static __inline ULONG NvmeInfoSize9x(ULONG Length)
{
    if (Length >= sizeof(NVMEWIN_INFO)) return sizeof(NVMEWIN_INFO);
    if (Length >= NVMEWIN_INFO_SIZE_C1) return NVMEWIN_INFO_SIZE_C1;
    if (Length >= NVMEWIN_INFO_SIZE_QUEUES) return NVMEWIN_INFO_SIZE_QUEUES;
    if (Length >= NVMEWIN_INFO_SIZE_V1) return NVMEWIN_INFO_SIZE_V1;
    return 0;
}
#endif

#endif
