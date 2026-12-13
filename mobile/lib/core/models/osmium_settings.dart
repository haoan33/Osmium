import 'dart:math' as math;

import '../constants/osmium_constants.dart';

enum ControlMode {
  /// Default: direct screen tap-to-click with precision drag/long-press right-click
  directTouch,

  /// Precision virtual cursor / trackpad mode with micro-deceleration & magnifier
  precisionMouse,
}

enum OsdLevel { off, compact, standard, detailed }

/// Picture placement inside the session surface (#9).
enum DisplayMode {
  /// Keep the host aspect ratio and letterbox the extra space.
  fit,

  /// Fill the whole surface; the picture may be distorted.
  stretch,

  /// One host pixel per physical screen pixel, pannable.
  original,
}

enum ThemePreference { system, light, dark, monetSystem }

enum VideoCodecPref { auto, h264, hevc, av1 }

class ConnectionHistoryEntry {
  const ConnectionHistoryEntry({
    required this.deviceId,
    required this.deviceName,
    this.savedAccessCode = '',
    required this.lastConnectedAtMs,
    this.sameAccount = false,
  });

  final String deviceId;
  final String deviceName;
  final String savedAccessCode;
  final int lastConnectedAtMs;
  final bool sameAccount;

  Map<String, dynamic> toJson() => {
    'deviceId': deviceId,
    'deviceName': deviceName,
    'savedAccessCode': savedAccessCode,
    'lastConnectedAtMs': lastConnectedAtMs,
    'sameAccount': sameAccount,
  };

  factory ConnectionHistoryEntry.fromJson(Map<String, dynamic> json) {
    return ConnectionHistoryEntry(
      deviceId: (json['deviceId'] ?? '').toString(),
      deviceName: (json['deviceName'] ?? '').toString(),
      savedAccessCode: (json['savedAccessCode'] ?? '').toString(),
      lastConnectedAtMs: (json['lastConnectedAtMs'] as num?)?.toInt() ?? 0,
      sameAccount: json['sameAccount'] == true,
    );
  }
}

enum ConnectionRouteMode {
  lan(1, '局域网'),
  ipv6(2, 'IPv6'),
  ipv4(3, 'IPv4'),
  relay(4, '中转');

  const ConnectionRouteMode(this.routeCode, this.label);

  /// Matches native transport route codes (`1=LAN`, `2=IPv6`, `3=IPv4`, `4=Relay`).
  final int routeCode;
  final String label;

  static const List<int> defaultOrderCodes = [1, 2, 3, 4];

  static ConnectionRouteMode? fromCode(int code) {
    for (final mode in values) {
      if (mode.routeCode == code) return mode;
    }
    return null;
  }

  static List<int> normalizeOrder(Iterable<int> raw) {
    final result = <int>[];
    for (final code in raw) {
      if (fromCode(code) != null && !result.contains(code)) {
        result.add(code);
      }
    }
    for (final code in defaultOrderCodes) {
      if (!result.contains(code)) result.add(code);
    }
    return List.unmodifiable(result);
  }

  static List<int> normalizeEnabled(Iterable<int> raw) {
    final set = <int>{};
    for (final code in raw) {
      if (fromCode(code) != null) set.add(code);
    }
    if (set.isEmpty) {
      return List.unmodifiable(defaultOrderCodes);
    }
    return List.unmodifiable(defaultOrderCodes.where(set.contains));
  }

  static List<int> parseCodeList(dynamic raw, List<int> fallback) {
    if (raw is String) {
      final parsed = raw
          .split(',')
          .map((e) => int.tryParse(e.trim()))
          .whereType<int>()
          .toList();
      return parsed.isEmpty ? fallback : parsed;
    }
    if (raw is Iterable) {
      final parsed = raw
          .map((e) => e is num ? e.toInt() : int.tryParse('$e'))
          .whereType<int>()
          .toList();
      return parsed.isEmpty ? fallback : parsed;
    }
    return fallback;
  }
}

