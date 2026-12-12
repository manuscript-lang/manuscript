// Packed Structure-of-Arrays MIR (~13 bytes/instruction + side extra pool + cold
// spans). Instruction 0 is MIR_NONE. Every block holds a contiguous slice of
// instructions plus one terminator.
import (
	TY_NEVER from "@hir/types.ms",
	Span, span_none from "@syntax/span.ms",
)

export MIR_NONE UInt32 := 0
export MIR_TY_VOID UInt32 := 1
export MIR_TY_BOOL UInt32 := 2
export MIR_TY_INT UInt32 := 3
export MIR_TY_STRING UInt32 := 4
export MIR_TY_INT8 UInt32 := 5
export MIR_TY_INT16 UInt32 := 6
export MIR_TY_INT32 UInt32 := 7
export MIR_TY_UINT8 UInt32 := 8
export MIR_TY_UINT16 UInt32 := 9
export MIR_TY_UINT32 UInt32 := 10
export MIR_TY_UINT64 UInt32 := 11
export MIR_TY_FLOAT32 UInt32 := 12
export MIR_TY_FLOAT64 UInt32 := 13
export MIR_TY_BYTES UInt32 := 14
// `BytesBuilder`: the representation of `Bytes` under its own type id.
export MIR_TY_BYTES_BUILDER UInt32 := 19
// The error value's own type id.
export MIR_TY_ERROR_VAL UInt32 := 15
export MIR_TY_STRUCT_BASE UInt32 := 100
export MIR_TY_ENUM_BASE UInt32 := 10000
export MIR_TY_LIST_BASE UInt32 := 15000
export MIR_TY_MAP_BASE UInt32 := 17500
export MIR_TY_SET_BASE UInt32 := 18500
export MIR_TY_PROMISE_BASE UInt32 := 19000
export MIR_TY_FN_BASE UInt32 := 19500
export MIR_TY_RESULT_BASE UInt32 := 20000
export MIR_TY_NULLABLE_BASE UInt32 := 40000
// Value instructions
export MOP_ICONST UInt8 := 1  // a=ints_idx, b=0
export MOP_BCONST UInt8 := 2  // a=0|1, b=0
export MOP_LOCAL_LOAD UInt8 := 3  // a=local_id, b=0
export MOP_LOCAL_STORE UInt8 := 4  // a=local_id, b=val_id
export MOP_NEG_CHK UInt8 := 5  // a=val_id, b=0
export MOP_NOT UInt8 := 6  // a=val_id, b=0
export MOP_ADD_CHK UInt8 := 7  // a=lhs, b=rhs
export MOP_SUB_CHK UInt8 := 8  // a=lhs, b=rhs
export MOP_MUL_CHK UInt8 := 9  // a=lhs, b=rhs
export MOP_DIV_CHK UInt8 := 10  // a=lhs, b=rhs
export MOP_MOD_CHK UInt8 := 11  // a=lhs, b=rhs
export MOP_CMP_EQ UInt8 := 12  // a=lhs, b=rhs
export MOP_CMP_NE UInt8 := 13  // a=lhs, b=rhs
export MOP_CMP_LT UInt8 := 14  // a=lhs, b=rhs
export MOP_CMP_LE UInt8 := 15  // a=lhs, b=rhs
export MOP_CMP_GT UInt8 := 16  // a=lhs, b=rhs
export MOP_CMP_GE UInt8 := 17  // a=lhs, b=rhs
export MOP_AND UInt8 := 18  // a=lhs, b=rhs
export MOP_OR UInt8 := 19  // a=lhs, b=rhs
export MOP_CALL UInt8 := 20  // a=callee_fn_id, b=extra_idx -> [argc, arg0, ...]
export MOP_SCONST UInt8 := 21  // a=strings_idx, b=0
export MOP_PRINT_STR UInt8 := 22  // a=str_val_id, b=0
export MOP_PRINT_INT UInt8 := 23  // a=int_val_id, b=0
export MOP_STRUCT_INIT UInt8 := 24  // a=struct_idx, b=extra_idx -> [fc, v0, ...]
export MOP_FIELD_GET UInt8 := 25  // a=struct_val_id, b=field_idx
export MOP_FIELD_SET UInt8 := 26  // a=local_id, b=extra_idx -> [field_idx, val_id]
export MOP_LOCAL_ADDR UInt8 := 27  // a=local_id, b=0 (ptr to local)
export MOP_CAST UInt8 := 28  // a=val_id, b=0 (ty=target scalar)
export MOP_NULL UInt8 := 29  // a=0, b=0 (ty=T?)
export MOP_NULLABLE_WRAP UInt8 := 30  // a=inner_val, b=0 (ty=T?)
export MOP_IS_NOT_NULL UInt8 := 31  // a=nullable_val, b=0 (ty=MIR_TY_BOOL)
export MOP_NULLABLE_UNWRAP UInt8 := 32  // a=nullable_val, b=0 (ty=T)
export MOP_ENUM_INIT UInt8 := 33  // a=enum_idx, b=extra_idx -> [tag_idx, argc, v0, ...]
export MOP_ENUM_TAG UInt8 := 34  // a=enum_val, b=0 (ty=MIR_TY_INT32)
export MOP_ENUM_FIELD UInt8 := 35  // a=enum_val, b=flat_idx
export MOP_RES_OK UInt8 := 36  // a=val_id (or 0), b=0 (ty=T!)
export MOP_RES_ERR UInt8 := 37  // a=err_val, b=0 (ty=T!)
export MOP_RES_IS_OK UInt8 := 38  // a=res_val, b=0 (ty=MIR_TY_BOOL)
export MOP_RES_UNWRAP_OK UInt8 := 39  // a=res_val, b=0 (ty=T)
// Terminators
export MOP_JMP UInt8 := 40  // a=target_blk, b=0
export MOP_BRIF UInt8 := 41  // a=cond_val, b=extra_idx -> [then_blk, else_blk]
export MOP_RET UInt8 := 42  // a=val_id (or 0 for Void), b=0
// Additional value ops
export MOP_RES_UNWRAP_ERR UInt8 := 43  // a=res_val, b=0 (ty=MIR_TY_STRING)
export MOP_STR_CONCAT UInt8 := 44  // a=lhs, b=rhs (ty=MIR_TY_STRING)
export MOP_STR_EQ UInt8 := 45  // a=lhs, b=rhs (ty=MIR_TY_BOOL)
export MOP_STR_LEN UInt8 := 46  // a=str_val, b=0 (ty=MIR_TY_INT)
export MOP_STR_IS_EMPTY UInt8 := 47  // a=str_val, b=0 (ty=MIR_TY_BOOL)
export MOP_STR_CLONE UInt8 := 48  // a=str_val, b=0 (ty=MIR_TY_STRING)
export MOP_STR_CONTAINS UInt8 := 49  // a=haystack, b=needle (ty=MIR_TY_BOOL)
export MOP_STR_STARTS_WITH UInt8 := 50  // a=str, b=prefix (ty=MIR_TY_BOOL)
export MOP_STR_ENDS_WITH UInt8 := 51  // a=str, b=suffix (ty=MIR_TY_BOOL)
export MOP_STR_SLICE UInt8 := 52  // a=str, b=extra_idx -> [start, end] (ty=MIR_TY_STRING)
export MOP_INT_TO_STR UInt8 := 53  // a=int_val, b=0 (ty=MIR_TY_STRING)
export MOP_LIST_NEW UInt8 := 54  // a=0, b=0 (ty=List[T])
export MOP_LIST_APPEND UInt8 := 55  // a=local_id, b=val_id (ty=MIR_TY_VOID)
export MOP_LIST_LEN UInt8 := 56  // a=list_val, b=0 (ty=MIR_TY_INT)
export MOP_LIST_GET UInt8 := 57  // a=list_val, b=idx_val (ty=T)
export MOP_LIST_SET UInt8 := 58  // a=local_id, b=extra_idx -> [idx_val, val_id] (ty=MIR_TY_VOID)
export MOP_LIST_CLEAR UInt8 := 59  // a=local_id, b=0 (ty=MIR_TY_VOID)
export MOP_LIST_POP UInt8 := 60  // a=local_id, b=0 (ty=T?)
export MOP_STR_VIEW_BYTES UInt8 := 61  // a=str_val, b=0 (ty=MIR_TY_BYTES)
export MOP_LIST_JOIN UInt8 := 62  // a=list_val, b=sep_val (ty=MIR_TY_STRING)
export MOP_LIST_CLONE UInt8 := 63  // a=list_val, b=0 (ty=List[T])
export MOP_LIST_EXTEND UInt8 := 64  // a=local_id, b=other_val (ty=MIR_TY_VOID)
export MOP_MAP_NEW UInt8 := 65  // a=0, b=0 (ty=Map[K, V])
export MOP_MAP_SET UInt8 := 66  // a=local_id, b=extra_idx -> [k_val, v_val] (ty=MIR_TY_VOID)
export MOP_MAP_GET UInt8 := 67  // a=map_val, b=k_val (ty=V?)
export MOP_MAP_CONTAINS UInt8 := 68  // a=map_val, b=k_val (ty=MIR_TY_BOOL)
export MOP_MAP_LEN UInt8 := 69  // a=map_val, b=0 (ty=MIR_TY_INT)
export MOP_MAP_CLEAR UInt8 := 70  // a=local_id, b=0 (ty=MIR_TY_VOID)
export MOP_MAP_CLONE UInt8 := 71  // a=map_val, b=0 (ty=Map[K, V])
export MOP_MAP_KEYS UInt8 := 72  // a=map_val, b=0 (ty=List[K])
export MOP_MAP_VALUES UInt8 := 73  // a=map_val, b=0 (ty=List[V])
export MOP_STR_SPLIT UInt8 := 74  // a=str_val, b=sep_val (ty=List[String])
export MOP_STR_REPLACE UInt8 := 75  // a=str_val, b=extra_idx -> [old_val, new_val] (ty=MIR_TY_STRING)
export MOP_STR_TRIM UInt8 := 76  // a=str_val, b=0 (ty=MIR_TY_STRING)
export MOP_INT_TO_U32 UInt8 := 77  // a=int_val, b=0 (ty=UInt32?)
export MOP_FIELD_ADDR UInt8 := 78  // a=base_ptr_val, b=field_idx (ty=field_ty)
export MOP_LIST_ELEM_ADDR UInt8 := 79  // a=list_ptr_val, b=idx_val (ty=elem_ty)
export MOP_PTR_STORE UInt8 := 80  // a=ptr_val, b=val_id (ty=MIR_TY_VOID)
export MOP_MAP_REMOVE UInt8 := 81  // a=map_ptr_val, b=k_val (ty=MIR_TY_VOID)
export MOP_BYTES_DECODE_UTF8 UInt8 := 82  // a=bytes_val, b=0 (ty=String!)
export MOP_STR_PARSE_INT UInt8 := 83  // a=str_val, b=0 (ty=Int?)
export MOP_PROMISE_WAIT UInt8 := 84  // a=promise_val, b=0 (ty=T!)
export MOP_BYTES_INDEX_OF_BYTE UInt8 := 85  // a=bytes_val, b=extra_idx -> [val_id, start_id] (ty=Int?)
export MOP_BYTES_VIEW UInt8 := 86  // a=bytes_val, b=extra_idx -> [start_id, end_id] (ty=MIR_TY_BYTES)
export MOP_STR_SCALAR_AT UInt8 := 87  // a=str_val, b=extra_idx -> [off_id, def_id] (ty=MIR_TY_INT)
export MOP_STR_LINES UInt8 := 88  // a=str_val, b=0 (ty=List[String])
export MOP_STR_LAST_INDEX_OF UInt8 := 89  // a=str_val, b=needle_val (ty=Int?)
export MOP_STR_REPEAT UInt8 := 90  // a=str_val, b=count_val (ty=MIR_TY_STRING)
export MOP_LIST_SORT UInt8 := 91  // a=list_ptr_val, b=0 (ty=MIR_TY_VOID)
export MOP_STR_SCALAR_LEN UInt8 := 92  // a=str_val, b=0 (ty=MIR_TY_INT)
export MOP_STR_INDEX_OF UInt8 := 93  // a=str_val, b=needle_val (ty=Int?)
export MOP_STR_LOWER UInt8 := 94  // a=str_val, b=0 (ty=MIR_TY_STRING)
export MOP_LIST_REMOVE UInt8 := 95  // a=list_ptr_val, b=idx_val (ty=MIR_TY_VOID)
export MOP_LIST_REPEAT UInt8 := 96  // a=list_val, b=count_val (ty=List[T])
export MOP_IFACE_BOX UInt8 := 97  // a=val_id, b=iface_struct_id (ty=MIR_TY_STRUCT_BASE+iface_struct_id)
export MOP_IFACE_CALL UInt8 := 98  // a=iface_val, b=extra_idx -> [method_idx, fn_id, argc, arg0..argN]
export MOP_FCONST UInt8 := 99  // a=strings_idx, b=0 (ty=MIR_TY_FLOAT64|MIR_TY_FLOAT32)
export MOP_FLOAT_TO_STR UInt8 := 100  // a=float_val, b=0 (ty=MIR_TY_STRING)
export MOP_CLOSURE UInt8 := 101  // a=lifted_fn_id, b=env_val_or_none (ty=MIR_TY_FN_BASE+idx); with b=none and ty=MIR_TY_INT, the bare code address of the function (a `c_fn` entry)
export MOP_INDIRECT_CALL UInt8 := 102  // a=callee_val, b=extra_idx -> [argc, arg0..argN] (ty=ret_ty)
export MOP_LIST_INSERT UInt8 := 103  // a=list_ptr_val, b=extra_idx -> [idx_val, val_val] (ty=MIR_TY_VOID)
export MOP_ADD UInt8 := 104  // a=lhs, b=rhs (proven no signed overflow)
export MOP_SUB UInt8 := 105  // a=lhs, b=rhs (proven no signed overflow)
export MOP_MUL UInt8 := 106  // a=lhs, b=rhs (proven no signed overflow)
export MOP_DROP UInt8 := 107  // a=local_id, b=flag_local_id or MIR_NONE, ty=dropped_ty
// The stack-depth protocol (the opt depth pass inserts both; see
// design/proposals/self-hosted-stack-growth.md).
export MOP_STACK_LOW UInt8 := 108  // a=headroom bytes, b=0 (ty=MIR_TY_BOOL): the stack pointer is within a of the segment limit
export MOP_MAP_UPDATE UInt8 := 110  // a=map_ptr_val, b=extra_idx -> [key_val, initial_val, change_fn_val] (ty=MIR_TY_VOID): one probe; the change runs on the value in place
export MOP_STR_SCALAR_TEXT UInt8 := 113  // a=str, b=byte_offset (ty=MIR_TY_STRING): the scalar that starts at the offset
export MOP_STR_JOIN UInt8 := 114  // a=0, b=extra_idx -> [n, part0, ...] (ty=MIR_TY_STRING): the parts (strings, or integers in decimal) in one allocation
// Scalar operations the runtime's `ms-op` annotations name (scalar_ops.ms): a=lhs,
// b=rhs for the first eleven (ty=MIR_TY_INT, wrapping), a=value for the rest (the bit
// counts give Int, the last five Float64).
export MOP_LIST_CONST_VIEW UInt8 := 134  // a=list_consts_idx, b=0 (ty=List[Int]): a borrowed view of constant data, capacity 0, nothing frees it
export MOP_BIT_AND UInt8 := 115
export MOP_BIT_OR UInt8 := 116
export MOP_BIT_XOR UInt8 := 117
export MOP_BIT_SHL UInt8 := 118
export MOP_BIT_SSHR UInt8 := 119
export MOP_BIT_USHR UInt8 := 120
export MOP_BIT_ROTL UInt8 := 121
export MOP_BIT_ROTR UInt8 := 122
export MOP_WRAP_ADD UInt8 := 123
export MOP_WRAP_SUB UInt8 := 124
export MOP_WRAP_MUL UInt8 := 125
export MOP_BIT_POPCNT UInt8 := 126
export MOP_BIT_CLZ UInt8 := 127
export MOP_BIT_CTZ UInt8 := 128
export MOP_FABS UInt8 := 129
export MOP_FSQRT UInt8 := 130
export MOP_FFLOOR UInt8 := 131
export MOP_FCEIL UInt8 := 132
export MOP_FTRUNC UInt8 := 133
export MOP_STR_SPLIT_AT UInt8 := 136  // a=str_val, b=extra_idx -> [sep_val, at_val] (ty=String): the piece of a split that starts at byte `at`, a view
export MOP_STR_APPEND UInt8 := 138  // a=str_val (taken: grown in place when it owns its block), b=str_val (ty=String): a + b where a dies
export MOP_STR_JOIN_GROW UInt8 := 139  // a=0, b=extra_idx -> [n, part0, ...] (ty=String): a join whose first part is a string it takes and grows
export MOP_LIST_NEW_CAP UInt8 := 140  // a=cap_val, b=0 (ty=List[T]): an empty list with room for `cap` items
export MOP_STR_LINE_AT UInt8 := 141  // a=str_val, b=extra_idx -> [at_val, next_addr_val] (ty=String): the line of a text that starts at byte `at`, a view; the byte where the next line starts is stored at `next_addr`
export MOP_STR_VIEW UInt8 := 137  // a=str_val, b=extra_idx -> [start_val, end_val] (ty=String): a borrowed part of the text, nothing copied
export MOP_STR_SPLIT_FRAME UInt8 := 135  // a=str_val, b=sep_val (ty=List[String]): a split whose pieces go to a frame buffer when few
// A block parameter: one of the first instructions of a block, defined by the edge that
// entered it (`edge_args_of`). a=index among the block's parameters, ty=its type.
export MOP_BLOCK_PARAM UInt8 := 166

