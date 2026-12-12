#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define IN
#define TRUE 1
#define FALSE 0
#define FIELD_OFFSET(t, f) offsetof(t, f)
#define NVME_PAGE_SIZE 4096
#define NVME_PAGE_SHIFT 12
#define NVME_LUN_INDEX(srb) ((srb)->Lun)
#define OUT
#define TIMED_RECOVERY
/* PCI CONSTANTS */
#define NVME_RECOVERY_PCI(d) (!(d)->RemapNoConfig && (d)->PciAvailable)
#define SCSI_SENSE_ILLEGAL_REQUEST 5
#define ASC_INVALID_COMMAND_OPCODE 0x20
#define SCSISTAT_CHECK_CONDITION 2
#define SRB_FLAGS_DISABLE_AUTOSENSE 0x20
#define SRB_STATUS_AUTOSENSE_VALID 0x80
#define SRB_STATUS_PENDING 0
#define SCSISTAT_GOOD 0
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x500
typedef int BOOLEAN;
typedef uint8_t UCHAR, *PUCHAR;
typedef uint16_t USHORT, *PUSHORT;
typedef uint32_t ULONG, *PULONG;
typedef uint64_t ULONGLONG;
typedef void VOID, *PVOID;
typedef union { ULONGLONG QuadPart; } PHYSICAL_ADDRESS;
#include "nvme.h"
#include "nvmesplit9x.h"
#include "nvmebar.h"
#define min(a, b) ((a) < (b) ? (a) : (b))

/* Windows 2000 DDK srb.h function and completion values. */
enum {
    SRB_FUNCTION_EXECUTE_SCSI = 0x00, SRB_FUNCTION_IO_CONTROL = 0x02,
    SRB_FUNCTION_SHUTDOWN = 0x07, SRB_FUNCTION_ABORT_COMMAND = 0x10,
    SRB_FUNCTION_RESET_BUS = 0x12, SRB_FUNCTION_RESET_DEVICE = 0x13,
    SRB_FUNCTION_FLUSH_QUEUE = 0x15
};
enum {
    SRB_STATUS_SUCCESS = 0x01, SRB_STATUS_ABORTED = 0x02, SRB_STATUS_ABORT_FAILED = 0x03,
    SRB_STATUS_ERROR = 0x04, SRB_STATUS_BUSY = 0x05, SRB_STATUS_INVALID_REQUEST = 0x06,
    SRB_STATUS_NO_DEVICE = 0x08, SRB_STATUS_SELECTION_TIMEOUT = 0x0a, SRB_STATUS_BUS_RESET = 0x0e
};
enum { RequestComplete, NextRequest, BusChangeDetected };
typedef struct _SRB {
    struct _SRB *NextSrb;
    ULONG QueueTag;
    PVOID SrbExtension, SenseInfoBuffer, DataBuffer;
    ULONG SenseInfoBufferLength, SrbFlags, DataTransferLength;
    unsigned SrbStatus, ScsiStatus, PathId, TargetId, Lun, TimeOutValue, Function, completions;
} SCSI_REQUEST_BLOCK, *PSCSI_REQUEST_BLOCK;
typedef struct {
    PSCSI_REQUEST_BLOCK HpNext, *HpIssuedLink, HpAbort;
    ULONG HpStartedMs;
    ULONGLONG HpFirstLba, HpLastLba;
    BOOLEAN HpMutates, HpReplayWrite, HpSuperseded;
    UCHAR HpOpcode, PrpListPage;
    USHORT HpDsmRanges, SplitFirstError, SplitOutstanding;
    ULONG SplitBytes, SplitNextOffset;
    BOOLEAN HpRetired, SplitRead;
} NVME_SRB_EXTENSION, *PNVME_SRB_EXTENSION;

typedef struct {
    PSCSI_REQUEST_BLOCK Srb;
    ULONG Offset, Bytes;
    UCHAR PrpPage, MetaPage;
} NVME_SPLIT_CHILD9X, *PNVME_SPLIT_CHILD9X;

typedef struct {
    ULONG NamespaceId, GoneNsid, NativeLbaShift, NativeFormat, MetaSize, Protection, BlockSize, LbaShift;
    UCHAR BlockShift;
    ULONGLONG NativeSize, SizeInBlocks;
    UCHAR Nguid[16], Eui64[8];
    PSCSI_REQUEST_BLOCK NonTaggedInFlight;
    UCHAR Sense[18];
    BOOLEAN SensePending, PiAct, Thin;
} NVME_LUN, *PNVME_LUN;
typedef struct {
    ULONG QueueSize, QueueId, SubmissionQueueHead, SubmissionQueueTail;
    ULONG CompletionQueueHead, CompletionQueueTail;
    PHYSICAL_ADDRESS SubmissionQueuePhys, CompletionQueuePhys;
    UCHAR SubmissionQueue[16 * NVME_SQ_ENTRY_SIZE], CompletionQueue[16 * NVME_CQ_ENTRY_SIZE];
} NVME_QUEUE, *PNVME_QUEUE;
#ifndef TEST_W9X
#define MSIX_MODE_NONE 0
#define MSIX_MODE_MSIX 2

