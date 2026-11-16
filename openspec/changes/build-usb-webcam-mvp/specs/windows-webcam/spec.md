# Spec Delta

## Purpose

Publicar el video recibido del S24 como una cámara seleccionable en Windows 11, con vista previa, estados claros y continuidad ante desconexiones.

## ADDED Requirements

### Requirement: Vista previa y diagnóstico

La aplicación de PC SHALL mostrar video recibido, dispositivo seleccionado, estado de conexión, FPS recibidos y FPS entregados. SHALL distinguir autorización pendiente, cámara ocupada y desconexión.

#### Scenario: Captura activa
- **WHEN** la PC recibe una sesión válida del S24
- **THEN** muestra la vista previa y estadísticas actualizadas sin grabar el video por defecto.

#### Scenario: Cámara ocupada
- **WHEN** el teléfono informa que otra aplicación usa la cámara
- **THEN** la PC presenta ese motivo y permite volver a intentar después de liberarla.

### Requirement: Cámara seleccionable por otras aplicaciones

El sistema SHALL ofrecer una cámara virtual en Windows 11, con salida inicial 1920×1080 a 30 FPS y orientación correcta, seleccionable en OBS, Meet y Zoom en el entorno de prueba documentado.

#### Scenario: Uso en una aplicación consumidora
- **WHEN** el usuario selecciona la cámara virtual en cada una de las aplicaciones de prueba con transmisión activa
- **THEN** la aplicación recibe video del S24 con orientación y colores correctos.

### Requirement: Continuidad durante interrupciones

La cámara virtual SHALL mantener un formato de salida estable mientras cambia la lente o se interrumpe el enlace USB. SHALL mostrar una imagen de estado durante la desconexión y reanudar el video al recuperarse la sesión sin exigir volver a seleccionarla.

#### Scenario: Cable retirado durante una reunión
- **WHEN** se desconecta el cable mientras una aplicación consume la cámara virtual
- **THEN** la cámara permanece seleccionada, entrega una imagen de desconexión y vuelve al video cuando se restablece la sesión.

### Requirement: Flujo acotado y recuperación de atrasos

El sistema SHALL evitar crecimiento continuo de las colas de video y recuperar una imagen decodificable si se acumula atraso. SHALL informar pérdidas o pausas y mantener separación entre video anterior y la sesión actual.

#### Scenario: Receptor temporalmente lento
- **WHEN** la PC no puede procesar cuadros al ritmo recibido
- **THEN** se acota el atraso y se recupera video válido, sin aumentar indefinidamente memoria ni retraso.

### Requirement: Validación reproducible del MVP

La entrega SHALL documentar compilación, instalación, permisos, versiones del entorno y resultados reales de estabilidad, latencia y recuperación. SHALL distinguir metas de rendimiento de resultados medidos.

#### Scenario: Cierre de validación en hardware
- **WHEN** se declara terminado el MVP
- **THEN** existen resultados de 20 reconexiones, una sesión de una hora y pruebas de cámara virtual en las aplicaciones indicadas; las verificaciones pendientes impiden declarar la validación completa.
