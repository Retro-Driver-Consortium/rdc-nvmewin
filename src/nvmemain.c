//
// SCSI Miniport Driver for Windows 2000
//

#include "nvmewin.h"
#include "nvmeutil.h"
#if !defined(NVMEWIN_W9X)
#include "msixcore.h"                   // MSI-X / MSI code (MPL-2.0, from msi4nt)
static VOID NvmeMsiProbe(IN PHW_DEVICE_EXTENSION DevExt, IN PCHAR Args, IN UCHAR Line);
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

static VOID NvmeClaim(IN ULONG Bus, IN ULONG Slot)
{
    if (g_ClaimedCount < NVMEWIN_MAX_CONTROLLERS && !NvmeIsClaimed(Bus, Slot)) {
        g_Claimed[g_ClaimedCount].Bus = Bus;
        g_Claimed[g_ClaimedCount].Slot = Slot;
        g_ClaimedCount++;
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
        NvmeHookPnp(DriverObject);
    }
#endif
#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: DriverEntry exiting with status 0x%08X\n", status);
#endif
    return status;
}

ULONG HwFoundAdapter(
    IN PHW_DEVICE_EXTENSION DevExt,
    IN OUT PPORT_CONFIGURATION_INFORMATION ConfigInfo,
    IN PUCHAR pciBuffer,
    IN PCHAR ArgumentString,
    IN BOOLEAN HasSlot)
{
    PACCESS_RANGE accessRange;
    SCSI_PHYSICAL_ADDRESS bar0;
    ULONG bar0tmp;
    ULONG barSize;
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

    // Read subsystem IDs using helper function
    DevExt->SubsystemVendorId = ReadPciConfigWord(DevExt, PCI_SUBSYSTEM_VENDOR_ID_OFFSET);
    DevExt->SubsystemId = ReadPciConfigWord(DevExt, PCI_SUBSYSTEM_ID_OFFSET);

    // Enable PCI device decoding and bus mastering.
    // Do NOT leave PCI_INTERRUPT_DISABLE set here: on Win2000/XP ScsiPort setups frequently rely on legacy INTx.
    // (MSI/MSI-X is not guaranteed/available with ScsiPort.)
    {
        USHORT cmdReg = ReadPciConfigWord(DevExt, PCI_COMMAND_OFFSET);
        cmdReg |= (PCI_ENABLE_BUS_MASTER | PCI_ENABLE_MEMORY_SPACE);
        cmdReg = (USHORT)(cmdReg & ~PCI_INTERRUPT_DISABLE); // ensure INTx not disabled
        WritePciConfigWord(DevExt, PCI_COMMAND_OFFSET, cmdReg);
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFoundAdapter - PCI Command Register = %04X (IntDis=%d)\n",
                       cmdReg, !!(cmdReg & PCI_INTERRUPT_DISABLE));
#endif
    }


    // Force legacy INTx on XP/2000 to avoid MSI/MSI-X related timeouts
    NvmeForceLegacyIntx(DevExt);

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
#else
        // Win2000/XP: leave interrupt routing to ScsiPort/HAL; do not override ConfigInfo here.
#endif
        ConfigInfo->InterruptMode = LevelSensitive;
    }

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
    DevExt->IoQueuesWanted = ArgDecimal(ArgumentString, "QUEUES=", 1);
#else
    DevExt->IoQueuesWanted = ArgDecimal(ArgumentString, "QUEUES=", NVMEWIN_MAX_IO_QUEUES);
