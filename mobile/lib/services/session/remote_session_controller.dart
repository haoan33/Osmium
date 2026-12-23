
import 'dart:async';
import 'dart:convert';
import 'dart:ffi';
import 'dart:io';
import 'dart:isolate';
import 'dart:math';
import 'dart:typed_data';

import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:permission_handler/permission_handler.dart';
import 'package:wakelock_plus/wakelock_plus.dart';

import '../../core/constants/osmium_constants.dart';
import '../../core/models/account_models.dart';
import '../../core/models/device_identity.dart';
import '../../core/models/host_status.dart';
import '../../core/models/osmium_settings.dart';
import '../../core/models/remote_session_profile.dart';
import '../engine/osmium_engine.dart';
import '../engine/platform_bridge.dart';
import '../signaling/signaling_client.dart';
import 'aux_channel.dart';
import 'community_relay_connection.dart';
import 'remote_chat_service.dart';

enum SessionPhase {
  idle,
  requesting,
  authenticating,
  negotiatingTransport,
  connectingRelay,
  startingStream,
  streaming,
  ended,
  failed,
}

class SessionConnectRequest {
  const SessionConnectRequest({
    required this.targetDeviceId,
    required this.targetDeviceName,
    this.accessCode = '',
    this.sameAccount = false,
    this.viewOnly = false,
    this.extendedDisplay = false,
    this.extendedDisplayWidth = 0,
    this.extendedDisplayHeight = 0,
    this.extendedDisplayRefreshRate = 0,
    this.extendedDisplayInviteId = '',
    this.routePlanOverride,
  });

  final String targetDeviceId;
  final String targetDeviceName;
  final String accessCode;
  final bool sameAccount;
  final bool viewOnly;
  final bool extendedDisplay;
  final int extendedDisplayWidth;
  final int extendedDisplayHeight;
  final int extendedDisplayRefreshRate;
  final String extendedDisplayInviteId;
  final List<ConnectionRouteMode>? routePlanOverride;

  SessionConnectRequest copyWith({
    List<ConnectionRouteMode>? routePlanOverride,
    bool clearRoutePlanOverride = false,
  }) => SessionConnectRequest(
    targetDeviceId: targetDeviceId,
    targetDeviceName: targetDeviceName,
    accessCode: accessCode,
    sameAccount: sameAccount,
    viewOnly: viewOnly,
    extendedDisplay: extendedDisplay,
    extendedDisplayWidth: extendedDisplayWidth,
    extendedDisplayHeight: extendedDisplayHeight,
    extendedDisplayRefreshRate: extendedDisplayRefreshRate,
    extendedDisplayInviteId: extendedDisplayInviteId,
    routePlanOverride: clearRoutePlanOverride
        ? null
        : (routePlanOverride ?? this.routePlanOverride),
  );
}

/// Runs one FFI call that owns a native transport. Production defers it to a
/// worker isolate; tests run it inline against a fake engine.
typedef TransportOpRunner = Future<T> Function<T>(
  int transportAddr,
  FutureOr<T> Function() op,
);

/// Runs a transport-independent FFI call (STUN gather / socket bind).
typedef EngineOpRunner = Future<T> Function<T>(FutureOr<T> Function() op);

Future<T> _defaultTransportOpRunner<T>(
  int transportAddr,
  FutureOr<T> Function() op,
) => Isolate.run(op);

Future<T> _defaultEngineOpRunner<T>(FutureOr<T> Function() op) =>
    Isolate.run(op);

// Isolate.run copies the closure's entire captured context. A closure created
// inside `_connect` drags along its completers and subscriptions, which are
// unsendable, so worker-isolate ops are built here and capture only arguments.
(int, String)? Function() _createTransportOp(
  OsmiumEngine Function() engineFactory,
  String? stunHost,
  int stunPort,
) => () {
  final created = engineFactory().createTransport(
    stunHost: stunHost,
    stunPort: stunPort,
  );
  if (created == null) return null;
  return (created.handle.address, created.candidatesJson);
};

(int, String)? Function() _createLocalTransportOp(
  OsmiumEngine Function() engineFactory,
) => () {
  final created = engineFactory().createLocalTransport();
  if (created == null) return null;
  return (created.handle.address, created.candidatesJson);
};

(bool, int, String) Function() _connectPeerOp(
  OsmiumEngine Function() engineFactory,
  int transportAddr,
  Uint8List sessionToken,
  String peerCandidatesJson,
  int timeoutMs,
) => () {
  final res = engineFactory().connectPeerP2P(
    transport: Pointer<Void>.fromAddress(transportAddr),
    sessionToken16: sessionToken,
    peerCandidatesJson: peerCandidatesJson,
    timeoutMs: timeoutMs,
  );
  return (res.success, res.route, res.endpoint);
};

String? Function() _refreshCandidatesOp(
  OsmiumEngine Function() engineFactory,
  int transportAddr,
  String? stunHost,
  int stunPort,
) => () {
  return engineFactory().refreshTransportCandidates(
    transport: Pointer<Void>.fromAddress(transportAddr),
    stunHost: stunHost,
    stunPort: stunPort,
  );
};

(int, String) Function() _authenticateOp(
  OsmiumEngine Function() engineFactory,
  int transportAddr,
  Uint8List authTag,
  OsmiumSettings settings,
  int timeoutMs,
) =>
    () => engineFactory().authenticateClient(
      transport: Pointer<Void>.fromAddress(transportAddr),
      authTag32: authTag,
      settings: settings,
      timeoutMs: timeoutMs,
    );

/// Shows the security captcha for a connect challenge; resolves true once the
/// server marked it solved.
typedef ConnectCaptchaSolver = Future<bool> Function(
  AccountChallengeInfo challenge,
);

const String _accountRequiredText = '仅已登录且状态正常的账户可发起远程控制，被控无需登录';
const String _captchaRequiredText = '当日远控次数已达安全验证阈值，请先完成人机验证';

/// Mirrors Windows `P2PCoordinator.FormatReject` (zh-CN strings).
String formatConnectReject(ConnectRejectEvent rej) {
  switch (int.tryParse(rej.code.trim())) {
    case OsmiumErrorCode.accountAuthRequired:
      return _accountRequiredText;
    case OsmiumErrorCode.accountLocked:
      return '该账户当前处于安全锁定状态，请先解锁';
    case OsmiumErrorCode.blacklistedByHost:
      return '被控端账户已将您拉黑，无法发起远程控制';
    case OsmiumErrorCode.captchaRequired:
      return _captchaRequiredText;
    case OsmiumErrorCode.connectCooldown:
      final waitSeconds = max(1, (max(1000, rej.cooldownMs) / 1000).ceil());
      return '操作过于频繁，请等待$waitSeconds秒后再试';
    case OsmiumErrorCode.deviceOffline:
      return '目标设备当前不在线';
    case OsmiumErrorCode.remoteDisabled:
      return '目标设备已关闭允许远程控制';
    case OsmiumErrorCode.selfConnect:
      return '不能连接本机自身';
    case OsmiumErrorCode.rateLimited:
      return '请求过于频繁，请稍后再试';
  }

  // Host-originated string codes; the host sends English reasons.
  switch (rej.code.trim().toUpperCase()) {
    case 'REMOTE_DISABLED':
      return '目标设备已关闭允许远程控制';
    case 'ENCRYPTION_MISMATCH':
      return '加密传输设置不一致，需被控端与主控端同时开启或关闭';
    case 'INVALID_ACCESS_CODE':
      return '远控代码不正确，对方拒绝接入';
    case 'HOST_BUSY':
      return '目标设备正在被其他设备远程控制';
    case 'USER_DECLINED':
      return '对方已拒绝本次连接';
    case 'VIRTUAL_DISPLAY_DRIVER_UNAVAILABLE':
      return '电脑端尚未安装虚拟扩展显示器驱动，请在电脑端安装后重试';
    case 'VIRTUAL_DISPLAY_PLUG_FAILED':
      return '电脑端创建虚拟扩展显示器失败，请重试';
    case 'EXTENDED_DISPLAY_SAME_ACCOUNT_REQUIRED':
      return '无线扩展显示器仅支持同一账号下的设备使用';
    case 'EXTENDED_DISPLAY_UNSUPPORTED_PLATFORM':
      return '目标设备不支持无线扩展显示器功能（仅支持 Windows 电脑）';
    case 'HOST_START_FAILED':
      return '电脑端启动扩展屏幕串流失败';
  }

  if (rej.reason.trim().isNotEmpty) return rej.reason.trim();
  return rej.code.trim().isEmpty ? '目标主机拒绝连接' : '连接被拒绝 - ${rej.code.trim()}';
}

class RemoteSessionController extends ChangeNotifier {
  RemoteSessionController({
    required this.engine,
    required this.platformBridge,
    required this.signaling,
    required OsmiumSettings initialSettings,
    RemoteSessionProfile? profile,
    this.onProfileChanged,
    this.solveCaptcha,
    this.refreshAuthToken,
    this.onDesktopWallpaperReceived,
    OsmiumEngine Function()? isolateEngineFactory,
    TransportOpRunner? transportOpRunner,
    EngineOpRunner? engineOpRunner,
  }) : _settings = initialSettings,
       profile = profile ?? RemoteSessionProfile(),
       _isolateEngineFactory = isolateEngineFactory ?? OsmiumEngine.new,
       _transportOpRunner = transportOpRunner ?? _defaultTransportOpRunner,
       _engineOpRunner = engineOpRunner ?? _defaultEngineOpRunner {
    chatService = RemoteChatService(
      engine: engine,
      signaling: signaling,
      initialEnabledLocally: initialSettings.enableRemoteChat,
      isConservativeNatPunch: () => _settings.conservativeNatPunch,
    );
  }

  final OsmiumEngine engine;
  final PlatformBridge platformBridge;
  final SignalingClient signaling;
  late final RemoteChatService chatService;

  final ConnectCaptchaSolver? solveCaptcha;
  final Future<String?> Function()? refreshAuthToken;
  final void Function(String deviceId, Uint8List wallpaperBytes)?
  onDesktopWallpaperReceived;
  final OsmiumEngine Function() _isolateEngineFactory;
  final TransportOpRunner _transportOpRunner;
  final EngineOpRunner _engineOpRunner;

  OsmiumSettings _settings;
  OsmiumSettings get settings => _settings;

  /// Choices from earlier sessions with this host; updated as the user changes them.
  final RemoteSessionProfile profile;
  final void Function(RemoteSessionProfile profile)? onProfileChanged;
  bool _profileRestored = false;

  void _saveProfile() => onProfileChanged?.call(profile);

  SessionPhase _phase = SessionPhase.idle;
  SessionPhase get phase => _phase;

  String _statusText = '';
  String get statusText => _statusText;

  String? _errorMessage;
  String? get errorMessage => _errorMessage;

  AccountChallengeInfo? _pendingCaptcha;
  AccountChallengeInfo? get pendingCaptcha => _pendingCaptcha;

  SessionConnectRequest? _request;
  SessionConnectRequest? get request => _request;
  bool get isExtendedDisplay =>
      _request?.extendedDisplay == true || _hostStatus.extendedDisplay;

  static ({int width, int height, int refreshRate})
  resolveNativeExtendedDisplaySpec() {
    try {
      final views = PlatformDispatcher.instance.views;
      if (views.isNotEmpty) {
        final view = views.first;
        final phys = view.physicalSize;
        final rawW = phys.width.round();
        final rawH = phys.height.round();
        if (rawW > 0 && rawH > 0) {
          final w = max(rawW, rawH).clamp(320, 7680) & ~1;
          final h = min(rawW, rawH).clamp(320, 4320) & ~1;
          final rawHz = view.display.refreshRate.round();
          final hz = (rawHz > 0 ? rawHz : 60).clamp(30, 144);
          return (width: w, height: h, refreshRate: hz);
        }
      }
    } catch (_) {}
    return (width: 1920, height: 1080, refreshRate: 60);
  }

  static ({int width, int height}) normalizeClientViewportResolution(
    double rawWidthPx,
    double rawHeightPx,
  ) {
    if (!rawWidthPx.isFinite ||
        !rawHeightPx.isFinite ||
        rawWidthPx < 100 ||
        rawHeightPx < 100) {
      return (width: 1920, height: 1080);
    }
    var w = rawWidthPx;
    var h = rawHeightPx;
    const maxDim = 3840.0;
    const maxPixels = 3840.0 * 2160.0;
    final longest = max(w, h);
    if (longest > maxDim) {
      final s = maxDim / longest;
      w *= s;
      h *= s;
    }
    final pixels = w * h;
    if (pixels > maxPixels) {
      final s = sqrt(maxPixels / pixels);
      w *= s;
      h *= s;
    }
    final outW = (w.round().clamp(480, 3840)) & ~1;
    final outH = (h.round().clamp(480, 3840)) & ~1;
    return (width: max(480, outW), height: max(480, outH));
  }

  /// Returns the full physical screen resolution of the device (excluding any
  /// side rail / menu bar / system insets) so folding or unfolding the session
  /// rail never triggers resolution switches.
  static ({int width, int height}) resolveFullScreenClientResolution({
    bool portrait = false,
  }) {
    try {
      final views = PlatformDispatcher.instance.views;
      if (views.isNotEmpty) {
        final view = views.first;
        // Prefer full hardware display size; fall back to view.physicalSize.
        final displaySize = view.display.size;
        final raw = (displaySize.width > 0 && displaySize.height > 0)
            ? displaySize
            : view.physicalSize;
        if (raw.width > 0 && raw.height > 0) {
          final longSide = max(raw.width, raw.height);
          final shortSide = min(raw.width, raw.height);
          final w = portrait ? shortSide : longSide;
          final h = portrait ? longSide : shortSide;
          return normalizeClientViewportResolution(w, h);
        }
      }
    } catch (_) {}
    return portrait ? (width: 1080, height: 1920) : (width: 1920, height: 1080);
  }

  bool _accessibilityServiceEnabled = false;
  bool get accessibilityServiceEnabled => _accessibilityServiceEnabled;
  AccessibilityKeyboardStatus _accessibilityStatus =
      const AccessibilityKeyboardStatus();
  AccessibilityKeyboardStatus get accessibilityStatus => _accessibilityStatus;
  bool _a11yInterceptActive = false;
  final Set<int> _a11yHeldVks = <int>{};
  final Map<int, ({bool isDown, int atMs})> _recentA11yKeys =
      <int, ({bool isDown, int atMs})>{};

  String _sessionId = '';
  String _hostName = '';
  String get hostName =>
      _hostName.isNotEmpty ? _hostName : (_request?.targetDeviceName ?? '');

  int? _textureId;
  int? get textureId => _textureId;

  int _surfaceHandleId = 0;

  SessionStatsSnapshot _stats = const SessionStatsSnapshot();
  SessionStatsSnapshot get stats => _stats;

  HostSessionStatusDto _hostStatus = const HostSessionStatusDto();
  HostSessionStatusDto get hostStatus => _hostStatus;

  HostTextFocus _textFocus = HostTextFocus.none;
  HostTextFocus get textFocus => _textFocus;
  bool _textFocusAnswered = false;
  Timer? _textFocusTimer;

  int _remoteCursorShape = 32512;
  int get remoteCursorShape => _remoteCursorShape;

  bool _audioMuted = false;
  bool get audioMuted => _audioMuted;

  bool _virtualSpeaker = false;
  bool get virtualSpeaker => _virtualSpeaker;

