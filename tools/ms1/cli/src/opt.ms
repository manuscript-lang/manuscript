// MIR optimization passes: constant folding, copy propagation, DCE, and dead function
// pruning.
import (
	Deque from "@std/collections/deque.ms",

	MirBinOp, MirCmpOp, MirFunc, MirInst, MirModule, MirOp, MirTerm,
	MirUnaryOp from "./mir.ms",
)

export fn optimize_mir(var m &MirModule) Void {
	for i in 0..m.funcs.length() {
		opt_func(m.funcs[i])
	}
	prune_dead_funcs(m)
}

fn opt_func(var f &MirFunc) Void {
	var const_ints = Map[UInt32, Int]()
	var const_bools = Map[UInt32, Bool]()
	var copies = Map[UInt32, UInt32]()

	// Pass 1: collect constants & copy aliases, fold arithmetic/comparisons
	for bi in 0..f.blocks.length() {
		var insts = f.blocks[bi].insts.clone()

		for ii in 0..insts.length() {
			var inst = insts[ii].clone()

			match inst.op {
				ConstInt(v) => const_ints.add(inst.res, v)
				ConstBool(v) => const_bools.add(inst.res, v)
				Copy(src) => {
					root := resolve_copy(copies, src)
					copies.add(inst.res, root)

					ci := const_ints.get(root)
					if ci != null { const_ints.add(inst.res, ci) }

					cb := const_bools.get(root)
					if cb != null { const_bools.add(inst.res, cb) }
				}
				Bin(op, l, r) => {
					rl := resolve_copy(copies, l)
					rr := resolve_copy(copies, r)
					lv := const_ints.get(rl)
					rv := const_ints.get(rr)

					if lv != null and rv != null {
						folded := fold_bin(op, lv, rv)

						if folded != null {
							inst.op = MirOp.ConstInt(folded)
							const_ints.add(inst.res, folded)
						}
					} else if rl != l or rr != r {
						inst.op = MirOp.Bin(op, rl, rr)
					}
				}
				Cmp(op, l, r) => {
					rl := resolve_copy(copies, l)
					rr := resolve_copy(copies, r)
					lv := const_ints.get(rl)
					rv := const_ints.get(rr)

					if lv != null and rv != null {
						folded := fold_cmp(op, lv, rv)
						inst.op = MirOp.ConstBool(folded)
						const_bools.add(inst.res, folded)
					} else if rl != l or rr != r {
						inst.op = MirOp.Cmp(op, rl, rr)
					}
				}
				Unary(op, x) => fold_unary(
					inst, op, resolve_copy(copies, x), const_ints, const_bools
				)
				_ => void
			}

			insts.set(ii, inst)
		}

		f.blocks[bi].insts = insts

		// Fold constant CondBr -> Br
		match f.blocks[bi].term {
			CondBr(c, tb, eb) => {
				rc := resolve_copy(copies, c)
				cb := const_bools.get(rc)
				if cb != null {
					f.blocks[bi].term = MirTerm.Br(if cb { tb } else { eb })
				}
			}
			_ => void
		}
	}
}

fn resolve_copy(copies &Map[UInt32, UInt32], v UInt32) UInt32 {
	var cur = v

	for _i in 0..copies.length() {
		nxt := copies.get(cur)
		if nxt == null or nxt == cur { break }

		cur = nxt
	}

	return cur
}

fn fold_bin(op MirBinOp, a, b Int) Int? {
	return match op {
		Add => a + b
		Sub => a - b
		Mul => a * b
		Div => if b != 0 { a / b } else { null }
		Rem => if b != 0 { a % b } else { null }
		BitAnd => a & b
		BitOr => a | b
		BitXor => a ^ b
		Shl => if b >= 0 and b < 64 { a << b } else { null }
		Shr => if b >= 0 and b < 64 { a >> b } else { null }
		Ushr => null
	}
}

fn fold_cmp(op MirCmpOp, a, b Int) Bool {
	return match op {
		Eq => a == b
		Ne => a != b
		Lt | ULt => a < b
		Le | ULe => a <= b
		Gt | UGt => a > b
		Ge | UGe => a >= b
	}
}

fn fold_unary(
	var inst &MirInst, op MirUnaryOp, rx UInt32, var const_ints &Map[UInt32, Int],
	var const_bools &Map[UInt32, Bool]
) Void {
	match op {
		Neg => {
			xv := const_ints.get(rx)

			if xv != null {
				inst.op = MirOp.ConstInt(-xv)
				const_ints.add(inst.res, -xv)
			}
		}
		Not => {
			bv := const_bools.get(rx)

			if bv != null {
				inst.op = MirOp.ConstBool(not bv)
				const_bools.add(inst.res, not bv)
			}
		}
		_ => void
	}
}

fn prune_dead_funcs(var m &MirModule) Void {
	var by_name = Map[String, UInt]()
	by_name.reserve(m.funcs.length())
	for i in 0..m.funcs.length() {
		by_name.add(m.funcs[i].name.clone(), i)
	}

	var live = Set[UInt]()
	var q = Deque[UInt]()

	for i in 0..m.funcs.length() {
		if m.funcs[i].is_entry or m.funcs[i].is_exported {
			if not live.contains(i) {
				live.add(i)
				q.push_back(i)
			}
		}
	}

	while true {
		fi := q.pop_front()
		if fi == null { break }

		f := m.funcs[fi]

		for bb in f.blocks {
			for inst in bb.insts {
				match inst.op {
					Call(nm, _) => {
						t := by_name.get(nm)

						if t != null and not live.contains(t) {
							live.add(t)
							q.push_back(t)
						}
					}
					_ => void
				}
			}
		}
	}

	var kept = List[MirFunc](reserve: live.length())
	for i in 0..m.funcs.length() {
		if live.contains(i) { kept.append(m.funcs[i].clone()) }
	}
	m.funcs = kept
}
