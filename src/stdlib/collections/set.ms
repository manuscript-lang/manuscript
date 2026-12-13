// ms: allow_effect ffi

import (
	buf_clone_val from "@std/internal/runtime/buf.ms",
	SetSlot, TABLE_INDEX_REMOVED, TABLE_SLOT_MASK, TABLE_TAG_MASK, Table, table_empty,
	table_home, table_live_hash from "@std/internal/runtime/table.ms",
)

// A mutable collection of unique values that remembers insertion order. Values use
// their `Hashable` implementation to decide equality.
export opaque type Set[T Hashable] {
	// Opaque 48-byte backing hash table; use `Set` methods rather than accessing
	// directly.
	table Table[SetSlot[T]] = table_empty[SetSlot[T]]()
}

type SetProbeResult {
	found, insert_at UInt?
}

fn set_probe[T Hashable](t &Table[SetSlot[T]], key &T, hash UInt64) SetProbeResult {
	if not t.has_index() { return SetProbeResult(found: null, insert_at: null) }

	mask := t.index_mask()
	tag := hash & TABLE_TAG_MASK
	var pos = table_home(hash, mask)
	var first_removed UInt? = null

	while true {
		word := t.bucket_at(pos)
		if word == 0 {
			return SetProbeResult(found: null, insert_at: first_removed or pos)
		}

		if word == TABLE_INDEX_REMOVED {
			if first_removed == null { first_removed = pos }
		} else if (word & TABLE_TAG_MASK) == tag {
			slot_num := (word & TABLE_SLOT_MASK) - 1
			slot := t.slot_view(slot_num)
			if slot.hash == hash and slot.key == key {
				return SetProbeResult(found: slot_num, insert_at: null)
			}
		}

		pos = (pos + 1) & mask
	}
}

// Reports whether both sets contain the same values, regardless of insertion order.
fn Set[T Hashable].equals(other &Set[T]) Bool {
	if self.length() != other.length() { return false }

	for slot in self.table {
		if set_probe(other.table, slot.key, slot.hash).found == null { return false }
	}
	return true
}

// Returns a deep copy with independent storage, in the same insertion order.
fn Set[T Hashable & Clonable].clone() Set[T] {
	var out = Set[T]()
	out.table.reserve(self.table.length())
	for slot in self.table {
		out.table.insert_entry(
			slot.hash, SetSlot(hash: slot.hash, key: slot.key.clone()), null
		)
	}
	return out
}

// Reports whether this set has no elements.
fn Set[T].is_empty() Bool {
	return self.length() == 0
}

// Returns a new set of copies of the elements for which `predicate` is true, in
// insertion order. The callback borrows the receiver, so changing the set during
// the traversal is rejected.
fn Set[T Hashable & Clonable].filter(predicate fn(&T) Bool) Set[T] {
	var out = Set[T]()
	for slot in self.table {
		if predicate(slot.key) {
			out.table.insert_entry(
				slot.hash, SetSlot(hash: slot.hash, key: slot.key.clone()), null
			)
		}
	}
	return out
}

// Returns a new set of `transform(element)` for each element; when results are
// equal, the first is kept.
fn Set[T].map[U Hashable](transform fn(&T) U) Set[U] {
	var out = Set[U]()
	out.reserve(self.length())
	for slot in self.table {
		out.add(transform(slot.key))
	}
	return out
}

// Combines the elements in insertion order with `step`, starting with `initial`.
fn Set[T].fold[A](initial A, step fn(&A, &T) A) A {
	var acc = initial
	for slot in self.table {
		acc = step(acc, slot.key)
	}
	return acc
}

// Combines the elements in reverse insertion order with `step`, starting with
// `initial`.
fn Set[T].fold_right[A](initial A, step fn(&A, &T) A) A {
	var acc = initial
	var i = self.table.slot_count()

	while i > 0 {
		i -= 1
		if self.table.is_live(i) {
			acc = step(acc, self.table.slot_view(i).key)
		}
	}

	return acc
}

// Returns a copy of the first element for which `predicate` is true, or `null`.
fn Set[T Hashable & Clonable].find(predicate fn(&T) Bool) T? {
	for slot in self.table {
		if predicate(slot.key) { return slot.key.clone() }
	}
	return null
}

// Searches from the end and returns a copy of the last element for which `predicate` is
// true, or `null`.
fn Set[T Hashable & Clonable].find_last(predicate fn(&T) Bool) T? {
	var i = self.table.slot_count()

	while i > 0 {
		i -= 1

		if self.table.is_live(i) {
			slot := self.table.slot_view(i)
			if predicate(slot.key) { return slot.key.clone() }
		}
	}

	return null
}

// Reports whether any element satisfies `predicate`, stopping at the first match. An
// empty set returns false.
fn Set[T].any(predicate fn(&T) Bool) Bool {
	for slot in self.table {
		if predicate(slot.key) { return true }
	}
	return false
}

