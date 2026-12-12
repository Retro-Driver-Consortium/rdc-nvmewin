/* irqcapt.h - Windows 2000 and later: capture and route the START interrupt.
 *
 * Copyright (c) 2026 ages2001
 * License: the license of the driver it is part of (LICENSE in the repository root)
 *
 * Include once in nvmepdo.c. The capture stays available until HwFindAdapter
 * takes it, including when ScsiPort pends START. PnP starts one device at a time.
 */
#ifndef _IRQCAPT_H_
#define _IRQCAPT_H_

#include "irqcaptinfo.h"
#include "irqcaptres.h"
#include "msixcore.h"
#include "msiisa.h"

BOOLEAN ArgPresent(IN PCHAR Args, IN PCHAR Key);

/* WDK 7.1 declares this in ntifs.h, outside the miniport's DDK headers. */
#if !defined(__GNUC__)
NTSYSAPI NTSTATUS NTAPI RtlUnicodeToMultiByteN(PCHAR MultiByteString, ULONG MaxBytesInMultiByteString,
                                              PULONG BytesInMultiByteString, PCWCH UnicodeString,
                                              ULONG BytesInUnicodeString);
#endif

static PDRIVER_DISPATCH g_IrqCaptOrigPnp;
static KSPIN_LOCK g_IrqCaptLock;
static ULONG g_IrqCaptStarts;
static PKTHREAD g_IrqCaptThread;
static BOOLEAN g_IrqCaptValid;
static IRQCAPT_INFO g_IrqCaptInfo;
static CHAR g_IrqCaptArgs[256];
static UCHAR g_IrqCaptCandidates[7];
static ULONG g_IrqCaptCandidateCount;
static BOOLEAN g_IrqCaptOverride;

static NTSTATUS NTAPI
IrqCaptQueryArgs(PWSTR Name, ULONG Type, PVOID Data, ULONG Bytes, PVOID Context, PVOID EntryContext)
{
    ULONG written = 0;

    (VOID)Name;
    (VOID)Context;
    if (Type == REG_BINARY) {
        written = Bytes < sizeof(g_IrqCaptArgs) ? Bytes : sizeof(g_IrqCaptArgs) - 1;
        NvmePdoCopy(g_IrqCaptArgs, Data, written);
    } else if (Type == REG_SZ || Type == REG_EXPAND_SZ) {
        if (Bytes > (sizeof(g_IrqCaptArgs) - 1) * sizeof(WCHAR)) {
            Bytes = (sizeof(g_IrqCaptArgs) - 1) * sizeof(WCHAR);
        }
        RtlUnicodeToMultiByteN(g_IrqCaptArgs, sizeof(g_IrqCaptArgs) - 1, &written, Data, Bytes & ~1UL);
    } else {
        return STATUS_SUCCESS;
    }
    g_IrqCaptArgs[written] = 0;
    *(BOOLEAN *)EntryContext = TRUE;
    return STATUS_SUCCESS;
}

static BOOLEAN IrqCaptSeparator(CHAR Ch)
{
    return (BOOLEAN)(Ch == ' ' || Ch == '\t' || Ch == '\r' || Ch == '\n' || Ch == ',' || Ch == ';');
}

/* MSIIRQ is an entire item. A malformed override cannot claim another IRQ. */
static VOID IrqCaptReadOrder(VOID)
{
    CHAR *p = g_IrqCaptArgs;
    ULONG irq, i;
    CHAR ch;
    static const CHAR prefix[] = "MSIIRQ=";

    while (*p != 0) {
        if (IrqCaptSeparator(*p)) {
            p++;
            continue;
        }
        for (i = 0; i < sizeof(prefix) - 1; i++) {
            ch = p[i];
            if (ch >= 'a' && ch <= 'z') ch = (CHAR)(ch - 'a' + 'A');
            if (ch != prefix[i]) break;
        }
        if (i == sizeof(prefix) - 1) {
            g_IrqCaptOverride = TRUE;
            p += i;
            for (;;) {
                irq = 0;
                if (*p < '0' || *p > '9') break;
                do {
                    irq = irq * 10 + (ULONG)(*p++ - '0');
                    if (irq > 15) goto invalid;
                } while (*p >= '0' && *p <= '9');
                if (irq < 3 || g_IrqCaptCandidateCount == sizeof(g_IrqCaptCandidates)) break;
                g_IrqCaptCandidates[g_IrqCaptCandidateCount++] = (UCHAR)irq;
                if (!*p || IrqCaptSeparator(*p)) return;
                if (*p++ != '+') break;
            }
            goto invalid;
        }
        while (*p && !IrqCaptSeparator(*p)) p++;
    }
    return;

invalid:
    g_IrqCaptCandidateCount = 0;
}

