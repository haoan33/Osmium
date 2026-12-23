import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';

import '../../core/models/account_models.dart';
import '../../core/models/osmium_settings.dart';
import '../../core/models/remote_session_profile.dart';
import '../../core/models/touch_key_layout.dart';
import '../../services/session/remote_chat_service.dart';
import '../../services/session/remote_session_controller.dart';
import '../../services/storage/touch_layout_store.dart';
import '../../state/app_controller.dart';
import '../../ui/session/widgets/touch_layout_editor.dart';
import '../auth/captcha_webview_page.dart';
import 'widgets/session_signals.dart';
import 'widgets/session_view.dart';
import 'widgets/virtual_keyboard_overlay.dart';

class RemoteSessionPage extends ConsumerStatefulWidget {
  const RemoteSessionPage({super.key, required this.request});

  final SessionConnectRequest request;

  @override
  ConsumerState<RemoteSessionPage> createState() => _RemoteSessionPageState();
}

class _RemoteSessionPageState extends ConsumerState<RemoteSessionPage> {
  late final RemoteSessionController _session;
  late final SessionSignals _signals;
  late SessionConnectRequest _activeRequest = widget.request;
  StreamSubscription<RemoteChatPopupEvent>? _chatPopupSub;
  bool _panelOpen = false;
  bool _chatOpen = false;
  KeyboardOverlayMode _keyboardMode = KeyboardOverlayMode.none;

  // Virtual touch buttons (#11)
  final TouchLayoutStore _layoutStore = TouchLayoutStore();
  List<TouchLayoutPreset> _touchPresets = defaultTouchLayoutPresets();
  String _touchActiveId = defaultTouchLayoutId;
  bool _touchEditing = false;
  bool _touchEnabled = false;
  bool _touchGameMode = true;
  String? _editingButtonId;
  bool _touchEditorOpen = false;
  String? _savedUnlockPassword;

  @override
  void initState() {
    super.initState();
    final app = ref.read(appControllerProvider);
    final deviceId = widget.request.targetDeviceId;
    final profile = app.sessionProfileFor(deviceId);
    _session = RemoteSessionController(
      engine: ref.read(osmiumEngineProvider),
      platformBridge: ref.read(platformBridgeProvider),
      signaling: ref.read(signalingClientProvider),
      initialSettings: profile.apply(app.settings),
      profile: profile,
      onProfileChanged: (p) => app.saveSessionProfile(deviceId, p),
      solveCaptcha: _solveCaptcha,
      refreshAuthToken: app.refreshLtokenForRemoteConnect,
      onDesktopWallpaperReceived: (deviceId, bytes) {
        app.saveDeviceWallpaper(deviceId, bytes);
      },
    );
    _signals = SessionSignals(_session);
    _session.chatService.addListener(_onChatServiceChanged);
    _chatPopupSub = _session.chatService.popupRequestedStream.listen((evt) {
      if (!mounted) return;
      if (evt.triggeredByPeer && _session.settings.enableRemoteChat) {
        if (!_chatOpen) {
          setState(() {
            _panelOpen = false;
            _keyboardMode = KeyboardOverlayMode.none;
            _chatOpen = true;
          });
        }
      }
    });

    unawaited(_loadTouchLayouts());
    unawaited(_loadUnlockPassword());
    scheduleMicrotask(_startConnect);
  }

  void _onChatServiceChanged() {
    if (!mounted) return;
    setState(() {});
  }

  Future<String> _resolveLtoken(AppController app) async {
    String ltoken = app.accountService.currentLtoken;
    final sess = app.accountService.session;
    if (app.accountService.isLoggedIn &&
        (ltoken.isEmpty ||
            sess == null ||
            sess.isLtokenExpiringSoon ||
            !app.signaling.isAccountAuthenticated)) {
      ltoken = (await app.refreshLtokenForRemoteConnect()) ??
          app.accountService.currentLtoken;
    } else {
      await app.accountService.ensureAuthenticated();
      ltoken = app.accountService.currentLtoken;
    }
    return ltoken;
  }

  Future<void> _startConnect() async {
    final app = ref.read(appControllerProvider);
    final req = _activeRequest;
    app.recordConnectionHistory(
      deviceId: req.targetDeviceId,
      deviceName: req.targetDeviceName,
      savedAccessCode: req.sameAccount ? '' : req.accessCode,
      sameAccount: req.sameAccount,
    );
    final ltoken = await _resolveLtoken(app);
    if (!mounted) return;
    await _session.connect(req, ltoken: ltoken);
  }

