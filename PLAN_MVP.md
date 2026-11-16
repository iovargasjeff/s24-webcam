# S24 Webcam — plan de arquitectura y MVP

Estado: plan aprobado e implementación MVP en progreso. Los builds locales están listos; validación con el Galaxy S24 y publicación como cámara virtual quedan pendientes.
Fecha: 15 de noviembre de 2026.

Seguimiento de implementación: [cambio OpenSpec build-usb-webcam-mvp](openspec/changes/build-usb-webcam-mvp/proposal.md), con [exactamente dos tareas](openspec/changes/build-usb-webcam-mvp/tasks.md). El diseño y los contratos detallados están junto a esas tareas. Este documento conserva el contexto y la ruta de crecimiento.

## 1. Objetivo

Usar un Samsung Galaxy S24 como webcam de PC, con buena calidad, bajo retraso, selección de cámara, controles manuales y recuperación automática al reconectar el cable.

Propuesta para entregar rápido: primero un MVP completo por USB; después Wi-Fi. La primera demostración de video en una ventana es un hito técnico, no el MVP terminado: el MVP debe aparecer como cámara seleccionable en otras aplicaciones.

Entorno observado: PC Windows 11 Home x64, build 26200; el usuario confirmó un Galaxy S24. La variante/región y versión exacta de Android/One UI se confirman al conectar el teléfono. Windows 10, Linux y macOS requieren revisar la integración de cámara virtual y quedan fuera del MVP actual.

## 2. Decisiones principales

| Área | Elección | Razón |
|---|---|---|
| App del celular | Kotlin + Jetpack Compose | App Android nativa con una interfaz pequeña |
| Captura y controles | Camera2 | Acceso a controles y cámaras que exponga el firmware |
| Codificación | MediaCodec por hardware, entrada Surface | Evitar conversiones de imágenes por CPU |
| Video | H.264, SDR de 8 bits, sin B-frames | Compatibilidad y configuración inicial para baja latencia |
| Conexión USB | ADB con reenvío de puertos a la app Android | Detección del dispositivo autorizado y recuperación sin activar anclaje USB |
| App de PC | C++20 + CMake + MSVC | Motor e interfaz nativos en un mismo lenguaje |
| Interfaz inicial de PC | Win32, controles sencillos | Evitar un segundo lenguaje y un framework grande en el MVP |
| Decodificación y vista previa | Media Foundation + Direct3D 11 | Usar aceleración de hardware donde esté disponible |
| Cámara virtual | Media Foundation Virtual Camera | Integración de cámara en Windows 11 |
| Controles entre dispositivos | Mensajes JSON versionados | Implementación simple y posibilidad de extenderlos |
| Wi-Fi posterior | WebRTC nativo | Conexión local con adaptación a las condiciones de red |

ADB se elige por el flujo de conexión, no porque garantice mejor calidad o menos retraso que el anclaje. El rendimiento se mide en el equipo real. No se requiere root. El usuario deberá habilitar depuración USB y autorizar su PC; Auto Blocker puede impedir esa comunicación.

No se integran AWS, servicios en la nube, cuentas ni servidores externos en el MVP.

## 3. Alcance del MVP por USB

- Emparejar de forma inicial el S24 con la PC mediante la autorización de ADB.
- Seleccionar el teléfono autorizado por su identificador, sin conectarse arbitrariamente a otro equipo.
- Transmitir inicialmente a 1080p30; ofrecer 1080p60 únicamente si captura, codificador y PC lo soportan de forma estable.
- Vista previa en la PC y cámara virtual seleccionable en OBS, Meet y Zoom, sujetas a pruebas reales.
- Seleccionar frontal, principal trasera y ultra gran angular cuando estén expuestas a la app. Incluir teleobjetivo si está disponible.
- Exposición automática o manual con ISO y obturación; enfoque automático/manual y balance de blancos según capacidades.
- Guardar localmente la última lente y configuración válida.
- Recuperar la transmisión al desconectar y reconectar el cable.
- Mostrar estado de conexión, FPS recibidos, FPS entregados y errores comprensibles.
- Activación y detención explícitas de la cámara; indicador visible de transmisión en el teléfono.

Los controles no disponibles se deshabilitan con una explicación. Cambiar de lente puede exigir reiniciar la sesión y producir una pausa. Un ajuste válido para una lente puede no ser válido en otra: se valida y adapta antes de aplicarlo.

Quedan para después del MVP USB: Wi-Fi, conmutación automática USB/Wi-Fi, 4K, H.265, HDR, audio del teléfono, grabación, efectos, varias cámaras simultáneas, instalador profesional y publicación en tiendas. Estas funciones siguen en la ruta de crecimiento; no se consideran entregadas en el MVP.

## 4. Arquitectura

```text
S24 / Android                                      PC / Windows 11

UI Kotlin / Compose                               UI C++ / Win32
        |                                                |
CameraController <---- controles JSON -----> SessionController
        |                                                |
Camera2 -> Surface -> MediaCodec H.264              AdbTransport
                            |                            |
                     AndroidUsbEndpoint == ADB ==> VideoReceiver
                                                         |
                                                 Decoder / MF + D3D11
                                                         |
                                                   FramePublisher
                                                    /          \
                                              Vista previa   Cámara virtual
                                                                   |
                                                            OBS / Meet / Zoom
```

