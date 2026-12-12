/*
 * Windows types used by the host tests.
 *
 * Copyright (c) 2026 Retro Driver Consortium. Original author: Yeo Kheng Meng.
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifndef MSI_TEST_SHIM_H
#define MSI_TEST_SHIM_H

#include <stddef.h>
#include <stdint.h>

typedef uint8_t BOOLEAN;
typedef uint8_t UCHAR, *PUCHAR;
typedef uint16_t USHORT;
typedef uint32_t ULONG, *PULONG;
typedef uintptr_t ULONG_PTR;
typedef ULONG_PTR KAFFINITY;
typedef void VOID, *PVOID;

#define TRUE 1
#define FALSE 0

#endif
