# General EtherCAT Master for DexRobot products

General standalone EtherCAT master for DexRobot.

## Build

Requires CMake ≥ 3.28, a C++20 compiler, and Protobuf development files.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
```

The executable is written to `build/bin/Release/gecm4dexrobot` (multi-config
generators) or `build/bin/gecm4dexrobot`.

## Run

```bash
sudo ./build/bin/Release/gecm4dexrobot -i eth0
```

Starts an EtherCAT master on `eth0` and scans the bus. If no slave answers, it
keeps polling every 2 seconds (logging once a minute) until one appears; once
slaves are detected it configures the bus and prints the detected slaves. Root
is required because EtherCAT uses raw sockets.

| Option | Description |
| --- | --- |
| `-i`, `--interface <name>` | Network interface to use, e.g. `eth0`. If omitted, the first usable interface is selected automatically |
| `-t`, `--test` | Check whether the interface can run an EtherCAT master, then exit |
| `-h`, `--help` | Show usage |

The `--test` check is local and sends no frames: it verifies that the interface
exists, the link is up, it is neither loopback nor wireless, and a raw packet
socket can be bound to it (root or `CAP_NET_RAW`). The same check runs before a
normal scan, so an unusable interface is reported before any traffic is sent.
Without `-i`, the executable applies that check to every interface and starts on
the first one that passes.

```bash
sudo ./build/bin/Release/gecm4dexrobot -t -i enx00e04c5934c8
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
sudo cmake --install build                 # installs bin + gecm4dexrobot.service
sudo systemctl daemon-reload
sudo systemctl enable --now gecm4dexrobot.service
sudo systemctl status gecm4dexrobot.service
```

The unit is generated from `packaging/gecm4dexrobot.service.in`, with
`ExecStart` pointing at the configured install prefix and the interface passed
through `GECM4DEXROBOT_ARGS` (empty by default, so the first usable interface
is auto-selected). Pin one per host with:

```bash
sudo systemctl edit gecm4dexrobot.service
# [Service]
# Environment="GECM4DEXROBOT_ARGS=-i enp3s0"
```

It runs as root because EtherCAT uses raw sockets; to run unprivileged instead,
edit the installed unit to add `AmbientCapabilities=CAP_NET_RAW CAP_NET_ADMIN`
and a dedicated `User=`.

Logs: `journalctl -u gecm4dexrobot.service -f`.
