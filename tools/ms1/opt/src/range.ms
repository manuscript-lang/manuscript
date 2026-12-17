// Interval range analysis and checked-arithmetic elision for MIR.
//
// A forward dataflow over `Int` locals: each block has the interval of every tracked
// local on entry, a branch on a comparison narrows the locals it names on each edge,
// and a loop head widens the bounds that keep moving so the analysis ends. A counted
// loop then bounds what its body can add (range_trip.ms) and the analysis runs again
// with those bounds. A checked `+`, `-` or `*` whose operand intervals cannot overflow
// becomes the unchecked form, so LLVM can emit `nsw` arithmetic and optimize loops
// cleanly. Design: design/proposals/range-fixpoint.md.
import (
	Cfg, build_cfg, retreats from "./range_graph.ms",
	Cap, Frame, INT64_MAX, INT64_MIN, Interval, Solved, iv_add, iv_is_bot, iv_join,
	iv_meet, iv_mul, iv_sub, iv_top, refine_from_cmp, swap_cmp from "./range_iv.ms",
	apply_writes, in_range, scan_list_facts, set_edge_fact from "./range_list.ms",
	loop_caps from "./range_trip.ms",
	Unwind, prune_unwind_tests_with from "./unwind.ms",
	MIR_NONE, MIR_TY_INT, MOP_ADD, MOP_ADD_CHK, MOP_BRIF, MOP_CMP_GE, MOP_CMP_GT,
	MOP_CMP_LE, MOP_CMP_LT, MOP_DROP, MOP_ICONST, MOP_LIST_GET, MOP_LIST_LEN,
	MOP_LOCAL_ADDR, MOP_LOCAL_LOAD, MOP_LOCAL_STORE, MOP_MAP_LEN, MOP_MOD_CHK, MOP_MUL,
	MOP_MUL_CHK, MOP_STR_LEN, MOP_SUB, MOP_SUB_CHK, MirFunc from "@mir/mir.ms",
)

// Maximum `blocks * tracked_locals` budget for the full cross-block fixpoint.
RANGE_STATE_BUDGET Int := 250000

// Locals referenced by a `MOP_BRIF` comparison in `f` (used to prioritize tracked
// locals when `blocks * locals` exceeds `RANGE_STATE_BUDGET`).
fn collect_branch_locals(f &MirFunc) List[Bool] {
	nlocs := f.local_types.length()
	var in_cmp = [false].repeated(nlocs)

	for blk in f.blocks {
		term := blk.term
		if term == MIR_NONE or f.ops[term.to_int()] != MOP_BRIF { continue }

		cond := f.a[term.to_int()]
		if cond == MIR_NONE { continue }

		ci := cond.to_int()
		cop := f.ops[ci]
		if (
			cop != MOP_CMP_LT and cop != MOP_CMP_LE and cop != MOP_CMP_GT
			and cop != MOP_CMP_GE
		) {
			continue
		}

		for opnd in [f.a[ci], f.b[ci]] {
			if opnd != MIR_NONE and f.ops[opnd.to_int()] == MOP_LOCAL_LOAD {
				loc := f.a[opnd.to_int()].to_int()
				if loc < nlocs.to_int_wrapping() {
					in_cmp[loc.to_uint64_wrapping()] = true
				}
			}
		}
	}

	return in_cmp
}