class OsmiumSettings {
  const OsmiumSettings({
    this.controlMode = ControlMode.directTouch,
    this.cursorSensitivity = 1.15,
    this.gameLookSpeed = 2.2,
    this.gameLookSensitivity = 1.0,
    this.capturedMouseSensitivity = 1.0,
    this.cursorScale = 1.0,
    this.precisionMagnifierEnabled = true,
    this.precisionDockEnabled = true,
    this.pinchZoomEnabled = true,
    this.autoShowIme = false,
    this.externalKeyboardShortcutForwarding = false,
    this.enableHaptics = true,
    this.desiredWidth = 1920,
    this.desiredHeight = 1080,
    this.matchClientResolution = false,
    this.displayResolutionMode = 0,
    this.customHostWidth = 0,
    this.customHostHeight = 0,
    this.displayScalePercent = 150,
    this.desiredFps = 60,
    this.desiredBitrateKbps = 12000,
    this.autoBitrate = true,
    this.adaptiveBitrateControl = true,
    this.unlockBitrate = false,
    this.codecPref = VideoCodecPref.auto,
    this.enableHdr = false,
    this.enableYuv444 = false,
    this.enableAudio = true,
    this.enableEncryption = true,
    this.relayOnly = false,
    this.usePrivateServer = true,
    this.useCustomAliyunRelay = true,
    this.conservativeNatPunch = false,
    this.connectionRouteOrder = ConnectionRouteMode.defaultOrderCodes,
    this.enabledConnectionRoutes = ConnectionRouteMode.defaultOrderCodes,
    this.signalingServerOverride = '',
    this.osdLevel = OsdLevel.compact,
    this.themePreference = ThemePreference.system,
    this.sharedClipboardEnabled = true,
    this.fileTransferEnabled = true,
    this.enableRemoteChat = true,
    this.keyboardOpacity = 0.78,
    this.displayMode = DisplayMode.fit,
    this.autoHideSessionRail = true,
    this.muteHostAudio = false,
  });

  final ControlMode controlMode;
  final double cursorSensitivity;

  /// Right-finger look pad: overall slide speed and fine sensitivity.
  final double gameLookSpeed;
  final double gameLookSensitivity;

  final double capturedMouseSensitivity;
  final double cursorScale;
  final bool precisionMagnifierEnabled;
  final bool precisionDockEnabled;
  final bool pinchZoomEnabled;
  final bool autoShowIme;
  final bool externalKeyboardShortcutForwarding;
  final bool enableHaptics;
  final int desiredWidth;
  final int desiredHeight;
  final bool matchClientResolution;

  /// Host display resolution mode:
  /// 0 = 跟随被控端 (FollowHost), 1 = 跟随主控端 (FollowClient), 2 = 指定被控端分辨率 (Custom).
  final int displayResolutionMode;
  final int customHostWidth;
  final int customHostHeight;

  /// Windows display DPI scale percentage synced with Windows Display Settings.
  /// 0 = 保持/恢复被控端原缩放; default = 150 (%).
  final int displayScalePercent;
  final int desiredFps;
  final int desiredBitrateKbps;
  final bool autoBitrate;
  final bool adaptiveBitrateControl;
  final bool unlockBitrate;
  final VideoCodecPref codecPref;

  static const int defaultMaxBitrateKbps = 150000;
  static const int unlockedMaxBitrateKbps = 500000;
  static const double minCursorScale = 0.5;
  static const double maxCursorScale = 1.5;

  int get maxBitrateKbps =>
      unlockBitrate ? unlockedMaxBitrateKbps : defaultMaxBitrateKbps;

  double get maxBitrateMbps => maxBitrateKbps / 1000.0;

  /// Bitrate ceiling sent to the host. In auto mode it follows resolution and
  /// frame rate (same table as the desktop client); the host's congestion
  /// control then adapts below it to what the link carries.
  int get streamBitrateKbps {
    if (!autoBitrate) {
      return desiredBitrateKbps.clamp(1000, maxBitrateKbps);
    }
    final bool isOriginal = desiredWidth <= 0 || desiredHeight <= 0;
    final int refW;
    final int refH;
    if (isOriginal) {
      if (displayResolutionMode == 2 &&
          customHostWidth > 0 &&
          customHostHeight > 0) {
        refW = customHostWidth;
        refH = customHostHeight;
      } else {
        refW = 3840;
        refH = 2160;
      }
    } else {
      refW = desiredWidth;
      refH = desiredHeight;
    }
    return recommendedBitrateKbps(
      refW,
      refH,
      desiredFps,
      yuv444: enableYuv444,
    ).clamp(1000, maxBitrateKbps);
  }

