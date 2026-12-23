import 'dart:async';

import 'package:flutter/material.dart';

import '../../../core/theme/osmium_theme.dart';
import '../../../services/session/remote_session_controller.dart';
import 'session_signals.dart';

/// Floating frosted-glass card shown when the remote Windows host is locked.
///
/// Only reacts to `screenLocked` (not `secureDesktopActive` alone, so UAC
/// prompts do not trigger it). Passwords are stored exclusively on-device via
/// encrypted storage and are never logged or sent to the signaling server.
class LockScreenUnlockOverlay extends StatefulWidget {
  const LockScreenUnlockOverlay({
    super.key,
    required this.signals,
    required this.hasSavedPassword,
    required this.visibleAllowed,
    required this.bottomInset,
    required this.rightInset,
    required this.onUnlock,
    required this.onSavePassword,
    required this.onClearPassword,
  });

  final SessionSignals signals;
  final bool hasSavedPassword;
  final bool visibleAllowed;
  final double bottomInset;
  final double rightInset;
  final Future<bool> Function() onUnlock;
  final Future<void> Function(String password, {bool unlockAfterSave})
      onSavePassword;
  final Future<void> Function() onClearPassword;

  @override
  State<LockScreenUnlockOverlay> createState() =>
      _LockScreenUnlockOverlayState();
}

class _LockScreenUnlockOverlayState extends State<LockScreenUnlockOverlay> {
  bool _dismissedForCurrentLock = false;
  bool _wasLocked = false;
  bool _unlocking = false;
  Timer? _unlockResetTimer;

  @override
  void initState() {
    super.initState();
    _wasLocked = widget.signals.hostStatus.value.screenLocked;
    widget.signals.hostStatus.addListener(_onHostStatusChanged);
  }

  @override
  void dispose() {
    _unlockResetTimer?.cancel();
    widget.signals.hostStatus.removeListener(_onHostStatusChanged);
    super.dispose();
  }

  void _onHostStatusChanged() {
    final locked = widget.signals.hostStatus.value.screenLocked;
    if (locked != _wasLocked) {
      _wasLocked = locked;
      if (!locked) {
        _unlockResetTimer?.cancel();
        if (mounted) {
          setState(() {
            _dismissedForCurrentLock = false;
            _unlocking = false;
          });
        }
      }
    }
  }

  Future<void> _handleUnlockTap() async {
    if (_unlocking) return;
    setState(() => _unlocking = true);
    try {
      await widget.onUnlock();
    } finally {
      _unlockResetTimer?.cancel();
      _unlockResetTimer = Timer(const Duration(milliseconds: 1800), () {
        if (mounted && _unlocking) {
          setState(() => _unlocking = false);
        }
      });
    }
  }

  Future<void> _showPasswordDialog() async {
    final result = await showDialog<_PasswordDialogResult>(
      context: context,
      barrierColor: const Color(0x66000000),
      builder: (_) => _UnlockPasswordDialog(
        hasSavedPassword: widget.hasSavedPassword,
      ),
    );
    if (!mounted || result == null) return;
    if (result.clear) {
      await widget.onClearPassword();
      return;
    }
    final pwd = result.password;
    if (pwd != null && pwd.isNotEmpty) {
      if (result.unlockNow) {
        setState(() => _unlocking = true);
      }
      try {
        await widget.onSavePassword(pwd, unlockAfterSave: result.unlockNow);
      } finally {
        if (result.unlockNow) {
          _unlockResetTimer?.cancel();
          _unlockResetTimer = Timer(const Duration(milliseconds: 1800), () {
            if (mounted && _unlocking) {
              setState(() => _unlocking = false);
            }
          });
        }
      }
    }
  }

