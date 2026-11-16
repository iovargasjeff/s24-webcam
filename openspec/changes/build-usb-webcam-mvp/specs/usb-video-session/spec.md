# Spec Delta

## Purpose

Permitir que el usuario transmita la cámara del S24 a su PC por cable, ajuste la captura y recupere la sesión después de una desconexión.

## ADDED Requirements

### Requirement: Inicio autorizado de transmisión USB

El sistema SHALL transmitir únicamente desde el teléfono seleccionado y autorizado, con permiso de cámara y una acción de inicio del usuario. No SHALL exigir anclaje USB, root ni conexión a Internet.

#### Scenario: Inicio normal
- **WHEN** el usuario inicia la transmisión con el S24 autorizado conectado y permisos concedidos
- **THEN** la PC recibe video de la cámara elegida sin activar anclaje USB.

#### Scenario: Falta autorización o permiso
- **WHEN** el teléfono no está autorizado o el permiso de cámara fue rechazado
- **THEN** el sistema no inicia captura y muestra el paso necesario para habilitarla.

### Requirement: Capacidades reales de captura

El sistema SHALL presentar las lentes, modos de captura y controles disponibles en el teléfono. SHALL rechazar configuraciones incompatibles sin dejar inutilizable la sesión y permitir 1080p30 cuando el conjunto de captura y codificación lo soporte.

#### Scenario: Diagnóstico del S24
- **WHEN** la PC consulta las capacidades del teléfono
- **THEN** recibe las lentes accesibles y los modos y rangos admitidos, sin inventar soporte para lentes o controles.

#### Scenario: Modo no admitido
- **WHEN** el usuario solicita una combinación de resolución y FPS no admitida
- **THEN** recibe un error comprensible y puede conservar o seleccionar una configuración válida.

### Requirement: Controles remotos de cámara

El sistema SHALL permitir seleccionar lentes disponibles y ajustar exposición automática/manual, ISO, obturación, enfoque y balance de blancos cuando sean compatibles. SHALL confirmar los valores aceptados y guardar la última configuración válida.

#### Scenario: Cambio de lente y ajustes
- **WHEN** el usuario selecciona una lente disponible y aplica controles compatibles desde la PC
- **THEN** el video refleja el cambio y la PC muestra la configuración aceptada; se admite una pausa breve por reconfiguración.

#### Scenario: Control no disponible
- **WHEN** una lente no permite un control manual
- **THEN** la interfaz lo deshabilita e informa el motivo sin interrumpir la captura válida.

### Requirement: Recuperación del mismo dispositivo

El sistema SHALL intentar recuperar automáticamente la transmisión del mismo S24 autorizado tras reconectar el cable, restaurando ajustes compatibles y descartando datos de la sesión anterior. Si faltan permisos o autorización SHALL explicar la acción necesaria.

#### Scenario: Desconexión y reconexión
- **WHEN** el usuario retira y vuelve a conectar el cable durante una sesión iniciada y el teléfono sigue autorizado y habilitado para capturar
- **THEN** el video se recupera sin reiniciar las aplicaciones ni reactivar anclaje USB, conservando los ajustes compatibles.

#### Scenario: Otro teléfono conectado
- **WHEN** aparece un dispositivo distinto del seleccionado
- **THEN** no se transmite su cámara sin selección y autorización explícitas.

### Requirement: Detención y privacidad

El sistema SHALL mostrar un indicador de captura en el teléfono, liberar la cámara al detener y no guardar video ni imágenes por defecto. SHALL permitir cancelar los intentos de recuperación.

#### Scenario: Detención durante recuperación
- **WHEN** el usuario detiene la sesión mientras se intenta reconectar
- **THEN** se cancelan los reintentos y una conexión posterior no reinicia la captura sin una nueva acción de inicio.

### Requirement: Compatibilidad de sesión

El sistema SHALL comprobar la versión de protocolo y rechazar versiones incompatibles o mensajes inválidos sin aplicar controles ni mezclar datos entre sesiones.

#### Scenario: Mensaje incompatible
- **WHEN** el receptor recibe una versión no compatible o un paquete con tamaño inválido
- **THEN** rechaza el intercambio de forma controlada y muestra un error de sesión recuperable.
