# Plan de migración híbrida a Rust y corrección de calidad, FPS y UX móvil

Este documento define el análisis técnico y el plan de ejecución para evolucionar **S24 Webcam** hacia una arquitectura híbrida (**Rust + C++ + Kotlin**), resolviendo durante la migración los problemas reales detectados en color/contraste, pérdida de FPS y usabilidad en Android.

---

## 1. Resumen ejecutivo de decisiones

| Componente | Lenguaje actual | Lenguaje objetivo | Motivo técnico |
|---|---|---|---|
| **Receptor de PC (`S24Webcam.exe`)** | C++20 + Win32 manual | **Rust** (`windows-rs`, `egui`/`winit`, `serde`) | Elimina boilerplate Win32/CMake/WIL, aporta seguridad de concurrencia entre hilos (red, decodificador, GPU, cámara), mejora la UI y facilita integrar Spout2 y telemetría. |
| **Fuente de Cámara Virtual (`S24VirtualCamera.dll`)** | C++20 + C++/WinRT + WIL | **C++20 (se mantiene)** | Corre inyectada dentro del servicio del sistema **Windows Camera Frame Server** e implementa interfaces COM complejas (`IMFMediaSourceEx`, `IMFMediaStream2`, `IMFActivate`, `IKsControl`). Mantenerla en C++ evita reescribir COM de alto riesgo en `unsafe` Rust y permite mejorarla puntualmente. |
| **App Android (`android/`)** | Kotlin + Jetpack Compose | **Kotlin (se mantiene y mejora)** | APIs nativas (`Camera2`, `MediaCodec`, `ForegroundService`). Se mejora la visibilidad de estado real (`StateFlow`) y el arranque automático respetando las reglas de Android 14–16. |

> **Regla clave:** Migrar a Rust no arregla por sí solo el color ni los FPS; las mejoras provienen de corregir el pipeline GPU/color, la sincronización de frames y las colas, implementándolos ya limpios en la nueva arquitectura.

---

## 2. Diagnóstico verificado de los problemas actuales

### 2.1. Exceso de contraste y pérdida de calidad en la cámara virtual

**Evidencia observada en el repositorio (`docs/validation.md` y `pc/build/capture-*.log`):**
- Aunque Android solicita `BT.709` y `COLOR_RANGE_LIMITED`, el codificador hardware Qualcomm `c2.qti.avc.encoder` del Galaxy S24 entrega el flujo H.264 como **`BT.601 Full Range (0–255)`** (`decoded_color=BT.601 full`, `yuvj420p/bt470bg`). Con entrada `Surface` en `MediaCodec`, `KEY_COLOR_RANGE` solo sugiere metadatos VUI y no obliga al ISP/encoder a remapear los píxeles.
- **Visor nativo ([GpuPreview.cpp](../pc/src/GpuPreview.cpp)):** Convierte en **un solo paso GPU** el `NV12 BT.601 Full` directamente a `DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709`. Por eso el visor nativo se ve fiel y sin contraste artificial.
- **Cámara virtual ([VirtualCameraOutput.cpp](../pc/src/VirtualCameraOutput.cpp) → [SimpleFrameGenerator.cpp](../pc/virtual_camera/source/SimpleFrameGenerator.cpp)):**
  1. Realiza una conversión intermedia `NV12 BT.601 Full` → `NV12 BT.709 Studio (16–235)` mediante `ID3D11VideoProcessor` (propenso a diferencias de driver/mejoras automáticas de video en NVIDIA/AMD/Intel sobre salidas NV12).
  2. Luego, apps consumidoras en Windows (Chrome/Meet, Discord, Zoom, DirectShow u OBS en modo automático) con frecuencia **ignoran `MF_MT_VIDEO_NOMINAL_RANGE` y `MF_MT_YUV_MATRIX`** en cámaras virtuales. Si un frame se expande de rango limitado a completo con matriz o rango incorrectos, los negros (0–15) se aplastan y los blancos (236–255) se queman → **aspecto visual de exceso de contraste**.
  3. Cuando el consumidor solicita `RGB32`, `SimpleFrameGenerator.cpp` hace la conversión en CPU aplicando un único par UV a bloques 2×2 **sin interpolación bilineal de croma**, reduciendo nitidez en bordes de color.
  4. La cámara virtual está fija a **1080p**, reescalando cuando se captura en 4K30.

