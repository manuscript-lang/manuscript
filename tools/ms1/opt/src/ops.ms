// Shared MIR instruction operand helpers (kept in 1-to-1 parity with
// `tools/ms1/mir/src/operands.ms` across forward folding, DCE liveness,
// use counting, and call inlining).
import (
	MIR_NONE,
	MOP_BRIF,
	MOP_CALL,
	MOP_CLOSURE,
	MOP_DROP,
	MOP_ENUM_INIT,
	MOP_FCONST,
	MOP_FIELD_SET,
	MOP_ICONST,
	MOP_IFACE_CALL,
	MOP_INDIRECT_CALL,
	MOP_JMP,
	MOP_LIST_CONST_VIEW,
	MOP_LOCAL_ADDR,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MOP_PRINT_STR,
	MOP_SCONST,
	MOP_STRUCT_INIT,
	MOP_STR_JOIN,
	MOP_STR_JOIN_GROW,
	MirFunc,
	edge_args_of from "@mir/mir.ms",
	is_binary_val_op,
	is_extra_pair_val_op,
	is_extra_triple_val_op,
	is_unary_val_op from "@mir/operands.ms",
)

export fn resolve_subst(subst &List[UInt32], id UInt32) UInt32 {
	var cur = id
	var steps = 0

	// A chain that does not repeat a value is shorter than the table.
	while (
		cur != MIR_NONE and cur.to_int() < subst.length().to_int_wrapping()
		and steps < subst.length().to_int_wrapping()
	) {
		next := subst[cur.to_int()]
		if next == MIR_NONE or next == cur { break }

		cur = next
		steps += 1
	}

	return cur
}

export fn mark_live(id UInt32, var live &List[Bool], var work &List[UInt32]) Void {
	if id != MIR_NONE and not live[id.to_int()] {
		live[id.to_int().to_uint64_wrapping()] = true
		work.append(id)
	}
}

// Marks every value operand of `id` live directly without allocating a temporary list.
export fn mark_inst_operands(
	f &MirFunc, id UInt32, var live &List[Bool], var work &List[UInt32]
) Void {
	if id == MIR_NONE { return }

	i := id.to_int()
	op := f.ops[i]
	la := f.a[i]
	rb := f.b[i]
	if op == MOP_JMP or op == MOP_BRIF {
		for edge in 0..2 {
			for v in edge_args_of(f, id, edge) { mark_live(v, live, work) }
		}
	}

	if op == MOP_LOCAL_STORE or op == MOP_CLOSURE {
		mark_live(rb, live, work)
		return
	}

	if op == MOP_FIELD_SET {
		mark_live(f.extra[rb.to_int() + 1], live, work)
		return
	}

	if is_extra_pair_val_op(op) {
		ex := rb.to_int()
		mark_live(la, live, work)
		mark_live(f.extra[ex], live, work)
		mark_live(f.extra[ex + 1], live, work)
		return
	}

	if is_extra_triple_val_op(op) {
		ex := rb.to_int()
		mark_live(la, live, work)
		mark_live(f.extra[ex], live, work)
		mark_live(f.extra[ex + 1], live, work)
		mark_live(f.extra[ex + 2], live, work)
		return
	}

	if (
		op == MOP_CALL or op == MOP_STRUCT_INIT or op == MOP_STR_JOIN
		or op == MOP_STR_JOIN_GROW
	) {
		ex := rb.to_int()
		argc := f.extra[ex].to_int()
		for k in 0..argc {
			mark_live(f.extra[ex + 1 + k], live, work)
		}
		return
	}

	if op == MOP_INDIRECT_CALL {
		mark_live(la, live, work)

		ex := rb.to_int()
		argc := f.extra[ex].to_int()
		for k in 0..argc {
			mark_live(f.extra[ex + 1 + k], live, work)
		}
		return
	}

	if op == MOP_IFACE_CALL {
		mark_live(la, live, work)

		ex := rb.to_int()
		argc := f.extra[ex + 2].to_int()
		for k in 0..argc {
			mark_live(f.extra[ex + 3 + k], live, work)
		}
		return
	}

	if op == MOP_ENUM_INIT {
		ex := rb.to_int()
		argc := f.extra[ex + 1].to_int()
		for k in 0..argc {
			mark_live(f.extra[ex + 2 + k], live, work)
		}
		return
	}

	if is_unary_val_op(op) {
		mark_live(la, live, work)
		if op == MOP_PRINT_STR and rb != 0 { mark_live(rb, live, work) }
		return
	}

	if is_binary_val_op(op) {
		mark_live(la, live, work)
		mark_live(rb, live, work)
	}
}

