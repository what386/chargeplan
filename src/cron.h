#ifndef CHARGEPLAN_CRON_H
#define CHARGEPLAN_CRON_H

#include <stdbool.h>
#include <time.h>

struct cp_cron_schedule {
    bool minute[60];
    bool hour[24];
    bool day_of_month[32];
    bool month[13];
    bool day_of_week[7];
    bool dom_any;
    bool dow_any;
};

int cp_cron_parse(const char *expr, struct cp_cron_schedule *schedule);
time_t cp_cron_next_occurrence(const struct cp_cron_schedule *schedule, time_t start);
time_t cp_cron_previous_occurrence(const struct cp_cron_schedule *schedule, time_t start);

#endif
