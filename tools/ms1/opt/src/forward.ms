// Pass 1: forward constant folding (overflow-safe), algebraic & aggregate
// identities, in-block local store-to-load forwarding, value substitution,
// and constant branch folding in-place on packed SoA MirFunc.
import (
	resolve_subst, rewrite_inst_operands from "./ops.ms",
	MIR_NONE,
	MIR_TY_BOOL,
	MIR_TY_INT,
	MIR_TY_INT32,
	MIR_TY_VOID,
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
	MOP_ENUM_FIELD,
	MOP_ENUM_INIT,
	MOP_ENUM_TAG,
	MOP_FIELD_GET,
	MOP_FIELD_SET,
	MOP_ICONST,
	MOP_IS_NOT_NULL,
	MOP_JMP,
	MOP_LOCAL_ADDR,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MOP_MOD_CHK,
	MOP_MUL_CHK,
	MOP_NEG_CHK,
	MOP_NOT,
	MOP_NULL,
	MOP_NULLABLE_UNWRAP,
	MOP_NULLABLE_WRAP,
	MOP_OR,
	MOP_RES_ERR,
	MOP_RES_IS_OK,
	MOP_RES_OK,
	MOP_RES_UNWRAP_ERR,
	MOP_RES_UNWRAP_OK,
	MOP_STRUCT_INIT,
	MOP_SUB_CHK,
	MirEnum,
	MirFunc,
	edge_args_of,
	mir_is_result from "@mir/mir.ms",
)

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

	var ax = x
	if ax < 0 { ax = -ax }

	var ay = y
	if ay < 0 { ay = -ay }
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

fn rewrite_int(var f &MirFunc, id UInt32, val Int, var ints &Map[UInt32, Int]) Void {
	idx := f.add_int(val)
	i := id.to_int()
	f.ops[i.to_uint64_wrapping()] = MOP_ICONST
	f.a[i.to_uint64_wrapping()] = idx
	f.b[i.to_uint64_wrapping()] = 0
	if f.tys[i] == MIR_TY_INT { ints.add(id, val) }
}

fn rewrite_bool(var f &MirFunc, id UInt32, val Bool, var bools &Map[UInt32, Int]) Void {
	i := id.to_int()
	v := if val { 1 } else { 0 }
	f.ops[i.to_uint64_wrapping()] = MOP_BCONST
	f.a[i.to_uint64_wrapping()] = v.to_uint32() or 0
	f.b[i.to_uint64_wrapping()] = 0
	bools.add(id, v)
}

fn set_subst(var subst &List[UInt32], id, target UInt32) Void {
	resolved := resolve_subst(subst, target)
	if resolved != MIR_NONE and resolved != id {
		subst[id.to_int().to_uint64_wrapping()] = resolved
	}
}

fn neutralize_to_pure(var f &MirFunc, id UInt32) Void {
	i := id.to_int()
	f.ops[i.to_uint64_wrapping()] = MOP_BCONST
	f.a[i.to_uint64_wrapping()] = 0
	f.b[i.to_uint64_wrapping()] = 0
}

fn fold_int_op(
	var f &MirFunc, id UInt32, op UInt8, la, rb UInt32, var ints &Map[UInt32, Int],
	var subst &List[UInt32]
) Void {
	lx := ints.get(la)
	ry := ints.get(rb)

	if lx != null and ry != null {
		folded := fold_int_binop(op, lx, ry)
		if folded != null { rewrite_int(f, id, folded, ints) }
		return
	}

	if op == MOP_ADD_CHK {
		if ry != null and ry == 0 {
			set_subst(subst, id, la)
			neutralize_to_pure(f, id)
			return
		}

		if lx != null and lx == 0 {
			set_subst(subst, id, rb)
			neutralize_to_pure(f, id)
		}

		return
	}

	if op == MOP_SUB_CHK {
		if ry != null and ry == 0 {
			set_subst(subst, id, la)
			neutralize_to_pure(f, id)
		}

		return
	}

	if op == MOP_MUL_CHK {
		if (ry != null and ry == 0) or (lx != null and lx == 0) {
			rewrite_int(f, id, 0, ints)
			return
		}

		if ry != null and ry == 1 {
			set_subst(subst, id, la)
			neutralize_to_pure(f, id)
			return
		}

		if lx != null and lx == 1 {
			set_subst(subst, id, rb)
			neutralize_to_pure(f, id)
		}

		return
	}

	if op == MOP_DIV_CHK {
		if ry != null and ry == 1 {
			set_subst(subst, id, la)
			neutralize_to_pure(f, id)
		}
	}
}

