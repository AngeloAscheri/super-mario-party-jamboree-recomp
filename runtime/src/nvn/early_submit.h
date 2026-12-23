#pragma once
#include <algorithm>
#include <array>
#include <cstdint>

namespace nx::nvn {

// Called only by the rendering thread. Compare the current policy with its
// opposite, then recheck the original to reject changes in scene complexity.
struct EarlySubmitPolicy {
    static constexpr int count = 120;
    struct Sample {
        double mean = 0, tail = 0, draws = 0, wait = 0;
    };
    std::array<Sample, 3> samples{};
    std::array<double, count> times{};
    int phase = 0, used = 0, settle = 12, cap = -1;
    double sum = 0, work = 0, waits = 0;
    uint64_t next = 0;
    bool preferred = false;

    bool active() const { return phase == 1 ? !preferred : preferred; }
    void clear_window() {
        used = 0;
        sum = work = waits = 0;
        settle = 12;
    }
    void cancel(uint64_t now) {
        phase = 0;
        clear_window();
        next = now + 2000000000ull;
    }
    static bool similar(double a, double b, double tolerance) {
        return std::min(a, b) >= (1.0 - tolerance) * std::max(a, b);
    }

    // Times in ms, monotonic clock in ns. No per-frame allocation or GPU queries.
    bool update(uint64_t now, double ms, double wait, uint64_t draws, int limit, bool eligible) {
        if (!eligible || ms <= 0 || ms > 100 || cap != limit) {
            cap = limit;
            if (phase || used || !settle) cancel(now);
            else settle = 12;
            return false;
        }
        if (now < next) return false;
        if (settle) {
            --settle;
            return false;
        }
        times[used++] = ms;
        sum += ms;
        work += double(draws);
        waits += wait;
        if (used < count) return false;
        std::sort(times.begin(), times.end());
        Sample s{sum / count, times[118], work / count, waits / count};
        samples[phase] = s;
        clear_window();
        // An already smooth, capped frame stream doesn't need a trial.
        if (!phase && limit > 0 && s.mean <= 1020.0 / limit && s.tail <= 1100.0 / limit) {
            next = now + 5000000000ull;
            return false;
        }
        if (phase && !similar(s.draws, samples[0].draws, 0.08)) {
            cancel(now);
            return false;
        }
        if (++phase < 3) return false;
        phase = 0;
        const auto& a = samples[0];
        const auto& b = samples[1];
        if (!similar(a.mean, s.mean, 0.05) || !similar(a.tail, s.tail, 0.15)) {
            cancel(now);
            return false;
        }
        const double mean = (a.mean + s.mean) * 0.5;
        const double tail = (a.tail + s.tail) * 0.5;
        // Demand a meaningful win without trading throughput for worse slow frames.
        if ((b.mean < mean * 0.97 && b.tail <= tail * 1.02) ||
            (b.tail < tail * 0.92 && b.mean <= mean * 1.005 && b.wait < (a.wait + s.wait) * 0.5))
            preferred = !preferred;
        next = now + 45000000000ull;
        return true;
    }
};
}  // namespace nx::nvn
