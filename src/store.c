#define _POSIX_C_SOURCE 200809L

#include "store.h"

#include "power.h"
#include "utils.h"

#include <errno.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static const char cp_schema_sql[] =
#include "schema_sql.h"
;

struct cp_store {
    sqlite3 *db;
};

static int begin_immediate(struct cp_store *store);
static int commit_transaction(struct cp_store *store);
static void rollback_transaction(struct cp_store *store);
static int schema_version(struct cp_store *store, int *version);

static int sqlite_rc(sqlite3 *db, int rc, const char *op)
{
    if (rc == SQLITE_OK || rc == SQLITE_DONE || rc == SQLITE_ROW) {
        return 0;
    }
    fprintf(stderr, "chargeplan: sqlite %s: %s\n", op, sqlite3_errmsg(db));
    errno = EIO;
    return -1;
}

static int store_open_flags(const struct cp_config *cfg, struct cp_store **store, int flags)
{
    struct cp_store *s;

    *store = NULL;
    s = calloc(1, sizeof(*s));
    if (!s) {
        return -1;
    }
    if (sqlite3_open_v2(cfg->db_path, &s->db, flags, NULL) != SQLITE_OK) {
        fprintf(stderr, "chargeplan: sqlite open %s: %s\n", cfg->db_path, sqlite3_errmsg(s->db));
        sqlite3_close(s->db);
        free(s);
        errno = EIO;
        return -1;
    }
    if (sqlite3_busy_timeout(s->db, 5000) != SQLITE_OK) {
        sqlite3_close(s->db);
        free(s);
        errno = EIO;
        return -1;
    }
    *store = s;
    return 0;
}

int cp_store_open(const struct cp_config *cfg, struct cp_store **store)
{
    char parent[512];

    if (cp_parent_dir(parent, sizeof(parent), cfg->db_path) != 0 ||
        cp_mkdir_p(parent) != 0) {
        return -1;
    }
    return store_open_flags(cfg, store, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
}

int cp_store_open_readonly(const struct cp_config *cfg, struct cp_store **store)
{
    int version = 0;

    if (access(cfg->db_path, F_OK) != 0) {
        return -1;
    }
    if (store_open_flags(cfg, store, SQLITE_OPEN_READONLY) != 0) {
        return -1;
    }
    if (schema_version(*store, &version) != 0) {
        cp_store_close(*store);
        *store = NULL;
        return -1;
    }
    if (version > 4) {
        fprintf(stderr, "chargeplan: database schema version %d is newer than supported version 4\n", version);
        cp_store_close(*store);
        *store = NULL;
        errno = EPROTONOSUPPORT;
        return -1;
    }
    return 0;
}

void cp_store_close(struct cp_store *store)
{
    if (!store) {
        return;
    }
    sqlite3_close(store->db);
    free(store);
}

static int sample_has_column(struct cp_store *store, const char *column, bool *found)
{
    sqlite3_stmt *stmt = NULL;
    int rc;

    *found = false;
    rc = sqlite3_prepare_v2(store->db, "PRAGMA table_info(samples)", -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        return sqlite_rc(store->db, rc, "prepare sample schema check");
    }

    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
        const unsigned char *name = sqlite3_column_text(stmt, 1);

        if (name && strcmp((const char *)name, column) == 0) {
            *found = true;
            break;
        }
    }

    sqlite3_finalize(stmt);
    return sqlite_rc(store->db, rc, "sample schema check");
}

