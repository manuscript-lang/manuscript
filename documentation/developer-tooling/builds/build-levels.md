+++
title = "Build levels"
weight = 2
+++

# Build levels

`--build-type` sets native optimization and debugging information. `ms build` and `ms bench` default to an optimized `Release` executable emitted through LLVM. `ms run` and `ms test` default to `Debug`, which emits through Cranelift for fast edit/run builds. Pass `--build-type Release` to run or test optimized code.

Save this entrypoint as `main.ms`:

<!-- manuscript-example: {"mode":"run","stdout":"ready\n"} -->
```manuscript
fn main() Void {
    print("ready")
}
```

Choose a level when building or running it:

```sh
ms build main.ms --build-type Release -o program
ms build main.ms --build-type MinSizeRel -o small-program
ms run main.ms --build-type Debug
```

The two builds report `Built program` and `Built small-program`. The debug run prints `ready`.

Use `Debug` for unoptimized code and fast Cranelift builds, `Release` for optimized LLVM code, `MinSizeRel` for the smallest executable, and `ReleaseFast` when a program has been tested and the bounds checks are the cost you want gone.

On Linux, the default executable runs on glibc 2.28 or newer. Use `--static` with `build`, `run`, `test`, or `bench` to produce a self-contained musl executable for deployment without a glibc dependency.

## Levels

`build`, `run`, `test`, and `bench` accept case-insensitive CMake-style names:

| Level | Backend | Optimization | Symbol table |
| --- | --- | --- | --- |
| `Debug` | Cranelift | Disabled, including inlining | Kept |
| `Release` | LLVM | Speed | Kept, so profilers and backtraces show names |
| `MinSizeRel` | LLVM | Speed and size | Stripped |
| `ReleaseFast` | LLVM | Speed, no bounds or overflow checks | Kept |

Every level links with `--gc-sections` (`-dead_strip` on macOS), which drops runtime and standard-library code the program never reaches. Executable size depends on the target, build level, and reachable library code. `Debug`, `Release`, and `MinSizeRel` never change language semantics.

## Defaults and command behavior

- The default is `Release` for `build` and `bench`, and `Debug` for `run` and `test`.
- Repeated build types, unknown levels, and build-type flags on source-only commands are rejected before compilation.
- Flags after `--` go to the program.
- `Debug` builds emit DWARF line tables, type descriptions, parameters, locals, and inlined frames; `Release` builds keep line tables and type descriptions, though optimization can reorder or remove operations. See [native debugging](../debugging/debugger-integration.md).

## ReleaseFast

`ReleaseFast` is `Release` without two kinds of check. Both become wrong answers instead of faults, so use it for programs you have already tested.

Bounds checks of lists, `Bytes`, and strings are gone. Reading `xs[i]` with `i` outside the list reads whatever memory is there, and a write corrupts it:

```text
fn get(xs List[Int], i Int) Int {
    return xs[i]
}

fn main() Void {
    print(get([1, 2, 3], 5))
}
```

`Release` stops this program with `index 5 out of range for length 3`; `ReleaseFast` prints an unspecified number.

`Int` and `UInt64` add, subtract, multiply, and negate wrap around instead of faulting: `9223372036854775807 + 1` is `-9223372036854775808`. Sized integers (`Int8` to `UInt32`) keep their overflow check.

Still checked: division by zero, `null` use, `panic`, and the checks the standard library writes by hand.
