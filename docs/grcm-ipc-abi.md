# GRCM IPC Public ABI

**Version:** ABI 1, data layout 7
**Audience:** third-party client applications (C, C++, Python, Java, …)

This document defines the language-neutral contract for the shared-memory IPC
used by the GCM4DexRobot EtherCAT server. Third-party applications can use it
directly (map the segment and parse the protobuf descriptor) or link the
provided C ABI library.

---

## 1. Discovery: group registry and per-group segments

Terminology: a **device group** is a **product-wise device** (for example
`DexHand021Pro`, declared by a `[device-<name>]` section), not an individual
EC slave. A product group contains the EC devices/slaves listed in that
section.

The server creates one data segment per active product-wise device group,
plus one small registry segment. The fixed keys are:

| segment | key | derivation |
|---|---|---|
| primary group | `0x6E406BC0` | `FNV-1a32("DexRobotRocks") & 0x7fffffff` |
| registry | `0x580A4C67` | `FNV-1a32("DexRobotRocksRegistry") & 0x7fffffff` |
| other groups | derived | `FNV-1a32("GRCM:group:" + group_name)` |

The first present enabled group keeps the legacy primary key; every other
group has its own key. The registry is a `grcm_registry` (header plus up to
`GRCM_MAX_GROUPS` `grcm_group_info` entries) and is updated under a seqlock
(`write_seq`).

Enumerate and open groups with the C ABI:

```c
grcm_group_info groups[GRCM_MAX_GROUPS];
size_t count = 0;
grcm_client_list_groups(groups, GRCM_MAX_GROUPS, &count);

grcm_client_t *client = NULL;
grcm_client_open_group(&client, "DexHand021Pro");
```

`grcm_client_open()` attaches to the primary fixed key for legacy single-group
clients. Each data segment starts with the public prefix (section 2) and a
descriptor whose `group_name` identifies the group.

A group may disappear between listing and opening; `grcm_client_open_group()`
then returns `GRCM_ERR_NOT_READY`. The server stays resident across link loss
and device reconnects: it removes the group segment and registry entry on
disconnect and recreates them when the device returns. Stale segments left by
a crashed server are reclaimed by the next start.

Topology changes detected while the service is running are applied as a live
update: groups whose members/identity are unchanged keep the same segment and
registry entry; new or changed groups are created and get a bumped registry
`generation`. Clients should watch `generation`/state for the groups they use
and reopen with `grcm_client_open_group()` after a change.

Clients discover a data segment with the standard System V calls:

```c
int shmid = shmget((key_t)key, 0, 0);          /* 0 size = existing segment */
void *base = shmat(shmid, NULL, 0);            /* or SHM_RDONLY */
```

There is no rendezvous file and no control socket.

The data segment starts with the public prefix (section 2). Validate:

- `prefix.magic == 0x4D435247` (bytes `G`,`R`,`C`,`M`, little-endian),
- `prefix.abi_version == 1`,
- `prefix.prefix_size == 32`,
- `prefix.data_layout_version == 7`.

A read-only attach (`SHM_RDONLY`) is valid for clients that only read PDO
inputs and SDO responses; clients that write PDO outputs or SDO requests need a
read-write mapping.

---

## 2. Public prefix (offset 0)

All fields are little-endian. The struct is 32 bytes with natural alignment.

| offset | size | field | meaning |
|---:|---:|---|---|
| 0 | 4 | `magic` | `0x4D435247` |
| 4 | 2 | `abi_version` | `1` |
| 6 | 2 | `prefix_size` | `32` |
| 8 | 8 | `segment_size` | requested segment size |
| 16 | 4 | `descriptor_offset` | `32` |
| 20 | 4 | `descriptor_length` | serialized descriptor length |
| 24 | 4 | `data_layout_version` | `7` |
| 28 | 4 | `reserved` | `0` |

The C definition is in `grcm_ipc.h` (`grcm_shm_prefix`).

A newly created segment has `descriptor_length == 0`. The server publishes the
descriptor and then writes the length with release ordering. Clients should
retry until `descriptor_length > 0` (and `<= 4096`).

---

## 3. Descriptor

At `descriptor_offset` (32) there is a serialized protobuf message
`dexrobot.ipc.SegmentDescriptor` (see `proto/gcm_ipc.proto`, installed as
`/usr/share/dexrobot/proto/gcm_ipc.proto`).

Important fields:

