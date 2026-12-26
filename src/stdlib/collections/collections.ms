// ms: allow_effect ffi

import (
	Ptr from "@std/c.ms",

	msrt_post_fault from "@std/internal/abi/runtime.ms",
	group_by_list, list_binary_search, list_chunks, list_compact, list_copy_within,
	list_counts, list_drop, list_extremum_by_index, list_extremum_index, list_fill,
	list_join_fallback, list_repeated, list_retain, list_rotate, list_take,
	list_windows from "@std/internal/collections.ms",
	Buf, buf_empty, buf_is_plain from "@std/internal/runtime/buf.ms",
)

// An ordered mutable collection with indexing, iteration and transformations. Start
// with a literal such as `["docs", "release"]`; use `var` when you want to append,
// remove or replace items. A list has one owner; `clone()` makes a deep copy, and
// `xs[i]` and accessors such as `first` borrow elements.
// `List[T]()` creates an empty list. `List[T](reserve: n)` also preallocates room for `n` items without changing the length.
//
// <!-- manuscript-example: {"mode":"fragment","given":[]} -->
// ```manuscript
// var names = ["docs", "release"]
// names.append("build")
// print(names.length())   // 3
// print(names[0])         // docs
// for name in names {
//     print(name)
// }
// ```
export opaque type List[T] {
	// Opaque 24-byte backing buffer; use indexing and `List` methods rather than
	// accessing directly.
	buf Buf[T] = buf_empty[T]()
}

// Returns the element at `key`. Faults when `key` is out of range.
fn hold List[T].at(key UInt) &T {
	return self.buf.at(key)
}

// Returns the address of the element at `index`, for in-place mutation (`xs[i].f = v`).
fn var List[T].slot(index UInt) Ptr[T] {
	return self.buf.slot(index)
}

// A cursor over a `List[T]`, used by `for x in xs`.
opaque type ListIter[T] {
	// Non-owning view over the list's buffer.
	view Buf[T]
	// Current index.
	at UInt = 0
}

// Advances the cursor and returns a borrowed view of the next element, or `null`.
fn var ListIter[T].next() &T? {
	if self.at >= self.view.length() { return null }

	idx := self.at
	self.at += 1
	return self.view.at(idx)
}

// Returns a zero-allocation borrowed iterator over this list's elements.
fn hold List[T].iterate() ListIter[T] {
	return ListIter[T](view: self.buf.view_range(0, self.buf.length()))
}

// Reports whether both lists hold equal values in the same order.
fn List[T Equal].equals(other &List[T]) Bool {
	if self.length() != other.length() { return false }

	var at UInt = 0

	while at < self.length() {
		if self[at] != other[at] {
			return false
		}

		at += 1
	}

	return true
}

// Returns an element, or `default` when the index is out of range.
fn hold List[T].get_or(index UInt, hold default &T) &T {
	if index < self.length() { return self[index] }
	return default
}

// Returns the first element, or `null` when the list is empty.
fn hold List[T].first() &T? {
	if self.is_empty() { return null }
	return self[0]
}

// Returns the last element, or `null` when the list is empty.
fn hold List[T].last() &T? {
	if self.is_empty() { return null }
	return self[self.length() - 1]
}

// Reports whether the list has no elements.
fn List[T].is_empty() Bool {
	return self.buf.is_empty()
}

// Inserts `value` at index 0 in place, shifting existing elements one position
// later.
fn var List[T].prepend(value T) Void {
	self.insert(0, value)
}

// Inserts `value` before `index` in place. Requires 0 <= index <= length(). An index
// of length() appends; any other index faults.
fn var List[T].insert(index UInt, value T) Void {
	if index > self.buf.length() {
		list_index_fault("List.insert", self.buf.length(), index, true)
		return
	}

	self.buf.insert_at(index, value)
}

// Removes and returns the last element in place, or `null` for an empty list.
fn var List[T].pop() T? {
	return self.buf.pop()
}

// Replaces an element in place. An index outside 0 <= index < length() faults.
fn var List[T].set(index UInt, value T) Void {
	if index >= self.buf.length() {
		list_index_fault("List.set", self.buf.length(), index, false)
		return
	}

	self.buf.set_at(index, value)
}

