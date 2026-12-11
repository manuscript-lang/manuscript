# One allocator for every block the process owns

* Status: **Proposed** (2026-12-11, main `7e4b779c`; skeptical review: approve with changes, folded in below)
* Authors: [Claude](https://claude.ai/code) for [chinmaymk](https://github.com/chinmaymk)
* Implementation: not yet implemented; follows #8813
* Direction: Chinmay, 2026-12-11: that nothing stops a libc `malloc` block being freed with `ms_free` "is a problem"; make it impossible at the root.

## Summary

- Problem: libc and the runtime heap (`ms_alloc`, `src/base/alloc.c`) both hand out blocks, and any pointer type fits `ms_free(Ptr[Void]?)` and libc `free`, so a mixed pair compiles and corrupts memory.
- Change: every library the runtime links allocates through `ms_alloc` (installed once at process start), `CMemory` does too, and a check keeps libc allocators out of the stdlib and runtime. Memory only libc can make stays a separate, rarer case.
- Decision requested: approve this over the pointer-type design below.

## Motivation

- Verified: after #8813 the stdlib takes its own memory from `ms_alloc`, but `CMemory` (`src/stdlib/c.ms:324-381`) still uses libc `calloc`/`free`, and six vendored libraries (`src/third_party/{openssl,curl,libuv,nghttp2,pcre2,zlib}`) call libc `malloc` themselves.
- Verified: nothing checks a pair. `ms_free(ptr Ptr[Void]?)` (`src/stdlib/internal/c/memory.ms`) accepts any pointer, and the heap finds a block's header from the address (`design/wiki/runtime/the-heap-is-8-mib-segments-with-per-thread-pages.md`), so a libc pointer reads garbage.
- Hypothesis: libc blocks are also invisible to the leak counters (`ms_alloc_counts`), so a leak in a library never shows.

## Proposed solution

One rule: a block in this process comes from `ms_alloc` and goes back with `ms_free`. A library that has an allocator hook is given `ms_alloc` through it. Memory only libc can make (`strdup`, `getcwd`, `readdir`) never crosses into stdlib code; C runtime code frees it with libc in the same function.

## Detailed design

- **Hooks** (all six exist in the vendored source, verified; they are installed once from `src/runtime/entry/start.c`, before any thread or library call, because `CRYPTO_set_mem_functions` and `uv_replace_allocator` fail once the library has allocated):

  | Library | Hook | State today |
  | --- | --- | --- |
  | OpenSSL | `CRYPTO_set_mem_functions` | not installed |
  | libuv | `uv_replace_allocator` | not installed |
  | libcurl | `curl_global_init_mem` | the runtime never calls `curl_global_init` (`http_curl.c:422,637` go to `curl_multi_init`/`curl_easy_init`); add an explicit init |
  | nghttp2 | `nghttp2_session_server_new3` with an `nghttp2_mem` | `h2_ffi.ms:161` binds `new2`; bind `new3` |
  | PCRE2 | general context allocators | **done**: `msstd_re_gen` (`shape.c:256`) uses `ms_alloc`/`ms_free` |
  | zlib | `zalloc`/`zfree` | `compress.ms:55` has the fields; fill them at both init sites (`:288`, `:483`) |

  Each hook takes C function pointers whose signatures differ from `ms_alloc`, so the shims live in one C file, `src/runtime/std/lib_alloc.c`, with one `ms_libs_use_heap()` called at start.
- **Libc-only memory** (`strdup`, `getcwd`, `readdir`, `uv_freeaddrinfo` results at `net_listen.c:243-254`, `fs.c`, `src/base/file.c`) cannot be hooked. It stays inside the C function that frees it with the matching call and never reaches the stdlib; the stdlib has no libc `free` after #8813, so an escape is a lint failure. Where C must hand such memory to Manuscript, copy it into an `ms_alloc` block.
- **`CMemory`** allocates with `ms_alloc_zeroed`. `c_memory` returns `error` on out-of-memory today; `ms_alloc` aborts instead. That is a user-visible change and an **open question for the owner**: keep the error by adding a non-aborting `ms_alloc_try`, or accept the abort as for every other allocation.
- **Guard**: `ms_lint` already lists banned calls; add `malloc`, `calloc`, `realloc`, `free` for `src/runtime` and `src/base`, and `repo-check` rejects an `extern fn` named like a libc allocator in `src/stdlib`. Vendored code stays untouched.
- **Foreign-pointer check**: the heap finds a header by masking the address to 8 MiB (`heap.c:196`, `:743`), so a libc pointer can mask to unmapped memory and fault; it cannot be told apart without a lookup. Stage 2 adds a segment registry (an address table maintained by `heap_os.c` and `heap_large.c` on every platform) that `ms_free` consults in the `stats` preset only, to keep the release `free` fast. Until then the guarantee is the hooks plus the lint, not a runtime check.
- **Windows and macOS**: every hook is portable C; no `malloc` interposition. The `.ms` runtime and the libraries share one CRT on each platform; dispatch `ci.yml` with `platforms: all` on the implementing PR.
- **Edge cases**: a library that allocates before its hook is installed (OpenSSL initialises lazily; the hook must come first, verified by a test that calls `CRYPTO_set_mem_functions` twice and expects the second to fail); worker threads freeing blocks another thread allocated (the heap already supports this).

## Components touched

| Component | Test |
| --- | --- |
| `src/runtime/std/lib_alloc.c`, hooks per library | each library's stdlib test plus `leak_check` with counters showing library blocks |
| `src/stdlib/c.ms` `CMemory` | `tests/lang/stdlib` CMemory tests and the fault test for out-of-memory |
| `ms_lint` banned calls, `tools/repo-check.ms` rule | a fixture that declares `extern fn malloc` and fails |
| `ms_free` foreign-pointer check (`stats` preset) | a unit test freeing a libc pointer |

## Alternatives considered

- Do nothing: the pair stays unchecked; rejected by the owner.
- A distinct pointer type per allocator (`HeapPtr[T]` for `ms_alloc`): makes a wrong `free` a compile error, but needs `read`, `write`, `as_const` and address arithmetic forwarded for every linked node and C call, touching every stdlib pointer use. It cannot protect blocks C libraries allocate. Not counted here (hypothesis: most pointers in the stdlib are `Ptr[T]` of C structs). Complementary, not competing: it would also type the libc-only residue above. Rejected for now as larger.
- Link-time interposition of `malloc`/`free` (one allocator for libc too): complete on Linux, but not on Windows, and it breaks platform parity.

## Stages and open questions

1. Hooks at start, `CMemory`, lint and `repo-check` guard (this removes the mix-up for every block Manuscript or a hooked library allocates).
2. Segment registry and the `stats` check.

Open: the `c_memory` out-of-memory behavior above.

## Fit with the language

No syntax or type change.
