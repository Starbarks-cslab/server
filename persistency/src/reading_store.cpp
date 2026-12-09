#include "reading_store.h"
#include "schema.h"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <sqlite3.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <exception>
#include <limits>
#include <memory>
#include <string_view>
#include <utility>

namespace {

constexpr int device_key_iterations = 120000;
constexpr std::size_t device_key_min_length = 32;
constexpr std::size_t device_key_max_length = 256;

[[noreturn]] void database_error(sqlite3* database, const char* operation) {
    throw PersistenceError(sqlite3_extended_errcode(database),
                           std::string(operation) + ": " + sqlite3_errmsg(database));
}

void execute_sql(sqlite3* database, const char* sql) {
    if (sqlite3_exec(database, sql, nullptr, nullptr, nullptr) != SQLITE_OK) {
        database_error(database, "Execute SQL");
    }
}

void validateDeviceKey(const std::string& key) {
    if (key.size() < device_key_min_length || key.size() > device_key_max_length ||
        key.find('\0') != std::string::npos) {
        throw std::invalid_argument("Device key must be 32 to 256 bytes with no NUL bytes");
    }
}

template <std::size_t N>
std::string toHex(const std::array<unsigned char, N>& bytes) {
    constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(N * 2);
    for (const auto byte : bytes) {
        result.push_back(digits[byte >> 4]);
        result.push_back(digits[byte & 0x0f]);
    }
    return result;
}

std::array<unsigned char, 16> randomDeviceKeySalt() {
    std::array<unsigned char, 16> salt{};
    if (RAND_bytes(salt.data(), static_cast<int>(salt.size())) != 1) {
        throw std::runtime_error("Unable to generate device key salt");
    }
    return salt;
}

std::string hashDeviceKey(const std::string& key, const std::array<unsigned char, 16>& salt) {
    std::array<unsigned char, 32> hash{};
    if (PKCS5_PBKDF2_HMAC(key.data(), static_cast<int>(key.size()), salt.data(),
                          static_cast<int>(salt.size()), device_key_iterations, EVP_sha256(),
                          static_cast<int>(hash.size()), hash.data()) != 1) {
        throw std::runtime_error("Unable to hash device key");
    }
    return toHex(hash);
}

class Statement {
public:
    Statement(sqlite3* database, const char* sql)
        : database_(database), statement_(nullptr, sqlite3_finalize) {
        sqlite3_stmt* raw = nullptr;
        const int result = sqlite3_prepare_v2(database, sql, -1, &raw, nullptr);
        statement_.reset(raw);
        if (result != SQLITE_OK) database_error(database, "Prepare SQL");
    }

