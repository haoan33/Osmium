import 'dart:async';
import 'dart:convert';
import 'dart:ffi';
import 'dart:io';
import 'dart:isolate';
import 'dart:math';

import 'package:flutter/foundation.dart';

import '../../core/models/device_identity.dart';
import '../../core/models/osmium_settings.dart';
import '../engine/osmium_engine.dart';
import '../engine/platform_bridge.dart';
import '../signaling/signaling_client.dart';
import 'aux_channel.dart';
import 'host_file_workspace.dart';
import 'community_relay_connection.dart';
import 'host_capture_config.dart';
import 'host_port_mapping.dart';
import 'relay_packets.dart';
import 'remote_chat_service.dart';
import 'session_clipboard.dart';

class ExtendedDisplaySessionInfo {
  const ExtendedDisplaySessionInfo({
    required this.sessionId,
    required this.clientDeviceId,
    required this.clientDeviceName,
    required this.slotId,
    required this.displayId,
    required this.width,
    required this.height,
    required this.refreshRate,
    required this.startedAt,
    this.streaming = false,
  });

  final String sessionId;
  final String clientDeviceId;
  final String clientDeviceName;
  final int slotId;
  final int displayId;
  final int width;
  final int height;
  final int refreshRate;
  final DateTime startedAt;
  final bool streaming;

  ExtendedDisplaySessionInfo copyWith({
    int? displayId,
    int? width,
    int? height,
    int? refreshRate,
    bool? streaming,
  }) => ExtendedDisplaySessionInfo(
    sessionId: sessionId,
    clientDeviceId: clientDeviceId,
    clientDeviceName: clientDeviceName,
    slotId: slotId,
    displayId: displayId ?? this.displayId,
    width: width ?? this.width,
    height: height ?? this.height,
    refreshRate: refreshRate ?? this.refreshRate,
    startedAt: startedAt,
    streaming: streaming ?? this.streaming,
  );
}

class HostSessionController extends ChangeNotifier {
  static const int maxConcurrentExtendedDisplays = 8;

  HostSessionController(
    this._signaling,
    this._engine,
    this._platform,
    this._settings, {
    this._chatService,
    this._persistCode,
    Future<(int, String)?> Function(String? stun, int port)? createTransport,
    Future<(int, String)?> Function()? createLocalTransport,
    Future<bool> Function(int address, Uint8List token, String candidates)?
    punchPeer,
    Future<VirtualDisplayCreateResult?> Function({
      required int slotId,
      required int width,
      required int height,
      required int refreshHz,
      int physicalWidthMm,
      int physicalHeightMm,
    })?
    createVirtualDisplay,
    void Function(int slotId)? destroyVirtualDisplay,
    Future<(int, int)> Function(
      int address,
      Uint8List tag,
      bool viewOnly,
      bool showCursor,
      int timeout,
      HostCaptureConfig capture,
      int targetDisplayId,
    )?
    startHostExtended,
    Future<void> Function(int address)? stopHost,
  }) : _createTransportFn = createTransport ?? _createTransport,
       _createLocalTransportFn = createLocalTransport ?? _createLocalTransport,
       _punchFn = punchPeer ?? _punch,
       _createVirtualDisplayFn = createVirtualDisplay,
       _destroyVirtualDisplayFn = destroyVirtualDisplay,
       _startHostExtendedFn = startHostExtended ?? _startHostExtended,
       _stopHostFn = stopHost ?? _stopHost {
    _incoming = _signaling.incomingConnectStream.listen(_connect);
    _ended = _signaling.sessionEndedStream.listen((event) {
      final sid = event.$1.toUpperCase();
      final ext = _extendedDisplays[sid];
      if (ext != null) {
        if (event.$2 == SignalingClient.peerOfflineReason &&
            ext.relay == null) {
          return;
        }
        disconnectExtendedDisplay(sid, notifyPeer: false);
        return;
      }
      if (_attempt?.request.sessionId == sid) {
        _end(notifyPeer: false);
      }
    });
  }

  final SignalingClient _signaling;
  final OsmiumEngine _engine;
  final PlatformBridge _platform;
  final OsmiumSettings Function() _settings;
  final RemoteChatService? _chatService;
  final Future<(int, String)?> Function(String? stun, int port)
  _createTransportFn;
  final Future<(int, String)?> Function() _createLocalTransportFn;
  final Future<bool> Function(int address, Uint8List token, String candidates)
  _punchFn;
  final Future<VirtualDisplayCreateResult?> Function({
    required int slotId,
    required int width,
    required int height,
    required int refreshHz,
    int physicalWidthMm,
    int physicalHeightMm,
  })?
  _createVirtualDisplayFn;
  final void Function(int slotId)? _destroyVirtualDisplayFn;
  final Future<(int, int)> Function(
    int address,
    Uint8List tag,
    bool viewOnly,
    bool showCursor,
    int timeout,
    HostCaptureConfig capture,
    int targetDisplayId,
  )
  _startHostExtendedFn;
  final Future<void> Function(int address) _stopHostFn;
  late final StreamSubscription<IncomingConnectEvent> _incoming;
  late final StreamSubscription<(String, String)> _ended;
  _HostAttempt? _attempt;
  final Map<String, _ExtendedDisplayRuntime> _extendedDisplays = {};
  bool _enabled = false, _changing = false, _disposed = false;
  bool _controllerOpen = false;
  String _code = '';
  String? _error;

  final Future<void> Function(String)? _persistCode;
  Future<void> _codeWrite = Future.value();

  void initializeTemporaryCode(String saved) {
    if (_enabled || _code.isNotEmpty) return;
    if (_settings().accessCodeRefreshPolicy !=
            AccessCodeRefreshPolicy.onAppStartup &&
        RegExp(r'^[A-Z0-9]{6}$').hasMatch(saved)) {
      _code = saved;
    } else {
      _rotateCode();
    }
  }

  void _rotateCode() {
    final code = _code = DeviceIdentity.generateAccessCode();
    final persist = _persistCode;
    if (persist != null) {
      _codeWrite = _codeWrite
          .then((_) => persist(code))
          .catchError((Object _) {});
    }
  }

  bool get enabled => _enabled;
  bool get canAcceptConnection =>
      _enabled && !_controllerOpen && _attempt == null;
  bool get changing => _changing;
  String get code => _enabled ? _code : '';
  String? get error => _error;
  String? get controllerName => _attempt?.request.clientName;
  IncomingConnectEvent? get controllerRequest => _attempt?.request;

  /// Keychain-backed fixed code; used only with
  /// [OsmiumSettings.useFixedAccessCode].
  String fixedAccessCode = '';

  /// Shown on this Mac before a code-verified peer connects when
  /// [OsmiumSettings.requireApprovalDialog] is on; resolves true to allow.
  Future<bool> Function(IncomingConnectEvent request)? confirmIncoming;
  Future<bool> Function(IncomingConnectEvent request, String address, int port)?
  confirmPortMapping;
  String? get sessionId => _attempt?.request.sessionId;
  bool get streaming => _attempt?.streaming == true;
  bool get windowLocked => _attempt?.lockWindow == true;
  DateTime? get streamingSince => _attempt?.streamingSince;
  bool get canSendClipboard =>
      streaming && _attempt?.aux?.canSendClipboard == true;
  bool get canSendFile => streaming && _attempt?.aux?.canSendFile == true;
  AuxTransferProgressEvent? get transfer => _attempt?.transfer;

  bool get isVirtualDisplaySupported => _engine.isVirtualDisplaySupported;

  List<ExtendedDisplaySessionInfo> get activeExtendedDisplays {
    final list = _extendedDisplays.values.map((r) => r.info).toList()
      ..sort((a, b) => a.startedAt.compareTo(b.startedAt));
    return list;
  }

  bool isDeviceExtendedDisplayActive(String deviceId) {
    final norm = DeviceIdentity.normalizeDeviceId(deviceId);
    if (norm.isEmpty) return false;
    return _extendedDisplays.values.any(
      (r) =>
          DeviceIdentity.normalizeDeviceId(r.info.clientDeviceId) == norm &&
          r.active,
    );
  }

  ExtendedDisplaySessionInfo? findExtendedDisplayByDevice(String deviceId) {
    final norm = DeviceIdentity.normalizeDeviceId(deviceId);
    if (norm.isEmpty) return null;
    for (final r in _extendedDisplays.values) {
      if (DeviceIdentity.normalizeDeviceId(r.info.clientDeviceId) == norm &&
          r.active) {
        return r.info;
      }
    }
    return null;
  }

  Future<({bool hasScreen, bool hasInput})> _queryHostPermissions() async {
    final status = await _platform.hostPermissionStatus();
    if (status.isNotEmpty) {
      return (
        hasScreen: status['screen'] == true,
        hasInput: status['input'] == true,
      );
    }
    final perm = await _platform.hostPermissions();
    return (
      hasScreen: perm == 'ready' || perm == 'input',
      hasInput: perm == 'ready',
    );
  }

