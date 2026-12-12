//
// NVMe Driver for Windows 2000 - Header File
// Contains all defines, constants, and type definitions
//

#ifndef _NVMEWIN_H_
#define _NVMEWIN_H_

#include <miniport.h>
#include <scsi.h>

// x64 MinGW: srb.h turns the register functions into plain volatile
// accesses, which the compiler may reorder against the queue entries in
// memory. Take ScsiPort's exported functions, as the x86 build does.
#if defined(_AMD64_) && defined(__GNUC__)
#undef ScsiPortReadRegisterUlong
#undef ScsiPortWriteRegisterUlong
ULONG ScsiPortReadRegisterUlong(PULONG Register);
VOID  ScsiPortWriteRegisterUlong(PULONG Register, ULONG Value);
#endif
#include <devioctl.h>
#include <ntddscsi.h>
#include <ntdddisk.h>
#include "nvme.h"
#include "scsiext.h"
#include "vmdcore.h"
#define MSIXCORE_TYPES_ONLY
#include "msixcore.h"                   // MSI-X / MSI (MPL-2.0, from msi4nt)
#undef MSIXCORE_TYPES_ONLY
#if (_WIN32_WINNT >= 0x500) && !defined(NVMEWIN_W9X)
#include "irqcaptinfo.h"
#endif

//#define NVMEWIN_DBG
// extra spammy logging for NVMe commands
//#define NVMEWIN_DBG_CMD
//#define NVMEWIN_DBG_EXTRA
// uncomment to enable debugging and logging
/* for debug messages use
 * ScsiDebugPrint(0, "RDC NVMe driver for Windows: ...\n");
 * it seems only level 0 messages are displayed, possibly registry changes are needed
 * #define NVMEWIN_DBG_STATS
 */

//
// We only use 4K pages even if drive supports more
//
#define NVME_PAGE_SIZE                      0x1000  // 4KB page size
#define NVME_PAGE_MASK                      (NVME_PAGE_SIZE-1)
#define NVME_PAGE_SHIFT                     12      // log2(NVME_PAGE_SIZE)

//
// NVMe PCI Class Codes
//
#define PCI_CLASS_MASS_STORAGE_CONTROLLER   0x01
#define PCI_SUBCLASS_NON_VOLATILE_MEMORY    0x08
#define PCI_PROGIF_NVME                     0x02

//
// PCI Configuration Space Offsets
//
#define PCI_VENDOR_ID_OFFSET                0x00
#define PCI_DEVICE_ID_OFFSET                0x02
#define PCI_COMMAND_OFFSET                  0x04
#define PCI_STATUS_OFFSET                   0x06
#define PCI_REVISION_ID_OFFSET              0x08
#define PCI_CLASS_CODE_OFFSET               0x09
#define PCI_HEADER_TYPE_OFFSET              0x0E
#define PCI_BASE_ADDRESS_0                  0x10
#define PCI_BASE_ADDRESS_1                  0x14
#define PCI_SUBSYSTEM_VENDOR_ID_OFFSET      0x2C
#define PCI_SUBSYSTEM_ID_OFFSET             0x2E
#define PCI_INTERRUPT_LINE_OFFSET           0x3C
#define PCI_INTERRUPT_PIN_OFFSET            0x3D

//
// PCI Command Register bits
//
#define PCI_ENABLE_IO_SPACE                 0x0001
#define PCI_ENABLE_MEMORY_SPACE             0x0002
#define PCI_ENABLE_BUS_MASTER               0x0004
#define PCI_INTERRUPT_DISABLE               0x0400  // Bit 10: Disable INTx interrupt assertion

//
// Doorbell registers (stride determined by CAP.DSTRD)
// (not defined in nvme.h as it's driver-specific)
//
#define NVME_REG_DBS        0x1000  // Doorbell base

//
// Windows NT 3.1 support in the NT4 (x86) build: NT 3.1's ScsiPort takes only
// its own 40h-byte HW_INITIALIZATION_DATA, has a 58h-byte ConfigInfo without
// SlotNumber/MaximumNumberOfTargets, its HAL has no PCI configuration access
// and ScsiPortSetBusDataByOffset/ScsiPortValidateRange do not exist.
//
#if defined(_X86_) && (_WIN32_WINNT < 0x500) && !defined(NVMEWIN_W9X)
#define NVMEWIN_NT31_COMPAT
#endif

//
// Windows 95/98/Me (NVMEWIN_W9X, NVMEWIN.MPD): the NT 4.0 interface of
// SCSIPORT.PDR. Registers are mapped with the VMM's _MapPhysToLinear,
// requests go one at a time per LU, and completions are polled (Fast
// Polling) unless "IRQ=1" is given.
//
#ifdef NVMEWIN_W9X
#if (_WIN32_WINNT >= 0x500)
#error NVMEWIN_W9X is the NT 4.0 interface
#endif
PVOID __cdecl NvmeMapPhysToLinear(ULONG PhysAddr, ULONG nBytes, ULONG Flags);
ULONG __cdecl NvmeCopyPageTable(ULONG LinPgNum, ULONG nPages, PULONG PageBuf, ULONG Flags);
// x86 pages and page-table entries, as VMM's _CopyPageTable gives them
#define NVMEWIN_X86_PAGE_SHIFT           12
#define NVMEWIN_X86_PAGE_MASK            0x00000FFFUL
#define NVMEWIN_X86_PTE_PRESENT          0x00000001UL
#endif

#ifndef FIELD_OFFSET
#define FIELD_OFFSET(type, field)       ((LONG)&(((type *)0)->field))
#endif

#ifdef NVMEWIN_NT31_COMPAT
#define NVMEWIN_HWINIT_SIZE_NT31         ((ULONG)FIELD_OFFSET(HW_INITIALIZATION_DATA, VendorId))
#define NVMEWIN_HWINIT_SIZE_NT35         ((ULONG)FIELD_OFFSET(HW_INITIALIZATION_DATA, DeviceId) + sizeof(PVOID))
// ConfigInfo field present in the structure ScsiPort handed us?
#define NVMEWIN_CONFIG_HAS(ci, field)    ((ci)->Length >= (ULONG)FIELD_OFFSET(PORT_CONFIGURATION_INFORMATION, field) + sizeof((ci)->field))
#endif

//
// Namespaces: up to NVMEWIN_MAX_LUNS active namespaces; namespace n is
// target n / 8, LUN n % 8, so the first eight keep target 0, LUN 0-7
//
#define NVMEWIN_MAX_LUNS                 32
#define NVMEWIN_LUNS_PER_TARGET          8
#define NVMEWIN_TARGETS                  (NVMEWIN_MAX_LUNS / NVMEWIN_LUNS_PER_TARGET)
#define NVMEWIN_INITIATOR_ID             NVMEWIN_TARGETS      // past the last target
#define NVME_LUN_INDEX(srb)             ((ULONG)(srb)->TargetId * NVMEWIN_LUNS_PER_TARGET + (srb)->Lun)
#define NVMEWIN_INFO_LUNS                8                   // NVMEWIN_INFO keeps its layout
#define NVMEWIN_MAX_SG_PAGES             32      // PRP list page pool
//
// I/O queue pairs: up to NVMEWIN_MAX_IO_QUEUES (QID 1..n, a page each for
// the submission and the completion queue), all on interrupt vector 0
// (ScsiPort connects one interrupt). A command goes to the queue with the
// fewest commands outstanding. QUEUES=n (1-4) sets the number; the dump
// stack uses one.
//
#define NVMEWIN_MAX_IO_QUEUES            4
#define NVMEWIN_MAX_CONTROLLERS          32

