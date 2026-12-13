import 'package:flutter/services.dart';

class OsmiumConstants {
  OsmiumConstants._();

  static const String defaultSignalingUrl = 'wss://api.osmiumremote.org';
  static const String defaultApiBaseUrl = 'https://api.osmiumremote.org';
  static const String privateSignalingUrl = 'ws://121.40.61.194:49380';
  static const String privateApiBaseUrl = 'http://121.40.61.194:49380';
  static const String privateLoginEmailDomain = 'osmium.local';
  static const String customAliyunRelayHost = '121.40.61.194';
  static const int customAliyunRelayPort = 49383;
  static const String customAliyunRelayEndpoint =
      'ws://$customAliyunRelayHost:$customAliyunRelayPort';
  static const String customAliyunRelayToken = '5430dc21030a5c8bcab5a6e6d5482004';
  static const String customRelayMarkerType = 'osmium-relay';
  static const String protocolVersion = '1.5.2.0';
  static const String minimumSupportedVersion = '1.3.0.0';
  static const String userAgent = 'Osmium-Mobile/$protocolVersion';

  static bool isVersionSupported(String? raw) {
    if (raw == null) return false;
    final clean = raw.trim().replaceFirst(RegExp(r'^[vV]'), '');
    final m = RegExp(r'^(\d+)\.(\d+)(?:\.(\d+))?(?:\.(\d+))?').firstMatch(clean);
    if (m == null) return false;
    final maj = int.parse(m.group(1)!);
    final min = int.parse(m.group(2)!);
    final pat = int.parse(m.group(3) ?? '0');
    final bld = int.parse(m.group(4) ?? '0');
    if (maj != 1) return maj > 1;
    if (min != 3) return min > 3;
    if (pat != 0) return pat > 0;
    return bld >= 0;
  }

  /// Frame-rate choices supported by the Windows host.
  static const int minStreamFps = 10;
  static const int maxStreamFps = 240;
  static const List<int> fpsPresets = [30, 60, 90, 120, 144, 165, maxStreamFps];
}

/// Mirrors Windows `Osmium.Core.Models.OsmiumErrorCode`.
class OsmiumErrorCode {
  OsmiumErrorCode._();

  static const int ok = 0;
  static const int captchaRequired = 100;
  static const int accountCaptchaRequired = captchaRequired;
  static const int challengePending = 101;
  static const int twoFaRequired = 102;
  static const int invalidInput = 1001;
  static const int payloadTooLarge = 1003;
  static const int invalidEmail = 1004;
  static const int invalidPassword = 1005;
  static const int invalidOtpFormat = 1006;
  static const int invalidUsername = 1007;
  static const int invalidAvatar = 1008;
  static const int oauthProviderInvalid = 1014;
  static const int passwordMatchesAccount = 1015;
  static const int forbidden = 2001;
  static const int invalidCredentials = 2002;
  static const int emailAlreadyRegistered = 2003;
  static const int accountNotFound = 2004;
  static const int accountLocked = 2005;
  static const int emailMismatch = 2008;
  static const int accountAuthRequired = 2010;
  static const int blacklistedByHost = 2011;
  static const int accountProfileIncomplete = 2012;
  static const int accountEmailRequired = 2013;
  static const int passwordAlreadySet = 2014;
  static const int oauthAlreadyBound = 2015;
  static const int oauthProviderAlreadyBound = 2016;
  static const int twoFaAlreadyEnabled = 2017;
  static const int twoFaNotEnabled = 2018;
  static const int loginKeyInvalid = 2019;
  static const int recoveryEmailNotSet = 2020;
  static const int recoveryEmailAlreadyUsed = 2021;
  static const int recoveryEmailSameAsPrimary = 2022;
  static const int otpExpired = 3007;
  static const int otpInvalid = 3008;
  static const int otpTooManyAttempts = 3009;
  static const int otpCooldown = 3010;
  static const int qrExpired = 3011;
  static const int qrNotFound = 3012;
  static const int qrInvalidSignature = 3013;
  static const int qrStateInvalid = 3014;
  static const int qrConfirmCooldown = 3015;
  static const int qrCancelled = 3016;
  static const int oauthExpired = 3017;
  static const int oauthFailed = 3018;
  static const int twoFaInvalid = 3019;
  static const int twoFaExpired = 3020;
  static const int recoverySessionExpired = 3021;
  static const int emailConfirmTooManyAttempts = 3022;
  static const int rateLimited = 4001;
  static const int serviceQuotaExceeded = 4004;
  static const int connectCooldown = 4005;
  static const int deviceOffline = 4006;
  static const int remoteDisabled = 4007;
  static const int selfConnect = 4008;
  static const int powerDisabled = 4011;
  static const int powerUnsupported = 4012;
  static const int powerCooldown = 4013;
  static const int usernameChangeCooldown = 4014;
  static const int avatarChangeCooldown = 4015;
  static const int emailChangeCooldown = 4016;
  static const int passwordResetCooldown = 4017;
  static const int quickLaunchDisabled = 4018;
  static const int quickLaunchNotFound = 4019;
  static const int quickLaunchLimitExceeded = 4020;
  static const int quickLaunchUnsupported = 4021;
  static const int loginKeyLimitExceeded = 4022;
  static const int versionUnsupported = 4023;
  static const int deviceIdConflict = 4024;
  static const int recoveryEmailChangeCooldown = 4025;
  static const int registrationDailyLimit = 4026;
  static const int smtpNotConfigured = 5004;
  static const int smtpSendFailed = 5005;
  static const int smtpTimeout = 5006;
  static const int oauthNotConfigured = 5007;
}