  Future<({bool ok, String code, String message})>
  inviteDeviceAsExtendedDisplay({
    required String targetDeviceId,
    String? localDeviceName,
    bool isLoggedIn = true,
    bool peerOnline = true,
    bool peerSupported = true,
  }) async {
    final normTarget = DeviceIdentity.normalizeDeviceId(targetDeviceId);
    if (normTarget.isEmpty) {
      return (ok: false, code: 'INVALID_DEVICE_ID', message: '目标设备识别码无效');
    }
    if (!isLoggedIn || !_signaling.isAccountAuthenticated) {
      return (
        ok: false,
        code: 'ACCOUNT_AUTH_REQUIRED',
        message: '需要登录同一账号后才能使用无线扩展显示器',
      );
    }
    if (!peerOnline) {
      return (ok: false, code: 'DEVICE_OFFLINE', message: '目标设备当前不在线');
    }
    if (!peerSupported) {
      return (
        ok: false,
        code: 'UNSUPPORTED_TARGET_PLATFORM',
        message: '仅支持将同账号下的手机、平板或 macOS 设备作为无线扩展显示器',
      );
    }
    if (isDeviceExtendedDisplayActive(normTarget)) {
      return (ok: true, code: 'ALREADY_CONNECTED', message: '该设备已作为扩展屏连接');
    }
    if (_extendedDisplays.length >= maxConcurrentExtendedDisplays) {
      return (
        ok: false,
        code: 'LIMIT_REACHED',
        message: '已达到最多 $maxConcurrentExtendedDisplays 块无线扩展屏的上限',
      );
    }
    final perms = await _queryHostPermissions();
    if (!_engine.isVirtualDisplaySupported || !perms.hasScreen) {
      return (
        ok: false,
        code: 'DRIVER_UNAVAILABLE',
        message: !_engine.isVirtualDisplaySupported
            ? '当前 macOS 版本不支持虚拟扩展显示器（需要 macOS 12.3 及以上）'
            : '请先在系统设置中授予 Osmium 屏幕录制权限',
      );
    }

    final rng = Random.secure();
    final inviteId = List<int>.generate(
      16,
      (_) => rng.nextInt(256),
    ).map((b) => b.toRadixString(16).padLeft(2, '0')).join();
    final replyComp = Completer<ExtendedDisplayInviteReplyEvent>();
    final sub = _signaling.extendedDisplayInviteReplyStream.listen((reply) {
      if (!replyComp.isCompleted &&
          reply.inviteId.toLowerCase() == inviteId.toLowerCase()) {
        replyComp.complete(reply);
      }
    });
    try {
      final sent = _signaling.sendExtendedDisplayInvite(
        inviteId: inviteId,
        targetDeviceId: normTarget,
        hostDeviceName: localDeviceName,
      );
      if (!sent) {
        return (ok: false, code: 'SIGNALING_OFFLINE', message: '信令连接不可用，请重试');
      }
      final reply = await replyComp.future.timeout(
        const Duration(seconds: 45),
        onTimeout: () => ExtendedDisplayInviteReplyEvent(
          inviteId: inviteId,
          targetDeviceId: normTarget,
          accepted: false,
          code: 'TIMEOUT',
          reason: 'TIMEOUT',
        ),
      );
      if (!reply.accepted) {
        final code = reply.reason.isNotEmpty
            ? reply.reason
            : (reply.code.isNotEmpty ? reply.code : 'DECLINED');
        final msg = switch (code.toUpperCase()) {
          'TIMEOUT' => '等待目标设备确认超时',
          'USER_DECLINED' || 'DECLINED' => '对方已拒绝作为扩展屏连接',
          'BUSY' => '目标设备当前正忙，无法作为扩展屏',
          'DEVICE_OFFLINE' => '目标设备当前不在线',
          _ => '邀请失败：$code',
        };
        return (ok: false, code: code, message: msg);
      }
      return (ok: true, code: 'ACCEPTED', message: '');
    } finally {
      await sub.cancel();
    }
  }

  void disconnectExtendedDisplay(String sessionId, {bool notifyPeer = true}) {
    final sid = sessionId.toUpperCase();
    final rt = _extendedDisplays[sid];
    if (rt == null || !rt.active) return;
    rt.notifyPeerOnCleanup = notifyPeer;
    rt.cancelled.complete();
    final transport = rt.transport;
    if (transport != null) _engine.cancelHostTransport(transport);
    if (notifyPeer) {
      rt.notifyPeerOnCleanup = false;
      _signaling.sendSessionEnd(
        sessionId: rt.request.sessionId,
        targetDeviceId: rt.request.clientId,
        reason: 'Host disconnected extended display',
        role: 'host',
        failed: false,
      );
    }
  }

  void disconnectExtendedDisplayByDevice(
    String deviceId, {
    bool notifyPeer = true,
  }) {
    final norm = DeviceIdentity.normalizeDeviceId(deviceId);
    if (norm.isEmpty) return;
    final matching = _extendedDisplays.entries
        .where(
          (e) =>
              DeviceIdentity.normalizeDeviceId(e.value.info.clientDeviceId) ==
              norm,
        )
        .map((e) => e.key)
        .toList();
    for (final sid in matching) {
      disconnectExtendedDisplay(sid, notifyPeer: notifyPeer);
    }
  }

  void disconnectAllExtendedDisplays({bool notifyPeers = true}) {
    final keys = _extendedDisplays.keys.toList();
    for (final sid in keys) {
      disconnectExtendedDisplay(sid, notifyPeer: notifyPeers);
    }
    _engine.destroyAllVirtualDisplays();
  }

  int? _allocateVirtualDisplaySlot() {
    final used = _extendedDisplays.values.map((r) => r.slotId).toSet();
    for (var slot = 1; slot <= maxConcurrentExtendedDisplays; slot++) {
      if (!used.contains(slot)) return slot;
    }
    return null;
  }

  Future<void> sendClipboard() async {
    if (canSendClipboard) await _attempt?.clipboard?.push();
  }

  Future<void> sendFiles(List<String> paths) async {
    if (canSendFile) await _attempt?.aux?.sendFiles(paths);
  }

  void _changed() {
    if (!_disposed) notifyListeners();
  }

  Future<void> setEnabled(bool enabled) async {
    if (_changing || enabled == _enabled || _disposed) return;
    _error = null;
    if (!enabled) {
      _enabled = false;
      _end();
      _signaling.setAllowRemote(false);
      _changed();
      if (Platform.isLinux) await _platform.releaseHostPermissions();
      return;
    }
    _changing = true;
    _changed();
    final permission = await _platform.hostPermissions(
      request: true,
      input: _settings().hostAllowInputControl,
    );
    if (_disposed) return;
    _changing = false;
    _error = switch (permission) {
      'ready' when _engine.isAvailable => null,
      'screen' => '请在系统设置中允许 Osmium 屏幕录制，再开启远程控制。',
      'input' => '请在系统设置中允许 Osmium 使用辅助功能，再开启远程控制。',
      'wayland_cancelled' => '已取消共享授权。点击「允许远程控制」可以重新申请。',
      'wayland_screen' => '请在系统弹窗中选择要共享的屏幕。',
      'wayland_input' => '请在系统弹窗中同时允许键盘和鼠标控制。',
      'wayland_error' => '无法开启 Wayland 屏幕共享。请检查当前桌面的远程控制门户，再重试。',
      'unsupported' =>
        Platform.isLinux
            ? '当前桌面缺少远程控制支持。请使用 X11 或支持远程控制门户的 Wayland 桌面。'
            : '受控需要 macOS 12.3 或更新版本。',
      _ => '受控引擎不可用。',
    };
    if (_error == null) {
      _enabled = true;
      if (_code.isEmpty) _rotateCode();
      _signaling.setAllowRemote(!_controllerOpen);
    } else if (Platform.isLinux) {
      unawaited(_platform.releaseHostPermissions());
    }
    _changed();
  }

  void refreshCode() {
    if (_enabled && _attempt == null) {
      _rotateCode();
      _changed();
    }
  }

  void disconnect() => _end();

  bool beginControllerSession() {
    if (_attempt != null) return false;
    _controllerOpen = true;
    if (_enabled) _signaling.setAllowRemote(false);
    return true;
  }

  void endControllerSession() {
    _controllerOpen = false;
    if (!_disposed && _enabled) _signaling.setAllowRemote(true);
  }

  void _end({bool notifyPeer = true}) {
    final attempt = _attempt;
    if (attempt == null || attempt.cancelled.isCompleted) return;
    attempt.cancelled.complete();
    attempt.portMapping?.dispose();
    attempt.fileWorkspace?.dispose();
    final transport = attempt.transport;
    if (transport != null) _engine.cancelHostTransport(transport);
    if (notifyPeer) _signalEnd(attempt.request);
  }

