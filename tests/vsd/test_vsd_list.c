/*
 * test_vsd_list.c - NVMEWVSD.VXD's pure half (src\9X\vsd\vsd_list.c;
 * record 30 section 9.1): the claim's tests, the function table, and the
 * physical list from page-table entries with its every refusal. The claim's
 * cases use the NVMe miniport port name, nvmewin.
 *
 * A fake page table maps linear page L to the entry pte[L - base]; a fake
 * logical list is an array of (count, buffer) pairs at a linear address.
 *
 * Built and run on the host by tests\vsd\run.cmd.
 *
 * Copyright (c) 2026 Retro Driver Consortium. Original author: Yeo Kheng Meng.
 * SPDX-License-Identifier: BSD-3-Clause; see LICENSE at the top of the repository.
 *
 * From xHCI98's S98VSD.VXD, version 3.6.0.0
 * (https://github.com/yeokm1/xhci98, test/test_vsd_list.c, commit
 * 044021d0178de83f8c6b0818bc3aa1ecc10cc2f5). This layer claims NVMEWIN.
 * "Record 30" is xHCI98's design record for the layer
 * (docs/contributing/design/30-win9x-large-requests-vsd.md there); a
 * section with no record named is its.
 */

#include <string.h>
#include "vsd_list.h"
#include "../../src/nvmevsd9x.h"
#include "test_harness.h"

#define FAKE_BASE   0x80000UL       /* first linear page of the fake table */
#define FAKE_PAGES  4096UL

static VSD_U32 pte[FAKE_PAGES];
static int pteFail;
static VSD_U32 pteCalls;
static VSD_U32 descAddr;
static VSD_U32 desc[600][2];

static VSD_U32 fake_pte(void *ctx, VSD_U32 page, VSD_U32 npages, VSD_U32 *out)
{
    VSD_U32 i;
    (void)ctx;
    pteCalls++;
    if (pteFail) {
        return 0;
    }
    for (i = 0; i < npages; i++) {
        if (page + i < FAKE_BASE || page + i - FAKE_BASE >= FAKE_PAGES) {
            out[i] = 0;
        } else {
            out[i] = pte[page + i - FAKE_BASE];
        }
    }
    return 1;
}

static void fake_desc(void *ctx, VSD_U32 addr, VSD_U32 *count, VSD_U32 *buf)
{
    VSD_U32 k = (addr - descAddr) / 8;
    (void)ctx;
    *count = desc[k][0];
    *buf = desc[k][1];
}

static VSD_IO io = { fake_pte, fake_desc, 0 };
static VSD_RUN runs[VSD_ROOM_RUNS + 4];
static VSD_U32 scratch[VSD_SCRATCH + 4];

/* Frames: contiguous from frame f0 (step 1), alternating (step 2), or
 * reversed (step -1). */
static void frames(VSD_U32 f0, int step)
{
    VSD_U32 i;
    for (i = 0; i < FAKE_PAGES; i++) {
        long f = (long)f0 + (long)i * step;
        pte[i] = ((VSD_U32)f << 12) | 0x67UL;
    }
}

static VSD_U32 lin(VSD_U32 pageOff, VSD_U32 byteOff)
{
    return (FAKE_BASE + pageOff) * VSD_PAGE + byteOff;
}

static void req_linear(VSD_REQ *r, VSD_U32 buf, VSD_U32 bytes)
{
    memset(r, 0, sizeof(*r));
    r->BufferPtr = buf;
    r->XferCount = bytes;
    r->Chars = 1;
    r->MaxXfer = VSD_MAX_XFER;
}

/* The list covers exactly the buffer, run by run, per the fake table. */
static int list_matches(VSD_U32 buf, VSD_U32 bytes, VSD_U32 n)
{
    VSD_U32 k = 0;
    VSD_U32 off = 0;
    VSD_U32 i;
    for (i = 0; i < n; i++) {
        VSD_U32 j;
        for (j = 0; j < runs[i].Len; j++, off++) {
            VSD_U32 a = buf + off;
            VSD_U32 p = a / VSD_PAGE - FAKE_BASE;
            VSD_U32 want = (pte[p] & VSD_PTE_FRAME) | (a & (VSD_PAGE - 1));
            if (runs[i].Addr + j != want) {
                return 0;
            }
        }
        k += runs[i].Len;
    }
    return k == bytes && off == bytes;
}

