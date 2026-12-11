RDC NVMe driver for Windows 3.5

This directory contains the built binaries, setup files and floppy tag
files for release 3.5 (built on 3.4). Paths below are relative to this
directory. Use NT/floppy for Windows NT 3.1-4.0 installation. The legacy
oemsetup.inf uses the disk1 tag on that media. Folders: WIN9X (Windows
95/98/Me), NT (NT 3.1-4.0), 2KXP (2000/XP/2003, x86 and x64), VISTA7
(Vista/7: the 2KXP files without the F6 floppy folders).

Windows 9x/Me: the miniport is now NVMEWIN.MPD and the INF nvmewin.inf
(3.4: NVMEW9X.MPD, nvmew9x.inf). NVMEWVSD.VXD is the 3.4 VSD with its
port-name claim changed from "nvmew9x" to "nvmewin" (same length, no
other byte changed).

The 3.5 x64 driver is test-signed with the ages2001 test certificate
(2KXP/ages2001test.cer, the same file in VISTA7, SHA-1). Windows XP x64
and Server 2003 x64 load it as before. Windows Vista and later x64 require Test Mode and that
certificate:

  certutil -addstore Root ages2001test.cer
  certutil -addstore TrustedPublisher ages2001test.cer
  bcdedit /set testsigning on

The x86 and Windows 9x binaries are unsigned. This release ships without
a catalog (.cat). Alpha was not built.

Files

2KXP/ages2001test.cer  854 bytes  SHA-256 90676ede6a4fc322b9841e77b2a0b683647d1fffd2b9f3347b0131a382cedae4
  test certificate (ages2001)

2KXP/amd64/nvmewin.sys  93744 bytes  SHA-256 b518883c4b89307f50cd453153188aeac2f01067afa12b3a082d7427f9457d73
  MinGW-w64 GCC 13 cross build (mkdrv)

2KXP/amd64/nvmewpp.dll  29871 bytes  SHA-256 e4f2e5a814aa2b00b3c23600d0920eb37cc04dcf255c85a8a4d981d54f4293b9
  MinGW-w64 GCC 13 (tools/mkpp.sh)

2KXP/amd64/rdbench.exe  44032 bytes  SHA-256 a757e081fcac29d1d1cfe93ce71d7f7efa537dc51b418a6961d4fb22d95c5e28
  MinGW-w64 GCC 13 (tools/mkbench.sh)

2KXP/floppy_amd64/disk1  0 bytes  SHA-256 e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855
  setup file

2KXP/floppy_amd64/nvmewin.inf  6438 bytes  SHA-256 ed2e783199394ebab74d33ca3f4087ea284248d3fe5069952ea1fd735d2117ed
  setup file

2KXP/floppy_amd64/nvmewin.sys  93744 bytes  SHA-256 b518883c4b89307f50cd453153188aeac2f01067afa12b3a082d7427f9457d73
  MinGW-w64 GCC 13 cross build (mkdrv)

2KXP/floppy_amd64/nvmewpp.dll  29871 bytes  SHA-256 e4f2e5a814aa2b00b3c23600d0920eb37cc04dcf255c85a8a4d981d54f4293b9
  MinGW-w64 GCC 13 (tools/mkpp.sh)

2KXP/floppy_amd64/txtsetup.oem  2681 bytes  SHA-256 563afa741c8903bbffd25f9820045596bc093c2bf5f0abf6a41323d442d1ecf6
  setup file

2KXP/floppy_i386/disk1  0 bytes  SHA-256 e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855
  setup file

2KXP/floppy_i386/nvmewin.inf  6438 bytes  SHA-256 ed2e783199394ebab74d33ca3f4087ea284248d3fe5069952ea1fd735d2117ed
  setup file

2KXP/floppy_i386/nvmewin.sys  95232 bytes  SHA-256 09ab6ae34f3b1cceb30d57ffd3ad036509dc57c0f4c1850e68ddcd882462261f
  MinGW-w64 GCC 13 cross build (mkdrv)

2KXP/floppy_i386/nvmewpp.dll  29831 bytes  SHA-256 8363715f47033811e3c378a4c29e45a298954287a8f823e487bfcf07355d60e8
  MinGW-w64 GCC 13 (tools/mkpp.sh)

2KXP/floppy_i386/txtsetup.oem  2681 bytes  SHA-256 563afa741c8903bbffd25f9820045596bc093c2bf5f0abf6a41323d442d1ecf6
  setup file

2KXP/i386/nvmewin.sys  95232 bytes  SHA-256 09ab6ae34f3b1cceb30d57ffd3ad036509dc57c0f4c1850e68ddcd882462261f
  MinGW-w64 GCC 13 cross build (mkdrv)

2KXP/i386/nvmewpp.dll  29831 bytes  SHA-256 8363715f47033811e3c378a4c29e45a298954287a8f823e487bfcf07355d60e8
  MinGW-w64 GCC 13 (tools/mkpp.sh)

2KXP/nvmewin.inf  6594 bytes  SHA-256 0f1f05750687ee852df0f037638d1a5cd5b0fcfdb8857b98cb4cd34137df89bc
  setup file

2KXP/nvmewin.sys  95232 bytes  SHA-256 09ab6ae34f3b1cceb30d57ffd3ad036509dc57c0f4c1850e68ddcd882462261f
  MinGW-w64 GCC 13 cross build (mkdrv)

