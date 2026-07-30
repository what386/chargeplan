#define _POSIX_C_SOURCE 200809L

#include "test_support.h"

#include "utils.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int test_failures;

void test_write_text(const char *path, const char *value)
{
    FILE *f = fopen(path, "w");

    if (!f) {
        perror(path);
        exit(1);
    }
    fputs(value, f);
    fclose(f);
}

void test_make_temp_dir(char *buf, size_t buflen, const char *prefix)
{
    snprintf(buf, buflen, "/tmp/%s.XXXXXX", prefix);
    if (!mkdtemp(buf)) {
        perror("mkdtemp");
        exit(1);
    }
}

time_t test_today_at(int hour, int minute)
{
    time_t now = time(NULL);
    struct tm tmv;

    localtime_r(&now, &tmv);
    tmv.tm_hour = hour;
    tmv.tm_min = minute;
    tmv.tm_sec = 0;
    tmv.tm_isdst = -1;
    return mktime(&tmv);
}

void test_create_fake_sysfs(char *root, size_t root_len)
{
    char path[256];

    test_make_temp_dir(root, root_len, "chargeplan-sysfs");
    snprintf(path, sizeof(path), "%s/AC", root);
    cp_mkdir_p(path);
    snprintf(path, sizeof(path), "%s/BAT0", root);
    cp_mkdir_p(path);

    snprintf(path, sizeof(path), "%s/AC/type", root);
    test_write_text(path, "Mains\n");
    snprintf(path, sizeof(path), "%s/AC/online", root);
    test_write_text(path, "1\n");
    snprintf(path, sizeof(path), "%s/BAT0/type", root);
    test_write_text(path, "Battery\n");
    snprintf(path, sizeof(path), "%s/BAT0/capacity", root);
    test_write_text(path, "55\n");
    snprintf(path, sizeof(path), "%s/BAT0/status", root);
    test_write_text(path, "Charging\n");
    snprintf(path, sizeof(path), "%s/BAT0/power_now", root);
    test_write_text(path, "45000000\n");
    snprintf(path, sizeof(path), "%s/BAT0/energy_now", root);
    test_write_text(path, "30000000\n");
    snprintf(path, sizeof(path), "%s/BAT0/energy_full", root);
    test_write_text(path, "60000000\n");
    snprintf(path, sizeof(path), "%s/BAT0/current_now", root);
    test_write_text(path, "3000000\n");
    snprintf(path, sizeof(path), "%s/BAT0/charge_now", root);
    test_write_text(path, "25000000\n");
    snprintf(path, sizeof(path), "%s/BAT0/charge_full", root);
    test_write_text(path, "50000000\n");
    snprintf(path, sizeof(path), "%s/BAT0/charge_control_start_threshold", root);
    test_write_text(path, "75\n");
    snprintf(path, sizeof(path), "%s/BAT0/charge_control_end_threshold", root);
    test_write_text(path, "80\n");
}