class WinKeySpec {
  const WinKeySpec({
    required this.vk,
    required this.scan,
    this.isExtended = false,
  });

  final int vk;
  final int scan;
  final bool isExtended;
}

/// Standard Windows Virtual-Key + Hardware ScanCode table matching Osmium Host injector.
class WinKeys {
  WinKeys._();

  static const esc = WinKeySpec(vk: 0x1B, scan: 0x01);
  static const tab = WinKeySpec(vk: 0x09, scan: 0x0F);
  static const capsLock = WinKeySpec(vk: 0x14, scan: 0x3A);
  static const shift = WinKeySpec(vk: 0x10, scan: 0x2A);
  static const lShift = WinKeySpec(vk: 0xA0, scan: 0x2A);
  static const rShift = WinKeySpec(vk: 0xA1, scan: 0x36);
  static const ctrl = WinKeySpec(vk: 0x11, scan: 0x1D);
  static const lCtrl = WinKeySpec(vk: 0xA2, scan: 0x1D);
  static const rCtrl = WinKeySpec(vk: 0xA3, scan: 0x1D, isExtended: true);
  static const alt = WinKeySpec(vk: 0x12, scan: 0x38);
  static const lAlt = WinKeySpec(vk: 0xA4, scan: 0x38);
  static const rAlt = WinKeySpec(vk: 0xA5, scan: 0x38, isExtended: true);
  static const lWin = WinKeySpec(vk: 0x5B, scan: 0x5B, isExtended: true);
  static const space = WinKeySpec(vk: 0x20, scan: 0x39);
  static const enter = WinKeySpec(vk: 0x0D, scan: 0x1C);
  static const backspace = WinKeySpec(vk: 0x08, scan: 0x0E);
  static const delete = WinKeySpec(vk: 0x2E, scan: 0x53, isExtended: true);
  static const insert = WinKeySpec(vk: 0x2D, scan: 0x52, isExtended: true);
  static const home = WinKeySpec(vk: 0x24, scan: 0x47, isExtended: true);
  static const end = WinKeySpec(vk: 0x23, scan: 0x4F, isExtended: true);
  static const pageUp = WinKeySpec(vk: 0x21, scan: 0x49, isExtended: true);
  static const pageDown = WinKeySpec(vk: 0x22, scan: 0x51, isExtended: true);
  static const printScreen = WinKeySpec(vk: 0x2C, scan: 0x37, isExtended: true);

  static const arrowUp = WinKeySpec(vk: 0x26, scan: 0x48, isExtended: true);
  static const arrowDown = WinKeySpec(vk: 0x28, scan: 0x50, isExtended: true);
  static const arrowLeft = WinKeySpec(vk: 0x25, scan: 0x4B, isExtended: true);
  static const arrowRight = WinKeySpec(vk: 0x27, scan: 0x4D, isExtended: true);