  static int recommendedBitrateKbps(
    int width,
    int height,
    int fps, {
    bool yuv444 = false,
  }) {
    final effW = width > 0 ? width : 1920;
    final effH = height > 0 ? height : 1080;
    final fpsFactor = (fps <= 60 ? fps : math.sqrt(fps / 60.0) * 60.0) / 30.0;
    final pixels = effW * effH;
    const table = <(int, double)>[
      (640 * 360, 1.0),
      (854 * 480, 2.0),
      (1280 * 720, 5.0),
      (1920 * 1080, 10.0),
      (2560 * 1440, 20.0),
      (3840 * 2160, 40.0),
      (5120 * 2880, 65.0),
      (7680 * 4320, 120.0),
    ];
    var resFactor = table.last.$2;
    for (var i = 0; i < table.length; i++) {
      if (pixels <= table[i].$1) {
        if (i == 0 || pixels == table[i].$1) {
          resFactor = table[i].$2;
        } else {
          final t =
              (pixels - table[i - 1].$1) / (table[i].$1 - table[i - 1].$1);
          resFactor = table[i - 1].$2 + t * (table[i].$2 - table[i - 1].$2);
        }
        break;
      }
    }
    if (yuv444) resFactor *= 2.0;
    return ((resFactor * fpsFactor).round() * 1000).clamp(1000, 500000);
  }

  final bool enableHdr;
  final bool enableYuv444;
  final bool enableAudio;
  final bool enableEncryption;
  final bool relayOnly;
  final bool usePrivateServer;
  final bool useCustomAliyunRelay;
  final bool conservativeNatPunch;
  final List<int> connectionRouteOrder;
  final List<int> enabledConnectionRoutes;

  List<ConnectionRouteMode> get orderedRouteModes =>
      ConnectionRouteMode.normalizeOrder(
        connectionRouteOrder,
      ).map((c) => ConnectionRouteMode.fromCode(c)!).toList(growable: false);

  List<ConnectionRouteMode> get enabledRouteModes =>
      ConnectionRouteMode.normalizeEnabled(
        enabledConnectionRoutes,
      ).map((c) => ConnectionRouteMode.fromCode(c)!).toList(growable: false);

  List<ConnectionRouteMode> get effectiveConnectionPlan {
    if (relayOnly) return const [ConnectionRouteMode.relay];
    final enabled = enabledRouteModes.toSet();
    final plan = orderedRouteModes
        .where(enabled.contains)
        .toList(growable: false);
    return plan.isEmpty ? const [ConnectionRouteMode.relay] : plan;
  }

  String get connectionRouteSummary {
    final plan = effectiveConnectionPlan;
    if (plan.length == ConnectionRouteMode.values.length &&
        plan[0] == ConnectionRouteMode.lan &&
        plan[1] == ConnectionRouteMode.ipv6 &&
        plan[2] == ConnectionRouteMode.ipv4 &&
        plan[3] == ConnectionRouteMode.relay) {
      return '默认顺序';
    }
    return plan.map((e) => e.label).join(' → ');
  }
  final String signalingServerOverride;
  final OsdLevel osdLevel;

  String get signalingServerUrl => signalingServerOverride.trim().isEmpty
      ? (usePrivateServer
            ? OsmiumConstants.privateSignalingUrl
            : OsmiumConstants.defaultSignalingUrl)
      : signalingServerOverride.trim();

  bool get isUsingPrivateServer =>
      signalingServerUrl.toLowerCase() ==
      OsmiumConstants.privateSignalingUrl.toLowerCase();
  final ThemePreference themePreference;
  final bool sharedClipboardEnabled;
  final bool fileTransferEnabled;
  final bool enableRemoteChat;
  final double keyboardOpacity;

  /// Picture placement used by the session surface (#9).
  final DisplayMode displayMode;
  final bool autoHideSessionRail;
  final bool muteHostAudio;

