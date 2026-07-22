#define _POSIX_C_SOURCE 200809L

#include "test_support.h"

#include "config.h"
#include "cron.h"
#include "main.h"
#include "predictor.h"
#include "report.h"
#include "ready.h"
#include "store.h"

#include <errno.h>
#include <string.h>
#include <time.h>

static void test_ready_command_parsing_and_storage(void)
{
    char dir[128];
    char cfg_path[256];
    char db_path[256];
    struct cp_args args;
    struct cp_config cfg;
    struct cp_store *store = NULL;
    struct cp_ready_targets targets = {0};
    char *argv[] = {
        "chargeplan",
        "--config",
        cfg_path,
        "ready",
        "--at",
        "4PM,5PM",
        "--on",
        "monday,friday",
        "--cron",
        "30 16 * * 1-5"
    };

    test_make_temp_dir(dir, sizeof(dir), "chargeplan-ready");
    snprintf(db_path, sizeof(db_path), "%s/chargeplan.db", dir);
    snprintf(cfg_path, sizeof(cfg_path), "%s/config", dir);
    {
        FILE *f = fopen(cfg_path, "w");

        CHECK(f != NULL);
        fprintf(f, "db_path=%s\n", db_path);
        fclose(f);
    }

    CHECK(cp_parse_args((int)(sizeof(argv) / sizeof(argv[0])), argv, &args) == 0);
    CHECK(args.command == CP_CMD_READY);
    CHECK(args.ready.at_count == 1);
    CHECK(args.ready.on_count == 1);
    CHECK(args.ready.cron_count == 1);
    CHECK(cp_run_command(&args) == 0);
    cp_args_free(&args);

    cp_config_defaults(&cfg);
    snprintf(cfg.db_path, sizeof(cfg.db_path), "%s", db_path);
    CHECK(cp_store_open(&cfg, &store) == 0);
    CHECK(cp_store_get_ready_targets(store, &targets) == 0);
    CHECK(targets.count == 5);
    CHECK(targets.items[0].kind == CP_READY_TARGET_WEEKLY);
    CHECK(targets.items[0].weekday == 1);
    CHECK(targets.items[0].minute_of_day == 16 * 60);
    CHECK(targets.items[1].kind == CP_READY_TARGET_WEEKLY);
    CHECK(targets.items[1].weekday == 5);
    CHECK(targets.items[1].minute_of_day == 16 * 60);
    CHECK(targets.items[2].kind == CP_READY_TARGET_WEEKLY);
    CHECK(targets.items[2].weekday == 1);
    CHECK(targets.items[2].minute_of_day == 17 * 60);
    CHECK(targets.items[3].kind == CP_READY_TARGET_WEEKLY);
    CHECK(targets.items[3].weekday == 5);
    CHECK(targets.items[3].minute_of_day == 17 * 60);
    CHECK(targets.items[4].kind == CP_READY_TARGET_CRON);
    CHECK(strcmp(targets.items[4].cron_expr, "30 16 * * 1-5") == 0);
    cp_ready_targets_free(&targets);
    cp_store_close(store);
}

