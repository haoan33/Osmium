#pragma once

#include "MobileCrypto.h"
#include "OsmiumKcp.h"
#include "OsmiumNatPunch.h"
#include "OsmiumPortMapper.h"
#include "OsmiumProtocol.h"
#include "PacketReplayWindow.h"
#include "RelayPathPolicy.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <netinet/in.h>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <vector>

namespace osmium::mobile
{
    enum class TransportRoute : int32_t
    {
        Unknown = 0,
        LanIPv4 = 1,
        PublicIPv6 = 2,
        P2pIPv4 = 3,
        CloudRelay = 4
    };

    struct CandidateEndpoint
    {
        sockaddr_storage addr{};
        socklen_t addrLen = 0;
        std::string type;
        int tier = 3;
    };

    struct RelayOutgoingPacket
    {
        std::vector<uint8_t> data;
        bool isDroppable = false;
    };

    class MobileTransport
    {
    public:
        struct AndroidInterfaceNetworkInfo
        {
            std::string ifName;
            uint64_t netHandle = 0;
            bool isWifiOrWired = false;
            bool isCellular = false;
        };
        static void SetAndroidInterfaceNetworks(std::vector<AndroidInterfaceNetworkInfo> infos);

        MobileTransport();
        ~MobileTransport();

        MobileTransport(const MobileTransport&) = delete;
        MobileTransport& operator=(const MobileTransport&) = delete;

        bool InitializeAndProbeStun(
            const char* stunHost,
            uint16_t stunPort,
            std::string& outCandidatesJson,
            bool probeStun = true);

        bool RefreshCandidates(
            const char* stunHost,
            uint16_t stunPort,
            std::string& outCandidatesJson);

        void AddPeerCandidates(const char* candidatesJson);

        bool ConnectPeerP2P(
            const uint8_t sessionToken[16],
            const char* peerCandidatesJson,
            int32_t punchTimeoutMs,
            int32_t& outTransportRoute,
            std::string& outActiveEndpoint);

        bool EnableRelay(
            const uint8_t sessionToken[16],
            const char* label);

        void PushRelayBatch(const uint8_t* batch, size_t len);
        int32_t PollRelayOutgoing(uint8_t* outBuf, int32_t bufCap, int32_t* outIsDroppable);

        bool SetSessionKey(const uint8_t aesKey[32]);
        void SetEncryptionEnabled(bool enabled) { m_EncryptionEnabled.store(enabled, std::memory_order_release); }
        bool IsEncryptionEnabled() const { return m_EncryptionEnabled.load(std::memory_order_acquire); }
        void SetHostRole() { m_LocalRole = proto::PeerRole::Host; }
        void CancelHost() { m_HostCancelled.store(true); }
        bool IsHostCancelled() const { return m_HostCancelled.load(); }
        void SetKcpEnabled(bool enabled);
        bool IsKcpActive() const { return m_KcpActive.load(std::memory_order_acquire); }
        int32_t GetAuxKcpWaitSnd();
        void SetPeerCaps(uint8_t caps);
        void SetVideoReassemblyStalled(bool stalled)
        {
            m_VideoReassemblyStalled.store(stalled, std::memory_order_relaxed);
        }
        uint8_t GetPeerCaps() const { return m_PeerCaps.load(std::memory_order_acquire); }
        void ConfigureP2pUpgrade(
            bool enabled,
            const char* stunHost,
            uint16_t stunPort,
            int32_t initialDelayMs = 38000,
            int32_t intervalMs = 45000);

        bool SendEncrypted(proto::AppPacketType type, const void* appPayload, size_t len);
        // KCP messages have no individual wire sequence and report zero.
        int ReceiveEncrypted(std::vector<uint8_t>& outPlain, int timeoutMs, uint64_t* wireSequence = nullptr);

        int32_t AuthenticateClient(
            const uint8_t authTag[32],
            int32_t desiredWidth,
            int32_t desiredHeight,
            int32_t desiredFps,
            int32_t desiredBitrateKbps,
            int32_t codecPreference,
            int32_t enableHdr,
            int32_t fixedBitrate,
            int32_t timeoutMs,
            std::string& outError);

