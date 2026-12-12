/*
 * Host tests for MSI-X, MSI and ISA IRQ claims.
 *
 * Copyright (c) 2026 Retro Driver Consortium. Original author: Yeo Kheng Meng.
 * SPDX-License-Identifier: MPL-2.0
 */

#include <stdio.h>
#include <string.h>

#include "shim.h"
#include "../../src/msixcore.h"
#include "isashim.h"
#include "../../src/msiisa.h"
#include "../../src/irqcaptres.h"

#define MSI_CAP 0x50
#define MSIX_CAP 0x70
#define PM_CAP 0x90
#define TEST_VECTOR 0x61
#define TABLE_ENTRIES 8
#define TABLE_OFFSET 0x20

typedef struct {
    ULONG MaskWrites;
    ULONG UnmaskWrites;
    ULONG LastValue;
} FAKE_INT_MASK;

typedef struct {
    UCHAR Config[256];
    ULONG Bar[TABLE_OFFSET / 4 + TABLE_ENTRIES * 4];
    FAKE_INT_MASK IntMask;
    ULONG Writes;
    BOOLEAN FailReads;
    BOOLEAN FailMsixControlRead;
    BOOLEAN RejectMsixUnmask;
    BOOLEAN RejectMsixDisable;
    BOOLEAN RejectMsiEnable;
    BOOLEAN IgnoreIntd;
} FAKE_PCI;

static ULONG currentCpu;
static unsigned checks, failures;
static USHORT Get16(FAKE_PCI *Pci, ULONG Offset);

#define CHECK(condition) do { \
    checks++; \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
        failures++; \
    } \
} while (0)

ULONG MsixApicBaseLow(VOID) { return 0xFEE00800UL; }
ULONG MsixApicBaseHigh(VOID) { return 0; }
ULONG MsixCpuidApicId(VOID) { return currentCpu + 3; }
BOOLEAN MsixCpuHasApic(VOID) { return TRUE; }

static ULONG CurrentCpu(VOID) { return currentCpu; }

static BOOLEAN ReadConfig(PVOID Context, ULONG Offset, PVOID Buffer, ULONG Length)
{
    FAKE_PCI *pci = (FAKE_PCI *)Context;

    if (pci->FailReads || Offset + Length > sizeof(pci->Config) ||
        (pci->FailMsixControlRead && Offset == MSIX_CAP + 2)) return FALSE;
    memcpy(Buffer, pci->Config + Offset, Length);
    return TRUE;
}

static BOOLEAN WriteConfig(PVOID Context, ULONG Offset, PVOID Buffer, ULONG Length)
{
    FAKE_PCI *pci = (FAKE_PCI *)Context;
    USHORT value;

    if (Offset + Length > sizeof(pci->Config)) return FALSE;
    if (Length == sizeof(value)) {
        memcpy(&value, Buffer, sizeof(value));
        if (pci->RejectMsixUnmask && Offset == MSIX_CAP + 2 &&
            (value & (MSIX_MSIX_ENABLE | MSIX_MSIX_FMASK)) == MSIX_MSIX_ENABLE) return FALSE;
        if (pci->RejectMsixDisable && Offset == MSIX_CAP + 2 && !(value & MSIX_MSIX_ENABLE) &&
            (Get16(pci, Offset) & MSIX_MSIX_ENABLE)) return FALSE;
        if (pci->RejectMsiEnable && Offset == MSI_CAP + 2 && (value & MSIX_MSI_ENABLE)) return FALSE;
        if (pci->IgnoreIntd && Offset == MSIX_CFG_COMMAND) {
            value = (USHORT)(value & ~MSIX_CMD_INTD);
            Buffer = &value;
        }
    }
    memcpy(pci->Config + Offset, Buffer, Length);
    pci->Writes++;
    return TRUE;
}


static USHORT Get16(FAKE_PCI *Pci, ULONG Offset)
{
    USHORT value;

    memcpy(&value, Pci->Config + Offset, sizeof(value));
    return value;
}

static ULONG Get32(FAKE_PCI *Pci, ULONG Offset)
{
    ULONG value;

    memcpy(&value, Pci->Config + Offset, sizeof(value));
    return value;
}

static VOID Set16(FAKE_PCI *Pci, ULONG Offset, USHORT Value)
{
    memcpy(Pci->Config + Offset, &Value, sizeof(Value));
}

static VOID Set32(FAKE_PCI *Pci, ULONG Offset, ULONG Value)
{
    memcpy(Pci->Config + Offset, &Value, sizeof(Value));
}

static VOID ResetPci(FAKE_PCI *Pci)
{
    memset(Pci, 0, sizeof(*Pci));
    Set16(Pci, MSIX_CFG_VENDOR, 0x1234);
    Set16(Pci, MSIX_CFG_COMMAND, MSIX_CMD_MSE | MSIX_CMD_BME);
    Set16(Pci, MSIX_CFG_STATUS, MSIX_STATUS_CAPLIST);
    Pci->Config[0x3C] = 11;
    Pci->Config[0x3D] = 1;
    Pci->Config[MSIX_CFG_CAPPTR] = MSI_CAP;
    Pci->Config[MSI_CAP] = MSIX_CAPID_MSI;
    Pci->Config[MSI_CAP + 1] = MSIX_CAP;
    Set16(Pci, MSI_CAP + 2, MSIX_MSI_64BIT | MSIX_MSI_PVM);
    Pci->Config[MSIX_CAP] = MSIX_CAPID_MSIX;
    Pci->Config[MSIX_CAP + 1] = PM_CAP;
    Set16(Pci, MSIX_CAP + 2, TABLE_ENTRIES - 1);
    Set32(Pci, MSIX_CAP + 4, TABLE_OFFSET);
    Pci->Config[PM_CAP] = MSIX_CAPID_PM;
}

