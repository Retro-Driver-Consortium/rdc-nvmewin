/* SPDX-License-Identifier: MPL-2.0 */
/*
 * msixcore.h - MSI-X / MSI for SCSI miniports (ScsiPort) on Windows NT 3.1
 * (with an MPS HAL patched by NTCPUPAE 1.0), 3.5x, 4.0, 2000, XP and
 * Server 2003 (x86 and x64): the device's message is sent to
 * the IDT vector ScsiPort connected for the device's line or a claimed ISA
 * interrupt. The miniport's HwInterrupt runs unchanged.
 *
 * Derived from msi4nt 1.1.0 (rdc-lib-msi4nt, src/include/msi4nt.h,
 * https://github.com/Retro-Driver-Consortium/rdc-lib-msi4nt),
 * Copyright (c) 2026 Retro Driver Consortium. Original author: Yeo Kheng
 * Meng. Licensed under the Mozilla Public License 2.0; the text is in
 * LICENSE-MPL next to this repository's LICENSE. This file stays under the
 * MPL 2.0 (a file-level licence); the rest of the driver keeps its own.
 *
 * Taken from msi4nt, adapted to a ScsiPort miniport: the capability walk
 * (MsgIrqpWalk), the message encoding (MsgIrqpAddress, MsgIrqpData: fixed
 * delivery, physical destination, edge), the MSI and MSI-X arm and disarm
 * sequences with their read-backs (MsgIrqpMsiArm, MsgIrqpMsixArm,
 * MsgIrqpMsiDisarm, MsgIrqpMsixDisarm, MsgIrqpProbeIntd), the APIC-line
 * check (MsgIrqpIdtVector, MsgIrqpVectorIsApic, MsgIrqpHighAgrees) and the
 * local APIC check (MsgIrqpApicBaseUsable).
 * Modified by ages2001 (2026): no interrupt connect of its own (ScsiPort
 * owns the interrupt object used for I/O). The adaptation includes the
 * ISA-claim paths in msiisa.h and the msi4nt 1.1.0 own-line rule here
 * (MsixOwnLineAllowed). The target CPU is in the line's affinity.
 * Configuration access and the table mapping come from the miniport.
 * The CPU instructions have GCC and MSVC forms, and the disarm that
 * gives the line back clears Interrupt Disable again.
 *
 * Use: fill MSIX_STATE.Io (configuration read and write of the function),
 * call MsixProbe once (HwFindAdapter), MsixArm when the HBA is set up
 * (HwInitialize, after a reset or resume), MsixFallBack when interrupts
 * do not arrive (INTx if connected, then Fast Polling).
 */

#ifndef _MSIXCORE_TYPES_
#define _MSIXCORE_TYPES_

#define MSIX_MODE_NONE          0       /* INTx (or Fast Polling: the driver's choice) */
#define MSIX_MODE_MSI           1
#define MSIX_MODE_MSIX          2

#define MSIX_CFG_VENDOR         0x00
#define MSIX_CFG_COMMAND        0x04
#define MSIX_CFG_STATUS         0x06
#define MSIX_CFG_CAPPTR         0x34
#define MSIX_CMD_MSE            0x0002
#define MSIX_CMD_BME            0x0004
#define MSIX_CMD_INTD           0x0400
#define MSIX_STATUS_CAPLIST     0x0010
#define MSIX_CAPID_PM           0x01
#define MSIX_CAPID_MSI          0x05
#define MSIX_CAPID_MSIX         0x11
#define MSIX_PM_PMCSR           4
#define MSIX_MSI_ENABLE         0x0001
#define MSIX_MSI_MME_MASK       0x0070
#define MSIX_MSI_64BIT          0x0080
#define MSIX_MSI_PVM            0x0100
#define MSIX_MSIX_SIZE_MASK     0x07FF
#define MSIX_MSIX_FMASK         0x4000
#define MSIX_MSIX_ENABLE        0x8000
#define MSIX_VCTRL_MASK         0x00000001UL
#define MSIX_MIN_APIC_VECTOR    0x50
#define MSIX_DEFERRED_LIMIT_USEC (100UL * 100000UL) /* 100 watchdog ticks */

typedef BOOLEAN (*MSIX_CFG_ACCESS)(PVOID Context, ULONG Offset, PVOID Buffer, ULONG Length);

/* another function's first 40h bytes of configuration space (FALSE: none);
   a line number as the system vector (NT 3.x/4.0) */
typedef BOOLEAN (*MSIX_CFG_OTHER)(PVOID Context, ULONG Bus, ULONG Device, ULONG Function, PUCHAR Header40);
typedef ULONG (*MSIX_LINE_MAP)(PVOID MapContext, ULONG Bus, UCHAR Line);

