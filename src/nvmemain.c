//
// SCSI Miniport Driver for Windows 2000
// Copyright (c) 2026, Yeo Kheng Meng (Stor98)
// Windows 9x/NT4 port and changes (nvme9x/nvment): Copyright (c) SweetLow
//

#include "nvmewin.h"
#include "nvmeutil.h"
#ifdef NVMEWIN_W9X
#include "nvmebar.h"
#include "nvmesplit9x.h"
#endif
#if !defined(NVMEWIN_W9X)
#include "msixcore.h"                   // MSI-X / MSI code (MPL-2.0, from msi4nt)
static VOID NvmeMsiProbe(IN PHW_DEVICE_EXTENSION DevExt, IN PCHAR Args, IN UCHAR Line);
static VOID NvmeMsiDisarm(IN PHW_DEVICE_EXTENSION DevExt);
#endif

// The crash dump / hibernation stack calls DriverEntry without a driver object
static BOOLEAN g_DumpMode;
// The disk class driver reads READ CAPACITY(16) when READ CAPACITY(10)
// reports FFFFFFFFh: Server 2003 SP1 and later, XP x64
static BOOLEAN g_Capacity16;
static UCHAR NvmeHotPlugLevel(IN PCHAR Args)
{
    UCHAR level = 0xFF;  // default
    if (Args != NULL) {
        while (*Args != 0) {
            PCHAR start = Args;
            ULONG i;
            static const CHAR key[] = "HOTPLUG=";

            while (*Args != 0 && *Args != ' ' && *Args != '\t' && *Args != ';' && *Args != ',') Args++;
            if (Args - start == sizeof(key) && start[sizeof(key) - 1] >= '0' &&
                start[sizeof(key) - 1] <= '2') {
                for (i = 0; i < sizeof(key) - 1; i++) {
                    CHAR c = start[i];
                    if (c >= 'a' && c <= 'z') c = (CHAR)(c - 'a' + 'A');
                    if (c != key[i]) break;
                }
                if (i == sizeof(key) - 1) level = (UCHAR)(start[i] - '0');
            }
            if (*Args != 0) Args++;
        }
    }
    return level;
}

#if (_WIN32_WINNT < 0x500) && !defined(NVMEWIN_W9X)
// hal.dll, every NT version; KIRQL and KAFFINITY as UCHAR and ULONG
ULONG __stdcall HalGetInterruptVector(INTERFACE_TYPE InterfaceType, ULONG BusNumber, ULONG BusInterruptLevel,
                                      ULONG BusInterruptVector, PUCHAR Irql, PULONG Affinity);

static ULONG NvmeCurrentCpu(VOID)
{
    ULONG cpu;

    // KPCR.Number on x86 NT 3.x/4.0
#if defined(__GNUC__)
    __asm__ volatile("movzbl %%fs:0x51, %0" : "=a"(cpu));
#else
    __asm {
        movzx eax, byte ptr fs:[51h]
        mov cpu, eax
    }
#endif
    return cpu;
}
#endif

#if defined(NVMEWIN_NT31_COMPAT) && !defined(NVMEWIN_W9X)
//
// NT 3.1 with an NTCPUPAE 1.0 MPS HAL: the HAL exports HalGetBusDataByOffset
// and answers an EISA interrupt request for a PCI line when the vector is
// tagged 0x5043xxyy (PCI bus xx, line = BusInterruptLevel). The adapter stays
// on the EISA bus (32-bit DMA) and gets its PCI interrupt, so MSI-X too.
//
#define NVME_PCI_IRQ_TAG 0x50430000UL
BOOLEAN __stdcall MmIsAddressValid(PVOID VirtualAddress);

static BOOLEAN NvmeHalPciLines(VOID)
{
    PUCHAR f = (PUCHAR)HalGetInterruptVector, p;
    ULONG i, j;
    // the import thunk (jmp dword ptr [IAT]) -> the routine in the HAL
    if (f[0] == 0xFF && f[1] == 0x25) f = **(PUCHAR **)(f + 2);
    p = (PUCHAR)((ULONG_PTR)f & ~(ULONG_PTR)0xFFF);
    for (i = 0; i < 4096 && p != NULL; i++, p -= 0x1000) {
        if (!MmIsAddressValid(p)) return FALSE;
        if (p[0] == 'M' && p[1] == 'Z') {
            PUCHAR nt;
            ULONG dirRva, n;
            PULONG names;
            if (*(PULONG)(p + 0x3C) >= 0x1000 || *(PULONG)(p + *(PULONG)(p + 0x3C)) != 0x00004550) continue;
            nt = p + *(PULONG)(p + 0x3C);
            dirRva = *(PULONG)(nt + 0x78);
            if (dirRva == 0 || !MmIsAddressValid(p + dirRva)) return FALSE;
            n = *(PULONG)(p + dirRva + 0x18);
            names = (PULONG)(p + *(PULONG)(p + dirRva + 0x20));
            for (j = 0; j < n; j++) {
                PCHAR s = (PCHAR)(p + names[j]);
                const char *w = "HalGetBusDataByOffset";
                ULONG k;
                for (k = 0; w[k] != 0 && s[k] == w[k]; k++) ;
                if (w[k] == 0 && s[k] == 0) return TRUE;
            }
            return FALSE;
        }
    }
    return FALSE;
}
#endif

#ifdef NVMEWIN_W9X
//
// Windows 9x: VMM _MapPhysToLinear (int 20h VxDCall, VMM device 0001h,
// service 006Ch); SCSIPORT.PDR cannot map memory above 16 MB itself
//
#define NVMEWIN_VMM_DEVICE_ID            0x0001
#define NVMEWIN_MAP_PHYS_TO_LINEAR       0x006C

#ifdef _MSC_VER
__declspec(naked) PVOID __cdecl
NvmeMapPhysToLinear(ULONG PhysAddr, ULONG nBytes, ULONG Flags)
{
    __asm {
        int 0x20
        _emit ((NVMEWIN_MAP_PHYS_TO_LINEAR >> 0) & 0xFF)
        _emit (((NVMEWIN_MAP_PHYS_TO_LINEAR >> 8) & 0xFF) | 0x80)
        _emit ((NVMEWIN_VMM_DEVICE_ID >> 0) & 0xFF)
        _emit ((NVMEWIN_VMM_DEVICE_ID >> 8) & 0xFF)
    }
}
#else
__attribute__((naked)) PVOID __cdecl
NvmeMapPhysToLinear(ULONG PhysAddr, ULONG nBytes, ULONG Flags)
{
    __asm__ volatile(".byte 0xCD, 0x20, 0x6C, 0x80, 0x01, 0x00");
}
#endif

#include "vmmreg.h"
#include "nvmecm9x.h"
#define NVMEWIN_VMM_REGKEY "Software\\RDC\\NVMEWIN"

// CAP readable and VS a 1.x/2.x version: an NVMe controller answers there
static BOOLEAN
NvmeVmmRegistersValid(PVOID Regs)
{
    ULONG capLo, capHi, vs;
    if (Regs == NULL) return FALSE;
    capLo = *(volatile ULONG *)((PUCHAR)Regs + 0x00);
    capHi = *(volatile ULONG *)((PUCHAR)Regs + 0x04);
    vs = *(volatile ULONG *)((PUCHAR)Regs + 0x08);
    if (capLo == 0xFFFFFFFF || (capLo == 0 && capHi == 0)) return FALSE;
    return (BOOLEAN)((vs >> 16) == 1 || (vs >> 16) == 2);
}


//
// Windows 9x: VMM _CopyPageTable (VMM device 0001h, service 0061h, cdecl):
// the page-table entries of linear pages, for the bounce buffer's check
// that a buffer is the linear memory of its physical runs. The same jump
// form as above: VMM returns to our caller.
//
#define NVMEWIN_COPY_PAGE_TABLE          0x0061

#ifdef _MSC_VER
__declspec(naked) ULONG __cdecl
NvmeCopyPageTable(ULONG LinPgNum, ULONG nPages, PULONG PageBuf, ULONG Flags)
{
    __asm {
        int 0x20
        _emit ((NVMEWIN_COPY_PAGE_TABLE >> 0) & 0xFF)
        _emit (((NVMEWIN_COPY_PAGE_TABLE >> 8) & 0xFF) | 0x80)
        _emit ((NVMEWIN_VMM_DEVICE_ID >> 0) & 0xFF)
        _emit ((NVMEWIN_VMM_DEVICE_ID >> 8) & 0xFF)
    }
}
#else
__attribute__((naked)) ULONG __cdecl
NvmeCopyPageTable(ULONG LinPgNum, ULONG nPages, PULONG PageBuf, ULONG Flags)
{
    __asm__ volatile(".byte 0xCD, 0x20, 0x61, 0x80, 0x01, 0x00");
}
#endif

// Several NVMe controllers: every one is claimed by the instance that
// found it, so the next instance does not take it again
static struct {
    ULONG Bus;
    ULONG Slot;
    PHW_DEVICE_EXTENSION Owner;
} g_Claimed[NVMEWIN_MAX_CONTROLLERS];
static ULONG g_ClaimedCount;

static BOOLEAN NvmeIsClaimed(IN ULONG Bus, IN ULONG Slot)
{
    ULONG i;
    for (i = 0; i < g_ClaimedCount; i++) {
        if (g_Claimed[i].Bus == Bus && g_Claimed[i].Slot == Slot) return TRUE;
    }
    return FALSE;
}

static BOOLEAN NvmeClaim(IN ULONG Bus, IN ULONG Slot, IN PHW_DEVICE_EXTENSION Owner)
{
    if (g_ClaimedCount >= NVMEWIN_MAX_CONTROLLERS || NvmeIsClaimed(Bus, Slot)) return FALSE;
    g_Claimed[g_ClaimedCount].Bus = Bus;
    g_Claimed[g_ClaimedCount].Slot = Slot;
    g_Claimed[g_ClaimedCount].Owner = Owner;
    g_ClaimedCount++;
    return TRUE;
}

static VOID NvmeUnclaim(IN ULONG Bus, IN ULONG Slot, IN PHW_DEVICE_EXTENSION Owner)
{
    ULONG i;
    for (i = 0; i < g_ClaimedCount; i++) {
        if (g_Claimed[i].Bus == Bus && g_Claimed[i].Slot == Slot && g_Claimed[i].Owner == Owner) {
            g_Claimed[i] = g_Claimed[--g_ClaimedCount];
            return;
        }
    }
}
#endif

#ifdef NVMEWIN_NT31_COMPAT
// NT 3.1: ScsiPortInitialize refuses the NT 3.50+ structure size before
// HwFindAdapter is ever called
static BOOLEAN g_FindAdapterCalled;
#endif

// --------------------------------------------------------------------------
// IRQ robustness for Win2000/XP (SCSIPORT): force legacy INTx by disabling MSI/MSI-X
// Many modern NVMe controllers come up with MSI-X enabled; XP SCSIPORT does not
// reliably support MSI/MSI-X, resulting in massive timeouts (SpTimeoutSynchronized...).
// --------------------------------------------------------------------------
static VOID NvmeForceLegacyIntx(IN PHW_DEVICE_EXTENSION DevExt)
{
    // PCI conventional header offsets
    const UCHAR PCI_STATUS_OFFSET_LOCAL   = 0x06; // USHORT
    const UCHAR PCI_CAP_PTR_OFFSET_LOCAL  = 0x34; // UCHAR
    const USHORT PCI_STATUS_CAP_LIST      = 0x0010;

    const UCHAR PCI_CAP_ID_MSI  = 0x05;
    const UCHAR PCI_CAP_ID_MSIX = 0x11;

    USHORT status;
    UCHAR  capPtr;
    UCHAR  capId;
    UCHAR  next;
    ULONG  guard;

    status = ReadPciConfigWord(DevExt, PCI_STATUS_OFFSET_LOCAL);
    if (!(status & PCI_STATUS_CAP_LIST)) {
        return;
    }

    capPtr = ReadPciConfigByte(DevExt, PCI_CAP_PTR_OFFSET_LOCAL);
    capPtr = (UCHAR)(capPtr & (UCHAR)~0x03); // DWORD alignment

    guard = 0;
    while (guard < 32 && capPtr >= 0x40 && capPtr < 0x100) {
        capId  = ReadPciConfigByte(DevExt, capPtr);
        next   = ReadPciConfigByte(DevExt, (UCHAR)(capPtr + 1));
        next   = (UCHAR)(next & (UCHAR)~0x03);

        if (capId == PCI_CAP_ID_MSI) {
            // MSI Message Control is a WORD at cap+2; bit0 = MSI Enable
            USHORT msiCtrl;
            USHORT newCtrl;

            msiCtrl = ReadPciConfigWord(DevExt, (UCHAR)(capPtr + 2));
            if (msiCtrl & 0x0001) {
                newCtrl = (USHORT)(msiCtrl & (USHORT)~0x0001);
                WritePciConfigWord(DevExt, (UCHAR)(capPtr + 2), newCtrl);
#ifdef NVMEWIN_DBG
                ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeForceLegacyIntx - MSI disabled (cap=%02X ctrl %04X->%04X)\n",
                               capPtr, msiCtrl, newCtrl);
#endif
            }
        } else if (capId == PCI_CAP_ID_MSIX) {
            // MSI-X Message Control is a WORD at cap+2; bit15 = MSI-X Enable, bit14 = Function Mask
            USHORT msixCtrl;
            USHORT newCtrl;

            msixCtrl = ReadPciConfigWord(DevExt, (UCHAR)(capPtr + 2));
            newCtrl  = msixCtrl;

            // Mask vectors and disable MSI-X
            newCtrl = (USHORT)(newCtrl | 0x4000);           // Function Mask
            newCtrl = (USHORT)(newCtrl & (USHORT)~0x8000);  // MSI-X Enable

            if (newCtrl != msixCtrl) {
                WritePciConfigWord(DevExt, (UCHAR)(capPtr + 2), newCtrl);
#ifdef NVMEWIN_DBG
                ScsiDebugPrint(0, "RDC NVMe driver for Windows: NvmeForceLegacyIntx - MSI-X disabled (cap=%02X ctrl %04X->%04X)\n",
                               capPtr, msixCtrl, newCtrl);
#endif
            }
        }

        if (next == 0 || next == capPtr) {
            break;
        }

        capPtr = next;
        guard++;
    }
}

#if (_WIN32_WINNT >= 0x500)
//
// Text-mode setup (F6) boots with a bare service key: the [Config] values of
// txtsetup.oem reach only the installed system. Without
// Parameters\PnpInterface the XP x64 / Server 2003 x64 ScsiPort fails
// IRP_MN_START_DEVICE before HwFindAdapter (STOP 0x7B), so the driver adds
// the entry the INF would have made. Declared here: miniport.h has no
// registry API.
//
typedef struct _NVMEWIN_UNICODE_STRING {
    USHORT Length;
    USHORT MaximumLength;
    USHORT *Buffer;
} NVMEWIN_UNICODE_STRING, *PNVMEWIN_UNICODE_STRING;

typedef struct _NVMEWIN_OBJECT_ATTRIBUTES {
    ULONG Length;
    PVOID RootDirectory;
    PNVMEWIN_UNICODE_STRING ObjectName;
    ULONG Attributes;
    PVOID SecurityDescriptor;
    PVOID SecurityQualityOfService;
} NVMEWIN_OBJECT_ATTRIBUTES;

LONG __stdcall ZwOpenKey(PVOID *KeyHandle, ULONG DesiredAccess, PVOID ObjectAttributes);
LONG __stdcall ZwCreateKey(PVOID *KeyHandle, ULONG DesiredAccess, PVOID ObjectAttributes,
                           ULONG TitleIndex, PVOID Class, ULONG CreateOptions, PULONG Disposition);
LONG __stdcall ZwSetValueKey(PVOID KeyHandle, PVOID ValueName, ULONG TitleIndex, ULONG Type,
                             PVOID Data, ULONG DataSize);
LONG __stdcall ZwClose(PVOID Handle);
BOOLEAN __stdcall PsGetVersion(PULONG MajorVersion, PULONG MinorVersion, PULONG BuildNumber,
                               PNVMEWIN_UNICODE_STRING CsdVersion);

#define NVMEWIN_OBJ_CASE_INSENSITIVE     0x00000040
#define NVMEWIN_OBJ_KERNEL_HANDLE        0x00000200
#define NVMEWIN_KEY_READ_WRITE           0x0002001F  // KEY_READ | KEY_WRITE
#define NVMEWIN_REG_CREATED_NEW_KEY      1
#define NVMEWIN_REG_DWORD                4

static USHORT g_ParametersName[] = L"Parameters";
static USHORT g_PnpInterfaceName[] = L"PnpInterface";
static USHORT g_PciBusValueName[] = L"5";              // PCIBus

static VOID NvmeInitString(OUT PNVMEWIN_UNICODE_STRING String, IN USHORT *Text, IN ULONG Bytes)
{
    String->Buffer = Text;
    String->Length = (USHORT)(Bytes - sizeof(USHORT));
    String->MaximumLength = (USHORT)Bytes;
}

static VOID NvmeInitAttributes(OUT NVMEWIN_OBJECT_ATTRIBUTES *Oa, IN PNVMEWIN_UNICODE_STRING Name, IN PVOID Root)
{
    Oa->Length = sizeof(NVMEWIN_OBJECT_ATTRIBUTES);
    Oa->RootDirectory = Root;
    Oa->ObjectName = Name;
    Oa->Attributes = NVMEWIN_OBJ_CASE_INSENSITIVE | NVMEWIN_OBJ_KERNEL_HANDLE;
    Oa->SecurityDescriptor = NULL;
    Oa->SecurityQualityOfService = NULL;
}

static VOID NvmeEnsurePnpInterface(IN PVOID RegistryPath)
{
    NVMEWIN_OBJECT_ATTRIBUTES oa;
    NVMEWIN_UNICODE_STRING name;
    PVOID service, params, pnp;
    ULONG disposition = 0;
    ULONG one = 1;
    LONG status;

    if (RegistryPath == NULL) {
        return;
    }

    NvmeInitAttributes(&oa, (PNVMEWIN_UNICODE_STRING)RegistryPath, NULL);
    if (ZwOpenKey(&service, NVMEWIN_KEY_READ_WRITE, &oa) < 0) {
        return;
    }

    NvmeInitString(&name, g_ParametersName, sizeof(g_ParametersName));
    NvmeInitAttributes(&oa, &name, service);
    status = ZwCreateKey(&params, NVMEWIN_KEY_READ_WRITE, &oa, 0, NULL, 0, &disposition);
    if (status >= 0) {
        NvmeInitString(&name, g_PnpInterfaceName, sizeof(g_PnpInterfaceName));
        NvmeInitAttributes(&oa, &name, params);
        status = ZwCreateKey(&pnp, NVMEWIN_KEY_READ_WRITE, &oa, 0, NULL, 0, &disposition);
        if (status >= 0) {
            if (disposition == NVMEWIN_REG_CREATED_NEW_KEY) {
                NvmeInitString(&name, g_PciBusValueName, sizeof(g_PciBusValueName));
                status = ZwSetValueKey(pnp, &name, 0, NVMEWIN_REG_DWORD, &one, sizeof(one));
#ifdef NVMEWIN_DBG
                ScsiDebugPrint(0, "RDC NVMe driver for Windows: DriverEntry - Parameters\\PnpInterface\\5 added (%08X)\n", (ULONG)status);
#endif
            }
            ZwClose(pnp);
        }
        ZwClose(params);
    }
    ZwClose(service);
}
#endif

#if defined(NVMEWIN_W9X) || defined(NVMEWIN_NT31_COMPAT)
/* The Windows 9x loader and the NT 3.1 boot loader do not clear a
   driver's uninitialized data (its RAM holds whatever was there): every
   global that has to start at zero is cleared before anything reads it */
#ifdef NVMEWIN_W9X
static VOID
NvmeZero9x(OUT PVOID Dst, IN ULONG Bytes)
{
    PUCHAR d = (PUCHAR)Dst;
    while (Bytes--) *d++ = 0;
}
#endif

static VOID
NvmeClearGlobals(VOID)
{
#ifdef NVMEWIN_W9X
    NvmeZero9x(&g_Capacity16, sizeof(g_Capacity16));
    NvmeZero9x(&g_Claimed, sizeof(g_Claimed));
    NvmeZero9x(&g_ClaimedCount, sizeof(g_ClaimedCount));
#endif
#ifdef NVMEWIN_NT31_COMPAT
    g_Capacity16 = FALSE;
    g_FindAdapterCalled = FALSE;
    PciResetProbe();
#endif
}
#endif

#if !defined(NVMEWIN_W9X)
/* NT family: NotInboxDriver = 1 in the driver's own service key. IDEWIN
   turns the in-box atdisk and atapi services off on NT 3.1-4.0; an
   "atapi" service that is this driver copied over atapi.sys carries the
   value, and IDEWIN leaves it alone. Declared here: miniport.h has no
   registry API. */
typedef struct { USHORT Length; USHORT MaximumLength; USHORT *Buffer; } NVMEWIN_MARK_STRING;
typedef struct { ULONG Length; PVOID RootDirectory; NVMEWIN_MARK_STRING *ObjectName; ULONG Attributes;
                 PVOID SecurityDescriptor; PVOID SecurityQualityOfService; } NVMEWIN_MARK_ATTRIBUTES;
LONG __stdcall ZwOpenKey(PVOID *KeyHandle, ULONG DesiredAccess, PVOID ObjectAttributes);
LONG __stdcall ZwSetValueKey(PVOID KeyHandle, PVOID ValueName, ULONG TitleIndex, ULONG Type,
                             PVOID Data, ULONG DataSize);
LONG __stdcall ZwClose(PVOID Handle);
static USHORT g_NvmeNotInboxName[] = L"NotInboxDriver";

static VOID
NvmeMarkNotInbox(IN PVOID RegistryPath)
{
    NVMEWIN_MARK_ATTRIBUTES oa;
    NVMEWIN_MARK_STRING name;
    PVOID key;
    ULONG one = 1;

    if (RegistryPath == NULL) return;
    oa.Length = sizeof(oa);
    oa.RootDirectory = NULL;
    oa.ObjectName = (NVMEWIN_MARK_STRING *)RegistryPath;
#if (_WIN32_WINNT < 0x500)
    oa.Attributes = 0x00000040;             /* OBJ_CASE_INSENSITIVE (NT 4.0 rejects OBJ_KERNEL_HANDLE) */
#else
    oa.Attributes = 0x00000240;             /* OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE */
#endif
    oa.SecurityDescriptor = NULL;
    oa.SecurityQualityOfService = NULL;
    if (ZwOpenKey(&key, 0x0002001F, &oa) < 0) return;  /* KEY_READ | KEY_WRITE */
    name.Buffer = g_NvmeNotInboxName;
    name.Length = (USHORT)(sizeof(g_NvmeNotInboxName) - sizeof(USHORT));
    name.MaximumLength = (USHORT)sizeof(g_NvmeNotInboxName);
    ZwSetValueKey(key, &name, 0, 4, &one, sizeof(one));    /* REG_DWORD */
    ZwClose(key);
}
#endif

//
// DriverEntry - Main entry point
//
ULONG DriverEntry(IN PVOID DriverObject, IN PVOID Argument2)
{
    HW_INITIALIZATION_DATA hwInitData;
    ULONG status;
#if (_WIN32_WINNT < 0x500)
    ULONG HwContext[3];                     // bus, slot, controller behind an Intel VMD
#endif

#if defined(NVMEWIN_W9X) || defined(NVMEWIN_NT31_COMPAT)
    NvmeClearGlobals();
#endif
    g_DumpMode = (BOOLEAN)(DriverObject == NULL);

#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: DriverEntry called%s\n", g_DumpMode ? " (dump)" : "");
#endif

#if !defined(NVMEWIN_W9X)
    if (!g_DumpMode) {
        NvmeMarkNotInbox(Argument2);
    }
#endif
#if (_WIN32_WINNT >= 0x500)
    if (!g_DumpMode) {
        NvmeEnsurePnpInterface(Argument2);
    }
#if defined(_AMD64_)
    g_Capacity16 = TRUE;
#else
    {
        ULONG major = 0, minor = 0, build = 0;
        NVMEWIN_UNICODE_STRING csd;
        csd.Length = 0;
        csd.MaximumLength = 0;
        csd.Buffer = NULL;
        PsGetVersion(&major, &minor, &build, &csd);
        g_Capacity16 = (BOOLEAN)(major > 5 || (major == 5 && minor >= 2 && (build > 3790 || csd.Length != 0)));
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: Windows %u.%u.%u%s\n", major, minor, build,
                       g_Capacity16 ? ", READ CAPACITY(16) used" : "");
#endif
    }
#endif
#endif

    // Zero out the initialization data structure
    memset(&hwInitData, 0, sizeof(HW_INITIALIZATION_DATA));

    // Set size of structure: NT 3.50-4.0 accept it up to DeviceId
