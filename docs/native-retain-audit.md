# Native NOVRAM retain: verification boundary

The Linux toolchain generates the NOV-DP-RAM and SPI adapter configuration and
contains a bounded, owned, CRC-protected two-slot journal. Physical persistence
on the CX7000 has **not been verified**. Production builds refuse native retain
reads and writes, before changing the firmware cache or the device, and report
`NativeRetainError::persistence_unverified`. This is not a completed persistence
feature.

`CX7000_EXPERIMENTAL_NATIVE_RETAIN_WRITES` enables the unverified direct SPI read
and write transport solely for isolated, explicitly authorized hardware probes. The normal
compiler, installed resources and normal build targets must not define it. This
switch does not establish a physical flush or backup guarantee. No cached bytes
are presented as a confirmed physical backup by the default implementation. Synthetic journal and ARM
runtime tests use a separately named transport model and do not exercise it.

## Observed firmware behavior

The checked firmware profile exposes an 8192-byte addressable SPI-backed window.
Its startup state machine reads sixteen 512-byte blocks at offsets 0 through
0x1e00 into a RAM cache. The native read interface then copies from that cache.
The write interface accepts offsets through 8191 and sends aligned 32-byte
transactions. It updates the cache before the transactions finish. Several lock,
transaction-start and completion failure paths can still return success. A
busy timeout can return without releasing the region lock. Consequently, a zero
native result followed by a matching native read proves only a matching cache;
it cannot establish that the media received the bytes.

The [Beckhoff NOVRAM documentation](https://infosys.beckhoff.com/content/1033/cx7000/3456284171.html)
describes 4 KiB of usable retained data and alternating buffers. Firmware access
to an 8 KiB window is consistent with two 4 KiB buffers, but does not prove that
both halves survive loss of power or exclude a hardware alias. The native retain
handler provides stronger software evidence: it requires room for a 48-byte
header, a task table and two complete payload buffers in the same DPRAM window,
and reads/writes both payload ranges independently. Its design therefore treats
both halves as retained data, rather than reserving one half for status. The journal's
4064-byte maximum payload follows from two 4096-byte slots with 32-byte headers.
That limit remains provisional until both address ranges pass independent
physical persistence verification.

## Ownership and memory bounds

Before any experimental write, the installer must save and verify the complete
8192-byte snapshot, and authorize an explicit aligned reservation with an owner
identifier and snapshot CRC. Foreign valid records and nonblank unformatted data
are rejected. Updates target the inactive slot, invalidate its magic first,
write the payload, and write the CRC-protected header last. Interrupted-commit
and corruption tests verify selection of the preceding valid record using an
explicit synthetic transport.

`NativeRetain` keeps the 4064-byte journal workspace in its object, which the
runtime allocates in resident module storage. Its initialized native session
currently places the complete object in `.data`. It does not place that buffer on the native PLC task
stack. ARM compiler stack-usage output reports 232 bytes for `retain_store` and
296 bytes for its CRC scan helper, before caller/native-service frames. This
reduces stack demand; it does not establish the device's total stack budget.

## Required proof before enabling production writes

A production transport needs explicit bounded transaction completion, preserved
and released region locks on every failure, and physical media readback that
bypasses the RAM cache. Failure or timeout must propagate as failure. Then an
isolated hardware test must verify distinct data in both 4 KiB address ranges,
restart and physical power-loss recovery, interruption at each commit phase,
unchanged bytes outside the reservation, and worst-case write latency alongside
I/O deadlines. The complete original snapshot must remain recoverable. No such
hardware result is currently claimed.

## Lower-level transport investigation

The native SPI object also exposes a nonblocking range lock and single-step
transaction issue/completion helpers. Its read transaction helper obtains bytes
from a hardware response, bypassing the public interface's cache. This offers a
candidate for explicit physical readback with a bounded polling deadline and
error propagation. The experimental binding now uses 32-byte CRC read/write
transactions, checks the write ending-address acknowledgement, then compares a
separate hardware response against the requested bytes. It has both a native
100 ns clock deadline and a finite poll limit. These protocol checks and their
ABI remain unverified on hardware. Releasing a range lock merely clears its software
bookkeeping; it does not cancel an outstanding hardware command. A timeout must
quarantine and drain that transaction before reusing its slot. The session pins
its cookie and object reference on uncertain start or pending timeout; new
operations fail until `recover_transport()` observes completion and releases the
same lock. Recovery never resumes an interrupted write. Invalid cookies cannot
be recycled automatically. Blindly releasing and recycling a pending slot would
introduce a completion race. This path remains experimental and is not enabled
by production code. Model tests cover pending/error/late completion, frozen-clock
poll bounds, cookie/release failures and a cache matching data that media rejected.

The private firmware analysis records the relevant native entry points and
profile hashes. Public sources contain the independent interface binding and
journal, without copied vendor executable code.
