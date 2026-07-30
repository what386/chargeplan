#define _POSIX_C_SOURCE 200809L

#include "config.h"

#include "utils.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int copy_string(char *dst, size_t dst_len, const char *src)
{
    if (snprintf(dst, dst_len, "%s", src) >= (int)dst_len) {
        errno = ENAMETOOLONG;
        return -1;
    }
    return 0;
}

const char *cp_backend_string(enum cp_threshold_backend backend)
{
    switch (backend) {
    case CP_BACKEND_AUTO:
        return "auto";
    case CP_BACKEND_SYSFS:
        return "sysfs";
    case CP_BACKEND_TLP:
        return "tlp";
    }
    return "unknown";
}

int cp_backend_from_string(const char *value, enum cp_threshold_backend *out)
{
    if (strcmp(value, "auto") == 0) {
        *out = CP_BACKEND_AUTO;
        return 0;
    }
    if (strcmp(value, "sysfs") == 0) {
        *out = CP_BACKEND_SYSFS;
        return 0;
    }
    if (strcmp(value, "tlp") == 0) {
        *out = CP_BACKEND_TLP;
        return 0;
    }
    errno = EINVAL;
    return -1;
}

void cp_config_defaults(struct cp_config *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    copy_string(cfg->battery, sizeof(cfg->battery), "auto");
    copy_string(cfg->ac_adapter, sizeof(cfg->ac_adapter), "auto");
    cfg->normal_thresholds.start = 75;
    cfg->normal_thresholds.stop = 80;
    cfg->full_thresholds.start = 95;
    cfg->full_thresholds.stop = 100;
    cfg->prep_window_minutes = 120;
    cfg->min_unplug_samples = 3;
    cfg->max_unplug_stdev_minutes = 60;
    cfg->history_days = 60;
    cfg->charge_rate_safety_minutes = 20;
    cfg->recency_half_life_days = 21;
    cfg->ready_match_window_minutes = 180;
    cfg->ready_max_shift_minutes = 90;
    cfg->daemon_tick_minutes = 5;
    cfg->event_debounce_ms = 750;
    cfg->backend = CP_BACKEND_AUTO;
    copy_string(cfg->config_path, sizeof(cfg->config_path), "/etc/chargeplan/config");
    copy_string(cfg->db_path, sizeof(cfg->db_path), "/var/lib/chargeplan/chargeplan.db");
}

static int parse_threshold(const char *value, int *out)
{
    return cp_parse_int(value, 0, 100, out);
}

static int apply_key_value(struct cp_config *cfg, const char *key, const char *value)
{
    if (strcmp(key, "battery") == 0) {
        return copy_string(cfg->battery, sizeof(cfg->battery), value);
    }
    if (strcmp(key, "ac_adapter") == 0) {
        return copy_string(cfg->ac_adapter, sizeof(cfg->ac_adapter), value);
    }
    if (strcmp(key, "normal_start") == 0) {
        return parse_threshold(value, &cfg->normal_thresholds.start);
    }
    if (strcmp(key, "normal_stop") == 0) {
        return parse_threshold(value, &cfg->normal_thresholds.stop);
    }
    if (strcmp(key, "full_start") == 0) {
        return parse_threshold(value, &cfg->full_thresholds.start);
    }
    if (strcmp(key, "full_stop") == 0) {
        return parse_threshold(value, &cfg->full_thresholds.stop);
    }
    if (strcmp(key, "prep_window_minutes") == 0) {
        return cp_parse_int(value, 1, 1440, &cfg->prep_window_minutes);
    }
    if (strcmp(key, "min_unplug_samples") == 0) {
        return cp_parse_int(value, 1, 10000, &cfg->min_unplug_samples);
    }
    if (strcmp(key, "max_unplug_stdev_minutes") == 0) {
        return cp_parse_int(value, 0, 1440, &cfg->max_unplug_stdev_minutes);
    }
    if (strcmp(key, "history_days") == 0) {
        return cp_parse_int(value, 1, 3650, &cfg->history_days);
    }
    if (strcmp(key, "charge_rate_safety_minutes") == 0) {
        return cp_parse_int(value, 0, 240, &cfg->charge_rate_safety_minutes);
    }
    if (strcmp(key, "recency_half_life_days") == 0) {
        return cp_parse_int(value, 1, 3650, &cfg->recency_half_life_days);
    }
    if (strcmp(key, "ready_match_window_minutes") == 0) {
        return cp_parse_int(value, 1, 720, &cfg->ready_match_window_minutes);
    }
    if (strcmp(key, "ready_max_shift_minutes") == 0) {
        return cp_parse_int(value, 0, 720, &cfg->ready_max_shift_minutes);
    }
    if (strcmp(key, "daemon_tick_minutes") == 0) {
        return cp_parse_int(value, 1, 1440, &cfg->daemon_tick_minutes);
    }
    if (strcmp(key, "event_debounce_ms") == 0) {
        return cp_parse_int(value, 0, 60000, &cfg->event_debounce_ms);
    }
    if (strcmp(key, "backend") == 0) {
        return cp_backend_from_string(value, &cfg->backend);
    }
    if (strcmp(key, "db_path") == 0) {
        return copy_string(cfg->db_path, sizeof(cfg->db_path), value);
    }
    errno = EINVAL;
    return -1;
}