static int ensure_sample_column(struct cp_store *store, const char *column, const char *definition)
{
    char sql[256];
    char *errmsg = NULL;
    bool found;
    int rc;

    if (sample_has_column(store, column, &found) != 0) {
        return -1;
    }
    if (found) {
        return 0;
    }
    if (snprintf(sql, sizeof(sql), "ALTER TABLE samples ADD COLUMN %s", definition) >= (int)sizeof(sql)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    rc = sqlite3_exec(store->db, sql, NULL, NULL, &errmsg);
    if (rc != SQLITE_OK) {
        fprintf(stderr, "chargeplan: sqlite migration: %s\n", errmsg ? errmsg : sqlite3_errmsg(store->db));
        sqlite3_free(errmsg);
        errno = EIO;
        return -1;
    }
    return 0;
}

static int ensure_sample_columns(struct cp_store *store)
{
    return ensure_sample_column(store, "power_now_uw", "power_now_uw INTEGER") == 0 &&
           ensure_sample_column(store, "energy_now_uwh", "energy_now_uwh INTEGER") == 0 &&
           ensure_sample_column(store, "energy_full_uwh", "energy_full_uwh INTEGER") == 0 &&
           ensure_sample_column(store, "current_now_ua", "current_now_ua INTEGER") == 0 &&
           ensure_sample_column(store, "charge_now_uah", "charge_now_uah INTEGER") == 0 &&
           ensure_sample_column(store, "charge_full_uah", "charge_full_uah INTEGER") == 0 &&
           ensure_sample_column(store, "charge_rate_percent_per_hour", "charge_rate_percent_per_hour INTEGER") == 0
        ? 0
        : -1;
}

static int schema_version(struct cp_store *store, int *version)
{
    sqlite3_stmt *stmt = NULL;
    int rc = sqlite3_prepare_v2(store->db,
        "SELECT value FROM metadata WHERE key = 'schema_version'", -1, &stmt, NULL);

    if (rc != SQLITE_OK) {
        return sqlite_rc(store->db, rc, "prepare schema version");
    }
    rc = sqlite3_step(stmt);
    if (rc != SQLITE_ROW) {
        sqlite3_finalize(stmt);
        errno = EIO;
        return -1;
    }
    {
        const unsigned char *value = sqlite3_column_text(stmt, 0);

        if (!value || cp_parse_int((const char *)value, 1, 1000000, version) != 0) {
            sqlite3_finalize(stmt);
            errno = EINVAL;
            return -1;
        }
    }
    sqlite3_finalize(stmt);
    return 0;
}

int cp_store_init_schema(struct cp_store *store, const struct cp_config *cfg)
{
    char *errmsg = NULL;
    int rc;
    int version = 0;

    (void)cfg;
    rc = sqlite3_exec(store->db, "PRAGMA foreign_keys=ON; PRAGMA journal_mode=DELETE", NULL, NULL, &errmsg);
    if (rc != SQLITE_OK) {
        fprintf(stderr, "chargeplan: sqlite connection setup: %s\n",
            errmsg ? errmsg : sqlite3_errmsg(store->db));
        sqlite3_free(errmsg);
        errno = EIO;
        return -1;
    }
    if (begin_immediate(store) != 0) {
        return -1;
    }
    errmsg = NULL;
    rc = sqlite3_exec(store->db, cp_schema_sql, NULL, NULL, &errmsg);
    if (rc != SQLITE_OK) {
        fprintf(stderr, "chargeplan: sqlite schema: %s\n", errmsg ? errmsg : sqlite3_errmsg(store->db));
        sqlite3_free(errmsg);
        errno = EIO;
        goto rollback;
    }
    if (schema_version(store, &version) != 0) {
        goto rollback;
    }
    if (version > 4) {
        fprintf(stderr, "chargeplan: database schema version %d is newer than supported version 4\n", version);
        errno = EPROTONOSUPPORT;
        goto rollback;
    }
    if (ensure_sample_columns(store) != 0) {
        goto rollback;
    }
    errmsg = NULL;
    rc = sqlite3_exec(
        store->db,
        "CREATE INDEX IF NOT EXISTS idx_samples_charge_rate "
        "ON samples(timestamp) WHERE charge_rate_percent_per_hour IS NOT NULL",
        NULL,
        NULL,
        &errmsg
    );
    if (rc != SQLITE_OK) {
        fprintf(stderr, "chargeplan: sqlite charge-rate index: %s\n", errmsg ? errmsg : sqlite3_errmsg(store->db));
        sqlite3_free(errmsg);
        errno = EIO;
        goto rollback;
    }
    errmsg = NULL;
    rc = sqlite3_exec(
        store->db,
        "INSERT OR REPLACE INTO metadata (key, value) VALUES ('schema_version', '4')",
        NULL,
        NULL,
        &errmsg
    );
    if (rc != SQLITE_OK) {
        fprintf(stderr, "chargeplan: sqlite metadata: %s\n", errmsg ? errmsg : sqlite3_errmsg(store->db));
        sqlite3_free(errmsg);
        errno = EIO;
        goto rollback;
    }
    if (commit_transaction(store) != 0) {
        goto rollback;
    }
    return 0;

rollback:
    rollback_transaction(store);
    return -1;
}

static int ready_targets_table_exists(struct cp_store *store, bool *found)
{
    sqlite3_stmt *stmt = NULL;
    const char *sql =
        "SELECT 1 FROM sqlite_master WHERE type='table' AND name='ready_targets' LIMIT 1";
    int rc;

    *found = false;
    rc = sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        return sqlite_rc(store->db, rc, "prepare ready target schema check");
    }
    rc = sqlite3_step(stmt);
    if (rc == SQLITE_ROW) {
        *found = true;
    } else if (rc != SQLITE_DONE) {
        sqlite3_finalize(stmt);
        return sqlite_rc(store->db, rc, "step ready target schema check");
    }
    rc = sqlite3_finalize(stmt);
    return sqlite_rc(store->db, rc, "finalize ready target schema check");
}

