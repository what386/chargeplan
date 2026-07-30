#define _POSIX_C_SOURCE 200809L

#include "test_support.h"

#include "config.h"
#include "main.h"
#include "predictor.h"

#include <string.h>
#include <time.h>

static time_t prior_week_at(time_t base, int weeks_ago, int hour, int minute)
{
    struct tm tmv;

    localtime_r(&base, &tmv);
    tmv.tm_mday -= weeks_ago * 7;
    tmv.tm_hour = hour;
    tmv.tm_min = minute;
    tmv.tm_sec = 0;
    tmv.tm_isdst = -1;
    return mktime(&tmv);
}

static void test_predictor_full_and_normal(void)
{
    struct cp_config cfg;
    struct cp_power_sample sample = {0};
    struct cp_history history = {0};
    struct cp_ready_targets ready_targets = {0};
    struct cp_unplug_event events[3];
    struct cp_prediction prediction;
    struct tm tmv;
    int weekday;

    cp_config_defaults(&cfg);
    cfg.min_unplug_samples = 3;
    cfg.prep_window_minutes = 120;
    cfg.max_unplug_stdev_minutes = 30;

    sample.timestamp = test_today_at(8, 0);
    sample.ac_online = true;
    sample.capacity = 50;
    sample.status = CP_BATTERY_CHARGING;
    localtime_r(&sample.timestamp, &tmv);
    weekday = tmv.tm_wday;

    events[0] = (struct cp_unplug_event){.weekday = weekday, .minute_of_day = 540, .capacity = 80};
    events[1] = (struct cp_unplug_event){.weekday = weekday, .minute_of_day = 545, .capacity = 81};
    events[2] = (struct cp_unplug_event){.weekday = weekday, .minute_of_day = 535, .capacity = 79};
    history.unplugs = events;
    history.unplug_count = 3;

    prediction = cp_predictor_decide(&cfg, &sample, &history, &ready_targets);
    CHECK(prediction.mode == CP_MODE_FULL);
    CHECK(prediction.state == CP_PREDICTION_READY);
    CHECK(prediction.confidence > 0);

    sample.timestamp = test_today_at(4, 0);
    prediction = cp_predictor_decide(&cfg, &sample, &history, &ready_targets);
    CHECK(prediction.mode == CP_MODE_NORMAL);
    CHECK(prediction.state == CP_PREDICTION_READY);
    CHECK(prediction.next_wakeup > sample.timestamp);

    sample.ac_online = false;
    prediction = cp_predictor_decide(&cfg, &sample, &history, &ready_targets);
    CHECK(prediction.mode == CP_MODE_NORMAL);
    CHECK(prediction.state == CP_PREDICTION_NOT_APPLICABLE);
}

static void test_predictor_insufficient_and_fallback(void)
{
    struct cp_config cfg;
    struct cp_power_sample sample = {0};
    struct cp_history history = {0};
    struct cp_ready_targets ready_targets = {0};
    struct cp_unplug_event events[3];
    struct cp_prediction prediction;
    struct tm tmv;
    int weekday;

    cp_config_defaults(&cfg);
    cfg.min_unplug_samples = 3;
    cfg.prep_window_minutes = 120;
    cfg.max_unplug_stdev_minutes = 30;

    sample.timestamp = test_today_at(8, 0);
    sample.ac_online = true;
    sample.capacity = 50;
    sample.status = CP_BATTERY_CHARGING;
    localtime_r(&sample.timestamp, &tmv);
    weekday = tmv.tm_wday;

    prediction = cp_predictor_decide(&cfg, &sample, &history, &ready_targets);
    CHECK(prediction.mode == CP_MODE_NORMAL);
    CHECK(prediction.state == CP_PREDICTION_INSUFFICIENT_DATA);
    CHECK(prediction.confidence == 0);

    events[0] = (struct cp_unplug_event){.weekday = (weekday + 1) % 7, .minute_of_day = 540, .capacity = 80};
    events[1] = (struct cp_unplug_event){.weekday = (weekday + 2) % 7, .minute_of_day = 545, .capacity = 81};
    events[2] = (struct cp_unplug_event){.weekday = (weekday + 3) % 7, .minute_of_day = 535, .capacity = 79};
    history.unplugs = events;
    history.unplug_count = 3;

    prediction = cp_predictor_decide(&cfg, &sample, &history, &ready_targets);
    CHECK(prediction.mode == CP_MODE_FULL);
    CHECK(prediction.state == CP_PREDICTION_READY);
    CHECK(prediction.confidence > 0);
    CHECK(prediction.confidence <= 65);
    CHECK(strstr(prediction.reason, "warming up") != NULL);
}