static VOID Init(FAKE_PCI *Pci, PMSIX_STATE State, ULONG Allow)
{
    ResetPci(Pci);
    memset(State, 0, sizeof(*State));
    currentCpu = 0;
    State->Context = Pci;
    State->Read = ReadConfig;
    State->Write = WriteConfig;
    State->Table = Pci->Bar + TABLE_OFFSET / 4;
    State->CurrentCpu = CurrentCpu;
    MsixProbe(State, TEST_VECTOR, 5, FALSE, Allow);
}

static VOID ApplyIntMask(PVOID Context, BOOLEAN Masked)
{
    FAKE_PCI *pci = (FAKE_PCI *)Context;

    CHECK(!(Get16(pci, MSIX_CAP + 2) & MSIX_MSIX_ENABLE));
    if (Masked) {
        pci->IntMask.MaskWrites++;
        pci->IntMask.LastValue = 0xFFFFFFFFUL;
    } else {
        pci->IntMask.UnmaskWrites++;
        pci->IntMask.LastValue = 1;
    }
}

static VOID TestFallback(VOID)
{
    FAKE_PCI pci;
    MSIX_STATE s;

    Init(&pci, &s, MSIX_MODE_MSIX);
    CHECK(MsixArm(&s) == MSIX_MODE_MSIX);
    MsixModeChanged(&s, MSIX_MODE_NONE, TRUE, ApplyIntMask);
    CHECK(pci.IntMask.MaskWrites == 0 && pci.IntMask.UnmaskWrites == 0);
    CHECK(MsixFallBack(&s));
    CHECK(s.Mode == MSIX_MODE_MSI && s.Wanted == MSIX_MODE_MSI);
    CHECK(strcmp(MsixModeName(s.Mode), "MSI") == 0);
    MsixModeChanged(&s, MSIX_MODE_MSIX, FALSE, ApplyIntMask);
    CHECK(pci.IntMask.UnmaskWrites == 1 && pci.IntMask.MaskWrites == 0 && pci.IntMask.LastValue == 1);

    CHECK(!MsixFallBack(&s));
    CHECK(s.Mode == MSIX_MODE_NONE && s.Wanted == MSIX_MODE_NONE);
    MsixModeChanged(&s, MSIX_MODE_MSI, FALSE, ApplyIntMask);
    CHECK(pci.IntMask.UnmaskWrites == 1 && pci.IntMask.MaskWrites == 0);

    Init(&pci, &s, MSIX_MODE_MSIX);
    CHECK(MsixArm(&s) == MSIX_MODE_MSIX && MsixFallBack(&s));
    MsixModeChanged(&s, MSIX_MODE_MSIX, TRUE, ApplyIntMask);
    CHECK(pci.IntMask.MaskWrites == 1 && pci.IntMask.UnmaskWrites == 0 &&
          pci.IntMask.LastValue == 0xFFFFFFFFUL);

    Init(&pci, &s, MSIX_MODE_MSIX);
    CHECK(MsixArm(&s) == MSIX_MODE_MSIX);
    s.MsiCap = 0;
    CHECK(!MsixFallBack(&s) && s.Mode == MSIX_MODE_NONE);
    MsixModeChanged(&s, MSIX_MODE_MSIX, TRUE, ApplyIntMask);
    CHECK(pci.IntMask.MaskWrites == 1 && pci.IntMask.UnmaskWrites == 0);
}

static VOID TestArmFailure(VOID)
{
    FAKE_PCI pci;
    MSIX_STATE s;

    Init(&pci, &s, MSIX_MODE_MSIX);
    pci.RejectMsixUnmask = TRUE;
    CHECK(MsixArm(&s) == MSIX_MODE_MSI && s.Wanted == MSIX_MODE_MSI);
    CHECK(!(Get16(&pci, MSIX_CAP + 2) & MSIX_MSIX_ENABLE));
    CHECK(Get16(&pci, MSI_CAP + 2) & MSIX_MSI_ENABLE);
    MsixModeChanged(&s, MSIX_MODE_NONE, TRUE, ApplyIntMask);
    MsixModeChanged(&s, MSIX_MODE_NONE, FALSE, ApplyIntMask);
    CHECK(pci.IntMask.MaskWrites == 1 && pci.IntMask.UnmaskWrites == 1 && pci.IntMask.LastValue == 1);

    Init(&pci, &s, MSIX_MODE_MSI);
    pci.RejectMsiEnable = TRUE;
    CHECK(MsixArm(&s) == MSIX_MODE_NONE && s.Wanted == MSIX_MODE_NONE);
    CHECK(!(Get16(&pci, MSI_CAP + 2) & MSIX_MSI_ENABLE));
    CHECK(!(Get16(&pci, MSIX_CFG_COMMAND) & MSIX_CMD_INTD));
    MsixModeChanged(&s, MSIX_MODE_NONE, TRUE, ApplyIntMask);
    CHECK(pci.IntMask.MaskWrites == 0 && pci.IntMask.UnmaskWrites == 0);

    Init(&pci, &s, MSIX_MODE_MSIX);
    pci.RejectMsixUnmask = TRUE;
    pci.RejectMsixDisable = TRUE;
    s.HoldMasked = TRUE;
    CHECK(MsixArm(&s) == MSIX_MODE_MSIX && !s.HoldMasked);
    CHECK(Get16(&pci, MSIX_CAP + 2) & MSIX_MSIX_ENABLE);
    CHECK(!(Get16(&pci, MSI_CAP + 2) & MSIX_MSI_ENABLE));
    MsixModeChanged(&s, MSIX_MODE_NONE, TRUE, ApplyIntMask);
    CHECK(pci.IntMask.MaskWrites == 0 && pci.IntMask.UnmaskWrites == 0);
}

