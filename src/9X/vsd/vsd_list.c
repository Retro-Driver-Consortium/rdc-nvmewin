/*
 * vsd_list.c - the pure half of NVMEWVSD.VXD; see vsd_list.h and record 30
 * sections 3.3 and 4.1 to 4.3. The claim names the NVMe miniport (README.md,
 * "Large requests on Windows 98 SE, Me and 95").
 *
 * Unsigned 32-bit arithmetic throughout; every sum of an address and a
 * length is checked before it is used. No file-scope static
 * (vsd_list.h).
 *
 * Copyright (c) 2026 Retro Driver Consortium. Original author: Yeo Kheng Meng.
 * SPDX-License-Identifier: BSD-3-Clause; see LICENSE at the top of the repository.
 *
 * From xHCI98's S98VSD.VXD, version 3.6.0.0
 * (https://github.com/yeokm1/xhci98, src/vsd/vsd_list.c, commit
 * 044021d0178de83f8c6b0818bc3aa1ecc10cc2f5). This layer claims NVMEWIN.
 * "Record 30" is xHCI98's design record for the layer
 * (docs/contributing/design/30-win9x-large-requests-vsd.md there); a
 * section with no record named is its.
 */

#include "vsd_list.h"
#define NVME_DIAG_PARSE_INLINE
#include "../../nvmevsd9x.h"

int VsdBytes(VSD_U32 count, int chars, unsigned shift, VSD_U32 *bytes)
{
    if (chars) {
        *bytes = count;
        return 1;
    }
    if (shift >= 32 || (shift != 0 && (count >> (32 - shift)) != 0)) {
        return 0;
    }
    *bytes = count << shift;
    return 1;
}

/* n bytes from a do not end below 2^32: their exclusive end a + n wraps
 * or is 2^32 itself, so a pointer past them cannot be formed. */
int VsdWraps(VSD_U32 a, VSD_U32 n)
{
    return n != 0 && a + n <= a;
}

/* Walk the logical list once, checking it: *nfrag, *sum and *first out. */
int VsdWalk(const VSD_REQ *req, const VSD_IO *io, VSD_U32 *nfrag,
            VSD_U32 *sum, VSD_U32 *first)
{
    VSD_U32 addr = req->BufferPtr;
    VSD_U32 count;
    VSD_U32 buf;
    VSD_U32 bytes;
    VSD_U32 n = 0;
    VSD_U32 s = 0;

    *first = 0;
    for (;;) {
        if (VsdWraps(addr, 8)) {
            return VSD_R_WRAP;
        }
        io->Desc(io->Ctx, addr, &count, &buf);
        if (count == 0) {
            break;
        }
        if (n == VSD_MAX_FRAGS) {
            return VSD_R_FRAGS;
        }
        if (!VsdBytes(count, req->Chars, req->Shift, &bytes)) {
            return VSD_R_COUNT;
        }
        if (VsdWraps(buf, bytes)) {
            return VSD_R_WRAP;
        }
        if (bytes > req->MaxXfer || s > req->MaxXfer - bytes) {
            return VSD_R_MAX;
        }
        if (n == 0) {
            *first = buf;
        }
        s += bytes;
        n++;
        addr += 8;
    }
    if (n == 0) {
        return VSD_R_EMPTY;
    }
    *nfrag = n;
    *sum = s;
    return VSD_OK;
}

