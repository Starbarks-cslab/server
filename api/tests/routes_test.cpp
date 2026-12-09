#include "routes.h"
#include "authorizer.h"
#include "common/json.h"
#include "device_service.h"
#include "reading_store.h"

#include <httplib.h>
#include <gtest/gtest.h>
#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <mutex>
#include <regex>
#include <stdexcept>
#include <thread>
#include <vector>
#include <unistd.h>

namespace {

constexpr char kTestDeviceKey[] = "demo-device-key-32-chars-0123456789";

httplib::Headers machineKey() {
    return {{"X-Device-Key", kTestDeviceKey}};
}

class RunningApiServer {
public:
    explicit RunningApiServer(const std::string& path = ":memory:",
                              std::chrono::steady_clock::time_point started_at = std::chrono::steady_clock::now(),
                              std::function<void(const std::string&)> device_changed = {})
        : store_(path) {
        store_.bootstrap();
        store_.createUser({"disabled", "Disabled Admin", "DISABLED-CARD", 0, true, false});
        register_api_routes(server_, authorizer_, store_, started_at, std::move(device_changed));
        port_ = server_.bind_to_any_port("127.0.0.1");
        if (port_ <= 0) {
            throw std::runtime_error("Unable to bind API test server");
        }
        thread_ = std::thread([this] { server_.listen_after_bind(); });
    }

    ~RunningApiServer() {
        server_.stop();
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    int port() const {
        return port_;
    }

    ReadingStore& store() { return store_; }

private:
    ReadingStore store_;
    auth::Authorizer authorizer_{store_};
    httplib::Server server_;
    int port_ = 0;
    std::thread thread_;
};

class TemporaryDatabase {
public:
    TemporaryDatabase() {
        char path[] = "/tmp/dispenser-health-XXXXXX";
        const int fd = mkstemp(path);
        if (fd < 0) throw std::runtime_error("Unable to create health test database");
        path_ = path;
        if (close(fd) != 0) throw std::runtime_error("Unable to close health test database");
    }

    ~TemporaryDatabase() {
        std::error_code error;
        std::filesystem::remove(path_, error);
    }

    const std::string& path() const { return path_; }

private:
    std::string path_;
};

}  // namespace

TEST(ApiRoutes, NotifiesOnlyForAppliedDeviceChanges) {
    std::mutex mutex;
    std::vector<std::string> changes;
    RunningApiServer server(":memory:", std::chrono::steady_clock::now(), [&](const std::string& id) {
        std::lock_guard lock(mutex);
        changes.push_back(id);
    });
    httplib::Client client("127.0.0.1", server.port());
    const auto machine = machineKey();
    const std::string path = "/api/v1/realtime/devices/demo-dispenser/status";
    const nlohmann::json status{{"dispenserId", "demo-dispenser"}, {"timestamp", "2026-12-06T10:00:00Z"},
                                {"connection", "primary"}, {"fault", "none"}};
    for (int i = 0; i < 2; ++i) {
        const auto response = client.Post(path, machine, status.dump(), "application/json");
        ASSERT_TRUE(response);
        ASSERT_EQ(response->status, 200);
    }
    std::lock_guard lock(mutex);
    ASSERT_EQ(changes.size(), 1U);
    EXPECT_EQ(changes.front(), "demo-dispenser");
}

TEST(ApiRoutes, ManagesFlavorsAndAttachedModulesSafely) {
    RunningApiServer server;
    httplib::Client client("127.0.0.1", server.port());
    const httplib::Headers admin{{"X-Card-Identifier", "DEMO-ADMIN-CARD"}};
    auto response = client.Get("/api/v1/flavors");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 200);
    const nlohmann::json flavor{{"flavorId", "vanilla"}, {"name", "Vanilla"}};
    response = client.Post("/api/v1/flavors", admin, flavor.dump(), "application/json");
    ASSERT_TRUE(response);
    ASSERT_EQ(response->status, 201);
    response = client.Put("/api/v1/flavors/vanilla", admin,
        R"({"name":"Vanilla Bean","isActive":true})", "application/json");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 200);
    EXPECT_EQ(server.store().findFlavor("vanilla")->name, "Vanilla Bean");
    response = client.Get("/api/v1/flavors", admin);
    ASSERT_TRUE(response);
    EXPECT_EQ(nlohmann::json::parse(response->body).at("items").size(), 3U);

    nlohmann::json module{{"moduleId", "new-module"}, {"flavorId", "vanilla"},
        {"unitWeight", 11.5}, {"lowStockThreshold", 3}, {"sensorTolerance", 0.5},
        {"verificationIntervalSeconds", 60}, {"retryLimit", 2}};
    response = client.Post("/api/v1/devices/missing/modules", admin, module.dump(), "application/json");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 404);
    EXPECT_FALSE(server.store().findModule("new-module"));
    response = client.Post("/api/v1/devices/demo-dispenser/modules", admin, module.dump(), "application/json");
    ASSERT_TRUE(response);
    ASSERT_EQ(response->status, 201);
    EXPECT_EQ(server.store().listModules("demo-dispenser").size(), 3U);
    response = client.Post("/api/v1/devices/demo-dispenser/modules", admin, module.dump(), "application/json");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 409);
    auto invalid_module = module;
    invalid_module["moduleId"] = "invalid-module";
    invalid_module["unitWeight"] = 0;
    response = client.Post("/api/v1/devices/demo-dispenser/modules", admin, invalid_module.dump(), "application/json");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 400);
    EXPECT_FALSE(server.store().findModule("invalid-module"));
    invalid_module["unitWeight"] = 10;
    invalid_module["retryLimit"] = 1.5;
    response = client.Post("/api/v1/devices/demo-dispenser/modules", admin, invalid_module.dump(), "application/json");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 400);

    const std::string path = "/api/v1/devices/demo-dispenser/modules/new-module/flavor";
    response = client.Put("/api/v1/flavors/vanilla", admin,
        R"({"name":"Vanilla","isActive":false})", "application/json");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 409);
    response = client.Put(path, admin, R"({"flavorId":"espresso"})", "application/json");
    ASSERT_TRUE(response);
    ASSERT_EQ(response->status, 200);
    EXPECT_EQ(server.store().findModule("new-module")->capsule_id, "espresso");
    EXPECT_EQ(server.store().findModule("new-module")->stock_state, "uncertain");
    response = client.Put("/api/v1/devices/missing/modules/new-module/flavor", admin,
        R"({"flavorId":"espresso"})", "application/json");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 404);
    EXPECT_EQ(server.store().recordModuleStatus({"demo-dispenser", "new-module",
        "2026-12-06T12:00:00Z", "espresso", 0.0, "idle"}), ReadingStore::StatusResult::Applied);
    EXPECT_EQ(server.store().findModule("new-module")->stock_state, "confirmed");
    response = client.Put("/api/v1/flavors/vanilla", admin,
        R"({"name":"Vanilla","isActive":false})", "application/json");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 200);
    response = client.Put(path, admin, R"({"flavorId":"espresso"})", "application/json");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 200);
    response = client.Put(path, admin, R"({"flavorId":"vanilla"})", "application/json");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 409);
    module["moduleId"] = "inactive-module";
    response = client.Post("/api/v1/devices/demo-dispenser/modules", admin, module.dump(), "application/json");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 409);
    EXPECT_FALSE(server.store().findModule("inactive-module"));
}

