# src/compiler/llvm

In-process shared `libLLVM` loader and IR-to-object/assembly compiler (`llvm_inproc.h`). Depends only on `base` and `abi` so `compiler/emit` and Linux `compiler/link` glibc stub generation share it without pulling MIR into the linker.
