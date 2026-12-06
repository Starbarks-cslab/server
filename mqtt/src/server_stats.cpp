#include "server_stats.h"

#include <nlohmann/json.hpp>

std::string ServerStats::heartbeat_json(std::uint16_t port, bool database_ready,
                                        std::size_t device_count, Clock::time_point now) const {
    nlohmann::json heartbeat{
        {"uptimeSeconds", std::chrono::duration_cast<std::chrono::seconds>(now - started_).count()},
        {"restPort", port},
        {"database", database_ready ? "up" : "down"},
    };
    if (database_ready) heartbeat["deviceCount"] = device_count;
    return heartbeat.dump();
}
