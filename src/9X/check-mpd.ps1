#Requires -Version 2.0
<#
check-mpd.ps1 <NVMEW9X.MPD> - checks the PE32 base relocation directory
before staging the Windows 9x miniport for release.

Copyright (c) 2026 Retro Driver Consortium.
SPDX-License-Identifier: BSD-3-Clause; see LICENSE at the top of the repository.
#>
param([Parameter(Mandatory = $true)][string]$Image)
$ErrorActionPreference = 'Stop'

try {
    $bytes = [IO.File]::ReadAllBytes((Resolve-Path -LiteralPath $Image).Path)
} catch {
    throw "check-mpd: $($_.Exception.Message)"
}
if ($bytes.Length -lt 0x40 -or [BitConverter]::ToUInt16($bytes, 0) -ne 0x5a4d) {
    throw "check-mpd: ${Image}: missing DOS header"
}
$pe = [int64][BitConverter]::ToUInt32($bytes, 0x3c)
$optional = $pe + 24
$relocations = $optional + 96 + (5 * 8) # PE32 Base Relocation data directory
if ($pe -lt 0x40 -or $relocations + 8 -gt $bytes.Length -or
    [BitConverter]::ToUInt32($bytes, $pe) -ne 0x4550 -or
    [BitConverter]::ToUInt16($bytes, $pe + 20) -lt 144 -or
    [BitConverter]::ToUInt16($bytes, $optional) -ne 0x10b) {
    throw "check-mpd: ${Image}: missing PE32 header or relocation directory"
}
$flags = [BitConverter]::ToUInt16($bytes, $pe + 22)
$rva = [BitConverter]::ToUInt32($bytes, $relocations)
$size = [BitConverter]::ToUInt32($bytes, $relocations + 4)
if (($flags -band 1) -or [BitConverter]::ToUInt32($bytes, $optional + 92) -le 5 -or
    !$rva -or !$size) {
    throw "check-mpd: ${Image}: missing base relocations (link with /FIXED:NO)"
}
Write-Output ('{0}: base relocations RVA 0x{1:X}, size 0x{2:X}' -f $Image, $rva, $size)
