#ifndef CHARGEPLAN_PREDICTOR_H
#define CHARGEPLAN_PREDICTOR_H

#include "chargeplan.h"
#include "config.h"

struct cp_prediction cp_predictor_decide(
    const struct cp_config *cfg,
    const struct cp_power_sample *sample,
    const struct cp_history *history,
    const struct cp_ready_targets *ready_targets
);

const char *cp_prediction_state_string(enum cp_prediction_state state);
const char *cp_prediction_source_string(enum cp_prediction_source source);
const char *cp_charge_rate_source_string(enum cp_charge_rate_source source);

#endif
