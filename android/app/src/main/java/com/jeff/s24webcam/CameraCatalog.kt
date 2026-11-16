package com.jeff.s24webcam



import android.content.Context

import android.hardware.camera2.CameraCharacteristics

import android.hardware.camera2.CameraManager

import android.media.MediaCodecList

import android.media.MediaFormat

import android.media.MediaCodec

import android.util.Size

import org.json.JSONArray

import org.json.JSONObject



internal data class VideoMode(val width: Int, val height: Int, val fps: Int)



internal data class CameraOption(

    val id: String,

    val openId: String,

    val physicalId: String?,

    val title: String,

    val orientation: Int,

    val sizes: List<Size>,

    val profiles: List<VideoMode>,

    val manualSensor: Boolean,

    val minIso: Int?,

    val maxIso: Int?,

    val minExposureNs: Long?,

    val maxExposureNs: Long?,

    val minFocus: Float?,

    val maxFocus: Float?,

    val awbModes: List<Int>,

)



internal class CameraCatalog(context: Context) {

    private val manager = context.getSystemService(CameraManager::class.java)



    fun options(): List<CameraOption> = buildList {

        for (cameraId in manager.cameraIdList) {

            val logical = manager.getCameraCharacteristics(cameraId)

            add(option(cameraId, cameraId, null, logical))

            for (physicalId in logical.physicalCameraIds) {

                val physical = runCatching { manager.getCameraCharacteristics(physicalId) }.getOrNull() ?: continue

                add(option("$cameraId/$physicalId", cameraId, physicalId, physical))

            }

        }

    }



    fun json(): JSONArray = JSONArray().apply {

        options().forEach { option ->

            put(JSONObject().apply {

                put("id", option.id)

                put("name", option.title)

                put("openId", option.openId)

                option.physicalId?.let { put("physicalId", it) }

                put("orientation", option.orientation)

                put("manualSensor", option.manualSensor)

                option.minIso?.let { put("minIso", it) }

                option.maxIso?.let { put("maxIso", it) }

                option.minExposureNs?.let { put("minExposureNs", it) }

                option.maxExposureNs?.let { put("maxExposureNs", it) }

                option.minFocus?.let { put("minFocus", it.toDouble()) }

                option.maxFocus?.let { put("maxFocus", it.toDouble()) }

                put("sizes", JSONArray().apply {

                    option.sizes.forEach { size -> put(JSONObject().put("width", size.width).put("height", size.height)) }

                })

                put("profiles", JSONArray().apply {

                    option.profiles.forEach { mode -> put(JSONObject().put("width", mode.width).put("height", mode.height).put("fps", mode.fps)) }

                })

                put("awbModes", JSONArray(option.awbModes))

            })

        }

    }



    private fun option(id: String, openId: String, physicalId: String?, c: CameraCharacteristics): CameraOption {

        val facing = when (c.get(CameraCharacteristics.LENS_FACING)) {

            CameraCharacteristics.LENS_FACING_FRONT -> "Frontal"

            CameraCharacteristics.LENS_FACING_BACK -> "Trasera"

            else -> "Externa"

        }

        val focal = c.get(CameraCharacteristics.LENS_INFO_AVAILABLE_FOCAL_LENGTHS)?.minOrNull()

        val focalLabel = focal?.let { " · ${"%.1f".format(it)} mm" }.orEmpty()

        val ranges = c.get(CameraCharacteristics.SENSOR_INFO_SENSITIVITY_RANGE)

        val exposure = c.get(CameraCharacteristics.SENSOR_INFO_EXPOSURE_TIME_RANGE)

        val focus = c.get(CameraCharacteristics.LENS_INFO_MINIMUM_FOCUS_DISTANCE)

        val modes = c.get(CameraCharacteristics.CONTROL_AWB_AVAILABLE_MODES)?.toList().orEmpty()

        val capabilities = c.get(CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES)?.toSet().orEmpty()

        val manual = capabilities.contains(CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES_MANUAL_SENSOR)

        val sizes = c.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP)

            ?.getOutputSizes(MediaCodec::class.java)

            ?.filter { it.width >= 640 && it.height >= 360 }

            ?.distinctBy { it.width to it.height }

            ?.sortedByDescending { it.width * it.height }

            .orEmpty()

        val map = c.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP)

        val fpsRanges = manager.getCameraCharacteristics(openId)

            .get(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES).orEmpty()

        val hardware = MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos.filter { it.isEncoder && it.isHardwareAccelerated }

        val profiles = listOf(VideoMode(1920,1080,30), VideoMode(1920,1080,60), VideoMode(3840,2160,30)).filter { mode ->

            val size = Size(mode.width, mode.height)

            val duration = runCatching { map?.getOutputMinFrameDuration(MediaCodec::class.java, size) ?: 0L }.getOrDefault(0L)

            size in sizes && fpsRanges.any { it.lower <= mode.fps && it.upper >= mode.fps } &&

                (duration == 0L || duration <= 1_000_000_000L / mode.fps + 1000L) &&

                hardware.any { info -> runCatching {

                    info.getCapabilitiesForType(MediaFormat.MIMETYPE_VIDEO_AVC).videoCapabilities

                        .areSizeAndRateSupported(mode.width, mode.height, mode.fps.toDouble())

                }.getOrDefault(false) }

        }

        return CameraOption(

            id, openId, physicalId,

            "$facing · cámara $id$focalLabel",

            c.get(CameraCharacteristics.SENSOR_ORIENTATION) ?: 0,

            sizes, profiles, manual,

            ranges?.lower, ranges?.upper,

            exposure?.lower, exposure?.upper,

            if (focus != null && focus > 0f) 0f else null,

            if (focus != null && focus > 0f) focus else null,

            modes,

        )

    }

}
