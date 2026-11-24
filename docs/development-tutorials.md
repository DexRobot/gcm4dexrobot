# GCM4DexRobot Server Architecture

**Date:** 2026-11-23
**Scope:** End-to-end architecture of the GCM EtherCAT master: process/thread
model, module responsibilities, EtherCAT master, per-device-group shared
memory, registry/discovery, configuration, tools, tests, and deployment.

**Related documents**

| Document | Content |
|---|---|
| `grcm-ipc-abi.md` | public shared-memory ABI and descriptor |
| `ipc-protocol-design.md` | IPC ring design and history |
| `runtime-layout-status.md` | runtime sizing/config status |
| `supervisor-and-groups.md` | supervisor, per-group segments, live update |
| `device-validation.md` | `devices.ini`, strict identity, per-group `strict_complete` |
| `ethercat-pdo-sdo-and-sdo-slicing.md` | PDO/SDO scheduling and cyclic mailbox |
| `dynamic-strides.md` | deferred per-group memory-shrinking option |

---

## 0. Terminology (important)

In this project, **device** means a **product-wise device**, not an EtherCAT
node:

| Term | Meaning | Example |
|---|---|---|
| **device / product device** | one DexRobot product group declared by a `[device-<name>]` section in `devices.ini` | `DexHand021Pro` |
| **EC device / EC slave / slave** | one node on the EtherCAT chain (one SOEM slave index, one vendor/product/revision) | a DexHand control board, a SEENPIN actuator |
| **device group** | the runtime representation of one product device type: one shared-memory segment + one SDO worker | the `DexHand021Pro` group |
| **instance** | one physical unit of a product device | one physical DexHand021Pro hand |

A product device is therefore composed of multiple EC devices/slaves and may
mix vendor IDs. The current implementation groups by product name; multiple
physical instances of the same product share one group (pending enhancement).

---

## 1. What the server is

GCM4DexRobot is a **resident EtherCAT master** for DexRobot products. It:

- owns one EtherCAT interface and its process image;
- scans/validates the chain and brings it to OPERATIONAL;
- creates one **shared-memory segment per active device group**;
- publishes PDO input frames and consumes PDO output commands through those
  segments;
- executes SDO transfers requested through the segments;
- stays alive across link loss / device reconnect and applies topology
  changes as a live update.

```text
+----------------------+        System V shared memory         +----------------------+
| client application(s)| <-----------------------------------> |  GCM4DexRobot server |
|  C / C++ / Python    |   registry + one segment per group    |  (root / CAP_NET_RAW)|
+----------------------+                                       +----------+-----------+
                                                                          |
                                                              raw EtherCAT frames
                                                                          |
                                                              +-----------v-----------+
                                                              | EtherCAT slave chain  |
                                                              | DexHand, SEENPIN, ... |
                                                              +-----------------------+
```

There is no network control socket; discovery is by fixed System V keys and a
shared group registry.

---

## 2. Module map

### 2.1 Source tree and targets

