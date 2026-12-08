#include "server_config.h"

#include "ini_reader.h"

#include <cstdint>
#include <cstdlib>
#include <limits>
#include <stdexcept>

namespace {

constexpr char mqtt_password_variable[] = "MQTT_PASSWORD";

}  // namespace

ServerConfig load_server_config(const std::string& path) {
    const IniReader reader(path);
    ServerConfig config{};

    config.database_path = reader.get("database", "path");
    if (config.database_path.empty()) {
        throw std::invalid_argument("[database] path must not be empty");
    }
    if (reader.has("database", "bootstrap")) {
        config.bootstrap = reader.get_bool("database", "bootstrap");
    }

    const int port = reader.get_int("server", "port");
    if (port < 1 || port > std::numeric_limits<std::uint16_t>::max()) {
        throw std::invalid_argument("[server] port must be between 1 and 65535");
    }
    config.port = static_cast<std::uint16_t>(port);

    auto& mqtt = config.mqtt;
    if (reader.has("mqtt", "enabled")) mqtt.enabled = reader.get_bool("mqtt", "enabled");
    if (reader.has("mqtt", "host")) mqtt.host = reader.get("mqtt", "host");
    if (reader.has("mqtt", "client_id")) mqtt.client_id = reader.get("mqtt", "client_id");
    if (reader.has("mqtt", "port")) {
        const int value = reader.get_int("mqtt", "port");
        if (value < 1 || value > 65535) throw std::invalid_argument("[mqtt] port must be between 1 and 65535");
        mqtt.port = static_cast<std::uint16_t>(value);
    }
    if (reader.has("mqtt", "keepalive_seconds")) mqtt.keepalive_seconds = reader.get_int("mqtt", "keepalive_seconds");
    if (reader.has("mqtt", "heartbeat_seconds")) mqtt.heartbeat_seconds = reader.get_int("mqtt", "heartbeat_seconds");
    if (mqtt.host.empty() || mqtt.client_id.empty() || mqtt.keepalive_seconds < 5 ||
        mqtt.heartbeat_seconds < 1) {
        throw std::invalid_argument("Invalid MQTT host, client ID, keepalive, or heartbeat interval");
    }

    if (reader.has("mqtt", "username")) mqtt.username = reader.get("mqtt", "username");
    if (!mqtt.username.empty()) {
        if (const char* password = std::getenv(mqtt_password_variable)) mqtt.password = password;
        if (mqtt.enabled && mqtt.password.empty()) {
            throw std::invalid_argument(std::string("[mqtt] username is set but ") +
                                        mqtt_password_variable + " is not set in the environment");
        }
    }

    return config;
}
