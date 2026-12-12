// Copyright (c) 2026, Yeo Kheng Meng (Stor98)

#include <limits.h>
#include <stdio.h>
#include "nvmebar.h"
#include "nvmesplit9x.h"

static unsigned int checks, failures;

static void Check(int Result, const char *Description)
{
    checks++;
    if (!Result) {
        failures++;
        printf("FAIL: %s\n", Description);
    }
}

static void CheckPrpReuse(void)
{
    const unsigned long page = 4096;
    const unsigned long mib = 1024 * 1024UL;
    const NvmePrpExtent9x aligned = {0, 1024 * 1024UL, 0xFFF80000ULL};
    const NvmePrpExtent9x fragment = {8192, 8192, 0x200000000ULL};
    const NvmePrpExtent9x shortRun = {0, 1024, 0x100000000ULL};
    const NvmePrpExtent9x stitchedTail = {1024, 8192, 0x100000400ULL};
    const NvmePrpExtent9x unaligned = {0, 1024 * 1024UL, 0x100000200ULL};
    const NvmePrpExtent9x empty = {0, 0, 0x1000ULL};
    const NvmePrpExtent9x zeroAddress = {0, 4096, 0};
    const NvmePrpExtent9x wrapping = {0, 4097, ~0ULL - 4095};
    unsigned long offset;

    for (offset = page; offset < mib; offset += page) {
        if (NvmePrpReuse9x(&aligned, offset, page) != aligned.Address + offset) break;
    }
    Check(offset == mib, "one aligned run covers every remaining PRP of a 1 MiB transfer across 4 GiB");
    Check(NvmePrpReuse9x(&aligned, mib - page, page) == aligned.Address + mib - page,
          "a full PRP can end exactly at the run boundary");
    Check(NvmePrpReuse9x(&aligned, mib, page) == 0, "translate again at the end of a run");
    Check(NvmePrpReuse9x(&fragment, page, page) == 0, "a fragment cannot cover preceding offsets");
    Check(NvmePrpReuse9x(&fragment, 3 * page, page) == fragment.Address + page,
          "reuse resumes inside a discontiguous fragment");
    Check(NvmePrpReuse9x(&shortRun, 0, page) == 0, "a short run alone does not cover a PRP");
    Check(NvmePrpReuse9x(&stitchedTail, page, page) == 0x100001000ULL,
          "the last extent from a stitched page can supply the next PRP");
    Check(NvmePrpReuse9x(&stitchedTail, 2 * page, page) == 0,
          "partial coverage of the next PRP requires another translation");
    Check(NvmePrpReuse9x(&unaligned, page - 512, page) == 0x100001000ULL,
          "PRP2 aligns after an offset PRP1");
    Check(NvmePrpReuse9x(&unaligned, mib - 512, 512) == unaligned.Address + mib - 512,
          "the unaligned transfer's final partial page fits at the run boundary");
    Check(NvmePrpListFits9x(512 * page, page), "one list page holds 512 entries");
    Check(!NvmePrpListFits9x(512 * page + 1, page), "even a partial 513th entry exceeds the list");
    Check(NvmePrpReuse9x(&empty, 0, 1) == 0, "a zero-length extent cannot be reused");
    Check(NvmePrpReuse9x(&zeroAddress, 4, 4) == 0, "a zero-address extent cannot be reused");
    Check(NvmePrpReuse9x(&aligned, page, 0) == 0, "an empty span cannot be reused");
    Check(NvmePrpReuse9x(&wrapping, 1, page) == 0, "a span that wraps a 64-bit address is rejected");
}

/* A fragmented caller buffer: each successive virtual page is two physical
 * pages away. Start 512 bytes into page zero, as IOS can do. */
static unsigned long long SplitPhysical(unsigned long Offset)
{
    unsigned long virtualByte = 512 + Offset;
    return 0x100000000ULL + (virtualByte / 4096) * 8192 + virtualByte % 4096;
}