#ifdef NVMEWIN_NT31_COMPAT
    hwInitData.HwInitializationDataSize = NVMEWIN_HWINIT_SIZE_NT35;
#elif defined(NVMEWIN_W9X)
    /* SCSIPORT.PDR fails any structure larger than 4Ch bytes (up to
       DeviceId) with "Init Failure", before HwFindAdapter is called */
    hwInitData.HwInitializationDataSize = (ULONG)FIELD_OFFSET(HW_INITIALIZATION_DATA, DeviceId) + sizeof(PVOID);
#else
    hwInitData.HwInitializationDataSize = sizeof(HW_INITIALIZATION_DATA);
#endif

    // Set entry points
    hwInitData.HwInitialize = HwInitialize;
    hwInitData.HwStartIo = HwStartIo;
    hwInitData.HwInterrupt = HwInterrupt;
    hwInitData.HwFindAdapter = HwFindAdapter;
    hwInitData.HwResetBus = HwResetBus;
#if (_WIN32_WINNT >= 0x500)
    hwInitData.HwAdapterControl = HwAdapterControl;
#else
    hwInitData.HwAdapterState = HwAdapterState;
#endif

    // Set driver-specific parameters
    hwInitData.AdapterInterfaceType = PCIBus;  // Change as needed
    hwInitData.DeviceExtensionSize = sizeof(HW_DEVICE_EXTENSION);
    hwInitData.SpecificLuExtensionSize = 0;
    hwInitData.SrbExtensionSize = sizeof(NVME_SRB_EXTENSION);  // Required for PRP list tracking
    hwInitData.NumberOfAccessRanges = 1;
    hwInitData.MapBuffers = TRUE;
    hwInitData.NeedPhysicalAddresses = TRUE;
    // The dump stack completes one request at a time (Fast Polling)
    hwInitData.TaggedQueuing = (BOOLEAN)!g_DumpMode;
    hwInitData.AutoRequestSense = TRUE;
    hwInitData.MultipleRequestPerLu = (BOOLEAN)!g_DumpMode;
#ifdef NVMEWIN_W9X
    hwInitData.TaggedQueuing = FALSE;
    hwInitData.MultipleRequestPerLu = FALSE;
#endif

#if (_WIN32_WINNT < 0x500)
    // Vendor/Device IDs (for PCI devices)
    hwInitData.VendorIdLength = 0;
    hwInitData.VendorId = NULL;
    hwInitData.DeviceIdLength = 0;
    hwInitData.DeviceId = NULL;

    HwContext[0] = 0;
    HwContext[1] = 0;
    HwContext[2] = 0;
#endif
#if (_WIN32_WINNT >= 0x500) && !defined(NVMEWIN_W9X)
    if (!g_DumpMode) NvmeDescribePciBuses();    // nvmepdo.c
#endif
    // Call port driver
    status = ScsiPortInitialize(DriverObject, Argument2,
                                &hwInitData, 
#if (_WIN32_WINNT >= 0x500)
                                NULL
#else
                                HwContext
#endif
                            );

#ifdef NVMEWIN_NT31_COMPAT
    // NT 3.1 refuses any other structure size before HwFindAdapter is ever
    // called, and has no PCI bus to scan: retry with its 40h-byte layout on
    // the ISA bus. The PCI functions are then found through the ports.
    if (status != 0 && !g_FindAdapterCalled) {
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: DriverEntry - status 0x%08X, retrying with the NT 3.1 layout\n", status);
#endif
        hwInitData.HwInitializationDataSize = NVMEWIN_HWINIT_SIZE_NT31;
        hwInitData.AdapterInterfaceType = Isa;
        HwContext[0] = 0;
        HwContext[1] = 0;
        HwContext[2] = 0;
        status = ScsiPortInitialize(DriverObject, Argument2, &hwInitData, HwContext);
    }
#endif

#if (_WIN32_WINNT >= 0x500)
    if (!g_DumpMode && status == 0) {
        NvmeHookDeviceControl(DriverObject);
        NvmeHookPnp(DriverObject, Argument2);
    }
#endif
#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: DriverEntry exiting with status 0x%08X\n", status);
#endif
    return status;
}

#ifdef NVMEWIN_W9X
static PACCESS_RANGE NvmePortRange9x(IN PPORT_CONFIGURATION_INFORMATION ConfigInfo)
{
    if (ConfigInfo->AccessRanges == NULL || ConfigInfo->NumberOfAccessRanges == 0) return NULL;
    return &(*ConfigInfo->AccessRanges)[0];
}

static BOOLEAN NvmeReadConfig9x(IN PHW_DEVICE_EXTENSION DevExt, OUT PULONG Header, IN ULONG Length)
{
    ULONG bytes = GetPciConfig(DevExt, DevExt->BusNumber, DevExt->SlotNumber, Header, Length);

    return (BOOLEAN)(bytes == Length && NvmePciFunctionPresent(bytes, Header[0]) &&
                     (USHORT)Header[0] == DevExt->VendorId && (USHORT)(Header[0] >> 16) == DevExt->DeviceId);
}

static BOOLEAN NvmeWriteConfig9x(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Offset,
                                IN PVOID Value, IN ULONG Size)
{
    return (BOOLEAN)(ScsiPortSetBusDataByOffset(DevExt, PCIConfiguration, DevExt->BusNumber,
                                               DevExt->SlotNumber, Value, Offset, Size) == Size);
}

static BOOLEAN NvmeReadCommand9x(IN PHW_DEVICE_EXTENSION DevExt, OUT PUSHORT Command)
{
    ULONG header[NVME_PCI_COMMAND_DWORD + 1] = {0};

    if (DevExt->VmdChildCfg != NULL) {
        *Command = ReadPciConfigWord(DevExt, PCI_COMMAND_OFFSET);
        return *Command != 0xFFFF;
    }
    if (!NvmeReadConfig9x(DevExt, header, sizeof(header))) return FALSE;
    *Command = NvmePciHeaderCommand(header);
    return *Command != 0xFFFF;
}

static BOOLEAN NvmeSetCommand9x(IN PHW_DEVICE_EXTENSION DevExt, IN USHORT Command)
{
    USHORT back;
    BOOLEAN written = TRUE;

    if (DevExt->VmdChildCfg != NULL) {
        WritePciConfigWord(DevExt, PCI_COMMAND_OFFSET, Command);
    } else {
        written = NvmeWriteConfig9x(DevExt, PCI_COMMAND_OFFSET, &Command, sizeof(Command));
    }
    return (BOOLEAN)(NvmeReadCommand9x(DevExt, &back) && NvmePciCommandMatches(Command, back) && written);
}

static VOID NvmeRestoreCommand9x(IN PHW_DEVICE_EXTENSION DevExt, IN USHORT Command)
{
    BOOLEAN restored;

    if (DevExt->HpPciViaPorts) {
        USHORT back;

        WritePciConfigWord(DevExt, PCI_COMMAND_OFFSET, Command);
        back = ReadPciConfigWord(DevExt, PCI_COMMAND_OFFSET);
        restored = (BOOLEAN)(NvmePciCommandMatches(Command, back) &&
                             !((Command ^ back) & PCI_INTERRUPT_DISABLE));
    } else {
        restored = NvmeSetCommand9x(DevExt, Command);
    }
    if (!restored) {
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe 9x: PCI command %04X restore failed\n", Command);
#endif
    }
}

// Only call ScsiPort's PCI services from the two startup callbacks. IOS
// recovery uses the validated raw PCI path.
static BOOLEAN NvmeEnableStartIntx9x(IN PHW_DEVICE_EXTENSION DevExt, IN BOOLEAN Force)
{
    USHORT command = 0xFFFF, portBack = 0xFFFF, rawBack = 0xFFFF;
    BOOLEAN portWritten = FALSE;

    NvmeReadCommand9x(DevExt, &command);
    if (!Force && NvmeIntxEnabled9x(command) &&
        (!DevExt->HpPciViaPorts ||
         NvmeIntxEnabled9x(ReadPciConfigWord(DevExt, PCI_COMMAND_OFFSET)))) {
        return TRUE;
    }
    if (command != 0xFFFF) {
        command = (USHORT)(command & ~PCI_INTERRUPT_DISABLE);
        portWritten = NvmeWriteConfig9x(DevExt, PCI_COMMAND_OFFSET, &command, sizeof(command));
        NvmeReadCommand9x(DevExt, &portBack);
        if (DevExt->HpPciViaPorts) rawBack = ReadPciConfigWord(DevExt, PCI_COMMAND_OFFSET);
        if (NvmeScsiPortIntxVerified9x(portWritten, command, portBack, DevExt->HpPciViaPorts, rawBack)) {
            return TRUE;
        }
    }
    if (DevExt->HpPciViaPorts) {
        rawBack = NvmeClearIntxViaPorts9x(DevExt);
        portBack = 0xFFFF;
        NvmeReadCommand9x(DevExt, &portBack);
    }
#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe 9x: INTx retry, ScsiPort write=%u Command=%04X, raw Command=%04X\n",
                   portWritten, portBack, rawBack);
#endif
    // The direct readback is authoritative after the port path failed.
    return (BOOLEAN)NvmeIntxEnabled9x(rawBack);
}

static BOOLEAN NvmeSizeBar0_9x(IN PHW_DEVICE_EXTENSION DevExt, IN USHORT Command,
                              IN ULONG Lo, IN ULONG Hi, OUT PULONG MaskLo, OUT PULONG MaskHi)
{
    ULONG header[PCI_BASE_ADDRESS_1 / 4 + 1];
    ULONG ones = 0xFFFFFFFF;
    BOOLEAN is64 = (BOOLEAN)NvmeBarIs64(Lo);
    BOOLEAN ok, restored;
    USHORT off = (USHORT)(Command & ~(PCI_ENABLE_MEMORY_SPACE | PCI_ENABLE_IO_SPACE));

    if (!NvmeSetCommand9x(DevExt, off)) {
        NvmeRestoreCommand9x(DevExt, Command);
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe 9x: could not verify decode off for BAR0 sizing\n");
#endif
        return FALSE;
    }

    ok = NvmeWriteConfig9x(DevExt, PCI_BASE_ADDRESS_0, &ones, sizeof(ones));
    if (is64 && !NvmeWriteConfig9x(DevExt, PCI_BASE_ADDRESS_1, &ones, sizeof(ones))) ok = FALSE;
    if (NvmeReadConfig9x(DevExt, header, sizeof(header))) {
        *MaskLo = header[PCI_BASE_ADDRESS_0 / 4];
        *MaskHi = is64 ? header[PCI_BASE_ADDRESS_1 / 4] : 0xFFFFFFFF;
    } else {
        ok = FALSE;
    }

    restored = !is64 || NvmeWriteConfig9x(DevExt, PCI_BASE_ADDRESS_1, &Hi, sizeof(Hi));
    if (!NvmeWriteConfig9x(DevExt, PCI_BASE_ADDRESS_0, &Lo, sizeof(Lo))) restored = FALSE;
    if (!NvmeReadConfig9x(DevExt, header, sizeof(header)) || header[PCI_BASE_ADDRESS_0 / 4] != Lo ||
        (is64 && header[PCI_BASE_ADDRESS_1 / 4] != Hi)) {
        // Leave decode off if the original BAR address cannot be verified.
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe 9x: BAR0 restore readback failed, decode left off\n");
#endif
        return FALSE;
    }
    if (!NvmeSetCommand9x(DevExt, Command)) {
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe 9x: PCI command restore failed after BAR0 sizing\n");
#endif
        return FALSE;
    }
    return (BOOLEAN)(ok && restored);
}

static BOOLEAN NvmeLocateBar0_9x(IN PHW_DEVICE_EXTENSION DevExt, IN OUT PACCESS_RANGE Range,
                                 OUT PUSHORT SavedCommand)
{
    ULONG header[NVME_PCI_HEADER_SIZE / sizeof(ULONG)];
    ULONG lo, hi, base, length, maskLo, maskHi;
    USHORT command, originalCommand;
    enum NvmeBar0Status status;

    if (!NvmeReadConfig9x(DevExt, header, sizeof(header)) ||
        !NvmeBarMatch(header + PCI_BASE_ADDRESS_0 / 4, NVME_PCI_BAR_COUNT,
                      Range->RangeStart.LowPart, Range->RangeStart.HighPart)) {
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe 9x: config header unavailable or resource changed\n");
#endif
        return FALSE;
    }
    lo = header[PCI_BASE_ADDRESS_0 / 4];
    hi = header[PCI_BASE_ADDRESS_1 / 4];
    status = NvmeBar0Address(lo, hi, &base);
    if (status != NvmeBar0Ok) {
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe 9x: rejected BAR0 %08X %08X (reason %u: 1 I/O, 2 unassigned, 3 above 4GiB, 4 type)\n",
                       lo, hi, status);
#endif
        return FALSE;
    }

    originalCommand = NvmePciHeaderCommand(header);
    if (originalCommand == 0xFFFF) return FALSE;
    length = NvmeBar0PortLength(base, Range->RangeStart.LowPart,
                                 Range->RangeStart.HighPart, Range->RangeLength, Range->RangeInMemory);
    if (length == 0) {
        if (!NvmeSizeBar0_9x(DevExt, originalCommand, lo, hi, &maskLo, &maskHi)) return FALSE;
        length = NvmeBar0ProbeLength(base, maskLo, maskHi);
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe 9x: BAR0 probe mask %08X%08X, length %08X\n", maskHi, maskLo, length);
#endif
    }
    if (!NvmeBar0LengthValid(base, length)) {
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe 9x: rejected BAR0 %08X length %08X\n", base, length);
#endif
        return FALSE;
    }

    // Hold INTx off until the controller's interrupt mask is in place.
    command = (USHORT)(originalCommand | PCI_ENABLE_MEMORY_SPACE | PCI_ENABLE_BUS_MASTER |
                       PCI_INTERRUPT_DISABLE);
    if (!NvmeSetCommand9x(DevExt, command)) {
        NvmeRestoreCommand9x(DevExt, originalCommand);
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe 9x: failed to enable BAR0 memory decode and bus mastering\n");
#endif
        return FALSE;
    }
    Range->RangeStart = ScsiPortConvertUlongToPhysicalAddress(base);
    Range->RangeLength = length;
    Range->RangeInMemory = TRUE;
    *SavedCommand = originalCommand;
    return TRUE;
}


static BOOLEAN NvmeProgramBar0_9x(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Lo, IN ULONG Hi,
                                  IN USHORT Command)
{
    ULONG header[NVME_PCI_HEADER_SIZE / sizeof(ULONG)];
    BOOLEAN is64 = (BOOLEAN)NvmeBarIs64(Lo);
    BOOLEAN written;
    USHORT off = (USHORT)(Command & ~PCI_ENABLE_MEMORY_SPACE);

    if (!NvmeSetCommand9x(DevExt, off)) return FALSE;
    written = NvmeWriteConfig9x(DevExt, PCI_BASE_ADDRESS_0, &Lo, sizeof(Lo));
    if (is64 && !NvmeWriteConfig9x(DevExt, PCI_BASE_ADDRESS_1, &Hi, sizeof(Hi))) written = FALSE;
    // Verify the BAR pair before allowing memory decode.
    if (!NvmeReadConfig9x(DevExt, header, sizeof(header)) || header[PCI_BASE_ADDRESS_0 / 4] != Lo ||
        (is64 && header[PCI_BASE_ADDRESS_1 / 4] != Hi)) return FALSE;
    return (BOOLEAN)(written && NvmeSetCommand9x(DevExt, Command));
}

static int NvmeReadPmState9x(IN PHW_DEVICE_EXTENSION DevExt, IN const ULONG *Header)
{
    ULONG config[256 / sizeof(ULONG)], i;

    if (!NvmeReadConfig9x(DevExt, config, sizeof(config))) {
        ULONG savedBar0 = DevExt->HpPciBar0;
        BOOLEAN savedViaPorts = DevExt->HpPciViaPorts, rawAvailable;

        // Validate the raw PCI mapping before bypassing a short ScsiPort read.
        DevExt->HpPciBar0 = Header[PCI_BASE_ADDRESS_0 / 4];
        rawAvailable = NvmeProbeRecoveryPci(DevExt);
        DevExt->HpPciBar0 = savedBar0;
        if (!rawAvailable) return -1;

        DevExt->HpPciViaPorts = TRUE;
        for (i = NVME_PCI_HEADER_SIZE; i < sizeof(config); i += sizeof(ULONG)) {
            config[i / sizeof(ULONG)] = ReadPciConfigDword(DevExt, i);
        }
        DevExt->HpPciViaPorts = savedViaPorts;
    }
    for (i = 0; i < NVME_PCI_HEADER_SIZE / sizeof(ULONG); ++i) config[i] = Header[i];
    return NvmePciPmState9x(config, sizeof(config) / sizeof(config[0]));
}

static BOOLEAN NvmeRestoreBar0_9x(IN PHW_DEVICE_EXTENSION DevExt, IN OUT PACCESS_RANGE Range,
                                  IN USHORT OriginalCommand)
{
    CHAR name[24];
    ULONG config[NVME_PCI_HEADER_SIZE / sizeof(ULONG)];
    ULONG phys = Range->RangeStart.LowPart, length = Range->RangeLength;
    ULONG known, lo, hi, base, newLo;
    USHORT command;
    PVOID regs = NvmeMapPhysToLinear(phys, 0x1000, 0);
    enum NvmeBar0RestoreWhy why = NvmeRestoreNone;
    BOOLEAN usable = TRUE;
    int pm = -1;

    VmmRegFunctionName(name, "BAR0", DevExt->BusNumber, DevExt->SlotNumber);
    known = VmmRegGetUlong(NVMEWIN_VMM_REGKEY, name);
    if (regs == (PVOID)0xFFFFFFFF) regs = NULL;
    if (NvmeVmmRegistersValid(regs)) {
        if (known != phys) VmmRegSetUlong(NVMEWIN_VMM_REGKEY, name, phys);
        goto done;
    }

    if (NvmeReadConfig9x(DevExt, config, sizeof(config))) pm = NvmeReadPmState9x(DevExt, config);
    why = NvmeBar0RestoreCheck9x(OriginalCommand, pm, known, phys, length);
    if (why != NvmeRestoreOk) goto done;

    lo = config[PCI_BASE_ADDRESS_0 / 4];
    hi = config[PCI_BASE_ADDRESS_1 / 4];
    command = (USHORT)(OriginalCommand | PCI_ENABLE_MEMORY_SPACE | PCI_ENABLE_BUS_MASTER |
                       PCI_INTERRUPT_DISABLE);
    if (NvmeBar0Address(lo, hi, &base) != NvmeBar0Ok || base != phys ||
        !NvmePciCommandMatches(command, NvmePciHeaderCommand(config))) {
        why = NvmeRestoreBadAddress;
        goto done;
    }
    if (!NvmeCmRangeFree9x(known, known + (length - 1), phys)) {
        why = NvmeRestoreBusy;
        goto done;
    }

    newLo = known | (lo & 0xFUL);
    if (NvmeProgramBar0_9x(DevExt, newLo, 0, command) &&
        NvmeReadConfig9x(DevExt, config, NVME_PCI_HEADER_SIZE) &&
        config[PCI_BASE_ADDRESS_0 / 4] == newLo &&
        (!NvmeBarIs64(lo) || config[PCI_BASE_ADDRESS_1 / 4] == 0)) {
        regs = NvmeMapPhysToLinear(known, 0x1000, 0);
        if (regs == (PVOID)0xFFFFFFFF) regs = NULL;
        if (NvmeVmmRegistersValid(regs)) {
            Range->RangeStart = ScsiPortConvertUlongToPhysicalAddress(known);
            goto done;
        }
    }

    why = NvmeRestoreBadAddress;
    usable = NvmeProgramBar0_9x(DevExt, lo, hi, command);
done:
    DevExt->Bar0RestoreWhy = why;
#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe 9x: BAR0 restore reason %u%s\n", why,
                   usable ? "" : ", rollback failed");
#endif
    return usable;
}
#endif

ULONG HwFoundAdapter(
    IN PHW_DEVICE_EXTENSION DevExt,
    IN OUT PPORT_CONFIGURATION_INFORMATION ConfigInfo,
    IN PUCHAR pciBuffer,
    IN PCHAR ArgumentString,
    IN BOOLEAN HasSlot)
{
    PACCESS_RANGE accessRange;
#ifdef NVMEWIN_W9X
    BOOLEAN directPci = (BOOLEAN)(DevExt->VmdChildCfg == NULL && !DevExt->RemapNoConfig);
    USHORT originalCommand = 0xFFFF;
#else
    SCSI_PHYSICAL_ADDRESS bar0;
    ULONG bar0tmp;
    ULONG barSize;
#endif
    ULONG tempSize;
    ULONG mapBus;

#ifdef NVMEWIN_W9X
    // Initial config reads must use the port driver's PCI mapping.
    DevExt->HpPciViaPorts = FALSE;
    DevExt->HpPciWriteRefused = FALSE;
    DevExt->HpPciBar1 = 0;
#endif

#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFoundAdapter - found NVMe device VID=%04X DID=%04X at bus %d slot %d\n",
                   DevExt->VendorId, DevExt->DeviceId, DevExt->BusNumber, DevExt->SlotNumber);
#endif

#ifdef NVMEWIN_W9X
    accessRange = NvmePortRange9x(ConfigInfo);
    if (accessRange == NULL) return SP_RETURN_ERROR;
    if (directPci) {
        if (!NvmeLocateBar0_9x(DevExt, accessRange, &originalCommand)) {
            return SP_RETURN_ERROR;
        }
    } else if (accessRange->RangeStart.HighPart != 0 ||
               accessRange->RangeStart.LowPart == 0 ||
               !NvmeBar0LengthValid(accessRange->RangeStart.LowPart, accessRange->RangeLength)) {
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe 9x: invalid VMD/remap aperture\n");
#endif
        return SP_RETURN_ERROR;
    }
    DevExt->ControllerRegistersLength = accessRange->RangeLength;
#endif

    // Read subsystem IDs using helper function
    DevExt->SubsystemVendorId = ReadPciConfigWord(DevExt, PCI_SUBSYSTEM_VENDOR_ID_OFFSET);
    DevExt->SubsystemId = ReadPciConfigWord(DevExt, PCI_SUBSYSTEM_ID_OFFSET);

    // Enable PCI device decoding and bus mastering.
#ifdef NVMEWIN_W9X
    if (!directPci && !DevExt->RemapNoConfig) {
        USHORT cmdReg;

        if (!NvmeReadCommand9x(DevExt, &originalCommand)) return SP_RETURN_ERROR;
        cmdReg = (USHORT)(originalCommand | PCI_ENABLE_BUS_MASTER | PCI_ENABLE_MEMORY_SPACE |
                          PCI_INTERRUPT_DISABLE);
        if (!NvmeSetCommand9x(DevExt, cmdReg)) goto decline9x;
#else
    {
        USHORT cmdReg = ReadPciConfigWord(DevExt, PCI_COMMAND_OFFSET);

        cmdReg |= (PCI_ENABLE_BUS_MASTER | PCI_ENABLE_MEMORY_SPACE);
        cmdReg = (USHORT)(cmdReg & ~PCI_INTERRUPT_DISABLE);
#if (_WIN32_WINNT >= 0x500) && !defined(NVMEWIN_W9X)
        DevExt->Msi.NoLine = NvmeIrqCaptIsa(DevExt->BusNumber, DevExt->SlotNumber);
        if (DevExt->Msi.NoLine) cmdReg |= PCI_INTERRUPT_DISABLE;
#endif
        WritePciConfigWord(DevExt, PCI_COMMAND_OFFSET, cmdReg);
#endif
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFoundAdapter - PCI Command Register = %04X (IntDis=%d)\n",
                       cmdReg, !!(cmdReg & PCI_INTERRUPT_DISABLE));
#endif
    }


    // Force legacy INTx on XP/2000 to avoid MSI/MSI-X related timeouts
    NvmeForceLegacyIntx(DevExt);

#ifdef NVMEWIN_W9X
    {
        UCHAR line = pciBuffer[PCI_INTERRUPT_LINE_OFFSET];
        UCHAR pin = pciBuffer[PCI_INTERRUPT_PIN_OFFSET];

        // SCSIPORT.PDR need not pass the devnode IRQ in ConfigInfo. Use
        // the routed PCI line of the function matched to its memory range.
        DevExt->PollWhy = (UCHAR)NvmeStartPollWhy9x(ArgPresent(ArgumentString, "IRQ=0"),
                                                    g_DumpMode || ArgPresent(ArgumentString, "DUMP="),
                                                    directPci, pin, line);
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe 9x: port IRQ level/vector %u/%u, PCI pin/line %u/%u\n",
                       ConfigInfo->BusInterruptLevel, ConfigInfo->BusInterruptVector, pin, line);