fn fold_cmp_op(
	var f &MirFunc, id UInt32, op UInt8, la, rb UInt32, ints &Map[UInt32, Int],
	var bools &Map[UInt32, Int]
) Void {
	l_ty := f.tys[la.to_int()]
	r_ty := f.tys[rb.to_int()]

	// Constant equality/inequality for Int32 (e.g. folded MOP_ENUM_TAG comparisons).
	if (
		(op == MOP_CMP_EQ or op == MOP_CMP_NE) and l_ty == MIR_TY_INT32
		and r_ty == MIR_TY_INT32 and f.ops[la.to_int()] == MOP_ICONST
		and f.ops[rb.to_int()] == MOP_ICONST
	) {
		xv := f.ints[f.a[la.to_int()].to_int()]
		yv := f.ints[f.a[rb.to_int()].to_int()]
		eq := xv == yv
		res := if op == MOP_CMP_NE { not eq } else { eq }
		rewrite_bool(f, id, res, bools)
		return
	}

	if la == rb and l_ty == MIR_TY_BOOL and r_ty == MIR_TY_BOOL {
		if op == MOP_CMP_EQ { rewrite_bool(f, id, true, bools) }
		if op == MOP_CMP_NE { rewrite_bool(f, id, false, bools) }
		return
	}

	if l_ty != MIR_TY_INT or r_ty != MIR_TY_INT { return }

	if la == rb {
		same := op == MOP_CMP_EQ or op == MOP_CMP_LE or op == MOP_CMP_GE
		rewrite_bool(f, id, same, bools)
		return
	}

	lx := ints.get(la)
	if lx == null { return }

	ry := ints.get(rb)
	if ry == null { return }

	rewrite_bool(f, id, fold_cmp(op, lx, ry), bools)
}

fn fold_bool_op(
	var f &MirFunc, id UInt32, op UInt8, la, rb UInt32, var bools &Map[UInt32, Int],
	var subst &List[UInt32]
) Void {
	lx := bools.get(la)
	ry := bools.get(rb)

	if op == MOP_AND {
		if (lx != null and lx == 0) or (ry != null and ry == 0) {
			rewrite_bool(f, id, false, bools)
			return
		}

		if lx != null and lx != 0 {
			set_subst(subst, id, rb)
			return
		}

		if ry != null and ry != 0 { set_subst(subst, id, la) }
		return
	}

	if (lx != null and lx != 0) or (ry != null and ry != 0) {
		rewrite_bool(f, id, true, bools)
		return
	}

	if lx != null and lx == 0 {
		set_subst(subst, id, rb)
		return
	}

	if ry != null and ry == 0 { set_subst(subst, id, la) }
}

