PRAGMA foreign_keys = ON;

CREATE TABLE IF NOT EXISTS metadata (
    key TEXT PRIMARY KEY,
    value TEXT NOT NULL
);

INSERT OR IGNORE INTO metadata (key, value)
VALUES ('schema_version', '4');

CREATE TABLE IF NOT EXISTS samples (
    id INTEGER PRIMARY KEY,
    timestamp INTEGER NOT NULL,
    ac_online INTEGER NOT NULL CHECK (ac_online IN (0, 1)),
    capacity INTEGER NOT NULL CHECK (capacity >= 0 AND capacity <= 100),
    status TEXT NOT NULL,
    power_now_uw INTEGER,
    energy_now_uwh INTEGER,
    energy_full_uwh INTEGER,
    current_now_ua INTEGER,
    charge_now_uah INTEGER,
    charge_full_uah INTEGER,
    charge_rate_percent_per_hour INTEGER
);

CREATE INDEX IF NOT EXISTS idx_samples_timestamp
ON samples(timestamp);

CREATE TABLE IF NOT EXISTS unplug_events (
    id INTEGER PRIMARY KEY,
    timestamp INTEGER NOT NULL UNIQUE,
    weekday INTEGER NOT NULL CHECK (weekday >= 0 AND weekday <= 6),
    minute_of_day INTEGER NOT NULL CHECK (minute_of_day >= 0 AND minute_of_day <= 1439),
    capacity INTEGER NOT NULL CHECK (capacity >= 0 AND capacity <= 100)
);

CREATE INDEX IF NOT EXISTS idx_unplug_events_weekday
ON unplug_events(weekday);

CREATE INDEX IF NOT EXISTS idx_unplug_events_timestamp
ON unplug_events(timestamp);

CREATE INDEX IF NOT EXISTS idx_unplug_events_weekday_minute
ON unplug_events(weekday, minute_of_day);

CREATE TABLE IF NOT EXISTS ready_targets (
    id INTEGER PRIMARY KEY,
    created_at INTEGER NOT NULL,
    kind TEXT NOT NULL CHECK (kind IN ('weekly', 'cron')),
    weekday INTEGER NOT NULL DEFAULT -1 CHECK (weekday >= -1 AND weekday <= 6),
    minute_of_day INTEGER NOT NULL DEFAULT -1 CHECK (minute_of_day >= -1 AND minute_of_day <= 1439),
    cron_expr TEXT NOT NULL DEFAULT '',
    CHECK (
        (kind = 'weekly' AND weekday >= 0 AND minute_of_day >= 0 AND cron_expr = '') OR
        (kind = 'cron' AND weekday = -1 AND minute_of_day = -1 AND cron_expr <> '')
    ),
    UNIQUE(kind, weekday, minute_of_day, cron_expr)
);
