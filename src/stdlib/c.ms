// ms: allow_effect ffi

// Calling C. An `extern fn` uses the platform's C calling convention, and every
// pointer it takes or returns is written `Ptr[...]` or `ConstPtr[...]`. C memory
// is never freed by Manuscript: the type that owns a C resource frees it in its
// own `close`.
import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	panic from "@std/core.ms",
)

// C `int` (32-bit signed integer on all supported targets).
export type CInt = Int32
// C `unsigned int` (32-bit unsigned integer on all supported targets).
export type CUInt = UInt32
// C `short` (16-bit signed integer on all supported targets).
export type CShort = Int16
// C `unsigned short` (16-bit unsigned integer on all supported targets).
export type CUShort = UInt16
// C `long long` (64-bit signed integer on all supported targets).
export type CLongLong = Int64
// C `unsigned long long` (64-bit unsigned integer on all supported targets).
export type CULongLong = UInt64
// C `size_t` (64-bit unsigned integer on all supported targets).
export type CSize = UInt64
// C `ssize_t` / `ptrdiff_t` (64-bit signed integer on all supported targets).
export type CSSize = Int64
// C `intptr_t` (64-bit signed integer on all supported targets).
export type CIntPtr = Int64
// C `long` (32-bit on Windows, 64-bit on Linux and macOS).
export type CLong = Int64
// C `unsigned long` (32-bit on Windows, 64-bit on Linux and macOS).
export type CULong = UInt64
// C `char` (unsigned on Linux arm64, signed on Linux amd64, macOS, and Windows).
export type CChar = Int8

// A non-null mutable C pointer to a `T`. It copies freely and is never freed by
// Manuscript. Nullable C pointers are written `Ptr[T]?`.
export extern type Ptr[T]

// A non-null read-only C pointer to a `T`. It copies freely, cannot write through
// the address, and is never freed by Manuscript. Nullable pointers are `ConstPtr[T]?`.
export extern type ConstPtr[T]

// A C function pointer: the address of a function with C's calling convention and
// the signature `F`, such as `CFn[fn(CInt, CInt) CInt]`. It copies freely and is never
// freed by Manuscript. A nullable function pointer is `CFn[F]?`.
export extern type CFn[F Callable]

// Reports whether both function pointers hold the same address.
fn CFn[F].equals(other CFn[F]) Bool { ... }

// The address as a number, as C's `uintptr_t`. There is no way back: a number
// never becomes a function pointer.
fn CFn[F].address() UInt64 { ... }

// Reads the C value or C struct at this address (unaligned). A C struct is borrowed:
// `r := p.read()` reads `r.f` in place and `var r = p.read()` changes it in place;
// handing `p` to a call while the borrow is in use is an error. Reading through a
// dangling pointer is undefined, as in C.
// ms: effect ffi
fn Ptr[T].read() T { ... }

// Replaces the C value or C struct at this address with `value` (unaligned). Writing
// through a dangling pointer is undefined, as in C.
// ms: effect ffi
fn Ptr[T].write(value T) Void { ... }

// Reinterprets this address as a C function pointer with signature `F`, as C casts the
// `void*` that `dlsym` returns. The caller vouches that a function of that signature
// lives at the address; a wrong `F` is undefined, as in C. Calling the result checks
// `F` takes and returns C values.
// ms: effect ffi
fn Ptr[T].to_fn[F Callable]() CFn[F] { ... }

// Widens this mutable pointer to a read-only `ConstPtr[T]`.
fn Ptr[T].as_const() ConstPtr[T] { ... }

// Reports whether both pointers hold the same address.
fn Ptr[T].equals(other Ptr[T]) Bool { ... }

// The address as a number, as C's `uintptr_t`. There is no way back: a number
// never becomes a pointer.
fn Ptr[T].address() UInt64 { ... }

// The address in hexadecimal, such as `0x7ffd5e8c`.
fn Ptr[T].to_string() String {
	return "0x" + self.address().to_hex()
}

// Reads the C value or C struct at this read-only address (unaligned).
// ms: effect ffi
fn ConstPtr[T].read() T { ... }

