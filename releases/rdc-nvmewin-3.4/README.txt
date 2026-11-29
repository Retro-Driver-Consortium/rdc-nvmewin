RDC NVMe driver for Windows 3.4

This directory contains the built binaries, setup files and floppy tag
files for release 3.4. Paths below are relative to this directory.
Use NT/floppy for Windows NT 3.1-4.0 installation. The legacy
oemsetup.inf uses the disk1 tag on that media.

The 3.4 x64 driver is test-signed with the RDC nvmewin certificate. The
certificate is self-signed, uses SHA-1 and expires on 2039-12-31.
The x86 and Windows 9x binaries are unsigned. This release ships without
a catalog (.cat).

Windows XP x64 and Server 2003 x64 load the driver as before.
Windows Vista and later x64 require Test Mode and the bundled certificate.
Open an administrator Command Prompt in the release's 2KXP directory and
run these commands, then restart Windows.

  certutil -addstore Root rdc-nvmewin-sha1-test-20000101-to-20391231.cer
  certutil -addstore TrustedPublisher rdc-nvmewin-sha1-test-20000101-to-20391231.cer
  bcdedit /set testsigning on

Alpha was not built because an Alpha toolchain was unavailable. The
2KXP GUI INF supports a separately built 2KXP/alpha/nvmewin.sys
(Windows 2000 RC1 DDK and Alpha Visual C++).

Binary toolchains

2KXP/amd64/nvmewin.sys  WDK 7.1 BUILD, WNET amd64 free
2KXP/amd64/nvmewpp.dll  MinGW-w64 GCC 13 (Ubuntu 26.04 WSL, tools/mkpp.sh)
2KXP/floppy_amd64/nvmewin.sys  WDK 7.1 BUILD, WNET amd64 free (copy of 2KXP/amd64/nvmewin.sys)
2KXP/floppy_amd64/nvmewpp.dll  MinGW-w64 GCC 13 (Ubuntu 26.04 WSL, tools/mkpp.sh) (copy of 2KXP/amd64/nvmewpp.dll)
2KXP/floppy_i386/nvmewin.sys  WDK 7.1 BUILD, WXP x86 free (copy of 2KXP/i386/nvmewin.sys)
2KXP/floppy_i386/nvmewpp.dll  MinGW-w64 GCC 13 (Ubuntu 26.04 WSL, tools/mkpp.sh) (copy of 2KXP/i386/nvmewpp.dll)
2KXP/i386/nvmewin.sys  WDK 7.1 BUILD, WXP x86 free
2KXP/i386/nvmewpp.dll  MinGW-w64 GCC 13 (Ubuntu 26.04 WSL, tools/mkpp.sh)
2KXP/nvmewin.sys  WDK 7.1 BUILD, WXP x86 free (copy of 2KXP/i386/nvmewin.sys)
2KXP/nvmewpp.dll  MinGW-w64 GCC 13 (Ubuntu 26.04 WSL, tools/mkpp.sh) (copy of 2KXP/i386/nvmewpp.dll)
9X/nvmecfg.exe  MinGW-w64 GCC 13 (Ubuntu 26.04 WSL, tools/mkcfg.sh)
9X/NVMEW9X.MPD  WDK 7.1 compiler/linker and Windows 95 DDK MASTER.MK and ScsiPort library
9X/NVMEWVSD.VXD  Open Watcom 2 and Windows 98 SE DDK LINK 5.12
NT/floppy/nvmewin.sys  WDK 7.1 x86 compiler/linker and NT 4.0 DDK import libraries (copy of NT/nvmewin.sys)
NT/nvmecfg.exe  MinGW-w64 GCC 13 (Ubuntu 26.04 WSL, tools/mkcfg.sh) (copy of 9X/nvmecfg.exe)
NT/nvmewin.sys  WDK 7.1 x86 compiler/linker and NT 4.0 DDK import libraries

Release file list

