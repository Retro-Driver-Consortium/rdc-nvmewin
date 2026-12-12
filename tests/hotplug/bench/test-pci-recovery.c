/* Host double for legacy PCI config access and expiry fencing. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t ULONG, *PULONG;
typedef uint16_t USHORT, *PUSHORT;
typedef uint64_t ULONGLONG;
typedef unsigned char UCHAR;
typedef unsigned char *PUCHAR;
typedef void VOID, *PVOID;
typedef int BOOLEAN;
#define IN
#define OUT
#define TRUE 1
#define FALSE 0
/* PCI CONSTANTS */
#define PCI_VENDOR_ID_OFFSET 0
#define PCI_COMMAND_OFFSET 4
#define PCI_REVISION_ID_OFFSET 8
#define PCI_BASE_ADDRESS_0 0x10
#define PCI_BASE_ADDRESS_1 0x14
#define PCI_SUBSYSTEM_VENDOR_ID_OFFSET 0x2c
#define PCI_CONFIG_ADDRESS_PORT ((uintptr_t)0xcf8)
#define PCI_CONFIG_DATA_PORT ((uintptr_t)0xcfc)
#define PCI_CONFIG_ENABLE 0x80000000U
#define PCI_ENABLE_MEMORY_SPACE 2
#define PCI_ENABLE_BUS_MASTER 4
#define PCI_INTERRUPT_DISABLE 0x400
/* PCI CONSTANTS */

typedef struct {
    BOOLEAN Replaced;
/* PCI FIELDS */
    ULONG VendorId, DeviceId, SubsystemVendorId, SubsystemId, BusNumber, SlotNumber;
    ULONG HpPciBar0, HpPciBar1, HpPciClassRevision;
    ULONGLONG HpPciSerial;
    UCHAR HpPciDsnState;
    BOOLEAN HpPciBaseIdsValid;
    PUCHAR VmdChildCfg;
#ifdef NVMEWIN_W9X
    BOOLEAN HpPciViaPorts, HpPciWriteRefused;
#else
    ULONG HpPciConfig[1024];
#endif
/* PCI FIELDS */
} HW_DEVICE_EXTENSION, *PHW_DEVICE_EXTENSION;

/* PCI MODEL */
#ifndef TIMED_RECOVERY
#ifdef NVMEWIN_W9X
#define NVME_RECOVERY_PCI(d) ((d)->HpPciViaPorts || (d)->VmdChildCfg)
#else
#define NVME_RECOVERY_PCI(d) (TRUE)
#endif
#endif
static ULONG config[1024], config_length, writes, degraded;
static const ULONG command = PCI_COMMAND_OFFSET / 4;
static const ULONG bar0 = PCI_BASE_ADDRESS_0 / 4;
static const ULONG bar1 = PCI_BASE_ADDRESS_1 / 4;
static const ULONG subsystem = PCI_SUBSYSTEM_VENDOR_ID_OFFSET / 4;
static const ULONG dsn_header = 0x180 / 4;
static const ULONG dsn_low = 0x184 / 4;
static const ULONG dsn_high = 0x188 / 4;
static const ULONG moved_bar = 0xd0000004;

static ULONG ReadPciConfigDword(PHW_DEVICE_EXTENSION d, ULONG offset)
{
#if defined(TIMED_RECOVERY) || defined(NVMEWIN_W9X)
    assert(NVME_RECOVERY_PCI(d));
#endif
#ifdef TIMED_RECOVERY
    if (offset == PCI_VENDOR_ID_OFFSET) ++d->PciChecks;
#endif
    return offset + sizeof(ULONG) <= config_length || d->VmdChildCfg ?
           config[offset / 4] : UINT32_MAX;
}
static USHORT ReadPciConfigWord(PHW_DEVICE_EXTENSION d, ULONG offset)
{
    assert(offset == PCI_COMMAND_OFFSET);
    return offset + 2 <= config_length || d->VmdChildCfg ? (USHORT)config[command] : 0xffff;
}
static void WritePciConfigWord(PHW_DEVICE_EXTENSION d, ULONG offset, USHORT value)
{
    (void)d;
    assert(offset == PCI_COMMAND_OFFSET);
    config[command] = (config[command] & 0xffff0000) | value;
    ++writes;
}

