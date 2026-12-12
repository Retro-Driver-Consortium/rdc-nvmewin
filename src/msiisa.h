/* SPDX-License-Identifier: MPL-2.0 */
/*
 * msiisa.h - reserve and listen on an ISA IRQ for ScsiPort on Windows
 * 2000, XP and Server 2003.
 *
 * Derived from msi4nt 1.1.0 (rdc-lib-msi4nt, src/include/msi4nt.h,
 * https://github.com/Retro-Driver-Consortium/rdc-lib-msi4nt),
 * Copyright (c) 2026 Retro Driver Consortium. Original author: Yeo Kheng
 * Meng. Licensed under the Mozilla Public License 2.0; the text is in
 * LICENSE-MPL next to this repository's LICENSE.
 *
 * Taken from msi4nt: MsgIrqpIsaDefault, MsgIrqpIsaOrder, MsgIrqpIsaReasons,
 * MsgIrqpIsaMadt, MsgIrqpIsaElcrValue, MsgIrqpIsaElcr, MsgIrqpIsaPirq,
 * MsgIrqpIsaAcpi, MsgIrqpRsdpIn, MsgIrqpAcpiTable, MsgIrqpIsaRegistry,
 * MsgIrqpIsaClaimLocked, MsgIrqpIsaReport, MsgIrqpIsaWithdrawReport,
 * MsgIrqpIsaReportItem, MsgIrqpIsaListenOn, MsgIrqpIsaListen and
 * MsgIrqpLineSound, MsgIrqpLe16, MsgIrqpLe32, MsgIrqpSumZero,
 * MsgIrqpMapPhys, MsgIrqpIsaFadt, MsgIrqpIsaPirqValue, MsgIrqpWideBytes,
 * MsgIrqpRegOpen, MsgIrqpRegChild, MsgIrqpMarkCm, MsgIrqpMarkIo and
 * MsgIrqpRegMark.
 * Adapted for ScsiPort: one driver-scope report for up to eight FDOs,
 * APIC-mode ISA inputs only, and a temporary interrupt object for listening.
 * ScsiPort connects the interrupt it will actually use.
 */
#ifndef _MSIISA_H_
#define _MSIISA_H_

#if (_WIN32_WINNT >= 0x500) || defined(MSIISA_HOST_TEST)

#define MSGIRQ_ISA_NOT_TRIED   0
#define MSGIRQ_ISA_CHOSEN      1
#define MSGIRQ_ISA_NEVER       2
#define MSGIRQ_ISA_SCI         3
#define MSGIRQ_ISA_OVERRIDE    4
#define MSGIRQ_ISA_LEVEL       5
#define MSGIRQ_ISA_CONFIGURED  6
#define MSGIRQ_ISA_POSSIBLE    7
#define MSGIRQ_ISA_PIRQ        8
#define MSGIRQ_ISA_CONFLICT    9
#define MSGIRQ_ISA_TRANSLATE   10
#define MSGIRQ_ISA_HELD        11
#define MSGIRQ_ISA_HEARD       12

#define MSGIRQ_ISA_SOURCE_FADT     0x01
#define MSGIRQ_ISA_SOURCE_MADT     0x02
#define MSGIRQ_ISA_SOURCE_ELCR     0x04
#define MSGIRQ_ISA_SOURCE_PIRQ     0x08
#define MSGIRQ_ISA_SOURCE_REGISTRY 0x10

#define MSIISA_SLOTS 8

typedef struct _MSIISA_RESULT {
    ULONG Irq;
    ULONG Vector;
    KIRQL Irql;
    KAFFINITY Affinity;
    ULONG Sources;
    UCHAR Reason[16];
    ULONG Detail[16];
} MSIISA_RESULT;

typedef struct _MSGIRQP_ISA_PICK {
    ULONG Sci;
    ULONG Sources;
    ULONG Configured;
    ULONG Possible;
    ULONG Override;
    ULONG Level;
    ULONG Pirq;
    ULONG Elcr;
    ULONG OverrideGsi[16];
    UCHAR PirqOffset[16];
    UCHAR Reason[16];
    ULONG Detail[16];
} MSGIRQP_ISA_PICK;


#define MSGIRQP_ISA_NEVER                                                  \
    ((1UL << 0) | (1UL << 1) | (1UL << 2) | (1UL << 8) | (1UL << 9) |    \
     (1UL << 12) | (1UL << 13) | (1UL << 14) | (1UL << 15))

/* The library's order (section 2.3). */
static const UCHAR MsgIrqpIsaDefault[] = { 10, 11, 5, 7, 6, 3, 4 };

/* The candidates in the order tried: the client's, or the library's for a
 * count of 0. FALSE for more than 7, an IRQ above 15, one of the never
 * set, or one listed twice. */