TEST(ApiRoutes, ExposesHealthOpenApiAndSwaggerUi) {
    const auto started_at = std::chrono::steady_clock::now() - std::chrono::seconds(5);
    RunningApiServer server(":memory:", started_at);
    httplib::Client client("127.0.0.1", server.port());

    const auto health = client.Get("/health");
    ASSERT_TRUE(health);
    EXPECT_EQ(200, health->status);
    EXPECT_EQ("no-store", health->get_header_value("Cache-Control"));
    const auto body = nlohmann::json::parse(health->body);
    EXPECT_EQ(body.at("up"), true);
    EXPECT_EQ(body.at("ready"), true);
    EXPECT_GE(body.at("uptime_seconds").get<std::int64_t>(), 5);
    EXPECT_EQ(body.at("checks").at("database"), "up");

    const auto next_health = client.Get("/health");
    ASSERT_TRUE(next_health);
    EXPECT_GE(nlohmann::json::parse(next_health->body).at("uptime_seconds").get<std::int64_t>(),
              body.at("uptime_seconds").get<std::int64_t>());

    const auto openapi = client.Get("/openapi.json");
    ASSERT_TRUE(openapi);
    EXPECT_EQ(200, openapi->status);
    const auto spec = nlohmann::json::parse(openapi->body);
    EXPECT_EQ(spec.at("openapi"), "3.0.3");
    const auto& responses = spec.at("paths").at("/health").at("get").at("responses");
    EXPECT_TRUE(responses.contains("200"));
    EXPECT_TRUE(responses.contains("503"));
    EXPECT_EQ(responses.at("503").at("content").at("application/json").at("schema").at("$ref"),
              "#/components/schemas/Health");

    const auto docs = client.Get("/docs");
    ASSERT_TRUE(docs);
    EXPECT_EQ(200, docs->status);
    EXPECT_NE(std::string::npos, docs->body.find("swagger-ui-bundle.js"));
    EXPECT_NE(std::string::npos, docs->body.find("/openapi.json"));
}

TEST(ApiRoutes, RealtimePublishesStatusAndRejectsStaleOrMismatchedObservations) {
    RunningApiServer server;
    httplib::Client client("127.0.0.1", server.port());
    const auto machine = machineKey();
    const std::string path = "/api/v1/realtime/devices/demo-dispenser";
    nlohmann::json main{{"dispenserId", "demo-dispenser"}, {"timestamp", "2026-12-06T10:00:00Z"},
                        {"connection", "primary"}, {"fault", "servo_jam"}};
    auto response = client.Post(path + "/status", machine, main.dump(), "application/json");
    ASSERT_TRUE(response);
    ASSERT_EQ(response->status, 200);
    EXPECT_EQ(nlohmann::json::parse(response->body).at("result"), "applied");
    EXPECT_EQ(server.store().findDevice("demo-dispenser")->service_state, "disabled");
    main["fault"] = "none";
    response = client.Post(path + "/status", machine, main.dump(), "application/json");
    ASSERT_TRUE(response);
    EXPECT_EQ(nlohmann::json::parse(response->body).at("result"), "stale");
    EXPECT_EQ(server.store().findDevice("demo-dispenser")->fault, "servo_jam");
    main["timestamp"] = "2026-12-06T10:00:01Z";
    response = client.Post(path + "/status", machine, main.dump(), "application/json");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 200);
    EXPECT_EQ(server.store().findDevice("demo-dispenser")->service_state, "enabled");

    nlohmann::json module{{"dispenserId", "demo-dispenser"}, {"moduleId", "demo-module-espresso"},
        {"timestamp", "2026-12-06T10:00:02Z"}, {"flavorId", "espresso"},
        {"weightGrams", 50.5}, {"state", "idle"}};
    const auto module_path = path + "/modules/demo-module-espresso/status";
    response = client.Post(module_path, machine, module.dump(), "application/json");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 200);
    const auto warning = server.store().findWarning("system-demo-module-espresso-LOW_STOCK");
    ASSERT_TRUE(warning);
    EXPECT_NE(warning->message.find("5 capsules"), std::string::npos);
    module["weightGrams"] = 60.5;
    response = client.Post(module_path, machine, module.dump(), "application/json");
    ASSERT_TRUE(response);
    EXPECT_EQ(nlohmann::json::parse(response->body).at("result"), "stale");
    module["timestamp"] = "2026-12-06T10:00:03Z";
    response = client.Post(module_path, machine, module.dump(), "application/json");
    ASSERT_TRUE(response);
    EXPECT_EQ(server.store().findWarning("system-demo-module-espresso-LOW_STOCK")->status, "resolved");
    module["moduleId"] = "other-module";
    response = client.Post(module_path, machine, module.dump(), "application/json");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 400);
    main["timestamp"] = "invalid-time";
    response = client.Post(path + "/status", machine, main.dump(), "application/json");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 400);

    response = client.Get(path + "/status", machine);
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 200);
    const auto snapshot = nlohmann::json::parse(response->body);
    EXPECT_EQ(snapshot.at("modules").size(), 2U);
    EXPECT_EQ(snapshot.at("device").at("connection"), "primary");
}

TEST(ApiRoutes, RealtimeEventsAccountOnceAndRefillsRequireANewerWeight) {
    RunningApiServer server;
    httplib::Client client("127.0.0.1", server.port());
    const auto machine = machineKey();
    const std::string path = "/api/v1/realtime/devices/demo-dispenser";
    nlohmann::json event{{"eventId", "rest-success"}, {"dispenserId", "demo-dispenser"},
        {"moduleId", "demo-module-espresso"}, {"timestamp", "2026-12-06T11:00:00Z"},
        {"kind", "dispenseSucceeded"}, {"cardIdentifier", "DEMO-USER-CARD"},
        {"flavorId", "espresso"}, {"quantity", 1}};
    for (const auto& result : {"applied", "duplicate"}) {
        const auto response = client.Post(path + "/events", machine, event.dump(), "application/json");
        ASSERT_TRUE(response);
        ASSERT_EQ(response->status, 200);
        EXPECT_EQ(nlohmann::json::parse(response->body).at("result"), result);
    }
    EXPECT_EQ(server.store().findUser("demo-user")->capsule_budget, 9);
    event["quantity"] = 0;
    event["kind"] = "dispenseFailed";
    auto response = client.Post(path + "/events", machine, event.dump(), "application/json");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 400);
    event["eventId"] = "rest-failure";
    event["timestamp"] = "2026-12-06T11:00:01Z";
    event["fault"] = "servo_jam";
    response = client.Post(path + "/events", machine, event.dump(), "application/json");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 200);
    EXPECT_EQ(server.store().findUser("demo-user")->capsule_budget, 9);
    EXPECT_EQ(server.store().findWarning("system-demo-module-espresso-FAULT")->status, "active");
    event.erase("cardIdentifier");
    event.erase("fault");
    event["eventId"] = "rest-refill";
    event["kind"] = "refillConfirmed";
    event["quantity"] = 10;
    event["timestamp"] = "2026-12-06T11:00:02Z";
    response = client.Post(path + "/events", machine, event.dump(), "application/json");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 200);
    EXPECT_FALSE(server.store().findModule("demo-module-espresso")->weight_grams);
    EXPECT_EQ(server.store().findModule("demo-module-espresso")->stock_state, "uncertain");
    nlohmann::json status{{"dispenserId", "demo-dispenser"}, {"moduleId", "demo-module-espresso"},
        {"timestamp", "2026-12-06T11:00:03Z"}, {"flavorId", "espresso"},
        {"weightGrams", 100.5}, {"state", "idle"}};
    response = client.Post(path + "/modules/demo-module-espresso/status", machine, status.dump(), "application/json");
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 200);
    EXPECT_EQ(server.store().findModule("demo-module-espresso")->stock_state, "confirmed");
    EXPECT_EQ(server.store().findModule("demo-module-espresso")->weight_grams, 100.5);
}

