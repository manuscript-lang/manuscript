+++
title = "Native functions"
weight = 3
+++

# Native functions

`extern fn` declares a function whose body is native code linked into the program. The Manuscript name is the symbol name, so `extern fn llabs(value Int) Int` calls the native symbol `llabs`. To use another Manuscript name, wrap the extern in an ordinary function.

<!-- manuscript-example: {"mode":"test"} -->
```manuscript
import expect_equal from "@std/test/test.mn"

extern fn llabs(value Int) Int

fn magnitude(value Int) Int {
    return llabs(value)
}

test "an extern calls the native symbol" {
    expect_equal(magnitude(-7), 7)?
}
```

A C pointer is written `Ptr[T]`, from `@std/c.mn`. It copies like a number, may be null, and Manuscript never frees it: release C memory by calling the C function that does, such as `fclose` or `free`. An `extern type` declared in your program names a C struct whose layout only C knows, so it is used behind a `Ptr`.

<!-- manuscript-example: {"mode":"test"} -->
```manuscript
import expect_equal, expect_false from "@std/test/test.mn"
import Ptr from "@std/c.mn"

extern type CFile

extern fn tmpfile() Ptr[CFile]

extern fn fclose(file Ptr[CFile]) Int32

extern fn calloc(count, size UInt64) Ptr[Int32]

extern fn free(memory Ptr[Int32]) Void

test "C pointers pass to C as is" {
    file := tmpfile()
    expect_false(file.is_null())?
    expect_equal(fclose(file), 0)?

    numbers := calloc(2, 4)
    numbers.at(1).write(7)
    expect_equal(numbers.at(1).read(), 7)?
    free(numbers)
}
```

`p.read()`, `p.write(value)` and `p.at(index)` need a `T` C holds in memory: a sized number, `Int`, `Float`, `Bool` or another `Ptr`. `p.at(index)` is C's `p + index`. `null_ptr[T]()` is the null pointer, and `p.address()` is the address as a `UInt64`; nothing turns a number back into a pointer.

An `extern type` with fields is a C struct: its fields are laid out as C lays them out, in declaration order, and it passes to and from C by value, as the platform's C calling convention says, up to 16 bytes; a bigger one goes through a `Ptr`. Its fields are sized numbers, `Int`, `Float`, `Bool`, `Ptr` and other C structs. C's `div` returns its `div_t` by value:

<!-- manuscript-example: {"mode":"test"} -->
```manuscript
import expect_equal from "@std/test/test.mn"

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

Pass `--link <file>` (repeatable) to `mn build`, `mn run`, `mn test`, or `mn bench` to link an object file or static library that defines `extern fn` symbols.
