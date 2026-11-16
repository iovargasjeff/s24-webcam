# Aplicación Android

App Kotlin nativa: interfaz Jetpack Compose, inventario de lentes mediante Camera2, servicio en primer plano con notificación, codificación AVC/H.264 en `Surface` y sockets abstractos locales para ADB. Busca un encoder de hardware compatible con el formato y recurre a MediaCodec si no encuentra uno que anuncie el perfil.

Compilar desde esta carpeta con `./gradlew assembleDebug` (Windows: `gradlew.bat assembleDebug`). El APK debug se genera en `app/build/outputs/apk/debug/app-debug.apk`. Consulte la [guía raíz](../README.md), el [protocolo](../docs/protocol.md) y las pruebas pendientes en [validación](../docs/validation.md).

La enumeración exacta de cámaras y controles debe leerse en el Galaxy S24 conectado; no se incluyen IDs específicos de una variante Samsung.
