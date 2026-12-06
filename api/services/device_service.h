#pragma once

#include "common/contracts.h"
#include "common/model.h"

#include <optional>
#include <string>

class ReadingStore;

class DeviceService {
public:
    enum class EventResult { Applied, Duplicate };
    enum class StatusResult { Applied, Stale };

    explicit DeviceService(ReadingStore& store);

    common::api::ItemsResponse<common::api::DeviceResponse> list() const;
    std::optional<common::api::DeviceResponse> get(const std::string& id) const;
    common::api::DeviceResponse create(const common::api::DeviceRequest& request) const;
    std::optional<common::api::DeviceResponse> update(
        const std::string& id, const common::api::UpdateDeviceRequest& request) const;
    bool remove(const std::string& id) const;
    std::optional<common::api::ItemsResponse<common::api::WarningResponse>> warnings(
        const std::string& device_id) const;
    std::optional<common::api::ModuleThresholds> thresholds(
        const std::string& device_id, const std::string& module_id) const;
    std::optional<common::api::ModuleThresholds> updateThresholds(
        const std::string& device_id, const std::string& module_id,
        const common::api::ModuleThresholds& thresholds) const;
    EventResult processEvent(const common::DeviceEvent& event) const;
    StatusResult processModuleStatus(const common::ModuleStatus& status) const;
    std::optional<common::api::RealtimeResult> reportMainStatus(
        const std::string& device_id, const common::MainStatus& status) const;
    common::api::RealtimeResult reportModuleStatus(
        const std::string& device_id, const std::string& module_id, const common::ModuleStatus& status) const;
    common::api::RealtimeResult reportEvent(
        const std::string& device_id, const common::DeviceEvent& event) const;
    std::optional<common::api::RealtimeSnapshot> realtimeSnapshot(const std::string& device_id) const;

private:
    ReadingStore& store_;
};
