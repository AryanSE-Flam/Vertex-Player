package com.flam.vertex

import android.content.Context
import android.graphics.SurfaceTexture
import android.opengl.GLSurfaceView
import android.opengl.Matrix
import android.util.AttributeSet
import android.util.Log
import android.view.Surface
import android.widget.FrameLayout
import java.io.File
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger
import javax.microedition.khronos.egl.EGLConfig
import javax.microedition.khronos.opengles.GL10

/**
 * Plays a Vertex Flick (.vrt). Add it to a layout like any other view, then call
 * [playAsset] or [playFile]. The hosting activity must forward [onResume] and [onPause].
 *
 * Follows the Flick's scene graph like the web player: loop scenes replay, "complete" edges
 * are followed, and a scene with neither returns to the loop scene. No sound, taps,
 * variables or streaming yet.
 *
 * Only one VertexPlayerView may exist in a process at a time, because sokol_gfx keeps
 * one global state.
 */
class VertexPlayerView @JvmOverloads constructor(
    context: Context,
    attrs: AttributeSet? = null,
) : FrameLayout(context, attrs) {

    private val renderer = VideoRenderer()
    private val glView = PlayerSurfaceView(context, renderer)

    init {
        addView(glView, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT))
    }

    /**
     * Plays a .vrt from the app's assets. [hasAlpha] says the video is stacked colour (top
     * half) over an alpha matte (bottom half); H.264 files cannot say this themselves.
     */
    fun playAsset(assetName: String, hasAlpha: Boolean = false) {
        val assets = context.assets
        load("asset $assetName", hasAlpha) { assets.open(assetName).use { it.readBytes() } }
    }

    /** Plays a .vrt file from storage. See [playAsset] for [hasAlpha]. */
    fun playFile(file: File, hasAlpha: Boolean = false) {
        load("file ${file.path}", hasAlpha) { file.readBytes() }
    }

    /** Jumps to the scene with this graph id, like the web player's seekToScene. */
    fun jumpToScene(sceneId: String) {
        glView.queueEvent {
            if (!NativeBridge.nativeJumpToScene(sceneId)) Log.e(TAG, "cannot jump to scene $sceneId (see native log)")
        }
    }

    fun onResume() = glView.onResume()

    fun onPause() = glView.onPause()

    private fun load(name: String, hasAlpha: Boolean, read: () -> ByteArray) {
        // Runs on the render thread so all native calls stay on one thread. Reading the
        // file there also keeps it off the main thread.
        val requestedNs = System.nanoTime()
        glView.queueEvent {
            val readStartNs = System.nanoTime()
            val bytes = try {
                read()
            } catch (e: Exception) {
                Log.e(TAG, "cannot read $name", e)
                return@queueEvent
            }
            val ok = NativeBridge.nativeLoad(bytes, hasAlpha, requestedNs, readStartNs, System.nanoTime())
            if (ok) {
                Log.i(TAG, "loaded $name (${bytes.size} bytes), alpha setting $hasAlpha")
            } else {
                Log.e(TAG, "cannot play $name; see the VertexPlayer native log lines above")
            }
        }
    }

    private class VideoRenderer : GLSurfaceView.Renderer {
        private var surfaceTexture: SurfaceTexture? = null
        private var surface: Surface? = null
        private val pendingFrames = AtomicInteger(0)
        private val texMatrix = FloatArray(16).also { Matrix.setIdentityM(it, 0) }

        override fun onSurfaceCreated(gl: GL10?, config: EGLConfig?) {
            // Also runs again if GLSurfaceView lost and recreated its context; the native side
            // then rebuilds its GPU objects and restarts the scene on the new surface.
            releaseSurface()
            val texture = NativeBridge.nativeInitGl()
            if (texture == 0) {
                Log.e(TAG, "renderer setup failed; nothing will be drawn (see native log)")
                return
            }
            val st = SurfaceTexture(texture)
            st.setOnFrameAvailableListener { pendingFrames.incrementAndGet() }
            surfaceTexture = st
            surface = Surface(st).also { NativeBridge.nativeSetSurface(it) }
        }

        override fun onSurfaceChanged(gl: GL10?, width: Int, height: Int) {
            NativeBridge.nativeResize(width, height)
        }

        override fun onDrawFrame(gl: GL10?) {
            var latched = 0
            val st = surfaceTexture
            if (st != null) {
                val pending = pendingFrames.getAndUpdate { if (it > 0) it - 1 else 0 }
                if (pending > 0) {
                    if (pending > 1) {
                        Log.w(TAG, "$pending decoded frames were waiting for the texture; showing one per draw")
                    }
                    st.updateTexImage()
                    st.getTransformMatrix(texMatrix)
                    latched = 1
                }
            }
            NativeBridge.nativeDrawFrame(texMatrix, latched)
        }

        /** Render thread only. */
        fun release() {
            NativeBridge.nativeRelease()
            releaseSurface()
        }

        private fun releaseSurface() {
            if (surface != null) NativeBridge.nativeSetSurface(null)
            surface?.release()
            surface = null
            surfaceTexture?.release()
            surfaceTexture = null
            pendingFrames.set(0)
        }
    }

    private class PlayerSurfaceView(context: Context, private val videoRenderer: VideoRenderer) :
        GLSurfaceView(context) {
        init {
            setEGLContextClientVersion(3)
            setEGLConfigChooser(8, 8, 8, 8, 0, 0)
            // Keeping the context across pause avoids rebuilding the decoder on every
            // background/foreground. The device may still drop it; onSurfaceCreated copes.
            preserveEGLContextOnPause = true
            setRenderer(videoRenderer)
            renderMode = RENDERMODE_CONTINUOUSLY
        }

        override fun onDetachedFromWindow() {
            // GLSurfaceView stops its render thread on detach and drops queued events, so
            // release the native player first and wait for it (as GLSurfaceView itself
            // waits for its thread to exit).
            val done = CountDownLatch(1)
            queueEvent {
                videoRenderer.release()
                done.countDown()
            }
            if (!done.await(1, TimeUnit.SECONDS)) {
                Log.e(TAG, "native release did not finish within 1 s; the decoder may leak")
            }
            super.onDetachedFromWindow()
        }
    }

    private companion object {
        const val TAG = "VertexPlayerView"
    }
}
