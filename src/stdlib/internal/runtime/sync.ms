// ms: allow_effect ffi

// OS-backed mutex-protected heap cell for internal stdlib concurrency.
// Contended locks sleep in the OS kernel rather than spinning.
import (
	Ptr from "@std/c.ms",

	msrt_mutex_free, msrt_mutex_lock, msrt_mutex_new,
	msrt_mutex_unlock from "@std/internal/abi/runtime.ms",
	MsMutex from "@std/internal/abi/types.ms",
	ptr_alloc, ptr_free, ptr_ref from "@std/internal/runtime/mem.ms",
)

// Handle to a heap-allocated `T` guarded by an OS mutex. Callers manage shared lifetime
// (typically via a refcount inside `T`) and call `free()` after unlocking when the last
// owner drops so `T` is destroyed outside the mutex.
export type Locked[T] {
	lock Ptr[MsMutex]
	cell Ptr[T]
}

// Allocates a new `Locked[T]` initialized with `value`.
// ms: effect ffi
export fn locked_new[T](value T) Locked[T] {
	return Locked[T](lock: msrt_mutex_new(), cell: ptr_alloc(value))
}

// Acquires the mutex and returns the raw cell pointer for in-place `ptr_ref` access.
// Pair with `unlock()`.
// ms: effect ffi
fn Locked[T].acquire() Ptr[T] {
	msrt_mutex_lock(self.lock)
	return self.cell
}

// Releases the mutex acquired by `acquire()`.
// ms: effect ffi
fn Locked[T].unlock() Void {
	msrt_mutex_unlock(self.lock)
}

// Runs `body` while holding the mutex, releasing it before returning or unwinding.
// ms: effect ffi
fn Locked[T].with[R](body fn(var &T) R) R {
	msrt_mutex_lock(self.lock)

	_guard := MutexGuard(lock: self.lock)
	var value = ptr_ref[T](self.cell)
	return body(value)
}

// Drops the inner `T` and frees both the heap cell and the OS mutex.
// ms: effect ffi
fn Locked[T].free() Void {
	ptr_free[T](self.cell)
	msrt_mutex_free(self.lock)
}

type MutexGuard {
	lock Ptr[MsMutex]
}

// ms: effect ffi
fn move MutexGuard.drop() Void {
	msrt_mutex_unlock(self.lock)
}
