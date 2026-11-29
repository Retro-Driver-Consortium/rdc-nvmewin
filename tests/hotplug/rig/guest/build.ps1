param(
    [Parameter(Mandatory=$true)][string]$Kit,
    [string]$Out = (Join-Path $PSScriptRoot '..\..\out\guest')
)
$ErrorActionPreference = 'Stop'
$Kit = (Resolve-Path -LiteralPath $Kit).Path
$Out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)
$null = New-Item -ItemType Directory -Force -Path $Out
$env:TEMP = $Out
$env:TMP = $Out
$Bin = Join-Path $Kit 'bin\x86\x86'
$Lib = Join-Path $Kit 'lib\wnet\i386'
$Programs = @(
    @{ Source = 'nvh-cxh7'; Name = 'NVHP'; Version = '5.00'
       Options = @('/W4', '/WX'); Libs = @('kernel32','user32','version','advapi32') },
    @{ Source = 'nvinst'; Name = 'nvinst'; Version = '5.01'; TargetMinor = 0
       Options = @('/W3', '/Gs32768'); Libs = @('kernel32','setupapi') },
    @{ Source = 'nvprobe'; Name = 'nvprobe'; Version = '5.01'; TargetMinor = 51
       Options = @('/W3', '/Gs32768'); Libs = @('kernel32','advapi32','user32','version') }
)
foreach ($Program in $Programs) {
    $Obj = Join-Path $Out "$($Program.Name).obj"
    $Exe = Join-Path $Out "$($Program.Name).exe"
    $Options = $Program.Options
    & "$Bin\cl.exe" /nologo /c /O1 /Oi /GS- /Zl @Options "/I$Kit\inc\api" "/I$Kit\inc\crt" "/Fo$Obj" "$PSScriptRoot\$($Program.Source).c"
    if ($LASTEXITCODE) { throw "Compilation failed for $($Program.Name)" }
    $Libs = @($Program.Libs | ForEach-Object { Join-Path $Lib "$_.lib" })
    & "$Bin\link.exe" /nologo /nodefaultlib /entry:mainCRTStartup "/subsystem:console,$($Program.Version)" "/out:$Exe" $Obj @Libs
    if ($LASTEXITCODE) { throw "Link failed for $($Program.Name)" }
    if ($Program.ContainsKey('TargetMinor')) {
        # Match the lane helpers' PE OS and subsystem versions for legacy Windows.
        $Major = if ($Program.TargetMinor -eq 0) { 5 } else { 3 }
        $Bytes = [IO.File]::ReadAllBytes($Exe)
        $PE = [BitConverter]::ToInt32($Bytes, 60)
        foreach ($Offset in 64, 72) {
            [Array]::Copy([BitConverter]::GetBytes([uint16]$Major), 0, $Bytes, ($PE+$Offset), 2)
            [Array]::Copy([BitConverter]::GetBytes([uint16]$Program.TargetMinor), 0, $Bytes, ($PE+$Offset+2), 2)
        }
        [IO.File]::WriteAllBytes($Exe, $Bytes)
    }
    Remove-Item -LiteralPath $Obj
}
