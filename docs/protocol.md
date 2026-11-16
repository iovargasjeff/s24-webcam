# Protocolo USB v1

La app Android escucha dos sockets abstractos de Unix: `s24webcam_control_v1` y `s24webcam_video_v1`. La app de PC selecciona un serial ADB concreto y crea dos reenvíos TCP locales con `adb -s <serial> forward tcp:0 localabstract:<socket>`. El puerto `tcp:0` lo asigna ADB y se lee de su salida. El video binario y los controles JSON no comparten cola.

## Sesión de control

El canal es TCP en UTF-8, con un objeto JSON por línea y un máximo de 16 KiB por mensaje. Cada comando incluye `type` y `requestId`.

1. PC envía `{"type":"hello","requestId":"...","version":1}`.
2. Android devuelve `type: capabilities`, `version: 1`, `videoProtocol: S24V1`, límite de paquete, modo por defecto y cámaras descubiertas.
3. PC puede enviar `getCapabilities`, `start`, `stop`, `setCamera`, `setExposure`, `setFocus`, `setWhiteBalance` y `ping`.
4. Android responde con `type: response`, `requestId`, `ok` y, si falla, `error`; también puede emitir `captureStarted`, `captureError`, `videoConnected`, `videoDisconnected` o `error`.

`start` fija ancho, alto, FPS, ID de cámara, exposición automática/manual, ISO, obturación en nanosegundos, enfoque y balance de blancos. Los IDs de cámara proceden de Camera2; una cámara física detrás de una cámara lógica usa `logicalId/physicalId`. La app anuncia tamaños, orientación, soporte de sensor manual y rangos que expone el firmware. Se rechaza el modo solicitado si la lente no anuncia esa resolución. Android valida los valores contra las capacidades actuales y devuelve un error en la respuesta sin cerrar el canal de control.

Las conexiones TCP delimitan una sesión. Tras reconectar, PC destruye el decodificador anterior y negocia capacidades de nuevo; Android reenvía configuración H.264 y solicita un cuadro clave. La versión 1 no añade un ID de sesión dentro de cada paquete: el alcance de cada paquete es su conexión de video.

## Paquete de video

El encabezado tiene exactamente 24 bytes; los enteros se codifican en big-endian. TCP es un flujo: el receptor lee exactamente el encabezado y luego exactamente `payload_bytes`, aunque una lectura contenga solo una parte.

| Desplazamiento | Tamaño | Campo | Significado |
|---:|---:|---|---|
| 0 | 4 | `magic` | Bytes ASCII `S24V` |
| 4 | 1 | `version` | `1` |
| 5 | 1 | `kind` | `1` configuración H.264, `2` cuadro H.264, `3` heartbeat |
| 6 | 2 | `flags` | Bit 0 de kind `2`: cuadro clave |
| 8 | 4 | `sequence` | Secuencia sin signo, módulo 2³² |
| 12 | 8 | `presentation_time_us` | Timestamp de presentación del MediaCodec, microsegundos |
| 20 | 4 | `payload_bytes` | Longitud sin signo del payload inmediato |

El límite del payload es 4 MiB. Heartbeat exige longitud cero; configuración y cuadro exigen longitud mayor que cero. Versión, tipo, magic, longitud y combinación tipo/longitud se validan antes de reservar memoria. La configuración (`kind=1`) concatena los `csd-0` y `csd-1` que entrega MediaCodec. Los cuadros H.264 conservan la forma binaria que entrega el codificador. Las muestras no se guardan en disco.

## Recuperación y contrapresión

La cola de video Android está acotada a 3 paquetes. La PC mantiene una cola comprimida de 3 cuadros y un buzón con la última imagen/superficie decodificada para presentar. En recuperación puede encolarse una configuración y el cuadro clave antes de los siguientes cuadros. Si se llena, se vacía y se pide un cuadro clave antes de reanudar. En una conexión nueva se envía la configuración guardada y se pide otro cuadro clave. El cierre de USB termina los reenvíos de esa conexión, detiene la captura y deja que PC vuelva a buscar el mismo serial autorizado.

## Cambios incompatibles

No alterar offsets, orden de bytes, unidades, identificadores ni límites sin aumentar la versión y manejar la negociación entre ambos extremos. El contrato no describe Wi-Fi: el cambio futuro a WebRTC deberá definir su señalización y negociación por separado.

## Perfiles y controles actuales

El saludo anuncia por cámara una lista profiles con width, height y fps, filtrada por resolución Camera2, duración mínima de cuadro, rangos de FPS y capacidades del encoder de hardware. Son perfiles candidatos de sesión regular, no una garantía de cada combinación: un fallo de configuración Camera2/MediaCodec se devuelve como error.

start incluye bitrate (bit/s, límite 4–80 Mbit/s) además del perfil elegido. Los candidatos de la interfaz son 1080p30, 1080p60 y 4K30. La resolución de la fuente virtual Windows sigue fija en 1080p30. requestKeyframe permite recuperar una secuencia decodificable tras saturación. Se reenvía SPS/PPS al recuperar el cuadro clave.

La interpretación de color solicitada y verificada del encoder es BT.709, rango limitado, SDR. El visor GPU y la fuente virtual usan esa interpretación. Los cambios de perfil se hacen con captura detenida.
