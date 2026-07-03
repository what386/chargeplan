#define _POSIX_C_SOURCE 200809L

#include "predictor.h"

#include "cron.h"
#include "power.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int cmp_int(const void *a, const void *b)
{
    int ia = *(const int *)a;
    int ib = *(const int *)b;

    return (ia > ib) - (ia < ib);
}

const char *cp_prediction_state_string(enum cp_prediction_state state)
{
    switch (state) {
    case CP_PREDICTION_READY:
        return "ready";
    case CP_PREDICTION_INSUFFICIENT_DATA:
        return "insufficient-data";
    case CP_PREDICTION_UNRELIABLE:
        return "unreliable";
    case CP_PREDICTION_NOT_APPLICABLE:
        return "not-applicable";
    }
    return "unknown";
}

static void set_reason(struct cp_prediction *prediction, const char *fmt, int value)
{
    snprintf(prediction->reason, sizeof(prediction->reason), fmt, value);
}

static void set_reason2(struct cp_prediction *prediction, const char *fmt, int a, int b)
{
    snprintf(prediction->reason, sizeof(prediction->reason), fmt, a, b);
}

static struct cp_prediction normal_prediction(
    const struct cp_power_sample *sample,
    enum cp_prediction_state state,
    const char *reason
)
{
    struct cp_prediction prediction;

    memset(&prediction, 0, sizeof(prediction));
    prediction.mode = CP_MODE_NORMAL;
    prediction.state = state;
    prediction.battery_status = sample ? sample->status : CP_BATTERY_UNKNOWN;
    prediction.confidence = 0;
    snprintf(prediction.reason, sizeof(prediction.reason), "%s", reason);
    return prediction;
}

static size_t collect_minutes(
    const struct cp_history *history,
    int weekday,
    bool all_weekdays,
    int *minutes
)
{
    size_t count = 0;

    for (size_t i = 0; i < history->unplug_count; i++) {
        if (all_weekdays || history->unplugs[i].weekday == weekday) {
            minutes[count++] = history->unplugs[i].minute_of_day;
        }
    }
    return count;
}

static void compute_median_and_rough_dev(int *minutes, size_t count, int *median_out, int *rough_dev_out)
{
    long total_abs_dev = 0;
    int median;

    if (count == 0) {
        *median_out = 0;
        *rough_dev_out = 0;
        return;
    }

    qsort(minutes, count, sizeof(*minutes), cmp_int);
    median = count % 2 == 1
        ? minutes[count / 2]
        : (minutes[count / 2 - 1] + minutes[count / 2]) / 2;
    for (size_t i = 0; i < count; i++) {
        int diff = minutes[i] - median;

        total_abs_dev += diff < 0 ? -diff : diff;
    }

    *median_out = median;
    *rough_dev_out = (int)(total_abs_dev / (long)count);
}

static time_t local_day_time(time_t base, int days_offset, int minute_of_day)
{
    struct tm tmv;

    if (!localtime_r(&base, &tmv)) {
        return 0;
    }
    tmv.tm_sec = 0;
    tmv.tm_min = minute_of_day % 60;
    tmv.tm_hour = minute_of_day / 60;
    tmv.tm_mday += days_offset;
    tmv.tm_isdst = -1;
    return mktime(&tmv);
}

static time_t set_local_minute(time_t base, int minute_of_day)
{
    struct tm tmv;

    if (!localtime_r(&base, &tmv)) {
        return 0;
    }
    tmv.tm_sec = 0;
    tmv.tm_min = minute_of_day % 60;
    tmv.tm_hour = minute_of_day / 60;
    tmv.tm_isdst = -1;
    return mktime(&tmv);
}