//
// Timeouts
//
#define NVMEWIN_ADMIN_TIMEOUT_MS         5000    // synchronous admin commands
#define NVMEWIN_HOTPLUG_ADMIN_MS         100     // namespace list read by the hot-plug check
#define NVMEWIN_MAX_META                 16      // metadata bytes per block the driver keeps in one page
//
// Polling (no interrupt): the first NVMEWIN_POLL_SPINS microseconds of
// checks follow each other without a pause, so that a command done within
// microseconds is seen at once; then one check per microsecond. A check
// counts as its pause plus its register reads, so the time limits hold.
//
#define NVMEWIN_POLL_SPINS               64
#define NVMEWIN_POLL_INTERVAL_USEC       1
#define NVMEWIN_POLL_STEP(elapsed, reads) { if ((elapsed) >= NVMEWIN_POLL_SPINS) ScsiPortStallExecution(NVMEWIN_POLL_INTERVAL_USEC); (elapsed) += NVMEWIN_POLL_INTERVAL_USEC + (reads); }
#define NVMEWIN_WATCHDOG_USEC            100000  // interrupt watchdog while commands are outstanding
#define NVMEWIN_HOTPLUG_USEC             1000000 // controller checked this often (unless HOTPLUG=0)
#define NVMEWIN_HOTPLUG_GRACE_USEC       3000000 // nominal hold from link-loss detection
#define NVMEWIN_HOTPLUG_SETUP_POLL_USEC  10000   // pending setup/SHN poll cadence
#define NVMEWIN_HOTPLUG_CACHE_USEC        500000  // SHN before resetting a responsive controller
#define NVMEWIN_PORT_SHUTDOWN_USEC        1000000 // SHN budget during Stop/SaveState
#define NVMEWIN_HOTPLUG_TICK_STALL_USEC  2000    // probe and FIFO stall budget
#define NVMEWIN_HOTPLUG_ADMIN_STALL_USEC 10000   // timer stall budget when an admin CID is pending
#define NVMEWIN_HOTPLUG_ADMIN_TIMEOUT_USEC 500000 // per-command recovery timeout across ticks
#define NVMEWIN_HOTPLUG_RETRY_MAX_USEC   32000000
#define NVMEWIN_HOTPLUG_SETUP_USEC       50000   // stall budget for the synchronous port reset
#define NVMEWIN_HOTPLUG_NS_TICKS         2       // ... and the namespace list every so many checks
#define NVMEWIN_POLL_DRAIN_TICKS         100     // watchdog ticks the timer polls after the switch to Fast Polling
#define NVMEWIN_AER_LOG_TICKS            5       // an event's log page read unanswered after so many checks: events end
#define NVMEWIN_APST_MAX_LATENCY_US      100000  // APST: deepest state with an exit latency up to 100 ms
#define NVMEWIN_HMB_MAX_MB               64      // host memory buffer: at most this, and 1/16 of the RAM
#define NVMEWIN_HMB_CHUNK                0x400000 // largest piece asked for at once (4 MB)
#define NVMEWIN_HMB_MAX_ENTRIES          256     // descriptors in one page
#define NVMEWIN_MISSED_IRQ_LIMIT         5       // watchdog finds lost interrupts this often -> Fast Polling

//
// Queue sizes and scatter-gather limits
//
#define NVME_MAX_QUEUE_SIZE     (NVME_PAGE_SIZE/NVME_SQ_ENTRY_SIZE)  // Maximum we can fit in a page (64)
                                                                 // Actual size determined by min(NVME_MAX_QUEUE_SIZE, MQES+1)
//
// NVMe Queue Pair
//
typedef struct _NVME_QUEUE {
    PVOID SubmissionQueue;
    PVOID CompletionQueue;
    PHYSICAL_ADDRESS SubmissionQueuePhys;
    PHYSICAL_ADDRESS CompletionQueuePhys;
    ULONG SubmissionQueueHead;   // Protected by SubmissionLock
    ULONG SubmissionQueueTail;   // Protected by SubmissionLock
    ULONG CompletionQueueHead;   // Monotonic counter, never wraps. Phase = (head >> QueueSizeBits) & 1. Protected by CompletionLock
    ULONG CompletionQueueTail;
    USHORT QueueSizeMask;        // QueueSize - 1, for index masking
    USHORT QueueId;
    USHORT QueueSize;
    UCHAR QueueSizeBits;         // log2(QueueSize), for phase calculation
    UCHAR Reserved;              // Padding for alignment
    ULONG Outstanding;           // I/O queue: commands submitted and not yet completed
    ULONG reserved2;
} NVME_QUEUE, *PNVME_QUEUE;

// Command ID: bit 15 non-tagged, bits 12:8 the logical unit index (target
// * 8 + LUN), bits 7:0 the queue tag (or a sequence number). I/O queue:
// bit 14 marks an ORDERED flush. Admin queue: bit 13 the kind of an admin
// command carrying an SRB; synchronous and shutdown commands use fixed IDs.
#define CID_NON_TAGGED_FLAG 0x8000
#define CID_ORDERED_FLUSH_FLAG 0x4000
#define CID_KIND_SHIFT      13
#define CID_KIND_MASK       0x2000
#define CID_LUN_SHIFT       8
#define CID_LUN_MASK        0x1F00
#define CID_TAG_MASK        0x00FF
#define CID_LUN(cid)        ((UCHAR)(((cid) & CID_LUN_MASK) >> CID_LUN_SHIFT))
#define CID_KIND(cid)       (((cid) & CID_KIND_MASK) >> CID_KIND_SHIFT)

//
// SRB Extension - per-request data stored by ScsiPort
//
#define NVMEWIN_XBOUNCE_PAGES    32      // 128 KB, the largest 9x transfer

