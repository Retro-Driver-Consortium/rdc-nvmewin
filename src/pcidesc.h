/*
 * pcidesc.h - PCI bus entries in HKLM\HARDWARE\DESCRIPTION for loaders
 * that run no NTDETECT (shared by AHCIWIN, IDEWIN, MMCWIN and NVMEWIN)
 *
 * ScsiPort of Windows 2000, XP and Server 2003 starts a PCI adapter only
 * when IoQueryDeviceDescription finds its bus under
 * HKLM\HARDWARE\DESCRIPTION\System\MultifunctionAdapter, a tree that
 * NTDETECT.COM builds for NTLDR. A later boot loader (the winload.exe of
 * Windows Vista and of Longhorn builds such as 5472) runs no NTDETECT:
 * the tree has no "PCI" entry, the start fails with
 * STATUS_DEVICE_DOES_NOT_EXIST before HwFindAdapter, and a system
 * booting from the adapter stops with 0x7B (C0000034).
 *
 * PciDescribeBuses, called in DriverEntry before ScsiPortInitialize,
 * adds the entries NTDETECT would have made when none is there: one
 * volatile "PCI" adapter per bus, the first with PCI_REGISTRY_INFO. With
 * NTLDR it finds the entries and changes nothing.
 *
 * Include in one .c file of the Windows 2000/XP/x64 build, after the
 * kit's headers.
 *
 * Copyright (c) 2026 ages2001. License: that of the driver it is part of
 * (LICENSE in the repository root).
 */

#ifndef PCIDESC_H
#define PCIDESC_H

#define PCIDESC_POOL_TAG        'dicP'
#define PCIDESC_MAX_BUSES       256

typedef struct _PCIDESC_REGISTRY_INFO {
    UCHAR MajorRevision;
    UCHAR MinorRevision;
    UCHAR NoBuses;
    UCHAR HardwareMechanism;
} PCIDESC_REGISTRY_INFO;

static NTSTATUS NTAPI
PciDescFound(IN PVOID Context, IN PUNICODE_STRING PathName, IN INTERFACE_TYPE BusType, IN ULONG BusNumber,
             IN PKEY_VALUE_FULL_INFORMATION *BusInformation, IN CONFIGURATION_TYPE ControllerType,
             IN ULONG ControllerNumber, IN PKEY_VALUE_FULL_INFORMATION *ControllerInformation,
             IN CONFIGURATION_TYPE PeripheralType, IN ULONG PeripheralNumber,
             IN PKEY_VALUE_FULL_INFORMATION *PeripheralInformation)
{
    UNREFERENCED_PARAMETER(PathName);
    UNREFERENCED_PARAMETER(BusType);
    UNREFERENCED_PARAMETER(BusNumber);
    UNREFERENCED_PARAMETER(BusInformation);
    UNREFERENCED_PARAMETER(ControllerType);
    UNREFERENCED_PARAMETER(ControllerNumber);
    UNREFERENCED_PARAMETER(ControllerInformation);
    UNREFERENCED_PARAMETER(PeripheralType);
    UNREFERENCED_PARAMETER(PeripheralNumber);
    UNREFERENCED_PARAMETER(PeripheralInformation);
    *(PBOOLEAN)Context = TRUE;
    return STATUS_SUCCESS;
}

/* The highest PCI bus number: the subordinate bus numbers of the bridges
   found walking up from bus 0 (HalGetBusDataByOffset answers without the
   tree). */
static ULONG
PciDescLastBus(VOID)
{
    ULONG bus, dev, fn, last = 0;
    UCHAR hdr[0x1C];

    for (bus = 0; bus <= last && bus < PCIDESC_MAX_BUSES; bus++) {
        for (dev = 0; dev < 32; dev++) {
            for (fn = 0; fn < 8; fn++) {
                PCI_SLOT_NUMBER slot;
                slot.u.AsULONG = 0;
                slot.u.bits.DeviceNumber = dev;
                slot.u.bits.FunctionNumber = fn;
                if (HalGetBusDataByOffset(PCIConfiguration, bus, slot.u.AsULONG, hdr, 0, sizeof(hdr)) <
                        sizeof(hdr) || (hdr[0] == 0xFF && hdr[1] == 0xFF)) {
                    if (fn == 0) break;
                    continue;
                }
                if ((hdr[0x0E] & 0x7F) == 1 || (hdr[0x0E] & 0x7F) == 2) {
                    if (hdr[0x1A] > last && hdr[0x1A] < PCIDESC_MAX_BUSES) last = hdr[0x1A];
                }
                if (fn == 0 && (hdr[0x0E] & 0x80) == 0) break;
            }
        }
    }
    return last;
}

