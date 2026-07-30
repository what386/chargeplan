# chargeplan

`chargeplan` is a Linux battery charge planner. It learns when a laptop is usually unplugged and adjusts charge thresholds so the battery normally stays at a health-friendly cap, but can charge higher before a likely unplug window.

The default behavior is conservative:

- normal mode: `75/80`
- full-prep mode: `95/100`
- minimum unplug samples before a same-weekday prediction: `3`
- prediction history window: `60` days
- prediction recency half-life: `21` days
- charge-rate safety margin: `20` minutes
- daemon heartbeat: `5` minutes

## Requirements

- Linux with `/sys/class/power_supply`
- SQLite development files
- libudev development files
- A threshold backend:
  - sysfs threshold files, preferred
  - or TLP for `tlp setcharge START STOP BATTERY`

## Build

```sh
make build
```

The default target also builds the program:

```sh
make
```

Run tests:

```sh
make test
```

## Install

```sh
make
sudo make install
```

This installs:

- `/usr/bin/chargeplan`
- systemd unit files in systemd's system-unit directory, usually `/usr/lib/systemd/system`
- `/etc/chargeplan/`
- `/var/lib/chargeplan/`

To remove installed program files:

```sh
sudo make uninstall
```

`uninstall` intentionally does not remove config files or the SQLite history database.

The scripts in `scripts/` wrap those Make targets and handle systemd setup:

```sh
scripts/install.sh
scripts/uninstall.sh
```

`scripts/install.sh` enables and starts `chargeplan.service` by default. Pass `--no-enable` to only install files.

## Commands

```sh
chargeplan status
chargeplan predict
chargeplan ready list
chargeplan report
chargeplan tick
chargeplan daemon
chargeplan full
chargeplan normal
chargeplan config
chargeplan help
```

- `status` reads current AC, capacity, battery status, thresholds, and backend.
- `predict` is read-only. It reads current power state and existing history, then reports the prediction.
- `ready` adds, lists, removes, or clears user-entered targets that bias future predictions.
- `report` is read-only. It prints a terminal report with unplug history, charge-rate observations, and current prediction.
- `tick` records one sample, updates unplug history, predicts, and applies thresholds unless `--dry-run` is set.
- `daemon` runs the service loop using udev events, scheduled prediction wakeups, and a periodic heartbeat.
- `full` applies full-charge thresholds immediately.
- `normal` restores normal thresholds immediately.
- `config` prints the resolved configuration.

Examples:

```sh
chargeplan ready add --at 4PM --on friday
chargeplan ready add --at 8:30AM --on weekdays
chargeplan ready add --at 2PM --on weekends
chargeplan ready add --cron '30 16 * * 1,3,5'
chargeplan ready list
chargeplan ready remove 3
chargeplan ready clear
```

Global options:

```sh
chargeplan [--config PATH] [--dry-run] COMMAND
```

## Configuration

Default config path:

```text
/etc/chargeplan/config
```

Example:

```ini
battery=auto
ac_adapter=auto

normal_start=75
normal_stop=80

full_start=95
full_stop=100

prep_window_minutes=120
min_unplug_samples=3
max_unplug_stdev_minutes=60
history_days=60
charge_rate_safety_minutes=20
recency_half_life_days=21
ready_match_window_minutes=180
ready_max_shift_minutes=90

daemon_tick_minutes=5
event_debounce_ms=750

backend=auto
```

Useful backend values:

- `auto`: use sysfs threshold files when available, otherwise TLP.
- `sysfs`: require sysfs threshold files.
- `tlp`: run `tlp setcharge`.

## Data

Default database path:

```text
/var/lib/chargeplan/chargeplan.db
```

The database stores raw power samples, optional charging context, observed charge rates, and derived unplug events. Unplug events are derived when AC changes from online to offline, and include local weekday and minute-of-day so the predictor can learn human schedule patterns.