int cp_store_get_last_sample(struct cp_store *store, struct cp_power_sample *sample, bool *found)
{
    static const char *sql =
        "SELECT timestamp, ac_online, capacity, status, "
        "COALESCE(power_now_uw, 0), COALESCE(energy_now_uwh, 0), "
        "COALESCE(energy_full_uwh, 0), COALESCE(current_now_ua, 0), "
        "COALESCE(charge_now_uah, 0), COALESCE(charge_full_uah, 0), "
        "COALESCE(charge_rate_percent_per_hour, 0) "
        "FROM samples ORDER BY timestamp DESC, id DESC LIMIT 1";
    sqlite3_stmt *stmt = NULL;
    int rc;

    *found = false;
    rc = sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        return sqlite_rc(store->db, rc, "prepare last sample");
    }
    rc = sqlite3_step(stmt);
    if (rc == SQLITE_ROW) {
        const unsigned char *status = sqlite3_column_text(stmt, 3);

        sample->timestamp = (time_t)sqlite3_column_int64(stmt, 0);
        sample->ac_online = sqlite3_column_int(stmt, 1) != 0;
        sample->capacity = sqlite3_column_int(stmt, 2);
        sample->status = cp_battery_status_from_string((const char *)status);
        sample->power_now_uw = sqlite3_column_int(stmt, 4);
        sample->energy_now_uwh = sqlite3_column_int(stmt, 5);
        sample->energy_full_uwh = sqlite3_column_int(stmt, 6);
        sample->current_now_ua = sqlite3_column_int(stmt, 7);
        sample->charge_now_uah = sqlite3_column_int(stmt, 8);
        sample->charge_full_uah = sqlite3_column_int(stmt, 9);
        sample->charge_rate_percent_per_hour = sqlite3_column_int(stmt, 10);
        *found = true;
    } else if (rc != SQLITE_DONE) {
        sqlite3_finalize(stmt);
        return sqlite_rc(store->db, rc, "step last sample");
    }
    rc = sqlite3_finalize(stmt);
    return sqlite_rc(store->db, rc, "finalize last sample");
}

static int insert_unplug_event(struct cp_store *store, const struct cp_power_sample *sample)
{
    static const char *sql =
        "INSERT OR IGNORE INTO unplug_events "
        "(timestamp, weekday, minute_of_day, capacity) VALUES (?, ?, ?, ?)";
    sqlite3_stmt *stmt = NULL;
    struct tm tmv;
    int rc;

    if (!localtime_r(&sample->timestamp, &tmv)) {
        return -1;
    }

    rc = sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        return sqlite_rc(store->db, rc, "prepare unplug insert");
    }
    sqlite3_bind_int64(stmt, 1, (sqlite3_int64)sample->timestamp);
    sqlite3_bind_int(stmt, 2, tmv.tm_wday);
    sqlite3_bind_int(stmt, 3, tmv.tm_hour * 60 + tmv.tm_min);
    sqlite3_bind_int(stmt, 4, sample->capacity);
    rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return sqlite_rc(store->db, rc, "insert unplug event");
}

static int begin_immediate(struct cp_store *store)
{
    return sqlite_rc(store->db,
        sqlite3_exec(store->db, "BEGIN IMMEDIATE", NULL, NULL, NULL), "begin transaction");
}

