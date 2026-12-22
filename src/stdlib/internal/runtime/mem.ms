// ms: allow_effect ffi

// Low-level single-slot memory primitives and single-owner heap box (`Box[T]`).
// Use `ptr_init` / `ptr_take` only when moving ownership into or out of uninitialized
// raw memory; use `ptr_ref` to borrow a live value in place, `mem_replace` to swap a
// live value without dropping it in place, and `Box[T]` for RAII heap ownership.
import (
	ConstPtr, Ptr from "@std/c.ms",
	panic from "@std/core.ms",

	msrt_free, msrt_realloc from "@std/internal/abi/runtime.ms",
)

// The byte size of one `T` value in memory.
export fn mem_size[T]() UInt { ... }

// Initializes raw (uninitialized) memory at `dst` with `value` without dropping prior
// contents.
// ms: effect ffi
export fn ptr_init[T](dst &Ptr[T], value T) Void { ... }

// Moves the live value out of `src`, leaving the memory at `src` uninitialized.
// ms: effect ffi
export fn ptr_take[T](src &Ptr[T]) T { ... }

// Borrows the live value at `src` in place (read-only with `:=`, mutable with `var`).
// ms: effect ffi
export fn ptr_ref[T](src Ptr[T]) &T { ... }

// Replaces the live value at `dst` with `value` and returns the previous value.
// ms: effect ffi
export fn mem_replace[T](var dst &T, value T) T { ... }

// Returns the pointer `off` bytes past `base`.
// ms: effect ffi
// ms: allow MSL143 low-level byte-offset pointer arithmetic for internal walkers
export fn ptr_byte_add(base ConstPtr[Void], off Int) Ptr[Void] { ... }

// Allocates a single heap slot initialized with `value`; pair with `ptr_free`.
// ms: effect ffi
export fn ptr_alloc[T](value T) Ptr[T] {
	sz := mem_size[T]()
	raw Ptr[T]? := msrt_realloc(null, if sz == 0 { 1 } else { sz })
	if raw == null { panic("out of memory") }
	ptr_init[T](raw, value)
	return raw
}

// Drops the live value at `slot` and frees the heap slot from `ptr_alloc`.
// ms: effect ffi
export fn ptr_free[T](slot Ptr[T]) Void {
	gone := ptr_take[T](slot)
	void gone
	msrt_free(slot)
}

// Single-owner heap allocation; drops the value and frees memory when dropped.
export opaque type Box[T] {
	ptr Ptr[T]
}

// Allocates a `Box[T]` holding `value`.
// ms: effect ffi
export fn box_new[T](value T) Box[T] {
	return Box[T](ptr: ptr_alloc(value))
}

// Returns the raw pointer to the boxed value (valid while the `Box[T]` is alive).
fn Box[T].raw() Ptr[T] {
	return self.ptr
}

// Borrows the boxed value immutably.
fn hold Box[T].borrow() &T {
	return ptr_ref[T](self.ptr)
}

// Borrows the boxed value mutably.
fn var hold Box[T].borrow_mut() &T {
	return ptr_ref[T](self.ptr)
}

fn move Box[T].drop() Void {
	ptr_free[T](self.ptr)
}
