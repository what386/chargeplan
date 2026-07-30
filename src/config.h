#ifndef CHARGEPLAN_CONFIG_H
#define CHARGEPLAN_CONFIG_H

#include "chargeplan.h"

struct cp_config {
    char battery[32];
    char ac_adapter[32];

    struct cp_thresholds normal_thresholds;
    struct cp_thresholds full_thresholds;

    int prep_window_minutes;
    int min_unplug_samples;
    int max_unplug_stdev_minutes;
    int history_days;
    int charge_rate_safety_minutes;
    int recency_half_life_days;
    int ready_match_window_minutes;
    int ready_max_shift_minutes;

    int daemon_tick_minutes;
    int event_debounce_ms;

    enum cp_threshold_backend backend;

    char config_path[256];
    char db_path[256];
};

void cp_config_defaults(struct cp_config *cfg);
int cp_config_load(struct cp_config *cfg, const char *path);
int cp_config_validate(const struct cp_config *cfg);
void cp_config_print(const struct cp_config *cfg);
const char *cp_backend_string(enum cp_threshold_backend backend);
int cp_backend_from_string(const char *value, enum cp_threshold_backend *out);

#endif
