// Raw memory for the standard collections: element slots behind a `Ptr[T]`, in
// Manuscript's own layout. Nothing here checks a bound, a lifetime or an owner; the
// collection that calls these keeps those rules and hides the `ffi` effect from its
// callers.
import Ptr from "@std/c.ms"

// The bytes one `T` slot takes in a buffer.
export fn raw_size[T]() Int { ... }

// The slot `index` elements past `base`. `base` may be null only when no slot is read
// or written. The offset is not checked against any length.
// ms: effect ffi
export fn raw_at[T](base Ptr[T]?, index Int) Ptr[T] { ... }

// Looks at the value in a slot without taking it. The slot must hold a value.
// ms: effect ffi
export fn raw_view[T](hold slot Ptr[T]) &T { ... }

// Moves the value out of a slot. The slot holds nothing afterwards: fill it with
// `raw_put` before it is read or dropped again.
// ms: effect ffi
export fn raw_take[T](slot Ptr[T]) T { ... }

// Moves `value` into a slot that holds nothing. A value already there is overwritten,
// not dropped.
// ms: effect ffi
export fn raw_put[T](slot Ptr[T], move value T) Void { ... }

// Returns `index` when `0 <= index < length`, and faults like an out-of-range list
// index otherwise.
export fn raw_index(index, length Int) Int { ... }
