package com.osmium.osmium_mobile

import android.accessibilityservice.AccessibilityService
import android.accessibilityservice.AccessibilityServiceInfo
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.os.Build
import android.os.SystemClock
import android.provider.Settings
import android.view.InputDevice
import android.view.KeyCharacterMap
import android.view.KeyEvent
import android.view.accessibility.AccessibilityEvent
import android.view.accessibility.AccessibilityManager
import android.view.inputmethod.InputMethodManager
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong

/**
 * Coordinates between MainActivity, Flutter's InputCaptureBridge, and
 * [OsmiumKeyboardAccessibilityService] so external physical keyboard shortcuts
 * (Win/Meta, Alt+Tab, Ctrl+Space, Esc, F1-F12, etc.) are intercepted ONLY while
 * the remote streaming surface is active in the foreground with no panel/chat/IME
 * overlay blocking it.
 */
object ExternalKeyboardBridge {
    private data class InterceptRecord(
        val elapsedMs: Long,
        val eventTimeMs: Long
    )

    private val serviceConnected = AtomicBoolean(false)
    private val activityResumed = AtomicBoolean(false)
    private val activityWindowFocused = AtomicBoolean(false)
    private val otherAppInForeground = AtomicBoolean(false)
    private val sessionInterceptActive = AtomicBoolean(false)
    private val interceptedCount = AtomicLong(0)

    private val lock = Any()
    private var inputBridge: InputCaptureBridge? = null
    private var lastInterceptedSummary: String = ""
    private val heldKeys = HashSet<Long>()
    // Tracks recently intercepted (keyCode, scanCode, action -> InterceptRecord)
    // so MainActivity.dispatchKeyEvent drops any ROM-leaked duplicate before Flutter sees it.
    private val recentIntercepted = HashMap<Long, InterceptRecord>()

    fun attachInputBridge(bridge: InputCaptureBridge?) {
        synchronized(lock) {
            inputBridge = bridge
        }
    }

    fun isServiceConnected(): Boolean = serviceConnected.get()

