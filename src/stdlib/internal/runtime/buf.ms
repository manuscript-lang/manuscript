// ms: allow_effect ffi

// Bounds-checked backing buffer for `List[T]`, `Bytes`, and `BytesBuilder`.
// `Buf[T]` is opaque outside this module and has the 24-byte `{ ptr, len, cap }` layout
// shared with the C runtime (`MsList` / `MsBytes`). Every element access checks its
// index against `len` or `cap` before computing an offset, so no code can index outside
// the buffer. `cap == 0` with `len > 0` marks a borrowed view or static data (never
// freed).
import (
	ConstPtr, Ptr from "@std/c.ms",

	memcpy, memmove from "@std/internal/abi/c.ms",
	msrt_free, msrt_realloc from "@std/internal/abi/runtime.ms",
	mem_size, ptr_init, ptr_ref, ptr_take from "@std/internal/runtime/mem.ms",
)

// Bounds-checked slot address: faults unless `index < bound`.
// ms: effect ffi
export fn buf_slot_at[T](base &Ptr[T]?, bound, index UInt) Ptr[T] { ... }

// Bounds-checked borrowed element view: faults unless `index < bound`.
// ms: effect ffi
export fn buf_view_at[T](hold base &Ptr[T]?, bound, index UInt) &T { ... }

// Reads the leading `UInt64` hash word of a bounds-checked table slot.
// ms: effect ffi
export fn buf_slot_hash[T](slot &Ptr[T]) UInt64 { ... }

// Clones a value via compiler `MOP_Clone` glue (for stdlib containers whose public
// signature predates an explicit `Clonable` bound).
// ms: effect ffi
export fn buf_clone_val[T](value &T) T { ... }

// Opaque 24-byte `{ ptr, len, cap }` buffer. `cap == 0` means no heap ownership (empty,
// borrowed slice view, or static rodata).
export opaque type Buf[T] {
	ptr Ptr[T]?
	len UInt = 0
	cap UInt = 0
}

// Returns an empty buffer.
export fn buf_empty[T]() Buf[T] {
	return Buf[T](ptr: null, len: 0, cap: 0)
}

// Reports whether `T` needs neither drop glue nor resource closing (plain bitwise
// copyable).
export fn buf_is_plain[T]() Bool { ... }

// Releases every live element (last first) and frees the backing allocation when owned.
fn move Buf[T].drop() Void {
	if self.cap == 0 { return }

	while self.len > 0 {
		self.len -= 1

		gone := ptr_take[T](buf_slot_at[T](self.ptr, self.cap, self.len))
	}

	msrt_free(self.ptr)
}

// Returns the number of live elements.
fn Buf[T].length() UInt {
	return self.len
}

// Reports whether the buffer holds no elements.
fn Buf[T].is_empty() Bool {
	return self.len == 0
}

// Returns a borrowed view of the element at `index`; faults if out of bounds.
fn hold Buf[T].at(index UInt) &T {
	return buf_view_at[T](self.ptr, self.len, index)
}

// Returns the mutable address of element `index`.
fn var Buf[T].slot(index UInt) Ptr[T] {
	return buf_slot_at[T](self.ptr, self.len, index)
}

// Appends `value`, growing the buffer (initial capacity `min_cap`, then doubling).
fn var Buf[T].push(value T, min_cap UInt = 4) Void {
	len := self.len
	cap := self.cap

	if len < cap {
		ptr_init[T](buf_slot_at[T](self.ptr, cap, len), value)
		self.len = len + 1
		return
	}

	grown := grow_storage[T](self.ptr, len, cap, 1, min_cap)
	self.ptr = grown.ptr
	self.cap = grown.cap
	ptr_init[T](buf_slot_at[T](grown.ptr, grown.cap, len), value)
	self.len = len + 1
}

// Ensures capacity for at least `extra` additional elements without changing `len`.
fn var Buf[T].reserve(extra UInt, min_cap UInt = 4) Void {
	if extra == 0 { return }

	need := self.len + extra
	if self.cap != 0 and need <= self.cap { return }

	grown := grow_storage[T](self.ptr, self.len, self.cap, extra, min_cap)
	self.ptr = grown.ptr
	self.cap = grown.cap
}

// Overwrites the element at `index` in place, dropping the previous value.
fn var Buf[T].set_at(index UInt, value T) Void {
	slot := buf_slot_at[T](self.ptr, self.len, index)

	if buf_is_plain[T]() {
		ptr_init[T](slot, value)
		return
	}

	old := ptr_take[T](slot)
	ptr_init[T](slot, value)
}