  void _signalEnd(IncomingConnectEvent request, {bool failed = false}) {
    _signaling.sendSessionEnd(
      sessionId: request.sessionId,
      targetDeviceId: request.clientId,
      reason: failed ? 'Mac host session failed' : 'Host stopped session',
      role: 'host',
      failed: failed,
    );
  }

  void _reject(IncomingConnectEvent request, String code, String reason) {
    _signaling.sendJson({
      'type': 'connect_reject',
      'sessionId': request.sessionId,
      'targetClientDeviceId': request.clientId,
      'code': code,
      'reason': reason,
    });
  }

  Future<void> _connect(IncomingConnectEvent request) async {
    final sid = request.sessionId;
    if (!_sessionId.hasMatch(sid) || request.clientId.isEmpty) return;
    if (request.extendedDisplay) {
      await _connectExtendedDisplay(request);
      return;
    }
    if (!_enabled || _controllerOpen) {
      return _reject(
        request,
        'REMOTE_DISABLED',
        'Mac host disabled remote control',
      );
    }
    if (_attempt != null) {
      if (_attempt!.request.sessionId != sid) {
        _reject(request, 'HOST_BUSY', 'Mac host is busy');
      }
      return;
    }
    final settings = _settings();
    final viewOnly = request.viewOnly || !settings.hostAllowInputControl;
    if (request.encrypted !=
        (request.encryptionRequired || settings.enableEncryption)) {
      return _reject(
        request,
        'ENCRYPTION_MISMATCH',
        'Encryption setting mismatch',
      );
    }
    if (request.webRtc) {
      return _reject(
        request,
        'TRANSPORT_ERROR',
        'Mac host does not support WebRTC',
      );
    }
    final attempt = _HostAttempt(request);
    _attempt = attempt;
    _error = null;
    _changed();
    final token = Uint8List.fromList(
      List.generate(
        16,
        (i) => int.parse(sid.substring(i * 2, i * 2 + 2), radix: 16),
      ),
    );
    Pointer<Void>? host;
    DerivedSessionMaterial? material;
    Uint8List? chatAesKey;
    Timer? retry;
    StreamSubscription<RelayFallbackEvent>? relaySub;
    Future<bool>? audioSetup;
    var authenticated = false;
    var tunnelReady = false;
    try {
      final confirm = confirmIncoming;
      if (!request.sameAccountVerified &&
          settings.requireApprovalDialog &&
          confirm != null) {
        final allowed = await confirm(request);
        if (!attempt.active) return;
        if (!allowed) {
          return _reject(
            request,
            'USER_DECLINED',
            'Host user declined connection',
          );
        }
        if (!_enabled) {
          return _reject(
            request,
            'REMOTE_DISABLED',
            'Host disabled remote control',
          );
        }
      }
      if (await _platform.hostPermissions(input: !viewOnly) != 'ready') {
        if (!attempt.active) return;
        _enabled = false;
        _signaling.setAllowRemote(false);
        _error = Platform.isLinux
            ? '受控权限已失效，请重新开启「允许远程控制」。'
            : '受控权限已失效，请检查系统设置。';
        if (Platform.isLinux) unawaited(_platform.releaseHostPermissions());
        return _reject(
          request,
          'REMOTE_DISABLED',
          'Mac host permissions are missing',
        );
      }
      if (!attempt.active) return;
      final random = Random.secure();
      final nonce = Uint8List.fromList(
        List.generate(16, (_) => random.nextInt(256)),
      );
      if (request.clientPublicKey.length > 256) throw const FormatException();
      final peerKey = base64Decode(request.clientPublicKey);
      final key = _engine.generateKeyPair();
      if (key == null) throw StateError('Key generation failed');
      Uint8List? fixedTag;
      try {
        final secret = request.sameAccountSecret;
        material = _engine.deriveSessionMaterial(
          keyHandle: key.handle,
          peerPubSpkiDer: peerKey,
          sessionToken16: token,
          challengeNonce: nonce,
          accessCode: secret != null && secret.isNotEmpty ? secret : _code,
          localIsHost: true,
        );
        // Windows accepts the fixed code alongside the temporary one; the
        // AES key comes from ECDH alone, so only the auth tag differs.
        final fixed = settings.useFixedAccessCode ? fixedAccessCode.trim() : '';
        if (fixed.isNotEmpty) {
          final alt = _engine.deriveSessionMaterial(
            keyHandle: key.handle,
            peerPubSpkiDer: peerKey,
            sessionToken16: token,
            challengeNonce: nonce,
            accessCode: fixed,
            localIsHost: true,
          );
          alt?.aesKey32.fillRange(0, 32, 0);
          fixedTag = alt?.authTag32;
        }
      } finally {
        _engine.destroyKeyPair(key.handle);
      }
      if (material == null) throw const FormatException();
      final auth = attempt.waitFor(
        _signaling.hostAuthStream,
        (e) => e.$1 == sid && e.$2 == request.clientId,
        const Duration(seconds: 15),
      );
      if (!_signaling.sendJson({
        'type': 'connect_challenge',
        'sessionId': sid,
        'targetClientDeviceId': request.clientId,
        'hostPublicKey': key.publicKeyBase64,
        'hostChallengeNonce': base64Encode(nonce),
        'boundAuth': true,
        'enableEncryption': request.encrypted,
        'webrtcSupported': false,
      })) {
        return;
      }
      final proof = await auth;
      if (!attempt.active || proof == null) return;
      final expected = proof.$4
          ? material.bindSignalingAuthTag()
          : material.authTag32;
      final expectedFixed = fixedTag != null && proof.$4
          ? material.bindSignalingAuthTag(fixedTag)
          : fixedTag;
      if (!_validTag(proof.$3, expected) &&
          (expectedFixed == null || !_validTag(proof.$3, expectedFixed))) {
        return _reject(
          request,
          'INVALID_ACCESS_CODE',
          'Invalid remote access code',
        );
      }
      authenticated = true;

      _engine.setNatPunchConservative(settings.conservativeNatPunch);
      final (stunHost, stunPort) = _signaling.stunEndpoint(
        relayOnly: settings.relayOnly,
        portOverride: settings.stunPortOverride,
      );
      final effectiveStunHost =
          (!settings.relayOnly &&
              settings.stunPortOverride <= 0 &&
              request.stunHost.isNotEmpty)
          ? request.stunHost
          : stunHost;
      final effectiveStunPort =
          (!settings.relayOnly &&
              settings.stunPortOverride <= 0 &&
              request.stunPort > 0)
          ? request.stunPort
          : stunPort;
      Future<(int, String)?> claimHostTransport() async {
        final probe = _createTransportFn(effectiveStunHost, effectiveStunPort);
        try {
          final res = settings.relayOnly
              ? await probe
              : await probe.timeout(const Duration(milliseconds: 3500));
          if (res != null) return res;
        } on TimeoutException {
          unawaited(
            probe.then((late) {
              if (late != null) {
                _engine.destroyTransport(Pointer<Void>.fromAddress(late.$1));
              }
            }),
          );
        }
        if (!attempt.active) return null;
        if (!settings.relayOnly) {
          final local = await _createLocalTransportFn();
          if (local != null) return local;
        }
        return _createTransportFn(null, 0);
      }

      final created = await claimHostTransport();
      if (created == null) throw StateError('Transport unavailable');
      final (address, candidates) = created;
      final transport = Pointer<Void>.fromAddress(address);
      attempt.transport = transport;
      if (!attempt.active) return;
      _engine.setHostRole(transport);
      _engine.configureTransportCrypto(
        transport: transport,
        aesKey32: material.aesKey32,
        enabled: request.encrypted,
      );
      String audioCandidates = '[]';
      if (settings.hostCaptureAudio &&
          await _platform.supportsHostAudio() &&
          attempt.active) {
        final audioKey = _engine.deriveAudioKey(material.aesKey32);
        if (audioKey != null) {
          try {
            final audio = await _createTransportFn(
              effectiveStunHost,
              effectiveStunPort,
            );
            if (audio != null) {
              final pointer = Pointer<Void>.fromAddress(audio.$1);
              attempt.audioTransport = pointer;
              audioCandidates = audio.$2;
              _engine.setHostRole(pointer);
              _engine.configureTransportCrypto(
                transport: pointer,
                aesKey32: audioKey,
                enabled: request.encrypted,
              );
            }
          } catch (_) {
            _engine.destroyTransport(attempt.audioTransport);
            attempt.audioTransport = null;
          } finally {
            audioKey.fillRange(0, audioKey.length, 0);
          }
        }
      }
      chatAesKey = _engine.deriveChatKey(material.aesKey32);
      material.aesKey32.fillRange(0, 32, 0);
      if (!attempt.active) return;

      final fallback = Completer<RelayFallbackEvent>();
      final audioFallback = Completer<RelayFallbackEvent>();
      relaySub = _signaling.relayFallbackStream.listen((event) {
        if (event.sessionId.toUpperCase() != sid) return;
        final pending = event.channel == 'audio' ? audioFallback : fallback;
        if (!pending.isCompleted) pending.complete(event);
      });
      final bridge = attempt.waitFor(
        _signaling.bridgeReadyStream,
        (e) =>
            e.sessionId.toUpperCase() == sid &&
            (e.peerDeviceId.isEmpty ||
                DeviceIdentity.normalizeDeviceId(e.peerDeviceId) ==
                    request.clientId),
        const Duration(seconds: 18),
      );
      void publishCandidates() {
        _signaling.sendBridgeCandidates(
          sessionId: sid,
          candidatesJson: settings.relayOnly ? '[]' : candidates,
          audioCandidatesJson: settings.relayOnly ? '[]' : audioCandidates,
          independentAudio: attempt.audioTransport != null,
        );
      }

      // Fast 2-RTT handshake: piggyback host candidates inside connect_auth_verified so
      // OsmiumServer dispatches bridge_ready to both peers immediately.
      if (!_signaling.sendConnectAuthVerified(
        sessionId: sid,
        targetClientDeviceId: request.clientId,
        candidatesJson: settings.relayOnly ? '[]' : candidates,
        audioCandidatesJson: settings.relayOnly ? '[]' : audioCandidates,
        independentAudio: attempt.audioTransport != null,
      )) {
        return;
      }
      retry = Timer.periodic(const Duration(seconds: 4), (_) {
        if (attempt.active) publishCandidates();
      });
      final route = await bridge;
      retry.cancel();
      if (!attempt.active || route == null) return;
      _engine.setTransportPunchHint(
        transport: transport,
        punchDelayMs: route.punchDelayMs,
        samePublicNetwork: route.samePublicNetwork,
      );
      final audioTransport = attempt.audioTransport;
      if (audioTransport != null) {
        _engine.setTransportPunchHint(
          transport: audioTransport,
          punchDelayMs: 0,
          samePublicNetwork: route.samePublicNetwork,
        );
        final audioToken = Uint8List.fromList(token);
        audioToken[15] ^= 0xA5;
        audioSetup = _connectAudio(
          attempt,
          audioTransport,
          audioToken,
          route,
          settings.relayOnly,
          audioFallback,
        );
      }
      final direct =
          !settings.relayOnly &&
          route.candidatesJson != '[]' &&
          route.candidatesJson.isNotEmpty;
      Future<bool> tryDirectVideo() async {
        var punched = false;
        for (var i = 0; direct && attempt.active && i < 2; i++) {
          if (i != 0) publishCandidates();
          punched = await _punch(address, token, route.candidatesJson);
          if (punched || fallback.isCompleted) break;
        }
        return punched;
      }

      Future<bool> switchToRelay() async {
        RelayFallbackEvent? allocation;
        var relayToken = route.relayToken;
        var path = route.relayPath;
        if (relayToken.isEmpty && !fallback.isCompleted) {
          _signaling.sendRelayFallback(sessionId: sid);
        }
        if (relayToken.isEmpty) {
          final result = await _signaling
              .waitForRelayAllocation(
                fallback.future,
                sessionId: sid,
                channel: 'video',
                cancelled: () => !attempt.active,
              )
              .then<RelayFallbackEvent?>(
                (event) => event,
                onError: (Object _) => null,
              );
          allocation = result;
          relayToken = result?.relayToken ?? '';
          path = result?.relayPath ?? path;
        }
        if (!attempt.active || relayToken.isEmpty) return false;
        attempt.relay = _HostRelay(_engine, transport, _signaling);
        final initial = allocation;
        final connected = initial != null && initial.routeId.isNotEmpty
            ? await attempt.relay!.follow(_signaling, initial, token, attempt)
            : await attempt.relay!.open(
                buildRelayUri(
                  _signaling.serverUrl,
                  path,
                  sid,
                  relayToken,
                  role: 'host',
                ),
                token,
                attempt,
              );
        if (connected && attempt.active) {
          _engine.configureTransportP2pUpgrade(
            transport: transport,
            enabled: !settings.relayOnly,
            stunHost: settings.relayOnly ? null : effectiveStunHost,
            stunPort: settings.relayOnly ? 0 : effectiveStunPort,
            initialDelayMs: 1000,
            intervalMs: 15000,
          );
        }
        return connected;
      }

      final punched = await tryDirectVideo();
      if (!attempt.active) return;
      final usedRelay = !punched && await switchToRelay();
      if (!attempt.active) return;
      if (!punched && !usedRelay) {
        if (attempt.active) throw StateError('Relay unavailable');
        return;
      }
      if (!attempt.active) return;
      _engine.setTransportKcpEnabled(
        transport: transport,
        enabled: punched && route.kcpEnabled,
      );
      final tag = material.authTag32;
      final capture = HostCaptureConfig.fromSettings(
        settings,
        viewOnly: viewOnly,
        privacyWallpaperPath:
            settings.hostAllowPrivacyScreen &&
                settings.hostUsePrivacyWallpaper &&
                !viewOnly
            ? await _platform.privacyWallpaperPath()
            : null,
      );
      if (!attempt.active) return;
      var (result, hostAddress) = await _startHost(
        address,
        tag,
        viewOnly,
        settings.hostCaptureCursor,
        audioTransport != null,
        punched ? 5500 : 12000,
        capture,
      );
      if (result == 0 &&
          punched &&
          attempt.active &&
          await switchToRelay() &&
          attempt.active) {
        _engine.setTransportKcpEnabled(transport: transport, enabled: false);
        (result, hostAddress) = await _startHost(
          address,
          tag,
          viewOnly,
          settings.hostCaptureCursor,
          audioTransport != null,
          12000,
          capture,
        );
      }
      if (hostAddress != 0) host = Pointer<Void>.fromAddress(hostAddress);
      if (!attempt.active) return;
      if (host == null || result != 1) {
        if (result == -1) {
          return _reject(
            request,
            'INVALID_ACCESS_CODE',
            'Tunnel authentication failed',
          );
        }
        throw StateError('Host engine unavailable');
      }
      tunnelReady = true;
      final handle = host;
      if (_chatService != null && chatAesKey != null) {
        final chatToken = RemoteChatProtocol.deriveChatSessionToken(token);
        final chatStunHost = route.stunHost.isNotEmpty
            ? route.stunHost
            : (effectiveStunHost ?? _signaling.advertisedStunHost);
        final chatStunPort = route.stunPort > 0
            ? route.stunPort
            : (effectiveStunPort > 0
                  ? effectiveStunPort
                  : _signaling.advertisedStunPort);
        final peerDisplayName = request.clientName.trim().isNotEmpty
            ? request.clientName.trim()
            : request.clientId;
        _chatService.setContext(
          RemoteChatContext(
            sessionId: sid,
            peerDeviceId: request.clientId,
            peerName: peerDisplayName,
            isLocalHost: true,
            chatSupported: route.chatSupported,
            samePublicNetwork: route.samePublicNetwork,
            stunHost: chatStunHost,
            stunPort: chatStunPort,
            chatSessionToken16: chatToken,
            chatAesKey32: chatAesKey,
          ),
        );
        chatToken.fillRange(0, chatToken.length, 0);
        chatAesKey.fillRange(0, chatAesKey.length, 0);
        chatAesKey = null;
      }
      if (audioSetup != null && audioTransport != null) {
        audioSetup = audioSetup.then((connected) {
          if (connected && attempt.active) {
            _engine.attachHostAudio(handle, audioTransport);
          }
          return connected;
        });
      }
      if (!viewOnly) {
        final aux = attempt.aux = AuxTransferChannel(
          isHost: true,
          sendRaw: (bytes) =>
              attempt.active && _engine.sendHostAux(handle, bytes),
          reliableUnderlyingTransport:
              attempt.relay != null || route.kcpEnabled,
        );
        if (request.encrypted && (Platform.isLinux || Platform.isMacOS)) {
          attempt.fileWorkspace = HostFileWorkspace(
            aux,
            direct: () {
              if (!attempt.active) return false;
              final route = _engine.getTransportRoute(transport);
              return route >= 1 && route <= 3;
            },
            fileAllowed: () => _settings().hostAllowFileTransfer,
          );
        }
        if (request.encrypted) {
          attempt.portMapping = HostPortMapping(aux, (address, port) async {
            final confirm = confirmPortMapping;
            if (confirm == null || !attempt.active) return false;
            return await confirm(request, address, port) && attempt.active;
          });
        }
        aux.sendFeatureConfig(
          sharedClipboard: settings.hostAllowClipboard,
          fileTransfer: settings.hostAllowFileTransfer,
        );
        bool canShareClipboard() =>
            attempt.active &&
            attempt.streaming &&
            _settings().hostAllowClipboard;
        attempt.clipboard = SessionClipboard(
          platform: _platform,
          channel: aux,
          canShare: canShareClipboard,
          canWatch: () => _settings().hostAllowFileTransfer,
          host: true,
        );
        aux.clipboardTextStream.listen((text) {
          if (attempt.active && _settings().hostAllowClipboard) {
            unawaited(_platform.writeSessionClipboard(text));
          }
        });
        aux.clipboardImageStream.listen((bmp) {
          if (attempt.active && _settings().hostAllowClipboard) {
            unawaited(_platform.writeSessionClipboard(bmp));
          }
        });
        aux.filesReceivedStream.listen((paths) {
          if (attempt.active && _settings().hostAllowFileTransfer) {
            unawaited(_platform.writeSessionClipboard(paths));
          }
        });
        aux.progressStream.listen((progress) {
          if (!attempt.active) return;
          attempt.transfer = progress;
          _changed();
        });
        var drainingAux = false;
        void drainAux() {
          if (!attempt.active) return;
          drainingAux = _engine.pollHostAux(handle, aux.handleIncomingPacket);
          if (drainingAux) Timer.run(drainAux);
        }

        attempt.auxPoll = Timer.periodic(const Duration(milliseconds: 20), (_) {
          if (!attempt.active) return;
          final current = _settings();
          final old = (aux.canSendClipboard, aux.canSendFile);
          aux.sendFeatureConfig(
            sharedClipboard: current.hostAllowClipboard,
            fileTransfer: current.hostAllowFileTransfer,
          );
          if (!drainingAux) drainAux();
          final reports = _engine.pollHostGamepads(handle);
          if (reports.isNotEmpty) {
            unawaited(_platform.setHostGamepadReports(reports));
          }
          if (old != (aux.canSendClipboard, aux.canSendFile)) _changed();
        });
      }
      final clock = Stopwatch()..start();
      var lastConfirm = -2000;
      while (attempt.active) {
        final status = _engine.hostStatus(host);
        if (status < 0) {
          if (status == -2) {
            _error = Platform.isLinux
                ? '屏幕共享已中止，请检查授权或重新开启「允许远程控制」。'
                : '无法共享屏幕，请检查录制与辅助功能权限。';
          }
          break;
        }
        if (!attempt.streaming && status == 1) {
          attempt.streaming = true;
          attempt.streamingSince = DateTime.now();
          final current = _settings();
          attempt.lockWindow = current.hostLockWindowDuringRemote;
          unawaited(
            _platform.hostSessionStarted(
              controllerName: request.clientName.trim().isEmpty
                  ? request.clientId
                  : request.clientName,
              notify: current.hostNotifyOnConnect,
              dockAttention: current.hostFlashDockOnConnect,
              lockWindow: attempt.lockWindow,
            ),
          );
          _changed();
        }
        if (attempt.streaming &&
            clock.elapsedMilliseconds - lastConfirm >= 2000 &&
            clock.elapsedMilliseconds <= 15000) {
          _signaling.sendSessionConfirm(sessionId: sid);
          lastConfirm = clock.elapsedMilliseconds;
        }
        if (!attempt.streaming && clock.elapsedMilliseconds >= 15000) {
          _error = '屏幕采集超时。';
          break;
        }
        await Future<void>.delayed(const Duration(milliseconds: 200));
      }
    } on FormatException {
      if (attempt.active) {
        _reject(request, 'BAD_TOKEN', 'Invalid connection request');
      }
    } catch (_) {
      if (attempt.active) {
        _error = '无法建立远程控制连接。';
        if (!tunnelReady) {
          _reject(request, 'TRANSPORT_ERROR', 'Cannot start Mac host session');
        }
      }
    } finally {
      chatAesKey?.fillRange(0, chatAesKey.length, 0);
      chatAesKey = null;
      _chatService?.clearContextForSession(sid);
      if (attempt.active) {
        if (authenticated) _signalEnd(request, failed: !attempt.streaming);
        attempt.cancelled.complete();
      }
      retry?.cancel();
      attempt.auxPoll?.cancel();
      attempt.clipboard?.dispose();
      if (attempt.aux != null) await _platform.setHostGamepadReports(const []);
      attempt.portMapping?.dispose();
      attempt.fileWorkspace?.dispose();
      attempt.aux?.dispose();
      await relaySub?.cancel();
      attempt.relay?.close();
      attempt.audioRelay?.close();
      if (host != null) await _stopHost(host.address);
      if (attempt.streaming) {
        await _platform.hostSessionEnded();
        attempt.lockWindow = false;
        _changed();
      }
      await audioSetup;
      _engine.destroyTransport(attempt.audioTransport);
      final transport = attempt.transport;
      attempt.transport = null;
      _engine.destroyTransport(transport);
      material?.aesKey32.fillRange(0, 32, 0);
      material?.authTag32.fillRange(0, 32, 0);
      _attempt = null;
      if (tunnelReady &&
          refreshesCodeAfterSession(
            _settings().accessCodeRefreshPolicy,
            sameAccount: request.sameAccountVerified,
          )) {
        _rotateCode();
      }
      _changed();
    }
  }