TEST(ApiRoutes, MachineRoutesRequireDeviceKeysAndFlavorListingIsPublic) {
    RunningApiServer server;
    httplib::Client client("127.0.0.1", server.port());
    const std::string path = "/api/v1/realtime/devices/demo-dispenser";
    const httplib::Headers user{{"X-Card-Identifier", "DEMO-USER-CARD"}};
    const httplib::Headers admin{{"X-Card-Identifier", "DEMO-ADMIN-CARD"}};
    const auto machine = machineKey();
    const auto missing = client.Post(path + "/events", "{}", "application/json");
    ASSERT_TRUE(missing);
    EXPECT_EQ(missing->status, 401);
    const auto wrong_key = client.Get(path + "/status",
        httplib::Headers{{"X-Device-Key", "incorrect-device-key-0123456789-abcdefgh"}});
    ASSERT_TRUE(wrong_key);
    EXPECT_EQ(wrong_key->status, 401);
    const auto main = client.Post(path + "/status", machine,
        R"({"dispenserId":"demo-dispenser","timestamp":"2026-12-06T12:00:00Z","connection":"primary","fault":"none"})",
        "application/json");
    ASSERT_TRUE(main);
    EXPECT_EQ(main->status, 200);
    const auto admin_write = client.Post(path + "/status", admin,
        R"({"dispenserId":"demo-dispenser","timestamp":"2026-12-06T12:00:01Z","connection":"primary","fault":"none"})",
        "application/json");
    ASSERT_TRUE(admin_write);
    EXPECT_EQ(admin_write->status, 401);
    const auto snapshot = client.Get(path + "/status", machine);
    ASSERT_TRUE(snapshot);
    EXPECT_EQ(snapshot->status, 200);
    const auto admin_snapshot = client.Get(path + "/status", admin);
    ASSERT_TRUE(admin_snapshot);
    EXPECT_EQ(admin_snapshot->status, 200);
    const auto user_snapshot = client.Get(path + "/status", user);
    ASSERT_TRUE(user_snapshot);
    EXPECT_EQ(user_snapshot->status, 403);
    const auto public_flavors = client.Get("/api/v1/flavors");
    ASSERT_TRUE(public_flavors);
    EXPECT_EQ(public_flavors->status, 200);
    const auto forbidden_admin_operation = client.Post("/api/v1/flavors", user,
        R"({"flavorId":"public-write","name":"Public Write"})", "application/json");
    ASSERT_TRUE(forbidden_admin_operation);
    EXPECT_EQ(forbidden_admin_operation->status, 403);
    const auto unauthenticated_admin_operation = client.Post("/api/v1/flavors",
        R"({"flavorId":"anonymous-write","name":"Anonymous Write"})", "application/json");
    ASSERT_TRUE(unauthenticated_admin_operation);
    EXPECT_EQ(unauthenticated_admin_operation->status, 401);
    const auto unknown = client.Get("/api/v1/realtime/devices/unknown/status", machine);
    ASSERT_TRUE(unknown);
    EXPECT_EQ(unknown->status, 401);
    const auto protected_list = client.Get("/api/v1/devices");
    ASSERT_TRUE(protected_list);
    EXPECT_EQ(protected_list->status, 401);
    const auto openapi = client.Get("/openapi.json");
    ASSERT_TRUE(openapi);
    const auto spec = nlohmann::json::parse(openapi->body);
    EXPECT_EQ(spec.at("paths").at("/api/v1/realtime/devices/{deviceId}/events")
                  .at("post").at("tags").at(1), "Machines");
    EXPECT_EQ(spec.at("paths").at("/api/v1/realtime/devices/{deviceId}/status")
                  .at("get").at("security"),
              nlohmann::json::array({{{"DeviceKey", nlohmann::json::array()}},
                                     {{"CardIdentifier", nlohmann::json::array()}}}));
    EXPECT_FALSE(spec.at("paths").at("/api/v1/flavors").at("get").contains("security"));
    EXPECT_EQ(spec.at("components").at("securitySchemes").at("DeviceKey").at("name"), "X-Device-Key");
    EXPECT_EQ(spec.at("components").at("schemas").at("DeviceRequest").at("required"),
              nlohmann::json::array({"deviceId", "name", "deviceKey"}));
}

TEST(ApiRoutes, DeviceHistoryRequiresAdminAndReturnsStoredEventsAndWarningTransitions) {
    RunningApiServer server;
    httplib::Client client("127.0.0.1", server.port());
    const httplib::Headers admin{{"X-Card-Identifier", "DEMO-ADMIN-CARD"}};
    const httplib::Headers user{{"X-Card-Identifier", "DEMO-USER-CARD"}};
    const auto posted = client.Post("/api/v1/realtime/devices/demo-dispenser/events", machineKey(),
        R"({"eventId":"history-event","dispenserId":"demo-dispenser","moduleId":"demo-module-espresso","timestamp":"2026-12-06T11:00:00Z","kind":"dispenseSucceeded","cardIdentifier":"DEMO-USER-CARD","flavorId":"espresso","quantity":1})",
        "application/json");
    ASSERT_TRUE(posted);
    ASSERT_EQ(posted->status, 200);
    common::Warning warning{"history-warning", "demo-dispenser", "demo-module-espresso", "FAULT",
                            "active", "Fault", "2026-12-06T11:00:00Z", "2026-12-06T11:00:00Z"};
    server.store().saveWarning(warning);
    warning.status = "resolved";
    warning.updated_at = "2026-12-06T11:01:00Z";
    server.store().saveWarning(warning);
    for (const auto& suffix : {"/events", "/warning-history"}) {
        const auto path = std::string("/api/v1/devices/demo-dispenser") + suffix;
        const auto forbidden = client.Get(path, user);
        ASSERT_TRUE(forbidden);
        EXPECT_EQ(forbidden->status, 403);
        const auto unknown = client.Get(std::string("/api/v1/devices/missing") + suffix, admin);
        ASSERT_TRUE(unknown);
        EXPECT_EQ(unknown->status, 404);
    }
    const auto events = client.Get("/api/v1/devices/demo-dispenser/events", admin);
    ASSERT_TRUE(events);
    ASSERT_EQ(events->status, 200);
    const auto event_items = nlohmann::json::parse(events->body).at("items");
    ASSERT_EQ(event_items.size(), 1U);
    EXPECT_EQ(event_items[0].at("eventId"), "history-event");
    EXPECT_EQ(event_items[0].at("userId"), "demo-user");
    EXPECT_FALSE(event_items[0].contains("cardIdentifier"));
    const auto history = client.Get("/api/v1/devices/demo-dispenser/warning-history", admin);
    ASSERT_TRUE(history);
    ASSERT_EQ(history->status, 200);
    const auto items = nlohmann::json::parse(history->body).at("items");
    ASSERT_EQ(items.size(), 2U);
    EXPECT_EQ(items[0].at("status"), "active");
    EXPECT_EQ(items[1].at("status"), "resolved");
    EXPECT_EQ(items[1].at("moduleId"), "demo-module-espresso");
}

