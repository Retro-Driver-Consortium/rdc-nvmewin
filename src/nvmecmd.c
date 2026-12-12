// building and sending NVME commands
// Copyright (c) 2026, Yeo Kheng Meng (Stor98)
#include "nvmewin.h"
#include "nvmeutil.h"
#ifdef NVMEWIN_W9X
#include "nvmebar.h"
#include "nvmesplit9x.h"
#endif

#if (_WIN32_WINNT >= 0x500) && !defined(NVMEWIN_W9X)
// A data buffer ScsiPort mapped into system space (MapBuffers): its pages
// can be looked up one by one (MmGetPhysicalAddress) instead of through
// ScsiPortGetPhysicalAddress, which walks the request's scatter/gather list
// from its start on every call (quadratic in the pages of a request).
ULONGLONG __stdcall MmGetPhysicalAddress(PVOID BaseAddress);
__declspec(dllimport) extern PVOID MmSystemRangeStart;
#define NVME_PRP_MM_LOOKUP 1
#endif

//
// NVMe Register Access Functions
//

ULONG NvmeReadReg32(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Offset)
{
    return ScsiPortReadRegisterUlong((PULONG)((PUCHAR)DevExt->ControllerRegisters + Offset));
}

VOID NvmeWriteReg32(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Offset, IN ULONG Value)
{
    ScsiPortWriteRegisterUlong((PULONG)((PUCHAR)DevExt->ControllerRegisters + Offset), Value);
}

ULONGLONG NvmeReadReg64(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Offset)
{
    ULONGLONG value;
    PULONG ptr = (PULONG)((PUCHAR)DevExt->ControllerRegisters + Offset);
    
    return (ULONGLONG)ScsiPortReadRegisterUlong(ptr)
         | (((ULONGLONG)ScsiPortReadRegisterUlong(ptr + 1)) << 32);
}

VOID NvmeWriteReg64(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Offset, IN ULONGLONG Value)
{
    PULONG ptr = (PULONG)((PUCHAR)DevExt->ControllerRegisters + Offset);
    
    ScsiPortWriteRegisterUlong(ptr, (ULONG)(Value & 0xFFFFFFFF));
    ScsiPortWriteRegisterUlong(ptr + 1, (ULONG)(Value >> 32));
}

//
// Time spent stalling in timer-driven setup counts against the drop window.
static BOOLEAN NvmeSetupStall(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Usec)
{
    if (DevExt->HpSettingUp) {
        if (DevExt->HpSetupUsec < Usec) {
            DevExt->HpSetupUsec = 0;
            return FALSE;
        }
        DevExt->HpSetupUsec -= Usec;
    }
    ScsiPortStallExecution(Usec);
    return TRUE;
}

//
// NvmeWaitForReady - Wait for controller ready status
//
BOOLEAN NvmeWaitForReady(IN PHW_DEVICE_EXTENSION DevExt, IN BOOLEAN WaitForReady)
{
    ULONG timeout = 5000;  // 5 seconds
    ULONG csts;
    
    while (timeout > 0) {
        csts = NvmeReadReg32(DevExt, NVME_REG_CSTS);

        // All ones: the controller is gone (pulled, its link down) and
        // neither sets nor clears RDY; no use waiting 5 s for it
        if (csts == 0xFFFFFFFF) {
            return FALSE;
        }

        if (WaitForReady) {
            if (csts & NVME_CSTS_RDY) {
                return TRUE;
            }
        } else {
            if (!(csts & NVME_CSTS_RDY)) {
                return TRUE;
            }
        }
        
        if (DevExt->HpTimerSetup || !NvmeSetupStall(DevExt, 1000)) {
            return FALSE;
        }
        timeout--;
    }
    
    return FALSE;
}

//
// NvmeRingDoorbell - Ring submission or completion queue doorbell
//
VOID NvmeRingDoorbell(IN PHW_DEVICE_EXTENSION DevExt, IN USHORT QueueId, IN BOOLEAN IsSubmission, IN USHORT Value)
{
    ULONG offset;

    offset = NVME_REG_DBS + (2 * QueueId * DevExt->DoorbellStride);
    if (!IsSubmission) {
        offset += DevExt->DoorbellStride;
    }

    NvmeWriteReg32(DevExt, offset, Value);
}

//
// NvmeSubmitCommand - Submit a command to a queue
//
static BOOLEAN NvmeSubmitCommand(IN PHW_DEVICE_EXTENSION DevExt, IN PNVME_QUEUE Queue, IN PNVME_COMMAND Cmd)
{
    PNVME_COMMAND sqEntry;
    USHORT nextTail;
    ULONG currentHead;
    BOOLEAN result;

    // Check if queue is full - SubmissionQueueHead is protected by lock
    nextTail = (USHORT)((Queue->SubmissionQueueTail + 1) & Queue->QueueSizeMask);
    currentHead = (USHORT)(Queue->SubmissionQueueHead & Queue->QueueSizeMask);
    if (nextTail == currentHead) {
        // Queue full - release lock and return
        return FALSE;
    }

    // Get submission queue entry
    sqEntry = (PNVME_COMMAND)((PUCHAR)Queue->SubmissionQueue +
                              (Queue->SubmissionQueueTail * NVME_SQ_ENTRY_SIZE));

    // Copy command to queue
    memcpy(sqEntry, Cmd, sizeof(NVME_COMMAND));

#ifdef NVMEWIN_DBG_CMD
    // Dump the command for debugging
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeSubmitCommand - QID=%d Tail=%d\n", Queue->QueueId, Queue->SubmissionQueueTail);
    ScsiDebugPrint(0, "  CDW0=%08X (OPC=%02X Flags=%02X CID=%04X) NSID=%08X CDW2=%08X CDW3=%08X\n",
                   sqEntry->CDW0.AsUlong, sqEntry->CDW0.Fields.Opcode, sqEntry->CDW0.Fields.Flags,
                   sqEntry->CDW0.Fields.CommandId, sqEntry->NSID, sqEntry->CDW2, sqEntry->CDW3);
    ScsiDebugPrint(0, "  MPTR=%08X%08X\n",
                   (ULONG)(sqEntry->MPTR >> 32), (ULONG)(sqEntry->MPTR & 0xFFFFFFFF));
    ScsiDebugPrint(0, "  PRP1=%08X%08X PRP2=%08X%08X\n",
                   (ULONG)(sqEntry->PRP1 >> 32), (ULONG)(sqEntry->PRP1 & 0xFFFFFFFF),
                   (ULONG)(sqEntry->PRP2 >> 32), (ULONG)(sqEntry->PRP2 & 0xFFFFFFFF));
    ScsiDebugPrint(0, "  CDW10=%08X CDW11=%08X CDW12=%08X CDW13=%08X\n",
                   sqEntry->CDW10, sqEntry->CDW11, sqEntry->CDW12, sqEntry->CDW13);
    ScsiDebugPrint(0, "  CDW14=%08X CDW15=%08X\n",
                   sqEntry->CDW14, sqEntry->CDW15);
#endif
    // Update tail
    Queue->SubmissionQueueTail = nextTail;

    // Ring doorbell
    NvmeRingDoorbell(DevExt, Queue->QueueId, TRUE, (USHORT)(Queue->SubmissionQueueTail));

    return TRUE;
}

BOOLEAN NvmeSubmitIoCommand(IN PHW_DEVICE_EXTENSION DevExt, IN PNVME_COMMAND Cmd)
{
    PNVME_QUEUE queue = &DevExt->IoQueue, q;
    BOOLEAN result;
    ULONG i;

    // Multi-queue: the queue with the fewest commands outstanding (the
    // first on a tie, so a single request at a time stays on queue 1)
    for (i = 1; i < DevExt->IoQueueCount; i++) {
        q = NvmeIoQueue(DevExt, i);
        if (q->Outstanding < queue->Outstanding) {
            queue = q;
        }
    }

    result = NvmeSubmitCommand(DevExt, queue, Cmd);

    if (result) {
        queue->Outstanding++;
        NvmeArmWatchdog(DevExt);

        // Command successfully submitted - update queue depth tracking
        DevExt->CurrentQueueDepth++;

        // Update maximum queue depth if we've reached a new high
        if (DevExt->CurrentQueueDepth > DevExt->MaxQueueDepthReached) {
            DevExt->MaxQueueDepthReached = DevExt->CurrentQueueDepth;
        }
    }

    return result;
}

BOOLEAN NvmeSubmitAdminCommand(IN PHW_DEVICE_EXTENSION DevExt, IN PNVME_COMMAND Cmd)
{
    if (!NvmeSubmitCommand(DevExt, &DevExt->AdminQueue, Cmd)) {
        return FALSE;
    }
    if (DevExt->InitComplete && Cmd->CDW0.Fields.CommandId != ADMIN_CID_SYNC) {
        NvmeArmWatchdog(DevExt);
    }
    return TRUE;
}

//
// NvmeAdminSync - Submit an admin command and poll for its completion.
// Other admin completions found meanwhile are processed as usual. Used during
// (re)initialization and for the rare admin commands issued from HwStartIo,
// where ScsiPort already holds the interrupt spinlock.
//
BOOLEAN NvmeAdminSync(IN PHW_DEVICE_EXTENSION DevExt, IN PNVME_COMMAND Cmd, IN ULONG TimeoutMs)
{
    ULONG elapsed;

    if (DevExt->HpSettingUp && DevExt->HpSetupFailed) {
        return FALSE;
    }
    if (!DevExt->HpAdminPending) {
        Cmd->CDW0.Fields.CommandId = ADMIN_CID_SYNC;
        DevExt->SyncDone = FALSE;
        DevExt->SyncStatus = 0;
        DevExt->SyncDw0 = 0;

        if (!NvmeSubmitCommand(DevExt, &DevExt->AdminQueue, Cmd)) {
#ifdef NVMEWIN_DBG
            ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeAdminSync - admin queue full (opc %02X)\n", Cmd->CDW0.Fields.Opcode);
#endif
            return FALSE;
        }
        DevExt->HpAdminStartedUsec = DevExt->HpRecoveryUsec;
    } else if (DevExt->HpRecoveryUsec - DevExt->HpAdminStartedUsec >=
               NVMEWIN_HOTPLUG_ADMIN_TIMEOUT_USEC) {
        // A lost command can leave RDY and the admin ring registers intact.
        // Force setup through a confirmed disable before reusing its CID.
        goto timeout;
    }

    for (elapsed = 0; elapsed < TimeoutMs * 100; elapsed++) {
        NvmeProcessAdminCompletion(DevExt);
        if (DevExt->SyncDone) {
            DevExt->HpAdminPending = FALSE;
#ifdef NVMEWIN_DBG
            if (DevExt->SyncStatus != NVME_SC_SUCCESS) {
                ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeAdminSync - opc %02X status %04X\n",
                               Cmd->CDW0.Fields.Opcode, DevExt->SyncStatus);
            }
#endif
            return (BOOLEAN)(DevExt->SyncStatus == NVME_SC_SUCCESS);
        }
        if (NvmeReadReg32(DevExt, NVME_REG_CSTS) & NVME_CSTS_CFS) {
            break;
        }
        if (!NvmeSetupStall(DevExt, 10)) {
            if (DevExt->HpSettingUp && DevExt->HpSetupStage && !DevExt->DumpMode) {
                // Only the current setup stage may poll this CID.
                DevExt->HpAdminPending = TRUE;
                DevExt->HpSetupYield = TRUE;
                return FALSE;
            }
            break;
        }
    }
timeout:
    DevExt->HpAdminPending = FALSE;
    if (DevExt->HpSettingUp) {
        // This command may still complete. Require a confirmed reset
        // before issuing another admin command with its CID.
        DevExt->HpSetupFailed = TRUE;
    }
#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeAdminSync - opc %02X timed out, CSTS=%08X\n",
                   Cmd->CDW0.Fields.Opcode, NvmeReadReg32(DevExt, NVME_REG_CSTS));
#endif
    return FALSE;
}

//
// NvmeResetIoQueues - software state of the I/O queues as after a controller
// reset (doorbells 0, phase 1); Clear also zeroes the queue memory, so that
// stale phase bits from an earlier run cannot look new
//
VOID NvmeResetIoQueues(IN PHW_DEVICE_EXTENSION DevExt, IN BOOLEAN Clear)
{
    ULONG i;

    for (i = 0; i < DevExt->IoQueuesAllocated; i++) {
        PNVME_QUEUE q = NvmeIoQueue(DevExt, i);
        q->SubmissionQueueHead = 0;
        q->SubmissionQueueTail = 0;
        q->CompletionQueueHead = q->QueueSize;
        q->CompletionQueueTail = 0;
        q->Outstanding = 0;
        if (Clear && q->SubmissionQueue != NULL && q->CompletionQueue != NULL) {
            memset(q->SubmissionQueue, 0, q->QueueSize * NVME_SQ_ENTRY_SIZE);
            memset(q->CompletionQueue, 0, q->QueueSize * NVME_CQ_ENTRY_SIZE);
        }
    }
}

static BOOLEAN NvmeCreateIoCQ(IN PHW_DEVICE_EXTENSION DevExt, IN PNVME_QUEUE Queue)
{
    NVME_COMMAND cmd;

    memset(&cmd, 0, sizeof(NVME_COMMAND));

    cmd.CDW0.Fields.Opcode = NVME_ADMIN_CREATE_CQ;
    cmd.CDW0.Fields.Flags = 0;
    cmd.CDW10 = ((ULONG)(Queue->QueueSize - 1) << 16) | Queue->QueueId;
    // CDW11: PC=1 (bit 0), IEN=1 (bit 1) to enable interrupts, IV=0 (bits 31:16)
    cmd.CDW11 = NVME_QUEUE_PHYS_CONTIG | NVME_QUEUE_IRQ_ENABLED | (0 << 16);
    cmd.PRP1 = Queue->CompletionQueuePhys.QuadPart;

    return NvmeAdminSync(DevExt, &cmd, NVMEWIN_ADMIN_TIMEOUT_MS);
}

static BOOLEAN NvmeCreateIoSQ(IN PHW_DEVICE_EXTENSION DevExt, IN PNVME_QUEUE Queue)
{
    NVME_COMMAND cmd;

    memset(&cmd, 0, sizeof(NVME_COMMAND));

    cmd.CDW0.Fields.Opcode = NVME_ADMIN_CREATE_SQ;
    cmd.CDW0.Fields.Flags = 0;
    cmd.CDW10 = ((ULONG)(Queue->QueueSize - 1) << 16) | Queue->QueueId;
    cmd.CDW11 = NVME_QUEUE_PHYS_CONTIG | ((ULONG)Queue->QueueId << 16);  // CQID
    cmd.PRP1 = Queue->SubmissionQueuePhys.QuadPart;

    return NvmeAdminSync(DevExt, &cmd, NVMEWIN_ADMIN_TIMEOUT_MS);
}

#ifdef NVMEWIN_W9X
//
// The BIOS's I/O queue (Windows 9x). A BIOS that serves the disk through
// INT 13h leaves the controller enabled with its own I/O queue, queue ID 1.
// When Windows 9x cannot match the disk to that BIOS drive (it reads the MBR
// through INT 13h at startup, which some BIOSes fail), it keeps an MS-DOS
// compatibility-mode drive for it, and the BIOS goes on using queue 1. After
// our reset that queue would not exist: every BIOS call then waited for its
// timeout (5 s in SeaBIOS, and DOS retries), so the drive letter hung. Queue 1
// is set up again here, on the BIOS's own completion queue memory and at the
// point the BIOS expects to continue, with a submission queue of ours in place
// of the BIOS's: every entry in it is a READ of namespace 0, which the
// controller fails at once (Invalid Namespace) without touching the medium.
// A BIOS call so ends within a moment with an error, and the disk is only
// reached through this driver, as it has to be (two drivers with a cache each
// would not keep one volume intact).
//
// NvmeCaptureBiosQueue - before the reset: where the BIOS put its queue 1
// and how large its two halves are. SeaBIOS keeps them in its struct
// nvme_ctrl (pointer to the registers, doorbell stride, admin queues, I/O
// queues), which lies in its high memory just above the admin submission
// queue; it is recognised by the register address, the doorbell addresses
// and the admin queue address it holds, and also tells where the BIOS
// stands in its queue. Otherwise the Create I/O Completion/Submission Queue
// commands still in the admin submission queue give the addresses.
//
// Field offsets in struct nvme_ctrl: reg, doorbell_stride, admin_sq.dbl,
// admin_sq.sqe, admin_cq.dbl, io_sq.dbl, io_sq.mask, io_sq.cq, io_sq.tail,
// io_cq (its start), io_cq.mask, io_cq.cqe, io_cq.head, io_cq phase byte,
// size. SeaBIOS builds it packed (as found in 1.16.3); the natural layout
// is the second line.
enum { SB_REG, SB_STRIDE, SB_ASQ_DBL, SB_ASQ_SQE, SB_ACQ_DBL, SB_IOSQ_DBL, SB_IOSQ_MASK, SB_IOSQ_CQ,
       SB_IOSQ_TAIL, SB_IOCQ, SB_IOCQ_MASK, SB_IOCQ_CQE, SB_IOCQ_HEAD, SB_IOCQ_PHASE, SB_SIZE,
       SB_IOSQ_SQE, SB_IOSQ_HEAD, SB_FIELDS };
static const UCHAR NvmeSbLayout[2][SB_FIELDS] = {
    { 4, 8, 12, 18, 30, 47, 51, 57, 63, 65, 69, 71, 75, 77, 78, 53, 61 },
    { 4, 8, 12, 20, 32, 52, 56, 64, 70, 72, 76, 80, 84, 86, 88, 60, 68 }
};
#define SB_U32(p, o)    (*(ULONG UNALIGNED *)((p) + (o)))
#define SB_U16(p, o)    (*(USHORT UNALIGNED *)((p) + (o)))

#ifdef NVMEWIN_W9X
static BOOLEAN NvmeBiosQueueSpanValid(IN ULONGLONG Base, IN ULONG Length)
{
    return (BOOLEAN)(Base != 0 && (Base >> 32) == 0 && (Base & (NVME_PAGE_SIZE - 1)) == 0 &&
                     Length != 0 && Length - 1 <= 0xFFFFFFFFUL - (ULONG)Base);
}
#endif

static PUCHAR NvmeFindSeaBiosCtrl(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Asq)
{
    PUCHAR area, p;
    const UCHAR *o;
    ULONG off, stride, db = DevExt->BarPhys + 0x1000, l;

    // The page of the admin queue and the 32 KB above it (BIOS memory)
#ifdef NVMEWIN_W9X
    if (!NvmeBiosQueueSpanValid(Asq, 0x9000)) return NULL;
#endif
    area = (PUCHAR)NvmeMapPhysToLinear(Asq, 0x9000, 0);
    if (area == NULL || area == (PUCHAR)0xFFFFFFFF) {
        return NULL;
    }
    for (l = 0; l < 2; l++) {
        o = NvmeSbLayout[l];
        for (off = 0; off + o[SB_SIZE] <= 0x9000; off++) {
            p = area + off;
            if (SB_U32(p, o[SB_REG]) != DevExt->BarPhys || SB_U32(p, o[SB_ASQ_DBL]) != db ||
                SB_U32(p, o[SB_ASQ_SQE]) != Asq) {
                continue;
            }
            stride = SB_U32(p, o[SB_STRIDE]);
            if (stride < 4 || stride > 0x10000 || (stride & (stride - 1)) != 0) continue;
            if (SB_U32(p, o[SB_ACQ_DBL]) != db + stride ||          // admin CQ head doorbell
                SB_U32(p, o[SB_IOSQ_DBL]) != db + 2 * stride ||     // I/O SQ 1 tail doorbell
                SB_U32(p, o[SB_IOCQ]) != db + 3 * stride ||         // I/O CQ 1 head doorbell
                SB_U32(p, o[SB_IOSQ_CQ]) != Asq + off + o[SB_IOCQ]) {   // io_sq.cq = &io_cq
                continue;
            }
            DevExt->BiosOff = o;
            return p;
        }
    }
    return NULL;
}

