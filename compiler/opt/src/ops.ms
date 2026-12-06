// Shared MIR instruction operand helpers (single source of truth for all 103
// MOP_* opcodes across forward folding, DCE liveness, and call inlining).
import (
	MIR_NONE,
	MOP_CALL,
	MOP_CLOSURE,
	MOP_DROP,
	MOP_ENUM_INIT,
	MOP_FCONST,
	MOP_FIELD_SET,
	MOP_ICONST,
	MOP_IFACE_CALL,
	MOP_INDIRECT_CALL,
	MOP_LIST_CONST_VIEW,
	MOP_LOCAL_ADDR,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MOP_SCONST,
	MOP_STRUCT_INIT,
	MOP_STR_JOIN,
	MOP_STR_JOIN_GROW,
	MirFunc from "@mir/mir.ms",
	is_binary_val_op,
	is_extra_pair_val_op,
	is_extra_triple_val_op,
	is_unary_val_op,
	operands_of from "@mir/operands.ms",
)

export fn resolve_subst(subst List[UInt32], id UInt32) UInt32 {
	var cur = id
	var steps = 0

	// A chain that does not repeat a value is shorter than the table.
	while cur != MIR_NONE and cur.to_int() < subst.length() and steps < subst.length() {
		next := subst[cur.to_int()]
		if next == MIR_NONE or next == cur { break }

		cur = next
		steps += 1
	}

	return cur
}

export fn mark_live(id UInt32, var live List[Bool], var work List[UInt32]) Void {
	if id != MIR_NONE and not live[id.to_int()] {
		live[id.to_int()] = true
		work.append(id)
	}
}

export fn mark_inst_operands(
	f MirFunc,
	id UInt32,
	var live List[Bool],
	var work List[UInt32],
) Void {
	for operand in operands_of(f, id) {
		mark_live(operand, live, work)
	}
}

export fn rewrite_inst_operands(var f MirFunc, id UInt32, subst List[UInt32]) Void {
	if id == MIR_NONE { return }

	i := id.to_int()
	op := f.ops[i]

	if op == MOP_LOCAL_STORE or op == MOP_CLOSURE {
		f.b[i] = resolve_subst(subst, f.b[i])
		return
	}

	if op == MOP_FIELD_SET {
		ex := f.b[i].to_int()
		f.extra[ex + 1] = resolve_subst(subst, f.extra[ex + 1])
		return
	}

	if is_extra_triple_val_op(op) {
		f.a[i] = resolve_subst(subst, f.a[i])

		ex := f.b[i].to_int()
		for k in 0..3 { f.extra[ex + k] = resolve_subst(subst, f.extra[ex + k]) }
		return
	}

	if is_extra_pair_val_op(op) {
		f.a[i] = resolve_subst(subst, f.a[i])

		ex := f.b[i].to_int()
		f.extra[ex] = resolve_subst(subst, f.extra[ex])
		f.extra[ex + 1] = resolve_subst(subst, f.extra[ex + 1])
		return
	}

	if (
		op == MOP_CALL
		or op == MOP_STRUCT_INIT
		or op == MOP_STR_JOIN
		or op == MOP_STR_JOIN_GROW
	) {
		ex := f.b[i].to_int()
		argc := f.extra[ex].to_int()
		for k in 0..argc {
			f.extra[ex + 1 + k] = resolve_subst(subst, f.extra[ex + 1 + k])
		}
		return
	}

	if op == MOP_INDIRECT_CALL {
		f.a[i] = resolve_subst(subst, f.a[i])

		ex := f.b[i].to_int()
		argc := f.extra[ex].to_int()
		for k in 0..argc {
			f.extra[ex + 1 + k] = resolve_subst(subst, f.extra[ex + 1 + k])
		}
		return
	}

	if op == MOP_IFACE_CALL {
		f.a[i] = resolve_subst(subst, f.a[i])

		ex := f.b[i].to_int()
		argc := f.extra[ex + 2].to_int()
		for k in 0..argc {
			f.extra[ex + 3 + k] = resolve_subst(subst, f.extra[ex + 3 + k])
		}
		return
	}

	if op == MOP_ENUM_INIT {
		ex := f.b[i].to_int()
		argc := f.extra[ex + 1].to_int()
		for k in 0..argc {
			f.extra[ex + 2 + k] = resolve_subst(subst, f.extra[ex + 2 + k])
		}
		return
	}

	if is_unary_val_op(op) {
		f.a[i] = resolve_subst(subst, f.a[i])
		return
	}

	if is_binary_val_op(op) {
		f.a[i] = resolve_subst(subst, f.a[i])
		f.b[i] = resolve_subst(subst, f.b[i])
	}
}

