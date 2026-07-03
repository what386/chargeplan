#define _POSIX_C_SOURCE 200809L

#include "cli.h"

#include "utils.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

static int append_string(const char ***items, size_t *count, const char *value)
{
    const char **next;

    next = realloc((void *)*items, (*count + 1) * sizeof(*next));
    if (!next) {
        errno = ENOMEM;
        return -1;
    }
    next[*count] = value;
    *items = next;
    (*count)++;
    return 0;
}

static void print_help(FILE *out)
{
    fprintf(
        out,
        "Usage: chargeplan [--config PATH] [--dry-run] [--verbose] COMMAND\n"
        "\n"
        "Commands:\n"
        "  status   Show current power state and thresholds\n"
        "  tick     Run one evaluation cycle\n"
        "  daemon   Run event-driven daemon\n"
        "  predict  Show prediction without applying thresholds\n"
        "  ready    Store battery-ready targets\n"
        "  full     Apply full-charge thresholds\n"
        "  normal   Apply normal thresholds\n"
        "  config   Print resolved configuration\n"
        "  report   Print history and prediction report\n"
        "  help     Show this help\n"
    );
}

static int command_from_string(const char *value, enum cp_command *command)
{
    if (strcmp(value, "status") == 0) {
        *command = CP_CMD_STATUS;
    } else if (strcmp(value, "tick") == 0) {
        *command = CP_CMD_TICK;
    } else if (strcmp(value, "daemon") == 0) {
        *command = CP_CMD_DAEMON;
    } else if (strcmp(value, "predict") == 0) {
        *command = CP_CMD_PREDICT;
    } else if (strcmp(value, "ready") == 0) {
        *command = CP_CMD_READY;
    } else if (strcmp(value, "full") == 0) {
        *command = CP_CMD_FULL;
    } else if (strcmp(value, "normal") == 0) {
        *command = CP_CMD_NORMAL;
    } else if (strcmp(value, "config") == 0) {
        *command = CP_CMD_CONFIG;
    } else if (strcmp(value, "report") == 0) {
        *command = CP_CMD_REPORT;
    } else if (strcmp(value, "help") == 0) {
        *command = CP_CMD_HELP;
    } else {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

int cp_parse_args(int argc, char **argv, struct cp_args *args)
{
    bool have_command = false;

    memset(args, 0, sizeof(*args));
    args->command = CP_CMD_HELP;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--config") == 0) {
            if (++i >= argc) {
                errno = EINVAL;
                return -1;
            }
            args->config_path = argv[i];
        } else if (strcmp(argv[i], "--dry-run") == 0 || strcmp(argv[i], "-n") == 0) {
            args->dry_run = true;
        } else if (strcmp(argv[i], "--verbose") == 0 || strcmp(argv[i], "-v") == 0) {
            args->verbose = true;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            args->command = CP_CMD_HELP;
            have_command = true;
        } else if (have_command && args->command == CP_CMD_READY &&
            (strcmp(argv[i], "--at") == 0 || strcmp(argv[i], "--on") == 0 || strcmp(argv[i], "--cron") == 0)) {
            if (++i >= argc) {
                errno = EINVAL;
                return -1;
            }
            if (strcmp(argv[i - 1], "--at") == 0) {
                if (append_string(&args->ready.ats, &args->ready.at_count, argv[i]) != 0) {
                    return -1;
                }
            } else if (strcmp(argv[i - 1], "--on") == 0) {
                if (append_string(&args->ready.ons, &args->ready.on_count, argv[i]) != 0) {
                    return -1;
                }
            } else {
                if (append_string(&args->ready.crons, &args->ready.cron_count, argv[i]) != 0) {
                    return -1;
                }
            }
        } else if (!have_command) {
            if (command_from_string(argv[i], &args->command) != 0) {
                return -1;
            }
            have_command = true;
        } else {
            errno = EINVAL;
            return -1;
        }
    }

    if (args->command == CP_CMD_READY && args->ready.cron_count == 0 &&
        (args->ready.at_count == 0 || args->ready.on_count == 0)) {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

void cp_args_free(struct cp_args *args)
{
    if (!args) {
        return;
    }
    free((void *)args->ready.ats);
    free((void *)args->ready.ons);
    free((void *)args->ready.crons);
    args->ready.ats = NULL;
    args->ready.ons = NULL;
    args->ready.crons = NULL;
    args->ready.at_count = 0;
    args->ready.on_count = 0;
    args->ready.cron_count = 0;
}

void cp_cli_print_help(FILE *out)
{
    print_help(out);
}