#endif
        if (DevExt->PollWhy == POLL_WHY_NONE) {
            ConfigInfo->BusInterruptLevel = line;
            ConfigInfo->BusInterruptVector = line;
        } else {
            ConfigInfo->BusInterruptLevel = 0;
            ConfigInfo->BusInterruptVector = 0;
        }
        ConfigInfo->InterruptMode = LevelSensitive;
    }
#else
    // Read interrupt configuration from PCI config space
    // This is probably redundant on Win2K and can be ifdefed out
    {
        UCHAR interruptLine = ReadPciConfigByte(DevExt, PCI_INTERRUPT_LINE_OFFSET);
        UCHAR interruptPin = ReadPciConfigByte(DevExt, PCI_INTERRUPT_PIN_OFFSET);

#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFoundAdapter - PCI Interrupt Line=%d Pin=%d\n",
                       interruptLine, interruptPin);
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFoundAdapter - ConfigInfo BEFORE: BusInterruptLevel=%d Vector=%d Mode=%d\n",
                       ConfigInfo->BusInterruptLevel, ConfigInfo->BusInterruptVector, ConfigInfo->InterruptMode);
#endif

#if (_WIN32_WINNT < 0x500)
        // CRITICAL FOR NT4: When manually setting SystemIoBusNumber/SlotNumber,
        // SCSI port doesn't automatically query interrupt configuration from HAL.
        // We MUST set valid interrupt parameters or we'll get STATUS_INVALID_PARAMETER.
        // For PCI: BusInterruptLevel = interrupt line, mode = LevelSensitive
        // NT 3.1 (no PCI slot, ISA/EISA bus): no interrupt unless "IRQ=1"; a
        // failed interrupt connection there fails the adapter, and with it the
        // boot. "IRQ=0" on any version: Fast Polling, no interrupt.
        // With an NTCPUPAE 1.0 NT 3.1 HAL the PCI line gets a vector (below), so the
        // interrupt is on by default there.
        if (!HasSlot && !ArgPresent(ArgumentString, "IRQ=1")
#if defined(NVMEWIN_NT31_COMPAT) && !defined(NVMEWIN_W9X)
            && !NvmeHalPciLines()
#endif
            ) {
            interruptPin = 0;
        }
        if (ArgPresent(ArgumentString, "IRQ=0")) {
            interruptPin = 0;
        }
        // behind an Intel VMD: no INTx (nvmevmd.c)
        if (DevExt->VmdChildCfg != NULL || DevExt->RemapNoConfig) {
            interruptPin = 0;
        }
        if (interruptPin != 0 && interruptLine != 0 && interruptLine != 0xFF) {
            ConfigInfo->BusInterruptLevel = interruptLine;
            ConfigInfo->BusInterruptVector = interruptLine;
            ConfigInfo->InterruptMode = LevelSensitive;
#if defined(NVMEWIN_NT31_COMPAT) && !defined(NVMEWIN_W9X)
            if (!HasSlot && NvmeHalPciLines()) {
                ConfigInfo->BusInterruptVector = NVME_PCI_IRQ_TAG | ((DevExt->BusNumber & 0xFF) << 8) | interruptLine;
            }
#endif
#ifdef NVMEWIN_DBG
            ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFoundAdapter - Set interrupt from PCI config: Level=%d\n", interruptLine);
#endif
        } else {
#ifdef NVMEWIN_DBG
            ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFoundAdapter - WARNING: No valid PCI interrupt configured\n");
#endif
            // If no valid interrupt, still need to set something valid for NT4.
            // Use polling mode - but this might not work on NT4!
            ConfigInfo->BusInterruptLevel = 0;
            ConfigInfo->BusInterruptVector = 0;
        }
#ifndef NVMEWIN_W9X
        // The HAL must have a vector for the line: an MPS HAL whose MP table
        // has no entry for the controller's INTx gives none, and ScsiPort
        // would then fail the adapter (0x7B with the system disk on it).
        // Fast Polling needs no interrupt.
        if (ConfigInfo->BusInterruptLevel != 0 || ConfigInfo->BusInterruptVector != 0) {
            UCHAR irql = 0;
            ULONG affinity = 0;
            ULONG vector = HalGetInterruptVector(ConfigInfo->AdapterInterfaceType, ConfigInfo->SystemIoBusNumber,
                                                 ConfigInfo->BusInterruptLevel, ConfigInfo->BusInterruptVector,
                                                 &irql, &affinity);
            DevExt->MsiLineVector = vector;
            DevExt->MsiLineIrql = irql;
            DevExt->MsiLineAffinity = affinity;
            if (vector == 0 || affinity == 0) {
#ifdef NVMEWIN_DBG
                ScsiDebugPrint(0, "RDC NVMe driver for Windows: no vector for IRQ %u (vector %u, affinity %X), Fast Polling\n",
                               ConfigInfo->BusInterruptLevel, vector, affinity);
#endif
                ConfigInfo->BusInterruptLevel = 0;
                ConfigInfo->BusInterruptVector = 0;
            }
        }
#endif
#endif
#if (_WIN32_WINNT >= 0x500) && !defined(NVMEWIN_W9X)
        ConfigInfo->InterruptMode = DevExt->Msi.NoLine ? Latched : LevelSensitive;
#else
        ConfigInfo->InterruptMode = LevelSensitive;
#endif
    }

#endif
    // Fast Polling (completions polled in HwStartIo) without an interrupt,
    // in the dump stack and with "IRQ=0"
    DevExt->DumpMode = (BOOLEAN)(g_DumpMode || ArgPresent(ArgumentString, "DUMP="));
    // Autonomous power state transitions and the host memory buffer: on
    // unless APST=0 / HMB=0 (HMB=n: at most n MB)
    DevExt->ApstAllowed = (BOOLEAN)!ArgPresent(ArgumentString, "APST=0");
    DevExt->HmbCapMb = ArgDecimal(ArgumentString, "HMB=", 0);
    DevExt->HmbAllowed = (BOOLEAN)!ArgPresent(ArgumentString, "HMB=0");
    DevExt->Capacity16 = g_Capacity16;
    if (ArgPresent(ArgumentString, "RC16=1")) DevExt->Capacity16 = TRUE;
    if (ArgPresent(ArgumentString, "RC16=0")) DevExt->Capacity16 = FALSE;
    DevExt->Sector4K = ArgPresent(ArgumentString, "4K=1");
    // Default: controller checks, hold/replay and AER with queued, cached I/O.
    // Level 1 adds namespace polling. Level 2 opts into serialization and FUA.
    {
        UCHAR level = NvmeHotPlugLevel(ArgumentString);
        DevExt->HotPlug = (BOOLEAN)(level != 0 && !DevExt->DumpMode);
        DevExt->HpNamespaces = (BOOLEAN)(DevExt->HotPlug && (level == 1 || level == 2));
        DevExt->HpSerialize = (BOOLEAN)(DevExt->HotPlug && level == 2);
        DevExt->HpWriteThrough = (BOOLEAN)(DevExt->HpSerialize || ArgPresent(ArgumentString, "FUA=1"));
    }
    DevExt->AdminAll = (BOOLEAN)ArgPresent(ArgumentString, "ADMIN=1");
    // I/O queue pairs: QUEUES=n (1-4); four on the NT family, one on 9x
    // (one request at a time there) and in the dump stack
#ifdef NVMEWIN_W9X
    DevExt->SplitEnabled = (BOOLEAN)(!DevExt->DumpMode && !ArgPresent(ArgumentString, "SPLIT=0"));
    DevExt->IoQueuesWanted = ArgDecimal(ArgumentString, "QUEUES=", 1);
#else
    DevExt->IoQueuesWanted = ArgDecimal(ArgumentString, "QUEUES=", NVMEWIN_MAX_IO_QUEUES);
#endif
    if (DevExt->IoQueuesWanted < 1) DevExt->IoQueuesWanted = 1;
    if (DevExt->IoQueuesWanted > NVMEWIN_MAX_IO_QUEUES) DevExt->IoQueuesWanted = NVMEWIN_MAX_IO_QUEUES;
    if (DevExt->DumpMode) DevExt->IoQueuesWanted = 1;
    ParseNamespacesOff(DevExt, ArgumentString);
#ifdef NVMEWIN_W9X
    DevExt->PollMode = (BOOLEAN)(DevExt->PollWhy != POLL_WHY_NONE);
#else
    DevExt->PollMode = (BOOLEAN)(DevExt->DumpMode || ArgPresent(ArgumentString, "IRQ=0") ||
                                 DevExt->VmdChildCfg != NULL || DevExt->RemapNoConfig ||
                                 (ConfigInfo->BusInterruptLevel == 0 && ConfigInfo->BusInterruptVector == 0));
#endif

    // Set the number of access ranges we're using (1 for BAR0)
    // NT4 may require this to be explicitly set for resource translation
    ConfigInfo->NumberOfAccessRanges = 1;

    ConfigInfo->MaximumTransferLength = 32u << NVME_PAGE_SHIFT;  // safe default
    ConfigInfo->NumberOfBuses = 1;
    ConfigInfo->ScatterGather = TRUE;
    ConfigInfo->Master = TRUE;
    ConfigInfo->CachesData = TRUE;  // ScsiPort passes SRB_FUNCTION_SHUTDOWN and FLUSH only then
    ConfigInfo->AdapterScansDown = FALSE;
    ConfigInfo->Dma32BitAddresses = TRUE;
#if (_WIN32_WINNT >= 0x500)
    ConfigInfo->Dma64BitAddresses = TRUE;  // NVMe supports 64-bit addressing
#endif    
#ifdef NVMEWIN_NT31_COMPAT
    if (NVMEWIN_CONFIG_HAS(ConfigInfo, MaximumNumberOfTargets))
#endif
    ConfigInfo->MaximumNumberOfTargets = NVMEWIN_TARGETS + 1;  // namespaces as LUNs; ScsiPort skips the initiator ID
    ConfigInfo->InitiatorBusId[0] = NVMEWIN_INITIATOR_ID;
    ConfigInfo->NumberOfPhysicalBreaks = 511;  // PRP1 + PRP list (512 entries)
    ConfigInfo->AlignmentMask = 0x3;  // DWORD alignment
    ConfigInfo->NeedPhysicalAddresses = TRUE;  // Required for ScsiPortGetPhysicalAddress to work
    ConfigInfo->TaggedQueuing = TRUE;  // Support tagged command queuing
    ConfigInfo->MultipleRequestPerLu = TRUE;  // Allow multiple outstanding commands per LUN
    ConfigInfo->AutoRequestSense = TRUE;  // Automatically provide sense data on errors
    // Note: SrbExtensionSize must be set in HW_INITIALIZATION_DATA, not here

#ifdef NVMEWIN_DBG_EXTRA
    {
        ULONG a;
#ifndef NVMEWIN_W9X
        accessRange = &((*(ConfigInfo->AccessRanges))[0]);
#endif
        for (a = 0; a < ConfigInfo->NumberOfAccessRanges; a++) {
            ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFoundAdapter - range:%u start:%08X, length:%08X, inMemory:%d\n",
                           a, (ULONG)(accessRange->RangeStart.QuadPart),
                           accessRange->RangeLength,
                           accessRange->RangeInMemory);
#ifndef NVMEWIN_W9X
            accessRange++;
#endif
        }
    }
#endif
#ifndef NVMEWIN_W9X
    // Determine BAR0 / controller register range.
    // On Win2000/XP PnP paths, ScsiPort usually provides a translated AccessRange already.
    // Only fall back to PCI BAR probing ("BAR sizing dance") if the AccessRange is not populated.
    accessRange = &((*(ConfigInfo->AccessRanges))[0]);

    if (accessRange->RangeLength != 0 && accessRange->RangeStart.QuadPart != 0) {
        // PnP path: trust the provided resource assignment.
        accessRange->RangeInMemory = TRUE; // NVMe register space is MMIO
        DevExt->ControllerRegistersLength = accessRange->RangeLength;
    } else {
        // Non-PnP / textmode scan path: read BAR0 from PCI config and size it.
        bar0tmp = ReadPciConfigDword(DevExt, PCI_BASE_ADDRESS_0);
        bar0.HighPart = 0;
        bar0.LowPart = bar0tmp & 0xFFFFFFF0;
        if ((bar0tmp & 0x6) == 0x4) {
            bar0.HighPart = ReadPciConfigDword(DevExt, PCI_BASE_ADDRESS_1);
            if (bar0.HighPart) {
                ScsiDebugPrint(0, "RDC NVMe driver for Windows: BAR0 base=0x%08X%08X beyond 4GB, it may not end well on 32bit kernel\n",
                            bar0.HighPart,
                            bar0.LowPart);
            }
        }

    #if (_WIN32_WINNT >= 0x500 && !defined(ALPHA))
        accessRange->RangeStart = ScsiPortConvertUlongToPhysicalAddress(ScsiPortConvertPhysicalAddressToULongPtr(bar0));
    #else
        accessRange->RangeStart = ScsiPortConvertUlongToPhysicalAddress(bar0.LowPart);
    #endif
        if (bar0tmp & 0x1) {
            return SP_RETURN_ERROR;
        }
        accessRange->RangeInMemory = TRUE;

        // Size BAR0 only if we had to probe it ourselves.
        WritePciConfigDword(DevExt, PCI_BASE_ADDRESS_0, 0xFFFFFFFF);

        // Read back the modified value
        barSize = ReadPciConfigDword(DevExt, PCI_BASE_ADDRESS_0);

        // Restore original BAR value
        WritePciConfigDword(DevExt, PCI_BASE_ADDRESS_0, bar0tmp);
        accessRange->RangeLength = ~(barSize & 0xFFFFFFF0) + 1;

        DevExt->ControllerRegistersLength = accessRange->RangeLength;
    }
#endif

#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFoundAdapter - BAR0 base=0x%08X size=0x%08X\n",
                   (ULONG)accessRange->RangeStart.QuadPart,
                   accessRange->RangeLength);
#endif

#ifdef NVMEWIN_W9X
    // Issue #5 (AHCIWIN, same on NVMe): CONFIGMG moves BAR0 when it stops
    // and starts the devnode again (Add New Hardware rebalance, Device
    // Manager remove + refresh) and, without ACPI, takes the reserved area
    // at the top of RAM for free address space. If the registers fail to
    // answer, try the last working BAR0 from HKLM\Software\RDC\NVMEWIN.
    // Check original memory decode, PCI power state and CONFIGMG allocations
    // before moving BAR0 and saving PCI state for recovery.
    DevExt->Bar0RestoreWhy = NvmeRestoreNone;
    if (directPci && !NvmeRestoreBar0_9x(DevExt, accessRange, originalCommand)) {
        // Keep memory decode off with an unverified BAR0.
        (void)NvmeSetCommand9x(DevExt, (USHORT)((originalCommand & ~PCI_ENABLE_MEMORY_SPACE) |
                                              PCI_INTERRUPT_DISABLE));
        return SP_RETURN_ERROR;
    }
#endif

    if (!DevExt->RemapNoConfig) {
        DevExt->HpPciBar0 = ReadPciConfigDword(DevExt, PCI_BASE_ADDRESS_0);
        if ((DevExt->HpPciBar0 & 0x6) == 0x4) {
            DevExt->HpPciBar1 = ReadPciConfigDword(DevExt, PCI_BASE_ADDRESS_1);
        }
#ifndef NVMEWIN_W9X
        NvmeSavePciIdentity(DevExt);
#endif
    }

    // Without a PCI slot (NT 3.1) the BAR is mapped on the bus ScsiPort called us for
    mapBus = ConfigInfo->SystemIoBusNumber;

#if !defined(NVMEWIN_NT31_COMPAT) && !defined(NVMEWIN_W9X)
    // Validate the access range (required for NT4, optional for Win2K+)
    // This checks if the range is available and doesn't conflict with other devices
    // (NT 3.1 has no ScsiPortValidateRange; ScsiPort checks the access range itself)
    if (!ScsiPortValidateRange(
            (PVOID)DevExt,
            ConfigInfo->AdapterInterfaceType,
            ConfigInfo->SystemIoBusNumber,
            accessRange->RangeStart,
            accessRange->RangeLength,
            (BOOLEAN)!accessRange->RangeInMemory)) {
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFoundAdapter - ScsiPortValidateRange failed for BAR0\n");
#endif
        return SP_RETURN_ERROR;
    }
#endif

    // Map the controller registers
#ifdef NVMEWIN_W9X
    (VOID)mapBus;
    DevExt->BarPhys = accessRange->RangeStart.LowPart;
    DevExt->ControllerRegisters = NvmeMapPhysToLinear(DevExt->BarPhys, DevExt->ControllerRegistersLength, 0);
    if (DevExt->ControllerRegisters == (PVOID)0xFFFFFFFF) {
        DevExt->ControllerRegisters = NULL;
    }
#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe 9x: BAR0 %08X+%08X mapped at %p\n",
                   DevExt->BarPhys, DevExt->ControllerRegistersLength, DevExt->ControllerRegisters);
#endif
#else
    DevExt->ControllerRegisters = ScsiPortGetDeviceBase(
        (PVOID)DevExt,
        ConfigInfo->AdapterInterfaceType,
        mapBus,
        accessRange->RangeStart,
        accessRange->RangeLength,
        (BOOLEAN)!accessRange->RangeInMemory);
#endif

    if (DevExt->ControllerRegisters == NULL) {
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFoundAdapter - failed to map controller registers\n");
#endif
#ifdef NVMEWIN_W9X
        goto decline9x;
#else
        return SP_RETURN_ERROR;
#endif
    }
#ifdef NVMEWIN_W9X
    {
        ULONGLONG cap = NvmeReadReg64(DevExt, NVME_REG_CAP);
        ULONG csts = NvmeReadReg32(DevExt, NVME_REG_CSTS);
        ULONG cc = NvmeReadReg32(DevExt, NVME_REG_CC);

        if ((ULONG)cap == 0xFFFFFFFF || (ULONG)(cap >> 32) == 0xFFFFFFFF ||
            csts == 0xFFFFFFFF || cc == 0xFFFFFFFF) {
#ifdef NVMEWIN_DBG
            ScsiDebugPrint(0, "RDC NVMe 9x: MMIO unreachable CAP=%08X%08X CSTS=%08X CC=%08X\n",
                           (ULONG)(cap >> 32), (ULONG)cap, csts, cc);
#endif
            goto decline9x;
        }
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe 9x: MMIO reachable CAP=%08X%08X CSTS=%08X CC=%08X\n",
                       (ULONG)(cap >> 32), (ULONG)cap, csts, cc);
#endif
    }
#endif
#if !defined(NVMEWIN_W9X)
    NvmeMsiProbe(DevExt, ArgumentString, ReadPciConfigByte(DevExt, PCI_INTERRUPT_LINE_OFFSET));
#endif
#if 0    
// can be reported in newer OSes
    // Read controller capabilities to determine max queue size
    // This must be done here so we can set ConfigInfo->NumberOfRequests
    {
        ULONGLONG cap;
        USHORT mqes, maxQueueSize;

        cap = NvmeReadReg64(DevExt, NVME_REG_CAP);
        mqes = (USHORT)(cap & NVME_CAP_MQES_MASK);
        maxQueueSize = mqes + 1;  // MQES is 0-based

        // Limit to our maximum (what fits in one page)
        if (maxQueueSize > NVME_MAX_QUEUE_SIZE) {
            maxQueueSize = NVME_MAX_QUEUE_SIZE;
        }

        // Tell SCSI port driver how many outstanding requests we can handle
        // This prevents the OS from sending more requests than we can queue
        ConfigInfo->NumberOfRequests = maxQueueSize;

        ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFindAdapter - MQES=%u, setting NumberOfRequests=%u\n",
                       mqes, maxQueueSize);
    }
#endif

//
// Uncached memory size calculation:
// - Admin SQ: 4096 bytes (4KB aligned)
// - I/O SQ: 4096 bytes (4KB aligned)
// - Utility buffer / PRP list pool: (SgListPages pages * 4KB, page-aligned)
// - Admin CQ: 4096 bytes (4KB aligned)
// - I/O CQ: 4096 bytes (4KB aligned)
// Total: ~60KB with alignment
//

#ifdef NVMEWIN_NT31_COMPAT
    if (!HasSlot) {
        // NT 3.1 HAL: an ISA bus master always gets map registers below 16 MB,
        // and the copy-back from them overwrites data the driver wrote itself
        // into the request buffer. A scatter/gather master on EISA gets real
        // physical addresses. Must be set before the uncached extension is taken.
        ConfigInfo->AdapterInterfaceType = Eisa;
    }
#endif

    // Allocate uncached memory block:
    // queues (4 pages), PRP list pool / utility buffer, TRIM pattern, alignment,
    // two pages for each further I/O queue pair
    // The dump stack has little memory and does one request at a time.
    DevExt->SgListPages = DevExt->DumpMode ? 4 : 32;
    DevExt->UncachedExtensionSize = (NVME_PAGE_SIZE * (DevExt->SgListPages + 4 + 1 + 1 +
                                                       2 * (DevExt->IoQueuesWanted - 1) + NVMEWIN_BIOS_SQ_PAGES));
#ifdef NVMEWIN_W9X
    // the bounce buffer for buffers that are not dword aligned, and its PRP list
    if (!DevExt->DumpMode) DevExt->UncachedExtensionSize += NVME_PAGE_SIZE * (NVMEWIN_XBOUNCE_PAGES + 1);
    if (DevExt->SplitEnabled) DevExt->UncachedExtensionSize += NVME_PORT_TRANSFER_BYTES_9X;
#endif

    DevExt->UncachedExtensionBase = ScsiPortGetUncachedExtension(
        (PVOID)DevExt,
        ConfigInfo,
        DevExt->UncachedExtensionSize);

#ifdef NVMEWIN_W9X
    if (DevExt->UncachedExtensionBase == NULL && DevExt->SplitEnabled) {
        // Under memory pressure, use the smaller shared buffer one slice at a time.
        DevExt->UncachedExtensionSize -= NVME_PORT_TRANSFER_BYTES_9X;
        DevExt->UncachedExtensionBase = ScsiPortGetUncachedExtension(
            (PVOID)DevExt, ConfigInfo, DevExt->UncachedExtensionSize);
    }
#endif

    if (DevExt->UncachedExtensionBase == NULL) {
        DevExt->SgListPages = DevExt->DumpMode ? 2 : 16;
        DevExt->IoQueuesWanted = 1;
        DevExt->UncachedExtensionSize = (NVME_PAGE_SIZE * (DevExt->SgListPages + 4 + 1 + 1 + NVMEWIN_BIOS_SQ_PAGES));

        DevExt->UncachedExtensionBase = ScsiPortGetUncachedExtension(
            (PVOID)DevExt,
            ConfigInfo,
            DevExt->UncachedExtensionSize);

        if (DevExt->UncachedExtensionBase == NULL) {
    #ifdef NVMEWIN_DBG
            ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFoundAdapter - failed to allocate uncached memory\n");
    #endif
#ifdef NVMEWIN_W9X
            goto decline9x;
#else
            NvmeMsiDisarm(DevExt);
            return SP_RETURN_ERROR;
#endif
        }
    }

    // Get physical address of the entire uncached block
    tempSize = DevExt->UncachedExtensionSize;
    DevExt->UncachedExtensionPhys = ScsiPortGetPhysicalAddress(
        (PVOID)DevExt,
        NULL,
        DevExt->UncachedExtensionBase,
        &tempSize);
    
    // Zero out the entire uncached memory
    memset(DevExt->UncachedExtensionBase, 0, DevExt->UncachedExtensionSize);

    // Initialize allocator
    DevExt->UncachedExtensionOffset = 0;

#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFoundAdapter - allocated %u bytes of uncached memory at virt=%p phys=%08X%08X\n",
                   DevExt->UncachedExtensionSize, DevExt->UncachedExtensionBase,
                   (ULONG)(DevExt->UncachedExtensionPhys.QuadPart >> 32),
                   (ULONG)(DevExt->UncachedExtensionPhys.QuadPart & 0xFFFFFFFF));
#endif

#if defined(NVMEWIN_DBG) && !defined(NVMEWIN_W9X)
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFoundAdapter - success, returning SP_RETURN_FOUND\n");
#endif

#ifdef NVMEWIN_W9X
    // Only discovery's matched port function reaches the BIOS handoff and reset.
    NvmeCaptureBiosQueue(DevExt);
    NvmeWriteReg32(DevExt, NVME_REG_INTMS, 0xFFFFFFFF);
    if (!DevExt->RemapNoConfig) {
        if (directPci) DevExt->HpPciViaPorts = NvmeProbeRecoveryPci(DevExt);
        NvmeSavePciIdentity(DevExt);
    }
    if (!DevExt->PollMode && !NvmeEnableStartIntx9x(DevExt, TRUE)) {
        DevExt->PollWhy = POLL_WHY_INTX_OFF;
        DevExt->PollMode = TRUE;
        ConfigInfo->BusInterruptLevel = 0;
        ConfigInfo->BusInterruptVector = 0;
    }