        void Close();
        bool IsConnected() const
        {
            return m_Connected.load(std::memory_order_acquire) && !m_Closed.load(std::memory_order_acquire);
        }

        int32_t GetRoute() const { return m_Route.load(std::memory_order_relaxed); }
        void SetPunchHint(int32_t punchDelayMs, bool samePublicNetwork)
        {
            m_PunchDelayMs.store(punchDelayMs > 0 ? (punchDelayMs > 300 ? 300 : punchDelayMs) : 0,
                                 std::memory_order_release);
            m_ServerSamePublicNet.store(samePublicNetwork, std::memory_order_release);
        }
        void SetRoutePreference(int32_t allowedMask, int32_t lanRank, int32_t v6Rank, int32_t v4Rank)
        {
            m_AllowedRouteMask.store(allowedMask > 0 ? allowedMask : 0x0E, std::memory_order_release);
            m_LanRank.store(lanRank > 0 ? lanRank : 99, std::memory_order_release);
            m_V6Rank.store(v6Rank > 0 ? v6Rank : 99, std::memory_order_release);
            m_V4Rank.store(v4Rank > 0 ? v4Rank : 99, std::memory_order_release);
        }
        void RecordRttMs(uint32_t rttMs)
        {
            m_RttMs.store(rttMs, std::memory_order_relaxed);
            m_RttSampleSeq.fetch_add(1, std::memory_order_release);
        }
        uint32_t GetRttMs() const { return m_RttMs.load(std::memory_order_relaxed); }
        uint64_t GetRttSampleSeq() const { return m_RttSampleSeq.load(std::memory_order_acquire); }
        uint32_t GetPacketLossPercentX100() const;
        uint32_t GetFastLossPercentX100() const;

        static uint64_t NowMillis();
        static uint64_t NowMicros();

    private:
        struct BoundV6Socket
        {
            int sock = -1;
            uint16_t port = 0;
            bool isWifiOrWired = false;
            bool isCellular = false;
        };

        proto::PeerRole RemoteRole() const
        {
            return m_LocalRole == proto::PeerRole::Host ? proto::PeerRole::Client : proto::PeerRole::Host;
        }
        bool ResolveIPv4(const char* host, uint16_t port, sockaddr_in& outAddr);
        void CloseExtraSockets(int keep = -1);
        void CloseExtraV6Sockets(int keep = -1);
        bool RawSendTo(int sock, const sockaddr_storage& target, socklen_t addrLen, const void* data, size_t len);
        // Path migration: after a silent spell the socket is disassociated so a Wi-Fi <-> cellular
        // switch picks a new source address, and the peer is re-adopted from its next packet.
        void OpenPathForMigrationIfSilent(int sock, uint64_t nowMs);
        void AdoptPeerAddress(int sock, const sockaddr_storage& from, socklen_t fromLen, bool allowChange);
        bool EncryptFrame(const uint8_t* plain, size_t plainLen, uint8_t* outWire, size_t& outWireLen);
        bool FramePlaintext(const uint8_t* plain, size_t plainLen, uint8_t* outWire, size_t& outWireLen);
        bool DecryptFrame(const uint8_t* wire, size_t wireLen, std::vector<uint8_t>& outPlain);
        bool UnframePlaintext(const uint8_t* wire, size_t wireLen, std::vector<uint8_t>& outPlain);
        bool RecordReceivedSequence(uint64_t seq);
        bool SendRawEncrypted(proto::AppPacketType type, const void* appPayload, size_t len, bool forceRelay = false);
        void SendKcpSegments(const std::vector<std::vector<uint8_t>>& segments);
        bool HandleIncomingKcpSegment(const uint8_t* segData, size_t segLen, std::vector<uint8_t>& outPlain);
        void StartKcp();
        void StopKcp();
        void KcpPumpLoop();
        void MaybeStartUpgradeLoop();
        void StopUpgradeLoop();
        void ClientUpgradeLoop();
        void HandleUpgradeControl(const uint8_t* data, size_t len);
        bool SendUpgradeControl(
            proto::P2pUpgradeOp op,
            uint16_t roundId,
            const uint8_t probeToken[16],
            const std::string& candidatesJson, bool standby = false);
        bool VerifyProbeDirectEncrypted(MobileTransport& probe);
        bool ConfirmProbeOnRelay(uint16_t round, const uint8_t token[16]);
        void TickDirectPath();
        void ReturnToRelay();
        int DetachWinningDirectSocket(
            sockaddr_storage& outPeer,
            socklen_t& outPeerLen,
            int32_t& outRoute,
            uint16_t& outLocalPort,
            portmap::PortMapResult& outPortMap);
        bool PromoteFromProbeTransport(MobileTransport& probe);