2KXP/nvmewpp.dll  29831 bytes  SHA-256 8363715f47033811e3c378a4c29e45a298954287a8f823e487bfcf07355d60e8
  MinGW-w64 GCC 13 (tools/mkpp.sh)

2KXP/rdbench.exe  49152 bytes  SHA-256 8a55bf5ab633f0c29532aab20de78e614b54101f5c54f546d508dac136ca6bed
  MinGW-w64 GCC 13 (tools/mkbench.sh)

NT/floppy/disk1  31 bytes  SHA-256 7ae2cfae970bba724268e17bef18b98130ded705112b5689b66f761b0dc57323
  setup file

NT/floppy/nvmewin.sys  94208 bytes  SHA-256 e5d66b4413ba779bd069a856b3f9ff59e0019d400fe424aa3654ce77493724e3
  MinGW-w64 GCC 13 cross build (mkdrv)

NT/floppy/oemsetup.inf  20150 bytes  SHA-256 9743c10a1578857c60babaf369d0be8ff237fc0b399ec516e8980e980be493b4
  setup file

NT/floppy/txtsetup.oem  3897 bytes  SHA-256 929809d06f706d2217bbf473835fba2a52c2f9680c6f60bd0e2c947f6fe37380
  setup file

NT/nvmecfg.exe  29126 bytes  SHA-256 c8fa8774ef679c6c3d09cb8dbe3a3ca7ae0e38a713bb79e12aa4fd32ecfdaa31
  MinGW-w64 GCC 13 (tools/mkcfg.sh)

NT/nvmewin.sys  94208 bytes  SHA-256 e5d66b4413ba779bd069a856b3f9ff59e0019d400fe424aa3654ce77493724e3
  MinGW-w64 GCC 13 cross build (mkdrv)

NT/oemsetup.inf  20150 bytes  SHA-256 9743c10a1578857c60babaf369d0be8ff237fc0b399ec516e8980e980be493b4
  setup file

NT/rdbench.exe  49152 bytes  SHA-256 8a55bf5ab633f0c29532aab20de78e614b54101f5c54f546d508dac136ca6bed
  MinGW-w64 GCC 13 (tools/mkbench.sh)

VISTA7/ages2001test.cer  854 bytes  SHA-256 90676ede6a4fc322b9841e77b2a0b683647d1fffd2b9f3347b0131a382cedae4
  test certificate (ages2001)

VISTA7/amd64/nvmewin.sys  93744 bytes  SHA-256 b518883c4b89307f50cd453153188aeac2f01067afa12b3a082d7427f9457d73
  MinGW-w64 GCC 13 cross build (mkdrv)

VISTA7/amd64/nvmewpp.dll  29871 bytes  SHA-256 e4f2e5a814aa2b00b3c23600d0920eb37cc04dcf255c85a8a4d981d54f4293b9
  MinGW-w64 GCC 13 (tools/mkpp.sh)

VISTA7/amd64/rdbench.exe  44032 bytes  SHA-256 a757e081fcac29d1d1cfe93ce71d7f7efa537dc51b418a6961d4fb22d95c5e28
  MinGW-w64 GCC 13 (tools/mkbench.sh)

VISTA7/i386/nvmewin.sys  95232 bytes  SHA-256 09ab6ae34f3b1cceb30d57ffd3ad036509dc57c0f4c1850e68ddcd882462261f
  MinGW-w64 GCC 13 cross build (mkdrv)

VISTA7/i386/nvmewpp.dll  29831 bytes  SHA-256 8363715f47033811e3c378a4c29e45a298954287a8f823e487bfcf07355d60e8
  MinGW-w64 GCC 13 (tools/mkpp.sh)

VISTA7/nvmewin.inf  6594 bytes  SHA-256 0f1f05750687ee852df0f037638d1a5cd5b0fcfdb8857b98cb4cd34137df89bc
  setup file

VISTA7/nvmewin.sys  95232 bytes  SHA-256 09ab6ae34f3b1cceb30d57ffd3ad036509dc57c0f4c1850e68ddcd882462261f
  MinGW-w64 GCC 13 cross build (mkdrv)

VISTA7/nvmewpp.dll  29831 bytes  SHA-256 8363715f47033811e3c378a4c29e45a298954287a8f823e487bfcf07355d60e8
  MinGW-w64 GCC 13 (tools/mkpp.sh)

VISTA7/rdbench.exe  49152 bytes  SHA-256 8a55bf5ab633f0c29532aab20de78e614b54101f5c54f546d508dac136ca6bed
  MinGW-w64 GCC 13 (tools/mkbench.sh)

WIN9X/NVMEWIN.MPD  86016 bytes  SHA-256 cee56f038ed6a93488fb2610014a7ed17cdcc8a1793ac0daf450a0f46d4ef0cb
  MinGW-w64 GCC 13 cross build (mkdrv, 9x)

WIN9X/NVMEWVSD.VXD  6915 bytes  SHA-256 4051f20c4527099b360897c24354fee1060c6db642bfd708d2768eb19e25d63b
  3.4 VSD (Open Watcom 2, Windows 98 SE DDK LINK 5.12), claim string patched

WIN9X/nvmecfg.exe  29126 bytes  SHA-256 c8fa8774ef679c6c3d09cb8dbe3a3ca7ae0e38a713bb79e12aa4fd32ecfdaa31
  MinGW-w64 GCC 13 (tools/mkcfg.sh)

WIN9X/nvmewin.inf  1996 bytes  SHA-256 bd22b12e7d51df649de523b1b7765d4650d4ec61448446e795daad8e471d4cef
  setup file