// Copies `count` elements starting at this address into a new `List`. You vouch for
// `count`: C does not record how many elements a pointer reaches. A negative `count` faults.
// ms: effect ffi
fn ConstPtr[T].copy(count Int) List[T] {
	if count < 0 {
		panic(f"copy: negative count {count}")
	}

	var out List[T] = []
	var i = 0

	while i < count {
		out.append(const_ptr_at(self, i).read())
		i += 1
	}

	return out
}

// Reports whether both pointers hold the same address.
fn ConstPtr[T].equals(other ConstPtr[T]) Bool { ... }

// The address as a number, as C's `uintptr_t`.
fn ConstPtr[T].address() UInt64 { ... }

// The address in hexadecimal, such as `0x7ffd5e8c`.
fn ConstPtr[T].to_string() String {
	return "0x" + self.address().to_hex()
}

// Copies bytes from a NUL-terminated C string up to (excluding) the first `0` byte.
// ms: effect ffi
fn ConstPtr[CChar].to_bytes() Bytes {
	var out = BytesBuilder()
	var i = 0

	while true {
		b := const_ptr_at(self, i).read()
		if b == 0 { break }

		out.append(((b.to_int() + 256) % 256).to_uint8() or 0)
		i += 1
	}

	return out.build()
}

// Decodes a NUL-terminated UTF-8 C string, returning `null` if the bytes are not valid
// UTF-8.
// ms: effect ffi
fn ConstPtr[CChar].decode_utf8() String? {
	return self.to_bytes().decode_utf8()
}

fn low_byte(n Int) UInt8 {
	return n.to_uint8() or 0
}

// Appends the UTF-8 encoding of scalar value `cp` to `out`.
fn append_utf8(var out BytesBuilder, cp Int) Void {
	if cp < 0x80 {
		out.append(low_byte(cp))
		return
	}

	if cp < 0x800 {
		out.append(low_byte((0xC0 + (cp / 64))))
		out.append(low_byte((0x80 + (cp % 64))))
		return
	}

	if cp < 0x10000 {
		out.append(low_byte((0xE0 + (cp / 4096))))
		out.append(low_byte((0x80 + ((cp / 64) % 64))))
		out.append(low_byte((0x80 + (cp % 64))))
		return
	}

	out.append(low_byte((0xF0 + (cp / 262144))))
	out.append(low_byte((0x80 + ((cp / 4096) % 64))))
	out.append(low_byte((0x80 + ((cp / 64) % 64))))
	out.append(low_byte((0x80 + (cp % 64))))
}

// The scalar value of the UTF-16 unit `unit` at index `i`, joining a surrogate pair
// with the unit after it; null on an unpaired surrogate. The pair's width is 2, else 1.
// ms: effect ffi
fn scalar_at(wide ConstPtr[UInt16], i, unit Int) Int? {
	if unit >= 0xDC00 and unit <= 0xDFFF { return null }
	if unit < 0xD800 or unit > 0xDBFF { return unit }

	low := const_ptr_at(wide, i + 1).read().to_int()
	if low < 0xDC00 or low > 0xDFFF { return null }

	return 0x10000 + ((unit - 0xD800) * 1024) + (low - 0xDC00)
}

// Decodes a NUL-terminated UTF-16LE C wide string, returning `null` on unpaired
// surrogates.
// ms: effect ffi
fn ConstPtr[UInt16].decode_utf16() String? {
	var out = BytesBuilder()
	var i = 0

	while true {
		unit := const_ptr_at(self, i).read().to_int()
		if unit == 0 { break }

		cp := scalar_at(self, i, unit)
		if cp == null { return null }

		append_utf8(out, cp)
		i += if cp >= 0x10000 { 2 } else { 1 }
	}

	return out.build().decode_utf8()
}

// The C function pointer of top-level function `f`, for C to call back. `f` takes and
// returns C values, and C may call it only on a thread the Manuscript runtime owns;
// on any other thread the process aborts.
// ms: effect ffi
export fn c_fn[F Callable](f F) CFn[F] { ... }