static int commit_transaction(struct cp_store *store)
{
    return sqlite_rc(store->db,
        sqlite3_exec(store->db, "COMMIT", NULL, NULL, NULL), "commit transaction");
}

static void rollback_transaction(struct cp_store *store)
{
    (void)sqlite3_exec(store->db, "ROLLBACK", NULL, NULL, NULL);
}

static double sample_percent(const struct cp_power_sample *sample)
{
    if (sample->energy_now_uwh > 0 && sample->energy_full_uwh > 0) {
        return ((double)sample->energy_now_uwh * 100.0) / (double)sample->energy_full_uwh;
    }
    if (sample->charge_now_uah > 0 && sample->charge_full_uah > 0) {
        return ((double)sample->charge_now_uah * 100.0) / (double)sample->charge_full_uah;
    }
    return (double)sample->capacity;
}

static int derive_charge_rate_percent_per_hour(
    const struct cp_power_sample *previous,
    const struct cp_power_sample *current
)
{
    double elapsed_seconds;
    double delta_percent;
    double rate;

    if (!previous->ac_online || !current->ac_online) {
        return 0;
    }
    if (current->status != CP_BATTERY_CHARGING || previous->status != CP_BATTERY_CHARGING) {
        return 0;
    }
    elapsed_seconds = difftime(current->timestamp, previous->timestamp);
    if (elapsed_seconds < 60.0 || elapsed_seconds > 12.0 * 60.0 * 60.0) {
        return 0;
    }
    delta_percent = sample_percent(current) - sample_percent(previous);
    if (delta_percent <= 0.0) {
        return 0;
    }
    rate = delta_percent * 3600.0 / elapsed_seconds;
    if (rate < 1.0 || rate > 300.0) {
        return 0;
    }
    return (int)(rate + 0.5);
}

static void bind_optional_int(sqlite3_stmt *stmt, int index, int value)
{
    if (value > 0) {
        sqlite3_bind_int(stmt, index, value);
    } else {
        sqlite3_bind_null(stmt, index);
    }
}

static int insert_sample(
    struct cp_store *store,
    const struct cp_power_sample *sample,
    time_t max_transition_gap,
    time_t prune_before
)
{
    static const char *sql =
        "INSERT INTO samples "
        "(timestamp, ac_online, capacity, status, power_now_uw, energy_now_uwh, "
        "energy_full_uwh, current_now_ua, charge_now_uah, charge_full_uah, "
        "charge_rate_percent_per_hour) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)";
    sqlite3_stmt *stmt = NULL;
    struct cp_power_sample previous;
    struct cp_power_sample saved = *sample;
    bool found = false;
    int rc;

    if (cp_store_get_last_sample(store, &previous, &found) != 0) {
        return -1;
    }
    if (saved.charge_rate_percent_per_hour <= 0 && found) {
        saved.charge_rate_percent_per_hour = derive_charge_rate_percent_per_hour(&previous, &saved);
    }

    rc = sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        return sqlite_rc(store->db, rc, "prepare sample insert");
    }
    sqlite3_bind_int64(stmt, 1, (sqlite3_int64)saved.timestamp);
    sqlite3_bind_int(stmt, 2, saved.ac_online ? 1 : 0);
    sqlite3_bind_int(stmt, 3, saved.capacity);
    sqlite3_bind_text(stmt, 4, cp_battery_status_string(saved.status), -1, SQLITE_STATIC);
    bind_optional_int(stmt, 5, saved.power_now_uw);
    bind_optional_int(stmt, 6, saved.energy_now_uwh);
    bind_optional_int(stmt, 7, saved.energy_full_uwh);
    bind_optional_int(stmt, 8, saved.current_now_ua);
    bind_optional_int(stmt, 9, saved.charge_now_uah);
    bind_optional_int(stmt, 10, saved.charge_full_uah);
    bind_optional_int(stmt, 11, saved.charge_rate_percent_per_hour);
    rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    if (sqlite_rc(store->db, rc, "insert sample") != 0) {
        return -1;
    }

    if (found && previous.ac_online && !saved.ac_online &&
        saved.timestamp >= previous.timestamp &&
        saved.timestamp - previous.timestamp <= max_transition_gap &&
        insert_unplug_event(store, &saved) != 0) {
        return -1;
    }
    if (prune_before > 0) {
        sqlite3_stmt *prune = NULL;

        rc = sqlite3_prepare_v2(store->db, "DELETE FROM samples WHERE timestamp < ?", -1, &prune, NULL);
        if (rc != SQLITE_OK) {
            return sqlite_rc(store->db, rc, "prepare sample pruning");
        }
        sqlite3_bind_int64(prune, 1, (sqlite3_int64)prune_before);
        rc = sqlite3_step(prune);
        sqlite3_finalize(prune);
        if (sqlite_rc(store->db, rc, "prune samples") != 0) {
            return -1;
        }
    }
    return 0;
}

