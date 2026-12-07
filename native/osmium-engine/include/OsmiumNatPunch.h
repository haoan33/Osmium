#pragma once



//








#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <random>
#include <string>
#include <vector>

namespace osmium::natpunch
{
    constexpr uint8_t kPunchFlagNominate = 0x01;
    constexpr uint64_t kRouterPressureCooldownMs = 90ULL * 1000ULL;

    enum class PunchBudgetProfile : uint8_t
    {
        Balanced,
        Conservative
    };

    inline const char* PunchBudgetProfileName(PunchBudgetProfile p)
    {
        return (p == PunchBudgetProfile::Conservative) ? "conservative" : "balanced";
    }

    enum class PeerPortCluster : uint8_t
    {
        Unknown,
        TightPba1k,
        MediumPba4k,
        Wide
    };

    inline PeerPortCluster ClassifyPortCluster(uint16_t h1, uint16_t h2)
    {
        if (h1 < 1024 || h2 < 1024 || h1 == h2) return PeerPortCluster::Unknown;
        const int diff = std::abs(static_cast<int>(h1) - static_cast<int>(h2));
        if (diff <= 512 || (diff <= 1024 && (h1 >> 10) == (h2 >> 10))) return PeerPortCluster::TightPba1k;
        if (diff <= 4096) return PeerPortCluster::MediumPba4k;
        return PeerPortCluster::Wide;
    }

    
    
    
    
    inline std::atomic<bool>& ConservativePunchOverrideFlag()
    {
        static std::atomic<bool> flag{false};
        return flag;
    }

    inline std::atomic<uint64_t>& RouterPressureUntilMsFlag()
    {
        static std::atomic<uint64_t> untilMs{0};
        return untilMs;
    }

    inline void SetConservativePunchMode(bool enabled)
    {
        ConservativePunchOverrideFlag().store(enabled, std::memory_order_relaxed);
    }

    inline bool IsConservativePunchOverride()
    {
        return ConservativePunchOverrideFlag().load(std::memory_order_relaxed);
    }

    inline void RecordRouterNatPressure(uint64_t nowMs, uint64_t cooldownMs = kRouterPressureCooldownMs)
    {
        const uint64_t target = nowMs + cooldownMs;
        uint64_t prev = RouterPressureUntilMsFlag().load(std::memory_order_relaxed);
        while (prev < target &&
               !RouterPressureUntilMsFlag().compare_exchange_weak(prev, target, std::memory_order_relaxed))
        {
        }
    }

    inline void ClearRouterNatPressure()
    {
        RouterPressureUntilMsFlag().store(0, std::memory_order_relaxed);
    }

    inline PunchBudgetProfile GetEffectivePunchProfile(uint64_t nowMs)
    {
        if (IsConservativePunchOverride()) return PunchBudgetProfile::Conservative;
        if (nowMs < RouterPressureUntilMsFlag().load(std::memory_order_relaxed))
        {
            return PunchBudgetProfile::Conservative;
        }
        return PunchBudgetProfile::Balanced;
    }

    enum class NatKind : uint8_t
    {
        Unknown,
        Cone,
        SymEasy,
        SymHard
    };

    enum class NatFiltering : uint8_t
    {
        Unknown,
        FullCone,
        RestrictedCone,
        PortRestricted
    };

    inline const char* NatKindName(NatKind k)
    {
        switch (k)
        {
        case NatKind::Cone: return "cone";
        case NatKind::SymEasy: return "sym-easy";
        case NatKind::SymHard: return "sym-hard";
        default: return "unknown";
        }
    }

    inline const char* NatFilteringName(NatFiltering f)
    {
        switch (f)
        {
        case NatFiltering::FullCone: return "full-cone";
        case NatFiltering::RestrictedCone: return "restricted-cone";
        case NatFiltering::PortRestricted: return "port-restricted";
        default: return "unknown";
        }
    }

    struct StunObservation
    {
        int sendSeq = -1; 
        uint32_t serverIp = 0; 
        uint16_t serverPort = 0;
        uint32_t mappedIp = 0; 
        uint16_t mappedPort = 0;
    };

    struct NatInfo
    {
        NatKind kind = NatKind::Unknown;
        NatFiltering filtering = NatFiltering::Unknown;
        int delta = 0; 
        uint32_t publicIp = 0; 
        uint16_t basePort = 0; 
        uint16_t portSpan = 0; 
        bool portPreserving = false; 
    };

    constexpr int kMaxEasyStep = 15;
    constexpr int kMaxEasySpan = 32;
    constexpr const char* kNatTypePrefix = "nat-s";

