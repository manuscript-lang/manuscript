// ms: allow_effect ffi

// One value with many owners. `shared(value)` moves a `Clonable` value into a
// counted block; `clone()` adds an owner without copying the value; fields,
// read-only methods, indexing, `for` loops, calls, `match`, and `&T` parameters
// borrow transparently; `edit(s)` copies on write; `take(s)` moves out in O(1)
// when unique on any thread; `is_unique(s)` checks whether `s` is the sole owner;
// the last owner to drop it drops the value immediately. Container operations are
// free-standing functions so they never shadow methods on `T` (such as `Map.get`).
// `Closeable` resources stay single-owner with lexical `close()`. Design:
// design/proposals/shared-values.md.
import (
	Ptr from "@std/c.ms",

	msrt_shared_free_shell, msrt_shared_new, msrt_shared_release, msrt_shared_retain,
	msrt_shared_unique from "@std/internal/abi/runtime.ms",
	buf_slot_at, buf_take_slot, buf_view_at from "@std/internal/runtime/buf.ms",
)

// A value with many owners. Fields, read-only methods, indexing, `for` loops,
// calls, `match`, and `&T` parameters borrow transparently (or explicitly with
// `borrow(s)`); change it with `edit(s)` (copies on write when shared), or unwrap
// it with `take(s)` (moves out in O(1) when unique).
//
// <!-- manuscript-example: {"mode":"fragment","given":[]} -->
// ```manuscript
// import Shared, edit, shared from "@std/shared.ms"
//
// cfg := shared(["a", "b"])
// var mine = cfg.clone()
// edit(mine).append("c")
// // cfg.length() is still 2; mine.length() is 3
// ```
export opaque type Shared[T Clonable] {
	cell Ptr[UInt8]?
}

// Moves `value` into a new shared block with one owner.
export fn shared[T Clonable](value T) Shared[T] {
	return Shared[T](msrt_shared_new(value))
}

// Explicitly borrows the underlying value. Prefer transparent reads (`s.field`,
// `s.method()`); use `borrow(s)` when a generic parameter would otherwise infer
// `Shared[T]` instead of `T`.
export fn borrow[T Clonable](hold value &Shared[T]) &T {
	slot Ptr[T]? := value.cell
	return buf_view_at[T](slot, 1, 0)
}

// Reports whether `value` is the only owner of its shared block.
export fn is_unique[T Clonable](value &Shared[T]) Bool {
	return msrt_shared_unique(value.cell)
}

// Borrows the underlying value to change it. When other owners share it, this
// owner first takes its own copy, so the change is never seen through another owner.
export fn edit[T Clonable](var hold value &Shared[T]) &T {
	if not is_unique(value) {
		copy := msrt_shared_new(borrow(value).clone())
		old := value.cell
		value.cell = copy
		msrt_shared_release(old)
	}

	slot Ptr[T]? := value.cell
	return buf_view_at[T](slot, 1, 0)
}

// Consumes `value` and returns an owned `T`. Moves `T` out in O(1) when this is
// the sole owner on any thread, or clones `T` when shared.
export fn take[T Clonable](value Shared[T]) T {
	var s = value

	if is_unique(s) {
		cell := s.cell
		s.cell = null

		slot Ptr[T]? := cell
		inner := buf_take_slot[T](buf_slot_at[T](slot, 1, 0))
		msrt_shared_free_shell(cell)
		return inner
	}

	return borrow(s).clone()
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
	return borrow(self) == borrow(other)
}

// Orders two shared values by comparing their underlying values.
fn Shared[T Comparable & Clonable].compare(other &Shared[T]) Int {
	return borrow(self).compare(borrow(other))
}

// Hashes the underlying value so `Shared[T]` can be used as a `Map` key or `Set`
// element.
fn Shared[T Hashable & Clonable].hash() Int {
	return borrow(self).hash()
}

// Formats the underlying value as text.
fn Shared[T Stringable & Clonable].to_string() String {
	return borrow(self).to_string()
}
