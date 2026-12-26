// ms: allow_effect ffi

import (
	Ptr from "@std/c.ms",

	buf_clone_val from "@std/internal/runtime/buf.ms",
	MapSlot, ProbeResult, Table, table_empty, table_find, table_live_hash,
	table_probe from "@std/internal/runtime/table.ms",
)

// A mutable key-value collection that remembers insertion order. Keys use their
// `Hashable` implementation to decide equality.
//
// <!-- manuscript-example: {"mode":"fragment","given":[]} -->
// ```manuscript
// var ages = Map[String, Int]()
// ages["ada"] = 36
// print(ages["ada"])    // 36
// print(ages.length())  // 1
// ```
export opaque type Map[T Hashable, U] {
	// Opaque 48-byte backing hash table; use `Map` methods rather than accessing
	// directly.
	table Table[MapSlot[T, U]] = table_empty[MapSlot[T, U]]()
}

fn map_find[T Hashable, U](t &Table[MapSlot[T, U]], key &T, hash UInt64) UInt? {
	return table_find(t, key, hash, (s, h, k) => s.hash == h and s.key == k)
}

fn map_probe[T Hashable, U](t &Table[MapSlot[T, U]], key &T, hash UInt64) ProbeResult {
	return table_probe(t, key, hash, (s, h, k) => s.hash == h and s.key == k)
}

fn map_entry_ptr[T Hashable, U](m &Map[T, U], key &T) Ptr[MapSlot[T, U]]? {
	found := map_find(m.table, key, table_live_hash(key.hash()))
	if found == null { return null }

	return m.table.slot_ptr(found)
}

// Makes room for `extra` more entries beyond the current length, so adding them does
// not rehash. The entries are unchanged; `extra` of zero does nothing.
fn var Map[T, U].reserve(extra UInt) Void {
	self.table.reserve(extra)
}

// Reports whether this map has no entries.
fn Map[T, U].is_empty() Bool {
	return self.length() == 0
}

// Reports whether both maps contain the same keys with equal values, regardless of
// insertion order.
fn Map[T Hashable, U Equal].equals(other &Map[T, U]) Bool {
	if self.length() != other.length() { return false }

	for slot in self.table {
		found := map_find(other.table, slot.key, slot.hash)
		if found == null or slot.value != other.table.slot_view(found).value {
			return false
		}
	}

	return true
}

// Returns a new map with the same keys, each paired with `transform(key, value)`, in
// insertion order. Keys are copied into the new map.
fn Map[T Clonable, U].map[W](transform fn(&T, &U) W) Map[T, W] {
	var out = Map[T, W]()
	out.table.reserve(self.table.length())
	for slot in self.table {
		out.table.insert_entry(
			slot.hash,
			MapSlot(
				hash: slot.hash, key: slot.key.clone(),
				value: transform(slot.key, slot.value)
			),
			null,
		)
	}
	return out
}

// Combines the entries in insertion order with `step`, starting with `initial`.
fn Map[T, U].fold[A](initial A, step fn(&A, &T, &U) A) A {
	var acc = initial
	for slot in self.table {
		acc = step(acc, slot.key, slot.value)
	}
	return acc
}

// Combines the entries in reverse insertion order with `step`, starting with
// `initial`.
fn Map[T, U].fold_right[A](initial A, step fn(&A, &T, &U) A) A {
	var acc = initial
	var i = self.table.slot_count()

	while i > 0 {
		i -= 1

		if self.table.is_live(i) {
			slot := self.table.slot_view(i)
			acc = step(acc, slot.key, slot.value)
		}
	}

	return acc
}

// Reports whether any entry satisfies `predicate`, stopping at the first match. An
// empty map returns false.
fn Map[T, U].any(predicate fn(&T, &U) Bool) Bool {
	for slot in self.table {
		if predicate(slot.key, slot.value) { return true }
	}
	return false
}

// Reports whether every entry satisfies `predicate`, stopping at the first entry
// that does not. An empty map returns true.
fn Map[T, U].all(predicate fn(&T, &U) Bool) Bool {
	for slot in self.table {
		if not predicate(slot.key, slot.value) { return false }
	}
	return true
}

// Inserts `value` only when the key is absent. The argument is evaluated even when
// the key already exists.
fn var Map[T, U].add_default(key T, value U) Void {
	h := table_live_hash(key.hash())
	res := map_probe(self.table, key, h)
	if res.found { return }

	self.table.insert_entry(
		h, MapSlot(hash: h, key: key, value: value), res.insert_at()
	)
}

// Inserts `create(key)` only when the key is absent, calling `create` once. An
// existing key keeps its value and position, and `create` is not called.
fn var Map[T, U].add_default_from(key T, create fn(&T) U) Void {
	h := table_live_hash(key.hash())
	res := map_probe(self.table, key, h)
	if res.found { return }

	value := create(key)
	self.table.insert_entry(
		h, MapSlot(hash: h, key: key, value: value), res.insert_at()
	)
}

