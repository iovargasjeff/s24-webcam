package com.jeff.s24webcam



import android.Manifest

import android.app.Notification

import android.app.NotificationChannel

import android.app.NotificationManager

import android.app.PendingIntent

import android.app.Service

import android.content.Intent

import android.content.pm.PackageManager

import android.content.pm.ServiceInfo

import android.hardware.camera2.CameraDevice

import android.hardware.camera2.CameraCharacteristics

import android.hardware.camera2.CameraManager

import android.hardware.camera2.CameraMetadata

import android.hardware.camera2.CaptureRequest

import android.hardware.camera2.params.OutputConfiguration

import android.hardware.camera2.params.SessionConfiguration

import android.media.MediaCodec

import android.media.MediaCodecInfo

import android.media.MediaCodecList

import android.media.MediaFormat

import android.net.LocalServerSocket

import android.net.LocalSocket

import android.os.Build

import android.os.Bundle

import android.os.Handler

import android.os.HandlerThread

import android.os.IBinder

import android.os.PowerManager

import android.os.Process

import android.util.Range

import android.view.Surface

import androidx.core.app.NotificationCompat

import org.json.JSONObject

import java.io.BufferedReader

import java.io.BufferedWriter

import java.io.DataOutputStream

import java.io.InputStreamReader

import java.io.OutputStreamWriter

import java.nio.ByteBuffer

import java.util.concurrent.ArrayBlockingQueue

import java.util.concurrent.Executors

import java.util.concurrent.TimeUnit

import java.util.concurrent.atomic.AtomicBoolean

import java.util.concurrent.atomic.AtomicInteger



class CameraStreamService : Service() {

    companion object {

        const val ACTION_STOP = "com.jeff.s24webcam.STOP"

        private const val CHANNEL_ID = "s24-webcam-stream"

        private const val NOTIFICATION_ID = 2401

        private const val VIDEO_SOCKET = "s24webcam_video_v1"

        private const val CONTROL_SOCKET = "s24webcam_control_v1"

    }



    private val running = AtomicBoolean(false)

    private val io = Executors.newCachedThreadPool { r -> Thread(r, "s24-webcam-io").apply { isDaemon = true } }

    private val videoQueue = ArrayBlockingQueue<EncodedPacket>(12)

    private val sequence = AtomicInteger()

    private val cameraThread = HandlerThread("s24-webcam-camera", Process.THREAD_PRIORITY_DISPLAY)

    private var cameraHandler: Handler? = null

    private var catalog: CameraCatalog? = null

    private var videoServer: LocalServerSocket? = null

    private var controlServer: LocalServerSocket? = null

    private var cpuWakeLock: PowerManager.WakeLock? = null

    @Volatile private var videoOutput: DataOutputStream? = null

    @Volatile private var controlWriter: BufferedWriter? = null

    @Volatile private var selectedOption: CameraOption? = null

    @Volatile private var codecConfig: ByteArray? = null

    @Volatile private var activeEngine: CaptureEngine? = null

    @Volatile private var awaitingKeyFrame = false



    override fun onBind(intent: Intent?): IBinder? = null



    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {

        if (intent?.action == ACTION_STOP) {

            stopSelf()

            return START_NOT_STICKY

        }

        if (checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) {

            stopSelf()

            return START_NOT_STICKY

        }

        createNotificationChannel()

        val notification = notification()

        if (Build.VERSION.SDK_INT >= 29) {

            startForeground(NOTIFICATION_ID, notification, ServiceInfo.FOREGROUND_SERVICE_TYPE_CAMERA)

        } else {

            startForeground(NOTIFICATION_ID, notification)

        }

        if (running.compareAndSet(false, true)) {
            ServiceStateStore.setStarting()
            startServers()
        }

        return START_STICKY

    }



    private fun startServers() {

        acquireCpuWakeLock()

        cameraThread.start()

        cameraHandler = Handler(cameraThread.looper)

        catalog = CameraCatalog(this)

        io.execute { runCatching { videoServer = LocalServerSocket(VIDEO_SOCKET); acceptVideo() }.onFailure(::reportError) }

        io.execute { runCatching { controlServer = LocalServerSocket(CONTROL_SOCKET); acceptControl() }.onFailure(::reportError) }

        io.execute { videoWriterLoop() }

        updateNotification("Esperando conexión de la PC por USB")
        ServiceStateStore.setWaitingForPc()

    }