  Future<bool> _connectAudio(
    _HostAttempt attempt,
    Pointer<Void> transport,
    Uint8List token,
    BridgeReadyEvent route,
    bool relayOnly,
    Completer<RelayFallbackEvent> fallback,
  ) async {
    final sid = attempt.request.sessionId;
    try {
      final candidates = route.audioCandidatesJson.trim();
      final direct = !relayOnly && candidates.isNotEmpty && candidates != '[]';
      for (var i = 0; direct && attempt.active && i < 2; i++) {
        if (await _punch(transport.address, token, candidates)) {
          return attempt.active;
        }
        if (fallback.isCompleted) break;
      }
      if (!attempt.active) return false;
      RelayFallbackEvent? allocation;
      var relayToken = route.audioRelayToken;
      var path = route.audioRelayPath;
      if (relayToken.isEmpty) {
        _signaling.sendRelayFallback(sessionId: sid, channel: 'audio');
      }
      if (relayToken.isEmpty) {
        final event = await _signaling
            .waitForRelayAllocation(
              fallback.future,
              sessionId: sid,
              channel: 'audio',
              cancelled: () => !attempt.active,
            )
            .then<RelayFallbackEvent?>(
              (event) => event,
              onError: (Object _) => null,
            );
        allocation = event;
        relayToken = event?.audioRelayToken ?? '';
        path = event?.audioRelayPath ?? path;
      }
      if (!attempt.active || relayToken.isEmpty) return false;
      final relay = attempt.audioRelay = _HostRelay(
        _engine,
        transport,
        _signaling,
      );
      final initial = allocation;
      final connected = initial != null && initial.routeId.isNotEmpty
          ? await relay.follow(_signaling, initial, token, attempt)
          : await relay.open(
              buildRelayUri(
                _signaling.serverUrl,
                path,
                sid,
                relayToken,
                role: 'host',
              ),
              token,
              attempt,
            );
      if (!connected) relay.close();
      return connected;
    } catch (_) {
      attempt.audioRelay?.close();
      return false;
    }
  }