VOID NvmeCaptureBiosQueue(IN PHW_DEVICE_EXTENSION DevExt)
{
    ULONG aqa, entries, i, cqBase = 0, cqSize = 0, sqSize = 0;
    ULONGLONG asq;
    PULONG sq, e;
#ifdef NVMEWIN_W9X
    ULONG cc, csts;
#endif

    DevExt->BiosCq = NULL;
    DevExt->BiosCtrl = NULL;
    DevExt->BiosSqBase = 0;
    DevExt->BiosSqMem = NULL;
    DevExt->BiosQueueOn = FALSE;
#ifdef NVMEWIN_W9X
    cc = NvmeReadReg32(DevExt, NVME_REG_CC);
    if (cc == 0xFFFFFFFF || !(cc & NVME_CC_ENABLE)) return;
    csts = NvmeReadReg32(DevExt, NVME_REG_CSTS);
    if (csts == 0xFFFFFFFF || !(csts & NVME_CSTS_RDY)) return;
    aqa = NvmeReadReg32(DevExt, NVME_REG_AQA);
    if (aqa == 0xFFFFFFFF) return;
#else
    if (!(NvmeReadReg32(DevExt, NVME_REG_CC) & NVME_CC_ENABLE) ||
        !(NvmeReadReg32(DevExt, NVME_REG_CSTS) & NVME_CSTS_RDY)) {
        return;
    }
    aqa = NvmeReadReg32(DevExt, NVME_REG_AQA);
#endif
    asq = NvmeReadReg64(DevExt, NVME_REG_ASQ);
    entries = (aqa & 0xFFF) + 1;
#ifdef NVMEWIN_W9X
    if (!NvmeBiosQueueSpanValid(asq, entries * NVME_SQ_ENTRY_SIZE)) {
#else
    if (asq == 0 || (asq >> 32) != 0 || (asq & 0xFFF) != 0) {
#endif
        return;
    }
    DevExt->BiosCtrl = NvmeFindSeaBiosCtrl(DevExt, (ULONG)asq);
    if (DevExt->BiosCtrl != NULL) {
        cqBase = SB_U32(DevExt->BiosCtrl, DevExt->BiosOff[SB_IOCQ_CQE]);
        cqSize = (ULONG)SB_U16(DevExt->BiosCtrl, DevExt->BiosOff[SB_IOCQ_MASK]) + 1;
        sqSize = (ULONG)SB_U16(DevExt->BiosCtrl, DevExt->BiosOff[SB_IOSQ_MASK]) + 1;
        DevExt->BiosSqBase = SB_U32(DevExt->BiosCtrl, DevExt->BiosOff[SB_IOSQ_SQE]);
        entries = 0;
    }
    sq = entries ? (PULONG)NvmeMapPhysToLinear((ULONG)asq, entries * NVME_SQ_ENTRY_SIZE, 0) : NULL;
    if (entries != 0 && (sq == NULL || sq == (PULONG)0xFFFFFFFF)) {
        return;
    }
    for (i = 0; i < entries; i++) {
        e = sq + i * (NVME_SQ_ENTRY_SIZE / 4);
        // dword 0 opcode, 6-7 PRP1, 10 size and queue ID, 11 flags (and CQ ID)
        if ((e[10] & 0xFFFF) != 1 || !(e[11] & NVME_QUEUE_PHYS_CONTIG)) {
            continue;
        }
        if ((UCHAR)e[0] == NVME_ADMIN_CREATE_CQ && e[7] == 0) {
            cqBase = e[6];
            cqSize = (e[10] >> 16) + 1;
        } else if ((UCHAR)e[0] == NVME_ADMIN_CREATE_SQ && (e[11] >> 16) == 1 && e[7] == 0) {
            sqSize = (e[10] >> 16) + 1;
            DevExt->BiosSqBase = e[6];
        }
    }
#ifdef NVMEWIN_W9X
    if (cqSize < 2 || sqSize < 2 ||
        sqSize > NVMEWIN_BIOS_SQ_PAGES * NVME_PAGE_SIZE / NVME_SQ_ENTRY_SIZE || cqSize > 4096 ||
        !NvmeBiosQueueSpanValid(cqBase, cqSize * NVME_CQ_ENTRY_SIZE)) {
#else
    if (cqBase == 0 || (cqBase & 0xFFF) != 0 || cqSize < 2 || sqSize < 2 ||
        sqSize > NVMEWIN_BIOS_SQ_PAGES * NVME_PAGE_SIZE / NVME_SQ_ENTRY_SIZE || cqSize > 4096) {
#endif
        return;
    }
    DevExt->BiosCq = (PULONG)NvmeMapPhysToLinear(cqBase, cqSize * NVME_CQ_ENTRY_SIZE, 0);
    if (DevExt->BiosCq == (PULONG)0xFFFFFFFF) {
        DevExt->BiosCq = NULL;
    }
    DevExt->BiosCqPhys = cqBase;
    DevExt->BiosCqSize = (USHORT)cqSize;
    DevExt->BiosSqSize = (USHORT)sqSize;
#ifdef NVMEWIN_W9X
    if (NvmeBiosQueueSpanValid(DevExt->BiosSqBase, sqSize * NVME_SQ_ENTRY_SIZE)) {
#else
    if ((DevExt->BiosSqBase & 0xFFF) == 0 && DevExt->BiosSqBase != 0) {
#endif
        DevExt->BiosSqMem = (PULONG)NvmeMapPhysToLinear(DevExt->BiosSqBase, sqSize * NVME_SQ_ENTRY_SIZE, 0);
        if (DevExt->BiosSqMem == (PULONG)0xFFFFFFFF) {
            DevExt->BiosSqMem = NULL;
        }
    }
#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: BIOS I/O queue 1: CQ %08X x %u, SQ x %u\n", cqBase, cqSize, sqSize);
#endif
}

//
// NvmeBiosCqPhase - the phase bit of the BIOS completion queue's entry n
//
static ULONG NvmeBiosCqPhase(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG n)
{
    return (DevExt->BiosCq[n * 4 + 3] >> 16) & 1;
}

//
// NvmeSetupBiosQueue - after our own queues: queue 1 as the BIOS left it, its
// submission entries ours (they fail), advanced to where the BIOS stands
//
static VOID NvmeSetupBiosQueue(IN PHW_DEVICE_EXTENSION DevExt)
{
    NVME_COMMAND cmd;
    ULONG cqSize = DevExt->BiosCqSize, sqSize = DevExt->BiosSqSize;
    ULONG first, h, phase, last, sqTail, sqHead, n, done, sqt, cqh, ph, i, m, k, wait;
    BOOLEAN cqMade = FALSE;
    PULONG sqMem;
    ULONGLONG sqPhys;

    if (DevExt->BiosCq == NULL || DevExt->BiosSq == NULL) {
        return;
    }
    // Where the BIOS stands: the entries it has seen so far carry the phase of
    // entry 0; the first one with the other phase is the next it waits for.
    // Nothing outstanding, so the SQ head reported in the last completion is
    // its submission queue tail.
    if (DevExt->BiosCtrl != NULL) {
        // SeaBIOS says it itself: io_cq.head, io_cq.phase, io_sq.tail
        h = SB_U16(DevExt->BiosCtrl, DevExt->BiosOff[SB_IOCQ_HEAD]);
        phase = DevExt->BiosCtrl[DevExt->BiosOff[SB_IOCQ_PHASE]] & 1;
        sqTail = SB_U16(DevExt->BiosCtrl, DevExt->BiosOff[SB_IOSQ_TAIL]);
        sqHead = SB_U16(DevExt->BiosCtrl, DevExt->BiosOff[SB_IOSQ_HEAD]);
        if (h >= cqSize) {
            return;
        }
    } else {
        first = NvmeBiosCqPhase(DevExt, 0);
        for (h = 1; h < cqSize; h++) {
            if (NvmeBiosCqPhase(DevExt, h) != first) break;
        }
        if (h == cqSize) {
            h = 0;
            phase = first ^ 1;
            last = cqSize - 1;
        } else {
            phase = first;
            last = h - 1;
        }
        sqTail = DevExt->BiosCq[last * 4 + 2] & 0xFFFF;
        if (phase == 1 && h == 0 && DevExt->BiosCq[last * 4 + 3] == 0) {
            sqTail = 0;                             // the BIOS never completed a command
        }
        sqHead = sqTail;
    }
    if (sqTail >= sqSize) {
        return;
    }
    // Completions to post from a new queue (tail 0, phase 1) so that the next
    // one goes where the BIOS waits for it, with the phase it waits for. The
    // BIOS's tail may be ahead of its head (commands it gave up on): the
    // controller then also runs the entries in between at its next doorbell,
    // and the BIOS takes the first of those completions; the gap stays the
    // same from then on, every entry fails, and the BIOS does not look at
    // the command identifier.
    n = h + (phase ? 0 : cqSize);
    if (((sqTail + sqSize - n % sqSize) % sqSize) >= cqSize - 1) {
        return;                                     // the gap would fill the queue
    }

    // Which submission queue. With nothing outstanding at the BIOS, and its
    // tail where the advance leaves the queue head, the BIOS's own one: its
    // calls then work (through the BIOS, as Windows means a compatibility-mode
    // drive to). Otherwise ours, where each entry fails at once. Either way the
    // advance runs on entries of ours: a READ of namespace 0 in every entry
    // (the BIOS writes each new command into its slot itself), the command
    // identifier as the BIOS gives it (its tail).
    if (DevExt->BiosSqMem != NULL && sqHead == sqTail && n % sqSize == sqTail) {
        sqMem = DevExt->BiosSqMem;
        sqPhys = DevExt->BiosSqBase;
    } else {
        sqMem = DevExt->BiosSq;
        sqPhys = DevExt->BiosSqPhys.QuadPart;
    }
    memset(sqMem, 0, sqSize * NVME_SQ_ENTRY_SIZE);
    for (i = 0; i < sqSize; i++) {
        sqMem[i * (NVME_SQ_ENTRY_SIZE / 4)] = NVME_CMD_READ | (i << 16);
    }

    // The phase bits of the BIOS completion queue to 0: a new queue starts
    // with phase 1, so an entry left over from an earlier setup (or from the
    // BIOS) would look like one just posted. The BIOS waits at entry h for its
    // phase; after the advance below that entry still does not carry it.
    for (i = 0; i < cqSize; i++) {
        DevExt->BiosCq[i * 4 + 3] &= ~0x00010000;
    }

    memset(&cmd, 0, sizeof(cmd));
    cmd.CDW0.Fields.Opcode = NVME_ADMIN_CREATE_CQ;
    cmd.PRP1 = DevExt->BiosCqPhys;
    cmd.CDW10 = ((cqSize - 1) << 16) | 1;
    cmd.CDW11 = NVME_QUEUE_PHYS_CONTIG;             // no interrupt: the BIOS polls
    if (!NvmeAdminSync(DevExt, &cmd, NVMEWIN_ADMIN_TIMEOUT_MS)) {
        return;
    }
    cqMade = TRUE;
    memset(&cmd, 0, sizeof(cmd));
    cmd.CDW0.Fields.Opcode = NVME_ADMIN_CREATE_SQ;
    cmd.PRP1 = sqPhys;
    cmd.CDW10 = ((sqSize - 1) << 16) | 1;
    cmd.CDW11 = NVME_QUEUE_PHYS_CONTIG | (1 << 16);
    if (!NvmeAdminSync(DevExt, &cmd, NVMEWIN_ADMIN_TIMEOUT_MS)) {
        goto fail;
    }

    // n failing commands, so that the controller's queue state is the BIOS's
    done = 0; sqt = 0; cqh = 0; ph = 1;
    while (done < n) {
        m = n - done;
        if (m > sqSize - 1) m = sqSize - 1;
        if (m > cqSize - 1) m = cqSize - 1;
        sqt = (sqt + m) % sqSize;
        NvmeRingDoorbell(DevExt, 1, TRUE, (USHORT)sqt);
        for (k = 0; k < m; k++) {
            for (wait = 0; NvmeBiosCqPhase(DevExt, cqh) != ph; wait++) {
                if (wait >= 100000 || !NvmeSetupStall(DevExt, 10)) goto fail;
            }
            if (++cqh == cqSize) {
                cqh = 0;
                ph ^= 1;
            }
        }
        NvmeRingDoorbell(DevExt, 1, FALSE, (USHORT)cqh);
        done += m;
    }
    DevExt->BiosQueueOn = TRUE;
#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: BIOS queue 1 answering, head %u phase %u tail %u (%u steps)\n", h, phase, sqTail, n);
#endif
    return;

fail:
    memset(&cmd, 0, sizeof(cmd));
    cmd.CDW0.Fields.Opcode = NVME_ADMIN_DELETE_SQ;
    cmd.CDW10 = 1;
    NvmeAdminSync(DevExt, &cmd, NVMEWIN_ADMIN_TIMEOUT_MS);
    if (cqMade) {
        memset(&cmd, 0, sizeof(cmd));
        cmd.CDW0.Fields.Opcode = NVME_ADMIN_DELETE_CQ;
        cmd.CDW10 = 1;
        NvmeAdminSync(DevExt, &cmd, NVMEWIN_ADMIN_TIMEOUT_MS);
    }
}
#endif

//
// NvmeCreateIoQueues - Set Features Number of Queues (07h) for the queue
// pairs wanted, then a completion and a submission queue for each one the
// controller allows. Queue 1 must be created; a further one that fails is
// left out.
//
enum { HpCreateCq = 1, HpCreateSq, HpDeleteCq };

static BOOLEAN NvmeCreateIoQueues(IN PHW_DEVICE_EXTENSION DevExt)
{
    NVME_COMMAND cmd;
    ULONG wanted = DevExt->IoQueuesAllocated;
    BOOLEAN ok;

    if (DevExt->HpQueueStage == 0) {
#ifdef NVMEWIN_W9X
        ULONG ask = wanted + 1, base = 1, i;
#else
        ULONG ask = wanted;
#endif
        if (ask > 1) {
            memset(&cmd, 0, sizeof(cmd));
            cmd.CDW0.Fields.Opcode = NVME_ADMIN_SET_FEATURES;
            cmd.CDW10 = NVME_FEAT_NUM_QUEUES;
            cmd.CDW11 = ((ask - 1) << 16) | (ask - 1);
            ok = NvmeAdminSync(DevExt, &cmd, NVMEWIN_ADMIN_TIMEOUT_MS);
            if (DevExt->HpSetupYield || DevExt->HpSetupFailed) return FALSE;
            if (ok) {
                ULONG nsqa = (DevExt->SyncDw0 & 0xFFFF) + 1;
                ULONG ncqa = (DevExt->SyncDw0 >> 16) + 1;
                if (ask > nsqa) ask = nsqa;
                if (ask > ncqa) ask = ncqa;
            } else {
                ask = 1;
            }
        }
#ifdef NVMEWIN_W9X
        if (ask >= 2) {
            base = 2;
            ask--;
        }
        for (i = 0; i < DevExt->IoQueuesAllocated; i++) {
            NvmeIoQueue(DevExt, i)->QueueId = (USHORT)(base + i);
        }
        DevExt->BiosQueueOn = FALSE;
        // Reserve queue 1 for BIOS INT 13h where possible. Its synchronous
        // compatibility setup is used only outside bounded recovery.
        if (base == 2 && !DevExt->HpSettingUp) NvmeSetupBiosQueue(DevExt);
#endif
        DevExt->HpQueuesWanted = wanted < ask ? wanted : ask;
        DevExt->IoQueueCount = 0;
        DevExt->IoCapacity = 0;
        DevExt->HpQueueStage = HpCreateCq;
    }
    while (DevExt->IoQueueCount < DevExt->HpQueuesWanted) {
        PNVME_QUEUE q = NvmeIoQueue(DevExt, DevExt->IoQueueCount);
        if (DevExt->HpQueueStage == HpCreateCq) {
            ok = NvmeCreateIoCQ(DevExt, q);
            if (DevExt->HpSetupYield || DevExt->HpSetupFailed) return FALSE;
            if (!ok) break;
            DevExt->HpQueueStage = HpCreateSq;
        }
        if (DevExt->HpQueueStage == HpCreateSq) {
            ok = NvmeCreateIoSQ(DevExt, q);
            if (DevExt->HpSetupYield || DevExt->HpSetupFailed) return FALSE;
            if (ok) {
                DevExt->IoQueueCount++;
                DevExt->IoCapacity += (ULONG)q->QueueSize - 1;
                DevExt->HpQueueStage = HpCreateCq;
                continue;
            }
            DevExt->HpQueueStage = HpDeleteCq;
        }
        // A completion queue without a submission queue is of no use.
        memset(&cmd, 0, sizeof(cmd));
        cmd.CDW0.Fields.Opcode = NVME_ADMIN_DELETE_CQ;
        cmd.CDW10 = q->QueueId;
        NvmeAdminSync(DevExt, &cmd, NVMEWIN_ADMIN_TIMEOUT_MS);
        if (DevExt->HpSetupYield || DevExt->HpSetupFailed) return FALSE;
        break;
    }
    DevExt->HpQueueStage = 0;
#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: %u I/O queue pair(s) of %u entries (%u wanted)\n",
                   DevExt->IoQueueCount, (ULONG)DevExt->IoQueue.QueueSize, DevExt->IoQueuesAllocated);
#endif
    return (BOOLEAN)(DevExt->IoQueueCount != 0);
}

//
// NvmeIdentifySync - Identify (CNS, NSID) into the utility buffer
//
static BOOLEAN NvmeIdentifyInto(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG NamespaceId, IN ULONG CNS,
                                IN PVOID Buffer, IN PHYSICAL_ADDRESS BufferPhys, IN ULONG TimeoutMs)
{
    NVME_COMMAND cmd;

    if (!DevExt->HpAdminPending) memset(Buffer, 0, NVME_PAGE_SIZE);
    memset(&cmd, 0, sizeof(NVME_COMMAND));
    cmd.CDW0.Fields.Opcode = NVME_ADMIN_IDENTIFY;
    cmd.NSID = NamespaceId;
    cmd.PRP1 = BufferPhys.QuadPart;
    cmd.PRP2 = 0;  // Single page transfer, no PRP2 needed
    cmd.CDW10 = CNS;

    return NvmeAdminSync(DevExt, &cmd, TimeoutMs);
}

static BOOLEAN NvmeIdentifySync(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG NamespaceId, IN ULONG CNS)
{
    return NvmeIdentifyInto(DevExt, NamespaceId, CNS, DevExt->UtilityBuffer, DevExt->UtilityBufferPhys,
                            NVMEWIN_ADMIN_TIMEOUT_MS);
}

// Set the controller transfer ceiling before namespace metadata can clamp it.
static VOID NvmeApplyTransfer(IN PHW_DEVICE_EXTENSION DevExt, IN UCHAR Mdts)
{
    ULONG driverMaxTransfer;

    // Read MDTS (Maximum Data Transfer Size)
    // Per NVMe spec: MDTS specifies the maximum data transfer size for a command
    // Value is in units of minimum memory page size (CAP.MPSMIN)
    // Maximum transfer = 2^MDTS * minimum page size
    // If MDTS is 0, there is no maximum transfer size limit from the controller
#ifdef NVMEWIN_W9X
    // Keep the discovery ceiling, including any metadata clamp, across setup.
    if (DevExt->TransferReported) return;
#endif
    DevExt->MaxDataTransferSizePower = Mdts;

    // Driver maximum: One PRP list page with 512 entries * 4KB per entry = 2MB
    driverMaxTransfer = 512 << NVME_PAGE_SHIFT;

    if (DevExt->MaxDataTransferSizePower == 0 || DevExt->MaxDataTransferSizePower > 9) {
        // No controller-imposed limit, or one above ours
        DevExt->MaxTransferSizeBytes = driverMaxTransfer;
    } else {
        // Calculate: 2^MDTS * PageSize (PageSize = 4KB)
        DevExt->MaxTransferSizeBytes = (1UL << (DevExt->MaxDataTransferSizePower + NVME_PAGE_SHIFT));

        // Clamp to driver maximum
        if (DevExt->MaxTransferSizeBytes > driverMaxTransfer) {
            DevExt->MaxTransferSizeBytes = driverMaxTransfer;
        }
    }
#ifndef NVMEWIN_W9X
    // The single-command path must fit the reported port limit.
    if (DevExt->TransferReported && DevExt->MaxTransferSizeBytes > DevExt->ReportedTransfer) {
        DevExt->MaxTransferSizeBytes = DevExt->ReportedTransfer;
    }
#endif
}

//
// Publish Identify Controller data after identity and LUN validation.
//
static VOID NvmeApplyController(IN PHW_DEVICE_EXTENSION DevExt, IN PNVME_IDENTIFY_CONTROLLER ctrlData)
{
    ULONG ps;

    DevExt->NumberOfNamespaces = ctrlData->NumberOfNamespaces;
    DevExt->Oncs = ctrlData->Oncs;
    DevExt->Oacs = ctrlData->Oacs;
    DevExt->Oaes = *(PULONG)((PUCHAR)ctrlData + 92);
    DevExt->Cntlid = *(PUSHORT)((PUCHAR)ctrlData + 78);
    DevExt->VwcPresent = (BOOLEAN)((ctrlData->Vwc & 1) != 0);
    DevExt->Npss = ctrlData->Npss;
    DevExt->Hmpre = *(PULONG)((PUCHAR)ctrlData + 272);
    DevExt->Hmmin = *(PULONG)((PUCHAR)ctrlData + 276);
    DevExt->Hmminds = *(PULONG)((PUCHAR)ctrlData + 332);
    DevExt->Hmmaxd = *(PUSHORT)((PUCHAR)ctrlData + 336);

    // Deepest non-operational power state, used for START STOP UNIT (stop)
    DevExt->IdlePowerState = 0;
    for (ps = 1; ps <= DevExt->Npss && ps < 32; ps++) {
        if (ctrlData->Psd[ps].Flags & NVME_PSD_NOPS) {
            DevExt->IdlePowerState = (UCHAR)ps;
        }
    }

    // APST table: every power state goes, after an idle time of 50 times
    // the round-trip latency, to the deepest non-operational state whose
    // exit latency stays within NVMEWIN_APST_MAX_LATENCY_US
    DevExt->ApstSupported = (BOOLEAN)((ctrlData->Reserved2[1] & 1) != 0 && DevExt->Npss != 0);
    memset(DevExt->ApstTable, 0, sizeof(DevExt->ApstTable));
    if (DevExt->ApstSupported) {
        ULONG target = 0, state, total, ms;
        for (state = DevExt->Npss + 1; state-- > 0; ) {
            if (state >= 32) continue;
            if (target != 0) DevExt->ApstTable[state * 2] = target;
            if (!(ctrlData->Psd[state].Flags & NVME_PSD_NOPS)) continue;
            if (ctrlData->Psd[state].ExitLatency > NVMEWIN_APST_MAX_LATENCY_US) continue;
            total = ctrlData->Psd[state].ExitLatency + ctrlData->Psd[state].EntryLatency;
            ms = (total + 19) / 20;
            if (ms > 0xFFFFFF) ms = 0xFFFFFF;
            target = (state << 3) | (ms << 8);
        }
    }


#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: Identified controller - Model: %.40s SN: %.20s FW: %.8s NN: %u\n",
                ctrlData->ModelNumber, ctrlData->SerialNumber,
                ctrlData->FirmwareRevision, DevExt->NumberOfNamespaces);
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: MDTS=%u max transfer %u bytes, ONCS=%04X VWC=%u NPSS=%u idle PS=%u\n",
                DevExt->MaxDataTransferSizePower, DevExt->MaxTransferSizeBytes,
                DevExt->Oncs, DevExt->VwcPresent, DevExt->Npss, DevExt->IdlePowerState);
#endif
}

//
// NvmeAddNamespace - Identify one namespace and give it the next LUN
//
static BOOLEAN NvmeAddNamespaceData(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG NamespaceId,
                                    IN PNVME_IDENTIFY_NAMESPACE nsData, IN ULONG Slot);

static BOOLEAN NvmeHasBytes(IN const UCHAR *Bytes, IN ULONG Length)
{
    ULONG i;
    for (i = 0; i < Length; i++) {
        if (Bytes[i] != 0) {
            return TRUE;
        }
    }
    return FALSE;
}

#ifdef NVMEWIN_W9X
static ULONG NvmeSplitBatchChildren9x(IN PHW_DEVICE_EXTENSION DevExt, IN BOOLEAN Metadata)
{
    ULONG children = DevExt->IoQueue.QueueSize - 1;
    ULONG pages = DevExt->SgListPages;

    // Reserve a slot for ORDERED on queues that can batch its flush.
    // AER and namespace Identify can each retain a page on timeout.
    // Leave one more page free at the largest staged request size.
    if (children > 1) children--;
    pages = pages > 3 ? pages - 3 : 0;
    if (Metadata) pages /= 2;
    return children < pages ? children : pages;
}
#endif

//
// NvmeAddNamespaceData - Give a namespace a LUN from its Identify data: the
// next one (Slot = LunCount), or the one it had before it went away
//
static BOOLEAN NvmeAddNamespaceData(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG NamespaceId,
                                    IN PNVME_IDENTIFY_NAMESPACE nsData, IN ULONG Slot)
{
    PNVME_LUN lun;
    UCHAR format;
    UCHAR lbads;
    USHORT ms, metaSize;
    BOOLEAN piAct;
#ifdef NVMEWIN_W9X
    UCHAR blockShift;
#endif

    // NVMe 1.x reserves FLBAS[6:5]. NVMe 2.x uses them for extended
    // format indices when more formats are reported; we support LBAF0..15.
    if (Slot >= NVMEWIN_MAX_LUNS || nsData->NamespaceSize == 0 ||
        (DevExt->Version >= 0x00020000 && nsData->NumberOfLbaFormats >= 16 &&
         (nsData->FormattedLbaSize & 0x60) != 0)) {
        return FALSE;
    }

    // The LBA format in use: FLBAS bits 3:0 index LBAF0..15, LBADS is log2 of the block size
    format = (UCHAR)(nsData->FormattedLbaSize & NVME_FLBAS_INDEX_MASK);
    lbads = nsData->LbaFormats[format].LbaDataSize;
    ms = nsData->LbaFormats[format].MetadataSize;

#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: NSID %u - blocks=%I64u LBAF%u (LBADS=%u MS=%u) NSFEAT=%02X\n",
                   NamespaceId, nsData->NamespaceSize, format, lbads, ms, nsData->NamespaceFeatures);
#endif

    // 512 to 4096-byte blocks. Metadata (MS != 0): protection information
    // alone (MS = 8 with DPS) is inserted and stripped by the controller
    // (PRACT); other metadata in a separate buffer (one PRP pool page per
    // command, MS up to NVMEWIN_MAX_META), protection information in it
    // generated and checked by the controller. Metadata inside the blocks
    // (extended LBA) cannot be shown as plain blocks.
    piAct = FALSE;
    metaSize = 0;
    if (ms != 0) {
        UCHAR dps = (UCHAR)(((PUCHAR)nsData)[29] & 0x07);
        if (nsData->FormattedLbaSize & NVME_FLBAS_EXTENDED) {
            ms = 0xFFFF;
        } else if (dps != 0 && ms == 8) {
            piAct = TRUE;
        } else if (ms <= NVMEWIN_MAX_META && lbads >= 9 && lbads <= 12) {
            ULONG blocks = DevExt->MaxTransferSizeBytes >> lbads;
            metaSize = ms;
            piAct = (BOOLEAN)(dps != 0);
            if (blocks * ms > NVME_PAGE_SIZE) {
                if (!DevExt->TransferReported) {
                    // Keep each command small enough for one metadata page
                    DevExt->MaxTransferSizeBytes = (NVME_PAGE_SIZE / ms) << lbads;
                } else {
                    ms = 0xFFFF;
                }
            }
        } else {
            ms = 0xFFFF;
        }
    }
    if (lbads < 9 || lbads > 12 || ms == 0xFFFF) {
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: NSID %u - LBA format not supported, skipped\n", NamespaceId);
#endif
        return FALSE;
    }