| field | meaning |
|---|---|
| `abi_version` | public ABI version |
| `data_layout_version` | slot/queue layout version |
| `key` | SysV key of this group segment |
| `group_name` | product-wise device group name (e.g. `DexHand021Pro`) |
| `segment_size` | requested segment size |
| `config` | queue depths and payload limits (`IpcConfig`) |
| `pdo_frames_offset`, `pdo_slot_stride` | input PDO ring |
| `pdo_output_offset`, `pdo_output_slot_stride` | client output ring |
| `sdo_requests_offset`, `sdo_slot_stride` | SDO request ring |
| `sdo_responses_offset`, `sdo_response_slot_stride` | SDO response ring |
| `pdo_output_depth` | output ring depth |
| `config.pdo_layout_version` | semantic PDO layout edition |
| `config.sdo_layout_version` | semantic SDO layout edition |
| `config.slave_group_edition` | deployment/group edition identifier |
| `slaves` | per-slave offsets, lengths, actual identity and declared identity |

`slaves[]` describes only the slaves of this group. `slave` is the **global**
SOEM slave index; `input_offset` / `output_offset` are **group-local** offsets
into the compact input/output images; `config.pdo_input_bytes` and
`config.pdo_output_bytes` are the group sizes. The frame `wkc` is bus-wide.
Output `slave_mask` bits remain global (bit 0 = slave 1).

Clients must reject unknown `abi_version` or `data_layout_version` values.

---

## 3.1 Layout editions

Three independent identifiers describe a deployment:

- `data_layout_version` (prefix + descriptor) — the binary slot/queue format.
  It changes when field offsets or strides change.
- `pdo_layout_version` / `sdo_layout_version` (descriptor config) — the
  semantic layout edition of the PDO/SDO data for the device group. Different
  editions may share the same binary format but assign different meanings to
  the payload bytes.
- `slave_group_edition` — a deployment-specific group identifier (for example
  a particular robot/hand configuration).

Each `slaves[]` entry carries the actual EEPROM identity in `vendor_id`,
`product_id` and `revision`, and the declared identity in `esi_vendor_id`,
`esi_product_id`, `esi_revision`, `device_type` and `declared_source`.

Declarations currently come from the device inventory
(`declared_source = "manifest"`) for every slave. The `declared_source =
"esi"` value is reserved for a future revision: the ESI parser and XML files
are retained, but the current server has no path that loads them. Matching
uses the **configured** vendor ID from `devices.ini` exactly; there is no
hardcoded trusted-vendor list or vendor alias.

With `strict_slave_mode = 1` the server requires the configured vendor ID and
ProductCode to agree with a declaration. RevisionNo is recorded (and a
difference is logged) but does not decide the match. With
`strict_slave_mode = 0` a vendor/product match is preferred; otherwise the
SII device name is mapped to the declared type name and `identity_mapped` is
true. In both modes RevisionNo is recorded but does not decide the match.

Each enabled device group's `strict_complete` flag in `devices.ini` decides
whether it must be complete before its segment is published. Groups with
`strict_complete=false` may start partial (`ScanResult::Incomplete`); ready
groups start even while another strict group is still waiting. These policies
are server configuration, not descriptor fields. An identity that cannot be
declared fails startup with `DEV_TYPE_MISMATCH`.

Clients should validate the combination of `data_layout_version`, the
per-protocol layout versions, the group edition and the per-slave identities
before interpreting the payload. Unknown values must be rejected rather than
guessed.

## 4. Queues and slot layouts

There are four rings:

| ring | producer | consumer | depth |
|---|---|---|---|
| input PDO | server | any number of clients | 30 000 (30 s @ 1 kHz) |
| output PDO | any number of clients | server | 1 000 (1 s @ 1 kHz) |
| SDO requests | any number of clients | server | 10 000 |
| SDO responses | server | any number of clients | 10 000 |

Ring offsets and strides come from the descriptor. The slot field offsets below
are retained in data layout version 7. Always use descriptor offsets and strides;
the public C ABI transfer structs are not identical to all on-segment slots.
The protobuf descriptor does not replace native synchronization requirements.

### 4.1 Input PDO frame (1560 bytes)

| offset | size | field |
|---:|---:|---|
| 0 | 8 | `sequence` (seqlock, written last) |
| 8 | 8 | `timestamp_us` |
| 16 | 4 | `wkc` |
| 20 | 2 | `input_length` |
| 22 | 2 | `output_length` |
| 24 | 1024 | `inputs[]` |
| 1048 | 512 | `outputs[]` (what the master sent) |

Slice each slave's data using `SegmentDescriptor.slaves[].input_offset` and
`input_length`.

### 4.2 Output PDO frame (544 bytes)