  bool _micEnabled = false;
  bool get micEnabled => _micEnabled;

  bool _pointerCaptureActive = false;
  double _capturedMouseRemainderX = 0;
  double _capturedMouseRemainderY = 0;
  final _pendingMouseClicks = <int, Timer>{};
  bool _pinchCtrlHeld = false;
  Timer? _pinchCtrlReleaseTimer;
  bool _appSwitchAltHeld = false;
  bool _appSwitchTabPending = false;
  bool _appSwitchEndRequested = false;
  Timer? _appSwitchSafetyTimer;
  bool get pointerCaptureActive => _pointerCaptureActive;
  VoidCallback? onExternalPointerInteraction;

  bool _viewOnly = false;
  bool get viewOnly => _viewOnly;

  /// The host granted this session view-only, so input can't be turned back on.
  bool get viewOnlyLocked => _request?.viewOnly ?? false;

  late int _orientationMode =
      profile.orientationMode ?? 2; // 0=system, 1=portrait, 2=landscape
  int get orientationMode => _orientationMode;

  AuxTransferProgressEvent? _lastTransferProgress;
  AuxTransferProgressEvent? get lastTransferProgress => _lastTransferProgress;

  String? _toastMessage;
  String? get toastMessage => _toastMessage;

  Pointer<Void>? _transportHandle;
  Pointer<Void>? _audioTransportHandle;
  Pointer<Void>? _sessionHandle;
  NativeKeyPair? _keyPair;

  CommunityRelayConnection? _videoCommunityRelay;
  CommunityRelayConnection? _audioCommunityRelay;
  final _relayBound = <int>{};
  WebSocket? _relayWs;
  Timer? _relayPumpTimer;
  Timer? _relaySilenceTimer;
  Timer? _videoRouteTimer;
  bool get _isVideoOnRelay => engine.getTransportRoute(_transportHandle) == 4;
  String _videoRelayLocation = '';
  String get videoRelayLocation => _videoRelayLocation;
  WebSocket? _audioRelayWs;
  Timer? _audioRelayPumpTimer;
  bool _audioTransportConnected = false;
  bool _audioTransportAttached = false;
  Timer? _eventPollTimer;
  Timer? _statsTimer;

  AuxTransferChannel? _auxChannel;
  StreamSubscription<NativeInputEvent>? _nativeInputSub;
  StreamSubscription<(String, String)>? _sessionEndSub;
  StreamSubscription<String>? _relayBitrateSub;
  StreamSubscription<String>? _sessionEstablishedSub;
  StreamSubscription<String>? _auxClipSub;
  StreamSubscription<List<String>>? _auxFilesSub;
  StreamSubscription<Uint8List>? _auxWallpaperSub;
  StreamSubscription<Uint8List>? _auxRemoteDriveSub;
  StreamSubscription<AuxTransferProgressEvent>? _auxProgressSub;

  bool _remoteDriveMounted = false;
  bool get remoteDriveMounted => _remoteDriveMounted;
  bool _remoteDriveBusy = false;
  bool get remoteDriveBusy => _remoteDriveBusy;
  String _remoteDriveMountPoint = '';
  String get remoteDriveMountPoint => _remoteDriveMountPoint;
  String _remoteDriveLabel = '';
  String get remoteDriveLabel => _remoteDriveLabel;
  String? _remoteDriveError;
  String? get remoteDriveError => _remoteDriveError;
  Timer? _remoteDriveMountTimer;

  bool _disposed = false;
  bool _cancelling = false;
  bool _hasReceivedFirstFrame = false;
  bool get hasReceivedFirstFrame => _hasReceivedFirstFrame;

  // `bridge_ready` reached means the host already holds a session handle for
  // us, so a failure must be reported with session_end(failed:true) or the host
  // keeps the slot reserved and rejects the retry with HOST_BUSY.
  bool _bridgeReached = false;
  bool _signalingEndSent = false;
  bool _sessionConfirmed = false;
  bool _sessionEstablished = false;
  bool _reliableAuxTransport = false;
  int _relayAttempts = 0;

  // Every connect() run gets a generation. Stale runs may finish their awaits
  // but must never mutate session state or tear down a newer session.
  int _connectEpoch = 0;

  // Native transport addresses referenced by in-flight Isolate.run FFI calls.
  // Cleanup defers destroyTransport for these addresses so a cancel cannot free
  // a transport while connectPeerP2P/authenticateClient is still using it.
  final Set<int> _nativeOpsInFlight = <int>{};
  final Map<int, Pointer<Void>> _deferredTransportDestroy =
      <int, Pointer<Void>>{};

  bool _isStale(int epoch) =>
      _disposed || epoch != _connectEpoch || _cancelling;

  Future<T> _runTransportOp<T>(
    int transportAddr,
    FutureOr<T> Function() op,
  ) async {
    _nativeOpsInFlight.add(transportAddr);
    try {
      return await _transportOpRunner<T>(transportAddr, op);
    } finally {
      _nativeOpsInFlight.remove(transportAddr);
      final deferred = _deferredTransportDestroy.remove(transportAddr);
      if (deferred != null) {
        engine.destroyTransport(deferred);
      }
    }
  }

  void clearToast() {
    if (_toastMessage != null) {
      _toastMessage = null;
      notifyListeners();
    }
  }

  void showToast(String message) => _emitToast(message);

  void _emitToast(String msg) {
    _toastMessage = msg;
    notifyListeners();
  }

  void _setPhase(SessionPhase next, String label) {
    if (_disposed) return;
    _phase = next;
    _statusText = label;
    notifyListeners();
  }

  Future<void> connect(SessionConnectRequest req, {required String ltoken}) =>
      _connect(req, ltoken: ltoken, captchaRetried: false, authRetried: false);

  Future<void> reconnectWithRoutePlan(
    List<ConnectionRouteMode>? routePlan, {
    required String ltoken,
  }) async {
    final prevReq = _request;
    if (prevReq == null) return;
    final nextReq = prevReq.copyWith(
      routePlanOverride: routePlan,
      clearRoutePlanOverride: routePlan == null,
    );
    await disconnect(notifySignaling: true, resetState: false);
    if (_disposed) return;
    _setPhase(SessionPhase.requesting, '正在切换连接方式');
    final waitMs = max(1150, signaling.remainingConnectCooldownMs + 120);
    await Future<void>.delayed(Duration(milliseconds: waitMs));
    if (_disposed) return;
    await _connect(
      nextReq,
      ltoken: ltoken,
      captchaRetried: false,
      authRetried: false,
      allowBusyRetry: true,
      allowCooldownRetry: true,
    );
  }

  static (int allowedMask, int lanRank, int v6Rank, int v4Rank)
  _computeRoutePreference(List<ConnectionRouteMode> plan) {
    var mask = 0;
    var lanRank = 99;
    var v6Rank = 99;
    var v4Rank = 99;
    var directOrder = 1;
    for (final mode in plan) {
      switch (mode) {
        case ConnectionRouteMode.lan:
          mask |= 1 << 1;
          if (lanRank == 99) lanRank = directOrder++;
          break;
        case ConnectionRouteMode.ipv6:
          mask |= 1 << 2;
          if (v6Rank == 99) v6Rank = directOrder++;
          break;
        case ConnectionRouteMode.ipv4:
          mask |= 1 << 3;
          if (v4Rank == 99) v4Rank = directOrder++;
          break;
        case ConnectionRouteMode.relay:
          break;
      }
    }
    return (mask, lanRank, v6Rank, v4Rank);
  }

  static int _classifyCandidateRoute(String ip, String type) {
    final t = type.trim().toLowerCase();
    if (t == 'lan4' || t == 'lan6' || t == 'loopback') return 1;
    if (ip.contains(':')) {
      final lower = ip.trim().toLowerCase();
      if (lower.startsWith('fe80:') ||
          lower.startsWith('fc') ||
          lower.startsWith('fd')) {
        return 1;
      }
      return 2;
    }
    if (ip.isEmpty) return 0;
    return 3;
  }

  static String _withCustomRelayMarker(String jsonStr, bool enabled) {
    if (!enabled) return jsonStr;
    final trimmed = jsonStr.trim();
    final list = <dynamic>[];
    if (trimmed.isNotEmpty && trimmed != '[]') {
      try {
        final decoded = jsonDecode(trimmed);
        if (decoded is List) {
          for (final item in decoded) {
            if (item is Map &&
                (item['type'] ?? '').toString().toLowerCase() ==
                    OsmiumConstants.customRelayMarkerType) {
              continue;
            }
            list.add(item);
          }
        }
      } catch (_) {}
    }
    list.add({
      'ip': OsmiumConstants.customAliyunRelayHost,
      'port': OsmiumConstants.customAliyunRelayPort,
      'type': OsmiumConstants.customRelayMarkerType,
    });
    return jsonEncode(list);
  }

  static String _filterCandidatesJson(String jsonStr, int allowedMask) {
    final trimmed = jsonStr.trim();
    if ((allowedMask & 0x0E) == 0) return '[]';
    if ((allowedMask & 0x0E) == 0x0E || trimmed.isEmpty || trimmed == '[]') {
      return jsonStr;
    }
    try {
      final decoded = jsonDecode(trimmed);
      if (decoded is! List) return jsonStr;
      final filtered = decoded.where((item) {
        if (item is! Map) return false;
        final route = _classifyCandidateRoute(
          (item['ip'] ?? '').toString(),
          (item['type'] ?? '').toString(),
        );
        return route > 0 && (allowedMask & (1 << route)) != 0;
      }).toList();
      return jsonEncode(filtered);
    } catch (_) {
      return jsonStr;
    }
  }