int cp_store_insert_sample(struct cp_store *store, const struct cp_power_sample *sample)
{
    int rc;

    if (begin_immediate(store) != 0) {
        return -1;
    }
    rc = insert_sample(store, sample, 12 * 60 * 60, 0);
    if (rc == 0) {
        rc = commit_transaction(store);
    }
    if (rc != 0) {
        rollback_transaction(store);
    }
    return rc;
}

int cp_store_record_sample(
    struct cp_store *store,
    const struct cp_config *cfg,
    const struct cp_power_sample *sample
)
{
    time_t gap = (time_t)cfg->daemon_tick_minutes * 3 * 60;
    time_t cutoff = sample->timestamp - (time_t)cfg->history_days * 24 * 60 * 60;
    int rc;

    if (gap < 30 * 60) {
        gap = 30 * 60;
    }
    if (begin_immediate(store) != 0) {
        return -1;
    }
    rc = insert_sample(store, sample, gap, cutoff);
    if (rc == 0) {
        rc = commit_transaction(store);
    }
    if (rc != 0) {
        rollback_transaction(store);
    }
    return rc;
}

int cp_store_insert_ready_target(struct cp_store *store, const struct cp_ready_target *target)
{
    static const char *sql =
        "INSERT OR IGNORE INTO ready_targets "
        "(created_at, kind, weekday, minute_of_day, cron_expr) "
        "VALUES (?, ?, ?, ?, ?)";
    sqlite3_stmt *stmt = NULL;
    int rc;

    rc = sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        return sqlite_rc(store->db, rc, "prepare ready target insert");
    }
    sqlite3_bind_int64(stmt, 1, (sqlite3_int64)target->created_at);
    sqlite3_bind_text(
        stmt,
        2,
        target->kind == CP_READY_TARGET_CRON ? "cron" : "weekly",
        -1,
        SQLITE_STATIC
    );
    sqlite3_bind_int(stmt, 3, target->weekday);
    sqlite3_bind_int(stmt, 4, target->minute_of_day);
    sqlite3_bind_text(stmt, 5, target->cron_expr, -1, SQLITE_TRANSIENT);
    rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return sqlite_rc(store->db, rc, "insert ready target");
}

int cp_store_add_ready_targets(
    struct cp_store *store,
    const struct cp_ready_target *targets,
    size_t count,
    size_t *inserted
)
{
    size_t changed = 0;

    if (inserted) {
        *inserted = 0;
    }
    if (begin_immediate(store) != 0) {
        return -1;
    }
    for (size_t i = 0; i < count; i++) {
        if (cp_store_insert_ready_target(store, &targets[i]) != 0) {
            rollback_transaction(store);
            return -1;
        }
        changed += (size_t)sqlite3_changes(store->db);
    }
    if (commit_transaction(store) != 0) {
        rollback_transaction(store);
        return -1;
    }
    if (inserted) {
        *inserted = changed;
    }
    return 0;
}