#ifdef NVMEWIN_W9X
    // A late namespace must fit the published limit. The serial bounce
    // path can handle requests that exceed the batch's page or SQ budget.
    blockShift = DevExt->Sector4K && lbads == 9 && nsData->NamespaceSize >= 0x100000000ULL ? 12 : lbads;
    if (DevExt->TransferReported && DevExt->SplitEnabled && DevExt->XBounce == NULL) {
        ULONG chunk = (DevExt->MaxTransferSizeBytes >> blockShift) << blockShift;
        ULONG limit = NvmeSplitPortLimit9x(1, chunk, NvmeSplitBatchChildren9x(DevExt, (BOOLEAN)(metaSize != 0)));
        if ((DevExt->PortTransferBytes >> blockShift) > (limit >> blockShift)) return FALSE;
    }
#endif
    lun = &DevExt->Luns[Slot];
    lun->NamespaceId = NamespaceId;
    lun->GoneNsid = 0;
    lun->MetaSize = metaSize;
    lun->PiAct = piAct;
    lun->NativeSize = nsData->NamespaceSize;
    lun->NativeFormat = (UCHAR)(nsData->FormattedLbaSize & 0x1F);
    lun->Protection = (UCHAR)(((PUCHAR)nsData)[29] & 0x0F);
    lun->SizeInBlocks = nsData->NamespaceSize;
    lun->NativeLbaShift = lbads;
    lun->BlockShift = lbads;
    lun->BlockSize = 1UL << lbads;
    lun->LbaShift = 0;
    // 4K=1: a namespace of 2 TB and more with 512-byte blocks is shown with
    // 4096-byte blocks, so systems with 32-bit block addresses (READ(10),
    // an MBR) reach up to 16 TB of it
    if (DevExt->Sector4K && lbads == 9 && lun->SizeInBlocks >= 0x100000000ULL) {
        lun->LbaShift = 3;
        lun->BlockShift = 12;
        lun->BlockSize = 4096;
        lun->SizeInBlocks >>= 3;
    }
    lun->Thin = (BOOLEAN)((nsData->NamespaceFeatures & NVME_NSFEAT_THIN) != 0);
    memcpy(lun->Nguid, nsData->Nguid, sizeof(lun->Nguid));
    memcpy(lun->Eui64, nsData->Eui64, sizeof(lun->Eui64));
    lun->NonTaggedInFlight = NULL;
    if (Slot == DevExt->LunCount) {
        DevExt->LunCount++;
    }

#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: LUN %u = NSID %u, %u-byte blocks\n",
                   Slot, NamespaceId, lun->BlockSize);
#endif
    return TRUE;
}

//
// NvmeIdentifyNamespace - Find the active namespaces, one LUN each
//
static BOOLEAN NvmeReadNamespaceIds(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG NamespaceCount)
{
    ULONG count = 0;
    BOOLEAN listed = FALSE;

    if (DevExt->Version >= 0x00010100) {
        listed = NvmeIdentifySync(DevExt, 0, NVME_CNS_ACTIVE_NS);
        if (DevExt->HpSetupYield || DevExt->HpSetupFailed ||
            (!listed && DevExt->IdentityHeld)) return FALSE;
    }
    if (listed) {
        PULONG list = (PULONG)DevExt->UtilityBuffer;
        while (count < NVMEWIN_MAX_LUNS * 2 && list[count] != 0) {
            DevExt->HpNsIds[count] = list[count];
            count++;
        }
    } else {
        while (count < NVMEWIN_MAX_LUNS * 2 && count < NamespaceCount) {
            DevExt->HpNsIds[count] = count + 1;
            count++;
        }
    }
    DevExt->HpNsCount = count;
    DevExt->HpNsCursor = 0;
    DevExt->HpNsRetry = FALSE;
    DevExt->LunCount = 0;
    memset(DevExt->Luns, 0, sizeof(DevExt->Luns));
    return TRUE;
}

static BOOLEAN NvmeRejectSetup(IN PHW_DEVICE_EXTENSION DevExt, IN BOOLEAN Replaced);
static BOOLEAN NvmeSameSavedNamespace(IN PNVME_LUN Prev, IN PNVME_LUN Lun);

static BOOLEAN NvmeMissingNamespaceIds(IN PNVME_LUN Prev, IN PNVME_IDENTIFY_NAMESPACE Data)
{
    // Zero is valid for optional IDs the drive has never reported.
    return (BOOLEAN)((NvmeHasBytes(Prev->Nguid, sizeof(Prev->Nguid)) &&
                      !NvmeHasBytes(Data->Nguid, sizeof(Data->Nguid))) ||
                     (NvmeHasBytes(Prev->Eui64, sizeof(Prev->Eui64)) &&
                      !NvmeHasBytes(Data->Eui64, sizeof(Data->Eui64))));
}

static BOOLEAN NvmeNamespaceIdentityIncomplete(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Nsid,
                                               IN PNVME_IDENTIFY_NAMESPACE Data, IN PNVME_LUN Lun)
{
    ULONG k;
    BOOLEAN incomplete = FALSE;

    // Match the live slot first, just as NvmeMatchNamespaces does.
    for (k = 0; k < DevExt->PrevLunCount; k++) {
        PNVME_LUN prev = &DevExt->PrevLuns[k];
        if (prev->NamespaceId == Nsid) return NvmeMissingNamespaceIds(prev, Data);
    }
    for (k = 0; k < DevExt->PrevLunCount; k++) {
        PNVME_LUN prev = &DevExt->PrevLuns[k];
        if (prev->NamespaceId != 0 || prev->GoneNsid != Nsid) continue;
        if (Lun != NULL && NvmeSameSavedNamespace(prev, Lun)) return FALSE;
        if (NvmeMissingNamespaceIds(prev, Data)) incomplete = TRUE;
    }
    return incomplete;
}

static BOOLEAN NvmeIdentifyNamespaces(IN PHW_DEVICE_EXTENSION DevExt)
{
    PNVME_IDENTIFY_NAMESPACE data = (PNVME_IDENTIFY_NAMESPACE)DevExt->UtilityBuffer;

    while (DevExt->HpNsCursor < DevExt->HpNsCount && DevExt->LunCount < NVMEWIN_MAX_LUNS) {
        ULONG nsid = DevExt->HpNsIds[DevExt->HpNsCursor];
        ULONG k;
        for (k = 0; k < DevExt->NsOffCount && DevExt->NsOff[k] != nsid; k++) ;
        if (k == DevExt->NsOffCount) {
            if (NvmeIdentifySync(DevExt, nsid, NVME_CNS_NAMESPACE)) {
                ULONG slot = DevExt->LunCount;
                PNVME_LUN lun = NULL;

                // Retry an empty page once, except on the final attempt.
                if (DevExt->IdentityHeld && !NvmeHasBytes((const UCHAR *)data, sizeof(*data))) {
                    if (!DevExt->HpNsRetry && !DevExt->HpSetupFinal) {
                        DevExt->HpNsRetry = TRUE;
                        continue;
                    }
                    for (k = 0; k < DevExt->PrevLunCount; k++) {
                        PNVME_LUN prev = &DevExt->PrevLuns[k];
                        if (prev->NamespaceId == nsid ||
                            (prev->NamespaceId == 0 && prev->GoneNsid == nsid)) {
                            return NvmeRejectSetup(DevExt, FALSE);
                        }
                    }
                    if (DevExt->Version >= 0x00010100) return NvmeRejectSetup(DevExt, FALSE);
                }
                if (NvmeAddNamespaceData(DevExt, nsid, data, slot)) lun = &DevExt->Luns[slot];
                if (DevExt->IdentityHeld && NvmeNamespaceIdentityIncomplete(DevExt, nsid, data, lun)) {
                    return NvmeRejectSetup(DevExt, FALSE);
                }
            } else if (DevExt->HpSetupYield || DevExt->HpSetupFailed) {
                return FALSE;
            } else if (DevExt->IdentityHeld) {
                return NvmeRejectSetup(DevExt, FALSE);
            }
        }
        DevExt->HpNsRetry = FALSE;
        DevExt->HpNsCursor++;
    }
    // Keep LUN 0 usable for SMART/IOCTLs even without a namespace.
    return TRUE;
}

//
// NvmeSubmitAer - Keep one Asynchronous Event Request outstanding
//
VOID NvmeSubmitAer(IN PHW_DEVICE_EXTENSION DevExt)
{
    NVME_COMMAND cmd;

    if (!DevExt->AerOn || DevExt->AerOutstanding || DevExt->Stopped || !DevExt->InitComplete) {
        return;
    }
    memset(&cmd, 0, sizeof(cmd));
    cmd.CDW0.Fields.Opcode = NVME_ADMIN_ASYNC_EVENT;
    cmd.CDW0.Fields.CommandId = ADMIN_CID_AER;
    if (NvmeSubmitCommand(DevExt, &DevExt->AdminQueue, &cmd)) {
        DevExt->AerOutstanding = TRUE;
    }
}

//
// Configure asynchronous events before publishing the adapter as ready.
// The first AER is submitted after startup finishes.
//
static VOID NvmeConfigureAer(IN PHW_DEVICE_EXTENSION DevExt)
{
    NVME_COMMAND cmd;
    ULONG events = 0x1F;                        // SMART / health critical warnings

    DevExt->AerOutstanding = FALSE;
    DevExt->AerLogPending = FALSE;
    DevExt->AerLogInFlight = FALSE;
    DevExt->AerOn = (BOOLEAN)(DevExt->HotPlug && !DevExt->DumpMode);
    if (!DevExt->AerOn) {
        return;
    }
    if (DevExt->Oaes & NVME_OAES_NS_ATTR) {
        events |= 0x100;
    }
    if (DevExt->Oaes & NVME_OAES_FW_ACTIVATE) {
        events |= 0x200;
    }
    memset(&cmd, 0, sizeof(cmd));
    cmd.CDW0.Fields.Opcode = NVME_ADMIN_SET_FEATURES;
    cmd.CDW10 = NVME_FEAT_ASYNC_EVENT;
    cmd.CDW11 = events;
    NvmeAdminSync(DevExt, &cmd, NVMEWIN_ADMIN_TIMEOUT_MS);
}

//
// NvmeAerReadLog - Timer: ask for the log page of the last event (reading
// it clears the event, RAE = 0). The command is submitted and not waited
// for: NvmeAerLogDone takes its completion wherever completions are found
// (interrupt, Fast Polling, the timer), so the timer never waits for the
// controller. A read the controller has not answered after
// NVMEWIN_AER_LOG_TICKS checks ends the events: its page stays taken, since
// the controller may still write it, until the next setup.
//
VOID NvmeAerReadLog(IN PHW_DEVICE_EXTENSION DevExt)
{
    NVME_COMMAND cmd;
    UCHAR page;
    ULONG bytes = (DevExt->AerLog == 0x04) ? NVME_PAGE_SIZE : 512;

    if (DevExt->AerLogInFlight) {
        if (++DevExt->AerLogTicks >= NVMEWIN_AER_LOG_TICKS) {
            DevExt->AerLogPending = FALSE;
            DevExt->AerOn = FALSE;
        }
        return;
    }
    if (!DevExt->AerOn || DevExt->Stopped || !DevExt->InitComplete) {
        DevExt->AerLogPending = FALSE;
        return;
    }
    page = AllocatePrpListPage(DevExt);
    if (page == 0xFF) {
        return;                                 // pool busy: the next check
    }
    memset(GetPrpListPageVirtual(DevExt, page), 0, NVME_PAGE_SIZE);
    memset(&cmd, 0, sizeof(cmd));
    cmd.CDW0.Fields.Opcode = NVME_ADMIN_GET_LOG_PAGE;
    cmd.CDW0.Fields.CommandId = ADMIN_CID_AER_LOG;
    cmd.NSID = 0xFFFFFFFF;
    cmd.PRP1 = GetPrpListPagePhysical(DevExt, page).QuadPart;
    cmd.CDW10 = DevExt->AerLog | (((bytes / 4) - 1) << 16);
    if (!NvmeSubmitCommand(DevExt, &DevExt->AdminQueue, &cmd)) {
        FreePrpListPage(DevExt, page);          // admin queue full: the next check
        return;
    }
    DevExt->AerLogPage = page;
    DevExt->AerLogTicks = 0;
    DevExt->AerLogInFlight = TRUE;
    DevExt->AerLogPending = FALSE;
}

//
// NvmeAerLogDone - The event's log page read (ADMIN_CID_AER_LOG) completed:
// what it means for the driver, its page given back, the next request. A
// read that failed leaves the event set in the controller, which then
// reports none of its kind: no further requests.
//
VOID NvmeAerLogDone(IN PHW_DEVICE_EXTENSION DevExt, IN USHORT Status)
{
    PUCHAR buffer;

    if (!DevExt->AerLogInFlight) {
        return;                                 // ended by a reset or a removal
    }
    DevExt->AerLogInFlight = FALSE;
    buffer = (PUCHAR)GetPrpListPageVirtual(DevExt, DevExt->AerLogPage);
#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: event type %u info %02X log %02X, log read status %04X\n",
                   DevExt->AerType, DevExt->AerInfo, DevExt->AerLog, Status);
#endif
    // The event's kind comes with the event itself; only the health byte
    // needs the page
    if (DevExt->AerType == NVME_AER_TYPE_NOTICE && DevExt->AerInfo == NVME_AER_NOTICE_NS_CHANGED) {
        DevExt->NsChangePending = TRUE;
    } else if (DevExt->AerType == NVME_AER_TYPE_SMART && Status == NVME_SC_SUCCESS) {
        DevExt->HealthWarning = buffer[0];
    }
    FreePrpListPage(DevExt, DevExt->AerLogPage);
    if (Status != NVME_SC_SUCCESS) {
        DevExt->AerOn = FALSE;
        return;
    }
    NvmeSubmitAer(DevExt);
}

//
// NvmeHotPlugNamespaces - HOTPLUG=1: the active namespace list read again
// (into a page of the PRP list pool; the utility buffer is that pool once
// the controller runs). A namespace that is gone keeps its LUN without a
// namespace (requests fail); a new one gets the next free LUN, never one
// a namespace had before. TRUE when something changed.
//
static BOOLEAN NvmeSameNamespaceData(IN PNVME_LUN Lun, IN PNVME_IDENTIFY_NAMESPACE Data)
{
    UCHAR format = (UCHAR)(Data->FormattedLbaSize & NVME_FLBAS_INDEX_MASK);
    USHORT metaSize = Lun->MetaSize != 0 ? Lun->MetaSize : (Lun->PiAct ? 8 : 0);

    return (BOOLEAN)(Data->NamespaceSize == Lun->NativeSize &&
        (Data->FormattedLbaSize & 0x1F) == Lun->NativeFormat &&
        (((PUCHAR)Data)[29] & 0x0F) == Lun->Protection &&
        Data->LbaFormats[format].LbaDataSize == Lun->NativeLbaShift &&
        Data->LbaFormats[format].MetadataSize == metaSize &&
        memcmp(Data->Nguid, Lun->Nguid, sizeof(Lun->Nguid)) == 0 &&
        memcmp(Data->Eui64, Lun->Eui64, sizeof(Lun->Eui64)) == 0);
}

BOOLEAN NvmeHotPlugNamespaces(IN PHW_DEVICE_EXTENSION DevExt)
{
    ULONG nsids[NVMEWIN_MAX_LUNS * 2];
    ULONG count = 0, i, l, k;
    UCHAR page;
    PULONG buffer;
    BOOLEAN changed = FALSE;

    if (DevExt->Version < 0x00010100 || DevExt->NsListBroken) {
        return FALSE;                           // no active namespace list
    }
    page = AllocatePrpListPage(DevExt);
    if (page == 0xFF) {
        return FALSE;                           // pool busy: the next check
    }
    buffer = (PULONG)GetPrpListPageVirtual(DevExt, page);
    if (!NvmeIdentifyInto(DevExt, 0, NVME_CNS_ACTIVE_NS, buffer, GetPrpListPagePhysical(DevExt, page),
                          NVMEWIN_HOTPLUG_ADMIN_MS)) {
        if (!DevExt->SyncDone) {
            // No answer in time: the controller may still write the page,
            // so it stays taken, and the list is not read again
            DevExt->NsListBroken = TRUE;
            return FALSE;
        }
        FreePrpListPage(DevExt, page);
        return FALSE;
    }
    while (count < NVMEWIN_MAX_LUNS * 2 && buffer[count] != 0) {
        nsids[count] = buffer[count];
        count++;
    }

    // After a format or sanitize: a namespace whose size or format changed
    // is a new one (it gets a new LUN, as for any other namespace)
    if (DevExt->NsRefresh) {
        DevExt->NsRefresh = FALSE;
        for (l = 0; l < DevExt->LunCount; l++) {
            PNVME_LUN lun = &DevExt->Luns[l];
            PNVME_IDENTIFY_NAMESPACE ns = (PNVME_IDENTIFY_NAMESPACE)buffer;
            if (lun->NamespaceId == 0) {
                continue;
            }
            if (!NvmeIdentifyInto(DevExt, lun->NamespaceId, NVME_CNS_NAMESPACE, buffer, GetPrpListPagePhysical(DevExt, page),
                                  NVMEWIN_HOTPLUG_ADMIN_MS)) {
                if (!DevExt->SyncDone) {
                    DevExt->NsListBroken = TRUE;
                    return changed;
                }
                continue;
            }
            if (NvmeSameNamespaceData(lun, ns)) {
                continue;
            }
#ifdef NVMEWIN_DBG
            ScsiDebugPrint(0, "RDC NVMe driver for Windows: NSID %u changed its format (LUN %u)\n", lun->NamespaceId, l);
#endif
            lun->GoneNsid = 0;                         // the old slot cannot be reused
            lun->NamespaceId = 0;
            lun->SizeInBlocks = 0;
            changed = TRUE;
        }
        // the namespace list is read again into the same page below
        if (!NvmeIdentifyInto(DevExt, 0, NVME_CNS_ACTIVE_NS, buffer, GetPrpListPagePhysical(DevExt, page),
                              NVMEWIN_HOTPLUG_ADMIN_MS)) {
            if (!DevExt->SyncDone) {
                DevExt->NsListBroken = TRUE;
                return changed;
            }
            FreePrpListPage(DevExt, page);
            return changed;
        }
        count = 0;
        while (count < NVMEWIN_MAX_LUNS * 2 && buffer[count] != 0) {
            nsids[count] = buffer[count];
            count++;
        }
    }

    // Gone
    for (l = 0; l < DevExt->LunCount; l++) {
        if (DevExt->Luns[l].NamespaceId == 0) {
            continue;
        }
        for (i = 0; i < count && nsids[i] != DevExt->Luns[l].NamespaceId; i++) ;
        if (i < count) {
            continue;
        }
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: NSID %u gone (LUN %u)\n", DevExt->Luns[l].NamespaceId, l);
#endif
        DevExt->Luns[l].GoneNsid = DevExt->Luns[l].NamespaceId;
        DevExt->Luns[l].NamespaceId = 0;
        DevExt->Luns[l].SizeInBlocks = 0;
        changed = TRUE;
    }

    // New
    for (i = 0; i < count; i++) {
        for (l = 0; l < DevExt->LunCount && DevExt->Luns[l].NamespaceId != nsids[i]; l++) ;
        if (l < DevExt->LunCount) {
            continue;
        }
        for (k = 0; k < DevExt->NsOffCount && DevExt->NsOff[k] != nsids[i]; k++) ;
        if (k < DevExt->NsOffCount) {
            continue;
        }
        if (!NvmeIdentifyInto(DevExt, nsids[i], NVME_CNS_NAMESPACE, buffer, GetPrpListPagePhysical(DevExt, page),
                              NVMEWIN_HOTPLUG_ADMIN_MS)) {
            if (!DevExt->SyncDone) {
                DevExt->NsListBroken = TRUE;    // see above: the page stays taken
                return changed;
            }
            continue;
        }
        // The same namespace back (NSID, size, NGUID and EUI64, which the
        // LUN kept): its old LUN (Windows 2000 did not find a new LUN behind
        // the gap the namespace left); any other one, a namespace created
        // again under the same number included: the next LUN, never one
        // another namespace had (all namespaces show the same INQUIRY data)
        for (l = 0; l < DevExt->LunCount; l++) {
            if (DevExt->Luns[l].NamespaceId == 0 && DevExt->Luns[l].GoneNsid == nsids[i] &&
                NvmeSameNamespaceData(&DevExt->Luns[l], (PNVME_IDENTIFY_NAMESPACE)buffer)) {
                break;
            }
        }
        if (l == DevExt->LunCount && DevExt->LunCount >= NVMEWIN_MAX_LUNS) {
            continue;
        }
        if (NvmeAddNamespaceData(DevExt, nsids[i], (PNVME_IDENTIFY_NAMESPACE)buffer, l)) {
#ifdef NVMEWIN_DBG
            ScsiDebugPrint(0, "RDC NVMe driver for Windows: NSID %u arrived (LUN %u)\n", nsids[i], l);
#endif
            changed = TRUE;
        }
    }
    FreePrpListPage(DevExt, page);
    return changed;
}

//
// NvmeIdentifyEx - Send Identify command with custom parameters
//
BOOLEAN NvmeIdentifyEx(
    IN PHW_DEVICE_EXTENSION DevExt,
    IN ULONG NamespaceId,
    IN ULONG CNS,
    IN USHORT CommandId,
    IN PSCSI_REQUEST_BLOCK Srb)
{
    NVME_COMMAND cmd;
    PVOID prpPageVirt;
    UCHAR prpPageIndex;
    PNVME_SRB_EXTENSION srbExt;

    // Store PRP page index in SRB extension so we can free it on completion
    if (!Srb->SrbExtension) {
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeIdentifyEx - SRB has no extension\n");
#endif
        return FALSE;
    }
    srbExt = (PNVME_SRB_EXTENSION)Srb->SrbExtension;

    // Allocate a PRP page for the identify data buffer (4KB)
    prpPageIndex = AllocatePrpListPage(DevExt);
    if (prpPageIndex == 0xFF) {
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeIdentifyEx - Failed to allocate PRP page\n");
#endif
        return FALSE;
    }
    srbExt->PrpListPage = prpPageIndex;

    // Zero out the page to prevent stale data issues
    prpPageVirt = GetPrpListPageVirtual(DevExt, prpPageIndex);
    memset(prpPageVirt, 0, NVME_PAGE_SIZE);

    memset(&cmd, 0, sizeof(NVME_COMMAND));

    // Build Identify command
    cmd.CDW0.Fields.Opcode = NVME_ADMIN_IDENTIFY;
    cmd.CDW0.Fields.Flags = 0;
    cmd.CDW0.Fields.CommandId = CommandId;
    cmd.NSID = NamespaceId;
    cmd.PRP1 = GetPrpListPagePhysical(DevExt, prpPageIndex).QuadPart;
    cmd.PRP2 = 0;  // Single page transfer, no PRP2 needed
    cmd.CDW10 = CNS;

#ifdef NVMEWIN_DBG_CMD
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeIdentifyEx - CDW0=%08X (OPC=%02X CID=%04X) NSID=%08X PRP1=%08X%08X CDW10=%08X\n",
                   cmd.CDW0.AsUlong, cmd.CDW0.Fields.Opcode, cmd.CDW0.Fields.CommandId,
                   cmd.NSID, (ULONG)(cmd.PRP1 >> 32), (ULONG)(cmd.PRP1 & 0xFFFFFFFF),
                   cmd.CDW10);
