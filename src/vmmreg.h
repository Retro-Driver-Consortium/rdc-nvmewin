/* vmmreg.h - Windows 9x: registry access from a SCSI miniport (.MPD)
   through the VMM registry services (int 20h VxDCall, jump form)

   Copyright (c) 2026 ages2001
   License: the license of the driver it is part of (LICENSE in the repository root)

   Used for what has to survive the .MPD being unloaded and loaded again
   by IOS when CONFIGMG stops and starts the adapter (issue #5: the memory
   BAR the HBA had when its registers last answered). Include once, from
   a Windows 9x build only. */

#ifndef _VMMREG_H_
#define _VMMREG_H_

#define VMM_HKEY_LOCAL_MACHINE  0x80000002UL
#define VMM_REG_BINARY          3UL

/* VMM services 0148h (_RegOpenKey), 0149h (_RegCloseKey), 014Ah
   (_RegCreateKey), 0151h (_RegQueryValueEx), 0152h (_RegSetValueEx):
   C calling convention; the jump form (80h in the high byte of the
   ordinal) returns straight to our caller, hence naked with no ret. */
#ifdef __GNUC__
#define VMM_VMM_JUMP(lo, hi) __asm__ volatile(".byte 0xCD, 0x20, " #lo ", " #hi ", 0x01, 0x00")
__attribute__((naked)) static ULONG __cdecl
VmmRegOpenKey(ULONG Key, PCHAR SubKey, PULONG Result) { VMM_VMM_JUMP(0x48, 0x81); }
__attribute__((naked)) static ULONG __cdecl
VmmRegCloseKey(ULONG Key) { VMM_VMM_JUMP(0x49, 0x81); }
__attribute__((naked)) static ULONG __cdecl
VmmRegCreateKey(ULONG Key, PCHAR SubKey, PULONG Result) { VMM_VMM_JUMP(0x4A, 0x81); }
__attribute__((naked)) static ULONG __cdecl
VmmRegQueryValueEx(ULONG Key, PCHAR Name, PULONG Reserved, PULONG Type, PVOID Data, PULONG Size) { VMM_VMM_JUMP(0x51, 0x81); }
__attribute__((naked)) static ULONG __cdecl
VmmRegSetValueEx(ULONG Key, PCHAR Name, ULONG Reserved, ULONG Type, PVOID Data, ULONG Size) { VMM_VMM_JUMP(0x52, 0x81); }
#else
#define VMM_VMM_JUMP(lo, hi) __asm int 0x20 __asm _emit lo __asm _emit hi __asm _emit 0x01 __asm _emit 0x00
static __declspec(naked) ULONG __cdecl
VmmRegOpenKey(ULONG Key, PCHAR SubKey, PULONG Result) { VMM_VMM_JUMP(0x48, 0x81) }
static __declspec(naked) ULONG __cdecl
VmmRegCloseKey(ULONG Key) { VMM_VMM_JUMP(0x49, 0x81) }
static __declspec(naked) ULONG __cdecl
VmmRegCreateKey(ULONG Key, PCHAR SubKey, PULONG Result) { VMM_VMM_JUMP(0x4A, 0x81) }
static __declspec(naked) ULONG __cdecl
VmmRegQueryValueEx(ULONG Key, PCHAR Name, PULONG Reserved, PULONG Type, PVOID Data, PULONG Size) { VMM_VMM_JUMP(0x51, 0x81) }
static __declspec(naked) ULONG __cdecl
VmmRegSetValueEx(ULONG Key, PCHAR Name, ULONG Reserved, ULONG Type, PVOID Data, ULONG Size) { VMM_VMM_JUMP(0x52, 0x81) }
#endif

/* "ABAR-bb-ssssssss": a value name per PCI function */
static VOID
VmmRegFunctionName(OUT PCHAR Name, IN PCHAR Prefix, IN ULONG Bus, IN ULONG Slot)
{
    static const CHAR hex[] = "0123456789ABCDEF";
    ULONG i = 0, k;
    while (Prefix[i] != 0) { Name[i] = Prefix[i]; i++; }
    Name[i++] = '-';
    Name[i++] = hex[(Bus >> 4) & 15];
    Name[i++] = hex[Bus & 15];
    Name[i++] = '-';
    for (k = 0; k < 8; k++) Name[i++] = hex[(Slot >> (28 - 4 * k)) & 15];
    Name[i] = 0;
}

/* HKLM\<SubKey>\<Name> as a 4-byte binary value; 0 when absent */
static ULONG
VmmRegGetUlong(IN PCHAR SubKey, IN PCHAR Name)
{
    ULONG key = 0, type = 0, value = 0, size = sizeof(ULONG);
    if (VmmRegOpenKey(VMM_HKEY_LOCAL_MACHINE, SubKey, &key) != 0) return 0;
    if (VmmRegQueryValueEx(key, Name, NULL, &type, &value, &size) != 0 || size != sizeof(ULONG)) value = 0;
    VmmRegCloseKey(key);
    return value;
}

static VOID
VmmRegSetUlong(IN PCHAR SubKey, IN PCHAR Name, IN ULONG Value)
{
    ULONG key = 0;
    if (VmmRegCreateKey(VMM_HKEY_LOCAL_MACHINE, SubKey, &key) != 0) return;
    VmmRegSetValueEx(key, Name, 0, VMM_REG_BINARY, &Value, sizeof(ULONG));
    VmmRegCloseKey(key);
}

#endif /* _VMMREG_H_ */