#endif
    if (DevExt->IoQueuesWanted < 1) DevExt->IoQueuesWanted = 1;
    if (DevExt->IoQueuesWanted > NVMEWIN_MAX_IO_QUEUES) DevExt->IoQueuesWanted = NVMEWIN_MAX_IO_QUEUES;
    if (DevExt->DumpMode) DevExt->IoQueuesWanted = 1;
    ParseNamespacesOff(DevExt, ArgumentString);
    DevExt->PollMode = (BOOLEAN)(DevExt->DumpMode || ArgPresent(ArgumentString, "IRQ=0") ||
                                 DevExt->VmdChildCfg != NULL || DevExt->RemapNoConfig ||
                                 (ConfigInfo->BusInterruptLevel == 0 && ConfigInfo->BusInterruptVector == 0));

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
        accessRange = &((*(ConfigInfo->AccessRanges))[0]);
        for (a = 0; a < ConfigInfo->NumberOfAccessRanges; a++) {
            ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFoundAdapter - range:%u start:%08X, length:%08X, inMemory:%d\n",
                           a, (ULONG)(accessRange->RangeStart.QuadPart),
                           accessRange->RangeLength,
                           accessRange->RangeInMemory);
            accessRange++;
        }
    }
#endif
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

#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFoundAdapter - BAR0 base=0x%08X size=0x%08X\n",
                   (ULONG)accessRange->RangeStart.QuadPart,
                   accessRange->RangeLength);
#endif

#ifdef NVMEWIN_W9X
    // Issue #5 (AHCIWIN, same on NVMe): CONFIGMG moves BAR0 when it stops
    // and starts the devnode again (Add New Hardware rebalance, Device
    // Manager remove + refresh) and, without ACPI, takes the reserved area
    // at the top of RAM for free address space. The controller is then
    // over RAM and its registers read back as table bytes: put BAR0 back
    // where they last answered (kept in HKLM\Software\RDC\NVMEWIN, as
    // IOS loads the .MPD again for the new start). Before the PCI state
    // is saved for recovery, which would put the bad address back.
    if (DevExt->VmdChildCfg == NULL && !DevExt->RemapNoConfig) {
        CHAR name[24];
        ULONG phys = accessRange->RangeStart.LowPart, known;
        PVOID regs = NvmeMapPhysToLinear(phys, 0x1000, 0);
        VmmRegFunctionName(name, "BAR0", DevExt->BusNumber, DevExt->SlotNumber);
        known = VmmRegGetUlong(NVMEWIN_VMM_REGKEY, name);
        if (regs == (PVOID)0xFFFFFFFF) regs = NULL;
        if (!NvmeVmmRegistersValid(regs) && known != 0 && known != phys) {
            ULONG cmd = ReadPciConfigDword(DevExt, 0x04) & 0xFFFF;
            ULONG bar0 = ReadPciConfigDword(DevExt, PCI_BASE_ADDRESS_0);
            WritePciConfigDword(DevExt, 0x04, cmd & ~(ULONG)PCI_ENABLE_MEMORY_SPACE);
            WritePciConfigDword(DevExt, PCI_BASE_ADDRESS_0, known | (bar0 & 0xF));
            if ((bar0 & 0x6) == 0x4) WritePciConfigDword(DevExt, PCI_BASE_ADDRESS_1, 0);
            WritePciConfigDword(DevExt, 0x04, cmd | PCI_ENABLE_MEMORY_SPACE | PCI_ENABLE_BUS_MASTER);
            accessRange->RangeStart = ScsiPortConvertUlongToPhysicalAddress(known);
            phys = known;
            regs = NvmeMapPhysToLinear(phys, 0x1000, 0);
            if (regs == (PVOID)0xFFFFFFFF) regs = NULL;
        }
        if (NvmeVmmRegistersValid(regs) && known != phys) VmmRegSetUlong(NVMEWIN_VMM_REGKEY, name, phys);
    }
