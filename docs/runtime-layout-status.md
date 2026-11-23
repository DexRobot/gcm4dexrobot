# GRCM IPC Runtime Layout — Status and Work Plan

**Date:** 2026-11-16
**Status:** W0–W5 implemented (Option A, fixed slot strides); W7 core matrix done; W6 pending.
**Related:** `docs/grcm-ipc-abi.md`, `docs/ipc-protocol-design.md`,
`docs/ethercat-pdo-sdo-and-sdo-slicing.md`.

---

## Implementation status (2026-11-16)

W0–W5 are implemented. The sections below remain as the planning record.

| item | state | notes |
|---|---|---|
| W0 | done | `describe()` reads the effective config from the segment header |
| W1 | done | `GCMServerRWMem` takes a runtime `Config`; caps live in `GrcmIpcConfig.hxx` |
| W2 | done | clients attach by discovering the header config; no local-layout comparison |
| W3 | done | server loads `config/gcm4dr.ini`, installed to `/etc/dexrobot/gcm4dr.ini`; `--ipc-config` override |
| W4 | done | depths and logical payload limits are runtime; slot strides remain compile-time maxima; edition metadata (`pdo_layout_version`, `sdo_layout_version`, `slave_group_edition`, per-slave vendor/product/revision) is published |
| W5 | done | C ABI library and tools use the discovered layout |
| W6 | pending | versioning/policy for changed configs |
| W7 | core done | CTest config/IPC tests + hardware matrix; extend as needed |

Verified with a synthetic owner using a small non-default config
(`pdo_queue_depth=100`, `max_slaves=4`, payload limits 64/32/16): the segment
was ~178 KB, the C ABI client discovered the config, the descriptor matched,
and SDO/PDO traffic worked. The INI parser and cap validation were tested
standalone.

Hardware verification (2026-11-16, four slaves):

- default config file missing -> startup fails (the configuration file is
  mandatory);
- all four slaves reached OPERATIONAL;
- descriptor reported the per-slave input/output layouts;
- synchronous SDO read (`0x1000`) succeeded and the invalid write aborted as
  expected;
- 1098 PDO frames were consumed in 1 s; the largest observed gap was 2079 us,
  including the two blocking SDO exchanges;
- SIGTERM exit 0 and the segment was removed.

Additional matrix (2026-11-16):

- CTest: `ipc_config_test` and `grcm_ipc_test` pass (defaults, caps, invalid
  INI, missing key/file, runtime config discovery, PDO input/output, SDO,
  editions, cleanup).
- Hardware custom config (`pdo=100`, `output=10`, `sdo=20/20`, `max_slaves=4`,
  editions 7/8/99): segment 177,864 bytes; descriptor and editions matched;
  SDO/PDO worked; 1061 PDO frames/s.
- Over-cap config rejected at startup:
  `invalid IPC config: pdo_queue_depth must be in [1, 120000]`, exit 1.
- Explicit missing config rejected: `cannot open IPC config '...'`, exit 1.
- Install preservation: first install creates `gcm4dr.ini` from
  `gcm4dr.ini.example`; reinstall preserves operator edits; deleting the
  active file recreates it from the example.

---

## 1. Current situation

The IPC data plane is implemented. The defaults below are now
runtime-configurable via `/etc/dexrobot/gcm4dr.ini` (Option A, W0–W5); slot
strides remain compile-time maxima. The historical fixed constants live in
`server/GCMServerRWMem.hxx` / `GrcmIpcConfig.hxx`:

```cpp
PDO_QUEUE_DEPTH          = 30000
PDO_OUTPUT_QUEUE_DEPTH    = 1000
SDO_QUEUE_DEPTH          = 10000
SDO_RESPONSE_QUEUE_DEPTH  = 10000
MAX_SLAVES              = 16
MAX_PDO_INPUT_BYTES       = 1024
MAX_PDO_OUTPUT_BYTES      = 512
MAX_SDO_DATA_BYTES        = 256
```

Approximate segment composition:

| region | slot size | depth | bytes |
|---|---:|---:|---:|
| input PDO | 1560 | 30 000 | 46.8 MB |
| output PDO | 544 | 1 000 | 0.54 MB |
| SDO requests | 288 | 10 000 | 2.88 MB |
| SDO responses | 296 | 10 000 | 2.96 MB |
| prefix + descriptor + private header | — | — | ~4.5 KB |
| **total** | | | **~53.2 MB** |

## 2. What is already in place

- Public 32-byte prefix at offset 0: magic, ABI version, segment size,
  descriptor offset/length, data-layout version.
- Serialized `SegmentDescriptor` protobuf at offset 32 with queue offsets,
  strides, depths, payload limits and per-slave layouts.
- Fixed discovery key (`0x6E406BC0`), public C ABI library and header.
- `IpcConfig` protobuf message exists (queue depths, payload limits).
- C ABI clients read the descriptor; the reference client does not use the
  internal C++ class.
- Output PDO ring for client-written control data, 1 kHz capable.
- Synchronous, non-real-time SDO on a dedicated thread.

## 3. Gaps blocking runtime layout

