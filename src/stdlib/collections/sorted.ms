import panic from "@std/core.ms"

// One key-value pair of a SortedMap.
export type SortedEntry[K Comparable, V] {
	// The entry's key, which orders it within the map.
	key K
	// The value stored for `key`.
	value V
}

// One key-value pair of a SortedMap, viewed in place: it borrows the map and copies
// nothing.
export type SortedRef[K Comparable, V] {
	// The entry's key.
	key &K
	// The value stored for `key`.
	value &V
}

// One key or value of a sorted collection, viewed in place: it borrows the collection
// and copies nothing.
export type SortedItem[T] {
	// The key, value or member this item views; it belongs to the collection that
	// returned it and is not copied.
	value &T
}

/*
A map kept in ascending key order, so lookups by position (`first`, `last`, `floor`, `ceiling`, `range`) are as cheap as lookups by key.
Keys use their `Comparable` order; keys that compare equal are the same key. Replacing a key's value keeps the original key.

It is a list of sorted chunks of at most 128 entries. `get`, `contains`, `floor` and `ceiling` take O(log n).
`add` and `remove` locate the key and shift entries within its chunk; splitting or removing a chunk also updates the chunk lists.
Use `clone()` for an independent deep copy. Use `Map` when you do not need sorted order and want average O(1) key lookup.
*/
export type SortedMap[K Comparable, V] {
	// Sorted chunks of keys; no chunk is empty. Internal state: use the operations, not
	// this field.
	key_chunks List[List[K]] = []
	// Values parallel to `key_chunks`. Internal state.
	value_chunks List[List[V]] = []
	// Number of entries. Internal state; read it with `length()`.
	size UInt = 0
}

// Returns the number of entries.
fn SortedMap[K, V].length() UInt {
	return self.size
}

// Reports whether the map has no entries.
fn SortedMap[K, V].is_empty() Bool {
	return self.size == 0
}

// Reports whether an equal key is present.
fn SortedMap[K, V].contains(key &K) Bool {
	if self.size == 0 { return false }

	c := chunk_for(self, key)
	at := lower_bound(self, c, key)
	return (
		at < self.key_chunks[c].length() and order(self.key_chunks[c][at], key) == 0
	)
}

// Returns the value stored for an equal key as a view of this map, or `null` when
// absent.
fn hold SortedMap[K, V].get(key &K) &V? {
	if self.size == 0 { return null }

	c := chunk_for(self, key)
	at := lower_bound(self, c, key)
	if (at < self.key_chunks[c].length() and order(self.key_chunks[c][at], key) == 0) {
		return self.value_chunks[c][at]
	}

	return null
}

// Returns the value stored for an equal key, or `fallback` when absent, as a view of
// whichever it is.
fn hold SortedMap[K, V].get_or(key &K, hold fallback &V) &V {
	return self.get(key) or fallback
}

// Inserts a key or replaces the value of an equal key, which keeps its original
// key.
fn var SortedMap[K, V].add(key K, value V) Void {
	if self.size == 0 {
		self.key_chunks = [[key]]
		self.value_chunks = [[value]]
		self.size = 1
		return
	}

	c := chunk_for(self, key)
	at := lower_bound(self, c, key)

	if (at < self.key_chunks[c].length() and order(self.key_chunks[c][at], key) == 0) {
		self.value_chunks[c].set(at, value)
		return
	}

	self.key_chunks[c].insert(at, key)
	self.value_chunks[c].insert(at, value)
	self.size += 1
	if self.key_chunks[c].length() > 128 {
		split(self, c)
	}
}

// Removes an equal key; an absent key changes nothing.
fn var SortedMap[K, V].remove(key &K) Void {
	if self.size == 0 { return }

	c := chunk_for(self, key)
	at := lower_bound(self, c, key)
	if (at >= self.key_chunks[c].length() or order(self.key_chunks[c][at], key) != 0) {
		return
	}

	remove_at(self, c, at)
}

