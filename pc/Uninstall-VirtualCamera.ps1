#Requires -RunAsAdministrator
param([string]$InstallDirectory = (Join-Path $env:ProgramFiles 'S24Webcam'))

$ErrorActionPreference = 'Stop'
$target = [System.IO.Path]::GetFullPath($InstallDirectory)
$expectedTarget = [System.IO.Path]::GetFullPath((Join-Path $env:ProgramFiles 'S24Webcam'))
if ($target -ne $expectedTarget) { throw 'La carpeta desinstalada está fijada a %ProgramFiles%\S24Webcam.' }
$executable = Join-Path $target 'S24Webcam.exe'
if (Test-Path -LiteralPath $executable -PathType Leaf) {
    $process = Start-Process -FilePath $executable -ArgumentList '--unregister-camera' -Wait -PassThru -WindowStyle Hidden
    if ($process.ExitCode -ne 0) { throw 'No se pudo retirar la cámara virtual de este usuario. Revisa que S24Webcam.exe siga instalado y reintenta.' }
}

$registryPath = 'SOFTWARE\Classes\CLSID\{7B89B92E-FE71-42D0-8A41-E137D06EA184}'
Remove-Item -LiteralPath "Registry::HKEY_LOCAL_MACHINE\$registryPath" -Recurse -Force -ErrorAction SilentlyContinue
if (Test-Path -LiteralPath $target) { Remove-Item -LiteralPath $target -Recurse -Force }
Write-Host 'Cámara y componentes retirados. Se conserva %LOCALAPPDATA%\S24Webcam\settings.ini.'