TEST(ApiRoutes, RealtimeRejectsPathMismatchWithoutUpdatingOtherRecords) {
    RunningApiServer server;
    server.store().createDevice({"other-device", "Other"}, kTestDeviceKey);
    httplib::Client client("127.0.0.1", server.port());
    const auto machine = machineKey();
    const auto main = client.Post("/api/v1/realtime/devices/other-device/status", machine,
        R"({"dispenserId":"demo-dispenser","timestamp":"2026-12-06T12:00:00Z","connection":"primary","fault":"none"})",
        "application/json");
    ASSERT_TRUE(main);
    EXPECT_EQ(main->status, 400);
    EXPECT_EQ(server.store().findDevice("demo-dispenser")->connection, "unknown");
    const auto module = client.Post("/api/v1/realtime/devices/demo-dispenser/modules/demo-module-decaf/status", machine,
        R"({"dispenserId":"demo-dispenser","moduleId":"demo-module-espresso","timestamp":"2026-12-06T12:00:00Z","flavorId":"espresso","weightGrams":100.5,"state":"idle"})",
        "application/json");
    ASSERT_TRUE(module);
    EXPECT_EQ(module->status, 400);
    EXPECT_FALSE(server.store().findModule("demo-module-espresso")->weight_grams);
    const auto event = client.Post("/api/v1/realtime/devices/other-device/events", machine,
        R"({"eventId":"mismatched","dispenserId":"demo-dispenser","moduleId":"demo-module-espresso","timestamp":"2026-12-06T12:00:00Z","kind":"dispenseSucceeded","cardIdentifier":"DEMO-USER-CARD","flavorId":"espresso","quantity":1})",
        "application/json");
    ASSERT_TRUE(event);
    EXPECT_EQ(event->status, 400);
    EXPECT_EQ(server.store().findUser("demo-user")->capsule_budget, 10);
    EXPECT_FALSE(server.store().findEvent("mismatched"));
}

TEST(ApiRoutes, HealthReportsDatabaseFailureAndRecovery) {
    TemporaryDatabase file;
    RunningApiServer server(file.path());
    httplib::Client client("127.0.0.1", server.port());

    sqlite3* raw = nullptr;
    const int open_result = sqlite3_open(file.path().c_str(), &raw);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database(raw, sqlite3_close);
    ASSERT_EQ(open_result, SQLITE_OK);
    ASSERT_EQ(sqlite3_exec(database.get(), "ALTER TABLE users RENAME TO unavailable_users",
                           nullptr, nullptr, nullptr), SQLITE_OK);

    const auto failed = client.Get("/health");
    ASSERT_TRUE(failed);
    EXPECT_EQ(failed->status, 503);
    EXPECT_EQ("no-store", failed->get_header_value("Cache-Control"));
    const auto body = nlohmann::json::parse(failed->body);
    EXPECT_EQ(body.at("up"), true);
    EXPECT_EQ(body.at("ready"), false);
    EXPECT_EQ(body.at("checks").at("database"), "down");
    EXPECT_GE(body.at("uptime_seconds").get<std::int64_t>(), 0);

    ASSERT_EQ(sqlite3_exec(database.get(), "ALTER TABLE unavailable_users RENAME TO users",
                           nullptr, nullptr, nullptr), SQLITE_OK);
    const auto recovered = client.Get("/health");
    ASSERT_TRUE(recovered);
    EXPECT_EQ(recovered->status, 200);
    EXPECT_EQ(nlohmann::json::parse(recovered->body).at("ready"), true);
}

TEST(ApiRoutes, RejectsMissingUnknownInactiveAndAmbiguousCards) {
    RunningApiServer server;
    httplib::Client client("127.0.0.1", server.port());
    const auto missing = client.Get("/api/v1/users/me/budget");
    ASSERT_TRUE(missing);
    EXPECT_EQ(missing->status, 401);
    EXPECT_EQ(missing->body, R"({"error":"authentication_required"})");
    for (const auto& card : {"", "UNKNOWN-CARD", "DISABLED-CARD"}) {
        const auto result = client.Get("/api/v1/users/me/budget", httplib::Headers{{"X-Card-Identifier", card}});
        ASSERT_TRUE(result);
        EXPECT_EQ(result->status, 401);
        EXPECT_EQ(result->body.find(card[0] ? card : "X-Card-Identifier"), std::string::npos);
    }
    const auto duplicate = client.Get("/api/v1/users/me/budget",
                                     httplib::Headers{{"X-Card-Identifier", "DEMO-ADMIN-CARD"},
                                                      {"X-Card-Identifier", "DEMO-USER-CARD"}});
    ASSERT_TRUE(duplicate);
    EXPECT_EQ(duplicate->status, 401);
}

TEST(ApiRoutes, DerivesIdentityFromCardAndEnforcesAdminPermission) {
    RunningApiServer server;
    httplib::Client client("127.0.0.1", server.port());
    const httplib::Headers user{{"X-Card-Identifier", "DEMO-USER-CARD"}};
    const httplib::Headers admin_headers{{"X-Card-Identifier", "DEMO-ADMIN-CARD"}};
    const auto set_budget = client.Put("/api/v1/users/demo-admin/budget", admin_headers,
                                       R"({"capsuleBudget":20})", "application/json");
    ASSERT_TRUE(set_budget);
    ASSERT_EQ(set_budget->status, 200);
    const auto budget = client.Get("/api/v1/users/me/budget?userId=demo-admin", user);
    ASSERT_TRUE(budget);
    EXPECT_EQ(budget->status, 200);
    EXPECT_EQ(nlohmann::json::parse(budget->body).at("remainingCapsules"), 10);

    const auto forbidden = client.Get("/api/v1/users", user);
    ASSERT_TRUE(forbidden);
    EXPECT_EQ(forbidden->status, 403);
    EXPECT_EQ(forbidden->body, R"({"error":"permission_denied"})");

    const auto admin = client.Get("/api/v1/users", httplib::Headers{{"x-card-identifier", "DEMO-ADMIN-CARD"}});
    ASSERT_TRUE(admin);
    EXPECT_EQ(admin->status, 200);
    EXPECT_EQ(nlohmann::json::parse(admin->body).at("items").size(), 3U);

    const auto unknown_path = client.Get("/api/v1/future-route", user);
    ASSERT_TRUE(unknown_path);
    EXPECT_EQ(unknown_path->status, 403);
    const auto wrong_method = client.Post("/api/v1/users/me/budget", user, "", "application/json");
    ASSERT_TRUE(wrong_method);
    EXPECT_EQ(wrong_method->status, 403);
}

