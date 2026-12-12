/* Interrupt capture shared by the PnP hook and miniport. Driver licence. */
#ifndef _IRQCAPTINFO_H_
#define _IRQCAPTINFO_H_

#define IRQCAPT_ROUTE_LINE 0
#define IRQCAPT_ROUTE_ISA  1
#define IRQCAPT_UNKNOWN_BDF 0xFFFFFFFFUL

typedef struct _IRQCAPT_INFO {
    ULONG Vector;
    ULONG Irql;
    ULONG_PTR Affinity;
    ULONG Route;
    ULONG RawLevel;
    UCHAR FirmwareLine;
    BOOLEAN Exclusive;
    BOOLEAN IsaOnly;
    BOOLEAN AllowNt6;
    ULONG Bus;
    ULONG Device;
    ULONG Function;
    ULONG IsaIrq;
    PVOID StartDevice;
} IRQCAPT_INFO, *PIRQCAPT_INFO;

#endif
