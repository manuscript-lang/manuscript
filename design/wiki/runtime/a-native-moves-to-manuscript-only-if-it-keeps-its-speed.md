[Wiki](../index.md) › [Runtime](index.md)

# A native moves to Manuscript only if it keeps its speed

Goal (Chinmay, 2026-12-10): cut the `msrt_*`, `msstd_*` and `ms_*` natives that stdlib code calls (538 distinct non-lowered `extern fn`s), so formal verification has less to assume.

- `String.index_of` and `last_index_of` are plain Manuscript over the shared `msrt_bytes_find`/`rfind` (538 to 536). `String.count` stays native: a Manuscript loop is slower than vectorised `ms_count` on match-dense text.
- Not candidates: natives with optimizer roles (`string_role` in `lower_extern.c`), natives lowering calls itself (`*_check`, `to_string_radix`), the scheduler, collections, allocation.
- The C bodies of a converted native stay while `tools/ms1` emits calls to them.

Apply when: moving a native to `.ms`. Measure a before/after loop first.