fn bump_use(id UInt32, var uses &List[Int]) Void {
	if id != MIR_NONE { uses[id.to_int().to_uint64_wrapping()] = uses[id.to_int()] + 1 }
}

// Increments `uses[op]` for every value operand of `id` without allocating.
export fn count_inst_uses(f &MirFunc, id UInt32, var uses &List[Int]) Void {
	if id == MIR_NONE { return }

	i := id.to_int()
	op := f.ops[i]
	la := f.a[i]
	rb := f.b[i]
	if op == MOP_JMP or op == MOP_BRIF {
		for edge in 0..2 {
			for v in edge_args_of(f, id, edge) { bump_use(v, uses) }
		}
	}

	if op == MOP_LOCAL_STORE or op == MOP_CLOSURE {
		bump_use(rb, uses)
		return
	}

	if op == MOP_FIELD_SET {
		bump_use(f.extra[rb.to_int() + 1], uses)
		return
	}

	if is_extra_pair_val_op(op) {
		ex := rb.to_int()
		bump_use(la, uses)
		bump_use(f.extra[ex], uses)
		bump_use(f.extra[ex + 1], uses)
		return
	}

	if is_extra_triple_val_op(op) {
		ex := rb.to_int()
		bump_use(la, uses)
		bump_use(f.extra[ex], uses)
		bump_use(f.extra[ex + 1], uses)
		bump_use(f.extra[ex + 2], uses)
		return
	}

	if (
		op == MOP_CALL or op == MOP_STRUCT_INIT or op == MOP_STR_JOIN
		or op == MOP_STR_JOIN_GROW
	) {
		ex := rb.to_int()
		argc := f.extra[ex].to_int()
		for k in 0..argc {
			bump_use(f.extra[ex + 1 + k], uses)
		}
		return
	}

	if op == MOP_INDIRECT_CALL {
		bump_use(la, uses)

		ex := rb.to_int()
		argc := f.extra[ex].to_int()
		for k in 0..argc {
			bump_use(f.extra[ex + 1 + k], uses)
		}
		return
	}

	if op == MOP_IFACE_CALL {
		bump_use(la, uses)

		ex := rb.to_int()
		argc := f.extra[ex + 2].to_int()
		for k in 0..argc {
			bump_use(f.extra[ex + 3 + k], uses)
		}
		return
	}

	if op == MOP_ENUM_INIT {
		ex := rb.to_int()
		argc := f.extra[ex + 1].to_int()
		for k in 0..argc {
			bump_use(f.extra[ex + 2 + k], uses)
		}
		return
	}

	if is_unary_val_op(op) {
		bump_use(la, uses)
		if op == MOP_PRINT_STR and rb != 0 { bump_use(rb, uses) }
		return
	}

	if is_binary_val_op(op) {
		bump_use(la, uses)
		bump_use(rb, uses)
	}
}

