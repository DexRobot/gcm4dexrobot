# General EtherCAT Master for DexRobot products

General standalone EtherCAT master for DexRobot.

## Build

Requires CMake ≥ 3.28, a C++20 compiler, and Protobuf development files.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
```

The executable is written to `build/bin/Release/GCM4DexRobot` (multi-config
generators) or `build/bin/GCM4DexRobot`.

## Run

```bash
sudo ./build/bin/Release/GCM4DexRobot -i eth0
```

Starts an EtherCAT master on `eth0` and scans the bus. If no slave answers, it
keeps polling every 2 seconds (logging once a minute) until one appears; once
slaves are detected it configures the bus and prints the detected slaves. Root
is required because EtherCAT uses raw sockets.

| Option | Description |
| --- | --- |
| `-i`, `--interface <name>` | Network interface to use, e.g. `eth0`. If omitted, the first usable interface is selected automatically |
| `-t`, `--test` | Check whether the interface can run an EtherCAT master, then exit |
| `--ipc-config <file>` | IPC sizing INI (default `/etc/dexrobot/gcm4dr.ini`; a missing default file uses built-in defaults) |
| `-h`, `--help` | Show usage |

The `--test` check is local and sends no frames: it verifies that the interface
exists, the link is up, it is neither loopback nor wireless, and a raw packet
socket can be bound to it (root or `CAP_NET_RAW`). The same check runs before a
normal scan, so an unusable interface is reported before any traffic is sent.
Without `-i`, the executable applies that check to every interface and starts on
the first one that passes.

```bash
sudo ./build/bin/Release/GCM4DexRobot -t -i enx00e04c5934c8
```

## Deploy as a systemd service (Linux)

`scripts/deploy.sh` wraps the build, install and `systemctl` steps:

```bash
# Build, install to /usr/local, enable and start the service
sudo ./scripts/deploy.sh install

# Day-to-day management
sudo ./scripts/deploy.sh start
sudo ./scripts/deploy.sh stop
sudo ./scripts/deploy.sh restart
./scripts/deploy.sh status
./scripts/deploy.sh logs

# Remove service and binary
sudo ./scripts/deploy.sh uninstall
```

Overrides: `BUILD_DIR`, `BUILD_TYPE` (default `Release`), `INSTALL_PREFIX`
(default `/usr/local`), `UNIT_DIR` (default `/etc/systemd/system`).

### Manual equivalent

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr/local
cmake --build build --parallel
sudo cmake --install build                 # installs /usr/local/dexrobot + unit
sudo systemctl daemon-reload
sudo systemctl enable --now gcm4dexrobot.service
sudo systemctl status gcm4dexrobot.service
```

### Installed layout

`make install` / `cmake --install` places the public interfaces and the
service under `/usr/local/dexrobot`:

```
/usr/local/dexrobot/
  bin/gcm4dexrobot
  bin/GRCMShmInfo
  doc/grcm-ipc-abi.md
  include/grcm_ipc.h
  lib/libgrcm_ipc_client.so -> libgrcm_ipc_client.so.1
  lib/pkgconfig/grcm_ipc_client.pc
  proto/gcm_ipc.proto
  systemd/gcm4dexrobot.service
/etc/systemd/system/gcm4dexrobot.service
/etc/dexrobot/gcm4dr.ini
/etc/dexrobot/gcm4dr.ini.example
/etc/dexrobot/esi/README.md
/etc/dexrobot/esi/DexHand021Pro.xml
/etc/dexrobot/esi/DexHand021Pro_V1.1.xml
```

The installed service passes `--ipc-config /etc/dexrobot/gcm4dr.ini`. Edit that
file to change IPC queue depths, logical payload limits and layout edition
identifiers; the values are published in the segment descriptor for clients.
The `[esi]` section points at the vendor ESI XML files (default
`/etc/dexrobot/esi`): for DexRobot slaves (vendor ID 1) the EEPROM identity is
matched to a `<Device><Type>` entry, exactly first and otherwise by the declared
device type name, so ESI editions that disagree on vendor/product/revision stay
compatible. The actual EEPROM values and the declared ESI values are published
per slave in the descriptor.
Reinstalling refreshes `gcm4dr.ini.example` but preserves an existing
`gcm4dr.ini`; deleting the active file recreates it from the example.

The unit is generated from `packaging/gcm4dexrobot.service.in`, with
`ExecStart` pointing at the configured install prefix and the interface passed
through `GCM4DEXROBOT_ARGS` (empty by default, so the first usable interface
is auto-selected). Pin one per host with:

```bash
sudo systemctl edit gcm4dexrobot.service
# [Service]
# Environment="GCM4DEXROBOT_ARGS=-i enp3s0"
```

It runs as root because EtherCAT uses raw sockets; to run unprivileged instead,
edit the installed unit to add `AmbientCapabilities=CAP_NET_RAW CAP_NET_ADMIN`
and a dedicated `User=`.

Logs: `journalctl -u gcm4dexrobot.service -f`.
