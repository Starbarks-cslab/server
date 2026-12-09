#include "reading_store.h"

#include <gtest/gtest.h>
#include <sqlite3.h>

#include <cstdlib>
#include <filesystem>
#include <type_traits>

namespace {

using common::DeviceEvent;
using common::EventType;
using EventResult = ReadingStore::EventResult;
constexpr char kTestDeviceKey[] = "demo-device-key-32-chars-0123456789";

class ReadingStoreTest : public testing::Test {
protected:
    std::filesystem::path directory;
    std::string path;

    void SetUp() override {
        char pattern[] = "/tmp/dispenser-persistency-XXXXXX";
        const auto* created = mkdtemp(pattern);
        ASSERT_NE(created, nullptr);
        directory = created;
        path = (directory / "store.sqlite3").string();
    }

    void TearDown() override {
        if (!directory.empty()) {
            std::error_code error;
            std::filesystem::remove_all(directory, error);
        }
    }

    void populate(ReadingStore& store) {
        store.createUser({"u1", "User", "card1", 2, false});
        store.createUser({"admin", "Admin", "card-admin", 0, true});
        store.createDevice({"d1", "Dispenser"});
        store.createFlavor({"f1", "Espresso"});
        store.createModule({"m1", "f1", 2, 10.0, 0.5, 60, 2,
                            100.0, "2026-12-05T00:00:00Z", "confirmed", "idle"});
        store.attachModule("d1", "m1");
    }

