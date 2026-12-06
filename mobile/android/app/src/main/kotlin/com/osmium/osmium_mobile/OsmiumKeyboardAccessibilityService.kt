package com.osmium.osmium_mobile

import android.accessibilityservice.AccessibilityService
import android.accessibilityservice.AccessibilityServiceInfo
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
 * (Win/Meta, Alt+Tab, Ctrl+Space, Esc, F1-F12, etc.) are intercepted ONLY while
 * the remote streaming surface is active in the foreground with no panel/chat/IME
 * overlay blocking it.
 */
object ExternalKeyboardBridge {
    private val serviceConnected = AtomicBoolean(false)
    private val activityResumed = AtomicBoolean(false)
    private val otherAppInForeground = AtomicBoolean(false)
    private val sessionInterceptActive = AtomicBoolean(false)

    private val lock = Any()
    private var inputBridge: InputCaptureBridge? = null
    private val heldKeys = HashSet<Long>()
    // Tracks recently intercepted (keyCode, scanCode, action -> elapsedRealtimeMs)
    // so MainActivity.dispatchKeyEvent drops any ROM-leaked duplicate before Flutter sees it.
    private val recentIntercepted = HashMap<Long, Long>()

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

    fun setActivityResumed(resumed: Boolean) {
        val prev = activityResumed.getAndSet(resumed)
        if (resumed) {
            otherAppInForeground.set(false)
        } else if (prev) {
            releaseAllHeldKeys()
        }
    }