  static const f1 = WinKeySpec(vk: 0x70, scan: 0x3B);
  static const f2 = WinKeySpec(vk: 0x71, scan: 0x3C);
  static const f3 = WinKeySpec(vk: 0x72, scan: 0x3D);
  static const f4 = WinKeySpec(vk: 0x73, scan: 0x3E);
  static const f5 = WinKeySpec(vk: 0x74, scan: 0x3F);
  static const f6 = WinKeySpec(vk: 0x75, scan: 0x40);
  static const f7 = WinKeySpec(vk: 0x76, scan: 0x41);
  static const f8 = WinKeySpec(vk: 0x77, scan: 0x42);
  static const f9 = WinKeySpec(vk: 0x78, scan: 0x43);
  static const f10 = WinKeySpec(vk: 0x79, scan: 0x44);
  static const f11 = WinKeySpec(vk: 0x7A, scan: 0x57);
  static const f12 = WinKeySpec(vk: 0x7B, scan: 0x58);

  static const Map<String, WinKeySpec> byLabel = {
    '1': WinKeySpec(vk: 0x31, scan: 0x02),
    '2': WinKeySpec(vk: 0x32, scan: 0x03),
    '3': WinKeySpec(vk: 0x33, scan: 0x04),
    '4': WinKeySpec(vk: 0x34, scan: 0x05),
    '5': WinKeySpec(vk: 0x35, scan: 0x06),
    '6': WinKeySpec(vk: 0x36, scan: 0x07),
    '7': WinKeySpec(vk: 0x37, scan: 0x08),
    '8': WinKeySpec(vk: 0x38, scan: 0x09),
    '9': WinKeySpec(vk: 0x39, scan: 0x0A),
    '0': WinKeySpec(vk: 0x30, scan: 0x0B),
    '-': WinKeySpec(vk: 0xBD, scan: 0x0C),
    '=': WinKeySpec(vk: 0xBB, scan: 0x0D),
    '`': WinKeySpec(vk: 0xC0, scan: 0x29),
    'Q': WinKeySpec(vk: 0x51, scan: 0x10),
    'W': WinKeySpec(vk: 0x57, scan: 0x11),
    'E': WinKeySpec(vk: 0x45, scan: 0x12),
    'R': WinKeySpec(vk: 0x52, scan: 0x13),
    'T': WinKeySpec(vk: 0x54, scan: 0x14),
    'Y': WinKeySpec(vk: 0x59, scan: 0x15),
    'U': WinKeySpec(vk: 0x55, scan: 0x16),
    'I': WinKeySpec(vk: 0x49, scan: 0x17),
    'O': WinKeySpec(vk: 0x4F, scan: 0x18),
    'P': WinKeySpec(vk: 0x50, scan: 0x19),
    '[': WinKeySpec(vk: 0xDB, scan: 0x1A),
    ']': WinKeySpec(vk: 0xDD, scan: 0x1B),
    '\\': WinKeySpec(vk: 0xDC, scan: 0x2B),
    'A': WinKeySpec(vk: 0x41, scan: 0x1E),
    'S': WinKeySpec(vk: 0x53, scan: 0x1F),
    'D': WinKeySpec(vk: 0x44, scan: 0x20),
    'F': WinKeySpec(vk: 0x46, scan: 0x21),
    'G': WinKeySpec(vk: 0x47, scan: 0x22),
    'H': WinKeySpec(vk: 0x48, scan: 0x23),
    'J': WinKeySpec(vk: 0x4A, scan: 0x24),
    'K': WinKeySpec(vk: 0x4B, scan: 0x25),
    'L': WinKeySpec(vk: 0x4C, scan: 0x26),
    ';': WinKeySpec(vk: 0xBA, scan: 0x27),
    '\'': WinKeySpec(vk: 0xDE, scan: 0x28),
    'Z': WinKeySpec(vk: 0x5A, scan: 0x2C),
    'X': WinKeySpec(vk: 0x58, scan: 0x2D),
    'C': WinKeySpec(vk: 0x43, scan: 0x2E),
    'V': WinKeySpec(vk: 0x56, scan: 0x2F),
    'B': WinKeySpec(vk: 0x42, scan: 0x30),
    'N': WinKeySpec(vk: 0x4E, scan: 0x31),
    'M': WinKeySpec(vk: 0x4D, scan: 0x32),
    ',': WinKeySpec(vk: 0xBC, scan: 0x33),
    '.': WinKeySpec(vk: 0xBE, scan: 0x34),
    '/': WinKeySpec(vk: 0xBF, scan: 0x35),
  };

