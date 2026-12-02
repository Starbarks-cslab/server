#pragma once

#include <cstdint>
#include <string>

struct ServerConfig {
    
    ///< Path to the database file.
    std::string database_path;
    ///< Port on which the server listens.
    uint16_t port;
};

ServerConfig load_server_config(const std::string& path);