  Future<void> _reconnectWithRouteMode(ConnectionRouteMode? mode) async {
    final nextPlan = mode == null ? null : <ConnectionRouteMode>[mode];
    setState(() {
      _panelOpen = false;
      _activeRequest = _activeRequest.copyWith(
        routePlanOverride: nextPlan,
        clearRoutePlanOverride: nextPlan == null,
      );
    });
    final ltoken = await _resolveLtoken(ref.read(appControllerProvider));
    if (!mounted) return;
    await _session.reconnectWithRoutePlan(nextPlan, ltoken: ltoken);
  }

  Future<bool> _solveCaptcha(AccountChallengeInfo challenge) async {
    if (!mounted) return false;
    final result = await Navigator.of(context).push<Map<String, dynamic>>(
      MaterialPageRoute(
        builder: (_) => CaptchaWebViewPage(
          challenge: challenge,
          accountService: ref.read(accountServiceProvider),
        ),
      ),
    );
    return result != null;
  }

  @override
  void dispose() {
    unawaited(_chatPopupSub?.cancel());
    _session.chatService.removeListener(_onChatServiceChanged);
    _signals.dispose();
    _session.dispose();
    super.dispose();
  }

  Future<void> _exitSession() async {
    await _session.disconnect();
    if (mounted) Navigator.of(context).pop();
  }

  void _updateSettings(OsmiumSettings next) {
    final changed = RemoteSessionProfile.diff(_session.settings, next);
    _session.applySettings(next);
    if (changed.isEmpty) return;
    final app = ref.read(appControllerProvider);
    _session.profile.settings.addAll(changed);
    app.saveSessionProfile(widget.request.targetDeviceId, _session.profile);
    app.updateSettingsFromSession(changed);
    setState(() {});
  }

  Future<void> _loadTouchLayouts() async {
    final loaded = await _layoutStore.load();
    if (!mounted) return;
    setState(() {
      _touchPresets = loaded.presets;
      _touchActiveId = loaded.activeId;
      _touchEnabled = loaded.enabled;
      _touchGameMode = loaded.gameMode;
    });
  }

  Future<void> _loadUnlockPassword() async {
    final pwd = await ref
        .read(secureStorageProvider)
        .loadUnlockPassword(widget.request.targetDeviceId);
    if (!mounted) return;
    setState(() => _savedUnlockPassword = pwd);
  }

  Future<bool> _unlockHostWithSavedPassword() async {
    final pwd = _savedUnlockPassword;
    if (pwd == null || pwd.isEmpty) return false;
    final ok = await _session.unlockHostWithPassword(pwd);
    if (ok) {
      _session.showToast('已发送解锁密码');
    } else {
      _session.showToast('当前状态无法发送解锁密码');
    }
    return ok;
  }

  Future<void> _saveUnlockPassword(
    String password, {
    bool unlockAfterSave = false,
  }) async {
    await ref
        .read(secureStorageProvider)
        .saveUnlockPassword(widget.request.targetDeviceId, password);
    if (!mounted) return;
    setState(() => _savedUnlockPassword = password);
    if (unlockAfterSave) {
      final ok = await _session.unlockHostWithPassword(password);
      _session.showToast(ok ? '已保存并发送解锁密码' : '已保存开机密码');
    } else {
      _session.showToast('已加密保存开机密码');
    }
  }

  Future<void> _clearUnlockPassword() async {
    await ref
        .read(secureStorageProvider)
        .clearUnlockPassword(widget.request.targetDeviceId);
    if (!mounted) return;
    setState(() => _savedUnlockPassword = null);
    _session.showToast('已清除保存的开机密码');
  }

  List<TouchButtonSpec> get _activeTouchButtons {
    for (final preset in _touchPresets) {
      if (preset.id == _touchActiveId) return preset.buttons;
    }
    return const <TouchButtonSpec>[];
  }

  Future<void> _saveTouchLayouts(
    List<TouchLayoutPreset> presets,
    String activeId, {
    bool? enabled,
    bool? gameMode,
  }) async {
    setState(() {
      _touchPresets = presets;
      _touchActiveId = activeId;
      if (enabled != null) _touchEnabled = enabled;
      if (gameMode != null) _touchGameMode = gameMode;
    });
    await _layoutStore.save(
      presets,
      activeId,
      enabled: _touchEnabled,
      gameMode: _touchGameMode,
    );
  }

