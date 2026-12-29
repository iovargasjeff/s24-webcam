# Resultados de validación

Fecha: 15 de noviembre de 2026. Equipo: Galaxy S24 SM-S921U, Android 16/API 36, One UI reportada 8.0; Windows 11 Home x64 build 26200.

## Comprobado

- Compilación Android con Gradle wrapper y compilación C++ con MSVC/CMake/Ninja.
- Prueba automatizada de framing del protocolo.
- Servicio Android foreground tipo cámara, transporte USB con dos sockets ADB y codificador Qualcomm c2.qti.avc.encoder.
- Visor Direct3D 11 observado con imagen real, sin la franja verde anterior. Se eliminó la conversión por píxel y el repintado GDI de los cuadros de video.
- Lectura NV12 con stride, alto codificado, recorte y límites de buffer. Uso de superficies DXGI directas cuando el decodificador lo permite.
- Perfil High, cero B-frames, color BT.709 limitado; bitrate solicitado configurable desde PC.
- Cámara virtual instalada bajo HKLM y registrada para el usuario. Windows la enumera como **S24 Webcam (Windows Virtual Camera)**.
- Prueba de Windows Camera Frame Server: el productor publicó un patrón NV12 y el consumidor lo recibió (mapping_published=1, pattern_received=1).
- Prueba real S24 4K -> decodificador/superficie GPU -> conversión GPU a NV12 1080p -> memoria compartida -> cámara Windows: el consumidor recibió video real; el productor publicó 103 cuadros durante el tramo en que estuvo activo el consumidor. No se guardaron imágenes.
- El usuario confirmó que la imagen se ve bien y percibió mejor velocidad. Esto es una observación del usuario, no una medición de latencia.

## Pruebas de perfiles

Sesiones de 15 segundos con cámara principal 0, incluyendo arranque y presentación Direct3D. Todos los procesos finalizaron con código 0 y gpu_hresult=0.

| Perfil | Bitrate solicitado | Cuadros decodificados | Duración | FPS promedio incluyendo arranque |
|---|---:|---:|---:|---:|
| 1920×1080/30 | 20 Mbit/s | 415 | 15,0245 s | 27,62 |
| 1920×1080/60 | 24 Mbit/s | 828 | 15,0145 s | 55,15 |
| 3840×2160/30 | 40 Mbit/s | 415 | 15,0077 s | 27,65 |

La primera implementación con decodificación CPU/presentación GPU obtuvo aproximadamente 11 FPS a 4K; la ruta final evita regresar cada cuadro de vista previa a CPU. Los resultados son ensayos cortos en este equipo, no garantías de estabilidad térmica ni latencia total.

En la compilación de noviembre, la cámara virtual salía a 1920×1080/30 en los tres perfiles. La actualización de diciembre añade la negociación de 60 FPS y conserva la salida 1080p.

Evidencia local (generada, excluida de Git): pc/build/device-capabilities.json, profile-validation.json, profile-validation-dxva.json, profile-validation-gpu-surfaces.json, camera-probe-result.txt y virtual-camera-live-result.txt.

## Pantalla apagada

La versión previa completó 45 segundos de recepción y decodificación con 1.285 cuadros, y se confirmó pantalla OFF/Dozing en el tramo final con wake lock parcial activo. La arquitectura final mantiene el mismo servicio y wake lock. La prueba prolongada con pantalla apagada del perfil 4K sigue pendiente.

## Pendiente antes de cerrar OpenSpec

- Sesión USB 1080p30 de 10 minutos y sesión de una hora con memoria, temperatura, colas y FPS observados.
- Veinte reconexiones físicas conservando el mismo teléfono y lente; suspensión/reanudación de Windows.
- Comprobación específica en OBS, Meet y Zoom, incluidos selección de cámara, orientación, colores y cierre/reapertura del consumidor. La prueba con Camera Frame Server acredita la fuente de Windows, pero no sustituye esas tres aplicaciones.
- Medición de movimiento a pantalla por grabación externa sincronizada. No se restan relojes de PC y Android; los FPS no son latencia.
- Ensayos controlados de permiso rechazado, ADB sin autorización y cámara ocupada. Hay validación y errores estructurados, pero esas verificaciones físicas no se dan por aprobadas.

Las dos tareas OpenSpec siguen abiertas hasta completar estos criterios. El cambio de calidad a 1080p60/4K30 fue autorizado expresamente durante la mejora del visor; no incluye Wi-Fi, audio ni grabación.

## Revisión previa a publicación

El último ajuste usa flush para recuperar una cola saturada sin recrear el dispositivo gráfico con una configuración sin cambios. Solicita un mínimo de superficies de salida al MFT. Compila, pero la verificación en la interfaz final se interrumpió; las pruebas directas previas no acreditan esa recuperación. No se declara cerrada la aceptación de OpenSpec.

## Salida virtual, 5 de diciembre de 2026

- En la versión anterior, un consumidor que solicitaba cuadros en un bucle recibió aproximadamente 580 muestras por segundo de la fuente nominal de 30 FPS. La fuente nueva entrega las muestras a la cadencia negociada. Las pruebas directas con patrón de color verificaron unos 30 y 60 FPS en NV12 y RGB32.
- FFprobe y Media Foundation identificaron rango completo y matriz BT.601 en el H.264 recibido, aunque el encoder había aceptado una solicitud de BT.709 limitado. El visor interpreta el formato decodificado. La cámara virtual convierte al rango y la matriz que anuncia.
- El ensayo USB con el Galaxy S24 y la DLL compilada publicó 216 de 216 cuadros a 1080p30, 431 de 431 a 1080p60 y 217 de 217 en la conversión 4K30 a 1080p30. El consumidor directo recibió video real en los tres perfiles. Los conteos corresponden a sesiones cortas con arranque y una escena oscura. No miden latencia ni equivalencia visual en OBS.