| Module / path | Kind | Responsibility |
|---|---|---|
| `CMakeLists.txt` | build | targets, options, install/deploy rules, CTest registration |
| `server/GCMServerMain.cxx` | executable entry | CLI, capabilities, interface probe, adapter lifecycle, signal loop |
| `connectivity/IConnAdapter.{hxx,cxx}` | library | adapter abstraction, state, error list, TX/RX data loggers, factory |
| `connectivity/ConnInterfaceContainer.{hxx,cxx}` | library | interface enumeration + local capability probe, adapter creation |
| `gecm/ECAdapter.{hxx,cxx}` | library | EtherCAT master, supervisor, groups, PDO/SDO, validation, IPC orchestration |
| `gecm/ectypes.hxx` | types | `EcSlaveInfo` (actual + declared identity) |
| `common/typedefs.hxx` | types | `ErrorCode`, `FaultDomain`, `ConnectStage`, `ErrorInfo`, `AdapterType`, log levels |
| `common/cpu_utils.hxx` | utility | spin-wait relaxation (`PAUSE`/`YIELD`) |
| `common/common_funcs.hxx` | utility | shared helpers |
| `server/GrcmIpcConfig.hxx` | config | IPC `Config`, compile-time caps, validation |
| `server/GCMServerRWMem.{hxx,cxx}` | IPC data plane | System V segment lifecycle, prefix/descriptor, four rings, seqlocks/mutexes, stale reclaim |
| `server/GrcmRegistry.{hxx,cxx}` | discovery | group registry segment, seqlock updates, stale takeover |
| `server/GrcmIpcClient.cxx` | public ABI impl | `libgrcm_ipc_client`: open/list/open_group, PDO/SDO helpers |
| `include/grcm_ipc.h` | public ABI | C header: keys, prefix, registry structs, frames, client API |
| `proto/gcm_ipc.proto` | schema | `IpcConfig`, `IpcConfig`/`SlaveLayout`/`SegmentDescriptor` protobuf |
| `utils/IniConfig.{hxx,cxx}` | utility | INI reader (`[section]`, `key=value`, uint/bool/string, section order) |
| `utils/DeviceManifest.{hxx,cxx}` | config parser | `devices.ini`: device groups, `enable`, `strict_complete`, slave specs |
| `utils/EsiCatalog.{hxx,cxx}` | parser (reserved) | ESI XML `Device/Type` parser; retained for a future revision, not loaded now |
| `utils/logger.{hxx,cxx}` | utility | rotating TX/RX data logger used by `IConnAdapter` |
| `utils/DateTimeUtils.{hxx,cxx}` | utility | timestamps/file-name helpers |
| `tools/grcm_shm_client.cxx` | tool | reference client: `--list`, `--group`, `--slave`, descriptor/PDO/SDO exercise |
| `tools/grcm_shm_info.cxx` | tool | scans/validates GRCM segments by public prefix |
| `tests/*.cxx` | tests | config/INI, device manifest, ESI parser, registry, IPC runtime |
| `config/gcm4dr.ini` | config | mandatory server config: `[global]`, `[ipc]`, `[sdo]`, reserved `[esi]` |
| `config/devices.ini` | config | device inventory and per-product `strict_complete` |
| `config/esi/*.xml` | data | ESI files retained for future use; currently not loaded |
| `packaging/gcm4dexrobot.service.in` | deployment | systemd unit template |
| `packaging/grcm_ipc_client.pc.in` | deployment | pkg-config template for the client library |
| `scripts/deploy.sh` | deployment | build/install/uninstall helper |
| `contrib/soem/` | dependency | vendored SOEM EtherCAT stack |
| `docs/` | docs | architecture and subsystem design records |

### 2.2 Build targets

| Target | Type | Description |
|---|---|---|
| `GCM4DexRobot` | executable | the server (`gcm4dexrobot` when installed) |
| `grcm_ipc_client` | shared lib | public C ABI client (`libgrcm_ipc_client.so`) |
| `gcm_ipc_proto` | static lib | generated protobuf descriptor types |
| `GRCMShmClient` | tool | reference client / integration exercise |
| `GRCMShmInfo` | tool | shared-memory inspection |
| `IpcConfigTest`, `EsiCatalogTest`, `DeviceManifestTest`, `GrcmRegistryTest`, `GrcmIpcTest` | tests | CTest suite |
| `UnitTest`, `AdminTest` | optional | only when their sources are present |

### 2.3 Module dependency view

```text
                      +---------------------+
                      | GCMServerMain       |
                      +----------+----------+
                                 |
                +----------------v----------------+
                | IConnAdapter / ConnInterface... |
                +----------------+----------------+
                                 |
                      +----------v----------+
                      | ECAdapter (gecm/)   |
                      |  supervisor         |
                      |  PDO / SDO threads  |
                      +----+-----------+----+
                           |           |
          +----------------v--+     +--v------------------+
          | GCMServerRWMem    |     | GrcmRegistry        |
          | (+ GrcmIpcConfig) |     +---------------------+
          +---------+---------+
                    |
          +---------v---------+      +---------------------+
          | gcm_ipc.proto     |      | DeviceManifest      |
          | public C ABI      |      | IniConfig           |
          +-------------------+      | EsiCatalog (idle)   |
                                     | logger / time utils |
                                     +---------------------+
```

---

## 3. Process and thread model

### 3.1 Threads