typedef struct _MSIX_STATE {
    /* filled by the driver */
    PVOID Context;
    MSIX_CFG_ACCESS Read;
    MSIX_CFG_ACCESS Write;
    /* MsixProbe */
    ULONG MsiCap;               /* 0 = none */
    ULONG MsixCap;              /* 0 = none */
    ULONG PmCap;
    USHORT MsiControl;
    USHORT MsixControl;
    ULONG TableBir;             /* MSI-X table: BAR index and offset */
    ULONG TableOffset;
    volatile ULONG *Table;      /* mapped by the driver; NULL = MSI only */
    ULONG TableEntries;
    BOOLEAN IntdCapable;
    /* the line ScsiPort connected */
    ULONG IdtVector;
    ULONG Irql;
    BOOLEAN LineUsable;
#if !defined(NVMEWIN_W9X)
    ULONG_PTR Affinity;         /* 0 = unknown */
    ULONG (*CurrentCpu)(VOID);
    BOOLEAN NoLine;             /* the INTx line must stay quiet */
#endif
    /* now */
    ULONG Mode;                 /* MSIX_MODE_* */
    ULONG Wanted;               /* the best mode left to try */
    ULONG ApicId;
#if !defined(NVMEWIN_W9X)
    ULONG ArmedAddress;
    ULONG ArmedData;
    BOOLEAN Deferred;           /* waiting for a target in Affinity */
#endif
    PUCHAR Lapic;               /* local APIC registers, when mapped */
    BOOLEAN HoldMasked;         /* MSI-X: arm with entry 0 masked, MsixUnmask later */
#if defined(NVMEWIN_W9X)
    /* Preserve the pre-MSI-merge layout in the 9x device extension. */
    MSIX_CFG_OTHER PeerRead;
    PVOID PeerContext;
    ULONG PeerBdf[32];          /* bus << 16 | device << 8 | function */
    ULONG PeerCount;
    ULONG PeerCalls;
    UCHAR OwnLine;
    BOOLEAN PeerNoRecheck;      /* NT 3.x/4.0: lines do not move */
#else
    BOOLEAN SharedOk;           /* opted into using a shared PCI line */
    volatile ULONG TargetApicId;
    volatile BOOLEAN TargetKnown;
    ULONG DeferredUsec;
#endif
} MSIX_STATE, *PMSIX_STATE;

#endif /* _MSIXCORE_TYPES_ */

/* MSIXCORE_TYPES_ONLY: the structure alone (a header shared by several
   .c files); the code goes into the one .c file that includes it without */
#if !defined(MSIXCORE_TYPES_ONLY) && !defined(_MSIXCORE_H_)
#define _MSIXCORE_H_

typedef VOID (*MSIX_INT_MASK)(PVOID Context, BOOLEAN Masked);

static BOOLEAN MsixRead8(PMSIX_STATE S, ULONG Off, UCHAR *V) { return S->Read(S->Context, Off, V, 1); }
static BOOLEAN MsixRead16(PMSIX_STATE S, ULONG Off, USHORT *V) { return S->Read(S->Context, Off, V, 2); }
static BOOLEAN MsixRead32(PMSIX_STATE S, ULONG Off, ULONG *V) { return S->Read(S->Context, Off, V, 4); }
static BOOLEAN MsixWrite16(PMSIX_STATE S, ULONG Off, USHORT V) { return S->Write(S->Context, Off, &V, 2); }
static BOOLEAN MsixWrite32(PMSIX_STATE S, ULONG Off, ULONG V) { return S->Write(S->Context, Off, &V, 4); }

/* One aligned 32-bit access to the MSI-X table or the local APIC */
static ULONG MsixMmioRead(volatile ULONG *Register)
{
    volatile ULONG v = *Register;
    return v;
}

static VOID MsixMmioWrite(volatile ULONG *Register, ULONG Value)
{
    *Register = Value;
}

/* ---- CPU: local APIC base MSR, initial APIC ID ---- */

#if defined(MSIXCORE_HOST_TEST)
extern ULONG MsixApicBaseLow(VOID);
extern ULONG MsixApicBaseHigh(VOID);
extern ULONG MsixCpuidApicId(VOID);
extern BOOLEAN MsixCpuHasApic(VOID);
#elif defined(__GNUC__)
static ULONG MsixApicBaseLow(VOID)
{
    ULONG lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0x1B));
    (VOID)hi;
    return lo;
}

static ULONG MsixApicBaseHigh(VOID)
{
    ULONG lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0x1B));
    (VOID)lo;
    return hi;
}

static ULONG MsixCpuidApicId(VOID)
{
    ULONG a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
    (VOID)a; (VOID)c; (VOID)d;
    return b >> 24;
}

/* CPUID leaf 1 EDX bit 9: an on-chip APIC; CPUID itself is there on any
   CPU these drivers run on with an APIC HAL (Pentium and later) */