  /// Edit-mode changes stay staged in memory until the floating Apply button
  /// is tapped. Long-press edits outside edit mode are saved immediately.
  void _commitOrStageTouchLayout(List<TouchLayoutPreset> presets) {
    if (!mounted) return;
    if (_touchEditing) {
      setState(() => _touchPresets = presets);
    } else {
      unawaited(
        _saveTouchLayouts(presets, _touchActiveId, enabled: _touchEnabled),
      );
    }
  }

  void _applyTouchEditing() {
    if (!mounted) return;
    setState(() => _touchEditing = false);
    unawaited(_layoutStore.save(
      _touchPresets,
      _touchActiveId,
      enabled: _touchEnabled,
      gameMode: _touchGameMode,
    ));
  }

  void _updateTouchButtons(List<TouchButtonSpec> buttons) {
    final presets = _touchPresets
        .map(
          (p) => p.id == _touchActiveId ? p.copyWith(buttons: buttons) : p,
        )
        .toList();
    _commitOrStageTouchLayout(presets);
  }

  void _openTouchEditor() {
    if (!mounted) return;
    setState(() => _touchEditorOpen = true);
  }

  /// Long-pressing a button opens a narrow side panel; the picture stays
  /// interactive so the button can be dragged while the panel is open.
  void _openButtonEditor(TouchButtonSpec button) {
    if (!mounted) return;
    setState(() {
      _editingButtonId = button.id;
      // Edit mode keeps the button draggable so its position is changed
      // directly on the picture instead of through sliders.
      _touchEditing = true;
    });
  }

  TouchButtonSpec? get _editingButton {
    if (_editingButtonId == null) return null;
    for (final button in _activeTouchButtons) {
      if (button.id == _editingButtonId) return button;
    }
    return null;
  }

  void _updateEditingButton(TouchButtonSpec updated) {
    final presets = _touchPresets
        .map(
          (p) => p.id == _touchActiveId
              ? p.copyWith(
                  buttons: p.buttons
                      .map((b) => b.id == updated.id ? updated : b)
                      .toList(),
                )
              : p,
        )
        .toList();
    _commitOrStageTouchLayout(presets);
  }

  void _deleteEditingButton() {
    final id = _editingButtonId;
    if (id == null) return;
    final presets = _touchPresets
        .map(
          (p) => p.id == _touchActiveId
              ? p.copyWith(
                  buttons: p.buttons.where((b) => b.id != id).toList(),
                )
              : p,
        )
        .toList();
    _commitOrStageTouchLayout(presets);
    if (mounted) setState(() => _editingButtonId = null);
  }

  void _toggleControlMode() {
    final cur = _session.settings;
    final nextMode = cur.controlMode == ControlMode.directTouch
        ? ControlMode.precisionMouse
        : ControlMode.directTouch;
    _updateSettings(cur.copyWith(controlMode: nextMode));
  }

  void _openPanel() {
    setState(() {
      _keyboardMode = KeyboardOverlayMode.none;
      _panelOpen = true;
    });
  }

  void _closePanel() {
    if (_panelOpen) setState(() => _panelOpen = false);
  }

  void _setKeyboardMode(KeyboardOverlayMode mode) {
    setState(() {
      if (mode != KeyboardOverlayMode.none) {
        _panelOpen = false;
        _chatOpen = false;
      }
      _keyboardMode = mode;
    });
  }

  void _openChat() {
    if (!_session.settings.enableRemoteChat) {
      _session.showToast('请在「我的」设置中开启远程聊天');
      return;
    }
    if (!_session.chatService.isChatSupportedByPeer) {
      _session.showToast('对方暂不支持远程聊天');
      return;
    }
    setState(() {
      _panelOpen = false;
      _keyboardMode = KeyboardOverlayMode.none;
      _chatOpen = true;
    });
    unawaited(_session.chatService.openChat());
  }

  void _closeChat() {
    if (_chatOpen) setState(() => _chatOpen = false);
  }

