# GCM4DexRobot Server Architecture

**Date:** 2026-12-01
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

![System context: client applications, System V shared memory, GCM4DexRobot server and the EtherCAT slave chain](images/system-context.png)

There is no network control socket; discovery is by fixed System V keys and a
shared group registry.

---

## 2. Module map

### 2.1 Source tree and targets

| Module / path | Kind | Responsibility |
|---|---|---|
| `CMakeLists.txt` | build | targets, options, install/deploy rules, CTest registration |
| `server/GCMServerMain.cxx` | executable entry | CLI, capabilities, interface probe, adapter lifecycle, signal loop |
| `connectivity/IConnAdapter.{hxx,cxx}` | library | adapter abstraction, state, error list, shared adapter logger, factory |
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
| `utils/logger.{hxx,cxx}` | utility | rotating logger shared by `IConnAdapter`, derived adapters and registry |
| `utils/DateTimeUtils.{hxx,cxx}` | utility | timestamps/file-name helpers |
| `tools/grcm_shm_client.cxx` | tool | reference client: `--list`, `--group`, `--slave`, descriptor/PDO/SDO exercise |
| `tools/grcm_shm_info.cxx` | tool | scans/validates GRCM segments by public prefix |
| `tests/*.cxx` | tests | config/INI, device manifest, ESI parser, registry, IPC runtime |
| `config/gcm4dr.ini` | config | mandatory server config: `[global]`, `[ipc]`, `[sdo]`, reserved `[esi]` |
| `config/devices.ini` | config | device inventory and per-product `strict_complete` |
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

![Module dependency view](images/module-map.png)

---

## 3. Process and thread model

### 3.1 Threads

| Thread | Owner | Responsibility |
|---|---|---|
| main | `GCMServerMain` | CLI, capability check, interface probe, `start()`, `listen(true)`, signal loop, `close()` |
| supervisor | `ECAdapter::supervisorProc` | sole owner of bus reconfiguration: scan, validate, map, OP/SAFE-OP, group creation/destruction, live update, health monitoring |
| PDO | `ECAdapter::pdoSyncProc` | one EtherCAT cycle: apply outputs, send/receive process data, pace cyclic mailboxes, publish per-group frames, DC trim |
| SDO/FoE (one per group) | `ECAdapter::sdoProc` | consumes that group's SDO and FoE requests, executes CoE/FoE transfers through the PDO-driven mailbox, publishes responses/progress |
| signal handler | `GCMServerMain` | sets `volatile sig_atomic_t`; no locks/allocation |

![Process and thread model](images/thread-model.png)

Important invariants:

- Only the supervisor calls `ecx_config_init`, `ecx_config_map_group`,
  `ecx_writestate`, `ecx_close`, and group create/destroy.
- The PDO thread is the only thread issuing cyclic process data and the only
  thread driving `ecx_mbxhandler` in cyclic-mailbox mode.
- SDO/FoE threads never touch the port in cyclic mode; they only wait on a
  mailbox queue. The `BusMutex` (priority-inheritance) exists for the blocking
  SDO fallback. FoE requires the cyclic transport so a long firmware write
  cannot stall PDO.
- The supervisor stops/joins PDO and SDO threads before modifying group
  resources.

### 3.2 Startup and shutdown sequence

![Startup and shutdown sequence](images/startup-shutdown.png)

A missing or unreadable main config prints a prominent reminder and exits.
A missing/invalid/empty `devices.ini` under strict mode also exits.

---

## 4. Supervisor state machine

![Supervisor state machine](images/supervisor-state-machine.png)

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

![PDO cycle](images/pdo-cycle.png)

### 5.3 SDO path

![SDO path](images/sdo-path.png)

Cyclic mode is the normal path: the mailbox is moved in bounded steps
(one datagram per cycle by default, guarded before the next PDO send), so SDO
cannot delay PDO. Segmented transfers are sliced across cycles.

### 5.4 FoE path

FoE (firmware write) reuses the same per-group mailbox worker and the
PDO-driven cyclic mailbox transport:

```
client: create memfd -> mmap -> write image -> /proc/<pid>/fd/<n>
  -> grcm_client_foe_push/write -> group FoE control slot
server: sdoProc sees the queued FoE request
  -> mmap the client source read-only
  -> ecx_FOEwrite() on the same slave mailbox
       PDO thread drives ecx_mbxhandler(), so PDO keeps running
  -> FOEhook -> progress updates in the segment
  -> DONE / FAILED
client: grcm_client_foe_wait() polls progress and calls the callback
```