static void test_predictor_falls_back_for_sparse_weekday(void)
{
    struct cp_config cfg;
    struct cp_power_sample sample = {0};
    struct cp_history history = {0};
    struct cp_ready_targets ready_targets = {0};
    struct cp_unplug_event events[3];
    struct cp_prediction prediction;
    struct tm tmv;
    int trained_weekday;

    cp_config_defaults(&cfg);
    cfg.min_unplug_samples = 3;
    cfg.prep_window_minutes = 60;
    cfg.max_unplug_stdev_minutes = 30;
    sample.timestamp = test_today_at(8, 30);
    sample.ac_online = true;
    sample.capacity = 50;
    sample.status = CP_BATTERY_CHARGING;
    localtime_r(&sample.timestamp, &tmv);
    trained_weekday = (tmv.tm_wday + 1) % 7;
    for (size_t i = 0; i < 3; i++) {
        events[i] = (struct cp_unplug_event){
            .timestamp = sample.timestamp - (time_t)(i + 1) * 7 * 24 * 60 * 60,
            .weekday = trained_weekday,
            .minute_of_day = 9 * 60,
            .capacity = 80
        };
    }
    history.unplugs = events;
    history.unplug_count = 3;

    prediction = cp_predictor_decide(&cfg, &sample, &history, &ready_targets);
    CHECK(prediction.mode == CP_MODE_FULL);
    CHECK(prediction.source == CP_PREDICTION_SOURCE_GLOBAL_FALLBACK);
    CHECK(strstr(prediction.reason, "warming up") != NULL);
}

static void test_predictor_learns_multiple_windows_and_weights_recency(void)
{
    struct cp_config cfg;
    struct cp_power_sample sample = {0};
    struct cp_history history = {0};
    struct cp_ready_targets ready_targets = {0};
    struct cp_unplug_event events[12];
    struct cp_prediction prediction;
    struct tm tmv;
    int weekday;

    cp_config_defaults(&cfg);
    cfg.min_unplug_samples = 3;
    cfg.prep_window_minutes = 60;
    cfg.max_unplug_stdev_minutes = 30;
    sample.timestamp = test_today_at(13, 0);
    sample.ac_online = true;
    sample.capacity = 50;
    sample.status = CP_BATTERY_CHARGING;
    localtime_r(&sample.timestamp, &tmv);
    weekday = tmv.tm_wday;
    for (size_t i = 0; i < 3; i++) {
        events[i] = (struct cp_unplug_event){
            .timestamp = prior_week_at(sample.timestamp, (int)i + 1, 12, 0),
            .weekday = weekday,
            .minute_of_day = 12 * 60,
            .capacity = 80
        };
        events[i + 3] = (struct cp_unplug_event){
            .timestamp = prior_week_at(sample.timestamp, (int)i + 1, 16, 0),
            .weekday = weekday,
            .minute_of_day = 16 * 60,
            .capacity = 80
        };
    }
    history.unplugs = events;
    history.unplug_count = 6;
    prediction = cp_predictor_decide(&cfg, &sample, &history, &ready_targets);
    CHECK(prediction.source == CP_PREDICTION_SOURCE_WEEKDAY_HISTORY);
    CHECK(prediction.sample_count == 3);
    localtime_r(&prediction.target_time, &tmv);
    CHECK(tmv.tm_hour == 16 && tmv.tm_min == 0);

    cfg.max_unplug_stdev_minutes = 60;
    sample.timestamp = test_today_at(8, 30);
    for (size_t i = 0; i < 3; i++) {
        events[i] = (struct cp_unplug_event){
            .timestamp = sample.timestamp - (time_t)(50 + (int)i) * 24 * 60 * 60,
            .weekday = weekday,
            .minute_of_day = 9 * 60,
            .capacity = 80
        };
        events[i + 3] = (struct cp_unplug_event){
            .timestamp = sample.timestamp - (time_t)((int)i + 1) * 24 * 60 * 60,
            .weekday = weekday,
            .minute_of_day = 9 * 60 + 50,
            .capacity = 80
        };
    }
    prediction = cp_predictor_decide(&cfg, &sample, &history, &ready_targets);
    localtime_r(&prediction.target_time, &tmv);
    CHECK(tmv.tm_hour == 9 && tmv.tm_min == 50);

    cfg.max_unplug_stdev_minutes = 10;
    sample.timestamp = test_today_at(16, 30);
    for (size_t cluster = 0; cluster < 4; cluster++) {
        int hour = 8 + (int)cluster * 3;

        for (size_t i = 0; i < 3; i++) {
            size_t index = cluster * 3 + i;
            int weeks_ago = cluster == 3 ? 10 + (int)i : (int)i + 1;

            events[index] = (struct cp_unplug_event){
                .timestamp = prior_week_at(sample.timestamp, weeks_ago, hour, 0),
                .weekday = weekday,
                .minute_of_day = hour * 60,
                .capacity = 80
            };
        }
    }
    history.unplug_count = 12;
    prediction = cp_predictor_decide(&cfg, &sample, &history, &ready_targets);
    CHECK(prediction.mode == CP_MODE_NORMAL);
    localtime_r(&prediction.target_time, &tmv);
    CHECK(tmv.tm_hour == 8 && tmv.tm_min == 0);
}

