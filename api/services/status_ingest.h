#pragma once

#include <optional>
#include <string>
#include <string_view>

class DeviceService;

/** @brief Topic filters of the statuses the controllers publish over MQTT. */
inline constexpr std::string_view main_status_filter = "capsule-dispenser/v1/+/main/status";
inline constexpr std::string_view module_status_filter = "capsule-dispenser/v1/+/modules/+/status";

/**
 * @brief Applies a controller status received over MQTT, as the realtime REST routes do.
 *
 * A message that is malformed, addresses another device than its topic, or names an
 * unregistered device or module is logged and dropped.
 *
 * @return The device ID when the stored state changed.
 */
std::optional<std::string> ingest_mqtt_status(const DeviceService& service, std::string_view topic,
                                              std::string_view payload);