static void CheckSplitMap(unsigned long Bytes, unsigned long Chunk, unsigned long ExpectedCount)
{
    unsigned long count = NvmeSplitChildCount9x(Bytes, Chunk);
    unsigned long offset = 0, child;
    unsigned long usedLists = 0;
    int mappingValid = 1;

    for (child = 0; child < count; child++) {
        unsigned long len = NvmeSplitChildLength9x(Bytes - offset, Chunk);
        unsigned long first = 4096 - (unsigned long)(SplitPhysical(offset) % 4096);
        unsigned long remaining, entry = 0, next;
        unsigned long long list[512];

        if (first > len) first = len;
        remaining = len - first;
        next = offset + first;
        if ((SplitPhysical(offset) & 4095) != 512 || offset != child * Chunk ||
            len != (child + 1 < count ? Chunk : Bytes - offset) ||
            !NvmePrpListFits9x(remaining, 4096)) mappingValid = 0;
        if (remaining > 4096) usedLists++;
        while (remaining != 0) {
            unsigned long span = remaining > 4096 ? 4096 : remaining;
            if (entry >= 512) {
                mappingValid = 0;
                break;
            }
            list[entry] = SplitPhysical(next);
            if (list[entry] != SplitPhysical(offset) - 512 + (entry + 1) * 8192)
                mappingValid = 0;
            next += span;
            remaining -= span;
            entry++;
        }
        if (next != offset + len) mappingValid = 0;
        offset += len;
    }
    Check(count == ExpectedCount && offset == Bytes, "children cover the SRB exactly");
    Check(mappingValid && usedLists == count, "each child maps its offset and owns its PRP list");
}

/* Stage the entire batch before publication. A mapping failure after later
 * children have reserved resources must roll back to the original SQ tail. */
static int StageSplitModel(unsigned long Count, unsigned long SqRoom, unsigned long Pages,
                           unsigned long FailsAt, unsigned long *PublishedTail, unsigned long *Used)
{
    unsigned long i, tail = *PublishedTail;

    if (Count > SqRoom) return 0;
    for (i = 0; i < Count; i++) {
        if (*Used == Pages || i == FailsAt) {
            *Used -= i;
            return 0;
        }
        ++*Used;
        tail = (tail + 1) & 63;
    }
    *PublishedTail = tail;
    return 1;
}

static void CheckSplit(void)
{
    const unsigned long mib2 = 2 * 1024 * 1024UL;
    unsigned long tail = 62, used = 2;
    unsigned short outstanding = 4, firstError = 0;
    unsigned short serialOutstanding = 1, serialError = 0;

    Check(NvmeSplitPortLimit9x(1, 4096UL << 5, 32) == mib2, "MDTS 5 reports 2 MiB");
    Check(NvmeSplitPortLimit9x(1, 4096UL << 6, 32) == mib2, "MDTS 6 reports 2 MiB");
    Check(NvmeSplitPortLimit9x(1, 4096UL << 9, 32) == mib2, "MDTS 9 reports 2 MiB");
    Check(NvmeSplitPortLimit9x(1, 4096UL << 4, 32) == mib2, "32 PRP pages cover MDTS 4");
    Check(NvmeSplitPortLimit9x(1, 4096UL << 3, 32) == mib2 / 2, "lower the report when the pool cannot fit");
    Check(NvmeSplitPortLimit9x(0, 4096UL << 5, 32) == (4096UL << 5), "SPLIT=0 publishes only MDTS");
    CheckSplitMap(mib2, 4096UL << 5, 16);
    CheckSplitMap(mib2, 4096UL << 6, 8);
    CheckSplitMap(mib2, 4096UL << 9, 1);
    CheckSplitMap(mib2, 4096UL << 4, 32);
    CheckSplitMap((4096UL << 5) + 8192 + 512, 4096UL << 5, 2);

    Check(!StageSplitModel(8, 7, 32, 8, &tail, &used) && tail == 62 && used == 2,
          "insufficient SQ entries leave the batch unpublished");
    Check(!StageSplitModel(8, 8, 9, 8, &tail, &used) && tail == 62 && used == 2,
          "PRP pool exhaustion releases staged pages");
    Check(!StageSplitModel(8, 8, 32, 5, &tail, &used) && tail == 62 && used == 2,
          "late mapping failure publishes no children");
    Check(StageSplitModel(8, 8, 32, 8, &tail, &used) && tail == 6 && used == 10,
          "successful batch publishes all slots across ring wrap");

    Check(!NvmeSplitChildDone9x(0, &firstError, &outstanding), "partial poll leaves parent pending");
    Check(!NvmeSplitChildDone9x(5, &firstError, &outstanding) && firstError == 5,
          "first failing child is recorded while siblings are active");
    Check(!NvmeSplitChildDone9x(2, &firstError, &outstanding) && firstError == 5,
          "a second failure preserves the first status");
    Check(NvmeSplitChildDone9x(0, &firstError, &outstanding) && firstError == 5,
          "last child completes the parent with its first error");
    Check((SplitPhysical(0) + 1) % 4 != 0 &&
          NvmeSplitChildCount9x(mib2, 128 * 1024UL) == 16 &&
          NvmeSplitChildDone9x(0, &serialError, &serialOutstanding),
          "non-DWORD-aligned start uses 128 KiB serial slices with one live CID");
}

