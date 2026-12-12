# RDC NVMe driver for Windows

The **RDC NVMe driver for Windows** is a SCSI miniport driver for NVMe SSDs. It lets Windows 95, 98 and Me, Windows NT 3.1, 3.50, 3.51 and 4.0, and Windows 2000, XP, Server 2003, Vista and 7 (x86 and x64, also Alpha AXP) install on, boot from and use NVMe drives — a storage interface that did not exist when these systems were written.

> **NVMENT, the predecessor to the RDC NVMe driver for Windows, was based on [nvme2k](https://github.com/techomancer/nvme2k) by DominBear (Dominik Behr).** The current driver continues that work with the source layout of its sibling drivers AHCINT, IDENT and MMCSDNT, a Windows 9x build and the additions listed in the [version history](#version-history). The original copyright and the 3-Clause BSD license are kept.

| | |
|---|---|
| **Version** | 3.6 |
| **Operating systems** | Windows 95 (beta) / 98 / Me · Windows NT 3.1 / 3.50 / 3.51 / 4.0 · Windows 2000 / XP / Server 2003 (x86, Alpha) · Windows XP x64 / Server 2003 x64 · Windows Vista / 7 (x86, see test coverage below) |
| **Hardware** | NVMe controllers (PCI class code `01-08-02`), NVMe 1.0 and later, up to 32 per system; also NVMe controllers behind an Intel VMD and, on NT 3.1–4.0, NVMe controllers that Intel RST remaps into the AHCI function |
| **Devices** | Up to 32 namespaces per controller, each a disk (512, 1024, 2048 and 4096-byte LBA formats) |
| **Binaries** | `NVMEWIN.MPD` (Windows 9x/Me) · `NVMEWVSD.VXD` (Windows 98 SE / Me / 95: large requests) · `nvmewin.sys` (NT 3.1–4.0) · `nvmewin.sys` (2000/XP/2003, x86 and x64) · `nvmecfg.exe` (port program, NT 3.1–4.0 and 9x/Me) |
| **License** | 3-Clause BSD, `NVMEWVSD.VXD` included — see [License](#license) |

## Highlights

- **Install and boot** on every target: F6 / OEM driver disks for text-mode setup from NT 3.1 to XP x64, Have Disk for installed systems, Device Manager on Windows 9x
- **Large requests on Windows 98 SE, Me and 95**. With the installed IOS layer, requests up to the miniport's advertised limit can arrive whole. On Windows 98 SE and Me this limit is normally 2 MiB, and the miniport splits reads and writes above the controller's MDTS. See [Large requests on Windows 98 SE, Me and 95](#large-requests-on-windows-98-se-me-and-95).
- **Queued I/O on up to four I/O queue pairs** (multi-queue, up to 252 commands outstanding) with tagged command queuing on the NT family, completed by interrupt, with a watchdog that falls back to Fast Polling where interrupts do not arrive
- **TRIM** through Dataset Management (SCSI UNMAP), plus `tools\trimnt.exe` to deallocate the free space of a volume on systems that never send TRIM
- **Health**: SMART through the `atapi.sys`-compatible "SCSIDISK" IOCTL, ATA PASS-THROUGH IDENTIFY/SMART, and LOG SENSE pages for temperature, wear and critical warnings
- **Power management**: shutdown notification at system shutdown, hibernation and crash dumps on 2000/XP, power states for START STOP UNIT, autonomous power state transitions on request
- **Up to 32 namespaces per controller and 32 controllers**; single namespaces can be left out with `OFF=`
- **Robust**: controller reset and recovery after a hang, namespaces with large LBA formats, controllers without namespaces handled cleanly
- **One source tree** for all targets, with the same SCSI translation layer and IOCTL conventions as AHCINT, IDENT and MMCSDNT
- **Namespaces tab in Device Manager** (2000/XP/x64): check boxes to turn single namespaces off, without editing the registry

## Quick start

The 3.6 binaries and setup files are in [releases/rdc-nvmewin-3.6](releases/rdc-nvmewin-3.6/). For the shipped 3.5, 3.4 and 3.3 binaries, see the [3.5](releases/rdc-nvmewin-3.5/), [3.4](releases/rdc-nvmewin-3.4/) and [3.3](releases/rdc-nvmewin-3.3/) archives. The release ships without a catalog (.cat).

| System | Files | How |
|---|---|---|
| Windows 95 / 98 / Me | `releases\rdc-nvmewin-3.6\WIN9X` | [Installing on Windows 95 / 98 / Me](#windows-95--98--me) |
| Windows NT 3.1 – 4.0 | `releases\rdc-nvmewin-3.6\NT\floppy` | [Installing on Windows NT](#windows-nt-31--350--351--nt-40) |
| Windows 2000 / XP / 2003, installed | `releases\rdc-nvmewin-3.6\2KXP` (Have Disk) | [GUI-mode setup](#gui-mode-setup-windows-2000xpxp-x64server-2003) |
| Windows 2000 / XP / 2003, new installation | `releases\rdc-nvmewin-3.6\2KXP\floppy_i386` or `floppy_amd64` (F6) | [Text-mode (F6) setup](#text-mode-f6-setup--windows-2000xpxp-x64server-2003) |
| Windows Vista / 7 | `releases\rdc-nvmewin-3.6\VISTA7` (Have Disk) | [Windows Vista / 7 and later](#windows-vista--7-and-later) |

## Contents

- [Overview](#overview) · [Features](#features) · [Architecture](#architecture) · [Feature matrix by target](#feature-matrix-by-target) · [Known Limitations](#known-limitations)
- [Building from source](#building-from-source) · [Installation](#installation) · [Configuration](#configuration) · [Debugging](#debugging) · [Technical Notes](#technical-notes)
- [Performance](#performance) · [Version history](#version-history) · [Related drivers](#related-drivers) · [License](#license)

## Overview

The driver is a SCSI miniport built on the classic `ScsiPort` framework (`SCSIPORT.PDR` on Windows 9x/Me, `scsiport.sys` on the NT family). It drives the NVMe controller directly — an admin queue and up to four I/O queue pairs, PRP lists for scatter/gather — and translates the SCSI requests of the Windows storage stack into NVMe commands, so an NVMe SSD looks like an ordinary SCSI disk to the class drivers and file systems of these systems.

### Why?

It seemed like a good idea at first.

## Features

- **NVMe**
  - NVMe 1.0 and later; one admin queue and up to four I/O queue pairs (multi-queue: each command goes to the queue with the fewest outstanding; `QUEUES=n`), PRP lists from a pool of 32 pages
  - Up to 2 MiB per NVMe command, subject to the controller's MDTS. On Windows 98 SE and Me the miniport normally accepts up to 2 MiB per request and splits larger-than-MDTS transfers internally.
  - **Namespaces**: up to 32 active namespaces (Identify CNS 02h on NVMe 1.1+ controllers, otherwise NSID 1..NN), with 512, 1024, 2048 and 4096-byte LBA formats; namespace n is LUN n % 8 of target n / 8, so the first eight keep target 0, LUNs 0–7 (NT 3.1–4.0 and Windows 9x scan LUNs 0–7 only)
  - `OFF=` leaves single namespaces out (by NSID), optionally on one controller only
  - Volatile write cache control (Set/Get Features 06h), FUA, flush
  - Dataset Management (deallocate) for UNMAP and TRIM mode, NVMe Verify for VERIFY
  - Power states: power state 0 while running; START STOP UNIT and the POWER_DOWN IOCTL move the controller to its deepest non-operational state or shut it down; autonomous power state transitions (APST) on by default where the controller has them (`APST=0` off), turned off and power state 0 before a shutdown notification
  - **Host Memory Buffer** for DRAM-less SSDs (NT 3.1 to XP x64): the size the controller prefers, up to 64 MB and 1/16 of the RAM, taken from the system's contiguous memory at start and given again after every reset (`HMB=0` off, `HMB=n` at most n MB); see [Host Memory Buffer](#host-memory-buffer)
  - Controller reset and recovery: rechecks the mounted drive's identity and can replay eligible I/O after a brief dropout. A ScsiPort bus reset cancels replay and returns outstanding requests.
  - A controller without namespaces (or whose namespaces are all unusable) presents no LUN; a namespace with no capacity answers NOT READY

- **SCSI translation**
  - INQUIRY with VPD pages `00h`, `80h` (serial number), `B0h` (block and unmap limits), `B1h` (non-rotating, form factor) and `B2h` (logical block provisioning)
  - READ/WRITE(6/10/12/16), VERIFY(6/10/12/16), SYNCHRONIZE CACHE(10/16), READ CAPACITY(10/16) with LBPME (READ CAPACITY(10) of a namespace of 2 TB or more: see [Namespaces of 2 TB and more](#namespaces-of-2-tb-and-more)), UNMAP, START STOP UNIT, REPORT LUNS, REQUEST SENSE, MODE SENSE/SELECT(6/10) caching page (WCE, DPOFUA)
  - LOG SENSE pages `00h`, `0Dh` (temperature), `11h` (solid state media: percentage used) and `2Fh` (informational exceptions: ASC 5Dh on a critical warning)
  - SMART through the "SCSIDISK" `IOCTL_SCSI_MINIPORT` (as `atapi.sys`), ATA PASS-THROUGH(12/16) for IDENTIFY and SMART
  - NVMe status codes translated to sense data (NVM Express SCSI Translation Reference); sense data kept for REQUEST SENSE when ScsiPort turns auto-sense off
  - Tagged command queuing, ordered tags with an automatic flush
  - **TRIM mode** for Windows versions that send no TRIM: with `tools\trimnt.exe` the free space of a volume is deallocated; see [TRIM mode and trimnt](#trim-mode-and-trimnt)

- **Interrupt or Fast Polling**
  - Interrupt (INTx) mode where the HAL routes PCI interrupts (NT 3.50 to XP x64); on NT 3.50–4.0 a line the HAL cannot translate (MPS HAL without an MP table entry) gives Fast Polling instead of a failed adapter
  - **Fast Polling**: completions polled in `HwStartIo`, no interrupt needed — the default on NT 3.1 and Windows 9x, with `IRQ=0`, and in the crash dump / hibernation stack
  - A 100 ms watchdog completes what a lost interrupt left behind and switches to Fast Polling for good after five such cases

- **Power management**
  - System shutdown: flush and shutdown notification (CC.SHN), so the SSD saves its tables before the power goes
  - Windows 2000/XP: `ScsiStopAdapter` (shutdown notification, controller disabled) and `ScsiRestartAdapter` (set up again) for standby and hibernation; the dump stack instance writes the hibernation file with Fast Polling
  - NT 3.1–4.0 and 9x: `HwAdapterState` and the POWER_DOWN / POWER_UP IOCTLs for an ACPI or APM driver

- **NVMe controllers outside the PCI hierarchy**; see [Intel VMD and RST remapping](#intel-vmd-and-rst-remapping)
  - **Intel VMD** (RST "VMD controller", 11th generation Core and later, Xeon Scalable; device IDs after Linux `drivers/pci/controller/vmd.c`): the controllers in the VMD's own PCI domain, behind its root ports; the domain is taken as the firmware set it up, or laid out by the driver. Every target; on 2000/XP/x64 and 9x the first NVMe controller of each VMD
  - **Intel RST NVMe remapping** (6th to 10th generation Core in RAID mode): the up to three NVMe controllers inside the AHCI function's BAR, on NT 3.1–4.0 next to AHCINT on the same function
  - Both run in Fast Polling: the VMD routes only MSI/MSI-X, a remapped controller shares the AHCI interrupt

- **Multi-target support from one source tree**
  - Windows 95 / 98 / Me (x86) — `SCSIPORT.PDR` miniport (`NVMEWIN.MPD`)
  - Windows NT 3.1 / 3.50 / 3.51 / NT 4.0 (x86) — `nvmewin.sys` (one binary for all four)
  - Windows 2000 / XP / Server 2003 (x86, Alpha) and Windows XP x64 / Server 2003 x64 (amd64) — `nvmewin.sys`

## Architecture

```
          Windows 9x/Me                         Windows NT/2000/XP

        Application Layer                       Application Layer
               ↓                                       ↓
     IOS (I/O Supervisor) layers                SCSI Class Driver
               ↓                                       ↓
          SCSIPORT.PDR                            ScsiPort.sys
               ↓                                       ↓
          NVMEWIN.MPD                            nvmewin.sys
      (SCSI miniport driver)                 (SCSI miniport driver)
               ↓                                       ↓
               └──── NVMe controller (PCI, 01-08-02) ──┘
                                    ↓
                              NVMe namespaces
```

### Key Components

| File | Purpose |
|---|---|
| `src\nvmemain.c` | `DriverEntry`, `HwFindAdapter` (PnP resources, own PCI scan on NT 3.1, 9x claim table), `HwInitialize`, `HwStartIo`, `HwInterrupt`, the watchdog, `HwResetBus`, `HwAdapterControl` / `HwAdapterState`, the 9x VMM mapping |
| `src\nvmecmd.c` | Controller bring-up and shutdown, admin commands (Identify, features, log pages, APST), I/O submission, PRP lists, power states, recovery |
| `src\nvmecpl.c` | Completion queue processing |
| `src\nvmesatl.c` | SCSI translation, sense data, MODE/LOG SENSE, UNMAP, VERIFY, SMART and the IOCTLs |
| `src\nvmeutil.c`, `src\nvmeutil.h` | Helpers: PCI access, argument parsing, SMART/log page translation, signatures |
| `src\nvmepdo.c` | 2000/XP/x64 only: `IRP_MJ_DEVICE_CONTROL` front end that passes the SMART requests of `disk.sys` and `IOCTL_ATA_PASS_THROUGH` / `IOCTL_IDE_PASS_THROUGH` on a disk on to the miniport (see [Windows 2000/XP/x64 specifics](#windows-2000xpx64-specifics)) |
| `src\msixcore.h`, `src\msiisa.h` | MSI-X/MSI setup and ISA IRQ selection and reservation (MPL-2.0) |
| `src\irqcapt.h`, `src\irqcaptinfo.h`, `src\irqcaptres.h` | Capture the start interrupt and replace its resource descriptors for the ISA route |
| `tests\msi` | Host tests for MSI-X/MSI and the ISA IRQ route |
| `src\nvmewin.h`, `src\nvme.h`, `src\scsiext.h` | Driver structures and limits, NVMe definitions, SCSI additions |
| `src\nvmewin.rc` | Version resource (`nvmewin.sys` / `NVMEWIN.MPD`) |
| `src\msixcore.h`, `src\irqcapt.h`, `src\pcidesc.h` | MSI-X / MSI (from msi4nt, MPL-2.0), the interrupt of each start (2000 and later), PCI bus entries for loaders without NTDETECT |
| `src\nvmebar.h`, `src\nvmecm9x.h`, `src\vmmreg.h` | Windows 9x: BAR checks and sizing, the BAR0 restore and its CONFIGMG check, PRP extent reuse, interrupt checks; registry access through the VMM |
| `src\nvmesplit9x.h`, `src\nvmediag9x.h`, `src\nvmevsd9x.h`, `src\nvmeinfo.h` | Windows 9x: request splitting and the diagnostics snapshot |
| `src\2KXP`, `src\NT`, `src\9X` | Build files per target |
| `src\9X\vsd`, `tests\vsd` | `NVMEWVSD.VXD`, the IOS layer for large requests on 98 SE / Me / 95, its build and checks, and the host test of its list code (BSD-3-Clause like the rest, from xHCI98; see [Large requests on Windows 98 SE, Me and 95](#large-requests-on-windows-98-se-me-and-95)) |
| `src\nvmever.h` | The version number (version resource and the stamp of `NVMEWVSD.VXD`) |
| `tools\portpage.c`, `tools\mkpp.sh` | The Device Manager page `nvmewpp.dll` for 2000/XP/x64 (see [Device Manager page](#device-manager-page)); the same source builds the page of AHCINT, IDENT, MMCSDNT and the RDC NVMe driver for Windows |
| `releases\` | Original 3.3 release, the 3.4 and 3.5 releases and the 3.6 release media |
| `tools\trimnt.c` | TRIM of a volume's free space (all four sibling drivers) |
| `tools\portdiag9x.h` | The port program's Windows 9x diagnostics routes (ASPI and `NVMEWVSD.VXD`) |
| `tools\rdbench.c`, `tools\mkbench.sh` | `rdbench.exe`, whole-disk throughput with up to 64 requests in flight |
| `tests\` | Host tests (`vsd`, `bar9x`, `diag9x`, `hotplug\bench`), the hot-plug guest rig and the QEMU test hooks |

## Feature matrix by target

| | 95/98/Me (x86) | NT 3.1/3.50/3.51/4.0 (x86) | 2000/XP/2003 (x86, Alpha) and XP x64/2003 x64 (amd64) |
|---|---|---|---|
| Build folder (sources are shared in `src\`) | `src\9X` | `src\NT` | `src\2KXP` |
| Target define | `NVMEWIN_W9X`, `_WIN32_WINNT=0x400` | `_WIN32_WINNT=0x400` (NT 3.1 support built in) | `_WIN32_WINNT=0x500` |
| Driver binary | `NVMEWIN.MPD` | `nvmewin.sys` | `nvmewin.sys` |
| I/O model | Interrupt on the device node's line; Fast Polling with `IRQ=0` | Interrupt on NT 3.50–4.0; NT 3.1 Fast Polling unless `IRQ=1`; Fast Polling with `IRQ=0` | Interrupt on the PnP-assigned line; Fast Polling in the dump stack and with `IRQ=0` |
| Requests in flight per namespace | One | Many (tagged queuing) | Many (tagged queuing) |
| Controller discovery | Bus:slot from `SCSIPORT.PDR`, then a bus scan (claim table for several controllers) | ScsiPort (NT 3.50+), own scan through ports `CF8h`/`CFCh` on NT 3.1 | PnP resources |
| Register mapping | VMM `_MapPhysToLinear` | `ScsiPortGetDeviceBase` | `ScsiPortGetDeviceBase` |
| DMA memory | Page by page (each page its own physical address) | One block; EISA bus on NT 3.1 so it is not limited to 16 MB | One block |
| Memory above 4 GB | Not used by 9x | Not used by NT 3.1–4.0 | 64-bit PRP addresses |
| Power management | `HwAdapterState`; power IOCTL | Shutdown notification; power IOCTL | `HwAdapterControl` stop/restart, hibernation, crash dump; power IOCTL |
| UNMAP, TRIM mode, LOG SENSE, SMART | Yes | Yes | Yes |
| Debug output (`NVMEWIN_DBG` builds) | `ScsiDebugPrint` | `ScsiDebugPrint` | `ScsiDebugPrint` |

## Known Limitations

- Windows Vista and later: The earlier boot, data, hibernation and crash-dump results are in the historical 3.3 section of TESTS.TXT. The Windows 10 x64 run in that section ended before driver testing was complete. In the 3.6 section of TESTS.TXT, the Thunderbolt 3 install and data tests passed on Windows 7 SP1 x86 (L2) and Windows Vista SP2 x86 (L7). The held-write, removal and replacement test also passed on Windows 7 SP1 x86 (G5). All three used the 3.6 x86 `nvmewin.sys`. On Vista and later x64, the test-signed driver requires the bundled certificate and Test Mode. See [TESTS.TXT](TESTS.TXT).
- Intel VMD on Windows Vista and later: the adapter shares a level-triggered interrupt line already in use (the ACPI SCI, else a PCI line 16–23) instead of a line of its own; its interrupt routine returns at once there, and the controller runs in Fast Polling. With no such line the VMD is not started (Code 10)
- Multi-queue without MSI-X: ScsiPort connects one interrupt, so every I/O completion queue uses interrupt vector 0 and `HwInterrupt` processes all of them; ScsiPort calls the miniport on one processor at a time, so the queues spread the commands over the controller (more outstanding, up to 252 instead of 63) rather than over processors
- Intel VMD on 2000/XP/x64 and 9x: the VMD is one PnP device, and the driver takes the first NVMe controller behind it; NT 3.1–4.0 take all of them. A SATA controller behind the VMD is reached on NT 3.1–4.0 only (by AHCINT). Controllers behind a VMD and remapped ones run in Fast Polling
- Intel RST remapped NVMe: NT 3.1–4.0 only (there AHCINT keeps the SATA ports of the same function); on 2000/XP/x64 and 9x the AHCI function belongs to AHCINT, so switch the firmware from RAID to AHCI mode there
- ScsiPort connects one interrupt per adapter. On the NT family the driver uses MSI-X or MSI where available; see [MSI-X and MSI](#msi-x-and-msi). Windows 9x/Me: no MSI/MSI-X; the interrupt path uses legacy INTx (a controller that only does MSI runs with Fast Polling once the watchdog notices)
- The ISA route is on by default on Windows 2000, XP and Server 2003 for a shareable PCI line. On Windows 2000 it was read on an ACPI multiprocessor APIC base; the Windows 2000 ACPI uniprocessor base never booted with the NVMe attached in the rig, so it gave no reading (see TESTS.TXT).
- The default ISA checks (arbiter, `BootConfig`, `BasicConfigVector`, `AllocConfig`, ELCR, PIRQ, MADT, SCI and a 500 ms listen) protect PnP and ACPI devices. They can miss a non-PnP legacy ISA card if it stays quiet during the listen and its driver reports the IRQ only after this driver's boot-start `START`. Use `MSIIRQ=<irqs>` to select IRQs you know are free, or `MSIISA=0` to skip the ISA route.
- ISA claims use one driver-scope resource list for all slots. Claiming or withdrawing one adapter's IRQ re-reports every other adapter's claimed IRQ. The guest tests covered one NVMe adapter. Operation with several adapters is untested in guests.
- On `IRP_MN_SURPRISE_REMOVAL` the driver withdraws the ISA claim while ScsiPort's interrupt object remains connected until `IRP_MN_REMOVE_DEVICE`. A device started in that window could be assigned the IRQ and then fail to connect to it exclusively.
- Windows 9x BAR0 restore: host-tested only (`tests/bar9x`); no guest has exercised it. Windows 98 SE placed BAR0 where the registers answer in every rig run, so the driver adopted the new address (reason 1).
- Windows 95 OSR2 in the rig (QEMU): any NVMe miniport, including 3.5 by ages2001, ends in a blue screen (exception 0E in a VxD) while the Update Device Driver wizard copies the driver; a bare OSR2 with the controller and no driver is stable. This is a rig finding, not a verified driver fault. On Windows 95 RTM and Windows 98 first edition the update wizard ran and bound `NVMEWIN.MPD`, but the miniport did not start in the rig.
- At most 32 (or 16 in the fallback) large transfers in flight at once, limited by the PRP list page pool
- Namespace administration only through the `NvmeMini` pass-through and `nvmecfg /ns` (no Device Manager page for it); the destructive commands need `ADMIN=1`
- Namespaces with metadata inside each block (extended LBA) or with more than 16 bytes of separate metadata per block are skipped; metadata is not passed to or from Windows (zeros on write)
- Host Memory Buffer not on Windows 9x (the VMM's contiguous memory is not taken by the 9x build); on NT 3.1–4.0, which cannot tell the RAM size, at most 16 MB and only on a large system; the historical 3.2 tests used a QEMU controller patched to request HMB
- Windows 9x: `SCSIPORT.PDR` sends one request per device at a time
- Windows 9x, interrupt mode: an idle adapter runs no timer, so the drive can idle with no traffic; a controller failure or surprise removal while idle is noticed at the next disk access, not within 100 ms
- Windows 9x and BIOS-served disks: an NVMe disk the BIOS also serves through INT 13h (an NVMe option ROM, SeaBIOS) runs only through the 9x miniport when Windows can match it to that BIOS drive. Windows 95 reads the MBR of each BIOS drive through INT 13h at startup, before any protected-mode driver loads, and hands the drive to the protected-mode driver whose disk has the same MBR. If that BIOS read fails, the disk also appears as an MS-DOS compatibility-mode drive (as with AHCINT and MMCSDNT), which Windows serves through the BIOS. SeaBIOS 1.16.3 (QEMU 8.2) fails it: its NVMe code refuses the buffer Windows reads into, which is not dword-aligned ("internal error detected at nvme_io_xfer" in its debug log). Since 3.3 that drive works as well: after its controller reset the miniport sets the BIOS's queue up again where the BIOS left it (see [Version history](#version-history)), and its own queue is queue ID 2. It is the same disk under a second letter, though, and each letter has its own cache: do not write to the volume through both. Turning off the BIOS's NVMe boot support (or its option ROM) avoids the second drive; with SeaBIOS, a strict boot order that lists only the system disk (`-boot strict=on`, `bootindex`) does
- Windows before 7 sends no TRIM: deallocation happens through UNMAP pass-through or `trimnt` only
- The historical 3.2 APST tests used QEMU patched to report APST. `APST=0` turns it off
- Namespaces of 2 TB and more: Windows 9x, NT 3.1–4.0, 2000 and XP x86 address at most the first 2 TB; XP x64 and Server 2003 SP1 and later see the whole namespace. See [Namespaces of 2 TB and more](#namespaces-of-2-tb-and-more)
- QUERY_INFO reports the NSID, block size and size of the first eight namespaces only (the `NVMEWIN_INFO` layout is unchanged)
- Tested primarily in virtual machines (QEMU); nvme2k was also tested on Windows 2000 RC2 on Alpha. Reports from real hardware are welcome

## Known issues

- **Fast Polling fallback on some Thunderbolt / USB4 setups (Windows 98 SE and Me):** on a maintainer's ThinkPad P14s Gen 1 with an NVMe drive in a Thunderbolt 3 / USB4 enclosure, 3.5 starts the drive hot-plugged and attached at power-on (real hardware), but the controller can end up in Fast Polling even though an IRQ is assigned: the miniport sets PCI INTx-disable at start, and its clear of that bit through `ScsiPortSetBusDataByOffset` did not stick (the Command register read `0406`). The enclosure's LED then blinks constantly while idle, and the speed is lower (400 to 700 MB/s against about 1000 MB/s for Stor98 on the same drive). Reported on 3.5; 3.6 has the same interrupt start-up and has not been run on that machine.

## Building from source

The 3.6 binaries are in `releases/rdc-nvmewin-3.6`. When building from source, use the output paths in the [3.6 release file list](releases/rdc-nvmewin-3.6/README.txt).

<details>
<summary>Release 3.6 file sizes and SHA-256 hashes</summary>

| Path | Bytes | SHA-256 |
|---|---:|---|
| `2KXP/amd64/nvmewin.sys` | 98096 | `e4c3983f0d0cd4b458f9fac33be9a131f2a73b40c8b1803d55240211f9d14552` |
| `2KXP/amd64/nvmewpp.dll` | 30490 | `02138c15f6e37f6df725e40675c71428ac9c96f73a02a5fecd658a913750aa0d` |
| `2KXP/amd64/rdbench.exe` | 46592 | `7d6412e476044c6a303632103287395ffabd5949c04496f931ba4480ecf58672` |
| `2KXP/floppy_amd64/disk1` | 0 | `e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855` |
| `2KXP/floppy_amd64/nvmewin.inf` | 6453 | `4032b750af5df95c2cf289e9e14ffbadd73f68591212253f41cffb178d3715ff` |
| `2KXP/floppy_amd64/nvmewin.sys` | 98096 | `e4c3983f0d0cd4b458f9fac33be9a131f2a73b40c8b1803d55240211f9d14552` |
| `2KXP/floppy_amd64/nvmewpp.dll` | 30490 | `02138c15f6e37f6df725e40675c71428ac9c96f73a02a5fecd658a913750aa0d` |
| `2KXP/floppy_amd64/txtsetup.oem` | 2681 | `563afa741c8903bbffd25f9820045596bc093c2bf5f0abf6a41323d442d1ecf6` |
| `2KXP/floppy_i386/disk1` | 0 | `e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855` |
| `2KXP/floppy_i386/nvmewin.inf` | 6453 | `4032b750af5df95c2cf289e9e14ffbadd73f68591212253f41cffb178d3715ff` |
| `2KXP/floppy_i386/nvmewin.sys` | 76288 | `0b6729e4afa57e01922a2f27e7b222bfea506301bd424b061e045eed45c017e7` |
| `2KXP/floppy_i386/nvmewpp.dll` | 30450 | `f72415aa6c97182cd556ad78227e103e2f01d82afb347c42aa8a6ff055430f45` |
| `2KXP/floppy_i386/txtsetup.oem` | 2681 | `563afa741c8903bbffd25f9820045596bc093c2bf5f0abf6a41323d442d1ecf6` |
| `2KXP/i386/nvmewin.sys` | 76288 | `0b6729e4afa57e01922a2f27e7b222bfea506301bd424b061e045eed45c017e7` |
| `2KXP/i386/nvmewpp.dll` | 30450 | `f72415aa6c97182cd556ad78227e103e2f01d82afb347c42aa8a6ff055430f45` |
| `2KXP/nvmewin.inf` | 6609 | `db1763828d0e7d99de15a27a482d2ff7970223993b836d6d093b490ab22f5c5e` |
| `2KXP/nvmewin.sys` | 76288 | `0b6729e4afa57e01922a2f27e7b222bfea506301bd424b061e045eed45c017e7` |
| `2KXP/nvmewpp.dll` | 30450 | `f72415aa6c97182cd556ad78227e103e2f01d82afb347c42aa8a6ff055430f45` |
| `2KXP/rdbench.exe` | 50688 | `c9973eb9106dc5f46962665e454f97f7593607603fbed2a13cf4db4f5ad49afe` |
| `2KXP/rdc-nvmewin-sha1-test-20000101-to-20391231.cer` | 918 | `d097c7f5897696d001d37e2a3c30d6b154746fc7f701faa0934b9b7e37e62ffb` |
| `NT/floppy/disk1` | 31 | `7ae2cfae970bba724268e17bef18b98130ded705112b5689b66f761b0dc57323` |
| `NT/floppy/nvmewin.sys` | 62464 | `d3abdd68a972df3fd5a398d6d7c21e1d3c945b971de6d1127e0e0edb8098754a` |
| `NT/floppy/oemsetup.inf` | 20150 | `9743c10a1578857c60babaf369d0be8ff237fc0b399ec516e8980e980be493b4` |
| `NT/floppy/txtsetup.oem` | 3897 | `929809d06f706d2217bbf473835fba2a52c2f9680c6f60bd0e2c947f6fe37380` |
| `NT/nvmecfg.exe` | 48986 | `eec75ee2668c56eb37aaa40316e96e32b88b2d8cc369d22ef9a9295cc3ed9e53` |
| `NT/nvmewin.sys` | 62464 | `d3abdd68a972df3fd5a398d6d7c21e1d3c945b971de6d1127e0e0edb8098754a` |
| `NT/oemsetup.inf` | 20150 | `9743c10a1578857c60babaf369d0be8ff237fc0b399ec516e8980e980be493b4` |
| `NT/rdbench.exe` | 50688 | `c9973eb9106dc5f46962665e454f97f7593607603fbed2a13cf4db4f5ad49afe` |
| `VISTA7/amd64/nvmewin.sys` | 98096 | `e4c3983f0d0cd4b458f9fac33be9a131f2a73b40c8b1803d55240211f9d14552` |
| `VISTA7/amd64/nvmewpp.dll` | 30490 | `02138c15f6e37f6df725e40675c71428ac9c96f73a02a5fecd658a913750aa0d` |
| `VISTA7/amd64/rdbench.exe` | 46592 | `7d6412e476044c6a303632103287395ffabd5949c04496f931ba4480ecf58672` |
| `VISTA7/i386/nvmewin.sys` | 76288 | `0b6729e4afa57e01922a2f27e7b222bfea506301bd424b061e045eed45c017e7` |
| `VISTA7/i386/nvmewpp.dll` | 30450 | `f72415aa6c97182cd556ad78227e103e2f01d82afb347c42aa8a6ff055430f45` |
| `VISTA7/nvmewin.inf` | 6609 | `db1763828d0e7d99de15a27a482d2ff7970223993b836d6d093b490ab22f5c5e` |
| `VISTA7/nvmewin.sys` | 76288 | `0b6729e4afa57e01922a2f27e7b222bfea506301bd424b061e045eed45c017e7` |
| `VISTA7/nvmewpp.dll` | 30450 | `f72415aa6c97182cd556ad78227e103e2f01d82afb347c42aa8a6ff055430f45` |
| `VISTA7/rdbench.exe` | 50688 | `c9973eb9106dc5f46962665e454f97f7593607603fbed2a13cf4db4f5ad49afe` |
| `VISTA7/rdc-nvmewin-sha1-test-20000101-to-20391231.cer` | 918 | `d097c7f5897696d001d37e2a3c30d6b154746fc7f701faa0934b9b7e37e62ffb` |
| `WIN9X/nvmecfg.exe` | 48986 | `eec75ee2668c56eb37aaa40316e96e32b88b2d8cc369d22ef9a9295cc3ed9e53` |
| `WIN9X/nvmewin.inf` | 2011 | `3743fa26bf35b02acd1510610a920deac519378909dc0b5547452fe4948ad2c3` |
| `WIN9X/NVMEWIN.MPD` | 109056 | `0508f8e84b2a3c2d9a82316ea84922ca2d10f99c0547d47eb7ee05633ccdd1c4` |
| `WIN9X/NVMEWVSD.VXD` | 13463 | `ba3add53ea166b1ffc864a90309651f27d7179bb08d007eeb3f38ab8a0760840` |
</details>

### Requirements

| Target | Tools |
|---|---|
| Windows 95 / 98 / Me | Windows 95 or 98 DDK (`MASTER.MK`, `BLOCK\LIB\scsiport.lib`), Visual C++ 2.0 or later 32-bit compiler, MASM 6.11, a Windows 9x build machine (`COMMAND.COM` batch) |
| `NVMEWVSD.VXD` (98 SE / Me / 95) | Open Watcom 2, the Windows 98 SE DDK (its `LINK.EXE` 5.12 and block-device headers, held to their SHA-256), Python 3 and PowerShell, on a Windows host (`cmd`) |
| Windows NT 3.1 / 3.50 / 3.51 / 4.0 | Windows NT 4.0 DDK, Visual C++ 4.x |
| Windows 2000 / XP / Server 2003 (x86, Alpha) | Windows 2000 DDK (5.00.2195.1; RC1 for Alpha), Visual C++ 6.0 |
| Windows XP x64 / Server 2003 x64 | Windows Server 2003 SP1 DDK (3790.1830) or WDK 6001.18002 / 7600.16385.1 |
| Release 3.6 files | WDK 7.1 (7600.16385.1) for every miniport: `src\2KXP` in the WXP x86 and WNET x64 free build environments, `src\NT` with the NT 4.0 DDK import libraries, `src\9X` through the Windows 95 DDK's `MASTER.MK`; Open Watcom 2 and the Windows 98 SE DDK for `NVMEWVSD.VXD`; MinGW-w64 GCC 13 for `nvmewpp.dll`, `nvmecfg.exe` and `rdbench.exe` |
| Any (cross build, no Microsoft tools) | MinGW-w64 (i686) and Python 3 with `pefile`: `tools\mingw\mkdrv.sh <nt\|9x\|2k>` (Debian / Ubuntu / WSL: `sudo apt install gcc-mingw-w64 python3-pefile`), see [With MinGW-w64](#with-mingw-w64-cross-build) |

### Build Instructions

#### For Windows 95 / 98 / Me

Copy the repository's `src` folder to the build machine, edit the paths at the top of `src\9X\build.bat` (`MASM_ROOT`, `C32_ROOT`, `DDKROOT`, and `NVMEWIN_ROOT` = the copied `src` folder) and the library path in `nvmewin.lnk`, and run `build.bat` from a `COMMAND.COM` prompt. `set DEBUG=1` first gives a debug build. Output: `9X\NVMEWIN.MPD`; `nmake clean` removes the build output.

Before staging the miniport for release, run `nmake check-mpd` in `src\9X` on the Windows packaging host. The miniport requires a PE base relocation directory so IOS can load it away from its preferred base. Link it with `/FIXED:NO`.

#### NVMEWVSD.VXD (Windows 98 SE / Me / 95)

On a Windows host, not the 9x build machine (Open Watcom 2 and Python do not run there):

```cmd
set WATCOM=C:\WATCOM
set DDK98=C:\98DDK
src\9X\vsd\build.cmd            REM release image: src\9X\vsd\obj\NVMEWVSD.VXD
src\9X\vsd\build.cmd qemu       REM test image, lines on QEMU's debug console (port E9h)
tests\vsd\run.cmd               REM host test of the list and claim code
```

`DDK98` is the Windows 98 SE DDK, installed (`inc\win98`, `src\block\inc`, `bin\LINK.EXE`) or extracted from its cabinets; `stage-ddk.ps1` holds each file it takes to its SHA-256. The build runs the link checks of the layer's origin (no file-scope statics, `omfpub.py`, `omfcheck.py`, `callcheck.py`) and `check-vsd.ps1` (one DDB named `NVMEWVSD`, only the two VxD services of `vsd-services.allow`, the stamp `NVMEWVSD.VXD` and the version of `src\nvmever.h`, the claim string `nvmewin`, every LE fixup inside its object, no debug-port write in the release image); an image that fails any of them is not left in `obj\`.

#### For Windows NT 3.1 / 3.50 / 3.51 / NT 4.0

```cmd
cd C:\DDK\bin
setenv.bat C:\DDK free
cd <path-to-repo>\src\NT
build -cZ
```

The NT build runs on NT 3.1, 3.50, 3.51 and 4.0: it imports only ScsiPort functions NT 3.1 has and adapts at run time to NT 3.1's smaller `HW_INITIALIZATION_DATA` and `PORT_CONFIGURATION_INFORMATION`.

#### For Windows 2000 / XP / Server 2003 (x86, Alpha) and x64

```cmd
cd C:\NTDDK\bin
setenv.bat C:\NTDDK free          REM or 'checked' for a debug build
cd <path-to-repo>\src\2KXP
build -cZ
```

Output: `obj\i386\nvmewin.sys` (`obj\alpha\`, or the amd64 output directory of an x64 build environment). The x64 driver is built from the same folder in an amd64 ("WNET") build environment.

The 3.6 drivers for 2000/XP/2003 were built this way with WDK 7.1: `setenv.bat <WDK> fre x86 WXP` (output `objfre_wxp_x86\i386\nvmewin.sys`) and `setenv.bat <WDK> fre x64 WNET` (output `objfre_wnet_amd64\amd64\nvmewin.sys`), then `build -cZ` in `src\2KXP`. The x64 file leaves the build unsigned; its test signature (the RDC nvmewin certificate) is added afterwards by the holder of that key. The release README.txt gives each file's toolchain.

#### With MinGW-w64 (cross build)

`tools\mingw\mkdrv.sh <nt|9x|2k> OUT` builds the x86 drivers with MinGW-w64 (i686, GCC 13, binutils 2.41) the way 3.5 by ages2001 was built (3.6 is built with the WDK, see above): every `.c` file of `src\` (in the order `nvmemain`, `nvmecmd`, `nvmecpl`, `nvmesatl`, `nvmeutil`, `nvmevmd`, plus `nvmepdo` for 2000/XP) with `-O2 -ffreestanding -fno-builtin -mrtd` (stdcall, like the DDK's `/Gz`), `-march=i486` and `_WIN32_WINNT=0x400` for NT 3.1–4.0 and 9x (`-DNVMEWIN_W9X`), `-march=i586` and `0x500` for 2000/XP; `tools\mingw\inc\miniport.h` (and `tools\mingw\pdo\ntddk.h` for `nvmepdo.c`) in front of the MinGW DDK headers; `memset`, `memcpy` and `memcmp` from `tools\mingw\nvcrt.c` (stdcall, no C runtime); import libraries of `scsiport.sys`, `hal.dll` and `ntoskrnl.exe` made by `tools\mingw\mkimp.py`; `nvmewin.rc` with `windres`. The 9x build exports `DriverEntry` and passes `HwInitializationDataSize` 4Ch. The NT 3.1–4.0 and 9x builds keep no uninitialized section (`objcopy --rename-section .bss=.data,alloc,load,contents,data` on each object): NT 3.1's boot loader and the 9x loader do not clear it. From the 3.5 source of 2026-11-30 the script gives the first 3.5 NT file (with `NOBSS=1`) and the 9x file byte for byte, and the 2000/XP x86 file's code except the order of two stores in `memcpy`'s 8-byte loop. The x64 build (`ntoskrnl.exe` imports, test-signed) is not part of the script.

### Build Options

```c
#define NVMEWIN_DBG                    // debug output (ScsiDebugPrint)
// #define NVMEWIN_DBG_CMD             // extra verbose command logging
// #define NVMEWIN_DBG_EXTRA           // now that is just excessive
```

#### Device Manager page (2000/XP/x64)

`tools\mkpp.sh` builds `nvmewpp.dll` (and the pages of the sibling drivers) from `tools\portpage.c` with MinGW-w64, x86 into `pp\i386` and x64 into `pp\amd64`. The DLL uses no C runtime: it imports only `kernel32`, `user32`, `advapi32`, `setupapi` and `comctl32` functions that Windows 2000 has.

`tools\mkcfg.sh` builds the port programs (`ahcicfg.exe`, `identcfg.exe`, `nvmecfg.exe`, `mmccfg.exe`) from the same `tools\portpage.c` with `PP_EXE`: x86, no C runtime, only `kernel32`, `user32` and `advapi32` functions that Windows NT 3.1 and 95 have (see [Port program](#port-program-nt-3140-9xme)).

## Installation

### Upgrading

Use the 3.6 release media in `releases/rdc-nvmewin-3.6`. The settings (`DriverParameters` on the NT family, `AdapterSettings` on Windows 9x/Me) are kept.

#### From 3.4 or 3.5

3.4, 3.5 by ages2001 and the RDC 3.5 branch all install the NT driver as service `nvmewin`, file `nvmewin.sys`, as 3.6 does. Do not remove that service or that file: they are the driver being upgraded.

- **Windows 2000 / XP / 2003 / Vista / 7:** Device Manager → the controller → **Update Driver** → **Have Disk**, `releases\rdc-nvmewin-3.6\2KXP` (`VISTA7` on Vista and 7), then restart.
- **Windows NT 3.1–4.0:** copy `releases\rdc-nvmewin-3.6\NT\nvmewin.sys` over `%SystemRoot%\System32\drivers\nvmewin.sys` and restart.
- **Windows Vista and later x64:** the 3.6 x64 driver carries the RDC nvmewin test signature again. After 3.5 by ages2001, import `rdc-nvmewin-sha1-test-20000101-to-20391231.cer` before restarting (see [Windows Vista / 7 and later](#windows-vista--7-and-later)).
- **Windows 9x/Me:** **Update Driver** with `releases\rdc-nvmewin-3.6\WIN9X\nvmewin.inf`. 3.4 and the RDC 3.5 branch named the miniport `NVMEW9X.MPD`; 3.6, like 3.5 by ages2001, names it `NVMEWIN.MPD`, and its `NVMEWVSD.VXD` (the same file name in every release) claims only the port `nvmewin`. After the update, check that `NVMEWIN.MPD` and the 3.6 `NVMEWVSD.VXD` are in `WINDOWS\SYSTEM\IOSUBSYS`, then delete `NVMEW9X.MPD` from that folder before restarting. Keep the miniport and `NVMEWVSD.VXD` of one release together: a VSD that claims the other name leaves the disk alone, and large requests are cut into 63 KiB pieces again without any message. From 3.5 by ages2001 the file names stay the same and the update replaces both files; the BAR0 addresses it recorded under `HKLM\Software\RDC\NVMEWIN` are kept.

#### From NVMENT (3.3 and earlier)

The new NT service, `nvmewin`, installs alongside the old `NVMENT` service. On a system that boots from NVMe, install RDC NVMe driver for Windows first. Copy any custom settings from the old service's `Parameters` key to `HKLM\SYSTEM\CurrentControlSet\Services\nvmewin\Parameters` before rebooting. Reboot and verify that the boot controller uses `nvmewin`. Then remove the old `NVMENT` service key at `HKLM\SYSTEM\CurrentControlSet\Services\NVMENT`, `%SystemRoot%\System32\drivers\nvment.sys`, and `%SystemRoot%\System32\nvmentpp.dll` if present. Leave `nvmewin` and `nvmewin.sys` in place: they are the new driver. On NT 3.1–4.0, `oemsetup.inf` sets an old `NVMENT` or `nvme2k` service to `Start = 4` (disabled) when it installs `nvmewin`, so the two do not both start at boot; the old files stay. The setup files leave removal to you.

On Windows 9x/Me, finish installing the new driver and verify that `NVMEWIN.MPD` and `NVMEWVSD.VXD` are in `WINDOWS\SYSTEM\IOSUBSYS`. Then delete `NVMENT9X.MPD` and `NVMENTVS.VXD` from that folder before the first reboot so that IOS starts with just the new files. If Windows has either old file open, remove it in DOS mode after shutting down Windows, before starting Windows again.

### Installation Media

[The 3.3 archive](releases/rdc-nvmewin-3.3/) contains the original shipped installers and binaries.
The 3.6 directory contains the binaries, setup files and floppy tag files for this release. [See the 3.6 file list.](releases/rdc-nvmewin-3.6/README.txt)

The F6 disks carry a flat copy of `nvmewin.inf` (no `i386\`/`amd64\` subdirectories): text-mode setup copies the driver and the INF flat into `%SystemRoot%\OemDir`, and GUI-mode setup installs the controller again from there — with the subdirectories it would ask for the file ("Files Needed").

Every INF matches the NVMe class code `PCI\CC_010802`, so any NVMe controller is offered.

The 3.6 2000/XP and Vista/7 media also include `nvmewpp.dll`, the [Device Manager page](#device-manager-page): the x86 build in `2KXP\`, `i386\` and `floppy_i386\`, the x64 build in `amd64\` and `floppy_amd64\`. `nvmewin.inf` copies it into `System32` and registers it (`EnumPropPages32`); `txtsetup.oem` lists it as a `dll` so that it is on the F6 disk's way into `OemDir` as well. Without it the driver works as before, only the tab is missing.

### Installing

#### Windows 95 / 98 / Me

Windows 9x/Me setup itself runs through the BIOS (INT 13h), so there is no F6-style driver step — install the driver once Windows is up. Copy `releases\rdc-nvmewin-3.6\WIN9X\nvmewin.inf`, `NVMEWIN.MPD` and `NVMEWVSD.VXD` to a folder on the hard disk (for example `C:\NVMEWIN`), then:

1. Let the **New Hardware Found** wizard pick up the controller, or open **Device Manager**, where it is listed as an unknown **PCI Mass Storage Controller** (or under **Other devices**).
2. Choose **Driver from disk** (wizard) or **Properties → Driver → Update Driver** (Windows 98/Me; Windows 95: **Change Driver → Have Disk**) and point it at the folder.
3. Select **NVMe Storage Controller (RDC)** and reboot. `NVMEWIN.MPD` and `NVMEWVSD.VXD` are copied to `WINDOWS\SYSTEM\IOSUBSYS`; IOS loads the layer from there at every start (see [Large requests on Windows 98 SE, Me and 95](#large-requests-on-windows-98-se-me-and-95)).

If the protected-mode driver fails to load, Windows 9x falls back to MS-DOS compatibility mode for the affected disks (check **Device Manager → Performance** and `BOOTLOG.TXT`).

> **Windows 95 RTM:** the original `SCSIPORT.PDR` (4.00.952) works. The cross-compiled builds before this release showed a **yellow exclamation mark** ("Init Failure") there and with the AMDK6 update's `SCSIPORT.PDR` (4.00.1112) alike: both refuse a `HW_INITIALIZATION_DATA` larger than 4Ch bytes, and the MinGW headers made it 50h; the 9x build now passes 4Ch, as the DDK build always did.

#### GUI-mode setup (Windows 2000/XP/XP x64/Server 2003)

In Device Manager (or the Found New Hardware / Add Hardware wizard) choose **Have Disk**, point it at `releases\rdc-nvmewin-3.6\2KXP` and select **NVMe Storage Controller (RDC)** on both x86 and x64. The same INF serves x86 (`i386\nvmewin.sys`) and x64 (`amd64\nvmewin.sys`). It also supports a separately built Alpha driver. The driver installs as service `nvmewin`, group `SCSI Miniport`, boot start.

#### Text-mode (F6) setup — Windows 2000/XP/XP x64/Server 2003

Copy the contents of `releases\rdc-nvmewin-3.6\2KXP\floppy_i386\` (x86) or `releases\rdc-nvmewin-3.6\2KXP\floppy_amd64\` (x64) onto a floppy disk (or a virtual floppy image), press **F6** at the start of text-mode setup and select **NVMe Storage Controller (RDC)**. Setup then lists the namespaces as disks, partitions, formats and installs onto them; GUI-mode setup installs the controller again from the flat INF in `OemDir`.

Text-mode setup starts the driver with a bare service key — the `[Config]` values of `txtsetup.oem` only reach the installed system — and the XP x64 / Server 2003 x64 ScsiPort fails to start the controller without `Parameters\PnpInterface\5`. `DriverEntry` therefore creates that value itself when the `PnpInterface` key is missing.

##### Troubleshooting legacy BIOS boot on XP and XP x64

- **STOP 0x0000007B in text-mode Setup with an NVMe boot module enabled.** Check the BIOS hard-disk order (sometimes called BBS priorities) as well as the order used to boot the installer. A legacy NVMe boot module can change the BIOS disk numbers a USB or hard-disk installer uses. Try booting from a CD with the same SATA controller mode, or put the installer disk first and check any drive mapping in the USB boot menu. Run the same test with and without the NVMe F6 driver. Load the correct text-mode driver for the SATA controller in both tests if the source uses AHCI. With stock XP media and no NVMe F6 driver, Setup's disk list will omit the NVMe disk.
- **NTLDR reports a disk hardware configuration problem after the first restart.** For a `multi(0)disk(0)rdisk(N)partition(P)` entry, NTLDR reads the Windows partition through the BIOS's INT 13h services before the Windows storage driver starts. `rdisk(0)` is BIOS drive `0x80`, and `partition(1)` is the first partition. Check the hard-disk order with the installer media removed and verify both the default and operating system paths in `boot.ini` on the partition carrying NTLDR. A BIOS menu entry, including one labeled `PATA:`, can appear without working legacy INT 13h access to the NVMe disk. If the BIOS cannot read the NVMe disk, boot and run XP from a BIOS-accessible SATA disk and use NVMe for data.

For a report, include the driver version, whether F6 was used, the exact Setup source and boot method, the BIOS version and hard-disk order before and after reboot, and the contents of `boot.ini` if Setup wrote it. For a blue screen, include the stage and the full STOP line.

#### Windows Vista / 7 and later

Windows Vista SP2 x86 and Windows 7 SP1 x86 include ScsiPort. `releases\rdc-nvmewin-3.6\VISTA7` is a complete copy of the 2000/XP files without the F6 floppy folders. In the 3.6 section of TESTS.TXT, the Thunderbolt 3 install and data tests passed on Windows 7 SP1 x86 (L2) and Windows Vista SP2 x86 (L7). The held-write, removal and replacement test also passed on Windows 7 SP1 x86 (G5). All three used the 3.6 x86 `nvmewin.sys`. The historical 3.3 section also covers boot, hibernation and crash-dump testing. See [TESTS.TXT](TESTS.TXT).

- **x86:** Device Manager → the controller → **Update Driver Software** → **Browse my computer** → **Let me pick** → **Have Disk**, `releases\rdc-nvmewin-3.6\VISTA7\nvmewin.inf`, and confirm *Install this driver software anyway*. For a controller without a driver, `pnputil -i -a nvmewin.inf` from an administrator prompt installs it as well on Windows 7 (not on Vista, whose pnputil leaves such a device alone: use Device Manager there). Windows' own signed driver (stornvme (8.1 and later; Windows 7 with update KB2990941)) is preferred by Windows, so the driver has to be picked explicitly.
- **x64:** The 3.6 x64 driver is test-signed with the RDC nvmewin certificate, as in 3.4 (`rdc-nvmewin-sha1-test-20000101-to-20391231.cer` in `2KXP` and `VISTA7`; SHA-1, valid from 2000 to 2039, thumbprint `6E0E3CB4C9EF203CD0D3CB0A8A00AC4D83928F58`). 3.5 by ages2001 used another certificate; a system set up for that one needs this certificate as well. Windows XP x64 and Server 2003 x64 load the driver as before.
  Windows Vista and later x64 require Test Mode and the bundled certificate.
  Open an administrator Command Prompt in the release's `VISTA7` directory and run the following commands.

  ```cmd
  certutil -addstore Root rdc-nvmewin-sha1-test-20000101-to-20391231.cer
  certutil -addstore TrustedPublisher rdc-nvmewin-sha1-test-20000101-to-20391231.cer
  bcdedit /set testsigning on
  ```

  Restart Windows.

- Windows Vista and later take a disk offline whose MBR disk signature equals that of another disk (for example two copies of one image); `diskpart`'s `online disk` brings it back. That is not the driver.

#### Windows NT 3.1 / 3.50 / 3.51 / NT 4.0

- **Installed system**: NT 3.x: *Windows NT Setup* → *Options* → *Add/Remove SCSI Adapters* → *Add* → *Other (requires disk)*. NT 4.0: *Control Panel* → *SCSI Adapters* → *Drivers* → *Add* → *Have Disk*. Give `releases\rdc-nvmewin-3.6\NT\floppy`.
- **Text-mode setup** (system disk on NVMe): press **S** at the mass storage screen (F6 on NT 4.0) and give the driver disk `releases\rdc-nvmewin-3.6\NT\floppy`. Select **NVMe Storage Controller (RDC)**.

The miniport is installed as a boot driver (`Start = 0`). `oemsetup.inf` also sets the disk class driver (`scsidisk` on NT 3.x, `disk` on NT 4.0) to start at boot: a class driver that starts at boot while the miniport starts later does not claim the disks, and the NVMe disks would not show up at all.

NT 3.1 resolves the boot.ini `multi()` path by disk order. If the system disk is on another controller (IDE, AHCI), that controller's miniport has to load before the NVMe miniport, otherwise the NVMe disks come first and the boot stops with STOP 0x6B. `oemsetup.inf` therefore sets no `Tag`; `txtsetup.oem`, used for a system disk on NVMe, sets `Tag = 33`.

## Configuration

Registry values set at install time on the NT family (`nvmewin.inf`, `txtsetup.oem`, `oemsetup.inf`):

- **Type / Start / ErrorControl** – `1` (kernel driver) / `0` (boot start) / `1` (normal); **Group** – `SCSI Miniport`
- **Tag** – `33` when installed through `txtsetup.oem` (system disk on NVMe); none through `oemsetup.inf` (see above)
- **`Parameters\Device`** – `MaximumSGList` (255; 512 on NT 3.1–4.0) and `NumberOfRequests` (32)
- **2000/XP/x64 only** – `Parameters\PnpInterface\5 = 1` (PnP on the PCI bus); created by the driver when missing

On Windows 9x/Me, `nvmewin.inf` registers the controller with `DevLoader = *IOS` and `PortDriver = NVMEWIN.MPD` (plus `DontLoadIfConflict = Y`).

### Driver parameters

On the NT family the driver reads the ScsiPort argument string: the `REG_SZ` value `DriverParameters` (or `DriverParameter`) under `HKLM\SYSTEM\CurrentControlSet\Services\nvmewin\Parameters\Device` (create the keys if they are missing; reboot to apply). On Windows 95/98/Me `SCSIPORT.PDR` passes the string value `AdapterSettings` of the controller's driver key (`HKLM\System\CurrentControlSet\Services\Class\SCSIAdapter\000n`, the one whose `PortDriver` is `NVMEWIN.MPD`), for example `"AdapterSettings"="HOTPLUG=1"`.

| Value | Effect |
|---|---|
| `IRQ=0` | No interrupt: every command is Fast Polling (any version) |
| `SPLIT=0` | All supported Windows 9x versions, including Windows 95. Advertise the controller-limited transfer size and disable internal READ/WRITE splitting. Splitting is on by default. |
| `VMD=0` | No NVMe controllers behind an Intel VMD |
| `REMAP=0` | NT 3.1–4.0: no Intel RST remapped NVMe controllers |
| `IRQ=1` | NT 3.1 (no PCI slot information): connect the interrupt line from PCI configuration space. On 9x the interrupt is used by default since 3.2 |
| `APST=0` | Autonomous power state transitions off (on by default for controllers that report APSTA) |
| `HMB=0` / `HMB=n` | Host Memory Buffer off, or at most n MB (default: what the controller prefers, up to 64 MB and 1/16 of the RAM) |
| `OFF=list` | Namespaces the driver leaves out, by NSID, separated by commas: `OFF=3,4` hides namespaces 3 and 4 of every controller; a PCI location `bus.device.function:` in front (decimal, as Device Manager shows it) limits an item to one controller: `OFF=2.0.0:5`. At most 16 items. The remaining namespaces move up: the LUN numbering counts only the namespaces that are presented |
| `RC16=1` / `RC16=0` | READ CAPACITY(10) reports `FFFFFFFFh` for a namespace of 2 TB or more (`RC16=1`, for a class driver or filter that then reads READ CAPACITY(16)), or `FFFFFFFEh` (`RC16=0`); the default depends on the Windows version, see [Namespaces of 2 TB and more](#namespaces-of-2-tb-and-more) |
| `4K=1` | A namespace of 2 TB or more with 512-byte namespace blocks is shown with 4096-byte blocks (eight namespace blocks each), so the systems that address 32-bit block numbers (NT 3.1–4.0, 9x, 2000, XP x86) reach up to 16 TB of it instead of the first 2 TB. For data namespaces partitioned after the switch; see [Namespaces of 2 TB and more](#namespaces-of-2-tb-and-more) |
| `HOTPLUG=0` / `HOTPLUG=1` / `HOTPLUG=2` | Disable hold/replay and asynchronous events, add namespace polling, or add serialization and write-to-media I/O to namespace polling, respectively. See [Hot plug](#hot-plug). |
| `FUA=1` | Use Force Unit Access for ordinary writes on controllers with a volatile write cache. Preserves the selected queuing policy. |
| `QUEUES=n` | I/O queue pairs, 1–4 (default 4 on the NT family, 1 on 9x; 1 in the dump stack). The controller may grant fewer (Set Features Number of Queues) |
| `ADMIN=1` | Destructive and controller-wide admin commands through the `NvmeMini` pass-through: Format NVM, Sanitize, Namespace Management and Attachment, Firmware Download and Commit, Security Send/Receive, and Set Features beyond the harmless ones. Off by default; see [Administration](#administration) |
| `MSI=0` / `MSI=1` / `MSI=2` | `MSI=0` disables messages and keeps INTx. `MSI=1` tries MSI only. `MSI=2` turns off the ISA route (`ForceLine`) and treats the adapter's INTx line as private even when another PCI function shares it. By default the driver tries MSI-X, then MSI. See [MSI-X and MSI](#msi-x-and-msi). |
| `MSIISA=0` | Skip the ISA route. The own-line rules still apply, so a shareable line keeps INTx. Windows 2000, XP and Server 2003 try ISA by default for a shareable PCI line. |
| `MSIISA=1` | Require the ISA route on Windows 2000, XP and Server 2003. Messages use only the ISA route with this setting. If a claim fails, use INTx. |
| `MSIIRQ=a+b+...` | Try the listed decimal ISA IRQs in order, separated by `+`. Any IRQ outside 3–15, any of 8, 9 or 12–15, a duplicate, more than seven entries or a malformed item rejects the entire list and disables the ISA route. The driver keeps the original PCI line (INTx on a shareable line). For a valid override the picker skips the possible-configurations exclusion (`BasicConfigVector`) and still checks the other exclusions. |
| `MSINT6=1` | Opt in to MSI-X/MSI on Vista and 7 using the adapter's own interrupt vector. The own-line rule keeps a normal shareable PCI line on INTx with this option alone. Message delivery requires `MSI=2` or a device-exclusive line that passes the shared-line check. |

The PnP front end reads `MSIISA`, `MSIIRQ` and its `MSI=0`, `MSI=2` and `IRQ=0` checks only from `Parameters\Device`. If ScsiPort later passes `MSI=0` or `IRQ=0` for an adapter whose START used the ISA route, the adapter uses Fast Polling with INTx disabled.

Several values are separated by spaces. The crash dump / hibernation instance is recognized by the `DUMP=` string ScsiPort passes to it.

### Device Manager page

On Windows 2000, XP and Server 2003 (x86 and x64) the controller's properties in Device Manager have a **Namespaces** tab (`nvmewpp.dll`):

- The list shows the active namespaces of the controller by NSID (Identify CNS 02h through the `NvmeMini` pass-through; NSID 1 to NN on NVMe 1.0), each with its size and block size.
- Clearing a check box turns that namespace off: the page writes an `OFF=` item with the controller's PCI location (`bus.device.function:item`) into `DriverParameters`; checking it again removes the item. An `OFF=` item without a location (for every controller) that this controller should no longer follow is replaced by items for each of the other controllers using this driver, so they keep it. A namespace left out keeps its NSID; the presented ones move up, so the LUNs behind it change.
- The box under the list shows the whole `DriverParameters` string, for all controllers; it can be edited directly (other values, items the list does not show), and the check boxes follow it.
- **OK** or **Apply** stores the string. Device Manager then restarts the controller, which takes effect at once for a controller without the system disk, page file or hibernation file, or asks for a restart of the computer.
- Writing the value needs administrator rights (it is under `HKLM`).

### Port program (NT 3.1–4.0, 9x/Me)

NT 3.1–4.0 have no Device Manager, and the Device Manager of Windows 95/98/Me takes no such page. There `nvmecfg.exe` (in `releases\rdc-nvmewin-3.6\NT` and `releases\rdc-nvmewin-3.6\WIN9X`, built from the same `tools\portpage.c`) shows the same list in a window of its own; it also runs on 2000/XP:

- **Controller** lists the controllers using this driver. On NT 3.1–4.0 they are found through ScsiPort (`HKLM\HARDWARE\DEVICEMAP\Scsi`, `\\.\ScsiN:`), with the namespaces and their devices as the controller reports them and its PCI location from the GET_LOCATION IOCTL; the string is `DriverParameters`, as above. On 9x/Me they are the driver keys whose `PortDriver` is the miniport; each controller has its own `AdapterSettings` string, and the usual namespaces are listed without devices (other items can be typed into the box). On 9x the window also shows the miniport's own counters: it asks the miniport through the system ASPI provider (WNASPI32.DLL, when present) and otherwise through NVMEWVSD.VXD (`\\.\NVMEWVSD`); both are read-only. The list shows the per-command ceiling (`Max transfer`, which can be lower than the limit advertised to the system), the polling state, interrupts, the largest request and how many requests were up to 63 KiB, above 512 KiB or rejected. The VSD route returns the base counters only; the split counters need the ASPI route. If neither route answers, the line says why. `nvmecfg.exe /diag <file> [/trace]` writes the same lines to a file on 9x (exit 0 on a snapshot, 1 on failure; `/trace` also writes numbered steps to `<file>.trc`); it does nothing on NT.
- Select a line and press **Turn on / off** (or double-click it); `[X]` is on. The box below shows the whole string and can be edited directly.
- **Store** writes the string; it takes effect when Windows is started the next time. Writing needs administrator rights on NT.
- `nvmecfg.exe /t <n> <file> [items]` writes controller n's list to a file and, with items (`OFF=` bodies separated by commas, `-` for none), stores the string with exactly those turned off (for scripted tests).


### Build-time limits

```c
#define NVMEWIN_MAX_LUNS                 32      // namespaces per controller (target n / 8, LUN n % 8)
#define NVMEWIN_MAX_SG_PAGES             32      // PRP list page pool
#define NVMEWIN_MAX_CONTROLLERS          32
#define NVMEWIN_WATCHDOG_USEC            100000  // interrupt watchdog while commands are outstanding
#define NVMEWIN_MISSED_IRQ_LIMIT         5       // lost interrupts before Fast Polling
#define NVMEWIN_APST_MAX_LATENCY_US      100000  // APST: deepest state with an exit latency up to 100 ms
```

## Debugging

A debug build (`NVMEWIN_DBG`) writes its messages through `ScsiDebugPrint()`, prefixed `RDC NVMe driver for Windows:` — to the kernel debugger (WinDbg, i386kd) on the NT family and to the debug terminal on Windows 9x (`set DEBUG=1` builds). Useful kernel debugger commands:

```
!scsiport.miniport <DeviceExtension>
!devobj <DeviceObject>
```

## Technical Notes

**Windows 9x behind Thunderbolt / USB4.** SCSIPORT.PDR can supply a later PCI memory BAR as its first access range. The miniport checks the supplied PCI slot first, then searches all PCI buses for the NVMe function whose memory BAR matches that range. Without a match it declines the start, leaving other controllers available to the BIOS. The miniport maps the matched function's actual BAR0 and, when it needs to size BAR0, verifies that address decoding is off during the probe and that the BAR and command register are restored afterward. Starts with an unusable interrupt assignment or `IRQ=0` use Fast Polling with PCI INTx disabled and NVMe interrupts masked.

The Windows 9x path adapts Stor98 from xHCI98 3.6.0.0, commit `044021d0178de83f8c6b0818bc3aa1ecc10cc2f5`. Paths below are relative to `src/stor98/src/`.

- PCI discovery and BAR matching, including both dwords of 64-bit BARs. `pciscan.h:14-92`, `nvme2k.c:559-630`, `nvme2k.c:771-865`
- BAR sizing and length-checked PCI configuration access. `nvme2k.c:220-325`, `utils.c:609-697`
- IRQ selection and interrupt masking during startup. `polltun.h:251-271`, `nvme2k.c:369-453`, `nvme2k.c:506-538`, `lifecycle.c:779-785`

### I/O Model

- **Multi-queue:** up to four I/O queue pairs (QID 1–4) of one page each (64 entries), created after Set Features Number of Queues (07h) with what the controller grants; every completion queue on interrupt vector 0. A command goes to the submission queue with the fewest commands outstanding (the first on a tie, so one request at a time stays on queue 1), and the completion queues are processed one after the other. Up to 252 commands can be outstanding instead of 63 with one queue; ScsiPort is asked for more while there is room in all of them and in the PRP list pool. `QUEUES=1` keeps one queue pair; 9x and the dump stack use one.
- **Interrupt:** a read or write is submitted to an I/O submission queue and `HwStartIo` returns; `HwInterrupt` processes the completion queues and completes the requests. With tagged queuing ScsiPort keeps sending requests while earlier ones are in flight. While commands are outstanding a 100 ms ScsiPort timer also processes the queues; when it finds completions that no interrupt reported five times, interrupts are masked (INTMS) and the driver continues with Fast Polling.
- **Fast Polling:** the command is submitted and the queues are polled (back to back for the first 64 checks, then every microsecond) until it completes, at most until the request's own timeout minus one second (10 s when the request carries none, 60 s at most), so ScsiPort's own timeout handling never races a request the miniport is about to complete.

### Hot plug

The driver's interrupt watchdog also checks the controller link. This can recover from short controller dropouts, including behind Thunderbolt and USB4, while the adapter instance remains loaded.

| Level | I/O policy |
|---|---|
| Default | Normal queuing, including tagged requests where supported, and write caching. The controller check and asynchronous events are enabled. |
| `HOTPLUG=0` | Normal queuing and write caching. Controller-drop hold/replay and asynchronous events are disabled. A detected drop with outstanding requests can still trigger timer-driven retirement and re-setup. |
| `HOTPLUG=1` | Default I/O policy with a namespace poll every second controller check while the queues are idle. |
| `HOTPLUG=2` | Namespace polling as in `HOTPLUG=1`. One request at a time. Ordinary writes use Force Unit Access when a volatile write cache is present. |

- **Short link drops.** The driver allows a nominal three seconds from first detection for replay, measured using requested ScsiPort timer intervals and setup stalls. Actual elapsed time depends on the port timer. Idle detection can take up to a second. Recovery samples readiness without stalling. Setup starts with a 2 ms stall budget, increasing to 10 ms on ticks that resume a pending admin command. A recovery admin command that is still pending after 500 ms of nominal recovery time causes setup to restart after a confirmed controller disable. During setup, the timer samples readiness and resumes pending admin commands and namespace enumeration on the existing queues. At expiry, a verified and ready adapter returns older requests with bus-reset status so the port or class driver can retry. If setup still fails, recovery takes the adapter offline. Offline setup retries back off from 1 to 32 seconds between attempts. For a matching PCI function, recovery restores cleared BAR0/BAR1 and Memory Space Enable before accessing the mapped registers. It restores Bus Master Enable after confirming controller disable. On Windows 9x, recovery uses verified PCI configuration ports or the VMD configuration window. Without recovery PCI access, it uses the mapped controller registers and relies on the PCI bus driver for BARs, memory decode, bus mastering and PCI INTx enablement. It still unmasks controller interrupts in interrupt mode. On NT, timer and reset recovery use ScsiPort configuration access at elevated IRQL, whose behavior depends on the legacy port and platform. A ScsiPort restart can also try setup. Successful late recovery accepts new I/O. A confirmed replacement is refused until reload. On 95/98/Me timed recovery rebuilds the Windows queues. BIOS INT 13h compatibility access requires a restart after that recovery.
- **Replay.** When recovery succeeds within the window, eligible issued reads, ordinary writes and flushes precede requests held during the outage. Interrupt completions can advance the FIFO one request at a time. The timer requests a 1 ms fallback for polling, resource retries, TRIM-pattern checking and 9x dispatch that can copy bounce data. Actual timer granularity depends on ScsiPort. New reads, writes, flushes and verifies can wait in the FIFO. Other requests receive busy status while it is held. Issued verifies, deallocation, pass-through and expired or superseded writes are ineligible for replay. A successful later overlapping write or deallocation can supersede an older write. Successful media-changing admin operations can supersede all older writes. A superseded write that would otherwise fail returns an Illegal Request check condition with sense 05/20/00, or INVALID_REQUEST when autosense is unavailable. The NT 3.51, NT 4.0, Windows 2000 and XP DDK disk paths fail that request without retry or volume invalidation. The 9x IOS response still needs guest validation. A request with too little timeout remaining for admission receives busy status. The normal best-effort ORDERED-tag flush is rebuilt during replay.
- **Port reset and abort.** A port reset cancels replay and returns every tracked request before acknowledging the reset. Superseded writes get terminal status and other requests get bus-reset status. The synchronous reset can spend up to 50 ms in explicit controller stalls while holding the port lock. Once the old queues are disabled and their requests are retired, the timer can finish setup and hold retried data requests in the meantime. The synchronous reset polls for cache shutdown within the same 50 ms budget. If the controller is still flushing when that budget expires, the miniport refuses the reset until the timer confirms the old queues are disabled. The port's handling of that refusal needs guest validation. The miniport tries to disable the controller first. At recovery expiry the driver takes an unreachable adapter offline. It checks PCI configuration and MMIO twice for absence or clears PCI Bus Master Enable and reads it back. The fence uses configuration space even after a BAR relocation or with memory decode disabled. The fence checks the PCI vendor, device, subsystem, class and revision IDs saved at discovery and requires a match for any valid PCIe Device Serial Number saved then. Discovery without a usable PCIe serial number uses the base configuration IDs. If discovery cannot reread the base IDs, the fence uses the vendor and device IDs already recorded. Recovery also verifies the NVMe controller model, serial number and namespace identity before accepting the drive. Remapped or unresponsive hardware can prevent this check or fence, and posted DMA may already be in flight. The Windows 9x fallback skips the PCI absence check and DMA fence. In that case the miniport still retires the requests at the ownership boundary, and requires a confirmed controller disable before reusing the rings. An abort can remove an unissued request or cancel replay of a request during recovery. An active command on a running controller remains owned until completion or reset, and its abort request reports failure so ScsiPort can reset if needed. FLUSH_QUEUE currently discards the held FIFO for the requested LUN. Issued requests and per-LUN RESET_DEVICE handling need further work.
- **Cached writes.** The default recovery policy is for link drops that keep the drive powered. Before disabling a responding controller, recovery requests normal shutdown and polls SHST across callbacks for up to 500 ms of requested timer time. This wait can extend past the replay window when the link returns near expiry. Stop/SaveState allow up to one second of explicit SHST stalls and a separate disable budget. A power loss or an unsuccessful cache shutdown can lose acknowledged cached writes. Replay can recover only requests the driver still owns.
- **Write durability.** `HOTPLUG=2` opts into serialization and FUA for ordinary writes when a volatile cache is present. `FUA=1` enables just FUA and can be combined with the default, `HOTPLUG=1`, or `HOTPLUG=0` to retain tagged queuing. FUA makes successful writes durable on drives that honor it. Pattern-based TRIM mode is unavailable with `HOTPLUG=2` or `FUA=1`. Explicit SCSI UNMAP is still available on supported drives. Serialization and cache bypass can substantially reduce throughput.
- **Asynchronous events**: the driver keeps an Asynchronous Event Request outstanding, with SMART / health critical warnings, Namespace Attribute Notices and Firmware Activation Notices enabled where the controller has them (`OAES`). When the controller reports an event, the timer asks for its log page (which clears it) without waiting; the completion gives the page back and asks for the next event. A namespace change (attached, detached, created, deleted) makes the driver read the active namespace list once (on 95/98/Me only at `HOTPLUG=1` or `HOTPLUG=2`, where the timer may wait up to 100 ms for that list; at the default level the 9x timer waits for nothing); nothing is read while nothing happens.
- With `HOTPLUG=1` or `HOTPLUG=2`, every second check can read the active namespace list (Identify CNS 02h, NVMe 1.1 and later). The queues must be idle, so sustained I/O can delay polling. The admin command waits at most 100 ms (if the controller does not answer in time, the list is not read again until the next boot). A namespace that left keeps its LUN without a namespace: its requests fail and REPORT LUNS no longer lists it. The same namespace back (same NSID, size, NGUID and EUI64) gets its old LUN again; any other new namespace gets the next free LUN, never a LUN another namespace had, since all namespaces of a controller show the same INQUIRY data. `OFF=` applies to new namespaces too. Windows 2000 did not find a new LUN behind the gap a namespace left, so a different namespace attached after another one went away may only appear after the next boot.

Recovery requires every previously active namespace to match. A previously detached namespace may stay absent or return to its old slot if its saved identity matches. An unexpected, missing active, or changed namespace prevents setup. A confirmed namespace mismatch keeps the adapter offline until the driver is reloaded.

The namespace list is not polled by default: a controller with Namespace Attribute Notices reports the change itself, and polling is a command every two seconds. A namespace changed by the driver's own pass-through (attach, detach, management, format, sanitize) is read again in any case.

**Another drive in its place.** Every re-setup, including after a bus reset or standby, verifies identity before creating I/O queues. The model and previously active namespaces must match. The driver compares NSID, native size and format, protection, NGUID and EUI64, then restores the published LUN positions. Identity covers the exposed namespaces within the driver's LUN limit. A previously present serial must still match and can temporarily be blank during recovery. An originally blank serial requires a matching, nonzero NGUID or EUI64 on every exposed namespace. A matching, nonblank serial and model allow reads, writes and flushes, including replay, when both namespace IDs are zero and geometry matches. The driver verifies the same drive at recovery. A swap that completes between controller checks can escape detection and lies outside that protection. Two devices with the same or cloned serial and model and identical namespace data can be indistinguishable. Setup retries unverified or incompatible endpoints within the recovery window, then takes the adapter offline if verification still fails.

**What the driver is told at a removal.** Windows 95/98/Me removes the device node through Configuration Manager. On Windows 2000, XP and later, Plug and Play removes it through ScsiPort. NT 3.1–4.0 leaves the adapter instance in place. Recovery covers a link interruption while the adapter instance remains loaded.

Windows 2000, XP and x64 are told of a namespace change (`BusChangeDetected`) and the disks come and go. Windows NT 3.1–4.0 and 95/98/Me give a miniport no way to report new devices: a namespace that left fails its requests, and a new one is seen at the next boot. Hot plug of the controller itself requires system PCIe hot-plug support.

### Administration

The `NvmeMini` signature of `IOCTL_SCSI_MINIPORT` (the pass-through SMART tools such as CrystalDiskInfo use) takes an `NVME_PASS_THROUGH` structure with a 64-byte admin command and up to 4 KB of data either way (`Direction` 1 to the controller, 2 from it). The completion entry comes back in `Completion[]` (the NVMe status in `Completion[3]` bits 31:17), also when the command failed; `ReturnCode` is then 1.

| Commands | Taken |
|---|---|
| Identify, Get Log Page, Get Features, Device Self-test; Set Features for temperature thresholds (04h), error recovery (05h), volatile write cache (06h), timestamp (0Eh), thermal management (10h) | Always |
| Format NVM, Sanitize, Namespace Management, Namespace Attachment, Firmware Image Download and Commit, Security Send/Receive, Set Features for other features | With `ADMIN=1` |
| Queue creation and deletion, Abort, Asynchronous Event Request, Set Features for the number of queues (07h), event configuration (0Bh) and host memory buffer (0Dh) | Never (the driver owns them) |

After a namespace attachment, management, format or sanitize the driver reads the namespace list again; a namespace whose size or format changed becomes a new disk (a new LUN). Windows 2000/XP/x64 see the change at once; NT 3.1–4.0 and 9x at the next boot. A format or sanitize destroys the data of the namespace (or of all of them) at once; Windows is not asked.

`nvmecfg.exe` does the namespace administration from the command line (it also runs on 2000/XP): `nvmecfg /ns <controller> <out file> <action>` with

- `list`: the controller's namespaces (allocated and attached), their size, format and metadata, and the controller's capacity
- `create <MB> [format]`, `delete <nsid>`: Namespace Management (controllers with `OACS` bit 3)
- `attach <nsid>`, `detach <nsid>`: Namespace Attachment to this controller
- `format <nsid> [format]`: Format NVM with LBA format n (default 0), no secure erase

The result goes to the out file; all but `list` need `ADMIN=1`.

### Namespaces with metadata

A namespace whose LBA format has metadata (MS ≠ 0) is used when the metadata is kept apart from the blocks: protection information alone (MS = 8 with end-to-end protection on) is inserted and stripped by the controller (PRACT); other metadata, up to 16 bytes per block, goes to a page of the PRP pool for each command (zeros on write, dropped on read), with protection information in it generated and checked by the controller. To keep that within one page, the largest transfer is reduced at start (to 128 KB with 16 bytes and 512-byte blocks) when such a namespace is there; one that arrives later and does not fit is skipped. Metadata inside each block (extended LBA) cannot be shown as plain blocks and is skipped.

### IOCTL interface

`IOCTL_SCSI_MINIPORT` requests to `\\.\ScsiN:` with the signature `NVMEWIN ` (eight characters, the last a space; the earlier `NVMENT  ` and `NVME2KDB` are still accepted):

| Code | Function |
|---|---|
| `1000h` QUERY_INFO | Optional `NVMEWIN_INFO` after the header: driver and NVMe version, flags (bit 0 Fast Polling, bit 1 powered down, bit 2 write cache, bit 3 TRIM mode, bit 4 APST, bit 5 host memory buffer), LUN count, power state, maximum transfer, deepest queue, interrupt count, NSID / block size / size of every LUN; since 3.3, when the buffer has room for them, the I/O queue pairs in use and the entries per queue |
| `1001h` TRIM_MODE_ON | A 4 KB pattern after the header; writes of that pattern become deallocates |
| `1002h` TRIM_MODE_OFF | Back to normal writes |
| `1003h` GET_LOCATION | A `ULONG` after the header: the controller's PCI location, bus in bits 31:16, device in 15:8, function in 7:0 (for the port program on NT 3.1–4.0) |
| `1004h` TRIM_STATUS | `NVMEWIN_TRIM_STATUS` after the header: in the path, target and LUN of a namespace; out whether it is there (bit 0), whether its pattern writes become deallocates (bit 1) and whether the mode is on (bit 2), its block size, and the bytes the adapter deallocated and wrote as data (a controller without Dataset Management) since `TRIM_MODE_ON` |
| `1010h` POWER_DOWN | Waits for queued commands, shutdown notification, controller disabled; the next request or POWER_UP brings it back |
| `1011h` POWER_UP | Set the controller up again |

SMART tools reach the controller through the "SCSIDISK" signature (`IOCTL_SCSI_MINIPORT_SMART_VERSION`, `_IDENTIFY`, `_READ_SMART_ATTRIBS`, `_RETURN_STATUS`), answered from Identify Controller and the SMART / Health log page, as `atapi.sys` answers them for ATA disks.

### TRIM mode and trimnt

Windows versions before 7 never send TRIM. `TRIM_MODE_ON` gives the driver a 4 KB pattern; while the mode is on, a write whose data is that pattern repeated from its first byte is deallocated (Dataset Management) instead of written. Any length counts: a file system splits a write where the free space is fragmented, and every piece of the 512-byte-periodic pattern still matches. On a disk that cannot deallocate (no Dataset Management in ONCS) the pattern writes are written and counted. `tools\trimnt.exe <drive letter>` finds the disk the volume is on (`IOCTL_SCSI_GET_ADDRESS` through the file system), asks its driver with `TRIM_STATUS` whether that disk takes TRIM (and stops with a message when it does not), switches the mode on with a random pattern (512 random bytes repeated to 4 KB) on that adapter, fills the free space of the volume with files of the pattern in a `TRIMNT.TMP` directory (unbuffered and write-through, so every write reaches the driver), shows the free space before, the amount filled and the amount the driver deallocated, switches the mode off and deletes the files. A full volume (`ERROR_DISK_FULL`, error 112) is the normal end of the fill, not an error. When the disk of the volume cannot be found (a volume set, an older system) the mode goes on on every AHCINT, IDENT, MMCSDNT adapter and every adapter using the RDC NVMe driver for Windows, as before. Ctrl+C stops it early; the mode is switched off and the files deleted as usual. Other writes are written normally all the time.

### LOG SENSE

| Page | Contents |
|---|---|
| `00h` | Supported pages |
| `0Dh` | Temperature (composite temperature of the SMART / Health log) |
| `11h` | Solid state media: percentage used endurance indicator |
| `2Fh` | Informational exceptions: ASC 5Dh when the SMART / Health log reports a critical warning, the temperature, then the vendor parameters of nvme2k |

### APST

For a controller that reports APSTA (Identify Controller byte 265) the driver builds the autonomous power state transition table (Set Features 0Ch) from the power state descriptors: every power state goes to the deepest non-operational state below it whose exit latency is at most 100 ms, after an idle time of 50 times that state's entry plus exit latency (the rule Linux uses). On by default; `APST=0` turns it off (some early controllers handle APST badly). Before a shutdown notification (`SRB_FUNCTION_SHUTDOWN`, `HwAdapterControl` stop, `HwAdapterState`, the POWER_DOWN IOCTL) APST is turned off and power state 0 set, so the controller takes the shutdown at full power; the next set-up turns APST on again.

### Host Memory Buffer

A DRAM-less SSD keeps part of its tables in host memory if the host gives it some (Identify Controller HMPRE/HMMIN). At `HwFindAdapter` (passive level) the driver takes the preferred size, at most 64 MB (`HMB=n`: n MB) and 1/16 of the RAM (`ZwQuerySystemInformation`; NT 3.1–4.0, which cannot tell the size: 16 MB on a large system as `MmQuerySystemSize` reports it, none otherwise), in pieces of up to 4 MB from `MmAllocateContiguousMemory` (never smaller than the controller's minimum piece, at most 256 pieces or the controller's limit), and gives it with Set Features 0Dh. Less than the controller's minimum: nothing is given and the memory goes back. The buffer is kept while the system runs; after a reset, a power transition or a hot-plug return the same buffer is given again (as new memory, without "memory return"). Not on 9x, not in the dump instance. `HMB=0` turns it off. QUERY_INFO flag bit 5 shows it in use.

### Windows 9x specifics

- **Register mapping:** the BAR is mapped with the VMM's `_MapPhysToLinear` service, as in AHCINT and MMCSDNT (Windows 95's `ScsiPortGetDeviceBase` can fail for memory BARs).
- **DMA memory:** `SCSIPORT.PDR`'s uncached extension is not physically contiguous; the queues and every PRP list page get their own physical address.
- **Several controllers:** `SCSIPORT.PDR` calls `HwFindAdapter` for every PCI function; a claim table keeps one controller from being taken twice.
- **`HwAdapterState`:** provided, as `SCSIPORT.PDR` requires it for PCI miniports.
- **BAR0 restore (as AHCIWIN issue #5):** without ACPI, CONFIGMG can move BAR0 onto the reserved area at the top of the RAM when it stops and starts the controller (Add New Hardware, Device Manager Remove and Refresh); the registers then read back as memory contents. The miniport records where the controller's registers last answered (`HKLM\Software\RDC\NVMEWIN`, one value per PCI function) and moves BAR0 back there only if memory decoding was on when the start began, the function reports D0 in its power management capability, the recorded address is aligned to the BAR's size and does not overlap the current one, and no other device node holds any part of that range in its allocated configuration (CONFIGMG). It then checks the registers at the restored address and otherwise puts BAR0 back. CONFIGMG is not told of the move and still holds the range it chose. The restore is ported from the fix in 3.5 by ages2001 (as AHCIWIN issue #5); 3.6 adds the safety checks above (decoding on, D0, range free in CONFIGMG, registers checked, rollback). It is covered by the `tests/bar9x` host tests and has not been exercised in a guest: QEMU has no reserved area at the top of the RAM, and Windows 98 SE always placed BAR0 exactly at the end of the RAM, where the registers answer (restore reason 1, the new address adopted); see the BAR0 readings in [TESTS.TXT](TESTS.TXT).
- **One request per device** at a time; the device node's interrupt is used (up to 3.2 only with `IRQ=1`), `IRQ=0` in `AdapterSettings` turns it off.
- **`HW_INITIALIZATION_DATA` size:** `SCSIPORT.PDR` (4.00.952 and the AMDK6 update's 4.00.1112) fails `ScsiPortInitialize` for a structure larger than 4Ch bytes before any `HwFindAdapter` call ("Init Failure"); the 9X build passes 4Ch.

### Large requests on Windows 98 SE, Me and 95

On Windows 98 SE and Me `SCSIPORT.PDR` asks IOS for physical scatter/gather lists (`DCB_dmd_phys_sgd`). With that demand IOS's criteria routine refuses a request over 512 KB, or of more than 17 physical pieces, and sends it as 63 KB pieces one after another, whatever the miniport allows (up to 2 MB here). In the historical NVMENT 3.3 tests under QEMU on 98 SE, requests of 1 and 2 MB reached the drive as 63 KB commands, and so did requests of 128 KB or more when the buffer was in pieces.

NVMEWVSD.VXD is an IOS layer (vendor-supplied driver) above SCSIPORT.PDR that removes the physical scatter/gather demand and builds the physical list itself. This lifts the 512 KiB and 17-piece constraints, unless another IOS layer keeps the demand. Without the layer, IOS typically sends a large request in 63 KiB pieces.

On Windows 9x, the miniport can advertise up to 2 MiB to SCSIPORT. It stages READ/WRITE children within the per-command limit and returns one completion after all children finish. The first child error determines the returned status; if the controller is reset or the drive removed before all children finish, a parent that already has a child error, or that fails terminally (replay not allowed or not possible), completes with an error and a transfer length of zero; in hot-plug mode an eligible parent is replayed with its original length. A split ORDERED write completes with an error when its preceding flush fails. Smaller hardware queues or PRP pools can lower the advertised limit. Temporary shortages use the existing SCSIPORT busy/retry path. Split requests use a linear caller buffer and driver-owned DMA staging. With only the smaller staging buffer available, the miniport submits one child at a time. Set `SPLIT=0` in `AdapterSettings` to advertise the per-command limit and disable internal splitting. The per-command limit is the smaller of the controller's MDTS and the driver's own cap; for a namespace with separate metadata it is also limited to (4096 / metadata size) << LBA data size (set when the namespace is added). Separately, for such a namespace the PRP budget used for the advertised batch limit is halved. In a crash-dump stack and when neither staging buffer can be allocated, requests are not split.

Test status of the split path (emulated NVMe, Windows 98 SE and Me): large requests reached the drive as MDTS-sized commands issued together, with data compared. In the one error-injection reading (a write error on a split child), the failed write was retried above the miniport, by IOS or SCSIPORT, and then succeeded; the miniport's own error handling there is covered by host tests only. A persistent split error reaching an application is therefore not guest-proven. The split counters shown by the ASPI route have no guest proof either: the 98 SE diagnostics were read through NVMEWVSD.VXD, which returns the base counters only, and the one ASPI reading (Windows Me) was taken before any split load.

- **Which disks**: only a physical device whose port is `nvmewin` (the miniport file's base name, whatever its letter case), that asks for physical lists and reports at most 2 MB, and that has no entry of the layer yet. Every other disk (IDE, other ScsiPort miniports, USB storage, logical and removable devices) is left untouched, and so is a copy of the miniport under another file name.
- **What it changes**: one calldown entry whose demand is the device's without `phys_sgd` (the word and dword alignment demands stay, so IOS still copies a misaligned buffer); for each request with data it puts its own physical list in the request and the original fields back in its callback. On its data path it allocates nothing, waits for nothing, and touches no register or registry value (the read-only diagnostic request allocates one IOP of its own); a request it cannot build a list for fails with an error, nothing sent down. Once registered it cannot be unloaded.
- **Install and remove**: `nvmewin.inf` copies it with the miniport to `SYSTEM\IOSUBSYS`, from where IOS loads every `.VXD` at start. To remove it, delete `WINDOWS\SYSTEM\IOSUBSYS\NVMEWVSD.VXD` and restart; the 9x class installer runs no removal section of an INF. Without the miniport installed it registers, claims nothing and does nothing.
- **Windows 95**: its IOS cuts requests the same way; the LE header carries DDK version 0400h, which 95's loader requires (98's 040Ah is refused). In the historical Windows 95 OSR2 beta test under QEMU, the layer claimed the disk and 1 and 2 MB requests arrived whole.
- **NT family**: no such cut exists there; nothing of the kind applies.
- **Origin and licence**: the layer is xHCI98's `S98VSD.VXD` (https://github.com/yeokm1/xhci98, 3.6.0.0, `src/vsd`, written for Stor98; its design record 30 has the reasoning). It is under the 3-Clause BSD License like the rest of the tree (`LICENSE`); it is a VxD of its own and no miniport image contains any of it.

### Windows NT 3.1 specifics

The NT build handles NT 3.1 at run time, so the same `nvmewin.sys` runs on NT 3.1, 3.50, 3.51 and 4.0:

- **`HW_INITIALIZATION_DATA`:** NT 3.1's `ScsiPortInitialize` takes only its own 40h-byte structure; the driver retries with that layout on the ISA bus when the NT 3.50–4.0 call fails.
- **PCI:** NT 3.1's HAL has no PCI configuration access; the driver scans the bus itself through configuration mechanism #1 (ports `CF8h`/`CFCh`).
- **DMA memory:** taken as EISA on buses without PCI slot information, so it is not limited to the first 16 MB.
- **Interrupt:** Fast Polling by default, since a failed interrupt connection fails the adapter there; `IRQ=1` connects the INTx line.

### Windows NT 3.50–4.0: interrupt check

Before reporting the controller's interrupt line to ScsiPort, the NT build asks the HAL for a vector (`HalGetInterruptVector`, as ScsiPort will). An MPS HAL (`halmps.dll`) translates PCI interrupts through the MP table, and a modern BIOS often writes no entry there for devices behind a PCI-PCI bridge (where NVMe SSDs usually sit): the HAL then returns no vector, ScsiPort cannot connect the interrupt and fails the whole adapter, which with the system disk on it stops the boot with `0x7B INACCESSIBLE_BOOT_DEVICE` (AHCINT GitHub issue #2: NT 3.51 with `halmps.dll` on an X99 board). The driver then reports no interrupt and runs the controller with Fast Polling; the debug output says `no vector for IRQ n ... Fast Polling`. `IRQ=0` does the same unconditionally.

### Windows 2000/XP/x64 specifics

- **SMART through the disk:** `disk.sys` sends `SMART_GET_VERSION`, `SMART_RCV_DRIVE_DATA` and `SMART_SEND_DRIVE_COMMAND` (and its own failure prediction) as `IOCTL_SCSI_MINIPORT` to the disk's PDO. The ScsiPort of XP x64 / Server 2003 SP1 x64 (5.2.3790.1830; the XP and Server 2003 x86 ScsiPorts were not examined, the Windows 2000 one passes it on) accepts that IOCTL only on the adapter's device object and answers it on a PDO with `STATUS_INVALID_DEVICE_REQUEST`, so `\\.\PhysicalDriveN` had no SMART there (`\\.\ScsiN:` had). `DriverEntry` installs a front end on `IRP_MJ_DEVICE_CONTROL` (`src\nvmepdo.c`): an `IOCTL_SCSI_MINIPORT` on a PDO (any device object of the driver that is not `FILE_DEVICE_CONTROLLER`) at `PASSIVE_LEVEL` is sent through that PDO as the `SRB_FUNCTION_IO_CONTROL` request ScsiPort builds for the adapter (with an MDL for the buffer), and ScsiPort puts the disk's address into it. The miniport sees the same request on every 2000/XP version.
- **CrystalDiskInfo:** it takes a disk for NVMe by the text "NVMe" in its model or PnP ID and then reads SMART / health through the `NvmeMini` pass-through on `\\.\ScsiN:` (see [IOCTL interface](#ioctl-interface)). The standard INQUIRY data now carry `NVMe` as the vendor and the first 16 characters of the controller's model as the product (as the NVM Express SCSI translation and Microsoft's `stornvme` do), so the namespace is shown as `NVMe <model>` and CrystalDiskInfo finds it. The front end also passes `IOCTL_ATA_PASS_THROUGH` / `IOCTL_IDE_PASS_THROUGH` on to the miniport as ATA PASS-THROUGH (16), as in AHCINT and IDENT; an NVMe namespace has no ATA command set, so these fail with an error and tools go on to the NVMe path.
- **PnP adapter:** the PCI bus driver enumerates the controller and ScsiPort starts the miniport with its BAR and interrupt.
- **Text-mode setup (F6):** `Parameters\PnpInterface\5` is created by `DriverEntry` when missing (see [Text-mode (F6) setup](#text-mode-f6-setup--windows-2000xpxp-x64server-2003)).
- **Hibernation and crash dump:** the dump stack instance runs with Fast Polling and a small (16 KB) DMA area; its queues are aligned on the physical address, since the dump stack's DMA buffer does not start on a page boundary. In the historical 2026-11-03 tests on Windows 2000 and XP x64 (two hibernation cycles each; on Windows 2000 with HMB and APST, which were set up again after each resume), both cycles passed. S3/S4 need every device to agree; a VGA adapter without a driver (VgaSave) vetoes them, which has independent of the NVMe miniport; under QEMU, `-vga cirrus` with the in-box Cirrus Logic 5446 driver (Windows 2000) or the in-box *Standard VGA Graphics Adapter* (`display.inf`, `vgapnp.sys`) on the std VGA (XP x64, installed by hand when Windows did not pick it) lets S4 through.

### Namespaces of 2 TB and more

A namespace whose last LBA is `FFFFFFFFh` or beyond does not fit READ CAPACITY(10). The SCSI answer is `FFFFFFFFh`, which tells the class driver to read READ CAPACITY(16). The disk class drivers of Server 2003 SP1 and XP x64 (and later) do; those of NT 3.1–4.0, Windows 9x, 2000 and XP x86 do not: they add one to the value in 32 bits and see a disk of 0 bytes. The driver therefore answers `FFFFFFFEh` (2 TB minus one block) where the class driver does not know READ CAPACITY(16): those systems see and use the first 2 TB, which is all they can address with READ(10)/WRITE(10) and an MBR anyway. READ CAPACITY(16) and 16-byte CDBs always give the whole namespace.

The choice is made once at load time: the NT and 9x builds always clip; the 2000/XP x86 build asks `PsGetVersion` (Server 2003 with a service pack, or later, reads READ CAPACITY(16)); the x64 build never clips. `RC16=1` / `RC16=0` in the driver parameters override it. The same rule is used by AHCINT, IDENT and MMCSDNT.

**`4K=1`** (opt-in) goes past that limit on those systems: a namespace of 2 TB or more with 512-byte namespace blocks is shown with 4096-byte blocks. The driver multiplies block numbers and counts by eight on the way to the controller (READ/WRITE, VERIFY, TRIM ranges), and READ CAPACITY, MODE SENSE and the block limits report 4096-byte blocks; 32-bit block numbers then reach 16 TB, and an MBR partitioned in 4096-byte units holds up to 16 TB as well. Namespaces with 4096-byte sectors of their own, and smaller ones, are not changed.

- Use it for data namespaces only, and partition and format them after turning it on: partitions made with 512-byte sectors are not found in 4096-byte units, and back. A boot namespace is read by the BIOS in 512-byte sectors and does not work with it.
- What the file systems make of 4096-byte sectors is as for 4096-byte namespaces (see the logical sector table in the AHCINT README: NT 3.1 NTFS only, Windows 95 not usable).
- Historical 3.2 test with a 3 TB image on Windows 2000: shown as 3 TB with 4096 bytes per sector, writes and reads at 0, 1 TB, just below and above 2 TB, 2.5 TB and the end of the namespace, each found at its byte offset in the image.

### Intel VMD and RST remapping

**Intel VMD.** With VMD on, the root ports of the NVMe slots and the controllers behind them leave the PCI hierarchy that the firmware and the HAL know: they form a PCI domain of their own behind one endpoint of class `01-04` (device IDs `201D`, `28C0`, `28C1`, `467F`, `4C3D`, `A77F`, `7D0B`, `AD0B`, `9A0B`, `B60B`, `B06F`, `B07F`, `D70B`, `D73B`). Its BAR0 (CFGBAR) is the domain's configuration space (1 MB per bus), BAR2 (MEMBAR1) and BAR4 (MEMBAR2) the windows its devices' BARs live in; VMCONFIG bits 9:8 give the first bus (0, 128 or 224), the shadow registers the host addresses for a pass-through guest. The driver (`src\nvmevmd.c`, `src\vmdcore.h`, after Linux `drivers/pci/controller/vmd.c`) keeps the firmware's set-up when the NVMe controllers are reachable through it — a UEFI firmware with an RST driver sets it up — and otherwise lays the domain out itself: bus numbers depth-first from the first bus, every BAR upwards from MEMBAR1, bridge windows on 1 MB boundaries, prefetchable and I/O windows closed. AHCINT has the same code, so both lay a domain out the same way. The controller's configuration space is then reached through the CFGBAR (`ReadPciConfig*`/`WritePciConfig*`), its registers through MEMBAR1. The domain has no INTx (the VMD routes MSI/MSI-X, which ScsiPort does not use), so the controller runs in Fast Polling. On 2000/XP/x64 ScsiPort starts no PCI adapter whose resources hold no interrupt; the driver's front end on `IRP_MJ_PNP` gives such an adapter ISA IRQ 13 (the 387's error line, unused since the 486), edge-triggered and shared, which never fires. On Vista and later the start of a VMD carries the VMD's own MSI-X messages, which ScsiPort cannot connect (the start fails with `STATUS_INVALID_PARAMETER`), and the HAL gives a vector only for a line in use (none for IRQ 13), while the PnP manager grants no line to a device without an INTx pin (Code 12): the front end leaves the messages out and lets the adapter share the ACPI SCI (else a PCI line 16–23), level-triggered; the interrupt routine of a controller behind a VMD returns FALSE at once. Hibernation and resume: the domain is set up again if the firmware cleared it.

On NT 3.1–4.0 every NVMe controller of a VMD becomes an adapter of its own. On 2000/XP/x64 and 9x the VMD is one PnP device: the INF files list its IDs, and the driver takes the first NVMe controller behind it.

**Intel RST NVMe remapping.** Before VMD, RST in RAID mode could hide up to three NVMe controllers inside the AHCI function: VSCAP (ABAR `A4h`) bit 0 set, the AHCI BAR 512 KB long, `800h` one bit per device, `880h + i * 80h` its class code (`010802`), its registers 16 KB long from 16 KB + i * 16 KB into the BAR (Linux `include/linux/ahci-remap.h`; Linux itself only warns about them). Such a controller has no configuration space of its own: reads give the AHCI function's, writes are dropped, and it runs in Fast Polling. On NT 3.1–4.0 the driver finds them during its PCI scan, while AHCINT keeps the SATA ports of the same function. On 2000/XP/x64 and 9x the AHCI function is one PnP device and belongs to AHCINT; if the driver is given that function instead, it takes the first remapped controller and the SATA ports are not served.

The historical 3.3 tests used QEMU models written for this (an `intel-vmd` device with its own PCI domain, and the remapping registers on an ICH9 AHCI function; see [TESTS.TXT](TESTS.TXT)).

### Memory Allocation

- **Uncached extension** – about 176 KB for the queues, PRP lists and the TRIM pattern with four I/O queue pairs (152 KB with one, 16 KB in the dump stack)
- **Admin queue** – 4 KB submission + 4 KB completion
- **I/O queues** – 4 KB submission + 4 KB completion each, up to four
- **Split staging (9x)** – a 2 MiB driver-owned DMA staging buffer for split requests, with a smaller fallback; split children use their own command IDs
- **PRP list pool** – 32 (or 16) pages for scatter/gather

### Command ID Encoding

```
I/O queue:
Bit 15: non-tagged flag (1 = non-tagged, 0 = tagged)
Bit 14: ordered flush flag (for ORDERED queue tags)
Bits 8-12: logical unit index (target * 8 + LUN)
Bits 0-7: QueueTag (tagged) or sequence number (non-tagged)

Admin queue, commands that carry an SRB:
Bits 15, 8-12, 0-7: as on the I/O queue
Bit 13: kind (0 GET LOG PAGE for LOG SENSE / SAT / SMART,
        1 IDENTIFY / GET LOG PAGE from the miniport IOCTL)
Bit 14: always 0

Admin queue, fixed IDs:
FFFCh: synchronous (polled) command
FFFDh / FFFEh: delete I/O CQ / SQ at shutdown
```

### MSI-X and MSI

Windows before Vista has no message-signaled interrupts. The driver programs them itself, with code derived from [msi4nt](https://github.com/Retro-Driver-Consortium/rdc-lib-msi4nt) 1.1.0 by Yeo Kheng Meng (Retro Driver Consortium). The files `src/msixcore.h` and `src/msiisa.h` are under the [Mozilla Public License 2.0](LICENSE-MPL).

- **Own line.** The driver can send messages to the adapter's own INTx vector when `MSI=2` treats it as private or, on Windows 2000 and later, when Windows marks the line device-exclusive and the shared-line check finds no other function on it. A line Windows marks shareable is never used for messages there (msi4nt's rule): a function not started yet still holds its firmware line, so the check cannot see it. On NT 3.x and 4.0 the shared-line check decides alone unless `MSI=2` overrides it. A message on a shared level-triggered vector can interfere with the end-of-interrupt for another device.
- **ISA IRQ.** On Windows 2000, XP and Server 2003 (x86 and x64), the start front end can claim a free ISA IRQ when the PCI interrupt is marked shared. The claim is on by default on all three; `MSIISA=0` keeps the PCI line. The default order is 10, 11, 5, 7, 6, 3, 4. The picker excludes reserved IRQs (0, 1, 2, 8, 9, 12, 13, 14, 15), the FADT SCI, MADT interrupt source overrides, IRQs marked level-triggered in the ELCR, IRQs in devnode boot or allocated configurations and IRQs routed through Intel PIRQ. The default scan also checks possible devnode configurations. A candidate must translate to an APIC-mode vector, be reserved exclusively with the arbiter at driver scope, and pass a 500 ms quiet listen.
- The front end substitutes the claimed IRQ for the shared PCI line in both the raw and translated `IRP_MN_START_DEVICE` resources. ScsiPort connects the vector and runs `HwInterrupt` under its interrupt lock. Its ISR queues ScsiPort's DPC for completions. A second interrupt object would bypass that lock and DPC. The attach mode in msi4nt 1.1.0 is reserved.
- The ISA route requires working PCI Interrupt Disable to keep the INTx line quiet. If there is no claim, the driver uses INTx. The front end withdraws the claim on a failed start, stop or removal.
- An extra interrupt in `IRP_MN_FILTER_RESOURCE_REQUIREMENTS` follows the same PCI routing as the original descriptor. In tests the arbiter returned the same GSI or the fallback, left the device unstarted, moved the interrupt link, or brought down a Windows 2000 system. See [msi4nt design record 05, section 1 (Candidate A)](https://github.com/Retro-Driver-Consortium/rdc-lib-msi4nt/blob/v1.1.0/docs/contributing/design/05-extra-interrupt.md#1-candidate-a-dropped-an-extra-interrupt-in-the-devices-requirements).
- **Platform limits.** NT 3.1, 3.5x and 4.0 use the own line only. ScsiPort translates the interrupt with the adapter's PCI interface type and bus, so an ISA IRQ would require changing the bus and DMA type. On NT 3.1 the driver uses the EISA interface for DMA. An MPS HAL patched by NTCPUPAE 1.0 can translate the tagged PCI line on that path. Vista and 7 allocate vectors per processor set. MSI-X/MSI are off by default there, and `MSINT6=1` enables only the own-line route. Message delivery requires a suitable APIC vector and an enabled local APIC in xAPIC mode. Windows 95/98/Me use INTx.
- **Shared-line check.** The scan covers all PCI functions, including bridges. On Windows 2000 and later it compares the start's raw interrupt level and the controller's firmware line against the other functions' line registers. NT 3.x and 4.0 compare the vectors assigned by the HAL.
- **Target processor.** The driver arms messages for a processor in the interrupt's affinity or one seen taking its INTx interrupt. If it cannot find a target within 10 s, it uses INTx on the own line or Fast Polling on the ISA route.
- **Fallback.** The driver tries MSI-X table entry 0, then MSI. If messages fail, it falls back to INTx on the own line or Fast Polling on the ISA route. If INTx also fails, it uses Fast Polling. The watchdog counts every interrupt entry in a message mode as delivery, so StartIo's completion polling does not demote a working mode. With `MSI=2`, only an interrupt entry that consumes completions counts.
- **Masking and re-arm.** Interrupt Disable stays set while messages are enabled. The driver leaves INTMS and INTMC untouched while MSI-X is on and restores the interrupt mask when leaving it. It checks the message state after recovery, restart and resume and once a second during operation. When bringing the controller back up, it re-arms MSI-X before creating queues and unmasks the entry after setup.

### Boot loaders without NTDETECT (Longhorn 5472 bootmgr and winload)

The bootmgr and winload of Longhorn build 5472 can start Windows XP, but they run no NTDETECT: `HKLM\HARDWARE\DESCRIPTION\System\MultifunctionAdapter` then has no `PCI` entry, and the ScsiPort of XP fails a PCI miniport with `STATUS_DEVICE_DOES_NOT_EXIST` before `HwFindAdapter` (0x7B, `C0000034`). Before `ScsiPortInitialize` the driver creates the missing entries itself (volatile keys: one `PCI` adapter per bus up to the last bridge's subordinate bus, with the PCI registry information NTDETECT would have written; `src/pcidesc.h`). With NTLDR nothing changes: the entries are there already. The BCD of that loader has to name the disk (MBR signature), the partition (byte offset) and `\WINDOWS` of the XP installation.

## Performance

Measured in QEMU 8.2 with the test hooks in `tests/qemu` (no hardware of that class here): the NVMe model completes reads and writes on a PCIe 5.0 x4 link model (`QEMU_NVME_LINK_MBPS=14000`, transfers serialized on the link) with 60 µs media latency (`QEMU_NVME_LAT_US=60`), on the virtual clock; QEMU runs with `-icount shift=0`, so the guest CPU executes one instruction per nanosecond (1 GIPS) whatever the host does, and the guest's own timers measure. Windows XP x64 SP1, one CPU, MSI-X, a 64 GB disk (null back end), `rdbench <disk> <KB> 32 <MB>`:

| Request | 3.5 before the set-up changes | 3.5 | CPU |
|---|---|---|---|
| 2 MB sequential read, 32 in flight | 5,197 MB/s | 6,809 MB/s | 100% |
| 1 MB | 6,034 MB/s | 7,744 MB/s | 100% |
| 256 KB | 5,530 MB/s | 6,354 MB/s | 100% |
| 128 KB | 4,595 MB/s | 5,218 MB/s | 100% |
| 4 KB random read | 65,780 IO/s | 67,535 IO/s | 99% |

- The 14,000 MB/s link is not the limit there: without the link model (an instant device) 1 MB reads give 7,791 MB/s. The ceiling is the one CPU that runs the request path; an instruction-count profile of 2 MB reads shows ntoskrnl (I/O manager, locking and mapping the buffer) 60%, the driver 16%, ScsiPort 7%, the HAL 6%.
- 1 MB requests are the best size: ScsiPort of XP takes at most 255 scatter/gather entries (`MaximumSGList`), so 2 MB requests are split.
- About 7.7 GB/s per GIPS of the CPU that runs the path: a CPU core doing 1.8 GIPS or more on this code keeps a 14 GB/s PCIe 5.0 x4 SSD busy. Real-hardware numbers are still to be measured.
- MSI-X against INTx (`MSI=0`), same set-up: 1 MB reads 7,744 against 6,614 MB/s, 4 KB random 67.5k against 65.1k IO/s.
- Results at a queue depth of 1 are not given: with `-icount ... sleep=off` the virtual clock jumps ahead while the guest waits for the host's block layer, which adds latency the device does not have.

## Version history

### 3.6

#### New

- **Windows 98 SE and Me, large requests:** requests up to 2 MiB are split into MDTS-sized NVMe commands issued together (`SPLIT=0` turns it off).
- **Windows 9x diagnostics:** `nvmecfg.exe` shows the miniport counters through ASPI or `NVMEWVSD.VXD`; `nvmecfg.exe /diag <file> [/trace]` writes them to a file.
- **Windows 98 SE and Me behind Thunderbolt / USB4:** the controller is identified by the memory range `SCSIPORT.PDR` names, BAR0 is sized with decode off and checked, and a controller whose registers read all ones is declined.
- **Windows 9x lost completions:** an overdue request is recovered and replayed while the controller still reports ready, and a bus reset fails issued requests with BUS_RESET.
- **Windows 9x interrupts:** INTx stays disabled until the controller's interrupts are masked; without a usable IRQ (or with `IRQ=0`) the miniport runs Fast Polling with INTx disabled; no idle timer.
- **Windows 9x PRP lists** reuse the physical extents `SCSIPORT.PDR` reports; `NVMEWVSD.VXD` has status and DCB handoff fixes.
- **ISA route for MSI-X (msi4nt 1.1.0):** when the PCI line is shared, the start front end claims a free ISA IRQ and substitutes it in the `START` resources, so the adapter takes MSI-X on its own vector. On by default on Windows 2000, XP and Server 2003 (x86 and x64); never on NT 3.x/4.0 or Vista/7. See [MSI-X and MSI](#msi-x-and-msi).
- **Own-line rule:** messages go to the adapter's own INTx vector only when `MSI=2` treats the line as private or Windows marks it device-exclusive and no other function shares it.
- **Options:** `MSIISA`, `MSIIRQ`, `MSINT6`, `IRQ=0` and `MSI=2` (see [Driver parameters](#driver-parameters)).
- **Records:** the host tests `tests/msi` and `tests/bar9x`, and the guest readings of the ISA route on Windows 2000 (APIC multiprocessor), XP, XP x64, Server 2003 and Server 2003 x64 in `TESTS.TXT`.

#### Changed

- **Windows 9x name:** the miniport is `NVMEWIN.MPD` in every place, and `NVMEWVSD.VXD` is built from source again (3.5 by ages2001 shipped the 3.4 file with its claim string patched).
- **x64:** the test signature is the RDC nvmewin certificate again, as in 3.4 (`rdc-nvmewin-sha1-test-20000101-to-20391231.cer`).
- **Build:** every shipped miniport is built with WDK 7.1, x64 included, and `NVMEWVSD.VXD` with Open Watcom 2 (see [Building from source](#building-from-source)). The MinGW x86 cross build gets two fixes: port I/O is bound to `hal.dll`, and `memset` follows the call convention of its callers; the mismatch caused a double fault in the MSI front end and also removes a hidden stack error in 3.5's `pcidesc.h`.
- **Setup files:** the INFs' provider is "Retro Driver Consortium".
- **Records:** the historical `TESTS.TXT` entries and the credits keep the names they had (`NVMENT`, `nvment.inf`, `nvmentpp.dll`).

#### Fixed

- **Upgrade instructions:** the 3.5 README told NT users upgrading from NVMENT to remove the `NVMEWIN` service and `nvmewin.sys`, which are the new driver; a system that boots from NVMe then stopped with 0x7B. The text names the old `NVMENT` service and files again, and the 9x files `NVMENT9X.MPD` and `NVMENTVS.VXD`. See [Upgrading](#upgrading).
- **Windows 9x BAR0 restore:** 3.5 moved BAR0 back without checking that memory decoding was on, that the function was in D0, or that the range was still free, so two devices could decode one range. It now restores only with decoding on, in D0, to an aligned range no other device node holds in CONFIGMG, checks the registers there and puts BAR0 back otherwise. Host-tested only (`tests/bar9x`): no guest has exercised the restore, because QEMU has no reserved area at the top of RAM and Windows 98 SE always placed BAR0 where the registers answer.
- **2000/XP/x64 command set-up:** the `MmGetPhysicalAddress` lookup assumed that the DMA address equals the physical address for every page once the first one matched. It is not used in the crash dump and hibernation stack, and the last page is checked against ScsiPort too; on a mismatch the list is built through ScsiPort.
- **MSI mask:** the MSI-X to MSI fallback restores the mask it changed.
- **MSI re-arm:** messages are armed again after a link drop, resume, aborted hibernation, recovery and restart, with a guard against an interrupt storm.
- **MSI target:** the target processor is checked against the processor affinity.
- **Shared-line scan:** the scan for other functions on the line follows bridges with no cap and reads no configuration space at high IRQL.
- **Watchdog:** it counts real interrupts only.
- `rdbench.exe`: queue depth 1-64 (deeper queues ended in "wait error"), and a request that fails when it is issued is counted once.

Release prepared by Yeo Kheng Meng (@yeokm1) for the Retro Driver Consortium.

### 3.5 by ages2001 — 2026-12-02

Built on 3.4 (Yeo Kheng Meng); everything in 3.4 stays.

- **Changed (release folders):** `releases\rdc-nvmewin-3.5\9X` is now `releases\rdc-nvmewin-3.5\WIN9X`, and `releases\rdc-nvmewin-3.5\VISTA7` is a complete copy of the 2000/XP files (INF, x86 and x64 drivers, Device Manager page, test certificate) for Windows Vista and 7; the F6 floppy folders stay in `2KXP`.
- **Fixed (Windows NT 3.1): globals that NT 3.1's boot loader leaves uninitialized.** NT 3.1's loader does not clear a driver's uninitialized data (`.bss`); the flags of the NT 3.1 PCI access and the READ CAPACITY(16) choice could start non-zero (with AHCIWIN and MMCWIN this lost the controller). `DriverEntry` now clears them on the NT build as on 9x, and the NT binary has no uninitialized section (zeros in the file). The 9x and 2000/XP binaries are unchanged.
- **Changed:** the amd64 driver is test-signed with a new "ages2001 Test Signing (retro storage drivers)" certificate (SHA-1 thumbprint `ABBB65DB16F799F88658A3B4A69AC4B2E3D31C28`); the key of the earlier one is no longer available. The driver code is unchanged. On 64-bit Vista/7 in test mode import the new `ages2001test.cer`.
- **Fixed: STOP 0x7B after `oemsetup.inf` installed NVMEWIN on NT 3.1–4.0 that still had NVMENT or nvme2k.** The new `NVMEWIN` service was added next to the old one, both started at boot and both drove the same controller; the one that initialized second reset it and the system disk was lost (copying the new `.sys` over `nvment.sys / nvme2k.sys` kept one service and booted). `oemsetup.inf` now sets the old service's `Start` to 4 (disabled; its file stays and can be deleted). The miniport itself never depended on its service name: under its own `NVMEWIN` key, installed as `oemsetup.inf` installs it, it boots NT 3.1 in QEMU (see `TESTS.TXT`).
- **Windows 9x/Me names without "9X":** the miniport is `NVMEWIN.MPD` (was `NVMEW9X.MPD`) and the INF `nvmewin.inf` in `WIN9X` (was `nvmew9x.inf` in `9X`); `NVMEWVSD.VXD` claims the port `nvmewin` (3.4's VSD with its claim string changed). Upgrading on 9x: Update Driver with the new INF. The miniport IOCTL signature is `NVMEWIN ` (`NVMENT  ` is still accepted).
- **Fixed (as AHCIWIN issue #5): Windows 9x:** BAR0 that CONFIGMG moves into the reserved area at the top of RAM when it stops and starts the controller (Add New Hardware, Device Manager Remove and Refresh) is moved back to where the controller registers last answered (`HKLM\Software\RDC\NVMEWIN`); before, the controller failed with Code 10.
- **Boot through the Longhorn 5472 bootmgr and winload** (Windows XP): the PCI bus entries NTDETECT would have written are created by the driver, so ScsiPort no longer stops with 0x7B before `HwFindAdapter`. See [Boot loaders without NTDETECT](#boot-loaders-without-ntdetect-longhorn-5472-bootmgr-and-winload).
- **MSI-X** (and MSI on controllers that only have MSI) on NT 3.1 (MPS HAL patched by NTCPUPAE 1.0), NT 3.5–4.0 (MPS/APIC HAL), 2000, XP and Server 2003 (x86 and x64): the table entry is armed masked before the queues are created and unmasked in `HwInitialize`; INTMS/INTMC are not touched while MSI-X is on (NVMe 3.1.3/3.1.4). Fallback MSI-X → MSI → INTx → Fast Polling; `MSI=0/1/2`. Code derived from msi4nt (MPL-2.0, `src/msixcore.h`, `LICENSE-MPL`). See [MSI-X and MSI](#msi-x-and-msi).
  - Tested on NT 3.51 (MPS HAL, 2 CPUs) and XP x64 SP1 with the QEMU test hooks `QEMU_ICHIDE_MSI=1` / `QEMU_SDHCI_MSI=1` (`tests/qemu`): every controller alone on its line takes MSI-X (NVMe) or MSI (AHCI, SDHCI, IDE native mode), functions on one line keep INTx. See [TESTS.TXT](TESTS.TXT).
  - Windows 2000 SP4 (halmacpi): AHCIWIN on the system disk uses MSI; a function ACPI routes onto the line later (SDHCI, IRQ 10 → 11) takes the driver back to INTx, as the watchdog now checks; NVMEWIN uses MSI-X with `MSI=2` (2000's ACPI puts every PCI function on IRQ 11 in QEMU). NT 4.0 SP6 halmps + ntkrnlmp: AHCIWIN MSI and NVMEWIN MSI-X during the boot's disk I/O (the system could not be brought to the desktop: the test image's user mode is NT 4.0 RTM and stops in smss with that kernel, also without these drivers).
- **x64 test signature:** the 3.5 x64 binaries carry the ages2001 test signature (`2KXP\ages2001test.cer`); the RDC nvmewin certificate of 3.4 could not be used for this build. XP x64 and Server 2003 x64 do not check it; Vista and later x64 need Test Mode and that certificate.
- **Build:** the 3.5 binaries are built with MinGW-w64 (`mkdrv` cross build) instead of WDK 7.1. The x86 cross build is now in the repository: `tools\mingw\mkdrv.sh` with its `memset`/`memcpy`/`memcmp` helper, import library generator and header preludes (see [Building from source](#building-from-source)).
- **Faster command set-up (measured on an emulated PCIe 5.0 x4 SSD, see [Performance](#performance)):** `ScsiPortGetPhysicalAddress` walks the request's scatter/gather list from its start on every call, so a PRP list built page by page cost time quadratic in the pages of a request (14% of the CPU at 2 MB reads). Buffers ScsiPort mapped into system space are now looked up page by page with `MmGetPhysicalAddress` (checked against ScsiPort's address of the first page; 2000/XP/x64), physically contiguous runs are taken with one call, and the MinGW build's `memset`/`memcpy` work 8 bytes at a time. 1 MB reads +28%, 2 MB +31%, 4 KB random +3% at the same CPU speed.
- `tools/rdbench.c` (`rdbench.exe` in the release, x86 and x64): sequential or random throughput of a whole disk with N requests in flight, with the system's CPU time.

### 3.5, RDC branch — 2026-12-04

#### New

- **Windows 98 SE and Me:** the miniport advertises up to 2 MiB to SCSIPORT and splits larger-than-MDTS READ/WRITE requests into MDTS-sized NVMe commands issued together, completed as one request (`SPLIT=0` turns it off).
- **Windows 9x diagnostics:** `nvmecfg.exe` shows the miniport counters (per-command ceiling, polling state, interrupts, request sizes, split counters) through ASPI or NVMEWVSD.VXD; `nvmecfg.exe /diag <file> [/trace]` writes them to a file.

#### Fixed

- **Windows 98 SE and Me behind Thunderbolt / USB4:** the miniport identifies its controller by the PCI memory range SCSIPORT.PDR names, maps that function's own BAR0 and no longer takes the first NVMe controller it meets. When the port supplies a later BAR (for example the MSI-X table) first, 3.4 programmed controller registers there and the start failed with Code 10; a bus scan could also reset an unrelated controller the BIOS drives.
- **Windows 98 SE and Me:** BAR0 sizing runs with PCI decode off and checks that the BAR and Command register are restored; the start refuses an I/O BAR, an unassigned or 4 GiB-spanning BAR0 and a BAR0 too small for the doorbells it uses.
- **Windows 98 SE and Me:** a controller whose registers read all ones is declined before any reset wait or firmware-queue scan.
- **Windows 98 SE and Me:** with no routed IRQ (or `IRQ=0`) the miniport runs in Fast Polling with PCI INTx disabled and the controller's interrupts masked.
- **Windows 98 SE and Me:** a lost command completion no longer leaves the request pending: overdue-request recovery replays it, and a ScsiPort bus reset fails the issued requests with BUS_RESET and a zero length. Short-timeout requests (4 s or less) do not start early recovery.
- **Windows 98 SE and Me hot plug:** the 3.5 proof is a guest run in which the whole USB4 enclosure is pulled (surprise removal) and added back about 4 s and 14 s after the pull (measured; the rig requests delays of 2 s and 12 s); the I/O recovers through re-enumeration. The 3 s same-drive link-blip replay of 3.4 was not re-read in 3.5.
- **Setup files:** the INFs' provider is now "Retro Driver Consortium" (it was "ages2001"), like the other RDC drivers; the device names already ended in "(RDC)". `DriverVer` is 3.5.0.0. The copyright and attribution lines are unchanged.
- Adapted from Stor98 (xHCI98 3.6.0.0); see the Windows 9x behind Thunderbolt / USB4 note for the source lines. The NT and Windows 2000/XP drivers are unchanged.

### 3.4 — 2026-11-29

#### New

- **Windows 98 SE and Me:** `NVMEWVSD.VXD` passes requests up to 2 MiB whole.
- `NVMEWVSD.VXD` should increase transfer speed about 5x, from 200+ MB/s to 1000+ MB/s.
- **Hot plug:** holds I/O on link loss and replays eligible requests in order if the same powered drive returns within a nominal three seconds.
- **Windows 98 SE and Me:** held I/O fails within a bounded time if the link stays down. The same drive can resume I/O when it returns.
- **Drive identity:** checks the controller model and serial and the namespace geometry, format, protection, NGUID and EUI64 before resuming I/O.
- **Incomplete identification:** leaves the adapter stopped for retry against its saved identity without treating the drive as a replacement.
- **Confirmed replacement:** a different drive is refused before I/O queues are created.
- **Re-created namespaces:** a namespace with a new identity gets a new LUN, even if its NSID is reused.
- **Setup:** shows NVMe Storage Controller (RDC) on every target.
- **Product name:** renamed to RDC NVMe driver for Windows.
- **Windows NT family:** the driver and service are now named `nvmewin`.
- **Windows 9x:** the miniport is now `NVMEW9X.MPD`.
- **Windows 2000, XP and Server 2003:** the Device Manager property page is now `nvmewpp.dll`.
- **Write-through:** `FUA=1` enables Force Unit Access for ordinary writes on controllers with a volatile write cache and preserves normal queueing.
- `HOTPLUG=2` adds serial I/O with Force Unit Access for ordinary writes on controllers with a volatile write cache.

#### Changed

- **x64:** ships with a test signature from the RDC nvmewin certificate. Windows Vista and later x64 require the certificate and Test Mode.
- **Windows 95, 98 and Me:** hot plug is on by default.
- **Fast Polling:** the timer also polls for ten seconds after the switch to catch pending admin completions.
- **Fast Polling:** drains leftover I/O after switching to Fast Polling at every hot-plug level.
- **PRP lists:** each entry must cover a physically contiguous run, and later entries must start on a page boundary.
- **Windows 9x:** if a PRP list cannot describe a buffer, the 128 KiB bounce buffer accepts it only if it is verified linear and fits.
- **Controller reset:** clears the admin queue registers after disabling the controller.
- **Windows 9x:** the INF (`nvmew9x.inf`) installs `NVMEWVSD.VXD` beside the miniport in `IOSUBSYS`.
- **VSD license:** NVMENTVS (now NVMEWVSD), its sources and tests use the 3-Clause BSD License.
- **Version number:** `nvmever.h` supplies the shared miniport and VSD version.
- `HOTPLUG=1` adds namespace polling while the queues are idle.
- `HOTPLUG=0` disables hold/replay and asynchronous events.
- **Cache shutdown:** recovery gives a responding controller a bounded wait to flush its cache before reset.
- **PCI configuration:** after a link reset, recovery restores cleared BARs and command bits when the saved PCI identity matches. The DMA fence can clear bus mastering through configuration space after a BAR relocation.
- **Offline recovery:** retries with capped backoff.
- **Replay:** superseded writes are skipped.
- **ScsiPort bus reset:** cancels replay and returns tracked requests.
- **Windows XP and XP x64:** documented legacy BIOS setup and first-boot troubleshooting.
- **Release media:** packaged the 3.4 setup and F6 floppy files.
- **3.3 archive:** preserved the shipped media, including the original 9x miniport.

#### Fixed

- **Reset and Fast Polling:** give up on the first all-ones controller read.
- **Asynchronous events:** the driver reads the event log page without waiting.

Release prepared by Yeo Kheng Meng (@yeokm1) for the Retro Driver Consortium.

### 3.3 — 2026-11-09

- Windows Vista and 7: the 2000/XP driver installs and runs there (Windows 7 SP1 x86: an NVMe controller, files read through the driver). The amd64 driver carries a test signature for 64-bit Vista and later in test mode (`releases\rdc-nvmewin-3.3\2KXP\ages2001test.cer`). See [Windows Vista / 7 and later](#windows-vista--7-and-later).
- Windows 9x: a data buffer that is not dword aligned went into the PRP entries as it was; NVMe requires dword-aligned PRP addresses, so the controller rounded down and the data was shifted (the same `SCSIPORT.PDR` behaviour as AHCINT GitHub issue #4: it ignores the miniport's `AlignmentMask`). Such a request now goes through a 128 KB bounce buffer (32 pages and their PRP list, one request at a time). Tested on Windows 95 with a QEMU NVMe controller that checks every PRP entry: 23 violations before, none after, file data identical.
- Intel VMD: NVMe controllers behind a VMD, on every target (on 2000/XP/x64 and 9x the first one of each VMD); the domain is kept or laid out by the driver; Fast Polling; the INF files list the VMD IDs. 2000/XP/x64: an adapter started without an interrupt gets a dormant IRQ 13, as ScsiPort starts no PCI adapter without one; Vista and later: the VMD's MSI-X messages left out, the ACPI SCI shared instead (tested on Windows 7 SP1 x86). See [Intel VMD and RST remapping](#intel-vmd-and-rst-remapping).
- Intel RST remapped NVMe controllers on NT 3.1–4.0.
- Multi-queue: up to four I/O queue pairs (one page each), created after Set Features Number of Queues with what the controller grants, all on interrupt vector 0 (ScsiPort connects one interrupt). A command goes to the queue with the fewest outstanding; up to 252 commands can be outstanding instead of 63. `QUEUES=n` (1–4) sets the number; 9x and the dump stack use one. The submission gate now also holds back further requests while every queue is full (it let them through and returned them busy). `QUERY_INFO` reports the queue pairs and their entries when the buffer has room. See [I/O Model](#io-model).
- TRIM mode rewritten: up to 3.2 a write was taken for the pattern when its first 4 KB matched, and the driver wrote the Dataset Management range into the first 16 bytes of the caller's buffer and put them back on completion (not for WRITE(16), so on a namespace of 2 TB or more the buffer kept the change, and the next 1 MB of the fill no longer matched). The whole write is now compared (any length, so the pieces of a fragmented fill match too), the range goes into a page of the PRP pool, and the caller's buffer is not touched. A controller without Dataset Management gets the writes as data, counted. `TRIM_STATUS` (`1004h`) returns, for a namespace address, whether its pattern writes become deallocates and the bytes deallocated and written since `TRIM_MODE_ON`.
- `trimnt` (IDENT GitHub issue #2, "stopped: error 112" under NT 4.0; the tool is shared by the four drivers): a full volume (`ERROR_DISK_FULL`, 112) is reported as the normal end of the fill, with the free space before and the amount the driver actually deallocated. The tool finds the namespace of the volume (`IOCTL_SCSI_GET_ADDRESS`), asks `TRIM_STATUS` whether it takes it, switches TRIM mode on only on that adapter, writes into a `TRIMNT.TMP` directory (8.3 names, `TRIM0000.TMP` to `TRIMFFFF.TMP`, so FAT under NT 3.1, which has no long names, works too; the earlier `TRIM00000.TMP` failed there with error 123) and fills the last space cluster by cluster. See [TRIM mode and trimnt](#trim-mode-and-trimnt).
- CrystalDiskInfo: the standard INQUIRY data carry `NVMe` as the vendor and the first 16 characters of the model as the product (NVM Express SCSI translation, `stornvme`), so CrystalDiskInfo takes the namespace for NVMe and reads its SMART / health log through `NvmeMini` (it showed none before). The front end on `IRP_MJ_DEVICE_CONTROL` also passes `IOCTL_ATA_PASS_THROUGH` and `IOCTL_IDE_PASS_THROUGH` on to the miniport, as in AHCINT and IDENT. See [Windows 2000/XP/x64 specifics](#windows-2000xpx64-specifics).
- NT family: the driver marks its own service key with `NotInboxDriver = 1` (REG_DWORD) at every start. IDENT 1.3, which turns the in-box `atdisk` and `atapi` off on NT 3.1–4.0, leaves an `atapi` service with that value alone, so this driver copied over `atapi.sys` (with the system disk on it) is not switched off when IDENT is installed next to it (IDENT 1.2 did that; on NT 3.51 the next boot stopped with `0x7B`).
- Windows 9x, an NVMe disk the BIOS also serves through INT 13h (found with SeaBIOS under QEMU): the BIOS sets up I/O queue 1 for itself and leaves the controller running. When Windows keeps an MS-DOS compatibility-mode drive for the disk (see [Known Limitations](#known-limitations)), its accesses go through the BIOS, which rings queue 1's doorbells. That queue was nvment9x's own: the controller ran stale entries of it and completed them to the driver, and with interrupts (3.2 on) Windows 95 stopped with an exception 0E in `SCSIPORT.PDR`. Now nvment9x's I/O queue is queue ID 2 (one more queue pair is asked for in Set Features Number of Queues), and before its reset the driver finds the BIOS's queue 1: in SeaBIOS's controller structure (recognised by the register, doorbell and admin queue addresses it holds), which also says where the BIOS stands in it, or else from the Create I/O Queue commands still in the BIOS's admin queue. After the reset queue 1 is created again on the BIOS's memory and advanced (with commands that fail at once, a READ of namespace 0) to the point the BIOS expects, so the compatibility-mode drive keeps working. If the BIOS had commands outstanding, queue 1 gets a submission queue of the driver whose entries all fail at once, so a BIOS call ends with an error instead of waiting for its timeout (5 s per command in SeaBIOS, and DOS retries). Without the BIOS's queue found, queue 1 is left out (the BIOS's calls then fail after its timeout); with only one queue pair granted, nvment9x uses queue 1 itself as up to 3.2. The NT builds are unchanged.
- Windows 9x: the 9x loader does not clear a driver's uninitialized data (found in IDENT, GitHub pull request #3 there). `DriverEntry` of the 9x build now clears every global it reads before setting it, and the MinGW build of the `.mpd` keeps no uninitialized section (`.bss` goes into `.data`, zeros in the file).
- nvme2k GitHub issues #29 (`0x7E` in `tffsport.sys` after installing nvme2k) and #30 (XP x64 SP2 hangs at boot with nvme2k installed and no NVMe device): checked against NVMENT. NVMENT's INF installs and starts only its own service, and the driver writes only its own `Parameters\PnpInterface` value; `tffsport` (the in-box M-Systems DiskOnChip driver) is not touched. With no NVMe controller `DriverEntry` returns after ScsiPort finds no adapter (PnP), and the non-PnP scan is bounded; XP x64 SP1 and Windows 2000 with NVMENT installed and no NVMe device boot normally. XP x64 SP2 itself was not available for a test.

### 3.2 — 2026-11-02

- XP x64: SMART through `\\.\PhysicalDriveN` (`disk.sys`), which that ScsiPort refused on the disk's PDO; see [Windows 2000/XP/x64 specifics](#windows-2000xpx64-specifics).
- `4K=1`: a namespace of 2 TB or more with 512-byte sectors is shown with 4096-byte blocks, so NT 3.1–4.0, 9x, 2000 and XP x86, which address 32-bit block numbers, reach up to 16 TB of it instead of the first 2 TB. Opt-in, for data namespaces partitioned after the switch; see [Namespaces of 2 TB and more](#namespaces-of-2-tb-and-more).
- Port program `nvmecfg.exe` for Windows NT 3.1–4.0 and 95/98/Me (in `releases\rdc-nvmewin-3.3\NT` and `releases\rdc-nvmewin-3.3\9X`; it also runs on 2000/XP): the list and parameter box of the Device Manager page in a window of its own, for the systems that have no such page. On 9x/Me it edits the `AdapterSettings` of the chosen controller. See [Port program](#port-program-nt-3140-9xme).
- `GET_LOCATION` (`1003h`, signature `NVMENT  `) miniport IOCTL: the controller's PCI location, used by the port program on NT 3.1–4.0.
- A controller whose registers read all ones (pulled, powered off) has its requests returned at once; on by default on NT 3.1 to XP x64, `HOTPLUG=0` turns it off (on 9x only with `HOTPLUG=1`).
- Asynchronous events: an Asynchronous Event Request is kept outstanding (SMART / health warnings, namespace attribute and firmware activation notices); a namespace attached, detached, created or deleted is picked up when the controller reports it, without polling (Windows 2000/XP/x64 are told with `BusChangeDetected`). On by default with the hot-plug check. `HOTPLUG=1` also polls the namespace list every 2 s for controllers without these notices; a namespace that comes back gets its old LUN. See [Hot plug](#hot-plug).
- Administration through the `NvmeMini` pass-through: Get/Set Features, Device Self-test and any Identify or log page always; Format NVM, Sanitize, Namespace Management and Attachment, firmware download and commit and Security Send/Receive with `ADMIN=1`. The completion entry, with the NVMe status, comes back also for a failed command. `nvmecfg /ns` lists, creates, deletes, attaches, detaches and formats namespaces. See [Administration](#administration).
- Namespaces with metadata: protection information only (MS = 8) through PRACT, separate metadata up to 16 bytes per block through a pool page per command (they were skipped before). See [Namespaces with metadata](#namespaces-with-metadata).
- Polling, where no interrupt is used: the first checks follow each other without a pause, then one per microsecond instead of every 10 µs.
- Interrupts on by default on Windows 95/98/Me (`IRQ=1` was needed).
- Host Memory Buffer (NT 3.1 to XP x64), on by default (`HMB=0` off, `HMB=n` at most n MB). See [Host Memory Buffer](#host-memory-buffer).
- APST on by default (`APST=0` off; it was `APST=1` to turn it on); APST off and power state 0 before every shutdown notification.
- Windows 95 "Init Failure" of the cross-compiled 9x build fixed: `HW_INITIALIZATION_DATA` is passed with the 4Ch bytes `SCSIPORT.PDR` accepts (it was 50h).
- The interrupt watchdog and the hot-plug check share one timer; a timer request while one is pending is no longer passed to ScsiPort (the pending one asks again when it runs).

### 3.1 — 2026-10-19

- Device Manager page (**Namespaces** tab, `nvmentpp.dll`) for 2000/XP/x64: namespaces turned off with check boxes instead of `OFF=` typed into the registry; installed by `nvment.inf` and the F6 disks.
- Up to 32 namespaces per controller (8 before) and up to 32 controllers (8 before). Namespace n is LUN n % 8 of target n / 8, so the first eight keep their addresses; NT 3.1–4.0 and 9x, which scan only LUNs 0–7, see all of them. The Command ID carries a 5-bit logical unit index; synchronous admin commands use a fixed ID.
- `OFF=` leaves single namespaces out (by NSID), optionally on one controller only (by its PCI location).
- NT 3.50–4.0: an interrupt the HAL cannot translate (MPS HAL without an MP table entry for the controller) no longer fails the adapter (`0x7B` with the system disk on NVMe); the controller runs with Fast Polling (as AHCINT, GitHub issue #2).
- Namespaces of 2 TB and more: READ CAPACITY(10) reported `FFFFFFFFh`, which the class drivers of NT 3.1–4.0, 9x, 2000 and XP x86 turned into a disk of 0 bytes; they now get `FFFFFFFEh` and see the first 2 TB. XP x64 and Server 2003 SP1 and later still get `FFFFFFFFh` and read the full size with READ CAPACITY(16). `RC16=0/1` overrides.
- READ CAPACITY(16) with an allocation length below 32 bytes returned a data overrun; it now returns the requested part.
- REPORT LUNS lists the namespaces of the addressed target.
- Windows XP x64 / Server 2003 x64: the controller registers are read and written through ScsiPort's exported functions, as in the x86 build. The x64 build used inline accesses without a compiler barrier, so the compiler could move accesses to the queue entries in memory across them (found while looking into a shutdown hang reported on XP x64 with AHCINT; see `TESTS.TXT`).
- A controller whose registers read all ones (powered off or removed) is no longer set up again, and the shutdown notification no longer waits for queued commands or the shutdown status of such a controller: requests fail at once instead of running into timeouts.

### 3.0 — 2026-10-12 (NVMENT)

- Renamed nvme2k to NVMENT: `nvment.sys`, service `NVMENT`, `nvment.inf` / `oemsetup.inf` / `nvment9x.inf`; IOCTL signature `NVMENT  ` (the old `NVME2KDB` is still accepted).
- New source layout shared with AHCINT, IDENT and MMCSDNT: sources in `src\`, build files in `src\2KXP`, `src\NT` and `src\9X`, prebuilt files grouped by target.
- Added Windows 95, 98 and Me support (`nvment9x.mpd`).
- Added LOG SENSE pages for temperature (0Dh), wear (11h) and critical warnings (2Fh, ASC 5Dh).
- Added autonomous power state transitions (`APST=1`).
- Fixed the shutdown notification at system shutdown: ScsiPort now passes `SRB_FUNCTION_SHUTDOWN` to the driver.
- Fixed a failed pass-through command returning an I/O error instead of its sense data (sense data is kept for REQUEST SENSE when auto-sense is off).
- Added TRIM mode flag and APST flag to QUERY_INFO; the `trimnt` tool replaces the old `trim` tool.
- Added version information to the driver files (file properties show 3.0).

### nvme2k 1.5 — 2026-10-07

- Windows NT 3.1, 3.5 and 3.51 support (same binary as NT 4.0) with an own PCI scan; DMA memory taken as EISA on buses without PCI slot information.
- Fast Polling (`IRQ=0`, NT 3.1 default, crash dump / hibernation), a watchdog for lost interrupts, controller reset and recovery.
- Namespaces 1–8 as LUNs with 1024, 2048 and 4096-byte LBA formats.
- VERIFY, UNMAP, START STOP UNIT, MODE SELECT (write cache), REPORT LUNS, range checks, FUA, sense data from NVMe status, VPD B0h/B2h.
- ScsiStopAdapter / ScsiRestartAdapter, hibernation through the dump stack, power IOCTLs.
- `oemsetup.inf` also makes the disk class driver a boot driver; F6 disks for x86 and x64.
- A controller without namespaces presents no LUN (Windows 2000 hung at "Starting up" before).

Earlier versions: see the [nvme2k](https://github.com/techomancer/nvme2k) project.

## Related drivers

The RDC NVMe driver for Windows, AHCINT, IDENT and MMCSDNT are one family: the same ScsiPort miniport design, SCSI translation layer, IOCTL conventions, Fast Polling fallback and TRIM mode, each built from one source tree for every system from Windows 95 and NT 3.1 to XP x64.

| Driver | Storage |
|---|---|
| **AHCINT** | SATA disks and optical drives on AHCI controllers |
| **IDENT** | PATA disks and optical drives, and SATA controllers in IDE mode |
| **MMCSDNT** | SD/SDHC/SDXC cards and MMC/eMMC on SD host controllers (SDHCI) |
| **RDC NVMe driver for Windows** | NVMe SSDs |

## License

This project is licensed under the **3-Clause BSD License**; see the [LICENSE](LICENSE) file. Copyright (c) 2025 Dominik Behr (nvme2k), 2026 ages2001 (NVMENT).

`NVMEWVSD.VXD` and its sources (`src\9X\vsd`, `tests\vsd`), which come from xHCI98, are under the same 3-Clause BSD License as the rest of the tree. Copyright (c) 2026 Retro Driver Consortium. Original author: Yeo Kheng Meng.

**USE AT YOUR OWN RISK.** This driver is experimental and may cause data loss, system instability, or hardware damage. Not recommended for production use.

## Credits

Based on NVMENT by Atakan Gesmeli


- **DominBear (Dominik Behr)** for [nvme2k](https://github.com/techomancer/nvme2k), the project on which NVMENT was based
- Ray Hinchliffe for build contributions and extensive testing of nvme2k
- SweetLow for taking it even further into the realm of insanity aka win9x ([nvme9x](https://github.com/LordOfMice/Tools))
- infuscomus for porting the sibling drivers to x64
- Folks from the Win2kdev Discord and Vogons
- The NVM Express specification authors
- Windows 2000 DDK documentation and the Alpha AXP architecture documentation
- Everyone who thought this was a terrible idea (you were right)

---

**Disclaimer:** This is an unofficial, community-developed driver. Not affiliated with any company or with the NVM Express standards body.
