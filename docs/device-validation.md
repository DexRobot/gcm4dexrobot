# Device Validation

**Date:** 2026-11-18
**Updated:** 2026-11-23 — ESI XML loading disabled; `devices.ini` is the sole
declaration source.
**Scope:** How `ECAdapter::deviceValidation()` decides whether the connected
slave chain is the expected **product-wise device** (e.g. `DexHand021Pro`,
declared by a `[device-<name>]` section), what global `strict_slave_mode` and
each group's `strict_complete` change, and how to declare the product's EC
slaves in `devices.ini`. "Slave"/"EC device" means one EtherCAT node.

---

## 1. Inputs

Validation compares the actual EEPROM identity read by `ecx_config_init()`
(`eep_man`, `eep_id`, `eep_rev`, SII name) with the **device manifest**:

| source | file | used for |
|---|---|---|
| device manifest | `[global] device_config` (default `/etc/dexrobot/devices.ini`) | every slave: identity, revision and expected count |

ESI XML support is retained in the code (`utils/EsiCatalog`) and the bundled
files remain installed under `/etc/dexrobot/esi`, but the current server does
not load them. The `[esi]` INI section is reserved and ignored.

The inventory declares the EEPROM fields plus an expected count, one section
per device type:

```ini
[device-DexHand021Pro]
enable = true
strict_complete = true
slave0 = 0x00000001|0x00000002|0x00000001|2|DexHand021Pro
slave1 = 0x00FF2000|0x26483052|0x00020111|2|SEENPIN Servo Driver

[device-OtherProduct]
enable = false
strict_complete = false
slave0 = 0x00000001|0x00000009|0x00000002|1|OtherProduct
```

- The section suffix is the product name; an explicit `name = ...` key may
  override it for display.
- A legacy `[device]` section is accepted as one group named by `name` (or
  `device`).
- `enable` (default `true`) selects the active device types. Disabled groups
  are not published, but their declarations remain usable so a
  connected-but-not-expected device does not become an identity failure.
- `strict_complete` (default `false`) is the per-product completeness policy;
  see section 2.
- `slaveN = vendor|product|revision|count|SII-name`; keys are contiguous from
  `slave0`.

Matching is against the **configured** `vendor` value, exactly. There is no
hardcoded trusted-vendor list and no vendor-alias table in the server: any
vendor/product declared in `devices.ini` is accepted, and an undeclared one is
reported under strict identity mode.

---

## 2. Policy flags (`[global]` in `gcm4dr.ini`)

### `strict_slave_mode`

- `1`: a slave's **vendor ID + ProductCode** must agree with a declared
  inventory entry. RevisionNo is recorded in the descriptor; a difference from
  the EEPROM revision is logged but does not reject the slave. A missing or
  empty manifest is a startup error.
- `0`: the configured vendor/product match is preferred; otherwise the SII
  device name is mapped to the declared inventory name. This keeps editions
  that disagree on the numeric identity usable during a transition.

Code default when `[global]` is absent (or when `gcm4dr.ini` itself is
missing): **`1`**. An explicit `strict_slave_mode = 0` is required to allow
unvalidated identity. The shipped `config/gcm4dr.ini` sets `1`.

### `strict_complete` (per device group in `devices.ini`)

Each enabled `[device-<name>]` section sets `strict_complete = true|false`
(default `false`):

- `true`: the group is not published until all of its declared slaves are
  present. If no other group is ready, the supervisor keeps scanning instead
  of reaching SAFE-OP/OP.
- `false`: a partial group may start. A warning lists what is missing,
  `scanAndValidate()` returns `ScanResult::Incomplete`, and the supervisor
  publishes the slaves that are present.
- The policy is per product and independent: ready groups start even when
  another `strict_complete=true` group is still waiting; that group is added
  later by the live topology update.

### `device_config`

Path to the inventory file (or empty to disable it). The file may contain any
number of `[device-<name>]` sections. When `strict_slave_mode=1`, the manifest
is required, must parse, and must contain at least one enabled group; an
unreadable or malformed inventory fails startup. With `strict_slave_mode=0`, a
missing manifest only disables identity/completeness checks.

The main `gcm4dr.ini` is **mandatory**: if it is missing (or the explicitly
passed `--ipc-config` cannot be opened), the server refuses to start and
prints a prominent reminder on stderr (visible on the console and in the
service journal) with the missing path, the `.example` location, and the
`--ipc-config` alternative. When the
file exists but `[global] strict_slave_mode` is absent, the value defaults to
`1`, and the default `/etc/dexrobot/devices.ini` is loaded. If that inventory
is missing/unreadable or has no enabled group, the server also refuses to
start: a master must never run without being able to validate slave identity.
Only an explicit `strict_slave_mode=0` (with `device_config` allowed to be
empty) disables this requirement.

