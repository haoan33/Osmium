package com.osmium.osmium_mobile

import android.accessibilityservice.AccessibilityService
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.os.SystemClock
import android.provider.Settings
import android.view.InputDevice
import android.view.KeyCharacterMap
import android.view.KeyEvent
import android.view.accessibility.AccessibilityEvent
import java.util.concurrent.atomic.AtomicBoolean

/**
 * Coordinates between MainActivity, Flutter's InputCaptureBridge, and
 * [OsmiumKeyboardAccessibilityService] so external physical keyboard shortcuts
 * are intercepted ONLY while the remote streaming surface is in the foreground
 * with no overlay panels, chat sheets, or IME active.
 */
object ExternalKeyboardBridge {
    private val serviceConnected = AtomicBoolean(false)
    private val activityForegroundFocused = AtomicBoolean(false)
    private val sessionInterceptActive = AtomicBoolean(false)

    private val lock = Any()
    private var inputBridge: InputCaptureBridge? = null
    private val heldKeys = HashSet<Int>()
    // Tracks recently intercepted (keyCode -> elapsedRealtimeMs) so MainActivity.dispatchKeyEvent
    // drops any ROM-leaked duplicate before it reaches Flutter's HardwareKeyboard.
    private val recentIntercepted = HashMap<Int, Long>()

    fun attachInputBridge(bridge: InputCaptureBridge?) {
        synchronized(lock) {
            inputBridge = bridge
        }
    }

    fun isServiceConnected(): Boolean = serviceConnected.get()

    fun isServiceEnabled(context: Context): Boolean {
        if (serviceConnected.get()) return true
        return try {
            val enabled = Settings.Secure.getString(
                context.contentResolver,
                Settings.Secure.ENABLED_ACCESSIBILITY_SERVICES
            ) ?: return false
            val target = ComponentName(context, OsmiumKeyboardAccessibilityService::class.java)
            val full = target.flattenToString()
            val short = target.flattenToShortString()
            enabled.split(':').any { entry ->
                entry.equals(full, ignoreCase = true) || entry.equals(short, ignoreCase = true)
            }
        } catch (_: Exception) {
            false
        }
    }

    fun setActivityForegroundFocused(focused: Boolean) {
        val prev = activityForegroundFocused.getAndSet(focused)
        if (prev && !focused) {
            releaseAllHeldKeys()
        }
    }

    fun setSessionInterceptActive(active: Boolean) {
        val prev = sessionInterceptActive.getAndSet(active)
        if (prev && !active) {
            releaseAllHeldKeys()
        }
    }

    internal fun onServiceConnected() {
        serviceConnected.set(true)
        val bridge = synchronized(lock) { inputBridge }
        bridge?.emitAccessibilityServiceState(true)
    }

    internal fun onServiceDisconnected() {
        serviceConnected.set(false)
        releaseAllHeldKeys()
        val bridge = synchronized(lock) { inputBridge }
        bridge?.emitAccessibilityServiceState(false)
    }

    internal fun onForegroundPackageChanged(ownPackage: String, activePackage: String?) {
        if (!activePackage.isNullOrEmpty() && activePackage != ownPackage) {
            // Another app or system UI took focus; release held remote keys immediately.
            releaseAllHeldKeys()
        }
    }

    fun shouldInterceptNow(): Boolean {
        return serviceConnected.get() &&
            activityForegroundFocused.get() &&
            sessionInterceptActive.get()
    }

    /**
     * Prevents any event already handled by [OsmiumKeyboardAccessibilityService]
     * from leaking into Flutter's HardwareKeyboard on customized Android ROMs.
     */
    fun wasRecentlyIntercepted(event: KeyEvent): Boolean {
        if (event.action != KeyEvent.ACTION_DOWN && event.action != KeyEvent.ACTION_UP) {
            return false
        }
        val key = dedupKey(event.keyCode, event.action)
        val now = SystemClock.elapsedRealtime()
        synchronized(lock) {
            val ts = recentIntercepted[key] ?: return false
            if (now - ts <= 120L) {
                return true
            }
            recentIntercepted.remove(key)
            return false
        }
    }

    private fun dedupKey(keyCode: Int, action: Int): Int = (keyCode shl 2) or (action and 0x3)

