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
        ///< Broker identity; empty connects without credentials.
        std::string username;
        ///< Read from the MQTT_PASSWORD environment variable, never from the INI file.
        std::string password;
    };
    
    ///< Path to the database file.
    std::string database_path;
    ///< Port on which the server listens.
    uint16_t port;
    ///< Reset and seed the database at startup.
    bool bootstrap = false;
    MqttSettings mqtt;
};

ServerConfig load_server_config(const std::string& path);
