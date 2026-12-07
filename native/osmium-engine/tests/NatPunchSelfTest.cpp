
#include "OsmiumPortMapper.h"
#include "OsmiumNatPunch.h"

#include <cstdio>
#include <set>

using namespace osmium::natpunch;

static int g_Failures = 0;

#define CHECK(cond)                                                           \
    do                                                                        \
    {                                                                         \
        if (!(cond))                                                          \
        {                                                                     \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);      \
            ++g_Failures;                                                     \
        }                                                                     \
    } while (0)

static StunObservation Obs(int seq, uint32_t server, uint32_t ip, uint16_t port)
{
    return StunObservation{seq, server, 3478, ip, port};
}

int main()
{
    const uint32_t ip = 0x01020304, ip2 = 0x01020305;

    CHECK(ClassifyNat({}).kind == NatKind::Unknown);
    CHECK(ClassifyNat({Obs(0, 1, ip, 5000)}).kind == NatKind::Unknown);
    CHECK(ClassifyNat({Obs(0, 1, ip, 5000), Obs(1, 1, ip, 6000)}).kind == NatKind::Unknown);
    CHECK(ClassifyNat({Obs(0, 1, ip, 5000), {1, 1, 19302, ip, 5000}}).kind == NatKind::Unknown);

    auto cone = ClassifyNat({Obs(0, 1, ip, 5000), Obs(1, 2, ip, 5000), Obs(2, 3, ip, 5000)});
    CHECK(cone.kind == NatKind::Cone);
    CHECK(cone.basePort == 5000);

    auto inc = ClassifyNat({Obs(0, 1, ip, 5000), Obs(1, 2, ip, 5001), Obs(2, 3, ip, 5002)});
    CHECK(inc.kind == NatKind::SymEasy && inc.delta == 1 && inc.basePort == 5002);

    auto gap = ClassifyNat({Obs(0, 1, ip, 5000), Obs(2, 3, ip, 5004)}); 
    CHECK(gap.kind == NatKind::SymEasy && gap.delta == 2);

    auto dec = ClassifyNat({Obs(1, 2, ip, 7998), Obs(0, 1, ip, 8000)});
    CHECK(dec.kind == NatKind::SymEasy && dec.delta == -2 && dec.basePort == 7998);

    CHECK(ClassifyNat({Obs(0, 1, ip, 5000), Obs(1, 2, ip, 31000)}).kind == NatKind::SymHard);
    CHECK(ClassifyNat({Obs(0, 1, ip, 5000), Obs(1, 2, ip, 5003), Obs(2, 3, ip, 4999)}).kind == NatKind::SymHard);
    CHECK(ClassifyNat({Obs(0, 1, ip, 5000), Obs(1, 2, ip2, 5000)}).kind == NatKind::SymHard);
    CHECK(ClassifyNat({Obs(-1, 1, ip, 5000), Obs(-1, 2, ip, 5001)}).kind == NatKind::SymHard);

    
    
    auto splitCone = ClassifyNat({Obs(0, 1, ip, 5000), Obs(1, 2, ip, 5000), Obs(2, 3, ip2, 41234)});
    CHECK(splitCone.kind == NatKind::Cone && splitCone.publicIp == ip && splitCone.basePort == 5000);

    
    
    auto reorderedEasy = ClassifyNat({Obs(0, 1, ip, 5000), Obs(1, 2, ip, 5003), Obs(2, 3, ip, 5001)}, 5006);
    CHECK(reorderedEasy.kind == NatKind::SymEasy && reorderedEasy.delta == 1 && reorderedEasy.basePort == 5006);
    auto reorderedDec = ClassifyNat({Obs(0, 1, ip, 5003), Obs(1, 2, ip, 5000)}, 4996);
    CHECK(reorderedDec.kind == NatKind::SymEasy && reorderedDec.delta == -3 && reorderedDec.basePort == 4996);
    auto jumpedHard = ClassifyNat({Obs(0, 1, ip, 5000), Obs(1, 2, ip, 5001)}, 31000);
    CHECK(jumpedHard.kind == NatKind::SymHard);

    CHECK(NatCandidatePort({Obs(0, 1, ip, 5000), Obs(1, 2, ip, 5001), Obs(2, 3, ip, 5002)}, 5000) == 5002);
    CHECK(NatCandidatePort({Obs(0, 1, ip, 5000), Obs(1, 2, ip, 5000)}, 5000) == 0);
    CHECK(NatCandidatePort({Obs(0, 1, ip, 5000), Obs(1, 2, ip, 5001)}, 5000, ip, 5006) == 5006);

    NatKind k{};
    int d = 0;
    CHECK(EncodeNatType(cone).empty());
    CHECK(EncodeNatType(inc) == "nat-s+1");
    CHECK(EncodeNatType(dec) == "nat-s-2");
    CHECK(EncodeNatType(NatInfo{NatKind::SymHard}) == "nat-sh");
    CHECK(DecodeNatType("nat-s+1", k, d) && k == NatKind::SymEasy && d == 1);
    CHECK(DecodeNatType("nat-s-2", k, d) && k == NatKind::SymEasy && d == -2);
    CHECK(DecodeNatType("nat-sh", k, d) && k == NatKind::SymHard);
    CHECK(!DecodeNatType("srflx", k, d));
    CHECK(!DecodeNatType("nat-s+0", k, d));
    CHECK(!DecodeNatType("nat-s+99", k, d));
    CHECK(!DecodeNatType("nat-s+1x", k, d));
    CHECK(EncodeNatType(inc).size() <= 24); 

    
    CHECK(PlanPunch(cone, NatKind::Cone, 0, 0).IsDefault());
    CHECK(PlanPunch(NatInfo{}, NatKind::Unknown, 0, 0).IsDefault());

    
    
    auto coneVsEasy = PlanPunch(cone, NatKind::SymEasy, 2, 6000);
    CHECK(coneVsEasy.mode == PunchMode::SymToCone_ConeSide && coneVsEasy.extraSockets == 0 &&
          coneVsEasy.sprayPeerPorts && !coneVsEasy.peerPorts.empty() && coneVsEasy.sweepPorts &&
          coneVsEasy.sweepDelayMs > 0);
    auto coneVsHard = PlanPunch(cone, NatKind::SymHard, 0, 6000);
    CHECK(coneVsHard.mode == PunchMode::SymToCone_ConeSide && coneVsHard.extraSockets == 0 &&
          !coneVsHard.sprayPeerPorts && coneVsHard.sweepPorts &&
          coneVsHard.sweepPortsPerSocket == kSymToConeSweepPorts);
    auto coneVsHardPba = PlanPunch(cone, NatKind::SymHard, 0, 62707, 62655);
    CHECK(coneVsHardPba.mode == PunchMode::SymToCone_ConeSide && coneVsHardPba.extraSockets == 0 &&
          coneVsHardPba.sweepPorts && coneVsHardPba.sweepPortsPerSocket == kSymToConeSweepPortsPba);
    NatInfo fullCone = cone;
    fullCone.filtering = NatFiltering::FullCone;
    CHECK(PlanPunch(fullCone, NatKind::SymHard, 0, 6000).sweepDelayMs > 0);

    
    auto symVsCone = PlanPunch(inc, NatKind::Cone, 0, 0);
    CHECK(symVsCone.mode == PunchMode::SymToCone_SymSide && symVsCone.extraSockets == kSymToConeSocketsPba &&
          !symVsCone.sweepPorts);
    auto hardVsUnknown = PlanPunch(NatInfo{NatKind::SymHard}, NatKind::Unknown, 0, 0);
    CHECK(hardVsUnknown.mode == PunchMode::SymToCone_SymSide && hardVsUnknown.extraSockets == kSymToConeSockets &&
          !hardVsUnknown.sweepPorts);
    auto tightPbaVsCone = PlanPunch(NatInfo{NatKind::SymHard, NatFiltering::Unknown, 0, ip, 62707, 115},
                                    NatKind::Cone, 0, 0);
    CHECK(tightPbaVsCone.mode == PunchMode::SymToCone_SymSide &&
          tightPbaVsCone.extraSockets == kSymToConeSocketsPba && !tightPbaVsCone.sweepPorts);
    auto tightPbaVsConeCons = PlanPunch(NatInfo{NatKind::SymHard, NatFiltering::Unknown, 0, ip, 62707, 115},
                                        NatKind::Cone, 0, 0, 0, PunchBudgetProfile::Conservative);
    CHECK(tightPbaVsConeCons.extraSockets == kSymToConeSocketsPbaConservative);

    
    auto easyEasy = PlanPunch(inc, NatKind::SymEasy, 2, 6000);
    CHECK(easyEasy.mode == PunchMode::BothEasySym && easyEasy.extraSockets == kBothEasySymSockets);
    CHECK(easyEasy.anchorWave0.size() == 1 && easyEasy.anchorWave0.front() == 6090);
    CHECK(easyEasy.anchorWave1.size() == 1 && easyEasy.anchorWave1.front() == 6330);
    CHECK(easyEasy.sweepPorts && easyEasy.sweepDelayMs > easyEasy.anchorWave1DelayMs);

    
    CHECK(ClassifyPortCluster(25100, 25500) == PeerPortCluster::TightPba1k);
    CHECK(ClassifyPortCluster(8067, 8198) == PeerPortCluster::TightPba1k);
    CHECK(ClassifyPortCluster(25100, 26500) == PeerPortCluster::MediumPba4k);
    CHECK(ClassifyPortCluster(12000, 45000) == PeerPortCluster::Wide);
    CHECK(ClassifyPortCluster(25100, 0) == PeerPortCluster::Unknown);
    auto wideHardObs = ClassifyNat({Obs(0, 1, ip, 12000), Obs(1, 2, ip, 45000)});
    CHECK(wideHardObs.kind == NatKind::SymHard && wideHardObs.portSpan == 33000);
    auto tightHardObs = ClassifyNat({Obs(0, 1, ip, 25100), Obs(1, 2, ip, 25500)});
    CHECK(tightHardObs.kind == NatKind::SymHard && tightHardObs.portSpan == 400);

    
    auto hardHardPba4k = PlanPunch(NatInfo{NatKind::SymHard, NatFiltering::Unknown, 0, ip, 25100, 1800},
                                   NatKind::SymHard, 0, 26000, 25100);
    CHECK(hardHardPba4k.mode == PunchMode::SymToSymHard &&
          hardHardPba4k.extraSockets == kHardSymSocketsPba4k &&
          hardHardPba4k.sweepPortsPerSocket == kHardSymPortsPba4k &&
          hardHardPba4k.sweepPortsPerSocketRetry == kHardSymPortsPba4kRetry);
    CHECK((hardHardPba4k.extraSockets + 1) *
              (hardHardPba4k.sweepPortsPerSocket + hardHardPba4k.sweepPortsPerSocketRetry) <= 4000);

    auto hardHardPba1k = PlanPunch(tightHardObs, NatKind::SymHard, 0, 25500, 25100);
    CHECK(hardHardPba1k.mode == PunchMode::SymToSymHard &&
          hardHardPba1k.extraSockets == kHardSymSocketsPba1k &&
          (hardHardPba1k.extraSockets + 1) *
              (hardHardPba1k.sweepPortsPerSocket + hardHardPba1k.sweepPortsPerSocketRetry) <= 3000);

    auto hardHardWide = PlanPunch(wideHardObs, NatKind::SymHard, 0, 45000, 12000);
    CHECK(hardHardWide.mode == PunchMode::SymToSymHard &&
          hardHardWide.extraSockets == kHardSymSocketsWide &&
          hardHardWide.sweepPortsPerSocketRetry == kHardSymPortsWideRetry &&
          (hardHardWide.extraSockets + 1) * hardHardWide.sweepPortsPerSocket <= 1600);

    auto tightVsWide = PlanPunch(tightHardObs, NatKind::SymHard, 0, 45000, 12000);
    CHECK(tightVsWide.mode == PunchMode::SymToSymHard &&
          tightVsWide.extraSockets == 112 && tightVsWide.sweepPortsPerSocket == 72);
    auto wideVsTight = PlanPunch(wideHardObs, NatKind::SymHard, 0, 62533, 62738);
    CHECK(wideVsTight.mode == PunchMode::SymToSymHard &&
          wideVsTight.extraSockets == 128 && wideVsTight.sweepPortsPerSocket == 64);
    auto perDstPortNat = ClassifyNat({
        StunObservation{0, 1, 3478, ip, 22022},
        StunObservation{1, 2, 3478, ip, 22023},
        StunObservation{2, 3, 443, ip, 9364}
    }, 22024);
    CHECK(perDstPortNat.kind == NatKind::SymHard && perDstPortNat.portSpan > 4096);
    CHECK(NatCandidatePort({
        StunObservation{0, 1, 3478, ip, 22022},
        StunObservation{1, 2, 3478, ip, 22023},
        StunObservation{2, 3, 443, ip, 9364}
    }, 22022, ip, 0, true) == 9364);

    auto hardHardConservative = PlanPunch(tightHardObs, NatKind::SymHard, 0, 26000, 25100,
                                          PunchBudgetProfile::Conservative);
    CHECK(hardHardConservative.mode == PunchMode::SymToSymHard &&
          hardHardConservative.extraSockets == kHardSymSocketsConservative &&
          (hardHardConservative.extraSockets + 1) *
              (hardHardConservative.sweepPortsPerSocket + hardHardConservative.sweepPortsPerSocketRetry) <= 1200);

    auto hardEasy = PlanPunch(NatInfo{NatKind::SymHard}, NatKind::SymEasy, -1, 9000);
    CHECK(hardEasy.mode == PunchMode::SymToSymHard && hardEasy.extraSockets <= 48 &&
          hardEasy.sweepPorts && hardEasy.sprayPeerPorts);
    CHECK(!hardEasy.peerPorts.empty() && hardEasy.peerPorts.front() == 8999);

    
    ClearRouterNatPressure();
    SetConservativePunchMode(false);
    CHECK(GetEffectivePunchProfile(1000) == PunchBudgetProfile::Balanced);
    RecordRouterNatPressure(1000, 5000);
    CHECK(GetEffectivePunchProfile(2000) == PunchBudgetProfile::Conservative);
    CHECK(GetEffectivePunchProfile(6001) == PunchBudgetProfile::Balanced);
    SetConservativePunchMode(true);
    CHECK(GetEffectivePunchProfile(999999) == PunchBudgetProfile::Conservative);
    SetConservativePunchMode(false);
    ClearRouterNatPressure();

    CHECK(PredictWindow(65530, 1, 96).size() == 5);
    CHECK(PredictWindow(1030, -1, 96).size() == 6);

    
    PortSweep sweep;
    std::set<uint16_t> seen;
    std::vector<uint16_t> batch;
    for (int i = 0; i < 64512 / 512; ++i)
    {
        sweep.Take(512, batch);
        for (uint16_t p : batch)
        {
            CHECK(p >= 1024);
            seen.insert(p);
        }
    }
    CHECK(seen.size() == 64512);

    
    
    PortSweep pbaSweep(25100, 26000);
    pbaSweep.Take(512, batch);
    for (uint16_t p : batch)
    {
        CHECK(p >= 24576 && p <= 28671);
    }
    PortSweep pba1kSweep(25100, 25500);
    std::vector<uint16_t> batch1k;
    pba1kSweep.Take(512, batch1k);
    for (uint16_t p : batch1k)
    {
        CHECK(p >= 24576 && p <= 25599);
    }
    PortSweep pba256Sweep(62650, 62710);
    std::vector<uint16_t> batch256;
    pba256Sweep.Take(256, batch256);
    for (uint16_t p : batch256)
    {
        CHECK(p >= 62464 && p <= 62719);
    }
    PortSweep crossBoundarySweep(8067, 8198);
    std::vector<uint16_t> batchCross;
    crossBoundarySweep.Take(256, batchCross);
    for (uint16_t p : batchCross)
    {
        CHECK(p >= 8019 && p <= 8246);
    }
    PortSweep tightBoundarySweep(62533, 62738);
    std::vector<uint16_t> batchTight;
    tightBoundarySweep.Take(256, batchTight);
    for (uint16_t p : batchTight)
    {
        CHECK(p >= 62485 && p <= 62786);
    }
    auto retryUnknown = PlanPunch(inc, NatKind::Unknown, 0, 8000, 0, PunchBudgetProfile::Balanced, false, 2);
    CHECK(retryUnknown.mode == PunchMode::SymToCone_SymSide && retryUnknown.sweepPorts &&
          retryUnknown.sweepPortsPerSocketRetry > 0);
    std::set<uint16_t> seenPba(batch.begin(), batch.end());
    for (int i = 1; i < 64512 / 512; ++i)
    {
        pbaSweep.Take(512, batch);
        seenPba.insert(batch.begin(), batch.end());
    }
    CHECK(seenPba.size() == 64512);

    CHECK(BlastProbesDue(0) == 1);
    CHECK(BlastProbesDue(kBlastSpreadMs / 2) == kBlastPortsPerSocket / 2 + 1);
    CHECK(BlastProbesDue(kBlastSpreadMs * 3) == kBlastPortsPerSocket);
    CHECK(SweepProbesDue(0, 1800, 1800) == 1);
    CHECK(SweepProbesDue(900, 1800, 1800) == 901);
    CHECK(SweepProbesDue(2000, 1800, 1800) == 1800);

    
    CHECK(IsLocalProxyAdapterText("FlClash"));
    CHECK(IsLocalProxyAdapterText("Mihomo Meta"));
    CHECK(!IsVirtualMeshAdapterText("FlClash Wintun"));
    CHECK(IsHypervisorVirtualAdapterText("vEthernet (WSL (Hyper-V firewall))"));
    CHECK(IsHypervisorVirtualAdapterText("VMware Network Adapter VMnet8"));
    CHECK(!IsHypervisorVirtualAdapterText("Intel(R) Ethernet Controller"));
    CHECK(IsSameSubnet24((192U << 24) | (168U << 16) | (1U << 8) | 9U,
                         (192U << 24) | (168U << 16) | (1U << 8) | 25U));
    CHECK(!IsSameSubnet24((192U << 24) | (168U << 16) | (1U << 8) | 9U,
                          (192U << 24) | (168U << 16) | (2U << 8) | 25U));

    
    const uint32_t tailscaleIp = (100U << 24) | (101U << 16) | (102U << 8) | 103U;
    const uint32_t lanIp = (192U << 24) | (168U << 16) | (1U << 8) | 10U;
    const uint32_t pubIp = (8U << 24) | (8U << 16) | (8U << 8) | 8U;
    const uint32_t benchIp = (198U << 24) | (18U << 16) | (0U << 8) | 1U;
    CHECK(ClassifyIPv4(tailscaleIp) == IPv4Class::SharedCgnat);
    CHECK(!IsValidStunMappedIPv4(tailscaleIp));
    CHECK(IsValidStunMappedIPv4(pubIp));
    CHECK(ClassifyIPv4(benchIp) == IPv4Class::Invalid);

    const char* localType = nullptr;
    int tier = 0;
    CHECK(!ClassifyLocalIPv4Candidate(tailscaleIp, false, localType, tier)); 
    CHECK(ClassifyLocalIPv4Candidate(tailscaleIp, true, localType, tier) && std::string(localType) == "vpn4" &&
          tier == 4);
    CHECK(ClassifyLocalIPv4Candidate(lanIp, false, localType, tier) && std::string(localType) == "lan4" && tier == 1);
    CHECK(ClassifyLocalIPv4Candidate(lanIp, true, localType, tier) && std::string(localType) == "vpn4" && tier == 4);
    CHECK(ClassifyLocalIPv4Candidate(pubIp, false, localType, tier) && std::string(localType) == "pub4" && tier == 3);
    CHECK(!ClassifyLocalIPv4Candidate(pubIp, true, localType, tier));

    CHECK(ClassifyPeerIPv4Candidate(tailscaleIp, "vpn4", tier) && tier == 4);
    CHECK(!ClassifyPeerIPv4Candidate(tailscaleIp, "srflx", tier));
    CHECK(!ClassifyPeerIPv4Candidate(tailscaleIp, "lan4", tier));
    CHECK(ClassifyPeerIPv4Candidate(lanIp, "lan4", tier) && tier == 1);
    CHECK(ClassifyPeerIPv4Candidate(lanIp, "vpn4", tier) && tier == 4);
    CHECK(ClassifyIncomingIPv4Tier(tailscaleIp) == 4);
    CHECK(ClassifyIncomingIPv4Tier(lanIp) == 1);
    CHECK(ClassifyIncomingIPv4Tier(pubIp) == 3);

    CHECK(IsVirtualMeshInterfaceName("tun0"));
    CHECK(IsVirtualMeshInterfaceName("utun4"));
    CHECK(IsVirtualMeshInterfaceName("tailscale0"));
    CHECK(IsVirtualMeshInterfaceName("wg0"));
    CHECK(!IsVirtualMeshInterfaceName("rmnet_data0"));
    CHECK(!IsVirtualMeshInterfaceName("wlan0"));
    CHECK(IsVirtualMeshAdapterText("Tailscale Tunnel"));
    CHECK(IsVirtualMeshAdapterText("Wintun Userspace Tunnel"));
    CHECK(!IsVirtualMeshAdapterText("Intel(R) Wi-Fi 6 AX200"));

    
    const uint8_t tailscaleV6[16] = {0xfd, 0x7a, 0x11, 0x5c, 0xa1, 0xe0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    const uint8_t pubV6[16] = {0x24, 0x0e, 0x01, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    const uint8_t linkLocalV6[16] = {0xfe, 0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    CHECK(IsUniqueLocalIPv6Bytes(tailscaleV6));
    CHECK(!IsPublicDynamicIPv6Bytes(tailscaleV6));
    CHECK(IsPublicDynamicIPv6Bytes(pubV6));
    CHECK(!ClassifyLocalIPv6Candidate(tailscaleV6, false, localType, tier));
    CHECK(ClassifyLocalIPv6Candidate(tailscaleV6, true, localType, tier) && std::string(localType) == "vpn6" &&
          tier == 4);
    CHECK(ClassifyLocalIPv6Candidate(pubV6, false, localType, tier) && std::string(localType) == "pub6" && tier == 2);
    CHECK(!ClassifyLocalIPv6Candidate(pubV6, true, localType, tier));
    CHECK(!ClassifyLocalIPv6Candidate(linkLocalV6, true, localType, tier));
    CHECK(ClassifyPeerIPv6Candidate(tailscaleV6, "vpn6", localType, tier) && std::string(localType) == "vpn6" &&
          tier == 4);
    CHECK(!ClassifyPeerIPv6Candidate(tailscaleV6, "pub6", localType, tier));
    CHECK(ClassifyPeerIPv6Candidate(pubV6, "pub6", localType, tier) && std::string(localType) == "pub6" && tier == 2);
    CHECK(ClassifyIncomingIPv6Tier(tailscaleV6) == 4);
    CHECK(ClassifyIncomingIPv6Tier(pubV6) == 2);

    
    auto ppHard = ClassifyNat({Obs(0, 1, ip, 51234), Obs(1, 2, ip, 39111)}, 54321, 51234, 54321);
    CHECK(ppHard.kind == NatKind::SymHard && ppHard.portPreserving);
    CHECK(EncodeNatType(ppHard) == "nat-shp");
    bool decPp = false;
    CHECK(DecodeNatType("nat-shp", k, d, &decPp) && k == NatKind::SymHard && d == 0 && decPp);
    CHECK(DecodeNatType("nat-sh", k, d, &decPp) && k == NatKind::SymHard && d == 0 && !decPp);

    auto ppBoth = PlanPunch(ppHard, NatKind::SymHard, 0, 51234, 39111, PunchBudgetProfile::Balanced, true);
    CHECK(ppBoth.mode == PunchMode::PortPreservingBoth && ppBoth.useDeterministicLocalPorts &&
          ppBoth.extraSockets == 24 && !ppBoth.sweepPorts);
    auto ppVsHard = PlanPunch(ppHard, NatKind::SymHard, 0, 45000, 12000, PunchBudgetProfile::Balanced, false);
    CHECK(ppVsHard.mode == PunchMode::SymToCone_ConeSide && ppVsHard.extraSockets == 0 && ppVsHard.sweepPorts);
    auto hardVsPp = PlanPunch(wideHardObs, NatKind::SymHard, 0, 51234, 39111, PunchBudgetProfile::Balanced, true);
    CHECK(hardVsPp.mode == PunchMode::SymToCone_SymSide && hardVsPp.extraSockets == kSymToConeSockets &&
          !hardVsPp.sweepPorts);

    const uint8_t tok1[16] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
    const uint16_t detPort = DeterministicPunchBasePort(tok1);
    CHECK(detPort >= 41000 && detPort < 57000);

    
    std::string h, path;
    uint16_t port = 0;
    CHECK(osmium::portmap::detail::ParseHttpUrl("http://192.168.1.1:5000/rootDesc.xml", h, port, path) &&
          h == "192.168.1.1" && port == 5000 && path == "/rootDesc.xml");
    CHECK(!osmium::portmap::detail::ParseHttpUrl("http://8.8.8.8:80/evil.xml", h, port, path)); 
    CHECK(!osmium::portmap::detail::ParseHttpUrl("https://192.168.1.1/rootDesc.xml", h, port, path));
    const std::string fakeIgdXml =
        "<root><device><serviceList><service>"
        "<serviceType>urn:schemas-upnp-org:service:WANIPConnection:1</serviceType>"
        "<controlURL>/ctl/IPConn</controlURL>"
        "</service></serviceList></device></root>";
    std::string svcType, ctrlPath;
    CHECK(osmium::portmap::detail::ParseIgdControlService(fakeIgdXml, svcType, ctrlPath) &&
          svcType == "urn:schemas-upnp-org:service:WANIPConnection:1" && ctrlPath == "/ctl/IPConn");

    std::printf(g_Failures == 0 ? "NatPunchSelfTest: all passed\n" : "NatPunchSelfTest: %d failure(s)\n",
                g_Failures);
    return g_Failures == 0 ? 0 : 1;
}