int cp_config_load(struct cp_config *cfg, const char *path)
{
    FILE *f;
    char line[512];
    const char *actual_path = path ? path : cfg->config_path;
    unsigned long line_number = 0;

    if (path && copy_string(cfg->config_path, sizeof(cfg->config_path), path) != 0) {
        return -1;
    }

    f = fopen(actual_path, "r");
    if (!f) {
        if (errno == ENOENT && !path) {
            return cp_config_validate(cfg);
        }
        return -1;
    }

    while (fgets(line, sizeof(line), f)) {
        char *trimmed;
        char *eq;
        char *key;
        char *value;

        line_number++;
        if (!strchr(line, '\n') && strlen(line) == sizeof(line) - 1) {
            fprintf(stderr, "chargeplan: config %s:%lu: line is too long\n", actual_path, line_number);
            fclose(f);
            errno = EOVERFLOW;
            return -1;
        }
        trimmed = cp_trim(line);
        if (*trimmed == '\0' || *trimmed == '#') {
            continue;
        }
        eq = strchr(trimmed, '=');
        if (!eq) {
            fprintf(stderr, "chargeplan: config %s:%lu: expected key=value\n", actual_path, line_number);
            fclose(f);
            errno = EINVAL;
            return -1;
        }
        *eq = '\0';
        key = cp_trim(trimmed);
        value = cp_trim(eq + 1);
        if (apply_key_value(cfg, key, value) != 0) {
            int saved_errno = errno;

            fprintf(stderr, "chargeplan: config %s:%lu: invalid key or value for '%s'\n",
                actual_path, line_number, key);
            fclose(f);
            errno = saved_errno;
            return -1;
        }
    }
    if (ferror(f)) {
        fclose(f);
        return -1;
    }
    fclose(f);
    return cp_config_validate(cfg);
}

static int validate_thresholds(struct cp_thresholds thresholds)
{
    if (thresholds.start < 0 || thresholds.start > 100 || thresholds.stop < 0 || thresholds.stop > 100) {
        errno = ERANGE;
        return -1;
    }
    if (thresholds.start > thresholds.stop) {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

int cp_config_validate(const struct cp_config *cfg)
{
    if (cfg->battery[0] == '\0' || cfg->ac_adapter[0] == '\0') {
        errno = EINVAL;
        return -1;
    }
    if (validate_thresholds(cfg->normal_thresholds) != 0 ||
        validate_thresholds(cfg->full_thresholds) != 0) {
        return -1;
    }
    if (cfg->normal_thresholds.start > cfg->full_thresholds.start ||
        cfg->normal_thresholds.stop > cfg->full_thresholds.stop) {
        errno = EINVAL;
        return -1;
    }
    if (cfg->prep_window_minutes <= 0 || cfg->min_unplug_samples <= 0 ||
        cfg->history_days <= 0 || cfg->daemon_tick_minutes <= 0 ||
        cfg->event_debounce_ms < 0 ||
        cfg->max_unplug_stdev_minutes < 0 ||
        cfg->charge_rate_safety_minutes < 0 ||
        cfg->recency_half_life_days <= 0 ||
        cfg->ready_match_window_minutes <= 0 ||
        cfg->ready_max_shift_minutes < 0 ||
        cfg->ready_max_shift_minutes > cfg->ready_match_window_minutes) {
        errno = EINVAL;
        return -1;
    }
    if (cfg->backend != CP_BACKEND_AUTO && cfg->backend != CP_BACKEND_SYSFS && cfg->backend != CP_BACKEND_TLP) {
        errno = EINVAL;
        return -1;
    }
    if (cfg->db_path[0] == '\0') {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

void cp_config_print(const struct cp_config *cfg)
{
    printf("battery=%s\n", cfg->battery);
    printf("ac_adapter=%s\n", cfg->ac_adapter);
    printf("normal_start=%d\n", cfg->normal_thresholds.start);
    printf("normal_stop=%d\n", cfg->normal_thresholds.stop);
    printf("full_start=%d\n", cfg->full_thresholds.start);
    printf("full_stop=%d\n", cfg->full_thresholds.stop);
    printf("prep_window_minutes=%d\n", cfg->prep_window_minutes);
    printf("min_unplug_samples=%d\n", cfg->min_unplug_samples);
    printf("max_unplug_stdev_minutes=%d\n", cfg->max_unplug_stdev_minutes);
    printf("history_days=%d\n", cfg->history_days);
    printf("charge_rate_safety_minutes=%d\n", cfg->charge_rate_safety_minutes);
    printf("recency_half_life_days=%d\n", cfg->recency_half_life_days);
    printf("ready_match_window_minutes=%d\n", cfg->ready_match_window_minutes);
    printf("ready_max_shift_minutes=%d\n", cfg->ready_max_shift_minutes);
    printf("daemon_tick_minutes=%d\n", cfg->daemon_tick_minutes);
    printf("event_debounce_ms=%d\n", cfg->event_debounce_ms);
    printf("backend=%s\n", cp_backend_string(cfg->backend));
    printf("config_path=%s\n", cfg->config_path);
    printf("db_path=%s\n", cfg->db_path);
}