    void bind(int index, std::string_view value) {
        if (sqlite3_bind_text64(statement_.get(), index, value.data(), value.size(),
                                SQLITE_TRANSIENT, SQLITE_UTF8) != SQLITE_OK) {
            database_error(database_, "Bind text");
        }
    }
    void bind(int index, const std::string& value) { bind(index, std::string_view(value)); }
    void bind(int index, std::int64_t value) {
        if (sqlite3_bind_int64(statement_.get(), index, value) != SQLITE_OK) {
            database_error(database_, "Bind integer");
        }
    }
    void bind(int index, bool value) { bind(index, static_cast<std::int64_t>(value)); }
    void bind(int index, double value) {
        if (sqlite3_bind_double(statement_.get(), index, value) != SQLITE_OK) {
            database_error(database_, "Bind number");
        }
    }
    template <typename T>
    void bind(int index, const std::optional<T>& value) {
        if (value) {
            bind(index, *value);
        } else if (sqlite3_bind_null(statement_.get(), index) != SQLITE_OK) {
            database_error(database_, "Bind null");
        }
    }
    template <typename... Args>
    void bindAll(const Args&... args) {
        int index = 1;
        (bind(index++, args), ...);
    }
    bool step() {
        const int result = sqlite3_step(statement_.get());
        if (result == SQLITE_ROW) return true;
        if (result == SQLITE_DONE) return false;
        database_error(database_, "Execute statement");
    }
    std::string text(int column) const {
        const auto* value = sqlite3_column_text(statement_.get(), column);
        if (!value) {
            throw PersistenceError(SQLITE_MISMATCH, "Unexpected null text in database");
        }
        return {reinterpret_cast<const char*>(value),
                static_cast<std::size_t>(sqlite3_column_bytes(statement_.get(), column))};
    }
    std::optional<std::string> optionalText(int column) const {
        if (sqlite3_column_type(statement_.get(), column) == SQLITE_NULL) return std::nullopt;
        return text(column);
    }
    std::int64_t integer(int column) const { return sqlite3_column_int64(statement_.get(), column); }
    double real(int column) const { return sqlite3_column_double(statement_.get(), column); }
    std::optional<double> optionalReal(int column) const {
        if (sqlite3_column_type(statement_.get(), column) == SQLITE_NULL) return std::nullopt;
        return real(column);
    }

private:
    sqlite3* database_;
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement_;
};

class Transaction {
public:
    explicit Transaction(sqlite3* database) : database_(database) {
        execute_sql(database_, "BEGIN IMMEDIATE");
    }
    ~Transaction() {
        if (active_ && sqlite3_exec(database_, "ROLLBACK", nullptr, nullptr, nullptr) != SQLITE_OK) {
            std::terminate();
        }
    }
    void commit() {
        execute_sql(database_, "COMMIT");
        active_ = false;
    }
private:
    sqlite3* database_;
    bool active_ = true;
};

class DatabaseLock {
public:
    explicit DatabaseLock(sqlite3* database) : mutex_(sqlite3_db_mutex(database)) {
        sqlite3_mutex_enter(mutex_);
    }
    ~DatabaseLock() { sqlite3_mutex_leave(mutex_); }
private:
    sqlite3_mutex* mutex_;
};

template <typename... Args>
int change(sqlite3* db, const char* sql, const Args&... args) {
    Statement statement(db, sql);
    statement.bindAll(args...);
    if (statement.step()) 
        throw PersistenceError(SQLITE_MISUSE, "Unexpected result from update");
    return sqlite3_changes(db);
}

template <typename Reader, typename... Args>
auto one(sqlite3* db, const char* sql, Reader reader, const Args&... args)
    -> std::optional<decltype(reader(std::declval<Statement&>()))> {
    Statement statement(db, sql);
    statement.bindAll(args...);
    if (!statement.step()) return std::nullopt;
    return reader(statement);
}

template <typename Reader, typename... Args>
auto many(sqlite3* db, const char* sql, Reader reader, const Args&... args)
    -> std::vector<decltype(reader(std::declval<Statement&>()))> {
    Statement statement(db, sql);
    statement.bindAll(args...);
    std::vector<decltype(reader(statement))> values;
    while (statement.step()) values.push_back(reader(statement));
    return values;
}

common::User readUser(Statement& s) {
    return {s.text(0), s.text(1), s.text(2), s.integer(3),
            s.integer(4) != 0, s.integer(5) != 0};
}
std::optional<common::User> updateUserReturning(sqlite3* database, const char* sql,
                                                const std::string& id, const auto& value) {
    Statement statement(database, sql);
    statement.bindAll(id, value);
    if (!statement.step()) return std::nullopt;
    auto user = readUser(statement);
    if (statement.step()) throw PersistenceError(SQLITE_MISUSE, "Unexpected additional updated user");
    return user;
}
common::Device readDevice(Statement& s) {
    return {s.text(0), s.text(1), s.text(2), s.optionalText(3), s.optionalText(4), s.text(5)};
}
common::Flavor readFlavor(Statement& s) {
    return {s.text(0), s.text(1), s.integer(2) != 0};
}
common::Module readModule(Statement& s) {
    return {s.text(0), s.text(1), s.integer(2), s.real(3), s.real(4), s.integer(5),
            s.integer(6), s.optionalReal(7), s.optionalText(8), s.text(9), s.text(10),
            s.optionalText(11), s.optionalText(12)};
}
common::DeviceEvent readEvent(Statement& s) {
    return {s.text(0), s.text(1), s.text(2), common::event_type_from_string(s.text(3)),
            s.text(4), std::nullopt, s.optionalText(5), s.text(6), s.integer(7),
            s.optionalText(8)};
}
common::Warning readWarning(Statement& s) {
    return {s.text(0), s.text(1), s.optionalText(2), s.text(3), s.text(4), s.text(5),
            s.text(6), s.text(7)};
}
WarningTransition readWarningTransition(Statement& s) {
    return {s.integer(0), s.text(1), s.text(2), s.optionalText(3), s.text(4), s.text(5),
            s.text(6), s.text(7)};
}
common::AdminAction readAdminAction(Statement& s) {
    return {s.text(0), s.text(1), s.text(2), s.text(3), s.text(4), s.text(5)};
}

void validateModule(sqlite3* db, const common::Module& module) {
    if (!std::isfinite(module.unit_weight) || !std::isfinite(module.sensor_tolerance) ||
        (module.weight_grams && !std::isfinite(*module.weight_grams))) {
        throw std::invalid_argument("Module weights and tolerance must be finite");
    }
    if (module.weight_observed_at) {
        const auto valid = one(db, "SELECT julianday(?1) IS NOT NULL",
                               [](Statement& s) { return s.integer(0); }, *module.weight_observed_at);
        if (!valid || !*valid) throw std::invalid_argument("Invalid weight observation time");
    }
}

} // namespace

PersistenceError::PersistenceError(int code, const std::string& message)
    : std::runtime_error(message), m_code(code) {}

int PersistenceError::code() const noexcept { return m_code; }

ReadingStore::ReadingStore(const std::string& path) {
    if (path.empty() || path.find('\0') != std::string::npos) {
        throw std::invalid_argument("Database path must be nonempty and contain no NUL bytes");
    }
    const int result = sqlite3_open(path.c_str(), &m_database);
    if (result != SQLITE_OK) {
        const std::string message = m_database ? sqlite3_errmsg(m_database) : "Cannot allocate database";
        sqlite3_close(m_database);
        m_database = nullptr;
        throw PersistenceError(result, message);
    }
    try {
        if (sqlite3_extended_result_codes(m_database, 1) != SQLITE_OK ||
            sqlite3_busy_timeout(m_database, 5000) != SQLITE_OK) {
            database_error(m_database, "Configure database");
        }
        execute_sql(m_database, "PRAGMA foreign_keys=ON; PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL;");
        Transaction transaction(m_database);
        execute_sql(m_database, dispenser_schema);
        transaction.commit();
    } catch (...) {
        sqlite3_close(m_database);
        m_database = nullptr;
        throw;
    }
}