// Replaces the element at `index` in place and returns the previous value.
fn var Buf[T].replace_at(index UInt, value T) T {
	slot := buf_slot_at[T](self.ptr, self.len, index)
	old := ptr_take[T](slot)
	ptr_init[T](slot, value)
	return old
}

// Swaps the elements at `i` and `j` in place.
fn var Buf[T].swap_at(i, j UInt) Void {
	if not buf_is_plain[T]() and i == j { return }

	len := self.len
	ptr := self.ptr
	slot_a := buf_slot_at[T](ptr, len, i)
	slot_b := buf_slot_at[T](ptr, len, j)
	a := ptr_take[T](slot_a)
	b := ptr_take[T](slot_b)
	ptr_init[T](slot_a, b)
	ptr_init[T](slot_b, a)
}

// Removes and returns the last element, or `null` when empty.
fn var Buf[T].pop() T? {
	len := self.len
	if len == 0 { return null }

	if buf_is_plain[T]() {
		next := len - 1
		self.len = next
		return ptr_take[T](buf_slot_at[T](self.ptr, len, next))
	}

	cap := self.cap

	if cap >= len {
		next := len - 1
		self.len = next
		return ptr_take[T](buf_slot_at[T](self.ptr, cap, next))
	}

	owned := grow_storage[T](self.ptr, len, 0, 0, len)
	self.ptr = owned.ptr
	self.cap = owned.cap

	next := len - 1
	self.len = next
	return ptr_take[T](buf_slot_at[T](self.ptr, self.cap, next))
}

// Inserts `value` before `index` (caller checks `index <= self.len`).
fn var Buf[T].insert_at(index UInt, value T) Void {
	if self.len >= self.cap { grow(self, 1, 4) }

	tail := self.len - index
	sz := mem_size[T]()
	if tail > 0 and sz > 0 {
		void memmove(
			buf_slot_at[T](self.ptr, self.cap, index + 1),
			buf_slot_at[T](self.ptr, self.cap, index), tail * sz
		)
	}

	slot := buf_slot_at[T](self.ptr, self.cap, index)
	ptr_init[T](slot, value)
	self.len += 1
}

// Removes the element at `index` (caller checks `index < self.len`).
fn var Buf[T].remove_at(index UInt) Void {
	ensure_owned(self)

	gone := ptr_take[T](buf_slot_at[T](self.ptr, self.len, index))
	tail := self.len - index - 1
	sz := mem_size[T]()
	if tail > 0 and sz > 0 {
		void memmove(
			buf_slot_at[T](self.ptr, self.len, index),
			buf_slot_at[T](self.ptr, self.len, index + 1), tail * sz
		)
	}
	self.len -= 1
}

// Drops elements past `length`, keeping allocated capacity.
fn var Buf[T].truncate(length UInt) Void {
	if length >= self.len { return }

	if buf_is_plain[T]() {
		self.len = length
		return
	}

	ensure_owned(self)

	while self.len > length {
		slot := buf_slot_at[T](self.ptr, self.cap, self.len - 1)
		gone := ptr_take[T](slot)
		self.len -= 1
	}
}

// Empties a POD/byte buffer without freeing its capacity.
fn var Buf[T].clear_plain() Void {
	self.len = 0
}

// Shrinks a POD/byte buffer to `new_len` without reallocating or copying.
fn var Buf[T].truncate_plain(new_len UInt) Void {
	if new_len < self.len { self.len = new_len }
}

// Moves `count` elements starting at `start` bitwise into a fresh owning buffer.
fn take_range[T](buf &Buf[T], start, count UInt) Buf[T] {
	var out = buf_empty[T]()
	if count == 0 { return out }

	sz := mem_size[T]()
	fresh Ptr[T]? := msrt_realloc(null, if sz == 0 { 1 } else { count * sz })
	if sz > 0 {
		void memcpy(
			buf_slot_at[T](fresh, count, 0), buf_slot_at[T](buf.ptr, buf.len, start),
			count * sz
		)
	}
	out.ptr = fresh
	out.len = count
	out.cap = count
	return out
}

// Moves `[start, end)` out into a fresh buffer and closes the gap (caller checks
// bounds).
fn var Buf[T].drain_range(start, end UInt) Buf[T] {
	ensure_owned(self)

	removed := end - start
	out := take_range(self, start, removed)
	sz := mem_size[T]()
	tail := self.len - end
	if tail > 0 and sz > 0 {
		void memmove(
			buf_slot_at[T](self.ptr, self.cap, start),
			buf_slot_at[T](self.ptr, self.cap, end), tail * sz
		)
	}
	self.len -= removed
	return out
}