---

## 3. Matching rules

For **every scanned slave**, the actual EEPROM identity is compared with the
configured declarations in `devices.ini` — there is no hardcoded vendor list:

1. **Strict (`strict_slave_mode=1`)**
   - find an inventory entry whose configured vendor ID + ProductCode match
     the actual slave; enabled groups are searched before disabled ones;
   - record the declared revision/name; a revision difference is logged but
     not rejected;
   - no match → identity failure (`DEV_TYPE_MISMATCH`).
2. **Non-strict (`strict_slave_mode=0`)**
   - configured vendor/product match first (revision is recorded, not
     matched);
   - otherwise map the SII device name to the inventory name.
3. **No declaration**
   - strict: startup fails with `DEV_TYPE_MISMATCH`;
   - non-strict: a warning is logged; the slave does not join any declared
     device group.

A present slave that is not part of the inventory is reported as a warning; it
does not count toward completeness. ESI XML matching remains implemented in
`EsiCatalog` for a future revision but is not invoked.

---

## 4. What is recorded

The published `SegmentDescriptor.slaves[]` keeps both identities:

| actual EEPROM | declared |
|---|---|
| `vendor_id`, `product_id`, `revision` | `esi_vendor_id`, `esi_product_id`, `esi_revision`, `device_type` |

plus:

- `declared_source` — currently `"manifest"` for every slave; `"esi"` is
  reserved for a future ESI-enabled revision;
- `identity_mapped` — true when the association used the SII device name.

---

## 5. Startup flow (supervisor thread)

`start()` returns after opening the interface and launching the supervisor;
devices may connect at any time afterwards. The supervisor runs:

```
ecx_config_init()
  -> collect every scanned slave
  -> deviceValidation()
       identity: devices.ini, strict or name-mapped
       completeness: per enabled device group
       |- identity failure              -> report, keep scanning
       |- no ready group                -> keep scanning (~100 ms retry)
       |    (strict_complete groups incomplete)
       |- some ready group + any missing
       |    -> ScanResult::Incomplete, publish ready groups
       '- all enabled groups complete  -> ScanResult::Ready, continue
  -> ecx_config_map_group()
  -> create one IPC segment per ready group
  -> SAFE-OP, OP
  -> publish registry entries, start per-group SDO workers
  -> monitor WKC/states; topology change -> live update (reuse unchanged
     group segments); health loss -> teardown and rescan
```

A validation/initialization failure allocates no group segment: resources are
created only after the inventory is accepted, and any partially created group
is closed by the rollback path. See `supervisor-and-groups.md`.

Logs are emitted when the connected slave set changes, so a long wait does not
repeat the same identity lines every retry.

Example (strict, one enabled group complete):

```
device manifest 'DexHand021Pro': enabled, expects 4 slave(s)
EtherCAT slave 1: identity 0x00FF2000/0x26483052/0x00020111 declared by devices.ini 'SEENPIN Servo Driver' (0x00FF2000/0x26483052/0x00020111)
EtherCAT slave 3: identity 0x00000001/0x00000002/0x00000001 declared by devices.ini 'DexHand021Pro' (0x00000001/0x00000002/0x00000001)
EtherCAT device group 'DexHand021Pro': inventory complete (4/4 slaves)
```

Example (two enabled groups, second group `strict_complete=true` and missing):

```
device manifest 'Boards': enabled, strict_complete=true, expects 4 slave(s)
device manifest 'ExtraHand': enabled, strict_complete=true, expects 1 slave(s)
EtherCAT device group 'Boards': inventory complete (4/4 slaves)
EtherCAT device group 'ExtraHand': 0/1 slaves present; waiting for ExtraHand (0x00000001 product 0x00000003) x1 (strict_complete=true)
[start] supervisor: partial device accepted (strict_complete=false or group still waiting)
[start] skipping incomplete strict group 'ExtraHand'
[start] device groups active: 1
```

`Boards` starts because it is complete; `ExtraHand` is skipped until it
connects, at which point the live topology update adds its segment. With
`[device-ExtraHand] enable = false` it is logged as `disabled` instead.

---

## 6. Where this lives in the code

| Item | Location |
|---|---|
| validation | `ECAdapter::deviceValidation()` |
| policy/inventory loading | `ECAdapter::loadDeviceValidationConfig()` |
| ESI parsing (retained, not called) | `utils/EsiCatalog.{hxx,cxx}` |
| inventory parsing | `utils/DeviceManifest.{hxx,cxx}` |
| scan/validation loop | `ECAdapter::supervisorProc`, `scanAndValidate` |
| shipped inventory | `config/devices.ini` |
| install path | `/etc/dexrobot/devices.ini` |
