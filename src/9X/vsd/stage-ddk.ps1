#Requires -Version 4.0
<#
stage-ddk.ps1 [-Root <DDK>] - find the Windows 98 SE DDK files NVMEWVSD.VXD
is compiled against and linked with, hold each to its SHA-256, and copy them
under the names the sources include into obj\ beside this script (xHCI98's
design record 30, section 6.2):

  BASEDEF.H, SGD.H, BLOCKDEV.H, IOR.H, ISP.H, AEP.H, ILB.H, DRP.H
                          -> obj\inc\basedef.h ... drp.h
  IOP.H, DCB.H            -> obj\inc\iop.h, dcb.h
  LINK.EXE (5.12), MSPDB50.DLL -> obj\bin\link.exe, mspdb50.dll

-Root, else DDK98, else C:\98DDK: the Windows 98 SE DDK, either installed
(inc\win98\*.H, src\block\inc\IOP.H and DCB.H, bin\LINK.EXE and
MSPDB50.DLL) or extracted from its cabinets with their flattened member
names (incs\INC_WIN98_*.H or all\INCS_DDK\, all\BLCK_DDK\SRC_BLOCK_INC_*.H,
all\BINS_DDK\BIN_LINK.EXE and BIN_MSPDB50.DLL). Nothing of the DDK is
tracked, and nothing staged here reaches the package.

Two changes are made to the staged copies of the headers, never to the
DDK: everything from the first Ctrl-Z (end-of-file mark) on is cut, since
Open Watcom reads past it; and AEP.H's three "} AEP_x; *PAEP_x;" typedef
tails, which define an implicit-int global in every object, become
"} AEP_x, *PAEP_x;". The second must match exactly three times or the
staging fails.

Exit code 0 = staged; 1 = a file missing or at another hash.

Copyright (c) 2026 Retro Driver Consortium. Original author: Yeo Kheng Meng.
SPDX-License-Identifier: BSD-3-Clause; see LICENSE at the top of the repository.
Adapted from xHCI98 3.6.0.0 (https://github.com/yeokm1/xhci98,
src/vsd/stage-ddk.ps1, commit 044021d0178de83f8c6b0818bc3aa1ecc10cc2f5):
the hashes are written here (xHCI98 reads them from its
docs\references\README.md, whose values they are), and the installed
layout is read as well as the flattened one.
#>
param([string]$Root = "")
$ErrorActionPreference = 'Stop'

$here = Split-Path -Parent $MyInvocation.MyCommand.Path
if ($Root -eq '') {
    if ($env:DDK98) { $Root = $env:DDK98 } else { $Root = 'C:\98DDK' }
}