fn fold_wrapper_and_agg(
	var f &MirFunc, enums &List[MirEnum], id UInt32, op UInt8, la, rb UInt32, var ints,
	bools &Map[UInt32, Int], var subst &List[UInt32]
) Void {
	if la == MIR_NONE { return }

	a_op := f.ops[la.to_int()]
	id_ty := f.tys[id.to_int()]

	if op == MOP_IS_NOT_NULL {
		if a_op == MOP_NULLABLE_WRAP { rewrite_bool(f, id, true, bools) }
		if a_op == MOP_NULL { rewrite_bool(f, id, false, bools) }
		return
	}

	if op == MOP_NULLABLE_UNWRAP and a_op == MOP_NULLABLE_WRAP {
		inner := f.a[la.to_int()]
		if inner != MIR_NONE and f.tys[inner.to_int()] == id_ty {
			set_subst(subst, id, inner)
		}
		return
	}

	if op == MOP_RES_IS_OK and mir_is_result(f.tys[la.to_int()]) {
		if a_op == MOP_RES_OK { rewrite_bool(f, id, true, bools) }
		if a_op == MOP_RES_ERR { rewrite_bool(f, id, false, bools) }
		return
	}

	if (
		op == MOP_RES_UNWRAP_OK and a_op == MOP_RES_OK
		and mir_is_result(f.tys[la.to_int()])
	) {
		inner := f.a[la.to_int()]
		if inner != MIR_NONE and f.tys[inner.to_int()] == id_ty {
			set_subst(subst, id, inner)
		}
		return
	}

	if (
		op == MOP_RES_UNWRAP_ERR and a_op == MOP_RES_ERR
		and mir_is_result(f.tys[la.to_int()])
	) {
		inner := f.a[la.to_int()]
		if inner != MIR_NONE and f.tys[inner.to_int()] == id_ty {
			set_subst(subst, id, inner)
		}
		return
	}

	if op == MOP_FIELD_GET and a_op == MOP_STRUCT_INIT {
		ex := f.b[la.to_int()].to_int()
		fc := f.extra[ex].to_int()
		fidx := rb.to_int()

		if fidx < fc {
			val := f.extra[ex + 1 + fidx]
			if val != MIR_NONE and f.tys[val.to_int()] == id_ty {
				set_subst(subst, id, val)
			}
		}

		return
	}

	if op == MOP_ENUM_TAG and a_op == MOP_ENUM_INIT {
		ex := f.b[la.to_int()].to_int()
		tag := f.extra[ex].to_int()
		rewrite_int(f, id, tag, ints)
		return
	}

	if op == MOP_ENUM_FIELD and a_op == MOP_ENUM_INIT {
		enum_idx := f.a[la.to_int()].to_int()
		if enum_idx >= enums.length().to_int_wrapping() { return }

		ex := f.b[la.to_int()].to_int()
		tag := f.extra[ex].to_int()
		argc := f.extra[ex + 1].to_int()
		en := enums[enum_idx]
		if tag >= en.case_flat_offsets.length().to_int_wrapping() { return }

		base_off := en.case_flat_offsets[tag].to_int()
		flat_idx := rb.to_int()

		if flat_idx >= base_off and flat_idx < base_off + argc {
			val := f.extra[ex + 2 + (flat_idx - base_off)]
			if val != MIR_NONE and f.tys[val.to_int()] == id_ty {
				set_subst(subst, id, val)
			}
		}
	}
}

fn fold_inst(
	var f &MirFunc, enums &List[MirEnum], id UInt32, cur_blk Int,
	addr_taken &List[Bool], var last_store &List[UInt32], var last_store_blk &List[Int],
	var ints, bools &Map[UInt32, Int], var subst &List[UInt32]
) Void {
	rewrite_inst_operands(f, id, subst)

	i := id.to_int()
	op := f.ops[i]
	la := f.a[i]
	rb := f.b[i]

	if op == MOP_LOCAL_STORE {
		loc := la.to_int()

		if (
			loc < addr_taken.length().to_int_wrapping() and not addr_taken[loc]
			and rb != MIR_NONE and f.tys[rb.to_int()] != MIR_TY_VOID
			and f.tys[rb.to_int()] == f.local_types[loc]
		) {
			last_store[loc.to_uint64_wrapping()] = rb
			last_store_blk[loc.to_uint64_wrapping()] = cur_blk
		} else if loc < last_store.length().to_int_wrapping() {
			last_store_blk[loc.to_uint64_wrapping()] = -1
		}

		return
	}

	if op == MOP_FIELD_SET {
		loc := la.to_int()
		if loc < last_store.length().to_int_wrapping() {
			last_store_blk[loc.to_uint64_wrapping()] = -1
		}
		return
	}

	if op == MOP_LOCAL_LOAD {
		loc := la.to_int()

		if loc < addr_taken.length().to_int_wrapping() and not addr_taken[loc] {
			sv := if last_store_blk[loc] == cur_blk { last_store[loc] } else { MIR_NONE }

			if sv != MIR_NONE and f.tys[sv.to_int()] == f.tys[i] {
				set_subst(subst, id, sv)
			} else if f.tys[i] == f.local_types[loc] {
				last_store[loc.to_uint64_wrapping()] = id
				last_store_blk[loc.to_uint64_wrapping()] = cur_blk
			}
		}

		return
	}

	if op == MOP_ICONST {
		if f.tys[i] == MIR_TY_INT { ints.add(id, f.ints[la.to_int()]) }
		return
	}

	if op == MOP_BCONST {
		bv := if la != 0 { 1 } else { 0 }
		bools.add(id, bv)
		return
	}

	if op == MOP_NEG_CHK {
		if f.tys[i] != MIR_TY_INT { return }

		v := ints.get(la)
		if v != null and v != I64_MIN { rewrite_int(f, id, -v, ints) }
		return
	}

	if op == MOP_NOT {
		v := bools.get(la)

		if v != null {
			rewrite_bool(f, id, v == 0, bools)
			return
		}

		if la != MIR_NONE and f.ops[la.to_int()] == MOP_NOT {
			inner := f.a[la.to_int()]
			if inner != MIR_NONE and f.tys[inner.to_int()] == MIR_TY_BOOL {
				set_subst(subst, id, inner)
			}
		}

		return
	}

	if op >= MOP_ADD_CHK and op <= MOP_MOD_CHK {
		if f.tys[i] == MIR_TY_INT { fold_int_op(f, id, op, la, rb, ints, subst) }
		return
	}

	if op >= MOP_CMP_EQ and op <= MOP_CMP_GE {
		fold_cmp_op(f, id, op, la, rb, ints, bools)
		return
	}

	if op == MOP_AND or op == MOP_OR {
		if f.tys[i] == MIR_TY_BOOL { fold_bool_op(f, id, op, la, rb, bools, subst) }
		return
	}

	if (
		op == MOP_IS_NOT_NULL or op == MOP_NULLABLE_UNWRAP or op == MOP_RES_IS_OK
		or op == MOP_RES_UNWRAP_OK or op == MOP_RES_UNWRAP_ERR or op == MOP_FIELD_GET
		or op == MOP_ENUM_TAG or op == MOP_ENUM_FIELD
	) {
		fold_wrapper_and_agg(f, enums, id, op, la, rb, ints, bools, subst)
	}
}

