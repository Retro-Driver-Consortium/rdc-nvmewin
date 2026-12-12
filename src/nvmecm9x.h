/* Windows 9x CONFIGMG services for checking allocated memory ranges. */
#ifndef _NVMECM9X_H_
#define _NVMECM9X_H_

#define NVME_CM_SUCCESS           0x00
#define NVME_CM_NO_SUCH_DEVNODE   0x0D
#define NVME_CM_NO_MORE_LOG_CONF  0x0E
#define NVME_CM_NO_MORE_RES_DES   0x0F
#define NVME_CM_ALLOC_LOG_CONF   2
#define NVME_CM_RESTYPE_MEM      1

/* CONFIGMG device 0033h, C calling convention, VxDCall jump form. */
#ifdef __GNUC__
#define NVME_CM_JUMP(lo, hi) __asm__ volatile(".byte 0xCD, 0x20, " #lo ", " #hi ", 0x33, 0x00")
__attribute__((naked)) static ULONG __cdecl
NvmeCmLocateDevNode(PULONG Node, PCHAR Id, ULONG Flags) { NVME_CM_JUMP(0x02, 0x80); }
__attribute__((naked)) static ULONG __cdecl
NvmeCmGetParent(PULONG Parent, ULONG Node, ULONG Flags) { NVME_CM_JUMP(0x03, 0x80); }
__attribute__((naked)) static ULONG __cdecl
NvmeCmGetChild(PULONG Child, ULONG Node, ULONG Flags) { NVME_CM_JUMP(0x04, 0x80); }
__attribute__((naked)) static ULONG __cdecl
NvmeCmGetSibling(PULONG Sibling, ULONG Node, ULONG Flags) { NVME_CM_JUMP(0x05, 0x80); }
__attribute__((naked)) static ULONG __cdecl
NvmeCmGetFirstLogConf(PULONG LogConf, ULONG Node, ULONG Flags) { NVME_CM_JUMP(0x1A, 0x80); }
__attribute__((naked)) static ULONG __cdecl
NvmeCmGetNextResDes(PULONG Result, ULONG Current, ULONG Type, PULONG ResourceId, ULONG Flags) { NVME_CM_JUMP(0x1F, 0x80); }
__attribute__((naked)) static ULONG __cdecl
NvmeCmGetResDesDataSize(PULONG Size, ULONG ResDes, ULONG Flags) { NVME_CM_JUMP(0x21, 0x80); }
__attribute__((naked)) static ULONG __cdecl
NvmeCmGetResDesData(ULONG ResDes, PVOID Data, ULONG Size, ULONG Flags) { NVME_CM_JUMP(0x22, 0x80); }
#else
#define NVME_CM_JUMP(lo, hi) __asm int 0x20 __asm _emit lo __asm _emit hi __asm _emit 0x33 __asm _emit 0x00
static __declspec(naked) ULONG __cdecl
NvmeCmLocateDevNode(PULONG Node, PCHAR Id, ULONG Flags) { NVME_CM_JUMP(0x02, 0x80) }
static __declspec(naked) ULONG __cdecl
NvmeCmGetParent(PULONG Parent, ULONG Node, ULONG Flags) { NVME_CM_JUMP(0x03, 0x80) }
static __declspec(naked) ULONG __cdecl
NvmeCmGetChild(PULONG Child, ULONG Node, ULONG Flags) { NVME_CM_JUMP(0x04, 0x80) }
static __declspec(naked) ULONG __cdecl
NvmeCmGetSibling(PULONG Sibling, ULONG Node, ULONG Flags) { NVME_CM_JUMP(0x05, 0x80) }
static __declspec(naked) ULONG __cdecl
NvmeCmGetFirstLogConf(PULONG LogConf, ULONG Node, ULONG Flags) { NVME_CM_JUMP(0x1A, 0x80) }
static __declspec(naked) ULONG __cdecl
NvmeCmGetNextResDes(PULONG Result, ULONG Current, ULONG Type, PULONG ResourceId, ULONG Flags) { NVME_CM_JUMP(0x1F, 0x80) }
static __declspec(naked) ULONG __cdecl
NvmeCmGetResDesDataSize(PULONG Size, ULONG ResDes, ULONG Flags) { NVME_CM_JUMP(0x21, 0x80) }
static __declspec(naked) ULONG __cdecl
NvmeCmGetResDesData(ULONG ResDes, PVOID Data, ULONG Size, ULONG Flags) { NVME_CM_JUMP(0x22, 0x80) }
#endif
#undef NVME_CM_JUMP