  static final _sessionId = RegExp(r'^[0-9A-F]{32}$');

  static bool _validTag(String encoded, Uint8List expected) {
    if (encoded.length != 44) return false;
    try {
      final actual = base64Decode(encoded);
      if (actual.length != 32) return false;
      var diff = 0;
      for (var i = 0; i < 32; i++) {
        diff |= actual[i] ^ expected[i];
      }
      return diff == 0;
    } on FormatException {
      return false;
    }
  }

  Future<void> _connectExtendedDisplay(IncomingConnectEvent request) async {
    final sid = request.sessionId;
    if (!request.sameAccountVerified ||
        request.sameAccountSecret == null ||
        request.sameAccountSecret!.trim().isEmpty) {
      return _reject(
        request,
        'FORBIDDEN',
        'Extended display requires the same logged-in account',
      );
    }
    if (_extendedDisplays.containsKey(sid)) return;

    final settings = _settings();
    final relayOnly = settings.relayOnly || request.relayOnly;
    final hostEncrypt = request.encryptionRequired || settings.enableEncryption;
    if (request.encrypted != hostEncrypt) {
      return _reject(
        request,
        'ENCRYPTION_MISMATCH',
        'Encryption setting mismatch between host and device',
      );
    }
    if (request.webRtc) {
      return _reject(
        request,
        'TRANSPORT_ERROR',
        'Mac host does not support WebRTC',
      );
    }

    final perms = await _queryHostPermissions();
    if (_disposed) return;
    if (!_engine.isVirtualDisplaySupported || !perms.hasScreen) {
      return _reject(
        request,
        'VIRTUAL_DISPLAY_DRIVER_UNAVAILABLE',
        'Virtual display is unavailable or screen capture permission is missing on host',
      );
    }

    if (isDeviceExtendedDisplayActive(request.clientId)) {
      disconnectExtendedDisplayByDevice(request.clientId, notifyPeer: false);
    }

    final activeCount = _extendedDisplays.values.where((r) => r.active).length;
    if (activeCount >= maxConcurrentExtendedDisplays) {
      return _reject(
        request,
        'HOST_BUSY',
        'Maximum wireless extended displays already connected',
      );
    }

    final slotId = _allocateVirtualDisplaySlot();
    if (slotId == null) {
      return _reject(
        request,
        'HOST_BUSY',
        'Maximum wireless extended displays already connected',
      );
    }

    final spec = request.extendedDisplaySpec ?? const ExtendedDisplaySpec();
    final reqW = (spec.width > 0 ? spec.width : 1920).clamp(320, 7680) & ~1;
    final reqH = (spec.height > 0 ? spec.height : 1080).clamp(320, 4320) & ~1;
    final reqHz = spec.refreshRate.clamp(30, 144);
    final deviceLabel =
        (request.controllerDeviceName != null &&
            request.controllerDeviceName!.trim().isNotEmpty)
        ? request.controllerDeviceName!.trim()
        : (request.clientName.trim().isNotEmpty
              ? request.clientName.trim()
              : DeviceIdentity.formatDeviceId(request.clientId));

    final rt = _ExtendedDisplayRuntime(
      request: request,
      slotId: slotId,
      info: ExtendedDisplaySessionInfo(
        sessionId: sid,
        clientDeviceId: request.clientId,
        clientDeviceName: deviceLabel,
        slotId: slotId,
        displayId: 0,
        width: reqW,
        height: reqH,
        refreshRate: reqHz,
        startedAt: DateTime.now(),
      ),
    );
    _extendedDisplays[sid] = rt;
    _changed();

    final token = Uint8List.fromList(
      List.generate(
        16,
        (i) => int.parse(sid.substring(i * 2, i * 2 + 2), radix: 16),
      ),
    );
    Pointer<Void>? host;
    DerivedSessionMaterial? material;
    Timer? retry;
    StreamSubscription<RelayFallbackEvent>? relaySub;
    var authenticated = false;
    var tunnelReady = false;
    try {
      final random = Random.secure();
      final nonce = Uint8List.fromList(
        List.generate(16, (_) => random.nextInt(256)),
      );
      if (request.clientPublicKey.length > 256) throw const FormatException();
      final peerKey = base64Decode(request.clientPublicKey);
      final key = _engine.generateKeyPair();
      if (key == null) throw StateError('Key generation failed');
      try {
        material = _engine.deriveSessionMaterial(
          keyHandle: key.handle,
          peerPubSpkiDer: peerKey,
          sessionToken16: token,
          challengeNonce: nonce,
          accessCode: request.sameAccountSecret!,
          localIsHost: true,
        );
      } finally {
        _engine.destroyKeyPair(key.handle);
      }
      if (material == null) throw const FormatException();

      final auth = rt.waitFor(
        _signaling.hostAuthStream,
        (e) => e.$1 == sid && e.$2 == request.clientId,
        const Duration(seconds: 15),
      );
      if (!_signaling.sendJson({
        'type': 'connect_challenge',
        'sessionId': sid,
        'targetClientDeviceId': request.clientId,
        'hostPublicKey': key.publicKeyBase64,
        'hostChallengeNonce': base64Encode(nonce),
        'boundAuth': true,
        'enableEncryption': request.encrypted,
        'webrtcSupported': false,
        'relayOnly': relayOnly,
      })) {
        return;
      }
      final proof = await auth;
      if (!rt.active || proof == null) return;
      final expected = proof.$4
          ? material.bindSignalingAuthTag()
          : material.authTag32;
      if (!_validTag(proof.$3, expected)) {
        return _reject(
          request,
          'INVALID_ACCESS_CODE',
          'Invalid extended display auth proof',
        );
      }
      authenticated = true;

      _engine.setNatPunchConservative(settings.conservativeNatPunch);
      final (stunHost, stunPort) = _signaling.stunEndpoint(
        relayOnly: relayOnly,
        portOverride: settings.stunPortOverride,
      );
      final effectiveStunHost =
          (!relayOnly &&
              settings.stunPortOverride <= 0 &&
              request.stunHost.isNotEmpty)
          ? request.stunHost
          : stunHost;
      final effectiveStunPort =
          (!relayOnly && settings.stunPortOverride <= 0 && request.stunPort > 0)
          ? request.stunPort
          : stunPort;

      Future<(int, String)?> claimHostTransport() async {
        final probe = _createTransportFn(effectiveStunHost, effectiveStunPort);
        try {
          final res = relayOnly
              ? await probe
              : await probe.timeout(const Duration(milliseconds: 3500));
          if (res != null) return res;
        } on TimeoutException {
          unawaited(
            probe.then((late) {
              if (late != null) {
                _engine.destroyTransport(Pointer<Void>.fromAddress(late.$1));
              }
            }),
          );
        }
        if (!rt.active) return null;
        if (!relayOnly) {
          final local = await _createLocalTransportFn();
          if (local != null) return local;
        }
        return _createTransportFn(null, 0);
      }

      final created = await claimHostTransport();
      if (created == null) throw StateError('Transport unavailable');
      final (address, candidates) = created;
      final transport = Pointer<Void>.fromAddress(address);
      rt.transport = transport;
      if (!rt.active) return;
      _engine.setHostRole(transport);
      _engine.configureTransportCrypto(
        transport: transport,
        aesKey32: material.aesKey32,
        enabled: request.encrypted,
      );
      material.aesKey32.fillRange(0, 32, 0);

      final fallback = Completer<RelayFallbackEvent>();
      relaySub = _signaling.relayFallbackStream.listen((event) {
        if (event.sessionId.toUpperCase() != sid || event.channel == 'audio') {
          return;
        }
        if (!fallback.isCompleted) fallback.complete(event);
      });
      final bridge = rt.waitFor(
        _signaling.bridgeReadyStream,
        (e) =>
            e.sessionId.toUpperCase() == sid &&
            (e.peerDeviceId.isEmpty ||
                DeviceIdentity.normalizeDeviceId(e.peerDeviceId) ==
                    request.clientId),
        const Duration(seconds: 18),
      );
      void publishCandidates() {
        _signaling.sendBridgeCandidates(
          sessionId: sid,
          candidatesJson: relayOnly ? '[]' : candidates,
          audioCandidatesJson: '[]',
          independentAudio: false,
        );
      }

      if (!_signaling.sendConnectAuthVerified(
        sessionId: sid,
        targetClientDeviceId: request.clientId,
        candidatesJson: relayOnly ? '[]' : candidates,
        audioCandidatesJson: '[]',
        independentAudio: false,
      )) {
        return;
      }
      retry = Timer.periodic(const Duration(seconds: 4), (_) {
        if (rt.active) publishCandidates();
      });
      final route = await bridge;
      retry.cancel();
      if (!rt.active || route == null) return;
      _engine.setTransportPunchHint(
        transport: transport,
        punchDelayMs: route.punchDelayMs,
        samePublicNetwork: route.samePublicNetwork,
      );

      final direct =
          !relayOnly &&
          route.candidatesJson != '[]' &&
          route.candidatesJson.isNotEmpty;
      Future<bool> tryDirectVideo() async {
        var punched = false;
        for (var i = 0; direct && rt.active && i < 2; i++) {
          if (i != 0) publishCandidates();
          punched = await _punchFn(address, token, route.candidatesJson);
          if (punched || fallback.isCompleted) break;
        }
        return punched;
      }

      Future<bool> switchToRelay() async {
        RelayFallbackEvent? allocation;
        var relayToken = route.relayToken;
        var path = route.relayPath;
        if (relayToken.isEmpty && !fallback.isCompleted) {
          _signaling.sendRelayFallback(sessionId: sid);
        }
        if (relayToken.isEmpty) {
          final result = await _signaling
              .waitForRelayAllocation(
                fallback.future,
                sessionId: sid,
                channel: 'video',
                cancelled: () => !rt.active,
              )
              .then<RelayFallbackEvent?>(
                (event) => event,
                onError: (Object _) => null,
              );
          allocation = result;
          relayToken = result?.relayToken ?? '';
          path = result?.relayPath ?? path;
        }
        if (!rt.active || relayToken.isEmpty) return false;
        rt.relay = _HostRelay(_engine, transport, _signaling);
        final initial = allocation;
        final connected = initial != null && initial.routeId.isNotEmpty
            ? await rt.relay!.follow(_signaling, initial, token, rt)
            : await rt.relay!.open(
                buildRelayUri(
                  _signaling.serverUrl,
                  path,
                  sid,
                  relayToken,
                  role: 'host',
                ),
                token,
                rt,
              );
        if (connected && rt.active) {
          _engine.configureTransportP2pUpgrade(
            transport: transport,
            enabled: !relayOnly,
            stunHost: relayOnly ? null : effectiveStunHost,
            stunPort: relayOnly ? 0 : effectiveStunPort,
            initialDelayMs: 1000,
            intervalMs: 15000,
          );
        }
        return connected;
      }

      final punched = await tryDirectVideo();
      if (!rt.active) return;
      final usedRelay = !punched && await switchToRelay();
      if (!rt.active) return;
      if (!punched && !usedRelay) {
        if (rt.active) throw StateError('Relay unavailable');
        return;
      }
      if (!rt.active) return;
      _engine.setTransportKcpEnabled(
        transport: transport,
        enabled: punched && route.kcpEnabled,
      );

      final vdd = _createVirtualDisplayFn != null
          ? await _createVirtualDisplayFn(
              slotId: slotId,
              width: reqW,
              height: reqH,
              refreshHz: reqHz,
              physicalWidthMm: spec.physicalWidthMm,
              physicalHeightMm: spec.physicalHeightMm,
            )
          : _engine.createVirtualDisplay(
              slotId: slotId,
              width: reqW,
              height: reqH,
              refreshHz: reqHz,
              physicalWidthMm: spec.physicalWidthMm,
              physicalHeightMm: spec.physicalHeightMm,
            );
      if (!rt.active) {
        if (vdd != null) {
          (_destroyVirtualDisplayFn ?? _engine.destroyVirtualDisplay)(slotId);
        }
        return;
      }
      if (vdd == null || vdd.displayId <= 0) {
        return _reject(
          request,
          'VIRTUAL_DISPLAY_PLUG_FAILED',
          'Failed to create virtual extended display',
        );
      }
      rt.vddCreated = true;
      rt.info = rt.info.copyWith(
        displayId: vdd.displayId,
        width: vdd.actualWidth > 0 ? vdd.actualWidth : reqW,
        height: vdd.actualHeight > 0 ? vdd.actualHeight : reqH,
        refreshRate: reqHz,
      );
      _changed();

      final maxBitrateKbps = settings.hostLimitVideoRates
          ? settings.hostMaxBitrateKbps
          : 0;
      final capture = HostCaptureConfig(
        displayIndex: 0,
        maxWidth: rt.info.width,
        maxHeight: rt.info.height,
        maxFps: reqHz,
        maxBitrateKbps:
            !punched && (maxBitrateKbps <= 0 || maxBitrateKbps > 50000)
            ? 50000
            : maxBitrateKbps,
        codec: HostCaptureConfig.codecId(settings.hostCodec),
        encoder: settings.hostEncoderMode.index,
        udpVideoMtu: settings.udpVideoMtu == 0
            ? 0
            : settings.udpVideoMtu.clamp(
                HostCaptureConfig.minUdpVideoMtu,
                HostCaptureConfig.maxUdpVideoMtu,
              ),
        allowPrivacyScreen: false,
      );
      final viewOnly = request.viewOnly || !perms.hasInput;
      final tag = material.authTag32;

      var (result, hostAddress) = await _startHostExtendedFn(
        address,
        tag,
        viewOnly,
        true,
        punched ? 5500 : 12000,
        capture,
        vdd.displayId,
      );
      if (result == 0 &&
          punched &&
          rt.active &&
          await switchToRelay() &&
          rt.active) {
        _engine.setTransportKcpEnabled(transport: transport, enabled: false);
        (result, hostAddress) = await _startHostExtendedFn(
          address,
          tag,
          viewOnly,
          true,
          12000,
          capture,
          vdd.displayId,
        );
      }
      if (hostAddress != 0) host = Pointer<Void>.fromAddress(hostAddress);
      if (!rt.active) return;
      if (host == null || result != 1) {
        if (result == -1) {
          return _reject(
            request,
            'INVALID_ACCESS_CODE',
            'Tunnel authentication failed',
          );
        }
        return _reject(
          request,
          'HOST_START_FAILED',
          'Failed to start extended display streaming session',
        );
      }
      tunnelReady = true;

      final clock = Stopwatch()..start();
      var lastConfirm = -2000;
      while (rt.active) {
        final status = _engine.hostStatus(host);
        if (status < 0) break;
        if (!rt.streaming && status == 1) {
          rt.streaming = true;
          rt.info = rt.info.copyWith(streaming: true);
          _changed();
        }
        if (rt.streaming &&
            clock.elapsedMilliseconds - lastConfirm >= 2000 &&
            clock.elapsedMilliseconds <= 15000) {
          _signaling.sendSessionConfirm(sessionId: sid);
          lastConfirm = clock.elapsedMilliseconds;
        }
        if (!rt.streaming && clock.elapsedMilliseconds >= 15000) {
          break;
        }
        await Future.any<void>([
          Future<void>.delayed(const Duration(milliseconds: 200)),
          rt.cancelled.future,
        ]);
      }
    } on FormatException {
      if (rt.active) {
        _reject(request, 'BAD_TOKEN', 'Invalid connection request');
      }
    } catch (_) {
      if (rt.active && !tunnelReady) {
        _reject(
          request,
          'TRANSPORT_ERROR',
          'Cannot start extended display host session',
        );
      }
    } finally {
      if (rt.active) {
        if (authenticated && rt.notifyPeerOnCleanup) {
          _signaling.sendSessionEnd(
            sessionId: request.sessionId,
            targetDeviceId: request.clientId,
            reason: rt.streaming
                ? 'Host disconnected extended display'
                : 'Extended display session failed',
            role: 'host',
            failed: !rt.streaming,
          );
        }
        rt.cancelled.complete();
      }
      retry?.cancel();
      await relaySub?.cancel();
      rt.relay?.close();
      if (host != null) await _stopHostFn(host.address);
      final transport = rt.transport;
      rt.transport = null;
      _engine.destroyTransport(transport);
      if (rt.vddCreated) {
        rt.vddCreated = false;
        (_destroyVirtualDisplayFn ?? _engine.destroyVirtualDisplay)(slotId);
      }
      material?.aesKey32.fillRange(0, 32, 0);
      material?.authTag32.fillRange(0, 32, 0);
      if (identical(_extendedDisplays[sid], rt)) {
        _extendedDisplays.remove(sid);
      }
      _changed();
    }
  }