static BOOLEAN MsgIrqpIsaOrder(const UCHAR *Candidates, ULONG CandidateCount, UCHAR *Order,
                               ULONG *Count)
{
    ULONG seen = 0;
    ULONG k;

    if (CandidateCount > 7) {
        return FALSE;
    }
    if (CandidateCount == 0) {
        Candidates = MsgIrqpIsaDefault;
        CandidateCount = (ULONG)sizeof(MsgIrqpIsaDefault);
    }
    for (k = 0; k < CandidateCount; k++) {
        if (Candidates[k] > 15 || (MSGIRQP_ISA_NEVER & (1UL << Candidates[k])) ||
            (seen & (1UL << Candidates[k]))) {
            return FALSE;
        }
        seen |= 1UL << Candidates[k];
        Order[k] = Candidates[k];
    }
    *Count = CandidateCount;
    return TRUE;
}

static ULONG MsgIrqpLe16(const UCHAR *p)
{
    return (ULONG)p[0] | ((ULONG)p[1] << 8);
}

static ULONG MsgIrqpLe32(const UCHAR *p)
{
    return MsgIrqpLe16(p) | (MsgIrqpLe16(p + 2) << 16);
}

static VOID MsgIrqpIsaFadt(MSGIRQP_ISA_PICK *K, const UCHAR *T, ULONG Len)
{
    if (Len >= 48) {
        K->Sci = MsgIrqpLe16(T + 46);
        K->Sources |= MSGIRQ_ISA_SOURCE_FADT;
    }
}

/* The MADT's interrupt source overrides (ACPI 5.2.12.5): type 2, length
 * 10, bus at 2, source IRQ at 3, GSI at 4. */
static VOID MsgIrqpIsaMadt(MSGIRQP_ISA_PICK *K, const UCHAR *T, ULONG Len)
{
    ULONG off;
    ULONG el;
    ULONG src;
    ULONG gsi;

    if (Len < 44) return;
    K->Sources |= MSGIRQ_ISA_SOURCE_MADT;
    for (off = 44; off + 2 <= Len; off += el) {
        el = T[off + 1];
        if (el < 2 || el > Len - off) {
            break;
        }
        if (T[off] == 2 && el >= 10) {
            src = T[off + 3];
            gsi = MsgIrqpLe32(T + off + 4);
            if (src < 16) {
                K->Override |= 1UL << src;
                K->OverrideGsi[src] = gsi;
            }
            if (gsi < 16 && gsi != src) {
                K->Override |= 1UL << gsi;
                K->OverrideGsi[gsi] = gsi;
            }
        }
    }
}

/* ELCR1/ELCR2 as read (ICH9 datasheet 13.4.10-11). IRQ 0-2, 8 and 13
 * cannot be level; a set bit there, or FFh in both, means no ELCR. */
static VOID MsgIrqpIsaElcrValue(MSGIRQP_ISA_PICK *K, ULONG Low, ULONG High)
{
    K->Elcr = Low | (High << 8);
    if ((Low == 0xFF && High == 0xFF) || (Low & 0x07) != 0 || (High & 0x21) != 0) {
        return;
    }
    K->Level = K->Elcr;
    K->Sources |= MSGIRQ_ISA_SOURCE_ELCR;
}

static VOID MsgIrqpIsaPirqValue(MSGIRQP_ISA_PICK *K, const UCHAR *Bytes, ULONG Count, ULONG Base)
{
    ULONG k, irq;

    for (k = 0; k < Count; k++) {
        irq = Bytes[k] & 0x0F;
        if (!(Bytes[k] & 0x80) && (0xDEF8UL & (1UL << irq))) {
            K->Pirq |= 1UL << irq;
            K->PirqOffset[irq] = (UCHAR)(Base + k);
        }
    }
    K->Sources |= MSGIRQ_ISA_SOURCE_PIRQ;
}


/* Gives each IRQ the first reason that applies. */
static VOID MsgIrqpIsaReasons(MSGIRQP_ISA_PICK *K, BOOLEAN Override)
{
    ULONG k;
    ULONG bit;

    for (k = 0; k < 16; k++) {
        bit = 1UL << k;
        K->Reason[k] = MSGIRQ_ISA_NOT_TRIED;
        K->Detail[k] = 0;
        if (MSGIRQP_ISA_NEVER & bit) {
            K->Reason[k] = MSGIRQ_ISA_NEVER;
        } else if (K->Sci == k) {
            K->Reason[k] = MSGIRQ_ISA_SCI;
        } else if (K->Override & bit) {
            K->Reason[k] = MSGIRQ_ISA_OVERRIDE;
            K->Detail[k] = K->OverrideGsi[k];
        } else if (K->Level & bit) {
            K->Reason[k] = MSGIRQ_ISA_LEVEL;
            K->Detail[k] = K->Elcr;
        } else if (K->Configured & bit) {
            K->Reason[k] = MSGIRQ_ISA_CONFIGURED;
        } else if ((K->Possible & bit) && !Override) {
            K->Reason[k] = MSGIRQ_ISA_POSSIBLE;
        } else if (K->Pirq & bit) {
            K->Reason[k] = MSGIRQ_ISA_PIRQ;
            K->Detail[k] = K->PirqOffset[k];
        }
    }
}

#ifndef MSIISA_HOST_TEST

static BOOLEAN MsgIrqpSumZero(const UCHAR *p, ULONG n)
{
    UCHAR s = 0;

    while (n-- != 0) {
        s = (UCHAR)(s + *p++);
    }
    return (s == 0) ? TRUE : FALSE;
}