static BOOLEAN MsixCpuHasApic(VOID)
{
    ULONG a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
    (VOID)a; (VOID)b; (VOID)c;
    return (BOOLEAN)((d >> 9) & 1);
}
#elif defined(_M_AMD64) || defined(_M_X64)
/* The WDK compiler provides these even without the CRT intrin.h. */
unsigned __int64 __readmsr(unsigned long Register);
void __cpuid(int CpuInfo[4], int Function);
#pragma intrinsic(__readmsr, __cpuid)
static ULONG MsixApicBaseLow(VOID) { return (ULONG)__readmsr(0x1B); }
static ULONG MsixApicBaseHigh(VOID) { return (ULONG)(__readmsr(0x1B) >> 32); }
static ULONG MsixCpuidApicId(VOID) { int r[4]; __cpuid(r, 1); return ((ULONG)r[1]) >> 24; }
static BOOLEAN MsixCpuHasApic(VOID) { int r[4]; __cpuid(r, 1); return (BOOLEAN)((((ULONG)r[3]) >> 9) & 1); }
#else
static ULONG MsixApicBaseLow(VOID)
{
    ULONG lo;
    __asm {
        mov ecx, 0x1B
        _emit 0x0F
        _emit 0x32                      /* rdmsr */
        mov lo, eax
    }
    return lo;
}

static ULONG MsixApicBaseHigh(VOID)
{
    ULONG hi;
    __asm {
        mov ecx, 0x1B
        _emit 0x0F
        _emit 0x32                      /* rdmsr */
        mov hi, edx
    }
    return hi;
}

static ULONG MsixCpuidApicId(VOID)
{
    ULONG id;
    __asm {
        push ebx
        mov eax, 1
        xor ecx, ecx
        _emit 0x0F
        _emit 0xA2                      /* cpuid */
        mov id, ebx
        pop ebx
    }
    return id >> 24;
}

static BOOLEAN MsixCpuHasApic(VOID)
{
    ULONG d;
    __asm {
        push ebx
        mov eax, 1
        xor ecx, ecx
        _emit 0x0F
        _emit 0xA2                      /* cpuid */
        mov d, edx
        pop ebx
    }
    return (BOOLEAN)((d >> 9) & 1);
}
#endif

/* msi4nt MsgIrqpApicBaseUsable: the local APIC enabled, not in x2APIC mode */
static BOOLEAN MsixApicBaseUsable(ULONG Low)
{
    return (BOOLEAN)((Low & 0x800UL) != 0 && (Low & 0x400UL) == 0);
}

/* The current CPU's local APIC ID: the APIC's own ID register where it
   is mapped (bits 31:24), else the initial APIC ID from CPUID */
static ULONG MsixCurrentApicId(PMSIX_STATE S)
{
    if (S->Lapic != NULL) return MsixMmioRead((volatile ULONG *)(S->Lapic + 0x20)) >> 24;
    return MsixCpuidApicId();
}

/* msi4nt: fixed delivery, physical destination, edge */
static ULONG MsixAddress(ULONG ApicId) { return 0xFEE00000UL | ((ApicId & 0xFFUL) << 12); }
static ULONG MsixData(ULONG Vector) { return Vector & 0xFFUL; }

/* msi4nt MsgIrqpIdtVector / MsgIrqpVectorIsApic / MsgIrqpHighAgrees: the
   line's system vector is an APIC HAL's (IDT vector 50h-FFh, its low
   byte), and its IRQL is that vector's priority class (x86: less one) */
static BOOLEAN MsixLineCheck(ULONG SystemVector, ULONG Irql, BOOLEAN Amd64, PULONG IdtVector)
{
    ULONG v = SystemVector & 0xFFUL, cls = (v >> 4) & 0xFUL;
    *IdtVector = v;
    if (v < MSIX_MIN_APIC_VECTOR || Irql <= 2) return FALSE;
    return (BOOLEAN)(Amd64 ? (Irql == cls) : (Irql + 1 == cls));
}

/* ---- capability walk (msi4nt MsgIrqpWalk) ---- */

static BOOLEAN MsixWalk(PMSIX_STATE S)
{
    USHORT vendor, status;
    UCHAR ptr, id;
    ULONG count;

    S->MsiCap = S->MsixCap = S->PmCap = 0;
    if (!MsixRead16(S, MSIX_CFG_VENDOR, &vendor) || vendor == 0xFFFF) return FALSE;
    if (!MsixRead16(S, MSIX_CFG_STATUS, &status)) return FALSE;
    if ((status & MSIX_STATUS_CAPLIST) == 0) return TRUE;
    if (!MsixRead8(S, MSIX_CFG_CAPPTR, &ptr)) return FALSE;
    ptr &= 0xFC;
    for (count = 0; count < 48 && ptr >= 0x40; count++) {
        if (!MsixRead8(S, ptr, &id)) return FALSE;
        if (id == MSIX_CAPID_MSI && S->MsiCap == 0) {
            S->MsiCap = ptr;
            if (!MsixRead16(S, ptr + 2UL, &S->MsiControl)) return FALSE;
        } else if (id == MSIX_CAPID_MSIX && S->MsixCap == 0) {
            ULONG table;
            S->MsixCap = ptr;
            if (!MsixRead16(S, ptr + 2UL, &S->MsixControl) || !MsixRead32(S, ptr + 4UL, &table)) return FALSE;
            S->TableBir = table & 7;
            S->TableOffset = table & ~7UL;
            S->TableEntries = (S->MsixControl & MSIX_MSIX_SIZE_MASK) + 1UL;
        } else if (id == MSIX_CAPID_PM && S->PmCap == 0) {
            S->PmCap = ptr;
        }
        if (!MsixRead8(S, ptr + 1UL, &ptr)) return FALSE;
        ptr &= 0xFC;
    }
    if (ptr != 0) {                     /* malformed list: fail closed */
        S->MsiCap = S->MsixCap = 0;
        return FALSE;
    }
    return TRUE;
}

