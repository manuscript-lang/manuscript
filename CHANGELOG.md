# Changelog

Versions are dates: `2026.12.0` is the first release of December 2026. From that version, block syntax, ownership, `promise` and `wait`, `import` and `export`, the keys of `ms.toml`, `--json` shapes, and diagnostic code numbers are frozen. Diagnostic wording can change; the code keeps its meaning. The list is [what is frozen](documentation/core-language/stability.md).

## 2026.12.0

First public release.

- Install from the [getting started](documentation/learn/getting-started.md) page, or build the development compiler with `make build` (CMake, Ninja, and clang). The binary is `.artifacts/build/ci/src/cli/ms`.
- Bitwise operators `& | ^ ~ << >> >>>` work on every integer type; there are no `bit_and` or `shift_left` functions, and `|` is bitwise or, not a pipe. Shifts take an `Int` count, a negative count faults, and 64 or more gives 0 (or -1 for `>>` of a negative value).
- A list or `Bytes` index must be `0 <= i < length()`: `xs[-1]` faults like any other bad index, and slice bounds must be non-negative. Write `xs[xs.length() - 1]` or `xs.last()` for the last element.
- `ms init`, `ms run`, `ms check`, `ms fmt`, `ms test`, `ms build`, and `ms map` are the commands a new project uses.
- `HttpHeaders` keeps names in the order and spelling received: client responses are no longer sorted or title-cased, and HTTP/2 server requests keep their lowercase names in wire order.
- `HttpRequest.headers` is now the method `request.headers()`, read from the connection when called; a request built by hand sets `fields:`. `HttpExchange` gains `served_handle()`.
- One `ms` binary holds the compiler, standard library, and runtime. `ms build` writes a native executable.