| offset | size | field |
|---:|---:|---|
| 0 | 8 | `sequence` (seqlock) |
| 8 | 8 | `timestamp_us` |
| 16 | 8 | `slave_mask` (bit 0 = slave 1; 0 = all slaves) |
| 24 | 2 | `output_length` |
| 26 | 2 | `reserved` |
| 28 | 512 | `outputs[]` |

Clients fill the output image at the offsets from `SegmentDescriptor.slaves[]`.
The server merges the selected slaves into its process image before each PDO
send.

### 4.3 SDO request (288 bytes)

| offset | size | field |
|---:|---:|---|
| 0 | 8 | `sequence` |
| 8 | 4 | `status` |
| 12 | 4 | `native_code` |
| 16 | 2 | `slave` |
| 18 | 2 | `index` |
| 20 | 1 | `subindex` |
| 21 | 1 | `read` (0 = write, 1 = read) |
| 22 | 1 | `complete_access` |
| 24 | 2 | `data_length` |
| 26 | 256 | `data[]` |

### 4.4 SDO response (296 bytes)

| offset | size | field |
|---:|---:|---|
| 0 | 8 | `slot_sequence` (seqlock) |
| 8 | 8 | `request_sequence` |
| 16 | 8 | `timestamp_us` |
| 24 | 4 | `status` |
| 28 | 4 | `native_code` |
| 32 | 2 | `slave` |
| 34 | 2 | `index` |
| 36 | 1 | `subindex` |
| 37 | 1 | `read` |
| 38 | 2 | `data_length` |
| 40 | 256 | `data[]` |

### 4.5 FoE control (out-of-band image data)

FoE writes firmware to one EC slave. The image is **not** copied through the
segment: the client creates a memory-mapped source and the server maps it
read-only.

- Preferred source: a Linux `memfd`, addressed as
  `/proc/<client-pid>/fd/<fd>` (`GRCM_FOE_SOURCE_MEMFD`).
- Alternative source: a POSIX shared-memory object under `/dev/shm/`
  (`GRCM_FOE_SOURCE_FILE`). `/tmp` is intentionally not accepted because the
  installed service runs with `PrivateTmp=yes`.

`grcm_foe_request` carries `slave`, `password`, `filename`, `data_offset`,
`data_length`, `source_kind` and `source_path`. `grcm_foe_progress` reports the
request sequence, state (`FREE`, `QUEUED`, `RUNNING`, `DONE`, `FAILED`),
percent, bytes done, a status/native code and a short detail string.

Rules:

- Exactly one FoE request per device group may be queued or running. A second
  request returns `GRCM_ERR_QUEUE`.
- The server rejects images larger than `GRCM_MAX_FOE_IMAGE_BYTES` (16 MiB).
- FoE requires the cyclic mailbox transport (`[sdo] cyclic_mailbox=1`, the
  default); the PDO thread keeps driving process data while the transfer runs.
- There is no abort operation. A client timeout stops waiting but does not
  cancel the server-side transfer.
- The progress callback is advisory; poll `grcm_client_foe_poll()` or wait with
  `grcm_client_foe_wait()` for the terminal state.

The segment's `SegmentDescriptor` advertises `foe_supported` and
`foe_max_image_bytes`; the segment data layout version for this ABI is 7.

---

## 5. Ring algorithms

### 5.1 Single-producer / multi-reader rings

Used by input PDO and SDO responses.

```
slot = base + offset + (sequence % depth) * stride

producer:
    slot.sequence = UINT64_MAX          // invalidate
    write payload
    slot.sequence = sequence            // release
    write_seq = sequence + 1            // release

reader (own cursor):
    head = write_seq                    // acquire
    if cursor >= head: no data
    if head - cursor > depth: cursor = head - depth
    s1 = slot(cursor).sequence
    if s1 != cursor: skip/retry
    copy slot
    s2 = slot(cursor).sequence
    if s1 != s2: retry
    cursor++
```

### 5.2 Multi-producer / single-consumer rings

Used by output PDO and SDO requests.

Producers serialize with a process-shared robust mutex stored in the segment
(PTHREAD_PROCESS_SHARED + PTHREAD_MUTEX_ROBUST). The consumer never takes that
mutex; it only reads the atomic `head`.

```
producer:
    lock robust mutex
    seq = head
    slot(seq).sequence = UINT64_MAX
    write payload
    slot(seq).sequence = seq            // release
    head = seq + 1                      // release
    unlock

consumer (single):
    head = write_seq/head               // acquire
    tail = tail                         // acquire
    while tail < head:
        if head - tail > depth: tail = head - depth
        s1 = slot(tail).sequence
        if s1 != tail: tail++; continue
        copy slot
        s2 = slot(tail).sequence
        if s1 != s2: continue
        tail++
        tail_store = tail               // release
```

