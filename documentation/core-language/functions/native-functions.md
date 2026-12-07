+++
title = "Native functions"
weight = 3
+++

# Native functions

`extern fn` declares a function whose body is native code linked into the program. The Manuscript name is the symbol name, so `extern fn llabs(value Int) Int` calls the native symbol `llabs`. To use another Manuscript name, wrap the extern in an ordinary function.

<!-- manuscript-example: {"mode":"test"} -->
```manuscript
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
        numbers.at(1).write(7)
        expect_equal(numbers.at(1).read(), 7)?
        free(numbers)
    }
}
```

`p.read()`, `p.write(value)` (on `Ptr[T]` only), and `p.at(index)` work on C values (sized numbers, `Int`, `Float`, `Bool`, `Ptr?`/`ConstPtr?`) and C structs, using unaligned loads and stores. `p.at(index)` is C's `p + index`, `p.cast[U]()` reinterprets the pointee type, `p.as_const()` widens `Ptr[T]` to `ConstPtr[T]`, and `p.address()` returns the address as `UInt64` (one-way). Inside an `extern fn` call argument, `pointer_to(x)`, `const_pointer_to(x)`, `bytes_ptr(b)`, and `list_ptr(xs)` pass temporary C pointers without allowing them to escape.

An `extern type` with fields is a C struct: its fields are laid out as C lays them out, in declaration order, and it passes to and from C by value, as the platform's C calling convention says, up to 16 bytes; a bigger one goes through a `Ptr`. Its fields are sized numbers, `Int`, `Float`, `Bool`, `Ptr?`/`ConstPtr?`, and other C structs. C's `div` returns its `div_t` by value:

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
