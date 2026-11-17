# GRCM IPC Public ABI

**Version:** ABI 1, data layout 5
**Audience:** third-party client applications (C, C++, Python, Java, …)

This document defines the language-neutral contract for the shared-memory IPC
used by the GCM4DexRobot EtherCAT server. Third-party applications can use it
directly (map the segment and parse the protobuf descriptor) or link the
provided C ABI library.

---

## 1. Discovery: fixed System V key

The server creates one System V shared-memory segment with a fixed key:

```
key = 0x6E406BC0
```

It is derived from the string `"DexRobotRocks"`:

```
FNV-1a32("DexRobotRocks") & 0x7fffffff = 0x6E406BC0
```

Clients discover the segment with the standard System V calls:

```c
int shmid = shmget((key_t)0x6E406BC0, 0, 0);   // 0 size = existing segment
void *base = shmat(shmid, NULL, 0);            // or SHM_RDONLY for read-only use
```

There is no rendezvous file and no control socket.

The segment starts with the public prefix (section 2). Validate:

- `prefix.magic == 0x4D435247` (bytes `G`,`R`,`C`,`M`, little-endian),
- `prefix.abi_version == 1`,
- `prefix.prefix_size == 32`,
- `prefix.data_layout_version == 4`.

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
| 24 | 4 | `data_layout_version` | `4` |
| 28 | 4 | `reserved` | `0` |

The C definition is in `grcm_ipc.h` (`grcm_shm_prefix`).

A newly created segment has `descriptor_length == 0`. The server publishes the
descriptor and then writes the length with release ordering. Clients should
retry until `descriptor_length > 0` (and `<= 4096`).

---

## 3. Descriptor

At `descriptor_offset` (32) there is a serialized protobuf message
`dexrobot.ipc.SegmentDescriptor` (see `proto/gcm_ipc.proto`, installed as
`/usr/local/dexrobot/proto/gcm_ipc.proto`).

Important fields:

| field | meaning |
|---|---|
| `abi_version` | public ABI version |
| `data_layout_version` | slot/queue layout version |
| `key` | fixed SysV key |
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
| `slaves` | per-slave offsets, lengths, vendor/product/revision and ESI identity |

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

Each `slaves[]` entry also carries the EtherCAT `vendor_id`, `product_id` and
`revision` of that slave (its actual EEPROM identity). For DexRobot slaves
(vendor `1`) the server maps that identity to a `<Device><Type ...>` entry in
the vendor's ESI XML:

- an exact match on vendor id, ProductCode and RevisionNo wins;
- otherwise the slave's SII device name is mapped to the `<Type>` text; when
  several ESI editions share the name, the one agreeing on the most numeric
  fields is chosen.

The declared identity is published as `esi_vendor_id`, `esi_product_id`,
`esi_revision` and `device_type`; `identity_mapped` is true when the name-based
mapping was used. These fields are zero/empty when no ESI was available (the
server then only warns unless `[esi] required = 1`). If an ESI is loaded and
neither an exact nor a name-based match exists, startup fails with
`DEV_TYPE_MISMATCH`.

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
are part of data layout version 4.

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

Installed header: `/usr/local/dexrobot/include/grcm_ipc.h`
Installed library: `/usr/local/dexrobot/lib/libgrcm_ipc_client.so`
pkg-config: `/usr/local/dexrobot/lib/pkgconfig/grcm_ipc_client.pc`

Example:

```c
#include <grcm_ipc.h>

grcm_client_t *client = NULL;
if (grcm_client_open(&client) != GRCM_OK)
    return 1;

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

The library handles all ring algorithms and the process-shared mutex; using it
is strongly recommended over reimplementing the memory model.

---

## 7. Install layout

```
/usr/local/dexrobot/
  bin/gcm4dexrobot
  bin/GRCMShmInfo
  doc/grcm-ipc-abi.md
  include/grcm_ipc.h
  lib/libgrcm_ipc_client.so*
  lib/pkgconfig/grcm_ipc_client.pc
  proto/gcm_ipc.proto
  systemd/gcm4dexrobot.service
/etc/systemd/system/gcm4dexrobot.service
/etc/dexrobot/gcm4dr.ini        # server-side sizing; clients do not need it
/etc/dexrobot/gcm4dr.ini.example
```

---

## 8. Versioning

- `abi_version` in the prefix covers the prefix layout.
- `data_layout_version` covers slot/queue layout.
- The protobuf package is versioned by the installed `.proto`; unknown fields
  are preserved per protobuf rules.
- Clients must refuse unknown versions rather than misinterpret data.

## 9. Security

Authorization is a separate protocol-layer concern; the segment itself is
currently mode `0666`. Do not treat possession of the key as authorization.