La cámara virtual se implementa como una fuente multimedia propia de Windows. Su activación puede ocurrir en otro proceso: se define un intercambio local acotado de cuadros y estado entre el receptor y esa fuente. Empezar con memoria compartida en formato NV12 y sincronización explícita; medir el costo de copia. Compartir texturas GPU se reserva para optimización si las mediciones lo justifican.

Se mantiene estable la salida de la cámara virtual, inicialmente 1920×1080 a 30 FPS, aunque cambie la lente o se pierda el teléfono. El receptor adapta la entrada a ese formato. Así se evita renegociar la cámara con la aplicación consumidora durante cada cambio.

### Separación mínima para poder crecer

Android: `CameraController`, `EncoderController`, `UsbSession` y `SettingsStore`.

PC: `AdbTransport`, `SessionController`, `VideoDecoder`, `FramePublisher`, `VirtualCamera` y `DesktopUI`.

Son módulos pequeños dentro de las dos aplicaciones, sin microservicios, sistema de plugins ni capas genéricas innecesarias. Cuando llegue Wi-Fi se añade un adaptador de sesión WebRTC que reutilice los controles de cámara y la publicación de cuadros. No se presupone que WebRTC acepte directamente el mismo flujo H.264 sin trabajo de integración.

## 5. Comunicación USB y protocolo inicial

- Android aloja los extremos locales de sesión; la PC crea los reenvíos ADB necesarios.
- Separar video y control para que una acumulación de video no bloquee los ajustes.
- Intercambio inicial: versión de protocolo, identificador de sesión, capacidades y configuración elegida.
- Video binario con encuadre por longitud, tipo de paquete, identificador de sesión, secuencia y timestamp de captura. TCP es un flujo: el receptor debe reconstruir mensajes y validar tamaños.
- Enviar configuración del códec (SPS/PPS), cuadros clave y cuadros dependientes con identificación explícita.
- Control JSON: `getCapabilities`, `start`, `stop`, `setCamera`, `setExposure`, `setFocus`, `setWhiteBalance`, `requestKeyframe` y `ping`.
- Cada comando tiene identificador, respuesta y error estructurado; devolver los valores aceptados y, cuando esté disponible, los efectivos de captura.
- Validar rangos de exposición, tamaños y estados antes de modificar la cámara.
- Acotar las colas. Si el receptor queda atrasado, recuperar desde un cuadro clave; no descartar arbitrariamente cuadros H.264 de los que dependan otros.

El protocolo se documenta en `docs/protocol.md` al implementar la primera sesión. No es necesario construir un SDK compartido para dos lenguajes en el MVP.

## 6. Conexión y recuperación

Estados: `Sin dispositivo -> Detectando -> Autorización pendiente -> Conectando -> Transmitiendo -> Recuperando`.

1. El receptor supervisa los dispositivos ADB y selecciona el S24 autorizado.
2. Comprueba que la app Android esté disponible y en condiciones de usar la cámara; guía al usuario si debe abrirla o conceder permisos.
3. Establece reenvíos, negocia capacidades e inicia la sesión.
4. Si se retira el cable, cierra la sesión anterior y publica una imagen de desconexión manteniendo disponible la cámara virtual.
5. Al volver el mismo dispositivo, reconstruye los reenvíos y solicita una nueva sesión, configuración del códec y cuadro clave.
6. Restaura los últimos ajustes compatibles y vuelve a entregar video.

Los reintentos tienen espera progresiva acotada y se cancelan al detener la transmisión. Los paquetes de una sesión anterior no deben contaminar la nueva.

No se promete acceso a la cámara si Android ha revocado permisos, el usuario forzó el cierre, el teléfono acaba de reiniciar y requiere desbloqueo o el sistema restringe su ejecución. Implementar un servicio en primer plano de tipo cámara conforme a la versión objetivo y sus restricciones; iniciar la captura mediante una acción permitida del usuario.

## 7. Fases y criterios de aceptación

| Fase | Trabajo | Criterio para avanzar |
|---|---|---|
| 1. Transmisión USB nativa | Verificar entorno/S24, crear apps, capturar/codificar/transmitir/decodificar y mostrar; documentar protocolo y probar activación de cámara virtual | Builds reproducibles y video 1080p30 estable durante 10 minutos, con estadísticas y evidencia |
| 2. Webcam completa | Cámara virtual, controles y lentes disponibles, persistencia, recuperación y cierre de validación | Video en OBS/Meet/Zoom, 20 reconexiones sin reconfigurar y una sesión de una hora sin crecimiento continuo de memoria ni retraso |

La fase 1 incluye una prueba pequeña de registro/activación de cámara virtual para detectar temprano dificultades de integración; el desarrollo completo corresponde a la fase 2. Las comprobaciones se incluyen dentro de esas dos fases y no crean tareas adicionales.

