# EtherCAT Data Channels and Bounded SDO Slicing

**Date:** 2026-11-11
**Scope:** Why an SDO transfer blocks the bus, what the 1200 µs slice timeout
means, and what the current implementation does and does not guarantee.

---

## 1. EtherCAT has two independent data channels

| | **Process data (PDO)** | **Mailbox (SDO / CoE)** |
|---|---|---|
| Direction | Cyclic, every bus cycle | Acyclic, on demand |
| Handled by | **ESC hardware**, at wire speed | **Slave firmware / application software** |
| Delivery | One frame passes through all slaves; each slave copies its slice in/out | Store-and-forward handshake with one slave |
| Acknowledgement | Working counter (WKC) only | Explicit request → response frame |
| Latency | Tens of µs | Hundreds of µs to several ms |
| Typical use | Commands and feedback | Parameters, object dictionary, firmware update |

**PDO** is like a shared memory refreshed every millisecond. The master sends one
Ethernet frame; it passes through every slave, and each slave's ESC reads/writes
its own few bytes at hardware speed. The frame returns with a working counter.
The whole exchange is one frame and takes ~100–300 µs. This is the
`ecx_send_processdata()` / `ecx_receive_processdata()` pair in
`ECAdapter::pdoSyncProc()`.

**SDO** is like sending an email to one slave and waiting for a reply. The
payload is not handled by the ESC: it is written into a small mailbox memory and
the slave's firmware must wake up, parse it, access its object dictionary, and
write an answer back.

---

## 2. What one "mailbox exchange" actually does

When `ecx_SDOread()` or `ecx_SDOwrite()` is called, SOEM performs roughly:

```
master                                   slave
  │
  ├── ecx_mbxsend()  ── write request ──▶ mailbox-write memory
  │       (waits until the mailbox is empty;
  │        timeout EC_TIMEOUTTXM = 20 000 µs)
  │
  │                                slave firmware picks it up, accesses the
  │                                object dictionary, prepares the answer
  │                                (software, not synchronized to the
  │                                 master's 1 ms cycle)
  │
  ├── ecx_mbxreceive() ◀── poll status / read response ── mailbox-read memory
  │       loops until a response appears or the timeout expires
  │
  ▼
```

So one SDO is **several EtherCAT datagrams** (mailbox status read, mailbox
write, polling reads), not one frame. Each poll is itself a full EtherCAT frame
round trip.

Measured on the test hardware (SEENPIN servo + DexHand021Pro chain):

| operation | latency |
|---|---:|
| Successful SDO read of `0x1000:00` | 769–1047 µs |
| Aborted SDO write (`0xFFFF`) | ~1013 µs |
| 500 µs receive timeout | always `EC_TIMEOUT` (`-5`) |

The successful exchange takes roughly one full PDO cycle even though a PDO frame
itself takes only ~100–300 µs.

---

## 3. What "1200 µs block time" means

`ECAdapter::processSdoSlice()` passes:

```cpp
ecx_SDOread(..., cfg.sdoTimeoutUs);   // 1200 µs
```

SOEM forwards that value to `ecx_mbxreceive()`, the loop that waits for the
slave's **response**. Therefore:

> **1200 µs is the maximum time SOEM spends waiting for the slave's mailbox
> response in one exchange.** If the response does not arrive by then, SOEM
> returns `EC_TIMEOUT` (`-5`).

It is called the "block time" because while SOEM is inside that call, the PDO
thread — the only thread that drives the bus — is not sending process data. The
slice is how long the control loop is allowed to be occupied by this one
exchange.

The setting of 1200 µs is empirical: the measured successful exchange is
~769–1047 µs, so 1200 µs gives a small margin, while 500 µs was below the
mailbox latency and always failed.

The 273–441 µs "overrun" logged by `GCM4DR_DEBUG_START=1` is the part of the
~1 ms exchange that extends past the next 1 ms PDO deadline.

---

## 4. Caveats: the real worst case is larger than 1200 µs

### 4.1 The send side has its own, much larger timeout

Inside SOEM's `ecx_SDOread/write` the send call is hardcoded:

```c
wkc = ecx_mbxsend(context, slave, MbxOut, EC_TIMEOUTTXM);
```

