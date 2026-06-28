#define _POSIX_C_SOURCE 200809L

#include "test_support.h"

#include "config.h"
#include "main.h"
#include "report.h"
#include "store.h"

#include <stdio.h>
#include <string.h>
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
    rewind(f);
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

void test_store_report_run(void)
{
    test_run_predict_is_read_only_without_database();
    test_report_without_database();
    test_store_unplug_derivation();
    test_store_charge_rate_derivation();
    test_store_does_not_derive_rate_when_battery_stops_charging();
}