Path                                   Bytes  SHA-256
2KXP/amd64/nvmewin.sys                73008  b26c878b48fe80a3d42fe011ba17d1d8198ee5c1849b618f67946ed83f9060b3
2KXP/amd64/nvmewpp.dll                30490  6b3403d240c0c0a2a1c672b89d14f97aea1a1aae755924258da1b1d18e78e887
2KXP/floppy_amd64/disk1                   0  e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855
2KXP/floppy_amd64/nvmewin.inf          6438  4bab3a3d3ec79eb145ce6fd9a46f6135f88a0c13ddfb1344ecc5caa9d3d18a17
2KXP/floppy_amd64/nvmewin.sys         73008  b26c878b48fe80a3d42fe011ba17d1d8198ee5c1849b618f67946ed83f9060b3
2KXP/floppy_amd64/nvmewpp.dll         30490  6b3403d240c0c0a2a1c672b89d14f97aea1a1aae755924258da1b1d18e78e887
2KXP/floppy_amd64/txtsetup.oem         2681  563afa741c8903bbffd25f9820045596bc093c2bf5f0abf6a41323d442d1ecf6
2KXP/floppy_i386/disk1                    0  e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855
2KXP/floppy_i386/nvmewin.inf           6438  4bab3a3d3ec79eb145ce6fd9a46f6135f88a0c13ddfb1344ecc5caa9d3d18a17
2KXP/floppy_i386/nvmewin.sys          58880  003259e82e8712c2ed142c7dbe262ca72ef5665bae0f0ed1567ba7d15804c698
2KXP/floppy_i386/nvmewpp.dll          30450  278bf74b08b255f28427857f44fb4f3d5963bad8ec337f99e86e2c247f9145c1
2KXP/floppy_i386/txtsetup.oem          2681  563afa741c8903bbffd25f9820045596bc093c2bf5f0abf6a41323d442d1ecf6
2KXP/i386/nvmewin.sys                 58880  003259e82e8712c2ed142c7dbe262ca72ef5665bae0f0ed1567ba7d15804c698
2KXP/i386/nvmewpp.dll                 30450  278bf74b08b255f28427857f44fb4f3d5963bad8ec337f99e86e2c247f9145c1
2KXP/nvmewin.inf                       6594  6340400734e4ad9e342c651de6c7c2a53c6f92dd97cc2446bd57836dae82f1c4
2KXP/nvmewin.sys                      58880  003259e82e8712c2ed142c7dbe262ca72ef5665bae0f0ed1567ba7d15804c698
2KXP/nvmewpp.dll                      30450  278bf74b08b255f28427857f44fb4f3d5963bad8ec337f99e86e2c247f9145c1
2KXP/rdc-nvmewin-sha1-test-20000101-to-20391231.cer    918  d097c7f5897696d001d37e2a3c30d6b154746fc7f701faa0934b9b7e37e62ffb
9X/nvmecfg.exe                        29853  6b93c6a5592c2294f244a262538d41395c5b110d34b884e8f036976d9d77bfc2
9X/nvmew9x.inf                         1996  1d0ccae28e20693feb7ef4542f734770b447ca19ecdd2156ec09b4493f5b49ba
9X/NVMEW9X.MPD                        92672  34d902efe5191add355b7851b5d2098d07ec9326259ce00c28e1991fe6828683
9X/NVMEWVSD.VXD                        6915  2b47e65368d8b240a1efb21637da99860c313a80c6360927f72307c93fdcabe4
NT/floppy/disk1                          31  7ae2cfae970bba724268e17bef18b98130ded705112b5689b66f761b0dc57323
NT/floppy/nvmewin.sys                 55808  2c780f18349eb20c8aa87a773ba8f5ebe71f4600a644478eec09d517d697deac
NT/floppy/oemsetup.inf                19552  0af69eddb999a91aaf64cc7b18937e402e793c37bd1f17b59cd06f052f35a6a1
NT/floppy/txtsetup.oem                 3897  929809d06f706d2217bbf473835fba2a52c2f9680c6f60bd0e2c947f6fe37380
NT/nvmecfg.exe                        29853  6b93c6a5592c2294f244a262538d41395c5b110d34b884e8f036976d9d77bfc2
NT/nvmewin.sys                        55808  2c780f18349eb20c8aa87a773ba8f5ebe71f4600a644478eec09d517d697deac
NT/oemsetup.inf                       19552  0af69eddb999a91aaf64cc7b18937e402e793c37bd1f17b59cd06f052f35a6a1