    inline NatInfo ClassifyNat(const std::vector<StunObservation>& raw, uint16_t extraBindPort = 0,
                               uint16_t localPrimaryPort = 0, uint16_t extraLocalPort = 0)
    {
        std::vector<StunObservation> obs;
        for (const auto& o : raw)
        {
            if (o.mappedPort == 0) continue;
            bool dup = false;
            for (const auto& e : obs)
            {
                if (e.serverIp == o.serverIp && e.serverPort == o.serverPort)
                {
                    dup = true;
                    break;
                }
            }
            if (!dup) obs.push_back(o);
        }

        NatInfo info;
        if (obs.empty()) return info;

        
        
        
        
        struct IpGroup
        {
            uint32_t ip = 0;
            int minSeq = 0x7fffffff;
            std::vector<StunObservation> items;
        };
        std::vector<IpGroup> groups;
        for (const auto& o : obs)
        {
            IpGroup* found = nullptr;
            for (auto& g : groups)
            {
                if (g.ip == o.mappedIp)
                {
                    found = &g;
                    break;
                }
            }
            if (!found)
            {
                groups.push_back(IpGroup{o.mappedIp, o.sendSeq >= 0 ? o.sendSeq : 0x7fffffff, {o}});
            }
            else
            {
                if (o.sendSeq >= 0 && o.sendSeq < found->minSeq) found->minSeq = o.sendSeq;
                found->items.push_back(o);
            }
        }

        const IpGroup* bestGroup = &groups.front();
        for (const auto& g : groups)
        {
            if (g.items.size() > bestGroup->items.size() ||
                (g.items.size() == bestGroup->items.size() && g.minSeq < bestGroup->minSeq))
            {
                bestGroup = &g;
            }
        }

        const std::vector<StunObservation>& active =
            (groups.size() == 1 || bestGroup->items.size() >= 2) ? bestGroup->items : obs;

        const StunObservation* latest = &active.front();
        for (const auto& o : active)
        {
            if (o.sendSeq > latest->sendSeq) latest = &o;
        }
        info.publicIp = latest->mappedIp;
        info.basePort = latest->mappedPort;
        if (obs.size() < 2) return info;

        
        if (groups.size() > 1 && bestGroup->items.size() < 2)
        {
            info.kind = NatKind::SymHard;
            info.portSpan = 65535;
            if (extraBindPort >= 1024 && extraLocalPort >= 1024 && extraBindPort == extraLocalPort)
            {
                bool primaryMatched = (localPrimaryPort == 0);
                if (!primaryMatched)
                {
                    for (const auto& o : active)
                    {
                        if (o.mappedPort == localPrimaryPort)
                        {
                            primaryMatched = true;
                            break;
                        }
                    }
                }
                if (primaryMatched)
                {
                    info.portPreserving = true;
                }
            }
            return info;
        }

        bool samePort = true;
        uint16_t minPort = active.front().mappedPort;
        uint16_t maxPort = active.front().mappedPort;
        for (const auto& o : active)
        {
            samePort &= (o.mappedPort == active.front().mappedPort);
            minPort = (std::min)(minPort, o.mappedPort);
            maxPort = (std::max)(maxPort, o.mappedPort);
        }
        uint16_t effMin = minPort;
        uint16_t effMax = maxPort;
        if (extraBindPort != 0)
        {
            effMin = (std::min)(effMin, extraBindPort);
            effMax = (std::max)(effMax, extraBindPort);
        }
        info.portSpan = static_cast<uint16_t>(effMax - effMin);
        if (samePort)
        {
            if (std::any_of(active.begin(), active.end(), [&](const StunObservation& o)
            {
                return o.serverIp != active.front().serverIp;
            }))
            {
                info.kind = NatKind::Cone;
            }
            return info;
        }

        info.kind = NatKind::SymHard;

        
        
        
        
        if (extraBindPort >= 1024 && extraLocalPort >= 1024 && extraBindPort == extraLocalPort)
        {
            bool primaryMatched = (localPrimaryPort == 0);
            if (!primaryMatched)
            {
                for (const auto& o : active)
                {
                    if (o.mappedPort == localPrimaryPort)
                    {
                        primaryMatched = true;
                        break;
                    }
                }
            }
            if (primaryMatched)
            {
                info.portPreserving = true;
            }
        }

        
        std::vector<StunObservation> seq;
        for (const auto& o : active)
        {
            if (o.sendSeq >= 0) seq.push_back(o);
        }
        std::sort(seq.begin(), seq.end(),
                  [](const StunObservation& a, const StunObservation& b) { return a.sendSeq < b.sendSeq; });

        int seqDelta = 0;
        bool seqMonotonic = false;
        if (seq.size() >= 2)
        {
            int sumPorts = 0, sumSeq = 0, sign = 0;
            bool ok = true;
            for (size_t i = 1; i < seq.size(); ++i)
            {
                const int dp = static_cast<int>(seq[i].mappedPort) - static_cast<int>(seq[i - 1].mappedPort);
                const int ds = seq[i].sendSeq - seq[i - 1].sendSeq;
                if (dp == 0 || ds <= 0 || std::abs(dp) > kMaxEasyStep * ds)
                {
                    ok = false;
                    break;
                }
                const int s = dp > 0 ? 1 : -1;
                if (sign != 0 && s != sign)
                {
                    ok = false;
                    break;
                }
                sign = s;
                sumPorts += dp;
                sumSeq += ds;
            }
            if (ok && sign != 0 && sumSeq > 0)
            {
                seqDelta = (sumPorts + sign * (sumSeq / 2)) / sumSeq;
                if (seqDelta == 0) seqDelta = sign;
                seqDelta = std::clamp(seqDelta, -kMaxEasyStep, kMaxEasyStep);
                seqMonotonic = true;
            }
        }

        
        
        
        if (extraBindPort != 0 && static_cast<int>(maxPort) - static_cast<int>(minPort) <= kMaxEasySpan)
        {
            if (extraBindPort > maxPort && static_cast<int>(extraBindPort - maxPort) < 100)
            {
                info.kind = NatKind::SymEasy;
                info.delta = (seqMonotonic && seqDelta > 0) ? seqDelta : 1;
                info.basePort = extraBindPort;
                return info;
            }
            if (extraBindPort < minPort && static_cast<int>(minPort - extraBindPort) < 100)
            {
                info.kind = NatKind::SymEasy;
                info.delta = (seqMonotonic && seqDelta < 0) ? seqDelta : -1;
                info.basePort = extraBindPort;
                return info;
            }
            
            return info;
        }

        if (seqMonotonic)
        {
            info.kind = NatKind::SymEasy;
            info.delta = seqDelta;
        }
        return info;
    }

    
    
    
    inline uint16_t NatCandidatePort(const std::vector<StunObservation>& obs, uint16_t srflxPort,
                                     uint32_t targetIp = 0, uint16_t preferredPort = 0,
                                     bool pickFarthest = false)
    {
        if (pickFarthest)
        {
            int bestDist = -1;
            uint16_t farthest = 0;
            for (const auto& o : obs)
            {
                if (o.mappedPort == 0 || o.mappedPort == srflxPort) continue;
                if (targetIp != 0 && o.mappedIp != targetIp) continue;
                const int d = std::abs(static_cast<int>(o.mappedPort) - static_cast<int>(srflxPort));
                if (d > bestDist)
                {
                    bestDist = d;
                    farthest = o.mappedPort;
                }
            }
            if (farthest != 0) return farthest;
        }
        if (preferredPort != 0 && preferredPort != srflxPort) return preferredPort;
        int bestSeq = -2;
        uint16_t port = 0;
        for (const auto& o : obs)
        {
            if (o.mappedPort == 0 || o.mappedPort == srflxPort) continue;
            if (targetIp != 0 && o.mappedIp != targetIp) continue;
            if (o.sendSeq > bestSeq)
            {
                bestSeq = o.sendSeq;
                port = o.mappedPort;
            }
        }
        return port;
    }

