// ms: allow_effect ffi

// The growable list written in Manuscript over raw memory: the measured stand-in for
// the built-in `List` while that type moves into the standard library. It has the same
// three words, the same growth and the same faults. Not exported to programs.
// Design: design/proposals/list-in-stdlib.md.
import (
	Ptr from "@std/c.ms",

	msrt_bits_wrapping_add from "@std/internal/math.ms",
	raw_at,
	raw_index,
	raw_put,
	raw_size,
	raw_take,
	raw_view from "@std/internal/raw.ms",
)

extern fn msrt_realloc(block Ptr[UInt8]?, bytes Int) Ptr[UInt8]?

extern fn msrt_free(block Ptr[UInt8]?) Void

// Laid out as the runtime's list: the buffer, the number of values, the number of
// slots. `cap` 0 means no buffer is owned; this type builds no views yet, so that is
// the empty list.
export type StdList[T] {
	ptr Ptr[T]? = null
	len, cap Int = 0
}

// The number of values.
fn StdList[T].length() Int {
	return self.len
}

// Reports whether the list holds no values.
fn StdList[T].is_empty() Bool {
	return self.len == 0
}

// Makes room for one more value: 4 slots first, then double, as the built-in list
// grows. The slot count and the byte size fault on overflow like any integer
// arithmetic.
fn grow[T](var list StdList[T]) Void {
	cap := if list.cap == 0 { 4 } else { list.cap * 2 }
	old Ptr[UInt8]? := list.ptr
	fresh Ptr[T]? := msrt_realloc(old, cap * raw_size[T]())
	list.ptr = fresh
	list.cap = cap
}

// Adds `value` after the last one.
fn var StdList[T].append(move value T) Void {
	if self.len == self.cap { grow(self) }
	raw_put[T](raw_at[T](self.ptr, self.len), value)

	// len < cap here, so the add cannot overflow.
	self.len = msrt_bits_wrapping_add(self.len, 1)
}

// The value at `index`. Faults when `index` is negative or not below the length.
fn hold StdList[T].at(index Int) &T {
	return raw_view[T](raw_at[T](self.ptr, raw_index(index, self.len)))
}

// Replaces the value at `index`, dropping the old one. Faults like `at`.
fn var StdList[T].set(index Int, move value T) Void {
	slot := raw_at[T](self.ptr, raw_index(index, self.len))
	old := raw_take[T](slot)
	raw_put[T](slot, value)
}

// Removes and returns the last value, or `null` when the list is empty.
fn var StdList[T].pop() T? {
	if self.len == 0 { return null }

	self.len -= 1
	return raw_take[T](raw_at[T](self.ptr, self.len))
}

// Drops every value, last first, then frees the buffer. Stands in for the drop hook the
// proposal adds; until then a `StdList` is closed like a resource and is not
// `Clonable`.
fn move StdList[T].close() Void {
	var at = self.len

	while at > 0 {
		at -= 1

		gone := raw_take[T](raw_at[T](self.ptr, at))
	}

	if self.cap != 0 {
		block Ptr[UInt8]? := self.ptr
		msrt_free(block)
	}
}
