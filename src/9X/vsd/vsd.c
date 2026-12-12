/*
 * vsd.c - NVMEWVSD.VXD, the IOS vendor-supplied driver of Windows 98 SE, Me
 * and 95 that lets large requests reach the NVMe miniport whole (README.md,
 * "Large requests on Windows 98 SE, Me and 95").
 *
 * On a physical DCB whose port is nvmewin it inserts a calldown entry
 * above SCSIPORT.PDR that demands everything SCSIPORT.PDR demanded but
 * DCB_dmd_phys_sgd, so IOS's criteria routine no longer cuts a request at
 * 512 KiB or 17 runs; in exchange it builds the physical list SCSIPORT.PDR
 * walks at IOR_sgd_lin_phys for every request that carries data (section
 * 4), and puts the IOR's fields back in a callback.
 *
 * Context: IOS calls the AER and the request routine at its own times
 * (the request routine possibly at interrupt time, as every IOS layer's);
 * those paths never wait, allocate or take a lock. No file-scope static
 * anywhere (the 98 DDK's LINK 5.12 mislinks Watcom's static-symbol
 * records, section 6.1); the data lives in vsd_data.c. Where a comment
 * below names Stor98, it records what xHCI98 read with that miniport.
 *
 * Copyright (c) 2026 Retro Driver Consortium. Original author: Yeo Kheng Meng.
 * SPDX-License-Identifier: BSD-3-Clause; see LICENSE at the top of the repository.
 *
 * From xHCI98's S98VSD.VXD, version 3.6.0.0
 * (https://github.com/yeokm1/xhci98, src/vsd/vsd.c, commit
 * 044021d0178de83f8c6b0818bc3aa1ecc10cc2f5). This layer claims NVMEWIN.
 * "Record 30" is xHCI98's design record for the layer
 * (docs/contributing/design/30-win9x-large-requests-vsd.md there); a
 * section with no record named is its.
 */

#include "vsd.h"
#include <stddef.h>
#ifdef VSD_DEBUGCON
#include <conio.h>
#endif

/* VMM's _CopyPageTable and IOS's IOS_Register, both C-callable (cdecl):
 * the int 20h call with the service's dword (vsd_vmm.h), which VMM
 * patches into a direct call on first use. C cannot emit a dynalink, so
 * these two are byte sequences; the parameters are ordinary C ones. */
ULONG VsdCopyPageTable(ULONG page, ULONG npages, ULONG *ptes, ULONG flags);
#pragma aux VsdCopyPageTable = 0xcd 0x20 0x61 0x00 0x01 0x00 \
        parm caller [] value [eax] modify [eax ecx edx];

void VsdIosRegister(DRP *drp);
#pragma aux VsdIosRegister = 0xcd 0x20 0x07 0x00 0x10 0x00 \
        parm caller [] modify [eax ecx edx];

/* Win9x runs on one CPU. Serialize short state transitions with IOS's
 * callbacks and timer notifications at interrupt time. */
ULONG VsdIrqSave(void);
#pragma aux VsdIrqSave = "pushfd" "cli" "pop eax" value [eax] modify exact [eax];
void VsdIrqRestore(ULONG flags);
#pragma aux VsdIrqRestore = "push eax" "popfd" parm [eax] modify exact [];
void VsdDiagTick(void);

#ifdef VSD_DEBUGCON
/* The qemu build's text to QEMU's debug console (section 4.9). */
void VsdPut(const char *s)
{
    while (*s) {
        outp(0xE9, *s++);
    }
}

void VsdHex(ULONG v)
{
    const char *d = "0123456789abcdef";
    int i;

    for (i = 28; i >= 0; i -= 4) {
        outp(0xE9, d[(v >> i) & 0xF]);
    }
}

void VsdLine(const char *what, ULONG a, ULONG b)
{
    VsdPut("NVMEWVSD: ");
    VsdPut(what);
    VsdPut(" ");
    VsdHex(a);
    VsdPut(" ");
    VsdHex(b);
    VsdPut("\r\n");
}

void VsdChain(DCB *dcb)
{
    DCB_cd_entry *cd;

    for (cd = (DCB_cd_entry *)dcb->DCB_cmn.DCB_ptr_cd; cd != NULL;
         cd = (DCB_cd_entry *)cd->DCB_cd_next) {
        VsdLine("chain lgn/flags", cd->DCB_cd_lgn, cd->DCB_cd_flags);
    }
}
#define VSD_LINE(w, a, b)   VsdLine((w), (ULONG)(a), (ULONG)(b))
#define VSD_CHAIN(d)        VsdChain(d)
#else
#define VSD_LINE(w, a, b)   ((void)0)
#define VSD_CHAIN(d)        ((void)0)
#endif

/* ---- the AER (section 3.3) --------------------------------------------- */

/* 1 when the DCB's chain already holds this layer's entry. */
int VsdClaimed(DCB *dcb)
{
    DCB_cd_entry *cd;

    for (cd = (DCB_cd_entry *)dcb->DCB_cmn.DCB_ptr_cd; cd != NULL;
         cd = (DCB_cd_entry *)cd->DCB_cd_next) {
        if (cd->DCB_cd_io_address == (PVOID)VsdRequest) {
            return 1;
        }
    }
    return 0;
}

