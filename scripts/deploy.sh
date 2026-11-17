#!/usr/bin/env bash
#
# Build, install and manage the gcm4dexrobot systemd service.
#
#   ./scripts/deploy.sh install     build + install binary and unit, enable & start
#   ./scripts/deploy.sh build       build only
#   ./scripts/deploy.sh start       start the service
#   ./scripts/deploy.sh stop        stop the service
#   ./scripts/deploy.sh restart     restart the service
#   ./scripts/deploy.sh status      show service status
#   ./scripts/deploy.sh logs        follow the journal
#   ./scripts/deploy.sh uninstall   stop, disable and remove binary and unit
#
# Environment overrides:
#   BUILD_DIR        build directory            (default: <repo>/build)
#   BUILD_TYPE       CMake build type           (default: Release)
#   INSTALL_PREFIX   CMAKE_INSTALL_PREFIX       (default: /usr/local)
#   UNIT_DIR         systemd unit directory     (default: /etc/systemd/system)

set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-${REPO_ROOT}/build}"
BUILD_TYPE="${BUILD_TYPE:-Release}"
INSTALL_PREFIX="${INSTALL_PREFIX:-/usr/local}"
UNIT_DIR="${UNIT_DIR:-/etc/systemd/system}"
SERVICE_NAME="gcm4dexrobot.service"

usage() {
    cat <<'EOF'
Usage: ./scripts/deploy.sh <command>

  install     build + install binary and unit, enable & start
  build       build only
  start       start the service
  stop        stop the service
  restart     restart the service
  status      show service status
  logs        follow the journal
  uninstall   stop, disable and remove binary and unit

Environment overrides:
  BUILD_DIR        build directory            (default: <repo>/build)
  BUILD_TYPE       CMake build type           (default: Release)
  INSTALL_PREFIX   CMAKE_INSTALL_PREFIX       (default: /usr/local)
  UNIT_DIR         systemd unit directory     (default: /etc/systemd/system)
EOF
    exit "${1:-0}"
}

require_root() {
    if [[ "$(id -u)" -ne 0 ]]; then
        echo "error: '$1' requires root. Re-run with sudo." >&2
        exit 1
    fi
}

do_build() {
    cmake -S "$REPO_ROOT" -B "$BUILD_DIR" \
        -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
        -DCMAKE_INSTALL_PREFIX="$INSTALL_PREFIX" \
        -DGCM4DEXROBOT_SYSTEMD_UNIT_DIR="$UNIT_DIR"
    cmake --build "$BUILD_DIR" --parallel
}

do_install() {
    require_root install
    do_build
    cmake --install "$BUILD_DIR"
    systemctl daemon-reload
    systemctl enable "$SERVICE_NAME"
    systemctl restart "$SERVICE_NAME"
    systemctl --no-pager status "$SERVICE_NAME"
}

do_uninstall() {
    require_root uninstall
    systemctl disable --now "$SERVICE_NAME" || true
    rm -f "${UNIT_DIR}/${SERVICE_NAME}"
    systemctl daemon-reload
    systemctl reset-failed "$SERVICE_NAME" 2>/dev/null || true
    rm -f "${INSTALL_PREFIX}/dexrobot/bin/gcm4dexrobot"
    echo "Removed ${SERVICE_NAME} and ${INSTALL_PREFIX}/dexrobot/bin/gcm4dexrobot"
}

case "${1:-}" in
    install)   do_install ;;
    build)     do_build ;;
    start)     require_root start;   systemctl start "$SERVICE_NAME" ;;
    stop)      require_root stop;    systemctl stop "$SERVICE_NAME" ;;
    restart)   require_root restart; systemctl restart "$SERVICE_NAME" ;;
    status)    systemctl --no-pager status "$SERVICE_NAME" ;;
    logs)      journalctl -u "$SERVICE_NAME" -f ;;
    uninstall) do_uninstall ;;
    -h|--help|help) usage 0 ;;
    "")        usage 1 ;;
    *)         echo "unknown command: $1" >&2; usage 1 ;;
esac
