RDC NVMe driver for Windows 3.6

This directory contains the built binaries, setup files and floppy tag
files for release 3.6, which brings together 3.5 by ages2001 and the RDC
3.5 branch. Paths below are relative to this directory. Use NT/floppy
for Windows NT 3.1-4.0 installation. The legacy oemsetup.inf uses the
disk1 tag on that media. Folders: WIN9X (Windows 95/98/Me), NT (NT
3.1-4.0), 2KXP (2000/XP/2003, x86 and x64), VISTA7 (Vista/7: the 2KXP
files without the F6 floppy folders).

Windows 9x/Me: the miniport is NVMEWIN.MPD and the INF nvmewin.inf, as
in 3.5 by ages2001 (3.4 and the RDC 3.5 branch: NVMEW9X.MPD).
NVMEWVSD.VXD is built from the 3.6 source and claims the port "nvmewin"
only. Install the miniport and NVMEWVSD.VXD of this folder together.

The 3.6 x64 driver is test-signed with the RDC nvmewin certificate, as in
3.4 (rdc-nvmewin-sha1-test-20000101-to-20391231.cer in 2KXP and VISTA7;
SHA-1, valid 2000-2039, thumbprint
6E0E3CB4C9EF203CD0D3CB0A8A00AC4D83928F58). Windows XP x64 and Server
2003 x64 load it as before. Windows Vista and later x64 require Test
Mode and that certificate. Open an administrator Command Prompt in the
2KXP or VISTA7 directory and run these commands, then restart Windows:

  certutil -addstore Root rdc-nvmewin-sha1-test-20000101-to-20391231.cer
  certutil -addstore TrustedPublisher rdc-nvmewin-sha1-test-20000101-to-20391231.cer
  bcdedit /set testsigning on

The x86 and Windows 9x binaries are unsigned. This release ships without
a catalog (.cat). Alpha was not built. Upgrading from 3.4, from either 3.5 or from
NVMENT: see "Upgrading" in README.md.

Files

2KXP/amd64/nvmewin.sys  98096 bytes  SHA-256 e4c3983f0d0cd4b458f9fac33be9a131f2a73b40c8b1803d55240211f9d14552
  WDK 7.1 BUILD, WNET amd64 free (src/2KXP); test-signed with the RDC nvmewin certificate

2KXP/amd64/nvmewpp.dll  30490 bytes  SHA-256 02138c15f6e37f6df725e40675c71428ac9c96f73a02a5fecd658a913750aa0d
  MinGW-w64 GCC 13 (tools/mkpp.sh)

2KXP/amd64/rdbench.exe  46592 bytes  SHA-256 7d6412e476044c6a303632103287395ffabd5949c04496f931ba4480ecf58672
  MinGW-w64 GCC 13 (tools/mkbench.sh)

2KXP/floppy_amd64/disk1  0 bytes  SHA-256 e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855
  setup file

2KXP/floppy_amd64/nvmewin.inf  6453 bytes  SHA-256 4032b750af5df95c2cf289e9e14ffbadd73f68591212253f41cffb178d3715ff
  setup file

2KXP/floppy_amd64/nvmewin.sys  98096 bytes  SHA-256 e4c3983f0d0cd4b458f9fac33be9a131f2a73b40c8b1803d55240211f9d14552
  WDK 7.1 BUILD, WNET amd64 free (src/2KXP); test-signed with the RDC nvmewin certificate

2KXP/floppy_amd64/nvmewpp.dll  30490 bytes  SHA-256 02138c15f6e37f6df725e40675c71428ac9c96f73a02a5fecd658a913750aa0d
  MinGW-w64 GCC 13 (tools/mkpp.sh)

2KXP/floppy_amd64/txtsetup.oem  2681 bytes  SHA-256 563afa741c8903bbffd25f9820045596bc093c2bf5f0abf6a41323d442d1ecf6
  setup file

2KXP/floppy_i386/disk1  0 bytes  SHA-256 e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855
  setup file