/* ---- command register (msi4nt MsgIrqpCommandBits, MsgIrqpProbeIntd) ---- */

static BOOLEAN MsixCommandBits(PMSIX_STATE S, USHORT Set, USHORT Clear)
{
    USHORT cmd, next;
    if (!MsixRead16(S, MSIX_CFG_COMMAND, &cmd)) return FALSE;
    next = (USHORT)((cmd | Set) & ~Clear);
    return (BOOLEAN)(next == cmd || MsixWrite16(S, MSIX_CFG_COMMAND, next));
}

static BOOLEAN MsixProbeIntd(PMSIX_STATE S)
{
    USHORT cmd, back;
    BOOLEAN works;

    if (!MsixRead16(S, MSIX_CFG_COMMAND, &cmd) || cmd == 0xFFFF) return FALSE;
    if (cmd & MSIX_CMD_INTD) return TRUE;
    if (!MsixWrite16(S, MSIX_CFG_COMMAND, (USHORT)(cmd | MSIX_CMD_INTD))) return FALSE;
    works = (BOOLEAN)(MsixRead16(S, MSIX_CFG_COMMAND, &back) && back != 0xFFFF && (back & MSIX_CMD_INTD));
    /* Restore the original command even when reading the probe failed. */
    return (BOOLEAN)(MsixWrite16(S, MSIX_CFG_COMMAND, cmd) && works);
}

static BOOLEAN MsixInD0(PMSIX_STATE S)
{
    USHORT pmcsr;
    if (S->PmCap == 0) return TRUE;
    return (BOOLEAN)(MsixRead16(S, S->PmCap + MSIX_PM_PMCSR, &pmcsr) && (pmcsr & 3) == 0);
}

static USHORT MsixArmedCommand(PMSIX_STATE S)
{
    return (USHORT)(MSIX_CMD_BME | (S->IntdCapable ? MSIX_CMD_INTD : 0));
}

static BOOLEAN MsixCommandArmed(PMSIX_STATE S)
{
    USHORT cmd, want = MsixArmedCommand(S);
    return (BOOLEAN)(MsixRead16(S, MSIX_CFG_COMMAND, &cmd) && (cmd & want) == want);
}

/* ---- disarm (msi4nt MsgIrqpMsiDisarm, MsgIrqpMsixDisarm) ---- */

static BOOLEAN MsixDisarmMsi(PMSIX_STATE S)
{
    USHORT ctl;
    if (!MsixRead16(S, S->MsiCap + 2UL, &ctl)) return FALSE;
    ctl = (USHORT)(ctl & ~(MSIX_MSI_ENABLE | MSIX_MSI_MME_MASK));
    if (!MsixWrite16(S, S->MsiCap + 2UL, ctl) || !MsixRead16(S, S->MsiCap + 2UL, &ctl)) return FALSE;
    return (BOOLEAN)((ctl & MSIX_MSI_ENABLE) == 0);
}

static BOOLEAN MsixDisarmMsix(PMSIX_STATE S)
{
    USHORT ctl, cmd;
    if (!MsixRead16(S, S->MsixCap + 2UL, &ctl)) return FALSE;
    if (!MsixWrite16(S, S->MsixCap + 2UL, (USHORT)(ctl | MSIX_MSIX_FMASK))) return FALSE;
    ctl = (USHORT)(ctl & ~(MSIX_MSIX_ENABLE | MSIX_MSIX_FMASK));
    if (!MsixWrite16(S, S->MsixCap + 2UL, ctl) || !MsixRead16(S, S->MsixCap + 2UL, &ctl) ||
        (ctl & MSIX_MSIX_ENABLE)) return FALSE;
    if (S->Table != NULL && MsixRead16(S, MSIX_CFG_COMMAND, &cmd) && (cmd & MSIX_CMD_MSE) && MsixInD0(S)) {
        MsixMmioWrite(&S->Table[3], MsixMmioRead(&S->Table[3]) | MSIX_VCTRL_MASK);
    }
    return TRUE;
}

/* A failed config read does not tell us MSI-X is off. Retain the mode
   until it is safe to use the controller's INTMS/INTMC registers. */
static BOOLEAN MsixEnsureMsixOff(PMSIX_STATE S)
{
    USHORT ctl;

    if (!MsixRead16(S, S->MsixCap + 2UL, &ctl)) return FALSE;
    return (BOOLEAN)(ctl == 0xFFFF || !(ctl & MSIX_MSIX_ENABLE) || MsixDisarmMsix(S));
}

/* ---- arm (msi4nt MsgIrqpMsiArm, MsgIrqpMsixArm) ---- */

