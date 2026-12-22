+++
title = "Native functions"
weight = 3
+++

# Native functions

`extern fn` declares a function whose body is native code linked into the program. The Manuscript name is the symbol name, so `extern fn llabs(value Int) Int` calls the native symbol `llabs`. To use another Manuscript name, declare the extern in its own module under the C name and import it with `as`: `import llabs as c_llabs from "./c.ms"`. Writing `from "symbol"` after an extern is an error.

<!-- manuscript-example: {"mode":"test"} -->
```manuscript
// ms: allow_effect ffi

import expect_equal from "@std/test/test.ms"

extern fn llabs(value Int) Int

fn magnitude(value Int) Int {
    return llabs(value)
}

test "an extern calls the native symbol" {
    expect_equal(magnitude(-7), 7)?
}
```

A C pointer is written `Ptr[T]` (mutable) or `ConstPtr[T]` (read-only), from `@std/c.ms`. Both are non-null, copy like numbers, and are never freed by Manuscript: release C memory by calling the C function that does, such as `fclose` or `free`. Extern return values and C struct fields use `Ptr[T]?` / `ConstPtr[T]?` (`null` is `0`), requiring a `p != null` check before dereferencing. An `extern type` without fields names an opaque C struct used behind a pointer.

<!-- manuscript-example: {"mode":"test"} -->
```manuscript
import expect_equal, expect_true from "@std/test/test.ms"
import Ptr from "@std/c.ms"

extern type CFile

extern fn tmpfile() Ptr[CFile]?

extern fn fclose(file Ptr[CFile]) Int32

extern fn calloc(count, size UInt64) Ptr[Int32]?

extern fn free(memory Ptr[Int32]) Void

test "C pointers pass to C as is" {
    file := tmpfile()
    expect_true(file != null)?
    if file != null {
        expect_equal(fclose(file), 0)?
    }

    numbers := calloc(2, 4)
    expect_true(numbers != null)?
    if numbers != null {
        expect_equal(numbers.as_const().read(), 0)?
        expect_equal(numbers.as_const().copy(2).length(), 2)?
        free(numbers)
    }
}
```

A raw pointer is a handle you pass to C. `p.read()` borrows the one value a pointer points at, `p.write(v)` replaces it, and `p.copy(count)` copies `count` elements into a `List`; they work on C values (sized numbers, `Int`, `Float`, `Bool`, `Ptr?`/`ConstPtr?`) and C structs, using unaligned loads and stores, and `count` is your claim about the memory. A pointer has no fields: read it first (`p.read().status`). There is no stepping and no pointer arithmetic: to start a buffer at an offset, pass `bytes_ptr(data.view(start, end))`, a checked borrow. Wrap C code in a small module of your own and export safe types, so raw pointers stay inside it. `p.as_const()` widens `Ptr[T]` to `ConstPtr[T]`, and `p.address()` returns the address as `UInt64` (one-way). Inside an `extern fn` call argument, `pointer_to(x)`, `const_pointer_to(x)`, `bytes_ptr(b)`, and `list_ptr(xs)` pass temporary C pointers without allowing them to escape. There is no pointer cast. As in C, a `Ptr[T]` or `ConstPtr[T]` stands for a `void*` parameter (`Ptr[Void]`, `ConstPtr[Void]`) of an `extern fn` call, and a `Ptr[Void]` that C returns converts to a `Ptr[T]` where you declare the type (`typed Ptr[Int32] := raw`). A read-only pointer never becomes mutable.

### C structs behind a pointer

`p.read()` of a C struct is a borrow of the memory, as `x := a.b` borrows a field: `r := p.read()` reads `r.status` with one load, and `var r = p.read()` changes it with one store (`r.status = 200`), so nothing is copied and nothing is written back. The usual rule holds: many `:=` borrows or one `var` borrow, and while one is in use, handing `p` to a call (such as `free(p)`) or calling `p.write(v)` is an error, because it may change or free the memory. A `ConstPtr` reads only, so `var r = cp.read()` is an error. A field of a `CMemory` element is changed in place too (`memory[i].status = 200`, with `var memory`).

