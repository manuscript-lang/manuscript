import (
	bit_and,
	bit_not,
	bit_or,
	bit_xor,
	count_ones,
	shift_left,
	trailing_zeros
) from "@std/math/math.ms"

/*
A set of small non-negative integers stored one bit each: 8 bytes per 64 candidates, with O(1) add, remove and contains.
Indexes must be 0 through 1073741823 (a 128 MiB bitmap); other indexes are rejected by `add` with `EINVAL`, so the set never grows without bound by accident.
`clone()` makes an independent copy.
Use it for visited marks, flags and dense id sets; use `Set` for sparse or non-integer members.
*/
export type BitSet {
	// Bitmap words, 64 members each, grown on demand. Internal state: use the
	// operations, not this field.
	words List[Int] = []
}

// Adds an index. A negative index, or one above 1073741823, is `EINVAL` and changes
// nothing.
fn var BitSet.add(index Int) Void! {
	if index < 0 or index > 1073741823 {
		return error(
			Error(
				f"BitSet: index must be between 0 and 1073741823, found {index}",
				kind: "EINVAL",
			)
		)
	}

	word := index / 64
	while self.words.length() <= word {
		self.words.append(0)
	}
	self.words.set(word, bit_or(self.words[word], shift_left(1, index % 64)))
}

// Internal: drops trailing zero words so equal sets have identical word lists.
fn var BitSet.trim() Void {
	while not self.words.is_empty() and self.words[self.words.length() - 1] == 0 {
		void self.words.pop()
	}
}

// Removes an index; absent and out-of-range indexes change nothing.
fn var BitSet.remove(index Int) Void {
	if index < 0 or index / 64 >= self.words.length() { return }

	word := index / 64
	self.words.set(word, bit_and(self.words[word], bit_not(shift_left(1, index % 64))))
	self.trim()
}

// Reports whether the index is a member; out-of-range indexes are not members.
fn BitSet.contains(index Int) Bool {
	if index < 0 or index / 64 >= self.words.length() { return false }
	return bit_and(self.words[index / 64], shift_left(1, index % 64)) != 0
}

// Returns the number of members.
fn BitSet.length() Int {
	return self.words.map(word => count_ones(word)).sum()
}

// Reports whether the set has no members.
fn BitSet.is_empty() Bool {
	return not self.words.any(word => word != 0)
}

// Removes every member and releases the bitmap.
fn var BitSet.clear() Void {
	self.words = []
}

// Returns the smallest member that is at least `from`, or `null` when there is no
// such member.
fn BitSet.next(from Int = 0) Int? {
	start := from.max(0)
	var word = start / 64
	if word >= self.words.length() { return null }

	var bits = bit_and(self.words[word], shift_left(-1, start % 64))

	while true {
		if bits != 0 { return word * 64 + trailing_zeros(bits) }

		word += 1
		if word >= self.words.length() { return null }

		bits = self.words[word]
	}
}

// Returns a new list of the members in ascending order.
fn BitSet.values() List[Int] {
	var out = List[Int](reserve: self.length())

	for word in 0..self.words.length() {
		var bits = self.words[word]

		while bits != 0 {
			low := trailing_zeros(bits)
			out.append(word * 64 + low)
			bits = bit_and(bits, bit_not(shift_left(1, low)))
		}
	}

	return out
}

// Returns a new set of the members of either set.
fn BitSet.union(other BitSet) BitSet {
	return self.combine(other, 0)
}

// Returns a new set of the members of both sets.
fn BitSet.intersection(other BitSet) BitSet {
	return self.combine(other, 1)
}

// Returns a new set of the members of this set that are not in `other`.
fn BitSet.difference(other BitSet) BitSet {
	return self.combine(other, 2)
}

// Returns a new set of the members of exactly one of the sets.
fn BitSet.symmetric_difference(other BitSet) BitSet {
	return self.combine(other, 3)
}

// Internal: merges words pairwise. `mode` 0 is union, 1 intersection, 2 difference
// and 3 symmetric difference.
fn BitSet.combine(other BitSet, mode Int) BitSet {
	// Words past the shorter operand are zero in an intersection; past this set's
	// end, zero in a difference.
	var count = self.words.length().max(other.words.length())
	if mode == 1 {
		count = self.words.length().min(other.words.length())
	}
	if mode == 2 { count = self.words.length() }

	var out = List[Int](reserve: count)

	for word in 0..count {
		left := if word < self.words.length() { self.words[word] } else { 0 }
		right := if word < other.words.length() { other.words[word] } else { 0 }
		var merged = bit_or(left, right)
		if mode == 1 {
			merged = bit_and(left, right)
		}
		if mode == 2 {
			merged = bit_and(left, bit_not(right))
		}
		if mode == 3 {
			merged = bit_xor(left, right)
		}
		out.append(merged)
	}

	var result = BitSet(words: out)
	result.trim()
	return result
}

// Reports whether every member of this set is in `other`.
fn BitSet.is_subset_of(other BitSet) Bool {
	for word in 0..self.words.length() {
		right := other.words.get_or(word, 0)
		if bit_and(self.words[word], bit_not(right)) != 0 { return false }
	}

	return true
}

// Reports whether every member of `other` is in this set.
fn BitSet.is_superset_of(other BitSet) Bool {
	return other.is_subset_of(self)
}

// Reports whether the sets share no member.
fn BitSet.is_disjoint_from(other BitSet) Bool {
	count := self.words.length().min(other.words.length())
	for word in 0..count {
		if bit_and(self.words[word], other.words[word]) != 0 { return false }
	}
	return true
}
