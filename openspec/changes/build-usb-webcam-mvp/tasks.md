# Tasks

Dos tareas secuenciales por petición del usuario. Cada una agrupa implementación, pruebas y documentación de su fase. Ambas siguen pendientes; la planificación no acredita funcionalidad implementada.

Antes de implementar, leer `proposal.md`, `design.md` y las dos especificaciones en `specs/` dentro de este cambio. Las recomendaciones siguientes concretan el enfoque sin añadir tareas ni ampliar el alcance. Registrar decisiones y resultados en `docs/`; no marcar una tarea completa solo porque compila o funciona con datos simulados.

## 1. Transmisión USB nativa de extremo a extremo

- [ ] 1.1 Crear las apps C++/Kotlin y completar el flujo Camera2 → MediaCodec H.264 → ADB → decodificación/vista previa en PC; verificar builds reproducibles, video 1080p30 durante 10 minutos y una prueba inicial de activación de cámara virtual, dejando protocolo, diagnóstico del S24 y resultados documentados.

Alcance de esta tarea: verificar Windows 11, Android/One UI y herramientas; crear CMake y Gradle; consultar capacidades reales; implementar permisos e inicio/detención, extremos locales separados de video/control, negociación versionada, tamaños acotados y estadísticas. Probar autorización pendiente, permiso rechazado, mensajes inválidos y cámara ocupada. Documentar comandos de compilación y ejecución, requisitos y formato de protocolo. Si falta hardware, registrar exactamente lo pendiente y no marcar la tarea completa.

Salida revisable: APK de desarrollo, ejecutable de PC, código de la prueba de fuente virtual, `docs/protocol.md`, `docs/device-report.md`, guía de ejecución y evidencia del flujo real. El video en una ventana todavía no constituye el MVP completo.

### Recomendaciones para implementar la tarea 1.1

- **Comprobar el equipo antes de fijar parámetros:** registrar versión de Windows, modelo/variante del S24, Android/One UI, cámaras accesibles, modos, codificadores y rangos manuales. Verificar SDK, JDK, MSVC, CMake, Windows SDK y ADB. Si falta una capacidad necesaria, documentar el hallazgo antes de cambiar arquitectura o alcance.
- **Construir primero el recorrido completo más pequeño:** una cámara, 1080p30, H.264 y vista previa por USB. No empezar por 4K, efectos, una interfaz compleja o Wi-Fi. Fijar versiones de dependencias y documentar builds desde una copia limpia del repositorio.
- **Mantener la captura fuera de la interfaz:** Camera2 y MediaCodec en ejecución dedicada; entregar imágenes mediante Surface y evitar convertir cada cuadro a Bitmap/JPEG. Utilizar codificación por hardware cuando sea compatible y comprobar el componente elegido. Empezar sin B-frames; no tratar `KEY_LOW_LATENCY` de Android como una opción universal de codificación.
- **Acotar recursos desde el inicio:** límites explícitos para tamaño de paquete, memoria y colas; recepción y decodificación fuera del hilo de UI. Medir antes de intentar eliminar todas las copias o añadir código NDK. En C++, usar RAII para sockets, handles y referencias COM; en Android, cerrar sesiones, superficies y códecs de forma determinista.
- **Hacer robusto el protocolo:** documentar encuadre, endianness, unidades, límites, versión y errores. Manejar lecturas/escrituras parciales de TCP, mensajes truncados, cierre durante un paquete y tiempos de espera. No asumir que una lectura equivale a un cuadro. Probar estos casos con datos controlados, además de usar el S24.
- **Cuidar la compresión y el estado:** enviar SPS/PPS y un cuadro clave al iniciar o reconstruir el flujo. Si se acumula atraso, recuperar una secuencia decodificable; no descartar cuadros comprimidos arbitrariamente. Separar comandos del video para que los ajustes no queden esperando una cola de imágenes.
- **Limitar el alcance de ADB:** usar el serial seleccionado y extremos locales, sin abrir depuración TCP a la red ni ejecutar `adb kill-server`. Usar Platform Tools instalado localmente; revisar licencias antes de redistribuirlo. No desactivar Auto Blocker u otras protecciones automáticamente.
- **Respetar el ciclo de vida Android:** pedir permisos comprensibles, iniciar la cámara mediante una acción permitida y mantener indicador de captura. Verificar las restricciones del servicio en primer plano para la versión objetivo. Un permiso revocado o un cierre forzado debe producir un estado claro, no un bucle silencioso.
- **Reducir el riesgo de integración pronto:** probar registro, activación y retirada de una fuente de cámara virtual pequeña en esta fase. Conservar el procedimiento reproducible para completar la publicación en la segunda tarea.

## 2. Webcam utilizable con controles y reconexión

- [ ] 2.1 Completar cámara virtual Windows 11, selección de lentes disponibles, controles manuales/automáticos, persistencia y reconexión del mismo S24; verificar video en OBS/Meet/Zoom, 20 reconexiones conservando la cámara seleccionada y una sesión de una hora, documentando mediciones, limitaciones y desinstalación.

