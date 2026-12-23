# GCM device schema convention, version 1

Example: `examples/tools/client/DexHand021Pro_V1.1.schema.json`, derived from the previously supplied V1.1
ESI and user-protocol exports. Those source files are no longer bundled;
`config/esi/` was removed because server-side ESI validation is unsupported.

A schema describes one EtherCAT slave, not an entire product group. Directions
use the master's perspective: `pdo.input` is slave TxPDO; `pdo.output` is slave
RxPDO. All byte offsets start at zero within that slave's direction slice.
The JSON is UTF-8. Indices and identity numbers are strings such as `0x6000`;
subindices and offsets are decimal JSON integers. All arrays retain wire order.

Required root properties:

- `schema_version`: integer 1.
- `name`: human-readable device/schema name.
- `byte_order`: `little`.
- `identity`: `vendor_id`, `product_id`, `revision` hexadecimal strings.
- `pdo`: `input` and `output`, each with `size_bytes` and `fields`.
- `sdo`: array of independently addressed object descriptions.

Each PDO field has `index`, `subindex`, `offset_bytes`, `bit_length`, `field`
(short display label), `type`, and `meaning` (human-readable explanation).
Types are `int8`, `uint8`, `int16`, `uint16`, `int32`, `uint32`, `int64`,
`uint64`. Version 1 requires byte-aligned, contiguous fields covering the entire
slice; it does not support fractional-byte entries. Field type and width must
agree. Object/subindex pairs must be unique per direction.

Each SDO field uses the same properties except `offset_bytes`, which is absent:
SDO objects are independently addressed. It additionally requires `access`
(`ro`, `rw`, or `wo`). SDO `bit_length` describes one subentry, not an entire
record. The example includes all subentries of ESI objects 0x8010–0x8120,
including subindex zero; reserved entries remain explicitly described.

Optional descriptive metadata: `unit`, `scale` (physical = raw × scale), `enum`
(decimal-string values to descriptions), `bit_fields` (array of `bit` and
`meaning`), `sources`, and `notes`. These are documentation metadata in the
current GUI: they do not execute expressions or automatically scale bytes.
ID-dependent tactile interpretation and firmware caveats remain in `meaning`.

## Loading in GCMCliConsoleGUI

Connect and wait for active mappings to finish loading, or use Read CoE info.
Click Load Schema beside a slave and select the JSON. The GUI checks JSON syntax,
version, byte order, identity including exact revision, direction sizes, field
shapes, contiguous offsets, types/widths, uniqueness, SDO access, and exact active
PDO mapping agreement. Files over 4 MiB are rejected. A failed load preserves the
previous schema. A schema never remaps a device or writes PDO/SDO data.

Accepted schemas are scoped to that connected slave and cleared on reconnect.
Input labels and Meaning use the schema descriptions; output labels and the
read-only Comment column do likewise. Output Value remains editable. SDO
metadata is displayed on the SDO page for the selected slave/index/subindex,
including field name, type, access, meaning and optional units, enum and bit
definitions. Complete-access requests are marked as record transfers rather
than single-subentry transfers. Descriptions do not automatically issue reads
or writes or enforce device access permissions.

An ESI's declared identity may differ from deployed firmware. The supplied V1.1
file declares product 0x00000002, revision 0x00000001; do not silently relax
identity checks if a device differs. Establish firmware/layout compatibility
before creating a schema for that identity.

## CoE reads and schema-only labels

The GUI no longer contains a fixed CoE test-object list or device-specific
PDO label/meaning switches. Without a loaded schema, PDO labels use neutral
placeholders. Read CoE info reads the selected slave's schema SDO entries,
skipping `access: wo` and `deprecated: true`. This is an explicit batch read;
PDO mapping discovery remains independent and requires no JSON schema.

Per-slave cached SDO readbacks follow the visible PDO selection. Changing the
selection does not initiate bus traffic. Tables resize columns when schemas or
mappings change, while raw byte editing and manual SDO transfers remain available.

The SEEPIN example is
[Seepin-Servo-Driver.schema.json](../../../examples/tools/client/Seepin-Servo-Driver.schema.json).
The DexHand example is
[DexHand021Pro_V1.1.schema.json](../../../examples/tools/client/DexHand021Pro_V1.1.schema.json).
Optional `states` metadata describes masked status matches (`mask`, `value`,
`meaning`); `deprecated` flags unavailable entries. Bitfield metadata may use
`bit` for one bit or `lsb` and `bit_length` for a range. These remain descriptive
metadata; PDO Meaning displays the schema's explanation rather than executing a
device-specific decoder. SDO descriptions display enum/bitfield/state metadata.
Root `sdo_commands` can document command-code meanings and caveats; the GUI does
not execute or automatically display that separate command catalogue.

