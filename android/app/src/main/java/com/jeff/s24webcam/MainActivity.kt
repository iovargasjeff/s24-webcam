package com.jeff.s24webcam

import android.Manifest
import android.content.Intent
import android.content.pm.PackageManager
import android.os.Build
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.core.content.ContextCompat

class MainActivity : ComponentActivity() {
    companion object {
        const val EXTRA_AUTO_START = "autoStart"
        const val EXTRA_MINIMIZE_AFTER_START = "minimizeAfterStart"
    }

    private var autoStartEnabled by mutableStateOf(true)
    private var hasCameraPermission by mutableStateOf(false)
    private var pendingMinimizeAfterStart = false

    private val cameraPermission = registerForActivityResult(ActivityResultContracts.RequestPermission()) { granted ->
        hasCameraPermission = granted
        if (granted) {
            startServer(minimizeAfter = pendingMinimizeAfterStart)
        } else {
            ServiceStateStore.setError("Se requiere permiso de cámara para transmitir.")
        }
        pendingMinimizeAfterStart = false
    }

    private val notificationPermission = registerForActivityResult(ActivityResultContracts.RequestPermission()) {
        // Optional on Android 13+; foreground service still runs.
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        autoStartEnabled = ServiceStateStore.isAutoStartEnabled(this)
        hasCameraPermission = hasPermission(Manifest.permission.CAMERA)

        if (Build.VERSION.SDK_INT >= 33 && !hasPermission(Manifest.permission.POST_NOTIFICATIONS)) {
            notificationPermission.launch(Manifest.permission.POST_NOTIFICATIONS)
        }

        handleLaunchIntent(intent, isInitialCreate = true)

        setContent {
            val uiState by ServiceStateStore.state.collectAsState()
            MaterialTheme(colorScheme = darkColorScheme()) {
                Surface(
                    modifier = Modifier.fillMaxSize(),
                    color = Color(0xFF0E1116),
                ) {
                    MainScreen(
                        state = uiState,
                        hasCameraPermission = hasCameraPermission,
                        autoStartEnabled = autoStartEnabled,
                        onToggleAutoStart = { enabled ->
                            autoStartEnabled = enabled
                            ServiceStateStore.setAutoStartEnabled(this, enabled)
                        },
                        onStartClick = { requestAndStart(minimizeAfter = false) },
                        onStopClick = {
                            stopService(Intent(this, CameraStreamService::class.java))
                            ServiceStateStore.setStopped()
                        },
                    )
                }
            }
        }
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        handleLaunchIntent(intent, isInitialCreate = false)
    }

    override fun onResume() {
        super.onResume()
        hasCameraPermission = hasPermission(Manifest.permission.CAMERA)
    }

    private fun handleLaunchIntent(intent: Intent?, isInitialCreate: Boolean) {
        val explicitAutoStart = intent?.getBooleanExtra(EXTRA_AUTO_START, false) == true
        val minimizeAfter = intent?.getBooleanExtra(EXTRA_MINIMIZE_AFTER_START, false) == true
        val alreadyRunning = ServiceStateStore.state.value.isRunning

        if (!alreadyRunning && (explicitAutoStart || (isInitialCreate && autoStartEnabled))) {
            if (hasPermission(Manifest.permission.CAMERA)) {
                startServer(minimizeAfter = minimizeAfter)
            } else if (explicitAutoStart) {
                requestAndStart(minimizeAfter = minimizeAfter)
            }
        } else if (alreadyRunning && minimizeAfter) {
            moveTaskToBack(true)
        }
    }

    private fun hasPermission(permission: String): Boolean =
        ContextCompat.checkSelfPermission(this, permission) == PackageManager.PERMISSION_GRANTED

    private fun requestAndStart(minimizeAfter: Boolean) {
        if (hasPermission(Manifest.permission.CAMERA)) {
            hasCameraPermission = true
            startServer(minimizeAfter)
        } else {
            pendingMinimizeAfterStart = minimizeAfter
            cameraPermission.launch(Manifest.permission.CAMERA)
        }
    }

    private fun startServer(minimizeAfter: Boolean) {
        ServiceStateStore.setStarting()
        val intent = Intent(this, CameraStreamService::class.java)
        if (Build.VERSION.SDK_INT >= 26) {
            ContextCompat.startForegroundService(this, intent)
        } else {
            startService(intent)
        }
        if (minimizeAfter) {
            moveTaskToBack(true)
        }
    }
}

