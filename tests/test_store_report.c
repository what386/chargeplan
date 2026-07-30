#define _POSIX_C_SOURCE 200809L

#include "test_support.h"

#include "config.h"
#include "main.h"
#include "report.h"
#include "store.h"

#include <errno.h>
#include <stdio.h>
#include <sqlite3.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static void test_run_predict_is_read_only_without_database(void)
{
    char root[128];
    char dir[128];
    struct cp_config cfg;
    struct cp_prediction prediction;

    test_create_fake_sysfs(root, sizeof(root));
    test_make_temp_dir(dir, sizeof(dir), "chargeplan-predict");
    setenv("CHARGEPLAN_SYSFS_ROOT", root, 1);

    cp_config_defaults(&cfg);
    strcpy(cfg.battery, "auto");
    strcpy(cfg.ac_adapter, "auto");
    snprintf(cfg.db_path, sizeof(cfg.db_path), "%s/missing.db", dir);

    CHECK(cp_run_predict(&cfg, &prediction) == 0);
    CHECK(prediction.state == CP_PREDICTION_INSUFFICIENT_DATA);
    CHECK(access(cfg.db_path, F_OK) != 0);
}

static void test_report_without_database(void)
{
    char root[128];
    char dir[128];
    char buf[2048];
    struct cp_config cfg;
    FILE *f;
    size_t n;

    test_create_fake_sysfs(root, sizeof(root));
    test_make_temp_dir(dir, sizeof(dir), "chargeplan-report-test");
    setenv("CHARGEPLAN_SYSFS_ROOT", root, 1);

    cp_config_defaults(&cfg);
    strcpy(cfg.battery, "auto");
    strcpy(cfg.ac_adapter, "auto");
    snprintf(cfg.db_path, sizeof(cfg.db_path), "%s/missing.db", dir);

    f = tmpfile();
    CHECK(f != NULL);
    CHECK(cp_report_print(&cfg, f) == 0);
    CHECK(fseek(f, 0, SEEK_SET) == 0);
    n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = '\0';
    fclose(f);

    CHECK(strstr(buf, "chargeplan report") != NULL);
    CHECK(strstr(buf, "No history database found yet") != NULL);
    CHECK(strstr(buf, "Current prediction") != NULL);
    CHECK(strstr(buf, "battery status: Charging") != NULL);
    CHECK(access(cfg.db_path, F_OK) != 0);
}

static void test_store_unplug_derivation(void)
{
    char dir[128];
    struct cp_config cfg;
    struct cp_store *store = NULL;
    struct cp_power_sample sample = {0};
    struct cp_history history = {0};
    bool found = false;

    test_make_temp_dir(dir, sizeof(dir), "chargeplan-store");
    cp_config_defaults(&cfg);
    snprintf(cfg.db_path, sizeof(cfg.db_path), "%s/chargeplan.db", dir);

    CHECK(cp_store_open(&cfg, &store) == 0);
    CHECK(cp_store_init_schema(store, &cfg) == 0);

    sample.timestamp = time(NULL) - 60;
    sample.ac_online = true;
    sample.capacity = 80;
    sample.status = CP_BATTERY_CHARGING;
    CHECK(cp_store_insert_sample(store, &sample) == 0);

    sample.timestamp += 60;
    sample.ac_online = false;
    sample.capacity = 79;
    sample.status = CP_BATTERY_DISCHARGING;
    CHECK(cp_store_insert_sample(store, &sample) == 0);

    CHECK(cp_store_get_last_sample(store, &sample, &found) == 0);
    CHECK(found);
    CHECK(!sample.ac_online);

    CHECK(cp_store_get_unplug_events(store, 1, &history) == 0);
    CHECK(history.unplug_count == 1);
    CHECK(history.unplugs[0].capacity == 79);
    cp_history_free(&history);
    cp_store_close(store);
}