    private fun acceptVideo() {

        val server = videoServer ?: return

        while (running.get()) {

            val socket = try { server.accept() } catch (_: Exception) { return }

            socket.soTimeout = 0

            socket.setSendBufferSize(512 * 1024)

            val output = DataOutputStream(socket.outputStream)

            videoOutput = output

            videoQueue.clear()

            awaitingKeyFrame = true

            codecConfig?.let { config ->

                runCatching { Protocol.writeVideoPacket(output, Protocol.PACKET_CONFIG, 0, sequence.getAndIncrement(), 0L, config) }

            }

            activeEngine?.requestKeyFrame()

            sendEvent("videoConnected", JSONObject())
            ServiceStateStore.setConnections(videoConnected = true)

            try {

                // ADB-forwarded sockets can fail silently until written. The writer loop sends heartbeats.

                while (running.get() && videoOutput === output) Thread.sleep(250)

            } catch (_: InterruptedException) {

                Thread.currentThread().interrupt()

            } finally {

                if (videoOutput === output) videoOutput = null

                videoQueue.clear()

                runCatching { socket.close() }

                activeEngine?.stop()

                sendEvent("videoDisconnected", JSONObject())
                ServiceStateStore.setConnections(videoConnected = false)

            }

        }

    }



    private fun acceptControl() {

        val server = controlServer ?: return

        while (running.get()) {

            val socket = try { server.accept() } catch (_: Exception) { return }

            try {

                val reader = BufferedReader(InputStreamReader(socket.inputStream, Charsets.UTF_8))

                val writer = BufferedWriter(OutputStreamWriter(socket.outputStream, Charsets.UTF_8))

                controlWriter = writer
                ServiceStateStore.setConnections(controlConnected = true)

                while (running.get()) {

                    val line = reader.readLine() ?: break

                    if (line.length > 16 * 1024) {

                        sendResponse("", false, "Control message exceeds 16 KiB")

                        break

                    }

                    try {

                        handleCommand(JSONObject(line))

                    } catch (e: Exception) {

                        val requestId = runCatching { JSONObject(line).optString("requestId", "") }.getOrDefault("")

                        sendResponse(requestId, false, e.message ?: "Invalid command")

                    }

                }

            } catch (e: Exception) {

                reportError(e)

            } finally {

                if (controlWriter != null) controlWriter = null
                ServiceStateStore.setConnections(controlConnected = false)

                runCatching { socket.close() }

            }

        }

    }



    @Synchronized private fun sendJson(message: JSONObject) {

        try {

            val writer = controlWriter ?: return

            writer.write(message.toString())

            writer.newLine()

            writer.flush()

        } catch (_: Exception) {

            controlWriter = null

        }

    }



    private fun sendResponse(requestId: String, ok: Boolean, error: String? = null, extra: JSONObject? = null) {

        val message = JSONObject().put("type", "response").put("requestId", requestId).put("ok", ok)

        if (error != null) message.put("error", error)

        if (extra != null) {

            val keys = extra.keys()

            while (keys.hasNext()) {

                val key = keys.next()

                message.put(key, extra.get(key))

            }

        }

        sendJson(message)

    }



    private fun sendEvent(type: String, fields: JSONObject) {

        sendJson(JSONObject().put("type", type).put("timestampMs", System.currentTimeMillis()).also { out ->

            val keys = fields.keys()

            while (keys.hasNext()) { val key = keys.next(); out.put(key, fields.get(key)) }

        })

    }



