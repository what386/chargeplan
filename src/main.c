#define _POSIX_C_SOURCE 200809L

#include "main.h"

#include "daemon.h"
#include "cron.h"
#include "power.h"
#include "predictor.h"
#include "report.h"

#include "store.h"

#include "utils.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

static int load_config(struct cp_config *cfg, const struct cp_args *args)
{
    cp_config_defaults(cfg);
    return cp_config_load(cfg, args->config_path);
}

static void print_prediction(const struct cp_prediction *prediction)
{
    char buf[64] = "none";
    struct tm tmv;

    if (prediction->next_wakeup > 0 && localtime_r(&prediction->next_wakeup, &tmv)) {
        strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tmv);
    }
    printf("Prediction: %s\n", cp_charge_mode_string(prediction->mode));
    printf("State: %s\n", cp_prediction_state_string(prediction->state));
    printf(
        "Battery status: %s%s\n",
        cp_battery_status_string(prediction->battery_status),
        prediction->threshold_reached ? " (threshold reached)" : ""
    );
    printf("Confidence: %d\n", prediction->confidence);
    printf("Reason: %s\n", prediction->reason);
    printf("Next wakeup: %s\n", buf);
}

static void print_status_line(
    const struct cp_power_sample *sample,
    const struct cp_thresholds *thresholds,
    bool have_thresholds
)
{
    printf(
        "Status: %s%s\n",
        cp_battery_status_string(sample->status),
        have_thresholds && sample->ac_online &&
            sample->status == CP_BATTERY_NOT_CHARGING &&
            sample->capacity >= thresholds->stop
            ? " (threshold reached)"
            : ""
    );
}

static int run_status(const struct cp_config *cfg)
{
    struct cp_power_sample sample;
    struct cp_thresholds thresholds;
    bool have_thresholds;
    const char *backend = cp_backend_string(cfg->backend);

    if (cp_power_read_sample(cfg, &sample) != 0) {
        return -1;
    }
    have_thresholds = cp_power_get_thresholds(cfg, &thresholds) == 0;
    if (cfg->backend == CP_BACKEND_AUTO) {
        backend = cp_power_sysfs_thresholds_available(cfg) ? "sysfs" : "tlp";
    }

    printf("Battery: %s\n", cfg->battery);
    printf("AC: %s\n", sample.ac_online ? "online" : "offline");
    printf("Capacity: %d%%\n", sample.capacity);
    print_status_line(&sample, &thresholds, have_thresholds);
    if (have_thresholds) {
        printf("Thresholds: %d/%d\n", thresholds.start, thresholds.stop);
    } else {
        printf("Thresholds: unavailable\n");
    }
    printf("Backend: %s\n", backend);
    return 0;
}

static const char *const weekday_names[] = {
    "sunday",
    "monday",
    "tuesday",
    "wednesday",
    "thursday",
    "friday",
    "saturday",
};

static const char *weekday_name(int weekday)
{
    if (weekday < 0 || weekday > 6) {
        return "?";
    }
    return weekday_names[weekday];
}