static BOOLEAN MsixArmMsi(PMSIX_STATE S, ULONG Address, ULONG Data)
{
    USHORT ctl, data16;
    ULONG addr, maskOff, dataOff;
    UCHAR id;

    if (!MsixRead8(S, S->MsiCap, &id) || id != MSIX_CAPID_MSI || !MsixRead16(S, S->MsiCap + 2UL, &ctl) ||
        (ctl & (MSIX_MSI_64BIT | MSIX_MSI_PVM)) != (S->MsiControl & (MSIX_MSI_64BIT | MSIX_MSI_PVM))) {
        return FALSE;
    }
    dataOff = S->MsiCap + ((ctl & MSIX_MSI_64BIT) ? 0x0CUL : 0x08UL);
    maskOff = (ctl & MSIX_MSI_PVM) ? S->MsiCap + ((ctl & MSIX_MSI_64BIT) ? 0x10UL : 0x0CUL) : 0;
    ctl = (USHORT)(ctl & ~(MSIX_MSI_ENABLE | MSIX_MSI_MME_MASK));
    if (!MsixWrite16(S, S->MsiCap + 2UL, ctl) || !MsixWrite32(S, S->MsiCap + 4UL, Address)) return FALSE;
    if ((ctl & MSIX_MSI_64BIT) && !MsixWrite32(S, S->MsiCap + 8UL, 0)) return FALSE;
    if (!MsixWrite16(S, dataOff, (USHORT)Data)) return FALSE;
    if (maskOff != 0 && !MsixWrite32(S, maskOff, 0xFFFFFFFEUL)) return FALSE;
    if (!MsixCommandBits(S, MsixArmedCommand(S), 0)) return FALSE;
    if (!MsixWrite16(S, S->MsiCap + 2UL, (USHORT)(ctl | MSIX_MSI_ENABLE))) return FALSE;
    if (!MsixRead16(S, S->MsiCap + 2UL, &ctl) || !MsixRead32(S, S->MsiCap + 4UL, &addr) ||
        !MsixRead16(S, dataOff, &data16)) return FALSE;
    if ((ctl & MSIX_MSI_ENABLE) == 0 || (ctl & MSIX_MSI_MME_MASK) != 0 || addr != Address ||
        data16 != (USHORT)Data || !MsixCommandArmed(S)) return FALSE;
    return TRUE;
}

static BOOLEAN MsixArmMsix(PMSIX_STATE S, ULONG Address, ULONG Data)
{
    USHORT ctl, cmd;
    ULONG i, vctl;
    UCHAR id;

    if (S->Table == NULL || !MsixRead16(S, MSIX_CFG_COMMAND, &cmd) || (cmd & MSIX_CMD_MSE) == 0 || !MsixInD0(S)) {
        return FALSE;                   /* table not reachable: nothing written */
    }
    if (!MsixRead8(S, S->MsixCap, &id) || id != MSIX_CAPID_MSIX || !MsixRead16(S, S->MsixCap + 2UL, &ctl)) {
        return FALSE;
    }
    ctl = (USHORT)((ctl | MSIX_MSIX_FMASK) & ~MSIX_MSIX_ENABLE);
    if (!MsixWrite16(S, S->MsixCap + 2UL, ctl)) return FALSE;
    ctl = (USHORT)(ctl | MSIX_MSIX_ENABLE);
    if (!MsixWrite16(S, S->MsixCap + 2UL, ctl)) return FALSE;
    for (i = 0; i < S->TableEntries; i++) {
        vctl = MsixMmioRead(&S->Table[i * 4 + 3]);
        MsixMmioWrite(&S->Table[i * 4 + 3], vctl | MSIX_VCTRL_MASK);
    }
    MsixMmioWrite(&S->Table[0], Address);
    MsixMmioWrite(&S->Table[1], 0);
    MsixMmioWrite(&S->Table[2], Data);
    vctl = MsixMmioRead(&S->Table[3]);
    if (!S->HoldMasked) MsixMmioWrite(&S->Table[3], vctl & ~MSIX_VCTRL_MASK);
    vctl = MsixMmioRead(&S->Table[3]);
    if (((vctl & MSIX_VCTRL_MASK) && !S->HoldMasked) || MsixMmioRead(&S->Table[0]) != Address ||
        MsixMmioRead(&S->Table[1]) != 0 || MsixMmioRead(&S->Table[2]) != Data) return FALSE;
    if (!MsixCommandBits(S, MsixArmedCommand(S), 0)) return FALSE;
    ctl = (USHORT)(ctl & ~MSIX_MSIX_FMASK);
    if (!MsixWrite16(S, S->MsixCap + 2UL, ctl) || !MsixRead16(S, S->MsixCap + 2UL, &ctl)) return FALSE;
    return (BOOLEAN)((ctl & MSIX_MSIX_ENABLE) && !(ctl & MSIX_MSIX_FMASK) && MsixCommandArmed(S));
}