static PUCHAR MsgIrqpMapPhys(ULONGLONG Pa, ULONG Bytes)
{
    PHYSICAL_ADDRESS a;

    a.QuadPart = (LONGLONG)Pa;
    return (PUCHAR)MmMapIoSpace(a, Bytes, MmCached);
}

/* Finds the RSDP in [Pa, Pa + Bytes) (ACPI 5.2.5.1): 16-byte aligned,
 * "RSD PTR ", the first 20 bytes summing to zero. */
static BOOLEAN MsgIrqpRsdpIn(ULONGLONG Pa, ULONG Bytes, ULONG *Rsdt, ULONGLONG *Xsdt,
                             BOOLEAN *Short)
{
    static const UCHAR sig[8] = { 'R', 'S', 'D', ' ', 'P', 'T', 'R', ' ' };
    PUCHAR m;
    PUCHAR p;
    ULONG k;
    ULONG j;
    ULONG len;
    BOOLEAN found = FALSE;

    m = MsgIrqpMapPhys(Pa, Bytes);
    if (m == NULL) {
        *Short = TRUE;
        return FALSE;
    }
    for (k = 0; k + 20 <= Bytes && !found; k += 16) {
        p = m + k;
        for (j = 0; j < 8 && p[j] == sig[j]; j++) {
        }
        if (j < 8 || !MsgIrqpSumZero(p, 20)) {
            continue;
        }
        *Rsdt = MsgIrqpLe32(p + 16);
        *Xsdt = 0;
        if (p[15] >= 2 && k + 36 <= Bytes) {
            len = MsgIrqpLe32(p + 20);
            if (len >= 36 && len <= Bytes - k && MsgIrqpSumZero(p, len)) {
                *Xsdt = (ULONGLONG)MsgIrqpLe32(p + 24) | ((ULONGLONG)MsgIrqpLe32(p + 28) << 32);
            }
        }
        found = TRUE;
    }
    MmUnmapIoSpace(m, Bytes);
    return found;
}

/* A copy in pool of the table at Pa when its signature is Sig, its length
 * sane and its checksum good; NULL otherwise. *Short is set when a mapping
 * or the copy's pool could not be had: the table may be there, unread. */
static PUCHAR MsgIrqpAcpiTable(ULONGLONG Pa, const char *Sig, ULONG *Length, BOOLEAN *Short)
{
    PUCHAR h;
    PUCHAR t;
    PUCHAR copy;
    ULONG len;
    ULONG k;
    BOOLEAN match;

    if (Pa == 0) {
        return NULL;
    }
    h = MsgIrqpMapPhys(Pa, 36);
    if (h == NULL) {
        *Short = TRUE;
        return NULL;
    }
    match = (h[0] == (UCHAR)Sig[0] && h[1] == (UCHAR)Sig[1] && h[2] == (UCHAR)Sig[2] &&
             h[3] == (UCHAR)Sig[3]) ? TRUE : FALSE;
    len = MsgIrqpLe32(h + 4);
    MmUnmapIoSpace(h, 36);
    if (!match || len < 36 || len > 0x10000UL) {
        return NULL;
    }
    t = MsgIrqpMapPhys(Pa, len);
    if (t == NULL) {
        *Short = TRUE;
        return NULL;
    }
    copy = (PUCHAR)ExAllocatePoolWithTag(PagedPool, len, NVME_PDO_POOL_TAG);
    if (copy != NULL) {
        for (k = 0; k < len; k++) {
            copy[k] = t[k];
        }
    } else {
        *Short = TRUE;
    }
    MmUnmapIoSpace(t, len);
    if (copy != NULL && !MsgIrqpSumZero(copy, len)) {
        ExFreePool(copy);
        copy = NULL;
    }
    *Length = len;
    return copy;
}

