#pragma once

#include <stddef.h>
#include <stdint.h>

namespace osmium::proto
{
    constexpr uint8_t kMagic[4] = {'O', 'S', 'M', '1'};
    constexpr uint8_t kVersion = 2;

    enum class WireMsgType : uint8_t
    {
        StunReq = 0x01,
        StunResp = 0x02,
        Punch = 0x06,
        PunchAck = 0x07,
        EncryptedData = 0x10,
        PlainData = 0x11
    };

    enum class PeerRole : uint8_t
    {
        Client = 1,
        Host = 2
    };

    enum class AppPacketType : uint8_t
    {
        AuthRequest = 0x10,
        AuthResponse = 0x11,
        Ping = 0x12,
        Pong = 0x13,
        Disconnect = 0x14,

        VideoChunk = 0x20,
        VideoIdrRequest = 0x21,
        AudioFrame = 0x22,
        ClientMicAudioFrame = 0x23,
        AudioPing = 0x24,
        AudioPong = 0x25,
        AudioControl = 0x26,
        VideoKeyChunkNack = 0x27,
        VideoFecChunk = 0x28,

        InputKey = 0x30,
        InputMouseMove = 0x31,
        InputMouseButton = 0x32,
        InputMouseWheel = 0x33,
        InputUnicodeText = 0x34,
        InputGamepad = 0x35,
        ControlFeedback = 0x36,
        InputTouch = 0x37,

        ControlSwitchDisplay = 0x38,
        ControlVideoParams = 0x39,
        ControlMouseMode = 0x3A,
        ControlTextFocus = 0x3B,
        ControlVirtualAudio = 0x3C,
        ControlSystemAction = 0x3D,
        HostTextFocus = 0x3E,
        HostStatusJson = 0x3F,
        AuxData = 0x40,
        InputStateSync = 0x41,
        HostCursorShape = 0x42,
        HostGamepadRumble = 0x43,
        ChatData = 0x44,
        ControlDisplayMode = 0x45,
        KcpSegment = 0x50,
        P2pUpgradeControl = 0x51,
        P2pPathProbe = 0x52
    };

    enum class VideoCodecId : uint8_t
    {
        H264 = 1,
        HEVC = 2,
        AV1 = 3
    };

    constexpr uint8_t kVideoFlagHdr = 0x01;
    constexpr uint8_t kVideoFlagYuv444 = 0x02;
    constexpr uint8_t kAppFlagHasActionSeq = 0x01;
    constexpr uint8_t kVideoParamsFlagMatchClientResolution = 0x02;
    constexpr uint8_t kVideoParamsFlagFixedBitrate = 0x04;
    constexpr uint16_t kAuthReservedFlagFixedBitrate = 0x0001;


    constexpr uint8_t kPingFlagHasTelemetry = 0x80;


    constexpr uint8_t kPeerCapVideoFec = 0x80;
    constexpr uint8_t kPeerCapInputStateSync = 0x40;
    constexpr uint8_t kPeerCapP2pUpgrade = 0x20;
    constexpr uint8_t kPeerCapGamepadRumble = 0x10;
    constexpr uint8_t kPeerCapAdaptiveRoute = 0x08;
    constexpr uint8_t kPeerCapDirectRecovery = 0x04;
    constexpr uint8_t kLocalPeerCaps = kPeerCapVideoFec | kPeerCapInputStateSync | kPeerCapP2pUpgrade |
        kPeerCapAdaptiveRoute;

    enum class P2pUpgradeOp : uint8_t
    {
        Offer = 1,
        Answer = 2,
        Decline = 3,
        RelayKeepalive = 4,
        ReturnToRelay = 5,
        ProbeReady = 6
    };

    constexpr uint8_t kAudioFlagStreamStart = 0x01;
    constexpr uint8_t kAudioFlagSilenceEnd = 0x02;
    constexpr uint8_t kAudioFlagHasPrevRedundant = 0x04;

    constexpr uint8_t kAudioCodecFlagOpusAudioMode = 0x01;

    constexpr uint8_t kAudioPingFlagHasTelemetry = 0x01;

