# S24 Webcam

Usa tu celular Android como webcam de una PC Windows 11 por cable USB. Permite elegir lente, controlar la exposición y configurar la calidad desde la PC. El video aparece como **S24 Webcam (Windows Virtual Camera)** para que otras aplicaciones puedan seleccionarlo como cámara.

**Versión 0.1: MVP experimental.** Hay captura real y cámara virtual comprobadas con un Galaxy S24. Siguen pendientes la validación prolongada, pruebas específicas en OBS/Meet/Zoom y la comprobación en la interfaz de la última corrección de recuperación. [Resultados y pendientes](docs/validation.md).

## Funciones

- USB con ADB: sin anclaje USB, nube ni servidor en Internet.
- Captura Camera2 y codificación H.264 de hardware con Kotlin.
- Receptor nativo C++20 con visor Direct3D 11 y superficies DXGI.
- Selección de lentes y controles de ISO, obturación, enfoque y balance de blancos, según capacidades.
- Perfiles 1080p30, 1080p60 y 4K30, con bitrate configurable.
- Servicio que puede continuar con la pantalla apagada después de iniciarlo.
- Recuperación del mismo teléfono autorizado; falta completar el ensayo de reconexiones.
- Salida virtual estable **1080p30**, incluso con captura 4K o 60 FPS.

La app transmite video; **no guarda grabaciones ni incluye audio del teléfono**. Wi-Fi queda para otra versión.

## Dispositivos compatibles

Solo se declara probado el equipo efectivamente utilizado. Los demás casos requieren verificación.

| Dispositivo o plataforma | Estado | Detalles |
|---|---|---|
| **Samsung Galaxy S24 SM-S921U** | **Probado** | Android 16/API 36 y One UI reportada 8.0. Captura principal 1080p30, 1080p60 y 4K30 en sesiones cortas; también se observó video frontal. |
| Galaxy S24 de otras regiones o variantes | Por verificar | Las lentes expuestas y los modos pueden variar. |
| Galaxy S24+ / S24 Ultra | Por verificar | No se probaron; no se presupone compatibilidad por pertenecer a la familia S24. |
| Otros Android 10/API 29 o superior | Compatibilidad potencial, sin probar | Requieren Camera2, MediaCodec AVC/H.264 con entrada Surface, un perfil soportado y ADB USB autorizado. |
| Android anterior a 10/API 29 | No compatible | El APK declara minSdk 29. |
| **Windows 11 Home x64, build 26200** | **Probado** | Visor Direct3D 11 y publicación mediante Windows Camera Frame Server. |
| Otros Windows 11 x64, build 22000 o superior | Por verificar | Requieren Media Foundation y controlador gráfico con procesamiento de video Direct3D 11. |
| Windows 10, macOS y Linux | No soportados por la app de PC actual | Esta implementación usa la API de cámara virtual de Windows 11. |

La app consulta las cámaras y perfiles del dispositivo; no fija IDs de lentes para todos los modelos. Un perfil anunciado no garantiza estabilidad térmica durante una sesión prolongada.

## Calidad

| Perfil | Bitrate objetivo por defecto | Uso orientativo |
|---|---:|---|
| 1080p30 | 20 Mbit/s | Punto de partida para videollamadas |
| 1080p60 | 24 Mbit/s | Mayor fluidez de captura y vista previa |
| 4K30 | 40 Mbit/s | Mayor detalle de captura y vista previa |

La cámara virtual sigue en **1920×1080 a 30 FPS**. A 60 FPS puede bajar la nitidez con poca luz o por disponer de menos datos de compresión por cuadro.

En pruebas directas de 15 segundos, incluyendo el arranque, se obtuvieron 27,6 FPS en 1080p30, 55,1 en 1080p60 y 27,7 en 4K30. Estas cifras describen cadencia en un equipo concreto, **no latencia de movimiento a pantalla**. La última corrección de recuperación aún necesita repetirse en la app completa.

## Compilar

Los APK, EXE y DLL se generan localmente y están excluidos de Git. No hay instaladores publicados en este repositorio inicial.

Requisitos: Windows 11 x64, Visual Studio Build Tools con C++ de escritorio, Windows SDK con Media Foundation Virtual Camera, CMake 3.26 o superior y Ninja. Para Android: SDK Platform 35 y JDK; el desarrollo se verificó con Temurin 21 y Gradle wrapper 8.13, con destino JVM 17.

Configura el SDK con ANDROID_HOME/ANDROID_SDK_ROOT o con un android/local.properties propio, excluido de Git.

Desde android/:

    .\gradlew.bat assembleDebug

APK generado: android/app/build/outputs/apk/debug/app-debug.apk.

Desde pc/:

    powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1

