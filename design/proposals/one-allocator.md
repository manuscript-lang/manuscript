# One allocator for every block the process owns

* Status: **Implemented** in the PR that ships this file (2026-12-11, main `a59f1d8d`); skeptical review of the earlier hooks design: approve with changes, folded in below
* Authors: [Claude](https://claude.ai/code) for [chinmaymk](https://github.com/chinmaymk)
* Direction: Chinmay, 2026-12-11: a libc `malloc` block freed with `ms_free` "is a problem"; "should we just override"; "so user code can't do this either"; "safe overrides is more important than anything else".

## Summary

- Problem: libc and the runtime heap (`src/base/heap.c`, behind `ms_alloc`) both hand out blocks. `ms_free(Ptr[Void]?)` and libc `free` accept any pointer, so a mixed pair compiles and corrupts memory, in stdlib code, vendored libraries and user code alike.
- Change: the runtime defines the C library's allocator names (`malloc`, `free`, ...) on the heap, so there is only one allocator. Blocks the heap did not make are recognised and handed back to whoever made them.
- Decision made: override, not per-library hooks and not a pointer type per allocator.

## Motivation

- Verified: before this change `extern fn malloc` plus `ms_free` in one program ran with two heaps (#8813 removed the stdlib's own libc calls; vendored libraries and user code remained).
- Verified: libraries are not all hookable (libc's `strdup`, `getcwd`, `uv_freeaddrinfo` results have no hook; curl, OpenSSL, libuv need start-order care).

## Detailed design

- `src/runtime/sys/malloc_override.c` (Linux, Windows) and `malloc_zone_macos.c` (macOS) take the process's allocation calls. No new C to Manuscript interface: Manuscript keeps calling `malloc`/`free`/`ms_free`.
- Linux: `malloc calloc realloc free malloc_usable_size posix_memalign aligned_alloc memalign valloc pvalloc` over `ms_heap_*`. Failure returns NULL with `ENOMEM` (a library tests for it; `ms_alloc` still aborts). Alignment up to 4096 comes from a power-of-two size, larger gives `EINVAL`. `realloc(p, 0)` frees, as glibc does.
- Windows: `malloc calloc realloc free _msize _recalloc _aligned_malloc _aligned_free _aligned_realloc`. Our objects precede `libucrt.a`, so the import thunk is not pulled for our code and the static libraries.
- macOS: a malloc zone registered at start and moved ahead of the default zone; `free`/`realloc` ask each zone's `size` and ours answers 0 for foreign pointers.
- Ownership: `ms_heap_owns(p)` (`src/base/heap_os.c`) is a two-level bitmap, one bit per 8 MiB cell of a 57-bit space, set while a mapping of at least a segment starts there. Large blocks reserve whole cells, so no other mapping shares a block's cell. A mapping the table cannot record fails (OOM), never goes unseen.
- Foreign pointers (made before the runtime started or by the C runtime DLL): glibc via weak `__libc_free`/`__libc_realloc`; Windows via `ucrtbase.dll`'s own `free`/`realloc`/`_msize`; macOS by the zone protocol.
- `ms_free` stays unchecked for speed; a foreign pointer reaching it is the caller's fault, but `free` is safe.

## Components touched

| Component | Test |
| --- | --- |
| `malloc_override.c`, `malloc_zone_macos.c`, `cmake/targets/runtime.cmake` | `tests/lang/stdlib/one-allocator.ms` on every platform |
| `heap_os.c`, `heap_large.c` ownership table | `base_heap`; arm64 CI caught a 47-bit table (heap pointers are 48-bit), now 57-bit |
| `src/lint/natives.c` | file-level exemption like the glibc shims |

## Alternatives considered

- Per-library hooks (OpenSSL, libuv, curl, nghttp2, zlib): needs start-order care, cannot cover libc-only memory or user code. Rejected.
- Pointer type per allocator (`HeapPtr[T]`): large churn across every pointer use, cannot protect library blocks.
- Back to mimalloc: gives the override but not on Windows either, and the in-tree heap grows large blocks in place and is smaller (bench churn 14 MB vs 120 MB).

## Risks and open items

- Unverified locally: Windows and macOS (CI only). `ulimit -v` costs: large blocks reserve whole 8 MiB cells of virtual address space.
- `CMemory` (`src/stdlib/c.ms`) still calls libc `calloc`, which is now the heap; out-of-memory behaviour (error vs abort) is an owner decision.
- Not checked: valgrind/callgrind runs (they replace malloc themselves).