typedef struct {
    ULONG Mode, Wanted;
    BOOLEAN NoLine, Deferred;
} MSIX_STATE, *PMSIX_STATE;
#endif
typedef struct {
    PSCSI_REQUEST_BLOCK HpHead, HpTail, HpIssued, HpPolling;
    BOOLEAN HpDraining, HpDrainActive, HpDmaStopped, HpRecovering, HpSettingUp, HpTimerSetup;
    BOOLEAN HpSetupFailed, HpSetupFinal, HotPlug, Replaced, Stopped, DumpMode, PollMode, HpSerialize;
    BOOLEAN HpOffline, InitComplete, RemapNoConfig, IdentityHeld, IdentityKnown, HpPortStopped;
    BOOLEAN HpSetupYield, HpCacheWaiting, HpAdminPending, HpNsRetry, HpDeferNext;
    BOOLEAN AerOutstanding, AerLogPending, AerLogInFlight, AerOn, VwcEnabled, VwcPresent;
    BOOLEAN ApstAllowed, ApstSupported, ApstOn, HmbOn, NsChangePending, NsRefresh, NsListBroken;
    BOOLEAN Busy, SyncDone, TimerArmed, PciAvailable;
    ULONG HpAdminStartedUsec, TimerUsec, MissedInterrupts, PollDrainTicks, HpElapsed;
    PSCSI_REQUEST_BLOCK posted, reenter, next_srb;
    unsigned dispatched;
#ifdef TEST_W9X
    ULONG WriteChildren, PostedChildren;
    BOOLEAN TrimEnable, HpRetryHead, HpNamespaces;
    ULONG AerLogTicks, PollWhy;
#else
    MSIX_STATE Msi;
    BOOLEAN MsiIntMasked;
    ULONG MsiEntries, MsiLastEntries, MsiElapsed;
#endif
    UCHAR HpRetireStatus, ControllerSerialNumber[21], ControllerModelNumber[41], ControllerFirmwareRevision[9];
    ULONG HpTimerMs, HpRecoveryUsec, HpGraceUsec, HpSetupUsec, HpSetupStage, HpQueueStage;
    ULONG HpQueuesWanted, HpNsCursor, HpNsCount, HpNsIds[NVMEWIN_MAX_LUNS * 2];
    ULONG HpSetupPreviousTransfer, MaxTransferSizeBytes, HpCacheStartedUsec, HpRetryDelayUsec;
    ULONG HpRetryLeftUsec, HpWrites[NVMEWIN_MAX_LUNS], HpTotalWrites, HpTicks;
    ULONG Version, NsOffCount, NsOff[NVMEWIN_MAX_LUNS], LunCount, PrevLunCount;
    ULONG IoQueuesAllocated, IoQueueCount, IoCapacity, CurrentQueueDepth;
    ULONG PrpListPageBitmap, CurrentPrpListPagesUsed, Oaes, Npss, PowerState, ApstTable[64];
    ULONG HmbEntries, SyncStatus, SyncDw0;
    ULONG MissingNamespace, ChangedNamespace, PciChecks, IntxSetup, Intmc;
/* PCI FIELDS */
    BOOLEAN MissingSerial, MissingModel, ChangedSerial;
    ULONG EmptyNamespace;
    PSCSI_REQUEST_BLOCK XBounceSrb, SplitActiveSrb;
    NVME_SPLIT_CHILD9X SplitChildren[NVME_MAX_QUEUE_SIZE];
    PUCHAR XBounce, SplitBuffer;
    ULONG SplitAfterFlush;
    BOOLEAN SplitEnabled, Sector4K, TransferReported;
    UCHAR MaxDataTransferSizePower;
    ULONG ReportedTransfer, PortTransferBytes, SgListPages;
    ULONGLONG ControllerCapabilities;
    NVME_LUN Luns[NVMEWIN_MAX_LUNS], PrevLuns[NVMEWIN_MAX_LUNS];
    NVME_QUEUE AdminQueue, IoQueues[4];
    PVOID UtilityBuffer;
    PHYSICAL_ADDRESS UtilityBufferPhys;
    ULONG now, callback_stalls, cc, csts, shn_due, enables, disables, shn_requests, delay_us, shn_delay, lose_admin;
    ULONG namespace_count, controller_ids, ns_ids, list_ids, cq_creates, sq_creates, admin_submits;
    ULONG ns_seen[NVMEWIN_MAX_LUNS], complete_at, pending, next, interval;
    ULONG dsm[8];
    ULONGLONG asq, acq;
    PVOID ControllerRegisters;
    NVME_COMMAND command;
    UCHAR pages[2 * NVME_PAGE_SIZE];
} HW_DEVICE_EXTENSION, *PHW_DEVICE_EXTENSION;
#define IoQueue IoQueues[0]
static PHW_DEVICE_EXTENSION active;
typedef enum { ScsiQuerySupportedControlTypes, ScsiStopAdapter, ScsiRestartAdapter } SCSI_ADAPTER_CONTROL_TYPE;
typedef enum { ScsiAdapterControlSuccess, ScsiAdapterControlUnsuccessful } SCSI_ADAPTER_CONTROL_STATUS;
typedef struct { BOOLEAN SupportedTypeList[3]; } *PSCSI_SUPPORTED_CONTROL_TYPE_LIST;
static BOOLEAN NvmeResetForPort(PHW_DEVICE_EXTENSION);
static VOID NvmeStopForPort(PHW_DEVICE_EXTENSION);
VOID NvmeArmHotPlug(PHW_DEVICE_EXTENSION);
VOID NvmeArmWatchdog(PHW_DEVICE_EXTENSION);
VOID NvmeNextRequest(PHW_DEVICE_EXTENSION);
VOID ScsiSetSense(PHW_DEVICE_EXTENSION, PSCSI_REQUEST_BLOCK, UCHAR, UCHAR, UCHAR);
BOOLEAN HwStartIo(PVOID, PSCSI_REQUEST_BLOCK);
VOID NvmeBeginRecovery(PHW_DEVICE_EXTENSION);
BOOLEAN NvmeAdminSync(PHW_DEVICE_EXTENSION, PNVME_COMMAND, ULONG);
VOID NvmeCompleteSrb(PHW_DEVICE_EXTENSION, PSCSI_REQUEST_BLOCK);
static BOOLEAN NvmeMatchNamespaces(PHW_DEVICE_EXTENSION);
#ifdef TEST_W9X
static VOID NvmeTrackIssued(PHW_DEVICE_EXTENSION, PSCSI_REQUEST_BLOCK);
VOID NvmeTrackWrite(PHW_DEVICE_EXTENSION, PSCSI_REQUEST_BLOCK);
static VOID NvmeCompleteSplitChild9x(PHW_DEVICE_EXTENSION, USHORT, USHORT);
static ULONG NvmeSrbTimeLeft(PSCSI_REQUEST_BLOCK, ULONG);
static PSCSI_REQUEST_BLOCK NvmeTakeHeldRequest(PHW_DEVICE_EXTENSION);
#endif
/* DRIVER INSERT */
static VOID ScsiPortNotification(int kind, PHW_DEVICE_EXTENSION d, PSCSI_REQUEST_BLOCK srb)
{
    if (kind == RequestComplete) {
        assert(++srb->completions == 1);
        if (d->reenter) {
            PSCSI_REQUEST_BLOCK nested = d->reenter;
            d->reenter = NULL;
            assert(HwStartIo(d, nested));
        }
    } else if (kind == NextRequest) {
        ++d->next;
        if (d->next_srb) {
            PSCSI_REQUEST_BLOCK next = d->next_srb;
            d->next_srb = NULL;
            assert(HwStartIo(d, next));
        }
    }
}
static VOID ScsiPortStallExecution(ULONG usec)
{
    active->now += usec;
    active->callback_stalls += usec;
}
static ULONG identity_rejections;
/* PCI MODEL */
static VOID NvmeRequestTimer(PHW_DEVICE_EXTENSION d, ULONG usec)
{
    if (d->TimerArmed) return;
    d->TimerArmed = TRUE;
    d->interval = d->TimerUsec = usec;
}
#ifndef TEST_W9X
static VOID NvmeRunHeldRequest(PHW_DEVICE_EXTENSION d, BOOLEAN from_isr)
{ (void)d; (void)from_isr; assert(0); }
static VOID NvmeHotPlugCheck(PHW_DEVICE_EXTENSION d) { (void)d; assert(0); }
#else
static VOID NvmeHotPlugCheck(PHW_DEVICE_EXTENSION d, BOOLEAN polled) { (void)d; (void)polled; }
static VOID NvmeControllerGone(PHW_DEVICE_EXTENSION d) { NvmeBeginRecovery(d); }
#endif
static VOID NvmeEnterPollMode(PHW_DEVICE_EXTENSION d) { (void)d; assert(0); }
static VOID NvmeStopForPort(PHW_DEVICE_EXTENSION d)
{ (void)d; assert(0); }
static BOOLEAN NvmeVmdRestore(PHW_DEVICE_EXTENSION d) { (void)d; return TRUE; }
static BOOLEAN NvmeProcessIoCompletion(PHW_DEVICE_EXTENSION d)
{
    PSCSI_REQUEST_BLOCK s = d->posted;
#ifdef TEST_W9X
    if (d->PostedChildren) {
        ULONG completed = d->PostedChildren;
        d->PostedChildren = 0;
        for (ULONG i = 0; i < d->WriteChildren; i++) {
            if (completed & (1U << i)) {
                d->CurrentQueueDepth--;
                NvmeCompleteSplitChild9x(d, NVME_SPLIT_CID_BASE | i, NVME_SC_SUCCESS);
            }
        }
        return TRUE;
    }
    if (s && d->CurrentQueueDepth) d->CurrentQueueDepth--;
#endif
    if (!s) return FALSE;
    d->posted = NULL;
    s->SrbStatus = SRB_STATUS_SUCCESS;
    NvmeCompleteSrb(d, s);
    if (d->Busy
#ifdef TEST_W9X
        && d->SplitActiveSrb == NULL
#endif
       ) {
        d->Busy = FALSE;
        NvmeNextRequest(d);
    }
    return TRUE;
}
static VOID NvmeEnableInterrupts(PHW_DEVICE_EXTENSION d)
{ assert(d->InitComplete && d->PciAvailable); ++d->IntxSetup; }
#ifndef TEST_W9X
typedef VOID (*MSIX_INT_MASK)(PVOID context, BOOLEAN masked);