static VOID IrqCaptReadArgs(PUNICODE_STRING RegistryPath)
{
    static const WCHAR suffix[] = L"\\Parameters\\Device";
    RTL_QUERY_REGISTRY_TABLE query[2];
    ULONG bytes;
    PWSTR path;
    BOOLEAN found = FALSE;

    if (RegistryPath == NULL || RegistryPath->Buffer == NULL) return;
    bytes = RegistryPath->Length + sizeof(suffix);
    path = (PWSTR)ExAllocatePoolWithTag(PagedPool, bytes, NVME_PDO_POOL_TAG);
    if (path == NULL) return;
    NvmePdoCopy(path, RegistryPath->Buffer, RegistryPath->Length);
    NvmePdoCopy((PUCHAR)path + RegistryPath->Length, suffix, sizeof(suffix));

    /* MSIISA, MSIIRQ and the front end's MSI=0, MSI=2 and IRQ=0 checks
       use Parameters\Device only. The front end does not read DeviceN. */
    NvmePdoZero(query, sizeof(query));
    query[0].QueryRoutine = IrqCaptQueryArgs;
    query[0].Flags = RTL_QUERY_REGISTRY_NOEXPAND;
    query[0].EntryContext = &found;
    query[0].Name = L"DriverParameters";
    RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, path, query, NULL, NULL);
    if (!found) {
        query[0].Name = L"DriverParameter";
        RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, path, query, NULL, NULL);
    }
    ExFreePool(path);
    IrqCaptReadOrder();
}

static BOOLEAN IrqCaptPciHeader(PVOID Context, ULONG Bus, ULONG Device, ULONG Function, PUCHAR Header)
{
    (VOID)Context;
    return (BOOLEAN)(HalGetBusDataByOffset(PCIConfiguration, Bus, Device | (Function << 5),
                                           Header, 0, 0x40) == 0x40);
}

static ULONGLONG IrqCaptMemoryBar(const UCHAR *Header)
{
    ULONG i, lo, hi;

    for (i = 0; i < 6; i++) {
        lo = MsgIrqpLe32(Header + 0x10 + 4 * i);
        if (lo & 1) continue;                  /* I/O BAR */
        hi = 0;
        if ((lo & 6) == 4) {
            if (++i == 6) break;
            hi = MsgIrqpLe32(Header + 0x10 + 4 * i);
        }
        lo &= ~0xFUL;
        if (lo || hi) return (ULONGLONG)lo | ((ULONGLONG)hi << 32);
    }
    return 0;
}

static VOID IrqCaptFindPci(ULONGLONG Address, IRQCAPT_INFO *Info)
{
    UCHAR h[0x40];
    ULONG bus, dev, fn, fns;

    if (Address == 0) return;
    for (bus = 0; bus < 256; bus++) {
        for (dev = 0; dev < 32; dev++) {
            fns = 1;
            for (fn = 0; fn < fns; fn++) {
                if (!IrqCaptPciHeader(NULL, bus, dev, fn, h) ||
                    MsgIrqpLe16(h) == 0xFFFF || MsgIrqpLe16(h) == 0) {
                    if (fn == 0) break;
                    continue;
                }
                if (fn == 0 && (h[0x0E] & 0x80)) fns = 8;
                if ((h[0x0E] & 0x7F) != 0 || h[11] != 0x01 || h[10] != 0x08 || h[9] != 0x02 ||
                    IrqCaptMemoryBar(h) != Address) continue;
                Info->Bus = bus;
                Info->Device = dev;
                Info->Function = fn;
                Info->FirmwareLine = h[0x3C];
                return;
            }
        }
    }
}

