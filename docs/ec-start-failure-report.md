# GCM4DexRobot — Intermittent `ECAdapter::start()` Failure

**Date:** 2026-11-11 (host local time)
**Component:** `gecm/ECAdapter.cxx`, `gecm/ECAdapter.hxx`
**Hardware:** Realtek RTL8153 USB Ethernet (`enx00e04c5934c8`), 4 EtherCAT slaves
**Result:** Fixed. `start()` now succeeds in 8/8 consecutive hardware runs; the
main loop is reached and SIGTERM exits cleanly.

---

## 1. Executive summary

`ECAdapter::start()` failed intermittently (roughly 40–75 % of runs). Every
failure made `main()` return before the `while (g_stopRequested == 0)` loop, which
is why the loop body appeared never to execute.

Two defects were found:

1. **The OPERATIONAL state request was sent once and never retried.**
   `ecx_writestate(&ctx, 0)` broadcasts "go to OP" to the whole chain, but the
   broadcast write's working counter varied between 0 and 4 (4 = all slaves
   acknowledged). When the DexHand node missed that single frame, it stayed in
   SAFE_OP and `start()` gave up after 100 ms.
2. **`slaves` was a `std::map` keyed by vendor ID**, so the two identical
   SEENPIN servos collapsed to one entry and the two identical DexHand nodes
   collapsed to one. The OP polling loop therefore stopped as soon as one device
   of each type was operational, and `pdoSyncProc()` only serviced half the
   chain.

Fixes: retry the OP request until all slaves acknowledge, track every slave in a
vector, require the whole chain to reach OP, remove a duplicate `ecx_init()`,
and add diagnostics for future failures.

---

## 2. Symptom

- The program printed `Waiting for EtherCAT slave devices to establish connection......`
  and then exited with code 1. `Running......` (the main loop) never appeared.
- `main()` only reaches the loop after `adapter->start()` returns `true`, so an
  intermittent failure here exactly matches "the statements inside the loop were
  never executed".
- Failures were silent: `fail()` recorded an `ErrorInfo` but nothing printed it.

Initial informal rate: 2 successes out of 5 runs.

---

## 3. Investigation

### 3.1 Reproduction harness

Each attempt was launched as root, given time to reach either the main loop or a
failure exit, then stopped with SIGTERM:

```bash
B=build/bin/Debug/GCM4DexRobot
for n in $(seq 1 10); do
  sudo "$B" -i enx00e04c5934c8 > /tmp/start-$n.log 2>&1 & pid=$!
  # wait up to 6 s, then SIGTERM if still alive
  ...
  wait $pid; echo "run $n: exit=$?"
done
```

### 3.2 Instrumentation

Two additions were made to `ECAdapter.cxx`:

- `reportFailure()` — always prints the failure `ErrorInfo` (message, code,
  stage, domain, detail, remedy) instead of leaving it silent.
- `GCM4DR_DEBUG_START=1` — env-gated milestone tracing:
  `ecx_init`, slave inventory, `config_init`/`config_map`, SAFE_OP, and every OP
  attempt with per-slave state, process-data WKC, and OP-write WKC.

### 3.3 First finding: the failure is always the OP transition

Batch of 10 instrumented runs: 6 succeeded, 4 failed, and all four failures were
identical and at the same place:

```
[start] config_init slaveCount=4
[start] config_map ok, expectedWkc=12, mapped=2
[start] SAFE_OP reached
[start] OP attempt 0..9: s3=0x0004/AL=0x0000 s1=0x0004/AL=0x0000
[start] FAILED: no slave reached OPERATIONAL (stage=6)
```

`0x0004` is SAFE_OP, `0x0008` is OPERATIONAL, and `AL=0x0000` means the slaves
reported no error. The chain and PDO mapping were fine; only the final state
transition failed.

### 3.4 Second finding: the OP broadcast write has a variable WKC

The next batch added the working counter of the OP write (`opWriteWkc`) and the
process-data cycle WKC:

| run | opWriteWkc | first cycle WKC | outcome |
|----:|-----------:|----------------:|---------|
| 1 | 2 | 12/12 | OK |
| 2 | 3 | 12/12 | OK |
| 3 | 4 | 12/12 | OK |
| 4 | 4 | 12/12 | OK |
| 5 | 1 | 12/12 | OK (only one slave went OP) |
| 6 | 2 | 12/12 | OK |
| 7 | **0** | 12/12 | **FAIL** |
| 8 | **1** | 12/12 | **FAIL** |

The process-data WKC was always 12/12, so the receive path, mapping and slave
responses were healthy. Only the AL-control broadcast was unreliable: it was
acknowledged by 0–4 of the 4 slaves.

### 3.5 Why that is fatal in the old code

The OP request was issued exactly once, outside the polling loop:

```cpp
bus.ctx.slavelist[0].state = EC_STATE_OPERATIONAL;
ecx_writestate(&bus.ctx, 0);          // WKC ignored, never retried

for (int i = 0; i < 10; ++i)          // only re-reads state, ~100 ms total
{
    ecx_send_processdata(&bus.ctx);
    ecx_receive_processdata(&bus.ctx, EC_TIMEOUTRET);
    ecx_readstate(&bus.ctx);
    ...
}
```

If the single write was lost, no amount of polling could make the slaves
transition. The 10 × 10 ms window was also far shorter than SOEM's own
`EC_TIMEOUTSTATE` (2 s).

### 3.6 Third finding: the `slaves` container dropped duplicate devices

