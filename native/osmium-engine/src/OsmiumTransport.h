#pragma once

#include "OsmiumCommon.h"
#include "OsmiumKcp.h"
#include "OsmiumNatPunch.h"
#include "OsmiumPortMapper.h"
#include "OsmiumProtocol.h"
#include "PacketReplayWindow.h"
#include "RelayPathPolicy.h"

#include <bcrypt.h>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace osmium
{
    enum class TransportRoute : int32_t
    {
        Unknown = 0,
        LanIPv4 = 1,
        PublicIPv6 = 2,
        P2pIPv4 = 3,
        CloudRelay = 4
    };

    using RelaySendFunc = std::function<bool(const uint8_t* data, size_t len, int32_t dropGroupId)>;

    struct CandidateEndpoint
    {
        sockaddr_storage addr{};
        int addrLen = 0;
        std::string type;
        int tier = 3;
    };

    class OsmiumTransport
    {
    public:
        OsmiumTransport();
        ~OsmiumTransport();

        OsmiumTransport(const OsmiumTransport&) = delete;
        OsmiumTransport& operator=(const OsmiumTransport&) = delete;

        bool InitializeAndProbeStun(
            const char* stunHost,
            uint16_t stunPort,
            std::string& outCandidatesJson,
            bool probePublic = true);

        bool RefreshCandidates(
            const char* stunHost,
            uint16_t stunPort,
            std::string& outCandidatesJson);

        void AddPeerCandidates(const char* candidatesJson);

        bool ConnectPeer(
            const uint8_t sessionToken[16],
            proto::PeerRole localRole,
            const char* peerCandidatesJson,
            int32_t punchTimeoutMs,
            int32_t& outTransportRoute,
            std::string& outActiveEndpoint, int32_t excludedRoute = 0);

        bool EnableRelay(
            const uint8_t sessionToken[16],
            proto::PeerRole localRole,
            RelaySendFunc sendFn,
            const char* endpointLabel);

        bool PushRelayPacket(const uint8_t* data, size_t len);
        bool PushRelayBatch(const uint8_t* batchData, size_t batchLen);

        bool SetSessionKey(const uint8_t aesKey[32]);
        void SetEncryptionEnabled(bool enabled) { m_EncryptionEnabled.store(enabled, std::memory_order_release); }
        bool IsEncryptionEnabled() const { return m_EncryptionEnabled.load(std::memory_order_acquire); }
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

        bool SendEncrypted(
            proto::AppPacketType pktType,
            const void* payload,
            size_t payloadLen);

        int ReceiveEncrypted(
            std::vector<uint8_t>& outPlaintext,
            int timeoutMs);

        void Close();

        bool IsConnected() const
        {
            return m_Connected.load(std::memory_order_acquire) && !m_Closed.load(std::memory_order_acquire);
        }

        int32_t GetTransportRoute() const { return m_Route.load(); }
        int32_t GetDirectRecoveryState() const;

        void SetPunchHint(int32_t punchDelayMs, bool samePublicNetwork)
        {
            m_PunchDelayMs.store(punchDelayMs > 0 ? (punchDelayMs > 300 ? 300 : punchDelayMs) : 0,
                                 std::memory_order_release);
            m_ServerSamePublicNet.store(samePublicNetwork, std::memory_order_release);
        }

        std::string GetActiveEndpointString() const;
        std::string GetLocalEndpointString() const;
        std::string GetRemoteEndpointString() const;
        uint16_t GetLocalPort() const { return m_ActiveLocalPort.load(); }

        void RecordRttMs(uint32_t rttMs)
        {
            m_LastRttMs.store(rttMs, std::memory_order_relaxed);
            m_RttSampleSeq.fetch_add(1, std::memory_order_release);
        }

        uint32_t GetLastRttMs() const { return m_LastRttMs.load(std::memory_order_relaxed); }
        void SetPeerFixedBitrate(bool fixed) { m_PeerFixedBitrate.store(fixed, std::memory_order_release); }
        bool IsPeerFixedBitrate() const { return m_PeerFixedBitrate.load(std::memory_order_acquire); }
        uint32_t GetPathMigrationCount() const { return m_PathMigrations.load(std::memory_order_relaxed); }
        uint64_t GetRttSampleSeq() const { return m_RttSampleSeq.load(std::memory_order_acquire); }
        void GetPacketStats(uint64_t& outReceived, uint64_t& outLost) const;
        uint32_t GetRecentLossPercentX100() const { return m_RecentLossX100.load(std::memory_order_relaxed); }

        struct DiagStats
        {
            uint64_t udpTxDatagrams = 0;
            uint64_t udpTxBytes = 0;
            uint64_t udpRxDatagrams = 0;
            uint64_t udpRxBytes = 0;
            uint64_t txErrCount = 0;
            int32_t lastTxErr = 0;
            uint64_t rxErrCount = 0;
            int32_t lastRxErr = 0;
            uint64_t decryptFailCount = 0;
            int32_t lastDecryptFailStage = 0;
            uint32_t lastDecryptNtStatus = 0;
            uint64_t seqRejectCount = 0;
            uint64_t relayQueueDropCount = 0;
            uint64_t kcpTxSegs = 0;
            uint64_t kcpRxSegs = 0;
            uint64_t maxRecvSeq = 0;
        };

        DiagStats GetDiagStats() const;

    private:
        struct BoundV6Socket
        {
            SOCKET sock = INVALID_SOCKET;
            uint16_t port = 0;
        };

        void ProbeStun(const char* host, uint16_t port, std::vector<CandidateEndpoint>& candidates);
        void CloseExtraSockets(SOCKET keep = INVALID_SOCKET);
        void CloseExtraV6Sockets(SOCKET keep = INVALID_SOCKET);
        void MaybeStartUpgradeLoop();
        void StopUpgradeLoop();
        void ClientUpgradeLoop();
        void HandleUpgradeControl(const uint8_t* data, size_t len);
        bool SendUpgradeControl(
            proto::P2pUpgradeOp op,
            uint16_t roundId,
            const uint8_t probeToken[16],
            const std::string& candidatesJson, bool standby = false);
        bool VerifyProbeDirectEncrypted(OsmiumTransport& probe, bool separateKey);
        bool ConfirmProbeOnRelay(uint16_t round, const uint8_t token[16]);
        bool WaitForAlternateDirect(OsmiumTransport& probe, int32_t fromRoute);
        void TickDirectPath();
        void ReturnToRelay();
        bool PromoteFromProbeTransport(OsmiumTransport& probe, int32_t fromRoute);
        SOCKET DetachWinningDirectSocket(
            sockaddr_storage& outPeer,
            int& outPeerLen,
            int32_t& outRoute,
            uint16_t& outLocalPort,
            portmap::PortMapResult& outPortMap);
        std::vector<CandidateEndpoint> ParseCandidatesJson(const char* jsonStr);
        std::string BuildCandidatesJson(const std::vector<CandidateEndpoint>& list);
        bool RawSendTo(SOCKET sock, const sockaddr_storage& target, int addrLen, const void* data, size_t len);


        void OpenPathForMigrationIfSilent(SOCKET sock, uint64_t nowMs);
        void AdoptPeerAddress(SOCKET sock, const sockaddr_storage& from, int fromLen, bool allowChange);
        bool EncryptFrameWithEncKey(const uint8_t* plain, size_t plainLen, uint8_t* outWire, size_t& outWireLen);
        bool FramePlaintext(const uint8_t* plain, size_t plainLen, uint8_t* outWire, size_t& outWireLen);
        bool DecryptFrame(const uint8_t* wire, size_t wireLen, std::vector<uint8_t>& outPlain);
        bool UnframePlaintext(const uint8_t* wire, size_t wireLen, std::vector<uint8_t>& outPlain);
        bool RecordReceivedSequence(uint64_t seq);
        void RefreshSessionKeyForRole();
        bool SendRawEncrypted(proto::AppPacketType pktType, const void* payload, size_t payloadLen,
                              bool forceRelay = false);
        void SendKcpSegments(const std::vector<std::vector<uint8_t>>& segments);
        bool HandleIncomingKcpSegment(const uint8_t* segData, size_t segLen, std::vector<uint8_t>& outPlaintext);
        void StartKcp();
        void StopKcp();
        void KcpPumpLoop();

        SOCKET m_Sock4 = INVALID_SOCKET;
        SOCKET m_Sock6 = INVALID_SOCKET;
        std::atomic<SOCKET> m_ActiveSock{INVALID_SOCKET};
        uint16_t m_LocalPort4 = 0;
        uint16_t m_LocalPort6 = 0;
        std::atomic<uint16_t> m_ActiveLocalPort{0};
        bool m_HasPublicV6 = false;
        sockaddr_in m_StunKeepaliveAddr{};
        bool m_HasStunKeepaliveAddr = false;
        int32_t m_PunchAttemptCount = 0;
        natpunch::NatInfo m_LocalNat;
        std::vector<uint32_t> m_LocalLanIps;
        std::vector<uint32_t> m_LocalPublicIps;
        std::vector<SOCKET> m_ExtraSocks;
        std::vector<BoundV6Socket> m_ExtraV6Socks;
        portmap::PortMapResult m_PortMap;
        std::unique_ptr<natpunch::PortSweep> m_PortSweep;
        uint32_t m_SweepHintIp = 0;
        uint16_t m_SweepHintPort1 = 0;
        uint16_t m_SweepHintPort2 = 0;
        std::mutex m_TrickleMutex;
        std::vector<CandidateEndpoint> m_PendingTrickleCandidates;
        std::atomic<bool> m_HasTrickleCandidates{false};

        uint8_t m_SessionToken[16]{};
        proto::PeerRole m_LocalRole = proto::PeerRole::Client;

        sockaddr_storage m_PeerDirectAddr{};
        int m_PeerDirectAddrLen = 0;
        mutable std::mutex m_PeerAddrMutex;
        std::atomic<uint64_t> m_LastAuthRxMs{0};
        std::atomic<uint32_t> m_PathMigrations{0};
        std::atomic<int32_t> m_Route{0};
        std::atomic<int32_t> m_PunchDelayMs{0};
        std::atomic<bool> m_ServerSamePublicNet{false};
        std::atomic<bool> m_Connected{false};
        std::atomic<bool> m_UdpConnected{false};
        std::atomic<bool> m_Closed{false};
        std::atomic<bool> m_EncryptionEnabled{true};

        BCRYPT_ALG_HANDLE m_AesAlg = nullptr;
        BCRYPT_KEY_HANDLE m_EncKey = nullptr;
        BCRYPT_KEY_HANDLE m_DecKey = nullptr;
        std::vector<uint8_t> m_EncKeyObj;
        std::vector<uint8_t> m_DecKeyObj;
        uint8_t m_MasterKey[32]{};
        bool m_HasMasterKey = false;
        proto::PeerRole m_KeyDerivedRole = proto::PeerRole::Client;

        std::mutex m_SendMutex;
        std::mutex m_RecvCryptoMutex;

        std::atomic<uint64_t> m_SendSequence{1};
        uint8_t m_NoncePrefix[4]{};
        std::atomic<uint32_t> m_LastRttMs{0};
        std::atomic<uint64_t> m_RttSampleSeq{0};

        std::string m_LocalEndpointStr;
        std::string m_RemotePeerHintStr;
        mutable std::mutex m_StatsMutex;
        uint64_t m_FirstRecvSeq = 0;
        uint64_t m_MaxRecvSeq = 0;
        uint64_t m_RecvWindowMask = 0;
        PacketReplayWindow m_ReplayWindow;
        uint64_t m_WinStartMs = 0;
        uint64_t m_WinRecv = 0;
        uint64_t m_WinLost = 0;
        uint64_t m_PrevWinRecv = 0;
        uint64_t m_PrevWinLost = 0;
        std::atomic<uint32_t> m_RecentLossX100{0};
        std::atomic<uint64_t> m_RecvPacketCount{0};
        std::atomic<uint64_t> m_LostPacketCount{0};
        std::atomic<uint64_t> m_UdpTxDatagrams{0};
        std::atomic<uint64_t> m_UdpTxBytes{0};
        std::atomic<uint64_t> m_UdpRxDatagrams{0};
        std::atomic<uint64_t> m_UdpRxBytes{0};
        std::atomic<uint64_t> m_TxErrCount{0};
        std::atomic<int32_t> m_LastTxErr{0};
        std::atomic<uint64_t> m_RxErrCount{0};
        std::atomic<int32_t> m_LastRxErr{0};
        std::atomic<uint64_t> m_DecryptFailCount{0};
        std::atomic<int32_t> m_LastDecryptFailStage{0};
        std::atomic<uint32_t> m_LastDecryptNtStatus{0};
        std::atomic<uint64_t> m_SeqRejectCount{0};
        std::atomic<uint64_t> m_RelayQueueDropCount{0};
        std::atomic<uint64_t> m_KcpTxSegCount{0};
        std::atomic<uint64_t> m_KcpRxSegCount{0};
        std::atomic<uint64_t> m_MaxRecvSeqAtomic{0};

        std::atomic<bool> m_RelayMode{false};
        std::atomic<bool> m_RelayRebinding{false};
        std::atomic<uint64_t> m_DirectPromotedAt{0};
        std::atomic<uint64_t> m_DirectPathChangedAt{0};
        uint64_t m_LastStandbyTxMs = 0;
        uint64_t m_LastStandbyRxMs = 0;
        relaypath::DirectHealth m_DirectHealth;
        relaypath::MediaPathHealth m_MediaPathHealth;
        std::atomic<uint64_t> m_DirectBadSince{0};
        bool m_QualityProbe = false;
        std::atomic<bool> m_VideoReassemblyStalled{false};
        std::atomic<bool> m_PeerFixedBitrate{false};
        std::atomic<uint32_t> m_RelayPendingCount{0};
        std::mutex m_RelaySendMutex;
        RelaySendFunc m_RelaySendFn;
        std::mutex m_RelayRecvMutex;
        std::condition_variable m_RelayRecvCv;
        std::deque<std::vector<uint8_t>> m_RelayRecvQueue;
        std::vector<std::vector<uint8_t>> m_RelayFreePool;
        std::string m_RelayEndpointStr;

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
        std::shared_ptr<OsmiumTransport> m_ActiveUpgradeProbe;
        std::thread m_UpgradeThread;
        std::thread m_HostUpgradeThread;

        std::atomic<bool> m_KcpEnabled{false};
        std::atomic<bool> m_KcpActive{false};
        std::atomic<uint8_t> m_PeerCaps{0};
        std::mutex m_KcpMutex;
        std::condition_variable m_KcpPumpCv;
        bool m_KcpStop = false;
        std::unique_ptr<kcp::KcpSession> m_KcpCtrl;
        std::unique_ptr<kcp::KcpSession> m_KcpAux;
        std::deque<std::vector<uint8_t>> m_KcpDeliveredQueue;
        std::thread m_KcpPumpThread;
    };
}