    private fun recordIntercepted(keyCode: Int, action: Int) {
        val now = SystemClock.elapsedRealtime()
        synchronized(lock) {
            if (recentIntercepted.size > 64) {
                recentIntercepted.entries.removeIf { now - it.value > 250L }
            }
            recentIntercepted[dedupKey(keyCode, action)] = now
        }
    }

    internal fun handleAccessibilityKeyEvent(event: KeyEvent): Boolean {
        val action = event.action
        if (action != KeyEvent.ACTION_DOWN && action != KeyEvent.ACTION_UP) {
            return false
        }

        val isDown = action == KeyEvent.ACTION_DOWN
        val keyCode = event.keyCode
        val scanCode = event.scanCode

        // Only handle external physical alphabetic keyboards (USB/Bluetooth/Pogo-pin docks).
        // Virtual/soft keyboards, system navigation back, volume/power buttons, and gamepads
        // are never intercepted here.
        if (!isExternalPhysicalKeyboardEvent(event)) {
            return false
        }

        if (!isForwardablePcKey(keyCode, scanCode)) {
            return false
        }

        val bridge = synchronized(lock) { inputBridge }
        if (!shouldInterceptNow() || bridge == null) {
            // If interception just turned off while a key was held, send its release cleanly
            // without swallowing the key event for Android.
            if (!isDown) {
                val wasHeld = synchronized(lock) { heldKeys.remove(keyCode) }
                if (wasHeld && bridge != null) {
                    bridge.emitAccessibilityKey(keyCode, scanCode, isDown = false, isRepeat = false)
                }
            }
            return false
        }

        val emitted = bridge.emitAccessibilityKey(
            keyCode = keyCode,
            scanCode = scanCode,
            isDown = isDown,
            isRepeat = isDown && event.repeatCount > 0
        )
        if (!emitted) {
            return false
        }

        synchronized(lock) {
            if (isDown) {
                heldKeys.add(keyCode)
            } else {
                heldKeys.remove(keyCode)
            }
        }
        recordIntercepted(keyCode, action)
        return true
    }

    fun releaseAllHeldKeys() {
        val hadHeld: Boolean
        val bridge: InputCaptureBridge?
        synchronized(lock) {
            hadHeld = heldKeys.isNotEmpty()
            heldKeys.clear()
            bridge = inputBridge
        }
        if (hadHeld) {
            bridge?.emitAccessibilityReleaseAll()
        }
    }

    private fun isExternalPhysicalKeyboardEvent(event: KeyEvent): Boolean {
        val deviceId = event.deviceId
        if (deviceId == KeyCharacterMap.VIRTUAL_KEYBOARD) return false
        val device = InputDevice.getDevice(deviceId) ?: return false
        if (device.isVirtual) return false
        if (device.keyboardType != InputDevice.KEYBOARD_TYPE_ALPHABETIC) return false
        val src = event.source
        if ((src and InputDevice.SOURCE_KEYBOARD) != InputDevice.SOURCE_KEYBOARD) return false
        return true
    }

