#define _POSIX_C_SOURCE 200809L

#include "cron.h"

#include "utils.h"

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static int parse_int_token(const char *value, int min, int max, int *out)
{
    return cp_parse_int(value, min, max, out);
}

static int parse_numeric_field(const char *expr, int min, int max, bool *allowed)
{
    char buf[128];
    char *save = NULL;
    char *token;
    int range_size = max - min + 1;

    memset(allowed, 0, (size_t)range_size * sizeof(*allowed));
    if (snprintf(buf, sizeof(buf), "%s", expr) >= (int)sizeof(buf)) {
        errno = ENAMETOOLONG;
        return -1;
    }

    for (token = strtok_r(buf, ",", &save); token; token = strtok_r(NULL, ",", &save)) {
        char *step_str;
        char *range_str;
        int step = 1;
        int start;
        int end;

        token = cp_trim(token);
        if (*token == '\0') {
            errno = EINVAL;
            return -1;
        }

        step_str = strchr(token, '/');
        if (step_str) {
            *step_str = '\0';
            if (parse_int_token(cp_trim(step_str + 1), 1, range_size, &step) != 0) {
                return -1;
            }
        }

        if (strcmp(token, "*") == 0) {
            start = min;
            end = max;
        } else {
            range_str = strchr(token, '-');
            if (range_str) {
                *range_str = '\0';
                if (parse_int_token(cp_trim(token), min, max, &start) != 0 ||
                    parse_int_token(cp_trim(range_str + 1), min, max, &end) != 0) {
                    return -1;
                }
            } else {
                if (parse_int_token(cp_trim(token), min, max, &start) != 0) {
                    return -1;
                }
                end = start;
            }
        }

        if (start > end) {
            errno = EINVAL;
            return -1;
        }

        for (int value = start; value <= end; value += step) {
            int index = value - min;

            if (index < 0 || index >= range_size) {
                errno = ERANGE;
                return -1;
            }
            allowed[index] = true;
        }
    }

    return 0;
}

static int parse_weekday_field(const char *expr, struct cp_cron_schedule *schedule)
{
    char buf[128];
    char *save = NULL;
    char *token;

    memset(schedule->day_of_week, 0, sizeof(schedule->day_of_week));
    schedule->dow_any = false;
    if (snprintf(buf, sizeof(buf), "%s", expr) >= (int)sizeof(buf)) {
        errno = ENAMETOOLONG;
        return -1;
    }

    for (token = strtok_r(buf, ",", &save); token; token = strtok_r(NULL, ",", &save)) {
        char *step_str;
        char *range_str;
        int step = 1;
        int start;
        int end;

        token = cp_trim(token);
        if (*token == '\0') {
            errno = EINVAL;
            return -1;
        }
        step_str = strchr(token, '/');
        if (step_str) {
            *step_str = '\0';
            if (parse_int_token(cp_trim(step_str + 1), 1, 7, &step) != 0) {
                return -1;
            }
        }

        if (strcmp(token, "*") == 0) {
            if (step == 1) {
                schedule->dow_any = true;
                memset(schedule->day_of_week, 1, sizeof(schedule->day_of_week));
            } else {
                start = 0;
                end = 7;
                for (int value = start; value <= end; value += step) {
                    int index = value == 7 ? 0 : value;

                    if (index < 0 || index > 6) {
                        errno = ERANGE;
                        return -1;
                    }
                    schedule->day_of_week[index] = true;
                }
            }
            continue;
        }

        range_str = strchr(token, '-');
        if (range_str) {
            *range_str = '\0';
            if (parse_int_token(cp_trim(token), 0, 7, &start) != 0 ||
                parse_int_token(cp_trim(range_str + 1), 0, 7, &end) != 0) {
                return -1;
            }
        } else {
            if (parse_int_token(cp_trim(token), 0, 7, &start) != 0) {
                return -1;
            }
            end = start;
        }

        if (start > end) {
            errno = EINVAL;
            return -1;
        }
        for (int value = start; value <= end; value += step) {
            int index = value == 7 ? 0 : value;

            if (index < 0 || index > 6) {
                errno = ERANGE;
                return -1;
            }
            schedule->day_of_week[index] = true;
        }
    }

    return 0;
}

static bool cron_matches(const struct cp_cron_schedule *schedule, const struct tm *tmv)
{
    bool dom_match;
    bool dow_match;

    if (!schedule->minute[tmv->tm_min] || !schedule->hour[tmv->tm_hour] ||
        !schedule->month[tmv->tm_mon + 1]) {
        return false;
    }

    dom_match = schedule->day_of_month[tmv->tm_mday];
    dow_match = schedule->day_of_week[tmv->tm_wday];

    if (schedule->dom_any && schedule->dow_any) {
        return true;
    }
    if (schedule->dom_any) {
        return dow_match;
    }
    if (schedule->dow_any) {
        return dom_match;
    }
    return dom_match || dow_match;
}

int cp_cron_parse(const char *expr, struct cp_cron_schedule *schedule)
{
    char buf[128];
    char *fields[5];
    char *save = NULL;
    int count = 0;

    memset(schedule, 0, sizeof(*schedule));
    if (snprintf(buf, sizeof(buf), "%s", expr) >= (int)sizeof(buf)) {
        errno = ENAMETOOLONG;
        return -1;
    }

    for (char *token = strtok_r(buf, " \t", &save); token; token = strtok_r(NULL, " \t", &save)) {
        if (count >= 5) {
            errno = EINVAL;
            return -1;
        }
        fields[count++] = token;
    }
    if (count != 5) {
        errno = EINVAL;
        return -1;
    }

    if (parse_numeric_field(fields[0], 0, 59, schedule->minute) != 0) {
        return -1;
    }
    if (parse_numeric_field(fields[1], 0, 23, schedule->hour) != 0) {
        return -1;
    }
    if (strcmp(fields[2], "*") == 0) {
        schedule->dom_any = true;
        memset(schedule->day_of_month, 1, sizeof(schedule->day_of_month));
    } else if (parse_numeric_field(fields[2], 1, 31, schedule->day_of_month) != 0) {
        return -1;
    }
    if (strcmp(fields[3], "*") == 0) {
        memset(schedule->month, 1, sizeof(schedule->month));
    } else if (parse_numeric_field(fields[3], 1, 12, schedule->month) != 0) {
        return -1;
    }
    if (parse_weekday_field(fields[4], schedule) != 0) {
        return -1;
    }

    return 0;
}

time_t cp_cron_next_occurrence(const struct cp_cron_schedule *schedule, time_t start)
{
    time_t candidate = start - (start % 60);
    struct tm tmv;

    if (candidate < start) {
        candidate += 60;
    }
    for (int i = 0; i < 366 * 24 * 60; i++, candidate += 60) {
        if (!localtime_r(&candidate, &tmv)) {
            return 0;
        }
        if (cron_matches(schedule, &tmv)) {
            return candidate;
        }
    }
    errno = ENOENT;
    return 0;
}
