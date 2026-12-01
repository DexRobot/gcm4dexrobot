# GCM4DexRobot System Architecture

## Abstract

**Date:** 2026\-11\-09 (updated 2026\-11\-24)
**Scope:** End\-to\-end architecture of the GCM EtherCAT master: process/thread
model, module responsibilities, EtherCAT master, per\-device\-group shared
memory, registry/discovery, configuration, tools, tests, and deployment\.

## **Revision  History**

|**Revision**|**Date**|**Abstract**|Authors|
|---|---|---|---|
|V1\.0|2026\-11\-09|Draft, brief summary, introduction of SOEM, idea of how GCM4DR works\.|Zuo, Ruoyu|
|V1\.1|2026\-11\-23|Shared memory, IPC protocol, slave scan and handshake policy, client application handshake policy\.|Zuo, Ruoyu|
|V1\.2|2026\-11\-24|Product\-wise device terminology; exact `devices.ini` identity matching against every scanned slave, with no trusted\-vendor list or vendor aliases; diagrams rendered as PNG\.|Zuo, Ruoyu|
|V1\.3|2026\-11\-26|FoE firmware write path: group control slot plus client\-created mmap/memfd image source, cyclic\-mailbox transfer, progress and completion\.|Zuo, Ruoyu|

---

## **What the GCM server is**

**Generic \(EtherCAT\) Communication Master for DexRobot \(GCM4DR\)** is an opened source **resident EtherCAT master** for DexRobot products\. It provides extensible and compatible connection and communication capabilities to EtherCAT devices through public device\-handshake conventions and IPC protocols\. Identity and completeness are declared in `devices.ini`; ESI XML loading is currently disabled\. DexRobot's products like DexHand021\-Pro support it already, and its subsequent versions and products will be as well\.

Fundamentally, GCM4DR uses **SOEM **as EtherCAT master, and runs as a service on OS, provides read/write abilities of **PDO/SDO/FOE** channels to client applications\. PDO/SDO control and responses use **System\-V shared\-memory**; FoE firmware images use a **client\-created mmap** (memfd or `/dev/shm`) so large images do not pass through the segment\. It is capable of:

- owns one EtherCAT interface and its process image\(through SOEM\);

- scans/validates the slaves chain and brings it to OPERATIONAL;

- creates one **shared\-memory segment per active product group**;

- publishes PDO input frames and consumes PDO output commands through those segments;

- executes SDO transfers requested through the segments;

- executes FoE firmware writes from a client\-created mmap while PDO continues;

- stays alive across link loss / device reconnect and applies topology changes as a live update\.

![System context: client applications, System V shared memory, GCM4DexRobot server and the EtherCAT slave chain](images/system-context.png)

For client applications to connect, there is no network control socket; discovery is by appointed System V keys and a shared group registry\.

---

## **Module map**

### Module dependency view

![Module dependency view](images/module-map.png)

---

## Process and thread model

### Threads

|Thread|Owner|Responsibility|
|---|---|---|
|main|`GCMServerMain`|CLI, capability check, interface probe, `start()`, `listen(true)`, signal loop, `close()`|
|supervisor|`ECAdapter::supervisorProc`<br>|sole owner of bus reconfiguration: scan, validate, map, OP/SAFE\-OP, group creation/destruction, live update, health monitoring|
|PDO|`ECAdapter::pdoSyncProc`|one EtherCAT cycle: apply outputs, send/receive process data, pace cyclic mailboxes, publish per\-group frames, DC trim|
|SDO/FoE \(one per group\)|`ECAdapter::sdoProc`|consumes that group's SDO and FoE requests, executes CoE/FoE transfers through the PDO\-driven mailbox, publishes responses/progress|
|signal handler|`GCMServerMain`|sets `volatile sig_atomic_t`; no locks/allocation|

![Process and thread model](images/thread-model.png)

Important invariants:

- Only the supervisor calls `ecx_config_init`, `ecx_config_map_group`, `ecx_writestate`,  `cx_close`, and group create/destroy\.

- The PDO thread is the only thread issuing cyclic process data and the only thread driving `ecx_mbxhandler` in cyclic\-mailbox mode\.

