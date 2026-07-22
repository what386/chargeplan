#ifndef CHARGEPLAN_POWER_H
#define CHARGEPLAN_POWER_H

#include "chargeplan.h"
#include "config.h"

int cp_power_read_sample(const struct cp_config *cfg, struct cp_power_sample *sample);
int cp_power_get_thresholds(const struct cp_config *cfg, struct cp_thresholds *thresholds);
int cp_power_set_thresholds(const struct cp_config *cfg, struct cp_thresholds thresholds);
int cp_power_set_mode(const struct cp_config *cfg, enum cp_charge_mode mode);
bool cp_power_sysfs_thresholds_available(const struct cp_config *cfg);
int cp_power_detect_ac_adapter(char *buf, size_t buflen);
int cp_power_detect_battery(char *buf, size_t buflen);
int cp_power_resolve_ac_adapter(const struct cp_config *cfg, char *buf, size_t buflen);
int cp_power_resolve_battery(const struct cp_config *cfg, char *buf, size_t buflen);
const char *cp_battery_status_string(enum cp_battery_status status);
enum cp_battery_status cp_battery_status_from_string(const char *status);
const char *cp_charge_mode_string(enum cp_charge_mode mode);

#endif