// Replaces `delete_count` elements starting at `start` with `replacement` (caller
// checks bounds), returning the removed elements in a fresh buffer so the caller closes
// them only after `self` and `replacement` are in their final state.
fn var Buf[T].splice_range(start, delete_count UInt, replacement Buf[T]) Buf[T] {
	var rep = replacement
	if delete_count == self.len and rep.cap != 0 and self.cap < rep.len {
		return steal_buf(self, rep)
	}

	rep_len := rep.len
	new_len := self.len - delete_count + rep_len

	if new_len > self.cap and new_len > self.len {
		grow(self, new_len - self.len, 4)
	} else {
		ensure_owned(self)
	}

	removed := take_range(self, start, delete_count)
	sz := mem_size[T]()
	tail := self.len - start - delete_count
	if tail > 0 and sz > 0 {
		void memmove(
			buf_slot_at[T](self.ptr, self.cap, start + rep_len),
			buf_slot_at[T](self.ptr, self.cap, start + delete_count), tail * sz
		)
	}
	if rep_len > 0 and sz > 0 {
		void memcpy(
			buf_slot_at[T](self.ptr, self.cap, start),
			buf_slot_at[T](rep.ptr, rep.len, 0), rep_len * sz
		)
	}
	self.len = new_len
	rep.len = 0
	return removed
}

// Returns a non-owning view of `[start, end)` (caller checks
// `start <= end <= self.len`).
fn hold Buf[T].view_range(start, end UInt) Buf[T] {
	n := end - start
	if n == 0 { return buf_empty[T]() }

	return Buf[T](ptr: buf_slot_at[T](self.ptr, self.len, start), len: n, cap: 0)
}

// Moves this buffer out and leaves `self` empty.
fn var Buf[T].take_buf() Buf[T] {
	out := Buf[T](ptr: self.ptr, len: self.len, cap: self.cap)
	self.ptr = null
	self.len = 0
	self.cap = 0
	return out
}

// Copies all bytes of `src` onto the end of `self` (for byte buffers).
fn var Buf[UInt8].append_bytes_buf(src &Buf[UInt8]) Void {
	n := src.len
	if n == 0 { return }

	self.reserve(n, 32)
	void memcpy(
		buf_slot_at[UInt8](self.ptr, self.cap, self.len),
		buf_slot_at[UInt8](src.ptr, src.len, 0), n
	)
	self.len += n
}

// Returns an independent byte copy of `self`.
fn Buf[UInt8].clone_bytes() Buf[UInt8] {
	return self.clone_plain()
}

// Returns an independent bitwise copy of `self` (caller checks `buf_is_plain[T]()`).
fn Buf[T].clone_plain() Buf[T] {
	n := self.len
	if n == 0 { return buf_empty[T]() }

	sz := mem_size[T]()
	fresh Ptr[T]? := msrt_realloc(null, if sz == 0 { 1 } else { n * sz })
	if sz > 0 {
		void memcpy(buf_slot_at[T](fresh, n, 0), buf_slot_at[T](self.ptr, n, 0), n * sz)
	}
	return Buf[T](ptr: fresh, len: n, cap: n)
}

// Returns a non-null read-only pointer to the first byte (or a non-null sentinel if
// empty).
fn Buf[UInt8].data_ptr() ConstPtr[UInt8] {
	if self.len == 0 { return buf_slot_at[UInt8](null, 1, 0).as_const() }
	return buf_slot_at[UInt8](self.ptr, self.len, 0).as_const()
}

fn steal_buf[T](var dst, src &Buf[T]) Buf[T] {
	old := if dst.cap != 0 {
		Buf[T](ptr: dst.ptr, len: dst.len, cap: dst.cap)
	} else {
		buf_empty[T]()
	}
	dst.ptr = src.ptr
	dst.len = src.len
	dst.cap = src.cap
	src.ptr = null
	src.len = 0
	src.cap = 0
	return old
}

type BufStorage[T] {
	cap UInt
	ptr Ptr[T]?
}

fn ensure_owned[T](var buf &Buf[T]) Void {
	if buf.cap != 0 or buf.len == 0 { return }

	owned := grow_storage[T](buf.ptr, buf.len, 0, 0, buf.len)
	buf.ptr = owned.ptr
	buf.cap = owned.cap
}

fn grow_cap(start, need UInt) UInt {
	var next = start
	while next < need { next *= 2 }
	return next
}