static void test_linear(void)
{
    VSD_REQ r;
    VSD_U32 n;
    VSD_U32 t;
    static const VSD_U32 offs[4] = { 0, 1, 512, 4095 };
    static const VSD_U32 sizes[5] = { 1, 4096, 65536, 1048576, VSD_MAX_XFER };
    int s;
    int o;
    int k;

    for (k = 0; k < 3; k++) {
        frames(k == 2 ? 0x30000UL : 0x1000UL, k == 0 ? 1 : (k == 1 ? 2 : -1));
        for (s = 0; s < 5; s++) {
            for (o = 0; o < 4; o++) {
                VSD_U32 buf = lin(3, offs[o]);
                req_linear(&r, buf, sizes[s]);
                CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_OK &&
                      t == sizes[s] && list_matches(buf, sizes[s], n),
                      "a linear buffer becomes its runs");
                if (k == 0) {
                    CHECK(n == 1, "contiguous frames: one run");
                } else if (sizes[s] > 4096 || offs[o] + sizes[s] > 4096) {
                    CHECK(n > 1, "discontiguous frames: a run a page");
                }
            }
        }
    }
    frames(0x1000UL, 2);
    pteCalls = 0;
    req_linear(&r, lin(0, 0), VSD_MAX_XFER);
    CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_OK && pteCalls == 1,
          "one page-table call for a linear buffer");
    CHECK(n == VSD_MAX_PAGES, "2 MiB on alternating frames: 512 runs");
    req_linear(&r, lin(0, 1), VSD_MAX_XFER);
    CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_OK &&
          n == VSD_MAX_PAGES + 1, "2 MiB at offset 1: 513 runs");
    req_linear(&r, lin(0, 0), VSD_MAX_XFER + 1);
    CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_R_MAX && n == 0,
          "over the maximum refused");
    req_linear(&r, lin(0, 0), 8192);
    r.MaxXfer = 4096;
    CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_R_MAX,
          "the DCB's smaller maximum holds");
}

static void test_counts(void)
{
    VSD_U32 b;
    VSD_REQ r;
    VSD_U32 n;
    VSD_U32 t;

    CHECK(VsdBytes(8, 0, 9, &b) && b == 4096, "8 sectors of 512");
    CHECK(VsdBytes(1, 0, 12, &b) && b == 4096, "1 sector of 4096");
    CHECK(!VsdBytes(0x00800000UL, 0, 9, &b), "a shift that overflows refused");
    CHECK(VsdBytes(0x007FFFFFUL, 0, 9, &b) && b == 0xFFFFFE00UL,
          "the largest count that does not overflow");
    CHECK(VsdBytes(77, 1, 9, &b) && b == 77, "a byte count");
    frames(0x1000UL, 1);
    req_linear(&r, lin(0, 0), 16);
    r.Chars = 0;
    r.Shift = 9;
    CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_OK && t == 8192,
          "sector counts at shift 9");
    r.XferCount = 0x01000000UL;
    CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_R_COUNT,
          "an overflowing sector count refused");
}

static void test_pte(void)
{
    VSD_REQ r;
    VSD_U32 n;
    VSD_U32 t;
    VSD_U32 where[3];
    int i;

    frames(0x1000UL, 1);
    req_linear(&r, lin(0, 0), 16384);
    pteFail = 1;
    CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_R_PTE && n == 0,
          "the page-table service failing: refused, no entry read");
    pteFail = 0;
    where[0] = 0;
    where[1] = 1;
    where[2] = 3;
    for (i = 0; i < 3; i++) {
        frames(0x1000UL, 1);
        pte[where[i]] &= ~VSD_PTE_PRESENT;
        CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_R_PRESENT,
              "a page not present refused (first, middle, last)");
    }
    frames(0x1000UL, 1);
    req_linear(&r, 0xFFFFF000UL, 8192);
    CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_R_WRAP,
          "a linear buffer that wraps refused");
}

static void sg_setup(VSD_U32 at, VSD_U32 nfr)
{
    descAddr = at;
    desc[nfr][0] = 0;
    desc[nfr][1] = 0;
}

static void req_sg(VSD_REQ *r, VSD_U32 count)
{
    memset(r, 0, sizeof(*r));
    r->BufferPtr = descAddr;
    r->XferCount = count;
    r->Sg = 1;
    r->Chars = 1;
    r->MaxXfer = VSD_MAX_XFER;
}

