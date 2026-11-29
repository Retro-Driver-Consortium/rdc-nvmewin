RDC NVMe driver 3.4 hot-plug guest tests
=======================================

The Windows 2000 SP4 x86 and Windows XP SP3 x86 SMP legs install the
driver, check the "NVMe Storage Controller (RDC)" name and nvmewin
service binding, and check the installed SYS against the test SYS and
its 3.4.0.0 file version. The runner also checks DriverVersion when
the guest reports it.

Each leg boots a fresh overlay in each mode. Default (HOTPLUG=1)
checks ordered replay of four held writes, Get Features while a write
is held, PCI disappearance, and the LUN sequence 1/2, 1/0, 1/2.
Write-through (HOTPLUG=2) checks FUA replay with delayed SHST and
Identify across 32 namespaces, plus expiry while the BAR is dark.
Both modes check same-guest return after expiry, refusal to write to
a replacement, and host readback of the original and replacement disks.

Prerequisites
-------------

Use a Windows host with PowerShell 5.1 or newer, Python 3.9 or newer,
and a guestq dispatcher for live runs. The runner uses a headless q35
machine with TCG, SeaBIOS, QMP and COM1. The Windows 2000 leg uses a
floppy kit and Cirrus VGA. The XP leg uses an IDE FAT kit and the
reference guest's Dvorak layout. Use the preinstalled, standalone
QCOW2 bases below. The runner checks both sizes and hashes against
bases.json before creating an overlay.

  w2k   w2kacpi.qcow2   943849472 bytes   Windows 2000 SP4 ACPI
  xp    xp.qcow2       1709047808 bytes   Windows XP SP3 x86

From this directory, the default inputs layout is

  inputs/bases/{w2kacpi,xp}.qcow2
  inputs/release/README.txt, 2KXP/, 9X/, NT/, ...
  inputs/helpers/nvinst.exe
  inputs/helpers/nvprobe.exe
  inputs/fixture/SHA256.json
  inputs/fixture/NVHP.EXE
  inputs/fixture/NVHP.CMD
  inputs/fixture/bin/2KXP/i386/nvmewin.sys
  inputs/fixture/qemu/{qemu-system-x86_64.exe,qemu-img.exe,pc-bios/,...}

The complete 3.4 release tree is verified against its README.txt
manifest on each mode. The kit uses the release INF and property-page
DLL and substitutes the separately built hot-plug SYS. For exact
reproduction, use the archived cxH10 fixture and its SHA256.json.
That manifest covers the driver, probe, batch file and complete QEMU
distribution. Keep NVHP.CMD byte-identical to rig/guest/NVHP.CMD.

To rebuild the guest helpers, use a Windows Driver Kit 7.1 installation
with the x86 tools, API and CRT headers and wnet/i386 libraries.

  powershell -NoProfile -File .\rig\guest\build.ps1 -Kit X:\WinDDK71

The default build directory is out/guest. Use -Out to change it.
Put nvinst.exe and nvprobe.exe in inputs/helpers and NVHP.EXE in
inputs/fixture. A fresh build may have different PE timestamps.

The reference fixture was built from the Windows RDC QEMU 11.1.2
source at ae898f539cf95b79a77d3b574456e04b045bf028. From that QEMU source
tree, apply qemu-nvme-fixture.patch with git apply and rebuild the
x86_64-softmmu target with the Windows MinGW toolchain. Use the
resulting qemu-system-x86_64.exe, qemu-img.exe, runtime DLLs and
pc-bios directory together. The patch implements QEMU_HP_DIR marker
files and the CXH evidence printed by the controller. The separate
QEMU 8.2.2 test patch in ../qemu covers a different fixture.

For a rebuilt fixture, copy rig/guest/NVHP.CMD into the fixture and
create SHA256.json there with forward-slash paths relative to the
fixture root. Hash the test SYS, NVHP.EXE, NVHP.CMD and every file in
the QEMU distribution, including the runtime DLLs and BIOS. From
PowerShell, with the working directory at this README, one way is

  python -B -c "import hashlib,json,pathlib; r=pathlib.Path('inputs/fixture'); a=[r/'bin/2KXP/i386/nvmewin.sys',r/'NVHP.EXE',r/'NVHP.CMD',*(p for p in (r/'qemu').rglob('*') if p.is_file())]; (r/'SHA256.json').write_text(json.dumps({p.relative_to(r).as_posix():hashlib.sha256(p.read_bytes()).hexdigest() for p in a},indent=2),encoding='utf-8')"

Running the legs
----------------

Use these host-only commands to check both modes of each leg.

  powershell -NoProfile -File .\leg.ps1 w2k -DryRun
  powershell -NoProfile -File .\leg.ps1 xp -DryRun

Use -StageOnly in place of -DryRun to build the kits, disposable NVMe
images and system overlays. The two switches are mutually exclusive.
The wrapper accepts -Inputs, -Base, -WorkRoot and -Python, also in
that positional order after the leg name. Defaults are ./inputs
relative to leg.ps1, the selected file in inputs/bases, ./out
relative to leg.ps1, and python on PATH. Use a fresh run directory
on a volume with space for the writable overlays and scratch disks.

For a live leg, stage this directory and inputs in the guestq owner
folder. Set the wrapper command to leg.ps1 and the first argument to
w2k or xp. Pass the paths as additional wrapper arguments when
needed. Submit one Windows job per leg, with one concurrent guest.
The wrapper runs both modes sequentially, using GUESTQ_ID,
GUESTQ_OWNER and the first two ports of GUESTQ_PORTBASE. Reference
queue timeouts were 40 minutes for w2k and 60 minutes for xp.

Expect mode=default passed, mode=write-through passed and exit 0.
COM1 should show CXH INSTALLED MATCH 3.4.0.0 and CXH END OK for
the data probes. Default includes CXH BATCH VERIFIED 4 and
CXH LUNS 1 0. Write-through includes Delayed SHST and Identify
passed for all 32 namespaces. Both modes report Host readback
matched all 64 blocks and the replacement SHA-256.

Host bench
----------

Use a GCC-compatible host C compiler. The bench extracts the recovery
functions from the source being tested and exercises them with a timed
controller double. Run it against the matching hot-plug driver source.

  python -B bench/test-cxh10.py --src X:\driver\src --cc gcc --out out/bench
  python -B bench/test-cxh10.py --src X:\driver\src --cc gcc --out out/bench-9x --w9x

Defaults are the repository src/ directory, CC or gcc on PATH, and
out/bench. On a checkout predating the fix, supply --src explicitly.
Expect exit 0, "32 namespaces, 8000 us admin latency, delayed SHST and
HwResetBus, 672 ms nominal: reattached with one enable", and
"Lost admin CID times out across ticks; one confirmed disable before reissue".

Reference runs
--------------

  nvme34t-cxh-w2k-r12  Windows 2000 SP4, both modes passed (614 s)
  nvme34t-cxh-xp-r9    Windows XP SP3 SMP, both modes passed (1633 s)

Both runs used hpfix/cxH10/SHA256.json from the test lane. SHA-256 values

  manifest               cc63b945e6b8a66436d69a0fe0311ee2858cb8d93d5f58762771d8233d786b2a
  i386/nvmewin.sys       e832dbf0609d13c6c67f823afb1af18b1593e1be8c6f65f66f9de9e21cbbc55d
  NVHP.EXE               7065c2bfe405a62951765bdea9dd43d3ffcce68835c8dab496df540e491f5d4d
  qemu-system-x86_64.exe 9e8cb5cccd4a465a12e7e8eb383d65e659267d14af3c69ccedea1c65eb60e0c9
