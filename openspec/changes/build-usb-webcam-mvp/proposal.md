# Proposal

## Why

Usar el Galaxy S24 como webcam con controles desde la PC y recuperación al volver a conectar el cable. Se necesita un MVP nativo pequeño, comprobable en el dispositivo real y preparado para añadir Wi-Fi después.

## What Changes

- Crear las aplicaciones nativas C++ para Windows 11 y Kotlin para Android dentro de `pc/` y `android/`.
- Transmitir cámara directa por USB con ADB, Camera2 y H.264 por hardware; vista previa 1080p30 y estadísticas básicas.
- Añadir cámara virtual de Windows, selección de las lentes disponibles, controles manuales y persistencia de ajustes.
- Recuperar la sesión al reconectar el S24 autorizado sin reactivar anclaje USB.
- Entregar en exactamente dos fases/tareas: transmisión USB y finalización de la webcam con controles y recuperación.
- Mantener fuera del cambio Wi-Fi, cambio automático de transporte, 4K, HDR, H.265, audio, grabación y distribución comercial.

## Capabilities

### New Capabilities

- `usb-video-session`: captura, negociación, transmisión USB, controles de cámara y recuperación de sesión.
- `windows-webcam`: vista previa, cámara virtual, publicación de cuadros y experiencia de conexión en PC.

### Modified Capabilities

Ninguna. No existen especificaciones ni implementaciones previas.

## Impact

Se crearán proyectos de compilación y código en `pc/` y `android/`, y documentación de protocolo, configuración y mediciones en `docs/`. Se utilizarán Android SDK/JDK, MSVC/Windows SDK/CMake y una instalación local de Platform Tools; Node/npm sirve solo para OpenSpec. Es necesario verificar Windows 11, One UI y capacidades reales del S24 antes de elegir los modos efectivos. No hay cambios en servicios externos ni infraestructura.
