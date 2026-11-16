# Aplicación de PC

Receptor C++20 con Win32, ADB Platform Tools, Winsock, Media Foundation y una fuente `IMFMediaSource` para Media Foundation Virtual Camera. Decodifica H.264 a NV12, mantiene vista previa local y comparte cuadros con la fuente virtual mediante un mapa NV12 acotado a 1920×1080×3 slots. La fuente, ejecutada bajo Local Service, crea el mapa global con DACL limitada a Local Service, SYSTEM y el SID del usuario. El lector toma una copia estable por versión para evitar publicar un cuadro parcialmente escrito.

Compilar en Windows desde esta carpeta: `powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1 -Clean`. Para publicar la cámara virtual se requiere una instalación de una sola vez como administrador mediante `Install-VirtualCamera.ps1`; retirar con `Uninstall-VirtualCamera.ps1`. Consulte la [guía raíz](../README.md), el [protocolo](../docs/protocol.md) y [validación](../docs/validation.md).

`--virtual-camera-smoke-test` valida activación COM directa y una muestra NV12 sin registrar la cámara del sistema. No sustituye la prueba bajo Frame Server ni una llamada real en OBS/Meet/Zoom.
