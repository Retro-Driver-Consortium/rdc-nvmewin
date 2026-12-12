/*
 * Win32 diagnostic IOCTLs for NVMEWVSD.VXD on Windows 9x.
 * SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef NVME_VSD9X_H
#define NVME_VSD9X_H

#include "nvmediag9x.h"

/* START takes no input and selects the first claimed disk. POLL and CANCEL
 * take the four-byte token from the START reply on the same handle. */
#define NVME_VSD_DIAG_START   0x4E560001UL
#define NVME_VSD_DIAG_POLL    0x4E560002UL
#define NVME_VSD_DIAG_CANCEL  0x4E560003UL
#define NVME_VSD_DIAG_TOKEN_SIZE 4

#define NVME_VSD_DIAG_READY   0
#define NVME_VSD_DIAG_PENDING 1
#define NVME_VSD_DIAG_NO_DISK 2
#define NVME_VSD_DIAG_FAILED  3
#define NVME_VSD_DIAG_BUSY    4

/* FAILED overlays Identity with the fields below. Stage zero denotes an
 * older VSD without failure details. Opcode is 0 if no CDB is known.
 * IOR is the full little-endian USHORT. SRB and SCSI are raw bytes.
 * Status fields are zero when there is no completion. Sense fields are
 * zero unless autosense returned fixed-format key/ASC/ASCQ. Detail is
 * the little-endian ISP_result for ALLOC or SRB transfer length for an
 * I/O failure. The last two Identity bytes are reserved. Snapshot can carry
 * the completion data below. A zero dump length means that it is absent.
 */
#define NVME_VSD_FAIL_STAGE      0
#define NVME_VSD_FAIL_OPCODE     1
#define NVME_VSD_FAIL_IOR        2
#define NVME_VSD_FAIL_SRB        4
#define NVME_VSD_FAIL_SCSI       5
#define NVME_VSD_FAIL_KEY        6
#define NVME_VSD_FAIL_ASC        7
#define NVME_VSD_FAIL_ASCQ       8
#define NVME_VSD_FAIL_REASON     9
#define NVME_VSD_FAIL_DETAIL    10

#define NVME_VSD_STAGE_SUBMIT    1
#define NVME_VSD_STAGE_COMPLETE  2
#define NVME_VSD_STAGE_VALIDATE  3
#define NVME_VSD_STAGE_SESSION   4

#define NVME_VSD_FAIL_LINKAGE    1
#define NVME_VSD_FAIL_LIMIT      2
#define NVME_VSD_FAIL_SIZE       3
#define NVME_VSD_FAIL_ALLOC      4
#define NVME_VSD_FAIL_DCB        5
#define NVME_VSD_FAIL_STATUS     6
#define NVME_VSD_FAIL_LENGTH     7
#define NVME_VSD_FAIL_PAYLOAD    8
#define NVME_VSD_FAIL_NO_REQUEST 9
#define NVME_VSD_FAIL_OWNER     10

/* On a failed completion or validation, Snapshot overlays the observed
 * I/O state. Counts are little-endian 32-bit values. Data is sampled from
 * the original, zero-initialized buffer, bounded by its allocation. */
#define NVME_VSD_FAIL_REQ_LENGTH  0
#define NVME_VSD_FAIL_IOR_COUNT   4
#define NVME_VSD_FAIL_IO_FLAGS    8
#define NVME_VSD_FAIL_DUMP_LENGTH 9
#define NVME_VSD_FAIL_DUMP       10
#define NVME_VSD_FAIL_DUMP_MAX   32

#define NVME_VSD_FAIL_SRB_MOVED      0x01
#define NVME_VSD_FAIL_SRB_DATA_MOVED 0x02
#define NVME_VSD_FAIL_IOR_DATA_MOVED 0x04
#define NVME_VSD_FAIL_DOUBLE_BUFFER  0x08

typedef struct NVME_VSD_DIAG_REPLY {
    unsigned char Status;
    unsigned char Token[NVME_VSD_DIAG_TOKEN_SIZE];
    unsigned char Identity[NVME_DIAG_ID_SIZE];
    unsigned char Snapshot[NVME_DIAG_SIZE];
} NVME_VSD_DIAG_REPLY;

#endif