  OsmiumSettings copyWith({
    ControlMode? controlMode,
    double? cursorSensitivity,
    double? gameLookSpeed,
    double? gameLookSensitivity,
    double? capturedMouseSensitivity,
    double? cursorScale,
    bool? precisionMagnifierEnabled,
    bool? precisionDockEnabled,
    bool? pinchZoomEnabled,
    bool? autoShowIme,
    bool? externalKeyboardShortcutForwarding,
    bool? enableHaptics,
    int? desiredWidth,
    int? desiredHeight,
    bool? matchClientResolution,
    int? displayResolutionMode,
    int? customHostWidth,
    int? customHostHeight,
    int? displayScalePercent,
    int? desiredFps,
    int? desiredBitrateKbps,
    bool? autoBitrate,
    bool? adaptiveBitrateControl,
    bool? unlockBitrate,
    VideoCodecPref? codecPref,
    bool? enableHdr,
    bool? enableYuv444,
    bool? enableAudio,
    bool? enableEncryption,
    bool? relayOnly,
    bool? usePrivateServer,
    bool? useCustomAliyunRelay,
    bool? conservativeNatPunch,
    List<int>? connectionRouteOrder,
    List<int>? enabledConnectionRoutes,
    String? signalingServerOverride,
    OsdLevel? osdLevel,
    ThemePreference? themePreference,
    bool? sharedClipboardEnabled,
    bool? fileTransferEnabled,
    bool? enableRemoteChat,
    double? keyboardOpacity,
    DisplayMode? displayMode,
    bool? autoHideSessionRail,
    bool? muteHostAudio,
  }) {
    final resolvedMode = displayResolutionMode ??
        (matchClientResolution != null
            ? (matchClientResolution ? 1 : 0)
            : this.displayResolutionMode);
    return OsmiumSettings(
      controlMode: controlMode ?? this.controlMode,
      cursorSensitivity: cursorSensitivity ?? this.cursorSensitivity,
      gameLookSpeed: gameLookSpeed ?? this.gameLookSpeed,
      gameLookSensitivity: gameLookSensitivity ?? this.gameLookSensitivity,
      capturedMouseSensitivity:
          capturedMouseSensitivity ?? this.capturedMouseSensitivity,
      cursorScale: cursorScale ?? this.cursorScale,
      precisionMagnifierEnabled:
          precisionMagnifierEnabled ?? this.precisionMagnifierEnabled,
      precisionDockEnabled: precisionDockEnabled ?? this.precisionDockEnabled,
      pinchZoomEnabled: pinchZoomEnabled ?? this.pinchZoomEnabled,
      autoShowIme: autoShowIme ?? this.autoShowIme,
      externalKeyboardShortcutForwarding:
          externalKeyboardShortcutForwarding ??
          this.externalKeyboardShortcutForwarding,
      enableHaptics: enableHaptics ?? this.enableHaptics,
      desiredWidth: desiredWidth ?? this.desiredWidth,
      desiredHeight: desiredHeight ?? this.desiredHeight,
      matchClientResolution: resolvedMode == 1,
      displayResolutionMode: resolvedMode,
      customHostWidth: customHostWidth ?? this.customHostWidth,
      customHostHeight: customHostHeight ?? this.customHostHeight,
      displayScalePercent: displayScalePercent ?? this.displayScalePercent,
      desiredFps: desiredFps ?? this.desiredFps,
      desiredBitrateKbps: desiredBitrateKbps ?? this.desiredBitrateKbps,
      autoBitrate: autoBitrate ?? this.autoBitrate,
      adaptiveBitrateControl:
          adaptiveBitrateControl ?? this.adaptiveBitrateControl,
      unlockBitrate: unlockBitrate ?? this.unlockBitrate,
      codecPref: codecPref ?? this.codecPref,
      enableHdr: enableHdr ?? this.enableHdr,
      enableYuv444: enableYuv444 ?? this.enableYuv444,
      enableAudio: enableAudio ?? this.enableAudio,
      enableEncryption: enableEncryption ?? this.enableEncryption,
      relayOnly: relayOnly ?? this.relayOnly,
      usePrivateServer: usePrivateServer ?? this.usePrivateServer,
      useCustomAliyunRelay: useCustomAliyunRelay ?? this.useCustomAliyunRelay,
      conservativeNatPunch: conservativeNatPunch ?? this.conservativeNatPunch,
      connectionRouteOrder: ConnectionRouteMode.normalizeOrder(
        connectionRouteOrder ?? this.connectionRouteOrder,
      ),
      enabledConnectionRoutes: ConnectionRouteMode.normalizeEnabled(
        enabledConnectionRoutes ?? this.enabledConnectionRoutes,
      ),
      signalingServerOverride:
          signalingServerOverride ?? this.signalingServerOverride,
      osdLevel: osdLevel ?? this.osdLevel,
      themePreference: themePreference ?? this.themePreference,
      sharedClipboardEnabled:
          sharedClipboardEnabled ?? this.sharedClipboardEnabled,
      fileTransferEnabled: fileTransferEnabled ?? this.fileTransferEnabled,
      enableRemoteChat: enableRemoteChat ?? this.enableRemoteChat,
      keyboardOpacity: keyboardOpacity ?? this.keyboardOpacity,
      displayMode: displayMode ?? this.displayMode,
      autoHideSessionRail: autoHideSessionRail ?? this.autoHideSessionRail,
      muteHostAudio: muteHostAudio ?? this.muteHostAudio,
    );
  }