static VOID TestLostConfig(VOID)
{
    FAKE_PCI pci;
    MSIX_STATE s;

    Init(&pci, &s, MSIX_MODE_MSIX);
    CHECK(s.PmCap == PM_CAP && s.TableEntries == TABLE_ENTRIES && s.TableOffset == TABLE_OFFSET);
    CHECK(MsixArm(&s) == MSIX_MODE_MSIX);
    CHECK(MsixStillArmed(&s));
    Set16(&pci, MSIX_CAP + 2, MSIX_MSIX_ENABLE | MSIX_MSIX_FMASK | (TABLE_ENTRIES - 1));
    CHECK(!MsixStillArmed(&s));
    pci.FailMsixControlRead = TRUE;
    CHECK(!MsixResync(&s, FALSE, ApplyIntMask) && s.Mode == MSIX_MODE_MSIX);
    CHECK(MsixFallBack(&s) && s.Mode == MSIX_MODE_MSIX && s.Wanted == MSIX_MODE_MSIX);
    MsixDisarm(&s);
    CHECK(s.Mode == MSIX_MODE_MSIX);
    MsixModeChanged(&s, MSIX_MODE_MSIX, TRUE, ApplyIntMask);
    CHECK(pci.IntMask.MaskWrites == 0 && pci.IntMask.UnmaskWrites == 0);
    pci.FailMsixControlRead = FALSE;
    CHECK(MsixResync(&s, FALSE, ApplyIntMask) && s.Mode == MSIX_MODE_NONE);
    CHECK(pci.IntMask.UnmaskWrites == 1 && !(Get16(&pci, MSIX_CAP + 2) & MSIX_MSIX_ENABLE));
    CHECK(MsixArm(&s) == MSIX_MODE_MSIX);
    ResetPci(&pci);
    CHECK(MsixResync(&s, TRUE, ApplyIntMask));
    CHECK(s.Mode == MSIX_MODE_NONE && s.Wanted == MSIX_MODE_MSIX && pci.Writes == 0);
    CHECK(pci.IntMask.MaskWrites == 1);
    CHECK(MsixArm(&s) == MSIX_MODE_MSIX);
    CHECK((Get16(&pci, MSIX_CAP + 2) & (MSIX_MSIX_ENABLE | MSIX_MSIX_FMASK)) == MSIX_MSIX_ENABLE);
    CHECK(s.Table[0] == 0xFEE03000UL && s.Table[1] == 0 && s.Table[2] == TEST_VECTOR);
    CHECK(Get16(&pci, MSIX_CFG_COMMAND) & MSIX_CMD_INTD);
    CHECK(MsixStillArmed(&s));
    Set16(&pci, MSIX_CFG_COMMAND, 0xFFFF);
    CHECK(!MsixStillArmed(&s));
    memset(pci.Config, 0xFF, sizeof(pci.Config));
    CHECK(!MsixStillArmed(&s));

    Init(&pci, &s, MSIX_MODE_MSI);
    CHECK(MsixArm(&s) == MSIX_MODE_MSI && MsixStillArmed(&s));
    ResetPci(&pci);
    CHECK(MsixResync(&s, FALSE, ApplyIntMask));
    CHECK(s.Mode == MSIX_MODE_NONE && s.Wanted == MSIX_MODE_MSI && pci.Writes == 0);
    CHECK(pci.IntMask.MaskWrites == 0 && pci.IntMask.UnmaskWrites == 0);
    CHECK(MsixArm(&s) == MSIX_MODE_MSI && MsixStillArmed(&s));
    CHECK(Get16(&pci, MSI_CAP + 2) & MSIX_MSI_ENABLE);
    CHECK(Get32(&pci, MSI_CAP + 4) == 0xFEE03000UL && Get32(&pci, MSI_CAP + 8) == 0);
    CHECK(Get16(&pci, MSI_CAP + 12) == TEST_VECTOR && Get32(&pci, MSI_CAP + 16) == 0xFFFFFFFEUL);
    CHECK(Get16(&pci, MSIX_CFG_COMMAND) & MSIX_CMD_INTD);
    Set32(&pci, MSI_CAP + 4, 0xFEE04000UL);
    CHECK(!MsixStillArmed(&s));
    Set32(&pci, MSI_CAP + 4, s.ArmedAddress);
    Set32(&pci, MSI_CAP + 8, 1);
    CHECK(!MsixStillArmed(&s));
    Set32(&pci, MSI_CAP + 8, 0);
    Set16(&pci, MSI_CAP + 12, TEST_VECTOR + 1);
    CHECK(!MsixStillArmed(&s));
    Set16(&pci, MSI_CAP + 12, TEST_VECTOR);
    Set16(&pci, MSIX_CFG_COMMAND, MSIX_CMD_MSE | MSIX_CMD_BME);
    CHECK(!MsixStillArmed(&s));
    Set16(&pci, MSIX_CFG_COMMAND, MSIX_CMD_MSE | MSIX_CMD_BME | MSIX_CMD_INTD);
    pci.FailReads = TRUE;
    CHECK(!MsixStillArmed(&s));
    pci.FailReads = FALSE;
    memset(pci.Config, 0xFF, sizeof(pci.Config));
    CHECK(!MsixStillArmed(&s));
}

