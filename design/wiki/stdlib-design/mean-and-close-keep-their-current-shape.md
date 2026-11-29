[Wiki](../index.md) › [Standard-library design](index.md)

# `mean` and `Closeable.close` keep their current shape

Decision (Chinmay, 2026-11-18): keep `mean` as it is, and keep `Closeable.close()` returning `Void!` (`Result[Void, Error]`) so failed flushes or releases remain inspectable values. Do not reopen either in a stdlib consistency pass without a new problem and before/after examples.

Apply when: reviewing statistics helpers or the `Closeable` interface.
