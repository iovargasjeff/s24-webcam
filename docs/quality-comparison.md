# Comparación de calidad con Phone-to-OBS

Se inspeccionó el código local de Phone-to-OBS-Studio-as-Webcam. No se modificó ese proyecto.

| Punto | Proyecto anterior | S24 Webcam antes del ajuste | Ajuste aplicado |
|---|---|---|---|
| Captura | 720p/1080p/4K, 30/60 según soporte | 1080p30 fijo | Se conserva 1080p30; 4K requiere otro perfil y adaptar la cámara virtual |
| H.264 a 1080p30 | 8 Mbit/s; perfil elegido por MediaCodec | 8 Mbit/s; Baseline explícito | 20 Mbit/s solicitados, High si el encoder lo anuncia, Baseline de respaldo; VBR si disponible |
| Reordenamiento | Sin B frames | Sin B frames | Se conserva sin B frames |
| Vista previa PC | OBS recibe el video sin reducción en el relay | 960x540 por submuestreo de píxeles, ampliado a la ventana | Conversión de los 1920x1080 píxeles; escalado HALFTONE solo al presentar |
| Geometría | Depende del lienzo OBS | Estirada a las dimensiones de ventana | Mantiene 16:9 con bandas cuando corresponde |

La reducción de vista previa eliminaba tres de cada cuatro muestras de luminancia antes de mostrarlas. Esa pérdida afectaba a la ventana, no a los cuadros NV12 1080p publicados en memoria compartida. Más bitrate puede reducir artefactos de compresión, pero no convierte 1080p en 4K ni recupera detalle perdido por foco, exposición o una lente distinta.

El aumento de bitrate es una solicitud al encoder y debe comprobarse en el equipo. El perfil High se comprueba contra los perfiles anunciados por el encoder; la selección final y el formato se registran en Logcat bajo S24Webcam. No se ha medido aún la latencia total de este ajuste. La conversión de vista previa ahora procesa cuatro veces más píxeles: se debe medir CPU/FPS antes de declarar que conserva el mismo retraso.

Builds Android y Windows completados. APK actualizado instalado en el S24. La verificación del formato y del video real continúa al iniciar de nuevo el servicio en el teléfono.

## Verificación en el S24 conectado

El encoder Qualcomm c2.qti.avc.encoder aceptó el formato solicitado: 1920×1080, perfil AVC High (profile=8), VBR, bitrate objetivo 20.000.000 bit/s y max-bframes=0. FFprobe confirmó sobre los bytes realmente recibidos: High, 1920×1080 y has_b_frames=0. El flujo anuncia yuvj420p/bt470bg; el rango y la matriz de color deben tenerse en cuenta en una futura validación de fidelidad de color.

La prueba directa del mismo decodificador Media Foundation de PC entregó 829 cuadros NV12 en 30,0016 segundos (27,63 FPS incluyendo arranque), sin errores. Una segunda recepción midió 225 cuadros y 29,87 FPS por la cadencia de sus timestamps. La segunda cifra mide cadencia, no latencia de movimiento a pantalla. Evidencia local: pc/build/quality-live-result.txt y pc/build/quality-bitstream-result.txt.

La vista previa nativa 1080p y la conservación de 16:9 compilaron. No se realizó en esta comprobación una comparación visual controlada con la app anterior, ni se midió la latencia total de la vista previa de mayor resolución. No se acredita equivalencia con 4K ni una mejora cuantificada de nitidez.

## Actualización: visor y perfiles finales

La ruta de 540p/GDI fue sustituida por Direct3D 11 con presentación de cuadro completo. El decodificador entrega superficies DXGI al visor cuando puede hacerlo; la PC no convierte cada píxel a RGB en CPU. Se separaron recepción, decodificación y presentación; las colas comprimidas son de 3 cuadros y el visor conserva la última superficie. La conversión hacia la cámara virtual se realiza en GPU y solo se descarga NV12 1080p cuando existe consumidor.

La interfaz ahora permite perfil y bitrate, incluido 4K30, según capacidades. Se corrigió el bloqueo de lectura de salida de ADB y la interpretación del layout NV12. Pruebas y límites vigentes: validation.md. El rango de color final solicitado es BT.709 limitado; la observación anterior de yuvj420p/bt470bg pertenece al encoder previo al ajuste.
