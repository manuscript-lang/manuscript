// Shared MIR instruction operand helpers (single source of truth for all MOP_*
// opcodes across forward folding, DCE liveness, call inlining and drop placement).
import (
	MIR_NONE,
	MOP_ADD,
	MOP_ADD_CHK,
	MOP_AND,
	MOP_BOX_COPY_DEEP,
	MOP_BOX_COPY_SHALLOW,
	MOP_BOX_FREE,
	MOP_BRIF,
	MOP_BYTES_DECODE_UTF8,
	MOP_BYTES_INDEX_OF_BYTE,
	MOP_BYTES_VIEW,
	MOP_CALL,
	MOP_CAST,
	MOP_CLOSURE,
	MOP_CLOSURE_BORROW,
	MOP_CLOSURE_SLOT_DROP,
	MOP_CMP_EQ,
	MOP_CMP_GE,
	MOP_C_DATA_PTR,
	MOP_C_LOAD,
	MOP_C_STORE,
	MOP_ENUM_FIELD,
	MOP_ENUM_INIT,
	MOP_ENUM_TAG,
	MOP_ENV_CLONE,
	MOP_ENV_PAYLOAD,
	MOP_FIELD_ADDR,
	MOP_FIELD_GET,
	MOP_FIELD_SET,
	MOP_FLOAT_TO_STR,
	MOP_IFACE_BORROW,
	MOP_IFACE_BOX,
	MOP_IFACE_CALL,
	MOP_IFACE_IS,
	MOP_IFACE_OWN,
	MOP_IFACE_SLOT_COPY,
	MOP_IFACE_SLOT_DROP,
	MOP_IFACE_TO_STRING,
	MOP_IFACE_UNBOX,
	MOP_INDIRECT_CALL,
	MOP_INT_TO_STR,
	MOP_INT_TO_U32,
	MOP_IS_NOT_NULL,
	MOP_JMP,
	MOP_LIST_APPEND,
	MOP_LIST_CLEAR,
	MOP_LIST_CLONE,
	MOP_LIST_ELEM_ADDR,
	MOP_LIST_EXTEND,
	MOP_LIST_FREE_RAW,
	MOP_LIST_GET,
	MOP_LIST_INSERT,
	MOP_LIST_JOIN,
	MOP_LIST_LEN,
	MOP_LIST_NEW_CAP,
	MOP_LIST_POP,
	MOP_LIST_REMOVE,
	MOP_LIST_REPEAT,
	MOP_LIST_SET,
	MOP_LIST_SORT,
	MOP_LIST_SORT_CMP,
	MOP_LIST_SPLICE,
	MOP_LOCAL_STORE,
	MOP_MAP_CLEAR,
	MOP_MAP_CLONE,
	MOP_MAP_CONTAINS,
	MOP_MAP_ELEM_ADDR,
	MOP_MAP_GET,
	MOP_MAP_KEYS,
	MOP_MAP_LEN,
	MOP_MAP_REMOVE,
	MOP_MAP_SET,
	MOP_MAP_UPDATE,
	MOP_MAP_VALUES,
	MOP_MOD_CHK,
	MOP_MUL,
	MOP_NEG_CHK,
	MOP_NOT,
	MOP_NULLABLE_UNWRAP,
	MOP_NULLABLE_WRAP,
	MOP_OR,
	MOP_PRINT_INT,
	MOP_PRINT_STR,
	MOP_PROMISE_WAIT,
	MOP_PTR_LOAD,
	MOP_PTR_STORE,
	MOP_RES_ERR,
	MOP_RES_IS_OK,
	MOP_RES_OK,
	MOP_RES_UNWRAP_ERR,
	MOP_RES_UNWRAP_OK,
	MOP_RET,
	MOP_STRUCT_INIT,
	MOP_STR_APPEND,
	MOP_STR_CLONE,
	MOP_STR_CONCAT,
	MOP_STR_CONTAINS,
	MOP_STR_ENDS_WITH,
	MOP_STR_EQ,
	MOP_STR_INDEX_OF,
	MOP_STR_IS_EMPTY,
	MOP_STR_JOIN,
	MOP_STR_JOIN_GROW,
	MOP_STR_LAST_INDEX_OF,
	MOP_STR_LEN,
	MOP_STR_LINES,
	MOP_STR_LINE_AT,
	MOP_STR_LOWER,
	MOP_STR_PARSE_INT,
	MOP_STR_REPEAT,
	MOP_STR_REPLACE,
	MOP_STR_SCALAR_AT,
	MOP_STR_SCALAR_LEN,
	MOP_STR_SCALAR_TEXT,
	MOP_STR_SLICE,
	MOP_STR_SPLIT,
	MOP_STR_SPLIT_AT,
	MOP_STR_SPLIT_FRAME,
	MOP_STR_STARTS_WITH,
	MOP_STR_TRIM,
	MOP_STR_VIEW,
	MOP_STR_VIEW_BYTES,
	MOP_SUB,
	MOP_TASK_GROW,
	MOP_VALUE_COPY,
	MirFunc,
	edge_args_of,
	is_scalar_binop,
	is_scalar_unop
) from "./mir.ms"

