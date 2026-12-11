package com.osmium.osmium_mobile

import android.os.Build
import android.os.CombinedVibration
import android.os.Handler
import android.os.Looper
import android.os.VibrationEffect
import android.os.Vibrator
import android.os.SystemClock
import android.util.Log
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import io.flutter.plugin.common.EventChannel
import kotlin.math.abs
import kotlin.math.hypot
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt

class InputCaptureBridge : EventChannel.StreamHandler {
    companion object {
        private const val TAG = "OsmiumTouchpad"
        private const val TP_TWO_UNDECIDED = 0
        private const val TP_TWO_SCROLL = 1
        private const val TP_TWO_PINCH = 2

        private const val TAP_SLOP = 24f
        private const val TWO_FINGER_TAP_SLOP = 34f
        private const val TWO_FINGER_TAP_MAX_SPAN_DELTA = 20f
        private const val TWO_FINGER_TAP_MAX_MS = 350L
        private const val TWO_FINGER_PHYSICAL_CLICK_WINDOW_MS = 180L
        private const val TAP_DRAG_ARM_WINDOW_MS = 230L
        private const val DOUBLE_TAP_MAX_DIST = 260f
        private const val PINCH_LOCK_SPAN_DELTA = 20f
        private const val PINCH_ANCHORED_LOCK_SPAN_DELTA = 38f
        private const val PINCH_MIN_BOTH_MOVE = 4.0f
        private const val PINCH_SAME_DIR_COS = 0.25f
        private const val PINCH_OPPOSING_COS = -0.15f
        private const val PINCH_ANCHORED_RADIAL_RATIO = 0.80f
        private const val PINCH_STEP_SPAN = 18f
        private const val MULTI_SWIPE_LIVE_DIST = 56f
        private const val MULTI_SWIPE_LIFT_DIST = 32f
        private const val APP_SWITCH_STEP_X = 95f
    }

    private val mainHandler = Handler(Looper.getMainLooper())
    @Volatile
    private var eventSink: EventChannel.EventSink? = null
    private var pendingSurfaceHandleId: Long? = null
    private var lastMouseButtons: Int = 0
    private var gamepadButtonsMask: Int = 0
    private var gamepadDeviceId: Int = -1
    private var lastLx: Int = 0
    private var lastLy: Int = 0
    private var lastRx: Int = 0
    private var lastRy: Int = 0
    private var lastLt: Int = 0
    private var lastRt: Int = 0

    // Windows Precision Touchpad gesture state for Android captured SOURCE_TOUCHPAD events.
    private var tpActive = false
    private var tpDownTimeMs = 0L
    private var tpMaxPointers = 0
    private var tpMoved = false
    private var tpMovedReason = ""
    private var tpPhysicalClickOccurred = false
    private var tpPhysicalRemappedPrimaryToRight = false
    private var tpTapDragging = false
    private var pendingSingleTapAtMs = 0L
    private var pendingSingleTapX = 0f
    private var pendingSingleTapY = 0f
    private var pendingSingleTapRunnable: Runnable? = null
    private var pendingDoubleClick2Runnable: Runnable? = null
    private var pendingClickUpButton = 0
    private var pendingClickUpRunnable: Runnable? = null
    private var tpStartCentroidX = 0f
    private var tpStartCentroidY = 0f
    private var tpPrevCentroidX = 0f
    private var tpPrevCentroidY = 0f
    private var tpPrevPointerCount = 0
    private var tpTwoFingerMode = TP_TWO_UNDECIDED
    private var tpStartSpan = 0f
    private var tpPrevSpan = 0f
    private var tpTwoFingerId0 = -1
    private var tpTwoFingerId1 = -1
    private var tpStartF0X = 0f
    private var tpStartF0Y = 0f
    private var tpStartF1X = 0f
    private var tpStartF1Y = 0f
    private var tpScrollAccumX = 0f
    private var tpScrollAccumY = 0f
    private var tpPinchAccum = 0f
    private var tpMultiFingerCount = 0
    private var tpMultiDeltaX = 0f
    private var tpMultiDeltaY = 0f
    private var tpMultiSwipeTriggered = false
    private var tpAppSwitchActive = false
    private var tpAppSwitchAccumX = 0f
    private var tpScaleX = 1f
    private var tpScaleY = 1f
    private var tpCachedDeviceId = -1

    override fun onListen(arguments: Any?, events: EventChannel.EventSink?) {
        eventSink = events
        val pending = pendingSurfaceHandleId
        if (events != null && pending != null) {
            pendingSurfaceHandleId = null
            emitSurfaceChanged(pending)
        }
    }

    override fun onCancel(arguments: Any?) {
        setGamepadRumble(0, 0)
        eventSink = null
    }

    private fun postEvent(payload: Map<String, Any>) {
        if (Looper.myLooper() == Looper.getMainLooper()) {
            eventSink?.success(payload)
        } else {
            mainHandler.post { eventSink?.success(payload) }
        }
    }

    fun emitAccessibilityKey(
        keyCode: Int,
        scanCode: Int,
        isDown: Boolean,
        isRepeat: Boolean,
        metaState: Int = 0
    ): Boolean {
        if (eventSink == null) return false
        postEvent(
            mapOf(
                "kind" to "a11y_key",
                "keyCode" to keyCode,
                "scanCode" to scanCode,
                "isDown" to isDown,
                "isRepeat" to isRepeat,
                "metaState" to metaState
            )
        )
        return true
    }

    fun emitAccessibilityReleaseAll() {
        if (eventSink == null) return
        postEvent(mapOf("kind" to "a11y_release_all"))
    }