| Thread | Owner | Responsibility |
|---|---|---|
| main | `GCMServerMain` | CLI, capability check, interface probe, `start()`, `listen(true)`, signal loop, `close()` |
| supervisor | `ECAdapter::supervisorProc` | sole owner of bus reconfiguration: scan, validate, map, OP/SAFE-OP, group creation/destruction, live update, health monitoring |
| PDO | `ECAdapter::pdoSyncProc` | one EtherCAT cycle: apply outputs, send/receive process data, pace cyclic mailboxes, publish per-group frames, DC trim |
| SDO (one per group) | `ECAdapter::sdoProc` | consumes that group's SDO request ring, executes CoE transfers through the PDO-driven mailbox, publishes responses |
| signal handler | `GCMServerMain` | sets `volatile sig_atomic_t`; no locks/allocation |

```text
                        +----------------------+
                        | main thread          |
                        | start/listen/wait    |
                        +----------+-----------+
                                   | start()
                        +----------v-----------+
                        | supervisor thread    |
                        | scan/validate/map/OP |
                        | live update/teardown |
                        +----+------------+----+
                             |            |
                   start/stop|            | create/destroy
                             v            v
                  +----------------+   +-------------------------+
                  | PDO thread     |   | SDO thread / group      |
                  | owns the bus   |   | waits on its SDO ring   |
                  +-------+--------+   +------------+------------+
                          |                         |
                          |  shm publish/consume     |
                          v                         v
                  +-------------------------------------------+
                  | per-group shared-memory segments          |
                  +-------------------------------------------+
```

Important invariants:

- Only the supervisor calls `ecx_config_init`, `ecx_config_map_group`,
  `ecx_writestate`, `ecx_close`, and group create/destroy.
- The PDO thread is the only thread issuing cyclic process data and the only
  thread driving `ecx_mbxhandler` in cyclic-mailbox mode.
- SDO threads never touch the port in cyclic mode; they only wait on a
  mailbox queue. The `BusMutex` (priority-inheritance) exists for the blocking
  SDO fallback.
- The supervisor stops/joins PDO and SDO threads before modifying group
  resources.

### 3.2 Startup and shutdown sequence

```text
main:
  parse args (-i, -t, --ipc-config)
  ensure CAP_NET_RAW/CAP_NET_ADMIN (or root)
  probe interface (local checks, no frames)
  create ECAdapter
  adapter->start():
      - main config is REQUIRED (/etc/dexrobot/gcm4dr.ini or --ipc-config)
      - parse [global]/[ipc]/[sdo]; load devices.ini
      - strict_slave_mode default = 1; strict mode needs valid devices.ini
      - ecx_init(); create registry segment; start supervisor
      - return immediately
  adapter->listen(true)
  busy-wait until SIGINT/SIGTERM
  adapter->close():
      - stop supervisor, which tears down groups and the bus
      - remove registry and all group segments
```

A missing or unreadable main config prints a prominent reminder and exits.
A missing/invalid/empty `devices.ini` under strict mode also exits.

---

## 4. Supervisor state machine

```text
                +-----------+
                | SCANNING  |<---------------------------+
                +-----+-----+                            |
                      | ecx_config_init                   |
                      v                                   |
               +--------------+   no ready group          |
               | VALIDATION   |---------------------------+
               +------+-------+                           |
                      | ready / partial                    |
                      v                                    |
               +--------------+  failure/rollback          |
               | INITIALIZING |---------------------------+
               | map -> IPC   |
               | SAFE-OP -> OP|
               +------+-------+
                      |
                      v
                +-----------+   WKC/state loss
                |  ACTIVE   |---------------------------+
                +-----+-----+                            |
                      | topology change                  |
                      v                                  |
               +--------------+  failure                 |
               | LIVE UPDATE  |--------------------------+
               | reuse/add/   |
               | remove groups|
               +------+-------+
                      |
                      '--> ACTIVE
```

### 4.1 Scan results (`ECAdapter::ScanResult`)

| Result | Meaning | Supervisor action |
|---|---|---|
| `NoSlaves` | no slaves detected | wait ~100 ms and rescan |
| `Waiting` | no group is ready; at least one `strict_complete` group is incomplete | wait and rescan |
| `Incomplete` | some groups are ready, some are missing/partial | publish ready groups |
| `Ready` | all enabled groups complete | initialize normally |
| `Fatal` | identity declaration/configuration mismatch | report, keep scanning |