static void test_predictor_uses_charge_rate_for_prep_window(void)
{
    struct cp_config cfg;
    struct cp_power_sample sample = {0};
    struct cp_history history = {0};
    struct cp_ready_targets ready_targets = {0};
    struct cp_unplug_event events[3];
    struct cp_charge_rate_observation rates[1];
    struct cp_prediction prediction;
    struct tm tmv;
    int weekday;

    cp_config_defaults(&cfg);
    cfg.min_unplug_samples = 3;
    cfg.prep_window_minutes = 120;
    cfg.charge_rate_safety_minutes = 20;
    cfg.max_unplug_stdev_minutes = 30;

    sample.timestamp = test_today_at(7, 30);
    sample.ac_online = true;
    sample.capacity = 50;
    sample.status = CP_BATTERY_CHARGING;
    localtime_r(&sample.timestamp, &tmv);
    weekday = tmv.tm_wday;

    events[0] = (struct cp_unplug_event){.weekday = weekday, .minute_of_day = 540, .capacity = 80};
    events[1] = (struct cp_unplug_event){.weekday = weekday, .minute_of_day = 545, .capacity = 81};
    events[2] = (struct cp_unplug_event){.weekday = weekday, .minute_of_day = 535, .capacity = 79};
    rates[0] = (struct cp_charge_rate_observation){.timestamp = sample.timestamp - 60, .percent_per_hour = 100};
    history.unplugs = events;
    history.unplug_count = 3;
    history.charge_rates = rates;
    history.charge_rate_count = 1;

    prediction = cp_predictor_decide(&cfg, &sample, &history, &ready_targets);
    CHECK(prediction.mode == CP_MODE_NORMAL);
    CHECK(prediction.state == CP_PREDICTION_READY);
    CHECK(prediction.next_wakeup > sample.timestamp);
    CHECK(strstr(prediction.reason, "100%/hour") != NULL);

    rates[0].percent_per_hour = 20;
    sample.timestamp = test_today_at(7, 0);
    prediction = cp_predictor_decide(&cfg, &sample, &history, &ready_targets);
    CHECK(prediction.mode == CP_MODE_FULL);
    CHECK(strstr(prediction.reason, "estimated charge prep") != NULL);
    CHECK(prediction.charge_rate_percent_per_hour == 20);
    CHECK(prediction.charge_rate_source == CP_CHARGE_RATE_OBSERVED);
}

static void test_predictor_uses_unit_safe_slower_charge_rate(void)
{
    struct cp_config cfg;
    struct cp_power_sample sample = {0};
    struct cp_history history = {0};
    struct cp_ready_targets ready_targets = {0};
    struct cp_unplug_event events[3];
    struct cp_charge_rate_observation rates[3];
    struct cp_prediction prediction;
    struct tm tmv;
    int weekday;

    cp_config_defaults(&cfg);
    cfg.min_unplug_samples = 3;
    cfg.max_unplug_stdev_minutes = 30;
    sample.timestamp = test_today_at(6, 0);
    sample.ac_online = true;
    sample.capacity = 50;
    sample.status = CP_BATTERY_CHARGING;
    sample.current_now_ua = 10000000;
    sample.charge_full_uah = 50000000;
    localtime_r(&sample.timestamp, &tmv);
    weekday = tmv.tm_wday;
    for (size_t i = 0; i < 3; i++) {
        events[i] = (struct cp_unplug_event){
            .timestamp = prior_week_at(sample.timestamp, (int)i + 1, 9, 0),
            .weekday = weekday,
            .minute_of_day = 9 * 60,
            .capacity = 80
        };
        rates[i] = (struct cp_charge_rate_observation){
            .timestamp = sample.timestamp - (time_t)(i + 1) * 60,
            .percent_per_hour = 60
        };
    }
    history.unplugs = events;
    history.unplug_count = 3;
    history.charge_rates = rates;
    history.charge_rate_count = 3;
    prediction = cp_predictor_decide(&cfg, &sample, &history, &ready_targets);
    CHECK(prediction.charge_rate_percent_per_hour == 20);
    CHECK(prediction.charge_rate_source == CP_CHARGE_RATE_CONSERVATIVE);

    sample.current_now_ua = 0;
    sample.power_now_uw = 10000000;
    sample.energy_full_uwh = 0;
    history.charge_rate_count = 0;
    prediction = cp_predictor_decide(&cfg, &sample, &history, &ready_targets);
    CHECK(prediction.charge_rate_percent_per_hour == 0);
    CHECK(prediction.charge_rate_source == CP_CHARGE_RATE_NONE);
    CHECK(prediction.prep_minutes == cfg.prep_window_minutes);
}