    fun emitAccessibilityServiceState(enabled: Boolean) {
        if (eventSink == null) return
        postEvent(
            mapOf(
                "kind" to "a11y_state",
                "enabled" to enabled
            )
        )
    }

    fun emitSurfaceChanged(surfaceHandleId: Long) {
        val sink = eventSink
        if (sink == null) {
            pendingSurfaceHandleId = surfaceHandleId
            return
        }
        sink.success(
            mapOf(
                "kind" to "surface_changed",
                "surfaceHandleId" to surfaceHandleId
            )
        )
    }

    private var lastLoggedCaptureDeviceId = -1
    private var lastLoggedCaptureSource = 0

    fun handleCapturedPointerEvent(event: MotionEvent): Boolean {
        val sink = eventSink ?: return false
        if (event.deviceId != lastLoggedCaptureDeviceId || event.source != lastLoggedCaptureSource) {
            lastLoggedCaptureDeviceId = event.deviceId
            lastLoggedCaptureSource = event.source
            val devName = InputDevice.getDevice(event.deviceId)?.name ?: "unknown"
            Log.d(
                TAG,
                "captured event deviceId=${event.deviceId} name=$devName source=0x${event.source.toString(16)}"
            )
        }
        if ((event.source and InputDevice.SOURCE_TOUCHPAD) == InputDevice.SOURCE_TOUCHPAD) {
            return handleCapturedTouchpadEvent(event, sink)
        }
        when (event.actionMasked) {
            MotionEvent.ACTION_MOVE, MotionEvent.ACTION_HOVER_MOVE -> {
                var dx = event.x
                var dy = event.y
                if (dx == 0f && dy == 0f) {
                    dx = event.getAxisValue(MotionEvent.AXIS_RELATIVE_X)
                    dy = event.getAxisValue(MotionEvent.AXIS_RELATIVE_Y)
                }
                if (dx != 0f || dy != 0f) {
                    sink.success(
                        mapOf(
                            "kind" to "pointer_delta",
                            "dx" to dx.toDouble(),
                            "dy" to dy.toDouble()
                        )
                    )
                }
                emitButtonDiff(event.buttonState)
            }
            MotionEvent.ACTION_BUTTON_PRESS -> {
                val state = event.buttonState or event.actionButton
                emitButtonDiff(state)
            }
            MotionEvent.ACTION_BUTTON_RELEASE -> {
                val state = event.buttonState and event.actionButton.inv()
                emitButtonDiff(state)
            }
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_UP -> {
                emitButtonDiff(event.buttonState)
            }
            MotionEvent.ACTION_SCROLL -> {
                val v = (event.getAxisValue(MotionEvent.AXIS_VSCROLL) * 120f).roundToInt()
                val h = (event.getAxisValue(MotionEvent.AXIS_HSCROLL) * 120f).roundToInt()
                if (v != 0 || h != 0) {
                    sink.success(
                        mapOf(
                            "kind" to "pointer_wheel",
                            "dx" to h,
                            "dy" to v
                        )
                    )
                }
            }
        }
        return true
    }

    private fun updateTouchpadScale(deviceId: Int) {
        if (deviceId == tpCachedDeviceId) return
        tpCachedDeviceId = deviceId
        val dev = InputDevice.getDevice(deviceId)
        val rx = dev?.getMotionRange(MotionEvent.AXIS_X, InputDevice.SOURCE_TOUCHPAD)
            ?: dev?.getMotionRange(MotionEvent.AXIS_X)
        val ry = dev?.getMotionRange(MotionEvent.AXIS_Y, InputDevice.SOURCE_TOUCHPAD)
            ?: dev?.getMotionRange(MotionEvent.AXIS_Y)
        // Prefer physical resolution (units/mm -> ~12.5 logical px per mm); fall back to range normalization.
        val resX = rx?.resolution ?: 0f
        val resY = ry?.resolution ?: 0f
        if (resX > 0.5f && resY > 0.5f) {
            tpScaleX = 12.5f / resX
            tpScaleY = 12.5f / resY
        } else {
            val rangeX = rx?.range ?: 0f
            val rangeY = ry?.range ?: 0f
            val maxRange = max(rangeX, rangeY)
            if (maxRange > 10f) {
                val uniform = 1150f / maxRange
                tpScaleX = uniform
                tpScaleY = uniform
            } else {
                tpScaleX = 1f
                tpScaleY = 1f
            }
        }
        Log.d(
            TAG,
            "touchpad scale deviceId=$deviceId res=($resX,$resY) range=(${rx?.range},${ry?.range}) scale=($tpScaleX,$tpScaleY)"
        )
    }

    private fun computeCentroid(event: MotionEvent, excludeIndex: Int = -1): Pair<Float, Float> {
        var sx = 0f
        var sy = 0f
        var count = 0
        for (i in 0 until event.pointerCount) {
            if (i == excludeIndex) continue
            sx += event.getX(i) * tpScaleX
            sy += event.getY(i) * tpScaleY
            count++
        }
        return if (count > 0) (sx / count) to (sy / count) else 0f to 0f
    }

    private fun computeSpan(event: MotionEvent): Float {
        if (event.pointerCount < 2) return 0f
        val dx = (event.getX(0) - event.getX(1)) * tpScaleX
        val dy = (event.getY(0) - event.getY(1)) * tpScaleY
        return hypot(dx, dy)
    }

    private fun clearTwoFingerStart() {
        tpTwoFingerId0 = -1
        tpTwoFingerId1 = -1
        tpStartF0X = 0f
        tpStartF0Y = 0f
        tpStartF1X = 0f
        tpStartF1Y = 0f
    }

