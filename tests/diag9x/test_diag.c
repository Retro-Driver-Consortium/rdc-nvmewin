#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

typedef unsigned int ULONG;
#ifdef __WATCOMC__
typedef unsigned __int64 ULONGLONG;
#else
typedef unsigned long long ULONGLONG;
#endif
#define FIELD_OFFSET(Type, Field) offsetof(Type, Field)
#define NVMEWIN_INFO_LUNS 8
#include "nvmeinfo.h"

static void test_info_sizes(void)
{
    assert(NVMEWIN_INFO_SIZE_V1 == 160);
    assert(offsetof(NVMEWIN_INFO, MaxTransfer) == 20);
    assert(offsetof(NVMEWIN_INFO, InterruptCount) == 28);
    assert(offsetof(NVMEWIN_INFO, IoQueueEntries) == 164);
#ifdef NVMEWIN_W9X
    assert(NVMEWIN_INFO_SIZE_QUEUES == 168);
    assert(NVMEWIN_INFO_SIZE_C1 == 184);
    assert(sizeof(NVMEWIN_INFO) == 192);
    assert(NvmeInfoSize9x(0) == 0);
    assert(NvmeInfoSize9x(159) == 0);
    assert(NvmeInfoSize9x(160) == 160);
    assert(NvmeInfoSize9x(167) == 160);
    assert(NvmeInfoSize9x(168) == 168);
    assert(NvmeInfoSize9x(183) == 168);
    assert(NvmeInfoSize9x(184) == 184);
    assert(NvmeInfoSize9x(191) == 184);
    assert(NvmeInfoSize9x(192) == 192);
    assert(NvmeInfoSize9x(0xFFFFFFFFU) == 192);
#else
    assert(sizeof(NVMEWIN_INFO) == 168);
#endif
}

#ifdef NVMEWIN_W9X
#include "../../tools/portdiag9x.h"

static void test_vsd_reply(void)
{
    NVME_VSD_DIAG_REPLY reply;
    const unsigned char failed[] = { 2, 0x12, 0x16, 0x12, 0x84, 2, 5, 0x24, 1, 6, 16 };
    const unsigned char meFailure[] = { 2, 0x12, 0x12, 0, 1, 0, 0, 0, 0, 6, 0x10, 0, 0, 0, 0, 0 };
    const unsigned char *details;

    assert(sizeof(reply) == 81);
    assert(offsetof(NVME_VSD_DIAG_REPLY, Identity) == 5);
    assert(offsetof(NVME_VSD_DIAG_REPLY, Snapshot) == 21);
    memset(&reply, PP_VSD_REPLY_CANARY, sizeof(reply));
    assert(!PpVsdReplyWritten(&reply, PP_VSD_COUNT_CANARY));
    assert(!PpVsdReplyWritten(&reply, sizeof(reply)));
    memset(&reply, 0, sizeof(reply));
    assert(!PpVsdReplyWritten(&reply, PP_VSD_COUNT_CANARY));
    assert(!PpVsdReplyWritten(&reply, 0));
    assert(!PpVsdReplyWritten(&reply, sizeof(reply) - 1));
    assert(!PpVsdReplyWritten(&reply, sizeof(reply) + 1));
    assert(PpVsdReplyWritten(&reply, sizeof(reply))); /* READY has status zero. */
    reply.Status = NVME_VSD_DIAG_PENDING;
    assert(PpVsdReplyWritten(&reply, sizeof(reply)));
    reply.Status = NVME_VSD_DIAG_FAILED;
    assert(!PpVsdFailure(&reply, sizeof(reply))); /* An older VSD leaves Identity zero. */
    memcpy(reply.Identity, failed, sizeof(failed));
    details = PpVsdFailure(&reply, sizeof(reply));
    assert(details && details[NVME_VSD_FAIL_STAGE] == NVME_VSD_STAGE_COMPLETE);
    assert(details[NVME_VSD_FAIL_OPCODE] == NVME_DIAG_INQUIRY);
    assert((details[NVME_VSD_FAIL_IOR] | (details[NVME_VSD_FAIL_IOR + 1] << 8)) == 0x1216);
    assert(details[NVME_VSD_FAIL_SRB] == 0x84 && details[NVME_VSD_FAIL_SCSI] == 2);
    assert(details[NVME_VSD_FAIL_KEY] == 5 && details[NVME_VSD_FAIL_ASC] == 0x24 &&
           details[NVME_VSD_FAIL_ASCQ] == 1 && details[NVME_VSD_FAIL_REASON] == NVME_VSD_FAIL_STATUS);
    assert(NvmeDiagGet32(details + NVME_VSD_FAIL_DETAIL) == 16);
    assert(!PpVsdFailure(&reply, sizeof(reply) - 1));
    memcpy(reply.Identity, meFailure, sizeof(meFailure));
    details = PpVsdFailure(&reply, sizeof(reply));
    assert(details && details[NVME_VSD_FAIL_STAGE] == NVME_VSD_STAGE_COMPLETE);
    assert(details[NVME_VSD_FAIL_OPCODE] == NVME_DIAG_INQUIRY);
    assert((details[NVME_VSD_FAIL_IOR] | (details[NVME_VSD_FAIL_IOR + 1] << 8)) == 0x12);
    assert(details[NVME_VSD_FAIL_SRB] == 1 && details[NVME_VSD_FAIL_SCSI] == 0);
    assert(details[NVME_VSD_FAIL_REASON] == NVME_VSD_FAIL_STATUS);
    assert(NvmeDiagGet32(details + NVME_VSD_FAIL_DETAIL) == NVME_DIAG_ID_SIZE);
    reply.Status = NVME_VSD_DIAG_READY;
    assert(!PpVsdFailure(&reply, sizeof(reply)));
}

