#pragma once

#include <cstdint>
#include <string>

struct ServerConfig {
    struct MqttSettings {
        bool enabled = false;
        std::string host = "127.0.0.1";
        uint16_t port = 1883;
        std::string client_id = "cslab-server";
        int keepalive_seconds = 30;
        int heartbeat_seconds = 10;
    };
    
    ///< Path to the database file.
    std::string database_path;
    ///< Port on which the server listens.
    uint16_t port;
    std::string bind_address = "0.0.0.0";
    ///< Reset and seed the database at startup.
    bool bootstrap = false;
    MqttSettings mqtt;
};

ServerConfig load_server_config(const std::string& path);
