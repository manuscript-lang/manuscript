[Wiki](../index.md) › [Runtime](index.md)

# The heap is 8 MiB segments with per-thread pages

Decision (owner, 2026-12-10): mimalloc is gone; `ms_alloc` runs on `src/base/heap.c`, `heap_large.c` and `heap_os.c` (no new dependency, and a large block can grow in place).

- Every mapping is 8 MiB aligned, so a block's segment is its address with 23 bits cleared and a free needs no table or lock. A small segment holds 64 KiB pages, a medium one 512 KiB pages; a page serves one size class (16 B steps to 128, then four per doubling to 64 KiB).
- Each thread owns a heap: allocate and free on the owner take no atomics. A free from another thread pushes the block on its page's atomic list; the owner takes the list back when the class runs dry. A thread that ends hands its segments to a shared list that the next thread short of room adopts.
- Above 64 KiB a block is its own mapping with a 4 KiB header and a reservation 4x the size once it is resized; Linux moves it with `mremap`, other systems copy.
- Long-running programs stay compact (jemalloc's lessons): a freed page is reused lowest address first (a bitmap per segment, segments kept in address order) so the high ones empty out, and a free page, a cached empty segment or a cached large block that sat unused for the decay (1 s) goes back to the system (`MADV_DONTNEED`/`MADV_FREE`, decommit on Windows) and is recommitted when handed out. Purging runs from the slow paths only. `bench/perf/churn` shows it (Linux only): 98 MB resident after freeing 95%, 14 MB once it churns again; mimalloc stays at 120 MB. A purged page's content is unspecified, never assumed zero.
- Nothing in the heap calls `ms_alloc` or libc `malloc`; a lock inside it must not allocate.
- Verify: `ctest -R base_heap` (random multi-thread stress); with `MS_STATS` it also checks double frees and writes to freed blocks. `MS_HEAP_STATS=1` prints `allocated: <bytes>` at exit under `MS_FREE_AT_EXIT=1` (the leak check reads it).