// Whether `op` is a scalar operation on two operands (`MOP_BIT_AND` through
// `MOP_WRAP_MUL`).
export fn is_scalar_binop(op UInt8) Bool {
	return op >= MOP_BIT_AND and op <= MOP_WRAP_MUL
}

// Whether `op` is a scalar operation on one operand (`MOP_BIT_POPCNT` through
// `MOP_FTRUNC`).
export fn is_scalar_unop(op UInt8) Bool {
	return op >= MOP_BIT_POPCNT and op <= MOP_FTRUNC
}

export MOP_VALUE_COPY UInt8 := 143  // a=value (ty=its type): a deep copy through the type's descriptor
export MOP_LIST_SORT_CMP UInt8 := 111  // a=list_ptr_val, b=compare_closure_val (ty=MIR_TY_VOID): stable sort by the closure
// The unwind stage inserts it (design/proposals/self-hosted-unwinding.md).
export MOP_UNWINDING UInt8 := 112  // a=0, b=0 (ty=MIR_TY_BOOL): the running task is leaving for a posted fault or a cancel
export MOP_TASK_GROW UInt8 := 109  // a=closure_val {fn, env} (ty=MIR_TY_VOID): run fn(env) on a new stack segment
export MOP_MAP_ELEM_ADDR UInt8 := 144  // a=map_ptr_val, b=key_val (ty=val_ty)
export MOP_IFACE_BORROW UInt8 := 145  // a=iface_val, b=0 (ty=iface_ty): tag vtable bit 0 for borrowed box
export MOP_IFACE_OWN UInt8 := 146  // a=iface_val, b=0 (ty=iface_ty): shallow-copy payload into fresh borrowed box
export MOP_IFACE_SLOT_DROP UInt8 := 147  // a=slot_ptr, b=iface_struct_id (ty=MIR_TY_VOID): drop interface slot
export MOP_IFACE_SLOT_COPY UInt8 := 148  // a=src_ptr, b=dst_ptr (ty=iface_ty): copy interface slot
export MOP_CLOSURE_SLOT_DROP UInt8 := 149  // a=slot_ptr, b=0 (ty=MIR_TY_VOID): drop heap closure env in slot
export MOP_BOX_FREE UInt8 := 150  // a=ptr_val, b=0 (ty=MIR_TY_VOID): free heap block via allocator free_fn
export MOP_BOX_COPY_DEEP UInt8 := 151  // a=src_ptr, b=concrete_ty (ty=MIR_TY_INT): allocate and deep-copy box
export MOP_BOX_COPY_SHALLOW UInt8 := 152  // a=src_ptr, b=concrete_ty (ty=MIR_TY_INT): allocate and shallow-copy box
export MOP_ENV_PAYLOAD UInt8 := 153  // a=obj_ptr, b=0 (ty=env_ty): load closure env struct at obj_ptr + 16
export MOP_CLOSURE_BORROW UInt8 := 154  // a=closure_val, b=0 (ty=fn_ty): set env MsObj.drop to __env_free (borrowed captures)
export MOP_LIST_FREE_RAW UInt8 := 155  // a=list_ptr_val, b=0 (ty=MIR_TY_VOID): free list backing buffer without dropping elements
export MOP_ENV_CLONE UInt8 := 156  // a=obj_ptr, b=env_ty (ty=MIR_TY_INT): allocate and deep-copy heap closure env MsObj
export MOP_LIST_SPLICE UInt8 := 157  // a=list_ptr_val, b=extra_idx -> [start_val, count_val, repl_val] (ty=MIR_TY_VOID or List[T] for _take)
export MOP_C_LOAD UInt8 := 158  // a=address_val (Int), b=0 (ty=T): the C value of type T at the address
export MOP_C_STORE UInt8 := 159  // a=address_val (Int), b=val_id (ty=MIR_TY_VOID): stores the C value at the address
export MOP_IFACE_IS UInt8 := 160  // a=iface_val, b=concrete_ty (ty=MIR_TY_BOOL): test whether boxed vtable matches concrete_ty
export MOP_IFACE_UNBOX UInt8 := 161  // a=iface_val, b=0 (ty=concrete_ty): load concrete_ty value from iface data_ptr
export MOP_IFACE_TO_STRING UInt8 := 162  // a=iface_val, b=iface_struct_id (ty=MIR_TY_STRING): dynamic to_string via vtable slot nm+3
export MOP_C_SLOT UInt8 := 163  // a=bytes, b=0 (ty=MIR_TY_INT): zeroed C stack buffer address
export MOP_C_DATA_PTR UInt8 := 164  // a=list_or_bytes_val, b=is_ptr (0=value, 1=local ptr) (ty=MIR_TY_INT): data ptr or sentinel 16
export MOP_PTR_LOAD UInt8 := 165  // a=ptr_val, b=0 (ty=T): loads a Manuscript value from a local/field/element pointer

