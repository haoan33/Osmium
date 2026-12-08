package com.osmium.osmium_mobile

import android.os.Build
import android.view.Surface
import io.flutter.view.TextureRegistry

class VideoSurfaceBridge(
    private val textureRegistry: TextureRegistry,
    private val onSurfaceHandleChanged: (Long) -> Unit
) {
    private var producer: TextureRegistry.SurfaceProducer? = null
    private var currentSurfaceHandle: Long = 0L
    private var boundSurface: Surface? = null
    private var targetFrameRateHz: Float = 0f
    @Volatile
    private var activityResumed: Boolean = true
    @Volatile
    private var surfaceCleanedUp: Boolean = false

    companion object {
        init {
            System.loadLibrary("osmium_mobile_engine")
        }
    }

    private external fun nativeRegisterSurface(surface: Surface): Long
    private external fun nativeUnregisterSurface(handleId: Long)
    private external fun nativeUpdateAndroidNetworks(
        ifNames: Array<String>,
        netHandles: LongArray,
        wifiFlags: BooleanArray,
        cellularFlags: BooleanArray
    )

    fun updateAndroidNetworks(
        ifNames: Array<String>,
        netHandles: LongArray,
        wifiFlags: BooleanArray,
        cellularFlags: BooleanArray
    ) {
        nativeUpdateAndroidNetworks(ifNames, netHandles, wifiFlags, cellularFlags)
    }

    fun setTargetFrameRate(fps: Int) {
        targetFrameRateHz = if (fps > 0) fps.coerceIn(30, 240).toFloat() else 0f
        boundSurface?.let { applySurfaceFrameRate(it) }
    }

    private fun applySurfaceFrameRate(surface: Surface) {
        if (!surface.isValid) return
        try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                surface.setFrameRate(
                    targetFrameRateHz,
                    if (targetFrameRateHz > 0f) {
                        Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE
                    } else {
                        Surface.FRAME_RATE_COMPATIBILITY_DEFAULT
                    },
                    Surface.CHANGE_FRAME_RATE_ALWAYS
                )
            } else if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                surface.setFrameRate(
                    targetFrameRateHz,
                    if (targetFrameRateHz > 0f) {
                        Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE
                    } else {
                        Surface.FRAME_RATE_COMPATIBILITY_DEFAULT
                    }
                )
            }
        } catch (_: Exception) {
        }
    }

    fun setActivityResumed(resumed: Boolean) {
        activityResumed = resumed
        if (resumed) {
            val prod = producer ?: return
            if (surfaceCleanedUp || currentSurfaceHandle == 0L) {
                val surf = prod.surface
                if (surf.isValid) {
                    surfaceCleanedUp = false
                    rebindSurface(prod)
                }
            }
        }
    }

    fun createSurface(width: Int, height: Int): Map<String, Long> {
        destroySurface()
        surfaceCleanedUp = false
        val prod = textureRegistry.createSurfaceProducer()
        prod.setSize(width.coerceAtLeast(16), height.coerceAtLeast(16))
        prod.setCallback(object : TextureRegistry.SurfaceProducer.Callback {
            override fun onSurfaceAvailable() {
                surfaceCleanedUp = false
                rebindSurface(prod)
            }

            override fun onSurfaceCleanup() {
                surfaceCleanedUp = true
                releaseNativeHandle()
                onSurfaceHandleChanged(0L)
            }
        })
        producer = prod
        rebindSurface(prod)
        return mapOf(
            "textureId" to prod.id(),
            "surfaceHandleId" to currentSurfaceHandle
        )
    }

    private fun rebindSurface(prod: TextureRegistry.SurfaceProducer) {
        releaseNativeHandle()
        val surf = prod.surface
        if (surf.isValid) {
            boundSurface = surf
            applySurfaceFrameRate(surf)
            currentSurfaceHandle = nativeRegisterSurface(surf)
            onSurfaceHandleChanged(currentSurfaceHandle)
        }
    }

    fun rebindCurrentSurface(): Long {
        if (!activityResumed) return 0L
        val prod = producer ?: return 0L
        val surf = prod.surface
        if (!surf.isValid) return 0L
        surfaceCleanedUp = false
        rebindSurface(prod)
        return currentSurfaceHandle
    }

    fun resizeSurface(width: Int, height: Int) {
        val prod = producer ?: return
        prod.setSize(width.coerceAtLeast(16), height.coerceAtLeast(16))
        val surf = prod.surface
        if (surf.isValid && (surf !== boundSurface || currentSurfaceHandle == 0L)) {
            rebindSurface(prod)
        }
    }

    private fun releaseNativeHandle() {
        val h = currentSurfaceHandle
        currentSurfaceHandle = 0L
        boundSurface = null
        if (h != 0L) {
            nativeUnregisterSurface(h)
        }
    }

    fun destroySurface() {
        releaseNativeHandle()
        producer?.release()
        producer = null
    }
}
