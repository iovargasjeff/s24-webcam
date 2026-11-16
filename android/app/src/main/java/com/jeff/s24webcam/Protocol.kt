package com.jeff.s24webcam

import java.io.DataOutputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder

internal object Protocol {
    const val VERSION = 1
    const val MAX_FRAME_BYTES = 4 * 1024 * 1024
    const val PACKET_CONFIG = 1
    const val PACKET_FRAME = 2
    const val PACKET_HEARTBEAT = 3
    const val FLAG_KEY_FRAME = 1

    fun writeVideoPacket(
        output: DataOutputStream,
        kind: Int,
        flags: Int,
        sequence: Int,
        presentationTimeUs: Long,
        bytes: ByteArray,
    ) {
        require(bytes.size <= MAX_FRAME_BYTES) { "encoded packet exceeds protocol limit" }
        val header = ByteBuffer.allocate(24).order(ByteOrder.BIG_ENDIAN)
            .put(byteArrayOf('S'.code.toByte(), '2'.code.toByte(), '4'.code.toByte(), 'V'.code.toByte()))
            .put(VERSION.toByte())
            .put(kind.toByte())
            .putShort(flags.toShort())
            .putInt(sequence)
            .putLong(presentationTimeUs)
            .putInt(bytes.size)
            .array()
        output.write(header)
        output.write(bytes)
        output.flush()
    }
}