ReadingStore::~ReadingStore() { sqlite3_close(m_database); }

void ReadingStore::checkHealth() const {
    Statement statement(m_database, "SELECT id FROM users LIMIT 1");
    statement.step();
}

void ReadingStore::bootstrap() {

    const std::string device_key = "demo-device-key-32-chars-0123456789";
    const auto salt = randomDeviceKeySalt();
    const auto hash = hashDeviceKey(device_key, salt);

    Transaction tx(m_database);
    execute_sql(m_database,
        "DELETE FROM device_events;"
        "DELETE FROM warning_transitions;"
        "DELETE FROM warnings;"
        "DELETE FROM admin_actions;"
        "DELETE FROM device_modules;"
        "DELETE FROM modules;"
        "DELETE FROM flavors;"
        "DELETE FROM devices;"
        "DELETE FROM users;");

    createUser({"demo-admin", "Demo Admin", "DEMO-ADMIN-CARD", 10, true});
    createUser({"demo-user", "Demo User", "DEMO-USER-CARD", 10, false});

    createDevice({"demo-dispenser", "Demo Dispenser"});
    change(m_database, "INSERT INTO device_credentials VALUES (?1,?2,?3)",
           std::string_view("demo-dispenser"), toHex(salt), hash);
    createFlavor({"espresso", "Espresso"});
    createFlavor({"decaf", "Decaf"});
    createModule({"demo-module-espresso", "espresso", 5, 10.0, 0.5, 60, 2});
    createModule({"demo-module-decaf", "decaf", 5, 10.0, 0.5, 60, 2});
    attachModule("demo-dispenser", "demo-module-espresso");
    attachModule("demo-dispenser", "demo-module-decaf");
    tx.commit();
}

void ReadingStore::createUser(const common::User& u) {
    change(m_database, "INSERT INTO users VALUES (?1,?2,?3,?4,?5,?6)",
           u.id, u.name, u.nfc_key, u.capsule_budget, u.is_admin, u.is_active);
}
bool ReadingStore::updateUser(const common::User& u) {
    return change(m_database,
        "UPDATE users SET name=?2,nfc_key=?3,capsule_budget=?4,is_admin=?5,is_active=?6 WHERE id=?1",
        u.id, u.name, u.nfc_key, u.capsule_budget, u.is_admin, u.is_active) != 0;
}
std::optional<common::User> ReadingStore::updateUserCard(const std::string& id, const std::string& card) {
    return updateUserReturning(m_database,
        "UPDATE users SET nfc_key=?2 WHERE id=?1 "
        "RETURNING id,name,nfc_key,capsule_budget,is_admin,is_active", id, card);
}
std::optional<common::User> ReadingStore::updateUserDetails(
    const std::string& id, const std::optional<std::string>& name, const std::optional<std::string>& card,
    const std::optional<bool>& is_admin, const std::optional<bool>& is_active) {
    Statement statement(m_database,
        "UPDATE users SET name=COALESCE(?2,name), nfc_key=COALESCE(?3,nfc_key), "
        "is_admin=COALESCE(?4,is_admin), is_active=COALESCE(?5,is_active) WHERE id=?1 "
        "RETURNING id,name,nfc_key,capsule_budget,is_admin,is_active");
    statement.bindAll(id, name, card, is_admin, is_active);
    if (!statement.step()) return std::nullopt;
    auto user = readUser(statement);
    if (statement.step()) throw PersistenceError(SQLITE_MISUSE, "Unexpected additional updated user");
    return user;
}
std::optional<common::User> ReadingStore::setUserBudget(const std::string& id, std::int64_t budget) {
    return updateUserReturning(m_database,
        "UPDATE users SET capsule_budget=?2 WHERE id=?1 "
        "RETURNING id,name,nfc_key,capsule_budget,is_admin,is_active", id, budget);
}
bool ReadingStore::deleteUser(const std::string& id) {
    DatabaseLock lock(m_database);
    return change(m_database, "DELETE FROM users WHERE id=?1", id) != 0;
}
std::optional<common::User> ReadingStore::findUser(const std::string& id) const {
    return one(m_database, "SELECT id,name,nfc_key,capsule_budget,is_admin,is_active FROM users WHERE id=?1",
               readUser, id);
}
std::optional<common::User> ReadingStore::findUserByCard(const std::string& card) const {
    return one(m_database, "SELECT id,name,nfc_key,capsule_budget,is_admin,is_active FROM users WHERE nfc_key=?1",
               readUser, card);
}
std::vector<common::User> ReadingStore::listUsers() const {
    return many(m_database, "SELECT id,name,nfc_key,capsule_budget,is_admin,is_active FROM users ORDER BY id", readUser);
}

