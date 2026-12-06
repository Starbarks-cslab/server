#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>

class ServerStats {
public:
    using Clock = std::chrono::steady_clock;
    explicit ServerStats(Clock::time_point started = Clock::now()) : started_(started) {}

    std::string heartbeat_json(std::uint16_t port, bool database_ready,
                               std::size_t device_count, Clock::time_point now = Clock::now()) const;

private:
    Clock::time_point started_;
};
