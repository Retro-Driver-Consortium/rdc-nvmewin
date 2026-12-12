/*
 * vsd_vmm.h - the layouts and values NVMEWVSD.VXD needs that no Windows 98
 * SE DDK header gives it in a form Open Watcom compiles (record 30 section
 * 6.2): VMM.H assumes Microsoft's compiler, and SRB.H drags in the NT
 * port's types. Each is written under a name of the layer's own and cited
 * by header and line of the Windows 98 SE DDK. No declaration, macro body
 * or comment of the DDK is reproduced.
 *
 * Copyright (c) 2026 Retro Driver Consortium. Original author: Yeo Kheng Meng.
 * SPDX-License-Identifier: BSD-3-Clause; see LICENSE at the top of the repository.
 *
 * From xHCI98's S98VSD.VXD, version 3.6.0.0
 * (https://github.com/yeokm1/xhci98, src/vsd/vsd_vmm.h, commit
 * 044021d0178de83f8c6b0818bc3aa1ecc10cc2f5). This layer claims NVMEWIN.
 * "Record 30" is xHCI98's design record for the layer
 * (docs/contributing/design/30-win9x-large-requests-vsd.md there); a
 * section with no record named is its.
 */

#ifndef VSD_VMM_H
#define VSD_VMM_H

/* VMM.H 5214-5237, struct VxD_Desc_Block: the device descriptor block,
 * field for field (each ULONG or USHORT the header's). */
typedef struct VSD_DDB {
    unsigned long Next;
    unsigned short SdkVersion;
    unsigned short ReqDeviceNumber;
    unsigned char MajorVersion;
    unsigned char MinorVersion;
    unsigned short Flags;
    unsigned char Name[8];
    unsigned long InitOrder;
    unsigned long ControlProc;
    unsigned long V86ApiProc;
    unsigned long PmApiProc;
    unsigned long V86ApiCsip;
    unsigned long PmApiCsip;
    unsigned long ReferenceData;
    unsigned long ServiceTablePtr;
    unsigned long ServiceTableSize;
    unsigned long Win32ServiceTable;
    unsigned long Prev;
    unsigned long Size;
    unsigned long Reserved1;
    unsigned long Reserved2;
    unsigned long Reserved3;
} VSD_DDB;

/* 0400h, not the 98 DDK's 040Ah: LINK /VXD copies it into the LE
 * header's DDK version word, and Windows 95's VXDLDR loads a VxD only
 * where that word is 300h to 400h (README.md, "Large requests on Windows
 * 98 SE, Me and 95"). */
#define VSD_DDK_VERSION         0x0400U     /* 95's; VMM.H 5206 has 040Ah */
#define VSD_UNDEFINED_DEVICE_ID 0x0000U     /* VMM.H 120                     */
#define VSD_UNDEFINED_INIT      0x80000000UL /* VMM.H 287, UNDEFINED_INIT_ORDER */
#define VSD_DDB_PREV            0x50726576UL /* VMM.H 5232, 'Prev'           */
#define VSD_DDB_RSV1            0x52737631UL /* VMM.H 5234, 'Rsv1'           */
#define VSD_DDB_RSV2            0x52737632UL /* VMM.H 5235, 'Rsv2'           */
#define VSD_DDB_RSV3            0x52737633UL /* VMM.H 5236, 'Rsv3'           */

#define VSD_SYS_DYNAMIC_INIT    0x001BUL    /* VMM.H 3219                    */
#define VSD_SYS_DYNAMIC_EXIT    0x001CUL    /* VMM.H 3220                    */
#define VSD_DIOC_OPEN           0
#define VSD_DIOC_CLOSE          0xFFFFFFFFUL

/* VWIN32.H DIOCParams, passed in ESI for W32_DEVICEIOCONTROL. */
typedef struct VSD_DIOC {
    unsigned long Internal[3];
    unsigned long Code;
    unsigned long InBuffer;
    unsigned long InBytes;
    unsigned long OutBuffer;
    unsigned long OutBytes;
    unsigned long BytesReturned;
    unsigned long Overlapped;
    unsigned long Device;
    unsigned long Process;
} VSD_DIOC;

/* A VxD service is called with int 20h and a dword: the device id in the
 * high word, the service's ordinal in the low (VMM.H's VMMCall/VxDCall).
 * _CopyPageTable is VMM (id 1, VMM.H 121) service 0x61 (the 98th entry of
 * VMM.H's service table from line 1326, at line 1521); IOS_Register is
 * the IOS device's (BLOCKDEV_DEVICE_ID 0x10, VMM.H 136) service 7 (IOS.H,
 * its service table from line 45, at line 162). */
#define VSD_SVC_COPYPAGETABLE   0x00010061UL
#define VSD_SVC_IOS_REGISTER    0x00100007UL

/* SRB.H 321-343, SCSI_REQUEST_BLOCK: the two fields record 30 section 4.3
 * reads, by offset. */
#define VSD_SRB_DATA_LENGTH     0x10        /* DataTransferLength, line 334  */
#define VSD_SRB_DATA_BUFFER     0x18        /* DataBuffer, line 336          */

#endif
