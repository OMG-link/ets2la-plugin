#pragma once

#include <chrono>
#include <cstdint>

namespace link_ets2_nav {
struct ProbeMetrics {
    std::uint64_t event_callbacks = 0, channel_callbacks = 0;
    std::uint64_t full_encodes = 0, update_encodes = 0, sent_bytes = 0;
    std::uint64_t collect_ns = 0, encode_ns = 0;
};

inline ProbeMetrics probe_metrics;

class ProbeTimer {
public:
    explicit ProbeTimer(std::uint64_t& total) : total_(total) {}

    ~ProbeTimer()
    {
        total_ += std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - start_).count();
    }

private:
    std::uint64_t& total_;
    const std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();
};
}