static void test_store_charge_rate_derivation(void)
{
    char dir[128];
    struct cp_config cfg;
    struct cp_store *store = NULL;
    struct cp_power_sample sample = {0};
    struct cp_history history = {0};

    test_make_temp_dir(dir, sizeof(dir), "chargeplan-rate-store");
    cp_config_defaults(&cfg);
    snprintf(cfg.db_path, sizeof(cfg.db_path), "%s/chargeplan.db", dir);

    CHECK(cp_store_open(&cfg, &store) == 0);
    CHECK(cp_store_init_schema(store, &cfg) == 0);

    sample.timestamp = time(NULL) - 3600;
    sample.ac_online = true;
    sample.capacity = 50;
    sample.status = CP_BATTERY_CHARGING;
    sample.energy_now_uwh = 30000000;
    sample.energy_full_uwh = 60000000;
    CHECK(cp_store_insert_sample(store, &sample) == 0);

    sample.timestamp += 3600;
    sample.capacity = 60;
    sample.energy_now_uwh = 36000000;
    CHECK(cp_store_insert_sample(store, &sample) == 0);

    CHECK(cp_store_get_unplug_events(store, 1, &history) == 0);
    CHECK(history.charge_rate_count == 1);
    CHECK(history.charge_rates[0].percent_per_hour == 10);
    cp_history_free(&history);
    cp_store_close(store);
}

static void test_store_does_not_derive_rate_when_battery_stops_charging(void)
{
    char dir[128];
    struct cp_config cfg;
    struct cp_store *store = NULL;
    struct cp_power_sample sample = {0};
    struct cp_history history = {0};

    test_make_temp_dir(dir, sizeof(dir), "chargeplan-threshold-store");
    cp_config_defaults(&cfg);
    snprintf(cfg.db_path, sizeof(cfg.db_path), "%s/chargeplan.db", dir);

    CHECK(cp_store_open(&cfg, &store) == 0);
    CHECK(cp_store_init_schema(store, &cfg) == 0);

    sample.timestamp = time(NULL) - 3600;
    sample.ac_online = true;
    sample.capacity = 80;
    sample.status = CP_BATTERY_CHARGING;
    sample.energy_now_uwh = 48000000;
    sample.energy_full_uwh = 60000000;
    CHECK(cp_store_insert_sample(store, &sample) == 0);

    sample.timestamp += 3600;
    sample.capacity = 81;
    sample.status = CP_BATTERY_NOT_CHARGING;
    sample.energy_now_uwh = 48600000;
    CHECK(cp_store_insert_sample(store, &sample) == 0);

    CHECK(cp_store_get_unplug_events(store, 1, &history) == 0);
    CHECK(history.charge_rate_count == 0);
    cp_history_free(&history);
    cp_store_close(store);
}

static int database_count(const char *path, const char *table)
{
    sqlite3 *db = NULL;
    sqlite3_stmt *stmt = NULL;
    char sql[128];
    int count = -1;

    if (sqlite3_open(path, &db) != SQLITE_OK) {
        return -1;
    }
    snprintf(sql, sizeof(sql), "SELECT COUNT(*) FROM %s", table);
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK &&
        sqlite3_step(stmt) == SQLITE_ROW) {
        count = sqlite3_column_int(stmt, 0);
    }
    sqlite3_finalize(stmt);
    sqlite3_close(db);
    return count;
}

static void test_store_recording_is_atomic_and_prunes_samples(void)
{
    char dir[128];
    struct cp_config cfg;
    struct cp_store *store = NULL;
    struct cp_power_sample sample = {0};
    struct cp_power_sample last = {0};
    sqlite3 *db = NULL;
    bool found = false;

    test_make_temp_dir(dir, sizeof(dir), "chargeplan-atomic-store");
    cp_config_defaults(&cfg);
    cfg.history_days = 1;
    snprintf(cfg.db_path, sizeof(cfg.db_path), "%s/chargeplan.db", dir);
    CHECK(cp_store_open(&cfg, &store) == 0);
    CHECK(cp_store_init_schema(store, &cfg) == 0);

    sample.timestamp = time(NULL) - 3 * 24 * 60 * 60;
    sample.ac_online = true;
    sample.capacity = 50;
    sample.status = CP_BATTERY_CHARGING;
    CHECK(cp_store_record_sample(store, &cfg, &sample) == 0);
    sample.timestamp = time(NULL);
    sample.capacity = 51;
    CHECK(cp_store_record_sample(store, &cfg, &sample) == 0);
    CHECK(database_count(cfg.db_path, "samples") == 1);

    CHECK(sqlite3_open(cfg.db_path, &db) == SQLITE_OK);
    CHECK(sqlite3_exec(db,
        "CREATE TRIGGER fail_unplug BEFORE INSERT ON unplug_events "
        "BEGIN SELECT RAISE(ABORT, 'forced failure'); END",
        NULL, NULL, NULL) == SQLITE_OK);
    sqlite3_close(db);
    sample.timestamp += 60;
    sample.ac_online = false;
    sample.status = CP_BATTERY_DISCHARGING;
    CHECK(cp_store_record_sample(store, &cfg, &sample) != 0);
    CHECK(cp_store_get_last_sample(store, &last, &found) == 0);
    CHECK(found);
    CHECK(last.ac_online);
    cp_store_close(store);
}