#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe 9x: startup polling reason %u\n", DevExt->PollWhy);
#endif
#endif
    if (!NvmeSanitizeController(DevExt)) {
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFoundAdapter - NvmeSanitizeController failed\n");
#endif
#ifdef NVMEWIN_W9X
        goto decline9x;
#else
        NvmeMsiDisarm(DevExt);
        return SP_RETURN_ERROR;
#endif
    }

#if !defined(NVMEWIN_W9X)
    // MSI-X on before the queues are created, entry 0 masked until
    // HwInitialize: the controller binds the queues' vector to MSI-X then
    // (some only look at the mode when a completion queue is created)
    NvmeMsiArmHeld(DevExt);
#endif
    if (!NvmeInitializeController(DevExt)) {
#if !defined(NVMEWIN_W9X)
        NvmeMsiDisarm(DevExt);
#endif
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFoundAdapter - NvmeInitializeController failed\n");
#endif
#ifdef NVMEWIN_W9X
        goto decline9x;
#else
        return SP_RETURN_ERROR;
#endif
    }
    NvmeSetupHmb(DevExt);

#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFoundAdapter - %s, IRQ level %u\n",
                   DevExt->PollMode ? "Fast Polling" : "interrupts", ConfigInfo->BusInterruptLevel);
#endif

    // We need to update some of the config info now from the data we got from the controller.
#ifdef NVMEWIN_W9X
    DevExt->PortTransferBytes = NvmePortTransferLimit9x(DevExt);
    ConfigInfo->MaximumTransferLength = DevExt->PortTransferBytes;
#else
    ConfigInfo->MaximumTransferLength = DevExt->MaxTransferSizeBytes;
#endif
    DevExt->TransferReported = TRUE;
    DevExt->ReportedTransfer = ConfigInfo->MaximumTransferLength;
    if (((ConfigInfo->MaximumTransferLength >> NVME_PAGE_SHIFT) - 1) < ConfigInfo->NumberOfPhysicalBreaks)
        ConfigInfo->NumberOfPhysicalBreaks = (ConfigInfo->MaximumTransferLength >> NVME_PAGE_SHIFT) - 1;

    return SP_RETURN_FOUND;

#ifdef NVMEWIN_W9X
decline9x:
    if (originalCommand != 0xFFFF) NvmeRestoreCommand9x(DevExt, originalCommand);
    return SP_RETURN_ERROR;
#endif
}

//
// HwFindAdapter - Locate and configure the adapter
//
#ifdef NVMEWIN_W9X
static BOOLEAN NvmeReadPortFunction9x(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Bus, IN ULONG Slot,
                                        IN PACCESS_RANGE Range, OUT PULONG Header)
{
    ULONG id, bytes;

    if (NvmeIsClaimed(Bus, Slot)) return FALSE;
    bytes = GetPciConfig(DevExt, Bus, Slot, &id, sizeof(id));
    if (bytes != sizeof(id) || !NvmePciFunctionPresent(bytes, id)) return FALSE;

    bytes = GetPciConfig(DevExt, Bus, Slot, Header, NVME_PCI_HEADER_SIZE);
    if (bytes != NVME_PCI_HEADER_SIZE || Header[0] != id ||
        (((PUCHAR)Header)[PCI_HEADER_TYPE_OFFSET] & 0x7F) != 0) return FALSE;

    return (BOOLEAN)NvmeBarMatch(Header + PCI_BASE_ADDRESS_0 / 4, NVME_PCI_BAR_COUNT,
                                  Range->RangeStart.LowPart, Range->RangeStart.HighPart);
}

static BOOLEAN NvmeIsNvmeHeader9x(IN const ULONG *Header)
{
    const UCHAR *classCode = (const UCHAR *)Header + PCI_CLASS_CODE_OFFSET;

    return IsNvmeDevice(classCode[2], classCode[1], classCode[0]);
}

#ifdef NVMEWIN_DBG
static VOID NvmeTraceBars9x(IN ULONG Bus, IN ULONG Slot, IN const ULONG *Header)
{
    const ULONG *bars = Header + PCI_BASE_ADDRESS_0 / 4;

    ScsiDebugPrint(0, "RDC NVMe 9x: bus %u slot %u BARs %08X %08X %08X %08X %08X %08X\n",
                   Bus, Slot, bars[0], bars[1], bars[2], bars[3], bars[4], bars[5]);
}
#endif

static ULONG NvmeFindAdapter9x(IN PHW_DEVICE_EXTENSION DevExt, IN PCHAR ArgumentString,
                               IN OUT PPORT_CONFIGURATION_INFORMATION ConfigInfo, OUT PBOOLEAN Again)
{
    ULONG pciBuffer[NVME_PCI_HEADER_SIZE / sizeof(ULONG)];
    ULONG busNumber = ConfigInfo->SystemIoBusNumber, slotNumber = ConfigInfo->SlotNumber;
    PACCESS_RANGE portRange = NvmePortRange9x(ConfigInfo);
    ULONG result;
    BOOLEAN vmd = FALSE;

    *Again = FALSE;
    if (portRange == NULL || (portRange->RangeStart.LowPart == 0 && portRange->RangeStart.HighPart == 0)) {
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe 9x: no port access range to identify the function\n");
#endif
        return SP_RETURN_NOT_FOUND;
    }
#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe 9x: supplied bus %u slot %u, range 0 %08X%08X+%08X\n",
                   busNumber, slotNumber, (ULONG)portRange->RangeStart.HighPart,
                   portRange->RangeStart.LowPart, portRange->RangeLength);
#endif
    if (busNumber <= NVME_PCI_LAST_BUS && slotNumber < NVME_PCI_SLOT_COUNT &&
        NvmeReadPortFunction9x(DevExt, busNumber, slotNumber, portRange, pciBuffer)) {
        if (NvmeIsNvmeHeader9x(pciBuffer)) goto found9x;
        if (NvmeIsVmd((PUCHAR)pciBuffer) && !ArgPresent(ArgumentString, "VMD=0")) {
            vmd = TRUE;
            goto found9x;
        }
    }

    // Tunnelled drives can be on any PCI bus. Probe without writing config.
    busNumber = 0;
    slotNumber = 0;
    do {
        if (busNumber == ConfigInfo->SystemIoBusNumber && slotNumber == ConfigInfo->SlotNumber) continue;
        if (NvmeReadPortFunction9x(DevExt, busNumber, slotNumber, portRange, pciBuffer) &&
            NvmeIsNvmeHeader9x(pciBuffer)) goto found9x;
    } while (NvmePciNextSlot(&busNumber, &slotNumber));
#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe 9x: no unclaimed NVMe matched range 0\n");
#endif
    return SP_RETURN_NOT_FOUND;

found9x:
#ifdef NVMEWIN_DBG
    NvmeTraceBars9x(busNumber, slotNumber, pciBuffer);
#endif
    if (!NvmeClaim(busNumber, slotNumber, DevExt)) {
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe 9x: claim refused for bus %u slot %u\n", busNumber, slotNumber);
#endif
        return SP_RETURN_NOT_FOUND;
    }
#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe 9x: claimed bus %u slot %u (%s)\n", busNumber, slotNumber,
                   vmd ? "VMD BAR match" : "NVMe BAR match");
#endif
    DevExt->VmdChildCfg = NULL;
    DevExt->RemapNoConfig = FALSE;
    DevExt->VendorId = *(USHORT*)&((PUCHAR)pciBuffer)[PCI_VENDOR_ID_OFFSET];
    DevExt->DeviceId = *(USHORT*)&((PUCHAR)pciBuffer)[PCI_DEVICE_ID_OFFSET];
    DevExt->RevisionId = ((PUCHAR)pciBuffer)[PCI_REVISION_ID_OFFSET];
    DevExt->BusNumber = busNumber;
    DevExt->SlotNumber = slotNumber;
    ConfigInfo->AdapterInterfaceType = PCIBus;
    ConfigInfo->SystemIoBusNumber = busNumber;
    ConfigInfo->SlotNumber = slotNumber;
#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFindAdapter (9x) - bus %d slot %d: VID=%04X DID=%04X\n",
                   busNumber, slotNumber, DevExt->VendorId, DevExt->DeviceId);
#endif
    if (vmd && (ConfigInfo->AccessRanges == NULL ||
                !NvmeVmdAttach(DevExt, ConfigInfo, busNumber, slotNumber, (PUCHAR)pciBuffer, 0))) {
        result = SP_RETURN_NOT_FOUND;
    } else {
        result = HwFoundAdapter(DevExt, ConfigInfo, (PUCHAR)pciBuffer, ArgumentString, TRUE);
    }
    if (result != SP_RETURN_FOUND) {
        NvmeUnclaim(busNumber, slotNumber, DevExt);
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe 9x: unclaimed bus %u slot %u after attach returned %u\n",
                       busNumber, slotNumber, result);
#endif
    }
    return result;
}
#endif

ULONG HwFindAdapter(
    IN PVOID DeviceExtension,
    IN PVOID HwContext,
    IN PVOID BusInformation,
    IN PCHAR ArgumentString,
    IN OUT PPORT_CONFIGURATION_INFORMATION ConfigInfo,
    OUT PBOOLEAN Again)
{
    PHW_DEVICE_EXTENSION DevExt = (PHW_DEVICE_EXTENSION)DeviceExtension;
#ifdef NVMEWIN_W9X
    DevExt->InterruptCount = 0;
    return NvmeFindAdapter9x(DevExt, ArgumentString, ConfigInfo, Again);
#else
    ULONG pciBuffer[64];
    ULONG slotNumber;
    ULONG busNumber;
    UCHAR baseClass, subClass, progIf;
    ULONG bytesRead;
    BOOLEAN PNP = ConfigInfo->NumberOfAccessRanges != 0;
    BOOLEAN hasSlot = TRUE;

#ifdef NVMEWIN_NT31_COMPAT
    g_FindAdapterCalled = TRUE;
    PciProbeAccess(DevExt);
    // NT 3.1: no SlotNumber, called for the ISA bus rather than a PCI slot
    hasSlot = (BOOLEAN)NVMEWIN_CONFIG_HAS(ConfigInfo, SlotNumber);
    if (!hasSlot) {
        PNP = FALSE;
    }
#endif

    DevExt->InterruptCount = 0;

    if (HwContext) {
        busNumber = ((PULONG)HwContext)[0];
        slotNumber = ((PULONG)HwContext)[1];
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFindAdapter:%p called with HwContext - Bus=%d Slot=%d\n",
                       DeviceExtension, busNumber, slotNumber);
#endif
    } else {
        // Win2k, PnP gives us this directly
        busNumber = ConfigInfo->SystemIoBusNumber;
        slotNumber = ConfigInfo->SlotNumber;
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFindAdapter:%p called w/o HwContext - Bus=%d Slot=%d PNP=%d\n",
                       DeviceExtension, busNumber, slotNumber, PNP);
#endif
    }

    // PnP path (Win2000/XP): ScsiPort gives us the exact bus/slot to probe.
    // Do NOT scan other slots here, or you may confuse enumeration and waste time in textmode.
    if (!HwContext && PNP) {
        bytesRead = GetPciConfig(DevExt, busNumber, slotNumber, pciBuffer, 256);

        if (bytesRead == 0) {
            *Again = FALSE;
            return SP_RETURN_NOT_FOUND;
        }

        DevExt->VendorId = *(USHORT*)&((PUCHAR)pciBuffer)[PCI_VENDOR_ID_OFFSET];
        DevExt->DeviceId = *(USHORT*)&((PUCHAR)pciBuffer)[PCI_DEVICE_ID_OFFSET];

        if (DevExt->VendorId == 0xFFFF || DevExt->VendorId == 0x0000) {
            *Again = FALSE;
            return SP_RETURN_NOT_FOUND;
        }

        DevExt->RevisionId = ((PUCHAR)pciBuffer)[PCI_REVISION_ID_OFFSET];
        progIf = ((PUCHAR)pciBuffer)[PCI_CLASS_CODE_OFFSET];
        subClass = ((PUCHAR)pciBuffer)[PCI_CLASS_CODE_OFFSET + 1];
        baseClass = ((PUCHAR)pciBuffer)[PCI_CLASS_CODE_OFFSET + 2];

#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFindAdapter (PnP) - bus %d slot %d: VID=%04X DID=%04X Class=%02X%02X%02X\n",
                       busNumber, slotNumber, DevExt->VendorId, DevExt->DeviceId,
                       baseClass, subClass, progIf);
#endif

        DevExt->BusNumber = busNumber;
        DevExt->SlotNumber = slotNumber;
        *Again = FALSE;

        // An Intel VMD: its first NVMe controller (nvmevmd.c)
        if (NvmeIsVmd((PUCHAR)pciBuffer) && !ArgPresent(ArgumentString, "VMD=0")) {
            ConfigInfo->AdapterInterfaceType = PCIBus;
            ConfigInfo->SystemIoBusNumber = busNumber;
            ConfigInfo->SlotNumber = slotNumber;
            if (!NvmeVmdAttach(DevExt, ConfigInfo, busNumber, slotNumber, (PUCHAR)pciBuffer, 0)) {
                return SP_RETURN_NOT_FOUND;
            }
            return HwFoundAdapter(DevExt, ConfigInfo, (PUCHAR)pciBuffer, ArgumentString, TRUE);
        }

        // The Intel AHCI/RAID function itself, given to the NVMe miniport: its first
        // RST remapped NVMe controller (nvmevmd.c)
        if (NvmeIsRemapHost((PUCHAR)pciBuffer) && !ArgPresent(ArgumentString, "REMAP=0")) {
            ConfigInfo->AdapterInterfaceType = PCIBus;
            ConfigInfo->SystemIoBusNumber = busNumber;
            ConfigInfo->SlotNumber = slotNumber;
            if (!NvmeRemapAttach(DevExt, ConfigInfo, busNumber, slotNumber, (PUCHAR)pciBuffer, 0)) {
                return SP_RETURN_NOT_FOUND;
            }
            return HwFoundAdapter(DevExt, ConfigInfo, (PUCHAR)pciBuffer, ArgumentString, TRUE);
        }

        if (!IsNvmeDevice(baseClass, subClass, progIf)) {
            return SP_RETURN_NOT_FOUND;
        }
        
        // Ensure ConfigInfo matches the adapter we found (needed for non-PnP/textmode/NT4 scan paths)
        ConfigInfo->AdapterInterfaceType = PCIBus;
        ConfigInfo->SystemIoBusNumber = busNumber;
        ConfigInfo->SlotNumber = slotNumber;
        return HwFoundAdapter(DevExt, ConfigInfo, (PUCHAR)pciBuffer, ArgumentString, TRUE);
    }

scanloop:
    // Read PCI configuration space for THIS slot only
    bytesRead = GetPciConfig(DevExt, busNumber, slotNumber, pciBuffer, 256);

    if (bytesRead == 0) {
        // No device in this slot - tell SCSI port to keep scanning other slots
        goto scannext;
    }

    // Extract Vendor ID and Device ID
    DevExt->VendorId = *(USHORT*)&((PUCHAR)pciBuffer)[PCI_VENDOR_ID_OFFSET];
    DevExt->DeviceId = *(USHORT*)&((PUCHAR)pciBuffer)[PCI_DEVICE_ID_OFFSET];

    // Check for invalid vendor ID
    if (DevExt->VendorId == 0xFFFF || DevExt->VendorId == 0x0000) {
        // No valid device in this slot - tell SCSI port to keep scanning other slots
        goto scannext;
    }

    // Functions 1-7 only exist on multi-function devices (some chipsets
    // answer for every function of a single-function device). Linear slot
    // numbers: device in bits 4:0, function in bits 7:5.
    if ((slotNumber >> 5) != 0) {
        ULONG header0[4];
        if (GetPciConfig(DevExt, busNumber, slotNumber & 31, header0, sizeof(header0)) < sizeof(header0) ||
            !(((PUCHAR)header0)[PCI_HEADER_TYPE_OFFSET] & 0x80)) {
            goto scannext;
        }
    }

    // Extract class code information
    DevExt->RevisionId = ((PUCHAR)pciBuffer)[PCI_REVISION_ID_OFFSET];
    progIf = ((PUCHAR)pciBuffer)[PCI_CLASS_CODE_OFFSET];
    subClass = ((PUCHAR)pciBuffer)[PCI_CLASS_CODE_OFFSET + 1];
    baseClass = ((PUCHAR)pciBuffer)[PCI_CLASS_CODE_OFFSET + 2];

#ifdef NVMEWIN_DBG_EXTRA
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFindAdapter - bus %d slot %d: VID=%04X DID=%04X Class=%02X%02X%02X\n",
                   busNumber, slotNumber, DevExt->VendorId, DevExt->DeviceId,
                   baseClass, subClass, progIf);
#endif

    // An Intel VMD: its NVMe controllers one by one, HwContext[2] the next
    // (nvmevmd.c)
    if (NvmeIsVmd((PUCHAR)pciBuffer) && !ArgPresent(ArgumentString, "VMD=0")) {
        ULONG child = HwContext ? ((PULONG)HwContext)[2] : 0;
        DevExt->BusNumber = busNumber;
        DevExt->SlotNumber = slotNumber;
        if (hasSlot) {
            ConfigInfo->AdapterInterfaceType = PCIBus;
            ConfigInfo->SystemIoBusNumber = busNumber;
            ConfigInfo->SlotNumber = slotNumber;
        }
        if (child < NVMEWIN_VMD_MAX_CHILDREN &&
            NvmeVmdAttach(DevExt, ConfigInfo, busNumber, slotNumber, (PUCHAR)pciBuffer, child)) {
            if (HwContext) {
                ((PULONG)HwContext)[0] = busNumber;
                ((PULONG)HwContext)[1] = slotNumber;
                ((PULONG)HwContext)[2] = child + 1;
                *Again = TRUE;
            } else {
                *Again = FALSE;
            }
            return HwFoundAdapter(DevExt, ConfigInfo, (PUCHAR)pciBuffer, ArgumentString, hasSlot);
        }
        DevExt->VmdChildCfg = NULL;
        if (HwContext) ((PULONG)HwContext)[2] = 0;
        goto scannext;
    }

    // An Intel AHCI/RAID function with RST remapped NVMe controllers: those
    // one by one, HwContext[2] the next (nvmevmd.c)
    if (NvmeIsRemapHost((PUCHAR)pciBuffer) && !ArgPresent(ArgumentString, "REMAP=0")) {
        ULONG child = HwContext ? ((PULONG)HwContext)[2] : 0;
        if (hasSlot) {
            ConfigInfo->AdapterInterfaceType = PCIBus;
            ConfigInfo->SystemIoBusNumber = busNumber;
            ConfigInfo->SlotNumber = slotNumber;
        }
        if (NvmeRemapAttach(DevExt, ConfigInfo, busNumber, slotNumber, (PUCHAR)pciBuffer, child)) {
            if (HwContext) {
                ((PULONG)HwContext)[0] = busNumber;
                ((PULONG)HwContext)[1] = slotNumber;
                ((PULONG)HwContext)[2] = child + 1;
                *Again = TRUE;
            } else {
                *Again = FALSE;
            }
            return HwFoundAdapter(DevExt, ConfigInfo, (PUCHAR)pciBuffer, ArgumentString, hasSlot);
        }
        DevExt->RemapNoConfig = FALSE;
        if (HwContext) ((PULONG)HwContext)[2] = 0;
        goto scannext;
    }

    // Check if this is an NVMe device
    if (IsNvmeDevice(baseClass, subClass, progIf)) {
        // Found an NVMe device at the slot SCSI port asked us to check!
        DevExt->BusNumber = busNumber;
        DevExt->SlotNumber = slotNumber;

#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFindAdapter - bus %d slot %d: VID=%04X DID=%04X\n",
                       busNumber, slotNumber, DevExt->VendorId, DevExt->DeviceId);
#endif
        // Ensure ConfigInfo matches the adapter we found (needed for non-PnP/textmode/NT4 scan paths)
        if (hasSlot) {
            ConfigInfo->AdapterInterfaceType = PCIBus;
            ConfigInfo->SystemIoBusNumber = busNumber;
            ConfigInfo->SlotNumber = slotNumber;
        }
        // Store next slot/bus so we can resume scanning on next call
        if (HwContext) {
#ifdef NVMEWIN_DBG
            ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFindAdapter - NT4: store HwContext to resume scanning\n");
#endif
            ((PULONG)HwContext)[0] = DevExt->BusNumber;
            ((PULONG)HwContext)[1] = DevExt->SlotNumber + 1;
            if (((PULONG)HwContext)[1] >= (PCI_MAX_DEVICES*PCI_MAX_FUNCTION)) {
                ((PULONG)HwContext)[1] = 0;
                ((PULONG)HwContext)[0]++;
            }
            *Again = TRUE;
        } else {
            *Again = FALSE;
        }
#ifdef NVMEWIN_DBG
        if (!HwContext) {
            ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFindAdapter - uh oh no HwContext! are we going to scan whole thing again?\n");
        }
#endif
        return HwFoundAdapter(DevExt, ConfigInfo, (PUCHAR)pciBuffer, ArgumentString, hasSlot);
    }

scannext:
    // NT4 or install time: Continue scanning the bus
    // (linear slot numbers: device in bits 4:0, function in bits 7:5)
    slotNumber++;
    if (slotNumber >= (PCI_MAX_DEVICES*PCI_MAX_FUNCTION)) {
        busNumber++;
        slotNumber = 0;
        if (busNumber == 16) { // theoretically 256 but we arent going to waste cycles
            *Again = FALSE;
            return SP_RETURN_NOT_FOUND;
        }
    }
    goto scanloop;
#endif
}

//
// INTMS / INTMC: pin-based and single-message MSI only; with MSI-X the
// controller's mask registers are not to be touched (NVMe 1.4, 3.1.3/3.1.4)
//
VOID NvmeIntMask(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Mask)
{
#if !defined(NVMEWIN_W9X)
    if (Mask & 1) DevExt->MsiIntMasked = TRUE;
    if (DevExt->Msi.Mode == MSIX_MODE_MSIX) return;
#endif
    NvmeWriteReg32(DevExt, NVME_REG_INTMS, Mask);
}

VOID NvmeIntUnmask(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Mask)
{
#if !defined(NVMEWIN_W9X)
    if (Mask & 1) DevExt->MsiIntMasked = FALSE;
    if (DevExt->Msi.Mode == MSIX_MODE_MSIX) return;
#endif
    NvmeWriteReg32(DevExt, NVME_REG_INTMC, Mask);
}

#if !defined(NVMEWIN_W9X)
//
// MSI-X / MSI (msixcore.h, MPL-2.0, derived from msi4nt): the message goes
// to the IDT vector ScsiPort connected for the INTx line, so HwInterrupt
// runs unchanged. MSI-X, else MSI, else the line, else Fast Polling (the
// watchdog in NvmeTimer). "MSI=0" keeps the line, "MSI=1" MSI only,
// "MSI=2" also on a line another function shares.
//
PVOID __stdcall MmMapIoSpace(PHYSICAL_ADDRESS PhysicalAddress, SIZE_T NumberOfBytes, ULONG CacheType);
VOID __stdcall MmUnmapIoSpace(PVOID BaseAddress, SIZE_T NumberOfBytes);

static PUCHAR g_NvmeLapic;

typedef struct _NVME_MSI_TABLE_MAP {
    PHYSICAL_ADDRESS Physical;
    ULONG Bytes;
    PVOID Virtual;
    ULONG Bus;
    ULONG Slot;
} NVME_MSI_TABLE_MAP;

#define NVME_MSI_TABLE_MAPS 16
static NVME_MSI_TABLE_MAP g_NvmeMsiTables[NVME_MSI_TABLE_MAPS];

// HwFindAdapter runs during serialized starts. ScsiStopAdapter does not
// distinguish a stop for restart from removal, so retire a changed mapping
// at the next start of the same bus/slot. A removed adapter leaves at most
// one mapping per bus/slot for the driver's lifetime.
static PVOID NvmeMsiMapTable(IN PHW_DEVICE_EXTENSION DevExt, PHYSICAL_ADDRESS Physical, ULONG Bytes)
{
    NVME_MSI_TABLE_MAP *map, *owner = NULL, *freeMap = NULL;
    PVOID shared = NULL;
    ULONG i;

    for (i = 0; i < NVME_MSI_TABLE_MAPS; i++) {
        map = &g_NvmeMsiTables[i];
        if (map->Virtual == NULL) {
            if (freeMap == NULL) freeMap = map;
            continue;
        }
        if (map->Bus == DevExt->BusNumber && map->Slot == DevExt->SlotNumber) owner = map;
        if (map->Physical.QuadPart == Physical.QuadPart && map->Bytes == Bytes) shared = map->Virtual;
    }
    if (owner != NULL) {
        if (owner->Virtual == shared) return shared;
        for (i = 0; i < NVME_MSI_TABLE_MAPS; i++) {
            map = &g_NvmeMsiTables[i];
            if (map != owner && map->Virtual == owner->Virtual) break;
        }
        if (i == NVME_MSI_TABLE_MAPS) MmUnmapIoSpace(owner->Virtual, owner->Bytes);
        owner->Virtual = NULL;
    } else {
        owner = freeMap;
        if (owner == NULL) return NULL;
    }
    if (shared == NULL) shared = MmMapIoSpace(Physical, Bytes, 0);
    if (shared == NULL) return NULL;
    owner->Physical = Physical;
    owner->Bytes = Bytes;
    owner->Virtual = shared;
    owner->Bus = DevExt->BusNumber;
    owner->Slot = DevExt->SlotNumber;
    return shared;
}