// Removes every entry and releases the storage; the map is empty afterwards.
fn var SortedMap[K, V].clear() Void {
	self.key_chunks = []
	self.value_chunks = []
	self.size = 0
}

// Returns the smallest key, or `null` when empty. Look its value up with `get`.
fn hold SortedMap[K, V].first() &K? {
	if self.size == 0 { return null }
	return self.key_chunks[0][0]
}

// Returns the largest key, or `null` when empty. Look its value up with `get`.
fn hold SortedMap[K, V].last() &K? {
	if self.size == 0 { return null }

	c := self.key_chunks.length() - 1
	return self.key_chunks[c][self.key_chunks[c].length() - 1]
}

// Removes the entry with the smallest key and moves it out, or returns `null` when
// empty.
fn var SortedMap[K, V].pop_first() SortedEntry[K, V]? {
	if self.size == 0 { return null }
	return take_at(self, 0, 0)
}

// Removes the entry with the largest key and moves it out, or returns `null` when
// empty.
fn var SortedMap[K, V].pop_last() SortedEntry[K, V]? {
	if self.size == 0 { return null }

	c := self.key_chunks.length() - 1
	return take_at(self, c, self.key_chunks[c].length() - 1)
}

// Returns the entry with the smallest key that is at least `key` as a view of this map,
// or `null`.
fn hold SortedMap[K, V].ceiling(key &K) SortedRef[K, V]? {
	spot := ceiling_spot(self, key)
	if spot == null { return null }

	return SortedRef(
		self.key_chunks[spot.chunk][spot.at], self.value_chunks[spot.chunk][spot.at]
	)
}

// Returns the entry with the largest key that is at most `key` as a view of this map,
// or `null`.
fn hold SortedMap[K, V].floor(key &K) SortedRef[K, V]? {
	spot := floor_spot(self, key)
	if spot == null { return null }

	return SortedRef(
		self.key_chunks[spot.chunk][spot.at], self.value_chunks[spot.chunk][spot.at]
	)
}

// Returns the entries with `low` <= key < `high`, in ascending order, as views of this
// map: the list is new, the keys and values are not copied.
fn hold SortedMap[K, V].range(low, high &K) List[SortedRef[K, V]] {
	var out List[SortedRef[K, V]] = []
	if self.size == 0 { return out }

	var c = chunk_for(self, low)
	var at = lower_bound(self, c, low)

	while c < self.key_chunks.length() {
		while at < self.key_chunks[c].length() {
			if order(self.key_chunks[c][at], high) >= 0 { return out }

			out.append(SortedRef(self.key_chunks[c][at], self.value_chunks[c][at]))
			at += 1
		}

		c += 1
		at = 0
	}

	return out
}

// Returns the keys in ascending order as views of this map: the list is new, the keys
// are not copied. Read each key as `item.value`.
fn hold SortedMap[K, V].keys() List[SortedItem[K]] {
	var out = List[SortedItem[K]](reserve: self.size)

	for c in 0..self.key_chunks.length() {
		var at UInt = 0

		while at < self.key_chunks[c].length() {
			out.append(SortedItem(self.key_chunks[c][at]))
			at += 1
		}
	}

	return out
}

// Returns the values in ascending key order as views of this map: the list is new, the
// values are not copied. Read each value as `item.value`.
fn hold SortedMap[K, V].values() List[SortedItem[V]] {
	var out = List[SortedItem[V]](reserve: self.size)

	for c in 0..self.value_chunks.length() {
		var at UInt = 0

		while at < self.value_chunks[c].length() {
			out.append(SortedItem(self.value_chunks[c][at]))
			at += 1
		}
	}

	return out
}