static BOOLEAN IrqCaptCfgRead(PVOID Context, ULONG Offset, PVOID Buffer, ULONG Length)
{
    IRQCAPT_INFO *info = (IRQCAPT_INFO *)Context;
    return (BOOLEAN)(HalGetBusDataByOffset(PCIConfiguration, info->Bus, info->Device | (info->Function << 5),
                                          Buffer, Offset, Length) == Length);
}

static BOOLEAN IrqCaptCfgWrite(PVOID Context, ULONG Offset, PVOID Buffer, ULONG Length)
{
    IRQCAPT_INFO *info = (IRQCAPT_INFO *)Context;
    return (BOOLEAN)(HalSetBusDataByOffset(PCIConfiguration, info->Bus, info->Device | (info->Function << 5),
                                          Buffer, Offset, Length) == Length);
}

static BOOLEAN IrqCaptTryIsa(PDEVICE_OBJECT Device, PIO_STACK_LOCATION Stack, IRQCAPT_INFO *Info,
                            ULONG RawSize, ULONG TranslatedSize)
{
    NVME_PNP_LISTS *slot;
    MSIX_STATE m;
    MSIISA_RESULT result;
    PCM_RESOURCE_LIST raw, translated;
    BOOLEAN claimed;
    USHORT command, readback;

    if (Info->Bus == IRQCAPT_UNKNOWN_BDF || (g_IrqCaptOverride && !g_IrqCaptCandidateCount)) return FALSE;

    NvmePdoZero(&m, sizeof(m));
    m.Context = Info;
    m.Read = IrqCaptCfgRead;
    m.Write = IrqCaptCfgWrite;
    if (!MsixWalk(&m) || (!m.MsiCap && (!m.MsixCap || ArgPresent(g_IrqCaptArgs, "MSI=1"))) ||
        !MsixProbeIntd(&m) || !MsixCpuHasApic() || !MsixApicBaseUsable(MsixApicBaseLow())) return FALSE;

    /* Keep INTx quiet throughout the claim and listen. HwFoundAdapter
       clears INTD if ScsiPort is still connecting the original line. */
    if (!MsixRead16(&m, MSIX_CFG_COMMAND, &command) || command == 0xFFFF ||
        !MsixWrite16(&m, MSIX_CFG_COMMAND, (USHORT)(command | MSIX_CMD_INTD)) ||
        !MsixRead16(&m, MSIX_CFG_COMMAND, &readback) ||
        readback == 0xFFFF || !(readback & MSIX_CMD_INTD)) return FALSE;

    raw = (PCM_RESOURCE_LIST)ExAllocatePoolWithTag(NonPagedPool, RawSize, NVME_PDO_POOL_TAG);
    if (raw == NULL) return FALSE;
    translated = (PCM_RESOURCE_LIST)ExAllocatePoolWithTag(NonPagedPool, TranslatedSize, NVME_PDO_POOL_TAG);
    if (translated == NULL) {
        ExFreePool(raw);
        return FALSE;
    }
    NvmePdoCopy(raw, Stack->Parameters.StartDevice.AllocatedResources, RawSize);
    NvmePdoCopy(translated, Stack->Parameters.StartDevice.AllocatedResourcesTranslated, TranslatedSize);
    slot = NvmeReservePnpLists(Device);
    if (slot == NULL) {
        ExFreePool(raw);
        ExFreePool(translated);
        return FALSE;
    }
    claimed = MsiIsaClaim(Device, g_IrqCaptOverride ? g_IrqCaptCandidates : NULL,
                          g_IrqCaptCandidateCount, &result);
#ifdef NVMEWIN_DBG
    {
        ULONG irq;
        ScsiDebugPrint(0, "NVMe ISA %u:%u.%u IRQ %u vector %02X IRQL %u affinity %p sources %02X\n",
                       Info->Bus, Info->Device, Info->Function, result.Irq, result.Vector,
                       result.Irql, (PVOID)result.Affinity, result.Sources);
        for (irq = 0; irq < 16; irq++) {
            ScsiDebugPrint(0, "NVMe ISA IRQ %u reason %u detail %08X\n", irq, result.Reason[irq], result.Detail[irq]);
        }
    }
#endif
    if (!claimed) {
        NvmeSetPnpLists(slot, NULL, NULL);
        ExFreePool(raw);
        ExFreePool(translated);
        return FALSE;
    }

    IrqCaptReplaceLine(raw, result.Irq, result.Irq, (KAFFINITY)-1);
    IrqCaptReplaceLine(translated, result.Irql, result.Vector, result.Affinity);
    NvmeSetPnpLists(slot, raw, translated);
    Stack->Parameters.StartDevice.AllocatedResources = raw;
    Stack->Parameters.StartDevice.AllocatedResourcesTranslated = translated;
    Info->Route = IRQCAPT_ROUTE_ISA;
    Info->IsaIrq = result.Irq;
    Info->Vector = result.Vector;
    Info->Irql = result.Irql;
    Info->Affinity = result.Affinity;
    return TRUE;
}