fn grow_storage[T](ptr Ptr[T]?, len, cap, extra, min_cap UInt) BufStorage[T] {
	need := len + extra
	sz := mem_size[T]()

	if cap == 0 {
		start := if len == 0 { min_cap } else if extra == 0 { len } else { len * 2 }
		next := grow_cap(start, need)
		fresh Ptr[T]? := msrt_realloc(null, if sz == 0 { 1 } else { next * sz })
		if len > 0 and sz > 0 {
			void memcpy(
				buf_slot_at[T](fresh, next, 0), buf_slot_at[T](ptr, len, 0), len * sz
			)
		}
		return BufStorage[T](cap: next, ptr: fresh)
	}

	next := grow_cap(if cap < min_cap { min_cap } else { cap }, need)
	fresh Ptr[T]? := msrt_realloc(ptr, if sz == 0 { 1 } else { next * sz })
	return BufStorage[T](cap: next, ptr: fresh)
}

fn grow[T](var buf &Buf[T], extra, min_cap UInt) Void {
	grown := grow_storage[T](buf.ptr, buf.len, buf.cap, extra, min_cap)
	buf.ptr = grown.ptr
	buf.cap = grown.cap
}

type SortScratch[T] {
	cap UInt
	ptr Ptr[T]?
}

fn move SortScratch[T].drop() Void {
	if self.ptr != null { msrt_free(self.ptr) }
}

type HoleGuard[T] {
	dst_cap, scratch_cap, hole UInt
	dst, scratch Ptr[T]?
}

fn move HoleGuard[T].drop() Void {
	ptr_init[T](
		buf_slot_at[T](self.dst, self.dst_cap, self.hole),
		ptr_take[T](buf_slot_at[T](self.scratch, self.scratch_cap, 0))
	)
}

type MergeLeftGuard[T] {
	dst_cap, scratch_cap, out, left, left_len UInt
	dst, scratch Ptr[T]?
}

fn move MergeLeftGuard[T].drop() Void {
	if self.left < self.left_len {
		sz := mem_size[T]()

		if sz > 0 {
			rem := self.left_len - self.left
			void memcpy(
				buf_slot_at[T](self.dst, self.dst_cap, self.out),
				buf_slot_at[T](self.scratch, self.scratch_cap, self.left), rem * sz
			)
		}
	}
}

type MergeRightGuard[T] {
	dst_cap, scratch_cap, out, right UInt
	dst, scratch Ptr[T]?
}

fn move MergeRightGuard[T].drop() Void {
	if self.right > 0 {
		sz := mem_size[T]()
		if sz > 0 {
			void memcpy(
				buf_slot_at[T](self.dst, self.dst_cap, self.out - self.right),
				buf_slot_at[T](self.scratch, self.scratch_cap, 0), self.right * sz
			)
		}
	}
}

fn buf_sort_small[T](var buf &Buf[T], compare fn(&T, &T) Int) Void {
	n := buf.len
	var i UInt = 1

	while i < n {
		var j = i

		while j > 0 and compare(buf.at(j), buf.at(j - 1)) < 0 {
			buf.swap_at(j - 1, j)
			j -= 1
		}

		i += 1
	}
}

type SortBuf[T] {
	len, scratch_cap UInt
	ptr, scratch Ptr[T]?
}

fn buf_is_sorted[T](ptr Ptr[T]?, n UInt, compare fn(&T, &T) Int) Bool {
	for i in 1..n {
		if compare(buf_view_at[T](ptr, n, i), buf_view_at[T](ptr, n, i - 1)) < 0 {
			return false
		}
	}
	return true
}

fn buf_sort_run[T](sb SortBuf[T], start, end UInt, compare fn(&T, &T) Int) Void {
	var i = start + 1

	while i < end {
		if (
			compare(
				buf_view_at[T](sb.ptr, sb.len, i), buf_view_at[T](sb.ptr, sb.len, i - 1)
			) < 0
		) {
			ptr_init[T](
				buf_slot_at[T](sb.scratch, sb.scratch_cap, 0),
				ptr_take[T](buf_slot_at[T](sb.ptr, sb.len, i))
			)

			var guard = HoleGuard[T](
				dst: sb.ptr, dst_cap: sb.len, scratch: sb.scratch,
				scratch_cap: sb.scratch_cap, hole: i
			)
			var j = i - 1
			ptr_init[T](
				buf_slot_at[T](sb.ptr, sb.len, i),
				ptr_take[T](buf_slot_at[T](sb.ptr, sb.len, j))
			)
			guard.hole = j

			while (
				j > start
				and compare(
					buf_view_at[T](sb.scratch, sb.scratch_cap, 0),
					buf_view_at[T](sb.ptr, sb.len, j - 1)
				) < 0
			) {
				ptr_init[T](
					buf_slot_at[T](sb.ptr, sb.len, j),
					ptr_take[T](buf_slot_at[T](sb.ptr, sb.len, j - 1))
				)
				j -= 1
				guard.hole = j
			}
		}

		i += 1
	}
}

