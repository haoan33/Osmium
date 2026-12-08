import 'dart:ffi';
import 'dart:io';

import 'package:ffi/ffi.dart';

final class OsmiumMobileClientConfigStruct extends Struct {
  @Int32()
  external int desiredWidth;
  @Int32()
  external int desiredHeight;
  @Int32()
  external int desiredFps;
  @Int32()
  external int desiredBitrateKbps;
  @Int32()
  external int codecPreference;
  @Int32()
  external int enableHdr;
  @Int32()
  external int enableYuv444;
  @Int32()
  external int enableAudio;
  @Int32()
  external int mouseMode;
  @Int32()
  external int fixedBitrate;
}

final class OsmiumMobileStatsStruct extends Struct {
  @Uint32()
  external int fps;
  @Uint32()
  external int rttMs;
  @Uint32()
  external int bitrateKbps;
  @Uint32()
  external int packetLossPercentX100;
  @Uint32()
  external int decodeTimeUs;
  @Uint32()
  external int videoWidth;
  @Uint32()
  external int videoHeight;
  @Uint32()
  external int codecId;
  @Uint32()
  external int colorFlags;
  @Int32()
  external int transportRoute;
  @Uint32()
  external int receivedFrames;
  @Uint32()
  external int droppedFrames;
  @Int32()
  external int firstFrameRendered;
  @Int32()
  external int sessionActive;
}

final class OsmiumMobileGamepadStateStruct extends Struct {
  @Uint8()
  external int controllerIndex;
  @Uint8()
  external int connected;
  @Uint16()
  external int buttonsMask;
  @Uint8()
  external int leftTrigger;
  @Uint8()
  external int rightTrigger;
  @Int16()
  external int leftThumbX;
  @Int16()
  external int leftThumbY;
  @Int16()
  external int rightThumbX;
  @Int16()
  external int rightThumbY;
}

final class OsmiumMobileEventStruct extends Struct {
  @Int32()
  external int type;
  @Int32()
  external int flags;
  @Int32()
  external int payloadLen;
}

