// A sort by a comparator that is the plain order of `Int`s (`a < b` as -1 and `a > b`
// as 1, or the reverse) is the runtime's integer sort: equal `Int`s are
// indistinguishable, so no stable merge is needed.
//
// The comparator is run on the three orderings of its two arguments, with the arguments
// standing for themselves: it may compare them with each other, test constants, branch,
// store to locals and call other functions, but nothing that looks at the numbers
// (arithmetic, say), so its answer for the three orderings is its answer for all
// `Int`s.
import (
	MIR_NONE, MIR_TY_INT, MIR_TY_LIST_BASE, MOP_AND, MOP_BCONST, MOP_BRIF, MOP_CALL,
	MOP_CLOSURE, MOP_CMP_EQ, MOP_CMP_GE, MOP_CMP_GT, MOP_CMP_LE, MOP_CMP_LT, MOP_CMP_NE,
	MOP_ICONST, MOP_JMP, MOP_LIST_SORT, MOP_LIST_SORT_CMP, MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE, MOP_NOT, MOP_OR, MOP_RET, MirFunc, MirModule
) from "@mir/mir.ms"

// What the evaluation knows of a value: nothing (kind 0), one of the two arguments
// (kind 1, `n` its parameter number), or a number (kind 2).
type Sym {
	kind, n Int
}

fn sym_none() Sym => Sym(0, 0)

EVAL_STEPS Int := 400
EVAL_DEPTH Int := 4

fn sym_num(n Int) Sym => Sym(2, n)

// -1, 0 or 1 as `l` is before, equal to or after `r`, given the ordering of the two
// arguments (`first` before, equal to or after `second`), or nothing for values that
// cannot be told apart.
fn sym_order(l, r &Sym, first Int) Int? {
	if l.kind == 2 and r.kind == 2 {
		if l.n < r.n { return -1 }
		if l.n > r.n { return 1 }

		return 0
	}

	if l.kind != 1 or r.kind != 1 { return null }
	if l.n == r.n { return 0 }
	if l.n < r.n { return first }

	return -first
}

fn cmp_holds(op UInt8, order Int) Bool {
	if op == MOP_CMP_EQ { return order == 0 }
	if op == MOP_CMP_NE { return order != 0 }
	if op == MOP_CMP_LT { return order < 0 }
	if op == MOP_CMP_LE { return order <= 0 }
	if op == MOP_CMP_GT { return order > 0 }

	return order >= 0
}

fn is_cmp(op UInt8) Bool => op >= MOP_CMP_EQ and op <= MOP_CMP_GE