static void test_sg(void)
{
    VSD_REQ r;
    VSD_U32 n;
    VSD_U32 t;
    VSD_U32 i;
    VSD_U32 sum;

    /* Two fragments that merge across their boundary. */
    frames(0x1000UL, 1);
    sg_setup(0x10000UL, 2);
    desc[0][0] = 4096; desc[0][1] = lin(0, 0);
    desc[1][0] = 4096; desc[1][1] = lin(1, 0);
    req_sg(&r, 8192);
    CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_OK && n == 1 &&
          t == 8192, "fragments physically next: one run");
    desc[1][1] = lin(5, 0);
    CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_OK && n == 2,
          "fragments apart: two runs");

    /* A review's counterexample: sixteen 512-byte fragments and one of
     * 2 MiB - 8 KiB, each at page offset 4092, discontiguous frames. */
    frames(0x1000UL, 2);
    sg_setup(0x10000UL, 17);
    sum = 0;
    for (i = 0; i < 16; i++) {
        desc[i][0] = 512;
        desc[i][1] = lin(i * 4, 4092);
        sum += 512;
    }
    desc[16][0] = VSD_MAX_XFER - 8192;
    desc[16][1] = lin(100, 4092);
    sum += VSD_MAX_XFER - 8192;
    req_sg(&r, sum);
    CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_OK && n == 543 &&
          t == sum, "543 pages within the room");

    /* 255 fragments then the terminator; a 256th non-zero descriptor. */
    sg_setup(0x10000UL, 255);
    for (i = 0; i < 255; i++) {
        desc[i][0] = 512;
        desc[i][1] = lin(i * 2, 0);
    }
    req_sg(&r, 255UL * 512);
    CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_OK && n == 255,
          "255 fragments and a terminator");
    desc[255][0] = 512;
    desc[255][1] = lin(600, 0);
    desc[256][0] = 0;
    CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_R_FRAGS,
          "a 256th non-zero descriptor refused");

    /* Coverage of the IOR's count. */
    frames(0x1000UL, 1);
    sg_setup(0x10000UL, 1);
    desc[0][0] = 512;
    desc[0][1] = lin(0, 0);
    req_sg(&r, 4096);
    CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_R_COVER,
          "a list covering fewer bytes than the count refused");
    req_sg(&r, 512);
    CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_OK,
          "a list covering as many bytes");
    req_sg(&r, 256);
    CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_OK && t == 512,
          "a list covering more bytes (walked to the terminator)");
    sg_setup(0x10000UL, 0);
    req_sg(&r, 512);
    CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_R_EMPTY,
          "an empty list under a non-zero count refused");

    /* Sums and addresses. */
    sg_setup(0x10000UL, 2);
    desc[0][0] = VSD_MAX_XFER;
    desc[0][1] = lin(0, 0);
    desc[1][0] = 512;
    desc[1][1] = lin(600, 0);
    req_sg(&r, 512);
    CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_R_MAX,
          "a sum over the maximum refused");
    sg_setup(0xFFFFFFFCUL, 1);
    req_sg(&r, 512);
    CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_R_WRAP,
          "a descriptor pointer that wraps refused");
    sg_setup(0xFFFFFFF0UL, 1);
    desc[0][0] = 512;
    desc[0][1] = lin(0, 0);
    req_sg(&r, 512);
    CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_R_WRAP,
          "a terminator that would end at 2^32 refused");
    sg_setup(0x10000UL, 1);
    desc[0][0] = 8192;
    desc[0][1] = 0xFFFFF000UL;
    req_sg(&r, 8192);
    CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_R_WRAP,
          "a fragment that wraps refused");
}

static void test_srb(void)
{
    VSD_REQ r;
    VSD_U32 n;
    VSD_U32 t;

    frames(0x1000UL, 1);
    req_linear(&r, lin(0, 0), 4096);
    r.SrbValid = 1;
    r.SrbBuffer = lin(0, 0);
    r.SrbLength = 4097;
    CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_R_SRB_COVER,
          "an SRB longer than the list refused");
    r.SrbLength = 4096;
    CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_OK,
          "an SRB as long as the list");
    r.SrbLength = 2048;
    CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_OK,
          "an SRB shorter than the list");
    r.SrbBuffer = lin(0, 4);
    CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_OK,
          "an SRB's DataBuffer (set by SCSIPORT below) is not read");
    r.SrbBuffer = 0;
    r.SrbLength = 4096;
    CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_OK,
          "an SRB whose DataBuffer SCSIPORT has yet to set (0)");
    r.SrbLength = 4097;
    CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_R_SRB_COVER,
          "... still held to the list's length");

    /* Fragments each whole while DataBuffer + DataTransferLength wraps. */
    sg_setup(0x10000UL, 2);
    desc[0][0] = 4096;
    desc[0][1] = 0xFFFFF000UL;
    desc[1][0] = 4096;
    desc[1][1] = lin(0, 0);
    req_sg(&r, 4096);
    CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_R_WRAP,
          "a first fragment ending exactly at 2^32 refused");
    CHECK(VsdWraps(0xFFFFFFF8UL, 8) && !VsdWraps(0xFFFFFFF0UL, 8) &&
          !VsdWraps(0, 0) && VsdWraps(1, 0xFFFFFFFFUL),
          "the exclusive end at 2^32 is a wrap");
    req_sg(&r, 8192);
    CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_R_WRAP,
          "the first byte plus the count wrapping refused (no SRB)");
    desc[0][1] = 0xFFFFE000UL;
    req_sg(&r, 4096);
    r.SrbValid = 1;
    r.SrbBuffer = 0xFFFFE000UL;
    r.SrbLength = 8192;
    CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_R_WRAP,
          "the SRB's range ending at 2^32 refused");
}