/* Read the FADT SCI and MADT overrides. Fail if a table cannot be mapped. */
static BOOLEAN MsgIrqpIsaAcpi(MSGIRQP_ISA_PICK *K)
{
    PUCHAR bda;
    PUCHAR root;
    PUCHAR t;
    ULONG rsdt = 0;
    ULONGLONG xsdt = 0;
    ULONGLONG pa;
    ULONG ebda;
    ULONG len;
    ULONG tlen;
    ULONG step;
    ULONG n;
    ULONG k;
    BOOLEAN found = FALSE;
    BOOLEAN isShort = FALSE;

    bda = MsgIrqpMapPhys(0x40EUL, 2);
    if (bda == NULL) {
        return FALSE;
    }
    ebda = MsgIrqpLe16(bda) << 4;
    MmUnmapIoSpace(bda, 2);
    if (ebda >= 0x80000UL && ebda < 0xA0000UL) {
        found = MsgIrqpRsdpIn(ebda, 1024, &rsdt, &xsdt, &isShort);
    }
    if (!found) {
        isShort = FALSE;
        found = MsgIrqpRsdpIn(0xE0000UL, 0x20000UL, &rsdt, &xsdt, &isShort);
    }
    if (isShort) {
        return FALSE;
    }
    if (!found) {
        return TRUE;
    }
    root = NULL;
    step = 4;
    if (rsdt != 0) {
        root = MsgIrqpAcpiTable(rsdt, "RSDT", &len, &isShort);
    }
    if (root == NULL && xsdt != 0) {
        root = MsgIrqpAcpiTable(xsdt, "XSDT", &len, &isShort);
        step = 8;
    }
    if (root == NULL) {
        return (BOOLEAN)!isShort;
    }
    isShort = FALSE;                    /* an RSDT that was short, an XSDT that was read */
    n = (len - 36) / step;
    for (k = 0; k < n && !isShort; k++) {
        pa = MsgIrqpLe32(root + 36 + k * step);
        if (step == 8) {
            pa |= (ULONGLONG)MsgIrqpLe32(root + 40 + k * step) << 32;
        }
        t = MsgIrqpAcpiTable(pa, "FACP", &tlen, &isShort);
        if (t != NULL) {
            MsgIrqpIsaFadt(K, t, tlen);
            ExFreePool(t);
            continue;
        }
        t = MsgIrqpAcpiTable(pa, "APIC", &tlen, &isShort);
        if (t != NULL) {
            MsgIrqpIsaMadt(K, t, tlen);
            ExFreePool(t);
        }
    }
    ExFreePool(root);
    return (BOOLEAN)!isShort;
}

static VOID MsgIrqpIsaElcr(MSGIRQP_ISA_PICK *K)
{
    UCHAR low = READ_PORT_UCHAR((PUCHAR)(ULONG_PTR)0x4D0);
    UCHAR high = READ_PORT_UCHAR((PUCHAR)(ULONG_PTR)0x4D1);
    MsgIrqpIsaElcrValue(K, low, high);
}

/* Intel PCI-to-ISA bridge, with the additional PIRQE-H registers at 31.0. */
static VOID MsgIrqpIsaPirq(MSGIRQP_ISA_PICK *K)
{
    UCHAR h[12], bytes[4];
    ULONG dev, pass, base;

    for (dev = 0; dev < 32; dev++) {
        if (HalGetBusDataByOffset(PCIConfiguration, 0, dev, h, 0, sizeof(h)) != sizeof(h) ||
            MsgIrqpLe16(h) != 0x8086 || h[11] != 0x06 || h[10] != 0x01) continue;
        for (pass = 0; pass < (dev == 31 ? 2UL : 1UL); pass++) {
            base = pass ? 0x68 : 0x60;
            if (HalGetBusDataByOffset(PCIConfiguration, 0, dev, bytes, base, sizeof(bytes)) == sizeof(bytes)) {
                MsgIrqpIsaPirqValue(K, bytes, sizeof(bytes), base);
            }
        }
        return;
    }
}


#define MSGIRQP_REG_NAME_BYTES     600UL
#define MSGIRQP_REG_VALUE_BYTES    0x4000UL
#define MSGIRQP_REG_MAX_KEYS       4096UL

#ifndef OBJ_KERNEL_HANDLE
#define OBJ_KERNEL_HANDLE 0x00000200L
#endif


static ULONG MsgIrqpWideBytes(PCWSTR s)
{
    ULONG n = 0;

    while (s[n] != 0) {
        n++;
    }
    return n * sizeof(WCHAR);
}

static NTSTATUS MsgIrqpRegOpen(HANDLE Parent, PCWSTR Name, ULONG Bytes, HANDLE *Key)
{
    UNICODE_STRING u;
    OBJECT_ATTRIBUTES oa;

    u.Buffer = (PWSTR)Name;
    u.Length = (USHORT)Bytes;
    u.MaximumLength = (USHORT)Bytes;
    InitializeObjectAttributes(&oa, &u, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, Parent, NULL);
    *Key = NULL;
    return ZwOpenKey(Key, KEY_READ, &oa);
}

/* Opens the Index-th subkey of Parent (Name: MSGIRQP_REG_NAME_BYTES of
 * scratch). STATUS_NO_MORE_ENTRIES ends an enumeration. */
static NTSTATUS MsgIrqpRegChild(HANDLE Parent, ULONG Index, PUCHAR Name, HANDLE *Key)
{
    PKEY_BASIC_INFORMATION b = (PKEY_BASIC_INFORMATION)Name;
    ULONG got = 0;
    NTSTATUS ns;

    *Key = NULL;
    ns = ZwEnumerateKey(Parent, Index, KeyBasicInformation, b,
                             MSGIRQP_REG_NAME_BYTES, &got);
    if (!NT_SUCCESS(ns)) {
        return ns;
    }
    if (b->NameLength > MSGIRQP_REG_NAME_BYTES - FIELD_OFFSET(KEY_BASIC_INFORMATION, Name)) {
        return STATUS_UNSUCCESSFUL;
    }
    return MsgIrqpRegOpen(Parent, b->Name, b->NameLength, Key);
}