Depende de 1.1. Implementar publicación NV12 con intercambio local acotado, formato virtual estable 1080p30 y pantalla de desconexión; selección de frontal/principal/ultra gran angular/teleobjetivo solo según capacidades; ISO, obturación, enfoque y balance de blancos compatibles. Validar valores y restaurar ajustes. Recrear sesión y reenvíos sin reiniciar ADB globalmente ni aceptar otro teléfono por accidente; cancelar reintentos al detener.

Aceptación: cámara virtual seleccionable y con colores/orientación correctos en cada aplicación de prueba; vuelve el video al reconectar sin reactivar anclaje ni volver a seleccionar cámara; no hay crecimiento continuo de memoria o atraso en una hora. Probar además cierre del receptor y suspensión/reanudación de Windows. Medir latencia completa y recuperación: metas iniciales <100 ms de vista previa y <3 s desde detección ADB, distinguiendo las metas de los resultados. Una desviación se registra y se evalúa antes de cerrar, sin ocultar pruebas pendientes. Añadir pruebas automatizadas útiles de encuadre del protocolo, rangos y transiciones de sesión, además de la validación en hardware.

Salida revisable: MVP USB completo, guía de configuración/registro/desregistro, resultados reproducibles en `docs/validation.md` y lista explícita de capacidades no disponibles en el S24 probado.

### Recomendaciones para implementar la tarea 2.1

- **Publicar una salida estable:** mantener 1920×1080/30 en la cámara virtual aunque cambie la lente o se desconecte el teléfono. Ajustar escala, orientación, stride, formato NV12 y color correctamente. La app consumidora debe continuar con la misma cámara seleccionada y recibir una imagen de estado durante la interrupción.
- **Diseñar el intercambio entre procesos:** la fuente virtual puede activarse fuera del proceso de UI. Usar memoria compartida acotada con sincronización y permisos locales; evitar lectura de cuadros a medio escribir. Probar cierre del receptor y consumidores lentos. Medir las copias antes de implementar texturas GPU compartidas.
- **Ofrecer solo controles reales:** no codificar a mano IDs de lentes ni asumir que 0,6×/1×/3× corresponden a cámaras accesibles. Resolver cámaras y capacidades consultando el dispositivo. Al cambiar de lente, revalidar ISO, exposición, enfoque, balance de blancos y modo de video; mostrar ajustes aceptados y valores efectivos cuando estén disponibles.
- **Coordinar automático y manual:** desactivar o configurar el automatismo correspondiente antes de aplicar valores manuales compatibles. Validar la relación entre exposición y FPS. No presentar un valor solicitado como aplicado sin confirmación ni prometer el procesamiento exclusivo del modo Pro de Samsung.
- **Tratar la reconexión como una sesión nueva:** invalidar datos viejos, cerrar el enlace anterior, reconstruir reenvíos y negociar capacidades/configuración antes de aceptar video. Volver a solicitar SPS/PPS y cuadro clave. Usar reintentos acotados, cancelables y sin sesiones duplicadas; restaurar únicamente ajustes válidos para la lente actual.
- **Conservar identidad y control del usuario:** reconectar al mismo serial autorizado y no cambiar a otro teléfono por disponibilidad. Detener cancela captura y recuperación. Si falta autorización, desbloqueo o permiso, mostrar la acción necesaria; no intentar eludir restricciones del sistema.
- **Medir el recorrido real:** registrar latencia de vista previa y de cada aplicación consumidora por separado. No restar timestamps de relojes no sincronizados ni confundir FPS con latencia. Documentar método, iluminación, lente, perfil, conexión, versiones y comportamiento térmico. Las metas de 100 ms/3 s no son resultados garantizados.
- **Probar los fallos que afectan al uso diario:** 20 reconexiones, cambios repetidos de lente, permiso revocado, cámara ocupada, suspensión de PC y cierre/reapertura del receptor y consumidores. Ejecutar una hora con memoria y colas observables; guardar evidencia y corregir acumulaciones o recursos retenidos antes de cerrar.
- **Dejar crecimiento sencillo:** mantener módulos de captura, transporte y publicación separados dentro de las dos apps. No añadir microservicios, nube, sistema de plugins ni WebRTC a este cambio. Documentar puntos de extensión y limitaciones; Wi-Fi tendrá su propio cambio y pruebas.
- **Entregar un MVP reproducible:** guía desde compilación hasta uso, registro/desregistro de cámara y recuperación de errores comunes. No almacenar imágenes ni secretos en logs. Marcar esta tarea completa únicamente después de verificar el flujo real en las aplicaciones objetivo y declarar con precisión cualquier limitación.

## Workflow follow-up

- Revisar la entrega y archivar este cambio con OpenSpec después de completar y verificar ambas tareas.
- Abrir otro cambio para Wi-Fi con WebRTC; no añadirlo implícitamente a estas dos tareas.
