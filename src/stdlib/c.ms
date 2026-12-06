// Calling C. An `extern fn` uses the platform's C calling convention, and every
// pointer it takes or returns is written `Ptr[...]`. C memory is never freed by
// Manuscript: the type that owns a C resource frees it in its own `close`.

// A C pointer to a `T`. It copies freely, is never freed, and may be null. `T`
// may be an `extern type` that only C knows the layout of; reading or writing
// through the pointer needs a `T` C can hold: a sized number, `Int`, `Float`,
// `Bool` or another `Ptr`.
export extern type Ptr[T]

// Reports whether this pointer is null.
fn Ptr[T].is_null() Bool { ... }

// Reads the value this pointer points at. Reading through a null or dangling
// pointer is undefined, as in C.
fn Ptr[T].read() T { ... }

// Writes `value` where this pointer points.
fn Ptr[T].write(value T) Void { ... }

// Reports whether both pointers hold the same address.
fn Ptr[T].equals(other Ptr[T]) Bool { ... }

// The address as a number, as C's `uintptr_t`, for printing, hashing and alignment
// checks. There is no way back: a number never becomes a pointer.
fn Ptr[T].address() UInt64 { ... }

// The address in hexadecimal, such as `0x7ffd5e8c`; the null pointer is `0x0`.
fn Ptr[T].to_string() String {
	return "0x" + self.address().to_hex()
}

// The pointer `index` elements past this one, as `p + index` is in C.
fn Ptr[T].at(index Int) Ptr[T] { ... }

// The null pointer to a `T`.
export fn null_ptr[T]() Ptr[T] { ... }