  Map<String, dynamic> toJson() => {
    'controlMode': controlMode.index,
    'cursorSensitivity': cursorSensitivity,
    'gameLookSpeed': gameLookSpeed,
    'gameLookSensitivity': gameLookSensitivity,
    'capturedMouseSensitivity': capturedMouseSensitivity,
    'cursorScale': cursorScale,
    'precisionMagnifierEnabled': precisionMagnifierEnabled,
    'precisionDockEnabled': precisionDockEnabled,
    'pinchZoomEnabled': pinchZoomEnabled,
    'autoShowIme': autoShowIme,
    'externalKeyboardShortcutForwarding': externalKeyboardShortcutForwarding,
    'enableHaptics': enableHaptics,
    'desiredWidth': desiredWidth,
    'desiredHeight': desiredHeight,
    'matchClientResolution': displayResolutionMode == 1,
    'displayResolutionMode': displayResolutionMode,
    'customHostWidth': customHostWidth,
    'customHostHeight': customHostHeight,
    'displayScalePercent': displayScalePercent,
    'desiredFps': desiredFps,
    'desiredBitrateKbps': desiredBitrateKbps,
    'autoBitrate': autoBitrate,
    'adaptiveBitrateControl': adaptiveBitrateControl,
    'unlockBitrate': unlockBitrate,
    'codecPref': codecPref.index,
    'enableHdr': enableHdr,
    'enableYuv444': enableYuv444,
    'enableAudio': enableAudio,
    'enableEncryption': enableEncryption,
    'relayOnly': relayOnly,
    'usePrivateServer': usePrivateServer,
    'useCustomAliyunRelay': useCustomAliyunRelay,
    'conservativeNatPunch': conservativeNatPunch,
    'connectionRouteOrder': ConnectionRouteMode.normalizeOrder(
      connectionRouteOrder,
    ).join(','),
    'enabledConnectionRoutes': ConnectionRouteMode.normalizeEnabled(
      enabledConnectionRoutes,
    ).join(','),
    'signalingServerOverride': signalingServerOverride,
    'osdLevel': osdLevel.index,
    'themePreference': themePreference.index,
    'sharedClipboardEnabled': sharedClipboardEnabled,
    'fileTransferEnabled': fileTransferEnabled,
    'enableRemoteChat': enableRemoteChat,
    'keyboardOpacity': keyboardOpacity,
    'displayMode': displayMode.index,
    'autoHideSessionRail': autoHideSessionRail,
    'muteHostAudio': muteHostAudio,
  };