static NTSTATUS
PciDescSetValue(IN HANDLE Key, IN PCWSTR Name, IN ULONG Type, IN PVOID Data, IN ULONG Length)
{
    UNICODE_STRING n;
    RtlInitUnicodeString(&n, Name);
    return ZwSetValueKey(Key, &n, 0, Type, Data, Length);
}

static VOID
PciDescribeBuses(VOID)
{
    INTERFACE_TYPE type = PCIBus;
    ULONG busZero = 0, last, bus, index, disposition;
    BOOLEAN found = FALSE;
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING name;
    HANDLE adapters, key;
    WCHAR number[12];
    NTSTATUS status;

    IoQueryDeviceDescription(&type, &busZero, NULL, NULL, NULL, NULL, PciDescFound, &found);
    if (found) return;

    RtlInitUnicodeString(&name, L"\\Registry\\Machine\\HARDWARE\\DESCRIPTION\\System\\MultifunctionAdapter");
    InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    status = ZwCreateKey(&adapters, KEY_ALL_ACCESS, &oa, 0, NULL, REG_OPTION_VOLATILE, &disposition);
    if (!NT_SUCCESS(status)) return;

    /* the first free adapter number */
    for (index = 0; index < 64; index++) {
        UNICODE_STRING sub;
        ULONG v = index, i = 0, j;
        WCHAR tmp[12];
        do { tmp[i++] = (WCHAR)(L'0' + v % 10); v /= 10; } while (v != 0);
        for (j = 0; j < i; j++) number[j] = tmp[i - 1 - j];
        number[i] = 0;
        RtlInitUnicodeString(&sub, number);
        InitializeObjectAttributes(&oa, &sub, OBJ_CASE_INSENSITIVE, adapters, NULL);
        if (!NT_SUCCESS(ZwOpenKey(&key, KEY_READ, &oa))) break;
        ZwClose(key);
    }

    last = PciDescLastBus();
    for (bus = 0; bus <= last; bus++, index++) {
        struct {
            CM_FULL_RESOURCE_DESCRIPTOR Full;
            PCIDESC_REGISTRY_INFO Info;
        } data;
        UNICODE_STRING sub;
        ULONG v = index, i = 0, j, length;
        WCHAR tmp[12];

        do { tmp[i++] = (WCHAR)(L'0' + v % 10); v /= 10; } while (v != 0);
        for (j = 0; j < i; j++) number[j] = tmp[i - 1 - j];
        number[i] = 0;
        RtlInitUnicodeString(&sub, number);
        InitializeObjectAttributes(&oa, &sub, OBJ_CASE_INSENSITIVE, adapters, NULL);
        if (!NT_SUCCESS(ZwCreateKey(&key, KEY_ALL_ACCESS, &oa, 0, NULL, REG_OPTION_VOLATILE, &disposition))) break;

        RtlZeroMemory(&data, sizeof(data));
        data.Full.InterfaceType = PCIBus;
        data.Full.BusNumber = bus;
        data.Full.PartialResourceList.Version = 1;
        data.Full.PartialResourceList.Revision = 1;
        length = FIELD_OFFSET(CM_FULL_RESOURCE_DESCRIPTOR, PartialResourceList.PartialDescriptors);
        if (bus == 0) {
            /* the first: one device-specific descriptor, PCI_REGISTRY_INFO */
            data.Full.PartialResourceList.Count = 1;
            data.Full.PartialResourceList.PartialDescriptors[0].Type = CmResourceTypeDeviceSpecific;
            data.Full.PartialResourceList.PartialDescriptors[0].u.DeviceSpecificData.DataSize =
                sizeof(PCIDESC_REGISTRY_INFO);
            data.Info.MajorRevision = 2;
            data.Info.MinorRevision = 1;
            data.Info.NoBuses = (UCHAR)(last + 1);
            data.Info.HardwareMechanism = 1;
            length = sizeof(CM_FULL_RESOURCE_DESCRIPTOR) + sizeof(PCIDESC_REGISTRY_INFO);
        }
        PciDescSetValue(key, L"Identifier", REG_SZ, L"PCI", sizeof(L"PCI"));
        PciDescSetValue(key, L"Configuration Data", REG_FULL_RESOURCE_DESCRIPTOR, &data, length);
        ZwClose(key);
    }
    ZwClose(adapters);
}

#endif /* PCIDESC_H */
