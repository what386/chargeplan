#ifndef CHARGEPLAN_CLI_H
#define CHARGEPLAN_CLI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

enum cp_command {
    CP_CMD_STATUS,
    CP_CMD_TICK,
    CP_CMD_DAEMON,
    CP_CMD_PREDICT,
    CP_CMD_READY,
    CP_CMD_FULL,
    CP_CMD_NORMAL,
    CP_CMD_CONFIG,
    CP_CMD_REPORT,
    CP_CMD_HELP
};

struct cp_ready_args {
    enum {
        CP_READY_NONE,
        CP_READY_ADD,
        CP_READY_LIST,
        CP_READY_REMOVE,
        CP_READY_CLEAR
    } action;
    const char **ats;
    size_t at_count;
    const char **ons;
    size_t on_count;
    const char **crons;
    size_t cron_count;
    const char **ids;
    size_t id_count;
};

struct cp_args {
    enum cp_command command;
    const char *config_path;
    bool dry_run;
    struct cp_ready_args ready;
};

int cp_parse_args(int argc, char **argv, struct cp_args *args);
void cp_args_free(struct cp_args *args);
void cp_cli_print_help(FILE *out);

#endif