Battery-ready inputs are stored separately so the predictor can learn a user-declared schedule and gradually tune it using real unplug events. Each observed unplug is assigned to its nearest declared occurrence within `ready_match_window_minutes`, so multiple targets on the same weekday learn independently. Reliable observations may move a target earlier or later by at most `ready_max_shift_minutes`. With too little or inconsistent evidence, the declared time remains unchanged.

When ready targets exist, they remain authoritative: unmatched history does not create extra full-charge windows. Weekly `--at`/`--on` inputs expand into one row per weekday/time combination, while each `--cron` value is stored verbatim and evaluated when predicting. Use `ready list`, `ready remove`, and `ready clear` to manage saved targets. The legacy `ready --at/--on/--cron` spelling remains an alias for `ready add`.

Raw power samples older than `history_days` are pruned after successful ticks. Compact unplug events and ready targets are retained, so increasing the history window later can reuse derived unplug history.

When the kernel exposes the fields, samples include:

- `power_now_uw`
- `energy_now_uwh`
- `energy_full_uwh`
- `current_now_ua`
- `charge_now_uah`
- `charge_full_uah`
- `charge_rate_percent_per_hour`

Ready targets are stored in a separate table with the original weekday/minute rows and raw cron expressions.

Charge rate is derived from consecutive charging samples, so it reflects the real observed battery gain over time. This matters because the same laptop can charge differently on a dock, a high-wattage USB-C adapter, a weak travel charger, or under heavy load.

## Prediction States

`predict` and `tick` print both a charge mode and a readiness state:

```text
Prediction: normal
State: insufficient-data
Confidence: 0
Reason: not enough unplug samples yet
Next wakeup: none
```

States:

- `ready`: enough history exists to make a prediction.
- `insufficient-data`: chargeplan is still learning.
- `unreliable`: history exists but is too inconsistent.
- `not-applicable`: prediction is not useful in the current power state.

Chargeplan can learn up to three distinct unplug windows per weekday, such as midday and evening routines, rather than collapsing the whole day into one median. It uses robust circular clusters so midnight-adjacent observations stay together and isolated events do not create windows.

Observations are weighted with `recency_half_life_days`, while `history_days` remains the hard query and retention window. When a particular weekday has no qualified cluster, chargeplan falls back to cross-weekday clusters even if other weekdays are already trained. These fallback predictions have lower confidence and include `warming up` in the reason.

If recent charge-rate observations exist, chargeplan adjusts the prep window dynamically:

- slow observed charging starts full-charge mode earlier
- fast observed charging starts full-charge mode later
- `charge_rate_safety_minutes` is added to the estimate so the schedule is not cut too close

Live rates are derived only from compatible units: power with energy capacity, or current with charge capacity. When both live telemetry and recent observed rates are available, chargeplan uses the slower credible estimate so a charger or workload change does not make the battery late. Without usable charge-rate data, it falls back to `prep_window_minutes`.

Time-of-day statistics are circular, so observations around midnight remain one cluster. Chargeplan evaluates learned weekday windows across day boundaries and keeps full-charge mode active for a 30-minute grace period after a predicted or declared target.

## Report

```sh
chargeplan report
```

The report is static terminal output, not an interactive TUI. It includes:

- unplug events grouped by weekday and hour
- recent charge-rate summary
- stored ready targets
- current read-only prediction
- prediction source, target adaptation evidence, and charge-rate source

It does not record a sample or modify thresholds.

The database uses SQLite rollback journaling so `predict`, `report`, and `ready list` remain usable by unprivileged readers when the system-owned state directory is not writable.

## systemd

After installing, enable the system service:

```sh
sudo systemctl daemon-reload
sudo systemctl enable --now chargeplan.service
sudo systemctl status chargeplan.service
```

The daemon ticks once at startup, on power-supply events, at prediction wakeups, and at least every `daemon_tick_minutes`.

## Safety Notes

- Use `chargeplan predict` for read-only inspection.
- Use `--dry-run` with `tick`, `full`, or `normal` to avoid threshold writes.
- `uninstall` removes installed program files only; it preserves config and learned history.