  @override
  void dispose() {
    _disposed = true;
    _enabled = false;
    if (Platform.isLinux) unawaited(_platform.releaseHostPermissions());
    final activeSid = _attempt?.request.sessionId;
    if (activeSid != null) {
      _chatService?.clearContextForSession(activeSid);
    }
    _signaling.setAllowRemote(false);
    disconnectAllExtendedDisplays(notifyPeers: true);
    _end();
    unawaited(_incoming.cancel());
    unawaited(_ended.cancel());
    super.dispose();
  }
}

abstract class _ActiveSignal {
  bool get active;
  Future<T?> race<T>(Future<T> future, Duration timeout);
}

class _ExtendedDisplayRuntime implements _ActiveSignal {
  _ExtendedDisplayRuntime({
    required this.request,
    required this.slotId,
    required this.info,
  });

  final IncomingConnectEvent request;
  final int slotId;
  ExtendedDisplaySessionInfo info;
  final cancelled = Completer<void>();
  @override
  bool get active => !cancelled.isCompleted;
  bool streaming = false;
  bool vddCreated = false;
  bool notifyPeerOnCleanup = true;
  Pointer<Void>? transport;
  _HostRelay? relay;

  @override
  Future<T?> race<T>(Future<T> future, Duration timeout) =>
      Future.any<T?>([future, cancelled.future.then((_) => null)])
          .timeout(timeout, onTimeout: () => null);

