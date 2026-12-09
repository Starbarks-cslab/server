#include "device_service.h"

#include "reading_store.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cctype>
#include <stdexcept>

namespace {

void validateDeviceId(const std::string& id) {
    if (id.empty() || id.find('\0') != std::string::npos) {
        throw std::invalid_argument("Invalid device ID");
    }
}

void validateName(const std::string& name) {
    if (name.empty() || name.find('\0') != std::string::npos) {
        throw std::invalid_argument("Invalid device name");
    }
}

void validateDeviceKey(const std::string& key) {
    if (key.size() < 32 || key.size() > 256 || key.find('\0') != std::string::npos) {
        throw std::invalid_argument("Device key must be 32 to 256 bytes with no NUL bytes");
    }
}

common::api::DeviceResponse deviceResponse(const common::Device& device) {
    return {device.device_id, device.name};
}

common::api::ModuleThresholds thresholdsResponse(const common::Module& module) {
    return {module.lowstock_threshold, module.sensor_tolerance, module.verification_interval_seconds};
}

std::string uppercase(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::toupper(ch)); });
    return value;
}

} // namespace

DeviceService::DeviceService(ReadingStore& store) : store_(store) {}

common::api::ItemsResponse<common::api::DeviceResponse> DeviceService::list() const {
    common::api::ItemsResponse<common::api::DeviceResponse> result;
    for (const auto& device : store_.listDevices()) result.items.push_back(deviceResponse(device));
    spdlog::debug("Listed {} devices", result.items.size());
    return result;
}

std::optional<common::api::DeviceResponse> DeviceService::get(const std::string& id) const {
    const auto device = store_.findDevice(id);
    if (!device) {
        spdlog::debug("Device {} was not found", id);
        return std::nullopt;
    }
    spdlog::debug("Retrieved device {}", id);
    return deviceResponse(*device);
}

common::api::DeviceResponse DeviceService::create(const common::api::DeviceRequest& request) const {
    validateDeviceId(request.device_id);
    validateName(request.name);
    validateDeviceKey(request.device_key);
    store_.createDevice({request.device_id, request.name}, request.device_key);
    spdlog::info("Created device {}", request.device_id);
    return {request.device_id, request.name};
}

std::optional<common::api::DeviceResponse> DeviceService::update(
    const std::string& id, const common::api::UpdateDeviceRequest& request) const {
    validateName(request.name);
    if (request.device_key) validateDeviceKey(*request.device_key);
    const auto device = store_.updateDeviceName(id, request.name, request.device_key);
    if (!device) {
        spdlog::debug("Cannot update missing device {}", id);
        return std::nullopt;
    }
    spdlog::info("Updated device {}", id);
    return deviceResponse(*device);
}

bool DeviceService::remove(const std::string& id) const {
    const bool removed = store_.deleteDevice(id);
    if (removed) spdlog::info("Deleted device {}", id);
    else spdlog::debug("Cannot delete missing device {}", id);
    return removed;
}

std::optional<common::api::ItemsResponse<common::api::WarningResponse>> DeviceService::warnings(const std::string& device_id) const {
    if (!store_.findDevice(device_id)) {
        spdlog::debug("Cannot list warnings for missing device {}", device_id);
        return std::nullopt;
    }
    
    common::api::ItemsResponse<common::api::WarningResponse> result;
    for (const auto& warning : store_.listWarnings(device_id)) {
        result.items.push_back({warning.type, uppercase(warning.status), warning.message});
    }
    spdlog::debug("Listed {} warnings for device {}", result.items.size(), device_id);
    return result;
}

std::optional<common::api::ModuleThresholds> DeviceService::thresholds(
    const std::string& device_id, const std::string& module_id) const {
    const auto modules = store_.listModules(device_id);
    const auto module = std::find_if(modules.begin(), modules.end(), [&](const common::Module& value) {
        return value.module_id == module_id;
    });
    if (module == modules.end()) {
        spdlog::debug("Cannot read thresholds for missing module {} on device {}", module_id, device_id);
        return std::nullopt;
    }
    spdlog::debug("Read thresholds for module {} on device {}", module_id, device_id);
    return thresholdsResponse(*module);
}

std::optional<common::api::ModuleThresholds> DeviceService::updateThresholds(
    const std::string& device_id, const std::string& module_id,
    const common::api::ModuleThresholds& thresholds) const {
    const auto module = store_.updateModuleThresholds(
        device_id, module_id, thresholds.low_stock_threshold,
        thresholds.sensor_tolerance, thresholds.verification_interval_seconds);
    if (!module) {
        spdlog::debug("Cannot update thresholds for missing module {} on device {}", module_id, device_id);
        return std::nullopt;
    }
    spdlog::info("Updated thresholds for module {} on device {}", module_id, device_id);
    return thresholdsResponse(*module);
}