    inline std::string EncodeNatType(const NatInfo& info)
    {
        if (info.kind == NatKind::SymHard) return info.portPreserving ? "nat-shp" : "nat-sh";
        if (info.kind != NatKind::SymEasy) return {};
        char buf[16];
        std::snprintf(buf, sizeof(buf), "nat-s%+d", info.delta);
        return buf;
    }

    inline bool DecodeNatType(const std::string& type, NatKind& kind, int& delta,
                              bool* outPortPreserving = nullptr)
    {
        if (outPortPreserving) *outPortPreserving = false;
        if (type.rfind(kNatTypePrefix, 0) != 0) return false;
        const std::string rest = type.substr(5);
        if (rest == "h")
        {
            kind = NatKind::SymHard;
            delta = 0;
            return true;
        }
        if (rest == "hp")
        {
            kind = NatKind::SymHard;
            delta = 0;
            if (outPortPreserving) *outPortPreserving = true;
            return true;
        }
        if (rest.size() < 2 || (rest[0] != '+' && rest[0] != '-')) return false;
        char* end = nullptr;
        const long d = std::strtol(rest.c_str(), &end, 10);
        if (!end || *end != '\0' || d == 0 || std::labs(d) > kMaxEasyStep) return false;
        kind = NatKind::SymEasy;
        delta = static_cast<int>(d);
        return true;
    }

    enum class PunchMode : uint8_t
    {
        Standard,           
        SymToCone_SymSide,  
        SymToCone_ConeSide, 
        BothEasySym,        
        PortPreservingBoth, 
        SymToSymHard        
    };

    inline const char* PunchModeName(PunchMode mode)
    {
        switch (mode)
        {
        case PunchMode::SymToCone_SymSide: return "sym->cone(sym)";
        case PunchMode::SymToCone_ConeSide: return "sym->cone(cone)";
        case PunchMode::BothEasySym: return "easy-sym<->easy-sym";
        case PunchMode::PortPreservingBoth: return "port-preserving<->port-preserving";
        case PunchMode::SymToSymHard: return "sym<->sym-hard";
        default: return "standard";
        }
    }

    
    
    inline uint16_t DeterministicPunchBasePort(const uint8_t sessionToken[16])
    {
        uint32_t h = 2166136261u;
        if (sessionToken)
        {
            for (int i = 0; i < 16; ++i)
            {
                h ^= sessionToken[i];
                h *= 16777619u;
            }
        }
        return static_cast<uint16_t>(41000u + (h % 16000u));
    }

    struct PunchPlan
    {
        PunchMode mode = PunchMode::Standard;
        PunchBudgetProfile profile = PunchBudgetProfile::Balanced;
        int extraSockets = 0;               
        bool useDeterministicLocalPorts = false; 
        bool sweepPorts = false;            
        int sweepPortsPerSocket = 0;        
        int sweepPortsPerSocketRetry = 0;   
        int sweepSpreadMs = 1800;           
        int sweepDelayMs = 0;               
        bool sprayPeerPorts = false;        
        std::vector<uint16_t> peerPorts;
        std::vector<uint16_t> anchorWave0;  
        std::vector<uint16_t> anchorWave1;  
        int anchorWave1DelayMs = 300;
        int minTimeoutMs = 0;

        bool IsDefault() const { return mode == PunchMode::Standard; }
    };

    inline int SweepPortsForAttempt(const PunchPlan& plan, int attempt)
    {
        return (attempt <= 1) ? plan.sweepPortsPerSocket : plan.sweepPortsPerSocketRetry;
    }

    constexpr int kSprayIntervalMs = 140;

    
    
    
    
    
    
    
    constexpr int kSymToConeSockets = 144;
    constexpr int kSymToConeSocketsConservative = 80;
    constexpr int kSymToConeSocketsPba = 64;
    constexpr int kSymToConeSocketsPbaConservative = 32;
    constexpr int kSymToConeSweepPorts = 3200;
    constexpr int kSymToConeSweepPortsConservative = 1600;
    constexpr int kSymToConeSweepPortsPba = 1536;
    constexpr int kSymToConeSweepPortsPbaConservative = 768;
    constexpr int kSymToConeSweepSpreadMs = 2200;

    constexpr int kBothEasySymSockets = 112;
    constexpr int kBothEasySymSocketsConservative = 80;
    constexpr int kBothEasySymFallbackPortsPerSocket = 24;
    constexpr int kBothEasySymFallbackPortsPerSocketRetry = 16;
    constexpr int kBothEasySymFallbackSpreadMs = 1800;

    constexpr int kHardSymSocketsPba4k = 56;
    constexpr int kHardSymPortsPba4k = 36;
    constexpr int kHardSymPortsPba4kRetry = 28;
    constexpr int kHardSymSpreadMsPba4k = 2200;

    constexpr int kHardSymSocketsPba1k = 40;
    constexpr int kHardSymPortsPba1k = 36;
    constexpr int kHardSymPortsPba1kRetry = 28;
    constexpr int kHardSymSpreadMsPba1k = 2100;

    constexpr int kHardSymSocketsWide = 48;
    constexpr int kHardSymPortsWide = 28;
    constexpr int kHardSymPortsWideRetry = 24;
    constexpr int kHardSymSpreadMsWide = 2400;

    constexpr int kHardSymSocketsConservative = 28;
    constexpr int kHardSymPortsConservative = 22;
    constexpr int kHardSymPortsConservativeRetry = 14;
    constexpr int kHardSymSpreadMsConservative = 2100;

    
    constexpr int kHardSymSockets = kHardSymSocketsPba4k;
    constexpr int kHardSymPortsPerSocket = kHardSymPortsPba4k;
    constexpr int kHardSymSpreadMs = kHardSymSpreadMsPba4k;
    constexpr int kBlastSockets = kSymToConeSockets;
    constexpr int kBlastPortsPerSocket = kHardSymPortsPerSocket;
    constexpr int kBlastSpreadMs = kHardSymSpreadMs;