  Future<void> _connect(
    SessionConnectRequest req, {
    required String ltoken,
    required bool captchaRetried,
    bool authRetried = false,
    bool allowBusyRetry = false,
    bool allowCooldownRetry = false,
  }) async {
    if (_phase != SessionPhase.idle ||
        _transportHandle != null ||
        _audioTransportHandle != null ||
        _sessionHandle != null ||
        _relayWs != null ||
        _audioRelayWs != null ||
        _textureId != null) {
      await disconnect(notifySignaling: false, resetState: false);
    }

    final epoch = ++_connectEpoch;
    final useCustomAliyunRelay =
        _settings.useCustomAliyunRelay || _settings.isUsingPrivateServer;
    final routePlan = req.routePlanOverride ?? _settings.effectiveConnectionPlan;
    final (allowedRouteMask, lanRank, v6Rank, v4Rank) = _computeRoutePreference(
      routePlan,
    );
    final allowRelay = routePlan.contains(ConnectionRouteMode.relay);
    final hasDirectRoute = (allowedRouteMask & 0x0E) != 0;
    final relayOnly = !hasDirectRoute;
    final relayFirst =
        routePlan.isNotEmpty && routePlan.first == ConnectionRouteMode.relay;
    final allowBackgroundUpgrade = hasDirectRoute && allowRelay && !relayFirst;
    final needsWanStun = (allowedRouteMask & ((1 << 2) | (1 << 3))) != 0;
    _cancelling = false;
    _request = req;
    _hostName = req.targetDeviceName;
    _viewOnly = req.viewOnly;
    _errorMessage = null;
    _pendingCaptcha = null;
    _hasReceivedFirstFrame = false;
    _profileRestored = false;
    _bridgeReached = false;
    _signalingEndSent = false;
    _sessionConfirmed = false;
    _sessionEstablished = false;
    _reliableAuxTransport = false;
    _relayAttempts = 0;
    _audioTransportConnected = false;
    _audioTransportAttached = false;

    bool aborted() => _isStale(epoch);

    if (!engine.isAvailable) {
      _fail('原生引擎库加载失败，仅支持Android设备运行');
      return;
    }

    final ready = await signaling.ensureConnectedAndResponsive(
      timeout: const Duration(seconds: 7),
    );
    if (aborted()) return;
    if (!ready || signaling.state != SignalingConnectionState.connected) {
      _fail('信令服务未连接，请检查网络后重试');
      return;
    }

    if (ltoken.trim().isEmpty) {
      if (!authRetried && refreshAuthToken != null) {
        await _retryAfterAuthRefresh(req, captchaRetried, epoch);
        return;
      }
      _fail(_accountRequiredText);
      return;
    }

    unawaited(WakelockPlus.enable().catchError((_) {}));
    unawaited(platformBridge.setImmersiveMode(true));
    unawaited(platformBridge.setPreferredRefreshRate(_settings.desiredFps));

    // Generate 16-byte session token & uppercase hex sessionId (matches Osmium C# Convert.ToHexString)
    final rng = Random.secure();
    final sessionToken = Uint8List.fromList(
      List<int>.generate(16, (_) => rng.nextInt(256)),
    );
    final audioSessionToken = Uint8List.fromList(sessionToken);
    audioSessionToken[15] ^= 0xA5;
    final sid = sessionToken
        .map((b) => b.toRadixString(16).padLeft(2, '0'))
        .join()
        .toUpperCase();
    _sessionId = sid;

    _setPhase(SessionPhase.requesting, '正在联络目标主机');

    // Step 1: Generate ephemeral ECDH P-256 keypair
    _keyPair = engine.generateKeyPair();
    if (_keyPair == null) {
      _fail('密钥生成失败');
      return;
    }

    // Set up signaling listeners scoped to this run's sessionId.
    final challengeComp = Completer<ConnectChallengeEvent>();
    final bridgeComp = Completer<BridgeReadyEvent>();
    final relayFallbackComp = Completer<RelayFallbackEvent>();
    final rejectComp = Completer<ConnectRejectEvent>();
    final wsLostComp = Completer<void>();

    final subs = <StreamSubscription<dynamic>>[
      signaling.stateStream.listen((s) {
        if (s != SignalingConnectionState.connected && !wsLostComp.isCompleted) {
          wsLostComp.complete();
        }
      }),
      signaling.challengeStream.listen((e) {
        if (e.sessionId == sid && !challengeComp.isCompleted) {
          challengeComp.complete(e);
        }
      }),
      signaling.bridgeReadyStream.listen((e) {
        if (e.sessionId == sid && !bridgeComp.isCompleted) {
          bridgeComp.complete(e);
        }
      }),
      signaling.candidateTrickleStream.listen((e) {
        if (e.sessionId != sid || aborted() || relayOnly) return;
        final trimmed = e.candidateJson.trim();
        if (trimmed.isEmpty) return;
        final ptr = e.channel == 'audio'
            ? _audioTransportHandle
            : _transportHandle;
        if (ptr == null || ptr.address == 0) return;
        try {
          engine.addTransportPeerCandidates(
            transport: ptr,
            candidatesJson: trimmed,
          );
        } catch (_) {}
      }),
      signaling.relayFallbackStream.listen((e) {
        if (e.sessionId == sid &&
            e.channel != 'audio' &&
            !relayFallbackComp.isCompleted) {
          relayFallbackComp.complete(e);
        }
      }),
      signaling.rejectStream.listen((e) {
        if (e.sessionId == sid && !rejectComp.isCompleted) {
          rejectComp.complete(e);
        }
      }),
    ];

    AccountChallengeInfo? captchaToSolve;
    bool authRetryNeeded = false;
    bool hostBusyRetryNeeded = false;
    int cooldownRetryWaitMs = 0;

    Future<T?> awaitOrReject<T>(
      Future<T> target,
      Duration timeout, {
      bool allowCaptchaRetry = false,
      bool allowAuthRetry = false,
    }) async {
      final result = await Future.any<Object?>([
        target,
        rejectComp.future,
        wsLostComp.future.then((_) => const _SignalingLostSentinel()),
        Future<Object?>.delayed(timeout, () => const _TimeoutSentinel()),
      ]);
      if (aborted()) return null;
      if (result is _SignalingLostSentinel) {
        _fail('信令连接已断开，请重试');
        return null;
      }
      if (result is ConnectRejectEvent) {
        final numericCode = int.tryParse(result.code.trim());
        if (allowBusyRetry && result.code.trim() == 'HOST_BUSY') {
          hostBusyRetryNeeded = true;
          return null;
        }
        if (allowCooldownRetry &&
            numericCode == OsmiumErrorCode.connectCooldown) {
          cooldownRetryWaitMs = max(350, min(result.cooldownMs + 150, 5000));
          return null;
        }
        if (allowAuthRetry &&
            !authRetried &&
            refreshAuthToken != null &&
            numericCode == OsmiumErrorCode.accountAuthRequired) {
          authRetryNeeded = true;
          return null;
        }
        final challenge = result.challenge;
        if (allowCaptchaRetry &&
            !captchaRetried &&
            challenge != null &&
            solveCaptcha != null &&
            numericCode == OsmiumErrorCode.captchaRequired) {
          captchaToSolve = challenge;
          return null;
        }
        _pendingCaptcha = challenge;
        _fail(formatConnectReject(result));
        return null;
      }
      if (result is _TimeoutSentinel) {
        _fail('连接超时，请确认目标设备在线');
        return null;
      }
      return result as T;
    }

    Timer? bridgeRetry;
    Future<(int, String)?>? preTransportFuture;
    Future<(int, String)?>? preAudioTransportFuture;
    Future<NativeSurfaceInfo?>? preSurfaceFuture;
    try {
      final engineFactory = _isolateEngineFactory;
      engine.setNatPunchConservative(_settings.conservativeNatPunch);
      final preStunHost = needsWanStun ? signaling.advertisedStunHost : null;
      final preStunPort = needsWanStun ? signaling.advertisedStunPort : 0;

      final nativeExtSpec = req.extendedDisplay
          ? resolveNativeExtendedDisplaySpec()
          : null;
      final extWidth = req.extendedDisplay
          ? ((req.extendedDisplayWidth > 0
                    ? req.extendedDisplayWidth
                    : nativeExtSpec!.width)
                .clamp(320, 7680) &
              ~1)
          : 0;
      final extHeight = req.extendedDisplay
          ? ((req.extendedDisplayHeight > 0
                    ? req.extendedDisplayHeight
                    : nativeExtSpec!.height)
                .clamp(320, 4320) &
              ~1)
          : 0;
      final extRefreshHz = req.extendedDisplay
          ? (req.extendedDisplayRefreshRate > 0
                  ? req.extendedDisplayRefreshRate
                  : nativeExtSpec!.refreshRate)
              .clamp(30, 144)
          : 0;
      final effectiveSettings = req.extendedDisplay
          ? _settings.copyWith(
              desiredWidth: extWidth,
              desiredHeight: extHeight,
              desiredFps: extRefreshHz,
            )
          : _settings;

      preTransportFuture = _engineOpRunner<(int, String)?>(
        _createTransportOp(engineFactory, preStunHost, preStunPort),
      );
      if (!req.extendedDisplay) {
        preAudioTransportFuture = _engineOpRunner<(int, String)?>(
          _createTransportOp(engineFactory, preStunHost, preStunPort),
        );
      }

      final encrypted = signaling.encryptionRequired || _settings.enableEncryption;
      final reqSent = signaling.sendConnectRequest(
        sessionId: sid,
        targetDeviceId: req.targetDeviceId,
        clientPublicKeyBase64: _keyPair!.publicKeyBase64,
        enableEncryption: encrypted,
        ltoken: ltoken,
        sameAccountConnect: req.sameAccount || req.extendedDisplay,
        viewOnly: req.viewOnly,
        extendedDisplay: req.extendedDisplay,
        extendedDisplaySpec: req.extendedDisplay
            ? <String, dynamic>{
                'width': extWidth,
                'height': extHeight,
                'refreshRate': extRefreshHz,
                if (req.extendedDisplayInviteId.isNotEmpty)
                  'inviteId': req.extendedDisplayInviteId,
              }
            : null,
      );
      if (!reqSent) {
        _fail('信令连接已断开，请重试');
        return;
      }

      final challenge = await awaitOrReject(
        challengeComp.future,
        const Duration(seconds: 20),
        allowCaptchaRetry: true,
        allowAuthRetry: true,
      );
      if (aborted()) return;
      if (hostBusyRetryNeeded) {
        await Future<void>.delayed(const Duration(milliseconds: 550));
        if (_isStale(epoch)) return;
        await _connect(
          req,
          ltoken: ltoken,
          captchaRetried: captchaRetried,
          authRetried: authRetried,
          allowBusyRetry: false,
          allowCooldownRetry: allowCooldownRetry,
        );
        return;
      }
      if (cooldownRetryWaitMs > 0) {
        _setPhase(SessionPhase.requesting, '正在等待重连冷却');
        await Future<void>.delayed(Duration(milliseconds: cooldownRetryWaitMs));
        if (_isStale(epoch)) return;
        await _connect(
          req,
          ltoken: ltoken,
          captchaRetried: captchaRetried,
          authRetried: authRetried,
          allowBusyRetry: allowBusyRetry,
          allowCooldownRetry: false,
        );
        return;
      }
      if (authRetryNeeded) {
        await _retryAfterAuthRefresh(req, captchaRetried, epoch);
        return;
      }
      final captcha = captchaToSolve;
      if (captcha != null) {
        await _retryAfterCaptcha(req, ltoken, captcha, authRetried, epoch);
        return;
      }
      if (challenge == null) return;
      if (challenge.hostName.isNotEmpty) {
        _hostName = challenge.hostName;
      }

      // Windows rejects any host/controller encryption mismatch before ECDH.
      if (challenge.enableEncryption != encrypted) {
        _fail('加密设置不一致：主机和控制器必须同时启用或关闭加密传输');
        return;
      }

      // Step 4: Derive ECDH + HKDF-SHA256 AES key & HMAC auth tag
      _setPhase(SessionPhase.authenticating, '正在验证安全密钥');
      final peerPubBytes = base64Decode(challenge.hostPublicKeyBase64);
      final nonceBytes = base64Decode(challenge.hostChallengeNonceBase64);
      final effectiveCode =
          (req.sameAccount &&
              (challenge.sameAccountAuthSecret?.isNotEmpty ?? false))
          ? challenge.sameAccountAuthSecret!
          : DeviceIdentity.normalizeAccessCode(req.accessCode);
      if (effectiveCode.trim().isEmpty) {
        _fail('访问码无效');
        return;
      }

      final material = engine.deriveSessionMaterial(
        keyHandle: _keyPair!.handle,
        peerPubSpkiDer: peerPubBytes,
        sessionToken16: sessionToken,
        challengeNonce: nonceBytes,
        accessCode: effectiveCode,
      );
      engine.destroyKeyPair(_keyPair!.handle);
      _keyPair = null;

      if (material == null) {
        _fail('密钥协商失败');
        return;
      }

      // Step 5: Claim speculatively pre-gathered UDP transport & STUN candidates, then piggyback
      // directly inside connect_auth for a 2-RTT handshake (zero extra version/bridge RTTs).
      _setPhase(SessionPhase.negotiatingTransport, '正在探测网络直连');
      final stunHost = challenge.stunHost.isNotEmpty
          ? challenge.stunHost
          : signaling.advertisedStunHost;
      final stunPort = challenge.stunPort > 0
          ? challenge.stunPort
          : signaling.advertisedStunPort;

      Future<(int, String)?> claimProbe(Future<(int, String)?> probe) async {
        try {
          final res = relayOnly
              ? await probe
              : await probe.timeout(const Duration(milliseconds: 3500));
          if (res != null) return res;
        } on TimeoutException {
          unawaited(
            probe.then((late) {
              if (late != null) {
                engine.destroyTransport(Pointer<Void>.fromAddress(late.$1));
              }
            }),
          );
        }
        if (aborted()) return null;
        if (!relayOnly) {
          final local = await _engineOpRunner<(int, String)?>(
            _createLocalTransportOp(engineFactory),
          );
          if (local != null) return local;
        }
        return _engineOpRunner<(int, String)?>(
          _createTransportOp(engineFactory, null, 0),
        );
      }

      var transportRes = await claimProbe(preTransportFuture);
      preTransportFuture = null;

      if (needsWanStun &&
          !aborted() &&
          transportRes != null &&
          !transportRes.$2.contains('"srflx"') &&
          (stunHost.toLowerCase() != preStunHost?.toLowerCase() ||
              stunPort != preStunPort)) {
        engine.destroyTransport(Pointer<Void>.fromAddress(transportRes.$1));
        transportRes = await claimProbe(
          _engineOpRunner<(int, String)?>(
            _createTransportOp(engineFactory, stunHost, stunPort),
          ),
        );
      }

      if (transportRes == null) {
        if (!aborted()) _fail('网络传输初始化失败');
        return;
      }
      final transportPtr = Pointer<Void>.fromAddress(transportRes.$1);
      if (aborted()) {
        engine.destroyTransport(transportPtr);
        return;
      }
      _transportHandle = transportPtr;
      if (hasDirectRoute) {
        engine.setTransportRoutePreference(
          transport: transportPtr,
          allowedMask: allowedRouteMask,
          lanRank: lanRank,
          v6Rank: v6Rank,
          v4Rank: v4Rank,
        );
      }
      final transportAddr = transportPtr.address;
      var localCandidatesJson = _filterCandidatesJson(
        transportRes.$2,
        allowedRouteMask,
      );

      var localAudioCandidatesJson = '[]';
      if (preAudioTransportFuture != null) {
        final audioTransportRes = await claimProbe(preAudioTransportFuture);
        preAudioTransportFuture = null;
        if (audioTransportRes != null) {
          final audioPtr = Pointer<Void>.fromAddress(audioTransportRes.$1);
          if (aborted()) {
            engine.destroyTransport(audioPtr);
            return;
          }
          _audioTransportHandle = audioPtr;
          if (hasDirectRoute) {
            engine.setTransportRoutePreference(
              transport: audioPtr,
              allowedMask: allowedRouteMask,
              lanRank: lanRank,
              v6Rank: v6Rank,
              v4Rank: v4Rank,
            );
          }
          if (audioTransportRes.$2.isNotEmpty) {
            localAudioCandidatesJson = _filterCandidatesJson(
              audioTransportRes.$2,
              allowedRouteMask,
            );
          }
        }
      }

      final authCandidatesJson = _withCustomRelayMarker(
        relayOnly ? '[]' : localCandidatesJson,
        useCustomAliyunRelay,
      );
      final authSent = signaling.sendConnectAuth(
        sessionId: sid,
        targetDeviceId: req.targetDeviceId,
        authTagBase64: challenge.boundAuth
            ? base64Encode(material.bindSignalingAuthTag())
            : material.authTagBase64,
        candidatesJson: authCandidatesJson,
        audioCandidatesJson: relayOnly ? '[]' : localAudioCandidatesJson,
      );
      if (!authSent) {
        _fail('信令连接已断开，请重试');
        return;
      }

      bridgeRetry = Timer.periodic(const Duration(seconds: 4), (_) {
        if (!aborted() && !bridgeComp.isCompleted) {
          signaling.sendBridgeCandidates(
            sessionId: sid,
            candidatesJson: authCandidatesJson,
            audioCandidatesJson: relayOnly ? '[]' : localAudioCandidatesJson,
          );
        }
      });
      final bridge = await awaitOrReject(
        bridgeComp.future,
        const Duration(seconds: 18),
      );
      bridgeRetry.cancel();
      bridgeRetry = null;
      if (bridge == null || aborted()) return;
      _bridgeReached = true;

      engine.setTransportPunchHint(
        transport: transportPtr,
        punchDelayMs: bridge.punchDelayMs,
        samePublicNetwork: bridge.samePublicNetwork,
      );
      if (_audioTransportHandle != null) {
        engine.setTransportPunchHint(
          transport: _audioTransportHandle!,
          punchDelayMs: 0,
          samePublicNetwork: bridge.samePublicNetwork,
        );
      }

      // Launch independent audio channel punching / /relay-audio fallback IN PARALLEL
      // with video punching so audio adds zero latency and never affects video.
      final audioPtr = _audioTransportHandle;
      if (audioPtr != null) {
        final audioAesKey = engine.deriveAudioKey(material.aesKey32);
        if (audioAesKey != null) {
          engine.configureTransportCrypto(
            transport: audioPtr,
            aesKey32: audioAesKey,
            enabled: challenge.enableEncryption,
          );
          engine.setTransportKcpEnabled(transport: audioPtr, enabled: false);
          unawaited(
            _setupAudioTransportAsync(
              epoch: epoch,
              sessionId: sid,
              audioTransport: audioPtr,
              audioSessionToken: audioSessionToken,
              bridge: bridge,
              relayOnly: relayOnly || relayFirst,
              allowRelay: allowRelay,
              useCustomAliyunRelay: useCustomAliyunRelay,
              allowedMask: allowedRouteMask,
              engineFactory: engineFactory,
            ),
          );
        }
      }

      final peerCandidates = _filterCandidatesJson(
        bridge.candidatesJson.trim(),
        allowedRouteMask,
      );
      final skipDirectVideo = relayOnly ||
          peerCandidates.isEmpty || peerCandidates == '[]';
      const maxDirectAttempts = 2;
      Future<bool> tryDirectVideo() async {
        var p2p = (false, 0, '');
        for (var attempt = 1;
            !skipDirectVideo && attempt <= maxDirectAttempts;
            attempt++) {
          if (aborted()) return false;
          _setPhase(
            SessionPhase.negotiatingTransport,
            attempt == 1
                ? '正在建立网络直连'
                : '直连通道重试中（第$attempt/$maxDirectAttempts次）...',
          );
          if (attempt > 1) {
            final refreshed = await _runTransportOp(
              transportAddr,
              _refreshCandidatesOp(engineFactory, transportAddr, stunHost, stunPort),
            );
            if (aborted()) return false;
            if (refreshed != null && refreshed.trim().isNotEmpty) {
              localCandidatesJson = _filterCandidatesJson(
                refreshed,
                allowedRouteMask,
              );
            }
            signaling.sendBridgeCandidates(
              sessionId: sid,
              candidatesJson: localCandidatesJson,
              audioCandidatesJson: localAudioCandidatesJson,
            );
          }
          final attemptStartMs = DateTime.now().millisecondsSinceEpoch;
          p2p = await _runTransportOp(
            transportAddr,
            _connectPeerOp(
              engineFactory,
              transportAddr,
              sessionToken,
              peerCandidates,
              2400,
            ),
          );
          if (aborted()) return false;
          if (p2p.$1) break;
          final elapsedMs = DateTime.now().millisecondsSinceEpoch - attemptStartMs;
          if (elapsedMs < 200 || relayFallbackComp.isCompleted) break;
        }

        if (aborted()) return false;
        return p2p.$1;
      }

      engine.configureTransportCrypto(
        transport: _transportHandle!,
        aesKey32: material.aesKey32,
        enabled: challenge.enableEncryption,
      );

      Future<bool> switchToRelay() async {
        _setPhase(
          SessionPhase.connectingRelay,
          useCustomAliyunRelay ? '正在连接阿里云中转' : '正在连接云端中继',
        );
        RelayFallbackEvent? allocation;
        var relayToken = useCustomAliyunRelay
            ? OsmiumConstants.customAliyunRelayToken
            : bridge.relayToken;
        var relayPath = useCustomAliyunRelay
            ? '${OsmiumConstants.customAliyunRelayEndpoint}/relay'
            : bridge.relayPath;
        if (!useCustomAliyunRelay) {
          if (relayToken.trim().isEmpty && !relayFallbackComp.isCompleted) {
            signaling.sendRelayFallback(sessionId: sid);
          }
          if (relayToken.trim().isEmpty) {
            try {
              final rf = await signaling.waitForRelayAllocation(
                relayFallbackComp.future,
                sessionId: sid,
                channel: 'video',
                cancelled: aborted,
                showQueue: (queue) {
                  if (!aborted()) {
                    _setPhase(
                      SessionPhase.connectingRelay,
                      '中继满载，排队第 ${queue.position} 位，共 ${queue.total} 人',
                    );
                  }
                },
              );
              allocation = rf;
              if (rf.relayToken.trim().isNotEmpty) relayToken = rf.relayToken;
              if (rf.relayPath.trim().isNotEmpty) relayPath = rf.relayPath;
            } catch (_) {}
          }
        }
        if (aborted() || relayToken.trim().isEmpty) return false;

        _setPhase(
          SessionPhase.connectingRelay,
          useCustomAliyunRelay ? '正在连接阿里云中转' : '正在连接云端中继',
        );
        final route = allocation;
        final bool relayOk;
        if (route != null && route.routeId.isNotEmpty) {
          _videoCommunityRelay?.close();
          final connection = _videoCommunityRelay = CommunityRelayConnection(
            signaling,
            (offer, cancelled, lost) => _connectCloudRelay(
              sessionId: sid,
              relayPath: offer.relayPath,
              relayToken: offer.relayToken,
              sessionToken: sessionToken,
              aborted: () => aborted() || cancelled(),
              connectionLost: lost,
              allocation: offer,
            ),
            () {
              _relayPumpTimer?.cancel();
              _relaySilenceTimer?.cancel();
              _videoRelayLocation = '';
              unawaited(_relayWs?.close());
            },
          );
          relayOk = await connection.start(route);
        } else {
          relayOk = await _connectCloudRelay(
            sessionId: sid,
            relayPath: relayPath,
            relayToken: relayToken,
            sessionToken: sessionToken,
            aborted: aborted,
          );
        }
        if (aborted() || !relayOk) return false;
        if (useCustomAliyunRelay) {
          _videoRelayLocation = '阿里云杭州';
        }
        _relayAttempts++;
        engine.configureTransportP2pUpgrade(
          transport: _transportHandle!,
          enabled: allowBackgroundUpgrade,
          stunHost: allowBackgroundUpgrade ? stunHost : null,
          stunPort: allowBackgroundUpgrade ? stunPort : 0,
          initialDelayMs: 1000,
          intervalMs: 15000,
        );
        return true;
      }

      var usedRelay = false;
      var punched = false;
      if (relayFirst) {
        if (allowRelay) {
          usedRelay = await switchToRelay();
          if (aborted()) return;
        }
        if (!usedRelay) {
          punched = await tryDirectVideo();
          if (aborted()) return;
        }
      } else {
        punched = await tryDirectVideo();
        if (aborted()) return;
        if (!punched && allowRelay) {
          usedRelay = await switchToRelay();
          if (aborted()) return;
        }
      }
      if (!punched && !usedRelay) {
        _fail(
          !allowRelay
              ? '所选直连方式未连接成功'
              : (skipDirectVideo ? '云端中继连接失败' : '直连与云端中继均失败'),
        );
        return;
      }

      if (aborted()) return;

      _setPhase(SessionPhase.startingStream, '正在启动硬件低延迟解码');
      // Create the native texture in parallel with authentication.
      preSurfaceFuture = platformBridge.createSurface(
        width: effectiveSettings.desiredWidth > 0
            ? effectiveSettings.desiredWidth
            : 1920,
        height: effectiveSettings.desiredHeight > 0
            ? effectiveSettings.desiredHeight
            : 1080,
      );

      engine.setTransportKcpEnabled(
        transport: _transportHandle!,
        enabled: bridge.kcpEnabled && !usedRelay,
      );

      OsmiumSettings authSettingsFor(bool relay) {
        final limit = useCustomAliyunRelay
            ? 50000
            : signaling.relayBitrateLimitKbps(sid);
        return relay && effectiveSettings.streamBitrateKbps > limit
            ? effectiveSettings.copyWith(autoBitrate: false, desiredBitrateKbps: limit)
            : effectiveSettings;
      }
      Future<(int, String)> authenticate({required bool relay}) =>
          _runTransportOp(
            transportAddr,
            _authenticateOp(
              engineFactory,
              transportAddr,
              material.authTag32,
              authSettingsFor(relay),
              relay ? 10000 : (relayFallbackComp.isCompleted ? 2500 : 5000),
            ),
          );

      var authOutcome = await authenticate(relay: usedRelay);
      if (aborted()) return;

      if (authOutcome.$1 == 0 && !usedRelay && _relayAttempts == 0) {
        if (!allowRelay) {
          _fail('直连握手超时，未允许使用中转');
          return;
        }
        if (await switchToRelay()) {
          usedRelay = true;
          engine.setTransportKcpEnabled(
            transport: _transportHandle!,
            enabled: false,
          );
          if (!aborted()) authOutcome = await authenticate(relay: true);
        }
      }
      if (aborted()) return;
      _reliableAuxTransport = usedRelay || bridge.kcpEnabled;

      if (authOutcome.$1 <= 0) {
        _fail(authOutcome.$2.isNotEmpty ? authOutcome.$2 : '流媒体鉴权失败');
        return;
      }

      // Step 12: Claim the prepared texture and start native streaming.
      final surface = await preSurfaceFuture;
      preSurfaceFuture = null;
      if (surface == null || surface.textureId < 0 || aborted()) {
        if (surface != null) {
          unawaited(platformBridge.destroySurface());
        }
        if (!aborted()) _fail('视频渲染画布初始化失败');
        return;
      }

      _textureId = surface.textureId;
      _surfaceHandleId = surface.surfaceHandleId;

      _sessionHandle = engine.startSession(
        transport: _transportHandle!,
        surfaceHandleId: _surfaceHandleId,
        settings: effectiveSettings,
      );
      if (_sessionHandle == null) {
        _fail('解码会话启动失败');
        return;
      }
      if (aborted()) return;
      if (usedRelay) _watchVideoRoute(epoch, _transportHandle!);

      if (_audioTransportConnected &&
          !_audioTransportAttached &&
          _audioTransportHandle != null) {
        _audioTransportAttached = true;
        engine.attachAudioTransport(
          session: _sessionHandle,
          audioTransport: _audioTransportHandle,
        );
      }

      // Step 13: Wire Aux / events / stats / native inputs. `session_confirm`
      // is sent from the first-frame callback (red line: the host must not
      // consider the session agreed before it has pushed real video).
      _setupRuntimePipelines();

      // Activate RemoteChat context with derived chat key & session token.
      final chatAesKey = engine.deriveChatKey(material.aesKey32);
      if (chatAesKey != null) {
        final chatStunHost = bridge.stunHost.trim().isNotEmpty
            ? bridge.stunHost.trim()
            : stunHost;
        final chatStunPort = bridge.stunPort > 0 ? bridge.stunPort : stunPort;
        chatService.activateContext(
          RemoteChatContext(
            sessionId: sid,
            peerDeviceId: req.targetDeviceId,
            peerName: hostName,
            isLocalHost: false,
            chatSupported: bridge.chatSupported,
            samePublicNetwork: bridge.samePublicNetwork,
            stunHost: chatStunHost,
            stunPort: chatStunPort,
            chatSessionToken16: RemoteChatProtocol.deriveChatSessionToken(
              sessionToken,
            ),
            chatAesKey32: chatAesKey,
          ),
        );
        chatAesKey.fillRange(0, chatAesKey.length, 0);
      }

      unawaited(
        platformBridge.setOrientationLock(
          req.extendedDisplay ? 2 : _orientationMode,
        ),
      );
      unawaited(platformBridge.setRemoteSessionActive(true));
      _setPhase(
        SessionPhase.streaming,
        req.extendedDisplay ? '无线扩展显示器已连接' : '已连接',
      );
    } catch (e) {
      if (!aborted()) {
        _fail('连接异常: $e');
      }
    } finally {
      bridgeRetry?.cancel();
      if (preTransportFuture != null) {
        final orphanTransport = preTransportFuture;
        unawaited(
          orphanTransport.then((res) {
            if (res != null) {
              engine.destroyTransport(Pointer<Void>.fromAddress(res.$1));
            }
          }).catchError((_) {}),
        );
      }
      if (preAudioTransportFuture != null) {
        final orphanAudioTransport = preAudioTransportFuture;
        unawaited(
          orphanAudioTransport.then((res) {
            if (res != null) {
              engine.destroyTransport(Pointer<Void>.fromAddress(res.$1));
            }
          }).catchError((_) {}),
        );
      }
      if (preSurfaceFuture != null) {
        final orphanSurface = preSurfaceFuture;
        unawaited(
          orphanSurface.then((surf) {
            if (surf != null && _textureId == null) {
              unawaited(platformBridge.destroySurface());
            }
          }).catchError((_) {}),
        );
      }
      for (final s in subs) {
        await s.cancel();
      }
    }
  }

