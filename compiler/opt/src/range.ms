// Sparse interval range analysis and checked-arithmetic elision for MIR.
//
// Proves `Int` (signed 64-bit) value intervals across constants, collection lengths,
// branch refinements, and bounded loop-carried counters, then rewrites provably
// non-overflowing `MOP_ADD_CHK`, `MOP_SUB_CHK`, and `MOP_MUL_CHK` into unchecked
// `MOP_ADD`, `MOP_SUB`, and `MOP_MUL` so LLVM can emit `nsw` arithmetic and
// optimize loops cleanly.
import (
	MIR_NONE,
	MIR_TY_INT,
	MOP_ADD,
	MOP_ADD_CHK,
	MOP_BRIF,
	MOP_CMP_GE,
	MOP_CMP_GT,
	MOP_CMP_LE,
	MOP_CMP_LT,
	MOP_ICONST,
	MOP_JMP,
	MOP_LIST_LEN,
	MOP_LOCAL_ADDR,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MOP_MAP_LEN,
	MOP_MUL,
	MOP_MUL_CHK,
	MOP_STR_LEN,
	MOP_SUB,
	MOP_SUB_CHK,
	MirFunc
) from "@mir/mir.ms"

INT64_MAX Int := 9223372036854775807
INT64_MIN Int := -9223372036854775807 - 1
LEN_MAX Int := 140737488355328
COUNTER_INIT_MAX Int := 1099511627776
COUNTER_STEP_MAX Int := 65536
COUNTER_BOUND Int := 4611686018427387904

type Interval {
	lo, hi Int
}

fn iv_top() Interval => Interval(INT64_MIN, INT64_MAX)

fn iv_is_top(iv Interval) Bool => iv.lo == INT64_MIN and iv.hi == INT64_MAX

fn iv_join(a, b Interval) Interval {
	lo := if a.lo < b.lo { a.lo } else { b.lo }
	hi := if a.hi > b.hi { a.hi } else { b.hi }
	return Interval(lo, hi)
}

fn iv_in_abs_bound(iv Interval, bound Int) Bool {
	return iv.lo >= -bound and iv.hi <= bound
}

fn safe_add(a, b Int) Int? {
	if b > 0 and a > INT64_MAX - b { return null }
	if b < 0 and a < INT64_MIN - b { return null }

	return a + b
}

fn safe_sub(a, b Int) Int? {
	if b < 0 and a > INT64_MAX + b { return null }
	if b > 0 and a < INT64_MIN + b { return null }

	return a - b
}

