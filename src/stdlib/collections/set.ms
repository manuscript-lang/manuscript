// A mutable collection of unique values that remembers insertion order. Values use
// their `Hashable` implementation to decide equality.
export extern type Set[T Hashable]

// Returns a deep copy with independent storage, in the same insertion order.
fn Set[T Hashable & Clonable].clone() Set[T] {
	var out = Set[T]()
	for value in self.values() {
		out.add(value.clone())
	}
	return out
}

// Reports whether this set has no elements.
fn Set[T].is_empty() Bool {
	return self.length() == 0
}

// Returns a new set of copies of the elements for which `predicate` is true, in
// insertion order. The callback borrows the receiver, so changing the set during the
// traversal is rejected.
fn Set[T Hashable & Clonable].filter(predicate fn(T) Bool) Set[T] {
	var out = Set[T]()
	for value in self.values() {
		if predicate(value) { out.add(value.clone()) }
	}
	return out
}

// Returns a new set of `transform(element)` for each element; when results are
// equal, the first is kept.
fn Set[T].map[U Hashable](transform fn(T) U) Set[U] {
	var out = Set[U]()
	for value in self.values() {
		out.add(transform(value))
	}
	return out
}

// Combines the elements in insertion order with `step`, starting with `initial`.
fn Set[T].fold[A](move initial A, step fn(A, T) A) A {
	var acc = initial
	for value in self.values() {
		acc = step(acc, value)
	}
	return acc
}

// Combines the elements in reverse insertion order with `step`, starting with
// `initial`.
fn Set[T].fold_right[A](move initial A, step fn(A, T) A) A {
	var acc = initial
	values := self.values()
	var i = values.length() - 1

	while i >= 0 {
		acc = step(acc, values[i])
		i -= 1
	}

	return acc
}

// Returns a copy of the first element for which `predicate` is true, or `null`.
fn Set[T Hashable & Clonable].find(predicate fn(T) Bool) T? {
	for value in self.values() {
		if predicate(value) { return value.clone() }
	}
	return null
}

// Searches from the end and returns a copy of the last element for which `predicate` is
// true, or `null`.
fn Set[T Hashable & Clonable].find_last(predicate fn(T) Bool) T? {
	values := self.values()
	var i = values.length() - 1

	while i >= 0 {
		if predicate(values[i]) { return values[i].clone() }

		i -= 1
	}

	return null
}

// Reports whether any element satisfies `predicate`, stopping at the first match. An
// empty set returns false.
fn Set[T].any(predicate fn(T) Bool) Bool {
	for value in self.values() {
		if predicate(value) { return true }
	}
	return false
}

// Reports whether every element satisfies `predicate`, stopping at the first one
// that does not. An empty set returns true.
fn Set[T].all(predicate fn(T) Bool) Bool {
	for value in self.values() {
		if not predicate(value) { return false }
	}
	return true
}

// Returns a new set with this set's values followed by the values only in `other`,
// in insertion order.
fn Set[T].union(other Set[T]) Set[T] {
	var out = Set[T]()
	out.reserve(self.length() + other.length())

	var left = self.values()
	left.reverse()

	while true {
		item := left.pop()
		if item == null { break }

		out.add(item)
	}

	var right = other.values()
	right.reverse()

	while true {
		item := right.pop()
		if item == null { break }

		out.add(item)
	}

	return out
}

// Returns a new set of this set's values that are also in `other`, in this set's
// insertion order.
fn Set[T].intersection(other Set[T]) Set[T] {
	var out = Set[T]()
	if other.is_empty() { return out }

	var left = self.values()
	left.reverse()

	while true {
		item := left.pop()
		if item == null { break }

		if other.contains(item) { out.add(item) }
	}

	return out
}

// Returns a new set of this set's values that are not in `other`, in this set's
// insertion order.
fn Set[T].difference(other Set[T]) Set[T] {
	var out = Set[T]()
	var left = self.values()
	left.reverse()

	while true {
		item := left.pop()
		if item == null { break }

		if not other.contains(item) { out.add(item) }
	}

	return out
}

// Returns a new set of the values that are in exactly one of the two sets. Neither
// set changes.
fn Set[T].symmetric_difference(other Set[T]) Set[T] {
	var out = self.difference(other)
	var right = other.values()
	right.reverse()

	while true {
		item := right.pop()
		if item == null { break }

		if not self.contains(item) { out.add(item) }
	}

	return out
}

// Reports whether every value of this set is also in `other`.
fn Set[T].is_subset_of(other Set[T]) Bool {
	if self.length() > other.length() { return false }
	return self.all(v => other.contains(v))
}

// Reports whether every value of `other` is also in this set.
fn Set[T].is_superset_of(other Set[T]) Bool {
	return other.is_subset_of(self)
}

// Reports whether the two sets have no value in common.
fn Set[T].is_disjoint_from(other Set[T]) Bool {
	if self.is_empty() or other.is_empty() { return true }
	if self.length() <= other.length() { return self.all(v => not other.contains(v)) }

	return other.all(v => not self.contains(v))
}

// Removes all values in place.
fn var Set[T].clear() Void { ... }

// Makes room for `extra` more values beyond the current length, so adding them does not
// rehash. The values are unchanged; `extra` of zero or below does nothing.
fn var Set[T].reserve(extra Int) Void { ... }

// Returns a new list of copies of the values in insertion order.
fn Set[T].values() List[T] { ... }

// Calls `operation(value)` for each value in insertion order.
fn Set[T].for_each(operation fn(T) Void) Void {
	for value in self.values() {
		operation(value)
	}
}

// Reports whether an equal value is present, using the element's `Hashable`
// implementation.
fn Set[T].contains(value T) Bool { ... }

// Returns the number of distinct values currently stored.
fn Set[T].length() Int { ... }

// Adds a value in place. If an equal value is already present, it keeps its original
// value and position.
fn var Set[T].add(move value T) Void { ... }

// Removes an equal value in place; an absent value changes nothing.
fn var Set[T].remove(value T) Void { ... }

// Keeps only the values for which `keep` is true, in place, like `List.retain`. The
// rest keep their insertion order. Example: `seen.retain(n => n >= 0)`.
fn var Set[T Hashable & Clonable].retain(keep fn(T) Bool) Void {
	var doomed = List[T]()
	self.for_each(
		value => {
			if not keep(value) {
				doomed.append(value.clone())
			} }
	)
	for value in doomed {
		self.remove(value)
	}
}
