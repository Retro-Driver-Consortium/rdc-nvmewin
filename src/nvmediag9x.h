/*
 * The C9h identity and 3Ch data-mode selector follow Stor98 in xHCI98
 * 3.6.0.0, commit 044021d01, src/stor98/src/nvme2k_scsi.c and
 * src/stor98/src/pfstat.c. The NVMEWIN wire layout is defined here.
 *
 * Copyright (c) 2025, Dominik Behr (nvme2k)
 * Windows 9x/NT4 port and changes (nvme9x/nvment): Copyright (c) SweetLow
 * Copyright (c) 2026, Yeo Kheng Meng
 * All rights reserved.
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice,
 *    this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. Neither the name of the copyright holder nor the names of its
 *    contributors may be used to endorse or promote products derived from
 *    this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
 * LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */
#ifndef NVME_DIAG9X_H
#define NVME_DIAG9X_H

#define NVME_DIAG_INQUIRY       0x12
#define NVME_DIAG_VPD           0xC9
#define NVME_DIAG_READ_BUFFER   0x3C
#define NVME_DIAG_MODE          0x02
#define NVME_DIAG_BUFFER_ID     0x53
#define NVME_DIAG_VERSION       1
#define NVME_DIAG_ID_SIZE       16
#define NVME_DIAG_SIZE          60           /* C1 and VSD wire size */
#define NVME_DIAG_SPLIT_SIZE    72           /* extended ASPI reply */
#define NVME_DIAG_REFUSE        0xFFFFFFFFU
#define NVME_DIAG_END_MARKER    0x454E4F44U
#define NVME_DIAG_POLLING       0x00000001U   /* NVMEWIN_INFO_POLLING in Flags */

/* The Win98 VxD linker cannot link Watcom's out-of-line static symbols. */
#ifndef NVME_DIAG_PARSE_INLINE
#define NVME_DIAG_PARSE_INLINE static __inline
#endif

typedef struct {
    unsigned int LargestSrb;
    unsigned int SmallSrbs;
    unsigned int LargeSrbs;
    unsigned int LimitRejectedSrbs;
} NVME_SRB_SIZES9X;

typedef struct {
    unsigned int SplitSrbs;
    unsigned int SplitChildrenIssued;
} NVME_SPLIT_STATS9X;

static __inline void NvmeDiagIncrement9x(unsigned int *Count)
{
    if (*Count != 0xFFFFFFFFU) ++*Count;
}

static __inline void NvmeDiagAdmission9x(NVME_SRB_SIZES9X *Sizes, unsigned int Bytes)
{
    if (Bytes == 0) return;
    if (Bytes > Sizes->LargestSrb) Sizes->LargestSrb = Bytes;
    if (Bytes <= 64512U) NvmeDiagIncrement9x(&Sizes->SmallSrbs);
    if (Bytes > 524288U) NvmeDiagIncrement9x(&Sizes->LargeSrbs);
}

static __inline void NvmeDiagRejected9x(NVME_SRB_SIZES9X *Sizes)
{
    NvmeDiagIncrement9x(&Sizes->LimitRejectedSrbs);
}

/* The port can supply fewer bytes than the allocation in the CDB. */
static __inline unsigned int NvmeDiagLength9x(const unsigned char *Cdb, unsigned int CdbLength,
    int DataInOnly, int HasBuffer, unsigned int TransferLength, unsigned int ResponseLength)
{
    unsigned int alloc;

    if (CdbLength == 0)
        return NVME_DIAG_REFUSE;
    if (Cdb[0] == NVME_DIAG_INQUIRY) {
        if (CdbLength != 6 || (Cdb[1] & 0x1F) != 1 ||
            Cdb[2] != NVME_DIAG_VPD || Cdb[5] != 0)
            return NVME_DIAG_REFUSE;
        alloc = ((unsigned int)Cdb[3] << 8) | Cdb[4];
    } else {
        if (CdbLength != 10 || Cdb[0] != NVME_DIAG_READ_BUFFER ||
            (Cdb[1] & 0x1F) != NVME_DIAG_MODE || Cdb[2] != NVME_DIAG_BUFFER_ID ||
            Cdb[3] != 0 || Cdb[4] != 0 || Cdb[5] != 0 || Cdb[9] != 0)
            return NVME_DIAG_REFUSE;
        alloc = ((unsigned int)Cdb[6] << 16) | ((unsigned int)Cdb[7] << 8) | Cdb[8];
    }
    if (alloc == 0 && TransferLength == 0) return 0;
    if (!DataInOnly || (!HasBuffer && TransferLength != 0))
        return NVME_DIAG_REFUSE;
    if (alloc > TransferLength) alloc = TransferLength;
    return alloc < ResponseLength ? alloc : ResponseLength;
}

