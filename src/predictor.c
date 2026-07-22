#define _POSIX_C_SOURCE 200809L

#include "predictor.h"

#include "cron.h"
#include "power.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CP_TARGET_GRACE_MINUTES 30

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
    snprintf(prediction.reason, sizeof(prediction.reason), "%s", reason);
    return prediction;
}

static int circular_delta(int from, int to)
{
    int delta = to - from;

    if (delta > 720) {
        delta -= 1440;
    } else if (delta < -720) {
        delta += 1440;
    }
    return delta;
}

static int normalize_minute(int minute)
{
    while (minute < 0) {
        minute += 1440;
    }
    while (minute >= 1440) {
        minute -= 1440;
    }
    return minute;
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

static int circular_median_and_dev(const int *minutes, size_t count, int *median_out, int *dev_out)
{
    int *unwrapped;
    long best_dev = LONG_MAX;
    int best_median = 0;

    if (count == 0) {
        *median_out = 0;
        *dev_out = 0;
        return 0;
    }
    unwrapped = malloc(count * sizeof(*unwrapped));
    if (!unwrapped) {
        return -1;
    }
    for (size_t anchor_index = 0; anchor_index < count; anchor_index++) {
        int anchor = minutes[anchor_index];
        int median;
        long total = 0;

        for (size_t i = 0; i < count; i++) {
            unwrapped[i] = anchor + circular_delta(anchor, minutes[i]);
        }
        qsort(unwrapped, count, sizeof(*unwrapped), cmp_int);
        median = count % 2 == 1
            ? unwrapped[count / 2]
            : (unwrapped[count / 2 - 1] + unwrapped[count / 2]) / 2;
        for (size_t i = 0; i < count; i++) {
            int diff = unwrapped[i] - median;

            total += diff < 0 ? -diff : diff;
        }
        if (total < best_dev) {
            best_dev = total;
            best_median = normalize_minute(median);
        }
    }
    free(unwrapped);
    *median_out = best_median;
    *dev_out = (int)(best_dev / (long)count);
    return 0;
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

static time_t weekly_next_occurrence(time_t now, int weekday, int minute_of_day)
{
    struct tm tmv;
    int days;
    time_t candidate;

    if (!localtime_r(&now, &tmv)) {
        return 0;
    }
    days = (weekday - tmv.tm_wday + 7) % 7;
    candidate = local_day_time(now, days, minute_of_day);
    if (candidate <= now) {
        candidate = local_day_time(now, days + 7, minute_of_day);
    }
    return candidate;
}

static time_t weekly_previous_occurrence(time_t now, int weekday, int minute_of_day)
{
    struct tm tmv;
    int days;
    time_t candidate;

    if (!localtime_r(&now, &tmv)) {
        return 0;
    }
    days = (tmv.tm_wday - weekday + 7) % 7;
    candidate = local_day_time(now, -days, minute_of_day);
    if (candidate > now) {
        candidate = local_day_time(now, -days - 7, minute_of_day);
    }
    return candidate;
}

static time_t daily_next_occurrence(time_t now, int minute_of_day)
{
    time_t candidate = local_day_time(now, 0, minute_of_day);

    return candidate > now ? candidate : local_day_time(now, 1, minute_of_day);
}

static time_t daily_previous_occurrence(time_t now, int minute_of_day)
{
    time_t candidate = local_day_time(now, 0, minute_of_day);

    return candidate <= now ? candidate : local_day_time(now, -1, minute_of_day);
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
    return rate >= 1.0 && rate <= 300.0 ? (int)(rate + 0.5) : 0;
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
    minutes = (missing_percent * 60 + rate - 1) / rate + cfg->charge_rate_safety_minutes;
    return minutes > 1439 ? 1439 : (minutes < 1 ? 1 : minutes);
}

struct window_choice {
    bool found;
    bool active;
    bool fallback;
    time_t target;
    time_t transition;
    size_t sample_count;
    int target_minute;
    int deviation;
};

static void consider_window(
    struct window_choice *choice,
    time_t now,
    time_t target,
    int prep_minutes,
    size_t sample_count,
    int target_minute,
    int deviation,
    bool fallback
)
{
    time_t start;
    time_t end;
    bool active;
    time_t transition;

    if (target <= 0) {
        return;
    }
    start = target - (time_t)prep_minutes * 60;
    end = target + CP_TARGET_GRACE_MINUTES * 60;
    active = now >= start && now <= end;
    transition = active ? end : start;
    if (!active && transition <= now) {
        return;
    }
    if (!choice->found || (active && !choice->active) ||
        (active == choice->active && transition < choice->transition)) {
        choice->found = true;
        choice->active = active;
        choice->fallback = fallback;
        choice->target = target;
        choice->transition = transition;
        choice->sample_count = sample_count;
        choice->target_minute = target_minute;
        choice->deviation = deviation;
    }
}

static int prediction_confidence(size_t count, bool fallback, int deviation, const struct cp_config *cfg)
{
    int confidence = fallback ? 45 : 70;

    confidence += (int)(count < 20 ? count : 20);
    if (fallback && confidence > 65) {
        confidence = 65;
    }
    if (deviation > cfg->max_unplug_stdev_minutes) {
        confidence -= 10;
    }
    return confidence > 95 ? 95 : (confidence < 35 ? 35 : confidence);
}

static struct cp_prediction prediction_from_choice(
    const struct cp_config *cfg,
    const struct cp_power_sample *sample,
    const struct window_choice *choice,
    int prep_minutes,
    int charge_rate,
    bool declared
)
{
    struct cp_prediction prediction;
    int minutes;

    memset(&prediction, 0, sizeof(prediction));
    prediction.mode = choice->active ? CP_MODE_FULL : CP_MODE_NORMAL;
    prediction.state = CP_PREDICTION_READY;
    prediction.battery_status = sample->status;
    prediction.confidence = prediction_confidence(
        choice->sample_count, choice->fallback || declared, choice->deviation, cfg
    );
    prediction.next_wakeup = choice->transition;

    if (choice->active) {
        minutes = (int)((choice->target - sample->timestamp) / 60);
        if (minutes >= 0 && charge_rate > 0) {
            snprintf(prediction.reason, sizeof(prediction.reason),
                "%s%s starts in %d minutes; estimated charge prep is %d minutes",
                choice->fallback ? "warming up: " : "",
                declared ? "ready target" : "usual unplug window", minutes, prep_minutes);
        } else if (minutes >= 0) {
            snprintf(prediction.reason, sizeof(prediction.reason), "%s%s starts in %d minutes",
                choice->fallback ? "warming up: " : "",
                declared ? "ready target" : "usual unplug window", minutes);
        } else {
            snprintf(prediction.reason, sizeof(prediction.reason), "%s grace period has %d minutes remaining",
                declared ? "ready target" : "usual unplug window",
                (int)((choice->transition - sample->timestamp) / 60));
        }
    } else {
        minutes = (int)((choice->transition - sample->timestamp) / 60);
        if (charge_rate > 0) {
            snprintf(prediction.reason, sizeof(prediction.reason),
                "%snext check for %s scheduled in %d minutes using %d%%/hour charge rate",
                choice->fallback ? "warming up: " : "",
                declared ? "ready target" : "unplug window", minutes, charge_rate);
        } else {
            snprintf(prediction.reason, sizeof(prediction.reason),
                "%snext check for %s scheduled in %d minutes",
                choice->fallback ? "warming up: " : "",
                declared ? "ready target" : "unplug window", minutes);
        }
    }
    return prediction;
}

static struct cp_prediction predict_from_history(
    const struct cp_config *cfg,
    const struct cp_power_sample *sample,
    const struct cp_history *history
)
{
    int *minutes;
    int prep_minutes;
    int charge_rate;
    struct window_choice choice = {0};
    bool saw_enough = false;
    bool saw_reliable = false;

    minutes = malloc((history->unplug_count ? history->unplug_count : 1) * sizeof(*minutes));
    if (!minutes) {
        return normal_prediction(sample, CP_PREDICTION_NOT_APPLICABLE, "could not allocate predictor history");
    }
    prep_minutes = charge_prep_minutes(cfg, sample, history, &charge_rate);
    for (int weekday = 0; weekday < 7; weekday++) {
        size_t count = collect_minutes(history, weekday, false, minutes);
        int median;
        int deviation;

        if (count < (size_t)cfg->min_unplug_samples) {
            continue;
        }
        saw_enough = true;
        if (circular_median_and_dev(minutes, count, &median, &deviation) != 0) {
            free(minutes);
            return normal_prediction(sample, CP_PREDICTION_NOT_APPLICABLE, "could not allocate predictor history");
        }
        if (deviation > cfg->max_unplug_stdev_minutes) {
            continue;
        }
        saw_reliable = true;
        consider_window(&choice, sample->timestamp,
            weekly_previous_occurrence(sample->timestamp, weekday, median), prep_minutes,
            count, median, deviation, false);
        consider_window(&choice, sample->timestamp,
            weekly_next_occurrence(sample->timestamp, weekday, median), prep_minutes,
            count, median, deviation, false);
    }

    if (!saw_enough) {
        size_t count = collect_minutes(history, 0, true, minutes);
        int median;
        int deviation;

        if (count < (size_t)cfg->min_unplug_samples) {
            free(minutes);
            return normal_prediction(sample, CP_PREDICTION_INSUFFICIENT_DATA, "not enough unplug samples yet");
        }
        if (circular_median_and_dev(minutes, count, &median, &deviation) != 0) {
            free(minutes);
            return normal_prediction(sample, CP_PREDICTION_NOT_APPLICABLE, "could not allocate predictor history");
        }
        if (deviation > cfg->max_unplug_stdev_minutes) {
            free(minutes);
            return normal_prediction(sample, CP_PREDICTION_UNRELIABLE, "unplug history is too inconsistent");
        }
        consider_window(&choice, sample->timestamp, daily_previous_occurrence(sample->timestamp, median),
            prep_minutes, count, median, deviation, true);
        consider_window(&choice, sample->timestamp, daily_next_occurrence(sample->timestamp, median),
            prep_minutes, count, median, deviation, true);
    } else if (!saw_reliable) {
        free(minutes);
        return normal_prediction(sample, CP_PREDICTION_UNRELIABLE, "unplug history is too inconsistent");
    }
    free(minutes);
    if (!choice.found) {
        return normal_prediction(sample, CP_PREDICTION_NOT_APPLICABLE, "could not find next unplug window");
    }
    return prediction_from_choice(cfg, sample, &choice, prep_minutes, charge_rate, false);
}

static int blended_minute(int target, int observed, int target_weight, int history_weight)
{
    int total = target_weight + history_weight;
    int weighted_delta;

    if (total <= 0) {
        return target;
    }
    weighted_delta = circular_delta(target, observed) * history_weight;
    weighted_delta += weighted_delta >= 0 ? total / 2 : -total / 2;
    return normalize_minute(target + weighted_delta / total);
}

static time_t adjusted_target_time(time_t raw, int raw_minute, int adjusted_minute)
{
    int delta = circular_delta(raw_minute, adjusted_minute);
    int total = raw_minute + delta;
    int day_offset = total < 0 ? -1 : (total >= 1440 ? 1 : 0);

    return local_day_time(raw, day_offset, adjusted_minute);
}

static void consider_ready_occurrence(
    const struct cp_config *cfg,
    const struct cp_power_sample *sample,
    const struct cp_history *history,
    time_t raw,
    int weekday,
    int raw_minute,
    int prep_minutes,
    struct window_choice *choice
)
{
    int *minutes;
    size_t count;
    int median = raw_minute;
    int deviation = 0;
    int history_weight;
    int adjusted;
    bool used_fallback = false;

    if (raw <= 0) {
        return;
    }
    minutes = malloc((history->unplug_count ? history->unplug_count : 1) * sizeof(*minutes));
    if (!minutes) {
        return;
    }
    count = collect_minutes(history, weekday, false, minutes);
    if (count == 0) {
        count = collect_minutes(history, weekday, true, minutes);
        used_fallback = count > 0;
    }
    if (count > 0 && circular_median_and_dev(minutes, count, &median, &deviation) != 0) {
        free(minutes);
        return;
    }
    free(minutes);
    history_weight = (int)(count > 24 ? 24 : count);
    if (used_fallback) {
        history_weight = (history_weight + 1) / 2;
    }
    if (deviation > cfg->max_unplug_stdev_minutes) {
        history_weight = (history_weight + 1) / 2;
    }
    adjusted = blended_minute(raw_minute, median, 12, history_weight);
    consider_window(choice, sample->timestamp,
        adjusted_target_time(raw, raw_minute, adjusted), prep_minutes,
        count, adjusted, deviation, used_fallback || count == 0);
}

static struct cp_prediction predict_from_ready_targets(
    const struct cp_config *cfg,
    const struct cp_power_sample *sample,
    const struct cp_history *history,
    const struct cp_ready_targets *targets
)
{
    struct window_choice choice = {0};
    int charge_rate;
    int prep_minutes = charge_prep_minutes(cfg, sample, history, &charge_rate);

    for (size_t i = 0; i < targets->count; i++) {
        const struct cp_ready_target *target = &targets->items[i];

        if (target->kind == CP_READY_TARGET_WEEKLY) {
            consider_ready_occurrence(cfg, sample, history,
                weekly_previous_occurrence(sample->timestamp, target->weekday, target->minute_of_day),
                target->weekday, target->minute_of_day, prep_minutes, &choice);
            consider_ready_occurrence(cfg, sample, history,
                weekly_next_occurrence(sample->timestamp, target->weekday, target->minute_of_day),
                target->weekday, target->minute_of_day, prep_minutes, &choice);
        } else {
            struct cp_cron_schedule schedule;
            time_t occurrences[2];

            if (cp_cron_parse(target->cron_expr, &schedule) != 0) {
                continue;
            }
            occurrences[0] = cp_cron_previous_occurrence(&schedule, sample->timestamp);
            occurrences[1] = cp_cron_next_occurrence(&schedule, sample->timestamp);
            for (size_t j = 0; j < 2; j++) {
                struct tm tmv;

                if (occurrences[j] > 0 && localtime_r(&occurrences[j], &tmv)) {
                    consider_ready_occurrence(cfg, sample, history, occurrences[j], tmv.tm_wday,
                        tmv.tm_hour * 60 + tmv.tm_min, prep_minutes, &choice);
                }
            }
        }
    }
    if (!choice.found) {
        return predict_from_history(cfg, sample, history);
    }
    return prediction_from_choice(cfg, sample, &choice, prep_minutes, charge_rate, true);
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
        struct cp_prediction prediction = normal_prediction(
            sample, CP_PREDICTION_NOT_APPLICABLE, "battery already near full threshold");

        prediction.threshold_reached = true;
        return prediction;
    }
    if (ready_targets && ready_targets->count > 0) {
        return predict_from_ready_targets(cfg, sample, history, ready_targets);
    }
    return predict_from_history(cfg, sample, history);
}