  Future<T?> waitFor<T>(
    Stream<T> stream,
    bool Function(T) match,
    Duration timeout,
  ) async {
    final result = Completer<T>();
    final sub = stream.listen((event) {
      if (!result.isCompleted && match(event)) result.complete(event);
    });
    try {
      return await race(result.future, timeout);
    } finally {
      await sub.cancel();
    }
  }
}

class _HostAttempt implements _ActiveSignal {
  _HostAttempt(this.request);
  final IncomingConnectEvent request;
  final cancelled = Completer<void>();
  @override
  bool get active => !cancelled.isCompleted;
  bool streaming = false;
  bool lockWindow = false;
  DateTime? streamingSince;
  Pointer<Void>? transport;
  _HostRelay? relay;
  Pointer<Void>? audioTransport;
  _HostRelay? audioRelay;
  AuxTransferChannel? aux;
  HostPortMapping? portMapping;
  HostFileWorkspace? fileWorkspace;
  Timer? auxPoll;
  SessionClipboard? clipboard;
  AuxTransferProgressEvent? transfer;

  @override
  Future<T?> race<T>(Future<T> future, Duration timeout) =>
      Future.any<T?>([future, cancelled.future.then((_) => null)])
          .timeout(timeout, onTimeout: () => null);

  Future<T?> waitFor<T>(
    Stream<T> stream,
    bool Function(T) match,
    Duration timeout,
  ) async {
    final result = Completer<T>();
    final sub = stream.listen((event) {
      if (!result.isCompleted && match(event)) result.complete(event);
    });
    try {
      return await race(result.future, timeout);
    } finally {
      await sub.cancel();
    }
  }
}