static time_t weekly_next_occurrence(time_t now, int weekday, int minute_of_day)
{
    struct tm now_tm;
    int days;
    time_t candidate;

    if (!localtime_r(&now, &now_tm)) {
        return 0;
    }
    days = (weekday - now_tm.tm_wday + 7) % 7;
    candidate = local_day_time(now, days, minute_of_day);
    if (candidate <= now) {
        candidate = local_day_time(now, days + 7, minute_of_day);
    }
    return candidate;
}

static time_t next_prep_wakeup(time_t now, int current_weekday, int target_weekday, int prep_minute)
{
    int days = (target_weekday - current_weekday + 7) % 7;
    time_t candidate = local_day_time(now, days, prep_minute);

    if (candidate <= now) {
        candidate = local_day_time(now, days + 7, prep_minute);
    }
    return candidate;
}

static int estimate_recent_charge_rate(const struct cp_history *history)
{
    long total = 0;
    int count = 0;
    size_t start = history->charge_rate_count > 8 ? history->charge_rate_count - 8 : 0;

    for (size_t i = start; i < history->charge_rate_count; i++) {
        int rate = history->charge_rates[i].percent_per_hour;

        if (rate > 0 && rate <= 300) {
            total += rate;
            count++;
        }
    }
    return count > 0 ? (int)((total + count / 2) / count) : 0;
}

static int estimate_power_charge_rate(const struct cp_power_sample *sample)
{
    double rate;

    if (sample->power_now_uw <= 0 || sample->energy_full_uwh <= 0) {
        return 0;
    }
    rate = ((double)sample->power_now_uw * 100.0) / (double)sample->energy_full_uwh;
    if (rate < 1.0 || rate > 300.0) {
        return 0;
    }
    return (int)(rate + 0.5);
}

static int charge_prep_minutes(
    const struct cp_config *cfg,
    const struct cp_power_sample *sample,
    const struct cp_history *history,
    int *rate_out
)
{
    int rate = estimate_recent_charge_rate(history);
    int missing_percent = cfg->full_thresholds.stop - sample->capacity;
    int minutes;

    if (rate <= 0) {
        rate = estimate_power_charge_rate(sample);
    }
    *rate_out = rate;
    if (rate <= 0 || missing_percent <= 0) {
        return cfg->prep_window_minutes;
    }
    minutes = (missing_percent * 60 + rate - 1) / rate;
    minutes += cfg->charge_rate_safety_minutes;
    if (minutes > 1439) {
        minutes = 1439;
    }
    return minutes < 1 ? 1 : minutes;
}

static int blended_minute_of_day(int target_minute, int observed_minute, int target_weight, int history_weight)
{
    int diff = observed_minute - target_minute;
    int weight_sum = target_weight + history_weight;

    if (weight_sum <= 0) {
        return target_minute;
    }
    if (diff > 720) {
        diff -= 1440;
    } else if (diff < -720) {
        diff += 1440;
    }
    target_minute += (diff * history_weight + weight_sum / 2) / weight_sum;
    while (target_minute < 0) {
        target_minute += 1440;
    }
    while (target_minute >= 1440) {
        target_minute -= 1440;
    }
    return target_minute;
}