// Stores `value` at `index` in place and returns the element that was there. Both
// move without copying. An index outside 0 <= index < length() faults.
fn var List[T].replace(index UInt, value T) T {
	if index >= self.buf.length() {
		list_index_fault("List.replace", self.buf.length(), index, false)
	}
	return self.buf.replace_at(index, value)
}

// Exchanges the elements at `i` and `j` in place without copying them; equal indexes
// change nothing. An index outside 0 <= index < length() faults.
fn var List[T].swap(i, j UInt) Void {
	n := self.buf.length()

	if i >= n {
		list_index_fault("List.swap", n, i, false)
		return
	}

	if j >= n {
		list_index_fault("List.swap", n, j, false)
		return
	}

	self.buf.swap_at(i, j)
}

/*
Removes the element at `index` in place. An index outside 0 <= index < length()
faults.
Later elements shift down. Values left in spare backing capacity are not cleared.
*/
fn var List[T].remove(index UInt) Void {
	if index >= self.buf.length() {
		list_index_fault("List.remove", self.buf.length(), index, false)
		return
	}

	self.buf.remove_at(index)
}

// Reverses this list in place.
fn var List[T].reverse() Void {
	var lo UInt = 0
	var hi = self.length()

	while lo + 1 < hi {
		hi -= 1
		self.swap(lo, hi)
		lo += 1
	}
}

// Sorts the list in place, stably, in the order `compare` defines, as `sorted` does.
// Comparable elements also have `sort()` without a comparator. Example:
// `var xs = [3, 1, 2]` then `xs.sort((a, b) => b - a)` leaves `[3, 2, 1]`.
fn var List[T].sort(compare fn(&T, &T) Int) Void { self.buf.sort(compare) }

// Returns the zero-based index of the first element for which `predicate` is true,
// or `null`.
fn List[T].find_index(predicate fn(&T) Bool) UInt? {
	for i in 0..self.length() {
		if predicate(self[i]) { return i }
	}
	return null
}

// Searches from the end and returns the last matching zero-based index, or `null`.
fn List[T].find_last_index(predicate fn(&T) Bool) UInt? {
	var i = self.length()

	while i > 0 {
		i -= 1
		if predicate(self[i]) { return i }
	}

	return null
}

// Counts the values for which `predicate` is true, calling it once per element in
// order.
fn List[T].count(predicate fn(&T) Bool) UInt {
	var total UInt = 0
	for item in self {
		if predicate(item) { total += 1 }
	}
	return total
}

// Reports whether at least one value satisfies `predicate`.
fn List[T].any(predicate fn(&T) Bool) Bool {
	for item in self {
		if predicate(item) { return true }
	}
	return false
}

// Reports whether every value satisfies `predicate`; an empty list returns true.
fn List[T].all(predicate fn(&T) Bool) Bool {
	for item in self {
		if not predicate(item) { return false }
	}
	return true
}

// Calls `operation(value)` on each element in order. The traversal covers the list's
// initial length, so an `append` during the loop does not extend it, while element
// writes can affect later calls. A callback that takes its parameter as `var` changes
// the element in place, and the receiver must then be `var`; a reading callback works
// on any list.
fn List[T].for_each(operation fn(var &T) Void) Void {
	for index in 0..self.length() {
		operation(self[index])
	}
}

// Returns a new list holding `transform` applied to each element in order; the
// receiver is unchanged.
fn List[T].map[U](transform fn(&T) U) List[U] {
	var out = List[U](reserve: self.length())
	for item in self {
		out.append(transform(item))
	}
	return out
}

// Applies `transform` to each element in order and returns the collected results,
// stopping at the first error; the receiver is unchanged.
fn List[T].try_map[U](transform fn(&T) U!) List[U]! {
	var out = List[U](reserve: self.length())
	for item in self {
		out.append(transform(item)?)
	}
	return ok(out)
}

// Applies `transform` to each element in order and keeps every non-null result in a
// single pass; the receiver is unchanged.
fn List[T].filter_map[U](transform fn(&T) U?) List[U] {
	var out = List[U]()

	for item in self {
		mapped := transform(item)
		if mapped != null { out.append(mapped) }
	}

	return out
}

