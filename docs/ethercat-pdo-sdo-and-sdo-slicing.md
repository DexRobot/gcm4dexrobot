# EtherCAT Data Channels and SDO Scheduling

**Date:** 2026-11-11
**Updated:** 2026-11-17 — SDO is now paced by the PDO thread through SOEM's
cyclic mailbox transport; the SDO thread no longer owns the bus.
**Scope:** Why an SDO transfer occupies the shared bus, how the cyclic mailbox
transport slices it into PDO cycles, what the timeouts mean, and what the
implementation guarantees.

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

When `ecx_SDOread()` or `ecx_SDOwrite()` is called, the CoE client performs
roughly:

```
master                                   slave
  │
  ├── write request ────────────────────▶ mailbox-write memory (SM0)
  │
  │                                slave firmware picks it up, accesses the
  │                                object dictionary, prepares the answer
  │                                (software, not synchronized to the
  │                                 master's 1 ms cycle)
  │
  ├── poll switch and read response ◀──── mailbox-read memory (SM1)
  │
  ▼
```

So one SDO is **several EtherCAT datagrams** (mailbox status/write, mailbox
read), not one frame. Each transfer is itself a full EtherCAT frame round trip.

Measured on the test hardware (SEENPIN servo + DexHand021Pro chain):

| operation | latency (blocking exchange) |
|---|---:|
| Successful SDO read of `0x1000:00` | 769–1074 µs |
| Aborted SDO write (`0xFFFF`) | ~880–1141 µs |
| 500 µs receive timeout | always `EC_TIMEOUT` (`-5`) |

The firmware/object-dictionary work inside the slave is what makes an exchange
take about one PDO cycle, even though the frame itself is only ~100–300 µs.

---

## 3. SDO scheduling model (current)

SDO remains **non-real-time and synchronous from the client's point of view**,
but it is no longer executed on the bus by the SDO thread.

### 3.1 The PDO thread owns the bus

The PDO thread is the **only** thread that transmits EtherCAT datagrams in
normal operation. After each process-data exchange it performs a bounded number
of mailbox steps:

```cpp
ecx_send_processdata(&bus.ctx);
wkc = ecx_receive_processdata(&bus.ctx, EC_TIMEOUTRET);

// Bounded by sdoMailboxOpsPerCycle and the guard before the next send.
serviceSdoMailbox(nextPdoTime + cycle);
```

`serviceSdoMailbox()` calls SOEM's `ecx_mbxhandler(&bus.ctx, 0, 1)` and:

- moves at most `sdoMailboxOpsPerCycle` mailbox datagrams (default **1**);
- stops early when less than `sdoMailboxGuardUs` (default **200 µs**) remains
  before the next process-data send;
- runs for every cycle while the cyclic transport is enabled, even when no SDO
  request is queued, so unsolicited CoE traffic and late responses are drained
  instead of being mistaken for the next request's response.

SOEM maps each slave's `SM1STAT` byte into the process image when the PDO
mapping is created (`ecx_config_map_group()`). The byte is refreshed by the
process-data receive, so the handler can see whether a response is waiting
**without issuing a datagram**. A mailbox step is only sent when there is
something to move.

### 3.2 The SDO thread only waits

`ECAdapter::sdoProc()` still processes one client request at a time, but with
the cyclic transport enabled it:

- calls `ecx_SDOread()` / `ecx_SDOwrite()` normally;
- SOEM's cyclic mailbox path enqueues the request and waits on an in-process
  mailbox queue instead of accessing the port;
- takes **no** `BusMutex` — there is no bus access from this thread to protect.

The enabling call is `ecx_slavembxcyclic(&bus.ctx, slave)`, executed for every
slave with a usable mailbox after the PDO mapping is built.

The effective priority order is therefore structural, not scheduler-dependent:

1. process-data send/receive in `pdoSyncProc()`;
2. bounded mailbox steps in the leftover part of the same cycle;
3. the SDO thread, which only consumes whatever the mailbox steps delivered.

### 3.3 Latency and rate

An exchange needs a handful of mailbox steps (enqueue request, observe the
response byte, read the response). With one step per 1 ms cycle, a
single-object transfer completes in about **1–2 ms** on the test hardware,
including the slave's firmware latency (measured 1.29 ms for a successful
read, 1.76 ms for an aborted 1-byte write, and 1.87 ms for an aborted
256-byte write). That comfortably
supports the normal **100 Hz** SDO rate and still leaves PDO untouched.

Higher SDO rates are possible without changing the architecture:

- raise `mailbox_ops_per_cycle` (1–8) to spend more of each cycle on the
  mailbox;
- shorten the PDO cycle (the SDO step rate then rises with it);
- use the asynchronous client API (`grcm_client_sdo_push/next`) so the caller
  does not block.

### 3.4 Segmentation

Segmented transfers (objects larger than the mailbox payload) are now allowed.
Each request/response segment is one or more mailbox steps, so a large object
spreads across many PDO cycles instead of holding the bus for the whole
transfer. The IPC payload cap remains `sdo_data_bytes` (default 256 bytes,
compile-time maximum 256).

### 3.5 Fallback: blocking exchange

