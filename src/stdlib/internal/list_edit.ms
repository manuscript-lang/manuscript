// ms: allow_effect ffi

// The three words of a `List` and how they grow: the buffer, the number
// of values, the number of slots. `cap` 0 with values is a view of another buffer, and
// is copied into its own buffer before it grows.
import (
	Ptr from "@std/c.ms",

	raw_at,
	raw_size from "@std/internal/raw.ms",
)

extern fn msrt_alloc(bytes UInt) Ptr[UInt8]?

extern fn msrt_realloc(block Ptr[UInt8]?, bytes UInt) Ptr[UInt8]?

extern fn memmove(to, from Ptr[UInt8], bytes UInt) Ptr[UInt8]?

export type ListParts[T] {
	ptr Ptr[T]? = null
	len, cap UInt = 0
}

// Makes room for `extra` more values: at least 4 slots or 32 bytes, then doubling.
export fn list_parts_reserve[T](var parts ListParts[T], extra UInt) Void {
	needed := parts.len + extra
	if needed <= parts.cap { return }

	size := raw_size[T]()
	var cap UInt = 4
	if size != 0 and 32 / size > cap { cap = 32 / size }
	if parts.cap > cap { cap = parts.cap }

	while cap < needed {
		cap *= 2
	}

	old Ptr[UInt8]? := parts.ptr

	if parts.cap != 0 {
		fresh Ptr[T]? := msrt_realloc(old, cap * size)
		parts.ptr = fresh
	} else {
		fresh Ptr[T]? := msrt_alloc(cap * size)
		if parts.len != 0 { list_parts_shift[T](fresh, parts.ptr, parts.len) }
		parts.ptr = fresh
	}

	parts.cap = cap
}

// Copies `count` slots from `from` to `to`; the two runs may overlap.
export fn list_parts_shift[T](to, from Ptr[T]?, count UInt) Void {
	target Ptr[UInt8] := raw_at[T](to, 0)
	source Ptr[UInt8] := raw_at[T](from, 0)
	void memmove(target, source, count * raw_size[T]())
}
