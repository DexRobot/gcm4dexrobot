# General EtherCAT Master for DexRobot products

General standalone EtherCAT master for DexRobot.

See the [release workflow](docs/releasing-workflow.md) for Windows/Linux
deliverables and `.deb`/`.rpm` packaging, and [Windows installation](docs/README-Windows.md).

For Windows installation and service management, see
[Windows instructions](docs/README-Windows.md). The configuration editor's
System tab selects service interfaces and provides temporary identity/CoE
inspection on Windows and Linux. Device groups are isolated per interface.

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

- **`GCMCliConsoleGUI`** (`gcm-cli-console-gui`) — IPC client console with
  group discovery, PDO input/output tables, SDO transfers, CoE information,
  runtime IO maps, descriptor inspection, and generated ESI XML preview/export.
  PDO tables are side by side (initially 30% input / 70% output), with horizontal
  scrolling and resizable columns. Filter the slave list and use Ctrl/Shift for
  multiple selection; only the first slave is selected by default.

Click **Load Schema** at the start of a slave entry to load its JSON description.
The GUI validates identity, field types/offsets, sizes and active PDO mapping
before applying it. Input **Object/Meaning**, output **Object/Comment**, and SDO
schema descriptions come from JSON, not device-specific hardcoded labels.
Columns fit their contents when schemas load or mappings update.

Example schemas:

- [DexHand021 Pro V1.1](examples/tools/client/DexHand021Pro_V1.1.schema.json)
- [SEEPIN Servo Driver](examples/tools/client/Seepin-Servo-Driver.schema.json)
- [Schema convention and loading rules](docs/tools/client/device-schema-convention.md)

**Send full image** applies output values to selected, visible slaves. A zero
mask means that selection; a nonzero mask further restricts it. **Use latest
output** copies the master's output image into the editor. **Reset** zeros the
editor and does not send a stop or fault-reset command. Selected-slave slice
controls remain separate. Hex values accept spaces, newlines, commas and `0x`
prefixes. PDO enqueue success does not prove device acceptance or motion.

Buttons open separate live TxPDO/RxPDO mapping windows. **Read CoE info** reads
non-deprecated, readable SDO entries from the selected slave's loaded schema;
there is no fixed test-object list. Active PDO mapping discovery uses
`0x1C12`/`0x1C13` independently of schema loading. Cached device readbacks follow
slave selection; reading new values requires **Read CoE info**. The SDO page
shows the schema description for the selected slave/index/subindex alongside
manual read/write controls. The generated ESI preview is a detachable dock with
text/index search; it is not a vendor ESI or proof of actual object semantics.
The experimental PDF-layout test tab has been removed.

Build outputs are under `build/bin/<config>/` next to the server executable.

Each group segment uses the configured `[ipc]` queue depths (default: ~53 MB
per group); lower `pdo_queue_depth` / `sdo_queue_depth` for deployments with
many groups. See `docs/supervisor-and-groups.md`.

| Option | Description |
| --- | --- |
| `-i`, `--interface <name>` | Network interface to use, e.g. `eth0`. Overrides `[global] interfaces`; if omitted, the configured list is used |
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
through `GCM4DEXROBOT_ARGS` (empty by default, so `[global] interfaces`
is used). Pin one per host with:

```bash
sudo systemctl edit gcm4dexrobot.service
# [Service]
# Environment="GCM4DEXROBOT_ARGS=-i enp3s0"
```

It runs as root because EtherCAT uses raw sockets; to run unprivileged instead,
edit the installed unit to add `AmbientCapabilities=CAP_NET_RAW CAP_NET_ADMIN`
and a dedicated `User=`.

Logs: `journalctl -u gcm4dexrobot.service -f`.

## Client application examples

[Python and Java samples](examples/grcm_cli/README.md) parse the public
`SegmentDescriptor` protobuf and use `libgrcm_ipc_client` for synchronized
System V IPC access. They demonstrate PDO reads, SDO transfers and explicitly
requested writes. Protobuf describes the runtime segment; queue payloads are
native ABI structures, not protobuf messages. See the sample README for schema
generation, dependencies and commands. Java requires 64-bit Linux.

## Logging and registry diagnostics

An adapter inheritance chain shares one `Logger` instance; its registry reuses
that logger. TX/RX messages carry direction tags in the shared TX log, named
`./log/gcm4dr-tx-<timestamp>.log`. The retained RX logger filename prefix is
`gcm4dr-rx-`. Both legacy log-level setters configure the shared level.

Registry failures log `[GrcmRegistry]` details including syscall, key, segment
ID, requested size, PID/effective UID and errno, plus live-owner conflicts and
stale-registry reclamation. Ensure the process working directory's `log/` is
writable. When diagnosing missing processes or segments, inspect the host IPC
namespace: a sandbox/container can hide an otherwise running GCM instance.