static inline BOOLEAN MsixFallBack(PMSIX_STATE s) { (void)s; return FALSE; }
static inline VOID MsixToIntx(PMSIX_STATE s) { (void)s; }
static inline BOOLEAN MsixDeferredExpired(PMSIX_STATE s, ULONG elapsed)
{ (void)s; (void)elapsed; return FALSE; }
static inline BOOLEAN MsixWatchdogMissed(ULONG mode, BOOLEAN found, ULONG entries, PULONG last_entries)
{
    BOOLEAN moved = entries != *last_entries;
    *last_entries = entries;
    return found && (mode == MSIX_MODE_NONE || !moved);
}
static inline BOOLEAN MsixResync(PMSIX_STATE s, BOOLEAN masked, MSIX_INT_MASK int_mask)
{ (void)s; (void)masked; (void)int_mask; return FALSE; }
static inline VOID MsixModeChanged(PMSIX_STATE s, ULONG old_mode, BOOLEAN masked, MSIX_INT_MASK int_mask)
{ (void)s; (void)old_mode; (void)masked; (void)int_mask; }
static inline VOID NvmeMsiModeChanged(PHW_DEVICE_EXTENSION d, ULONG old_mode)
{ MsixModeChanged(&d->Msi, old_mode, d->MsiIntMasked, NULL); }
static inline VOID NvmeMsiArmHeld(PHW_DEVICE_EXTENSION d) { (void)d; }
static inline VOID NvmeMsiEnable(PHW_DEVICE_EXTENSION d) { (void)d; }
static inline VOID NvmeIntxGate(PHW_DEVICE_EXTENSION d) { (void)d; }
#endif
/* Some shared recovery functions use the NT branch in both bench builds. */
static inline BOOLEAN NvmeMsiResync(PHW_DEVICE_EXTENSION d)
{
#ifdef TEST_W9X
    (void)d;
    return FALSE;
#else
    return MsixResync(&d->Msi, d->MsiIntMasked, NULL);
#endif
}
static VOID WritePciConfigDword(PHW_DEVICE_EXTENSION d, ULONG offset, ULONG value)
{
    assert(NVME_RECOVERY_PCI(d));
    assert(offset == PCI_BASE_ADDRESS_0 || offset == PCI_BASE_ADDRESS_1);
    config[offset / 4] = value;
    ++writes;
}
static ULONG NvmeReadReg32(PHW_DEVICE_EXTENSION d, ULONG offset)
{
    if (offset == NVME_REG_CC) return d->cc;
    assert(offset == NVME_REG_CSTS);
    return d->csts | (d->shn_due && d->now >= d->shn_due ? NVME_CSTS_SHST_COMPLETE : 0);
}
static ULONGLONG NvmeReadReg64(PHW_DEVICE_EXTENSION d, ULONG offset)
{
    if (offset == NVME_REG_ASQ) return d->asq;
    assert(offset == NVME_REG_ACQ);
    return d->acq;
}
static VOID NvmeWriteReg64(PHW_DEVICE_EXTENSION d, ULONG offset, ULONGLONG value)
{
    if (offset == NVME_REG_ASQ) d->asq = value;
    else { assert(offset == NVME_REG_ACQ); d->acq = value; }
}
static VOID NvmeWriteReg32(PHW_DEVICE_EXTENSION d, ULONG offset, ULONG value)
{
    if (offset == NVME_REG_INTMC) { assert(value == 1); ++d->Intmc; return; }
    if (offset == NVME_REG_INTMS || offset == NVME_REG_AQA) return;
    assert(offset == NVME_REG_CC);
    if (!(d->cc & NVME_CC_ENABLE) && (value & NVME_CC_ENABLE)) {
        d->enables++;
        d->csts = NVME_CSTS_RDY;
    }
    if (!(d->cc & NVME_CC_SHN_MASK) && (value & NVME_CC_SHN_MASK)) {
        d->shn_due = d->now + d->shn_delay;
        d->shn_requests++;
    }
    d->cc = value;
}
static BOOLEAN NvmeSanitizeController(PHW_DEVICE_EXTENSION d)
{
    if (d->cc & NVME_CC_ENABLE) {
        if (d->shn_due) assert(d->now >= d->shn_due);
        d->disables++;
    }
    d->cc = d->csts = d->shn_due = d->pending = 0;
    d->asq = d->acq = 0;
    return TRUE;
}
static BOOLEAN NvmeSubmitCommand(PHW_DEVICE_EXTENSION d, PNVME_QUEUE q, PNVME_COMMAND cmd)
{
    assert(!d->pending && q == &d->AdminQueue && cmd->CDW0.Fields.CommandId == ADMIN_CID_SYNC);
    d->command = *cmd;
    d->pending = TRUE;
    d->complete_at = d->now + d->delay_us;
    d->admin_submits++;
    if (d->admin_submits == d->lose_admin) d->complete_at = UINT32_MAX;
    return TRUE;
}
static BOOLEAN NvmeProcessAdminCompletion(PHW_DEVICE_EXTENSION d)
{
    if (!d->pending || d->now < d->complete_at) return FALSE;
    NVME_COMMAND *cmd = &d->command;
    void *page = (void *)(uintptr_t)cmd->PRP1;
    assert(!d->SyncDone);
    switch (cmd->CDW0.Fields.Opcode) {
    case NVME_ADMIN_IDENTIFY:
        switch (cmd->CDW10) {
        case NVME_CNS_CONTROLLER: {
            PNVME_IDENTIFY_CONTROLLER id = page;
            if (!d->MissingSerial) memcpy(id->SerialNumber, d->ControllerSerialNumber, 20);
            if (d->ChangedSerial) id->SerialNumber[0] = 'Z';
            if (!d->MissingModel) memcpy(id->ModelNumber, d->ControllerModelNumber, 40);
            id->MaxDataTransferSize = 4;
            id->NumberOfNamespaces = d->namespace_count;
            ++d->controller_ids;
            break;
        }
        case NVME_CNS_ACTIVE_NS:
            for (ULONG i = 0; i < d->namespace_count; ++i) ((PULONG)page)[i] = i + 1;
            ++d->list_ids;
            break;
        default:
            assert(cmd->CDW10 == NVME_CNS_NAMESPACE && cmd->NSID && cmd->NSID <= d->namespace_count);
            if (cmd->NSID != d->EmptyNamespace) {
                PNVME_IDENTIFY_NAMESPACE ns = page;
                ns->NamespaceSize = 1234;
                ns->LbaFormats[0].LbaDataSize = 9;
                if (cmd->NSID != d->MissingNamespace) {
                    ns->Eui64[0] = d->PrevLuns[cmd->NSID - 1].Eui64[0];
                    ns->Nguid[0] = cmd->NSID == d->ChangedNamespace ?
                                   2 : d->PrevLuns[cmd->NSID - 1].Nguid[0];
                }
            }
            ++d->ns_seen[cmd->NSID - 1];
            ++d->ns_ids;
            break;
        }
        break;
    case NVME_ADMIN_CREATE_CQ: ++d->cq_creates; break;
    case NVME_ADMIN_CREATE_SQ: ++d->sq_creates; break;
    case NVME_ADMIN_SET_FEATURES:
        if (cmd->CDW10 == NVME_FEAT_NUM_QUEUES) d->SyncDw0 = 0x30003;
        break;
    case NVME_ADMIN_GET_FEATURES: d->SyncDw0 = 1; break;
    default: assert(0);
    }
    d->SyncDone = TRUE;
    d->pending = FALSE;
    return TRUE;
}
static PHYSICAL_ADDRESS GetPrpListPagePhysical(PHW_DEVICE_EXTENSION d, UCHAR index)
{ return (PHYSICAL_ADDRESS){ (uintptr_t)(d->pages + index * NVME_PAGE_SIZE) }; }
static PVOID GetPrpListPageVirtual(PHW_DEVICE_EXTENSION d, UCHAR index)
{ assert(index == 3); return d->dsm; }
static PNVME_QUEUE NvmeIoQueue(PHW_DEVICE_EXTENSION d, ULONG i) { return &d->IoQueues[i]; }
static VOID NvmeResetIoQueues(PHW_DEVICE_EXTENSION d, BOOLEAN clear) { (void)d; assert(clear); }
static BOOLEAN NvmeRefreshCapabilities(PHW_DEVICE_EXTENSION d)
{ d->Version = 0x10400; return TRUE; }
#ifdef TEST_W9X
static VOID NvmeSetSenseFromStatus(PHW_DEVICE_EXTENSION d, PSCSI_REQUEST_BLOCK s, USHORT status)
{
    (void)d;
    assert(status != NVME_SC_SUCCESS);
    s->SrbStatus = SRB_STATUS_ERROR;
}

static BOOLEAN NvmeSubmitBounceChild9x(PHW_DEVICE_EXTENSION d, PSCSI_REQUEST_BLOCK s, PNVME_SPLIT_CHILD9X child)
{
    (void)d; (void)s; (void)child;
    assert(!"Unexpected bounce continuation");
    return FALSE;
}