// The locals the analysis follows across blocks: `Int` locals whose address is never
// taken, that are not `var` parameters, and that are actually loaded without a
// preceding store in the same block (within-block-only locals never read block-entry
// states and are tracked locally in `run_block`).
fn build_frame(f &MirFunc) Frame {
	nlocs := f.local_types.length()
	var addr_taken = (0..nlocs).map(
		li => (
			(li < f.local_is_ptr.length() and f.local_is_ptr[li])
			or (li < f.param_is_var.length() and f.param_is_var[li])
		)
	)
	var blk_of = (0..f.ops.length().to_int_wrapping()).map(_i => -1)
	var cross_blk = [false].repeated(nlocs)

	for b in 0..f.blocks.length().to_int_wrapping() {
		var stored_here = Map[Int, Bool]()

		for id in f.blocks[b].insts {
			ii := id.to_int()
			blk_of[ii.to_uint64_wrapping()] = b

			op := f.ops[ii]

			if op == MOP_LOCAL_ADDR {
				loc := f.a[ii].to_int()
				if loc < nlocs.to_int_wrapping() {
					addr_taken[loc.to_uint64_wrapping()] = true
				}
			} else if op == MOP_LOCAL_STORE {
				loc := f.a[ii].to_int()
				if loc < nlocs.to_int_wrapping() { stored_here[loc] = true }
			} else if op == MOP_LOCAL_LOAD {
				loc := f.a[ii].to_int()
				if loc < nlocs.to_int_wrapping() and not stored_here.contains(loc) {
					cross_blk[loc.to_uint64_wrapping()] = true
				}
			}
		}
	}

	var tix = (0..nlocs).map(_i => -1)
	var locs = List[Int]()

	for li in 0..nlocs {
		if f.local_types[li] == MIR_TY_INT and not addr_taken[li] {
			if cross_blk[li] {
				tix[li] = locs.length().to_int_wrapping()
				locs.append(li.to_int_wrapping())
			} else {
				tix[li] = -2
			}
		}
	}

	if (f.blocks.length() * locs.length()).to_int_wrapping() > RANGE_STATE_BUDGET {
		in_cmp := collect_branch_locals(f)
		tix = (0..nlocs).map(_i => -1)
		locs = List[Int]()

		for li in 0..nlocs {
			if f.local_types[li] == MIR_TY_INT and not addr_taken[li] {
				if cross_blk[li] and in_cmp[li] {
					tix[li] = locs.length().to_int_wrapping()
					locs.append(li.to_int_wrapping())
				} else if not cross_blk[li] {
					tix[li] = -2
				}
			}
		}
	}

	var stores_of = (0..locs.length().to_int_wrapping()).map(_i => List[Int]())

	for blk in f.blocks {
		for id in blk.insts {
			if f.ops[id.to_int()] != MOP_LOCAL_STORE { continue }

			t := tix[f.a[id.to_int()].to_int()]
			if t >= 0 { stores_of[t].append(id.to_int()) }
		}
	}

	var list_ok = (0..nlocs).map(
		li => (not addr_taken[li] and f.local_types[li] != MIR_TY_INT)
	)
	lf := scan_list_facts(f, tix, list_ok, blk_of)
	nreal := locs.length()
	return Frame(tix, locs, blk_of, stores_of, nreal.to_int_wrapping(), lf)
}