static VOID TestAffinity(VOID)
{
    FAKE_PCI pci;
    MSIX_STATE s;
    ULONG i, writes;

    Init(&pci, &s, MSIX_MODE_MSIX);
    s.Affinity = 0x2;
    writes = pci.Writes;
    CHECK(MsixArm(&s) == MSIX_MODE_NONE && s.Deferred && s.Wanted == MSIX_MODE_MSIX);
    CHECK(pci.Writes == writes && s.Table[0] == 0);
    currentCpu = (ULONG)(sizeof(s.Affinity) * 8);
    CHECK(MsixArm(&s) == MSIX_MODE_NONE && s.Deferred && pci.Writes == writes);
    s.TargetApicId = 7;
    s.TargetKnown = TRUE;
    CHECK(MsixArm(&s) == MSIX_MODE_MSIX && !s.Deferred);
    CHECK(s.ApicId == 7 && s.Table[0] == 0xFEE07000UL);

    Init(&pci, &s, MSIX_MODE_MSIX);
    s.Affinity = 0x2;
    currentCpu = 0;
    CHECK(MsixArm(&s) == MSIX_MODE_NONE && s.Deferred);
    currentCpu = 1;
    CHECK(MsixArm(&s) == MSIX_MODE_MSIX && !s.Deferred);
    CHECK(s.ApicId == 4 && s.Table[0] == 0xFEE04000UL);

    Init(&pci, &s, MSIX_MODE_MSIX);
    s.Affinity = 0x2;
    writes = pci.Writes;
    CHECK(MsixArm(&s) == MSIX_MODE_NONE && s.Deferred);
    for (i = 0; i < 99; i++) {
        CHECK(MsixArm(&s) == MSIX_MODE_NONE && !MsixDeferredExpired(&s, 100000));
    }
    CHECK(s.Deferred && s.Wanted == MSIX_MODE_MSIX);
    CHECK(MsixDeferredExpired(&s, 100000));
    CHECK(!s.Deferred && s.Wanted == MSIX_MODE_NONE && s.Mode == MSIX_MODE_NONE);
    CHECK(!MsixDeferredExpired(&s, 100000) && pci.Writes == writes);
}

static VOID TestMsi32(VOID)
{
    FAKE_PCI pci;
    MSIX_STATE s;

    Init(&pci, &s, MSIX_MODE_MSI);
    Set16(&pci, MSI_CAP + 2, MSIX_MSI_PVM);
    Set16(&pci, MSI_CAP + 10, 0xABCD);
    Set32(&pci, MSI_CAP + 16, 0x12345678UL);
    MsixProbe(&s, TEST_VECTOR, 5, FALSE, MSIX_MODE_MSI);
    CHECK(MsixArm(&s) == MSIX_MODE_MSI && MsixStillArmed(&s));
    CHECK(Get32(&pci, MSI_CAP + 4) == 0xFEE03000UL && Get16(&pci, MSI_CAP + 8) == TEST_VECTOR);
    CHECK(Get16(&pci, MSI_CAP + 10) == 0xABCD && Get32(&pci, MSI_CAP + 12) == 0xFFFFFFFEUL);
    CHECK(Get32(&pci, MSI_CAP + 16) == 0x12345678UL);
}

static VOID TestDisarm(VOID)
{
    FAKE_PCI pci;
    MSIX_STATE s;

    Init(&pci, &s, MSIX_MODE_MSIX);
    CHECK(MsixArm(&s) == MSIX_MODE_MSIX && !(s.Table[3] & MSIX_VCTRL_MASK));
    MsixDisarm(&s);
    CHECK(s.Mode == MSIX_MODE_NONE && s.Wanted == MSIX_MODE_MSIX);
    CHECK(!(Get16(&pci, MSIX_CAP + 2) & MSIX_MSIX_ENABLE));
    CHECK(s.Table[3] & MSIX_VCTRL_MASK);
    CHECK(!(Get16(&pci, MSIX_CFG_COMMAND) & MSIX_CMD_INTD));
    CHECK(MsixArm(&s) == MSIX_MODE_MSIX);
    MsixToIntx(&s);
    CHECK(s.Mode == MSIX_MODE_NONE && s.Wanted == MSIX_MODE_NONE);
}