/* Mark raw interrupt levels and vectors below 16 in a CM_RESOURCE_LIST. */
static VOID MsgIrqpMarkCm(const UCHAR *Data, ULONG Bytes, ULONG *Mask)
{
    const CM_PARTIAL_RESOURCE_DESCRIPTOR *d;
    ULONG head = (ULONG)FIELD_OFFSET(CM_FULL_RESOURCE_DESCRIPTOR,
                                     PartialResourceList.PartialDescriptors);
    ULONG count;
    ULONG off;
    ULONG n;
    ULONG k;
    ULONG j;
    ULONG ds;
    ULONG iface;

    if (Bytes < FIELD_OFFSET(CM_RESOURCE_LIST, List)) {
        return;
    }
    count = MsgIrqpLe32(Data);
    off = FIELD_OFFSET(CM_RESOURCE_LIST, List);
    for (k = 0; k < count; k++) {
        if (Bytes - off < head) {
            return;
        }
        n = ((const CM_FULL_RESOURCE_DESCRIPTOR *)(Data + off))->PartialResourceList.Count;
        iface = (ULONG)((const CM_FULL_RESOURCE_DESCRIPTOR *)(Data + off))->InterfaceType;
        off += head;
        for (j = 0; j < n; j++) {
            if (Bytes - off < sizeof(CM_PARTIAL_RESOURCE_DESCRIPTOR)) {
                return;
            }
            d = (const CM_PARTIAL_RESOURCE_DESCRIPTOR *)(Data + off);
            off += sizeof(CM_PARTIAL_RESOURCE_DESCRIPTOR);
            if (d->Type == CmResourceTypeInterrupt && iface != (ULONG)Internal) {
                /* Internal: the HAL's own reservations, whose numbers are
                 * IDT vectors, not ISA inputs (record 05, section 2.3). */
                if (d->u.Interrupt.Level < 16) {
                    *Mask |= 1UL << d->u.Interrupt.Level;
                }
                if (d->u.Interrupt.Vector < 16) {
                    *Mask |= 1UL << d->u.Interrupt.Vector;
                }
            } else if (d->Type == CmResourceTypeDeviceSpecific) {
                ds = d->u.DeviceSpecificData.DataSize;
                if (ds > Bytes - off) {
                    return;
                }
                off += ds;
            }
        }
    }
}

/* Mark IRQ ranges within 0-15, including alternative requirements. */
static VOID MsgIrqpMarkIo(const UCHAR *Data, ULONG Bytes, ULONG *Mask)
{
    const IO_RESOURCE_DESCRIPTOR *d;
    ULONG head = (ULONG)FIELD_OFFSET(IO_RESOURCE_REQUIREMENTS_LIST, List);
    ULONG lhead = (ULONG)FIELD_OFFSET(IO_RESOURCE_LIST, Descriptors);
    ULONG lists;
    ULONG off;
    ULONG n;
    ULONG k;
    ULONG j;
    ULONG irq;
    ULONG iface;

    if (Bytes < head) {
        return;
    }
    lists = ((const IO_RESOURCE_REQUIREMENTS_LIST *)Data)->AlternativeLists;
    iface = (ULONG)((const IO_RESOURCE_REQUIREMENTS_LIST *)Data)->InterfaceType;
    off = head;
    for (k = 0; k < lists; k++) {
        if (Bytes - off < lhead) {
            return;
        }
        n = ((const IO_RESOURCE_LIST *)(Data + off))->Count;
        off += lhead;
        for (j = 0; j < n; j++) {
            if (Bytes - off < sizeof(IO_RESOURCE_DESCRIPTOR)) {
                return;
            }
            d = (const IO_RESOURCE_DESCRIPTOR *)(Data + off);
            off += sizeof(IO_RESOURCE_DESCRIPTOR);
            /* Only a range within the ISA IRQs names them: a requirement
             * for any interrupt (0-FFh) says nothing about one input. */
            if (d->Type == CmResourceTypeInterrupt && d->u.Interrupt.MaximumVector < 16 &&
                iface != (ULONG)Internal) {
                for (irq = d->u.Interrupt.MinimumVector;
                     irq <= d->u.Interrupt.MaximumVector && irq < 16; irq++) {
                    *Mask |= 1UL << irq;
                }
            }
        }
    }
}

/* One named value of Key, of the given type, into the marks. */
static VOID MsgIrqpRegMark(HANDLE Key, PCWSTR Name, ULONG Type, PUCHAR Buf, ULONG *Mask)
{
    PKEY_VALUE_PARTIAL_INFORMATION v = (PKEY_VALUE_PARTIAL_INFORMATION)Buf;
    UNICODE_STRING u;
    ULONG got = 0;
    ULONG room = MSGIRQP_REG_VALUE_BYTES - FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data);

    u.Buffer = (PWSTR)Name;
    u.Length = (USHORT)MsgIrqpWideBytes(Name);
    u.MaximumLength = u.Length;
    if (!NT_SUCCESS(ZwQueryValueKey(Key, &u, KeyValuePartialInformation, v,
                                           MSGIRQP_REG_VALUE_BYTES, &got)) ||
        v->Type != Type || v->DataLength > room) {
        return;
    }
    if (Type == REG_RESOURCE_LIST) {
        MsgIrqpMarkCm(v->Data, v->DataLength, Mask);
    } else {
        MsgIrqpMarkIo(v->Data, v->DataLength, Mask);
    }
}