static void test_claim(void)
{
    static const unsigned char s1[8] = { 'n', 'v', 'm', 'e', 'w', 'i', 'n', 0 };
    static const unsigned char s2[8] = { 'N', 'V', 'M', 'E', 'W', 'I', 'N', ' ' };
    static const unsigned char s3[8] = { 'n', 'v', 'm', 'e', 'w', 'i', 0, 0 };
    static const unsigned char s4[8] = { 'n', 'v', 'm', 'e', '2', 'k', 0, 0 };
    static const unsigned char s5[8] = { 's', 't', 'o', 'r', '9', '8', 0, 0 };
    static const unsigned char s6[8] = { 'n', 'v', 'm', 'e', 'w', 'i', 'n', 'x' };
    static const unsigned char old[8] = { 'n', 'v', 'm', 'e', 'n', 't', '9', 'x' };
    static const unsigned char old9x[8] = { 'n', 'v', 'm', 'e', 'w', '9', 'x', 0 };

    CHECK(VsdClaimTest(s1, 0, VSD_DMD_PHYS_SGD, 0x80000UL) == VSD_CLAIM,
          "nvmewin claimed");
    CHECK(VsdClaimTest(s2, 0, VSD_DMD_PHYS_SGD, VSD_MAX_XFER) == VSD_CLAIM,
          "NVMEWIN claimed, at 2 MiB");
    CHECK(VsdClaimTest(s3, 0, VSD_DMD_PHYS_SGD, 0x80000UL) == VSD_C_PORT,
          "nvmewi not claimed");
    CHECK(VsdClaimTest(s4, 0, VSD_DMD_PHYS_SGD, 0x80000UL) == VSD_C_PORT,
          "nvme2k not claimed");
    CHECK(VsdClaimTest(s5, 0, VSD_DMD_PHYS_SGD, 0x80000UL) == VSD_C_PORT,
          "stor98 not claimed");
    CHECK(VsdClaimTest(s6, 0, VSD_DMD_PHYS_SGD, 0x80000UL) == VSD_C_PORT,
          "a port with the same prefix is not claimed");
    CHECK(VsdClaimTest(old, 0, VSD_DMD_PHYS_SGD, 0x80000UL) == VSD_C_PORT,
          "the predecessor miniport is not claimed");
    CHECK(VsdClaimTest(old9x, 0, VSD_DMD_PHYS_SGD, 0x80000UL) == VSD_C_PORT,
          "the old nvmew9x miniport is not claimed");
    CHECK(VsdClaimTest(s1, VSD_DCB_DEV_LOGICAL, VSD_DMD_PHYS_SGD, 0x80000UL) ==
          VSD_C_LOGICAL, "a logical DCB not claimed");
    CHECK(VsdClaimTest(s1, VSD_DCB_DEV_RMM, VSD_DMD_PHYS_SGD, 0x80000UL) ==
          VSD_C_LOGICAL, "an RMM DCB not claimed");
    CHECK(VsdClaimTest(s1, 0, 0x609UL, 0x80000UL) == VSD_C_NOPHYS,
          "no phys_sgd: nothing to lift");
    CHECK(VsdClaimTest(s1, 0, VSD_DMD_PHYS_SGD, VSD_MAX_XFER + 4096) ==
          VSD_C_MAX, "a maximum over 2 MiB left alone");
}

static void test_func(void)
{
    static const unsigned nodata[15] = { 0x03, 0x05, 0x06, 0x07, 0x08, 0x09,
        0x0A, 0x10, 0x11, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28 };
    static const unsigned data[10] = { 0x00, 0x01, 0x02, 0x04, 0x0D, 0x0E,
        0x0F, 0x12, 0x2B, 0x7F };
    int i;
    for (i = 0; i < 15; i++) {
        CHECK(VsdNoDataFunc(nodata[i]), "a no-data function");
    }
    for (i = 0; i < 10; i++) {
        CHECK(!VsdNoDataFunc(data[i]), "a function with data, or undefined");
    }
}

/* Unaligned buffers and IOS's double buffer (roadmap 43.79, record 30
 * section 4.6). With phys_sgd dropped IOS double-buffers a misaligned
 * request in pieces and sends each down with IORF_PHYS_SGDS set and
 * IOR_sgd_lin_phys at a one-entry list holding the double buffer's LINEAR
 * address; passed down as it came, SCSIPORT.PDR handed that address to
 * Stor98 as a physical one. Every request with data is now planned for a
 * list of this layer's, built from IOR_buffer_ptr, whatever flags came. */