static VOID NvmeSubmitSplitAfterFlush9x(PHW_DEVICE_EXTENSION d)
{
    d->SplitAfterFlush++;
}
#endif
static VOID NvmeApplyController(PHW_DEVICE_EXTENSION d, PNVME_IDENTIFY_CONTROLLER id)
{
    (void)id;
    d->VwcPresent = d->ApstAllowed = d->ApstSupported = TRUE;
    d->Npss = d->HmbEntries = 1;
}
static BOOLEAN NvmeSetPowerState(PHW_DEVICE_EXTENSION d, UCHAR power)
{
    NVME_COMMAND cmd = {0};
    cmd.CDW0.Fields.Opcode = NVME_ADMIN_SET_FEATURES;
    cmd.CDW10 = NVME_FEAT_POWER_MGMT;
    cmd.CDW11 = power;
    return NvmeAdminSync(d, &cmd, NVMEWIN_ADMIN_TIMEOUT_MS);
}
static BOOLEAN NvmeEnableHmb(PHW_DEVICE_EXTENSION d)
{
    NVME_COMMAND cmd = {0};
    cmd.CDW0.Fields.Opcode = NVME_ADMIN_SET_FEATURES;
    cmd.CDW10 = NVME_FEAT_HMB;
    return d->HmbOn = NvmeAdminSync(d, &cmd, NVMEWIN_ADMIN_TIMEOUT_MS);
}
static VOID NvmeSubmitAer(PHW_DEVICE_EXTENSION d) { assert(d->InitComplete && !d->pending); }
static BOOLEAN NvmeCanQueueSrb(PSCSI_REQUEST_BLOCK s) { return s->Function == SRB_FUNCTION_EXECUTE_SCSI; }
static VOID NvmeFlushHeldLun(PHW_DEVICE_EXTENSION d, PSCSI_REQUEST_BLOCK s) { (void)d; (void)s; assert(0); }
static BOOLEAN ScsiError(PHW_DEVICE_EXTENSION d, PSCSI_REQUEST_BLOCK s, UCHAR status)
{ s->SrbStatus = status; NvmeCompleteSrb(d, s); return TRUE; }
static BOOLEAN ScsiSuccess(PHW_DEVICE_EXTENSION d, PSCSI_REQUEST_BLOCK s)
{ return ScsiError(d, s, SRB_STATUS_SUCCESS); }
static BOOLEAN ScsiBusy(PHW_DEVICE_EXTENSION d, PSCSI_REQUEST_BLOCK s)
{ return ScsiError(d, s, SRB_STATUS_BUSY); }
#ifdef TEST_W9X
static void issue_write(PHW_DEVICE_EXTENSION d, PSCSI_REQUEST_BLOCK s)
{
    PNVME_SRB_EXTENSION ext = s->SrbExtension;
    NvmeTrackIssued(d, s);
    NvmeTrackWrite(d, s);
    ext->HpOpcode = NVME_CMD_WRITE;
    ext->HpMutates = TRUE;
    s->SrbStatus = SRB_STATUS_PENDING;
    d->Luns[0].NonTaggedInFlight = s;
    d->CurrentQueueDepth = d->WriteChildren ? d->WriteChildren : 1;
    if (d->WriteChildren || d->HpSerialize || d->HpDraining) d->Busy = TRUE;
    if (d->WriteChildren) {
        d->SplitActiveSrb = s;
        ext->SplitBytes = s->DataTransferLength;
        ext->SplitOutstanding = (USHORT)d->WriteChildren;
        for (ULONG i = 0; i < d->WriteChildren; i++) {
            PNVME_SPLIT_CHILD9X child = &d->SplitChildren[i];
            child->Srb = s;
            child->Offset = i * 128 * 1024;
            child->Bytes = 128 * 1024;
            child->PrpPage = child->MetaPage = 0xFF;
        }
    }
    NvmeArmWatchdog(d);
}
#endif
static BOOLEAN NvmeDispatchSrb(PVOID d, PSCSI_REQUEST_BLOCK s, BOOLEAN poll)
{
    PHW_DEVICE_EXTENSION dev = d;
#ifdef TEST_W9X
    if (!poll) {
        PNVME_SRB_EXTENSION ext = s->SrbExtension;
        assert(dev->InitComplete && !dev->Stopped && !dev->HpRecovering && dev->HpDrainActive);
        assert(ext->HpReplayWrite && s->DataTransferLength);
        ++dev->dispatched;
        issue_write(dev, s);
        return TRUE;
    }
#endif
    assert(dev->InitComplete && !dev->Stopped && !dev->HpRecovering && poll);
    ++dev->dispatched;
    return ScsiSuccess(d, s);
}
/* DRIVER INSERT */
static void init_controller(HW_DEVICE_EXTENSION *d, ULONG namespaces)
{
    memset(d, 0, sizeof(*d));
#ifndef TEST_W9X
    d->Msi.Mode = d->Msi.Wanted = MSIX_MODE_NONE;
#endif
    active = d;
    d->HotPlug = d->IdentityKnown = d->InitComplete = TRUE;
    d->namespace_count = d->LunCount = namespaces;
    for (ULONG i = 0; i < namespaces; ++i) {
        d->Luns[i].NamespaceId = i + 1;
        d->Luns[i].NativeSize = 1234;
        d->Luns[i].NativeLbaShift = d->Luns[i].BlockShift = 9;
        d->Luns[i].BlockSize = 512;
    }
    d->ControllerSerialNumber[0] = 'A';
    d->ControllerModelNumber[0] = 'B';
    d->cc = NVME_CC_ENABLE;
    d->csts = NVME_CSTS_RDY;
    d->AdminQueue.QueueSize = 16;
    d->AdminQueue.SubmissionQueuePhys.QuadPart = 0x1000;
    d->AdminQueue.CompletionQueuePhys.QuadPart = 0x2000;
    d->IoQueuesAllocated = 4;
    for (ULONG i = 0; i < d->IoQueuesAllocated; ++i) {
        d->IoQueues[i].QueueId = i + 1;
        d->IoQueues[i].QueueSize = 16;
    }
    d->UtilityBuffer = d->pages;
    d->UtilityBufferPhys.QuadPart = (uintptr_t)d->pages;
    d->PciAvailable = TRUE;
    d->ControllerRegisters = d; /* Non-NULL denotes the existing mapping. */
    d->delay_us = 8000;
    d->shn_delay = 80000;
}

static void discover_pci(HW_DEVICE_EXTENSION *d)
{
    config[command] |= PCI_ENABLE_MEMORY_SPACE;
#ifdef TEST_W9X
    assert(NvmeProbeRecoveryPci(d));
#endif
    NvmeSavePciIdentity(d);
}

static void init(HW_DEVICE_EXTENSION *d, ULONG namespaces)
{
    init_controller(d, namespaces);
    init_pci(d, FALSE);
    discover_pci(d);
}

static void tick(HW_DEVICE_EXTENSION *d, ULONG elapsed)
{
    ULONG limit = d->HpAdminPending ? NVMEWIN_HOTPLUG_ADMIN_STALL_USEC : NVMEWIN_HOTPLUG_TICK_STALL_USEC;
    d->now += elapsed;
    d->HpTimerMs += elapsed / 1000;
    d->callback_stalls = 0;
    NvmeRecoverDrop(d, elapsed);
    assert(d->callback_stalls <= limit);
}

static void slow_reattach(ULONG namespaces, BOOLEAN power_cycled, BOOLEAN reset_during_setup, ULONG delay)
{
    HW_DEVICE_EXTENSION d;
    NVME_SRB_EXTENSION ext = {0}, retry_ext = {0};
    SCSI_REQUEST_BLOCK srb = {.SrbExtension = &ext, .TimeOutValue = 10};
    SCSI_REQUEST_BLOCK retry = {.SrbExtension = &retry_ext, .TimeOutValue = 10};
    init(&d, namespaces);
    d.delay_us = delay;
    NvmeTrackIssued(&d, &srb);
    ext.HpOpcode = NVME_CMD_WRITE;
    NvmeTrackWrite(&d, &srb);
    if (power_cycled) d.cc = d.csts = 0;
    NvmeBeginRecovery(&d);
    tick(&d, 100000);
    if (!power_cycled) {
        assert(d.shn_requests == 1 && !d.disables && d.HpCacheWaiting && (d.cc & NVME_CC_ENABLE));
        assert(!HwResetBus(&d, 0) && srb.completions == 0);
        for (int i = 0; i < 7; ++i) {
            tick(&d, 10000);
            assert(!d.disables && d.HpCacheWaiting && !d.enables);
        }
        tick(&d, 10000);
        assert(d.disables == 1);
    }
    assert(d.enables == 1 && d.HpSetupStage && d.HpAdminPending);
    if (reset_during_setup) {
        ULONG submissions = d.admin_submits;
        assert(HwResetBus(&d, 0));
        assert(srb.completions == 1 && srb.SrbStatus == SRB_STATUS_BUS_RESET);
        assert(d.HpRecovering && d.HpAdminPending && d.admin_submits == submissions);
        assert(HwStartIo(&d, &retry));
        assert(d.HpHead == &retry && !retry.completions);
    }
    for (int i = 0; d.HpRecovering && i < 200; ++i) tick(&d, 10000);
    assert(d.InitComplete && !d.HpOffline && !d.HpSetupStage && !d.HpAdminPending);
    assert(d.enables == 1 && d.disables == (ULONG)!power_cycled);
    assert(d.controller_ids == 1 && d.list_ids == 1 && d.ns_ids == namespaces);
    assert(d.cq_creates == 4 && d.sq_creates == 4 && d.HmbOn && d.ApstOn);
    for (ULONG i = 0; i < namespaces; ++i) assert(d.ns_seen[i] == 1 && d.Luns[i].NamespaceId == i + 1);
    if (reset_during_setup) assert(d.HpHead == &retry && !retry.completions);
    else assert(d.HpHead == &srb && !srb.completions && ext.HpReplayWrite);
    printf("%u namespaces, %u us admin latency, %s, %u ms nominal: reattached with one enable\n", namespaces, delay,
           power_cycled ? "power cycle" : "delayed SHST and HwResetBus", d.now / 1000);
}

static void final_tick(void)
{
    HW_DEVICE_EXTENSION d;
    NVME_SRB_EXTENSION ext = {0};
    SCSI_REQUEST_BLOCK s = {.SrbExtension = &ext, .TimeOutValue = 10};
    init(&d, 1);
    d.csts = d.cc = d.delay_us = 0;
    NvmeTrackIssued(&d, &s);
    ext.HpOpcode = NVME_CMD_WRITE;
    NvmeTrackWrite(&d, &s);
    NvmeBeginRecovery(&d);
    d.HpRecoveryUsec = NVMEWIN_HOTPLUG_GRACE_USEC - 10000;
    tick(&d, 10000);
    assert(d.InitComplete && s.completions == 1 && s.SrbStatus == SRB_STATUS_BUS_RESET);
    puts("Final-tick success retires old work with BUS_RESET");
}