static struct cp_prediction predict_from_history(
    const struct cp_config *cfg,
    const struct cp_power_sample *sample,
    const struct cp_history *history
)
{
    int *minutes;
    size_t count = 0;
    struct tm now_tm;
    int median;
    long total_abs_dev = 0;
    int rough_dev;
    int prep_start;
    int prep_minutes;
    int charge_rate;
    time_t median_time;
    time_t prep_time;
    struct cp_prediction prediction;
    bool fallback_all_weekdays = false;

    if (!sample->ac_online) {
        return normal_prediction(sample, CP_PREDICTION_NOT_APPLICABLE, "AC is not connected");
    }
    if (sample->capacity >= cfg->full_thresholds.stop) {
        prediction = normal_prediction(sample, CP_PREDICTION_NOT_APPLICABLE, "battery already near full threshold");
        prediction.threshold_reached = true;
        return prediction;
    }
    if (!localtime_r(&sample->timestamp, &now_tm)) {
        return normal_prediction(sample, CP_PREDICTION_NOT_APPLICABLE, "could not read local time");
    }

    minutes = calloc(history->unplug_count ? history->unplug_count : 1, sizeof(*minutes));
    if (!minutes) {
        return normal_prediction(sample, CP_PREDICTION_NOT_APPLICABLE, "could not allocate predictor history");
    }

    count = collect_minutes(history, now_tm.tm_wday, false, minutes);
    if (count < (size_t)cfg->min_unplug_samples) {
        count = collect_minutes(history, now_tm.tm_wday, true, minutes);
        fallback_all_weekdays = true;
        if (count < (size_t)cfg->min_unplug_samples) {
            free(minutes);
            prediction = normal_prediction(sample, CP_PREDICTION_INSUFFICIENT_DATA, "not enough unplug samples yet");
            return prediction;
        }
    }
    if (count == 0) {
        free(minutes);
        prediction = normal_prediction(sample, CP_PREDICTION_INSUFFICIENT_DATA, "not enough unplug samples yet");
        return prediction;
    }

    qsort(minutes, count, sizeof(*minutes), cmp_int);
    median = count % 2 == 1
        ? minutes[count / 2]
        : (minutes[count / 2 - 1] + minutes[count / 2]) / 2;

    for (size_t i = 0; i < count; i++) {
        int diff = minutes[i] - median;
        total_abs_dev += diff < 0 ? -diff : diff;
    }
    rough_dev = (int)(total_abs_dev / (long)count);
    free(minutes);

    if (rough_dev > cfg->max_unplug_stdev_minutes) {
        prediction = normal_prediction(sample, CP_PREDICTION_UNRELIABLE, "unplug history is too inconsistent");
        prediction.next_wakeup = 0;
        return prediction;
    }

    prep_minutes = charge_prep_minutes(cfg, sample, history, &charge_rate);
    prep_start = median - prep_minutes;
    while (prep_start < 0) {
        prep_start += 1440;
    }
    median_time = local_day_time(sample->timestamp, 0, median);
    prep_time = median - prep_minutes >= 0
        ? local_day_time(sample->timestamp, 0, median - prep_minutes)
        : local_day_time(sample->timestamp, -1, prep_start);

    memset(&prediction, 0, sizeof(prediction));
    prediction.mode = CP_MODE_NORMAL;
    prediction.state = CP_PREDICTION_READY;
    prediction.battery_status = sample->status;
    if (fallback_all_weekdays) {
        prediction.confidence = 45 + (int)(count < 20 ? count : 20);
        if (prediction.confidence > 65) {
            prediction.confidence = 65;
        }
    } else {
        prediction.confidence = 70 + (int)(count < 20 ? count : 20);
        if (prediction.confidence > 95) {
            prediction.confidence = 95;
        }
    }

    if (sample->timestamp >= prep_time && sample->timestamp <= median_time) {
        int mins = (int)((median_time - sample->timestamp) / 60);

        prediction.mode = CP_MODE_FULL;
        if (charge_rate > 0) {
            set_reason2(&prediction, "usual unplug window starts in %d minutes; estimated charge prep is %d minutes", mins < 0 ? 0 : mins, prep_minutes);
        } else if (fallback_all_weekdays) {
            set_reason(&prediction, "warming up: usual unplug window starts in %d minutes", mins < 0 ? 0 : mins);
        } else {
            set_reason(&prediction, "usual unplug window starts in %d minutes", mins < 0 ? 0 : mins);
        }
        prediction.next_wakeup = median_time + 30 * 60;
        return prediction;
    }

    if (sample->timestamp < prep_time) {
        int mins = (int)((prep_time - sample->timestamp) / 60);

        prediction.next_wakeup = prep_time;
        if (charge_rate > 0) {
            set_reason2(&prediction, "next check scheduled in %d minutes using %d%%/hour charge rate", mins, charge_rate);
        } else if (fallback_all_weekdays) {
            set_reason(&prediction, "warming up: next check scheduled in %d minutes", mins);
        } else {
            set_reason(&prediction, "next check scheduled for start of prep window in %d minutes", mins);
        }
        return prediction;
    }

    prediction.next_wakeup = next_prep_wakeup(
        sample->timestamp,
        now_tm.tm_wday,
        now_tm.tm_wday,
        prep_start
    );
    snprintf(
        prediction.reason,
        sizeof(prediction.reason),
        "%s",
        fallback_all_weekdays ? "warming up: outside usual unplug prep window" : "outside usual unplug prep window"
    );
    return prediction;
}

