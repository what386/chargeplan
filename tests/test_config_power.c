#define _POSIX_C_SOURCE 200809L

#include "test_support.h"

#include "config.h"
#include "power.h"

#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static void test_config_defaults_and_validation(void)
{
    struct cp_config cfg;

    cp_config_defaults(&cfg);
    CHECK(strcmp(cfg.battery, "auto") == 0);
    CHECK(strcmp(cfg.ac_adapter, "auto") == 0);
    CHECK(cfg.normal_thresholds.start == 75);
    CHECK(cfg.normal_thresholds.stop == 80);
    CHECK(cfg.full_thresholds.start == 95);
    CHECK(cfg.full_thresholds.stop == 100);
    CHECK(cfg.charge_rate_safety_minutes == 20);
    CHECK(cfg.recency_half_life_days == 21);
    CHECK(cfg.ready_match_window_minutes == 180);
    CHECK(cfg.ready_max_shift_minutes == 90);
    CHECK(cfg.daemon_tick_minutes == 5);
    CHECK(strcmp(cfg.config_path, "/etc/chargeplan/config") == 0);
    CHECK(strcmp(cfg.db_path, "/var/lib/chargeplan/chargeplan.db") == 0);
    CHECK(cp_config_validate(&cfg) == 0);

    cfg.normal_thresholds.start = 90;
    cfg.normal_thresholds.stop = 80;
    CHECK(cp_config_validate(&cfg) != 0);

    cp_config_defaults(&cfg);
    cfg.normal_thresholds.stop = 100;
    cfg.full_thresholds.stop = 95;
    CHECK(cp_config_validate(&cfg) != 0);

    cp_config_defaults(&cfg);
    cfg.ready_max_shift_minutes = cfg.ready_match_window_minutes + 1;
    CHECK(cp_config_validate(&cfg) != 0);
}

static void test_config_file_parse(void)
{
    char dir[128];
    char path[256];
    struct cp_config cfg;

    test_make_temp_dir(dir, sizeof(dir), "chargeplan-config");
    snprintf(path, sizeof(path), "%s/config", dir);
    test_write_text(path,
        "# test\n"
        "battery=auto\n"
        "ac_adapter=AC\n"
        "normal_start=70\n"
        "normal_stop=79\n"
        "recency_half_life_days=14\n"
        "ready_match_window_minutes=240\n"
        "ready_max_shift_minutes=45\n"
        "daemon_tick_minutes=10\n"
        "backend=sysfs\n"
    );

    cp_config_defaults(&cfg);
    CHECK(cp_config_load(&cfg, path) == 0);
    CHECK(strcmp(cfg.battery, "auto") == 0);
    CHECK(strcmp(cfg.ac_adapter, "AC") == 0);
    CHECK(cfg.normal_thresholds.start == 70);
    CHECK(cfg.normal_thresholds.stop == 79);
    CHECK(cfg.recency_half_life_days == 14);
    CHECK(cfg.ready_match_window_minutes == 240);
    CHECK(cfg.ready_max_shift_minutes == 45);
    CHECK(cfg.daemon_tick_minutes == 10);
    CHECK(cfg.backend == CP_BACKEND_SYSFS);
}

static void test_power_fake_sysfs(void)
{
    char root[128];
    char path[256];
    char renamed[256];
    char detected[32];
    struct cp_config cfg;
    struct cp_power_sample sample = {0};
    struct cp_thresholds thresholds;

    test_create_fake_sysfs(root, sizeof(root));
    setenv("CHARGEPLAN_SYSFS_ROOT", root, 1);

    cp_config_defaults(&cfg);
    strcpy(cfg.battery, "auto");
    strcpy(cfg.ac_adapter, "auto");
    cfg.backend = CP_BACKEND_SYSFS;

    CHECK(cp_power_read_sample(&cfg, &sample) == 0);
    CHECK(sample.ac_online);
    CHECK(sample.capacity == 55);
    CHECK(sample.status == CP_BATTERY_CHARGING);
    CHECK(sample.power_now_uw == 45000000);
    CHECK(sample.energy_now_uwh == 30000000);
    CHECK(sample.energy_full_uwh == 60000000);
    CHECK(sample.current_now_ua == 3000000);
    CHECK(sample.charge_now_uah == 25000000);
    CHECK(sample.charge_full_uah == 50000000);
    CHECK(cp_power_get_thresholds(&cfg, &thresholds) == 0);
    CHECK(thresholds.start == 75);
    CHECK(thresholds.stop == 80);

    thresholds.start = 95;
    thresholds.stop = 100;
    CHECK(cp_power_set_thresholds(&cfg, thresholds) == 0);
    thresholds.start = 0;
    thresholds.stop = 0;
    CHECK(cp_power_get_thresholds(&cfg, &thresholds) == 0);
    CHECK(thresholds.start == 95);
    CHECK(thresholds.stop == 100);

    thresholds.start = 75;
    thresholds.stop = 80;
    CHECK(cp_power_set_thresholds(&cfg, thresholds) == 0);
    thresholds.start = 0;
    thresholds.stop = 0;
    CHECK(cp_power_get_thresholds(&cfg, &thresholds) == 0);
    CHECK(thresholds.start == 75);
    CHECK(thresholds.stop == 80);

    snprintf(path, sizeof(path), "%s/BAT0/charge_control_start_threshold", root);
    CHECK(chmod(path, 0400) == 0);
    snprintf(path, sizeof(path), "%s/BAT0/charge_control_end_threshold", root);
    CHECK(chmod(path, 0400) == 0);
    CHECK(cp_power_set_thresholds(&cfg, thresholds) == 0);

    snprintf(path, sizeof(path), "%s/AC", root);
    snprintf(renamed, sizeof(renamed), "%s/USB-C", root);
    CHECK(rename(path, renamed) == 0);
    snprintf(path, sizeof(path), "%s/USB-C/type", root);
    test_write_text(path, "USB_PD\n");
    CHECK(cp_power_detect_ac_adapter(detected, sizeof(detected)) == 0);
    CHECK(strcmp(detected, "USB-C") == 0);
}

void test_config_power_run(void)
{
    test_config_defaults_and_validation();
    test_config_file_parse();
    test_power_fake_sysfs();
}