static VOID TestIntd(VOID)
{
    FAKE_PCI pci;
    MSIX_STATE s;

    Init(&pci, &s, MSIX_MODE_MSIX);
    s.HoldMasked = TRUE;
    CHECK(MsixArm(&s) == MSIX_MODE_MSIX && (s.Table[3] & MSIX_VCTRL_MASK));
    CHECK(MsixStillArmed(&s));
    Set16(&pci, MSIX_CFG_COMMAND, MSIX_CMD_MSE | MSIX_CMD_BME);
    CHECK(!MsixStillArmed(&s));
    MsixUnmask(&s);
    CHECK(Get16(&pci, MSIX_CFG_COMMAND) & MSIX_CMD_INTD);
    CHECK(!s.HoldMasked && !(s.Table[3] & MSIX_VCTRL_MASK));
    CHECK(s.Table[7] & MSIX_VCTRL_MASK);

    Init(&pci, &s, MSIX_MODE_MSIX);
    pci.IgnoreIntd = TRUE;
    MsixProbe(&s, TEST_VECTOR, 5, FALSE, MSIX_MODE_MSIX);
    CHECK(!s.IntdCapable && MsixArm(&s) == MSIX_MODE_MSIX && MsixStillArmed(&s));
    CHECK(!(Get16(&pci, MSIX_CFG_COMMAND) & MSIX_CMD_INTD));
    CHECK(MsixFallBack(&s) && s.Mode == MSIX_MODE_MSI && MsixStillArmed(&s));
    CHECK(!(Get16(&pci, MSIX_CFG_COMMAND) & MSIX_CMD_INTD));
    s.NoLine = TRUE;
    MsixProbe(&s, TEST_VECTOR, 5, FALSE, MSIX_MODE_MSIX);
    CHECK(s.Wanted == MSIX_MODE_NONE);
}

static VOID TestWatchdog(VOID)
{
    ULONG last = 0xFFFFFFFFUL;

    CHECK(!MsixWatchdogMissed(MSIX_MODE_MSIX, TRUE, 0, &last) && last == 0);
    CHECK(MsixWatchdogMissed(MSIX_MODE_MSIX, TRUE, 0, &last));
    CHECK(!MsixWatchdogMissed(MSIX_MODE_MSI, FALSE, 0, &last));
    CHECK(!MsixWatchdogMissed(MSIX_MODE_MSI, FALSE, 2, &last) && last == 2);
    CHECK(MsixWatchdogMissed(MSIX_MODE_NONE, TRUE, 3, &last) && last == 3);
}

static BOOLEAN ReadPeers(PVOID Context, ULONG Bus, ULONG Device, ULONG Function, PUCHAR H)
{
    UCHAR *lines = (UCHAR *)Context;
    ULONG index = Bus * 32 + Device;

    if (Function != 0 || index >= 40) return FALSE;
    memset(H, 0, 0x40);
    H[0] = 0x86;
    H[0x0E] = index == 1 || index == 2 ? (UCHAR)index : 0;    /* endpoints, PCI and CardBus bridges */
    H[0x3C] = lines[index];
    H[0x3D] = 1;
    return TRUE;
}

static ULONG MapPeer(PVOID Context, ULONG Bus, UCHAR Line)
{
    (VOID)Context;
    return Bus + Line;
}

static VOID TestPeers(VOID)
{
    UCHAR lines[40];

    memset(lines, 0xFF, sizeof(lines));
    lines[3] = 20;
    CHECK(!MsixLineSharedMap(ReadPeers, lines, 0, 3, 0, 20, 11, NULL, NULL));
    lines[1] = 20;
    CHECK(MsixLineSharedMap(ReadPeers, lines, 0, 3, 0, 20, 11, NULL, NULL));
    lines[1] = 0;
    lines[2] = 11;
    CHECK(MsixLineSharedMap(ReadPeers, lines, 0, 3, 0, 20, 11, NULL, NULL));
    lines[2] = 0xFF;
    CHECK(!MsixLineSharedMap(ReadPeers, lines, 0, 3, 0, 20, 11, NULL, NULL));
    lines[39] = 21;
    CHECK(!MsixLineSharedMap(ReadPeers, lines, 0, 3, 0, 20, 11, NULL, NULL));
    lines[39] = 20;
    CHECK(MsixLineSharedMap(ReadPeers, lines, 0, 3, 0, 20, 11, NULL, NULL));
    lines[39] = 19;
    CHECK(MsixLineSharedMap(ReadPeers, lines, 0, 3, 0, 20, 20, MapPeer, NULL));
    CHECK(!MsixLineSharedMap(ReadPeers, lines, 0, 3, 0, 0, 11, NULL, NULL));
    CHECK(!MsixLineSharedMap(ReadPeers, lines, 0, 3, 0, 20, 0xFF, NULL, NULL));
    CHECK(MsixLineSharedMap(ReadPeers, lines, 0, 3, 0, 0, 0xFF, NULL, NULL));
    lines[39] = 20;
    CHECK(MsixLineSharedMap(ReadPeers, lines, 0, 3, 0, 20, 0, NULL, NULL));
    lines[39] = 11;
    CHECK(MsixLineSharedMap(ReadPeers, lines, 0, 3, 0, 0xFF, 11, NULL, NULL));
}