static VOID NvmeMsiApplyIntMask(PVOID Context, BOOLEAN Masked)
{
    PHW_DEVICE_EXTENSION DevExt = (PHW_DEVICE_EXTENSION)Context;

    if (Masked) NvmeIntMask(DevExt, 0xFFFFFFFF);
    else NvmeIntUnmask(DevExt, 1);
}

static VOID NvmeMsiModeChanged(IN PHW_DEVICE_EXTENSION DevExt, ULONG OldMode)
{
    MsixModeChanged(&DevExt->Msi, OldMode, DevExt->MsiIntMasked, NvmeMsiApplyIntMask);
}

static VOID NvmeIntxGate(IN PHW_DEVICE_EXTENSION DevExt)
{
    PMSIX_STATE m = &DevExt->Msi;
    USHORT cmd, next;

    if (m->Mode != MSIX_MODE_NONE && !m->IntdCapable) return;
    cmd = ReadPciConfigWord(DevExt, PCI_COMMAND_OFFSET);
    if (cmd == 0xFFFF) return;
    if (m->Mode != MSIX_MODE_NONE || m->NoLine) next = (USHORT)(cmd | PCI_INTERRUPT_DISABLE);
    else next = (USHORT)(cmd & ~PCI_INTERRUPT_DISABLE);
    if (cmd != next) WritePciConfigWord(DevExt, PCI_COMMAND_OFFSET, next);
}

BOOLEAN NvmeMsiResync(IN PHW_DEVICE_EXTENSION DevExt)
{
    PMSIX_STATE m = &DevExt->Msi;
    BOOLEAN lost;

    lost = MsixResync(m, DevExt->MsiIntMasked, NvmeMsiApplyIntMask);
    if (m->NoLine && m->Mode == MSIX_MODE_NONE) NvmeIntxGate(DevExt);
    return lost;
}

VOID NvmeMsiArmHeld(IN PHW_DEVICE_EXTENSION DevExt)
{
    ULONG oldMode = DevExt->Msi.Mode;

    if (oldMode == MSIX_MODE_NONE && DevExt->Msi.Wanted == MSIX_MODE_MSIX) {
        DevExt->Msi.HoldMasked = TRUE;
        MsixArm(&DevExt->Msi);
        NvmeMsiModeChanged(DevExt, oldMode);
    }
}

VOID NvmeMsiEnable(IN PHW_DEVICE_EXTENSION DevExt)
{
    PMSIX_STATE m = &DevExt->Msi;
    ULONG oldMode = m->Mode;

    if (m->Mode == MSIX_MODE_MSIX && m->HoldMasked) {
        MsixUnmask(m);
    } else if (m->Mode == MSIX_MODE_NONE && m->Wanted != MSIX_MODE_NONE) {
        m->HoldMasked = FALSE;
        MsixArm(m);
    }
    NvmeMsiModeChanged(DevExt, oldMode);
    NvmeIntxGate(DevExt);
    if (m->NoLine && m->Wanted == MSIX_MODE_NONE && !DevExt->PollMode) NvmeEnterPollMode(DevExt);
}

static VOID NvmeMsiDisarm(IN PHW_DEVICE_EXTENSION DevExt)
{
    ULONG oldMode = DevExt->Msi.Mode;

    MsixDisarm(&DevExt->Msi);
    NvmeMsiModeChanged(DevExt, oldMode);
}

static BOOLEAN NvmeMsiCfgRead(PVOID Context, ULONG Offset, PVOID Buffer, ULONG Length)
{
    PHW_DEVICE_EXTENSION DevExt = (PHW_DEVICE_EXTENSION)Context;
    UCHAR cfg[256];
    ULONG i;
    if (Offset + Length > 256) return FALSE;
    memset(cfg, 0xFF, sizeof(cfg));
    if (GetPciConfig(DevExt, DevExt->BusNumber, DevExt->SlotNumber, cfg, 256) < Offset + Length) return FALSE;
    for (i = 0; i < Length; i++) ((PUCHAR)Buffer)[i] = cfg[Offset + i];
    return TRUE;
}

static BOOLEAN NvmeMsiCfgWrite(PVOID Context, ULONG Offset, PVOID Buffer, ULONG Length)
{
    PHW_DEVICE_EXTENSION DevExt = (PHW_DEVICE_EXTENSION)Context;
    if (Length == 2) WritePciConfigWord(DevExt, Offset, *(PUSHORT)Buffer);
    else if (Length == 4) WritePciConfigDword(DevExt, Offset, *(PULONG)Buffer);
    else return FALSE;
    return TRUE;
}

#if (_WIN32_WINNT < 0x500)
static BOOLEAN NvmeMsiCfgOther(PVOID Context, ULONG Bus, ULONG Device, ULONG Function, PUCHAR Header40)
{
    PHW_DEVICE_EXTENSION DevExt = (PHW_DEVICE_EXTENSION)Context;
    PCI_SLOT_NUMBER slot;
    slot.u.AsULONG = 0;
    slot.u.bits.DeviceNumber = Device;
    slot.u.bits.FunctionNumber = Function;
    return (BOOLEAN)(GetPciConfig(DevExt, Bus, slot.u.AsULONG, Header40, 0x40) >= 0x40);
}

// NT 3.x/4.0: a line number read through the HAL, as its system vector
static ULONG NvmeMsiLineMap(PVOID MapContext, ULONG Bus, UCHAR Line)
{
    UCHAR irql = 0;
    ULONG affinity = 0;
    (VOID)MapContext;
    return HalGetInterruptVector(PCIBus, Bus, Line, Line, &irql, &affinity);
}
#endif

// HwFindAdapter: what the controller offers and the line ScsiPort connects;
// the messages are armed in HwInitialize
static VOID NvmeMsiProbe(IN PHW_DEVICE_EXTENSION DevExt, IN PCHAR Args, IN UCHAR Line)
{
    PMSIX_STATE m = &DevExt->Msi;
    ULONG allow = MSIX_MODE_MSIX, vector = 0, irql = 0;
    ULONG_PTR affinity = 0;
#if (_WIN32_WINNT >= 0x500)
    IRQCAPT_INFO info;
    BOOLEAN captured, noLine, msiOff, irqOff, scanShared;

    memset(&info, 0, sizeof(info));
    captured = NvmeIrqCaptTake(DevExt->BusNumber, DevExt->SlotNumber, &info);
    noLine = (BOOLEAN)(m->NoLine || (captured && info.Route == IRQCAPT_ROUTE_ISA));
    msiOff = ArgPresent(Args, "MSI=0");
    irqOff = ArgPresent(Args, "IRQ=0");
#else
    PCI_SLOT_NUMBER slot;
#endif

    memset(m, 0, sizeof(MSIX_STATE));
    DevExt->MsiEntries = 0;
    DevExt->MsiLastEntries = 0;
    DevExt->MsiElapsed = 0;
#if (_WIN32_WINNT >= 0x500)
    (VOID)Line;
    if (captured && (info.Bus != DevExt->BusNumber ||
                     (info.Device | (info.Function << 5)) != DevExt->SlotNumber)) {
        captured = FALSE;
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "NVMe MSI: START PCI address mismatch; using %s\n",
                       noLine ? "Fast Polling" : "the original line");
#endif
    }
    m->NoLine = noLine;
    if (m->NoLine) NvmeIntxGate(DevExt);
    if (m->NoLine && (!captured || info.Route != IRQCAPT_ROUTE_ISA || !info.Affinity || msiOff || irqOff)) {
#ifdef NVMEWIN_DBG
        if (msiOff || irqOff)
            ScsiDebugPrint(0, "NVMe MSI: adapter MSI=0 or IRQ=0 after ISA START; using Fast Polling\n");
#endif
        DevExt->PollMode = TRUE;
        NvmeIntMask(DevExt, 0xFFFFFFFF);
        return;
    }
#endif
    if (DevExt->PollMode || DevExt->DumpMode || DevExt->VmdChildCfg != NULL || DevExt->RemapNoConfig ||
        ArgPresent(Args, "MSI=0")) {
        if (m->NoLine) {
            DevExt->PollMode = TRUE;
            NvmeIntMask(DevExt, 0xFFFFFFFF);
        }
        return;
    }
    if (ArgPresent(Args, "MSI=1")) allow = MSIX_MODE_MSI;
    m->SharedOk = (BOOLEAN)ArgPresent(Args, "MSI=2");
#if (_WIN32_WINNT >= 0x500)
    if (!captured || !info.Affinity || info.IsaOnly) return;
    if (g_NvmeNt6 && !info.AllowNt6 && !ArgPresent(Args, "MSINT6=1")) return;
    vector = info.Vector;
    irql = info.Irql;
    affinity = info.Affinity;
    // A shareable line can gain a peer the scan cannot see yet.
    scanShared = (BOOLEAN)(!m->NoLine && !m->SharedOk && info.Exclusive && NvmeOwnLineShared(&info));
    if (!MsixOwnLineAllowed(m->NoLine, m->SharedOk, info.Exclusive, scanShared)) return;
#else
    vector = DevExt->MsiLineVector;
    irql = DevExt->MsiLineIrql;
    affinity = DevExt->MsiLineAffinity;
    slot.u.AsULONG = DevExt->SlotNumber;
    if (!m->SharedOk &&
        MsixLineSharedMap(NvmeMsiCfgOther, DevExt, DevExt->BusNumber, slot.u.bits.DeviceNumber,
                          slot.u.bits.FunctionNumber, Line, Line, NvmeMsiLineMap, NULL)) return;
#endif
    m->Affinity = affinity;
    m->CurrentCpu = NvmeCurrentCpu;
    m->Context = DevExt;
    m->Read = NvmeMsiCfgRead;
    m->Write = NvmeMsiCfgWrite;
    if (allow == MSIX_MODE_MSIX && MsixWalk(m) && m->MsixCap != 0) {
        ULONG bytes = m->TableEntries * 16;
        if (m->TableBir == 0 && m->TableOffset + bytes <= DevExt->ControllerRegistersLength) {
            m->Table = (volatile ULONG *)((PUCHAR)DevExt->ControllerRegisters + m->TableOffset);
        } else if (m->TableBir < 6) {
            // the table in another BAR: mapped on its own
            ULONG lo = ReadPciConfigDword(DevExt, 0x10 + 4 * m->TableBir), hi = 0;
            PHYSICAL_ADDRESS pa;
            if (!(lo & 1)) {
                if ((lo & 6) == 4 && m->TableBir < 5) hi = ReadPciConfigDword(DevExt, 0x14 + 4 * m->TableBir);
                pa.LowPart = lo & ~0xFUL;
                pa.HighPart = (LONG)hi;
                if (pa.QuadPart != 0) {
                    pa.QuadPart += m->TableOffset;
                    m->Table = (volatile ULONG *)NvmeMsiMapTable(DevExt, pa, bytes);
                }
            }
        }
    }
    MsixProbe(m, vector, irql,
#if defined(_AMD64_) || defined(_M_AMD64) || defined(__x86_64__)
              TRUE,
#else
              FALSE,
#endif
              allow);
#if (_WIN32_WINNT >= 0x500)
    if (m->NoLine && m->Wanted == MSIX_MODE_NONE) {
        DevExt->PollMode = TRUE;
        NvmeIntMask(DevExt, 0xFFFFFFFF);
    }
#endif
    if (m->Wanted != MSIX_MODE_NONE) {
        if (g_NvmeLapic == NULL) {
            PHYSICAL_ADDRESS pa;
            pa.LowPart = MsixApicBaseLow() & 0xFFFFF000UL;
            pa.HighPart = (LONG)(MsixApicBaseHigh() & 0xFF);
            g_NvmeLapic = (PUCHAR)MmMapIoSpace(pa, 0x1000, 0);
        }
        m->Lapic = g_NvmeLapic;
    }
}
#endif

//
// HwInitialize - Initialize the adapter
//
BOOLEAN HwInitialize(IN PVOID DeviceExtension)
{
    PHW_DEVICE_EXTENSION DevExt = (PHW_DEVICE_EXTENSION)DeviceExtension;

#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwInitialize called\n");
#endif

#ifdef NVMEWIN_W9X
    if (!DevExt->PollMode && !NvmeEnableStartIntx9x(DevExt, FALSE)) {
        DevExt->PollWhy = POLL_WHY_INTX_OFF;
        NvmeEnterPollMode(DevExt);
    }
#else
    if (DevExt->PollMode) NvmeIntxGate(DevExt);
#endif
    // Step 3: Enable interrupts
    // This is done after initialization is complete but before HwInitialize returns,
    // so ScsiPort knows we're interrupt-capable. Fast Polling keeps them masked.
    if (!DevExt->PollMode) {
#ifdef NVMEWIN_W9X
        NvmeWriteReg32(DevExt, NVME_REG_INTMC, 0x00000001);
#else
        NvmeEnableInterrupts(DevExt);
#endif
    }

    NvmeArmHotPlug(DevExt);
#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwInitialize finished successfully\n");
#endif
    return TRUE;
}

//
// HwStartIo - Process SCSI request
//
static BOOLEAN NvmeStartIo(IN PVOID DeviceExtension, IN PSCSI_REQUEST_BLOCK Srb, IN BOOLEAN DriverIoctl);

static VOID NvmeRequestTimer(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Usec);
static BOOLEAN NvmeDispatchSrb(IN PVOID DeviceExtension, IN PSCSI_REQUEST_BLOCK Srb, IN BOOLEAN Poll);

static VOID NvmeRunHeldRequest(IN PHW_DEVICE_EXTENSION DevExt, IN BOOLEAN FromInterrupt);
static VOID NvmePollSrb(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb);
static BOOLEAN NvmeResetForPort(IN PHW_DEVICE_EXTENSION DevExt);

static ULONG NvmeSrbTimeLeft(IN PSCSI_REQUEST_BLOCK Srb, IN ULONG Now)
{
    PNVME_SRB_EXTENSION ext = (PNVME_SRB_EXTENSION)Srb->SrbExtension;
    // The start can fall between timer callbacks. Allow for one full
    // idle polling interval when judging the port's request deadline.
    ULONG elapsed = Now - ext->HpStartedMs;
    ULONG timeout = Srb->TimeOutValue ? Srb->TimeOutValue : 10;

    // Cap the multiplication before comparing against the remaining grace.
    if (timeout > 0xFFFFFFFFUL / 1000) timeout = 0xFFFFFFFFUL / 1000;
    timeout *= 1000;
    return elapsed < timeout && timeout - elapsed > NVMEWIN_HOTPLUG_USEC / 1000 ?
           timeout - elapsed - NVMEWIN_HOTPLUG_USEC / 1000 : 0;
}

static BOOLEAN NvmeCanHoldRequest(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb)
{
    ULONG index = NVME_LUN_INDEX(Srb);
    ULONG grace = DevExt->HpGraceUsec;

    // A namespace that was absent when the request arrived can fill its
    // old slot at recovery. Never let a held request write into that slot.
    if (Srb->Function == SRB_FUNCTION_EXECUTE_SCSI &&
        (DevExt->IdentityHeld ?
         (index >= DevExt->PrevLunCount || DevExt->PrevLuns[index].NamespaceId == 0) :
         (index >= DevExt->LunCount || DevExt->Luns[index].NamespaceId == 0))) return FALSE;
    if (DevExt->HpRecovering && DevExt->HpRetireStatus == SRB_STATUS_BUS_RESET &&
        DevExt->HpRecoveryUsec < NVMEWIN_HOTPLUG_GRACE_USEC) {
        grace = NVMEWIN_HOTPLUG_GRACE_USEC - DevExt->HpRecoveryUsec;
    }
    return (BOOLEAN)(NvmeSrbTimeLeft(Srb, DevExt->HpTimerMs) >
                     grace / 1000 + (NVMEWIN_HOTPLUG_USEC + 2 * NVMEWIN_WATCHDOG_USEC) / 1000);
}

static BOOLEAN NvmeCanQueueSrb(IN PSCSI_REQUEST_BLOCK Srb)
{
    if (Srb->Function == SRB_FUNCTION_FLUSH) return TRUE;
    if (Srb->Function != SRB_FUNCTION_EXECUTE_SCSI || !Srb->CdbLength) return FALSE;
    switch (Srb->Cdb[0]) {
        case SCSIOP_READ6:
        case SCSIOP_READ:
        case SCSIOP_READ12:
        case SCSIOP_READ16:
        case SCSIOP_WRITE6:
        case SCSIOP_WRITE:
        case SCSIOP_WRITE12:
        case SCSIOP_WRITE16:
        case SCSIOP_VERIFY6:
        case SCSIOP_VERIFY:
        case SCSIOP_VERIFY12:
        case SCSIOP_VERIFY16:
        case SCSIOP_SYNCHRONIZE_CACHE:
        case SCSIOP_SYNCHRONIZE_CACHE16:
            return TRUE;
    }
    return FALSE;
}

// ScsiPort's serialized miniport callbacks protect the issued list and FIFO,
// like the existing queue heads and completion state. RequestComplete transfers
// ownership to the port, so unlink before notifying it and never look at the
// returned SRB again.
VOID NvmeNextRequest(IN PHW_DEVICE_EXTENSION DevExt)
{
#ifdef NVMEWIN_W9X
    if (DevExt->SplitActiveSrb != NULL) return;
#endif
    if (DevExt->HpHead == NULL && !DevExt->HpGraceUsec && !DevExt->HpDrainActive &&
        (!(DevExt->HpSerialize || DevExt->HpDraining) || DevExt->HpIssued == NULL)) {
        ScsiPortNotification(NextRequest, DevExt, NULL);
    }
}

static VOID NvmeTrackIssued(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb)
{
    PNVME_SRB_EXTENSION ext = (PNVME_SRB_EXTENSION)Srb->SrbExtension;

    ext->HpNext = DevExt->HpIssued;
    ext->HpIssuedLink = &DevExt->HpIssued;
    ext->HpAbort = NULL;
    ext->HpOpcode = 0xFF;
    ext->HpMutates = FALSE;
    ext->HpSuperseded = FALSE;
    if (DevExt->HpIssued != NULL) {
        ((PNVME_SRB_EXTENSION)DevExt->HpIssued->SrbExtension)->HpIssuedLink = &ext->HpNext;
    }
    DevExt->HpIssued = Srb;
}

VOID NvmeTrackWrite(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb)
{
    DevExt->HpWrites[NVME_LUN_INDEX(Srb)]++;
    DevExt->HpTotalWrites++;
}

static VOID NvmeUnlinkIssued(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb)
{
    PNVME_SRB_EXTENSION Ext = (PNVME_SRB_EXTENSION)Srb->SrbExtension;

    if (Ext->HpOpcode == NVME_CMD_WRITE) {
        DevExt->HpWrites[NVME_LUN_INDEX(Srb)]--;
        DevExt->HpTotalWrites--;
    }
    if (DevExt->HpPolling == Srb) DevExt->HpPolling = NULL;
    *Ext->HpIssuedLink = Ext->HpNext;
    if (Ext->HpNext != NULL) {
        ((PNVME_SRB_EXTENSION)Ext->HpNext->SrbExtension)->HpIssuedLink = Ext->HpIssuedLink;
    }
    Ext->HpIssuedLink = NULL;
}

// Called before a successful DSM completion releases its range page.
VOID NvmeMarkSuperseded(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb)
{
    PNVME_SRB_EXTENSION ext = (PNVME_SRB_EXTENSION)Srb->SrbExtension;
    BOOLEAN admin = (BOOLEAN)(Srb->Function == SRB_FUNCTION_IO_CONTROL);
    PSCSI_REQUEST_BLOCK older;
    PULONG ranges = NULL;

    if (!DevExt->HotPlug || !ext->HpMutates || ext->HpIssuedLink == NULL ||
        !(admin ? DevExt->HpTotalWrites : DevExt->HpWrites[NVME_LUN_INDEX(Srb)])) return;
    if (ext->HpOpcode == NVME_CMD_DSM && !admin) {
        if (ext->PrpListPage == 0xFF) return;
        ranges = (PULONG)GetPrpListPageVirtual(DevExt, ext->PrpListPage);
    }
    for (older = ext->HpNext; older != NULL;
         older = ((PNVME_SRB_EXTENSION)older->SrbExtension)->HpNext) {
        PNVME_SRB_EXTENSION old = (PNVME_SRB_EXTENSION)older->SrbExtension;
        if (old->HpOpcode != NVME_CMD_WRITE || old->HpSuperseded) continue;
        if (admin) {
            old->HpSuperseded = TRUE;
        } else if (older->TargetId == Srb->TargetId && older->Lun == Srb->Lun) {
            ULONG i, count = ranges != NULL ? ext->HpDsmRanges : 1;
            for (i = 0; i < count; i++) {
                ULONGLONG first = ext->HpFirstLba, last = ext->HpLastLba;
                if (ranges != NULL) {
                    PULONG range = ranges + i * 4;
                    first = ((ULONGLONG)range[3] << 32) | range[2];
                    last = first + range[1] - 1;
                }
                if (old->HpFirstLba <= last && first <= old->HpLastLba) {
                    old->HpSuperseded = TRUE;
                    break;
                }
            }
        }
    }
}

VOID NvmeCompleteSrb(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb)
{
    PSCSI_REQUEST_BLOCK abort = NULL;
    BOOLEAN abortSucceeded = (BOOLEAN)(Srb->SrbStatus == SRB_STATUS_ABORTED);

    if (DevExt->HpPolling == Srb) DevExt->HpPolling = NULL;
    if (Srb->SrbExtension != NULL) {
        PNVME_SRB_EXTENSION ext = (PNVME_SRB_EXTENSION)Srb->SrbExtension;
#ifdef NVMEWIN_W9X
        // Keep the original length for replay and zero it on terminal failure.
        if (ext->HpRetired && Srb->SrbStatus != SRB_STATUS_SUCCESS) Srb->DataTransferLength = 0;
#endif
        if (ext->HpIssuedLink != NULL) {
            if (Srb->SrbStatus == SRB_STATUS_SUCCESS && ext->HpOpcode == NVME_CMD_WRITE) {
                NvmeMarkSuperseded(DevExt, Srb);
            }
            if (ext->HpSuperseded && Srb->SrbStatus != SRB_STATUS_SUCCESS) {
                // A request-level check condition. Retrying this write could
                // overwrite a newer successful write or deallocation.
                if (Srb->SenseInfoBuffer != NULL && Srb->SenseInfoBufferLength >= 14 &&
                    !(Srb->SrbFlags & SRB_FLAGS_DISABLE_AUTOSENSE)) {
                    // Legacy class drivers explicitly stop retrying ASC 20h.
                    ScsiSetSense(DevExt, Srb, SCSI_SENSE_ILLEGAL_REQUEST, ASC_INVALID_COMMAND_OPCODE, 0);
                    if (Srb->SenseInfoBufferLength > 18) Srb->SenseInfoBufferLength = 18;
                } else {
                    // A port that cannot return the sense must still see a
                    // terminal request error rather than a retryable reset.
                    Srb->SrbStatus = SRB_STATUS_INVALID_REQUEST;
                    Srb->ScsiStatus = SCSISTAT_GOOD;
                    Srb->SenseInfoBufferLength = 0;
                }
            }
            abort = ext->HpAbort;
            NvmeUnlinkIssued(DevExt, Srb);
        }
    }
    ScsiPortNotification(RequestComplete, DevExt, Srb);
    if (abort != NULL) {
        abort->SrbStatus = abortSucceeded ? SRB_STATUS_SUCCESS : SRB_STATUS_ABORT_FAILED;
        ScsiPortNotification(RequestComplete, DevExt, abort);
    }
    if (DevExt->HpDraining && DevExt->HpIssued == NULL && DevExt->HpHead == NULL) {
        DevExt->HpDraining = FALSE;
    }
}

static VOID NvmeHoldRequest(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb)
{
    ((PNVME_SRB_EXTENSION)Srb->SrbExtension)->HpNext = NULL;
    Srb->SrbStatus = SRB_STATUS_PENDING;
    if (DevExt->HpTail != NULL) {
        ((PNVME_SRB_EXTENSION)DevExt->HpTail->SrbExtension)->HpNext = Srb;
    } else {
        DevExt->HpHead = Srb;
    }
    DevExt->HpTail = Srb;
}