/* Another function on the same INTx line (msi4nt's reason to want an
   exclusive line, design record 01): a message on the vector of a level-
   triggered I/O APIC input that another device also asserts can clear the
   local APIC's trigger-mode bit for that vector, and the I/O APIC input
   then never gets its EOI. The firmware's line numbers in configuration
   space (offset 3Ch) tell which functions share a routing link. Read
   gets a function's first 40h bytes; FALSE for no function.
   The MPS HAL of NT 3.x/4.0 gives every PCI function its own number in
   3Ch when the header is read through it (bus-relative levels, not the
   firmware's IRQ), so functions on one I/O APIC input do not look alike
   there. Map (NT 3.x/4.0 builds: HalGetInterruptVector) turns such a
   number into the system vector, and the vectors are compared instead;
   NULL compares both the raw level assigned by PnP and the original
   firmware line. NT 3.x/4.0 pass the same line for both values. */

/* Advance through responding PCI functions, including every header type. */
static BOOLEAN MsixPciPresent(const UCHAR *Header)
{
    return (BOOLEAN)(!(Header[0] == 0xFF && Header[1] == 0xFF) &&
                     !(Header[0] == 0 && Header[1] == 0));
}

static BOOLEAN MsixNextPciFunction(MSIX_CFG_OTHER Read, PVOID Context, ULONG *Next,
                                   ULONG *Bdf, PUCHAR Header)
{
    ULONG bdf, fn;
    BOOLEAN present;

    while (*Next < 256UL * 32 * 8) {
        bdf = (*Next)++;
        fn = bdf & 7;
        present = (BOOLEAN)(Read(Context, bdf >> 8, (bdf >> 3) & 31, fn, Header) &&
                            MsixPciPresent(Header));
        if (fn == 0 && (!present || !(Header[0x0E] & 0x80))) *Next = (bdf | 7) + 1;
        if (present) {
            *Bdf = bdf;
            return TRUE;
        }
    }
    return FALSE;
}

static BOOLEAN MsixPciLine(PUCHAR Header)
{
    /* Endpoints, PCI bridges and CardBus bridges all have Line and Pin. */
    return (BOOLEAN)((Header[0x0E] & 0x7F) <= 2 && Header[0x3D] != 0 &&
                     Header[0x3C] != 0 && Header[0x3C] != 0xFF);
}

static BOOLEAN MsixPciSharesLine(PUCHAR Header, ULONG RawLevel, UCHAR FirmwareLine)
{
    return (BOOLEAN)(MsixPciLine(Header) && (Header[0x3C] == RawLevel || Header[0x3C] == FirmwareLine));
}

static BOOLEAN MsixLineSharedMap(MSIX_CFG_OTHER Read, PVOID Context, ULONG OwnBus, ULONG OwnDevice,
                                 ULONG OwnFunction, ULONG RawLevel, UCHAR FirmwareLine,
                                 MSIX_LINE_MAP Map, PVOID MapContext)
{
    UCHAR h[0x40];
    ULONG next = 0, bdf, own = 0, ownBdf = (OwnBus << 8) | (OwnDevice << 3) | OwnFunction;
    BOOLEAN ownRaw = (BOOLEAN)(RawLevel != 0 && RawLevel < 0xFF);
    BOOLEAN ownFw = (BOOLEAN)(FirmwareLine != 0 && FirmwareLine != 0xFF);

    if (!ownRaw && !ownFw) return TRUE;
    if (Map != NULL) own = Map(MapContext, OwnBus, ownFw ? FirmwareLine : (UCHAR)RawLevel);
    while (MsixNextPciFunction(Read, Context, &next, &bdf, h)) {
        if (bdf == ownBdf) continue;
        if (own != 0) {
            if (MsixPciLine(h) && Map(MapContext, bdf >> 8, h[0x3C]) == own) return TRUE;
        } else if (MsixPciSharesLine(h, RawLevel, FirmwareLine)) {
            return TRUE;
        }
    }
    return FALSE;
}

/* ---- the driver's calls ---- */

#if (_WIN32_WINNT >= 0x500) || defined(MSIXCORE_HOST_TEST)
static BOOLEAN MsixOwnLineAllowed(BOOLEAN NoLine, BOOLEAN SharedOk, BOOLEAN Exclusive, BOOLEAN ScanShared)
{
    BOOLEAN shared = (BOOLEAN)(!NoLine && !SharedOk && Exclusive && ScanShared);
    return (BOOLEAN)(NoLine || SharedOk || (Exclusive && !shared));
}
#endif

/* HwFindAdapter, PASSIVE_LEVEL: capabilities, Interrupt Disable, the line
   ScsiPort connected (SystemVector/Irql: the translated interrupt
   resource on 2000 and later, HalGetInterruptVector on NT 4.0) and the
   local APIC. Allow: MSIX_MODE_MSIX = both, MSIX_MODE_MSI = MSI only,
   MSIX_MODE_NONE = neither. */