  Future<void> _retryAfterAuthRefresh(
    SessionConnectRequest req,
    bool captchaRetried,
    int epoch,
  ) async {
    _setPhase(SessionPhase.requesting, '正在刷新登录状态');
    final freshLtoken = await refreshAuthToken!();
    if (_isStale(epoch)) return;
    if (freshLtoken == null || freshLtoken.trim().isEmpty) {
      _fail(_accountRequiredText);
      return;
    }
    await _connect(
      req,
      ltoken: freshLtoken,
      captchaRetried: captchaRetried,
      authRetried: true,
    );
  }

  Future<void> _retryAfterCaptcha(
    SessionConnectRequest req,
    String ltoken,
    AccountChallengeInfo challenge,
    bool authRetried,
    int epoch,
  ) async {
    _setPhase(SessionPhase.requesting, _captchaRequiredText);
    final solved = await solveCaptcha!(challenge);
    if (_isStale(epoch)) return;
    if (!solved) {
      _fail('已取消安全人机验证');
      return;
    }
    await _connect(
      req,
      ltoken: ltoken,
      captchaRetried: true,
      authRetried: authRetried,
    );
  }

  Uri _buildRelayUri({
    required String relayPath,
    required String sessionId,
    required String relayToken,
    String? routeId,
  }) {
    final trimmed = relayPath.trim();
    final query = {
      'sessionId': sessionId,
      'role': 'client',
      if (routeId == null) 'token': relayToken else 'routeId': routeId,
      'flow': '1',
    };
    if (trimmed.startsWith('wss://') ||
        trimmed.startsWith('ws://') ||
        trimmed.startsWith('https://') ||
        trimmed.startsWith('http://')) {
      final parsed = Uri.parse(trimmed);
      final wsScheme = (parsed.scheme == 'http' || parsed.scheme == 'ws')
          ? 'ws'
          : 'wss';
      final normalizedPath = parsed.path.isEmpty || parsed.path == '/'
          ? '/relay'
          : parsed.path;
      return parsed.replace(
        scheme: wsScheme,
        path: normalizedPath,
        queryParameters: query,
      );
    }
    final baseUri = Uri.parse(
      SignalingClient.normalizeServerUrl(signaling.serverUrl),
    );
    final normalizedPath = trimmed.isEmpty
        ? '/relay'
        : (trimmed.startsWith('/') ? trimmed : '/$trimmed');
    return baseUri.replace(path: normalizedPath, queryParameters: query);
  }

  Future<bool> _connectCloudRelay({
    required String sessionId,
    required String relayPath,
    required String relayToken,
    required Uint8List sessionToken,
    required bool Function() aborted,
    void Function(String reason)? connectionLost,
    RelayFallbackEvent? allocation,
  }) async {
    Uri? relayUri;
    WebSocket? opened;
    try {
      relayUri = _buildRelayUri(
        relayPath: relayPath,
        sessionId: sessionId,
        relayToken: relayToken,
        routeId: allocation?.routeId,
      );

      final headers = relayAdmissionHeaders(allocation, relayToken);
      final ws = await openVerifiedRelaySocket(
        relayUri, allocation?.node?.address, () => WebSocket.connect(relayUri.toString(), headers: headers), headers,
      );
      if (aborted() || _transportHandle == null) {
        await ws.close();
        return false;
      }
      opened = ws;
      final transport = _transportHandle!;
      final transportAddr = transport.address;
      _relayWs = ws;
      final inbound = await authenticateRelayNode(signaling, ws, allocation);
      if (aborted() || !identical(_relayWs, ws)) {
        await ws.close();
        return false;
      }

      bool bindNative() {
        if (!_relayBound.contains(transportAddr) &&
            !engine.enableRelay(
              transport: transport,
              sessionToken16: sessionToken,
              label: 'wss-relay',
            )) {
          return false;
        }

        _relayBound.add(transportAddr);
        return true;
      }

      final peerReady = Completer<bool>();
      var mediaAllowed = allocation == null;
      void ended(String reason) {
        if (!peerReady.isCompleted) {
          peerReady.complete(false);
        } else {
          connectionLost?.call(reason);
        }
      }

      var flowControl = false;
      var receivedBytes = 0;
      var lastAckBytes = 0;
      var lastAckMs = 0;
      final ackClock = Stopwatch()..start();
      var lastRxMs = ackClock.elapsedMilliseconds;
      inbound.listen(
        (dynamic data) {
          if (aborted() || !identical(_relayWs, ws)) return;
          lastRxMs = ackClock.elapsedMilliseconds;
          if (data is String) {
            try {
              final map = jsonDecode(data) as Map<String, dynamic>;
              if (map['type'] == 'relay_peer_ready' &&
                  (allocation == null || map['routeId'] == allocation.routeId)) {
                mediaAllowed = true;
                flowControl = map['flowControl'] == true;
                if (!peerReady.isCompleted) peerReady.complete(bindNative());
              }
            } catch (_) {}
          } else if (mediaAllowed && data is List<int>) {
            if (!peerReady.isCompleted && data.length >= 10) {
              peerReady.complete(bindNative());
            }
            if (_relayBound.contains(transportAddr) &&
                !aborted() && _transportHandle?.address == transportAddr) {
              final bytes = data is Uint8List ? data : Uint8List.fromList(data);
              engine.pushRelayBatch(transport, bytes);
              receivedBytes += bytes.length;
              final now = ackClock.elapsedMilliseconds;
              if (flowControl &&
                  ws.readyState == WebSocket.open &&
                  (lastAckBytes == 0 || now - lastAckMs >= 20 ||
                      receivedBytes - lastAckBytes >= 32 * 1024)) {
                ws.add('{"type":"relay_ack","bytes":$receivedBytes}');
                lastAckBytes = receivedBytes;
                lastAckMs = now;
              }
            }
          }
        },
        onError: (_) => ended('relay_unreachable'),
        onDone: () => ended(
          ws.closeCode == 1000 ? 'transport_closed' : 'relay_unreachable',
        ),
        cancelOnError: true,
      );

      // Start relay outgoing pump immediately so authenticateClient packets flow
      _relayPumpTimer?.cancel();
      _relayPumpTimer = Timer.periodic(const Duration(milliseconds: 2), (_) {
        if (!mediaAllowed || aborted() || !identical(_relayWs, ws)) return;
        _flushRelayOutgoing(ws, transport);
      });

      final ready = await peerReady.future.timeout(
        const Duration(seconds: 12),
        onTimeout: () => false,
      );
      if (!ready || aborted() || !identical(_relayWs, ws)) {
        if (!ready && !aborted()) {
          _logRelayFailure('peer_ready_timeout', relayUri, sessionId, null);
        }
        if (identical(_relayWs, ws)) {
          _relayPumpTimer?.cancel();
          _relayPumpTimer = null;
          _relaySilenceTimer?.cancel();
          _relaySilenceTimer = null;
          _relayWs = null;
        }
        await ws.close();
        return false;
      }
      _videoRelayLocation = allocation?.node?.location ?? '';
      if (allocation != null) {
        _relaySilenceTimer?.cancel();
        _relaySilenceTimer = Timer.periodic(
          const Duration(milliseconds: 500),
          (timer) {
            if (aborted() || !identical(_relayWs, ws)) {
              timer.cancel();
              return;
            }
            if (mediaAllowed &&
                ackClock.elapsedMilliseconds - lastRxMs >= 4000) {
              timer.cancel();
              debugPrint(
                '[OsmiumRelay] silent for >= 4s; requesting replacement route',
              );
              unawaited(ws.close());
              ended('media_timeout');
            }
          },
        );
      }
      return true;
    } catch (e) {
      if (opened != null && identical(_relayWs, opened)) {
        _relayPumpTimer?.cancel();
        _relaySilenceTimer?.cancel();
        _relayWs = null;
        unawaited(opened.close());
      }
      _logRelayFailure('connect', relayUri, sessionId, e);
      return false;
    }
  }

