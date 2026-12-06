#pragma once

#include "mqtt_publisher.h"

#include <string>

class DeviceChangePublisher {
public:
    explicit DeviceChangePublisher(IMqttPublisher& mqtt) : mqtt_(mqtt) {}
    bool publish(const std::string& device_id);

private:
    IMqttPublisher& mqtt_;
};
