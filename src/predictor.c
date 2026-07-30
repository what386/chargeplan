#define _POSIX_C_SOURCE 200809L

#include "predictor.h"

#include "cron.h"
#include "power.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CP_TARGET_GRACE_MINUTES 30
#define CP_MAX_DAILY_WINDOWS 3

struct learned_cluster {
    int minute;
    int deviation;
    size_t sample_count;
    double support;
};

struct weighted_value {
    int value;
    double weight;
};

struct window_choice {
    bool found;
    bool active;
    time_t target;
    time_t raw_target;
    time_t transition;
    enum cp_prediction_source source;
    size_t sample_count;
    double support;
    int deviation;
    bool adapted;
    bool evidence_reliable;
};

struct target_fit {
    bool valid;
    bool reliable;
    bool adapted;
    int shift;
    int deviation;
    size_t sample_count;
    double support;
    struct cp_cron_schedule cron;
};

static int cmp_int(const void *a, const void *b)
{
    int ia = *(const int *)a;
    int ib = *(const int *)b;

    return (ia > ib) - (ia < ib);
}

static int cmp_weighted_value(const void *a, const void *b)
{
    const struct weighted_value *wa = a;
    const struct weighted_value *wb = b;

    return (wa->value > wb->value) - (wa->value < wb->value);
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

const char *cp_prediction_source_string(enum cp_prediction_source source)
{
    switch (source) {
    case CP_PREDICTION_SOURCE_READY_TARGET:
        return "ready-target";
    case CP_PREDICTION_SOURCE_WEEKDAY_HISTORY:
        return "weekday-history";
    case CP_PREDICTION_SOURCE_GLOBAL_FALLBACK:
        return "global-fallback";
    case CP_PREDICTION_SOURCE_NONE:
        return "none";
    }
    return "unknown";
}

const char *cp_charge_rate_source_string(enum cp_charge_rate_source source)
{
    switch (source) {
    case CP_CHARGE_RATE_LIVE:
        return "live";
    case CP_CHARGE_RATE_OBSERVED:
        return "observed";
    case CP_CHARGE_RATE_CONSERVATIVE:
        return "slower-live-or-observed";
    case CP_CHARGE_RATE_NONE:
        return "fallback";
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
    prediction.source = CP_PREDICTION_SOURCE_NONE;
    prediction.charge_rate_source = CP_CHARGE_RATE_NONE;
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

static int circular_distance(int a, int b)
{
    int distance = circular_delta(a, b);

    return distance < 0 ? -distance : distance;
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

static int estimate_recent_charge_rate(const struct cp_history *history)
{
    int rates[8];
    size_t count = 0;

    for (size_t i = history->charge_rate_count; i > 0 && count < 8; i--) {
        int rate = history->charge_rates[i - 1].percent_per_hour;

        if (rate > 0 && rate <= 300) {
            rates[count++] = rate;
        }
    }
    if (count == 0) {
        return 0;
    }
    qsort(rates, count, sizeof(rates[0]), cmp_int);
    if (count % 2 == 1) {
        return rates[count / 2];
    }
    return (rates[count / 2 - 1] + rates[count / 2] + 1) / 2;
}

static int estimate_live_charge_rate(const struct cp_power_sample *sample)
{
    double rate = 0.0;

    if (sample->status != CP_BATTERY_CHARGING) {
        return 0;
    }
    if (sample->power_now_uw > 0 && sample->energy_full_uwh > 0) {
        rate = ((double)sample->power_now_uw * 100.0) / (double)sample->energy_full_uwh;
    } else if (sample->current_now_ua > 0 && sample->charge_full_uah > 0) {
        rate = ((double)sample->current_now_ua * 100.0) / (double)sample->charge_full_uah;
    }
    return rate >= 1.0 && rate <= 300.0 ? (int)(rate + 0.5) : 0;
}

static int charge_prep_minutes(
    const struct cp_config *cfg,
    const struct cp_power_sample *sample,
    const struct cp_history *history,
    int *rate_out,
    enum cp_charge_rate_source *source_out
)
{
    int observed_rate = estimate_recent_charge_rate(history);
    int live_rate = estimate_live_charge_rate(sample);
    int missing_percent = cfg->full_thresholds.stop - sample->capacity;
    int rate;
    int minutes;

    if (observed_rate > 0 && live_rate > 0) {
        rate = observed_rate < live_rate ? observed_rate : live_rate;
        *source_out = CP_CHARGE_RATE_CONSERVATIVE;
    } else if (live_rate > 0) {
        rate = live_rate;
        *source_out = CP_CHARGE_RATE_LIVE;
    } else {
        rate = observed_rate;
        *source_out = observed_rate > 0 ? CP_CHARGE_RATE_OBSERVED : CP_CHARGE_RATE_NONE;
    }
    *rate_out = rate;
    if (rate <= 0 || missing_percent <= 0) {
        return cfg->prep_window_minutes;
    }
    minutes = (missing_percent * 60 + rate - 1) / rate + cfg->charge_rate_safety_minutes;
    return minutes > 1439 ? 1439 : (minutes < 1 ? 1 : minutes);
}

static double observation_weight(const struct cp_config *cfg, time_t now, time_t observed)
{
    double age_days;

    if (observed <= 0 || observed >= now) {
        return 1.0;
    }
    age_days = difftime(now, observed) / (24.0 * 60.0 * 60.0);
    return exp2(-age_days / (double)cfg->recency_half_life_days);
}

static int weighted_median(struct weighted_value *values, size_t count, double support)
{
    double cumulative = 0.0;

    qsort(values, count, sizeof(values[0]), cmp_weighted_value);
    for (size_t i = 0; i < count; i++) {
        cumulative += values[i].weight;
        if (cumulative * 2.0 >= support) {
            return values[i].value;
        }
    }
    return values[count - 1].value;
}

static size_t collect_candidate_values(
    const struct cp_config *cfg,
    const struct cp_history *history,
    time_t now,
    int weekday,
    bool all_weekdays,
    const bool *used,
    int center,
    struct weighted_value *values,
    double *support
)
{
    size_t count = 0;

    *support = 0.0;
    for (size_t i = 0; i < history->unplug_count; i++) {
        const struct cp_unplug_event *event = &history->unplugs[i];
        int delta;

        if (used[i] || (!all_weekdays && event->weekday != weekday) ||
            event->minute_of_day < 0 || event->minute_of_day >= 1440) {
            continue;
        }
        delta = circular_delta(center, event->minute_of_day);
        if ((delta < 0 ? -delta : delta) > cfg->max_unplug_stdev_minutes) {
            continue;
        }
        values[count].value = center + delta;
        values[count].weight = observation_weight(cfg, now, event->timestamp);
        *support += values[count].weight;
        count++;
    }
    return count;
}

static bool fit_cluster(
    const struct cp_config *cfg,
    const struct cp_history *history,
    time_t now,
    int weekday,
    bool all_weekdays,
    const bool *used,
    int candidate,
    struct weighted_value *scratch,
    struct learned_cluster *cluster
)
{
    double support;
    size_t count;
    int center = candidate;

    for (int pass = 0; pass < 2; pass++) {
        count = collect_candidate_values(
            cfg, history, now, weekday, all_weekdays, used, center, scratch, &support
        );
        if (count < (size_t)cfg->min_unplug_samples || support <= 0.0) {
            return false;
        }
        center = normalize_minute(weighted_median(scratch, count, support));
    }

    count = collect_candidate_values(
        cfg, history, now, weekday, all_weekdays, used, center, scratch, &support
    );
    if (count < (size_t)cfg->min_unplug_samples || support <= 0.0) {
        return false;
    }
    center = normalize_minute(weighted_median(scratch, count, support));
    {
        double total_deviation = 0.0;

        count = collect_candidate_values(
            cfg, history, now, weekday, all_weekdays, used, center, scratch, &support
        );
        if (count < (size_t)cfg->min_unplug_samples || support <= 0.0) {
            return false;
        }
        for (size_t i = 0; i < count; i++) {
            int value = normalize_minute(scratch[i].value);
            int distance = circular_distance(center, value);

            total_deviation += scratch[i].weight * (double)distance;
        }
        cluster->minute = center;
        cluster->deviation = (int)(total_deviation / support + 0.5);
        cluster->sample_count = count;
        cluster->support = support;
    }
    return cluster->deviation <= cfg->max_unplug_stdev_minutes;
}

static int learn_clusters(
    const struct cp_config *cfg,
    const struct cp_power_sample *sample,
    const struct cp_history *history,
    int weekday,
    bool all_weekdays,
    struct learned_cluster clusters[CP_MAX_DAILY_WINDOWS],
    size_t *cluster_count
)
{
    size_t allocation_count = history->unplug_count ? history->unplug_count : 1;
    bool *used = calloc(allocation_count, sizeof(*used));
    struct weighted_value *scratch = malloc(allocation_count * sizeof(*scratch));

    *cluster_count = 0;
    if (!used || !scratch) {
        free(used);
        free(scratch);
        return -1;
    }

    while (*cluster_count < CP_MAX_DAILY_WINDOWS) {
        struct learned_cluster best = {0};
        bool found = false;

        for (size_t i = 0; i < history->unplug_count; i++) {
            const struct cp_unplug_event *event = &history->unplugs[i];
            struct learned_cluster candidate;

            if (used[i] || (!all_weekdays && event->weekday != weekday) ||
                event->minute_of_day < 0 || event->minute_of_day >= 1440 ||
                !fit_cluster(cfg, history, sample->timestamp, weekday, all_weekdays,
                    used, event->minute_of_day, scratch, &candidate)) {
                continue;
            }
            if (!found || candidate.support > best.support + 0.000001 ||
                (fabs(candidate.support - best.support) <= 0.000001 &&
                    (candidate.deviation < best.deviation ||
                        (candidate.deviation == best.deviation && candidate.minute < best.minute)))) {
                best = candidate;
                found = true;
            }
        }
        if (!found) {
            break;
        }
        clusters[(*cluster_count)++] = best;
        for (size_t i = 0; i < history->unplug_count; i++) {
            const struct cp_unplug_event *event = &history->unplugs[i];

            if ((all_weekdays || event->weekday == weekday) &&
                circular_distance(best.minute, event->minute_of_day) <=
                    cfg->max_unplug_stdev_minutes) {
                used[i] = true;
            }
        }
    }

    free(used);
    free(scratch);
    return 0;
}

static void consider_window(
    struct window_choice *choice,
    time_t now,
    time_t target,
    time_t raw_target,
    int prep_minutes,
    enum cp_prediction_source source,
    size_t sample_count,
    double support,
    int deviation,
    bool adapted,
    bool evidence_reliable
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
        choice->target = target;
        choice->raw_target = raw_target;
        choice->transition = transition;
        choice->source = source;
        choice->sample_count = sample_count;
        choice->support = support;
        choice->deviation = deviation;
        choice->adapted = adapted;
        choice->evidence_reliable = evidence_reliable;
    }
}

static int prediction_confidence(
    const struct window_choice *choice,
    const struct cp_config *cfg
)
{
    int confidence;
    int support_bonus = (int)(choice->support * 2.0 + 0.5);
    int tightness_bonus = 0;

    if (support_bonus > 20) {
        support_bonus = 20;
    }
    if (choice->sample_count > 0) {
        if (cfg->max_unplug_stdev_minutes == 0) {
            tightness_bonus = choice->deviation == 0 ? 15 : 0;
        } else if (choice->deviation < cfg->max_unplug_stdev_minutes) {
            tightness_bonus =
                (cfg->max_unplug_stdev_minutes - choice->deviation) * 15 /
                cfg->max_unplug_stdev_minutes;
        }
    }

    switch (choice->source) {
    case CP_PREDICTION_SOURCE_READY_TARGET:
        confidence = 60;
        break;
    case CP_PREDICTION_SOURCE_WEEKDAY_HISTORY:
        confidence = 50;
        break;
    case CP_PREDICTION_SOURCE_GLOBAL_FALLBACK:
        confidence = 35;
        break;
    case CP_PREDICTION_SOURCE_NONE:
        confidence = 0;
        break;
    }
    confidence += support_bonus + tightness_bonus;
    if (choice->source == CP_PREDICTION_SOURCE_GLOBAL_FALLBACK && confidence > 65) {
        confidence = 65;
    }
    return confidence > 95 ? 95 : confidence;
}

static struct cp_prediction prediction_from_choice(
    const struct cp_config *cfg,
    const struct cp_power_sample *sample,
    const struct window_choice *choice,
    int prep_minutes,
    int charge_rate,
    enum cp_charge_rate_source rate_source
)
{
    struct cp_prediction prediction;
    bool declared = choice->source == CP_PREDICTION_SOURCE_READY_TARGET;
    bool fallback = choice->source == CP_PREDICTION_SOURCE_GLOBAL_FALLBACK;
    int minutes;

    memset(&prediction, 0, sizeof(prediction));
    prediction.mode = choice->active ? CP_MODE_FULL : CP_MODE_NORMAL;
    prediction.state = CP_PREDICTION_READY;
    prediction.battery_status = sample->status;
    prediction.confidence = prediction_confidence(choice, cfg);
    prediction.next_wakeup = choice->transition;
    prediction.source = choice->source;
    prediction.target_time = choice->target;
    prediction.raw_target_time = choice->raw_target;
    prediction.sample_count = choice->sample_count;
    prediction.deviation_minutes = choice->deviation;
    prediction.prep_minutes = prep_minutes;
    prediction.charge_rate_percent_per_hour = charge_rate;
    prediction.charge_rate_source = rate_source;
    prediction.adapted = choice->adapted;
    prediction.evidence_reliable = choice->evidence_reliable;

    if (choice->active) {
        minutes = (int)((choice->target - sample->timestamp) / 60);
        if (minutes >= 0 && charge_rate > 0) {
            snprintf(prediction.reason, sizeof(prediction.reason),
                "%s%s starts in %d minutes; estimated charge prep is %d minutes",
                fallback ? "warming up: " : "",
                declared ? "ready target" : "usual unplug window", minutes, prep_minutes);
        } else if (minutes >= 0) {
            snprintf(prediction.reason, sizeof(prediction.reason), "%s%s starts in %d minutes",
                fallback ? "warming up: " : "",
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
                fallback ? "warming up: " : "",
                declared ? "ready target" : "unplug window", minutes, charge_rate);
        } else {
            snprintf(prediction.reason, sizeof(prediction.reason),
                "%snext check for %s scheduled in %d minutes",
                fallback ? "warming up: " : "",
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
    struct learned_cluster weekday_clusters[7][CP_MAX_DAILY_WINDOWS];
    size_t weekday_counts[7] = {0};
    struct learned_cluster global_clusters[CP_MAX_DAILY_WINDOWS];
    size_t global_count = 0;
    struct window_choice choice = {0};
    int charge_rate;
    enum cp_charge_rate_source rate_source;
    int prep_minutes;
    bool have_local = false;

    if (history->unplug_count < (size_t)cfg->min_unplug_samples) {
        return normal_prediction(sample, CP_PREDICTION_INSUFFICIENT_DATA, "not enough unplug samples yet");
    }
    for (int weekday = 0; weekday < 7; weekday++) {
        if (learn_clusters(cfg, sample, history, weekday, false,
                weekday_clusters[weekday], &weekday_counts[weekday]) != 0) {
            return normal_prediction(sample, CP_PREDICTION_NOT_APPLICABLE, "could not allocate predictor history");
        }
        have_local = have_local || weekday_counts[weekday] > 0;
    }
    if (learn_clusters(cfg, sample, history, 0, true, global_clusters, &global_count) != 0) {
        return normal_prediction(sample, CP_PREDICTION_NOT_APPLICABLE, "could not allocate predictor history");
    }
    if (!have_local && global_count == 0) {
        return normal_prediction(sample, CP_PREDICTION_UNRELIABLE, "unplug history is too inconsistent");
    }

    prep_minutes = charge_prep_minutes(
        cfg, sample, history, &charge_rate, &rate_source
    );
    for (int weekday = 0; weekday < 7; weekday++) {
        const struct learned_cluster *clusters =
            weekday_counts[weekday] > 0 ? weekday_clusters[weekday] : global_clusters;
        size_t count = weekday_counts[weekday] > 0 ? weekday_counts[weekday] : global_count;
        enum cp_prediction_source source = weekday_counts[weekday] > 0
            ? CP_PREDICTION_SOURCE_WEEKDAY_HISTORY
            : CP_PREDICTION_SOURCE_GLOBAL_FALLBACK;

        for (size_t i = 0; i < count; i++) {
            time_t previous =
                weekly_previous_occurrence(sample->timestamp, weekday, clusters[i].minute);
            time_t next =
                weekly_next_occurrence(sample->timestamp, weekday, clusters[i].minute);

            consider_window(&choice, sample->timestamp, previous, previous, prep_minutes,
                source, clusters[i].sample_count, clusters[i].support,
                clusters[i].deviation, false, true);
            consider_window(&choice, sample->timestamp, next, next, prep_minutes,
                source, clusters[i].sample_count, clusters[i].support,
                clusters[i].deviation, false, true);
        }
    }
    if (!choice.found) {
        return normal_prediction(sample, CP_PREDICTION_NOT_APPLICABLE, "could not find next unplug window");
    }
    return prediction_from_choice(
        cfg, sample, &choice, prep_minutes, charge_rate, rate_source
    );
}

static bool closest_offset(time_t event_time, time_t previous, time_t next, int *offset)
{
    double previous_minutes = previous > 0 ? difftime(event_time, previous) / 60.0 : 1.0e30;
    double next_minutes = next > 0 ? difftime(event_time, next) / 60.0 : -1.0e30;
    double selected;

    if (previous <= 0 && next <= 0) {
        return false;
    }
    if (previous > 0 && (next <= 0 || fabs(previous_minutes) <= fabs(next_minutes))) {
        selected = previous_minutes;
    } else {
        selected = next_minutes;
    }
    if (selected < (double)INT_MIN || selected > (double)INT_MAX) {
        return false;
    }
    *offset = (int)(selected >= 0.0 ? selected + 0.5 : selected - 0.5);
    return true;
}

static bool target_offset(
    const struct cp_ready_target *target,
    const struct target_fit *fit,
    time_t event_time,
    int *offset
)
{
    if (!fit->valid) {
        return false;
    }
    if (target->kind == CP_READY_TARGET_WEEKLY) {
        return closest_offset(
            event_time,
            weekly_previous_occurrence(event_time, target->weekday, target->minute_of_day),
            weekly_next_occurrence(event_time, target->weekday, target->minute_of_day),
            offset
        );
    }
    return closest_offset(
        event_time,
        cp_cron_previous_occurrence(&fit->cron, event_time),
        cp_cron_next_occurrence(&fit->cron, event_time),
        offset
    );
}

static int fit_ready_targets(
    const struct cp_config *cfg,
    const struct cp_power_sample *sample,
    const struct cp_history *history,
    const struct cp_ready_targets *targets,
    struct target_fit *fits
)
{
    size_t allocation_count = history->unplug_count ? history->unplug_count : 1;
    size_t *assigned = malloc(allocation_count * sizeof(*assigned));
    int *offsets = malloc(allocation_count * sizeof(*offsets));
    struct weighted_value *scratch = malloc(allocation_count * sizeof(*scratch));

    if (!assigned || !offsets || !scratch) {
        free(assigned);
        free(offsets);
        free(scratch);
        return -1;
    }
    for (size_t i = 0; i < targets->count; i++) {
        const struct cp_ready_target *target = &targets->items[i];

        fits[i].valid = target->kind == CP_READY_TARGET_WEEKLY
            ? target->weekday >= 0 && target->weekday <= 6 &&
                target->minute_of_day >= 0 && target->minute_of_day < 1440
            : cp_cron_parse(target->cron_expr, &fits[i].cron) == 0;
    }

    for (size_t i = 0; i < history->unplug_count; i++) {
        int best_distance = INT_MAX;
        size_t best_target = SIZE_MAX;
        int best_offset = 0;

        for (size_t j = 0; j < targets->count; j++) {
            int offset;
            int distance;

            if (!target_offset(&targets->items[j], &fits[j],
                    history->unplugs[i].timestamp, &offset)) {
                continue;
            }
            distance = offset < 0 ? -offset : offset;
            if (distance > cfg->ready_match_window_minutes) {
                continue;
            }
            if (distance < best_distance ||
                (distance == best_distance &&
                    (best_target == SIZE_MAX ||
                        targets->items[j].id < targets->items[best_target].id))) {
                best_distance = distance;
                best_target = j;
                best_offset = offset;
            }
        }
        assigned[i] = best_target;
        offsets[i] = best_offset;
    }

    for (size_t target_index = 0; target_index < targets->count; target_index++) {
        double support = 0.0;
        double total_deviation = 0.0;
        size_t count = 0;
        int shift;

        if (!fits[target_index].valid) {
            continue;
        }
        for (size_t i = 0; i < history->unplug_count; i++) {
            if (assigned[i] != target_index) {
                continue;
            }
            scratch[count].value = offsets[i];
            scratch[count].weight = observation_weight(
                cfg, sample->timestamp, history->unplugs[i].timestamp
            );
            support += scratch[count].weight;
            count++;
        }
        fits[target_index].sample_count = count;
        fits[target_index].support = support;
        if (count < (size_t)cfg->min_unplug_samples || support <= 0.0) {
            continue;
        }
        shift = weighted_median(scratch, count, support);
        for (size_t i = 0; i < count; i++) {
            int difference = scratch[i].value - shift;

            total_deviation += scratch[i].weight *
                (double)(difference < 0 ? -difference : difference);
        }
        fits[target_index].deviation = (int)(total_deviation / support + 0.5);
        if (fits[target_index].deviation > cfg->max_unplug_stdev_minutes) {
            continue;
        }
        if (shift > cfg->ready_max_shift_minutes) {
            shift = cfg->ready_max_shift_minutes;
        } else if (shift < -cfg->ready_max_shift_minutes) {
            shift = -cfg->ready_max_shift_minutes;
        }
        fits[target_index].reliable = true;
        fits[target_index].shift = shift;
        fits[target_index].adapted = shift != 0;
    }

    free(assigned);
    free(offsets);
    free(scratch);
    return 0;
}

static void consider_ready_time(
    struct window_choice *choice,
    const struct cp_power_sample *sample,
    const struct target_fit *fit,
    time_t raw,
    int prep_minutes
)
{
    time_t adjusted = raw;

    if (fit->reliable) {
        adjusted += (time_t)fit->shift * 60;
    }
    consider_window(choice, sample->timestamp, adjusted, raw, prep_minutes,
        CP_PREDICTION_SOURCE_READY_TARGET, fit->sample_count, fit->support,
        fit->deviation, fit->adapted, fit->reliable);
}

static struct cp_prediction predict_from_ready_targets(
    const struct cp_config *cfg,
    const struct cp_power_sample *sample,
    const struct cp_history *history,
    const struct cp_ready_targets *targets
)
{
    struct target_fit *fits = calloc(targets->count, sizeof(*fits));
    struct window_choice choice = {0};
    int charge_rate;
    enum cp_charge_rate_source rate_source;
    int prep_minutes;

    if (!fits) {
        return normal_prediction(sample, CP_PREDICTION_NOT_APPLICABLE, "could not allocate predictor history");
    }
    if (fit_ready_targets(cfg, sample, history, targets, fits) != 0) {
        free(fits);
        return normal_prediction(sample, CP_PREDICTION_NOT_APPLICABLE, "could not allocate predictor history");
    }
    prep_minutes = charge_prep_minutes(
        cfg, sample, history, &charge_rate, &rate_source
    );

    for (size_t i = 0; i < targets->count; i++) {
        const struct cp_ready_target *target = &targets->items[i];

        if (!fits[i].valid) {
            continue;
        }
        if (target->kind == CP_READY_TARGET_WEEKLY) {
            consider_ready_time(&choice, sample, &fits[i],
                weekly_previous_occurrence(
                    sample->timestamp, target->weekday, target->minute_of_day
                ),
                prep_minutes);
            consider_ready_time(&choice, sample, &fits[i],
                weekly_next_occurrence(
                    sample->timestamp, target->weekday, target->minute_of_day
                ),
                prep_minutes);
        } else {
            consider_ready_time(&choice, sample, &fits[i],
                cp_cron_previous_occurrence(&fits[i].cron, sample->timestamp),
                prep_minutes);
            consider_ready_time(&choice, sample, &fits[i],
                cp_cron_next_occurrence(&fits[i].cron, sample->timestamp),
                prep_minutes);
        }
    }
    free(fits);
    if (!choice.found) {
        return normal_prediction(sample, CP_PREDICTION_UNRELIABLE, "no valid ready targets");
    }
    return prediction_from_choice(
        cfg, sample, &choice, prep_minutes, charge_rate, rate_source
    );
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
