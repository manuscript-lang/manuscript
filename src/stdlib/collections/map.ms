// ms: allow_effect ffi

import (
	Ptr from "@std/c.ms",

	raw_view from "@std/internal/runtime/raw.ms",
)

// A mutable key-value collection that remembers insertion order. Keys use their
// `Hashable` implementation to decide equality.
export extern type Map[T Hashable, U]

// The entry slots a map has, live or removed: the range `msrt_map_key_at` and
// `msrt_map_value_at` take.
extern fn msrt_map_slots[K Hashable, V](hold map Map[K, V]) UInt

// Where the key of the entry in `slot` lives, or null when that entry was removed.
extern fn msrt_map_key_at[K Hashable, V](hold map Map[K, V], slot UInt) Ptr[K]?

// Where the value of the entry in `slot` lives, or null when that entry was removed.
extern fn msrt_map_value_at[K Hashable, V](hold map Map[K, V], slot UInt) Ptr[V]?

// Makes room for `extra` more entries beyond the current length, so adding them does
// not rehash. The entries are unchanged; `extra` of zero or below does nothing.
fn var Map[T, U].reserve(extra Int) Void { ... }

// Reports whether this map has no entries.
fn Map[T, U].is_empty() Bool {
	return self.length() == 0
}

// Returns a new map with the same keys, each paired with `transform(key, value)`, in
// insertion order. Keys are copied into the new map.
fn Map[T Clonable, U].map[W](transform fn(&T, &U) W) Map[T, W] {
	var out = Map[T, W]()
	for key in self.keys() {
		out.add(key.clone(), transform(key, self[key]))
	}
	return out
}

// Combines the entries in insertion order with `step`, starting with `initial`.
fn Map[T, U].fold[A](initial A, step fn(&A, &T, &U) A) A {
	var acc = initial
	for key in self.keys() {
		acc = step(acc, key, self[key])
	}
	return acc
}

// Combines the entries in reverse insertion order with `step`, starting with
// `initial`.
fn Map[T, U].fold_right[A](initial A, step fn(&A, &T, &U) A) A {
	var acc = initial
	keys := self.keys()
	var i = keys.length()

	while i > 0 {
		i -= 1
		acc = step(acc, keys[i], self[keys[i]])
	}

	return acc
}

// Reports whether any entry satisfies `predicate`, stopping at the first match. An
// empty map returns false.
fn Map[T, U].any(predicate fn(&T, &U) Bool) Bool {
	for key in self.keys() {
		if predicate(key, self[key]) { return true }
	}
	return false
}

// Reports whether every entry satisfies `predicate`, stopping at the first entry
// that does not. An empty map returns true.
fn Map[T, U].all(predicate fn(&T, &U) Bool) Bool {
	for key in self.keys() {
		if not predicate(key, self[key]) { return false }
	}
	return true
}

// Inserts `value` only when the key is absent. The argument is evaluated even when
// the key already exists.
fn var Map[T, U].add_default(key T, value U) Void { ... }

// Inserts `create(key)` only when the key is absent, calling `create` once. An
// existing key keeps its value and position, and `create` is not called.
fn var Map[T, U].add_default_from(key T, create fn(&T) U) Void {
	if self.contains(key) { return }

	value := create(key)
	self.add(key, value)
}

// Removes every entry in place.
fn var Map[T, U].clear() Void { ... }