2KXP/floppy_i386/nvmewin.inf  6453 bytes  SHA-256 4032b750af5df95c2cf289e9e14ffbadd73f68591212253f41cffb178d3715ff
  setup file

2KXP/floppy_i386/nvmewin.sys  76288 bytes  SHA-256 0b6729e4afa57e01922a2f27e7b222bfea506301bd424b061e045eed45c017e7
  WDK 7.1 BUILD, WXP x86 free (src/2KXP)

2KXP/floppy_i386/nvmewpp.dll  30450 bytes  SHA-256 f72415aa6c97182cd556ad78227e103e2f01d82afb347c42aa8a6ff055430f45
  MinGW-w64 GCC 13 (tools/mkpp.sh)

2KXP/floppy_i386/txtsetup.oem  2681 bytes  SHA-256 563afa741c8903bbffd25f9820045596bc093c2bf5f0abf6a41323d442d1ecf6
  setup file

2KXP/i386/nvmewin.sys  76288 bytes  SHA-256 0b6729e4afa57e01922a2f27e7b222bfea506301bd424b061e045eed45c017e7
  WDK 7.1 BUILD, WXP x86 free (src/2KXP)

2KXP/i386/nvmewpp.dll  30450 bytes  SHA-256 f72415aa6c97182cd556ad78227e103e2f01d82afb347c42aa8a6ff055430f45
  MinGW-w64 GCC 13 (tools/mkpp.sh)

2KXP/nvmewin.inf  6609 bytes  SHA-256 db1763828d0e7d99de15a27a482d2ff7970223993b836d6d093b490ab22f5c5e
  setup file

2KXP/nvmewin.sys  76288 bytes  SHA-256 0b6729e4afa57e01922a2f27e7b222bfea506301bd424b061e045eed45c017e7
  WDK 7.1 BUILD, WXP x86 free (src/2KXP)

2KXP/nvmewpp.dll  30450 bytes  SHA-256 f72415aa6c97182cd556ad78227e103e2f01d82afb347c42aa8a6ff055430f45
  MinGW-w64 GCC 13 (tools/mkpp.sh)

2KXP/rdbench.exe  50688 bytes  SHA-256 c9973eb9106dc5f46962665e454f97f7593607603fbed2a13cf4db4f5ad49afe
  MinGW-w64 GCC 13 (tools/mkbench.sh)

2KXP/rdc-nvmewin-sha1-test-20000101-to-20391231.cer  918 bytes  SHA-256 d097c7f5897696d001d37e2a3c30d6b154746fc7f701faa0934b9b7e37e62ffb
  test certificate (RDC nvmewin, as in 3.4)

NT/floppy/disk1  31 bytes  SHA-256 7ae2cfae970bba724268e17bef18b98130ded705112b5689b66f761b0dc57323
  setup file

NT/floppy/nvmewin.sys  62464 bytes  SHA-256 d3abdd68a972df3fd5a398d6d7c21e1d3c945b971de6d1127e0e0edb8098754a
  WDK 7.1 x86 compiler and linker with the NT 4.0 DDK import libraries (src/NT)

NT/floppy/oemsetup.inf  20150 bytes  SHA-256 9743c10a1578857c60babaf369d0be8ff237fc0b399ec516e8980e980be493b4
  setup file

NT/floppy/txtsetup.oem  3897 bytes  SHA-256 929809d06f706d2217bbf473835fba2a52c2f9680c6f60bd0e2c947f6fe37380
  setup file

NT/nvmecfg.exe  48986 bytes  SHA-256 eec75ee2668c56eb37aaa40316e96e32b88b2d8cc369d22ef9a9295cc3ed9e53
  MinGW-w64 GCC 13 (tools/mkcfg.sh)

NT/nvmewin.sys  62464 bytes  SHA-256 d3abdd68a972df3fd5a398d6d7c21e1d3c945b971de6d1127e0e0edb8098754a
  WDK 7.1 x86 compiler and linker with the NT 4.0 DDK import libraries (src/NT)