static void test_counters(void)
{
    NVME_SRB_SIZES9X sizes = {0, 0, 0, 0};
    NVME_SPLIT_STATS9X split = {0, 0xFFFFFFFEU};

    NvmeDiagAdmission9x(&sizes, 0);
    assert(sizes.LargestSrb == 0 && sizes.SmallSrbs == 0);
    NvmeDiagAdmission9x(&sizes, 64512);
    assert(sizes.SmallSrbs == 1 && sizes.LargestSrb == 64512);
    NvmeDiagAdmission9x(&sizes, 64513);
    assert(sizes.SmallSrbs == 1 && sizes.LargestSrb == 64513);
    NvmeDiagAdmission9x(&sizes, 524288);
    assert(sizes.LargeSrbs == 0 && sizes.LargestSrb == 524288);
    NvmeDiagAdmission9x(&sizes, 524289);
    assert(sizes.LargeSrbs == 1 && sizes.LargestSrb == 524289);
    assert(sizes.LimitRejectedSrbs == 0);
    NvmeDiagRejected9x(&sizes);
    NvmeDiagRejected9x(&sizes);
    assert(sizes.LimitRejectedSrbs == 2);
    assert(sizes.SmallSrbs == 1 && sizes.LargeSrbs == 1 && sizes.LargestSrb == 524289);
    sizes.SmallSrbs = sizes.LargeSrbs = sizes.LimitRejectedSrbs = 0xFFFFFFFFU;
    NvmeDiagAdmission9x(&sizes, 1);
    NvmeDiagAdmission9x(&sizes, 0xFFFFFFFFU);
    NvmeDiagRejected9x(&sizes);
    assert(sizes.SmallSrbs == 0xFFFFFFFFU && sizes.LargeSrbs == 0xFFFFFFFFU);
    assert(sizes.LimitRejectedSrbs == 0xFFFFFFFFU && sizes.LargestSrb == 0xFFFFFFFFU);
    NvmeDiagIncrement9x(&split.SplitSrbs);
    NvmeDiagIncrement9x(&split.SplitChildrenIssued);
    NvmeDiagIncrement9x(&split.SplitChildrenIssued);
    assert(split.SplitSrbs == 1 && split.SplitChildrenIssued == 0xFFFFFFFFU);
}

static void test_cdb(void)
{
    unsigned char rb[10] = {0x3C, 2, 0x53, 0, 0, 0, 0, 0, NVME_DIAG_SIZE, 0};
    unsigned char inq[6] = {0x12, 1, 0xC9, 0, NVME_DIAG_ID_SIZE, 0};
    unsigned int i;

    assert(NvmeDiagLength9x(rb, 10, 1, 1, 256, NVME_DIAG_SIZE) == NVME_DIAG_SIZE);
    assert(NvmeDiagLength9x(rb, 10, 1, 1, 5, NVME_DIAG_SIZE) == 5);
    assert(NvmeDiagLength9x(rb, 10, 1, 0, 0, NVME_DIAG_SIZE) == 0);
    assert(NvmeDiagLength9x(rb, 10, 0, 0, 0, NVME_DIAG_SIZE) == NVME_DIAG_REFUSE);
    assert(NvmeDiagLength9x(rb, 10, 1, 0, 5, NVME_DIAG_SIZE) == NVME_DIAG_REFUSE);
    assert(NvmeDiagLength9x(rb, 10, 0, 1, 5, NVME_DIAG_SIZE) == NVME_DIAG_REFUSE);
    assert(NvmeDiagLength9x(rb, 9, 1, 1, 5, NVME_DIAG_SIZE) == NVME_DIAG_REFUSE);
    for (i = 0; i < sizeof(rb); i++) {
        unsigned char saved = rb[i];
        if (i >= 6 && i <= 8) continue;
        rb[i] ^= 1;
        assert(NvmeDiagLength9x(rb, 10, 1, 1, 32, NVME_DIAG_SIZE) == NVME_DIAG_REFUSE);
        rb[i] = saved;
    }
    rb[8] = 0;
    assert(NvmeDiagLength9x(rb, 10, 0, 0, 0, NVME_DIAG_SIZE) == 0);
    rb[8] = 1;
    assert(NvmeDiagLength9x(rb, 10, 1, 1, 256, NVME_DIAG_SIZE) == 1);
    rb[6] = 0xFF;
    assert(NvmeDiagLength9x(rb, 10, 1, 1, 256, NVME_DIAG_SIZE) == NVME_DIAG_SIZE);
    assert(NvmeDiagLength9x(inq, 6, 1, 1, 2, NVME_DIAG_ID_SIZE) == 2);
    assert(NvmeDiagLength9x(inq, 6, 1, 1, 64, NVME_DIAG_ID_SIZE) == NVME_DIAG_ID_SIZE);
    inq[4] = 0;
    assert(NvmeDiagLength9x(inq, 6, 0, 0, 0, NVME_DIAG_ID_SIZE) == 0);
    inq[4] = 1;
    assert(NvmeDiagLength9x(inq, 6, 1, 1, 64, NVME_DIAG_ID_SIZE) == 1);
    inq[3] = 1;
    assert(NvmeDiagLength9x(inq, 6, 1, 1, 64, NVME_DIAG_ID_SIZE) == NVME_DIAG_ID_SIZE);
    inq[1] = 3;
    assert(NvmeDiagLength9x(inq, 6, 1, 1, 64, NVME_DIAG_ID_SIZE) == NVME_DIAG_REFUSE);
}

