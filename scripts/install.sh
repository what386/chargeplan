#!/usr/bin/env bash
set -euo pipefail

prefix=/usr
enable_service=true

usage() {
    cat <<'USAGE'
Usage: scripts/install.sh [options]

Options:
  --prefix PATH       Install prefix passed to make (default: /usr)
  --no-enable        Install files but do not enable/start the system service
  -h, --help         Show this help
USAGE
}

run_make_install() {
    if (( EUID == 0 )); then
        make install PREFIX="$prefix"
    else
        sudo make install PREFIX="$prefix"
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
                echo "install.sh: --prefix requires a path" >&2
                exit 2
            fi
            prefix="$2"
            shift 2
            ;;
        --no-enable)
            enable_service=false
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "install.sh: unknown option: $1" >&2
            usage >&2
            exit 2
            ;;
    esac
done

make
run_make_install

if have_systemd; then
    run_systemctl daemon-reload || true
    run_systemctl disable --now chargeplan-fallback.timer 2>/dev/null || true
    if "$enable_service"; then
        run_systemctl enable --now chargeplan.service
    fi
fi

echo "chargeplan installed"