export type MirStruct {
	name String
	field_types List[UInt32]
	field_names List[String] = []
	// The function that builds each field's default (its index + 1), 0 for none; the
	// runtime calls it to fill an omitted field when it builds the value by shape.
	field_default_funcs List[UInt32] = []
	is_iface Bool = false
	iface_methods List[UInt32] = []
	// One runtime word that natives take and return by value (BigInt).
	is_word Bool = false
	// A C pointer from an `extern type` the program declares: never dropped.
	is_foreign Bool = false
	// An `extern type` with fields: C lays it out and it crosses a C call by value.
	c_struct, c_packed, c_union Bool = false
	// Fields stored as a pointer to a caller slot (non-escaping closure var captures).
	field_is_ptr List[Bool] = []
	// Fields that look at a value another owner holds (`&T`): never dropped or
	// deep-copied with the struct.
	field_looks List[Bool] = []
	// Resource closer for owned interface boxes and capturing closure environments.
	close_fn String = ""
	close_moves_self Bool = false
	field_closed List[Bool] = []
	// Optional shape and type-descriptor hooks (1-based index into `MirModule.funcs`, 0
	// when absent).
	text_hook_fn, json_hook_fn, eq_hook_fn, hash_hook_fn UInt32 = 0
}

export type MirEnum {
	name String
	flat_field_types List[UInt32]
	case_flat_offsets List[UInt32]
	case_names List[String] = []
	flat_field_names List[String] = []
	// Stored as one pointer to a heap block: the enum contains itself by value.
	boxed Bool = false
	// Optional shape and type-descriptor hooks (1-based index into `MirModule.funcs`, 0
	// when absent).
	text_hook_fn, json_hook_fn, eq_hook_fn, hash_hook_fn UInt32 = 0
}

