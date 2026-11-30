// The runtime keeps the first of equal elements, hashing them when the element type is
// hashable; the compiler lowers this call from the element type.
export extern fn msrt_list_distinct[T Equal & Clonable](values List[T]) List[T]

export extern fn msrt_list_join_fast[T](values List[T], separator String) String?

export extern fn msrt_list_range_by(start, end, step Int, max_items Int?) List[Int]!
