/* irqcapt.h - Windows 2000 and later: the interrupt the PnP manager gave
   a ScsiPort adapter, for the miniport's MSI-X / MSI (msixcore.h)

   Copyright (c) 2026 ages2001
   License: the license of the driver it is part of (LICENSE in the repository root)

   ScsiPort connects the adapter's interrupt itself and never tells the
   miniport the vector. Its IRP_MJ_PNP entry gets a front end that keeps
   the translated interrupt of each IRP_MN_START_DEVICE before ScsiPort
   sees the IRP; ScsiPort calls HwFindAdapter while it handles that IRP,
   so the miniport takes the value there (IrqCaptTake). The PnP manager
   starts one device at a time. Include once, in a 2000/XP/x64 build. */

#ifndef _IRQCAPT_H_
#define _IRQCAPT_H_

static PDRIVER_DISPATCH g_IrqCaptOrigPnp;
static volatile BOOLEAN g_IrqCaptValid;
static ULONG g_IrqCaptVector;
static ULONG g_IrqCaptIrql;
static KAFFINITY g_IrqCaptAffinity;

static NTSTATUS NTAPI
IrqCaptPnpDispatch(IN PDEVICE_OBJECT Device, IN PIRP Irp)
{
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);

    if (sp->MinorFunction == IRP_MN_START_DEVICE &&
        sp->Parameters.StartDevice.AllocatedResourcesTranslated != NULL) {
        PCM_RESOURCE_LIST list = sp->Parameters.StartDevice.AllocatedResourcesTranslated;
        PCM_PARTIAL_RESOURCE_DESCRIPTOR pd;
        ULONG i;

        /* a PCI adapter's resources are one full descriptor */
        if (list->Count != 0) {
            pd = list->List[0].PartialResourceList.PartialDescriptors;
            for (i = 0; i < list->List[0].PartialResourceList.Count; i++, pd++) {
                if (pd->Type == CmResourceTypeInterrupt && !(pd->Flags & 0x0002)) {  /* not CM_RESOURCE_INTERRUPT_MESSAGE */
                    g_IrqCaptVector = pd->u.Interrupt.Vector;
                    g_IrqCaptIrql = pd->u.Interrupt.Level;
                    g_IrqCaptAffinity = pd->u.Interrupt.Affinity;
                    g_IrqCaptValid = TRUE;
                }
                if (pd->Type == CmResourceTypeDeviceSpecific) break;    /* data follows */
            }
        }
    }
    return g_IrqCaptOrigPnp(Device, Irp);
}

/* After ScsiPortInitialize */
static VOID
IrqCaptHook(IN PDRIVER_OBJECT Driver)
{
    if (Driver == NULL || Driver->MajorFunction[IRP_MJ_PNP] == NULL ||
        Driver->MajorFunction[IRP_MJ_PNP] == IrqCaptPnpDispatch) {
        return;
    }
    g_IrqCaptOrigPnp = Driver->MajorFunction[IRP_MJ_PNP];
    Driver->MajorFunction[IRP_MJ_PNP] = IrqCaptPnpDispatch;
}

/* In HwFindAdapter: the interrupt of the start in progress, once */
static BOOLEAN
IrqCaptTake(OUT PULONG Vector, OUT PULONG Irql)
{
    if (!g_IrqCaptValid) return FALSE;
    g_IrqCaptValid = FALSE;
    *Vector = g_IrqCaptVector;
    *Irql = g_IrqCaptIrql;
    return (BOOLEAN)(g_IrqCaptAffinity != 0);
}

#endif /* _IRQCAPT_H_ */