  factory OsmiumSettings.fromJson(Map<String, dynamic> json) {
    T enumAt<T>(List<T> values, dynamic idx, T fallback) {
      final i = (idx as num?)?.toInt();
      if (i == null || i < 0 || i >= values.length) return fallback;
      return values[i];
    }

    final savedMode = (json['displayResolutionMode'] as num?)?.toInt() ??
        (json['matchClientResolution'] == true ? 1 : 0);
    final clampedMode = savedMode.clamp(0, 2);
    final savedScale = (json['displayScalePercent'] as num?)?.toInt() ?? 150;
    final rawDesiredW = (json['desiredWidth'] as num?)?.toInt() ?? 1920;
    final rawDesiredH = (json['desiredHeight'] as num?)?.toInt() ?? 1080;
    final isLegacy4k = rawDesiredW >= 3840 && rawDesiredH >= 2160;
    final resolvedDesiredW = isLegacy4k ? 0 : rawDesiredW;
    final resolvedDesiredH = isLegacy4k ? 0 : rawDesiredH;

    return OsmiumSettings(
      controlMode: enumAt(
        ControlMode.values,
        json['controlMode'],
        ControlMode.directTouch,
      ),
      cursorSensitivity:
          (json['cursorSensitivity'] as num?)?.toDouble() ?? 1.15,
      gameLookSpeed:
          ((json['gameLookSpeed'] as num?)?.toDouble() ?? 2.2).clamp(0.4, 3.0),
      gameLookSensitivity:
          ((json['gameLookSensitivity'] as num?)?.toDouble() ?? 1.0)
              .clamp(0.4, 2.5),
      capturedMouseSensitivity:
          ((json['capturedMouseSensitivity'] as num?)?.toDouble() ?? 1.0)
              .clamp(0.4, 2.5),
      cursorScale: ((json['cursorScale'] as num?)?.toDouble() ?? 1.0)
          .clamp(minCursorScale, maxCursorScale),
      precisionMagnifierEnabled: json['precisionMagnifierEnabled'] != false,
      precisionDockEnabled: json['precisionDockEnabled'] != false,
      pinchZoomEnabled: json['pinchZoomEnabled'] != false,
      autoShowIme: json['autoShowIme'] == true,
      externalKeyboardShortcutForwarding:
          json['externalKeyboardShortcutForwarding'] == true,
      enableHaptics: json['enableHaptics'] != false,
      desiredWidth: resolvedDesiredW,
      desiredHeight: resolvedDesiredH,
      matchClientResolution: clampedMode == 1,
      displayResolutionMode: clampedMode,
      customHostWidth: (json['customHostWidth'] as num?)?.toInt() ?? 0,
      customHostHeight: (json['customHostHeight'] as num?)?.toInt() ?? 0,
      displayScalePercent: savedScale == 0 ? 0 : savedScale.clamp(100, 300),
      desiredFps: ((json['desiredFps'] as num?)?.toInt() ?? 60).clamp(
        OsmiumConstants.minStreamFps,
        OsmiumConstants.maxStreamFps,
      ),
      desiredBitrateKbps:
          (json['desiredBitrateKbps'] as num?)?.toInt() ?? 12000,
      autoBitrate: json['autoBitrate'] != false,
      adaptiveBitrateControl: json['adaptiveBitrateControl'] != false,
      unlockBitrate: json['unlockBitrate'] == true,
      codecPref: enumAt(
        VideoCodecPref.values,
        json['codecPref'],
        VideoCodecPref.auto,
      ),
      enableHdr: json['enableHdr'] == true,
      enableYuv444: json['enableYuv444'] == true,
      enableAudio: json['enableAudio'] != false,
      enableEncryption: json['enableEncryption'] != false,
      relayOnly: json['relayOnly'] == true,
      usePrivateServer: json['usePrivateServer'] != false,
      useCustomAliyunRelay: json['useCustomAliyunRelay'] != false,
      conservativeNatPunch: json['conservativeNatPunch'] == true,
      connectionRouteOrder: ConnectionRouteMode.normalizeOrder(
        ConnectionRouteMode.parseCodeList(
          json['connectionRouteOrder'],
          ConnectionRouteMode.defaultOrderCodes,
        ),
      ),
      enabledConnectionRoutes: ConnectionRouteMode.normalizeEnabled(
        ConnectionRouteMode.parseCodeList(
          json['enabledConnectionRoutes'],
          ConnectionRouteMode.defaultOrderCodes,
        ),
      ),
      signalingServerOverride:
          (json['signalingServerOverride'] ?? '').toString().trim(),
      osdLevel: enumAt(OsdLevel.values, json['osdLevel'], OsdLevel.compact),
      themePreference: enumAt(
        ThemePreference.values,
        json['themePreference'],
        ThemePreference.system,
      ),
      sharedClipboardEnabled: json['sharedClipboardEnabled'] != false,
      fileTransferEnabled: json['fileTransferEnabled'] != false,
      enableRemoteChat: json['enableRemoteChat'] != false,
      keyboardOpacity: (json['keyboardOpacity'] as num?)?.toDouble() ?? 0.78,
      displayMode: enumAt(DisplayMode.values, json['displayMode'], DisplayMode.fit),
      autoHideSessionRail: json['autoHideSessionRail'] != false,
      muteHostAudio: json['muteHostAudio'] == true,
    );
  }
}
