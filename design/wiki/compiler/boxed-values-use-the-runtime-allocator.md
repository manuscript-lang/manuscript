# Boxed values use the runtime allocator

ms1 emitted `@malloc`/`@free` for enum boxes, boxed optionals, closure environments and interface boxes, so those went to glibc while C's `msrt_alloc`/`msrt_free` use the in-tree heap. `exprparse` spent 2.1G of 13G instructions in `_int_malloc`/`malloc`.

- LLVM (`alloc_fn`/`free_fn` in `emit_llvm.ms`) and Cranelift (`rt_malloc`, the native closure drop) call `msrt_alloc`/`msrt_free` whenever the program links the runtime; a program without the runtime keeps libc.
- One allocator for a block's whole life: the runtime frees what generated code allocates (closure objects), so the two must match.
- Recursive-enum build and eval loop: 0.81 s to 0.44 s.
