[Wiki](../index.md) › [Runtime](index.md)

# A closed standard stream is reopened before the runtime opens descriptors

Verified (2026-11-30): a program started with standard input closed (`prog <&-`) hung on its first `stdin()` read. The runtime's own event loop took descriptor 0, so the read waited on an epoll descriptor. A closed standard output behaved the same way: program output went into a runtime pipe.

Apply when: changing `msrt_start` or what the runtime opens before `main`. `ms_sys_standard_streams_open` runs first and reopens a closed 0, 1 or 2 on the null device, as Rust's standard library does; Windows has no descriptor numbers to collide, so it does nothing there.
Verify: `standard_fds_unit` (`ctest -R sys_standard_fds`), and `./prog <&-` reads end of input.