    inline std::vector<uint16_t> PredictWindow(uint16_t base, int delta, int maxPorts, int backMargin = 0)
    {
        std::vector<uint16_t> out;
        if (base == 0 || delta == 0 || maxPorts <= 0) return out;
        const int sign = delta > 0 ? 1 : -1;
        const int step = std::abs(delta);
        const int span = (std::min)(maxPorts, (std::max)(step * 40, 120));

        
        
        if (step > 1)
        {
            for (int k = step; k <= span; k += step)
            {
                const int p = static_cast<int>(base) + sign * k;
                if (p < 1024 || p > 65535) break;
                out.push_back(static_cast<uint16_t>(p));
            }
            for (int k = 1; k <= span; ++k)
            {
                if ((k % step) == 0) continue;
                const int p = static_cast<int>(base) + sign * k;
                if (p < 1024 || p > 65535) break;
                out.push_back(static_cast<uint16_t>(p));
            }
        }
        else
        {
            for (int k = 1; k <= span; ++k)
            {
                const int p = static_cast<int>(base) + sign * k;
                if (p < 1024 || p > 65535) break;
                out.push_back(static_cast<uint16_t>(p));
            }
        }

        for (int b = 1; b <= backMargin; ++b)
        {
            const int p = static_cast<int>(base) - sign * b;
            if (p < 1024 || p > 65535) break;
            out.push_back(static_cast<uint16_t>(p));
        }
        return out;
    }

    
    
    
    