#endif

    if (!DevExt->RemapNoConfig) {
        DevExt->HpPciBar0 = ReadPciConfigDword(DevExt, PCI_BASE_ADDRESS_0);
        if ((DevExt->HpPciBar0 & 0x6) == 0x4) {
            DevExt->HpPciBar1 = ReadPciConfigDword(DevExt, PCI_BASE_ADDRESS_1);
        }
#ifdef NVMEWIN_W9X
        if (DevExt->VmdChildCfg == NULL) {
            DevExt->HpPciViaPorts = NvmeProbeRecoveryPci(DevExt);
        }
#endif
        NvmeSavePciIdentity(DevExt);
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
    DevExt->ControllerRegisters = NvmeMapPhysToLinear(accessRange->RangeStart.LowPart,
                                                      accessRange->RangeLength, 0);
    DevExt->BarPhys = accessRange->RangeStart.LowPart;
    if (DevExt->ControllerRegisters == (PVOID)0xFFFFFFFF) {
        DevExt->ControllerRegisters = NULL;
    }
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
        return SP_RETURN_ERROR;
    }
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
#endif

    DevExt->UncachedExtensionBase = ScsiPortGetUncachedExtension(
        (PVOID)DevExt,
        ConfigInfo,
        DevExt->UncachedExtensionSize);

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
            return SP_RETURN_ERROR;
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

#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFoundAdapter - success, returning SP_RETURN_FOUND\n");
#endif

#ifdef NVMEWIN_W9X
    NvmeCaptureBiosQueue(DevExt);
#endif
    if (!NvmeSanitizeController(DevExt)) {
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwInHwFoundAdapteritialize - NvmeSanitizeController failed\n");
#endif
        return SP_RETURN_ERROR;
    }

#if !defined(NVMEWIN_W9X)
    // MSI-X on before the queues are created, entry 0 masked until
    // HwInitialize: the controller binds the queues' vector to MSI-X then
    // (some only look at the mode when a completion queue is created)
    if (DevExt->Msi.Wanted == MSIX_MODE_MSIX) {
        DevExt->Msi.HoldMasked = TRUE;
        MsixArm(&DevExt->Msi);
    }
#endif
    if (!NvmeInitializeController(DevExt)) {
#ifdef NVMEWIN_DBG
        ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFoundAdapter - NvmeInitializeController failed\n");
#endif
        return SP_RETURN_ERROR;
    }
    NvmeSetupHmb(DevExt);

#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFoundAdapter - %s, IRQ level %u\n",
                   DevExt->PollMode ? "Fast Polling" : "interrupts", ConfigInfo->BusInterruptLevel);
#endif

    // We need to update some of the config info now from the data we got from the controller.
    ConfigInfo->MaximumTransferLength = DevExt->MaxTransferSizeBytes;
    DevExt->TransferReported = TRUE;
    DevExt->ReportedTransfer = DevExt->MaxTransferSizeBytes;
    if (((ConfigInfo->MaximumTransferLength >> NVME_PAGE_SHIFT) - 1) < ConfigInfo->NumberOfPhysicalBreaks)
        ConfigInfo->NumberOfPhysicalBreaks = (ConfigInfo->MaximumTransferLength >> NVME_PAGE_SHIFT) - 1;

    return SP_RETURN_FOUND;
}