int cp_store_remove_ready_targets(
    struct cp_store *store,
    const int64_t *ids,
    size_t count,
    size_t *removed
)
{
    sqlite3_stmt *exists = NULL;
    sqlite3_stmt *remove = NULL;
    size_t changed = 0;
    int rc;

    if (removed) {
        *removed = 0;
    }
    if (begin_immediate(store) != 0) {
        return -1;
    }
    rc = sqlite3_prepare_v2(store->db, "SELECT 1 FROM ready_targets WHERE id = ?", -1, &exists, NULL);
    if (rc == SQLITE_OK) {
        rc = sqlite3_prepare_v2(store->db, "DELETE FROM ready_targets WHERE id = ?", -1, &remove, NULL);
    }
    if (rc != SQLITE_OK) {
        sqlite3_finalize(exists);
        sqlite3_finalize(remove);
        rollback_transaction(store);
        return sqlite_rc(store->db, rc, "prepare ready target removal");
    }
    for (size_t i = 0; i < count; i++) {
        sqlite3_bind_int64(exists, 1, (sqlite3_int64)ids[i]);
        rc = sqlite3_step(exists);
        sqlite3_reset(exists);
        sqlite3_clear_bindings(exists);
        if (rc != SQLITE_ROW) {
            sqlite3_finalize(exists);
            sqlite3_finalize(remove);
            rollback_transaction(store);
            errno = rc == SQLITE_DONE ? ENOENT : EIO;
            return -1;
        }
        sqlite3_bind_int64(remove, 1, (sqlite3_int64)ids[i]);
        rc = sqlite3_step(remove);
        sqlite3_reset(remove);
        sqlite3_clear_bindings(remove);
        if (rc != SQLITE_DONE) {
            sqlite3_finalize(exists);
            sqlite3_finalize(remove);
            rollback_transaction(store);
            return sqlite_rc(store->db, rc, "remove ready target");
        }
        changed++;
    }
    sqlite3_finalize(exists);
    sqlite3_finalize(remove);
    if (commit_transaction(store) != 0) {
        rollback_transaction(store);
        return -1;
    }
    if (removed) {
        *removed = changed;
    }
    return 0;
}

int cp_store_clear_ready_targets(struct cp_store *store, size_t *removed)
{
    int rc;

    if (removed) {
        *removed = 0;
    }
    if (begin_immediate(store) != 0) {
        return -1;
    }
    rc = sqlite3_exec(store->db, "DELETE FROM ready_targets", NULL, NULL, NULL);
    if (rc != SQLITE_OK) {
        rollback_transaction(store);
        return sqlite_rc(store->db, rc, "clear ready targets");
    }
    if (removed) {
        *removed = (size_t)sqlite3_changes(store->db);
    }
    if (commit_transaction(store) != 0) {
        rollback_transaction(store);
        return -1;
    }
    return 0;
}

int cp_store_get_unplug_events(struct cp_store *store, int days, struct cp_history *history)
{
    const char *sql =
        "SELECT timestamp, weekday, minute_of_day, capacity "
        "FROM unplug_events WHERE timestamp >= ? ORDER BY timestamp ASC";
    sqlite3_stmt *stmt = NULL;
    time_t cutoff = time(NULL) - (time_t)days * 24 * 60 * 60;
    size_t cap = 0;
    bool found = false;
    int rc;

    history->unplugs = NULL;
    history->unplug_count = 0;
    history->charge_rates = NULL;
    history->charge_rate_count = 0;

    rc = sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        return sqlite_rc(store->db, rc, "prepare unplug query");
    }
    sqlite3_bind_int64(stmt, 1, (sqlite3_int64)cutoff);

    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
        struct cp_unplug_event *next;

        if (history->unplug_count == cap) {
            cap = cap == 0 ? 8 : cap * 2;
            next = realloc(history->unplugs, cap * sizeof(*history->unplugs));
            if (!next) {
                sqlite3_finalize(stmt);
                cp_history_free(history);
                return -1;
            }
            history->unplugs = next;
        }
        history->unplugs[history->unplug_count].timestamp = (time_t)sqlite3_column_int64(stmt, 0);
        history->unplugs[history->unplug_count].weekday = sqlite3_column_int(stmt, 1);
        history->unplugs[history->unplug_count].minute_of_day = sqlite3_column_int(stmt, 2);
        history->unplugs[history->unplug_count].capacity = sqlite3_column_int(stmt, 3);
        history->unplug_count++;
    }

    sqlite3_finalize(stmt);
    if (sqlite_rc(store->db, rc, "query unplug events") != 0) {
        return -1;
    }

    if (sample_has_column(store, "charge_rate_percent_per_hour", &found) != 0) {
        return -1;
    }
    if (!found) {
        return 0;
    }

    sql =
        "SELECT timestamp, charge_rate_percent_per_hour "
        "FROM samples WHERE timestamp >= ? "
        "AND charge_rate_percent_per_hour IS NOT NULL "
        "AND charge_rate_percent_per_hour > 0 "
        "ORDER BY timestamp ASC";
    stmt = NULL;
    cap = 0;
    rc = sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        return sqlite_rc(store->db, rc, "prepare charge-rate query");
    }
    sqlite3_bind_int64(stmt, 1, (sqlite3_int64)cutoff);

    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
        struct cp_charge_rate_observation *next;

        if (history->charge_rate_count == cap) {
            cap = cap == 0 ? 8 : cap * 2;
            next = realloc(history->charge_rates, cap * sizeof(*history->charge_rates));
            if (!next) {
                sqlite3_finalize(stmt);
                cp_history_free(history);
                return -1;
            }
            history->charge_rates = next;
        }
        history->charge_rates[history->charge_rate_count].timestamp = (time_t)sqlite3_column_int64(stmt, 0);
        history->charge_rates[history->charge_rate_count].percent_per_hour = sqlite3_column_int(stmt, 1);
        history->charge_rate_count++;
    }

    sqlite3_finalize(stmt);
    return sqlite_rc(store->db, rc, "query charge rates");
}

