// The list-length facts of the range analysis (design/proposals/range-list-length.md):
// a counter below a list's length, so a read of that list at the counter is in range.
import (
	Fact, Frame, Interval, ListFacts, iv_top from "./range_iv.ms",
	MIR_NONE,
	MOP_BRIF,
	MOP_CMP_GT,
	MOP_CMP_LT,
	MOP_DROP,
	MOP_LIST_LEN,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MirFunc from "@mir/mir.ms",
)

// Whether an instruction of `insts` strictly between positions `from` and `to` stores
// to or drops local `loc`.
fn writes_between(f &MirFunc, insts &List[UInt32], loc, from, to Int) Bool {
	var i = from + 1

	while i < to {
		op := f.ops[insts[i].to_int()]
		is_write := op == MOP_LOCAL_STORE or op == MOP_DROP
		if is_write and f.a[insts[i].to_int()].to_int() == loc { return true }

		i += 1
	}

	return false
}

// The list local that value `w` is the list of, at position `here` of block `b`, or -1.
// `w` is a load of the local in `b`, or the value stored into it there; nothing writes
// the local between that and `here`.
fn list_source(f &MirFunc, b, w, here Int, ok &List[Bool], pos, blk_of &List[Int]) Int {
	insts := f.blocks[b].insts
	wi := w

	if f.ops[wi] == MOP_LOCAL_LOAD and blk_of[wi] == b {
		loc := f.a[wi].to_int()
		if (
			loc < ok.length().to_int_wrapping() and ok[loc]
			and not writes_between(f, insts, loc, pos[wi], here)
		) {
			return loc
		}
	}

	var j = here - 1

	while j >= 0 {
		id := insts[j].to_int()

		if f.ops[id] == MOP_LOCAL_STORE and f.b[id].to_int() == wi {
			loc := f.a[id].to_int()
			if (
				loc < ok.length().to_int_wrapping() and ok[loc]
				and not writes_between(f, insts, loc, j, here)
			) {
				return loc
			}
		}

		j -= 1
	}

	return -1
}

// The list local that `n`, a `LIST_LEN` in block `b`, measures at position `here`, or
// -1.
fn len_source(f &MirFunc, b, n, here Int, ok &List[Bool], pos, blk_of &List[Int]) Int {
	if n < 0 or f.ops[n] != MOP_LIST_LEN or blk_of[n] != b or pos[n] >= here {
		return -1
	}
	return list_source(f, b, f.a[n].to_int(), here, ok, pos, blk_of)
}

fn find_fact(facts &List[Fact], is_len Bool, var_loc, list_loc Int) Int {
	for k in 0..facts.length().to_int_wrapping() {
		fact := facts[k]
		if (
			fact.is_len == is_len and fact.var_loc == var_loc
			and fact.list_loc == list_loc
		) {
			return k
		}
	}

	return -1
}