- SDO/FoE threads never touch the port in cyclic mode\. They only wait on a mailbox queue\. The `BusMutex` \(priority\-inheritance\) exists for blocking SDO fallback; FoE rejects the blocking path so a long write cannot stall PDO\.

- The supervisor stops/joins PDO and SDO/FoE threads before modifying group resources\.

### Startup and shutdown sequence

![Startup and shutdown sequence](images/startup-shutdown.png)

A missing or unreadable main config prints a prominent reminder and exits\.
A missing/invalid/empty `devices.ini` under strict mode also exits\.

---

## Slave Supervisor State Machine

![Supervisor state machine](images/supervisor-state-machine.png)

### Scan results \(`ECAdapter::ScanResult`\)

|Result|Meaning|Supervisor action|
|---|---|---|
|`NoSlaves`|no slaves detected|wait \~100 ms and rescan|
|`Waiting`<br>|no group is ready; at least one `strict_complete` group is incomplete|wait and rescan|
|`Incomplete`|some groups are ready, some are missing/partial|publish ready groups<br>|
|`Ready`|all enabled groups complete|initialize normally|
|`Fatal`<br>|identity declaration/configuration mismatch|report, keep scanning|

### Validation and group readiness

`deviceValidation()` performs:

1. **Identity** for every scanned slave (there is no hardcoded trusted\-vendor
   list and no vendor\-alias table):

    - `strict_slave_mode=1`: the configured vendor ID \+ ProductCode in `devices.ini` must match the actual EEPROM identity exactly; revision is recorded and a difference is logged, but it does not decide the match;

    - `strict_slave_mode=0`: vendor/product first, then SII\-name mapping;

    - strict failure → error report \(`DEV_TYPE_MISMATCH`\) and no resource allocation\.

    Any vendor ID is accepted once it is declared in `devices.ini`; an undeclared slave fails strict validation\.

2. **Completeness per enabled ****`[device-<name>]`**** group**:

    - `strict_complete=true`: group is not published until all declared slaves are present;

    - `strict_complete=false`: a group with at least one present slave may start;  `ScanResult::Incomplete`;

    - groups are independent: a ready group starts while a strict incomplete group waits; it is added later by live update\.

`matchGroupSlaves()` is shared by validation and `buildGroups()` so the decision and the published membership cannot diverge\.

### Live topology update

On a BRD slave\-count change while active, `liveUpdateGroups()`:

1. pauses PDO and stops per\-group SDO workers;

2. re\-runs `ecx_config_init` and `deviceValidation`;

3. re\-maps the process image \(`ecx_config_map_group`\);

4. rebuilds group membership and keeps the previous primary group's fixed key;

5. **reuses** a group's segment/descriptor/images when members, offsets, sizes and the identity signature are unchanged;

6. closes removed/changed segments before creating new ones \(avoids key collisions\), creates new groups;

7. re\-enters SAFE\-OP/OP, publishes only new/changed registry entries, restarts SDO workers, resumes PDO\.

A failed live update falls back to full teardown/rescan\. Bus health loss without a topology change also triggers teardown/rescan\.

---

## EtherCAT master module \(`gecm/`\)

### PDO cycle

![PDO cycle](images/pdo-cycle.png)

### SDO path

![SDO path](images/sdo-path.png)

Cyclic mode is the normal path: the mailbox is moved in bounded steps\(one datagram per cycle by default, guarded before the next PDO send\), so SDO cannot delay PDO\. Segmented transfers are sliced across cycles\.

### FoE path

FoE firmware writes use the same per\-group mailbox worker and cyclic mailbox transport:

```text
client: memfd + mmap -> write image -> /proc/<pid>/fd/<n>
  -> FoE control slot in the group segment
server: sdoProc -> mmap source read\-only -> ecx_FOEwrite()
  -> PDO thread drives ecx_mbxhandler()
  -> FOEhook -> progress in the segment
  -> DONE / FAILED
client: grcm_client_foe_wait() -> progress callback
```