    private fun handleCommand(command: JSONObject) {

        val requestId = command.optString("requestId", "")

        when (command.optString("type")) {

            "hello" -> {

                val version = command.optInt("version", 0)

                if (version != Protocol.VERSION) {

                    sendResponse(requestId, false, "Unsupported protocol version")

                    return

                }

                val options = catalog?.options().orEmpty()

                val selected = selectedOption ?: options.firstOrNull()

                selectedOption = selected

                sendJson(JSONObject().put("type", "capabilities").put("requestId", requestId)

                    .put("version", Protocol.VERSION).put("videoProtocol", "S24V1").put("maxPacketBytes", Protocol.MAX_FRAME_BYTES)

                    .put("cameras", catalog?.json() ?: JSONObject.NULL)

                    .put("selectedCamera", selected?.id ?: "")

                    .put("videoConnected", videoOutput != null)

                    .put("defaultWidth", 1920).put("defaultHeight", 1080).put("defaultFps", 30)

                    .put("codec", "H264"))

            }

            "getCapabilities" -> {

                sendJson(JSONObject().put("type", "capabilities").put("requestId", requestId)

                    .put("version", Protocol.VERSION).put("cameras", catalog?.json() ?: JSONObject.NULL))

            }

            "start" -> {

                val cameraId = command.optString("cameraId", selectedOption?.id ?: "")

                val option = catalog?.options()?.firstOrNull { it.id == cameraId }

                if (option == null) { sendResponse(requestId, false, "La cámara solicitada no está disponible"); return }

                val width = command.optInt("width", 1920)

                val height = command.optInt("height", 1080)

                val fps = command.optInt("fps", 30)

                val supported = option.profiles.any { it.width == width && it.height == height && it.fps == fps }

                if (!supported || fps !in 1..60) {

                    sendResponse(requestId, false, "Modo no disponible en esta cámara: ${width}x${height}@${fps}")

                    return

                }

                if (videoOutput == null) { sendResponse(requestId, false, "Conecta el canal de video primero"); return }

                selectedOption = option

                val settings = try { CaptureSettings.from(command, option, fps) }

                    catch (e: IllegalArgumentException) { sendResponse(requestId, false, e.message); return }

                activeEngine?.stop()

                val engine = CaptureEngine(this, option, width, height, fps, command.optInt("bitrate", if (width >= 3840) 40_000_000 else 20_000_000).coerceIn(4_000_000,80_000_000), settings, ::onEncoded, ::onCaptureReady, ::reportError)

                activeEngine = engine

                engine.start()

                sendResponse(requestId, true, extra = JSONObject().put("state", "starting").put("cameraId", option.id))

            }

            "setCamera" -> {

                val option = catalog?.options()?.firstOrNull { it.id == command.optString("cameraId") }

                if (option == null) { sendResponse(requestId, false, "La cámara solicitada no está disponible"); return }

                val engine = activeEngine

                if (engine == null) {

                    selectedOption = option

                    sendResponse(requestId, true, extra = JSONObject().put("cameraId", option.id))

                } else {

                    val w = engine.width; val h = engine.height; val fps = engine.fps

                    if (option.profiles.none { it.width == w && it.height == h && it.fps == fps }) {

                        sendResponse(requestId, false, "La cámara no admite el modo actual; detén y selecciona otro perfil")

                    } else {

                        selectedOption = option

                        engine.switchCamera(option) { ok, error ->

                            sendResponse(requestId, ok, error, JSONObject().put("cameraId", option.id))

                        }

                    }

                }

            }

            "setExposure" -> {

                val engine = activeEngine

                if (engine == null) sendResponse(requestId, false, "La cámara no está transmitiendo")

                else engine.updateSettings(command) { ok, error, actual -> sendResponse(requestId, ok, error, actual) }

            }

            "setFocus" -> {

                val engine = activeEngine

                if (engine == null) sendResponse(requestId, false, "La cámara no está transmitiendo")

                else engine.updateSettings(command) { ok, error, actual -> sendResponse(requestId, ok, error, actual) }

            }

            "setWhiteBalance" -> {

                val engine = activeEngine

                if (engine == null) sendResponse(requestId, false, "La cámara no está transmitiendo")

                else engine.updateSettings(command) { ok, error, actual -> sendResponse(requestId, ok, error, actual) }

            }

            "stop" -> {

                activeEngine?.stop()
                activeEngine = null
                ServiceStateStore.setCaptureStopped()
                sendResponse(requestId, true, extra = JSONObject().put("state", "stopped"))

            }

            "requestKeyframe" -> { activeEngine?.requestKeyFrame(); sendResponse(requestId, true) }

            "ping" -> sendResponse(requestId, true, extra = JSONObject().put("pong", System.nanoTime()))

            else -> sendResponse(requestId, false, "Unknown command")

        }

    }