static void test_report_handles_more_than_256_rates(void)
{
    char root[128];
    char dir[128];
    char output[8192];
    struct cp_config cfg;
    struct cp_store *store = NULL;
    struct cp_power_sample sample = {0};
    FILE *f;
    size_t n;

    test_create_fake_sysfs(root, sizeof(root));
    setenv("CHARGEPLAN_SYSFS_ROOT", root, 1);
    test_make_temp_dir(dir, sizeof(dir), "chargeplan-large-report");
    cp_config_defaults(&cfg);
    snprintf(cfg.db_path, sizeof(cfg.db_path), "%s/chargeplan.db", dir);
    CHECK(cp_store_open(&cfg, &store) == 0);
    CHECK(cp_store_init_schema(store, &cfg) == 0);
    sample.timestamp = time(NULL) - 300;
    sample.ac_online = true;
    sample.capacity = 50;
    sample.status = CP_BATTERY_CHARGING;
    sample.charge_rate_percent_per_hour = 10;
    for (int i = 0; i < 300; i++) {
        sample.timestamp++;
        CHECK(cp_store_insert_sample(store, &sample) == 0);
    }
    cp_store_close(store);

    f = tmpfile();
    CHECK(f != NULL);
    CHECK(cp_report_print(&cfg, f) == 0);
    CHECK(fseek(f, 0, SEEK_SET) == 0);
    n = fread(output, 1, sizeof(output) - 1, f);
    output[n] = '\0';
    fclose(f);
    CHECK(strstr(output, "observations: 300") != NULL);
    CHECK(strstr(output, "window median: 10%/hour") != NULL);
    CHECK(strstr(output, "average: 10%/hour") != NULL);
}

static void test_store_rejects_newer_schema(void)
{
    char dir[128];
    struct cp_config cfg;
    struct cp_store *store = NULL;
    sqlite3 *db = NULL;

    test_make_temp_dir(dir, sizeof(dir), "chargeplan-new-schema");
    cp_config_defaults(&cfg);
    snprintf(cfg.db_path, sizeof(cfg.db_path), "%s/chargeplan.db", dir);
    CHECK(sqlite3_open(cfg.db_path, &db) == SQLITE_OK);
    CHECK(sqlite3_exec(db,
        "CREATE TABLE metadata (key TEXT PRIMARY KEY, value TEXT NOT NULL);"
        "INSERT INTO metadata VALUES ('schema_version', '99');",
        NULL, NULL, NULL) == SQLITE_OK);
    sqlite3_close(db);
    CHECK(cp_store_open(&cfg, &store) == 0);
    CHECK(cp_store_init_schema(store, &cfg) != 0);
    CHECK(errno == EPROTONOSUPPORT);
    cp_store_close(store);
    store = NULL;
    CHECK(cp_store_open_readonly(&cfg, &store) != 0);
    CHECK(errno == EPROTONOSUPPORT);
}

