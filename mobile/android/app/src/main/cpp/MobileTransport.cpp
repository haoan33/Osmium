#include "MobileTransport.h"

#include <android/log.h>
#if defined(__ANDROID__)
#include <android/multinetwork.h>
#endif
#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <map>
#include <regex>
#include <sched.h>
#include <sstream>
#include <thread>
#include <unistd.h>
#include <unordered_map>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "OsmiumTransport", __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, "OsmiumTransport", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "OsmiumTransport", __VA_ARGS__)

namespace osmium::mobile
{
    namespace
    {
        std::mutex g_AndroidNetMutex;
        std::vector<MobileTransport::AndroidInterfaceNetworkInfo> g_AndroidInterfaceNetworks;

        std::vector<MobileTransport::AndroidInterfaceNetworkInfo> GetAndroidInterfaceNetworksSnapshot()
        {
            std::lock_guard<std::mutex> lock(g_AndroidNetMutex);
            return g_AndroidInterfaceNetworks;
        }

        const MobileTransport::AndroidInterfaceNetworkInfo* FindAndroidInterfaceNetwork(
            const std::vector<MobileTransport::AndroidInterfaceNetworkInfo>& list,
            const std::string& ifName)
        {
            if (ifName.empty()) return nullptr;
            for (const auto& item : list)
            {
                if (item.ifName == ifName) return &item;
            }
            return nullptr;
        }

        bool IsCellularIfaceName(const char* rawName)
        {
            if (!rawName || !*rawName) return false;
            std::string name(rawName);
            for (char& ch : name)
            {
                if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
            }
            return name.rfind("ovnet", 0) == 0 || name.rfind("rmnet", 0) == 0 ||
                   name.rfind("ccmni", 0) == 0 || name.rfind("pdp", 0) == 0 ||
                   name.rfind("wwan", 0) == 0 || name.rfind("clat", 0) == 0;
        }

        bool IsIgnoredLocalLanIfaceName(const char* rawName)
        {
            if (!rawName || !*rawName) return false;
            std::string name(rawName);
            for (char& ch : name)
            {
                if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
            }
            return name.rfind("p2p", 0) == 0 || name.rfind("vgate", 0) == 0 ||
                   name.rfind("dummy", 0) == 0 || name.rfind("r_rmnet", 0) == 0 ||
                   name.rfind("ip_vti", 0) == 0 || name.rfind("ip6_vti", 0) == 0 ||
                   name.rfind("sit", 0) == 0 || name.rfind("gre", 0) == 0;
        }

        bool BindSocketToAndroidNetwork(int sock, uint64_t netHandle)
        {
            if (sock < 0 || netHandle == 0) return false;
#if defined(__ANDROID__)
            return android_setsocknetwork(static_cast<net_handle_t>(netHandle), sock) == 0;
#else
            return false;
#endif
        }
        uint64_t ReadWireSequence(const uint8_t* wire)
        {
            const auto* header = reinterpret_cast<const proto::EncryptedFrameHeader*>(wire);
            return (static_cast<uint64_t>(header->flags) << 32) | header->sequence;
        }

        bool IsSameAddr(const sockaddr_storage& a, const sockaddr_storage& b)
        {
            if (a.ss_family != b.ss_family) return false;
            if (a.ss_family == AF_INET)
            {
                const auto* a4 = reinterpret_cast<const sockaddr_in*>(&a);
                const auto* b4 = reinterpret_cast<const sockaddr_in*>(&b);
                return a4->sin_addr.s_addr == b4->sin_addr.s_addr && a4->sin_port == b4->sin_port;
            }
            if (a.ss_family == AF_INET6)
            {
                const auto* a6 = reinterpret_cast<const sockaddr_in6*>(&a);
                const auto* b6 = reinterpret_cast<const sockaddr_in6*>(&b);
                return std::memcmp(&a6->sin6_addr, &b6->sin6_addr, sizeof(in6_addr)) == 0 &&
                       a6->sin6_port == b6->sin6_port;
            }
            return false;
        }

        std::string SummarizeCandidateTypes(const std::vector<CandidateEndpoint>& list)
        {
            std::map<std::string, int> counts;
            for (const auto& c : list)
            {
                ++counts[c.type.empty() ? "unknown" : c.type];
            }
            std::ostringstream oss;
            bool first = true;
            for (const auto& kv : counts)
            {
                if (!first) oss << ",";
                first = false;
                oss << kv.first << ":" << kv.second;
            }
            return oss.str();
        }

        int RouteFromTier(int tier)
        {
            if (tier == 1) return static_cast<int>(TransportRoute::LanIPv4);
            if (tier == 2) return static_cast<int>(TransportRoute::PublicIPv6);
            return static_cast<int>(TransportRoute::P2pIPv4);
        }

        int ClassifySockAddrTier(const sockaddr_storage& ss)
        {
            if (ss.ss_family == AF_INET)
            {
                uint32_t ipHost = ntohl(reinterpret_cast<const sockaddr_in*>(&ss)->sin_addr.s_addr);
                return natpunch::ClassifyIncomingIPv4Tier(ipHost);
            }
            if (ss.ss_family == AF_INET6)
            {
                const auto* sa6 = reinterpret_cast<const sockaddr_in6*>(&ss);
                return natpunch::ClassifyIncomingIPv6Tier(sa6->sin6_addr.s6_addr);
            }
            return 3;
        }

        uint16_t ReadBE16(const uint8_t* p)
        {
            return static_cast<uint16_t>((uint16_t(p[0]) << 8) | uint16_t(p[1]));
        }

        void ConfigureUdpBuffers(int sock)
        {
            int rcvBuf = 2 * 1024 * 1024;
            int sndBuf = 2 * 1024 * 1024;
            setsockopt(sock, SOL_SOCKET, SO_RCVBUF, &rcvBuf, sizeof(rcvBuf));
            setsockopt(sock, SOL_SOCKET, SO_SNDBUF, &sndBuf, sizeof(sndBuf));
        }

        struct CachedIpv4Dns
        {
            in_addr addr{};
            uint64_t expiresMs = 0;
        };

        std::mutex g_StunDnsCacheMutex;
        std::unordered_map<std::string, CachedIpv4Dns> g_StunDnsCache;

        int OpenExtraPunchSocketOnPort(uint16_t localPort)
        {
            int s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            if (s < 0) return -1;
            sockaddr_in any{};
            any.sin_family = AF_INET;
            any.sin_port = htons(localPort);
            if (::bind(s, reinterpret_cast<const sockaddr*>(&any), sizeof(any)) != 0)
            {
                ::close(s);
                return -1;
            }
            int f = fcntl(s, F_GETFL, 0);
            if (f >= 0) fcntl(s, F_SETFL, f | O_NONBLOCK);
            return s;
        }

        int OpenExtraPunchSocket()
        {
            return OpenExtraPunchSocketOnPort(0);
        }
    }