#endif

    if (CommandId & CID_NON_TAGGED_FLAG) {
        DevExt->Luns[CID_LUN(CommandId)].NonTaggedInFlight = Srb;
    }
    if (!NvmeSubmitAdminCommand(DevExt, &cmd)) {
        if (CommandId & CID_NON_TAGGED_FLAG) {
            DevExt->Luns[CID_LUN(CommandId)].NonTaggedInFlight = NULL;
        }
        FreePrpListPage(DevExt, prpPageIndex);
        srbExt->PrpListPage = 0xFF;
        return FALSE;
    } else {
        return TRUE;
    }
}

//
// NvmeGetLogPage - Retrieve a log page from NVMe device asynchronously
// Uses PRP page allocator for DMA buffer, untagged operation
// ScsiPort guarantees only one untagged request at a time
//
BOOLEAN NvmeGetLogPage(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb, IN UCHAR LogPageId)
{
    NVME_COMMAND cmd;
    PVOID prpPageVirt;
    UCHAR prpPageIndex;
    ULONG numdl;
    PNVME_SRB_EXTENSION srbExt;

    // Store PRP page index in SRB extension so we can free it on completion
    if (!Srb->SrbExtension) {
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeGetLogPage - SRB has no extension\n");
#endif
        return FALSE;
    }
    srbExt = (PNVME_SRB_EXTENSION)Srb->SrbExtension;

    // Allocate a PRP page for the log data buffer (4KB)
    prpPageIndex = AllocatePrpListPage(DevExt);
    if (prpPageIndex == 0xFF) {
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeGetLogPage - Failed to allocate PRP page\n");
#endif
        return FALSE;
    }
    srbExt->PrpListPage = prpPageIndex;

    // Zero out the page to prevent stale data issues
    prpPageVirt = GetPrpListPageVirtual(DevExt, prpPageIndex);
    memset(prpPageVirt, 0, NVME_PAGE_SIZE);

    memset(&cmd, 0, sizeof(NVME_COMMAND));

    cmd.CDW0.Fields.Opcode = NVME_ADMIN_GET_LOG_PAGE;
    cmd.CDW0.Fields.CommandId = NvmeBuildAdminCommandId(DevExt, Srb, ADMIN_KIND_GET_LOG_PAGE);
    cmd.NSID = 0xFFFFFFFF;  // Global log page (not namespace-specific)
    cmd.PRP1 = GetPrpListPagePhysical(DevExt, prpPageIndex).QuadPart;
    cmd.PRP2 = 0;  // Single page transfer

    // Calculate NUMDL (number of dwords - 1) for 512 bytes (SMART log size)
    numdl = (512 / 4) - 1;
    // Bits 31:16 = NUMDL (Number of Dwords Lower)
    // Bits 15:08 = Reserved
    // Bits 07:00 = LID (Log Page Identifier)
    cmd.CDW10 = (LogPageId & 0xFF) | ((numdl & 0xFFFF) << 16);

#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeGetLogPage - LID=0x%02X PRP=%u Phys=%08X%08X\n",
                   LogPageId, prpPageIndex, (ULONG)(cmd.PRP1 >> 32), (ULONG)(cmd.PRP1));
#endif

    // ScsiPort manages the untagged SRB, we can retrieve it in completion with ScsiPortGetSrb()
    if (cmd.CDW0.Fields.CommandId & CID_NON_TAGGED_FLAG) {
        DevExt->Luns[NVME_LUN_INDEX(Srb)].NonTaggedInFlight = Srb;
    }
    if (!NvmeSubmitAdminCommand(DevExt, &cmd)) {
        if (cmd.CDW0.Fields.CommandId & CID_NON_TAGGED_FLAG) {
            DevExt->Luns[NVME_LUN_INDEX(Srb)].NonTaggedInFlight = NULL;
        }
        FreePrpListPage(DevExt, prpPageIndex);
        srbExt->PrpListPage = 0xFF;
        return FALSE;
    } else {
        return TRUE;
    }
}

//
// NvmeGetLogPageEx - Retrieve a log page with custom parameters
//
BOOLEAN NvmeGetLogPageEx(
    IN PHW_DEVICE_EXTENSION DevExt,
    IN PSCSI_REQUEST_BLOCK Srb,
    IN UCHAR LogPageId,
    IN ULONG NamespaceId,
    IN USHORT CommandId,
    IN ULONG NumDwords)
{
    NVME_COMMAND cmd;
    PVOID prpPageVirt;
    UCHAR prpPageIndex;
    ULONG numdl;
    PNVME_SRB_EXTENSION srbExt;

    // Store PRP page index in SRB extension so we can free it on completion
    if (!Srb->SrbExtension) {
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeGetLogPageEx - SRB has no extension\n");
#endif
        return FALSE;
    }
    srbExt = (PNVME_SRB_EXTENSION)Srb->SrbExtension;

    // Allocate a PRP page for the log data buffer (4KB)
    prpPageIndex = AllocatePrpListPage(DevExt);
    if (prpPageIndex == 0xFF) {
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeGetLogPageEx - Failed to allocate PRP page\n");
#endif
        return FALSE;
    }
    srbExt->PrpListPage = prpPageIndex;

    // Zero out the page to prevent stale data issues
    prpPageVirt = GetPrpListPageVirtual(DevExt, prpPageIndex);
    memset(prpPageVirt, 0, NVME_PAGE_SIZE);

    memset(&cmd, 0, sizeof(NVME_COMMAND));

    cmd.CDW0.Fields.Opcode = NVME_ADMIN_GET_LOG_PAGE;
    cmd.CDW0.Fields.CommandId = CommandId;
    cmd.NSID = NamespaceId;
    cmd.PRP1 = GetPrpListPagePhysical(DevExt, prpPageIndex).QuadPart;
    cmd.PRP2 = 0;  // Single page transfer

    // NUMDL = number of dwords minus 1
    // If NumDwords is 0, default to full page (1024 DWORDs = 4096 bytes)
    if (NumDwords == 0) {
        numdl = (NVME_PAGE_SIZE >> 2) - 1;  // 1023 (0x3FF) for 4KB
    } else {
        numdl = NumDwords - 1;
    }

    // Bits 31:16 = NUMDL (Number of Dwords Lower)
    // Bits 15:08 = Reserved
    // Bits 07:00 = LID (Log Page Identifier)
    cmd.CDW10 = (LogPageId & 0xFF) | ((numdl & 0xFFFF) << 16);

#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeGetLogPageEx - LID=0x%02X NSID=%08X CID=%04X NUMDL=%u PRP=%u Phys=%08X%08X\n",
                   LogPageId, NamespaceId, CommandId, numdl, prpPageIndex, (ULONG)(cmd.PRP1 >> 32), (ULONG)(cmd.PRP1));
#endif

    if (CommandId & CID_NON_TAGGED_FLAG) {
        DevExt->Luns[CID_LUN(CommandId)].NonTaggedInFlight = Srb;
    }
    if (!NvmeSubmitAdminCommand(DevExt, &cmd)) {
        if (CommandId & CID_NON_TAGGED_FLAG) {
            DevExt->Luns[CID_LUN(CommandId)].NonTaggedInFlight = NULL;
        }
        FreePrpListPage(DevExt, prpPageIndex);
        srbExt->PrpListPage = 0xFF;
        return FALSE;
    } else {
        return TRUE;
    }
}

//
// NvmeBuildCommandId - Build NVMe Command ID from SRB
// For tagged requests: QueueTag (bit 15 clear)
// For non-tagged requests: sequence number with bit 15 set
// Both carry the logical unit index in bits 8-12
//
USHORT NvmeBuildCommandId(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb)
{
    USHORT commandId;
    USHORT lunBits = (USHORT)((NVME_LUN_INDEX(Srb) << CID_LUN_SHIFT) & CID_LUN_MASK);

    // Check if this is a tagged request
    // Note: QueueTag == SP_UNTAGGED (0xFF) means non-tagged even if SRB_FLAGS_QUEUE_ACTION_ENABLE is set
    if ((Srb->SrbFlags & SRB_FLAGS_QUEUE_ACTION_ENABLE) && (Srb->QueueTag != SP_UNTAGGED)) {
        // Tagged request - use QueueTag directly
        commandId = (USHORT)(((USHORT)Srb->QueueTag & CID_TAG_MASK) | lunBits);
    } else {
        // Non-tagged request - generate sequence number with flag bit set
        commandId = (USHORT)((DevExt->NextNonTaggedId & CID_TAG_MASK) | lunBits | CID_NON_TAGGED_FLAG);
        DevExt->NextNonTaggedId++;
    }

    return commandId;
}

//
// NvmeFreeSrbPages - Give back the PRP list and metadata pages of a request
//
VOID NvmeFreeSrbPages(IN PHW_DEVICE_EXTENSION DevExt, IN PNVME_SRB_EXTENSION SrbExt)
{
    if (SrbExt->PrpListPage != 0xFF) {
        FreePrpListPage(DevExt, SrbExt->PrpListPage);
        SrbExt->PrpListPage = 0xFF;
    }
    if (SrbExt->MetaPage != 0xFF) {
        FreePrpListPage(DevExt, SrbExt->MetaPage);
        SrbExt->MetaPage = 0xFF;
    }
#ifdef NVMEWIN_W9X
    if (SrbExt->Bounced) {
        DevExt->XBounceSrb = NULL;
        SrbExt->Bounced = 0;
    }
#endif
}

//
// NvmeBuildAdminCommandId - Command ID for an admin command carrying an SRB
//
USHORT NvmeBuildAdminCommandId(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb, IN ULONG Kind)
{
    return (USHORT)(NvmeBuildCommandId(DevExt, Srb) | ((Kind << CID_KIND_SHIFT) & CID_KIND_MASK));
}

//
// NvmeBuildFlushCommandId - Build CID for ORDERED tag flush command
// Uses the SRB's QueueTag with the ORDERED_FLUSH flag bit set
//
USHORT NvmeBuildFlushCommandId(IN PSCSI_REQUEST_BLOCK Srb)
{
    USHORT commandId;

    // For ORDERED flush, use QueueTag with flush flag bit set
    commandId = (USHORT)(((USHORT)Srb->QueueTag & CID_TAG_MASK) |
                         ((NVME_LUN_INDEX(Srb) << CID_LUN_SHIFT) & CID_LUN_MASK) |
                         CID_ORDERED_FLUSH_FLAG);

    return commandId;
}

//
// NvmeGetSrbFromCommandId - Retrieve SRB from Command ID
// Decodes the CID and calls ScsiPortGetSrb with appropriate parameters
//
PSCSI_REQUEST_BLOCK NvmeGetSrbFromCommandId(IN PHW_DEVICE_EXTENSION DevExt, IN USHORT commandId)
{
    LONG queueTag;
    PSCSI_REQUEST_BLOCK Srb;
    UCHAR lun = CID_LUN(commandId);

    // Check if this is a non-tagged request (bit 15 set)
    if (commandId & CID_NON_TAGGED_FLAG) {
        // Non-tagged request - use SP_UNTAGGED
        queueTag = SP_UNTAGGED;
    } else if (commandId & CID_ORDERED_FLUSH_FLAG) {
        // There is no actual SRB for the flush, the next command has SRB
        return NULL;
    } else {
        // Normal tagged request - extract QueueTag
        queueTag = (LONG)(commandId & CID_TAG_MASK);
    }

    Srb = ScsiPortGetSrb(DevExt, 0, (UCHAR)(lun / NVMEWIN_LUNS_PER_TARGET), (UCHAR)(lun % NVMEWIN_LUNS_PER_TARGET), queueTag);
    if (queueTag == SP_UNTAGGED) {
        if (!Srb)
            Srb = DevExt->Luns[lun].NonTaggedInFlight;
        DevExt->Luns[lun].NonTaggedInFlight = NULL;
    }
    return Srb;
}

//
// NvmeBuildReadWriteCommand - Build NVMe Read/Write command from SCSI CDB
//
//
// NvmeAddBytes - a 64-bit byte count kept as two ULONGs
//
static VOID NvmeAddBytes(IN OUT PULONG Pair, IN ULONG Bytes)
{
    Pair[0] += Bytes;
    if (Pair[0] < Bytes) {
        Pair[1]++;
    }
}

//
// NvmeIsTrimPattern - the data is the TRIM pattern, repeated from the first
// byte, over its whole length. Any length: a file system splits a write at
// fragment boundaries, and TRIMNT's pattern repeats every 512 bytes, so
// every piece still matches.
//
static BOOLEAN NvmeIsTrimPattern(IN PHW_DEVICE_EXTENSION DevExt, IN PUCHAR Data, IN ULONG Length)
{
    PUCHAR pattern = (PUCHAR)DevExt->TrimPattern;
    ULONG i, j;

    if (Data == NULL || pattern == NULL || Length == 0) {
        return FALSE;
    }
    for (i = 0; i < Length; i += 4096) {
        for (j = 0; j < 4096 && i + j < Length; j += 4) {
            if (*(ULONG UNALIGNED *)(Data + i + j) != *(ULONG UNALIGNED *)(pattern + j)) {
                return FALSE;
            }
        }
    }
    return TRUE;
}

static BOOLEAN NvmeWriteIsTrimPattern(IN PHW_DEVICE_EXTENSION DevExt,
                                     IN PSCSI_REQUEST_BLOCK Srb, IN ULONG Bytes)
{
    PNVME_SRB_EXTENSION ext = (PNVME_SRB_EXTENSION)Srb->SrbExtension;

    return (BOOLEAN)(DevExt->TrimEnable && !DevExt->HpWriteThrough && !ext->HpReplayWrite &&
                     NvmeIsTrimPattern(DevExt, (PUCHAR)Srb->DataBuffer, Bytes));
}

static VOID NvmeBuildTrimPatternDsm(IN PHW_DEVICE_EXTENSION DevExt, IN PNVME_LUN Lun,
                                    IN ULONGLONG Lba, IN ULONG Blocks, IN UCHAR Page,
                                    IN OUT PNVME_COMMAND Cmd)
{
    PULONG range = (PULONG)GetPrpListPageVirtual(DevExt, Page);

    range[0] = 0;
    range[1] = Blocks << Lun->LbaShift;
    Lba <<= Lun->LbaShift;
    range[2] = (ULONG)Lba;
    range[3] = (ULONG)(Lba >> 32);
    Cmd->CDW0.Fields.Opcode = NVME_CMD_DSM;
    Cmd->CDW2 = 0;
    Cmd->CDW3 = 0;
    Cmd->MPTR = 0;
    Cmd->PRP1 = GetPrpListPagePhysical(DevExt, Page).QuadPart;
    Cmd->PRP2 = 0;
    Cmd->CDW10 = 0;  // one range
    Cmd->CDW11 = NVME_DSM_DEALLOCATE;
    Cmd->CDW12 = 0;
    Cmd->CDW13 = 0;
    Cmd->CDW14 = 0;
    Cmd->CDW15 = 0;
}

#ifdef NVMEWIN_W9X
static PHYSICAL_ADDRESS NvmePrpTranslate9x(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb,
                                           IN ULONG Offset, IN ULONG Want, IN OUT PULONG Length,
                                           IN OUT NvmePrpExtent9x *Extent)
{
    PHYSICAL_ADDRESS phys;

    phys.QuadPart = NvmePrpReuse9x(Extent, Offset, Want);
    if (phys.QuadPart != 0) {
        *Length = Want;
        return phys;
    }
    phys = ScsiPortGetPhysicalAddress(DevExt, Srb, (PUCHAR)Srb->DataBuffer + Offset, Length);
    Extent->Offset = Offset;
    Extent->Length = *Length;
    Extent->Address = phys.QuadPart;
    return phys;
}
#endif

//
// NvmePrpRun - TRUE when the Want bytes of the buffer from data offset
// Offset are one physical run that starts at Phys, Len of them the run
// ScsiPort reported there: what one PRP entry describes. A run ScsiPort
// reports in pieces counts when each piece continues the last. Every entry
// after the first must also start a page (PageStart).
//
#ifdef NVMEWIN_W9X
static BOOLEAN NvmePrpRun(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb, IN ULONG Offset,
                          IN PHYSICAL_ADDRESS Phys, IN ULONG Len, IN ULONG Want, IN BOOLEAN PageStart,
                          IN OUT NvmePrpExtent9x *Extent)
#else
static BOOLEAN NvmePrpRun(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb, IN ULONG Offset,
                          IN PHYSICAL_ADDRESS Phys, IN ULONG Len, IN ULONG Want, IN BOOLEAN PageStart)
#endif
{
    PHYSICAL_ADDRESS next;
    ULONG more;

    if (PageStart && (Phys.QuadPart & NVME_PAGE_MASK) != 0) {
        return FALSE;
    }
#ifdef NVMEWIN_W9X
    if (Len == 0 || Want == 0 || Want - 1 > ~0ULL - (ULONGLONG)Phys.QuadPart) {
        return FALSE;
    }
#endif
    while (Len < Want) {
        more = Want - Len;
#ifdef NVMEWIN_W9X
        next = NvmePrpTranslate9x(DevExt, Srb, Offset + Len, more, &more, Extent);
        if (next.QuadPart == 0 || more == 0 || (ULONGLONG)next.QuadPart != (ULONGLONG)Phys.QuadPart + Len) {
            return FALSE;
        }
        // Keep the full last extent in the cache and cap only this span.
        if (more >= Want - Len) return TRUE;
#else
        next = ScsiPortGetPhysicalAddress(DevExt, Srb, (PUCHAR)Srb->DataBuffer + Offset + Len, &more);
        if (next.QuadPart == 0 || more == 0 || next.QuadPart != Phys.QuadPart + Len) {
            return FALSE;
        }
#endif
        Len += more;
    }
    return TRUE;
}

#ifdef NVMEWIN_W9X
//
// NvmeLinearMatches9x - TRUE when the buffer's linear addresses, DataBuffer
// on, are the memory ScsiPort's physical runs describe, byte for byte: only
// then can the bounce buffer copy DataBuffer as one linear buffer. Not so
// for a request with a logical scatter/gather list, whose DataBuffer is its
// first piece alone, nor for a page that is not present. Walked a step at a
// time, each step ending where ScsiPort's run or the linear page ends, so
// that both are contiguous within it and equal at its start means equal
// throughout.
//
static BOOLEAN NvmeLinearMatches9x(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb,
                                     IN ULONG total)
{
    ULONG off = 0;
    ULONG run, step, lin, pte;
    PHYSICAL_ADDRESS pa;

    while (off < total) {
        lin = (ULONG)(ULONG_PTR)Srb->DataBuffer + off;
        run = total - off;
        pa = ScsiPortGetPhysicalAddress(DevExt, Srb, (PUCHAR)Srb->DataBuffer + off, &run);
        if (pa.QuadPart == 0 || run == 0) {
            return FALSE;
        }
        pte = 0;
        if (NvmeCopyPageTable(lin >> NVMEWIN_X86_PAGE_SHIFT, 1, &pte, 0) == 0 || (pte & NVMEWIN_X86_PTE_PRESENT) == 0) {
            return FALSE;
        }
        if ((ULONGLONG)((pte & ~NVMEWIN_X86_PAGE_MASK) | (lin & NVMEWIN_X86_PAGE_MASK)) != (ULONGLONG)pa.QuadPart) {
            return FALSE;
        }
        step = (NVMEWIN_X86_PAGE_MASK + 1) - (lin & NVMEWIN_X86_PAGE_MASK);
        if (step > run) {
            step = run;
        }
        if (step > total - off) {
            step = total - off;
        }
        off += step;
    }
    return TRUE;
}

//
// NvmeBounce9x - The data through the bounce buffer: for a buffer that is
// not dword aligned (a PRP entry takes dword-aligned addresses only, NVMe
// 1.4, 4.3, and SCSIPORT.PDR does not keep to the AlignmentMask), or whose
// physical runs change inside a page. Only where the buffer fits (128 KB)
// and is the linear memory ScsiPort describes (NvmeLinearMatches9x); any
// other such request fails, since no PRP list can describe it. One such
// request at a time; another one waits (busy, retried).
//
static int NvmeBounce9x(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb, IN PNVME_COMMAND Cmd,
                        IN PNVME_LUN Lun, IN BOOLEAN IsWrite)
{
    PNVME_SRB_EXTENSION srbExt = (PNVME_SRB_EXTENSION)Srb->SrbExtension;
    ULONG pages = (Srb->DataTransferLength + NVME_PAGE_SIZE - 1) >> NVME_PAGE_SHIFT;

    if (DevExt->XBounce == NULL || Srb->DataTransferLength > (NVMEWIN_XBOUNCE_PAGES << NVME_PAGE_SHIFT)) {
        DevExt->RejectedRequests++;
        Lun->NonTaggedInFlight = NULL;
        NvmeFreeSrbPages(DevExt, srbExt);
        ScsiError(DevExt, Srb, SRB_STATUS_INVALID_REQUEST);
        return -1;
    }
    if (DevExt->XBounceSrb != NULL) {
        Lun->NonTaggedInFlight = NULL;
        return 0;
    }
    if (!NvmeLinearMatches9x(DevExt, Srb, Srb->DataTransferLength)) {
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: buffer %p (%u bytes) is not the linear memory of its runs - refused\n",
                       Srb->DataBuffer, Srb->DataTransferLength);
#endif
        DevExt->RejectedRequests++;
        Lun->NonTaggedInFlight = NULL;
        NvmeFreeSrbPages(DevExt, srbExt);
        ScsiError(DevExt, Srb, SRB_STATUS_INVALID_REQUEST);
        return -1;
    }
    DevExt->XBounceSrb = Srb;
    srbExt->Bounced = 1;
    if (IsWrite) {
        memcpy(DevExt->XBounce, Srb->DataBuffer, Srb->DataTransferLength);
    }
    Cmd->PRP1 = DevExt->XBouncePage[0];
    if (pages <= 1) {
        Cmd->PRP2 = 0;
    } else if (pages == 2) {
        Cmd->PRP2 = DevExt->XBouncePage[1];
    } else {
        Cmd->PRP2 = DevExt->XBounceListPhys;
    }
    return 1;
}
#endif

//
// NvmePrpMisfit - Fail a buffer that the NT PRP builder cannot describe
//
#ifndef NVMEWIN_W9X
static int NvmePrpMisfit(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb, IN PNVME_COMMAND Cmd,
                         IN PNVME_LUN Lun, IN BOOLEAN IsWrite)
{
    (void)Cmd;
    (void)IsWrite;
#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: buffer %p (%u bytes): physical runs a PRP list cannot describe - refused\n",
                   Srb->DataBuffer, Srb->DataTransferLength);
#endif
    DevExt->RejectedRequests++;
    Lun->NonTaggedInFlight = NULL;
    ScsiError(DevExt, Srb, SRB_STATUS_INVALID_REQUEST);
    return -1;
}
#endif