export type MirBlock {
	insts List[UInt32]
	term UInt32
	// Rarely run: the backends lay it out of the way.
	cold Bool = false
	// The exit a call's unwinding test takes: it closes what the function owns and
	// returns with the byte still set, so the caller's own test leaves too.
	leaves Bool = false
}

// A callee body inlined into a function: fault traces show it as a frame of its own,
// called at `call` inside scope `parent`. A scope number is 0 for the function itself,
// else one plus an index into `MirFunc.scopes`.
export type MirScope {
	name String
	file, parent UInt32
	call Span
}

export type MirFunc {
	name String
	exported, is_extern Bool
	param_count UInt32
	local_types List[UInt32]
	ret_type UInt32
	ops List[UInt8]
	tys List[UInt32]
	a List[UInt32]
	b List[UInt32]
	extra List[UInt32]
	spans List[Span]
	ints List[Int]
	strings List[String]
	blocks List[MirBlock]
	// A stdlib stub (`{ ... }`) the compiler has no lowering for: its body is empty, so
	// a call that reaches it is an error (`reachable_stubs`).
	is_stub Bool = false
	// An extern the program declares: a C function, so a C struct
	// (`MirStruct.c_struct`) passes by value as C passes it (`c_call.ms`).
	c_abi Bool = false
	// A call of a C variadic function: the first `nfixed` parameters are declared, the
	// rest are this call's arguments (`HirFunc.variadic_fixed`).
	variadic Bool = false
	nfixed Int = 0
	// A C function pointer's signature (`CFn[F]`): not a symbol but a callee address,
	// the first argument of each call; the parameters are `F`'s, in C's convention.
	c_indirect Bool = false
	param_is_var List[Bool] = []
	// Whether parameter 0 (`self`) is taken by `move`: an interface vtable thunk
	// calling this method frees the heap box after the call consumes the payload.
	recv_move Bool = false
	// The values of each constant list a MOP_LIST_CONST_VIEW names.
	list_consts List[List[Int]] = []
	// The function this one only calls, with its own parameters, and returns what it
	// returns: the stack check of a function whose code moved to `<name>.body`. The call
	// reuses the frame, so the check is not a frame of its own in a fault trace.
	tail_callee Int = -1
	// What a fault trace calls the function when its name does not say (a lambda):
	// empty otherwise.
	display String = ""
	local_is_ptr List[Bool] = []
	// By local, as ownership decided it (`FnOwnFacts.owner_locals`): false for a local
	// that only views another value or whose value copies. `verify_mir` rejects a drop
	// of one. Empty for a function lowered without ownership facts.
	owner_locals List[Bool] = []
	scopes List[MirScope] = []
	// The scope of each instruction, as long as the last instruction that has one; a
	// shorter list means scope 0, so a pass that adds instructions needs no change.
	inst_scopes List[UInt32] = []
	// The values a jump or a branch passes to the parameters of its target block, by
	// terminator id times two (plus one for the else edge of a branch). An edge that is
	// not in the map passes nothing.
	edge_args Map[UInt32, List[UInt32]] = Map[UInt32, List[UInt32]]()
	span Span = Span(0, 0, 0)
}