    uint64_t MobileTransport::NowMillis()
    {
        using namespace std::chrono;
        return static_cast<uint64_t>(
            duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
    }

    uint64_t MobileTransport::NowMicros()
    {
        using namespace std::chrono;
        return static_cast<uint64_t>(
            duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
    }

    MobileTransport::MobileTransport()
    {
        if (!RandomBytes(m_NoncePrefix, sizeof(m_NoncePrefix)))
        {
            uint64_t t = NowMicros();
            std::memcpy(m_NoncePrefix, &t, sizeof(m_NoncePrefix));
        }
    }

    void MobileTransport::SetAndroidInterfaceNetworks(std::vector<AndroidInterfaceNetworkInfo> infos)
    {
        std::lock_guard<std::mutex> lock(g_AndroidNetMutex);
        g_AndroidInterfaceNetworks = std::move(infos);
    }

    MobileTransport::~MobileTransport()
    {
        Close();
    }

    void MobileTransport::Close()
    {
        m_Closed.store(true, std::memory_order_release);
        m_Connected.store(false, std::memory_order_release);
        StopUpgradeLoop();
        StopKcp();
        if (m_PortMap.mapped)
        {
            portmap::PortMapResult pm = m_PortMap;
            m_PortMap.mapped = false;
            portmap::UnmapUdp(pm);
        }
        m_RelayRecvCv.notify_all();

        int s4 = m_Sock4;
        int s6 = m_Sock6;
        m_Sock4 = -1;
        m_Sock6 = -1;
        m_ActiveSock.store(-1, std::memory_order_release);
        m_UdpConnected.store(false, std::memory_order_release);
        m_PunchAttemptCount = 0;
        CloseExtraSockets();
        CloseExtraV6Sockets();
        if (s4 >= 0) ::close(s4);
        if (s6 >= 0 && s6 != s4) ::close(s6);
        {
            std::lock_guard<std::mutex> sl(m_SendMutex);
            volatile uint8_t* p = m_MasterKey;
            for (size_t i = 0; i < sizeof(m_MasterKey); ++i) p[i] = 0;
            m_HasMasterKey = false;
        }
    }

    bool MobileTransport::ResolveIPv4(const char* host, uint16_t port, sockaddr_in& outAddr)
    {
        if (!host || !*host) return false;
        std::memset(&outAddr, 0, sizeof(outAddr));
        outAddr.sin_family = AF_INET;
        outAddr.sin_port = htons(port);

        if (inet_pton(AF_INET, host, &outAddr.sin_addr) == 1)
        {
            return true;
        }

        const uint64_t nowMs = NowMillis();
        const std::string key(host);
        {
            std::lock_guard<std::mutex> dl(g_StunDnsCacheMutex);
            auto it = g_StunDnsCache.find(key);
            if (it != g_StunDnsCache.end() && nowMs < it->second.expiresMs)
            {
                outAddr.sin_addr = it->second.addr;
                return true;
            }
        }

        addrinfo hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        addrinfo* res = nullptr;
        if (getaddrinfo(host, nullptr, &hints, &res) != 0 || !res)
        {
            return false;
        }
        auto* ipv4 = reinterpret_cast<sockaddr_in*>(res->ai_addr);
        outAddr.sin_addr = ipv4->sin_addr;
        freeaddrinfo(res);
        {
            std::lock_guard<std::mutex> dl(g_StunDnsCacheMutex);
            g_StunDnsCache[key] = CachedIpv4Dns{outAddr.sin_addr, NowMillis() + 300000ULL};
        }
        return true;
    }

    void MobileTransport::CloseExtraSockets(int keep)
    {
        for (int s : m_ExtraSocks)
        {
            if (s != keep) ::close(s);
        }
        m_ExtraSocks.clear();
    }

    void MobileTransport::CloseExtraV6Sockets(int keep)
    {
        for (const auto& bv : m_ExtraV6Socks)
        {
            if (bv.sock >= 0 && bv.sock != keep) ::close(bv.sock);
        }
        m_ExtraV6Socks.clear();
    }

    bool MobileTransport::RefreshCandidates(
        const char* stunHost,
        uint16_t stunPort,
        std::string& outCandidatesJson)
    {
        if (m_Closed.load(std::memory_order_acquire) || m_Connected.load(std::memory_order_acquire) ||
            m_RelayMode.load(std::memory_order_acquire))
        {
            return false;
        }

        CloseExtraSockets();
        CloseExtraV6Sockets();
        if (m_PortMap.mapped)
        {
            portmap::PortMapResult pm = m_PortMap;
            m_PortMap.mapped = false;
            portmap::UnmapUdp(pm);
        }
        int old4 = m_Sock4;
        int old6 = m_Sock6;
        m_Sock4 = -1;
        m_Sock6 = -1;
        m_ActiveSock.store(-1, std::memory_order_release);
        if (old4 >= 0) ::close(old4);
        if (old6 >= 0 && old6 != old4) ::close(old6);

        m_LocalPort4 = 0;
        m_LocalPort6 = 0;
        m_HasStunKeepaliveAddr = false;
        m_PunchAttemptCount = 0;
        m_LocalNat = natpunch::NatInfo{};
        m_PortSweep.reset();
        m_SweepHintIp = 0;
        m_SweepHintPort1 = 0;
        m_SweepHintPort2 = 0;

        return InitializeAndProbeStun(stunHost, stunPort, outCandidatesJson, true);
    }

    void MobileTransport::AddPeerCandidates(const char* candidatesJson)
    {
        if (!candidatesJson || !*candidatesJson || m_Closed.load(std::memory_order_acquire)) return;
        auto parsed = ParseCandidatesJson(candidatesJson);
        parsed.erase(
            std::remove_if(parsed.begin(), parsed.end(), [this](const CandidateEndpoint& ep)
            {
                return !IsTierAllowed(ep.tier);
            }),
            parsed.end());
        if (parsed.empty()) return;
        {
            std::lock_guard<std::mutex> lock(m_TrickleMutex);
            for (auto& ep : parsed)
            {
                m_PendingTrickleCandidates.push_back(std::move(ep));
            }
            m_HasTrickleCandidates.store(true, std::memory_order_release);
        }
    }

    bool MobileTransport::InitializeAndProbeStun(
        const char* stunHost,
        uint16_t stunPort,
        std::string& outCandidatesJson,
        bool probeStun)
    {
        m_Sock4 = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (m_Sock4 < 0)
        {
            LOGE("Failed to create IPv4 UDP socket: %d", errno);
            return false;
        }
        ConfigureUdpBuffers(m_Sock4);

        sockaddr_in bindAddr4{};
        bindAddr4.sin_family = AF_INET;
        bindAddr4.sin_addr.s_addr = INADDR_ANY;
        bindAddr4.sin_port = 0;
        if (::bind(m_Sock4, reinterpret_cast<const sockaddr*>(&bindAddr4), sizeof(bindAddr4)) != 0)
        {
            LOGE("Failed to bind IPv4 UDP socket: %d", errno);
            Close();
            return false;
        }
        socklen_t len4 = sizeof(bindAddr4);
        ::getsockname(m_Sock4, reinterpret_cast<sockaddr*>(&bindAddr4), &len4);
        m_LocalPort4 = ntohs(bindAddr4.sin_port);

        m_Sock6 = ::socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
        if (m_Sock6 >= 0)
        {
            int v6Only = 1;
            setsockopt(m_Sock6, IPPROTO_IPV6, IPV6_V6ONLY, &v6Only, sizeof(v6Only));
            ConfigureUdpBuffers(m_Sock6);
            sockaddr_in6 bindAddr6{};
            bindAddr6.sin6_family = AF_INET6;
            bindAddr6.sin6_addr = in6addr_any;
            bindAddr6.sin6_port = 0;
            if (::bind(m_Sock6, reinterpret_cast<const sockaddr*>(&bindAddr6), sizeof(bindAddr6)) != 0)
            {
                ::close(m_Sock6);
                m_Sock6 = -1;
            }
            else
            {
                socklen_t len6 = sizeof(bindAddr6);
                ::getsockname(m_Sock6, reinterpret_cast<sockaddr*>(&bindAddr6), &len6);
                m_LocalPort6 = ntohs(bindAddr6.sin6_port);
            }
        }

        std::vector<CandidateEndpoint> primaryLan4;
        std::vector<CandidateEndpoint> directPub4;
        std::vector<CandidateEndpoint> pub6List;
        std::vector<CandidateEndpoint> vpnList;
        struct PendingPub6
        {
            sockaddr_in6 addr6{};
            std::string ifName;
            bool isWifiOrWired = false;
        };
        std::vector<PendingPub6> pendingPub6;
        std::unordered_map<std::string, int> perIfacePub6Count;
        auto isWifiOrWiredIface = [](const char* rawName) -> bool
        {
            if (!rawName || !*rawName) return false;
            std::string name(rawName);
            for (char& ch : name)
            {
                if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
            }
            return name.rfind("wlan", 0) == 0 || name.rfind("swlan", 0) == 0 ||
                   name.rfind("wifi", 0) == 0 || name.rfind("eth", 0) == 0 ||
                   name.rfind("en", 0) == 0;
        };
        m_LocalLanIps.clear();
        m_LocalPublicIps.clear();
        m_HasPublicV6 = false;
        m_HasWifiOrWiredNet = false;
        const auto androidNetworks = GetAndroidInterfaceNetworksSnapshot();
        uint64_t wifiNetHandle = 0;

        auto appendUnique = [](std::vector<CandidateEndpoint>& dst, const CandidateEndpoint& ep)
        {
            for (const auto& existing : dst)
            {
                if (IsSameAddr(existing.addr, ep.addr)) return false;
            }
            dst.push_back(ep);
            return true;
        };

        // Enumerate local interfaces via getifaddrs
        ifaddrs* ifap = nullptr;
        if (getifaddrs(&ifap) == 0 && ifap)
        {
            for (ifaddrs* ifa = ifap; ifa != nullptr; ifa = ifa->ifa_next)
            {
                if (!ifa->ifa_addr) continue;
                if ((ifa->ifa_flags & IFF_UP) == 0 || (ifa->ifa_flags & IFF_LOOPBACK) != 0) continue;
                if (natpunch::IsLocalProxyAdapterText(ifa->ifa_name)) continue;

                const std::string activeIfName = ifa->ifa_name ? ifa->ifa_name : "";
                const auto* activeNetInfo = FindAndroidInterfaceNetwork(androidNetworks, activeIfName);
                const bool isIgnoredLanIface = IsIgnoredLocalLanIfaceName(ifa->ifa_name);
                const bool ifaceIsWifiOrWired =
                    !isIgnoredLanIface &&
                    (isWifiOrWiredIface(ifa->ifa_name) || (activeNetInfo && activeNetInfo->isWifiOrWired));
                const bool ifaceIsCellular =
                    !ifaceIsWifiOrWired &&
                    (IsCellularIfaceName(ifa->ifa_name) || (activeNetInfo && activeNetInfo->isCellular));
                if (ifaceIsWifiOrWired)
                {
                    m_HasWifiOrWiredNet = true;
                    if (wifiNetHandle == 0 && activeNetInfo && activeNetInfo->netHandle != 0)
                    {
                        wifiNetHandle = activeNetInfo->netHandle;
                    }
                }

                if (ifa->ifa_addr->sa_family == AF_INET)
                {
                    auto* sa4 = reinterpret_cast<sockaddr_in*>(ifa->ifa_addr);
                    uint32_t ipHost = ntohl(sa4->sin_addr.s_addr);
                    const bool isVirtualMesh = natpunch::IsVirtualMeshInterfaceName(ifa->ifa_name);
                    const char* candType = nullptr;
                    int candTier = 0;
                    if (!natpunch::ClassifyLocalIPv4Candidate(ipHost, isVirtualMesh, candType, candTier)) continue;

                    CandidateEndpoint ep;
                    std::memcpy(&ep.addr, sa4, sizeof(sockaddr_in));
                    reinterpret_cast<sockaddr_in*>(&ep.addr)->sin_port = htons(m_LocalPort4);
                    ep.addrLen = sizeof(sockaddr_in);
                    ep.type = candType;
                    ep.tier = candTier;
                    if (candTier == 4)
                    {
                        appendUnique(vpnList, ep);
                    }
                    else if (candTier == 3)
                    {
                        if (appendUnique(directPub4, ep)) m_LocalPublicIps.push_back(ipHost);
                    }
                    else
                    {
                        // Skip Wi-Fi Direct (p2p*), ColorOS virtual gateway (vgate*), dummy, and cellular/ovnet* IPv4s
                        // so they neither pollute lan4 candidates nor hijack m_LocalLanIps.front() for UPnP.
                        if (isIgnoredLanIface || ifaceIsCellular) continue;
                        if (appendUnique(primaryLan4, ep)) m_LocalLanIps.push_back(ipHost);
                    }
                }
                else if (ifa->ifa_addr->sa_family == AF_INET6 && m_Sock6 >= 0)
                {
                    if (isIgnoredLanIface) continue;
                    auto* sa6 = reinterpret_cast<sockaddr_in6*>(ifa->ifa_addr);
                    const bool isVirtualMesh = natpunch::IsVirtualMeshInterfaceName(ifa->ifa_name);
                    const char* candType = nullptr;
                    int candTier = 0;
                    if (!natpunch::ClassifyLocalIPv6Candidate(sa6->sin6_addr.s6_addr, isVirtualMesh, candType, candTier))
                    {
                        continue;
                    }

                    if (candTier == 4)
                    {
                        CandidateEndpoint ep;
                        sockaddr_in6 clean6{};
                        clean6.sin6_family = AF_INET6;
                        clean6.sin6_addr = sa6->sin6_addr;
                        clean6.sin6_port = htons(m_LocalPort6);
                        std::memcpy(&ep.addr, &clean6, sizeof(sockaddr_in6));
                        ep.addrLen = sizeof(sockaddr_in6);
                        ep.type = candType;
                        ep.tier = candTier;
                        appendUnique(vpnList, ep);
                        continue;
                    }

                    bool dupAddr = false;
                    for (const auto& existing : pendingPub6)
                    {
                        if (std::memcmp(&existing.addr6.sin6_addr, &sa6->sin6_addr, sizeof(in6_addr)) == 0)
                        {
                            dupAddr = true;
                            break;
                        }
                    }
                    if (dupAddr) continue;

                    const std::string ifName = ifa->ifa_name ? ifa->ifa_name : "";
                    int& ifaceCount = perIfacePub6Count[ifName];
                    if (ifaceCount >= 2) continue;
                    ++ifaceCount;

                    PendingPub6 entry;
                    entry.addr6.sin6_family = AF_INET6;
                    entry.addr6.sin6_addr = sa6->sin6_addr;
                    entry.ifName = ifName;
                    entry.isWifiOrWired = isWifiOrWiredIface(ifa->ifa_name);
                    pendingPub6.push_back(std::move(entry));
                }
            }
            freeifaddrs(ifap);
        }

        if (wifiNetHandle == 0)
        {
            for (const auto& info : androidNetworks)
            {
                if (IsIgnoredLocalLanIfaceName(info.ifName.c_str())) continue;
                if (info.isWifiOrWired && info.netHandle != 0)
                {
                    wifiNetHandle = info.netHandle;
                    m_HasWifiOrWiredNet = true;
                    break;
                }
            }
        }
        if (wifiNetHandle != 0)
        {
            if (m_Sock4 >= 0) BindSocketToAndroidNetwork(m_Sock4, wifiNetHandle);
            if (m_Sock6 >= 0) BindSocketToAndroidNetwork(m_Sock6, wifiNetHandle);
        }

        // Prioritize Wi-Fi / wired IPv6 interfaces before cellular so dual-stack devices keep Wi-Fi sockets first.
        std::stable_sort(pendingPub6.begin(), pendingPub6.end(),
                         [](const PendingPub6& a, const PendingPub6& b)
                         {
                             return a.isWifiOrWired && !b.isWifiOrWired;
                         });

        constexpr size_t kMaxPub6Candidates = 6;
        for (const auto& entry : pendingPub6)
        {
            if (pub6List.size() >= kMaxPub6Candidates) break;

            const auto* netInfo = FindAndroidInterfaceNetwork(androidNetworks, entry.ifName);
            const bool isWifiOrWired = entry.isWifiOrWired || (netInfo && netInfo->isWifiOrWired);
            const bool isCellular = !isWifiOrWired &&
                (IsCellularIfaceName(entry.ifName.c_str()) || (netInfo && netInfo->isCellular));
            const uint64_t ifaceNetHandle = netInfo ? netInfo->netHandle : 0;

            uint16_t v6CandPort = m_LocalPort6;
            bool openedBoundV6 = false;
            if (m_ExtraV6Socks.size() < kMaxPub6Candidates)
            {
                int sv6 = ::socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
                if (sv6 >= 0)
                {
                    int v6Only = 1;
                    setsockopt(sv6, IPPROTO_IPV6, IPV6_V6ONLY, &v6Only, sizeof(v6Only));
                    ConfigureUdpBuffers(sv6);
                    sockaddr_in6 bindExact{};
                    bindExact.sin6_family = AF_INET6;
                    bindExact.sin6_addr = entry.addr6.sin6_addr;
                    bindExact.sin6_port = 0;
                    if (::bind(sv6, reinterpret_cast<const sockaddr*>(&bindExact), sizeof(bindExact)) == 0)
                    {
                        bool networkPinOk = true;
                        if (ifaceNetHandle != 0)
                        {
                            networkPinOk = BindSocketToAndroidNetwork(sv6, ifaceNetHandle);
                        }
                        else if (isCellular && m_HasWifiOrWiredNet)
                        {
                            networkPinOk = false;
                        }
                        socklen_t bl = sizeof(bindExact);
                        if ((networkPinOk || !isCellular || !m_HasWifiOrWiredNet) &&
                            ::getsockname(sv6, reinterpret_cast<sockaddr*>(&bindExact), &bl) == 0 &&
                            ntohs(bindExact.sin6_port) > 0)
                        {
                            int f = fcntl(sv6, F_GETFL, 0);
                            if (f >= 0) fcntl(sv6, F_SETFL, f | O_NONBLOCK);
                            v6CandPort = ntohs(bindExact.sin6_port);
                            m_ExtraV6Socks.push_back(BoundV6Socket{sv6, v6CandPort, isWifiOrWired, isCellular});
                            openedBoundV6 = true;
                        }
                        else
                        {
                            ::close(sv6);
                        }
                    }
                    else
                    {
                        ::close(sv6);
                    }
                }
            }

            if (isCellular && m_HasWifiOrWiredNet && !openedBoundV6)
            {
                LOGW("Skipped unpinned cellular IPv6 iface=%s to avoid Wi-Fi/5G split routing",
                     entry.ifName.c_str());
                continue;
            }

            CandidateEndpoint ep;
            sockaddr_in6 clean6{};
            clean6.sin6_family = AF_INET6;
            clean6.sin6_addr = entry.addr6.sin6_addr;
            clean6.sin6_port = htons(v6CandPort);
            std::memcpy(&ep.addr, &clean6, sizeof(sockaddr_in6));
            ep.addrLen = sizeof(sockaddr_in6);
            ep.type = "pub6";
            ep.tier = 2;
            if (appendUnique(pub6List, ep))
            {
                m_HasPublicV6 = true;
            }
        }

        std::vector<CandidateEndpoint> stunCandidates;
        if (probeStun)
        {
        // Run UPnP IGD / NAT-PMP UDP port mapping in parallel with STUN (220ms cap, ~0ms added latency).
        portmap::PortMapResult upnpResult;
        std::thread upnpThread;
        if (!m_LocalLanIps.empty() && m_LocalPort4 > 0)
        {
            const uint32_t lanIp = m_LocalLanIps.front();
            // Estimate common /24 gateway (.1) for NAT-PMP; SSDP multicast handles UPnP regardless.
            const uint32_t guessedGw = (lanIp & 0xFFFFFF00u) | 0x00000001u;
            const uint16_t localP4 = m_LocalPort4;
            upnpThread = std::thread([&upnpResult, lanIp, guessedGw, localP4]()
            {
                upnpResult = portmap::TryMapUdp(lanIp, guessedGw, localP4, 3600, 220);
            });
        }

        // Fast racing STUN probe with EasyTier domestic + signaling + global servers,
        // RFC 3489/5780 CHANGE-REQUEST filtering detection, and EasyTier extra_bind_test.
        struct StunTarget
        {
            std::string host;
            uint16_t port;
            bool tryBothFormats;
            sockaddr_in addr4{};
            bool resolved = false;
            int sendSeq = -1;
            uint8_t sentFilterProbes = 0;
        };
        std::vector<StunTarget> stunTargets;
        auto addStunTarget = [&](const char* h, uint16_t p, bool tryBoth)
        {
            if (!h || !*h || p == 0) return;
            const std::string low = natpunch::ToLowerAscii(h);
            for (const auto& t : stunTargets)
            {
                if (natpunch::ToLowerAscii(t.host.c_str()) == low && t.port == p) return;
            }
            stunTargets.push_back({h, p, tryBoth});
        };
        addStunTarget("stun.chat.bilibili.com", 3478, false);
        addStunTarget("stun.miwifi.com", 3478, false);
        addStunTarget("121.40.61.194", 443, false);
        addStunTarget(stunHost, stunPort, stunPort != 19302);
        addStunTarget("121.40.61.194", 19302, false);
        addStunTarget("121.40.61.194", 3478, false);
        addStunTarget("stun.hitv.com", 3478, false);
        addStunTarget("stun.qq.com", 3478, false);
        addStunTarget("stun.cloudflare.com", 3478, false);
        addStunTarget("fwa.lifesizecloud.com", 3478, false);
        addStunTarget("stun.nextcloud.com", 443, false);
        addStunTarget("stun.l.google.com", 19302, false);

        const uint64_t reqId = NowMicros();
        uint8_t osmReq[16]{};
        std::memcpy(osmReq, proto::kMagic, 4);
        osmReq[4] = 1;
        osmReq[5] = static_cast<uint8_t>(proto::WireMsgType::StunReq);
        std::memcpy(osmReq + 8, &reqId, 8);

        auto buildRfcRequest = [&](uint8_t targetIdx, uint8_t probeKind, std::vector<uint8_t>& outBuf)
        {
            const bool hasChangeReq = (probeKind == 1 || probeKind == 2);
            outBuf.assign(hasChangeReq ? 28 : 20, 0);
            outBuf[0] = 0x00;
            outBuf[1] = 0x01;
            outBuf[2] = 0x00;
            outBuf[3] = hasChangeReq ? 0x08 : 0x00;
            outBuf[4] = 0x21;
            outBuf[5] = 0x12;
            outBuf[6] = 0xA4;
            outBuf[7] = 0x42;
            std::memcpy(outBuf.data() + 8, &reqId, 8);
            outBuf[16] = targetIdx;
            outBuf[17] = probeKind;
            outBuf[18] = m_NoncePrefix[0];
            outBuf[19] = m_NoncePrefix[1];
            if (hasChangeReq)
            {
                outBuf[20] = 0x00;
                outBuf[21] = 0x03; // CHANGE-REQUEST
                outBuf[22] = 0x00;
                outBuf[23] = 0x04;
                outBuf[27] = (probeKind == 2) ? 0x06 : 0x02;
            }
        };

        auto parseStunResp = [&](const uint8_t* resp, ssize_t n, uint16_t& outPort,
                                 uint8_t outIp[4], int& outTargetIdx, uint8_t& outProbeKind) -> bool
        {
            outPort = 0;
            outTargetIdx = -1;
            outProbeKind = 0;
            if (n >= 24 && std::memcmp(resp, proto::kMagic, 4) == 0 &&
                resp[5] == static_cast<uint8_t>(proto::WireMsgType::StunResp) &&
                std::memcmp(resp + 8, &reqId, 8) == 0)
            {
                outPort = ReadBE16(resp + 20);
                std::memcpy(outIp, resp + 16, 4);
                return outPort > 0;
            }
            if (n >= 20 && resp[0] == 0x01 && resp[1] == 0x01 &&
                resp[4] == 0x21 && resp[5] == 0x12 && resp[6] == 0xA4 && resp[7] == 0x42 &&
                std::memcmp(resp + 8, &reqId, 8) == 0 &&
                resp[18] == m_NoncePrefix[0] && resp[19] == m_NoncePrefix[1])
            {
                outTargetIdx = static_cast<int>(resp[16]);
                outProbeKind = resp[17];
                uint16_t attrTotal = ReadBE16(resp + 2);
                int pos = 20;
                int limit = std::min(static_cast<int>(n), 20 + static_cast<int>(attrTotal));
                while (pos + 4 <= limit)
                {
                    uint16_t attrType = ReadBE16(resp + pos);
                    uint16_t attrLen = ReadBE16(resp + pos + 2);
                    const uint8_t* val = resp + pos + 4;
                    if (pos + 4 + attrLen > limit) break;
                    if (attrType == 0x0020 && attrLen >= 8 && val[1] == 0x01)
                    {
                        outPort = static_cast<uint16_t>(ReadBE16(val + 2) ^ 0x2112U);
                        outIp[0] = val[4] ^ 0x21;
                        outIp[1] = val[5] ^ 0x12;
                        outIp[2] = val[6] ^ 0xA4;
                        outIp[3] = val[7] ^ 0x42;
                        break;
                    }
                    if (attrType == 0x0001 && attrLen >= 8 && val[1] == 0x01 && outPort == 0)
                    {
                        outPort = ReadBE16(val + 2);
                        std::memcpy(outIp, val + 4, 4);
                    }
                    pos += 4 + ((attrLen + 3) & ~3);
                }
                return outPort > 0;
            }
            return false;
        };

        int nextSendSeq = 0;
        std::vector<natpunch::StunObservation> natObs;
        std::vector<sockaddr_in> responsiveServers;
        bool ipChangedReply = false;
        bool portChangedReply = false;

        auto ensureResolved = [&](size_t idx) -> bool
        {
            if (idx >= stunTargets.size()) return false;
            auto& t = stunTargets[idx];
            if (t.resolved) return true;
            if (!ResolveIPv4(t.host.c_str(), t.port, t.addr4)) return false;
            for (size_t j = 0; j < stunTargets.size(); ++j)
            {
                if (j == idx || !stunTargets[j].resolved) continue;
                if (stunTargets[j].port == t.port &&
                    stunTargets[j].addr4.sin_addr.s_addr == t.addr4.sin_addr.s_addr)
                {
                    return false;
                }
            }
            t.resolved = true;
            if (!m_HasStunKeepaliveAddr)
            {
                m_StunKeepaliveAddr = t.addr4;
                m_HasStunKeepaliveAddr = true;
            }
            return true;
        };

        auto sendStunTo = [&](size_t idx, uint8_t probeKind = 0)
        {
            if (idx >= stunTargets.size() || !stunTargets[idx].resolved) return;
            auto& target = stunTargets[idx];
            if (probeKind == 0 && target.sendSeq < 0) target.sendSeq = nextSendSeq++;
            sockaddr_storage stunSs{};
            std::memcpy(&stunSs, &target.addr4, sizeof(sockaddr_in));
            std::vector<uint8_t> rfcReq;
            buildRfcRequest(static_cast<uint8_t>(idx), probeKind, rfcReq);
            if (RawSendTo(m_Sock4, stunSs, sizeof(sockaddr_in), rfcReq.data(), rfcReq.size()))
            {
                target.sentFilterProbes |= probeKind;
            }
            if (probeKind == 0 && target.tryBothFormats)
            {
                RawSendTo(m_Sock4, stunSs, sizeof(sockaddr_in), osmReq, sizeof(osmReq));
            }
        };

        auto hasDiversePortsInObs = [&]() -> bool
        {
            if (natObs.size() < 2) return false;
            const uint16_t firstPort = natObs.front().serverPort;
            for (const auto& ob : natObs)
            {
                if (ob.serverPort != 0 && firstPort != 0 && ob.serverPort != firstPort) return true;
            }
            return false;
        };

        auto hasDiversePortsSent = [&]() -> bool
        {
            uint16_t firstPort = 0;
            for (const auto& t : stunTargets)
            {
                if (t.sendSeq < 0 || t.port == 0) continue;
                if (firstPort == 0) firstPort = t.port;
                else if (t.port != firstPort) return true;
            }
            return false;
        };

        auto waitStunReply = [&](uint64_t waitDeadlineMs, size_t wantObs, bool stopOnCone, bool stopOnIpChange = false)
        {
            const bool waitForCrossPortSym = stopOnCone && hasDiversePortsSent();
            while (true)
            {
                if (stopOnIpChange && ipChangedReply) break;
                if (!stopOnIpChange)
                {
                    if (stopOnCone && natObs.size() >= 2 &&
                        natpunch::ClassifyNat(natObs).kind == natpunch::NatKind::Cone)
                    {
                        break;
                    }
                    const bool needCrossPort = waitForCrossPortSym && !hasDiversePortsInObs() &&
                        natObs.size() >= 2 &&
                        natpunch::ClassifyNat(natObs).kind == natpunch::NatKind::SymEasy;
                    if (natObs.size() >= wantObs && !needCrossPort)
                    {
                        break;
                    }
                }
                uint64_t nowMs = NowMillis();
                if (nowMs >= waitDeadlineMs) break;
                int remMs = static_cast<int>(waitDeadlineMs - nowMs);
                if (remMs <= 0) break;
                pollfd pfd{m_Sock4, POLLIN, 0};
                if (::poll(&pfd, 1, remMs) <= 0) break;

                uint8_t resp[256]{};
                sockaddr_in from{};
                socklen_t fromLen = sizeof(from);
                ssize_t n = ::recvfrom(m_Sock4, resp, sizeof(resp), 0,
                                       reinterpret_cast<sockaddr*>(&from), &fromLen);
                if (n <= 0) continue;

                uint16_t mappedPort = 0;
                uint8_t mappedIp[4]{};
                int targetIdx = -1;
                uint8_t probeKind = 0;
                if (!parseStunResp(resp, n, mappedPort, mappedIp, targetIdx, probeKind)) continue;

                const StunTarget* source = nullptr;
                if (targetIdx >= 0)
                {
                    if (static_cast<size_t>(targetIdx) >= stunTargets.size() ||
                        stunTargets[targetIdx].sendSeq < 0) continue;
                    source = &stunTargets[targetIdx];
                }
                else
                {
                    for (const auto& t : stunTargets)
                    {
                        if (t.sendSeq >= 0 && t.addr4.sin_addr.s_addr == from.sin_addr.s_addr &&
                            t.addr4.sin_port == from.sin_port)
                        {
                            source = &t;
                            break;
                        }
                    }
                }
                if (!source) continue;

                const bool ipChanged = from.sin_addr.s_addr != source->addr4.sin_addr.s_addr;
                const bool portChanged = from.sin_port != source->addr4.sin_port;
                if (probeKind != 0)
                {
                    if ((source->sentFilterProbes & probeKind) == 0 || !portChanged) continue;
                    if (probeKind == 1 && !ipChanged) portChangedReply = true;
                    if (probeKind == 2 && ipChanged) ipChangedReply = true;
                    continue;
                }
                if (ipChanged || portChanged) continue;

                sockaddr_in mapped4{};
                mapped4.sin_family = AF_INET;
                std::memcpy(&mapped4.sin_addr, mappedIp, 4);
                mapped4.sin_port = htons(mappedPort);

                natpunch::StunObservation ob;
                ob.serverIp = ntohl(source->addr4.sin_addr.s_addr);
                ob.serverPort = source->port;
                ob.mappedIp = ntohl(mapped4.sin_addr.s_addr);
                ob.mappedPort = mappedPort;
                ob.sendSeq = source->sendSeq;

                bool seenServer = false;
                for (const auto& prev : natObs)
                {
                    if (prev.serverIp == ob.serverIp && prev.serverPort == ob.serverPort)
                    {
                        seenServer = true;
                        break;
                    }
                }
                if (!seenServer)
                {
                    natObs.push_back(ob);
                    responsiveServers.push_back(source->addr4);
                }
            }
        };

        const uint64_t totalStunDeadline = NowMillis() + 1800ULL;
        size_t wave0Sent = 0;
        for (size_t i = 0; i < stunTargets.size() && wave0Sent < 6 && NowMillis() < totalStunDeadline; ++i)
        {
            if (ensureResolved(i))
            {
                sendStunTo(i, 0);
                ++wave0Sent;
            }
        }
        if (wave0Sent > 0)
        {
            waitStunReply(std::min<uint64_t>(NowMillis() + 550ULL, totalStunDeadline), 3, true);
        }

        const bool needCrossPortVerify =
            hasDiversePortsSent() && !hasDiversePortsInObs() &&
            natObs.size() >= 2 && natpunch::ClassifyNat(natObs).kind == natpunch::NatKind::SymEasy;
        if ((natObs.size() < 3 || needCrossPortVerify) &&
            !(natObs.size() >= 2 && natpunch::ClassifyNat(natObs).kind == natpunch::NatKind::Cone) &&
            NowMillis() < totalStunDeadline)
        {
            for (size_t i = 0; i < stunTargets.size() && NowMillis() < totalStunDeadline; ++i)
            {
                if (!ensureResolved(i)) continue;
                const bool answered = std::any_of(natObs.begin(), natObs.end(),
                    [&](const natpunch::StunObservation& o) { return o.sendSeq == stunTargets[i].sendSeq; });
                if (!answered) sendStunTo(i, 0);
            }
            const uint64_t wave1End = needCrossPortVerify
                                          ? std::min<uint64_t>(NowMillis() + 550ULL, totalStunDeadline)
                                          : totalStunDeadline;
            waitStunReply(wave1End, needCrossPortVerify ? natObs.size() + 1 : 4, true);
        }

        if (!natObs.empty())
        {
            natpunch::NatInfo prelim = natpunch::ClassifyNat(natObs);
            uint16_t extraBindPort = 0;
            uint16_t extraLocalPort = 0;

            if (natObs.size() >= 2 &&
                (prelim.kind == natpunch::NatKind::SymEasy || prelim.kind == natpunch::NatKind::SymHard) &&
                prelim.publicIp != 0)
            {
                size_t cntOnIp = 0;
                sockaddr_in probeSrv{};
                bool hasProbeSrv = false;
                for (size_t i = 0; i < natObs.size(); ++i)
                {
                    if (natObs[i].mappedIp == prelim.publicIp) ++cntOnIp;
                    if (!hasProbeSrv && i < responsiveServers.size())
                    {
                        probeSrv = responsiveServers[i];
                        if (natObs[i].mappedIp == prelim.publicIp) hasProbeSrv = true;
                    }
                }
                if (!hasProbeSrv && !responsiveServers.empty())
                {
                    probeSrv = responsiveServers.front();
                    hasProbeSrv = true;
                }
                if ((cntOnIp >= 2 || natObs.size() >= 2) && hasProbeSrv)
                {
                    int extraSock = OpenExtraPunchSocket();
                    if (extraSock >= 0)
                    {
                        sockaddr_in exLocal{};
                        socklen_t exLocalLen = sizeof(exLocal);
                        if (::getsockname(extraSock, reinterpret_cast<sockaddr*>(&exLocal), &exLocalLen) == 0)
                        {
                            extraLocalPort = ntohs(exLocal.sin_port);
                        }
                        std::vector<uint8_t> extraReq;
                        buildRfcRequest(0xFE, 0, extraReq);
                        sockaddr_storage ss{};
                        std::memcpy(&ss, &probeSrv, sizeof(sockaddr_in));
                        RawSendTo(extraSock, ss, sizeof(sockaddr_in), extraReq.data(), extraReq.size());

                        const uint64_t exDeadline = NowMillis() + 180ULL;
                        for (;;)
                        {
                            const uint64_t now = NowMillis();
                            if (now >= exDeadline) break;
                            const int rem = static_cast<int>(exDeadline - now);
                            pollfd epfd{extraSock, POLLIN, 0};
                            if (::poll(&epfd, 1, rem) <= 0) break;
                            uint8_t resp[256]{};
                            sockaddr_in from{};
                            socklen_t fromLen = sizeof(from);
                            ssize_t n = ::recvfrom(extraSock, resp, sizeof(resp), 0,
                                                   reinterpret_cast<sockaddr*>(&from), &fromLen);
                            if (n <= 0 || from.sin_addr.s_addr != probeSrv.sin_addr.s_addr ||
                                from.sin_port != probeSrv.sin_port) continue;
                            uint16_t mp = 0;
                            uint8_t mip[4]{};
                            int tidx = -1;
                            uint8_t pkind = 0;
                            if (parseStunResp(resp, n, mp, mip, tidx, pkind) && tidx == 0xFE && pkind == 0)
                            {
                                sockaddr_in m4{};
                                std::memcpy(&m4.sin_addr, mip, 4);
                                if (ntohl(m4.sin_addr.s_addr) == prelim.publicIp) extraBindPort = mp;
                                break;
                            }
                        }
                        ::close(extraSock);
                    }
                }
            }
            else if (prelim.kind == natpunch::NatKind::Cone)
            {
                size_t sentFilter = 0;
                for (size_t i = 0; i < stunTargets.size() && sentFilter < 2; ++i)
                {
                    if (stunTargets[i].sendSeq < 0) continue;
                    const bool answered = std::any_of(natObs.begin(), natObs.end(),
                        [&](const natpunch::StunObservation& o) { return o.sendSeq == stunTargets[i].sendSeq; });
                    if (!answered) continue;
                    sendStunTo(i, 2);
                    sendStunTo(i, 1);
                    ++sentFilter;
                }
                if (sentFilter > 0)
                {
                    waitStunReply(NowMillis() + 110ULL, natObs.size() + 1, false, true);
                }
            }

            m_LocalNat = natpunch::ClassifyNat(natObs, extraBindPort, m_LocalPort4, extraLocalPort);
            if (m_LocalNat.kind == natpunch::NatKind::Cone)
            {
                if (ipChangedReply) m_LocalNat.filtering = natpunch::NatFiltering::FullCone;
                else if (portChangedReply) m_LocalNat.filtering = natpunch::NatFiltering::RestrictedCone;
                else m_LocalNat.filtering = natpunch::NatFiltering::PortRestricted;
            }

            uint16_t primarySrflxPort = 0;
            auto emitSrflx = [&](uint32_t hostIp, uint16_t port) -> bool
            {
                if (!natpunch::IsValidStunMappedIPv4(hostIp) || port == 0) return false;
                sockaddr_in mapped4{};
                mapped4.sin_family = AF_INET;
                mapped4.sin_addr.s_addr = htonl(hostIp);
                mapped4.sin_port = htons(port);
                CandidateEndpoint srflx;
                std::memcpy(&srflx.addr, &mapped4, sizeof(sockaddr_in));
                srflx.addrLen = sizeof(sockaddr_in);
                srflx.type = "srflx";
                srflx.tier = 3;
                if (!appendUnique(stunCandidates, srflx)) return false;
                if (std::find(m_LocalPublicIps.begin(), m_LocalPublicIps.end(), hostIp) == m_LocalPublicIps.end())
                {
                    m_LocalPublicIps.push_back(hostIp);
                }
                return true;
            };

            int earliestSeq = 0x7fffffff;
            for (size_t i = 0; i < natObs.size(); ++i)
            {
                const auto& ob = natObs[i];
                if (ob.mappedIp == m_LocalNat.publicIp && ob.sendSeq < earliestSeq)
                {
                    earliestSeq = ob.sendSeq;
                    primarySrflxPort = ob.mappedPort;
                    if (i < responsiveServers.size())
                    {
                        m_StunKeepaliveAddr = responsiveServers[i];
                        m_HasStunKeepaliveAddr = true;
                    }
                }
            }
            if (primarySrflxPort == 0) primarySrflxPort = natObs.front().mappedPort;
            emitSrflx(m_LocalNat.publicIp, primarySrflxPort);

            const std::string natType = natpunch::EncodeNatType(m_LocalNat);
            const bool wideSymHard = (m_LocalNat.kind == natpunch::NatKind::SymHard && m_LocalNat.portSpan > 4096);
            const uint16_t natPort = natpunch::NatCandidatePort(natObs, primarySrflxPort, m_LocalNat.publicIp,
                                                                wideSymHard ? 0 : m_LocalNat.basePort, wideSymHard);
            if (!natType.empty() && natPort != 0 &&
                natpunch::ClassifyIPv4(m_LocalNat.publicIp) == natpunch::IPv4Class::Public)
            {
                sockaddr_in nat4{};
                nat4.sin_family = AF_INET;
                nat4.sin_addr.s_addr = htonl(m_LocalNat.publicIp);
                nat4.sin_port = htons(natPort);
                CandidateEndpoint natCand;
                std::memcpy(&natCand.addr, &nat4, sizeof(sockaddr_in));
                natCand.addrLen = sizeof(sockaddr_in);
                natCand.type = natType;
                natCand.tier = 3;
                stunCandidates.push_back(natCand);
            }

            int extraPubCount = 0;
            for (const auto& ob : natObs)
            {
                if (ob.mappedIp != m_LocalNat.publicIp && emitSrflx(ob.mappedIp, ob.mappedPort))
                {
                    if (++extraPubCount >= 2) break;
                }
            }

            LOGI("NAT type %s (filtering=%s, delta=%d, base=%u, extraBind=%u, %zu STUN servers answered)",
                 natpunch::NatKindName(m_LocalNat.kind), natpunch::NatFilteringName(m_LocalNat.filtering),
                 m_LocalNat.delta, m_LocalNat.basePort, extraBindPort, natObs.size());
        }

        if (upnpThread.joinable()) upnpThread.join();
        if (upnpResult.mapped && upnpResult.externalPort > 0)
        {
            m_PortMap = upnpResult;
            const bool gatewayReportedPublic =
                upnpResult.externalIpHost != 0 &&
                natpunch::ClassifyIPv4(upnpResult.externalIpHost) == natpunch::IPv4Class::Public;
            const bool matchesStunPublic =
                gatewayReportedPublic &&
                (m_LocalNat.publicIp == 0 || m_LocalNat.publicIp == upnpResult.externalIpHost);
            if (matchesStunPublic)
            {
                sockaddr_in pubSa{};
                pubSa.sin_family = AF_INET;
                pubSa.sin_addr.s_addr = htonl(upnpResult.externalIpHost);
                pubSa.sin_port = htons(upnpResult.externalPort);
                CandidateEndpoint pubEp;
                std::memcpy(&pubEp.addr, &pubSa, sizeof(sockaddr_in));
                pubEp.addrLen = sizeof(sockaddr_in);
                pubEp.type = "pub4";
                pubEp.tier = 3;
                appendUnique(directPub4, pubEp);
                if (std::find(m_LocalPublicIps.begin(), m_LocalPublicIps.end(), upnpResult.externalIpHost) == m_LocalPublicIps.end())
                {
                    m_LocalPublicIps.push_back(upnpResult.externalIpHost);
                }
                m_LocalNat.kind = natpunch::NatKind::Cone;
                m_LocalNat.filtering = natpunch::NatFiltering::FullCone;
                m_LocalNat.delta = 0;
                m_LocalNat.publicIp = upnpResult.externalIpHost;
                m_LocalNat.basePort = upnpResult.externalPort;
                m_LocalNat.portPreserving = false;
                stunCandidates.erase(
                    std::remove_if(stunCandidates.begin(), stunCandidates.end(),
                                   [](const CandidateEndpoint& c)
                                   {
                                       return c.type.rfind(natpunch::kNatTypePrefix, 0) == 0;
                                   }),
                    stunCandidates.end());
                LOGI("%s mapped UDP %u -> %s (promoted local NAT to FullCone)",
                     upnpResult.viaNatPmp ? "NAT-PMP" : "UPnP IGD",
                     m_LocalPort4, SockAddrToString(pubEp.addr).c_str());
            }
        }
        }

        std::vector<CandidateEndpoint> candidates;
        for (const auto& c : primaryLan4) appendUnique(candidates, c);
        for (const auto& c : directPub4) appendUnique(candidates, c);
        for (const auto& c : stunCandidates) appendUnique(candidates, c);
        for (const auto& c : pub6List) appendUnique(candidates, c);
        for (const auto& c : vpnList) appendUnique(candidates, c);

        // Windows always advertises a loopback candidate so same-machine /
        // emulator peers can hole-punch without NAT. Omitting it made the
        // Android client unreachable from a host running on the same box.
        {
            CandidateEndpoint loopback;
            sockaddr_in lb4{};
            lb4.sin_family = AF_INET;
            inet_pton(AF_INET, "127.0.0.1", &lb4.sin_addr);
            lb4.sin_port = htons(m_LocalPort4);
            std::memcpy(&loopback.addr, &lb4, sizeof(sockaddr_in));
            loopback.addrLen = sizeof(sockaddr_in);
            loopback.type = "loopback";
            loopback.tier = 1;
            appendUnique(candidates, loopback);
        }

        outCandidatesJson = BuildCandidatesJson(candidates);
        LOGI("UDP bound (v4=%u, v6=%u), candidates=%s", m_LocalPort4, m_LocalPort6, outCandidatesJson.c_str());
        return true;
    }

    std::string MobileTransport::SockAddrToString(const sockaddr_storage& ss)
    {
        char ip[INET6_ADDRSTRLEN]{};
        if (ss.ss_family == AF_INET)
        {
            const auto* sa4 = reinterpret_cast<const sockaddr_in*>(&ss);
            inet_ntop(AF_INET, &sa4->sin_addr, ip, sizeof(ip));
            return std::string(ip) + ":" + std::to_string(ntohs(sa4->sin_port));
        }
        if (ss.ss_family == AF_INET6)
        {
            const auto* sa6 = reinterpret_cast<const sockaddr_in6*>(&ss);
            inet_ntop(AF_INET6, &sa6->sin6_addr, ip, sizeof(ip));
            return "[" + std::string(ip) + "]:" + std::to_string(ntohs(sa6->sin6_port));
        }
        return {};
    }

    std::string MobileTransport::BuildCandidatesJson(const std::vector<CandidateEndpoint>& list)
    {
        std::ostringstream oss;
        oss << "[";
        for (size_t i = 0; i < list.size(); ++i)
        {
            if (i > 0) oss << ",";
            char ip[INET6_ADDRSTRLEN]{};
            uint16_t port = 0;
            if (list[i].addr.ss_family == AF_INET)
            {
                const auto* sa4 = reinterpret_cast<const sockaddr_in*>(&list[i].addr);
                inet_ntop(AF_INET, &sa4->sin_addr, ip, sizeof(ip));
                port = ntohs(sa4->sin_port);
            }
            else if (list[i].addr.ss_family == AF_INET6)
            {
                const auto* sa6 = reinterpret_cast<const sockaddr_in6*>(&list[i].addr);
                inet_ntop(AF_INET6, &sa6->sin6_addr, ip, sizeof(ip));
                port = ntohs(sa6->sin6_port);
            }
            oss << "{\"ip\":\"" << ip << "\",\"port\":" << port << ",\"type\":\"" << list[i].type << "\"}";
        }
        oss << "]";
        return oss.str();
    }

    std::vector<CandidateEndpoint> MobileTransport::ParseCandidatesJson(const char* jsonStr)
    {
        std::vector<CandidateEndpoint> result;
        if (!jsonStr) return result;
        std::string s(jsonStr);
        std::regex objRegex(R"(\{[^}]*\})");
        std::regex ipRegex("\"ip\"\\s*:\\s*\"([^\"]+)\"");
        std::regex portRegex("\"port\"\\s*:\\s*(\\d+)");
        std::regex typeRegex("\"type\"\\s*:\\s*\"([^\"]+)\"");

        for (std::sregex_iterator it(s.begin(), s.end(), objRegex), end; it != end; ++it)
        {
            std::string obj = it->str();
            std::smatch mIp, mPort, mType;
            if (!std::regex_search(obj, mIp, ipRegex) || !std::regex_search(obj, mPort, portRegex))
                continue;
            std::string ipStr = mIp[1].str();
            int portVal = std::atoi(mPort[1].str().c_str());
            if (portVal <= 0 || portVal > 65535) continue;
            std::string typeStr = std::regex_search(obj, mType, typeRegex) ? mType[1].str() : "";

            sockaddr_in sa4{};
            if (inet_pton(AF_INET, ipStr.c_str(), &sa4.sin_addr) == 1)
            {
                uint32_t ipHost = ntohl(sa4.sin_addr.s_addr);
                const natpunch::IPv4Class cls = natpunch::ClassifyIPv4(ipHost);
                std::string resolvedType =
                    typeStr.empty() ? (cls == natpunch::IPv4Class::Lan ? "lan4" : "srflx") : typeStr;
                int tier = 0;
                if (!natpunch::ClassifyPeerIPv4Candidate(ipHost, resolvedType, tier)) continue;
                sa4.sin_family = AF_INET;
                sa4.sin_port = htons(static_cast<uint16_t>(portVal));
                CandidateEndpoint ep;
                std::memcpy(&ep.addr, &sa4, sizeof(sockaddr_in));
                ep.addrLen = sizeof(sockaddr_in);
                ep.type = resolvedType;
                ep.tier = tier;
                result.push_back(ep);
                continue;
            }

            sockaddr_in6 sa6{};
            if (inet_pton(AF_INET6, ipStr.c_str(), &sa6.sin6_addr) == 1)
            {
                const char* resolvedType = nullptr;
                int tier = 0;
                if (!natpunch::ClassifyPeerIPv6Candidate(sa6.sin6_addr.s6_addr, typeStr, resolvedType, tier)) continue;
                sa6.sin6_family = AF_INET6;
                sa6.sin6_port = htons(static_cast<uint16_t>(portVal));
                CandidateEndpoint ep;
                std::memcpy(&ep.addr, &sa6, sizeof(sockaddr_in6));
                ep.addrLen = sizeof(sockaddr_in6);
                ep.type = resolvedType;
                ep.tier = tier;
                result.push_back(ep);
            }
        }
        return result;
    }

    bool MobileTransport::ConnectPeerP2P(
        const uint8_t sessionToken[16],
        const char* peerCandidatesJson,
        int32_t punchTimeoutMs,
        int32_t& outTransportRoute,
        std::string& outActiveEndpoint)
    {
        if (m_Sock4 < 0 || !sessionToken) return false;
        const int32_t attempt = ++m_PunchAttemptCount;
        std::memcpy(m_SessionToken, sessionToken, 16);
        outTransportRoute = 0;

        auto setNonBlock = [](int s)
        {
            if (s < 0) return;
            int f = fcntl(s, F_GETFL, 0);
            if (f >= 0) fcntl(s, F_SETFL, f | O_NONBLOCK);
        };
        setNonBlock(m_Sock4);
        setNonBlock(m_Sock6);

        auto peerCandidates = ParseCandidatesJson(peerCandidatesJson);
        peerCandidates.erase(
            std::remove_if(peerCandidates.begin(), peerCandidates.end(), [this](const CandidateEndpoint& c)
            {
                return !IsTierAllowed(c.tier);
            }),
            peerCandidates.end());
        if (peerCandidates.empty())
        {
            LOGW("No valid peer candidates for direct P2P");
            return false;
        }

        if (attempt >= 2)
        {
            std::vector<CandidateEndpoint> expanded;
            for (const auto& c : peerCandidates)
            {
                if (c.tier != 3 || c.addr.ss_family != AF_INET) continue;
                const auto* baseSa = reinterpret_cast<const sockaddr_in*>(&c.addr);
                const int basePort = ntohs(baseSa->sin_port);
                static constexpr int kOffsets[] = {-1, 1, 2};
                for (int off : kOffsets)
                {
                    int p = basePort + off;
                    if (p <= 0 || p > 65535) continue;
                    CandidateEndpoint extra = c;
                    reinterpret_cast<sockaddr_in*>(&extra.addr)->sin_port = htons(static_cast<uint16_t>(p));
                    bool exists = false;
                    for (const auto& cur : peerCandidates)
                    {
                        if (IsSameAddr(cur.addr, extra.addr))
                        {
                            exists = true;
                            break;
                        }
                    }
                    if (!exists)
                    {
                        for (const auto& cur : expanded)
                        {
                            if (IsSameAddr(cur.addr, extra.addr))
                            {
                                exists = true;
                                break;
                            }
                        }
                    }
                    if (!exists) expanded.push_back(extra);
                }
            }
            for (auto& ex : expanded)
            {
                peerCandidates.push_back(std::move(ex));
            }
        }

        bool hasRealLan = false;
        bool hasTier2 = false;
        std::vector<CandidateEndpoint> peerPublicEps;
        std::vector<uint32_t> peerLanIps;
        std::vector<uint32_t> peerPublicIps;
        for (const auto& c : peerCandidates)
        {
            if (c.tier == 1 && c.type != "loopback")
            {
                hasRealLan = true;
                if (c.addr.ss_family == AF_INET)
                {
                    peerLanIps.push_back(ntohl(reinterpret_cast<const sockaddr_in*>(&c.addr)->sin_addr.s_addr));
                }
            }
            else if (c.tier == 2 && m_Sock6 >= 0)
            {
                hasTier2 = true;
            }
            else if (c.tier == 3 && c.addr.ss_family == AF_INET)
            {
                peerPublicEps.push_back(c);
                const uint32_t pubHost = ntohl(reinterpret_cast<const sockaddr_in*>(&c.addr)->sin_addr.s_addr);
                if (std::find(peerPublicIps.begin(), peerPublicIps.end(), pubHost) == peerPublicIps.end())
                {
                    peerPublicIps.push_back(pubHost);
                }
            }
        }

        natpunch::NatKind peerNat = natpunch::NatKind::Unknown;
        int peerNatDelta = 0;
        bool peerPortPreserving = false;
        uint16_t peerNatPort = 0;
        uint16_t peerSrflxPort = 0;
        uint32_t peerPublicIp = 0; // network byte order
        for (const auto& c : peerCandidates)
        {
            if (c.addr.ss_family != AF_INET || c.tier != 3) continue;
            const auto* sa = reinterpret_cast<const sockaddr_in*>(&c.addr);
            if (natpunch::DecodeNatType(c.type, peerNat, peerNatDelta, &peerPortPreserving))
            {
                peerNatPort = ntohs(sa->sin_port);
                peerPublicIp = sa->sin_addr.s_addr;
                break;
            }
        }
        for (const auto& c : peerCandidates)
        {
            if (c.addr.ss_family != AF_INET || c.tier != 3) continue;
            const auto* sa = reinterpret_cast<const sockaddr_in*>(&c.addr);
            if (peerPublicIp == 0) peerPublicIp = sa->sin_addr.s_addr;
            if (sa->sin_addr.s_addr == peerPublicIp && peerSrflxPort == 0 &&
                c.type.rfind(natpunch::kNatTypePrefix, 0) != 0)
            {
                peerSrflxPort = ntohs(sa->sin_port);
            }
        }

        bool samePublicIp = false;
        for (uint32_t lp : m_LocalPublicIps)
        {
            if (std::find(peerPublicIps.begin(), peerPublicIps.end(), lp) != peerPublicIps.end())
            {
                samePublicIp = true;
                break;
            }
        }
        const bool knownDifferentPublicIp = !m_LocalPublicIps.empty() && !peerPublicIps.empty() && !samePublicIp;
        bool sameLanSubnet = false;
        for (uint32_t llan : m_LocalLanIps)
        {
            for (uint32_t planIp : peerLanIps)
            {
                if (natpunch::IsSameSubnet24(llan, planIp))
                {
                    sameLanSubnet = true;
                    break;
                }
            }
            if (sameLanSubnet) break;
        }
        const bool serverSamePublic = m_ServerSamePublicNet.load(std::memory_order_acquire);
        const bool likelySameLan =
            serverSamePublic ||
            samePublicIp ||
            (sameLanSubnet && !knownDifferentPublicIp);

        if (attempt == 1)
        {
            const int32_t syncDelayMs = m_PunchDelayMs.exchange(0, std::memory_order_acq_rel);
            if (syncDelayMs > 0)
            {
                const uint64_t waitEnd = NowMillis() + static_cast<uint64_t>(syncDelayMs);
                while (!m_Closed.load(std::memory_order_acquire) && !IsHostCancelled())
                {
                    const uint64_t cur = NowMillis();
                    if (cur >= waitEnd) break;
                    const uint64_t stepMs = std::min<uint64_t>(10ULL, waitEnd - cur);
                    std::this_thread::sleep_for(std::chrono::milliseconds(stepMs));
                }
                if (m_Closed.load(std::memory_order_acquire) || IsHostCancelled()) return false;
            }
        }

        const uint64_t tStart = NowMillis();
        const int requestedPunchTimeoutMs = punchTimeoutMs;
        natpunch::PunchBudgetProfile budgetProfile = natpunch::GetEffectivePunchProfile(tStart);
        natpunch::PunchPlan plan{};
        int sweepBudget = 0;
        bool hasWifiOrWiredV6 = false;
        for (const auto& bv : m_ExtraV6Socks)
        {
            if (bv.sock >= 0 && !bv.isCellular)
            {
                hasWifiOrWiredV6 = true;
                break;
            }
        }
        const bool hasNonCellularNet = hasWifiOrWiredV6 || m_HasWifiOrWiredNet || !m_LocalLanIps.empty();
        constexpr uint64_t kCellularV6DelayMs = 350ULL;
        auto isCellularV6Sock = [&](int s) -> bool
        {
            for (const auto& bv : m_ExtraV6Socks)
            {
                if (bv.sock == s) return bv.isCellular;
            }
            return false;
        };

        const int32_t lanRank = RankForTier(1);
        const int32_t v6Rank = RankForTier(2);
        const int32_t v4Rank = RankForTier(3);
        const int32_t cellularV6Rank = std::max(lanRank, std::max(v6Rank, v4Rank)) + 10;
        auto EffectiveRank = [&](int tier, bool isCellular) -> int32_t
        {
            if (isCellular && hasNonCellularNet && tier == 2) return cellularV6Rank;
            return RankForTier(tier);
        };

        const bool lanPreferredOverOthers =
            IsTierAllowed(1) && hasRealLan && (lanRank < v6Rank) && (lanRank < v4Rank);
        const bool v6PreferredOverV4 =
            IsTierAllowed(2) && hasTier2 && (hasWifiOrWiredV6 || (!hasNonCellularNet && m_HasPublicV6)) &&
            (v6Rank < v4Rank);
        uint64_t tStartNonLan = (likelySameLan && lanPreferredOverOthers) ? 220ULL : 0ULL;
        int tStartPlan = (likelySameLan && lanPreferredOverOthers) ? 380 : (v6PreferredOverV4 ? 100 : 0);
        uint64_t sweepStart = 0;
        uint64_t probeDeadline = tStart + static_cast<uint64_t>(std::max(500, punchTimeoutMs));
        uint64_t deadline = probeDeadline;

        auto recomputePlan = [&](bool fromTrickle)
        {
            const uint16_t effectivePeerBase = peerNatPort != 0 ? peerNatPort : peerSrflxPort;
            const uint16_t effectivePeerAlt =
                (peerSrflxPort != 0 && peerSrflxPort != effectivePeerBase) ? peerSrflxPort : 0;
            plan = peerPublicIp != 0
                       ? natpunch::PlanPunch(m_LocalNat, peerNat, peerNatDelta, effectivePeerBase,
                                             effectivePeerAlt, budgetProfile, peerPortPreserving, attempt)
                       : natpunch::PunchPlan{};
            sweepBudget = natpunch::SweepPortsForAttempt(plan, attempt);
            if (!plan.IsDefault() && plan.sweepPorts && sweepBudget > 0)
            {
                const uint16_t h1 = peerSrflxPort != 0 ? peerSrflxPort : peerNatPort;
                const uint16_t h2 = (peerNatPort != 0 && peerNatPort != h1) ? peerNatPort : 0;
                const bool needFreshSweep =
                    !m_PortSweep || (!fromTrickle && attempt == 1) ||
                    m_SweepHintIp != peerPublicIp || m_SweepHintPort1 != h1 || m_SweepHintPort2 != h2;
                if (needFreshSweep)
                {
                    if (!plan.peerPorts.empty())
                    {
                        m_PortSweep = std::make_unique<natpunch::PortSweep>(h1, h2, plan.peerPorts);
                    }
                    else
                    {
                        m_PortSweep = std::make_unique<natpunch::PortSweep>(h1, h2);
                    }
                    m_SweepHintIp = peerPublicIp;
                    m_SweepHintPort1 = h1;
                    m_SweepHintPort2 = h2;
                }
            }
            sweepStart = static_cast<uint64_t>(natpunch::SweepStartMs(plan));
            punchTimeoutMs = natpunch::PunchTimeoutMs(plan, requestedPunchTimeoutMs, tStartPlan, sweepBudget);
            const uint64_t newProbeDeadline = tStart + static_cast<uint64_t>(std::max(500, punchTimeoutMs));
            if (newProbeDeadline > probeDeadline) probeDeadline = newProbeDeadline;
            if (probeDeadline > deadline) deadline = probeDeadline;
        };
        recomputePlan(false);

        uint8_t punchPkt[24]{};
        std::memcpy(punchPkt, proto::kMagic, 4);
        punchPkt[4] = proto::kVersion;
        punchPkt[5] = static_cast<uint8_t>(proto::WireMsgType::Punch);
        punchPkt[6] = static_cast<uint8_t>(m_LocalRole);
        std::memcpy(punchPkt + 8, m_SessionToken, 16);

        uint8_t punchAckPkt[24]{};
        std::memcpy(punchAckPkt, proto::kMagic, 4);
        punchAckPkt[4] = proto::kVersion;
        punchAckPkt[5] = static_cast<uint8_t>(proto::WireMsgType::PunchAck);
        punchAckPkt[6] = static_cast<uint8_t>(m_LocalRole);
        punchAckPkt[7] = 0;
        std::memcpy(punchAckPkt + 8, m_SessionToken, 16);

        uint8_t punchNomPkt[24]{};
        std::memcpy(punchNomPkt, punchAckPkt, sizeof(punchNomPkt));
        punchNomPkt[7] = natpunch::kPunchFlagNominate;

        const bool localIsSym =
            (m_LocalNat.kind == natpunch::NatKind::SymEasy || m_LocalNat.kind == natpunch::NatKind::SymHard);
        const bool isController = (m_LocalRole == proto::PeerRole::Client);

        uint64_t lastBlastMs = 0;
        uint64_t lastStunKeepaliveMs = 0;
        uint64_t lastCanaryMs = 0;
        uint32_t canarySeq = 0;
        bool canaryPending = false;
        int canaryMissed = 0;
        bool sweepCapped = false;
        int sweepTxFailCount = 0;
        uint64_t upgradeWaitDeadline = 0;
        uint64_t ackGraceDeadline = 0;
        uint64_t lastNominateMs = 0;
        bool receivedPunch = false;
        bool receivedAck = false;
        bool localNominated = false;
        bool peerNominated = false;
        bool earlyDataReady = false;
        bool planSocketsOpened = false;
        bool unknownNeighborSent = false;
        int bestTier = 99;
        bool bestIsCellular = false;
        sockaddr_storage bestPeer{};
        socklen_t bestPeerLen = 0;
        int bestSock = -1;
        uint64_t lastSprayMs = 0;
        natpunch::PredictedPortProbes predictedProbes;
        size_t predictedSocket = 0;
        int anchorWave0Count = 0;
        int anchorWave1Count = 0;
        int sweepSent = 0;
        int txFailCount = 0;
        int lastTxErr = 0;
        int lastRxErr = 0;
        std::vector<uint16_t> sweepBatch;
        std::vector<int> punchSocks;
        std::vector<pollfd> pfds;
        sockaddr_storage sprayDst{};
        auto* sprayDst4 = reinterpret_cast<sockaddr_in*>(&sprayDst);
        sprayDst4->sin_family = AF_INET;
        sprayDst4->sin_addr.s_addr = peerPublicIp;

        auto beginNomination = [&](uint64_t nowMs)
        {
            if (localNominated || bestSock < 0) return;
            localNominated = true;
            lastNominateMs = nowMs;
            for (int k = 0; k < 2; ++k)
            {
                RawSendTo(bestSock, bestPeer, bestPeerLen, punchNomPkt, sizeof(punchNomPkt));
            }
            const uint64_t confirmationLimit = probeDeadline + natpunch::kMaxWanNominationGraceMs;
            ackGraceDeadline = (std::min)(nowMs + natpunch::NominationGraceMs(bestTier, nowMs - tStart),
                                          confirmationLimit);
            if (bestTier != 1) deadline = (std::max)(deadline, ackGraceDeadline);
        };

        LOGI("Direct punch start (attempt=%d role=%d sameLan=%d local=%s/%s peer=%s mode=%s profile=%s sweepBudget=%d timeout=%dms)",
             attempt, static_cast<int>(m_LocalRole), likelySameLan ? 1 : 0,
             natpunch::NatKindName(m_LocalNat.kind), natpunch::NatFilteringName(m_LocalNat.filtering),
             natpunch::NatKindName(peerNat), natpunch::PunchModeName(plan.mode),
             natpunch::PunchBudgetProfileName(plan.profile), sweepBudget, punchTimeoutMs);

        while (!m_Closed.load(std::memory_order_acquire) && !IsHostCancelled())
        {
            uint64_t now = NowMillis();
            if (now >= deadline) break;
            if (peerNominated || earlyDataReady) break;
            if (ackGraceDeadline > 0 && now >= ackGraceDeadline) break;

            if (m_HasTrickleCandidates.exchange(false, std::memory_order_acq_rel))
            {
                std::vector<CandidateEndpoint> incoming;
                {
                    std::lock_guard<std::mutex> tlock(m_TrickleMutex);
                    incoming.swap(m_PendingTrickleCandidates);
                }
                bool natMetaChanged = false;
                for (auto& nc : incoming)
                {
                    bool exists = false;
                    for (const auto& cur : peerCandidates)
                    {
                        if (IsSameAddr(cur.addr, nc.addr) && cur.type == nc.type)
                        {
                            exists = true;
                            break;
                        }
                    }
                    if (exists) continue;
                    peerCandidates.push_back(nc);
                    if (nc.tier == 1 && nc.type != "loopback")
                    {
                        hasRealLan = true;
                        if (nc.addr.ss_family == AF_INET)
                        {
                            peerLanIps.push_back(ntohl(reinterpret_cast<const sockaddr_in*>(&nc.addr)->sin_addr.s_addr));
                        }
                    }
                    else if (nc.tier == 2 && m_Sock6 >= 0)
                    {
                        hasTier2 = true;
                    }
                    else if (nc.tier == 3 && nc.addr.ss_family == AF_INET)
                    {
                        peerPublicEps.push_back(nc);
                        const auto* sa = reinterpret_cast<const sockaddr_in*>(&nc.addr);
                        const uint32_t pubHost = ntohl(sa->sin_addr.s_addr);
                        if (std::find(peerPublicIps.begin(), peerPublicIps.end(), pubHost) == peerPublicIps.end())
                        {
                            peerPublicIps.push_back(pubHost);
                        }
                        natpunch::NatKind decKind = natpunch::NatKind::Unknown;
                        int decDelta = 0;
                        bool decPp = false;
                        if (natpunch::DecodeNatType(nc.type, decKind, decDelta, &decPp))
                        {
                            peerNat = decKind;
                            peerNatDelta = decDelta;
                            peerPortPreserving = decPp;
                            peerNatPort = ntohs(sa->sin_port);
                            peerPublicIp = sa->sin_addr.s_addr;
                            natMetaChanged = true;
                        }
                        else
                        {
                            if (peerPublicIp == 0)
                            {
                                peerPublicIp = sa->sin_addr.s_addr;
                                natMetaChanged = true;
                            }
                            if (sa->sin_addr.s_addr == peerPublicIp)
                            {
                                const uint16_t sp = ntohs(sa->sin_port);
                                if (sp != peerSrflxPort)
                                {
                                    peerSrflxPort = sp;
                                    natMetaChanged = true;
                                }
                            }
                        }
                    }
                    if (nc.addr.ss_family == AF_INET6 && m_Sock6 >= 0)
                    {
                        RawSendTo(m_Sock6, nc.addr, nc.addrLen, punchPkt, sizeof(punchPkt));
                        const uint64_t trickleElapsed = NowMillis() - tStart;
                        for (const auto& bv : m_ExtraV6Socks)
                        {
                            if (bv.isCellular && hasNonCellularNet && trickleElapsed < kCellularV6DelayMs) continue;
                            if (bv.sock >= 0) RawSendTo(bv.sock, nc.addr, nc.addrLen, punchPkt, sizeof(punchPkt));
                        }
                    }
                    else if (nc.addr.ss_family == AF_INET && m_Sock4 >= 0)
                    {
                        RawSendTo(m_Sock4, nc.addr, nc.addrLen, punchPkt, sizeof(punchPkt));
                    }
                }
                if (natMetaChanged)
                {
                    sprayDst4->sin_addr.s_addr = peerPublicIp;
                    recomputePlan(true);
                    if (planSocketsOpened && !plan.IsDefault())
                    {
                        while (static_cast<int>(m_ExtraSocks.size()) < plan.extraSockets)
                        {
                            int xs = OpenExtraPunchSocket();
                            if (xs < 0) break;
                            m_ExtraSocks.push_back(xs);
                        }
                    }
                }
            }

            if (isController && receivedAck && !localNominated &&
                upgradeWaitDeadline > 0 && now >= upgradeWaitDeadline)
            {
                beginNomination(now);
            }

            uint64_t elapsed = now - tStart;
            const uint64_t blastInterval =
                (likelySameLan && elapsed < 240ULL) ? 15ULL
                : (elapsed < 350ULL ? 25ULL : (elapsed < 1000ULL ? 45ULL : 80ULL));
            if (lastBlastMs == 0 || now - lastBlastMs >= blastInterval)
            {
                lastBlastMs = now;
                const int32_t bestEffRank = EffectiveRank(bestTier, bestIsCellular);
                for (const auto& cand : peerCandidates)
                {
                    if (!IsTierAllowed(cand.tier)) continue;
                    if (cand.tier > 1 && elapsed < tStartNonLan) continue;
                    if (cand.tier == 2 && m_Sock6 < 0) continue;
                    if (receivedAck && RankForTier(cand.tier) > bestEffRank) continue;
                    if (localNominated && cand.tier == bestTier) continue;
                    if (cand.addr.ss_family == AF_INET6)
                    {
                        if (m_Sock6 >= 0 && !RawSendTo(m_Sock6, cand.addr, cand.addrLen, punchPkt, sizeof(punchPkt)))
                        {
                            ++txFailCount;
                            if (errno != 0) lastTxErr = errno;
                        }
                        for (const auto& bv : m_ExtraV6Socks)
                        {
                            if (bv.isCellular && hasNonCellularNet && elapsed < kCellularV6DelayMs) continue;
                            if (bv.sock >= 0)
                            {
                                RawSendTo(bv.sock, cand.addr, cand.addrLen, punchPkt, sizeof(punchPkt));
                            }
                        }
                    }
                    else if (m_Sock4 >= 0 && !RawSendTo(m_Sock4, cand.addr, cand.addrLen, punchPkt, sizeof(punchPkt)))
                    {
                        ++txFailCount;
                        if (errno != 0) lastTxErr = errno;
                    }
                }
                if (IsTierAllowed(3) && plan.IsDefault() && peerNat == natpunch::NatKind::Unknown &&
                    peerPublicIp != 0 && peerSrflxPort != 0 && !receivedPunch &&
                    !unknownNeighborSent && elapsed >= tStartNonLan && (attempt >= 2 || elapsed >= 450ULL))
                {
                    unknownNeighborSent = true;
                    for (int off = 1; off <= 16; ++off)
                    {
                        for (int sgn : {1, -1})
                        {
                            const int p = static_cast<int>(peerSrflxPort) + sgn * off;
                            if (p >= 1024 && p <= 65535)
                            {
                                sprayDst4->sin_port = htons(static_cast<uint16_t>(p));
                                RawSendTo(m_Sock4, sprayDst, sizeof(sockaddr_in), punchPkt, sizeof(punchPkt));
                            }
                        }
                    }
                }
                if (m_HasStunKeepaliveAddr && !localIsSym && (attempt >= 2 || elapsed >= 450ULL) &&
                    (lastStunKeepaliveMs == 0 || now - lastStunKeepaliveMs >= 350ULL))
                {
                    lastStunKeepaliveMs = now;
                    uint8_t rfcKa[20]{};
                    rfcKa[0] = 0x00;
                    rfcKa[1] = 0x01;
                    rfcKa[4] = 0x21;
                    rfcKa[5] = 0x12;
                    rfcKa[6] = 0xA4;
                    rfcKa[7] = 0x42;
                    sockaddr_storage stunSs{};
                    std::memcpy(&stunSs, &m_StunKeepaliveAddr, sizeof(sockaddr_in));
                    RawSendTo(m_Sock4, stunSs, sizeof(sockaddr_in), rfcKa, sizeof(rfcKa));
                }
                if (receivedPunch && !localNominated && bestSock >= 0)
                {
                    RawSendTo(bestSock, bestPeer, bestPeerLen, punchAckPkt, sizeof(punchAckPkt));
                }
            }

            if (localNominated && bestSock >= 0 && now - lastNominateMs >= natpunch::NominationRetryMs(bestTier))
            {
                lastNominateMs = now;
                RawSendTo(bestSock, bestPeer, bestPeerLen, punchNomPkt, sizeof(punchNomPkt));
            }

            if (!plan.IsDefault() && !receivedAck && elapsed >= static_cast<uint64_t>(tStartPlan))
            {
                const uint64_t planElapsed = elapsed - tStartPlan;
                if (!planSocketsOpened)
                {
                    planSocketsOpened = true;
                    if (plan.useDeterministicLocalPorts)
                    {
                        const uint16_t detBase = natpunch::DeterministicPunchBasePort(m_SessionToken);
                        for (int i = 0; i < plan.extraSockets && static_cast<int>(m_ExtraSocks.size()) < plan.extraSockets; ++i)
                        {
                            int xs = OpenExtraPunchSocketOnPort(static_cast<uint16_t>(detBase + i));
                            if (xs >= 0) m_ExtraSocks.push_back(xs);
                        }
                    }
                    else
                    {
                        while (static_cast<int>(m_ExtraSocks.size()) < plan.extraSockets)
                        {
                            int xs = OpenExtraPunchSocket();
                            if (xs < 0) break;
                            m_ExtraSocks.push_back(xs);
                        }
                    }
                    LOGI("NAT punch plan active (attempt=%d mode=%s extraSockets=%zu predictedPorts=%zu sweep=%d/%d)",
                         attempt, natpunch::PunchModeName(plan.mode), m_ExtraSocks.size(),
                         plan.peerPorts.size(), plan.sweepPorts ? 1 : 0, sweepBudget);
                }

                punchSocks.clear();
                if (m_Sock4 >= 0) punchSocks.push_back(m_Sock4);
                punchSocks.insert(punchSocks.end(), m_ExtraSocks.begin(), m_ExtraSocks.end());

                if (plan.mode == natpunch::PunchMode::PortPreservingBoth)
                {
                    if (lastSprayMs == 0 || now - lastSprayMs >= 140ULL)
                    {
                        lastSprayMs = now;
                        const uint16_t detBase = natpunch::DeterministicPunchBasePort(m_SessionToken);
                        for (int xs : m_ExtraSocks)
                        {
                            sockaddr_in la{};
                            socklen_t laLen = sizeof(la);
                            if (::getsockname(xs, reinterpret_cast<sockaddr*>(&la), &laLen) == 0 && la.sin_port != 0)
                            {
                                sprayDst4->sin_port = la.sin_port;
                                RawSendTo(xs, sprayDst, sizeof(sockaddr_in), punchPkt, sizeof(punchPkt));
                            }
                        }
                        for (int i = 0; i < plan.extraSockets; ++i)
                        {
                            sprayDst4->sin_port = htons(static_cast<uint16_t>(detBase + i));
                            RawSendTo(m_Sock4, sprayDst, sizeof(sockaddr_in), punchPkt, sizeof(punchPkt));
                        }
                    }
                }
                else if (plan.mode == natpunch::PunchMode::SymToCone_SymSide)
                {
                    if (lastSprayMs == 0 || now - lastSprayMs >= 160ULL)
                    {
                        const int burst = (lastSprayMs == 0) ? 2 : 1;
                        lastSprayMs = now;
                        for (int xs : punchSocks)
                        {
                            for (const auto& ep : peerPublicEps)
                            {
                                for (int b = 0; b < burst; ++b)
                                {
                                    RawSendTo(xs, ep.addr, ep.addrLen, punchPkt, sizeof(punchPkt));
                                }
                            }
                        }
                    }
                    if (plan.sweepPorts && !sweepCapped && sweepBudget > 0 && m_PortSweep &&
                        planElapsed >= sweepStart)
                    {
                        const uint64_t sweepElapsed = planElapsed - sweepStart;
                        const int due = natpunch::SweepProbesDue(
                            sweepElapsed, sweepBudget, plan.sweepSpreadMs) - sweepSent;
                        if (due > 0)
                        {
                            sweepSent += due;
                            for (int xs : punchSocks)
                            {
                                m_PortSweep->Take(static_cast<size_t>(due), sweepBatch);
                                for (uint16_t port : sweepBatch)
                                {
                                    sprayDst4->sin_port = htons(port);
                                    if (!RawSendTo(xs, sprayDst, sizeof(sockaddr_in), punchPkt, sizeof(punchPkt)))
                                    {
                                        ++sweepTxFailCount;
                                    }
                                }
                            }
                        }
                    }
                }
                else if (plan.mode == natpunch::PunchMode::SymToCone_ConeSide)
                {
                    if (plan.sprayPeerPorts && !sweepCapped && m_Sock4 >= 0)
                    {
                        predictedProbes.SendDue(plan.peerPorts, planElapsed, [&](uint16_t port)
                        {
                            sprayDst4->sin_port = htons(port);
                            if (!RawSendTo(m_Sock4, sprayDst, sizeof(sockaddr_in), punchPkt, sizeof(punchPkt)))
                                ++sweepTxFailCount;
                        });
                    }
                    if (plan.sweepPorts && !sweepCapped && sweepBudget > 0 && m_PortSweep &&
                        planElapsed >= sweepStart)
                    {
                        const uint64_t sweepElapsed = planElapsed - sweepStart;
                        const int due = natpunch::SweepProbesDue(
                            sweepElapsed, sweepBudget, plan.sweepSpreadMs) - sweepSent;
                        if (due > 0)
                        {
                            sweepSent += due;
                            m_PortSweep->Take(static_cast<size_t>(due), sweepBatch);
                            for (uint16_t port : sweepBatch)
                            {
                                sprayDst4->sin_port = htons(port);
                                if (!RawSendTo(m_Sock4, sprayDst, sizeof(sockaddr_in), punchPkt, sizeof(punchPkt)))
                                {
                                    ++sweepTxFailCount;
                                }
                            }
                        }
                    }
                }
                else if (plan.mode == natpunch::PunchMode::BothEasySym)
                {
                    if (lastSprayMs == 0 || now - lastSprayMs >= static_cast<uint64_t>(natpunch::kSprayIntervalMs))
                    {
                        lastSprayMs = now;
                        const int w0Burst = (anchorWave0Count == 0) ? 2 : 1;
                        ++anchorWave0Count;
                        for (int xs : punchSocks)
                        {
                            for (uint16_t port : plan.anchorWave0)
                            {
                                sprayDst4->sin_port = htons(port);
                                for (int b = 0; b < w0Burst; ++b)
                                {
                                    RawSendTo(xs, sprayDst, sizeof(sockaddr_in), punchPkt, sizeof(punchPkt));
                                }
                            }
                        }
                        if (planElapsed >= static_cast<uint64_t>(plan.anchorWave1DelayMs))
                        {
                            const int w1Burst = (anchorWave1Count == 0) ? 2 : 1;
                            ++anchorWave1Count;
                            for (int xs : punchSocks)
                            {
                                for (uint16_t port : plan.anchorWave1)
                                {
                                    sprayDst4->sin_port = htons(port);
                                    for (int b = 0; b < w1Burst; ++b)
                                    {
                                        RawSendTo(xs, sprayDst, sizeof(sockaddr_in), punchPkt, sizeof(punchPkt));
                                    }
                                }
                            }
                        }
                    }
                    if (plan.sweepPorts && !sweepCapped && sweepBudget > 0 && m_PortSweep &&
                        planElapsed >= sweepStart)
                    {
                        const uint64_t sweepElapsed = planElapsed - sweepStart;
                        const int due = natpunch::SweepProbesDue(
                            sweepElapsed, sweepBudget, plan.sweepSpreadMs) - sweepSent;
                        if (due > 0)
                        {
                            sweepSent += due;
                            for (int xs : punchSocks)
                            {
                                m_PortSweep->Take(static_cast<size_t>(due), sweepBatch);
                                for (uint16_t port : sweepBatch)
                                {
                                    sprayDst4->sin_port = htons(port);
                                    if (!RawSendTo(xs, sprayDst, sizeof(sockaddr_in), punchPkt, sizeof(punchPkt)))
                                    {
                                        ++sweepTxFailCount;
                                    }
                                }
                            }
                        }
                    }
                }
                else
                {
                    if (plan.sprayPeerPorts && !sweepCapped && !punchSocks.empty())
                    {
                        predictedProbes.SendDue(plan.peerPorts, planElapsed, [&](uint16_t port)
                        {
                            sprayDst4->sin_port = htons(port);
                            const auto sock = punchSocks[predictedSocket++ % punchSocks.size()];
                            if (!RawSendTo(sock, sprayDst, sizeof(sockaddr_in), punchPkt, sizeof(punchPkt)))
                                ++sweepTxFailCount;
                        });
                    }
                    if (!sweepCapped && sweepSent > 0 && m_HasStunKeepaliveAddr &&
                        (lastCanaryMs == 0 || now - lastCanaryMs >= 300ULL))
                    {
                        if (canaryPending) ++canaryMissed;
                        lastCanaryMs = now;
                        if (canaryMissed < 2)
                        {
                            uint8_t canaryReq[20]{};
                            canaryReq[1] = 0x01;
                            canaryReq[4] = 0x21;
                            canaryReq[5] = 0x12;
                            canaryReq[6] = 0xA4;
                            canaryReq[7] = 0x42;
                            std::memcpy(canaryReq + 8, "OSMC", 4);
                            ++canarySeq;
                            std::memcpy(canaryReq + 12, &canarySeq, 4);
                            std::memcpy(canaryReq + 16, m_NoncePrefix, 4);
                            sockaddr_storage stunSs{};
                            std::memcpy(&stunSs, &m_StunKeepaliveAddr, sizeof(sockaddr_in));
                            if (RawSendTo(m_Sock4, stunSs, sizeof(sockaddr_in), canaryReq, sizeof(canaryReq)))
                            {
                                canaryPending = true;
                            }
                            else
                            {
                                ++sweepTxFailCount;
                            }
                        }
                    }
                    if (!sweepCapped && (canaryMissed >= 2 || sweepTxFailCount >= 4))
                    {
                        sweepCapped = true;
                        natpunch::RecordRouterNatPressure(now);
                        LOGW("Router/ONT NAT pressure detected (canaryMissed=%d txFail=%d sweepSent=%d); "
                             "halting sweep expansion and enabling conservative mode for 30m",
                             canaryMissed, sweepTxFailCount, sweepSent);
                    }
                    if (plan.sweepPorts && !sweepCapped && sweepBudget > 0 && m_PortSweep &&
                        planElapsed >= sweepStart)
                    {
                        const uint64_t sweepElapsed = planElapsed - sweepStart;
                        const int due = natpunch::SweepProbesDue(
                            sweepElapsed, sweepBudget, plan.sweepSpreadMs) - sweepSent;
                        if (due > 0)
                        {
                            sweepSent += due;
                            for (int xs : punchSocks)
                            {
                                m_PortSweep->Take(static_cast<size_t>(due), sweepBatch);
                                for (uint16_t port : sweepBatch)
                                {
                                    sprayDst4->sin_port = htons(port);
                                    if (!RawSendTo(xs, sprayDst, sizeof(sockaddr_in), punchPkt, sizeof(punchPkt)))
                                    {
                                        ++sweepTxFailCount;
                                    }
                                }
                            }
                        }
                    }
                }
                if (!sweepCapped && sweepTxFailCount >= 4)
                {
                    sweepCapped = true;
                    natpunch::RecordRouterNatPressure(now);
                    LOGW("Local UDP send backpressure detected (txFail=%d sweepSent=%d); "
                         "halting sweep expansion and enabling conservative mode for 30m",
                         sweepTxFailCount, sweepSent);
                }
            }

            pfds.clear();
            pfds.push_back({m_Sock4, POLLIN, 0});
            if (m_Sock6 >= 0) pfds.push_back({m_Sock6, POLLIN, 0});
            for (const auto& bv : m_ExtraV6Socks)
            {
                if (bv.sock >= 0) pfds.push_back({bv.sock, POLLIN, 0});
            }
            for (int xs : m_ExtraSocks) pfds.push_back({xs, POLLIN, 0});
            const nfds_t nfds = static_cast<nfds_t>(pfds.size());

            int sel = ::poll(pfds.data(), nfds, 8);
            if (sel < 0 && errno != EINTR) lastRxErr = errno;
            if (sel > 0)
            {
                for (nfds_t i = 0; i < nfds; ++i)
                {
                    if ((pfds[i].revents & POLLIN) == 0) continue;
                    int rs = pfds[i].fd;
                    for (int drain = 0; drain < 32; ++drain)
                    {
                        uint8_t buf[2048];
                        sockaddr_storage from{};
                        socklen_t fromLen = sizeof(from);
                        ssize_t n = ::recvfrom(rs, buf, sizeof(buf), 0,
                                               reinterpret_cast<sockaddr*>(&from), &fromLen);
                        if (n <= 0)
                        {
                            if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
                            {
                                lastRxErr = errno;
                            }
                            break;
                        }
                        if (rs == m_Sock4 && n >= 20 && buf[0] == 0x01 && buf[1] == 0x01 &&
                            buf[4] == 0x21 && buf[5] == 0x12 && buf[6] == 0xA4 && buf[7] == 0x42 &&
                            std::memcmp(buf + 8, "OSMC", 4) == 0)
                        {
                            canaryPending = false;
                            canaryMissed = 0;
                            continue;
                        }
                        if (n < 24 || std::memcmp(buf, proto::kMagic, 4) != 0 || buf[4] != proto::kVersion)
                        {
                            continue;
                        }

                        const auto type = static_cast<proto::WireMsgType>(buf[5]);
                        const uint64_t rxNow = NowMillis();

                        // Only a token-checked ACK can select a path. Early data can finish
                        // nomination on the already confirmed pair.
                        if (receivedAck && rs == bestSock && IsSameAddr(from, bestPeer) &&
                            (type == proto::WireMsgType::EncryptedData || type == proto::WireMsgType::PlainData) &&
                            static_cast<size_t>(n) >= sizeof(proto::EncryptedFrameHeader) &&
                            buf[16] == static_cast<uint8_t>(RemoteRole()))
                        {
                            earlyDataReady = true;
                            RawSendTo(rs, from, fromLen, punchNomPkt, sizeof(punchNomPkt));
                            break;
                        }

                        if ((type == proto::WireMsgType::Punch || type == proto::WireMsgType::PunchAck) &&
                            std::memcmp(buf + 8, m_SessionToken, 16) == 0 &&
                            buf[6] == static_cast<uint8_t>(RemoteRole()))
                        {
                            int tier = ClassifySockAddrTier(from);
                            for (const auto& c : peerCandidates)
                            {
                                if (IsSameAddr(c.addr, from)) { tier = c.tier; break; }
                            }
                            if (!IsTierAllowed(tier)) continue;
                            const bool rxIsCellular = isCellularV6Sock(rs);
                            const int32_t rxEffRank = EffectiveRank(tier, rxIsCellular);
                            const int32_t curEffRank = EffectiveRank(bestTier, bestIsCellular);
                            const bool hasNominate =
                                (type == proto::WireMsgType::PunchAck) &&
                                ((buf[7] & natpunch::kPunchFlagNominate) != 0);

                            if (!isController && hasNominate)
                            {
                                bestTier = tier;
                                bestIsCellular = rxIsCellular;
                                bestPeer = from;
                                bestPeerLen = fromLen;
                                bestSock = rs;
                                receivedPunch = true;
                                receivedAck = true;
                                peerNominated = true;
                                RawSendTo(rs, from, fromLen, punchNomPkt, sizeof(punchNomPkt));
                                break;
                            }

                            if (isController && hasNominate &&
                                (!localNominated || (rs == bestSock && IsSameAddr(from, bestPeer))))
                            {
                                bestTier = tier;
                                bestIsCellular = rxIsCellular;
                                bestPeer = from;
                                bestPeerLen = fromLen;
                                bestSock = rs;
                                receivedPunch = true;
                                receivedAck = true;
                                peerNominated = true;
                                break;
                            }

                            const bool replyNom =
                                localNominated && rs == bestSock && IsSameAddr(from, bestPeer);
                            if (!replyNom) RawSendTo(rs, from, fromLen, punchAckPkt, sizeof(punchAckPkt));

                            if (!receivedPunch || (!receivedAck && rxEffRank < curEffRank))
                            {
                                bestTier = tier;
                                bestIsCellular = rxIsCellular;
                                bestPeer = from;
                                bestPeerLen = fromLen;
                                bestSock = rs;
                                receivedPunch = true;
                            }

                            if (type == proto::WireMsgType::PunchAck)
                            {
                                const bool upgraded = receivedAck && (rxEffRank < curEffRank);
                                if (!receivedAck || upgraded)
                                {
                                    receivedAck = true;
                                    bestTier = tier;
                                    bestIsCellular = rxIsCellular;
                                    bestPeer = from;
                                    bestPeerLen = fromLen;
                                    bestSock = rs;
                                    if (localNominated && upgraded)
                                    {
                                        localNominated = false;
                                        ackGraceDeadline = 0;
                                    }
                                }

                                if (isController)
                                {
                                    const uint64_t rxElapsed = rxNow - tStart;
                                    int32_t bestAvailableRank = 999;
                                    if (IsTierAllowed(1) && hasRealLan)
                                        bestAvailableRank = std::min(bestAvailableRank, lanRank);
                                    if (IsTierAllowed(2) && hasTier2 && (hasWifiOrWiredV6 || (!hasNonCellularNet && m_HasPublicV6)))
                                        bestAvailableRank = std::min(bestAvailableRank, v6Rank);
                                    if (IsTierAllowed(3) && (!peerPublicEps.empty() || !plan.peerPorts.empty() || sweepBudget > 0))
                                        bestAvailableRank = std::min(bestAvailableRank, v4Rank);
                                    const int32_t curRank = EffectiveRank(bestTier, bestIsCellular);
                                    const bool waitForLan =
                                        (curRank > lanRank) && IsTierAllowed(1) && hasRealLan && likelySameLan && rxElapsed < 260ULL;
                                    const bool waitForWifiOverCellular =
                                        bestIsCellular && hasNonCellularNet && rxElapsed < 420ULL;
                                    const bool waitForBetterRank =
                                        !waitForLan && (curRank > bestAvailableRank) && rxElapsed < 420ULL;
                                    if (!waitForLan && !waitForWifiOverCellular && !waitForBetterRank)
                                    {
                                        beginNomination(rxNow);
                                    }
                                    else if (upgradeWaitDeadline == 0)
                                    {
                                        upgradeWaitDeadline = waitForLan
                                            ? std::min(tStart + 300ULL, rxNow + 150ULL)
                                            : std::min(probeDeadline > 200ULL ? probeDeadline - 200ULL : rxNow + 250ULL,
                                                       std::min(tStart + 450ULL, rxNow + 280ULL));
                                    }
                                }
                                else if (ackGraceDeadline == 0)
                                {
                                    if (bestTier == 1)
                                    {
                                        ackGraceDeadline = rxNow + 180;
                                    }
                                    else
                                    {
                                        const uint64_t confirmationLimit = probeDeadline + natpunch::kMaxWanNominationGraceMs;
                                        ackGraceDeadline = (std::min)(rxNow + natpunch::NominationGraceMs(bestTier, rxNow - tStart),
                                                                      confirmationLimit);
                                        deadline = (std::max)(deadline, ackGraceDeadline);
                                    }
                                }
                            }
                        }
                    }
                    if (peerNominated || earlyDataReady || (ackGraceDeadline > 0 && NowMillis() >= ackGraceDeadline))
                    {
                        break;
                    }
                }
            }
        }

        if (m_Closed.load(std::memory_order_acquire) || IsHostCancelled()) return false;
        if (!receivedAck || bestSock < 0)
        {
            const std::string peerTypeSummary = SummarizeCandidateTypes(peerCandidates);
            const size_t sweepSockMul = (plan.mode == natpunch::PunchMode::SymToCone_ConeSide)
                                            ? 1U
                                            : std::max<size_t>(punchSocks.size(), 1U);
            LOGW("P2P punch attempt %d did not complete within %dms (local=%s/%s peer=%s mode=%s sameLan=%d "
                 "peerTypes=%s txFail=%d txErr=%d rxErr=%d sweepProbes=%d)",
                 attempt, punchTimeoutMs,
                 natpunch::NatKindName(m_LocalNat.kind), natpunch::NatFilteringName(m_LocalNat.filtering),
                 natpunch::NatKindName(peerNat), natpunch::PunchModeName(plan.mode), likelySameLan ? 1 : 0,
                 peerTypeSummary.c_str(), txFailCount, lastTxErr, lastRxErr,
                 sweepSent * static_cast<int>(sweepSockMul));
            return false;
        }

        bool wonOnExtraV6 = false;
        uint16_t wonExtraV6Port = 0;
        for (const auto& bv : m_ExtraV6Socks)
        {
            if (bv.sock == bestSock)
            {
                wonOnExtraV6 = true;
                wonExtraV6Port = bv.port;
                break;
            }
        }

        if (wonOnExtraV6)
        {
            CloseExtraSockets();
            CloseExtraV6Sockets(bestSock);
            if (m_Sock4 >= 0) ::close(m_Sock4);
            if (m_Sock6 >= 0 && m_Sock6 != bestSock) ::close(m_Sock6);
            m_Sock4 = -1;
            m_Sock6 = bestSock;
            m_LocalPort6 = wonExtraV6Port;
            LOGI("IPv6 direct punch won on explicit source-bound socket (local port %u)", m_LocalPort6);
        }
        else if (bestSock != m_Sock4 && bestSock != m_Sock6)
        {
            // A symmetric-NAT extra socket won: it becomes the IPv4 data socket.
            CloseExtraSockets(bestSock);
            CloseExtraV6Sockets();
            if (m_Sock4 >= 0) ::close(m_Sock4);
            if (m_Sock6 >= 0) ::close(m_Sock6);
            m_Sock6 = -1;
            m_Sock4 = bestSock;
            ConfigureUdpBuffers(bestSock);
            sockaddr_in la{};
            socklen_t laLen = sizeof(la);
            if (::getsockname(bestSock, reinterpret_cast<sockaddr*>(&la), &laLen) == 0)
                m_LocalPort4 = ntohs(la.sin_port);
            LOGI("Symmetric NAT punch won on an extra socket (local port %u)", m_LocalPort4);
        }
        else
        {
            CloseExtraSockets();
            CloseExtraV6Sockets();
        }

        for (int i = 0; i < 3; ++i)
        {
            if (i > 0) usleep(2000);
            RawSendTo(bestSock, bestPeer, bestPeerLen, punchNomPkt, sizeof(punchNomPkt));
        }

        m_ActiveSock.store(bestSock, std::memory_order_release);
        m_PeerAddr = bestPeer;
        m_PeerAddrLen = bestPeerLen;
        m_Route.store(RouteFromTier(bestTier), std::memory_order_release);
        m_Connected.store(true, std::memory_order_release);

        if (bestSock == m_Sock4 && m_Sock6 >= 0) { ::close(m_Sock6); m_Sock6 = -1; }
        else if (bestSock == m_Sock6 && m_Sock4 >= 0) { ::close(m_Sock4); m_Sock4 = -1; }

        setNonBlock(bestSock);

        // Keep DSCP at default Best-Effort (0x00 / WMM AC_BE). Marking UDP sockets with
        // EF (0xB8 / WMM AC_VO) disables A-MPDU aggregation on Android Wi-Fi drivers and
        // routers, causing periodic latency spikes and packet bursts to drop.
        int tos = 0;
        if (m_PeerAddr.ss_family == AF_INET6)
            setsockopt(bestSock, IPPROTO_IPV6, IPV6_TCLASS, &tos, sizeof(tos));
        else
            setsockopt(bestSock, IPPROTO_IP, IP_TOS, &tos, sizeof(tos));

        // Defer ::connect() until first verified application packet arrives in ReceiveEncrypted
        // so secondary IPv6 privacy addresses or NAT port shifts never drop Auth packets.
        m_UdpConnected.store(false, std::memory_order_release);
        m_LastAuthRxMs.store(NowMillis(), std::memory_order_relaxed);

        if (m_KcpEnabled.load(std::memory_order_acquire))
        {
            StartKcp();
        }

        outTransportRoute = m_Route.load(std::memory_order_relaxed);
        outActiveEndpoint = SockAddrToString(m_PeerAddr);
        LOGI("P2P connected route=%d endpoint=%s (nominated=%d, elapsed=%llums)",
             outTransportRoute, outActiveEndpoint.c_str(), peerNominated ? 1 : 0,
             static_cast<unsigned long long>(NowMillis() - tStart));
        return true;
    }

    bool MobileTransport::EnableRelay(const uint8_t sessionToken[16], const char* label)
    {
        if (!sessionToken || m_Closed.load(std::memory_order_acquire)) return false;
        StopKcp();
        std::memcpy(m_SessionToken, sessionToken, 16);

        int s4 = m_Sock4;
        int s6 = m_Sock6;
        m_Sock4 = -1;
        m_Sock6 = -1;
        m_ActiveSock.store(-1, std::memory_order_release);
        m_UdpConnected.store(false, std::memory_order_release);
        m_PunchAttemptCount = 0;
        CloseExtraSockets();
        CloseExtraV6Sockets();
        if (m_PortMap.mapped)
        {
            portmap::PortMapResult pm = m_PortMap;
            m_PortMap.mapped = false;
            portmap::UnmapUdp(pm);
        }
        if (s4 >= 0) ::close(s4);
        if (s6 >= 0 && s6 != s4) ::close(s6);

        {
            std::lock_guard<std::mutex> sl(m_SendMutex);
            if (m_SendSequence.load(std::memory_order_relaxed) == 0)
            {
                m_SendSequence.store(1, std::memory_order_relaxed);
            }
        }
        {
            std::lock_guard<std::mutex> rl(m_RecvCryptoMutex);
            {
                std::lock_guard<std::mutex> ll(m_LossStatsMutex);
                m_RollingLoss.Reset();
            }
            m_RecvPacketCount.store(0, std::memory_order_relaxed);
            m_LostPacketCount.store(0, std::memory_order_relaxed);
        }
        {
            std::lock_guard<std::mutex> ql(m_RelayRecvMutex);
            m_RelayRecvQueue.clear();
        }
        {
            std::lock_guard<std::mutex> ql(m_RelaySendMutex);
            m_RelayHighSendQueue.clear();
            m_RelayKeepalivePacket.clear();
            m_RelayAudioSendQueue.clear();
            m_RelayDropSendQueue.clear();
        }

        m_RelayMode.store(true, std::memory_order_release);
        m_Route.store(static_cast<int32_t>(TransportRoute::CloudRelay), std::memory_order_release);
        m_Connected.store(true, std::memory_order_release);
        LOGI("Cloud Relay enabled: %s", label ? label : "WSS");
        MaybeStartUpgradeLoop();
        return true;
    }

    void MobileTransport::PushRelayBatch(const uint8_t* batch, size_t len)
    {
        if (!batch || len < 2 || m_Closed.load(std::memory_order_acquire) ||
            (!m_RelayMode.load(std::memory_order_acquire) &&
             m_DirectPromotedAt.load(std::memory_order_acquire) == 0)) return;
        size_t pos = 0;
        {
            std::lock_guard<std::mutex> lock(m_RelayRecvMutex);
            while (pos + 2 <= len)
            {
                uint16_t pktLen = static_cast<uint16_t>(batch[pos]) |
                                  (static_cast<uint16_t>(batch[pos + 1]) << 8);
                pos += 2;
                if (pktLen == 0 || pos + pktLen > len) break;
                if (m_RelayRecvQueue.size() > 2048)
                {
                    m_RelayRecvQueue.pop_front();
                }
                m_RelayRecvQueue.emplace_back(batch + pos, batch + pos + pktLen);
                pos += pktLen;
            }
        }
        m_RelayRecvCv.notify_one();
    }

    int32_t MobileTransport::PollRelayOutgoing(uint8_t* outBuf, int32_t bufCap, int32_t* outIsDroppable)
    {
        std::lock_guard<std::mutex> lock(m_RelaySendMutex);
        auto* q = !m_RelayHighSendQueue.empty()
                      ? &m_RelayHighSendQueue
                      : (!m_RelayAudioSendQueue.empty()
                             ? &m_RelayAudioSendQueue
                             : (!m_RelayDropSendQueue.empty() ? &m_RelayDropSendQueue : nullptr));
        if (!q)
        {
            const auto len = static_cast<int32_t>(m_RelayKeepalivePacket.size());
            if (len == 0 || len > bufCap) return -len;
            std::memcpy(outBuf, m_RelayKeepalivePacket.data(), m_RelayKeepalivePacket.size());
            m_RelayKeepalivePacket.clear();
            if (outIsDroppable) *outIsDroppable = 0;
            return len;
        }
        const auto& front = q->front();
        int32_t len = static_cast<int32_t>(front.data.size());
        if (len > bufCap)
        {
            return -len;
        }
        std::memcpy(outBuf, front.data.data(), front.data.size());
        if (outIsDroppable) *outIsDroppable = front.isDroppable ? 1 : 0;
        q->pop_front();
        return len;
    }

    bool MobileTransport::SetSessionKey(const uint8_t aesKey[32])
    {
        if (!aesKey) return false;
        std::lock_guard<std::mutex> lockSend(m_SendMutex);
        std::lock_guard<std::mutex> lockRecv(m_RecvCryptoMutex);

        uint8_t c2hKey[32]{};
        uint8_t h2cKey[32]{};
        if (!DeriveDirectionalSubkey(aesKey, "OSM1-C2H-AES256-GCM", c2hKey) ||
            !DeriveDirectionalSubkey(aesKey, "OSM1-H2C-AES256-GCM", h2cKey))
        {
            return false;
        }

        const bool host = m_LocalRole == proto::PeerRole::Host;
        bool ok = m_EncCtx.SetKey(host ? h2cKey : c2hKey) && m_DecCtx.SetKey(host ? c2hKey : h2cKey);
        if (ok)
        {
            std::memcpy(m_MasterKey, aesKey, 32);
            m_HasMasterKey = true;
        }
        std::memset(c2hKey, 0, sizeof(c2hKey));
        std::memset(h2cKey, 0, sizeof(h2cKey));
        return ok;
    }

    bool MobileTransport::RawSendTo(int sock, const sockaddr_storage& target, socklen_t addrLen,
                                    const void* data, size_t len)
    {
        if (sock < 0 || m_Closed.load(std::memory_order_acquire) || addrLen <= 0) return false;
        ssize_t sent = ::sendto(sock, data, len, 0,
                                reinterpret_cast<const sockaddr*>(&target), addrLen);
        if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
        {
            usleep(200);
            sent = ::sendto(sock, data, len, 0,
                            reinterpret_cast<const sockaddr*>(&target), addrLen);
        }
        return sent == static_cast<ssize_t>(len);
    }

    bool MobileTransport::EncryptFrame(const uint8_t* plain, size_t plainLen, uint8_t* outWire, size_t& outWireLen)
    {
        if (!m_EncCtx.IsInitialized()) return false;
        outWireLen = sizeof(proto::EncryptedFrameHeader) + plainLen;
        auto* hdr = reinterpret_cast<proto::EncryptedFrameHeader*>(outWire);
        std::memcpy(hdr->magic, proto::kMagic, 4);
        hdr->version = proto::kVersion;
        hdr->msgType = static_cast<uint8_t>(proto::WireMsgType::EncryptedData);

        const uint64_t seq64 = m_SendSequence.fetch_add(1, std::memory_order_relaxed);
        hdr->flags = static_cast<uint16_t>((seq64 >> 32) & 0xFFFFU);
        hdr->sequence = static_cast<uint32_t>(seq64 & 0xFFFFFFFFULL);

        std::memcpy(hdr->nonce, m_NoncePrefix, 4);
        hdr->nonce[4] = static_cast<uint8_t>(m_LocalRole);
        for (int i = 0; i < 7; ++i)
        {
            hdr->nonce[5 + i] = static_cast<uint8_t>((seq64 >> (i * 8)) & 0xFFU);
        }

        return m_EncCtx.Encrypt(
            hdr->nonce,
            outWire,
            12,
            plain,
            plainLen,
            outWire + sizeof(proto::EncryptedFrameHeader),
            hdr->tag);
    }

    bool MobileTransport::FramePlaintext(const uint8_t* plain, size_t plainLen, uint8_t* outWire, size_t& outWireLen)
    {
        outWireLen = sizeof(proto::EncryptedFrameHeader) + plainLen;
        auto* hdr = reinterpret_cast<proto::EncryptedFrameHeader*>(outWire);
        std::memset(hdr, 0, sizeof(*hdr));
        std::memcpy(hdr->magic, proto::kMagic, 4);
        hdr->version = proto::kVersion;
        hdr->msgType = static_cast<uint8_t>(proto::WireMsgType::PlainData);

        const uint64_t seq64 = m_SendSequence.fetch_add(1, std::memory_order_relaxed);
        hdr->flags = static_cast<uint16_t>((seq64 >> 32) & 0xFFFFU);
        hdr->sequence = static_cast<uint32_t>(seq64 & 0xFFFFFFFFULL);
        hdr->nonce[4] = static_cast<uint8_t>(m_LocalRole);
        for (int i = 0; i < 7; ++i)
        {
            hdr->nonce[5 + i] = static_cast<uint8_t>((seq64 >> (i * 8)) & 0xFFU);
        }
        if (plainLen > 0)
        {
            std::memcpy(outWire + sizeof(proto::EncryptedFrameHeader), plain, plainLen);
        }
        return true;
    }

    bool MobileTransport::RecordReceivedSequence(uint64_t seq)
    {
        std::lock_guard<std::mutex> lock(m_RecvCryptoMutex);
        if (!m_ReplayWindow.Accept(seq)) return false;
        uint64_t newlyLost = 0;
        if (m_MaxRecvSeq == 0)
        {
            m_FirstRecvSeq = seq;
            m_MaxRecvSeq = seq;
            m_RecvWindowMask = 1ULL;
        }
        else if (seq > m_MaxRecvSeq)
        {
            uint64_t adv = seq - m_MaxRecvSeq;
            if (adv >= 64)
            {
                for (uint64_t b = 0; b < 64; ++b)
                {
                    if ((m_RecvWindowMask & (1ULL << b)) == 0 &&
                        m_MaxRecvSeq >= b && (m_MaxRecvSeq - b) >= m_FirstRecvSeq)
                    {
                        newlyLost++;
                    }
                }
                newlyLost += (adv - 64);
                m_RecvWindowMask = 1ULL;
            }
            else
            {
                for (uint64_t b = 64 - adv; b < 64; ++b)
                {
                    if ((m_RecvWindowMask & (1ULL << b)) == 0 &&
                        m_MaxRecvSeq >= b && (m_MaxRecvSeq - b) >= m_FirstRecvSeq)
                    {
                        newlyLost++;
                    }
                }
                m_RecvWindowMask = (m_RecvWindowMask << adv) | 1ULL;
            }
            if (newlyLost > 0) m_LostPacketCount.fetch_add(newlyLost, std::memory_order_relaxed);
            m_MaxRecvSeq = seq;
        }
        else
        {
            uint64_t diff = m_MaxRecvSeq - seq;
            if (diff < 64)
            {
                m_RecvWindowMask |= 1ULL << diff;
            }
        }
        m_RecvPacketCount.fetch_add(1, std::memory_order_relaxed);

        const uint64_t nowMs = NowMillis();
        {
            std::lock_guard<std::mutex> ll(m_LossStatsMutex);
            m_RollingLoss.Record(nowMs, 1ULL, newlyLost);
        }
        return true;
    }

    bool MobileTransport::DecryptFrame(const uint8_t* wire, size_t wireLen, std::vector<uint8_t>& outPlain)
    {
        if (wireLen < sizeof(proto::EncryptedFrameHeader)) return false;
        const auto* hdr = reinterpret_cast<const proto::EncryptedFrameHeader*>(wire);
        if (std::memcmp(hdr->magic, proto::kMagic, 4) != 0 ||
            hdr->version != proto::kVersion ||
            hdr->msgType != static_cast<uint8_t>(proto::WireMsgType::EncryptedData))
        {
            return false;
        }
        if (hdr->nonce[4] != static_cast<uint8_t>(RemoteRole())) return false;

        const uint64_t seq = ReadWireSequence(wire);
        if (seq == 0) return false;
        for (int i = 0; i < 6; ++i)
        {
            if (hdr->nonce[5 + i] != static_cast<uint8_t>((seq >> (i * 8)) & 0xFFU)) return false;
        }

        size_t cipherLen = wireLen - sizeof(proto::EncryptedFrameHeader);
        outPlain.resize(cipherLen);
        {
            std::lock_guard<std::mutex> lock(m_RecvCryptoMutex);
            if (!m_DecCtx.Decrypt(
                    hdr->nonce,
                    wire,
                    12,
                    wire + sizeof(proto::EncryptedFrameHeader),
                    cipherLen,
                    hdr->tag,
                    outPlain.data()))
            {
                return false;
            }
        }
        if (!m_QualityProbe && !outPlain.empty() &&
            outPlain[0] == static_cast<uint8_t>(proto::AppPacketType::P2pPathProbe)) return false;
        return RecordReceivedSequence(seq);
    }

    bool MobileTransport::UnframePlaintext(const uint8_t* wire, size_t wireLen, std::vector<uint8_t>& outPlain)
    {
        if (wireLen < sizeof(proto::EncryptedFrameHeader)) return false;
        const auto* hdr = reinterpret_cast<const proto::EncryptedFrameHeader*>(wire);
        if (std::memcmp(hdr->magic, proto::kMagic, 4) != 0 ||
            hdr->version != proto::kVersion ||
            hdr->msgType != static_cast<uint8_t>(proto::WireMsgType::PlainData))
        {
            return false;
        }
        if (hdr->nonce[4] != static_cast<uint8_t>(RemoteRole())) return false;

        const uint64_t seq = ReadWireSequence(wire);
        if (seq == 0) return false;
        for (int i = 0; i < 6; ++i)
        {
            if (hdr->nonce[5 + i] != static_cast<uint8_t>((seq >> (i * 8)) & 0xFFU)) return false;
        }
        const bool qualityProbe = wireLen > sizeof(proto::EncryptedFrameHeader) &&
            wire[sizeof(proto::EncryptedFrameHeader)] == static_cast<uint8_t>(proto::AppPacketType::P2pPathProbe);
        if ((qualityProbe && !m_QualityProbe) || !RecordReceivedSequence(seq)) return false;

        size_t bodyLen = wireLen - sizeof(proto::EncryptedFrameHeader);
        outPlain.resize(bodyLen);
        if (bodyLen > 0)
        {
            std::memcpy(outPlain.data(), wire + sizeof(proto::EncryptedFrameHeader), bodyLen);
        }
        return true;
    }

    void MobileTransport::SetKcpEnabled(bool enabled)
    {
        m_KcpEnabled.store(enabled, std::memory_order_release);
        if (enabled)
        {
            if (m_Connected.load(std::memory_order_acquire) &&
                !m_RelayMode.load(std::memory_order_acquire) &&
                !m_Closed.load(std::memory_order_acquire))
            {
                StartKcp();
            }
        }
        else
        {
            StopKcp();
        }
    }

    int32_t MobileTransport::GetAuxKcpWaitSnd()
    {
        if (!m_KcpActive.load(std::memory_order_acquire) || m_Closed.load(std::memory_order_acquire))
        {
            return 0;
        }
        std::lock_guard<std::mutex> kl(m_KcpMutex);
        return m_KcpAux ? static_cast<int32_t>(m_KcpAux->WaitSnd()) : 0;
    }

    void MobileTransport::StartKcp()
    {
        if (m_Closed.load(std::memory_order_acquire) ||
            !m_Connected.load(std::memory_order_acquire) ||
            m_RelayMode.load(std::memory_order_acquire))
        {
            return;
        }

        bool needLaunch = false;
        {
            std::lock_guard<std::mutex> kl(m_KcpMutex);
            if (!m_KcpCtrl)
            {
                m_KcpCtrl = std::make_unique<kcp::KcpSession>(proto::kKcpConvControl);
                m_KcpCtrl->SetMtu(proto::kKcpMtu);
                m_KcpCtrl->SetNoDelay(1, 10, 2, 1);
                m_KcpCtrl->SetMinRto(20);
                m_KcpCtrl->SetWndSize(128, 128);
            }
            if (!m_KcpAux)
            {
                m_KcpAux = std::make_unique<kcp::KcpSession>(proto::kKcpConvAux);
                m_KcpAux->SetMtu(proto::kKcpMtu);
                m_KcpAux->SetNoDelay(1, 5, 2, 0);
                m_KcpAux->SetMinRto(25);
                m_KcpAux->SetWndSize(512, 1024);
            }
            m_KcpStop = false;
            m_KcpActive.store(true, std::memory_order_release);
            if (!m_KcpPumpThread.joinable())
            {
                needLaunch = true;
            }
        }
        if (needLaunch)
        {
            m_KcpPumpThread = std::thread(&MobileTransport::KcpPumpLoop, this);
        }
        m_KcpPumpCv.notify_one();
    }

    void MobileTransport::StopKcp()
    {
        m_KcpActive.store(false, std::memory_order_release);
        std::thread pumpToJoin;
        {
            std::lock_guard<std::mutex> kl(m_KcpMutex);
            m_KcpStop = true;
            if (m_KcpPumpThread.joinable())
            {
                pumpToJoin = std::move(m_KcpPumpThread);
            }
        }
        m_KcpPumpCv.notify_all();
        if (pumpToJoin.joinable())
        {
            if (pumpToJoin.get_id() == std::this_thread::get_id())
            {
                pumpToJoin.detach();
            }
            else
            {
                pumpToJoin.join();
            }
        }
        {
            std::lock_guard<std::mutex> kl(m_KcpMutex);
            m_KcpCtrl.reset();
            m_KcpAux.reset();
            m_KcpDeliveredQueue.clear();
        }
    }

    void MobileTransport::SendKcpSegments(const std::vector<std::vector<uint8_t>>& segments)
    {
        if (segments.empty() || m_Closed.load(std::memory_order_acquire) || m_RelayMode.load(std::memory_order_acquire))
        {
            return;
        }
        alignas(8) uint8_t pktBuf[sizeof(proto::AppPacketHeader) + 2048];
        for (const auto& seg : segments)
        {
            if (seg.empty()) continue;
            if (seg.size() <= 2048)
            {
                std::memset(pktBuf, 0, sizeof(proto::AppPacketHeader));
                std::memcpy(pktBuf + sizeof(proto::AppPacketHeader), seg.data(), seg.size());
                SendRawEncrypted(proto::AppPacketType::KcpSegment, pktBuf,
                                 sizeof(proto::AppPacketHeader) + seg.size());
            }
            else
            {
                std::vector<uint8_t> dynBuf(sizeof(proto::AppPacketHeader) + seg.size(), 0);
                std::memcpy(dynBuf.data() + sizeof(proto::AppPacketHeader), seg.data(), seg.size());
                SendRawEncrypted(proto::AppPacketType::KcpSegment, dynBuf.data(), dynBuf.size());
            }
        }
    }

    void MobileTransport::KcpPumpLoop()
    {
        while (!m_Closed.load(std::memory_order_acquire))
        {
            std::vector<std::vector<uint8_t>> ctrlSegs;
            std::vector<std::vector<uint8_t>> auxSegs;
            {
                std::unique_lock<std::mutex> kl(m_KcpMutex);
                if (m_KcpStop || !m_KcpActive.load(std::memory_order_acquire))
                {
                    break;
                }
                const uint32_t nowMs = static_cast<uint32_t>(NowMillis());
                if (m_KcpCtrl)
                {
                    m_KcpCtrl->Update(nowMs, ctrlSegs, 0U);
                }
                if (m_KcpAux)
                {
                    m_KcpAux->Update(nowMs, auxSegs, 128U);
                }
                if (ctrlSegs.empty() && auxSegs.empty())
                {
                    uint32_t nextMs = nowMs + 10U;
                    if (m_KcpCtrl)
                    {
                        const uint32_t cNext = m_KcpCtrl->Check(nowMs);
                        if (static_cast<int32_t>(cNext - nextMs) < 0) nextMs = cNext;
                    }
                    if (m_KcpAux)
                    {
                        const uint32_t aNext = m_KcpAux->Check(nowMs);
                        if (static_cast<int32_t>(aNext - nextMs) < 0) nextMs = aNext;
                    }
                    const int32_t diff = static_cast<int32_t>(nextMs - nowMs);
                    const uint32_t sleepMs = static_cast<uint32_t>(std::clamp<int32_t>(diff, 1, 10));
                    m_KcpPumpCv.wait_for(kl, std::chrono::milliseconds(sleepMs));
                }
            }
            if (!ctrlSegs.empty())
            {
                SendKcpSegments(ctrlSegs);
            }
            if (!auxSegs.empty())
            {
                SendKcpSegments(auxSegs);
            }
        }
    }

    bool MobileTransport::HandleIncomingKcpSegment(
        const uint8_t* segData,
        size_t segLen,
        std::vector<uint8_t>& outPlain)
    {
        if (!segData || segLen < kcp::kOverhead || m_RelayMode.load(std::memory_order_acquire))
        {
            return false;
        }
        const uint32_t conv = kcp::ReadConvLE(segData, segLen);
        if (conv != proto::kKcpConvControl && conv != proto::kKcpConvAux)
        {
            return false;
        }
        if (!m_KcpActive.load(std::memory_order_acquire))
        {
            SetKcpEnabled(true);
        }

        std::vector<std::vector<uint8_t>> ackSegs;
        bool delivered = false;
        {
            std::lock_guard<std::mutex> kl(m_KcpMutex);
            kcp::KcpSession* sess = (conv == proto::kKcpConvControl) ? m_KcpCtrl.get() : m_KcpAux.get();
            if (!sess) return false;
            const uint32_t nowMs = static_cast<uint32_t>(NowMillis());
            if (sess->Input(segData, segLen, nowMs) == 0)
            {
                std::vector<uint8_t> msg;
                while (sess->Recv(msg))
                {
                    if (!msg.empty())
                    {
                        m_KcpDeliveredQueue.push_back(std::move(msg));
                        msg.clear();
                    }
                }
                sess->Flush(nowMs, ackSegs, (conv == proto::kKcpConvAux) ? 128U : 0U);
            }
            if (!m_KcpDeliveredQueue.empty())
            {
                outPlain = std::move(m_KcpDeliveredQueue.front());
                m_KcpDeliveredQueue.pop_front();
                delivered = true;
            }
        }
        if (!ackSegs.empty())
        {
            SendKcpSegments(ackSegs);
        }
        m_KcpPumpCv.notify_one();
        return delivered;
    }

    bool MobileTransport::SendEncrypted(proto::AppPacketType type, const void* appPayload, size_t len)
    {
        if (!m_Connected.load(std::memory_order_acquire) || m_Closed.load(std::memory_order_acquire))
            return false;
        if (!appPayload || len < sizeof(proto::AppPacketHeader)) return false;

        if (!m_RelayMode.load(std::memory_order_acquire) && m_KcpActive.load(std::memory_order_acquire))
        {
            const uint32_t conv = proto::SelectKcpChannel(type, appPayload, len);
            if (conv != 0)
            {
                std::vector<uint8_t> appMsg(len);
                std::memcpy(appMsg.data(), appPayload, len);
                appMsg[0] = static_cast<uint8_t>(type);

                std::vector<std::vector<uint8_t>> outSegs;
                bool sent = false;
                {
                    std::lock_guard<std::mutex> kl(m_KcpMutex);
                    kcp::KcpSession* sess = (conv == proto::kKcpConvControl) ? m_KcpCtrl.get() : m_KcpAux.get();
                    if (sess)
                    {
                        const uint32_t nowMs = static_cast<uint32_t>(NowMillis());
                        if (conv == proto::kKcpConvControl &&
                            proto::IsDroppableStalePress(type, appMsg.data(), appMsg.size()) &&
                            sess->IsCongestedStale(nowMs, 48U, 1200U))
                        {
                            return true;
                        }
                        if (sess->Send(appMsg.data(), appMsg.size(), nowMs))
                        {
                            sess->Flush(nowMs, outSegs, (conv == proto::kKcpConvAux) ? 128U : 0U);
                            sent = true;
                        }
                    }
                }
                if (sent)
                {
                    if (!outSegs.empty())
                    {
                        SendKcpSegments(outSegs);
                    }
                    m_KcpPumpCv.notify_one();
                    return true;
                }
            }
        }

        return SendRawEncrypted(type, appPayload, len);
    }

    bool MobileTransport::SendRawEncrypted(proto::AppPacketType type, const void* appPayload, size_t len, bool forceRelay)
    {
        if (!m_Connected.load(std::memory_order_acquire) || m_Closed.load(std::memory_order_acquire))
            return false;
        if (!appPayload || len < sizeof(proto::AppPacketHeader)) return false;

        constexpr size_t kFastStackPlainCap = 2048;
        alignas(16) uint8_t stackPlain[kFastStackPlainCap];
        alignas(16) uint8_t stackWire[sizeof(proto::EncryptedFrameHeader) + kFastStackPlainCap];
        std::vector<uint8_t> dynPlain;
        std::vector<uint8_t> dynWire;

        uint8_t* plainPtr = nullptr;
        uint8_t* wirePtr = nullptr;
        if (len <= kFastStackPlainCap)
        {
            plainPtr = stackPlain;
            wirePtr = stackWire;
        }
        else
        {
            dynPlain.resize(len);
            dynWire.resize(sizeof(proto::EncryptedFrameHeader) + len);
            plainPtr = dynPlain.data();
            wirePtr = dynWire.data();
        }

        std::memcpy(plainPtr, appPayload, len);
        plainPtr[0] = static_cast<uint8_t>(type);

        size_t wireLen = 0;
        bool ok = false;
        {
            std::lock_guard<std::mutex> lock(m_SendMutex);
            ok = m_EncryptionEnabled.load(std::memory_order_acquire)
                     ? EncryptFrame(plainPtr, len, wirePtr, wireLen)
                     : FramePlaintext(plainPtr, len, wirePtr, wireLen);
        }
        if (!ok) return false;

        if (forceRelay || m_RelayMode.load(std::memory_order_acquire))
        {
            const bool isAudio = (type == proto::AppPacketType::AudioFrame ||
                                  type == proto::AppPacketType::ClientMicAudioFrame);
            const bool droppable = (type == proto::AppPacketType::VideoChunk ||
                                    type == proto::AppPacketType::InputMouseMove);
            std::vector<uint8_t> wireVec(wirePtr, wirePtr + wireLen);
            std::lock_guard<std::mutex> ql(m_RelaySendMutex);
            if (forceRelay && type == proto::AppPacketType::P2pUpgradeControl &&
                len == sizeof(proto::P2pUpgradeHeader) &&
                static_cast<const proto::P2pUpgradeHeader*>(appPayload)->op ==
                    static_cast<uint8_t>(proto::P2pUpgradeOp::RelayKeepalive))
            {
                m_RelayKeepalivePacket = std::move(wireVec);
            }
            else if (isAudio)
            {
                while (m_RelayAudioSendQueue.size() >= 8)
                {
                    m_RelayAudioSendQueue.pop_front();
                }
                m_RelayAudioSendQueue.push_back({std::move(wireVec), true});
            }
            else if (droppable)
            {
                if (m_RelayDropSendQueue.size() > 128)
                {
                    m_RelayDropSendQueue.pop_front();
                }
                m_RelayDropSendQueue.push_back({std::move(wireVec), true});
            }
            else
            {
                m_RelayHighSendQueue.push_back({std::move(wireVec), false});
            }
            return true;
        }

        const int activeSock = m_ActiveSock.load(std::memory_order_acquire);
        if (activeSock < 0 || m_Closed.load(std::memory_order_acquire)) return false;

        if (type == proto::AppPacketType::VideoChunk &&
            len > sizeof(proto::VideoChunkHeader) + proto::kMaxLanVideoChunkPayload) return false;

        if (m_UdpConnected.load(std::memory_order_acquire))
        {
            ssize_t sent = ::send(activeSock, wirePtr, wireLen, 0);
            if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            {
                sched_yield();
                sent = ::send(activeSock, wirePtr, wireLen, 0);
            }
            return sent == static_cast<ssize_t>(wireLen);
        }

        sockaddr_storage peer{};
        socklen_t peerLen = 0;
        {
            std::lock_guard<std::mutex> pl(m_PeerAddrMutex);
            peer = m_PeerAddr;
            peerLen = m_PeerAddrLen;
        }
        return RawSendTo(activeSock, peer, peerLen, wirePtr, wireLen);
    }

    void MobileTransport::OpenPathForMigrationIfSilent(int sock, uint64_t nowMs)
    {
        constexpr uint64_t kMigrationSilenceMs = 1500;
        if (!m_EncryptionEnabled.load(std::memory_order_acquire) ||
            !m_UdpConnected.load(std::memory_order_acquire)) return;
        const uint64_t lastMs = m_LastAuthRxMs.load(std::memory_order_relaxed);
        if (lastMs == 0 || nowMs < lastMs || nowMs - lastMs < kMigrationSilenceMs) return;

        // A connected UDP socket pins the source address of the network it connected on and drops
        // datagrams from any other source; AF_UNSPEC dissolves both.
        m_UdpConnected.store(false, std::memory_order_release);
        sockaddr unspec{};
        unspec.sa_family = AF_UNSPEC;
        ::connect(sock, &unspec, sizeof(unspec));
        LOGW("Peer silent for %llums; direct path open for migration",
             static_cast<unsigned long long>(nowMs - lastMs));
    }

    void MobileTransport::AdoptPeerAddress(int sock, const sockaddr_storage& from, socklen_t fromLen, bool allowChange)
    {
        (void)sock;
        if (fromLen == 0) return;
        bool changed = false;
        std::string oldEp;
        std::string newEp;
        {
            std::lock_guard<std::mutex> pl(m_PeerAddrMutex);
            if (from.ss_family != m_PeerAddr.ss_family) return;
            // Source IP and network interface are already pinned by bind() + android_setsocknetwork();
            // keep UDP sockets unconnected so Host NAT/address shifts are accepted immediately.
            if (IsSameAddr(m_PeerAddr, from)) return;
            if (!allowChange) return;
            oldEp = SockAddrToString(m_PeerAddr);
            newEp = SockAddrToString(from);
            changed = true;
            m_PeerAddr = from;
            m_PeerAddrLen = fromLen;
        }
        if (changed)
        {
            LOGI("Peer path migrated %s -> %s", oldEp.c_str(), newEp.c_str());
        }
    }

    int MobileTransport::ReceiveEncrypted(std::vector<uint8_t>& outPlain, int timeoutMs, uint64_t* wireSequence)
    {
        if (wireSequence) *wireSequence = 0;
        if (m_Closed.load(std::memory_order_acquire)) return -1;

        if (m_RelayMode.load(std::memory_order_acquire)) TickDirectPath();

        if (!m_RelayMode.load(std::memory_order_acquire) && m_KcpActive.load(std::memory_order_acquire))
        {
            std::lock_guard<std::mutex> kl(m_KcpMutex);
            if (!m_KcpDeliveredQueue.empty())
            {
                outPlain = std::move(m_KcpDeliveredQueue.front());
                m_KcpDeliveredQueue.pop_front();
                return 1;
            }
        }

        while (!m_Closed.load(std::memory_order_acquire))
        {
            std::vector<uint8_t> wire;
            {
                std::unique_lock<std::mutex> lock(m_RelayRecvMutex);
                if (m_RelayRecvQueue.empty())
                {
                    if (!m_RelayMode.load(std::memory_order_acquire)) break;
                    if (timeoutMs <= 0) return 0;
                    m_RelayRecvCv.wait_for(
                        lock,
                        std::chrono::milliseconds(timeoutMs),
                        [this]
                        {
                            return !m_RelayRecvQueue.empty() ||
                                   m_Closed.load(std::memory_order_acquire) ||
                                   !m_RelayMode.load(std::memory_order_acquire);
                        });
                }
                if (m_Closed.load(std::memory_order_acquire)) return -1;
                if (m_RelayRecvQueue.empty())
                {
                    if (!m_RelayMode.load(std::memory_order_acquire)) break;
                    return 0;
                }
                wire = std::move(m_RelayRecvQueue.front());
                m_RelayRecvQueue.pop_front();
            }
            if (!m_RelayMode.load(std::memory_order_acquire) &&
                wire.size() != sizeof(proto::EncryptedFrameHeader) + sizeof(proto::P2pUpgradeHeader)) continue;
            bool ok = m_EncryptionEnabled.load(std::memory_order_acquire)
                          ? DecryptFrame(wire.data(), wire.size(), outPlain)
                          : UnframePlaintext(wire.data(), wire.size(), outPlain);
            if (!ok) continue;
            if (outPlain.size() >= sizeof(proto::P2pUpgradeHeader) &&
                static_cast<proto::AppPacketType>(outPlain[0]) == proto::AppPacketType::P2pUpgradeControl)
            {
                HandleUpgradeControl(outPlain.data(), outPlain.size());
                continue;
            }
            if (m_RelayMode.load(std::memory_order_acquire))
            {
                if (wireSequence) *wireSequence = ReadWireSequence(wire.data());
                return 1;
            }
        }
        if (m_Closed.load(std::memory_order_acquire)) return -1;

        TickDirectPath();
        if (m_RelayMode.load(std::memory_order_acquire)) return 0;

        const int activeSock = m_ActiveSock.load(std::memory_order_acquire);
        if (activeSock < 0) return -1;
        OpenPathForMigrationIfSilent(activeSock, NowMillis());
        const bool udpConn = m_UdpConnected.load(std::memory_order_acquire);
        const bool nonBlocking = (timeoutMs <= 0);
        uint64_t deadline = 0;
        while (!m_Closed.load(std::memory_order_acquire))
        {
            uint8_t wireBuf[32768];
            sockaddr_storage from{};
            socklen_t fromLen = sizeof(from);
            ssize_t n = udpConn
                            ? ::recv(activeSock, wireBuf, sizeof(wireBuf), 0)
                            : ::recvfrom(activeSock, wireBuf, sizeof(wireBuf), 0,
                                         reinterpret_cast<sockaddr*>(&from), &fromLen);
            if (n < 0)
            {
                if (errno != EAGAIN && errno != EWOULDBLOCK)
                {
                    return m_Closed.load(std::memory_order_acquire) ? -1 : 0;
                }
                if (nonBlocking) return 0;
                const uint64_t now = NowMillis();
                if (deadline == 0) deadline = now + static_cast<uint64_t>(timeoutMs);
                if (now >= deadline) return 0;
                int rem = static_cast<int>(deadline - now);
                pollfd pfd{activeSock, POLLIN, 0};
                int sel = ::poll(&pfd, 1, std::max(1, rem));
                if (sel == 0) return 0;
                if (sel < 0) return m_Closed.load(std::memory_order_acquire) ? -1 : 0;
                continue;
            }
            if (n == 0) continue;
            if (n >= 24 && std::memcmp(wireBuf, proto::kMagic, 4) == 0 && wireBuf[4] == proto::kVersion)
            {
                auto wireType = static_cast<proto::WireMsgType>(wireBuf[5]);
                if (wireType == proto::WireMsgType::Punch &&
                    std::memcmp(wireBuf + 8, m_SessionToken, 16) == 0 &&
                    wireBuf[6] == static_cast<uint8_t>(RemoteRole()))
                {
                    uint8_t ack[24]{};
                    std::memcpy(ack, proto::kMagic, 4);
                    ack[4] = proto::kVersion;
                    ack[5] = static_cast<uint8_t>(proto::WireMsgType::PunchAck);
                    ack[6] = static_cast<uint8_t>(m_LocalRole);
                    ack[7] = natpunch::kPunchFlagNominate;
                    std::memcpy(ack + 8, m_SessionToken, 16);
                    if (udpConn)
                    {
                        ::send(activeSock, ack, sizeof(ack), 0);
                    }
                    else
                    {
                        RawSendTo(activeSock, from, fromLen, ack, sizeof(ack));
                    }
                    continue;
                }
                if (wireType == proto::WireMsgType::PunchAck)
                {
                    if ((wireBuf[7] & natpunch::kPunchFlagNominate) == 0 &&
                        std::memcmp(wireBuf + 8, m_SessionToken, 16) == 0 &&
                        wireBuf[6] == static_cast<uint8_t>(RemoteRole()))
                    {
                        uint8_t ack[24]{};
                        std::memcpy(ack, proto::kMagic, 4);
                        ack[4] = proto::kVersion;
                        ack[5] = static_cast<uint8_t>(proto::WireMsgType::PunchAck);
                        ack[6] = static_cast<uint8_t>(m_LocalRole);
                        ack[7] = natpunch::kPunchFlagNominate;
                        std::memcpy(ack + 8, m_SessionToken, 16);
                        if (udpConn)
                        {
                            ::send(activeSock, ack, sizeof(ack), 0);
                        }
                        else
                        {
                            RawSendTo(activeSock, from, fromLen, ack, sizeof(ack));
                        }
                    }
                    continue;
                }
            }

            bool ok = m_EncryptionEnabled.load(std::memory_order_acquire)
                          ? DecryptFrame(wireBuf, static_cast<size_t>(n), outPlain)
                          : UnframePlaintext(wireBuf, static_cast<size_t>(n), outPlain);
            if (!ok) continue;
            m_LastAuthRxMs.store(NowMillis(), std::memory_order_relaxed);
            if (!udpConn)
            {
                AdoptPeerAddress(activeSock, from, fromLen, m_EncryptionEnabled.load(std::memory_order_acquire));
            }

            if (outPlain.size() >= sizeof(proto::P2pUpgradeHeader) &&
                static_cast<proto::AppPacketType>(outPlain[0]) == proto::AppPacketType::P2pUpgradeControl)
            {
                continue;
            }
            if (outPlain.size() > sizeof(proto::AppPacketHeader) &&
                static_cast<proto::AppPacketType>(outPlain[0]) == proto::AppPacketType::KcpSegment)
            {
                std::vector<uint8_t> kcpRaw = std::move(outPlain);
                if (HandleIncomingKcpSegment(
                        kcpRaw.data() + sizeof(proto::AppPacketHeader),
                        kcpRaw.size() - sizeof(proto::AppPacketHeader),
                        outPlain))
                {
                    return 1;
                }
                continue;
            }
            if (wireSequence) *wireSequence = ReadWireSequence(wireBuf);
            return 1;
        }
        return -1;
    }

    int32_t MobileTransport::AuthenticateClient(
        const uint8_t authTag[32],
        int32_t desiredWidth,
        int32_t desiredHeight,
        int32_t desiredFps,
        int32_t desiredBitrateKbps,
        int32_t codecPreference,
        int32_t enableHdr,
        int32_t fixedBitrate,
        int32_t timeoutMs,
        std::string& outError)
    {
        proto::AuthRequestPayload req{};
        req.hdr.type = static_cast<uint8_t>(proto::AppPacketType::AuthRequest);
        req.hdr.flags = proto::kLocalPeerCaps | proto::kPeerCapGamepadRumble;
        req.hdr.reserved = (fixedBitrate != 0) ? proto::kAuthReservedFlagFixedBitrate : 0;
        if (authTag) std::memcpy(req.authTag, authTag, 32);
        req.desiredWidth = desiredWidth;
        req.desiredHeight = desiredHeight;
        req.desiredFps = desiredFps;
        req.desiredBitrateKbps = desiredBitrateKbps;
        req.codecPreference = codecPreference;
        req.enableHdr = enableHdr;

        uint64_t deadline = NowMillis() + static_cast<uint64_t>(std::max(1000, timeoutMs));
        uint64_t lastSend = 0;
        int sendCount = 0;

        std::vector<uint8_t> plain;
        while (!m_Closed.load(std::memory_order_acquire) && NowMillis() < deadline)
        {
            uint64_t now = NowMillis();
            const uint64_t retryInterval = (sendCount < 5) ? 35ULL : 80ULL;
            if (lastSend == 0 || now - lastSend >= retryInterval)
            {
                SendEncrypted(proto::AppPacketType::AuthRequest, &req, sizeof(req));
                lastSend = now;
                sendCount++;
            }

            int r = ReceiveEncrypted(plain, 25);
            if (r < 0)
            {
                outError = "Transport closed during authentication";
                return 0;
            }
            if (r == 0 || plain.size() < sizeof(proto::AppPacketHeader)) continue;

            auto type = static_cast<proto::AppPacketType>(plain[0]);
            if (type == proto::AppPacketType::AuthResponse &&
                plain.size() >= sizeof(proto::AuthResponsePayload))
            {
                const auto* resp = reinterpret_cast<const proto::AuthResponsePayload*>(plain.data());
                if (resp->accepted != 0)
                {
                    SetPeerCaps(resp->hdr.flags);
                    LOGI("Client authenticated with host");
                    return 1;
                }
                char msgBuf[97]{};
                std::memcpy(msgBuf, resp->message, 96);
                outError = msgBuf[0] ? std::string(msgBuf) : "Host rejected authentication";
                return -1;
            }
        }
        outError = "Timed out waiting for host authentication response";
        return 0;
    }

    uint32_t MobileTransport::GetPacketLossPercentX100() const
    {
        std::lock_guard<std::mutex> ll(m_LossStatsMutex);
        return m_RollingLoss.ComputePercentX100(NowMillis(), relaypath::RollingLossWindow::kBucketCount);
    }

    uint32_t MobileTransport::GetFastLossPercentX100() const
    {
        std::lock_guard<std::mutex> ll(m_LossStatsMutex);
        return m_RollingLoss.ComputePercentX100(NowMillis(), relaypath::RollingLossWindow::kFastBuckets);
    }

    void MobileTransport::SetPeerCaps(uint8_t caps)
    {
        m_PeerCaps.store(caps, std::memory_order_release);
        MaybeStartUpgradeLoop();
    }

    void MobileTransport::ConfigureP2pUpgrade(
        bool enabled,
        const char* stunHost,
        uint16_t stunPort,
        int32_t initialDelayMs,
        int32_t intervalMs)
    {
        {
            std::lock_guard<std::mutex> lock(m_UpgradeMutex);
            m_UpgradeEnabled = enabled;
            m_UpgradeStunHost = (stunHost && *stunHost) ? stunHost : "";
            m_UpgradeStunPort = stunPort;
            m_UpgradeInitialDelayMs = std::max(50, initialDelayMs);
            m_UpgradeIntervalMs = std::max(100, intervalMs);
        }
        if (enabled)
        {
            MaybeStartUpgradeLoop();
        }
    }

    void MobileTransport::MaybeStartUpgradeLoop()
    {
        if (m_Closed.load(std::memory_order_acquire)) return;
        if (!m_RelayMode.load(std::memory_order_acquire)) return;
        if (m_LocalRole != proto::PeerRole::Client) return;
        if ((GetPeerCaps() & proto::kPeerCapAdaptiveRoute) == 0) return;

        std::lock_guard<std::mutex> lock(m_UpgradeMutex);
        if (!m_UpgradeEnabled || m_UpgradeStop || m_UpgradeDeclined || m_UpgradeThread.joinable()) return;
        m_UpgradeThread = std::thread(&MobileTransport::ClientUpgradeLoop, this);
    }

    void MobileTransport::StopUpgradeLoop()
    {
        std::shared_ptr<MobileTransport> activeProbe;
        std::thread clientTh;
        std::thread hostTh;
        {
            std::lock_guard<std::mutex> lock(m_UpgradeMutex);
            m_UpgradeStop = true;
            activeProbe = m_ActiveUpgradeProbe;
            m_ActiveUpgradeProbe.reset();
            if (m_UpgradeThread.joinable()) clientTh = std::move(m_UpgradeThread);
            if (m_HostUpgradeThread.joinable()) hostTh = std::move(m_HostUpgradeThread);
        }
        m_UpgradeCv.notify_all();
        if (activeProbe) activeProbe->Close();

        auto joinSafe = [](std::thread& th)
        {
            if (!th.joinable()) return;
            if (th.get_id() == std::this_thread::get_id()) th.detach();
            else th.join();
        };
        joinSafe(clientTh);
        joinSafe(hostTh);
    }

    bool MobileTransport::SendUpgradeControl(
        proto::P2pUpgradeOp op,
        uint16_t roundId,
        const uint8_t probeToken[16],
        const std::string& candidatesJson, bool standby)
    {
        if (m_Closed.load(std::memory_order_acquire) || (!standby && !m_RelayMode.load(std::memory_order_acquire))) return false;
        const size_t jsonBytes = std::min<size_t>(candidatesJson.size(), 4096U);
        std::vector<uint8_t> buf(sizeof(proto::P2pUpgradeHeader) + jsonBytes, 0);
        auto* hdr = reinterpret_cast<proto::P2pUpgradeHeader*>(buf.data());
        hdr->hdr.type = static_cast<uint8_t>(proto::AppPacketType::P2pUpgradeControl);
        hdr->op = static_cast<uint8_t>(op);
        hdr->flags = 0;
        hdr->roundId = roundId;
        if (probeToken) std::memcpy(hdr->probeToken, probeToken, 16);
        hdr->jsonLen = static_cast<uint16_t>(jsonBytes);
        if (jsonBytes > 0) std::memcpy(buf.data() + sizeof(proto::P2pUpgradeHeader), candidatesJson.data(), jsonBytes);
        return SendRawEncrypted(proto::AppPacketType::P2pUpgradeControl, buf.data(), buf.size(), standby);
    }

    bool MobileTransport::VerifyProbeDirectEncrypted(MobileTransport& probe)
    {
        uint8_t keyCopy[32]{};
        bool hasKey = false;
        const bool encEnabled = m_EncryptionEnabled.load(std::memory_order_acquire);
        {
            std::lock_guard<std::mutex> sl(m_SendMutex);
            if (m_HasMasterKey)
            {
                std::memcpy(keyCopy, m_MasterKey, 32);
                hasKey = true;
            }
        }
        probe.SetEncryptionEnabled(encEnabled);
        if (encEnabled)
        {
            if (!hasKey || !probe.SetSessionKey(keyCopy))
            {
                volatile uint8_t* p = keyCopy;
                for (size_t i = 0; i < sizeof(keyCopy); ++i) p[i] = 0;
                return false;
            }
        }
        {
            volatile uint8_t* p = keyCopy;
            for (size_t i = 0; i < sizeof(keyCopy); ++i) p[i] = 0;
        }

        probe.m_QualityProbe = true;
        const bool passed = relaypath::VerifyProbe(
            [] { return NowMillis(); },
            [&](const proto::P2pPathProbePayload& sample)
            {
                probe.SendRawEncrypted(proto::AppPacketType::P2pPathProbe, &sample, sizeof(sample));
            },
            [&](std::vector<uint8_t>& received) { return probe.ReceiveEncrypted(received, 4); },
            [&] { return m_Closed.load(std::memory_order_acquire); });
        LOGI("Direct media-sized probe: %s", passed ? "passed" : "failed; keeping relay");
        return passed;
    }

    bool MobileTransport::ConfirmProbeOnRelay(uint16_t round, const uint8_t token[16])
    {
        if (!SendUpgradeControl(proto::P2pUpgradeOp::ProbeReady, round, token, "")) return false;
        std::unique_lock<std::mutex> lock(m_UpgradeMutex);
        const auto peerReady = [this, round, token]
        {
            return m_PeerProbeReadyRound == round && std::memcmp(m_PeerProbeReadyToken, token, 16) == 0;
        };
        m_UpgradeCv.wait_for(lock, std::chrono::milliseconds(1000), [&]
        {
            return m_UpgradeStop || m_UpgradeDeclined || peerReady();
        });
        return !m_UpgradeStop && !m_UpgradeDeclined && peerReady();
    }

    void MobileTransport::TickDirectPath()
    {
        const uint64_t promotedAt = m_DirectPromotedAt.load(std::memory_order_acquire);
        if ((GetPeerCaps() & proto::kPeerCapAdaptiveRoute) == 0 ||
            (promotedAt == 0 && !m_RelayMode.load(std::memory_order_acquire))) return;

        const uint64_t now = NowMillis();
        if (now - m_LastStandbyTxMs >= relaypath::kStandbyKeepaliveMs)
        {
            m_LastStandbyTxMs = now;
            SendUpgradeControl(proto::P2pUpgradeOp::RelayKeepalive, 0, m_SessionToken, "", true);
        }

        if (promotedAt == 0 || m_RelayMode.load(std::memory_order_acquire)) return;

        const auto lastDirect = m_LastAuthRxMs.load(std::memory_order_relaxed);
        if (m_DirectHealth.ShouldReturn(now, promotedAt, lastDirect, m_LastStandbyRxMs,
                                        GetFastLossPercentX100(),
                                        m_VideoReassemblyStalled.load(std::memory_order_relaxed)) &&
            SendUpgradeControl(proto::P2pUpgradeOp::ReturnToRelay, 0, m_SessionToken, "", true))
        {
            ReturnToRelay();
        }
    }

    void MobileTransport::ReturnToRelay()
    {
        bool changed;
        {
            std::lock_guard<std::mutex> lock(m_UpgradeMutex);
            m_UpgradeDeclined = true;
            changed = m_DirectPromotedAt.load(std::memory_order_acquire) != 0;
            if (changed)
            {
                m_RelayMode.store(true, std::memory_order_release);
                m_DirectPromotedAt.store(0, std::memory_order_release);
                m_Route.store(static_cast<int32_t>(TransportRoute::CloudRelay), std::memory_order_release);
            }
        }
        m_UpgradeCv.notify_all();
        if (!changed) return;
        StopKcp();
        m_RelayRecvCv.notify_all();
        LOGI("Direct path degraded: switched the active session back to relay");
    }

    int MobileTransport::DetachWinningDirectSocket(
        sockaddr_storage& outPeer,
        socklen_t& outPeerLen,
        int32_t& outRoute,
        uint16_t& outLocalPort,
        portmap::PortMapResult& outPortMap)
    {
        StopKcp();
        int won = m_ActiveSock.exchange(-1, std::memory_order_acq_rel);
        if (won < 0) return -1;
        {
            std::lock_guard<std::mutex> pl(m_PeerAddrMutex);
            outPeer = m_PeerAddr;
            outPeerLen = m_PeerAddrLen;
        }
        outRoute = m_Route.load(std::memory_order_acquire);
        outLocalPort = 0;
        sockaddr_storage localAddr{};
        socklen_t localLen = sizeof(localAddr);
        if (::getsockname(won, reinterpret_cast<sockaddr*>(&localAddr), &localLen) == 0)
        {
            if (localAddr.ss_family == AF_INET)
            {
                outLocalPort = ntohs(reinterpret_cast<const sockaddr_in*>(&localAddr)->sin_port);
            }
            else if (localAddr.ss_family == AF_INET6)
            {
                outLocalPort = ntohs(reinterpret_cast<const sockaddr_in6*>(&localAddr)->sin6_port);
            }
        }
        outPortMap = m_PortMap;
        m_PortMap.mapped = false;
        if (m_Sock4 == won) m_Sock4 = -1;
        if (m_Sock6 == won) m_Sock6 = -1;
        CloseExtraSockets(won);
        CloseExtraV6Sockets(won);
        m_Connected.store(false, std::memory_order_release);
        return won;
    }

    bool MobileTransport::PromoteFromProbeTransport(MobileTransport& probe)
    {
        std::lock_guard<std::mutex> lock(m_UpgradeMutex);
        if (m_UpgradeDeclined || m_UpgradeStop || m_Closed.load(std::memory_order_acquire) || !m_RelayMode.load(std::memory_order_acquire))
        {
            return false;
        }

        sockaddr_storage peerAddr{};
        socklen_t peerLen = 0;
        int32_t wonRoute = 0;
        uint16_t wonLocalPort = 0;
        portmap::PortMapResult wonPortMap;
        int wonSock = probe.DetachWinningDirectSocket(peerAddr, peerLen, wonRoute, wonLocalPort, wonPortMap);
        if (wonSock < 0 || peerLen == 0) return false;

        {
            sockaddr unspec{};
            unspec.sa_family = AF_UNSPEC;
            ::connect(wonSock, &unspec, sizeof(unspec));
        }

        {
            std::lock_guard<std::mutex> pl(m_PeerAddrMutex);
            m_PeerAddr = peerAddr;
            m_PeerAddrLen = peerLen;
        }
        if (peerAddr.ss_family == AF_INET6)
        {
            m_Sock6 = wonSock;
            m_LocalPort6 = wonLocalPort;
        }
        else
        {
            m_Sock4 = wonSock;
            m_LocalPort4 = wonLocalPort;
        }
        m_PortMap = wonPortMap;
        m_UdpConnected.store(false, std::memory_order_release);
        m_LastAuthRxMs.store(NowMillis(), std::memory_order_relaxed);
        m_ActiveSock.store(wonSock, std::memory_order_release);
        m_Route.store(wonRoute, std::memory_order_release);

        m_DirectPromotedAt.store(NowMillis(), std::memory_order_release);
        m_RelayMode.store(false, std::memory_order_release);
        m_RelayRecvCv.notify_all();
        {
            std::lock_guard<std::mutex> rl(m_RelaySendMutex);
            m_RelayAudioSendQueue.clear();
            m_RelayDropSendQueue.clear();
        }

        if (m_KcpEnabled.load(std::memory_order_acquire))
        {
            StartKcp();
        }

        proto::PingPongPayload ping{};
        ping.hdr.type = static_cast<uint8_t>(proto::AppPacketType::Ping);
        ping.timestampUs = NowMicros();
        SendRawEncrypted(proto::AppPacketType::Ping, &ping, sizeof(ping));
        SendRawEncrypted(proto::AppPacketType::Ping, &ping, sizeof(ping));

        const char* routeLabel = wonRoute == 1
                                     ? "LAN-IPv4 Direct"
                                     : (wonRoute == 2 ? "IPv6 Direct" : "IPv4 P2P Direct");
        LOGI("Seamless P2P hot-switch complete: Cloud Relay -> %s (%s)",
             routeLabel, SockAddrToString(peerAddr).c_str());
        return true;
    }

    void MobileTransport::HandleUpgradeControl(const uint8_t* data, size_t len)
    {
        if (!data || len < sizeof(proto::P2pUpgradeHeader)) return;
        const auto* hdr = reinterpret_cast<const proto::P2pUpgradeHeader*>(data);
        if (sizeof(proto::P2pUpgradeHeader) + hdr->jsonLen > len) return;
        const auto op = static_cast<proto::P2pUpgradeOp>(hdr->op);
        std::string candJson(reinterpret_cast<const char*>(data + sizeof(proto::P2pUpgradeHeader)), hdr->jsonLen);

        if (op == proto::P2pUpgradeOp::RelayKeepalive || op == proto::P2pUpgradeOp::ReturnToRelay)
        {
            if ((GetPeerCaps() & proto::kPeerCapAdaptiveRoute) == 0 ||
                hdr->roundId != 0 || hdr->jsonLen != 0 ||
                std::memcmp(hdr->probeToken, m_SessionToken, 16) != 0) return;
            if (op == proto::P2pUpgradeOp::RelayKeepalive) m_LastStandbyRxMs = NowMillis();
            else ReturnToRelay();
            return;
        }

        if (op == proto::P2pUpgradeOp::ProbeReady)
        {
            if ((GetPeerCaps() & proto::kPeerCapAdaptiveRoute) == 0 ||
                hdr->roundId == 0 || hdr->jsonLen != 0) return;
            {
                std::lock_guard<std::mutex> lock(m_UpgradeMutex);
                if (hdr->roundId < m_PeerProbeReadyRound) return;
                m_PeerProbeReadyRound = hdr->roundId;
                std::memcpy(m_PeerProbeReadyToken, hdr->probeToken, 16);
            }
            m_UpgradeCv.notify_all();
            return;
        }

        if (op == proto::P2pUpgradeOp::Decline)
        {
            {
                std::lock_guard<std::mutex> lock(m_UpgradeMutex);
                m_UpgradeDeclined = true;
            }
            m_UpgradeCv.notify_all();
            LOGI("Peer declined background P2P upgrade (RelayOnly); stopping upgrade rounds");
            return;
        }

        if (op == proto::P2pUpgradeOp::Answer && m_LocalRole == proto::PeerRole::Client)
        {
            {
                std::lock_guard<std::mutex> lock(m_UpgradeMutex);
                m_UpgradeAnswerRound = hdr->roundId;
                std::memcpy(m_UpgradeAnswerToken, hdr->probeToken, 16);
                m_UpgradeAnswerCandidates = std::move(candJson);
                m_UpgradeAnswerReady = true;
            }
            m_UpgradeCv.notify_all();
            return;
        }

        if (op == proto::P2pUpgradeOp::Offer && m_LocalRole == proto::PeerRole::Host)
        {
            std::string stunHost;
            uint16_t stunPort = 0;
            bool decline = false;
            std::thread oldHostTh;
            {
                std::lock_guard<std::mutex> lock(m_UpgradeMutex);
                if (m_UpgradeStop || m_Closed.load(std::memory_order_acquire) ||
                    !m_RelayMode.load(std::memory_order_acquire))
                {
                    return;
                }
                if (!m_UpgradeEnabled || m_UpgradeDeclined || (GetPeerCaps() & proto::kPeerCapAdaptiveRoute) == 0)
                {
                    decline = true;
                }
                else
                {
                    if (m_HostUpgradeRunning) return;
                    if (m_HostUpgradeThread.joinable()) oldHostTh = std::move(m_HostUpgradeThread);
                    m_HostUpgradeRunning = true;
                    stunHost = m_UpgradeStunHost;
                    stunPort = m_UpgradeStunPort;
                }
            }
            if (oldHostTh.joinable()) oldHostTh.join();
            if (decline)
            {
                SendUpgradeControl(proto::P2pUpgradeOp::Decline, hdr->roundId, hdr->probeToken, "");
                return;
            }

            std::array<uint8_t, 16> tok{};
            std::memcpy(tok.data(), hdr->probeToken, 16);
            const uint16_t roundId = hdr->roundId;
            std::lock_guard<std::mutex> lock(m_UpgradeMutex);
            if (m_UpgradeStop || m_Closed.load(std::memory_order_acquire) ||
                !m_RelayMode.load(std::memory_order_acquire))
            {
                m_HostUpgradeRunning = false;
                return;
            }
            m_HostUpgradeThread = std::thread([this, roundId, tok, candJson = std::move(candJson), stunHost, stunPort]()
            {
                auto clearRunning = [&]()
                {
                    std::lock_guard<std::mutex> ul(m_UpgradeMutex);
                    m_ActiveUpgradeProbe.reset();
                    m_HostUpgradeRunning = false;
                };

                auto probe = std::make_shared<MobileTransport>();
                probe->SetHostRole();
                probe->SetRoutePreference(
                    m_AllowedRouteMask.load(std::memory_order_acquire),
                    m_LanRank.load(std::memory_order_acquire),
                    m_V6Rank.load(std::memory_order_acquire),
                    m_V4Rank.load(std::memory_order_acquire));
                {
                    std::lock_guard<std::mutex> ul(m_UpgradeMutex);
                    if (m_UpgradeStop || m_Closed.load(std::memory_order_acquire) ||
                        !m_RelayMode.load(std::memory_order_acquire))
                    {
                        m_HostUpgradeRunning = false;
                        return;
                    }
                    m_ActiveUpgradeProbe = probe;
                }

                std::string hostCands;
                if (!probe->InitializeAndProbeStun(stunHost.empty() ? nullptr : stunHost.c_str(),
                                                   stunPort, hostCands, true) ||
                    hostCands.empty() || m_Closed.load(std::memory_order_acquire))
                {
                    probe->Close();
                    clearRunning();
                    return;
                }

                if (!SendUpgradeControl(proto::P2pUpgradeOp::Answer, roundId, tok.data(), hostCands))
                {
                    probe->Close();
                    clearRunning();
                    return;
                }

                int32_t route = 0;
                std::string ep;
                if (probe->ConnectPeerP2P(tok.data(), candJson.c_str(), 2800, route, ep) &&
                    !m_Closed.load(std::memory_order_acquire) &&
                    m_RelayMode.load(std::memory_order_acquire))
                {
                    if (VerifyProbeDirectEncrypted(*probe) && ConfirmProbeOnRelay(roundId, tok.data()))
                    {
                        PromoteFromProbeTransport(*probe);
                    }
                }
                probe->Close();
                clearRunning();
            });
        }
    }

    void MobileTransport::ClientUpgradeLoop()
    {
        constexpr uint16_t kMaxUpgradeRounds = 12;
        for (uint16_t roundId = 1; roundId <= kMaxUpgradeRounds; ++roundId)
        {
            std::string stunHost;
            uint16_t stunPort = 0;
            int32_t waitMs = 0;
            {
                std::unique_lock<std::mutex> lock(m_UpgradeMutex);
                if (roundId == 1)
                {
                    waitMs = m_UpgradeInitialDelayMs;
                }
                else if (roundId <= 4)
                {
                    waitMs = std::min(m_UpgradeIntervalMs, 8000);
                }
                else if (roundId <= 8)
                {
                    waitMs = m_UpgradeIntervalMs;
                }
                else
                {
                    waitMs = std::max(m_UpgradeIntervalMs, 30000);
                }
                m_UpgradeCv.wait_for(lock, std::chrono::milliseconds(waitMs), [this]
                {
                    return m_UpgradeStop || m_UpgradeDeclined || m_Closed.load(std::memory_order_acquire) ||
                           !m_RelayMode.load(std::memory_order_acquire);
                });
                if (m_UpgradeStop || m_UpgradeDeclined || m_Closed.load(std::memory_order_acquire) ||
                    !m_RelayMode.load(std::memory_order_acquire))
                {
                    break;
                }
                stunHost = m_UpgradeStunHost;
                stunPort = m_UpgradeStunPort;
                m_UpgradeAnswerReady = false;
                m_UpgradeAnswerCandidates.clear();
            }

            auto probe = std::make_shared<MobileTransport>();
            probe->SetRoutePreference(
                m_AllowedRouteMask.load(std::memory_order_acquire),
                m_LanRank.load(std::memory_order_acquire),
                m_V6Rank.load(std::memory_order_acquire),
                m_V4Rank.load(std::memory_order_acquire));
            {
                std::lock_guard<std::mutex> lock(m_UpgradeMutex);
                if (m_UpgradeStop || m_Closed.load(std::memory_order_acquire)) break;
                m_ActiveUpgradeProbe = probe;
            }

            std::string clientCands;
            if (!probe->InitializeAndProbeStun(stunHost.empty() ? nullptr : stunHost.c_str(),
                                               stunPort, clientCands, true) ||
                clientCands.empty())
            {
                probe->Close();
                std::lock_guard<std::mutex> lock(m_UpgradeMutex);
                m_ActiveUpgradeProbe.reset();
                continue;
            }
            if ((m_AllowedRouteMask.load(std::memory_order_acquire) & 0x0E) != 0x0E)
            {
                auto eps = ParseCandidatesJson(clientCands.c_str());
                eps.erase(
                    std::remove_if(eps.begin(), eps.end(), [this](const CandidateEndpoint& ep)
                    {
                        return !IsTierAllowed(ep.tier);
                    }),
                    eps.end());
                if (eps.empty())
                {
                    probe->Close();
                    std::lock_guard<std::mutex> lock(m_UpgradeMutex);
                    m_ActiveUpgradeProbe.reset();
                    continue;
                }
                clientCands = BuildCandidatesJson(eps);
            }

            uint8_t probeToken[16]{};
            if (!RandomBytes(probeToken, sizeof(probeToken)))
            {
                const uint64_t t1 = NowMicros();
                const uint64_t t2 = t1 ^ (static_cast<uint64_t>(roundId) << 32) ^ 0x9E3779B97F4A7C15ULL;
                std::memcpy(probeToken, &t1, 8);
                std::memcpy(probeToken + 8, &t2, 8);
            }

            LOGI("Background P2P upgrade round %u/%u starting (gentle router-safe probe)",
                 roundId, kMaxUpgradeRounds);
            if (!SendUpgradeControl(proto::P2pUpgradeOp::Offer, roundId, probeToken, clientCands))
            {
                probe->Close();
                std::lock_guard<std::mutex> lock(m_UpgradeMutex);
                m_ActiveUpgradeProbe.reset();
                break;
            }

            std::string hostCands;
            bool gotAnswer = false;
            {
                std::unique_lock<std::mutex> lock(m_UpgradeMutex);
                m_UpgradeCv.wait_for(lock, std::chrono::milliseconds(5500), [this, roundId]
                {
                    return m_UpgradeStop || m_UpgradeDeclined || m_Closed.load(std::memory_order_acquire) ||
                           !m_RelayMode.load(std::memory_order_acquire) ||
                           (m_UpgradeAnswerReady && m_UpgradeAnswerRound == roundId);
                });
                if (!m_UpgradeStop && !m_UpgradeDeclined && m_UpgradeAnswerReady &&
                    m_UpgradeAnswerRound == roundId &&
                    std::memcmp(m_UpgradeAnswerToken, probeToken, 16) == 0)
                {
                    hostCands = std::move(m_UpgradeAnswerCandidates);
                    m_UpgradeAnswerReady = false;
                    gotAnswer = !hostCands.empty();
                }
            }

            if (gotAnswer && !m_Closed.load(std::memory_order_acquire) &&
                m_RelayMode.load(std::memory_order_acquire))
            {
                int32_t route = 0;
                std::string ep;
                if (probe->ConnectPeerP2P(probeToken, hostCands.c_str(), 2800, route, ep) &&
                    !m_Closed.load(std::memory_order_acquire) &&
                    m_RelayMode.load(std::memory_order_acquire))
                {
                    if (VerifyProbeDirectEncrypted(*probe) && ConfirmProbeOnRelay(roundId, probeToken) &&
                        PromoteFromProbeTransport(*probe))
                    {
                        probe->Close();
                        std::lock_guard<std::mutex> lock(m_UpgradeMutex);
                        m_ActiveUpgradeProbe.reset();
                        break;
                    }
                }
            }

            probe->Close();
            std::lock_guard<std::mutex> lock(m_UpgradeMutex);
            m_ActiveUpgradeProbe.reset();
        }
    }
}