For output PDO the server drains pending frames (bounded per cycle) and applies
each frame's `slave_mask`; latest commands win for the same slave. For SDO
requests the server processes one request at a time and marks it complete.

---

## 6. C ABI library

Installed header: `/usr/include/dexrobot/grcm_ipc.h`
Installed library: `/usr/lib/dexrobot/libgrcm_ipc_client.so`
pkg-config: `/usr/lib/pkgconfig/grcm_ipc_client.pc`

Example:

```c
#include <grcm_ipc.h>

/* Enumerate active device groups (optional). */
grcm_group_info groups[GRCM_MAX_GROUPS];
size_t group_count = 0;
grcm_client_list_groups(groups, GRCM_MAX_GROUPS, &group_count);

grcm_client_t *client = NULL;

/* Preferred for multi-group deployments: */
if (grcm_client_open_group(&client, "DexHand021Pro") != GRCM_OK)
    return 1;

/* Legacy single-group form: grcm_client_open(&client); */

uint8_t *descriptor = NULL;
size_t descriptor_size = 0;
if (grcm_client_get_descriptor(client, &descriptor, &descriptor_size) == GRCM_OK)
{
    /* parse descriptor with your protobuf runtime */
    grcm_client_free(descriptor);
}

grcm_pdo_frame frame;
uint64_t cursor = 0;
while (grcm_client_pdo_next(client, &cursor, &frame) == GRCM_OK)
{
    /* frame.inputs[0..input_length) */
}

grcm_pdo_output command = {0};
command.slave_mask = 1;          /* slave 1 */
command.output_length = 16;
/* fill command.outputs at the slave's output_offset */
grcm_client_pdo_write(client, &command);

grcm_sdo_request read = {0};
read.slave = 1; read.index = 0x1000; read.read = 1;

grcm_sdo_response result = {0};
if (grcm_client_sdo_transfer(client, &read, &result, 5000) == GRCM_OK)
{
    /* result.status, result.data[0..data_length) */
}

grcm_client_close(client);
```

SDO is **synchronous and non-real-time**: `grcm_client_sdo_transfer()` enqueues
one request and blocks until the server has received the slave's response (or
the timeout expires). There is no concurrent SDO read/write. The server paces
the mailbox through the PDO thread, so one request may span several PDO cycles;
use a client timeout of at least 50 ms (100 ms recommended). Segmented objects
up to `GRCM_MAX_SDO_DATA_BYTES` are supported and are sliced across cycles.

### FoE write

```c
/* One line per percent change. */
static void on_progress(const grcm_foe_progress *p, void *user)
{
    (void)user;
    if (p->state == GRCM_FOE_STATE_RUNNING)
        printf("firmware %u%%\n", p->percent);
}

uint8_t *image = /* firmware bytes */;
size_t image_size = /* ... */;
grcm_foe_progress foe_result = {0};

if (grcm_client_foe_write(client, 1, 0xDE021E, "firmware.bin",
                          image, image_size, 30000,
                          on_progress, NULL, &foe_result) != GRCM_OK)
{
    fprintf(stderr, "FoE failed: %s (native=%d)\n",
            foe_result.detail, foe_result.native_code);
}
```

`grcm_client_foe_write()` creates a memfd, maps it, copies the image, and
submits a request whose source is `/proc/<client-pid>/fd/<fd>`. The server
maps the same object read-only. For a caller-owned `/dev/shm` mapping use
`grcm_client_foe_write_path()` with a filled `grcm_foe_request`; for explicit
submit/poll control use `grcm_client_foe_push()`, `grcm_client_foe_poll()` and
`grcm_client_foe_wait()`.

### ESI XML from the IO map

```c
/* Writes one XML file per unique EC-slave type in the group. */
size_t files = 0;
if (grcm_client_export_esi_xml(client, "/tmp/esi-export", &files) != GRCM_OK)
{
    /* failed */
}

/* One slave's XML as a malloc'ed, NUL-terminated string. */
char *xml = NULL;
size_t size = 0;
if (grcm_client_export_slave_esi_xml(client, 1, &xml, &size) == GRCM_OK)
{
    fwrite(xml, 1, size, stdout);
    grcm_client_free(xml);
}
```