#ifdef NVMEWIN_W9X
// Map a slice using the original SRB and an absolute byte offset.  ScsiPort
// can return an extent beyond the slice, but the PRP walk stops at Bytes.
static int NvmeMapReadWrite9x(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb,
                            IN ULONG Offset, IN ULONG Bytes, OUT PNVME_COMMAND Cmd,
                            OUT PUCHAR Page)
{
    NvmePrpExtent9x extent = {0, 0, 0};
    PHYSICAL_ADDRESS phys;
    ULONG length = Bytes, span, remaining, index;
    PULONGLONG entries;
    BOOLEAN list;

    if (((ULONG_PTR)Srb->DataBuffer & 3) != 0) return -2; // bounce
    phys = NvmePrpTranslate9x(DevExt, Srb, Offset, Bytes, &length, &extent);
    if (phys.QuadPart == 0) return -1; // unmapped
    if ((phys.QuadPart & 3) != 0) return -2;
    span = NVME_PAGE_SIZE - (ULONG)(phys.QuadPart & NVME_PAGE_MASK);
    if (span > Bytes) span = Bytes;
    if (!NvmePrpRun(DevExt, Srb, Offset, phys, length, span, FALSE, &extent)) return -2;

    Cmd->PRP1 = phys.QuadPart;
    Cmd->PRP2 = 0;
    Offset += span;
    remaining = Bytes - span;
    if (remaining == 0) return 1;

    list = (BOOLEAN)(remaining > NVME_PAGE_SIZE);
    if (!NvmePrpListFits9x(remaining, NVME_PAGE_SIZE)) return -2;
    entries = &Cmd->PRP2;
    if (list) {
        *Page = AllocatePrpListPage(DevExt);
        if (*Page == 0xFF) return 0;
        entries = (PULONGLONG)GetPrpListPageVirtual(DevExt, *Page);
        Cmd->PRP2 = GetPrpListPagePhysical(DevExt, *Page).QuadPart;
    }

    for (index = 0; remaining != 0; index++) {
        span = remaining < NVME_PAGE_SIZE ? remaining : NVME_PAGE_SIZE;
        length = remaining;
        phys = NvmePrpTranslate9x(DevExt, Srb, Offset, span, &length, &extent);
        if (phys.QuadPart == 0) return -1;
        if (!NvmePrpRun(DevExt, Srb, Offset, phys, length, span, TRUE, &extent)) return -2;
        entries[index] = phys.QuadPart;
        Offset += span;
        remaining -= span;
    }
    return 1;
}

ULONG NvmePortTransferLimit9x(IN PHW_DEVICE_EXTENSION DevExt)
{
    ULONG childBytes = DevExt->MaxTransferSizeBytes;
    ULONG i;
    BOOLEAN metadata = FALSE;

    if (DevExt->TransferReported) return DevExt->PortTransferBytes;
    if (!DevExt->SplitEnabled) return NvmeSplitPortLimit9x(0, DevExt->MaxTransferSizeBytes, 1);
    for (i = 0; i < DevExt->LunCount; i++) {
        PNVME_LUN lun = &DevExt->Luns[i];
        ULONG aligned = (DevExt->MaxTransferSizeBytes >> lun->BlockShift) << lun->BlockShift;

        if (aligned < childBytes) childBytes = aligned;
        if (lun->MetaSize != 0) metadata = TRUE;
    }
    return NvmeSplitPortLimit9x(1, childBytes, NvmeSplitBatchChildren9x(DevExt, metadata));
}

static VOID NvmeBuildSplitChild9x(IN PHW_DEVICE_EXTENSION DevExt, IN PNVME_SPLIT_CHILD9X Child,
                                IN ULONGLONG Lba, IN BOOLEAN IsWrite, IN BOOLEAN Fua,
                                OUT PNVME_COMMAND Cmd)
{
    PNVME_LUN lun = &DevExt->Luns[NVME_LUN_INDEX(Child->Srb)];
    ULONG blocks = (Child->Bytes >> lun->BlockShift) << lun->LbaShift;

    Lba = (Lba + (Child->Offset >> lun->BlockShift)) << lun->LbaShift;
    memset(Cmd, 0, sizeof(*Cmd));
    Cmd->CDW0.Fields.Opcode = IsWrite ? NVME_CMD_WRITE : NVME_CMD_READ;
    Cmd->CDW0.Fields.Flags = NVME_CMD_PRP;
    Cmd->CDW0.Fields.CommandId = (USHORT)(NVME_SPLIT_CID_BASE | (Child - DevExt->SplitChildren));
    Cmd->NSID = lun->NamespaceId;
    Cmd->CDW10 = (ULONG)Lba;
    Cmd->CDW11 = (ULONG)(Lba >> 32);
    Cmd->CDW12 = (blocks - 1) | (lun->PiAct ? NVME_RW_PRACT : 0);
    if (Fua || (IsWrite && DevExt->HpWriteThrough && DevExt->VwcPresent)) Cmd->CDW12 |= NVME_RW_FUA;
}

static BOOLEAN NvmeSplitMetadata9x(IN PHW_DEVICE_EXTENSION DevExt, IN PNVME_SPLIT_CHILD9X Child,
                                   IN OUT PNVME_COMMAND Cmd)
{
    PNVME_LUN lun = &DevExt->Luns[NVME_LUN_INDEX(Child->Srb)];
    ULONG bytes = ((Cmd->CDW12 & 0xFFFF) + 1) * lun->MetaSize;

    if (bytes == 0) return TRUE;
    if (bytes > NVME_PAGE_SIZE) return FALSE;
    Child->MetaPage = AllocatePrpListPage(DevExt);
    if (Child->MetaPage == 0xFF) return FALSE;
    if (Cmd->CDW0.Fields.Opcode == NVME_CMD_WRITE)
        memset(GetPrpListPageVirtual(DevExt, Child->MetaPage), 0, bytes);
    Cmd->MPTR = GetPrpListPagePhysical(DevExt, Child->MetaPage).QuadPart;
    return TRUE;
}

// Each uncached staging page has its own physical address on 9x.
static int NvmeMapSplitBuffer9x(IN PHW_DEVICE_EXTENSION DevExt, IN OUT PNVME_SPLIT_CHILD9X Child,
                              IN OUT PNVME_COMMAND Cmd)
{
    ULONG offset = Child->Offset, remaining = Child->Bytes;
    ULONG span = NVME_PAGE_SIZE - (offset & NVME_PAGE_MASK);
    PULONGLONG entry = &Cmd->PRP1;
    PHYSICAL_ADDRESS phys;
    ULONG length;

    while (remaining != 0) {
        if (span > remaining) span = remaining;
        length = span;
        phys = ScsiPortGetPhysicalAddress(DevExt, NULL, DevExt->SplitBuffer + offset, &length);
        if (length < span || phys.QuadPart == 0 ||
            (phys.QuadPart & NVME_PAGE_MASK) != (offset & NVME_PAGE_MASK)) return -1;
        *entry = phys.QuadPart;
        remaining -= span;
        offset += span;
        span = NVME_PAGE_SIZE;
        if (entry == &Cmd->PRP1) {
            entry = &Cmd->PRP2;
            if (remaining > NVME_PAGE_SIZE) {
                Child->PrpPage = AllocatePrpListPage(DevExt);
                if (Child->PrpPage == 0xFF) return 0;
                entry = (PULONGLONG)GetPrpListPageVirtual(DevExt, Child->PrpPage);
                Cmd->PRP2 = GetPrpListPagePhysical(DevExt, Child->PrpPage).QuadPart;
            }
        } else {
            entry++;
        }
    }
    return 1;
}

static VOID NvmeStageSplit9x(IN PNVME_QUEUE Queue, IN OUT PULONG Tail, IN PNVME_COMMAND Cmd)
{
    memcpy((PUCHAR)Queue->SubmissionQueue + *Tail * NVME_SQ_ENTRY_SIZE, Cmd, sizeof(*Cmd));
    *Tail = (*Tail + 1) & Queue->QueueSizeMask;
}

static VOID NvmeRingSplit9x(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Tail,
                          IN ULONG Entries, IN ULONG Children)
{
    PNVME_QUEUE queue = &DevExt->IoQueue;

    queue->SubmissionQueueTail = Tail;
    queue->Outstanding += Entries;
    DevExt->CurrentQueueDepth += Entries;
    if (DevExt->CurrentQueueDepth > DevExt->MaxQueueDepthReached)
        DevExt->MaxQueueDepthReached = DevExt->CurrentQueueDepth;
    while (Children-- != 0) NvmeDiagIncrement9x(&DevExt->SplitStats.SplitChildrenIssued);
    NvmeRingDoorbell(DevExt, queue->QueueId, TRUE, (USHORT)Tail);
    NvmeArmWatchdog(DevExt);
}

static VOID NvmeStageBounce9x(IN PHW_DEVICE_EXTENSION DevExt, IN OUT PNVME_SPLIT_CHILD9X Child,
                            IN OUT PULONG Tail)
{
    PSCSI_REQUEST_BLOCK srb = Child->Srb;
    PNVME_SRB_EXTENSION ext = (PNVME_SRB_EXTENSION)srb->SrbExtension;
    ULONG pages = (Child->Bytes + NVME_PAGE_MASK) >> NVME_PAGE_SHIFT;
    ULONGLONG lba;
    ULONG blocks;
    BOOLEAN write, fua;
    NVME_COMMAND cmd;

    ScsiGetLbaCount(srb, &lba, &blocks, &write, &fua);
    NvmeBuildSplitChild9x(DevExt, Child, lba, write, fua, &cmd);
    if (Child->MetaPage != 0xFF) {
        if (write) memset(GetPrpListPageVirtual(DevExt, Child->MetaPage), 0, NVME_PAGE_SIZE);
        cmd.MPTR = GetPrpListPagePhysical(DevExt, Child->MetaPage).QuadPart;
    }
    if (write) memcpy(DevExt->XBounce, (PUCHAR)srb->DataBuffer + Child->Offset, Child->Bytes);
    cmd.PRP1 = DevExt->XBouncePage[0];
    if (pages == 2) cmd.PRP2 = DevExt->XBouncePage[1];
    if (pages > 2) cmd.PRP2 = DevExt->XBounceListPhys;
    ext->SplitNextOffset += Child->Bytes;
    NvmeStageSplit9x(&DevExt->IoQueue, Tail, &cmd);
}

BOOLEAN NvmeSubmitBounceChild9x(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb,
                               IN PNVME_SPLIT_CHILD9X Child)
{
    PNVME_SRB_EXTENSION ext = (PNVME_SRB_EXTENSION)Srb->SrbExtension;
    PNVME_QUEUE queue = &DevExt->IoQueue;
    ULONG tail = queue->SubmissionQueueTail;

    if (((tail + 1) & queue->QueueSizeMask) == queue->SubmissionQueueHead) return FALSE;
    Child->Offset = ext->SplitNextOffset;
    Child->Bytes = NvmeSplitChildLength9x(ext->SplitBytes - Child->Offset, ext->SplitChildBytes);
    NvmeStageBounce9x(DevExt, Child, &tail);
    // The bounce child stays outstanding across all of its slices.
    NvmeRingSplit9x(DevExt, tail, 1, 1);
    return TRUE;
}

VOID NvmeSubmitSplitAfterFlush9x(IN PHW_DEVICE_EXTENSION DevExt)
{
    PNVME_QUEUE queue = &DevExt->IoQueue;
    ULONG tail = (queue->SubmissionQueueTail + 1) & queue->QueueSizeMask;

    // The child was staged in the next SQ slot before ringing for the flush.
    NvmeRingSplit9x(DevExt, tail, 1, 1);
}

// Drop the SRB references without freeing the old DMA storage. If the
// controller is unreachable, the adapter stays offline until disable can
// be confirmed. Setup then reclaims the old pool as a whole.
VOID NvmeRetireSplit9x(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb)
{
    PNVME_SRB_EXTENSION ext = (PNVME_SRB_EXTENSION)Srb->SrbExtension;

    if (DevExt->SplitActiveSrb != Srb) return;
    memset(DevExt->SplitChildren, 0, sizeof(DevExt->SplitChildren));
    DevExt->SplitActiveSrb = NULL;
    if (DevExt->XBounceSrb == Srb) DevExt->XBounceSrb = NULL;
    if (DevExt->Luns[NVME_LUN_INDEX(Srb)].NonTaggedInFlight == Srb)
        DevExt->Luns[NVME_LUN_INDEX(Srb)].NonTaggedInFlight = NULL;
    ext->SplitOutstanding = 0;
}

int NvmeSubmitSplit9x(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb,
                     IN ULONGLONG Lba, IN ULONG Blocks, IN BOOLEAN IsWrite, IN BOOLEAN Fua,
                     IN BOOLEAN Ordered)
{
    PNVME_SRB_EXTENSION ext = (PNVME_SRB_EXTENSION)Srb->SrbExtension;
    PNVME_LUN lun = &DevExt->Luns[NVME_LUN_INDEX(Srb)];
    PNVME_QUEUE queue = &DevExt->IoQueue;
    PNVME_SPLIT_CHILD9X child;
    NVME_COMMAND cmd;
    ULONG bytes = Blocks << lun->BlockShift;
    ULONG chunk = (DevExt->MaxTransferSizeBytes >> lun->BlockShift) << lun->BlockShift;
    ULONG count, i, offset, tail, staged;
    ULONG room = (queue->SubmissionQueueHead - queue->SubmissionQueueTail - 1) & queue->QueueSizeMask;
    BOOLEAN deferChild = (BOOLEAN)(Ordered && queue->QueueSize == 2);
    ULONG flushSlots = Ordered && !deferChild ? 1 : 0;
    BOOLEAN pattern, deallocate;
    int rc;

    if (chunk == 0) return -1;
    if (DevExt->SplitActiveSrb != NULL || (lun->NonTaggedInFlight != NULL && lun->NonTaggedInFlight != Srb))
        return 0;
    if (room == 0 || (deferChild && DevExt->CurrentQueueDepth != 0)) return 0;

    // ScsiPort owns the caller's buffer. It can be released on timeout
    // because the controller only sees driver-owned staging and pool pages.
    if (!NvmeLinearMatches9x(DevExt, Srb, bytes)) return -1;
    pattern = (BOOLEAN)(IsWrite && NvmeWriteIsTrimPattern(DevExt, Srb, bytes));
    deallocate = (BOOLEAN)(pattern && (DevExt->Oncs & NVME_ONCS_DSM));

    tail = (queue->SubmissionQueueTail + Ordered) & queue->QueueSizeMask;
    count = deallocate ? 1 : NvmeSplitChildCount9x(bytes, chunk);
    if (deallocate) {
        if (room < 1 + flushSlots) return 0;
        child = &DevExt->SplitChildren[0];
        child->PrpPage = AllocatePrpListPage(DevExt);
        if (child->PrpPage == 0xFF) return 0;
        child->Srb = Srb;
        child->Offset = 0;
        child->Bytes = bytes;
        child->MetaPage = 0xFF;
        memset(&cmd, 0, sizeof(cmd));
        cmd.CDW0.Fields.CommandId = NVME_SPLIT_CID_BASE;
        cmd.NSID = lun->NamespaceId;
        NvmeBuildTrimPatternDsm(DevExt, lun, Lba, Blocks, child->PrpPage, &cmd);
        NvmeStageSplit9x(queue, &tail, &cmd);
        NvmeAddBytes(DevExt->TrimmedBytes, bytes);
    } else if (DevExt->SplitBuffer != NULL &&
               (DevExt->XBounce == NULL || count == 1 ||
                count <= NvmeSplitBatchChildren9x(DevExt, (BOOLEAN)(lun->MetaSize != 0)))) {
        // Publish the entire batch only after the staging pages are mapped.
        if (count + flushSlots > room || count > NVME_MAX_QUEUE_SIZE) return 0;
        offset = 0;
        for (i = 0; i < count; i++) {
            child = &DevExt->SplitChildren[i];
            child->Srb = Srb;
            child->Offset = offset;
            child->Bytes = NvmeSplitChildLength9x(bytes - offset, chunk);
            child->PrpPage = child->MetaPage = 0xFF;
            NvmeBuildSplitChild9x(DevExt, child, Lba, IsWrite, Fua, &cmd);
            rc = NvmeMapSplitBuffer9x(DevExt, child, &cmd);
            if (rc > 0 && !NvmeSplitMetadata9x(DevExt, child, &cmd)) rc = 0;
            if (rc <= 0) {
                for (i++; i != 0; i--) {
                    child = &DevExt->SplitChildren[i - 1];
                    FreePrpListPage(DevExt, child->PrpPage);
                    FreePrpListPage(DevExt, child->MetaPage);
                    child->Srb = NULL;
                }
                return rc;
            }
            NvmeStageSplit9x(queue, &tail, &cmd);
            offset += child->Bytes;
        }
        if (IsWrite) memcpy(DevExt->SplitBuffer, Srb->DataBuffer, bytes);
    } else {
        // The smaller bounce buffer may also be in use by legacy I/O.
        // Drain prior requests before reserving it for this parent.
        if (DevExt->CurrentQueueDepth != 0 || DevExt->XBounceSrb != NULL || room < 1 + flushSlots)
            return 0;
        if (chunk > (NVMEWIN_XBOUNCE_PAGES << NVME_PAGE_SHIFT))
            chunk = NVMEWIN_XBOUNCE_PAGES << NVME_PAGE_SHIFT;
        child = &DevExt->SplitChildren[0];
        child->Srb = Srb;
        child->PrpPage = child->MetaPage = 0xFF;
        child->Offset = 0;
        child->Bytes = NvmeSplitChildLength9x(bytes, chunk);
        NvmeBuildSplitChild9x(DevExt, child, Lba, IsWrite, Fua, &cmd);
        if (!NvmeSplitMetadata9x(DevExt, child, &cmd)) {
            child->Srb = NULL;
            return 0;
        }
        DevExt->XBounceSrb = Srb;
        ext->SplitNextOffset = 0;
        NvmeStageBounce9x(DevExt, child, &tail);
        count = NvmeSplitChildCount9x(bytes, chunk);
    }
    if (pattern && !deallocate) NvmeAddBytes(DevExt->TrimWrittenBytes, bytes);
    staged = DevExt->XBounceSrb == Srb ? 1 : count;
    if (Ordered) {
        ULONG flushTail = queue->SubmissionQueueTail;
        memset(&cmd, 0, sizeof(cmd));
        cmd.CDW0.Fields.Opcode = NVME_CMD_FLUSH;
        cmd.CDW0.Fields.CommandId = NVME_SPLIT_FLUSH_CID;
        cmd.NSID = lun->NamespaceId;
        NvmeStageSplit9x(queue, &flushTail, &cmd);
        if (deferChild) tail = flushTail;
    }
    DevExt->SplitActiveSrb = Srb;
    ext->SplitBytes = bytes;
    ext->SplitChildBytes = chunk;
    ext->SplitChildCount = (USHORT)count;
    // A batched flush can complete after the children.
    ext->SplitOutstanding = (USHORT)(staged + flushSlots);
    ext->SplitFirstError = NVME_SC_SUCCESS;
    ext->SplitRead = (BOOLEAN)!IsWrite;
    if (ext->SplitChildCount > 1 && !ext->SplitCounted) {
        NvmeDiagIncrement9x(&DevExt->SplitStats.SplitSrbs);
        ext->SplitCounted = TRUE;
    }
    if (DevExt->HotPlug) {
        ext->HpOpcode = deallocate ? NVME_CMD_DSM : (IsWrite ? NVME_CMD_WRITE : NVME_CMD_READ);
        ext->HpMutates = IsWrite;
        ext->HpFirstLba = Lba << lun->LbaShift;
        ext->HpLastLba = ext->HpFirstLba + (((ULONGLONG)Blocks << lun->LbaShift) - 1);
        ext->HpDsmRanges = deallocate ? 1 : 0;
        if (IsWrite && !deallocate) NvmeTrackWrite(DevExt, Srb);
    }
    DevExt->TotalRequests++;
    if (IsWrite) {
        DevExt->TotalWrites++;
        DevExt->TotalBytesWritten += bytes;
        if (bytes > DevExt->MaxWriteSize) DevExt->MaxWriteSize = bytes;
    } else {
        DevExt->TotalReads++;
        DevExt->TotalBytesRead += bytes;
        if (bytes > DevExt->MaxReadSize) DevExt->MaxReadSize = bytes;
    }
    NvmeRingSplit9x(DevExt, tail, staged + flushSlots, deferChild ? 0 : staged);
    return 1;
}
#endif

int NvmeBuildReadWriteCommand(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb, IN PNVME_COMMAND Cmd, IN USHORT CommandId)
{
    PNVME_LUN lun = &DevExt->Luns[NVME_LUN_INDEX(Srb)];
    ULONGLONG lba = 0;
    ULONG numBlocks = 0;
    BOOLEAN isWrite = FALSE;
    BOOLEAN fua = FALSE;
#ifdef NVMEWIN_W9X
    int mapped;
#else
    PHYSICAL_ADDRESS physAddr;
    PHYSICAL_ADDRESS physAddr2;
    ULONG length;
    ULONG offsetInPage;
    ULONG firstPageBytes;
    PVOID currentPageVirtual;
    ULONG remainingBytes;
    ULONG runLeft = 0;           // bytes of the current physical run left at currentOffset
#ifdef NVME_PRP_MM_LOOKUP
    BOOLEAN mmLookup = FALSE;
    BOOLEAN retryPrpList = FALSE;
#endif
    PHYSICAL_ADDRESS runPhys;
    ULONG currentOffset;
    UCHAR prpListPage;
    PULONGLONG prpList;
    PHYSICAL_ADDRESS prpListPhys;
    ULONG prpIndex;
    ULONG numPrpEntries;
#endif
    PNVME_SRB_EXTENSION srbExt;

    // Initialize SRB extension
    srbExt = (PNVME_SRB_EXTENSION)Srb->SrbExtension;
    srbExt->PrpListPage = 0xFF;  // No PRP list initially
    srbExt->Bounced = 0;

    ScsiGetLbaCount(Srb, &lba, &numBlocks, &isWrite, &fua);
    // A successful write may have to survive a controller reset before the
    // filesystem sends its next flush. Keep acknowledged data on media.
    if (isWrite && DevExt->HpWriteThrough && DevExt->VwcPresent) {
        fua = TRUE;
    }

    // validate against buffer size
    if (numBlocks > (Srb->DataTransferLength >> lun->BlockShift)) {
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: Transfer size in blocks %u exceeds buffer size %u - rejecting\n",
                       numBlocks, Srb->DataTransferLength);
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: Transfer size in blocks %u exceeds buffer size %u - rejecting\n",
                       numBlocks, Srb->DataTransferLength);
#endif
        DevExt->RejectedRequests++;
        lun->NonTaggedInFlight = NULL;
        ScsiError(DevExt, Srb, SRB_STATUS_INVALID_REQUEST);
        return -1;
    }
    // Validate transfer size against MDTS
    if (numBlocks > (DevExt->MaxTransferSizeBytes >> lun->BlockShift)) {
#ifdef NVMEWIN_W9X
        NvmeDiagRejected9x(&DevExt->SrbSizes);
#endif
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: Transfer size in blocks %u exceeds MDTS limit %u - rejecting\n",
                       numBlocks, DevExt->MaxTransferSizeBytes);
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: Transfer size in blocks %u exceeds MDTS limit %u - rejecting\n",
                       numBlocks, DevExt->MaxTransferSizeBytes);
#endif
        DevExt->RejectedRequests++;
        lun->NonTaggedInFlight = NULL;
        ScsiError(DevExt, Srb, SRB_STATUS_INVALID_REQUEST);
        return -1;
    }

    // Build NVMe command
    if (isWrite) {
        Cmd->CDW0.Fields.Opcode = NVME_CMD_WRITE;
    } else {
        Cmd->CDW0.Fields.Opcode = NVME_CMD_READ;
    }
    Cmd->CDW0.Fields.Flags = NVME_CMD_PRP;
    Cmd->CDW0.Fields.CommandId = CommandId;

    Cmd->NSID = lun->NamespaceId;

    // Track I/O statistics
    DevExt->TotalRequests++;
    if (isWrite) {
        DevExt->TotalWrites++;
        DevExt->TotalBytesWritten += Srb->DataTransferLength;
        if (Srb->DataTransferLength > DevExt->MaxWriteSize) {
            DevExt->MaxWriteSize = Srb->DataTransferLength;
        }
    } else {
        DevExt->TotalReads++;
        DevExt->TotalBytesRead += Srb->DataTransferLength;
        if (Srb->DataTransferLength > DevExt->MaxReadSize) {
            DevExt->MaxReadSize = Srb->DataTransferLength;
        }
    }