| id | gap | location |
|---|---|---|
| G1 | `Config` is decorative: `describe()` never fills it from the segment header; defaults happen to match the constants | `server/GCMServerRWMem.cxx` `describe()` |
| G2 | `segmentSize()`, queue offsets and depth modulo math use compile-time constants | `server/GCMServerRWMem.cxx` |
| G3 | `validate()` requires the client's local constants to match exactly, so a runtime-config server is rejected by clients | `server/GCMServerRWMem.cxx` `validate()` |
| G4 | `open(false)` computes the expected size from local constants; there is no "attach and discover" path | `server/GCMServerRWMem.cxx` `open()` |
| G5 | Slot strides are `sizeof(Frame)` including maximum arrays; payload-size changes cannot reduce memory | `server/GCMServerRWMem.hxx` slot structs |
| G6 | The server never reads `IpcConfig`; no `--ipc-config`, environment or file transport | `server/GCMServerMain.cxx` / `ECAdapter` |
| G7 | No compatibility/validation policy for runtime depths/payload limits (only slot-format `data_layout_version`) | public descriptor/header |

## 4. Options

### A. Runtime config for depths and logical payload limits (recommended first)

- Add a real `Config config_` to `GCMServerRWMem`.
- Use it for segment size, offsets, depth math, initialization, `describe()`
  and validation.
- Store the effective values in the header and populate the descriptor from
  the header.
- Add an attach path that reads the prefix/header and uses the server's values
  instead of comparing with local constants.
- Keep slot strides at compile-time maxima; document `pdo_input_bytes` etc. as
  logical limits.

**Pros:** moderate change, no ABI break, depths and memory tunable.
**Cons:** payload-size changes do not reduce memory.

### B. Fully dynamic slot layout

- Offset-based accessors; slot strides computed from configured payload sizes.
- Descriptor/header carry the strides; clients adapt.
- Public C ABI structs remain maximum-size for source compatibility.

**Pros:** true entry-size adaptation and memory savings.
**Cons:** substantial refactor of every queue accessor, the C ABI library,
tests and the public ABI; higher risk.

### C. Build-time variants

Expose the constants as CMake cache options. Simple, but requires rebuilding
the server and clients; not runtime.

## 5. Recommendation

Implement **A** first, with the attach path designed so **B** can be added
later. Most of the user-visible goal (configured queue depths and memory) is
achieved without touching the slot ABI.

## 6. Work items (solve one by one)

### W0 (done) — Fix `describe()` (immediate correctness)

- Populate `LayoutDescription::Config` from the segment header (depths, payload
  limits, max slaves), not from default member initializers.
- Acceptance: descriptor values match the header even if a segment is created
  with non-default values.

### W1 (done) — Introduce runtime `Config` in `GCMServerRWMem`

- Add a `Config config_` member; constructor accepts a config
  (`GCMServerRWMem(key, config)`), defaults preserve current behaviour.
- Validate against compile-time caps (`MAX_...`).
- Use `config_` in `segmentSize()`, `initialize()`, offsets and depth math.
- Acceptance: two builds/instances can create different-depth segments;
  over-cap configs are rejected.

### W2 (done) — Split owner creation from client attach

- Owner: create with a validated `Config`; write effective values to the
  header.
- Client: `shmget` + `shmat`, read prefix/header, validate magic/ABI/layout
  version, derive config/offsets/size from the header; do not compare against
  local depths.
- Acceptance: C ABI client attaches to small and large server configs.

### W3 (done) — Load `IpcConfig` in the server

- Add `--ipc-config <file>` (protobuf text or binary) to
  `server/GCMServerMain.cxx`.
- Apply defaults for missing fields; validate against caps; log the effective
  configuration; publish it in the descriptor.
- Acceptance: config file changes depths; missing file/defaults behave as
  today; invalid values fail startup with a clear error.

### W4 (done) — Runtime depths/limits, fixed strides

- Keep `PdoFrame`/`SdoRequest`/etc. at compile-time maxima initially.
- Document that payload limits are logical, not memory-shrinking.
- Acceptance: segment size scales with configured depths; descriptor reports
  the configured values.

### W5 (done) — Update C ABI library and tools

- `grcm_client_open()` uses the attach-and-discover path (W2).
- The descriptor is the source of truth for depths/limits/strides.
- Update `GRCMShmClient`/`GRCMShmInfo` if needed.
- Acceptance: tools work against any valid runtime config.

### W6 — Versioning and policy

- Keep `data_layout_version` for slot-format changes.
- Treat depth/payload values as negotiated configuration; reject unknown
  ABI/layout versions.
- Decide whether to bump the layout version for W4 (should not be required if
  strides are unchanged).
- Acceptance: incompatible segments are rejected cleanly.

### W7 (core done) — Tests

- Small and large configs, attach, descriptor values, segment size.
- Over-cap rejection.
- Defaults/backward compatibility.
- Install/staging check.

## 7. Deferred / optional

- Option B (dynamic strides) if memory or per-deployment payload variation
  becomes a requirement.
- ~~A resumable SDO state machine if strict PDO jitter during SDO is
  required~~ — implemented: the PDO thread drives SOEM's cyclic mailbox
  transport in bounded steps (see `ethercat-pdo-sdo-and-sdo-slicing.md`).

## 8. Open decisions before implementation

1. Config transport: `--ipc-config` file only, or also environment variable?
2. Protobuf text vs. binary format for the config file.
3. Whether payload-size configuration must reduce memory (A vs. B).
4. Whether current defaults stay (30 s input history, 1 s output commands,
   10 s SDO) or change.
5. Compatibility policy for clients built before runtime config support.

## 9. References

- `server/GCMServerRWMem.hxx` / `.cxx` — layout, queues, descriptor.
- `gecm/ECAdapter.cxx` — descriptor publication, queue use.
- `include/grcm_ipc.h` — public C ABI.
- `proto/gcm_ipc.proto` — `IpcConfig`, `SegmentDescriptor`, `SlaveLayout`.
- `docs/grcm-ipc-abi.md` — public ABI.
- `docs/ipc-protocol-design.md` — design history and migration plan.