void ReadingStore::createDevice(const common::Device& d) {
    change(m_database, "INSERT INTO devices VALUES (?1,?2,?3,?4,?5,?6)",
           d.device_id, d.name, d.connection, d.fault, d.last_status, d.service_state);
}
void ReadingStore::createDevice(const common::Device& d, const std::string& key) {
    validateDeviceKey(key);
    const auto salt = randomDeviceKeySalt();
    const auto hash = hashDeviceKey(key, salt);
    DatabaseLock lock(m_database);
    Transaction tx(m_database);
    change(m_database, "INSERT INTO devices VALUES (?1,?2,?3,?4,?5,?6)",
           d.device_id, d.name, d.connection, d.fault, d.last_status, d.service_state);
    change(m_database, "INSERT INTO device_credentials VALUES (?1,?2,?3)",
           d.device_id, toHex(salt), hash);
    tx.commit();
}
bool ReadingStore::updateDevice(const common::Device& d) {
    return change(m_database, "UPDATE devices SET name=?2,connection=?3,fault=?4,last_status=?5,service_state=?6 WHERE device_id=?1",
                  d.device_id, d.name, d.connection, d.fault, d.last_status, d.service_state) != 0;
}
std::optional<common::Device> ReadingStore::updateDeviceName(
    const std::string& id, const std::string& name, const std::optional<std::string>& key) {
    std::optional<std::pair<std::string, std::string>> credential;
    if (key) {
        validateDeviceKey(*key);
        const auto salt = randomDeviceKeySalt();
        credential = std::pair{toHex(salt), hashDeviceKey(*key, salt)};
    }
    DatabaseLock lock(m_database);
    Transaction tx(m_database);
    auto device = one(m_database, "UPDATE devices SET name=?2 WHERE device_id=?1 "
                      "RETURNING device_id,name,connection,fault,last_status,service_state",
                      readDevice, id, name);
    if (device && credential) {
        change(m_database, "INSERT INTO device_credentials VALUES (?1,?2,?3) "
                           "ON CONFLICT(device_id) DO UPDATE SET key_salt=excluded.key_salt,"
                           "key_hash=excluded.key_hash",
               id, credential->first, credential->second);
    }
    tx.commit();
    return device;
}
bool ReadingStore::verifyDeviceKey(const std::string& id, const std::string& key) const {
    if (key.size() < device_key_min_length || key.size() > device_key_max_length ||
        key.find('\0') != std::string::npos) {
        return false;
    }
    std::optional<std::pair<std::string, std::string>> credential;
    {
        DatabaseLock lock(m_database);
        credential = one(m_database,
            "SELECT key_salt,key_hash FROM device_credentials WHERE device_id=?1",
            [](Statement& s) { return std::pair{s.text(0), s.text(1)}; }, id);
    }
    if (!credential) return false;
    std::array<unsigned char, 16> salt{};
    if (credential->first.size() != salt.size() * 2) return false;
    const auto hexValue = [](char value) -> int {
        if (value >= '0' && value <= '9') return value - '0';
        if (value >= 'a' && value <= 'f') return value - 'a' + 10;
        if (value >= 'A' && value <= 'F') return value - 'A' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < salt.size(); ++i) {
        const auto high = hexValue(credential->first[i * 2]);
        const auto low = hexValue(credential->first[i * 2 + 1]);
        if (high < 0 || low < 0) return false;
        salt[i] = static_cast<unsigned char>((high << 4) | low);
    }
    const auto candidate = hashDeviceKey(key, salt);
    return credential->second.size() == candidate.size() &&
        CRYPTO_memcmp(credential->second.data(), candidate.data(), candidate.size()) == 0;
}
bool ReadingStore::deleteDevice(const std::string& id) {
    return change(m_database, "DELETE FROM devices WHERE device_id=?1", id) != 0;
}
std::optional<common::Device> ReadingStore::findDevice(const std::string& id) const {
    return one(m_database, "SELECT device_id,name,connection,fault,last_status,service_state FROM devices WHERE device_id=?1",
               readDevice, id);
}
std::vector<common::Device> ReadingStore::listDevices() const {
    return many(m_database, "SELECT device_id,name,connection,fault,last_status,service_state FROM devices ORDER BY device_id",
                readDevice);
}

void ReadingStore::createFlavor(const common::Flavor& f) {
    change(m_database, "INSERT INTO flavors VALUES (?1,?2,?3)", f.flavor_id, f.name, f.is_active);
}
bool ReadingStore::updateFlavor(const common::Flavor& f) {
    DatabaseLock lock(m_database);
    Transaction tx(m_database);
    if (!findFlavor(f.flavor_id)) {
        tx.commit();
        return false;
    }
    if (!f.is_active) {
        const auto blocked = one(m_database,
            "SELECT COUNT(*) FROM modules m WHERE m.capsule_id=?1 AND "
            "(m.stock_state!='confirmed' OR m.weight_grams IS NULL OR m.weight_grams>0)",
            [](Statement& s) { return s.integer(0); }, f.flavor_id);
        if (!blocked) throw PersistenceError(SQLITE_ERROR, "Cannot check flavor stock");
        if (*blocked != 0) throw std::invalid_argument("Cannot deactivate a flavor with stock or uncertain inventory");
    }
    const int changed = change(m_database, "UPDATE flavors SET name=?2,is_active=?3 WHERE flavor_id=?1",
                               f.flavor_id, f.name, f.is_active);
    tx.commit();
    return changed != 0;
}
bool ReadingStore::deleteFlavor(const std::string& id) {
    return change(m_database, "DELETE FROM flavors WHERE flavor_id=?1", id) != 0;
}
std::optional<common::Flavor> ReadingStore::findFlavor(const std::string& id) const {
    return one(m_database, "SELECT flavor_id,name,is_active FROM flavors WHERE flavor_id=?1", readFlavor, id);
}
std::vector<common::Flavor> ReadingStore::listFlavors() const {
    return many(m_database, "SELECT flavor_id,name,is_active FROM flavors ORDER BY flavor_id", readFlavor);
}

