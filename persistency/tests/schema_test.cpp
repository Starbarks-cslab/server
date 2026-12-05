#include <gtest/gtest.h>
#include <sqlite3.h>

#include <fstream>
#include <iterator>
#include <string>

namespace {

class SchemaTest : public testing::Test {
protected:
    sqlite3* database = nullptr;
    std::string schema;

    void SetUp() override {
        ASSERT_EQ(sqlite3_open(":memory:", &database), SQLITE_OK);
        std::ifstream input(SCHEMA_PATH);
        ASSERT_TRUE(input.is_open());
        schema.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
        ASSERT_EQ(exec(schema), SQLITE_OK) << sqlite3_errmsg(database);
    }

    void TearDown() override {
        sqlite3_close(database);
    }

    int exec(const std::string& sql) {
        return sqlite3_exec(database, sql.c_str(), nullptr, nullptr, nullptr);
    }

    void addDeviceAndModule() {
        ASSERT_EQ(exec(
            "INSERT INTO users VALUES ('u1', 'User', 'card1', 3, 0, 1);"
            "INSERT INTO devices(device_id, name) VALUES ('d1', 'Dispenser');"
            "INSERT INTO flavors(flavor_id, name) VALUES ('f1', 'Espresso');"
            "INSERT INTO modules(module_id, capsule_id, lowstock_threshold, unit_weight,"
            " sensor_tolerance, verification_interval_seconds, retry_limit)"
            " VALUES ('m1', 'f1', 2, 10, 0.5, 60, 2);"
            "INSERT INTO device_modules VALUES ('d1', 'm1');"
        ), SQLITE_OK) << sqlite3_errmsg(database);
    }
};

TEST_F(SchemaTest, InitializationCanBeRepeatedAndEnforcesForeignKeys) {
    ASSERT_EQ(exec(schema), SQLITE_OK) << sqlite3_errmsg(database);
    EXPECT_EQ(exec("INSERT INTO device_modules VALUES ('missing', 'missing');"), SQLITE_CONSTRAINT);
}

TEST_F(SchemaTest, ValidatesWeightAndAccountConstraints) {
    addDeviceAndModule();
    EXPECT_EQ(exec("INSERT INTO users VALUES ('u2', 'Other', 'card1', 3, 0, 1);"), SQLITE_CONSTRAINT);
    EXPECT_EQ(exec("UPDATE modules SET stock_state = 'confirmed' WHERE module_id = 'm1';"), SQLITE_CONSTRAINT);
    EXPECT_EQ(exec("UPDATE modules SET weight_grams = 100 WHERE module_id = 'm1';"), SQLITE_CONSTRAINT);
    EXPECT_EQ(exec("UPDATE modules SET weight_grams = 100, weight_observed_at = '2026-12-05T00:00:00Z',"
                   " stock_state = 'confirmed' WHERE module_id = 'm1';"), SQLITE_OK);
}

TEST_F(SchemaTest, EventsRequireMatchingRequestAndHaveOneOutcome) {
    addDeviceAndModule();
    ASSERT_EQ(exec(
        "INSERT INTO dispense_requests(request_id, device_id, module_id, flavor_id, user_id, requested_at)"
        " VALUES ('r1', 'd1', 'm1', 'f1', 'u1', '2026-12-05T00:00:00Z');"
        "INSERT INTO users VALUES ('u2', 'Other', 'card2', 3, 0, 1);"
    ), SQLITE_OK) << sqlite3_errmsg(database);

    EXPECT_EQ(exec(
        "INSERT INTO device_events VALUES ('e1', 'd1', 'm1', 'dispenseSucceeded',"
        " '2026-12-05T00:00:01Z', 'r1', 'u2', 'f1', 1, NULL);"
    ), SQLITE_CONSTRAINT);
    ASSERT_EQ(exec(
        "INSERT INTO device_events VALUES ('e1', 'd1', 'm1', 'dispenseSucceeded',"
        " '2026-12-05T00:00:01Z', 'r1', 'u1', 'f1', 1, NULL);"
    ), SQLITE_OK) << sqlite3_errmsg(database);
    EXPECT_EQ(exec(
        "INSERT INTO device_events VALUES ('e1', 'd1', 'm1', 'dispenseSucceeded',"
        " '2026-12-05T00:00:01Z', 'r1', 'u1', 'f1', 1, NULL);"
    ), SQLITE_CONSTRAINT);
    EXPECT_EQ(exec(
        "INSERT INTO device_events VALUES ('e2', 'd1', 'm1', 'dispenseFailed',"
        " '2026-12-05T00:00:02Z', 'r1', 'u1', 'f1', 0, 'fault');"
    ), SQLITE_CONSTRAINT);
}

}  // namespace