// Removes every entry in place.
fn var Map[T, U].clear() Void {
	self.table.clear()
}

// Returns a list of borrows of the keys, in insertion order: no key is copied, and the
// map cannot change until the list's last use. `.clone()` gives a `List[T]` that owns
// copies.
fn hold Map[T, U].keys() List[&T] {
	var out List[&T] = []
	n := self.table.slot_count()
	var i UInt = 0

	while i < n {
		if self.table.is_live(i) {
			out.append(self.table.slot_view(i).key)
		}
		i += 1
	}

	return out
}

// Calls `operation(key, value)` for each entry in insertion order.
// A callback that takes `value` as `var` changes it in place, and the receiver must
// then be `var`.
fn Map[T Hashable, U].for_each(operation fn(&T, var &U) Void) Void {
	for key in self.keys() {
		operation(key, self[key])
	}
}

// Reports whether an equal key is present, using the key type's `Hashable`
// implementation.
fn Map[T, U].contains(key &T) Bool {
	if self.table.length() == 0 { return false }
	return map_find(self.table, key, table_live_hash(key.hash())) != null
}

// Returns the value stored for an equal key, or `null` when the key is absent.
fn hold Map[T, U].get(key &T) &U? {
	if self.table.length() == 0 { return null }

	found := map_find(self.table, key, table_live_hash(key.hash()))
	if found == null { return null }

	slot := self.table.slot_view(found)
	return slot.value
}

// Returns the number of entries.
fn Map[T, U].length() UInt {
	return self.table.length()
}

// Inserts or replaces a value; replacement keeps the original key and insertion
// position.
fn var Map[T, U].add(key T, value U) Void {
	h := table_live_hash(key.hash())
	res := map_probe(self.table, key, h)

	if res.found {
		var slot = self.table.slot_mut(res.pos)
		slot.value = value
		return
	}

	self.table.insert_entry(
		h, MapSlot(hash: h, key: key, value: value), res.insert_at()
	)
}

// Removes an equal key in place; the remaining entries keep their insertion order.
// An absent key changes nothing.
fn var Map[T, U].remove(key &T) Void {
	if self.table.length() == 0 { return }

	h := table_live_hash(key.hash())
	found := map_find(self.table, key, h)
	if found == null { return }

	self.table.remove_slot(h, found)
}

// Removes `key` and returns its moved value without cloning, or returns `null` when
// absent. Remaining entries keep their insertion order.
fn var Map[T, U].take(key &T) U? {
	if self.table.length() == 0 { return null }

	h := table_live_hash(key.hash())
	found := map_find(self.table, key, h)
	if found == null { return null }

	gone := self.table.take_slot(h, found)
	return gone.value
}

// Returns a deep copy with independent map and nested value storage.
fn Map[T Hashable & Clonable, U Clonable].clone() Map[T, U] {
	var out = Map[T, U]()
	out.table.reserve(self.table.length())
	for slot in self.table {
		out.table.insert_entry(
			slot.hash,
			MapSlot(hash: slot.hash, key: slot.key.clone(), value: slot.value.clone()),
			null
		)
	}
	return out
}

// Returns a new map of copies of the entries for which `predicate` is true, in
// insertion order. The callback borrows the receiver, so changing the map during
// the traversal is rejected.
fn Map[T Hashable & Clonable, U Clonable].filter(predicate fn(&T, &U) Bool) Map[T, U] {
	var out = Map[T, U]()
	for slot in self.table {
		if predicate(slot.key, slot.value) {
			out.table.insert_entry(
				slot.hash,
				MapSlot(
					hash: slot.hash, key: slot.key.clone(), value: slot.value.clone()
				),
				null,
			)
		}
	}
	return out
}

// Returns a new map with each key replaced by `transform(key, value)`, in insertion
// order, and the values copied. When two entries produce equal keys, the result keeps
// the first position and the last value.
fn Map[T Hashable & Clonable, U Clonable].map_keys[W Hashable](
	transform fn(&T, &U) W
) Map[W, U] {
	var out = Map[W, U]()
	out.reserve(self.length())
	for slot in self.table {
		out.add(transform(slot.key, slot.value), slot.value.clone())
	}
	return out
}

// Returns the stored value, or `fallback` when the key is absent, as a view of
// whichever it is. The fallback is always evaluated, and the map is not changed. Use
// `.clone()` to keep the result.
fn hold Map[T Hashable, U].get_or(key &T, hold fallback &U) &U {
	if self.table.length() == 0 { return fallback }

	found := map_find(self.table, key, table_live_hash(key.hash()))
	if found == null { return fallback }

	slot := self.table.slot_view(found)
	return slot.value
}