void ReadingStore::createModule(const common::Module& m) {
    validateModule(m_database, m);
    change(m_database, "INSERT INTO modules VALUES (?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13)",
           m.module_id, m.capsule_id, m.lowstock_threshold, m.unit_weight, m.sensor_tolerance,
           m.verification_interval_seconds, m.retry_limit, m.weight_grams, m.weight_observed_at,
           m.stock_state, m.state, m.fault, m.last_status);
}
bool ReadingStore::createAttachedModule(const std::string& device_id, const common::Module& module) {
    DatabaseLock lock(m_database);
    Transaction tx(m_database);
    if (!findDevice(device_id)) {
        tx.commit();
        return false;
    }
    const auto flavor = findFlavor(module.capsule_id);
    if (!flavor || !flavor->is_active) throw std::domain_error("flavor_not_active");
    createModule(module);
    attachModule(device_id, module.module_id);
    tx.commit();
    return true;
}

std::optional<common::Module> ReadingStore::assignModuleFlavor(
    const std::string& device_id, const std::string& module_id, const std::string& flavor_id) {
    DatabaseLock lock(m_database);
    Transaction tx(m_database);
    const auto modules = listModules(device_id);
    const auto it = std::find_if(modules.begin(), modules.end(), [&](const common::Module& module) {
        return module.module_id == module_id;
    });
    if (it == modules.end()) {
        tx.commit();
        return std::nullopt;
    }
    const auto flavor = findFlavor(flavor_id);
    if (!flavor || !flavor->is_active) throw std::domain_error("flavor_not_active");
    if (it->capsule_id != flavor_id) {
        change(m_database, "UPDATE modules SET capsule_id=?2,stock_state='uncertain' WHERE module_id=?1",
               module_id, flavor_id);
    }
    auto result = findModule(module_id);
    tx.commit();
    return result;
}
bool ReadingStore::updateModule(const common::Module& m) {
    validateModule(m_database, m);
    Transaction tx(m_database);
    const auto previous = findModule(m.module_id);
    if (!previous) {
        tx.commit();
        return false;
    }
    const bool flavor_changed = previous->capsule_id != m.capsule_id;
    if (previous->weight_observed_at) {
        if (!m.weight_observed_at) throw std::invalid_argument("Cannot discard an existing weight observation");
        const auto ordered = one(m_database,
            "SELECT julianday(?1) IS NOT NULL AND julianday(?2) IS NOT NULL "
            "AND julianday(?1)>=julianday(?2)",
            [](Statement& s) { return s.integer(0); }, *m.weight_observed_at, *previous->weight_observed_at);
        if (!ordered || !*ordered) throw std::invalid_argument("Weight observation is invalid or older than current stock");
        const auto same_time = one(m_database, "SELECT julianday(?1)=julianday(?2)",
                                   [](Statement& s) { return s.integer(0); },
                                   *m.weight_observed_at, *previous->weight_observed_at);
        if (same_time && *same_time && m.weight_grams != previous->weight_grams) {
            throw std::invalid_argument("Weight differs from the existing observation at the same time");
        }
    }
    if (!flavor_changed && m.stock_state == "confirmed") {
        if (!m.weight_observed_at) throw std::invalid_argument("Confirmed stock requires an observation");
        const auto fresh = one(m_database,
            "SELECT NOT EXISTS (SELECT 1 FROM device_events WHERE module_id=?1 "
            "AND event_type IN ('dispenseSucceeded','dispenseFailed','refillConfirmed','faultRaised','faultCleared') "
            "AND (julianday(timestamp) IS NULL OR julianday(?2)<=julianday(timestamp)))",
            [](Statement& s) { return s.integer(0); }, m.module_id, *m.weight_observed_at);
        if (!fresh || !*fresh) throw std::invalid_argument("Weight observation predates a relevant device event");
    }
    const int changed = change(m_database,
        "UPDATE modules SET capsule_id=?2,lowstock_threshold=?3,unit_weight=?4,sensor_tolerance=?5,"
        "verification_interval_seconds=?6,retry_limit=?7,weight_grams=?8,weight_observed_at=?9,"
        "stock_state=?10,state=?11,fault=?12,last_status=?13 WHERE module_id=?1",
        m.module_id, m.capsule_id, m.lowstock_threshold, m.unit_weight, m.sensor_tolerance,
        m.verification_interval_seconds, m.retry_limit, m.weight_grams, m.weight_observed_at,
        flavor_changed ? "uncertain" : m.stock_state, m.state, m.fault, m.last_status);
    tx.commit();
    return changed != 0;
}
std::optional<common::Module> ReadingStore::updateModuleThresholds(
    const std::string& device_id, const std::string& module_id, std::int64_t lowstock_threshold,
    double sensor_tolerance, std::int64_t verification_interval_seconds) {
    if (lowstock_threshold < 0 || !std::isfinite(sensor_tolerance) || sensor_tolerance < 0 ||
        verification_interval_seconds < 1) {
        throw std::invalid_argument("Invalid module thresholds");
    }
    return one(m_database, "UPDATE modules SET lowstock_threshold=?3,sensor_tolerance=?4,"
               "verification_interval_seconds=?5 WHERE module_id=?2 AND EXISTS "
               "(SELECT 1 FROM device_modules WHERE device_id=?1 AND module_id=?2) "
               "RETURNING module_id,capsule_id,lowstock_threshold,unit_weight,sensor_tolerance,"
               "verification_interval_seconds,retry_limit,weight_grams,weight_observed_at,stock_state,"
               "state,fault,last_status",
               readModule, device_id, module_id, lowstock_threshold, sensor_tolerance,
               verification_interval_seconds);
}
bool ReadingStore::deleteModule(const std::string& id) {
    return change(m_database, "DELETE FROM modules WHERE module_id=?1", id) != 0;
}
std::optional<common::Module> ReadingStore::findModule(const std::string& id) const {
    return one(m_database, "SELECT module_id,capsule_id,lowstock_threshold,unit_weight,sensor_tolerance,"
               "verification_interval_seconds,retry_limit,weight_grams,weight_observed_at,stock_state,state,fault,last_status "
               "FROM modules WHERE module_id=?1", readModule, id);
}
std::vector<common::Module> ReadingStore::listModules(const std::string& id) const {
    return many(m_database, "SELECT m.module_id,m.capsule_id,m.lowstock_threshold,m.unit_weight,m.sensor_tolerance,"
                "m.verification_interval_seconds,m.retry_limit,m.weight_grams,m.weight_observed_at,m.stock_state,"
                "m.state,m.fault,m.last_status FROM modules m JOIN device_modules dm ON dm.module_id=m.module_id "
                "WHERE dm.device_id=?1 ORDER BY m.module_id", readModule, id);
}
void ReadingStore::attachModule(const std::string& device_id, const std::string& module_id) {
    change(m_database, "INSERT INTO device_modules VALUES (?1,?2)", device_id, module_id);
}
bool ReadingStore::detachModule(const std::string& device_id, const std::string& module_id) {
    return change(m_database, "DELETE FROM device_modules WHERE device_id=?1 AND module_id=?2", device_id, module_id) != 0;
}