static __inline void NvmeDiagPut32(unsigned char *Out, unsigned int Value)
{
    Out[0] = (unsigned char)Value;
    Out[1] = (unsigned char)(Value >> 8);
    Out[2] = (unsigned char)(Value >> 16);
    Out[3] = (unsigned char)(Value >> 24);
}

NVME_DIAG_PARSE_INLINE unsigned int NvmeDiagGet32(const unsigned char *In)
{
    return In[0] | ((unsigned int)In[1] << 8) | ((unsigned int)In[2] << 16) |
           ((unsigned int)In[3] << 24);
}

static __inline void NvmeDiagSignature9x(unsigned char *Out)
{
    NvmeDiagPut32(Out, 0x454D564EU);
    NvmeDiagPut32(Out + 4, 0x004E4957U);
}

NVME_DIAG_PARSE_INLINE int NvmeDiagHasSignature9x(const unsigned char *In)
{
    return NvmeDiagGet32(In) == 0x454D564EU && NvmeDiagGet32(In + 4) == 0x004E4957U;
}

static __inline void NvmeDiagIdentity9x(unsigned char *Out, unsigned int Bus, unsigned int Slot)
{
    Out[0] = 0;
    Out[1] = NVME_DIAG_VPD;
    Out[2] = 0;
    Out[3] = NVME_DIAG_ID_SIZE - 4;
    NvmeDiagSignature9x(Out + 4);
    Out[12] = NVME_DIAG_VERSION;
    Out[13] = (unsigned char)Bus;
    Out[14] = (unsigned char)(Slot & 31);
    Out[15] = (unsigned char)((Slot >> 5) & 7);
}

NVME_DIAG_PARSE_INLINE int NvmeDiagParseIdentity9x(const unsigned char *In, unsigned int Length)
{
    return Length >= NVME_DIAG_ID_SIZE && In[0] == 0 && In[1] == NVME_DIAG_VPD &&
           In[2] == 0 && In[3] == NVME_DIAG_ID_SIZE - 4 && NvmeDiagHasSignature9x(In + 4) &&
           In[12] == NVME_DIAG_VERSION && In[14] < 32 && In[15] < 8;
}

/* Byte offsets of the little-endian READ BUFFER fields. */
#define NVME_DIAG_MAX_TRANSFER    16
#define NVME_DIAG_FLAGS           20
#define NVME_DIAG_POLL_WHY        24
#define NVME_DIAG_INTERRUPTS      28
#define NVME_DIAG_IO_QUEUES       32
#define NVME_DIAG_IO_ENTRIES      36
#define NVME_DIAG_LARGEST_SRB     40
#define NVME_DIAG_SMALL_SRBS      44
#define NVME_DIAG_LARGE_SRBS      48
#define NVME_DIAG_REJECTED_SRBS   52
#define NVME_DIAG_END             56
#define NVME_DIAG_SPLIT_SRBS      60
#define NVME_DIAG_SPLIT_CHILDREN  64
#define NVME_DIAG_SPLIT_END       68

NVME_DIAG_PARSE_INLINE int NvmeDiagParse9x(const unsigned char *In, unsigned int Length)
{
    return Length >= NVME_DIAG_SIZE && NvmeDiagHasSignature9x(In) &&
           NvmeDiagGet32(In + 8) == NVME_DIAG_VERSION && NvmeDiagGet32(In + 12) == NVME_DIAG_SIZE &&
           NvmeDiagGet32(In + NVME_DIAG_END) == NVME_DIAG_END_MARKER;
}

static __inline int NvmeDiagParseSplit9x(const unsigned char *In, unsigned int Length)
{
    if (NvmeDiagParse9x(In, Length)) return 1;
    return Length >= NVME_DIAG_SPLIT_SIZE && NvmeDiagHasSignature9x(In) &&
           NvmeDiagGet32(In + 8) == NVME_DIAG_VERSION &&
           NvmeDiagGet32(In + 12) == NVME_DIAG_SPLIT_SIZE &&
           NvmeDiagGet32(In + NVME_DIAG_END) == NVME_DIAG_END_MARKER &&
           NvmeDiagGet32(In + NVME_DIAG_SPLIT_END) == NVME_DIAG_END_MARKER;
}

#endif