static VOID TestOwnLineAllowed(VOID)
{
    /* Pass the raw scan result, including when the probe would skip the scan. */
    CHECK(MsixOwnLineAllowed(TRUE, FALSE, FALSE, TRUE));      /* ISA */
    CHECK(MsixOwnLineAllowed(TRUE, FALSE, TRUE, TRUE));
    CHECK(MsixOwnLineAllowed(FALSE, TRUE, TRUE, TRUE));       /* MSI=2 */
    CHECK(MsixOwnLineAllowed(FALSE, FALSE, TRUE, FALSE));
    CHECK(!MsixOwnLineAllowed(FALSE, FALSE, TRUE, TRUE));
    CHECK(!MsixOwnLineAllowed(FALSE, FALSE, FALSE, FALSE));
    CHECK(!MsixOwnLineAllowed(FALSE, FALSE, FALSE, TRUE));
    CHECK(MsixOwnLineAllowed(FALSE, TRUE, FALSE, TRUE));      /* non-exclusive with MSI=2 */
}

static VOID TestStartDecision(VOID)
{
    ULONG flags, expected;

    for (flags = 0; flags < 128; flags++) {
        expected = IRQCAPT_KEEP_LINE;
        if ((flags & 0x3D) == 0) {
            if (flags & 0x40) expected = IRQCAPT_REQUIRE_ISA;
            else if (!(flags & 0x02)) expected = IRQCAPT_TRY_ISA;
        }
        CHECK(IrqCaptStartDecision(!!(flags & 1), !!(flags & 2), !!(flags & 4),
                                   !!(flags & 8), !!(flags & 16), !!(flags & 32), !!(flags & 64)) == expected);
    }
}

static VOID TestIsaPicker(VOID)
{
    static const UCHAR defaults[] = { 10, 11, 5, 7, 6, 3, 4 };
    static const UCHAR preferred[] = { 4, 10, 3 };
    static const UCHAR forbidden[] = { 12 };
    static const UCHAR duplicate[] = { 4, 4 };
    static const ULONG never = 0xF307;
    UCHAR fadt[48], madt[54], pirq[] = { 0x83, 3, 2, 0x8B };
    UCHAR order[7];
    ULONG count, irq;
    MSGIRQP_ISA_PICK pick;

    memset(&pick, 0, sizeof(pick));
    memset(fadt, 0, sizeof(fadt));
    memset(madt, 0, sizeof(madt));
    pick.Sci = 0xFFFFFFFF;
    MsgIrqpIsaReasons(&pick, FALSE);
    for (irq = 0; irq < 16; irq++) {
        CHECK(pick.Reason[irq] == ((never & (1UL << irq)) ? MSGIRQ_ISA_NEVER : MSGIRQ_ISA_NOT_TRIED));
    }
    fadt[46] = 10;
    MsgIrqpIsaFadt(&pick, fadt, sizeof(fadt));
    madt[44] = 2;
    madt[45] = 10;
    madt[47] = 4;
    madt[48] = 5;
    MsgIrqpIsaMadt(&pick, madt, sizeof(madt));
    MsgIrqpIsaElcrValue(&pick, 0x80, 0);
    MsgIrqpIsaPirqValue(&pick, pirq, sizeof(pirq), 0x60);
    pick.Configured = 1UL << 11;
    pick.Possible = (1UL << 6) | (1UL << 11);
    MsgIrqpIsaReasons(&pick, FALSE);
    CHECK(pick.Reason[10] == MSGIRQ_ISA_SCI);
    CHECK(pick.Reason[4] == MSGIRQ_ISA_OVERRIDE && pick.Detail[4] == 5);
    CHECK(pick.Reason[5] == MSGIRQ_ISA_OVERRIDE && pick.Detail[5] == 5);
    CHECK(pick.Reason[7] == MSGIRQ_ISA_LEVEL && pick.Detail[7] == 0x80);
    CHECK(pick.Reason[3] == MSGIRQ_ISA_PIRQ && pick.Detail[3] == 0x61);
    CHECK(pick.Reason[11] == MSGIRQ_ISA_CONFIGURED);
    CHECK(pick.Reason[6] == MSGIRQ_ISA_POSSIBLE);
    CHECK(pick.Sources == (MSGIRQ_ISA_SOURCE_FADT | MSGIRQ_ISA_SOURCE_MADT |
                           MSGIRQ_ISA_SOURCE_ELCR | MSGIRQ_ISA_SOURCE_PIRQ));
    MsgIrqpIsaReasons(&pick, TRUE);
    CHECK(pick.Reason[11] == MSGIRQ_ISA_CONFIGURED && pick.Reason[6] == MSGIRQ_ISA_NOT_TRIED);

    memset(&pick, 0, sizeof(pick));
    MsgIrqpIsaElcrValue(&pick, 0xFF, 0xFF);
    CHECK(!pick.Level && !pick.Sources);
    MsgIrqpIsaElcrValue(&pick, 0x01, 0x08);
    CHECK(!pick.Level && !pick.Sources);
    MsgIrqpIsaElcrValue(&pick, 0x80, 0x20);
    CHECK(!pick.Level && !pick.Sources);
    MsgIrqpIsaElcrValue(&pick, 0, 0x08);
    CHECK(pick.Level == 0x800 && pick.Sources == MSGIRQ_ISA_SOURCE_ELCR);
    CHECK(MsgIrqpIsaOrder(NULL, 0, order, &count) && count == sizeof(defaults) &&
          !memcmp(order, defaults, sizeof(defaults)));
    CHECK(MsgIrqpIsaOrder(preferred, sizeof(preferred), order, &count) && count == sizeof(preferred) &&
          !memcmp(order, preferred, sizeof(preferred)));
    CHECK(!MsgIrqpIsaOrder(forbidden, sizeof(forbidden), order, &count));
    CHECK(!MsgIrqpIsaOrder(duplicate, sizeof(duplicate), order, &count));
}