static PSCSI_REQUEST_BLOCK NvmeTakeHeldRequest(IN PHW_DEVICE_EXTENSION DevExt)
{
    PSCSI_REQUEST_BLOCK srb = DevExt->HpHead;

    DevExt->HpHead = ((PNVME_SRB_EXTENSION)srb->SrbExtension)->HpNext;
    if (DevExt->HpHead == NULL) {
        DevExt->HpTail = NULL;
    }
    return srb;
}

static VOID NvmeFlushHeldLun(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb)
{
    PSCSI_REQUEST_BLOCK *link = &DevExt->HpHead;
    PSCSI_REQUEST_BLOCK previous = NULL;

    while (*link != NULL) {
        PSCSI_REQUEST_BLOCK held = *link;
        PNVME_SRB_EXTENSION ext = (PNVME_SRB_EXTENSION)held->SrbExtension;
        if (held->PathId == Srb->PathId && held->TargetId == Srb->TargetId && held->Lun == Srb->Lun) {
            *link = ext->HpNext;
            if (DevExt->HpTail == held) {
                DevExt->HpTail = previous;
            }
            held->SrbStatus = SRB_STATUS_REQUEST_FLUSHED;
            NvmeCompleteSrb(DevExt, held);
        } else {
            previous = held;
            link = &ext->HpNext;
        }
    }
}

VOID NvmeFailIssuedRequests(IN PHW_DEVICE_EXTENSION DevExt, IN UCHAR Status)
{
    // Caller has disabled the old queues or taken the adapter offline.
    // Any future setup resets the page bitmap,
    // so these retired requests must never free their old pages separately.
    while (DevExt->HpIssued != NULL) {
        PSCSI_REQUEST_BLOCK srb = DevExt->HpIssued;
        PNVME_SRB_EXTENSION ext = (PNVME_SRB_EXTENSION)srb->SrbExtension;
        ext->HpMutates = FALSE;
        srb->SrbStatus = ext->HpAbort != NULL && Status != SRB_STATUS_BUS_RESET ? SRB_STATUS_ABORTED : Status;
#ifdef NVMEWIN_W9X
        NvmeRetireSplit9x(DevExt, srb);
        srb->DataTransferLength = 0;
        if (ext->SplitFirstError != NVME_SC_SUCCESS) {
            NvmeSetSenseFromStatus(DevExt, srb, ext->SplitFirstError);
        }
#endif
        NvmeCompleteSrb(DevExt, srb);
    }
}

VOID NvmeFailHeldRequests(IN PHW_DEVICE_EXTENSION DevExt, IN UCHAR Status)
{
    while (DevExt->HpHead != NULL) {
        PSCSI_REQUEST_BLOCK srb = NvmeTakeHeldRequest(DevExt);
        srb->SrbStatus = Status;
        NvmeCompleteSrb(DevExt, srb);
    }
    DevExt->HpDraining = FALSE;
}

static VOID NvmePushHeldRequest(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb)
{
    ((PNVME_SRB_EXTENSION)Srb->SrbExtension)->HpNext = DevExt->HpHead;
    DevExt->HpHead = Srb;
    if (DevExt->HpTail == NULL) DevExt->HpTail = Srb;
    Srb->SrbStatus = SRB_STATUS_PENDING;
}

BOOLEAN NvmeRetryHeld(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb)
{
    PNVME_SRB_EXTENSION ext = (PNVME_SRB_EXTENSION)Srb->SrbExtension;
    if (!DevExt->HpDrainActive || ext == NULL || ext->HpIssuedLink == NULL) return FALSE;
    NvmeUnlinkIssued(DevExt, Srb);
    NvmePushHeldRequest(DevExt, Srb);
    DevExt->HpRetryHead = TRUE;
    return TRUE;
}

static VOID NvmeRunHeldRequest(IN PHW_DEVICE_EXTENSION DevExt, IN BOOLEAN FromInterrupt)
{
    ULONG dispatched = 0;
    ULONG limit = FromInterrupt || DevExt->TrimEnable ? 1 : 16;
    ULONG pollBudget = NVMEWIN_HOTPLUG_TICK_STALL_USEC / 10;

#ifdef NVMEWIN_W9X
    // The Windows 9x bounce buffer may require a data copy during dispatch.
    if (FromInterrupt) return;
    limit = 1;
#endif
    if (DevExt->HpDrainActive || DevExt->Stopped || DevExt->HpGraceUsec ||
        (FromInterrupt && DevExt->TrimEnable) ||
        DevExt->HpHead == NULL || DevExt->HpIssued != NULL ||
        (NvmeReadReg32(DevExt, NVME_REG_CSTS) & (NVME_CSTS_RDY | NVME_CSTS_CFS)) != NVME_CSTS_RDY) return;

    // Only data-path requests enter this FIFO. The ISR submits at most one,
    // without polling, setup, or requesting another port timer.
    DevExt->HpDrainActive = TRUE;
    DevExt->HpDraining = TRUE;
    DevExt->HpRetryHead = FALSE;
    while (DevExt->HpHead != NULL && DevExt->HpIssued == NULL &&
           !DevExt->HpRetryHead && dispatched++ < limit) {
        PSCSI_REQUEST_BLOCK srb;

        if ((NvmeReadReg32(DevExt, NVME_REG_CSTS) & (NVME_CSTS_RDY | NVME_CSTS_CFS)) != NVME_CSTS_RDY) break;
        srb = NvmeTakeHeldRequest(DevExt);
        if (NvmeSrbTimeLeft(srb, DevExt->HpTimerMs) <= NVMEWIN_WATCHDOG_USEC / 1000) {
            srb->SrbStatus = SRB_STATUS_ABORTED;
            NvmeCompleteSrb(DevExt, srb);
            continue;
        }
        srb->SrbStatus = 0;
        NvmeDispatchSrb(DevExt, srb, FALSE);
        if (!FromInterrupt && DevExt->PollMode && DevExt->HpIssued != NULL) {
            ULONG poll;
            // Poll-mode commands generally finish immediately. Give them a
            // short spin, then fall back to the timer if the device is busy.
            for (poll = 0; poll < 100 && pollBudget && DevExt->HpIssued != NULL; poll++) {
                NvmeProcessAdminCompletion(DevExt);
                NvmeProcessIoCompletion(DevExt);
                if (DevExt->HpIssued == NULL) break;
                ScsiPortStallExecution(10);
                pollBudget--;
            }
        }
    }
    DevExt->HpDrainActive = FALSE;
    if (DevExt->HpIssued == NULL && DevExt->HpHead == NULL) DevExt->HpDraining = FALSE;
}

static BOOLEAN NvmeAbortMatches(IN PSCSI_REQUEST_BLOCK Abort, IN PSCSI_REQUEST_BLOCK Target)
{
    return (BOOLEAN)(Abort->NextSrb != NULL ? Abort->NextSrb == Target :
        Abort->PathId == Target->PathId && Abort->TargetId == Target->TargetId &&
        Abort->Lun == Target->Lun && Abort->QueueTag == Target->QueueTag);
}

static BOOLEAN NvmeAbortRequest(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Abort)
{
    PSCSI_REQUEST_BLOCK *link = &DevExt->HpHead;
    PSCSI_REQUEST_BLOCK previous = NULL, srb;

    while ((srb = *link) != NULL) {
        PNVME_SRB_EXTENSION ext = (PNVME_SRB_EXTENSION)srb->SrbExtension;
        if (NvmeAbortMatches(Abort, srb)) {
            *link = ext->HpNext;
            if (DevExt->HpTail == srb) {
                DevExt->HpTail = previous;
            }
            srb->SrbStatus = SRB_STATUS_ABORTED;
            NvmeCompleteSrb(DevExt, srb);
            return ScsiSuccess(DevExt, Abort);
        }
        previous = srb;
        link = &ext->HpNext;
    }
    for (srb = DevExt->HpIssued; srb != NULL; srb = ((PNVME_SRB_EXTENSION)srb->SrbExtension)->HpNext) {
        if (NvmeAbortMatches(Abort, srb)) {
            PNVME_SRB_EXTENSION ext = (PNVME_SRB_EXTENSION)srb->SrbExtension;
            if (!DevExt->HpGraceUsec || ext->HpAbort != NULL) {
                return ScsiError(DevExt, Abort, SRB_STATUS_ABORT_FAILED);
            }
            // No completions from the old queues during a drop. Finish this
            // target and its abort together once setup or expiry disposes of
            // the old command. Other targets can still be recovered.
            ext->HpAbort = Abort;
            Abort->SrbStatus = SRB_STATUS_PENDING;
            return TRUE;
        }
    }
    return ScsiSuccess(DevExt, Abort);
}

BOOLEAN HwStartIo(IN PVOID DeviceExtension, IN PSCSI_REQUEST_BLOCK Srb)
{
    PHW_DEVICE_EXTENSION DevExt = (PHW_DEVICE_EXTENSION)DeviceExtension;

    if (Srb->SrbExtension != NULL) {
        PNVME_SRB_EXTENSION ext = (PNVME_SRB_EXTENSION)Srb->SrbExtension;
        ext->HpIssuedLink = NULL;
        ext->HpReplayWrite = FALSE;
        ext->HpStartedMs = DevExt->HpTimerMs;
#ifdef NVMEWIN_W9X
        ext->SplitCounted = FALSE;
        ext->HpRetired = FALSE;
        ext->SplitFirstError = NVME_SC_SUCCESS;
#endif
    }
#ifdef NVMEWIN_W9X
    if (Srb->Function == SRB_FUNCTION_EXECUTE_SCSI && Srb->CdbLength != 0) {
        switch (Srb->Cdb[0]) {
            case SCSIOP_READ6:
            case SCSIOP_READ:
            case SCSIOP_READ12:
            case SCSIOP_READ16:
            case SCSIOP_WRITE6:
            case SCSIOP_WRITE:
            case SCSIOP_WRITE12:
            case SCSIOP_WRITE16:
                NvmeDiagAdmission9x(&DevExt->SrbSizes, Srb->DataTransferLength);
                break;

            case NVME_DIAG_READ_BUFFER:
                if (Srb->CdbLength >= 3 &&
                    (Srb->Cdb[1] & 0x1F) == NVME_DIAG_MODE &&
                    Srb->Cdb[2] == NVME_DIAG_BUFFER_ID)
                    return ScsiDiagnostic9x(DevExt, Srb);
                break;

            case NVME_DIAG_INQUIRY:
                if (Srb->CdbLength >= 3 && (Srb->Cdb[1] & 1) &&
                    Srb->Cdb[2] == NVME_DIAG_VPD)
                    return ScsiDiagnostic9x(DevExt, Srb);
                break;
        }
    }
#endif
    if (Srb->Function == SRB_FUNCTION_RESET_BUS) {
        if (Srb->PathId != 0 || NvmeResetForPort(DevExt)) {
            return ScsiSuccess(DevExt, Srb);
        }
        return ScsiError(DevExt, Srb, SRB_STATUS_ERROR);
    }
#ifdef NVMEWIN_W9X
    if (DevExt->SplitActiveSrb != NULL && Srb->PathId == 0) {
        PSCSI_REQUEST_BLOCK parent = DevExt->SplitActiveSrb;
        if (!DevExt->HotPlug && Srb->Function == SRB_FUNCTION_ABORT_COMMAND &&
            NvmeAbortMatches(Srb, parent)) {
            return ScsiError(DevExt, Srb, SRB_STATUS_ABORT_FAILED);
        }
        if (Srb->Function == SRB_FUNCTION_RESET_DEVICE &&
            Srb->TargetId == parent->TargetId && Srb->Lun == parent->Lun) {
            if (NvmeResetForPort(DevExt)) return ScsiSuccess(DevExt, Srb);
            return ScsiError(DevExt, Srb, SRB_STATUS_ERROR);
        }
    }
#endif
    if (DevExt->HotPlug && Srb->PathId == 0 && Srb->TargetId < NVMEWIN_TARGETS) {
        if (Srb->Function == SRB_FUNCTION_RESET_DEVICE) {
            return ScsiSuccess(DevExt, Srb);
        }
        if (Srb->Function == SRB_FUNCTION_ABORT_COMMAND) {
            return NvmeAbortRequest(DevExt, Srb);
        }
        if (Srb->Function == SRB_FUNCTION_FLUSH_QUEUE) {
            NvmeFlushHeldLun(DevExt, Srb);
            return ScsiSuccess(DevExt, Srb);
        }
        if (Srb->Function != SRB_FUNCTION_SHUTDOWN &&
            (DevExt->HpGraceUsec || (!DevExt->HpRecovering && DevExt->HpHead != NULL) ||
             (!DevExt->HpRecovering && (DevExt->HpSerialize || DevExt->HpDraining) &&
              DevExt->HpIssued != NULL))) {
            if (Srb->SrbExtension == NULL || !NvmeCanQueueSrb(Srb)) {
                return ScsiBusy(DevExt, Srb);
            }
            if (DevExt->HpGraceUsec && !NvmeCanHoldRequest(DevExt, Srb)) {
                return ScsiBusy(DevExt, Srb);
            }
            NvmeHoldRequest(DevExt, Srb);
            return TRUE;
        }
    }
    if (DevExt->HpRecovering && DevExt->HpRetireStatus == SRB_STATUS_BUS_RESET &&
        Srb->PathId == 0 && Srb->TargetId < NVMEWIN_TARGETS &&
        Srb->Function != SRB_FUNCTION_SHUTDOWN) {
        if (Srb->SrbExtension == NULL || !NvmeCanQueueSrb(Srb) ||
            !NvmeCanHoldRequest(DevExt, Srb)) return ScsiBusy(DevExt, Srb);
        NvmeHoldRequest(DevExt, Srb);
        return TRUE;
    }
#ifdef NVMEWIN_W9X
    // A port request offered while a split parent owns the queue must not
    // overtake its last slice (in particular a flush in serial bounce mode).
    if (DevExt->SplitActiveSrb != NULL && NvmeCanQueueSrb(Srb))
        return ScsiBusy(DevExt, Srb);
#endif
    return NvmeDispatchSrb(DeviceExtension, Srb, TRUE);
}

static BOOLEAN NvmeDispatchSrb(IN PVOID DeviceExtension, IN PSCSI_REQUEST_BLOCK Srb, IN BOOLEAN Poll)
{
    PHW_DEVICE_EXTENSION DevExt = (PHW_DEVICE_EXTENSION)DeviceExtension;
    BOOLEAN driverIoctl = FALSE;
    BOOLEAN result;

    if (Srb->SrbExtension != NULL) {
        ((PNVME_SRB_EXTENSION)Srb->SrbExtension)->PrpListPage = 0xFF;
        ((PNVME_SRB_EXTENSION)Srb->SrbExtension)->MetaPage = 0xFF;
        ((PNVME_SRB_EXTENSION)Srb->SrbExtension)->Bounced = 0;
    }

    // "NVMEWIN" IOCTLs (info, power down/up) do not wake the controller up
    if (Srb->Function == SRB_FUNCTION_IO_CONTROL && Srb->DataBuffer != NULL &&
        Srb->DataTransferLength >= sizeof(SRB_IO_CONTROL) &&
        NvmeIsOwnSignature(((PSRB_IO_CONTROL)Srb->DataBuffer)->Signature)) {
        driverIoctl = TRUE;
    }

    // System shutdown: shutdown notification, so the controller saves its
    // cache and tables before the power goes (an unsafe shutdown otherwise).
    // A request after it sets the controller up again.
    if (Srb->Function == SRB_FUNCTION_SHUTDOWN) {
        BOOLEAN available = (BOOLEAN)(DevExt->InitComplete && !DevExt->Stopped);
        if (available) {
#ifdef NVMEWIN_DBG
            ScsiDebugPrint(0, "RDC NVMe driver for Windows: SRB_FUNCTION_SHUTDOWN - shutdown notification\n");
#endif
            NvmePowerDown(DevExt);
        } else {
            NvmeFailHeldRequests(DevExt, SRB_STATUS_BUS_RESET);
        }
        Srb->SrbStatus = SRB_STATUS_SUCCESS;
        NvmeCompleteSrb(DevExt, Srb);
        NvmeNextRequest(DevExt);
        return TRUE;
    }

    // Shut down (power down), or the controller lost its state (sleep state,
    // BIOS, another driver): set it up again first
    if (DevExt->Replaced || DevExt->HpOffline) return ScsiError(DevExt, Srb, SRB_STATUS_NO_DEVICE);
    if (!DevExt->HpDrainActive && !driverIoctl && Srb->PathId == 0 && Srb->TargetId < NVMEWIN_TARGETS) {
        if (!NvmeCheckState(DevExt)) {
            if (DevExt->HpGraceUsec) {
                if (Srb->SrbExtension == NULL || !NvmeCanQueueSrb(Srb)) return ScsiBusy(DevExt, Srb);
                if (NvmeCanHoldRequest(DevExt, Srb)) {
                    NvmeHoldRequest(DevExt, Srb);
                    return TRUE;
                }
                return ScsiBusy(DevExt, Srb);
            }
            Srb->SrbStatus = DevExt->HotPlug ? SRB_STATUS_SELECTION_TIMEOUT : SRB_STATUS_ERROR;
            NvmeCompleteSrb(DevExt, Srb);
            NvmeNextRequest(DevExt);
            return TRUE;
        }
    }

    if (Poll && DevExt->PollMode) DevExt->HpPolling = Srb;
    result = NvmeStartIo(DeviceExtension, Srb, driverIoctl);
    if (!result) {
        NvmeCompleteSrb(DevExt, Srb);
        NvmeNextRequest(DevExt);
        return TRUE;
    }

    // Fast Polling: wait here for the completion
    if (Poll && DevExt->HpPolling == Srb) {
        if (Srb->SrbExtension != NULL &&
            ((PNVME_SRB_EXTENSION)Srb->SrbExtension)->HpIssuedLink != NULL) {
            NvmePollSrb(DevExt, Srb);
        } else {
            DevExt->HpPolling = NULL;
        }
    }
    return result;
}

static BOOLEAN NvmeStartIo(IN PVOID DeviceExtension, IN PSCSI_REQUEST_BLOCK Srb, IN BOOLEAN DriverIoctl)
{
    PHW_DEVICE_EXTENSION DevExt = (PHW_DEVICE_EXTENSION)DeviceExtension;

#ifdef NVMEWIN_DBG_EXTRA
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwStartIo called - Function=%02X Path=%d Target=%d Lun=%d\n",
                   Srb->Function, Srb->PathId, Srb->TargetId, Srb->Lun);
#endif

#if 1
    // Poll completion queues as a backup in case interrupts are delayed
    // This helps performance on busy systems
    if (DevExt->InitComplete && !DevExt->Stopped && DevExt->CurrentQueueDepth > 0 && !DevExt->HpDrainActive) {
        NvmeProcessAdminCompletion(DevExt);
        NvmeProcessIoCompletion(DevExt);
    }
#endif

    // Namespace n is target n / 8, LUN n % 8. A controller without
    // namespaces presents no logical unit at all.
    // A namespace gone at run time (HOTPLUG=1) keeps its LUN without a
    // namespace: no logical unit there any more
    if (Srb->PathId != 0 || Srb->TargetId >= NVMEWIN_TARGETS || Srb->Lun >= NVMEWIN_LUNS_PER_TARGET ||
        NVME_LUN_INDEX(Srb) >= DevExt->LunCount || DevExt->Luns[NVME_LUN_INDEX(Srb)].NamespaceId == 0) {
        if (Srb->Function == SRB_FUNCTION_EXECUTE_SCSI || Srb->Function == SRB_FUNCTION_IO_CONTROL) {
            ULONG first = (ULONG)Srb->TargetId * NVMEWIN_LUNS_PER_TARGET;
            Srb->SrbStatus = (UCHAR)((Srb->PathId == 0 && Srb->TargetId < NVMEWIN_TARGETS && DevExt->LunCount > first) ?
                                     SRB_STATUS_INVALID_LUN : SRB_STATUS_SELECTION_TIMEOUT);
        } else {
            Srb->SrbStatus = SRB_STATUS_SUCCESS;    // flush/shutdown/reset: nothing there
        }
        NvmeCompleteSrb(DevExt, Srb);
        NvmeNextRequest(DevExt);
        return TRUE;
    }

    // Driver-private control requests are synchronous and can themselves
    // reinitialize the adapter. Keep them off the list that reset retires.
    if (!DriverIoctl && Srb->SrbExtension != NULL) {
        NvmeTrackIssued(DevExt, Srb);
    }

    // Sense kept for REQUEST SENSE belongs to the request before only
    if (Srb->Function == SRB_FUNCTION_EXECUTE_SCSI && Srb->Cdb[0] != SCSIOP_REQUEST_SENSE) {
        DevExt->Luns[NVME_LUN_INDEX(Srb)].SensePending = FALSE;
    }

    // Process the SRB based on its function
    switch (Srb->Function) {
        case SRB_FUNCTION_EXECUTE_SCSI:
#ifdef NVMEWIN_DBG_EXTRA
            ScsiDebugPrint(0, "RDC NVMe driver for Windows: processing op=%02X\n", Srb->Cdb[0]);

            // Log tagged queuing usage
            if (Srb->SrbFlags & SRB_FLAGS_QUEUE_ACTION_ENABLE) {
                const char* queueType = "Unknown";
                switch (Srb->QueueAction) {
                    case SRB_SIMPLE_TAG_REQUEST: queueType = "SIMPLE"; break;
                    case SRB_HEAD_OF_QUEUE_TAG_REQUEST: queueType = "HEAD_OF_QUEUE"; break;
                    case SRB_ORDERED_QUEUE_TAG_REQUEST: queueType = "ORDERED"; break;
                }
                ScsiDebugPrint(0, "RDC NVMe driver for Windows: Tagged queuing enabled - QueueAction=%s (0x%02X) Tag:%02X\n",
                               queueType, Srb->QueueAction, Srb->QueueTag);
            }
#endif
            // Process SCSI CDB
            switch (Srb->Cdb[0]) {
                case SCSIOP_READ6:
                case SCSIOP_READ:
                case SCSIOP_READ12:
                case SCSIOP_READ16:
                case SCSIOP_WRITE6:
                case SCSIOP_WRITE:
                case SCSIOP_WRITE12:
                case SCSIOP_WRITE16:
                    return ScsiHandleReadWrite(DevExt, Srb);
                    
                case SCSIOP_TEST_UNIT_READY:
                    if (DevExt->InitComplete)
                        Srb->SrbStatus = SRB_STATUS_SUCCESS;
                    else
                        Srb->SrbStatus = SRB_STATUS_BUSY;
                    break;

                case SCSIOP_VERIFY6:
                    Srb->SrbStatus = SRB_STATUS_SUCCESS;
                    break;

                case SCSIOP_VERIFY:
                case SCSIOP_VERIFY12:
                case SCSIOP_VERIFY16:
                    return ScsiHandleVerify(DevExt, Srb);

                case SCSIOP_UNMAP:
                    return ScsiHandleUnmap(DevExt, Srb);

                case SCSIOP_REQUEST_SENSE:
                    return ScsiHandleRequestSense(DevExt, Srb);

                case SCSIOP_MODE_SELECT:
                case SCSIOP_MODE_SELECT10:
                    return ScsiHandleModeSelect(DevExt, Srb);

                case SCSIOP_REPORT_LUNS:
                    return ScsiHandleReportLuns(DevExt, Srb);
                    
                case SCSIOP_INQUIRY:
                    return ScsiHandleInquiry(DevExt, Srb);

                case SCSIOP_READ_CAPACITY:
                    return ScsiHandleReadCapacity(DevExt, Srb);

                case SCSIOP_READ_CAPACITY16:
                    return ScsiHandleReadCapacity16(DevExt, Srb);

                case SCSIOP_LOG_SENSE:
                    return ScsiHandleLogSense(DevExt, Srb);

                case SCSIOP_MODE_SENSE:
                case SCSIOP_MODE_SENSE10:
                    return ScsiHandleModeSense(DevExt, Srb);
                    
                case SCSIOP_START_STOP_UNIT:
                    return ScsiHandleStartStop(DevExt, Srb);
                    
                case SCSIOP_SYNCHRONIZE_CACHE:
                case SCSIOP_SYNCHRONIZE_CACHE16:
                    return ScsiHandleFlush(DevExt, Srb);

                case SCSIOP_ATA_PASSTHROUGH16:
                case SCSIOP_ATA_PASSTHROUGH12:
                    // SAT (SCSI/ATA Translation) ATA PASS-THROUGH commands
                    return ScsiHandleSatPassthrough(DevExt, Srb);

                case SCSIOP_READ_DEFECT_DATA10:
                    return ScsiHandleReadDefectData10(DevExt, Srb);

                default:
#ifdef NVMEWIN_DBG
                    ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwStartIo - unimplemented SCSI opcode 0x%02X\n", Srb->Cdb[0]);
#endif
                    Srb->SrbStatus = SRB_STATUS_INVALID_REQUEST;
                    break;
            }
            break;

        case SRB_FUNCTION_FLUSH:
#ifdef NVMEWIN_DBG
            ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwStartIo SRB_FUNCTION_FLUSH\n");
#endif
            return ScsiHandleFlush(DevExt, Srb);

        case SRB_FUNCTION_FLUSH_QUEUE:
            // No internal queue to flush - requests go directly to hardware
            Srb->SrbStatus = SRB_STATUS_SUCCESS;
            break;

        case SRB_FUNCTION_SHUTDOWN:
#ifdef NVMEWIN_DBG
            ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwStartIo - SRB_FUNCTION_SHUTDOWN - flushing cache\n");
#endif
            // Flush all cached writes before shutdown
            return ScsiHandleFlush(DevExt, Srb);

        case SRB_FUNCTION_ABORT_COMMAND:
#ifdef NVMEWIN_DBG
            ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwStartIo SRB_FUNCTION_ABORT_COMMAND\n");
#endif
            Srb->SrbStatus = SRB_STATUS_SUCCESS;
            break;

        case SRB_FUNCTION_RESET_DEVICE:
#ifdef NVMEWIN_DBG
            ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwStartIo SRB_FUNCTION_RESET_DEVICE\n");
#endif
            Srb->SrbStatus = SRB_STATUS_SUCCESS;
            break;

        case SRB_FUNCTION_IO_CONTROL:
#ifdef NVMEWIN_DBG
            ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwStartIo - SRB_FUNCTION_IO_CONTROL\n");
#endif
            if (Srb->DataBuffer != NULL && Srb->DataTransferLength >= sizeof(SRB_IO_CONTROL)) {
                PSRB_IO_CONTROL srbControl = (PSRB_IO_CONTROL)Srb->DataBuffer;
                if (NvmeIsOwnSignature(srbControl->Signature)) {
                    if (HandleIO_NVMEWIN(DevExt, Srb)) {
                        if (Srb->SrbStatus != SRB_STATUS_PENDING) {
                            Srb->SrbStatus = SRB_STATUS_SUCCESS;
                        }
                    } else {
                        Srb->SrbStatus = SRB_STATUS_INVALID_REQUEST;        
                    }
                } else if (memcmp(srbControl->Signature, "NvmeMini", 8) == 0) {
                    if (HandleIO_NvmeMini(DevExt, Srb)) {
                        if (Srb->SrbStatus != SRB_STATUS_PENDING) {
                            Srb->SrbStatus = SRB_STATUS_SUCCESS;
                        }
                    } else {
                        Srb->SrbStatus = SRB_STATUS_INVALID_REQUEST;        
                    }
                } else if (memcmp(srbControl->Signature, "SCSIDISK", 8) == 0) {
                    if (HandleIO_SCSIDISK(DevExt, Srb)) {
                        // If HandleIO_SCSIDISK returns TRUE, it may have set the status
                        // to PENDING for async operations.
                        if (Srb->SrbStatus != SRB_STATUS_PENDING) {
                            Srb->SrbStatus = SRB_STATUS_SUCCESS;
                        }
                    } else {
                        Srb->SrbStatus = SRB_STATUS_INVALID_REQUEST;        
                    }
                } else {
                    Srb->SrbStatus = SRB_STATUS_INVALID_REQUEST;    
                }
            } else {
#ifdef NVMEWIN_DBG
                ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwStartIo - SRB_FUNCTION_IO_CONTROL invalid transfer length - DataTransferLength=%u\n",
                            Srb->DataTransferLength);
#endif
                Srb->SrbStatus = SRB_STATUS_INVALID_REQUEST;
                return FALSE;
            }
            break;

        default:
