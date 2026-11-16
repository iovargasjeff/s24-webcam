#Requires -RunAsAdministrator
param([string]$InstallDirectory = (Join-Path $env:ProgramFiles 'S24Webcam'))

$ErrorActionPreference = 'Stop'
$buildDirectory = Join-Path $PSScriptRoot 'build'
$executable = Join-Path $buildDirectory 'S24Webcam.exe'
$sourceDll = Join-Path $buildDirectory 'S24VirtualCamera.dll'
foreach ($artifact in @($executable, $sourceDll)) {
    if (-not (Test-Path -LiteralPath $artifact -PathType Leaf)) { throw "Falta $artifact. Ejecuta primero pc\build.ps1." }
}

$target = [System.IO.Path]::GetFullPath($InstallDirectory)
if ($target -ne [System.IO.Path]::GetFullPath((Join-Path $env:ProgramFiles 'S24Webcam'))) {
    throw 'La carpeta de instalación está fijada a %ProgramFiles%\S24Webcam.'
}
New-Item -ItemType Directory -Force -Path $target | Out-Null
Copy-Item -LiteralPath $executable -Destination (Join-Path $target 'S24Webcam.exe') -Force
$installedDll = Join-Path $target 'S24VirtualCamera.dll'
if (-not (Test-Path -LiteralPath $installedDll) -or
    (Get-FileHash -LiteralPath $sourceDll).Hash -ne (Get-FileHash -LiteralPath $installedDll).Hash) {
    Copy-Item -LiteralPath $sourceDll -Destination $installedDll -Force
}

$registryPath = 'SOFTWARE\Classes\CLSID\{7B89B92E-FE71-42D0-8A41-E137D06EA184}\InprocServer32'
$classKey = [Microsoft.Win32.Registry]::LocalMachine.CreateSubKey($registryPath)
try {
    $classKey.SetValue('', (Join-Path $target 'S24VirtualCamera.dll'), [Microsoft.Win32.RegistryValueKind]::String)
    $classKey.SetValue('ThreadingModel', 'Both', [Microsoft.Win32.RegistryValueKind]::String)
} finally { $classKey.Dispose() }

Write-Host "Instalado en $target. Inicia S24Webcam.exe y registra la cámara para el usuario actual."