//
// HwFindAdapter - Locate and configure the adapter
//
ULONG HwFindAdapter(
    IN PVOID DeviceExtension,
    IN PVOID HwContext,
    IN PVOID BusInformation,
    IN PCHAR ArgumentString,
    IN OUT PPORT_CONFIGURATION_INFORMATION ConfigInfo,
    OUT PBOOLEAN Again)
{
    PHW_DEVICE_EXTENSION DevExt = (PHW_DEVICE_EXTENSION)DeviceExtension;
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

#ifdef NVMEWIN_W9X
    // SCSIPORT.PDR calls once per device node: the function it names when
    // that is an NVMe controller nobody took yet, else the next free one
    *Again = FALSE;
    busNumber = ConfigInfo->SystemIoBusNumber;
    slotNumber = ConfigInfo->SlotNumber;
    bytesRead = GetPciConfig(DevExt, busNumber, slotNumber, pciBuffer, 256);
    // an Intel VMD: its first NVMe controller (nvmevmd.c)
    if (bytesRead != 0 && !NvmeIsClaimed(busNumber, slotNumber) && NvmeIsVmd((PUCHAR)pciBuffer) &&
        !ArgPresent(ArgumentString, "VMD=0")) {
        DevExt->BusNumber = busNumber;
        DevExt->SlotNumber = slotNumber;
        ConfigInfo->AdapterInterfaceType = PCIBus;
        if (!NvmeVmdAttach(DevExt, ConfigInfo, busNumber, slotNumber, (PUCHAR)pciBuffer, 0)) {
            return SP_RETURN_NOT_FOUND;
        }
        NvmeClaim(busNumber, slotNumber);
        return HwFoundAdapter(DevExt, ConfigInfo, (PUCHAR)pciBuffer, ArgumentString, TRUE);
    }
    if (bytesRead == 0 || NvmeIsClaimed(busNumber, slotNumber) ||
        !IsNvmeDevice(((PUCHAR)pciBuffer)[PCI_CLASS_CODE_OFFSET + 2], ((PUCHAR)pciBuffer)[PCI_CLASS_CODE_OFFSET + 1],
                      ((PUCHAR)pciBuffer)[PCI_CLASS_CODE_OFFSET])) {
        BOOLEAN found = FALSE;
        for (busNumber = 0; busNumber < 16 && !found; busNumber++) {
            for (slotNumber = 0; slotNumber < PCI_MAX_DEVICES * PCI_MAX_FUNCTION; slotNumber++) {
                if (GetPciConfig(DevExt, busNumber, slotNumber, pciBuffer, 256) == 0) continue;
                if (*(USHORT*)&((PUCHAR)pciBuffer)[PCI_VENDOR_ID_OFFSET] == 0xFFFF) continue;
                if (NvmeIsClaimed(busNumber, slotNumber)) continue;
                if (IsNvmeDevice(((PUCHAR)pciBuffer)[PCI_CLASS_CODE_OFFSET + 2],
                                 ((PUCHAR)pciBuffer)[PCI_CLASS_CODE_OFFSET + 1],
                                 ((PUCHAR)pciBuffer)[PCI_CLASS_CODE_OFFSET])) {
                    found = TRUE;
                    break;
                }
            }
            if (found) break;
        }
        if (!found) {
            return SP_RETURN_NOT_FOUND;
        }
    }
    DevExt->VendorId = *(USHORT*)&((PUCHAR)pciBuffer)[PCI_VENDOR_ID_OFFSET];
    DevExt->DeviceId = *(USHORT*)&((PUCHAR)pciBuffer)[PCI_DEVICE_ID_OFFSET];
    DevExt->RevisionId = ((PUCHAR)pciBuffer)[PCI_REVISION_ID_OFFSET];
    DevExt->BusNumber = busNumber;
    DevExt->SlotNumber = slotNumber;
    NvmeClaim(busNumber, slotNumber);
    ConfigInfo->AdapterInterfaceType = PCIBus;
    ConfigInfo->SystemIoBusNumber = busNumber;
    ConfigInfo->SlotNumber = slotNumber;
#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwFindAdapter (9x) - bus %d slot %d: VID=%04X DID=%04X\n",
                   busNumber, slotNumber, DevExt->VendorId, DevExt->DeviceId);
#endif
    return HwFoundAdapter(DevExt, ConfigInfo, (PUCHAR)pciBuffer, ArgumentString, TRUE);
#endif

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
}

//
// INTMS / INTMC: pin-based and single-message MSI only; with MSI-X the
// controller's mask registers are not to be touched (NVMe 1.4, 3.1.3/3.1.4)
//
VOID NvmeIntMask(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Mask)
{
#if !defined(NVMEWIN_W9X)
    if (DevExt->Msi.Mode == MSIX_MODE_MSIX) return;
#endif
    NvmeWriteReg32(DevExt, NVME_REG_INTMS, Mask);
}