3.4 changes (2026-11-29)

New

- Windows 98 SE and Me: NVMEWVSD.VXD passes requests up to 2 MiB whole.
- NVMEWVSD.VXD should increase transfer speed about 5x, from 200+ MB/s to 1000+ MB/s.
- Hot plug: holds I/O on link loss and replays eligible requests in order if the same powered drive returns within a nominal three seconds.
- Windows 98 SE and Me: held I/O fails within a bounded time if the link stays down. The same drive can resume I/O when it returns.
- Drive identity: checks the controller model and serial and the namespace geometry, format, protection, NGUID and EUI64 before resuming I/O.
- Incomplete identification: leaves the adapter stopped for retry against its saved identity without treating the drive as a replacement.
- Confirmed replacement: a different drive is refused before I/O queues are created.
- Re-created namespaces: a namespace with a new identity gets a new LUN, even if its NSID is reused.
- Setup: shows NVMe Storage Controller (RDC) on every target.
- Product name: renamed to RDC NVMe driver for Windows.
- Windows NT family: the driver and service are now named nvmewin.
- Windows 9x: the miniport is now NVMEW9X.MPD.
- Windows 2000, XP and Server 2003: the Device Manager property page is now nvmewpp.dll.
- Write-through: FUA=1 enables Force Unit Access for ordinary writes on controllers with a volatile write cache and preserves normal queueing.
- HOTPLUG=2 adds serial I/O with Force Unit Access for ordinary writes on controllers with a volatile write cache.

Changed

- x64: ships with a test signature from the RDC nvmewin certificate. Windows Vista and later x64 require the certificate and Test Mode.
- Windows 95, 98 and Me: hot plug is on by default.
- Fast Polling: the timer also polls for ten seconds after the switch to catch pending admin completions.
- Fast Polling: drains leftover I/O after switching to Fast Polling at every hot-plug level.
- PRP lists: each entry must cover a physically contiguous run, and later entries must start on a page boundary.
- Windows 9x: if a PRP list cannot describe a buffer, the 128 KiB bounce buffer accepts it only if it is verified linear and fits.
- Controller reset: clears the admin queue registers after disabling the controller.
- Windows 9x: the INF (nvmew9x.inf) installs NVMEWVSD.VXD beside the miniport in IOSUBSYS.
- VSD license: NVMENTVS (now NVMEWVSD), its sources and tests use the 3-Clause BSD License.
- Version number: nvmever.h supplies the shared miniport and VSD version.
- HOTPLUG=1 adds namespace polling while the queues are idle.
- HOTPLUG=0 disables hold/replay and asynchronous events.
- Cache shutdown: recovery gives a responding controller a bounded wait to flush its cache before reset.
- PCI configuration: after a link reset, recovery restores cleared BARs and command bits when the saved PCI identity matches. The DMA fence can clear bus mastering through configuration space after a BAR relocation.
- Offline recovery: retries with capped backoff.
- Replay: superseded writes are skipped.
- ScsiPort bus reset: cancels replay and returns tracked requests.
- Windows XP and XP x64: documented legacy BIOS setup and first-boot troubleshooting.
- Release media: packaged the 3.4 setup and F6 floppy files.
- 3.3 archive: preserved the shipped media, including the original 9x miniport.

Fixed

- Reset and Fast Polling: give up on the first all-ones controller read.
- Asynchronous events: the driver reads the event log page without waiting.

All 15 reruns on 64a5d6e passed on the shipping files. TESTS.TXT in the source repository records these results and the previous 3.4 results (013b297). NT 3.51 and NT 4.0 results are informational. Windows 95 beta results are historical and used an earlier MPD.

Release prepared by Yeo Kheng Meng (@yeokm1) for the Retro Driver Consortium.
