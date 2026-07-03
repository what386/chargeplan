#define _POSIX_C_SOURCE 200809L

#include "ready.h"

#include "cron.h"
#include "store.h"
#include "utils.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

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

int cp_run_ready(const struct cp_config *cfg, const struct cp_args *args)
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