  static void _logRelayFailure(
    String stage,
    Uri? relayUri,
    String sessionId,
    Object? err,
  ) {
    final node = relayUri == null
        ? 'unknown'
        : '${relayUri.scheme}://${relayUri.authority}${relayUri.path}';
    final rawErr = err?.toString() ?? '';
    final sanitizedErr = rawErr.replaceAll(
      RegExp("([?&]token=)[^&\\s\"']+", caseSensitive: false),
      r'$1<redacted>',
    );
    final httpMatch = RegExp(
      r'HTTP status code:\s*(\d{3})',
      caseSensitive: false,
    ).firstMatch(sanitizedErr);
    final sockCode = err is SocketException ? err.osError?.errorCode : null;
    final parts = <String>[
      'stage=$stage',
      'node=$node',
      if (sessionId.isNotEmpty) 'session=$sessionId',
      if (httpMatch != null) 'http=${httpMatch.group(1)}',
      if (sockCode != null) 'sockErr=$sockCode',
    ];
    debugPrint(
      '[OsmiumRelay] failed (${parts.join(', ')})'
      '${sanitizedErr.isNotEmpty ? ': $sanitizedErr' : ''}',
    );
  }

  void _flushRelayOutgoing(WebSocket ws, Pointer<Void> transport) {
    if (ws.readyState != WebSocket.open) return;

    final batch = BytesBuilder(copy: false);
    var count = 0;
    while (count < 48) {
      final pkt = engine.pollRelayOutgoing(transport);
      if (pkt == null || pkt.isEmpty) break;
      final hdr = ByteData(2)..setUint16(0, pkt.length, Endian.little);
      batch.add(hdr.buffer.asUint8List());
      batch.add(pkt);
      count++;
      if (batch.length >= 32 * 1024) break;
    }
    if (batch.length > 0) {
      try {
        ws.add(batch.takeBytes());
      } catch (_) {}
    }
  }

  Future<void> _setupAudioTransportAsync({
    required int epoch,
    required String sessionId,
    required Pointer<Void> audioTransport,
    required Uint8List audioSessionToken,
    required BridgeReadyEvent bridge,
    required bool relayOnly,
    required bool allowRelay,
    required bool useCustomAliyunRelay,
    required int allowedMask,
    required OsmiumEngine Function() engineFactory,
  }) async {
    bool aborted() => _isStale(epoch);
    final audioAddr = audioTransport.address;
    final audioFallbackComp = Completer<RelayFallbackEvent>();
    final fbSub = signaling.relayFallbackStream.listen((e) {
      if (e.sessionId == sessionId &&
          e.channel == 'audio' &&
          !audioFallbackComp.isCompleted) {
        audioFallbackComp.complete(e);
      }
    });

    try {
      var audioConnected = false;
      final audioCandidates = _filterCandidatesJson(
        bridge.audioCandidatesJson.trim(),
        allowedMask,
      );
      final skipDirectAudio = relayOnly ||
          audioCandidates.isEmpty || audioCandidates == '[]';
      if (!skipDirectAudio) {
        for (var attempt = 1; attempt <= 2; attempt++) {
          if (aborted()) return;
          final res = await _runTransportOp(
            audioAddr,
            _connectPeerOp(
              engineFactory,
              audioAddr,
              audioSessionToken,
              audioCandidates,
              2400,
            ),
          );
          if (aborted()) return;
          if (res.$1) {
            audioConnected = true;
            break;
          }
          if (audioFallbackComp.isCompleted) break;
        }
      }

      if (!audioConnected && allowRelay && !aborted()) {
        RelayFallbackEvent? allocation;
        var arToken = useCustomAliyunRelay
            ? OsmiumConstants.customAliyunRelayToken
            : bridge.audioRelayToken;
        var arPath = useCustomAliyunRelay
            ? '${OsmiumConstants.customAliyunRelayEndpoint}/relay-audio'
            : (bridge.audioRelayPath.isNotEmpty
                  ? bridge.audioRelayPath
                  : '/relay-audio');
        if (!useCustomAliyunRelay) {
          if (!skipDirectAudio || arToken.trim().isEmpty) {
            signaling.sendRelayFallback(sessionId: sessionId, channel: 'audio');
          }
          if (arToken.trim().isEmpty) {
            try {
              final rf = await signaling.waitForRelayAllocation(
                audioFallbackComp.future,
                sessionId: sessionId,
                channel: 'audio',
                cancelled: aborted,
              );
              allocation = rf;
              if (rf.audioRelayToken.trim().isNotEmpty) {
                arToken = rf.audioRelayToken;
              }
              if (rf.audioRelayPath.trim().isNotEmpty) {
                arPath = rf.audioRelayPath;
              }
            } catch (_) {}
          }
        }

        if (!aborted() && arToken.trim().isNotEmpty) {
          final route = allocation;
          if (route != null && route.routeId.isNotEmpty) {
            _audioCommunityRelay?.close();
            final connection = _audioCommunityRelay = CommunityRelayConnection(
              signaling,
              (offer, cancelled, lost) => _connectAudioCloudRelay(
                sessionId: sessionId,
                relayPath: offer.audioRelayPath,
                relayToken: offer.audioRelayToken,
                audioSessionToken: audioSessionToken,
                audioTransport: audioTransport,
                aborted: () => aborted() || cancelled(),
                connectionLost: lost,
              allocation: offer,
              ),
              () {
                _audioRelayPumpTimer?.cancel();
                unawaited(_audioRelayWs?.close());
              },
            );
            audioConnected = await connection.start(route);
          } else {
            audioConnected = await _connectAudioCloudRelay(
              sessionId: sessionId,
              relayPath: arPath,
              relayToken: arToken,
              audioSessionToken: audioSessionToken,
              audioTransport: audioTransport,
              aborted: aborted,
            );
          }
        }
      }

      if (audioConnected &&
          !aborted() &&
          _audioTransportHandle?.address == audioAddr) {
        _audioTransportConnected = true;
        final sess = _sessionHandle;
        if (sess != null && !_audioTransportAttached) {
          _audioTransportAttached = true;
          engine.attachAudioTransport(
            session: sess,
            audioTransport: audioTransport,
          );
        }
      }
    } catch (_) {
      // Independent audio failure NEVER terminates video session!
    } finally {
      await fbSub.cancel();
    }
  }

  Future<bool> _connectAudioCloudRelay({
    required String sessionId,
    required String relayPath,
    required String relayToken,
    required Uint8List audioSessionToken,
    required Pointer<Void> audioTransport,
    required bool Function() aborted,
    void Function(String reason)? connectionLost,
    RelayFallbackEvent? allocation,
  }) async {
    try {
      final relayUri = _buildRelayUri(
        relayPath: relayPath.isNotEmpty ? relayPath : '/relay-audio',
        sessionId: sessionId,
        relayToken: relayToken,
        routeId: allocation?.routeId,
      );

      final headers = relayAdmissionHeaders(allocation, relayToken);
      final ws = await openVerifiedRelaySocket(
        relayUri, allocation?.node?.address, () => WebSocket.connect(relayUri.toString(), headers: headers), headers,
      );
      final audioAddr = audioTransport.address;
      if (aborted() || _audioTransportHandle?.address != audioAddr) {
        await ws.close();
        return false;
      }
      _audioRelayWs = ws;
      final inbound = await authenticateRelayNode(signaling, ws, allocation);
      if (aborted() || !identical(_audioRelayWs, ws)) {
        await ws.close();
        return false;
      }

      if (!_relayBound.contains(audioAddr) &&
          !engine.enableRelay(
            transport: audioTransport,
            sessionToken16: audioSessionToken,
            label: 'wss-audio-relay',
          )) {
        if (identical(_audioRelayWs, ws)) _audioRelayWs = null;
        await ws.close();
        return false;
      }

      _relayBound.add(audioAddr);
      final peerReady = Completer<bool>();
      var mediaAllowed = allocation == null;
      void ended(String reason) {
        if (!peerReady.isCompleted) {
          peerReady.complete(false);
        } else {
          connectionLost?.call(reason);
        }
      }

      inbound.listen(
        (dynamic data) {
          if (aborted() || !identical(_audioRelayWs, ws)) return;
          if (data is String) {
            try {
              final map = jsonDecode(data) as Map<String, dynamic>;
              if (map['type'] == 'relay_peer_ready' &&
                  (allocation == null || map['routeId'] == allocation.routeId) && !peerReady.isCompleted) {
                mediaAllowed = true;
                peerReady.complete(true);
              }
            } catch (_) {}
          } else if (mediaAllowed && data is List<int>) {
            if (!peerReady.isCompleted && data.length >= 10) {
              peerReady.complete(true);
            }
            if (!aborted() && _audioTransportHandle?.address == audioAddr) {
              final bytes = data is Uint8List ? data : Uint8List.fromList(data);
              engine.pushRelayBatch(audioTransport, bytes);
            }
          }
        },
        onError: (_) => ended('relay_unreachable'),
        onDone: () => ended(
          ws.closeCode == 1000 ? 'transport_closed' : 'relay_unreachable',
        ),
        cancelOnError: true,
      );

      _audioRelayPumpTimer?.cancel();
      _audioRelayPumpTimer = Timer.periodic(const Duration(milliseconds: 5), (_) {
        if (!mediaAllowed || aborted() || !identical(_audioRelayWs, ws)) return;
        _flushRelayOutgoing(ws, audioTransport);
      });

      final ready = await peerReady.future.timeout(
        const Duration(seconds: 12),
        onTimeout: () => false,
      );
      if (!ready || aborted() || !identical(_audioRelayWs, ws)) {
        if (identical(_audioRelayWs, ws)) {
          _audioRelayPumpTimer?.cancel();
          _audioRelayPumpTimer = null;
          _audioRelayWs = null;
        }
        await ws.close();
        return false;
      }
      return true;
    } catch (_) {
      return false;
    }
  }

  void _setupRuntimePipelines() {
    _auxChannel?.dispose();
    _auxChannel = AuxTransferChannel(
      sendRaw: (bytes) => engine.sendAuxData(_sessionHandle, bytes),
      reliableUnderlyingTransport: _reliableAuxTransport,
    );
    _auxChannel!.sendFeatureConfig(
      sharedClipboard: _settings.sharedClipboardEnabled,
      fileTransfer: _settings.fileTransferEnabled,
    );

    _auxClipSub = _auxChannel!.clipboardTextStream.listen((text) {
      if (_settings.sharedClipboardEnabled && text.isNotEmpty) {
        Clipboard.setData(ClipboardData(text: text));
        _emitToast('已同步远端剪贴板');
      }
    });

    _auxFilesSub = _auxChannel!.filesReceivedStream.listen((paths) {
      _emitToast(Platform.isIOS
          ? '已保存 ${paths.length} 个文件到「文件」中的 OsmiumReceived'
          : '已接收${paths.length}个文件');
    });

    _auxWallpaperSub = _auxChannel!.desktopWallpaperStream.listen((bytes) {
      final targetId = _request?.targetDeviceId;
      if (targetId != null && targetId.isNotEmpty && bytes.isNotEmpty) {
        onDesktopWallpaperReceived?.call(targetId, bytes);
      }
    });

    _auxRemoteDriveSub = _auxChannel!.remoteDrivePacketStream.listen(
      _handleRemoteDrivePacket,
    );

    _auxProgressSub = _auxChannel!.progressStream.listen((p) {
      _lastTransferProgress = p;
      notifyListeners();
    });

    _nativeInputSub?.cancel();
    _nativeInputSub = platformBridge.events.listen(_handleNativeInput);

    if (Platform.isAndroid) {
      unawaited(refreshAccessibilityServiceStatus());
      if (!isExtendedDisplay && _settings.displayResolutionMode != 0) {
        _sendDisplayMode();
      }
    }

    unawaited(_relayBitrateSub?.cancel());
    _relayBitrateSub = signaling.relayBitrateStream.listen((id) {
      if (_sessionId.toUpperCase() == id && _isVideoOnRelay) {
        _sendVideoParams(onRelay: true, keepSizeAndFps: true);
      }
    });
    _sessionEndSub?.cancel();
    _sessionEndSub = signaling.sessionEndedStream.listen((evt) {
      if (evt.$1 == _sessionId && _phase == SessionPhase.streaming) {
        // Only the host's signaling dropped: a direct UDP session keeps streaming,
        // and the native transport times out on its own if the host is gone.
        if (evt.$2 == SignalingClient.peerOfflineReason && !_isVideoOnRelay) return;
        _handleRemoteEnded(evt.$2);
      }
    });

    _sessionEstablishedSub?.cancel();
    _sessionEstablishedSub = signaling.sessionEstablishedStream.listen((sid) {
      if (sid == _sessionId) {
        _sessionEstablished = true;
        notifyListeners();
      }
    });

    // Poll native events (16ms normally, 2ms while RemoteDrive is mounted for high throughput)
    _restartEventPollTimer();

    // Poll stats every 300ms
    _statsTimer?.cancel();
    _statsTimer = Timer.periodic(const Duration(milliseconds: 300), (_) {
      if (_sessionHandle == null || _disposed) return;
      final next = engine.getStats(_sessionHandle);
      final relaySession = _sessionId;
      if (relaySession.isNotEmpty && next.transportRoute == 4 &&
          next.sessionActive && next.bitrateKbps > 0) {
        signaling.reportRelayLoss(relaySession, next.packetLossPercent);
      }
      if (next.firstFrameRendered && !_hasReceivedFirstFrame) {
        _hasReceivedFirstFrame = true;
        _confirmSessionAfterFirstFrame();
        _requestTextFocus();
      }
      _stats = next.transportRoute == 4 && _videoRelayLocation.isNotEmpty
          ? next.withRelayLocation(_videoRelayLocation)
          : next;
      notifyListeners();
    });
  }

