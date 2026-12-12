/*
 * CM_RESOURCE_LIST shapes and the WDM calls exercised by msiisa.h.
 *
 * Copyright (c) 2026 Retro Driver Consortium. Original author: Yeo Kheng Meng.
 * SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef MSI_ISA_SHIM_H
#define MSI_ISA_SHIM_H

#define NTAPI
#define FIELD_OFFSET(Type, Field) offsetof(Type, Field)
#define RtlZeroMemory(Buffer, Size) memset(Buffer, 0, Size)
#define NT_SUCCESS(Status) ((Status) >= 0)
#define STATUS_SUCCESS 0
#define STATUS_UNSUCCESSFUL (-1)
#define STATUS_CONFLICTING_ADDRESSES (-2)
#define IO_NO_INCREMENT 0
#define PASSIVE_LEVEL 0
#define Executive 0
#define KernelMode 0
#define Latched 1
#define NotificationEvent 0
#define SynchronizationEvent 1
#define DelayedWorkQueue 0
#define Isa 1
#define CmResourceTypeInterrupt 2
#define CmResourceTypeMemory 3
#define CmResourceTypeDeviceSpecific 5
#define CmResourceShareDeviceExclusive 1
#define CM_RESOURCE_INTERRUPT_LATCHED 1

typedef int32_t NTSTATUS;
typedef UCHAR KIRQL;
typedef int *PDEVICE_OBJECT, *PDRIVER_OBJECT, *PEPROCESS, *PKINTERRUPT;
typedef int KEVENT;
typedef union {
    int64_t QuadPart;
} LARGE_INTEGER, *PLARGE_INTEGER;

typedef struct {
    UCHAR Type;
    UCHAR ShareDisposition;
    USHORT Flags;
    union {
        struct {
            ULONG Level;
            ULONG Vector;
            KAFFINITY Affinity;
        } Interrupt;
        struct {
            LARGE_INTEGER Start;
            ULONG Length;
        } Memory;
        struct {
            ULONG DataSize;
            ULONG Reserved1;
            ULONG Reserved2;
        } DeviceSpecificData;
    } u;
} CM_PARTIAL_RESOURCE_DESCRIPTOR, *PCM_PARTIAL_RESOURCE_DESCRIPTOR;

typedef struct {
    ULONG InterfaceType;
    ULONG BusNumber;
    struct {
        USHORT Version;
        USHORT Revision;
        ULONG Count;
        CM_PARTIAL_RESOURCE_DESCRIPTOR PartialDescriptors[1];
    } PartialResourceList;
} CM_FULL_RESOURCE_DESCRIPTOR, *PCM_FULL_RESOURCE_DESCRIPTOR;

typedef struct {
    ULONG Count;
    CM_FULL_RESOURCE_DESCRIPTOR List[1];
} CM_RESOURCE_LIST, *PCM_RESOURCE_LIST;

typedef struct {
    VOID (*Routine)(PVOID);
    PVOID Context;
} WORK_QUEUE_ITEM;

typedef BOOLEAN (*PKSERVICE_ROUTINE)(PKINTERRUPT, PVOID);

static int isa_driver, isa_device[4], system_process, caller_process, isa_interrupt;
static PEPROCESS current_process;
static ULONG reject_report, fail_report, fail_report_again, heard_irq, held_irq, pic_irq;
static ULONG report_count, report_irqs[16], report_calls, queued_reports, translated_irq;
static ULONG report_sizes[16];
static ULONG listen_calls, disconnect_calls;
static KIRQL translated_irql;
static PKSERVICE_ROUTINE listen_routine;
static PVOID listen_context;
static BOOLEAN report_shape_ok;
static KIRQL fake_irql;

static KIRQL KeGetCurrentIrql(VOID)
{
    return fake_irql;
}

static PEPROCESS PsGetCurrentProcess(VOID)
{
    return current_process;
}

static VOID KeInitializeEvent(KEVENT *Event, int Type, BOOLEAN State)
{
    (VOID)Type;
    *Event = State;
}

static NTSTATUS KeWaitForSingleObject(KEVENT *Event, int Reason, int Mode, BOOLEAN Alertable, PLARGE_INTEGER Wait)
{
    (VOID)Reason;
    (VOID)Mode;
    (VOID)Alertable;
    (VOID)Wait;
    return *Event ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

static VOID KeSetEvent(KEVENT *Event, int Increment, BOOLEAN Wait)
{
    (VOID)Increment;
    (VOID)Wait;
    *Event = TRUE;
}

static VOID ExInitializeWorkItem(WORK_QUEUE_ITEM *Item, VOID (*Routine)(PVOID), PVOID Context)
{
    Item->Routine = Routine;
    Item->Context = Context;
}

static VOID ExQueueWorkItem(WORK_QUEUE_ITEM *Item, int Queue)
{
    PEPROCESS previous = current_process;

    (VOID)Queue;
    queued_reports++;
    current_process = &system_process;
    Item->Routine(Item->Context);
    current_process = previous;
}

static ULONG HalGetInterruptVector(int Interface, ULONG Bus, ULONG Level, ULONG Vector,
                                   KIRQL *Irql, KAFFINITY *Affinity)
{
    if (Interface != Isa || Bus != 0 || Level != Vector) return 0;
    translated_irq = Level;
    *Affinity = 1;
#if defined(_AMD64_) || defined(_M_AMD64_) || defined(_M_AMD64) || defined(_M_X64) || defined(__x86_64__)
    translated_irql = 6;
#else
    translated_irql = 5;
#endif
    *Irql = translated_irql;
    return (Level == pic_irq ? 0x30 : 0x60) + Level;
}

static NTSTATUS IoReportResourceForDetection(PDRIVER_OBJECT Driver, PCM_RESOURCE_LIST List, ULONG Size,
                                             PDEVICE_OBJECT Device, PCM_RESOURCE_LIST DeviceList,
                                             ULONG DeviceSize, BOOLEAN *Conflict)
{
    ULONG i, count = 0;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR d;

    report_calls++;
    if (current_process != &system_process || Driver != &isa_driver || Device || DeviceList || DeviceSize) {
        report_shape_ok = FALSE;
    }
    if (report_calls == fail_report || report_calls == fail_report_again) return STATUS_UNSUCCESSFUL;

    d = (PCM_PARTIAL_RESOURCE_DESCRIPTOR)((PUCHAR)List +
        FIELD_OFFSET(CM_RESOURCE_LIST, List[0].PartialResourceList.PartialDescriptors));
    if (List->Count) {
        count = List->List[0].PartialResourceList.Count;
        if (List->Count != 1 || List->List[0].InterfaceType != Isa || List->List[0].BusNumber != 0 ||
            Size != (ULONG)((PUCHAR)d - (PUCHAR)List) + count * sizeof(*d)) report_shape_ok = FALSE;
    } else if (Size < FIELD_OFFSET(CM_RESOURCE_LIST, List)) {
        report_shape_ok = FALSE;
    }
    report_count = count;
    if (report_calls < 16) report_sizes[report_calls] = count;
    *Conflict = FALSE;
    for (i = 0; i < count; i++, d++) {
        if (d->Type != CmResourceTypeInterrupt || d->ShareDisposition != CmResourceShareDeviceExclusive ||
            d->Flags != CM_RESOURCE_INTERRUPT_LATCHED || d->u.Interrupt.Level != d->u.Interrupt.Vector ||
            d->u.Interrupt.Affinity != (KAFFINITY)-1) report_shape_ok = FALSE;
        report_irqs[i] = d->u.Interrupt.Level;
        if (report_irqs[i] == reject_report) *Conflict = TRUE;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS IoConnectInterrupt(PKINTERRUPT *Interrupt, PKSERVICE_ROUTINE Routine, PVOID Context,
                                   PVOID Lock, ULONG Vector, KIRQL Irql, KIRQL SyncIrql,
                                   int Mode, BOOLEAN Share, KAFFINITY Affinity, BOOLEAN Floating)
{
    listen_calls++;
    if (Lock || Vector != 0x60 + translated_irq || Irql != translated_irql || Irql != SyncIrql ||
        Mode != Latched || Share || Affinity != 1 || Floating) return STATUS_UNSUCCESSFUL;
    if (translated_irq == held_irq) return STATUS_CONFLICTING_ADDRESSES;
    *Interrupt = &isa_interrupt;
    listen_routine = Routine;
    listen_context = Context;
    return STATUS_SUCCESS;
}

static VOID IoDisconnectInterrupt(PKINTERRUPT Interrupt)
{
    if (Interrupt == &isa_interrupt) disconnect_calls++;
}

static NTSTATUS KeDelayExecutionThread(int Mode, BOOLEAN Alertable, PLARGE_INTEGER Interval)
{
    if (Mode != KernelMode || Alertable || Interval->QuadPart != -5000000) report_shape_ok = FALSE;
    if (translated_irq == heard_irq) listen_routine(&isa_interrupt, listen_context);
    return STATUS_SUCCESS;
}

#endif