### 4.2 Validation and group readiness

`deviceValidation()` performs:

1. **Identity** for every scanned slave:
   - `strict_slave_mode=1`: the configured vendor ID + ProductCode in
     `devices.ini` must match the actual EEPROM identity exactly; revision is
     recorded, differences logged;
   - `strict_slave_mode=0`: vendor/product first, then SII-name mapping;
   - strict failure → error report (`DEV_TYPE_MISMATCH`) and no resource
     allocation.
2. **Completeness per enabled `[device-<name>]` group**:
   - `strict_complete=true`: group is not published until all declared slaves
     are present;
   - `strict_complete=false`: a group with at least one present slave may
     start; `ScanResult::Incomplete`;
   - groups are independent: a ready group starts while a strict incomplete
     group waits; it is added later by live update.

`matchGroupSlaves()` is shared by validation and `buildGroups()` so the
decision and the published membership cannot diverge.

### 4.3 Live topology update

On a BRD slave-count change while active, `liveUpdateGroups()`:

1. pauses PDO and stops per-group SDO workers;
2. re-runs `ecx_config_init` and `deviceValidation`;
3. re-maps the process image (`ecx_config_map_group`);
4. rebuilds group membership and keeps the previous primary group's fixed key;
5. **reuses** a group's segment/descriptor/images when members, offsets,
   sizes and the identity signature are unchanged;
6. closes removed/changed segments before creating new ones (avoids key
   collisions), creates new groups;
7. re-enters SAFE-OP/OP, publishes only new/changed registry entries,
   restarts SDO workers, resumes PDO.

A failed live update falls back to full teardown/rescan. Bus health loss
without a topology change also triggers teardown/rescan.

---

## 5. EtherCAT master module (`gecm/`)

### 5.1 Key structures (`ECAdapter.hxx`)

| Structure | Purpose |
|---|---|
| `Config` | cycle `1000 µs`, DC sync, cyclic-mailbox settings, blocking fallback timeout, global `strict_slave_mode` |
| `Bus` | SOEM `ecx_contextt`, 4 KB process image, expected WKC, priority-inheritance `BusMutex` |
| `Runtime` | bus opened flag, PDO running flag, health/WKC atomics, PDO `std::thread` |
| `GroupSlave` | global SOEM slave index + group-local input/output offsets |
| `GroupRuntime` | group name/key/primary flag, members, compact images, identity signature, `GCMServerRWMem`, per-group SDO thread |
| `EcSlaveInfo` (`ectypes.hxx`) | actual EEPROM identity, SII name, actual/declared identity, `declared_source`, `identity_mapped` |

### 5.2 EtherCAT cycle

```text
pdoSyncProc (every cycle, default 1 ms):
  wait until next deadline (busy-wait + cpuRelax)
  lock BusMutex
    for each active group: applyPdoOutputs(group)     # client -> process image
    ecx_send_processdata()
    wkc = ecx_receive_processdata()
    serviceSdoMailbox()                                # cyclic CoE transport
    DC phase trim
  unlock
  for each active group: publishGroupPdo(group, wkc)   # compact image -> shm
  update lastWkc / pdoHealthy
```

### 5.3 SDO path

```text
client -> group SDO request ring
      -> per-group SDO thread (peek request, validate slave membership)
      -> ecx_SDOread / ecx_SDOwrite
           cyclic mailbox mode: PDO thread performs the mailbox steps
           fallback: blocking exchange under BusMutex
      -> SDO response ring -> client
```

Cyclic mode is the normal path: the mailbox is moved in bounded steps
(one datagram per cycle by default, guarded before the next PDO send), so SDO
cannot delay PDO. Segmented transfers are sliced across cycles.

### 5.4 Vendor identity and declarations

There is no hardcoded trusted-vendor list and no vendor-alias table. Every
scanned slave is matched against the vendor/product values declared in
`devices.ini`; any vendor is accepted once it is declared there, and an
undeclared slave fails strict validation. For the shipped inventory, the EC
slaves are DexRobot control boards (vendor `0x00000001`) and SEENPIN actuators
(vendor `0x00FF2000`).