El script detecta MSVC y restaura WIL desde NuGet con versión y SHA-256 fijados. El ejecutable S24Webcam.exe y S24VirtualCamera.dll quedan en pc/build/.

## Conectar el teléfono

1. Instala Android SDK Platform Tools. ADB no se redistribuye aquí.
2. Habilita depuración USB, conecta un cable de datos y autoriza la PC desde el teléfono desbloqueado.
3. Comprueba que adb devices -l muestra el teléfono como device.
4. Instala el APK desde la raíz del repositorio:

       adb install -r android\app\build\outputs\apk\debug\app-debug.apk

5. Abre S24 Webcam en el teléfono, concede permiso de cámara y pulsa **Iniciar servicio de cámara**.
6. Abre pc/build/S24Webcam.exe, elige el teléfono y pulsa **Conectar**.
7. Elige lente, perfil y bitrate; pulsa **Iniciar**.

Para cambiar el perfil, pulsa **Detener**, selecciona otro modo e inicia de nuevo. Una vez iniciado el servicio desde la app visible puedes apagar la pantalla. Reiniciar el teléfono, forzar el cierre o revocar permisos puede requerir abrir la app otra vez.

## Usarla en videollamadas

La vista previa no necesita instalar la cámara virtual. Para agregarla a Windows, ejecuta una vez desde la raíz del repositorio en PowerShell **como administrador**:

    powershell -NoProfile -ExecutionPolicy Bypass -File .\pc\Install-VirtualCamera.ps1

Luego:

1. Abre %ProgramFiles%/S24Webcam/S24Webcam.exe.
2. Pulsa **Registrar cámara virtual**.
3. Conecta el S24 e inicia la transmisión.
4. Selecciona **S24 Webcam (Windows Virtual Camera)** en la videollamada.
5. Mantén el receptor de PC abierto y transmitiendo. Si la lista de cámaras no se actualiza, cierra y vuelve a abrir la aplicación o pestaña.

En OBS, agrega un **Dispositivo de captura de video** y elige **S24 Webcam (Windows Virtual Camera)**. Con **Tipo de resolución/FPS → Personalizado**, selecciona **1920×1080** y los mismos FPS que en S24 Webcam: **30** o **60**. Si OBS ofrece **NV12**, selecciónalo. Para NV12, usa **Rec. 709** y **rango parcial** si configuras el color manualmente. La captura 4K conserva su resolución en la vista previa y sale a 1080p30 por la cámara virtual.

Si actualizas una instalación anterior, cierra los programas que estén usando la cámara y vuelve a ejecutar el instalador como administrador para actualizar la fuente que carga Windows.

Para desinstalar, ejecuta como administrador:

    powershell -NoProfile -ExecutionPolicy Bypass -File .\pc\Uninstall-VirtualCamera.ps1

La configuración local del usuario se conserva.

## Arquitectura y carpetas

    Camera2 -> Surface -> MediaCodec H.264 -> ADB USB
                                                |
                                    receptor acotado C++20
                                                |
                                 Media Foundation / superficies DXGI
                                                |
                                   visor Direct3D / último cuadro
                                                |
                                     NV12 1080p compartido
                                                |
                                    cámara virtual Windows 11

- android/: app Kotlin/Compose, captura, codificación y transporte.
- pc/: receptor Win32/C++, visor GPU, fuente virtual y diagnóstico.
- docs/: protocolo, dispositivos observados y resultados.
- openspec/: especificaciones, diseño y seguimiento de las dos fases originales.
- PLAN_MVP.md: decisiones y ampliaciones autorizadas.

Node/npm solo sirve para OpenSpec, no para ejecutar las apps:

    npm ci
    npm run spec:validate

## Estado del MVP

Se publica una primera versión experimental para evaluar el flujo. **No se declara cerrada la aceptación original de OpenSpec**: faltan sesiones prolongadas, veinte reconexiones físicas, ensayos de fallos y la validación de las aplicaciones consumidoras. La última corrección del reinicio del decodificador durante recuperación compila, pero requiere comprobarse de nuevo en la interfaz. Las tareas siguen abiertas.

## Documentación y terceros

- [Protocolo](docs/protocol.md)
- [Equipo probado](docs/device-report.md)
- [Resultados y límites de validación](docs/validation.md)
- [Comparación de calidad](docs/quality-comparison.md)
- [Plan de arquitectura](PLAN_MVP.md)
- [Avisos de terceros](pc/virtual_camera/THIRD_PARTY_NOTICES.md)

Se conservan los avisos y las condiciones MIT del ejemplo Microsoft Windows-Camera adaptado. No se ha elegido una licencia general para el código original del proyecto; la licencia MIT del ejemplo solo se aplica a los archivos de terceros correspondientes.
