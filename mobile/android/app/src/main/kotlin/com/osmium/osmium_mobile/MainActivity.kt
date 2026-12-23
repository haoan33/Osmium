package com.osmium.osmium_mobile

import android.content.Context
import android.content.Intent
import android.content.pm.ActivityInfo
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Matrix
import android.media.ExifInterface
import android.net.ConnectivityManager
import android.net.LinkProperties
import android.net.Network
import android.net.NetworkCapabilities
import android.net.NetworkRequest
import android.net.Uri
import android.net.wifi.WifiManager
import android.os.Build
import android.os.Bundle
import android.provider.Settings
import android.util.Base64
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.view.WindowManager
import androidx.core.content.pm.PackageInfoCompat
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import io.flutter.embedding.android.FlutterActivity
import io.flutter.embedding.android.FlutterView
import io.flutter.embedding.engine.FlutterEngine
import io.flutter.plugin.common.EventChannel
import io.flutter.plugin.common.MethodChannel
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.util.concurrent.Executors
import kotlin.math.min

class MainActivity : FlutterActivity() {
    private var surfaceBridge: VideoSurfaceBridge? = null
    private val inputBridge = InputCaptureBridge()
    private val chatAudioBridge = ChatAudioBridge()
    private val remoteDriveProvider by lazy { RemoteDriveProvider(applicationContext) }
    private var pendingDrivePickResult: MethodChannel.Result? = null
    private val reqPickRemoteDrive = 4207
    private val avatarExecutor = Executors.newSingleThreadExecutor()
    private var pointerCaptureActive = false
    private var pointerCaptureDesired = false
    private var captureTargetView: View? = null
    private var initialDeepLink: String? = null
    private var deepLinkSink: EventChannel.EventSink? = null
    private var lowLatencyWifiLock: WifiManager.WifiLock? = null
    private var activityResumed = false
    private var preferredRefreshRateFps = 0
    private var networkCallback: ConnectivityManager.NetworkCallback? = null

