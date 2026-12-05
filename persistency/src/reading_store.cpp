#include "reading_store.h"
#include "schema.h"

#include <sqlite3.h>

#include <cmath>
#include <exception>
#include <memory>
#include <string_view>
#include <utility>

namespace {

[[noreturn]] void database_error(sqlite3* database, const char* operation) {
    throw PersistenceError(sqlite3_extended_errcode(database),
                           std::string(operation) + ": " + sqlite3_errmsg(database));
}

void execute_sql(sqlite3* database, const char* sql) {
    if (sqlite3_exec(database, sql, nullptr, nullptr, nullptr) != SQLITE_OK) {
        database_error(database, "Execute SQL");
    }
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
    if (statement.step()) throw PersistenceError(SQLITE_MISUSE, "Unexpected result from update");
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
common::DispenseRequest readRequest(Statement& s) {
    return {s.text(0), s.text(1), s.text(2), s.text(3), s.text(4), s.text(5), s.text(6)};
}
common::DeviceEvent readEvent(Statement& s) {
    return {s.text(0), s.text(1), s.text(2), common::event_type_from_string(s.text(3)),
            s.text(4), s.optionalText(5), s.optionalText(6), s.text(7), s.integer(8),
            s.optionalText(9)};
}
common::Warning readWarning(Statement& s) {
    return {s.text(0), s.text(1), s.optionalText(2), s.text(3), s.text(4), s.text(5),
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
        const auto version = one(m_database, "PRAGMA user_version",
                                 [](Statement& s) { return s.integer(0); });
        if (!version) throw PersistenceError(SQLITE_ERROR, "Cannot read schema version");
        if (*version == 0) {
            const auto tables = one(m_database,
                "SELECT COUNT(*) FROM sqlite_schema WHERE type='table' AND name NOT LIKE 'sqlite_%'",
                [](Statement& s) { return s.integer(0); });
            if (!tables || *tables != 0) {
                throw PersistenceError(SQLITE_SCHEMA, "Cannot initialize an existing unversioned database");
            }
            execute_sql(m_database, dispenser_schema);
            execute_sql(m_database, "PRAGMA user_version=1");
        } else if (*version != 1) {
            throw PersistenceError(SQLITE_SCHEMA, "Unsupported database schema version");
        }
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
    Transaction tx(m_database);
    execute_sql(m_database,
        "DELETE FROM device_events;"
        "DELETE FROM warnings;"
        "DELETE FROM admin_actions;"
        "DELETE FROM dispense_requests;"
        "DELETE FROM device_modules;"
        "DELETE FROM modules;"
        "DELETE FROM flavors;"
        "DELETE FROM devices;"
        "DELETE FROM users;");

    createUser({"demo-admin", "Demo Admin", "DEMO-ADMIN-CARD", 10, true});
    createUser({"demo-user", "Demo User", "DEMO-USER-CARD", 10, false});
    createDevice({"demo-dispenser", "Demo Dispenser"});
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
    Transaction tx(m_database);
    const int changed = change(m_database,
        "UPDATE users SET name=?2,nfc_key=?3,capsule_budget=?4,is_admin=?5,is_active=?6 "
        "WHERE id=?1 AND ?4 >= (SELECT COUNT(*) FROM dispense_requests WHERE user_id=?1 AND status='pending')",
        u.id, u.name, u.nfc_key, u.capsule_budget, u.is_admin, u.is_active);
    if (!changed && findUser(u.id)) {
        throw std::invalid_argument("Budget cannot be lower than pending reservations");
    }
    tx.commit();
    return changed != 0;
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
        "UPDATE users SET capsule_budget=?2 WHERE id=?1 AND ?2 >= "
        "(SELECT COUNT(*) FROM dispense_requests WHERE user_id=?1 AND status='pending') "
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
bool ReadingStore::updateDevice(const common::Device& d) {
    return change(m_database, "UPDATE devices SET name=?2,connection=?3,fault=?4,last_status=?5,service_state=?6 WHERE device_id=?1",
                  d.device_id, d.name, d.connection, d.fault, d.last_status, d.service_state) != 0;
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
    Transaction tx(m_database);
    if (!findFlavor(f.flavor_id)) {
        tx.commit();
        return false;
    }
    if (!f.is_active) {
        const auto blocked = one(m_database,
            "SELECT COUNT(*) FROM modules m WHERE m.capsule_id=?1 AND "
            "(m.stock_state!='confirmed' OR m.weight_grams IS NULL OR m.weight_grams>0 OR "
            "EXISTS (SELECT 1 FROM dispense_requests r WHERE r.module_id=m.module_id AND r.status='pending'))",
            [](Statement& s) { return s.integer(0); }, f.flavor_id);
        if (!blocked) throw PersistenceError(SQLITE_ERROR, "Cannot check flavor stock");
        if (*blocked != 0) throw std::invalid_argument("Cannot deactivate a flavor with stock or pending requests");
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
bool ReadingStore::updateModule(const common::Module& m) {
    validateModule(m_database, m);
    Transaction tx(m_database);
    const auto previous = findModule(m.module_id);
    if (!previous) {
        tx.commit();
        return false;
    }
    if (previous->capsule_id != m.capsule_id) {
        const auto pending = one(m_database,
            "SELECT COUNT(*) FROM dispense_requests WHERE module_id=?1 AND status='pending'",
            [](Statement& s) { return s.integer(0); }, m.module_id);
        if (!pending) throw PersistenceError(SQLITE_ERROR, "Cannot count module requests");
        if (previous->stock_state != "confirmed" || !previous->weight_grams ||
            *previous->weight_grams != 0 || *pending != 0) {
            throw std::invalid_argument("Cannot change flavor while stock is nonempty, uncertain or reserved");
        }
        if (m.stock_state == "confirmed") {
            throw std::invalid_argument("A changed flavor needs a new stock observation");
        }
    }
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
    if (m.stock_state == "confirmed") {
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
        m.stock_state, m.state, m.fault, m.last_status);
    tx.commit();
    return changed != 0;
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

ReadingStore::RequestResult ReadingStore::registerRequest(const common::DispenseRequest& r) {
    if (r.status != "pending") throw std::invalid_argument("New requests must be pending");
    const auto valid_time = one(m_database, "SELECT julianday(?1) IS NOT NULL",
                                [](Statement& s) { return s.integer(0); }, r.requested_at);
    if (!valid_time || !*valid_time) throw std::invalid_argument("Invalid request timestamp");
    Transaction tx(m_database);
    if (auto existing = findRequest(r.request_id)) {
        existing->status = "pending";
        if (*existing != r) throw std::invalid_argument("Request ID is already used by different data");
        tx.commit();
        return RequestResult::Duplicate;
    }
    const auto user = findUser(r.user_id);
    if (!user || !user->is_active) throw std::invalid_argument("Unknown or inactive user");
    const auto module = one(m_database,
        "SELECT m.capsule_id FROM modules m JOIN device_modules dm ON dm.module_id=m.module_id "
        "JOIN devices d ON d.device_id=dm.device_id JOIN flavors f ON f.flavor_id=m.capsule_id "
        "WHERE dm.device_id=?1 AND m.module_id=?2 AND d.service_state='enabled' AND f.is_active=1 "
        "AND m.stock_state='confirmed' AND m.state='idle' AND m.weight_grams>=m.unit_weight",
        [](Statement& s) { return s.text(0); }, r.device_id, r.module_id);
    if (!module || *module != r.flavor_id) {
        throw std::invalid_argument("Device or flavor unavailable, mismatched, or stock not confirmed");
    }
    const auto reservations = one(m_database,
        "SELECT COUNT(*) FROM dispense_requests WHERE user_id=?1 AND status='pending'",
        [](Statement& s) { return s.integer(0); }, r.user_id);
    if (!reservations) throw PersistenceError(SQLITE_ERROR, "Cannot count budget reservations");
    if (user->capsule_budget <= *reservations) {
        tx.commit();
        return RequestResult::InsufficientBudget;
    }
    const auto busy = one(m_database,
        "SELECT COUNT(*) FROM dispense_requests WHERE module_id=?1 AND status='pending'",
        [](Statement& s) { return s.integer(0); }, r.module_id);
    if (!busy) throw PersistenceError(SQLITE_ERROR, "Cannot count module requests");
    if (*busy != 0) {
        tx.commit();
        return RequestResult::ModuleBusy;
    }
    change(m_database, "INSERT INTO dispense_requests VALUES (?1,?2,?3,?4,?5,?6,?7)",
           r.request_id, r.device_id, r.module_id, r.flavor_id, r.user_id, r.requested_at, r.status);
    tx.commit();
    return RequestResult::Registered;
}
std::optional<common::DispenseRequest> ReadingStore::findRequest(const std::string& id) const {
    return one(m_database, "SELECT request_id,device_id,module_id,flavor_id,user_id,requested_at,status "
               "FROM dispense_requests WHERE request_id=?1", readRequest, id);
}
std::vector<common::DispenseRequest> ReadingStore::listRequests(const std::string& device_id) const {
    return many(m_database, "SELECT request_id,device_id,module_id,flavor_id,user_id,requested_at,status "
                "FROM dispense_requests WHERE device_id=?1 ORDER BY requested_at,request_id", readRequest, device_id);
}
bool ReadingStore::cancelRequest(const std::string& id) {
    return change(m_database, "UPDATE dispense_requests SET status='cancelled' WHERE request_id=?1 AND status='pending'", id) != 0;
}

ReadingStore::EventResult ReadingStore::recordEvent(const common::DeviceEvent& e) {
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
    const bool success = e.event_type == common::EventType::DispenseSucceeded;
    const bool failure = e.event_type == common::EventType::DispenseFailed;
    if (success || failure) {
        if (!e.request_id || !e.user_id) throw std::invalid_argument("Dispense outcome requires a request and user");
        const auto request = findRequest(*e.request_id);
        if (!request || request->status != "pending" || request->user_id != *e.user_id ||
            request->device_id != e.device_id || request->module_id != e.module_id ||
            request->flavor_id != e.flavor_id) {
            throw std::invalid_argument("Dispense outcome does not match a pending request");
        }
        if (success && change(m_database, "UPDATE users SET capsule_budget=capsule_budget-1 "
                              "WHERE id=?1 AND capsule_budget>=1", *e.user_id) != 1) {
            throw std::invalid_argument("Insufficient budget for dispense outcome");
        }
        change(m_database, "UPDATE dispense_requests SET status=?2 WHERE request_id=?1",
               *e.request_id, std::string_view(success ? "succeeded" : "failed"));
        if (failure) change(m_database, "UPDATE devices SET service_state='disabled' WHERE device_id=?1", e.device_id);
    }
    change(m_database, "INSERT INTO device_events VALUES (?1,?2,?3,?4,?5,?6,?7,?8,?9,?10)",
           e.event_id, e.device_id, e.module_id, common::to_string(e.event_type), e.timestamp,
           e.request_id, e.user_id, e.flavor_id, e.quantity, e.fault);
    if (success || failure || e.event_type == common::EventType::RefillConfirmed) {
        change(m_database, "UPDATE modules SET stock_state='uncertain' WHERE module_id=?1", e.module_id);
    } else if (e.event_type == common::EventType::FaultRaised) {
        change(m_database, "UPDATE modules SET stock_state='uncertain',state='fault',fault=?2 WHERE module_id=?1",
               e.module_id, e.fault);
    } else if (e.event_type == common::EventType::FaultCleared) {
        change(m_database, "UPDATE modules SET stock_state='uncertain',state='unknown',fault=NULL WHERE module_id=?1",
               e.module_id);
    }
    tx.commit();
    return EventResult::Applied;
}
std::optional<common::DeviceEvent> ReadingStore::findEvent(const std::string& id) const {
    return one(m_database, "SELECT event_id,device_id,module_id,event_type,timestamp,request_id,user_id,"
               "flavor_id,quantity,fault FROM device_events WHERE event_id=?1", readEvent, id);
}
std::vector<common::DeviceEvent> ReadingStore::listEvents(const std::string& device_id) const {
    return many(m_database, "SELECT event_id,device_id,module_id,event_type,timestamp,request_id,user_id,"
                "flavor_id,quantity,fault FROM device_events WHERE device_id=?1 ORDER BY timestamp,event_id",
                readEvent, device_id);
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
void ReadingStore::recordAdminAction(const common::AdminAction& a) {
    change(m_database, "INSERT INTO admin_actions VALUES (?1,?2,?3,?4,?5,?6)",
           a.action_id, a.admin_id, a.action, a.target_type, a.target_id, a.timestamp);
}
std::vector<common::AdminAction> ReadingStore::listAdminActions() const {
    return many(m_database, "SELECT action_id,admin_id,action,target_type,target_id,timestamp "
                "FROM admin_actions ORDER BY timestamp,action_id", readAdminAction);
}