    private fun initTwoFingerStart(event: MotionEvent) {
        if (event.pointerCount < 2) {
            clearTwoFingerStart()
            return
        }
        tpTwoFingerId0 = event.getPointerId(0)
        tpStartF0X = event.getX(0) * tpScaleX
        tpStartF0Y = event.getY(0) * tpScaleY
        tpTwoFingerId1 = event.getPointerId(1)
        tpStartF1X = event.getX(1) * tpScaleX
        tpStartF1Y = event.getY(1) * tpScaleY
    }

    private fun decideTwoFingerMode(
        event: MotionEvent,
        totalDist: Float,
        totalSpanDelta: Float
    ): Int {
        val idx0 = event.findPointerIndex(tpTwoFingerId0)
        val idx1 = event.findPointerIndex(tpTwoFingerId1)
        if (idx0 < 0 || idx1 < 0) {
            initTwoFingerStart(event)
            return TP_TWO_UNDECIDED
        }

        val v0x = event.getX(idx0) * tpScaleX - tpStartF0X
        val v0y = event.getY(idx0) * tpScaleY - tpStartF0Y
        val v1x = event.getX(idx1) * tpScaleX - tpStartF1X
        val v1y = event.getY(idx1) * tpScaleY - tpStartF1Y
        val n0 = hypot(v0x, v0y)
        val n1 = hypot(v1x, v1y)
        val minMove = min(n0, n1)
        val maxMove = max(n0, n1)
        val cosSim = if (n0 > 1.5f && n1 > 1.5f) {
            (v0x * v1x + v0y * v1y) / (n0 * n1)
        } else {
            null
        }

        // Same-direction motion means scrolling even when one finger starts slightly faster.
        val sameDirection = minMove >= PINCH_MIN_BOTH_MOVE &&
            cosSim != null &&
            cosSim > PINCH_SAME_DIR_COS
        val opposing = minMove >= PINCH_MIN_BOTH_MOVE &&
            cosSim != null &&
            cosSim <= PINCH_OPPOSING_COS
        val absSpanDelta = abs(totalSpanDelta)
        val radialAnchored = minMove < PINCH_MIN_BOTH_MOVE &&
            maxMove > 0f &&
            absSpanDelta >= maxMove * PINCH_ANCHORED_RADIAL_RATIO

        if (!sameDirection) {
            if ((opposing && absSpanDelta >= PINCH_LOCK_SPAN_DELTA && absSpanDelta >= totalDist * 0.65f) ||
                (radialAnchored && absSpanDelta >= PINCH_ANCHORED_LOCK_SPAN_DELTA)
            ) {
                return TP_TWO_PINCH
            }
        }

        if (sameDirection && totalDist >= 14f) {
            return TP_TWO_SCROLL
        }
        if (totalDist >= 18f && absSpanDelta < totalDist * 0.55f) {
            return TP_TWO_SCROLL
        }
        if (totalDist >= 28f) {
            if (!sameDirection &&
                absSpanDelta >= totalDist * 0.65f &&
                (opposing || radialAnchored)
            ) {
                return TP_TWO_PINCH
            }
            return TP_TWO_SCROLL
        }
        return TP_TWO_UNDECIDED
    }

    private fun cancelPendingSingleTap(): Boolean {
        val runnable = pendingSingleTapRunnable ?: return false
        mainHandler.removeCallbacks(runnable)
        pendingSingleTapRunnable = null
        pendingSingleTapAtMs = 0L
        return true
    }

    private fun flushPendingSingleTapNow() {
        if (cancelPendingSingleTap()) {
            emitSyntheticClick(1)
        }
    }

    private fun schedulePendingSingleTap(now: Long, x: Float, y: Float) {
        cancelPendingSingleTap()
        pendingSingleTapAtMs = now
        pendingSingleTapX = x
        pendingSingleTapY = y
        val runnable = Runnable {
            pendingSingleTapRunnable = null
            pendingSingleTapAtMs = 0L
            emitSyntheticClick(1)
        }
        pendingSingleTapRunnable = runnable
        mainHandler.postDelayed(runnable, TAP_DRAG_ARM_WINDOW_MS)
    }

    private fun cancelPendingDoubleClick2() {
        val runnable = pendingDoubleClick2Runnable ?: return
        mainHandler.removeCallbacks(runnable)
        pendingDoubleClick2Runnable = null
    }

    private fun flushPendingSyntheticClickUp() {
        val runnable = pendingClickUpRunnable ?: return
        val button = pendingClickUpButton
        mainHandler.removeCallbacks(runnable)
        pendingClickUpRunnable = null
        pendingClickUpButton = 0
        if (button != 0) {
            postEvent(mapOf("kind" to "pointer_button", "button" to button, "isDown" to false))
        }
    }

    private fun emitSyntheticClick(button: Int) {
        flushPendingSyntheticClickUp()
        postEvent(mapOf("kind" to "pointer_button", "button" to button, "isDown" to true))
        val runnable = Runnable {
            pendingClickUpRunnable = null
            pendingClickUpButton = 0
            postEvent(mapOf("kind" to "pointer_button", "button" to button, "isDown" to false))
        }
        pendingClickUpButton = button
        pendingClickUpRunnable = runnable
        mainHandler.postDelayed(runnable, 24L)
    }

    private fun emitTouchpadGesture(gesture: String, delta: Int = 0) {
        postEvent(
            mapOf(
                "kind" to "touchpad_gesture",
                "gesture" to gesture,
                "delta" to delta
            )
        )
    }