static void test_parse(void)
{
    unsigned char id[NVME_DIAG_ID_SIZE], reply[NVME_DIAG_SPLIT_SIZE];
    const unsigned char sig[] = "NVMEWIN";

    NvmeDiagIdentity9x(id, 12, 31 | (7 << 5));
    assert(memcmp(id + 4, sig, sizeof(sig)) == 0);
    assert(id[13] == 12 && id[14] == 31 && id[15] == 7);
    assert(NvmeDiagParseIdentity9x(id, sizeof(id)));
    assert(!NvmeDiagParseIdentity9x(id, sizeof(id) - 1));
    id[12]++;
    assert(!NvmeDiagParseIdentity9x(id, sizeof(id)));
    id[12]--;
    id[15] = 8;
    assert(!NvmeDiagParseIdentity9x(id, sizeof(id)));

    memset(reply, 0, sizeof(reply));
    NvmeDiagSignature9x(reply);
    assert(memcmp(reply, sig, sizeof(sig)) == 0);
    NvmeDiagPut32(reply + 8, NVME_DIAG_VERSION);
    NvmeDiagPut32(reply + 12, NVME_DIAG_SIZE);
    NvmeDiagPut32(reply + NVME_DIAG_MAX_TRANSFER, 0x12345678U);
    assert(!NvmeDiagParse9x(reply, sizeof(reply)));
    NvmeDiagPut32(reply + NVME_DIAG_END, NVME_DIAG_END_MARKER);
    assert(NvmeDiagParse9x(reply, sizeof(reply)));
    assert(reply[16] == 0x78 && reply[19] == 0x12);
    assert(NvmeDiagGet32(reply + NVME_DIAG_MAX_TRANSFER) == 0x12345678U);
    assert(NvmeDiagParseSplit9x(reply, NVME_DIAG_SIZE));
    assert(NvmeDiagParse9x(reply, NVME_DIAG_SIZE));
    assert(!NvmeDiagParse9x(reply, NVME_DIAG_SIZE - 1));
    NvmeDiagPut32(reply + 12, NVME_DIAG_SPLIT_SIZE);
    assert(!NvmeDiagParseSplit9x(reply, sizeof(reply)));
    NvmeDiagPut32(reply + NVME_DIAG_SPLIT_SRBS, 1);
    NvmeDiagPut32(reply + NVME_DIAG_SPLIT_CHILDREN, 16);
    NvmeDiagPut32(reply + NVME_DIAG_SPLIT_END, NVME_DIAG_END_MARKER);
    assert(!NvmeDiagParse9x(reply, sizeof(reply)));
    assert(NvmeDiagParseSplit9x(reply, sizeof(reply)));
    assert(!NvmeDiagParseSplit9x(reply, sizeof(reply) - 1));
    assert(NvmeDiagGet32(reply + NVME_DIAG_SPLIT_SRBS) == 1);
    assert(NvmeDiagGet32(reply + NVME_DIAG_SPLIT_CHILDREN) == 16);
    reply[8]++;
    assert(!NvmeDiagParseSplit9x(reply, sizeof(reply)));
    reply[8]--;
    reply[12]--;
    assert(!NvmeDiagParseSplit9x(reply, sizeof(reply)));
    reply[12]++;
    reply[7]++;
    assert(!NvmeDiagParseSplit9x(reply, sizeof(reply)));
}
#endif

int main(void)
{
    test_info_sizes();
#ifdef NVMEWIN_W9X
    test_counters();
    test_cdb();
    test_parse();
    test_vsd_reply();
    puts("diag9x: counters, QUERY_INFO sizes, CDBs, envelope and VSD reply guards passed");
#else
    puts("diag9x: legacy NT QUERY_INFO layout passed");
#endif
    return 0;
}