static void CheckOrderedSplit(void)
{
    unsigned short error = 0;
    unsigned short pending = 3;  /* Two children and one batched flush. */

    Check(!NvmeSplitChildDone9x(7, &error, &pending) && error == 7,
          "batched ORDERED flush failure is recorded before child completions");
    Check(!NvmeSplitChildDone9x(0, &error, &pending), "first child leaves ORDERED parent pending");
    Check(NvmeSplitChildDone9x(0, &error, &pending) && error == 7,
          "last child preserves the ORDERED flush failure");

    error = 0;
    pending = 3;
    Check(!NvmeSplitChildDone9x(0, &error, &pending), "first child before flush");
    Check(!NvmeSplitChildDone9x(0, &error, &pending), "last child waits for outstanding flush");
    Check(NvmeSplitChildDone9x(7, &error, &pending) && error == 7,
          "late flush failure settles ORDERED parent");

    error = 0;
    pending = 3;
    Check(!NvmeSplitChildDone9x(5, &error, &pending), "first failure is a child");
    Check(!NvmeSplitChildDone9x(7, &error, &pending), "flush also fails with a different status");
    Check(NvmeSplitChildDone9x(0, &error, &pending) && error == 5, "preserve the first NVMe error");
}

static void CheckBar0Restore(void)
{
    unsigned long config[64] = {0};
    const unsigned long current = 0xE0000000UL, known = 0xF0000000UL, length = 0x4000UL;

    Check(NvmeRangesOverlap(0x1000, 0x2000, 0x2000, 0x3000), "ranges sharing an endpoint overlap");
    Check(NvmeRangesOverlap(0x1000, 0x4000, 0x2000, 0x3000), "contained ranges overlap");
    Check(!NvmeRangesOverlap(0x1000, 0x1FFF, 0x2000, 0x3000), "adjacent ranges are disjoint");
    Check(NvmeRangesOverlap(0xFFFFF000UL, 0xFFFFFFFFUL, 0xFFFFFFFFUL, 0xFFFFFFFFUL),
          "range ending at FFFFFFFF includes its endpoint");
    Check(NvmeMemDesOverlaps9x(0x1000, 0x2000, 0x2000, 0x3000),
          "an overlapping window in another branch blocks restoration");
    Check(NvmeMemDesOverlaps9x(0x1000, 0x2000, 0x1000, 0x1000) &&
          NvmeMemDesOverlaps9x(0x1000, 0x2000, 0x2000, 0x2000),
          "a descriptor contains either endpoint as a current BAR base");
    Check(!NvmeMemDesOverlaps9x(0x1000, 0x1FFF, 0x2000, 0x3000),
          "disjoint memory allocation does not block restoration");
    Check(!NvmeMemDesOverlaps9x(0x2000, 0x1FFF, 0x1000, 0x3000),
          "reversed memory descriptor is ignored");
    Check(NvmeCmBetterOwner9x(0, 1, -1), "a root match can be the first candidate");
    Check(NvmeCmBetterOwner9x(3, 1, 1), "a deeper owner replaces an ancestor");
    Check(!NvmeCmBetterOwner9x(2, 1, 3), "a shallower owner cannot replace a deeper owner");
    Check(!NvmeCmBetterOwner9x(3, 1, 3), "the first owner at the same depth wins");
    Check(!NvmeCmBetterOwner9x(4, 0, 3), "a node must contain the current BAR to be a candidate");

    config[0x34 / 4] = 0x43;
    config[0x40 / 4] = 0x01;
    Check(NvmePciPmState9x(config, 64) == -1, "status must advertise a capability list");
    config[NVME_PCI_COMMAND_DWORD] = 0x00100000UL;
    Check(NvmePciPmState9x(config, 64) == 0, "PM capability at an aligned pointer reports D0");
    config[0x44 / 4] = 0xAB03;
    Check(NvmePciPmState9x(config, 64) == 3, "PMCSR low bits report D3hot");
    config[0x40 / 4] = 0x4805;
    config[0x48 / 4] = 0x01;
    config[0x4C / 4] = 0x02;
    Check(NvmePciPmState9x(config, 64) == 2, "PM capability can follow another capability");
    config[0x48 / 4] = 0x05;
    Check(NvmePciPmState9x(config, 64) == -1, "capability list can terminate without PM");
    config[0x48 / 4] = 0x4005;
    Check(NvmePciPmState9x(config, 64) == -1, "capability loop is malformed");
    config[0x48 / 4] = 0x4001;
    Check(NvmePciPmState9x(config, 64) == -1, "loop after PM is malformed");
    config[0x34 / 4] = 0x3C;
    Check(NvmePciPmState9x(config, 64) == -1, "capability pointer below 40h is malformed");
    config[0x34 / 4] = 0x40;
    Check(NvmePciPmState9x(config, 0x40 / 4) == -1, "capability pointer past the dump is malformed");
    config[0x40 / 4] = 0x01;
    Check(NvmePciPmState9x(config, 0x44 / 4) == -1, "PMCSR must fit within the dump");
    config[0x44 / 4] = 0xFFFFFFFFUL;
    Check(NvmePciPmState9x(config, 64) == -1, "an unreadable PMCSR leaves power state unknown");
    config[0x40 / 4] = 0xFFFFFFFFUL;
    Check(NvmePciPmState9x(config, 64) == -1, "an unreadable capability leaves power state unknown");

    Check(NvmeBar0RestoreCheck9x(0x06, 0, 0, current, length) == NvmeRestoreNone,
          "no stored BAR disables restoration");
    Check(NvmeBar0RestoreCheck9x(0x06, 0, current, current, length) == NvmeRestoreNone,
          "the current BAR already matches the stored address");
    Check(NvmeBar0RestoreCheck9x(0x04, 0, known, current, length) == NvmeRestoreNoDecode,
          "restoration requires original memory decode");
    Check(NvmeBar0RestoreCheck9x(0xFFFF, 0, known, current, length) == NvmeRestoreNoDecode,
          "an unreadable original command cannot authorize restoration");
    Check(NvmeBar0RestoreCheck9x(0x06, 3, known, current, length) == NvmeRestoreNotD0,
          "a powered-down function cannot move BAR0");
    Check(NvmeBar0RestoreCheck9x(0x06, 0, known + 0x1000, current, length) == NvmeRestoreBadAddress,
          "the stored address must align to the aperture");
    Check(NvmeBar0RestoreCheck9x(0x06, 0, known, current, 0) == NvmeRestoreBadAddress,
          "a zero-length aperture is rejected");
    Check(NvmeBar0RestoreCheck9x(0x06, 0, 0xFFFFF000UL, current, 0x3000UL) == NvmeRestoreBadAddress,
          "a restored aperture cannot cross 4 GiB");
    Check(NvmeBar0RestoreCheck9x(0x06, 0, known, known + 0x1000, length) == NvmeRestoreBadAddress,
          "the stored aperture must not overlap the current BAR");
    Check(NvmeBar0RestoreCheck9x(0x06, 0, 0xFFFFC000UL, current, length) == NvmeRestoreOk,
          "an aligned aperture can end at FFFFFFFF");
    Check(NvmeBar0RestoreCheck9x(0x06, -1, known, current, length) == NvmeRestoreNoPm,
          "an unknown power state cannot authorize restoration");
#if ULONG_MAX > 0xFFFFFFFFUL
    Check(NvmeBar0RestoreCheck9x(0x06, 0, known | (1UL << 32), current, length) == NvmeRestoreOk,
          "the stored address uses its low 32 bits");
#endif

    /* NvmeRestoreBusy is assigned by the caller after the allocation check. */
}