@Composable
private fun MainScreen(
    state: ServerUiState,
    hasCameraPermission: Boolean,
    autoStartEnabled: Boolean,
    onToggleAutoStart: (Boolean) -> Unit,
    onStartClick: () -> Unit,
    onStopClick: () -> Unit,
) {
    val (badgeText, accentColor) = when (state.phase) {
        ServerPhase.STOPPED -> "DETENIDO" to Color(0xFF6B7280)
        ServerPhase.STARTING -> "INICIANDO…" to Color(0xFFF59E0B)
        ServerPhase.WAITING_FOR_PC -> "LISTO · ESPERANDO PC" to Color(0xFFF59E0B)
        ServerPhase.CONNECTED_IDLE -> "CONECTADO A PC" to Color(0xFF38BDF8)
        ServerPhase.STREAMING -> "EN VIVO · TRANSMITIENDO" to Color(0xFF22C55E)
        ServerPhase.ERROR -> "ERROR" to Color(0xFFEF4444)
    }

    Column(
        modifier = Modifier
            .fillMaxSize()
            .padding(24.dp),
        verticalArrangement = Arrangement.spacedBy(16.dp, Alignment.CenterVertically),
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        Text(
            text = "S24 Webcam",
            style = MaterialTheme.typography.headlineMedium,
            fontWeight = FontWeight.Bold,
            color = Color.White,
        )

        Card(
            modifier = Modifier.fillMaxWidth(),
            shape = RoundedCornerShape(16.dp),
            colors = CardDefaults.cardColors(containerColor = Color(0xFF161B22)),
        ) {
            Column(
                modifier = Modifier.padding(20.dp),
                verticalArrangement = Arrangement.spacedBy(12.dp),
            ) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Box(
                        modifier = Modifier
                            .size(14.dp)
                            .clip(CircleShape)
                            .background(accentColor),
                    )
                    Spacer(Modifier.width(10.dp))
                    Text(
                        text = badgeText,
                        style = MaterialTheme.typography.titleMedium,
                        fontWeight = FontWeight.Bold,
                        color = accentColor,
                    )
                }

                Text(
                    text = state.statusMessage,
                    style = MaterialTheme.typography.bodyLarge,
                    color = Color(0xFFE5E7EB),
                )

                if (state.phase == ServerPhase.STREAMING) {
                    val liveText = if (state.liveFps > 0) "${state.liveFps} FPS reales" else "midiendo FPS…"
                    Text(
                        text = "Lente ${state.cameraId ?: "?"} · ${state.width}×${state.height} @ ${state.fps} FPS · ${state.bitrateMbps} Mbit/s ($liveText)",
                        style = MaterialTheme.typography.bodyMedium,
                        color = Color(0xFF86EFAC),
                    )
                }

                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.SpaceBetween,
                ) {
                    StatusChip("Cámara", hasCameraPermission)
                    StatusChip("Control USB", state.controlConnected)
                    StatusChip("Video USB", state.videoConnected)
                }
            }
        }

        Card(
            modifier = Modifier.fillMaxWidth(),
            shape = RoundedCornerShape(16.dp),
            colors = CardDefaults.cardColors(containerColor = Color(0xFF161B22)),
        ) {
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(horizontal = 20.dp, vertical = 14.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.SpaceBetween,
            ) {
                Column(modifier = Modifier.weight(1f).padding(end = 12.dp)) {
                    Text(
                        text = "Auto-iniciar servidor",
                        style = MaterialTheme.typography.titleSmall,
                        color = Color.White,
                        fontWeight = FontWeight.SemiBold,
                    )
                    Text(
                        text = "Arranca automáticamente al abrir la app o al conectar desde la PC por USB.",
                        style = MaterialTheme.typography.bodySmall,
                        color = Color(0xFF9CA3AF),
                    )
                }
                Switch(
                    checked = autoStartEnabled,
                    onCheckedChange = onToggleAutoStart,
                )
            }
        }

        Spacer(Modifier.height(4.dp))

        if (!state.isRunning) {
            Button(
                onClick = onStartClick,
                modifier = Modifier.fillMaxWidth().height(52.dp),
                shape = RoundedCornerShape(12.dp),
                colors = ButtonDefaults.buttonColors(containerColor = Color(0xFF22C55E)),
            ) {
                Text(
                    text = "Iniciar servidor de cámara",
                    color = Color(0xFF052E16),
                    fontWeight = FontWeight.Bold,
                )
            }
        } else {
            Button(
                onClick = onStopClick,
                modifier = Modifier.fillMaxWidth().height(52.dp),
                shape = RoundedCornerShape(12.dp),
                colors = ButtonDefaults.buttonColors(containerColor = Color(0xFFDC2626)),
            ) {
                Text(
                    text = "Detener servidor",
                    color = Color.White,
                    fontWeight = FontWeight.Bold,
                )
            }
        }

        Text(
            text = "Una vez activo, puedes apagar la pantalla del S24.",
            style = MaterialTheme.typography.bodySmall,
            color = Color(0xFF9CA3AF),
        )
    }
}

@Composable
private fun StatusChip(label: String, active: Boolean) {
    val bg = if (active) Color(0xFF14532D) else Color(0xFF1F2937)
    val fg = if (active) Color(0xFF86EFAC) else Color(0xFF9CA3AF)
    Box(
        modifier = Modifier
            .clip(RoundedCornerShape(8.dp))
            .background(bg)
            .padding(horizontal = 10.dp, vertical = 6.dp),
    ) {
        Text(
            text = if (active) "● $label" else "○ $label",
            style = MaterialTheme.typography.labelMedium,
            color = fg,
        )
    }
}
