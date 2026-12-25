#include "server_config.h"

#include "logging.h"
#include "authorizer.h"
#include "reading_store.h"
#include "routes.h"
#include "mqtt_publisher.h"
#include "status_publisher.h"
#include "device_change_publisher.h"
#include "device_service.h"
#include "status_ingest.h"

#include <httplib.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

namespace {

std::atomic<bool> shutdown_requested{false};

void handle_shutdown_signal(int) {
    shutdown_requested.store(true, std::memory_order_relaxed);
}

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
    const auto started_at = std::chrono::steady_clock::now();
    try {
        const std::string config_path = parse_config_path(argc, argv);
        initialize_logger();
        if (std::signal(SIGINT, handle_shutdown_signal) == SIG_ERR || std::signal(SIGTERM, handle_shutdown_signal) == SIG_ERR) {
            throw std::runtime_error("Failed to install shutdown signal handlers");
        }
        
        const ServerConfig config = load_server_config(config_path);
        spdlog::info("Loaded server configuration from {} (port {})", config_path, config.port);

        ReadingStore store(config.database_path);
        if (config.bootstrap) {
            spdlog::warn("Bootstrapping :)");
            store.bootstrap();
        }

        auth::Authorizer authorizer(store);
        std::unique_ptr<MqttPublisher> mqtt;
        std::unique_ptr<StatusPublisher> status;
        std::unique_ptr<DeviceChangePublisher> changes;
        if (config.mqtt.enabled) {
            mqtt = std::make_unique<MqttPublisher>(config.mqtt);
            status = std::make_unique<StatusPublisher>(*mqtt, store, config.port,
                std::chrono::seconds(config.mqtt.heartbeat_seconds), started_at);
            changes = std::make_unique<DeviceChangePublisher>(*mqtt);

            // Controllers report their status over MQTT. The handler owns what it uses
            // because it runs on the MQTT thread until `mqtt` is destroyed.
            const auto apply_status = [service = DeviceService(store), notifier = DeviceChangePublisher(*mqtt)](
                                          const std::string& topic, const std::string& payload) mutable {
                const auto changed = ingest_mqtt_status(service, topic, payload);
                if (changed && !notifier.publish(*changed)) {
                    spdlog::warn("MQTT device change for {} could not be queued", *changed);
                }
            };
            mqtt->subscribe(std::string(main_status_filter), 1, apply_status);
            mqtt->subscribe(std::string(module_status_filter), 1, apply_status);
        }
        httplib::Server server;
        register_api_routes(server, authorizer, store, started_at, [&changes](const std::string& id) {
            if (changes && !changes->publish(id)) {
                spdlog::warn("MQTT device change for {} could not be queued", id);
            }
        });
        spdlog::info("Starting REST API on port {}", config.port);
        if (!server.bind_to_port(config.bind_address, config.port)) {
            throw std::runtime_error("Failed to listen on port " + std::to_string(config.port));
        }

        std::jthread shutdown_thread([&](std::stop_token stop) {
            while (!stop.stop_requested()) {
                if (shutdown_requested.load(std::memory_order_relaxed)) {
                    server.stop();
                    return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        });

        const bool listened = server.listen_after_bind();
        shutdown_thread.request_stop();
        shutdown_thread.join();
        if (!listened && !shutdown_requested) {
            throw std::runtime_error("Failed to listen on port " + std::to_string(config.port));
        }

        spdlog::warn("Shutting down");
        return 0;

    } catch (const std::invalid_argument& error) {
        spdlog::error("{}", error.what());
        print_usage();
        return 2;
    } catch (const std::exception& error) {
        spdlog::error("Server failed: {}", error.what());
        return 1;
    }
}