#if NVMEWIN_DBG_STATS
    // Print statistics every 10000 requests
    // Note: QDepth tracking removed (always 0) since we no longer store SRBs
    if ((DevExt->TotalRequests % 10000) == 0) {
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: Stats - Reqs=%u R=%u W=%u BytesR=%I64u BytesW=%I64u MaxR=%u MaxW=%u PRP=%u/%u Rejected=%u\n",
                       DevExt->TotalRequests,
                       DevExt->TotalReads,
                       DevExt->TotalWrites,
                       DevExt->TotalBytesRead,
                       DevExt->TotalBytesWritten,
                       DevExt->MaxReadSize,
                       DevExt->MaxWriteSize,
                       DevExt->CurrentPrpListPagesUsed,
                       DevExt->MaxPrpListPagesUsed,
                       DevExt->RejectedRequests);
    }
#endif

    // TRIM mode: a write whose data is the pattern, repeated, over its whole
    // length becomes a Dataset Management deallocate of its blocks. The
    // range goes in a PRP list page; the caller's buffer is not touched.
    // Without DSM the write goes to the medium and is counted.
    if (isWrite && NvmeWriteIsTrimPattern(DevExt, Srb, numBlocks << lun->BlockShift)) {
        if (DevExt->Oncs & NVME_ONCS_DSM) {
            UCHAR page = AllocatePrpListPage(DevExt);

            if (page == 0xFF) {
                lun->NonTaggedInFlight = NULL;
                return 0;               // busy: retried
            }
            srbExt->PrpListPage = page;
            NvmeBuildTrimPatternDsm(DevExt, lun, lba, numBlocks, page, Cmd);
            NvmeAddBytes(DevExt->TrimmedBytes, numBlocks << lun->BlockShift);
            return 1;
        }
        NvmeAddBytes(DevExt->TrimWrittenBytes, numBlocks << lun->BlockShift);
    }

    // Normal read/write: Set LBA and number of blocks
    // In namespace blocks (4K=1: eight per SCSI block)
    lba <<= lun->LbaShift;
    numBlocks <<= lun->LbaShift;
    Cmd->CDW10 = (ULONG)(lba & 0xFFFFFFFF);
    Cmd->CDW11 = (ULONG)(lba >> 32);
    Cmd->CDW12 = ((numBlocks > 0) ? (numBlocks - 1) : 0) | (fua ? NVME_RW_FUA : 0);
    Cmd->CDW13 = 0;
    Cmd->CDW14 = 0;
    Cmd->CDW15 = 0;
    if (lun->PiAct) {
        Cmd->CDW12 |= NVME_RW_PRACT;
    }
    if (lun->MetaSize != 0) {
        // Metadata the system has no use for: zeros on write, dropped on read
        PNVME_SRB_EXTENSION ext = (PNVME_SRB_EXTENSION)Srb->SrbExtension;
        UCHAR metaPage;
        if (numBlocks * lun->MetaSize > NVME_PAGE_SIZE) {
            DevExt->RejectedRequests++;
            lun->NonTaggedInFlight = NULL;
            ScsiError(DevExt, Srb, SRB_STATUS_INVALID_REQUEST);
            return -1;
        }
        metaPage = AllocatePrpListPage(DevExt);
        if (metaPage == 0xFF) {
            lun->NonTaggedInFlight = NULL;
            return 0;
        }
        if (isWrite) {
            memset(GetPrpListPageVirtual(DevExt, metaPage), 0, numBlocks * lun->MetaSize);
        }
        ext->MetaPage = metaPage;
        Cmd->MPTR = GetPrpListPagePhysical(DevExt, metaPage).QuadPart;
    }

#ifdef NVMEWIN_W9X
    mapped = NvmeMapReadWrite9x(DevExt, Srb, 0, Srb->DataTransferLength,
                               Cmd, &srbExt->PrpListPage);
    if (mapped > 0) return mapped;
    FreePrpListPage(DevExt, srbExt->PrpListPage);
    srbExt->PrpListPage = 0xFF;
    if (mapped == -2) {
        return NvmeBounce9x(DevExt, Srb, Cmd, lun, isWrite);
    }
    if (mapped < 0) {
        NvmeFreeSrbPages(DevExt, srbExt);
        DevExt->RejectedRequests++;
        lun->NonTaggedInFlight = NULL;
        ScsiError(DevExt, Srb, SRB_STATUS_INVALID_REQUEST);
    }
    return mapped;
#else
    // Normal read/write path - build PRPs. Every PRP entry after the first
    // describes a page from its start, so the buffer's physical runs may
    // change only where its data crosses a page boundary (NvmePrpRun). A
    // buffer whose runs change inside a page (a scatter/gather list whose
    // pieces are not whole pages) goes to NvmePrpMisfit.
    // Get physical address of data buffer
    length = Srb->DataTransferLength;
    physAddr = ScsiPortGetPhysicalAddress(DevExt, Srb, Srb->DataBuffer, &length);
    if (physAddr.QuadPart == 0) {
        DevExt->RejectedRequests++;
        lun->NonTaggedInFlight = NULL;
        ScsiError(DevExt, Srb, SRB_STATUS_INVALID_REQUEST);
        return -1;
    }

#ifdef NVMEWIN_DBG_CMD
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeBuildReadWriteCommand - DataBuffer=%p TransferLen=%u PhysAddr=%08X%08X ReturnedLen=%u\n",
                   Srb->DataBuffer, Srb->DataTransferLength,
                   (ULONG)(physAddr.QuadPart >> 32), (ULONG)(physAddr.QuadPart & 0xFFFFFFFF),
                   length);
#endif
    // Set PRP1 to the start of the data
    Cmd->PRP1 = physAddr.QuadPart;

    // Calculate offset within the page
    offsetInPage = (ULONG)(physAddr.QuadPart & NVME_PAGE_MASK);

    // Calculate how many bytes fit in the first page
    firstPageBytes = NVME_PAGE_SIZE - offsetInPage;

    // The first page: one run to its end, or to the end of the transfer
    if (!NvmePrpRun(DevExt, Srb, 0, physAddr, length,
                    Srb->DataTransferLength < firstPageBytes ? Srb->DataTransferLength : firstPageBytes, FALSE)) {
        return NvmePrpMisfit(DevExt, Srb, Cmd, lun, isWrite);
    }

    // Determine if we need PRP2 or a PRP list
    if (Srb->DataTransferLength <= firstPageBytes) {
        // Transfer fits in one page
        Cmd->PRP2 = 0;
#ifdef NVMEWIN_DBG_CMD
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeBuildReadWriteCommand - Single page transfer, PRP2=0\n");
#endif
    } else if (Srb->DataTransferLength <= (firstPageBytes + NVME_PAGE_SIZE)) {
        // Transfer spans exactly 2 pages, use PRP2 directly
        currentPageVirtual = (PVOID)((PUCHAR)Srb->DataBuffer + firstPageBytes);
        length = Srb->DataTransferLength - firstPageBytes;
        physAddr2 = ScsiPortGetPhysicalAddress(DevExt, Srb, currentPageVirtual, &length);
        if (physAddr2.QuadPart == 0) {
            DevExt->RejectedRequests++;
            lun->NonTaggedInFlight = NULL;
            ScsiError(DevExt, Srb, SRB_STATUS_INVALID_REQUEST);
            return -1;
        }
        if (!NvmePrpRun(DevExt, Srb, firstPageBytes, physAddr2, length,
                        Srb->DataTransferLength - firstPageBytes, TRUE)) {
            return NvmePrpMisfit(DevExt, Srb, Cmd, lun, isWrite);
        }

#ifdef NVMEWIN_DBG_CMD
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeBuildReadWriteCommand - Two page transfer: PhysAddr2=%08X%08X\n",
                       (ULONG)(physAddr2.QuadPart >> 32), (ULONG)(physAddr2.QuadPart & 0xFFFFFFFF));
#endif
        Cmd->PRP2 = physAddr2.QuadPart;
    } else {
        // Transfer spans more than 2 pages, need PRP list
        prpListPage = AllocatePrpListPage(DevExt);
        if (prpListPage == 0xFF) {
            // No PRP list pages available - this shouldn't happen if we sized correctly
            ScsiDebugPrint(0, "RDC NVMe driver for Windows: No PRP list pages available %d/%d!\n", DevExt->CurrentPrpListPagesUsed, DevExt->SgListPages);
            Cmd->PRP2 = 0;
            DevExt->RejectedRequests++;
            lun->NonTaggedInFlight = NULL;
            return 0;
        }

        // Store PRP list page in SRB extension
        {
            PNVME_SRB_EXTENSION srbExt = (PNVME_SRB_EXTENSION)Srb->SrbExtension;
            srbExt->PrpListPage = prpListPage;
        }

        // Get virtual and physical addresses of PRP list
        prpList = (PULONGLONG)GetPrpListPageVirtual(DevExt, prpListPage);
        prpListPhys = GetPrpListPagePhysical(DevExt, prpListPage);

#ifdef NVME_PRP_MM_LOOKUP
    buildPrpList:
        runLeft = 0;
#endif
        // Build PRP list for remaining pages
        remainingBytes = Srb->DataTransferLength - firstPageBytes;
        currentOffset = firstPageBytes;
        prpIndex = 0;

        // ScsiPortGetPhysicalAddress walks ScsiPort's scatter/gather list
        // from its start on every call, so it is asked once per physical
        // run (the length it returns), not once per page: the pages inside
        // a run follow from its start.
        runPhys.QuadPart = 0;
        while (remainingBytes > 0 && prpIndex < 512) {
            ULONG want = remainingBytes < NVME_PAGE_SIZE ? remainingBytes : NVME_PAGE_SIZE;
            if (runLeft >= want) {
                physAddr2 = runPhys;
#ifdef NVME_PRP_MM_LOOKUP
            } else if (mmLookup) {
                physAddr2.QuadPart = (LONGLONG)MmGetPhysicalAddress((PUCHAR)Srb->DataBuffer + currentOffset);
                if (physAddr2.QuadPart == 0 || (physAddr2.QuadPart & NVME_PAGE_MASK) != 0) {
                    FreePrpListPage(DevExt, prpListPage);
                    srbExt->PrpListPage = 0xFF;
                    return NvmePrpMisfit(DevExt, Srb, Cmd, lun, isWrite);
                }
                runPhys = physAddr2;
                runLeft = want;
#endif
            } else {
                currentPageVirtual = (PVOID)((PUCHAR)Srb->DataBuffer + currentOffset);
                length = remainingBytes;
                physAddr2 = ScsiPortGetPhysicalAddress(DevExt, Srb, currentPageVirtual, &length);
                if (physAddr2.QuadPart == 0) {
                    FreePrpListPage(DevExt, prpListPage);
                    DevExt->RejectedRequests++;
                    lun->NonTaggedInFlight = NULL;
                    ScsiError(DevExt, Srb, SRB_STATUS_INVALID_REQUEST);
                    return -1;
                }
                if (!NvmePrpRun(DevExt, Srb, currentOffset, physAddr2, length, want, TRUE)) {
                    FreePrpListPage(DevExt, prpListPage);
                    srbExt->PrpListPage = 0xFF;
                    return NvmePrpMisfit(DevExt, Srb, Cmd, lun, isWrite);
                }
                runPhys = physAddr2;
                runLeft = length > want ? length : want;
#ifdef NVME_PRP_MM_LOOKUP
                // Assume DMA and physical addresses agree after checking the
                // first and last list pages. Skip this in dump mode.
                if (!retryPrpList && !DevExt->DumpMode && prpIndex == 0 &&
                    (ULONG_PTR)Srb->DataBuffer >= (ULONG_PTR)MmSystemRangeStart &&
                    (LONGLONG)MmGetPhysicalAddress((PUCHAR)Srb->DataBuffer + currentOffset) == physAddr2.QuadPart) {
                    mmLookup = TRUE;
                }
#endif
            }

            prpList[prpIndex] = physAddr2.QuadPart;
            prpIndex++;

            if (remainingBytes <= NVME_PAGE_SIZE) {
                break;
            }

            remainingBytes -= NVME_PAGE_SIZE;
            currentOffset += NVME_PAGE_SIZE;
            runPhys.QuadPart += NVME_PAGE_SIZE;
            runLeft = runLeft > NVME_PAGE_SIZE ? runLeft - NVME_PAGE_SIZE : 0;
        }

#ifdef NVME_PRP_MM_LOOKUP
        if (mmLookup) {
            length = remainingBytes;
            physAddr2 = ScsiPortGetPhysicalAddress(DevExt, Srb,
                (PUCHAR)Srb->DataBuffer + currentOffset, &length);
            if (physAddr2.QuadPart != prpList[prpIndex - 1]) {
                mmLookup = FALSE;
                retryPrpList = TRUE;
                goto buildPrpList;
            }
        }
#endif
        numPrpEntries = prpIndex;

#ifdef NVMEWIN_DBG_CMD
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeBuildReadWriteCommand - PRP list: page=%u entries=%u listPhys=%08X%08X\n",
                       prpListPage, numPrpEntries,
                       (ULONG)(prpListPhys.QuadPart >> 32), (ULONG)(prpListPhys.QuadPart & 0xFFFFFFFF));
#endif

        // Set PRP2 to point to the PRP list
        Cmd->PRP2 = prpListPhys.QuadPart;
    }

    // CDW10-15 already set above before TRIM check
    return 1;
#endif
}

//
// NvmeShutdownController - Perform clean shutdown of NVMe controller
// Deletes I/O queues, issues shutdown notification, and disables controller
// Robust version that handles partially initialized or unknown controller state
//
//
// NvmePowerDown - queued commands finished, then the shutdown notification
// (the controller writes its volatile cache back). Used for the power IOCTL
// and SRB_FUNCTION_SHUTDOWN; the next request sets the controller up again.
//
VOID NvmePowerDown(IN PHW_DEVICE_EXTENSION DevExt)
{
    ULONG wait = 0;

    NvmeFailHeldRequests(DevExt, SRB_STATUS_BUS_RESET);
    if (DevExt->Stopped) return;
    while (DevExt->CurrentQueueDepth != 0 && wait++ < 3000000) {
        if (NvmeReadReg32(DevExt, NVME_REG_CSTS) == 0xFFFFFFFF) break;
        NvmeProcessIoCompletion(DevExt);
        NvmeProcessAdminCompletion(DevExt);
        ScsiPortStallExecution(10);
    }
    if (NvmeShutdownController(DevExt)) {
        NvmeFailIssuedRequests(DevExt, SRB_STATUS_BUS_RESET);
    } else {
        NvmeBeginRecovery(DevExt);
    }
}

// Normal shutdown commits the controller's cache. Leave CC.EN alone if the
// link disappears again or the controller needs another recovery tick.
static BOOLEAN NvmePreserveCache(IN PHW_DEVICE_EXTENSION DevExt, IN BOOLEAN Recovery)
{
    ULONG csts = NvmeReadReg32(DevExt, NVME_REG_CSTS);
    ULONG cc = NvmeReadReg32(DevExt, NVME_REG_CC);
    ULONG timeout = 5000;

    if (csts == 0xFFFFFFFF || cc == 0xFFFFFFFF) return FALSE;
    if (!(cc & NVME_CC_ENABLE) || (csts & NVME_CSTS_CFS)) return TRUE;
    if ((cc & NVME_CC_SHN_MASK) != NVME_CC_SHN_NORMAL) {
        NvmeWriteReg32(DevExt, NVME_REG_CC, (cc & ~NVME_CC_SHN_MASK) | NVME_CC_SHN_NORMAL);
    }
    if (Recovery && DevExt->HpSettingUp && !DevExt->DumpMode && !DevExt->HpCacheWaiting) {
        DevExt->HpCacheStartedUsec = DevExt->HpRecoveryUsec;
        DevExt->HpCacheWaiting = TRUE;
    }
    for (;;) {
        csts = NvmeReadReg32(DevExt, NVME_REG_CSTS);
        if (csts == 0xFFFFFFFF) return FALSE;
        if ((csts & NVME_CSTS_SHST_MASK) == NVME_CSTS_SHST_COMPLETE) return TRUE;
        if (Recovery && DevExt->HpTimerSetup) {
            return (BOOLEAN)(DevExt->HpRecoveryUsec - DevExt->HpCacheStartedUsec >=
                             NVMEWIN_HOTPLUG_CACHE_USEC);
        }
        if (timeout-- == 0 || !NvmeSetupStall(DevExt, 1000)) return FALSE;
    }
}

BOOLEAN NvmeShutdownController(IN PHW_DEVICE_EXTENSION DevExt)
{
    if (DevExt->Replaced || (DevExt->HpOffline && !DevExt->HpRecovering)) return TRUE;
    if (!DevExt->Stopped && DevExt->HpIssued == NULL && !DevExt->AerLogInFlight) NvmeFullPower(DevExt);
    NvmeIntMask(DevExt, 0xFFFFFFFF);
    if (DevExt->HpPortStopped) DevExt->HpSetupUsec = NVMEWIN_PORT_SHUTDOWN_USEC;
    NvmePreserveCache(DevExt, FALSE);
    if (DevExt->HpPortStopped) DevExt->HpSetupUsec = NVMEWIN_HOTPLUG_SETUP_USEC;
    if (!NvmeSanitizeController(DevExt)) return FALSE;
    DevExt->InitComplete = FALSE;
    DevExt->Stopped = TRUE;
    DevExt->PowerState = 0;
    return TRUE;
}

//
// NvmeSanitizeController - Sanitize and disable the NVMe controller
// This function handles cleanup of any residual state from previous drivers/option ROMs
//
BOOLEAN NvmeSanitizeController(IN PHW_DEVICE_EXTENSION DevExt)
{
    ULONG cc, csts;
    int retryCount;

#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeSanitizeController called\n");
#endif

    //
    // NUCLEAR OPTION: Assume the NVMe option ROM or previous driver left the controller
    // in an unknown state, possibly with queues configured and interrupts firing.
    // We need to completely reset everything before we start.
    //

    // Step 1: MASK ALL INTERRUPTS IMMEDIATELY to stop any interrupt storm
    // This is critical - do this BEFORE reading any other registers or state
#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeSanitizeController - masking all interrupts\n");
#endif
    NvmeIntMask(DevExt, 0xFFFFFFFF);  // Mask all 32 interrupt vectors

    // Step 2: Check current controller state
    csts = NvmeReadReg32(DevExt, NVME_REG_CSTS);
    cc = NvmeReadReg32(DevExt, NVME_REG_CC);

    // All ones: the controller is gone (pulled, its link down); nothing
    // below can succeed, and the waits would take 30 s
    if (csts == 0xFFFFFFFF || cc == 0xFFFFFFFF) {
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeSanitizeController - registers read all ones, controller gone\n");
#endif
        return FALSE;
    }

#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeSanitizeController - controller state before reset: CC=%08X CSTS=%08X\n", cc, csts);
    if (csts & NVME_CSTS_RDY) {
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeSanitizeController - WARNING: Controller is READY (option ROM left it enabled!)\n");
    }
    if (csts & NVME_CSTS_CFS) {
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeSanitizeController - WARNING: Controller Fatal Status bit set!\n");
    }
#endif

    //
    // Step 3: Force controller disable, regardless of current state
    // Retry multiple times if needed - the option ROM may have left it in a weird state
    //
#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeSanitizeController - disabling controller\n");
#endif
    retryCount = 5; // Try up to 5 times with increasing aggression
    while (retryCount > 0) {
        // Clear CC.EN and CC.SHN (shutdown notification) bits
        cc = NvmeReadReg32(DevExt, NVME_REG_CC);
        if (cc == 0xFFFFFFFF) return FALSE;
        if (cc & (NVME_CC_ENABLE | NVME_CC_SHN_MASK)) {
            NvmeWriteReg32(DevExt, NVME_REG_CC, cc & ~(NVME_CC_ENABLE | NVME_CC_SHN_MASK));
        }

        // Wait for controller to become not ready
        if (NvmeWaitForReady(DevExt, FALSE)) {
#ifdef NVMEWIN_DBG
            ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeSanitizeController - controller disabled successfully\n");
#endif
            break; // Controller is disabled, proceed
        }

#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeSanitizeController - controller disable retry %d/5\n", 6 - retryCount);
#endif
        if (DevExt->HpSettingUp || NvmeReadReg32(DevExt, NVME_REG_CSTS) == 0xFFFFFFFF) {
            return FALSE;
        }
        retryCount--;

        // On the last retry, try writing 0 to CC entirely (nuclear option)
        if (retryCount == 1) {
#ifdef NVMEWIN_DBG
            ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeSanitizeController - trying nuclear option: writing 0 to CC\n");
#endif
            NvmeWriteReg32(DevExt, NVME_REG_CC, 0);
            if (NvmeWaitForReady(DevExt, FALSE)) {
                break;
            }
        }
    }

    // Step 4: Verify controller is disabled
    csts = NvmeReadReg32(DevExt, NVME_REG_CSTS);
    if ((csts & NVME_CSTS_RDY) ||
        (NvmeReadReg32(DevExt, NVME_REG_CC) & NVME_CC_ENABLE)) {
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeSanitizeController - FATAL: controller failed to disable after 5 retries, CSTS=%08X\n", csts);
#endif
        return FALSE;
    }

    // Step 5: Clear the admin queue registers, now that the controller is
    // disabled (NVMe 1.4, 3.1.5: the host does not change AQA, ASQ or ACQ
    // while CC.EN is 1); the disable has stopped every access to the old
    // queues
#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeSanitizeController - clearing admin queue registers\n");
#endif
    NvmeWriteReg32(DevExt, NVME_REG_AQA, 0);
    NvmeWriteReg64(DevExt, NVME_REG_ASQ, 0);
    NvmeWriteReg64(DevExt, NVME_REG_ACQ, 0);

#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeSanitizeController - controller is now disabled and clean\n");
#endif

    // CRITICAL: QEMU's nvme_ctrl_reset() clears INTMS register to 0 during controller disable!
    // This UNMASKS all interrupts, and if there's stale n->irq_status from the option ROM,
    // QEMU will immediately re-assert the interrupt line.
    // We MUST mask interrupts again after controller reset completes.
#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeSanitizeController - re-masking interrupts after controller reset (QEMU clears INTMS during reset)\n");
#endif
    NvmeIntMask(DevExt, 0xFFFFFFFF);

    return TRUE;
}

