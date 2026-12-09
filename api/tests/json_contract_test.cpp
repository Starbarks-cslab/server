#include "common/json.h"

#include <gtest/gtest.h>

#include <limits>

namespace {

using Json = nlohmann::json;

template <typename T>
void expectRoundTrip(const T& value) {
    EXPECT_EQ(Json(value).get<T>(), value);
}

TEST(JsonContracts, MatchesRestRequestAndResponseShapes) {
    using namespace common::api;
    EXPECT_EQ(Json(LoginRequest{"card"}), Json::parse(R"({"cardCredential":"card"})"));
    EXPECT_EQ(Json(LoginResponse{"token", "u1"}), Json::parse(R"({"accessToken":"token","userId":"u1"})"));
    EXPECT_EQ(Json(UserCardRequest{"card"}), Json::parse(R"({"cardIdentifier":"card"})"));
    EXPECT_EQ(Json(UserResponse{"u1", "User", "card", 10, false, true}),
              Json::parse(R"({"userId":"u1","name":"User","cardIdentifier":"card","capsuleBudget":10,"isAdmin":false,"isActive":true})"));
    EXPECT_EQ(Json(SetBudgetRequest{20}), Json::parse(R"({"capsuleBudget":20})"));
    EXPECT_EQ(Json(BudgetResponse{12}), Json::parse(R"({"remainingCapsules":12})"));
    EXPECT_EQ(Json(UserBudgetResponse{"u1", 12}), Json::parse(R"({"userId":"u1","remainingCapsules":12})"));
    EXPECT_EQ(Json(DeviceRequest{"d1", "Coffee", "test-device-key-32-chars-0123456789"}),
              Json::parse(R"({"deviceId":"d1","name":"Coffee","deviceKey":"test-device-key-32-chars-0123456789"})"));
    EXPECT_EQ(Json(DeviceResponse{"d1", "Coffee"}),
              Json::parse(R"({"deviceId":"d1","name":"Coffee"})"));
    EXPECT_EQ(Json(UpdateDeviceRequest{"Coffee"}), Json::parse(R"({"name":"Coffee"})"));
    EXPECT_EQ(Json(UpdateDeviceRequest{"Coffee", "test-device-key-32-chars-0123456789"}),
              Json::parse(R"({"name":"Coffee","deviceKey":"test-device-key-32-chars-0123456789"})"));
    EXPECT_EQ(Json(ModuleThresholds{5, 1, 60}),
              Json::parse(R"({"lowStockThreshold":5,"sensorTolerance":1,"verificationIntervalSeconds":60})"));
    EXPECT_EQ(Json(WarningResponse{"LOW_STOCK", "ACTIVE", "Low"}),
              Json::parse(R"({"type":"LOW_STOCK","status":"ACTIVE","message":"Low"})"));
    EXPECT_EQ(Json(ErrorResponse{"not_found"}), Json::parse(R"({"error":"not_found"})"));
    const ItemsResponse<UserResponse> users{{{"u1", "User", "card", 10, false, true}}};
    EXPECT_EQ(Json(users), Json::parse(R"({"items":[{"userId":"u1","name":"User","cardIdentifier":"card","capsuleBudget":10,"isAdmin":false,"isActive":true}]})"));
    expectRoundTrip(users);
}

TEST(JsonContracts, RejectsInvalidOrPrivilegedRestInput) {
    using namespace common::api;
    for (const auto& input : {R"({})", R"({"cardCredential":null})", R"({"cardCredential":42})",
                              R"({"cardCredential":""})", R"({"cardCredential":"card","isAdmin":true})"}) {
        EXPECT_THROW(Json::parse(input).get<LoginRequest>(), std::exception);
    }
    for (const auto& input : {R"({"capsuleBudget":-1})", R"({"capsuleBudget":1.5})",
                              R"({"capsuleBudget":"20"})", R"({"capsuleBudget":true})",
                              R"({"capsuleBudget":18446744073709551615})"}) {
        EXPECT_THROW(Json::parse(input).get<SetBudgetRequest>(), std::exception);
    }
    EXPECT_THROW(Json::parse(R"({"cardIdentifier":"card","isAdmin":true})").get<UserCardRequest>(), std::exception);
    EXPECT_THROW(Json::parse(R"({"userId":"u1","name":"User","cardIdentifier":"card","capsuleBudget":10,"isAdmin":false})").get<UserResponse>(), std::exception);
    EXPECT_THROW(Json::parse(R"({"items":{}})").get<ItemsResponse<UserResponse>>(), std::exception);
    EXPECT_THROW(Json::parse(R"({"items":[{}]})").get<ItemsResponse<UserResponse>>(), std::exception);
}

TEST(JsonContracts, RoundTripsSharedRecordsAndMatchesUserRestView) {
    const common::User user{"u1", "User", "card", 10, false};
    expectRoundTrip(user);
    expectRoundTrip(common::Device{"d1", "Coffee", "primary", "none", "2026-12-05T00:00:00Z"});
    expectRoundTrip(common::Flavor{"espresso", "Espresso"});
    expectRoundTrip(common::Module{"m1", "espresso", 5, 10.0, 0.5, 60, 2, 100.0,
                                  "2026-12-05T00:00:00Z", "confirmed", "idle", "none",
                                  "2026-12-05T00:00:00Z"});
    expectRoundTrip(common::Warning{"w1", "d1", std::nullopt, "FAULT", "active", "Fault",
                                   "2026-12-05T00:00:00Z", "2026-12-05T00:00:00Z"});
    expectRoundTrip(common::AdminAction{"a1", "u1", "refill", "device", "d1", "2026-12-05T00:00:00Z"});
    const Json view = common::api::UserResponse{user.id, user.name, user.nfc_key,
                                                user.capsule_budget, user.is_admin, user.is_active};
    EXPECT_EQ(view, Json(user));
}

TEST(JsonContracts, UsesProtocolEventFieldsAndValidatesOutcomes) {
    const Json input = Json::parse(
        R"({"eventId":"e1","dispenserId":"d1","moduleId":"m1","timestamp":"2026-12-05T00:00:00Z",)"
        R"("kind":"dispenseSucceeded","cardIdentifier":"card-1","flavorId":"espresso","quantity":1})");
    const auto event = input.get<common::DeviceEvent>();
    EXPECT_EQ(event.event_type, common::EventType::DispenseSucceeded);
    EXPECT_EQ(Json(event), input);
    auto invalid = input;
    invalid.erase("cardIdentifier");
    EXPECT_THROW(invalid.get<common::DeviceEvent>(), std::exception);
    invalid = input;
    invalid["userId"] = "u1";
    EXPECT_THROW(invalid.get<common::DeviceEvent>(), std::exception);
    invalid = input;
    invalid["quantity"] = 2;
    EXPECT_THROW(invalid.get<common::DeviceEvent>(), std::exception);
    invalid = input;
    invalid["kind"] = "unknown";
    EXPECT_THROW(invalid.get<common::DeviceEvent>(), std::exception);
    for (const auto kind : {common::EventType::DispenseSucceeded, common::EventType::DispenseFailed,
                            common::EventType::RefillConfirmed, common::EventType::FaultRaised,
                            common::EventType::FaultCleared}) {
        expectRoundTrip(kind);
    }
    expectRoundTrip(common::DeviceEvent{"refill", "d1", "m1", common::EventType::RefillConfirmed,
                                       "2026-12-05T00:00:00Z", std::nullopt, std::nullopt,
                                       "espresso", 3, std::nullopt});
    expectRoundTrip(common::ModuleStatus{"d1", "m1", "2026-12-05T00:00:00Z",
                                         "espresso", 10.5, "idle", std::nullopt});
    const Json status = Json::parse(
        R"({"dispenserId":"d1","moduleId":"m1","timestamp":"2026-12-05T00:00:00Z",)"
        R"("flavorId":"espresso","weightGrams":10.5,"state":"idle"})");
    const auto parsed_status = status.get<common::ModuleStatus>();
    EXPECT_EQ(parsed_status.weight_grams, 10.5);
    const Json serialized_status = parsed_status;
    EXPECT_EQ(serialized_status, status);
    EXPECT_FALSE(serialized_status.contains("stock"));
    invalid = status;
    invalid["state"] = "fault";
    EXPECT_THROW(invalid.get<common::ModuleStatus>(), std::exception);
}

TEST(JsonContracts, RejectsInvalidWeightsAndThresholdsWithoutMutatingOutput) {
    using common::api::ModuleThresholds;
    ModuleThresholds target{5, 1, 60};
    const auto original = target;
    EXPECT_THROW(Json::parse(R"({"lowStockThreshold":5,"sensorTolerance":-1,"verificationIntervalSeconds":60})")
                     .get_to(target), std::exception);
    EXPECT_EQ(target, original);
    EXPECT_THROW(Json(ModuleThresholds{5, std::numeric_limits<double>::infinity(), 60}), std::exception);
    const common::Module unknown{"m1", "espresso", 5, 10.0, 0.5, 60, 2};
    expectRoundTrip(unknown);
    Json invalid = unknown;
    invalid["stockState"] = "confirmed";
    EXPECT_THROW(invalid.get<common::Module>(), std::exception);
    invalid = unknown;
    invalid["weightGrams"] = 10;
    EXPECT_THROW(invalid.get<common::Module>(), std::exception);
    invalid = unknown;
    invalid["unitWeight"] = 0;
    EXPECT_THROW(invalid.get<common::Module>(), std::exception);
}

TEST(JsonContracts, SharesRealtimeStatusAndSnapshotWireFormats) {
    for (const auto& result : {"applied", "stale", "duplicate"}) {
        const common::api::RealtimeResult response{result};
        EXPECT_EQ(Json(response), (Json{{"result", result}}));
        expectRoundTrip(response);
    }
    const Json status = Json::parse(
        R"({"dispenserId":"d1","timestamp":"2026-12-06T10:00:00Z","connection":"primary","fault":"none"})");
    const auto parsed = status.get<common::MainStatus>();
    EXPECT_EQ(Json(parsed), status);
    expectRoundTrip(parsed);
    const common::api::RealtimeSnapshot snapshot{
        common::Device{"d1", "Coffee"},
        {common::Module{"m1", "espresso", 5, 10.0, 0.5, 60, 2}}
    };
    const Json wire = snapshot;
    EXPECT_EQ(wire, (Json{{"device", snapshot.device}, {"modules", snapshot.modules}}));
    expectRoundTrip(snapshot);
}

TEST(JsonContracts, RejectsInvalidRealtimeContractsWithoutMutatingOutput) {
    EXPECT_THROW(Json::parse(R"({"result":"success"})").get<common::api::RealtimeResult>(), std::exception);
    common::MainStatus target{"d1", "2026-12-06T10:00:00Z", "primary", "none"};
    const auto original = target;
    const Json valid = target;
    for (const auto& field : {"dispenserId", "timestamp", "connection", "fault"}) {
        auto missing = valid;
        missing.erase(field);
        EXPECT_THROW(missing.get_to(target), std::exception);
        EXPECT_EQ(target, original);
    }
    auto invalid = valid;
    invalid["connection"] = "unknown";
    EXPECT_THROW(invalid.get_to(target), std::exception);
    EXPECT_EQ(target, original);
    invalid = valid;
    invalid["fault"] = "";
    EXPECT_THROW(invalid.get<common::MainStatus>(), std::exception);
    invalid = valid;
    invalid["stock"] = 10;
    EXPECT_THROW(invalid.get<common::MainStatus>(), std::exception);
    common::api::RealtimeSnapshot snapshot{common::Device{"d1", "Coffee"}, {}};
    const auto original_snapshot = snapshot;
    invalid = snapshot;
    invalid["modules"] = Json::object();
    EXPECT_THROW(invalid.get_to(snapshot), std::exception);
    EXPECT_EQ(snapshot, original_snapshot);
    invalid = snapshot;
    invalid["modules"] = Json::array({Json::object()});
    EXPECT_THROW(invalid.get_to(snapshot), std::exception);
    EXPECT_EQ(snapshot, original_snapshot);
}

} // namespace
