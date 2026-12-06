#include "status_publisher.h"

#include "common/mqtt_topics.h"
#include "reading_store.h"

#include <spdlog/spdlog.h>

StatusPublisher::StatusPublisher(IMqttPublisher& mqtt, ReadingStore& store, std::uint16_t port,
                                 std::chrono::seconds interval, ServerStats::Clock::time_point started)
    : mqtt_(mqtt), store_(store), port_(port), interval_(interval), stats_(started),
      thread_(&StatusPublisher::run, this) {}

StatusPublisher::~StatusPublisher() {
    stop_ = true;
    thread_.join();
}

void StatusPublisher::run() {
    bool was_connected = false;
    auto next = ServerStats::Clock::now();
    while (!stop_) {
        const auto now = ServerStats::Clock::now();
        const bool connected = mqtt_.connected();
        if (connected && (!was_connected || now >= next)) {
            publish_heartbeat();
            next = now + interval_;
        }
        was_connected = connected;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

void StatusPublisher::publish_heartbeat() {
    bool ready = true;
    std::size_t count = 0;
    try {
        store_.checkHealth();
        count = store_.listDevices().size();
    } catch (const PersistenceError& error) {
        spdlog::error("MQTT heartbeat database check failed: {}", error.what());
        ready = false;
    }
    if (!mqtt_.publish(std::string(common::mqtt::server_heartbeat),
                       stats_.heartbeat_json(port_, ready, count))) {
        spdlog::warn("MQTT heartbeat could not be queued");
    }
}
