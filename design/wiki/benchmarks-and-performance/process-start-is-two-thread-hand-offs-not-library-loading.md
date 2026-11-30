[Wiki](../index.md) › [Benchmarks and performance](index.md)

# Process start is two thread hand-offs, not library loading

Verified (2026-11-30, 4 vCPU Linux VM, release build): a hello program takes about 2.4 ms median against 1.3 ms for Rust and 1.0 ms for `/bin/true`. The dynamic loader differs by about 20 µs and `UV_USE_IO_URING=0` changes nothing. Timestamps in `msrt_start` put the cost in thread hand-offs: starting the runtime thread about 200 µs, joining it about 180 µs, the stop thread's `ms_io_stop_end` about 200 µs, its libuv loop start about 120 µs.

- Running the scheduler on the process's main thread saved about 0.35 ms; dropping the stop thread saved another 0.3 ms. Neither shipped: the sampling profiler needs the main thread to be a non-sampled waiter, the counting runtime reads the thread's record after the join, and the stop thread needs a platform-neutral replacement for its libuv signal loop (no way to test macOS and Windows here). Skipping only the stop-thread join gained nothing.
- A fix has to remove a hand-off on every platform; measure hello-program start (min and median of 400 runs), not only instruction counts (642 k against Rust's 437 k).

Apply when: changing `src/runtime/entry/start.c` or `src/runtime/io/stop.c`.
