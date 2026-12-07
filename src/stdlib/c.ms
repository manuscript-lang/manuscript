// Calling C. An `extern fn` uses the platform's C calling convention, and every
// pointer it takes or returns is written `Ptr[...]` or `ConstPtr[...]`. C memory
// is never freed by Manuscript: the type that owns a C resource frees it in its
// own `close`.
import Bytes from "@std/bytes.ms"

// A non-null mutable C pointer to a `T`. It copies freely and is never freed by
// Manuscript. Nullable C pointers are written `Ptr[T]?`.
export extern type Ptr[T]

// A non-null read-only C pointer to a `T`. It copies freely, cannot write through
// the address, and is never freed by Manuscript. Nullable pointers are `ConstPtr[T]?`.
export extern type ConstPtr[T]

// Reads the C value or C struct at this address (unaligned). Reading through a
// dangling pointer is undefined, as in C.
// ms: effect ffi
fn Ptr[T].read() T { ... }

// Writes `value` at this address (unaligned).
// ms: effect ffi
fn Ptr[T].write(value T) Void { ... }

// The pointer `index` elements past this one, as `p + index` in C.
// ms: effect ffi
fn Ptr[T].at(index Int) Ptr[T] { ... }

// Reinterprets this pointer as a mutable pointer to `U` (`U` is a C type or `Void`).
// ms: effect ffi
fn Ptr[T].cast[U]() Ptr[U] { ... }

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

// The read-only pointer `index` elements past this one, as `p + index` in C.
// ms: effect ffi
fn ConstPtr[T].at(index Int) ConstPtr[T] { ... }

// Reinterprets this read-only pointer as a read-only pointer to `U`.
// ms: effect ffi
fn ConstPtr[T].cast[U]() ConstPtr[U] { ... }

// Reports whether both pointers hold the same address.
fn ConstPtr[T].equals(other ConstPtr[T]) Bool { ... }

// The address as a number, as C's `uintptr_t`.
fn ConstPtr[T].address() UInt64 { ... }

// The address in hexadecimal, such as `0x7ffd5e8c`.
fn ConstPtr[T].to_string() String {
	return "0x" + self.address().to_hex()
}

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