static void test_predictor_marks_threshold_reached(void)
{
    struct cp_config cfg;
    struct cp_power_sample sample = {0};
    struct cp_history history = {0};
    struct cp_ready_targets ready_targets = {0};
    struct cp_prediction prediction;

    cp_config_defaults(&cfg);

    sample.timestamp = test_today_at(9, 0);
    sample.ac_online = true;
    sample.capacity = 100;
    sample.status = CP_BATTERY_NOT_CHARGING;

    prediction = cp_predictor_decide(&cfg, &sample, &history, &ready_targets);
    CHECK(prediction.state == CP_PREDICTION_NOT_APPLICABLE);
    CHECK(prediction.threshold_reached);
    CHECK(prediction.battery_status == CP_BATTERY_NOT_CHARGING);
    CHECK(strstr(prediction.reason, "near full threshold") != NULL);
}

static void test_predictor_handles_overnight_and_grace_windows(void)
{
    struct cp_config cfg;
    struct cp_power_sample sample = {0};
    struct cp_history history = {0};
    struct cp_ready_targets ready_targets = {0};
    struct cp_unplug_event events[3];
    struct cp_prediction prediction;
    struct tm tmv;
    int tomorrow;

    cp_config_defaults(&cfg);
    cfg.min_unplug_samples = 3;
    cfg.prep_window_minutes = 120;
    cfg.max_unplug_stdev_minutes = 30;
    sample.timestamp = test_today_at(23, 30);
    sample.ac_online = true;
    sample.capacity = 50;
    sample.status = CP_BATTERY_CHARGING;
    localtime_r(&sample.timestamp, &tmv);
    tomorrow = (tmv.tm_wday + 1) % 7;
    for (size_t i = 0; i < 3; i++) {
        events[i] = (struct cp_unplug_event){
            .weekday = tomorrow,
            .minute_of_day = 60 + (int)i - 1,
            .capacity = 80
        };
    }
    history.unplugs = events;
    history.unplug_count = 3;
    prediction = cp_predictor_decide(&cfg, &sample, &history, &ready_targets);
    CHECK(prediction.mode == CP_MODE_FULL);
    CHECK(prediction.next_wakeup > sample.timestamp);

    sample.timestamp = test_today_at(9, 20);
    localtime_r(&sample.timestamp, &tmv);
    for (size_t i = 0; i < 3; i++) {
        events[i].weekday = tmv.tm_wday;
        events[i].minute_of_day = 540;
    }
    prediction = cp_predictor_decide(&cfg, &sample, &history, &ready_targets);
    CHECK(prediction.mode == CP_MODE_FULL);
    CHECK(strstr(prediction.reason, "grace period") != NULL);
}

static void test_predictor_uses_circular_midnight_statistics(void)
{
    struct cp_config cfg;
    struct cp_power_sample sample = {0};
    struct cp_history history = {0};
    struct cp_ready_targets ready_targets = {0};
    struct cp_unplug_event events[3] = {
        {.weekday = 0, .minute_of_day = 1430, .capacity = 80},
        {.weekday = 1, .minute_of_day = 10, .capacity = 80},
        {.weekday = 2, .minute_of_day = 0, .capacity = 80}
    };
    struct cp_prediction prediction;

    cp_config_defaults(&cfg);
    cfg.min_unplug_samples = 3;
    cfg.prep_window_minutes = 60;
    cfg.max_unplug_stdev_minutes = 30;
    sample.timestamp = test_today_at(23, 30);
    sample.ac_online = true;
    sample.capacity = 50;
    sample.status = CP_BATTERY_CHARGING;
    history.unplugs = events;
    history.unplug_count = 3;

    prediction = cp_predictor_decide(&cfg, &sample, &history, &ready_targets);
    CHECK(prediction.state == CP_PREDICTION_READY);
    CHECK(prediction.mode == CP_MODE_FULL);
}

void test_predictor_run(void)
{
    test_predictor_full_and_normal();
    test_predictor_insufficient_and_fallback();
    test_predictor_falls_back_for_sparse_weekday();
    test_predictor_learns_multiple_windows_and_weights_recency();
    test_predictor_uses_charge_rate_for_prep_window();
    test_predictor_uses_unit_safe_slower_charge_rate();
    test_predictor_marks_threshold_reached();
    test_predictor_handles_overnight_and_grace_windows();
    test_predictor_uses_circular_midnight_statistics();
}