#ifdef NVMEWIN_DBG
            ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwStartIo - unimplemented SRB function 0x%02X\n", Srb->Function);
#endif
            Srb->SrbStatus = SRB_STATUS_INVALID_REQUEST;
            break;
    }

    // Complete the request if not pending
    if (Srb->SrbStatus != SRB_STATUS_PENDING) {
        NvmeCompleteSrb(DevExt, Srb);
        NvmeNextRequest(DevExt);
    }

    return TRUE;
}

static VOID NvmeTimer(IN PVOID DeviceExtension);

//
// Keep queue memory and request buffers intact until the old DMA is stopped.
VOID NvmeControllerGone(IN PHW_DEVICE_EXTENSION DevExt)
{
    NvmeBeginRecovery(DevExt);
}

VOID NvmeBeginRecovery(IN PHW_DEVICE_EXTENSION DevExt)
{
    if (DevExt->DumpMode) {
        NvmeResetForPort(DevExt);
        return;
    }
    if (DevExt->HpRecovering || DevExt->Replaced || DevExt->HpPortStopped) return;
    DevExt->Stopped = TRUE;
#if !defined(NVMEWIN_W9X)
    NvmeMsiResync(DevExt);
#endif
    DevExt->HpDmaStopped = FALSE;
    DevExt->HpRecovering = TRUE;
    DevExt->HpCacheWaiting = FALSE;
    DevExt->HpRetireStatus = SRB_STATUS_SELECTION_TIMEOUT;
    DevExt->HpRecoveryUsec = 0;
#ifdef NVMEWIN_W9X
    DevExt->HpPciWriteRefused = FALSE;
#endif
    DevExt->HpGraceUsec = DevExt->HotPlug && !DevExt->HpOffline ? NVMEWIN_HOTPLUG_GRACE_USEC : 0;
    NvmeRequestTimer(DevExt, NVMEWIN_WATCHDOG_USEC);
}

static BOOLEAN NvmeTryRecovery(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Budget, IN BOOLEAN Final)
{
    BOOLEAN ready;

    DevExt->HpSettingUp = TRUE;
    DevExt->HpSetupFailed = FALSE;
    DevExt->HpSetupYield = FALSE;
    DevExt->HpSetupUsec = Budget;
    DevExt->HpSetupFinal = Final;
    ready = NvmeReinitialize(DevExt);
    DevExt->HpSettingUp = FALSE;
    DevExt->HpSetupFinal = FALSE;
    return ready;
}

static VOID NvmeReplayIssued(IN PHW_DEVICE_EXTENSION DevExt)
{
    PSCSI_REQUEST_BLOCK srb;
    ULONG now = DevExt->HpTimerMs;

    // The issued list is newest first. Prepending eligible entries puts
    // them in original submission order, ahead of anything held at the drop.
    while ((srb = DevExt->HpIssued) != NULL) {
        PNVME_SRB_EXTENSION ext = (PNVME_SRB_EXTENSION)srb->SrbExtension;
        BOOLEAN write = (BOOLEAN)(ext->HpOpcode == NVME_CMD_WRITE);
#ifdef NVMEWIN_W9X
        NvmeRetireSplit9x(DevExt, srb);
        ext->HpRetired = TRUE;
        if (ext->SplitFirstError != NVME_SC_SUCCESS) {
            NvmeSetSenseFromStatus(DevExt, srb, ext->SplitFirstError);
            NvmeCompleteSrb(DevExt, srb);
            continue;
        }
#endif
        if ((write || ext->HpOpcode == NVME_CMD_READ || ext->HpOpcode == NVME_CMD_FLUSH) &&
            ext->HpAbort == NULL && !ext->HpSuperseded &&
            NvmeSrbTimeLeft(srb, now) > NVMEWIN_WATCHDOG_USEC / 1000 &&
            NVME_LUN_INDEX(srb) < DevExt->LunCount &&
            DevExt->Luns[NVME_LUN_INDEX(srb)].NamespaceId != 0) {
            ext->HpReplayWrite = write;
            NvmeUnlinkIssued(DevExt, srb);
            NvmePushHeldRequest(DevExt, srb);
        } else {
            ext->HpMutates = FALSE;
            srb->SrbStatus = SRB_STATUS_ABORTED;
            NvmeCompleteSrb(DevExt, srb);
        }
    }
}

BOOLEAN NvmeRestorePciDecode(IN PHW_DEVICE_EXTENSION DevExt)
{
    ULONG bar0, bar1 = 0;
    USHORT command;
    BOOLEAN wide;

    if (!NVME_RECOVERY_PCI(DevExt)) return TRUE;
    if (!NvmePciIdentityMatches(DevExt)) return FALSE;
    if (DevExt->HpPciBar0 == 0 || DevExt->HpPciBar0 == 0xFFFFFFFF) return TRUE;
    bar0 = ReadPciConfigDword(DevExt, PCI_BASE_ADDRESS_0);
    wide = (BOOLEAN)((DevExt->HpPciBar0 & 0x6) == 0x4);
    if (wide) bar1 = ReadPciConfigDword(DevExt, PCI_BASE_ADDRESS_1);
    command = ReadPciConfigWord(DevExt, PCI_COMMAND_OFFSET);
    if (command == 0xFFFF) return FALSE;
    if (bar0 != DevExt->HpPciBar0 || bar1 != DevExt->HpPciBar1) {
        // Restore a reset BAR only. A relocated resource needs a new mapping
        // from the port. Keep decode and DMA off while moving the BAR pair.
        if (NvmePciBarRelocated(DevExt, bar0, bar1)) return FALSE;
        command = (USHORT)((command & ~(PCI_ENABLE_MEMORY_SPACE | PCI_ENABLE_BUS_MASTER)) |
                           PCI_INTERRUPT_DISABLE);
        WritePciConfigWord(DevExt, PCI_COMMAND_OFFSET, command);
#ifdef NVMEWIN_W9X
        if (!NvmePciCommandMatches(command, ReadPciConfigWord(DevExt, PCI_COMMAND_OFFSET))) return FALSE;
#else
        if (ReadPciConfigWord(DevExt, PCI_COMMAND_OFFSET) != command) return FALSE;
#endif
        WritePciConfigDword(DevExt, PCI_BASE_ADDRESS_0, DevExt->HpPciBar0);
        if (wide) WritePciConfigDword(DevExt, PCI_BASE_ADDRESS_1, DevExt->HpPciBar1);
        if (ReadPciConfigDword(DevExt, PCI_BASE_ADDRESS_0) != DevExt->HpPciBar0 ||
            (wide && ReadPciConfigDword(DevExt, PCI_BASE_ADDRESS_1) != DevExt->HpPciBar1)) return FALSE;
    }
#ifdef NVMEWIN_W9X
    if (DevExt->PollMode && !(command & PCI_INTERRUPT_DISABLE)) {
        command |= PCI_INTERRUPT_DISABLE;
        WritePciConfigWord(DevExt, PCI_COMMAND_OFFSET, command);
        // INTMS keeps polling quiet even if bit 10 cannot be set.
        if (!NvmePciCommandMatches(command, ReadPciConfigWord(DevExt, PCI_COMMAND_OFFSET))) return FALSE;
    }
#endif
    if (!(command & PCI_ENABLE_MEMORY_SPACE)) {
        WritePciConfigWord(DevExt, PCI_COMMAND_OFFSET, (USHORT)(command | PCI_ENABLE_MEMORY_SPACE));
        command = ReadPciConfigWord(DevExt, PCI_COMMAND_OFFSET);
    }
    return (BOOLEAN)(command != 0xFFFF && (command & PCI_ENABLE_MEMORY_SPACE));
}

static BOOLEAN NvmeFunctionAbsent(IN PHW_DEVICE_EXTENSION DevExt)
{
    ULONG sample;
    if (!NVME_RECOVERY_PCI(DevExt)) return FALSE;
    for (sample = 0; sample < 2; sample++) {
        if (ReadPciConfigDword(DevExt, PCI_VENDOR_ID_OFFSET) != 0xFFFFFFFF ||
            NvmeReadReg32(DevExt, NVME_REG_CSTS) != 0xFFFFFFFF) return FALSE;
    }
    return TRUE;
}

static VOID NvmeTakeOffline(IN PHW_DEVICE_EXTENSION DevExt, IN UCHAR Status)
{
    if (!DevExt->HpOffline) {
        DevExt->HpRetryDelayUsec = NVMEWIN_HOTPLUG_USEC;
    } else if (DevExt->HpRetryDelayUsec < NVMEWIN_HOTPLUG_RETRY_MAX_USEC) {
        DevExt->HpRetryDelayUsec *= 2;
    }
    DevExt->HpRetryLeftUsec = DevExt->HpRetryDelayUsec;
    DevExt->HpOffline = TRUE;
    DevExt->Stopped = TRUE;
    DevExt->InitComplete = FALSE;
    DevExt->HpRecovering = FALSE;
    DevExt->HpCacheWaiting = FALSE;
    NvmeDiscardSetup(DevExt);
    DevExt->HpGraceUsec = 0;
    NvmeFailIssuedRequests(DevExt, Status);
    NvmeFailHeldRequests(DevExt, Status);
}

static VOID NvmeRetireUnreachable(IN PHW_DEVICE_EXTENSION DevExt, IN UCHAR Status)
{
    BOOLEAN absent = NvmeFunctionAbsent(DevExt);
    BOOLEAN fenced = (BOOLEAN)(!absent && NvmeFencePci(DevExt));
    ScsiDebugPrint(absent || fenced ? 1 : 0,
                   "RDC NVMe driver for Windows: adapter offline, PCI absent=%u DMA fence=%u\n",
                   absent, fenced);
#ifdef NVMEWIN_W9X
    // Split I/O uses uncached driver buffers. Retire the SRB even if DMA
    // cannot be fenced. Queue memory and its pages stay owned by the
    // adapter until reinitialization confirms controller disable.
    if (absent || fenced) DevExt->HpDmaStopped = TRUE;
#endif
    // Port reset/expiry retires the old SRBs. If disable and PCI fencing
    // are both unavailable (e.g. RST remap), late DMA is unprovable.
    // A later setup must confirm controller disable before reusing rings.
    NvmeTakeOffline(DevExt, absent && Status != SRB_STATUS_BUS_RESET ? SRB_STATUS_NO_DEVICE : Status);
}

static VOID NvmeRecoverDrop(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG TimerUsec)
{
    ULONG budget = NVMEWIN_HOTPLUG_TICK_STALL_USEC;
    BOOLEAN final, ready;

    // Drop detection can leave an older idle timer armed. Its full delay
    // may predate the drop. Count at most one watchdog interval for it.
    if (DevExt->HpRecoveryUsec == 0 && TimerUsec > NVMEWIN_WATCHDOG_USEC) {
        TimerUsec = NVMEWIN_WATCHDOG_USEC;
    }
    DevExt->HpRecoveryUsec += TimerUsec;
    final = (BOOLEAN)(DevExt->HpRecoveryUsec >= NVMEWIN_HOTPLUG_GRACE_USEC);
    if (DevExt->HpAdminPending) budget = NVMEWIN_HOTPLUG_ADMIN_STALL_USEC;
    if (DevExt->HpGraceUsec) {
        DevExt->HpGraceUsec = final ? 0 : NVMEWIN_HOTPLUG_GRACE_USEC - DevExt->HpRecoveryUsec;
        if (!final && DevExt->HpGraceUsec < budget) budget = DevExt->HpGraceUsec;
    }
    if (!NvmeRestorePciDecode(DevExt) || NvmeReadReg32(DevExt, NVME_REG_CSTS) == 0xFFFFFFFF) {
        NvmeDiscardSetup(DevExt);
        DevExt->HpCacheWaiting = FALSE;
        if (final) {
            NvmeRetireUnreachable(DevExt, DevExt->HpRetireStatus);
            NvmeNextRequest(DevExt);
        }
        return;
    }
    DevExt->HpTimerSetup = TRUE;
    ready = NvmeTryRecovery(DevExt, budget, final);
    DevExt->HpTimerSetup = FALSE;
    DevExt->HpRecoveryUsec += budget - DevExt->HpSetupUsec;
    if (ready) {
        if (DevExt->HpGraceUsec && DevExt->HpRecoveryUsec < NVMEWIN_HOTPLUG_GRACE_USEC) {
            NvmeReplayIssued(DevExt);
        } else {
            NvmeFailIssuedRequests(DevExt, SRB_STATUS_BUS_RESET);
            if (DevExt->HpRetireStatus != SRB_STATUS_BUS_RESET) {
                NvmeFailHeldRequests(DevExt, SRB_STATUS_BUS_RESET);
            }
        }
        DevExt->HpGraceUsec = 0;
#if (_WIN32_WINNT >= 0x500)
        {
            ULONG l;
            for (l = 0; l < DevExt->PrevLunCount; l++) {
                if (DevExt->PrevLuns[l].NamespaceId == 0 && DevExt->Luns[l].NamespaceId != 0) {
                    ScsiPortNotification(BusChangeDetected, DevExt, 0);
                    break;
                }
            }
        }
#endif
        if (DevExt->HpHead == NULL && DevExt->HpIssued == NULL) NvmeNextRequest(DevExt);
    } else if (DevExt->Replaced || (final && (!DevExt->HpCacheWaiting
#ifdef NVMEWIN_W9X
               || DevExt->SplitActiveSrb != NULL
#endif
               ))) {
        UCHAR status = DevExt->Replaced || DevExt->HpOffline ? SRB_STATUS_NO_DEVICE : DevExt->HpRetireStatus;
        if (DevExt->HpDmaStopped) {
            // Stop the partial admin setup too. If that failed, fence PCI.
            DevExt->HpSettingUp = TRUE;
            if (NvmeSanitizeController(DevExt)) NvmeTakeOffline(DevExt, status);
            else NvmeRetireUnreachable(DevExt, status);
            DevExt->HpSettingUp = FALSE;
        } else {
            NvmeRetireUnreachable(DevExt, status);
        }
        NvmeNextRequest(DevExt);
    }
}

static BOOLEAN NvmeResetForPort(IN PHW_DEVICE_EXTENSION DevExt)
{
    BOOLEAN ready = FALSE, linkLost;

    if (DevExt->HpPortStopped || DevExt->Replaced || DevExt->HpOffline) return FALSE;
    if (!DevExt->HpRecovering) {
        if (!DevExt->DumpMode) NvmeBeginRecovery(DevExt);
        linkLost = (BOOLEAN)(!NvmeRestorePciDecode(DevExt) ||
                             NvmeReadReg32(DevExt, NVME_REG_CSTS) == 0xFFFFFFFF);
        if (linkLost) {
            NvmeRetireUnreachable(DevExt, DevExt->DumpMode ?
                                 SRB_STATUS_SELECTION_TIMEOUT : SRB_STATUS_BUS_RESET);
            if (!DevExt->DumpMode) NvmeArmHotPlug(DevExt);
            return FALSE;
        }
        DevExt->HpGraceUsec = 0;
        DevExt->HpRetireStatus = SRB_STATUS_BUS_RESET;
        ready = NvmeTryRecovery(DevExt, NVMEWIN_HOTPLUG_SETUP_USEC, DevExt->DumpMode);
        DevExt->HpRecoveryUsec += NVMEWIN_HOTPLUG_SETUP_USEC - DevExt->HpSetupUsec;
        if (DevExt->DumpMode && !ready && !DevExt->HpDmaStopped) {
            NvmeRetireUnreachable(DevExt, SRB_STATUS_BUS_RESET);
        }
    }
    // During an existing recovery do not interrupt SHN or poll a setup
    // command at DIRQL for another 50 ms. Acknowledge only after old DMA
    // stopped. StartIo holds port retries until identity and setup finish.
    if (!ready && !DevExt->HpDmaStopped) return FALSE;
    NvmeFailIssuedRequests(DevExt, SRB_STATUS_BUS_RESET);
    NvmeFailHeldRequests(DevExt, SRB_STATUS_BUS_RESET);
    DevExt->HpGraceUsec = 0;
    DevExt->HpRetireStatus = SRB_STATUS_BUS_RESET;
    if (!DevExt->DumpMode) NvmeArmHotPlug(DevExt);
    return (BOOLEAN)(ready || (!DevExt->DumpMode && !DevExt->Replaced));
}

#ifdef NVMEWIN_W9X
static BOOLEAN NvmeAerLogNeedsTimer9x(IN PHW_DEVICE_EXTENSION DevExt)
{
    return (BOOLEAN)(DevExt->AerLogPending ||
                     (DevExt->AerLogInFlight && DevExt->AerLogTicks < NVMEWIN_AER_LOG_TICKS));
}

static enum NvmeTimerPeriod NvmeTimerPeriod9x(IN PHW_DEVICE_EXTENSION DevExt)
{
    // A standing AER needs service only once its completion posts an event;
    // with interrupts masked (Fast Polling) only the periodic check finds it.
    return NvmeChooseTimer9x(DevExt->HpNamespaces || (DevExt->PollMode && DevExt->HotPlug),
                            DevExt->CurrentQueueDepth,
                            DevExt->HpIssued != NULL || DevExt->HpHead != NULL,
                            DevExt->HpAdminPending || NvmeAerLogNeedsTimer9x(DevExt),
                            DevExt->HpRecovering || DevExt->HpOffline || DevExt->HpDraining ||
                            DevExt->HpDrainActive || DevExt->PollDrainTicks != 0);
}

static ULONG NvmeRecoveryLeadMs9x(IN PHW_DEVICE_EXTENSION DevExt)
{
    return (DevExt->HotPlug ? NVMEWIN_HOTPLUG_GRACE_USEC + 2 * NVMEWIN_WATCHDOG_USEC : 0) / 1000;
}

static ULONG NvmeSrbRecoveryLeadMs9x(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb)
{
    ULONG lead = NvmeRecoveryLeadMs9x(DevExt);
    ULONG timeout = Srb->TimeOutValue ? Srb->TimeOutValue : 10;

    // Round the minimum up to seconds to avoid overflowing a large SRB timeout.
    return timeout >= (2 * lead + 999) / 1000 ? lead : 0;
}

static BOOLEAN NvmeIssuedTimedOut9x(IN PHW_DEVICE_EXTENSION DevExt)
{
    PSCSI_REQUEST_BLOCK srb;

    for (srb = DevExt->HpIssued; srb != NULL; srb = ((PNVME_SRB_EXTENSION)srb->SrbExtension)->HpNext) {
        PNVME_SRB_EXTENSION ext = (PNVME_SRB_EXTENSION)srb->SrbExtension;
        // An already replayed request has had its recovery window.
        if (NvmeCanQueueSrb(srb) &&
            NvmeSrbTimeLeft(srb, DevExt->HpTimerMs) <=
            (ext->HpRetired ? 0 : NvmeSrbRecoveryLeadMs9x(DevExt, srb))) return TRUE;
    }
    return FALSE;
}
#endif

