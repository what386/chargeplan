#define _POSIX_C_SOURCE 200809L

#include "utils.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

int cp_read_file_string(const char *path, char *buf, size_t buflen)
{
    FILE *f;
    size_t n;

    if (buflen == 0) {
        errno = EINVAL;
        return -1;
    }

    f = fopen(path, "r");
    if (!f) {
        return -1;
    }

    n = fread(buf, 1, buflen - 1, f);
    if (ferror(f)) {
        fclose(f);
        return -1;
    }
    fclose(f);

    buf[n] = '\0';
    cp_trim(buf);
    return 0;
}

int cp_read_file_int(const char *path, int *value)
{
    char buf[64];

    if (cp_read_file_string(path, buf, sizeof(buf)) != 0) {
        return -1;
    }

    return cp_parse_int(buf, INT_MIN, INT_MAX, value);
}

int cp_write_file_int(const char *path, int value)
{
    FILE *f = fopen(path, "w");

    if (!f) {
        return -1;
    }
    if (fprintf(f, "%d\n", value) < 0) {
        fclose(f);
        return -1;
    }
    if (fclose(f) != 0) {
        return -1;
    }
    return 0;
}

int cp_mkdir_p(const char *path)
{
    char tmp[512];
    size_t len;

    if (!path || !*path) {
        errno = EINVAL;
        return -1;
    }
    if (snprintf(tmp, sizeof(tmp), "%s", path) >= (int)sizeof(tmp)) {
        errno = ENAMETOOLONG;
        return -1;
    }

    len = strlen(tmp);
    if (len > 1 && tmp[len - 1] == '/') {
        tmp[len - 1] = '\0';
    }

    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
                return -1;
            }
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
        return -1;
    }
    return 0;
}

int cp_parent_dir(char *buf, size_t buflen, const char *path)
{
    char *slash;

    if (snprintf(buf, buflen, "%s", path) >= (int)buflen) {
        errno = ENAMETOOLONG;
        return -1;
    }
    slash = strrchr(buf, '/');
    if (!slash) {
        if (snprintf(buf, buflen, ".") >= (int)buflen) {
            errno = ENAMETOOLONG;
            return -1;
        }
        return 0;
    }
    if (slash == buf) {
        slash[1] = '\0';
    } else {
        *slash = '\0';
    }
    return 0;
}

char *cp_trim(char *s)
{
    char *end;

    while (*s && isspace((unsigned char)*s)) {
        s++;
    }
    if (*s == '\0') {
        return s;
    }
    end = s + strlen(s) - 1;
    while (end > s && isspace((unsigned char)*end)) {
        *end = '\0';
        end--;
    }
    return s;
}

int cp_parse_int(const char *s, int min, int max, int *out)
{
    char *end = NULL;
    long value;

    errno = 0;
    value = strtol(s, &end, 10);
    if (errno != 0 || end == s) {
        return -1;
    }
    while (*end) {
        if (!isspace((unsigned char)*end)) {
            errno = EINVAL;
            return -1;
        }
        end++;
    }
    if (value < min || value > max) {
        errno = ERANGE;
        return -1;
    }
    *out = (int)value;
    return 0;
}

int cp_run_subprocess(char *const argv[])
{
    pid_t pid = fork();
    int status;

    if (pid < 0) {
        return -1;
    }
    if (pid == 0) {
        execvp(argv[0], argv);
        _exit(127);
    }
    do {
        if (waitpid(pid, &status, 0) < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        break;
    } while (1);

    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        errno = WIFEXITED(status) && WEXITSTATUS(status) == 127 ? ENOENT : EIO;
        return -1;
    }
    return 0;
}