//
// NvmeAllocateQueues - Carve queues, PRP list pool and TRIM pattern out of the
// uncached extension. Done once; (re)initialization reuses them.
//
static BOOLEAN NvmeAllocateQueues(IN PHW_DEVICE_EXTENSION DevExt)
{
    USHORT queueSize = NVME_MAX_QUEUE_SIZE;
    PHYSICAL_ADDRESS trimPhys;
    PVOID trimVirt;

    if (DevExt->ResourcesAllocated) {
        return TRUE;
    }

    // Determine actual queue size - use minimum of our max and controller's max
    if (queueSize > DevExt->MaxQueueEntries) {
        queueSize = DevExt->MaxQueueEntries;
    }

    // Allocate all uncached memory in proper order to avoid alignment waste
    // 1. Admin SQ, 2. I/O SQ (4KB aligned)
    DevExt->AdminQueue.QueueSize = queueSize;
    DevExt->AdminQueue.QueueId = 0;
    DevExt->IoQueue.QueueSize = queueSize;
    DevExt->IoQueue.QueueId = 1;
    if (!AllocateUncachedMemory(DevExt, queueSize * NVME_SQ_ENTRY_SIZE, NVME_PAGE_SIZE,
                                &DevExt->AdminQueue.SubmissionQueue,
                                &DevExt->AdminQueue.SubmissionQueuePhys) ||
        !AllocateUncachedMemory(DevExt, queueSize * NVME_SQ_ENTRY_SIZE, NVME_PAGE_SIZE,
                                &DevExt->IoQueue.SubmissionQueue,
                                &DevExt->IoQueue.SubmissionQueuePhys)) {
        return FALSE;
    }

    // 3. Utility buffer (SgListPages * 4KB)
    // During (re)init: used for Identify commands
    // Otherwise: the PRP list page pool
    if (!AllocateUncachedMemory(DevExt, DevExt->SgListPages << NVME_PAGE_SHIFT, NVME_PAGE_SIZE,
                                &DevExt->UtilityBuffer,
                                &DevExt->UtilityBufferPhys)) {
        return FALSE;
    }
#ifdef NVMEWIN_W9X
    // The bounce buffer for buffers that are not dword aligned: its pages
    // (each with its own physical address) and a PRP list of pages 1..n
    DevExt->XBounce = NULL;
    DevExt->XBounceSrb = NULL;
    if (!DevExt->DumpMode) {
        PVOID listV, bounceV;
        PHYSICAL_ADDRESS listP, bounceP;
        if (AllocateUncachedMemory(DevExt, NVME_PAGE_SIZE, NVME_PAGE_SIZE, &listV, &listP) &&
            AllocateUncachedMemory(DevExt, NVMEWIN_XBOUNCE_PAGES << NVME_PAGE_SHIFT, NVME_PAGE_SIZE,
                                   &bounceV, &bounceP)) {
            ULONG p, len;
            BOOLEAN ok = TRUE;
            DevExt->XBounceList = (PULONGLONG)listV;
            DevExt->XBounceListPhys = listP.QuadPart;
            for (p = 0; p < NVMEWIN_XBOUNCE_PAGES; p++) {
                PHYSICAL_ADDRESS pa;
                len = NVME_PAGE_SIZE;
                pa = ScsiPortGetPhysicalAddress(DevExt, NULL, (PUCHAR)bounceV + (p << NVME_PAGE_SHIFT), &len);
                if (pa.QuadPart == 0) ok = FALSE;
                DevExt->XBouncePage[p] = pa.QuadPart;
                if (p > 0) DevExt->XBounceList[p - 1] = pa.QuadPart;
            }
            if (ok) DevExt->XBounce = (PUCHAR)bounceV;
        }
    }
#endif
    DevExt->PrpListPages = DevExt->UtilityBuffer;
    DevExt->PrpListPagesPhys = DevExt->UtilityBufferPhys;
    DevExt->PrpListPageBitmap = 0;  // All pages free
    // Every pool page by itself: the uncached extension is not physically
    // contiguous on every system (Windows 9x SCSIPORT.PDR)
    {
        ULONG page;
        for (page = 0; page < DevExt->SgListPages && page < NVMEWIN_MAX_SG_PAGES; page++) {
            ULONG length = NVME_PAGE_SIZE;
            DevExt->PrpPagePhys[page] = ScsiPortGetPhysicalAddress(DevExt, NULL,
                (PUCHAR)DevExt->PrpListPages + (page << NVME_PAGE_SHIFT), &length);
        }
    }

    // 4./5. Admin CQ and I/O CQ (page-aligned)
    if (!AllocateUncachedMemory(DevExt, queueSize * NVME_CQ_ENTRY_SIZE, NVME_PAGE_SIZE,
                                &DevExt->AdminQueue.CompletionQueue,
                                &DevExt->AdminQueue.CompletionQueuePhys) ||
        !AllocateUncachedMemory(DevExt, queueSize * NVME_CQ_ENTRY_SIZE, NVME_PAGE_SIZE,
                                &DevExt->IoQueue.CompletionQueue,
                                &DevExt->IoQueue.CompletionQueuePhys)) {
        return FALSE;
    }

    // 6. TRIM pattern (optional, kept out of the device extension)
    if (AllocateUncachedMemory(DevExt, NVME_PAGE_SIZE, 4, &trimVirt, &trimPhys)) {
        DevExt->TrimPattern = (PULONG)trimVirt;
    }

#ifdef NVMEWIN_W9X
    // The submission queue for the BIOS's queue ID 1 (NvmeSetupBiosQueue)
    {
        PVOID v;
        DevExt->BiosSq = NULL;
        if (AllocateUncachedMemory(DevExt, NVMEWIN_BIOS_SQ_PAGES * NVME_PAGE_SIZE, NVME_PAGE_SIZE, &v, &DevExt->BiosSqPhys)) {
            DevExt->BiosSq = (PULONG)v;
        }
    }
#endif

    // 7. I/O queues 2..n (multi-queue), as far as the memory goes
    DevExt->IoQueuesAllocated = 1;
    while (DevExt->IoQueuesAllocated < DevExt->IoQueuesWanted && DevExt->IoQueuesAllocated < NVMEWIN_MAX_IO_QUEUES) {
        PNVME_QUEUE q = NvmeIoQueue(DevExt, DevExt->IoQueuesAllocated);
        PVOID sq, cq;
        PHYSICAL_ADDRESS sqPhys, cqPhys;

        if (!AllocateUncachedMemory(DevExt, queueSize * NVME_SQ_ENTRY_SIZE, NVME_PAGE_SIZE, &sq, &sqPhys) ||
            !AllocateUncachedMemory(DevExt, queueSize * NVME_CQ_ENTRY_SIZE, NVME_PAGE_SIZE, &cq, &cqPhys)) {
            break;
        }
        memset(q, 0, sizeof(NVME_QUEUE));
        q->SubmissionQueue = sq;
        q->SubmissionQueuePhys = sqPhys;
        q->CompletionQueue = cq;
        q->CompletionQueuePhys = cqPhys;
        q->QueueSize = queueSize;
        q->QueueId = (USHORT)(DevExt->IoQueuesAllocated + 1);
        q->QueueSizeBits = (UCHAR)log2(queueSize);
        q->QueueSizeMask = (USHORT)(queueSize - 1);
        DevExt->IoQueuesAllocated++;
    }

#ifdef NVMEWIN_W9X
    if (DevExt->SplitEnabled) {
        PVOID v;
        PHYSICAL_ADDRESS phys;
        if (DevExt->UncachedExtensionSize - DevExt->UncachedExtensionOffset >= NVME_PORT_TRANSFER_BYTES_9X &&
            AllocateUncachedMemory(DevExt, NVME_PORT_TRANSFER_BYTES_9X, NVME_PAGE_SIZE, &v, &phys)) {
            DevExt->SplitBuffer = (PUCHAR)v;
        }
        if (DevExt->SplitBuffer == NULL && DevExt->XBounce == NULL) DevExt->SplitEnabled = FALSE;
    }
#endif

    // Calculate log2(QueueSize) and mask for both queues (must be power of 2)
    DevExt->AdminQueue.QueueSizeBits = (UCHAR)log2(DevExt->AdminQueue.QueueSize);
    DevExt->AdminQueue.QueueSizeMask = DevExt->AdminQueue.QueueSize - 1;
    DevExt->IoQueue.QueueSizeBits = (UCHAR)log2(DevExt->IoQueue.QueueSize);
    DevExt->IoQueue.QueueSizeMask = DevExt->IoQueue.QueueSize - 1;

#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeAllocateQueues - %u entries, uncached memory usage: %u / %u bytes\n",
                   queueSize, DevExt->UncachedExtensionOffset, DevExt->UncachedExtensionSize);
#endif
    DevExt->ResourcesAllocated = TRUE;
    return TRUE;
}

//
// NvmeStartController - Enable the (disabled) controller, create the I/O
// queue pair and find the namespaces. Polled: interrupts stay masked.
//
static BOOLEAN NvmeMatchNamespaces(IN PHW_DEVICE_EXTENSION DevExt);

static BOOLEAN NvmeIdentityTextPresent(IN const UCHAR *Text, IN ULONG Length)
{
    ULONG i;
    BOOLEAN present = FALSE;
    for (i = 0; i < Length; i++) {
        if (Text[i] == 0) break;
        if (Text[i] < ' ' || Text[i] > '~') return FALSE;
        if (Text[i] != ' ') present = TRUE;
    }
    // Some controllers NUL-pad these fixed-width fields.
    for (; i < Length; i++) {
        if (Text[i] != 0 && Text[i] != ' ') return FALSE;
    }
    return present;
}

static BOOLEAN NvmeControllerIdentityPresent(IN const UCHAR *Serial, IN const UCHAR *Model)
{
    return (BOOLEAN)(NvmeIdentityTextPresent(Serial, 20) && NvmeIdentityTextPresent(Model, 40));
}

static BOOLEAN NvmeRefreshCapabilities(IN PHW_DEVICE_EXTENSION DevExt)
{
    ULONGLONG cap = NvmeReadReg64(DevExt, NVME_REG_CAP);
    ULONG version = NvmeReadReg32(DevExt, NVME_REG_VS);
    ULONG entries = (ULONG)(cap & NVME_CAP_MQES_MASK) + 1;
    ULONG stride = 4UL << ((ULONG)(cap >> 32) & 0xF);

    if (version == 0xFFFFFFFF || entries < 2 || cap == ~(ULONGLONG)0) return FALSE;
    // Allocated ring sizes and the BAR mapping stay fixed across recovery.
    // Refuse an incompatible endpoint before writing any queue doorbell.
    if (DevExt->AdminQueue.QueueSize > entries || DevExt->IoQueue.QueueSize > entries ||
        DevExt->DoorbellStride != stride) {
        return FALSE;
    }
    DevExt->ControllerCapabilities = cap;
    DevExt->Version = version;
    DevExt->MaxQueueEntries = (USHORT)(entries > 0xFFFF ? 0xFFFF : entries);
    return TRUE;
}

enum {
    HpStartReady = 1, HpStartIdentify, HpStartNamespaceIds, HpStartNamespaces,
    HpStartQueues, HpStartCacheFeature, HpStartGetPower, HpStartSetPower,
    HpStartApst, HpStartHmb, HpStartAer
};

static BOOLEAN NvmeRejectSetup(IN PHW_DEVICE_EXTENSION DevExt, IN BOOLEAN Replaced)
{
    if (!DevExt->IdentityHeld) return FALSE;
    if (DevExt->DumpMode || DevExt->HpSetupFinal) {
        DevExt->Replaced = Replaced;
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: recovery identity or capabilities rejected\n");
    } else {
        if (!DevExt->HpRecovering) NvmeBeginRecovery(DevExt);
        if (DevExt->HpSettingUp && DevExt->HpSetupStage) {
            // An incomplete or mismatching identity may be transient. The
            // admin rings are intact and no Windows queues have been created.
            DevExt->HpSetupStage = HpStartIdentify;
            DevExt->HpSetupYield = TRUE;
        }
    }
    return FALSE;
}

static BOOLEAN NvmeStartReady(IN PHW_DEVICE_EXTENSION DevExt)
{
    ULONG timeoutMs;

    // Wait for controller to become ready: CAP.TO in 500 ms units, at least 5 s
    timeoutMs = (ULONG)((DevExt->ControllerCapabilities >> NVME_CAP_TO_SHIFT) & 0xFF) * 500;
    if (timeoutMs < 5000) {
        timeoutMs = 5000;
    }
    for (;;) {
        ULONG csts = NvmeReadReg32(DevExt, NVME_REG_CSTS);
        if ((csts & (NVME_CSTS_RDY | NVME_CSTS_CFS)) == NVME_CSTS_RDY) {
            break;
        }
        // The recovery timer samples RDY once per tick instead of polling.
        if (DevExt->HpTimerSetup) {
            DevExt->HpSetupYield = (BOOLEAN)(!(csts & NVME_CSTS_CFS));
            return FALSE;
        }
        if ((csts & NVME_CSTS_CFS) || timeoutMs-- == 0 || !NvmeSetupStall(DevExt, 1000)) {
            DevExt->HpSetupYield = (BOOLEAN)(DevExt->HpSettingUp && !DevExt->DumpMode && !(csts & NVME_CSTS_CFS) &&
                                              DevExt->HpSetupUsec == 0);
#ifdef NVMEWIN_DBG
            ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeStartController - controller failed to become ready, CSTS=%08X\n",
                           NvmeReadReg32(DevExt, NVME_REG_CSTS));
#endif
            return FALSE;
        }
    }
    return TRUE;
}

BOOLEAN NvmeStartController(IN PHW_DEVICE_EXTENSION DevExt)
{
    ULONG cc, aqa;
    NVME_COMMAND cmd;

    // Page 1 holds the candidate controller identity until setup succeeds.
    // No PRP-pool allocation is allowed before we publish the running state.
    PNVME_IDENTIFY_CONTROLLER ctrlData =
        (PNVME_IDENTIFY_CONTROLLER)((PUCHAR)DevExt->UtilityBuffer + NVME_PAGE_SIZE);

    switch (DevExt->HpSetupStage) {
    case HpStartReady: goto wait_ready;
    case HpStartIdentify: goto identify;
    case HpStartNamespaceIds: goto read_nsids;
    case HpStartNamespaces: goto identify_namespaces;
    case HpStartQueues: goto create_queues;
    case HpStartCacheFeature: goto cache_feature;
    case HpStartGetPower: goto get_power;
    case HpStartSetPower: goto set_power;
    case HpStartApst: goto apst;
    case HpStartHmb: goto hmb;
    case HpStartAer: goto aer;
    }

    if (!NvmeRefreshCapabilities(DevExt)) return NvmeRejectSetup(DevExt, FALSE);

    // Initialize queue state; start with QueueSize so phase = (QueueSize >> bits) & 1 = 1
    DevExt->AdminQueue.SubmissionQueueHead = 0;
    DevExt->AdminQueue.SubmissionQueueTail = 0;
    DevExt->AdminQueue.CompletionQueueHead = DevExt->AdminQueue.QueueSize;
    DevExt->AdminQueue.CompletionQueueTail = 0;
    NvmeResetIoQueues(DevExt, TRUE);

    // Zero out queues: stale phase bits from an earlier run must not look new
    memset(DevExt->AdminQueue.SubmissionQueue, 0, DevExt->AdminQueue.QueueSize * NVME_SQ_ENTRY_SIZE);
    memset(DevExt->AdminQueue.CompletionQueue, 0, DevExt->AdminQueue.QueueSize * NVME_CQ_ENTRY_SIZE);

    DevExt->PrpListPageBitmap = 0;
    DevExt->CurrentPrpListPagesUsed = 0;
    DevExt->CurrentQueueDepth = 0;
    DevExt->Busy = FALSE;
    DevExt->InitComplete = FALSE;

    // Configure Admin Queue Attributes and addresses
    aqa = ((DevExt->AdminQueue.QueueSize - 1) << 16) | (DevExt->AdminQueue.QueueSize - 1);
    NvmeWriteReg32(DevExt, NVME_REG_AQA, aqa);
    NvmeWriteReg64(DevExt, NVME_REG_ASQ, DevExt->AdminQueue.SubmissionQueuePhys.QuadPart);
    NvmeWriteReg64(DevExt, NVME_REG_ACQ, DevExt->AdminQueue.CompletionQueuePhys.QuadPart);

    cc = NVME_CC_ENABLE |
         ((NVME_PAGE_SHIFT - 12) << NVME_CC_MPS_SHIFT) |
         NVME_CC_CSS_NVM |
         NVME_CC_AMS_RR |
         NVME_CC_SHN_NONE |
         NVME_CC_IOSQES |
         NVME_CC_IOCQES;

    NvmeWriteReg32(DevExt, NVME_REG_CC, cc);

wait_ready:
    DevExt->HpSetupStage = HpStartReady;
    if (!NvmeStartReady(DevExt)) return FALSE;
    NvmeIntMask(DevExt, 0xFFFFFFFF);

identify:
    DevExt->HpSetupStage = HpStartIdentify;
    if (!NvmeIdentifyInto(DevExt, 0, NVME_CNS_CONTROLLER, ctrlData,
                         GetPrpListPagePhysical(DevExt, 1), NVMEWIN_ADMIN_TIMEOUT_MS)) return FALSE;
    if (!NvmeHasBytes((const UCHAR *)ctrlData, sizeof(*ctrlData))) return NvmeRejectSetup(DevExt, FALSE);
    if (DevExt->IdentityHeld) {
        if (!NvmeControllerIdentityPresent(DevExt->ControllerSerialNumber, DevExt->ControllerModelNumber) ||
            !NvmeControllerIdentityPresent(ctrlData->SerialNumber, ctrlData->ModelNumber)) {
            return NvmeRejectSetup(DevExt, FALSE);
        }
        if (memcmp(DevExt->ControllerSerialNumber, ctrlData->SerialNumber, 20) != 0 ||
            memcmp(DevExt->ControllerModelNumber, ctrlData->ModelNumber, 40) != 0) {
            return NvmeRejectSetup(DevExt, TRUE);
        }
    }
    NvmeApplyTransfer(DevExt, ctrlData->MaxDataTransferSize);
read_nsids:
    DevExt->HpSetupStage = HpStartNamespaceIds;
    if (!NvmeReadNamespaceIds(DevExt, ctrlData->NumberOfNamespaces)) return FALSE;

identify_namespaces:
    DevExt->HpSetupStage = HpStartNamespaces;
    if (!NvmeIdentifyNamespaces(DevExt)) return FALSE;
    if (DevExt->IdentityHeld) {
        if (!NvmeMatchNamespaces(DevExt)) {
            return NvmeRejectSetup(DevExt, TRUE);
        }
    }
    NvmeApplyController(DevExt, ctrlData);

create_queues:
    DevExt->HpSetupStage = HpStartQueues;
    if (!NvmeCreateIoQueues(DevExt)) return FALSE;

cache_feature:
    DevExt->HpSetupStage = HpStartCacheFeature;
    // Volatile write cache state, for MODE SENSE
    DevExt->VwcEnabled = FALSE;
    if (DevExt->VwcPresent) {
        memset(&cmd, 0, sizeof(cmd));
        cmd.CDW0.Fields.Opcode = NVME_ADMIN_GET_FEATURES;
        cmd.CDW10 = NVME_FEAT_VOLATILE_WC;
        DevExt->VwcEnabled = TRUE;
        if (NvmeAdminSync(DevExt, &cmd, NVMEWIN_ADMIN_TIMEOUT_MS)) {
            DevExt->VwcEnabled = (BOOLEAN)((DevExt->SyncDw0 & 1) != 0);
        }
        if (DevExt->HpSetupYield || DevExt->HpSetupFailed) return FALSE;
    }

get_power:
    DevExt->HpSetupStage = HpStartGetPower;
    DevExt->PowerState = 0;
    if (DevExt->Npss != 0) {
        BOOLEAN ok;
        memset(&cmd, 0, sizeof(cmd));
        cmd.CDW0.Fields.Opcode = NVME_ADMIN_GET_FEATURES;
        cmd.CDW10 = NVME_FEAT_POWER_MGMT;
        ok = NvmeAdminSync(DevExt, &cmd, NVMEWIN_ADMIN_TIMEOUT_MS);
        if (DevExt->HpSetupYield || DevExt->HpSetupFailed) return FALSE;
        if (ok && (DevExt->SyncDw0 & 0x1F) != 0) goto set_power;
    }
    goto apst;

set_power:
    DevExt->HpSetupStage = HpStartSetPower;
    NvmeSetPowerState(DevExt, 0);
    if (DevExt->HpSetupYield || DevExt->HpSetupFailed) return FALSE;

apst:
    DevExt->HpSetupStage = HpStartApst;
    // Autonomous power state transitions with the table built from the
    // power state descriptors (off with APST=0)
    DevExt->ApstOn = FALSE;
    if (DevExt->ApstAllowed && DevExt->ApstSupported && !DevExt->DumpMode) {
        if (!DevExt->HpAdminPending) {
            memset(DevExt->UtilityBuffer, 0, NVME_PAGE_SIZE);
            memcpy(DevExt->UtilityBuffer, DevExt->ApstTable, sizeof(DevExt->ApstTable));
        }
        memset(&cmd, 0, sizeof(cmd));
        cmd.CDW0.Fields.Opcode = NVME_ADMIN_SET_FEATURES;
        cmd.PRP1 = DevExt->UtilityBufferPhys.QuadPart;
        cmd.CDW10 = NVME_FEAT_APST;
        cmd.CDW11 = 1;
        DevExt->ApstOn = NvmeAdminSync(DevExt, &cmd, NVMEWIN_ADMIN_TIMEOUT_MS);
        if (DevExt->HpSetupYield || DevExt->HpSetupFailed) return FALSE;
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: APST %s\n", DevExt->ApstOn ? "on" : "refused");
#endif
    }

hmb:
    DevExt->HpSetupStage = HpStartHmb;
    DevExt->HmbOn = FALSE;
    if (DevExt->HmbEntries != 0 && !DevExt->DumpMode) NvmeEnableHmb(DevExt);
    if (DevExt->HpSetupYield || DevExt->HpSetupFailed) return FALSE;

aer:
    DevExt->HpSetupStage = HpStartAer;
    NvmeConfigureAer(DevExt);
    if (DevExt->HpSetupYield || DevExt->HpSetupFailed ||
        (NvmeReadReg32(DevExt, NVME_REG_CSTS) & (NVME_CSTS_RDY | NVME_CSTS_CFS)) != NVME_CSTS_RDY) {
        return FALSE;
    }
    // Copy and null-terminate strings
    memcpy(DevExt->ControllerSerialNumber, ctrlData->SerialNumber, 20);
    DevExt->ControllerSerialNumber[20] = 0;

    memcpy(DevExt->ControllerModelNumber, ctrlData->ModelNumber, 40);
    DevExt->ControllerModelNumber[40] = 0;

    memcpy(DevExt->ControllerFirmwareRevision, ctrlData->FirmwareRevision, 8);
    DevExt->ControllerFirmwareRevision[8] = 0;

    memset(DevExt->UtilityBuffer, 0, NVME_PAGE_SIZE);
    DevExt->PrpListPageBitmap = 0;
    DevExt->Stopped = FALSE;
    DevExt->InitComplete = TRUE;
    DevExt->NsChangePending = FALSE;
    DevExt->NsRefresh = FALSE;
    DevExt->NsListBroken = FALSE;
    DevExt->HpTicks = 0;
    DevExt->HpSetupStage = 0;
    DevExt->IdentityKnown = TRUE;
    NvmeSubmitAer(DevExt);
    return TRUE;
}

//
// NvmeInitializeController - Initialize the NVMe controller with queues and perform device discovery
//
BOOLEAN NvmeInitializeController(IN PHW_DEVICE_EXTENSION DevExt)
{
#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeInitializeController called\n");
#endif

    // Read controller capabilities to determine queue sizes and other parameters
    DevExt->ControllerCapabilities = NvmeReadReg64(DevExt, NVME_REG_CAP);
    DevExt->Version = NvmeReadReg32(DevExt, NVME_REG_VS);

    // Parse MQES (Maximum Queue Entries Supported) from CAP register
    // MQES is 0-based, so actual max queue size is MQES + 1
    {
        ULONG entries = (ULONG)(DevExt->ControllerCapabilities & NVME_CAP_MQES_MASK) + 1;
        DevExt->MaxQueueEntries = (USHORT)(entries > 0xFFFF ? 0xFFFF : entries);
    }

    // Calculate doorbell stride (in bytes)
    DevExt->DoorbellStride = 4 << (((ULONG)(DevExt->ControllerCapabilities >> 32) & 0xF));

#ifdef NVMEWIN_W9X
    // Queue 0 is admin. Queue 1 can be reserved for BIOS INT 13h, so the
    // highest driver queue ID is one past the number of wanted I/O pairs.
    if (!NvmeBarDoorbellsFit(DevExt->ControllerRegistersLength,
                             (ULONG)(DevExt->ControllerCapabilities >> 32) & 0xF,
                             DevExt->IoQueuesWanted + 1)) {
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe 9x: queue %u doorbells exceed BAR0 length %08X (stride %u)\n",
                       DevExt->IoQueuesWanted + 1, DevExt->ControllerRegistersLength, DevExt->DoorbellStride);
#endif
        return FALSE;
    }