  static const rWin = WinKeySpec(vk: 0x5C, scan: 0x5C, isExtended: true);
  static const contextMenu = WinKeySpec(vk: 0x5D, scan: 0x5D, isExtended: true);
  static const numLock = WinKeySpec(vk: 0x90, scan: 0x45, isExtended: true);
  static const scrollLock = WinKeySpec(vk: 0x91, scan: 0x46);
  static const pause = WinKeySpec(vk: 0x13, scan: 0x45);

  /// Maps a Flutter [PhysicalKeyboardKey] (USB HID usage) from a Bluetooth or
  /// USB hardware keyboard to the Windows virtual key + scan code expected by
  /// the host injector.
  static WinKeySpec? fromPhysicalKey(PhysicalKeyboardKey key) =>
      _byPhysicalKey[key];

  static final Map<PhysicalKeyboardKey, WinKeySpec> _byPhysicalKey = {
    PhysicalKeyboardKey.escape: esc,
    PhysicalKeyboardKey.tab: tab,
    PhysicalKeyboardKey.capsLock: capsLock,
    PhysicalKeyboardKey.shiftLeft: lShift,
    PhysicalKeyboardKey.shiftRight: rShift,
    PhysicalKeyboardKey.controlLeft: lCtrl,
    PhysicalKeyboardKey.controlRight: rCtrl,
    PhysicalKeyboardKey.altLeft: lAlt,
    PhysicalKeyboardKey.altRight: rAlt,
    PhysicalKeyboardKey.metaLeft: lWin,
    PhysicalKeyboardKey.metaRight: rWin,
    PhysicalKeyboardKey.contextMenu: contextMenu,
    PhysicalKeyboardKey.space: space,
    PhysicalKeyboardKey.enter: enter,
    PhysicalKeyboardKey.backspace: backspace,
    PhysicalKeyboardKey.delete: delete,
    PhysicalKeyboardKey.insert: insert,
    PhysicalKeyboardKey.home: home,
    PhysicalKeyboardKey.end: end,
    PhysicalKeyboardKey.pageUp: pageUp,
    PhysicalKeyboardKey.pageDown: pageDown,
    PhysicalKeyboardKey.printScreen: printScreen,
    PhysicalKeyboardKey.scrollLock: scrollLock,
    PhysicalKeyboardKey.pause: pause,
    PhysicalKeyboardKey.numLock: numLock,
    PhysicalKeyboardKey.arrowUp: arrowUp,
    PhysicalKeyboardKey.arrowDown: arrowDown,
    PhysicalKeyboardKey.arrowLeft: arrowLeft,
    PhysicalKeyboardKey.arrowRight: arrowRight,
    PhysicalKeyboardKey.f1: f1,
    PhysicalKeyboardKey.f2: f2,
    PhysicalKeyboardKey.f3: f3,
    PhysicalKeyboardKey.f4: f4,
    PhysicalKeyboardKey.f5: f5,
    PhysicalKeyboardKey.f6: f6,
    PhysicalKeyboardKey.f7: f7,
    PhysicalKeyboardKey.f8: f8,
    PhysicalKeyboardKey.f9: f9,
    PhysicalKeyboardKey.f10: f10,
    PhysicalKeyboardKey.f11: f11,
    PhysicalKeyboardKey.f12: f12,
    PhysicalKeyboardKey.digit1: byLabel['1']!,
    PhysicalKeyboardKey.digit2: byLabel['2']!,
    PhysicalKeyboardKey.digit3: byLabel['3']!,
    PhysicalKeyboardKey.digit4: byLabel['4']!,
    PhysicalKeyboardKey.digit5: byLabel['5']!,
    PhysicalKeyboardKey.digit6: byLabel['6']!,
    PhysicalKeyboardKey.digit7: byLabel['7']!,
    PhysicalKeyboardKey.digit8: byLabel['8']!,
    PhysicalKeyboardKey.digit9: byLabel['9']!,
    PhysicalKeyboardKey.digit0: byLabel['0']!,
    PhysicalKeyboardKey.minus: byLabel['-']!,
    PhysicalKeyboardKey.equal: byLabel['=']!,
    PhysicalKeyboardKey.backquote: byLabel['`']!,
    PhysicalKeyboardKey.keyQ: byLabel['Q']!,
    PhysicalKeyboardKey.keyW: byLabel['W']!,
    PhysicalKeyboardKey.keyE: byLabel['E']!,
    PhysicalKeyboardKey.keyR: byLabel['R']!,
    PhysicalKeyboardKey.keyT: byLabel['T']!,
    PhysicalKeyboardKey.keyY: byLabel['Y']!,
    PhysicalKeyboardKey.keyU: byLabel['U']!,
    PhysicalKeyboardKey.keyI: byLabel['I']!,
    PhysicalKeyboardKey.keyO: byLabel['O']!,
    PhysicalKeyboardKey.keyP: byLabel['P']!,
    PhysicalKeyboardKey.bracketLeft: byLabel['[']!,
    PhysicalKeyboardKey.bracketRight: byLabel[']']!,
    PhysicalKeyboardKey.backslash: byLabel['\\']!,
    PhysicalKeyboardKey.keyA: byLabel['A']!,
    PhysicalKeyboardKey.keyS: byLabel['S']!,
    PhysicalKeyboardKey.keyD: byLabel['D']!,
    PhysicalKeyboardKey.keyF: byLabel['F']!,
    PhysicalKeyboardKey.keyG: byLabel['G']!,
    PhysicalKeyboardKey.keyH: byLabel['H']!,
    PhysicalKeyboardKey.keyJ: byLabel['J']!,
    PhysicalKeyboardKey.keyK: byLabel['K']!,
    PhysicalKeyboardKey.keyL: byLabel['L']!,
    PhysicalKeyboardKey.semicolon: byLabel[';']!,
    PhysicalKeyboardKey.quote: byLabel['\'']!,
    PhysicalKeyboardKey.keyZ: byLabel['Z']!,
    PhysicalKeyboardKey.keyX: byLabel['X']!,
    PhysicalKeyboardKey.keyC: byLabel['C']!,
    PhysicalKeyboardKey.keyV: byLabel['V']!,
    PhysicalKeyboardKey.keyB: byLabel['B']!,
    PhysicalKeyboardKey.keyN: byLabel['N']!,
    PhysicalKeyboardKey.keyM: byLabel['M']!,
    PhysicalKeyboardKey.comma: byLabel[',']!,
    PhysicalKeyboardKey.period: byLabel['.']!,
    PhysicalKeyboardKey.slash: byLabel['/']!,
    PhysicalKeyboardKey.numpad0: const WinKeySpec(vk: 0x60, scan: 0x52),
    PhysicalKeyboardKey.numpad1: const WinKeySpec(vk: 0x61, scan: 0x4F),
    PhysicalKeyboardKey.numpad2: const WinKeySpec(vk: 0x62, scan: 0x50),
    PhysicalKeyboardKey.numpad3: const WinKeySpec(vk: 0x63, scan: 0x51),
    PhysicalKeyboardKey.numpad4: const WinKeySpec(vk: 0x64, scan: 0x4B),
    PhysicalKeyboardKey.numpad5: const WinKeySpec(vk: 0x65, scan: 0x4C),
    PhysicalKeyboardKey.numpad6: const WinKeySpec(vk: 0x66, scan: 0x4D),
    PhysicalKeyboardKey.numpad7: const WinKeySpec(vk: 0x67, scan: 0x47),
    PhysicalKeyboardKey.numpad8: const WinKeySpec(vk: 0x68, scan: 0x48),
    PhysicalKeyboardKey.numpad9: const WinKeySpec(vk: 0x69, scan: 0x49),
    PhysicalKeyboardKey.numpadDecimal: const WinKeySpec(vk: 0x6E, scan: 0x53),
    PhysicalKeyboardKey.numpadDivide:
        const WinKeySpec(vk: 0x6F, scan: 0x35, isExtended: true),
    PhysicalKeyboardKey.numpadMultiply: const WinKeySpec(vk: 0x6A, scan: 0x37),
    PhysicalKeyboardKey.numpadSubtract: const WinKeySpec(vk: 0x6D, scan: 0x4A),
    PhysicalKeyboardKey.numpadAdd: const WinKeySpec(vk: 0x6B, scan: 0x4E),
    PhysicalKeyboardKey.numpadEnter:
        const WinKeySpec(vk: 0x0D, scan: 0x1C, isExtended: true),
  };

