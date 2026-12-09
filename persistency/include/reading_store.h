#pragma once

#include "common/model.h"

#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

struct sqlite3;

struct WarningTransition {
    std::int64_t id;
    std::string warning_id;
    std::string device_id;
    std::optional<std::string> module_id;
    std::string type;
    std::string status;
    std::string message;
    std::string timestamp;
};

class PersistenceError : public std::runtime_error {
public:
    PersistenceError(int code, const std::string& message);
    int code() const noexcept;

private:
    int m_code;
};

class ReadingStore {
public:
    enum class EventResult { Applied, Duplicate };
    enum class StatusResult { Applied, Stale };

    explicit ReadingStore(const std::string& path);
    ~ReadingStore();
    ReadingStore(const ReadingStore&) = delete;
    ReadingStore& operator=(const ReadingStore&) = delete;

    void bootstrap();
    void checkHealth() const;

    void createUser(const common::User& user);
    bool updateUser(const common::User& user);
    std::optional<common::User> updateUserCard(const std::string& id, const std::string& card);
    std::optional<common::User> updateUserDetails(const std::string& id,
        const std::optional<std::string>& name, const std::optional<std::string>& card,
        const std::optional<bool>& is_admin, const std::optional<bool>& is_active);
    std::optional<common::User> setUserBudget(const std::string& id, std::int64_t budget);
    bool deleteUser(const std::string& id);
    std::optional<common::User> findUser(const std::string& id) const;
    std::optional<common::User> findUserByCard(const std::string& card) const;
    std::vector<common::User> listUsers() const;

    void createDevice(const common::Device& device);
    void createDevice(const common::Device& device, const std::string& key);
    bool updateDevice(const common::Device& device);
    std::optional<common::Device> updateDeviceName(const std::string& id, const std::string& name,
        const std::optional<std::string>& key = std::nullopt);
    bool verifyDeviceKey(const std::string& id, const std::string& key) const;
    bool deleteDevice(const std::string& id);
    std::optional<common::Device> findDevice(const std::string& id) const;
    std::vector<common::Device> listDevices() const;

    void createFlavor(const common::Flavor& flavor);
    bool updateFlavor(const common::Flavor& flavor);
    bool deleteFlavor(const std::string& id);
    std::optional<common::Flavor> findFlavor(const std::string& id) const;
    std::vector<common::Flavor> listFlavors() const;

    void createModule(const common::Module& module);
    bool createAttachedModule(const std::string& device_id, const common::Module& module);
    std::optional<common::Module> assignModuleFlavor(const std::string& device_id,
        const std::string& module_id, const std::string& flavor_id);
    bool updateModule(const common::Module& module);
    std::optional<common::Module> updateModuleThresholds(const std::string& device_id,
        const std::string& module_id, std::int64_t lowstock_threshold, double sensor_tolerance,
        std::int64_t verification_interval_seconds);
    bool deleteModule(const std::string& id);
    std::optional<common::Module> findModule(const std::string& id) const;
    std::vector<common::Module> listModules(const std::string& device_id) const;
    void attachModule(const std::string& device_id, const std::string& module_id);
    bool detachModule(const std::string& device_id, const std::string& module_id);

    EventResult recordEvent(const common::DeviceEvent& event);
    std::optional<common::DeviceEvent> findEvent(const std::string& id) const;
    std::vector<common::DeviceEvent> listEvents(const std::string& device_id) const;
    StatusResult recordModuleStatus(const common::ModuleStatus& status);
    StatusResult recordMainStatus(const common::MainStatus& status);

    void saveWarning(const common::Warning& warning);
    std::optional<common::Warning> findWarning(const std::string& id) const;
    std::vector<common::Warning> listWarnings(const std::string& device_id) const;
    std::vector<WarningTransition> listWarningTransitions(const std::string& device_id) const;
    void recordAdminAction(const common::AdminAction& action);
    std::vector<common::AdminAction> listAdminActions() const;

private:
    sqlite3* m_database = nullptr;
};