export fn rewrite_inst_operands(var f &MirFunc, id UInt32, subst &List[UInt32]) Void {
	if id == MIR_NONE { return }

	i := id.to_int()
	op := f.ops[i]

	if op == MOP_JMP or op == MOP_BRIF {
		for edge in 0..2 {
			args := edge_args_of(f, id, edge)
			if args.is_empty() { continue }

			f.set_edge_args(id, edge, args.map(v => resolve_subst(subst, v)))
		}
	}

	if op == MOP_LOCAL_STORE or op == MOP_CLOSURE {
		f.b[i.to_uint64_wrapping()] = resolve_subst(subst, f.b[i])
		return
	}

	if op == MOP_FIELD_SET {
		ex := f.b[i].to_int()
		f.extra[(ex + 1).to_uint64_wrapping()] = resolve_subst(subst, f.extra[ex + 1])
		return
	}

	if is_extra_triple_val_op(op) {
		f.a[i.to_uint64_wrapping()] = resolve_subst(subst, f.a[i])

		ex := f.b[i].to_int()
		for k in 0..3 {
			f.extra[(ex + k).to_uint64_wrapping()] = resolve_subst(
				subst, f.extra[ex + k]
			)
		}
		return
	}

	if is_extra_pair_val_op(op) {
		f.a[i.to_uint64_wrapping()] = resolve_subst(subst, f.a[i])

		ex := f.b[i].to_int()
		f.extra[ex.to_uint64_wrapping()] = resolve_subst(subst, f.extra[ex])
		f.extra[(ex + 1).to_uint64_wrapping()] = resolve_subst(subst, f.extra[ex + 1])
		return
	}

	if (
		op == MOP_CALL or op == MOP_STRUCT_INIT or op == MOP_STR_JOIN
		or op == MOP_STR_JOIN_GROW
	) {
		ex := f.b[i].to_int()
		argc := f.extra[ex].to_int()
		for k in 0..argc {
			f.extra[(ex + 1 + k).to_uint64_wrapping()] = resolve_subst(
				subst, f.extra[ex + 1 + k]
			)
		}
		return
	}

	if op == MOP_INDIRECT_CALL {
		f.a[i.to_uint64_wrapping()] = resolve_subst(subst, f.a[i])

		ex := f.b[i].to_int()
		argc := f.extra[ex].to_int()
		for k in 0..argc {
			f.extra[(ex + 1 + k).to_uint64_wrapping()] = resolve_subst(
				subst, f.extra[ex + 1 + k]
			)
		}
		return
	}

	if op == MOP_IFACE_CALL {
		f.a[i.to_uint64_wrapping()] = resolve_subst(subst, f.a[i])

		ex := f.b[i].to_int()
		argc := f.extra[ex + 2].to_int()
		for k in 0..argc {
			f.extra[(ex + 3 + k).to_uint64_wrapping()] = resolve_subst(
				subst, f.extra[ex + 3 + k]
			)
		}
		return
	}

	if op == MOP_ENUM_INIT {
		ex := f.b[i].to_int()
		argc := f.extra[ex + 1].to_int()
		for k in 0..argc {
			f.extra[(ex + 2 + k).to_uint64_wrapping()] = resolve_subst(
				subst, f.extra[ex + 2 + k]
			)
		}
		return
	}

	if is_unary_val_op(op) {
		f.a[i.to_uint64_wrapping()] = resolve_subst(subst, f.a[i])
		if op == MOP_PRINT_STR and f.b[i] != 0 {
			f.b[i.to_uint64_wrapping()] = resolve_subst(subst, f.b[i])
		}
		return
	}

	if is_binary_val_op(op) {
		f.a[i.to_uint64_wrapping()] = resolve_subst(subst, f.a[i])
		f.b[i.to_uint64_wrapping()] = resolve_subst(subst, f.b[i])
	}
}

// Rewrites every operand in the function through `subst`.
export fn substitute_operands(var f &MirFunc, subst &List[UInt32]) Void {
	for b in 0..f.blocks.length().to_int_wrapping() {
		for id in f.blocks[b].insts.clone() {
			rewrite_inst_operands(f, id, subst)
		}
		rewrite_inst_operands(f, f.blocks[b].term, subst)
	}
}

fn remap_val(inst_map &List[UInt32], id UInt32) UInt32 {
	if id == MIR_NONE { return MIR_NONE }
	return inst_map[id.to_int()]
}