static VOID MsixProbe(PMSIX_STATE S, ULONG SystemVector, ULONG Irql, BOOLEAN Amd64, ULONG Allow)
{
    ULONG base;

    S->Mode = MSIX_MODE_NONE;
    S->Wanted = MSIX_MODE_NONE;
    if (Allow == MSIX_MODE_NONE || !MsixWalk(S)) return;
    S->LineUsable = MsixLineCheck(SystemVector, Irql, Amd64, &S->IdtVector);
    if (!S->LineUsable || !MsixCpuHasApic()) return;
    base = MsixApicBaseLow();
    if (!MsixApicBaseUsable(base)) return;
    S->IntdCapable = MsixProbeIntd(S);
    if (S->NoLine && !S->IntdCapable) return;
    if (S->MsixCap != 0 && S->Table != NULL && Allow == MSIX_MODE_MSIX) S->Wanted = MSIX_MODE_MSIX;
    else if (S->MsiCap != 0) S->Wanted = MSIX_MODE_MSI;
}

/* Where the HBA is set up (any IRQL): the best mode still wanted.
   Returns the mode in effect. */
static ULONG MsixArm(PMSIX_STATE S)
{
    ULONG cpu;
    BOOLEAN local = TRUE;

    if (S->Wanted == MSIX_MODE_NONE) return S->Mode;
    if (S->Affinity != 0 && S->CurrentCpu != NULL) {
        cpu = S->CurrentCpu();
        local = (BOOLEAN)(cpu < sizeof(S->Affinity) * 8 && (S->Affinity & ((ULONG_PTR)1 << cpu)));
    }
    if (!local && !S->TargetKnown) {
        S->Deferred = TRUE;
        return S->Mode;
    }
    S->Deferred = FALSE;
    S->DeferredUsec = 0;
    if (local) {
        S->ApicId = MsixCurrentApicId(S);
        S->TargetApicId = S->ApicId;
        S->TargetKnown = TRUE;
    } else {
        S->ApicId = S->TargetApicId;
    }
    S->ArmedAddress = MsixAddress(S->ApicId);
    S->ArmedData = MsixData(S->IdtVector);
    if (S->Wanted == MSIX_MODE_MSIX) {
        S->Mode = MSIX_MODE_MSIX; /* INTMS/INTMC are unsafe from the first enable write. */
        if (MsixArmMsix(S, S->ArmedAddress, S->ArmedData)) return S->Mode;
        S->HoldMasked = FALSE;
        if (!MsixEnsureMsixOff(S)) return S->Mode;
        S->Mode = MSIX_MODE_NONE;
        S->Wanted = (S->MsiCap != 0) ? MSIX_MODE_MSI : MSIX_MODE_NONE;
        if (S->Wanted == MSIX_MODE_NONE) {
            if (!S->NoLine) MsixCommandBits(S, 0, MSIX_CMD_INTD);
            return S->Mode;
        }
    }
    if (MsixArmMsi(S, S->ArmedAddress, S->ArmedData)) {
        S->Mode = MSIX_MODE_MSI;
        return S->Mode;
    }
    MsixDisarmMsi(S);
    S->Wanted = MSIX_MODE_NONE;
    if (!S->NoLine) MsixCommandBits(S, 0, MSIX_CMD_INTD);           /* the INTx line again */
    return S->Mode;
}

static BOOLEAN MsixDeferredExpired(PMSIX_STATE S, ULONG ElapsedUsec)
{
    if (!S->Deferred || S->TargetKnown) return FALSE;
    if (ElapsedUsec < MSIX_DEFERRED_LIMIT_USEC - S->DeferredUsec) {
        S->DeferredUsec += ElapsedUsec;
        return FALSE;
    }
    S->Wanted = MSIX_MODE_NONE;
    S->Deferred = FALSE;
    S->DeferredUsec = 0;
    return TRUE;
}

/* Check configuration state without touching the MSI-X table. */
static BOOLEAN MsixStillArmed(PMSIX_STATE S)
{
    USHORT ctl, cmd, data;
    ULONG addr, high, dataOff;

    if (S->Mode == MSIX_MODE_MSIX) {
        if (!MsixRead16(S, S->MsixCap + 2UL, &ctl) || ctl == 0xFFFF ||
            (ctl & (MSIX_MSIX_ENABLE | MSIX_MSIX_FMASK)) != MSIX_MSIX_ENABLE) return FALSE;
    } else if (S->Mode == MSIX_MODE_MSI) {
        if (!MsixRead16(S, S->MsiCap + 2UL, &ctl) || ctl == 0xFFFF ||
            (ctl & (MSIX_MSI_ENABLE | MSIX_MSI_MME_MASK)) != MSIX_MSI_ENABLE ||
            (ctl & MSIX_MSI_64BIT) != (S->MsiControl & MSIX_MSI_64BIT)) return FALSE;
        dataOff = S->MsiCap + ((ctl & MSIX_MSI_64BIT) ? 0x0CUL : 0x08UL);
        if (!MsixRead32(S, S->MsiCap + 4UL, &addr) || addr != S->ArmedAddress ||
            !MsixRead16(S, dataOff, &data) || data != (USHORT)S->ArmedData) return FALSE;
        if ((ctl & MSIX_MSI_64BIT) &&
            (!MsixRead32(S, S->MsiCap + 8UL, &high) || high != 0)) return FALSE;
    } else {
        return FALSE;
    }
    return (BOOLEAN)(!S->IntdCapable ||
                     (MsixRead16(S, MSIX_CFG_COMMAND, &cmd) && cmd != 0xFFFF && (cmd & MSIX_CMD_INTD)));
}

