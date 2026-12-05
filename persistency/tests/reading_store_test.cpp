#include "reading_store.h"

#include <gtest/gtest.h>
#include <sqlite3.h>

#include <barrier>
#include <cstdlib>
#include <filesystem>
#include <thread>
#include <type_traits>

namespace {

using common::DeviceEvent;
using common::DispenseRequest;
using common::EventType;
using RequestResult = ReadingStore::RequestResult;
using EventResult = ReadingStore::EventResult;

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

    DispenseRequest request(const std::string& id = "r1") {
        return {id, "d1", "m1", "f1", "u1", "2026-12-05T00:00:01Z"};
    }

    DeviceEvent success(const std::string& event_id = "e1") {
        return {event_id, "d1", "m1", EventType::DispenseSucceeded,
                "2026-12-05T00:00:02Z", "r1", "u1", "f1", 1, std::nullopt};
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
    ASSERT_EQ(store.registerRequest(request()), RequestResult::Registered);
    ASSERT_EQ(store.recordEvent(success()), EventResult::Applied);
    store.saveWarning({"w1", "d1", "m1", "FAULT", "active", "Fault",
                       "2026-12-05T00:00:00Z", "2026-12-05T00:00:00Z"});
    store.recordAdminAction({"a1", "admin", "change", "device", "d1", "2026-12-05T00:00:00Z"});

    store.bootstrap();
    ASSERT_EQ(store.listUsers().size(), 2U);
    EXPECT_TRUE(store.findUserByCard("DEMO-ADMIN-CARD")->is_admin);
    EXPECT_FALSE(store.findUserByCard("DEMO-USER-CARD")->is_admin);
    EXPECT_FALSE(store.findUser("u1"));
    EXPECT_FALSE(store.findRequest("r1"));
    EXPECT_FALSE(store.findEvent("e1"));
    EXPECT_TRUE(store.listWarnings("d1").empty());
    EXPECT_TRUE(store.listAdminActions().empty());
    EXPECT_EQ(store.listDevices().size(), 1U);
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

TEST_F(ReadingStoreTest, AppliesAnOutcomeOnceAndRequiresFreshStock) {
    ReadingStore store(path);
    populate(store);
    ASSERT_EQ(store.registerRequest(request()), RequestResult::Registered);
    EXPECT_EQ(store.registerRequest(request()), RequestResult::Duplicate);
    auto conflict_request = request();
    conflict_request.requested_at = "2026-12-05T00:00:02Z";
    EXPECT_THROW(store.registerRequest(conflict_request), std::invalid_argument);
    EXPECT_EQ(store.listRequests("d1").size(), 1U);
    ASSERT_EQ(store.recordEvent(success()), EventResult::Applied);
    EXPECT_EQ(store.recordEvent(success()), EventResult::Duplicate);
    EXPECT_EQ(store.findUser("u1")->capsule_budget, 1);
    EXPECT_EQ(store.findRequest("r1")->status, "succeeded");
    EXPECT_EQ(store.findModule("m1")->stock_state, "uncertain");
    EXPECT_EQ(store.findModule("m1")->weight_grams, 100.0);
    EXPECT_EQ(store.findEvent("e1"), success());
    EXPECT_THROW(store.registerRequest(request("r2")), std::invalid_argument);

    auto module = *store.findModule("m1");
    module.stock_state = "confirmed";
    EXPECT_THROW(store.updateModule(module), std::invalid_argument);
    module.weight_grams = 90.0;
    module.weight_observed_at = "2026-12-05T00:00:03Z";
    ASSERT_TRUE(store.updateModule(module));
    EXPECT_EQ(store.registerRequest(request("r2")), RequestResult::Registered);

    auto conflict = success();
    conflict.timestamp = "2026-12-05T00:00:03Z";
    EXPECT_THROW(store.recordEvent(conflict), std::invalid_argument);
    conflict = success("e2");
    EXPECT_THROW(store.recordEvent(conflict), std::invalid_argument);
    EXPECT_EQ(store.listEvents("d1").size(), 1U);
}

TEST_F(ReadingStoreTest, RejectsStaleWeightAndHidingStockWithAFlavorChange) {
    ReadingStore store(path);
    populate(store);
    store.createFlavor({"f2", "Other"});
    auto module = *store.findModule("m1");
    module.capsule_id = "f2";
    EXPECT_THROW(store.updateModule(module), std::invalid_argument);
    auto flavor = *store.findFlavor("f1");
    flavor.is_active = false;
    EXPECT_THROW(store.updateFlavor(flavor), std::invalid_argument);
    module.capsule_id = "f1";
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
                       "2026-12-05T00:01:00Z", std::nullopt, "admin", "f2", 3, std::nullopt};
    EXPECT_THROW(store.recordEvent(refill), std::invalid_argument);
    EXPECT_FALSE(store.findEvent("e1"));
    EXPECT_EQ(store.findModule("m1")->stock_state, "confirmed");
}

TEST_F(ReadingStoreTest, FaultEventsDisableModuleUntilFreshStatus) {
    ReadingStore store(path);
    populate(store);
    DeviceEvent fault{"e1", "d1", "m1", EventType::FaultRaised,
                      "2026-12-05T00:01:00Z", std::nullopt, std::nullopt, "f1", 0, "sensor"};
    ASSERT_EQ(store.recordEvent(fault), EventResult::Applied);
    EXPECT_EQ(store.findModule("m1")->state, "fault");
    EXPECT_EQ(store.findModule("m1")->fault, "sensor");
    EXPECT_THROW(store.registerRequest(request()), std::invalid_argument);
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
    EXPECT_EQ(store.registerRequest(request()), RequestResult::Registered);
}

TEST_F(ReadingStoreTest, RollsBackInvalidOutcomesAndDoesNotChargeFailure) {
    ReadingStore store(path);
    populate(store);
    ASSERT_EQ(store.registerRequest(request()), RequestResult::Registered);
    auto invalid = success();
    invalid.quantity = 2;
    EXPECT_THROW(store.recordEvent(invalid), PersistenceError);
    EXPECT_EQ(store.findUser("u1")->capsule_budget, 2);
    EXPECT_EQ(store.findRequest("r1")->status, "pending");
    EXPECT_FALSE(store.findEvent("e1"));

    auto failure = success();
    failure.event_type = EventType::DispenseFailed;
    failure.quantity = 0;
    failure.fault = "jam";
    ASSERT_EQ(store.recordEvent(failure), EventResult::Applied);
    EXPECT_EQ(store.findUser("u1")->capsule_budget, 2);
    EXPECT_EQ(store.findRequest("r1")->status, "failed");
    EXPECT_EQ(store.findDevice("d1")->service_state, "disabled");
    EXPECT_EQ(store.findModule("m1")->stock_state, "uncertain");
}

TEST_F(ReadingStoreTest, ReservationsAndCancellationProtectBudget) {
    ReadingStore store(path);
    populate(store);
    auto user = *store.findUser("u1");
    user.capsule_budget = 1;
    ASSERT_TRUE(store.updateUser(user));
    ASSERT_EQ(store.registerRequest(request()), RequestResult::Registered);
    user.capsule_budget = 0;
    EXPECT_THROW(store.updateUser(user), std::invalid_argument);
    EXPECT_EQ(store.registerRequest(request("r2")), RequestResult::InsufficientBudget);
    ASSERT_TRUE(store.cancelRequest("r1"));
    EXPECT_FALSE(store.cancelRequest("r1"));
    EXPECT_EQ(store.registerRequest(request("r2")), RequestResult::Registered);
}

TEST_F(ReadingStoreTest, ConcurrentRequestsCannotReserveTheSameBudgetTwice) {
    ReadingStore first(path);
    populate(first);
    auto user = *first.findUser("u1");
    user.capsule_budget = 1;
    ASSERT_TRUE(first.updateUser(user));
    first.createDevice({"d2", "Other"});
    first.createModule({"m2", "f1", 2, 10.0, 0.5, 60, 2,
                        100.0, "2026-12-05T00:00:00Z", "confirmed", "idle"});
    first.attachModule("d2", "m2");
    ReadingStore second(path);
    auto other = request("r2");
    other.device_id = "d2";
    other.module_id = "m2";
    std::barrier start(2);
    RequestResult a = RequestResult::Duplicate;
    RequestResult b = RequestResult::Duplicate;
    std::exception_ptr failure;
    std::thread worker([&] {
        try {
            start.arrive_and_wait();
            a = first.registerRequest(request());
        } catch (...) {
            failure = std::current_exception();
        }
    });
    start.arrive_and_wait();
    b = second.registerRequest(other);
    worker.join();
    if (failure) std::rethrow_exception(failure);
    EXPECT_TRUE((a == RequestResult::Registered && b == RequestResult::InsufficientBudget) ||
                (b == RequestResult::Registered && a == RequestResult::InsufficientBudget));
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
                             "2026-12-05T00:01:00Z", std::nullopt, "admin", "f1", 3, std::nullopt};
    EXPECT_EQ(store.recordEvent(refill), EventResult::Applied);
    EXPECT_EQ(store.findModule("m1")->stock_state, "uncertain");
}

TEST_F(ReadingStoreTest, RejectsInvalidPathsAndUnversionedDatabases) {
    EXPECT_THROW(ReadingStore(""), std::invalid_argument);
    EXPECT_THROW(ReadingStore(std::string("database\0hidden", 15)), std::invalid_argument);
    sqlite3* database = nullptr;
    ASSERT_EQ(sqlite3_open(path.c_str(), &database), SQLITE_OK);
    ASSERT_EQ(sqlite3_exec(database, "CREATE TABLE unrelated(id INTEGER)", nullptr, nullptr, nullptr), SQLITE_OK);
    ASSERT_EQ(sqlite3_close(database), SQLITE_OK);
    EXPECT_THROW(ReadingStore{path}, PersistenceError);
}

static_assert(!std::is_copy_constructible_v<ReadingStore>);
static_assert(!std::is_copy_assignable_v<ReadingStore>);

} // namespace