  /// Maps an Android `KeyEvent` keyCode (+ Linux scanCode) intercepted by the
  /// accessibility service to the Windows virtual key + scan code table above.
  static WinKeySpec? fromAndroidKey(
    int keyCode,
    int scanCode, {
    int metaState = 0,
  }) {
    // Check Linux evdev scanCode first for system keys that Android tablet ROMs
    // frequently remap (e.g. Win -> HOME/SEARCH/ASSIST, Esc -> BACK).
    switch (scanCode) {
      case 1:
      case 158: // KEY_BACK on tablet keyboards
        return esc;
      case 15:
        return tab;
      case 29:
        return lCtrl;
      case 42:
        return lShift;
      case 54:
        return rShift;
      case 56:
        return lAlt;
      case 57:
        return space;
      case 58:
        return capsLock;
      case 59:
        return f1;
      case 60:
        return f2;
      case 61:
        return f3;
      case 62:
        return f4;
      case 63:
        return f5;
      case 64:
        return f6;
      case 65:
        return f7;
      case 66:
        return f8;
      case 67:
        return f9;
      case 68:
        return f10;
      case 87:
        return f11;
      case 88:
        return f12;
      case 97:
        return rCtrl;
      case 100:
        return rAlt;
      case 125:
      case 172: // KEY_HOMEPAGE
      case 217: // KEY_SEARCH
        return lWin;
      case 126:
        return rWin;
      case 127:
      case 139: // KEY_MENU
        return contextMenu;
    }
    if (keyCode == 3 ||
        keyCode == 84 ||
        keyCode == 219 ||
        keyCode == 231 ||
        keyCode == 284) {
      // KEYCODE_HOME / SEARCH / ASSIST / VOICE_ASSIST / ALL_APPS on tablet keyboards
      return lWin;
    }
    if (keyCode == 4) {
      // Physical KEYCODE_BACK from external keyboard -> Esc
      return esc;
    }
    if (keyCode == 204) {
      // KEYCODE_LANGUAGE_SWITCH (Ctrl+Space or Globe key)
      return space;
    }
    if (keyCode == 187 || keyCode == 312) {
      // KEYCODE_APP_SWITCH / KEYCODE_RECENT_APPS
      const metaAltOn = 0x02;
      return (metaState & metaAltOn) != 0 ? tab : lWin;
    }
    return _byAndroidKeyCode[keyCode];
  }