ReadingStore::EventResult ReadingStore::recordEvent(const common::DeviceEvent& e) {
    DatabaseLock lock(m_database);
    Transaction tx(m_database);
    if (const auto existing = findEvent(e.event_id)) {
        if (*existing != e) throw std::invalid_argument("Event ID is already used by different data");
        tx.commit();
        return EventResult::Duplicate;
    }
    const auto valid_time = one(m_database, "SELECT julianday(?1) IS NOT NULL",
                                [](Statement& s) { return s.integer(0); }, e.timestamp);
    if (!valid_time || !*valid_time) throw std::invalid_argument("Invalid event timestamp");
    const auto flavor = one(m_database,
        "SELECT m.capsule_id FROM modules m JOIN device_modules dm ON dm.module_id=m.module_id "
        "WHERE dm.device_id=?1 AND m.module_id=?2",
        [](Statement& s) { return s.text(0); }, e.device_id, e.module_id);
    if (!flavor || *flavor != e.flavor_id) {
        throw std::invalid_argument("Event does not match the device module's flavor");
    }
    const auto weight_observation = one(m_database,
        "SELECT weight_observed_at FROM modules WHERE module_id=?1",
        [](Statement& s) { return s.optionalText(0); }, e.module_id);
    if (!weight_observation) throw std::invalid_argument("Event references an unknown module");
    const auto can_invalidate_weight = one(m_database,
        "SELECT ?2 IS NULL OR julianday(?1)>=julianday(?2)",
        [](Statement& s) { return s.integer(0); }, e.timestamp, *weight_observation);
    if (!can_invalidate_weight) throw PersistenceError(SQLITE_ERROR, "Cannot compare event and status timestamps");
    const bool newer_than_status = *can_invalidate_weight;
    const bool success = e.event_type == common::EventType::DispenseSucceeded;
    const bool failure = e.event_type == common::EventType::DispenseFailed;
    const bool refill = e.event_type == common::EventType::RefillConfirmed;
    if (e.card_identifier) {
        throw std::invalid_argument("Card identifiers must be resolved by the device service");
    }
    if (success || failure) {
        if (!e.user_id) throw std::invalid_argument("Dispense outcome requires a resolved user");
        if (!findUser(*e.user_id)) throw std::invalid_argument("Dispense outcome references an unknown user");
        if (success && change(m_database,
                "UPDATE users SET capsule_budget=MAX(0,capsule_budget-1) WHERE id=?1", *e.user_id) != 1)
            throw PersistenceError(SQLITE_ERROR, "Could not update dispense accounting");
    } else if (e.user_id) {
        throw std::invalid_argument("Only dispense outcomes may be associated with a user");
    }
    change(m_database, "INSERT INTO device_events VALUES (?1,?2,?3,?4,?5,?6,?7,?8,?9)",
           e.event_id, e.device_id, e.module_id, common::to_string(e.event_type), e.timestamp,
           e.user_id, e.flavor_id, e.quantity, e.fault);

    const auto reconcile_warning = [&](const std::string& type, bool active, const std::string& message) {
        const auto warning_id = "system-" + e.module_id + "-" + type;
        auto warning = findWarning(warning_id);
        if (!warning && !active) return;
        if (warning) {
            const auto newer = one(m_database,
                "SELECT julianday(?1)>julianday(?2)",
                [](Statement& s) { return s.integer(0); }, e.timestamp, warning->updated_at);
            if (!newer || !*newer) return;
            warning->status = active ? "active" : "resolved";
            warning->updated_at = e.timestamp;
            if (active) warning->message = message;
            saveWarning(*warning);
        } else {
            saveWarning({warning_id, e.device_id, e.module_id, type, "active", message,
                         e.timestamp, e.timestamp});
        }
    };

    if ((success || failure || refill) && newer_than_status) {
        change(m_database, "UPDATE modules SET stock_state='uncertain' WHERE module_id=?1", e.module_id);
    } else if (e.event_type == common::EventType::FaultRaised) {
        if (newer_than_status) {
            change(m_database, "UPDATE modules SET stock_state='uncertain',state='fault',fault=?2 WHERE module_id=?1",
                   e.module_id, e.fault);
        }
        reconcile_warning("FAULT", true, e.fault ? "Device fault: " + *e.fault : "Device reported a fault");
    } else if (e.event_type == common::EventType::FaultCleared) {
        if (newer_than_status) {
            change(m_database, "UPDATE modules SET stock_state='uncertain',state='unknown',fault=NULL WHERE module_id=?1",
                   e.module_id);
        }
        reconcile_warning("FAULT", false, "");
    }
    if (failure && e.fault) {
        reconcile_warning("FAULT", true, "Device fault: " + *e.fault);
    }
    tx.commit();
    return EventResult::Applied;
}
std::optional<common::DeviceEvent> ReadingStore::findEvent(const std::string& id) const {
    return one(m_database, "SELECT event_id,device_id,module_id,event_type,timestamp,user_id,"
               "flavor_id,quantity,fault FROM device_events WHERE event_id=?1", readEvent, id);
}
std::vector<common::DeviceEvent> ReadingStore::listEvents(const std::string& device_id) const {
    return many(m_database, "SELECT event_id,device_id,module_id,event_type,timestamp,user_id,"
                "flavor_id,quantity,fault FROM device_events WHERE device_id=?1 ORDER BY timestamp,event_id",
                readEvent, device_id);
}