  @override
  Widget build(BuildContext context) {
    if (!widget.visibleAllowed) return const SizedBox.shrink();

    return ValueListenableBuilder<SessionPhase>(
      valueListenable: widget.signals.phase,
      builder: (context, phase, _) {
        if (phase != SessionPhase.streaming) return const SizedBox.shrink();
        return ValueListenableBuilder(
          valueListenable: widget.signals.hostStatus,
          builder: (context, hostStatus, _) {
            if (!hostStatus.screenLocked) return const SizedBox.shrink();

            final pad = MediaQuery.paddingOf(context);
            final hostName = widget.signals.hostName.value.trim();

            if (_dismissedForCurrentLock) {
              return Align(
                alignment: Alignment.topRight,
                child: Padding(
                  padding: EdgeInsets.only(
                    top: pad.top + 14,
                    right: pad.right + widget.rightInset + 14,
                  ),
                  child: _CollapsedUnlockPill(
                    onTap: () =>
                        setState(() => _dismissedForCurrentLock = false),
                  ),
                ),
              );
            }

            return Align(
              alignment: Alignment.bottomCenter,
              child: Padding(
                padding: EdgeInsets.only(
                  left: pad.left + 16,
                  right: pad.right + widget.rightInset + 16,
                  bottom: pad.bottom + widget.bottomInset + 24,
                ),
                child: ConstrainedBox(
                  constraints: const BoxConstraints(maxWidth: 360),
                  child: ClipRRect(
                    borderRadius: BorderRadius.circular(18),
                    child: BackdropFilter(
                      filter: OsmiumGlass.filter(20),
                      child: Container(
                        padding: const EdgeInsets.fromLTRB(16, 14, 14, 14),
                        decoration: BoxDecoration(
                          color: const Color(0xB80E131D),
                          borderRadius: BorderRadius.circular(18),
                          border: Border.all(
                            color: OsmiumColors.sessionGlassBorder,
                            width: 0.9,
                          ),
                          boxShadow: const [
                            BoxShadow(
                              color: Color(0x4D000000),
                              blurRadius: 24,
                              offset: Offset(0, 10),
                            ),
                          ],
                        ),
                        child: Column(
                          mainAxisSize: MainAxisSize.min,
                          crossAxisAlignment: CrossAxisAlignment.stretch,
                          children: [
                            Row(
                              children: [
                                Container(
                                  width: 34,
                                  height: 34,
                                  decoration: BoxDecoration(
                                    color: const Color(0x2E3B82F6),
                                    borderRadius: BorderRadius.circular(10),
                                  ),
                                  child: const Icon(
                                    Icons.lock_outline_rounded,
                                    color: Color(0xFF93C5FD),
                                    size: 19,
                                  ),
                                ),
                                const SizedBox(width: 11),
                                Expanded(
                                  child: Column(
                                    crossAxisAlignment:
                                        CrossAxisAlignment.start,
                                    mainAxisSize: MainAxisSize.min,
                                    children: [
                                      const Text(
                                        '检测到电脑已锁屏',
                                        style: TextStyle(
                                          color: Colors.white,
                                          fontSize: 14.5,
                                          fontWeight: FontWeight.w600,
                                        ),
                                      ),
                                      const SizedBox(height: 1.5),
                                      Text(
                                        widget.hasSavedPassword
                                            ? (hostName.isNotEmpty
                                                ? '$hostName · 已加密保存开机密码'
                                                : '已在本机加密保存开机密码')
                                            : '保存开机密码后，下次可一键解锁',
                                        maxLines: 1,
                                        overflow: TextOverflow.ellipsis,
                                        style: const TextStyle(
                                          color: Color(0xB8FFFFFF),
                                          fontSize: 12,
                                        ),
                                      ),
                                    ],
                                  ),
                                ),
                                if (widget.hasSavedPassword)
                                  IconButton(
                                    tooltip: '修改或清除密码',
                                    onPressed:
                                        _unlocking ? null : _showPasswordDialog,
                                    visualDensity: VisualDensity.compact,
                                    icon: const Icon(
                                      Icons.edit_outlined,
                                      color: Colors.white70,
                                      size: 18,
                                    ),
                                  ),
                                IconButton(
                                  tooltip: '收起',
                                  onPressed: () => setState(
                                    () => _dismissedForCurrentLock = true,
                                  ),
                                  visualDensity: VisualDensity.compact,
                                  icon: const Icon(
                                    Icons.close_rounded,
                                    color: Colors.white70,
                                    size: 18,
                                  ),
                                ),
                              ],
                            ),
                            const SizedBox(height: 12),
                            if (widget.hasSavedPassword)
                              FilledButton.icon(
                                onPressed: _unlocking ? null : _handleUnlockTap,
                                style: FilledButton.styleFrom(
                                  backgroundColor: const Color(0xFF2563EB),
                                  disabledBackgroundColor:
                                      const Color(0x992563EB),
                                  foregroundColor: Colors.white,
                                  padding:
                                      const EdgeInsets.symmetric(vertical: 11),
                                  shape: RoundedRectangleBorder(
                                    borderRadius: BorderRadius.circular(11),
                                  ),
                                ),
                                icon: _unlocking
                                    ? const SizedBox(
                                        width: 16,
                                        height: 16,
                                        child: CircularProgressIndicator(
                                          strokeWidth: 2,
                                          color: Colors.white,
                                        ),
                                      )
                                    : const Icon(
                                        Icons.lock_open_rounded,
                                        size: 18,
                                      ),
                                label: Text(
                                  _unlocking ? '正在输入密码解锁…' : '点击解锁电脑',
                                  style: const TextStyle(
                                    fontSize: 13.5,
                                    fontWeight: FontWeight.w600,
                                  ),
                                ),
                              )
                            else
                              FilledButton.icon(
                                onPressed: _showPasswordDialog,
                                style: FilledButton.styleFrom(
                                  backgroundColor: const Color(0xFF2563EB),
                                  foregroundColor: Colors.white,
                                  padding:
                                      const EdgeInsets.symmetric(vertical: 11),
                                  shape: RoundedRectangleBorder(
                                    borderRadius: BorderRadius.circular(11),
                                  ),
                                ),
                                icon: const Icon(Icons.key_rounded, size: 18),
                                label: const Text(
                                  '保存开机密码并解锁',
                                  style: TextStyle(
                                    fontSize: 13.5,
                                    fontWeight: FontWeight.w600,
                                  ),
                                ),
                              ),
                          ],
                        ),
                      ),
                    ),
                  ),
                ),
              ),
            );
          },
        );
      },
    );
  }
}