void VsdConfig(AEP_dcb_config *aep, DCB *dcb)
{
    ISP_calldown_insert isp;
    ULONG flags;
    int why;

    why = VsdClaimTest(dcb->DCB_port_name, dcb->DCB_cmn.DCB_device_flags,
                       dcb->DCB_cmn.DCB_dmd_flags, dcb->DCB_max_xfer_len);
    if (why != VSD_CLAIM) {
        VsdCounts.Left[why]++;
        VSD_LINE("left dcb/why", dcb, why);
        VSD_LINE("left port", *(ULONG *)&dcb->DCB_port_name[0],
                 *(ULONG *)&dcb->DCB_port_name[4]);
        return;
    }
    if (VsdClaimed(dcb)) {
        return;
    }
    isp.ISP_i_cd_hdr.ISP_func = ISP_INSERT_CALLDOWN;
    isp.ISP_i_cd_hdr.ISP_result = 0;
    isp.ISP_i_cd_flags = dcb->DCB_cmn.DCB_dmd_flags & ~DCB_dmd_phys_sgd;
    isp.ISP_i_cd_dcb = (ULONG)dcb;
    isp.ISP_i_cd_req = (PVOID)VsdRequest;
    isp.ISP_i_cd_lgn = aep->AEP_d_c_hdr.AEP_lgn;
    isp.ISP_i_cd_ddb = 0;
    isp.ISP_i_cd_expan_len = sizeof(VSD_AREA);
    ((void (__cdecl *)(ISP *))VsdIlb.ILB_service_rtn)(&isp.ISP_i_cd_hdr);
    if (isp.ISP_i_cd_hdr.ISP_result != 0) {
        VsdCounts.InsertFailed++;
        VSD_LINE("insert failed", dcb, isp.ISP_i_cd_hdr.ISP_result);
        return;
    }
    flags = VsdIrqSave();
    VsdDiagClaim(VsdDiagClaims, (ULONG)dcb, VsdDiagNextId(&VsdClaimSequence));
    VsdIrqRestore(flags);
    VsdCounts.Claimed++;
    VSD_LINE("claimed dcb/dmd", dcb, dcb->DCB_cmn.DCB_dmd_flags);
    VSD_CHAIN(dcb);
    /* Another layer's earlier entry may have kept phys_sgd; then IOS builds
     * every list, and this layer still replaces each with its own
     * translation of the same buffer (sections 3.4 and 4.1). */
    if (dcb->DCB_cmn.DCB_dmd_flags & DCB_dmd_phys_sgd) {
        VsdCounts.PhysLeft++;
        VSD_LINE("phys_sgd still demanded", dcb, dcb->DCB_cmn.DCB_dmd_flags);
    }
}

void __cdecl VsdAer(AEP *aep)
{
    aep->AEP_result = AEP_SUCCESS;
    if (aep->AEP_func == AEP_CONFIG_DCB) {
        VsdConfig((AEP_dcb_config *)aep,
                  (DCB *)((AEP_dcb_config *)aep)->AEP_d_c_dcb);
    } else if (aep->AEP_func == AEP_PEND_UNCONFIG_DCB) {
        ULONG flags = VsdIrqSave();
        VsdDiagUnclaim(VsdDiagClaims, ((AEP_dcb_unconfig_pend *)aep)->AEP_d_u_p_dcb);
        VsdIrqRestore(flags);
    } else if (aep->AEP_func == AEP_UNCONFIG_DCB) {
        ULONG flags = VsdIrqSave();
        VsdDiagUnclaim(VsdDiagClaims, ((AEP_dcb_unconfig *)aep)->AEP_d_u_dcb);
        VsdIrqRestore(flags);
    } else if (aep->AEP_func == AEP_2_SECS) {
        VsdDiagTick();
    }
}

/* ---- the request path (section 4) --------------------------------------- */

void VsdCallDown(IOP *iop)
{
    DCB_cd_entry *next;

    next = (DCB_cd_entry *)((DCB_cd_entry *)iop->IOP_calldown_ptr)->DCB_cd_next;
    iop->IOP_calldown_ptr = (ULONG)next;
    ((void (__cdecl *)(IOP *))next->DCB_cd_io_address)(iop);
}

/* The callback above this layer: the entry IOP_callback_ptr points below. */
void VsdCallBack(IOP *iop)
{
    IOP_callback_entry *cb;

    cb = (IOP_callback_entry *)iop->IOP_callback_ptr - 1;
    iop->IOP_callback_ptr = (ULONG)cb;
    ((void (__cdecl *)(IOP *))cb->IOP_CB_address)(iop);
}

/* Complete a request this layer will not send down (section 4.5); none of
 * the IOR's fields has been changed yet. */
void VsdRefuse(IOP *iop, ULONG *counter)
{
    (*counter)++;
    iop->IOP_ior.IOR_status = IORS_INVALID_COMMAND;
    VSD_LINE("refused func/flags", iop->IOP_ior.IOR_func, iop->IOP_ior.IOR_flags);
    VsdCallBack(iop);
}

/* The page-table read for vsd_list.c: one call for a fragment's pages. */
VSD_U32 VsdPte(void *ctx, VSD_U32 page, VSD_U32 npages, VSD_U32 *ptes)
{
    (void)ctx;
    return VsdCopyPageTable(page, npages, ptes, 0);
}

/* A logical list's descriptor (BLOCKDEV.H's _BlockDev_Scatter_Gather). */
void VsdDesc(void *ctx, VSD_U32 addr, VSD_U32 *count, VSD_U32 *buffer)
{
    _BlockDev_Scatter_Gather *sg = (_BlockDev_Scatter_Gather *)addr;

    (void)ctx;
    *count = sg->BD_SG_Count;
    *buffer = sg->BD_SG_Buffer_Ptr;
}