static int parse_ready_time(const char *value, int *minute_of_day)
{
    char buf[32];
    char *suffix;
    char *colon;
    int hour;
    int minute = 0;
    bool pm;

    if (snprintf(buf, sizeof(buf), "%s", value) >= (int)sizeof(buf)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    suffix = buf + strlen(buf);
    if (suffix - buf < 2) {
        errno = EINVAL;
        return -1;
    }
    suffix -= 2;
    if (strcasecmp(suffix, "am") == 0) {
        pm = false;
    } else if (strcasecmp(suffix, "pm") == 0) {
        pm = true;
    } else {
        errno = EINVAL;
        return -1;
    }
    *suffix = '\0';
    colon = strchr(buf, ':');
    if (colon) {
        *colon = '\0';
        if (cp_parse_int(cp_trim(buf), 1, 12, &hour) != 0 ||
            cp_parse_int(cp_trim(colon + 1), 0, 59, &minute) != 0) {
            return -1;
        }
    } else {
        if (cp_parse_int(cp_trim(buf), 1, 12, &hour) != 0) {
            return -1;
        }
    }
    if (pm && hour < 12) {
        hour += 12;
    } else if (!pm && hour == 12) {
        hour = 0;
    }
    *minute_of_day = hour * 60 + minute;
    return 0;
}

typedef int (*csv_token_fn)(const char *token, void *ctx);

static int for_each_csv_token(const char *value, csv_token_fn fn, void *ctx)
{
    char buf[256];
    char *save = NULL;
    char *token;

    if (snprintf(buf, sizeof(buf), "%s", value) >= (int)sizeof(buf)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    token = strtok_r(buf, ",", &save);
    while (token) {
        char *trimmed = cp_trim(token);

        if (*trimmed == '\0') {
            errno = EINVAL;
            return -1;
        }
        if (fn(trimmed, ctx) != 0) {
            return -1;
        }
        token = strtok_r(NULL, ",", &save);
    }
    return 0;
}

static void format_ready_time(int minute_of_day, char *buf, size_t buflen)
{
    int hour = minute_of_day / 60;
    int minute = minute_of_day % 60;
    const char *suffix = "AM";

    if (hour == 0) {
        hour = 12;
    } else if (hour == 12) {
        suffix = "PM";
    } else if (hour > 12) {
        hour -= 12;
        suffix = "PM";
    }
    snprintf(buf, buflen, "%d:%02d %s", hour, minute, suffix);
}

static int weekday_from_name(const char *value)
{
    if (strcasecmp(value, "sunday") == 0) {
        return 0;
    }
    if (strcasecmp(value, "monday") == 0) {
        return 1;
    }
    if (strcasecmp(value, "tuesday") == 0) {
        return 2;
    }
    if (strcasecmp(value, "wednesday") == 0) {
        return 3;
    }
    if (strcasecmp(value, "thursday") == 0) {
        return 4;
    }
    if (strcasecmp(value, "friday") == 0) {
        return 5;
    }
    if (strcasecmp(value, "saturday") == 0) {
        return 6;
    }
    return -1;
}

static int collect_weekdays(const char *token, void *ctx)
{
    bool *weekdays = ctx;
    int weekday = weekday_from_name(token);

    if (weekday >= 0) {
        weekdays[weekday] = true;
        return 0;
    }
    if (strcasecmp(token, "weekdays") == 0) {
        weekdays[1] = weekdays[2] = weekdays[3] = weekdays[4] = weekdays[5] = true;
        return 0;
    }
    if (strcasecmp(token, "weekends") == 0) {
        weekdays[0] = weekdays[6] = true;
        return 0;
    }
    errno = EINVAL;
    return -1;
}

struct ready_minutes {
    int values[64];
    size_t count;
};

static int collect_ready_minutes(const char *token, void *ctx)
{
    struct ready_minutes *minutes = ctx;
    int minute_of_day;

    if (parse_ready_time(token, &minute_of_day) != 0) {
        return -1;
    }
    if (minutes->count >= sizeof(minutes->values) / sizeof(minutes->values[0])) {
        errno = EOVERFLOW;
        return -1;
    }
    minutes->values[minutes->count++] = minute_of_day;
    return 0;
}

static int validate_ready_cron(const char *token, void *ctx)
{
    struct cp_cron_schedule schedule;

    (void)ctx;
    return cp_cron_parse(token, &schedule);
}

static void print_ready_weekly_row(int weekday, int minute_of_day)
{
    char time_buf[32];

    format_ready_time(minute_of_day, time_buf, sizeof(time_buf));
    printf("ready weekly %s %s\n", weekday_name(weekday), time_buf);
}

static void print_ready_cron_row(const char *expr)
{
    printf("ready cron %s\n", expr);
}

static int run_ready(const struct cp_config *cfg, const struct cp_args *args)
{
    struct cp_store *store = NULL;
    struct ready_minutes minutes = {0};
    bool weekdays[7] = {false};
    time_t created_at = time(NULL);
    int inserted = 0;

    for (size_t i = 0; i < args->ready.at_count; i++) {
        if (for_each_csv_token(args->ready.ats[i], collect_ready_minutes, &minutes) != 0) {
            return -1;
        }
    }
    for (size_t i = 0; i < args->ready.on_count; i++) {
        if (for_each_csv_token(args->ready.ons[i], collect_weekdays, weekdays) != 0) {
            return -1;
        }
    }
    for (size_t i = 0; i < args->ready.cron_count; i++) {
        if (for_each_csv_token(args->ready.crons[i], validate_ready_cron, NULL) != 0) {
            return -1;
        }
    }

    if (args->dry_run) {
        for (size_t i = 0; i < minutes.count; i++) {
            for (int weekday = 0; weekday < 7; weekday++) {
                if (weekdays[weekday]) {
                    print_ready_weekly_row(weekday, minutes.values[i]);
                }
            }
        }
        for (size_t i = 0; i < args->ready.cron_count; i++) {
            print_ready_cron_row(args->ready.crons[i]);
        }
        return 0;
    }

    if (cp_store_open(cfg, &store) != 0) {
        return -1;
    }
    if (cp_store_init_schema(store, cfg) != 0) {
        goto out;
    }

    for (size_t i = 0; i < minutes.count; i++) {
        for (int weekday = 0; weekday < 7; weekday++) {
            if (!weekdays[weekday]) {
                continue;
            }
            struct cp_ready_target target = {
                .created_at = created_at,
                .kind = CP_READY_TARGET_WEEKLY,
                .weekday = weekday,
                .minute_of_day = minutes.values[i]
            };

            if (cp_store_insert_ready_target(store, &target) != 0) {
                goto out;
            }
            inserted++;
        }
    }
    for (size_t i = 0; i < args->ready.cron_count; i++) {
        struct cp_ready_target target = {
            .created_at = created_at,
            .kind = CP_READY_TARGET_CRON,
            .weekday = -1,
            .minute_of_day = -1
        };

        if (snprintf(target.cron_expr, sizeof(target.cron_expr), "%s", args->ready.crons[i]) >= (int)sizeof(target.cron_expr)) {
            errno = ENAMETOOLONG;
            goto out;
        }
        if (cp_store_insert_ready_target(store, &target) != 0) {
            goto out;
        }
        inserted++;
    }

    printf("%d ready target%s stored\n", inserted, inserted == 1 ? "" : "s");
    cp_store_close(store);
    return 0;

out:
    cp_store_close(store);
    return -1;
}

int cp_run_command(const struct cp_args *args)
{
    struct cp_config cfg;
    struct cp_prediction prediction;
    struct cp_thresholds thresholds;

    if (args->command == CP_CMD_HELP) {
        cp_cli_print_help(stdout);
        return 0;
    }

    if (load_config(&cfg, args) != 0) {
        perror("chargeplan: config");
        return 1;
    }

    switch (args->command) {
    case CP_CMD_STATUS:
        if (run_status(&cfg) != 0) {
            perror("chargeplan: status");
            return 1;
        }
        return 0;
    case CP_CMD_TICK:
        if (cp_run_tick(&cfg, args->dry_run, &prediction) != 0) {
            perror("chargeplan: tick");
            return 1;
        }
        print_prediction(&prediction);
        return 0;
    case CP_CMD_DAEMON:
        if (cp_daemon_run(&cfg, args->dry_run) != 0) {
            perror("chargeplan: daemon");
            return 1;
        }
        return 0;
    case CP_CMD_PREDICT:
        if (cp_run_predict(&cfg, &prediction) != 0) {
            perror("chargeplan: predict");
            return 1;
        }
        print_prediction(&prediction);
        return 0;
    case CP_CMD_READY:
        if (run_ready(&cfg, args) != 0) {
            perror("chargeplan: ready");
            return 1;
        }
        return 0;
    case CP_CMD_FULL:
        thresholds = cfg.full_thresholds;
        if (!args->dry_run && cp_power_set_thresholds(&cfg, thresholds) != 0) {
            perror("chargeplan: full");
            return 1;
        }
        printf("%d/%d\n", thresholds.start, thresholds.stop);
        return 0;
    case CP_CMD_NORMAL:
        thresholds = cfg.normal_thresholds;
        if (!args->dry_run && cp_power_set_thresholds(&cfg, thresholds) != 0) {
            perror("chargeplan: normal");
            return 1;
        }
        printf("%d/%d\n", thresholds.start, thresholds.stop);
        return 0;
    case CP_CMD_CONFIG:
        cp_config_print(&cfg);
        return 0;
    case CP_CMD_REPORT:
        if (cp_report_print(&cfg, stdout) != 0) {
            perror("chargeplan: report");
            return 1;
        }
        return 0;
    case CP_CMD_HELP:
        cp_cli_print_help(stdout);
        return 0;
    }
    errno = EINVAL;
    return 1;
}

#ifndef CHARGEPLAN_TEST
int main(int argc, char **argv)
{
    struct cp_args args;
    int rc;

    if (argc == 1) {
        cp_cli_print_help(stderr);
        return 2;
    }
    if (cp_parse_args(argc, argv, &args) != 0) {
        cp_args_free(&args);
        cp_cli_print_help(stderr);
        return 2;
    }
    rc = cp_run_command(&args);
    cp_args_free(&args);
    return rc;
}
#endif