## Example schema licensing

DexRobot-authored JSON examples in `examples/tools/client/` are Apache-2.0.
Their root `license` and `copyright` properties identify the grant; these
metadata properties do not alter field validation. Include the Apache license
and preserve applicable notices when distributing copies or modifications.
The root project LICENSE.md defines the scope; server/GUI licensing is unchanged.

## Graphical authoring tool

Build `GCMSchemaJsonEditor` with the optional Qt GUI tools. Its Linux installed name
is `gcm-schema-json-editor`; Windows setup includes `GCMSchemaJsonEditor.exe`.
PDO input, PDO output and SDO tabs provide editable field tables, add/remove,
move up/down and PDO offset/size recalculation. Edit identity, root metadata and
sizes in Identity / complete JSON and explicitly Apply JSON to tables.
The extra JSON column preserves optional field metadata, including unknown keys.
Refresh JSON shows current table data and discards unapplied raw text edits.
Save/Save As validates the schema and uses atomic replacement; invalid files can
be opened for repair. Unsaved changes prompt before New/Open/close. No hardware
connection is made. Live identity and PDO agreement are checked by the console,
not the standalone editor. Structural validation does not certify the accuracy
of units, meanings, mode support or vendor-specific metadata.

## PDO secure rules

A slave's context menu offers **Load Schema** and **Secure Rules**. The latter
opens a tree editor with named reject rules, AND/OR groups, mapped-object
predicates, inclusive minimum/maximum values, Open, Save, Save As, Explain and
Apply to Service. The standalone schema editor has the same offline authoring
action. Saving returns generated `output_limits` trees to its schema; its normal
schema Save also validates those trees. The offline editor never contacts a bus.

A service rule document adds a canonical `device_key`:
`0xVVVVVVVV:0xPPPPPPPP:0xRRRRRRRR`. The key must match the connected identity
and an enabled matching product declaration in devices.ini, including revision.
Files live in `secure-rules/` beside the effective inventory (default
`/etc/dexrobot/devices.ini`). Filenames such as `control-board.json` are labels;
one identity is registered once, and duplicate registrations are errors.
The console shows the inventory path advertised by the service.

```json
{
  "output_limits": [{
    "id": "thumb-angle-range",
    "policy": "reject",
    "rule": {
      "operator": "AND",
      "rules": [
        {"slave": 3, "device_key": "0x000012A9:0x00000002:0x00000001",
         "index": "0x7000:0x03", "max": 50},
        {"slave": 3, "device_key": "0x000012A9:0x00000002:0x00000001",
         "index": "0x7000:0x04", "max": 30},
        {"slave": 3, "device_key": "0x000012A9:0x00000002:0x00000001",
         "index": "0x7000:0x05", "min": -20}
      ]
    }
  }]
}
```

Rule files include `schema_version: 1`, `byte_order: "little"` and the complete
`pdo.output` size and typed field list. The service validates the schema against
actual RxPDO assignments before activation. Bounds are raw integers, unaffected
by `scale`, and must fit both the field type and JSON's exact integer range.
Unknown keys in expressions, invalid shapes, ambiguous objects, contradictory or
unreachable explicit branches and excessive complexity reject the whole document.
Explain highlights conflicts as disconnected expressions, with an explicit
rejection message. All named rules are combined with AND.

**Save** persists JSON. **Apply to Service** activates a validated snapshot at a
PDO-cycle boundary for all matching identities in the connected interface/group,
without restarting GCM. A failed reload or current-output conflict retains the
old rules. A rejected output command changes none of its selected slave outputs.
The console displays asynchronous acceptance/rejection results. Loading an ordinary
schema for labels does not activate restrictions. Save needs directory write
permission; Apply reads the service's inventory-relative rule directory.

For group-wide rules, the rule document also carries `group_outputs`: output
schema bindings with the EtherCAT slave ID, exact vendor/product/revision
`device_key`, group byte offset, local output size and typed fields. Every leaf
predicate names its `slave`, `device_key` and `index` (`0xIIII:0xSS`), so object
indices repeated on different slaves remain unambiguous. The service verifies
all bindings against the live group before compiling. A PDO command is checked
against the merged proposed image for the whole group; if any coupled rule fails,
none of its selected slave outputs are written.

The [complete design and operational guide](../../pdo-output-limits-expression-design.md)
documents grammar, validation budgets, failure policy, command-result APIs and
the shared-memory version-7 upgrade. An illustrative full output-schema rule file
is [control-board.json](../../../examples/tools/client/secure-rules/control-board.json).
