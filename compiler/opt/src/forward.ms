// Pass 1: forward constant folding (overflow-safe) and constant branch folding
// in-place on packed SoA MirFunc.
import (
	MIR_NONE,
	MOP_ADD_CHK,
	MOP_AND,
	MOP_BCONST,
	MOP_BRIF,
	MOP_CMP_EQ,
	MOP_CMP_GE,
	MOP_CMP_GT,
	MOP_CMP_LE,
	MOP_CMP_LT,
	MOP_CMP_NE,
	MOP_DIV_CHK,
	MOP_ICONST,
	MOP_JMP,
	MOP_MOD_CHK,
	MOP_MUL_CHK,
	MOP_NEG_CHK,
	MOP_NOT,
	MOP_OR,
	MOP_SUB_CHK,
	MirFunc
) from "@mir/mir.ms"

I64_MAX Int := 9223372036854775807
I64_MIN Int := -9223372036854775807 - 1

fn safe_add(x, y Int) Int? {
	if y > 0 and x > I64_MAX - y { return null }
	if y < 0 and x < I64_MIN - y { return null }

	return x + y
}

fn safe_sub(x, y Int) Int? {
	if y < 0 and x > I64_MAX + y { return null }
	if y > 0 and x < I64_MIN + y { return null }

	return x - y
}

fn safe_mul(x, y Int) Int? {
	if x == 0 or y == 0 { return 0 }
	if x == I64_MIN or y == I64_MIN { return null }

	ax := if x < 0 { -x } else { x }
	ay := if y < 0 { -y } else { y }
	if ax > I64_MAX / ay { return null }

	return x * y
}

fn safe_div(x, y Int) Int? {
	if y == 0 or (x == I64_MIN and y == -1) { return null }
	return x / y
}

fn safe_mod(x, y Int) Int? {
	if y == 0 or (x == I64_MIN and y == -1) { return null }
	return x % y
}

fn fold_int_binop(op UInt8, x, y Int) Int? {
	if op == MOP_ADD_CHK { return safe_add(x, y) }
	if op == MOP_SUB_CHK { return safe_sub(x, y) }
	if op == MOP_MUL_CHK { return safe_mul(x, y) }
	if op == MOP_DIV_CHK { return safe_div(x, y) }
	if op == MOP_MOD_CHK { return safe_mod(x, y) }

	return null
}

fn fold_cmp(op UInt8, x, y Int) Bool {
	if op == MOP_CMP_EQ { return x == y }
	if op == MOP_CMP_NE { return x != y }
	if op == MOP_CMP_LT { return x < y }
	if op == MOP_CMP_LE { return x <= y }
	if op == MOP_CMP_GT { return x > y }

	return x >= y
}

fn rewrite_int(var f MirFunc, id UInt32, val Int, var ints Map[UInt32, Int]) Void {
	idx := f.add_int(val)
	i := id.to_int()
	f.ops[i] = MOP_ICONST
	f.a[i] = idx
	f.b[i] = 0
	ints.add(id, val)
}

fn rewrite_bool(var f MirFunc, id UInt32, val Bool, var bools Map[UInt32, Int]) Void {
	i := id.to_int()
	v := if val { 1 } else { 0 }
	f.ops[i] = MOP_BCONST
	f.a[i] = v.to_uint32() or 0
	f.b[i] = 0
	bools.add(id, v)
}

fn fold_inst(var f MirFunc, id UInt32, var ints, bools Map[UInt32, Int]) Void {
	i := id.to_int()
	op := f.ops[i]
	la := f.a[i]
	rb := f.b[i]

	if op == MOP_ICONST {
		ints.add(id, f.ints[la.to_int()])
		return
	}

	if op == MOP_BCONST {
		bools.add(id, if la != 0 { 1 } else { 0 })
		return
	}

	if op == MOP_NEG_CHK {
		v := ints.get(la)
		if v == null { return }

		if v != I64_MIN { rewrite_int(f, id, -v, ints) }
		return
	}

	if op == MOP_NOT {
		v := bools.get(la)
		if v != null { rewrite_bool(f, id, v == 0, bools) }
		return
	}

	if op >= MOP_ADD_CHK and op <= MOP_MOD_CHK {
		lx := ints.get(la)
		if lx == null { return }

		ry := ints.get(rb)
		if ry == null { return }

		folded := fold_int_binop(op, lx, ry)
		if folded != null { rewrite_int(f, id, folded, ints) }
		return
	}

	if op >= MOP_CMP_EQ and op <= MOP_CMP_GE {
		lx := ints.get(la)
		if lx == null { return }

		ry := ints.get(rb)
		if ry == null { return }

		rewrite_bool(f, id, fold_cmp(op, lx, ry), bools)
		return
	}

	if op == MOP_AND or op == MOP_OR {
		lx := bools.get(la)
		if lx == null { return }

		ry := bools.get(rb)
		if ry == null { return }

		res := if op == MOP_AND { lx != 0 and ry != 0 } else { lx != 0 or ry != 0 }
		rewrite_bool(f, id, res, bools)
	}
}

export fn forward_fold(var f MirFunc) Void {
	var ints = Map[UInt32, Int]()
	var bools = Map[UInt32, Int]()

	for b in 0..f.blocks.length() {
		insts := f.blocks[b].insts.clone()
		for id in insts {
			fold_inst(f, id, ints, bools)
		}

		term := f.blocks[b].term

		if term != MIR_NONE and f.ops[term.to_int()] == MOP_BRIF {
			cond := bools.get(f.a[term.to_int()])

			if cond != null {
				ex := f.b[term.to_int()].to_int()
				target := if cond != 0 { f.extra[ex] } else { f.extra[ex + 1] }
				f.ops[term.to_int()] = MOP_JMP
				f.a[term.to_int()] = target
				f.b[term.to_int()] = 0
			}
		}
	}
}