The image is not stored in the segment\. The server accepts a client memfd or a `/dev/shm` object, maps it read\-only, checks the range and size cap \(16 MiB by default\), and writes it to one slave\. One FoE transfer per group is allowed and transfers are serialized globally because SOEM has one `FOEhook` per context\. FoE requires the cyclic mailbox transport and has no abort\.

---

## IPC data plane \(`server/GCMServerRWMem`\)

### One segment per device group

Each active enabled group has its own System V segment\. The segment layout is:

![Shared-memory segment layout](images/segment-layout.png)

The descriptor contains queue offsets/strides/depths, payload limits, layout edition identifiers, `group_name`, FoE capability \(`foe_supported`, `foe_max_image_bytes`\), and per\-slave layouts\(`slave`, group\-local offsets/lengths, actual identity, declared identity, `declared_source`, `identity_mapped`\)\. The private header also holds the single FoE request/progress control block; the firmware bytes remain in the client\-owned mapping\.

### Rings and concurrency

|Ring|Producer|Consumer|Concurrency|
|---|---|---|---|
|input PDO|server PDO thread|any clients|seqlock \(`sequence` written last\)|
|output PDO|any clients|server PDO thread|process\-shared mutex \+ ring|
|SDO request|any clients|per\-group SDO thread|process\-shared mutex \+ ring|
|SDO response|per\-group SDO thread|any clients|seqlock \(`slotSequence` last\)|

Depths are runtime\-configured \(`[ipc]`\) within compile\-time caps\. Slot strides are compile\-time maxima \(Option A\), so payload limits are logical, not memory\-shrinking; Each group segment uses the configured depths \(default
≈53 MB per group at 30 000 PDO slots\)\.

### Lifecycle / stale handling

- owner creation: `shmget(IPC_CREAT|IPC_EXCL)`; stale segments from dead owners are reclaimed; a live owner blocks creation\.

- `close()` detaches and removes the segment when owned\.

- `reclaimStaleSegments()` sweeps `/proc/sysvipc/shm` at startup and removes dead\-owner GRCM segments, including unreferenced keys after config changes\.

---

## Discovery and group registry

### Shared\-memory keys

|Segment|Key|
|---|---|
|primary group data segment|`0x6E406BC0` \(`FNV-1a("DexRobotRocks") & 0x7fffffff`\)|
|group registry|`0x580A4C67` \(`FNV-1a("DexRobotRocksRegistry") & 0x7fffffff`\)|
|other group data segments|`FNV-1a("GRCM:group:" + name) & 0x7fffffff`|

The first present enabled group keeps the legacy primary key across live
updates \(`preferredPrimaryGroup`\)\.

### Registry layout

![Group registry layout](images/registry-layout.png)

Server writes are protected by a seqlock \(`write_seq` odd during update\);
clients snapshot and retry\. The registry is created by `start()`, updated as
groups activate/deactivate, and removed by `close()`\.

### Client discovery flow

![Client discovery flow](images/client-discovery.png)

`grcm_client_open()` remains for legacy single\-group clients: it attaches to
the primary fixed key\. A group recreated by live update gets a bumped registry
`generation`; unchanged groups keep their segment and cursors\.

---

## Public C ABI \(`include/grcm_ipc.h` \+ `GrcmIpcClient.cxx`\)

### API groups

|Group|Functions|
|---|---|
|open/discovery|`grcm_client_open`, `grcm_client_list_groups`, `grcm_client_open_group`, `grcm_client_close`|
|descriptor|`grcm_client_get_descriptor`, `grcm_client_free`|
|PDO|`grcm_client_pdo_next`, `grcm_client_pdo_latest`, `grcm_client_pdo_write`|
|SDO|`grcm_client_sdo_transfer`, `grcm_client_sdo_push`, `grcm_client_sdo_next`, `grcm_client_sdo_status`|

`grcm_sdo_request`/`grcm_sdo_response`, `grcm_pdo_frame`,
`grcm_pdo_output`, `grcm_group_info`, and `grcm_registry` are fixed\-layout
public types\. Payload caps: 1024 input bytes, 512 output bytes, 256 SDO data
bytes, 16 slaves per group, 16 groups\.

### Semantics