Key properties:

- Image bytes stay out of the System V segment; only the request/progress
  control block is shared. The client owns the data mapping.
- One FoE transfer per group; transfers are serialized globally because SOEM
  exposes one `FOEhook` per context.
- The server accepts a memfd (`/proc/<pid>/fd/...`) or a `/dev/shm` object,
  maps it read-only, and validates the requested range.
- FoE requires `[sdo] cyclic_mailbox=1` (the default). A blocking transfer is
  rejected because it would hold the bus mutex for the whole firmware image.
- There is no abort; a client timeout only stops waiting.

### 5.5 Vendor identity and declarations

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

![Shared-memory segment layout](images/segment-layout.png)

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

![Group registry layout](images/registry-layout.png)

Server writes are protected by a seqlock (`write_seq` odd during update);
clients snapshot and retry. The registry is created by `start()`, updated as
groups activate/deactivate, and removed by `close()`.

### 7.3 Client discovery flow

![Client discovery flow](images/client-discovery.png)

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
| FoE | `grcm_client_foe_supported`, `grcm_client_foe_write`, `grcm_client_foe_write_path`, `grcm_client_foe_push`, `grcm_client_foe_poll`, `grcm_client_foe_wait` |
| ESI export | `grcm_client_export_esi_xml`, `grcm_client_export_slave_esi_xml` |

`grcm_sdo_request`/`grcm_sdo_response`, `grcm_pdo_frame`,
`grcm_pdo_output`, `grcm_foe_request`/`grcm_foe_progress`,
`grcm_group_info`, and `grcm_registry` are fixed-layout public types. Payload
caps: 1024 input bytes, 512 output bytes, 256 SDO data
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
- `[esi]` is reserved for future ESI support; bundled XML files were removed. ESI is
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

![Configuration flow](images/configuration-flow.png)

---

## 10. Utility modules (`utils/`)

| Module | Role |
|---|---|
| `IniConfig` | minimal INI reader: sections, `key=value`, comments, uint/bool/string getters, file-order section list |
| `DeviceManifest` | parses `devices.ini` into `DeviceGroup`/`DeviceSlaveSpec`; validates names, counts, booleans, duplicate groups |
| `EsiCatalog` | ESI XML parser (`Vendor/Id`, `Device/Type ProductCode/RevisionNo`, exact/name mapping); **retained, not called** |
| `Logger` | rotating log files, shared adapter instance, direction tags, levels, mutex/CV |
| `DateTimeUtils` | timestamp and log-file naming helpers |

`common/cpu_utils.hxx` provides `cpuRelax()` for the PDO busy-wait.
`common/typedefs.hxx` defines stable error codes, fault domains, stages and
`ErrorInfo`. `gecm/ectypes.hxx` defines `EcSlaveInfo`.

---

## 11. Connectivity module (`connectivity/`)

| Component | Role |
|---|---|
| `IConnAdapter` | abstract adapter lifecycle (`start`, `close`, `listen`, `isListening`), state, bounded error deque, shared logger plumbing; factory `createInstance()` |
| `ConnInterfaceContainer` | enumerates SOEM adapters, local `InterfaceProbe` (exists/link/loopback/wireless/raw socket), uses configured interfaces (legacy fallback: first usable) |
| `InterfaceProbe` | capability result; `usable()` / `pluggedIn()` |
| `ECAdapter` | the only current concrete adapter (`AdapterType::EtherCAT`) |

The probe sends no EtherCAT frames; `-t/--test` uses it standalone and exits.

---

## 12. Main program (`server/GCMServerMain.cxx`)

Responsibilities:

1. parse `-i/--interface`, `-t/--test`, `--ipc-config`, `-h/--help`;
2. ensure `CAP_NET_RAW`/`CAP_NET_ADMIN` (or root), re-exec after `setcap`;
3. read `[global] interfaces` (or explicit `-i`) and create an adapter per NIC;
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
| `GCM4DRConfigGui` | Qt form editor for `gcm4dr.ini` and `devices.ini` (comments preserved for gcm4dr.ini; device sections rendered from tables) |
| `GCMCliConsoleGUI` | Qt IPC console: group attach, descriptor/slave view, schema-driven PDO input/output tables, slave filtering/multiple selection, selected-slave slices, SDO descriptions/transfers, schema-driven CoE reads, runtime IO map, and ESI XML preview/export |