// The size in bytes of C value or C struct `T` in C memory layout (`sizeof(T)`).
export fn c_size[T]() Int { ... }

// The alignment in bytes of C value or C struct `T` in C memory layout (`alignof(T)`).
export fn c_align[T]() Int { ... }

// Passes the address of mutable C-typed `place` to an `extern fn` call. Valid only
// as an `extern fn` call argument; writes from C are copied back into `place`.
// ms: effect ffi
export fn pointer_to[T](var place T) Ptr[T] { ... }

// Passes the read-only address of C-typed `place` to an `extern fn` call. Valid
// only as an `extern fn` call argument.
// ms: effect ffi
export fn const_pointer_to[T](place T) ConstPtr[T] { ... }

// Passes a read-only pointer to the bytes of `bytes` to an `extern fn` call. Valid
// only as an `extern fn` call argument; empty `Bytes` yields a non-null sentinel.
// ms: effect ffi
export fn bytes_ptr(bytes Bytes) ConstPtr[UInt8] { ... }

// Passes a mutable pointer to the elements of `list` (`T` must be a C value) to an
// `extern fn` call. Valid only as an `extern fn` call argument; an empty list
// yields a non-null sentinel.
// ms: effect ffi
export fn list_ptr[T](var list List[T]) Ptr[T] { ... }

// An owned, NUL-terminated UTF-8 byte buffer for passing strings to C APIs.
export opaque type CStr {
	// The NUL-terminated UTF-8 bytes backing this C string.
	data Bytes
}

// The byte length of this C string, excluding the trailing NUL byte.
fn CStr.length() Int {
	return self.data.length() - 1
}

// The UTF-8 bytes of this C string, excluding the trailing NUL byte.
fn CStr.to_bytes() Bytes {
	if out := self.data.slice(0, self.data.length() - 1) { return out }
	return Bytes()
}

// Passes a read-only NUL-terminated `const char*` pointer to an `extern fn` call.
// Valid only as an `extern fn` call argument.
// ms: effect ffi
fn CStr.pointer() ConstPtr[CChar] { ... }

// Encodes `text` as a NUL-terminated C string, rejecting embedded NUL bytes.
export fn c_str(text String) CStr! {
	raw := text.to_bytes()
	nul := raw.index_of_byte(0)
	if nul != null {
		return error(Error(f"c_str: string contains NUL byte at offset {nul}"))
	}

	var out = BytesBuilder()
	out.append_bytes(raw)
	out.append(0)
	return ok(CStr(out.build()))
}

// An owned, NUL-terminated UTF-16LE buffer for passing wide strings to Win32 APIs.
export opaque type CWStr {
	// The NUL-terminated UTF-16LE code units backing this wide string.
	units List[UInt16]
}

// The UTF-16 code-unit length of this wide string, excluding the trailing NUL unit.
fn CWStr.length() Int {
	return self.units.length() - 1
}

// Passes a read-only NUL-terminated `const wchar_t*` pointer to an `extern fn` call.
// Valid only as an `extern fn` call argument.
// ms: effect ffi
fn CWStr.pointer() ConstPtr[UInt16] { ... }

// Encodes `text` as a NUL-terminated UTF-16LE wide string, rejecting embedded NUL
// bytes.
export fn c_wstr(text String) CWStr! {
	raw := text.to_bytes()
	nul := raw.index_of_byte(0)
	if nul != null {
		return error(Error(f"c_wstr: string contains NUL byte at offset {nul}"))
	}

	var units List[UInt16] = []
	var i = 0
	n := raw.length()

	while i < n {
		b0 := raw.get(i).to_int()
		var cp = b0

		if b0 < 0x80 {
			i += 1
		} else if b0 < 0xE0 {
			b1 := raw.get(i + 1).to_int()
			cp = ((b0 - 0xC0) * 64) + (b1 - 0x80)
			i += 2
		} else if b0 < 0xF0 {
			b1 := raw.get(i + 1).to_int()
			b2 := raw.get(i + 2).to_int()
			cp = ((b0 - 0xE0) * 4096) + ((b1 - 0x80) * 64) + (b2 - 0x80)
			i += 3
		} else {
			b1 := raw.get(i + 1).to_int()
			b2 := raw.get(i + 2).to_int()
			b3 := raw.get(i + 3).to_int()
			cp = (
				((b0 - 0xF0) * 262144) + ((b1 - 0x80) * 4096) + ((b2 - 0x80) * 64)
				+ (b3 - 0x80)
			)
			i += 4
		}

		if cp < 0x10000 {
			units.append(cp.to_uint16() or 0)
		} else {
			adj := cp - 0x10000
			units.append((0xD800 + (adj / 1024)).to_uint16() or 0)
			units.append((0xDC00 + (adj % 1024)).to_uint16() or 0)
		}
	}

	units.append(0)
	return ok(CWStr(units))
}

