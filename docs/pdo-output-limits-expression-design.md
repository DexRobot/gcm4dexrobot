# PDO output limits: expression format and implementation

## Implemented behavior

GCM validates and enforces device-specific PDO output limits in the service.
GCMCliConsoleGUI provides a structured editor through a slave item's **Secure
Rules** context action; **Load Schema** is also available in that menu.
GCMSchemaJsonEditor provides the same offline editor through **Secure Rules**.
The parser, semantic validator and compiled evaluator are shared by both GUIs
and the service (`utils/PdoOutputLimits.*`).

## Device identity and rule storage

The effective inventory is `/etc/dexrobot/devices.ini` unless the service's
`[global] device_config` explicitly selects another file. The service publishes
its effective absolute inventory path in `SegmentDescriptor.device_inventory_path`.
The console displays that path; the offline editor starts with the default and
allows browsing to another inventory. An alternate selection does not reconfigure
a running service: Apply requires the inventory used by that service.

Rule files are JSON files in `secure-rules/` beside that inventory. Filenames are
descriptive, for example `/etc/dexrobot/secure-rules/control-board.json`.
Identity comes from the root `device_key`, not the filename:

```json
"device_key": "0x000012A9:0x00000002:0x00000001"
```

The three components are vendor ID, product ID and revision, each eight hex
digits. Hex digits are case insensitive and normalized internally. Duplicate
registrations for one identity are rejected. A matching identity must be declared
in the enabled matching product group in devices.ini and must agree exactly with
the connected slave, including revision. An optional `identity` object must also
agree. A document describes one identity, so different identities use different
files. The editor prevents overwriting another identity's registered file.

A rule document needs `schema_version: 1`, `device_key`, `byte_order: "little"`,
the complete `pdo.output` schema (`size_bytes` and ordered `fields`) and
`output_limits`. Other device-schema metadata can be retained in the document.
Each output field requires index, integer subindex, byte offset, bit length and
integer type. Offsets are local to the slave, never to the whole device group.

During scan, GCM reads the actual 0x1C12 RxPDO assignments and their mapping entries.
The declared output schema must match every entry's index, subindex, offset,
width and total image size. Rules cannot alter that mapping. Only byte-aligned
8/16/32/64-bit integer fields are supported. The schema supplies signedness;
RxPDO mapping words themselves contain no signedness information, so provision
the correct type from the device protocol. Ambiguous referenced objects and
unavailable/incompatible mappings reject activation. Client SDO writes to
0x1600–0x17FF or 0x1C12 are refused while this service owns the active mapping;
remapping requires a new scan so compiled offsets cannot become stale.

For cross-slave rules, add `group_outputs`: one binding for each slave whose fields
may be referenced. Each binding contains the bus `slave`, exact `device_key`,
`group_offset_bytes` from the active group layout, local `size_bytes`, and the
ordered local `fields` array using the same format as `pdo.output.fields`. GCM
checks every binding, identity, group offset and field against the live scan before
compiling. The GUI builds these bindings from schemas loaded for group members.
A predicate then names all three coordinates explicitly:

```json
{"slave": 3, "device_key": "0x00000001:0x00000002:0x00000003",
 "index": "0x7000:0x03", "max": 50}
```

See `examples/tools/client/secure-rules/control-board.json` for an illustrative
DexHand control-board rule document. It is not installed or activated automatically.

## Expression grammar

No textual expression parser or parentheses are used. Protobuf parses JSON into
`Struct`; a bounded recursive-descent compiler validates a small tree grammar:

```text
rule       := {"id": unique-string, "policy": "reject", "rule": node}
node       := predicate | group
predicate  := {"slave": bus-id, "device_key": exact-identity,
               "index": "0xIIII:0xSS", "min"?: integer, "max"?: integer}
group      := {"operator": "AND" | "OR", "rules": [node, node, ...]}
```

A predicate requires at least one bound, a positive EtherCAT slave ID and the exact
`device_key` expected at that bus position. The index is resolved only in that
slave's active output map. This makes repeated object indices on different slaves
unambiguous and detects a changed device at the referenced position. All bounds
are inclusive raw integer PDO values, independent of physical units or `scale`.
Both bounds must hold when both are present. Every named rule must pass (implicit AND).

```json
{
  "output_limits": [
    {
      "id": "coupled-joints",
      "policy": "reject",
      "rule": {
        "operator": "OR",
        "rules": [
          {
            "operator": "AND",
            "rules": [
              {"slave": 3, "device_key": "0x000012A9:0x00000002:0x00000001",
             "index": "0x7000:0x03", "max": 50},
              {"slave": 3, "device_key": "0x000012A9:0x00000002:0x00000001",
             "index": "0x7000:0x04", "max": 30}
            ]
          },
          {"slave": 3, "device_key": "0x000012A9:0x00000002:0x00000001",
           "index": "0x7000:0x05", "min": -20}
        ]
      }
    }
  ]
}
```

Unknown keys inside nodes/rules, unsupported operators, missing operands,
non-integer bounds, out-of-type bounds, `min > max`, unresolved/ambiguous indices
and resource-budget exhaustion are errors. JSON numeric bounds must lie within
±9007199254740991, even for 64-bit fields. Evaluation still reads the full signed
or unsigned 64-bit value correctly.

Limits: 32 named rules; 255 expression nodes across the document; nesting depth
16 (root depth zero); 1024 interval alternatives; 16384 semantic merge attempts;
64 JSON files in a rule directory; 1 MiB per rule file. Exceeding any limit rejects
validation, rather than treating an incomplete analysis as successful.

## Mathematical validation and Explain

Semantic analysis happens before the postfix program is committed. It tracks
integer intervals per object and retains compatible conjunctions. Provenance
tracks which explicit expression nodes participate in satisfying assignments.
Every explicit branch must be possible within the complete rule set.

