# IPC Protocol Layer: Adaptive Queue Sizing and Protobuf Evaluation

**Date:** 2026-11-11
**Status:** Implemented public contract: fixed-key discovery, public manifest
prefix, protobuf descriptor, C ABI client library, client output PDO ring, and
runtime layout Option A (W0–W5: `config/gcm4dr.ini` installed to
`/etc/dexrobot/gcm4dr.ini`). Dynamic slot strides (Option B) and W6 remain pending; W7 core matrix is done
(see the runtime status document). See `docs/grcm-ipc-abi.md` and `docs/runtime-layout-status.md`.
**Scope:** Runtime-configurable shared-memory queue depths/entry sizes, and
whether Google Protobuf is a suitable protocol layer.

---

## 1. Goal

(Historical note: the layout is now runtime-configurable via
`/etc/dexrobot/gcm4dr.ini`; see `docs/runtime-layout-status.md`.) The original
compile-time defaults were:

```cpp
PDO_QUEUE_DEPTH          = 30000
SDO_QUEUE_DEPTH          = 10000
SDO_RESPONSE_QUEUE_DEPTH  = 10000
MAX_SLAVES              = 16
MAX_PDO_INPUT_BYTES       = 1024
MAX_PDO_OUTPUT_BYTES      = 512
MAX_SDO_DATA_BYTES        = 256
```

Every participant must be compiled with the same constants. We want user
applications to configure the queue depths and entry sizes for a deployment
without recompiling clients, while preserving the 1 kHz PDO path's determinism.

---

## 2. Why the current layout cannot adapt

- `segmentSize()` and the slot offsets are computed from `constexpr` values.
- `PdoFrame`, `SdoRequest` and `SdoResponse` are C++ structs with fixed-size
  arrays, so the slot stride is baked into the ABI.
- `validate()` rejects any segment whose constants differ from the caller's.
- A different deployment (more slaves, larger PDO images, different retention
  time) requires rebuilding the server **and every client**.

---

## 3. Design options

| Option | Data plane | Sizing | Versioning | Verdict |
|---|---|---|---|---|
| A. Compile-time constants | Raw POD | Fixed | Recompile all | Current; does not meet the goal |
| B. Runtime config + binary descriptor | Raw POD | Runtime, up to caps | Descriptor version | **Recommended data plane** |
| C. Protobuf for everything | Serialized messages | Runtime | Built in | Poor fit for 1 kHz PDO |
| D. Hybrid: protobuf control + raw data | Raw POD | Runtime | Both | **Recommended overall** |

---

## 4. Protobuf evaluation

### 4.1 Availability on this system — yes

- The project already has `find_package(Protobuf REQUIRED)` and links
  `protobuf::libprotobuf`.
- `protoc` **3.12.4** and the C++ runtime are installed.
- A sample schema was added at `proto/gcm_ipc.proto` and is generated and
  compiled by CMake into the `gcm_ipc_proto` static library. `protoc` name
  collisions (e.g. a field named `descriptor`) were resolved, so the toolchain
  is verified end to end.

So Protobuf is *available*; the question is where it belongs.

### 4.2 Where Protobuf is a good fit

- **Configuration and negotiation.** `IpcConfig` can be loaded from a binary or
  text protobuf file, with schema evolution and language-independent clients.
- **Protocol-level authorization.** A protocol layer can carry a client id,
  protocol version and an authorization token; this is where the security
  strategy you mentioned belongs, independently of the segment's file mode.
  (No transport is implemented yet; layout discovery is done directly through
  the shared segment.)
- **SDO payloads, if desired.** SDO is low-rate (tens of requests per second at
  most); protobuf-encoded SDO messages inside fixed-size slots are practical.
- Tooling: cross-language code generation, versioned schemas, forward/backward
  compatibility rules.

### 4.3 Where Protobuf is a poor fit

- **The PDO data plane at 1 kHz.** Each frame would need serialization and
  deserialization; protobuf's C++ runtime allocates and is not designed for
  real-time paths. Even tens of microseconds per frame is significant when the
  whole cycle budget is 1 ms.
- **Zero-copy.** Protobuf encodes to a byte stream; a shared-memory ring wants
  fixed-offset slots that producers and consumers can access in place.
- **Variable-length encoding vs fixed slots.** Length-delimited fields make a
  fixed-stride ring awkward; you would store a length prefix and a maximum slot
  size, which is what raw slots already do more efficiently.
- **It does not define a memory layout.** Protobuf reflection describes fields,
  but it does not produce stable offsets/strides that two processes can map and
  read without decoding. A shared-memory descriptor must be a plain, versioned
  binary layout.

