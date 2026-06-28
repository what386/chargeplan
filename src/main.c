#define _POSIX_C_SOURCE 200809L

#include "main.h"

#include "daemon.h"
#include "power.h"
#include "predictor.h"
#include "report.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static void print_help(FILE *out)
{
    fprintf(out,
        "Usage: chargeplan [--config PATH] [--dry-run] [--verbose] COMMAND\n"
        "\n"
        "Commands:\n"
        "  status   Show current power state and thresholds\n"
        "  tick     Run one evaluation cycle\n"
        "  daemon   Run event-driven daemon\n"
        "  predict  Show prediction without applying thresholds\n"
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

    return 0;
}

static int load_config(struct cp_config *cfg, const struct cp_args *args)
{
    cp_config_defaults(cfg);
    return cp_config_load(cfg, args->config_path);
}

static void print_prediction(const struct cp_prediction *prediction)
{
    char buf[64] = "none";
    struct tm tmv;

    if (prediction->next_wakeup > 0 && localtime_r(&prediction->next_wakeup, &tmv)) {
        strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tmv);
    }
    printf("Prediction: %s\n", cp_charge_mode_string(prediction->mode));
    printf("State: %s\n", cp_prediction_state_string(prediction->state));
    printf(
        "Battery status: %s%s\n",
        cp_battery_status_string(prediction->battery_status),
        prediction->threshold_reached ? " (threshold reached)" : ""
    );
    printf("Confidence: %d\n", prediction->confidence);
    printf("Reason: %s\n", prediction->reason);
    printf("Next wakeup: %s\n", buf);
}

static void print_status_line(
    const struct cp_power_sample *sample,
    const struct cp_thresholds *thresholds,
    bool have_thresholds
)
{
    printf(
        "Status: %s%s\n",
        cp_battery_status_string(sample->status),
        have_thresholds && sample->ac_online &&
            sample->status == CP_BATTERY_NOT_CHARGING &&
            sample->capacity >= thresholds->stop
            ? " (threshold reached)"
            : ""
    );
}

static int run_status(const struct cp_config *cfg)
{
    struct cp_power_sample sample;
    struct cp_thresholds thresholds;
    bool have_thresholds;
    const char *backend = cp_backend_string(cfg->backend);

    if (cp_power_read_sample(cfg, &sample) != 0) {
        return -1;
    }
    have_thresholds = cp_power_get_thresholds(cfg, &thresholds) == 0;
    if (cfg->backend == CP_BACKEND_AUTO) {
        backend = cp_power_sysfs_thresholds_available(cfg) ? "sysfs" : "tlp";
    }

    printf("Battery: %s\n", cfg->battery);
    printf("AC: %s\n", sample.ac_online ? "online" : "offline");
    printf("Capacity: %d%%\n", sample.capacity);
    print_status_line(&sample, &thresholds, have_thresholds);
    if (have_thresholds) {
        printf("Thresholds: %d/%d\n", thresholds.start, thresholds.stop);
    } else {
        printf("Thresholds: unavailable\n");
    }
    printf("Backend: %s\n", backend);
    return 0;
}

int cp_run_command(const struct cp_args *args)
{
    struct cp_config cfg;
    struct cp_prediction prediction;
    struct cp_thresholds thresholds;

    if (args->command == CP_CMD_HELP) {
        print_help(stdout);
        return 0;
    }

    if (load_config(&cfg, args) != 0) {
        perror("chargeplan: config");
        return 1;
    }

    switch (args->command) {
    case CP_CMD_STATUS:
        if (run_status(&cfg) != 0) {
            perror("chargeplan: status");
            return 1;
        }
        return 0;
    case CP_CMD_TICK:
        if (cp_run_tick(&cfg, args->dry_run, &prediction) != 0) {
            perror("chargeplan: tick");
            return 1;
        }
        print_prediction(&prediction);
        return 0;
    case CP_CMD_DAEMON:
        if (cp_daemon_run(&cfg, args->dry_run) != 0) {
            perror("chargeplan: daemon");
            return 1;
        }
        return 0;
    case CP_CMD_PREDICT:
        if (cp_run_predict(&cfg, &prediction) != 0) {
            perror("chargeplan: predict");
            return 1;
        }
        print_prediction(&prediction);
        return 0;
    case CP_CMD_FULL:
        thresholds = cfg.full_thresholds;
        if (!args->dry_run && cp_power_set_thresholds(&cfg, thresholds) != 0) {
            perror("chargeplan: full");
            return 1;
        }
        printf("%d/%d\n", thresholds.start, thresholds.stop);
        return 0;
    case CP_CMD_NORMAL:
        thresholds = cfg.normal_thresholds;
        if (!args->dry_run && cp_power_set_thresholds(&cfg, thresholds) != 0) {
            perror("chargeplan: normal");
            return 1;
        }
        printf("%d/%d\n", thresholds.start, thresholds.stop);
        return 0;
    case CP_CMD_CONFIG:
        cp_config_print(&cfg);
        return 0;
    case CP_CMD_REPORT:
        if (cp_report_print(&cfg, stdout) != 0) {
            perror("chargeplan: report");
            return 1;
        }
        return 0;
    case CP_CMD_HELP:
        print_help(stdout);
        return 0;
    }
    errno = EINVAL;
    return 1;
}

int main(int argc, char **argv)
{
    struct cp_args args;

    if (argc == 1) {
        print_help(stderr);
        return 2;
    }
    if (cp_parse_args(argc, argv, &args) != 0) {
        print_help(stderr);
        return 2;
    }
    return cp_run_command(&args);
}