#ifdef NVMEWIN_W9X
typedef struct {
    union {
        ULONG AsULONG;
        struct {
            unsigned DeviceNumber : 5;
            unsigned FunctionNumber : 3;
        } bits;
    } u;
} PCI_SLOT_NUMBER;

static ULONG address, refused;
static BOOLEAN masked, mirror_extended;
static ULONG dropped_selector_bits;
static const ULONG saved_address = 0x80001234;
static const ULONG slot_address = PCI_CONFIG_ENABLE | (3U << 16) | (16U << 11);

static ULONG selected_offset(void)
{
    ULONG offset = address & 0xfc;
    assert((address & 0x80ffff00U) == slot_address);
    if (!mirror_extended) offset |= (address >> 16) & 0xf00;
    return offset;
}
static ULONG ScsiPortReadPortUlong(PULONG port)
{
    ULONG offset;
    assert(masked);
    if ((uintptr_t)port == PCI_CONFIG_ADDRESS_PORT) return address;
    assert((uintptr_t)port == PCI_CONFIG_DATA_PORT);
    offset = selected_offset();
    return offset + 4 <= config_length ? config[offset / 4] : UINT32_MAX;
}
static USHORT ScsiPortReadPortUshort(PUSHORT port)
{
    return (USHORT)ScsiPortReadPortUlong((PULONG)port);
}
static void ScsiPortWritePortUlong(PULONG port, ULONG value)
{
    assert(masked);
    if ((uintptr_t)port == PCI_CONFIG_ADDRESS_PORT) {
        address = value & ~dropped_selector_bits;
    } else {
        assert((uintptr_t)port == PCI_CONFIG_DATA_PORT);
        config[selected_offset() / 4] = value;
        ++writes;
    }
}
static void ScsiPortWritePortUshort(PUSHORT port, USHORT value)
{
    assert(masked && (uintptr_t)port == PCI_CONFIG_DATA_PORT);
    WritePciConfigWord(NULL, selected_offset(), value);
}
#else
static ULONG GetPciConfig(PHW_DEVICE_EXTENSION d, ULONG bus, ULONG slot, void *buf, ULONG size)
{
    (void)d;
    assert(bus == 3 && slot == 16);
    if (size > config_length) size = config_length;
    memcpy(buf, config, size);
    return size;
}
#endif

static void ScsiDebugPrint(int level, const char *format, ...)
{
#ifdef NVMEWIN_W9X
    assert(!masked && address == saved_address);
    if (strstr(format, "write refused")) {
        assert(level == 1);
        ++refused;
    }
#endif
#ifdef TIMED_RECOVERY
    if (strstr(format, "recovery identity or capabilities rejected")) ++identity_rejections;
#endif
    if (strstr(format, "PCI DSN unavailable")) {
        assert(level == 1);
        ++degraded;
    }
}

static void init_pci(PHW_DEVICE_EXTENSION d, BOOLEAN extended)
{
    memset(config, 0, sizeof(config));
    writes = degraded = 0;
    config_length = extended ? sizeof(config) : 0x100;
#ifdef NVMEWIN_W9X
    d->HpPciViaPorts = TRUE;
    address = saved_address;
    refused = dropped_selector_bits = 0;
    mirror_extended = !extended;
#endif
    d->VendorId = 0x1234;
    d->DeviceId = 0x5678;
    d->SubsystemVendorId = 0x4321;
    d->SubsystemId = 0x8765;
    d->BusNumber = 3;
    d->SlotNumber = 16;
    d->HpPciBar0 = config[bar0] = 0xc0000004;
    d->HpPciBar1 = config[bar1];
    config[PCI_VENDOR_ID_OFFSET / 4] = 0x56781234;
    config[PCI_REVISION_ID_OFFSET / 4] = 0x01080201;
    config[subsystem] = 0x87654321;
    config[command] = 0xa0000000 | PCI_ENABLE_BUS_MASTER;
}
/* PCI MODEL */

/* DRIVER INSERT */

static void init(PHW_DEVICE_EXTENSION d, BOOLEAN extended)
{
    memset(d, 0, sizeof(*d));
    init_pci(d, extended);
}

