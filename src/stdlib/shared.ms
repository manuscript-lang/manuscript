// ms: allow_effect ffi

// One value with many owners. `shared(value)` moves a `Clonable` value into a
// counted block; `clone()` adds an owner without copying the value; `get()`
// borrows the value read-only; `edit()` copies on write; `take()` moves out in
// O(1) when unique on any thread; `is_unique()` checks whether this is the sole
// owner; the last owner to drop it drops the value immediately. `Closeable`
// resources stay single-owner with lexical `close()`.
// Design: design/proposals/shared-values.md.
import (
	Ptr from "@std/c.ms",

	msrt_shared_free_shell, msrt_shared_new, msrt_shared_release, msrt_shared_retain,
	msrt_shared_unique from "@std/internal/abi/runtime.ms",
	buf_slot_at, buf_view_at from "@std/internal/runtime/buf.ms",
	ptr_take from "@std/internal/runtime/mem.ms",
)

// A value with many owners. Read it with `get()`, change it with `edit()`
// (copies on write when shared), or unwrap it with `take()` (moves out in O(1)
// when unique).
//
// <!-- manuscript-example: {"mode":"fragment","given":[]} -->
// ```manuscript
// import Shared, shared from "@std/shared.ms"
//
// cfg := shared(["a", "b"])
// var mine = cfg.clone()
// mine.edit().append("c")
// // cfg.get().length() is still 2; mine.get().length() is 3
// ```
export opaque type Shared[T Clonable] {
	// ms: allow MSL143 points at the type-erased runtime shared cell for payload T
	cell Ptr[Void]?
}

// Moves `value` into a new shared block with one owner.
export fn shared[T Clonable](value T) Shared[T] {
	return Shared[T](msrt_shared_new(value))
}

// Borrows the underlying value read-only.
fn hold Shared[T].get() &T {
	slot Ptr[T]? := self.cell
	return buf_view_at[T](slot, 1, 0)
}

// Reports whether this is the only owner of its shared block.
fn Shared[T].is_unique() Bool {
	return msrt_shared_unique(self.cell)
}

// Borrows the underlying value to change it. When other owners share it, this
// owner first takes its own copy, so the change is never seen through another owner.
fn var hold Shared[T].edit() &T {
	if not self.is_unique() {
		copy := msrt_shared_new(self.get().clone())
		old := self.cell
		self.cell = copy
		msrt_shared_release(old)
	}

	slot Ptr[T]? := self.cell
	return buf_view_at[T](slot, 1, 0)
}

// Consumes this owner and returns an owned `T`. Moves `T` out in O(1) when this is
// the sole owner on any thread, or clones `T` when shared.
fn move Shared[T].take() T {
	var s = self

	if s.is_unique() {
		cell := s.cell
		s.cell = null

		slot Ptr[T]? := cell
		inner := ptr_take[T](buf_slot_at[T](slot, 1, 0))
		msrt_shared_free_shell(cell)
		return inner
	}

	return s.get().clone()
}

// Adds an owner. The value is not copied: both owners see the same value.
fn Shared[T].clone() Shared[T] {
	msrt_shared_retain(self.cell)
	return Shared[T](self.cell)
}

// Runs when an owner's life ends; the last owner drops the value.
fn move Shared[T].drop() Void {
	if self.cell != null {
		msrt_shared_release(self.cell)
	}
}

// Reports whether two shared values are equal by comparing their underlying values.
fn Shared[T Equal & Clonable].equals(other &Shared[T]) Bool {
	return self.get() == other.get()
}

// Orders two shared values by comparing their underlying values.
fn Shared[T Comparable & Clonable].compare(other &Shared[T]) Int {
	return self.get().compare(other.get())
}

// Hashes the underlying value so `Shared[T]` can be used as a `Map` key or `Set`
// element.
fn Shared[T Hashable & Clonable].hash() Int {
	return self.get().hash()
}

// Formats the underlying value as text.
fn Shared[T Stringable & Clonable].to_string() String {
	return self.get().to_string()
}