export type MirModule {
	funcs List[MirFunc]
	// The C ABI of the target (`C_ABI_*` in `c_call.ms`), which decides how a C struct
	// crosses a call; the driver sets it from the target.
	c_abi Int = 0
	structs List[MirStruct] = []
	uses_runtime Bool = false
	enums List[MirEnum] = []
	list_elems List[UInt32] = []
	map_keys List[UInt32] = []
	map_vals List[UInt32] = []
	promise_inners List[UInt32] = []
	result_oks List[UInt32] = []
	result_errs List[UInt32] = []
	error_struct_ty UInt32 = 0
	// The record a failed native answers (its status and its text); zero when no call
	// needs it.
	native_failure_ty UInt32 = 0
	// Natives that take a generic value by address with its type descriptor, by name.
	described_natives Map[String, List[Int]] = Map[String, List[Int]]()
	// The thunk of a vtable slot, a function of this module
	// (`<type>.<interface>.<method
	// index>` to its index), where the optimizer built one and kept it.
	vtable_thunks Map[String, UInt32] = Map[String, UInt32]()
	source_files List[String] = []
	source_line_starts List[List[UInt32]] = []
	// By function: whether a call to it may park the task or post a fault. A function
	// past the end of the list, or a module without the list, is taken to.
	parks List[Bool] = []
	// The inner types whose optional contains itself by value (`Node` for
	// `type Node { next Node? }`): that optional is one pointer, null when absent, to a
	// heap block holding the payload.
	boxed_opts List[UInt32] = []
	// By record and by enum: whether a value owns heap data and so needs a drop
	// (`mark_owners` in `needs_drop.ms` fills them, after the last pass that adds
	// types). Empty or short means not computed; `type_needs_drop` then computes them
	// itself.
	owns_structs List[Bool] = []
	owns_enums List[Bool] = []
	// By function type index (`ty - MIR_TY_FN_BASE`): whether parameter 0 is a word
	// struct (passed by pointer in Cranelift, as an i64 word from the C runtime).
	fn_arg_is_word List[Bool] = []
	fn_param_counts List[Int] = []
}

