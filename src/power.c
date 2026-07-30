#define _POSIX_C_SOURCE 200809L

#include "power.h"

#include "utils.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static const char *sysfs_root(void)
{
    const char *root = getenv("CHARGEPLAN_SYSFS_ROOT");
    return root && *root ? root : "/sys/class/power_supply";
}

static int path_join(char *buf, size_t buflen, const char *a, const char *b, const char *c)
{
    if (snprintf(buf, buflen, "%s/%s/%s", a, b, c) >= (int)buflen) {
        errno = ENAMETOOLONG;
        return -1;
    }
    return 0;
}

static int read_optional_supply_int(const char *supply, const char *name)
{
    char path[512];
    int value;

    if (path_join(path, sizeof(path), sysfs_root(), supply, name) != 0) {
        return 0;
    }
    if (cp_read_file_int(path, &value) != 0) {
        return 0;
    }
    return value > 0 ? value : 0;
}

static int read_optional_supply_magnitude(const char *supply, const char *name)
{
    char path[512];
    int value;

    if (path_join(path, sizeof(path), sysfs_root(), supply, name) != 0 ||
        cp_read_file_int(path, &value) != 0 || value == INT_MIN) {
        return 0;
    }
    if (value < 0) {
        value = -value;
    }
    return value > 0 ? value : 0;
}

static int read_supply_type(const char *name, char *buf, size_t buflen)
{
    char path[512];

    if (path_join(path, sizeof(path), sysfs_root(), name, "type") != 0) {
        return -1;
    }
    return cp_read_file_string(path, buf, buflen);
}

static int detect_supply(char *buf, size_t buflen, const char *wanted_type)
{
    DIR *dir = opendir(sysfs_root());
    struct dirent *ent;
    char best[256] = "";

    if (!dir) {
        return -1;
    }
    while ((ent = readdir(dir)) != NULL) {
        char type[64];

        if (ent->d_name[0] == '.') {
            continue;
        }
        if (read_supply_type(ent->d_name, type, sizeof(type)) != 0) {
            continue;
        }
        if (strcmp(type, wanted_type) == 0) {
            if (best[0] == '\0' || strcmp(ent->d_name, best) < 0) {
                snprintf(best, sizeof(best), "%s", ent->d_name);
            }
        }
    }
    closedir(dir);
    if (best[0] != '\0') {
        if (snprintf(buf, buflen, "%s", best) >= (int)buflen) {
            errno = ENAMETOOLONG;
            return -1;
        }
        return 0;
    }
    errno = ENOENT;
    return -1;
}

static int detect_online_supply(char *buf, size_t buflen)
{
    DIR *dir = opendir(sysfs_root());
    struct dirent *ent;
    char best[256] = "";
    int best_priority = 2;

    if (!dir) {
        return -1;
    }
    while ((ent = readdir(dir)) != NULL) {
        char type[64];
        char path[512];
        int priority;

        if (ent->d_name[0] == '.' || read_supply_type(ent->d_name, type, sizeof(type)) != 0 ||
            strcmp(type, "Battery") == 0 ||
            path_join(path, sizeof(path), sysfs_root(), ent->d_name, "online") != 0 ||
            access(path, R_OK) != 0) {
            continue;
        }
        priority = strncmp(type, "USB", 3) == 0 ? 0 : 1;
        if (priority < best_priority ||
            (priority == best_priority && (best[0] == '\0' || strcmp(ent->d_name, best) < 0))) {
            snprintf(best, sizeof(best), "%s", ent->d_name);
            best_priority = priority;
        }
    }
    closedir(dir);
    if (best[0] == '\0') {
        errno = ENOENT;
        return -1;
    }
    if (snprintf(buf, buflen, "%s", best) >= (int)buflen) {
        errno = ENAMETOOLONG;
        return -1;
    }
    return 0;
}

int cp_power_detect_ac_adapter(char *buf, size_t buflen)
{
    if (detect_supply(buf, buflen, "Mains") == 0) {
        return 0;
    }
    return detect_online_supply(buf, buflen);
}

int cp_power_detect_battery(char *buf, size_t buflen)
{
    return detect_supply(buf, buflen, "Battery");
}

