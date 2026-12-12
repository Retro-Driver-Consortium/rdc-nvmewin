/*
 * vsd_data.c - NVMEWVSD.VXD's data: the device descriptor block, the IOS
 * registration packet and its ILB, the counters and the stamp (record 30
 * sections 3.1, 3.2 and 4.9).
 *
 * In an object of its own: the 98 DDK's LINK 5.12 mislinks a reference
 * from an object's code back to data that object defined earlier
 * (section 6.1), so every data reference from vsd.c is an external.
 *
 * Copyright (c) 2026 Retro Driver Consortium. Original author: Yeo Kheng Meng.
 * SPDX-License-Identifier: BSD-3-Clause; see LICENSE at the top of the repository.
 *
 * From xHCI98's S98VSD.VXD, version 3.6.0.0
 * (https://github.com/yeokm1/xhci98, src/vsd/vsd_data.c, commit
 * 044021d0178de83f8c6b0818bc3aa1ecc10cc2f5). This layer claims NVMEWIN.
 * "Record 30" is xHCI98's design record for the layer
 * (docs/contributing/design/30-win9x-large-requests-vsd.md there); a
 * section with no record named is its.
 */

#include "vsd.h"
#include "../../nvmever.h"

/* The export the .def names (NVMEWVSD_DDB @1), undecorated. */
#pragma aux NVMEWVSD_DDB "*";

ILB VsdIlb = { 0 };

/* The layer's name in IOS's 16 bytes. */
DRP VsdDrp = {
    "XXXXXXXX", DRP_VSD_9, (PVOID)VsdAer, (PVOID)&VsdIlb,
    "NVMEWVSD        ", 1, DRP_FC_2_SECS, 0
};

VSD_DDB NVMEWVSD_DDB = {
    0, VSD_DDK_VERSION, VSD_UNDEFINED_DEVICE_ID, 1, 0, 0,
    { 'N', 'V', 'M', 'E', 'W', 'V', 'S', 'D' },
    VSD_UNDEFINED_INIT,
    (unsigned long)VsdControl, 0, 0, 0, 0,
    (unsigned long)&VsdDrp, 0, 0, 0,
    VSD_DDB_PREV, sizeof(VSD_DDB),
    VSD_DDB_RSV1, VSD_DDB_RSV2, VSD_DDB_RSV3
};

VSD_COUNTS VsdCounts = { 0 };
VSD_DIAG VsdDiag = { 0 };
VSD_CLAIM_ENTRY VsdDiagClaims[VSD_DIAG_CLAIMS] = { { 0, 0 } };
ULONG VsdClaimSequence = 0;

const char VsdStamp[] = "NVMEWVSD.VXD " NVMEWIN_VER_STR;
