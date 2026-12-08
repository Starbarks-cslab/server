#include "server_config.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <string>

namespace {

std::string write_ini(const std::string& name, const std::string& database_path,
                      const std::string& port, const std::string& bootstrap = "") {
    const std::string path = testing::TempDir() + name;
    std::ofstream out(path);
    out << "[database]\npath = " << database_path << "\n";
    if (!bootstrap.empty()) out << "bootstrap = " << bootstrap << "\n";
    out << "[server]\nport = " << port << "\n";
    return path;
}

void set_environment(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

}  // namespace

TEST(ServerConfig, LoadsDatabasePathAndPort) {
    const ServerConfig config = load_server_config(write_ini("valid_server.ini", "users.sqlite3", "18080"));

    EXPECT_EQ(config.database_path, "users.sqlite3");
    EXPECT_EQ(config.port, 18080);
    EXPECT_FALSE(config.bootstrap);
}

TEST(ServerConfig, ReadsAndValidatesBootstrapFlag) {
    EXPECT_TRUE(load_server_config(write_ini("bootstrap_true.ini", "users.sqlite3", "18080", "true")).bootstrap);
    EXPECT_FALSE(load_server_config(write_ini("bootstrap_false.ini", "users.sqlite3", "18080", "false")).bootstrap);
    EXPECT_THROW(load_server_config(write_ini("bootstrap_invalid.ini", "users.sqlite3", "18080", "yes")),
                 std::invalid_argument);
}

TEST(ServerConfig, RejectsEmptyDatabasePath) {
    EXPECT_THROW(load_server_config(write_ini("empty_database_path.ini", "", "18080")), std::invalid_argument);
}

TEST(ServerConfig, RejectsPortsOutsideValidRange) {
    EXPECT_THROW(load_server_config(write_ini("zero_port.ini", "users.sqlite3", "0")), std::invalid_argument);
    EXPECT_THROW(load_server_config(write_ini("negative_port.ini", "users.sqlite3", "-1")), std::invalid_argument);
    EXPECT_THROW(load_server_config(write_ini("large_port.ini", "users.sqlite3", "65537")), std::invalid_argument);
}

TEST(ServerConfig, AcceptsLargestValidPort) {
    const ServerConfig config = load_server_config(write_ini("max_port.ini", "users.sqlite3", "65535"));

    EXPECT_EQ(config.port, 65535);
}

TEST(ServerConfig, LoadsMqttSettingsAndRejectsInvalidValues) {
    const auto path = write_ini("mqtt_server.ini", "users.sqlite3", "18080");
    {
        std::ofstream out(path, std::ios::app);
        out << "[mqtt]\nenabled = true\nhost = broker\nport = 1884\n"
               "client_id = server-1\nkeepalive_seconds = 20\nheartbeat_seconds = 5\n";
    }
    const auto config = load_server_config(path);
    EXPECT_TRUE(config.mqtt.enabled);
    EXPECT_EQ(config.mqtt.host, "broker");
    EXPECT_EQ(config.mqtt.port, 1884);
    EXPECT_EQ(config.mqtt.client_id, "server-1");
    EXPECT_EQ(config.mqtt.heartbeat_seconds, 5);

    const auto invalid = write_ini("mqtt_invalid.ini", "users.sqlite3", "18080");
    {
        std::ofstream out(invalid, std::ios::app);
        out << "[mqtt]\nport = 65536\n";
    }
    EXPECT_THROW(load_server_config(invalid), std::invalid_argument);
}

TEST(ServerConfig, ReadsMqttPasswordFromEnvironmentWhenUsernameIsSet) {
    const auto path = write_ini("mqtt_credentials.ini", "users.sqlite3", "18080");
    {
        std::ofstream out(path, std::ios::app);
        out << "[mqtt]\nenabled = true\nusername = server\n";
    }

    set_environment("MQTT_PASSWORD", "");
    EXPECT_THROW(load_server_config(path), std::invalid_argument);

    set_environment("MQTT_PASSWORD", "secret");
    const auto config = load_server_config(path);
    EXPECT_EQ(config.mqtt.username, "server");
    EXPECT_EQ(config.mqtt.password, "secret");

    const auto anonymous = load_server_config(write_ini("mqtt_anonymous.ini", "users.sqlite3", "18080"));
    EXPECT_TRUE(anonymous.mqtt.username.empty());
    EXPECT_TRUE(anonymous.mqtt.password.empty());
    set_environment("MQTT_PASSWORD", "");
}
