[Wiki](../index.md) › [Repository](index.md)

# C line counts are one statement per line

Decision (2026-12-09, Chinmay: runtime under 20k lines without losing features or perf): a line-count goal is measured on code written one statement per line within 120 columns, the layout of `src/runtime/core/`. Packing statements onto one line hid about 4,500 lines in `src/runtime/std/` and `io/`, and hid that `fs.c` (1,574 lines) and `net_conn.c` (1,280) were over the 1,000-line file cap.

Apply when: cutting C code toward a line goal, or writing new runtime C.
Evidence: [src/runtime/.clang-format](../../../src/runtime/.clang-format); case labels such as `case X: f(); break;` stay on one line.
Verify: `clang-format --dry-run --Werror` over `src/runtime/**/*.[ch]` reports nothing; it reads `src/runtime/.clang-format`.