// Returns a list of borrows of the keys, in insertion order: no key is copied, and the
// map cannot change until the list's last use. `.clone()` gives a `List[T]` that owns
// copies.
fn hold Map[T, U].keys() List[&T] {
	var out List[&T] = []

	for slot in 0..msrt_map_slots(self) {
		key := msrt_map_key_at(self, slot)
		if key != null {
			out.append(raw_view[T](key))
		}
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
fn Map[T, U].contains(key &T) Bool { ... }

// Returns the value stored for an equal key, or `null` when the key is absent.
fn hold Map[T, U].get(key &T) &U? { ... }

// Returns the number of entries.
fn Map[T, U].length() UInt { ... }

// Inserts or replaces a value; replacement keeps the original key and insertion
// position.
fn var Map[T, U].add(key T, value U) Void { ... }

// Removes an equal key in place; the remaining entries keep their insertion order.
// An absent key changes nothing.
fn var Map[T, U].remove(key &T) Void { ... }

// Returns a deep copy with independent map and nested value storage.
fn Map[T Hashable & Clonable, U Clonable].clone() Map[T, U] {
	var out = Map[T, U]()
	for key in self.keys() {
		out.add(key.clone(), self[key].clone())
	}
	return out
}

// Returns a new map of copies of the entries for which `predicate` is true, in
// insertion order. The callback borrows the receiver, so changing the map during
// the traversal is rejected.
fn Map[T Hashable & Clonable, U Clonable].filter(predicate fn(&T, &U) Bool) Map[T, U] {
	var out = Map[T, U]()

	for key in self.keys() {
		value := self[key]
		if predicate(key, value) { out.add(key.clone(), value) }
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

	for key in self.keys() {
		value := self[key]
		out.add(transform(key, value), value)
	}

	return out
}

// Returns the stored value, or `fallback` when the key is absent, as a view of
// whichever it is. The fallback is always evaluated, and the map is not changed. Use
// `.clone()` to keep the result.
fn hold Map[T Hashable, U].get_or(key &T, hold fallback &U) &U {
	return self.get(key) or fallback
}

// Returns the first entry for which `predicate` is true as a new `MapEntry` holding
// copies of the key and value, or `null`.
fn Map[T Hashable & Clonable, U Clonable].find(
	predicate fn(&T, &U) Bool
) MapEntry[T, U]? {
	for key in self.keys() {
		value := self[key]
		if predicate(key, value) { return MapEntry(key: key.clone(), value: value) }
	}

	return null
}

// Searches from the end and returns the last entry for which `predicate` is true as
// a new `MapEntry` holding copies of the key and value, or `null`.
fn Map[T Hashable & Clonable, U Clonable].find_last(
	predicate fn(&T, &U) Bool
) MapEntry[T, U]? {
	keys := self.keys()
	var i = keys.length()

	while i > 0 {
		i -= 1

		value := self[keys[i]]
		if predicate(keys[i], value) {
			return MapEntry(key: keys[i].clone(), value: value)
		}
	}

	return null
}

// Returns a list of borrows of the values, in insertion order: no value is copied, and
// the map cannot change until the list's last use. `.clone()` gives a `List[U]` that
// owns copies.
fn hold Map[T Hashable, U].values() List[&U] {
	var out List[&U] = []

	for slot in 0..msrt_map_slots(self) {
		value := msrt_map_value_at(self, slot)
		if value != null {
			out.append(raw_view[U](value))
		}
	}

	return out
}

// Returns a new list of `MapEntry` records in insertion order. Each record holds a copy
// of its key and value.
fn Map[T Hashable & Clonable, U Clonable].entries() List[MapEntry[T, U]] {
	var out = List[MapEntry[T, U]](reserve: self.length())
	keys := self.keys()
	var at UInt = 0

	for value in self.values() {
		out.append(MapEntry(key: keys[at].clone(), value: value.clone()))
		at += 1
	}

	return out
}

// Copies every entry of `other` into this map in place. Existing keys keep their
// position and key but take the value from `other`; new keys append in `other`
// order. `other` is unchanged.
fn var Map[T Hashable, U Clonable].merge(other &Map[T, U]) Void { ... }

// Stores `change` applied to the value for `key`, or to `initial` when the key is
// absent. The key is probed once, `initial` is always evaluated, and `change` runs once
// and must not use this map. The key is copied only when it is absent. Example:
// `counts.update(word, 0, n => n + 1)` counts occurrences.
fn var Map[T Hashable & Clonable, U].update(
	key &T,
	initial U,
	change fn(&U) U
) Void { ... }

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