// Runs block `b` on state `st`, recording each instruction's interval in `vals`.
fn run_block(
	f &MirFunc, b Int, fr &Frame, var st, vals &List[Interval], var proven &List[Bool]
) Void {
	var local_st = Map[Int, Interval]()

	for id in f.blocks[b].insts {
		ii := id.to_int()
		op := f.ops[ii]
		if op == MOP_LIST_GET and in_range(f, b, ii, fr, st, vals) {
			proven[ii.to_uint64_wrapping()] = true
		}
		if op == MOP_LOCAL_STORE or op == MOP_DROP { apply_writes(f, ii, fr, st) }
		if f.tys[ii] != MIR_TY_INT and op != MOP_LOCAL_STORE { continue }

		if op == MOP_ICONST {
			c := f.ints[f.a[ii].to_int()]
			vals[ii.to_uint64_wrapping()] = Interval(c, c)
		} else if op == MOP_LIST_LEN or op == MOP_STR_LEN or op == MOP_MAP_LEN {
			vals[ii.to_uint64_wrapping()] = Interval(0, INT64_MAX)
		} else if op == MOP_LOCAL_LOAD {
			loc := f.a[ii].to_int()
			t := fr.tix[loc]

			if t >= 0 {
				vals[ii.to_uint64_wrapping()] = if not iv_is_bot(st[t]) {
					st[t].clone()
				} else {
					iv_top()
				}
			} else if t == -2 {
				vals[ii.to_uint64_wrapping()] = (local_st.get(loc) or iv_top()).clone()
			} else {
				vals[ii.to_uint64_wrapping()] = iv_top()
			}
		} else if op == MOP_LOCAL_STORE {
			loc := f.a[ii].to_int()
			t := fr.tix[loc]
			v := f.b[ii]

			if v != MIR_NONE {
				if t >= 0 {
					st[t.to_uint64_wrapping()] = vals[v.to_int()].clone()
				} else if t == -2 {
					local_st[loc] = vals[v.to_int()].clone()
				}
			}
		} else if op == MOP_ADD_CHK or op == MOP_ADD {
			vals[ii.to_uint64_wrapping()] = (
				iv_add(vals[f.a[ii].to_int()], vals[f.b[ii].to_int()]) or iv_top()
			)
		} else if op == MOP_SUB_CHK or op == MOP_SUB {
			vals[ii.to_uint64_wrapping()] = (
				iv_sub(vals[f.a[ii].to_int()], vals[f.b[ii].to_int()]) or iv_top()
			)
		} else if op == MOP_MUL_CHK or op == MOP_MUL {
			vals[ii.to_uint64_wrapping()] = (
				iv_mul(vals[f.a[ii].to_int()], vals[f.b[ii].to_int()]) or iv_top()
			)
		} else if op == MOP_MOD_CHK {
			a := vals[f.a[ii].to_int()]
			m := vals[f.b[ii].to_int()]
			vals[ii.to_uint64_wrapping()] = if a.lo >= 0 and m.lo >= 1 {
				Interval(0, if a.hi < m.hi - 1 { a.hi } else { m.hi - 1 })
			} else {
				iv_top()
			}
		}
	}
}

// Narrows tracked local `loc`, which the compare operand `load` reads, for one edge of
// the compare `op`. False when the edge cannot be taken. The load must sit in block `b`
// with the compare and nothing in `b` may store to the local after it, or the load no
// longer names the local at the branch.
fn refine_load(
	f &MirFunc, b Int, fr &Frame, load Int, op UInt8, is_then Bool, other &Interval,
	var out &List[Interval]
) Bool {
	if f.ops[load] != MOP_LOCAL_LOAD or fr.blk_of[load] != b { return true }

	loc := f.a[load]
	t := fr.tix[loc.to_int()]
	if t < 0 { return true }

	var after = false

	for id in f.blocks[b].insts {
		if id.to_int() == load {
			after = true
		} else if (
			after and f.ops[id.to_int()] == MOP_LOCAL_STORE and f.a[id.to_int()] == loc
		) {
			return true
		}
	}

	ref := refine_from_cmp(op, is_then, other)
	if ref == null { return true }

	met := iv_meet(out[t], ref)
	if iv_is_bot(met) { return false }

	out[t.to_uint64_wrapping()] = met
	return true
}

// The state on the edge from block `b` to `s`, or null when the branch cannot go there.
fn edge_state(
	f &MirFunc, b, s Int, fr &Frame, st, vals &List[Interval]
) List[Interval]? {
	var out = st.clone()
	term := f.blocks[b].term
	if term == MIR_NONE or f.ops[term.to_int()] != MOP_BRIF { return out }

	ex := f.b[term.to_int()].to_int()
	t_blk := f.extra[ex].to_int()
	e_blk := f.extra[ex + 1].to_int()
	cond := f.a[term.to_int()]
	if t_blk == e_blk or cond == MIR_NONE or fr.blk_of[cond.to_int()] != b {
		return out
	}

	cop := f.ops[cond.to_int()]
	if (
		cop != MOP_CMP_LT and cop != MOP_CMP_LE and cop != MOP_CMP_GT
		and cop != MOP_CMP_GE
	) {
		return out
	}

	is_then := s == t_blk
	if is_then { set_edge_fact(b, fr, out) }

	l := f.a[cond.to_int()].to_int()
	r := f.b[cond.to_int()].to_int()
	if not refine_load(f, b, fr, l, cop, is_then, vals[r], out) { return null }
	if not refine_load(f, b, fr, r, swap_cmp(cop), is_then, vals[l], out) {
		return null
	}

	return out
}

