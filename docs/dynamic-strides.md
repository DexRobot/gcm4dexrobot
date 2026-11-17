# Dynamic Slot Strides — Implementation Advice

**Date:** 2026-11-16
**Status:** Advice / design only. Option A (runtime depths with fixed
compile-time slot strides) is implemented; this document describes Option B.

---

## 1. Why consider dynamic strides

The current slot types contain maximum-size arrays:

```cpp
struct PdoFrame {
    uint64_t sequence;
    int64_t  timestampUs;
    uint32_t wkc;
    uint16_t inputLength;
    uint16_t outputLength;
    uint8_t  inputs[1024];   // MAX_PDO_INPUT_BYTES
    uint8_t  outputs[512];   // MAX_PDO_OUTPUT_BYTES
};
```

`sizeof(PdoFrame)` is 1560 bytes regardless of the configured
`pdo_input_bytes` / `pdo_output_bytes`. A configuration with 64/32-byte
payloads still pays 1560 bytes per entry. Dynamic strides make the slot size
follow the configured payload limits.

At the current defaults, the input ring dominates:

```
30000 * 1560 = 46.8 MB
```

A deployment that only needs 30 s of a 64-byte input can reduce this to:

```
30000 * (header 24 + 64 + 32, aligned) ~= 3.6 MB
```

## 2. Proposed slot model

Keep a fixed-size, 8-byte-aligned header at the start of every slot, followed
by variable payload bytes.

```
Pdo input slot:
  [ sequence u64 ][ timestamp i64 ][ wkc u32 ][ inLen u16 ][ outLen u16 ]
  [ inputs: pdoInputBytes ][ outputs: pdoOutputBytes ][ pad to 8 ]

Pdo output slot:
  [ sequence u64 ][ timestamp i64 ][ slaveMask u64 ][ outLen u16 ][ reserved u16 ]
  [ outputs: pdoOutputBytes ][ pad to 8 ]

SDO request slot:
  [ sequence u64 ][ status i32 ][ native i32 ][ slave u16 ][ index u16 ]
  [ subindex u8 ][ read u8 ][ CA u8 ][ pad u8 ][ dataLen u16 ]
  [ data: sdoDataBytes ][ pad to 8 ]

SDO response slot:
  [ slotSequence u64 ][ requestSequence u64 ][ timestamp i64 ]
  [ status i32 ][ native i32 ][ slave u16 ][ index u16 ]
  [ subindex u8 ][ read u8 ][ dataLen u16 ]
  [ data: sdoDataBytes ][ pad to 8 ]
```

Formulas (computed by the owner at startup):

```
stride = alignUp(sizeof(FixedHeader) + inputBytes + outputBytes, 8)
```

Store every `stride` in the shared header and in `SegmentDescriptor`; the
descriptor already has `pdo_slot_stride`, `pdo_output_slot_stride`,
`sdo_slot_stride`, `sdo_response_slot_stride`, so clients can adapt.

The seqlock field (`sequence`) must remain at offset 0 of each slot and
naturally 8-byte aligned.

## 3. Accessor redesign

Replace struct arrays with views/offsets:

```cpp
struct PdoFrameView {
    uint64_t sequence;
    int64_t  timestampUs;
    uint32_t wkc;
    std::span<const uint8_t> inputs;
    std::span<const uint8_t> outputs;
};
```

- Producer writes the fixed header at `slot`, then the payload at
  `slot + sizeof(Header)`, then publishes `sequence`.
- Reader copies the fixed header and payload bytes using the runtime lengths;
  verify the seqlock before and after.
- Use `offsetof`/`static_assert` for header offsets and `alignof` for payload
  starts.
- Avoid `reinterpret_cast` to a variable-size struct; use byte pointers and
  `memcpy` with the descriptor lengths.
- Bounds-check every length against `segment_size` and the configured caps
  before copying.

C++ public API can return `std::span` views; the C ABI cannot.

## 4. C ABI compatibility

The public C structs should stay maximum-size for source compatibility:

```c
typedef struct grcm_pdo_frame {
    ...
    uint8_t inputs[GRCM_MAX_PDO_INPUT_BYTES];
    uint8_t outputs[GRCM_MAX_PDO_OUTPUT_BYTES];
} grcm_pdo_frame;
```

- `grcm_client_pdo_next()` copies only the valid lengths; callers must use
  `input_length`/`output_length` from the descriptor/config.
- Optionally add view-style functions:
  ```c
  typedef struct grcm_pdo_view {
      const uint8_t *inputs;
      size_t input_length;
      const uint8_t *outputs;
      size_t output_length;
      ...
  } grcm_pdo_view;
  grcm_result grcm_client_pdo_next_view(grcm_client_t *,
                                        uint64_t *cursor,
                                        grcm_pdo_view *out);
  ```
  The view is valid until the next call or slot overwrite; document lifetime.
- Or bump the ABI and make structs variable-size via caller-provided
  buffers — more disruptive.

## 5. Validation and versioning

- Owner: `stride >= sizeof(Header)`, payload offsets within stride, total
  segment size within caps and without overflow.
- Client: `stride` and offsets from the descriptor must be within
  `segment_size`; reject unknown `data_layout_version`.
- Bump `data_layout_version` when the slot layout changes (the current value
  is 5).
- Keep `pdo_layout_version` / `sdo_layout_version` for semantic editions; they
  are independent of the stride change.

## 6. Performance and real-time considerations

- Pointer/offset arithmetic is cheap; the main cost is `memcpy` of the same
  bytes that a struct assignment would copy.
- Smaller strides improve cache locality for the 30 s input ring.
- Keep the seqlock and payload in the same cache line where possible; avoid
  false sharing between slots.
- Do not add variable-size C++ objects or allocations to the hot path.

## 7. Migration plan

1. Introduce header/view accessors while keeping the current fixed layout;
   no ABI change, tests still pass.
2. Add runtime strides to `GCMServerRWMemConfig`, the header and descriptor;
   owner computes them. Keep fixed slot structs for one release if needed.
3. Switch the producer/consumer to offset-based access; bump
   `data_layout_version`.
4. Update the C ABI library and reference tools; add view APIs if desired.
5. Extend tests: small/large payloads, stride validation, torn-read retries,
   output ring, SDO rings.
6. Update `docs/grcm-ipc-abi.md` with the new slot formulas.

## 8. Recommendation

Implement Option B only if:

- memory footprint must shrink with configured payloads, or
- deployments need materially different per-slave payload sizes and the
  maximum-sized slots waste too much memory, or
- the input ring depth grows beyond what the fixed 1560-byte stride can afford.

Otherwise Option A (runtime depths, fixed strides) is sufficient for most
deployments and carries far less ABI risk.