#ifdef NVMEWIN_W9X
static VOID NvmeHotPlugCheck(IN PHW_DEVICE_EXTENSION DevExt, IN BOOLEAN Polled)
#else
static VOID NvmeHotPlugCheck(IN PHW_DEVICE_EXTENSION DevExt)
#endif
{
    // Events, and I/O left over when the driver went to Fast Polling:
    // without an interrupt their completion is found here
#ifdef NVMEWIN_W9X
    if (DevExt->PollMode && !Polled) {
#else
    if (DevExt->PollMode) {
#endif
        NvmeProcessAdminCompletion(DevExt);
        NvmeProcessIoCompletion(DevExt);
    }
#ifdef NVMEWIN_W9X
    if (NvmeAerLogNeedsTimer9x(DevExt)) {
#else
    if (DevExt->AerLogPending || DevExt->AerLogInFlight) {
#endif
        NvmeAerReadLog(DevExt);
    }
    if (DevExt->HpGraceUsec || DevExt->HpHead != NULL || DevExt->HpDraining) return;
#ifdef NVMEWIN_W9X
    // 9x: a namespace notice is acted on only at HOTPLUG=1, where the timer
    // may wait for the namespace list (up to 100 ms); at the default level
    // the timer waits for nothing
    if (DevExt->NsChangePending && DevExt->HpNamespaces) {
#else
    if (DevExt->NsChangePending) {
#endif
        DevExt->NsChangePending = FALSE;
        if (NvmeHotPlugNamespaces(DevExt)) {
#if (_WIN32_WINNT >= 0x500)
            ScsiPortNotification(BusChangeDetected, DevExt, 0);
#endif
        }
    }
    if (DevExt->HpIssued != NULL || !DevExt->HpNamespaces || ++DevExt->HpTicks < NVMEWIN_HOTPLUG_NS_TICKS) {
        return;
    }
    DevExt->HpTicks = 0;
    if (NvmeHotPlugNamespaces(DevExt)) {
#if (_WIN32_WINNT >= 0x500)
        ScsiPortNotification(BusChangeDetected, DevExt, 0);
#endif
    }
}

//
// NvmeTimer - While commands are outstanding, check the completion queues
// every 100 ms (the watchdog). Completions found here were not reported by
// an interrupt; when that keeps happening the interrupt is not delivered
// (wrong routing, MSI-only device, text-mode setup) and the driver continues
// with Fast Polling. Once a second (unless HOTPLUG=0) the controller is
// checked, and with HOTPLUG=1 its namespaces.
//
static VOID NvmeTimer(IN PVOID DeviceExtension)
{
    PHW_DEVICE_EXTENSION DevExt = (PHW_DEVICE_EXTENSION)DeviceExtension;
    BOOLEAN found, pending = FALSE, leftover = FALSE;
    ULONG elapsed = DevExt->TimerUsec;
    ULONG csts;
#ifdef NVMEWIN_W9X
    BOOLEAN polled = FALSE;
#endif

    DevExt->TimerArmed = FALSE;
    DevExt->HpTimerMs += elapsed / 1000;
    if (DevExt->HpPortStopped) return;
    if (DevExt->HpRecovering) {
        NvmeRecoverDrop(DevExt, elapsed);
        NvmeArmHotPlug(DevExt);
        return;
    }
    if (DevExt->HpOffline) {
        if (!DevExt->Replaced) {
            if (elapsed >= DevExt->HpRetryLeftUsec) NvmeBeginRecovery(DevExt);
            else DevExt->HpRetryLeftUsec -= elapsed;
        }
        NvmeArmHotPlug(DevExt);
        return;
    }
#ifdef NVMEWIN_W9X
    // The last request may have completed since the watchdog was armed.
    if (NvmeTimerPeriod9x(DevExt) == NvmeTimerIdle) {
        DevExt->HpElapsed = 0;
        return;
    }
#endif
    if (!DevExt->InitComplete || DevExt->Stopped) {
        NvmeRunHeldRequest(DevExt, FALSE);
        NvmeArmHotPlug(DevExt);
        return;
    }
    if (DevExt->HotPlug) {
        csts = NvmeReadReg32(DevExt, NVME_REG_CSTS);
        if ((csts & (NVME_CSTS_RDY | NVME_CSTS_CFS)) != NVME_CSTS_RDY) {
            // A completion can re-enter StartIo. Publish recovery before
            // returning any SRB from the old queues to the port.
            NvmeBeginRecovery(DevExt);
            if (csts != 0xFFFFFFFF) {
#if !defined(NVMEWIN_W9X)
                NvmeMsiResync(DevExt);
#endif
                NvmeIntMask(DevExt, 0xFFFFFFFF);
                // Queue storage is host memory. Accept completions already
                // posted there before we invalidate the old queues.
                NvmeProcessAdminCompletion(DevExt);
                NvmeProcessIoCompletion(DevExt);
            }
            return;
        }
    }
    if (!DevExt->PollMode && !DevExt->Stopped) {
#if !defined(NVMEWIN_W9X)
        ULONG oldMode, lastEntries, entries;

#if (_WIN32_WINNT >= 0x500)
        // Retry an unconfirmed disarm.
        if (DevExt->Msi.Mode != MSIX_MODE_NONE && DevExt->Msi.Wanted == MSIX_MODE_NONE) {
            oldMode = DevExt->Msi.Mode;
            MsixToIntx(&DevExt->Msi);
            NvmeMsiModeChanged(DevExt, oldMode);
            NvmeIntxGate(DevExt);
            if (DevExt->Msi.NoLine && DevExt->Msi.Wanted == MSIX_MODE_NONE) NvmeEnterPollMode(DevExt);
        }
#endif
        if (DevExt->Msi.Mode != MSIX_MODE_NONE) {
            DevExt->MsiElapsed += elapsed;
            if (DevExt->MsiElapsed >= NVMEWIN_HOTPLUG_USEC) {
                DevExt->MsiElapsed = 0;
                if (NvmeMsiResync(DevExt) &&
                    (NvmeReadReg32(DevExt, NVME_REG_CSTS) & (NVME_CSTS_RDY | NVME_CSTS_CFS)) == NVME_CSTS_RDY) {
                    NvmeMsiEnable(DevExt);
                }
            }
        } else if (DevExt->Msi.Deferred && DevExt->Msi.Wanted != MSIX_MODE_NONE) {
            NvmeMsiEnable(DevExt);
            if (MsixDeferredExpired(&DevExt->Msi, elapsed)) {
#ifdef NVMEWIN_DBG
                ScsiDebugPrint(0, "NVMe MSI: no target CPU after 10 seconds; using %s\n",
                               DevExt->Msi.NoLine ? "Fast Polling" : "INTx");
#endif
                DevExt->MissedInterrupts = 0;
                if (DevExt->Msi.NoLine) NvmeEnterPollMode(DevExt);
            }
        }
#endif
        found = NvmeProcessAdminCompletion(DevExt);
        if (NvmeProcessIoCompletion(DevExt)) {
            found = TRUE;
        }
#if !defined(NVMEWIN_W9X)
        oldMode = DevExt->Msi.Mode;
        lastEntries = DevExt->MsiLastEntries;
        entries = DevExt->MsiEntries;
        found = MsixWatchdogMissed(oldMode, found, entries, &DevExt->MsiLastEntries);
        if (oldMode != MSIX_MODE_NONE && entries != lastEntries) DevExt->MissedInterrupts = 0;
        // Keep draining completions while the affinity retry is pending.
        if (DevExt->Msi.Deferred) found = FALSE;
#endif
        if (found && ++DevExt->MissedInterrupts >= NVMEWIN_MISSED_IRQ_LIMIT) {
#ifdef NVMEWIN_W9X
            DevExt->PollWhy = POLL_WHY_MISSED;
#else
            // MSI-X -> MSI -> INTx -> Fast Polling
            if (DevExt->Msi.Mode != MSIX_MODE_NONE) {
                oldMode = DevExt->Msi.Mode;
                MsixFallBack(&DevExt->Msi);
                NvmeMsiModeChanged(DevExt, oldMode);
                NvmeIntxGate(DevExt);
                if (DevExt->Msi.NoLine && DevExt->Msi.Wanted == MSIX_MODE_NONE) NvmeEnterPollMode(DevExt);
                DevExt->MissedInterrupts = 0;
                pending = (BOOLEAN)(DevExt->CurrentQueueDepth != 0);
            } else
#endif
            NvmeEnterPollMode(DevExt);
        } else {
            pending = (BOOLEAN)(DevExt->CurrentQueueDepth != 0);
        }
    }
    // Fast Polling with commands left over from before it (HwStartIo
    // otherwise polls each request to its end): completed here every
    // 100 ms, whatever the hot-plug level, while I/O is outstanding and for
    // NVMEWIN_POLL_DRAIN_TICKS after the switch (admin requests carrying an
    // SRB are not counted)
    if (DevExt->PollMode && !DevExt->Stopped &&
        (DevExt->CurrentQueueDepth != 0 || DevExt->PollDrainTicks != 0)) {
        NvmeProcessAdminCompletion(DevExt);
        NvmeProcessIoCompletion(DevExt);
#ifdef NVMEWIN_W9X
        polled = TRUE;
#endif
        if (DevExt->PollDrainTicks != 0) {
            DevExt->PollDrainTicks--;
        }
        leftover = (BOOLEAN)(DevExt->CurrentQueueDepth != 0 || DevExt->PollDrainTicks != 0);
    }
#ifdef NVMEWIN_W9X
    // CSTS can stay ready when a completion is lost. After the CQ sweep,
    // start recovery with enough time to replay before IOS times out the SRB.
    if (!DevExt->HpRecovering && NvmeIssuedTimedOut9x(DevExt)) {
        NvmeBeginRecovery(DevExt);
        return;
    }
#endif
    if (DevExt->HotPlug) {
        DevExt->HpElapsed += elapsed;
        if (DevExt->HpElapsed >= NVMEWIN_HOTPLUG_USEC) {
            DevExt->HpElapsed = 0;
#ifdef NVMEWIN_W9X
            // The polling watchdog already swept both queues in this tick.
            NvmeHotPlugCheck(DevExt, (BOOLEAN)(polled && !DevExt->HpNamespaces));
#else
            NvmeHotPlugCheck(DevExt);
#endif
        }
    }
    if (pending && !DevExt->HpDraining && DevExt->HpHead == NULL) {
        NvmeArmWatchdog(DevExt);
    }
    if (leftover && !DevExt->HpDraining && DevExt->HpHead == NULL) {
        NvmeRequestTimer(DevExt, NVMEWIN_WATCHDOG_USEC);
    }
    if (DevExt->HpHead != NULL) {
        NvmeRunHeldRequest(DevExt, FALSE);
        if (DevExt->HpHead == NULL && DevExt->HpIssued == NULL) NvmeNextRequest(DevExt);
    }
    NvmeArmHotPlug(DevExt);
}

//
// One timer per adapter: the watchdog (short) and the hot-plug check
// (long). A request while one is pending is not passed on: the pending
// one runs first and asks again, so that ScsiPort never gets a second
// request for a timer it still holds.
//
static VOID NvmeRequestTimer(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Usec)
{
    if (DevExt->TimerArmed) {
        return;
    }
    DevExt->TimerArmed = TRUE;
    DevExt->TimerUsec = Usec;
    ScsiPortNotification(RequestTimerCall, (PVOID)DevExt, NvmeTimer, Usec);
}

VOID NvmeArmWatchdog(IN PHW_DEVICE_EXTENSION DevExt)
{
#ifdef NVMEWIN_W9X
    if (DevExt->TimerArmed) return;
#endif
    if ((DevExt->PollMode && !DevExt->HotPlug) || !DevExt->InitComplete ||
        DevExt->HpDrainActive || DevExt->HpSettingUp) {
        return;
    }
    NvmeRequestTimer(DevExt, DevExt->HpDraining || DevExt->HpHead != NULL ? 1000 : NVMEWIN_WATCHDOG_USEC);
}

VOID NvmeArmHotPlug(IN PHW_DEVICE_EXTENSION DevExt)
{
#ifdef NVMEWIN_W9X
    enum NvmeTimerPeriod period;
#endif
    if (DevExt->HpPortStopped || DevExt->Replaced || DevExt->DumpMode) return;
    if (DevExt->HpRecovering) {
        NvmeRequestTimer(DevExt, DevExt->HpCacheWaiting || DevExt->HpSetupStage ?
                         NVMEWIN_HOTPLUG_SETUP_POLL_USEC : NVMEWIN_WATCHDOG_USEC);
        return;
    }
    if (DevExt->HpOffline) {
        NvmeRequestTimer(DevExt, NVMEWIN_HOTPLUG_USEC);
        return;
    }
    if (DevExt->HpHead != NULL || DevExt->HpDraining) {
        NvmeRequestTimer(DevExt, 1000);
        return;
    }
#ifdef NVMEWIN_W9X
    if (DevExt->Stopped || !DevExt->InitComplete) return;
    period = NvmeTimerPeriod9x(DevExt);
    if (period == NvmeTimerIdle) {
        DevExt->HpElapsed = 0;
        return;
    }
    NvmeRequestTimer(DevExt, period == NvmeTimerWatchdog ? NVMEWIN_WATCHDOG_USEC : NVMEWIN_HOTPLUG_USEC);
#else
    if (!DevExt->PollMode && !DevExt->Stopped && DevExt->InitComplete) {
        if (DevExt->Msi.Deferred && DevExt->Msi.Wanted != MSIX_MODE_NONE) {
            NvmeRequestTimer(DevExt, NVMEWIN_WATCHDOG_USEC);
            return;
        }
        if (DevExt->Msi.Mode != MSIX_MODE_NONE) {
            NvmeRequestTimer(DevExt, NVMEWIN_HOTPLUG_USEC - DevExt->MsiElapsed);
            return;
        }
    }
    if (!DevExt->HotPlug || DevExt->Stopped || !DevExt->InitComplete) {
        return;
    }
    NvmeRequestTimer(DevExt, NVMEWIN_HOTPLUG_USEC);
#endif
}

//
// NvmeEnterPollMode - Interrupts are not delivered: mask them, finish what is
// outstanding and use Fast Polling from now on
//
VOID NvmeEnterPollMode(IN PHW_DEVICE_EXTENSION DevExt)
{
    ULONG wait = 0;

#ifdef NVMEWIN_DBG
#ifdef NVMEWIN_W9X
    ScsiDebugPrint(0, "RDC NVMe 9x: switching to Fast Polling, reason %u\n", DevExt->PollWhy);
#else
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: interrupts not delivered, back to Fast Polling\n");
#endif
#endif
    DevExt->PollMode = TRUE;
    DevExt->PollDrainTicks = NVMEWIN_POLL_DRAIN_TICKS;
    NvmeIntMask(DevExt, 0xFFFFFFFF);
    // From the timer: at most 100 ms here, and not at all for a controller
    // that is gone. What is still outstanding then completes at the next
    // request (HwStartIo polls first) or at the next controller check.
    while (DevExt->CurrentQueueDepth != 0 && wait++ < 10000) {
        NvmeProcessAdminCompletion(DevExt);
        NvmeProcessIoCompletion(DevExt);
        if (NvmeReadReg32(DevExt, NVME_REG_CSTS) == 0xFFFFFFFF) {
            break;
        }
        ScsiPortStallExecution(10);
    }
}

//
// NvmePollSrb - Fast Polling: poll the queues until Srb completes, up to its
// timeout minus one second (ScsiPort's own timeout then resets the bus)
//
static VOID NvmePollSrb(IN PHW_DEVICE_EXTENSION DevExt, IN PSCSI_REQUEST_BLOCK Srb)
{
    ULONG timeoutUsec;
    ULONG elapsed = 0;
    ULONG checks = 0;

    timeoutUsec = Srb->TimeOutValue ? Srb->TimeOutValue : 10;
    if (timeoutUsec > 1) {
        timeoutUsec--;
    }
    if (timeoutUsec > 60) {
        timeoutUsec = 60;
    }
    timeoutUsec *= 1000000;
#ifdef NVMEWIN_W9X
    if (!DevExt->DumpMode && NvmeCanQueueSrb(Srb)) {
        ULONG leadUsec = NvmeSrbRecoveryLeadMs9x(DevExt, Srb) * 1000;
        // Keep at least one watchdog interval for the command to complete.
        timeoutUsec -= min(leadUsec, timeoutUsec - NVMEWIN_WATCHDOG_USEC);
    }
#endif

    // Unlink clears this token before RequestComplete transfers ownership.
    DevExt->HpPolling = Srb;
    while (DevExt->HpPolling != NULL && elapsed < timeoutUsec) {
        NvmeProcessIoCompletion(DevExt);
        NvmeProcessAdminCompletion(DevExt);
        if (DevExt->HpPolling == NULL) {
            break;
        }
        // About every millisecond: a controller whose registers read all
        // ones is gone (pulled or its link down). Hand off to the drop
        // timer, or complete at once if recovery is disabled.
        if ((++checks & 0x3FF) == 0 && NvmeReadReg32(DevExt, NVME_REG_CSTS) == 0xFFFFFFFF) {
            NvmeControllerGone(DevExt);
            NvmeNextRequest(DevExt);
            break;
        }
        NVMEWIN_POLL_STEP(elapsed, 1);
    }
    if (DevExt->DumpMode && DevExt->HpPolling != NULL) {
        NvmeResetForPort(DevExt);
        NvmeNextRequest(DevExt);
    }
#ifdef NVMEWIN_W9X
    else if (DevExt->HpPolling != NULL && elapsed >= timeoutUsec && NvmeCanQueueSrb(Srb)) {
        PNVME_SRB_EXTENSION ext = (PNVME_SRB_EXTENSION)Srb->SrbExtension;
        // The synchronous poll consumed part of this SRB's replay budget.
        ext->HpStartedMs -= elapsed / 1000;
        NvmeBeginRecovery(DevExt);
    }
#endif
    DevExt->HpPolling = NULL;
}

//
// HwInterrupt - ISR for adapter
//
BOOLEAN HwInterrupt(IN PVOID DeviceExtension)
{
    PHW_DEVICE_EXTENSION DevExt = (PHW_DEVICE_EXTENSION)DeviceExtension;
    BOOLEAN interruptHandled = FALSE;

#ifdef NVMEWIN_W9X
    if (!DevExt->ResourcesAllocated || DevExt->Stopped) {
        return FALSE;
    }
#else
    if (!DevExt->ResourcesAllocated) return FALSE;
    if (DevExt->Msi.Mode == MSIX_MODE_NONE) {
        if (DevExt->Msi.Deferred) {
            // INTx arrived on a CPU in the connected interrupt's affinity.
            DevExt->Msi.TargetApicId = MsixCurrentApicId(&DevExt->Msi);
            DevExt->Msi.TargetKnown = TRUE;
        }
    } else if (!DevExt->Msi.SharedOk) {
        // On shared lines only the completion path below credits delivery.
        DevExt->MsiEntries++;
    }
    if (DevExt->Stopped) {
        if (DevExt->Msi.Mode == MSIX_MODE_NONE && !DevExt->DumpMode && DevExt->VmdChildCfg == NULL &&
            NvmeReadReg32(DevExt, NVME_REG_CSTS) != 0xFFFFFFFF) {
            // Drop a level INTx from this controller without claiming the shared line.
            NvmeIntMask(DevExt, 0xFFFFFFFF);
        }
        return FALSE;
    }
#endif
#ifdef NVMEWIN_W9X
    if (DevExt->PollMode) return FALSE;
#endif
    // Behind a VMD (Fast Polling): the interrupt is a dormant or borrowed
    // line (nvmepdo.c), never the controller's
    if (DevExt->VmdChildCfg != NULL) {
        return FALSE;
    }

    // Process Admin Queue completions first
    if (NvmeProcessAdminCompletion(DevExt)) {
        interruptHandled = TRUE;
    }

    // Process I/O Queue completions
    if (NvmeProcessIoCompletion(DevExt)) {
        interruptHandled = TRUE;
    }

    // Only treat this as a "real" interrupt if we actually consumed NVMe completions.
    // This avoids clearing the watchdog's count on shared/spurious IRQs.
    if (interruptHandled) {
        DevExt->InterruptCount++;
        DevExt->MissedInterrupts = 0;
        // The completion queues and their doorbells are updated before issuing
        // the next FIFO request. Leave slow paths to the already armed timer.
        if (DevExt->HpHead != NULL && DevExt->HpIssued == NULL) {
            NvmeRunHeldRequest(DevExt, TRUE);
            if (DevExt->HpHead == NULL && DevExt->HpIssued == NULL) NvmeNextRequest(DevExt);
        }
    }

    return interruptHandled;
}

//
// HwResetBus - Reset the SCSI bus
//
BOOLEAN HwResetBus(IN PVOID DeviceExtension, IN ULONG PathId)
{
    PHW_DEVICE_EXTENSION DevExt = (PHW_DEVICE_EXTENSION)DeviceExtension;

#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwResetBus - queue depth %u\n", DevExt->CurrentQueueDepth);
#endif

    // This adapter advertises one path. Retire its tracked SRBs individually
    // so a RESET_BUS SRB delivered through HwStartIo can complete separately.
#ifdef NVMEWIN_W9X
    if (PathId != 0 || !NvmeResetForPort(DevExt)) return FALSE;
    // A split submission withholds NextRequest until its parent ends.
    // A synchronous reset has no later completion or recovery tick to send it.
    if (!DevExt->Stopped) NvmeNextRequest(DevExt);
    return TRUE;
#else
    return PathId == 0 ? NvmeResetForPort(DevExt) : FALSE;
#endif
}

static VOID NvmeStopForPort(IN PHW_DEVICE_EXTENSION DevExt)
{
    BOOLEAN stopped;

    DevExt->HpPortStopped = TRUE;
#ifdef NVMEWIN_W9X
    if (DevExt->SplitActiveSrb != NULL) DevExt->HpDmaStopped = FALSE;
#endif
    DevExt->HpSettingUp = TRUE;
    DevExt->HpSetupUsec = NVMEWIN_HOTPLUG_SETUP_USEC;
    DevExt->HpSetupFailed = FALSE;
#if !defined(NVMEWIN_W9X)
    // Keep the controller quiet when disarming gives the INTx line back.
    if (DevExt->Msi.Mode != MSIX_MODE_NONE) NvmeIntMask(DevExt, 0xFFFFFFFF);
    NvmeMsiDisarm(DevExt);
#endif
    stopped = NvmeShutdownController(DevExt);
    DevExt->HpSettingUp = FALSE;
#ifdef NVMEWIN_W9X
    // IOS can send its first INQUIRY after SaveState without a RestoreState.
    // A clean stop may restart on that request. An adapter lost during
    // shutdown still needs the offline recovery path.
    if (stopped && !DevExt->HpOffline && !DevExt->Replaced) {
        DevExt->HpDmaStopped = TRUE;
        DevExt->HpRecovering = FALSE;
        DevExt->HpCacheWaiting = FALSE;
        DevExt->HpGraceUsec = 0;
        NvmeDiscardSetup(DevExt);
        NvmeFailIssuedRequests(DevExt, SRB_STATUS_BUS_RESET);
        NvmeFailHeldRequests(DevExt, SRB_STATUS_BUS_RESET);
        DevExt->HpPortStopped = FALSE;
        return;
    }
#endif
    if (stopped) NvmeTakeOffline(DevExt, SRB_STATUS_BUS_RESET);
    else NvmeRetireUnreachable(DevExt, SRB_STATUS_BUS_RESET);
}

#if (_WIN32_WINNT >= 0x500)
//
// HwAdapterControl - Handle adapter power and PnP events (Windows 2000+)
//
SCSI_ADAPTER_CONTROL_STATUS HwAdapterControl(
    IN PVOID DeviceExtension,
    IN SCSI_ADAPTER_CONTROL_TYPE ControlType,
    IN PVOID Parameters)
{
    PHW_DEVICE_EXTENSION DevExt = (PHW_DEVICE_EXTENSION)DeviceExtension;
    SCSI_ADAPTER_CONTROL_STATUS status = ScsiAdapterControlSuccess;

#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwAdapterControl called - ControlType=%d\n", ControlType);
#endif
    switch (ControlType) {
        case ScsiQuerySupportedControlTypes:
            {
                PSCSI_SUPPORTED_CONTROL_TYPE_LIST list =
                    (PSCSI_SUPPORTED_CONTROL_TYPE_LIST)Parameters;

                // Indicate which control types we support
                list->SupportedTypeList[ScsiStopAdapter] = TRUE;
                list->SupportedTypeList[ScsiRestartAdapter] = TRUE;
            }
            break;

        case ScsiStopAdapter:
            // Stop the adapter - perform clean shutdown
#ifdef NVMEWIN_DBG
            ScsiDebugPrint(0, "RDC NVMe driver for Windows: ScsiStopAdapter - performing shutdown\n");
#endif
            NvmeStopForPort(DevExt);
            break;

#ifdef NVMEWIN_W9X
        case ScsiRestartAdapter:
#else
        case ScsiRestartAdapter: {
            BOOLEAN restarted;
#endif

            // Restart the adapter - reinitialize controller
#ifdef NVMEWIN_DBG
            ScsiDebugPrint(0, "RDC NVMe driver for Windows: ScsiRestartAdapter - reinitializing\n");
#endif
            // Controller was shut down (and maybe powered off): set it up again
            // (behind an Intel VMD: the domain first)
            DevExt->HpPortStopped = FALSE;
#ifdef NVMEWIN_W9X
            if (!DevExt->HpRecovering && NvmeVmdRestore(DevExt) && NvmeReinitialize(DevExt)) {
#else
            NvmeMsiResync(DevExt);
            restarted = (BOOLEAN)(!DevExt->HpRecovering && NvmeVmdRestore(DevExt) && NvmeReinitialize(DevExt));
            if (restarted) {
#endif
                NvmeNextRequest(DevExt);
                status = ScsiAdapterControlSuccess;
            } else {
                if (!DevExt->HpOffline) NvmeBeginRecovery(DevExt);
                status = ScsiAdapterControlUnsuccessful;
            }
            NvmeArmHotPlug(DevExt);
            break;
#ifndef NVMEWIN_W9X
        }
#endif

        default:
            status = ScsiAdapterControlUnsuccessful;
            break;
    }

    return status;
}
#else
//
// HwAdapterState - Handle adapter state changes (Windows NT 4)
//
BOOLEAN HwAdapterState(
    IN PVOID DeviceExtension,
    IN PVOID Context,
    IN BOOLEAN SaveState)
{
    PHW_DEVICE_EXTENSION DevExt = (PHW_DEVICE_EXTENSION)DeviceExtension;

#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwAdapterState called - SaveState=%d\n", SaveState);
#endif

    if (SaveState) {
        // Save adapter state - prepare for power down or hibernation
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwAdapterState - saving state and shutting down\n");
#endif
        NvmeStopForPort(DevExt);
    } else {
        DevExt->HpPortStopped = FALSE;
        // Restore adapter state - reinitialize after power up
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwAdapterState - restoring state\n");
#endif
#if !defined(NVMEWIN_W9X)
        NvmeMsiResync(DevExt);
#endif
        // Reinitialize the controller (also done by the next request)
        if (DevExt->Stopped) {
            if (!DevExt->HpRecovering && NvmeReinitialize(DevExt)) {
                NvmeNextRequest(DevExt);
                return TRUE;
            }
            if (!DevExt->HpRecovering && !DevExt->HpOffline && !DevExt->Replaced) {
                NvmeBeginRecovery(DevExt);
            }
            NvmeArmHotPlug(DevExt);
            return FALSE;
        }
    }
    return TRUE;
}
#endif
