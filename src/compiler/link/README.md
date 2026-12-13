# src/compiler/link

Links a program's object file and the runtime into an executable with the pinned lld, as child processes.
Allowed includes: see `src/layers.txt`.

- `link.h`, `link.c`, `link_job.h`: `link_executable`, shared command-line helpers, symbol advice, and host-specific prepare/finish:
  - Linux (`glibc.symbols` stand-in libraries via a minimal ELF64 object writer, or static musl)
  - macOS (Mach-O symbol scan, SDK `.tbd` stubs, dSYM debug companion)
  - Windows (`lld` over the mingw-w64 CRT)

Tools run through `base/process`; nothing here calls libc directly.