ReadingStore::StatusResult ReadingStore::recordModuleStatus(const common::ModuleStatus& status) {
    DatabaseLock lock(m_database);
    if (!std::isfinite(status.weight_grams) || status.weight_grams < 0 ||
        (status.state != "idle" && status.state != "dispensing" && status.state != "fault") ||
        ((status.state == "fault") != status.fault.has_value())) {
        throw std::invalid_argument("Invalid module status");
    }
    const auto valid_time = one(m_database, "SELECT julianday(?1) IS NOT NULL",
                                [](Statement& s) { return s.integer(0); }, status.timestamp);
    if (!valid_time || !*valid_time) throw std::invalid_argument("Invalid module status timestamp");

    Transaction tx(m_database);
    const auto module = one(m_database,
        "SELECT m.module_id,m.capsule_id,m.lowstock_threshold,m.unit_weight,m.sensor_tolerance,"
        "m.verification_interval_seconds,m.retry_limit,m.weight_grams,m.weight_observed_at,m.stock_state,"
        "m.state,m.fault,m.last_status FROM modules m JOIN device_modules dm ON dm.module_id=m.module_id "
        "WHERE dm.device_id=?1 AND m.module_id=?2",
        readModule, status.device_id, status.module_id);
    if (!module || module->capsule_id != status.flavor_id) {
        throw std::invalid_argument("Module status does not match a registered device module");
    }

    const auto is_newer = one(m_database,
        "SELECT ?2 IS NULL OR julianday(?1)>julianday(?2)",
        [](Statement& s) { return s.integer(0); }, status.timestamp, module->weight_observed_at);
    if (!is_newer || !*is_newer) {
        tx.commit();
        return StatusResult::Stale;
    }
    const auto follows_events = one(m_database,
        "SELECT NOT EXISTS (SELECT 1 FROM device_events WHERE module_id=?1 "
        "AND (julianday(timestamp) IS NULL OR julianday(timestamp)>=julianday(?2)))",
        [](Statement& s) { return s.integer(0); }, status.module_id, status.timestamp);
    if (!follows_events || !*follows_events) {
        tx.commit();
        return StatusResult::Stale;
    }

    change(m_database, "UPDATE modules SET weight_grams=?2,weight_observed_at=?3,stock_state='confirmed',"
           "state=?4,fault=?5,last_status=?3 WHERE module_id=?1",
           status.module_id, status.weight_grams, status.timestamp, status.state, status.fault);
    change(m_database,
           "UPDATE devices SET last_status=CASE WHEN last_status IS NULL OR "
           "julianday(?2)>julianday(last_status) THEN ?2 ELSE last_status END WHERE device_id=?1",
           status.device_id, status.timestamp);

    const double estimated = std::floor(std::max(0.0, status.weight_grams - module->sensor_tolerance) /
                                        module->unit_weight);
    const auto count = estimated >= static_cast<double>(std::numeric_limits<std::int64_t>::max())
        ? std::numeric_limits<std::int64_t>::max()
        : static_cast<std::int64_t>(estimated);
    const bool low_stock = count <= module->lowstock_threshold;
    const std::string warning_id = "system-" + status.module_id + "-LOW_STOCK";
    auto warning = findWarning(warning_id);
    if (warning || low_stock) {
        const std::string message = "Low stock: " + std::to_string(count) +
            " capsules (threshold " + std::to_string(module->lowstock_threshold) + ")";
        if (warning) {
            warning->status = low_stock ? "active" : "resolved";
            warning->updated_at = status.timestamp;
            if (low_stock) warning->message = message;
            saveWarning(*warning);
        } else {
            saveWarning({warning_id, status.device_id, status.module_id, "LOW_STOCK",
                         "active", message, status.timestamp, status.timestamp});
        }
    }
    tx.commit();
    return StatusResult::Applied;
}

