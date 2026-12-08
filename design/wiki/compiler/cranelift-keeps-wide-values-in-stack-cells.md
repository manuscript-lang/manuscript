[Wiki](../index.md) › [Compiler and build](index.md)

# Cranelift keeps wide values in stack cells

Verified: `emit_cl` gives a value of more than `wide_leaves` leaves (4 in Debug) a stack cell (`cl_func.c`): leaves are loaded where read, whole-value copies, zeros, loads, stores and call arguments are one `cl_copy`/`cl_fill`, and a block parameter is the address of the argument's cell copied in at block start. One Cranelift value per leaf made C Debug code 5x larger than ms1's (104 MB vs 21 MB `.text`) and the ms1 Debug cold build 22 s; cells cut it to 37 MB and 14 s.

A cell made and read only inside one block takes a pooled slot (frames: 369 KB to 104 KB at most in the ms1 build); the rest keep their own.

Do not widen a leaf-by-leaf loop over a possibly wide value: use `clx_copy_run`, `clx_zero_run` or `clx_leaves_at`. An edge argument that is itself a parameter of the target is copied to an edge temporary first (the target copies its parameters one by one).
Apply when: changing `emit_cl` value handling or the Debug build speed.
Verify: `bench/perf/tools/ms1_build.ms` Debug cold time and `.text` size of the ms1 build.