/* The devnodes' configurations under Enum (section 2.3); the resource
 * map is not read. Returns FALSE when its scratch could not be allocated. */
static BOOLEAN MsgIrqpIsaRegistry(MSGIRQP_ISA_PICK *K)
{
    static const WCHAR enumPath[] = L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Enum";
    PUCHAR name;
    PUCHAR buf;
    HANDLE root;
    HANDLE k1;
    HANDLE k2;
    HANDLE k3;
    HANDLE sub;
    ULONG i;
    ULONG j;
    ULONG m;
    BOOLEAN read = FALSE;

    name = (PUCHAR)ExAllocatePoolWithTag(PagedPool, MSGIRQP_REG_NAME_BYTES, NVME_PDO_POOL_TAG);
    buf = (PUCHAR)ExAllocatePoolWithTag(PagedPool, MSGIRQP_REG_VALUE_BYTES, NVME_PDO_POOL_TAG);
    if (name == NULL || buf == NULL) {
        if (name != NULL) {
            ExFreePool(name);
        }
        if (buf != NULL) {
            ExFreePool(buf);
        }
        return FALSE;
    }
    if (NT_SUCCESS(MsgIrqpRegOpen(NULL, enumPath, MsgIrqpWideBytes(enumPath), &root))) {
        read = TRUE;
        for (i = 0; i < MSGIRQP_REG_MAX_KEYS; i++) {
            NTSTATUS ns = MsgIrqpRegChild(root, i, name, &k1);
            if (ns == STATUS_NO_MORE_ENTRIES) {
                break;
            }
            if (!NT_SUCCESS(ns)) {
                continue;
            }
            for (j = 0; j < MSGIRQP_REG_MAX_KEYS; j++) {
                ns = MsgIrqpRegChild(k1, j, name, &k2);
                if (ns == STATUS_NO_MORE_ENTRIES) {
                    break;
                }
                if (!NT_SUCCESS(ns)) {
                    continue;
                }
                for (m = 0; m < MSGIRQP_REG_MAX_KEYS; m++) {
                    ns = MsgIrqpRegChild(k2, m, name, &k3);
                    if (ns == STATUS_NO_MORE_ENTRIES) {
                        break;
                    }
                    if (!NT_SUCCESS(ns)) {
                        continue;
                    }
                    if (NT_SUCCESS(MsgIrqpRegOpen(k3, L"LogConf", 14, &sub))) {
                        MsgIrqpRegMark(sub, L"BootConfig", REG_RESOURCE_LIST, buf,
                                       &K->Configured);
                        MsgIrqpRegMark(sub, L"BasicConfigVector", REG_RESOURCE_REQUIREMENTS_LIST,
                                       buf, &K->Possible);
                        ZwClose(sub);
                    }
                    if (NT_SUCCESS(MsgIrqpRegOpen(k3, L"Control", 14, &sub))) {
                        MsgIrqpRegMark(sub, L"AllocConfig", REG_RESOURCE_LIST, buf,
                                       &K->Configured);
                        ZwClose(sub);
                    }
                    ZwClose(k3);
                }
                ZwClose(k2);
            }
            ZwClose(k1);
        }
        ZwClose(root);
    }
    if (read) {
        K->Sources |= MSGIRQ_ISA_SOURCE_REGISTRY;
    }
    ExFreePool(name);
    ExFreePool(buf);
    return TRUE;
}

#endif /* !MSIISA_HOST_TEST */

typedef struct _MSIISA_CLAIM {
    PDEVICE_OBJECT Device;
    BOOLEAN Kept;
    MSIISA_RESULT Result;
} MSIISA_CLAIM;

static MSIISA_CLAIM g_MsiIsaClaims[MSIISA_SLOTS];
static PDRIVER_OBJECT g_MsiIsaDriver;
static PEPROCESS g_MsiIsaSystemProcess;
static KEVENT g_MsiIsaLock;

typedef struct _MSIISA_REPORT {
    PCM_RESOURCE_LIST List;
    ULONG Size;
    BOOLEAN Conflict;
    NTSTATUS Status;
    KEVENT Done;
} MSIISA_REPORT;

static VOID MsgIrqpIsaReportWork(MSIISA_REPORT *Report)
{
    Report->Status = IoReportResourceForDetection(g_MsiIsaDriver, Report->List, Report->Size,
                                                  NULL, NULL, 0, &Report->Conflict);
}

static VOID NTAPI MsgIrqpIsaReportItem(PVOID Context)
{
    MSIISA_REPORT *report = (MSIISA_REPORT *)Context;
    MsgIrqpIsaReportWork(report);
    KeSetEvent(&report->Done, IO_NO_INCREMENT, FALSE);
}