    private fun onCaptureReady(engine: CaptureEngine, success: Boolean, error: String?) {

        if (activeEngine !== engine) return

        if (success) {

            updateNotification("Transmitiendo ${engine.width}×${engine.height} @ ${engine.fps} FPS")
            ServiceStateStore.setStreaming(engine.option.id, engine.width, engine.height, engine.fps, engine.bitrate)

            sendEvent("captureStarted", JSONObject().put("cameraId", engine.option.id)

                .put("width", engine.width).put("height", engine.height).put("fps", engine.fps)

                .put("orientation", engine.option.orientation))

        } else {

            sendEvent("captureError", JSONObject().put("message", error ?: "Camera2 failed"))
            updateNotification(error ?: "Error al iniciar la cámara")
            ServiceStateStore.setError(error ?: "Error al iniciar la cámara")

        }

    }



    private fun onEncoded(info: MediaCodec.BufferInfo, bytes: ByteArray) {

        val isConfig = (info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0

        if (isConfig) codecConfig = bytes

        val key = (info.flags and MediaCodec.BUFFER_FLAG_KEY_FRAME) != 0

        if (isConfig) {

            enqueue(EncodedPacket(Protocol.PACKET_CONFIG, 0, sequence.getAndIncrement(), info.presentationTimeUs, bytes), true)

        } else if (bytes.isNotEmpty()) {

            enqueue(EncodedPacket(Protocol.PACKET_FRAME, if (key) Protocol.FLAG_KEY_FRAME else 0,

                sequence.getAndIncrement(), info.presentationTimeUs, bytes), key)

        }

    }



    private fun enqueue(packet: EncodedPacket, keyFrame: Boolean) {

        val engine = activeEngine

        if (awaitingKeyFrame && packet.kind == Protocol.PACKET_FRAME && !keyFrame) return

        val isOverdue = videoQueue.peek()?.let { System.nanoTime() - it.enqueuedNs > 150_000_000L } == true
        if (videoQueue.remainingCapacity() == 0 || isOverdue) {
            videoQueue.clear()
            awaitingKeyFrame = true
            engine?.requestKeyFrame()
            if (!keyFrame) return
        }

        if (keyFrame && packet.kind == Protocol.PACKET_FRAME && awaitingKeyFrame) {

            codecConfig?.let { config -> videoQueue.offer(EncodedPacket(Protocol.PACKET_CONFIG,0,sequence.getAndIncrement(),packet.timestampUs,config)) }

            awaitingKeyFrame = false

        }

        videoQueue.offer(packet)

    }



    private fun videoWriterLoop() {

        var lastHeartbeat = System.nanoTime()

        while (running.get()) {

            val packet = try { videoQueue.poll(250, TimeUnit.MILLISECONDS) } catch (_: InterruptedException) { return }

            try {

                val output = videoOutput ?: continue

                if (packet != null) {

                    Protocol.writeVideoPacket(output, packet.kind, packet.flags, packet.sequence, packet.timestampUs, packet.bytes)

                } else if (System.nanoTime() - lastHeartbeat > TimeUnit.SECONDS.toNanos(1)) {

                    Protocol.writeVideoPacket(output, Protocol.PACKET_HEARTBEAT, 0, sequence.getAndIncrement(), 0L, ByteArray(0))

                    lastHeartbeat = System.nanoTime()

                }

            } catch (e: Exception) {

                videoOutput = null

                videoQueue.clear()

                activeEngine?.stop()

                runCatching { sendEvent("videoDisconnected", JSONObject().put("message", e.message ?: "USB lost")) }

            }

        }

    }



    private fun reportError(error: Throwable) {

        android.util.Log.e("S24Webcam", "Session failure", error)
        val msg = error.message ?: error.javaClass.simpleName
        ServiceStateStore.setError(msg)
        sendEvent("error", JSONObject().put("message", msg))

    }



    private fun acquireCpuWakeLock() {

        if (cpuWakeLock?.isHeld == true) return

        val powerManager = getSystemService(PowerManager::class.java)

        cpuWakeLock = powerManager.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "$packageName:S24Webcam")

            .apply {

                setReferenceCounted(false)

                acquire()

            }

    }



    private fun releaseCpuWakeLock() {

        cpuWakeLock?.let { wakeLock ->

            if (wakeLock.isHeld) wakeLock.release()

        }

        cpuWakeLock = null

    }



    private fun createNotificationChannel() {

        if (Build.VERSION.SDK_INT >= 26) {

            val channel = NotificationChannel(CHANNEL_ID, "S24 Webcam", NotificationManager.IMPORTANCE_LOW)

            getSystemService(NotificationManager::class.java).createNotificationChannel(channel)

        }

    }