ESI XML loading is **disabled**. `devices.ini` is the sole declaration source;
the ESI parser and XML files are retained for a future revision.

---

## 6. IPC data plane (`server/GCMServerRWMem`)

### 6.1 One segment per device group

Each active enabled group has its own System V segment. The segment layout is:

```text
offset 0     +-------------------------------+
             | grcm_shm_prefix (32 bytes)    |  magic, ABI, size, descriptor
             +-------------------------------+
offset 32    | SegmentDescriptor (protobuf)  |  ≤ 4096 bytes
             +-------------------------------+
             | SharedHeader                  |  depths, offsets, layout table,
             |                               |  seqlocks, process-shared mutexes
             +-------------------------------+
             | PDO input ring                |  server -> clients (SP/MR)
             +-------------------------------+
             | PDO output ring               |  clients -> server (MP/SC)
             +-------------------------------+
             | SDO request ring              |  clients -> server (MP/SC)
             +-------------------------------+
             | SDO response ring             |  server -> clients (SP/MR)
             +-------------------------------+
```

The descriptor contains queue offsets/strides/depths, payload limits, layout
edition identifiers, `group_name`, and per-slave layouts
(`slave`, group-local offsets/lengths, actual identity, declared identity,
`declared_source`, `identity_mapped`).

### 6.2 Rings and concurrency

| Ring | Producer | Consumer | Concurrency |
|---|---|---|---|
| input PDO | server PDO thread | any clients | seqlock (`sequence` written last) |
| output PDO | any clients | server PDO thread | process-shared mutex + ring |
| SDO request | any clients | per-group SDO thread | process-shared mutex + ring |
| SDO response | per-group SDO thread | any clients | seqlock (`slotSequence` last) |

Depths are runtime-configured (`[ipc]`) within compile-time caps. Slot
strides are compile-time maxima (Option A), so payload limits are logical, not
memory-shrinking; each group segment uses the configured depths (default
≈53 MB per group at 30 000 PDO slots).

### 6.3 Lifecycle / stale handling

- owner creation: `shmget(IPC_CREAT|IPC_EXCL)`; stale segments from dead
  owners are reclaimed; a live owner blocks creation.
- `close()` detaches and removes the segment when owned.
- `reclaimStaleSegments()` sweeps `/proc/sysvipc/shm` at startup and removes
  dead-owner GRCM segments, including unreferenced keys after config changes.

---

## 7. Discovery and group registry

### 7.1 Fixed keys

| Segment | Key |
|---|---|
| primary group data segment | `0x6E406BC0` (`FNV-1a("DexRobotRocks") & 0x7fffffff`) |
| group registry | `0x580A4C67` (`FNV-1a("DexRobotRocksRegistry") & 0x7fffffff`) |
| other group data segments | `FNV-1a("GRCM:group:" + name) & 0x7fffffff` |

The first present enabled group keeps the legacy primary key across live
updates (`preferredPrimaryGroup`).

### 7.2 Registry layout

```text
grcm_registry
  grcm_registry_header
    magic, version, capacity (16), count, segment_size, owner_pid, write_seq
  grcm_group_info[16]
    name[64], key, state (FREE/ACTIVE), segment_size, layout_version,
    reserved, generation
```

Server writes are protected by a seqlock (`write_seq` odd during update);
clients snapshot and retry. The registry is created by `start()`, updated as
groups activate/deactivate, and removed by `close()`.

### 7.3 Client discovery flow

```text
client
  -> grcm_client_list_groups()       # snapshot registry
  -> grcm_client_open_group(name)    # registry name -> key -> shmat
  -> grcm_client_get_descriptor()    # parse protobuf
  -> PDO/SDO calls on that segment
```

`grcm_client_open()` remains for legacy single-group clients: it attaches to
the primary fixed key. A group recreated by live update gets a bumped registry
`generation`; unchanged groups keep their segment and cursors.

---

## 8. Public C ABI (`include/grcm_ipc.h` + `GrcmIpcClient.cxx`)

### 8.1 API groups