    DeviceEvent success(const std::string& event_id = "e1") {
        return {event_id, "d1", "m1", EventType::DispenseSucceeded,
                "2026-12-05T00:00:02Z", std::nullopt, "u1", "f1", 1, std::nullopt};
    }
};

TEST(ReadingStoreHealth, AcceptsAnEmptyInitializedDatabase) {
    ReadingStore store(":memory:");
    EXPECT_NO_THROW(store.checkHealth());
}

TEST_F(ReadingStoreTest, PersistsAndRetrievesDomainRecords) {
    {
        ReadingStore store(path);
        populate(store);
        const common::User user{"u'2", "Name", "card'2", 5, false};
        store.createUser(user);
        EXPECT_EQ(store.findUserByCard("card'2"), user);
        EXPECT_EQ(store.listUsers().size(), 3U);
        EXPECT_EQ(store.listDevices().size(), 1U);
        EXPECT_EQ(store.listFlavors().size(), 1U);
        EXPECT_EQ(store.listModules("d1").size(), 1U);
        EXPECT_FALSE(store.findUser("missing"));
        EXPECT_FALSE(store.deleteDevice("missing"));
        auto updated = user;
        updated.name = "Updated";
        ASSERT_TRUE(store.updateUser(updated));
        EXPECT_EQ(store.findUser(user.id), updated);
    }
    ReadingStore reopened(path);
    EXPECT_EQ(reopened.findUser("u'2")->name, "Updated");
    EXPECT_EQ(reopened.findModule("m1")->weight_grams, 100.0);
    EXPECT_EQ(reopened.listModules("d1").size(), 1U);
    EXPECT_THROW(reopened.deleteFlavor("f1"), PersistenceError);
}

TEST_F(ReadingStoreTest, BootstrapResetsExistingDataAndSeedsUnknownStock) {
    ReadingStore store(path);
    populate(store);
    ASSERT_EQ(store.recordEvent(success()), EventResult::Applied);
    store.saveWarning({"w1", "d1", "m1", "FAULT", "active", "Fault",
                       "2026-12-05T00:00:00Z", "2026-12-05T00:00:00Z"});
    store.recordAdminAction({"a1", "admin", "change", "device", "d1", "2026-12-05T00:00:00Z"});

    store.bootstrap();
    ASSERT_EQ(store.listUsers().size(), 2U);
    EXPECT_TRUE(store.findUserByCard("DEMO-ADMIN-CARD")->is_admin);
    EXPECT_FALSE(store.findUserByCard("DEMO-USER-CARD")->is_admin);
    EXPECT_FALSE(store.findUser("u1"));
    EXPECT_FALSE(store.findEvent("e1"));
    EXPECT_TRUE(store.listWarnings("d1").empty());
    EXPECT_TRUE(store.listWarningTransitions("d1").empty());
    EXPECT_TRUE(store.listAdminActions().empty());
    EXPECT_EQ(store.listDevices().size(), 1U);
    EXPECT_TRUE(store.verifyDeviceKey("demo-dispenser", kTestDeviceKey));
    EXPECT_FALSE(store.verifyDeviceKey("demo-dispenser", "incorrect-device-key-0123456789"));
    EXPECT_EQ(store.listFlavors().size(), 2U);
    const auto modules = store.listModules("demo-dispenser");
    ASSERT_EQ(modules.size(), 2U);
    for (const auto& module : modules) {
        EXPECT_EQ(module.stock_state, "unknown");
        EXPECT_FALSE(module.weight_grams);
    }

    store.createUser({"temporary", "Temporary", "TEMP-CARD", 1, false});
    store.bootstrap();
    EXPECT_FALSE(store.findUser("temporary"));
    EXPECT_EQ(store.listUsers().size(), 2U);
    EXPECT_TRUE(std::filesystem::exists(path));
}

TEST_F(ReadingStoreTest, RecordsOnlyWarningStateTransitionsAndPersistsThem) {
    {
        ReadingStore store(path);
        populate(store);
        common::Warning warning{"w1", "d1", "m1", "FAULT", "active", "Fault",
                                "2026-12-05T00:00:00Z", "2026-12-05T00:00:00Z"};
        store.saveWarning(warning);
        warning.message = "Updated fault";
        warning.updated_at = "2026-12-05T00:00:01Z";
        store.saveWarning(warning);
        warning.status = "resolved";
        warning.updated_at = "2026-12-05T00:00:02Z";
        store.saveWarning(warning);
        warning.status = "active";
        warning.updated_at = "2026-12-05T00:00:03Z";
        store.saveWarning(warning);
        auto invalid = warning;
        invalid.device_id = "other";
        EXPECT_THROW(store.saveWarning(invalid), std::invalid_argument);
    }
    ReadingStore reopened(path);
    const auto history = reopened.listWarningTransitions("d1");
    ASSERT_EQ(history.size(), 3U);
    EXPECT_EQ(history[0].status, "active");
    EXPECT_EQ(history[0].message, "Fault");
    EXPECT_EQ(history[1].status, "resolved");
    EXPECT_EQ(history[1].message, "Updated fault");
    EXPECT_EQ(history[2].status, "active");
    EXPECT_EQ(history[2].timestamp, "2026-12-05T00:00:03Z");
    EXPECT_TRUE(reopened.listWarningTransitions("other").empty());
}

TEST_F(ReadingStoreTest, AddsHistoryToExistingDatabasesWithoutInventingPastTransitions) {
    {
        ReadingStore store(path);
        populate(store);
        store.saveWarning({"w1", "d1", "m1", "FAULT", "active", "Fault",
                           "2026-12-05T00:00:00Z", "2026-12-05T00:00:00Z"});
    }
    sqlite3* db = nullptr;
    ASSERT_EQ(sqlite3_open(path.c_str(), &db), SQLITE_OK);
    ASSERT_EQ(sqlite3_exec(db, "DROP TRIGGER warning_transition_insert; DROP TRIGGER warning_transition_update;"
                              "DROP TABLE warning_transitions;", nullptr, nullptr, nullptr), SQLITE_OK);
    ASSERT_EQ(sqlite3_close(db), SQLITE_OK);

    ReadingStore upgraded(path);
    ASSERT_TRUE(upgraded.findWarning("w1"));
    EXPECT_TRUE(upgraded.listWarningTransitions("d1").empty());
    auto warning = *upgraded.findWarning("w1");
    warning.status = "resolved";
    warning.updated_at = "2026-12-05T00:01:00Z";
    upgraded.saveWarning(warning);
    const auto history = upgraded.listWarningTransitions("d1");
    ASSERT_EQ(history.size(), 1U);
    EXPECT_EQ(history[0].status, "resolved");
}

TEST_F(ReadingStoreTest, BootstrapRollsBackWhenSeedingFails) {
    ReadingStore store(path);
    populate(store);
    sqlite3* database = nullptr;
    ASSERT_EQ(sqlite3_open(path.c_str(), &database), SQLITE_OK);
    ASSERT_EQ(sqlite3_exec(database,
        "CREATE TRIGGER fail_demo BEFORE INSERT ON users "
        "WHEN NEW.id = 'demo-admin' BEGIN SELECT RAISE(ABORT, 'seed failed'); END;",
        nullptr, nullptr, nullptr), SQLITE_OK);

    EXPECT_THROW(store.bootstrap(), PersistenceError);
    EXPECT_TRUE(store.findUser("u1"));
    EXPECT_TRUE(store.findDevice("d1"));
    EXPECT_EQ(store.listModules("d1").size(), 1U);
    EXPECT_FALSE(store.findUser("demo-admin"));
    ASSERT_EQ(sqlite3_close(database), SQLITE_OK);
}

TEST_F(ReadingStoreTest, AppliesAnOutcomeOnceAndKeepsPeriodicWeightAuthoritative) {
    ReadingStore store(path);
    populate(store);
    ASSERT_EQ(store.recordEvent(success()), EventResult::Applied);
    EXPECT_EQ(store.recordEvent(success()), EventResult::Duplicate);
    EXPECT_EQ(store.findUser("u1")->capsule_budget, 1);
    EXPECT_EQ(store.findModule("m1")->stock_state, "uncertain");
    EXPECT_EQ(store.findModule("m1")->weight_grams, 100.0);
    EXPECT_EQ(store.findEvent("e1"), success());

    const common::ModuleStatus status{"d1", "m1", "2026-12-05T00:00:03Z",
                                      "f1", 20.0, "idle", std::nullopt};
    EXPECT_EQ(store.recordModuleStatus(status), ReadingStore::StatusResult::Applied);
    EXPECT_EQ(store.findModule("m1")->weight_grams, 20.0);
    ASSERT_TRUE(store.findWarning("system-m1-LOW_STOCK"));
    EXPECT_EQ(store.findWarning("system-m1-LOW_STOCK")->status, "active");
    EXPECT_EQ(store.recordModuleStatus(status), ReadingStore::StatusResult::Stale);
    auto safe_status = status;
    safe_status.timestamp = "2026-12-05T00:00:04Z";
    safe_status.weight_grams = 35.0;
    EXPECT_EQ(store.recordModuleStatus(safe_status), ReadingStore::StatusResult::Applied);
    EXPECT_EQ(store.findWarning("system-m1-LOW_STOCK")->status, "resolved");
    auto delayed = success("e2");
    delayed.timestamp = "2026-12-05T00:00:02.500Z";
    EXPECT_EQ(store.recordEvent(delayed), EventResult::Applied);
    EXPECT_EQ(store.findModule("m1")->stock_state, "confirmed");
    EXPECT_EQ(store.findModule("m1")->weight_grams, 35.0);
    auto current = success("e3");
    current.timestamp = "2026-12-05T00:00:04Z";
    EXPECT_EQ(store.recordEvent(current), EventResult::Applied);
    EXPECT_EQ(store.findUser("u1")->capsule_budget, 0);
    EXPECT_EQ(store.findModule("m1")->stock_state, "uncertain");
    EXPECT_EQ(store.listEvents("d1").size(), 3U);
}

TEST_F(ReadingStoreTest, AllowsFlavorChangeWithNonzeroStockAndMarksItUncertain) {
    ReadingStore store(path);
    populate(store);
    store.createFlavor({"f2", "Other"});
    auto module = *store.findModule("m1");
    module.capsule_id = "f2";

    ASSERT_TRUE(store.updateModule(module));
    const auto updated = store.findModule("m1");
    ASSERT_TRUE(updated);
    EXPECT_EQ(updated->capsule_id, "f2");
    EXPECT_EQ(updated->stock_state, "uncertain");
    EXPECT_EQ(updated->weight_grams, 100.0);
}

TEST_F(ReadingStoreTest, DeviceKeysCanBeRegisteredRotatedAndVerified) {
    ReadingStore store(path);
    const std::string first_key = "first-test-device-key-32-chars-0123456789";
    const std::string next_key = "next-test-device-key-32-chars-0123456789";
    store.createDevice({"d1", "Dispenser"}, first_key);
    EXPECT_TRUE(store.verifyDeviceKey("d1", first_key));
    EXPECT_FALSE(store.verifyDeviceKey("d1", "wrong-test-device-key-32-chars-0123456789"));

    ASSERT_TRUE(store.updateDeviceName("d1", "Renamed", next_key));
    EXPECT_FALSE(store.verifyDeviceKey("d1", first_key));
    EXPECT_TRUE(store.verifyDeviceKey("d1", next_key));
    EXPECT_FALSE(store.verifyDeviceKey("missing", next_key));
}

TEST_F(ReadingStoreTest, RejectsStaleWeightAndPreventsFlavorDeactivationWithStock) {
    ReadingStore store(path);
    populate(store);
    auto module = *store.findModule("m1");
    auto flavor = *store.findFlavor("f1");
    flavor.is_active = false;
    EXPECT_THROW(store.updateFlavor(flavor), std::invalid_argument);
    module.weight_observed_at = "2026-12-04T23:59:59Z";
    EXPECT_THROW(store.updateModule(module), std::invalid_argument);
    module.weight_observed_at = "2026-12-05T01:00:00+01:00";
    module.weight_grams = 90.0;
    EXPECT_THROW(store.updateModule(module), std::invalid_argument);
    EXPECT_EQ(store.findModule("m1")->weight_grams, 100.0);
    module.weight_grams = 0.0;
    module.weight_observed_at = "2026-12-05T00:01:00Z";
    ASSERT_TRUE(store.updateModule(module));
    EXPECT_TRUE(store.updateFlavor(flavor));
    EXPECT_FALSE(store.findFlavor("f1")->is_active);
}

TEST_F(ReadingStoreTest, RejectsEventsForTheWrongFlavor) {
    ReadingStore store(path);
    populate(store);
    store.createFlavor({"f2", "Other"});
    DeviceEvent refill{"e1", "d1", "m1", EventType::RefillConfirmed,
                       "2026-12-05T00:01:00Z", std::nullopt, std::nullopt, "f2", 3, std::nullopt};
    EXPECT_THROW(store.recordEvent(refill), std::invalid_argument);
    EXPECT_FALSE(store.findEvent("e1"));
    EXPECT_EQ(store.findModule("m1")->stock_state, "confirmed");
}

TEST_F(ReadingStoreTest, FaultEventsManageWarningsUntilFreshStatus) {
    ReadingStore store(path);
    populate(store);
    DeviceEvent fault{"e1", "d1", "m1", EventType::FaultRaised,
                      "2026-12-05T00:01:00Z", std::nullopt, std::nullopt, "f1", 0, "sensor"};
    ASSERT_EQ(store.recordEvent(fault), EventResult::Applied);
    EXPECT_EQ(store.findModule("m1")->state, "fault");
    EXPECT_EQ(store.findModule("m1")->fault, "sensor");
    fault.event_id = "e2";
    fault.event_type = EventType::FaultCleared;
    fault.timestamp = "2026-12-05T00:02:00Z";
    fault.fault.reset();
    ASSERT_EQ(store.recordEvent(fault), EventResult::Applied);
    EXPECT_EQ(store.findModule("m1")->state, "unknown");
    EXPECT_EQ(store.findModule("m1")->stock_state, "uncertain");
    auto module = *store.findModule("m1");
    module.state = "idle";
    module.stock_state = "confirmed";
    EXPECT_THROW(store.updateModule(module), std::invalid_argument);
    module.weight_observed_at = "2026-12-05T00:03:00Z";
    ASSERT_TRUE(store.updateModule(module));
}

TEST_F(ReadingStoreTest, RollsBackInvalidOutcomesAndDoesNotChargeFailure) {
    ReadingStore store(path);
    populate(store);
    auto invalid = success();
    invalid.quantity = 2;
    EXPECT_THROW(store.recordEvent(invalid), PersistenceError);
    EXPECT_EQ(store.findUser("u1")->capsule_budget, 2);
    EXPECT_FALSE(store.findEvent("e1"));

    auto failure = success();
    failure.event_type = EventType::DispenseFailed;
    failure.quantity = 0;
    failure.fault = "jam";
    ASSERT_EQ(store.recordEvent(failure), EventResult::Applied);
    EXPECT_EQ(store.findUser("u1")->capsule_budget, 2);
    EXPECT_EQ(store.findDevice("d1")->service_state, "enabled");
    EXPECT_EQ(store.findModule("m1")->stock_state, "uncertain");
}

TEST_F(ReadingStoreTest, SuccessfulDispenseRecordsEvenWhenBudgetIsAlreadyZero) {
    ReadingStore store(path);
    populate(store);
    auto user = *store.findUser("u1");
    user.capsule_budget = 0;
    ASSERT_TRUE(store.updateUser(user));
    ASSERT_EQ(store.recordEvent(success()), EventResult::Applied);
    EXPECT_EQ(store.findUser("u1")->capsule_budget, 0);
    EXPECT_TRUE(store.findEvent("e1"));
}

TEST_F(ReadingStoreTest, SavesWarningsRefillsAndAdministrativeActions) {
    ReadingStore store(path);
    populate(store);
    common::Warning warning{"w1", "d1", "m1", "LOW_STOCK", "active", "Low",
                            "2026-12-05T00:00:00Z", "2026-12-05T00:00:00Z"};
    store.saveWarning(warning);
    warning.status = "resolved";
    warning.updated_at = "2026-12-05T00:01:00Z";
    store.saveWarning(warning);
    EXPECT_EQ(store.findWarning("w1"), warning);
    EXPECT_EQ(store.listWarnings("d1").size(), 1U);
    auto conflicting = warning;
    conflicting.type = "FAULT";
    EXPECT_THROW(store.saveWarning(conflicting), std::invalid_argument);
    EXPECT_EQ(store.findWarning("w1"), warning);
    const common::AdminAction action{"a1", "admin", "refill", "device", "d1",
                                     "2026-12-05T00:01:00Z"};
    store.recordAdminAction(action);
    EXPECT_EQ(store.listAdminActions(), std::vector<common::AdminAction>{action});
    const DeviceEvent refill{"e1", "d1", "m1", EventType::RefillConfirmed,
                             "2026-12-05T00:01:00Z", std::nullopt, std::nullopt, "f1", 3, std::nullopt};
    EXPECT_EQ(store.recordEvent(refill), EventResult::Applied);
    EXPECT_EQ(store.findModule("m1")->stock_state, "uncertain");
    EXPECT_EQ(store.findModule("m1")->weight_grams, 100.0);
}

TEST_F(ReadingStoreTest, InitializesSchemaWithoutVersionMetadata) {
    EXPECT_THROW(ReadingStore(""), std::invalid_argument);
    EXPECT_THROW(ReadingStore(std::string("database\0hidden", 15)), std::invalid_argument);
    sqlite3* database = nullptr;
    ASSERT_EQ(sqlite3_open(path.c_str(), &database), SQLITE_OK);
    ASSERT_EQ(sqlite3_exec(database, "CREATE TABLE unrelated(id INTEGER)", nullptr, nullptr, nullptr), SQLITE_OK);
    ASSERT_EQ(sqlite3_close(database), SQLITE_OK);
    ReadingStore store(path);
    EXPECT_NO_THROW(store.checkHealth());
    ASSERT_EQ(sqlite3_open(path.c_str(), &database), SQLITE_OK);
    sqlite3_stmt* statement = nullptr;
    ASSERT_EQ(sqlite3_prepare_v2(database, "PRAGMA user_version", -1, &statement, nullptr), SQLITE_OK);
    ASSERT_EQ(sqlite3_step(statement), SQLITE_ROW);
    EXPECT_EQ(sqlite3_column_int(statement, 0), 0);
    EXPECT_EQ(sqlite3_finalize(statement), SQLITE_OK);
    EXPECT_EQ(sqlite3_close(database), SQLITE_OK);
}

static_assert(!std::is_copy_constructible_v<ReadingStore>);
static_assert(!std::is_copy_assignable_v<ReadingStore>);

} // namespace