TEST(ApiRoutes, ManagesUsersAndBudgetsThroughTheService) {
    RunningApiServer server;
    httplib::Client client("127.0.0.1", server.port());
    const httplib::Headers admin{{"X-Card-Identifier", "DEMO-ADMIN-CARD"}};
    const httplib::Headers new_user{{"X-Card-Identifier", "NEW-CARD"}};
    const httplib::Headers updated_user{{"X-Card-Identifier", "UPDATED-CARD"}};

    const auto created = client.Post("/api/v1/users", admin,
                                     R"({"name":"New User","cardIdentifier":"NEW-CARD"})", "application/json");
    ASSERT_TRUE(created);
    ASSERT_EQ(created->status, 201);
    const auto body = nlohmann::json::parse(created->body);
    const auto id = body.at("userId").get<std::string>();
    EXPECT_TRUE(std::regex_match(id, std::regex("[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}")));
    EXPECT_EQ(body.at("cardIdentifier"), "NEW-CARD");
    EXPECT_EQ(body.at("name"), "New User");
    EXPECT_EQ(body.at("capsuleBudget"), 0);
    EXPECT_EQ(body.at("isAdmin"), false);
    EXPECT_EQ(body.at("isActive"), true);
    EXPECT_EQ(body.size(), 6U);
    const auto shared_response = body.get<common::api::UserResponse>();
    EXPECT_EQ(shared_response.user_id, id);
    EXPECT_EQ(shared_response.name, "New User");
    const auto stored = server.store().findUser(id);
    ASSERT_TRUE(stored);
    EXPECT_EQ(stored->name, "New User");
    EXPECT_TRUE(stored->is_active);
    EXPECT_FALSE(stored->is_admin);
    EXPECT_EQ(stored->capsule_budget, 0);

    const auto initial_budget = client.Get("/api/v1/users/me/budget", new_user);
    ASSERT_TRUE(initial_budget);
    EXPECT_EQ(nlohmann::json::parse(initial_budget->body).at("remainingCapsules"), 0);
    const auto got = client.Get(("/api/v1/users/" + id).c_str(), admin);
    ASSERT_TRUE(got);
    EXPECT_EQ(got->status, 200);
    EXPECT_EQ(nlohmann::json::parse(got->body), body);
    const auto listed = client.Get("/api/v1/users", admin);
    ASSERT_TRUE(listed);
    EXPECT_EQ(nlohmann::json::parse(listed->body).at("items").size(), 4U);
    const auto items = nlohmann::json::parse(listed->body).at("items");
    EXPECT_NE(std::find(items.begin(), items.end(), body), items.end());

    const auto updated = client.Put(("/api/v1/users/" + id).c_str(), admin,
                                    R"({"cardIdentifier":"UPDATED-CARD"})", "application/json");
    ASSERT_TRUE(updated);
    EXPECT_EQ(updated->status, 200);
    EXPECT_EQ(nlohmann::json::parse(updated->body).at("cardIdentifier"), "UPDATED-CARD");
    const auto old_card = client.Get("/api/v1/users/me/budget", new_user);
    ASSERT_TRUE(old_card);
    EXPECT_EQ(old_card->status, 401);
    const auto budget_updated = client.Put(("/api/v1/users/" + id + "/budget").c_str(), admin,
                                           R"({"capsuleBudget":12})", "application/json");
    ASSERT_TRUE(budget_updated);
    EXPECT_EQ(budget_updated->status, 200);
    EXPECT_EQ(nlohmann::json::parse(budget_updated->body),
              (nlohmann::json{{"userId", id}, {"remainingCapsules", 12}}));
    const auto budget = client.Get("/api/v1/users/me/budget", updated_user);
    ASSERT_TRUE(budget);
    EXPECT_EQ(nlohmann::json::parse(budget->body).at("remainingCapsules"), 12);

    const auto deleted = client.Delete(("/api/v1/users/" + id).c_str(), admin);
    ASSERT_TRUE(deleted);
    EXPECT_EQ(deleted->status, 204);
    EXPECT_TRUE(deleted->body.empty());
    const auto missing = client.Get(("/api/v1/users/" + id).c_str(), admin);
    ASSERT_TRUE(missing);
    EXPECT_EQ(missing->status, 404);
    const auto deleted_card = client.Get("/api/v1/users/me/budget", updated_user);
    ASSERT_TRUE(deleted_card);
    EXPECT_EQ(deleted_card->status, 401);
}

TEST(ApiRoutes, ManagesDevicesWarningsAndModuleThresholds) {
    RunningApiServer server;
    httplib::Client client("127.0.0.1", server.port());
    const httplib::Headers admin{{"X-Card-Identifier", "DEMO-ADMIN-CARD"}};
    const httplib::Headers user{{"X-Card-Identifier", "DEMO-USER-CARD"}};

    auto device = *server.store().findDevice("demo-dispenser");
    device.connection = "fallback";
    device.fault = "sensor";
    device.last_status = "status";
    device.service_state = "disabled";
    ASSERT_TRUE(server.store().updateDevice(device));
    server.store().saveWarning({"warning-1", "demo-dispenser", std::nullopt, "LOW_STOCK", "active",
                                "Stock is below threshold", "2026-12-05T00:00:00Z",
                                "2026-12-05T00:00:01Z"});

    const auto listed = client.Get("/api/v1/devices", admin);
    ASSERT_TRUE(listed);
    ASSERT_EQ(listed->status, 200);
    const auto devices = nlohmann::json::parse(listed->body).at("items");
    ASSERT_EQ(devices.size(), 1U);
    EXPECT_EQ(devices.front(), (nlohmann::json{{"deviceId", "demo-dispenser"}, {"name", "Demo Dispenser"}}));

    const auto denied = client.Get("/api/v1/devices", user);
    ASSERT_TRUE(denied);
    EXPECT_EQ(denied->status, 403);

    const auto invalid_key = client.Post("/api/v1/devices", admin,
        R"({"deviceId":"invalid-device","name":"Invalid Device","deviceKey":"short"})",
        "application/json");
    ASSERT_TRUE(invalid_key);
    EXPECT_EQ(invalid_key->status, 400);
    EXPECT_FALSE(server.store().findDevice("invalid-device"));
    const auto created = client.Post("/api/v1/devices", admin,
        R"({"deviceId":"extra-dispenser","name":"Extra Dispenser","deviceKey":"test-extra-device-key-32-chars-0123456789"})",
        "application/json");
    ASSERT_TRUE(created);
    EXPECT_EQ(created->status, 201);
    EXPECT_EQ(nlohmann::json::parse(created->body),
              (nlohmann::json{{"deviceId", "extra-dispenser"}, {"name", "Extra Dispenser"}}));
    const auto duplicate = client.Post("/api/v1/devices", admin,
        R"({"deviceId":"extra-dispenser","name":"Duplicate","deviceKey":"test-extra-device-key-32-chars-0123456789"})",
        "application/json");
    ASSERT_TRUE(duplicate);
    EXPECT_EQ(duplicate->status, 409);

    const auto found = client.Get("/api/v1/devices/demo-dispenser", admin);
    ASSERT_TRUE(found);
    EXPECT_EQ(found->status, 200);
    EXPECT_EQ(nlohmann::json::parse(found->body).at("name"), "Demo Dispenser");
    const auto updated = client.Put("/api/v1/devices/demo-dispenser", admin,
        R"({"name":"Renamed Dispenser","deviceKey":"rotated-test-device-key-32-chars-0123456789"})",
        "application/json");
    ASSERT_TRUE(updated);
    EXPECT_EQ(updated->status, 200);
    EXPECT_EQ(nlohmann::json::parse(updated->body).at("name"), "Renamed Dispenser");
    EXPECT_FALSE(nlohmann::json::parse(updated->body).contains("deviceKey"));
    EXPECT_FALSE(server.store().verifyDeviceKey("demo-dispenser", kTestDeviceKey));
    const std::string rotated_key = "rotated-test-device-key-32-chars-0123456789";
    EXPECT_TRUE(server.store().verifyDeviceKey("demo-dispenser", rotated_key));
    const auto renamed = client.Put("/api/v1/devices/demo-dispenser", admin,
        R"({"name":"Renamed Again"})", "application/json");
    ASSERT_TRUE(renamed);
    EXPECT_EQ(renamed->status, 200);
    EXPECT_TRUE(server.store().verifyDeviceKey("demo-dispenser", rotated_key));
    const auto stored = server.store().findDevice("demo-dispenser");
    ASSERT_TRUE(stored);
    EXPECT_EQ(stored->connection, "fallback");
    EXPECT_EQ(stored->fault, "sensor");
    EXPECT_EQ(stored->last_status, "status");
    EXPECT_EQ(stored->service_state, "disabled");

    const auto warnings = client.Get("/api/v1/devices/demo-dispenser/warnings", user);
    ASSERT_TRUE(warnings);
    ASSERT_EQ(warnings->status, 200);
    EXPECT_EQ(nlohmann::json::parse(warnings->body).at("items"),
              nlohmann::json::array({{{"type", "LOW_STOCK"}, {"status", "ACTIVE"},
                                      {"message", "Stock is below threshold"}}}));
    const auto missing_warnings = client.Get("/api/v1/devices/missing/warnings", user);
    ASSERT_TRUE(missing_warnings);
    EXPECT_EQ(missing_warnings->status, 404);

    const auto thresholds = client.Get(
        "/api/v1/devices/demo-dispenser/modules/demo-module-espresso/thresholds", admin);
    ASSERT_TRUE(thresholds);
    EXPECT_EQ(thresholds->status, 200);
    EXPECT_EQ(nlohmann::json::parse(thresholds->body),
              (nlohmann::json{{"lowStockThreshold", 5}, {"sensorTolerance", 0.5},
                              {"verificationIntervalSeconds", 60}}));
    const auto changed_thresholds = client.Put(
        "/api/v1/devices/demo-dispenser/modules/demo-module-espresso/thresholds", admin,
        R"({"lowStockThreshold":3,"sensorTolerance":0.75,"verificationIntervalSeconds":90})",
        "application/json");
    ASSERT_TRUE(changed_thresholds);
    EXPECT_EQ(changed_thresholds->status, 200);
    EXPECT_EQ(nlohmann::json::parse(changed_thresholds->body),
              (nlohmann::json{{"lowStockThreshold", 3}, {"sensorTolerance", 0.75},
                              {"verificationIntervalSeconds", 90}}));
    EXPECT_EQ(server.store().findModule("demo-module-espresso")->unit_weight, 10.0);
    const auto invalid_thresholds = client.Put(
        "/api/v1/devices/demo-dispenser/modules/demo-module-espresso/thresholds", admin,
        R"({"lowStockThreshold":3,"sensorTolerance":-1,"verificationIntervalSeconds":90})",
        "application/json");
    ASSERT_TRUE(invalid_thresholds);
    EXPECT_EQ(invalid_thresholds->status, 400);
    const auto wrong_device = client.Get(
        "/api/v1/devices/extra-dispenser/modules/demo-module-espresso/thresholds", admin);
    ASSERT_TRUE(wrong_device);
    EXPECT_EQ(wrong_device->status, 404);

    const auto missing_update = client.Put("/api/v1/devices/missing", admin,
        R"({"name":"Missing"})", "application/json");
    ASSERT_TRUE(missing_update);
    EXPECT_EQ(missing_update->status, 404);
    const auto deleted = client.Delete("/api/v1/devices/extra-dispenser", admin);
    ASSERT_TRUE(deleted);
    EXPECT_EQ(deleted->status, 204);
    const auto referenced_delete = client.Delete("/api/v1/devices/demo-dispenser", admin);
    ASSERT_TRUE(referenced_delete);
    EXPECT_EQ(referenced_delete->status, 409);
}

