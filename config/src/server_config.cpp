#include "server_config.h"

#include "ini_reader.h"

#include <cstdint>
#include <limits>
#include <stdexcept>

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

    return config;
}