    inline std::vector<uint16_t> BuildEasySymAnchorBand(uint16_t base, int delta, int stepOffset)
    {
        std::vector<uint16_t> out;
        if (base == 0 || delta == 0) return out;
        const int clampedDelta = std::clamp(delta, -kMaxEasyStep, kMaxEasyStep);
        const int target = std::clamp(static_cast<int>(base) + stepOffset * clampedDelta, 1024, 65535);
        out.push_back(static_cast<uint16_t>(target));
        return out;
    }

    
    
    
    
    
    
    
    
    
    
    
    
    
    inline PunchPlan PlanPunch(
        const NatInfo& local,
        NatKind peerKind,
        int peerDelta,
        uint16_t peerBasePort,
        uint16_t peerAltPort = 0,
        PunchBudgetProfile profile = PunchBudgetProfile::Balanced,
        bool peerPortPreserving = false,
        int attempt = 1)
    {
        auto isSym = [](NatKind k) { return k == NatKind::SymEasy || k == NatKind::SymHard; };
        const bool localSym = isSym(local.kind);
        const bool peerSym = isSym(peerKind);
        const bool conservative = (profile == PunchBudgetProfile::Conservative);

        PunchPlan plan;
        plan.profile = profile;
        if (!localSym && !peerSym)
        {
            return plan; 
        }

        
        
        if (localSym && peerSym)
        {
            const bool localPp = (local.kind == NatKind::SymHard && local.portPreserving);
            const bool peerPp = (peerKind == NatKind::SymHard && peerPortPreserving);
            if (localPp && peerPp)
            {
                plan.mode = PunchMode::PortPreservingBoth;
                plan.extraSockets = 24;
                plan.useDeterministicLocalPorts = true;
                plan.sweepPorts = false;
                plan.minTimeoutMs = 2000;
                return plan;
            }
            if (localPp && !peerPp)
            {
                plan.mode = PunchMode::SymToCone_ConeSide;
                plan.extraSockets = 0;
                plan.sweepPorts = true;
                plan.sweepPortsPerSocket = conservative ? kSymToConeSweepPortsConservative : kSymToConeSweepPorts;
                plan.sweepPortsPerSocketRetry = plan.sweepPortsPerSocket;
                plan.sweepSpreadMs = conservative ? 2000 : kSymToConeSweepSpreadMs;
                if (peerKind == NatKind::SymEasy && peerDelta != 0 && peerBasePort != 0)
                {
                    plan.peerPorts = PredictWindow(peerBasePort, peerDelta, conservative ? 280 : 480, 24);
                    plan.sprayPeerPorts = true;
                    plan.sweepDelayMs = 350;
                }
                plan.minTimeoutMs = 2600;
                return plan;
            }
            if (!localPp && peerPp)
            {
                const bool localTightPba = (local.portSpan > 0 && local.portSpan <= 1024);
                plan.mode = PunchMode::SymToCone_SymSide;
                plan.extraSockets = localTightPba
                                        ? (conservative ? kSymToConeSocketsPbaConservative : kSymToConeSocketsPba)
                                        : (conservative ? kSymToConeSocketsConservative : kSymToConeSockets);
                plan.sweepPorts = false;
                plan.minTimeoutMs = 2600;
                return plan;
            }
        }

        if (localSym && !peerSym)
        {
            const bool localTightPba = (local.portSpan > 0 && local.portSpan <= 1024);
            plan.mode = PunchMode::SymToCone_SymSide;
            plan.extraSockets = localTightPba
                                    ? (conservative ? kSymToConeSocketsPbaConservative : kSymToConeSocketsPba)
                                    : (conservative ? kSymToConeSocketsConservative : kSymToConeSockets);
            if (peerKind == NatKind::Unknown && attempt >= 2)
            {
                // Unknown peer may be symmetric behind an external WiFi whose STUN probe failed;
                // retry with a focused neighbor sweep instead of repeating a blind 1-port spray.
                plan.extraSockets = (std::min)(plan.extraSockets, conservative ? 24 : 32);
                plan.sweepPorts = true;
                plan.sweepPortsPerSocket = conservative ? 12 : 16;
                plan.sweepPortsPerSocketRetry = plan.sweepPortsPerSocket;
                plan.sweepSpreadMs = 1400;
                plan.sweepDelayMs = 0;
            }
            else
            {
                plan.sweepPorts = false;
            }
            plan.minTimeoutMs = 2600;
            return plan;
        }

        if (!localSym && peerSym)
        {
            const PeerPortCluster peerCluster = ClassifyPortCluster(peerBasePort, peerAltPort);
            const bool peerTightPba = (peerCluster == PeerPortCluster::TightPba1k);
            plan.mode = PunchMode::SymToCone_ConeSide;
            plan.extraSockets = 0;
            plan.sweepPorts = true;
            plan.sweepPortsPerSocket = peerTightPba
                                           ? (conservative ? kSymToConeSweepPortsPbaConservative : kSymToConeSweepPortsPba)
                                           : (conservative ? kSymToConeSweepPortsConservative : kSymToConeSweepPorts);
            plan.sweepPortsPerSocketRetry = plan.sweepPortsPerSocket;
            plan.sweepSpreadMs = (conservative || peerTightPba) ? 2000 : kSymToConeSweepSpreadMs;
            if (peerKind == NatKind::SymEasy && peerDelta != 0 && peerBasePort != 0)
            {
                plan.peerPorts = PredictWindow(peerBasePort, peerDelta, conservative ? 280 : 480, 24);
                plan.sprayPeerPorts = true;
                plan.sweepDelayMs = 350;
            }
            else if (local.filtering == NatFiltering::FullCone ||
                     local.filtering == NatFiltering::RestrictedCone)
            {
                
                plan.sweepDelayMs = 120;
            }
            else if (local.filtering == NatFiltering::PortRestricted)
            {
                plan.sweepDelayMs = 40;
            }
            plan.minTimeoutMs = 2600;
            return plan;
        }

        
        if (local.kind == NatKind::SymEasy && peerKind == NatKind::SymEasy &&
            peerDelta != 0 && peerBasePort != 0)
        {
            
            
            
            plan.mode = PunchMode::BothEasySym;
            plan.extraSockets = conservative ? kBothEasySymSocketsConservative : kBothEasySymSockets;
            plan.anchorWave0 = BuildEasySymAnchorBand(peerBasePort, peerDelta, conservative ? 35 : 45);
            plan.anchorWave1 = BuildEasySymAnchorBand(peerBasePort, peerDelta, conservative ? 125 : 165);
            plan.anchorWave1DelayMs = 300;
            plan.peerPorts = PredictWindow(peerBasePort, peerDelta, conservative ? 140 : 240, 12);
            plan.sweepPorts = true;
            plan.sweepDelayMs = 600;
            plan.sweepPortsPerSocket = conservative ? 12 : kBothEasySymFallbackPortsPerSocket;
            plan.sweepPortsPerSocketRetry = conservative ? 8 : kBothEasySymFallbackPortsPerSocketRetry;
            plan.sweepSpreadMs = kBothEasySymFallbackSpreadMs;
            plan.minTimeoutMs = 2600;
            return plan;
        }

        plan.mode = PunchMode::SymToSymHard;
        plan.sweepPorts = true;
        plan.minTimeoutMs = 2600;

        const bool isHardVsEasy = (local.kind == NatKind::SymEasy) != (peerKind == NatKind::SymEasy);
        if (isHardVsEasy)
        {
            if (peerKind == NatKind::SymEasy && peerDelta != 0 && peerBasePort != 0)
            {
                plan.extraSockets = conservative ? 24 : 48;
                plan.peerPorts = PredictWindow(peerBasePort, peerDelta, conservative ? 80 : 96, 8);
                plan.sprayPeerPorts = true;
                plan.sweepDelayMs = 250;
                plan.sweepPortsPerSocket = conservative ? 20 : 32;
                plan.sweepPortsPerSocketRetry = conservative ? 14 : 24;
                plan.sweepSpreadMs = 2200;
            }
            else
            {
                plan.extraSockets = conservative ? 28 : 48;
                plan.sweepPortsPerSocket = conservative ? 20 : 34;
                plan.sweepPortsPerSocketRetry = conservative ? 14 : 26;
                plan.sweepSpreadMs = 2200;
            }
            return plan;
        }

        
        
        
        const PeerPortCluster peerCluster = ClassifyPortCluster(peerBasePort, peerAltPort);
        const bool localWide = (local.portSpan > 4096);
        const bool localTight1k = (local.portSpan > 0 && local.portSpan <= 1024);

        if (peerCluster == PeerPortCluster::Wide)
        {
            if (!conservative && localTight1k)
            {
                // Local tight PBA (<1k) attacking a wide peer: spend extra probes across [1024..65535].
                plan.extraSockets = 64;
                plan.sweepPortsPerSocket = 44;
                plan.sweepPortsPerSocketRetry = 32;
                plan.sweepSpreadMs = 2400;
            }
            else
            {
                plan.extraSockets = conservative ? 24 : kHardSymSocketsWide;
                plan.sweepPortsPerSocket = conservative ? 18 : kHardSymPortsWide;
                plan.sweepPortsPerSocketRetry = conservative ? 12 : kHardSymPortsWideRetry;
                plan.sweepSpreadMs = kHardSymSpreadMsWide;
            }
            return plan;
        }

        if (localWide && (peerCluster == PeerPortCluster::TightPba1k || peerCluster == PeerPortCluster::MediumPba4k))
        {
            // Wide local NAT attacking a clustered peer: densely cover the peer's narrow cluster.
            plan.extraSockets = conservative ? 32 : 80;
            plan.sweepPortsPerSocket = conservative ? 20 : 36;
            plan.sweepPortsPerSocketRetry = conservative ? 16 : 28;
            plan.sweepSpreadMs = 2300;
            return plan;
        }

        if (localWide)
        {
            plan.extraSockets = conservative ? 24 : kHardSymSocketsWide;
            plan.sweepPortsPerSocket = conservative ? 18 : kHardSymPortsWide;
            plan.sweepPortsPerSocketRetry = conservative ? 12 : kHardSymPortsWideRetry;
            plan.sweepSpreadMs = kHardSymSpreadMsWide;
            return plan;
        }

        if (conservative)
        {
            plan.extraSockets = kHardSymSocketsConservative;
            plan.sweepPortsPerSocket = kHardSymPortsConservative;
            plan.sweepPortsPerSocketRetry = kHardSymPortsConservativeRetry; 
            plan.sweepSpreadMs = kHardSymSpreadMsConservative;
            return plan;
        }

        if (peerCluster == PeerPortCluster::TightPba1k && (localTight1k || local.portSpan == 0))
        {
            plan.extraSockets = kHardSymSocketsPba1k;
            plan.sweepPortsPerSocket = kHardSymPortsPba1k;
            plan.sweepPortsPerSocketRetry = kHardSymPortsPba1kRetry; 
            plan.sweepSpreadMs = kHardSymSpreadMsPba1k;
            return plan;
        }

        if (peerCluster == PeerPortCluster::MediumPba4k || peerCluster == PeerPortCluster::TightPba1k)
        {
            plan.extraSockets = kHardSymSocketsPba4k;
            plan.sweepPortsPerSocket = kHardSymPortsPba4k;
            plan.sweepPortsPerSocketRetry = kHardSymPortsPba4kRetry; 
            plan.sweepSpreadMs = kHardSymSpreadMsPba4k;
            return plan;
        }

        
        plan.extraSockets = 48;
        plan.sweepPortsPerSocket = 32;
        plan.sweepPortsPerSocketRetry = 24;
        plan.sweepSpreadMs = 2200;
        return plan;
    }

    
    
    
    
    
    
    
    class PortSweep
    {
    public:
        PortSweep(uint16_t hintPort1 = 0, uint16_t hintPort2 = 0,
                  const std::vector<uint16_t>& predictedPorts = {})
        {
            constexpr uint16_t kMinPort = 1024;
            constexpr uint16_t kMaxPort = 65535;
            constexpr size_t kTotalPorts = kMaxPort - kMinPort + 1;

            std::random_device rd;
            std::mt19937 rng((static_cast<uint32_t>(rd()) << 1) ^ static_cast<uint32_t>(rd()));

            auto validHint = [](uint16_t p) { return p >= kMinPort; };
            const bool hasH1 = validHint(hintPort1);
            const bool hasH2 = validHint(hintPort2);

            if (!hasH1 && !hasH2 && predictedPorts.empty())
            {
                m_Ports.resize(kTotalPorts);
                std::iota(m_Ports.begin(), m_Ports.end(), kMinPort);
                std::shuffle(m_Ports.begin(), m_Ports.end(), rng);
                m_Cursor = rng() % m_Ports.size();
                return;
            }

            std::vector<uint8_t> used(kTotalPorts, 0);
            m_Ports.reserve(kTotalPorts);
            for (uint16_t port : predictedPorts)
            {
                if (port < kMinPort || used[port - kMinPort]) continue;
                used[port - kMinPort] = 1;
                m_Ports.push_back(port);
            }
            auto appendRange = [&](uint16_t lo, uint16_t hi)
            {
                if (lo < kMinPort) lo = kMinPort;
                if (hi > kMaxPort) hi = kMaxPort;
                if (lo > hi) return;
                std::vector<uint16_t> chunk;
                chunk.reserve(static_cast<size_t>(hi - lo + 1));
                for (uint32_t p = lo; p <= hi; ++p)
                {
                    if (!used[p - kMinPort])
                    {
                        used[p - kMinPort] = 1;
                        chunk.push_back(static_cast<uint16_t>(p));
                    }
                }
                std::shuffle(chunk.begin(), chunk.end(), rng);
                m_Ports.insert(m_Ports.end(), chunk.begin(), chunk.end());
            };

            
            
            
            if (hasH1 && hasH2)
            {
                const int diff = std::abs(static_cast<int>(hintPort1) - static_cast<int>(hintPort2));
                const uint16_t minH = (std::min)(hintPort1, hintPort2);
                const uint16_t maxH = (std::max)(hintPort1, hintPort2);
                if (diff <= 256 && (hintPort1 >> 8) == (hintPort2 >> 8))
                {
                    const uint16_t blkLo = static_cast<uint16_t>(hintPort1 & ~255u);
                    appendRange(blkLo, static_cast<uint16_t>(blkLo + 255u));
                }
                if (diff <= 256)
                {
                    // Search tightly around [minH, maxH] before widening to 512+ power-of-2 blocks.
                    const int lo = (std::max)(static_cast<int>(kMinPort), static_cast<int>(minH) - 48);
                    const int hi = (std::min)(static_cast<int>(kMaxPort), static_cast<int>(maxH) + 48);
                    appendRange(static_cast<uint16_t>(lo), static_cast<uint16_t>(hi));
                }
                if (diff <= 512 && (hintPort1 >> 9) == (hintPort2 >> 9))
                {
                    const uint16_t blkLo = static_cast<uint16_t>(hintPort1 & ~511u);
                    appendRange(blkLo, static_cast<uint16_t>(blkLo + 511u));
                }
                if (diff <= 1024 && (hintPort1 >> 10) == (hintPort2 >> 10))
                {
                    const uint16_t blkLo = static_cast<uint16_t>(hintPort1 & ~1023u);
                    appendRange(blkLo, static_cast<uint16_t>(blkLo + 1023u));
                }
                if (diff <= 2048 && (hintPort1 >> 11) == (hintPort2 >> 11))
                {
                    const uint16_t blkLo = static_cast<uint16_t>(hintPort1 & ~2047u);
                    appendRange(blkLo, static_cast<uint16_t>(blkLo + 2047u));
                }
                if (diff <= 4096 && (hintPort1 >> 12) == (hintPort2 >> 12))
                {
                    const uint16_t blkLo = static_cast<uint16_t>(hintPort1 & ~4095u);
                    appendRange(blkLo, static_cast<uint16_t>(blkLo + 4095u));
                }
                if (diff <= 1024)
                {
                    const int lo = (std::max)(static_cast<int>(kMinPort), static_cast<int>(minH) - 256);
                    const int hi = (std::min)(static_cast<int>(kMaxPort), static_cast<int>(maxH) + 256);
                    appendRange(static_cast<uint16_t>(lo), static_cast<uint16_t>(hi));
                    const int lo1k = (std::max)(static_cast<int>(kMinPort), static_cast<int>(minH) - 1024);
                    const int hi1k = (std::min)(static_cast<int>(kMaxPort), static_cast<int>(maxH) + 1024);
                    appendRange(static_cast<uint16_t>(lo1k), static_cast<uint16_t>(hi1k));
                }
                if (diff <= 4096)
                {
                    const int lo = (std::max)(static_cast<int>(kMinPort), static_cast<int>(minH) - 2048);
                    const int hi = (std::min)(static_cast<int>(kMaxPort), static_cast<int>(maxH) + 2048);
                    appendRange(static_cast<uint16_t>(lo), static_cast<uint16_t>(hi));
                }
                else
                {
                    // Keep anchor neighborhoods compact when hints span >4k so most budget covers [1024..65535].
                    appendRange(static_cast<uint16_t>((std::max)(static_cast<int>(kMinPort), static_cast<int>(hintPort1) - 96)),
                                static_cast<uint16_t>((std::min)(static_cast<int>(kMaxPort), static_cast<int>(hintPort1) + 96)));
                    appendRange(static_cast<uint16_t>((std::max)(static_cast<int>(kMinPort), static_cast<int>(hintPort2) - 96)),
                                static_cast<uint16_t>((std::min)(static_cast<int>(kMaxPort), static_cast<int>(hintPort2) + 96)));
                }
            }
            else if (hasH1 && !hasH2)
            {
                const int loTight = (std::max)(static_cast<int>(kMinPort), static_cast<int>(hintPort1) - 192);
                const int hiTight = (std::min)(static_cast<int>(kMaxPort), static_cast<int>(hintPort1) + 192);
                appendRange(static_cast<uint16_t>(loTight), static_cast<uint16_t>(hiTight));
                const int lo = (std::max)(static_cast<int>(kMinPort), static_cast<int>(hintPort1) - 1024);
                const int hi = (std::min)(static_cast<int>(kMaxPort), static_cast<int>(hintPort1) + 1024);
                appendRange(static_cast<uint16_t>(lo), static_cast<uint16_t>(hi));
            }

            auto allHintsIn = [&](uint16_t lo, uint16_t hi)
            {
                if (hasH1 && (hintPort1 < lo || hintPort1 > hi)) return false;
                if (hasH2 && (hintPort2 < lo || hintPort2 > hi)) return false;
                return hasH1 || hasH2;
            };

            
            if (allHintsIn(49152, 65535))
            {
                appendRange(49152, 65535);
            }
            
            if (allHintsIn(32768, 60999))
            {
                appendRange(32768, 60999);
            }
            
            appendRange(kMinPort, kMaxPort);
            m_Cursor = 0;
        }