// Calls `transform` on each element in order and concatenates the returned lists
// into one new list; the receiver is unchanged.
fn List[T].flat_map[U](transform fn(&T) List[U]) List[U] {
	var out = List[U]()
	for item in self {
		out.append_all(transform(item))
	}
	return out
}

// Combines the values from left to right with `step`, starting with `initial`.
fn List[T].fold[A](initial A, step fn(&A, &T) A) A {
	var acc = initial
	for item in self {
		acc = step(acc, item)
	}
	return acc
}

// Combines the values from left to right with fallible `step`, stopping at the first
// error.
fn List[T].try_fold[A](initial A, step fn(&A, &T) A!) A! {
	var acc = initial
	for item in self {
		acc = step(acc, item)?
	}
	return ok(acc)
}

// Combines the values from right to left with `step`, starting with `initial`.
fn List[T].fold_right[A](initial A, step fn(&A, &T) A) A {
	var acc = initial
	var i = self.length()

	while i > 0 {
		i -= 1
		acc = step(acc, self[i])
	}

	return acc
}

/*
Replaces `delete_count` elements starting at `start` in place with the elements of `replacement`, which is consumed.
Requires 0 <= start <= length and 0 <= delete_count <= length - start; invalid bounds fault and are not clamped.
Removed elements are dropped, and replacement elements move into the receiver. The receiver and the replacement cannot be the same list.
*/
fn var List[T].splice(start, delete_count UInt, replacement List[T]) Void {
	n := self.buf.length()

	if start > n {
		msrt_post_fault(
			6, f"List.splice: start must be between 0 and {n}, found {start}"
		)
		return
	}

	if delete_count > n - start {
		msrt_post_fault(
			6,
			f"List.splice: delete_count must be between 0 and {n - start}, found {delete_count}",
		)
		return
	}

	var removed = List[T]()
	removed.buf = self.buf.splice_range(start, delete_count, replacement.buf)
}

// Moves every element of `other` to the end of this list, in order, and consumes
// `other`. Nothing is cloned, so it works for any element type. Example: after
// `var xs = [1]`, `xs.append_all([2, 3])` leaves `xs` as `[1, 2, 3]`.
fn var List[T].append_all(other List[T]) Void {
	self.splice(self.length(), 0, other)
}

// Moves the elements in [start, end) out into a new list, in order, and closes the gap.
// Nothing is cloned, so it works for any element type. Bounds must satisfy
// 0 <= start <= end <= length(); otherwise the call faults.
fn var List[T].drain(start, end UInt) List[T] {
	n := self.buf.length()

	if start > end or end > n {
		msrt_post_fault(
			6,
			f"List.drain: start/end must satisfy 0 <= start <= end <= {n}; found start {start} and end {end}",
		)
		return List[T]()
	}

	var out = List[T]()
	out.buf = self.buf.drain_range(start, end)
	return out
}

// Removes every element in place and keeps the allocated capacity, so a scratch list
// can be refilled without reallocating.
fn var List[T].clear() Void {
	self.truncate(0)
}

// Keeps the first `length` elements and drops the rest in place; the capacity stays.
// A `length` at or above the current length changes nothing.
fn var List[T].truncate(length UInt) Void {
	self.buf.truncate(length)
}

// Returns a new list of the zero-based indexes 0 through length() - 1.
fn List[T].keys() List[UInt] {
	return range(0, self.length())
}

// Adds `value` at the end in place.
fn var List[T].append(value T) Void {
	self.buf.push(value)
}

// Returns the number of elements.
fn List[T].length() UInt {
	return self.buf.length()
}

// Adds the elements from left to right with `+` in the element type's own
// arithmetic: integer overflow faults and floats follow their width. An empty list
// sums to zero.
// Example: `[1, 2, 3].sum()` is `6`; `[1.5, 2.5].sum()` is `4.0`.
fn List[T Numeric].sum() T {
	var total T = 0
	for x in self {
		total += x
	}
	return total
}