static void supersede(unsigned length, unsigned flags, BOOLEAN no_buffer)
{
    HW_DEVICE_EXTENSION d;
    unsigned char sense[24];
    memset(sense, 0xa5, sizeof(sense));
    NVME_SRB_EXTENSION old = {0}, next = {0}, dsm = {0};
    SCSI_REQUEST_BLOCK w = {.SrbExtension = &old, .SenseInfoBuffer = no_buffer ? NULL : sense,
                           .SenseInfoBufferLength = length, .SrbFlags = flags};
    SCSI_REQUEST_BLOCK n = {.SrbExtension = &next};
    SCSI_REQUEST_BLOCK u = {.SrbExtension = &dsm};
    init(&d, 1);
    NvmeTrackIssued(&d, &w);
    old.HpOpcode = NVME_CMD_WRITE;
    old.HpFirstLba = 50;
    old.HpLastLba = 55;
    NvmeTrackWrite(&d, &w);
    NvmeTrackIssued(&d, &n);
    next.HpOpcode = NVME_CMD_WRITE;
    next.HpFirstLba = 49;
    next.HpLastLba = 51;
    next.HpMutates = TRUE;
    NvmeTrackWrite(&d, &n);
    n.SrbStatus = SRB_STATUS_ERROR;
    NvmeCompleteSrb(&d, &n);
    assert(!old.HpSuperseded);
    NvmeTrackIssued(&d, &u);
    dsm.HpOpcode = NVME_CMD_DSM;
    dsm.HpMutates = TRUE;
    dsm.PrpListPage = 3;
    dsm.HpDsmRanges = 2;
    d.dsm[1] = 2; d.dsm[2] = 1;
    d.dsm[5] = 2; d.dsm[6] = 56;
    NvmeMarkSuperseded(&d, &u);
    assert(!old.HpSuperseded);
    d.dsm[6] = 55;
    NvmeMarkSuperseded(&d, &u);
    assert(old.HpSuperseded);
    u.SrbStatus = SRB_STATUS_SUCCESS;
    NvmeCompleteSrb(&d, &u);
    w.SrbStatus = SRB_STATUS_BUS_RESET;
    NvmeCompleteSrb(&d, &w);
    assert(w.completions == 1);
    if (!no_buffer && length >= 14 && !(flags & SRB_FLAGS_DISABLE_AUTOSENSE)) {
        unsigned expected_length = length < 18 ? length : 18;
        unsigned char expected[18] = {0x70, 0, 0x05, 0, 0, 0, 0, expected_length - 8,
                                      0, 0, 0, 0, 0x20, 0};
        assert(w.SrbStatus == 0x84);
        assert(w.ScsiStatus == 2 && w.SenseInfoBufferLength == expected_length);
        assert(memcmp(sense, expected, expected_length) == 0);
        for (unsigned i = length; i < sizeof(sense); ++i) assert(sense[i] == 0xa5);
    } else {
        assert(w.SrbStatus == 0x06 && w.ScsiStatus == 0);
        assert(w.SenseInfoBufferLength == 0 && !d.Luns[0].SensePending);
        for (unsigned i = 0; i < sizeof(sense); ++i) assert(sense[i] == 0xa5);
    }
}

static void drain_reentry(void)
{
    HW_DEVICE_EXTENSION d;
    NVME_SRB_EXTENSION old_ext = {0}, new_ext = {0};
    SCSI_REQUEST_BLOCK old_srb = {.SrbExtension = &old_ext, .TimeOutValue = 10};
    SCSI_REQUEST_BLOCK new_srb = {.SrbExtension = &new_ext, .TimeOutValue = 10};
    init(&d, 1);
    d.csts = 0; /* readable BAR, RDY dropped */
    d.TimerUsec = NVMEWIN_WATCHDOG_USEC;
    NvmeTrackIssued(&d, &old_srb);
    d.posted = &old_srb;
    d.reenter = &new_srb;
    NvmeTimer(&d);
    assert(d.HpRecovering && d.Stopped && d.TimerArmed);
    assert(d.HpHead == &new_srb && !new_srb.completions);
    assert(old_srb.completions == 1 && d.next == 0 && d.callback_stalls == 0);
    assert(d.admin_submits == 0 && d.enables == 0);
    puts("Readable BAR drain accepts posted CQE; re-entrant I/O held with zero stalls");
}

static void restart(void)
{
    HW_DEVICE_EXTENSION d;
    SCSI_REQUEST_BLOCK queued = {0};
    init(&d, 1);
    d.HpPortStopped = d.HpOffline = d.Stopped = TRUE;
    d.InitComplete = FALSE;
    d.cc = 0;
    d.csts = UINT32_MAX;
    d.HpRetryLeftUsec = NVMEWIN_HOTPLUG_USEC;
    assert(HwAdapterControl(&d, ScsiRestartAdapter, NULL) == ScsiAdapterControlUnsuccessful);
    assert(!d.HpPortStopped && d.TimerArmed && d.TimerUsec == NVMEWIN_HOTPLUG_USEC);
    NvmeTimer(&d);
    assert(d.HpRecovering && d.TimerArmed);
    d.csts = 0;
    for (int i = 0; d.HpRecovering && i < 100; ++i) tick(&d, 10000);
    assert(d.InitComplete && !d.Stopped && !d.HpOffline && d.next == 1);

    init(&d, 1);
    d.HpPortStopped = d.HpOffline = d.Stopped = TRUE;
    d.InitComplete = FALSE;
    d.cc = d.csts = d.delay_us = 0;
    d.next_srb = &queued;
    assert(HwAdapterControl(&d, ScsiRestartAdapter, NULL) == ScsiAdapterControlSuccess);
    assert(d.dispatched == 1 && queued.completions == 1);
#ifdef TEST_W9X
    assert(!d.TimerArmed);
#else
    assert(d.TimerArmed);
#endif
    puts("Restart failure arms retry; a successful restart delivers port-queued I/O");
}

static void reset_and_abort(ULONG shn_delay)
{
    HW_DEVICE_EXTENSION d;
    NVME_SRB_EXTENSION outstanding = {0}, held = {0};
    SCSI_REQUEST_BLOCK write = {.SrbExtension = &outstanding};
    SCSI_REQUEST_BLOCK pending = {.SrbExtension = &held, .TimeOutValue = 10};
    SCSI_REQUEST_BLOCK abort = {.NextSrb = &write, .Function = SRB_FUNCTION_ABORT_COMMAND};
    SCSI_REQUEST_BLOCK abort_held = {.NextSrb = &pending, .Function = SRB_FUNCTION_ABORT_COMMAND};
    init(&d, 1);
    d.shn_delay = shn_delay;
    NvmeTrackIssued(&d, &write);
    outstanding.HpOpcode = NVME_CMD_WRITE;
    NvmeTrackWrite(&d, &write);
    assert(HwStartIo(&d, &abort) && abort.SrbStatus == SRB_STATUS_ABORT_FAILED);
    assert(abort.completions == 1 && write.completions == 0);
    BOOLEAN fast = shn_delay < NVMEWIN_HOTPLUG_SETUP_USEC;
    assert(HwResetBus(&d, 0) == fast);
    assert(d.callback_stalls == NVMEWIN_HOTPLUG_SETUP_USEC && d.TimerArmed);
    assert(d.HpCacheWaiting == !fast && d.disables == (ULONG)fast);
    assert(write.completions == (unsigned)fast);
    if (!fast) {
        tick(&d, 10000);
        assert(d.disables == 1 && HwResetBus(&d, 0));
        assert(write.completions == 1);
    }
    assert(write.SrbStatus == SRB_STATUS_BUS_RESET);
    assert(HwStartIo(&d, &pending) && d.HpHead == &pending);
    assert(HwStartIo(&d, &abort_held) && abort_held.SrbStatus == SRB_STATUS_SUCCESS);
    assert(pending.SrbStatus == SRB_STATUS_ABORTED && pending.completions == 1 && !d.HpHead);
    printf("SHST %u us: first reset %s; issued and held abort responses verified\n",
           shn_delay, fast ? "acknowledged" : "deferred");
}

static void lost_command(void)
{
    HW_DEVICE_EXTENSION d;
    init(&d, 2);
    d.cc = d.csts = 0;
    d.lose_admin = 1;
    NvmeBeginRecovery(&d);
    tick(&d, 100000);
    assert(d.HpAdminPending && d.admin_submits == 1);
    while (d.HpAdminPending) {
        assert(d.HpRecoveryUsec < 800000 && d.admin_submits == 1);
        tick(&d, 10000);
    }
    assert(d.HpSetupFailed && !d.HpSetupStage && d.enables == 1);
    for (int i = 0; d.HpRecovering && i < 100; ++i) tick(&d, 10000);
    assert(d.InitComplete && d.enables == 2 && d.disables == 1 && d.controller_ids == 1);
    assert(d.HpRecoveryUsec < NVMEWIN_HOTPLUG_GRACE_USEC);
    puts("Lost admin CID times out across ticks; one confirmed disable before reissue");
}

static void return_identity(BOOLEAN saved_serial, BOOLEAN serial, BOOLEAN model,
                            BOOLEAN nsid_present, BOOLEAN replacement)
{
    HW_DEVICE_EXTENSION d;
    init(&d, 1);
    d.csts = d.cc = d.delay_us = 0;
    d.Luns[0].Nguid[0] = 1;
    if (!saved_serial) d.ControllerSerialNumber[0] = 0;
    d.MissingSerial = !serial;
    d.MissingModel = !model;
    d.MissingNamespace = nsid_present ? 0 : 1;
    d.ChangedNamespace = replacement ? 1 : 0;
    NvmeBeginRecovery(&d);
    if (replacement) d.HpRecoveryUsec = NVMEWIN_HOTPLUG_GRACE_USEC - 10000;
    tick(&d, 10000);
    if (saved_serial && serial && model && nsid_present && !replacement) {
        assert(d.InitComplete && d.cq_creates == 4 && !d.IdentityHeld);
    } else {
        assert(d.Stopped && !d.InitComplete && !d.cq_creates && d.IdentityHeld);
        assert(d.Replaced == replacement);
        if (!replacement && saved_serial) {
            d.MissingSerial = d.MissingModel = FALSE;
            d.MissingNamespace = 0;
            tick(&d, 10000);
            assert(d.InitComplete && !d.IdentityHeld);
        }
    }
}