// The read-only pointer `index` elements past `p`, with no bounds. Private to this
// module.
// ms: effect ffi
fn const_ptr_at[T](p ConstPtr[T], index Int) ConstPtr[T] { ... }

extern fn calloc(count, size UInt64) Ptr[Void]?

extern fn free(ptr Ptr[Void]) Void

extern fn memcpy(dst Ptr[Void], src ConstPtr[Void], size UInt64) Ptr[Void]?

// An owned, zero-initialized C heap buffer of `T` elements. Single-owner,
// non-`Clonable`, and freed automatically when closed or dropped.
export opaque type CMemory[T] {
	// The number of `T` elements allocated in this buffer.
	len Int
	// The underlying C heap allocation, or `null` when `len` is zero.
	raw Ptr[T]?
}

// The number of `T` elements in this buffer.
fn CMemory[T].length() Int {
	return self.len
}

// Reads the element at `index`; `memory[index]` is the same read. Faults if `index`
// is out of bounds; a negative index is out of bounds.
fn CMemory[T].get(index Int) T { ... }

// Writes `value` at `index`; `memory[index] = value` is the same write. Faults if
// `index` is out of bounds.
fn var CMemory[T].set(index Int, value T) Void { ... }

// Copies the raw bytes of this buffer into a new `Bytes` value.
fn CMemory[T].to_bytes() Bytes {
	p := self.raw

	if p != null and self.len > 0 {
		total := self.len * c_size[T]()
		var copy List[UInt8] = []
		var i = 0

		while i < total {
			copy.append(0)
			i += 1
		}

		void memcpy(list_ptr(copy), p, total.to_uint64() or 0)
		return Bytes(copy)
	}

	return Bytes()
}

// Passes a mutable pointer to this buffer's elements to an `extern fn` call. Valid
// only as an `extern fn` call argument; an empty buffer yields a non-null sentinel.
// ms: effect ffi
fn CMemory[T].pointer() Ptr[T] { ... }

// Frees the underlying C allocation.
fn move CMemory[T].close() Void {
	p := self.raw
	if p != null {
		free(p)
	}
}

// Allocates a zero-initialized C buffer of `count` elements of C value or C struct `T`.
export fn c_memory[T](count Int) CMemory[T]! {
	if count < 0 {
		return error(Error(f"c_memory: negative count {count}"))
	}
	if count == 0 {
		return ok(CMemory[T](0, null))
	}

	elem := c_size[T]()
	mem := calloc(count.to_uint64() or 0, elem.to_uint64() or 0)
	if mem == null {
		return error(Error("c_memory: out of memory"))
	}

	typed Ptr[T] := mem
	return ok(CMemory[T](count, typed))
}

// The return value of an `extern fn` together with the C `errno` captured
// immediately after the call. Valid only as the result type of an `extern fn`.
export type CErrno[T] {
	// The raw value returned by the C function.
	value T
	// The C `errno` captured immediately after the call.
	code CInt
}

// The return value of an `extern fn` together with the OS last-error code
// (`GetLastError()` on Windows, `errno` elsewhere) captured immediately after
// the call. Valid only as the result type of an `extern fn`.
export type CLastError[T] {
	// The raw value returned by the C function.
	value T
	// The OS error code captured immediately after the call.
	code UInt32
}