<!-- manuscript-example: {"mode":"test"} -->
```manuscript
// ms: allow_effect ffi
import (
    ConstPtr, Ptr, c_size from "@std/c.ms",
    expect_equal from "@std/test/test.ms",
)

extern type Counter {
    hits Int64
    last Int32
}

extern fn calloc(count, size UInt64) Ptr[Void]?

extern fn free(memory Ptr[Void]) Void

fn record(counter Ptr[Counter], value Int32) Void {
    var c = counter.read()
    c.hits += 1
    c.last = value
}

fn hits(counter ConstPtr[Counter]) Int64 {
    return counter.read().hits
}

test "a borrowed C struct is changed in C memory" {
    raw := calloc(1, c_size[Counter]())
    if raw == null { return }

    counter Ptr[Counter] := raw
    record(counter, 7)
    record(counter, 9)
    expect_equal(hits(counter.as_const()), 2)?
    expect_equal(counter.read().last, 9)?
    free(raw)
}
```

A pointer can dangle, so who owns the memory decides the rule. Memory Manuscript allocates is a `CMemory`, which the checker proves alive, so it needs no `ffi`. Memory C owns is reached by a `Ptr`, and only C knows when it frees it: `read` and `write` need the `ffi` effect, and the borrow rule above catches `free(p)` while a borrow of `p` is in use. A copy of the pointer (`q := p`) is a separate name the rule does not follow, so keep one name per pointer. Manuscript never makes a dangling pointer itself: the pointers it creates live for one `extern fn` call.

An `extern type` with fields is a C struct: its fields are laid out as C lays them out, in declaration order, and it passes to and from C by value, as the platform's C calling convention says, up to 16 bytes; a bigger one goes through a `Ptr`. Its fields are sized numbers, `Int`, `Float`, `Bool`, `Ptr?`/`ConstPtr?`, and other C structs. A C inline array field is written `Array[T, N]`, like `sun_path Array[CChar, 108]`; see [fixed-size arrays](../types/collections.md#fixed-size-arrays). C's `div` returns its `div_t` by value:

<!-- manuscript-example: {"mode":"test"} -->
```manuscript
import expect_equal from "@std/test/test.ms"

extern type DivResult {
    quot, rem Int32
}

extern fn div(numerator, denominator Int32) DivResult

test "a C struct crosses by value" {
    result := div(17, 5)
    expect_equal(result.quot, 3)?
    expect_equal(result.rem, 2)?
}
```

An extern has no body. It may be exported. It cannot be generic, take defaults or `var` parameters, or be a method.

Pass `--link <file>` (repeatable) to `ms build`, `ms run`, `ms test`, or `ms bench` to link an object file or static library that defines `extern fn` symbols. A project can list the same files in `ms.toml` under [`[link]`](../../developer-tooling/builds/project-configuration.md#native-files), with a table per OS.

## Loading a library at run time

`@std/c/dl.ms` loads a shared library after the program starts, with `dlopen` and `dlsym` on Linux and macOS and `LoadLibraryW` and `GetProcAddress` on Windows. `open_library(path)` opens one, `open_program()` opens the running program itself, and `lib.symbol[F](name)` looks up a function. The name alone says nothing about the signature, so you write it: `F` is the function type, and the result is a `CFn[F]` that you call like any function. A `CFn` is checked as an `extern fn` is: its parameters and result are C values, and `.pointer()` and `pointer_to(x)` work as arguments to it.

<!-- manuscript-example: {"mode":"fragment"} -->
```manuscript
// ms: allow_effect ffi
import open_library from "@std/c/dl.ms"

fn cosine(x Float64) Float64! {
    lib := open_library("libm.so.6")?
    cos := lib.symbol[fn(Float64) Float64]("cos")?
    return ok(cos(x))
}
```

A wrong `F` is undefined behavior, as it is in C. A `CFn` does not keep its library loaded: closing the `Library` (it closes when it goes out of scope) unloads it, and a `CFn` taken from it must not be called after that. A program built with `--static` (musl) cannot load libraries: `open_library` returns the loader's error. A missing library or symbol is an error that carries the loader's own message.

`ptr.to_fn[F]()` turns any `Ptr[T]` into a `CFn[F]` with the same address, for C functions that hand out function pointers as `void*`. It needs `ffi` and carries the same promise as `symbol`.

For a concise C interop recipe using `extern fn`, `c_str`, and `c_memory`, see [SIMD and calling C](../../cookbook/simd-and-c-abi.md).
