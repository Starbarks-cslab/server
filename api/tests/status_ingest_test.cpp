#include "status_ingest.h"

#include "device_service.h"
#include "reading_store.h"

#include <gtest/gtest.h>

namespace {

constexpr char module_topic[] = "capsule-dispenser/v1/demo-dispenser/modules/demo-module-espresso/status";
constexpr char main_topic[] = "capsule-dispenser/v1/demo-dispenser/main/status";

std::string module_status(const char* timestamp, double weight) {
    return std::string(R"({"dispenserId":"demo-dispenser","moduleId":"demo-module-espresso","timestamp":")") +
           timestamp + R"(","flavorId":"espresso","weightGrams":)" + std::to_string(weight) +
           R"(,"state":"idle"})";
}

class StatusIngest : public testing::Test {
protected:
    StatusIngest() : store_(":memory:"), service_(store_) { store_.bootstrap(); }

    ReadingStore store_;
    DeviceService service_;
};

TEST_F(StatusIngest, AppliesModuleStatusOnceAndReportsTheDevice) {
    const auto status = module_status("2026-12-25T10:00:00Z", 42.5);

    EXPECT_EQ(ingest_mqtt_status(service_, module_topic, status), "demo-dispenser");
    EXPECT_EQ(store_.findModule("demo-module-espresso")->weight_grams, 42.5);
    // The module and the main controller both forward the same reading.
    EXPECT_EQ(ingest_mqtt_status(service_, module_topic, status), std::nullopt);
}

TEST_F(StatusIngest, AcceptsReadingsForwardedByTheMainController) {
    auto status = module_status("2026-12-25T10:00:00Z", 42.5);
    status.insert(status.size() - 1, R"(,"via":"main")");

    EXPECT_EQ(ingest_mqtt_status(service_, module_topic, status), "demo-dispenser");
    EXPECT_EQ(store_.findModule("demo-module-espresso")->weight_grams, 42.5);
}

TEST_F(StatusIngest, AppliesMainStatus) {
    const char status[] =
        R"({"dispenserId":"demo-dispenser","timestamp":"2026-12-25T10:00:00Z","connection":"primary","fault":"none"})";

    EXPECT_EQ(ingest_mqtt_status(service_, main_topic, status), "demo-dispenser");
}

TEST_F(StatusIngest, DropsMessagesThatDoNotBelongToTheirTopic) {
    const auto status = module_status("2026-12-25T10:00:00Z", 42.5);
    const auto before = store_.findModule("demo-module-espresso")->weight_grams;

    EXPECT_EQ(ingest_mqtt_status(service_, "capsule-dispenser/v1/other-dispenser/modules/demo-module-espresso/status",
                                 status), std::nullopt);
    EXPECT_EQ(ingest_mqtt_status(service_, "capsule-dispenser/v1/demo-dispenser/modules/other-module/status",
                                 status), std::nullopt);
    EXPECT_EQ(ingest_mqtt_status(service_, module_topic, "not json"), std::nullopt);
    EXPECT_EQ(ingest_mqtt_status(service_, module_topic, R"({"dispenserId":"demo-dispenser"})"), std::nullopt);
    EXPECT_EQ(ingest_mqtt_status(service_, "capsule-dispenser/v1/server/heartbeat", "{}"), std::nullopt);
    EXPECT_EQ(ingest_mqtt_status(service_, "capsule-dispenser/v1/demo-dispenser/events", "{}"), std::nullopt);
    EXPECT_EQ(ingest_mqtt_status(service_, "capsule-dispenser/v1/unknown-dispenser/main/status",
        R"({"dispenserId":"unknown-dispenser","timestamp":"2026-12-25T10:00:00Z","connection":"primary","fault":"none"})"),
        std::nullopt);
    EXPECT_EQ(store_.findModule("demo-module-espresso")->weight_grams, before);
}

}  // namespace