    private fun notification(text: String = "Servicio preparado") : Notification {

        val openApp = PendingIntent.getActivity(this, 0, Intent(this, MainActivity::class.java),

            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE)

        val stop = PendingIntent.getBroadcast(this, 1, Intent(this, StopReceiver::class.java),

            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE)

        return NotificationCompat.Builder(this, CHANNEL_ID)

            .setSmallIcon(android.R.drawable.presence_video_online)

            .setContentTitle("S24 Webcam activo")

            .setContentText(text)

            .setContentIntent(openApp)

            .setOngoing(true)

            .addAction(android.R.drawable.ic_media_pause, "Detener", stop)

            .build()

    }



    private fun updateNotification(text: String) {

        getSystemService(NotificationManager::class.java).notify(NOTIFICATION_ID, notification(text))

    }



    override fun onDestroy() {

        running.set(false)

        activeEngine?.stop()

        activeEngine = null

        runCatching { videoServer?.close() }

        runCatching { controlServer?.close() }

        videoOutput = null

        io.shutdownNow()

        cameraThread.quitSafely()

        releaseCpuWakeLock()
        ServiceStateStore.setStopped()
        super.onDestroy()

    }

}



private data class EncodedPacket(

    val kind: Int,

    val flags: Int,

    val sequence: Int,

    val timestampUs: Long,

    val bytes: ByteArray,
    val enqueuedNs: Long = System.nanoTime(),

)



internal data class CaptureSettings(

    var autoExposure: Boolean = true,

    var iso: Int? = null,

    var exposureNs: Long? = null,

    var focusDistance: Float? = null,

    var awbMode: Int = CameraMetadata.CONTROL_AWB_MODE_AUTO,

    var fps: Int = 30,

) {

    companion object {

        fun from(json: JSONObject, option: CameraOption, fps: Int): CaptureSettings = CaptureSettings(

            autoExposure = json.optBoolean("autoExposure", true),

            iso = if (json.has("iso")) json.optInt("iso") else null,

            exposureNs = if (json.has("exposureNs")) json.optLong("exposureNs") else null,

            focusDistance = if (json.has("focusDistance")) json.optDouble("focusDistance").toFloat() else null,

            awbMode = json.optInt("awbMode", CameraMetadata.CONTROL_AWB_MODE_AUTO),

            fps = fps,

        ).validate(option)



    }

}



private fun CaptureSettings.validate(option: CameraOption): CaptureSettings {

    val isoValue = iso

    val exposureValue = exposureNs

    val focusValue = focusDistance

    if (!autoExposure && !option.manualSensor) throw IllegalArgumentException("El sensor no expone ISO/obturación manual")

    if (!autoExposure && (isoValue == null || exposureValue == null)) throw IllegalArgumentException("ISO y obturación son necesarios en manual")

    if (!autoExposure && exposureValue != null && exposureValue > 1_000_000_000L / fps) throw IllegalArgumentException("Obturación incompatible con los FPS elegidos")

    if (isoValue != null && (isoValue < (option.minIso ?: 0) || isoValue > (option.maxIso ?: Int.MAX_VALUE))) throw IllegalArgumentException("ISO fuera de rango")

    if (exposureValue != null && (exposureValue < (option.minExposureNs ?: 0L) || exposureValue > (option.maxExposureNs ?: Long.MAX_VALUE))) throw IllegalArgumentException("Obturación fuera de rango")

    val maxFocus = option.maxFocus

    if (focusValue != null && (maxFocus == null || focusValue !in 0f..maxFocus)) throw IllegalArgumentException("Enfoque fuera de rango")

    if (awbMode !in option.awbModes) throw IllegalArgumentException("Balance de blancos no disponible")

    return this

}