# Each file: its places (installed, then flattened), the staged name, its
# SHA-256, and whether it is a header (mended) or a tool (copied).
$want = @(
    @{ Paths = @('inc\win98\BASEDEF.H', 'incs\INC_WIN98_BASEDEF.H', 'all\INCS_DDK\INC_WIN98_BASEDEF.H'); To = 'inc\basedef.h'; Header = $true;
       Sha = '4ec05ef035f0b0d6b3c6effa727122c5ee38ad54e9e1b7b0fec7d8659bdb27ce' },
    @{ Paths = @('inc\win98\SGD.H', 'incs\INC_WIN98_SGD.H', 'all\INCS_DDK\INC_WIN98_SGD.H'); To = 'inc\sgd.h'; Header = $true;
       Sha = '8c3eed175aebc0f6cf8b800fd7ac65077c981db977d11abeac7de277fecdddf8' },
    @{ Paths = @('inc\win98\BLOCKDEV.H', 'incs\INC_WIN98_BLOCKDEV.H', 'all\INCS_DDK\INC_WIN98_BLOCKDEV.H'); To = 'inc\blockdev.h'; Header = $true;
       Sha = '541ee548bf0481a0643ba92c8f25daf04000a3e612bc15998b35bdee162574fb' },
    @{ Paths = @('inc\win98\IOR.H', 'incs\INC_WIN98_IOR.H', 'all\INCS_DDK\INC_WIN98_IOR.H'); To = 'inc\ior.h'; Header = $true;
       Sha = 'bd5160bb960fa2ec02fbec268da724b4096c91d0f9e0607256591052f2dac10a' },
    @{ Paths = @('inc\win98\ISP.H', 'incs\INC_WIN98_ISP.H', 'all\INCS_DDK\INC_WIN98_ISP.H'); To = 'inc\isp.h'; Header = $true;
       Sha = '89f58d26bcb9155f01fd209a730ea618cfea0a0166cb1a7aee6e49cdcba30971' },
    @{ Paths = @('inc\win98\AEP.H', 'incs\INC_WIN98_AEP.H', 'all\INCS_DDK\INC_WIN98_AEP.H'); To = 'inc\aep.h'; Header = $true;
       Sha = '3c2738f4d5148d343c6d507f778582e8895f0983142be3f5b6964900eea2de87' },
    @{ Paths = @('inc\win98\ILB.H', 'incs\INC_WIN98_ILB.H', 'all\INCS_DDK\INC_WIN98_ILB.H'); To = 'inc\ilb.h'; Header = $true;
       Sha = 'c66a71ab9d38cdc19c9a61bd855443f46bc6ec0e667b89bae95ee49d3c1c30da' },
    @{ Paths = @('inc\win98\DRP.H', 'incs\INC_WIN98_DRP.H', 'all\INCS_DDK\INC_WIN98_DRP.H'); To = 'inc\drp.h'; Header = $true;
       Sha = '9d2e497f2e479f13d318e96bc80c62524e51fae983e9a6ea935c71a731afe484' },
    @{ Paths = @('src\block\inc\IOP.H', 'all\BLCK_DDK\SRC_BLOCK_INC_IOP.H'); To = 'inc\iop.h'; Header = $true;
       Sha = 'f109eb5933d8baa66bf1090273f4e1504361b1d679cfd50a3ff7dee7ac6c2900' },
    @{ Paths = @('src\block\inc\DCB.H', 'all\BLCK_DDK\SRC_BLOCK_INC_DCB.H'); To = 'inc\dcb.h'; Header = $true;
       Sha = '50933f200fc02c042b8ee55ed89ae9440bc1d75654a56e5391f6eee7cea73d04' },
    @{ Paths = @('bin\LINK.EXE', 'all\BINS_DDK\BIN_LINK.EXE'); To = 'bin\link.exe'; Header = $false;
       Sha = '62a80af374052f78c82d7e1407b662646fc80425aa38b63ea6d67ee0ff3cd259' },
    @{ Paths = @('bin\MSPDB50.DLL', 'all\BINS_DDK\BIN_MSPDB50.DLL'); To = 'bin\mspdb50.dll'; Header = $false;
       Sha = '30ba958542770c0b4ccc6171ad9ce28ca8c2f2a61df5058f1cfdab122ee245e1' }
)

function Fail([string]$why) {
    Write-Output "ERROR: $why"
    Write-Output '       NVMEWVSD.VXD needs the Windows 98 SE DDK (DDK98 or -Root names it).'
    exit 1
}

$obj = Join-Path $here 'obj'
foreach ($d in @($obj, (Join-Path $obj 'inc'), (Join-Path $obj 'bin'))) {
    if (-not (Test-Path -LiteralPath $d)) { New-Item -ItemType Directory -Path $d | Out-Null }
}

foreach ($w in $want) {
    $found = $null
    foreach ($rel in $w.Paths) {
        $p = Join-Path $Root $rel
        if (Test-Path -LiteralPath $p -PathType Leaf) { $found = $p; break }
    }
    if ($null -eq $found) { Fail ("{0} is not under {1}" -f $w.Paths[0], $Root) }
    $got = (Get-FileHash -LiteralPath $found -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($got -ne $w.Sha) { Fail ("{0} hashes to {1}, not {2}" -f $found, $got, $w.Sha) }
    $copy = Join-Path $obj $w.To
    if (-not $w.Header) {
        Copy-Item -LiteralPath $found -Destination $copy -Force
        Write-Output ("staged {0} as obj\{1}" -f $found, $w.To)
        continue
    }
    $bytes = [System.IO.File]::ReadAllBytes($found)
    $cut = [Array]::IndexOf($bytes, [byte]26)
    # A Ctrl-Z at offset 0 leaves nothing; $bytes[0..-1] would be two bytes.
    if ($cut -eq 0) { $bytes = [byte[]]@() } elseif ($cut -gt 0) { $bytes = $bytes[0..($cut - 1)] }
    $text = [System.Text.Encoding]::ASCII.GetString($bytes)
    if ($w.To -eq 'inc\aep.h') {
        $re = '\} (AEP_\w+); \*(PAEP_\w+);'
        $n = ([regex]::Matches($text, $re)).Count
        if ($n -ne 3) { Fail ("{0}: {1} typedef tails of the form '}} AEP_x; *PAEP_x;', not the 3 this script mends" -f $found, $n) }
        $text = [regex]::Replace($text, $re, '} $1, *$2;')
    }
    [System.IO.File]::WriteAllBytes($copy, [System.Text.Encoding]::ASCII.GetBytes($text))
    Write-Output ("staged {0} as obj\{1} (mended copy)" -f $found, $w.To)
}
exit 0