fn safe_mul(a, b Int) Int? {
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

fn iv_add(a, b Interval) Interval? {
	lo := safe_add(a.lo, b.lo)
	hi := safe_add(a.hi, b.hi)
	if lo == null or hi == null { return null }

	return Interval(lo, hi)
}

fn iv_sub(a, b Interval) Interval? {
	lo := safe_sub(a.lo, b.hi)
	hi := safe_sub(a.hi, b.lo)
	if lo == null or hi == null { return null }

	return Interval(lo, hi)
}

fn iv_mul(a, b Interval) Interval? {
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

type EdgeRefine {
	loc UInt32
	iv Interval
}

fn build_single_pred(f MirFunc) List[Int] {
	nb := f.blocks.length()
	var pred = (0..nb).map(_i => -1)

	for bi in 0..nb {
		t := f.blocks[bi].term
		if t == MIR_NONE { continue }

		top := f.ops[t.to_int()]

		if top == MOP_JMP {
			dst := f.a[t.to_int()].to_int()
			if dst < nb {
				pred[dst] = if pred[dst] == -1 { bi } else { -2 }
			}
		} else if top == MOP_BRIF {
			ex := f.b[t.to_int()].to_int()
			t_blk := f.extra[ex].to_int()
			e_blk := f.extra[ex + 1].to_int()
			if t_blk < nb {
				pred[t_blk] = if pred[t_blk] == -1 { bi } else { -2 }
			}
			if e_blk < nb {
				pred[e_blk] = if pred[e_blk] == -1 { bi } else { -2 }
			}
		}
	}

	return pred
}

fn refine_from_cmp(op UInt8, is_then Bool, rhs Interval) Interval? {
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

fn iv_intersect(a, b Interval) Interval {
	lo := if a.lo > b.lo { a.lo } else { b.lo }
	hi := if a.hi < b.hi { a.hi } else { b.hi }
	if lo > hi { return a.clone() }

	return Interval(lo, hi)
}

fn self_step_interval(f MirFunc, loc, val_id UInt32, vals List[Interval]) Interval? {
	if val_id == MIR_NONE { return null }

	vi := val_id.to_int()
	op := f.ops[vi]
	if op != MOP_ADD_CHK and op != MOP_SUB_CHK and op != MOP_ADD and op != MOP_SUB {
		return null
	}

	lhs := f.a[vi]
	rhs := f.b[vi]
	if lhs == MIR_NONE or rhs == MIR_NONE { return null }

	if f.ops[lhs.to_int()] == MOP_LOCAL_LOAD and f.a[lhs.to_int()] == loc {
		step := vals[rhs.to_int()]
		if not iv_in_abs_bound(step, COUNTER_STEP_MAX) { return null }
		if op == MOP_SUB_CHK or op == MOP_SUB {
			return Interval(-step.hi, -step.lo)
		}

		return step.clone()
	}

	if (
		(op == MOP_ADD_CHK or op == MOP_ADD)
		and f.ops[rhs.to_int()] == MOP_LOCAL_LOAD
		and f.a[rhs.to_int()] == loc
	) {
		step := vals[lhs.to_int()]
		if not iv_in_abs_bound(step, COUNTER_STEP_MAX) { return null }

		return step.clone()
	}

	return null
}

// What the branch ending block `p` says about a local on its edge to `bi`: the
// comparison's left side must be a load of the local that nothing in `p` stores to
// after the load, so the load still names the local at the branch.
fn edge_refinement(
	f MirFunc,
	p,
	bi,
	nlocs Int,
	addr_taken List[Bool],
	vals List[Interval],
) EdgeRefine? {
	t := f.blocks[p].term
	if t == MIR_NONE or f.ops[t.to_int()] != MOP_BRIF { return null }

	cond := f.a[t.to_int()]
	ex := f.b[t.to_int()].to_int()
	t_blk := f.extra[ex].to_int()
	e_blk := f.extra[ex + 1].to_int()
	if t_blk == e_blk or cond == MIR_NONE { return null }

	cop := f.ops[cond.to_int()]
	if cop < MOP_CMP_LT or cop > MOP_CMP_GE { return null }

	clhs := f.a[cond.to_int()]
	crhs := f.b[cond.to_int()]
	if clhs == MIR_NONE or crhs == MIR_NONE { return null }
	if f.ops[clhs.to_int()] != MOP_LOCAL_LOAD { return null }

	loc := f.a[clhs.to_int()]
	if loc.to_int() >= nlocs or addr_taken[loc.to_int()] { return null }

	// A store after the load but before the branch changes what the load names.
	var seen_load = false

	for id in f.blocks[p].insts {
		if id == clhs {
			seen_load = true
		} else if (
			seen_load
			and f.ops[id.to_int()] == MOP_LOCAL_STORE
			and f.a[id.to_int()] == loc
		) {
			return null
		}
	}

	ref := refine_from_cmp(cop, bi == t_blk, vals[crhs.to_int()])
	if ref == null { return null }

	return EdgeRefine(loc, ref)
}

export fn range_elide_func(var f MirFunc) Void {
	if f.is_extern or f.blocks.is_empty() { return }

	nvals := f.ops.length()
	nlocs := f.local_types.length()
	nb := f.blocks.length()
	var addr_taken = List[Bool]()

	for li in 0..nlocs {
		is_ptr := li < f.local_is_ptr.length() and f.local_is_ptr[li]
		is_v := li < f.param_is_var.length() and f.param_is_var[li]
		addr_taken.append(is_ptr or is_v)
	}

	for blk in f.blocks {
		for id in blk.insts {
			if f.ops[id.to_int()] == MOP_LOCAL_ADDR {
				loc := f.a[id.to_int()].to_int()
				if loc < nlocs { addr_taken[loc] = true }
			}
		}
	}

	var block_stores = List[List[Int]]()

	for blk in f.blocks {
		var locs = List[Int]()
		for id in blk.insts {
			if f.ops[id.to_int()] == MOP_LOCAL_STORE {
				locs.append(f.a[id.to_int()].to_int())
			}
		}
		block_stores.append(locs)
	}

	var vals = (0..nvals).map(_i => iv_top())
	var loc_ivs = (0..nlocs).map(_i => iv_top())
	single_pred := build_single_pred(f)

	for _round in 0..6 {
		// A block's refinements are its single predecessor's, less the locals that
		// predecessor stores, plus what the predecessor's branch tells about this
		// edge; so a fact holds in every block the branch dominates through
		// single-predecessor steps, not only in the block it leads to.
		var blk_ref = (0..nb).map(_i => List[EdgeRefine]())
		var ref_done = (0..nb).map(_i => false)
		var progressed = true

		while progressed {
			progressed = false

			for bi in 0..nb {
				if ref_done[bi] { continue }

				p := single_pred[bi]

				if p < 0 {
					ref_done[bi] = true
					progressed = true
					continue
				}

				if not ref_done[p] { continue }

				var refs = List[EdgeRefine]()
				for r in blk_ref[p] {
					if not block_stores[p].contains(r.loc.to_int()) { refs.append(
						r.clone()
					) }
				}

				edge := edge_refinement(f, p, bi, nlocs, addr_taken, vals)
				if edge != null { refs.append(edge) }
				blk_ref[bi] = refs
				ref_done[bi] = true
				progressed = true
			}
		}

		// Evaluate SSA values per block.
		for bi in 0..nb {
			var cur_loc = loc_ivs.clone()

			for ref in blk_ref[bi] {
				li := ref.loc.to_int()
				cur_loc[li] = iv_intersect(cur_loc[li], ref.iv)
			}

			for id in f.blocks[bi].insts {
				ii := id.to_int()
				op := f.ops[ii]
				ty := f.tys[ii]

				if op == MOP_ICONST and ty == MIR_TY_INT {
					c := f.ints[f.a[ii].to_int()]
					vals[ii] = Interval(c, c)
				} else if op == MOP_LIST_LEN or op == MOP_STR_LEN or op == MOP_MAP_LEN {
					vals[ii] = Interval(0, LEN_MAX)
				} else if op == MOP_LOCAL_LOAD and ty == MIR_TY_INT {
					li := f.a[ii].to_int()

					if li < nlocs and not addr_taken[li] {
						vals[ii] = cur_loc[li].clone()
					} else {
						vals[ii] = iv_top()
					}
				} else if op == MOP_LOCAL_STORE {
					li := f.a[ii].to_int()
					vid := f.b[ii]
					if li < nlocs and not addr_taken[li] and vid != MIR_NONE {
						cur_loc[li] = vals[vid.to_int()].clone()
					}
				} else if (op == MOP_ADD_CHK or op == MOP_ADD) and ty == MIR_TY_INT {
					res := iv_add(vals[f.a[ii].to_int()], vals[f.b[ii].to_int()])
					vals[ii] = res or iv_top()
				} else if (op == MOP_SUB_CHK or op == MOP_SUB) and ty == MIR_TY_INT {
					res := iv_sub(vals[f.a[ii].to_int()], vals[f.b[ii].to_int()])
					vals[ii] = res or iv_top()
				} else if (op == MOP_MUL_CHK or op == MOP_MUL) and ty == MIR_TY_INT {
					res := iv_mul(vals[f.a[ii].to_int()], vals[f.b[ii].to_int()])
					vals[ii] = res or iv_top()
				}
			}
		}

		// Recompute per-local intervals from all stores (with bounded-counter rule).
		var has_store = List[Bool]()
		var next_loc = List[Interval]()
		var init_ok = List[Bool]()
		var has_init = List[Bool]()
		var init_ivs = List[Interval]()
		var has_step = List[Bool]()
		var step_ge0 = List[Bool]()
		var step_le0 = List[Bool]()

		for li in 0..nlocs {
			is_param := li < f.param_count.to_int()
			has_store.append(is_param)
			next_loc.append(iv_top())
			init_ok.append(not is_param)
			has_init.append(false)
			init_ivs.append(iv_top())
			has_step.append(false)
			step_ge0.append(true)
			step_le0.append(true)
		}

		for blk in f.blocks {
			for id in blk.insts {
				ii := id.to_int()
				if f.ops[ii] != MOP_LOCAL_STORE { continue }

				li := f.a[ii].to_int()
				if li >= nlocs or f.local_types[li] != MIR_TY_INT or addr_taken[li] {
					continue
				}

				vid := f.b[ii]
				if vid == MIR_NONE { continue }

				viv := vals[vid.to_int()]

				if not has_store[li] {
					has_store[li] = true
					next_loc[li] = viv.clone()
				} else {
					next_loc[li] = iv_join(next_loc[li], viv)
				}

				step := self_step_interval(f, f.a[ii], vid, vals)

				if step != null {
					has_step[li] = true
					if step.lo < 0 { step_ge0[li] = false }
					if step.hi > 0 { step_le0[li] = false }
				} else {
					if not has_init[li] {
						has_init[li] = true
						init_ivs[li] = viv.clone()
					} else {
						init_ivs[li] = iv_join(init_ivs[li], viv)
					}

					if not iv_in_abs_bound(viv, COUNTER_INIT_MAX) {
						init_ok[li] = false
					}
				}
			}
		}

		for li in 0..nlocs {
			if addr_taken[li] or f.local_types[li] != MIR_TY_INT {
				loc_ivs[li] = iv_top()
				continue
			}

			if has_init[li] and init_ok[li] and has_step[li] {
				lo := if step_ge0[li] { init_ivs[li].lo } else { -COUNTER_BOUND }
				hi := if step_le0[li] { init_ivs[li].hi } else { COUNTER_BOUND }
				loc_ivs[li] = iv_intersect(next_loc[li], Interval(lo, hi))
			} else if has_store[li] {
				loc_ivs[li] = next_loc[li].clone()
			} else {
				loc_ivs[li] = iv_top()
			}
		}
	}

	// Rewrite checked ops whose exact interval fits in signed 64-bit Int.
	for blk in f.blocks {
		for id in blk.insts {
			ii := id.to_int()
			if f.tys[ii] != MIR_TY_INT { continue }

			op := f.ops[ii]

			if op == MOP_ADD_CHK {
				if iv_add(vals[f.a[ii].to_int()], vals[f.b[ii].to_int()]) != null {
					f.ops[ii] = MOP_ADD
				}
			} else if op == MOP_SUB_CHK {
				if iv_sub(vals[f.a[ii].to_int()], vals[f.b[ii].to_int()]) != null {
					f.ops[ii] = MOP_SUB
				}
			} else if op == MOP_MUL_CHK {
				if iv_mul(vals[f.a[ii].to_int()], vals[f.b[ii].to_int()]) != null {
					f.ops[ii] = MOP_MUL
				}
			}
		}
	}
}