The exporter uses the runtime `SegmentDescriptor` (slave identity plus
input/output offsets and lengths) and synthesizes `<Sm>`, `<RxPdo>` and
`<TxPdo>` entries. It does **not** recover the vendor's original ESI; the
generated file is explicitly marked as an IO-map description. Deduplication is
by vendor/product/revision, and the largest observed slices are used for
instances of the same type.

The library handles all ring algorithms and the process-shared mutex; using it
is strongly recommended over reimplementing the memory model.

---

## 7. Install layout

```
/usr/bin/gcm4dexrobot
/usr/bin/GRCMShmInfo
/usr/bin/gcm4dr-config-gui          # optional Qt tool
/usr/bin/gcm-cli-console-gui        # optional Qt tool
/usr/include/dexrobot/grcm_ipc.h
/usr/lib/dexrobot/libgrcm_ipc_client.so*
/usr/lib/pkgconfig/grcm_ipc_client.pc
/usr/share/doc/dexrobot/grcm-ipc-abi.md
/usr/share/dexrobot/proto/gcm_ipc.proto
/usr/share/dexrobot/systemd/gcm4dexrobot.service
/etc/systemd/system/gcm4dexrobot.service
/etc/dexrobot/gcm4dr.ini        # server-side sizing; clients do not need it
/etc/dexrobot/gcm4dr.ini.example
```

`/usr/lib/dexrobot` is not in the default dynamic-loader path; add it to
`/etc/ld.so.conf.d/` (then run `ldconfig`) or link clients with an rpath.

---

## 8. Versioning

- `abi_version` in the prefix covers the prefix layout.
- `data_layout_version` covers slot/queue layout and the FoE control block.
  The current value is **6**.
- `SegmentDescriptor.foe_supported` / `foe_max_image_bytes` tell clients
  whether FoE writes are available; `grcm_client_foe_supported()` is the
  convenient check.
- The protobuf package is versioned by the installed `.proto`; unknown fields
  are preserved per protobuf rules.
- Clients must refuse unknown versions rather than misinterpret data.

## 9. Security

Authorization is a separate protocol-layer concern; the segment itself is
currently mode `0666`. Do not treat possession of the key as authorization.

For FoE, the server validates the source path and only accepts a memfd path
under `/proc/<pid>/fd/` or a POSIX shm object under `/dev/shm/`. It maps the
source read-only, checks the requested range against the file size, and does
not write to client memory. Any client that can already write the group
segment can request a firmware write, so treat segment access as privileged.

## Client examples and semantic schemas

[Python/Java examples](../examples/grcm_cli/README.md) use generated protobuf
bindings for the descriptor and the C client library for queue synchronization.
Do not treat PDO/SDO payloads as serialized protobuf messages.

The GUI's [JSON device schema](tools/client/device-schema-convention.md) is a
separate semantic description for one slave. It labels PDO objects and describes
SDO entries; it neither changes this ABI nor remaps the slave. Group offsets
remain descriptor-driven, and active CoE mappings determine PDO field placement.


## PDO secure rules and command completion (layout 7)

The service descriptor now includes `device_inventory_path` (field 21), the
absolute effective devices.ini path. Secure rule JSON files live in its sibling
`secure-rules/` directory. The default inventory remains `/etc/dexrobot/devices.ini`.

Use `grcm_client_pdo_write_tracked()` to obtain a nonzero command token and
`grcm_client_pdo_write_result()` to query completion. `status` is 0 pending,
1 accepted, 2 rejected or 3 expired. A rejection includes `slave`, zero-based
`rule` (UINT32_MAX for an invalid image/mask), `rules_version`, and a snapshot of
the proposed group bytes (`output_length`, `outputs`). There are 256 result slots.
An overwritten command or expired completion is never reported as accepted.
The original `grcm_client_pdo_write()` reports enqueue status only.

`grcm_client_secure_rules_reload(client, slave, &sequence)` requests an explicit
reload for that identity within the attached interface/product group. Use
`grcm_client_secure_rules_status()` to read sequence, active_version, slave,
detail and state: 0 idle, 1 queued, 2 compiling, 3 applied, 4 failed. Only one
request can be queued/running per group. Status persists until the next request.
Failed reloads leave the active version and all active rules unchanged.

These control/result records use library-managed synchronization in the private
header. Use the public library APIs rather than reconstructing their offsets.
PDO ring slot layouts are unchanged; the larger header changes ring offsets,
which must still come from SegmentDescriptor. Version-6 clients must update the
library; deploy service, client library and GUIs together and restart once to
create version-7 segments. Rule changes after that use live Apply.

See [PDO secure-rules design](pdo-output-limits-expression-design.md) for complete
expression semantics and failure behavior.