VOID NvmeIntUnmask(IN PHW_DEVICE_EXTENSION DevExt, IN ULONG Mask)
{
#if !defined(NVMEWIN_W9X)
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
#if (_WIN32_WINNT >= 0x500)
ULONG __stdcall HalGetBusDataByOffset(BUS_DATA_TYPE, ULONG, ULONG, PVOID, ULONG, ULONG);
#endif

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

static BOOLEAN NvmeMsiCfgOther(PVOID Context, ULONG Bus, ULONG Device, ULONG Function, PUCHAR Header40)
{
    PHW_DEVICE_EXTENSION DevExt = (PHW_DEVICE_EXTENSION)Context;
    PCI_SLOT_NUMBER slot;
    slot.u.AsULONG = 0;
    slot.u.bits.DeviceNumber = Device;
    slot.u.bits.FunctionNumber = Function;
#if (_WIN32_WINNT >= 0x500)
    // ScsiPort of 2000 and later reads only its own adapter's function
    (VOID)DevExt;
    return (BOOLEAN)(HalGetBusDataByOffset(PCIConfiguration, Bus, slot.u.AsULONG, Header40, 0, 0x40) == 0x40);
#else
    return (BOOLEAN)(GetPciConfig(DevExt, Bus, slot.u.AsULONG, Header40, 0x40) >= 0x40);
#endif
}

#if (_WIN32_WINNT < 0x500)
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
    PCI_SLOT_NUMBER slot;

    memset(m, 0, sizeof(MSIX_STATE));
    if (DevExt->PollMode || DevExt->DumpMode || DevExt->VmdChildCfg != NULL || DevExt->RemapNoConfig ||
        ArgPresent(Args, "MSI=0")) {
        return;
    }
    if (ArgPresent(Args, "MSI=1")) allow = MSIX_MODE_MSI;
#if (_WIN32_WINNT >= 0x500)
    if (!NvmeIrqCaptTake(&vector, &irql)) return;
#else
    vector = DevExt->MsiLineVector;
    irql = DevExt->MsiLineIrql;
#endif
    m->Context = DevExt;
    m->Read = NvmeMsiCfgRead;
    m->Write = NvmeMsiCfgWrite;
    slot.u.AsULONG = DevExt->SlotNumber;
    if (!ArgPresent(Args, "MSI=2") &&
        MsixLineSharedMap(NvmeMsiCfgOther, DevExt, DevExt->BusNumber, slot.u.bits.DeviceNumber,
                          slot.u.bits.FunctionNumber, Line,
#if (_WIN32_WINNT < 0x500)
                          NvmeMsiLineMap,
#else
                          NULL,
#endif
                          NULL, m)) {
        return;
    }
    if (MsixWalk(m) && m->MsixCap != 0) {
        ULONG bytes = m->TableEntries * 16;
        if (m->TableBir == 0 && m->TableOffset + bytes <= DevExt->ControllerRegistersLength) {
            m->Table = (volatile ULONG *)((PUCHAR)DevExt->ControllerRegisters + m->TableOffset);
        } else if (m->TableBir < 6) {
            // the table in another BAR: mapped on its own
            ULONG lo = ReadPciConfigDword(DevExt, 0x10 + 4 * m->TableBir), hi = 0;
            PHYSICAL_ADDRESS pa;
            if (!(lo & 1)) {
                if ((lo & 6) == 4 && m->TableBir < 5) hi = ReadPciConfigDword(DevExt, 0x14 + 4 * m->TableBir);
                pa.LowPart = (lo & ~0xFUL) + m->TableOffset;
                pa.HighPart = (LONG)hi;
                if (pa.LowPart != m->TableOffset || hi != 0) {
                    m->Table = (volatile ULONG *)MmMapIoSpace(pa, bytes, 0);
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
    if (m->Wanted != MSIX_MODE_NONE) {
        PHYSICAL_ADDRESS pa;
        pa.LowPart = MsixApicBaseLow() & 0xFFFFF000UL;
        pa.HighPart = (LONG)(MsixApicBaseHigh() & 0xFF);
        m->Lapic = (PUCHAR)MmMapIoSpace(pa, 0x1000, 0);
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

    // Ensure legacy INTx is not disabled at PCI command level.
    // Some ScsiPort environments (especially textmode) may not use MSI/MSI-X reliably.
    {
        USHORT cmdReg = ReadPciConfigWord(DevExt, PCI_COMMAND_OFFSET);
        if (cmdReg & PCI_INTERRUPT_DISABLE) {
            cmdReg = (USHORT)(cmdReg & ~PCI_INTERRUPT_DISABLE);
            WritePciConfigWord(DevExt, PCI_COMMAND_OFFSET, cmdReg);
#ifdef NVMEWIN_DBG
            ScsiDebugPrint(0, "RDC NVMe driver for Windows: HwInitialize - cleared PCI_INTERRUPT_DISABLE (Cmd=%04X)\n", cmdReg);
#endif
        }
    }

    // Step 3: Enable interrupts
    // This is done after initialization is complete but before HwInitialize returns,
    // so ScsiPort knows we're interrupt-capable. Fast Polling keeps them masked.
    if (!DevExt->PollMode) {
        NvmeEnableInterrupts(DevExt);
#if !defined(NVMEWIN_W9X)
        // MSI-X / MSI armed on this CPU; INTMC above was the last mask
        // register access before MSI-X
        if (DevExt->Msi.Mode == MSIX_MODE_MSIX) MsixUnmask(&DevExt->Msi);
        else if (DevExt->Msi.Wanted != MSIX_MODE_NONE) MsixArm(&DevExt->Msi);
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
    }
    if (Srb->Function == SRB_FUNCTION_RESET_BUS) {
        if (Srb->PathId != 0 || NvmeResetForPort(DevExt)) {
            return ScsiSuccess(DevExt, Srb);
        }
        return ScsiError(DevExt, Srb, SRB_STATUS_ERROR);
    }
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
        if (ReadPciConfigWord(DevExt, PCI_COMMAND_OFFSET) != command) return FALSE;
        WritePciConfigDword(DevExt, PCI_BASE_ADDRESS_0, DevExt->HpPciBar0);
        if (wide) WritePciConfigDword(DevExt, PCI_BASE_ADDRESS_1, DevExt->HpPciBar1);
        if (ReadPciConfigDword(DevExt, PCI_BASE_ADDRESS_0) != DevExt->HpPciBar0 ||
            (wide && ReadPciConfigDword(DevExt, PCI_BASE_ADDRESS_1) != DevExt->HpPciBar1)) return FALSE;
    }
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
    } else if (DevExt->Replaced || (final && !DevExt->HpCacheWaiting)) {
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

static VOID NvmeHotPlugCheck(IN PHW_DEVICE_EXTENSION DevExt)
{
    // Events, and I/O left over when the driver went to Fast Polling:
    // without an interrupt their completion is found here
    if (DevExt->PollMode) {
        NvmeProcessAdminCompletion(DevExt);
        NvmeProcessIoCompletion(DevExt);
    }
    if (DevExt->AerLogPending || DevExt->AerLogInFlight) {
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
        found = NvmeProcessAdminCompletion(DevExt);
        if (NvmeProcessIoCompletion(DevExt)) {
            found = TRUE;
        }
#if !defined(NVMEWIN_W9X)
        // another function moved onto this line (ACPI, 2000 and later)
        if (MsixPeersMoved(&DevExt->Msi)) {
            MsixToIntx(&DevExt->Msi);
            NvmeIntUnmask(DevExt, 0x00000001);
        }
#endif
        if (found && ++DevExt->MissedInterrupts >= NVMEWIN_MISSED_IRQ_LIMIT) {
#if !defined(NVMEWIN_W9X)
            // MSI-X -> MSI -> INTx -> Fast Polling
            if (DevExt->Msi.Mode != MSIX_MODE_NONE) {
                if (!MsixFallBack(&DevExt->Msi)) NvmeIntUnmask(DevExt, 0x00000001);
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
        if (DevExt->PollDrainTicks != 0) {
            DevExt->PollDrainTicks--;
        }
        leftover = (BOOLEAN)(DevExt->CurrentQueueDepth != 0 || DevExt->PollDrainTicks != 0);
    }
    if (DevExt->HotPlug) {
        DevExt->HpElapsed += elapsed;
        if (DevExt->HpElapsed >= NVMEWIN_HOTPLUG_USEC) {
            DevExt->HpElapsed = 0;
            NvmeHotPlugCheck(DevExt);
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
    if ((DevExt->PollMode && !DevExt->HotPlug) || !DevExt->InitComplete ||
        DevExt->HpDrainActive || DevExt->HpSettingUp) {
        return;
    }
    NvmeRequestTimer(DevExt, DevExt->HpDraining || DevExt->HpHead != NULL ? 1000 : NVMEWIN_WATCHDOG_USEC);
}

VOID NvmeArmHotPlug(IN PHW_DEVICE_EXTENSION DevExt)
{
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
    if (!DevExt->HotPlug || DevExt->Stopped || !DevExt->InitComplete) {
        return;
    }
    NvmeRequestTimer(DevExt, NVMEWIN_HOTPLUG_USEC);
}

//
// NvmeEnterPollMode - Interrupts are not delivered: mask them, finish what is
// outstanding and use Fast Polling from now on
//
VOID NvmeEnterPollMode(IN PHW_DEVICE_EXTENSION DevExt)
{
    ULONG wait = 0;

#ifdef NVMEWIN_DBG
    ScsiDebugPrint(0, "RDC NVMe driver for Windows: interrupts not delivered, back to Fast Polling\n");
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
    DevExt->HpPolling = NULL;
}

//
// HwInterrupt - ISR for adapter
//
BOOLEAN HwInterrupt(IN PVOID DeviceExtension)
{
    PHW_DEVICE_EXTENSION DevExt = (PHW_DEVICE_EXTENSION)DeviceExtension;
    BOOLEAN interruptHandled = FALSE;

    if (!DevExt->ResourcesAllocated || DevExt->Stopped) {
        return FALSE;
    }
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
    return PathId == 0 ? NvmeResetForPort(DevExt) : FALSE;
}

static VOID NvmeStopForPort(IN PHW_DEVICE_EXTENSION DevExt)
{
    BOOLEAN stopped;

    DevExt->HpPortStopped = TRUE;
    DevExt->HpSettingUp = TRUE;
    DevExt->HpSetupUsec = NVMEWIN_HOTPLUG_SETUP_USEC;
    DevExt->HpSetupFailed = FALSE;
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

        case ScsiRestartAdapter:
            // Restart the adapter - reinitialize controller
#ifdef NVMEWIN_DBG
            ScsiDebugPrint(0, "RDC NVMe driver for Windows: ScsiRestartAdapter - reinitializing\n");
#endif
            // Controller was shut down (and maybe powered off): set it up again
            // (behind an Intel VMD: the domain first)
            DevExt->HpPortStopped = FALSE;
            if (!DevExt->HpRecovering && NvmeVmdRestore(DevExt) && NvmeReinitialize(DevExt)) {
                NvmeNextRequest(DevExt);
                status = ScsiAdapterControlSuccess;
            } else {
                if (!DevExt->HpOffline) NvmeBeginRecovery(DevExt);
                status = ScsiAdapterControlUnsuccessful;
            }
            NvmeArmHotPlug(DevExt);
            break;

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