typedef struct _NVME_SRB_EXTENSION {
    UCHAR PrpListPage;              // Which PRP list page is allocated (0xFF if none)
    UCHAR MetaPage;                 // page holding the metadata of a namespace with MS != 0 (0xFF if none)
    UCHAR Bounced;                  // data through DevExt->XBounce (9x)
    UCHAR Reserved;
    PSCSI_REQUEST_BLOCK HpNext;     // issued list or held FIFO, exclusively
    PSCSI_REQUEST_BLOCK *HpIssuedLink;
    PSCSI_REQUEST_BLOCK HpAbort;    // abort waiting for this issued request to be quiesced
    ULONG HpStartedMs;
    ULONGLONG HpFirstLba;
    ULONGLONG HpLastLba;
    USHORT HpDsmRanges;
    UCHAR HpOpcode;                // read, write, flush, verify or unknown
    BOOLEAN HpMutates;             // a submitted command can change this namespace
    BOOLEAN HpSuperseded;          // later media changes make this write unsafe to replay
    BOOLEAN HpReplayWrite;         // keep a resubmitted NVMe WRITE a WRITE
#ifdef NVMEWIN_W9X
    ULONG SplitBytes;              // total bytes in the READ/WRITE CDB
    ULONG SplitNextOffset;         // next byte to submit in serial bounce mode
    ULONG SplitChildBytes;
    USHORT SplitChildCount;        // total children for this submission
    USHORT SplitOutstanding;
    USHORT SplitFirstError;        // first failing NVMe completion status
    BOOLEAN HpRetired;             // old submission retired before replay
    BOOLEAN SplitRead;             // copy successful reads from staging
    BOOLEAN SplitCounted;          // admission counted across internal replay
#endif
} NVME_SRB_EXTENSION, *PNVME_SRB_EXTENSION;

#ifdef NVMEWIN_W9X
// Bit 13 is reserved for admin kinds on the admin queue only.
#define NVME_SPLIT_CID_BASE CID_KIND_MASK
#define NVME_SPLIT_FLUSH_CID (NVME_SPLIT_CID_BASE | NVME_MAX_QUEUE_SIZE)

typedef struct _NVME_SPLIT_CHILD9X {
    PSCSI_REQUEST_BLOCK Srb;
    ULONG Offset;
    ULONG Bytes;
    UCHAR PrpPage;
    UCHAR MetaPage;
} NVME_SPLIT_CHILD9X, *PNVME_SPLIT_CHILD9X;
#endif

//
// Admin command kinds (CID bit 13). SRB-carrying admin commands use
// CID = kind | LUN | tag-or-sequence (see NvmeBuildAdminCommandId).
//
#define ADMIN_KIND_GET_LOG_PAGE         0   // Get Log Page for LOG SENSE / SAT / SMART IOCTL
#define ADMIN_KIND_USER                 1   // IDENTIFY / GET LOG PAGE from userspace via NvmeMini
#define ADMIN_CID_SYNC                  0xFFFC  // synchronous command, polled by NvmeAdminSync
#define ADMIN_CID_AER                   0xFFFB  // Asynchronous Event Request, always outstanding
#define ADMIN_CID_AER_LOG               0xFFFA  // the log page of an event, read without waiting

//
// Admin Command IDs for shutdown sequence (special, non-colliding values)
//
#define ADMIN_CID_SHUTDOWN_DELETE_SQ    0xFFFE
#define ADMIN_CID_SHUTDOWN_DELETE_CQ    0xFFFD

//
// Per-LUN (namespace) data
//
typedef struct _NVME_LUN {
    ULONGLONG SizeInBlocks;                         // NSZE
    ULONG NamespaceId;                              // 0 = no namespace on this LUN
    ULONG BlockSize;                                // from the LBA format in use
    PSCSI_REQUEST_BLOCK NonTaggedInFlight;          // ScsiPort sends one untagged request per LU
    BOOLEAN Thin;                                   // NSFEAT thin provisioning
    UCHAR NativeLbaShift;                           // Identify LBAF.LBADS
    UCHAR BlockShift;                               // log2(BlockSize)
    BOOLEAN SensePending;                           // sense kept for REQUEST SENSE (no autosense)
    UCHAR LbaShift;                                 // 4K=1: SCSI block = 2^LbaShift namespace blocks
    UCHAR Sense[18];                                // fixed format
    UCHAR Reserved2[2];
    ULONGLONG NativeSize;                           // unrounded NSZE, also with 4K=1
    UCHAR NativeFormat;                             // FLBAS of the last Identify
    UCHAR Protection;                              // DPS of the last Identify
    ULONG GoneNsid;                                 // the namespace this LUN had, while it is away
    USHORT MetaSize;                                // MS: metadata bytes per namespace block, kept in MetaPage
    BOOLEAN PiAct;                                  // protection information inserted/stripped by the controller (PRACT)
    UCHAR Reserved3;
    UCHAR Nguid[16];                                // the namespace's NGUID and EUI64 (zero where it has none)
    UCHAR Eui64[8];
} NVME_LUN, *PNVME_LUN;

//
// "NVMEWIN" IOCTL control codes (SRB_IO_CONTROL.ControlCode)
//
#define NVMEWIN_IOCTL_QUERY_INFO       0x1000
#define NVMEWIN_IOCTL_TRIM_MODE_ON     0x1001
#define NVMEWIN_IOCTL_TRIM_MODE_OFF    0x1002
#define NVMEWIN_IOCTL_GET_LOCATION     0x1003  // ULONG: bus << 16 | device << 8 | function
#define NVMEWIN_IOCTL_TRIM_STATUS      0x1004  // NVMEWIN_TRIM_STATUS after the header
#define NVMEWIN_IOCTL_POWER_DOWN       0x1010  // shutdown notification; the next request or POWER_UP brings it back
#define NVMEWIN_IOCTL_POWER_UP         0x1011

#define NVMEWIN_INFO_POLLING             0x00000001  // Fast Polling (no interrupt in use)
#define NVMEWIN_INFO_POWERED_DOWN        0x00000002
#define NVMEWIN_INFO_VWC                 0x00000004  // volatile write cache enabled
#define NVMEWIN_INFO_TRIM_MODE           0x00000008  // writes of the TRIM pattern become deallocates
#define NVMEWIN_INFO_APST                0x00000010  // autonomous power state transitions on
#define NVMEWIN_INFO_HMB                 0x00000020  // host memory buffer given to the controller
#ifdef NVMEWIN_W9X
#define NVMEWIN_INFO_POLL_WHY_SHIFT      8           // bits 8–10: enum NvmePollWhy
#define NVMEWIN_INFO_POLL_WHY_MASK       0x00000700
#endif

//
// TRIM_STATUS: in the address of a namespace, out whether its pattern
// writes become deallocates and the adapter's byte counts since TRIM_MODE_ON
//
typedef struct _NVMEWIN_TRIM_STATUS {
    UCHAR PathId;
    UCHAR TargetId;
    UCHAR Lun;
    UCHAR Flags;                        // NVMEWIN_TRIM_STATUS_xxx
    ULONG BlockSize;                    // bytes per logical block of the disk
    ULONG TrimmedLow;                   // pattern writes deallocated
    ULONG TrimmedHigh;
    ULONG WrittenLow;                   // pattern writes the medium got as data
    ULONG WrittenHigh;
} NVMEWIN_TRIM_STATUS, *PNVMEWIN_TRIM_STATUS;

#define NVMEWIN_TRIM_STATUS_PRESENT      0x01    // a namespace at that address
#define NVMEWIN_TRIM_STATUS_CAN_TRIM     0x02    // its pattern writes become deallocates
#define NVMEWIN_TRIM_STATUS_MODE_ON      0x04

#include "nvmeinfo.h"

#define NVMEWIN_DRIVER_VERSION   0x03060000  // 3.6