export fn clone_inst_into(
	var dst &MirFunc, dst_id UInt32, src &MirFunc, src_id UInt32, inst_map,
	local_map &List[UInt32]
) Void {
	si := src_id.to_int()
	di := dst_id.to_int()
	op := src.ops[si]
	la := src.a[si]
	rb := src.b[si]
	dst.ops[di.to_uint64_wrapping()] = op
	dst.tys[di.to_uint64_wrapping()] = src.tys[si]
	dst.spans[di.to_uint64_wrapping()] = src.spans[si].clone()

	if op == MOP_ICONST {
		idx := dst.add_int(src.ints[la.to_int()])
		dst.a[di.to_uint64_wrapping()] = idx
		dst.b[di.to_uint64_wrapping()] = 0
		return
	}

	if op == MOP_LIST_CONST_VIEW {
		idx := dst.add_list_const(src.list_consts[la.to_int()].clone())
		dst.a[di.to_uint64_wrapping()] = idx
		dst.b[di.to_uint64_wrapping()] = 0
		return
	}

	if op == MOP_SCONST or op == MOP_FCONST {
		idx := dst.add_string(src.strings[la.to_int()].clone())
		dst.a[di.to_uint64_wrapping()] = idx
		dst.b[di.to_uint64_wrapping()] = 0
		return
	}

	if op == MOP_LOCAL_LOAD or op == MOP_LOCAL_ADDR {
		dst.a[di.to_uint64_wrapping()] = local_map[la.to_int()]
		dst.b[di.to_uint64_wrapping()] = 0
		return
	}

	if op == MOP_DROP {
		dst.a[di.to_uint64_wrapping()] = local_map[la.to_int()]
		dst.b[di.to_uint64_wrapping()] = (
			if rb == MIR_NONE { MIR_NONE } else { local_map[rb.to_int()] }
		)
		return
	}

	if op == MOP_LOCAL_STORE {
		dst.a[di.to_uint64_wrapping()] = local_map[la.to_int()]
		dst.b[di.to_uint64_wrapping()] = remap_val(inst_map, rb)
		return
	}

	if op == MOP_FIELD_SET {
		ex := rb.to_int()
		nex := dst.push_extra(src.extra[ex])
		dst.push_extra(remap_val(inst_map, src.extra[ex + 1]))
		dst.a[di.to_uint64_wrapping()] = local_map[la.to_int()]
		dst.b[di.to_uint64_wrapping()] = nex
		return
	}

	if op == MOP_CLOSURE {
		dst.a[di.to_uint64_wrapping()] = la
		dst.b[di.to_uint64_wrapping()] = remap_val(inst_map, rb)
		return
	}

	if is_extra_triple_val_op(op) {
		ex := rb.to_int()
		nex := dst.push_extra(remap_val(inst_map, src.extra[ex]))
		dst.push_extra(remap_val(inst_map, src.extra[ex + 1]))
		dst.push_extra(remap_val(inst_map, src.extra[ex + 2]))
		dst.a[di.to_uint64_wrapping()] = remap_val(inst_map, la)
		dst.b[di.to_uint64_wrapping()] = nex
		return
	}

	if is_extra_pair_val_op(op) {
		ex := rb.to_int()
		nex := dst.push_extra(remap_val(inst_map, src.extra[ex]))
		dst.push_extra(remap_val(inst_map, src.extra[ex + 1]))
		dst.a[di.to_uint64_wrapping()] = remap_val(inst_map, la)
		dst.b[di.to_uint64_wrapping()] = nex
		return
	}

	if (
		op == MOP_CALL or op == MOP_STRUCT_INIT or op == MOP_STR_JOIN
		or op == MOP_STR_JOIN_GROW
	) {
		ex := rb.to_int()
		argc := src.extra[ex]
		nex := dst.push_extra(argc)
		for k in 0..argc.to_int() {
			dst.push_extra(remap_val(inst_map, src.extra[ex + 1 + k]))
		}
		dst.a[di.to_uint64_wrapping()] = la
		dst.b[di.to_uint64_wrapping()] = nex
		return
	}

	if op == MOP_INDIRECT_CALL {
		ex := rb.to_int()
		argc := src.extra[ex]
		nex := dst.push_extra(argc)
		for k in 0..argc.to_int() {
			dst.push_extra(remap_val(inst_map, src.extra[ex + 1 + k]))
		}
		dst.a[di.to_uint64_wrapping()] = remap_val(inst_map, la)
		dst.b[di.to_uint64_wrapping()] = nex
		return
	}

	if op == MOP_IFACE_CALL {
		ex := rb.to_int()
		argc := src.extra[ex + 2]
		nex := dst.push_extra(src.extra[ex])
		dst.push_extra(src.extra[ex + 1])
		dst.push_extra(argc)
		for k in 0..argc.to_int() {
			dst.push_extra(remap_val(inst_map, src.extra[ex + 3 + k]))
		}
		dst.a[di.to_uint64_wrapping()] = remap_val(inst_map, la)
		dst.b[di.to_uint64_wrapping()] = nex
		return
	}

	if op == MOP_ENUM_INIT {
		ex := rb.to_int()
		argc := src.extra[ex + 1]
		nex := dst.push_extra(src.extra[ex])
		dst.push_extra(argc)
		for k in 0..argc.to_int() {
			dst.push_extra(remap_val(inst_map, src.extra[ex + 2 + k]))
		}
		dst.a[di.to_uint64_wrapping()] = la
		dst.b[di.to_uint64_wrapping()] = nex
		return
	}

	if is_unary_val_op(op) {
		dst.a[di.to_uint64_wrapping()] = remap_val(inst_map, la)
		dst.b[di.to_uint64_wrapping()] = (
			if op == MOP_PRINT_STR and rb != 0 { remap_val(inst_map, rb) } else { rb }
		)
		return
	}

	if is_binary_val_op(op) {
		dst.a[di.to_uint64_wrapping()] = remap_val(inst_map, la)
		dst.b[di.to_uint64_wrapping()] = remap_val(inst_map, rb)
		return
	}

	// Remaining zero-operand ops (MOP_BCONST, MOP_NULL, MOP_LIST_NEW, MOP_MAP_NEW,
	// MOP_JMP).
	dst.a[di.to_uint64_wrapping()] = la
	dst.b[di.to_uint64_wrapping()] = rb
}
