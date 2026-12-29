param(
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Release',
    [switch]$Clean
)

$ErrorActionPreference = 'Stop'
$pcRoot = $PSScriptRoot
$repoRoot = Split-Path -Parent $pcRoot
$depsRoot = Join-Path $pcRoot '.deps'
$wilRoot = Join-Path $depsRoot 'wil-1.0.260126.7'
$wilInclude = Join-Path $wilRoot 'include'
$packagePath = Join-Path $depsRoot 'implementationlibrary.1.0.260126.7.nupkg'
$expectedHash = '7D67BC71DD0EDC342DB44EA0334AC9B6A1776514F81694B0B5B3C7AC9D608E42'

if (-not (Test-Path (Join-Path $wilInclude 'wil\result.h'))) {
    New-Item -ItemType Directory -Force -Path $depsRoot | Out-Null
    if (-not (Test-Path $packagePath)) {
        Invoke-WebRequest -Uri 'https://api.nuget.org/v3-flatcontainer/microsoft.windows.implementationlibrary/1.0.260126.7/microsoft.windows.implementationlibrary.1.0.260126.7.nupkg' -OutFile $packagePath
    }
    $actualHash = (Get-FileHash -LiteralPath $packagePath -Algorithm SHA256).Hash
    if ($actualHash -ne $expectedHash) { throw "La suma SHA-256 de WIL no coincide: $actualHash" }
    $unpack = Join-Path $depsRoot 'wil-unpack'
    if (Test-Path $unpack) { Remove-Item -LiteralPath $unpack -Recurse -Force }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [System.IO.Compression.ZipFile]::ExtractToDirectory($packagePath, $unpack)
    New-Item -ItemType Directory -Force -Path $wilRoot | Out-Null
    Move-Item -LiteralPath (Join-Path $unpack 'include') -Destination $wilInclude -Force
    Copy-Item -LiteralPath (Join-Path $unpack 'LICENSE') -Destination (Join-Path $wilRoot 'LICENSE') -Force
    Copy-Item -LiteralPath (Join-Path $unpack 'ThirdPartyNotices.txt') -Destination (Join-Path $wilRoot 'ThirdPartyNotices.txt') -Force
    Remove-Item -LiteralPath $unpack -Recurse -Force
}

$vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path -LiteralPath $vswhere)) { throw 'Instala Visual Studio Build Tools con C++ de escritorio.' }
$vsDevCmd = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find 'Common7\Tools\VsDevCmd.bat' | Select-Object -First 1
if (-not $vsDevCmd -or -not (Test-Path -LiteralPath $vsDevCmd)) { throw 'No se encontro MSVC con C++ de escritorio.' }
$environmentLines = & cmd.exe /d /s /c "`"$vsDevCmd`" -arch=x64 && set"
if ($LASTEXITCODE -ne 0) { throw 'No se pudo cargar el entorno de MSVC.' }
foreach ($line in $environmentLines) {
    $separator = $line.IndexOf('=')
    if ($separator -gt 0) { [Environment]::SetEnvironmentVariable($line.Substring(0, $separator), $line.Substring($separator + 1), 'Process') }
}

if ($Clean -and (Test-Path (Join-Path $pcRoot 'build'))) { Remove-Item -LiteralPath (Join-Path $pcRoot 'build') -Recurse -Force }
$buildDir = Join-Path $pcRoot 'build'
cmake -S $pcRoot -B $buildDir -G Ninja `
    "-DS24_WIL_INCLUDE_DIR=$wilInclude" `
    "-DCMAKE_BUILD_TYPE=$Configuration"
if ($LASTEXITCODE -ne 0) { throw 'La configuración de CMake falló.' }
$buildLog = Join-Path $buildDir 'build-output.log'
cmake --build $buildDir --config $Configuration --target s24_vcam s24_camera_probe s24_protocol_tests *> $buildLog
if ($LASTEXITCODE -ne 0) {
    Select-String -Path $buildLog -Pattern 'error C|fatal error|LNK[0-9]+|FAILED:' | Select-Object -Last 80 | ForEach-Object { Write-Host $_.Line }
    throw "La compilación de S24VirtualCamera.dll falló. Registro: $buildLog"
}

$rustDir = Join-Path $repoRoot 'pc-rust'
if (-not (Get-Command cargo -ErrorAction SilentlyContinue)) {
    throw 'No se encontró cargo (Rust). Instala rustup desde https://rustup.rs.'
}
Push-Location $rustDir
try {
    if ($Configuration -eq 'Release') {
        cargo build --release
        $rustExe = Join-Path $rustDir 'target\release\S24Webcam.exe'
    } else {
        cargo build
        $rustExe = Join-Path $rustDir 'target\debug\S24Webcam.exe'
    }
    if ($LASTEXITCODE -ne 0) { throw 'La compilación Rust de S24Webcam.exe falló.' }
} finally {
    Pop-Location
}
Copy-Item -LiteralPath $rustExe -Destination (Join-Path $buildDir 'S24Webcam.exe') -Force
Write-Host "Compilación híbrida lista: $(Join-Path $buildDir 'S24Webcam.exe') + $(Join-Path $buildDir 'S24VirtualCamera.dll')"