static void test_plan(void)
{
    static const unsigned funcs[2] = { 0x00, 0x01 };    /* IOR_READ, IOR_WRITE */
    static const VSD_U32 extra[4] = { 0, VSD_IORF_PHYS_SGDS, VSD_IORF_DBLBUF,
        VSD_IORF_PHYS_SGDS | VSD_IORF_DBLBUF };
    int f;
    int e;

    for (f = 0; f < 2; f++) {
        for (e = 0; e < 4; e++) {
            VSD_U32 fl = VSD_IORF_SRB_VALID | extra[e];
            CHECK(VsdPlan(fl, 8, funcs[f], 4096) == VSD_P_BUILD,
                  "a read or write with data gets this layer's list, a list that came or none");
            CHECK(VsdPlan(extra[e], 8, funcs[f], 0) == VSD_P_NO_SRB,
                  "data and no SRB refused, a list that came or none");
            CHECK(VsdPlan(fl, 0, funcs[f], 0) == VSD_P_NODATA,
                  "a zero count goes down untouched");
            CHECK(VsdPlan(fl, 0, funcs[f], 512) == VSD_P_SRB_NODATA,
                  "SRB data on a zero count refused");
        }
    }
    CHECK(VsdPlan(VSD_IORF_PHYS_SGDS, 0, 0x27, 0) == VSD_P_NODATA,
          "a flush goes down untouched");
    CHECK(VsdPlan(VSD_IORF_PHYS_SGDS, 0, 0x27, 512) == VSD_P_NODATA,
          "an SRB length read without IORF_SRB_VALID is ignored");
}

static void test_unaligned(void)
{
    static const VSD_U32 offs[7] = { 1, 2, 3, 511, 4094, 4095, 3584 };
    static const VSD_U32 sizes[5] = { 512, 4096, 65536, 131072, VSD_MAX_XFER };
    VSD_REQ r;
    VSD_U32 n;
    VSD_U32 t;
    VSD_U32 dbl;
    int o;
    int s;
    int k;

    for (k = 0; k < 3; k++) {
        frames(k == 2 ? 0x30000UL : 0x1000UL, k == 0 ? 1 : (k == 1 ? 2 : -1));
        for (o = 0; o < 7; o++) {
            for (s = 0; s < 5; s++) {
                VSD_U32 buf = lin(7, offs[o]);
                req_linear(&r, buf, sizes[s]);
                r.SrbValid = 1;
                r.SrbLength = sizes[s];
                CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_OK &&
                      t == sizes[s] && list_matches(buf, sizes[s], n) &&
                      runs[0].Addr == ((pte[7] & VSD_PTE_FRAME) | offs[o]),
                      "an unaligned buffer: its first run keeps the byte offset, every byte translated");
                req_sg(&r, 0);
                sg_setup(0x10000UL, 1);
                desc[0][0] = sizes[s];
                desc[0][1] = buf;
                r.BufferPtr = descAddr;
                r.XferCount = sizes[s];
                CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_OK &&
                      list_matches(buf, sizes[s], n),
                      "the same through a one-fragment logical list");
            }
        }
    }

    /* IOS's double-buffer piece: IOR_buffer_ptr is its buffer (linear, on
     * an 8 KiB allocation, so a 4 KiB piece may straddle two pages), the
     * count the piece's sectors, IORF_SCATTER_GATHER cleared. The list
     * built names the frames, never the linear address. */
    frames(0x1000UL, 2);
    for (o = 0; o < 3; o++) {
        dbl = lin(20, o == 0 ? 0 : (o == 1 ? 0x800 : 0xFFC));
        req_linear(&r, dbl, 8);
        r.Chars = 0;
        r.Shift = 9;
        r.SrbValid = 1;
        r.SrbLength = 4096;
        CHECK(VsdBuild(&r, &io, runs, scratch, &n, &t) == VSD_OK && t == 4096 &&
              list_matches(dbl, 4096, n) && runs[0].Addr != dbl &&
              n == (o == 0 ? 1UL : 2UL),
              "a double-buffer piece: its physical runs, never its linear address");
    }
}

