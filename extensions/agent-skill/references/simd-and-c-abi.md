# SIMD and C ABI

Manuscript ships portable `Simd[T, N]` vectors and direct C ABI interop (`extern fn`, `extern type`, `@std/c.ms`, `@std/c/dl.ms`).

## SIMD vectors (`Simd[T, N]`)

`Simd[T, N]` holds `N` lanes of numeric or `Bool` type `T` where `N` is a power of two in `2..=64` and total width is at most 512 bits (`Simd[UInt8, 16]`, `Simd[Int16, 32]`, `Simd[Float, 8]` are valid; `Simd[Int16, 3]` and `Simd[Float, 16]` are not). It is a plain copyable value and cannot cross `extern fn`.

- **Construct & index:** `Simd[T, N](fill: x)`, `v.lane(i)` (faults if `i >= N`), `xs.load(i)` / `xs.store(i, v)` on `List[T]` and `bytes.load(i)` on `Bytes` (faults if fewer than `N` elements remain; handle the tail with a scalar loop).
- **Operators & methods:** `+ - * / & | ^` and `-a`, `~a`, `not m` work lane-wise (`/` is float-only; integer lanes wrap without faulting). Comparisons (`==`, `!=`, `<`, `<=`, `>`, `>=`) return a `Simd[Bool, N]` mask — reduce with `mask.any()`, `mask.all()`, `mask.bitmask()`, or blend with `a.select(mask, b)`.
- **Shifts & shuffles:** `shift_left(n)`, `shift_right(n)`, `rotate_lanes(n)`, `reverse_lanes()`, `interleave_low(b)`, `interleave_high(b)`, `even_lanes(b)`, `odd_lanes(b)`.
- **Generic bounds (`@std/intrinsics.ms`):** `SimdNumber`, `SimdSigned`, `SimdBits`, `SimdInteger`, `SimdFloat`.

<!-- manuscript-example: {"mode":"test"} -->
```manuscript
import (
    Bytes from "@std/bytes.ms",
    trailing_zeros from "@std/math/bits.ms",
    expect_equal from "@std/test/test.ms",
)

fn find_byte_simd(data &Bytes, needle UInt8) UInt? {
    target := Simd[UInt8, 16](fill: needle)
    var i UInt = 0
    while i + 16 <= data.length() {
        lanes Simd[UInt8, 16] := data.load(i)
        bits := (lanes == target).bitmask()
        if bits != 0 {
            return i + trailing_zeros(bits).to_uint64_wrapping()
        }
        i += 16
    }
    while i < data.length() {
        if data[i] == needle {
            return i
        }
        i += 1
    }
    return null
}

test "SIMD scan finds byte across 16-byte chunks and tail" {
    data := "0123456789abcdef:ok".view_bytes().clone()
    expect_equal(find_byte_simd(data, 58), 16)?
    expect_equal(find_byte_simd(data, 33), null)?
}
```

## C ABI and FFI (`@std/c.ms`, `@std/c/dl.ms`)

Calling `extern fn` or dereferencing raw C pointers requires `// ms: allow_effect ffi` (except in `main` and `test`).

- **Declare C functions:** `extern fn name(a CInt, b CSize) CInt` calls native symbol `name`. To rename in Manuscript, declare in a private module and `import c_name as my_name from "./abi.ms"`.
- **C integer aliases (`@std/c.ms`):** `CChar`, `CShort`, `CUShort`, `CInt`, `CUInt`, `CLong`, `CULong`, `CLongLong`, `CULongLong`, `CSize`, `CSSize`, `CIntPtr`.
- **C structs & opaque handles:** `extern type Handle` is opaque behind `Ptr[Handle]`. `extern type Pair { a, b Int32 }` uses C struct layout (`c_size[T]()`, `c_align[T]()`); structs up to 16 bytes pass by value, larger ones pass via `Ptr`. Inline C arrays use `Array[T, N]`.
- **Safe owned C buffers (`@std/c.ms`):**
  - `c_str(s)?` creates an owned NUL-terminated `CStr` (rejecting embedded NUL); pass `cs.pointer()` directly inside an `extern fn` argument. Use `c_wstr(s)?` for Win32 UTF-16LE `CWStr`.
  - `c_memory[T](count)?` allocates a zeroed `CMemory[T]` buffer freed automatically at scope end (`mem[i]`, `mem[i] = v`, `mem.pointer()` inside an `extern fn` call, `mem.to_bytes()`).
- **Temporary call-site pointers (cannot escape the call):** `pointer_to(x)` (`Ptr[T]`), `const_pointer_to(x)` (`ConstPtr[T]`), `bytes_ptr(b)` (`ConstPtr[UInt8]`), `list_ptr(xs)` (`Ptr[T]`).
- **Raw pointers & errors:** Nullable C pointers are `Ptr[T]?` / `ConstPtr[T]?` (check `p != null` first). `p.read()` borrows a C struct in place (`var r = p.read(); r.field = 1`), `p.write(v)` overwrites, `cp.copy(n)` copies into a `List[T]`, `cp.decode_utf8()` decodes a NUL-terminated `ConstPtr[CChar]`. Wrap return types in `CErrno[T]` or `CLastError[T]` to capture `errno` / `GetLastError()` immediately after the call.
- **Callbacks, linking, and `dlopen`:** Pass a top-level Manuscript function to C with `c_fn(my_cb)` (`CFn[F]`, runtime threads only). Link object/static files via `--link libfoo.a` or `[link]` in `ms.toml`. Load shared libraries at runtime with `open_library(path)?` and `lib.symbol[fn(...) R]("sym")?` from `@std/c/dl.ms`.

<!-- manuscript-example: {"mode":"test"} -->
```manuscript
// ms: allow_effect ffi
import (
    CChar, CInt, CSize, ConstPtr, c_memory, c_str from "@std/c.ms",
    expect_equal from "@std/test/test.ms",
)

extern type DivT {
    quot, rem CInt
}

extern fn div(numer, denom CInt) DivT
extern fn strlen(s ConstPtr[CChar]) CSize

fn c_strlen(text &String) CSize! {
    cs := c_str(text)?
    return ok(strlen(cs.pointer()))
}

test "C struct return, c_str, and owned c_memory" {
    r := div(17, 5)
    expect_equal(r.quot, 3)?
    expect_equal(r.rem, 2)?
    expect_equal(c_strlen("manuscript")?, 10)?

    var buf = c_memory[Int32](4)?
    buf[2] = 99
    expect_equal(buf[2], 99)?
}
```
