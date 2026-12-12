// Trip counts for the range analysis. Widening sends a loop-carried local's bound to
// infinity; a counted loop bounds how often its body runs, so a local that changes by a
// bounded step once per run is bounded again: `for i in 0..1000 { t += i }` gives
// `t <= 999 * 1000`. Nothing here assumes a number: the count comes from the intervals
// of the counter's start and its limit.
import (
	Cfg, loop_body from "./range_graph.ms",
	Cap,
	Frame,
	INT64_MAX,
	INT64_MIN,
	Interval,
	Solved,
	iv_bot,
	iv_is_bot,
	iv_is_top,
	iv_join,
	safe_add,
	safe_mul,
	safe_sub from "./range_iv.ms",
	MIR_NONE,
	MIR_TY_INT,
	MOP_ADD,
	MOP_ADD_CHK,
	MOP_BRIF,
	MOP_CMP_LE,
	MOP_CMP_LT,
	MOP_ICONST,
	MOP_LOCAL_LOAD,
	MOP_SUB,
	MOP_SUB_CHK,
	MirFunc from "@mir/mir.ms",
)

// The stores to tracked local `t` inside the loop body.
fn body_stores(fr &Frame, body &List[Bool], t Int) List[Int] {
	return fr.stores_of[t].filter(id => body[fr.blk_of[id.to_int()]])
}

// Whether the store in block `s` runs on every trip round the loop: no path from the
// head back to the head avoids it.
fn on_every_cycle(cfg &Cfg, body &List[Bool], h, s Int) Bool {
	if s == h { return true }

	var seen = (0..cfg.succ.length().to_int_wrapping()).map(_i => false)
	var work = [h]
	seen[h.to_uint64_wrapping()] = true

	while not work.is_empty() {
		b := work.pop() or 0

		for n in cfg.succ[b] {
			if n == h { return false }
			if not body[n] or n == s or seen[n] { continue }

			seen[n.to_uint64_wrapping()] = true
			work.append(n)
		}
	}

	return true
}

// Whether the loop at `h` contains another loop that holds block `s`.
fn in_inner_loop(cfg &Cfg, bodies &List[List[Bool]], h, s Int) Bool {
	for h2 in 0..bodies.length().to_int_wrapping() {
		if h2 == h or bodies[h2].is_empty() or not bodies[h][h2] { continue }
		if bodies[h2][s] { return true }
	}

	return false
}

// How much the store at `st` changes its local: the step of `x = x + y` or `x = x - y`,
// where the `x` read is a load of the same local in the same block.
fn step_of(f &MirFunc, fr &Frame, vals &List[Interval], st, loc Int) Interval? {
	v := f.b[st]
	if v == MIR_NONE { return null }

	vi := v.to_int()
	op := f.ops[vi]
	if f.tys[vi] != MIR_TY_INT { return null }
	if op != MOP_ADD_CHK and op != MOP_ADD and op != MOP_SUB_CHK and op != MOP_SUB {
		return null
	}

	l := f.a[vi].to_int()
	r := f.b[vi].to_int()
	blk := fr.blk_of[st]
	l_self := (
		f.ops[l] == MOP_LOCAL_LOAD and f.a[l].to_int() == loc and fr.blk_of[l] == blk
	)
	r_self := (
		f.ops[r] == MOP_LOCAL_LOAD and f.a[r].to_int() == loc and fr.blk_of[r] == blk
	)

	if op == MOP_ADD_CHK or op == MOP_ADD {
		if l_self { return vals[r].clone() }
		if r_self { return vals[l].clone() }

		return null
	}

	if (op == MOP_SUB_CHK or op == MOP_SUB) and l_self {
		lo := safe_sub(0, vals[r].hi)
		hi := safe_sub(0, vals[r].lo)
		if lo == null or hi == null { return null }

		return Interval(lo, hi)
	}

	return null
}

// What tracked local `t` holds when control reaches loop head `h` from outside the
// loop.
fn start_of(cfg &Cfg, sol &Solved, body &List[Bool], h, t Int) Interval {
	var start = iv_bot()

	for p in cfg.pred[h] {
		if body[p] or not sol.reached[p] { continue }

		start = iv_join(start, sol.out[p][t])
	}

	return start
}

