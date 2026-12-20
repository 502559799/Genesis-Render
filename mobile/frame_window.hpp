#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

namespace Genesis::Mobile
{
    struct FrameSummary
    {
        unsigned intervals, over33, over50;
        double duration_ms, p50_ms, p95_ms, p99_ms, max_ms;
    };

    // Count consecutive successful submissions, not display presents or
    // engine polls. Include acquire retries; never bridge a suspension.
    class FrameWindow
    {
    public:
        void reset() { count_ = 0; started_ = false; }

        bool submit(double now_ms, FrameSummary &out)
        {
            if (!started_)
            {
                started_ = true;
                start_ = previous_ = now_ms;
                return false;
            }
            times_[count_++] = now_ms - previous_;
            previous_ = now_ms;
            if (now_ms - start_ < 2000 && count_ < times_.size()) return false;
            const auto end = times_.begin() + count_;
            std::sort(times_.begin(), end);
            auto above = [&](double threshold) {
                return unsigned(end - std::upper_bound(times_.begin(), end, threshold));
            };
            auto percentile = [&](unsigned p) { return times_[(count_ * p - 1) / 100]; };
            out = {count_, above(1000. / 30), above(50), now_ms - start_,
                   percentile(50), percentile(95), percentile(99), times_[count_ - 1]};
            start_ = now_ms;
            count_ = 0;
            return true;
        }

    private:
        std::array<double, 512> times_;
        unsigned count_ = 0;
        bool started_ = false;
        double start_ = 0, previous_ = 0;
    };
}