    private fun triggerMultiFingerSwipe(fingers: Int, dx: Float, dy: Float, liveHold: Boolean) {
        tpMultiSwipeTriggered = true
        val horizontal = abs(dx) > abs(dy)
        if (fingers == 3 && horizontal) {
            val dir = if (dx > 0f) 1 else -1
            if (liveHold) {
                tpAppSwitchActive = true
                tpAppSwitchAccumX = 0f
                Log.d(
                    TAG,
                    "multi-swipe fingers=3 dx=${dx.roundToInt()} dy=${dy.roundToInt()} -> switch_app_start($dir)"
                )
                emitTouchpadGesture("switch_app_start", dir)
            } else {
                val gesture = if (dir > 0) "switch_app_next" else "switch_app_prev"
                Log.d(
                    TAG,
                    "multi-swipe fingers=3 dx=${dx.roundToInt()} dy=${dy.roundToInt()} -> $gesture"
                )
                emitTouchpadGesture(gesture)
            }
            return
        }
        val gesture = if (fingers == 3) {
            if (dy < 0f) "task_view" else "show_desktop"
        } else {
            if (horizontal) {
                if (dx > 0f) "desktop_right" else "desktop_left"
            } else {
                if (dy < 0f) "task_view" else "show_desktop"
            }
        }
        Log.d(
            TAG,
            "multi-swipe fingers=$fingers dx=${dx.roundToInt()} dy=${dy.roundToInt()} -> $gesture"
        )
        emitTouchpadGesture(gesture)
    }

