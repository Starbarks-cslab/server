#include "server_config.h"

#include "logging.h"

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

void print_usage() {
    std::cout <<
        "Usage: auth_server [--config FILE] [--help]\n"
        "  --config FILE  INI settings file (default auth_server.ini)\n"
        "  --help         show this help\n";
}

std::string parse_config_path(int argc, char** argv) {
    std::string config_path = "auth_server.ini";
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--config") {
            if (i + 1 >= argc) {
                throw std::invalid_argument("--config needs a file path");
            }
            config_path = argv[++i];
        } else if (arg == "-h" || arg == "--help") {
            print_usage();
            std::exit(0);
        } else {
            throw std::invalid_argument("unknown option " + arg);
        }
    }
    return config_path;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        const std::string config_path = parse_config_path(argc, argv);
        initialize_logger();
        const ServerConfig config = load_server_config(config_path);
        spdlog::info("Loaded server configuration from {} (port {})", config_path, config.port);

        // TODO: Start the authentication server.
        return 0;
    } catch (const std::invalid_argument& error) {
        spdlog::error("{}", error.what());
        print_usage();
        return 2;
    } catch (const std::exception& error) {
        spdlog::error("Authentication server failed: {}", error.what());
        return 1;
    }
}