        void Take(size_t n, std::vector<uint16_t>& out)
        {
            out.clear();
            for (size_t i = 0; i < n; ++i)
            {
                out.push_back(m_Ports[m_Cursor]);
                m_Cursor = (m_Cursor + 1) % m_Ports.size();
            }
        }

    private:
        std::vector<uint16_t> m_Ports;
        size_t m_Cursor = 0;
    };

    
    inline int SweepProbesDue(uint64_t elapsedMs, int totalPorts, int spreadMs)
    {
        if (totalPorts <= 0) return 0;
        if (spreadMs <= 0 || elapsedMs >= static_cast<uint64_t>(spreadMs)) return totalPorts;
        return (std::min)(totalPorts,
                          static_cast<int>(static_cast<int64_t>(totalPorts) * static_cast<int64_t>(elapsedMs) /
                                           spreadMs) + 1);
    }

    class PredictedPortProbes
    {
    public:
        static constexpr int kDurationMs = 760;

        template <typename Send>
        void SendDue(const std::vector<uint16_t>& ports, uint64_t elapsedMs, Send send)
        {
            const int count = static_cast<int>(ports.size());
            if (count == 0) return;
            constexpr int waveIntervalMs = 190;
            constexpr int waveSpreadMs = 150;
            constexpr int maxWaves = 4;
            constexpr int maxPerPoll = 24;
            int due = 0;
            for (int w = 0; w < maxWaves; ++w)
            {
                const uint64_t waveStart = static_cast<uint64_t>(w) * waveIntervalMs;
                if (elapsedMs < waveStart) break;
                due += SweepProbesDue(elapsedMs - waveStart, count, waveSpreadMs);
            }
            const int end = (std::min)(due, m_Sent + maxPerPoll);
            while (m_Sent < end)
            {
                send(ports[static_cast<size_t>(m_Sent % count)]);
                ++m_Sent;
            }
        }