  @override
  Widget build(BuildContext context) {
    ref.listen<bool>(
      appControllerProvider.select((a) => a.settings.enableRemoteChat),
      (prev, next) {
        if (next != _session.settings.enableRemoteChat) {
          _session.applySettings(
            _session.settings.copyWith(enableRemoteChat: next),
          );
          if (!next && _chatOpen && mounted) {
            setState(() => _chatOpen = false);
          }
        }
      },
    );

    final settings = _session.settings;
    final chatSvc = _session.chatService;

    return PopScope(
      canPop: false,
      onPopInvokedWithResult: (didPop, _) async {
        if (didPop) return;
        if (_touchEditorOpen) {
          setState(() => _touchEditorOpen = false);
          return;
        }
        if (_editingButtonId != null) {
          setState(() => _editingButtonId = null);
          return;
        }
        if (_chatOpen) {
          _closeChat();
          return;
        }
        if (_panelOpen) {
          _closePanel();
          return;
        }
        if (_keyboardMode != KeyboardOverlayMode.none) {
          setState(() => _keyboardMode = KeyboardOverlayMode.none);
          return;
        }
        await _exitSession();
      },
      child: Scaffold(
        backgroundColor: Colors.black,
        resizeToAvoidBottomInset: false,
        body: Stack(
          children: [
            SessionView(
              controller: _session,
              signals: _signals,
              settings: settings,
              panelOpen: _panelOpen,
              keyboardMode: _keyboardMode,
              chatOpen: _chatOpen,
              chatUnreadCount: chatSvc.unreadCount,
              chatSupported: chatSvc.isChatSupportedByPeer,
              onOpenPanel: _openPanel,
              onClosePanel: _closePanel,
              onOpenChat: _openChat,
              onCloseChat: _closeChat,
              onToggleControlMode: _toggleControlMode,
              onKeyboardModeChanged: _setKeyboardMode,
              onSettingsChanged: _updateSettings,
              touchButtons: _activeTouchButtons,
              touchEnabled: _touchEnabled,
              touchGameMode: _touchGameMode,
              touchEditing: _touchEditing,
              touchEditorOpen: _touchEditorOpen || _editingButtonId != null,
              onTouchButtonsChanged: _updateTouchButtons,
              onTouchEditingChanged: (v) => setState(() => _touchEditing = v),
              onOpenTouchEditor: _openTouchEditor,
              onEditTouchButton: _openButtonEditor,
              onApplyTouchEditing: _applyTouchEditing,
              onDisconnect: _exitSession,
              onRetry: _startConnect,
              onSwitchConnectionRoute: _reconnectWithRouteMode,
              hasSavedUnlockPassword:
                  _savedUnlockPassword != null &&
                      _savedUnlockPassword!.isNotEmpty,
              onUnlockHost: _unlockHostWithSavedPassword,
              onSaveUnlockPassword: _saveUnlockPassword,
              onClearUnlockPassword: _clearUnlockPassword,
            ),
            if (_touchEditorOpen)
              TouchLayoutEditorSheet(
                presets: _touchPresets,
                activeId: _touchActiveId,
                editing: _touchEditing,
                enabled: _touchEnabled,
                gameMode: _touchGameMode,
                onChanged: (presets, activeId) {
                  unawaited(
                    _saveTouchLayouts(presets, activeId, enabled: _touchEnabled),
                  );
                },
                onEditingChanged: (editing) {
                  if (!mounted) return;
                  setState(() => _touchEditing = editing);
                },
                onEnabledChanged: (enabled) {
                  if (!mounted) return;
                  unawaited(
                    _saveTouchLayouts(
                      _touchPresets,
                      _touchActiveId,
                      enabled: enabled,
                    ),
                  );
                },
                onGameModeChanged: (gameMode) {
                  if (!mounted) return;
                  unawaited(
                    _saveTouchLayouts(
                      _touchPresets,
                      _touchActiveId,
                      gameMode: gameMode,
                    ),
                  );
                },
                onClose: () {
                  if (!mounted) return;
                  setState(() => _touchEditorOpen = false);
                },
              ),
            if (_editingButton != null && !_touchEditorOpen)
              TouchButtonSidePanel(
                button: _editingButton!,
                onChanged: _updateEditingButton,
                onDelete: _deleteEditingButton,
                onClose: () => setState(() => _editingButtonId = null),
                onToggleSprint: (value) => _updateEditingButton(
                  _editingButton!.copyWith(sprintShift: value),
                ),
                onToggleMiddle: (value) => _updateEditingButton(
                  _editingButton!.copyWith(sprintMiddle: value),
                ),
              ),
          ],
        ),
      ),
    );
  }
}
