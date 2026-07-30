#define _POSIX_C_SOURCE 200809L

#include "report.h"

#include "main.h"
#include "power.h"
#include "predictor.h"
#include "store.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define REPORT_HOUR_START 0
#define REPORT_HOUR_END 24
#define REPORT_SLOT_MINUTES 60
#define REPORT_SLOTS ((REPORT_HOUR_END - REPORT_HOUR_START) * 60 / REPORT_SLOT_MINUTES)

static const char *weekday_name(int weekday)
{
    static const char *names[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};

    if (weekday < 0 || weekday > 6) {
        return "?";
    }
    return names[weekday];
}

static void print_prediction(FILE *out, const struct cp_prediction *prediction)
{
    char wakeup[64] = "none";
    char target[64] = "none";
    char raw_target[64] = "none";
    struct tm tmv;

    if (prediction->next_wakeup > 0 && localtime_r(&prediction->next_wakeup, &tmv)) {
        strftime(wakeup, sizeof(wakeup), "%Y-%m-%d %H:%M:%S", &tmv);
    }
    if (prediction->target_time > 0 && localtime_r(&prediction->target_time, &tmv)) {
        strftime(target, sizeof(target), "%Y-%m-%d %H:%M:%S", &tmv);
    }
    if (prediction->raw_target_time > 0 &&
        localtime_r(&prediction->raw_target_time, &tmv)) {
        strftime(raw_target, sizeof(raw_target), "%Y-%m-%d %H:%M:%S", &tmv);
    }

    fprintf(out, "Current prediction\n");
    fprintf(out, "  mode: %s\n", cp_charge_mode_string(prediction->mode));
    fprintf(out, "  state: %s\n", cp_prediction_state_string(prediction->state));
    fprintf(
        out,
        "  battery status: %s%s\n",
        cp_battery_status_string(prediction->battery_status),
        prediction->threshold_reached ? " (threshold reached)" : ""
    );
    fprintf(out, "  confidence: %d\n", prediction->confidence);
    fprintf(out, "  next wakeup: %s\n", wakeup);
    fprintf(out, "  reason: %s\n", prediction->reason);
    if (prediction->source != CP_PREDICTION_SOURCE_NONE) {
        fprintf(out, "  source: %s\n", cp_prediction_source_string(prediction->source));
        fprintf(out, "  target: %s\n", target);
        if (prediction->raw_target_time > 0 &&
            prediction->raw_target_time != prediction->target_time) {
            fprintf(out, "  declared target: %s\n", raw_target);
        }
        fprintf(out, "  evidence: %zu sample%s, %d-minute deviation%s\n",
            prediction->sample_count, prediction->sample_count == 1 ? "" : "s",
            prediction->deviation_minutes,
            prediction->evidence_reliable ? "" : " (warming up)");
        fprintf(out, "  charge prep: %d minutes via %s",
            prediction->prep_minutes,
            cp_charge_rate_source_string(prediction->charge_rate_source));
        if (prediction->charge_rate_percent_per_hour > 0) {
            fprintf(out, " at %d%%/hour", prediction->charge_rate_percent_per_hour);
        }
        fprintf(out, "\n");
    }
}

static void print_unplug_history(FILE *out, const struct cp_history *history)
{
    int counts[7][REPORT_SLOTS];
    int totals[7] = {0};

    memset(counts, 0, sizeof(counts));
    for (size_t i = 0; i < history->unplug_count; i++) {
        int weekday = history->unplugs[i].weekday;
        int slot = history->unplugs[i].minute_of_day / REPORT_SLOT_MINUTES;

        if (weekday < 0 || weekday > 6 || slot < 0 || slot >= REPORT_SLOTS) {
            continue;
        }
        counts[weekday][slot]++;
        totals[weekday]++;
    }

    fprintf(out, "Unplug history by hour\n");
    if (history->unplug_count == 0) {
        fprintf(out, "  no unplug events recorded yet\n");
        return;
    }

    fprintf(out, "       00 03 06 09 12 15 18 21\n");
    for (int weekday = 0; weekday < 7; weekday++) {
        fprintf(out, "  %s |", weekday_name(weekday));
        for (int slot = 0; slot < REPORT_SLOTS; slot++) {
            char c = ' ';

            if (counts[weekday][slot] >= 10) {
                c = '#';
            } else if (counts[weekday][slot] > 0) {
                c = (char)('0' + counts[weekday][slot]);
            } else if (slot % 3 == 0) {
                c = '.';
            }
            fputc(c, out);
        }
        fprintf(out, "| %d\n", totals[weekday]);
    }
}