  static final Map<int, WinKeySpec> _byAndroidKeyCode = {
    3: lWin, // KEYCODE_HOME (physical keyboard)
    4: esc, // KEYCODE_BACK (physical keyboard)
    111: esc, // KEYCODE_ESCAPE
    61: tab, // KEYCODE_TAB
    115: capsLock, // KEYCODE_CAPS_LOCK
    59: lShift, // KEYCODE_SHIFT_LEFT
    60: rShift, // KEYCODE_SHIFT_RIGHT
    113: lCtrl, // KEYCODE_CTRL_LEFT
    114: rCtrl, // KEYCODE_CTRL_RIGHT
    57: lAlt, // KEYCODE_ALT_LEFT
    58: rAlt, // KEYCODE_ALT_RIGHT
    117: lWin, // KEYCODE_META_LEFT
    118: rWin, // KEYCODE_META_RIGHT
    84: lWin, // KEYCODE_SEARCH (BT Android-mode Win/Cmd key)
    219: lWin, // KEYCODE_ASSIST
    231: lWin, // KEYCODE_VOICE_ASSIST
    284: lWin, // KEYCODE_ALL_APPS
    204: space, // KEYCODE_LANGUAGE_SWITCH
    82: contextMenu, // KEYCODE_MENU
    62: space, // KEYCODE_SPACE
    66: enter, // KEYCODE_ENTER
    67: backspace, // KEYCODE_DEL
    112: delete, // KEYCODE_FORWARD_DEL
    124: insert, // KEYCODE_INSERT
    122: home, // KEYCODE_MOVE_HOME
    123: end, // KEYCODE_MOVE_END
    92: pageUp, // KEYCODE_PAGE_UP
    93: pageDown, // KEYCODE_PAGE_DOWN
    120: printScreen, // KEYCODE_SYSRQ
    116: scrollLock, // KEYCODE_SCROLL_LOCK
    121: pause, // KEYCODE_BREAK
    143: numLock, // KEYCODE_NUM_LOCK
    19: arrowUp, // KEYCODE_DPAD_UP
    20: arrowDown, // KEYCODE_DPAD_DOWN
    21: arrowLeft, // KEYCODE_DPAD_LEFT
    22: arrowRight, // KEYCODE_DPAD_RIGHT
    131: f1,
    132: f2,
    133: f3,
    134: f4,
    135: f5,
    136: f6,
    137: f7,
    138: f8,
    139: f9,
    140: f10,
    141: f11,
    142: f12,
    7: byLabel['0']!,
    8: byLabel['1']!,
    9: byLabel['2']!,
    10: byLabel['3']!,
    11: byLabel['4']!,
    12: byLabel['5']!,
    13: byLabel['6']!,
    14: byLabel['7']!,
    15: byLabel['8']!,
    16: byLabel['9']!,
    69: byLabel['-']!,
    70: byLabel['=']!,
    68: byLabel['`']!,
    29: byLabel['A']!,
    30: byLabel['B']!,
    31: byLabel['C']!,
    32: byLabel['D']!,
    33: byLabel['E']!,
    34: byLabel['F']!,
    35: byLabel['G']!,
    36: byLabel['H']!,
    37: byLabel['I']!,
    38: byLabel['J']!,
    39: byLabel['K']!,
    40: byLabel['L']!,
    41: byLabel['M']!,
    42: byLabel['N']!,
    43: byLabel['O']!,
    44: byLabel['P']!,
    45: byLabel['Q']!,
    46: byLabel['R']!,
    47: byLabel['S']!,
    48: byLabel['T']!,
    49: byLabel['U']!,
    50: byLabel['V']!,
    51: byLabel['W']!,
    52: byLabel['X']!,
    53: byLabel['Y']!,
    54: byLabel['Z']!,
    71: byLabel['[']!,
    72: byLabel[']']!,
    73: byLabel['\\']!,
    74: byLabel[';']!,
    75: byLabel['\'']!,
    55: byLabel[',']!,
    56: byLabel['.']!,
    76: byLabel['/']!,
    144: _byPhysicalKey[PhysicalKeyboardKey.numpad0]!,
    145: _byPhysicalKey[PhysicalKeyboardKey.numpad1]!,
    146: _byPhysicalKey[PhysicalKeyboardKey.numpad2]!,
    147: _byPhysicalKey[PhysicalKeyboardKey.numpad3]!,
    148: _byPhysicalKey[PhysicalKeyboardKey.numpad4]!,
    149: _byPhysicalKey[PhysicalKeyboardKey.numpad5]!,
    150: _byPhysicalKey[PhysicalKeyboardKey.numpad6]!,
    151: _byPhysicalKey[PhysicalKeyboardKey.numpad7]!,
    152: _byPhysicalKey[PhysicalKeyboardKey.numpad8]!,
    153: _byPhysicalKey[PhysicalKeyboardKey.numpad9]!,
    158: _byPhysicalKey[PhysicalKeyboardKey.numpadDecimal]!,
    154: _byPhysicalKey[PhysicalKeyboardKey.numpadDivide]!,
    155: _byPhysicalKey[PhysicalKeyboardKey.numpadMultiply]!,
    156: _byPhysicalKey[PhysicalKeyboardKey.numpadSubtract]!,
    157: _byPhysicalKey[PhysicalKeyboardKey.numpadAdd]!,
    160: _byPhysicalKey[PhysicalKeyboardKey.numpadEnter]!,
  };
}
