#ifndef CHARGEPLAN_MAIN_H
#define CHARGEPLAN_MAIN_H

#include "cli.h"
#include "chargeplan.h"
#include "config.h"

int cp_run_command(const struct cp_args *args);
int cp_run_tick(const struct cp_config *cfg, bool dry_run, struct cp_prediction *prediction_out);
int cp_run_predict(const struct cp_config *cfg, struct cp_prediction *prediction_out);

#endif