static void fence_relocated(PHW_DEVICE_EXTENSION d)
{
    ULONG before = writes;

    config[bar0] = moved_bar;
    assert(NvmeFencePci(d) && writes == before + 1);
    assert(config[command] == (0xa0000000 | PCI_INTERRUPT_DISABLE));
    assert(config[bar0] == moved_bar);
    assert(NvmeFencePci(d) && writes == before + 1);

    config[command] |= PCI_ENABLE_BUS_MASTER;
    config[bar0] += 0x100000;
    config[bar1] = 7;
    assert(NvmeFencePci(d) && writes == before + 2);
    assert(config[bar0] == moved_bar + 0x100000 && config[bar1] == 7);
}

static void serial_checks(PHW_DEVICE_EXTENSION d)
{
    config[0x100 / 4] = 0x18010001;
    config[dsn_header] = 0x00010003;
    config[dsn_low] = 0x87654321;
    config[dsn_high] = 0x12345678;
    NvmeSavePciIdentity(d);
    assert(!degraded);
    assert(d->HpPciSerial == UINT64_C(0x1234567887654321));

    config[bar0] = moved_bar;
    config[dsn_high] ^= 1;
    assert(!NvmeFencePci(d) && !writes);
    config[dsn_high] ^= 1;
    config[dsn_header] = 0;
    assert(!NvmeFencePci(d) && !writes);
    config[dsn_header] = 0x00010003;
    fence_relocated(d);
}

int main(void)
{
    HW_DEVICE_EXTENSION d = {0};

    init(&d, FALSE);
    NvmeSavePciIdentity(&d);
    assert(d.HpPciDsnState == PciDsnUnavailable && d.HpPciBaseIdsValid);
    assert(NvmePciIdentityMatches(&d) && degraded == 1);
    config[subsystem] ^= 1;
    assert(!NvmeFencePci(&d) && !writes);
#ifdef NVMEWIN_W9X
    assert(!NvmeAccessPciPorts(&d, PCI_COMMAND_OFFSET, 2, PciPortWrite, 0));
    assert(!NvmeAccessPciPorts(&d, PCI_BASE_ADDRESS_0, 4, PciPortWrite, 0));
    assert(refused == 1 && address == saved_address && !masked);
    d.HpPciWriteRefused = FALSE; /* NvmeBeginRecovery reset is exercised in the timer bench. */
    assert(!NvmeFencePci(&d) && refused == 2);
#endif
    config[subsystem] ^= 1;
    config[PCI_REVISION_ID_OFFSET / 4] ^= 1;
    assert(!NvmeFencePci(&d) && !writes);
    config[PCI_REVISION_ID_OFFSET / 4] ^= 1;
    config[command] = UINT32_MAX;
    assert(!NvmeFencePci(&d) && !writes);
    config[command] = 0xa0000000 | PCI_ENABLE_BUS_MASTER;
    d.Replaced = TRUE;
    config[0] ^= 1;
    assert(!NvmeFencePci(&d) && !writes);
    config[0] ^= 1;
    assert(NvmeFencePci(&d) && writes == 1); /* Unmoved BAR, decode disabled. */
    config[command] |= PCI_ENABLE_BUS_MASTER;
    fence_relocated(&d);

#ifdef NVMEWIN_W9X
    assert(NvmeProbeRecoveryPci(&d) == FALSE);
    assert(!NvmeAccessPciPorts(&d, PCI_BASE_ADDRESS_0, 4, PciPortWrite, d.HpPciBar0));
    config[bar0] = 4;
    config[bar1] = 0;
    assert(NvmeAccessPciPorts(&d, PCI_BASE_ADDRESS_0, 4, PciPortWrite, d.HpPciBar0));
    assert(NvmeProbeRecoveryPci(&d));
#endif

    init(&d, TRUE);
    serial_checks(&d);
    config[command] |= PCI_ENABLE_BUS_MASTER;
    config_length = 0x100;
    assert(!NvmeFencePci(&d) && writes == 2);

    init(&d, TRUE);
#ifdef NVMEWIN_W9X
    d.HpPciViaPorts = FALSE;
#endif
    d.VmdChildCfg = (PUCHAR)config;
    serial_checks(&d);

    init(&d, TRUE);
    NvmeSavePciIdentity(&d);
    assert(d.HpPciDsnState == PciDsnUnavailable);
    config[0x100 / 4] = 0x10010001; /* Broken capability chain. */
    fence_relocated(&d);

    puts("PCI config identity, DSN, BAR relocation and fence checks passed");
    return 0;
}