static void test_ready_predictor_bias(void)
{
    struct cp_config cfg;
    struct cp_power_sample sample = {0};
    struct cp_history empty_history = {0};
    struct cp_history history = {0};
    struct cp_unplug_event events[3];
    struct cp_ready_target ready_items[1];
    struct cp_ready_targets ready_targets = {
        .items = ready_items,
        .count = 1
    };
    struct cp_prediction no_history;
    struct cp_prediction with_history;
    struct tm tmv;
    int weekday;

    cp_config_defaults(&cfg);
    cfg.min_unplug_samples = 3;
    cfg.prep_window_minutes = 120;
    cfg.max_unplug_stdev_minutes = 60;

    sample.timestamp = test_today_at(13, 0);
    sample.ac_online = true;
    sample.capacity = 50;
    sample.status = CP_BATTERY_CHARGING;
    localtime_r(&sample.timestamp, &tmv);
    weekday = tmv.tm_wday;

    ready_items[0] = (struct cp_ready_target){
        .created_at = sample.timestamp,
        .kind = CP_READY_TARGET_WEEKLY,
        .weekday = weekday,
        .minute_of_day = 16 * 60
    };

    no_history = cp_predictor_decide(&cfg, &sample, &empty_history, &ready_targets);
    CHECK(no_history.state == CP_PREDICTION_READY);
    CHECK(no_history.mode == CP_MODE_NORMAL);

    events[0] = (struct cp_unplug_event){.weekday = weekday, .minute_of_day = 16 * 60 + 30, .capacity = 80};
    events[1] = (struct cp_unplug_event){.weekday = weekday, .minute_of_day = 16 * 60 + 30, .capacity = 81};
    events[2] = (struct cp_unplug_event){.weekday = weekday, .minute_of_day = 16 * 60 + 30, .capacity = 79};
    history.unplugs = events;
    history.unplug_count = 3;

    with_history = cp_predictor_decide(&cfg, &sample, &history, &ready_targets);
    CHECK(with_history.state == CP_PREDICTION_READY);
    CHECK(with_history.mode == CP_MODE_NORMAL);
    CHECK(with_history.next_wakeup > no_history.next_wakeup);
    CHECK(strstr(with_history.reason, "ready target") != NULL);
}

static void test_ready_report_includes_targets(void)
{
    char root[128];
    char dir[128];
    char cfg_path[256];
    char db_path[256];
    char buf[4096];
    struct cp_config cfg;
    struct cp_store *store = NULL;
    FILE *f;
    size_t n;

    test_create_fake_sysfs(root, sizeof(root));
    setenv("CHARGEPLAN_SYSFS_ROOT", root, 1);
    test_make_temp_dir(dir, sizeof(dir), "chargeplan-ready-report");
    snprintf(db_path, sizeof(db_path), "%s/chargeplan.db", dir);
    snprintf(cfg_path, sizeof(cfg_path), "%s/config", dir);
    {
        FILE *cfg_file = fopen(cfg_path, "w");

        CHECK(cfg_file != NULL);
        fprintf(cfg_file, "db_path=%s\n", db_path);
        fclose(cfg_file);
    }

    cp_config_defaults(&cfg);
    snprintf(cfg.db_path, sizeof(cfg.db_path), "%s", db_path);
    CHECK(cp_store_open(&cfg, &store) == 0);
    CHECK(cp_store_init_schema(store, &cfg) == 0);
    {
        struct cp_ready_target target = {
            .created_at = time(NULL),
            .kind = CP_READY_TARGET_WEEKLY,
            .weekday = 1,
            .minute_of_day = 16 * 60
        };

        CHECK(cp_store_insert_ready_target(store, &target) == 0);
        target.kind = CP_READY_TARGET_CRON;
        target.weekday = -1;
        target.minute_of_day = -1;
        snprintf(target.cron_expr, sizeof(target.cron_expr), "%s", "30 16 * * 1-5");
        CHECK(cp_store_insert_ready_target(store, &target) == 0);
    }
    cp_store_close(store);

    f = tmpfile();
    CHECK(f != NULL);
    CHECK(cp_report_print(&cfg, f) == 0);
    CHECK(fseek(f, 0, SEEK_SET) == 0);
    n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = '\0';
    fclose(f);

    CHECK(strstr(buf, "Ready targets") != NULL);
    CHECK(strstr(buf, "weekly: Monday 4:00 PM") != NULL);
    CHECK(strstr(buf, "cron: 30 16 * * 1-5") != NULL);
    CHECK(strstr(buf, "Current prediction") != NULL);
}