// Intel VMD: NVMe controllers taken per VMD
#define NVMEWIN_VMD_MAX_CHILDREN         8

//
// Device extension structure - stores per-adapter data
//
typedef struct _HW_DEVICE_EXTENSION {
    ULONG AdapterIndex;                             // Offset 0x00 (0)
    PVOID MappedAddress;                            // Offset 0x04 (4)
    ULONG IoPortBase;                               // Offset 0x08 (8)
    ULONG BusNumber;                                // Offset 0x0C (12)
    ULONG SlotNumber;                               // Offset 0x10 (16)
    USHORT VendorId;                                // Offset 0x14 (20)
    USHORT DeviceId;                                // Offset 0x16 (22)
    USHORT SubsystemVendorId;                       // Offset 0x18 (24)
    USHORT SubsystemId;                             // Offset 0x1A (26)
    UCHAR RevisionId;                               // Offset 0x1C (28)
    UCHAR Reserved2[3];                             // Offset 0x1D (29)
    PVOID ControllerRegisters;                      // Offset 0x20 (32)
    ULONG ControllerRegistersLength;                // Offset 0x24 (36)

    // NVMe specific fields
    ULONGLONG ControllerCapabilities;               // Offset 0x28 (40) [8-byte aligned]
    ULONG Version;                                  // Offset 0x30 (48)
    ULONG Reserved1;                                // Offset 0x34 (52)
    ULONG DoorbellStride;                           // Offset 0x38 (56)
    USHORT MaxQueueEntries;                         // Offset 0x3C (60)
    USHORT SgListPages;                             // Offset 0x3E (62)

    // Admin Queue
    NVME_QUEUE AdminQueue;                          // Offset 0x40 (64) - 56 bytes [8-byte aligned]

    // I/O queue 1 (the further ones in IoQueueMore, NvmeIoQueue(DevExt, i))
    NVME_QUEUE IoQueue;                             // Offset 0x78 (120) - 56 bytes [8-byte aligned]

    // Command tracking
    PSCSI_REQUEST_BLOCK NonTaggedInFlight;          // unused, per LUN (NVME_LUN)
    USHORT NextNonTaggedId;                         // Offset 0xB4 (180)
    BOOLEAN Busy;                                   // Offset 0xB6 (182)
    BOOLEAN InitComplete;                           // Offset 0xB7 (183)

    ULONG Reserved4a;                               // Offset 0xB8 (184)
    ULONG InterruptCount;                           // Offset 0xBC (188)

    // PRP list pages for scatter-gather (shared pool, allocated after init)
    // Note: During init, UtilityBuffer points to the same memory
    PHYSICAL_ADDRESS PrpListPagesPhys;              // Offset 0xC0 (192) [8-byte aligned]
    PHYSICAL_ADDRESS PrpPagePhys[NVMEWIN_MAX_SG_PAGES]; // every pool page (not contiguous on 9x)
    PVOID PrpListPages;                             // Offset 0xC8 (200)
    ULONG PrpListPageBitmap;                        // Offset 0xCC (204)

    // Statistics (current and maximum)
    ULONG CurrentQueueDepth;                        // Offset 0xD0 (208)
    ULONG MaxQueueDepthReached;                     // Offset 0xD4 (212)
    ULONG CurrentPrpListPagesUsed;                  // Offset 0xD8 (216)
    ULONG MaxPrpListPagesUsed;                      // Offset 0xDC (220)

    // I/O statistics
    ULONGLONG TotalBytesRead;                       // Offset 0xE0 (224) [8-byte aligned]
    ULONGLONG TotalBytesWritten;                    // Offset 0xE8 (232) [8-byte aligned]
    ULONG TotalRequests;                            // Offset 0xF0 (240)
    ULONG TotalReads;                               // Offset 0xF4 (244)
    ULONG TotalWrites;                              // Offset 0xF8 (248)
    ULONG MaxReadSize;                              // Offset 0xFC (252)
    ULONG MaxWriteSize;                             // Offset 0x100 (256)
    ULONG RejectedRequests;                         // Offset 0x104 (260)

    // Utility buffer (4KB, used during init, then aliased as PRP list pages)
    PHYSICAL_ADDRESS UtilityBufferPhys;             // Offset 0x108 (264) [8-byte aligned]
    PVOID UtilityBuffer;                            // Offset 0x110 (272)

    // Controller information
    ULONG NumberOfNamespaces;                       // Offset 0x114 (276)
    UCHAR ControllerSerialNumber[21];               // Offset 0x118 (280)
    UCHAR ControllerModelNumber[41];                // Offset 0x12D (301)
    UCHAR ControllerFirmwareRevision[9];            // Offset 0x156 (342)
    BOOLEAN SMARTEnabled;                           // Offset 0x15F (351)
    UCHAR MaxDataTransferSizePower;                 // Offset 0x160 (352) - MDTS from controller (power of 2)
    UCHAR Reserved5_1[3];                           // Offset 0x161 (353) - alignment
    ULONG MaxTransferSizeBytes;                     // Offset 0x164 (356) - Computed max transfer in bytes

    // Namespace information
    ULONGLONG NamespaceSizeInBlocks;                // Offset 0x168 (360) - unused, per LUN (NVME_LUN)
    ULONG NamespaceBlockSize;                       // Offset 0x170 (368) - unused, per LUN (NVME_LUN)
    ULONG UncachedExtensionOffset;                  // Offset 0x174 (372)

    // Uncached memory allocation
    PHYSICAL_ADDRESS UncachedExtensionPhys;         // Offset 0x178 (376) [8-byte aligned]
    PVOID UncachedExtensionBase;                    // Offset 0x180 (384)
    ULONG UncachedExtensionSize;                    // Offset 0x184 (388)
    ULONG FallbackTimerNeeded;                      // Offset 0x188 (392) - unused (NvmeTimer)

    // TRIM mode support
    BOOLEAN TrimEnable;
    UCHAR Reserved5[3];
    PULONG TrimPattern;                             // 4KB pattern buffer (uncached extension)
    ULONG TrimmedBytes[2];                          // since TRIM_MODE_ON: low, high
    ULONG TrimWrittenBytes[2];

    // Namespaces (LUN n = Luns[n])
    NVME_LUN Luns[NVMEWIN_MAX_LUNS];
    ULONG LunCount;

    // Controller features (Identify Controller)
    USHORT Oncs;                                    // Optional NVM Command Support
    UCHAR Npss;                                     // highest power state number
    UCHAR IdlePowerState;                           // deepest non-operational state, 0 if none
    BOOLEAN VwcPresent;                             // volatile write cache present
    BOOLEAN VwcEnabled;                             // ... and enabled (Get Features)
    UCHAR PowerState;                               // power state we last set
    UCHAR Reserved6;
    BOOLEAN ApstAllowed;                            // APST=1: autonomous power state transitions
    BOOLEAN ApstSupported;                          // Identify Controller APSTA
    BOOLEAN ApstOn;                                 // enabled on the controller
    UCHAR Reserved6a;
    ULONG ApstTable[64];                            // 32 entries of 8 bytes, Set Features 0Ch data

    // Host Memory Buffer (NT family; HMB=0 off, HMB=n at most n MB)
    BOOLEAN HmbAllowed;
    BOOLEAN HmbOn;                                  // enabled on the controller
    USHORT HmbEntries;                              // descriptors in HmbList
    ULONG HmbCapMb;                                 // HMB=n, 0: the default limit
    ULONG Hmpre;                                    // preferred size (4 KB units)
    ULONG Hmmin;                                    // minimum size (4 KB units)
    ULONG Hmminds;                                  // minimum descriptor size (4 KB units)
    ULONG Hmmaxd;                                   // maximum descriptors, 0: no limit
    ULONG HmbPages;                                 // given to the controller (4 KB units)
    PULONG HmbList;                                 // descriptor list (one page)
    ULONGLONG HmbListPhys;

    // Mode of operation
    BOOLEAN PollMode;                               // Fast Polling: no interrupt in use
    BOOLEAN DumpMode;                               // crash dump / hibernation stack
    BOOLEAN Stopped;                                // shut down (power down); set up again on the next request
    BOOLEAN TimerArmed;                             // interrupt watchdog armed
    ULONG MissedInterrupts;                         // watchdog found completions no interrupt reported
    BOOLEAN ResourcesAllocated;                     // queues and PRP pool carved out of the uncached extension
    BOOLEAN SyncDone;                               // NvmeAdminSync completion
    UCHAR Reserved7;
    USHORT SyncStatus;                              // ... its status (Status >> 1)
    ULONG SyncDw0;                                  // ... and DW0

    BOOLEAN Capacity16;                             // class driver follows up with READ CAPACITY(16)
    BOOLEAN Sector4K;                               // 4K=1: namespaces of 2 TB and more as 4096-byte blocks
    BOOLEAN HotPlug;                                // a controller that goes away is noticed (off with HOTPLUG=0)
    UCHAR HpTicks;                                  // checks since the namespace list was read
    BOOLEAN HpNamespaces;                           // HOTPLUG=1: namespaces come and go
    ULONG TimerUsec;                                // interval of the timer armed
    ULONG HpGraceUsec;                              // zero unless controller-drop recovery is pending
    ULONG HpSetupUsec;                              // stall budget for this timer's setup attempt
    BOOLEAN HpSettingUp;
    ULONG HpPciBar0, HpPciBar1;
    ULONG HpPciClassRevision;
    ULONGLONG HpPciSerial;
    UCHAR HpPciDsnState;
    BOOLEAN HpPciBaseIdsValid;
#ifdef NVMEWIN_W9X
    BOOLEAN HpPciViaPorts;
    BOOLEAN HpPciWriteRefused;
    UCHAR PollWhy;
#else
    ULONG HpPciConfig[1024];
#endif
    ULONG HpRetryDelayUsec, HpRetryLeftUsec;
    PSCSI_REQUEST_BLOCK HpPolling;
    ULONG HpWrites[NVMEWIN_MAX_LUNS], HpTotalWrites;
    BOOLEAN HpTimerSetup;
    BOOLEAN HpSetupYield;                           // setup is waiting, rather than failed
    BOOLEAN HpAdminPending;                         // setup owns ADMIN_CID_SYNC across calls
    ULONG HpAdminStartedUsec;
    BOOLEAN HpCacheWaiting;                         // waiting for SHST before clearing EN
    ULONG HpCacheStartedUsec;
    ULONG HpSetupPreviousTransfer;
    ULONG HpSetupStage, HpQueueStage, HpQueuesWanted;
    ULONG HpNsCursor, HpNsCount;
    ULONG HpNsIds[NVMEWIN_MAX_LUNS * 2];
    BOOLEAN HpNsRetry;
    BOOLEAN HpSetupFailed;                          // a polled admin command timed out in setup
    ULONG HpTimerMs;                                // nominal elapsed ScsiPort timer intervals
    ULONG HpRecoveryUsec;

    BOOLEAN HpPortStopped;                          // ScsiPort suspended timer-driven recovery
    BOOLEAN HpDmaStopped;                          // old I/O queues have been disabled
    BOOLEAN HpRecovering;                          // old commands may still own DMA buffers
    BOOLEAN HpOffline;                             // old SRBs retired; only identity-verified setup can revive it
    BOOLEAN HpDrainActive;                         // avoid recursive FIFO dispatch
    BOOLEAN HpRetryHead;
    UCHAR HpRetireStatus;                          // no replay after expiry or bus reset
    BOOLEAN HpSerialize;                           // HOTPLUG=2
    BOOLEAN HpWriteThrough;                        // HOTPLUG=2 or FUA=1
    BOOLEAN HpSetupFinal;                          // recovery deadline reached
    BOOLEAN HpDraining;                            // preserve order until the recovery FIFO drains
    PSCSI_REQUEST_BLOCK HpIssued;
    PSCSI_REQUEST_BLOCK HpHead;
    PSCSI_REQUEST_BLOCK HpTail;
    ULONG HpElapsed;                                // microseconds since the last hot-plug check

    // Asynchronous events and administration
    BOOLEAN AdminAll;                               // ADMIN=1: destructive admin commands through the pass-through
    BOOLEAN AerOn;                                  // an Asynchronous Event Request is kept outstanding
    BOOLEAN AerOutstanding;
    BOOLEAN AerLogPending;                          // an event came in: its log page is read by the timer
    BOOLEAN AerLogInFlight;                         // ... asked for (ADMIN_CID_AER_LOG), into PRP pool page AerLogPage
    UCHAR AerLogPage;
    ULONG AerLogTicks;                              // timer checks the read has been outstanding
    ULONG PollDrainTicks;                           // timer polls left after the switch to Fast Polling
    UCHAR AerType;
    UCHAR AerInfo;
    UCHAR AerLog;
    BOOLEAN NsChangePending;                        // namespace list to be read again
    BOOLEAN NsRefresh;                              // ... and the namespaces' own data (after a format)
    BOOLEAN NsListBroken;                           // a namespace list read did not finish in time
    UCHAR HealthWarning;                            // SMART critical warning byte of the last health event
    BOOLEAN TransferReported;                       // MaximumTransferLength given to ScsiPort
    ULONG Oaes;                                     // Identify Controller OAES
    USHORT Oacs;                                    // Identify Controller OACS
    USHORT Cntlid;                                  // Identify Controller CNTLID
    ULONG AerEvents;                                // events received
    ULONG ReportedTransfer;                         // the MaximumTransferLength ScsiPort was given
    ULONG NsOffCount;                               // OFF=: namespaces left out
    ULONG NsOff[16];

    // I/O queues 2..n (multi-queue)
    NVME_QUEUE IoQueueMore[NVMEWIN_MAX_IO_QUEUES - 1];
    ULONG IoQueuesWanted;                           // QUEUES=n, or the default
    ULONG IoQueuesAllocated;                        // queue pairs with memory
    ULONG IoQueueCount;                             // created on the controller
    ULONG IoCapacity;                               // commands all of them hold
#ifdef NVMEWIN_W9X
    // The BIOS's own I/O queue (queue ID 1), kept answering on Windows 9x:
    // see NvmeCaptureBiosQueue
    ULONG BarPhys;                                  // BAR0, physical
    PUCHAR BiosCtrl;                                // SeaBIOS's struct nvme_ctrl, when found
    const UCHAR *BiosOff;                           // its field offsets (packed or not)
    PULONG BiosCq;                                  // its completion queue (BIOS memory)
    ULONG BiosCqPhys;
    USHORT BiosCqSize;
    USHORT BiosSqSize;
    PULONG BiosSq;                                  // the submission queue in its place (ours)
    ULONG BiosSqBase;                               // the BIOS's own submission queue
    PULONG BiosSqMem;
    PHYSICAL_ADDRESS BiosSqPhys;
    BOOLEAN BiosQueueOn;
    // Bounce buffer for data buffers that are not dword aligned (a PRP
    // entry takes dword-aligned addresses only): SCSIPORT.PDR passes them
    // on whatever the AlignmentMask. One request at a time.
    PUCHAR XBounce;
    ULONGLONG XBouncePage[NVMEWIN_XBOUNCE_PAGES];
    PULONGLONG XBounceList;
    ULONGLONG XBounceListPhys;
    PSCSI_REQUEST_BLOCK XBounceSrb;
#endif
    // Intel VMD: the controller sits in the VMD's own PCI domain (see
    // nvmevmd.c); its configuration space is reached through the VMD's
    // CFGBAR
    PUCHAR VmdChildCfg;                             // the controller's configuration space, NULL: not behind a VMD
    ULONG VmdBus;                                   // the VMD function
    ULONG VmdSlot;
    ULONG VmdChild;                                 // index among the VMD's NVMe controllers
    INTERFACE_TYPE VmdMapType;                      // how the CFGBAR is mapped
    ULONG VmdMapBus;
    VMD_DOMAIN Vmd;
    BOOLEAN RemapNoConfig;                          // Intel RST remapped NVMe: no configuration space of its own
    // Which drive this is, compared after every reset (NvmeReinitialize):
    // another drive in its place fails the adapter for good (Replaced)
    BOOLEAN IdentityKnown;                          // set up once: there is an identity to compare
    BOOLEAN Replaced;                               // another drive answered after a reset
    BOOLEAN IdentityHeld;                           // Prev* hold the identity a recovery still has to match
    ULONG PrevLunCount;
    NVME_LUN PrevLuns[NVMEWIN_MAX_LUNS];             // original LUN positions, including holes
#ifdef NVMEWIN_W9X
    NVME_SRB_SIZES9X SrbSizes;
    NVME_SPLIT_STATS9X SplitStats;
    ULONG PortTransferBytes;
    BOOLEAN SplitEnabled;
    PSCSI_REQUEST_BLOCK SplitActiveSrb;
    PUCHAR SplitBuffer;           // uncached staging for a complete split batch
    NVME_SPLIT_CHILD9X SplitChildren[NVME_MAX_QUEUE_SIZE];
    ULONG Bar0RestoreWhy;
#endif
    MSIX_STATE Msi;                                 // MSI-X / MSI on the vector ScsiPort connected
#if !defined(NVMEWIN_W9X)
    BOOLEAN MsiIntMasked;                           /* TRUE after NvmeIntMask, FALSE after NvmeIntUnmask(1) */
    ULONG MsiEntries;
    ULONG MsiLastEntries;
    ULONG MsiElapsed;
#endif
    ULONG MsiLineVector;                            // NT 4.0: the line's vector and IRQL (HalGetInterruptVector)
    ULONG MsiLineIrql;
#if !defined(NVMEWIN_W9X)
    ULONG_PTR MsiLineAffinity;
#endif
} HW_DEVICE_EXTENSION, *PHW_DEVICE_EXTENSION;