static void incomplete_namespace(BOOLEAN hole, BOOLEAN final)
{
    HW_DEVICE_EXTENSION d;
    init(&d, 1);
    identity_rejections = 0;
    d.csts = d.cc = d.delay_us = 0;
    if (hole) {
        d.Luns[0].GoneNsid = d.Luns[0].NamespaceId;
        d.Luns[0].NamespaceId = 0;
        d.Luns[0].Eui64[0] = 1;
    } else {
        d.Luns[0].Nguid[0] = 1;
    }
    d.MissingNamespace = 1;
#ifdef TEST_W9X
    d.HpPciWriteRefused = TRUE;
#endif
    NvmeBeginRecovery(&d);
#ifdef TEST_W9X
    assert(!d.HpPciWriteRefused);
#endif
    if (final) d.HpRecoveryUsec = NVMEWIN_HOTPLUG_GRACE_USEC - 10000;
    tick(&d, 10000);
    assert(!d.Replaced && !d.InitComplete && !d.cq_creates && d.ns_ids == 1);
    if (final) {
        assert(d.HpOffline && !d.HpRecovering && identity_rejections == 1);
    } else {
        assert(d.HpRecovering && d.HpSetupYield && d.HpSetupStage == HpStartIdentify);
        tick(&d, 10000);
        assert(d.HpSetupYield && d.HpSetupStage == HpStartIdentify && d.ns_ids == 2);
        assert(d.enables == 1 && !d.disables);
        d.MissingNamespace = 0;
        tick(&d, 10000);
        assert(d.InitComplete && !d.HpRecovering && d.Luns[0].NamespaceId == 1);
    }
}

static void empty_identify_page(BOOLEAN final)
{
    HW_DEVICE_EXTENSION d;
    init(&d, 1);
    identity_rejections = 0;
    d.csts = d.cc = d.delay_us = 0;
    d.EmptyNamespace = 1;
    NvmeBeginRecovery(&d);
    if (final) d.HpRecoveryUsec = NVMEWIN_HOTPLUG_GRACE_USEC - 10000;
    tick(&d, 10000);
    assert(!d.Replaced && !d.InitComplete && !d.cq_creates);
    if (final) {
        assert(d.ns_ids == 1 && identity_rejections == 1);
        assert(d.HpOffline);
    } else {
        assert(d.ns_ids == 2 && d.HpNsRetry && d.HpSetupYield && d.HpRecovering);
        d.EmptyNamespace = 0;
        tick(&d, 10000);
        assert(d.ns_ids == 3 && d.InitComplete && d.Luns[0].NamespaceId == 1);
    }
}

enum pci_fallback {
    ZeroDsn, OnesDsn, MalformedChain, CutOffChain, FailedBaseRead, ReservedSelector
};

static void pci_fallback(enum pci_fallback fault)
{
    enum { Resume, Restart, CheckState } entry;
    for (entry = Resume; entry <= CheckState; ++entry) {
        for (int replaced = 0; replaced < 2; ++replaced) {
            HW_DEVICE_EXTENSION d;
            BOOLEAN accepted;
            ULONG id;

            init_controller(&d, 1);
            d.Luns[0].Nguid[0] = 1;
            d.Luns[0].Eui64[0] = 2;
            init_pci(&d, TRUE);
            config[command] |= PCI_ENABLE_MEMORY_SPACE;
            id = config[0];
            config[0x100 / 4] = 0x18010001;
            config[dsn_header] = 0x00010003;
            switch (fault) {
            case ZeroDsn:
                break;
            case OnesDsn:
                config[dsn_low] = config[dsn_high] = UINT32_MAX;
                break;
            case MalformedChain:
                config[0x100 / 4] = 0x10010001; /* Self-referential link. */
                break;
            case CutOffChain:
                config_length = 0x180; /* Next header beyond the readable bytes. */
                break;
            case FailedBaseRead:
#ifdef TEST_W9X
                config[0] = UINT32_MAX;
#else
                config_length = 0;
#endif
                break;
            case ReservedSelector:
#ifdef TEST_W9X
                config[0x100 / 4] = 0x28010001;
                dropped_selector_bits = 0x02000000; /* First selector works, next aliases. */
                config[0x80 / 4] = 0x00010003;
                config[0x84 / 4] = 0x12345678;
                config[0x88 / 4] = 0x87654321;
#else
                assert(FALSE);
#endif
                break;
            }
            NvmeSavePciIdentity(&d);
            assert(d.HpPciDsnState == PciDsnUnavailable && degraded == 1);
            assert(d.HpPciBaseIdsValid == (fault != FailedBaseRead));
            config[0] = id;
            if (fault == FailedBaseRead) {
                config_length = sizeof(config);
                config[subsystem] ^= 1;
                config[PCI_REVISION_ID_OFFSET / 4] ^= 1;
                config[0] ^= 1;
                assert(!NvmePciIdentityMatches(&d));
                config[0] = id;
            }
            d.Stopped = d.HpDmaStopped = TRUE;
            d.InitComplete = FALSE;
            d.cc = d.csts = d.delay_us = 0;
            d.ChangedSerial = replaced;

            switch (entry) {
            case Resume:
                accepted = HwAdapterState(&d, NULL, FALSE);
                break;
            case Restart:
                accepted = HwAdapterControl(&d, ScsiRestartAdapter, NULL) == ScsiAdapterControlSuccess;
                break;
            default:
                accepted = NvmeCheckState(&d);
                break;
            }
            assert(accepted == !replaced && !d.Replaced);
            assert(d.controller_ids == 1 && degraded == 1);
            if (replaced) {
                assert(d.HpRecovering && !d.InitComplete && !d.cq_creates);
            } else {
                assert(d.InitComplete && !d.Stopped && d.ns_ids == 1);
                assert(d.Luns[0].NamespaceId == 1 && d.Luns[0].Nguid[0] == 1 && d.Luns[0].Eui64[0] == 2);
            }
        }
    }
}

static void permanent_drop(BOOLEAN config_available, BOOLEAN relocated)
{
    HW_DEVICE_EXTENSION d;
    NVME_SRB_EXTENSION issued_ext = {0}, held_ext = {0};
    SCSI_REQUEST_BLOCK issued = {.SrbExtension = &issued_ext, .TimeOutValue = 10};
    SCSI_REQUEST_BLOCK held = {.SrbExtension = &held_ext, .TimeOutValue = 10};
    init(&d, 1);
    d.PciAvailable = config_available;
    if (relocated) config[bar0] = moved_bar;
    else config[0] = UINT32_MAX;
    d.csts = UINT32_MAX;
    NvmeTrackIssued(&d, &issued);
    issued_ext.HpOpcode = NVME_CMD_WRITE;
    NvmeTrackWrite(&d, &issued);
    NvmeBeginRecovery(&d);
    NvmeHoldRequest(&d, &held);
    for (ULONG elapsed = 0; elapsed < NVMEWIN_HOTPLUG_GRACE_USEC;
         elapsed += NVMEWIN_WATCHDOG_USEC) {
        assert(issued.completions == 0 && held.completions == 0);
        tick(&d, NVMEWIN_WATCHDOG_USEC);
    }
    assert(d.HpOffline && !d.HpRecovering && !d.HpGraceUsec);
    assert(!d.HpIssued && !d.HpHead && !d.HpTotalWrites);
    assert(issued.completions == 1 && held.completions == 1);
    assert(issued.SrbStatus == (config_available && !relocated ?
                               SRB_STATUS_NO_DEVICE : SRB_STATUS_SELECTION_TIMEOUT));
    assert(held.SrbStatus == issued.SrbStatus);
    assert(d.PciChecks == (config_available ? (relocated ? 1 : 2) : 0));
    if (relocated) {
        assert(writes == 1 && config[bar0] == moved_bar);
        assert((config[command] & (PCI_ENABLE_BUS_MASTER | PCI_INTERRUPT_DISABLE)) == PCI_INTERRUPT_DISABLE);
    } else {
        assert(!writes);
    }
}

#ifdef TEST_W9X
static void return_with_interrupts(BOOLEAN config_available, BOOLEAN poll_mode)
{
    HW_DEVICE_EXTENSION d;
    init(&d, 1);
    d.PciAvailable = config_available;
    d.PollMode = poll_mode;
    d.csts = d.cc = d.delay_us = 0;
    NvmeBeginRecovery(&d);
    tick(&d, 10000);
    assert(d.InitComplete && !d.HpRecovering);
    assert(d.Intmc == (ULONG)(!poll_mode && !config_available));
    assert(d.IntxSetup == (ULONG)(!poll_mode && config_available));
}
#endif

