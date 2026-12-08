#include "RelayPathPolicy.h"

#include <cassert>
#include <optional>

namespace
{
    bool RunProbe(uint16_t droppedPerWindow, bool peerReady)
    {
        using namespace osmium;
        uint64_t now = 1;
        std::optional<proto::P2pPathProbePayload> onWire;
        return relaypath::VerifyProbe(
            [&] { return now; },
            [&](const proto::P2pPathProbePayload& outgoing)
            {
                if (outgoing.sample < relaypath::kProbeSamples &&
                    outgoing.sample % relaypath::kSamplesPerWindow < droppedPerWindow) return;
                onWire = outgoing;
                onWire->hdr.type = static_cast<uint8_t>(proto::AppPacketType::P2pPathProbe);
                onWire->ready = peerReady && outgoing.ready;
            },
            [&](std::vector<uint8_t>& incoming)
            {
                now += 4;
                if (!onWire) return 0;
                incoming.resize(sizeof(*onWire));
                std::memcpy(incoming.data(), &*onWire, incoming.size());
                onWire.reset();
                return static_cast<int>(incoming.size());
            },
            [] { return false; });
    }
}

int main()
{
    assert(RunProbe(0, true));
    assert(RunProbe(5, true));
    assert(!RunProbe(6, true));
    assert(!RunProbe(0, false));

    constexpr uint64_t promotedAt = 1000;
    osmium::relaypath::DirectHealth loss;
    assert(!loss.ShouldReturn(2000, promotedAt, 2000, 2000, 1500, false));
    assert(!loss.ShouldReturn(3000, promotedAt, 3000, 3000, 1500, false));
    assert(!loss.ShouldReturn(4800, promotedAt, 4800, 4800, 100, false));
    assert(!loss.ShouldReturn(5000, promotedAt, 5000, 5000, 1500, false));
    assert(loss.ShouldReturn(7200, promotedAt, 7200, 7200, 1500, false));

    osmium::relaypath::DirectHealth noMedia;
    assert(!noMedia.ShouldReturn(2800, promotedAt, 1000, 0, 0, false));
    assert(noMedia.ShouldReturn(2800, promotedAt, 1000, 2600, 0, false));

    osmium::relaypath::DirectHealth reassembly;
    assert(!reassembly.ShouldReturn(3000, promotedAt, 3000, 3000, 0, true));
    assert(!reassembly.ShouldReturn(6200, promotedAt, 6200, 3000, 0, true));
    assert(reassembly.ShouldReturn(6200, promotedAt, 6200, 6000, 0, true));

    osmium::relaypath::MediaPathHealth live;
    assert(live.Update(3000, 2990, 0, 21, false) == 0);
    assert(live.Update(3200, 3190, 7309, 21, true) == 3200);
    assert(live.Update(6000, 5990, 5900, 21, true) == 3200);
    assert(live.Update(6300, 6290, 0, 21, false) == 0);
    assert(live.Update(7000, 5000, 0, 21, false) == 5000);
    assert(live.Update(7020, 7010, 0, 21, false) == 0);
    assert(live.Update(7400, 7390, 0, 330, false) == 7400);

    osmium::relaypath::RollingLossWindow lossWin;
    // Burst loss with fewer than 16 total packets must still report accurate loss instead of 0.
    lossWin.Record(100, 8, 2);
    assert(lossWin.ComputePercentX100(100) == 2000);
    // Crossing >1000ms without packets must keep prior buckets within the 4s display window.
    lossWin.Record(1300, 10, 0);
    assert(lossWin.ComputePercentX100(1300) == 1000);
    // Fast 1.5s window reflects only the recent buckets while 4s window keeps the burst visible.
    assert(lossWin.ComputePercentX100(2600, osmium::relaypath::RollingLossWindow::kFastBuckets) == 0);
    assert(lossWin.ComputePercentX100(2600) == 1000);
    // Idle past the 4s window decays cleanly to 0%.
    assert(lossWin.ComputePercentX100(4500) == 0);
}
