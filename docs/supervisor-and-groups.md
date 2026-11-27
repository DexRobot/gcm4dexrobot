# Supervisor Thread and Per-Group Shared Memory

**Date:** 2026-11-18
**Scope:** How GCM4DexRobot stays resident, detects devices connecting or
disconnecting, creates one shared-memory segment per device group, and releases
resources when a device goes away.

---

## 1. Lifecycle

`ECAdapter::start()` no longer blocks waiting for slaves. It:

1. loads the device/IPC configuration (configuration errors still fail
   `start()`); ESI XML loading is currently disabled and its files are
   retained for a future revision;
2. opens the EtherCAT interface (`ecx_init`);
3. creates the group registry segment;
4. starts the **supervisor thread** and returns `READY`/`NOT_READY`
   immediately.

The supervisor owns all bus reconfiguration:

```
start()
  -> supervisor thread
       SCANNING
         detectSlaveCount / ecx_config_init
         collect all scanned slaves
         deviceValidation()
         |- no ready group              -> retry
         |    (strict_complete groups incomplete)
         |- partial group ready         -> ScanResult::Incomplete, continue
         |- invalid identity           -> report, retry
         '-> ready
       INITIALIZING
         ecx_config_map_group
         build group membership / compact payloads
         (skip strict_complete groups that are still incomplete)
         create one IPC segment per ready group
         enable cyclic mailboxes, configure DC
         SAFE-OP -> OPERATIONAL
         publish registry entries, start per-group SDO workers
         start the PDO thread (when listen(true))
       ACTIVE
         PDO thread publishes one frame per group per cycle
         monitor WKC and slave states
         every second: BRD slave-count check detects hot-add/hot-remove
         topology change -> live update (section 2.1): reuse unchanged
                  group segments, add/remove only the difference, re-enter
                  OP, resume PDO
         health loss without a topology change -> full teardown, SCANNING
```

`listen(true/false)` is a gate for the PDO thread; the supervisor starts/stops
it as groups become active and as the gate changes. `close()` stops the
supervisor, which tears down groups and the bus; the registry is then removed.

## 2. Device groups and keys

A *device group* is the runtime form of one **product-wise device type**
(e.g. `DexHand021Pro`), declared by an enabled `[device-<name>]` section in
`devices.ini`; its `slaveN` entries are EC devices/slaves on the chain. One
independent `GCMServerRWMem` segment is created per product group:

- the first present enabled group keeps the legacy fixed key
  `GRCM_IPC_KEY` (`0x6E406BC0`);
- every other group uses a deterministic FNV-1a key derived from its name;
- none of the derived keys equals `GRCM_IPC_KEY` or `GRCM_REGISTRY_KEY`.

Slaves declared in multiple groups are published in each group's segment
(payload duplication); keep enabled groups distinct.

### 2.1 Live topology update

When the BRD slave count changes, the supervisor does **not** tear down the
whole service. It:

1. pauses the PDO thread and stops the per-group SDO workers;
2. re-runs `ecx_config_init` and validates the new slave set;
3. re-maps the process image (`ecx_config_map_group`);
4. rebuilds group membership and keeps the previous primary group's legacy
   key when it is still present;
5. **reuses** the segment, descriptor, images and client cursors of every
   group whose members, offsets, sizes and declared identity are unchanged;
6. creates segments for new/changed groups and closes segments for removed
   groups (registry generation changes for recreated groups);
7. re-enters SAFE-OP/OP, republishes only new/changed registry entries,
   restarts SDO workers and resumes PDO.

The PDO stream pauses for the duration of the state transition. Clients of
unchanged groups keep their existing segment; clients of a recreated group
should watch the registry `generation`/state and reopen. A live update that
fails validation or reconfiguration falls back to a full teardown and rescan.


## 3. Group registry

The server owns a small registry segment at `GRCM_REGISTRY_KEY`
(`0x580A4C67`):

```c
typedef struct grcm_group_info {
    char     name[64];
    uint32_t key;          /* data segment key */
    uint32_t state;        /* GRCM_GROUP_FREE / _ACTIVE */
    uint64_t segment_size;
    uint32_t layout_version;
    uint32_t reserved;
    uint64_t generation;   /* bumped on every (re)activation */
} grcm_group_info;
```

`grcm_registry_header::write_seq` is a seqlock: the server writes entries with
odd/even sequence updates; clients copy the snapshot and retry if the sequence
changed. The registry is created by `start()`, updated as groups activate and
tear down, and removed by `close()`.

Clients:

```c
grcm_group_info groups[GRCM_MAX_GROUPS];
size_t count = 0;
grcm_client_list_groups(groups, GRCM_MAX_GROUPS, &count);

grcm_client_t *client = nullptr;
grcm_client_open_group(&client, "DexHand021Pro");
/* ... use the normal PDO/SDO API on this group ... */
```

`grcm_client_open()` still attaches to the fixed key (the first present enabled
group) for legacy single-device clients.

## 4. Group data layout

Each group segment contains only that group's slaves:

- `SegmentDescriptor.group_name` identifies the group.
- `slaves[].slave` is the **global** SOEM slave index.
- `slaves[].input_offset` / `output_offset` are **group-local** offsets into
  the compact input/output images.
- `pdo_input_bytes` / `pdo_output_bytes` are the group's compact sizes.
- `slave_mask` bits in output commands remain global (bit 0 = slave 1).
- `wkc` is the bus-wide working counter.

The PDO thread copies each group's slices from the process image into the
group image every cycle and publishes it with the normal input ring. Output
commands are read from each group ring and applied to the matching slaves
before the next send.

## 5. Resource rollback / OOM protection

Every allocation belongs to the group runtime
(`ECAdapter::GroupRuntime`: segment, SDO thread, registry entry, images):

- group segments are created only after validation and PDO mapping;
- a failure while creating a group closes the segment immediately;
- a failure while initializing the bus tears down every created group and
  closes the interface;
- a link loss or unhealthy device chain stops PDO/SDO, removes registry
  entries, closes all group segments (which removes the System V segments),
  and rescans; it first reports `EtherCAT device down: process data
  unhealthy (WKC x/y) ...` on stderr/journal, including non-OPERATIONAL
  slaves and AL status codes;
- successful activation or recovery reports `EtherCAT network operational:
  N device group(s) active.`;
- use SIGTERM/SIGINT for a clean stop. SIGKILL bypasses cleanup and leaves
  segments for the next start to reclaim;
- a crashed server leaves segments behind, but the next start reclaims stale
  ones via the owner PID checks in `GCMServerRWMem` and `GrcmRegistry`;
- additionally, `GCMServerRWMem::reclaimStaleSegments()` sweeps
  `/proc/sysvipc/shm` at startup and removes every GRCM data segment whose
  owner process is gone, including keys no longer referenced by the current
  configuration (for example after a group rename).

Verified on hardware: link down removes the group segment and registry entry
while the server stays resident; link up recreates them; `SIGKILL` leaves
stale segments that the next start reclaims; a strict validation failure or an
incomplete inventory allocates **no** data segment.

## 6. Limitations and pending enhancements

- Live updates pause process data while the bus is reconfigured; they do not
  insert a slave into an uninterrupted OPERATIONAL stream. A failed live
  update falls back to a full teardown/rescan.
- A recreated group gets a new registry generation; clients should reopen by
  name after a generation change. Unchanged groups keep their segment.
- **Pending enhancement:** one runtime segment is created per enabled group
  name, so multiple identical devices of the same type would currently share
  the same group name/inventory. This is not a blocker today: DexHand021Pro
  carries device identification inside its PDO data, so a client can
  distinguish the physical hands. If separate segments per instance are
  needed later, the group identity/key model must be extended with an
  instance identifier.
- Each group segment uses the configured queue depths (default PDO depth
  30 000 ≈ 53 MB per group). Lower `pdo_queue_depth` / `sdo_queue_depth` in
  `[ipc]` for multi-group deployments with many groups.
- A client already attached to a segment when the group is torn down keeps its
  mapping until it closes; it should treat the registry generation/state as
  authoritative and reopen after a disconnect.
- The legacy fixed key maps to the primary group (kept stable across live
  updates). Prefer `grcm_client_open_group()` with a known group name.

## 7. Where this lives in the code

| Item | Location |
|---|---|
| supervisor state machine | `ECAdapter::supervisorProc`, `scanAndValidate`, `initializeGroups` |
| group membership / offsets | `ECAdapter::buildGroups` |
| per-group segment creation | `ECAdapter::createGroupIpc` |
| per-group rollback | `ECAdapter::teardownGroups`, `teardownBus` |
| per-group PDO | `ECAdapter::applyPdoOutputs`, `publishGroupPdo`, `pdoSyncProc` |
| per-group SDO | `ECAdapter::sdoProc`, `startGroupSdo`, `stopGroupSdo` |
| registry | `server/GrcmRegistry.{hxx,cxx}` |
| client API | `grcm_client_list_groups`, `grcm_client_open_group` |
| validation policy | `docs/device-validation.md` |