export fn mir_is_opt(ty UInt32) Bool => ty >= MIR_TY_NULLABLE_BASE

export fn mir_is_result(
	ty UInt32
) Bool => ty >= MIR_TY_RESULT_BASE and ty < MIR_TY_NULLABLE_BASE

export fn is_boxed_opt(m &MirModule, ty UInt32) Bool {
	return (
		ty >= MIR_TY_NULLABLE_BASE and m.boxed_opts.contains(ty - MIR_TY_NULLABLE_BASE)
	)
}

export fn mir_result_ok(m &MirModule, ty UInt32) UInt32 {
	if mir_is_result(ty) {
		idx := (ty - MIR_TY_RESULT_BASE).to_int()
		if idx < m.result_oks.length().to_int_wrapping() { return m.result_oks[idx] }
	}

	return MIR_TY_VOID
}

export fn mir_result_err(m &MirModule, ty UInt32) UInt32 {
	if mir_is_result(ty) {
		idx := (ty - MIR_TY_RESULT_BASE).to_int()
		if idx < m.result_errs.length().to_int_wrapping() { return m.result_errs[idx] }
	}

	return m.error_struct_ty
}

// Whether `ty` is stored as a runtime byte list.
export fn mir_is_bytes(
	ty UInt32
) Bool => (ty == MIR_TY_BYTES or ty == MIR_TY_BYTES_BUILDER)