The old model is retained as a fallback when the cyclic transport is not
available — for example if a slave has no mapped mailbox status, or when PDO is
not being listened to. In that case the SDO thread takes the
priority-inheritance `BusMutex` for one `ecx_SDOread()`/`ecx_SDOwrite()` and is
bounded by `sdoBlockingTimeoutUs` (default **1200 µs**) plus SOEM's send wait
(`EC_TIMEOUTTXM`, **2000 µs**). A fallback exchange can delay PDO by ~1–3.2 ms;
it is logged as `blocking` in the SDO debug line, while the normal path logs
`cyclic`.

### 3.6 Timeouts

| timeout | default | meaning |
|---|---:|---|
| `cyclic_timeout_us` | 20 000 µs | per-response wait in cyclic mode; must span several PDO cycles |
| `blocking_timeout_us` | 1 200 µs | per-response wait in the fallback path |
| `EC_TIMEOUTTXM` | 2 000 µs | SOEM mailbox send wait (CMake cache); queue service latency in cyclic mode |
| `mailbox_guard_us` | 200 µs | PDO-thread margin before the next send |

The client-side timeout (`grcm_client_sdo_transfer(..., timeout_ms)`) is chosen
by the caller. In cyclic mode use **at least 50 ms**; 100 ms is a comfortable
default for control-plane work. A client timeout does not stop the server's
exchange; the response is published when it completes, and a late response is
drained before the next request.

---

## 4. What the implementation guarantees

**Guaranteed (cyclic transport active)**

- The PDO thread is the sole bus owner; SDO never delays a process-data send
  beyond the configured guard.
- At most one in-flight SDO transfer; the dedicated thread processes requests
  serially.
- The client blocks until the response (or its own timeout).
- Mailbox work is bounded per cycle: `sdoMailboxOpsPerCycle` datagrams (at most
  one extra due to SOEM's handler loop) plus the guard.
- Segmented transfers are cycle-sliced; they do not multiply a single bus hold.
- No priority inversion on the bus, because only one thread uses it.

**Still not guaranteed**

- Zero SDO latency: latency is quantized to PDO cycles and includes slave
  firmware time.
- A responsive slave: the configured timeouts still apply.
- PDO timing if a mailbox datagram itself fails and SOEM spends its internal
  `EC_TIMEOUTRET` (2 ms) retrying. This is a fault path; the PDO exchange would
  also be failing in that state.
- The fallback path still holds the bus for one blocking exchange.

---

## 5. Configuration

`/etc/dexrobot/gcm4dr.ini` (installed as `.example`, created from the example
only when absent):

```ini
[sdo]
cyclic_mailbox        = 1      # 0 = legacy blocking exchange
mailbox_ops_per_cycle = 1      # 1..8 mailbox datagrams per PDO cycle
mailbox_guard_us      = 200    # stop this close to the next PDO send
cyclic_timeout_us     = 20000  # per-response wait, cyclic mode
blocking_timeout_us   = 1200   # per-response wait, fallback mode
```

`cyclic_mailbox = 1` is the default. With `mailbox_ops_per_cycle = 1` the
mailbox consumes roughly one datagram per cycle at most; PDO slack remains
large at 1 kHz. Raising it trades PDO slack for SDO throughput.

---

## 6. Where this lives in the code

| Item | Location |
|---|---|
| SDO worker thread | `ECAdapter::sdoProc`, `startSdoWorker`, `stopSdoWorker` |
| Cyclic mailbox enable | `ECAdapter::start()` → `ecx_slavembxcyclic()` |
| Mailbox pacing | `ECAdapter::serviceSdoMailbox()`, called from `pdoSyncProc()` |
| PDO cycle | `ECAdapter::pdoSyncProc` |
| Blocking fallback | `ECAdapter::sdoProc` (`BusMutex`, `sdoBlockingTimeoutUs`) |
| Bus mutex | `ECAdapter::BusMutex`, `Bus::mtx` |
| Blocking client API | `grcm_client_sdo_transfer` |
| Cyclic timeout | `ECAdapter::Config::sdoCyclicTimeoutUs` (20 ms) |
| Send timeout | `EC_TIMEOUTTXM` (2 ms, CMake) |
| SOEM mailbox engine | `ecx_mbxhandler`, `ecx_slavembxcyclic`, `ec_mbx*queue` |
| SOEM SDO client | `contrib/soem/src/ec_coe.c` |

---

## 7. How to verify

- Debug log line per SDO: `SDO read|write seq=N cyclic|blocking native=N
  elapsedUs=N`. In cyclic mode `elapsedUs` includes the cycle quantization.
- PDO gap measurement from the shared-memory frame timestamps or `GRCMShmInfo`.
  With the cyclic transport, issuing SDOs should not widen the maximum gap
  beyond normal scheduler jitter. On the test rig, two back-to-back SDOs
  produced `maxPdoGap=1142 µs` (previously 1882–2079 µs), while both transfers
  still completed (`cyclic`, 1.29 ms and 1.76 ms).
- `startDebug("cyclic mailbox slaves=N ...")` at startup confirms how many
  slaves use the transport. If it reports 0, SDO is on the blocking fallback.