// Returns the first entry for which `predicate` is true as a new `MapEntry` holding
// copies of the key and value, or `null`.
fn Map[T Hashable & Clonable, U Clonable].find(
	predicate fn(&T, &U) Bool
) MapEntry[T, U]? {
	for slot in self.table {
		if predicate(slot.key, slot.value) {
			return MapEntry(key: slot.key.clone(), value: slot.value.clone())
		}
	}
	return null
}

// Searches from the end and returns the last entry for which `predicate` is true as
// a new `MapEntry` holding copies of the key and value, or `null`.
fn Map[T Hashable & Clonable, U Clonable].find_last(
	predicate fn(&T, &U) Bool
) MapEntry[T, U]? {
	var i = self.table.slot_count()

	while i > 0 {
		i -= 1

		if self.table.is_live(i) {
			slot := self.table.slot_view(i)
			if predicate(slot.key, slot.value) {
				return MapEntry(key: slot.key.clone(), value: slot.value.clone())
			}
		}
	}

	return null
}

// Returns a list of borrows of the values, in insertion order: no value is copied, and
// the map cannot change until the list's last use. `.clone()` gives a `List[U]` that
// owns copies.
fn hold Map[T Hashable, U].values() List[&U] {
	var out List[&U] = []
	n := self.table.slot_count()
	var i UInt = 0

	while i < n {
		if self.table.is_live(i) {
			out.append(self.table.slot_view(i).value)
		}
		i += 1
	}

	return out
}

// Returns a new list of `MapEntry` records in insertion order. Each record holds a copy
// of its key and value.
fn Map[T Hashable & Clonable, U Clonable].entries() List[MapEntry[T, U]] {
	var out = List[MapEntry[T, U]](reserve: self.length())
	for slot in self.table {
		out.append(MapEntry(key: slot.key.clone(), value: slot.value.clone()))
	}
	return out
}

// Copies every entry of `other` into this map in place. Existing keys keep their
// position and key but take the value from `other`; new keys append in `other`
// order. `other` is unchanged.
fn var Map[T Hashable, U Clonable].merge(other &Map[T, U]) Void {
	if other.table.length() == 0 { return }

	self.table.reserve(other.table.length())

	for slot in other.table {
		res := map_probe(self.table, slot.key, slot.hash)

		if res.found {
			var dst = self.table.slot_mut(res.pos)
			dst.value = slot.value.clone()
		} else {
			self.table.insert_entry(
				slot.hash,
				MapSlot(
					hash: slot.hash, key: buf_clone_val[T](slot.key),
					value: slot.value.clone()
				),
				res.insert_at(),
			)
		}
	}
}

// Stores `change` applied to the value for `key`, or to `initial` when the key is
// absent. The key is probed once, `initial` is always evaluated, and `change` runs once
// and must not use this map. The key is copied only when it is absent. Example:
// `counts.update(word, 0, n => n + 1)` counts occurrences.
fn var Map[T Hashable & Clonable, U].update(key &T, initial U, change fn(&U) U) Void {
	h := table_live_hash(key.hash())
	res := map_probe(self.table, key, h)

	if res.found {
		next := change(self.table.slot_view(res.pos).value)
		var slot = self.table.slot_mut(res.pos)
		slot.value = next
		return
	}

	next := change(initial)
	self.table.insert_entry(
		h, MapSlot(hash: h, key: key.clone(), value: next), res.insert_at()
	)
}

// Mutates the value for `key` in place with `change`, inserting `initial()` first when
// the key is absent. The key is probed once, `initial` runs only when absent, `change`
// runs once and must not use this map, and the key is cloned only on insert. Example:
// `groups.edit(word, () => List[Int](), (var xs) => xs.append(1))`.
fn var Map[T Hashable & Clonable, U].edit(
	key &T,
	initial fn() U,
	change fn(var &U) Void
) Void {
	h := table_live_hash(key.hash())
	res := map_probe(self.table, key, h)

	if res.found {
		var slot = self.table.slot_mut(res.pos)
		change(slot.value)
		return
	}

	var value = initial()
	change(value)
	self.table.insert_entry(
		h, MapSlot(hash: h, key: key.clone(), value: value), res.insert_at()
	)
}

/*
Keeps only the entries for which `keep(key, value)` is true, in place, like `List.retain`. The rest keep their insertion order.
`keep` is called once per entry in insertion order, before any removal.
Example: `cache.retain((key, hits) => hits > 0)` evicts unused entries.
*/
fn var Map[T Hashable & Clonable, U].retain(keep fn(&T, &U) Bool) Void {
	doomed := self.keys().filter(key => not keep(key, self[key])).clone()
	for key in doomed {
		self.remove(key)
	}
}

// One key-value pair returned by `Map.entries`.
export type MapEntry[T Hashable, U] {
	// The key; unique within its map under `Hashable` equality.
	key T
	// The value stored for `key`. Reading this field borrows from the entry.
	value U
}