// Returns a deep copy with independent list and nested value storage.
fn List[T Clonable].clone() List[T] {
	if buf_is_plain[T]() {
		var out = List[T]()
		out.buf = self.buf.clone_plain()
		return out
	}

	n := self.length()
	var out = List[T](reserve: n)
	var at UInt = 0

	while at < n {
		out.append(self[at].clone())
		at += 1
	}

	return out
}

// Returns the elements in [start, end) as a view of this list: it keeps the list
// unchangeable until its last use, and nothing is copied. Use `.clone()` to keep it.
// Bounds outside 0 <= start <= end <= length() return an `Error` of kind `ERANGE`.
fn hold List[T].slice(start, end UInt) &List[T]! {
	n := self.buf.length()
	if start > end or end > n {
		return error(Error(
			f"value out of range: slice({start}, {end}) of a list with {n} items: bounds must satisfy 0 <= start <= end <= length",
			kind: "ERANGE",
		))
	}

	var out = List[T]()
	out.buf = self.buf.view_range(start, end)
	return ok(out)
}

// Returns a new list with copies of the first `count` elements, or of all of them
// when `count` exceeds the length. The receiver is unchanged; a count of zero or
// below gives an empty list.
fn List[T Clonable].take(count UInt) List[T] {
	return list_take(self, count)
}

// Returns a new list with copies of the elements after the first `count`. The
// receiver is unchanged; a count of zero or below drops nothing.
fn List[T Clonable].drop(count UInt) List[T] {
	return list_drop(self, count)
}

// Copies the leading elements for which `predicate` holds, stopping at the first one
// that fails it. Example: `[1, 2, 5, 1].take_while(x => x < 3)` is `[1, 2]`.
fn List[T Clonable].take_while(predicate fn(&T) Bool) List[T] {
	return self.take(self.find_index(x => not predicate(x)) or self.length())
}

// Copies the elements from the first one that fails `predicate` to the end, so it is
// what `take_while` leaves. Example: `[1, 2, 5, 1].drop_while(x => x < 3)` is
// `[5, 1]`.
fn List[T Clonable].drop_while(predicate fn(&T) Bool) List[T] {
	return self.drop(self.find_index(x => not predicate(x)) or self.length())
}

// Splits the list into consecutive chunks of `size` elements, as copies. The last
// chunk may be shorter. An empty list, or a `size` of zero or less, gives an empty
// list.
fn List[T Clonable].chunks(size UInt) List[List[T]] {
	return list_chunks(self, size)
}

// Returns each run of `size` consecutive elements as an overlapping copy, in order.
// A list shorter than `size`, or a `size` of zero or less, gives an empty list.
// Windows are copies; `slice` and `take` do not borrow.
fn List[T Clonable].windows(size UInt) List[List[T]] {
	return list_windows(self, size)
}

// Calls `predicate` once per element in order and splits the elements into those
// that matched and the rest, each in the original order.
fn List[T Clonable].partition(predicate fn(&T) Bool) Partition[T] {
	var matching = List[T]()
	var rest = List[T]()

	for item in self {
		if predicate(item) {
			matching.append(item.clone())
		} else {
			rest.append(item.clone())
		}
	}

	return Partition[T](matching, rest)
}

// Returns an independent reversed copy, including nested values.
fn List[T Clonable].reversed() List[T] {
	var out = self.clone()
	out.reverse()
	return out
}

/*
Returns a new list ordered by `compare`; the receiver is unchanged. The sort is stable: equal elements keep their order.
A negative, zero or positive result puts the first argument before, level with or after the second. Comparable elements also have `sorted()` without a comparator.
Example: `names.sorted((a, b) => a.length() - b.length())` orders by length.
*/
fn List[T Clonable].sorted(compare fn(&T, &T) Int) List[T] {
	var out = self.clone()
	out.buf.sort(compare)
	return out
}

// Returns a new list of the values for which `predicate` is true, in their original
// order.
fn List[T Clonable].filter(predicate fn(&T) Bool) List[T] {
	var out = List[T]()
	for item in self {
		if predicate(item) { out.append(item.clone()) }
	}
	return out
}

// Returns the first element for which `predicate` is true as a view of this list, or
// `null`. Later elements are not tested after a match. Use `.clone()` to keep it.
fn hold List[T].find(predicate fn(&T) Bool) &T? {
	for item in self {
		if predicate(item) { return item }
	}
	return null
}