TEST(DeviceService, RecordsDispenseEventsAndProcessesPeriodicModuleStatus) {
    RunningApiServer server;
    auto module = *server.store().findModule("demo-module-espresso");
    module.lowstock_threshold = 9;
    module.weight_grams = 100.0;
    module.weight_observed_at = "2026-12-05T00:00:00Z";
    module.stock_state = "confirmed";
    module.state = "idle";
    ASSERT_TRUE(server.store().updateModule(module));

    DeviceService service(server.store());
    const common::DeviceEvent dispense{"event-1", "demo-dispenser", "demo-module-espresso",
        common::EventType::DispenseSucceeded, "2026-12-05T00:00:02Z", "DEMO-USER-CARD", std::nullopt,
        "espresso", 1, std::nullopt};
    EXPECT_EQ(service.processEvent(dispense), DeviceService::EventResult::Applied);
    EXPECT_EQ(server.store().findModule("demo-module-espresso")->weight_grams, 100.0);
    EXPECT_EQ(server.store().findUser("demo-user")->capsule_budget, 9);
    EXPECT_FALSE(server.store().findWarning("system-demo-module-espresso-LOW_STOCK"));

    EXPECT_EQ(service.processEvent(dispense), DeviceService::EventResult::Duplicate);
    EXPECT_EQ(server.store().findModule("demo-module-espresso")->weight_grams, 100.0);
    EXPECT_EQ(server.store().findUser("demo-user")->capsule_budget, 9);
    auto unknown_card = dispense;
    unknown_card.event_id = "event-unknown-card";
    unknown_card.card_identifier = "UNKNOWN-CARD";
    EXPECT_THROW(service.processEvent(unknown_card), std::invalid_argument);
    EXPECT_FALSE(server.store().findEvent("event-unknown-card"));
    EXPECT_EQ(server.store().findUser("demo-user")->capsule_budget, 9);
    ASSERT_TRUE(server.store().updateUserCard("demo-user", "UPDATED-DEMO-USER-CARD"));
    EXPECT_EQ(service.processEvent(dispense), DeviceService::EventResult::Duplicate);

    const common::DeviceEvent refill{"event-2", "demo-dispenser", "demo-module-espresso",
        common::EventType::RefillConfirmed, "2026-12-05T00:00:03Z", std::nullopt, std::nullopt,
        "espresso", 3, std::nullopt};
    EXPECT_EQ(service.processEvent(refill), DeviceService::EventResult::Applied);
    EXPECT_EQ(server.store().findModule("demo-module-espresso")->weight_grams, 100.0);
    EXPECT_FALSE(server.store().findWarning("system-demo-module-espresso-LOW_STOCK"));

    const common::DeviceEvent fault{"event-3", "demo-dispenser", "demo-module-espresso",
        common::EventType::FaultRaised, "2026-12-05T00:00:04Z", std::nullopt, std::nullopt,
        "espresso", 0, "sensor"};
    EXPECT_EQ(service.processEvent(fault), DeviceService::EventResult::Applied);
    EXPECT_EQ(server.store().findWarning("system-demo-module-espresso-FAULT")->status, "active");
    auto cleared_fault = fault;
    cleared_fault.event_id = "event-4";
    cleared_fault.event_type = common::EventType::FaultCleared;
    cleared_fault.timestamp = "2026-12-05T00:00:05Z";
    cleared_fault.fault.reset();
    EXPECT_EQ(service.processEvent(cleared_fault), DeviceService::EventResult::Applied);
    EXPECT_EQ(server.store().findWarning("system-demo-module-espresso-FAULT")->status, "resolved");

    const common::ModuleStatus low_status{"demo-dispenser", "demo-module-espresso",
        "2026-12-05T00:00:06Z", "espresso", 5.0, "idle", std::nullopt};
    EXPECT_EQ(service.processModuleStatus(low_status), DeviceService::StatusResult::Applied);
    EXPECT_EQ(server.store().findModule("demo-module-espresso")->weight_grams, 5.0);
    EXPECT_EQ(server.store().findWarning("system-demo-module-espresso-LOW_STOCK")->status, "active");
    EXPECT_EQ(service.processModuleStatus(low_status), DeviceService::StatusResult::Stale);
    auto replenished = low_status;
    replenished.timestamp = "2026-12-05T00:00:07Z";
    replenished.weight_grams = 110.0;
    EXPECT_EQ(service.processModuleStatus(replenished), DeviceService::StatusResult::Applied);
    EXPECT_EQ(server.store().findWarning("system-demo-module-espresso-LOW_STOCK")->status, "resolved");
}