static VOID MsixModeChanged(PMSIX_STATE S, ULONG OldMode, BOOLEAN Masked, MSIX_INT_MASK IntMask)
{
    if ((OldMode == MSIX_MODE_MSIX && S->Mode != MSIX_MODE_MSIX) ||
        (OldMode == MSIX_MODE_NONE && S->Mode == MSIX_MODE_MSI)) {
        IntMask(S->Context, Masked);
    }
}

static BOOLEAN MsixResync(PMSIX_STATE S, BOOLEAN Masked, MSIX_INT_MASK IntMask)
{
    ULONG oldMode = S->Mode;

    if (oldMode == MSIX_MODE_NONE || MsixStillArmed(S)) return FALSE;
    if (oldMode == MSIX_MODE_MSIX && !MsixEnsureMsixOff(S)) return FALSE;
    S->Mode = MSIX_MODE_NONE;
    MsixModeChanged(S, oldMode, Masked, IntMask);
    return TRUE;
}

static BOOLEAN MsixWatchdogMissed(ULONG Mode, BOOLEAN Found, ULONG Entries, PULONG LastEntries)
{
    BOOLEAN moved = (BOOLEAN)(Entries != *LastEntries);

    *LastEntries = Entries;
    return (BOOLEAN)(Found && (Mode == MSIX_MODE_NONE || !moved));
}

/* Messages did not arrive: the next mode down (MSI-X -> MSI -> INTx).
   Returns TRUE while a message mode is still in effect. */
static BOOLEAN MsixFallBack(PMSIX_STATE S)
{
    if (S->Mode == MSIX_MODE_MSIX) {
        if (!MsixEnsureMsixOff(S)) return TRUE;
        if (S->Wanted != MSIX_MODE_NONE)
            S->Wanted = (S->MsiCap != 0) ? MSIX_MODE_MSI : MSIX_MODE_NONE;
    } else if (S->Mode == MSIX_MODE_MSI) {
        MsixDisarmMsi(S);
        S->Wanted = MSIX_MODE_NONE;
    }
    S->Mode = MSIX_MODE_NONE;
    if (S->Wanted != MSIX_MODE_NONE && MsixArm(S) != MSIX_MODE_NONE) return TRUE;
    if (!S->NoLine) MsixCommandBits(S, 0, MSIX_CMD_INTD);
    return FALSE;
}

/* Back to the INTx line from MSI-X or MSI, for good */
static VOID MsixToIntx(PMSIX_STATE S)
{
    S->Wanted = MSIX_MODE_NONE;
    S->Deferred = FALSE;
    S->DeferredUsec = 0;
    if (S->Mode == MSIX_MODE_MSIX) {
        if (!MsixEnsureMsixOff(S)) return;
    } else if (S->Mode == MSIX_MODE_MSI) MsixDisarmMsi(S);
    S->Mode = MSIX_MODE_NONE;
    if (!S->NoLine) MsixCommandBits(S, 0, MSIX_CMD_INTD);
}

/* MSI-X armed with HoldMasked: entry 0 unmasked (any IRQL). A device
   set up before its interrupt is connected (queues created in HwFindAdapter)
   gets MSI-X enabled first, so that it binds its queues' vectors while
   messages cannot yet be sent. */
static VOID MsixUnmask(PMSIX_STATE S)
{
    if (S->Mode == MSIX_MODE_MSIX && S->Table != NULL) {
        if (S->IntdCapable) MsixCommandBits(S, MSIX_CMD_INTD, 0);
        MsixMmioWrite(&S->Table[3], MsixMmioRead(&S->Table[3]) & ~MSIX_VCTRL_MASK);
        (VOID)MsixMmioRead(&S->Table[3]);
    }
    S->HoldMasked = FALSE;
}

/* Shutdown, power-down, removal: messages off, the line back */
static VOID MsixDisarm(PMSIX_STATE S)
{
    if (S->Mode == MSIX_MODE_MSIX) {
        if (!MsixEnsureMsixOff(S)) return;
    } else if (S->Mode == MSIX_MODE_MSI) MsixDisarmMsi(S);
    if (S->Mode != MSIX_MODE_NONE && !S->NoLine) MsixCommandBits(S, 0, MSIX_CMD_INTD);
    S->Mode = MSIX_MODE_NONE;
    S->Deferred = FALSE;
    S->DeferredUsec = 0;
}

static const char *MsixModeName(ULONG Mode)
{
    return (Mode == MSIX_MODE_MSIX) ? "MSI-X" : (Mode == MSIX_MODE_MSI) ? "MSI" : "INTx";
}

#endif /* _MSIXCORE_H_ */