class NativeBindings {
  NativeBindings._(this._lib) {
    generateKeyPair = _lib
        .lookupFunction<
          Int32 Function(
            Pointer<Uint8>,
            Pointer<Int32>,
            Pointer<Pointer<Void>>,
          ),
          int Function(Pointer<Uint8>, Pointer<Int32>, Pointer<Pointer<Void>>)
        >('OsmiumMobile_GenerateKeyPair');

    deriveSessionMaterial = _lib
        .lookupFunction<
          Int32 Function(
            Pointer<Void>,
            Pointer<Uint8>,
            Int32,
            Pointer<Uint8>,
            Pointer<Uint8>,
            Int32,
            Pointer<Utf8>,
            Pointer<Uint8>,
            Pointer<Uint8>,
          ),
          int Function(
            Pointer<Void>,
            Pointer<Uint8>,
            int,
            Pointer<Uint8>,
            Pointer<Uint8>,
            int,
            Pointer<Utf8>,
            Pointer<Uint8>,
            Pointer<Uint8>,
          )
        >('OsmiumMobile_DeriveSessionMaterial');

    destroyKeyPair = _lib
        .lookupFunction<
          Void Function(Pointer<Void>),
          void Function(Pointer<Void>)
        >('OsmiumMobile_DestroyKeyPair');

    deriveAudioKey = _lib
        .lookupFunction<
          Int32 Function(Pointer<Uint8>, Pointer<Uint8>),
          int Function(Pointer<Uint8>, Pointer<Uint8>)
        >('OsmiumMobile_DeriveAudioKey');

    deriveChatKey = _lib
        .lookupFunction<
          Int32 Function(Pointer<Uint8>, Pointer<Uint8>),
          int Function(Pointer<Uint8>, Pointer<Uint8>)
        >('OsmiumMobile_DeriveChatKey');

    createTransport = _lib
        .lookupFunction<
          Int32 Function(
            Pointer<Utf8>,
            Uint16,
            Pointer<Pointer<Void>>,
            Pointer<Utf8>,
            Int32,
          ),
          int Function(
            Pointer<Utf8>,
            int,
            Pointer<Pointer<Void>>,
            Pointer<Utf8>,
            int,
          )
        >('OsmiumMobile_CreateTransport');

    createLocalTransport = _lib
        .lookupFunction<
          Int32 Function(Pointer<Pointer<Void>>, Pointer<Utf8>, Int32),
          int Function(Pointer<Pointer<Void>>, Pointer<Utf8>, int)
        >('OsmiumMobile_CreateLocalTransport');

    setNatPunchConservative = _lib
        .lookupFunction<
          Void Function(Int32),
          void Function(int)
        >('OsmiumMobile_SetNatPunchConservative');

    configureTransportP2pUpgrade = _lib
        .lookupFunction<
          Void Function(Pointer<Void>, Int32, Pointer<Utf8>, Uint16, Int32, Int32),
          void Function(Pointer<Void>, int, Pointer<Utf8>, int, int, int)
        >('OsmiumMobile_ConfigureTransportP2pUpgrade');

    getTransportRoute = _lib
        .lookupFunction<
          Int32 Function(Pointer<Void>),
          int Function(Pointer<Void>)
        >('OsmiumMobile_GetTransportRoute');

    refreshTransportCandidates = _lib
        .lookupFunction<
          Int32 Function(Pointer<Void>, Pointer<Utf8>, Uint16, Pointer<Utf8>, Int32),
          int Function(Pointer<Void>, Pointer<Utf8>, int, Pointer<Utf8>, int)
        >('OsmiumMobile_RefreshTransportCandidates');

    addTransportPeerCandidates = _lib
        .lookupFunction<
          Void Function(Pointer<Void>, Pointer<Utf8>),
          void Function(Pointer<Void>, Pointer<Utf8>)
        >('OsmiumMobile_AddTransportPeerCandidates');

    connectPeerP2P = _lib
        .lookupFunction<
          Int32 Function(
            Pointer<Void>,
            Pointer<Uint8>,
            Pointer<Utf8>,
            Int32,
            Pointer<Int32>,
            Pointer<Utf8>,
            Int32,
          ),
          int Function(
            Pointer<Void>,
            Pointer<Uint8>,
            Pointer<Utf8>,
            int,
            Pointer<Int32>,
            Pointer<Utf8>,
            int,
          )
        >('OsmiumMobile_ConnectPeerP2P');

    setTransportPunchHint = _lib
        .lookupFunction<
          Void Function(Pointer<Void>, Int32, Int32),
          void Function(Pointer<Void>, int, int)
        >('OsmiumMobile_SetTransportPunchHint');

    setTransportRoutePreference = _lib
        .lookupFunction<
          Void Function(Pointer<Void>, Int32, Int32, Int32, Int32),
          void Function(Pointer<Void>, int, int, int, int)
        >('OsmiumMobile_SetTransportRoutePreference');

    enableRelay = _lib
        .lookupFunction<
          Int32 Function(Pointer<Void>, Pointer<Uint8>, Pointer<Utf8>),
          int Function(Pointer<Void>, Pointer<Uint8>, Pointer<Utf8>)
        >('OsmiumMobile_EnableRelay');

    pushRelayBatch = _lib
        .lookupFunction<
          Int32 Function(Pointer<Void>, Pointer<Uint8>, Int32),
          int Function(Pointer<Void>, Pointer<Uint8>, int)
        >('OsmiumMobile_PushRelayBatch');

    pollRelayOutgoing = _lib
        .lookupFunction<
          Int32 Function(Pointer<Void>, Pointer<Uint8>, Int32, Pointer<Int32>),
          int Function(Pointer<Void>, Pointer<Uint8>, int, Pointer<Int32>)
        >('OsmiumMobile_PollRelayOutgoing');

    setTransportKey = _lib
        .lookupFunction<
          Int32 Function(Pointer<Void>, Pointer<Uint8>),
          int Function(Pointer<Void>, Pointer<Uint8>)
        >('OsmiumMobile_SetTransportKey');

    setTransportEncryption = _lib
        .lookupFunction<
          Int32 Function(Pointer<Void>, Int32),
          int Function(Pointer<Void>, int)
        >('OsmiumMobile_SetTransportEncryption');

    setTransportKcpEnabled = _lib
        .lookupFunction<
          Int32 Function(Pointer<Void>, Int32),
          int Function(Pointer<Void>, int)
        >('OsmiumMobile_SetTransportKcpEnabled');

    setTransportHostRole = _lib
        .lookupFunction<
          Void Function(Pointer<Void>),
          void Function(Pointer<Void>)
        >('OsmiumMobile_SetTransportHostRole');

    closeTransport = _lib
        .lookupFunction<
          Void Function(Pointer<Void>),
          void Function(Pointer<Void>)
        >('OsmiumMobile_CloseTransport');

    transportGetKcpWaitSnd = _lib
        .lookupFunction<
          Int32 Function(Pointer<Void>),
          int Function(Pointer<Void>)
        >('OsmiumMobile_TransportGetKcpWaitSnd');

    transportSendPacket = _lib
        .lookupFunction<
          Int32 Function(Pointer<Void>, Uint8, Pointer<Uint8>, Int32),
          int Function(Pointer<Void>, int, Pointer<Uint8>, int)
        >('OsmiumMobile_TransportSendPacket');

    transportReceivePacket = _lib
        .lookupFunction<
          Int32 Function(
            Pointer<Void>,
            Pointer<Uint8>,
            Pointer<Uint8>,
            Int32,
            Int32,
            Pointer<Int32>,
          ),
          int Function(
            Pointer<Void>,
            Pointer<Uint8>,
            Pointer<Uint8>,
            int,
            int,
            Pointer<Int32>,
          )
        >('OsmiumMobile_TransportReceivePacket');

    authenticateClient = _lib
        .lookupFunction<
          Int32 Function(
            Pointer<Void>,
            Pointer<Uint8>,
            Pointer<OsmiumMobileClientConfigStruct>,
            Int32,
            Pointer<Utf8>,
            Int32,
          ),
          int Function(
            Pointer<Void>,
            Pointer<Uint8>,
            Pointer<OsmiumMobileClientConfigStruct>,
            int,
            Pointer<Utf8>,
            int,
          )
        >('OsmiumMobile_AuthenticateClient');

    destroyTransport = _lib
        .lookupFunction<
          Void Function(Pointer<Void>),
          void Function(Pointer<Void>)
        >('OsmiumMobile_DestroyTransport');

    startSession = _lib
        .lookupFunction<
          Int32 Function(
            Pointer<Void>,
            Int64,
            Pointer<OsmiumMobileClientConfigStruct>,
            Pointer<Pointer<Void>>,
          ),
          int Function(
            Pointer<Void>,
            int,
            Pointer<OsmiumMobileClientConfigStruct>,
            Pointer<Pointer<Void>>,
          )
        >('OsmiumMobile_StartSession');

    stopSession = _lib
        .lookupFunction<
          Void Function(Pointer<Void>),
          void Function(Pointer<Void>)
        >('OsmiumMobile_StopSession');

    attachAudioTransport = _lib
        .lookupFunction<
          Int32 Function(Pointer<Void>, Pointer<Void>),
          int Function(Pointer<Void>, Pointer<Void>)
        >('OsmiumMobile_AttachAudioTransport');

    updateSurface = _lib
        .lookupFunction<
          Void Function(Pointer<Void>, Int64),
          void Function(Pointer<Void>, int)
        >('OsmiumMobile_UpdateSurface');

    getStats = _lib
        .lookupFunction<
          Int32 Function(Pointer<Void>, Pointer<OsmiumMobileStatsStruct>),
          int Function(Pointer<Void>, Pointer<OsmiumMobileStatsStruct>)
        >('OsmiumMobile_GetStats');

    pollEvent = _lib
        .lookupFunction<
          Int32 Function(
            Pointer<Void>,
            Pointer<OsmiumMobileEventStruct>,
            Pointer<Uint8>,
            Int32,
          ),
          int Function(
            Pointer<Void>,
            Pointer<OsmiumMobileEventStruct>,
            Pointer<Uint8>,
            int,
          )
        >('OsmiumMobile_PollEvent');

    sendMouseMove = _lib
        .lookupFunction<
          Void Function(Pointer<Void>, Int32, Float, Float),
          void Function(Pointer<Void>, int, double, double)
        >('OsmiumMobile_SendMouseMove');

    sendMouseButton = _lib
        .lookupFunction<
          Void Function(Pointer<Void>, Uint8, Int32),
          void Function(Pointer<Void>, int, int)
        >('OsmiumMobile_SendMouseButton');

    sendMouseWheel = _lib
        .lookupFunction<
          Void Function(Pointer<Void>, Int16, Int16),
          void Function(Pointer<Void>, int, int)
        >('OsmiumMobile_SendMouseWheel');

    sendKey = _lib
        .lookupFunction<
          Void Function(Pointer<Void>, Uint16, Uint16, Int32, Int32),
          void Function(Pointer<Void>, int, int, int, int)
        >('OsmiumMobile_SendKey');

    try {
      releaseHeldInput = _lib
          .lookupFunction<
            Void Function(Pointer<Void>, Int32),
            void Function(Pointer<Void>, int)
          >('OsmiumMobile_ReleaseHeldInput');
    } catch (_) {
      releaseHeldInput = (_, _) {};
    }

    sendUnicodeText = _lib
        .lookupFunction<
          Void Function(Pointer<Void>, Pointer<Utf8>, Int32),
          void Function(Pointer<Void>, Pointer<Utf8>, int)
        >('OsmiumMobile_SendUnicodeText');

    sendGamepad = _lib
        .lookupFunction<
          Void Function(Pointer<Void>, Pointer<OsmiumMobileGamepadStateStruct>),
          void Function(Pointer<Void>, Pointer<OsmiumMobileGamepadStateStruct>)
        >('OsmiumMobile_SendGamepad');

    sendTouch = _lib
        .lookupFunction<
          Void Function(Pointer<Void>, Uint16, Pointer<Uint8>, Int32),
          void Function(Pointer<Void>, int, Pointer<Uint8>, int)
        >('OsmiumMobile_SendTouch');

    switchDisplay = _lib
        .lookupFunction<
          Void Function(Pointer<Void>, Int32),
          void Function(Pointer<Void>, int)
        >('OsmiumMobile_SwitchDisplay');

    updateVideoParams = _lib
        .lookupFunction<
          Void Function(
            Pointer<Void>,
            Int32,
            Int32,
            Int32,
            Int32,
            Int32,
            Int32,
          ),
          void Function(Pointer<Void>, int, int, int, int, int, int)
        >('OsmiumMobile_UpdateVideoParams');

    try {
      updateVideoParamsEx = _lib
          .lookupFunction<
            Void Function(
              Pointer<Void>,
              Int32,
              Int32,
              Int32,
              Int32,
              Int32,
              Int32,
              Int32,
              Int32,
            ),
            void Function(Pointer<Void>, int, int, int, int, int, int, int, int)
          >('OsmiumMobile_UpdateVideoParamsEx');
    } catch (_) {
      updateVideoParamsEx = (s, w, h, fps, br, hdr, yuv444, _, _) =>
          updateVideoParams(s, w, h, fps, br, hdr, yuv444);
    }

    try {
      setDisplayMode = _lib
          .lookupFunction<
            Void Function(Pointer<Void>, Int32, Int32, Int32, Int32),
            void Function(Pointer<Void>, int, int, int, int)
          >('OsmiumMobile_SetDisplayMode');
    } catch (_) {
      setDisplayMode = (_, _, _, _, _) {};
    }

    setMouseMode = _lib
        .lookupFunction<
          Void Function(Pointer<Void>, Int32, Int32),
          void Function(Pointer<Void>, int, int)
        >('OsmiumMobile_SetMouseMode');

    setAudioMute = _lib
        .lookupFunction<
          Void Function(Pointer<Void>, Int32),
          void Function(Pointer<Void>, int)
        >('OsmiumMobile_SetAudioMute');

    setVirtualAudio = _lib
        .lookupFunction<
          Void Function(Pointer<Void>, Int32, Int32),
          void Function(Pointer<Void>, int, int)
        >('OsmiumMobile_SetVirtualAudio');

    setMicCaptureEnabled = _lib
        .lookupFunction<
          Void Function(Pointer<Void>, Int32),
          void Function(Pointer<Void>, int)
        >('OsmiumMobile_SetMicCaptureEnabled');

    setTextFocusTracking = _lib
        .lookupFunction<
          Void Function(Pointer<Void>, Int32),
          void Function(Pointer<Void>, int)
        >('OsmiumMobile_SetTextFocusTracking');

    sendSystemAction = _lib
        .lookupFunction<
          Void Function(Pointer<Void>, Int32),
          void Function(Pointer<Void>, int)
        >('OsmiumMobile_SendSystemAction');

    requestIdr = _lib
        .lookupFunction<
          Void Function(Pointer<Void>),
          void Function(Pointer<Void>)
        >('OsmiumMobile_RequestIdr');

    sendAuxData = _lib
        .lookupFunction<
          Int32 Function(Pointer<Void>, Pointer<Uint8>, Int32),
          int Function(Pointer<Void>, Pointer<Uint8>, int)
        >('OsmiumMobile_SendAuxData');
  }