/* Append one fragment's runs. */
int VsdAddFrag(const VSD_IO *io, VSD_U32 buf, VSD_U32 bytes, VSD_RUN *runs,
               VSD_U32 *scratch, VSD_U32 *nruns)
{
    VSD_U32 off = buf & (VSD_PAGE - 1);
    VSD_U32 pages = (off + bytes + VSD_PAGE - 1) / VSD_PAGE;
    VSD_U32 n = *nruns;
    VSD_U32 i;
    VSD_U32 phys;
    VSD_U32 chunk;
    VSD_U32 left = bytes;

    if (pages > VSD_SCRATCH) {
        return VSD_R_SCRATCH;
    }
    for (i = 0; i < pages; i++) {
        scratch[i] = 0;
    }
    if (io->Pte(io->Ctx, buf / VSD_PAGE, pages, scratch) == 0) {
        return VSD_R_PTE;
    }
    for (i = 0; i < pages; i++) {
        if ((scratch[i] & VSD_PTE_PRESENT) == 0) {
            return VSD_R_PRESENT;
        }
    }
    for (i = 0; i < pages; i++) {
        phys = (scratch[i] & VSD_PTE_FRAME) | (i == 0 ? off : 0);
        chunk = VSD_PAGE - (i == 0 ? off : 0);
        if (chunk > left) {
            chunk = left;
        }
        if (n != 0 && runs[n - 1].Len <= 0xFFFFFFFFUL - runs[n - 1].Addr &&
            runs[n - 1].Addr + runs[n - 1].Len == phys) {
            runs[n - 1].Len += chunk;
        } else {
            if (n == VSD_ROOM_RUNS) {
                return VSD_R_ROOM;
            }
            runs[n].Addr = phys;
            runs[n].Len = chunk;
            n++;
        }
        left -= chunk;
    }
    *nruns = n;
    return VSD_OK;
}

int VsdBuild(const VSD_REQ *req, const VSD_IO *io, VSD_RUN *runs,
             VSD_U32 *scratch, VSD_U32 *nruns, VSD_U32 *total)
{
    VSD_U32 want;
    VSD_U32 nfrag = 1;
    VSD_U32 sum;
    VSD_U32 first;
    VSD_U32 addr;
    VSD_U32 count;
    VSD_U32 buf;
    VSD_U32 bytes;
    VSD_U32 i;
    int r;

    *nruns = 0;
    *total = 0;
    if (!VsdBytes(req->XferCount, req->Chars, req->Shift, &want)) {
        return VSD_R_COUNT;
    }
    if (req->Sg) {
        r = VsdWalk(req, io, &nfrag, &sum, &first);
        if (r != VSD_OK) {
            return r;
        }
    } else {
        if (want > req->MaxXfer) {
            return VSD_R_MAX;
        }
        sum = want;
        first = req->BufferPtr;
    }
    if (sum < want) {
        return VSD_R_COVER;
    }
    if (VsdWraps(first, want)) {
        return VSD_R_WRAP;
    }
    if (req->SrbValid && req->SrbLength != 0) {
        if (sum < req->SrbLength) {
            return VSD_R_SRB_COVER;
        }
        /* The SRB's DataBuffer is not read: at this layer it is not set
         * yet (0, or the last request's value in a reused SRB, seen on the
         * 98 SE emulator); SCSIPORT.PDR sets it below from the IOR, the
         * linear buffer or the first fragment, which is the list's first
         * byte by construction (xHCI98's reading of SCSIPORT.PDR for
         * Stor98, record 30 section 2.2 item 5). */
        if (VsdWraps(first, req->SrbLength)) {
            return VSD_R_WRAP;
        }
    }
    if (!req->Sg) {
        if (VsdWraps(first, sum)) {
            return VSD_R_WRAP;
        }
        r = VsdAddFrag(io, first, sum, runs, scratch, nruns);
        if (r != VSD_OK) {
            *nruns = 0;
            return r;
        }
        *total = sum;
        return VSD_OK;
    }
    addr = req->BufferPtr;
    for (i = 0; i < nfrag; i++) {
        io->Desc(io->Ctx, addr, &count, &buf);
        if (!VsdBytes(count, req->Chars, req->Shift, &bytes) || bytes == 0) {
            *nruns = 0;
            return VSD_R_COUNT;
        }
        r = VsdAddFrag(io, buf, bytes, runs, scratch, nruns);
        if (r != VSD_OK) {
            *nruns = 0;
            return r;
        }
        addr += 8;
    }
    *total = sum;
    return VSD_OK;
}

