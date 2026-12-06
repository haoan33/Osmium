package com.osmium.osmium_mobile

import android.os.Build
import android.os.CombinedVibration
import android.os.Handler
import android.os.Looper
import android.os.VibrationEffect
import android.os.Vibrator
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import io.flutter.plugin.common.EventChannel
import kotlin.math.abs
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

    fun releaseCapturedMouseButtons() {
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