export fn is_unary_val_op(op UInt8) Bool {
	return (
		is_scalar_unop(op)
		or op == MOP_NEG_CHK
		or op == MOP_NOT
		or op == MOP_RET
		or op == MOP_BRIF
		or op == MOP_PRINT_STR
		or op == MOP_PRINT_INT
		or op == MOP_TASK_GROW
		or op == MOP_FIELD_GET
		or op == MOP_FIELD_ADDR
		or op == MOP_CAST
		or op == MOP_NULLABLE_WRAP
		or op == MOP_IS_NOT_NULL
		or op == MOP_NULLABLE_UNWRAP
		or op == MOP_ENUM_TAG
		or op == MOP_ENUM_FIELD
		or op == MOP_RES_OK
		or op == MOP_RES_ERR
		or op == MOP_RES_IS_OK
		or op == MOP_RES_UNWRAP_OK
		or op == MOP_RES_UNWRAP_ERR
		or op == MOP_STR_LEN
		or op == MOP_STR_IS_EMPTY
		or op == MOP_STR_CLONE
		or op == MOP_INT_TO_STR
		or op == MOP_INT_TO_U32
		or op == MOP_LIST_LEN
		or op == MOP_LIST_NEW_CAP
		or op == MOP_LIST_CLEAR
		or op == MOP_LIST_POP
		or op == MOP_STR_VIEW_BYTES
		or op == MOP_STR_TRIM
		or op == MOP_LIST_CLONE
		or op == MOP_VALUE_COPY
		or op == MOP_MAP_LEN
		or op == MOP_MAP_CLEAR
		or op == MOP_MAP_CLONE
		or op == MOP_MAP_KEYS
		or op == MOP_MAP_VALUES
		or op == MOP_BYTES_DECODE_UTF8
		or op == MOP_STR_PARSE_INT
		or op == MOP_STR_LINES
		or op == MOP_PROMISE_WAIT
		or op == MOP_LIST_SORT
		or op == MOP_STR_SCALAR_LEN
		or op == MOP_STR_LOWER
		or op == MOP_IFACE_BOX
		or op == MOP_IFACE_BORROW
		or op == MOP_IFACE_OWN
		or op == MOP_IFACE_IS
		or op == MOP_IFACE_UNBOX
		or op == MOP_IFACE_TO_STRING
		or op == MOP_IFACE_SLOT_DROP
		or op == MOP_CLOSURE_BORROW
		or op == MOP_CLOSURE_SLOT_DROP
		or op == MOP_BOX_FREE
		or op == MOP_LIST_FREE_RAW
		or op == MOP_BOX_COPY_DEEP
		or op == MOP_BOX_COPY_SHALLOW
		or op == MOP_ENV_CLONE
		or op == MOP_ENV_PAYLOAD
		or op == MOP_FLOAT_TO_STR
		or op == MOP_C_LOAD
		or op == MOP_C_DATA_PTR
		or op == MOP_PTR_LOAD
	)
}

