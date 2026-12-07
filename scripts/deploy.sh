#!/usr/bin/env bash
# Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
#
# This software is dual-licensed under GPLv3 and a commercial
# license. See the file LICENSE.md distributed with this software for
# full license information.
#
# Date: Nov 25th, 2026
# Author: Zuo, Ruoyu
#

#
# Build, install and manage the gcm4dexrobot systemd service.
#
#   ./scripts/deploy.sh install     build + install GCM files and unit, enable & start
#   ./scripts/deploy.sh build       build only
#   ./scripts/deploy.sh start       start the service
#   ./scripts/deploy.sh stop        stop the service
#   ./scripts/deploy.sh restart     restart the service
#   ./scripts/deploy.sh status      show service status
#   ./scripts/deploy.sh logs        follow the journal
#   ./scripts/deploy.sh uninstall   stop, disable and remove GCM files and unit
#
# Environment overrides:
#   BUILD_DIR        build directory            (default: <repo>/build)
#   BUILD_TYPE       CMake build type           (default: Release)
#   INSTALL_PREFIX   CMAKE_INSTALL_PREFIX       (default: /usr/local)
#   GRCM_PREFIX      GRCM_INSTALL_PREFIX        (default: /usr)
#   UNIT_DIR         systemd unit directory     (default: /etc/systemd/system)

set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-${REPO_ROOT}/build}"
BUILD_TYPE="${BUILD_TYPE:-Release}"
INSTALL_PREFIX="${INSTALL_PREFIX:-/usr/local}"
GRCM_PREFIX="${GRCM_PREFIX:-/usr}"
UNIT_DIR="${UNIT_DIR:-/etc/systemd/system}"
SERVICE_NAME="gcm4dexrobot.service"

usage() {
    cat <<'EOF'
Usage: ./scripts/deploy.sh <command>

  install     build + install GCM files and unit, enable & start
  build       build only
  start       start the service
  stop        stop the service
  restart     restart the service
  status      show service status
  logs        follow the journal
  uninstall   stop, disable and remove GCM files and unit

Environment overrides:
  BUILD_DIR        build directory            (default: <repo>/build)
  BUILD_TYPE       CMake build type           (default: Release)
  INSTALL_PREFIX   CMAKE_INSTALL_PREFIX       (default: /usr/local)
  GRCM_PREFIX      GRCM_INSTALL_PREFIX        (default: /usr)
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
        -DGRCM_INSTALL_PREFIX="$GRCM_PREFIX" \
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
    rm -f "${GRCM_PREFIX}/bin/gcm4dexrobot" \
          "${GRCM_PREFIX}/bin/GRCMShmInfo"
    rm -f "${GRCM_PREFIX}/lib/dexrobot/libgrcm_ipc_client.so"*
    rm -f "${GRCM_PREFIX}/lib/pkgconfig/grcm_ipc_client.pc"
    rm -f "${GRCM_PREFIX}/lib/cmake/grcm_ipc_client/"*.cmake
    rm -rf "${GRCM_PREFIX}/include/dexrobot" \
           "${GRCM_PREFIX}/share/doc/dexrobot" \
           "${GRCM_PREFIX}/share/dexrobot"
    echo "Removed ${SERVICE_NAME} and GRCM files under ${GRCM_PREFIX}"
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
