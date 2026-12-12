/* START_DEVICE resource-list helpers. Driver licence. */
#ifndef _IRQCAPTRES_H_
#define _IRQCAPTRES_H_

#ifndef CM_RESOURCE_INTERRUPT_MESSAGE
#define CM_RESOURCE_INTERRUPT_MESSAGE 0x0002
#endif

/* Decide whether START should try replacing its original line descriptors. */
#define IRQCAPT_KEEP_LINE 0
#define IRQCAPT_TRY_ISA 1
#define IRQCAPT_REQUIRE_ISA 2

static ULONG IrqCaptStartDecision(BOOLEAN Nt6, BOOLEAN Exclusive, BOOLEAN MsiOff,
                                  BOOLEAN ForceLine, BOOLEAN IrqOff, BOOLEAN IsaOff,
                                  BOOLEAN IsaOnly)
{
    /* Windows 2000 behaves like XP. ISA claiming was verified on a
       Windows 2000 SP4 APIC multiprocessor guest. */
    if (Nt6 || MsiOff || ForceLine || IrqOff || IsaOff || (Exclusive && !IsaOnly))
        return IRQCAPT_KEEP_LINE;
    return IsaOnly ? IRQCAPT_REQUIRE_ISA : IRQCAPT_TRY_ISA;
}

/* Locate the only line interrupt, keeping the size including any opaque tail. */
static PCM_PARTIAL_RESOURCE_DESCRIPTOR
IrqCaptFindLine(PCM_RESOURCE_LIST List, ULONG *Size, PCM_PARTIAL_RESOURCE_DESCRIPTOR *FirstMemory)
{
    PUCHAR next;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR line = NULL;
    ULONG i, j;

    *Size = 0;
    *FirstMemory = NULL;
    if (List == NULL) return NULL;
    next = (PUCHAR)List + FIELD_OFFSET(CM_RESOURCE_LIST, List);
    for (i = 0; i < List->Count; i++) {
        PCM_FULL_RESOURCE_DESCRIPTOR full = (PCM_FULL_RESOURCE_DESCRIPTOR)next;
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = full->PartialResourceList.PartialDescriptors;

        for (j = 0; j < full->PartialResourceList.Count; j++, d++) {
            if (d->Type == CmResourceTypeInterrupt && !(d->Flags & CM_RESOURCE_INTERRUPT_MESSAGE)) {
                if (line != NULL) return NULL;
                line = d;
            }
            if (d->Type == CmResourceTypeMemory && *FirstMemory == NULL) *FirstMemory = d;
        }
        next = (PUCHAR)d;
        if (j != 0 && d[-1].Type == CmResourceTypeDeviceSpecific) next += d[-1].u.DeviceSpecificData.DataSize;
    }
    *Size = (ULONG)(next - (PUCHAR)List);
    return line;
}

static BOOLEAN IrqCaptReplaceLine(PCM_RESOURCE_LIST List, ULONG Level, ULONG Vector, KAFFINITY Affinity)
{
    ULONG size;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR memory;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR d = IrqCaptFindLine(List, &size, &memory);

    if (d == NULL) return FALSE;
    d->Flags = CM_RESOURCE_INTERRUPT_LATCHED;
    d->ShareDisposition = CmResourceShareDeviceExclusive;
    d->u.Interrupt.Level = Level;
    d->u.Interrupt.Vector = Vector;
    d->u.Interrupt.Affinity = Affinity;
    return TRUE;
}

#endif