// Searches from the end and returns the last element for which `predicate` is true as a
// view of this list, or `null`.
fn hold List[T].find_last(predicate fn(&T) Bool) &T? {
	var i = self.length()

	while i > 0 {
		i -= 1
		if predicate(self[i]) { return self[i] }
	}

	return null
}

// Sets the elements in [start, end) to copies of `value` in place. Bounds must
// satisfy 0 <= start <= end <= length(); a negative or larger bound faults.
// An empty range changes nothing.
fn var List[T Clonable].fill(value T, start, end UInt) Void {
	list_fill(self, value, start, end)
}

// Copies the elements in [start, end) to begin at index `target`, in place. The
// list never grows: copying stops at the end of the list. Source bounds must
// satisfy 0 <= start <= end <= length() and a target must be within 0 through
// length(); otherwise the call faults.
fn var List[T Clonable].copy_within(target, start, end UInt) Void {
	list_copy_within(self, target, start, end)
}

// Returns a new list of `ListEntry` records pairing each zero-based index with its
// element, in order.
fn List[T Clonable].entries() List[ListEntry[T]] {
	var out = List[ListEntry[T]](reserve: self.length())
	for i in 0..self.length() {
		out.append(ListEntry[T](i, self[i].clone()))
	}
	return out
}

// Returns a new list holding this list's elements followed by `other`; neither
// operand is changed.
fn List[T Clonable].concat(other &List[T]) List[T] {
	var out = List[T](reserve: self.length() + other.length())
	out.extend(self)
	out.extend(other)
	return out
}

// Pairs elements by position into fresh `Pair` records, stopping at the shorter
// list; both lists are unchanged.
fn List[T Clonable].zip[U Clonable](other &List[U]) List[Pair[T, U]] {
	size := if self.length() < other.length() { self.length() } else { other.length() }
	var out = List[Pair[T, U]](reserve: size)
	for i in 0..size {
		out.append(Pair[T, U](self[i].clone(), other[i].clone()))
	}
	return out
}

// Calls `key` once per element in order and returns a map from each distinct key to
// the elements that produced it. Keys appear in first-seen order, and each group
// keeps the original element order.
fn List[T Clonable].group_by[K Hashable](key fn(&T) K) Map[K, List[T]] {
	return group_by_list(self, key)
}

// Counts how many times each distinct element occurs. Keys appear in first-seen order.
// Example: `["a", "b", "a"].counts()` maps `"a"` to 2 and `"b"` to 1.
fn List[T Hashable & Clonable].counts() Map[T, UInt] {
	return list_counts(self)
}

// Reports whether any element equals `value`, using the element type's `Equal`
// implementation. An empty list returns false.
fn List[T Equal].contains(value &T) Bool {
	return self.index_of(value) != null
}

// Returns the zero-based index of the first element equal to `value`, or `null`.
// Elements must implement `Equal`.
fn List[T Equal].index_of(value &T) UInt? {
	return self.find_index(x => x.equals(value))
}

// Returns the zero-based index of the last element equal to `value`, or `null`.
// Elements must implement `Equal`.
fn List[T Equal].last_index_of(value &T) UInt? {
	return self.find_last_index(x => x.equals(value))
}

// Returns a new list with a copy of the first of each group of equal elements, in
// order. Elements must implement `Equal` and be Clonable.
fn List[T Equal & Clonable].distinct() List[T] {
	return msrt_list_distinct(self)
}

// Returns a new set of the distinct elements, using `Hashable` equality. The first
// of equal elements is kept, in insertion order.
fn List[T Hashable & Clonable].to_set() Set[T] {
	var out = Set[T]()
	out.reserve(self.length())
	for x in self {
		out.add(x.clone())
	}
	return out
}

/*
Joins the elements' interpolation text (`"{value}"`) with `separator` between neighbors; an empty list returns an empty string.
Strings join as they are and numbers as decimal text. A record or alternative joins in its structural form.
Example: `[1, 2, 3].join(",")` is `"1,2,3"`.
*/
fn List[T].join(separator &String) String {
	fast := msrt_list_join_fast(self, separator)
	if fast != null { return fast }

	return list_join_fallback(self, separator)
}

