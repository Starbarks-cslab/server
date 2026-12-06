#include "device_change_publisher.h"

#include "common/mqtt_topics.h"
#include <nlohmann/json.hpp>

bool DeviceChangePublisher::publish(const std::string& device_id) {
    return mqtt_.publish(std::string(common::mqtt::devices_changed),
                         nlohmann::json{{"deviceId", device_id}}.dump(), 1, false);
}