static int cmp_int(const void *a, const void *b)
{
    int ia = *(const int *)a;
    int ib = *(const int *)b;

    return (ia > ib) - (ia < ib);
}

static void print_charge_rates(FILE *out, const struct cp_history *history)
{
    int *rates;
    size_t count = 0;
    int64_t total = 0;
    int min = 0;
    int max = 0;

    fprintf(out, "Charge rate observations\n");
    if (history->charge_rate_count == 0) {
        fprintf(out, "  no charge-rate observations recorded yet\n");
        return;
    }
    rates = malloc(history->charge_rate_count * sizeof(*rates));
    if (!rates) {
        fprintf(out, "  unable to summarize charge-rate observations\n");
        return;
    }

    for (size_t i = 0; i < history->charge_rate_count; i++) {
        int rate = history->charge_rates[i].percent_per_hour;

        if (rate <= 0) {
            continue;
        }
        rates[count++] = rate;
        total += rate;
        if (min == 0 || rate < min) {
            min = rate;
        }
        if (rate > max) {
            max = rate;
        }
    }

    if (count == 0) {
        fprintf(out, "  no usable charge-rate observations recorded yet\n");
        free(rates);
        return;
    }
    qsort(rates, count, sizeof(rates[0]), cmp_int);

    fprintf(out, "  observations: %zu\n", count);
    fprintf(out, "  window median: %d%%/hour\n", rates[count / 2]);
    fprintf(out, "  average: %lld%%/hour\n", (long long)(total / (int64_t)count));
    fprintf(out, "  slowest: %d%%/hour\n", min);
    fprintf(out, "  fastest: %d%%/hour\n", max);

    fprintf(out, "  recent: ");
    for (size_t i = 0; i < history->charge_rate_count && i < 12; i++) {
        size_t idx = history->charge_rate_count - i - 1;
        fprintf(out, "%s%d", i == 0 ? "" : " ", history->charge_rates[idx].percent_per_hour);
    }
    fprintf(out, " %%/hour\n");
    free(rates);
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

static void print_ready_targets(FILE *out, const struct cp_ready_targets *targets)
{
    char time_buf[32];

    fprintf(out, "Ready targets\n");
    if (targets->count == 0) {
        fprintf(out, "  no ready targets recorded yet\n");
        return;
    }

    for (size_t i = 0; i < targets->count; i++) {
        const struct cp_ready_target *target = &targets->items[i];

        if (target->kind == CP_READY_TARGET_CRON) {
            fprintf(out, "  [%lld] cron: %s\n", (long long)target->id, target->cron_expr);
        } else if (target->weekday >= 0 && target->weekday <= 6) {
            static const char *const weekdays[] = {
                "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"
            };

            format_ready_time(target->minute_of_day, time_buf, sizeof(time_buf));
            fprintf(out, "  [%lld] weekly: %s %s\n", (long long)target->id,
                weekdays[target->weekday], time_buf);
        } else {
            fprintf(out, "  weekly: invalid target\n");
        }
    }
}

int cp_report_print(const struct cp_config *cfg, FILE *out)
{
    struct cp_store *store = NULL;
    struct cp_history history = {0};
    struct cp_ready_targets ready_targets = {0};
    struct cp_prediction prediction;
    bool have_history = false;
    int rc = -1;

    if (cp_store_open_readonly(cfg, &store) == 0) {
        if (cp_store_get_unplug_events(store, cfg->history_days, &history) != 0) {
            goto out;
        }
        if (cp_store_get_ready_targets(store, &ready_targets) != 0) {
            goto out;
        }
        have_history = true;
    } else if (errno != ENOENT) {
        return -1;
    }

    fprintf(out, "chargeplan report\n");
    fprintf(out, "history window: %d days\n\n", cfg->history_days);
    if (!have_history) {
        fprintf(out, "No history database found yet.\n\n");
    }
    print_unplug_history(out, &history);
    fprintf(out, "\n");
    print_charge_rates(out, &history);
    fprintf(out, "\n");
    print_ready_targets(out, &ready_targets);
    fprintf(out, "\n");

    if (cp_run_predict(cfg, &prediction) != 0) {
        goto out;
    }
    print_prediction(out, &prediction);
    rc = 0;

out:
    cp_history_free(&history);
    cp_ready_targets_free(&ready_targets);
    cp_store_close(store);
    return rc;
}
