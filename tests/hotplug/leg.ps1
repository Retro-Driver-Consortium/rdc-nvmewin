param(
    [Parameter(Mandatory=$true, Position=0)][ValidateSet('w2k','xp')][string]$Leg,
    [Parameter(Position=1)][string]$Inputs = (Join-Path $PSScriptRoot 'inputs'),
    [Parameter(Position=2)][string]$Base,
    [Parameter(Position=3)][string]$WorkRoot = (Join-Path $PSScriptRoot 'out'),
    [Parameter(Position=4)][string]$Python = 'python',
    [switch]$DryRun,
    [switch]$StageOnly
)
$ErrorActionPreference = 'Stop'
$Started = Get-Date
$Code = 1
try {
    if ($DryRun -and $StageOnly) { throw 'Choose DryRun or StageOnly' }
    $Id = $env:GUESTQ_ID
    $Port = $env:GUESTQ_PORTBASE
    if ($DryRun -or $StageOnly) {
        $Id = "host-$Leg-$($Started.ToString('yyyyMMdd-HHmmss-fff'))-$PID"
        if (!$Port) { $Port = '47900' }
    } elseif (!$env:GUESTQ_OWNER) {
        throw 'Guest launch requires guestq'
    }
    if ($Id -cnotmatch '^[a-zA-Z0-9][a-zA-Z0-9._-]{0,95}$' -or $Id -match '\.$') {
        throw 'Invalid GUESTQ_ID'
    }
    if ($Port -notmatch '^[0-9]{1,5}$' -or [int]$Port -lt 1024 -or [int]$Port -gt 65516) {
        throw 'A valid GUESTQ_PORTBASE is required'
    }
    $Work = Join-Path $WorkRoot $Id
    $null = New-Item -ItemType Directory -Force -Path $Work
    $Log = Join-Path $Work 'wrapper.log'
    $Runner = Join-Path $PSScriptRoot 'rig\run_cxh.py'
    function Record([string]$Line) {
        Write-Output $Line
        Add-Content -LiteralPath $Log -Encoding UTF8 -Value $Line
    }
    $Python = (Get-Command -CommandType Application -Name $Python).Source | Select-Object -First 1
    $Phase = if ($DryRun) { 'dry-run ' } elseif ($StageOnly) { 'stage-only ' } else { '' }
    $Code = 0
    foreach ($Mode in 'default', 'write-through') {
        $ModeWork = Join-Path $Work $Mode
        $Arguments = @('-B', '-u', $Runner, $Leg, '--mode', $Mode, '--inputs', $Inputs,
            '--work', $ModeWork, '--port', [int]$Port)
        if ($Base) { $Arguments += @('--base', $Base) }
        if ($DryRun) { $Arguments += '--dry-run' }
        if ($StageOnly) { $Arguments += '--stage-only' }
        Record "Hot-plug start id=$Id leg=$Leg mode=$Mode portbase=$Port work=$ModeWork"
        $ErrorActionPreference = 'Continue'
        & $Python @Arguments 2>&1 | ForEach-Object { Record "$_" }
        if ($null -eq $LASTEXITCODE -or $LASTEXITCODE -ne 0) {
            $Code = 1
            Record "${Phase}mode=$Mode failed (runner exit $LASTEXITCODE)"
        } else {
            Record "${Phase}mode=$Mode passed"
        }
        $ErrorActionPreference = 'Stop'
    }
} catch {
    $Code = 1
    $Failure = "Hot-plug wrapper error: $($_.Exception.Message)"
    if ($Log) { Record $Failure } else { Write-Output $Failure }
} finally {
    $End = "exit $Code; end $(Get-Date -Format HH:mm:ss); seconds $([int]((Get-Date) - $Started).TotalSeconds)"
    if ($Log) { Record $End } else { Write-Output $End }
}
exit $Code