static BOOLEAN TestClaim(PDEVICE_OBJECT Device, const UCHAR *Order, ULONG Count, MSIISA_RESULT *Result)
{
    MSGIRQP_ISA_PICK pick;

    memset(&pick, 0, sizeof(pick));
    memset(Result, 0, sizeof(*Result));
    pick.Sci = 0xFFFFFFFF;
    return MsgIrqpIsaClaimLocked(Device, Order, Count, &pick, Result);
}

static VOID TestIsaClaims(VOID)
{
    static const UCHAR order[] = { 10, 11, 7, 6, 5 };
    static const UCHAR next[] = { 5, 4 };
    static const UCHAR kept[] = { 4, 3 };
    static const UCHAR retry[] = { 3 };
    static const UCHAR afterKept[] = { 3, 5 };
    MSIISA_RESULT result;
    ULONG before, listens;
    KAFFINITY affinity;
    KIRQL irql;

    report_shape_ok = TRUE;
    current_process = &system_process;
    MsiIsaInitialize(&isa_driver);
    current_process = &caller_process;
    reject_report = 10;
    heard_irq = 11;
    held_irq = 7;
    pic_irq = 6;
    CHECK(TestClaim(&isa_device[0], order, sizeof(order), &result));
    CHECK(result.Vector == HalGetInterruptVector(Isa, 0, 5, 5, &irql, &affinity));
    CHECK(result.Irq == 5 && result.Irql == irql && result.Affinity == affinity);
    CHECK(result.Reason[10] == MSGIRQ_ISA_CONFLICT);
    CHECK(result.Reason[11] == MSGIRQ_ISA_HEARD && result.Detail[11] == 1);
    CHECK(result.Reason[7] == MSGIRQ_ISA_HELD);
    CHECK(result.Reason[6] == MSGIRQ_ISA_TRANSLATE && result.Detail[6] == 0x36);
    CHECK(result.Reason[5] == MSGIRQ_ISA_CHOSEN && result.Detail[5] == result.Vector);
    CHECK(report_calls == 7 && queued_reports == 7 && listen_calls == 3 && disconnect_calls == 2);
    CHECK(report_sizes[1] == 1 && report_sizes[2] == 0 && report_sizes[3] == 1 && report_sizes[4] == 0);
    CHECK(report_count == 1 && report_irqs[0] == 5);
    CHECK(TestClaim(&isa_device[0], order, sizeof(order), &result) && result.Irq == 5 && report_calls == 7);

    CHECK(TestClaim(&isa_device[1], next, sizeof(next), &result));
    CHECK(result.Irq == 4 && result.Reason[5] == MSGIRQ_ISA_HELD);
    CHECK(report_count == 2 && report_irqs[0] == 5 && report_irqs[1] == 4);
    CHECK(MsiIsaWithdraw(&isa_device[0]) && report_count == 1 && report_irqs[0] == 4);
    fail_report = report_calls + 1;
    CHECK(!MsiIsaWithdraw(&isa_device[1]) && report_count == 1 && report_irqs[0] == 4);
    CHECK(TestClaim(&isa_device[2], kept, sizeof(kept), &result) && result.Irq == 3);
    CHECK(result.Reason[4] == MSGIRQ_ISA_HELD);
    reject_report = 4;
    CHECK(MsiIsaWithdraw(&isa_device[2]) && report_count == 1 && report_irqs[0] == 4);
    reject_report = 0;
    before = report_calls;
    fail_report = before + 1;
    fail_report_again = before + 2;
    CHECK(!TestClaim(&isa_device[2], retry, sizeof(retry), &result));
    CHECK(report_calls == before + 1 && report_count == 1 && report_irqs[0] == 4);
    fail_report_again = 0;
    CHECK(TestClaim(&isa_device[3], retry, sizeof(retry), &result) && result.Irq == 3);
    CHECK(MsiIsaWithdraw(&isa_device[3]));

    /* A successful report with Conflict set must restore the previous list. */
    reject_report = 3;
    before = report_calls;
    listens = listen_calls;
    CHECK(!TestClaim(&isa_device[2], retry, sizeof(retry), &result));
    CHECK(result.Irq == 0 && result.Reason[3] == MSGIRQ_ISA_CONFLICT &&
          result.Detail[3] == (ULONG)STATUS_SUCCESS && listen_calls == listens);
    CHECK(report_calls == before + 2 && report_count == 1 && report_irqs[0] == 4);
    reject_report = 0;

    /* An IRQ heard during the listen is kept if its withdrawal fails. */
    heard_irq = 3;
    before = report_calls;
    fail_report = before + 2;
    CHECK(!TestClaim(&isa_device[2], retry, sizeof(retry), &result));
    CHECK(result.Irq == 0 && result.Reason[3] == MSGIRQ_ISA_HEARD && result.Detail[3] == 1);
    CHECK(report_calls == before + 2 && report_count == 2 && report_irqs[0] == 3 && report_irqs[1] == 4);
    CHECK(TestClaim(&isa_device[3], afterKept, sizeof(afterKept), &result));
    CHECK(result.Irq == 5 && result.Reason[3] == MSGIRQ_ISA_HELD && report_calls == before + 3);
    CHECK(report_count == 3 && report_irqs[0] == 3 && report_irqs[1] == 4 && report_irqs[2] == 5);
    CHECK(MsiIsaWithdraw(&isa_device[3]));
    CHECK(report_shape_ok);
}