// How many times the body of loop `h` can run, or null: the head tests `c < b` or
// `c <= b` and stays in the loop on true, `c` grows by at least one on every trip round,
// and `b` does not change inside the loop.
fn trip_count(
	f &MirFunc, cfg &Cfg, fr &Frame, sol &Solved, bodies &List[List[Bool]], h Int
) Int? {
	body := bodies[h]
	term := f.blocks[h].term
	if term == MIR_NONE or f.ops[term.to_int()] != MOP_BRIF { return null }

	cond := f.a[term.to_int()]
	if cond == MIR_NONE or fr.blk_of[cond.to_int()] != h { return null }

	cop := f.ops[cond.to_int()]
	if cop != MOP_CMP_LT and cop != MOP_CMP_LE { return null }

	ex := f.b[term.to_int()].to_int()
	t_blk := f.extra[ex].to_int()
	e_blk := f.extra[ex + 1].to_int()
	if not body[t_blk] or body[e_blk] { return null }

	cl := f.a[cond.to_int()].to_int()
	cr := f.b[cond.to_int()].to_int()
	if f.ops[cl] != MOP_LOCAL_LOAD or fr.blk_of[cl] != h { return null }

	tc := fr.tix[f.a[cl].to_int()]
	if tc < 0 { return null }

	if f.ops[cr] == MOP_LOCAL_LOAD {
		tb := fr.tix[f.a[cr].to_int()]
		if tb < 0 or fr.blk_of[cr] != h or not body_stores(fr, body, tb).is_empty() {
			return null
		}
	} else if f.ops[cr] != MOP_ICONST {
		return null
	}

	stores := body_stores(fr, body, tc)
	if stores.length() != 1 { return null }

	st := stores[0].to_int()
	if not on_every_cycle(cfg, body, h, fr.blk_of[st]) { return null }

	step := step_of(f, fr, sol.vals, st, fr.locs[tc])
	if step == null or step.lo < 1 { return null }

	start := start_of(cfg, sol, body, h, tc)
	limit := sol.vals[cr].hi
	if iv_is_bot(start) or limit == INT64_MAX { return null }

	span := safe_sub(limit, start.lo)
	if span == null { return null }

	base := (if span < 0 { 0 } else { span }) / step.lo
	return safe_add(base, if cop == MOP_CMP_LE { 2 } else { 1 })
}

// `start` moved by `trips` times `step`, or null when that overflows.
fn moved(start, step, trips Int) Int? {
	grow := safe_mul(trips, step)
	if grow == null { return null }

	return safe_add(start, grow)
}

// The bounds `trips` rounds of `step` allow a local that starts in `start`.
fn grown(start, step &Interval, trips Int) Interval {
	hi := if step.hi > 0 { moved(start.hi, step.hi, trips) or INT64_MAX } else { start.hi }
	lo := if step.lo < 0 { moved(start.lo, step.lo, trips) or INT64_MIN } else { start.lo }
	return Interval(lo, hi)
}

// The caps for each loop head, from a first fixpoint `sol` that has none.
export fn loop_caps(f &MirFunc, cfg &Cfg, fr &Frame, sol &Solved) List[List[Cap]] {
	nb := cfg.succ.length()
	var caps = (0..nb).map(_i => List[Cap]())
	bodies := (0..nb).map(
		h => if cfg.header[h] and sol.reached[h] {
			loop_body(cfg, h.to_int_wrapping())
		} else {
			List[Bool]()
		}
	)

	for h in 0..nb {
		if bodies[h].is_empty() { continue }

		trips := trip_count(f, cfg, fr, sol, bodies, h.to_int_wrapping())
		if trips == null { continue }

		for t in 0..fr.locs.length().to_int_wrapping() {
			stores := body_stores(fr, bodies[h], t)
			if stores.length() != 1 { continue }

			st := stores[0].to_int()
			if in_inner_loop(cfg, bodies, h.to_int_wrapping(), fr.blk_of[st]) {
				continue
			}

			step := step_of(f, fr, sol.vals, st, fr.locs[t])
			if step == null { continue }

			start := start_of(cfg, sol, bodies[h], h.to_int_wrapping(), t)
			if iv_is_bot(start) { continue }

			cap := grown(start, step, trips)
			if not iv_is_top(cap) { caps[h].append(Cap(t, cap)) }
		}
	}

	return caps
}
