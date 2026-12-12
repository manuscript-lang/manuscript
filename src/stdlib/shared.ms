// ms: allow_effect ffi

// One value with many owners. `shared(value)` moves a value into a counted block;
// `clone()` adds an owner without copying the value; the last owner to drop it drops
// the value. Any type can be shared, and a shared value can cross threads through
// promises and pipes like any other value. Design: design/proposals/shared-values.md.
import (
	Ptr from "@std/c.ms",

	msrt_shared_new,
	msrt_shared_release,
	msrt_shared_retain,
	msrt_shared_unique from "@std/internal/abi/runtime.ms",
	raw_at, raw_view from "@std/internal/runtime/raw.ms",
)

// A value with many owners. Read it with `get()`; change it with `edit()`, which
// copies it first when another owner can see it. A value that cannot be cloned is
// read-only here.
export opaque type Shared[T] {
	cell Ptr[UInt8]
}

// Moves `value` into a new shared block with one owner.
export fn shared[T](value T) Shared[T] {
	return Shared[T](msrt_shared_new(value))
}

// Adds an owner. The value is not copied: both owners see the same value.
fn Shared[T].clone() Shared[T] {
	msrt_shared_retain(self.cell)
	return Shared[T](self.cell)
}

// Runs when an owner's life ends; the last owner drops the value.
fn move Shared[T].drop() Void {
	msrt_shared_release(self.cell)
}

// Borrows the value every owner sees. It cannot change while the borrow lives.
fn hold Shared[T].get() &T {
	slot Ptr[T] := self.cell
	return raw_view[T](raw_at[T](slot, 0))
}

// Reports whether this is the only owner.
fn Shared[T].is_unique() Bool {
	return msrt_shared_unique(self.cell) == 1
}

// Borrows the value to change it. When other owners share it, this owner first
// takes its own copy, so the change is never seen through another owner.
fn var hold Shared[T Clonable].edit() &T {
	if not self.is_unique() {
		copy := msrt_shared_new(self.get().clone())
		msrt_shared_release(self.cell)
		self.cell = copy
	}

	slot Ptr[T] := self.cell
	return raw_view[T](raw_at[T](slot, 0))
}