### 2.2. Pérdida de FPS y microcortes en la recepción

**Evidencia observada en el código y en los logs locales (`pc/build/capture-*.log` y `consumer-*.log`):**
- En pruebas locales: `capture-1920-30.log` registró `23.95 FPS`, `capture-1920-60.log` `47.86 FPS`, y el consumidor directo registró `distinct_fps=15.87` sobre `30.06 sample_fps` (y `29.16 distinct_fps` sobre `59.82 sample_fps`), además de `gpu_hresult=0x087A0001` (`DXGI_ERROR_INVALID_CALL`) en `capture-3840-30.log`.

**Seis cuellos de botella concretos identificados:**

1. **Stall síncrono GPU→CPU en [VirtualCameraOutput.cpp](../pc/src/VirtualCameraOutput.cpp#L160-L185):** Usa **una sola textura staging**, ejecuta `CopyResource` + `Flush()` y bloquea en un bucle de sondeo `Map(..., D3D11_MAP_FLAG_DO_NOT_WAIT)` con `sleep_for(1ms)`. Además crea y destruye un `ID3D11VideoProcessorInputView` en cada frame.
2. **Contención del contexto D3D11 inmediato entre hilos:** El hilo de UI (`present_preview`), el hilo `cameraWorker` (`output.publish`) y el decodificador MFT comparten el mismo `ID3D11Device` / `ID3D11DeviceContext` con lock global (`ID3D10Multithread`).
3. **Retención de superficies DXGI del decodificador (`IMFSample`):** [App.cpp](../pc/src/App.cpp#L766-L783) conserva `IMFSample` dentro de `latest_frame_` y `presented_frame_` hasta el siguiente frame. En 4K eso agota el pool interno de superficies del MFT (`MF_SA_MINIMUM_OUTPUT_SAMPLE_COUNT = 6`), frenando la decodificación o devolviendo `DXGI_ERROR_INVALID_CALL`.
4. **Colas comprimidas de solo 3 paquetes ([CameraStreamService.kt](../android/app/src/main/java/com/jeff/s24webcam/CameraStreamService.kt#L117) y [App.cpp](../pc/src/App.cpp#L811)):** Cualquier micro-pausa USB/ADB de ~50 ms llena la cola, la vacía por completo y espera el siguiente keyframe (`KEY_I_FRAME_INTERVAL = 1`), perdiendo hasta 1 segundo entero de video de golpe.
5. **Preview gobernado por `WM_TIMER` de 16 ms ([App.cpp](../pc/src/App.cpp#L220)):** `WM_TIMER` tiene baja prioridad y granularidad de ~15.6 ms, lo que genera jitter y cuadros saltados especialmente a 60 FPS.
6. **Desfase (*beat frequency*) en [SimpleMediaStream.cpp](../pc/virtual_camera/source/SimpleMediaStream.cpp#L244-L252):** La cámara virtual entrega muestras en su propio reloj interno independiente del productor. Cuando ambos relojes se desfasan ligeramente, el consumidor lee el mismo cuadro dos veces y se salta el siguiente, reduciendo los `distinct_fps`.

### 2.3. Fricción y falta de claridad en la app Android

- [MainActivity.kt](../android/app/src/main/java/com/jeff/s24webcam/MainActivity.kt) guarda el mensaje de estado solo en memoria local de la `Activity` (`mutableStateOf`). Al minimizar/cerrar y volver a abrir la app, **se pierde el estado real** y el usuario no sabe si el servicio ya está corriendo o transmitiendo.
- Requiere pulsar manualmente **"Iniciar servicio de cámara"** cada vez.
- **Restricción real de Android 14 / 15 / 16 (API 34–36):** `FOREGROUND_SERVICE_TYPE_CAMERA` depende de un permiso *while-in-use*. El sistema **prohíbe** arrancar un servicio foreground de cámara desde segundo plano (`BOOT_COMPLETED`, broadcasts o WorkManager), lanzando `ForegroundServiceStartNotAllowedException` / `SecurityException`. Por tanto, cualquier solución de auto-inicio real debe respetar esta política.

---

## 3. Soluciones técnicas diseñadas

### 3.1. Corrección definitiva de color y calidad (Shader HLSL determinista + Spout2)

1. **Un único pase de color por Shader HLSL propio en D3D11 (reemplazando `ID3D11VideoProcessor` para la salida):**
   - Leer las texturas `Y` (`R8_UNORM`) y `UV` (`R8G8_UNORM`) del frame NV12 decodificado en GPU mediante `ID3D11ShaderResourceView` con muestreo bilineal de hardware (`D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT`).
   - Aplicar explícitamente la matriz exacta según el `VideoColor` detectado (`BT.601 Full`, `BT.601 Limited`, `BT.709 Full`, `BT.709 Limited`):
     - **Salida A (`BGRA8_UNORM` Full 0–255):** Alimenta el visor nativo, la salida directa Spout2 y el modo `RGB32` de la cámara virtual. **Cero ambigüedad de rango ni matriz** y calidad visual idéntica al visor nativo en cualquier app de Windows.
     - **Salida B (`NV12` BT.709 Limited 16–235 exacto por Compute/Pixel Shader):** Para consumidores que prefieran o exijan NV12 (Zoom, Teams, Chrome, OBS en NV12). Al hacerse con coeficientes matemáticos explícitos en shader propio en vez de `ID3D11VideoProcessor`, se eliminan bugs de driver y filtros ocultos de contraste/realce de NVIDIA/AMD/Intel.
2. **Mejoras en `S24VirtualCamera.dll` (Contrato `SharedFrame v2`):**
   - Permitir que la memoria compartida transporte tanto **NV12 (BT.709 Limited exacto)** como **BGRA/RGB32 (ya convertido en GPU con croma bilineal)**, eliminando la conversión CPU por bloques 2×2 de `SimpleFrameGenerator.cpp`.
   - Declarar explícitamente `MF_MT_DEFAULT_STRIDE`, `MF_MT_YUV_MATRIX`, `MF_MT_VIDEO_NOMINAL_RANGE`, `MF_MT_VIDEO_PRIMARIES` y `MF_MT_TRANSFER_FUNCTION` en todos los `IMFMediaType`.
   - Añadir un ajuste configurable en el receptor Rust para elegir modo de salida virtual (`Automático NV12+RGB32` o `Forzar RGB32 sin ambigüedad` para apps problemáticas) y verificación automatizada de histograma/color en tests.
3. **Alternativa de señal directa sin pérdida para OBS (Spout2):**
   - Integrar **Spout2** mediante FFI C desde Rust (`SpoutLibrary`), compartiendo directamente la textura GPU `BGRA8_UNORM` (`D3D11_RESOURCE_MISC_SHARED`).
   - **Ventajas:** 0 copias GPU→CPU, 0 recompresión, 0 límite de 1080p30 (entrega **4K30** o **1080p60** reales a OBS con el plugin `obs-spout2-plugin`) y color 100% idéntico al visor nativo.
   - **Flujo recomendado para el usuario:**
     - **Videollamadas (Meet, Zoom, Discord, Teams):** Cámara virtual Windows (`S24 Webcam`) ya corregida en color y FPS.
     - **Grabación / Streaming en OBS (máxima calidad):** Señal directa **Spout2** activable con un toggle en la app Rust.

### 3.2. Eliminación de pérdidas de FPS y jitter

1. **Liberación inmediata de `IMFSample` DXGI:**
   - En el hilo de decodificación/GPU, en cuanto el MFT produce una superficie NV12, se ejecuta la copia/shader hacia texturas internas propias y se libera `IMFSample` de inmediato. El pool del decodificador nunca se satura (resuelve también `0x087A0001` en 4K).
2. **Ring buffer de 3 texturas staging (readback asíncrono GPU→CPU):**
   - En el frame `N`, se emite `CopyResource` a `staging[N % 3]` sin bloquear.
   - En el mismo ciclo, se mapea `staging[(N - 2) % 3]`, cuya transferencia PCIe ya completó → `Map()` instantáneo sin bucles `sleep_for(1ms)` ni stalls del pipeline.
   - Si no hay consumidor de cámara virtual activo (mapping no abierto o inactivo), **no se realiza ningún readback a CPU**.
3. **Un único propietario del `ID3D11DeviceContext`:**
   - Consolidar las operaciones D3D11 de video (shader de color, copia a staging ring, envío Spout2 y actualización de textura de preview) en un **hilo GPU dedicado**, eliminando la contención de locks entre UI, decodificador y cámara virtual.
4. **Render de vista previa dirigido por frames (sin `WM_TIMER`):**
   - Notificar a la ventana/renderer cuando existe un frame nuevo, con `DXGI_SWAP_EFFECT_FLIP_DISCARD` y `Present(0, DXGI_PRESENT_DO_NOT_WAIT)` o vsync adaptable, evitando saltos de 15.6 ms.
5. **Colas comprimidas y buffers TCP calibrados:**
   - Aumentar el buffer de envío/recepción TCP (`SO_SNDBUF`/`SO_RCVBUF`) a **512 KiB** (1 MiB para 4K).
   - Cambiar las colas de paquetes comprimidos de 3 a **10–12 paquetes** con descarte basado en **edad de timestamp (>150 ms)** en lugar de conteo rígido de 3 paquetes, evitando borrados masivos por ráfagas USB.
6. **Sincronización híbrida por Evento Win32 en `S24VirtualCamera.dll`:**
   - Crear un evento nombrado `Global\S24WebcamFrameEvent_<SID>` (con el mismo SDDL que el FileMapping).
   - El receptor Rust hace `SetEvent` tras actualizar `active_slot`.
   - En `SimpleMediaStream.cpp`, al vencer la ventana de entrega o estar cerca de ella, se espera brevemente a que llegue el nuevo frame (acotado para mantener cadencia estable y no congelar nunca el stream en "sin señal"). Esto alinea la fase productor–consumidor y lleva `distinct_fps` prácticamente a 30/60 reales.

### 3.3. Mejoras de la app Android (compatible con Android 14–16)

1. **Estado observable en tiempo real (`ServiceStateStore` con `StateFlow`):**
   - Un singleton en el proceso de la app expone `ServerStatus`:
     - `Stopped` (gris): servicio detenido.
     - `WaitingForPc` (ámbar): servidor activo, sockets ADB escuchando, listo para conectar.
     - `ConnectedIdle` (azul/verde): PC conectada por USB, esperando inicio de cámara.
     - `Streaming(lens, width, height, fps, bitrateMbps)` (verde/rojo LIVE): transmitiendo en vivo.
     - `Error(reason)` (rojo): error claro y accionable.
   - `MainActivity` observa este `StateFlow`: aunque cierres y vuelvas a abrir la app, **siempre muestra el estado real**.
2. **Evitar pulsar "Iniciar servidor" manualmente (3 mecanismos combinados, 100% válidos en Android 16):**
   - **Auto-inicio local persistente (`SharedPreferences`):** Switch guardado en disco *"Iniciar servidor automáticamente al abrir"* (activado por defecto). Al abrir la app con permiso de cámara ya concedido, el servicio arranca solo.
   - **Arranque automático desde la PC por ADB:** Cuando la app Rust intenta conectar y el socket aún no responde, ejecuta automáticamente:
     ```bash
     adb -s <serial> shell am start -n com.jeff.s24webcam/.MainActivity --ez autoStart true --ez minimizeAfterStart true
     ```
     Esto trae `MainActivity` al foreground (cumpliendo la regla estricta de `FOREGROUND_SERVICE_TYPE_CAMERA` en Android 16), arranca el servicio foreground y, si se solicitó `minimizeAfterStart`, envía la ventana atrás (`moveTaskToBack(true)`). *(Limitación inherente de Android 16: si el teléfono está bloqueado con PIN/huella, debe desbloqueársele una vez antes del primer inicio; una vez iniciado el servicio, la pantalla puede volver a apagarse).*
   - **Acceso rápido (`TileService` opcional en Ajustes Rápidos):** Permite encender/apagar el servidor desde la cortina de notificaciones sin buscar el ícono de la app.

---

## 4. Arquitectura objetivo del repositorio

```text
S24-Webcam/
├── android/                         # Kotlin + Compose (mejorado: StateFlow, autoStart, UI clara)
├── pc/
│   ├── virtual_camera/              # C++20 + C++/WinRT + WIL (S24VirtualCamera.dll)
│   │   ├── include/SharedFrameV2.h  # Contrato ABI C compartido (#[repr(C)] en Rust)
│   │   └── source/                  # SimpleMediaStream + Event sync + RGB32/NV12
│   ├── CMakeLists.txt               # Compila únicamente S24VirtualCamera.dll y s24_camera_probe
│   ├── Install-VirtualCamera.ps1    # Instala S24Webcam.exe (Rust) + S24VirtualCamera.dll (C++)
│   └── Uninstall-VirtualCamera.ps1
├── pc-rust/                         # Nuevo workspace Cargo (S24Webcam.exe)
│   ├── Cargo.toml
│   └── src/
│       ├── main.rs                  # Entrada + inicialización COM/MF/UI
│       ├── app/                     # Estado de UI (egui + winit + D3D11) y configuración TOML/INI
│       ├── adb/                     # Descubrimiento ADB, forward, auto-launch de MainActivity
│       ├── protocol/                # Framing binario S24V1 + JSON de control (serde)
│       ├── decoder/                 # Media Foundation H.264 MFT con IMFDXGIDeviceManager
│       ├── gpu/                     # D3D11 device, shaders HLSL de color, ring buffer staging (3 slots)
│       ├── output/
│       │   ├── vcam_shm.rs          # Escritor SharedFrame v2 + Win32 Event + registro MFCreateVirtualCamera
│       │   └── spout.rs             # Salida directa Spout2 (opcional, toggle en UI)
│       └── telemetry.rs             # Métricas reales: FPS captura, decodificados, publicados, drops, color
└── docs/
    └── rust-migration-plan.md       # Este documento
```

### Stack de crates recomendado para `pc-rust/`

- **`windows` (v0.58+):** Bindings oficiales de Microsoft para `Direct3D11`, `DXGI`, `MediaFoundation`, `Win32_System_Memory`, `Win32_System_Threading`, `Win32_Security`.
- **`winit` + `egui` + `egui-directx11`:** UI moderna con paneles de control (lente, ISO, obturación, enfoque, perfil, bitrate, modo de color, toggle Spout2, métricas en vivo) renderizando directamente sobre el mismo dispositivo D3D11 para vista previa **cero copia a CPU**.
- **`serde` + `serde_json` + `toml`:** Protocolo de control y configuración persistente local.
- **`crossbeam-channel`:** Colas acotadas sin locks pesados entre hilos (socket → decoder → GPU/outputs).
- **`tracing` + `tracing-subscriber`:** Logs estructurados en disco para diagnosticar color, FPS y reconexiones.
- **Spout2 (fase dedicada):** Enlace FFI a `SpoutLibrary` (DLL redistribuible o carga dinámica opcional con `libloading` para que la app funcione aunque Spout no esté presente).

---

## 5. Plan de ejecución por fases

### Fase 0 — Línea base y medición (antes de tocar arquitectura)
- [ ] Confirmar con `s24_camera_probe` y captura real en OBS / Cámara de Windows el histograma de salida actual (`Ymin/Ymax` y comparación de captura de pantalla visor nativo vs cámara virtual) para tener una métrica objetiva de antes y después.
- [ ] Documentar el contrato exacto `SharedFrame v2` en un header C (`pc/virtual_camera/include/SharedFrameV2.h`) compatible bit-a-bit con `#[repr(C)]` en Rust.

### Fase 1 — Mejoras en la app Android (Kotlin)
- [ ] Crear `ServiceStateStore` con `StateFlow<ServerUiState>` actualizado por `CameraStreamService`.
- [ ] Rediseñar `MainActivity.kt` con indicador visual inequívoco del estado (`Detenido` / `Listo esperando PC` / `Conectado` / `Transmitiendo en vivo` con resolución, FPS y lente), estado de permisos y botón de acción claro.
- [ ] Guardar preferencia local (`SharedPreferences`) para **auto-inicio al abrir la app**.
- [ ] Soportar extras de `Intent` (`autoStart`, `minimizeAfterStart`) para arranque asistido por ADB desde la PC sin tocar el teléfono (respetando las restricciones de Android 16).
- [ ] Ajustar `videoQueue` (de 3 a 10 paquetes con descarte por latencia >150 ms) y buffer de socket de envío (`512 KiB`).
- [ ] Validar en el Galaxy S24 (Android 16) que no ocurre `ForegroundServiceStartNotAllowedException` en aperturas normales, reaperturas ni lanzamientos por ADB.

### Fase 2 — Actualización de `S24VirtualCamera.dll` (C++) y contrato `SharedFrame v2`
- [ ] Actualizar `SharedFrame` a **v2**: incluir soporte para payload **BGRA/RGB32 (producido por GPU)** y **NV12 (BT.709 Limited exacto)**, metadatos de versión/formato y secuencia.
- [ ] Añadir sincronización híbrida mediante **Win32 Event** (`Global\S24WebcamFrameEvent_<SID>`) en `SimpleMediaStream.cpp` para eliminar el *beat frequency* y maximizar `distinct_fps`.
- [ ] Eliminar la conversión CPU 2×2 de baja calidad cuando el productor entrega RGB32 GPU, y verificar todos los atributos `IMFMediaType` (`MF_MT_DEFAULT_STRIDE`, `MF_MT_YUV_MATRIX`, `MF_MT_VIDEO_NOMINAL_RANGE`).
- [ ] Mantener `s24_camera_probe` y pruebas unitarias CTest pasando en 30/60 FPS y NV12/RGB32.

### Fase 3 — Núcleo del receptor en Rust (`pc-rust/`)
- [ ] Inicializar workspace Cargo en `pc-rust/` con `windows`, `serde`, `crossbeam-channel` y `tracing`.
- [ ] Portar y probar con tests unitarios:
  - Framing binario `S24V1` (`protocol/video.rs`) y mensajes JSON (`protocol/control.rs`).
  - Cliente ADB (`adb/`) con descubrimiento de serial, `adb forward`, reconexión fija al mismo dispositivo y auto-arranque de `MainActivity` si el servicio no escucha.
- [ ] Implementar `decoder/` (Media Foundation H.264 MFT + `IMFDXGIDeviceManager` + lectura exacta de `VideoColor` y liberación inmediata de `IMFSample`).

### Fase 4 — Pipeline GPU determinista, ring buffer y UI en Rust
- [ ] Implementar **shaders HLSL propios** (compilados en build o cargados vía D3DCompile) para conversión exacta `NV12 (BT.601/709 Full/Limited)` → `BGRA8 Full` y `NV12 BT.709 Limited`.
- [ ] Implementar **ring buffer de 3 texturas staging** para readback GPU→CPU asíncrono hacia `SharedFrame v2` (solo activo cuando existe consumidor conectado).
- [ ] Implementar registro de cámara virtual (`MFCreateVirtualCamera` / `VirtualCameraRegistration`) desde Rust.
- [ ] Construir la UI en `egui` + `winit` + `egui-directx11` con:
  - Vista previa GPU directa (dirigida por evento de frame, sin `WM_TIMER`).
  - Controles completos: dispositivo ADB, lentes, perfil (`1080p30`, `1080p60`, `4K30`), bitrate, exposición/ISO/obturación, enfoque, balance de blancos.
  - Panel de diagnóstico en vivo: FPS captura, FPS decodificados, FPS publicados, espacio de color detectado (`BT.601 Full`, etc.), drops y estado de consumidor virtual.

### Fase 5 — Salida directa Spout2 para máxima calidad (OBS)
- [ ] Añadir módulo `output/spout.rs` con carga dinámica opcional de `SpoutLibrary` y envío directo de la textura `BGRA8_UNORM` compartida en GPU.
- [ ] Añadir toggle **"Salida directa Spout2 (OBS)"** en la UI (soporta 1080p60 y 4K30 nativos sin pasar por Windows Frame Server).
- [ ] Documentar el flujo recomendado: Spout2 para OBS/grabación y Cámara Virtual para Meet/Zoom/Discord.

### Fase 6 — Limpieza, empaquetado y validación final
- [ ] Actualizar `pc/build.ps1` e `Install-VirtualCamera.ps1` para compilar `S24VirtualCamera.dll` (CMake) + `S24Webcam.exe` (Cargo release) y copiar ambos juntos.
- [ ] Retirar los fuentes antiguos de `pc/src/` de la app C++ una vez verificada paridad total y mejoras en Rust.
- [ ] Ejecutar matriz de validación completa:
  1. **Fidelidad de color y contraste:** Comparación lado a lado entre visor nativo Rust, OBS por Cámara Virtual (NV12 y RGB32), OBS por Spout2, Cámara de Windows y navegador (Chrome/Meet).
  2. **Estabilidad de FPS:** Medir `distinct_fps` ≥ 29.0 en 1080p30 y ≥ 57.0 en 1080p60 sin stalls ni `DXGI_ERROR_INVALID_CALL` en 4K30.
  3. **UX Android 16:** Auto-inicio al abrir, auto-arranque desde PC por ADB, indicador claro al reabrir la app y operación sostenida con pantalla apagada.
  4. **Resiliencia:** Reconexión física USB repetida y cierre/reapertura de consumidores (OBS, Meet, Zoom).

---

## 6. Riesgos y mitigaciones

| Riesgo | Impacto | Mitigación |
|---|---|---|
| Desajuste de layout de memoria entre `SharedFrameV2.h` (C++) y `vcam_shm.rs` (Rust) | Frames corruptos o crash en Frame Server | Usar `#[repr(C)]`, tamaños fijos, campo `protocol_version = 2`, y un test automatizado de `sizeof`/`offsetof` en ambos lados. |
| Restricciones de Android 16 al lanzar `MainActivity` con pantalla bloqueada | El auto-arranque por ADB no puede iniciar cámara con PIN bloqueado | Detectar estado de pantalla/bloqueo y mostrar un aviso claro en la PC (*"Desbloquea el S24 una vez para iniciar la cámara"*). |
| Integración de `egui-directx11` con versiones nuevas de `windows-rs` | Incompatibilidad de versión entre crates | Fijar versiones compatibles en `Cargo.toml` o usar un renderer D3D11 minimalista propio para `egui` (~300 líneas sobre `windows-rs` sin dependencias frágiles). |
| Ancho de banda RAM al usar RGB32 1080p60 en memoria compartida (~497 MB/s) | Mayor uso de bus PCIe/RAM que NV12 (~186 MB/s) | Usar ring buffer de 3 texturas staging, activar readback **solo** cuando hay consumidor y mantener NV12 BT.709 (generado por shader propio) como modo eficiente por defecto + RGB32 disponible. |
