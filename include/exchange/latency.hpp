#pragma once
// Collects latency samples (nanoseconds) and prints percentiles.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace exch {

class LatencyRecorder {
public:
    explicit LatencyRecorder(std::size_t reserve = 1 << 20) { samples_.reserve(reserve); }

    void add(std::uint64_t ns) { samples_.push_back(ns); }
    std::size_t count() const { return samples_.size(); }

    // Value at fraction p (0..1). Sorts on first use after new samples.
    std::uint64_t percentile(double p) {
        if (samples_.empty()) return 0;
        if (!sorted_ || sorted_n_ != samples_.size()) {
            std::sort(samples_.begin(), samples_.end());
            sorted_ = true;
            sorted_n_ = samples_.size();
        }
        const auto i = static_cast<std::size_t>(p * static_cast<double>(samples_.size() - 1));
        return samples_[i];
    }

    void print(const char* name) {
        if (samples_.empty()) {
            std::printf("  %-22s no samples\n", name);
            return;
        }
        std::printf("  %-22s n=%-8zu p50 %6.2f us   p90 %6.2f us   p99 %6.2f us   p99.9 %7.2f us\n", name,
                    samples_.size(), us(percentile(0.50)), us(percentile(0.90)), us(percentile(0.99)),
                    us(percentile(0.999)));
    }

private:
    static double us(std::uint64_t ns) { return static_cast<double>(ns) / 1000.0; }
    std::vector<std::uint64_t> samples_;
    bool sorted_ = false;
    std::size_t sorted_n_ = 0;
};

}  // namespace exch
