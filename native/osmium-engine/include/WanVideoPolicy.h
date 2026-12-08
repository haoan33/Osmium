#pragma once

#include <algorithm>
#include <cstdint>

namespace osmium::video
{
    struct WanVideoProfile
    {
        int maxBitrateKbps;
        int width;
        int height;
        int fps;
    };

    // WAN keeps the user's resolution; bitrate alone adapts to the path.
    inline constexpr WanVideoProfile kWanVideoProfiles[] = {
        {0, 0, 0, 0},
    };
    inline constexpr int kWanFullProfile = 0;
    inline constexpr int kWanMinBitrateKbps = 500;

    constexpr int DecreaseWanBitrateKbps(int bitrateKbps, int percent)
    {
        return (std::max)(kWanMinBitrateKbps, bitrateKbps * percent / 100);
    }

    constexpr int StartWanBitrateKbps(int ceilingKbps)
    {
        return (std::min)(ceilingKbps, std::clamp(ceilingKbps / 4, 1500, 16000));
    }

    constexpr int StartNearWanBitrateKbps(int ceilingKbps)
    {
        return (std::min)(ceilingKbps, std::clamp((ceilingKbps * 3) / 4, 4000, 50000));
    }

    class VideoBitrateProbe
    {
    public:
        void Reset(uint64_t now)
        {
            *this = {};
            lastChangeMs = now;
        }

        void AllowImmediateProbe(uint64_t now)
        {
            retryAtMs = 0;
            cautiousUntilMs = 0;
            failures = 0;
            noisySamples = 0;
            if (!cleanSinceMs) cleanSinceMs = now;
            if (cleanSamples < 2) cleanSamples = 2;
        }

        int Interrupt(uint64_t now, int current, bool isLan = false)
        {
            cleanSinceMs = 0;
            cleanSamples = 0;
            if (!previousKbps) return current;
            const int rollback = (std::min)(current, previousKbps);
            if (current > previousKbps) {
                rejectedKbps = current;
                cautiousUntilMs = now + (isLan ? 4000ULL : 12000ULL);
            }
            previousKbps = 0;
            const uint32_t maxFailures = isLan ? 2U : 4U;
            failures = (std::min)(failures + 1U, maxFailures);
            const uint64_t baseRetryMs = isLan ? 700ULL : 1250ULL;
            retryAtMs = now + (baseRetryMs << failures);
            lastChangeMs = now;
            return rollback;
        }

        void Cut(uint64_t now, bool isLan = false)
        {
            Interrupt(now, 0, isLan);
            retryAtMs = (std::max)(retryAtMs, now + (isLan ? 900ULL : 1400ULL));
        }

        int Observe(uint64_t now, uint32_t rttMs, uint32_t lossPermille, int trafficKbps,
                    int current, int applied, int ceiling, bool disruptiveEncoder, bool pressured,
                    bool isLan = false)
        {
            const uint32_t abortLossPermille = isLan ? 50U : 20U;
            const uint32_t noisyLossPermille = isLan ? 20U : 6U;
            if (pressured || lossPermille >= abortLossPermille) return Interrupt(now, current, isLan);
            if (!rttMs) return current;
            if (lastFeedbackMs && now - lastFeedbackMs > FeedbackTimeout()) {
                current = Interrupt(now, current, isLan);
            }
            lastFeedbackMs = now;
            if (!bestRttMs || rttMs < bestRttMs) bestRttMs = rttMs;
            const bool risingDelay = rttMs > bestRttMs + (std::max)(25U, bestRttMs / 3);
            const bool probeDelay = previousKbps && rttMs > probeRttMs + (std::max)(20U, probeRttMs / 4);
            if (risingDelay || probeDelay || lossPermille > noisyLossPermille) {
                cleanSinceMs = 0;
                cleanSamples = 0;
                if (++noisySamples >= 2) return Interrupt(now, current, isLan);
                return current;
            }

            noisySamples = 0;
            if (!cleanSinceMs) cleanSinceMs = now;
            if (applied != current || (!previousKbps && !isLan && trafficKbps < current / 6)) {
                cleanSamples = 0;
                return current;
            }
            if (previousKbps && now - lastChangeMs < (std::max)(200U, probeRttMs)) return current;
            cleanSamples = (std::min)(cleanSamples + 1U, 3U);
            const uint64_t settleMs = std::clamp<uint64_t>(rttMs * 2ULL + 200,
                disruptiveEncoder ? (isLan ? 550 : 850) : 450,
                disruptiveEncoder ? (isLan ? 1200 : 2000) : 1600);
            if (previousKbps) {
                if (now - lastChangeMs < settleMs || cleanSamples < 2) return current;
                previousKbps = 0;
                if (failures) --failures;
            }
            const bool cautious = now < cautiousUntilMs;
            if (cautious) ceiling = (std::min)(ceiling, rejectedKbps * 9 / 10);
            if (current >= ceiling || now < retryAtMs || now - lastChangeMs < settleMs ||
                now - cleanSinceMs < 250 || cleanSamples < 2) return current;

            const bool rapid = !cautious && failures == 0 && (!retryAtMs || now - cleanSinceMs >= 1400);
            const int step = rapid
                ? std::clamp(current * 65 / 100, 500, isLan ? 25000 : 12000)
                : (isLan ? std::clamp(current / 3, 500, 12000) : std::clamp(current / 5, 120, 3500));
            previousKbps = current;
            lastChangeMs = now;
            probeRttMs = rttMs;
            cleanSamples = 0;
            return (std::min)(ceiling, current + step);
        }