**Conclusion:** Protobuf is a good protocol layer for **configuration, control
and authorization**, and a bad choice for the **PDO data plane**. Use the hybrid
design (D).

---

## 5. Recommended adaptive layout

### 5.1 Runtime configuration

Replace the compile-time constants with a runtime structure, keeping the current
values as defaults and hard caps:

```cpp
struct Config
{
    uint32_t pdoQueueDepth         = 30000;
    uint32_t sdoQueueDepth         = 10000;
    uint32_t sdoResponseQueueDepth = 10000;
    uint32_t maxSlaves             = 16;
    uint32_t pdoInputBytes         = 1024;
    uint32_t pdoOutputBytes        = 512;
    uint32_t sdoDataBytes          = 256;
};
```

The server validates every value against compile-time maxima (to bound memory),
then computes the segment size and slot strides. Clients do not need to be
recompiled: they read the effective values from the segment header.

### 5.2 Descriptor in the segment header

The header already has magic, version, offsets and capacities. Extend it with:

```
magic, layoutVersion, totalSize
config { depths, maxSlaves, pdoInputBytes, pdoOutputBytes, sdoDataBytes }
pdoFramesOffset, pdoSlotStride
sdoRequestsOffset, sdoSlotStride
sdoResponsesOffset, sdoResponseSlotStride
```

Slot layout (runtime-sized payloads, 8-byte aligned):

```
PdoFrame:        [PdoHeader: seq, timestamp, wkc, lengths][inputs N][outputs M][pad]
SdoRequest:      [SdoHeader: seq, status, native, slave, index, ...][data K][pad]
SdoResponse:     [SdoRespHeader: slotSeq, requestSeq, status, ...][data K][pad]
```

Accessors compute `slot = base + offset + (sequence % depth) * stride`. The
public API changes from fixed structs (`PdoFrame` with arrays) to a view or a
caller-provided buffer, so clients can handle any configured size.

`layoutVersion` is bumped whenever the descriptor/slot format changes; clients
refuse incompatible segments.

### 5.3 Configuration transport

Recommended sequence:

1. Server reads an `IpcConfig` protobuf (binary or text format) from a path
   passed on the command line, e.g. `--ipc-config /etc/gcm4dr/ipc.pb`.
2. Defaults apply for missing fields.
3. Server validates the values, creates the segment, writes the descriptor.
4. Clients attach and read the descriptor — they do not need the config file.
5. The layout is published directly in the segment; a future authorization
   layer can carry client identity/tokens out-of-band. Its transport is TBD.

Protobuf is optional for step 1: a plain text/JSON config would work, but the
protobuf schema gives versioning and cross-language clients, and the dependency
is already present.

### 5.4 What stays raw

- PDO frames: raw fixed-offset slots, one seqlock write per cycle.
- SDO request/response entries: raw fixed-offset slots. Optionally, the `data`
  payload could be a protobuf message in the future; that is a schema decision,
  not a transport requirement.
- The descriptor is a protobuf `SegmentDescriptor` stored in the segment;
  clients decode it once after attach. The queue slots themselves stay raw POD.

---

## 6. Migration plan

1. **Introduce `Config` in `GCMServerRWMem`.** Keep current defaults; add
   validation against caps. No layout change yet.
2. **Make offsets/strides runtime.** Replace `sizeof(PdoFrame)` arithmetic with
   values computed from `Config`; store them in the header; update
   `publishPdo`/`readPdoFrame` and the SDO accessors to use byte offsets.
3. **Adapt the API.** Replace fixed-array structs with views or caller buffers
   sized from the descriptor. Update `tools/grcm_shm_client.cxx`.
4. **Load `IpcConfig` from a protobuf file** in the server entry point
   (`server/GCMServerMain.cxx`) and pass it to `ECAdapter`/`GCMServerRWMem`.
5. **Add the protocol-level authorization layer** when its transport/design is
   ready; layout discovery does not depend on it.
6. **Optional:** protobuf-encode SDO payloads if schema flexibility is worth the
   decode cost (low rate, so it is affordable).

---

## 7. Open decisions

- Config transport: command-line file path vs. environment; discovery is the
  fixed SysV key, so no rendezvous artifact is needed.
- Whether `IpcConfig` is binary or text protobuf.
- Whether clients are only C++ (raw header) or multi-language (needs a
  language-neutral descriptor, which protobuf already provides).
- Whether SDO payloads should be protobuf messages or raw bytes.
- Protocol-level authorization design (the 0666 segment mode is explicitly out
  of scope here).

---

## 8. Artifacts added

- `proto/gcm_ipc.proto` — `IpcConfig` and `SegmentDescriptor`, generated and
  compiled by the `gcm_ipc_proto` CMake target.