// Replaces every operand equal to `old_id` on instruction `id` with `new_id` without
// allocating a function-wide substitution table.
export fn replace_inst_operand(var f MirFunc, id, old_id, new_id UInt32) Void {
	if id == MIR_NONE or old_id == MIR_NONE { return }

	i := id.to_int()
	op := f.ops[i]

	if op == MOP_LOCAL_STORE or op == MOP_CLOSURE {
		if f.b[i] == old_id { f.b[i] = new_id }
		return
	}

	if op == MOP_FIELD_SET {
		ex := f.b[i].to_int()
		if f.extra[ex + 1] == old_id { f.extra[ex + 1] = new_id }
		return
	}

	if is_extra_triple_val_op(op) {
		if f.a[i] == old_id { f.a[i] = new_id }

		ex := f.b[i].to_int()
		for k in 0..3 {
			if f.extra[ex + k] == old_id { f.extra[ex + k] = new_id }
		}
		return
	}

	if is_extra_pair_val_op(op) {
		if f.a[i] == old_id { f.a[i] = new_id }

		ex := f.b[i].to_int()
		if f.extra[ex] == old_id { f.extra[ex] = new_id }
		if f.extra[ex + 1] == old_id { f.extra[ex + 1] = new_id }
		return
	}

	if (
		op == MOP_CALL
		or op == MOP_STRUCT_INIT
		or op == MOP_STR_JOIN
		or op == MOP_STR_JOIN_GROW
	) {
		ex := f.b[i].to_int()
		argc := f.extra[ex].to_int()
		for k in 0..argc {
			if f.extra[ex + 1 + k] == old_id { f.extra[ex + 1 + k] = new_id }
		}
		return
	}

	if op == MOP_INDIRECT_CALL {
		if f.a[i] == old_id { f.a[i] = new_id }

		ex := f.b[i].to_int()
		argc := f.extra[ex].to_int()
		for k in 0..argc {
			if f.extra[ex + 1 + k] == old_id { f.extra[ex + 1 + k] = new_id }
		}
		return
	}

	if op == MOP_IFACE_CALL {
		if f.a[i] == old_id { f.a[i] = new_id }

		ex := f.b[i].to_int()
		argc := f.extra[ex + 2].to_int()
		for k in 0..argc {
			if f.extra[ex + 3 + k] == old_id { f.extra[ex + 3 + k] = new_id }
		}
		return
	}

	if op == MOP_ENUM_INIT {
		ex := f.b[i].to_int()
		argc := f.extra[ex + 1].to_int()
		for k in 0..argc {
			if f.extra[ex + 2 + k] == old_id { f.extra[ex + 2 + k] = new_id }
		}
		return
	}

	if is_unary_val_op(op) {
		if f.a[i] == old_id { f.a[i] = new_id }
		return
	}

	if is_binary_val_op(op) {
		if f.a[i] == old_id { f.a[i] = new_id }
		if f.b[i] == old_id { f.b[i] = new_id }
	}
}

fn remap_val(inst_map List[UInt32], id UInt32) UInt32 {
	if id == MIR_NONE { return MIR_NONE }
	return inst_map[id.to_int()]
}