        static std::string BuildCandidatesJson(const std::vector<CandidateEndpoint>& list);
        static std::vector<CandidateEndpoint> ParseCandidatesJson(const char* jsonStr);
        static std::string SockAddrToString(const sockaddr_storage& ss);

        int m_Sock4 = -1;
        int m_Sock6 = -1;
        std::atomic<int> m_ActiveSock{-1};
        std::atomic<bool> m_UdpConnected{false};
        uint16_t m_LocalPort4 = 0;
        uint16_t m_LocalPort6 = 0;
        sockaddr_in m_StunKeepaliveAddr{};
        bool m_HasStunKeepaliveAddr = false;
        int32_t m_PunchAttemptCount = 0;
        natpunch::NatInfo m_LocalNat;
        bool m_HasPublicV6 = false;
        bool m_HasWifiOrWiredNet = false;
        std::vector<uint32_t> m_LocalLanIps;
        std::vector<uint32_t> m_LocalPublicIps;
        std::vector<int> m_ExtraSocks; // symmetric-NAT punch sockets, kept across attempts
        std::vector<BoundV6Socket> m_ExtraV6Socks; // per-IPv6 explicit source-bound punch sockets
        portmap::PortMapResult m_PortMap;          // active UPnP IGD / NAT-PMP UDP mapping
        std::unique_ptr<natpunch::PortSweep> m_PortSweep;
        uint32_t m_SweepHintIp = 0;
        uint16_t m_SweepHintPort1 = 0;
        uint16_t m_SweepHintPort2 = 0;
        std::mutex m_TrickleMutex;
        std::vector<CandidateEndpoint> m_PendingTrickleCandidates;
        std::atomic<bool> m_HasTrickleCandidates{false};
        sockaddr_storage m_PeerAddr{};
        socklen_t m_PeerAddrLen = 0;
        std::mutex m_PeerAddrMutex; // guards m_PeerAddr against migration while unconnected
        std::atomic<uint64_t> m_LastAuthRxMs{0};

        uint8_t m_SessionToken[16]{};
        uint8_t m_NoncePrefix[4]{};
        proto::PeerRole m_LocalRole = proto::PeerRole::Client;

        std::atomic<bool> m_Closed{false};
        std::atomic<bool> m_HostCancelled{false};
        std::atomic<bool> m_Connected{false};
        std::atomic<bool> m_RelayMode{false};
        std::atomic<uint64_t> m_DirectPromotedAt{0};
        uint64_t m_LastStandbyTxMs = 0;
        uint64_t m_LastStandbyRxMs = 0;
        relaypath::DirectHealth m_DirectHealth;
        bool m_QualityProbe = false;
        std::atomic<bool> m_VideoReassemblyStalled{false};
        std::atomic<bool> m_EncryptionEnabled{true};
        static int32_t RouteFromTier(int tier)
        {
            if (tier == 1) return 1;
            if (tier == 2) return 2;
            if (tier >= 3) return 3;
            return 0;
        }
        bool IsTierAllowed(int tier) const
        {
            const int32_t r = RouteFromTier(tier);
            return r > 0 && (m_AllowedRouteMask.load(std::memory_order_acquire) & (1 << r)) != 0;
        }
        int32_t RankForTier(int tier) const
        {
            if (!IsTierAllowed(tier)) return 999;
            if (tier == 1) return m_LanRank.load(std::memory_order_acquire);
            if (tier == 2) return m_V6Rank.load(std::memory_order_acquire);
            if (tier >= 3) return m_V4Rank.load(std::memory_order_acquire);
            return 999;
        }

