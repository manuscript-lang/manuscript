// ms: allow_effect ffi

// The growable list written in Manuscript over raw memory: the measured stand-in for
// the built-in `List` while that type moves into the standard library. It has the same
// three words, the same growth and the same faults. Not exported to programs.
// Design: design/proposals/list-in-stdlib.md.
import (
	Ptr from "@std/c.ms",

	msrt_free, msrt_realloc from "@std/internal/abi/runtime.ms",
	raw_at, raw_index, raw_put, raw_size, raw_take,
	raw_view from "@std/internal/runtime/raw.ms",
)

// Laid out as the runtime's list: the buffer, the number of values, the number of
// slots. `cap` 0 means no buffer is owned; this type builds no views yet, so that is
// the empty list.
export type StdList[T] {
	ptr Ptr[T]?
	len, cap UInt = 0
}

// The number of values.
fn StdList[T].length() UInt {
	return self.len
}

// Reports whether the list holds no values.
fn StdList[T].is_empty() Bool {
	return self.len == 0
}

// Makes room for one more value: 4 slots first, then double, as the built-in list
// grows. The slot count and the byte size fault on overflow like any integer
// arithmetic.
fn grow[T](var list &StdList[T]) Void {
	cap UInt := if list.cap == 0 { 4 } else { list.cap * 2 }
	old Ptr[UInt8]? := list.ptr
	fresh Ptr[T]? := msrt_realloc(old, cap * raw_size[T]())
	list.ptr = fresh
	list.cap = cap
}

// Adds `value` after the last one.
fn var StdList[T].append(value T) Void {
	if self.len == self.cap { grow(self) }
	raw_put[T](raw_at[T](self.ptr, self.len), value)
	self.len += 1
}

// The value at `key`. Faults when `key` is not below the length.
fn hold StdList[T].at(key UInt) &T {
	return raw_view[T](raw_at[T](self.ptr, raw_index(key, self.len)))
}

// Replaces the value at `key`, dropping the old one. Faults like `at`.
fn var StdList[T].set(key UInt, value T) Void {
	slot := raw_at[T](self.ptr, raw_index(key, self.len))
	old := raw_take[T](slot)
	raw_put[T](slot, value)
}

// The address of the element at `index`, for in-place mutation (`xs[i].f = v`).
fn var StdList[T].slot(index UInt) Ptr[T] {
	return raw_at[T](self.ptr, raw_index(index, self.len))
}

// A borrowed cursor over a `StdList[T]`, used by `for x in xs`.
export type StdListIter[T] {
	list &StdList[T]
	at UInt = 0
}

// Advances the cursor and returns a borrowed view of the next element, or `null`.
fn var StdListIter[T].next() &T? {
	if self.at >= self.list.len { return null }

	idx := self.at
	self.at += 1
	return raw_view[T](raw_at[T](self.list.ptr, idx))
}

// Returns a zero-allocation borrowed iterator over this list's elements.
fn hold StdList[T].iterate() StdListIter[T] {
	return StdListIter[T](list: self)
}

// Removes and returns the last value, or `null` when the list is empty.
fn var StdList[T].pop() T? {
	if self.len == 0 { return null }

	self.len -= 1
	return raw_take[T](raw_at[T](self.ptr, self.len))
}

// Runs when a list's life ends: drops every value, last first, then frees the buffer.
fn move StdList[T].drop() Void {
	while self.len > 0 {
		self.len -= 1

		gone := raw_take[T](raw_at[T](self.ptr, self.len))
	}

	if self.cap != 0 {
		block Ptr[UInt8]? := self.ptr
		msrt_free(block)
	}
}

// A list holding a clone of every value, with room for exactly that many.
fn StdList[T Clonable].clone() StdList[T] {
	var out = StdList[T]()
	if self.len == 0 { return out }

	fresh Ptr[T]? := msrt_realloc(null, self.len * raw_size[T]())
	out.ptr = fresh
	out.cap = self.len

	while out.len < self.len {
		raw_put[T](
			raw_at[T](out.ptr, out.len),
			raw_view[T](raw_at[T](self.ptr, out.len)).clone()
		)
		out.len += 1
	}

	return out
}

// Reports whether both lists hold equal values in the same order.
fn StdList[T Equal].equals(other &StdList[T]) Bool {
	if self.len != other.len { return false }

	var at UInt = 0

	while at < self.len {
		if raw_view[T](raw_at[T](self.ptr, at)) != raw_view[T](raw_at[T](other.ptr, at)) {
			return false
		}

		at += 1
	}

	return true
}
