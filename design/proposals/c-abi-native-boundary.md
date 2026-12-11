# A plain C ABI boundary: natives do not build Manuscript values

* Status: **Proposed** (2026-12-10, checked at `0afe3307`)
* Authors: Claude
* Implementation: slice 1 (text and byte getters) in this PR; later slices follow
* Direction (Chinmay, 2026-12-10): "we should keep the C parts that only form the C ABI definitions, and they construct the manuscript type on the manuscript side. Let's not mix these two. Now we have proper C ABI." and "This is also for MS STD functions."

## Summary

- Problem: About 160 of the 370 natives in `src/stdlib` return a Manuscript type (`String`, `Bytes`, `List`, `T!`, handles). The C side builds the Manuscript value, so C and Manuscript are mixed and the natives cannot be called through the plain C ABI.
- Change: a native is a plain C function (integers, pointers, lengths, C structs). It fills a buffer or returns a status. Stdlib `.ms` builds the `String`, `Bytes`, `List`, `Result` and handle wrappers.
- Cost: a few lines of Manuscript per native, one shared helper per shape, and one extra copy for each text result. Slice 1 has no speed benefit and no measurable cost; it proves the pattern on cold getters.
- Decision requested: none for slice 1. Later slices (below) change how errors and handles cross the boundary.

## Problem

Inventory on `0afe3307` (extern fns named `msrt_*`, `msstd_*`, `ms_*` in `src/stdlib`, by what they return):

| Result | Count | Examples |
| --- | --- | --- |
| `T!` (C writes an `MsString` error) | 72 | `msstd_fs_read_file`, `msstd_net_network_dial` |
| `String`, `Bytes`, `&String`, `String?` | 41 | `msstd_net_handle_address`, `msrt_string_trim_by` |
| `List`, `Map` | 16 | `msstd_system_cpus`, `msrt_map_remove_take` |
| native handles and objects | 15 | `msstd_net_network_bind`, `msstd_re_wrap` |
| `T`, `T?`, callbacks | 17 | `msrt_list_pop`, `msrt_promise_take` |

The other 209 return C values, `Void` or `Bool` (counted by the declared result type, signatures spanning lines included; a pointer result counts as a handle). The five groups sum to 161.

Two groups are different in kind and stay out of scope until the runtime representation changes: the `msrt_list_*`, `msrt_map_*`, `msrt_string_*` core-type operations, which are the runtime of the built-in types and are bound by name in `lower_native.c`, and the shape-table natives (owner decision, 2026-12-10: keep shape tables).

## Proposed solution

One rule: a native's signature mentions only C values. Manuscript builds everything else.

```ms
// before: C builds the String
extern fn msstd_net_handle_address(handle NativeHandle) String

// after: C fills a buffer, Manuscript builds the String
extern fn ms_net_handle_text(handle NativeHandle, which CInt, buf Ptr[UInt8], cap UInt) UInt

fn net_handle_address(handle &NativeHandle) String {
	return text_from_c((buf) => ms_net_handle_text(handle, 0, buf.pointer(), buf.length()))
}
```

`text_from_c` (`internal/c/text.ms`) allocates a 64-byte C buffer, calls `fill`, and calls it again with a larger buffer when the returned length exceeds the first. It decodes the bytes into a `String`; bytes that are not UTF-8 (a Unix socket path may hold any byte) come back with every byte above 127 as `?`, where the old native stored the raw bytes in the `String`. File names go through `bytes_from_c` and stay `Bytes`, so `fs_file_stat` keeps its `ENOTSUP` for a name that is not text. Plain-prefix C names (`ms_*`) are C ABI: the compiler passes no descriptor or shape table (`lower_extern.c`, `c_abi = !starts_with msrt_/msstd_`).

### Slices

1. Text and bytes getters whose value C already holds (this PR): net address, peer address, resolver, ip and cidr bytes, fs file name, serve address.
2. `T!` natives: C returns a status code (`UInt8`) and, on failure, copies the error text into a buffer; Manuscript builds the `Error` from the status. Needs one shared `error_from_c` helper; the status-to-error mapping already lives in `internal/runtime/errors.ms`.
3. Bytes results (`read`, `pread`, `read_file`): C writes into a buffer Manuscript allocates (`msrt_bytes_buffer`), Manuscript takes it as `Bytes` without a copy (`msrt_list_into_bytes`). The hot paths (`msstd_net_connection_read`, `msstd_io_read`) are measured against main before moving.
4. Handle results: C returns a `Ptr[Void]`; Manuscript wraps it in a record that closes it. This needs the drop of `NativeHandle` expressed in Manuscript, so it waits for slice 2.

## Alternatives considered

- Keep C building values and only rename: does not separate C from Manuscript, which is the request.
- A generic `bytes_from_ptr` primitive used by every native: it is the same native-built value under another name (`msrt_bytes_from_ptr` already exists for `CMemory.to_bytes`). The caller-buffer pattern needs nothing new.
- Do nothing: 160 natives keep constructing Manuscript values, and each stays callable only through the descriptor and shape-table convention.

## Fit with the language

- Memory model: C never allocates Manuscript values, so ownership of every `String` and `Bytes` is decided in one place.
- Cost: one copy per text result (C buffer to `Bytes` to `String`). Slice 1 is cold (addresses, names). Slice 3 measures first.
- Platforms: no change; `CMemory` and `ConstPtr` already work on all six targets.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/stdlib/internal/c/text.ms` | `text_from_c` helper | `net`, `fs`, `http` suites through ctest |
| `src/stdlib/internal/{net,fs,http}.ms` | seven wrappers over plain C functions; five unused `msstd_*` C bodies deleted | existing net, fs and serve tests |
| `src/runtime/std/{net_conn,net_rt,net_listen,fs_stream,http_serve_rt}.c` | seven plain C functions | same |

## Open questions

- Decided in slice 2: `T!` natives fill a plain `MsErr {text, len}` (malloc'd bytes) through the last out parameter; Manuscript reads the length, takes the bytes into an exact-size buffer and builds the `String` and `Error` (`err_said`). No thread-local, no guessed buffer size. tools/ms1 reads the slot as an owned string (same two words), so it needs no change; its build is already broken on main for unrelated type errors.
- Whether handle wrapping (slice 4) can drop the `NativeHandle` extern type entirely.