export fn is_binary_val_op(op UInt8) Bool {
	return (
		is_scalar_binop(op)
		or (op >= MOP_ADD_CHK and op <= MOP_MOD_CHK)
		or op == MOP_ADD
		or op == MOP_SUB
		or op == MOP_MUL
		or (op >= MOP_CMP_EQ and op <= MOP_CMP_GE)
		or op == MOP_AND
		or op == MOP_OR
		or op == MOP_STR_CONCAT
		or op == MOP_STR_APPEND
		or op == MOP_STR_EQ
		or op == MOP_STR_CONTAINS
		or op == MOP_STR_STARTS_WITH
		or op == MOP_STR_ENDS_WITH
		or op == MOP_STR_SCALAR_TEXT
		or op == MOP_STR_SPLIT
		or op == MOP_STR_SPLIT_FRAME
		or op == MOP_STR_LAST_INDEX_OF
		or op == MOP_STR_REPEAT
		or op == MOP_STR_INDEX_OF
		or op == MOP_LIST_GET
		or op == MOP_LIST_APPEND
		or op == MOP_LIST_EXTEND
		or op == MOP_LIST_ELEM_ADDR
		or op == MOP_MAP_ELEM_ADDR
		or op == MOP_LIST_JOIN
		or op == MOP_LIST_REMOVE
		or op == MOP_LIST_SORT_CMP
		or op == MOP_LIST_REPEAT
		or op == MOP_MAP_GET
		or op == MOP_MAP_CONTAINS
		or op == MOP_MAP_REMOVE
		or op == MOP_PTR_STORE
		or op == MOP_C_STORE
		or op == MOP_IFACE_SLOT_COPY
	)
}

// The map pointer in `a` and three operands in the extra table.
export fn is_extra_triple_val_op(op UInt8) Bool {
	return op == MOP_MAP_UPDATE or op == MOP_STR_SCALAR_AT or op == MOP_LIST_SPLICE
}

export fn is_extra_pair_val_op(op UInt8) Bool {
	return (
		op == MOP_LIST_SET
		or op == MOP_LIST_INSERT
		or op == MOP_MAP_SET
		or op == MOP_STR_SLICE
		or op == MOP_STR_VIEW
		or op == MOP_STR_SPLIT_AT
		or op == MOP_STR_LINE_AT
		or op == MOP_STR_REPLACE
		or op == MOP_BYTES_INDEX_OF_BYTE
		or op == MOP_BYTES_VIEW
	)
}

// The value operands of instruction `id`, in order (MIR_NONE operands are left out).
export fn operands_of(f MirFunc, id UInt32) List[UInt32] {
	var out = List[UInt32]()
	if id == MIR_NONE { return out }

	i := id.to_int()
	op := f.ops[i]
	la := f.a[i]
	rb := f.b[i]
	if op == MOP_JMP or op == MOP_BRIF {
		for edge in 0..2 {
			out.extend(edge_args_of(f, id, edge))
		}
	}

	if op == MOP_LOCAL_STORE or op == MOP_CLOSURE {
		if rb != MIR_NONE { out.append(rb) }
		return out
	}

	if op == MOP_FIELD_SET {
		out.append(f.extra[rb.to_int() + 1])
		return out
	}

	if is_extra_pair_val_op(op) {
		ex := rb.to_int()
		out.append(la)
		out.append(f.extra[ex])
		out.append(f.extra[ex + 1])
		return out
	}

	if is_extra_triple_val_op(op) {
		ex := rb.to_int()
		out.append(la)
		out.append(f.extra[ex])
		out.append(f.extra[ex + 1])
		out.append(f.extra[ex + 2])
		return out
	}

	if (
		op == MOP_CALL
		or op == MOP_STRUCT_INIT
		or op == MOP_STR_JOIN
		or op == MOP_STR_JOIN_GROW
	) {
		ex := rb.to_int()
		argc := f.extra[ex].to_int()
		for k in 0..argc {
			out.append(f.extra[ex + 1 + k])
		}
		return out
	}

	if op == MOP_INDIRECT_CALL {
		out.append(la)

		ex := rb.to_int()
		argc := f.extra[ex].to_int()
		for k in 0..argc {
			out.append(f.extra[ex + 1 + k])
		}
		return out
	}

	if op == MOP_IFACE_CALL {
		out.append(la)

		ex := rb.to_int()
		argc := f.extra[ex + 2].to_int()
		for k in 0..argc {
			out.append(f.extra[ex + 3 + k])
		}
		return out
	}

	if op == MOP_ENUM_INIT {
		ex := rb.to_int()
		argc := f.extra[ex + 1].to_int()
		for k in 0..argc {
			out.append(f.extra[ex + 2 + k])
		}
		return out
	}

	if is_unary_val_op(op) {
		out.append(la)
		if op == MOP_PRINT_STR and rb != 0 { out.append(rb) }
		return out
	}

	if is_binary_val_op(op) {
		out.append(la)
		out.append(rb)
	}

	return out
}