static BOOLEAN IrqCaptStart(PDEVICE_OBJECT Device, PIO_STACK_LOCATION Stack, IRQCAPT_INFO *info)
{
    PCM_PARTIAL_RESOURCE_DESCRIPTOR raw, translated, memory, unused;
    ULONG rawSize, translatedSize, decision;

    raw = IrqCaptFindLine(Stack->Parameters.StartDevice.AllocatedResources, &rawSize, &memory);
    translated = IrqCaptFindLine(Stack->Parameters.StartDevice.AllocatedResourcesTranslated, &translatedSize, &unused);
    if (raw == NULL || translated == NULL) return FALSE;

    NvmePdoZero(info, sizeof(*info));
    info->StartDevice = Device;
    info->Vector = translated->u.Interrupt.Vector;
    info->Irql = translated->u.Interrupt.Level;
    info->Affinity = translated->u.Interrupt.Affinity;
    info->Exclusive = (BOOLEAN)(translated->ShareDisposition == CmResourceShareDeviceExclusive);
    info->RawLevel = raw->u.Interrupt.Level;
    info->Bus = info->Device = info->Function = IRQCAPT_UNKNOWN_BDF;
    info->FirmwareLine = 0xFF;
    if (memory != NULL) IrqCaptFindPci((ULONGLONG)memory->u.Memory.Start.QuadPart, info);

    info->AllowNt6 = ArgPresent(g_IrqCaptArgs, "MSINT6=1");
    decision = IrqCaptStartDecision(g_NvmeNt6, info->Exclusive,
                                   ArgPresent(g_IrqCaptArgs, "MSI=0"), ArgPresent(g_IrqCaptArgs, "MSI=2"),
                                   ArgPresent(g_IrqCaptArgs, "IRQ=0"), ArgPresent(g_IrqCaptArgs, "MSIISA=0"),
                                   ArgPresent(g_IrqCaptArgs, "MSIISA=1"));
    if (decision != IRQCAPT_KEEP_LINE &&
        !IrqCaptTryIsa(Device, Stack, info, rawSize, translatedSize) && decision == IRQCAPT_REQUIRE_ISA) {
        info->IsaOnly = TRUE;
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "NVMe ISA-only request could not claim an IRQ; using INTx\n");
#endif
    }
    return TRUE;
}