int cp_power_resolve_battery(const struct cp_config *cfg, char *buf, size_t buflen)
{
    if (strcmp(cfg->battery, "auto") == 0) {
        return cp_power_detect_battery(buf, buflen);
    }
    if (snprintf(buf, buflen, "%s", cfg->battery) >= (int)buflen) {
        errno = ENAMETOOLONG;
        return -1;
    }
    return 0;
}

int cp_power_resolve_ac_adapter(const struct cp_config *cfg, char *buf, size_t buflen)
{
    if (strcmp(cfg->ac_adapter, "auto") == 0) {
        return cp_power_detect_ac_adapter(buf, buflen);
    }
    if (snprintf(buf, buflen, "%s", cfg->ac_adapter) >= (int)buflen) {
        errno = ENAMETOOLONG;
        return -1;
    }
    return 0;
}

const char *cp_battery_status_string(enum cp_battery_status status)
{
    switch (status) {
    case CP_BATTERY_CHARGING:
        return "Charging";
    case CP_BATTERY_DISCHARGING:
        return "Discharging";
    case CP_BATTERY_FULL:
        return "Full";
    case CP_BATTERY_NOT_CHARGING:
        return "Not charging";
    case CP_BATTERY_UNKNOWN:
        return "Unknown";
    }
    return "Unknown";
}

enum cp_battery_status cp_battery_status_from_string(const char *status)
{
    if (strcmp(status, "Charging") == 0) {
        return CP_BATTERY_CHARGING;
    }
    if (strcmp(status, "Discharging") == 0) {
        return CP_BATTERY_DISCHARGING;
    }
    if (strcmp(status, "Full") == 0) {
        return CP_BATTERY_FULL;
    }
    if (strcmp(status, "Not charging") == 0 || strcmp(status, "Not Charging") == 0) {
        return CP_BATTERY_NOT_CHARGING;
    }
    return CP_BATTERY_UNKNOWN;
}

const char *cp_charge_mode_string(enum cp_charge_mode mode)
{
    switch (mode) {
    case CP_MODE_NORMAL:
        return "normal";
    case CP_MODE_FULL:
        return "full";
    }
    return "unknown";
}

int cp_power_read_sample(const struct cp_config *cfg, struct cp_power_sample *sample)
{
    char ac[32];
    char bat[32];
    char path[512];
    char status[64];
    int online;

    memset(sample, 0, sizeof(*sample));
    if (cp_power_resolve_ac_adapter(cfg, ac, sizeof(ac)) != 0 ||
        cp_power_resolve_battery(cfg, bat, sizeof(bat)) != 0) {
        return -1;
    }

    if (path_join(path, sizeof(path), sysfs_root(), ac, "online") != 0 ||
        cp_read_file_int(path, &online) != 0) {
        return -1;
    }
    if (path_join(path, sizeof(path), sysfs_root(), bat, "capacity") != 0 ||
        cp_read_file_int(path, &sample->capacity) != 0) {
        return -1;
    }
    if (sample->capacity < 0 || sample->capacity > 100) {
        errno = ERANGE;
        return -1;
    }
    if (path_join(path, sizeof(path), sysfs_root(), bat, "status") != 0 ||
        cp_read_file_string(path, status, sizeof(status)) != 0) {
        return -1;
    }

    sample->timestamp = time(NULL);
    sample->ac_online = online != 0;
    sample->status = cp_battery_status_from_string(status);
    sample->power_now_uw = read_optional_supply_int(bat, "power_now");
    sample->energy_now_uwh = read_optional_supply_int(bat, "energy_now");
    sample->energy_full_uwh = read_optional_supply_int(bat, "energy_full");
    sample->current_now_ua = read_optional_supply_magnitude(bat, "current_now");
    sample->charge_now_uah = read_optional_supply_int(bat, "charge_now");
    sample->charge_full_uah = read_optional_supply_int(bat, "charge_full");
    sample->charge_rate_percent_per_hour = 0;
    return 0;
}

static int threshold_path(const struct cp_config *cfg, char *buf, size_t buflen, bool start)
{
    char bat[32];
    const char *primary = start ? "charge_control_start_threshold" : "charge_control_end_threshold";
    const char *alias = start ? "charge_start_threshold" : "charge_stop_threshold";

    if (cp_power_resolve_battery(cfg, bat, sizeof(bat)) != 0) {
        return -1;
    }
    if (path_join(buf, buflen, sysfs_root(), bat, primary) != 0) {
        return -1;
    }
    if (access(buf, F_OK) == 0) {
        return 0;
    }
    if (path_join(buf, buflen, sysfs_root(), bat, alias) != 0) {
        return -1;
    }
    if (access(buf, F_OK) == 0) {
        return 0;
    }
    errno = ENOENT;
    return -1;
}