        int CheckTimeout(uint64_t now, int current)
        {
            if (previousKbps && now - lastFeedbackMs > FeedbackTimeout()) {
                return Interrupt(now, current);
            }
            if (previousKbps && now - lastChangeMs > uint64_t{4500}) {
                current = (std::min)(current, previousKbps);
                previousKbps = 0;
                cleanSamples = 0;
                lastChangeMs = now;
            }
            return current;
        }

    private:
        uint64_t FeedbackTimeout() const { return std::clamp(bestRttMs * 4ULL + 700, 1300ULL, 3500ULL); }

        uint64_t lastChangeMs = 0;
        uint64_t lastFeedbackMs = 0;
        uint64_t cleanSinceMs = 0;
        uint64_t retryAtMs = 0;
        uint64_t cautiousUntilMs = 0;
        int previousKbps = 0;
        int rejectedKbps = 0;
        uint32_t bestRttMs = 0;
        uint32_t probeRttMs = 0;
        uint32_t cleanSamples = 0;
        uint32_t noisySamples = 0;
        uint32_t failures = 0;
    };

    constexpr int SelectWanVideoProfile(int current, int bitrateKbps, bool allowIncrease,
                                        int configuredBitrateKbps)
    {
        while (current > 0 && bitrateKbps <= kWanVideoProfiles[current - 1].maxBitrateKbps)
            --current;
        while (allowIncrease && current < kWanFullProfile &&
               bitrateKbps > kWanVideoProfiles[current].maxBitrateKbps &&
               (bitrateKbps >= configuredBitrateKbps ||
                bitrateKbps > kWanVideoProfiles[current].maxBitrateKbps * 5 / 4))
            ++current;
        return current;
    }

    constexpr uint64_t WanPacingRateKbps(int bitrateKbps, int congestionLevel)
    {
        const auto rateKbps = static_cast<uint64_t>((std::max)(600, bitrateKbps));
        if (congestionLevel >= 2) return rateKbps;
        if (congestionLevel == 1) return rateKbps * 12 / 10;
        return rateKbps * 135 / 100;
    }

    struct WanPacketPacer
    {
        uint64_t nextSendUs = 0;

        constexpr uint64_t ReadyAt(uint64_t nowUs) const
        {
            return (std::max)(nowUs, nextSendUs);
        }

        constexpr void ScheduleNext(uint64_t nowUs, uint64_t wireBytes, uint64_t rateKbps,
                                    uint64_t minSpacingUs = 80)
        {
            const uint64_t spacingUs = (wireBytes * 8000 + rateKbps - 1) / rateKbps;
            nextSendUs = nowUs + (std::max)(minSpacingUs, spacingUs);
        }
    };
}
