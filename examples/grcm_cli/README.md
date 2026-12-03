# Java and Python GCM applications

These Linux examples parse the **public protobuf `SegmentDescriptor`** and use
`libgrcm_ipc_client` for System V discovery and synchronized PDO/SDO access.
Protobuf describes segment sizes, offsets and slave identity; PDO/SDO queue slots
are native ABI structures, **not serialized protobuf messages**. The C library
handles their atomics, locks and response matching. No private server headers
are needed. See `include/grcm_ipc.h`, `proto/gcm_ipc.proto` and
`docs/grcm-ipc-abi.md` for the contracts.

Both applications default to opening the primary group, printing its descriptor,
reading the selected slave's latest input slice and reading statusword SDO
`0x6041:0`. `--group NAME` selects a named group. They support ABI 1 / layout 6
and intentionally stop on connection errors; production clients should monitor
registry generation and reopen after topology changes/reconnects. No cyclic
command scheduler or device-specific motion controller is implemented.

The descriptor locates slave slices; it does **not** contain PDO object mapping
entries. Obtain actual mapping through SDO `0x1C12`/`0x1C13` and their referenced
mapping objects before constructing commands. Do not assume the PDF byte order.
A successful PDO enqueue is not confirmation of motion or device acceptance.

## Python

From repository root (requires Python 3.8+, protoc, protobuf runtime):

```sh
python3 -m venv /tmp/grcm-example-venv
/tmp/grcm-example-venv/bin/pip install -r examples/grcm_cli/python/requirements.txt
protoc -I proto --python_out=examples/grcm_cli/python proto/gcm_ipc.proto
/tmp/grcm-example-venv/bin/python examples/grcm_cli/python/client.py \
  --library "$PWD/cmake-build-debug/libgrcm_ipc_client.so" --slave 1
```

## Java

Requires 64-bit Linux, JDK 11+, Maven, and protoc. Generate from the same public
schema, then build/run (the generated outer class is `dexrobot.ipc.GcmIpc`):

```sh
protoc -I proto --java_out=examples/grcm_cli/java/src/main/java proto/gcm_ipc.proto
cd examples/grcm_cli/java
mvn compile
mvn -Djna.library.path="$PWD/../../../cmake-build-debug" exec:java \
  -Dexec.args='--slave 1'
```

JNA uses natural native alignment and the public fixed payload caps. The Java
example uses a 64-bit size_t binding and rejects other architectures. Use protoc
compatible with the protobuf runtime in pom.xml; the supplied dependency supports
the repository environment's protoc 3.x generation. Update both together for
newer generators.

## Explicit writes (both languages)

Options are identical:

- `--group 'SEENPIN Servo Driver'`: choose a product group.
- `--slave 1`: EtherCAT slave number, not zero-based group position.
- `--sdo-index 0x6081 --subindex 0`: choose the SDO object.
- `--sdo-write 'B8 0B 00 00'`: explicitly write numeric 3000, little endian.
  This is an encoding example, not a recommended device setting. Omit this
  option for a read. Read again to verify a write.
- `--pdo-write '...'`: provide the **entire selected-slave output slice** as
  hex bytes, with exactly its descriptor output length. Replace `...` with
  a valid device-specific image. Other slaves' bytes are copied from the latest
  master image, and the slave mask restricts application to the selected slave.

Writes affect real hardware; choose values using its supported protocol.
Output bytes persist in the master's cyclic exchange after this program exits.
Applications sharing a slave can overwrite each other's commands; establish
one controller per slave. This sample does not perform FoE transfers.

Run in the same host IPC namespace as GCM with access to the installed library.
A sandbox/container may hide both the server and its System V segments.

## License

The DexRobot-authored Python and Java example files, including their build and
requirements files, are licensed under [Apache-2.0](../../LICENSES/Apache-2.0.txt).
You may copy, modify, and incorporate them into proprietary applications,
subject to Apache-2.0 notice and redistribution requirements and the licenses
of dependencies such as JNA and Protobuf. Include the Apache license when
redistributing these examples or derivatives; do not assume this license
relicenses generated dependency code or other GCM server/GUI sources.
See [the project license scope](../../LICENSE.md).