static BOOLEAN NvmeCmMemOverlap9x(ULONG Node, ULONG Lo, ULONG End, PBOOLEAN Overlap)
{
    union {
        UCHAR Bytes[256];
        struct {
            USHORT Count;
            USHORT Type;
            ULONG AllocBase;
            ULONG AllocEnd;
            USHORT Flags;
            USHORT Reserved;
        } Header;   // MEM_DES
    } data;
    ULONG current, next, status, count = 0, resourceId, size;

    *Overlap = FALSE;
    status = NvmeCmGetFirstLogConf(&current, Node, NVME_CM_ALLOC_LOG_CONF);
    if (status == NVME_CM_NO_MORE_LOG_CONF) return TRUE;
    if (status != NVME_CM_SUCCESS) return FALSE;
    for (;;) {
        status = NvmeCmGetNextResDes(&next, current, NVME_CM_RESTYPE_MEM, &resourceId, 0);
        if (status == NVME_CM_NO_MORE_RES_DES) return TRUE;
        if (status != NVME_CM_SUCCESS || ++count > 32) return FALSE;
        current = next;
        if (NvmeCmGetResDesDataSize(&size, current, 0) != NVME_CM_SUCCESS ||
            size < sizeof(data.Header) || size > sizeof(data.Bytes) ||
            NvmeCmGetResDesData(current, &data, size, 0) != NVME_CM_SUCCESS) return FALSE;
        if (NvmeMemDesOverlaps9x(data.Header.AllocBase, data.Header.AllocEnd, Lo, End)) {
            *Overlap = TRUE;
        }
    }
}

// Find the deepest owner, or check the target range outside the skipped nodes.
static BOOLEAN NvmeCmWalk9x(ULONG Root, ULONG Lo, ULONG End, const ULONG *Skip,
                            ULONG SkipCount, PULONG Owner)
{
    ULONG node = Root, next, status, nodes = 0, i;
    int depth = 0, bestDepth = -1;
    BOOLEAN overlap;

    for (;;) {
        if (++nodes > 2048) return FALSE;
        for (i = 0; i < SkipCount && Skip[i] != node; ++i) {}
        if (i == SkipCount) {
            if (!NvmeCmMemOverlap9x(node, Lo, End, &overlap)) return FALSE;
            if (Owner == NULL) {
                if (overlap) return FALSE;
            } else if (NvmeCmBetterOwner9x(depth, overlap, bestDepth)) {
                *Owner = node;
                bestDepth = depth;
            }
        }

        status = NvmeCmGetChild(&next, node, 0);
        if (status == NVME_CM_SUCCESS) {
            node = next;
            ++depth;
            continue;
        }
        if (status != NVME_CM_NO_SUCH_DEVNODE) return FALSE;

        // Find the next sibling, ascending through completed subtrees.
        while (depth != 0) {
            if (node == Root) return FALSE;
            status = NvmeCmGetSibling(&next, node, 0);
            if (status == NVME_CM_SUCCESS) break;
            if (status != NVME_CM_NO_SUCH_DEVNODE ||
                NvmeCmGetParent(&node, node, 0) != NVME_CM_SUCCESS) return FALSE;
            --depth;
        }
        if (depth == 0) return (BOOLEAN)(node == Root && (Owner == NULL || bestDepth >= 0));
        node = next;
    }
}

static BOOLEAN NvmeCmRangeFree9x(ULONG Lo, ULONG End, ULONG Own)
{
    ULONG root, skip[1 + 64], count = 1;

    if (NvmeCmLocateDevNode(&root, NULL, 0) != NVME_CM_SUCCESS ||
        !NvmeCmWalk9x(root, Own, Own, NULL, 0, &skip[0])) return FALSE;

    // Skip the controller and the bus windows on its path to the root.
    while (skip[count - 1] != root) {
        if (count == sizeof(skip) / sizeof(skip[0]) ||
            NvmeCmGetParent(&skip[count], skip[count - 1], 0) != NVME_CM_SUCCESS) return FALSE;
        ++count;
    }
    return NvmeCmWalk9x(root, Lo, End, skip, count, NULL);
}

#endif
