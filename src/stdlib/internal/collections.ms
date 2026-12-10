import panic from "@std/core.ms"

// The runtime keeps the first of equal elements, hashing them when the element type is
// hashable; the compiler lowers this call from the element type.
export extern fn msrt_list_distinct[T Equal & Clonable](values List[T]) List[T]

export extern fn msrt_list_join_fast[T](values List[T], separator String) String?

// Faults unless [start, end) lies within a list of length `n` and `target` is an index
// in it.
export fn check_copy_bounds(n, target, start, end UInt) Void {
	if end < start or end > n {
		panic(
			f"List.copy_within: start/end must satisfy 0 <= start <= end <= {n}; found start {start} and end {end}"
		)
	}
	if target > n {
		panic(f"List.copy_within: target must be between 0 and {n}, found {target}")
	}
}

// Reverses the elements of `items` in [start, end) in place, for `rotate`.
export fn reverse_span[T](var items &List[T], start, end UInt) Void {
	var low = start
	var high = end - 1

	while low < high {
		items.swap(low, high)
		low += 1
		high -= 1
	}
}