    fun onActivityWindowFocusChanged(hasFocus: Boolean) {
        if (hasFocus) {
            otherAppInForeground.set(false)
        } else if (!activityResumed.get()) {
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
        if (activePackage.isNullOrEmpty()) return
        if (activePackage == ownPackage) {
            otherAppInForeground.set(false)
            return
        }
        // Ignore transient system bars / volume / IME host packages while our Activity is still resumed;
        // real app switches will also trigger MainActivity.onPause().
        if (activePackage == "com.android.systemui" || activePackage == "android") {
            return
        }
        otherAppInForeground.set(true)
        releaseAllHeldKeys()
    }

    fun shouldInterceptNow(): Boolean {
        return activityResumed.get() &&
            sessionInterceptActive.get() &&
            !otherAppInForeground.get()
    }

    private fun heldToken(keyCode: Int, scanCode: Int): Long {
        return (keyCode.toLong() shl 32) or (scanCode.toLong() and 0xFFFFFFFFL)
    }

    private fun dedupToken(keyCode: Int, scanCode: Int, action: Int): Long {
        return (keyCode.toLong() shl 34) or ((scanCode.toLong() and 0xFFFFFFFFL) shl 2) or (action.toLong() and 0x3L)
    }

    /**
     * Prevents any event already handled by [OsmiumKeyboardAccessibilityService]
     * from leaking into Flutter's HardwareKeyboard on customized Android ROMs.
     */
    fun wasRecentlyIntercepted(event: KeyEvent): Boolean {
        if (event.action != KeyEvent.ACTION_DOWN && event.action != KeyEvent.ACTION_UP) {
            return false
        }
        val key = dedupToken(event.keyCode, event.scanCode, event.action)
        val now = SystemClock.elapsedRealtime()
        synchronized(lock) {
            val ts = recentIntercepted[key] ?: return false
            if (now - ts <= 150L) {
                return true
            }
            recentIntercepted.remove(key)
            return false
        }
    }

    private fun recordIntercepted(keyCode: Int, scanCode: Int, action: Int) {
        val now = SystemClock.elapsedRealtime()
        synchronized(lock) {
            if (recentIntercepted.size > 64) {
                recentIntercepted.entries.removeIf { now - it.value > 250L }
            }
            recentIntercepted[dedupToken(keyCode, scanCode, action)] = now
        }
    }

    internal fun handleAccessibilityKeyEvent(event: KeyEvent): Boolean {
        // Android only invokes onKeyEvent while the service is bound and active.
        serviceConnected.set(true)
        return forwardExternalKeyEvent(event, fromAccessibility = true)
    }

    /**
     * Fallback invoked from [MainActivity.dispatchKeyEvent] for system/meta/escape keys
     * that a tablet ROM delivers directly to the Activity instead of routing through
     * AccessibilityService.onKeyEvent.
     */
    fun handleActivityKeyEventFallback(event: KeyEvent): Boolean {
        if (!shouldInterceptNow()) return false
        val kc = event.keyCode
        val sc = event.scanCode
        val isSpecialSystemKey =
            sc == 125 || sc == 126 || sc == 1 ||
            kc == KeyEvent.KEYCODE_META_LEFT ||
            kc == KeyEvent.KEYCODE_META_RIGHT ||
            kc == KeyEvent.KEYCODE_SEARCH ||
            kc == KeyEvent.KEYCODE_ASSIST ||
            kc == KeyEvent.KEYCODE_ESCAPE ||
            (kc == KeyEvent.KEYCODE_BACK && sc == 1)
        if (!isSpecialSystemKey) return false
        return forwardExternalKeyEvent(event, fromAccessibility = false)
    }

    private fun forwardExternalKeyEvent(event: KeyEvent, fromAccessibility: Boolean): Boolean {
        val action = event.action
        if (action != KeyEvent.ACTION_DOWN && action != KeyEvent.ACTION_UP) {
            return false
        }

        val isDown = action == KeyEvent.ACTION_DOWN
        val keyCode = event.keyCode
        val scanCode = event.scanCode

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
                val token = heldToken(keyCode, scanCode)
                val wasHeld = synchronized(lock) { heldKeys.remove(token) }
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

        val token = heldToken(keyCode, scanCode)
        synchronized(lock) {
            if (isDown) {
                heldKeys.add(token)
            } else {
                heldKeys.remove(token)
            }
        }
        if (fromAccessibility) {
            recordIntercepted(keyCode, scanCode, action)
        }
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
        // Never intercept soft/virtual keyboard events.
        if ((event.flags and KeyEvent.FLAG_SOFT_KEYBOARD) != 0) return false
        val deviceId = event.deviceId
        if (deviceId == KeyCharacterMap.VIRTUAL_KEYBOARD) return false

        val src = event.source
        val isGamepad = (src and InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
        val isJoystick = (src and InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK
        val isKeyboard = (src and InputDevice.SOURCE_KEYBOARD) == InputDevice.SOURCE_KEYBOARD
        if ((isGamepad || isJoystick) && !isKeyboard) return false

        val device = InputDevice.getDevice(deviceId)
        if (device != null) {
            if (device.isVirtual) return false
            // Accept both KEYBOARD_TYPE_ALPHABETIC and KEYBOARD_TYPE_NON_ALPHABETIC because many
            // Bluetooth keyboards & tablet magnetic/pogo-pin covers expose Win/Meta, Esc, and F-keys
            // on a secondary non-alphabetic HID interface.
            if (device.keyboardType == InputDevice.KEYBOARD_TYPE_NONE && !isKeyboard) {
                return false
            }
        } else if (!isKeyboard && event.scanCode == 0) {
            return false
        }
        return true
    }

    private fun isForwardablePcKey(keyCode: Int, scanCode: Int): Boolean {
        // Never intercept Android hardware volume/power/brightness/camera/headset buttons.
        when (keyCode) {
            KeyEvent.KEYCODE_VOLUME_UP,
            KeyEvent.KEYCODE_VOLUME_DOWN,
            KeyEvent.KEYCODE_VOLUME_MUTE,
            KeyEvent.KEYCODE_POWER,
            KeyEvent.KEYCODE_SLEEP,
            KeyEvent.KEYCODE_WAKEUP,
            KeyEvent.KEYCODE_BRIGHTNESS_UP,
            KeyEvent.KEYCODE_BRIGHTNESS_DOWN,
            KeyEvent.KEYCODE_CAMERA,
            KeyEvent.KEYCODE_HEADSETHOOK -> return false
        }

        // Physical Linux evdev scanCodes for critical PC shortcut keys (works even when a tablet ROM
        // remaps Win -> HOME/SEARCH/ASSIST or Esc -> BACK).
        when (scanCode) {
            1,   // KEY_ESC
            15,  // KEY_TAB
            29,  // KEY_LEFTCTRL
            42,  // KEY_LEFTSHIFT
            54,  // KEY_RIGHTSHIFT
            56,  // KEY_LEFTALT
            57,  // KEY_SPACE
            58,  // KEY_CAPSLOCK
            59, 60, 61, 62, 63, 64, 65, 66, 67, 68, // KEY_F1..KEY_F10
            87, 88, // KEY_F11, KEY_F12
            97,  // KEY_RIGHTCTRL
            100, // KEY_RIGHTALT
            125, // KEY_LEFTMETA (Win)
            126, // KEY_RIGHTMETA (RWin)
            127  // KEY_COMPOSE (Menu)
            -> return true
        }

        return when (keyCode) {
            // Physical Esc key (some Android keymaps emit KEYCODE_BACK with Linux KEY_ESC scanCode=1).
            KeyEvent.KEYCODE_ESCAPE -> true
            KeyEvent.KEYCODE_BACK -> scanCode == 1

            // Modifiers & system shortcut keys (Win/Meta, Search/Assist on Android-mode BT keyboards, Alt, Ctrl, Shift, Tab, Menu).
            KeyEvent.KEYCODE_META_LEFT,
            KeyEvent.KEYCODE_META_RIGHT,
            KeyEvent.KEYCODE_SEARCH,
            KeyEvent.KEYCODE_ASSIST,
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
        // Explicitly reinforce FLAG_REQUEST_FILTER_KEY_EVENTS at runtime for tablet ROMs
        // that do not always apply XML-only accessibilityFlags.
        val info = serviceInfo
        if (info != null) {
            info.flags = info.flags or
                AccessibilityServiceInfo.DEFAULT or
                AccessibilityServiceInfo.FLAG_REQUEST_FILTER_KEY_EVENTS
            serviceInfo = info
        }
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