    enum class MouseModeId : int32_t
    {
        HostMouse = 0,
        VirtualMouse = 1,
        SmartMode = 2
    };

    enum class SystemActionId : int32_t
    {
        SendCtrlAltDel = 1,
        OpenTaskManager = 2,
        InstallVirtualDrivers = 4,
        UninstallVirtualDrivers = 5,
        EnablePrivacyScreen = 6,
        DisablePrivacyScreen = 7,
        EnableHostMute = 8,
        DisableHostMute = 9
    };

#pragma pack(push, 1)

    struct EncryptedFrameHeader
    {
        uint8_t magic[4];
        uint8_t version;
        uint8_t msgType;
        uint16_t flags;
        uint32_t sequence;
        uint8_t nonce[12];
        uint8_t tag[16];
    };

    struct AppPacketHeader
    {
        uint8_t type;
        uint8_t flags;
        uint16_t reserved;
    };

    struct AuthRequestPayload
    {
        AppPacketHeader hdr;
        uint8_t authTag[32];
        int32_t desiredWidth;
        int32_t desiredHeight;
        int32_t desiredFps;
        int32_t desiredBitrateKbps;
        int32_t codecPreference;
        int32_t enableHdr;
    };

    struct AuthResponsePayload
    {
        AppPacketHeader hdr;
        int32_t accepted;
        int32_t errorCode;
        char message[96];
    };

    struct PingPongPayload
    {
        AppPacketHeader hdr;
        uint64_t timestampUs;
        uint64_t hostTimeUs;
    };

    struct VideoChunkHeader
    {
        AppPacketHeader hdr;
        uint32_t frameId;
        uint16_t chunkIndex;
        uint16_t totalChunks;
        uint8_t codecId;
        uint8_t isKeyFrame;
        uint16_t width;
        uint16_t height;
        uint8_t colorFlags;
        uint8_t reserved3;
        uint64_t captureTimeUs;
    };

    constexpr uint16_t kMaxNackChunksPerPacket = 64;

    struct VideoKeyChunkNackPayload
    {
        AppPacketHeader hdr;
        uint32_t frameId;
        uint16_t totalChunks;
        uint16_t missingCount;
        uint16_t missingIndices[kMaxNackChunksPerPacket];
    };

    constexpr size_t kVideoKeyChunkNackHeaderSize = sizeof(AppPacketHeader) + 8;


    struct VideoFecHeader
    {
        AppPacketHeader hdr;
        uint32_t frameId;
        uint16_t totalChunks;
        uint16_t blockStart;
        uint8_t blockDataCount;
        uint8_t blockParityCount;
        uint8_t parityIndex;
        uint8_t codecId;
        uint8_t isKeyFrame;
        uint8_t colorFlags;
        uint16_t width;
        uint16_t height;
        uint16_t shardBytes;
        uint32_t frameBytes;
        uint64_t captureTimeUs;
    };

    struct AudioFrameHeader
    {
        AppPacketHeader hdr;
        uint32_t sequence;
        uint64_t captureTimeUs;
        uint16_t sampleRate;
        uint8_t channels;
        uint8_t codecFlags;
        uint16_t sampleCount;
        uint16_t payloadBytes;
        uint16_t redundantBytes;
        uint16_t reserved2;
    };

    struct AudioPingPongPayload
    {
        AppPacketHeader hdr;
        uint64_t clientTimeUs;
        uint64_t hostTimeUs;
        uint16_t audioLossPermille;
        uint16_t playoutBufferMs;
    };

    struct AudioControlPayload
    {
        AppPacketHeader hdr;
        uint8_t muted;
        uint8_t qualityPreset;
        uint16_t targetBitrateKbps;
    };

    struct InputKeyPayload
    {
        AppPacketHeader hdr;
        uint16_t vkCode;
        uint16_t scanCode;
        uint8_t isDown;
        uint8_t isExtended;
        uint16_t reserved2;
    };

    struct InputMouseMovePayload
    {
        AppPacketHeader hdr;
        uint8_t isAbsolute;
        uint8_t reserved2[3];
        float xOrDeltaX;
        float yOrDeltaY;
    };