void __cdecl VsdRequest(IOP *iop)
{
    DCB *dcb = (DCB *)iop->IOP_physical_dcb;
    IOR *ior = &iop->IOP_ior;
    VSD_AREA *a;
    IOP_callback_entry *cb;
    VSD_REQ rq;
    VSD_IO io;
    UCHAR *srb = 0;
    ULONG srbLen = 0;
    VSD_U32 n;
    VSD_U32 total;
    int r;

    if (ior->IOR_flags & IORF_SRB_VALID) {
        srb = (UCHAR *)iop->IOP_srb;
        srbLen = *(ULONG *)(srb + VSD_SRB_DATA_LENGTH);
    }
    /* A list that arrives (IORF_PHYS_SGDS) is replaced, never passed down:
     * IOS's double buffer arrives with one holding a linear address, which
     * SCSIPORT.PDR would hand the miniport as a physical one
     * (vsd_list.h, VsdPlan; record 30 section 4.6). */
    if (ior->IOR_flags & IORF_PHYS_SGDS) {
        VsdCounts.Prebuilt++;
        if (ior->IOR_flags & IORF_DOUBLE_BUFFER) {
            VsdCounts.DoubleBuf++;
        }
        /* The qemu build: the first such request's list as it came (the
         * odd-offset legs read that its entry was linear). */
        if (VsdCounts.Prebuilt == 1) {
            VSD_LINE("phys_sgds came: flags/sgd", ior->IOR_flags, ior->IOR_sgd_lin_phys);
            /* Read only where it is a pointer into the system arena. */
            if (ior->IOR_sgd_lin_phys >= 0xC0000000UL &&
                ior->IOR_sgd_lin_phys <= 0xFFFFFFF0UL) {
                VSD_LINE("phys_sgds came: entry addr/len",
                         ((ULONG *)ior->IOR_sgd_lin_phys)[0],
                         ((ULONG *)ior->IOR_sgd_lin_phys)[1]);
            }
            VSD_LINE("phys_sgds came: buffer/count", ior->IOR_buffer_ptr, ior->IOR_xfer_count);
        }
    }
    switch (VsdPlan(ior->IOR_flags, ior->IOR_xfer_count, ior->IOR_func, srbLen)) {
    case VSD_P_NODATA:
        VsdCounts.NoData++;
        VsdCallDown(iop);
        return;
    case VSD_P_SRB_NODATA:
        VSD_LINE("refusal: SRB data, no list; srb len", srbLen, ior->IOR_xfer_count);
        VsdRefuse(iop, &VsdCounts.SrbNoData);
        return;
    case VSD_P_NO_SRB:
        /* No SRB construction for an incoming request without one is read
         * (section 4.3), so none is admitted. */
        VSD_LINE("refusal: no SRB; count", ior->IOR_xfer_count, 0);
        VsdRefuse(iop, &VsdCounts.NoSrb);
        return;
    default:
        break;
    }
    cb = (IOP_callback_entry *)iop->IOP_callback_ptr;
#ifdef VSD_TEST_REFUSE
    /* The fault-injection build (record 30 section 9.2 item 9; the qemu
     * flavour only, never packaged): every VSD_TEST_REFUSE-th request with
     * data refused before anything of the IOR changes - kind 2 as if the
     * callback table were full, any other kind as a list that could not be
     * built. */
    VsdCounts.TestSeen++;
    if (VsdCounts.TestSeen % VSD_TEST_REFUSE == 0) {
#if defined(VSD_TEST_REFUSE_KIND) && VSD_TEST_REFUSE_KIND == 2
        VSD_LINE("test refusal: callback table full", VsdCounts.TestSeen,
                 ior->IOR_xfer_count);
        VsdRefuse(iop, &VsdCounts.CbFull);
#else
        VSD_LINE("test refusal: no list", VsdCounts.TestSeen,
                 ior->IOR_xfer_count);
        VsdRefuse(iop, &VsdCounts.Refused[0]);
#endif
        return;
    }
#endif
    if (cb >= &iop->IOP_callback_table[IOP_CALLBACK_TABLE_DEPTH]) {
        VSD_LINE("refusal: callback table full", cb, iop);
        VsdRefuse(iop, &VsdCounts.CbFull);
        return;
    }
    /* The DDK "Expansion Areas" text describes negative IOP-relative
     * offsets. HELPREQ.ASM uses movsx to read this USHORT. */
    a = (VSD_AREA *)((char *)iop +
        (SHORT)((DCB_cd_entry *)iop->IOP_calldown_ptr)->DCB_cd_expan_off);
    rq.BufferPtr = ior->IOR_buffer_ptr;
    rq.XferCount = ior->IOR_xfer_count;
    rq.Sg = (ior->IOR_flags & IORF_SCATTER_GATHER) != 0;
    rq.Chars = (ior->IOR_flags & IORF_CHAR_COMMAND) != 0;
    rq.Shift = dcb->DCB_cmn.DCB_apparent_blk_shift;
    rq.MaxXfer = dcb->DCB_max_xfer_len < VSD_MAX_XFER ?
                 dcb->DCB_max_xfer_len : VSD_MAX_XFER;
    rq.SrbValid = 1;
    rq.SrbBuffer = *(ULONG *)(srb + VSD_SRB_DATA_BUFFER);
    rq.SrbLength = srbLen;
    io.Pte = VsdPte;
    io.Desc = VsdDesc;
    io.Ctx = 0;
    r = VsdBuild(&rq, &io, a->List, a->Scratch, &n, &total);
    if (r != VSD_OK) {
        VSD_LINE("refusal: build r/count", r, ior->IOR_xfer_count);
        VSD_LINE("refusal: buf/srbbuf", rq.BufferPtr, rq.SrbBuffer);
        VSD_LINE("refusal: srblen/flags", rq.SrbLength, ior->IOR_flags);
        VsdRefuse(iop, &VsdCounts.Refused[r]);
        return;
    }
    a->SaveSgd = ior->IOR_sgd_lin_phys;
    a->SaveNum = ior->IOR_num_sgds;
    a->SaveFlags = ior->IOR_flags;
    ior->IOR_sgd_lin_phys = (ULONG)a->List;
    /* A byte field; SCSIPORT.PDR walks the list by length (section 4.2). */
    ior->IOR_num_sgds = (UCHAR)(n > 255 ? 255 : n);
    ior->IOR_flags |= IORF_PHYS_SGDS;
    cb->IOP_CB_address = (ULONG)VsdCallback;
    cb->IOP_CB_ref_data = (ULONG)a;
    iop->IOP_callback_ptr = (ULONG)(cb + 1);
    VsdCounts.Built++;
    if (n > VsdCounts.MaxRuns) {
        VsdCounts.MaxRuns = n;
        /* The qemu build: each new most-runs list, with its bytes (the
         * fragmented-buffer legs of section 9.2 read it). */
        VSD_LINE("most runs/bytes", n, total);
    }
    if (total > VsdCounts.MaxBytes) {
        VsdCounts.MaxBytes = total;
        VSD_LINE("most bytes/runs", total, n);
    }
#ifdef VSD_DEBUGCON
    if ((VsdCounts.Built & 0xFFF) == 1) {
        VSD_LINE("built/maxruns", VsdCounts.Built, VsdCounts.MaxRuns);
    }
#endif
    VsdCallDown(iop);
}