| Group | Functions |
|---|---|
| open/discovery | `grcm_client_open`, `grcm_client_list_groups`, `grcm_client_open_group`, `grcm_client_close` |
| descriptor | `grcm_client_get_descriptor`, `grcm_client_free` |
| PDO | `grcm_client_pdo_next`, `grcm_client_pdo_latest`, `grcm_client_pdo_write` |
| SDO | `grcm_client_sdo_transfer`, `grcm_client_sdo_push`, `grcm_client_sdo_next`, `grcm_client_sdo_status` |

`grcm_sdo_request`/`grcm_sdo_response`, `grcm_pdo_frame`,
`grcm_pdo_output`, `grcm_group_info`, and `grcm_registry` are fixed-layout
public types. Payload caps: 1024 input bytes, 512 output bytes, 256 SDO data
bytes, 16 slaves per group, 16 groups.

### 8.2 Semantics

- PDO input: per-client cursor (`pdo_next`) or latest frame (`pdo_latest`);
  sequence-based seqlock tolerates overwrite.
- PDO output: enqueue a frame with `slave_mask` (bit 0 = slave 1; zero = all);
  the PDO thread applies it at its next cycle.
- SDO: one in-flight transfer per client handle; `sdo_transfer` blocks until
  the response or timeout. Cycle-sliced in cyclic mode; use timeout ≥ 50 ms
  (100 ms recommended). Segmented objects up to 256 bytes are supported.
- A client already attached to a torn-down group keeps its mapping; use the
  registry generation/state to decide when to reopen.

---

## 9. Configuration

### 9.1 `/etc/dexrobot/gcm4dr.ini` — mandatory

```ini
[global]
strict_slave_mode = 1        # default 1; 0 explicitly allows unvalidated identity
device_config     = /etc/dexrobot/devices.ini

[ipc]
pdo_queue_depth, pdo_output_queue_depth, sdo_queue_depth,
sdo_response_queue_depth, max_slaves, pdo_input_bytes,
pdo_output_bytes, sdo_data_bytes,
pdo_layout_version, sdo_layout_version, slave_group_edition

[sdo]
cyclic_mailbox, mailbox_ops_per_cycle, mailbox_guard_us,
cyclic_timeout_us, blocking_timeout_us

[esi]                        # reserved; currently ignored
path, required
```

- The file is **required**: a missing/unreadable file prints a prominent
  reminder and the server exits.
- `strict_slave_mode` defaults to `1` when the key is absent. In strict mode
  the manifest is required, must parse, and must contain an enabled group.
- `[ipc]` depths/limits are validated against compile-time caps.
- `[sdo]` controls PDO-thread mailbox pacing and timeouts.
- `[esi]` and `config/esi/*.xml` are retained for future ESI support; ESI is
  not loaded today.

### 9.2 `/etc/dexrobot/devices.ini` — device inventory

```ini
[device-<product>]
enable          = true|false        # active device type
strict_complete = true|false        # per-product completeness (default false)
name            = <optional display name>
slave0          = vendor|product|revision|count|SII-name
slave1          = ...
```

- Each section is one device group/product.
- Identity matching: strict configured vendor ID + ProductCode; non-strict
  vendor/product, then SII-name mapping. Revision is recorded, not matched.
- `strict_complete=true`: publish only when all declared slaves are present.
- `strict_complete=false`: partial group may start (`ScanResult::Incomplete`).
- Disabled groups are not published but remain usable as identity declarations.

### 9.3 Configuration flow

```text
gcm4dr.ini (mandatory)
   +-- [global] strict_slave_mode ---------------> identity policy
   +-- [global] device_config -------------------+
   +-- [ipc] depths/limits ----------------------> GCMServerRWMemConfig per group
   +-- [sdo] pacing/timeouts --------------------> ECAdapter::Config
   '-- [esi] (reserved) -------------------------> ignored

devices.ini
   +-- [device-<name>] enable/strict_complete ---> group readiness
   '-- slaveN = vendor|product|revision|count ---> identity + completeness
```

---

## 10. Utility modules (`utils/`)