  void _watchVideoRoute(int epoch, Pointer<Void> transport) {
    _videoRouteTimer?.cancel();
    const pollInterval = Duration(milliseconds: 250);
    bool? lastOnRelay;
    HostSessionStatusDto? statusAtSwitch;
    var nextRefreshTick = 0;
    _videoRouteTimer = Timer.periodic(pollInterval, (timer) {
      if (_isStale(epoch) ||
          _sessionHandle == null ||
          _transportHandle?.address != transport.address) {
        timer.cancel();
        return;
      }
      final route = engine.getTransportRoute(transport);
      if (route < 1 || route > 4) return;
      final onRelay = route == 4;
      if (onRelay != lastOnRelay) {
        // Authentication started on relay, even if the first poll sees direct.
        if (onRelay != (lastOnRelay ?? true)) statusAtSwitch = _hostStatus;
        lastOnRelay = onRelay;
      } else if (statusAtSwitch == null || timer.tick < nextRefreshTick) {
        return;
      }

      _sendVideoParams(onRelay: onRelay, keepSizeAndFps: true);
      // The endpoints can switch at different times. Continue refreshing after
      // the peer catches up so a lost control packet cannot stick indefinitely.
      final peerRoute = _hostStatus.transportRoute;
      final peerReady =
          statusAtSwitch != null &&
          !identical(_hostStatus, statusAtSwitch) &&
          (peerRoute == 0 || (peerRoute == 4) == onRelay);
      final interval = Duration(seconds: peerReady ? 5 : 1);
      nextRefreshTick =
          timer.tick + interval.inMilliseconds ~/ pollInterval.inMilliseconds;
    });
  }

  void _handleNativeInput(NativeInputEvent event) {
    if (_sessionHandle == null) return;
    switch (event) {
      case NativeSurfaceChangedEvent(:final surfaceHandleId):
        _surfaceHandleId = surfaceHandleId;
        engine.updateSurface(_sessionHandle, surfaceHandleId);
        if (surfaceHandleId != 0) {
          engine.requestIdr(_sessionHandle);
        }
        break;
      case NativePointerDeltaEvent(:final dx, :final dy):
        if (!_viewOnly && _pointerCaptureActive) {
          final sensitivity = _settings.capturedMouseSensitivity;
          final x = dx * sensitivity + _capturedMouseRemainderX;
          final y = dy * sensitivity + _capturedMouseRemainderY;
          final moveX = x.truncate();
          final moveY = y.truncate();
          _capturedMouseRemainderX = x - moveX;
          _capturedMouseRemainderY = y - moveY;
          if (moveX != 0 || moveY != 0) {
            engine.sendMouseMove(
              _sessionHandle,
              absolute: false,
              x: moveX.toDouble(),
              y: moveY.toDouble(),
            );
          }
        }
        break;
      case NativePointerCaptureEvent(:final active):
        if (active && _hostStatus.requiresSecureDesktopInput) {
          unawaited(platformBridge.setPointerCapture(false));
        } else {
          _setPointerCaptureActive(active);
        }
        break;
      case NativePointerButtonEvent(:final button, :final isDown):
        if (!_viewOnly) {
          if (isDown) onExternalPointerInteraction?.call();
          engine.sendMouseButton(
            _sessionHandle,
            button: button,
            isDown: isDown,
          );
        }
        break;
      case NativePointerWheelEvent(:final dx, :final dy):
        if (!_viewOnly) {
          engine.sendMouseWheel(_sessionHandle, dx: dx, dy: dy);
        }
        break;
      case NativeTouchpadGestureEvent(:final gesture, :final delta):
        if (!_viewOnly) {
          _handleTouchpadGesture(gesture, delta);
        }
        break;
      case NativeGamepadEvent():
        if (!_viewOnly) {
          engine.sendGamepad(
            _sessionHandle,
            controllerIndex: event.controllerIndex,
            connected: event.connected,
            buttonsMask: event.buttonsMask,
            leftTrigger: event.leftTrigger,
            rightTrigger: event.rightTrigger,
            leftThumbX: event.leftThumbX,
            leftThumbY: event.leftThumbY,
            rightThumbX: event.rightThumbX,
            rightThumbY: event.rightThumbY,
          );
        }
        break;
      case NativeAccessibilityKeyEvent(
        :final keyCode,
        :final scanCode,
        :final isDown,
        :final metaState,
      ):
        if (!_viewOnly) {
          final spec = WinKeys.fromAndroidKey(
            keyCode,
            scanCode,
            metaState: metaState,
          );
          if (spec != null) {
            final nowMs = DateTime.now().millisecondsSinceEpoch;
            _recentA11yKeys[spec.vk] = (isDown: isDown, atMs: nowMs);
            if (isDown) {
              _a11yHeldVks.add(spec.vk);
            } else {
              _a11yHeldVks.remove(spec.vk);
            }
            sendKey(spec, isDown);
          }
        }
        break;
      case NativeAccessibilityReleaseAllEvent():
        releaseHeldKeys();
        break;
      case NativeAccessibilityStateEvent(:final enabled):
        _accessibilityStatus = AccessibilityKeyboardStatus(
          enabledInSettings: enabled,
          serviceConnected: enabled,
          canFilterKeyEvents: enabled ? _accessibilityStatus.canFilterKeyEvents : false,
          shouldIntercept: _accessibilityStatus.shouldIntercept,
          interceptedCount: _accessibilityStatus.interceptedCount,
          a11yInterceptedCount: _accessibilityStatus.a11yInterceptedCount,
          activityFallbackCount: _accessibilityStatus.activityFallbackCount,
          lastKeyLabel: _accessibilityStatus.lastKeyLabel,
        );
        if (_accessibilityServiceEnabled != enabled) {
          _accessibilityServiceEnabled = enabled;
          notifyListeners();
        }
        unawaited(refreshAccessibilityServiceStatus());
        break;
    }
  }

  /// Sent only after the first decoded frame, mirroring Windows
  /// `_clientStartedDelegate -> ConfirmClientSessionAsync`.
  /// Asks the host to report text focus, repeating until it answers: the
  /// request can be lost, and hosts that predate it never answer at all.
  void _requestTextFocus() {
    _textFocusTimer?.cancel();
    var tries = 1;
    engine.setTextFocusTracking(_sessionHandle, true);
    _textFocusTimer = Timer.periodic(const Duration(seconds: 2), (timer) {
      if (_disposed || _textFocusAnswered || tries >= 5) {
        timer.cancel();
        return;
      }
      tries++;
      engine.setTextFocusTracking(_sessionHandle, true);
    });
  }

  void _confirmSessionAfterFirstFrame() {
    if (_disposed || _sessionConfirmed) return;
    final sid = _sessionId;
    if (sid.isEmpty) return;
    _sessionConfirmed = true;
    signaling.sendSessionConfirm(sessionId: sid);

    // The signaling socket may still be reconnecting at that moment, so try
    // once more unless the server already reported mutual confirmation.
    Future.delayed(const Duration(seconds: 2), () {
      if (_disposed || _sessionEstablished || _sessionId != sid) return;
      if (_phase != SessionPhase.streaming) return;
      signaling.sendSessionConfirm(sessionId: sid);
    });
  }

  String _formatRemoteEndReason(String raw) {
    final trimmed = raw.trim();
    if (trimmed.isEmpty ||
        trimmed == 'Host disconnected' ||
        trimmed.toLowerCase().contains('host ended')) {
      return '被控端已主动断开连接';
    }
    if (trimmed == 'HOST_CAPTURE_INIT_FAILED') {
      return '被控端屏幕采集初始化失败';
    }
    String codecArg(String s) {
      final idx = s.indexOf(':');
      if (idx < 0 || idx + 1 >= s.length) return '';
      final v = s.substring(idx + 1).trim();
      return v.toUpperCase() == 'AUTO' ? '' : v;
    }

    if (trimmed.startsWith('HOST_HW_ENCODER_UNAVAILABLE')) {
      final c = codecArg(trimmed);
      return c.isEmpty
          ? '被控端硬件编码不可用，请改用自动编码或检查显卡驱动'
          : '被控端不支持或无法启动 $c 硬件编码，请切换编码格式或改用自动编码';
    }
    if (trimmed.startsWith('HOST_ENCODER_UNSUPPORTED')) {
      final c = codecArg(trimmed);
      return c.isEmpty
          ? '被控端不支持当前编码配置'
          : '被控端不支持当前 $c 编码模式';
    }
    if (trimmed.startsWith('HOST_ENCODER_INIT_FAILED')) {
      final c = codecArg(trimmed);
      return c.isEmpty
          ? '被控端视频编码器初始化失败'
          : '被控端 $c 视频编码器初始化失败';
    }
    return trimmed;
  }

  void _handleRemoteEnded(String reason) {
    // The peer already ended the session; never answer with another end.
    _signalingEndSent = true;
    _cleanupNative(notifySignaling: false);
    final display = _formatRemoteEndReason(reason);
    _phase = SessionPhase.ended;
    _statusText = display;
    _errorMessage = display;
    notifyListeners();
  }

  void _fail(String message) {
    // Once the host created a session handle for us it keeps the slot until it
    // sees session_end; without `failed:true` the retry hits HOST_BUSY.
    if (_bridgeReached &&
        !_signalingEndSent &&
        _sessionId.isNotEmpty &&
        _request != null) {
      _signalingEndSent = true;
      signaling.sendSessionEnd(
        sessionId: _sessionId,
        targetDeviceId: _request!.targetDeviceId,
        reason: message,
        failed: true,
      );
    }
    _cleanupNative(notifySignaling: false);
    _phase = SessionPhase.failed;
    _statusText = message;
    _errorMessage = message;
    notifyListeners();
  }

  // ---------------------------------------------------------------------------
  // Input & Control Actions (called from UI)
  // ---------------------------------------------------------------------------

  void sendAbsoluteMouse(double normX, double normY) {
    if (_viewOnly || _sessionHandle == null) return;
    engine.sendMouseMove(
      _sessionHandle,
      absolute: true,
      x: normX.clamp(0.0, 1.0),
      y: normY.clamp(0.0, 1.0),
    );
  }

  void sendRelativeMouse(double dx, double dy) {
    if (_viewOnly || _sessionHandle == null) return;
    engine.sendMouseMove(_sessionHandle, absolute: false, x: dx, y: dy);
  }

  void sendMouseButton(int button, bool isDown) {
    if (_viewOnly || _sessionHandle == null) return;
    _finishMouseClick(button);
    engine.sendMouseButton(_sessionHandle, button: button, isDown: isDown);
  }

  void sendMouseClick(int button) {
    if (_viewOnly || _sessionHandle == null) return;
    sendMouseButton(button, true);
    _pendingMouseClicks[button] = Timer(
      const Duration(milliseconds: 24),
      () => _finishMouseClick(button),
    );
  }

  void _finishMouseClick(int button) {
    final pending = _pendingMouseClicks.remove(button);
    if (pending == null) return;
    pending.cancel();
    engine.sendMouseButton(_sessionHandle, button: button, isDown: false);
  }

  void sendMouseWheel({int dx = 0, int dy = 0}) {
    if (_viewOnly || _sessionHandle == null) return;
    engine.sendMouseWheel(_sessionHandle, dx: dx, dy: dy);
  }

  int _touchSeq = 0;

  /// Native Windows touch; only for hosts reporting
  /// [HostSessionStatusDto.touchInput].
  void sendTouch(List<TouchContact> contacts) {
    if (_viewOnly || _sessionHandle == null) return;
    _touchSeq = (_touchSeq + 1) & 0xFFFF;
    engine.sendTouch(_sessionHandle, seq: _touchSeq, contacts: contacts);
  }

  void _releasePinchCtrl() {
    _pinchCtrlReleaseTimer?.cancel();
    _pinchCtrlReleaseTimer = null;
    if (_pinchCtrlHeld) {
      _pinchCtrlHeld = false;
      sendKey(WinKeys.lCtrl, false);
    }
  }

  void _releaseAppSwitchAlt() {
    _appSwitchSafetyTimer?.cancel();
    _appSwitchSafetyTimer = null;
    _appSwitchTabPending = false;
    _appSwitchEndRequested = false;
    if (_appSwitchAltHeld) {
      _appSwitchAltHeld = false;
      sendKey(WinKeys.lAlt, false);
    }
  }

  void _armAppSwitchSafetyTimer() {
    _appSwitchSafetyTimer?.cancel();
    _appSwitchSafetyTimer = Timer(
      const Duration(seconds: 8),
      _releaseAppSwitchAlt,
    );
  }

  void _handleTouchpadGesture(String gesture, int delta) {
    if (_viewOnly || _sessionHandle == null) return;
    switch (gesture) {
      case 'task_view':
        sendCombo([WinKeys.lWin, WinKeys.tab]);
        break;
      case 'show_desktop':
        sendCombo([WinKeys.lWin, WinKeys.byLabel['D']!]);
        break;
      case 'switch_app_next':
        sendCombo([WinKeys.lAlt, WinKeys.tab]);
        break;
      case 'switch_app_prev':
        sendCombo([WinKeys.lAlt, WinKeys.lShift, WinKeys.tab]);
        break;
      case 'switch_app_start':
        final sess = _sessionHandle;
        if (sess == null) break;
        if (!_appSwitchAltHeld) {
          _appSwitchAltHeld = true;
          _appSwitchTabPending = true;
          _appSwitchEndRequested = false;
          sendKey(WinKeys.lAlt, true);
          _armAppSwitchSafetyTimer();
          final reverse = delta < 0;
          if (reverse) {
            sendKey(WinKeys.lShift, true);
          }
          Future.delayed(const Duration(milliseconds: 12), () {
            if (_disposed || _viewOnly || _sessionHandle != sess || !_appSwitchAltHeld) {
              return;
            }
            sendKey(WinKeys.tab, true);
            Future.delayed(const Duration(milliseconds: 42), () {
              if (_disposed || _sessionHandle != sess) return;
              sendKey(WinKeys.tab, false);
              if (reverse) {
                sendKey(WinKeys.lShift, false);
              }
              _appSwitchTabPending = false;
              if (_appSwitchEndRequested) {
                _releaseAppSwitchAlt();
              }
            });
          });
        }
        break;
      case 'switch_app_step':
        if (_appSwitchAltHeld && !_appSwitchTabPending && delta != 0) {
          _armAppSwitchSafetyTimer();
          final key = delta > 0 ? WinKeys.arrowRight : WinKeys.arrowLeft;
          final sess = _sessionHandle;
          sendKey(key, true);
          Future.delayed(const Duration(milliseconds: 28), () {
            if (_disposed || _sessionHandle != sess) return;
            sendKey(key, false);
          });
        }
        break;
      case 'switch_app_end':
        if (_appSwitchAltHeld) {
          if (_appSwitchTabPending) {
            _appSwitchEndRequested = true;
          } else {
            _releaseAppSwitchAlt();
          }
        }
        break;
      case 'desktop_left':
        sendCombo([WinKeys.lCtrl, WinKeys.lWin, WinKeys.arrowLeft]);
        break;
      case 'desktop_right':
        sendCombo([WinKeys.lCtrl, WinKeys.lWin, WinKeys.arrowRight]);
        break;
      case 'pinch_zoom':
        if (delta != 0) {
          final sess = _sessionHandle;
          _pinchCtrlReleaseTimer?.cancel();
          if (!_pinchCtrlHeld) {
            _pinchCtrlHeld = true;
            sendKey(WinKeys.lCtrl, true);
            Future.delayed(const Duration(milliseconds: 10), () {
              if (_disposed || _viewOnly || _sessionHandle != sess || sess == null) {
                return;
              }
              engine.sendMouseWheel(sess, dx: 0, dy: delta);
            });
          } else {
            engine.sendMouseWheel(sess, dx: 0, dy: delta);
          }
          _pinchCtrlReleaseTimer = Timer(
            const Duration(milliseconds: 180),
            _releasePinchCtrl,
          );
        }
        break;
      case 'pinch_zoom_end':
        if (_pinchCtrlHeld) {
          _pinchCtrlReleaseTimer?.cancel();
          _pinchCtrlReleaseTimer = Timer(
            const Duration(milliseconds: 35),
            _releasePinchCtrl,
          );
        }
        break;
    }
  }