        std::atomic<int32_t> m_Route{0};
        std::atomic<int32_t> m_AllowedRouteMask{0x0E};
        std::atomic<int32_t> m_LanRank{1};
        std::atomic<int32_t> m_V6Rank{2};
        std::atomic<int32_t> m_V4Rank{3};
        std::atomic<int32_t> m_PunchDelayMs{0};
        std::atomic<bool> m_ServerSamePublicNet{false};
        std::atomic<uint32_t> m_RttMs{0};
        std::atomic<uint64_t> m_RttSampleSeq{0};

        std::mutex m_SendMutex;
        std::mutex m_RecvCryptoMutex;
        Aes256GcmContext m_EncCtx;
        Aes256GcmContext m_DecCtx;
        uint8_t m_MasterKey[32]{};
        bool m_HasMasterKey = false;
        std::atomic<uint64_t> m_SendSequence{1};

        uint64_t m_FirstRecvSeq = 0;
        uint64_t m_MaxRecvSeq = 0;
        uint64_t m_RecvWindowMask = 0;
        PacketReplayWindow m_ReplayWindow;
        mutable std::mutex m_LossStatsMutex;
        relaypath::RollingLossWindow m_RollingLoss;
        std::atomic<uint64_t> m_RecvPacketCount{0};
        std::atomic<uint64_t> m_LostPacketCount{0};

        std::mutex m_RelayRecvMutex;
        std::condition_variable m_RelayRecvCv;
        std::deque<std::vector<uint8_t>> m_RelayRecvQueue;

        std::mutex m_RelaySendMutex;
        std::deque<RelayOutgoingPacket> m_RelayHighSendQueue;
        std::vector<uint8_t> m_RelayKeepalivePacket;
        std::deque<RelayOutgoingPacket> m_RelayAudioSendQueue;
        std::deque<RelayOutgoingPacket> m_RelayDropSendQueue;

        std::atomic<bool> m_KcpEnabled{false};
        std::atomic<bool> m_KcpActive{false};
        std::mutex m_KcpMutex;
        std::condition_variable m_KcpPumpCv;
        bool m_KcpStop = false;
        std::unique_ptr<kcp::KcpSession> m_KcpCtrl;
        std::unique_ptr<kcp::KcpSession> m_KcpAux;
        std::deque<std::vector<uint8_t>> m_KcpDeliveredQueue;
        std::thread m_KcpPumpThread;

        std::mutex m_UpgradeMutex;
        std::condition_variable m_UpgradeCv;
        bool m_UpgradeEnabled = false;
        bool m_UpgradeStop = false;
        bool m_UpgradeDeclined = false;
        bool m_HostUpgradeRunning = false;
        std::string m_UpgradeStunHost;
        uint16_t m_UpgradeStunPort = 0;
        int32_t m_UpgradeInitialDelayMs = 38000;
        int32_t m_UpgradeIntervalMs = 45000;
        bool m_UpgradeAnswerReady = false;
        uint16_t m_PeerProbeReadyRound = 0;
        uint8_t m_PeerProbeReadyToken[16]{};
        uint16_t m_UpgradeAnswerRound = 0;
        uint8_t m_UpgradeAnswerToken[16]{};
        std::string m_UpgradeAnswerCandidates;
        std::shared_ptr<MobileTransport> m_ActiveUpgradeProbe;
        std::thread m_UpgradeThread;
        std::thread m_HostUpgradeThread;
        std::atomic<uint8_t> m_PeerCaps{0};
    };
}
