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
    bool found = false;

    memset(allowed, 0, (size_t)(max + 1) * sizeof(*allowed));
    if (!expr || *expr == '\0' || expr[0] == ',' || expr[strlen(expr) - 1] == ',' ||
        strstr(expr, ",,") != NULL) {
        errno = EINVAL;
        return -1;
    }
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
            if (value < min || value > max) {
                errno = ERANGE;
                return -1;
            }
            allowed[value] = true;
            found = true;
        }
    }
    if (!found) {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

static int parse_weekday_field(const char *expr, struct cp_cron_schedule *schedule)
{
    char buf[128];
    char *save = NULL;
    char *token;
    bool found = false;

    memset(schedule->day_of_week, 0, sizeof(schedule->day_of_week));
    schedule->dow_any = false;
    if (!expr || *expr == '\0' || expr[0] == ',' || expr[strlen(expr) - 1] == ',' ||
        strstr(expr, ",,") != NULL) {
        errno = EINVAL;
        return -1;
    }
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
                    found = true;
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
            found = true;
        }
    }
    if (!found && !schedule->dow_any) {
        errno = EINVAL;
        return -1;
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
    time_t threshold = start - (start % 60);

    if (threshold < start) {
        threshold += 60;
    }
    for (int day = 0; day < 5 * 366; day++) {
        time_t day_start = threshold;
        struct tm expected;

        if (!localtime_r(&day_start, &expected)) {
            return 0;
        }
        expected.tm_sec = 0;
        expected.tm_min = 0;
        expected.tm_hour = 0;
        expected.tm_mday += day;
        expected.tm_isdst = -1;
        day_start = mktime(&expected);
        if (day_start == (time_t)-1 || !localtime_r(&day_start, &expected)) {
            return 0;
        }
        for (int hour = 0; hour < 24; hour++) {
            if (!schedule->hour[hour]) {
                continue;
            }
            for (int minute = 0; minute < 60; minute++) {
                struct tm candidate_tm = expected;
                struct tm actual;
                time_t candidate;

                if (!schedule->minute[minute]) {
                    continue;
                }
                candidate_tm.tm_hour = hour;
                candidate_tm.tm_min = minute;
                candidate_tm.tm_sec = 0;
                candidate_tm.tm_isdst = -1;
                candidate = mktime(&candidate_tm);
                if (candidate < threshold || candidate == (time_t)-1 ||
                    !localtime_r(&candidate, &actual) ||
                    actual.tm_year != expected.tm_year || actual.tm_mon != expected.tm_mon ||
                    actual.tm_mday != expected.tm_mday || !cron_matches(schedule, &actual)) {
                    continue;
                }
                return candidate;
            }
        }
    }
    errno = ENOENT;
    return 0;
}

time_t cp_cron_previous_occurrence(const struct cp_cron_schedule *schedule, time_t start)
{
    time_t threshold = start - (start % 60);

    for (int day = 0; day < 5 * 366; day++) {
        time_t day_start = threshold;
        struct tm expected;

        if (!localtime_r(&day_start, &expected)) {
            return 0;
        }
        expected.tm_sec = 0;
        expected.tm_min = 0;
        expected.tm_hour = 0;
        expected.tm_mday -= day;
        expected.tm_isdst = -1;
        day_start = mktime(&expected);
        if (day_start == (time_t)-1 || !localtime_r(&day_start, &expected)) {
            return 0;
        }
        for (int hour = 23; hour >= 0; hour--) {
            if (!schedule->hour[hour]) {
                continue;
            }
            for (int minute = 59; minute >= 0; minute--) {
                struct tm candidate_tm = expected;
                struct tm actual;
                time_t candidate;

                if (!schedule->minute[minute]) {
                    continue;
                }
                candidate_tm.tm_hour = hour;
                candidate_tm.tm_min = minute;
                candidate_tm.tm_sec = 0;
                candidate_tm.tm_isdst = -1;
                candidate = mktime(&candidate_tm);
                if (candidate > threshold || candidate == (time_t)-1 ||
                    !localtime_r(&candidate, &actual) ||
                    actual.tm_year != expected.tm_year || actual.tm_mon != expected.tm_mon ||
                    actual.tm_mday != expected.tm_mday || !cron_matches(schedule, &actual)) {
                    continue;
                }
                return candidate;
            }
        }
    }
    errno = ENOENT;
    return 0;
}
