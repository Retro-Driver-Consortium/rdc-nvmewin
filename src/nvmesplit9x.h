// SPDX-License-Identifier: BSD-3-Clause
//
// Copyright (c) 2026, Yeo Kheng Meng
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are met:
//
// 1. Redistributions of source code must retain the above copyright notice,
//    this list of conditions and the following disclaimer.
// 2. Redistributions in binary form must reproduce the above copyright
//    notice, this list of conditions and the following disclaimer in the
//    documentation and/or other materials provided with the distribution.
// 3. Neither the name of the copyright holder nor the names of its
//    contributors may be used to endorse or promote products derived from
//    this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
// AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
// IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
// ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
// LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
// CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
// SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
// INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
// CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
// ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
// POSSIBILITY OF SUCH DAMAGE.
//
// Adapted from xHCI98 3.6.0.0 Stor98, src/stor98/src/engine.c
// (EngIssueMidChild and EngChildCompleted), engine.h, and lifecycle.c.
// https://github.com/yeokm1/xhci98, commit 044021d0178de83f8c6b0818bc3aa1ecc10cc2f5.

#ifndef NVME_SPLIT9X_H
#define NVME_SPLIT9X_H

#define NVME_PORT_TRANSFER_BYTES_9X (2UL * 1024 * 1024)

static __inline unsigned long NvmeSplitPortLimit9x(int Enabled, unsigned long ChildBytes,
                                                  unsigned long Children)
{
    unsigned long limit;
    if (!Enabled) return ChildBytes;
    limit = ChildBytes * (Children != 0 ? Children : 1);
    return limit < NVME_PORT_TRANSFER_BYTES_9X ? limit : NVME_PORT_TRANSFER_BYTES_9X;
}

static __inline unsigned long NvmeSplitChildCount9x(unsigned long Bytes, unsigned long ChildBytes)
{
    return (Bytes - 1) / ChildBytes + 1;
}

static __inline unsigned long NvmeSplitChildLength9x(unsigned long BytesLeft, unsigned long ChildBytes)
{
    return BytesLeft > ChildBytes ? ChildBytes : BytesLeft;
}

// Keep the first failure and settle only when the last part of the split is done.
static __inline int NvmeSplitChildDone9x(unsigned short Status, unsigned short *FirstError,
                                         unsigned short *Outstanding)
{
    if (*FirstError == 0 && Status != 0) *FirstError = Status;
    return --*Outstanding == 0;
}

#endif