| Module | Role |
|---|---|
| `IniConfig` | minimal INI reader: sections, `key=value`, comments, uint/bool/string getters, file-order section list |
| `DeviceManifest` | parses `devices.ini` into `DeviceGroup`/`DeviceSlaveSpec`; validates names, counts, booleans, duplicate groups |
| `EsiCatalog` | ESI XML parser (`Vendor/Id`, `Device/Type ProductCode/RevisionNo`, exact/name mapping); **retained, not called** |
| `Logger` | rotating TX/RX binary/data log files, levels, mutex/CV |
| `DateTimeUtils` | timestamp and log-file naming helpers |

`common/cpu_utils.hxx` provides `cpuRelax()` for the PDO busy-wait.
`common/typedefs.hxx` defines stable error codes, fault domains, stages and
`ErrorInfo`. `gecm/ectypes.hxx` defines `EcSlaveInfo`.

---

## 11. Connectivity module (`connectivity/`)

| Component | Role |
|---|---|
| `IConnAdapter` | abstract adapter lifecycle (`start`, `close`, `listen`, `isListening`), state, bounded error deque, TX/RX data logger plumbing; factory `createInstance()` |
| `ConnInterfaceContainer` | enumerates SOEM adapters, local `InterfaceProbe` (exists/link/loopback/wireless/raw socket), selects first usable interface |
| `InterfaceProbe` | capability result; `usable()` / `pluggedIn()` |
| `ECAdapter` | the only current concrete adapter (`AdapterType::EtherCAT`) |

The probe sends no EtherCAT frames; `-t/--test` uses it standalone and exits.

---

## 12. Main program (`server/GCMServerMain.cxx`)

Responsibilities:

1. parse `-i/--interface`, `-t/--test`, `--ipc-config`, `-h/--help`;
2. ensure `CAP_NET_RAW`/`CAP_NET_ADMIN` (or root), re-exec after `setcap`;
3. probe/select an interface (or auto-select the first usable);
4. create the adapter, pass `--ipc-config`, install the signal stop flag;
5. `start()` (returns after supervisor launch), `listen(true)`;
6. busy-wait for SIGINT/SIGTERM, print `Running......` every 2 s;
7. `close()` and exit.

---

## 13. Tools and tests

### 13.1 Tools

| Tool | Purpose |
|---|---|
| `GRCMShmClient` | reference client using the public ABI: `--list`, `--group <name>`, `--slave <n>`, `--config <IpcConfig>`, descriptor/PDO/SDO exercise |
| `GRCMShmInfo` | scans `/proc/sysvipc/shm` (or a key) and validates GRCM data segments by prefix; verbose size/owner/attach/mode |

### 13.2 CTest

| Test | Covers |
|---|---|
| `ipc_config_test` | `GCMServerRWMemConfig` defaults/caps, INI parsing, shipped `gcm4dr.ini` values |
| `device_manifest_test` | multi-group parsing, `enable`, `strict_complete`, malformed input, shipped `devices.ini` |
| `esi_catalog_test` | retained ESI parser (exact/name mapping, comments, directory mode) |
| `grcm_registry_test` | registry publish/update/remove/clear, stale takeover, segment removal |
| `grcm_ipc_test` | runtime config, attach/discover, descriptor, PDO input/output, SDO rings |

Hardware verification performed separately covers real slaves, per-group SDO,
link loss/reconnect, stale-segment reclaim, and missing-config/validation
failures. Live topology update is implemented; a physical hot-insert was not
reproducible in this session.

---

## 14. Build, install and deployment

### 14.1 Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

SOEM is built from `contrib/soem` with `EC_TIMEOUTTXM=2000`.

### 14.2 Installed layout

```text
/usr/local/dexrobot/
  bin/gcm4dexrobot
  bin/GRCMShmInfo
  include/grcm_ipc.h
  lib/libgrcm_ipc_client.so -> .so.1
  lib/pkgconfig/grcm_ipc_client.pc
  proto/gcm_ipc.proto
  doc/grcm-ipc-abi.md, device-validation.md, supervisor-and-groups.md
  systemd/gcm4dexrobot.service
/etc/systemd/system/gcm4dexrobot.service
/etc/dexrobot/gcm4dr.ini          # mandatory, created from .example if absent
/etc/dexrobot/gcm4dr.ini.example
/etc/dexrobot/devices.ini         # created from .example if absent
/etc/dexrobot/devices.ini.example
/etc/dexrobot/esi/                # ESI files retained for future use
```

