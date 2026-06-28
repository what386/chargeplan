#ifndef CHARGEPLAN_MAIN_H
#define CHARGEPLAN_MAIN_H

#include <stdbool.h>

#include "chargeplan.h"
#include "config.h"

enum cp_command {
    CP_CMD_STATUS,
    CP_CMD_TICK,
    CP_CMD_DAEMON,
    CP_CMD_PREDICT,
    CP_CMD_FULL,
    CP_CMD_NORMAL,
    CP_CMD_CONFIG,
    CP_CMD_REPORT,
    CP_CMD_HELP
};

struct cp_args {
    enum cp_command command;
    const char *config_path;
    bool verbose;
    bool dry_run;
};

int cp_parse_args(int argc, char **argv, struct cp_args *args);
int cp_run_command(const struct cp_args *args);
int cp_run_tick(const struct cp_config *cfg, bool dry_run, struct cp_prediction *prediction_out);
int cp_run_predict(const struct cp_config *cfg, struct cp_prediction *prediction_out);

#endif
