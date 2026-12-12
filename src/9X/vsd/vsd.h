/*
 * vsd.h - NVMEWVSD.VXD, shared by vsd.c (code) and vsd_data.c (data). The
 * DDK's block-device headers are the copies stage-ddk.ps1 stages under
 * obj\inc, held to their SHA-256 and never tracked, compiled with -zp1:
 * they mirror the packed MASM layouts.
 *
 * Copyright (c) 2026 Retro Driver Consortium. Original author: Yeo Kheng Meng.
 * SPDX-License-Identifier: BSD-3-Clause; see LICENSE at the top of the repository.
 *
 * From xHCI98's S98VSD.VXD, version 3.6.0.0
 * (https://github.com/yeokm1/xhci98, src/vsd/vsd.h, commit
 * 044021d0178de83f8c6b0818bc3aa1ecc10cc2f5). This layer claims NVMEWIN.
 * "Record 30" is xHCI98's design record for the layer
 * (docs/contributing/design/30-win9x-large-requests-vsd.md there); a
 * section with no record named is its.
 */

#ifndef VSD_H
#define VSD_H

#include <basedef.h>
#include <sgd.h>
#include <blockdev.h>
#include <ior.h>
#include <iop.h>
#include <dcb.h>
#include <isp.h>
#include <aep.h>
#include <ilb.h>
#include <drp.h>
#include "vsd_vmm.h"
#include "vsd_list.h"
#include "../../nvmevsd9x.h"

/* The layer's area in every IOP of a claimed DCB (section 3.4): sized
 * for VSD_MAX_XFER whatever the DCB's maximum, which section 3.3 holds
 * at or below it. */
typedef struct VSD_AREA {
    ULONG SaveSgd;              /* IOR_sgd_lin_phys as it came  */
    ULONG SaveFlags;            /* IOR_flags as it came         */
    UCHAR SaveNum;              /* IOR_num_sgds as it came      */
    UCHAR Pad[7];
    VSD_RUN List[VSD_ROOM_RUNS];
    VSD_U32 Scratch[VSD_SCRATCH];
} VSD_AREA;

/* Counters (section 4.9); the release build keeps them for a debugger. */
typedef struct VSD_COUNTS {
    ULONG Built;                /* lists built                     */
    ULONG Prebuilt;             /* came with IORF_PHYS_SGDS: rebuilt */
    ULONG DoubleBuf;            /* ... and IORF_DOUBLE_BUFFER        */
    ULONG NoData;               /* passed with no data              */
    ULONG Refused[VSD_R_KINDS]; /* by VSD_R_ value                  */
    ULONG SrbNoData;            /* SRB data on a no-data request    */
    ULONG NoSrb;                /* data and no SRB                  */
    ULONG CbFull;               /* the callback table full          */
    ULONG MaxRuns;
    ULONG MaxBytes;
    ULONG Claimed;
    ULONG Left[VSD_C_KINDS];    /* DCBs left, by VSD_C_ value       */
    ULONG PhysLeft;             /* phys_sgd still demanded after us */
    ULONG InsertFailed;
    ULONG Registered;           /* IOS_Register succeeded           */
    ULONG Stamp;                /* VsdStamp's address: keeps it linked */
#ifdef VSD_TEST_REFUSE
    ULONG TestSeen;             /* the fault-injection build's count */
#endif
} VSD_COUNTS;

typedef struct VSD_DIAG_IO VSD_DIAG_IO;

typedef struct VSD_DIAG {
    int Gate;
    int Closing;
    VSD_DIAG_OWNER Owner;
    ULONG Sequence;
    ULONG Ticks;
    unsigned Outstanding;
    ULONG Dcb;
    ULONG Generation;
    VSD_DIAG_IO *Request;
    int Snapshot;
    UCHAR Identity[NVME_DIAG_ID_SIZE];
} VSD_DIAG;

void __cdecl VsdAer(AEP *aep);
void __cdecl VsdRequest(IOP *iop);
void __cdecl VsdCallback(IOP *iop);
void __declspec(naked) VsdControl(void);

extern ILB VsdIlb;
extern DRP VsdDrp;
extern VSD_DDB NVMEWVSD_DDB;
extern VSD_COUNTS VsdCounts;
extern VSD_DIAG VsdDiag;
extern VSD_CLAIM_ENTRY VsdDiagClaims[VSD_DIAG_CLAIMS];
extern ULONG VsdClaimSequence;
extern const char VsdStamp[];

#endif
