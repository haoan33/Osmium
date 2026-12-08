#pragma once

#include "OsmiumProtocol.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

namespace osmium::relaypath
{
    constexpr uint64_t kProbeSpacingMs = 8;
    constexpr int kProbeTimeoutMs = 3200;
    constexpr uint16_t kSamplesPerWindow = 100;
    constexpr uint16_t kProbeSamples = 2 * kSamplesPerWindow;
    constexpr uint64_t kReadyHoldMs = 180;
    constexpr uint64_t kStandbyKeepaliveMs = 600;
    constexpr uint64_t kStandbyFreshMs = 3000;

    static_assert(sizeof(proto::P2pPathProbePayload) + sizeof(proto::EncryptedFrameHeader) + 48 <= 1200);

    struct ProbeResult
    {
        void Record(uint16_t sample, bool peerReady)
        {
            if (sample < kProbeSamples && !received[sample])
            {
                received[sample] = true;
                ++counts[sample / kSamplesPerWindow];
            }
            endSeen |= sample >= kProbeSamples;
            peerPassed |= peerReady;
        }

        bool Passed() const { return endSeen && counts[0] >= 95 && counts[1] >= 95; }

        std::array<bool, kProbeSamples> received{};
        std::array<uint16_t, 2> counts{};
        bool endSeen = false;
        bool peerPassed = false;
    };

    template <typename Clock, typename Send, typename Receive, typename Cancelled>
    bool VerifyProbe(Clock nowMs, Send send, Receive receive, Cancelled cancelled)
    {
        const uint64_t deadline = nowMs() + kProbeTimeoutMs;
        ProbeResult result;
        uint64_t nextSend = 0;
        uint64_t bothReadyAt = 0;
        proto::P2pPathProbePayload packet{};
        std::vector<uint8_t> received;

        while (!cancelled())
        {
            const uint64_t now = nowMs();
            if (now >= deadline) return false;
            if (result.Passed() && result.peerPassed)
            {
                if (bothReadyAt == 0) bothReadyAt = now;
                if (now - bothReadyAt >= kReadyHoldMs) return true;
            }
            if (now >= nextSend)
            {
                packet.ready = result.Passed();
                send(packet);
                ++packet.sample;
                nextSend = now + kProbeSpacingMs;
            }
            const int n = receive(received);
            if (n < 0) return false;
            if (n > 0 && received.size() == sizeof(packet) &&
                received[0] == static_cast<uint8_t>(proto::AppPacketType::P2pPathProbe))
            {
                proto::P2pPathProbePayload sample;
                std::memcpy(&sample, received.data(), sizeof(sample));
                result.Record(sample.sample, sample.ready != 0);
            }
        }
        return false;
    }

    struct DirectHealth
    {
        bool ShouldReturn(uint64_t now, uint64_t promotedAt, uint64_t directRx, uint64_t relayRx,
                          uint32_t lossX100, bool videoStalled)
        {
            if (now - promotedAt < 1600) return false;
            const bool silent = now >= directRx && now - directRx >= 1700;
            if (lossX100 < 1200 && !videoStalled) badSince = 0;
            else if (badSince == 0) badSince = now;
            const bool poor = badSince != 0 && now - badSince >= 2200;
            const bool standbyReady = relayRx != 0 && now >= relayRx && now - relayRx < kStandbyFreshMs;
            return standbyReady && (silent || poor);
        }

        uint64_t badSince = 0;
    };

    struct MediaPathHealth
    {
        uint64_t Update(uint64_t now, uint64_t lastRx, uint32_t lossX100, uint32_t rttMs, bool videoStalled)
        {
            const bool silent = lastRx != 0 && now >= lastRx && now - lastRx >= 1700;
            const bool poor = silent || videoStalled || lossX100 >= 1200 || rttMs >= 300 ||
                              (rttMs >= 240 && lossX100 >= 300);
            if (!poor) badSince = 0;
            else if (badSince == 0) badSince = now;
            return silent ? lastRx : badSince;
        }

        uint64_t badSince = 0;
    };

    struct RollingLossWindow
    {
        static constexpr uint64_t kBucketMs = 500ULL;
        static constexpr size_t kBucketCount = 8;
        static constexpr uint64_t kFastBuckets = 3;

        struct Bucket
        {
            uint64_t slot = 0;
            uint64_t recv = 0;
            uint64_t lost = 0;
        };

        void Reset()
        {
            lastSlot = 0;
            buckets = {};
        }

        void Record(uint64_t nowMs, uint64_t recvCount, uint64_t lostCount)
        {
            const uint64_t slot = (nowMs / kBucketMs) + 1ULL;
            if (lastSlot != 0 && slot > lastSlot)
            {
                const uint64_t delta = slot - lastSlot;
                if (delta >= kBucketCount)
                {
                    buckets = {};
                }
                else
                {
                    for (uint64_t s = lastSlot + 1ULL; s <= slot; ++s)
                    {
                        buckets[s % kBucketCount] = {s, 0, 0};
                    }
                }
            }
            if (slot > lastSlot)
            {
                lastSlot = slot;
            }
            auto& b = buckets[slot % kBucketCount];
            if (b.slot != slot)
            {
                b = {slot, 0, 0};
            }
            b.recv += recvCount;
            b.lost += lostCount;
        }

        uint32_t ComputePercentX100(uint64_t nowMs, uint64_t maxBuckets = kBucketCount) const
        {
            if (maxBuckets == 0 || maxBuckets > kBucketCount)
            {
                maxBuckets = kBucketCount;
            }
            const uint64_t curSlot = (nowMs / kBucketMs) + 1ULL;
            uint64_t totalRecv = 0;
            uint64_t totalLost = 0;
            for (const auto& b : buckets)
            {
                if (b.slot != 0 && curSlot >= b.slot && (curSlot - b.slot) < maxBuckets)
                {
                    totalRecv += b.recv;
                    totalLost += b.lost;
                }
            }
            const uint64_t total = totalRecv + totalLost;
            if (total == 0 || totalLost == 0) return 0U;
            const uint64_t pct = (totalLost * 10000ULL) / total;
            return pct >= 10000ULL ? 10000U : static_cast<uint32_t>(pct);
        }

        uint64_t lastSlot = 0;
        std::array<Bucket, kBucketCount> buckets{};
    };
}