static VOID TestReplaceLine(VOID)
{
    union {
        CM_RESOURCE_LIST ResourceList;
        UCHAR Bytes[FIELD_OFFSET(CM_RESOURCE_LIST, List[0].PartialResourceList.PartialDescriptors) +
                    4 * sizeof(CM_PARTIAL_RESOURCE_DESCRIPTOR) + 7];
    } buffer;
    PCM_RESOURCE_LIST list = &buffer.ResourceList;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR d, memory;
    UCHAR original[sizeof(buffer.Bytes)];
    ULONG size, i;

    memset(&buffer, 0, sizeof(buffer));
    list->Count = 1;
    list->List[0].PartialResourceList.Count = 4;
    d = (PCM_PARTIAL_RESOURCE_DESCRIPTOR)(buffer.Bytes +
        FIELD_OFFSET(CM_RESOURCE_LIST, List[0].PartialResourceList.PartialDescriptors));
    d[0].Type = CmResourceTypeMemory;
    d[0].u.Memory.Start.QuadPart = 0xA0000000;
    d[0].u.Memory.Length = 4096;
    d[1].Type = CmResourceTypeInterrupt;
    d[1].Flags = 0;
    d[1].u.Interrupt.Vector = 20;
    d[2].Type = CmResourceTypeInterrupt;
    d[2].Flags = CM_RESOURCE_INTERRUPT_MESSAGE;
    d[2].u.Interrupt.Vector = 52;
    d[3].Type = CmResourceTypeDeviceSpecific;
    d[3].u.DeviceSpecificData.DataSize = 7;
    for (i = 0; i < 7; i++) ((PUCHAR)(d + 4))[i] = (UCHAR)(0x80 + i);
    memcpy(original, buffer.Bytes, sizeof(original));

    CHECK(IrqCaptFindLine(list, &size, &memory) == &d[1] && size == sizeof(original) && memory == &d[0]);
    CHECK(IrqCaptReplaceLine(list, 5, 0x6A, 2));
    CHECK(d[1].Flags == CM_RESOURCE_INTERRUPT_LATCHED && d[1].ShareDisposition == CmResourceShareDeviceExclusive);
    CHECK(d[1].u.Interrupt.Level == 5 && d[1].u.Interrupt.Vector == 0x6A && d[1].u.Interrupt.Affinity == 2);
    i = (ULONG)((PUCHAR)&d[1] - buffer.Bytes);
    CHECK(!memcmp(buffer.Bytes, original, i));
    i += sizeof(*d);
    CHECK(!memcmp(buffer.Bytes + i, original + i, sizeof(original) - i));
    d[2].Flags = 0;
    CHECK(!IrqCaptReplaceLine(list, 5, 0x6A, 2) && d[2].u.Interrupt.Vector == 52);
}

static VOID TestIsaFallback(VOID)
{
    FAKE_PCI pci;
    MSIX_STATE s;

    Init(&pci, &s, MSIX_MODE_MSIX);
    s.NoLine = TRUE;
    CHECK(MsixArm(&s) == MSIX_MODE_MSIX);
    CHECK(MsixFallBack(&s) && s.Mode == MSIX_MODE_MSI);
    CHECK(!MsixFallBack(&s) && s.Mode == MSIX_MODE_NONE);
    CHECK(Get16(&pci, MSIX_CFG_COMMAND) & MSIX_CMD_INTD);
    Init(&pci, &s, MSIX_MODE_MSI);
    s.NoLine = TRUE;
    CHECK(MsixArm(&s) == MSIX_MODE_MSI);
    MsixDisarm(&s);
    CHECK(Get16(&pci, MSIX_CFG_COMMAND) & MSIX_CMD_INTD);
}

int main(void)
{
    TestFallback();
    TestArmFailure();
    TestLostConfig();
    TestAffinity();
    TestMsi32();
    TestDisarm();
    TestIntd();
    TestWatchdog();
    TestPeers();
    TestOwnLineAllowed();
    TestStartDecision();
    TestIsaPicker();
    TestIsaClaims();
    TestReplaceLine();
    TestIsaFallback();
    printf("msitest: %u checks, %u failures\n", checks, failures);
    return (int)failures;
}
