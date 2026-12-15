param(
    [Parameter(Mandatory=$true)] [string] $Arena,
    [Parameter(Mandatory=$true)] [string] $OutputDir,
    [Parameter(Mandatory=$true)] [string] $Until,
    [int] $Workers = 8,
    [int] $Seed = 42,
    [int] $Population = 12,
    [int] $Pairs = 64,
    [int] $FinalPairs = 256,
    [int] $Beam = 3,
    [switch] $Resume
)

$ErrorActionPreference = 'Stop'
$python = (Get-Command python -CommandType Application | Select-Object -First 1).Source
$runner = Join-Path $PSScriptRoot 'tune-eval.py'
$arenaPath = (Resolve-Path -LiteralPath $Arena).Path
$arguments = @(
    $runner, '--arena', $arenaPath, '--out', $OutputDir, '--until', $Until,
    '--workers', $Workers, '--seed', $Seed, '--population', $Population,
    '--pairs', $Pairs, '--final-pairs', $FinalPairs, '--beam', $Beam
)
if ($Resume) { $arguments += '--resume' }

$wakeRequested = $false
try {
    try {
        if (-not ('VirusWarSleepGuard' -as [type])) {
            Add-Type -TypeDefinition @'
using System.Runtime.InteropServices;
public static class VirusWarSleepGuard {
    [DllImport("kernel32.dll")]
    public static extern uint SetThreadExecutionState(uint flags);
}
'@
        }
        $wakeRequested = [VirusWarSleepGuard]::SetThreadExecutionState(2147483649) -ne 0
    } catch {
        Write-Warning $_.Exception.Message
    }
    if ($wakeRequested) { Write-Output 'Windows idle sleep inhibition active for this process.' }
    else { Write-Warning 'Windows did not grant the idle sleep request.' }

    [System.Diagnostics.Process]::GetCurrentProcess().PriorityClass = 'BelowNormal'
    & $python -u @arguments
    $code = $LASTEXITCODE
} finally {
    if ($wakeRequested) { [void][VirusWarSleepGuard]::SetThreadExecutionState(2147483648) }
}
exit $code