static NTSTATUS NTAPI
IrqCaptPnpDispatch(IN PDEVICE_OBJECT Device, IN PIRP Irp)
{
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    UCHAR minor = sp->MinorFunction;
    BOOLEAN adapter = (BOOLEAN)(Device->DeviceType == FILE_DEVICE_CONTROLLER);
    NTSTATUS status;

    if (adapter && minor == IRP_MN_START_DEVICE) {
        PKTHREAD thread = KeGetCurrentThread();
        KIRQL irql;
        BOOLEAN first, nested, captured = FALSE;
        IRQCAPT_INFO info;

        KeAcquireSpinLock(&g_IrqCaptLock, &irql);
        first = (BOOLEAN)(++g_IrqCaptStarts == 1);
        if (first) g_IrqCaptValid = FALSE;
        nested = (BOOLEAN)(g_IrqCaptThread == thread);
        if (nested) g_IrqCaptThread = NULL;
        KeReleaseSpinLock(&g_IrqCaptLock, irql);
        if (first) {
            captured = IrqCaptStart(Device, sp, &info);
            if (captured) {
                KeAcquireSpinLock(&g_IrqCaptLock, &irql);
                g_IrqCaptInfo = info;
                g_IrqCaptThread = thread;
                g_IrqCaptValid = TRUE;
                KeReleaseSpinLock(&g_IrqCaptLock, irql);
            }
        } else {
#ifdef NVMEWIN_DBG
            ScsiDebugPrint(0, "NVMe MSI: overlapping adapter START; using the original line\n");
#endif
        }
        status = g_IrqCaptOrigPnp(Device, Irp);
        KeAcquireSpinLock(&g_IrqCaptLock, &irql);
        if (first) {
            g_IrqCaptThread = NULL;
            if (status != STATUS_PENDING) g_IrqCaptValid = FALSE;
        } else if (nested) {
            g_IrqCaptThread = thread;
        }
        --g_IrqCaptStarts;
        KeReleaseSpinLock(&g_IrqCaptLock, irql);
        if (!NT_SUCCESS(status)) {
            MsiIsaWithdraw(Device);
            NvmeFreePnpLists(Device);
        }
        return status;
    }
    status = g_IrqCaptOrigPnp(Device, Irp);
    if (adapter && (minor == IRP_MN_STOP_DEVICE || minor == IRP_MN_REMOVE_DEVICE ||
                    minor == IRP_MN_SURPRISE_REMOVAL)) {
        if (minor == IRP_MN_REMOVE_DEVICE) {
            KIRQL irql;

            KeAcquireSpinLock(&g_IrqCaptLock, &irql);
            if (g_IrqCaptValid && g_IrqCaptInfo.StartDevice == Device) g_IrqCaptValid = FALSE;
            KeReleaseSpinLock(&g_IrqCaptLock, irql);
        }
        MsiIsaWithdraw(Device);
    }
    return status;
}

/* After ScsiPortInitialize. The dump stack does not install this hook. */
static VOID IrqCaptHook(IN PDRIVER_OBJECT Driver, IN PUNICODE_STRING RegistryPath)
{
    KeInitializeSpinLock(&g_IrqCaptLock);
    MsiIsaInitialize(Driver);
    IrqCaptReadArgs(RegistryPath);
    g_IrqCaptOrigPnp = Driver->MajorFunction[IRP_MJ_PNP];
    Driver->MajorFunction[IRP_MJ_PNP] = IrqCaptPnpDispatch;
}

/* Called with the capture lock held. An inline callback can identify its
   START even if the BAR scan got the BDF wrong. Match a deferred callback
   by BDF, including after ScsiPort returns STATUS_PENDING. */
static BOOLEAN IrqCaptMatches(ULONG Bus, ULONG Slot)
{
    return (BOOLEAN)(g_IrqCaptValid && (g_IrqCaptThread == KeGetCurrentThread() ||
                     (g_IrqCaptInfo.Bus != IRQCAPT_UNKNOWN_BDF && g_IrqCaptInfo.Bus == Bus &&
                      (g_IrqCaptInfo.Device | (g_IrqCaptInfo.Function << 5)) == Slot)));
}

/* In HwFindAdapter: the interrupt of this adapter's START, once. */
static BOOLEAN IrqCaptTake(ULONG Bus, ULONG Slot, OUT PIRQCAPT_INFO Info)
{
    KIRQL irql;
    BOOLEAN valid;

    KeAcquireSpinLock(&g_IrqCaptLock, &irql);
    valid = IrqCaptMatches(Bus, Slot);
    if (valid) {
        *Info = g_IrqCaptInfo;
        g_IrqCaptValid = FALSE;
    }
    KeReleaseSpinLock(&g_IrqCaptLock, irql);
    return valid;
}

static BOOLEAN IrqCaptIsa(ULONG Bus, ULONG Slot)
{
    KIRQL irql;
    BOOLEAN isa;

    KeAcquireSpinLock(&g_IrqCaptLock, &irql);
    isa = (BOOLEAN)(IrqCaptMatches(Bus, Slot) && g_IrqCaptInfo.Route == IRQCAPT_ROUTE_ISA);
    KeReleaseSpinLock(&g_IrqCaptLock, irql);
    return isa;
}

#endif /* _IRQCAPT_H_ */