    private fun handleCapturedTouchpadEvent(event: MotionEvent, sink: EventChannel.EventSink): Boolean {
        updateTouchpadScale(event.deviceId)
        val action = event.actionMasked
        val now = SystemClock.uptimeMillis()

        // Physical clickpad buttons always pass through directly.
        // On a buttonpad, pressing the physical switch with two fingers generates BUTTON_PRIMARY;
        // remap that to BUTTON_SECONDARY (right click) when it starts as a 2-finger click.
        if (event.buttonState != 0 ||
            action == MotionEvent.ACTION_BUTTON_PRESS ||
            action == MotionEvent.ACTION_BUTTON_RELEASE ||
            tpPhysicalRemappedPrimaryToRight
        ) {
            val rawButtons = when (action) {
                MotionEvent.ACTION_BUTTON_PRESS -> event.buttonState or event.actionButton
                MotionEvent.ACTION_BUTTON_RELEASE -> event.buttonState and event.actionButton.inv()
                else -> event.buttonState
            }
            val isPrimaryDown = (rawButtons and MotionEvent.BUTTON_PRIMARY) != 0
            if (isPrimaryDown && !tpPhysicalRemappedPrimaryToRight) {
                val twoFingersReady = event.pointerCount == 2 ||
                    (tpMaxPointers == 2 && !tpMoved && (now - tpDownTimeMs) <= TWO_FINGER_PHYSICAL_CLICK_WINDOW_MS)
                if (twoFingersReady && (lastMouseButtons and MotionEvent.BUTTON_PRIMARY) == 0) {
                    tpPhysicalRemappedPrimaryToRight = true
                    Log.d(TAG, "2f physical click remapped PRIMARY -> SECONDARY pointers=${event.pointerCount}")
                }
            }
            val effectiveButtons = if (tpPhysicalRemappedPrimaryToRight) {
                if (isPrimaryDown) {
                    (rawButtons and MotionEvent.BUTTON_PRIMARY.inv()) or MotionEvent.BUTTON_SECONDARY
                } else {
                    tpPhysicalRemappedPrimaryToRight = false
                    rawButtons
                }
            } else {
                rawButtons
            }
            if (effectiveButtons != 0) {
                tpPhysicalClickOccurred = true
                cancelPendingSingleTap()
                cancelPendingDoubleClick2()
                if (tpTapDragging && (effectiveButtons and MotionEvent.BUTTON_PRIMARY) != 0) {
                    tpTapDragging = false
                }
            }
            emitButtonDiff(effectiveButtons)
        }

        when (action) {
            MotionEvent.ACTION_DOWN -> {
                val (cx, cy) = computeCentroid(event)
                tpActive = true
                tpDownTimeMs = now
                tpMaxPointers = 1
                tpMoved = false
                tpMovedReason = ""
                tpPhysicalClickOccurred = event.buttonState != 0
                tpTwoFingerMode = TP_TWO_UNDECIDED
                tpStartSpan = 0f
                tpPrevSpan = 0f
                clearTwoFingerStart()
                tpScrollAccumX = 0f
                tpScrollAccumY = 0f
                tpPinchAccum = 0f
                tpMultiFingerCount = 0
                tpMultiDeltaX = 0f
                tpMultiDeltaY = 0f
                tpMultiSwipeTriggered = false
                tpAppSwitchActive = false
                tpAppSwitchAccumX = 0f
                tpStartCentroidX = cx
                tpStartCentroidY = cy
                tpPrevCentroidX = cx
                tpPrevCentroidY = cy
                tpPrevPointerCount = 1

                // True Windows Precision Touchpad tap-and-hold / tap-and-drag:
                // Tap 1 is deferred for TAP_DRAG_ARM_WINDOW_MS. If Tap 2 lands in time near
                // the same spot, cancel Tap 1 and hold ONE clean LEFT DOWN (no WM_LBUTTONDBLCLK).
                // On Tap 2 UP: hold/drag sends LEFT UP; quick release sends Click #1 UP + Click #2.
                val hasPendingTap = pendingSingleTapRunnable != null
                val gap = if (hasPendingTap) now - pendingSingleTapAtMs else -1L
                val tapDist = if (hasPendingTap) hypot(cx - pendingSingleTapX, cy - pendingSingleTapY) else Float.MAX_VALUE
                if (hasPendingTap &&
                    gap in 0L..TAP_DRAG_ARM_WINDOW_MS &&
                    tapDist <= DOUBLE_TAP_MAX_DIST &&
                    !tpPhysicalClickOccurred
                ) {
                    cancelPendingSingleTap()
                    cancelPendingDoubleClick2()
                    flushPendingSyntheticClickUp()
                    tpTapDragging = true
                    postEvent(mapOf("kind" to "pointer_button", "button" to 1, "isDown" to true))
                    Log.d(TAG, "tap-drag DOWN (tap1 suppressed) gap=${gap}ms dist=${tapDist.roundToInt()}")
                } else {
                    if (hasPendingTap) {
                        flushPendingSingleTapNow()
                    }
                    tpTapDragging = false
                }
            }

            MotionEvent.ACTION_POINTER_DOWN -> {
                val count = event.pointerCount
                if (count > tpMaxPointers) tpMaxPointers = count
                if (tpTapDragging) {
                    tpTapDragging = false
                    postEvent(mapOf("kind" to "pointer_button", "button" to 1, "isDown" to false))
                }
                val (cx, cy) = computeCentroid(event)
                tpPrevCentroidX = cx
                tpPrevCentroidY = cy
                if (count == 2 && tpMaxPointers == 2) {
                    tpStartCentroidX = cx
                    tpStartCentroidY = cy
                    tpTwoFingerMode = TP_TWO_UNDECIDED
                    tpStartSpan = computeSpan(event)
                    tpPrevSpan = tpStartSpan
                    initTwoFingerStart(event)
                    tpScrollAccumX = 0f
                    tpScrollAccumY = 0f
                    tpPinchAccum = 0f
                    if (now - tpDownTimeMs < 160L) {
                        tpMoved = false
                        tpMovedReason = ""
                    }
                } else if (count >= 3) {
                    if (tpTwoFingerMode == TP_TWO_PINCH) {
                        emitTouchpadGesture("pinch_zoom_end")
                    }
                    tpTwoFingerMode = TP_TWO_UNDECIDED
                    tpStartSpan = 0f
                    tpPrevSpan = 0f
                    clearTwoFingerStart()
                    if (tpMultiFingerCount < 3) {
                        tpStartCentroidX = cx
                        tpStartCentroidY = cy
                        tpMultiDeltaX = 0f
                        tpMultiDeltaY = 0f
                        if (now - tpDownTimeMs < 180L) tpMoved = false
                    }
                    tpMultiFingerCount = max(tpMultiFingerCount, min(count, 4))
                    Log.d(TAG, "pointer-down count=$count max=$tpMaxPointers")
                }
                tpPrevPointerCount = count
            }

            MotionEvent.ACTION_MOVE -> {
                if (!tpActive) return true
                val count = event.pointerCount
                if (count > tpMaxPointers) tpMaxPointers = count
                val (cx, cy) = computeCentroid(event)

                if (count != tpPrevPointerCount) {
                    tpPrevCentroidX = cx
                    tpPrevCentroidY = cy
                    tpPrevPointerCount = count
                    if (count == 2 && tpMaxPointers == 2) {
                        val span = computeSpan(event)
                        if (tpStartSpan <= 0f) {
                            tpStartSpan = span
                            initTwoFingerStart(event)
                        }
                        tpPrevSpan = span
                    } else {
                        tpPrevSpan = 0f
                    }
                    return true
                }

                val dx = cx - tpPrevCentroidX
                val dy = cy - tpPrevCentroidY
                val totalDx = cx - tpStartCentroidX
                val totalDy = cy - tpStartCentroidY
                val totalDist = hypot(totalDx, totalDy)

                val tapSlop = if (tpMaxPointers >= 2) TWO_FINGER_TAP_SLOP else TAP_SLOP
                if (totalDist > tapSlop && !tpMoved) {
                    tpMoved = true
                    tpMovedReason = "dist=${totalDist.roundToInt()}(cnt=$count,max=$tpMaxPointers)"
                }

                when (count) {
                    1 -> {
                        if (tpMaxPointers == 1 && (abs(dx) > 0.05f || abs(dy) > 0.05f)) {
                            // Subtle precision curve: pixel-accurate for tiny movements, crisp for wide swipes.
                            val speed = hypot(dx, dy)
                            val accel = when {
                                speed < 2.5f -> 0.85f
                                speed < 14f -> 1.15f
                                else -> 1.45f
                            }
                            sink.success(
                                mapOf(
                                    "kind" to "pointer_delta",
                                    "dx" to (dx * accel).toDouble(),
                                    "dy" to (dy * accel).toDouble()
                                )
                            )
                        }
                    }

                    2 -> {
                        if (tpMaxPointers == 2) {
                            val span = computeSpan(event)
                            if (tpStartSpan <= 0f) {
                                tpStartSpan = span
                                tpPrevSpan = span
                                initTwoFingerStart(event)
                            }
                            val spanDelta = span - tpPrevSpan
                            tpPrevSpan = span
                            val totalSpanDelta = span - tpStartSpan
                            if (abs(totalSpanDelta) >= TWO_FINGER_TAP_MAX_SPAN_DELTA && !tpMoved) {
                                tpMoved = true
                                tpMovedReason = "span=${abs(totalSpanDelta).roundToInt()}"
                            }

                            var justLockedPinch = false
                            if (tpTwoFingerMode == TP_TWO_UNDECIDED) {
                                val nextMode = decideTwoFingerMode(event, totalDist, totalSpanDelta)
                                if (nextMode == TP_TWO_PINCH) {
                                    tpTwoFingerMode = TP_TWO_PINCH
                                    tpPinchAccum = totalSpanDelta
                                    justLockedPinch = true
                                    Log.d(
                                        TAG,
                                        "pinch locked spanDelta=${totalSpanDelta.roundToInt()} centroidDist=${totalDist.roundToInt()}"
                                    )
                                } else if (nextMode == TP_TWO_SCROLL) {
                                    tpTwoFingerMode = TP_TWO_SCROLL
                                }
                            }

                            if (tpTwoFingerMode == TP_TWO_PINCH) {
                                if (!justLockedPinch) {
                                    tpPinchAccum += spanDelta
                                }
                                while (abs(tpPinchAccum) >= PINCH_STEP_SPAN) {
                                    val step = if (tpPinchAccum > 0f) 120 else -120
                                    tpPinchAccum -= if (tpPinchAccum > 0f) PINCH_STEP_SPAN else -PINCH_STEP_SPAN
                                    emitTouchpadGesture("pinch_zoom", step)
                                }
                            } else if (tpTwoFingerMode == TP_TWO_SCROLL) {
                                // Natural two-finger scrolling (smooth high-resolution deltas).
                                tpScrollAccumX += dx
                                tpScrollAccumY += dy
                                val wheelY = (tpScrollAccumY * 2.2f).roundToInt()
                                val wheelX = (-tpScrollAccumX * 2.0f).roundToInt()
                                if (abs(wheelY) >= 8 || abs(wheelX) >= 8) {
                                    if (!tpMoved) {
                                        tpMoved = true
                                        tpMovedReason = "scroll(${wheelX},${wheelY})"
                                    }
                                    sink.success(
                                        mapOf(
                                            "kind" to "pointer_wheel",
                                            "dx" to if (abs(wheelX) >= 8) wheelX else 0,
                                            "dy" to if (abs(wheelY) >= 8) wheelY else 0
                                        )
                                    )
                                    if (abs(wheelY) >= 8) tpScrollAccumY = 0f
                                    if (abs(wheelX) >= 8) tpScrollAccumX = 0f
                                }
                            }
                        }
                    }

                    3, 4 -> {
                        tpMultiFingerCount = max(tpMultiFingerCount, count)
                        tpMultiDeltaX += dx
                        tpMultiDeltaY += dy
                        val multiDist = hypot(tpMultiDeltaX, tpMultiDeltaY)
                        if (multiDist > 18f) {
                            tpMoved = true
                        }
                        if (!tpMultiSwipeTriggered && multiDist >= MULTI_SWIPE_LIVE_DIST) {
                            triggerMultiFingerSwipe(
                                tpMultiFingerCount,
                                tpMultiDeltaX,
                                tpMultiDeltaY,
                                liveHold = true
                            )
                        } else if (tpAppSwitchActive) {
                            tpAppSwitchAccumX += dx
                            while (tpAppSwitchAccumX >= APP_SWITCH_STEP_X) {
                                tpAppSwitchAccumX -= APP_SWITCH_STEP_X
                                emitTouchpadGesture("switch_app_step", 1)
                            }
                            while (tpAppSwitchAccumX <= -APP_SWITCH_STEP_X) {
                                tpAppSwitchAccumX += APP_SWITCH_STEP_X
                                emitTouchpadGesture("switch_app_step", -1)
                            }
                        }
                    }
                }

                tpPrevCentroidX = cx
                tpPrevCentroidY = cy
            }

            MotionEvent.ACTION_POINTER_UP -> {
                val remaining = event.pointerCount - 1
                if (tpTwoFingerMode == TP_TWO_PINCH && remaining < 2) {
                    emitTouchpadGesture("pinch_zoom_end")
                    tpTwoFingerMode = TP_TWO_UNDECIDED
                }
                if (!tpMultiSwipeTriggered &&
                    tpMultiFingerCount in 3..4 &&
                    remaining < 3 &&
                    hypot(tpMultiDeltaX, tpMultiDeltaY) >= MULTI_SWIPE_LIFT_DIST
                ) {
                    triggerMultiFingerSwipe(
                        tpMultiFingerCount,
                        tpMultiDeltaX,
                        tpMultiDeltaY,
                        liveHold = true
                    )
                }
                val (cx, cy) = computeCentroid(event, excludeIndex = event.actionIndex)
                if (tpMaxPointers == 2 && remaining == 1) {
                    // Re-anchor tap origin to the remaining finger so any micro-event before ACTION_UP
                    // does not compare the single finger against the old 2-finger midpoint (~half-span jump).
                    tpStartCentroidX = cx
                    tpStartCentroidY = cy
                }
                tpPrevCentroidX = cx
                tpPrevCentroidY = cy
                tpPrevPointerCount = remaining
                tpPrevSpan = 0f
                clearTwoFingerStart()
            }

            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                val elapsed = now - tpDownTimeMs
                if (tpTwoFingerMode == TP_TWO_PINCH) {
                    emitTouchpadGesture("pinch_zoom_end")
                }
                if (tpAppSwitchActive) {
                    tpAppSwitchActive = false
                    tpAppSwitchAccumX = 0f
                    emitTouchpadGesture("switch_app_end")
                }
                if (action == MotionEvent.ACTION_CANCEL && tpMaxPointers >= 2) {
                    Log.d(
                        TAG,
                        "ACTION_CANCEL max=$tpMaxPointers multiDx=${tpMultiDeltaX.roundToInt()} multiDy=${tpMultiDeltaY.roundToInt()}"
                    )
                }
                if (tpTapDragging) {
                    tpTapDragging = false
                    postEvent(mapOf("kind" to "pointer_button", "button" to 1, "isDown" to false))
                    if (action == MotionEvent.ACTION_UP && !tpMoved && elapsed <= 220L) {
                        // Quick release on 2nd tap -> real Windows double-click (Click #1 just finished, emit Click #2).
                        cancelPendingDoubleClick2()
                        val click2 = Runnable {
                            pendingDoubleClick2Runnable = null
                            emitSyntheticClick(1)
                        }
                        pendingDoubleClick2Runnable = click2
                        mainHandler.postDelayed(click2, 20L)
                        Log.d(TAG, "double-click emitted elapsed=${elapsed}ms")
                    } else {
                        Log.d(TAG, "tap-drag UP elapsed=${elapsed}ms moved=$tpMoved")
                    }
                } else if (action == MotionEvent.ACTION_UP &&
                    !tpMultiSwipeTriggered &&
                    tpMultiFingerCount in 3..4 &&
                    hypot(tpMultiDeltaX, tpMultiDeltaY) >= MULTI_SWIPE_LIFT_DIST
                ) {
                    triggerMultiFingerSwipe(
                        tpMultiFingerCount,
                        tpMultiDeltaX,
                        tpMultiDeltaY,
                        liveHold = false
                    )
                } else if (action == MotionEvent.ACTION_UP &&
                    !tpMoved &&
                    !tpPhysicalClickOccurred &&
                    !tpMultiSwipeTriggered
                ) {
                    when (tpMaxPointers) {
                        1 -> if (elapsed <= 260L) {
                            schedulePendingSingleTap(now, tpPrevCentroidX, tpPrevCentroidY)
                        }
                        2 -> if (elapsed <= TWO_FINGER_TAP_MAX_MS) {
                            cancelPendingSingleTap()
                            emitSyntheticClick(3)
                            Log.d(TAG, "2f-tap RIGHT_CLICK elapsed=${elapsed}ms")
                        } else {
                            Log.d(TAG, "2f-tap dropped: timeout elapsed=${elapsed}ms")
                        }
                        3 -> if (elapsed <= 320L) {
                            cancelPendingSingleTap()
                            emitSyntheticClick(2)
                        }
                    }
                } else if (tpMaxPointers == 2 && tpTwoFingerMode != TP_TWO_PINCH && !tpMovedReason.startsWith("scroll")) {
                    Log.d(
                        TAG,
                        "2f-up untriggered action=$action mode=$tpTwoFingerMode elapsed=${elapsed}ms moved=$tpMoved($tpMovedReason) phys=$tpPhysicalClickOccurred"
                    )
                } else if (tpMaxPointers >= 3 && !tpMultiSwipeTriggered) {
                    Log.d(
                        TAG,
                        "multi-up untriggered max=$tpMaxPointers elapsed=${elapsed}ms dx=${tpMultiDeltaX.roundToInt()} dy=${tpMultiDeltaY.roundToInt()}"
                    )
                }
                tpActive = false
                tpTwoFingerMode = TP_TWO_UNDECIDED
                tpStartSpan = 0f
                tpPrevSpan = 0f
                clearTwoFingerStart()
                tpMultiFingerCount = 0
                tpMultiDeltaX = 0f
                tpMultiDeltaY = 0f
                tpMultiSwipeTriggered = false
                tpAppSwitchActive = false
                tpAppSwitchAccumX = 0f
                tpPrevPointerCount = 0
            }
        }
        return true
    }

    fun releaseCapturedMouseButtons() {
        cancelPendingSingleTap()
        cancelPendingDoubleClick2()
        flushPendingSyntheticClickUp()
        if (tpTwoFingerMode == TP_TWO_PINCH) {
            emitTouchpadGesture("pinch_zoom_end")
        }
        if (tpAppSwitchActive) {
            tpAppSwitchActive = false
            tpAppSwitchAccumX = 0f
            emitTouchpadGesture("switch_app_end")
        }
        if (tpTapDragging) {
            tpTapDragging = false
            postEvent(mapOf("kind" to "pointer_button", "button" to 1, "isDown" to false))
        }
        tpActive = false
        tpPhysicalRemappedPrimaryToRight = false
        tpMovedReason = ""
        tpTwoFingerMode = TP_TWO_UNDECIDED
        tpStartSpan = 0f
        tpPrevSpan = 0f
        clearTwoFingerStart()
        tpMultiFingerCount = 0
        tpMultiDeltaX = 0f
        tpMultiDeltaY = 0f
        tpMultiSwipeTriggered = false
        tpAppSwitchActive = false
        tpAppSwitchAccumX = 0f
        tpCachedDeviceId = -1
        lastLoggedCaptureDeviceId = -1
        lastLoggedCaptureSource = 0
        emitButtonDiff(0)
    }

    private fun emitButtonDiff(newState: Int) {
        val sink = eventSink ?: return
        val diff = newState xor lastMouseButtons
        if (diff == 0) return

        fun checkBtn(androidMask: Int, osmButton: Int) {
            if ((diff and androidMask) != 0) {
                val isDown = (newState and androidMask) != 0
                sink.success(
                    mapOf(
                        "kind" to "pointer_button",
                        "button" to osmButton,
                        "isDown" to isDown
                    )
                )
            }
        }

        // InputMouseButton ids: 1 left, 2 middle, 3 right.
        checkBtn(MotionEvent.BUTTON_PRIMARY, 1)
        checkBtn(MotionEvent.BUTTON_SECONDARY, 3)
        checkBtn(MotionEvent.BUTTON_TERTIARY, 2)
        checkBtn(MotionEvent.BUTTON_BACK, 4)
        checkBtn(MotionEvent.BUTTON_FORWARD, 5)
        lastMouseButtons = newState
    }

    fun handleGamepadKeyEvent(event: KeyEvent): Boolean {
        val source = event.source
        val isGamepad = (source and InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
        val isJoystick = (source and InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK
        val isStandaloneDpad = (source and InputDevice.SOURCE_DPAD) == InputDevice.SOURCE_DPAD &&
            (source and InputDevice.SOURCE_KEYBOARD) != InputDevice.SOURCE_KEYBOARD
        if (!isGamepad && !isJoystick && !isStandaloneDpad) {
            return false
        }
        val bit = when (event.keyCode) {
            KeyEvent.KEYCODE_DPAD_UP -> 0x0001
            KeyEvent.KEYCODE_DPAD_DOWN -> 0x0002
            KeyEvent.KEYCODE_DPAD_LEFT -> 0x0004
            KeyEvent.KEYCODE_DPAD_RIGHT -> 0x0008
            KeyEvent.KEYCODE_BUTTON_START -> 0x0010
            KeyEvent.KEYCODE_BUTTON_SELECT -> 0x0020
            KeyEvent.KEYCODE_BUTTON_THUMBL -> 0x0040
            KeyEvent.KEYCODE_BUTTON_THUMBR -> 0x0080
            KeyEvent.KEYCODE_BUTTON_L1 -> 0x0100
            KeyEvent.KEYCODE_BUTTON_R1 -> 0x0200
            KeyEvent.KEYCODE_BUTTON_A -> 0x1000
            KeyEvent.KEYCODE_BUTTON_B -> 0x2000
            KeyEvent.KEYCODE_BUTTON_X -> 0x4000
            KeyEvent.KEYCODE_BUTTON_Y -> 0x8000
            else -> return false
        }
        if (event.repeatCount > 0) return true

        gamepadButtonsMask = if (event.action == KeyEvent.ACTION_DOWN) {
            gamepadButtonsMask or bit
        } else {
            gamepadButtonsMask and bit.inv()
        }
        emitGamepadState(event.deviceId)
        return true
    }

    fun handleGamepadMotionEvent(event: MotionEvent): Boolean {
        if ((event.source and InputDevice.SOURCE_JOYSTICK) != InputDevice.SOURCE_JOYSTICK ||
            event.action != MotionEvent.ACTION_MOVE) {
            return false
        }
        fun normStick(v: Float): Int {
            val clean = if (abs(v) < 0.08f) 0f else v.coerceIn(-1f, 1f)
            return (clean * 32767f).roundToInt()
        }

        lastLx = normStick(event.getAxisValue(MotionEvent.AXIS_X))
        lastLy = normStick(event.getAxisValue(MotionEvent.AXIS_Y))
        lastRx = normStick(event.getAxisValue(MotionEvent.AXIS_Z))
        lastRy = normStick(event.getAxisValue(MotionEvent.AXIS_RZ))
        lastLt = (event.getAxisValue(MotionEvent.AXIS_LTRIGGER).coerceIn(0f, 1f) * 255f).roundToInt()
        lastRt = (event.getAxisValue(MotionEvent.AXIS_RTRIGGER).coerceIn(0f, 1f) * 255f).roundToInt()

        val hatX = event.getAxisValue(MotionEvent.AXIS_HAT_X)
        val hatY = event.getAxisValue(MotionEvent.AXIS_HAT_Y)
        gamepadButtonsMask = gamepadButtonsMask and 0x000F.inv()
        if (hatY < -0.5f) gamepadButtonsMask = gamepadButtonsMask or 0x0001
        if (hatY > 0.5f) gamepadButtonsMask = gamepadButtonsMask or 0x0002
        if (hatX < -0.5f) gamepadButtonsMask = gamepadButtonsMask or 0x0004
        if (hatX > 0.5f) gamepadButtonsMask = gamepadButtonsMask or 0x0008

        emitGamepadState(event.deviceId)
        return true
    }

    private fun emitGamepadState(deviceId: Int) {
        if (deviceId != gamepadDeviceId) {
            setGamepadRumble(0, 0)
            gamepadDeviceId = deviceId
        }
        eventSink?.success(
            mapOf(
                "kind" to "gamepad",
                "controllerIndex" to 0,
                "connected" to 1,
                "buttonsMask" to gamepadButtonsMask,
                "leftTrigger" to lastLt,
                "rightTrigger" to lastRt,
                "leftThumbX" to lastLx,
                "leftThumbY" to lastLy,
                "rightThumbX" to lastRx,
                "rightThumbY" to lastRy
            )
        )
    }

    @Suppress("DEPRECATION")
    fun setGamepadRumble(left: Int, right: Int) {
        val device = InputDevice.getDevice(gamepadDeviceId) ?: return
        val strength = maxOf(left, right)
        // Host refreshes sustained effects, and a lost stop packet expires locally.
        fun effect(vibrator: Vibrator, level: Int) = VibrationEffect.createOneShot(
            600,
            if (vibrator.hasAmplitudeControl()) level else VibrationEffect.DEFAULT_AMPLITUDE,
        )
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            val manager = device.vibratorManager
            val ids = manager.vibratorIds
            if (ids.isEmpty()) return
            if (strength == 0) {
                manager.cancel()
            } else if (ids.size == 1) {
                manager.vibrate(CombinedVibration.createParallel(effect(manager.getVibrator(ids[0]), strength)))
            } else {
                val vibration = CombinedVibration.startParallel()
                if (left > 0) vibration.addVibrator(ids[0], effect(manager.getVibrator(ids[0]), left))
                if (right > 0) vibration.addVibrator(ids[1], effect(manager.getVibrator(ids[1]), right))
                manager.vibrate(vibration.combine())
            }
        } else {
            val vibrator = device.vibrator
            if (!vibrator.hasVibrator()) return
            if (strength == 0) vibrator.cancel() else vibrator.vibrate(effect(vibrator, strength))
        }
    }
}