static void test_ready_cron_with_commas_and_leap_year(void)
{
    struct cp_args args;
    struct cp_config cfg;
    struct cp_cron_schedule schedule;
    struct tm tmv = {
        .tm_year = 2025 - 1900,
        .tm_mon = 2,
        .tm_mday = 1,
        .tm_hour = 0,
        .tm_isdst = -1
    };
    time_t start;
    time_t next;
    char *argv[] = {
        "chargeplan", "--dry-run", "ready", "add", "--cron", "0 8 * * 1,3,5"
    };

    cp_config_defaults(&cfg);
    CHECK(cp_parse_args((int)(sizeof(argv) / sizeof(argv[0])), argv, &args) == 0);
    CHECK(args.ready.action == CP_READY_ADD);
    CHECK(cp_run_ready(&cfg, &args) == 0);
    cp_args_free(&args);

    CHECK(cp_cron_parse("0 8 29 2 *", &schedule) == 0);
    CHECK(cp_cron_parse("0, 8 * * *", &schedule) != 0);
    CHECK(cp_cron_parse("0 8 * * 1,,3", &schedule) != 0);
    CHECK(cp_cron_parse("0 8 29 2 *", &schedule) == 0);
    start = mktime(&tmv);
    next = cp_cron_next_occurrence(&schedule, start);
    CHECK(next > start);
    localtime_r(&next, &tmv);
    CHECK(tmv.tm_year + 1900 == 2028);
    CHECK(tmv.tm_mon == 1 && tmv.tm_mday == 29);
}

static void test_ready_remove_and_clear(void)
{
    char dir[128];
    char cfg_path[256];
    char db_path[256];
    char id_buf[32];
    struct cp_config cfg;
    struct cp_store *store = NULL;
    struct cp_ready_target targets[2] = {
        {.created_at = 1, .kind = CP_READY_TARGET_WEEKLY, .weekday = 1, .minute_of_day = 480},
        {.created_at = 1, .kind = CP_READY_TARGET_WEEKLY, .weekday = 2, .minute_of_day = 480}
    };
    struct cp_ready_targets loaded = {0};
    struct cp_args args;
    size_t inserted;

    test_make_temp_dir(dir, sizeof(dir), "chargeplan-ready-manage");
    snprintf(db_path, sizeof(db_path), "%s/chargeplan.db", dir);
    snprintf(cfg_path, sizeof(cfg_path), "%s/config", dir);
    {
        FILE *f = fopen(cfg_path, "w");

        CHECK(f != NULL);
        fprintf(f, "db_path=%s\n", db_path);
        fclose(f);
    }
    cp_config_defaults(&cfg);
    snprintf(cfg.db_path, sizeof(cfg.db_path), "%s", db_path);
    CHECK(cp_store_open(&cfg, &store) == 0);
    CHECK(cp_store_init_schema(store, &cfg) == 0);
    CHECK(cp_store_add_ready_targets(store, targets, 2, &inserted) == 0);
    CHECK(inserted == 2);
    CHECK(cp_store_get_ready_targets(store, &loaded) == 0);
    CHECK(loaded.count == 2);
    snprintf(id_buf, sizeof(id_buf), "%lld", (long long)loaded.items[0].id);
    cp_ready_targets_free(&loaded);
    cp_store_close(store);

    {
        char *argv[] = {"chargeplan", "--config", cfg_path, "ready", "remove", id_buf};

        CHECK(cp_parse_args((int)(sizeof(argv) / sizeof(argv[0])), argv, &args) == 0);
        CHECK(cp_run_command(&args) == 0);
        cp_args_free(&args);
    }
    CHECK(cp_store_open_readonly(&cfg, &store) == 0);
    CHECK(cp_store_get_ready_targets(store, &loaded) == 0);
    CHECK(loaded.count == 1);
    cp_ready_targets_free(&loaded);
    cp_store_close(store);

    {
        char *argv[] = {"chargeplan", "--config", cfg_path, "ready", "clear"};

        CHECK(cp_parse_args((int)(sizeof(argv) / sizeof(argv[0])), argv, &args) == 0);
        CHECK(cp_run_command(&args) == 0);
        cp_args_free(&args);
    }
    CHECK(cp_store_open_readonly(&cfg, &store) == 0);
    CHECK(cp_store_get_ready_targets(store, &loaded) == 0);
    CHECK(loaded.count == 0);
    cp_store_close(store);
}

void test_ready_run(void)
{
    test_ready_command_parsing_and_storage();
    test_ready_predictor_bias();
    test_ready_report_includes_targets();
    test_ready_cron_with_commas_and_leap_year();
    test_ready_remove_and_clear();
}