// The type code generation sees for a checker type: a call that never returns (`Never`)
// has no value, so it is `Void`. Without this one rule a native such as `msrt_panic` is
// declared with two signatures, one per spelling of its result, and a back end that
// declares each native once keeps whichever came first.
export fn mir_ty_of(ty UInt32) UInt32 {
	if ty == TY_NEVER { return MIR_TY_VOID }
	return ty
}

export fn mir_func_new(
	name String, exported Bool, param_count UInt32, local_types List[UInt32],
	ret_type UInt32
) MirFunc {
	var f = MirFunc(
		name: name, exported: exported, is_extern: false, param_count: param_count,
		local_types: local_types, ret_type: mir_ty_of(ret_type), ops: [], tys: [],
		a: [], b: [], extra: [], spans: [], ints: [], strings: [], blocks: []
	)

	// Reserve index 0 as MIR_NONE.
	f.ops.append(0)
	f.tys.append(0)
	f.a.append(0)
	f.b.append(0)
	f.spans.append(span_none())
	return f
}

fn var MirFunc.add_local(ty UInt32) UInt32 {
	id := self.local_types.length().to_uint32() or 0
	self.local_types.append(ty)
	return id
}

fn var MirFunc.new_block() UInt32 {
	id := self.blocks.length().to_uint32() or 0
	self.blocks.append(MirBlock([], MIR_NONE))
	return id
}

fn var MirFunc.add_int(value Int) UInt32 {
	id := self.ints.length().to_uint32() or 0
	self.ints.append(value)
	return id
}

fn var MirFunc.add_list_const(values List[Int]) UInt32 {
	id := self.list_consts.length().to_uint32() or 0
	self.list_consts.append(values)
	return id
}

fn var MirFunc.add_string(value String) UInt32 {
	id := self.strings.length().to_uint32() or 0
	self.strings.append(value)
	return id
}

fn var MirFunc.push_extra(val UInt32) UInt32 {
	idx := self.extra.length().to_uint32() or 0
	self.extra.append(val)
	return idx
}

