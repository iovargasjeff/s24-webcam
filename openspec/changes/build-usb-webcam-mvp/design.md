# Design

## Context

El proyecto contiene únicamente documentación y carpetas reservadas; no hay código de Android o PC. Consultar `proposal.md` para la motivación y `PLAN_MVP.md` para el estudio previo. El objetivo de plataforma es Windows 11 y Galaxy S24; verificar las versiones y capacidades al iniciar la implementación, sin sustituir silenciosamente la plataforma si el equipo real es incompatible.

OpenSpec es una dependencia local de desarrollo fijada a 2.0.0. Node/npm no forma parte del runtime de las aplicaciones.

## Goals / Non-Goals

**Goals:** dos aplicaciones nativas, comunicación versionada y salida de cámara estable. Entrega en dos tareas secuenciales completas con aceptación incorporada. Separar captura, transporte y publicación lo suficiente para añadir Wi-Fi sin rehacer los controles.

**Non-Goals:** diseñar anticipadamente plugins, backend, SDK multiplataforma o un transporte universal. WebRTC se integra después mediante un adaptador específico; no se presupone compatibilidad directa con el flujo USB.

## Decisions

### Aplicaciones y módulos

Android: Kotlin/Compose, `CameraController`, `EncoderController`, `UsbSession` y persistencia local. Camera2 entrega a una Surface de MediaCodec H.264 sin B-frames; comenzar en SDR/1080p30. Consultar cámaras lógicas/físicas y rangos antes de ofrecer controles. Una acción del usuario inicia captura conforme a las restricciones de Android; utilizar servicio en primer plano de cámara cuando corresponda.

PC: C++20/CMake/MSVC, interfaz Win32 pequeña, recepción y decodificación mediante Media Foundation/D3D11, y componentes `AdbTransport`, `SessionController`, `VideoDecoder`, `FramePublisher` y fuente de cámara virtual. Se descarta C# para evitar un segundo lenguaje en la PC; una interfaz más elaborada puede añadirse después. CameraX simplificaría compatibilidad, pero Camera2 ofrece el control específico buscado.

### Transporte USB

Utilizar Platform Tools local y seleccionar el dispositivo por serial. Crear dos reenvíos ADB a endpoints de la app Android ligados a loopback: video binario y controles JSON. Elegir ADB por detección y reconexión del equipo autorizado; no se afirma que sea más rápido que anclaje USB. Anclaje y USB Accessory se aplazan para evitar otros flujos de configuración y drivers.

Negociar versión de protocolo, sesión y capacidades antes de transmitir. Cada paquete binario lleva longitud acotada, tipo, sesión, secuencia y timestamp. Separar configuración SPS/PPS, cuadro clave y cuadros dependientes. Documentar límites y formato exactos en `docs/protocol.md` durante la primera tarea. Los comandos tienen identificador, respuesta y valores aceptados; las capacidades definen los controles ofrecidos.

Si crece el atraso, vaciar la sesión atrasada de forma controlada y solicitar un cuadro clave/configuración; no descartar arbitrariamente cuadros dependientes. Desacoplar los controles del flujo de video. Validar longitudes antes de reservar memoria.

### Publicación en Windows

Usar una fuente multimedia propia registrada mediante Media Foundation Virtual Camera. Separar receptor/UI y fuente activable mediante Windows Frame Server. Intercambiar cuadros NV12 mediante un mapa global de tamaño fijo con slots versionados. Frame Server activa la fuente bajo Local Service en Session 0: la fuente crea el mapa con ACL limitada a Local Service, SYSTEM y el SID del usuario actual; la app normal solo lo abre. Así no se requiere que la interfaz tenga `SeCreateGlobalPrivilege` ni elevarla en cada inicio. El lector copia un slot a un snapshot y comprueba su versión antes de publicarlo para no exponer un cuadro parcialmente escrito. Comenzar con copias medidas; optimizar a texturas compartidas solo si hace falta.

Mantener salida 1920×1080/30, ajustar escala/orientación y entregar imagen de estado durante desconexiones. Captura a 60 FPS es opcional y no implica anunciar una salida virtual a 60 FPS en este MVP. Realizar pronto una prueba de activación de la fuente para descubrir problemas de COM/registro y de procesos consumidores.

### Máquina de estados y recuperación

Estados: sin dispositivo, autorización pendiente, conectando, transmitiendo, recuperando y detenido. Ante pérdida: invalidar sesión, cerrar recursos del enlace y mantener la cámara virtual. Ante regreso del mismo serial: reconstruir reenvíos, negociar sesión nueva, restablecer codificador/decodificador y restaurar ajustes compatibles. Aplicar reintentos acotados y cancelar al detener. No ejecutar un `adb kill-server` global que interrumpa otras herramientas.

La reconexión presupone permisos y autorización vigentes y que Android permita la captura. No intentar eludir bloqueos del teléfono ni iniciar cámara en segundo plano fuera de las reglas del sistema. Comunicar el paso manual necesario en esos casos.

### Dos fases de entrega

Fase 1: aplicaciones compilables y video USB real con estadísticas; prueba inicial de cámara virtual. Fase 2: publicación completa, controles, selección de lente, persistencia y recuperación, más validación final. Las verificaciones pequeñas ocurren dentro de cada fase; no son tareas ni fases adicionales.

## Risks / Trade-offs

- Lentes o controles no expuestos por Samsung → inventariar y deshabilitar lo no compatible; no prometer equivalencia con el modo Pro propietario.
- Registro/activación de la fuente virtual → prueba temprana en Windows 11 y procedimiento documentado de registro y retirada.
- ADB no autorizado, vencimiento de autorización o Auto Blocker → estado y ayuda explícitos; no cambiar protecciones sin informar al usuario.
- Calentamiento y copias entre CPU/GPU → 1080p30 primero, colas acotadas y medición durante una hora.
- Windows u otras apps añaden buffers → medir vista previa y consumidores por separado; no inferir latencia total del tiempo de red.
- Dos tareas grandes reducen visibilidad intermedia → conservar criterios y evidencia por fase en documentación, sin multiplicar checkboxes.
- No hay un S24 conectado durante la planificación → las pruebas físicas quedan pendientes y no pueden marcarse como aprobadas por compilar o simular paquetes.

## Migration Plan

No hay sistema anterior que migrar. Compilar e instalar el APK de desarrollo, usar ADB local y ejecutar el receptor en Windows 11. Documentar registro de la cámara virtual y desregistro/desinstalación para revertir el prototipo. Mantener intactas las demás cámaras del equipo.

Metas para orientar ajustes: vista previa USB inferior a 100 ms y recuperación inferior a 3 segundos desde detección ADB. Son objetivos, no garantías ni resultados actuales. Registrar métodos, equipo, tiempos reales, 20 reconexiones y sesión de una hora. No restar relojes de PC y Android sin sincronización; usar medición visual externa para el recorrido completo.