`A <= 2 AND B >= 5 AND A >= 3` is rejected. An impossible AND subtree under an
otherwise satisfiable OR also rejects the entire document. A branch made
impossible by an enclosing condition or another named rule is rejected as well.
There are no warnings permitting such rules to activate.

Incompatible combinations created only while expanding different OR groups are
not themselves authored branches. They can be discarded if every explicit
branch remains reachable. For example, repeating `(A <= 2 OR A >= 3)` in two AND
operands is valid. This avoids incorrectly rejecting ordinary valid boolean
expressions. The validator covers the defined finite integer interval/boolean
language; arithmetic, NOT, floating-point comparisons and SDO predicates are
not part of this version.

**Explain** opens a scrollable graphical tree with linkage lines. Conflicting
expressions are highlighted and their incoming links are removed. An explicit
REJECTED label explains the conflict; a disconnected subtree never means the
rule is valid. Save and Apply use the same validator.

## Loading, live activation and failure policy

| Trigger | Behavior |
| --- | --- |
| Startup | Read mapping, load and compile matching rules before publishing/accepting client output commands. |
| Reconnect / topology rescan | Re-read mapping and validate persisted rules against the new identity and image. |
| Apply to Service | Explicit IPC request; prepare replacement rules on the mailbox worker and activate between PDO cycles. |
| Save or external file edit | Persist only; no automatic activation or file watcher. |

The mailbox worker parses, resolves and compiles outside the PDO loop. It uses
one file snapshot for all matching slaves in the selected IPC interface/group.
At activation it acquires the bus mutex between complete PDO cycles, checks every
matching slave's **current** output against its replacement, then swaps all the
programs together. Old programs are destroyed on the worker. No rule JSON parsing
or allocation occurs in PDO-cycle evaluation: the cycle executes a bounded
postfix program with a fixed stack and pre-resolved offsets/types.

If parsing, identity, mapping, semantics or the current-output check fails,
active rules and outputs remain unchanged. The service returns a failure reason
and the active version. Outputs are never clamped or rewritten to make a new
rule pass. Bring current outputs into compliance and retry Apply.

One Apply rebuilds and swaps the complete rule set for the selected interface and
device group. Predicates may couple any mapped outputs in that group, including
outputs on different slaves. Other interfaces/groups require their own Apply.
Reload is serialized per group and may wait for an ongoing SDO/FoE operation. The GUI reports completion asynchronously.

No matching file on initial startup means no rules for that identity. Malformed
files, duplicate identities and unreadable rule directories fail closed. Once
an identity has had rules during the service lifetime, a missing file on reconnect
also fails closed. Live removal is rejected: persist and Apply an explicit empty
`output_limits: []` to disable restrictions. To require rules across fresh service
starts, keep the registered file provisioned; there is no separate persistent
"required identity" registry. A missing directory on a fresh start means no
configured restrictions.

Save requires write permission to the selected directory. Apply loads only the
service's configured directory; clients cannot request arbitrary service file
paths. GUI/offline validation does not replace authoritative active-map checks.

## Command enforcement and client feedback

For each queued command, GCM assembles a complete proposed group image from current
outputs and overlays selected slave slices. It evaluates every local and group-wide
rule against that merged image before copying any bytes. Each selected nonempty
output slice must be fully present; untouched slaves retain their current outputs.
An unknown slave-mask bit, truncated selected slice or failed predicate rejects
the **entire command**.
All selected outputs remain unchanged, including slaves whose predicates passed.
There is no clamping. These rules govern PDO writes, not independent SDO/FoE
operations or physical motion guarantees.

Existing `grcm_client_pdo_write()` still returns enqueue status. New APIs are:

- `grcm_client_pdo_write_tracked()`: enqueue and obtain a nonzero sequence token.
- `grcm_client_pdo_write_result()`: pending, accepted, rejected, or expired status;
  failed slave/rule ordinal, active rules version and rejected proposed bytes.
- `grcm_client_secure_rules_reload()`: request reload for a group's slave identity.
- `grcm_client_secure_rules_status()`: request state, result detail and active version.

The completion ring retains 256 results per group. Queue-overwritten commands and
expired results are reported as unconfirmed, never accepted. Rule ordinals are
zero based in the API and displayed one based by the console. The proposed group
bytes in a rejection let clients decode observed values using the applicable
schema. Acceptance means the service copied outputs to its EtherCAT image; it
is not confirmation that a drive moved or acknowledged the command.

The console tracks output results and displays rejection details and proposed
bytes. Its five-second display timeout means unconfirmed status; it does not
cancel a queued command. Reload status remains queryable until another request
replaces it.

Shared-memory data layout is now **7**, while the existing public ABI version and
existing function signatures remain unchanged. Deploy the rebuilt service,
client library and GUIs together and restart the service once for this layout
upgrade. Subsequent rule changes use Apply without service restart. Version-6
shared-memory clients cannot attach to version-7 segments.

## Verification

`secure_rules_test` tests shared semantic compilation and the actual service
write/reload methods using simulated slave buffers and isolated shared memory.
It covers signed/unsigned widths, inclusive bounds, nested and cross-rule
conflicts, branch reachability, malformed expressions, depth limits, active-map
mismatches, multi-slave atomic rejection, masks, current-output rejection,
successful live activation, failed-load retention, explicit disabling, duplicate
identity registrations, recorded proposed bytes and completion expiry.

`secure_rules_gui_test` runs offscreen and checks generated JSON, offline controls,
Explain linkage lines and disconnected conflicts. Existing GUI startup and IPC
regressions remain part of CTest. Real hardware startup, reconnect and motion
need a separate device test; these tests send no EtherCAT traffic.