The GUI targets are optional (`GCM4DR_BUILD_GUI_TOOLS`, default ON) and are
built only when Qt6 or Qt5 Widgets is found. Installed names are
`gcm4dr-config-gui` and `gcm-cli-console-gui`.

### 13.2 Developing and using client schemas

The GUI implementation is in `tools/gcm_cli_console_gui.cxx`. Connect to a
product group; it discovers actual RxPDO/TxPDO assignments and mapping entries
through SDO. The JSON schema supplies semantic descriptions, not replacement
PDO layouts. The experimental PDF-layout testing page is no longer present.

1. Use [the JSON convention](tools/client/device-schema-convention.md) and
   [example schemas](../examples/tools/client/) to describe one slave's identity,
   input/output fields, offsets, primitive types and meanings, plus SDO entries.
2. Click **Load Schema** beside the slave. Validation checks exact identity,
   direction sizes, contiguous offsets, widths/types, duplicate addresses, SDO
   access and agreement with active PDO entries. Failed loads retain the old
   schema; accepted schemas remain scoped to the current connection.
3. Input tables display **Object / Index / Bytes / Meaning**. Output tables
   display **Object / Index / Value / Comment**; only Value is editable.
   Device-specific names/descriptions come from JSON. Without a schema the GUI
   shows neutral placeholders. Columns resize on schema/mapping updates.
4. Filter slave entries and select with Ctrl/Shift. The first slave is selected
   by default. Input/output tables share an adjustable horizontal splitter,
   initialized to 30%/70%. Output controls use a vertical right-hand panel.
5. **Send full image** intersects any explicit mask with selected visible slaves;
   mask zero uses the selection. An empty selection does not send. The separate
   selected-slave slice operation still targets its own combo-box selection.
6. **Use latest output** loads the master's applied image; **Reset** only zeros
   the editor. Output values continue cyclically after enqueue; editing or
   closing the GUI does not issue a stop.
7. Open live mapping windows with the TxPDO/RxPDO buttons. The output mapping
   window distinguishes editor values from the master's applied image, neither
   of which is device SDO readback.
8. On the SDO page, select slave/index/subindex to see JSON field name, type,
   access, meaning and optional metadata. Complete access is identified as a
   record operation. Descriptions do not automatically issue transfers or
   enforce firmware access rights.
9. **Read CoE info** reads schema SDO entries except write-only/deprecated
   entries, replacing the former hardcoded `kCoeObjects` list. Without a schema
   it still discovers PDO mappings but performs no fixed diagnostic reads.
   Timestamped readbacks are cached per slave and displayed for the current PDO
   selection; select the relevant CoE slave and read again to refresh them.

The output readback panel grows with the output group box. The ESI preview is a
floatable, resizable dock with forward/backward text/index search. Generated
ESI export describes the runtime byte image; it is not equivalent to loading a
vendor's semantic ESI. Server-side ESI import remains disabled.

DexHand JSON examples were derived from previously supplied ESI and user-protocol
exports (source files are no longer bundled), including signed V1.1 current commands and firmware caveats. SEEPIN
examples use the live 18-byte input/16-byte output mapping; the user confirmed
PP is unsupported on that firmware. A successful mode readback is not proof of
motion support. Match firmware and units before commanding hardware.

### 13.3 Python and Java applications

See [the examples README](../examples/grcm_cli/README.md) for dependencies,
protobuf generation and runnable commands. Python uses ctypes; Java uses JNA.
Both parse `proto/gcm_ipc.proto`'s `SegmentDescriptor`, use its slave-local slice
locations and call the public `libgrcm_ipc_client` C ABI for synchronized queues.
The schema alone does not implement shared-memory locks or ring publication.

Default operation reads a PDO snapshot and statusword SDO. Writes require
explicit `--pdo-write` or `--sdo-write` arguments. Samples validate ABI/layout
versions and lengths, close handles on exit, and stop on errors. Production
applications must handle group generation changes/reconnection and coordinate
single-controller ownership. Java's binding requires 64-bit Linux. Keep blank
lines between Java declarations and before/after control blocks.