// nvmevmd.c
BOOLEAN NvmeIsVmd(IN PUCHAR PciConfig);
BOOLEAN NvmeVmdAttach(IN PHW_DEVICE_EXTENSION DevExt, IN OUT PPORT_CONFIGURATION_INFORMATION ConfigInfo,
                      IN ULONG Bus, IN ULONG Slot, IN PUCHAR VmdConfig, IN ULONG Child);
BOOLEAN NvmeVmdRestore(IN PHW_DEVICE_EXTENSION DevExt);
BOOLEAN NvmeIsRemapHost(IN PUCHAR PciConfig);
BOOLEAN NvmeRemapAttach(IN PHW_DEVICE_EXTENSION DevExt, IN OUT PPORT_CONFIGURATION_INFORMATION ConfigInfo,
                        IN ULONG Bus, IN ULONG Slot, IN PUCHAR PciConfig, IN ULONG Child);

// Windows 9x: pages for the submission queue that takes the BIOS's place
// (up to 256 entries)
#ifdef NVMEWIN_W9X
#define NVMEWIN_BIOS_SQ_PAGES    4
#else
#define NVMEWIN_BIOS_SQ_PAGES    0
#endif

#define NvmeIoQueue(DevExt, i)  ((i) == 0 ? &(DevExt)->IoQueue : &(DevExt)->IoQueueMore[(i) - 1])