/* Report the complete driver list, optionally omitting one slot. */
static NTSTATUS MsgIrqpIsaReport(const MSIISA_CLAIM *Omit, BOOLEAN *Conflict)
{
    union {
        CM_RESOURCE_LIST List;
        UCHAR Bytes[sizeof(CM_RESOURCE_LIST) + (MSIISA_SLOTS - 1) * sizeof(CM_PARTIAL_RESOURCE_DESCRIPTOR)];
    } buffer;
    PCM_RESOURCE_LIST list = &buffer.List;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR descriptors;
    MSIISA_REPORT report;
    WORK_QUEUE_ITEM item;
    ULONG i, count = 0;

    RtlZeroMemory(&buffer, sizeof(buffer));
    descriptors = (PCM_PARTIAL_RESOURCE_DESCRIPTOR)(buffer.Bytes +
                  FIELD_OFFSET(CM_RESOURCE_LIST, List[0].PartialResourceList.PartialDescriptors));
    for (i = 0; i < MSIISA_SLOTS; i++) {
        const MSIISA_CLAIM *claim = &g_MsiIsaClaims[i];
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d;

        if (claim == Omit || claim->Device == NULL) continue;
        d = &descriptors[count++];
        d->Type = CmResourceTypeInterrupt;
        d->ShareDisposition = CmResourceShareDeviceExclusive;
        d->Flags = CM_RESOURCE_INTERRUPT_LATCHED;
        d->u.Interrupt.Level = d->u.Interrupt.Vector = claim->Result.Irq;
        d->u.Interrupt.Affinity = (KAFFINITY)-1;
    }
    list->Count = (count != 0);
    list->List[0].InterfaceType = Isa;
    list->List[0].BusNumber = 0;
    list->List[0].PartialResourceList.Version = 1;
    list->List[0].PartialResourceList.Revision = 1;
    list->List[0].PartialResourceList.Count = count;
    report.List = list;
    report.Size = count != 0 ?
        (ULONG)((PUCHAR)descriptors - buffer.Bytes) + count * sizeof(*descriptors) :
        sizeof(*list);
    report.Conflict = FALSE;
    report.Status = STATUS_UNSUCCESSFUL;
    if (PsGetCurrentProcess() == g_MsiIsaSystemProcess) {
        MsgIrqpIsaReportWork(&report);
    } else {
        KeInitializeEvent(&report.Done, NotificationEvent, FALSE);
        ExInitializeWorkItem(&item, MsgIrqpIsaReportItem, &report);
        ExQueueWorkItem(&item, DelayedWorkQueue);
        KeWaitForSingleObject(&report.Done, Executive, KernelMode, FALSE, NULL);
    }
    *Conflict = report.Conflict;
    return report.Status;
}

static BOOLEAN MsgIrqpIsaWithdrawReport(MSIISA_CLAIM *Claim)
{
    BOOLEAN conflict;
    NTSTATUS status = MsgIrqpIsaReport(Claim, &conflict);

    /* On release, the report status is authoritative, as in msi4nt. */
    if (!NT_SUCCESS(status)) {
        Claim->Kept = TRUE;              /* CLAIM_KEPT for this boot */
        return FALSE;
    }
    Claim->Device = NULL;
    return TRUE;
}

static BOOLEAN MsgIrqpLineSound(ULONG Vector, KIRQL Irql)
{
    ULONG idt;

#if defined(_AMD64_) || defined(_M_AMD64_) || defined(_M_AMD64) || defined(_M_X64) || defined(__x86_64__)
    return MsixLineCheck(Vector, Irql, TRUE, &idt);
#else
    return MsixLineCheck(Vector, Irql, FALSE, &idt);
#endif
}

static BOOLEAN NTAPI MsgIrqpIsaListen(PKINTERRUPT Interrupt, PVOID Context)
{
    (VOID)Interrupt;
    ++*(volatile ULONG *)Context;
    return TRUE;
}

static UCHAR MsgIrqpIsaListenOn(const MSIISA_RESULT *Result, ULONG *Detail)
{
    PKINTERRUPT interrupt;
    LARGE_INTEGER wait;
    volatile ULONG heard = 0;
    NTSTATUS status;

    status = IoConnectInterrupt(&interrupt, MsgIrqpIsaListen, (PVOID)&heard, NULL,
                                Result->Vector, Result->Irql, Result->Irql,
                                Latched, FALSE, Result->Affinity, FALSE);
    if (!NT_SUCCESS(status)) {
        *Detail = (ULONG)status;
        return MSGIRQ_ISA_HELD;
    }
    wait.QuadPart = -5000000L;            /* 500 ms, in 100 ns units */
    KeDelayExecutionThread(KernelMode, FALSE, &wait);
    IoDisconnectInterrupt(interrupt);
    *Detail = heard;
    return heard ? MSGIRQ_ISA_HEARD : MSGIRQ_ISA_CHOSEN;
}

