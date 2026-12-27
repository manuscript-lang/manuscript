import (
	Id from "@std/collections/pool.ms",
	panic from "@std/core.ms",
)

/*
A dense deduplicating table mapping equal `T` values to compact `Id[T]` handles and
back in O(1) average time.
Use it for string tables, structural type interning, and specialization keys so hot
paths compare 32-bit ids instead of deep structures. Example:
`var names = Interner[String](); id := names.intern("main")`.
*/
export type Interner[T Hashable & Clonable] {
	// Unique values in assignment order. Internal state: use the operations.
	items List[T] = []
	// Lookup from value to its `raw` index in `items`. Internal state.
	index Map[T, UInt32] = Map[T, UInt32]()
}

// Returns the existing `Id[T]` for `value`, or clones and stores it once and returns
// its newly assigned `Id[T]`.
fn var Interner[T Hashable & Clonable].intern(value &T) Id[T] {
	existing := self.index.get(value)
	if existing != null { return Id[T](raw: existing) }

	raw := self.items.length().to_uint32()
	if raw == null { panic("Interner: exceeded UInt32 capacity") }

	copy := value.clone()
	self.index.add(copy.clone(), raw)
	self.items.append(copy)
	return Id[T](raw: raw)
}

// Returns the `Id[T]` for `value` if already interned, or `null` without inserting.
fn Interner[T Hashable & Clonable].lookup(value &T) Id[T]? {
	existing := self.index.get(value)
	if existing == null { return null }

	return Id[T](raw: existing)
}

// Reports whether `value` has already been interned.
fn Interner[T Hashable & Clonable].contains(value &T) Bool {
	return self.index.contains(value)
}

// Borrows the stored value for `id`. Faults when `id` is out of range.
fn hold Interner[T Hashable & Clonable].get(id Id[T]) &T {
	return self.items[id.index()]
}

// Returns the number of unique interned values.
fn Interner[T Hashable & Clonable].length() UInt {
	return self.items.length()
}

// Reports whether no values have been interned.
fn Interner[T Hashable & Clonable].is_empty() Bool {
	return self.items.is_empty()
}

// Borrows all unique values in assignment order.
fn hold Interner[T Hashable & Clonable].values() &List[T] {
	return self.items
}