### 14.3 Service

The systemd unit runs `gcm4dexrobot --ipc-config /etc/dexrobot/gcm4dr.ini`
with `GCM4DEXROBOT_ARGS` for the interface. It runs as root (raw sockets), with
`Restart=on-failure`, `LimitNOFILE=65536`, and basic hardening. Capability
mode is possible via `AmbientCapabilities=CAP_NET_RAW CAP_NET_ADMIN`.

`scripts/deploy.sh` wraps configure/build/install/systemd setup; overrides:
`BUILD_DIR`, `BUILD_TYPE`, `INSTALL_PREFIX`, `UNIT_DIR`.

---

## 15. End-to-end flows

### 15.1 PDO input (slave -> client)

```text
EtherCAT frame -> ESC copies inputs -> SOEM receive -> process image
  -> PDO thread copies group slices -> compact group image
  -> GCMServerRWMem.publishPdo -> input ring seqlock
  -> client grcm_client_pdo_next/latest
```

### 15.2 PDO output (client -> slave)

```text
client fills outputs at descriptor offsets -> grcm_client_pdo_write
  -> output ring (mutex + ring)
  -> PDO thread applyPdoOutputs -> process image per group
  -> next ecx_send_processdata -> slaves
```

### 15.3 SDO

```text
client grcm_client_sdo_push/transfer -> group SDO request ring
  -> per-group SDO thread -> ecx_SDOread/write
       cyclic: PDO thread moves mailbox via ecx_mbxhandler
       fallback: blocking exchange under BusMutex
  -> SDO response ring -> grcm_client_sdo_next/transfer
```

### 15.4 Device connect / disconnect

```text
connect:
  BRD slave-count check detects change
  -> liveUpdateGroups: pause PDO, re-init/map, validate
  -> reuse unchanged groups, create new group segments
  -> SAFE-OP/OP, registry publish, resume PDO

disconnect / link loss:
  WKC/state unhealthy (3 checks) or topology decrease
  -> stop PDO/SDO, remove registry entries, close segments
  -> ecx_close, rescan; reconnect recreates the group
```

---

## 16. Guarantees, limits, and design decisions

**Guarantees**

- The PDO thread is the sole normal bus user; SDO is cycle-sliced and cannot
  add an unbounded bus hold.
- One independent shared-memory segment per active device group.
- Clear discovery via registry + fixed keys; legacy primary key preserved.
- Strict identity by default; the server refuses to start without a loadable
  declaration source unless `strict_slave_mode=0` is explicitly configured.
- Resource rollback on validation/initialization failure, disconnect, and
  shutdown; stale dead-owner segments are reclaimed.

**Known limits / deferred work**

- One runtime segment per product-wise device group name; multiple physical
  instances (units) of the same product share that product's single group
  segment for now. This applies to every product group (DexHand021Pro,
  DexOn, ...): N units of one product = one group/segment until per-instance
  segments are implemented. DexHand021Pro identification inside PDO data
  allows clients to distinguish its physical instances; per-instance
  segmentation is a pending enhancement for all products.
- Slot strides are compile-time maxima, so each group segment uses the
  configured depths (≈53 MB/group at defaults). Dynamic strides are deferred.
- Live update pauses PDO during reconfiguration; it is not an uninterrupted
  OPERATIONAL insertion.
- ESI XML loading is disabled and retained for a future revision.
- A changed group's clients should reopen after a registry generation bump;
  unchanged groups keep their segment/cursors.

---

## 17. Reading order for new contributors

1. `docs/grcm-ipc-abi.md` — what clients see.
2. `docs/supervisor-and-groups.md` — lifecycle, groups, live update.
3. `docs/device-validation.md` — identity/completeness policy.
4. `docs/ethercat-pdo-sdo-and-sdo-slicing.md` — bus scheduling.
5. `include/grcm_ipc.h` → `proto/gcm_ipc.proto` → `server/GCMServerRWMem.hxx`.
6. `gecm/ECAdapter.hxx` → `gecm/ECAdapter.cxx`.
7. `server/GrcmRegistry.{hxx,cxx}` and `server/GrcmIpcClient.cxx`.
8. `config/gcm4dr.ini` and `config/devices.ini`.