/* The completer has stepped IOP_callback_ptr back onto this layer's entry. */
void __cdecl VsdCallback(IOP *iop)
{
    VSD_AREA *a;
    IOR *ior = &iop->IOP_ior;

    a = (VSD_AREA *)((IOP_callback_entry *)iop->IOP_callback_ptr)->IOP_CB_ref_data;
    ior->IOR_sgd_lin_phys = a->SaveSgd;
    ior->IOR_num_sgds = a->SaveNum;
    ior->IOR_flags = (ior->IOR_flags & ~IORF_PHYS_SGDS) |
                     (a->SaveFlags & IORF_PHYS_SGDS);
    VsdCallBack(iop);
}

/* ---- the control procedure (section 3.6) -------------------------------- */

/* 98 DDK SRB.H / SCSIPORT.H: the 64-byte miniport SRB followed by the
 * 16-byte port trailer. DCB_srb_ext_size bytes follow this structure. */
typedef struct VSD_DIAG_SRB {
    USHORT Length;
    UCHAR Function, Status, ScsiStatus, Path, Target, Lun, Tag, Action, CdbLength, SenseLength;
    ULONG Flags, TransferLength, Timeout, Data, Sense, Next, Original, Extension, SortKey;
    UCHAR Cdb[16];
    ULONG Iop, NextSrb, NextActiveSrb, RetryAndPad;
} VSD_DIAG_SRB;

struct VSD_DIAG_IO {
    ULONG Allocation;
    IOP *Iop;
    const UCHAR *Data;
    const UCHAR *Sense;
    ULONG SubmittedLength;
    int State;
    VSD_DIAG_SRB Srb;
};

#define VSD_SRB_EXECUTE_SCSI 0x00
#define VSD_SRB_DATA_IN      0x40UL
#define VSD_SRB_NO_FREEZE    0x100UL
#define VSD_DIAG_TIMEOUT     5
#define VSD_DIAG_SENSE       32
#define VSD_DIAG_ALIGN       64
/* An IOS-owned IOP can only be freed on completion. Bound retained
 * allocations even if a port driver repeatedly stops completing I/O. */
#define VSD_DIAG_IO_LIMIT    4

typedef char VsdDiagSrbLayout[(sizeof(VSD_DIAG_SRB) == 80 &&
    offsetof(VSD_DIAG_SRB, Cdb) == 48 && offsetof(VSD_DIAG_SRB, Iop) == 64 &&
    offsetof(VSD_DIAG_SRB, TransferLength) == VSD_SRB_DATA_LENGTH &&
    offsetof(VSD_DIAG_SRB, Data) == VSD_SRB_DATA_BUFFER) ? 1 : -1];
typedef char VsdDiagIorStatus[(IORS_SUCCESS_WITH_ECC == VSD_IORS_SUCCESS_WITH_ECC &&
    IORS_CMD_IN_PROGRESS == VSD_IORS_CMD_IN_PROGRESS) ? 1 : -1];

/* The internal IOS_SendCommand entry for registered layers. HELPREQ.ASM
 * passes the IOP in EDI, physical DCB in EBX and zero in EDX to start
 * at the top of the calldown chain. Use the IOS_Register linkage vector. */
void VsdIosSubmit(PVOID entry, IOP *iop, DCB *dcb, ULONG start);
#pragma aux VsdIosSubmit = "call eax" parm [eax] [edi] [ebx] [edx] \
        modify [eax ebx ecx edx esi edi];

void VsdDiagCopy(UCHAR *out, const UCHAR *in, unsigned size)
{
    unsigned i;
    for (i = 0; i < size; i++) out[i] = in[i];
}

void VsdDiagZero(void *out, unsigned size)
{
    UCHAR *p = out;
    unsigned i;
    for (i = 0; i < size; i++) p[i] = 0;
}

ULONG VsdDiagGeneration(DCB *dcb)
{
    ULONG flags = VsdIrqSave();
    ULONG generation = VsdDiagClaim(VsdDiagClaims, (ULONG)dcb, 0);
    VsdIrqRestore(flags);
    return generation;
}

/* Call with interrupts disabled. Check the claim before dereferencing the DCB. */
int VsdDiagDiskCurrent(DCB *dcb, ULONG generation)
{
    return generation != 0 && VsdDiagClaim(VsdDiagClaims, (ULONG)dcb, 0) == generation &&
           !(dcb->DCB_cmn.DCB_device_flags & (DCB_DEV_LOGICAL | DCB_DEV_REMOVAL_PENDING));
}