    struct InputMouseButtonPayload
    {
        AppPacketHeader hdr;
        uint8_t button;
        uint8_t isDown;
        uint16_t reserved2;
    };

    struct InputMouseWheelPayload
    {
        AppPacketHeader hdr;
        int16_t deltaX;
        int16_t deltaY;
    };


    struct InputStateSyncPayload
    {
        AppPacketHeader hdr;
        uint16_t lastActionSeq;
        uint8_t mouseButtons;
        uint8_t reserved2;
        uint8_t heldKeys[32];
    };


    struct P2pUpgradeHeader
    {
        AppPacketHeader hdr;
        uint8_t op;
        uint8_t flags;
        uint16_t roundId;
        uint8_t probeToken[16];
        uint16_t jsonLen;
    };

    struct P2pPathProbePayload
    {
        AppPacketHeader hdr;
        uint16_t sample;
        uint8_t ready;
        uint8_t padding[1093];
    };

    struct InputGamepadPayload
    {
        AppPacketHeader hdr;
        uint8_t controllerIndex;
        uint8_t connected;
        uint16_t buttonsMask;
        uint8_t leftTrigger;
        uint8_t rightTrigger;
        int16_t leftThumbX;
        int16_t leftThumbY;
        int16_t rightThumbX;
        int16_t rightThumbY;
    };

    enum class TouchPhase : uint8_t
    {
        Down = 1,
        Move = 2,
        Up = 3,
        Cancel = 4
    };

    constexpr uint8_t kMaxTouchContacts = 10;

    struct InputTouchContact
    {
        uint8_t id;
        uint8_t phase;
        uint16_t reserved;
        float x;
        float y;
    };

    struct InputTouchPayload
    {
        AppPacketHeader hdr;
        uint8_t count;
        uint8_t reserved2;
        uint16_t seq;
        InputTouchContact contacts[kMaxTouchContacts];
    };

    constexpr size_t kInputTouchHeaderSize = sizeof(AppPacketHeader) + 4;

    struct ControlSwitchDisplayPayload
    {
        AppPacketHeader hdr;
        int32_t displayIndex;
    };

    struct ControlVideoParamsPayload
    {
        AppPacketHeader hdr;
        int32_t targetWidth;
        int32_t targetHeight;
        int32_t fps;
        int32_t bitrateKbps;
        int32_t enableHdr;
        int32_t enableYuv444;
    };

    enum class DisplayResolutionMode : int32_t
    {
        FollowHost = 0,
        FollowClient = 1,
        Custom = 2
    };

    struct ControlDisplayModePayload
    {
        AppPacketHeader hdr;
        int32_t mode;
        int32_t width;
        int32_t height;
        int32_t scalePercent;
    };

    struct ControlMouseModePayload
    {
        AppPacketHeader hdr;
        int32_t mouseMode;
        int32_t hideHostCursor;
        int32_t reserved2;
    };

    struct ControlVirtualAudioPayload
    {
        AppPacketHeader hdr;
        int32_t virtualSpeakerEnabled;
        int32_t virtualMicEnabled;
    };

    struct ControlSystemActionPayload
    {
        AppPacketHeader hdr;
        int32_t action;
    };

    struct ControlTextFocusPayload
    {
        AppPacketHeader hdr;
        int32_t enabled;
    };

    struct HostTextFocusPayload
    {
        AppPacketHeader hdr;
        uint8_t active;
        uint8_t hasRect;
        uint16_t serial;
        float x;
        float y;
        float w;
        float h;
    };

    constexpr uint16_t kCursorShapeHidden = 0;
    constexpr uint16_t kCursorShapeArrow = 32512;
    constexpr uint16_t kCursorShapePin = 32671;
    constexpr uint16_t kCursorShapePerson = 32672;
    constexpr uint16_t kCursorShapeReverseArrow = 32700;

    struct HostCursorShapePayload
    {
        AppPacketHeader hdr;
        uint16_t shapeId;
        uint16_t reserved2;
    };

    struct HostGamepadRumblePayload
    {
        AppPacketHeader hdr;
        uint32_t sequence;
        uint8_t controllerIndex;
        uint8_t leftMotor;
        uint8_t rightMotor;
    };

#pragma pack(pop)