/* "nvmewin" in any letter case, with a NUL or space in byte eight: the port
 * name is the miniport file's base name, and the miniport INF installs its
 * miniport as nvmewin.mpd (README.md, "Large requests on Windows 98 SE,
 * Me and 95"). */
int VsdClaimTest(const unsigned char *port, VSD_U32 devflags, VSD_U32 dmd,
                 VSD_U32 maxxfer)
{
    const char *want = "nvmewin";
    unsigned i;
    unsigned char c;

    if (devflags & (VSD_DCB_DEV_LOGICAL | VSD_DCB_DEV_RMM)) {
        return VSD_C_LOGICAL;
    }
    for (i = 0; i < 7; i++) {
        c = port[i];
        if (c >= 'A' && c <= 'Z') {
            c = (unsigned char)(c - 'A' + 'a');
        }
        if (c != (unsigned char)want[i]) {
            return VSD_C_PORT;
        }
    }
    if (port[7] != '\0' && port[7] != ' ') {
        return VSD_C_PORT;
    }
    if ((dmd & VSD_DMD_PHYS_SGD) == 0) {
        return VSD_C_NOPHYS;
    }
    if (maxxfer > VSD_MAX_XFER) {
        return VSD_C_MAX;
    }
    return VSD_CLAIM;
}

/* IOR.H's function codes that carry no data by their definition. */
int VsdNoDataFunc(unsigned func)
{
    switch (func) {
    case 0x03:  /* IOR_CANCEL */
    case 0x05:  /* IOR_MEDIA_CHECK */
    case 0x06:  /* IOR_MEDIA_CHECK_RESET */
    case 0x07:  /* IOR_LOAD_MEDIA */
    case 0x08:  /* IOR_EJECT_MEDIA */
    case 0x09:  /* IOR_LOCK_MEDIA */
    case 0x0A:  /* IOR_UNLOCK_MEDIA */
    case 0x10:  /* IOR_CLEAR_QUEUE */
    case 0x11:  /* IOR_DOS_RESET */
    case 0x23:  /* IOR_RESTART_QUEUE */
    case 0x24:  /* IOR_ABORT_QUEUE */
    case 0x25:  /* IOR_SPIN_DOWN */
    case 0x26:  /* IOR_SPIN_UP */
    case 0x27:  /* IOR_FLUSH_DRIVE */
    case 0x28:  /* IOR_FLUSH_DRIVE_AND_DISCARD */
        return 1;
    default:
        return 0;
    }
}

/* IORF_PHYS_SGDS takes no part in the decision (vsd_list.h). */
int VsdPlan(VSD_U32 flags, VSD_U32 count, unsigned func, VSD_U32 srbLen)
{
    int srb = (flags & VSD_IORF_SRB_VALID) != 0;

    if (!srb) {
        srbLen = 0;
    }
    if (count == 0 || VsdNoDataFunc(func)) {
        return srbLen != 0 ? VSD_P_SRB_NODATA : VSD_P_NODATA;
    }
    return srb ? VSD_P_BUILD : VSD_P_NO_SRB;
}

unsigned VsdDiagCdb(unsigned char *cdb, int snapshot, unsigned lun)
{
    unsigned i;

    for (i = 0; i < 10; i++) cdb[i] = 0;
    cdb[1] = (unsigned char)((lun & 7) << 5);
    if (snapshot) {
        cdb[0] = NVME_DIAG_READ_BUFFER;
        cdb[1] |= NVME_DIAG_MODE;
        cdb[2] = NVME_DIAG_BUFFER_ID;
        cdb[8] = NVME_DIAG_SIZE;
        return 10;
    }
    cdb[0] = NVME_DIAG_INQUIRY;
    cdb[1] |= 1;
    cdb[2] = NVME_DIAG_VPD;
    cdb[4] = NVME_DIAG_ID_SIZE;
    return 6;
}

int VsdDiagValid(const unsigned char *data, unsigned bytes, int snapshot)
{
    if (snapshot) return NvmeDiagParse9x(data, bytes);
    return NvmeDiagParseIdentity9x(data, bytes);
}