DCB *VsdDiagDisk(ULONG *generation)
{
    ISP_GET_FRST_NXT_DCB isp;
    DCB *dcb;
    ULONG flags;
    int current;

    isp.ISP_gfnd_dcb_type = DCB_type_disk;
    isp.ISP_gfnd_dcb_offset = 0;
    do {
        isp.ISP_gfnd_hdr.ISP_func = ISP_GET_FIRST_NEXT_DCB;
        isp.ISP_gfnd_hdr.ISP_result = 0;
        isp.ISP_gfnd_found_dcb = 0;
        ((void (__cdecl *)(ISP *))VsdIlb.ILB_service_rtn)(&isp.ISP_gfnd_hdr);
        if (isp.ISP_gfnd_hdr.ISP_result || !isp.ISP_gfnd_found_dcb) return 0;
        dcb = (DCB *)isp.ISP_gfnd_found_dcb;
        flags = VsdIrqSave();
        *generation = VsdDiagClaim(VsdDiagClaims, (ULONG)dcb, 0);
        current = VsdDiagDiskCurrent(dcb, *generation);
        VsdIrqRestore(flags);
        if (current) return dcb;
        if (isp.ISP_gfnd_dcb_offset == (ULONG)dcb) return 0;
        isp.ISP_gfnd_dcb_offset = (ULONG)dcb;
    } while (1);
}

void VsdDiagFree(ULONG allocation)
{
    ISP_mem_dealloc isp;

    isp.ISP_mem_da_hdr.ISP_func = ISP_DEALLOC_MEM;
    isp.ISP_mem_da_hdr.ISP_result = 0;
    isp.ISP_mem_ptr_da = allocation;
    ((void (__cdecl *)(ISP *))VsdIlb.ILB_service_rtn)(&isp.ISP_mem_da_hdr);
}

void VsdDiagFreeRequest(VSD_DIAG_IO *request)
{
    ULONG flags;

    if (!request) return;
    VsdDiagFree(request->Allocation);
    flags = VsdIrqSave();
    VsdDiag.Outstanding--;
    VsdIrqRestore(flags);
}

/* HELPREQ.ASM puts the IOP in IOR_req_req_handle, which IOS passes as
 * the cdecl argument. Completion can be inline or at interrupt time. */
void __cdecl VsdDiagComplete(IOP *iop)
{
    VSD_DIAG_IO *request = (VSD_DIAG_IO *)((SGD *)(iop + 1) + 3);
    ULONG flags = VsdIrqSave();
    int free = VsdDiagIoComplete(&request->State);
    VsdIrqRestore(flags);
    if (free) VsdDiagFreeRequest(request);
}

/* Interrupts are disabled. The callback owns a detached pending IOP. */
VSD_DIAG_IO *VsdDiagDetach(void)
{
    VSD_DIAG_IO *request = VsdDiag.Request;

    VsdDiag.Request = 0;
    if (request && VsdDiagIoAbandon(&request->State)) return request;
    return 0;
}

void VsdDiagTick(void)
{
    ULONG flags = VsdIrqSave();
    VSD_DIAG_IO *request = 0;

    VsdDiag.Ticks++;
    if (!VsdDiag.Gate && VsdDiagExpired(&VsdDiag.Owner, VsdDiag.Ticks)) {
        request = VsdDiagDetach();
        VsdDiag.Owner.Token = 0;
    }
    VsdIrqRestore(flags);
    VsdDiagFreeRequest(request);
}

