#define _GNU_SOURCE

#include "daemon.h"

#include "main.h"
#include "power.h"
#include "predictor.h"

#include <errno.h>
#include <libudev.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/signalfd.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

static int arm_timer(int fd, time_t wakeup)
{
    struct itimerspec spec;

    memset(&spec, 0, sizeof(spec));
    if (wakeup > 0) {
        spec.it_value.tv_sec = wakeup;
    }
    return timerfd_settime(fd, TFD_TIMER_ABSTIME, &spec, NULL);
}

static int next_daemon_wakeup(const struct cp_config *cfg, const struct cp_prediction *prediction, time_t *wakeup)
{
    time_t now = time(NULL);
    time_t heartbeat;

    if (now == (time_t)-1) {
        return -1;
    }
    heartbeat = now + (time_t)cfg->daemon_tick_minutes * 60;
    if (prediction->next_wakeup > 0 && prediction->next_wakeup < heartbeat) {
        *wakeup = prediction->next_wakeup;
    } else {
        *wakeup = heartbeat;
    }
    return 0;
}

static void drain_udev(struct udev_monitor *monitor)
{
    for (;;) {
        struct udev_device *dev = udev_monitor_receive_device(monitor);

        if (!dev) {
            break;
        }
        udev_device_unref(dev);
    }
}

static int run_and_schedule(
    const struct cp_config *cfg,
    bool dry_run,
    int timer_fd,
    enum cp_charge_mode *last_mode,
    bool *have_last_mode
)
{
    struct cp_prediction prediction;
    time_t wakeup;

    if (cp_run_tick(cfg, dry_run, &prediction) != 0) {
        return -1;
    }
    if (!*have_last_mode || prediction.mode != *last_mode) {
        fprintf(stderr, "chargeplan: daemon: mode=%s state=%s reason=%s\n",
            cp_charge_mode_string(prediction.mode),
            cp_prediction_state_string(prediction.state), prediction.reason);
        *last_mode = prediction.mode;
        *have_last_mode = true;
    }
    if (next_daemon_wakeup(cfg, &prediction, &wakeup) != 0) {
        return -1;
    }
    return arm_timer(timer_fd, wakeup);
}

int cp_daemon_run(const struct cp_config *cfg, bool dry_run)
{
    struct udev *udev = NULL;
    struct udev_monitor *monitor = NULL;
    sigset_t mask;
    int signal_fd = -1;
    int timer_fd = -1;
    int monitor_fd;
    int rc = -1;
    enum cp_charge_mode last_mode = CP_MODE_NORMAL;
    bool have_last_mode = false;
    char battery[32];
    char ac_adapter[32];

    sigemptyset(&mask);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGTERM);
    if (sigprocmask(SIG_BLOCK, &mask, NULL) != 0) {
        return -1;
    }
    signal_fd = signalfd(-1, &mask, SFD_CLOEXEC);
    if (signal_fd < 0) {
        goto out;
    }

    timer_fd = timerfd_create(CLOCK_REALTIME, TFD_CLOEXEC);
    if (timer_fd < 0) {
        goto out;
    }

    udev = udev_new();
    if (!udev) {
        errno = ENODEV;
        goto out;
    }
    monitor = udev_monitor_new_from_netlink(udev, "udev");
    if (!monitor) {
        errno = ENODEV;
        goto out;
    }
    if (udev_monitor_filter_add_match_subsystem_devtype(monitor, "power_supply", NULL) < 0 ||
        udev_monitor_enable_receiving(monitor) < 0) {
        errno = EIO;
        goto out;
    }
    monitor_fd = udev_monitor_get_fd(monitor);
    if (monitor_fd < 0) {
        errno = EIO;
        goto out;
    }

    if (cp_power_resolve_battery(cfg, battery, sizeof(battery)) == 0 &&
        cp_power_resolve_ac_adapter(cfg, ac_adapter, sizeof(ac_adapter)) == 0) {
        fprintf(stderr, "chargeplan: daemon: battery=%s ac_adapter=%s backend=%s\n",
            battery, ac_adapter,
            cfg->backend == CP_BACKEND_AUTO
                ? (cp_power_sysfs_thresholds_available(cfg) ? "sysfs" : "tlp")
                : cp_backend_string(cfg->backend));
    }

    if (run_and_schedule(cfg, dry_run, timer_fd, &last_mode, &have_last_mode) != 0) {
        goto out;
    }

    for (;;) {
        struct pollfd fds[3] = {
            {.fd = monitor_fd, .events = POLLIN},
            {.fd = timer_fd, .events = POLLIN},
            {.fd = signal_fd, .events = POLLIN},
        };
        int ready = poll(fds, 3, -1);

        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            goto out;
        }
        if (fds[2].revents & POLLIN) {
            rc = 0;
            goto out;
        }
        if ((fds[0].revents | fds[1].revents | fds[2].revents) & (POLLERR | POLLHUP | POLLNVAL)) {
            errno = EIO;
            goto out;
        }
        {
            bool should_run = false;

            if (fds[0].revents & POLLIN) {
                if (cfg->event_debounce_ms > 0) {
                    (void)poll(NULL, 0, cfg->event_debounce_ms);
                }
                drain_udev(monitor);
                should_run = true;
            }
            if (fds[1].revents & POLLIN) {
                unsigned long long expirations;
                ssize_t nread;

                nread = read(timer_fd, &expirations, sizeof(expirations));
                if (nread != (ssize_t)sizeof(expirations)) {
                    goto out;
                }
                should_run = true;
            }
            if (should_run && run_and_schedule(
                    cfg, dry_run, timer_fd, &last_mode, &have_last_mode
                ) != 0) {
                goto out;
            }
        }
    }

out:
    if (monitor) {
        udev_monitor_unref(monitor);
    }
    if (udev) {
        udev_unref(udev);
    }
    if (timer_fd >= 0) {
        close(timer_fd);
    }
    if (signal_fd >= 0) {
        close(signal_fd);
    }
    sigprocmask(SIG_UNBLOCK, &mask, NULL);
    return rc;
}
