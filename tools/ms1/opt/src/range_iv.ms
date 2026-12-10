// The interval arithmetic of the range analysis: `Int` intervals over 64-bit signed
// values, overflow-aware operations on them, and what a comparison says about its
// operands. `bot` (low above high) is the empty interval.
import MOP_CMP_GE, MOP_CMP_GT, MOP_CMP_LE, MOP_CMP_LT from "@mir/mir.ms"

export INT64_MAX Int := 9223372036854775807
export INT64_MIN Int := -9223372036854775807 - 1

export type Interval {
	lo, hi Int
}

export fn iv_top() Interval => Interval(INT64_MIN, INT64_MAX)

export fn iv_is_top(iv &Interval) Bool => iv.lo == INT64_MIN and iv.hi == INT64_MAX

export fn iv_join(a, b &Interval) Interval {
	lo := if a.lo < b.lo { a.lo } else { b.lo }
	hi := if a.hi > b.hi { a.hi } else { b.hi }
	return Interval(lo, hi)
}

export fn safe_add(a, b Int) Int? {
	if b > 0 and a > INT64_MAX - b { return null }
	if b < 0 and a < INT64_MIN - b { return null }

	return a + b
}

export fn safe_sub(a, b Int) Int? {
	if b < 0 and a > INT64_MAX + b { return null }
	if b > 0 and a < INT64_MIN + b { return null }

	return a - b
}

export fn safe_mul(a, b Int) Int? {
	if a == 0 or b == 0 { return 0 }
	if a == INT64_MIN and b == -1 { return null }
	if b == INT64_MIN and a == -1 { return null }

	if a > 0 and b > 0 {
		if a > INT64_MAX / b { return null }
		return a * b
	}

	if a < 0 and b < 0 {
		if a < INT64_MAX / b { return null }
		return a * b
	}

	if a > 0 and b < 0 {
		if b < INT64_MIN / a { return null }
		return a * b
	}

	if a < INT64_MIN / b { return null }

	return a * b
}

export fn iv_add(a, b &Interval) Interval? {
	lo := safe_add(a.lo, b.lo)
	hi := safe_add(a.hi, b.hi)
	if lo == null or hi == null { return null }

	return Interval(lo, hi)
}

export fn iv_sub(a, b &Interval) Interval? {
	lo := safe_sub(a.lo, b.hi)
	hi := safe_sub(a.hi, b.lo)
	if lo == null or hi == null { return null }

	return Interval(lo, hi)
}

export fn iv_mul(a, b &Interval) Interval? {
	p0 := safe_mul(a.lo, b.lo)
	p1 := safe_mul(a.lo, b.hi)
	p2 := safe_mul(a.hi, b.lo)
	p3 := safe_mul(a.hi, b.hi)
	if p0 == null or p1 == null or p2 == null or p3 == null { return null }

	var lo = p0
	var hi = p0

	for p in [p1, p2, p3] {
		if p < lo { lo = p }
		if p > hi { hi = p }
	}

	return Interval(lo, hi)
}

export fn iv_bot() Interval => Interval(INT64_MAX, INT64_MIN)

export fn iv_is_bot(iv &Interval) Bool => iv.lo > iv.hi

// The values in both; empty (`iv_is_bot`) when there are none.
export fn iv_meet(a, b &Interval) Interval {
	lo := if a.lo > b.lo { a.lo } else { b.lo }
	hi := if a.hi < b.hi { a.hi } else { b.hi }
	return Interval(lo, hi)
}

// The comparison with its operands swapped: `a < b` is `b > a`.
export fn swap_cmp(op UInt8) UInt8 {
	if op == MOP_CMP_LT { return MOP_CMP_GT }
	if op == MOP_CMP_GT { return MOP_CMP_LT }
	if op == MOP_CMP_LE { return MOP_CMP_GE }
	if op == MOP_CMP_GE { return MOP_CMP_LE }

	return op
}

// The values `x` can take on one edge of `x <op> rhs`.
export fn refine_from_cmp(op UInt8, is_then Bool, rhs &Interval) Interval? {
	if op == MOP_CMP_LT {
		if is_then {
			hi := safe_sub(rhs.hi, 1)
			if hi != null { return Interval(INT64_MIN, hi) }
		} else {
			return Interval(rhs.lo, INT64_MAX)
		}
	} else if op == MOP_CMP_LE {
		if is_then {
			return Interval(INT64_MIN, rhs.hi)
		} else {
			lo := safe_add(rhs.lo, 1)
			if lo != null { return Interval(lo, INT64_MAX) }
		}
	} else if op == MOP_CMP_GT {
		if is_then {
			lo := safe_add(rhs.lo, 1)
			if lo != null { return Interval(lo, INT64_MAX) }
		} else {
			return Interval(INT64_MIN, rhs.hi)
		}
	} else if op == MOP_CMP_GE {
		if is_then {
			return Interval(rhs.lo, INT64_MAX)
		} else {
			hi := safe_sub(rhs.hi, 1)
			if hi != null { return Interval(INT64_MIN, hi) }
		}
	}

	return null
}

// A relation the analysis tracks beside the intervals, as a flag in the state: `[1,1]`
// holds, anything else does not. `is_len`: the `Int` local `var_loc` equals the length
// of list local `list_loc`; otherwise it is below that length. A store to `var_loc` or
// to
// `list_loc` clears it. Design: design/proposals/range-list-length.md.
export type Fact {
	is_len Bool
	var_loc, list_loc Int
}

export type ListFacts {
	facts List[Fact]
	gen_at List[Int]  // instruction id to the equality a store sets, or -1
	edge_of List[Int]  // block to the fact its branch sets on the then edge, or -1
	need_of List[Int]  // block to the equality that must hold at its end for that, or -1
	list_ok List[Bool]  // local id to whether only a store or drop changes it
}

// The tracked locals of a function: `Int` locals nothing can write but a store.
export type Frame {
	tix List[Int]  // local id to tracked index, or -1
	locs List[Int]  // tracked index to local id
	blk_of List[Int]  // instruction id to its block, or -1
	stores_of List[List[Int]]  // tracked index to the ids of the stores to it
	nreal Int  // the state holds one entry per tracked local, then one per fact
	lf ListFacts
}

// A bound the loop analysis proves for a tracked local at a loop head.
export type Cap {
	t Int
	iv Interval
}

// The fixpoint: each block's state on entry and at its end (one interval per tracked
// local, empty list while unreached), and each instruction's interval.
export type Solved {
	entry, out List[List[Interval]]
	fwd, back List[List[Interval]]  // what reaches a block along forward edges, and along retreating ones (widened)
	reached List[Bool]
	vals List[Interval]
}