    private fun syncAndroidNetworksToNative() {
        val bridge = surfaceBridge ?: return
        try {
            val cm = getSystemService(Context.CONNECTIVITY_SERVICE) as? ConnectivityManager ?: return
            val activeNet = cm.activeNetwork
            class NetEntry(
                val ifName: String,
                val handle: Long,
                val isWifiOrWired: Boolean,
                val isCellular: Boolean,
                val priority: Int
            )
            val entries = ArrayList<NetEntry>()
            @Suppress("DEPRECATION")
            val networks = cm.allNetworks
            for (net in networks) {
                val caps = cm.getNetworkCapabilities(net) ?: continue
                val lp = cm.getLinkProperties(net) ?: continue
                val ifName = lp.interfaceName?.trim().orEmpty()
                if (ifName.isEmpty()) continue
                val hasInternet = caps.hasCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET)
                val hasDefaultRoute = lp.routes.any { it.isDefaultRoute }
                if (!hasInternet || !hasDefaultRoute) continue
                val isWifiOrWired =
                    caps.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) ||
                        caps.hasTransport(NetworkCapabilities.TRANSPORT_ETHERNET)
                val isCellular = caps.hasTransport(NetworkCapabilities.TRANSPORT_CELLULAR)
                if (!isWifiOrWired && !isCellular) continue
                val isActive = net == activeNet
                val isValidated = caps.hasCapability(NetworkCapabilities.NET_CAPABILITY_VALIDATED)
                val priority =
                    (if (isWifiOrWired) 4 else 0) +
                        (if (isActive) 2 else 0) +
                        (if (isValidated) 1 else 0)
                entries.add(NetEntry(ifName, net.networkHandle, isWifiOrWired, isCellular, priority))
            }
            entries.sortByDescending { it.priority }
            val ifNames = ArrayList<String>(entries.size)
            val handles = ArrayList<Long>(entries.size)
            val wifis = ArrayList<Boolean>(entries.size)
            val cells = ArrayList<Boolean>(entries.size)
            for (e in entries) {
                ifNames.add(e.ifName)
                handles.add(e.handle)
                wifis.add(e.isWifiOrWired)
                cells.add(e.isCellular)
            }
            bridge.updateAndroidNetworks(
                ifNames.toTypedArray(),
                handles.toLongArray(),
                wifis.toBooleanArray(),
                cells.toBooleanArray()
            )
        } catch (_: Exception) {
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        extractDeepLink(intent)?.let { initialDeepLink = it }
        WindowCompat.setDecorFitsSystemWindows(window, false)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            window.attributes.layoutInDisplayCutoutMode =
                WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
        }
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        val link = extractDeepLink(intent) ?: return
        val sink = deepLinkSink
        if (sink != null) {
            runOnUiThread { sink.success(link) }
        } else {
            initialDeepLink = link
        }
    }

    private fun extractDeepLink(intent: Intent?): String? {
        if (intent == null || intent.action != Intent.ACTION_VIEW) return null
        val uri = intent.data ?: return null
        if (!uri.scheme.equals("osmium", ignoreCase = true)) return null
        return uri.toString()
    }

    private fun resolveDeviceBrandModel(): String {
        fun cleanField(raw: String?): String {
            val trimmed = raw?.trim().orEmpty()
            return if (trimmed.isEmpty() || trimmed.equals("unknown", ignoreCase = true)) "" else trimmed
        }

        val rawBrand = cleanField(Build.BRAND).ifEmpty { cleanField(Build.MANUFACTURER) }
        val rawModel = cleanField(Build.MODEL)

        val formattedBrand = when (rawBrand.lowercase()) {
            "" -> ""
            "xiaomi" -> "Xiaomi"
            "redmi" -> "Redmi"
            "poco" -> "POCO"
            "huawei" -> "HUAWEI"
            "honor" -> "HONOR"
            "oppo" -> "OPPO"
            "oneplus" -> "OnePlus"
            "realme" -> "realme"
            "vivo" -> "vivo"
            "iqoo" -> "iQOO"
            "samsung" -> "Samsung"
            "google" -> "Google"
            "meizu" -> "Meizu"
            "nubia" -> "nubia"
            "zte" -> "ZTE"
            "asus" -> "ASUS"
            "sony" -> "Sony"
            "motorola" -> "Motorola"
            "lenovo" -> "Lenovo"
            "nothing" -> "Nothing"
            "blackshark" -> "BlackShark"
            else -> if (rawBrand == rawBrand.lowercase()) {
                rawBrand.replaceFirstChar { it.uppercaseChar() }
            } else {
                rawBrand
            }
        }

        val modelHasBrandPrefix = rawBrand.isNotEmpty() &&
            rawModel.startsWith(rawBrand, ignoreCase = true) &&
            (rawModel.length == rawBrand.length ||
                rawModel[rawBrand.length].isWhitespace() ||
                rawModel[rawBrand.length] == '-' ||
                rawModel[rawBrand.length] == '_')

        val combined = when {
            formattedBrand.isEmpty() && rawModel.isEmpty() -> "Android Phone"
            formattedBrand.isEmpty() -> rawModel
            rawModel.isEmpty() -> formattedBrand
            modelHasBrandPrefix -> {
                val suffix = rawModel.substring(rawBrand.length).trimStart(' ', '-', '_')
                if (suffix.isEmpty()) formattedBrand else "$formattedBrand $suffix"
            }
            else -> "$formattedBrand $rawModel"
        }
        return combined.replace(Regex("\\s+"), " ").trim().take(48)
    }

    override fun configureFlutterEngine(flutterEngine: FlutterEngine) {
        super.configureFlutterEngine(flutterEngine)

        surfaceBridge = VideoSurfaceBridge(flutterEngine.renderer) { handleId ->
            runOnUiThread {
                inputBridge.emitSurfaceChanged(handleId)
            }
        }
        syncAndroidNetworksToNative()
        try {
            val cm = getSystemService(Context.CONNECTIVITY_SERVICE) as? ConnectivityManager
            if (cm != null && networkCallback == null) {
                val req = NetworkRequest.Builder()
                    .addTransportType(NetworkCapabilities.TRANSPORT_WIFI)
                    .addTransportType(NetworkCapabilities.TRANSPORT_CELLULAR)
                    .addTransportType(NetworkCapabilities.TRANSPORT_ETHERNET)
                    .build()
                val cb = object : ConnectivityManager.NetworkCallback() {
                    override fun onAvailable(network: Network) = syncAndroidNetworksToNative()
                    override fun onLost(network: Network) = syncAndroidNetworksToNative()
                    override fun onCapabilitiesChanged(network: Network, caps: NetworkCapabilities) =
                        syncAndroidNetworksToNative()
                    override fun onLinkPropertiesChanged(network: Network, lp: LinkProperties) =
                        syncAndroidNetworksToNative()
                }
                cm.registerNetworkCallback(req, cb)
                networkCallback = cb
            }
        } catch (_: Exception) {
        }
        ExternalKeyboardBridge.attachInputBridge(inputBridge)

        EventChannel(
            flutterEngine.dartExecutor.binaryMessenger,
            "com.osmium.mobile/input_events"
        ).setStreamHandler(inputBridge)

        EventChannel(
            flutterEngine.dartExecutor.binaryMessenger,
            "com.osmium.mobile/deep_links"
        ).setStreamHandler(object : EventChannel.StreamHandler {
            override fun onListen(arguments: Any?, events: EventChannel.EventSink?) {
                deepLinkSink = events
            }

            override fun onCancel(arguments: Any?) {
                deepLinkSink = null
            }
        })

        MethodChannel(
            flutterEngine.dartExecutor.binaryMessenger,
            "com.osmium.mobile/native"
        ).setMethodCallHandler { call, result ->
            when (call.method) {
                "getAppVersionCode" -> {
                    @Suppress("DEPRECATION")
                    val info = packageManager.getPackageInfo(packageName, 0)
                    result.success(PackageInfoCompat.getLongVersionCode(info))
                }
                "getDeviceBrandModel" -> {
                    result.success(resolveDeviceBrandModel())
                }
                "getInitialDeepLink" -> {
                    val link = initialDeepLink
                    initialDeepLink = null
                    result.success(link)
                }
                "openExternalUrl" -> {
                    val rawUrl = call.argument<String>("url")?.trim() ?: ""
                    val parsed = if (rawUrl.isNotEmpty()) Uri.parse(rawUrl) else null
                    val scheme = parsed?.scheme?.lowercase()
                    if (parsed != null && (scheme == "https" || scheme == "http")) {
                        try {
                            val intent = Intent(Intent.ACTION_VIEW, parsed).apply {
                                addCategory(Intent.CATEGORY_BROWSABLE)
                            }
                            startActivity(intent)
                            result.success(true)
                        } catch (_: Exception) {
                            result.success(false)
                        }
                    } else {
                        result.success(false)
                    }
                }
                "createSurface" -> {
                    val width = call.argument<Int>("width") ?: 1920
                    val height = call.argument<Int>("height") ?: 1080
                    val info = surfaceBridge?.createSurface(width, height)
                    result.success(info)
                }
                "resizeSurface" -> {
                    val width = call.argument<Int>("width") ?: 1920
                    val height = call.argument<Int>("height") ?: 1080
                    surfaceBridge?.resizeSurface(width, height)
                    result.success(true)
                }
                "rebindSurface" -> {
                    val handleId = surfaceBridge?.rebindCurrentSurface() ?: 0L
                    result.success(handleId)
                }
                "destroySurface" -> {
                    surfaceBridge?.destroySurface()
                    result.success(true)
                }
                "setRemoteSessionActive" -> {
                    val active = call.argument<Boolean>("active") ?: false
                    RemoteSessionForegroundService.setActive(this, active)
                    result.success(true)
                }
                "setPointerCapture" -> {
                    val enabled = call.argument<Boolean>("enabled") ?: false
                    setPointerCaptureEnabled(enabled)
                    result.success(pointerCaptureActive)
                }
                "setGamepadRumble" -> {
                    val left = (call.argument<Int>("left") ?: 0).coerceIn(0, 255)
                    val right = (call.argument<Int>("right") ?: 0).coerceIn(0, 255)
                    if (hasWindowFocus() || (left == 0 && right == 0)) {
                        inputBridge.setGamepadRumble(left, right)
                    }
                    result.success(null)
                }
                "setImmersiveMode" -> {
                    val enabled = call.argument<Boolean>("enabled") ?: false
                    setImmersiveSystemBars(enabled)
                    result.success(true)
                }
                "setOrientationLock" -> {
                    // 0 = system rotation setting, 1 = portrait, 2 = landscape
                    val mode = call.argument<Int>("mode") ?: 0
                    requestedOrientation = when (mode) {
                        1 -> ActivityInfo.SCREEN_ORIENTATION_SENSOR_PORTRAIT
                        2 -> ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE
                        else -> ActivityInfo.SCREEN_ORIENTATION_USER
                    }
                    result.success(true)
                }
                "setPreferredRefreshRate" -> {
                    val fps = call.argument<Int>("fps") ?: 0
                    preferredRefreshRateFps = fps
                    applyPreferredRefreshRate(fps)
                    result.success(true)
                }
                "compressAvatar" -> {
                    val rawBytes = call.argument<ByteArray>("bytes")
                    if (rawBytes == null || rawBytes.isEmpty()) {
                        result.success(null)
                    } else {
                        avatarExecutor.execute {
                            val dataUri = compressAvatarToDataUri(rawBytes)
                            runOnUiThread { result.success(dataUri) }
                        }
                    }
                }
                "chatStartVoiceRecord" -> {
                    result.success(chatAudioBridge.startRecording(this))
                }
                "chatGetVoiceRecordLevel" -> {
                    result.success(chatAudioBridge.getRecordLevel())
                }
                "chatStopVoiceRecord" -> {
                    avatarExecutor.execute {
                        val rec = chatAudioBridge.stopRecording()
                        runOnUiThread { result.success(rec) }
                    }
                }
                "chatCancelVoiceRecord" -> {
                    avatarExecutor.execute {
                        chatAudioBridge.cancelRecording()
                        runOnUiThread { result.success(true) }
                    }
                }
                "chatPlayWavBytes" -> {
                    val bytes = call.argument<ByteArray>("bytes")
                    if (bytes == null || bytes.isEmpty()) {
                        result.success(false)
                    } else {
                        result.success(chatAudioBridge.playWavBytes(bytes))
                    }
                }
                "chatStopWavPlayback" -> {
                    chatAudioBridge.stopPlayback()
                    result.success(true)
                }
                "chatIsWavPlaying" -> {
                    result.success(chatAudioBridge.isPlaying())
                }
                "isAccessibilityKeyboardServiceEnabled" -> {
                    result.success(ExternalKeyboardBridge.isServiceEnabled(this))
                }
                "getAccessibilityKeyboardStatus" -> {
                    result.success(ExternalKeyboardBridge.getStatusMap(this))
                }
                "setAccessibilityKeyInterceptActive" -> {
                    val active = call.argument<Boolean>("active") ?: false
                    ExternalKeyboardBridge.setSessionInterceptActive(
                        active = active,
                        resumed = activityResumed,
                        hasWindowFocus = hasWindowFocus()
                    )
                    result.success(ExternalKeyboardBridge.shouldInterceptNow())
                }
                "openAccessibilitySettings" -> {
                    try {
                        val intent = Intent(Settings.ACTION_ACCESSIBILITY_SETTINGS).apply {
                            addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                        }
                        startActivity(intent)
                        result.success(true)
                    } catch (_: Exception) {
                        result.success(false)
                    }
                }
                "openAppDetailsSettings" -> {
                    try {
                        val intent = Intent(
                            Settings.ACTION_APPLICATION_DETAILS_SETTINGS,
                            Uri.fromParts("package", packageName, null)
                        ).apply {
                            addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                        }
                        startActivity(intent)
                        result.success(true)
                    } catch (_: Exception) {
                        result.success(false)
                    }
                }
                "hasExternalPhysicalKeyboard" -> {
                    result.success(ExternalKeyboardBridge.hasExternalPhysicalKeyboard(this))
                }
                "remoteDrivePickFolder" -> {
                    pendingDrivePickResult?.success(null)
                    pendingDrivePickResult = result
                    try {
                        @Suppress("DEPRECATION")
                        startActivityForResult(
                            remoteDriveProvider.createPickFolderIntent(),
                            reqPickRemoteDrive
                        )
                    } catch (_: Exception) {
                        pendingDrivePickResult = null
                        result.success(null)
                    }
                }
                "remoteDriveGetSaved" -> {
                    avatarExecutor.execute {
                        val saved = remoteDriveProvider.getSavedTree()
                        runOnUiThread { result.success(saved) }
                    }
                }
                "remoteDriveSetActive" -> {
                    val uri = call.argument<String>("uri")
                    avatarExecutor.execute {
                        val ok = remoteDriveProvider.setActiveTreeUri(uri)
                        runOnUiThread { result.success(ok) }
                    }
                }
                "remoteDriveHandleRpc" -> {
                    val packet = call.argument<ByteArray>("packet")
                    if (packet == null || packet.isEmpty()) {
                        result.success(null)
                    } else {
                        remoteDriveProvider.handleRpcAsync(packet) { resp ->
                            runOnUiThread { result.success(resp) }
                        }
                    }
                }
                else -> result.notImplemented()
            }
        }
    }

    private fun findPointerCaptureTarget(): View {
        val root = findViewById<ViewGroup>(android.R.id.content)
        fun findFlutterView(view: View?): FlutterView? {
            if (view is FlutterView) return view
            if (view is ViewGroup) {
                for (i in 0 until view.childCount) {
                    val found = findFlutterView(view.getChildAt(i))
                    if (found != null) return found
                }
            }
            return null
        }
        return findFlutterView(root) ?: window.currentFocus ?: window.decorView
    }

    private fun requestRawTouchpadPointerCapture(target: View) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O) return
        try {
            val method = View::class.java.getMethod(
                "requestPointerCapture",
                Int::class.javaPrimitiveType
            )
            val absoluteMode = try {
                View::class.java.getField("POINTER_CAPTURE_MODE_ABSOLUTE").getInt(null)
            } catch (_: Exception) {
                1 // android.view.View.POINTER_CAPTURE_MODE_ABSOLUTE (Android 17 / API 37)
            }
            method.invoke(target, absoluteMode)
            android.util.Log.d(
                "OsmiumTouchpad",
                "Requested pointer capture in ABSOLUTE mode ($absoluteMode)"
            )
            return
        } catch (_: NoSuchMethodException) {
            // Android <= 16: zero-arg requestPointerCapture() already delivers raw SOURCE_TOUCHPAD events.
        } catch (e: Exception) {
            android.util.Log.w(
                "OsmiumTouchpad",
                "requestPointerCapture(ABSOLUTE) failed, falling back",
                e
            )
        }
        target.requestPointerCapture()
    }

    private fun applyPointerCaptureOnTarget() {
        if (!pointerCaptureDesired || Build.VERSION.SDK_INT < Build.VERSION_CODES.O) return
        val target = findPointerCaptureTarget()
        if (captureTargetView != null && captureTargetView !== target) {
            captureTargetView?.releasePointerCapture()
            captureTargetView?.setOnCapturedPointerListener(null)
        }
        captureTargetView = target
        target.isFocusable = true
        target.isFocusableInTouchMode = true
        target.setOnCapturedPointerListener { _, event ->
            inputBridge.handleCapturedPointerEvent(event)
        }
        target.requestFocus()
        target.post {
            if (pointerCaptureDesired && hasWindowFocus()) {
                if (!target.hasFocus()) target.requestFocus()
                requestRawTouchpadPointerCapture(target)
            }
        }
    }

    private fun setPointerCaptureEnabled(enabled: Boolean) {
        pointerCaptureDesired = enabled
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O) {
            pointerCaptureActive = false
            return
        }
        if (enabled) {
            applyPointerCaptureOnTarget()
            pointerCaptureActive = true
        } else {
            val target = captureTargetView ?: window.decorView
            target.releasePointerCapture()
            target.setOnCapturedPointerListener(null)
            captureTargetView = null
            inputBridge.releaseCapturedMouseButtons()
            pointerCaptureActive = false
        }
    }

    override fun onResume() {
        super.onResume()
        syncAndroidNetworksToNative()
        activityResumed = true
        surfaceBridge?.setActivityResumed(true)
        ExternalKeyboardBridge.setActivityResumed(true, hasWindowFocus())
        if (preferredRefreshRateFps > 0) {
            applyPreferredRefreshRate(preferredRefreshRateFps)
        }
    }

    override fun onPause() {
        activityResumed = false
        surfaceBridge?.setActivityResumed(false)
        ExternalKeyboardBridge.setActivityResumed(false, false)
        super.onPause()
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        ExternalKeyboardBridge.onActivityWindowFocusChanged(hasFocus)
        if (!hasFocus) inputBridge.setGamepadRumble(0, 0)
        if (hasFocus && preferredRefreshRateFps > 0) {
            applyPreferredRefreshRate(preferredRefreshRateFps)
        }
        if (hasFocus && pointerCaptureDesired) {
            applyPointerCaptureOnTarget()
        } else if (!hasFocus && pointerCaptureActive) {
            inputBridge.releaseCapturedMouseButtons()
        }
    }

    override fun onPointerCaptureChanged(hasCapture: Boolean) {
        super.onPointerCaptureChanged(hasCapture)
        pointerCaptureActive = hasCapture
        if (!hasCapture) {
            inputBridge.releaseCapturedMouseButtons()
        }
    }

    private fun applyPreferredRefreshRate(targetFps: Int) {
        surfaceBridge?.setTargetFrameRate(targetFps)
        try {
            val lp = window.attributes
            if (targetFps <= 0) {
                lp.preferredRefreshRate = 0f
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) {
                    lp.preferredDisplayModeId = 0
                }
                window.attributes = lp
                return
            }

            val currentDisplay = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                display
            } else {
                @Suppress("DEPRECATION")
                windowManager.defaultDisplay
            }
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M && currentDisplay != null) {
                val curMode = currentDisplay.mode
                val sameSizeModes = currentDisplay.supportedModes.filter {
                    it.physicalWidth == curMode.physicalWidth &&
                        it.physicalHeight == curMode.physicalHeight
                }
                val candidates = if (sameSizeModes.isNotEmpty()) {
                    sameSizeModes
                } else {
                    currentDisplay.supportedModes.toList()
                }
                val desired = targetFps.toFloat()
                // Prefer the lowest mode >= desired (exact cadence match, e.g. 120Hz for 120fps);
                // otherwise pick the highest available refresh mode (e.g. 144Hz for 144/240fps).
                val bestMode = candidates
                    .filter { it.refreshRate >= desired - 0.5f }
                    .minByOrNull { it.refreshRate }
                    ?: candidates.maxByOrNull { it.refreshRate }
                if (bestMode != null) {
                    lp.preferredDisplayModeId = bestMode.modeId
                    lp.preferredRefreshRate = bestMode.refreshRate
                    window.attributes = lp
                    return
                }
            }
            lp.preferredRefreshRate = targetFps.toFloat()
            window.attributes = lp
        } catch (_: Exception) {
        }
    }

    private fun setImmersiveSystemBars(enabled: Boolean) {
        val controller = WindowCompat.getInsetsController(window, window.decorView)
        if (enabled) {
            controller.systemBarsBehavior =
                WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            controller.hide(WindowInsetsCompat.Type.systemBars())
            setLowLatencyWifiLock(true)
        } else {
            controller.show(WindowInsetsCompat.Type.systemBars())
            setLowLatencyWifiLock(false)
        }
    }

    @Suppress("DEPRECATION")
    private fun setLowLatencyWifiLock(enabled: Boolean) {
        try {
            if (enabled) {
                if (lowLatencyWifiLock == null) {
                    val wm = applicationContext.getSystemService(Context.WIFI_SERVICE) as? WifiManager
                    if (wm != null) {
                        val mode = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                            WifiManager.WIFI_MODE_FULL_LOW_LATENCY
                        } else {
                            WifiManager.WIFI_MODE_FULL_HIGH_PERF
                        }
                        lowLatencyWifiLock = wm.createWifiLock(mode, "Osmium:LowLatencyStream").apply {
                            setReferenceCounted(false)
                        }
                    }
                }
                if (lowLatencyWifiLock?.isHeld == false) {
                    lowLatencyWifiLock?.acquire()
                }
            } else {
                if (lowLatencyWifiLock?.isHeld == true) {
                    lowLatencyWifiLock?.release()
                }
            }
        } catch (_: Exception) {
        }
    }

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        if (ExternalKeyboardBridge.wasRecentlyIntercepted(event)) {
            return true
        }
        if (ExternalKeyboardBridge.handleActivityKeyEventFallback(event)) {
            return true
        }
        if (inputBridge.handleGamepadKeyEvent(event)) {
            return true
        }
        return super.dispatchKeyEvent(event)
    }

    override fun dispatchKeyShortcutEvent(event: KeyEvent): Boolean {
        if (ExternalKeyboardBridge.wasRecentlyIntercepted(event)) {
            return true
        }
        if (ExternalKeyboardBridge.handleActivityKeyEventFallback(event)) {
            return true
        }
        return super.dispatchKeyShortcutEvent(event)
    }

    override fun dispatchGenericMotionEvent(event: MotionEvent): Boolean {
        if (inputBridge.handleGamepadMotionEvent(event)) {
            return true
        }
        return super.dispatchGenericMotionEvent(event)
    }

    private fun compressAvatarToDataUri(rawBytes: ByteArray): String? {
        return try {
            val orientation = try {
                ExifInterface(ByteArrayInputStream(rawBytes)).getAttributeInt(
                    ExifInterface.TAG_ORIENTATION,
                    ExifInterface.ORIENTATION_NORMAL
                )
            } catch (_: Exception) {
                ExifInterface.ORIENTATION_NORMAL
            }

            val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
            BitmapFactory.decodeByteArray(rawBytes, 0, rawBytes.size, bounds)
            if (bounds.outWidth <= 0 || bounds.outHeight <= 0) return null

            var sampleSize = 1
            val minSide = min(bounds.outWidth, bounds.outHeight)
            while (minSide / (sampleSize * 2) >= 256) {
                sampleSize *= 2
            }

            val decodeOpts = BitmapFactory.Options().apply { inSampleSize = sampleSize }
            var decoded = BitmapFactory.decodeByteArray(rawBytes, 0, rawBytes.size, decodeOpts)
                ?: return null

            val matrix = Matrix()
            when (orientation) {
                ExifInterface.ORIENTATION_ROTATE_90 -> matrix.postRotate(90f)
                ExifInterface.ORIENTATION_ROTATE_180 -> matrix.postRotate(180f)
                ExifInterface.ORIENTATION_ROTATE_270 -> matrix.postRotate(270f)
                ExifInterface.ORIENTATION_FLIP_HORIZONTAL -> matrix.preScale(-1f, 1f)
                ExifInterface.ORIENTATION_FLIP_VERTICAL -> matrix.preScale(1f, -1f)
                ExifInterface.ORIENTATION_TRANSPOSE -> {
                    matrix.postRotate(90f)
                    matrix.preScale(-1f, 1f)
                }
                ExifInterface.ORIENTATION_TRANSVERSE -> {
                    matrix.postRotate(270f)
                    matrix.preScale(-1f, 1f)
                }
            }
            if (!matrix.isIdentity) {
                val oriented = Bitmap.createBitmap(
                    decoded,
                    0,
                    0,
                    decoded.width,
                    decoded.height,
                    matrix,
                    true
                )
                if (oriented != decoded) {
                    decoded.recycle()
                    decoded = oriented
                }
            }

            val side = min(decoded.width, decoded.height)
            val cropX = (decoded.width - side) / 2
            val cropY = (decoded.height - side) / 2
            val cropped = Bitmap.createBitmap(decoded, cropX, cropY, side, side)
            if (cropped != decoded) decoded.recycle()

            var scaled = Bitmap.createScaledBitmap(cropped, 128, 128, true)
            if (scaled != cropped) cropped.recycle()

            val targetMaxBytes = 48 * 1024
            val hardMaxBytes = 64 * 1024
            val out = ByteArrayOutputStream()
            var quality = 90
            while (quality >= 30) {
                out.reset()
                scaled.compress(Bitmap.CompressFormat.JPEG, quality, out)
                if (out.size() <= targetMaxBytes) break
                quality -= 8
            }

            if (out.size() > hardMaxBytes) {
                val smaller = Bitmap.createScaledBitmap(scaled, 96, 96, true)
                if (smaller != scaled) {
                    scaled.recycle()
                    scaled = smaller
                }
                out.reset()
                scaled.compress(Bitmap.CompressFormat.JPEG, 70, out)
            }

            scaled.recycle()
            val bytes = out.toByteArray()
            if (bytes.isEmpty() || bytes.size > hardMaxBytes) return null
            "data:image/jpeg;base64," + Base64.encodeToString(bytes, Base64.NO_WRAP)
        } catch (_: Exception) {
            null
        }
    }

    @Deprecated("Deprecated in Java")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        if (requestCode == reqPickRemoteDrive) {
            val cb = pendingDrivePickResult
            pendingDrivePickResult = null
            val uri = if (resultCode == RESULT_OK) data?.data else null
            if (uri == null) {
                cb?.success(null)
            } else {
                avatarExecutor.execute {
                    val info = remoteDriveProvider.savePickedTree(uri)
                    runOnUiThread { cb?.success(info) }
                }
            }
            return
        }
        @Suppress("DEPRECATION")
        super.onActivityResult(requestCode, resultCode, data)
    }

    override fun onDestroy() {
        RemoteSessionForegroundService.setActive(this, false)
        pendingDrivePickResult?.success(null)
        pendingDrivePickResult = null
        remoteDriveProvider.dispose()
        ExternalKeyboardBridge.setSessionInterceptActive(false)
        ExternalKeyboardBridge.setActivityResumed(false)
        ExternalKeyboardBridge.attachInputBridge(null)
        chatAudioBridge.destroy()
        setLowLatencyWifiLock(false)
        lowLatencyWifiLock = null
        try {
            val cb = networkCallback
            networkCallback = null
            if (cb != null) {
                val cm = getSystemService(Context.CONNECTIVITY_SERVICE) as? ConnectivityManager
                cm?.unregisterNetworkCallback(cb)
            }
        } catch (_: Exception) {
        }
        avatarExecutor.shutdownNow()
        surfaceBridge?.destroySurface()
        super.onDestroy()
    }
}