  final DynamicLibrary _lib;

  static NativeBindings? _instance;

  static NativeBindings? tryLoad() {
    if (_instance != null) return _instance;
    if (!Platform.isAndroid && !Platform.isIOS) return null;
    try {
      final lib = Platform.isIOS
          ? DynamicLibrary.process()
          : DynamicLibrary.open('libosmium_mobile_engine.so');
      _instance = NativeBindings._(lib);
      return _instance;
    } catch (_) {
      return null;
    }
  }

  late final bool supportsAv1 =
      !Platform.isIOS ||
      _lib.lookupFunction<Int32 Function(Int32), int Function(int)>(
            'OsmiumMac_IsHardwareDecodeSupported',
          )(3) !=
          0;

  late final int Function(
    Pointer<Uint8>,
    Pointer<Int32>,
    Pointer<Pointer<Void>>,
  )
  generateKeyPair;
  late final int Function(
    Pointer<Void>,
    Pointer<Uint8>,
    int,
    Pointer<Uint8>,
    Pointer<Uint8>,
    int,
    Pointer<Utf8>,
    Pointer<Uint8>,
    Pointer<Uint8>,
  )
  deriveSessionMaterial;
  late final void Function(Pointer<Void>) destroyKeyPair;
  late final int Function(Pointer<Uint8>, Pointer<Uint8>) deriveAudioKey;
  late final int Function(Pointer<Uint8>, Pointer<Uint8>) deriveChatKey;

