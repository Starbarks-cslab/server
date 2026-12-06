#include "server_stats.h"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

TEST(ServerStats, ReportsDomainHealthAndUptime) {
    const auto start = ServerStats::Clock::now();
    const ServerStats stats(start);
    const auto heartbeat = nlohmann::json::parse(stats.heartbeat_json(
        18080, true, 3, start + std::chrono::seconds(12)));
    EXPECT_EQ(heartbeat.at("uptimeSeconds"), 12);
    EXPECT_EQ(heartbeat.at("restPort"), 18080);
    EXPECT_EQ(heartbeat.at("database"), "up");
    EXPECT_EQ(heartbeat.at("deviceCount"), 3);
    const auto failed = nlohmann::json::parse(stats.heartbeat_json(18080, false, 0, start));
    EXPECT_EQ(failed.at("database"), "down");
    EXPECT_FALSE(failed.contains("deviceCount"));
}