Metas iniciales, no garantías: menos de 100 ms de movimiento a vista previa por USB y menos de 3 segundos para recuperar imagen desde que ADB vuelve a detectar el dispositivo autorizado. Registrar resultados reales y condiciones de prueba. Medir también la salida en aplicaciones consumidoras, que pueden añadir buffers y procesamiento.

Para latencia, usar una referencia visual y grabación externa de alta velocidad cuando sea posible. Los timestamps entre Android y Windows no se restan directamente sin sincronizar sus relojes. Registrar FPS, cuadros perdidos, pausas y comportamiento térmico; no equiparar tiempo de red con latencia total.

Pruebas mínimas adicionales: permiso rechazado, PC no autorizada, cambio de lente, cámara ocupada por otra app, cierre del receptor y reanudación tras suspensión de Windows.

## 8. Seguridad y configuración inicial

- ADB solo con la PC personal autorizada. No habilitar ADB TCP abierto para implementar el modo Wi-Fi.
- Extremos de desarrollo y control locales, sin publicar puertos en la red innecesariamente.
- Revisar Auto Blocker únicamente si impide la conexión; explicar el cambio de protección al usuario antes de modificarlo.
- No guardar imágenes ni video por defecto. Logs limitados a estado y rendimiento.
- Documentar dependencias, versiones y licencias. Verificar las condiciones de distribución de Platform Tools antes de empaquetar ADB; para el prototipo puede utilizarse una instalación local.

## 9. Estructura del proyecto

```text
S24-Webcam/
  PLAN_MVP.md
  README.md           # Build, conexión USB e instalación reversible
  pc/                 # Aplicación C++20/Win32 y fuente Media Foundation
  android/            # App Kotlin/Compose, Camera2 y MediaCodec
  docs/               # Protocolo, diagnóstico y validación
  openspec/            # Cambio, requisitos y las dos tareas del MVP
```

Un solo repositorio para mantener alineadas ambas aplicaciones y el protocolo. No crear proyectos de compilación vacíos ni dependencias antes de confirmar el plan.

## 10. Crecimiento después del MVP

1. Wi-Fi con WebRTC nativo: emparejamiento local mediante QR/código, autenticación y medios cifrados. Primer caso: misma red local, sin nube.
2. Reconexión y cambio USB/Wi-Fi, con pausa de transición aceptada y preferencias del usuario.
3. Perfiles 1080p60/4K y evaluación de H.265 según capacidades, temperatura y latencia medidas.
4. Mejoras de interfaz, perfiles adicionales e instalador con actualización.
5. Audio y otros sistemas operativos solo cuando exista una necesidad concreta.

## 11. Estado de implementación

El alcance confirmado es C++ en PC, Kotlin en Android, Windows 11 y USB mediante ADB primero; incluye selección de cámaras expuestas, controles disponibles, persistencia, cámara virtual y reconexión del mismo serial. Wi-Fi queda para otro cambio OpenSpec.

La compilación y una prueba COM local de la fuente pasan. No hay `adb.exe` disponible ni un S24 conectado en el entorno actual; la versión Android/One UI y la disponibilidad real de cámaras/controles no se han podido consultar. La tarea 1.1 y la tarea 2.1 permanecen sin completar hasta satisfacer la aceptación física descrita en [tasks.md](openspec/changes/build-usb-webcam-mvp/tasks.md) y registrar evidencia en `docs/validation.md`.

## 12. Referencias técnicas

- [ADB y reenvío de conexiones](https://developer.android.com/tools/adb)
- [Elegir Camera2 o CameraX](https://developer.android.com/media/camera/choose-camera-library)
- [Cámaras lógicas y físicas](https://developer.android.com/media/camera/camera2/multi-camera)
- [Controles Camera2](https://developer.android.com/reference/android/hardware/camera2/CaptureRequest)
- [MediaCodec y superficies](https://developer.android.com/reference/android/media/MediaCodec)
- [Configuración de formatos y B-frames](https://developer.android.com/reference/android/media/MediaFormat)
- [Cámara virtual de Windows](https://learn.microsoft.com/en-us/windows/win32/api/mfvirtualcamera/nf-mfvirtualcamera-mfcreatevirtualcamera)
- [Baja latencia en Media Foundation](https://learn.microsoft.com/en-us/windows/win32/medfound/mf-low-latency)
- [WebRTC nativo](https://webrtc.github.io/webrtc-org/native-code/development/)
- [Auto Blocker de Samsung](https://www.samsung.com/us/support/answer/ANS10003636/)

La documentación y las capacidades se verifican de nuevo durante implementación. Este documento no acredita pruebas realizadas en el teléfono.

## Actualización autorizada durante implementación

El usuario pidió corregir el visor, reducir el atraso y elegir calidad desde PC, aprobando los perfiles 1080p30, 1080p60 y 4K30 sujetos a capacidades. Se implementaron en el mismo monorepo. La cámara virtual continúa anunciando 1080p30; no se amplió a Wi-Fi ni grabación. El visor usa Direct3D 11 y recibe superficies de decodificación GPU cuando están disponibles. El estado y los resultados actuales están en docs/validation.md; las descripciones anteriores conservan el contexto inicial.