The slave inventory showed two pairs of identical devices:

```
slave 1: vid=16719872 (0x00FF2000) SEENPIN Servo Driver
slave 2: vid=16719872 (0x00FF2000) SEENPIN Servo Driver
slave 3: vid=1                  DexHand021Pro
slave 4: vid=1                  DexHand021Pro
```

but the container was keyed by vendor ID and deduplicated:

```cpp
std::map<uint32_t, EcSlaveInfo> slaves;
...
if (!slaves.contains(sl.eep_man))
    slaves.emplace(sl.eep_man, std::move(info));
```

so `mapped=2` instead of 4. Confirmed consequences:

```
OP attempt 1: s1=0x0008 s2=0x0004 s3=0x0008 s4=0x0008
```

The polling loop stopped as soon as slaves 1 and 3 were OP (the only tracked
entries), leaving slave 2 behind; `pdoSyncProc()` likewise called
`onWrite`/`onRead` only for slaves 1 and 3.

---

## 4. Fixes

### 4.1 Retry the OPERATIONAL request (primary fix)

The broadcast write is re-asserted on every iteration until the whole chain is
operational, for up to ~2 s:

```cpp
constexpr int OP_MAX_ATTEMPTS = 200;   // ~2 s with the 10 ms backoff

for (int i = 0; i < OP_MAX_ATTEMPTS; ++i)
{
    bus.ctx.slavelist[0].state = EC_STATE_OPERATIONAL;
    const int opWkc = ecx_writestate(&bus.ctx, 0);

    ecx_send_processdata(&bus.ctx);
    const int wkc = ecx_receive_processdata(&bus.ctx, EC_TIMEOUTRET);
    ecx_readstate(&bus.ctx);

    allOp = true;
    for (int s = 1; s <= bus.ctx.slavecount; ++s)
        allOp = allOp &&
            ((bus.ctx.slavelist[s].state & 0x0F) == EC_STATE_OPERATIONAL);

    if (allOp)
        break;

    std::this_thread::sleep_for(std::chrono::milliseconds(10));
}
```

### 4.2 Track every slave, not one per vendor

`slaves` changed from `std::map<uint32_t, EcSlaveInfo>` (keyed by `eep_man`) to
`std::vector<EcSlaveInfo>`, and insertion is unconditional:

```cpp
slaves.push_back(std::move(info));
```

All loops in `start()`, `teardownBus()` and `pdoSyncProc()` were updated to
iterate the vector.

### 4.3 Require the whole chain to be operational

The success test changed from "at least one mapped slave is OP" (`anyOp`) to
"every slave in the chain is OP" (`allOp`). A partial chain leaves process data
invalid and is now reported as a failure with every slave's state and AL status:

```
not all slaves reached OPERATIONAL
  detail: slave1 state=... /AL=... slave2 state=... ...
```

### 4.4 Remove the duplicate `ecx_init()`

The constructor called `ecx_init()`, then `start()` called `ecx_init()` again
without closing. That created a second AF_PACKET socket on every run, set
promiscuous mode twice, re-initialized the port's mutexes, and leaked the first
socket (the constructor-opened bus was never `ecx_close()`d). The constructor is
now empty; `start()` is the only opener.

### 4.5 Diagnostics

- `fail()` and `requestState()` now print the full `ErrorInfo` to stderr, so
  future start failures are no longer silent.
- `GCM4DR_DEBUG_START=1` prints slave inventory, mapping/WKC and every OP
  attempt.

---

## 5. Verification

| stage | runs | success |
|---|---:|---:|
| Baseline, failure reporting only | 10 | 6 |
| With WKC diagnostics | 8 | 6 |
| After OP retry | 10 | 10 |
| After removing duplicate `ecx_init()` | 8 | 8 |
| After vector + all-slave OP requirement | 8 | 8 |

Final run (all four slaves operational, main loop reached):

```
[start] config_init slaveCount=4
[start] config_map ok, expectedWkc=12, mapped=4
[start] SAFE_OP reached
[start] OP attempt 0 ... s1=0x0004 s2=0x0004 s3=0x0004 s4=0x0004
[start] OP attempt 10 wkc=12/12 opWriteWkc=4:
        s1=0x0008 s2=0x0008 s3=0x0008 s4=0x0008
Running......
Running......
Running......
```

SIGTERM during the running loop still exits with code 0 and tears the bus down.

---

## 6. How to reproduce / diagnose

```bash
# normal run
sudo ./build/bin/Debug/GCM4DexRobot -i enx00e04c5934c8

# verbose start diagnostics
sudo GCM4DR_DEBUG_START=1 ./build/bin/Debug/GCM4DexRobot -i enx00e04c5934c8
```

What to look for:

- `opWriteWkc` below `slavecount` means the OP broadcast was only partially
  acknowledged; the retry loop handles it.
- Slaves stuck at `0x0004` with `AL=0x0000` were never told to go to OP.
- A non-zero `AL` status code points at a real slave/configuration fault.

---

## 7. Related issues not addressed here

These were observed during the investigation but are outside the scope of the
start failure:

- `pdoSyncProc()` shares `bus.mtx` with future SDO traffic and invokes user
  callbacks while holding it; it also has no real-time scheduling or CPU
  affinity. See the separate real-time discussion.
- The main-thread busy loop and the PDO thread both spin; on a small core count
  they compete for CPU.
- The DC phase trim is a slow phase-only controller with a fixed 200 µs SYNC0
  shift; it does not compensate for host/DC frequency offset.
