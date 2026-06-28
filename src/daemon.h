#ifndef CHARGEPLAN_DAEMON_H
#define CHARGEPLAN_DAEMON_H

#include <stdbool.h>

#include "config.h"

int cp_daemon_run(const struct cp_config *cfg, bool dry_run);

#endif
