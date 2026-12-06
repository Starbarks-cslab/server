#pragma once

#include "mqtt_publisher.h"
#include "server_stats.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>

class ReadingStore;

class StatusPublisher {
public:
    StatusPublisher(IMqttPublisher& mqtt, ReadingStore& store, std::uint16_t port,
                    std::chrono::seconds interval, ServerStats::Clock::time_point started);
    ~StatusPublisher();
    StatusPublisher(const StatusPublisher&) = delete;
    StatusPublisher& operator=(const StatusPublisher&) = delete;

private:
    void run();
    void publish_heartbeat();

    IMqttPublisher& mqtt_;
    ReadingStore& store_;
    std::uint16_t port_;
    std::chrono::seconds interval_;
    ServerStats stats_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};
