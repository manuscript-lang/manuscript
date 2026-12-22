+++
title = "SIMD and calling C"
weight = 24
+++

# SIMD and calling C

Process 16 bytes at a time with portable `Simd[T, N]` vectors, and call C libraries directly with `extern fn`, `extern type`, and `@std/c.ms`.

## Scan bytes with SIMD

Save as `simd_scan.ms` and run `ms test simd_scan.ms`. `data.load(i)` reads 16 bytes into a `Simd[UInt8, 16]` vector; `(lanes == target).bitmask()` puts each matching lane into a bit of an `Int`, and `trailing_zeros()` gives the offset of the first match. A scalar loop handles the trailing bytes.

<!-- manuscript-example: {"mode":"test"} -->
```manuscript
import (
	Bytes from "@std/bytes.ms",
	trailing_zeros from "@std/math/bits.ms",
	expect_equal from "@std/test/test.ms",
)

fn find_byte(data &Bytes, needle UInt8) UInt? {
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

fn scale_inplace(var xs &List[Int32], factor Int32) Void {
	mult := Simd[Int32, 4](fill: factor)
	var i UInt = 0
	while i + 4 <= xs.length() {
		v Simd[Int32, 4] := xs.load(i)
		xs.store(i, v * mult)
		i += 4
	}
	while i < xs.length() {
		xs[i] = xs[i] * factor
		i += 1
	}
}

test "SIMD scan and in-place vector scaling" {
	raw := "0123456789abcdef:end".view_bytes().clone()
	expect_equal(find_byte(raw, 58), 16)?
	expect_equal(find_byte(raw, 33), null)?

	var nums List[Int32] = [1, 2, 3, 4, 5]
	scale_inplace(nums, 10)
	expect_equal(nums, [10, 20, 30, 40, 50])?
}
```

- `Simd[T, N]` supports power-of-two lane counts up to 512 bits total (`Simd[UInt8, 16]`, `Simd[Int16, 32]`, `Simd[Float, 8]`).
- Integer lanes wrap without faulting; `load` and `store` fault if fewer than `N` elements remain.
- See [SIMD vectors](../core-language/types/simd.md) for all lane operators, masks, shuffles, and generic bounds.

## Call C functions and structs

Save as `c_interop.ms` and run `ms test c_interop.ms`. `extern fn` binds a C symbol by name, `extern type` declares a C struct layout, `c_str` produces an owned NUL-terminated string, and `c_memory` allocates a zero-initialized C buffer that frees automatically at scope end.

<!-- manuscript-example: {"mode":"test"} -->
```manuscript
// ms: allow_effect ffi
import (
	CChar, CInt, CSize, ConstPtr, c_memory, c_str from "@std/c.ms",
	expect_equal from "@std/test/test.ms",
)

extern type DivResult {
	quot, rem CInt
}

extern fn div(numerator, denominator CInt) DivResult
extern fn strlen(text ConstPtr[CChar]) CSize

fn measure_c_string(text &String) CSize! {
	cs := c_str(text)?
	return ok(strlen(cs.pointer()))
}

test "call C struct return, c_str, and owned CMemory" {
	res := div(17, 5)
	expect_equal(res.quot, 3)?
	expect_equal(res.rem, 2)?
	expect_equal(measure_c_string("hello")?, 5)?

	var buf = c_memory[Int32](4)?
	buf[1] = 42
	expect_equal(buf[1], 42)?
}
```

- Pass `--link path/to/lib.a` (or list libraries under `[link]` in `ms.toml`) to link static libraries or object files, or load shared libraries dynamically with `@std/c/dl.ms`.
- Use `pointer_to(x)`, `const_pointer_to(x)`, `bytes_ptr(b)`, and `list_ptr(xs)` from `@std/c.ms` inside an `extern fn` call argument to pass temporary pointers that cannot escape the call.
- See [Native functions](../core-language/functions/native-functions.md) for raw `Ptr[T]`, `CErrno[T]`, `c_fn` callbacks, and `@std/c/dl.ms`.
