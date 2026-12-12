// Copyright (c) 2026, Yeo Kheng Meng (Stor98)

#ifndef NVMEWIN_NVME_BAR_H
#define NVMEWIN_NVME_BAR_H

// Pure 9x BAR decisions. PCI dwords use only the low 32 bits of unsigned long,
// including on LP64 test hosts.
#define NVME_PCI_HEADER_SIZE  64
#define NVME_PCI_COMMAND_DWORD 1   // offset 0x04, shared with PCI Status
#define NVME_PCI_BAR_COUNT    6
#define NVME_PCI_LAST_BUS     255UL
#define NVME_PCI_SLOT_COUNT   256UL

typedef struct NvmePrpExtent9x {
    unsigned long Offset;
    unsigned long Length;
    unsigned long long Address;
} NvmePrpExtent9x;

// Return the address only if the entire span is inside the reported extent.
static __inline unsigned long long NvmePrpReuse9x(const NvmePrpExtent9x *Extent,
                                                  unsigned long Offset, unsigned long Want)
{
    unsigned long skip;

    if (Offset < Extent->Offset || Want == 0 || Extent->Address == 0) return 0;
    skip = Offset - Extent->Offset;
    if (skip >= Extent->Length || Want > Extent->Length - skip) return 0;
    if (skip + (Want - 1) > ~0ULL - Extent->Address) return 0;
    return Extent->Address + skip;
}

static __inline int NvmePrpListFits9x(unsigned long Bytes, unsigned long PageSize)
{
    // One list page, with a 64-bit entry for each data page after PRP1.
    return Bytes <= (PageSize / 8) * PageSize;
}

static __inline unsigned short NvmePciHeaderCommand(const unsigned long *Header)
{
    return (unsigned short)(Header[NVME_PCI_COMMAND_DWORD] & 0xFFFFUL);
}

static __inline int NvmePciCommandMatches(unsigned int Requested, unsigned int ReadBack)
{
    // Only I/O decode, memory decode and bus mastering are required.
    return ReadBack != 0xFFFFU && ((Requested ^ ReadBack) & 7U) == 0;
}

static __inline int NvmePciFunctionPresent(unsigned long BytesRead, unsigned long Id)
{
    unsigned long vendor = Id & 0xFFFFUL;

    return BytesRead >= 4 && vendor != 0 && vendor != 0xFFFFUL;
}

static __inline int NvmePciNextSlot(unsigned long *Bus, unsigned long *Slot)
{
    if (++*Slot == NVME_PCI_SLOT_COUNT) {
        *Slot = 0;
        ++*Bus;
    }
    return *Bus <= NVME_PCI_LAST_BUS;
}

enum NvmePollWhy {
    POLL_WHY_NONE, POLL_WHY_IRQ_ZERO, POLL_WHY_NO_IRQ, POLL_WHY_INTX_OFF,
    POLL_WHY_VMD_REMAP, POLL_WHY_MISSED
};

static __inline enum NvmePollWhy NvmeStartPollWhy9x(int IrqZero, int DumpMode, int DirectPci,
                                                     unsigned int Pin, unsigned int Line)
{
    if (IrqZero) return POLL_WHY_IRQ_ZERO;
    if (!DirectPci) return POLL_WHY_VMD_REMAP;
    if (DumpMode || Pin < 1 || Pin > 4 || Line == 0 || Line >= 0xFF) return POLL_WHY_NO_IRQ;
    return POLL_WHY_NONE;
}

static __inline int NvmeIntxEnabled9x(unsigned int Command)
{
    // Require memory decode and bus mastering as well as INTx.
    return Command != 0xFFFFU && (Command & 0x0406U) == 0x0006U;
}

static __inline int NvmeScsiPortIntxVerified9x(int Written, unsigned int Requested,
                                               unsigned int PortBack, int RawAvailable,
                                               unsigned int RawBack)
{
    return Written && NvmePciCommandMatches(Requested, PortBack) && NvmeIntxEnabled9x(PortBack) &&
           (!RawAvailable || NvmeIntxEnabled9x(RawBack));
}

enum NvmeTimerPeriod {
    NvmeTimerIdle, NvmeTimerWatchdog, NvmeTimerPeriodic
};

static __inline enum NvmeTimerPeriod NvmeChooseTimer9x(int NamespacePolling, unsigned long QueueDepth,
                                                       int RequestsIssuedOrHeld, int AdminWork,
                                                       int RecoveryOrDrain)
{
    if (QueueDepth != 0 || RequestsIssuedOrHeld || AdminWork || RecoveryOrDrain) {
        return NvmeTimerWatchdog;
    }
    return NamespacePolling ? NvmeTimerPeriodic : NvmeTimerIdle;
}

static __inline int NvmeBarIs64(unsigned long Low)
{
    return (Low & 7UL) == 4UL;
}

static __inline int NvmeBarMatch(const unsigned long *Bars, unsigned long Count,
                                 unsigned long RangeLo, unsigned long RangeHi)
{
    unsigned long i, lo, hi;

    if (RangeLo == 0 && RangeHi == 0) return 0;
    if (Count > NVME_PCI_BAR_COUNT) Count = NVME_PCI_BAR_COUNT;
    for (i = 0; i < Count; i++) {
        if (Bars[i] & 3UL) continue; // I/O or reserved memory type
        lo = Bars[i] & 0xFFFFFFF0UL;
        hi = 0;
        if (NvmeBarIs64(Bars[i])) {
            if (++i == Count) return 0;
            hi = Bars[i];
        }
        if (lo == RangeLo && hi == RangeHi) return 1;
    }
    return 0;
}