// Keep isolate closures outside the controller so they copy only FFI arguments.
Future<(int, String)?> _createTransport(String? stun, int port) =>
    Isolate.run(() {
      final created = OsmiumEngine().createTransport(
        stunHost: stun,
        stunPort: port,
      );
      return created == null
          ? null
          : (created.handle.address, created.candidatesJson);
    });

Future<(int, String)?> _createLocalTransport() => Isolate.run(() {
  final created = OsmiumEngine().createLocalTransport();
  return created == null
      ? null
      : (created.handle.address, created.candidatesJson);
});

Future<bool> _punch(int address, Uint8List token, String candidates) =>
    Isolate.run(
      () => OsmiumEngine()
          .connectPeerP2P(
            transport: Pointer<Void>.fromAddress(address),
            sessionToken16: token,
            peerCandidatesJson: candidates,
            timeoutMs: 1800,
          )
          .success,
    );

Future<(int, int)> _startHost(
  int address,
  Uint8List tag,
  bool view,
  bool showCursor,
  bool captureAudio,
  int timeout,
  HostCaptureConfig capture,
) => Isolate.run(
  () => OsmiumEngine().startHost(
    Pointer<Void>.fromAddress(address),
    tag,
    view,
    timeout,
    showCursor: showCursor,
    captureAudio: captureAudio,
    capture: capture,
  ),
);

Future<(int, int)> _startHostExtended(
  int address,
  Uint8List tag,
  bool view,
  bool showCursor,
  int timeout,
  HostCaptureConfig capture,
  int targetDisplayId,
) => Isolate.run(
  () => OsmiumEngine().startHostExtended(
    Pointer<Void>.fromAddress(address),
    tag,
    view,
    timeout,
    targetDisplayId: targetDisplayId,
    showCursor: showCursor,
    capture: capture,
  ),
);

Future<void> _stopHost(int address) => Isolate.run(
  () => OsmiumEngine().stopHost(Pointer<Void>.fromAddress(address)),
);

class _HostRelay {
  _HostRelay(this.engine, this.transport, this._signaling);
  final SignalingClient _signaling;
  final OsmiumEngine engine;
  final Pointer<Void> transport;
  WebSocket? _ws;
  Timer? _pump;
  Timer? _silenceTimer;

  CommunityRelayConnection? _community;
  bool _bound = false;

  Future<bool> follow(
    SignalingClient signaling,
    RelayFallbackEvent initial,
    Uint8List token,
    _ActiveSignal attempt,
  ) {
    final connection = _community = CommunityRelayConnection(signaling, (
      offer,
      cancelled,
      lost,
    ) {
      final audio = offer.channel == 'audio';
      final ticket = audio ? offer.audioRelayToken : offer.relayToken;
      return open(
        buildRelayUri(
          signaling.serverUrl,
          audio ? offer.audioRelayPath : offer.relayPath,
          offer.sessionId,
          ticket,
          role: 'host',
          routeId: offer.routeId,
        ),
        token,
        attempt,
        cancelled: cancelled,
        connectionLost: lost,
        allocation: offer,
        ticket: ticket,
      );
    }, _closeSocket);
    return connection.start(initial);
  }

  Future<bool> open(
    Uri uri,
    Uint8List token,
    _ActiveSignal attempt, {
    bool Function()? cancelled,
    void Function(String reason)? connectionLost,
    RelayFallbackEvent? allocation,
    String ticket = '',
  }) async {
    bool closed() => !attempt.active || _closed || cancelled?.call() == true;
    WebSocket? opened;
    try {
      final headers = relayAdmissionHeaders(allocation, ticket);
      final ws = await openVerifiedRelaySocket(
        uri,
        allocation?.node?.address,
        () => _signaling.connectSocket(uri, headers: headers),
        headers,
      );
      if (closed()) {
        await ws.close();
        return false;
      }
      opened = ws;
      _ws = ws;
      final inbound = await authenticateRelayNode(_signaling, ws, allocation);
      if (closed() || !identical(_ws, ws)) {
        await ws.close();
        return false;
      }
      bool bindNative() {
        if (!_bound &&
            !engine.enableRelay(transport: transport, sessionToken16: token)) {
          return false;
        }
        _bound = true;
        return true;
      }

      final ready = Completer<bool>();
      var mediaAllowed = allocation == null;
      var flow = false, sent = 0, acked = 0, received = 0;
      final rxClock = Stopwatch()..start();
      var lastRxMs = rxClock.elapsedMilliseconds;
      void ended(String reason) {
        if (!ready.isCompleted) {
          ready.complete(false);
        } else {
          connectionLost?.call(reason);
        }
      }

      inbound.listen(
        (dynamic raw) {
          if (closed() || !identical(_ws, ws)) return;
          lastRxMs = rxClock.elapsedMilliseconds;
          if (raw is String) {
            try {
              final message = jsonDecode(raw) as Map<String, dynamic>;
              if (message['type'] == 'relay_peer_ready' &&
                  (allocation == null ||
                      message['routeId'] == allocation.routeId)) {
                mediaAllowed = true;
                flow = message['flowControl'] == true;
                if (!ready.isCompleted) ready.complete(bindNative());
              } else if (mediaAllowed && message['type'] == 'relay_ack') {
                final value = message['bytes'];
                if (value is int && value > acked && value <= sent) {
                  acked = value;
                }
              }
            } catch (_) {}
          } else if (mediaAllowed && raw is List<int>) {
            if (!ready.isCompleted && raw.length >= 10)
              ready.complete(bindNative());
            if (!_bound) return;
            engine.pushRelayBatch(
              transport,
              raw is Uint8List ? raw : Uint8List.fromList(raw),
            );
            received += raw.length;
            if (flow && ws.readyState == WebSocket.open) {
              ws.add('{"type":"relay_ack","bytes":$received}');
            }
          }
        },
        onDone: () => ended(
          ws.closeCode == 1000 ? 'transport_closed' : 'relay_unreachable',
        ),
        onError: (Object _) => ended('relay_unreachable'),
        cancelOnError: true,
      );
      _pump = Timer.periodic(const Duration(milliseconds: 2), (_) {
        // Keep at most one extra batch beyond the acknowledgement window.
        if (!mediaAllowed ||
            closed() ||
            !identical(_ws, ws) ||
            ws.readyState != WebSocket.open ||
            (flow && sent - acked >= 768 * 1024)) {
          return;
        }
        final batch = pollRelayBatch(engine, transport);
        if (batch == null) return;
        try {
          ws.add(batch);
          sent += batch.length;
        } catch (_) {}
      });
      final paired =
          await attempt.race(ready.future, const Duration(seconds: 12)) ??
          false;
      if (!paired) {
        if (attempt.active && !closed()) {
          debugPrint(
            '[OsmiumRelay] host peer_ready_timeout (node=${uri.scheme}://${uri.authority}${uri.path}, session=${uri.queryParameters['sessionId'] ?? ''})',
          );
        }
        if (identical(_ws, ws)) _closeSocket();
      } else if (allocation != null && !closed() && identical(_ws, ws)) {
        _silenceTimer?.cancel();
        _silenceTimer = Timer.periodic(const Duration(milliseconds: 500), (
          timer,
        ) {
          if (closed() || !identical(_ws, ws)) {
            timer.cancel();
            return;
          }
          if (mediaAllowed && rxClock.elapsedMilliseconds - lastRxMs >= 4000) {
            timer.cancel();
            debugPrint(
              '[OsmiumRelay] host silent for >= 4s; requesting replacement route',
            );
            unawaited(ws.close());
            ended('media_timeout');
          }
        });
      }
      return paired && !closed();
    } catch (e) {
      if (opened != null && identical(_ws, opened)) _closeSocket();
      final sanitized = e.toString().replaceAll(
        RegExp("([?&]token=)[^&\\s\"']+", caseSensitive: false),
        r'$1<redacted>',
      );
      debugPrint(
        '[OsmiumRelay] host connect failed (node=${uri.scheme}://${uri.authority}${uri.path}, session=${uri.queryParameters['sessionId'] ?? ''}): $sanitized',
      );
      return false;
    }
  }

  bool _closed = false;
  void close() {
    _closed = true;
    _community?.close();
    _closeSocket();
  }

  void _closeSocket() {
    _pump?.cancel();
    _silenceTimer?.cancel();
    unawaited(_ws?.close());
    _ws = null;
  }
}