// The join of two states; a side that is empty (nothing has arrived) adds nothing.
fn join_states(a, b &List[Interval]) List[Interval] {
	if a.is_empty() { return b.clone() }
	if b.is_empty() { return a.clone() }

	return (0..a.length().to_int_wrapping()).map(t => iv_join(a[t], b[t]))
}

// `joined` against `old`: a bound that moved goes to infinity, so a loop that keeps
// growing a value reaches a fixed state in two steps.
fn widen_state(old, joined &List[Interval]) List[Interval] {
	return (0..old.length().to_int_wrapping()).map(
		t => Interval(
			if joined[t].lo < old[t].lo { INT64_MIN } else { joined[t].lo },
			if joined[t].hi > old[t].hi { INT64_MAX } else { joined[t].hi }
		)
	)
}

// Takes `edge`, a state on the edge into block `s`, into the block's entry; whether the
// entry changed. What comes in along forward edges is joined exactly (it only changes
// when an outer loop's own state does); what comes in along a retreating edge is
// widened, so a bound grown by this loop's body goes to infinity but one passed down
// from an outer loop does not. The caps for the block then apply.
fn merge_into(
	var sol &Solved, s Int, edge &List[Interval], retreating Bool, caps &List[Cap]
) Bool {
	if retreating {
		// Against what the block already holds, so a value that only passes through
		// the loop while an outer loop's bound grows is not widened.
		held := join_states(sol.fwd[s], sol.back[s])
		joined := join_states(held, edge)
		sol.back[s.to_uint64_wrapping()] = if held.is_empty() {
			joined
		} else {
			widen_state(held, joined)
		}
	} else {
		sol.fwd[s.to_uint64_wrapping()] = join_states(sol.fwd[s], edge)
	}

	var next = join_states(sol.fwd[s], sol.back[s])

	for cap in caps {
		met := iv_meet(next[cap.t], cap.iv)
		if not iv_is_bot(met) { next[cap.t.to_uint64_wrapping()] = met }
	}

	if sol.reached[s] {
		var same = true
		for t in 0..next.length().to_int_wrapping() {
			if next[t].lo != sol.entry[s][t].lo or next[t].hi != sol.entry[s][t].hi {
				same = false
			}
		}
		if same { return false }
	}

	sol.entry[s.to_uint64_wrapping()] = next
	sol.reached[s.to_uint64_wrapping()] = true
	return true
}

// The fixpoint of the analysis, with `caps` applied at the loop heads they name.
fn solve(f &MirFunc, cfg &Cfg, fr &Frame, caps &List[List[Cap]]) Solved {
	nb := f.blocks.length()
	var sol = Solved(
		entry: (0..nb).map(_i => List[Interval]()),
		out: (0..nb).map(_i => List[Interval]()),
		fwd: (0..nb).map(_i => List[Interval]()),
		back: (0..nb).map(_i => List[Interval]()), reached: (0..nb).map(_i => false),
		vals: (0..f.ops.length().to_int_wrapping()).map(_i => iv_top())
	)
	var dirty = (0..nb).map(_i => false)
	sol.fwd[0] = (0..fr.nreal + fr.lf.facts.length().to_int_wrapping()).map(
		_i => iv_top()
	)
	sol.entry[0] = sol.fwd[0].clone()
	sol.reached[0] = true
	dirty[0] = true

	var scratch = [false].repeated(f.ops.length())
	var again = true

	while again {
		again = false

		for b in cfg.rpo {
			if not dirty[b] { continue }

			dirty[b.to_uint64_wrapping()] = false

			var st = sol.entry[b].clone()
			run_block(f, b, fr, st, sol.vals, scratch)
			sol.out[b.to_uint64_wrapping()] = st.clone()

			for s in cfg.succ[b] {
				edge := edge_state(f, b, s, fr, st, sol.vals)
				if edge == null { continue }

				if merge_into(sol, s, edge, retreats(cfg, b, s), caps[s]) {
					dirty[s.to_uint64_wrapping()] = true
					again = true
				}
			}
		}
	}

	return sol
}

