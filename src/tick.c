#define _POSIX_C_SOURCE 200809L

#include "main.h"

#include "power.h"
#include "predictor.h"
#include "store.h"

#include <errno.h>
#include <string.h>

int cp_run_tick(const struct cp_config *cfg, bool dry_run, struct cp_prediction *prediction_out)
{
    struct cp_store *store = NULL;
    struct cp_power_sample sample;
    struct cp_history history = {0};
    struct cp_ready_targets ready_targets = {0};
    struct cp_prediction prediction;
    int rc = -1;

    if (cp_power_read_sample(cfg, &sample) != 0) {
        return -1;
    }
    if (cp_store_open(cfg, &store) != 0) {
        return -1;
    }
    if (cp_store_init_schema(store, cfg) != 0) {
        goto out;
    }
    if (cp_store_record_sample(store, cfg, &sample) != 0) {
        goto out;
    }
    if (cp_store_get_unplug_events(store, cfg->history_days, &history) != 0) {
        goto out;
    }
    if (cp_store_get_ready_targets(store, &ready_targets) != 0) {
        goto out;
    }

    prediction = cp_predictor_decide(cfg, &sample, &history, &ready_targets);
    if (!dry_run && cp_power_set_mode(cfg, prediction.mode) != 0) {
        goto out;
    }
    if (prediction_out) {
        *prediction_out = prediction;
    }
    rc = 0;

out:
    cp_history_free(&history);
    cp_ready_targets_free(&ready_targets);
    cp_store_close(store);
    return rc;
}

int cp_run_predict(const struct cp_config *cfg, struct cp_prediction *prediction_out)
{
    struct cp_store *store = NULL;
    struct cp_power_sample sample;
    struct cp_history history = {0};
    struct cp_ready_targets ready_targets = {0};
    int rc = -1;

    if (!prediction_out) {
        errno = EINVAL;
        return -1;
    }
    if (cp_power_read_sample(cfg, &sample) != 0) {
        return -1;
    }
    if (cp_store_open_readonly(cfg, &store) != 0) {
        if (errno == ENOENT) {
            *prediction_out = cp_predictor_decide(cfg, &sample, &history, &ready_targets);
            return 0;
        }
        return -1;
    }
    if (cp_store_get_unplug_events(store, cfg->history_days, &history) != 0) {
        goto out;
    }
    if (cp_store_get_ready_targets(store, &ready_targets) != 0) {
        goto out;
    }

    *prediction_out = cp_predictor_decide(cfg, &sample, &history, &ready_targets);
    rc = 0;

out:
    cp_history_free(&history);
    cp_ready_targets_free(&ready_targets);
    cp_store_close(store);
    return rc;
}