    private:
        int m_Sent = 0;
    };

    inline int SweepStartMs(const PunchPlan& plan)
    {
        return plan.sprayPeerPorts
            ? (std::max)(plan.sweepDelayMs, PredictedPortProbes::kDurationMs)
            : plan.sweepDelayMs;
    }

    inline int PunchTimeoutMs(const PunchPlan& plan, int requestedMs, int planDelayMs, int sweepBudget)
    {
        if (sweepBudget == 0) return (std::max)(requestedMs, plan.minTimeoutMs);
        constexpr int ackGraceMs = 250;
        const int sweepEndMs = planDelayMs + SweepStartMs(plan) + plan.sweepSpreadMs;
        return (std::max)({requestedMs, plan.minTimeoutMs, sweepEndMs + ackGraceMs});
    }

    constexpr uint64_t kMaxWanNominationGraceMs = 520;

    inline uint64_t NominationGraceMs(int tier, uint64_t timeToAckMs)
    {
        if (tier == 1) return 60;
        // Time to ACK includes NAT setup and can overestimate RTT. Cap its effect.
        return 240 + 2 * (std::min)(timeToAckMs, uint64_t{140});
    }

    inline uint64_t NominationRetryMs(int tier)
    {
        return tier == 1 ? 25 : 65;
    }

    inline int BlastProbesDue(uint64_t elapsedMs)
    {
        return SweepProbesDue(elapsedMs, kBlastPortsPerSocket, kBlastSpreadMs);
    }

    enum class IPv4Class : uint8_t
    {
        Invalid,
        Loopback,
        Lan,
        SharedCgnat,
        Public
    };

    inline IPv4Class ClassifyIPv4(uint32_t ipHost)
    {
        if ((ipHost >> 24) == 0 || ipHost >= 0xE0000000U) return IPv4Class::Invalid;
        if ((ipHost >> 24) == 127) return IPv4Class::Loopback;
        if ((ipHost & 0xFFC00000U) == 0x64400000U) return IPv4Class::SharedCgnat; 
        if ((ipHost >> 16) == 0xA9FEU) return IPv4Class::Invalid;                 
        if ((ipHost & 0xFFFE0000U) == 0xC6120000U) return IPv4Class::Invalid;     
        if ((ipHost & 0xFFFFFF00U) == 0xC0000000U ||
            (ipHost & 0xFFFFFF00U) == 0xC0000200U ||
            (ipHost & 0xFFFFFF00U) == 0xC6336400U ||
            (ipHost & 0xFFFFFF00U) == 0xCB007100U)
        {
            return IPv4Class::Invalid;
        }
        if ((ipHost >> 24) == 10 ||
            (ipHost & 0xFFF00000U) == 0xAC100000U ||
            (ipHost >> 16) == 0xC0A8U)
        {
            return IPv4Class::Lan;
        }
        return IPv4Class::Public;
    }

    inline bool IsSameSubnet24(uint32_t ipAHost, uint32_t ipBHost)
    {
        return ClassifyIPv4(ipAHost) == IPv4Class::Lan &&
               ClassifyIPv4(ipBHost) == IPv4Class::Lan &&
               (ipAHost & 0xFFFFFF00U) == (ipBHost & 0xFFFFFF00U);
    }

    
    inline bool IsValidStunMappedIPv4(uint32_t ipHost)
    {
        const IPv4Class cls = ClassifyIPv4(ipHost);
        return cls != IPv4Class::Invalid && cls != IPv4Class::SharedCgnat;
    }

