#ifndef CHARGEPLAN_STORE_H
#define CHARGEPLAN_STORE_H

#include <stdbool.h>

#include "chargeplan.h"
#include "config.h"

struct cp_store;

int cp_store_open(const struct cp_config *cfg, struct cp_store **store);
int cp_store_open_readonly(const struct cp_config *cfg, struct cp_store **store);
void cp_store_close(struct cp_store *store);
int cp_store_init_schema(struct cp_store *store, const struct cp_config *cfg);
int cp_store_insert_sample(struct cp_store *store, const struct cp_power_sample *sample);
int cp_store_insert_ready_target(struct cp_store *store, const struct cp_ready_target *target);
int cp_store_get_last_sample(struct cp_store *store, struct cp_power_sample *sample, bool *found);
int cp_store_get_unplug_events(struct cp_store *store, int days, struct cp_history *history);
int cp_store_get_ready_targets(struct cp_store *store, struct cp_ready_targets *targets);
void cp_history_free(struct cp_history *history);
void cp_ready_targets_free(struct cp_ready_targets *targets);

#endif