static BOOLEAN MsgIrqpIsaClaimLocked(PDEVICE_OBJECT Device, const UCHAR *Candidates,
                                     ULONG Count, MSGIRQP_ISA_PICK *Pick, MSIISA_RESULT *Result)
{
    MSIISA_CLAIM *claim = NULL;
    UCHAR order[7];
    ULONG i, k, irq, inUse = 0;
    BOOLEAN conflict, reported;
    NTSTATUS status;

    if (!MsgIrqpIsaOrder(Candidates, Count, order, &Count)) return FALSE;
    MsgIrqpIsaReasons(Pick, (BOOLEAN)(Candidates != NULL));
    for (i = 0; i < MSIISA_SLOTS; i++) {
        MSIISA_CLAIM *entry = &g_MsiIsaClaims[i];
        if (entry->Device != NULL) {
            /* PnP can send START to a device that is already started. */
            if (entry->Device == Device && !entry->Kept) {
                *Result = entry->Result;
                return TRUE;
            }
            inUse |= 1UL << entry->Result.Irq;
        } else if (claim == NULL) {
            claim = entry;
        }
    }
    if (claim == NULL) return FALSE;
    for (k = 0; k < Count; k++) {
        irq = order[k];
        if (Pick->Reason[irq] != MSGIRQ_ISA_NOT_TRIED) continue;
        if (inUse & (1UL << irq)) {
            Pick->Reason[irq] = MSGIRQ_ISA_HELD;
            continue;
        }
        Result->Irql = 0;
        Result->Affinity = 0;
        Result->Vector = HalGetInterruptVector(Isa, 0, irq, irq, &Result->Irql, &Result->Affinity);
        if (!Result->Affinity || !MsgIrqpLineSound(Result->Vector, Result->Irql)) {
            Pick->Reason[irq] = MSGIRQ_ISA_TRANSLATE;
            Pick->Detail[irq] = Result->Vector;
            continue;
        }
        claim->Device = Device;
        claim->Kept = FALSE;
        claim->Result.Irq = irq;
        status = MsgIrqpIsaReport(NULL, &conflict);
        reported = (BOOLEAN)NT_SUCCESS(status);
        if (reported && !conflict) {
            Pick->Reason[irq] = MsgIrqpIsaListenOn(Result, &Pick->Detail[irq]);
            if (Pick->Reason[irq] == MSGIRQ_ISA_CHOSEN) {
                Result->Irq = irq;
                Pick->Detail[irq] = Result->Vector;
                break;
            }
        } else {
            Pick->Reason[irq] = MSGIRQ_ISA_CONFLICT;
            Pick->Detail[irq] = (ULONG)status;
        }
        if (reported) {
            if (!MsgIrqpIsaWithdrawReport(claim)) break;
        } else {
            claim->Device = NULL;
            if (!conflict && status != STATUS_CONFLICTING_ADDRESSES) break;
        }
    }
    Result->Sources = Pick->Sources;
    for (i = 0; i < 16; i++) {
        Result->Reason[i] = Pick->Reason[i];
        Result->Detail[i] = Pick->Detail[i];
    }
    if (Result->Irq != 0 || claim->Kept) {
        if (claim->Kept) Result->Irq = claim->Result.Irq;
        claim->Result = *Result;
        if (!claim->Kept) return TRUE;
        Result->Irq = 0;
    }
    Result->Vector = 0;
    Result->Irql = 0;
    Result->Affinity = 0;
    return FALSE;
}

static VOID MsiIsaInitialize(PDRIVER_OBJECT Driver)
{
    g_MsiIsaDriver = Driver;
    g_MsiIsaSystemProcess = PsGetCurrentProcess();
    KeInitializeEvent(&g_MsiIsaLock, SynchronizationEvent, TRUE);
}

static BOOLEAN MsiIsaWithdraw(PDEVICE_OBJECT Device)
{
    BOOLEAN released = TRUE;
    ULONG i;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return FALSE;
    KeWaitForSingleObject(&g_MsiIsaLock, Executive, KernelMode, FALSE, NULL);
    for (i = 0; i < MSIISA_SLOTS; i++) {
        MSIISA_CLAIM *claim = &g_MsiIsaClaims[i];
        if (claim->Device == Device && (claim->Kept || !MsgIrqpIsaWithdrawReport(claim))) released = FALSE;
    }
    KeSetEvent(&g_MsiIsaLock, IO_NO_INCREMENT, FALSE);
    return released;
}

#ifndef MSIISA_HOST_TEST
static BOOLEAN MsiIsaClaim(PDEVICE_OBJECT Device, const UCHAR *Candidates, ULONG Count, MSIISA_RESULT *Result)
{
    MSGIRQP_ISA_PICK pick;
    BOOLEAN claimed = FALSE;

    RtlZeroMemory(Result, sizeof(*Result));
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return FALSE;
    RtlZeroMemory(&pick, sizeof(pick));
    pick.Sci = 0xFFFFFFFFUL;
    KeWaitForSingleObject(&g_MsiIsaLock, Executive, KernelMode, FALSE, NULL);
    if (MsgIrqpIsaAcpi(&pick) && MsgIrqpIsaRegistry(&pick)) {
        MsgIrqpIsaElcr(&pick);
        MsgIrqpIsaPirq(&pick);
        claimed = MsgIrqpIsaClaimLocked(Device, Candidates, Count, &pick, Result);
    }
    KeSetEvent(&g_MsiIsaLock, IO_NO_INCREMENT, FALSE);
    return claimed;
}
#endif

#endif /* Windows 2000+ or host test */
#endif /* _MSIISA_H_ */