/*
Returns a new list in ascending natural order; the receiver is unchanged. The sort is stable: equal elements keep their order.
Float orders NaN above every other value.
Example: `[3, 1, 2].sorted()` is `[1, 2, 3]`.
*/
fn List[T Comparable & Clonable].sorted() List[T] => self.sorted((a, b) => a.compare(b))

// Sorts the list in place, stably, in the same order as `sorted()`.
// Example: `var xs = [3, 1, 2]` then `xs.sort()` leaves `[1, 2, 3]`.
fn var List[T Comparable].sort() Void => self.sort((a, b) => a.compare(b))

/*
Searches in O(log n) comparisons without copying elements or changing the list.
The list must be in ascending natural order, as `sorted()` produces: comparisons must form a total order, with Float NaNs last.
Sortedness is not checked; a list in the wrong order gives an unspecified result.
Returns the index of the first element that compares equal, or the insertion position with `found: false`. An empty list returns index 0.
Example: `[1, 3, 3, 5].binary_search(3).index` is `1`; searching for 4 gives index 3 with `found: false`.
*/
fn List[T Comparable].binary_search(value &T) SearchResult {
	base := list_binary_search(self, value)
	return SearchResult(base, base < self.length() and self[base].compare(value) == 0)
}

// Returns the least element as a view of this list, or `null` for an empty list. The
// first of equal elements wins. Example: `[3, 1, 2].min()` is `1`; `List[Int]().min()`
// is
// `null`.
fn hold List[T Comparable].min() &T? {
	if self.is_empty() { return null }
	return self[list_extremum_index(self, false)]
}

// Returns the greatest element as a view of this list, or `null` for an empty list. The
// first of equal elements wins. Example: `[3, 1, 2].max()` is `3`.
fn hold List[T Comparable].max() &T? {
	if self.is_empty() { return null }
	return self[list_extremum_index(self, true)]
}

/*
Returns a view of the element whose `key` is greatest, or `null` when the list is empty.
`key` is called once per element in order, and ties keep the earlier element.
Example: `["bb", "a", "ccc"].max_by(w => w.length())` is `"ccc"`.
*/
fn hold List[T].max_by[K Comparable](key fn(&T) K) &T? {
	if self.is_empty() { return null }
	return self[list_extremum_by_index(self, key, true)]
}

/*
Returns a view of the element whose `key` is least, or `null` when the list is empty.
`key` is called once per element in order, and ties keep the earlier element.
Example: `["bb", "a", "ccc"].min_by(w => w.length())` is `"a"`.
*/
fn hold List[T].min_by[K Comparable](key fn(&T) K) &T? {
	if self.is_empty() { return null }
	return self[list_extremum_by_index(self, key, false)]
}

/*
Keeps only the elements for which `keep` is true, in place and in their original order. `keep` is called once per element, in order.
Dropped elements are closed when they are resources; kept ones are moved, not copied.
Example: `var xs = [1, 2, 3, 4]` then `xs.retain(x => x % 2 == 0)` leaves `[2, 4]`.
*/
fn var List[T].retain(keep fn(&T) Bool) Void {
	list_retain(self, keep)
}

/*
Collapses each run of consecutive elements that `same` calls equal into its first element, in place.
`same(previous, next)` receives the last kept element and the candidate, so it runs once for each element after the first.
Example: `var xs = [1, 1, 2, 1]` then `xs.compact((a, b) => a == b)` leaves `[1, 2, 1]`.
*/
fn var List[T].compact(same fn(&T, &T) Bool) Void {
	list_compact(self, same)
}

/*
Moves every element `by` places toward the front in place, wrapping the first ones around to the end.
A negative `by` rotates toward the back, and any magnitude is reduced modulo the length. An empty list is unchanged.
Example: `var xs = [1, 2, 3, 4]` then `xs.rotate(1)` leaves `[2, 3, 4, 1]`.
*/
fn var List[T].rotate(by Int) Void {
	list_rotate(self, by)
}