DeviceService::EventResult DeviceService::processEvent(const common::DeviceEvent& event) const {
    auto recorded_event = event;
    const bool dispense_outcome = event.event_type == common::EventType::DispenseSucceeded ||
                                  event.event_type == common::EventType::DispenseFailed;
    if (dispense_outcome) {
        if (!event.card_identifier) {
            spdlog::warn("Rejected dispense event {} without a card identifier", event.event_id);
            throw std::invalid_argument("Dispense outcome requires a card identifier");
        }
        const auto user = store_.findUserByCard(*event.card_identifier);
        if (!user) {
            const auto existing = store_.findEvent(event.event_id);
            if (existing && existing->user_id &&
                existing->event_id == event.event_id &&
                existing->device_id == event.device_id &&
                existing->module_id == event.module_id &&
                existing->event_type == event.event_type &&
                existing->timestamp == event.timestamp &&
                existing->flavor_id == event.flavor_id &&
                existing->quantity == event.quantity &&
                existing->fault == event.fault) {
                spdlog::debug("Ignored duplicate dispense event {}", event.event_id);
                return EventResult::Duplicate;
            }
            spdlog::warn("Rejected dispense event {} with an unknown card identifier", event.event_id);
            throw std::invalid_argument("Dispense outcome references an unknown card");
        }
        recorded_event.user_id = user->id;
        recorded_event.card_identifier.reset();
    } else if (event.card_identifier || event.user_id) {
        spdlog::warn("Rejected non-dispense event {} containing user identity", event.event_id);
        throw std::invalid_argument("Only dispense outcomes may identify a user");
    }

    const auto result = store_.recordEvent(recorded_event);
    if (result == ReadingStore::EventResult::Applied) {
        spdlog::info("Recorded {} event {} for device {} module {}",
                     common::to_string(event.event_type), event.event_id, event.device_id, event.module_id);
        if (dispense_outcome) {
            spdlog::debug("Resolved dispense event {} to user {}", event.event_id, *recorded_event.user_id);
        }
        return EventResult::Applied;
    }
    spdlog::debug("Ignored duplicate device event {}", event.event_id);
    return EventResult::Duplicate;
}

DeviceService::StatusResult DeviceService::processModuleStatus(const common::ModuleStatus& status) const {
    const auto result = store_.recordModuleStatus(status);
    if (result == ReadingStore::StatusResult::Applied) {
        spdlog::debug("Accepted status for device {} module {} at {}",
                      status.device_id, status.module_id, status.timestamp);
        return StatusResult::Applied;
    }
    spdlog::debug("Ignored stale status for device {} module {} at {}",
                  status.device_id, status.module_id, status.timestamp);
    return StatusResult::Stale;
}

std::optional<common::api::RealtimeResult> DeviceService::reportMainStatus(
    const std::string& device_id, const common::MainStatus& status) const {
    if (status.device_id != device_id) {
        throw std::invalid_argument("Main status does not match device");
    }
    if (!store_.findDevice(status.device_id)) {
        spdlog::debug("Cannot record status for missing device {}", status.device_id);
        return std::nullopt;
    }
    const auto result = store_.recordMainStatus(status);
    spdlog::debug("{} main status for device {} at {}",
                 result == ReadingStore::StatusResult::Applied ? "Accepted" : "Ignored stale",
                 status.device_id, status.timestamp);
    return common::api::RealtimeResult{result == ReadingStore::StatusResult::Applied ? "applied" : "stale"};
}

common::api::RealtimeResult DeviceService::reportModuleStatus(
    const std::string& device_id, const std::string& module_id, const common::ModuleStatus& status) const {
    if (status.device_id != device_id || status.module_id != module_id) {
        throw std::invalid_argument("Module status does not match device module");
    }
    const auto result = processModuleStatus(status);
    return {result == StatusResult::Applied ? "applied" : "stale"};
}

common::api::RealtimeResult DeviceService::reportEvent(
    const std::string& device_id, const common::DeviceEvent& event) const {
    if (event.device_id != device_id) {
        throw std::invalid_argument("Event does not match device");
    }
    const auto result = processEvent(event);
    return {result == EventResult::Applied ? "applied" : "duplicate"};
}

std::optional<common::api::RealtimeSnapshot> DeviceService::realtimeSnapshot(const std::string& device_id) const {
    const auto device = store_.findDevice(device_id);
    if (!device) {
        spdlog::debug("Cannot read realtime state for missing device {}", device_id);
        return std::nullopt;
    }
    spdlog::debug("Read realtime state for device {}", device_id);
    return common::api::RealtimeSnapshot{*device, store_.listModules(device_id)};
}