// What `f` answers when called with `args` and its two `Int` arguments ordered as
// `first`, or nothing when it does something this evaluation does not follow.
fn answer(module &MirModule, f &MirFunc, args &List[Sym], first, depth Int) Sym? {
	var locals = (0..f.local_types.length().to_int_wrapping()).map(k => sym_none())
	for k in 0..args.length().to_int_wrapping() {
		locals[k.to_uint64_wrapping()] = args[k].clone()
	}

	var vals = (0..f.ops.length().to_int_wrapping()).map(k => sym_none())
	var blk = 0
	var steps = 0

	while steps < EVAL_STEPS {
		steps += 1

		b := f.blocks[blk]

		for id in b.insts {
			i := id.to_int()
			op := f.ops[i]
			if op == 0 { continue }

			if op == MOP_ICONST {
				vals[i.to_uint64_wrapping()] = sym_num(f.ints[f.a[i].to_int()])
			} else if op == MOP_BCONST {
				vals[i.to_uint64_wrapping()] = sym_num(f.a[i].to_int())
			} else if op == MOP_LOCAL_LOAD {
				vals[i.to_uint64_wrapping()] = locals[f.a[i].to_int()].clone()
				if vals[i].kind == 0 { return null }
			} else if op == MOP_LOCAL_STORE {
				if f.b[i] == MIR_NONE { return null }

				locals[f.a[i].to_int().to_uint64_wrapping()] = vals[f.b[i].to_int()].clone()
			} else if is_cmp(op) {
				order := sym_order(vals[f.a[i].to_int()], vals[f.b[i].to_int()], first)
				if order == null { return null }

				vals[i.to_uint64_wrapping()] = sym_num(
					if cmp_holds(op, order) { 1 } else { 0 }
				)
			} else if op == MOP_NOT {
				v := vals[f.a[i].to_int()]
				if v.kind != 2 { return null }

				vals[i.to_uint64_wrapping()] = sym_num(if v.n == 0 { 1 } else { 0 })
			} else if op == MOP_AND or op == MOP_OR {
				l := vals[f.a[i].to_int()]
				r := vals[f.b[i].to_int()]
				if l.kind != 2 or r.kind != 2 { return null }

				both := if op == MOP_AND {
					l.n != 0 and r.n != 0
				} else {
					l.n != 0 or r.n != 0
				}
				vals[i.to_uint64_wrapping()] = sym_num(if both { 1 } else { 0 })
			} else if op == MOP_CALL {
				if (
					depth >= EVAL_DEPTH
					or f.a[i].to_int() >= module.funcs.length().to_int_wrapping()
				) {
					return null
				}

				ex := f.b[i].to_int()
				argc := f.extra[ex].to_int()
				passed := (0..argc).map(k => vals[f.extra[ex + 1 + k].to_int()].clone())
				got := answer(
					module, module.funcs[f.a[i].to_int()], passed, first, depth + 1
				)
				if got == null { return null }

				vals[i.to_uint64_wrapping()] = got
			} else {
				return null
			}
		}

		term := b.term
		if term == MIR_NONE { return null }

		t := term.to_int()
		top := f.ops[t]

		if top == MOP_JMP {
			blk = f.a[t].to_int()
		} else if top == MOP_BRIF {
			cond := vals[f.a[t].to_int()]
			if cond.kind != 2 { return null }

			ex := f.b[t].to_int()
			blk = if cond.n != 0 { f.extra[ex].to_int() } else { f.extra[ex + 1].to_int() }
		} else if top == MOP_RET {
			if f.a[t] == MIR_NONE { return null }
			return vals[f.a[t].to_int()].clone()
		} else {
			return null
		}
	}

	return null
}

// 1 when comparator function `g` (environment, then two `Int`s) puts the smaller first,
// -1 when it puts the larger first, 0 for any other comparator.
fn int_order(module &MirModule, g &MirFunc) Int {
	if g.is_extern or g.blocks.is_empty() or g.param_count != 3 { return 0 }
	if g.local_types[1] != MIR_TY_INT or g.local_types[2] != MIR_TY_INT { return 0 }

	args := [sym_num(0), Sym(1, 1), Sym(1, 2)]
	before := answer(module, g, args, -1, 0)
	after := answer(module, g, args, 1, 0)
	if before == null or after == null or before.kind != 2 or after.kind != 2 {
		return 0
	}
	if before.n < 0 and after.n > 0 { return 1 }
	if before.n > 0 and after.n < 0 { return -1 }

	return 0
}

// Turns each sort of an `Int` list by a closure of the plain order into the integer
// sort (`b` is 1 for the descending order).
export fn specialize_int_sorts(var module &MirModule) Void {
	for fi in 0..module.funcs.length().to_int_wrapping() {
		if module.funcs[fi].is_extern or module.funcs[fi].blocks.is_empty() { continue }

		n := module.funcs[fi].ops.length()

		for i in 0..n {
			if module.funcs[fi].ops[i] != MOP_LIST_SORT_CMP { continue }

			f := module.funcs[fi]
			lty := f.tys[f.a[i].to_int()]
			if (
				lty < MIR_TY_LIST_BASE
				or (
					lty - MIR_TY_LIST_BASE
				).to_int() >= module.list_elems.length().to_int_wrapping()
			) {
				continue
			}
			if module.list_elems[(lty - MIR_TY_LIST_BASE).to_int()] != MIR_TY_INT {
				continue
			}

			cv := f.b[i].to_int()
			if f.ops[cv] != MOP_CLOSURE or f.b[cv] != MIR_NONE { continue }

			lifted := f.a[cv].to_int()
			if lifted >= module.funcs.length().to_int_wrapping() { continue }

			order := int_order(module, module.funcs[lifted])
			if order == 0 { continue }

			module.funcs[fi].ops[i] = MOP_LIST_SORT
			module.funcs[fi].b[i] = if order > 0 { 0 } else { 1 }
		}
	}
}
