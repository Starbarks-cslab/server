PRAGMA foreign_keys = ON;
PRAGMA journal_mode = WAL;
PRAGMA synchronous = FULL;
PRAGMA busy_timeout = 5000;

CREATE TABLE IF NOT EXISTS users (
    id TEXT NOT NULL PRIMARY KEY,
    name TEXT NOT NULL,
    nfc_key TEXT NOT NULL UNIQUE,
    capsule_budget INTEGER NOT NULL CHECK (capsule_budget >= 0),
    is_admin INTEGER NOT NULL CHECK (is_admin IN (0, 1)),
    is_active INTEGER NOT NULL DEFAULT 1 CHECK (is_active IN (0, 1))
);

CREATE TABLE IF NOT EXISTS devices (
    device_id TEXT NOT NULL PRIMARY KEY,
    name TEXT NOT NULL,
    connection TEXT NOT NULL DEFAULT 'unknown' CHECK (connection IN ('unknown', 'primary', 'fallback', 'offline')),
    fault TEXT,
    last_status TEXT,
    service_state TEXT NOT NULL DEFAULT 'enabled' CHECK (service_state IN ('enabled', 'disabled'))
);

CREATE TABLE IF NOT EXISTS device_credentials (
    device_id TEXT NOT NULL PRIMARY KEY REFERENCES devices(device_id) ON DELETE CASCADE,
    key_salt TEXT NOT NULL,
    key_hash TEXT NOT NULL
);

CREATE TABLE IF NOT EXISTS flavors (
    flavor_id TEXT NOT NULL PRIMARY KEY,
    name TEXT NOT NULL,
    is_active INTEGER NOT NULL DEFAULT 1 CHECK (is_active IN (0, 1))
);

CREATE TABLE IF NOT EXISTS modules (
    module_id TEXT NOT NULL PRIMARY KEY,
    capsule_id TEXT NOT NULL REFERENCES flavors(flavor_id),
    lowstock_threshold INTEGER NOT NULL CHECK (lowstock_threshold >= 0),
    unit_weight REAL NOT NULL CHECK (unit_weight > 0),
    sensor_tolerance REAL NOT NULL CHECK (sensor_tolerance >= 0),
    verification_interval_seconds INTEGER NOT NULL CHECK (verification_interval_seconds > 0),
    retry_limit INTEGER NOT NULL CHECK (retry_limit >= 0),
    weight_grams REAL CHECK (weight_grams IS NULL OR weight_grams >= 0),
    weight_observed_at TEXT,
    stock_state TEXT NOT NULL DEFAULT 'unknown' CHECK (stock_state IN ('unknown', 'confirmed', 'uncertain')),
    state TEXT NOT NULL DEFAULT 'unknown' CHECK (state IN ('unknown', 'idle', 'dispensing', 'fault')),
    fault TEXT,
    last_status TEXT,
    CHECK ((weight_grams IS NULL) = (weight_observed_at IS NULL)),
    CHECK (stock_state != 'confirmed' OR weight_grams IS NOT NULL)
);

CREATE TABLE IF NOT EXISTS device_modules (
    device_id TEXT NOT NULL REFERENCES devices(device_id),
    module_id TEXT NOT NULL UNIQUE REFERENCES modules(module_id),
    PRIMARY KEY (device_id, module_id)
);

CREATE TABLE IF NOT EXISTS device_events (
    event_id TEXT NOT NULL PRIMARY KEY,
    device_id TEXT NOT NULL,
    module_id TEXT NOT NULL,
    event_type TEXT NOT NULL CHECK (event_type IN ('dispenseSucceeded', 'dispenseFailed', 'refillConfirmed', 'faultRaised', 'faultCleared')),
    timestamp TEXT NOT NULL,
    user_id TEXT REFERENCES users(id),
    flavor_id TEXT NOT NULL REFERENCES flavors(flavor_id),
    quantity INTEGER NOT NULL CHECK (quantity >= 0),
    fault TEXT,
    FOREIGN KEY (device_id, module_id) REFERENCES device_modules(device_id, module_id),
    CHECK (
        (event_type = 'dispenseSucceeded' AND user_id IS NOT NULL AND quantity = 1)
        OR (event_type = 'dispenseFailed' AND user_id IS NOT NULL AND quantity = 0)
        OR (event_type = 'refillConfirmed' AND user_id IS NULL AND quantity > 0)
        OR (event_type IN ('faultRaised', 'faultCleared') AND user_id IS NULL AND quantity = 0)
    )
);

CREATE INDEX IF NOT EXISTS device_events_by_device ON device_events(device_id, timestamp);

CREATE TABLE IF NOT EXISTS warnings (
    warning_id TEXT NOT NULL PRIMARY KEY,
    device_id TEXT NOT NULL REFERENCES devices(device_id),
    module_id TEXT,
    type TEXT NOT NULL,
    status TEXT NOT NULL CHECK (status IN ('active', 'resolved')),
    message TEXT NOT NULL,
    created_at TEXT NOT NULL,
    updated_at TEXT NOT NULL,
    FOREIGN KEY (device_id, module_id) REFERENCES device_modules(device_id, module_id)
);

CREATE INDEX IF NOT EXISTS warnings_by_device ON warnings(device_id, status);

CREATE TABLE IF NOT EXISTS warning_transitions (
    id INTEGER PRIMARY KEY,
    warning_id TEXT NOT NULL REFERENCES warnings(warning_id),
    device_id TEXT NOT NULL REFERENCES devices(device_id),
    module_id TEXT,
    type TEXT NOT NULL,
    status TEXT NOT NULL CHECK (status IN ('active', 'resolved')),
    message TEXT NOT NULL,
    timestamp TEXT NOT NULL
);

CREATE INDEX IF NOT EXISTS warning_transitions_by_device ON warning_transitions(device_id, timestamp);

CREATE TRIGGER IF NOT EXISTS warning_transition_insert AFTER INSERT ON warnings
BEGIN
    INSERT INTO warning_transitions(warning_id,device_id,module_id,type,status,message,timestamp)
    VALUES (NEW.warning_id,NEW.device_id,NEW.module_id,NEW.type,NEW.status,NEW.message,NEW.updated_at);
END;

CREATE TRIGGER IF NOT EXISTS warning_transition_update AFTER UPDATE OF status ON warnings
WHEN OLD.status != NEW.status
BEGIN
    INSERT INTO warning_transitions(warning_id,device_id,module_id,type,status,message,timestamp)
    VALUES (NEW.warning_id,NEW.device_id,NEW.module_id,NEW.type,NEW.status,NEW.message,NEW.updated_at);
END;

CREATE TABLE IF NOT EXISTS admin_actions (
    action_id TEXT NOT NULL PRIMARY KEY,
    admin_id TEXT NOT NULL REFERENCES users(id),
    action TEXT NOT NULL,
    target_type TEXT NOT NULL,
    target_id TEXT NOT NULL,
    timestamp TEXT NOT NULL
);