  void sendKey(WinKeySpec key, bool isDown) {
    if (_viewOnly || _sessionHandle == null) return;
    engine.sendKey(
      _sessionHandle,
      vk: key.vk,
      scan: key.scan,
      isDown: isDown,
      isExtended: key.isExtended,
    );
  }

  void tapKey(WinKeySpec key) {
    sendKey(key, true);
    if (key.vk == WinKeys.backspace.vk) {
      // An IME may deliver multiple deletions in the same edit.
      sendKey(key, false);
    } else {
      Future.delayed(const Duration(milliseconds: 25), () => sendKey(key, false));
    }
  }

  void sendCombo(List<WinKeySpec> keys) {
    final sess = _sessionHandle;
    if (_viewOnly || sess == null || keys.isEmpty) return;
    if (keys.length == 1) {
      sendKey(keys.first, true);
      Future.delayed(const Duration(milliseconds: 40), () {
        if (_disposed || _sessionHandle != sess) return;
        sendKey(keys.first, false);
      });
      return;
    }
    final modifiers = keys.sublist(0, keys.length - 1);
    final triggerKey = keys.last;
    for (final k in modifiers) {
      sendKey(k, true);
    }
    Future.delayed(const Duration(milliseconds: 10), () {
      if (_disposed || _sessionHandle != sess) return;
      sendKey(triggerKey, true);
      Future.delayed(const Duration(milliseconds: 50), () {
        if (_disposed || _sessionHandle != sess) return;
        sendKey(triggerKey, false);
        Future.delayed(const Duration(milliseconds: 12), () {
          if (_disposed || _sessionHandle != sess) return;
          for (final k in modifiers.reversed) {
            sendKey(k, false);
          }
        });
      });
    });
  }

  void sendUnicodeText(String text) {
    if (_viewOnly || _sessionHandle == null || text.isEmpty) return;
    engine.sendUnicodeText(_sessionHandle, text);
  }

  /// Dismisses the Windows lock-screen curtain, clears any stray character if
  /// the password field was already focused, types [password] via the secure
  /// desktop input path, and presses Enter. The password is never logged.
  Future<bool> unlockHostWithPassword(String password) async {
    final sess = _sessionHandle;
    if (_viewOnly || sess == null || password.isEmpty) return false;
    bool alive() => !_disposed && _sessionHandle == sess;

    tapKey(WinKeys.space);
    await Future<void>.delayed(const Duration(milliseconds: 450));
    if (!alive()) return false;

    final keyA = WinKeys.byLabel['A'];
    if (keyA != null) {
      sendCombo([WinKeys.lCtrl, keyA]);
      await Future<void>.delayed(const Duration(milliseconds: 90));
      if (!alive()) return false;
    }

    tapKey(WinKeys.backspace);
    await Future<void>.delayed(const Duration(milliseconds: 80));
    if (!alive()) return false;

    sendUnicodeText(password);
    await Future<void>.delayed(const Duration(milliseconds: 120));
    if (!alive()) return false;

    tapKey(WinKeys.enter);
    return true;
  }

  Future<bool> refreshAccessibilityServiceStatus() async {
    if (!Platform.isAndroid) return false;
    final status = await platformBridge.getAccessibilityKeyboardStatus();
    if (!_disposed) {
      _accessibilityStatus = status;
      final enabled = status.isReady;
      if (_accessibilityServiceEnabled != enabled) {
        _accessibilityServiceEnabled = enabled;
      }
      notifyListeners();
    }
    return status.isReady;
  }

  void setAccessibilityKeyInterceptActive(bool active, {bool force = false}) {
    if (!Platform.isAndroid) return;
    if (!force && _a11yInterceptActive == active) return;
    _a11yInterceptActive = active;
    unawaited(platformBridge.setAccessibilityKeyInterceptActive(active));
    if (!active) {
      releaseHeldKeys();
    }
  }

  void releaseHeldKeys() {
    _pinchCtrlReleaseTimer?.cancel();
    _pinchCtrlReleaseTimer = null;
    _pinchCtrlHeld = false;
    _appSwitchSafetyTimer?.cancel();
    _appSwitchSafetyTimer = null;
    _appSwitchAltHeld = false;
    _appSwitchTabPending = false;
    _appSwitchEndRequested = false;
    _a11yHeldVks.clear();
    _recentA11yKeys.clear();
    if (_sessionHandle != null) {
      engine.releaseHeldInput(_sessionHandle, includeKeys: true);
    }
  }

  /// Prevents Flutter's HardwareKeyboard handler from double-sending a key that
  /// was already intercepted and forwarded by the Android accessibility service.
  bool shouldSuppressHardwareKey(WinKeySpec spec, {required bool isDown}) {
    if (!Platform.isAndroid) return false;
    final nowMs = DateTime.now().millisecondsSinceEpoch;
    final recent = _recentA11yKeys[spec.vk];
    if (recent != null &&
        recent.isDown == isDown &&
        nowMs - recent.atMs <= 150) {
      return true;
    }
    if (_a11yInterceptActive && isDown && _a11yHeldVks.contains(spec.vk)) {
      return true;
    }
    return false;
  }

  void applySettings(
    OsmiumSettings next, {
    bool updateVideo = false,
    bool updateDisplayMode = false,
    bool explicitScaleChange = false,
  }) {
    _settings = next;
    chatService.setLocalEnabled(next.enableRemoteChat);
    if (updateDisplayMode) {
      _sendDisplayMode(explicitScaleChange: explicitScaleChange);
    }
    if (updateVideo) {
      unawaited(platformBridge.setPreferredRefreshRate(next.desiredFps));
      _sendVideoParams(onRelay: _isVideoOnRelay);
    }
    notifyListeners();
  }

  void _sendDisplayMode({bool explicitScaleChange = false}) {
    final session = _sessionHandle;
    if (!Platform.isAndroid || session == null || isExtendedDisplay) return;
    final mode = _settings.displayResolutionMode.clamp(0, 2);
    var width = 0;
    var height = 0;
    var scalePercent = _settings.displayScalePercent;

    if (mode == 1) {
      final full = resolveFullScreenClientResolution(
        portrait: _orientationMode == 1,
      );
      width = full.width;
      height = full.height;
    } else if (mode == 2) {
      width = _settings.customHostWidth;
      height = _settings.customHostHeight;
    } else {
      // FollowHost: restore host's original scale unless the user explicitly
      // tapped a Windows DPI scale option while in FollowHost mode.
      if (!explicitScaleChange) {
        scalePercent = 0;
      }
    }

    engine.setDisplayMode(
      session,
      mode: mode,
      width: width,
      height: height,
      scalePercent: scalePercent,
    );
  }

  void _sendVideoParams({required bool onRelay, bool keepSizeAndFps = false}) {
    final session = _sessionHandle;
    if (session == null) return;
    final settings = _settings;

    final int targetWidth = keepSizeAndFps ? -1 : settings.desiredWidth;
    final int targetHeight = keepSizeAndFps ? -1 : settings.desiredHeight;
    final baseBitrateKbps = settings.streamBitrateKbps;

    engine.updateVideoParams(
      session,
      width: targetWidth,
      height: targetHeight,
      fps: keepSizeAndFps ? 0 : settings.desiredFps,
      bitrateKbps: onRelay
          ? baseBitrateKbps.clamp(
              1,
              settings.useCustomAliyunRelay
                  ? 50000
                  : signaling.relayBitrateLimitKbps(_sessionId),
            )
          : baseBitrateKbps,
      hdr: settings.enableHdr,
      yuv444: settings.enableYuv444,
      matchClientResolution: false,
      fixedBitrate: !settings.adaptiveBitrateControl,
    );
  }

  void switchDisplay(int displayIndex) {
    if (_sessionHandle == null || isExtendedDisplay) return;
    engine.switchDisplay(_sessionHandle, displayIndex);
    profile.displayIndex = displayIndex;
    _saveProfile();
    _emitToast('正在切换显示器${displayIndex + 1}');
  }

  void toggleMute() {
    _audioMuted = !_audioMuted;
    profile.audioMuted = _audioMuted;
    _saveProfile();
    engine.setAudioMute(_sessionHandle, _audioMuted);
    notifyListeners();
  }

  void toggleVirtualSpeaker() {
    _virtualSpeaker = !_virtualSpeaker;
    profile.virtualSpeaker = _virtualSpeaker;
    _saveProfile();
    engine.setVirtualAudio(
      _sessionHandle,
      virtualSpeaker: _virtualSpeaker,
      virtualMic: _micEnabled,
    );
    notifyListeners();
  }

  Future<void> toggleMicPassthrough() async {
    final session = _sessionHandle;
    final enabled = !_micEnabled;
    if (enabled) {
      final status = await Permission.microphone.request();
      if (!status.isGranted) {
        _emitToast('请授予麦克风权限');
        return;
      }
      if (_disposed || _sessionHandle != session) return;
      if (!await platformBridge.setMicrophoneAudioSession(true)) {
        _emitToast('无法启动麦克风');
        return;
      }
    }
    if (_disposed || _sessionHandle != session) return;
    _micEnabled = enabled;
    profile.micEnabled = _micEnabled;
    _saveProfile();
    engine.setVirtualAudio(
      _sessionHandle,
      virtualSpeaker: _virtualSpeaker,
      virtualMic: _micEnabled,
    );
    engine.setMicCaptureEnabled(_sessionHandle, _micEnabled);
    if (!enabled) unawaited(platformBridge.setMicrophoneAudioSession(false));
    notifyListeners();
  }

  Future<void> setPointerCaptureDesired(bool desired) async {
    if (!Platform.isAndroid || _disposed || _sessionHandle == null) return;
    final effective = desired && !_hostStatus.requiresSecureDesktopInput;
    if (_pointerCaptureActive == effective) return;
    final ok = await platformBridge.setPointerCapture(effective);
    if (_disposed || _sessionHandle == null) return;
    _setPointerCaptureActive(ok);
  }

  Future<void> togglePointerCapture() async {
    final next = !_pointerCaptureActive;
    if (next && _hostStatus.requiresSecureDesktopInput) return;
    final ok = await platformBridge.setPointerCapture(next);
    if (_disposed || _sessionHandle == null) return;
    if (Platform.isIOS) {
      // UIKit reports the actual lock state through NativePointerCaptureEvent.
      if (next && !ok) _emitToast('请连接支持捕获的外接鼠标');
      return;
    }
    _setPointerCaptureActive(ok);
  }

  void setHostMuteEnabled(bool muted, {OsmiumSettings? nextSettings}) {
    if (nextSettings != null) {
      _settings = nextSettings;
    }
    if (_sessionHandle == null || isExtendedDisplay) return;
    sendSystemAction(muted ? 8 : 9);
    notifyListeners();
  }

  void _setPointerCaptureActive(bool active) {
    if (_pointerCaptureActive == active) return;
    _pointerCaptureActive = active;
    _capturedMouseRemainderX = 0;
    _capturedMouseRemainderY = 0;
    engine.setMouseMode(
      _sessionHandle,
      mouseMode: active ? 1 : 0,
      hideHostCursor: false,
    );
    notifyListeners();
  }

  /// Stops (or resumes) sending input while keeping the picture live.
  void toggleViewOnly() {
    if (viewOnlyLocked) return;
    _viewOnly = !_viewOnly;
    notifyListeners();
  }

  Future<void> cycleOrientation() async {
    if (_phase != SessionPhase.streaming || _cancelling) return;
    _orientationMode = (_orientationMode + 1) % 3;
    profile.orientationMode = _orientationMode;
    _saveProfile();
    await platformBridge.setOrientationLock(_orientationMode);
    if (!_disposed) notifyListeners();
  }

  bool get canTogglePrivacyScreen {
    final status = _hostStatus;
    return !_viewOnly &&
        status.allowPrivacyScreen &&
        (!status.requiresSecureDesktopInput || status.privacyScreenActive);
  }

  void togglePrivacyScreen() {
    if (!canTogglePrivacyScreen) return;
    final enable = !_hostStatus.privacyScreenActive;
    profile.privacyScreen = enable;
    _saveProfile();
    // Wire SystemActionId values shared with the Windows host.
    sendSystemAction(enable ? 6 : 7);
  }

  /// Re-applies the last session's choices once video flows: the host's
  /// privacy screen needs an active capture.
  void _restoreProfile() {
    if (_profileRestored || !_hasReceivedFirstFrame || _sessionHandle == null) {
      return;
    }
    _profileRestored = true;
    if (isExtendedDisplay) return;
    final display = profile.displayIndex;
    if (display != null &&
        display != _hostStatus.activeDisplayIndex &&
        _hostStatus.displays.any((d) => d.index == display)) {
      switchDisplay(display);
    }
    if (profile.privacyScreen == true &&
        canTogglePrivacyScreen &&
        !_hostStatus.privacyScreenActive) {
      sendSystemAction(6);
    }
    if (profile.audioMuted == true && !_audioMuted) toggleMute();
    if (_settings.muteHostAudio && !_hostStatus.hostMuted) {
      sendSystemAction(8);
    } else {
      final speaker = profile.virtualSpeaker;
      if (speaker != null && speaker != _virtualSpeaker) toggleVirtualSpeaker();
    }
    if (profile.micEnabled == true && !_micEnabled) {
      unawaited(toggleMicPassthrough());
    }
  }

  void sendSystemAction(int action) {
    engine.sendSystemAction(_sessionHandle, action);
  }

  Future<void> _rebindSurfaceForRecovery() async {
    if (_disposed || _sessionHandle == null) return;
    final handleId = await platformBridge.rebindSurface();
    if (_disposed || _sessionHandle == null || handleId == 0) return;
    _surfaceHandleId = handleId;
    engine.updateSurface(_sessionHandle, handleId);
    engine.requestIdr(_sessionHandle);
  }

  Future<void> onSessionAppResumed() async {
    if (_disposed || _sessionHandle == null || _phase != SessionPhase.streaming) {
      return;
    }
    if (_surfaceHandleId == 0) {
      await _rebindSurfaceForRecovery();
      return;
    }
    engine.requestIdr(_sessionHandle);
  }

  void requestIdr() {
    if (_sessionHandle == null) return;
    if (_surfaceHandleId == 0) {
      unawaited(_rebindSurfaceForRecovery());
    }
    engine.requestIdr(_sessionHandle);
  }

