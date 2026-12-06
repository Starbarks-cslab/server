#include "device_change_publisher.h"
#include "common/mqtt_topics.h"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

namespace {
class TestPublisher : public IMqttPublisher {
public:
    bool publish(std::string topic, std::string payload, int qos, bool retain) override {
        topic_ = std::move(topic);
        payload_ = std::move(payload);
        qos_ = qos;
        retain_ = retain;
        return available_;
    }
    bool connected() const noexcept override { return available_; }
    bool available_ = true;
    std::string topic_;
    std::string payload_;
    int qos_ = 0;
    bool retain_ = true;
};
}

TEST(DeviceChangePublisher, PublishesDeviceIdentityWithoutRetainingChanges) {
    TestPublisher mqtt;
    DeviceChangePublisher publisher(mqtt);
    EXPECT_TRUE(publisher.publish("device/1"));
    EXPECT_EQ(mqtt.topic_, common::mqtt::devices_changed);
    EXPECT_EQ(nlohmann::json::parse(mqtt.payload_).at("deviceId"), "device/1");
    EXPECT_EQ(mqtt.qos_, 1);
    EXPECT_FALSE(mqtt.retain_);
    mqtt.available_ = false;
    EXPECT_FALSE(publisher.publish("device/1"));
}
