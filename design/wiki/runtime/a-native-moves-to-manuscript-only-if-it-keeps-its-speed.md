[Wiki](../index.md) › [Runtime](index.md)

# A native moves to Manuscript only if it keeps its speed

Goal (Chinmay, 2026-12-10): cut the `msrt_*`, `msstd_*` and `ms_*` natives that stdlib code calls (409 distinct `msrt_`, `msstd_` and `ms_` externs not lowered in line; count them with `grep -rhoE "extern fn (msrt|msstd|ms)_[a-z0-9_]+" src/stdlib | sort -u`, minus the `native_ops` table), so formal verification has less to assume.

- Now 392: libuv and libc bindings below, list insert/set/replace bounds checks emitted inline (`checked_index_forgetting` hands the incoming value back before unwinding, so it closes first), and the `BytesBuilder.drain`, `drain_string` and `msrt_io_write_stdout` aliases written over their twins.
- `String.index_of` and `last_index_of` are plain Manuscript over the shared `msrt_bytes_find`/`rfind` (409 to 407). `String.count` stays native: a Manuscript loop is slower than vectorised `ms_count` on match-dense text.
- libuv and libc bind directly when the call is thin: the clock is `uv_hrtime`, terminal detection `uv_guess_handle`, CPU count `uv_cpu_info`, `uname` `uv_os_uname`, identity and groups `getuid`/`getgroups`/`setgroups` in `process_sys_posix.ms` (Windows file reports unsupported).
- Not candidates: natives with optimizer roles (`string_role` in `lower_extern.c`), natives lowering calls itself (`*_check`, `to_string_radix`), the scheduler, collections, allocation.
- `List.prepend` as `self.insert(0, value)` hits an internal compiler error ("%0 used after it was consumed") on a temporary receiver, so it stays native until that lowering bug is fixed.
- The C bodies of a converted native stay while `tools/ms1` emits calls to them.

Apply when: moving a native to `.ms`. Measure a before/after loop first.