    fun isServiceEnabledInSettings(context: Context): Boolean {
        try {
            val am = context.getSystemService(Context.ACCESSIBILITY_SERVICE) as? AccessibilityManager
            if (am != null) {
                val expectedServiceId = ComponentName(
                    context,
                    OsmiumKeyboardAccessibilityService::class.java
                )
                val running = am.getEnabledAccessibilityServiceList(
                    AccessibilityServiceInfo.FEEDBACK_ALL_MASK
                )
                if (running.any { info ->
                        val si = info.resolveInfo?.serviceInfo ?: return@any false
                        si.packageName == expectedServiceId.packageName &&
                            si.name == expectedServiceId.className
                    }) {
                    return true
                }
            }
        } catch (_: Exception) {
        }

        return try {
            val masterEnabled = Settings.Secure.getInt(
                context.contentResolver,
                Settings.Secure.ACCESSIBILITY_ENABLED,
                0
            ) == 1
            if (!masterEnabled) return false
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

    fun isServiceEnabled(context: Context): Boolean {
        return serviceConnected.get() || isServiceEnabledInSettings(context)
    }

    fun getStatusMap(context: Context): Map<String, Any> {
        val summary = synchronized(lock) { lastInterceptedSummary }
        return mapOf(
            "enabledInSettings" to isServiceEnabledInSettings(context),
            "serviceConnected" to serviceConnected.get(),
            "shouldIntercept" to shouldInterceptNow(),
            "interceptedCount" to interceptedCount.get(),
            "lastKeyLabel" to summary
        )
    }

    private val mainHandler by lazy {
        android.os.Handler(android.os.Looper.getMainLooper())
    }

    private fun syncServiceFilterFlag() {
        if (!serviceConnected.get()) return
        val enabled = shouldInterceptNow()
        if (android.os.Looper.myLooper() == android.os.Looper.getMainLooper()) {
            OsmiumKeyboardAccessibilityService.syncFilterKeyEventsFlag(enabled)
        } else {
            mainHandler.post {
                if (serviceConnected.get()) {
                    OsmiumKeyboardAccessibilityService.syncFilterKeyEventsFlag(shouldInterceptNow())
                }
            }
        }
    }

    fun setActivityResumed(resumed: Boolean, windowFocused: Boolean = activityWindowFocused.get()) {
        val prev = activityResumed.getAndSet(resumed)
        activityWindowFocused.set(windowFocused)
        if (resumed) {
            if (windowFocused) {
                otherAppInForeground.set(false)
            }
        } else if (prev) {
            releaseAllHeldKeys()
        }
        syncServiceFilterFlag()
    }

    fun onActivityWindowFocusChanged(hasFocus: Boolean) {
        activityWindowFocused.set(hasFocus)
        if (hasFocus) {
            otherAppInForeground.set(false)
        } else {
            releaseAllHeldKeys()
        }
        syncServiceFilterFlag()
    }

    fun setSessionInterceptActive(
        active: Boolean,
        resumed: Boolean? = null,
        hasWindowFocus: Boolean? = null
    ) {
        if (resumed != null) {
            activityResumed.set(resumed)
        }
        if (hasWindowFocus != null) {
            activityWindowFocused.set(hasWindowFocus)
            if (hasWindowFocus) {
                otherAppInForeground.set(false)
            }
        }
        val prev = sessionInterceptActive.getAndSet(active)
        if (prev && !active) {
            releaseAllHeldKeys()
        }
        syncServiceFilterFlag()
    }

    internal fun onServiceConnected() {
        serviceConnected.set(true)
        otherAppInForeground.set(false)
        val bridge = synchronized(lock) { inputBridge }
        bridge?.emitAccessibilityServiceState(true)
        syncServiceFilterFlag()
    }

    internal fun onServiceDisconnected() {
        serviceConnected.set(false)
        releaseAllHeldKeys()
        val bridge = synchronized(lock) { inputBridge }
        bridge?.emitAccessibilityServiceState(false)
    }

    internal fun onForegroundPackageChanged(
        ownPackage: String,
        activePackage: String?,
        imePackages: Set<String> = emptySet()
    ) {
        if (activePackage.isNullOrEmpty()) return
        if (activePackage == ownPackage) {
            otherAppInForeground.set(false)
            syncServiceFilterFlag()
            return
        }
        // Ignore transient system bars / volume / IME host packages while our Activity
        // still owns window focus; real app switches also drop MainActivity window focus
        // and trigger MainActivity.onPause().
        if (activePackage == "com.android.systemui" ||
            activePackage == "android" ||
            imePackages.contains(activePackage)
        ) {
            return
        }
        if (activityResumed.get() && activityWindowFocused.get()) {
            return
        }
        otherAppInForeground.set(true)
        releaseAllHeldKeys()
        syncServiceFilterFlag()
    }

    fun shouldInterceptNow(): Boolean {
        return activityResumed.get() &&
            activityWindowFocused.get() &&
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
            val rec = recentIntercepted[key] ?: return false
            val age = now - rec.elapsedMs
            if (age <= 150L && (rec.eventTimeMs == event.eventTime || age <= 35L)) {
                recentIntercepted.remove(key)
                return true
            }
            if (age > 150L) {
                recentIntercepted.remove(key)
            }
            return false
        }
    }

    private fun recordIntercepted(keyCode: Int, scanCode: Int, action: Int, eventTimeMs: Long) {
        val now = SystemClock.elapsedRealtime()
        synchronized(lock) {
            if (recentIntercepted.size > 64) {
                recentIntercepted.entries.removeIf { now - it.value.elapsedMs > 250L }
            }
            recentIntercepted[dedupToken(keyCode, scanCode, action)] = InterceptRecord(
                elapsedMs = now,
                eventTimeMs = eventTimeMs
            )
        }
    }

    internal fun handleAccessibilityKeyEvent(event: KeyEvent): Boolean {
        // Android only invokes onKeyEvent while the service is bound and active.
        serviceConnected.set(true)
        return forwardExternalKeyEvent(event, fromAccessibility = true)
    }

    /**
     * Fallback invoked from [MainActivity.dispatchKeyEvent] and
     * [MainActivity.dispatchKeyShortcutEvent] for keys or shortcuts that a tablet ROM
     * delivers directly to the Activity instead of routing through AccessibilityService.onKeyEvent.
     */
    fun handleActivityKeyEventFallback(event: KeyEvent): Boolean {
        if (!shouldInterceptNow()) {
            if (event.action != KeyEvent.ACTION_UP) return false
            val hasHeld = synchronized(lock) {
                heldKeys.contains(heldToken(event.keyCode, event.scanCode))
            }
            if (!hasHeld) return false
        }
        return forwardExternalKeyEvent(event, fromAccessibility = false)
    }

    private fun forwardExternalKeyEvent(event: KeyEvent, fromAccessibility: Boolean): Boolean {
        val action = event.action
        if (action != KeyEvent.ACTION_DOWN && action != KeyEvent.ACTION_UP) {
            return false
        }

        val isDown = action == KeyEvent.ACTION_DOWN
        if (isDown && (event.flags and KeyEvent.FLAG_CANCELED) != 0) {
            return false
        }

        val keyCode = event.keyCode
        val scanCode = event.scanCode

        if (!isExternalPhysicalKeyboardEvent(event)) {
            return false
        }

        if (!isForwardablePcKey(event)) {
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
                    bridge.emitAccessibilityKey(
                        keyCode = keyCode,
                        scanCode = scanCode,
                        isDown = false,
                        isRepeat = false,
                        metaState = event.metaState
                    )
                }
            }
            return false
        }