// Returns the entries in ascending key order as views of this map: the list is new, the
// keys and values are not copied.
fn hold SortedMap[K, V].entries() List[SortedRef[K, V]] {
	var out = List[SortedRef[K, V]](reserve: self.size)

	for c in 0..self.key_chunks.length() {
		var at UInt = 0

		while at < self.key_chunks[c].length() {
			out.append(SortedRef(self.key_chunks[c][at], self.value_chunks[c][at]))
			at += 1
		}
	}

	return out
}

// Calls `operation(key, value)` for each entry in ascending key order. `operation`
// reads the entries in place, so it cannot change the map it is called on.
fn SortedMap[K Comparable, V].for_each(operation fn(&K, &V) Void) Void {
	for c in 0..self.key_chunks.length() {
		for at in 0..self.key_chunks[c].length() {
			operation(self.key_chunks[c][at], self.value_chunks[c][at])
		}
	}
}

// Internal: where one entry sits: its chunk, and its index in that chunk.
type Spot {
	chunk, at UInt
}

// Internal: the spot of the smallest key that is at least `key`, or `null`.
fn ceiling_spot[K Comparable, V](map &SortedMap[K, V], key &K) Spot? {
	if map.size == 0 { return null }

	c := chunk_for(map, key)
	at := lower_bound(map, c, key)
	if at >= map.key_chunks[c].length() { return null }

	return Spot(c, at)
}

// Internal: the spot of the largest key that is at most `key`, or `null`.
fn floor_spot[K Comparable, V](map &SortedMap[K, V], key &K) Spot? {
	if map.size == 0 { return null }

	var c = chunk_for(map, key)
	var at = lower_bound(map, c, key)
	if (at < map.key_chunks[c].length() and order(map.key_chunks[c][at], key) == 0) {
		return Spot(c, at)
	}

	if at == 0 {
		if c == 0 { return null }

		c -= 1
		at = map.key_chunks[c].length()
	}

	return Spot(c, at - 1)
}

// Returns the index of the first chunk whose last key is not below `key`, or the last
// chunk when every key is below it.
fn chunk_for[K Comparable, V](map &SortedMap[K, V], key &K) UInt {
	var low UInt = 0
	var high = map.key_chunks.length() - 1

	while low < high {
		middle := (low + high) / 2
		chunk := map.key_chunks[middle]

		if order(chunk[chunk.length() - 1], key) < 0 {
			low = middle + 1
		} else {
			high = middle
		}
	}

	return low
}

// Returns the index of the first key in chunk `c` that is not below `key`, or the chunk
// length when there is none.
fn lower_bound[K Comparable, V](map &SortedMap[K, V], c UInt, key &K) UInt {
	chunk := map.key_chunks[c]
	var low UInt = 0
	var high = chunk.length()

	while low < high {
		middle := (low + high) / 2

		if order(chunk[middle], key) < 0 {
			low = middle + 1
		} else {
			high = middle
		}
	}

	return low
}

// Splits chunk `c` into two halves.
fn split[K Comparable, V](var map &SortedMap[K, V], c UInt) Void {
	length := map.key_chunks[c].length()
	half := length / 2
	tail_keys := split_off(map.key_chunks[c], half)
	tail_values := split_off(map.value_chunks[c], half)
	map.key_chunks.insert(c + 1, tail_keys)
	map.value_chunks.insert(c + 1, tail_values)
}

// Removes the entry at position `at` of chunk `c`, dropping the chunk when it empties.
fn remove_at[K Comparable, V](var map &SortedMap[K, V], c, at UInt) Void {
	map.key_chunks[c].remove(at)
	map.value_chunks[c].remove(at)
	mend(map, c)
}

// Moves the entry at position `at` of chunk `c` out without copying it.
fn take_at[K Comparable, V](var map &SortedMap[K, V], c, at UInt) SortedEntry[K, V] {
	entry := SortedEntry(
		take_item(map.key_chunks[c], at), take_item(map.value_chunks[c], at)
	)
	mend(map, c)
	return entry
}