//
// Forward declarations of miniport entry points
//
ULONG DriverEntry(IN PVOID DriverObject, IN PVOID Argument2);
ULONG HwFindAdapter(IN PVOID DeviceExtension, IN PVOID HwContext,
                    IN PVOID BusInformation, IN PCHAR ArgumentString,
                    IN OUT PPORT_CONFIGURATION_INFORMATION ConfigInfo,
                    OUT PBOOLEAN Again);
BOOLEAN HwInitialize(IN PVOID DeviceExtension);
BOOLEAN HwStartIo(IN PVOID DeviceExtension, IN PSCSI_REQUEST_BLOCK Srb);
BOOLEAN HwInterrupt(IN PVOID DeviceExtension);
BOOLEAN HwResetBus(IN PVOID DeviceExtension, IN ULONG PathId);
#if (_WIN32_WINNT >= 0x500)
SCSI_ADAPTER_CONTROL_STATUS HwAdapterControl(IN PVOID DeviceExtension,
                                              IN SCSI_ADAPTER_CONTROL_TYPE ControlType,
                                              IN PVOID Parameters);
#else
BOOLEAN HwAdapterState(
    IN PVOID DeviceExtension,
    IN PVOID Context,
    IN BOOLEAN SaveState);
#endif
//
// Helper functions
//
BOOLEAN IsNvmeDevice(UCHAR BaseClass, UCHAR SubClass, UCHAR ProgIf);
VOID NvmeSavePciIdentity(IN PHW_DEVICE_EXTENSION DevExt);
BOOLEAN NvmePciIdentityMatches(IN PHW_DEVICE_EXTENSION DevExt);
BOOLEAN NvmePciBarRelocated(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Bar0, IN ULONG Bar1);
BOOLEAN NvmeFencePci(IN PHW_DEVICE_EXTENSION DevExt);
UCHAR ReadPciConfigByte(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Offset);
USHORT ReadPciConfigWord(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Offset);
ULONG ReadPciConfigDword(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Offset);
VOID WritePciConfigWord(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Offset, IN USHORT Value);
VOID WritePciConfigDword(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Offset, IN ULONG Value);
ULONG GetPciConfig(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Bus, IN ULONG Slot, OUT PVOID Buffer, IN ULONG Length);
VOID PciProbeAccess(IN PHW_DEVICE_EXTENSION DevExt);
#ifdef NVMEWIN_NT31_COMPAT
VOID PciResetProbe(VOID);
#endif
#ifdef NVMEWIN_W9X
BOOLEAN NvmeProbeRecoveryPci(IN PHW_DEVICE_EXTENSION DevExt);
USHORT NvmeClearIntxViaPorts9x(IN PHW_DEVICE_EXTENSION DevExt);
#define NVME_RECOVERY_PCI(DevExt) (!(DevExt)->RemapNoConfig && \
                                  ((DevExt)->VmdChildCfg != NULL || (DevExt)->HpPciViaPorts))
