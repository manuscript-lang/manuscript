# A function pointer comes from a pointer by `to_fn`

`dlsym` returns an address, and C code casts it to a function type. `Ptr[T].to_fn[F]()` is that cast: one address word, no call, no thunk. It shares the cast lowering (`C_OP_TO_FN` in `lower_c_op`) in both compilers.

- `F` is checked where the `CFn[F]` is called, as for `c_fn`: parameters and result are C values.
- A call through a `CFn` reads `.pointer()` and `pointer_to(x)` arguments as an `extern fn` call does (`body_c_ptr_arg_root` in `externs.c`, with the extern-native gate skipped for `c_fn`), and writes made by C go back after the call (`fn_c_writebacks_finish`).
- `@std/c/dl.ms` wraps `dlopen`/`dlsym` (`dl_sys_posix.ms`) and `LoadLibraryW`/`GetProcAddress` (`dl_sys_windows.ms`); the loader picks the file by name suffix. Its tests live in `tests/checks/dl/` and run with the C `ms` in ctest (`dl_Release`, `dl_Debug`) and with ms1 in `dist-smoke`.