void VsdDiagPut32(unsigned char *out, unsigned value)
{
    unsigned i;

    for (i = 0; i < 4; i++) out[i] = (unsigned char)(value >> (i * 8));
}

unsigned VsdDiagFail(NVME_VSD_DIAG_REPLY *reply, unsigned stage, unsigned reason,
                     unsigned opcode, unsigned detail)
{
    unsigned i;

    for (i = 0; i < sizeof(reply->Identity); i++) reply->Identity[i] = 0;
    for (i = 0; i < sizeof(reply->Snapshot); i++) reply->Snapshot[i] = 0;
    reply->Identity[NVME_VSD_FAIL_STAGE] = (unsigned char)stage;
    reply->Identity[NVME_VSD_FAIL_REASON] = (unsigned char)reason;
    reply->Identity[NVME_VSD_FAIL_OPCODE] = (unsigned char)opcode;
    VsdDiagPut32(reply->Identity + NVME_VSD_FAIL_DETAIL, detail);
    return NVME_VSD_DIAG_FAILED;
}

unsigned VsdDiagResult(NVME_VSD_DIAG_REPLY *reply, int snapshot, unsigned ior,
                       unsigned srb, unsigned scsi, const unsigned char *sense,
                       unsigned senseBytes, const unsigned char *data,
                       unsigned transferred, int sameDisk)
{
    unsigned reason;
    unsigned char *id = reply->Identity;

    /* The DDK's HELPVSD (VSDCO.ASM) says to use the SRB above SCSIPORT.
     * Our pass-through can complete with the original IOR status still
     * set. Accept that sentinel here and keep checking IOS errors. */
    if ((ior > VSD_IORS_SUCCESS_WITH_ECC && ior != VSD_IORS_CMD_IN_PROGRESS) ||
        srb != VSD_SRB_SUCCESS || scsi)
        reason = NVME_VSD_FAIL_STATUS;
    else if (transferred != (snapshot ? NVME_DIAG_SIZE : NVME_DIAG_ID_SIZE))
        reason = NVME_VSD_FAIL_LENGTH;
    else if (!VsdDiagValid(data, transferred, snapshot))
        reason = NVME_VSD_FAIL_PAYLOAD;
    else if (!sameDisk)
        reason = NVME_VSD_FAIL_DCB;
    else
        return NVME_VSD_DIAG_READY;

    VsdDiagFail(reply, reason == NVME_VSD_FAIL_STATUS ? NVME_VSD_STAGE_COMPLETE :
                NVME_VSD_STAGE_VALIDATE, reason,
                snapshot ? NVME_DIAG_READ_BUFFER : NVME_DIAG_INQUIRY, transferred);
    id[NVME_VSD_FAIL_IOR] = (unsigned char)ior;
    id[NVME_VSD_FAIL_IOR + 1] = (unsigned char)(ior >> 8);
    id[NVME_VSD_FAIL_SRB] = (unsigned char)srb;
    id[NVME_VSD_FAIL_SCSI] = (unsigned char)scsi;
    if ((srb & VSD_SRB_AUTOSENSE_VALID) && senseBytes >= 14 &&
        ((sense[0] & 0x7E) == 0x70) && sense[7] >= 6) {
        id[NVME_VSD_FAIL_KEY] = sense[2] & 0x0F;
        id[NVME_VSD_FAIL_ASC] = sense[12];
        id[NVME_VSD_FAIL_ASCQ] = sense[13];
    }
    return NVME_VSD_DIAG_FAILED;
}

int VsdDiagBuffers(VSD_U32 in, VSD_U32 inBytes, VSD_U32 out, VSD_U32 outBytes,
                   VSD_U32 returned, VSD_U32 overlapped)
{
    /* Win32 private/shared user arenas end at the system arena (3 GiB).
     * Check the byte spans actually written and keep the two outputs apart. */
    return (inBytes == 0 || (inBytes == NVME_VSD_DIAG_TOKEN_SIZE &&
            in >= 0x10000UL && in <= 0xC0000000UL - inBytes)) &&
           overlapped == 0 && outBytes >= sizeof(NVME_VSD_DIAG_REPLY) &&
           out >= 0x10000UL && out <= 0xC0000000UL - sizeof(NVME_VSD_DIAG_REPLY) &&
           returned >= 0x10000UL && returned <= 0xBFFFFFFCUL &&
           (out + sizeof(NVME_VSD_DIAG_REPLY) <= returned || returned + 4 <= out);
}

