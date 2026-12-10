# churn

Long-running fragmentation: 10,000 slots hold lists of random length; 2M random replacements; free 95%; wait 1.5 s;
churn again. The report is `VmRSS` after each phase (Linux only, it reads `/proc/self/status`).

## 2026-12-10, x86-64 Linux container (4 cores), revision of the decay-purge PR

| allocator | filled | churned | freed 95% | churn again |
| --- | --- | --- | --- | --- |
| mimalloc (before) | 105 MB | 120 MB | 120 MB | 120 MB |
| glibc malloc | 105 MB | 107 MB | 107 MB | 106 MB |
| Manuscript heap, no purge | 98 MB | 91 MB | 91 MB | 74 MB |
| Manuscript heap, decay purge | 98 MB | 99 MB | 99 MB | 14 MB |

Free pages idle for the decay (1 s) go back to the system from the next slow path, so memory drops once the program
allocates again, not at the instant of the free.