#ifdef TEST_W9X
static void ordered_split(BOOLEAN deferred, BOOLEAN flush_last, USHORT flush_status)
{
    HW_DEVICE_EXTENSION d;
    NVME_SRB_EXTENSION ext = {0};
    SCSI_REQUEST_BLOCK parent = {.SrbExtension = &ext, .DataTransferLength = 256 * 1024};
    ULONG children = deferred ? 1 : 2;

    init(&d, 1);
    d.IoQueue.QueueSize = deferred ? 2 : 16;
    d.SplitActiveSrb = d.Luns[0].NonTaggedInFlight = &parent;
    NvmeTrackIssued(&d, &parent);
    ext.SplitBytes = parent.DataTransferLength;
    ext.SplitOutstanding = (USHORT)(children + !deferred);
    d.SgListPages = 16;
    d.PrpListPageBitmap = (1U << children) - 1;
    d.CurrentPrpListPagesUsed = children;
    for (ULONG i = 0; i < children; i++) {
        d.SplitChildren[i].Srb = &parent;
        d.SplitChildren[i].PrpPage = (UCHAR)i;
        d.SplitChildren[i].MetaPage = 0xFF;
    }
    if (flush_last) {
        for (ULONG i = 0; i < children; i++) NvmeCompleteSplitChild9x(&d, NVME_SPLIT_CID_BASE | i, 0);
        assert(!parent.completions && d.SplitActiveSrb == &parent);
    }
    NvmeCompleteSplitFlush9x(&d, &d.IoQueue, flush_status);
    if (!flush_last && !(deferred && flush_status)) {
        assert(!parent.completions && d.SplitActiveSrb == &parent);
        for (ULONG i = 0; i < children; i++) NvmeCompleteSplitChild9x(&d, NVME_SPLIT_CID_BASE | i, 0);
    }
    assert(d.SplitAfterFlush == (ULONG)(deferred && !flush_status));
    assert(ext.SplitFirstError == flush_status && parent.completions == 1);
    assert(parent.DataTransferLength == (flush_status ? 0 : ext.SplitBytes));
    assert(parent.SrbStatus == (flush_status ? SRB_STATUS_ERROR : SRB_STATUS_SUCCESS));
    assert(d.SplitActiveSrb == NULL && d.Luns[0].NonTaggedInFlight == NULL);
    assert(!d.PrpListPageBitmap && !d.CurrentPrpListPagesUsed);
}

static void split_reset_and_replay(BOOLEAN final, BOOLEAN eligible, USHORT first_error)
{
    HW_DEVICE_EXTENSION d;
    NVME_SRB_EXTENSION ext = {0};
    SCSI_REQUEST_BLOCK parent = {.SrbExtension = &ext, .DataTransferLength = 256 * 1024,
                                 .TimeOutValue = eligible ? 10 : 1};

    init(&d, 1);
    d.csts = d.cc = d.delay_us = 0;
    if (!eligible) d.HpTimerMs = 1000;
    d.SplitActiveSrb = &parent;
    d.SplitChildren[0].Srb = &parent;
    NvmeTrackIssued(&d, &parent);
    ext.HpOpcode = NVME_CMD_READ;
    ext.SplitOutstanding = 1;  /* Another child already completed. */
    ext.SplitFirstError = first_error;
    NvmeBeginRecovery(&d);
    if (final) d.HpRecoveryUsec = NVMEWIN_HOTPLUG_GRACE_USEC - 10000;
    tick(&d, 10000);
    assert(d.InitComplete && d.SplitActiveSrb == NULL && d.SplitChildren[0].Srb == NULL);
    assert(!ext.SplitOutstanding);
    if (eligible && !final && !first_error) {
        assert(!parent.completions && d.HpHead == &parent && parent.DataTransferLength == 256 * 1024);
        NvmeFailHeldRequests(&d, SRB_STATUS_BUS_RESET);
    } else {
        assert(parent.SrbStatus == (first_error ? SRB_STATUS_ERROR :
                                   final ? SRB_STATUS_BUS_RESET : SRB_STATUS_ABORTED));
    }
    assert(parent.completions == 1 && parent.DataTransferLength == 0);
}

static void recovery_deadlines(ULONG timeout, ULONG elapsed, BOOLEAN overdue, ULONG poll_ms)
{
    HW_DEVICE_EXTENSION d;
    NVME_SRB_EXTENSION ext = {0};
    SCSI_REQUEST_BLOCK srb = {.SrbExtension = &ext, .TimeOutValue = timeout};

    init(&d, 1);
    issue_write(&d, &srb);
    d.HpTimerMs = elapsed;
    assert(NvmeIssuedTimedOut9x(&d) == overdue);
    ext.HpRetired = TRUE;
    assert(!NvmeIssuedTimedOut9x(&d));
    ext.HpRetired = FALSE;
    d.HpTimerMs = (timeout ? timeout : 10) * 1000 - NVMEWIN_HOTPLUG_USEC / 1000;
    assert(NvmeIssuedTimedOut9x(&d));

    d.HpTimerMs = 0;
    d.PollMode = TRUE;
    NvmePollSrb(&d, &srb);
    assert(d.HpRecovering && !d.HpPolling && !srb.completions);
    assert(d.HpTimerMs - ext.HpStartedMs == poll_ms);
}

static void lost_write_completion(ULONG children, BOOLEAN hotplug, BOOLEAN port_reset, BOOLEAN poll_mode)
{
    HW_DEVICE_EXTENSION d;
    NVME_SRB_EXTENSION ext = {0};
    ULONG bytes = children ? children * 128 * 1024 : 128 * 1024;
    SCSI_REQUEST_BLOCK write = {.SrbExtension = &ext, .DataTransferLength = bytes, .TimeOutValue = 8};
    SCSI_REQUEST_BLOCK queued = {0};
    ULONG all_children = (1U << children) - 1;

    init(&d, 1);
    d.delay_us = 0;
    d.shn_delay = 1000;
    d.HotPlug = hotplug;
    d.PollMode = poll_mode;
    d.WriteChildren = children;
    issue_write(&d, &write);
    d.PostedChildren = all_children & ~1U;
    d.now += d.TimerUsec;
    NvmeTimer(&d);
    assert(d.csts == NVME_CSTS_RDY && d.CurrentQueueDepth == 1 && !write.completions);
    assert(ext.SplitOutstanding == (children != 0));
    assert(!d.next && !d.HpRecovering);

    if (port_reset) {
        d.next_srb = &queued;
        assert(HwResetBus(&d, 0));
        assert(d.next == 1 && queued.completions == 1);
    } else {
        if (poll_mode) {
            NvmePollSrb(&d, &write);
            assert(d.HpRecovering && !d.HpPolling);
            assert(NvmeSrbTimeLeft(&write, d.HpTimerMs) < 4000);
        }
        for (unsigned i = 0; i < 100 && !d.HpRecovering; i++) {
            assert(d.TimerArmed);
            d.now += d.TimerUsec;
            NvmeTimer(&d);
        }
        assert(d.HpRecovering && d.Stopped && !write.completions);
        for (unsigned i = 0; i < 100 && d.HpRecovering; i++) {
            assert(d.TimerArmed);
            d.now += d.TimerUsec;
            NvmeTimer(&d);
        }
    }
    assert(d.InitComplete && !d.HpRecovering && d.disables == 1 && d.enables == 1);
    assert(!d.SplitActiveSrb && !d.SplitChildren[0].Srb && !ext.SplitOutstanding);
    assert(!d.HpIssued && !d.HpTotalWrites && !d.Luns[0].NonTaggedInFlight);

    if (hotplug && !port_reset) {
        assert(!write.completions && d.HpHead == &write && write.DataTransferLength == bytes);
        assert(d.TimerArmed);
        NvmeTimer(&d);
        assert(d.dispatched == 1 && d.HpIssued == &write && !d.HpHead);
        assert(d.CurrentQueueDepth == (children ? children : 1));
        assert(d.Busy && d.next == 0);
        // The replay submits the entire parent, including the 15 slices already completed.
        d.PostedChildren = all_children;
        if (!children) d.posted = &write;
        NvmeTimer(&d);
        assert(write.SrbStatus == SRB_STATUS_SUCCESS && write.DataTransferLength == bytes);
    } else {
        assert(write.SrbStatus == SRB_STATUS_BUS_RESET && !write.DataTransferLength);
    }
    assert(write.completions == 1 && !d.HpIssued && !d.HpHead && !d.SplitActiveSrb);
    assert(!d.Busy && d.next == 1);
}