int VsdDiagUserPages(const VSD_IO *io, VSD_U32 addr, unsigned bytes, int write)
{
    VSD_U32 ptes[2] = { 0, 0 };
    VSD_U32 page = addr / VSD_PAGE;
    VSD_U32 count;
    /* VMM.H P_PRES, P_USER and P_WRITE. */
    VSD_U32 mask = VSD_PTE_PRESENT | VSD_PTE_USER | (write ? VSD_PTE_WRITE : 0UL);
    VSD_U32 i;

    if (!bytes || VsdWraps(addr, bytes)) return 0;
    count = (addr + bytes - 1) / VSD_PAGE - page + 1;
    if (count > 2 || !io->Pte(io->Ctx, page, count, ptes)) return 0;
    for (i = 0; i < count; i++) {
        if ((ptes[i] & mask) != mask) return 0;
    }
    return 1;
}

VSD_U32 VsdDiagNextId(VSD_U32 *sequence)
{
    *sequence = (*sequence + 1) & 0xFFFFFFFFUL;
    if (!*sequence) *sequence = 1;
    return *sequence;
}

/* Zero reads an entry; a nonzero generation records it. */
VSD_U32 VsdDiagClaim(VSD_CLAIM_ENTRY *claims, VSD_U32 dcb, VSD_U32 generation)
{
    VSD_CLAIM_ENTRY *entry = 0;
    unsigned i;

    for (i = 0; i < VSD_DIAG_CLAIMS; i++) {
        if (claims[i].Dcb == dcb) {
            if (!generation) return claims[i].Generation;
            entry = &claims[i];
            break;
        }
        if (!claims[i].Dcb && !entry) entry = &claims[i];
    }
    if (!entry || !generation) return 0;
    entry->Dcb = dcb;
    entry->Generation = generation;
    return generation;
}

void VsdDiagUnclaim(VSD_CLAIM_ENTRY *claims, VSD_U32 dcb)
{
    unsigned i;

    for (i = 0; i < VSD_DIAG_CLAIMS; i++) {
        if (claims[i].Dcb == dcb) {
            claims[i].Dcb = 0;
            claims[i].Generation = 0;
            return;
        }
    }
}

int VsdDiagAcquire(VSD_DIAG_OWNER *owner, VSD_U32 device, VSD_U32 process,
                   VSD_U32 token, VSD_U32 now)
{
    if (owner->Token) return 0;
    owner->Device = device;
    owner->Process = process;
    owner->Token = token;
    owner->Started = now;
    return 1;
}

int VsdDiagOwns(const VSD_DIAG_OWNER *owner, VSD_U32 device, VSD_U32 process)
{
    return owner->Token && owner->Device == device && owner->Process == process;
}

int VsdDiagToken(const VSD_DIAG_OWNER *owner, VSD_U32 device, VSD_U32 process,
                 VSD_U32 token)
{
    return VsdDiagOwns(owner, device, process) && owner->Token == token;
}

int VsdDiagExpired(const VSD_DIAG_OWNER *owner, VSD_U32 now)
{
    return owner->Token && ((now - owner->Started) & 0xFFFFFFFFUL) >= VSD_DIAG_LEASE_TICKS;
}

int VsdDiagIoComplete(int *state)
{
    if (*state == VSD_DIAG_IO_ABANDONED) return 1;
    *state = VSD_DIAG_IO_DONE;
    return 0;
}

int VsdDiagIoAbandon(int *state)
{
    if (*state == VSD_DIAG_IO_DONE) return 1;
    *state = VSD_DIAG_IO_ABANDONED;
    return 0;
}
