#include "status_ingest.h"

#include "common/json.h"
#include "device_service.h"

#include <spdlog/spdlog.h>

#include <exception>
#include <mutex>
#include <vector>

namespace {

constexpr std::string_view topic_prefix = "capsule-dispenser/v1/";

std::vector<std::string> topic_levels(std::string_view topic) {
    std::vector<std::string> levels;
    std::size_t start = 0;
    while (true) {
        const auto end = topic.find('/', start);
        levels.emplace_back(topic.substr(start, end == std::string_view::npos ? end : end - start));
        if (end == std::string_view::npos) return levels;
        start = end + 1;
    }
}

// Statuses repeat every second, so a rejected publisher is reported once per reason.
void warn_dropped(std::string_view topic, std::string_view reason) {
    static std::mutex mutex;
    static std::string last;
    std::string key = std::string(topic) + '\n' + std::string(reason);
    {
        std::lock_guard lock(mutex);
        if (key == last) return;
        last = std::move(key);
    }
    spdlog::warn("MQTT status on {} dropped: {}", topic, reason);
}

}  // namespace

std::optional<std::string> ingest_mqtt_status(const DeviceService& service, std::string_view topic,
                                              std::string_view payload) {
    if (!topic.starts_with(topic_prefix)) return std::nullopt;
    const auto levels = topic_levels(topic.substr(topic_prefix.size()));

    try {
        if (levels.size() == 3 && levels[1] == "main" && levels[2] == "status") {
            const auto status = nlohmann::json::parse(payload).get<common::MainStatus>();
            const auto result = service.reportMainStatus(levels[0], status);
            if (!result) {
                warn_dropped(topic, "unregistered device");
                return std::nullopt;
            }
            return result->result == "applied" ? std::optional(levels[0]) : std::nullopt;
        }
        if (levels.size() == 4 && levels[1] == "modules" && levels[3] == "status") {
            auto body = nlohmann::json::parse(payload);
            // A main controller marks the readings it forwards for a module with "via".
            // The field is transport information, not part of the module status itself.
            std::string origin = "the module";
            if (const auto via = body.find("via"); via != body.end()) {
                origin = via->get<std::string>();
                body.erase(via);
            }
            const auto status = body.get<common::ModuleStatus>();
            const auto result = service.reportModuleStatus(levels[0], levels[2], status);
            if (result.result != "applied") return std::nullopt;
            spdlog::debug("Module {} status at {} received over MQTT from {}", levels[2], status.timestamp, origin);
            return levels[0];
        }
    } catch (const std::exception& error) {
        warn_dropped(topic, error.what());
    }
    return std::nullopt;
}