static void transfer_limits(void)
{
    HW_DEVICE_EXTENSION d;
    NVME_IDENTIFY_NAMESPACE ns = {0};
    UCHAR vpd[12];

    init(&d, 1);
    d.LunCount = 0;
    d.SplitEnabled = TRUE;
    d.IoQueue.QueueSize = 32;
    d.SgListPages = 32;
    NvmeApplyTransfer(&d, 5);
    ns.NamespaceSize = 65536;
    ns.LbaFormats[0].LbaDataSize = 9;
    ns.LbaFormats[0].MetadataSize = 8;
    assert(NvmeAddNamespaceData(&d, 1, &ns, 0));
    assert(d.MaxTransferSizeBytes == 128 * 1024);
    d.PortTransferBytes = NvmePortTransferLimit9x(&d);
    d.TransferReported = TRUE;
    d.ReportedTransfer = d.PortTransferBytes;
    assert(d.PortTransferBytes == 14 * 128 * 1024);
    ns.LbaFormats[0].MetadataSize = 16;
    assert(NvmeAddNamespaceData(&d, 2, &ns, 1));
    NvmeApplyTransfer(&d, 6);
    assert(d.MaxTransferSizeBytes == 128 * 1024);
    assert(NvmePortTransferLimit9x(&d) == d.PortTransferBytes);
    read_vpd_limit(&d, &d.Luns[1], vpd);
    assert(vpd[8] == 0 && vpd[9] == 0 && vpd[10] == 14 && vpd[11] == 0);

    d.TransferReported = FALSE;
    d.LunCount = 0;
    NvmeApplyTransfer(&d, 6);
    ns.LbaFormats[0].MetadataSize = 0;
    assert(NvmeAddNamespaceData(&d, 1, &ns, 0));
    d.PortTransferBytes = NvmePortTransferLimit9x(&d);
    d.TransferReported = TRUE;
    ns.LbaFormats[0].MetadataSize = 16;
    assert(!NvmeAddNamespaceData(&d, 2, &ns, 1));
    assert(d.LunCount == 1 && d.MaxTransferSizeBytes == 256 * 1024);

    d.TransferReported = FALSE;
    d.LunCount = 0;
    NvmeApplyTransfer(&d, 7);
    ns.LbaFormats[0].MetadataSize = 16;
    assert(NvmeAddNamespaceData(&d, 1, &ns, 0) && d.MaxTransferSizeBytes == 128 * 1024);
    d.PortTransferBytes = NvmePortTransferLimit9x(&d);
    d.TransferReported = TRUE;
    assert(d.LunCount == 1 && d.MaxTransferSizeBytes == 128 * 1024);

    d.LunCount = 0;
    d.TransferReported = FALSE;
    ns.LbaFormats[0].MetadataSize = 0;
    assert(NvmeAddNamespaceData(&d, 1, &ns, 0));
    d.PortTransferBytes = NvmePortTransferLimit9x(&d);
    d.TransferReported = TRUE;
    assert(d.PortTransferBytes == 2 * 1024 * 1024);
    ns.LbaFormats[0].MetadataSize = 16;
    assert(!NvmeAddNamespaceData(&d, 2, &ns, 1));
    d.XBounce = d.pages;
    assert(NvmeAddNamespaceData(&d, 2, &ns, 1));
    assert(NvmePortTransferLimit9x(&d) == 2 * 1024 * 1024);
    puts("Discovery transfer ceilings survive metadata namespace add and reinitialization");
}

static void split_expiry_without_fence(void)
{
    HW_DEVICE_EXTENSION d;
    NVME_SRB_EXTENSION ext = {0};
    SCSI_REQUEST_BLOCK parent = {.SrbExtension = &ext, .DataTransferLength = 256 * 1024};

    init(&d, 1);
    d.PciAvailable = FALSE;
    d.SplitActiveSrb = &parent;
    d.PrpListPageBitmap = 1;
    NvmeTrackIssued(&d, &parent);
    NvmeBeginRecovery(&d);
    // SHN was attempted, but CC now reads all ones while CSTS still reads ready.
    d.HpCacheWaiting = TRUE;
    d.cc = UINT32_MAX;
    tick(&d, NVMEWIN_WATCHDOG_USEC);
    assert(parent.completions == 0 && d.SplitActiveSrb == &parent);
    d.HpRecoveryUsec = NVMEWIN_HOTPLUG_GRACE_USEC - NVMEWIN_WATCHDOG_USEC;
    tick(&d, NVMEWIN_WATCHDOG_USEC);
    assert(d.HpOffline && !d.HpRecovering && !d.HpDmaStopped && !d.disables);
    assert(d.PrpListPageBitmap == 1 && d.SplitActiveSrb == NULL && d.HpIssued == NULL);
    assert(parent.completions == 1 && parent.SrbStatus == SRB_STATUS_SELECTION_TIMEOUT);
    assert(parent.DataTransferLength == 0);
    puts("9x split parent expires without a DMA fence while retaining its DMA pages");
}
#endif

int main(void)
{
#ifndef TEST_W9X
    HW_DEVICE_EXTENSION d;
    UCHAR vpd[12];
    init(&d, 1);
    d.PortTransferBytes = 2 * 1024 * 1024;
    d.MaxTransferSizeBytes = 128 * 1024;
    read_vpd_limit(&d, &d.Luns[0], vpd);
    assert(vpd[8] == 0 && vpd[9] == 0 && vpd[10] == 1 && vpd[11] == 0);
#endif
    slow_reattach(16, TRUE, FALSE, 8000);
    slow_reattach(32, FALSE, TRUE, 8000);
    slow_reattach(32, TRUE, FALSE, 15000);
    slow_reattach(32, TRUE, FALSE, 20000);
    final_tick();
    return_identity(TRUE, TRUE, TRUE, TRUE, FALSE);
    return_identity(FALSE, TRUE, TRUE, TRUE, FALSE);
    return_identity(TRUE, FALSE, TRUE, TRUE, FALSE);
    return_identity(TRUE, TRUE, FALSE, TRUE, FALSE);
    return_identity(TRUE, TRUE, TRUE, FALSE, FALSE);
    return_identity(TRUE, TRUE, TRUE, TRUE, TRUE);
    incomplete_namespace(FALSE, FALSE);
    incomplete_namespace(TRUE, FALSE);
    incomplete_namespace(FALSE, TRUE);
    incomplete_namespace(TRUE, TRUE);
    empty_identify_page(FALSE);
    empty_identify_page(TRUE);
    puts("Same-drive identity, incomplete identity yield and final classification verified");
    pci_fallback(ZeroDsn);
    pci_fallback(OnesDsn);
    pci_fallback(MalformedChain);
    pci_fallback(CutOffChain);
    pci_fallback(FailedBaseRead);
#ifdef TEST_W9X
    pci_fallback(ReservedSelector);
#endif
    puts("Degraded PCI discovery accepts the same drive and rejects changed serials on resume, restart and state check");
    permanent_drop(TRUE, FALSE);
    permanent_drop(FALSE, FALSE);
    permanent_drop(TRUE, TRUE);
    puts("Issued and held writes retire at expiry, including the real relocated PCI fence");
#ifdef TEST_W9X
    ordered_split(FALSE, FALSE, NVME_SC_INVALID_FIELD);
    ordered_split(FALSE, TRUE, NVME_SC_INVALID_FIELD);
    ordered_split(FALSE, TRUE, NVME_SC_SUCCESS);
    ordered_split(TRUE, FALSE, NVME_SC_INVALID_FIELD);
    ordered_split(TRUE, FALSE, NVME_SC_SUCCESS);
    puts("ORDERED split parents honor early and late flush completions");
    transfer_limits();
    split_reset_and_replay(TRUE, TRUE, 0);
    split_reset_and_replay(FALSE, FALSE, 0);
    split_reset_and_replay(FALSE, TRUE, NVME_SC_INVALID_FIELD);
    split_reset_and_replay(FALSE, TRUE, 0);
    puts("Split reset and replay preserve the buffer until a terminal failure");
    // Polling reserves one second for the port's timeout before applying any recovery lead.
    recovery_deadlines(4, 800, FALSE, 3000);
    recovery_deadlines(10, 6900, TRUE, 5800);
    recovery_deadlines(0, 6900, TRUE, 5800);
    puts("9x recovery deadlines preserve short SRB budgets and reserve time for replay on longer SRBs");
    lost_write_completion(16, TRUE, FALSE, FALSE);
    lost_write_completion(0, TRUE, FALSE, FALSE);
    lost_write_completion(16, FALSE, FALSE, FALSE);
    lost_write_completion(0, FALSE, FALSE, FALSE);
    lost_write_completion(16, TRUE, TRUE, FALSE);
    lost_write_completion(0, TRUE, TRUE, FALSE);
    lost_write_completion(0, TRUE, FALSE, TRUE);
    puts("9x lost write CQE: split and ordinary writes replay or retire, and port reset resumes admission");
    split_expiry_without_fence();
    return_with_interrupts(FALSE, FALSE);
    return_with_interrupts(FALSE, TRUE);
    return_with_interrupts(TRUE, FALSE);
    puts("9x recovery interrupt routing verified");
#endif
    supersede(18, 0, FALSE);
    supersede(14, 0, FALSE);
    supersede(24, 0, FALSE);
    supersede(13, 0, FALSE);
    supersede(18, SRB_FLAGS_DISABLE_AUTOSENSE, FALSE);
    supersede(18, 0, TRUE);
    puts("Superseded write: SRB/scsi status, sense bytes and autosense length verified");
    drain_reentry();
    restart();
    reset_and_abort(49000);
    reset_and_abort(51000);
    lost_command();
    return 0;
}