// Rewrites each checked operation whose operands cannot make it overflow.
fn rewrite(var f &MirFunc, vals &List[Interval]) Void {
	for bi in 0..f.blocks.length().to_int_wrapping() {
		for at in 0..f.blocks[bi].insts.length().to_int_wrapping() {
			id := f.blocks[bi].insts[at]
			ii := id.to_int()
			if f.tys[ii] != MIR_TY_INT { continue }

			op := f.ops[ii]

			if op == MOP_ADD_CHK {
				if iv_add(vals[f.a[ii].to_int()], vals[f.b[ii].to_int()]) != null {
					f.ops[ii.to_uint64_wrapping()] = MOP_ADD
				}
			} else if op == MOP_SUB_CHK {
				if iv_sub(vals[f.a[ii].to_int()], vals[f.b[ii].to_int()]) != null {
					f.ops[ii.to_uint64_wrapping()] = MOP_SUB
				}
			} else if op == MOP_MUL_CHK {
				if iv_mul(vals[f.a[ii].to_int()], vals[f.b[ii].to_int()]) != null {
					f.ops[ii.to_uint64_wrapping()] = MOP_MUL
				}
			}
		}
	}
}

// A read the facts prove in range posts no fault, so the test the lowering put after it
// (`v = list.get; u = unwinding; brif u, exit, cont`) can go when nothing else before
// it left the byte set.
fn clear_proven_tests(var f &MirFunc, uw &Unwind, proven &List[Bool]) Void {
	if proven.contains(true) { void prune_unwind_tests_with(f, uw, proven) }
}

fn has_checked_int_arith(f &MirFunc) Bool {
	for blk in f.blocks {
		for id in blk.insts {
			ii := id.to_int()
			if f.tys[ii] != MIR_TY_INT { continue }

			op := f.ops[ii]
			if op == MOP_ADD_CHK or op == MOP_SUB_CHK or op == MOP_MUL_CHK {
				return true
			}
		}
	}

	return false
}

export fn range_elide_func(var f &MirFunc, uw &Unwind) Void {
	if f.is_extern or f.blocks.is_empty() { return }

	fr := build_frame(f)
	if not has_checked_int_arith(f) and fr.lf.facts.is_empty() { return }

	if f.blocks.length() == 1 {
		var st = (0..fr.nreal + fr.lf.facts.length().to_int_wrapping()).map(
			_i => iv_top()
		)
		var vals = (0..f.ops.length().to_int_wrapping()).map(_i => iv_top())
		var proven = [false].repeated(f.ops.length())
		run_block(f, 0, fr, st, vals, proven)
		rewrite(f, vals)
		clear_proven_tests(f, uw, proven)
		return
	}

	cfg := build_cfg(f)
	none := (0..f.blocks.length().to_int_wrapping()).map(_i => List[Cap]())
	first := solve(f, cfg, fr, none)
	caps := loop_caps(f, cfg, fr, first)
	var has_cap = false

	for bc in caps {
		if not bc.is_empty() {
			has_cap = true
			break
		}
	}

	final_sol := if has_cap { solve(f, cfg, fr, caps) } else { first }

	// Every value again from the final entry states, in an order that defines a value
	// before its uses, so the rewrite reads intervals that agree with each other.
	var vals = final_sol.vals.clone()
	var proven = [false].repeated(f.ops.length())

	for b in cfg.rpo {
		if not final_sol.reached[b] { continue }

		var st = final_sol.entry[b].clone()
		run_block(f, b, fr, st, vals, proven)
	}

	rewrite(f, vals)
	clear_proven_tests(f, uw, proven)
}
