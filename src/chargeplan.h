#ifndef CHARGEPLAN_H
#define CHARGEPLAN_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <time.h>

enum cp_battery_status {
    CP_BATTERY_UNKNOWN,
    CP_BATTERY_CHARGING,
    CP_BATTERY_DISCHARGING,
    CP_BATTERY_FULL,
    CP_BATTERY_NOT_CHARGING
};

enum cp_charge_mode {
    CP_MODE_NORMAL,
    CP_MODE_FULL
};

enum cp_threshold_backend {
    CP_BACKEND_AUTO,
    CP_BACKEND_SYSFS,
    CP_BACKEND_TLP
};

enum cp_prediction_state {
    CP_PREDICTION_READY,
    CP_PREDICTION_INSUFFICIENT_DATA,
    CP_PREDICTION_UNRELIABLE,
    CP_PREDICTION_NOT_APPLICABLE
};

enum cp_prediction_source {
    CP_PREDICTION_SOURCE_NONE,
    CP_PREDICTION_SOURCE_READY_TARGET,
    CP_PREDICTION_SOURCE_WEEKDAY_HISTORY,
    CP_PREDICTION_SOURCE_GLOBAL_FALLBACK
};

enum cp_charge_rate_source {
    CP_CHARGE_RATE_NONE,
    CP_CHARGE_RATE_LIVE,
    CP_CHARGE_RATE_OBSERVED,
    CP_CHARGE_RATE_CONSERVATIVE
};

enum cp_ready_target_kind {
    CP_READY_TARGET_WEEKLY,
    CP_READY_TARGET_CRON
};

struct cp_thresholds {
    int start;
    int stop;
};

struct cp_power_sample {
    time_t timestamp;
    bool ac_online;
    int capacity;
    enum cp_battery_status status;
    int power_now_uw;
    int energy_now_uwh;
    int energy_full_uwh;
    int current_now_ua;
    int charge_now_uah;
    int charge_full_uah;
    int charge_rate_percent_per_hour;
};

struct cp_unplug_event {
    time_t timestamp;
    int weekday;
    int minute_of_day;
    int capacity;
};

struct cp_charge_rate_observation {
    time_t timestamp;
    int percent_per_hour;
};

struct cp_history {
    struct cp_unplug_event *unplugs;
    size_t unplug_count;
    struct cp_charge_rate_observation *charge_rates;
    size_t charge_rate_count;
};

struct cp_ready_target {
    int64_t id;
    time_t created_at;
    enum cp_ready_target_kind kind;
    int weekday;
    int minute_of_day;
    char cron_expr[128];
};

struct cp_ready_targets {
    struct cp_ready_target *items;
    size_t count;
};

struct cp_prediction {
    enum cp_charge_mode mode;
    enum cp_prediction_state state;
    enum cp_battery_status battery_status;
    int confidence;
    bool threshold_reached;
    char reason[128];
    time_t next_wakeup;
    enum cp_prediction_source source;
    time_t target_time;
    time_t raw_target_time;
    size_t sample_count;
    int deviation_minutes;
    int prep_minutes;
    int charge_rate_percent_per_hour;
    enum cp_charge_rate_source charge_rate_source;
    bool adapted;
    bool evidence_reliable;
};

#endif