- PDO input: per\-client cursor \(`pdo_next`\) or latest frame \(`pdo_latest`\);
sequence\-based seqlock tolerates overwrite\.

- PDO output: enqueue a frame with `slave_mask` \(bit 0 = slave 1; zero = all\);
the PDO thread applies it at its next cycle\.

- SDO: one in\-flight transfer per client handle; `sdo_transfer` blocks until
the response or timeout\. Cycle\-sliced in cyclic mode; use timeout ≥ 50 ms
\(100 ms recommended\)\. Segmented objects up to 256 bytes are supported\.

- A client already attached to a torn\-down group keeps its mapping; use the
registry generation/state to decide when to reopen\.

---

## Configuration

### `/etc/dexrobot/gcm4dr.ini` — mandatory

```Plaintext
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

- The file is **required**: a missing/unreadable file prints a prominent reminder and the server exits\.

- `strict_slave_mode` defaults to `1` when the key is absent\. In strict mode the manifest is required, must parse, and must contain an enabled group\.

- `[ipc]` depths/limits are validated against compile\-time caps\.

- `[sdo]` controls PDO\-thread mailbox pacing and timeouts\.

- `[esi]` is reserved for future ESI support; bundled XML files were removed and ESI is not loaded today\.

### `/etc/dexrobot/devices.ini` — device inventory

```Plaintext
[device-<product>]
enable          = true|false        # active device type
strict_complete = true|false        # per-product completeness (default false)
name            = <optional display name>
slave0          = vendor|product|revision|count|SII-name
slave1          = ...
```

- Each section is one device group/product\.

- Identity matching: strict configured vendor ID \+ ProductCode, compared exactly with every scanned slave; non\-strict vendor/product, then SII\-name mapping\. Revision is recorded, not matched\.

- `strict_complete=true`: publish only when all declared slaves are present\.

- `strict_complete=false`: partial group may start \(`ScanResult::Incomplete`\)\.

- Disabled groups are not published but remain usable as identity declarations\.

### Configuration flow

![Configuration flow](images/configuration-flow.png)

---

## Utility modules \(`utils/`\)

|Module|Role|
|---|---|
|`IniConfig`|minimal INI reader: sections, `key=value`, comments, uint/bool/string getters, file\-order section list|
|`DeviceManifest`|parses `devices.ini` into `DeviceGroup`/`DeviceSlaveSpec`; validates names, counts, booleans, duplicate groups|
|`EsiCatalog`|ESI XML parser \(`Vendor/Id`, `Device/Type ProductCode/RevisionNo`, exact/name mapping\); **retained, not called**|
|`Logger`|rotating shared adapter log, direction tags, levels, mutex/CV|
|`DateTimeUtils`|timestamp and log\-file naming helpers|

`common/cpu_utils.hxx` provides `cpuRelax()` for the PDO busy\-wait\.
`common/typedefs.hxx` defines stable error codes, fault domains, stages and`ErrorInfo`\. `gecm/ectypes.hxx` defines `EcSlaveInfo`\.

---

## Connectivity module \(`connectivity/`\)

|Component|Role|
|---|---|
|`IConnAdapter`|abstract adapter lifecycle \(`start`, `close`, `listen`, `isListening`\), state, bounded error deque, shared logger plumbing; factory `createInstance()`|
|`ConnInterfaceContainer`|enumerates SOEM adapters, local `InterfaceProbe` \(exists/link/loopback/wireless/raw socket\), selects first usable interface|
|`InterfaceProbe`|capability result; `usable()` / `pluggedIn()`|
|`ECAdapter`|the only current concrete adapter \(`AdapterType::EtherCAT`\)|

The probe sends no EtherCAT frames; `-t/--test` uses it standalone and exits\.

---

## Main program \(`server/GCMServerMain.cxx`\)

Responsibilities:

1. parse `-i/--interface`, `-t/--test`, `--ipc-config`, `-h/--help`;

2. ensure `CAP_NET_RAW`/`CAP_NET_ADMIN` \(or root\), re\-exec after `setcap`;

3. probe/select an interface \(or auto\-select the first usable\);

4. create the adapter, pass `--ipc-config`, install the signal stop flag;

5. `start()` \(returns after supervisor launch\), `listen(true)`;

6. busy\-wait for SIGINT/SIGTERM, print `Running......` every 2 s;

7. `close()` and exit\.

---

## End\-to\-end flows

### PDO input \(slave \-\> client\)

![PDO input flow: EC slave to client](images/pdo-input.png)

### PDO output \(client \-\> slave\)

![PDO output flow: client to EC slaves](images/pdo-output.png)

### SDO

![SDO end-to-end flow](images/sdo-end-to-end.png)

### Device connect / disconnect

![Device connect and disconnect flows](images/connect-disconnect.png)

---

## Guarantees, limits, and design decisions

**Guarantees**

- The PDO thread is the sole normal bus user; SDO is cycle\-sliced and cannot
add an unbounded bus hold\.

- One independent shared\-memory segment per active device group\.

- Clear discovery via registry \+ fixed keys; legacy primary key preserved\.

- Strict identity by default; the server refuses to start without a loadable
declaration source unless `strict_slave_mode=0` is explicitly configured\.

- No hardcoded vendor list or alias: trust comes only from the declarations in
`devices.ini`\. Any declared vendor/product is accepted; an undeclared slave
fails strict validation\.

- Resource rollback on validation/initialization failure, disconnect, and
shutdown; stale dead\-owner segments are reclaimed\.

- FoE firmware images stay out of the segment in a client\-owned memfd or
`/dev/shm` mapping; the PDO thread keeps running while FoE uses the cyclic
mailbox\.

**Known limits / deferred work**

- One runtime segment per group name; multiple physical units of the same product \(DexHand021Pro, DexOn, \.\.\.\) share that product's group/segment for now\. Identification inside PDO data lets clients distinguish units; per\-instance segments remain a pending enhancement for every product\.

- Slot strides are compile\-time maxima, so each group segment uses the configured depths \(≈53 MB/group at defaults\)\. Dynamic strides are deferred\.

- Live update pauses PDO during reconfiguration; It is not an uninterrupted OPERATIONAL insertion\.

- ESI XML loading is disabled and retained for a future revision\.

- FoE requires the cyclic mailbox transport, allows one transfer per device
group, and has no abort\. A client timeout stops waiting but not the server
transfer\.

- A changed group's clients should reopen after a registry generation bump; Unchanged groups keep their segment/cursors\.

---

*Diagrams: `docs/images/*.png`, regenerated with `python3 generate_diagrams.py` \(Pillow\)\.*




## Client tooling and diagnostics (updated 2026-12-01)

`GCMCliConsoleGUI` displays schema-driven PDO input/output tables side by side,
initially 30%/70%, with adjustable columns and horizontal scrolling. Slave nodes
support filtering and Ctrl/Shift multiple selection; only the first is selected
initially. Load Schema buttons validate JSON per slave against exact identity
and discovered PDO mapping before applying labels and descriptions. See the
[JSON convention](tools/client/device-schema-convention.md) and
[development tutorial](development-tutorials.md#132-developing-and-using-client-schemas).

Input Meaning and output Comment are schema-derived. SDO descriptions follow
the selected slave/index/subindex. Read CoE info uses readable, non-deprecated
SDO entries from the loaded schema; no fixed diagnostic list remains. Mapping
discovery through 0x1C12/0x1C13 runs independently. Cached readbacks are scoped to
slaves; selection changes display the relevant cache, not a new device read.
Mapping windows open on demand; generated ESI preview is a floatable searchable
dock. Generated XML is not a vendor semantic dictionary, and JSON loading does
not enable server-side ESI import.

Output sends are restricted by visible PDO selection and any explicit mask.
Reset only zeros the editor. The removed PDF test page must not be used to infer
or replace an active mapping. See [language examples](../examples/grcm_cli/README.md)
for protobuf descriptor parsing with synchronized public C ABI access.

One logger instance is owned by IConnAdapter and shared with ECAdapter and its
registry. Direction-tagged messages go to `log/gcm4dr-tx-<timestamp>.log`.
GrcmRegistry logs syscall/errno, key, segment ID, size and process identity for
startup failures. Both compatibility log-level setters affect the shared level.
