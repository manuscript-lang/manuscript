import panic from "@std/core.ms"

/*
A typed 32-bit index into a `Pool[T]` or `Interner[T]`.
Comparing and hashing compare `raw`, and the type parameter prevents mixing ids from
different pools at compile time. Example: `id := pool.add(node)`.
*/
export type Id[T] {
	// Zero-based index inside the owning pool or interner.
	raw UInt32
}

// Returns the index as a `UInt` for array indexing or diagnostics.
fn Id[T].index() UInt {
	return self.raw.to_uint64()
}

/*
A flat growable arena addressed by typed `Id[T]` handles.
Items stay at their assigned `Id[T]` for the lifetime of the pool, making cycles,
parent links, and AST/IR graphs cheap and bounds-checked without raw pointers.
Example: `var pool = Pool[String](); id := pool.add("root")`.
*/
export type Pool[T] {
	// Dense backing storage. Internal state: use the operations, not this field.
	items List[T] = []
}

// Appends `value` and returns its stable typed `Id[T]`. Faults if the pool already
// holds `UInt32` max entries.
fn var Pool[T].add(value T) Id[T] {
	raw := self.items.length().to_uint32()
	if raw == null { panic("Pool: exceeded UInt32 capacity") }
	self.items.append(value)
	return Id[T](raw: raw)
}

// Borrows the item at `id`. Faults when `id` is out of range for this pool.
fn hold Pool[T].at(id Id[T]) &T {
	return self.items[id.index()]
}

// Borrows the item at `id` for in-place mutation. Faults when `id` is out of range.
fn var hold Pool[T].at_mut(id Id[T]) &T {
	return self.items[id.index()]
}

// Mutates the item at `id` in place using `change`. Faults when `id` is out of range.
fn var Pool[T].edit(id Id[T], change fn(var &T) Void) Void {
	change(self.items[id.index()])
}

// Replaces the item at `id` with `value`. Faults when `id` is out of range.
fn var Pool[T].set(id Id[T], value T) Void {
	self.items.set(id.index(), value)
}

// Returns the number of items stored in the pool.
fn Pool[T].length() UInt {
	return self.items.length()
}

// Reports whether the pool holds no items.
fn Pool[T].is_empty() Bool {
	return self.items.is_empty()
}

// Removes every item and releases the pool's contents. Earlier `Id[T]` values become
// invalid for this pool.
fn var Pool[T].clear() Void {
	self.items.clear()
}

// Returns all valid ids in insertion order.
fn Pool[T].ids() List[Id[T]] {
	var out = List[Id[T]](reserve: self.items.length())

	for i in 0..self.items.length() {
		raw := i.to_uint32()
		if raw != null { out.append(Id[T](raw: raw)) }
	}

	return out
}

// Borrows the backing items slice in insertion order.
fn hold Pool[T].values() &List[T] {
	return self.items
}