export fn collect_addr_taken(f &MirFunc) List[Bool] {
	n := f.local_types.length()
	var addr_taken = f.local_types.map(t => false)
	for p in 0..f.param_is_var.length().to_int_wrapping() {
		if f.param_is_var[p] and p < n.to_int_wrapping() {
			addr_taken[p.to_uint64_wrapping()] = true
		}
	}
	for p in 0..f.local_is_ptr.length().to_int_wrapping() {
		if f.local_is_ptr[p] and p < n.to_int_wrapping() {
			addr_taken[p.to_uint64_wrapping()] = true
		}
	}

	for b in 0..f.blocks.length().to_int_wrapping() {
		for id in f.blocks[b].insts {
			if f.ops[id.to_int()] == MOP_LOCAL_ADDR {
				loc := f.a[id.to_int()].to_int()
				if loc < n.to_int_wrapping() {
					addr_taken[loc.to_uint64_wrapping()] = true
				}
			}
		}
	}

	return addr_taken
}

export fn forward_fold(var f &MirFunc, enums &List[MirEnum]) Void {
	if f.blocks.is_empty() { return }

	addr_taken := collect_addr_taken(f)
	var subst = f.ops.map(o => MIR_NONE)
	var ints = Map[UInt32, Int]()
	var bools = Map[UInt32, Int]()
	var last_store = f.local_types.map(t => MIR_NONE)
	var last_store_blk = f.local_types.map(t => -1)

	for b in 0..f.blocks.length().to_int_wrapping() {
		for k in 0..f.blocks[b].insts.length().to_int_wrapping() {
			fold_inst(
				f, enums, f.blocks[b].insts[k], b, addr_taken, last_store,
				last_store_blk, ints, bools, subst
			)
		}

		term := f.blocks[b].term
		if term == MIR_NONE { continue }

		rewrite_inst_operands(f, term, subst)

		if f.ops[term.to_int()] == MOP_BRIF {
			cond := bools.get(f.a[term.to_int()])

			if cond != null {
				ex := f.b[term.to_int()].to_int()
				var target = f.extra[ex + 1]
				var edge = 1

				if cond != 0 {
					target = f.extra[ex]
					edge = 0
				}

				taken := edge_args_of(f, term, edge)
				f.set_edge_args(term, 0, taken)
				f.set_edge_args(term, 1, [])
				f.ops[term.to_int().to_uint64_wrapping()] = MOP_JMP
				f.a[term.to_int().to_uint64_wrapping()] = target
				f.b[term.to_int().to_uint64_wrapping()] = 0
			}
		}
	}

	// Ensure any out-of-RPO block also has all substituted operands rewritten.
	var any_subst = false

	for s in subst {
		if s != MIR_NONE {
			any_subst = true
			break
		}
	}

	if any_subst {
		for b in 0..f.blocks.length().to_int_wrapping() {
			for k in 0..f.blocks[b].insts.length().to_int_wrapping() {
				rewrite_inst_operands(f, f.blocks[b].insts[k], subst)
			}
			if f.blocks[b].term != MIR_NONE {
				rewrite_inst_operands(f, f.blocks[b].term, subst)
			}
		}
	}
}