static void test_diag(void)
{
    const unsigned char inquiry[10] = { 0x12, 0x61, 0xC9, 0, 16, 0, 0, 0, 0, 0 };
    const unsigned char read[10] = { 0x3C, 0x62, 0x53, 0, 0, 0, 0, 0, 60, 0 };
    unsigned char cdb[10];
    unsigned char identity[NVME_DIAG_ID_SIZE];
    unsigned char snapshot[NVME_DIAG_SIZE] = { 0 };
    unsigned n;
    VSD_U32 size = sizeof(NVME_VSD_DIAG_REPLY);

    memset(cdb, 0xFF, sizeof(cdb));
    n = VsdDiagCdb(cdb, 0, 3);
    CHECK(n == 6 && memcmp(cdb, inquiry, sizeof(cdb)) == 0, "fixed C9h INQUIRY CDB");
    CHECK(NvmeDiagLength9x(cdb, n, 1, 1, sizeof(identity), sizeof(identity)) == sizeof(identity),
          "miniport accepts the VSD identity command");
    memset(cdb, 0xFF, sizeof(cdb));
    n = VsdDiagCdb(cdb, 1, 3);
    CHECK(n == 10 && memcmp(cdb, read, sizeof(cdb)) == 0, "fixed mode 02h buffer 53h READ BUFFER CDB");
    CHECK(NvmeDiagLength9x(cdb, n, 1, 1, sizeof(snapshot), sizeof(snapshot)) == sizeof(snapshot),
          "miniport accepts the VSD snapshot command");

    NvmeDiagIdentity9x(identity, 1, 2 | (3 << 5));
    CHECK(VsdDiagValid(identity, sizeof(identity), 0), "valid identity");
    CHECK(!VsdDiagValid(identity, sizeof(identity) - 1, 0), "short identity");
    identity[14] = 32;
    CHECK(!VsdDiagValid(identity, sizeof(identity), 0), "invalid identity PCI device");

    NvmeDiagSignature9x(snapshot);
    NvmeDiagPut32(snapshot + 8, NVME_DIAG_VERSION);
    NvmeDiagPut32(snapshot + 12, NVME_DIAG_SIZE);
    NvmeDiagPut32(snapshot + NVME_DIAG_END, NVME_DIAG_END_MARKER);
    CHECK(VsdDiagValid(snapshot, sizeof(snapshot), 1), "valid snapshot");
    {
        NVME_VSD_DIAG_REPLY reply;

        CHECK(VsdDiagResult(&reply, 1, 0x12, 0x01, 0, 0, 0, snapshot, sizeof(snapshot), 1) ==
              NVME_VSD_DIAG_READY, "pass-through completes with a valid READ BUFFER reply");
    }
    CHECK(!VsdDiagValid(snapshot, sizeof(snapshot) - 1, 1), "short snapshot");
    snapshot[NVME_DIAG_END] = 0;
    CHECK(!VsdDiagValid(snapshot, sizeof(snapshot), 1), "incomplete snapshot");

    CHECK(size == 81, "IOCTL reply wire size");
    CHECK(VsdDiagBuffers(0, 0, 0x10000, size, 0x10000 + size, 0), "exact adjacent output spans");
    CHECK(VsdDiagBuffers(0, 0, 0xC0000000UL - size, size, 0x20000, 0), "last user output byte");
    CHECK(VsdDiagBuffers(0x30000, 4, 0x10000, size, 0x20000, 0), "fixed token input");
    CHECK(!VsdDiagBuffers(0x30000, 1, 0x10000, size, 0x20000, 0), "reject short token");
    CHECK(!VsdDiagBuffers(0xBFFFFFFDUL, 4, 0x10000, size, 0x20000, 0), "reject token across system arena");
    CHECK(!VsdDiagBuffers(0, 0, 0x10000, size, 0x20000, 1), "reject overlapped IOCTL");
    CHECK(!VsdDiagBuffers(0, 0, 0x10000, size - 1, 0x20000, 0), "reject short output");
    CHECK(!VsdDiagBuffers(0, 0, 0, size, 0x20000, 0), "reject null output");
    CHECK(!VsdDiagBuffers(0, 0, 0x10000, size, 0, 0), "reject null returned length");
    CHECK(!VsdDiagBuffers(0, 0, 0x10000, size, 0x10000 + size - 1, 0), "reject overlapping outputs");
    CHECK(!VsdDiagBuffers(0, 0, 0xC0000001UL - size, size, 0x20000, 0), "reject system arena output");
    CHECK(!VsdDiagBuffers(0, 0, 0x10000, size, 0xFFFFFFFFUL, 0), "reject wrapped returned length");

    pte[0] = pte[1] = 7;
    CHECK(VsdDiagUserPages(&io, lin(0, 4094), (unsigned)size, 1), "both output pages writable");
    pte[1] = 5;
    CHECK(!VsdDiagUserPages(&io, lin(0, 4094), 4, 1), "reject read-only second output page");
    CHECK(VsdDiagUserPages(&io, lin(0, 4094), 4, 0), "allow read-only token page");
    pte[1] = 3;
    CHECK(!VsdDiagUserPages(&io, lin(0, 4094), 4, 1), "reject supervisor-only page");
    pte[1] = 6;
    CHECK(!VsdDiagUserPages(&io, lin(0, 4094), 4, 1), "reject absent second page");
    pteFail = 1;
    CHECK(!VsdDiagUserPages(&io, lin(0, 0), 4, 1), "reject failed page-table read");
    pteFail = 0;
}