unsigned VsdDiagSubmit(NVME_VSD_DIAG_REPLY *reply, int snapshot)
{
    DCB *dcb;
    ISP_IOP_alloc isp;
    IOP *iop;
    IOR *ior;
    VSD_DIAG_IO *request;
    VSD_DIAG_SRB *srb;
    ULONG expansion, extension, size, generation, flags;
    UCHAR path, target, lun, volume;
    unsigned bytes = snapshot ? NVME_DIAG_SIZE : NVME_DIAG_ID_SIZE;
    unsigned opcode = snapshot ? NVME_DIAG_READ_BUFFER : NVME_DIAG_INQUIRY;

    if (!VsdIlb.ILB_service_rtn || !VsdIlb.ILB_internal_request ||
        !VsdIlb.ILB_int_io_criteria_rtn)
        return VsdDiagFail(reply, NVME_VSD_STAGE_SUBMIT, NVME_VSD_FAIL_LINKAGE, opcode, 0);
    if (VsdDiag.Outstanding >= VSD_DIAG_IO_LIMIT)
        return VsdDiagFail(reply, NVME_VSD_STAGE_SUBMIT, NVME_VSD_FAIL_LIMIT, opcode, 0);
    generation = VsdDiag.Generation;
    dcb = snapshot ? (DCB *)VsdDiag.Dcb : VsdDiagDisk(&generation);
    if (!dcb) return NVME_VSD_DIAG_NO_DISK;
    flags = VsdIrqSave();
    if (!VsdDiagDiskCurrent(dcb, generation)) {
        VsdIrqRestore(flags);
        return NVME_VSD_DIAG_NO_DISK;
    }
    expansion = dcb->DCB_cmn.DCB_expansion_length;
    extension = dcb->DCB_srb_ext_size;
    path = dcb->DCB_bus_number;
    target = dcb->DCB_scsi_target_id;
    lun = dcb->DCB_scsi_lun;
    volume = dcb->DCB_cmn.DCB_drive_lttr_equiv;
    VsdIrqRestore(flags);
    /* Reserve IOS's SGDs, then per-IOP state, SRB, extension and buffers. */
    size = sizeof(IOP) + 3 * sizeof(SGD) + sizeof(*request) + extension +
           VSD_DIAG_SENSE + VSD_DIAG_ALIGN - 1 + bytes;
    if (size > 0xFFFFUL || expansion > 0xFFFFUL - size)
        return VsdDiagFail(reply, NVME_VSD_STAGE_SUBMIT, NVME_VSD_FAIL_SIZE, opcode, 0);
    VsdDiagZero(&isp, sizeof(isp));
    isp.ISP_i_c_hdr.ISP_func = ISP_CREATE_IOP;
    isp.ISP_delta_to_ior = expansion + offsetof(IOP, IOP_ior);
    isp.ISP_IOP_size = (USHORT)(expansion + size);
    ((void (__cdecl *)(ISP *))VsdIlb.ILB_service_rtn)(&isp.ISP_i_c_hdr);
    if (isp.ISP_i_c_hdr.ISP_result || !isp.ISP_IOP_ptr)
        return VsdDiagFail(reply, NVME_VSD_STAGE_SUBMIT, NVME_VSD_FAIL_ALLOC,
                           opcode, isp.ISP_i_c_hdr.ISP_result);
    iop = (IOP *)(isp.ISP_IOP_ptr + expansion);
    ior = &iop->IOP_ior;
    VsdDiagZero(ior, (unsigned)(size - offsetof(IOP, IOP_ior)));
    request = (VSD_DIAG_IO *)((SGD *)(iop + 1) + 3);
    request->Allocation = isp.ISP_IOP_ptr;
    request->Iop = iop;
    srb = &request->Srb;
    srb->Length = offsetof(VSD_DIAG_SRB, Iop);
    srb->Function = VSD_SRB_EXECUTE_SCSI;
    srb->Path = path;
    srb->Target = target;
    srb->Lun = lun;
    srb->Flags = VSD_SRB_DATA_IN | VSD_SRB_NO_FREEZE;
    srb->TransferLength = bytes;
    srb->Timeout = VSD_DIAG_TIMEOUT;
    srb->Iop = (ULONG)iop;
    srb->Extension = (ULONG)(srb + 1);
    srb->Sense = srb->Extension + extension;
    srb->SenseLength = VSD_DIAG_SENSE;
    request->Sense = (const UCHAR *)srb->Sense;
    srb->Data = (srb->Sense + VSD_DIAG_SENSE + VSD_DIAG_ALIGN - 1) & ~(VSD_DIAG_ALIGN - 1UL);
    request->Data = (const UCHAR *)srb->Data;
    srb->CdbLength = (UCHAR)VsdDiagCdb(srb->Cdb, snapshot, srb->Lun);

    iop->IOP_srb = (ULONG)srb;
    iop->IOP_physical_dcb = iop->IOP_original_dcb = (ULONG)dcb;
    /* We submit from the top of the physical disk's chain. DISKVSD
     * builds a replacement SRB on IOR_SCSI_REQUEST even with SRB_VALID.
     * Use the pass-through route from HELPREQ.ASM to keep our CDB/SRB.
     */
    ior->IOR_func = IOR_SCSI_PASS_THROUGH;
    ior->IOR_flags = IORF_BYPASS_VOLTRK | IORF_VERSION_002 | IORF_CHAR_COMMAND |
                     IORF_SRB_VALID | IORF_DATA_IN;
    ior->IOR_status = IORS_CMD_IN_PROGRESS;
    ior->IOR_callback = (CMDCPLT)VsdDiagComplete;
    ior->IOR_xfer_count = bytes;
    ior->IOR_buffer_ptr = srb->Data;
    ior->IOR_req_req_handle = (ULONG)iop;
    ior->IOR_sgd_lin_phys = (ULONG)(iop + 1);
    ior->IOR_vol_designtr = volume;
    /* Allocation can yield. Hold off unconfigure callbacks from the DCB
     * check through criteria and the asynchronous handoff to IOS. This IOR
     * has no synchronous flag, so the submit does not wait for an interrupt.
     */
    flags = VsdIrqSave();
    if (!VsdDiagDiskCurrent(dcb, generation) ||
        dcb->DCB_cmn.DCB_expansion_length != expansion ||
        dcb->DCB_srb_ext_size != extension) {
        VsdIrqRestore(flags);
        VsdDiagFree(isp.ISP_IOP_ptr);
        return VsdDiagFail(reply, NVME_VSD_STAGE_SUBMIT, NVME_VSD_FAIL_DCB, opcode, 0);
    }
    if (((UCHAR (__cdecl *)(IOP *))VsdIlb.ILB_int_io_criteria_rtn)(iop)) {
        ior->IOR_flags |= IORF_DOUBLE_BUFFER;
    }
    /* Recheck after the IOS call and restore the original flags on exit. */
    VsdIrqSave();
    if (!VsdDiagDiskCurrent(dcb, generation)) {
        VsdIrqRestore(flags);
        VsdDiagFree(isp.ISP_IOP_ptr);
        return VsdDiagFail(reply, NVME_VSD_STAGE_SUBMIT, NVME_VSD_FAIL_DCB, opcode, 0);
    }
    if (VsdDiag.Closing || VsdDiagExpired(&VsdDiag.Owner, VsdDiag.Ticks)) {
        VsdIrqRestore(flags);
        VsdDiagFree(isp.ISP_IOP_ptr);
        return VsdDiagFail(reply, NVME_VSD_STAGE_SESSION, NVME_VSD_FAIL_OWNER, opcode, 0);
    }
    request->SubmittedLength = srb->TransferLength;
    VsdDiag.Dcb = (ULONG)dcb;
    VsdDiag.Generation = generation;
    VsdDiag.Request = request;
    VsdDiag.Snapshot = snapshot;
    VsdDiag.Outstanding++;
    VsdIosSubmit(VsdIlb.ILB_internal_request, iop, dcb, 0);
    VsdIrqRestore(flags);
    return NVME_VSD_DIAG_PENDING;
}