// The facts a function can have: an equality at each `store ll, LIST_LEN(list)`, and a
// below-the-length fact at each branch that compares a counter with a length. `tix`
// names the tracked locals; `ok` the list locals only a store or drop can change.
export fn scan_list_facts(
	f &MirFunc, tix &List[Int], ok &List[Bool], blk_of &List[Int]
) ListFacts {
	var lf = ListFacts(
		facts: List[Fact](), gen_at: [-1].repeated(f.ops.length()),
		edge_of: [-1].repeated(f.blocks.length()),
		need_of: [-1].repeated(f.blocks.length()), list_ok: ok.clone()
	)
	if not ok.contains(true) { return lf }

	var pos = [-1].repeated(f.ops.length())
	for blk in f.blocks {
		for k in 0..blk.insts.length().to_int_wrapping() {
			pos[blk.insts[k].to_int().to_uint64_wrapping()] = k
		}
	}

	for b in 0..f.blocks.length().to_int_wrapping() {
		insts := f.blocks[b].insts

		for k in 0..insts.length().to_int_wrapping() {
			id := insts[k].to_int()
			if f.ops[id] != MOP_LOCAL_STORE or f.b[id] == MIR_NONE { continue }

			ll := f.a[id].to_int()
			if tix[ll] < 0 { continue }

			list := len_source(f, b, f.b[id].to_int(), k, ok, pos, blk_of)
			if list < 0 { continue }

			var e = find_fact(lf.facts, true, ll, list)

			if e < 0 {
				e = lf.facts.length().to_int_wrapping()
				lf.facts.append(Fact(true, ll, list))
			}

			lf.gen_at[id.to_uint64_wrapping()] = e
		}
	}

	for b in 0..f.blocks.length().to_int_wrapping() {
		term := f.blocks[b].term
		if term == MIR_NONE or f.ops[term.to_int()] != MOP_BRIF { continue }
		if f.a[term.to_int()] == MIR_NONE { continue }

		cond := f.a[term.to_int()].to_int()
		cop := f.ops[cond]
		if blk_of[cond] != b or (cop != MOP_CMP_LT and cop != MOP_CMP_GT) { continue }

		// The counter is the smaller side: `c < len`, or `len > c`.
		small := if cop == MOP_CMP_LT { f.a[cond].to_int() } else { f.b[cond].to_int() }
		big := if cop == MOP_CMP_LT { f.b[cond].to_int() } else { f.a[cond].to_int() }
		end := f.blocks[b].insts.length()
		if f.ops[small] != MOP_LOCAL_LOAD or blk_of[small] != b { continue }

		c := f.a[small].to_int()
		if (
			tix[c] < 0
			or writes_between(
				f, f.blocks[b].insts, c, pos[small], end.to_int_wrapping()
			)
		) {
			continue
		}

		var need = -1
		var list = len_source(f, b, big, end.to_int_wrapping(), ok, pos, blk_of)

		if list < 0 and f.ops[big] == MOP_LOCAL_LOAD and blk_of[big] == b {
			ll := f.a[big].to_int()
			if (
				tix[ll] < 0
				or writes_between(
					f, f.blocks[b].insts, ll, pos[big], end.to_int_wrapping()
				)
			) {
				continue
			}

			for k in 0..lf.facts.length().to_int_wrapping() {
				if lf.facts[k].is_len and lf.facts[k].var_loc == ll {
					need = k
					list = lf.facts[k].list_loc
					break
				}
			}
		}

		if list < 0 { continue }

		var fact = find_fact(lf.facts, false, c, list)

		if fact < 0 {
			fact = lf.facts.length().to_int_wrapping()
			lf.facts.append(Fact(false, c, list))
		}

		lf.edge_of[b.to_uint64_wrapping()] = fact
		lf.need_of[b.to_uint64_wrapping()] = need
	}

	return lf
}

fn holds(st &List[Interval], k Int) Bool => st[k].lo == 1 and st[k].hi == 1

// Applies instruction `ii`, a store or a drop, to the facts in `st`: it clears the
// facts on the local it writes, and a store the scan marked sets its equality.
export fn apply_writes(f &MirFunc, ii Int, fr &Frame, var st &List[Interval]) Void {
	loc := f.a[ii].to_int()
	facts := fr.lf.facts

	for k in 0..facts.length().to_int_wrapping() {
		fact := facts[k]
		if (
			fact.list_loc == loc
			or (f.ops[ii] == MOP_LOCAL_STORE and fact.var_loc == loc)
		) {
			st[(fr.nreal + k).to_uint64_wrapping()] = iv_top()
		}
	}

	if f.ops[ii] == MOP_LOCAL_STORE and fr.lf.gen_at[ii] >= 0 {
		st[(fr.nreal + fr.lf.gen_at[ii]).to_uint64_wrapping()] = Interval(1, 1)
	}
}

// Sets the fact block `b`'s branch proves on the edge to its then block, in `out`, the
// state at the end of the block.
export fn set_edge_fact(b Int, fr &Frame, var out &List[Interval]) Void {
	k := fr.lf.edge_of[b]
	if k < 0 { return }

	need := fr.lf.need_of[b]
	if need >= 0 and not holds(out, fr.nreal + need) { return }

	out[(fr.nreal + k).to_uint64_wrapping()] = Interval(1, 1)
}

// Whether the `LIST_GET` `ii` in block `b` reads a list at a counter the facts prove
// below its length and the intervals prove non-negative.
export fn in_range(f &MirFunc, b, ii Int, fr &Frame, st, vals &List[Interval]) Bool {
	list := f.a[ii].to_int()
	idx := f.b[ii].to_int()
	if f.ops[list] != MOP_LOCAL_LOAD or f.ops[idx] != MOP_LOCAL_LOAD { return false }
	if fr.blk_of[list] != b or fr.blk_of[idx] != b or vals[idx].lo < 0 {
		return false
	}

	l := f.a[list].to_int()
	c := f.a[idx].to_int()

	for k in 0..fr.lf.facts.length().to_int_wrapping() {
		fact := fr.lf.facts[k]
		is_below := not fact.is_len and fact.var_loc == c and fact.list_loc == l
		if is_below and holds(st, fr.nreal + k) { return true }
	}

	return false
}