static void test_store_migrates_version_two_schema(void)
{
    char dir[128];
    struct cp_config cfg;
    struct cp_store *store = NULL;
    struct cp_power_sample sample = {0};
    sqlite3 *db = NULL;
    sqlite3_stmt *stmt = NULL;

    test_make_temp_dir(dir, sizeof(dir), "chargeplan-old-schema");
    cp_config_defaults(&cfg);
    snprintf(cfg.db_path, sizeof(cfg.db_path), "%s/chargeplan.db", dir);
    CHECK(sqlite3_open(cfg.db_path, &db) == SQLITE_OK);
    CHECK(sqlite3_exec(db,
        "PRAGMA journal_mode=WAL;"
        "CREATE TABLE metadata (key TEXT PRIMARY KEY, value TEXT NOT NULL);"
        "INSERT INTO metadata VALUES ('schema_version', '2');"
        "CREATE TABLE samples (id INTEGER PRIMARY KEY, timestamp INTEGER NOT NULL, "
        "ac_online INTEGER NOT NULL, capacity INTEGER NOT NULL, status TEXT NOT NULL);"
        "CREATE TABLE unplug_events (id INTEGER PRIMARY KEY, timestamp INTEGER NOT NULL UNIQUE, "
        "weekday INTEGER NOT NULL, minute_of_day INTEGER NOT NULL, capacity INTEGER NOT NULL);",
        NULL, NULL, NULL) == SQLITE_OK);
    sqlite3_close(db);

    CHECK(cp_store_open(&cfg, &store) == 0);
    CHECK(cp_store_init_schema(store, &cfg) == 0);
    sample.timestamp = time(NULL);
    sample.ac_online = true;
    sample.capacity = 50;
    sample.status = CP_BATTERY_CHARGING;
    sample.power_now_uw = 1000;
    sample.current_now_ua = 2000;
    sample.charge_now_uah = 3000;
    sample.charge_full_uah = 4000;
    CHECK(cp_store_insert_sample(store, &sample) == 0);
    {
        struct cp_power_sample loaded = {0};
        bool found = false;

        CHECK(cp_store_get_last_sample(store, &loaded, &found) == 0);
        CHECK(found);
        CHECK(loaded.current_now_ua == 2000);
        CHECK(loaded.charge_now_uah == 3000);
        CHECK(loaded.charge_full_uah == 4000);
    }
    cp_store_close(store);

    CHECK(sqlite3_open(cfg.db_path, &db) == SQLITE_OK);
    CHECK(sqlite3_prepare_v2(db,
        "SELECT value FROM metadata WHERE key='schema_version'", -1, &stmt, NULL) == SQLITE_OK);
    CHECK(sqlite3_step(stmt) == SQLITE_ROW);
    CHECK(strcmp((const char *)sqlite3_column_text(stmt, 0), "4") == 0);
    sqlite3_finalize(stmt);
    CHECK(sqlite3_prepare_v2(db, "PRAGMA journal_mode", -1, &stmt, NULL) == SQLITE_OK);
    CHECK(sqlite3_step(stmt) == SQLITE_ROW);
    CHECK(strcmp((const char *)sqlite3_column_text(stmt, 0), "delete") == 0);
    sqlite3_finalize(stmt);
    sqlite3_close(db);
}

static void test_store_rollback_journal_allows_readonly_directory(void)
{
    char dir[128];
    struct cp_config cfg;
    struct cp_store *store = NULL;
    struct cp_power_sample sample = {0};
    struct cp_history history = {0};
    sqlite3 *db = NULL;
    sqlite3_stmt *stmt = NULL;

    test_make_temp_dir(dir, sizeof(dir), "chargeplan-readonly");
    cp_config_defaults(&cfg);
    snprintf(cfg.db_path, sizeof(cfg.db_path), "%s/chargeplan.db", dir);
    CHECK(cp_store_open(&cfg, &store) == 0);
    CHECK(cp_store_init_schema(store, &cfg) == 0);
    sample.timestamp = time(NULL);
    sample.ac_online = true;
    sample.capacity = 50;
    sample.status = CP_BATTERY_CHARGING;
    CHECK(cp_store_insert_sample(store, &sample) == 0);
    cp_store_close(store);
    store = NULL;

    CHECK(sqlite3_open_v2(cfg.db_path, &db, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK);
    CHECK(sqlite3_prepare_v2(db, "PRAGMA journal_mode", -1, &stmt, NULL) == SQLITE_OK);
    CHECK(sqlite3_step(stmt) == SQLITE_ROW);
    CHECK(strcmp((const char *)sqlite3_column_text(stmt, 0), "delete") == 0);
    sqlite3_finalize(stmt);
    sqlite3_close(db);
    db = NULL;
    CHECK(chmod(cfg.db_path, 0444) == 0);
    CHECK(chmod(dir, 0555) == 0);

    CHECK(cp_store_open_readonly(&cfg, &store) == 0);
    CHECK(cp_store_get_unplug_events(store, 1, &history) == 0);
    cp_history_free(&history);
    cp_store_close(store);
    CHECK(chmod(dir, 0755) == 0);
}

void test_store_report_run(void)
{
    test_run_predict_is_read_only_without_database();
    test_report_without_database();
    test_store_unplug_derivation();
    test_store_charge_rate_derivation();
    test_store_does_not_derive_rate_when_battery_stops_charging();
    test_store_recording_is_atomic_and_prunes_samples();
    test_report_handles_more_than_256_rates();
    test_store_rejects_newer_schema();
    test_store_migrates_version_two_schema();
    test_store_rollback_journal_allows_readonly_directory();
}
