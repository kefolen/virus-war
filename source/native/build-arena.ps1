param(
    [Parameter(Mandatory = $true)] [string] $Output,
    [string] $Source = 'bot.cpp',
    [switch] $Dll
)

$ErrorActionPreference = 'Stop'
$outputPath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Output)
if ([IO.Path]::IsPathRooted($Source) -or (Test-Path -LiteralPath $Source -PathType Leaf)) {
    $sourcePath = (Resolve-Path -LiteralPath $Source).Path
} else {
    $sourcePath = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot $Source)).Path
}
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
if (-not (Test-Path -LiteralPath $vswhere -PathType Leaf)) {
    throw 'Visual Studio Installer and its x64 C++ tools are needed for the native build.'
}

$visualStudio = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath |
    Select-Object -First 1
if (-not $visualStudio) { throw 'Visual Studio x64 C++ tools were not found.' }
$vcvars = Join-Path $visualStudio 'VC/Auxiliary/Build/vcvars64.bat'
if (-not (Test-Path -LiteralPath $vcvars -PathType Leaf)) { throw 'vcvars64.bat was not found.' }

$buildVariables = @('PATH', 'INCLUDE', 'LIB', 'LIBPATH')
$clEnvironment = & $env:ComSpec /d /v:off /c ('call "{0}" >nul && set' -f $vcvars)
if ($LASTEXITCODE -ne 0) { throw 'Visual Studio environment setup failed.' }

$saved = @{}
foreach ($name in $buildVariables) { $saved[$name] = [Environment]::GetEnvironmentVariable($name) }
$tempPath = Join-Path ([IO.Path]::GetTempPath()) ('virus-war-arena-' + [Guid]::NewGuid().ToString('N'))
$objectPath = Join-Path $tempPath 'arena.obj'
$libraryPath = Join-Path $tempPath 'arena.lib'
$exportsPath = Join-Path $tempPath 'arena.exp'
$compileOptions = @()
$linkOptions = @()
if ($Dll) {
    $compileOptions = @('/LD')
    $linkOptions = @('/link', "/IMPLIB:$libraryPath")
}
[void] [IO.Directory]::CreateDirectory($tempPath)
[void] [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($outputPath))

try {
    foreach ($line in $clEnvironment) {
        $name, $value = $line -split '=', 2
        if ($name -in $buildVariables) { [Environment]::SetEnvironmentVariable($name, $value) }
    }
    $compiler = (Get-Command -Name 'cl.exe' -CommandType Application | Select-Object -First 1).Source
    & $compiler /nologo /std:c++20 /EHsc /O2 /arch:AVX2 /DVIRUS_WAR_BMI2 /utf-8 `
        "/Fo$objectPath" "/Fe$outputPath" @compileOptions $sourcePath @linkOptions
    if ($LASTEXITCODE -ne 0) { throw 'Arena compilation failed.' }
    Write-Output "Built $outputPath"
} finally {
    foreach ($name in $buildVariables) { [Environment]::SetEnvironmentVariable($name, $saved[$name]) }
    foreach ($path in @($objectPath, $libraryPath, $exportsPath)) {
        if (Test-Path -LiteralPath $path) { Remove-Item -LiteralPath $path -Force }
    }
    Remove-Item -LiteralPath $tempPath
}