// Reports whether the list is already in the order `compare` defines, meaning no
// element sorts after its successor. Empty and one-element lists are sorted.
fn List[T].is_sorted(compare fn(&T, &T) Int) Bool {
	for i in 1..self.length() {
		if compare(self[i - 1], self[i]) > 0 { return false }
	}
	return true
}

/*
Collapses each run of consecutive equal elements into its first element, in place. Elements must implement `Equal`.
Sort first to remove every duplicate, or use `distinct()`, which keeps the first of all equal elements without sorting.
Example: `var xs = [1, 1, 2, 2, 1]` then `xs.compact()` leaves `[1, 2, 1]`.
*/
fn var List[T Equal].compact() Void => self.compact((a, b) => a.equals(b))

// Reports whether the list is in ascending natural order, the order `sorted()`
// produces; empty and one-element lists are. Example: `[1, 2, 2, 5].is_sorted()` is
// `true`.
fn List[T Comparable].is_sorted() Bool => self.is_sorted((a, b) => a.compare(b))

// Returns a new list ordered by the natural order of `key(element)`. The receiver is
// unchanged and the sort is stable. `key` runs on every comparison, so keep it cheap.
// Example: `people.sorted_by_key(p => p.age)`.
fn List[T Clonable].sorted_by_key[K Comparable](
	key fn(&T) K
) List[T] => self.sorted((a, b) => key(a).compare(key(b)))

// Returns a new list holding the elements `count` times over, in order. A `count` of
// zero gives an empty list. Example: `[1, 2].repeated(2)` is
// `[1, 2, 1, 2]`.
fn List[T Clonable].repeated(count UInt) List[T] => list_repeated(self, count)

// Appends a copy of every element of `other`, in order, to this list in place;
// `other` is unchanged. The argument cannot be the receiver. Example: after
// `var xs = [1]`, `xs.extend([2, 3])` leaves `xs` as `[1, 2, 3]`.
fn var List[T Clonable].extend(other &List[T]) Void {
	for x in other { self.append(x.clone()) }
}

// Two values of possibly different types, as produced by `List.zip`.
export type Pair[A, B] {
	// The value taken from the receiver list.
	first A
	// The value taken from the argument list.
	second B
}

// The two lists that `List.partition` returns: the elements the predicate accepted
// and the rest, each in original order.
export type Partition[T] {
	// Elements for which the predicate was true, in original order.
	matching List[T]
	// Elements for which the predicate was false, in original order.
	rest List[T]
}

// One list index and the value stored there.
export type ListEntry[T] {
	// Zero-based position of the element in the list that produced this entry.
	index UInt
	// The element found at `index`.
	value T
}

// The result of searching a sorted list. `index` is usable as an insertion position
// even when `found` is false. Example: `[1, 3, 3].binary_search(3)` returns
// `index: 1, found: true`; searching for 2 returns `index: 1, found: false`.
export type SearchResult {
	// The first index whose element is not less than the target, or the list's length
	// when every element is less.
	index UInt
	// True when the element at `index` compares equal to the target.
	found Bool
}

// Creates a list of `count` independent copies of `value`; the value must be
// Clonable. A `count` above `max_items` or the allocation limit returns `EOVERFLOW`.
export fn filled[T Clonable](value &T, count UInt, max_items UInt?) List[T]! {
	limit := max_items or 9223372036854775807
	if count > limit or count > MAX_LIST_ITEMS {
		return error(limit_exceeded())
	}

	return ok([value.clone()].repeated(count))
}

// The largest list a native allocation accepts.
MAX_LIST_ITEMS UInt := 268435456

// Creates the integers from `start` up to but excluding `end`, counting by one; both
// bounds share one integer type, and a literal bound takes the other's. It is written
// `start..end`; the name `range` is not importable. The list is empty when
// `end <= start`. A loop such as `for index in 0..count:` runs as a counter without
// allocating the list. Storing a list of more than about 268 million items is a
// fault.
fn range[T RangeInteger & Clonable](start, end &T) List[T] {
	// The length is only a capacity hint: a Float is exact up to 2^53 items, far beyond
	// the 2^28 a list can hold, and it cannot overflow at any width (`end - start`
	// can).
	room := (end.to_float() - start.to_float()).truncate_to_int() or 0
	var out = List[T](reserve: room.to_uint64())
	var next = start

	while next < end {
		out.append(next.clone())
		next += 1
	}

	return out
}

