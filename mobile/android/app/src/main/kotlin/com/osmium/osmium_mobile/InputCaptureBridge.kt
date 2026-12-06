package com.osmium.osmium_mobile

import android.os.Build
import android.os.CombinedVibration
import android.os.Handler
import android.os.Looper
import android.os.VibrationEffect
import android.os.Vibrator
import android.os.SystemClock
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import io.flutter.plugin.common.EventChannel
import kotlin.math.abs
import kotlin.math.hypot
import kotlin.math.max
import kotlin.math.roundToInt

class InputCaptureBridge : EventChannel.StreamHandler {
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
    private var tpPhysicalClickOccurred = false
    private var tpDoubleTapCandidate = false
    private var tpTapDragging = false
    private var tpLastSingleTapUpMs = 0L
    private var tpStartCentroidX = 0f
    private var tpStartCentroidY = 0f
    private var tpPrevCentroidX = 0f
    private var tpPrevCentroidY = 0f
    private var tpPrevPointerCount = 0
    private var tpPrevSpan = 0f
    private var tpScrollAccumX = 0f
    private var tpScrollAccumY = 0f
    private var tpPinchAccum = 0f
    private var tpMultiSwipeTriggered = false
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

    fun handleCapturedPointerEvent(event: MotionEvent): Boolean {
        val sink = eventSink ?: return false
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
        val rx = dev?.getMotionRange(MotionEvent.AXIS_X)
        val ry = dev?.getMotionRange(MotionEvent.AXIS_Y)
        // Prefer physical resolution (units/mm -> ~12 logical px per mm); fall back to range normalization.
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

    private fun emitSyntheticClick(button: Int) {
        postEvent(mapOf("kind" to "pointer_button", "button" to button, "isDown" to true))
        mainHandler.postDelayed({
            postEvent(mapOf("kind" to "pointer_button", "button" to button, "isDown" to false))
        }, 32L)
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

    private fun handleCapturedTouchpadEvent(event: MotionEvent, sink: EventChannel.EventSink): Boolean {
        updateTouchpadScale(event.deviceId)
        val action = event.actionMasked
        val now = SystemClock.uptimeMillis()

        // Physical clickpad buttons always pass through directly.
        if (event.buttonState != 0 || action == MotionEvent.ACTION_BUTTON_PRESS || action == MotionEvent.ACTION_BUTTON_RELEASE) {
            val effectiveButtons = when (action) {
                MotionEvent.ACTION_BUTTON_PRESS -> event.buttonState or event.actionButton
                MotionEvent.ACTION_BUTTON_RELEASE -> event.buttonState and event.actionButton.inv()
                else -> event.buttonState
            }
            if (effectiveButtons != 0) {
                tpPhysicalClickOccurred = true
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
                tpPhysicalClickOccurred = event.buttonState != 0
                tpMultiSwipeTriggered = false
                tpScrollAccumX = 0f
                tpScrollAccumY = 0f
                tpPinchAccum = 0f
                tpPrevSpan = 0f
                tpStartCentroidX = cx
                tpStartCentroidY = cy
                tpPrevCentroidX = cx
                tpPrevCentroidY = cy
                tpPrevPointerCount = 1
                // Second touch landing quickly after a single tap enables Windows tap-and-drag.
                tpDoubleTapCandidate = (now - tpLastSingleTapUpMs) in 1L..270L && !tpPhysicalClickOccurred
                tpTapDragging = false
            }

            MotionEvent.ACTION_POINTER_DOWN -> {
                val count = event.pointerCount
                if (count > tpMaxPointers) tpMaxPointers = count
                if (tpTapDragging) {
                    tpTapDragging = false
                    postEvent(mapOf("kind" to "pointer_button", "button" to 1, "isDown" to false))
                }
                tpDoubleTapCandidate = false
                val (cx, cy) = computeCentroid(event)
                tpStartCentroidX = cx
                tpStartCentroidY = cy
                tpPrevCentroidX = cx
                tpPrevCentroidY = cy
                tpPrevPointerCount = count
                tpPrevSpan = if (count == 2) computeSpan(event) else 0f
                tpScrollAccumX = 0f
                tpScrollAccumY = 0f
                tpPinchAccum = 0f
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
                    tpPrevSpan = if (count == 2) computeSpan(event) else 0f
                    return true
                }

                val dx = cx - tpPrevCentroidX
                val dy = cy - tpPrevCentroidY
                val totalDx = cx - tpStartCentroidX
                val totalDy = cy - tpStartCentroidY
                val totalDist = hypot(totalDx, totalDy)

                if (totalDist > 16f) {
                    tpMoved = true
                }

                when (count) {
                    1 -> {
                        // Windows classic double-tap-and-drag: hold left button once movement starts on 2nd tap.
                        if (tpDoubleTapCandidate && !tpTapDragging && totalDist > 14f) {
                            tpTapDragging = true
                            tpDoubleTapCandidate = false
                            postEvent(mapOf("kind" to "pointer_button", "button" to 1, "isDown" to true))
                        }
                        if (abs(dx) > 0.05f || abs(dy) > 0.05f) {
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
                        val span = computeSpan(event)
                        val spanDelta = if (tpPrevSpan > 0f) span - tpPrevSpan else 0f
                        tpPrevSpan = span

                        // Detect pinch-to-zoom vs two-finger scroll.
                        val centroidDelta = hypot(dx, dy)
                        if (abs(spanDelta) > 2.2f && abs(spanDelta) > centroidDelta * 1.15f) {
                            tpPinchAccum += spanDelta
                            if (abs(tpPinchAccum) >= 24f) {
                                val step = if (tpPinchAccum > 0f) 120 else -120
                                tpPinchAccum = 0f
                                emitTouchpadGesture("pinch_zoom", step)
                            }
                        } else if (tpMoved) {
                            // Natural two-finger scrolling (smooth high-resolution deltas).
                            tpScrollAccumX += dx
                            tpScrollAccumY += dy
                            val wheelY = (tpScrollAccumY * 2.2f).roundToInt()
                            val wheelX = (-tpScrollAccumX * 2.0f).roundToInt()
                            if (abs(wheelY) >= 8 || abs(wheelX) >= 8) {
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

                    3, 4 -> {
                        if (!tpMultiSwipeTriggered && totalDist >= 95f) {
                            tpMultiSwipeTriggered = true
                            val horizontal = abs(totalDx) > abs(totalDy)
                            if (count == 3) {
                                when {
                                    !horizontal && totalDy < 0f -> emitTouchpadGesture("task_view")
                                    !horizontal && totalDy > 0f -> emitTouchpadGesture("show_desktop")
                                    horizontal && totalDx > 0f -> emitTouchpadGesture("switch_app_next")
                                    horizontal && totalDx < 0f -> emitTouchpadGesture("switch_app_prev")
                                }
                            } else {
                                if (horizontal) {
                                    emitTouchpadGesture(if (totalDx > 0f) "desktop_right" else "desktop_left")
                                } else {
                                    emitTouchpadGesture(if (totalDy < 0f) "task_view" else "show_desktop")
                                }
                            }
                        }
                    }
                }

                tpPrevCentroidX = cx
                tpPrevCentroidY = cy
            }

            MotionEvent.ACTION_POINTER_UP -> {
                val remaining = event.pointerCount - 1
                val (cx, cy) = computeCentroid(event, excludeIndex = event.actionIndex)
                tpPrevCentroidX = cx
                tpPrevCentroidY = cy
                tpPrevPointerCount = remaining
                tpPrevSpan = 0f
            }

            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                val elapsed = now - tpDownTimeMs
                if (tpTapDragging) {
                    tpTapDragging = false
                    postEvent(mapOf("kind" to "pointer_button", "button" to 1, "isDown" to false))
                } else if (action == MotionEvent.ACTION_UP && !tpMoved && !tpPhysicalClickOccurred && !tpMultiSwipeTriggered) {
                    when (tpMaxPointers) {
                        1 -> if (elapsed <= 230L) {
                            emitSyntheticClick(1)
                            tpLastSingleTapUpMs = if (tpDoubleTapCandidate) 0L else now
                        }
                        2 -> if (elapsed <= 280L) {
                            emitSyntheticClick(3)
                            tpLastSingleTapUpMs = 0L
                        }
                        3 -> if (elapsed <= 300L) {
                            emitSyntheticClick(2)
                            tpLastSingleTapUpMs = 0L
                        }
                    }
                }
                tpActive = false
                tpDoubleTapCandidate = false
                tpMultiSwipeTriggered = false
                tpPrevPointerCount = 0
                tpPrevSpan = 0f
            }
        }
        return true
    }

    fun releaseCapturedMouseButtons() {
        if (tpTapDragging) {
            tpTapDragging = false
            postEvent(mapOf("kind" to "pointer_button", "button" to 1, "isDown" to false))
        }
        tpActive = false
        tpDoubleTapCandidate = false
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