NT/oemsetup.inf  20150 bytes  SHA-256 9743c10a1578857c60babaf369d0be8ff237fc0b399ec516e8980e980be493b4
  setup file

NT/rdbench.exe  50688 bytes  SHA-256 c9973eb9106dc5f46962665e454f97f7593607603fbed2a13cf4db4f5ad49afe
  MinGW-w64 GCC 13 (tools/mkbench.sh)

VISTA7/amd64/nvmewin.sys  98096 bytes  SHA-256 e4c3983f0d0cd4b458f9fac33be9a131f2a73b40c8b1803d55240211f9d14552
  WDK 7.1 BUILD, WNET amd64 free (src/2KXP); test-signed with the RDC nvmewin certificate

VISTA7/amd64/nvmewpp.dll  30490 bytes  SHA-256 02138c15f6e37f6df725e40675c71428ac9c96f73a02a5fecd658a913750aa0d
  MinGW-w64 GCC 13 (tools/mkpp.sh)

VISTA7/amd64/rdbench.exe  46592 bytes  SHA-256 7d6412e476044c6a303632103287395ffabd5949c04496f931ba4480ecf58672
  MinGW-w64 GCC 13 (tools/mkbench.sh)

VISTA7/i386/nvmewin.sys  76288 bytes  SHA-256 0b6729e4afa57e01922a2f27e7b222bfea506301bd424b061e045eed45c017e7
  WDK 7.1 BUILD, WXP x86 free (src/2KXP)

VISTA7/i386/nvmewpp.dll  30450 bytes  SHA-256 f72415aa6c97182cd556ad78227e103e2f01d82afb347c42aa8a6ff055430f45
  MinGW-w64 GCC 13 (tools/mkpp.sh)

VISTA7/nvmewin.inf  6609 bytes  SHA-256 db1763828d0e7d99de15a27a482d2ff7970223993b836d6d093b490ab22f5c5e
  setup file

VISTA7/nvmewin.sys  76288 bytes  SHA-256 0b6729e4afa57e01922a2f27e7b222bfea506301bd424b061e045eed45c017e7
  WDK 7.1 BUILD, WXP x86 free (src/2KXP)

VISTA7/nvmewpp.dll  30450 bytes  SHA-256 f72415aa6c97182cd556ad78227e103e2f01d82afb347c42aa8a6ff055430f45
  MinGW-w64 GCC 13 (tools/mkpp.sh)

VISTA7/rdbench.exe  50688 bytes  SHA-256 c9973eb9106dc5f46962665e454f97f7593607603fbed2a13cf4db4f5ad49afe
  MinGW-w64 GCC 13 (tools/mkbench.sh)

VISTA7/rdc-nvmewin-sha1-test-20000101-to-20391231.cer  918 bytes  SHA-256 d097c7f5897696d001d37e2a3c30d6b154746fc7f701faa0934b9b7e37e62ffb
  test certificate (RDC nvmewin, as in 3.4)

WIN9X/nvmecfg.exe  48986 bytes  SHA-256 eec75ee2668c56eb37aaa40316e96e32b88b2d8cc369d22ef9a9295cc3ed9e53
  MinGW-w64 GCC 13 (tools/mkcfg.sh)

WIN9X/nvmewin.inf  2011 bytes  SHA-256 3743fa26bf35b02acd1510610a920deac519378909dc0b5547452fe4948ad2c3
  setup file

WIN9X/NVMEWIN.MPD  109056 bytes  SHA-256 0508f8e84b2a3c2d9a82316ea84922ca2d10f99c0547d47eb7ee05633ccdd1c4
  WDK 7.1 compiler and linker, Windows 95 DDK MASTER.MK and ScsiPort library (src/9X)

WIN9X/NVMEWVSD.VXD  13463 bytes  SHA-256 ba3add53ea166b1ffc864a90309651f27d7179bb08d007eeb3f38ab8a0760840
  Open Watcom 2 and Windows 98 SE DDK LINK 5.12 (src/9X/vsd/build.cmd), built from source
