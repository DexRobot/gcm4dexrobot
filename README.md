# General EtherCAT Master for DexRobot products

General standalone EtherCAT master for DexRobot.

## Architecture

See [`docs/system-architecture.md`](docs/system-architecture.md) for the complete
system, thread, IPC, registry, configuration and module architecture, with
rendered diagrams. [`docs/development-tutorials.md`](docs/development-tutorials.md)
contains the step-by-step development tutorials.

## Build

Requires CMake ≥ 3.28, a C++20 compiler, and Protobuf development files.
Qt6 or Qt5 Widgets development files are optional; when present, the two GUI
tools are built automatically.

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

Starts a resident EtherCAT master on `eth0`. `start()` returns after launching
a supervisor thread, which continuously scans the bus, validates product-wise
device groups (for example `DexHand021Pro`, each composed of EC slaves),
configures the bus when a complete device appears, and tears everything down if
the chain is lost. Devices may therefore be connected or disconnected while the
service is running. Topology changes are handled by a live update that reuses
the segments of unchanged device groups and only creates/removes the
difference; a full rescan is reserved for bus health loss or a failed live
update. Root is required because EtherCAT uses raw sockets.

Each active product-wise device group (an enabled `[device-<name>]` section
with matching EC slaves) gets its own shared-memory segment. A registry segment lists the active
groups; clients enumerate it with `grcm_client_list_groups()` and attach with
`grcm_client_open_group()`. `grcm_client_open()` keeps the legacy behaviour of
attaching to the first/primary group.

FoE firmware writes are supported while the bus is in OPERATIONAL. The client
maps the image itself (a memfd or a `/dev/shm` object) and passes the source to
the server; image bytes never enter the shared-memory segment. The server
streams it to one EC slave through the cyclic mailbox, so PDO keeps running.
Use `grcm_client_foe_supported()` to check the service, and
`grcm_client_foe_write()` for the simple memfd path. The transfer has no abort
and is limited to one per device group at a time.

The reference tool can show and select groups:

```bash
GRCMShmClient --list
GRCMShmClient --group DexHand021Pro --slave 3
```

## GUI tools

If Qt Widgets is available (Qt6 preferred, Qt5 fallback), the build also
produces two tools. Disable them with `-DGCM4DR_BUILD_GUI_TOOLS=OFF`.

- **`GCM4DRConfigGui`** (`gcm4dr-config-gui`) — form editor for
  `/etc/dexrobot/gcm4dr.ini` and `devices.ini`. It edits `[global]`, `[ipc]`,
  `[sdo]`, `[esi]`, and dynamic device groups/slave declarations. The
  gcm4dr.ini editor preserves comments; the devices.ini editor preserves the
  file preamble and rewrites the device sections.
  Saving `/etc/dexrobot/*` normally requires root; `Save As` can write a copy.

- **`GCMCliConsoleGUI`** (`gcm-cli-console-gui`) — IPC client console. Select
  an active product group and connect; it shows the descriptor, latest PDO
  input image, per-slave input/output slices, the runtime IO map, CoE/SDO
  information, and can export ESI XML generated from the IO map. It can send
  the full output image or one selected slave's slice, and perform SDO
  reads/writes. Hex fields accept spaces, newlines, commas, and `0x` prefixes.

Build outputs are under `build/bin/<config>/` next to the server executable.

Each group segment uses the configured `[ipc]` queue depths (default: ~53 MB
per group); lower `pdo_queue_depth` / `sdo_queue_depth` for deployments with
many groups. See `docs/supervisor-and-groups.md`.

| Option | Description |
| --- | --- |
| `-i`, `--interface <name>` | Network interface to use, e.g. `eth0`. If omitted, the first usable interface is selected automatically |
| `-t`, `--test` | Check whether the interface can run an EtherCAT master, then exit |
| `--ipc-config <file>` | IPC sizing INI (default `/etc/dexrobot/gcm4dr.ini`; required — startup fails if the file is missing) |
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
# Build, install to /usr, enable and start the service
sudo ./scripts/deploy.sh install

# Day-to-day management
sudo ./scripts/deploy.sh start
sudo ./scripts/deploy.sh stop
sudo ./scripts/deploy.sh restart
./scripts/deploy.sh status
./scripts/deploy.sh logs