struct ready_candidate {
    time_t raw_time;
    int weekday;
    int minute_of_day;
    enum cp_ready_target_kind kind;
    const struct cp_ready_target *target;
};

static bool choose_ready_candidate(
    const struct cp_ready_targets *ready_targets,
    time_t now,
    struct ready_candidate *choice
)
{
    bool have_choice = false;

    for (size_t i = 0; i < ready_targets->count; i++) {
        const struct cp_ready_target *target = &ready_targets->items[i];
        struct cp_cron_schedule schedule;
        time_t candidate_time = 0;
        int weekday = target->weekday;
        int minute_of_day = target->minute_of_day;

        if (target->kind == CP_READY_TARGET_WEEKLY) {
            if (weekday < 0 || weekday > 6 || minute_of_day < 0 || minute_of_day > 1439) {
                continue;
            }
            candidate_time = weekly_next_occurrence(now, weekday, minute_of_day);
        } else {
            if (cp_cron_parse(target->cron_expr, &schedule) != 0) {
                continue;
            }
            candidate_time = cp_cron_next_occurrence(&schedule, now);
            if (candidate_time > 0) {
                struct tm tmv;

                if (!localtime_r(&candidate_time, &tmv)) {
                    continue;
                }
                weekday = tmv.tm_wday;
                minute_of_day = tmv.tm_hour * 60 + tmv.tm_min;
            }
        }

        if (candidate_time <= 0) {
            continue;
        }
        if (!have_choice || candidate_time < choice->raw_time) {
            choice->raw_time = candidate_time;
            choice->weekday = weekday;
            choice->minute_of_day = minute_of_day;
            choice->kind = target->kind;
            choice->target = target;
            have_choice = true;
        }
    }

    return have_choice;
}

