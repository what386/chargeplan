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

static void print_ready_weekly_row(int64_t id, int weekday, int minute_of_day)
{
    char time_buf[32];

    format_ready_time(minute_of_day, time_buf, sizeof(time_buf));
    if (id > 0) {
        printf("%lld ready weekly %s %s\n", (long long)id, weekday_name(weekday), time_buf);
    } else {
        printf("ready weekly %s %s\n", weekday_name(weekday), time_buf);
    }
}

static void print_ready_cron_row(int64_t id, const char *expr)
{
    if (id > 0) {
        printf("%lld ready cron %s\n", (long long)id, expr);
    } else {
        printf("ready cron %s\n", expr);
    }
}

static void print_target(const struct cp_ready_target *target)
{
    if (target->kind == CP_READY_TARGET_CRON) {
        print_ready_cron_row(target->id, target->cron_expr);
    } else {
        print_ready_weekly_row(target->id, target->weekday, target->minute_of_day);
    }
}

static int load_targets(const struct cp_config *cfg, struct cp_ready_targets *targets)
{
    struct cp_store *store = NULL;

    if (cp_store_open_readonly(cfg, &store) != 0) {
        if (errno == ENOENT) {
            return 0;
        }
        return -1;
    }
    if (cp_store_get_ready_targets(store, targets) != 0) {
        cp_store_close(store);
        return -1;
    }
    cp_store_close(store);
    return 0;
}

static int run_ready_list(const struct cp_config *cfg)
{
    struct cp_ready_targets targets = {0};

    if (load_targets(cfg, &targets) != 0) {
        return -1;
    }
    if (targets.count == 0) {
        puts("no ready targets stored");
    }
    for (size_t i = 0; i < targets.count; i++) {
        print_target(&targets.items[i]);
    }
    cp_ready_targets_free(&targets);
    return 0;
}

static int parse_id(const char *value, int64_t *id)
{
    char *end = NULL;
    long long parsed;

    errno = 0;
    parsed = strtoll(value, &end, 10);
    if (errno != 0 || end == value || *end != '\0' || parsed <= 0) {
        errno = EINVAL;
        return -1;
    }
    *id = (int64_t)parsed;
    return 0;
}

static int run_ready_remove(const struct cp_config *cfg, const struct cp_args *args)
{
    int64_t *ids = calloc(args->ready.id_count, sizeof(*ids));
    struct cp_store *store = NULL;
    size_t removed = 0;

    if (!ids) {
        return -1;
    }
    for (size_t i = 0; i < args->ready.id_count; i++) {
        if (parse_id(args->ready.ids[i], &ids[i]) != 0) {
            free(ids);
            return -1;
        }
        for (size_t j = 0; j < i; j++) {
            if (ids[j] == ids[i]) {
                free(ids);
                errno = EINVAL;
                return -1;
            }
        }
    }
    if (args->dry_run) {
        struct cp_ready_targets targets = {0};

        if (load_targets(cfg, &targets) != 0) {
            free(ids);
            return -1;
        }
        for (size_t i = 0; i < args->ready.id_count; i++) {
            bool found = false;

            for (size_t j = 0; j < targets.count; j++) {
                if (targets.items[j].id == ids[i]) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                cp_ready_targets_free(&targets);
                free(ids);
                errno = ENOENT;
                return -1;
            }
        }
        for (size_t i = 0; i < args->ready.id_count; i++) {
            printf("would remove ready target %lld\n", (long long)ids[i]);
        }
        cp_ready_targets_free(&targets);
        free(ids);
        return 0;
    }
    if (cp_store_open(cfg, &store) != 0 || cp_store_init_schema(store, cfg) != 0 ||
        cp_store_remove_ready_targets(store, ids, args->ready.id_count, &removed) != 0) {
        cp_store_close(store);
        free(ids);
        return -1;
    }
    printf("%zu ready target%s removed\n", removed, removed == 1 ? "" : "s");
    cp_store_close(store);
    free(ids);
    return 0;
}

static int run_ready_clear(const struct cp_config *cfg, bool dry_run)
{
    struct cp_ready_targets targets = {0};
    struct cp_store *store = NULL;
    size_t removed = 0;

    if (dry_run) {
        if (load_targets(cfg, &targets) != 0) {
            return -1;
        }
        printf("would remove %zu ready target%s\n", targets.count, targets.count == 1 ? "" : "s");
        cp_ready_targets_free(&targets);
        return 0;
    }
    if (cp_store_open(cfg, &store) != 0 || cp_store_init_schema(store, cfg) != 0 ||
        cp_store_clear_ready_targets(store, &removed) != 0) {
        cp_store_close(store);
        return -1;
    }
    printf("%zu ready target%s removed\n", removed, removed == 1 ? "" : "s");
    cp_store_close(store);
    return 0;
}

static int run_ready_add(const struct cp_config *cfg, const struct cp_args *args)
{
    struct cp_store *store = NULL;
    struct ready_minutes minutes = {0};
    bool weekdays[7] = {false};
    time_t created_at = time(NULL);
    struct cp_ready_target *targets;
    size_t target_count = 0;
    size_t inserted = 0;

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
        struct cp_cron_schedule schedule;

        if (cp_cron_parse(args->ready.crons[i], &schedule) != 0) {
            return -1;
        }
    }

    targets = calloc(minutes.count * 7 + args->ready.cron_count, sizeof(*targets));
    if (!targets) {
        return -1;
    }
    for (size_t i = 0; i < minutes.count; i++) {
        for (int weekday = 0; weekday < 7; weekday++) {
            if (weekdays[weekday]) {
                targets[target_count++] = (struct cp_ready_target){
                    .created_at = created_at,
                    .kind = CP_READY_TARGET_WEEKLY,
                    .weekday = weekday,
                    .minute_of_day = minutes.values[i]
                };
            }
        }
    }
    for (size_t i = 0; i < args->ready.cron_count; i++) {
        struct cp_ready_target *target = &targets[target_count++];

        target->created_at = created_at;
        target->kind = CP_READY_TARGET_CRON;
        target->weekday = -1;
        target->minute_of_day = -1;
        if (snprintf(target->cron_expr, sizeof(target->cron_expr), "%s", args->ready.crons[i]) >=
            (int)sizeof(target->cron_expr)) {
            free(targets);
            errno = ENAMETOOLONG;
            return -1;
        }
    }

    if (args->dry_run) {
        for (size_t i = 0; i < target_count; i++) {
            print_target(&targets[i]);
        }
        free(targets);
        return 0;
    }

    if (cp_store_open(cfg, &store) != 0) {
        free(targets);
        return -1;
    }
    if (cp_store_init_schema(store, cfg) != 0) {
        goto out;
    }
    if (cp_store_add_ready_targets(store, targets, target_count, &inserted) != 0) {
        goto out;
    }

    printf("%zu ready target%s stored\n", inserted, inserted == 1 ? "" : "s");
    cp_store_close(store);
    free(targets);
    return 0;

out:
    cp_store_close(store);
    free(targets);
    return -1;
}

int cp_run_ready(const struct cp_config *cfg, const struct cp_args *args)
{
    switch (args->ready.action) {
    case CP_READY_ADD:
        return run_ready_add(cfg, args);
    case CP_READY_LIST:
        return run_ready_list(cfg);
    case CP_READY_REMOVE:
        return run_ready_remove(cfg, args);
    case CP_READY_CLEAR:
        return run_ready_clear(cfg, args->dry_run);
    case CP_READY_NONE:
        errno = EINVAL;
        return -1;
    }
    errno = EINVAL;
    return -1;
}
