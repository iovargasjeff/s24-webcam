package com.jeff.s24webcam

import android.content.Context
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update

enum class ServerPhase {
    STOPPED,
    STARTING,
    WAITING_FOR_PC,
    CONNECTED_IDLE,
    STREAMING,
    ERROR,
}

data class ServerUiState(
    val phase: ServerPhase = ServerPhase.STOPPED,
    val statusMessage: String = "Servidor detenido. Conecta el S24 por USB para comenzar.",
    val controlConnected: Boolean = false,
    val videoConnected: Boolean = false,
    val cameraId: String? = null,
    val width: Int = 0,
    val height: Int = 0,
    val fps: Int = 0,
    val bitrateMbps: Int = 0,
    val liveFps: Int = 0,
    val lastError: String? = null,
) {
    val isRunning: Boolean
        get() = phase != ServerPhase.STOPPED
}

object ServiceStateStore {
    private const val PREFS_NAME = "s24_webcam_prefs"
    private const val KEY_AUTO_START = "auto_start_on_open"

    private val _state = MutableStateFlow(ServerUiState())
    val state: StateFlow<ServerUiState> = _state.asStateFlow()

    fun isAutoStartEnabled(context: Context): Boolean {
        val prefs = context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
        return prefs.getBoolean(KEY_AUTO_START, true)
    }

    fun setAutoStartEnabled(context: Context, enabled: Boolean) {
        val prefs = context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
        prefs.edit().putBoolean(KEY_AUTO_START, enabled).apply()
    }

    fun setStarting() {
        _state.update {
            it.copy(
                phase = ServerPhase.STARTING,
                statusMessage = "Iniciando servicio de cámara…",
                lastError = null,
            )
        }
    }

    fun setWaitingForPc() {
        _state.update {
            it.copy(
                phase = ServerPhase.WAITING_FOR_PC,
                statusMessage = "Servidor activo y listo. Esperando conexión de la PC por USB.",
                controlConnected = false,
                videoConnected = false,
                cameraId = null,
                width = 0,
                height = 0,
                fps = 0,
                bitrateMbps = 0,
                liveFps = 0,
                lastError = null,
            )
        }
    }

    fun setConnections(controlConnected: Boolean? = null, videoConnected: Boolean? = null) {
        _state.update { current ->
            val ctrl = controlConnected ?: current.controlConnected
            val vid = videoConnected ?: current.videoConnected
            val nextPhase = when {
                current.phase == ServerPhase.STOPPED -> ServerPhase.STOPPED
                current.phase == ServerPhase.STREAMING && vid -> ServerPhase.STREAMING
                ctrl || vid -> ServerPhase.CONNECTED_IDLE
                else -> ServerPhase.WAITING_FOR_PC
            }
            val nextMessage = when (nextPhase) {
                ServerPhase.STREAMING -> current.statusMessage
                ServerPhase.CONNECTED_IDLE ->
                    if (ctrl && vid) "PC conectada por USB. Listo para iniciar captura."
                    else "PC conectada parcialmente por USB. Negociando canal…"
                ServerPhase.WAITING_FOR_PC -> "Servidor activo y listo. Esperando conexión de la PC por USB."
                else -> current.statusMessage
            }
            current.copy(
                phase = nextPhase,
                statusMessage = nextMessage,
                controlConnected = ctrl,
                videoConnected = vid,
                liveFps = if (nextPhase == ServerPhase.STREAMING) current.liveFps else 0,
            )
        }
    }

    fun setStreaming(cameraId: String, width: Int, height: Int, fps: Int, bitrateBps: Int) {
        val mbps = (bitrateBps + 500_000) / 1_000_000
        _state.update {
            it.copy(
                phase = ServerPhase.STREAMING,
                statusMessage = "Transmitiendo ${width}×${height} @ ${fps} FPS (${mbps} Mbit/s)",
                cameraId = cameraId,
                width = width,
                height = height,
                fps = fps,
                bitrateMbps = mbps,
                lastError = null,
            )
        }
    }

    fun setLiveFps(liveFps: Int) {
        _state.update { current ->
            if (current.phase == ServerPhase.STREAMING) current.copy(liveFps = liveFps) else current
        }
    }

    fun setCaptureStopped() {
        _state.update { current ->
            if (current.phase == ServerPhase.STOPPED) return@update current
            val connected = current.controlConnected || current.videoConnected
            current.copy(
                phase = if (connected) ServerPhase.CONNECTED_IDLE else ServerPhase.WAITING_FOR_PC,
                statusMessage = if (connected) "Captura detenida. PC sigue conectada y lista."
                else "Servidor activo y listo. Esperando conexión de la PC por USB.",
                liveFps = 0,
            )
        }
    }

    fun setError(message: String) {
        _state.update {
            it.copy(
                phase = if (it.isRunning) ServerPhase.ERROR else ServerPhase.STOPPED,
                statusMessage = message,
                lastError = message,
                liveFps = 0,
            )
        }
    }

    fun setStopped() {
        _state.value = ServerUiState(
            phase = ServerPhase.STOPPED,
            statusMessage = "Servidor detenido. Pulsa Iniciar o conecta desde la PC.",
        )
    }
}
