#!/usr/bin/env bash
set -euo pipefail

prefix=/usr
keep_service_state=false

usage() {
    cat <<'USAGE'
Usage: scripts/uninstall.sh [options]

Options:
  --prefix PATH          Install prefix passed to make (default: /usr)
  --keep-service-state   Do not disable/stop systemd units
  -h, --help            Show this help
USAGE
}

run_make_uninstall() {
    if (( EUID == 0 )); then
        make uninstall PREFIX="$prefix"
    else
        sudo make uninstall PREFIX="$prefix"
    fi
}

have_systemd() {
    command -v systemctl >/dev/null 2>&1
}

run_systemctl() {
    if (( EUID == 0 )); then
        systemctl "$@"
    else
        sudo systemctl "$@"
    fi
}

while (($# > 0)); do
    case "$1" in
        --prefix)
            if (($# < 2)); then
                echo "uninstall.sh: --prefix requires a path" >&2
                exit 2
            fi
            prefix="$2"
            shift 2
            ;;
        --keep-service-state)
            keep_service_state=true
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "uninstall.sh: unknown option: $1" >&2
            usage >&2
            exit 2
            ;;
    esac
done

if have_systemd && ! "$keep_service_state"; then
    run_systemctl disable --now chargeplan-fallback.timer 2>/dev/null || true
    run_systemctl disable --now chargeplan.service 2>/dev/null || true
fi

run_make_uninstall

if have_systemd; then
    run_systemctl daemon-reload || true
fi

echo "chargeplan uninstalled"