static void test_diag_failures(void)
{
    NVME_VSD_DIAG_REPLY reply;
    unsigned char identity[NVME_DIAG_ID_SIZE];
    unsigned char emptyIdentity[NVME_DIAG_ID_SIZE] = { 0 };
    unsigned char sense[18] = { 0x70, 0, 0xE5, 0, 0, 0, 0, 10, 0, 0, 0, 0, 0x24, 0x01 };
    unsigned char *id = reply.Identity;

    CHECK(sizeof(reply) == 81, "unchanged diagnostic wire size");
    CHECK(VsdPlan(VSD_IORF_SRB_VALID, NVME_DIAG_ID_SIZE, 0x0F, NVME_DIAG_ID_SIZE) ==
          VSD_P_BUILD, "pass-through INQUIRY still gets a physical list");
    memset(&reply, 0xA5, sizeof(reply));
    CHECK(VsdDiagFail(&reply, NVME_VSD_STAGE_SUBMIT, NVME_VSD_FAIL_ALLOC,
                      NVME_DIAG_READ_BUFFER, 0x1234) == NVME_VSD_DIAG_FAILED,
          "second allocation failure");
    CHECK(id[0] == NVME_VSD_STAGE_SUBMIT && id[1] == NVME_DIAG_READ_BUFFER &&
          id[9] == NVME_VSD_FAIL_ALLOC && id[10] == 0x34 && id[11] == 0x12,
          "allocation stage, opcode and little-endian ISP result");
    CHECK(id[2] == 0 && id[4] == 0 && id[5] == 0 && id[6] == 0 && id[15] == 0 &&
          reply.Snapshot[0] == 0 && reply.Snapshot[NVME_DIAG_SIZE - 1] == 0,
          "unavailable completion fields and reserved bytes are zero");

    CHECK(VsdDiagResult(&reply, 0, 0x1216, 0x84, 2, sense, sizeof(sense),
                        0, 0, 1) == NVME_VSD_DIAG_FAILED, "failed INQUIRY completion");
    CHECK(id[0] == NVME_VSD_STAGE_COMPLETE && id[1] == NVME_DIAG_INQUIRY &&
          id[2] == 0x16 && id[3] == 0x12 && id[4] == 0x84 && id[5] == 2 &&
          id[6] == 5 && id[7] == 0x24 && id[8] == 0x01 && id[9] == NVME_VSD_FAIL_STATUS,
          "retain full raw statuses and decode autosense");

    VsdDiagResult(&reply, 1, 0, 4, 2, sense, sizeof(sense), 0, 0, 1);
    CHECK(id[1] == NVME_DIAG_READ_BUFFER && id[6] == 0 && id[7] == 0 && id[8] == 0,
          "ignore sense without autosense-valid");
    VsdDiagResult(&reply, 1, 0, 0x84, 2, sense, 13, 0, 0, 1);
    CHECK(id[6] == 0 && id[7] == 0 && id[8] == 0, "ignore truncated sense");

    VsdDiagResult(&reply, 1, 0, 1, 0, 0, 0, 0, 59, 1);
    CHECK(id[0] == NVME_VSD_STAGE_VALIDATE && id[9] == NVME_VSD_FAIL_LENGTH &&
          id[10] == 59, "report short READ BUFFER before parsing");
    memset(identity, 0, sizeof(identity));
    VsdDiagResult(&reply, 0, 0, 1, 0, 0, 0, identity, sizeof(identity), 1);
    CHECK(id[9] == NVME_VSD_FAIL_PAYLOAD, "reject malformed identity");
    NvmeDiagIdentity9x(identity, 1, 2);
    VsdDiagResult(&reply, 0, 0, 1, 0, 0, 0, identity, sizeof(identity), 0);
    CHECK(id[9] == NVME_VSD_FAIL_DCB, "reject a changed claim generation");
    CHECK(VsdDiagResult(&reply, 0, 2, 1, 0, 0, 0, identity, sizeof(identity), 1) ==
          NVME_VSD_DIAG_READY, "IOS success with ECC remains a success");
    CHECK(VsdDiagResult(&reply, 0, 0x12, 0x01, 0, 0, 0, identity, 0x10, 1) ==
          NVME_VSD_DIAG_READY, "Me pass-through status with the full 16-byte C9 reply");
    CHECK(VsdDiagResult(&reply, 0, 0x12, 0x01, 0, 0, 0, emptyIdentity, 0x10, 1) ==
          NVME_VSD_DIAG_FAILED && id[0] == NVME_VSD_STAGE_VALIDATE &&
          id[9] == NVME_VSD_FAIL_PAYLOAD && id[2] == 0x12 && id[10] == 0x10,
          "same Me completion with a missing C9 payload reaches validation");
    CHECK(VsdDiagResult(&reply, 1, 0x12, 0x01, 0, 0, 0, identity, 0x10, 1) ==
          NVME_VSD_DIAG_FAILED && id[9] == NVME_VSD_FAIL_LENGTH && id[10] == 0x10,
          "16 bytes is short for READ BUFFER");
    CHECK(VsdDiagResult(&reply, 0, 0x12, 0x01, 0, 0, 0, identity, 0x0F, 1) ==
          NVME_VSD_DIAG_FAILED && id[9] == NVME_VSD_FAIL_LENGTH && id[10] == 0x0F,
          "15 bytes is short for INQUIRY");
    CHECK(VsdDiagResult(&reply, 0, 0x12, 0x01, 0, 0, 0, identity, 0x10, 0) ==
          NVME_VSD_DIAG_FAILED && id[9] == NVME_VSD_FAIL_DCB,
          "pass-through success still needs the same claim generation");
    CHECK(VsdDiagResult(&reply, 0, 0x16, 0x01, 0, 0, 0, identity, 0x10, 1) ==
          NVME_VSD_DIAG_FAILED && id[9] == NVME_VSD_FAIL_STATUS,
          "real IOS error overrides SRB success");
    CHECK(VsdDiagResult(&reply, 0, 0x12, 0, 0, 0, 0, identity, 0x10, 1) ==
          NVME_VSD_DIAG_FAILED && id[9] == NVME_VSD_FAIL_STATUS,
          "pending SRB cannot complete successfully");
    CHECK(VsdDiagResult(&reply, 0, 0x12, 0x01, 2, 0, 0, identity, 0x10, 1) ==
          NVME_VSD_DIAG_FAILED && id[9] == NVME_VSD_FAIL_STATUS,
          "SCSI CHECK CONDITION cannot complete successfully");
}