TEST(ApiRoutes, DocumentsApiEndpointsAndCardSecurity) {
    RunningApiServer server;
    httplib::Client client("127.0.0.1", server.port());
    const auto response = client.Get("/openapi.json");
    ASSERT_TRUE(response);
    ASSERT_EQ(response->status, 200);
    const auto spec = nlohmann::json::parse(response->body);
    EXPECT_EQ(spec.at("tags"),
              nlohmann::json::array({
                  {{"name", "System"}, {"description", "Health and service readiness."}},
                  {{"name", "Users"}, {"description", "User records, authentication identity, and capsule budgets."}},
                  {{"name", "Devices"}, {"description", "Device records, warnings, and module configuration."}},
                  {{"name", "Realtime"}, {"description", "REST transport for device observations and immutable operation outcomes"}},
                  {{"name", "Machines"}, {"description", "Machine endpoints authenticated with a per-device key"}}
              }));
    const auto& paths = spec.at("paths");
    EXPECT_EQ(paths.at("/health").at("get").at("tags"), nlohmann::json::array({"System"}));
    for (const auto& operation : {
             std::pair{"/api/v1/users", "get"}, std::pair{"/api/v1/users", "post"},
             std::pair{"/api/v1/users/{userId}", "get"}, std::pair{"/api/v1/users/{userId}", "put"},
             std::pair{"/api/v1/users/{userId}", "delete"}, std::pair{"/api/v1/users/me/budget", "get"},
             std::pair{"/api/v1/users/{userId}/budget", "put"}}) {
        const auto& endpoint = paths.at(operation.first).at(operation.second);
        EXPECT_EQ(endpoint.at("tags"), nlohmann::json::array({"Users"}));
        EXPECT_EQ(endpoint.at("security").at(0).at("CardIdentifier"), nlohmann::json::array());
    }
    for (const auto& operation : {
             std::pair{"/api/v1/devices", "get"}, std::pair{"/api/v1/devices", "post"},
             std::pair{"/api/v1/devices/{deviceId}", "get"},
             std::pair{"/api/v1/devices/{deviceId}", "put"},
             std::pair{"/api/v1/devices/{deviceId}", "delete"},
             std::pair{"/api/v1/devices/{deviceId}/warnings", "get"},
             std::pair{"/api/v1/devices/{deviceId}/modules/{moduleId}/thresholds", "get"},
             std::pair{"/api/v1/devices/{deviceId}/modules/{moduleId}/thresholds", "put"}}) {
        const auto& endpoint = paths.at(operation.first).at(operation.second);
        EXPECT_EQ(endpoint.at("tags"), nlohmann::json::array({"Devices"}));
        EXPECT_EQ(endpoint.at("security").at(0).at("CardIdentifier"), nlohmann::json::array());
    }
    EXPECT_EQ(spec.at("components").at("securitySchemes").at("CardIdentifier").at("name"),
              "X-Card-Identifier");
    const auto& schemas = spec.at("components").at("schemas");
    EXPECT_EQ(schemas.at("CreateUserRequest").at("required"),
              (nlohmann::json::array({"name", "cardIdentifier"})));
    EXPECT_EQ(schemas.at("User").at("required").size(), 6U);
    EXPECT_TRUE(schemas.at("UpdateUserRequest").at("properties").contains("isActive"));
}

TEST(ApiRoutes, AdminCanCreateAndUpdateUserRolesAndActiveStatus) {
    RunningApiServer server;
    httplib::Client client("127.0.0.1", server.port());
    const httplib::Headers admin{{"X-Card-Identifier", "DEMO-ADMIN-CARD"}};
    const httplib::Headers user{{"X-Card-Identifier", "DEMO-USER-CARD"}};

    const auto created = client.Post("/api/v1/users", admin,
        R"({"name":"Second Admin","cardIdentifier":"SECOND-ADMIN","isAdmin":true})", "application/json");
    ASSERT_TRUE(created);
    ASSERT_EQ(created->status, 201);
    const auto body = nlohmann::json::parse(created->body);
    EXPECT_EQ(body.at("name"), "Second Admin");
    EXPECT_EQ(body.at("isAdmin"), true);
    EXPECT_EQ(body.at("isActive"), true);
    EXPECT_EQ(body.at("capsuleBudget"), 0);
    const auto second_admin = client.Get("/api/v1/users", httplib::Headers{{"X-Card-Identifier", "SECOND-ADMIN"}});
    ASSERT_TRUE(second_admin);
    EXPECT_EQ(second_admin->status, 200);

    const auto unauthorized = client.Put("/api/v1/users/demo-user", user,
        R"({"isAdmin":true})", "application/json");
    ASSERT_TRUE(unauthorized);
    EXPECT_EQ(unauthorized->status, 403);
    const auto promoted = client.Put("/api/v1/users/demo-user", admin,
        R"({"name":"Renamed User","isAdmin":true})", "application/json");
    ASSERT_TRUE(promoted);
    ASSERT_EQ(promoted->status, 200);
    const auto promoted_body = nlohmann::json::parse(promoted->body);
    EXPECT_EQ(promoted_body.at("name"), "Renamed User");
    EXPECT_EQ(promoted_body.at("isAdmin"), true);
    EXPECT_EQ(promoted_body.at("cardIdentifier"), "DEMO-USER-CARD");
    EXPECT_EQ(promoted_body.at("capsuleBudget"), 10);
    const auto allowed = client.Get("/api/v1/users", user);
    ASSERT_TRUE(allowed);
    EXPECT_EQ(allowed->status, 200);

    const auto deactivated = client.Put("/api/v1/users/demo-user", admin,
        R"({"isAdmin":false,"isActive":false})", "application/json");
    ASSERT_TRUE(deactivated);
    ASSERT_EQ(deactivated->status, 200);
    const auto deactivated_body = nlohmann::json::parse(deactivated->body);
    EXPECT_EQ(deactivated_body.at("isAdmin"), false);
    EXPECT_EQ(deactivated_body.at("isActive"), false);
    const auto denied = client.Get("/api/v1/users/me/budget", user);
    ASSERT_TRUE(denied);
    EXPECT_EQ(denied->status, 401);
    const auto reactivated = client.Put("/api/v1/users/demo-user", admin,
        R"({"isActive":true})", "application/json");
    ASSERT_TRUE(reactivated);
    EXPECT_EQ(reactivated->status, 200);
    const auto regular_user = client.Get("/api/v1/users", user);
    ASSERT_TRUE(regular_user);
    EXPECT_EQ(regular_user->status, 403);
}

TEST(ApiRoutes, AllowsDeactivatingTheLastAdmin) {
    RunningApiServer server;
    httplib::Client client("127.0.0.1", server.port());
    const httplib::Headers admin{{"X-Card-Identifier", "DEMO-ADMIN-CARD"}};
    const auto updated = client.Put("/api/v1/users/demo-admin", admin,
                                    R"({"isActive":false})", "application/json");
    ASSERT_TRUE(updated);
    ASSERT_EQ(updated->status, 200);
    EXPECT_EQ(nlohmann::json::parse(updated->body).at("isActive"), false);
    const auto denied = client.Get("/api/v1/users", admin);
    ASSERT_TRUE(denied);
    EXPECT_EQ(denied->status, 401);
}

