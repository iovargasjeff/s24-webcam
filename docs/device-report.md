# Informe del equipo

Fecha del sondeo: 15 de noviembre de 2026.

## PC y toolchain

| Componente | Observación |
|---|---|
| Windows API | `Win32_OperatingSystem` informa Windows 11 Home, 64 bits, versión 10.0.26200, build 26200. |
| Etiqueta del registro | `Get-ComputerInfo` aún devuelve `WindowsProductName: Windows 10 Home`; se conserva la salida de ambas fuentes porque el valor del registro no coincide con la versión del sistema operativo reportada por CIM. |
| Windows SDK | 10.0.26100.0; supera el mínimo de Windows 11 22000 requerido por Media Foundation Virtual Camera. |
| MSVC | Visual Studio Build Tools 18.5.0, MSVC 19.50.35729.0. |
| CMake / Ninja | 3.29.2 / 1.12.0. |
| JDK / Gradle wrapper | Temurin 21.0.9 / Gradle 8.13. |
| Android Gradle Plugin / Kotlin | 8.13.2 / 2.2.20. |
| ADB | Platform Tools disponible en `%LOCALAPPDATA%\\Android\\Sdk\\platform-tools\\adb.exe`; el S24 aparece autorizado como `<serial-del-telefono>`. |

La compilación informa que el sistema operativo es Windows 11 10.0.26200. La columna `WindowsProductName` es una etiqueta de registro heredada y no cambia el número de build utilizado por Windows.

## Samsung Galaxy S24

Dispositivo conectado: Samsung Galaxy S24, modelo `SM-S921U`, producto `e1qsqw`, Android 16 (API 36). La propiedad de One UI reporta `ro.build.version.oneui=80000` (serie 8.0). La autorización ADB funciona. El saludo de capacidades mostró al menos la cámara trasera lógica 0 (5.4 mm) y la frontal 1 (3.3 mm), ambas anunciadas como compatibles con 1920×1080.

La app consulta esos datos en Camera2 al conectar el teléfono. Muestra las cámaras reportadas y solo permite iniciar un perfil si la cámara seleccionada anuncia 1920×1080. No se deben inferir los nombres comerciales 0.6×/1×/3× ni rangos manuales desde este informe; deben copiarse de la respuesta completa de capacidades del dispositivo.

## Datos por completar con el S24

- CSC/región y parche de seguridad.
- Salida completa de capacidades de la app: cámaras lógicas/físicas adicionales, sensores manuales, rangos y modos de balance de blancos.
- Nombre del encoder H.264 seleccionado y soporte efectivo 1920×1080 a 30 FPS.
- Prueba de permiso denegado, cámara ocupada, cambio de lente, pantalla apagada, retirada y reconexión USB.