export fn clone_inst_into(
	var dst MirFunc,
	dst_id UInt32,
	src MirFunc,
	src_id UInt32,
	inst_map,
	local_map List[UInt32],
) Void {
	si := src_id.to_int()
	di := dst_id.to_int()
	op := src.ops[si]
	la := src.a[si]
	rb := src.b[si]
	dst.ops[di] = op
	dst.tys[di] = src.tys[si]
	dst.spans[di] = src.spans[si].clone()

	if op == MOP_ICONST {
		idx := dst.add_int(src.ints[la.to_int()])
		dst.a[di] = idx
		dst.b[di] = 0
		return
	}

	if op == MOP_LIST_CONST_VIEW {
		idx := dst.add_list_const(src.list_consts[la.to_int()].clone())
		dst.a[di] = idx
		dst.b[di] = 0
		return
	}

	if op == MOP_SCONST or op == MOP_FCONST {
		idx := dst.add_string(src.strings[la.to_int()].clone())
		dst.a[di] = idx
		dst.b[di] = 0
		return
	}

	if op == MOP_LOCAL_LOAD or op == MOP_LOCAL_ADDR {
		dst.a[di] = local_map[la.to_int()]
		dst.b[di] = 0
		return
	}

	if op == MOP_DROP {
		dst.a[di] = local_map[la.to_int()]
		dst.b[di] = if rb == MIR_NONE { MIR_NONE } else { local_map[rb.to_int()] }
		return
	}

	if op == MOP_LOCAL_STORE {
		dst.a[di] = local_map[la.to_int()]
		dst.b[di] = remap_val(inst_map, rb)
		return
	}

	if op == MOP_FIELD_SET {
		ex := rb.to_int()
		nex := dst.push_extra(src.extra[ex])
		dst.push_extra(remap_val(inst_map, src.extra[ex + 1]))
		dst.a[di] = local_map[la.to_int()]
		dst.b[di] = nex
		return
	}

	if op == MOP_CLOSURE {
		dst.a[di] = la
		dst.b[di] = remap_val(inst_map, rb)
		return
	}

	if is_extra_triple_val_op(op) {
		ex := rb.to_int()
		nex := dst.push_extra(remap_val(inst_map, src.extra[ex]))
		dst.push_extra(remap_val(inst_map, src.extra[ex + 1]))
		dst.push_extra(remap_val(inst_map, src.extra[ex + 2]))
		dst.a[di] = remap_val(inst_map, la)
		dst.b[di] = nex
		return
	}

	if is_extra_pair_val_op(op) {
		ex := rb.to_int()
		nex := dst.push_extra(remap_val(inst_map, src.extra[ex]))
		dst.push_extra(remap_val(inst_map, src.extra[ex + 1]))
		dst.a[di] = remap_val(inst_map, la)
		dst.b[di] = nex
		return
	}

	if (
		op == MOP_CALL
		or op == MOP_STRUCT_INIT
		or op == MOP_STR_JOIN
		or op == MOP_STR_JOIN_GROW
	) {
		ex := rb.to_int()
		argc := src.extra[ex]
		nex := dst.push_extra(argc)
		for k in 0..argc.to_int() {
			dst.push_extra(remap_val(inst_map, src.extra[ex + 1 + k]))
		}
		dst.a[di] = la
		dst.b[di] = nex
		return
	}

	if op == MOP_INDIRECT_CALL {
		ex := rb.to_int()
		argc := src.extra[ex]
		nex := dst.push_extra(argc)
		for k in 0..argc.to_int() {
			dst.push_extra(remap_val(inst_map, src.extra[ex + 1 + k]))
		}
		dst.a[di] = remap_val(inst_map, la)
		dst.b[di] = nex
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
		dst.a[di] = remap_val(inst_map, la)
		dst.b[di] = nex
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
		dst.a[di] = la
		dst.b[di] = nex
		return
	}

	if is_unary_val_op(op) {
		dst.a[di] = remap_val(inst_map, la)
		dst.b[di] = rb
		return
	}

	if is_binary_val_op(op) {
		dst.a[di] = remap_val(inst_map, la)
		dst.b[di] = remap_val(inst_map, rb)
		return
	}

	// Remaining zero-operand ops (MOP_BCONST, MOP_NULL, MOP_LIST_NEW, MOP_MAP_NEW,
	// MOP_JMP).
	dst.a[di] = la
	dst.b[di] = rb
}
