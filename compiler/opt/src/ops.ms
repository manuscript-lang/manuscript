// Shared MIR instruction operand helpers (single source of truth for all 103
// MOP_* opcodes across forward folding, DCE liveness, and call inlining).
import (
	MIR_NONE,
	MOP_ADD_CHK,
	MOP_AND,
	MOP_BRIF,
	MOP_BYTES_DECODE_UTF8,
	MOP_BYTES_INDEX_OF_BYTE,
	MOP_BYTES_VIEW,
	MOP_CALL,
	MOP_CAST,
	MOP_CLOSURE,
	MOP_CMP_EQ,
	MOP_CMP_GE,
	MOP_DROP,
	MOP_ENUM_FIELD,
	MOP_ENUM_INIT,
	MOP_ENUM_TAG,
	MOP_FCONST,
	MOP_FIELD_ADDR,
	MOP_FIELD_GET,
	MOP_FIELD_SET,
	MOP_FLOAT_TO_STR,
	MOP_ICONST,
	MOP_IFACE_BOX,
	MOP_IFACE_CALL,
	MOP_INDIRECT_CALL,
	MOP_INT_TO_STR,
	MOP_INT_TO_U32,
	MOP_IS_NOT_NULL,
	MOP_LIST_APPEND,
	MOP_LIST_CLEAR,
	MOP_LIST_CLONE,
	MOP_LIST_ELEM_ADDR,
	MOP_LIST_EXTEND,
	MOP_LIST_GET,
	MOP_LIST_INSERT,
	MOP_LIST_JOIN,
	MOP_LIST_LEN,
	MOP_LIST_POP,
	MOP_LIST_REMOVE,
	MOP_LIST_REPEAT,
	MOP_LIST_SET,
	MOP_LIST_SORT,
	MOP_LOCAL_ADDR,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MOP_MAP_CLEAR,
	MOP_MAP_CLONE,
	MOP_MAP_CONTAINS,
	MOP_MAP_GET,
	MOP_MAP_KEYS,
	MOP_MAP_LEN,
	MOP_MAP_REMOVE,
	MOP_MAP_SET,
	MOP_MAP_VALUES,
	MOP_MOD_CHK,
	MOP_NEG_CHK,
	MOP_NOT,
	MOP_NULLABLE_UNWRAP,
	MOP_NULLABLE_WRAP,
	MOP_OR,
	MOP_PRINT_INT,
	MOP_PRINT_STR,
	MOP_PROMISE_WAIT,
	MOP_PTR_STORE,
	MOP_RES_ERR,
	MOP_RES_IS_OK,
	MOP_RES_OK,
	MOP_RES_UNWRAP_ERR,
	MOP_RES_UNWRAP_OK,
	MOP_RET,
	MOP_SCONST,
	MOP_STRUCT_INIT,
	MOP_STR_CLONE,
	MOP_STR_CONCAT,
	MOP_STR_CONTAINS,
	MOP_STR_ENDS_WITH,
	MOP_STR_EQ,
	MOP_STR_INDEX_OF,
	MOP_STR_IS_EMPTY,
	MOP_STR_LAST_INDEX_OF,
	MOP_STR_LEN,
	MOP_STR_LINES,
	MOP_STR_LOWER,
	MOP_STR_PARSE_INT,
	MOP_STR_REPEAT,
	MOP_STR_REPLACE,
	MOP_STR_SCALAR_AT,
	MOP_STR_SCALAR_LEN,
	MOP_STR_SLICE,
	MOP_STR_SPLIT,
	MOP_STR_STARTS_WITH,
	MOP_STR_TRIM,
	MOP_STR_VIEW_BYTES,
	MirFunc from "@mir/mir.ms",
	is_binary_val_op,
	is_extra_pair_val_op,
	is_unary_val_op,
	operands_of from "@mir/operands.ms",
)

export fn resolve_subst(subst List[UInt32], id UInt32) UInt32 {
	var cur = id
	var steps = 0

	while cur != MIR_NONE and cur.to_int() < subst.length() and steps < 64 {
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

	if is_extra_pair_val_op(op) {
		f.a[i] = resolve_subst(subst, f.a[i])

		ex := f.b[i].to_int()
		f.extra[ex] = resolve_subst(subst, f.extra[ex])
		f.extra[ex + 1] = resolve_subst(subst, f.extra[ex + 1])
		return
	}

	if op == MOP_CALL or op == MOP_STRUCT_INIT {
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

fn remap_val(inst_map List[UInt32], id UInt32) UInt32 {
	if id == MIR_NONE { return MIR_NONE }
	return inst_map[id.to_int()]
}

export fn clone_inst_into(
	var dst MirFunc,
	dst_id UInt32,
	src MirFunc,
	src_id UInt32,
	inst_map List[UInt32],
	local_base UInt32,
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

	if op == MOP_SCONST or op == MOP_FCONST {
		idx := dst.add_string(src.strings[la.to_int()].clone())
		dst.a[di] = idx
		dst.b[di] = 0
		return
	}

	if op == MOP_LOCAL_LOAD or op == MOP_LOCAL_ADDR {
		dst.a[di] = la + local_base
		dst.b[di] = 0
		return
	}

	if op == MOP_LOCAL_STORE {
		dst.a[di] = la + local_base
		dst.b[di] = remap_val(inst_map, rb)
		return
	}

	if op == MOP_FIELD_SET {
		ex := rb.to_int()
		nex := dst.push_extra(src.extra[ex])
		dst.push_extra(remap_val(inst_map, src.extra[ex + 1]))
		dst.a[di] = la + local_base
		dst.b[di] = nex
		return
	}

	if op == MOP_CLOSURE {
		dst.a[di] = la
		dst.b[di] = remap_val(inst_map, rb)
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

	if op == MOP_CALL or op == MOP_STRUCT_INIT {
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
