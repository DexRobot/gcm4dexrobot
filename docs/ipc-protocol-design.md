# IPC Protocol Layer: Adaptive Queue Sizing and Protobuf Evaluation

**Date:** 2026-11-11
**Status:** Control-plane example implemented (handshake + descriptor +
`IpcConfig` validation); adaptive data-plane sizing is still a proposal.
**Scope:** Runtime-configurable shared-memory queue depths/entry sizes, and
whether Google Protobuf is a suitable protocol layer.

---

## 1. Goal

Today the shared-memory layout in `server/GCMServerRWMem.hxx` is fixed at
compile time:

```cpp
kPdoQueueDepth          = 30000
kSdoQueueDepth          = 10000
kSdoResponseQueueDepth  = 10000
kMaxSlaves              = 16
kMaxPdoInputBytes       = 1024
kMaxPdoOutputBytes      = 512
kMaxSdoDataBytes        = 256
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
   sized from the descriptor. Update `tools/gcm_shm_client.cxx`.
4. **Load `IpcConfig` from a protobuf file** in the server entry point
   (`server/GCMServerMain.cxx`) and pass it to `ECAdapter`/`GCMServerRWMem`.
5. **Add the protocol-level authorization layer** when its transport/design is
   ready; layout discovery does not depend on it.
6. **Optional:** protobuf-encode SDO payloads if schema flexibility is worth the
   decode cost (low rate, so it is affordable).

---

## 7. Open decisions

- Config transport: command-line file path vs. environment; the rendezvous file
  publishes only the SysV shmid/key.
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
- `tools/gcm_shm_client.cxx` — reference client (moved from `/tmp`), built as
  the `GCMShmClient` target.

---

## 9. Implemented SysV example

No control socket is used. The server publishes the SysV `shmid`/`key` through a
rendezvous file; clients attach the segment directly with `shmat()` and read the
descriptor from inside it.

### 9.1 Discovery (rendezvous file)

- Default path `/tmp/gcm4dr-ipc.rendezvous`; override with
  `GCM4DR_SHM_RENDEZVOUS` or the `open(..., rendezvousPath)` argument.
- Written atomically by the server after `shmget()` (temporary file + rename,
  mode `0666`), removed on clean shutdown.
- Format:

```
GCM4DR-IPC
version=3
key=0x47434d52
shmid=1015865
```

Clients read it only to obtain the `shmid`; the segment is mapped with
`shmat(shmid, ...)` directly. If the file is absent, the client falls back to
`shmget(key, 0, 0)` using the well-known key.

### 9.2 Descriptor in shared memory

- The segment header has a fixed 4 KiB descriptor region plus a length field
  (`descriptorLength`).
- The server serializes `dexrobot::ipc::SegmentDescriptor` (protobuf) and
  publishes it with `GCMServerRWMem::publishDescriptor()` after creating the
  segment.
- Clients call `GCMServerRWMem::readDescriptor()` and parse it; no request /
  response exchange is needed.

### 9.3 Client flow

```
read rendezvous file  ->  shmat(shmid)  ->  read descriptor  ->  use queues
```

`tools/gcm_shm_client.cxx`:

```bash
./GCMShmClient --config proto/ipc_config.example.txt
./GCMShmClient --rendezvous /tmp/my.rendezvous --config proto/ipc_config.example.txt
```

Verified output (synthetic owner process, independent of the EtherCAT hardware):

```
attached: rendezvous='/tmp/gcm4dr-test.rendezvous' key=0x47434D52 segment=52644416 bytes
descriptor: layoutVersion=3 key=0x47434D52 segment=52644416
config: pdoDepth=30000 sdoDepth=10000 sdoRespDepth=10000 maxSlaves=16 pdoIn=1024 pdoOut=512 sdoData=256
layout: pdoOff=4416 pdoStride=1560 sdoOff=46804416 sdoStride=288 respOff=49684416 respStride=296
IpcConfig 'proto/ipc_config.example.txt': matches the descriptor
```

A mismatching config reports the differing field and exits with code 3:

```
MISMATCH pdo_queue_depth expected=20000 descriptor=30000
IpcConfig '/tmp/bad-ipc.txt': DOES NOT match
```

### 9.4 What this demonstrates and what it does not

- **Demonstrates:** SysV rendezvous/discovery, direct `shmat()` access, a
  protobuf `SegmentDescriptor` stored in shared memory, and client-side
  validation of an `IpcConfig` against the running segment.
- **Does not change:** the data plane. The descriptor reports the compile-time
  layout; the server does not yet recreate the segment from a loaded
  `IpcConfig`. That is the step 1–3 migration in section 6.
- **No control socket:** authorization remains a future protocol-layer design.