TEST(ApiRoutes, UserOperationsRejectUnauthorizedInvalidAndConflictingRequests) {
    RunningApiServer server;
    httplib::Client client("127.0.0.1", server.port());
    const httplib::Headers admin{{"X-Card-Identifier", "DEMO-ADMIN-CARD"}};
    const httplib::Headers user{{"X-Card-Identifier", "DEMO-USER-CARD"}};

    const auto anonymous = client.Post("/api/v1/users", R"({"cardIdentifier":"C"})", "application/json");
    ASSERT_TRUE(anonymous);
    EXPECT_EQ(anonymous->status, 401);
    const auto denied_create = client.Post("/api/v1/users", user, R"({"cardIdentifier":"C"})", "application/json");
    const auto denied_get = client.Get("/api/v1/users/demo-user", user);
    const auto denied_update = client.Put("/api/v1/users/demo-user", user, R"({"cardIdentifier":"C"})", "application/json");
    const auto denied_delete = client.Delete("/api/v1/users/demo-user", user);
    const auto denied_budget = client.Put("/api/v1/users/demo-user/budget", user, R"({"capsuleBudget":3})", "application/json");
    ASSERT_TRUE(denied_create && denied_get && denied_update && denied_delete && denied_budget);
    for (const auto* result : {&denied_create, &denied_get, &denied_update, &denied_delete, &denied_budget}) {
        EXPECT_EQ((*result)->status, 403);
    }

    for (const auto* body : {"{", "{}", R"({"cardIdentifier":"C"})", R"({"name":"","cardIdentifier":"C"})",
                             R"({"name":"N","cardIdentifier":""})", R"({"name":"N","cardIdentifier":"C","isAdmin":null})",
                             R"({"name":"N","cardIdentifier":"C","isActive":false})",
                             R"({"name":"N","cardIdentifier":"a\u0000b"})", R"({"name":"N","cardIdentifier":"a\nb"})"}) {
        const auto result = client.Post("/api/v1/users", admin, body, "application/json");
        ASSERT_TRUE(result);
        EXPECT_EQ(result->status, 400);
    }
    const auto duplicate = client.Post("/api/v1/users", admin,
                                       R"({"name":"N","cardIdentifier":"DEMO-USER-CARD"})", "application/json");
    ASSERT_TRUE(duplicate);
    EXPECT_EQ(duplicate->status, 409);
    const auto duplicate_update = client.Put("/api/v1/users/demo-user", admin,
                                             R"({"cardIdentifier":"DEMO-ADMIN-CARD"})", "application/json");
    ASSERT_TRUE(duplicate_update);
    EXPECT_EQ(duplicate_update->status, 409);
    const auto conflict_changes = client.Put("/api/v1/users/demo-user", admin,
        R"({"name":"Changed","isAdmin":true,"cardIdentifier":"DEMO-ADMIN-CARD"})", "application/json");
    ASSERT_TRUE(conflict_changes);
    EXPECT_EQ(conflict_changes->status, 409);
    const auto unchanged = server.store().findUser("demo-user");
    ASSERT_TRUE(unchanged);
    EXPECT_EQ(unchanged->name, "Demo User");
    EXPECT_FALSE(unchanged->is_admin);
    for (const auto* body : {"{}", R"({"isAdmin":null})", R"({"isActive":1})", R"({"name":""})",
                             R"({"capsuleBudget":1})"}) {
        const auto result = client.Put("/api/v1/users/demo-user", admin, body, "application/json");
        ASSERT_TRUE(result);
        EXPECT_EQ(result->status, 400);
    }
    const auto bad_budget = client.Put("/api/v1/users/demo-user/budget", admin,
                                       R"({"capsuleBudget":-1})", "application/json");
    ASSERT_TRUE(bad_budget);
    EXPECT_EQ(bad_budget->status, 400);
    const auto missing_budget = client.Put("/api/v1/users/missing/budget", admin,
                                           R"({"capsuleBudget":1})", "application/json");
    ASSERT_TRUE(missing_budget);
    EXPECT_EQ(missing_budget->status, 404);
    const auto missing_update = client.Put("/api/v1/users/missing", admin,
                                           R"({"cardIdentifier":"C"})", "application/json");
    ASSERT_TRUE(missing_update);
    EXPECT_EQ(missing_update->status, 404);
    const auto missing_delete = client.Delete("/api/v1/users/missing", admin);
    ASSERT_TRUE(missing_delete);
    EXPECT_EQ(missing_delete->status, 404);
}

TEST(ApiRoutes, ConcurrentCardAndBudgetUpdatesPreserveBothFields) {
    RunningApiServer server;
    bool card_ok = true;
    bool budget_ok = true;
    const httplib::Headers admin{{"X-Card-Identifier", "DEMO-ADMIN-CARD"}};
    std::thread cards([&] {
        httplib::Client client("127.0.0.1", server.port());
        for (int i = 1; i <= 20; ++i) {
            const auto body = nlohmann::json{{"cardIdentifier", "CARD-" + std::to_string(i)},
                                             {"name", "User-" + std::to_string(i)},
                                             {"isActive", true}}.dump();
            const auto result = client.Put("/api/v1/users/demo-user", admin, body, "application/json");
            if (!result || result->status != 200) card_ok = false;
        }
    });
    std::thread budgets([&] {
        httplib::Client client("127.0.0.1", server.port());
        for (int i = 1; i <= 20; ++i) {
            const auto body = nlohmann::json{{"capsuleBudget", i}}.dump();
            const auto result = client.Put("/api/v1/users/demo-user/budget", admin, body, "application/json");
            if (!result || result->status != 200) budget_ok = false;
        }
    });
    cards.join();
    budgets.join();
    EXPECT_TRUE(card_ok);
    EXPECT_TRUE(budget_ok);
    const auto user = server.store().findUser("demo-user");
    ASSERT_TRUE(user);
    EXPECT_EQ(user->nfc_key, "CARD-20");
    EXPECT_EQ(user->name, "User-20");
    EXPECT_TRUE(user->is_active);
    EXPECT_EQ(user->capsule_budget, 20);
}

TEST(ApiRoutes, AllowsBudgetUpdatesAndPreservesUsersReferencedByDispenseEvents) {
    RunningApiServer server;
    DeviceService service(server.store());
    ASSERT_EQ(service.processEvent({"event-1", "demo-dispenser", "demo-module-espresso",
                  common::EventType::DispenseSucceeded, "2026-12-05T00:00:02Z",
                  "DEMO-USER-CARD", std::nullopt, "espresso", 1, std::nullopt}),
              DeviceService::EventResult::Applied);
    httplib::Client client("127.0.0.1", server.port());
    const httplib::Headers admin{{"X-Card-Identifier", "DEMO-ADMIN-CARD"}};
    const auto budget = client.Put("/api/v1/users/demo-user/budget", admin,
                                   R"({"capsuleBudget":0})", "application/json");
    ASSERT_TRUE(budget);
    EXPECT_EQ(budget->status, 200);
    EXPECT_EQ(server.store().findUser("demo-user")->capsule_budget, 0);
    try {
        server.store().deleteUser("demo-user");
        FAIL() << "Expected a foreign-key constraint";
    } catch (const PersistenceError& error) {
        EXPECT_EQ(error.code(), SQLITE_CONSTRAINT_FOREIGNKEY) << error.what();
    }
    const auto deleted = client.Delete("/api/v1/users/demo-user", admin);
    ASSERT_TRUE(deleted);
    EXPECT_EQ(deleted->status, 409);
    EXPECT_EQ(nlohmann::json::parse(deleted->body).at("error"), "user_has_references");
    EXPECT_TRUE(server.store().findUser("demo-user"));
}

TEST(ApiRoutes, RechecksPermissionsAndClearsIdentityWhenAuthorizationFails) {
    ReadingStore store(":memory:");
    store.bootstrap();
    auth::Authorizer authorizer(store);
    httplib::Request request;
    request.set_header("X-Card-Identifier", "DEMO-ADMIN-CARD");
    httplib::Response response;
    ASSERT_TRUE(authorizer.authorize(request, response, auth::Permission::Admin));
    EXPECT_EQ(auth::current_user(response).user_id, "demo-admin");

    auto user = *store.findUser("demo-admin");
    user.is_admin = false;
    ASSERT_TRUE(store.updateUser(user));
    EXPECT_FALSE(authorizer.authorize(request, response, auth::Permission::Admin));
    EXPECT_EQ(response.status, 403);
    EXPECT_THROW(auth::current_user(response), std::logic_error);

    user.is_active = false;
    ASSERT_TRUE(store.updateUser(user));
    EXPECT_FALSE(authorizer.authorize(request, response, auth::Permission::User));
    EXPECT_EQ(response.status, 401);
}