    inline std::string ToLowerAscii(const char* text)
    {
        std::string out;
        if (!text) return out;
        for (const unsigned char* p = reinterpret_cast<const unsigned char*>(text); *p; ++p)
        {
            const unsigned char c = *p;
            out.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c));
        }
        return out;
    }

    
    
    inline bool IsLocalProxyAdapterText(const char* text)
    {
        const std::string lower = ToLowerAscii(text);
        if (lower.empty()) return false;
        static constexpr const char* kProxyTokens[] = {
            "clash", "mihomo", "metacube", "sing-box", "singbox", "v2ray", "xray",
            "shadowrocket", "nekoray", "nekobox", "hiddify", "v2tun", "tun2socks"
        };
        for (const char* tok : kProxyTokens)
        {
            if (lower.find(tok) != std::string::npos) return true;
        }
        return false;
    }

    
    
    inline bool IsHypervisorVirtualAdapterText(const char* text)
    {
        const std::string lower = ToLowerAscii(text);
        if (lower.empty()) return false;
        static constexpr const char* kVirtTokens[] = {
            "vethernet", "hyper-v", "wsl", "default switch", "vmware", "vmnet",
            "virtualbox", "vbox", "host-only", "docker", "npcap", "bluetooth",
            "teredo", "isatap", "km-test"
        };
        for (const char* tok : kVirtTokens)
        {
            if (lower.find(tok) != std::string::npos) return true;
        }
        return false;
    }

    inline bool IsVirtualMeshInterfaceName(const char* ifName)
    {
        const std::string lower = ToLowerAscii(ifName);
        if (lower.empty()) return false;
        if (IsLocalProxyAdapterText(lower.c_str())) return false;
        static constexpr const char* kPrefixes[] = {
            "tun", "utun", "tap", "wg", "tailscale", "zerotier", "zt", "easytier", "nebula", "headscale"
        };
        for (const char* prefix : kPrefixes)
        {
            if (lower.rfind(prefix, 0) == 0) return true;
        }
        return false;
    }

    inline bool IsVirtualMeshAdapterText(const char* text)
    {
        const std::string lower = ToLowerAscii(text);
        if (lower.empty()) return false;
        if (IsLocalProxyAdapterText(lower.c_str())) return false;
        static constexpr const char* kTokens[] = {
            "tailscale", "wireguard", "wintun", "zerotier", "easytier", "nebula", "headscale"
        };
        for (const char* tok : kTokens)
        {
            if (lower.find(tok) != std::string::npos) return true;
        }
        return false;
    }

    inline bool ClassifyLocalIPv4Candidate(uint32_t ipHost, bool isVirtualMesh, const char*& outType, int& outTier)
    {
        const IPv4Class cls = ClassifyIPv4(ipHost);
        if (cls == IPv4Class::Invalid || cls == IPv4Class::Loopback) return false;
        if (cls == IPv4Class::SharedCgnat)
        {
            if (!isVirtualMesh) return false;
            outType = "vpn4";
            outTier = 4;
            return true;
        }
        if (cls == IPv4Class::Lan)
        {
            outType = isVirtualMesh ? "vpn4" : "lan4";
            outTier = isVirtualMesh ? 4 : 1;
            return true;
        }
        if (isVirtualMesh) return false;
        outType = "pub4";
        outTier = 3;
        return true;
    }

    inline bool ClassifyPeerIPv4Candidate(uint32_t ipHost, const std::string& candType, int& outTier)
    {
        const IPv4Class cls = ClassifyIPv4(ipHost);
        if (cls == IPv4Class::Invalid) return false;
        if (cls == IPv4Class::SharedCgnat)
        {
            if (candType != "vpn4") return false;
            outTier = 4;
            return true;
        }
        if (cls == IPv4Class::Loopback)
        {
            outTier = 1;
            return true;
        }
        if (cls == IPv4Class::Lan)
        {
            outTier = (candType == "vpn4") ? 4 : 1;
            return true;
        }
        outTier = 3;
        return true;
    }

    inline int ClassifyIncomingIPv4Tier(uint32_t ipHost)
    {
        const IPv4Class cls = ClassifyIPv4(ipHost);
        if (cls == IPv4Class::Lan || cls == IPv4Class::Loopback) return 1;
        if (cls == IPv4Class::SharedCgnat) return 4;
        return 3;
    }

    inline bool IsPublicDynamicIPv6Bytes(const uint8_t b[16])
    {
        if (!b) return false;
        if ((b[0] & 0xE0) != 0x20) return false;
        if (b[0] == 0x20 && b[1] == 0x01 && b[2] == 0x00 && b[3] == 0x00) return false; 
        if (b[0] == 0x20 && b[1] == 0x02) return false; 
        if (b[0] == 0x20 && b[1] == 0x01 && b[2] == 0x0D && b[3] == 0xB8) return false; 
        return true;
    }

    inline bool IsUniqueLocalIPv6Bytes(const uint8_t b[16])
    {
        
        return b && ((b[0] & 0xFE) == 0xFC);
    }

    inline bool ClassifyLocalIPv6Candidate(const uint8_t b[16], bool isVirtualMesh, const char*& outType, int& outTier)
    {
        if (IsPublicDynamicIPv6Bytes(b))
        {
            if (isVirtualMesh) return false;
            outType = "pub6";
            outTier = 2;
            return true;
        }
        if (IsUniqueLocalIPv6Bytes(b) && isVirtualMesh)
        {
            outType = "vpn6";
            outTier = 4;
            return true;
        }
        return false;
    }

    inline bool ClassifyPeerIPv6Candidate(const uint8_t b[16], const std::string& candType, const char*& outType,
                                          int& outTier)
    {
        if (IsPublicDynamicIPv6Bytes(b))
        {
            outType = "pub6";
            outTier = 2;
            return true;
        }
        if (IsUniqueLocalIPv6Bytes(b) && candType == "vpn6")
        {
            outType = "vpn6";
            outTier = 4;
            return true;
        }
        return false;
    }

    inline int ClassifyIncomingIPv6Tier(const uint8_t b[16])
    {
        return IsUniqueLocalIPv6Bytes(b) ? 4 : 2;
    }
}