#endif

#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeInitializeController - CAP=%08X%08X VS=%08X MQES=%u DBS=%u\n",
                   (ULONG)(DevExt->ControllerCapabilities >> 32),
                   (ULONG)(DevExt->ControllerCapabilities & 0xFFFFFFFF),
                   DevExt->Version, DevExt->MaxQueueEntries, DevExt->DoorbellStride);
#endif

    if (!NvmeAllocateQueues(DevExt)) {
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeInitializeController - out of uncached memory\n");
#endif
        return FALSE;
    }

    DevExt->NextNonTaggedId = 0;

    // Initialize statistics
    DevExt->MaxQueueDepthReached = 0;
    DevExt->MaxPrpListPagesUsed = 0;
    DevExt->TotalRequests = 0;
    DevExt->TotalReads = 0;
    DevExt->TotalWrites = 0;
    DevExt->TotalBytesRead = 0;
    DevExt->TotalBytesWritten = 0;
    DevExt->MaxReadSize = 0;
    DevExt->MaxWriteSize = 0;
    DevExt->RejectedRequests = 0;

    DevExt->SMARTEnabled = TRUE;

    if (NvmeStartController(DevExt)) return TRUE;
    DevExt->HpSetupStage = 0;
    DevExt->HpQueueStage = 0;
    return FALSE;
}

//
// NvmeReinitialize - Set the controller up again after a shutdown, a reset,
// a power transition or anything else that lost its state. Requests still
// outstanding are returned with SRB_STATUS_BUS_RESET; ScsiPort retries them.
//
//
// Snapshot the mounted identity once per recovery. Identify enumerates in
// NSID order, so compare by NSID and restore the published slot order.
// Equal zero identifiers fall back to NSID and the native namespace format.
//
static VOID NvmeSaveIdentity(IN PHW_DEVICE_EXTENSION DevExt)
{
    DevExt->PrevLunCount = DevExt->LunCount;
    memcpy(DevExt->PrevLuns, DevExt->Luns, sizeof(DevExt->PrevLuns));
    DevExt->IdentityHeld = TRUE;
}

static BOOLEAN NvmeSameSavedNamespace(IN PNVME_LUN Prev, IN PNVME_LUN Lun)
{
    return (BOOLEAN)(Prev->NativeSize == Lun->NativeSize && Prev->NativeLbaShift == Lun->NativeLbaShift &&
        Prev->BlockSize == Lun->BlockSize && Prev->LbaShift == Lun->LbaShift &&
        Prev->NativeFormat == Lun->NativeFormat && Prev->MetaSize == Lun->MetaSize &&
        Prev->Protection == Lun->Protection && memcmp(Prev->Nguid, Lun->Nguid, sizeof(Lun->Nguid)) == 0 &&
        memcmp(Prev->Eui64, Lun->Eui64, sizeof(Lun->Eui64)) == 0);
}

static BOOLEAN NvmeMatchNamespaces(IN PHW_DEVICE_EXTENSION DevExt)
{
    ULONG l, i;
    ULONG slots[NVMEWIN_MAX_LUNS];

    memset(slots, 0, sizeof(slots));
    for (i = 0; i < DevExt->LunCount; i++) {
        PNVME_LUN lun = &DevExt->Luns[i];
        ULONG nsid = lun->NamespaceId;

        // Prefer a live slot over a hole left by an older namespace that
        // used the same NSID. A hole is eligible only if its data match.
        for (l = 0; l < DevExt->PrevLunCount && DevExt->PrevLuns[l].NamespaceId != nsid; l++) ;
        if (l < DevExt->PrevLunCount) {
            if (!NvmeSameSavedNamespace(&DevExt->PrevLuns[l], lun)) return FALSE;
        } else {
            for (l = 0; l < DevExt->PrevLunCount; l++) {
                PNVME_LUN prev = &DevExt->PrevLuns[l];
                if (prev->NamespaceId == 0 && prev->GoneNsid == nsid && NvmeSameSavedNamespace(prev, lun)) break;
            }
            if (l == DevExt->PrevLunCount) return FALSE;
        }
        if (slots[l] != 0) return FALSE;
        slots[l] = nsid;
    }
    for (l = 0; l < DevExt->PrevLunCount; l++) {
        if (DevExt->PrevLuns[l].NamespaceId != 0 && slots[l] == 0) return FALSE;
    }

    // Identify packed active namespaces at the front and cleared the tail.
    // Move each match to its published slot, then restore unfilled holes.
    for (l = 0; l < DevExt->PrevLunCount; l++) {
        ULONG nsid = slots[l];

        if (!nsid || DevExt->Luns[l].NamespaceId == nsid) continue;
        for (i = 0; i < DevExt->PrevLunCount && DevExt->Luns[i].NamespaceId != nsid; i++) ;
        if (i < DevExt->PrevLunCount) {
            NVME_LUN swap = DevExt->Luns[l];
            DevExt->Luns[l] = DevExt->Luns[i];
            DevExt->Luns[i] = swap;
        }
    }
    for (l = 0; l < DevExt->PrevLunCount; l++) {
        PNVME_LUN prev = &DevExt->PrevLuns[l];

        if (slots[l] == 0) {
            DevExt->Luns[l] = *prev;
            DevExt->Luns[l].NonTaggedInFlight = NULL;
        }
    }
    DevExt->LunCount = DevExt->PrevLunCount;
    return TRUE;
}

VOID NvmeDiscardSetup(IN PHW_DEVICE_EXTENSION DevExt)
{
    ULONG l;

    if (DevExt->HpSetupStage) DevExt->MaxTransferSizeBytes = DevExt->HpSetupPreviousTransfer;
    DevExt->HpSetupStage = 0;
    DevExt->HpQueueStage = 0;
    DevExt->HpAdminPending = FALSE;
    if (DevExt->IdentityHeld) {
        memcpy(DevExt->Luns, DevExt->PrevLuns, sizeof(DevExt->PrevLuns));
        DevExt->LunCount = DevExt->PrevLunCount;
        for (l = 0; l < DevExt->LunCount; l++) DevExt->Luns[l].NonTaggedInFlight = NULL;
    }
}

BOOLEAN NvmeReinitialize(IN PHW_DEVICE_EXTENSION DevExt)
{
    ULONG csts;

    if (!DevExt->HpSettingUp) {
        DevExt->HpSetupFailed = FALSE;
        DevExt->HpSetupYield = FALSE;
    }
    if (DevExt->Replaced || (!DevExt->HpTimerSetup && !NvmeRestorePciDecode(DevExt))) return FALSE;
#if !defined(NVMEWIN_W9X)
    NvmeMsiResync(DevExt);
#endif
    csts = NvmeReadReg32(DevExt, NVME_REG_CSTS);
    if (csts == 0xFFFFFFFF) return FALSE;
    DevExt->Stopped = TRUE;
    DevExt->InitComplete = FALSE;
    if (DevExt->IdentityKnown && !DevExt->IdentityHeld) NvmeSaveIdentity(DevExt);

    if (DevExt->HpSetupStage) {
        // A new loss or a controller reset invalidates the in-progress admin queue.
        if (!DevExt->HpRecovering || !DevExt->HpSettingUp || (csts & NVME_CSTS_CFS) ||
            (DevExt->HpSetupStage != HpStartReady && !(csts & NVME_CSTS_RDY)) ||
            NvmeReadReg64(DevExt, NVME_REG_ASQ) != DevExt->AdminQueue.SubmissionQueuePhys.QuadPart ||
            NvmeReadReg64(DevExt, NVME_REG_ACQ) != DevExt->AdminQueue.CompletionQueuePhys.QuadPart ||
            !(NvmeReadReg32(DevExt, NVME_REG_CC) & NVME_CC_ENABLE)) {
            NvmeDiscardSetup(DevExt);
        } else {
            goto start;
        }
    }
    NvmeIntMask(DevExt, 0xFFFFFFFF);
    if (DevExt->IdentityKnown && !DevExt->HpDmaStopped && !DevExt->HpOffline &&
        !NvmePreserveCache(DevExt, TRUE)) {
        if (DevExt->HpCacheWaiting && DevExt->HpSettingUp && !DevExt->DumpMode) return FALSE;
        if (NvmeReadReg32(DevExt, NVME_REG_CSTS) == 0xFFFFFFFF) return FALSE;
    }
    DevExt->HpCacheWaiting = FALSE;
    if (!NvmeSanitizeController(DevExt)) return FALSE;
    DevExt->HpDmaStopped = TRUE;

    // Expiry may have fenced the PCI function, and a PCI reset can also
    // clear bus mastering. Restore DMA only after confirming disable,
    // before issuing Identify on fresh admin rings.
    if (NVME_RECOVERY_PCI(DevExt)) {
        USHORT command = ReadPciConfigWord(DevExt, PCI_COMMAND_OFFSET);
        if (command == 0xFFFF) return FALSE;
        if (!(command & PCI_ENABLE_BUS_MASTER)) {
            WritePciConfigWord(DevExt, PCI_COMMAND_OFFSET, (USHORT)(command | PCI_ENABLE_BUS_MASTER));
            command = ReadPciConfigWord(DevExt, PCI_COMMAND_OFFSET);
            if (command == 0xFFFF || !(command & PCI_ENABLE_BUS_MASTER)) return FALSE;
        }
    }
#if !defined(NVMEWIN_W9X)
    NvmeMsiArmHeld(DevExt);
#endif
    // The old queues have been disabled. Only now may setup reuse them.
#ifdef NVMEWIN_W9X
    if (DevExt->SplitActiveSrb != NULL) NvmeRetireSplit9x(DevExt, DevExt->SplitActiveSrb);
#endif
    if (!DevExt->HpRecovering) NvmeFailIssuedRequests(DevExt, SRB_STATUS_BUS_RESET);
    DevExt->HpSetupPreviousTransfer = DevExt->MaxTransferSizeBytes;
#ifdef NVMEWIN_W9X
    DevExt->XBounceSrb = NULL;
#endif
    DevExt->AerOutstanding = FALSE;
    DevExt->AerLogPending = FALSE;
    DevExt->AerLogInFlight = FALSE;

start:
    if (!NvmeStartController(DevExt)) {
        if (DevExt->HpSetupYield) return FALSE;
        NvmeDiscardSetup(DevExt);
        if (DevExt->Replaced) NvmeSanitizeController(DevExt);
        return FALSE;
    }
    DevExt->IdentityHeld = FALSE;
    DevExt->HpOffline = FALSE;
    DevExt->HpDmaStopped = FALSE;
    DevExt->HpRecovering = FALSE;
#ifdef NVMEWIN_W9X
    DevExt->HpPciWriteRefused = FALSE;
    if (!DevExt->PollMode && !NVME_RECOVERY_PCI(DevExt)) {
        // PCI resources and command bits must already be usable here.
        // Unmask the controller without entering Configuration Manager.
        NvmeIntUnmask(DevExt, 0x00000001);
    } else
#endif
    if (!DevExt->PollMode) NvmeEnableInterrupts(DevExt);
    if (!DevExt->HpSettingUp) NvmeArmHotPlug(DevExt);
    return TRUE;
}

BOOLEAN NvmeCheckState(IN PHW_DEVICE_EXTENSION DevExt)
{
    ULONG csts;

    if (DevExt->ControllerRegisters == NULL || DevExt->Replaced || DevExt->HpOffline || DevExt->HpRecovering) return FALSE;
    csts = NvmeReadReg32(DevExt, NVME_REG_CSTS);
    if (!DevExt->Stopped && (csts & (NVME_CSTS_RDY | NVME_CSTS_CFS)) == NVME_CSTS_RDY) {
        return TRUE;
    }
    if (csts == 0xFFFFFFFF || (DevExt->HotPlug && !DevExt->Stopped)) {
        if (DevExt->HotPlug || DevExt->HpIssued != NULL) {
#if !defined(NVMEWIN_W9X)
            NvmeMsiResync(DevExt);
#endif
            if (csts != 0xFFFFFFFF) NvmeIntMask(DevExt, 0xFFFFFFFF);
            NvmeBeginRecovery(DevExt);
        }
        return FALSE;
    }
    if (NvmeReinitialize(DevExt)) return TRUE;
    if (DevExt->HpIssued != NULL || (DevExt->HotPlug && !DevExt->Replaced)) {
        NvmeBeginRecovery(DevExt);
    }
    return FALSE;
}

//
// NvmeSetPowerState - Set Features Power Management (polled)
//
BOOLEAN NvmeSetPowerState(IN PHW_DEVICE_EXTENSION DevExt, IN UCHAR PowerState)
{
    NVME_COMMAND cmd;

    if (PowerState > DevExt->Npss) {
        return FALSE;
    }
    memset(&cmd, 0, sizeof(cmd));
    cmd.CDW0.Fields.Opcode = NVME_ADMIN_SET_FEATURES;
    cmd.CDW10 = NVME_FEAT_POWER_MGMT;
    cmd.CDW11 = PowerState;
    if (!NvmeAdminSync(DevExt, &cmd, NVMEWIN_ADMIN_TIMEOUT_MS)) {
        return FALSE;
    }
    DevExt->PowerState = PowerState;
    return TRUE;
}

//
// NvmeFullPower - before a shutdown notification or a power transition:
// autonomous transitions off and power state 0, so the controller takes the
// shutdown at full power, as it did before APST was the default
//
VOID NvmeFullPower(IN PHW_DEVICE_EXTENSION DevExt)
{
    NVME_COMMAND cmd;

    if (!DevExt->InitComplete || NvmeReadReg32(DevExt, NVME_REG_CSTS) == 0xFFFFFFFF) return;
    if (DevExt->ApstOn) {
        memset(DevExt->UtilityBuffer, 0, NVME_PAGE_SIZE);
        memset(&cmd, 0, sizeof(cmd));
        cmd.CDW0.Fields.Opcode = NVME_ADMIN_SET_FEATURES;
        cmd.PRP1 = DevExt->UtilityBufferPhys.QuadPart;
        cmd.CDW10 = NVME_FEAT_APST;
        cmd.CDW11 = 0;
        if (NvmeAdminSync(DevExt, &cmd, NVMEWIN_ADMIN_TIMEOUT_MS)) DevExt->ApstOn = FALSE;
    }
    if (DevExt->Npss != 0 && DevExt->PowerState != 0) NvmeSetPowerState(DevExt, 0);
}

#ifndef NVMEWIN_W9X
//
// Host memory buffer: memory of the host the controller uses for its own
// tables (DRAM-less SSDs). Taken once, at HwFindAdapter (passive level),
// from the system's contiguous memory, and kept: after a reset or a power
// transition the same buffer is given again (as new: no "memory return").
// Not on 9x and not in the dump stack.
//
#ifdef _WIN64
typedef ULONGLONG NVME_SIZE;
#else
typedef ULONG NVME_SIZE;
#endif
PVOID __stdcall MmAllocateContiguousMemory(NVME_SIZE NumberOfBytes, ULONGLONG HighestAcceptableAddress);
VOID __stdcall MmFreeContiguousMemory(PVOID BaseAddress);
ULONGLONG __stdcall MmGetPhysicalAddress(PVOID BaseAddress);
#if (_WIN32_WINNT >= 0x500)
LONG __stdcall ZwQuerySystemInformation(ULONG InfoClass, PVOID Info, ULONG Length, PULONG ReturnLength);
#else
ULONG __stdcall MmQuerySystemSize(VOID);
#endif

// Upper limit in 4 KB pages: HMB=n MB, else NVMEWIN_HMB_MAX_MB, and at most
// 1/16 of the RAM (NT 3.1-4.0, which cannot tell the size: 16 MB on a
// large system, none on a small or medium one)
static ULONG NvmeHmbLimit(IN PHW_DEVICE_EXTENSION DevExt)
{
    ULONG limit = (DevExt->HmbCapMb != 0 ? DevExt->HmbCapMb : NVMEWIN_HMB_MAX_MB) * 256;
#if (_WIN32_WINNT >= 0x500)
    ULONG info[16], len = 0, ram;

    memset(info, 0, sizeof(info));
    // SystemBasicInformation; its exact size is required (44 bytes, 64 on x64)
    if (ZwQuerySystemInformation(0, info, sizeof(NVME_SIZE) == 8 ? 64 : 44, &len) >= 0 && info[2] == 0x1000) {
        ram = info[3];                              // NumberOfPhysicalPages
        if (limit > ram / 16) limit = ram / 16;
    }
#else
    if (MmQuerySystemSize() < 2) {
        limit = 0;
    } else if (DevExt->HmbCapMb == 0 && limit > 16 * 256) {
        limit = 16 * 256;
    }
#endif
    return limit;
}

static VOID NvmeFreeHmb(IN PHW_DEVICE_EXTENSION DevExt, IN PVOID *Virt, IN ULONG Count)
{
    ULONG i;

    for (i = 0; i < Count; i++) MmFreeContiguousMemory(Virt[i]);
    DevExt->HmbEntries = 0;
    DevExt->HmbPages = 0;
}

VOID NvmeSetupHmb(IN PHW_DEVICE_EXTENSION DevExt)
{
    static PVOID virt[NVMEWIN_HMB_MAX_ENTRIES];
    ULONG want, limit, maxEntries, minChunk, chunk, n = 0, total = 0;
    PULONG list;
    PVOID p;
    ULONGLONG phys;

    if (!DevExt->HmbAllowed || DevExt->DumpMode || DevExt->HmbEntries != 0 || DevExt->Hmpre == 0) return;
    limit = NvmeHmbLimit(DevExt);
    want = DevExt->Hmpre;
    if (want > limit) want = limit;
    if (want == 0 || want < DevExt->Hmmin) {
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: HMB: %u KB preferred, %u KB minimum, limit %u KB: not given\n",
                       DevExt->Hmpre * 4, DevExt->Hmmin * 4, limit * 4);
#endif
        return;
    }
    maxEntries = NVMEWIN_HMB_MAX_ENTRIES;
    if (DevExt->Hmmaxd != 0 && DevExt->Hmmaxd < maxEntries) maxEntries = DevExt->Hmmaxd;
    minChunk = DevExt->Hmminds != 0 ? DevExt->Hmminds : 1;      // 4 KB units

    list = (PULONG)MmAllocateContiguousMemory(NVME_PAGE_SIZE, ~(ULONGLONG)0);
    if (list == NULL) return;
    memset(list, 0, NVME_PAGE_SIZE);

    chunk = NVMEWIN_HMB_CHUNK / NVME_PAGE_SIZE;
    while (total < want && n < maxEntries) {
        ULONG size = want - total;
        if (size > chunk) size = chunk;
        if (size < minChunk) size = minChunk;
        p = MmAllocateContiguousMemory((NVME_SIZE)size * NVME_PAGE_SIZE, ~(ULONGLONG)0);
        if (p == NULL) {
            if (chunk / 2 < minChunk || chunk <= 16) break;      // nothing below 64 KB pieces
            chunk /= 2;
            continue;
        }
        phys = MmGetPhysicalAddress(p);
        if (phys & (NVME_PAGE_SIZE - 1)) {                          // never: page-aligned
            MmFreeContiguousMemory(p);
            break;
        }
        virt[n] = p;
        list[n * 4] = (ULONG)phys;
        list[n * 4 + 1] = (ULONG)(phys >> 32);
        list[n * 4 + 2] = size;
        n++;
        total += size;
    }
    DevExt->HmbEntries = (USHORT)n;
    DevExt->HmbPages = total;
    if (total < DevExt->Hmmin || n == 0) {
        NvmeFreeHmb(DevExt, virt, n);
        MmFreeContiguousMemory(list);
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: HMB: only %u KB of %u KB taken, not given\n", total * 4, want * 4);
#endif
        return;
    }
    DevExt->HmbList = list;
    DevExt->HmbListPhys = MmGetPhysicalAddress(list);
    if (!NvmeEnableHmb(DevExt)) {
        // Refused: the memory goes back to the system
        NvmeFreeHmb(DevExt, virt, n);
        MmFreeContiguousMemory(list);
        DevExt->HmbList = NULL;
    }
#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: HMB: %u KB in %u piece(s) (preferred %u KB, minimum %u KB): %s\n",
                   total * 4, n, DevExt->Hmpre * 4, DevExt->Hmmin * 4, DevExt->HmbOn ? "on" : "refused");
#endif
}
#else
VOID NvmeSetupHmb(IN PHW_DEVICE_EXTENSION DevExt)
{
    (VOID)DevExt;
}
#endif

//
// NvmeEnableHmb - Set Features Host Memory Buffer with the buffer taken
//
BOOLEAN NvmeEnableHmb(IN PHW_DEVICE_EXTENSION DevExt)
{
    NVME_COMMAND cmd;

    DevExt->HmbOn = FALSE;
    if (DevExt->HmbEntries == 0) return FALSE;
    memset(&cmd, 0, sizeof(cmd));
    cmd.CDW0.Fields.Opcode = NVME_ADMIN_SET_FEATURES;
    cmd.CDW10 = NVME_FEAT_HMB;
    cmd.CDW11 = 1;                                  // EHM, memory not returned
    cmd.CDW12 = DevExt->HmbPages;                   // HSIZE in memory pages (4 KB)
    cmd.CDW13 = (ULONG)DevExt->HmbListPhys;
    cmd.CDW14 = (ULONG)(DevExt->HmbListPhys >> 32);
    cmd.CDW15 = DevExt->HmbEntries;
    DevExt->HmbOn = NvmeAdminSync(DevExt, &cmd, NVMEWIN_ADMIN_TIMEOUT_MS);
    return DevExt->HmbOn;
}

//
// NvmeSetVolatileWriteCache - Set Features Volatile Write Cache (polled)
//
BOOLEAN NvmeSetVolatileWriteCache(IN PHW_DEVICE_EXTENSION DevExt, IN BOOLEAN Enable)
{
    NVME_COMMAND cmd;

    if (!DevExt->VwcPresent) {
        return (BOOLEAN)!Enable;
    }
    memset(&cmd, 0, sizeof(cmd));
    cmd.CDW0.Fields.Opcode = NVME_ADMIN_SET_FEATURES;
    cmd.CDW10 = NVME_FEAT_VOLATILE_WC;
    cmd.CDW11 = Enable ? 1 : 0;
    if (!NvmeAdminSync(DevExt, &cmd, NVMEWIN_ADMIN_TIMEOUT_MS)) {
        return FALSE;
    }
    DevExt->VwcEnabled = Enable;
    return TRUE;
}

//
// NvmeEnableInterrupts - Enable interrupts at PCI and NVMe controller level
//
VOID NvmeEnableInterrupts(IN PHW_DEVICE_EXTENSION DevExt)
{
#ifdef NVMEWIN_W9X
    // Fast Polling leaves both the PCI and controller masks in place.
    if (DevExt->PollMode) return;
#endif
#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeEnableInterrupts called\n");
#endif

#ifdef NVMEWIN_W9X
    // Recovery runs in IOS callbacks. Verify INTx through the same
    // identity-checked Command word write used during startup.
    if (!NvmeIntxEnabled9x(NvmeClearIntxViaPorts9x(DevExt))) {
        DevExt->PollWhy = POLL_WHY_INTX_OFF;
        NvmeEnterPollMode(DevExt);
        return;
    }
#else
    NvmeMsiEnable(DevExt);
    if (DevExt->Msi.NoLine && DevExt->PollMode) return;
#endif

    // Step 2: Unmask interrupts at NVMe controller level (unmask vector 0)
    NvmeIntUnmask(DevExt, 0x00000001);
#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: Unmasked interrupts at NVMe controller level (INTMC=0x00000001)\n");
#endif
}