bool cp_power_sysfs_thresholds_available(const struct cp_config *cfg)
{
    char path[512];

    return threshold_path(cfg, path, sizeof(path), true) == 0 &&
           threshold_path(cfg, path, sizeof(path), false) == 0;
}

static int sysfs_get_thresholds(const struct cp_config *cfg, struct cp_thresholds *thresholds)
{
    char path[512];

    if (threshold_path(cfg, path, sizeof(path), true) != 0 ||
        cp_read_file_int(path, &thresholds->start) != 0) {
        return -1;
    }
    if (threshold_path(cfg, path, sizeof(path), false) != 0 ||
        cp_read_file_int(path, &thresholds->stop) != 0) {
        return -1;
    }
    return 0;
}

static int sysfs_set_thresholds(const struct cp_config *cfg, struct cp_thresholds thresholds)
{
    char start_path[512];
    char stop_path[512];
    struct cp_thresholds current = {-1, -1};
    bool have_current;

    if (threshold_path(cfg, start_path, sizeof(start_path), true) != 0 ||
        threshold_path(cfg, stop_path, sizeof(stop_path), false) != 0) {
        return -1;
    }
    have_current = sysfs_get_thresholds(cfg, &current) == 0;
    if (have_current &&
        current.start == thresholds.start &&
        current.stop == thresholds.stop) {
        return 0;
    }

    /*
     * The kernel requires start <= stop at every write.  Raise the stop
     * threshold before raising the start threshold, and lower the start
     * threshold before lowering the stop threshold.
     */
    if (have_current && thresholds.stop > current.stop &&
        cp_write_file_int(stop_path, thresholds.stop) != 0) {
        return -1;
    }
    if (current.start != thresholds.start && cp_write_file_int(start_path, thresholds.start) != 0) {
        return -1;
    }
    if ((!have_current || thresholds.stop < current.stop) &&
        current.stop != thresholds.stop && cp_write_file_int(stop_path, thresholds.stop) != 0) {
        return -1;
    }
    return 0;
}

int cp_power_get_thresholds(const struct cp_config *cfg, struct cp_thresholds *thresholds)
{
    if (cfg->backend == CP_BACKEND_TLP) {
        errno = ENOTSUP;
        return -1;
    }
    return sysfs_get_thresholds(cfg, thresholds);
}

static int tlp_set_thresholds(const struct cp_config *cfg, struct cp_thresholds thresholds)
{
    char bat[32];
    char start[16];
    char stop[16];
    char *argv[] = {"tlp", "setcharge", start, stop, bat, NULL};

    if (cp_power_resolve_battery(cfg, bat, sizeof(bat)) != 0) {
        return -1;
    }
    snprintf(start, sizeof(start), "%d", thresholds.start);
    snprintf(stop, sizeof(stop), "%d", thresholds.stop);
    return cp_run_subprocess(argv);
}

int cp_power_set_thresholds(const struct cp_config *cfg, struct cp_thresholds thresholds)
{
    if (thresholds.start < 0 || thresholds.start > 100 ||
        thresholds.stop < 0 || thresholds.stop > 100 ||
        thresholds.start > thresholds.stop) {
        errno = EINVAL;
        return -1;
    }

    if (cfg->backend == CP_BACKEND_SYSFS) {
        return sysfs_set_thresholds(cfg, thresholds);
    }
    if (cfg->backend == CP_BACKEND_TLP) {
        return tlp_set_thresholds(cfg, thresholds);
    }
    if (cp_power_sysfs_thresholds_available(cfg)) {
        return sysfs_set_thresholds(cfg, thresholds);
    }
    return tlp_set_thresholds(cfg, thresholds);
}

int cp_power_set_mode(const struct cp_config *cfg, enum cp_charge_mode mode)
{
    return cp_power_set_thresholds(
        cfg,
        mode == CP_MODE_FULL ? cfg->full_thresholds : cfg->normal_thresholds
    );
}