// Moves the elements from `at` to the end out of `items` into a new list, in order,
// without copying them.
fn split_off[T](var items &List[T], at UInt) List[T] {
	var tail = List[T](reserve: items.length() - at)
	while items.length() > at {
		tail.append(items.pop() or panic("called get() on null"))
	}
	tail.reverse()
	return tail
}

// Moves the element at `at` out of `items`, shifting the later ones down by swaps.
fn take_item[T](var items &List[T], at UInt) T {
	var i = at

	while i < items.length() - 1 {
		items.swap(i, i + 1)
		i += 1
	}

	return items.pop() or panic("called get() on null")
}

// Restores the chunk bookkeeping after an entry left chunk `c`.
fn mend[K Comparable, V](var map &SortedMap[K, V], c UInt) Void {
	map.size -= 1

	if map.key_chunks[c].is_empty() {
		map.key_chunks.remove(c)
		map.value_chunks.remove(c)
	}
}

// A set kept in ascending order, with the same `Comparable` ordering and costs as
// `SortedMap`. Members that compare equal are the same member. Use `clone()` for an
// independent deep copy.
export type SortedSet[T Comparable] {
	// Members as the keys of a map. Internal state: use the operations, not this field.
	members SortedMap[T, Bool] = SortedMap[T, Bool]()
}

// Returns the number of members.
fn SortedSet[T].length() UInt {
	return self.members.length()
}

// Reports whether the set has no members.
fn SortedSet[T].is_empty() Bool {
	return self.members.is_empty()
}

// Reports whether an equal member is present.
fn SortedSet[T].contains(value &T) Bool {
	return self.members.contains(value)
}

// Adds a member; an equal member already present is kept.
fn var SortedSet[T].add(value T) Void {
	if not self.members.contains(value) {
		self.members.add(value, true)
	}
}

// Removes an equal member; an absent value changes nothing.
fn var SortedSet[T].remove(value &T) Void {
	self.members.remove(value)
}

// Removes every member and releases the storage; the set is empty afterwards.
fn var SortedSet[T].clear() Void {
	self.members.clear()
}

// Returns the smallest member, or `null` when empty.
fn hold SortedSet[T].first() &T? {
	return self.members.first()
}

// Returns the largest member, or `null` when empty.
fn hold SortedSet[T].last() &T? {
	return self.members.last()
}

// Removes and returns the smallest member, or `null` when empty.
fn var SortedSet[T].pop_first() T? {
	entry := self.members.pop_first()
	if entry != null { return entry.key }

	return null
}

// Removes and returns the largest member, or `null` when empty.
fn var SortedSet[T].pop_last() T? {
	entry := self.members.pop_last()
	if entry != null { return entry.key }

	return null
}

// Returns the smallest member that is at least `value` as a view of this set, or
// `null`.
fn hold SortedSet[T].ceiling(value &T) &T? {
	spot := ceiling_spot(self.members, value)
	if spot == null { return null }

	return self.members.key_chunks[spot.chunk][spot.at]
}

// Returns the largest member that is at most `value` as a view of this set, or `null`.
fn hold SortedSet[T].floor(value &T) &T? {
	spot := floor_spot(self.members, value)
	if spot == null { return null }

	return self.members.key_chunks[spot.chunk][spot.at]
}

// Returns the members with `low` <= member < `high`, in ascending order, as views of
// this set. Read each member as `item.value`.
fn hold SortedSet[T].range(low, high &T) List[SortedItem[T]] {
	var out List[SortedItem[T]] = []
	var found = self.members.range(low, high)
	for entry in found {
		out.append(SortedItem(entry.key))
	}
	return out
}

// Returns the members in ascending order as views of this set. Read each member as
// `item.value`.
fn hold SortedSet[T].values() List[SortedItem[T]] {
	return self.members.keys()
}

// Internal: orders two keys: negative when `left` sorts first, zero when equal,
// positive when
// `right` sorts first.
fn order[T Comparable](left, right &T) Int {
	return left.compare(right)
}