### 13.4 CTest

| Test | Covers |
|---|---|
| `ipc_config_test` | `GCMServerRWMemConfig` defaults/caps, INI parsing, shipped `gcm4dr.ini` values |
| `device_manifest_test` | multi-group parsing, `enable`, `strict_complete`, malformed input, shipped `devices.ini` |
| `esi_catalog_test` | retained ESI parser (exact/name mapping, comments, directory mode) |
| `grcm_registry_test` | registry publish/update/remove/clear, stale takeover, segment removal |
| `grcm_ipc_test` | runtime config, attach/discover, descriptor, PDO input/output, SDO rings, FoE control slot |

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

GCM artifacts install under `GRCM_INSTALL_PREFIX` (default `/usr`); this is
independent of `CMAKE_INSTALL_PREFIX`, which remains available to vendored
dependencies such as SOEM. SOEM is built from `contrib/soem` with
`EC_TIMEOUTTXM=2000`.

### 14.2 Installed layout

```text
/usr/bin/gcm4dexrobot
/usr/bin/GRCMShmInfo
/usr/bin/gcm4dr-config-gui          # when built with Qt Widgets
/usr/bin/gcm-cli-console-gui        # when built with Qt Widgets
/usr/include/dexrobot/grcm_ipc.h
/usr/lib/dexrobot/libgrcm_ipc_client.so -> .so.1
/usr/lib/pkgconfig/grcm_ipc_client.pc
/usr/share/doc/dexrobot/system-architecture.md
/usr/share/doc/dexrobot/images/*.png
/usr/share/doc/dexrobot/development-tutorials.md, grcm-ipc-abi.md,
                           device-validation.md, supervisor-and-groups.md
/usr/share/dexrobot/proto/gcm_ipc.proto
/usr/share/dexrobot/systemd/gcm4dexrobot.service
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
`BUILD_DIR`, `BUILD_TYPE`, `GRCM_PREFIX`, `INSTALL_PREFIX`, `UNIT_DIR`.

---

## 15. End-to-end flows

### 15.1 PDO input (slave -> client)

![PDO input flow: EC slave to client](images/pdo-input.png)

### 15.2 PDO output (client -> slave)

![PDO output flow: client to EC slaves](images/pdo-output.png)

### 15.3 SDO

![SDO end-to-end flow](images/sdo-end-to-end.png)

### 15.4 FoE firmware write

```text
client grcm_client_foe_write(data, len)
  -> memfd + mmap, copy image, source=/proc/<pid>/fd/<n>
  -> grcm_foe_request pushed to the group segment
server sdoProc
  -> mmap source read-only, ecx_FOEwrite()
  -> PDO thread moves FoE mailboxes via ecx_mbxhandler
  -> FOEhook -> foe_progress percent
client grcm_client_foe_wait
  -> progress callback, DONE / FAILED
```

Only one FoE transfer per group may be active, and no abort is provided.

### 15.5 Device connect / disconnect

![Device connect and disconnect flows](images/connect-disconnect.png)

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
- FoE firmware data is out-of-band in a client-owned mapping; PDO keeps
  running because the PDO thread continues to drive the cyclic mailbox.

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
- FoE requires `[sdo] cyclic_mailbox=1`, allows one transfer per group, and
  has no abort operation; a client timeout leaves the server transfer running.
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

## 18. Shared logging and startup troubleshooting

`IConnAdapter` constructs one logger. `ECAdapter` accesses `sharedLogger()` and
passes it to `GrcmRegistry`; owned components must reuse that instance rather
than create competing file loggers. Compatibility TX/RX append methods prefix
messages with `[TX]`/`[RX]`, and both level setters adjust the same logger.
The active shared stream uses `log/gcm4dr-tx-<timestamp>.log`; the retained RX
filename template is `gcm4dr-rx-`. Ensure `log/` is writable in the launch working
directory, including when launching through CLion or systemd.

`GrcmRegistry` logs failed `shmget`, `shmat`, `shmctl`, and `shmdt` operations
with key, segment ID, requested size, PID/effective UID and errno. It also logs
live-owner refusal and stale/incompatible registry reclamation. These details
explain the otherwise generic registry `INTERNAL` startup error. Logging obeys
the shared level and requires a successfully opened logger.

Check processes and `ipcs -m` in the host namespace when debugging discovery;
an isolated sandbox may show neither the actual server nor its segments. Do
not remove a registry merely because it is invisible from another namespace.

## Windows builds and native clients

Use Visual Studio 2022 C++ x64 tools, CMake >=3.28, vcpkg Protobuf and an optional
Qt Widgets MSVC x64 kit. From the repository root:

```powershell
cmake -S . -B build/windows -G "Visual Studio 17 2022" -A x64 `
  -DCMAKE_TOOLCHAIN_FILE=C:/path/to/vcpkg/scripts/buildsystems/vcpkg.cmake `
  -DCMAKE_PREFIX_PATH=C:/path/to/Qt/msvc2022_64 -DGCM4DR_BUILD_GUI_TOOLS=ON
