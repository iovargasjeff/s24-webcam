# Aplicación de PC

Receptor C++20 con Win32, ADB Platform Tools, Winsock, Media Foundation y una fuente `IMFMediaSource` para Media Foundation Virtual Camera. El visor y la cámara virtual reciben el último cuadro decodificado. La cámara publica en un hilo propio mediante un mapa NV12 1080p de tres slots y entrega muestras a 30 o 60 FPS según el formato negociado. La fuente, ejecutada bajo Local Service, crea el mapa global con DACL limitada a Local Service, SYSTEM y el SID del usuario. El lector valida la versión del cuadro antes de entregarlo.

El visor interpreta el rango y la matriz informados por el decodificador. La salida NV12 usa BT.709 de rango limitado y el formato de compatibilidad RGB32 usa rango completo. Con una entrada ya compatible, se copia el NV12 directamente. La captura 4K se reduce a 1080p en la cámara virtual.

Compilar en Windows desde esta carpeta: `powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1 -Clean`. Para publicar la cámara virtual se requiere una instalación de una sola vez como administrador mediante `Install-VirtualCamera.ps1`; retirar con `Uninstall-VirtualCamera.ps1`. Consulte la [guía raíz](../README.md), el [protocolo](../docs/protocol.md) y [validación](../docs/validation.md).

`--virtual-camera-smoke-test` valida activación COM directa y una muestra NV12 sin registrar la cámara del sistema. No sustituye la prueba bajo Frame Server ni una llamada real en OBS/Meet/Zoom.

`ctest --test-dir pc/build --output-on-failure` comprueba también el transporte del patrón de prueba, el rango de color y la cadencia de los cuatro formatos nativos mediante la DLL de la compilación.
