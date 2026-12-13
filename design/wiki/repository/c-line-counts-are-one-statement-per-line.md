[Wiki](../index.md) › [Repository](index.md)

# C line counts are one statement per line

Decision (2026-12-09, Chinmay: runtime under 20k lines without losing features or perf): a line-count goal is measured on code written one statement per line within 120 columns, the layout of `src/runtime/core/`. Packing statements onto one line hid about 4,500 lines in `src/runtime/std/` and `io/`, and hid that `fs.c` (1,574 lines) and `net_conn.c` (1,280) were over the 1,000-line file cap.

Apply when: cutting C code toward a line goal, or writing new C under `src/`.
Single-statement bodies drop their braces (2026-12-09, Chinmay: "this keeps code concise, add a lint rule"): `RemoveBracesLLVM` in `src/.clang-format` writes `if (x) return y;` on one line or `if (long condition)` with the statement on the next, and `format-check` fails on a braced single statement. A macro used as such a body must be one statement (`do { ... } while (0)`).

Evidence: [src/.clang-format](../../../src/.clang-format), [FormatCheck.cmake](../../../cmake/FormatCheck.cmake); case labels such as `case X: f(); break;` stay on one line.
Verify: `cmake --build --preset ci --target format-check` passes (the PR Linux legs run it with clang-format 18 over `MS_FORMAT_DIRS` in `cmake/targets/compiler.cmake`); `--target format` rewrites.