fn var MirFunc.emit(blk UInt32, op UInt8, ty, a, b UInt32, span Span) UInt32 {
	id := self.ops.length().to_uint32() or 0
	self.ops.append(op)
	self.tys.append(mir_ty_of(ty))
	self.a.append(a)
	self.b.append(b)
	self.spans.append(span)
	self.blocks[blk.to_int()].insts.append(id)
	return id
}

fn var MirFunc.terminate(blk UInt32, op UInt8, a, b UInt32, span Span) Void {
	if self.blocks[blk.to_int()].term != MIR_NONE { return }

	// A condition that never returns (`if panic("x") { .. }`) has no value to branch
	// on; either target is dead, so the branch takes the false edge.
	var a = a
	if op == MOP_BRIF and self.tys[a.to_int()] == MIR_TY_VOID {
		a = self.emit(blk, MOP_BCONST, MIR_TY_BOOL, 0, 0, span.clone())
	}

	id := self.ops.length().to_uint32() or 0
	self.ops.append(op)
	self.tys.append(0)
	self.a.append(a)
	self.b.append(b)
	self.spans.append(span)
	self.blocks[blk.to_int()].term = id
}

export fn mir_scope_of(f &MirFunc, id UInt32) UInt32 {
	i := id.to_int()
	if i < f.inst_scopes.length().to_int_wrapping() { return f.inst_scopes[i] }

	return 0
}

fn var MirFunc.set_scope(id, scope UInt32) Void {
	i := id.to_int()
	while self.inst_scopes.length().to_int_wrapping() <= i {
		self.inst_scopes.append(0)
	}
	self.inst_scopes[i.to_uint64_wrapping()] = scope
}

fn MirFunc.is_terminated(blk UInt32) Bool => self.blocks[blk.to_int()].term != MIR_NONE

export THUNK_MARK String := "__iface"

// Whether a function is a vtable thunk: its name is its method's and `__iface` and the
// interface's number.
export fn is_iface_thunk(name &String) Bool {
	at := (name.last_index_of(THUNK_MARK) or 18446744073709551615).to_int_wrapping()
	if at < 0 { return false }

	digits := name.slice(
		(at + THUNK_MARK.length().to_int_wrapping()).to_uint64_wrapping(), name.length()
	)
	if digits.is_empty() { return false }

	bytes := digits.view_bytes()

	for k in 0..bytes.length().to_int_wrapping() {
		b := bytes.get(k.to_uint64_wrapping())
		if b < 48 or b > 57 { return false }
	}

	return true
}

// Removes instruction `i` from the function: its opcode becomes 0 and its operands go
// with it, so a dead instruction carries nothing (a callee index, an extra slot) that
// would make equal code differ from one build to the next.
export fn kill_inst(var f &MirFunc, i Int) Void {
	if f.ops[i] == MOP_IFACE_CALL {
		slot := f.b[i].to_int() + 1
		if slot < f.extra.length().to_int_wrapping() {
			f.extra[slot.to_uint64_wrapping()] = 0
		}
	}

	f.ops[i.to_uint64_wrapping()] = 0
	f.a[i.to_uint64_wrapping()] = 0
	f.b[i.to_uint64_wrapping()] = 0
}

// The values the edge of terminator `term` passes (`edge` 0 for a jump or the then
// edge, 1 for the else edge).
export fn edge_args_of(f &MirFunc, term UInt32, edge Int) List[UInt32] {
	if f.edge_args.is_empty() { return [] }
	return (f.edge_args.get(term * 2 + (edge.to_uint32() or 0)) or []).clone()
}

fn var MirFunc.set_edge_args(term UInt32, edge Int, args List[UInt32]) Void {
	key := term * 2 + (edge.to_uint32() or 0)

	if args.is_empty() {
		self.edge_args.remove(key)
		return
	}

	self.edge_args[key] = args
}

// The target blocks of terminator `term`, in edge order.
export fn term_targets(f &MirFunc, term UInt32) List[UInt32] {
	if term == MIR_NONE { return [] }

	i := term.to_int()
	if f.ops[i] == MOP_JMP { return [f.a[i]] }
	if f.ops[i] != MOP_BRIF { return [] }

	ex := f.b[i].to_int()
	return [f.extra[ex], f.extra[ex + 1]]
}

// The number of block parameters of block `blk`: they come first.
export fn block_param_count(f &MirFunc, blk UInt32) Int {
	var n = 0

	for id in f.blocks[blk.to_int()].insts {
		if f.ops[id.to_int()] != MOP_BLOCK_PARAM { break }

		n += 1
	}

	return n
}

// Whether a value of `ty` is one machine value both back ends hold in a register: a
// block parameter and an edge argument have such a type.
export fn is_register_ty(ty UInt32) Bool {
	return not (
		ty == MIR_TY_VOID or ty == MIR_TY_STRING or mir_is_bytes(ty)
		or ty == MIR_TY_ERROR_VAL or ty >= MIR_TY_STRUCT_BASE
	)
}