fn buf_merge_left[T](sb SortBuf[T], lo, mid, hi UInt, compare fn(&T, &T) Int) Void {
	sz := mem_size[T]()
	left_len := mid - lo
	if sz > 0 {
		void memcpy(
			buf_slot_at[T](sb.scratch, sb.scratch_cap, 0),
			buf_slot_at[T](sb.ptr, sb.len, lo), left_len * sz
		)
	}

	var guard = MergeLeftGuard[T](
		dst: sb.ptr, dst_cap: sb.len, scratch: sb.scratch, scratch_cap: sb.scratch_cap,
		out: lo, left: 0, left_len: left_len
	)
	var r = mid

	while guard.left < left_len and r < hi {
		r_slot := buf_slot_at[T](sb.ptr, sb.len, r)
		l_slot := buf_slot_at[T](sb.scratch, sb.scratch_cap, guard.left)

		if compare(ptr_ref[T](r_slot), ptr_ref[T](l_slot)) < 0 {
			ptr_init[T](buf_slot_at[T](sb.ptr, sb.len, guard.out), ptr_take[T](r_slot))
			r += 1
		} else {
			ptr_init[T](buf_slot_at[T](sb.ptr, sb.len, guard.out), ptr_take[T](l_slot))
			guard.left += 1
		}

		guard.out += 1
	}
}

fn buf_merge_right[T](sb SortBuf[T], lo, mid, hi UInt, compare fn(&T, &T) Int) Void {
	sz := mem_size[T]()
	right_len := hi - mid
	if sz > 0 {
		void memcpy(
			buf_slot_at[T](sb.scratch, sb.scratch_cap, 0),
			buf_slot_at[T](sb.ptr, sb.len, mid), right_len * sz
		)
	}

	var guard = MergeRightGuard[T](
		dst: sb.ptr, dst_cap: sb.len, scratch: sb.scratch, scratch_cap: sb.scratch_cap,
		out: hi, right: right_len
	)
	var l = mid

	while l > lo and guard.right > 0 {
		r_slot := buf_slot_at[T](sb.scratch, sb.scratch_cap, guard.right - 1)
		l_slot := buf_slot_at[T](sb.ptr, sb.len, l - 1)

		if compare(ptr_ref[T](r_slot), ptr_ref[T](l_slot)) < 0 {
			l -= 1
			guard.out -= 1
			ptr_init[T](buf_slot_at[T](sb.ptr, sb.len, guard.out), ptr_take[T](l_slot))
		} else {
			guard.right -= 1
			guard.out -= 1
			ptr_init[T](buf_slot_at[T](sb.ptr, sb.len, guard.out), ptr_take[T](r_slot))
		}
	}
}

fn buf_merge_pass[T](sb SortBuf[T], width UInt, compare fn(&T, &T) Int) Void {
	var lo UInt = 0

	while lo < sb.len {
		mid := lo + width
		if mid >= sb.len { return }

		var hi = mid + width
		if hi > sb.len { hi = sb.len }

		if (
			compare(
				buf_view_at[T](sb.ptr, sb.len, mid),
				buf_view_at[T](sb.ptr, sb.len, mid - 1)
			) < 0
		) {
			if mid - lo <= hi - mid {
				buf_merge_left(sb, lo, mid, hi, compare)
			} else {
				buf_merge_right(sb, lo, mid, hi, compare)
			}
		}

		lo = hi
	}
}

// Sorts the elements in place stably using direct merge sort on contiguous storage.
fn var Buf[T].sort(compare fn(&T, &T) Int) Void {
	n := self.len
	if n <= 1 or buf_is_sorted(self.ptr, n, compare) { return }

	ensure_owned(self)

	if n <= 24 {
		buf_sort_small(self, compare)
		return
	}

	scratch_cap := (n + 1) / 2
	sz := mem_size[T]()
	raw Ptr[T]? := msrt_realloc(null, if sz == 0 { 1 } else { scratch_cap * sz })
	scratch := SortScratch[T](ptr: raw, cap: scratch_cap)
	sb := SortBuf[T](
		len: n, scratch_cap: scratch.cap, ptr: self.ptr, scratch: scratch.ptr
	)
	var start UInt = 0

	while start < n {
		var end = start + 24
		if end > n { end = n }
		buf_sort_run(sb, start, end, compare)
		start = end
	}

	var width UInt = 24

	while width < n {
		buf_merge_pass(sb, width, compare)
		width += width
	}
}