        val emitted = bridge.emitAccessibilityKey(
            keyCode = keyCode,
            scanCode = scanCode,
            isDown = isDown,
            isRepeat = isDown && event.repeatCount > 0,
            metaState = event.metaState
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
            if (isDown && event.repeatCount == 0) {
                val via = if (fromAccessibility) "a11y" else "activity"
                lastInterceptedSummary = "${KeyEvent.keyCodeToString(keyCode)} (scan=$scanCode, $via)"
            }
        }
        if (isDown && event.repeatCount == 0) {
            interceptedCount.incrementAndGet()
        }
        if (fromAccessibility) {
            recordIntercepted(keyCode, scanCode, action, event.eventTime)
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
        // Never intercept soft/virtual on-screen keyboard or virtual navigation hard-key events.
        if ((event.flags and KeyEvent.FLAG_SOFT_KEYBOARD) != 0) return false
        if ((event.flags and KeyEvent.FLAG_VIRTUAL_HARD_KEY) != 0 && event.scanCode == 0) {
            return false
        }
        val deviceId = event.deviceId
        if (deviceId == KeyCharacterMap.VIRTUAL_KEYBOARD && event.scanCode == 0) return false

        val src = event.source
        val isGamepad = (src and InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
        val isJoystick = (src and InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK
        val isKeyboard = (src and InputDevice.SOURCE_KEYBOARD) == InputDevice.SOURCE_KEYBOARD
        if ((isGamepad || isJoystick) && !isKeyboard) return false

        val device = InputDevice.getDevice(deviceId)
        if (device != null) {
            if (device.isVirtual && event.scanCode == 0) return false
            // Match UU远程 (M5.d.d + ee.e.x): accept ALPHABETIC keyboards, keyboards with standard
            // A/Z/Space/Enter keys, or tablet pogo-pin/Bluetooth shortcut sub-devices with scanCode != 0.
            val hasCoreKeys = try {
                device.hasKeys(
                    KeyEvent.KEYCODE_A,
                    KeyEvent.KEYCODE_Z,
                    KeyEvent.KEYCODE_SPACE,
                    KeyEvent.KEYCODE_ENTER
                ).all { it }
            } catch (_: Exception) {
                false
            }
            if (device.keyboardType == InputDevice.KEYBOARD_TYPE_NONE &&
                !hasCoreKeys &&
                !isKeyboard &&
                event.scanCode == 0
            ) {
                return false
            }
        } else if (!isKeyboard && event.scanCode == 0) {
            return false
        }
        return true
    }

    private fun isPhysicalKeyboardBackOrHome(event: KeyEvent): Boolean {
        val scanCode = event.scanCode
        if (scanCode == 1 || scanCode == 158 || scanCode == 125 || scanCode == 126 || scanCode == 172) {
            return true
        }
        val isKeyboard = (event.source and InputDevice.SOURCE_KEYBOARD) == InputDevice.SOURCE_KEYBOARD
        if (!isKeyboard) return false
        val device = InputDevice.getDevice(event.deviceId)
        if (device != null && device.keyboardType != InputDevice.KEYBOARD_TYPE_NONE) {
            return true
        }
        return scanCode != 0
    }

    private fun isForwardablePcKey(event: KeyEvent): Boolean {
        val keyCode = event.keyCode
        val scanCode = event.scanCode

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
            127, // KEY_COMPOSE (Menu)
            139, // KEY_MENU
            158, // KEY_BACK
            172, // KEY_HOMEPAGE (used by tablet keyboards for OS/Win/Home key)
            217, // KEY_SEARCH
            368, // KEY_LANGUAGE
            580  // KEY_APPSELECT
            -> return true
        }

        if (keyCode == KeyEvent.KEYCODE_BACK || keyCode == KeyEvent.KEYCODE_HOME) {
            return isPhysicalKeyboardBackOrHome(event)
        }

        if (Build.VERSION.SDK_INT >= 35 && keyCode == 312 /* KEYCODE_RECENT_APPS */) {
            return true
        }

        return when (keyCode) {
            // Physical Esc key.
            KeyEvent.KEYCODE_ESCAPE -> true

            // Modifiers & system shortcut keys (Win/Meta, Search/Assist/AllApps on tablet keyboards,
            // Alt, Ctrl, Shift, Tab, LanguageSwitch, AppSwitch, Menu).
            KeyEvent.KEYCODE_META_LEFT,
            KeyEvent.KEYCODE_META_RIGHT,
            KeyEvent.KEYCODE_SEARCH,
            KeyEvent.KEYCODE_ASSIST,
            KeyEvent.KEYCODE_VOICE_ASSIST,
            KeyEvent.KEYCODE_ALL_APPS,
            KeyEvent.KEYCODE_APP_SWITCH,
            KeyEvent.KEYCODE_LANGUAGE_SWITCH,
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
    private var cachedImePackages: Set<String> = emptySet()
    private var lastImeRefreshMs: Long = 0L

    private fun refreshImePackagesIfNeeded(): Set<String> {
        val now = SystemClock.elapsedRealtime()
        if (now - lastImeRefreshMs < 5000L && cachedImePackages.isNotEmpty()) {
            return cachedImePackages
        }
        lastImeRefreshMs = now
        val pkgs = HashSet<String>()
        try {
            val imm = getSystemService(Context.INPUT_METHOD_SERVICE) as? InputMethodManager
            imm?.enabledInputMethodList?.forEach { info ->
                info.packageName?.takeIf { it.isNotEmpty() }?.let { pkgs.add(it) }
            }
        } catch (_: Exception) {
        }
        try {
            val def = Settings.Secure.getString(
                contentResolver,
                Settings.Secure.DEFAULT_INPUT_METHOD
            )
            val pkg = def?.substringBefore('/')?.trim()
            if (!pkg.isNullOrEmpty()) pkgs.add(pkg)
        } catch (_: Exception) {
        }
        cachedImePackages = pkgs
        return pkgs
    }

    override fun onServiceConnected() {
        super.onServiceConnected()
        // Match UU远程 (UURemoteAccessibilityService): request ONLY
        // FLAG_REQUEST_FILTER_KEY_EVENTS without AccessibilityServiceInfo.DEFAULT
        // so ColorOS/OEM ROMs bind key-event filtering cleanly without treating
        // Osmium as a full screen-reader/UI-inspection service.
        val info = serviceInfo ?: AccessibilityServiceInfo().apply {
            notificationTimeout = 100
        }
        info.flags = (info.flags and AccessibilityServiceInfo.DEFAULT.inv()) or
            AccessibilityServiceInfo.FLAG_REQUEST_FILTER_KEY_EVENTS
        serviceInfo = info
        activeServiceRef = java.lang.ref.WeakReference(this)
        refreshImePackagesIfNeeded()
        ExternalKeyboardBridge.onServiceConnected()
    }

    fun applyFilterKeyEventsFlag(enabled: Boolean) {
        val info = serviceInfo ?: AccessibilityServiceInfo().apply {
            notificationTimeout = 100
        }
        val baseFlags = info.flags and AccessibilityServiceInfo.DEFAULT.inv()
        val targetFlags = if (enabled) {
            baseFlags or AccessibilityServiceInfo.FLAG_REQUEST_FILTER_KEY_EVENTS
        } else {
            baseFlags and AccessibilityServiceInfo.FLAG_REQUEST_FILTER_KEY_EVENTS.inv()
        }
        if (info.flags != targetFlags) {
            info.flags = targetFlags
            serviceInfo = info
        }
    }

    override fun onAccessibilityEvent(event: AccessibilityEvent?) {
        if (event == null) return
        if (event.eventType == AccessibilityEvent.TYPE_WINDOW_STATE_CHANGED) {
            ExternalKeyboardBridge.onForegroundPackageChanged(
                ownPackage = packageName,
                activePackage = event.packageName?.toString(),
                imePackages = refreshImePackagesIfNeeded()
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
        if (activeServiceRef?.get() === this) {
            activeServiceRef = null
        }
        ExternalKeyboardBridge.onServiceDisconnected()
        return super.onUnbind(intent)
    }

    companion object {
        @Volatile
        private var activeServiceRef: java.lang.ref.WeakReference<OsmiumKeyboardAccessibilityService>? =
            null

        fun syncFilterKeyEventsFlag(enabled: Boolean) {
            activeServiceRef?.get()?.applyFilterKeyEventsFlag(enabled)
        }
    }

    override fun onDestroy() {
        ExternalKeyboardBridge.onServiceDisconnected()
        super.onDestroy()
    }
}