unsigned VsdDiagPoll(NVME_VSD_DIAG_REPLY *reply)
{
    VSD_DIAG_IO *request = VsdDiag.Request;
    IOP *iop;
    VSD_DIAG_SRB *srb;
    const UCHAR *data;
    unsigned bytes;
    unsigned result;
    int snapshot = VsdDiag.Snapshot;
    int ok;
    ULONG flags = VsdIrqSave();

    ok = request && request->State == VSD_DIAG_IO_DONE;
    VsdIrqRestore(flags);
    if (!request)
        return VsdDiagFail(reply, NVME_VSD_STAGE_SESSION, NVME_VSD_FAIL_NO_REQUEST, 0, 0);
    if (!ok) return NVME_VSD_DIAG_PENDING;
    srb = &request->Srb;
    iop = request->Iop;
    data = request->Data;
    bytes = snapshot ? NVME_DIAG_SIZE : NVME_DIAG_ID_SIZE;
    result = VsdDiagResult(reply, snapshot, iop->IOP_ior.IOR_status, srb->Status, srb->ScsiStatus,
                           request->Sense, srb->SenseLength < VSD_DIAG_SENSE ?
                           srb->SenseLength : VSD_DIAG_SENSE, data, srb->TransferLength,
                           VsdDiagGeneration((DCB *)VsdDiag.Dcb) == VsdDiag.Generation);
    if (result == NVME_VSD_DIAG_READY) {
        if (snapshot) {
            VsdDiagCopy(reply->Snapshot, data, bytes);
            VsdDiagCopy(reply->Identity, VsdDiag.Identity, NVME_DIAG_ID_SIZE);
        } else {
            VsdDiagCopy(VsdDiag.Identity, data, bytes);
        }
    } else {
        UCHAR *failure = reply->Snapshot;
        unsigned dump = bytes < NVME_VSD_FAIL_DUMP_MAX ? bytes : NVME_VSD_FAIL_DUMP_MAX;

        VsdDiagPut32(failure + NVME_VSD_FAIL_REQ_LENGTH, request->SubmittedLength);
        VsdDiagPut32(failure + NVME_VSD_FAIL_IOR_COUNT, iop->IOP_ior.IOR_xfer_count);
        if (iop->IOP_srb != (ULONG)srb)
            failure[NVME_VSD_FAIL_IO_FLAGS] |= NVME_VSD_FAIL_SRB_MOVED;
        if (srb->Data != (ULONG)data)
            failure[NVME_VSD_FAIL_IO_FLAGS] |= NVME_VSD_FAIL_SRB_DATA_MOVED;
        if (iop->IOP_ior.IOR_buffer_ptr != (ULONG)data)
            failure[NVME_VSD_FAIL_IO_FLAGS] |= NVME_VSD_FAIL_IOR_DATA_MOVED;
        if (iop->IOP_ior.IOR_flags & IORF_DOUBLE_BUFFER)
            failure[NVME_VSD_FAIL_IO_FLAGS] |= NVME_VSD_FAIL_DOUBLE_BUFFER;
        failure[NVME_VSD_FAIL_DUMP_LENGTH] = (UCHAR)dump;
        VsdDiagCopy(failure + NVME_VSD_FAIL_DUMP, data, dump);
    }
    VsdDiag.Request = 0;
    VsdDiagFreeRequest(request);
    if (result != NVME_VSD_DIAG_READY || snapshot) return result;
    return VsdDiagSubmit(reply, 1);
}

ULONG VsdDeviceIoControl(const VSD_DIOC *dioc);
#pragma aux VsdDeviceIoControl parm [esi] value [eax];

int VsdDiagReplyPages(const VSD_IO *io, const VSD_DIOC *dioc)
{
    return VsdDiagUserPages(io, dioc->OutBuffer, sizeof(NVME_VSD_DIAG_REPLY), 1) &&
           VsdDiagUserPages(io, dioc->BytesReturned, sizeof(ULONG), 1);
}

