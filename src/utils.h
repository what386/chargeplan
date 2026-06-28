#ifndef CHARGEPLAN_UTILS_H
#define CHARGEPLAN_UTILS_H

#include <stddef.h>

int cp_read_file_string(const char *path, char *buf, size_t buflen);
int cp_read_file_int(const char *path, int *value);
int cp_write_file_int(const char *path, int value);
int cp_mkdir_p(const char *path);
int cp_parent_dir(char *buf, size_t buflen, const char *path);
char *cp_trim(char *s);
int cp_parse_int(const char *s, int min, int max, int *out);
int cp_run_subprocess(char *const argv[]);

#endif