# Remove service and installed GCM files
sudo ./scripts/deploy.sh uninstall
```

Overrides: `BUILD_DIR`, `BUILD_TYPE` (default `Release`), `GRCM_PREFIX`
(default `/usr`, the GCM application tree), `INSTALL_PREFIX` (default
`/usr/local`, used as `CMAKE_INSTALL_PREFIX` for vendored dependencies), and
`UNIT_DIR` (default `/etc/systemd/system`).

### Manual equivalent

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
sudo cmake --install build   # GCM -> /usr (GRCM_INSTALL_PREFIX); deps -> /usr/local
sudo systemctl daemon-reload
sudo systemctl enable --now gcm4dexrobot.service
sudo systemctl status gcm4dexrobot.service
```

### Installed layout

`make install` / `cmake --install` uses the standard FHS locations.
`GRCM_INSTALL_PREFIX` controls this tree and defaults to `/usr`; it is
independent of `CMAKE_INSTALL_PREFIX`, which still controls vendored
dependencies such as SOEM.

```
/usr/bin/gcm4dexrobot
/usr/bin/GRCMShmInfo
/usr/bin/gcm4dr-config-gui          # when built with Qt Widgets
/usr/bin/gcm-cli-console-gui        # when built with Qt Widgets
/usr/include/dexrobot/grcm_ipc.h
/usr/lib/dexrobot/libgrcm_ipc_client.so -> libgrcm_ipc_client.so.1
/usr/lib/pkgconfig/grcm_ipc_client.pc
/usr/share/doc/dexrobot/system-architecture.md
/usr/share/doc/dexrobot/images/*.png
/usr/share/doc/dexrobot/development-tutorials.md
/usr/share/doc/dexrobot/grcm-ipc-abi.md
/usr/share/doc/dexrobot/device-validation.md
/usr/share/doc/dexrobot/supervisor-and-groups.md
/usr/share/dexrobot/proto/gcm_ipc.proto
/usr/share/dexrobot/systemd/gcm4dexrobot.service
/etc/systemd/system/gcm4dexrobot.service
/etc/dexrobot/gcm4dr.ini
/etc/dexrobot/gcm4dr.ini.example
/etc/dexrobot/devices.ini
/etc/dexrobot/devices.ini.example
/etc/dexrobot/esi/README.md
/etc/dexrobot/esi/DexHand021Pro.xml
/etc/dexrobot/esi/DexHand021Pro_V1.1.xml
```

The client library lives in `/usr/lib/dexrobot`, which is not in the default
dynamic-loader search path. Either add that directory to
`/etc/ld.so.conf.d/` and run `ldconfig`, or link clients with an rpath.

The installed service passes `--ipc-config /etc/dexrobot/gcm4dr.ini`. Edit that
file to change IPC queue depths, logical payload limits and layout edition
identifiers; the values are published in the segment descriptor for clients.

The `[global]` section selects the device-validation policy:

- `strict_slave_mode`: require the configured vendor ID + ProductCode to
  agree with the actual slave. Defaults to **`1`** (also when `gcm4dr.ini` is
  missing), so an unreadable `devices.ini` or missing declaration prevents
  startup. Set `0` explicitly to allow name-based/unvalidated identity.
- `device_config`: expected slave inventory (default
  `/etc/dexrobot/devices.ini`). It is the declaration source for every slave
  (vendor/product/revision and expected count).

The inventory holds one `[device-<product>]` section per device type with
`enable`, `strict_complete` and contiguous
`slaveN = vendor|product|revision|count|name` entries:

- `strict_complete = true`: the group is published only when all its declared
  slaves are present; while incomplete it is skipped and the supervisor waits.
- `strict_complete = false` (default): a partial group may start
  (`ScanResult::Incomplete`).
- Per-product policy: a ready group starts even when another strict group is
  still missing; the waiting group is added later by the live topology update.
- Disabled groups are not required, but their declarations remain available
  so those slaves are still identified.

ESI XML loading is currently disabled. The bundled files under
`/etc/dexrobot/esi` are retained for a future revision; the `[esi]` section is
reserved and ignored. The descriptor's `declared_source` is therefore
`manifest` for every slave today.

Reinstalling refreshes the `.example` files but preserves existing
`gcm4dr.ini` and `devices.ini`; deleting an active file recreates it from its
example.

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
