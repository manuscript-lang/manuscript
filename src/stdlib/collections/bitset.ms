import (
	count_ones, trailing_zeros from "@std/math/bits.ms",

	signed from "@std/internal/runtime/errors.ms",
)

// Words handled per vector step.
WIDE UInt := 4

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

// Adds an index. An index above 1073741823 is `EINVAL` and changes
// nothing.
fn var BitSet.add(index UInt) Void! {
	if index > 1073741823 {
		return error(Error(
			f"BitSet: index must be between 0 and 1073741823, found {index}",
			kind: "EINVAL"
		))
	}

	word := index / 64
	while self.words.length() <= word {
		self.words.append(0)
	}
	self.words.set(word, self.words[word] | (1 << signed(index % 64)))
}

// Removes an index; absent and out-of-range indexes change nothing.
fn var BitSet.remove(index UInt) Void {
	if index / 64 >= self.words.length() { return }

	word := index / 64
	self.words.set(word, self.words[word] & (~(1 << signed(index % 64))))
	trim(self)
}

// Reports whether the index is a member; out-of-range indexes are not members.
fn BitSet.contains(index UInt) Bool {
	if index / 64 >= self.words.length() { return false }
	return (self.words[index / 64] & (1 << signed(index % 64))) != 0
}

// Returns the number of members.
fn BitSet.length() UInt {
	return self.words.map(word => count_ones(word).to_uint64() or 0).sum()
}

// Reports whether the set has no members.
fn BitSet.is_empty() Bool {
	var word UInt = 0

	while word + WIDE <= self.words.length() {
		lanes Simd[Int, 4] := self.words.load(word)
		if lanes.any() { return false }

		word += WIDE
	}

	while word < self.words.length() {
		if self.words[word] != 0 { return false }

		word += 1
	}

	return true
}

// Removes every member and releases the bitmap.
fn var BitSet.clear() Void {
	self.words = []
}

// Returns the smallest member that is at least `from`, or `null` when there is no
// such member.
fn BitSet.next(from UInt = 0) UInt? {
	start := from
	var word = start / 64
	if word >= self.words.length() { return null }

	var bits = self.words[word] & ((-1) << signed(start % 64))

	while true {
		if bits != 0 { return word * 64 + (trailing_zeros(bits).to_uint64() or 0) }

		word += 1
		if word >= self.words.length() { return null }

		bits = self.words[word]
	}
}

// Returns a new list of the members in ascending order.
fn BitSet.values() List[UInt] {
	var out = List[UInt](reserve: self.length())

	for word in 0..self.words.length() {
		var bits = self.words[word]

		while bits != 0 {
			low := trailing_zeros(bits)
			out.append(word * 64 + (low.to_uint64() or 0))
			bits = bits & (~(1 << low))
		}
	}

	return out
}

// Returns a new set of the members of either set.
fn BitSet.union(other &BitSet) BitSet {
	return combine(self, other, Merge.Union)
}

// Returns a new set of the members of both sets.
fn BitSet.intersection(other &BitSet) BitSet {
	return combine(self, other, Merge.Intersection)
}

// Returns a new set of the members of this set that are not in `other`.
fn BitSet.difference(other &BitSet) BitSet {
	return combine(self, other, Merge.Difference)
}

// Returns a new set of the members of exactly one of the sets.
fn BitSet.symmetric_difference(other &BitSet) BitSet {
	return combine(self, other, Merge.SymmetricDifference)
}

// Reports whether every member of this set is in `other`.
fn BitSet.is_subset_of(other &BitSet) Bool {
	shared := self.words.length().min(other.words.length())
	var word UInt = 0

	while word + WIDE <= shared {
		left Simd[Int, 4] := self.words.load(word)
		right Simd[Int, 4] := other.words.load(word)
		if (left & ~right).any() { return false }

		word += WIDE
	}

	while word < self.words.length() {
		right := other.words.get_or(word, 0)
		if (self.words[word] & (~right)) != 0 { return false }

		word += 1
	}

	return true
}

// Reports whether the sets share no member.
fn BitSet.is_disjoint_from(other &BitSet) Bool {
	count := self.words.length().min(other.words.length())
	var word UInt = 0

	while word + WIDE <= count {
		left Simd[Int, 4] := self.words.load(word)
		right Simd[Int, 4] := other.words.load(word)
		if (left & right).any() { return false }

		word += WIDE
	}

	while word < count {
		if (self.words[word] & other.words[word]) != 0 { return false }

		word += 1
	}

	return true
}

// Drops trailing zero words so equal sets have identical word lists.
fn trim(var set &BitSet) Void {
	while not set.words.is_empty() and set.words[set.words.length() - 1] == 0 {
		void set.words.pop()
	}
}

enum Merge {
	Union
	Intersection
	Difference
	SymmetricDifference
}

// Words past the shorter operand are zero in an intersection; past the first set's
// end, zero in a difference.
fn merged_length(first, second &BitSet, mode Merge) UInt {
	return match mode {
		Intersection => first.words.length().min(second.words.length())
		Difference => first.words.length()
		_ => first.words.length().max(second.words.length())
	}
}

fn merge_word(mode Merge, left, right Int) Int {
	return match mode {
		Union => left | right
		Intersection => left & right
		Difference => left & (~right)
		SymmetricDifference => left ^ right
	}
}

// Merges words pairwise.
fn combine(first, second &BitSet, mode Merge) BitSet {
	count := merged_length(first, second, mode)
	var out = List[Int](reserve: count)

	for word in 0..count {
		left := if word < first.words.length() { first.words[word] } else { 0 }
		right := if word < second.words.length() { second.words[word] } else { 0 }
		out.append(merge_word(mode, left, right))
	}

	var result = BitSet(words: out)
	trim(result)
	return result
}
