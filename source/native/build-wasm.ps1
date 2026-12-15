param(
    [string] $Clang,
    [string] $Linker
)

$ErrorActionPreference = 'Stop'

$leanHome = $env:ELAN_HOME
if (-not $leanHome) {
    $leanHome = Join-Path ([Environment]::GetFolderPath('UserProfile')) '.elan'
}
$toolchainRoot = Join-Path $leanHome 'toolchains'
$leanToolchains = @(
    Get-ChildItem -LiteralPath $toolchainRoot -Directory -ErrorAction SilentlyContinue |
        Sort-Object LastWriteTime -Descending
)

function Find-BuildTool([string] $Requested, [string[]] $Candidates, [string] $Parameter) {
    if ($Requested) {
        return (Get-Command -Name $Requested -CommandType Application | Select-Object -First 1).Source
    }

    foreach ($candidate in $Candidates) {
        $command = Get-Command -Name $candidate -CommandType Application -ErrorAction SilentlyContinue |
            Select-Object -First 1
        if ($command) { return $command.Source }
    }

    foreach ($toolchain in $leanToolchains) {
        foreach ($candidate in $Candidates) {
            $path = Join-Path $toolchain.FullName "bin/$candidate.exe"
            if (Test-Path -LiteralPath $path -PathType Leaf) { return $path }
        }
    }

    throw "Build tool not found. Pass its path with -$Parameter."
}

$clangPath = Find-BuildTool $Clang @('clang') 'Clang'
$linkerPath = Find-BuildTool $Linker @('wasm-ld', 'lld') 'Linker'
$sourcePath = Join-Path $PSScriptRoot 'wasm.cpp'
$outputPath = Join-Path $PSScriptRoot '../../.local/bin/virus-war.wasm'
[void] [IO.Directory]::CreateDirectory((Split-Path -Parent $outputPath))
$tempPath = Join-Path ([IO.Path]::GetTempPath()) ('virus-war-wasm-' + [Guid]::NewGuid().ToString('N'))
$objectPath = Join-Path $tempPath 'engine.o'
$modulePath = Join-Path $tempPath 'engine.wasm'

$exports = @(
    'reset_game', 'position_cells', 'load_game', 'turn', 'steps', 'passed', 'outcome',
    'cell_at', 'legal_count', 'legal_at', 'play', 'stats', 'run_batch'
)
$linkerArgs = @()
if ((Split-Path -Leaf $linkerPath) -match '^lld(?:-\d+)?(?:\.exe)?$') {
    $linkerArgs += @('-flavor', 'wasm')
}
$linkerArgs += @('--no-entry', '--export-memory', '--strip-all', '-o', $modulePath, $objectPath)
foreach ($name in $exports) { $linkerArgs += "--export=$name" }

[void] [IO.Directory]::CreateDirectory($tempPath)
try {
    & $clangPath --target=wasm32 -std=c++20 -O3 -ffreestanding -nostdlib -fno-exceptions -fno-rtti -mbulk-memory `
        -c $sourcePath -o $objectPath
    if ($LASTEXITCODE -ne 0) { throw 'WebAssembly compilation failed.' }

    & $linkerPath @linkerArgs
    if ($LASTEXITCODE -ne 0) { throw 'WebAssembly linking failed.' }

    Copy-Item -LiteralPath $modulePath -Destination $outputPath -Force
    Write-Output "Built $([IO.Path]::GetFullPath($outputPath))"
} finally {
    foreach ($path in @($objectPath, $modulePath)) {
        if (Test-Path -LiteralPath $path) { Remove-Item -LiteralPath $path -Force }
    }
    Remove-Item -LiteralPath $tempPath
}