    constexpr size_t kMaxVideoChunkPayload = 1240;
    constexpr size_t kMaxLanVideoChunkPayload = 1380;
    constexpr size_t kMaxLanDefaultVideoChunkPayload = 1240;
    constexpr size_t kMaxWanVideoChunkPayload = 1072;
    constexpr size_t kMaxWanCongestedVideoChunkPayload = 912;
    constexpr size_t kMaxRelayVideoChunkPayload = 16384;
    static_assert(kMaxWanVideoChunkPayload + sizeof(EncryptedFrameHeader) + sizeof(VideoChunkHeader) + 48 <= 1200,
                  "WAN video datagrams must fit the 1200-byte QUIC/cellular safe MTU");
    static_assert(kMaxWanVideoChunkPayload + sizeof(EncryptedFrameHeader) + sizeof(VideoFecHeader) + 48 <= 1200,
                  "WAN FEC parity datagrams must fit the 1200-byte QUIC/cellular safe MTU");
    static_assert(kMaxWanCongestedVideoChunkPayload < kMaxWanVideoChunkPayload,
                  "Congested WAN chunk size must step down below default WAN chunk size");
    static_assert(kMaxLanVideoChunkPayload + sizeof(EncryptedFrameHeader) + sizeof(VideoFecHeader) + 28 <= 1500,
                  "LAN FEC parity datagrams must fit a 1500-byte IPv4 MTU");
    constexpr size_t kMaxAuxDataPayload = 1240;

    constexpr uint32_t kKcpConvControl = 1;
    constexpr uint32_t kKcpConvAux = 2;
    constexpr uint32_t kKcpMtu = 1180;

    inline uint32_t SelectKcpChannel(AppPacketType type, const void* payload, size_t len)
    {
        switch (type)
        {
        case AppPacketType::InputKey:
        case AppPacketType::InputMouseButton:
        case AppPacketType::InputMouseWheel:
        case AppPacketType::InputUnicodeText:
        case AppPacketType::ControlSwitchDisplay:
        case AppPacketType::ControlVideoParams:
        case AppPacketType::ControlDisplayMode:
        case AppPacketType::ControlMouseMode:
        case AppPacketType::ControlTextFocus:
        case AppPacketType::ControlVirtualAudio:
        case AppPacketType::ControlSystemAction:
        case AppPacketType::HostTextFocus:
        case AppPacketType::HostStatusJson:
        case AppPacketType::HostCursorShape:
        case AppPacketType::VideoIdrRequest:
        case AppPacketType::VideoKeyChunkNack:
            return kKcpConvControl;

        case AppPacketType::InputTouch:
            if (payload && len >= kInputTouchHeaderSize)
            {
                const auto* tp = reinterpret_cast<const InputTouchPayload*>(payload);
                if (tp->count == 0)
                {
                    return kKcpConvControl;
                }
                const size_t maxContacts =
                    (len - kInputTouchHeaderSize) / sizeof(InputTouchContact);
                const size_t n = tp->count < maxContacts ? tp->count : maxContacts;
                for (size_t i = 0; i < n; ++i)
                {
                    if (tp->contacts[i].phase != static_cast<uint8_t>(TouchPhase::Move))
                    {
                        return kKcpConvControl;
                    }
                }
            }
            return 0;

        case AppPacketType::AuxData:
        case AppPacketType::ChatData:
            return kKcpConvAux;

        default:
            return 0;
        }
    }

    inline bool IsDroppableStalePress(AppPacketType type, const void* payload, size_t len)
    {
        if (!payload) return false;
        if (type == AppPacketType::InputKey && len >= sizeof(InputKeyPayload))
        {
            return reinterpret_cast<const InputKeyPayload*>(payload)->isDown != 0;
        }
        if (type == AppPacketType::InputMouseButton && len >= sizeof(InputMouseButtonPayload))
        {
            return reinterpret_cast<const InputMouseButtonPayload*>(payload)->isDown != 0;
        }
        if (type == AppPacketType::InputMouseWheel)
        {
            return true;
        }
        return false;
    }
}