static void test_diag_transaction(void)
{
    static VSD_CLAIM_ENTRY claims[VSD_DIAG_CLAIMS];
    VSD_DIAG_OWNER owner = { 0, 0, 0, 0 };
    VSD_U32 sequence = 0;
    VSD_U32 first = VsdDiagNextId(&sequence);
    VSD_U32 second = VsdDiagNextId(&sequence);
    VSD_U32 started = 0xFFFFFFFCUL;
    int oldIo = VSD_DIAG_IO_PENDING;
    int newIo = VSD_DIAG_IO_PENDING;

    CHECK(VsdDiagClaim(claims, 0x1000, first) == first, "track first claimed DCB");
    CHECK(VsdDiagClaim(claims, 0x2000, second) == second, "track another claimed DCB");
    CHECK(VsdDiagClaim(claims, 0x1000, 0) == first, "identity and snapshot see same claim");
    VsdDiagUnclaim(claims, 0x1000);
    CHECK(!VsdDiagClaim(claims, 0x1000, 0), "unconfigured DCB invalidates captured generation");
    CHECK(VsdDiagClaim(claims, 0x1000, VsdDiagNextId(&sequence)) != first, "reused DCB gets new generation");
    CHECK(VsdDiagClaim(claims, 0x2000, 0) == second, "unrelated generation survives removal");

    CHECK(VsdDiagAcquire(&owner, 1, 2, first, started), "START takes empty slot");
    CHECK(!VsdDiagAcquire(&owner, 1, 2, second, started), "duplicate START from same handle is busy");
    CHECK(!VsdDiagAcquire(&owner, 3, 2, second, started), "second handle cannot take pending slot");
    CHECK(VsdDiagToken(&owner, 1, 2, first), "POLL and CANCEL accept owner's token");
    CHECK(!VsdDiagOwns(&owner, 1, 3), "close for another process does not own slot");
    CHECK(!VsdDiagToken(&owner, 3, 2, first), "token cannot be used on another handle");
    CHECK(!VsdDiagToken(&owner, 1, 2, second), "owner must present the current token");
    CHECK(!VsdDiagExpired(&owner, 3), "lease survives tick wrap before deadline");
    CHECK(VsdDiagExpired(&owner, 4), "lease expires at bounded age across wrap");
    CHECK(!VsdDiagIoAbandon(&oldIo) && oldIo == VSD_DIAG_IO_ABANDONED, "timeout defers freeing pending IOP");
    owner.Token = 0;
    CHECK(VsdDiagAcquire(&owner, 1, 2, second, 4), "slot can restart while old IOP is outstanding");
    CHECK(!VsdDiagToken(&owner, 1, 2, first), "old token cannot affect replacement");
    CHECK(VsdDiagIoComplete(&oldIo), "late completion frees abandoned IOP");
    CHECK(newIo == VSD_DIAG_IO_PENDING && VsdDiagToken(&owner, 1, 2, second), "late completion leaves new request alone");
    CHECK(!VsdDiagIoComplete(&newIo) && newIo == VSD_DIAG_IO_DONE, "normal completion holds result");
    CHECK(!VsdDiagAcquire(&owner, 3, 2, first, 5), "second START cannot reap completed result");
    CHECK(VsdDiagIoAbandon(&newIo), "close after completion frees immediately");

    sequence = 0xFFFFFFFFUL;
    CHECK(VsdDiagNextId(&sequence) == 1, "zero is reserved when sequence wraps");
}

int main(void)
{
    test_linear();
    test_counts();
    test_pte();
    test_sg();
    test_srb();
    test_claim();
    test_func();
    test_plan();
    test_unaligned();
    test_diag();
    test_diag_failures();
    test_diag_transaction();
    printf("test_vsd_list: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