// Reports whether every element satisfies `predicate`, stopping at the first one
// that does not. An empty set returns true.
fn Set[T].all(predicate fn(&T) Bool) Bool {
	for slot in self.table {
		if not predicate(slot.key) { return false }
	}
	return true
}

// Returns a new set with this set's values followed by the values only in `other`,
// in insertion order.
fn Set[T].union(other &Set[T]) Set[T] {
	var out = Set[T]()
	out.reserve(self.length() + other.length())
	for slot in self.table {
		out.table.insert_entry(
			slot.hash, SetSlot(hash: slot.hash, key: buf_clone_val[T](slot.key)), null
		)
	}

	for slot in other.table {
		res := set_probe(out.table, slot.key, slot.hash)
		if res.found == null {
			out.table.insert_entry(
				slot.hash, SetSlot(hash: slot.hash, key: buf_clone_val[T](slot.key)),
				res.insert_at
			)
		}
	}

	return out
}

// Returns a new set of this set's values that are also in `other`, in this set's
// insertion order.
fn Set[T].intersection(other &Set[T]) Set[T] {
	var out = Set[T]()
	if other.is_empty() { return out }

	for slot in self.table {
		if set_probe(other.table, slot.key, slot.hash).found != null {
			out.table.insert_entry(
				slot.hash, SetSlot(hash: slot.hash, key: buf_clone_val[T](slot.key)),
				null
			)
		}
	}
	return out
}

// Returns a new set of this set's values that are not in `other`, in this set's
// insertion order.
fn Set[T].difference(other &Set[T]) Set[T] {
	var out = Set[T]()
	for slot in self.table {
		if set_probe(other.table, slot.key, slot.hash).found == null {
			out.table.insert_entry(
				slot.hash, SetSlot(hash: slot.hash, key: buf_clone_val[T](slot.key)),
				null
			)
		}
	}
	return out
}

// Returns a new set of the values that are in exactly one of the two sets. Neither
// set changes.
fn Set[T].symmetric_difference(other &Set[T]) Set[T] {
	var out = self.difference(other)
	for slot in other.table {
		if set_probe(self.table, slot.key, slot.hash).found == null {
			out.table.insert_entry(
				slot.hash, SetSlot(hash: slot.hash, key: buf_clone_val[T](slot.key)),
				null
			)
		}
	}
	return out
}

// Reports whether every value of this set is also in `other`.
fn Set[T].is_subset_of(other &Set[T]) Bool {
	if self.length() > other.length() { return false }
	return self.all(v => other.contains(v))
}

// Reports whether the two sets have no value in common.
fn Set[T].is_disjoint_from(other &Set[T]) Bool {
	if self.is_empty() or other.is_empty() { return true }
	if self.length() <= other.length() { return self.all(v => not other.contains(v)) }

	return other.all(v => not self.contains(v))
}

// Removes all values in place.
fn var Set[T].clear() Void {
	self.table.clear()
}

// Makes room for `extra` more values beyond the current length, so adding them does not
// rehash. The values are unchanged; `extra` of zero or below does nothing.
fn var Set[T].reserve(extra UInt) Void {
	self.table.reserve(extra)
}

// Returns a new list of copies of the values in insertion order.
fn Set[T].values() List[T] {
	var out = List[T](reserve: self.table.length())
	for slot in self.table {
		out.append(buf_clone_val[T](slot.key))
	}
	return out
}

// Calls `operation(value)` for each value in insertion order.
fn Set[T].for_each(operation fn(&T) Void) Void {
	for slot in self.table {
		operation(slot.key)
	}
}

// Reports whether an equal value is present, using the element's `Hashable`
// implementation.
fn Set[T].contains(value &T) Bool {
	if self.table.length() == 0 { return false }
	return set_probe(self.table, value, table_live_hash(value.hash())).found != null
}

// Returns the number of distinct values currently stored.
fn Set[T].length() UInt {
	return self.table.length()
}

// Adds a value in place. If an equal value is already present, it keeps its original
// value and position.
fn var Set[T].add(value T) Void {
	h := table_live_hash(value.hash())
	res := set_probe(self.table, value, h)
	if res.found != null { return }

	self.table.insert_entry(h, SetSlot(hash: h, key: value), res.insert_at)
}

// Removes an equal value in place; an absent value changes nothing.
fn var Set[T].remove(value &T) Void {
	if self.table.length() == 0 { return }

	h := table_live_hash(value.hash())
	res := set_probe(self.table, value, h)
	found := res.found
	if found == null { return }

	self.table.remove_slot(h, found)
}

// Keeps only the values for which `keep` is true, in place, like `List.retain`. The
// rest keep their insertion order. Example: `seen.retain(n => n >= 0)`.
fn var Set[T Hashable & Clonable].retain(keep fn(&T) Bool) Void {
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