  Future<void> pushLocalClipboard() async {
    final data = await Clipboard.getData(Clipboard.kTextPlain);
    final text = data?.text ?? '';
    if (text.isEmpty) {
      _emitToast('剪贴板为空');
      return;
    }
    _auxChannel?.sendClipboardText(text);
    _emitToast('已发送到远端剪贴板');
  }

  Future<void> sendFile(File file) async {
    if (_auxChannel == null) return;
    await _auxChannel!.sendFile(file);
  }

  static const int _rdOpMountRequest = 0x01;
  static const int _rdOpUnmountRequest = 0x02;
  static const int _rdOpMountStatus = 0x03;

  Future<void> mountRemoteDrive({bool pickNew = false}) async {
    if (!Platform.isAndroid || _viewOnly || _auxChannel == null || _remoteDriveBusy) {
      return;
    }
    _remoteDriveBusy = true;
    _remoteDriveError = null;
    notifyListeners();

    try {
      RemoteDriveFolderInfo? folder;
      if (!pickNew) {
        folder = await platformBridge.getSavedRemoteDrive();
      }
      folder ??= await platformBridge.pickRemoteDriveFolder();
      if (_disposed || folder == null) {
        _remoteDriveBusy = false;
        notifyListeners();
        return;
      }

      final active = await platformBridge.setRemoteDriveActive(folder.uri);
      if (_disposed || !active || _auxChannel == null) {
        _remoteDriveBusy = false;
        _emitToast('无法访问所选目录，请重新选择');
        notifyListeners();
        return;
      }

      _remoteDriveLabel = folder.label;
      final metaJson = utf8.encode(
        jsonEncode({
          'label': folder.label,
          'readOnly': false,
          'totalBytes': folder.totalBytes,
          'freeBytes': folder.freeBytes,
        }),
      );
      final pkt = Uint8List(9 + metaJson.length);
      pkt[0] = _rdOpMountRequest;
      pkt.setAll(9, metaJson);
      _auxChannel!.sendRemoteDrivePacket(pkt);
      _restartEventPollTimer();

      _remoteDriveMountTimer?.cancel();
      _remoteDriveMountTimer = Timer(const Duration(seconds: 10), () {
        if (_disposed || !_remoteDriveBusy) return;
        _remoteDriveBusy = false;
        _remoteDriveError = 'TIMEOUT';
        _restartEventPollTimer();
        _emitToast('挂载超时，请确认电脑端已更新到 v1.5.1 且已安装 WinFsp');
        notifyListeners();
      });
      notifyListeners();
    } catch (_) {
      _remoteDriveBusy = false;
      _restartEventPollTimer();
      notifyListeners();
    }
  }

  Future<void> unmountRemoteDrive() async {
    if (!Platform.isAndroid) return;
    _remoteDriveMountTimer?.cancel();
    _remoteDriveMountTimer = null;
    if (_auxChannel != null && (_remoteDriveMounted || _remoteDriveBusy)) {
      final pkt = Uint8List(9);
      pkt[0] = _rdOpUnmountRequest;
      _auxChannel!.sendRemoteDrivePacket(pkt);
    }
    await platformBridge.setRemoteDriveActive(null);
    if (_disposed) return;
    _remoteDriveMounted = false;
    _remoteDriveBusy = false;
    _remoteDriveMountPoint = '';
    _remoteDriveError = null;
    _restartEventPollTimer();
    _emitToast('已卸载远程磁盘');
    notifyListeners();
  }

  void _handleRemoteDrivePacket(Uint8List packet) {
    if (_disposed || packet.length < 9) return;
    final op = packet[0];
    if (op == _rdOpMountStatus) {
      _remoteDriveMountTimer?.cancel();
      _remoteDriveMountTimer = null;
      _remoteDriveBusy = false;
      try {
        final map = jsonDecode(
          utf8.decode(packet.sublist(9), allowMalformed: true),
        ) as Map<String, dynamic>;
        final mounted = map['mounted'] == true;
        final mp = map['mountPoint']?.toString() ?? '';
        final label = map['label']?.toString() ?? _remoteDriveLabel;
        final code = map['code']?.toString() ?? '';
        final message = map['message']?.toString() ?? '';

        _remoteDriveMounted = mounted;
        _remoteDriveMountPoint = mounted ? mp : '';
        if (label.isNotEmpty) _remoteDriveLabel = label;
        _remoteDriveError = mounted ? null : code;

        if (mounted) {
          _emitToast('已映射至电脑 $mp 盘（$label）');
        } else if (code == 'WINFSP_NOT_INSTALLED') {
          unawaited(platformBridge.setRemoteDriveActive(null));
          _emitToast('电脑端未安装 WinFsp 虚拟盘驱动，请在电脑端 Osmium 设置中一键安装');
        } else if (code != 'UNMOUNTED' && message.isNotEmpty) {
          unawaited(platformBridge.setRemoteDriveActive(null));
          _emitToast(message);
        }
      } catch (_) {}
      _restartEventPollTimer();
      notifyListeners();
      return;
    }

    // Filesystem RPC request from Windows WinFsp host: execute on Android SAF background pool.
    unawaited(_dispatchRemoteDriveRpc(packet));
  }

  void _restartEventPollTimer() {
    _eventPollTimer?.cancel();
    _eventPollTimer = null;
    if (_disposed || _sessionHandle == null) return;
    final fastPoll = _remoteDriveMounted || _remoteDriveBusy;
    _eventPollTimer = Timer.periodic(
      Duration(milliseconds: fastPoll ? 2 : 16),
      (_) => _drainNativeEvents(),
    );
  }

  void _drainNativeEvents() {
    final sess = _sessionHandle;
    if (sess == null || _disposed) return;
    final maxPerTick = (_remoteDriveMounted || _remoteDriveBusy) ? 512 : 64;
    for (var i = 0; i < maxPerTick; i++) {
      final ev = engine.pollEvent(sess);
      if (ev == null) break;
      switch (ev.type) {
        case 1: // FirstFrameRendered
          if (!_hasReceivedFirstFrame) {
            _hasReceivedFirstFrame = true;
            _confirmSessionAfterFirstFrame();
            _requestTextFocus();
            notifyListeners();
          }
          break;
        case 2: // HostStatusJson
          try {
            final map =
                jsonDecode(utf8.decode(ev.payload)) as Map<String, dynamic>;
            final next = HostSessionStatusDto.fromJson(map);
            final prev = _hostStatus;
            final actionChanged = next.lastAction.isNotEmpty &&
                ((next.lastActionSeq > 0 &&
                        next.lastActionSeq != prev.lastActionSeq) ||
                    next.lastAction != prev.lastAction);
            final sizeChanged =
                next.streamWidth != prev.streamWidth ||
                next.streamHeight != prev.streamHeight;
            _hostStatus = next;
            _virtualSpeaker = next.virtualSpeakerActive;
            if (next.requiresSecureDesktopInput && _pointerCaptureActive) {
              unawaited(togglePointerCapture());
            }
            if (actionChanged) {
              if (next.lastAction == 'VIRTUAL_SPEAKER_ROUTE_FAILED') {
                _emitToast('被控端静音切换失败，请重试');
              } else if (next.lastAction == 'VIRTUAL_AUDIO_ATTACH_FAILED') {
                _emitToast('被控端虚拟音频设备挂载失败，请重试');
              } else if (next.lastAction == 'AUDIO_DRIVER_UNAVAILABLE') {
                _emitToast('被控端虚拟音频驱动未就绪，无法启用');
              } else if (next.lastAction == 'CLIENT_RES_VDD_UNAVAILABLE') {
                _emitToast('被控端不支持该分辨率且虚拟屏驱动未就绪，已保持原分辨率');
              }
            }
            _restoreProfile();
            if (sizeChanged &&
                next.streamWidth > 0 &&
                next.streamHeight > 0) {
              platformBridge.resizeSurface(
                width: next.streamWidth,
                height: next.streamHeight,
              );
            }
            notifyListeners();
          } catch (_) {}
          break;
        case 3: // AuxData
          _auxChannel?.handleIncomingPacket(ev.payload);
          break;
        case 6: // HostTextFocus
          final next = HostTextFocus.fromBytes(ev.payload);
          if (next == null) break;
          _textFocusAnswered = true;
          if (next != _textFocus) {
            _textFocus = next;
            notifyListeners();
          }
          break;
        case 4: // SessionEnded
          final reason = utf8.decode(ev.payload, allowMalformed: true);
          _handleRemoteEnded(reason.isNotEmpty ? reason : '连接已断开');
          break;
        case 5: // RelayOutgoingPacket
          final ws = _relayWs;
          if (ws != null &&
              ws.readyState == WebSocket.open &&
              ev.payload.isNotEmpty) {
            final framed = Uint8List(2 + ev.payload.length);
            ByteData.sublistView(framed)
                .setUint16(0, ev.payload.length, Endian.little);
            framed.setAll(2, ev.payload);
            try {
              ws.add(framed);
            } catch (_) {}
          }
          break;
        case 7: // RequestSurfaceRebind (native watchdog detected stale/missing surface)
          unawaited(_rebindSurfaceForRecovery());
          break;
        case 8: // HostCursorShape
          if (ev.flags != _remoteCursorShape) {
            _remoteCursorShape = ev.flags;
            notifyListeners();
          }
          break;
        case 9: // HostGamepadRumble
          if (!_viewOnly && ev.payload.length == 2) {
            unawaited(platformBridge.setGamepadRumble(ev.payload[0], ev.payload[1]));
          }
          break;
      }
    }
  }

  Future<void> _dispatchRemoteDriveRpc(Uint8List packet) async {
    final resp = await platformBridge.handleRemoteDriveRpc(packet);
    if (_disposed || resp == null || resp.length < 9) return;
    _auxChannel?.sendRemoteDrivePacket(resp);
  }

  Future<void> disconnect({
    bool notifySignaling = true,
    bool resetState = true,
  }) async {
    _cancelling = true;
    await _cleanupNative(notifySignaling: notifySignaling);
    if (resetState && !_disposed) {
      _phase = SessionPhase.idle;
      _statusText = '';
      _errorMessage = null;
      notifyListeners();
    }
  }

  Future<void> _cleanupNative({required bool notifySignaling}) async {
    chatService.destroyCurrentSession();
    unawaited(platformBridge.chatCancelVoiceRecord());
    unawaited(platformBridge.chatStopWavPlayback());
    _remoteDriveMountTimer?.cancel();
    _remoteDriveMountTimer = null;
    if (_remoteDriveMounted || _remoteDriveBusy) {
      _remoteDriveMounted = false;
      _remoteDriveBusy = false;
      _remoteDriveMountPoint = '';
      _remoteDriveError = null;
      unawaited(platformBridge.setRemoteDriveActive(null));
    }
    final restoreOrientation = platformBridge.setOrientationLock(0);
    unawaited(platformBridge.setRemoteSessionActive(false));
    _eventPollTimer?.cancel();
    _eventPollTimer = null;
    _textFocusTimer?.cancel();
    _textFocusTimer = null;
    _textFocusAnswered = false;
    _textFocus = HostTextFocus.none;
    _remoteCursorShape = 32512;
    _statsTimer?.cancel();
    _statsTimer = null;
    _videoCommunityRelay?.close();
    _videoCommunityRelay = null;
    _audioCommunityRelay?.close();
    _audioCommunityRelay = null;
    _relayBound.clear();
    _relayPumpTimer?.cancel();
    _relayPumpTimer = null;
    _relaySilenceTimer?.cancel();
    _relaySilenceTimer = null;
    _videoRouteTimer?.cancel();
    _videoRouteTimer = null;
    _videoRelayLocation = '';
    _audioRelayPumpTimer?.cancel();
    _audioRelayPumpTimer = null;
    _audioTransportConnected = false;
    _audioTransportAttached = false;

    await _nativeInputSub?.cancel();
    _nativeInputSub = null;
    await _sessionEndSub?.cancel();
    _sessionEndSub = null;
    await _relayBitrateSub?.cancel();
    _relayBitrateSub = null;
    await _sessionEstablishedSub?.cancel();
    _sessionEstablishedSub = null;
    await _auxClipSub?.cancel();
    _auxClipSub = null;
    await _auxFilesSub?.cancel();
    _auxFilesSub = null;
    await _auxWallpaperSub?.cancel();
    _auxWallpaperSub = null;
    await _auxRemoteDriveSub?.cancel();
    _auxRemoteDriveSub = null;
    await _auxProgressSub?.cancel();
    _auxProgressSub = null;

    _auxChannel?.dispose();
    _auxChannel = null;

    if (notifySignaling &&
        !_signalingEndSent &&
        _sessionId.isNotEmpty &&
        _request != null) {
      _signalingEndSent = true;
      signaling.sendSessionEnd(
        sessionId: _sessionId,
        targetDeviceId: _request!.targetDeviceId,
        reason: '用户主动断开',
      );
    }

    _pinchCtrlReleaseTimer?.cancel();
    _pinchCtrlReleaseTimer = null;
    _pinchCtrlHeld = false;
    _appSwitchSafetyTimer?.cancel();
    _appSwitchSafetyTimer = null;
    _appSwitchAltHeld = false;
    _appSwitchTabPending = false;
    _appSwitchEndRequested = false;
    _a11yHeldVks.clear();
    _recentA11yKeys.clear();
    if (_a11yInterceptActive) {
      _a11yInterceptActive = false;
      await platformBridge.setAccessibilityKeyInterceptActive(false);
    }

    if (_pointerCaptureActive) {
      _pointerCaptureActive = false;
      await platformBridge.setPointerCapture(false);
    }

    for (final button in _pendingMouseClicks.keys.toList()) {
      _finishMouseClick(button);
    }
    if (_sessionHandle != null) {
      engine.stopSession(_sessionHandle);
      _sessionHandle = null;
    }

    try {
      await _relayWs?.close();
    } catch (_) {}
    _relayWs = null;

    try {
      await _audioRelayWs?.close();
    } catch (_) {}
    _audioRelayWs = null;

    final audioTransport = _audioTransportHandle;
    _audioTransportHandle = null;
    if (audioTransport != null) {
      if (_nativeOpsInFlight.contains(audioTransport.address)) {
        _deferredTransportDestroy[audioTransport.address] = audioTransport;
      } else {
        engine.destroyTransport(audioTransport);
      }
    }

    final transport = _transportHandle;
    _transportHandle = null;
    if (transport != null) {
      // An Isolate.run FFI call may still hold this transport. Defer the
      // destroy until it returns; _runTransportOp performs it from its finally.
      if (_nativeOpsInFlight.contains(transport.address)) {
        _deferredTransportDestroy[transport.address] = transport;
      } else {
        engine.destroyTransport(transport);
      }
    }

    if (_keyPair != null) {
      engine.destroyKeyPair(_keyPair!.handle);
      _keyPair = null;
    }

    if (_textureId != null) {
      _textureId = null;
      _surfaceHandleId = 0;
      await platformBridge.destroySurface();
    }

    await restoreOrientation;
    await platformBridge.setPreferredRefreshRate(0);
    await platformBridge.setImmersiveMode(false);
    try {
      await WakelockPlus.disable();
    } catch (_) {}
  }

  @override
  void dispose() {
    _disposed = true;
    disconnect(notifySignaling: true, resetState: false);
    chatService.dispose();
    super.dispose();
  }
}

class _TimeoutSentinel {
  const _TimeoutSentinel();
}

class _SignalingLostSentinel {
  const _SignalingLostSentinel();
}