int cp_store_get_ready_targets(struct cp_store *store, struct cp_ready_targets *targets)
{
    const char *sql =
        "SELECT id, created_at, kind, weekday, minute_of_day, cron_expr "
        "FROM ready_targets ORDER BY created_at ASC, id ASC";
    sqlite3_stmt *stmt = NULL;
    size_t cap = 0;
    bool found = false;
    int rc;

    targets->items = NULL;
    targets->count = 0;

    if (ready_targets_table_exists(store, &found) != 0) {
        return -1;
    }
    if (!found) {
        return 0;
    }

    rc = sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        if (sqlite3_errcode(store->db) == SQLITE_ERROR) {
            return 0;
        }
        return sqlite_rc(store->db, rc, "prepare ready target query");
    }

    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
        struct cp_ready_target *next;
        const unsigned char *kind = sqlite3_column_text(stmt, 2);
        const unsigned char *cron_expr = sqlite3_column_text(stmt, 5);

        if (targets->count == cap) {
            cap = cap == 0 ? 8 : cap * 2;
            next = realloc(targets->items, cap * sizeof(*targets->items));
            if (!next) {
                sqlite3_finalize(stmt);
                cp_ready_targets_free(targets);
                return -1;
            }
            targets->items = next;
        }
        targets->items[targets->count].id = (int64_t)sqlite3_column_int64(stmt, 0);
        targets->items[targets->count].created_at = (time_t)sqlite3_column_int64(stmt, 1);
        targets->items[targets->count].kind =
            kind && strcmp((const char *)kind, "cron") == 0
                ? CP_READY_TARGET_CRON
                : CP_READY_TARGET_WEEKLY;
        targets->items[targets->count].weekday = sqlite3_column_int(stmt, 3);
        targets->items[targets->count].minute_of_day = sqlite3_column_int(stmt, 4);
        if (cron_expr) {
            if (snprintf(
                    targets->items[targets->count].cron_expr,
                    sizeof(targets->items[targets->count].cron_expr),
                    "%s",
                    (const char *)cron_expr
                ) >= (int)sizeof(targets->items[targets->count].cron_expr)) {
                sqlite3_finalize(stmt);
                cp_ready_targets_free(targets);
                errno = ENAMETOOLONG;
                return -1;
            }
        } else {
            targets->items[targets->count].cron_expr[0] = '\0';
        }
        targets->count++;
    }

    sqlite3_finalize(stmt);
    if (sqlite_rc(store->db, rc, "query ready targets") != 0) {
        return -1;
    }
    return 0;
}

void cp_history_free(struct cp_history *history)
{
    if (!history) {
        return;
    }
    free(history->unplugs);
    free(history->charge_rates);
    history->unplugs = NULL;
    history->unplug_count = 0;
    history->charge_rates = NULL;
    history->charge_rate_count = 0;
}

void cp_ready_targets_free(struct cp_ready_targets *targets)
{
    if (!targets) {
        return;
    }
    free(targets->items);
    targets->items = NULL;
    targets->count = 0;
}