ULONG VsdDeviceIoControl(const VSD_DIOC *dioc)
{
    NVME_VSD_DIAG_REPLY reply;
    VSD_DIAG_IO *reap = 0;
    VSD_IO io;
    ULONG flags, token = 0, bytes = sizeof(reply);
    int valid, start, owner;

    if (dioc->Code == VSD_DIOC_OPEN) return 0;
    if (dioc->Code == VSD_DIOC_CLOSE) {
        flags = VsdIrqSave();
        if (VsdDiagOwns(&VsdDiag.Owner, dioc->Device, dioc->Process)) {
            if (VsdDiag.Gate) {
                VsdDiag.Closing = 1;
            } else {
                reap = VsdDiagDetach();
                VsdDiag.Owner.Token = 0;
            }
        }
        VsdIrqRestore(flags);
        VsdDiagFreeRequest(reap);
        return 1;
    }

    start = dioc->Code == NVME_VSD_DIAG_START;
    if (!start && dioc->Code != NVME_VSD_DIAG_POLL && dioc->Code != NVME_VSD_DIAG_CANCEL)
        return 50; /* ERROR_NOT_SUPPORTED */
    if (dioc->InBytes != (start ? 0 : NVME_VSD_DIAG_TOKEN_SIZE) ||
        !VsdDiagBuffers(dioc->InBuffer, dioc->InBytes, dioc->OutBuffer, dioc->OutBytes,
                        dioc->BytesReturned, dioc->Overlapped))
        return 87; /* ERROR_INVALID_PARAMETER */

    io.Pte = VsdPte;
    io.Desc = 0;
    io.Ctx = 0;
    VsdDiagZero(&reply, sizeof(reply));
    reply.Status = NVME_VSD_DIAG_BUSY;

    flags = VsdIrqSave();
    if (!VsdDiagReplyPages(&io, dioc) ||
        (!start && !VsdDiagUserPages(&io, dioc->InBuffer, NVME_VSD_DIAG_TOKEN_SIZE, 0))) {
        VsdIrqRestore(flags);
        return 998; /* ERROR_NOACCESS */
    }
    if (VsdDiag.Gate) {
        VsdDiagCopy((UCHAR *)dioc->OutBuffer, (const UCHAR *)&reply, sizeof(reply));
        VsdDiagCopy((UCHAR *)dioc->BytesReturned, (const UCHAR *)&bytes, sizeof(bytes));
        VsdIrqRestore(flags);
        return 0;
    }
    if (VsdDiagExpired(&VsdDiag.Owner, VsdDiag.Ticks)) {
        reap = VsdDiagDetach();
        VsdDiag.Owner.Token = 0;
    }
    VsdDiag.Gate = 1;
    if (start) {
        token = VsdDiag.Owner.Token ? 0 : VsdDiagNextId(&VsdDiag.Sequence);
        owner = token && VsdDiagAcquire(&VsdDiag.Owner, dioc->Device,
                                        dioc->Process, token, VsdDiag.Ticks);
    } else {
        VsdDiagCopy((UCHAR *)&token, (const UCHAR *)dioc->InBuffer, sizeof(token));
        owner = VsdDiagToken(&VsdDiag.Owner, dioc->Device, dioc->Process, token);
    }
    VsdIrqRestore(flags);
    VsdDiagFreeRequest(reap);
    if (owner) {
        if (start) reply.Status = (UCHAR)VsdDiagSubmit(&reply, 0);
        else if (dioc->Code == NVME_VSD_DIAG_POLL) reply.Status = (UCHAR)VsdDiagPoll(&reply);
        else reply.Status = NVME_VSD_DIAG_READY;
    } else if (!start && !VsdDiag.Owner.Token) {
        reply.Status = (UCHAR)VsdDiagFail(&reply, NVME_VSD_STAGE_SESSION,
                                         NVME_VSD_FAIL_OWNER, 0, 0);
    }

    /* IOS may have yielded. Recheck both flat VWIN32 spans before copying,
     * then copy synchronously with no intervening calls that can reschedule. */
    flags = VsdIrqSave();
    valid = VsdDiagReplyPages(&io, dioc);
    if (owner && reply.Status != NVME_VSD_DIAG_FAILED &&
        (VsdDiag.Closing || VsdDiagExpired(&VsdDiag.Owner, VsdDiag.Ticks)))
        reply.Status = (UCHAR)VsdDiagFail(&reply, NVME_VSD_STAGE_SESSION,
                                         NVME_VSD_FAIL_OWNER, 0, 0);
    if (owner && reply.Status == NVME_VSD_DIAG_PENDING)
        VsdDiagCopy(reply.Token, (const UCHAR *)&token, sizeof(token));
    reap = 0;
    if (VsdDiag.Closing || VsdDiagExpired(&VsdDiag.Owner, VsdDiag.Ticks) ||
        (owner && (!valid || reply.Status != NVME_VSD_DIAG_PENDING))) {
        reap = VsdDiagDetach();
        VsdDiag.Owner.Token = 0;
        VsdDiag.Closing = 0;
    }
    if (valid) {
        VsdDiagCopy((UCHAR *)dioc->OutBuffer, (const UCHAR *)&reply, sizeof(reply));
        VsdDiagCopy((UCHAR *)dioc->BytesReturned, (const UCHAR *)&bytes, sizeof(bytes));
    }
    VsdDiag.Gate = 0;
    VsdIrqRestore(flags);
    VsdDiagFreeRequest(reap);

    return valid ? 0 : 998;
}

int VsdInit(void)
{
    VsdCounts.Stamp = (ULONG)VsdStamp;
    VsdIosRegister(&VsdDrp);
    VSD_LINE("registered", VsdDrp.DRP_reg_result, VsdCounts.Stamp);
    if (VsdDrp.DRP_reg_result == DRP_REMAIN_RESIDENT ||
        VsdDrp.DRP_reg_result == DRP_MINIMIZE) {
        VsdCounts.Registered = 1;
        return 0;
    }
    return 1;
}

/* VMM passes the message in EAX; the C result 0 is success. */
int VsdCtrl(ULONG msg);
#pragma aux VsdCtrl parm [eax] value [eax];
int VsdCtrl(ULONG msg)
{
    if (msg == VSD_SYS_DYNAMIC_INIT) {
        return VsdInit();
    }
    /* IOS holds the AER, the request routine and the callbacks of a
     * registered layer and has no call that takes them back: never be
     * unloaded once registered (section 3.6). */
    if (msg == VSD_SYS_DYNAMIC_EXIT && VsdCounts.Registered) {
        return 1;
    }
    return 0;
}

void __declspec(naked) VsdControl(void)
{
    __asm {
        cmp eax, 23h    ; W32_DEVICEIOCONTROL (VMM.H)
        je win32_ioctl
        call VsdCtrl
        neg eax         ; lifecycle messages return failure in carry
        ret
win32_ioctl:
        pushad
        call VsdDeviceIoControl
        mov [esp+28], eax
        popad
        clc             ; W32_DEVICEIOCONTROL returns the error code in EAX
        ret
    }
}
