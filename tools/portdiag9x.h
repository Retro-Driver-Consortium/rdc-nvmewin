/* User-mode validation of the Windows 9x VSD diagnostic reply. */
#ifndef PORTDIAG9X_H
#define PORTDIAG9X_H

#include "../src/nvmevsd9x.h"

#define PP_VSD_COUNT_CANARY 0xFFFFFFFFUL
#define PP_VSD_REPLY_CANARY 0xA5

static int PpVsdReplyWritten(const NVME_VSD_DIAG_REPLY *reply, unsigned long count)
{
    /* Every supported reply writes Status, including pending and busy replies. */
    return count == sizeof(*reply) && reply->Status != PP_VSD_REPLY_CANARY;
}

static const unsigned char *PpVsdFailure(const NVME_VSD_DIAG_REPLY *reply, unsigned long count)
{
    if (PpVsdReplyWritten(reply, count) && reply->Status == NVME_VSD_DIAG_FAILED &&
        reply->Identity[NVME_VSD_FAIL_STAGE] != 0)
        return reply->Identity;
    return 0;
}

#endif