int main(void)
{
    const unsigned long bars[NVME_PCI_BAR_COUNT] = {
        0xE0000004UL, 0, 0xE0004000UL, 0xE0005000UL, 0, 0
    };
    const unsigned long highBars[NVME_PCI_BAR_COUNT] = {
        0xE0000004UL, 0x20000000UL, 0xE0004000UL, 0, 0, 0
    };
    const unsigned long ioBar[] = { 0xC001UL };
    const unsigned long reservedBar01[] = { 0xE0000002UL };
    const unsigned long reservedBar[] = { 0xE0000006UL };
    const unsigned long commandHeader[] = { 0x56781234UL, 0xA5A50406UL };
    unsigned long base = 0, length;
    unsigned long bus = 0, slot = 0, visited = 0;

    Check(NvmeBarMatch(bars, NVME_PCI_BAR_COUNT, 0xE0000000UL, 0), "range matches BAR0");
    Check(NvmeBar0Address(bars[0], bars[1], &base) == NvmeBar0Ok && base == 0xE0000000UL,
          "BAR0 decodes to the controller base");
    Check(NvmeBar0PortLength(base, 0xE0000000UL, 0, 0x4000UL, 1) == 0x4000UL,
          "BAR0 range supplies the length");
    Check(NvmeBar0PortLength(base, base, 0, 0x4000UL, 0) == 0,
          "an I/O range at the BAR0 address cannot supply its length");
    Check(NvmeBar0PortLength(base, base, 1, 0x4000UL, 1) == 0,
          "a different high address cannot supply the BAR0 length");
    Check(NvmeBarMatch(bars, NVME_PCI_BAR_COUNT, 0xE0004000UL, 0), "range matches BAR2");
    Check(NvmeBar0PortLength(base, 0xE0004000UL, 0, 0x1000UL, 1) == 0,
          "BAR2 range triggers sizing of BAR0");
    length = NvmeBar0ProbeLength(base, 0xFFFFC004UL, 0xFFFFFFFFUL);
    Check(base == 0xE0000000UL && length == 0x4000UL && NvmeBar0LengthValid(base, length),
          "BAR2-first layout selects BAR0 with its probed length");
    Check(NvmeBarMatch(highBars, NVME_PCI_BAR_COUNT, 0xE0000000UL, 0x20000000UL),
          "match both halves of a 64-bit BAR");
    Check(!NvmeBarMatch(highBars, NVME_PCI_BAR_COUNT, 0xE0000000UL, 0),
          "wrong high half does not match");
    Check(!NvmeBarMatch(highBars, NVME_PCI_BAR_COUNT, 0x20000000UL, 0),
          "high half is not a separate memory BAR");
    Check(!NvmeBarMatch(highBars, 1, 0xE0000000UL, 0x20000000UL),
          "a 64-bit BAR requires both dwords");
    Check(!NvmeBarMatch(bars, NVME_PCI_BAR_COUNT, 0, 0), "no range supplies no scan key");
    Check(NvmeBar0PortLength(base, 0, 0, 0, 0) == 0, "no range triggers BAR0 sizing");
    Check(NvmeBar0PortLength(base, base, 0, 0, 1) == 0, "zero-length range triggers BAR0 sizing");
    Check(!NvmeBarMatch(ioBar, 1, 0xC000UL, 0), "I/O BAR does not match a memory range");
    Check(NvmeBar0Address(ioBar[0], 0, &base) == NvmeBar0Io, "I/O BAR0 is rejected");
    Check(NvmeBar0Address(4, 0, &base) == NvmeBar0Unassigned, "zero BAR0 is rejected");
    Check(NvmeBar0Address(highBars[0], highBars[1], &base) == NvmeBar0Above4G,
          "BAR0 above 4 GiB is rejected");
    Check(NvmeBar0Address(0xE0000000UL, 0xE0004000UL, &base) == NvmeBar0Ok,
          "32-bit BAR0 ignores BAR1");
    Check(NvmeBar0ProbeLength(base, 0xFFFFC004UL, 0) == 0x4000UL,
          "a 64-bit BAR with a hardwired zero upper dword still sizes to 16 KiB");
    Check(NvmeBar0ProbeLength(base, 0xFFFFC004UL, 0x000000FFUL) == 0x4000UL,
          "a 64-bit BAR with 40 implemented address bits still sizes to 16 KiB");
    Check(NvmeBar0ProbeLength(base, 0xFFFFC000UL, 0xFFFFFFFFUL) == 0x4000UL,
          "a 32-bit BAR sizes to 16 KiB");
    Check(NvmeBar0ProbeLength(base, 0xFFFFC004UL, 0xFFFFFFFEUL) == 0,
          "upper size mask with a hole at bit 32 is rejected");
    Check(NvmeBar0ProbeLength(base, 0xFFFFC004UL, 0x00000005UL) == 0,
          "upper size mask with a hole between implemented bits is rejected");
    Check(NvmeBar0ProbeLength(base, 0x00000004UL, 0xFFFFFFFFUL) == 0,
          "a 4 GiB aperture cannot be represented");
    Check(NvmeBar0ProbeLength(base, 0x00000004UL, 0xFFFFFFFEUL) == 0,
          "an 8 GiB aperture cannot be represented");
    Check(NvmeBar0ProbeLength(base, 0x00000004UL, 0) == 0,
          "an empty probe mask supplies no length");
    Check(NvmeBar0ProbeLength(base, 0xFFFFD000UL, 0xFFFFFFFFUL) == 0,
          "malformed size mask is rejected");
    Check(NvmeBar0ProbeLength(base + 0x1000UL, 0xFFFFC004UL, 0) == 0,
          "BAR0 base must align to the probed length");
    Check(!NvmeBar0LengthValid(base, 0x1000UL), "length too small");
    Check(NvmeBar0LengthValid(base, 0x2000UL), "minimum length fits");
    Check(!NvmeBar0LengthValid(0xFFFFF000UL, 0x2000UL), "range crossing 4 GiB is rejected");
    Check(NvmeBarDoorbellsFit(0x1008UL, 0, 0) && !NvmeBarDoorbellsFit(0x1007UL, 0, 0),
          "admin CQ head requires a whole dword");
    Check(NvmeBarDoorbellsFit(0x1018UL, 0, 2) && !NvmeBarDoorbellsFit(0x1017UL, 0, 2),
          "queue 2 bounds include the reserved BIOS queue");
    Check(NvmeBarDoorbellsFit(0x1804UL, 9, 0) && !NvmeBarDoorbellsFit(0x2000UL, 9, 2),
          "a large stride fits admin but exceeds the aperture for I/O");
    Check(!NvmeBarDoorbellsFit(0x2000UL, 15, 0), "maximum stride exceeds the aperture");
    Check(!NvmeBarDoorbellsFit(0x2000UL, 16, 0), "invalid DSTRD is rejected");

    Check(!NvmeBarMatch(reservedBar, 1, 0xE0000000UL, 0), "reserved BAR type cannot identify a function");
    Check(!NvmeBarMatch(reservedBar01, 1, 0xE0000000UL, 0), "type 01 BAR cannot identify a function");
    Check(NvmeBar0Address(reservedBar01[0], 0, &base) == NvmeBar0BadType, "type 01 BAR0 is rejected");
    Check(NvmeBar0Address(reservedBar[0], 0, &base) == NvmeBar0BadType, "type 11 BAR0 is rejected");
    Check(NvmeBarMatch(bars, NVME_PCI_BAR_COUNT + 1, 0xE0004000UL, 0), "matching uses only the six BAR slots");
    Check(!NvmeBarMatch(bars, NVME_PCI_BAR_COUNT + 1, 0xF0000000UL, 0),
          "an unmatched range never looks past the last BAR slot");
    Check(!NvmePciFunctionPresent(0, 0x56781234UL), "a missing bus cannot identify a function");
    Check(!NvmePciFunctionPresent(2, 0x56781234UL), "a short vendor probe cannot identify a function");
    Check(!NvmePciFunctionPresent(4, 0x56780000UL), "vendor zero is absent");
    Check(!NvmePciFunctionPresent(4, 0x5678FFFFUL), "vendor FFFF is absent");
    Check(NvmePciFunctionPresent(4, 0x56781234UL), "complete valid vendor probe");
    do {
        visited++;
    } while (NvmePciNextSlot(&bus, &slot));
    Check(visited == 65536UL && bus == 256 && slot == 0, "scan covers every slot through bus 255");
    Check(NvmeStartPollWhy9x(0, 0, 1, 1, 10) == POLL_WHY_NONE,
          "9x uses the routed PCI line even without port IRQ fields");
    Check(NvmeStartPollWhy9x(1, 0, 1, 1, 10) == POLL_WHY_IRQ_ZERO,
          "IRQ=0 forces polling even with a routed PCI line");
    Check(NvmeStartPollWhy9x(0, 1, 1, 1, 10) == POLL_WHY_NO_IRQ,
          "dump mode has no usable IRQ");
    Check(NvmeStartPollWhy9x(0, 0, 0, 1, 10) == POLL_WHY_VMD_REMAP,
          "VMD and remap cannot use a PCI line");
    Check(NvmeStartPollWhy9x(0, 0, 1, 0, 11) == POLL_WHY_NO_IRQ &&
          NvmeStartPollWhy9x(0, 0, 1, 5, 11) == POLL_WHY_NO_IRQ,
          "invalid PCI pins force polling");
    Check(NvmeStartPollWhy9x(0, 0, 1, 1, 0) == POLL_WHY_NO_IRQ &&
          NvmeStartPollWhy9x(0, 0, 1, 1, 0xFF) == POLL_WHY_NO_IRQ,
          "invalid PCI lines force polling");
    Check(4UL * (NVME_PCI_COMMAND_DWORD + 1) == 8, "PCI Command read spans two config dwords");
    Check(NvmePciHeaderCommand(commandHeader) == 0x0406U,
          "PCI Command comes from the low half of the second dword");
    Check(NvmePciCommandMatches(0x0406U, 0x0006U), "hardwired clear INTx disable is tolerated");
    Check(NvmePciCommandMatches(0x0006U, 0x0406U), "hardwired set INTx disable is tolerated");
    Check(!NvmePciCommandMatches(0x0406U, 0x0004U), "memory decode must match");
    Check(!NvmePciCommandMatches(0x0406U, 0x0002U), "bus mastering must match");
    Check(!NvmePciCommandMatches(0x0406U, 0x0007U), "I/O decode must match");
    Check(!NvmePciCommandMatches(0x0007U, 0xFFFFU), "an unavailable command read is rejected");
    Check(NvmeIntxEnabled9x(0x0006) && NvmeIntxEnabled9x(0x0107), "enabled INTx keeps decode and DMA on");
    Check(!NvmeIntxEnabled9x(0x0406), "a successful decode write can still leave INTx off");
    Check(!NvmeIntxEnabled9x(0xFFFF), "an unavailable read cannot confirm INTx");
    Check(!NvmeIntxEnabled9x(0x0004) && !NvmeIntxEnabled9x(0x0002),
          "INTx readback rejects lost memory decode or bus mastering");
    Check(NvmeScsiPortIntxVerified9x(1, 0x0006, 0x0006, 0, 0xFFFF),
          "a verified ScsiPort write works without raw access");
    Check(NvmeScsiPortIntxVerified9x(1, 0x0006, 0x0006, 1, 0x0006),
          "matching readbacks confirm a verified ScsiPort write");
    Check(!NvmeScsiPortIntxVerified9x(0, 0x0006, 0x0006, 1, 0x0006),
          "a failed ScsiPort write requires the raw retry");
    Check(!NvmeScsiPortIntxVerified9x(1, 0x0006, 0x0406, 0, 0xFFFF),
          "an ignored Command bit requires the raw retry");
    Check(!NvmeScsiPortIntxVerified9x(1, 0x0006, 0x0006, 1, 0x0406),
          "the raw Command can contradict the ScsiPort readback");

    Check(NvmeChooseTimer9x(0, 0, 0, 0, 0) == NvmeTimerIdle, "default idle adapter stops the timer");
    Check(NvmeChooseTimer9x(1, 0, 0, 0, 0) == NvmeTimerPeriodic, "namespace polling keeps the idle timer");
    Check(NvmeChooseTimer9x(0, 1, 0, 0, 0) == NvmeTimerWatchdog, "outstanding I/O keeps the watchdog");
    Check(NvmeChooseTimer9x(1, 1, 0, 0, 0) == NvmeTimerWatchdog, "active I/O takes priority over namespace polling");
    Check(NvmeChooseTimer9x(0, 0, 1, 0, 0) == NvmeTimerWatchdog, "issued or held requests keep the watchdog");
    Check(NvmeChooseTimer9x(0, 0, 0, 1, 0) == NvmeTimerWatchdog, "admin or AER log work keeps the watchdog");
    Check(NvmeChooseTimer9x(0, 0, 0, 0, 1) == NvmeTimerWatchdog, "recovery or drain work keeps the timer");

    CheckBar0Restore();
    CheckPrpReuse();
    CheckSplit();
    CheckOrderedSplit();
    printf("bar9x: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
