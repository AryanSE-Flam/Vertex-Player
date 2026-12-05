package com.flam.vertex

import android.view.Surface

/**
 * JNI declarations for libvertexplayer. Every call must happen on the GLSurfaceView render
 * thread; [VertexPlayerView] is the only caller.
 */
internal object NativeBridge {
    init {
        System.loadLibrary("vertexplayer")
    }

    /** Sets up sokol on the current GL context. Returns the external texture name, or 0. */
    @JvmStatic external fun nativeInitGl(): Int

    @JvmStatic external fun nativeResize(width: Int, height: Int)

    /** The decoder's output surface; null detaches it. */
    @JvmStatic external fun nativeSetSurface(surface: Surface?)

    /**
     * Hands over the whole .vrt file. Returns false when it cannot be played (see logcat).
     * The three times are System.nanoTime() values for the startup timeline in the log.
     */
    @JvmStatic external fun nativeLoad(
        bytes: ByteArray,
        hasAlpha: Boolean,
        requestedNs: Long,
        readStartNs: Long,
        readEndNs: Long,
    ): Boolean

    /** One draw tick: pumps the decoder and draws. [framesLatched] is 0 or 1. */
    @JvmStatic external fun nativeDrawFrame(texMatrix: FloatArray, framesLatched: Int)

    /** Jumps to a scene by its graph id. Returns false when it is unknown (see logcat). */
    @JvmStatic external fun nativeJumpToScene(sceneId: String): Boolean

    @JvmStatic external fun nativeRelease()
}