  late final int Function(
    Pointer<Utf8>,
    int,
    Pointer<Pointer<Void>>,
    Pointer<Utf8>,
    int,
  )
  createTransport;
  late final int Function(
    Pointer<Void>,
    Pointer<Uint8>,
    Pointer<Utf8>,
    int,
    Pointer<Int32>,
    Pointer<Utf8>,
    int,
  )
  connectPeerP2P;
  late final void Function(Pointer<Void>, int, int) setTransportPunchHint;
  late final void Function(Pointer<Void>, int, int, int, int)
  setTransportRoutePreference;
  late final int Function(Pointer<Void>, Pointer<Uint8>, Pointer<Utf8>)
  enableRelay;
  late final int Function(Pointer<Void>, Pointer<Uint8>, int) pushRelayBatch;
  late final int Function(Pointer<Void>, Pointer<Uint8>, int, Pointer<Int32>)
  pollRelayOutgoing;
  late final int Function(Pointer<Void>, Pointer<Uint8>) setTransportKey;
  late final int Function(Pointer<Void>, int) setTransportEncryption;
  late final int Function(Pointer<Void>, int) setTransportKcpEnabled;
  late final void Function(Pointer<Void>) setTransportHostRole;
  late final void Function(Pointer<Void>) closeTransport;
  late final int Function(Pointer<Void>) transportGetKcpWaitSnd;
  late final int Function(Pointer<Void>, int, Pointer<Uint8>, int)
  transportSendPacket;
  late final int Function(
    Pointer<Void>,
    Pointer<Uint8>,
    Pointer<Uint8>,
    int,
    int,
    Pointer<Int32>,
  )
  transportReceivePacket;
  late final int Function(Pointer<Pointer<Void>>, Pointer<Utf8>, int)
  createLocalTransport;
  late final void Function(int) setNatPunchConservative;
  late final void Function(Pointer<Void>, int, Pointer<Utf8>, int, int, int)
  configureTransportP2pUpgrade;
  late final int Function(Pointer<Void>) getTransportRoute;
  late final int Function(
    Pointer<Void>,
    Pointer<Utf8>,
    int,
    Pointer<Utf8>,
    int,
  )
  refreshTransportCandidates;
  late final void Function(Pointer<Void>, Pointer<Utf8>)
  addTransportPeerCandidates;
  late final int Function(
    Pointer<Void>,
    Pointer<Uint8>,
    Pointer<OsmiumMobileClientConfigStruct>,
    int,
    Pointer<Utf8>,
    int,
  )
  authenticateClient;
  late final void Function(Pointer<Void>) destroyTransport;