private class CaptureEngine(

    private val context: CameraStreamService,

    @Volatile var option: CameraOption,

    val width: Int,

    val height: Int,

    val fps: Int,

    val bitrate: Int,

    private var settings: CaptureSettings,

    private val onEncoded: (MediaCodec.BufferInfo, ByteArray) -> Unit,

    private val onReady: (CaptureEngine, Boolean, String?) -> Unit,

    private val onError: (Throwable) -> Unit,

) {

    private val stopped = AtomicBoolean(false)

    private val thread = HandlerThread("s24-camera-${option.id}", Process.THREAD_PRIORITY_DISPLAY).apply { start() }

    private val handler = Handler(thread.looper)

    private var codec: MediaCodec? = null

    private var inputSurface: Surface? = null

    private var device: CameraDevice? = null

    private var session: android.hardware.camera2.CameraCaptureSession? = null

    private var readyCallbackSent = false

    private val frameCount = AtomicInteger()

    private var lastStatsMs = System.currentTimeMillis()



    private fun createEncoder(format: MediaFormat): MediaCodec {

        val codecs = MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos

            .filter { info -> info.isEncoder && info.supportedTypes.any { it.equals(MediaFormat.MIMETYPE_VIDEO_AVC, ignoreCase = true) } }

        val hardware = codecs.firstOrNull { info ->

            info.isHardwareAccelerated && runCatching {

                info.getCapabilitiesForType(MediaFormat.MIMETYPE_VIDEO_AVC).isFormatSupported(format)

            }.getOrDefault(false)

        }

        return if (hardware != null) MediaCodec.createByCodecName(hardware.name)

        else MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_VIDEO_AVC)

    }



    fun start() {

        handler.post {

            try {

                val manager = context.getSystemService(CameraManager::class.java)

                val choice = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_AVC, width, height).apply {

                    setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface)

                    setInteger(MediaFormat.KEY_BIT_RATE, bitrate)

                    setInteger(MediaFormat.KEY_FRAME_RATE, fps)

                    setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 1)

                    setInteger(MediaFormat.KEY_PROFILE, MediaCodecInfo.CodecProfileLevel.AVCProfileHigh)

                    setInteger(MediaFormat.KEY_PRIORITY, 0)

                    setInteger(MediaFormat.KEY_LATENCY, 1)

                    setFloat(MediaFormat.KEY_OPERATING_RATE, fps.toFloat())

                    setInteger(MediaFormat.KEY_COLOR_STANDARD, MediaFormat.COLOR_STANDARD_BT709)

                    setInteger(MediaFormat.KEY_COLOR_RANGE, MediaFormat.COLOR_RANGE_LIMITED)

                    setInteger(MediaFormat.KEY_COLOR_TRANSFER, MediaFormat.COLOR_TRANSFER_SDR_VIDEO)

                    if (Build.VERSION.SDK_INT >= 29) setInteger(MediaFormat.KEY_MAX_B_FRAMES, 0)

                }

                codec = createEncoder(choice).also { encoder ->

                    // Match the requested profile to this actual encoder rather than assuming High.

                    val profiles = encoder.codecInfo.getCapabilitiesForType(MediaFormat.MIMETYPE_VIDEO_AVC).profileLevels

                    if (profiles.none { it.profile == MediaCodecInfo.CodecProfileLevel.AVCProfileHigh })

                        choice.setInteger(MediaFormat.KEY_PROFILE, MediaCodecInfo.CodecProfileLevel.AVCProfileBaseline)

                    val encoderCaps = encoder.codecInfo.getCapabilitiesForType(MediaFormat.MIMETYPE_VIDEO_AVC).encoderCapabilities

                    if (encoderCaps.isBitrateModeSupported(MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_VBR))

                        choice.setInteger(MediaFormat.KEY_BITRATE_MODE, MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_VBR)

                    android.util.Log.i("S24Webcam", "encoder=${encoder.name} format=$choice")

                    encoder.setCallback(object : MediaCodec.Callback() {

                        override fun onInputBufferAvailable(codec: MediaCodec, index: Int) = Unit

                        override fun onOutputFormatChanged(codec: MediaCodec, format: MediaFormat) {

                            android.util.Log.i("S24Webcam", "actual_output=$format")

                            val csd0 = format.getByteBuffer("csd-0")?.duplicate()?.let(::bufferToBytes) ?: ByteArray(0)

                            val csd1 = format.getByteBuffer("csd-1")?.duplicate()?.let(::bufferToBytes) ?: ByteArray(0)

                            val config = ByteArray(csd0.size + csd1.size).also { csd0.copyInto(it); csd1.copyInto(it, csd0.size) }

                            if (config.isNotEmpty()) onEncoded(MediaCodec.BufferInfo().apply { flags = MediaCodec.BUFFER_FLAG_CODEC_CONFIG }, config)

                        }

                        override fun onOutputBufferAvailable(codec: MediaCodec, index: Int, info: MediaCodec.BufferInfo) {

                            try {

                                val buffer = codec.getOutputBuffer(index)

                                if (buffer != null && info.size > 0) {

                                    buffer.position(info.offset); buffer.limit(info.offset + info.size)

                                    val bytes = ByteArray(info.size); buffer.get(bytes)

                                    onEncoded(info, bytes)

                                    stats()

                                }

                            } catch (e: Exception) { onError(e) }

                            finally { runCatching { codec.releaseOutputBuffer(index, false) } }

                        }

                        override fun onError(codec: MediaCodec, e: MediaCodec.CodecException) {

                            onError(e)

                            if (!readyCallbackSent) ready(false, e.message)

                        }

                    }, handler)

                    encoder.configure(choice, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)

                    inputSurface = encoder.createInputSurface()

                    encoder.start()

                }

                manager.openCamera(option.openId, object : CameraDevice.StateCallback() {

                    override fun onOpened(camera: CameraDevice) {

                        if (stopped.get()) { camera.close(); return }

                        device = camera

                        configureSession(camera)

                    }

                    override fun onDisconnected(camera: CameraDevice) { camera.close(); device = null; ready(false, "La cámara se desconectó") }

                    override fun onError(camera: CameraDevice, error: Int) {

                        camera.close(); device = null

                        ready(false, "Camera2 error $error")

                    }

                }, handler)

            } catch (e: Exception) {

                onError(e); ready(false, e.message)

            }

        }

    }



    private fun configureSession(camera: CameraDevice, completion: ((Boolean, String?) -> Unit)? = null) {

        val surface = inputSurface ?: return

        try {

            val output = OutputConfiguration(surface)

            option.physicalId?.let(output::setPhysicalCameraId)

            val config = SessionConfiguration(SessionConfiguration.SESSION_REGULAR, listOf(output), context.mainExecutor,

                object : android.hardware.camera2.CameraCaptureSession.StateCallback() {

                    override fun onConfigured(newSession: android.hardware.camera2.CameraCaptureSession) {

                        if (stopped.get()) { newSession.close(); return }

                        session = newSession

                        try {

                            newSession.setRepeatingRequest(makeRequest(camera), null, handler)

                            ready(true, null)

                            completion?.invoke(true, null)

                        } catch (e: Exception) { onError(e); ready(false, e.message) }

                    }

                    override fun onConfigureFailed(failed: android.hardware.camera2.CameraCaptureSession) {

                        failed.close()

                        val message = "No se pudo configurar Camera2 para ${width}x${height}"

                        ready(false, message)

                        completion?.invoke(false, message)

                    }

                })

            camera.createCaptureSession(config)

        } catch (e: Exception) { onError(e); ready(false, e.message) }

    }



    private fun makeRequest(camera: CameraDevice): CaptureRequest {

        val builder = camera.createCaptureRequest(CameraDevice.TEMPLATE_RECORD)

        builder.addTarget(inputSurface!!)

        builder.set(CaptureRequest.CONTROL_MODE, CameraMetadata.CONTROL_MODE_AUTO)

        val manager = context.getSystemService(CameraManager::class.java)

        val c = manager.getCameraCharacteristics(option.openId)

        val frameRanges = c.get(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES).orEmpty()

        val range = frameRanges.firstOrNull { it.lower == fps && it.upper == fps } ?: frameRanges.firstOrNull { it.lower <= fps && it.upper >= fps }

        if (range != null) builder.set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE, range)

        applySettings(builder, settings)

        return builder.build()

    }



    private fun applySettings(builder: CaptureRequest.Builder, s: CaptureSettings) {

        if (s.autoExposure) {

            builder.set(CaptureRequest.CONTROL_AE_MODE, CameraMetadata.CONTROL_AE_MODE_ON)

        } else {

            builder.set(CaptureRequest.CONTROL_AE_MODE, CameraMetadata.CONTROL_AE_MODE_OFF)

            s.iso?.let { builder.set(CaptureRequest.SENSOR_SENSITIVITY, it) }

            s.exposureNs?.let { builder.set(CaptureRequest.SENSOR_EXPOSURE_TIME, it) }

            builder.set(CaptureRequest.SENSOR_FRAME_DURATION, 1_000_000_000L / s.fps)

        }

        if (s.focusDistance != null) {

            builder.set(CaptureRequest.CONTROL_AF_MODE, CameraMetadata.CONTROL_AF_MODE_OFF)

            builder.set(CaptureRequest.LENS_FOCUS_DISTANCE, s.focusDistance)

        } else {

            builder.set(CaptureRequest.CONTROL_AF_MODE, CameraMetadata.CONTROL_AF_MODE_CONTINUOUS_VIDEO)

        }

        builder.set(CaptureRequest.CONTROL_AWB_MODE, s.awbMode)

    }



    fun switchCamera(newOption: CameraOption, callback: (Boolean, String?) -> Unit) {

        handler.post {

            try {

                if (newOption.sizes.none { it.width == width && it.height == height }) throw IllegalArgumentException("Modo no admitido por la cámara")

                settings.copy().validate(newOption)

                session?.close(); session = null

                device?.close(); device = null

                option = newOption

                val manager = context.getSystemService(CameraManager::class.java)

                manager.openCamera(newOption.openId, object : CameraDevice.StateCallback() {

                    override fun onOpened(camera: CameraDevice) {

                        device = camera

                        configureSession(camera, callback)

                    }

                    override fun onDisconnected(camera: CameraDevice) { camera.close(); device = null; callback(false, "La cámara se desconectó") }

                    override fun onError(camera: CameraDevice, error: Int) { camera.close(); device = null; callback(false, "Camera2 error $error") }

                }, handler)

            } catch (e: Exception) { callback(false, e.message) }

        }

    }



    fun updateSettings(command: JSONObject, callback: (Boolean, String?, JSONObject) -> Unit) {

        handler.post {

            val previous = settings.copy()
            try {

                if (command.has("autoExposure")) settings.autoExposure = command.getBoolean("autoExposure")

                if (command.has("iso")) settings.iso = command.getInt("iso")

                if (command.has("exposureNs")) settings.exposureNs = command.getLong("exposureNs")

                if (command.has("focusDistance")) settings.focusDistance = command.getDouble("focusDistance").toFloat()

                if (command.has("autoFocus") && command.getBoolean("autoFocus")) settings.focusDistance = null

                if (command.has("awbMode")) settings.awbMode = command.getInt("awbMode")

                settings.validate(option)

                val camera = device ?: throw IllegalStateException("La cámara no está abierta")

                val activeSession = session ?: throw IllegalStateException("La sesión no está lista")

                activeSession.setRepeatingRequest(makeRequest(camera), null, handler)

                callback(true, null, JSONObject().put("autoExposure", settings.autoExposure)

                    .put("iso", settings.iso ?: JSONObject.NULL).put("exposureNs", settings.exposureNs ?: JSONObject.NULL)

                    .put("focusDistance", settings.focusDistance?.toDouble() ?: JSONObject.NULL)

                    .put("awbMode", settings.awbMode))

            } catch (e: Exception) { settings = previous; callback(false, e.message, JSONObject()) }

        }

    }



    fun requestKeyFrame() {

        handler.post { runCatching { codec?.setParameters(Bundle().apply { putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0) }) } }

    }



    fun stop() {

        if (!stopped.compareAndSet(false, true)) return

        handler.post {

            runCatching { session?.stopRepeating() }

            runCatching { session?.close() }; session = null

            runCatching { device?.close() }; device = null

            runCatching { codec?.stop() }; runCatching { codec?.release() }; codec = null

            runCatching { inputSurface?.release() }; inputSurface = null

            thread.quitSafely()

        }

    }



    private fun ready(success: Boolean, error: String?) {

        if (readyCallbackSent && success) return

        readyCallbackSent = success

        onReady(this, success, error)

    }



    private fun stats() {

        val count = frameCount.incrementAndGet()

        val now = System.currentTimeMillis()

        if (now - lastStatsMs >= 1000) {

            val fpsNow = count * 1000 / (now - lastStatsMs).coerceAtLeast(1)
            ServiceStateStore.setLiveFps(fpsNow.toInt())
            frameCount.set(0); lastStatsMs = now

            // The service UI and desktop can inspect delivered FPS through the receiver counters.

            runCatching { android.util.Log.d("S24Webcam", "encoder_fps=$fpsNow") }

        }

    }



    private fun bufferToBytes(source: ByteBuffer): ByteArray = ByteArray(source.remaining()).also(source::get)

}
