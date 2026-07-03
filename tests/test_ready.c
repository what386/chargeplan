#define _POSIX_C_SOURCE 200809L

#include "test_support.h"

#include "config.h"
#include "main.h"
#include "predictor.h"
#include "report.h"
#include "store.h"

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
    rewind(f);
    n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = '\0';
    fclose(f);

    CHECK(strstr(buf, "Ready targets") != NULL);
    CHECK(strstr(buf, "weekly: Monday 4:00 PM") != NULL);
    CHECK(strstr(buf, "cron: 30 16 * * 1-5") != NULL);
    CHECK(strstr(buf, "Current prediction") != NULL);
}

void test_ready_run(void)
{
    test_ready_command_parsing_and_storage();
    test_ready_predictor_bias();
    test_ready_report_includes_targets();
}