class _CollapsedUnlockPill extends StatelessWidget {
  const _CollapsedUnlockPill({required this.onTap});

  final VoidCallback onTap;

  @override
  Widget build(BuildContext context) {
    return ClipRRect(
      borderRadius: BorderRadius.circular(999),
      child: BackdropFilter(
        filter: OsmiumGlass.filter(16),
        child: Material(
          color: const Color(0xA60E131D),
          child: InkWell(
            onTap: onTap,
            child: Container(
              padding: const EdgeInsets.symmetric(horizontal: 11, vertical: 6),
              decoration: BoxDecoration(
                borderRadius: BorderRadius.circular(999),
                border: Border.all(
                  color: OsmiumColors.sessionGlassBorder,
                  width: 0.8,
                ),
              ),
              child: const Row(
                mainAxisSize: MainAxisSize.min,
                children: [
                  Icon(
                    Icons.lock_open_rounded,
                    size: 14,
                    color: Color(0xFF93C5FD),
                  ),
                  SizedBox(width: 5),
                  Text(
                    '解锁电脑',
                    style: TextStyle(
                      color: Colors.white,
                      fontSize: 12,
                      fontWeight: FontWeight.w600,
                    ),
                  ),
                ],
              ),
            ),
          ),
        ),
      ),
    );
  }
}

class _PasswordDialogResult {
  const _PasswordDialogResult({
    this.password,
    this.clear = false,
    this.unlockNow = false,
  });

  final String? password;
  final bool clear;
  final bool unlockNow;
}

class _UnlockPasswordDialog extends StatefulWidget {
  const _UnlockPasswordDialog({required this.hasSavedPassword});

  final bool hasSavedPassword;

  @override
  State<_UnlockPasswordDialog> createState() => _UnlockPasswordDialogState();
}

class _UnlockPasswordDialogState extends State<_UnlockPasswordDialog> {
  final TextEditingController _controller = TextEditingController();
  bool _obscure = true;

  @override
  void dispose() {
    _controller.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final text = _controller.text;
    return AlertDialog(
      backgroundColor: const Color(0xFF151B27),
      shape: RoundedRectangleBorder(
        borderRadius: BorderRadius.circular(18),
        side: const BorderSide(
          color: OsmiumColors.sessionGlassBorder,
          width: 0.8,
        ),
      ),
      title: Text(
        widget.hasSavedPassword ? '修改电脑开机密码' : '保存电脑开机密码',
        style: const TextStyle(
          color: Colors.white,
          fontSize: 16.5,
          fontWeight: FontWeight.w600,
        ),
      ),
      content: Column(
        mainAxisSize: MainAxisSize.min,
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          TextField(
            controller: _controller,
            obscureText: _obscure,
            enableSuggestions: false,
            autocorrect: false,
            autofocus: true,
            style: const TextStyle(color: Colors.white, fontSize: 14),
            onChanged: (_) => setState(() {}),
            onSubmitted: (v) {
              if (v.isNotEmpty) {
                Navigator.of(context).pop(
                  _PasswordDialogResult(password: v, unlockNow: true),
                );
              }
            },
            decoration: InputDecoration(
              hintText: '输入 Windows 登录密码或 PIN',
              hintStyle: const TextStyle(color: Color(0x73FFFFFF)),
              filled: true,
              fillColor: const Color(0x1FFFFFFF),
              contentPadding:
                  const EdgeInsets.symmetric(horizontal: 12, vertical: 11),
              border: OutlineInputBorder(
                borderRadius: BorderRadius.circular(11),
                borderSide: BorderSide.none,
              ),
              suffixIcon: IconButton(
                onPressed: () => setState(() => _obscure = !_obscure),
                icon: Icon(
                  _obscure
                      ? Icons.visibility_outlined
                      : Icons.visibility_off_outlined,
                  color: Colors.white70,
                  size: 19,
                ),
              ),
            ),
          ),
          const SizedBox(height: 10),
          const Text(
            '密码仅通过系统加密存储保存在本机，不会上传到服务器或写入日志。',
            style: TextStyle(color: Color(0x9EFFFFFF), fontSize: 11.5),
          ),
        ],
      ),
      actions: [
        if (widget.hasSavedPassword)
          TextButton(
            onPressed: () => Navigator.of(context).pop(
              const _PasswordDialogResult(clear: true),
            ),
            child: const Text(
              '清除',
              style: TextStyle(color: Color(0xFFFCA5A5)),
            ),
          ),
        TextButton(
          onPressed: () => Navigator.of(context).pop(),
          child: const Text(
            '取消',
            style: TextStyle(color: Colors.white70),
          ),
        ),
        FilledButton(
          onPressed: text.isEmpty
              ? null
              : () => Navigator.of(context).pop(
                    _PasswordDialogResult(password: text, unlockNow: true),
                  ),
          style: FilledButton.styleFrom(
            backgroundColor: const Color(0xFF2563EB),
            foregroundColor: Colors.white,
          ),
          child: const Text('保存并解锁'),
        ),
      ],
    );
  }
}