- `proto/ipc_config.example.txt` — example text-format `IpcConfig`.
- `tools/grcm_shm_client.cxx` — reference client (moved from `/tmp`), built as
  the `GRCMShmClient` target.
- `tools/grcm_shm_info.cxx` — kernel-side discovery tool, built as the
  `GRCMShmInfo` target.
- `include/grcm_ipc.h` — public C ABI header.
- `server/GrcmIpcClient.cxx` — C ABI implementation, built as
  `libgrcm_ipc_client`.
- `docs/grcm-ipc-abi.md` — public ABI specification.

---

## 9. Implemented contract

The authoritative public contract is `docs/grcm-ipc-abi.md`. Summary:

- `start()` launches a supervisor thread and returns immediately. The
  supervisor scans/validates/initializes the bus and tears it down on link loss
  or unhealthy slaves, so the service stays resident and devices may connect
  or disconnect at any time.
- Each active device group has its own data segment; the first present enabled
  group uses the legacy fixed key `0x6E406BC0` (FNV-1a of "DexRobotRocks"),
  other groups use name-derived keys. A registry at `0x580A4C67` lists the
  active groups for `grcm_client_list_groups()` /
  `grcm_client_open_group()`. No rendezvous file and no control socket.
- A data segment begins with a 32-byte `grcm_shm_prefix` (magic, ABI version,
  descriptor offset/length, data layout version).
- The serialized `SegmentDescriptor` protobuf follows at offset 32; clients
  parse it with any protobuf runtime.
- Four rings: input PDO (single-producer/multi-reader), output PDO
  (multi-producer/single-consumer, 1 kHz client commands), SDO requests
  (MP/SC), SDO responses (SP/MR).
- SDO is synchronous and non-real-time from the client's point of view:
  `grcm_client_sdo_transfer()` blocks until the slave responds, and the server
  processes one transfer at a time on a dedicated thread. The PDO thread owns
  the bus and moves the mailbox with SOEM's cyclic mailbox transport in
  bounded steps (one datagram per cycle by default), so SDO adds no unbounded
  bus hold; a transfer may take several PDO cycles. Segmented transfers are
  sliced across cycles. See `ethercat-pdo-sdo-and-sdo-slicing.md`.
- In the supervisor, `ECAdapter::deviceValidation()` checks every scanned
  slave's EEPROM identity against `devices.ini` (ESI XML loading is currently
  disabled and retained for a future revision). `[global] strict_slave_mode`
  selects strict versus name-mapped matching; each device group's
  `strict_complete` flag in `devices.ini` decides whether that product must be
  complete before its segment is published, or may start partial
  (`ScanResult::Incomplete`). Ready groups start while another strict group
  waits. Segments and registry entries are created only after validation and
  are released on failure/disconnect. See `device-validation.md` and
  `supervisor-and-groups.md`.
- Clients write control data into the output ring using `slave_mask` and the
  per-slave offsets from the descriptor; `ECAdapter` applies them before each
  send.
- `libgrcm_ipc_client` + `grcm_ipc.h` hide the ring algorithms; `grcm_shm_client`
  uses that public path and no longer calls `GCMServerRWMem::readDescriptor()`.
- FoE firmware writes use one control block per group rather than a ring. The
  client creates a memfd (or `/dev/shm` object), writes the image there, and
  sends the path plus range in the control block. The server maps it read-only
  and runs `ecx_FOEwrite()` on the group mailbox worker; the PDO thread keeps
  moving the cyclic mailbox and the FOEhook publishes progress. Images never
  enter the System V segment, and one transfer per group is allowed.
- `cmake --install` uses the FHS layout by default: executables in `/usr/bin`,
  the header in `/usr/include/dexrobot`, the library in `/usr/lib/dexrobot`,
  pkg-config in `/usr/lib/pkgconfig`, and docs/proto/unit reference under
  `/usr/share` (the active unit also goes to `/etc/systemd/system`).

The earlier rendezvous-file design described in this document is superseded.

## Current client implementation note (2026-12-17)

The evaluation above is a design history. Current ABI 1 / data layout 7 uses a
protobuf SegmentDescriptor and native synchronized PDO/SDO rings, plus mmap FoE
images. [Python/Java examples](../examples/grcm_cli/README.md) use generated
protobuf bindings and the public C client library, rather than implementing
native locks in each language. GUI JSON device schemas describe payload
semantics and do not turn ring slots into protobuf messages or override active
PDO mappings. See the [schema convention](tools/client/device-schema-convention.md).

PDO secure-rule activation and tracked write completion use synchronized control
records in layout 7. See [PDO output limits](pdo-output-limits-expression-design.md).
