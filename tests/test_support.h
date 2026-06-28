#ifndef TEST_SUPPORT_H
#define TEST_SUPPORT_H

#define _POSIX_C_SOURCE 200809L

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

extern int test_failures;

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        test_failures++; \
        return; \
    } \
} while (0)

void test_write_text(const char *path, const char *value);
void test_make_temp_dir(char *buf, size_t buflen, const char *prefix);
time_t test_today_at(int hour, int minute);
void test_create_fake_sysfs(char *root, size_t root_len);

#endif