    private fun isForwardablePcKey(keyCode: Int, scanCode: Int): Boolean {
        // Never intercept Android hardware volume/power/brightness/media/camera keys.
        return when (keyCode) {
            KeyEvent.KEYCODE_VOLUME_UP,
            KeyEvent.KEYCODE_VOLUME_DOWN,
            KeyEvent.KEYCODE_VOLUME_MUTE,
            KeyEvent.KEYCODE_POWER,
            KeyEvent.KEYCODE_SLEEP,
            KeyEvent.KEYCODE_WAKEUP,
            KeyEvent.KEYCODE_BRIGHTNESS_UP,
            KeyEvent.KEYCODE_BRIGHTNESS_DOWN,
            KeyEvent.KEYCODE_CAMERA,
            KeyEvent.KEYCODE_HEADSETHOOK -> false

            // Physical Esc key (some Android keymaps emit KEYCODE_BACK with Linux KEY_ESC scanCode=1).
            KeyEvent.KEYCODE_ESCAPE -> true
            KeyEvent.KEYCODE_BACK -> scanCode == 1

            // Modifiers & system shortcut keys (Win/Meta, Alt, Ctrl, Shift, Tab, Menu).
            KeyEvent.KEYCODE_META_LEFT,
            KeyEvent.KEYCODE_META_RIGHT,
            KeyEvent.KEYCODE_ALT_LEFT,
            KeyEvent.KEYCODE_ALT_RIGHT,
            KeyEvent.KEYCODE_CTRL_LEFT,
            KeyEvent.KEYCODE_CTRL_RIGHT,
            KeyEvent.KEYCODE_SHIFT_LEFT,
            KeyEvent.KEYCODE_SHIFT_RIGHT,
            KeyEvent.KEYCODE_TAB,
            KeyEvent.KEYCODE_SPACE,
            KeyEvent.KEYCODE_ENTER,
            KeyEvent.KEYCODE_DEL,
            KeyEvent.KEYCODE_FORWARD_DEL,
            KeyEvent.KEYCODE_INSERT,
            KeyEvent.KEYCODE_MOVE_HOME,
            KeyEvent.KEYCODE_MOVE_END,
            KeyEvent.KEYCODE_PAGE_UP,
            KeyEvent.KEYCODE_PAGE_DOWN,
            KeyEvent.KEYCODE_SYSRQ,
            KeyEvent.KEYCODE_CAPS_LOCK,
            KeyEvent.KEYCODE_SCROLL_LOCK,
            KeyEvent.KEYCODE_NUM_LOCK,
            KeyEvent.KEYCODE_BREAK,
            KeyEvent.KEYCODE_MENU,
            KeyEvent.KEYCODE_DPAD_UP,
            KeyEvent.KEYCODE_DPAD_DOWN,
            KeyEvent.KEYCODE_DPAD_LEFT,
            KeyEvent.KEYCODE_DPAD_RIGHT -> true

            // Function keys F1-F12.
            in KeyEvent.KEYCODE_F1..KeyEvent.KEYCODE_F12 -> true

            // Alphanumeric & punctuation.
            in KeyEvent.KEYCODE_0..KeyEvent.KEYCODE_9,
            in KeyEvent.KEYCODE_A..KeyEvent.KEYCODE_Z,
            KeyEvent.KEYCODE_GRAVE,
            KeyEvent.KEYCODE_MINUS,
            KeyEvent.KEYCODE_EQUALS,
            KeyEvent.KEYCODE_LEFT_BRACKET,
            KeyEvent.KEYCODE_RIGHT_BRACKET,
            KeyEvent.KEYCODE_BACKSLASH,
            KeyEvent.KEYCODE_SEMICOLON,
            KeyEvent.KEYCODE_APOSTROPHE,
            KeyEvent.KEYCODE_COMMA,
            KeyEvent.KEYCODE_PERIOD,
            KeyEvent.KEYCODE_SLASH -> true

            // Numpad keys.
            in KeyEvent.KEYCODE_NUMPAD_0..KeyEvent.KEYCODE_NUMPAD_9,
            KeyEvent.KEYCODE_NUMPAD_DOT,
            KeyEvent.KEYCODE_NUMPAD_DIVIDE,
            KeyEvent.KEYCODE_NUMPAD_MULTIPLY,
            KeyEvent.KEYCODE_NUMPAD_SUBTRACT,
            KeyEvent.KEYCODE_NUMPAD_ADD,
            KeyEvent.KEYCODE_NUMPAD_ENTER -> true

            else -> false
        }
    }
}

class OsmiumKeyboardAccessibilityService : AccessibilityService() {
    override fun onServiceConnected() {
        super.onServiceConnected()
        ExternalKeyboardBridge.onServiceConnected()
    }

    override fun onAccessibilityEvent(event: AccessibilityEvent?) {
        if (event == null) return
        if (event.eventType == AccessibilityEvent.TYPE_WINDOW_STATE_CHANGED) {
            ExternalKeyboardBridge.onForegroundPackageChanged(
                ownPackage = packageName,
                activePackage = event.packageName?.toString()
            )
        }
    }

    override fun onKeyEvent(event: KeyEvent): Boolean {
        return ExternalKeyboardBridge.handleAccessibilityKeyEvent(event)
    }

    override fun onInterrupt() {
        ExternalKeyboardBridge.releaseAllHeldKeys()
    }

    override fun onUnbind(intent: Intent?): Boolean {
        ExternalKeyboardBridge.onServiceDisconnected()
        return super.onUnbind(intent)
    }

    override fun onDestroy() {
        ExternalKeyboardBridge.onServiceDisconnected()
        super.onDestroy()
    }
}