cmake --build build/windows --config Release --parallel
ctest --test-dir build/windows -C Release --output-on-failure
```

Outputs are in `build/windows/bin/Release`. CMake finds `protoc` through vcpkg;
Qt deployment copies runtime libraries/plugins when `windeployqt` is available.
Npcap is an external runtime dependency and is never packaged with GCM.
Stop active servers before running tests that use the production registry.

## Multiple interfaces and client discovery

Without `-i`, the master reads the comma-separated `[global] interfaces` list.
Every interface/product pair has an independent shared-memory segment. Enumerate
qualified registry names using `grcm_client_list_groups()`, or open an exact pair:

```cpp
grcm_client_t *client = nullptr;
auto result = grcm_client_open_interface_group(&client, "eth0", "DexHand021Pro");
if (result == GRCM_OK) {
    // Read/write through the public client API.
    grcm_client_close(client);
}
```

Use the full Windows NIC identifier on Windows. Product-only opens succeed only
when unambiguous; `grcm_client_open()` falls back to the first published group
when the legacy fixed-key segment is absent. Protobuf descriptors expose the full
`interface_name`. The registry supports 16 active device groups across all NICs.

Windows services publish global mappings so desktop clients can attach across
sessions. Console mappings are local to their session. Native private layouts
are platform-specific: build clients against the matching native library.
Authenticated local users have service IPC access. Retained client mappings can
prevent recreation on restart; close those clients before restarting the server.

FoE convenience writes use Linux memfd paths or Windows temporary local files.
Low-level Windows FoE sources use absolute drive paths and
`GRCM_FOE_SOURCE_FILE`. Retain asynchronous source files until DONE/FAILED;
client timeout does not abort the device transfer.

For a read-only powered-hardware SDO/mapping check on Windows:

```powershell
python scripts/check-sdo.py --group DexHand021Pro
```

Use a qualified group name when multiple interfaces publish the same product.
Device transfer success requires response status 1, not just IPC result GRCM_OK.
Measure PDO cycle timing and WKC under representative load separately; desktop
OS scheduling and packet capture do not guarantee a hard real-time cycle.


## PDO output secure rules

`utils/PdoOutputLimits.*` shares a bounded JSON-tree validator, interval/branch
semantic analysis and postfix evaluator between the server and GUIs. Preparation
allocates on the mailbox worker; `accepts()` performs bounded evaluation without
allocation in the PDO cycle. `SecureRulesStore.hxx` reads inventory-relative
identity registrations and validates the complete active output schema.

`ECAdapter::applyPdoOutputs()` assembles the full proposed group image from live
outputs plus the selected command slices, evaluates local and cross-slave rules,
then copies the selected outputs only after every check passes. `reloadSecureRules()`
rebuilds the group rule set from one validated snapshot per identity and swaps it
between PDO cycles after checking the complete current group image. Predicates are
bound to slave ID, exact vendor/product/revision identity and mapped object.
Invalid reloads retain active rules. The new control/result APIs are declared in `grcm_ipc.h`; shared-memory
layout 7 requires rebuilding/deploying service and client library together.

`tools/SecureRulesDialog.hxx` is shared by both GUI tools. Tests
`SecureRulesTest` exercise actual service methods without a NIC, while
`SecureRulesGuiTest` checks JSON generation and Explain diagrams offscreen.
Run `ctest --test-dir <build> --output-on-failure`. See the
[design and operational guide](pdo-output-limits-expression-design.md) for grammar,
identity binding, resource limits and activation semantics.