// Builds a map from a list of entries, copying each key and value. For duplicate keys,
// a later entry replaces the value of an earlier one.
export fn map_from_entries[K Hashable & Clonable, V Clonable](
	entries &List[MapEntry[K, V]]
) Map[K, V] { ... }

// Copies the inner lists' elements in order into one new list; elements must be
// Clonable. Example: `flatten([[1, 2], [3]])` returns `[1, 2, 3]`.
export fn flatten[T Clonable](lists &List[List[T]]) List[T] {
	total := lists.map(inner => inner.length()).sum()
	var out = List[T](reserve: total)
	for inner in lists {
		out.extend(inner)
	}
	return out
}

import (
	msrt_list_distinct, msrt_list_join_fast from "@std/internal/abi/runtime.ms",
	limit_exceeded from "@std/internal/runtime/errors.ms",
)

// The integer types a range counts over.
type RangeInteger = Int | Int8 | Int16 | Int32 | UInt8 | UInt16 | UInt32 | UInt64
// The built-in integer and float types: the element types `sum` adds.
export type Numeric = Int | Int8 | Int16 | Int32 | UInt8 | UInt16 | UInt32 | UInt64 | Float | Float32

// ---- a list of borrows ----
// `List[&T]` holds borrows of values that something else owns (`map.values()`). It reads
// like a `List[T]`. The operations below are the ones that build a new list or value:
// those that keep elements keep the same borrows, and `clone()` copies the values.
// `List[&T].sorted()` is the no-copy twin of `List[T].sorted()`, which needs `Clonable`
// and copies every value. `hold self` says the result borrows what the receiver
// borrows, so the owner (the map) cannot change while the result is in use. Example:
// `for k in counts.keys().sorted() { ... }` copies no key.

// Returns a list that owns a deep copy of each borrowed value.
fn List[&T Clonable].clone() List[T] => self.map(item => item.clone())

// Adds the borrowed values from left to right, as `List[T].sum()` does.
fn List[&T Numeric].sum() T {
	var total T = 0
	for x in self { total += x }
	return total
}

// Returns the borrows for which `predicate` is true, in their original order. No value
// is copied.
fn hold List[&T].filter(predicate fn(&T) Bool) List[&T] {
	var out List[&T] = []
	for item in self { if predicate(item) { out.append(item) } }
	return out
}

// Appends the borrows `other` holds, in order. No value is copied.
fn var List[&T].extend(other &List[&T]) Void {
	for item in other { self.append(item) }
}

// Returns the same borrows ordered by `compare`, stably. No value is copied.
fn hold List[&T].sorted(compare fn(&T, &T) Int) List[&T] {
	var out List[&T] = []
	out.extend(self)
	out.sort((a, b) => compare(a, b))
	return out
}

// Returns the same borrows in ascending natural order, stably, as `List[T].sorted()`
// does for values. No value is copied, so `T` needs `Comparable` but not `Clonable`.
fn hold List[&T Comparable].sorted() List[&T] => self.sorted((a, b) => a.compare(b))

// Reads the `N` elements from `index` as one `Simd[T, N]`; `N` comes from the type the
// result is given, as in
// `lanes Simd[Int16, 16] := scores.load(at)`. Elements `index` to `index + N - 1` must all lie in the list; otherwise it faults.
fn List[T Numeric].load[N](index UInt) Simd[T, N] { ... }

// Writes the `N` lanes of `lanes` over the elements from `index` in place. Elements
// `index` to `index + N - 1` must all lie in the list; otherwise it faults.
fn var List[T Numeric].store[N](index UInt, lanes Simd[T, N]) Void { ... }

fn list_index_fault(name String, length, index UInt, allow_end Bool) Void {
	if not allow_end and length == 0 {
		msrt_post_fault(
			6,
			f"{name}: index has no valid value for an empty collection, found {index}"
		)
		return
	}

	limit := if allow_end { length } else { length - 1 }
	msrt_post_fault(6, f"{name}: index must be between 0 and {limit}, found {index}")
}