static struct cp_prediction predict_from_ready_targets(
    const struct cp_config *cfg,
    const struct cp_power_sample *sample,
    const struct cp_history *history,
    const struct cp_ready_targets *ready_targets
)
{
    struct ready_candidate choice;
    int *minutes;
    size_t count;
    int median = 0;
    int rough_dev = 0;
    int history_weight = 0;
    int target_weight = 12;
    int adjusted_minute;
    time_t adjusted_target_time;
    int prep_minutes;
    int charge_rate;
    struct cp_prediction prediction;
    bool used_fallback_weekdays = false;

    if (!choose_ready_candidate(ready_targets, sample->timestamp, &choice)) {
        return predict_from_history(cfg, sample, history);
    }

    minutes = calloc(history->unplug_count ? history->unplug_count : 1, sizeof(*minutes));
    if (!minutes) {
        return predict_from_history(cfg, sample, history);
    }
    count = collect_minutes(history, choice.weekday, false, minutes);
    if (count == 0) {
        count = collect_minutes(history, choice.weekday, true, minutes);
        used_fallback_weekdays = count > 0;
    }
    if (count > 0) {
        compute_median_and_rough_dev(minutes, count, &median, &rough_dev);
        history_weight = (int)count;
        if (history_weight > 24) {
            history_weight = 24;
        }
        if (used_fallback_weekdays && history_weight > 0) {
            history_weight = (history_weight + 1) / 2;
        }
        if (rough_dev > cfg->max_unplug_stdev_minutes && history_weight > 0) {
            history_weight = (history_weight + 1) / 2;
        }
    } else {
        median = choice.minute_of_day;
    }

    adjusted_minute = blended_minute_of_day(choice.minute_of_day, median, target_weight, history_weight);
    adjusted_target_time = set_local_minute(choice.raw_time, adjusted_minute);
    if (adjusted_target_time <= 0) {
        free(minutes);
        return normal_prediction(sample, CP_PREDICTION_NOT_APPLICABLE, "could not read local time");
    }

    prep_minutes = charge_prep_minutes(cfg, sample, history, &charge_rate);
    memset(&prediction, 0, sizeof(prediction));
    prediction.mode = CP_MODE_NORMAL;
    prediction.state = CP_PREDICTION_READY;
    prediction.battery_status = sample->status;
    prediction.confidence = 45 + (int)(count < 20 ? count : 20);
    if (count == 0) {
        prediction.confidence = 45;
    } else {
        if (used_fallback_weekdays) {
            prediction.confidence -= 5;
        }
        if (rough_dev > cfg->max_unplug_stdev_minutes) {
            prediction.confidence -= 10;
        }
    }
    if (prediction.confidence < 35) {
        prediction.confidence = 35;
    }
    if (prediction.confidence > 95) {
        prediction.confidence = 95;
    }

    if (adjusted_target_time <= sample->timestamp) {
        prediction.mode = CP_MODE_FULL;
        prediction.next_wakeup = sample->timestamp + 30 * 60;
        if (count == 0) {
            snprintf(prediction.reason, sizeof(prediction.reason), "ready target is due now");
        } else {
            snprintf(prediction.reason, sizeof(prediction.reason), "ready target has already drifted to %d minutes past midnight", adjusted_minute);
        }
        free(minutes);
        return prediction;
    }

    if (sample->timestamp >= adjusted_target_time - (time_t)prep_minutes * 60) {
        int mins = (int)((adjusted_target_time - sample->timestamp) / 60);

        prediction.mode = CP_MODE_FULL;
        if (charge_rate > 0) {
            set_reason2(&prediction, "ready target starts in %d minutes; estimated charge prep is %d minutes", mins < 0 ? 0 : mins, prep_minutes);
        } else {
            set_reason(&prediction, "ready target starts in %d minutes", mins < 0 ? 0 : mins);
        }
        prediction.next_wakeup = adjusted_target_time + 30 * 60;
        free(minutes);
        return prediction;
    }

    prediction.next_wakeup = adjusted_target_time - (time_t)prep_minutes * 60;
    if (charge_rate > 0) {
        set_reason2(&prediction, "next check scheduled in %d minutes using %d%%/hour charge rate", (int)((prediction.next_wakeup - sample->timestamp) / 60), charge_rate);
    } else {
        set_reason(&prediction, "next check scheduled for ready target prep in %d minutes", (int)((prediction.next_wakeup - sample->timestamp) / 60));
    }
    free(minutes);
    return prediction;
}

struct cp_prediction cp_predictor_decide(
    const struct cp_config *cfg,
    const struct cp_power_sample *sample,
    const struct cp_history *history,
    const struct cp_ready_targets *ready_targets
)
{
    if (!sample->ac_online) {
        return normal_prediction(sample, CP_PREDICTION_NOT_APPLICABLE, "AC is not connected");
    }
    if (sample->capacity >= cfg->full_thresholds.stop) {
        struct cp_prediction prediction = normal_prediction(sample, CP_PREDICTION_NOT_APPLICABLE, "battery already near full threshold");

        prediction.threshold_reached = true;
        return prediction;
    }
    if (ready_targets && ready_targets->count > 0) {
        return predict_from_ready_targets(cfg, sample, history, ready_targets);
    }
    return predict_from_history(cfg, sample, history);
}