  late final int Function(
    Pointer<Void>,
    int,
    Pointer<OsmiumMobileClientConfigStruct>,
    Pointer<Pointer<Void>>,
  )
  startSession;
  late final void Function(Pointer<Void>) stopSession;
  late final int Function(Pointer<Void>, Pointer<Void>) attachAudioTransport;
  late final void Function(Pointer<Void>, int) updateSurface;
  late final int Function(Pointer<Void>, Pointer<OsmiumMobileStatsStruct>)
  getStats;
  late final int Function(
    Pointer<Void>,
    Pointer<OsmiumMobileEventStruct>,
    Pointer<Uint8>,
    int,
  )
  pollEvent;

  late final void Function(Pointer<Void>, int, double, double) sendMouseMove;
  late final void Function(Pointer<Void>, int, int) sendMouseButton;
  late final void Function(Pointer<Void>, int, int) sendMouseWheel;
  late final void Function(Pointer<Void>, int, int, int, int) sendKey;
  late final void Function(Pointer<Void>, int) releaseHeldInput;
  late final void Function(Pointer<Void>, Pointer<Utf8>, int) sendUnicodeText;
  late final void Function(
    Pointer<Void>,
    Pointer<OsmiumMobileGamepadStateStruct>,
  )
  sendGamepad;
  late final void Function(Pointer<Void>, int, Pointer<Uint8>, int) sendTouch;
  late final void Function(Pointer<Void>, int) switchDisplay;
  late final void Function(Pointer<Void>, int, int, int, int, int, int)
  updateVideoParams;
  late final void Function(Pointer<Void>, int, int, int, int, int, int, int, int)
  updateVideoParamsEx;
  late final void Function(Pointer<Void>, int, int, int, int) setDisplayMode;
  late final void Function(Pointer<Void>, int, int) setMouseMode;
  late final void Function(Pointer<Void>, int) setAudioMute;
  late final void Function(Pointer<Void>, int, int) setVirtualAudio;
  late final void Function(Pointer<Void>, int) setMicCaptureEnabled;
  late final void Function(Pointer<Void>, int) setTextFocusTracking;
  late final void Function(Pointer<Void>, int) sendSystemAction;
  late final void Function(Pointer<Void>) requestIdr;
  late final int Function(Pointer<Void>, Pointer<Uint8>, int) sendAuxData;
}