## Configure interfaces and device inventory

In **System**, select a physical Ethernet adapter. Its exact `-i` identifier is
shown under **[EtherCAT Interface Identifier]**. With no other master running,
the editor starts a temporary PRE_OP inspector and displays SII identity and
active CoE PDO maps. No output PDO commands or application SDO writes are sent.
Vendor ESI XML loading remains disabled. Changing interfaces or exiting releases
the temporary instance. Inspection changes bus state: stop an active master first.

The **GCM system service[Running/Stopped]** group displays service details and
provides Start/Stop. If a service is already running, the inspection prompt's
**Stop** button requests its shutdown; **Cancel** leaves inspection controls
disabled. Stop separate console instances in their own console. Windows requests
administrator privileges; Linux service control requires system authorization,
and inspection requires raw-socket privileges.

**Add to GCM Service** adds the selected identifier to the service list. **Save**
writes the comma-separated list as the first `[global]` key and synchronizes the
INI tab. **Remove** immediately saves the shortened list and restores the item
if saving fails. Restart the service after changing interfaces:

```ini
[global]
interfaces = eth0, eth1
strict_slave_mode = 1
device_config = /etc/dexrobot/devices.ini
```

Windows uses `\Device\NPF_{GUID}` identifiers instead of Linux interface names.
An explicit `-i` overrides the list. A present but empty `interfaces` key prevents
startup; legacy configuration without the key retains automatic selection.

In the master INI tab, **Edit** beside `device_config` opens that inventory in
**devices.ini**. **Apply to GCM** on the inventory tab copies its absolute file
path back to `device_config`; save the master INI to persist it. Unsaved master
configuration changes trigger Save/Discard/Cancel when closing the editor.
The Windows tab is named **gcm4dr.windows.ini**. Default file discovery checks
installed configuration first, then configuration relative to the executable.

Clients enumerate `product@HASH` groups through the registry. The descriptor
includes `interface_name`; use the matching native client library on each OS.
See the development tutorials for interface-specific attachment.

## CMake client package

Installation provides `/usr/lib/cmake/grcm_ipc_client/` (under
`GRCM_INSTALL_PREFIX` when overridden). Consumers can use:

```cmake
find_package(grcm_ipc_client 1.0 CONFIG REQUIRED)
target_link_libraries(your_app PRIVATE grcm_ipc_client::grcm_ipc_client)
```

The imported target supplies the public header directory, library and Threads
dependency. For a nonstandard installation, set `CMAKE_PREFIX_PATH` to its
prefix or `grcm_ipc_client_DIR` to its package directory. Package paths follow
`GRCM_INSTALL_PREFIX`; moving the installed tree requires regeneration for the
new prefix. pkg-config remains supported.

## Device schema editor

`GCMSchemaJsonEditor` (`gcm-schema-json-editor` on Linux) creates and edits convention-v1
JSON files without connecting to hardware. Build with Qt Widgets:

```sh
cmake --build build --target GCMSchemaJsonEditor
```

Use New/Open, edit the PDO input/output or SDO tables, and add/remove/reorder
fields. Recalculate offsets/size after modifying PDO order or widths. The
Identity / complete JSON tab edits identity, sizes and optional metadata; click
Apply JSON to tables before saving. Extra field metadata is editable as a JSON
object and preserved across table edits. Validate checks required fields,
identity syntax, types/widths, duplicate addresses, contiguous offsets, sizes
and SDO access. Saving is atomic and requires valid JSON within 4 MiB.

The editor does not verify a live device or remap PDOs; Load Schema in the
console still checks actual identity and active mappings. See the
[schema convention](docs/tools/client/device-schema-convention.md).


## PDO output secure rules

Use **Secure Rules** from a slave's context menu in GCMCliConsoleGUI, or edit
rules offline in GCMSchemaJsonEditor. The editor builds AND/OR expression
trees and explains conflicting conditions. Rules are matched to the device's
vendor ID, product ID and revision in `devices.ini`, and checked against its
active RxPDO mapping.

**Save** writes a JSON file under `secure-rules/` beside the device inventory;
**Apply to Service** validates and activates it without restarting the service.
The service rejects an entire output command if any selected slave violates its
rules. The console reports the result, and client applications can use the
tracked PDO write API to query acceptance or rejection. See the
[secure-rules guide](docs/pdo-output-limits-expression-design.md) for the file
format, activation behavior and an example.

This feature changes the shared-memory data layout to version 7. Deploy the
rebuilt service, client library and GUIs together and restart the service once
to upgrade; later rule changes can be applied without restarting.