enum NvmeBar0Status {
    NvmeBar0Ok, NvmeBar0Io, NvmeBar0Unassigned, NvmeBar0Above4G, NvmeBar0BadType
};

static __inline enum NvmeBar0Status NvmeBar0Address(unsigned long Low, unsigned long High,
                                                     unsigned long *Base)
{
    if (Low & 1UL) return NvmeBar0Io;
    if (NvmeBarIs64(Low) && High != 0) return NvmeBar0Above4G;
    if ((Low & 2UL) != 0) return NvmeBar0BadType;
    *Base = Low & 0xFFFFFFF0UL;
    return *Base != 0 ? NvmeBar0Ok : NvmeBar0Unassigned;
}

// A zero result requests sizing. The range may identify a different BAR.
static __inline unsigned long NvmeBar0PortLength(unsigned long Base, unsigned long RangeLo,
                                                 unsigned long RangeHi, unsigned long RangeLength,
                                                 int RangeInMemory)
{
    return RangeInMemory && Base == RangeLo && RangeHi == 0 ? RangeLength : 0;
}

static __inline int NvmeBar0LengthValid(unsigned long Base, unsigned long Length)
{
    return Length >= 0x2000UL && Length - 1 <= 0xFFFFFFFFUL - Base;
}

static __inline int NvmeRangesOverlap(unsigned long Lo1, unsigned long End1,
                                      unsigned long Lo2, unsigned long End2)
{
    return Lo1 <= End2 && Lo2 <= End1;
}

static __inline int NvmeMemDesOverlaps9x(unsigned long DesBase, unsigned long DesEnd,
                                         unsigned long Lo, unsigned long End)
{
    return DesBase <= DesEnd && NvmeRangesOverlap(DesBase, DesEnd, Lo, End);
}

static __inline int NvmeCmBetterOwner9x(int Depth, int ContainsOwn, int BestDepth)
{
    return ContainsOwn && Depth > BestDepth;
}

static __inline int NvmePciPmState9x(const unsigned long *Config, unsigned long Dwords)
{
    unsigned long ptr, step, cap;
    int pm = -1;

    if (Dwords <= 0x34 / 4 || !(Config[NVME_PCI_COMMAND_DWORD] & 0x00100000UL)) return -1;
    ptr = Config[0x34 / 4] & 0xFCUL;
    for (step = 0; ptr != 0 && step < 48; ++step) {
        if (ptr < 0x40 || ptr / 4 >= Dwords) return -1;
        cap = Config[ptr / 4];
        if (cap == 0xFFFFFFFFUL) return -1;
        if ((cap & 0xFFUL) == 0x01) {
            if (ptr / 4 + 1 >= Dwords || Config[ptr / 4 + 1] == 0xFFFFFFFFUL) return -1;
            if (pm < 0) pm = (int)(Config[ptr / 4 + 1] & 3UL);
        }
        ptr = (cap >> 8) & 0xFCUL;
    }
    return ptr == 0 ? pm : -1;
}

enum NvmeBar0RestoreWhy {
    NvmeRestoreOk, NvmeRestoreNone, NvmeRestoreNoDecode, NvmeRestoreNotD0,
    NvmeRestoreBadAddress, NvmeRestoreBusy, NvmeRestoreNoPm
};

static __inline enum NvmeBar0RestoreWhy NvmeBar0RestoreCheck9x(unsigned int OriginalCommand, int PmState,
                                                              unsigned long Known, unsigned long Current,
                                                              unsigned long Length)
{
    Known &= 0xFFFFFFFFUL;
    if (Known == 0 || Known == Current) return NvmeRestoreNone;
    if (OriginalCommand == 0xFFFFU || !(OriginalCommand & 2U)) return NvmeRestoreNoDecode;
    if (PmState < 0) return NvmeRestoreNoPm;
    if (PmState > 0) return NvmeRestoreNotD0;
    if (!NvmeBar0LengthValid(Known, Length) || Known % Length != 0 ||
        NvmeRangesOverlap(Known, Known + (Length - 1), Current, Current + (Length - 1))) {
        return NvmeRestoreBadAddress;
    }
    return NvmeRestoreOk;
}

static __inline unsigned long NvmeBar0ProbeLength(unsigned long Base, unsigned long MaskLo,
                                                  unsigned long MaskHi)
{
    unsigned long mask = MaskLo & 0xFFFFFFF0UL;
    unsigned long length;

    // Upper dword address bits may be hardwired to zero above the implemented
    // bits. The implemented upper bits must be contiguous starting at bit 32.
    // A zero low mask implies an aperture of at least 4 GiB or no aperture.
    if ((MaskHi & (MaskHi + 1)) != 0 || mask == 0) return 0;
    length = 0xFFFFFFFFUL - mask + 1;
    if ((length & (length - 1)) != 0 || (Base & (length - 1)) != 0) return 0;
    return length;
}

static __inline int NvmeBarDoorbellsFit(unsigned long Length, unsigned long Dstrd,
                                        unsigned long LastQueueId)
{
    unsigned long lastIndex;

    if (Length < 0x1004UL || Dstrd > 15 || LastQueueId > 0xFFFFUL) return 0;
    lastIndex = 2 * LastQueueId + 1; // CQ head doorbell, including its full dword
    return lastIndex <= (Length - 0x1004UL) / (4UL << Dstrd);
}

#endif