#else
#define NVME_RECOVERY_PCI(DevExt) (!(DevExt)->RemapNoConfig)
#endif
BOOLEAN ArgPresent(IN PCHAR Args, IN PCHAR Key);
ULONG ArgDecimal(IN PCHAR Args, IN PCHAR Key, IN ULONG Default);
VOID ParseNamespacesOff(IN PHW_DEVICE_EXTENSION DevExt, IN PCHAR Args);
BOOLEAN NvmeIsOwnSignature(IN PUCHAR Signature);

//
// NVMe helper functions
//
ULONG NvmeReadReg32(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Offset);
VOID NvmeWriteReg32(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Offset, IN ULONG Value);
ULONGLONG NvmeReadReg64(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Offset);
VOID NvmeWriteReg64(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Offset, IN ULONGLONG Value);
BOOLEAN NvmeWaitForReady(IN PHW_DEVICE_EXTENSION DevExt, IN BOOLEAN WaitForReady);
BOOLEAN NvmeAdminSync(IN PHW_DEVICE_EXTENSION DevExt, IN PNVME_COMMAND Cmd, IN ULONG TimeoutMs);
BOOLEAN NvmeStartController(IN PHW_DEVICE_EXTENSION DevExt);
BOOLEAN NvmeRestorePciDecode(IN PHW_DEVICE_EXTENSION DevExt);
BOOLEAN NvmeReinitialize(IN PHW_DEVICE_EXTENSION DevExt);
VOID NvmeDiscardSetup(IN PHW_DEVICE_EXTENSION DevExt);
VOID NvmeMarkSuperseded(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb);
VOID NvmeCompleteSrb(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb);
VOID NvmeNextRequest(IN PHW_DEVICE_EXTENSION DevExt);
BOOLEAN NvmeCheckState(IN PHW_DEVICE_EXTENSION DevExt);
BOOLEAN NvmeSetPowerState(IN PHW_DEVICE_EXTENSION DevExt, IN UCHAR PowerState);
BOOLEAN NvmeSetVolatileWriteCache(IN PHW_DEVICE_EXTENSION DevExt, IN BOOLEAN Enable);
VOID NvmeArmWatchdog(IN PHW_DEVICE_EXTENSION DevExt);
VOID NvmeEnterPollMode(IN PHW_DEVICE_EXTENSION DevExt);
VOID NvmeBeginRecovery(IN PHW_DEVICE_EXTENSION DevExt);
VOID NvmeControllerGone(IN PHW_DEVICE_EXTENSION DevExt);
BOOLEAN NvmeRetryHeld(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb);
VOID NvmeTrackWrite(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb);
VOID NvmeFailIssuedRequests(IN PHW_DEVICE_EXTENSION DevExt, IN UCHAR Status);
VOID NvmeFailHeldRequests(IN PHW_DEVICE_EXTENSION DevExt, IN UCHAR Status);
USHORT NvmeBuildAdminCommandId(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb, IN ULONG Kind);
VOID NvmeSetSenseFromStatus(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb, IN USHORT Status);
VOID ScsiSetSense(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb, IN UCHAR SenseKey, IN UCHAR Asc, IN UCHAR Ascq);
BOOLEAN ScsiGetLbaCount(IN PSCSI_REQUEST_BLOCK Srb, OUT PULONGLONG Lba, OUT PULONG Count, OUT PBOOLEAN IsWrite, OUT PBOOLEAN Fua);
#ifdef NVMEWIN_W9X
ULONG NvmePortTransferLimit9x(IN PHW_DEVICE_EXTENSION DevExt);
int NvmeSubmitSplit9x(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb,
                     IN ULONGLONG Lba, IN ULONG Blocks, IN BOOLEAN IsWrite, IN BOOLEAN Fua,
                     IN BOOLEAN Ordered);
BOOLEAN NvmeSubmitBounceChild9x(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb,
                               IN PNVME_SPLIT_CHILD9X Child);
