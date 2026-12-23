import 'dart:convert';

import 'package:flutter_secure_storage/flutter_secure_storage.dart';

import '../../core/models/account_models.dart';

class SecureStorageService {
  static const _kAccountSessionKey = 'osmium_account_session_v1';
  static const _kUnlockPwdPrefix = 'osmium_unlock_pwd_v1_';

  final FlutterSecureStorage _storage = const FlutterSecureStorage(
    aOptions: AndroidOptions(encryptedSharedPreferences: true),
  );

  String _unlockPwdKey(String deviceId) =>
      '$_kUnlockPwdPrefix${deviceId.trim().toLowerCase()}';

  Future<AccountSessionData?> loadAccountSession() async {
    try {
      final raw = await _storage.read(key: _kAccountSessionKey);
      if (raw == null || raw.isEmpty) return null;
      final map = jsonDecode(raw) as Map<String, dynamic>;
      return AccountSessionData.fromStoredJson(map);
    } catch (_) {
      return null;
    }
  }

  Future<void> saveAccountSession(AccountSessionData session) async {
    await _storage.write(
      key: _kAccountSessionKey,
      value: jsonEncode(session.toJson()),
    );
  }

  Future<void> clearAccountSession() async {
    await _storage.delete(key: _kAccountSessionKey);
  }

  Future<String?> loadUnlockPassword(String deviceId) async {
    final trimmed = deviceId.trim();
    if (trimmed.isEmpty) return null;
    try {
      final value = await _storage.read(key: _unlockPwdKey(trimmed));
      if (value == null || value.isEmpty) return null;
      return value;
    } catch (_) {
      return null;
    }
  }

  Future<void> saveUnlockPassword(String deviceId, String password) async {
    final trimmed = deviceId.trim();
    if (trimmed.isEmpty) return;
    if (password.isEmpty) {
      await clearUnlockPassword(trimmed);
      return;
    }
    await _storage.write(key: _unlockPwdKey(trimmed), value: password);
  }

  Future<void> clearUnlockPassword(String deviceId) async {
    final trimmed = deviceId.trim();
    if (trimmed.isEmpty) return;
    await _storage.delete(key: _unlockPwdKey(trimmed));
  }
}