ReadingStore::StatusResult ReadingStore::recordMainStatus(const common::MainStatus& status) {
    DatabaseLock lock(m_database);
    if ((status.connection != "primary" && status.connection != "fallback" && status.connection != "offline") ||
        status.fault.empty() || status.fault.find('\0') != std::string::npos) {
        throw std::invalid_argument("Invalid main status");
    }
    const auto valid = one(m_database, "SELECT julianday(?1) IS NOT NULL",
                           [](Statement& s) { return s.integer(0); }, status.timestamp);
    if (!valid || !*valid) throw std::invalid_argument("Invalid main status timestamp");
    Transaction tx(m_database);
    const auto device = findDevice(status.device_id);
    if (!device) throw std::invalid_argument("Unknown device");
    const int changed = change(m_database,
        "UPDATE devices SET connection=?2,fault=?3,last_status=?4,service_state=?5 "
        "WHERE device_id=?1 AND (last_status IS NULL OR julianday(?4)>julianday(last_status))",
        status.device_id, status.connection,
        status.fault == "none" ? std::optional<std::string>{} : status.fault,
        status.timestamp, std::string(status.fault == "none" ? "enabled" : "disabled"));
    tx.commit();
    return changed ? StatusResult::Applied : StatusResult::Stale;
}

void ReadingStore::saveWarning(const common::Warning& w) {
    const int changed = change(m_database, "INSERT INTO warnings VALUES (?1,?2,?3,?4,?5,?6,?7,?8) "
        "ON CONFLICT(warning_id) DO UPDATE SET status=excluded.status,message=excluded.message,"
        "updated_at=excluded.updated_at WHERE warnings.device_id=excluded.device_id "
        "AND warnings.module_id IS excluded.module_id AND warnings.type=excluded.type "
        "AND warnings.created_at=excluded.created_at",
        w.warning_id, w.device_id, w.module_id, w.type, w.status, w.message, w.created_at, w.updated_at);
    if (!changed) throw std::invalid_argument("Warning ID is already used by different data");
}
std::optional<common::Warning> ReadingStore::findWarning(const std::string& id) const {
    return one(m_database, "SELECT warning_id,device_id,module_id,type,status,message,created_at,updated_at "
               "FROM warnings WHERE warning_id=?1", readWarning, id);
}
std::vector<common::Warning> ReadingStore::listWarnings(const std::string& id) const {
    return many(m_database, "SELECT warning_id,device_id,module_id,type,status,message,created_at,updated_at "
                "FROM warnings WHERE device_id=?1 ORDER BY created_at,warning_id", readWarning, id);
}
std::vector<WarningTransition> ReadingStore::listWarningTransitions(const std::string& id) const {
    return many(m_database, "SELECT id,warning_id,device_id,module_id,type,status,message,timestamp "
                "FROM warning_transitions WHERE device_id=?1 ORDER BY julianday(timestamp),id",
                readWarningTransition, id);
}
void ReadingStore::recordAdminAction(const common::AdminAction& a) {
    change(m_database, "INSERT INTO admin_actions VALUES (?1,?2,?3,?4,?5,?6)",
           a.action_id, a.admin_id, a.action, a.target_type, a.target_id, a.timestamp);
}
std::vector<common::AdminAction> ReadingStore::listAdminActions() const {
    return many(m_database, "SELECT action_id,admin_id,action,target_type,target_id,timestamp "
                "FROM admin_actions ORDER BY timestamp,action_id", readAdminAction);
}