VOID NvmeSubmitSplitAfterFlush9x(IN PHW_DEVICE_EXTENSION DevExt);
VOID NvmeRetireSplit9x(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb);
#endif
BOOLEAN NvmeSubmitIoCommand(IN PHW_DEVICE_EXTENSION DevExt, IN PNVME_COMMAND Cmd);
BOOLEAN NvmeSubmitAdminCommand(IN PHW_DEVICE_EXTENSION DevExt, IN PNVME_COMMAND Cmd);
BOOLEAN NvmeProcessAdminCompletion(IN PHW_DEVICE_EXTENSION DevExt);
BOOLEAN NvmeShutdownController(IN PHW_DEVICE_EXTENSION DevExt);
VOID NvmePowerDown(IN PHW_DEVICE_EXTENSION DevExt);
VOID NvmeSetupHmb(IN PHW_DEVICE_EXTENSION DevExt);
BOOLEAN NvmeEnableHmb(IN PHW_DEVICE_EXTENSION DevExt);
VOID NvmeFullPower(IN PHW_DEVICE_EXTENSION DevExt);
VOID NvmeHookDeviceControl(IN PVOID DriverObject);   // nvmepdo.c (2000/XP)
VOID NvmeHookPnp(IN PVOID DriverObject, IN PVOID RegistryPath);             // nvmepdo.c (2000/XP)
VOID NvmeDescribePciBuses(VOID);                     // nvmepdo.c (2000/XP)
#if !defined(NVMEWIN_W9X)
#if (_WIN32_WINNT >= 0x500)
BOOLEAN NvmeIrqCaptTake(ULONG Bus, ULONG Slot, OUT PIRQCAPT_INFO Info);
BOOLEAN NvmeIrqCaptIsa(ULONG Bus, ULONG Slot);
BOOLEAN NvmeOwnLineShared(const IRQCAPT_INFO *Info);
ULONG NvmeCurrentCpu(VOID);                       // nvmepdo.c (2000/XP)
#endif
BOOLEAN NvmeMsiResync(IN PHW_DEVICE_EXTENSION DevExt);
VOID NvmeMsiArmHeld(IN PHW_DEVICE_EXTENSION DevExt);
VOID NvmeMsiEnable(IN PHW_DEVICE_EXTENSION DevExt);
#endif
VOID NvmeIntMask(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Mask);     // INTMS, not with MSI-X
VOID NvmeIntUnmask(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Mask);   // INTMC, not with MSI-X
BOOLEAN NvmeSanitizeController(IN PHW_DEVICE_EXTENSION DevExt);
BOOLEAN NvmeInitializeController(IN PHW_DEVICE_EXTENSION DevExt);
VOID NvmeEnableInterrupts(IN PHW_DEVICE_EXTENSION DevExt);
VOID NvmeProcessGetLogPageCompletion(IN PHW_DEVICE_EXTENSION DevExt, IN USHORT status, USHORT commandId);
BOOLEAN NvmeProcessIoCompletion(IN PHW_DEVICE_EXTENSION DevExt);
VOID NvmeRingDoorbell(IN PHW_DEVICE_EXTENSION DevExt, IN USHORT QueueId, IN BOOLEAN IsSubmission, IN USHORT Value);
VOID NvmeResetIoQueues(IN PHW_DEVICE_EXTENSION DevExt, IN BOOLEAN Clear);
int NvmeBuildReadWriteCommand(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb, IN PNVME_COMMAND Cmd, IN USHORT CommandId);
USHORT NvmeBuildCommandId(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb);
USHORT NvmeBuildFlushCommandId(IN PSCSI_REQUEST_BLOCK Srb);
PSCSI_REQUEST_BLOCK NvmeGetSrbFromCommandId(IN PHW_DEVICE_EXTENSION DevExt, IN USHORT CommandId);
BOOLEAN NvmeIdentifyEx(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG NamespaceId, IN ULONG CNS, IN USHORT CommandId, IN PSCSI_REQUEST_BLOCK Srb);
BOOLEAN NvmeGetLogPageEx(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb, IN UCHAR LogPageId, IN ULONG NamespaceId, IN USHORT CommandId, IN ULONG NumDwords);
VOID NvmeToAtaIdentify(IN PHW_DEVICE_EXTENSION DevExt, OUT PATA_IDENTIFY_DEVICE_STRUCT AtaIdentify);
BOOLEAN NvmeLogPageToScsiLogPage(IN PNVME_SMART_INFO NvmeSmart, IN UCHAR ScsiPageCode, OUT PVOID ScsiLogBuffer, IN ULONG BufferSize, OUT PULONG BytesWritten);

// SCSI helper functions
BOOLEAN ScsiParseSatCommand(IN PSCSI_REQUEST_BLOCK Srb, OUT PUCHAR AtaCommand, OUT PUCHAR AtaFeatures, OUT PUCHAR AtaCylLow, OUT PUCHAR AtaCylHigh);
UCHAR ScsiGetLogPageCodeFromSrb(IN PSCSI_REQUEST_BLOCK Srb);

// helpers for completing SRBs
BOOLEAN ScsiSuccess(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb);
BOOLEAN ScsiBusy(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb);
BOOLEAN ScsiError(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb, IN UCHAR SrbStatus);
BOOLEAN ScsiPending(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Sr, IN int Next);

//
// SMART/IOCTL functions
//
BOOLEAN HandleIO_NVMEWIN(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb);
BOOLEAN HandleIO_SCSIDISK(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb);
BOOLEAN HandleIO_NvmeMini(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb);

// SMART IOCTL handler functions
BOOLEAN HandleSmartGetVersion(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb, IN PSRB_IO_CONTROL srbControl);
BOOLEAN HandleSmartIdentify(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb, IN PSRB_IO_CONTROL srbControl);
BOOLEAN HandleSmartReadAttribs(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb, IN PSRB_IO_CONTROL srbControl);
BOOLEAN HandleSmartEnableDisable(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb, IN PSRB_IO_CONTROL srbControl, IN BOOLEAN Enable);
BOOLEAN HandleSmartReturnStatus(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb, IN PSRB_IO_CONTROL srbControl);
BOOLEAN ScsiHandleInquiry(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb);
#ifdef NVMEWIN_W9X
BOOLEAN ScsiDiagnostic9x(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb);
#endif
BOOLEAN ScsiHandleReadCapacity(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb);
BOOLEAN ScsiHandleReadCapacity16(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb);
BOOLEAN ScsiHandleReadWrite(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb);
BOOLEAN ScsiHandleFlush(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb);
BOOLEAN ScsiHandleLogSense(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb);
BOOLEAN ScsiHandleSatPassthrough(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb);
BOOLEAN ScsiHandleModeSense(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb);
BOOLEAN ScsiHandleReadDefectData10(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb);
BOOLEAN ScsiHandleVerify(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb);
BOOLEAN ScsiHandleUnmap(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb);
BOOLEAN ScsiHandleRequestSense(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb);
BOOLEAN ScsiHandleStartStop(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb);
BOOLEAN ScsiHandleModeSelect(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb);
BOOLEAN ScsiHandleReportLuns(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb);

//
// Completion handlers
//
VOID NvmeProcessUserExtensionCompletion(IN PHW_DEVICE_EXTENSION DevExt, IN USHORT commandId, IN USHORT status, IN PNVME_COMPLETION cqEntry);

//
// PRP list page allocator
//
UCHAR AllocatePrpListPage(IN PHW_DEVICE_EXTENSION DevExt);
BOOLEAN NvmeHotPlugNamespaces(IN PHW_DEVICE_EXTENSION DevExt);
VOID NvmeFreeSrbPages(IN PHW_DEVICE_EXTENSION DevExt, IN PNVME_SRB_EXTENSION SrbExt);
BOOLEAN NvmeUserAdmin(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb, IN PNVME_PASS_THROUGH Pt);
VOID NvmeSubmitAer(IN PHW_DEVICE_EXTENSION DevExt);
VOID NvmeAerReadLog(IN PHW_DEVICE_EXTENSION DevExt);
VOID NvmeAerLogDone(IN PHW_DEVICE_EXTENSION DevExt, IN USHORT Status);
VOID NvmeArmHotPlug(IN PHW_DEVICE_EXTENSION DevExt);
VOID FreePrpListPage(IN PHW_DEVICE_EXTENSION DevExt, IN UCHAR PageIndex);
PVOID GetPrpListPageVirtual(IN PHW_DEVICE_EXTENSION DevExt, IN UCHAR PageIndex);
PHYSICAL_ADDRESS GetPrpListPagePhysical(IN PHW_DEVICE_EXTENSION DevExt, IN UCHAR PageIndex);

//
// Uncached memory allocator
//
#ifdef NVMEWIN_W9X
VOID NvmeCaptureBiosQueue(IN PHW_DEVICE_EXTENSION DevExt);
#endif
BOOLEAN AllocateUncachedMemory(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Size, IN ULONG Alignment,
                               OUT PVOID* VirtualAddress, OUT PHYSICAL_ADDRESS* PhysicalAddress);

#if !defined(NVMEWIN_W9X) && (_WIN32_WINNT >= 0x500)
extern BOOLEAN g_NvmeNt6;                   /* nvmepdo.c: Vista and later */
#endif

#endif // _NVMEWIN_H_
