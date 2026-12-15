#!/usr/bin/env bash
# Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
#
# This software is dual-licensed under GPLv3 and a commercial license.
# See LICENSE.md for full license information.
# Date: Dec 2nd, 2026. Author: Zuo, Ruoyu
set -euo pipefail

format="${1:-}"
if [[ "$format" != deb && "$format" != rpm ]]; then
    echo 'Usage: bash scripts/package-linux.sh deb|rpm [CMake options...]' >&2
    exit 2
fi
shift
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
version="${VERSION:-1.0.0}"
[[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || { echo 'Invalid VERSION' >&2; exit 2; }
build="${BUILD_DIR:-$root/build/linux-release}"
output="${OUTPUT_DIR:-$root/build/packages}"
mkdir -p "$build" "$output"
build="$(cd "$build" && pwd)"
output="$(cd "$output" && pwd)"
command -v cmake >/dev/null
command -v cpack >/dev/null
if [[ "$format" == deb ]]; then
    command -v dpkg-shlibdeps >/dev/null
    generator=DEB
else
    command -v rpmbuild >/dev/null
    generator=RPM
fi
cmake -S "$root" -B "$build" -DCMAKE_BUILD_TYPE=Release -DGRCM_INSTALL_PREFIX=/usr "$@"
cmake --build "$build" --parallel
ctest --test-dir "$build" --output-on-failure
mkdir -p "$output"
stage="$(mktemp -d "$build/package-stage.XXXXXX")"
trap 'rm -rf -- "$stage"' EXIT
mkdir -p "$stage/usr/bin" "$stage/usr/lib/dexrobot" "$stage/etc/dexrobot" \
    "$stage/usr/share/doc/dexrobot" "$stage/usr/share/dexrobot/proto" \
    "$stage/usr/include/dexrobot" "$stage/usr/lib/pkgconfig" \
    "$stage/lib/systemd/system" "$stage/etc/ld.so.conf.d"
bin="$build/bin"
[[ -f "$bin/GCM4DexRobot" ]] || bin="$build/bin/Release"
install -m755 "$bin/GCM4DexRobot" "$stage/usr/bin/gcm4dexrobot"
install -m755 "$bin/GRCMShmClient" "$bin/GRCMShmInfo" "$stage/usr/bin/"
for pair in 'GCM4DRConfigGui:gcm4dr-config-gui' 'GCMCliConsoleGUI:gcm-cli-console-gui' 'GCMSchemaJsonEditor:gcm-schema-json-editor'; do
    source="${pair%%:*}"; destination="${pair#*:}"
    if [[ -f "$bin/$source" ]]; then
        install -m755 "$bin/$source" "$stage/usr/bin/$destination"
        install -Dm644 "$root/packaging/$destination.desktop" "$stage/usr/share/applications/$destination.desktop"
    fi
done
install -Dm644 "$root/packaging/dexrobot-512.png" "$stage/usr/share/icons/hicolor/512x512/apps/dexrobot.png"
library="$(find "$build" -name 'libgrcm_ipc_client.so.1.0.0' -type f -print -quit)"
[[ -n "$library" ]] || { echo 'Client shared library missing' >&2; exit 1; }
cp -a "$(dirname "$library")"/libgrcm_ipc_client.so* "$stage/usr/lib/dexrobot/"
install -m644 "$root/include/grcm_ipc.h" "$stage/usr/include/dexrobot/"
install -m644 "$build/grcm_ipc_client.pc" "$stage/usr/lib/pkgconfig/"
install -d "$stage/usr/lib/cmake/grcm_ipc_client"
install -m644 "$build/grcm_ipc_clientConfig.cmake" \
    "$build/grcm_ipc_clientConfigVersion.cmake" \
    "$build"/CMakeFiles/Export/*/grcm_ipc_clientTargets*.cmake \
    "$stage/usr/lib/cmake/grcm_ipc_client/"
install -m644 "$root/proto/gcm_ipc.proto" "$stage/usr/share/dexrobot/proto/"
for name in gcm4dr.ini devices.ini; do
    install -m644 "$root/config/$name" "$stage/etc/dexrobot/$name"
    install -m644 "$root/config/$name" "$stage/etc/dexrobot/$name.example"
done
install -m644 "$build/gcm4dexrobot.service" "$stage/lib/systemd/system/"
printf '/usr/lib/dexrobot\n' > "$stage/etc/ld.so.conf.d/dexrobot.conf"
while IFS= read -r -d '' doc; do
    [[ -f "$root/$doc" ]] || continue
    install -Dm644 "$root/$doc" "$stage/usr/share/doc/dexrobot/${doc#docs/}"
done < <(git -C "$root" ls-files -z docs)
install -m644 "$root/LICENSE.md" "$stage/usr/share/doc/dexrobot/"
install -d "$stage/usr/share/doc/dexrobot/LICENSES"
install -m644 "$root/LICENSES/GPL-3.0.txt" "$root/LICENSES/Apache-2.0.txt" \
    "$stage/usr/share/doc/dexrobot/LICENSES/"
install -m644 "$root/contrib/soem/LICENSE.md" "$stage/usr/share/doc/dexrobot/SOEM-LICENSE.md"
cd "$output"
GCM_STAGE="$stage" cpack --config "$root/packaging/linux/CPackConfig.cmake" -G "$generator" \
    -D "GCM_STAGE=$stage" -D "CPACK_PACKAGE_VERSION=$version" \
    -D "CPACK_PACKAGE_DIRECTORY=$output"
find . -maxdepth 1 -type f -name "gcm4dexrobot-$version-*.$format" -exec sha256sum {} \; > "SHA256SUMS-$format.txt"