and `EC_TIMEOUTTXM` is **20 000 µs (20 ms)**. If the slave's write mailbox is
full or busy, this wait is not bounded by the 1200 µs slice timeout at all. In
normal operation it returns quickly, which is why the measurements look good,
but it remains a residual worst case.

### 4.2 Large objects are transferred in segments

The mailbox is small — typically 128 B to 1 KB of usable payload, depending on
the slave. An SDO object larger than that is not sent in one exchange:

```
SDO read of a 2 KB object, mailbox payload 1 KB:

  init request  → init response  (total size + first chunk)
  segment 0 req → segment 0 resp
  segment 1 req → segment 1 resp
  ...
```

`ecx_SDOread/write` loops over those segments **inside one function call**, and
applies the same `timeout` value to **each** `ecx_mbxreceive`. One call can
therefore block for:

```
N × (send wait up to 20 ms + response wait 1200 µs)
```

not `1200 µs`. The slice bounds **one mailbox exchange**, not an
arbitrary-length SDO transfer.

The `0x1000` read in the test is *expedited* (4 bytes) — the best case. A
256-byte shared-memory payload is a single normal frame on a slave with a 1 KB
mailbox, but may already segment on a slave with a 128-byte mailbox.

---

## 5. What the current implementation guarantees

**Guaranteed**

- At most **one** SDO call per PDO cycle.
- The **response wait** of that call is capped at 1200 µs.
- No mutex, no separate SDO thread, no 700 ms stall, no priority inversion.
- Observed PDO gap: ~1.28 ms — one cycle plus a 0.3–0.44 ms overrun.
- A timed-out request is retried on later cycles (up to 3 attempts); an SDO
  abort or an invalid request completes immediately.

**Not hard-guaranteed**

- The 20 ms send-side wait when a slave's mailbox is busy.
- A segmented transfer can perform multiple exchanges in one call and take
  several milliseconds.

Relevant configuration (`ECAdapter::Config`):

```cpp
uint32_t sdoTimeoutUs    = 1200;  // max block time of one mailbox exchange
uint32_t sdoGuardUs      = 100;   // kept free before starting a slice
uint32_t sdoMaxAttempts  = 3;
uint32_t sdoRetryDelayMs = 2;
```

---

## 6. A fully hard-bounded design

To guarantee that the PDO thread never spends more than a fixed budget on SDO
per cycle, `ecx_SDOread/write` cannot be used as a black box. The replacement is
a **resumable CoE SDO state machine**:

1. Build and send the SDO request directly (`ecx_mbxsend` with a short timeout,
   e.g. 200 µs).
2. If the mailbox is busy, return to the PDO loop and retry next cycle.
3. Poll for the response with `ecx_mbxreceive` using a short timeout; if no
   response yet, return to the PDO loop and poll again next cycle.
4. For each segment, repeat — one step per cycle.
5. Handle the toggle bit, length, and abort codes per the CoE SDO protocol.

With this design, each cycle's SDO work is a small fixed step, and a 2 KB
transfer simply takes 2–3 cycles instead of stalling the bus. The cost is a
substantial protocol implementation (essentially a resumable version of
SOEM's SDO client) and higher SDO completion latency.

**Practical recommendation:** keep the current bounded-slice implementation for
expedited/small objects (the common control case, measured ~1 ms), and either:

- reject SDO requests larger than the slave's mailbox payload at the
  shared-memory boundary, or
- implement the state machine if large segmented transfers must not overrun a
  PDO cycle.

---

## 7. Where this lives in the code

| Item | Location |
|---|---|
| PDO cycle and SDO slice call | `ECAdapter::pdoSyncProc()` — `gecm/ECAdapter.cxx` |
| Bounded SDO slice | `ECAdapter::processSdoSlice()` — `gecm/ECAdapter.cxx` |
| SDO slice settings | `ECAdapter::Config` — `gecm/ECAdapter.hxx` |
| Receive timeout constant | `EC_TIMEOUT` = `-5` (SOEM `ec_type.h`) |
| Send timeout constant | `EC_TIMEOUTTXM` = 20 000 µs (SOEM `ec_options.h`) |
| SOEM SDO client | `contrib/soem/src/ec_coe.c` |
