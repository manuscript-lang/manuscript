// ms: allow_effect ffi

// Complete MIR instruction & terminator lowering (all 100 MOP_* opcodes) to
// Cranelift IR with direct scalars and stack-slot-backed aggregates.
import (
	parse from "@std/data/json.ms",

	STATIC_STR_TAG,
	TY_ERROR_VAL,
	align_shift,
	cl_scalar_ty,
	declare_extern_sig,
	declare_thunk_sig,
	enum_block_layout,
	has_sret,
	int_bits,
	is_boxed_enum,
	is_extern_direct,
	is_float_ty,
	is_int_record,
	is_scalar_ty,
	is_unit_enum,
	is_unsigned_ty,
	is_word_ty,
	map_or_set_idx,
	result_err_type,
	result_ok_type,
	same_abi_ty,
	type_layout from "./cl_abi.ms",
	cl_c_data_ptr,
	cl_c_load_struct_or_opt,
	cl_c_slot,
	cl_c_store_struct_or_opt,
	declare_c_sig,
	emit_c_call,
	emit_variadic_call from "./cl_c_call.ms",
	ClDataTable, shape_table_data_id, type_desc_data_id from "./cl_data.ms",
	CL_BAND,
	CL_BOR,
	CL_BXOR,
	CL_CEIL,
	CL_CLZ,
	CL_CTZ,
	CL_EQ,
	CL_EXT_NONE,
	CL_F32,
	CL_F64,
	CL_FABS,
	CL_FADD,
	CL_FCVT_FROM_SINT,
	CL_FCVT_FROM_UINT,
	CL_FCVT_TO_SINT_SAT,
	CL_FCVT_TO_UINT_SAT,
	CL_FDEMOTE,
	CL_FDIV,
	CL_FEQ,
	CL_FGE,
	CL_FGT,
	CL_FLE,
	CL_FLOOR,
	CL_FLT,
	CL_FMUL,
	CL_FNE,
	CL_FNEG,
	CL_FPROMOTE,
	CL_FSUB,
	CL_I32,
	CL_I64,
	CL_I8,
	CL_IADD,
	CL_IMPORT,
	CL_IMUL,
	CL_IREDUCE,
	CL_ISHL,
	CL_ISUB,
	CL_NE,
	CL_NOTRAP,
	CL_NOTRAP_ALIGNED,
	CL_POPCNT,
	CL_ROTL,
	CL_ROTR,
	CL_SADD_OVF,
	CL_SDIV,
	CL_SEXTEND,
	CL_SGE,
	CL_SGT,
	CL_SLE,
	CL_SLT,
	CL_SMAX,
	CL_SMIN,
	CL_SMUL_OVF,
	CL_SQRT,
	CL_SREM,
	CL_SSHR,
	CL_SSUB_OVF,
	CL_TRUNC,
	CL_UADD_OVF,
	CL_UDIV,
	CL_UEXTEND,
	CL_UGE,
	CL_UGT,
	CL_ULE,
	CL_ULT,
	CL_UMUL_OVF,
	CL_UREM,
	CL_USHR,
	CL_USUB_OVF,
	ms_cl_binary,
	ms_cl_block_new,
	ms_cl_block_param,
	ms_cl_block_param_add,
	ms_cl_brif,
	ms_cl_call,
	ms_cl_call_indirect,
	ms_cl_cast,
	ms_cl_cold,
	ms_cl_copy,
	ms_cl_data_addr,
	ms_cl_declare_func,
	ms_cl_enter,
	ms_cl_entry,
	ms_cl_f32const,
	ms_cl_f64const,
	ms_cl_fcmp,
	ms_cl_fill,
	ms_cl_fn_begin,
	ms_cl_fn_end,
	ms_cl_fn_error,
	ms_cl_func_addr,
	ms_cl_icmp,
	ms_cl_iconst,
	ms_cl_jump,
	ms_cl_load_mem,
	ms_cl_ovf,
	ms_cl_ret,
	ms_cl_seal_all,
	ms_cl_select,
	ms_cl_sig_new,
	ms_cl_sig_param,
	ms_cl_sig_ret,
	ms_cl_sp,
	ms_cl_stack_addr,
	ms_cl_stack_slot,
	ms_cl_store,
	ms_cl_trap,
	ms_cl_unary from "./cl_ffi.ms",
	CL_NO_RET,
	ClRt,
	FAULT_DIV_OVERFLOW,
	FAULT_DIV_ZERO,
	FAULT_INDEX,
	FAULT_OVERFLOW,
	FAULT_RANGE,
	FAULT_REM_ZERO,
	emit_fault_here,
	rt_declare,
	rt_fmod,
	rt_fmodf,
	rt_free,
	rt_malloc,
	sort_thunk from "./cl_rt.ms",
	MS_HDR_UNWINDING,
	MS_STACK_CELL_HDR,
	MS_STACK_CELL_LIMIT,
	MS_STACK_REGION from "@abi/abi.ms",
	c_sig_needed, is_c_struct, is_nullable_word_struct from "@mir/c_call.ms",
	collection_desc_type,
	described_count,
	described_kinds,
	described_type,
	is_collection_desc,
	is_collection_ty,
	is_raw_record,
	kind_span,
	native_symbol,
	result_has_out_slot,
	result_in_place,
	shape_addr_in_param from "@mir/described.ms",
	MIR_NONE,
	MIR_TY_BOOL,
	MIR_TY_BYTES,
	MIR_TY_ENUM_BASE,
	MIR_TY_FLOAT32,
	MIR_TY_FLOAT64,
	MIR_TY_FN_BASE,
	MIR_TY_INT,
	MIR_TY_INT16,
	MIR_TY_INT32,
	MIR_TY_INT8,
	MIR_TY_LIST_BASE,
	MIR_TY_MAP_BASE,
	MIR_TY_NULLABLE_BASE,
	MIR_TY_PROMISE_BASE,
	MIR_TY_RESULT_BASE,
	MIR_TY_STRING,
	MIR_TY_STRUCT_BASE,
	MIR_TY_UINT16,
	MIR_TY_UINT32,
	MIR_TY_UINT64,
	MIR_TY_UINT8,
	MIR_TY_VOID,
	MOP_ADD,
	MOP_ADD_CHK,
	MOP_AND,
	MOP_BCONST,
	MOP_BIT_AND,
	MOP_BIT_CLZ,
	MOP_BIT_CTZ,
	MOP_BIT_OR,
	MOP_BIT_POPCNT,
	MOP_BIT_ROTL,
	MOP_BIT_ROTR,
	MOP_BIT_SHL,
	MOP_BIT_SSHR,
	MOP_BIT_USHR,
	MOP_BIT_XOR,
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
	MOP_CMP_GT,
	MOP_CMP_LE,
	MOP_CMP_LT,
	MOP_CMP_NE,
	MOP_C_DATA_PTR,
	MOP_C_LOAD,
	MOP_C_SLOT,
	MOP_C_STORE,
	MOP_DIV_CHK,
	MOP_DROP,
	MOP_ENUM_FIELD,
	MOP_ENUM_INIT,
	MOP_ENUM_TAG,
	MOP_ENV_CLONE,
	MOP_ENV_PAYLOAD,
	MOP_FABS,
	MOP_FCEIL,
	MOP_FCONST,
	MOP_FFLOOR,
	MOP_FIELD_ADDR,
	MOP_FIELD_GET,
	MOP_FIELD_SET,
	MOP_FLOAT_TO_STR,
	MOP_FSQRT,
	MOP_ICONST,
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
	MOP_LIST_CONST_VIEW,
	MOP_LIST_ELEM_ADDR,
	MOP_LIST_EXTEND,
	MOP_LIST_FREE_RAW,
	MOP_LIST_GET,
	MOP_LIST_INSERT,
	MOP_LIST_JOIN,
	MOP_LIST_LEN,
	MOP_LIST_NEW,
	MOP_LIST_NEW_CAP,
	MOP_LIST_POP,
	MOP_LIST_REMOVE,
	MOP_LIST_REPEAT,
	MOP_LIST_SET,
	MOP_LIST_SORT,
	MOP_LIST_SORT_CMP,
	MOP_LIST_SPLICE,
	MOP_LOCAL_ADDR,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MOP_MAP_CLEAR,
	MOP_MAP_CLONE,
	MOP_MAP_CONTAINS,
	MOP_MAP_ELEM_ADDR,
	MOP_MAP_GET,
	MOP_MAP_KEYS,
	MOP_MAP_LEN,
	MOP_MAP_NEW,
	MOP_MAP_REMOVE,
	MOP_MAP_SET,
	MOP_MAP_UPDATE,
	MOP_MAP_VALUES,
	MOP_MOD_CHK,
	MOP_MUL,
	MOP_MUL_CHK,
	MOP_NEG_CHK,
	MOP_NOT,
	MOP_NULL,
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
	MOP_SCONST,
	MOP_STACK_LOW,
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
	MOP_SUB_CHK,
	MOP_TASK_GROW,
	MOP_UNWINDING,
	MOP_VALUE_COPY,
	MOP_WRAP_ADD,
	MOP_WRAP_MUL,
	MOP_WRAP_SUB,
	MirFunc,
	MirModule,
	edge_args_of,
	is_boxed_opt,
	is_scalar_binop,
	is_scalar_unop,
	mir_is_bytes,
	mir_is_result from "@mir/mir.ms",
	type_needs_drop from "@mir/needs_drop.ms",
	is_json_tree from "@mir/shape_image.ms",
	NS_ADDR_IN,
	NS_ADDR_MUT,
	NS_SHAPE,
	NS_TREE_CTOR,
	NS_VALUE_DESC from "@natives/native_sig_types.ms",
)

export type ClFnCx {
	b UInt64
	f_idx Int
	sret_ptr UInt32
	local_ptrs List[UInt32]
	vals List[UInt32]
	blks List[UInt32]
	fn_ids List[UInt32]
	// The address of the running task's `unwinding` byte, made once in the entry block
	// of a function that asks for it.
	unwind_ptr UInt32 = 0
	readonly_params List[Bool] = []
	borrow_load List[Bool] = []
	sret_dst Map[Int, Int] = Map[Int, Int]()
	skip_store Set[Int] = Set[Int]()
	ssa_slots Map[Int, UInt32] = Map[Int, UInt32]()
	// Stack slots that copies of loaded values live in: where the value is last read in
	// its block (tools/ms1/mir/src/lifetimes.ms), the slots free to reuse by size, and
	// the ones in use with the position after which each is free.
	read_end List[Int] = []
	copy_free Map[String, List[UInt32]] = Map[String, List[UInt32]]()
	copy_held List[CopyHold] = []
}

export type CopyHold {
	end Int
	key String
	slot UInt32
}

// Gives back the slots whose value was last read before position `upto`.
export fn release_copies(var cx &ClFnCx, upto Int) Void {
	var kept = List[CopyHold]()

	for h in cx.copy_held.clone() {
		if h.end < upto {
			var free = (cx.copy_free.get(h.key.clone()) or []).clone()
			free.append(h.slot)
			cx.copy_free[h.key.clone()] = free
		} else {
			kept.append(h.clone())
		}
	}

	cx.copy_held = kept
}

// A slot for the copy made by instruction `i`: one given back by a value no longer
// read, or a new one.
fn copy_slot(var cx &ClFnCx, b UInt64, module &MirModule, i Int, ty UInt32) UInt32 {
	if i >= cx.read_end.length().to_int_wrapping() or cx.read_end[i] < 0 {
		return alloc_slot_addr(b, module, ty)
	}

	lay := type_layout(module, ty)
	key := f"{lay.size}_{lay.align}"
	var free = (cx.copy_free.get(key.clone()) or []).clone()
	sz UInt32 := if lay.size == 0 { 1 } else { lay.size }
	slot := free.pop() or ms_cl_stack_slot(b, sz, align_shift(lay.align))
	cx.copy_free[key.clone()] = free
	cx.copy_held.append(CopyHold(cx.read_end[i], key, slot))

	// The address is made here: a value made in another block does not reach this one.
	return ms_cl_stack_addr(b, slot, 0)
}

// The address of the running task's `unwinding` byte: the stack region's cell holds the
// header pointer, and the byte sits at a fixed offset.
export fn unwinding_address(b UInt64) UInt32 {
	region := ms_cl_binary(
		b, CL_BAND, ms_cl_sp(b), ms_cl_iconst(b, CL_I64, -MS_STACK_REGION)
	)
	cell := ms_cl_binary(
		b, CL_IADD, region, ms_cl_iconst(b, CL_I64, MS_STACK_REGION - MS_STACK_CELL_HDR)
	)
	header := ms_cl_load_mem(b, CL_I64, CL_NOTRAP, cell, 0)
	return ms_cl_binary(b, CL_IADD, header, ms_cl_iconst(b, CL_I64, MS_HDR_UNWINDING))
}

export fn alloc_slot_addr(b UInt64, module &MirModule, ty UInt32) UInt32 {
	lay := type_layout(module, ty)
	sz UInt32 := if lay.size == 0 { 1 } else { lay.size }
	slot := ms_cl_stack_slot(b, sz, align_shift(lay.align))
	return ms_cl_stack_addr(b, slot, 0)
}

export fn zero_val(b UInt64, module &MirModule, ty UInt32) UInt32 {
	if ty == MIR_TY_VOID { return 0 }
	if ty == MIR_TY_FLOAT32 { return ms_cl_f32const(b, 0.0) }
	if ty == MIR_TY_FLOAT64 { return ms_cl_f64const(b, 0.0) }
	if is_scalar_ty(ty) { return ms_cl_iconst(b, cl_scalar_ty(ty), 0) }

	addr := alloc_slot_addr(b, module, ty)
	lay := type_layout(module, ty)
	if lay.size > 0 { ms_cl_fill(b, addr, 0, lay.size) }
	return addr
}

fn alloc_dest_zero(cx &ClFnCx, b UInt64, module &MirModule, i Int, ty UInt32) UInt32 {
	return alloc_dest(cx, b, module, i, ty, true)
}

// The destination of instruction `i`; `zero` fills it with zeros first, which a build
// that writes every byte itself can skip.
fn alloc_dest(
	cx &ClFnCx, b UInt64, module &MirModule, i Int, ty UInt32, zero Bool
) UInt32 {
	dst_lid := cx.sret_dst.get(i) or -2
	out := if dst_lid == -1 {
		cx.sret_ptr
	} else if dst_lid >= 0 {
		cx.local_ptrs[dst_lid]
	} else if cx.ssa_slots.contains(i) {
		cx.ssa_slots.get(i) or 0
	} else {
		alloc_slot_addr(b, module, ty)
	}
	lay := type_layout(module, ty)
	if zero and lay.size > 0 { ms_cl_fill(b, out, 0, lay.size) }
	return out
}

fn ptr_add_const(b UInt64, ptr, off UInt32) UInt32 {
	if off == 0 { return ptr }
	return ms_cl_binary(b, CL_IADD, ptr, ms_cl_iconst(b, CL_I64, off.to_int()))
}

// Whether `val_id` is a pointer that a pointer-backed local takes as its target: a
// borrowed field of a record, or the address of a local, which is what the field holds
// once the optimizer has folded the read away.
fn cl_is_borrowed_field_get(module &MirModule, f &MirFunc, val_id UInt32) Bool {
	vi := val_id.to_int()

	if vi > 0 and vi < f.ops.length().to_int_wrapping() {
		op := f.ops[vi]
		if (
			op == MOP_LOCAL_ADDR or op == MOP_FIELD_ADDR or op == MOP_LIST_ELEM_ADDR
			or op == MOP_MAP_ELEM_ADDR
		) {
			return true
		}
	}

	if vi <= 0 or vi >= f.ops.length().to_int_wrapping() or f.ops[vi] != MOP_FIELD_GET {
		return false
	}

	sty := f.tys[f.a[vi].to_int()]
	if sty < MIR_TY_STRUCT_BASE or sty >= MIR_TY_ENUM_BASE { return false }

	si := (sty - MIR_TY_STRUCT_BASE).to_int()
	if si >= module.structs.length().to_int_wrapping() { return false }

	fi := f.b[vi].to_int()
	st := module.structs[si]
	return fi < st.field_is_ptr.length().to_int_wrapping() and st.field_is_ptr[fi]
}

// Where the tag and fields of an enum value are: the value itself, or for a boxed enum
// the block its word points to.
fn enum_block_addr(b UInt64, module &MirModule, ty, val UInt32) UInt32 {
	if not is_boxed_enum(module, ty) { return val }
	return ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, val, 0)
}

export fn load_val(b UInt64, module &MirModule, ty, ptr, off UInt32) UInt32 {
	if ty == MIR_TY_VOID { return 0 }

	src := ptr_add_const(b, ptr, off)
	if is_scalar_ty(ty) {
		return ms_cl_load_mem(b, cl_scalar_ty(ty), CL_NOTRAP_ALIGNED, src, 0)
	}

	dst := alloc_slot_addr(b, module, ty)
	lay := type_layout(module, ty)
	if lay.size > 0 { ms_cl_copy(b, dst, src, lay.size) }
	return dst
}

// `load_val` into the value of instruction `i`, whose copy takes a slot that is given back
// after the value's last read.
fn load_into(
	var cx &ClFnCx, b UInt64, module &MirModule, i Int, ty, ptr, off UInt32
) Void {
	if ty == MIR_TY_VOID {
		cx.vals[i.to_uint64_wrapping()] = 0
		return
	}

	if is_scalar_ty(ty) {
		cx.vals[i.to_uint64_wrapping()] = load_val(b, module, ty, ptr, off)
		return
	}

	src := ptr_add_const(b, ptr, off)
	dst := copy_slot(cx, b, module, i, ty)
	lay := type_layout(module, ty)
	if lay.size > 0 { ms_cl_copy(b, dst, src, lay.size) }
	cx.vals[i.to_uint64_wrapping()] = dst
}

export fn store_val(b UInt64, module &MirModule, ty, val, ptr, off UInt32) Void {
	if ty == MIR_TY_VOID { return }

	dst := ptr_add_const(b, ptr, off)

	if is_scalar_ty(ty) {
		ms_cl_store(b, CL_NOTRAP_ALIGNED, val, dst, 0)
		return
	}

	lay := type_layout(module, ty)
	if lay.size > 0 { ms_cl_copy(b, dst, val, lay.size) }
}

// Stores `payload` of the inner type of the boxed optional `opt_ty` in a new heap block
// and the block's address in the one-word slot `out`.
fn store_boxed_some(
	b UInt64, module &MirModule, var rt &ClRt, opt_ty, payload, out UInt32
) Void {
	inner := opt_ty - MIR_TY_NULLABLE_BASE
	size := type_layout(module, inner).size.to_int()
	blk := ms_cl_call(
		b, rt_malloc(rt), [ms_cl_iconst(b, CL_I64, if size > 0 { size } else { 1 })], 1
	)[0]
	store_val(b, module, inner, payload, blk, 0)
	ms_cl_store(b, CL_NOTRAP_ALIGNED, blk, out, 0)
}

fn spill_to_ptr(b UInt64, module &MirModule, ty, val UInt32) UInt32 {
	if not is_scalar_ty(ty) { return val }

	addr := alloc_slot_addr(b, module, ty)
	ms_cl_store(b, CL_NOTRAP_ALIGNED, val, addr, 0)
	return addr
}

fn widen_to_i64(b UInt64, ty, val UInt32) UInt32 {
	if int_bits(ty) == 64 { return val }

	cop := if is_unsigned_ty(ty) or ty == MIR_TY_BOOL { CL_UEXTEND } else { CL_SEXTEND }
	return ms_cl_cast(b, cop, CL_I64, val)
}

fn emit_bounds_trap(b UInt64, var rt &ClRt, cond UInt32, kind Int, x, y UInt32) Void {
	empty List[UInt32] := []
	trap_blk := ms_cl_block_new(b)
	ok_blk := ms_cl_block_new(b)
	ms_cl_brif(b, cond, trap_blk, empty, ok_blk, empty)
	ms_cl_cold(b, trap_blk)
	ms_cl_enter(b, trap_blk)
	emit_fault_here(b, rt, kind, x, y)
	ms_cl_enter(b, ok_blk)
}

fn emit_ovf_64(b UInt64, var rt &ClRt, op, x, y UInt32, kind Int) UInt32 {
	packed := ms_cl_ovf(b, op, x, y)
	res := (packed % 4294967296).to_uint32() or 0
	flag := (packed / 4294967296).to_uint32() or 0
	emit_bounds_trap(b, rt, flag, kind, 0, 0)
	return res
}

fn narrow_min(ty UInt32) Int {
	if ty == MIR_TY_INT8 { return -128 }
	if ty == MIR_TY_INT16 { return -32768 }
	if ty == MIR_TY_INT32 { return -2147483648 }

	return 0
}

fn narrow_max(ty UInt32) Int {
	if ty == MIR_TY_INT8 { return 127 }
	if ty == MIR_TY_UINT8 { return 255 }
	if ty == MIR_TY_INT16 { return 32767 }
	if ty == MIR_TY_UINT16 { return 65535 }
	if ty == MIR_TY_INT32 { return 2147483647 }

	return 4294967295
}

fn emit_checked_arith(b UInt64, var rt &ClRt, op UInt8, ty, x, y UInt32) UInt32 {
	if is_float_ty(ty) {
		if op == MOP_ADD_CHK { return ms_cl_binary(b, CL_FADD, x, y) }
		if op == MOP_SUB_CHK { return ms_cl_binary(b, CL_FSUB, x, y) }

		return ms_cl_binary(b, CL_FMUL, x, y)
	}

	uns := is_unsigned_ty(ty)

	if int_bits(ty) == 64 {
		cop := if op == MOP_ADD_CHK {
			if uns { CL_UADD_OVF } else { CL_SADD_OVF }
		} else if op == MOP_SUB_CHK {
			if uns { CL_USUB_OVF } else { CL_SSUB_OVF }
		} else {
			if uns { CL_UMUL_OVF } else { CL_SMUL_OVF }
		}
		kind := if uns { FAULT_RANGE } else { FAULT_OVERFLOW }
		return emit_ovf_64(b, rt, cop, x, y, kind)
	}

	wx := widen_to_i64(b, ty, x)
	wy := widen_to_i64(b, ty, y)
	bop := if op == MOP_ADD_CHK {
		CL_IADD
	} else if op == MOP_SUB_CHK {
		CL_ISUB
	} else {
		CL_IMUL
	}
	res64 := ms_cl_binary(b, bop, wx, wy)
	lo_bad := ms_cl_icmp(b, CL_SLT, res64, ms_cl_iconst(b, CL_I64, narrow_min(ty)))
	hi_bad := ms_cl_icmp(b, CL_SGT, res64, ms_cl_iconst(b, CL_I64, narrow_max(ty)))
	bad := ms_cl_binary(b, CL_BOR, lo_bad, hi_bad)
	emit_bounds_trap(b, rt, bad, FAULT_RANGE, 0, 0)
	return ms_cl_cast(b, CL_IREDUCE, cl_scalar_ty(ty), res64)
}

fn emit_checked_div_mod(b UInt64, var rt &ClRt, op UInt8, ty, x, y UInt32) UInt32 {
	if is_float_ty(ty) {
		if op == MOP_DIV_CHK { return ms_cl_binary(b, CL_FDIV, x, y) }

		fn_id := if ty == MIR_TY_FLOAT32 { rt_fmodf(rt) } else { rt_fmod(rt) }
		rets := ms_cl_call(b, fn_id, [x, y], 1)
		return rets[0]
	}

	cty := cl_scalar_ty(ty)
	zero := ms_cl_iconst(b, cty, 0)
	is_z := ms_cl_icmp(b, CL_EQ, y, zero)
	zero_kind := if op == MOP_DIV_CHK { FAULT_DIV_ZERO } else { FAULT_REM_ZERO }
	emit_bounds_trap(b, rt, is_z, zero_kind, 0, 0)

	if is_unsigned_ty(ty) {
		cop := if op == MOP_DIV_CHK { CL_UDIV } else { CL_UREM }
		return ms_cl_binary(b, cop, x, y)
	}

	neg1 := ms_cl_iconst(b, cty, -1)
	is_m1 := ms_cl_icmp(b, CL_EQ, y, neg1)

	if op == MOP_DIV_CHK {
		min_v := if int_bits(ty) == 64 {
			-9223372036854775807 - 1
		} else {
			narrow_min(ty)
		}
		is_min := ms_cl_icmp(b, CL_EQ, x, ms_cl_iconst(b, cty, min_v))
		ovf := ms_cl_binary(b, CL_BAND, is_min, is_m1)
		emit_bounds_trap(
			b, rt, ovf, FAULT_DIV_OVERFLOW, widen_to_i64(b, ty, x),
			widen_to_i64(b, ty, y)
		)
		return ms_cl_binary(b, CL_SDIV, x, y)
	}

	// Signed modulo: if divisor == -1, result is 0 (avoids hardware SIGFPE on MIN % -1)
	empty List[UInt32] := []
	m1_blk := ms_cl_block_new(b)
	rem_blk := ms_cl_block_new(b)
	done_blk := ms_cl_block_new(b)
	res_param := ms_cl_block_param_add(b, done_blk, cty)
	ms_cl_brif(b, is_m1, m1_blk, empty, rem_blk, empty)
	ms_cl_enter(b, m1_blk)
	ms_cl_jump(b, done_blk, [ms_cl_iconst(b, cty, 0)])
	ms_cl_enter(b, rem_blk)

	rv := ms_cl_binary(b, CL_SREM, x, y)
	ms_cl_jump(b, done_blk, [rv])
	ms_cl_enter(b, done_blk)
	return res_param
}

fn emit_cmp_op(b UInt64, var rt &ClRt, op UInt8, op_ty, lhs, rhs UInt32) UInt32 {
	if op_ty >= MIR_TY_ENUM_BASE and op_ty < MIR_TY_LIST_BASE {
		lt := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, lhs, 0)
		rt_tag := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, rhs, 0)
		cc := if op == MOP_CMP_EQ {
			CL_EQ
		} else if op == MOP_CMP_NE {
			CL_NE
		} else if op == MOP_CMP_LT {
			CL_SLT
		} else if op == MOP_CMP_LE {
			CL_SLE
		} else if op == MOP_CMP_GT {
			CL_SGT
		} else {
			CL_SGE
		}
		return ms_cl_icmp(b, cc, lt, rt_tag)
	}

	if is_float_ty(op_ty) {
		cc := if op == MOP_CMP_EQ {
			CL_FEQ
		} else if op == MOP_CMP_NE {
			CL_FNE
		} else if op == MOP_CMP_LT {
			CL_FLT
		} else if op == MOP_CMP_LE {
			CL_FLE
		} else if op == MOP_CMP_GT {
			CL_FGT
		} else {
			CL_FGE
		}
		return ms_cl_fcmp(b, cc, lhs, rhs)
	}

	if op_ty == MIR_TY_STRING or op_ty == TY_ERROR_VAL {
		cmp_fn := rt_declare(rt, "msrt_string_compare", [CL_I64, CL_I64], CL_I64)
		rets := ms_cl_call(b, cmp_fn, [lhs, rhs], 1)
		z := ms_cl_iconst(b, CL_I64, 0)
		cc := if op == MOP_CMP_EQ {
			CL_EQ
		} else if op == MOP_CMP_NE {
			CL_NE
		} else if op == MOP_CMP_LT {
			CL_SLT
		} else if op == MOP_CMP_LE {
			CL_SLE
		} else if op == MOP_CMP_GT {
			CL_SGT
		} else {
			CL_SGE
		}
		return ms_cl_icmp(b, cc, rets[0], z)
	}

	uns := is_unsigned_ty(op_ty)
	cc := if op == MOP_CMP_EQ {
		CL_EQ
	} else if op == MOP_CMP_NE {
		CL_NE
	} else if op == MOP_CMP_LT {
		if uns { CL_ULT } else { CL_SLT }
	} else if op == MOP_CMP_LE {
		if uns { CL_ULE } else { CL_SLE }
	} else if op == MOP_CMP_GT {
		if uns { CL_UGT } else { CL_SGT }
	} else {
		if uns { CL_UGE } else { CL_SGE }
	}
	return ms_cl_icmp(b, cc, lhs, rhs)
}

fn emit_str_bytes_op(
	module &MirModule, f &MirFunc, var cx &ClFnCx, var rt &ClRt, i Int, op UInt8, ty, a,
	bv UInt32
) Bool {
	b := cx.b

	if op == MOP_STR_SCALAR_TEXT {
		fn_id := rt_declare(
			rt, "msrt_string_scalar_text", [CL_I64, CL_I64, CL_I64], CL_NO_RET
		)
		out := alloc_slot_addr(b, module, MIR_TY_STRING)
		void ms_cl_call(b, fn_id, [cx.vals[a.to_int()], cx.vals[bv.to_int()], out], 0)
		cx.vals[i.to_uint64_wrapping()] = out
		return true
	}

	if op == MOP_STR_CONCAT or op == MOP_STR_APPEND {
		sym := if op == MOP_STR_APPEND { "msrt_string_append" } else { "msrt_string_concat" }
		fn_id := rt_declare(rt, sym, [CL_I64, CL_I64, CL_I64], CL_NO_RET)
		out := alloc_slot_addr(b, module, MIR_TY_STRING)
		void ms_cl_call(b, fn_id, [cx.vals[a.to_int()], cx.vals[bv.to_int()], out], 0)
		cx.vals[i.to_uint64_wrapping()] = out
		return true
	}

	if op == MOP_STR_JOIN or op == MOP_STR_JOIN_GROW {
		cx.vals[i.to_uint64_wrapping()] = emit_str_join(
			b, rt, f, cx, bv, op == MOP_STR_JOIN_GROW
		)
		return true
	}

	if (
		op == MOP_STR_EQ or op == MOP_STR_CONTAINS or op == MOP_STR_STARTS_WITH
		or op == MOP_STR_ENDS_WITH
	) {
		name := if op == MOP_STR_EQ {
			"msrt_string_eq"
		} else if op == MOP_STR_CONTAINS {
			"msrt_string_contains"
		} else if op == MOP_STR_STARTS_WITH {
			"msrt_string_starts_with"
		} else {
			"msrt_string_ends_with"
		}
		fn_id := rt_declare(rt, name, [CL_I64, CL_I64], CL_I8)
		rets := ms_cl_call(b, fn_id, [cx.vals[a.to_int()], cx.vals[bv.to_int()]], 1)
		cx.vals[i.to_uint64_wrapping()] = ms_cl_icmp(
			b, CL_NE, rets[0], ms_cl_iconst(b, CL_I8, 0)
		)
		return true
	}

	if op == MOP_STR_LEN or op == MOP_STR_SCALAR_LEN {
		name := if op == MOP_STR_LEN {
			"msrt_string_length"
		} else {
			"msrt_string_scalar_length"
		}
		fn_id := rt_declare(rt, name, [CL_I64], CL_I64)
		rets := ms_cl_call(b, fn_id, [cx.vals[a.to_int()]], 1)
		cx.vals[i.to_uint64_wrapping()] = rets[0]
		return true
	}

	if op == MOP_STR_IS_EMPTY {
		fn_id := rt_declare(rt, "msrt_string_is_empty", [CL_I64], CL_I8)
		rets := ms_cl_call(b, fn_id, [cx.vals[a.to_int()]], 1)
		cx.vals[i.to_uint64_wrapping()] = ms_cl_icmp(
			b, CL_NE, rets[0], ms_cl_iconst(b, CL_I8, 0)
		)
		return true
	}

	if op == MOP_STR_CLONE or op == MOP_STR_TRIM or op == MOP_STR_LOWER {
		name := if op == MOP_STR_CLONE {
			"msrt_string_clone"
		} else if op == MOP_STR_TRIM {
			"msrt_string_trim"
		} else {
			"msrt_string_lower"
		}
		fn_id := rt_declare(rt, name, [CL_I64, CL_I64], CL_NO_RET)
		out := alloc_slot_addr(b, module, MIR_TY_STRING)
		void ms_cl_call(b, fn_id, [cx.vals[a.to_int()], out], 0)
		cx.vals[i.to_uint64_wrapping()] = out
		return true
	}

	if op == MOP_STR_SLICE or op == MOP_STR_VIEW {
		ex := bv.to_int()
		sym := if op == MOP_STR_VIEW { "msrt_string_view" } else { "msrt_string_slice" }
		fn_id := rt_declare(rt, sym, [CL_I64, CL_I64, CL_I64, CL_I64], CL_NO_RET)
		out := alloc_slot_addr(b, module, MIR_TY_STRING)
		void ms_cl_call(
			b,
			fn_id,
			[
				cx.vals[a.to_int()], cx.vals[f.extra[ex].to_int()],
				cx.vals[f.extra[ex + 1].to_int()], out
			],
			0,
		)
		cx.vals[i.to_uint64_wrapping()] = out
		return true
	}

	if op == MOP_INT_TO_STR {
		aty := f.tys[a.to_int()]
		sym := if aty == MIR_TY_UINT64 { "msrt_uint_to_string" } else { "msrt_int_to_string" }
		fn_id := rt_declare(rt, sym, [CL_I64, CL_I64], CL_NO_RET)
		w := widen_to_i64(b, aty, cx.vals[a.to_int()])
		out := alloc_slot_addr(b, module, MIR_TY_STRING)
		void ms_cl_call(b, fn_id, [w, out], 0)
		cx.vals[i.to_uint64_wrapping()] = out
		return true
	}

	if op == MOP_FLOAT_TO_STR {
		// A Float32 prints its shortest binary32 digits, not the widened double's.
		sym := if f.tys[a.to_int()] == MIR_TY_FLOAT32 {
			"msrt_float32_to_string"
		} else {
			"msrt_float_to_string"
		}
		fn_id := rt_declare(rt, sym, [CL_F64, CL_I64], CL_NO_RET)
		fv := if f.tys[a.to_int()] == MIR_TY_FLOAT32 {
			ms_cl_cast(b, CL_FPROMOTE, CL_F64, cx.vals[a.to_int()])
		} else {
			cx.vals[a.to_int()]
		}
		out := alloc_slot_addr(b, module, MIR_TY_STRING)
		void ms_cl_call(b, fn_id, [fv, out], 0)
		cx.vals[i.to_uint64_wrapping()] = out
		return true
	}

	if op == MOP_STR_VIEW_BYTES or op == MOP_STR_LINES {
		name := if op == MOP_STR_VIEW_BYTES {
			"msrt_string_view_bytes"
		} else {
			"msrt_string_lines"
		}
		fn_id := rt_declare(rt, name, [CL_I64, CL_I64], CL_NO_RET)
		out := alloc_slot_addr(b, module, ty)
		void ms_cl_call(b, fn_id, [cx.vals[a.to_int()], out], 0)
		cx.vals[i.to_uint64_wrapping()] = out
		return true
	}

	if op == MOP_STR_SPLIT {
		fn_id := rt_declare(
			rt, "msrt_string_split", [CL_I64, CL_I64, CL_I64], CL_NO_RET
		)
		out := alloc_slot_addr(b, module, ty)
		void ms_cl_call(b, fn_id, [cx.vals[a.to_int()], cx.vals[bv.to_int()], out], 0)
		cx.vals[i.to_uint64_wrapping()] = out
		return true
	}

	if op == MOP_STR_LINE_AT {
		ex := bv.to_int()
		fn_id := rt_declare(
			rt, "msrt_string_line_at", [CL_I64, CL_I64, CL_I64, CL_I64], CL_NO_RET
		)
		out := alloc_slot_addr(b, module, MIR_TY_STRING)
		void ms_cl_call(
			b,
			fn_id,
			[
				cx.vals[a.to_int()], cx.vals[f.extra[ex].to_int()], out,
				cx.vals[f.extra[ex + 1].to_int()]
			],
			0,
		)
		cx.vals[i.to_uint64_wrapping()] = out
		return true
	}

	if op == MOP_STR_SPLIT_AT {
		ex := bv.to_int()
		fn_id := rt_declare(
			rt, "msrt_string_split_at", [CL_I64, CL_I64, CL_I64, CL_I64], CL_NO_RET
		)
		out := alloc_slot_addr(b, module, MIR_TY_STRING)
		void ms_cl_call(
			b,
			fn_id,
			[
				cx.vals[a.to_int()], cx.vals[f.extra[ex].to_int()],
				cx.vals[f.extra[ex + 1].to_int()], out
			],
			0,
		)
		cx.vals[i.to_uint64_wrapping()] = out
		return true
	}

	if op == MOP_STR_SPLIT_FRAME {
		fn_id := rt_declare(
			rt, "msrt_string_split_view_into", [CL_I64, CL_I64, CL_I64, CL_I64],
			CL_NO_RET
		)

		// Room for the eight pieces the runtime puts in the frame.
		buf := ms_cl_stack_addr(b, ms_cl_stack_slot(b, 8 * 16, 3), 0)
		out := alloc_slot_addr(b, module, ty)
		void ms_cl_call(
			b, fn_id, [cx.vals[a.to_int()], cx.vals[bv.to_int()], buf, out], 0
		)
		cx.vals[i.to_uint64_wrapping()] = out
		return true
	}

	if op == MOP_STR_REPLACE {
		ex := bv.to_int()
		fn_id := rt_declare(
			rt, "msrt_string_replace", [CL_I64, CL_I64, CL_I64, CL_I64], CL_NO_RET
		)
		out := alloc_slot_addr(b, module, MIR_TY_STRING)
		void ms_cl_call(
			b,
			fn_id,
			[
				cx.vals[a.to_int()], cx.vals[f.extra[ex].to_int()],
				cx.vals[f.extra[ex + 1].to_int()], out
			],
			0,
		)
		cx.vals[i.to_uint64_wrapping()] = out
		return true
	}

	if op == MOP_STR_REPEAT {
		fn_id := rt_declare(
			rt, "msrt_string_repeat", [CL_I64, CL_I64, CL_I64], CL_NO_RET
		)
		out := alloc_slot_addr(b, module, MIR_TY_STRING)
		void ms_cl_call(b, fn_id, [cx.vals[a.to_int()], cx.vals[bv.to_int()], out], 0)
		cx.vals[i.to_uint64_wrapping()] = out
		return true
	}

	if op == MOP_STR_SCALAR_AT {
		ex := bv.to_int()
		fn_id := rt_declare(
			rt, "msrt_string_scalar_at", [CL_I64, CL_I64, CL_I8, CL_I64], CL_I64
		)
		rets := ms_cl_call(
			b,
			fn_id,
			[
				cx.vals[a.to_int()],
				cx.vals[f.extra[ex].to_int()],
				ms_cl_icmp(
					b, CL_NE, cx.vals[f.extra[ex + 2].to_int()],
					ms_cl_iconst(b, CL_I64, 0)
				),
				cx.vals[f.extra[ex + 1].to_int()],
			],
			1,
		)

		// Without a default the runtime posts a fault: leave at once.
		flag := ms_cl_load_mem(b, CL_I8, CL_NOTRAP, cx.unwind_ptr, 0)
		set := ms_cl_icmp(b, CL_NE, flag, ms_cl_iconst(b, CL_I8, 0))
		empty List[UInt32] := []
		go_on := ms_cl_block_new(b)
		ms_cl_brif(b, set, rt.leave_blk, empty, go_on, empty)
		ms_cl_enter(b, go_on)
		cx.vals[i.to_uint64_wrapping()] = rets[0]
		return true
	}

	if op == MOP_BYTES_VIEW {
		ex := bv.to_int()
		fn_id := rt_declare(
			rt, "msrt_bytes_view", [CL_I64, CL_I64, CL_I64, CL_I64], CL_NO_RET
		)
		out := alloc_slot_addr(b, module, MIR_TY_BYTES)
		void ms_cl_call(
			b,
			fn_id,
			[
				cx.vals[a.to_int()], cx.vals[f.extra[ex].to_int()],
				cx.vals[f.extra[ex + 1].to_int()], out
			],
			0,
		)
		cx.vals[i.to_uint64_wrapping()] = out
		return true
	}

	if op == MOP_BYTES_DECODE_UTF8 {
		fn_id := rt_declare(rt, "msrt_bytes_decode_utf8", [CL_I64, CL_I64], CL_I8)
		lay := type_layout(module, ty)
		out := zero_val(b, module, ty)
		str_out := ptr_add_const(b, out, lay.offsets[1])
		rets := ms_cl_call(b, fn_id, [cx.vals[a.to_int()], str_out], 1)
		ok_b := ms_cl_icmp(b, CL_NE, rets[0], ms_cl_iconst(b, CL_I8, 0))
		ms_cl_store(b, CL_NOTRAP_ALIGNED, ok_b, out, 0)
		cx.vals[i.to_uint64_wrapping()] = out
		return true
	}

	if op == MOP_STR_PARSE_INT {
		fn_id := rt_declare(rt, "msrt_string_parse_int", [CL_I64, CL_I64], CL_I8)
		lay := type_layout(module, ty)
		out := zero_val(b, module, ty)
		val_out := ptr_add_const(b, out, lay.offsets[1])
		rets := ms_cl_call(b, fn_id, [cx.vals[a.to_int()], val_out], 1)
		ok_b := ms_cl_icmp(b, CL_NE, rets[0], ms_cl_iconst(b, CL_I8, 0))
		ms_cl_store(b, CL_NOTRAP_ALIGNED, ok_b, out, 0)
		cx.vals[i.to_uint64_wrapping()] = out
		return true
	}

	if op == MOP_STR_INDEX_OF or op == MOP_STR_LAST_INDEX_OF {
		name := if op == MOP_STR_INDEX_OF {
			"msrt_string_index_of"
		} else {
			"msrt_string_last_index_of"
		}
		fn_id := rt_declare(rt, name, [CL_I64, CL_I64, CL_I64], CL_I8)
		lay := type_layout(module, ty)
		out := zero_val(b, module, ty)
		val_out := ptr_add_const(b, out, lay.offsets[1])
		rets := ms_cl_call(
			b, fn_id, [cx.vals[a.to_int()], cx.vals[bv.to_int()], val_out], 1
		)
		ok_b := ms_cl_icmp(b, CL_NE, rets[0], ms_cl_iconst(b, CL_I8, 0))
		ms_cl_store(b, CL_NOTRAP_ALIGNED, ok_b, out, 0)
		cx.vals[i.to_uint64_wrapping()] = out
		return true
	}

	if op == MOP_BYTES_INDEX_OF_BYTE {
		ex := bv.to_int()
		fn_id := rt_declare(
			rt, "msrt_bytes_index_of_byte", [CL_I64, CL_I64, CL_I64, CL_I64], CL_I8
		)
		lay := type_layout(module, ty)
		out := zero_val(b, module, ty)
		val_out := ptr_add_const(b, out, lay.offsets[1])
		rets := ms_cl_call(
			b,
			fn_id,
			[
				cx.vals[a.to_int()], cx.vals[f.extra[ex].to_int()],
				cx.vals[f.extra[ex + 1].to_int()], val_out
			],
			1,
		)
		ok_b := ms_cl_icmp(b, CL_NE, rets[0], ms_cl_iconst(b, CL_I8, 0))
		ms_cl_store(b, CL_NOTRAP_ALIGNED, ok_b, out, 0)
		cx.vals[i.to_uint64_wrapping()] = out
		return true
	}

	return false
}

fn list_elem_ty(module &MirModule, list_ty UInt32) UInt32 {
	if mir_is_bytes(list_ty) { return MIR_TY_UINT8 }

	if list_ty >= MIR_TY_LIST_BASE and list_ty < MIR_TY_MAP_BASE {
		idx := (list_ty - MIR_TY_LIST_BASE).to_int()
		if idx < module.list_elems.length().to_int_wrapping() {
			return module.list_elems[idx]
		}
	}

	return MIR_TY_INT
}

fn emit_list_elem_ptr(
	b UInt64, module &MirModule, var rt &ClRt, list_ptr, idx_val, elem_ty UInt32
) UInt32 {
	len_v := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, list_ptr, 8)

	// A negative index counts from the end; one still outside the list faults.
	wrapped := ms_cl_binary(b, CL_IADD, idx_val, len_v)
	outside := ms_cl_icmp(b, CL_UGE, idx_val, len_v)
	still := ms_cl_icmp(b, CL_UGE, wrapped, len_v)
	emit_bounds_trap(
		b, rt, ms_cl_binary(b, CL_BAND, outside, still), FAULT_INDEX, idx_val, len_v
	)

	idx := ms_cl_select(b, outside, wrapped, idx_val)
	data_ptr := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, list_ptr, 0)
	elem_sz := type_layout(module, elem_ty).size
	if elem_sz == 1 { return ms_cl_binary(b, CL_IADD, data_ptr, idx) }

	off := ms_cl_binary(b, CL_IMUL, idx, ms_cl_iconst(b, CL_I64, elem_sz.to_int()))
	return ms_cl_binary(b, CL_IADD, data_ptr, off)
}

fn emit_list_op(
	module &MirModule, f &MirFunc, var cx &ClFnCx, dt &ClDataTable, var rt &ClRt, i Int,
	op UInt8, ty, a, bv UInt32
) Bool {
	b := cx.b

	if op == MOP_LIST_NEW {
		cx.vals[i.to_uint64_wrapping()] = zero_val(b, module, ty)
		return true
	}

	if op == MOP_LIST_NEW_CAP {
		// A reserve is a hint: below 0 it reserves nothing, past 2^27 items it is
		// capped.
		elem_sz := type_layout(module, list_elem_ty(module, ty)).size
		lst := zero_val(b, module, ty)
		var cap = ms_cl_binary(
			b, CL_SMAX, cx.vals[a.to_int()], ms_cl_iconst(b, CL_I64, 0)
		)
		cap = ms_cl_binary(b, CL_SMIN, cap, ms_cl_iconst(b, CL_I64, 134217728))

		reserve_fn := rt_declare(
			rt, "ms_list_reserve", [CL_I64, CL_I64, CL_I64], CL_NO_RET
		)
		void ms_cl_call(
			b, reserve_fn, [lst, ms_cl_iconst(b, CL_I64, elem_sz.to_int()), cap], 0
		)
		cx.vals[i.to_uint64_wrapping()] = lst
		return true
	}

	if op == MOP_LIST_LEN {
		cx.vals[i.to_uint64_wrapping()] = ms_cl_load_mem(
			b, CL_I64, CL_NOTRAP_ALIGNED, cx.vals[a.to_int()], 8
		)
		return true
	}

	if op == MOP_LIST_APPEND {
		elem_ty := list_elem_ty(module, f.tys[a.to_int()])
		elem_sz := type_layout(module, elem_ty).size
		grow_fn := rt_declare(
			rt, "ms_list_extend_grow", [CL_I64, CL_I64, CL_I64], CL_I64
		)
		rets := ms_cl_call(
			b,
			grow_fn,
			[
				cx.vals[a.to_int()], ms_cl_iconst(b, CL_I64, elem_sz.to_int()),
				ms_cl_iconst(b, CL_I64, 1)
			],
			1,
		)
		store_val(b, module, elem_ty, cx.vals[bv.to_int()], rets[0], 0)
		return true
	}

	if op == MOP_LIST_GET {
		elem_ty := ty

		if (
			rt.runtime and i + 1 < f.ops.length().to_int_wrapping()
			and f.ops[i + 1] == MOP_UNWINDING
		) {
			list_ptr := cx.vals[a.to_int()]
			idx_val := cx.vals[bv.to_int()]
			len_v := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, list_ptr, 8)
			wrapped := ms_cl_binary(b, CL_IADD, idx_val, len_v)
			outside := ms_cl_icmp(b, CL_UGE, idx_val, len_v)
			still := ms_cl_icmp(b, CL_UGE, wrapped, len_v)
			oob := ms_cl_binary(b, CL_BAND, outside, still)
			empty List[UInt32] := []
			trap_blk := ms_cl_block_new(b)
			ok_blk := ms_cl_block_new(b)
			done_blk := ms_cl_block_new(b)
			r_cl_ty := if is_scalar_ty(elem_ty) { cl_scalar_ty(elem_ty) } else { CL_I64 }
			res_param := ms_cl_block_param_add(b, done_blk, r_cl_ty)
			ms_cl_brif(b, oob, trap_blk, empty, ok_blk, empty)
			ms_cl_cold(b, trap_blk)
			ms_cl_enter(b, trap_blk)
			void ms_cl_call(
				b, rt_declare(rt, "msrt_post_index", [CL_I64, CL_I64], CL_NO_RET),
				[idx_val, len_v], 0
			)

			zv := zero_val(b, module, elem_ty)
			ms_cl_jump(b, done_blk, [zv])
			ms_cl_enter(b, ok_blk)

			idx := ms_cl_select(b, outside, wrapped, idx_val)
			data_ptr := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, list_ptr, 0)
			elem_sz := type_layout(module, elem_ty).size
			ep := if elem_sz == 1 {
				ms_cl_binary(b, CL_IADD, data_ptr, idx)
			} else {
				ms_cl_binary(
					b,
					CL_IADD,
					data_ptr,
					ms_cl_binary(
						b, CL_IMUL, idx, ms_cl_iconst(b, CL_I64, elem_sz.to_int())
					),
				)
			}
			lv := load_val(b, module, elem_ty, ep, 0)
			ms_cl_jump(b, done_blk, [lv])
			ms_cl_enter(b, done_blk)
			cx.vals[i.to_uint64_wrapping()] = res_param
			return true
		}

		ep := emit_list_elem_ptr(
			b, module, rt, cx.vals[a.to_int()], cx.vals[bv.to_int()], elem_ty
		)
		load_into(cx, b, module, i, elem_ty, ep, 0)
		return true
	}

	if op == MOP_LIST_ELEM_ADDR {
		base_ty := f.tys[a.to_int()]
		elem_ty := ty

		if is_c_struct(module, base_ty) {
			arr_len := (
				module
				.structs[(base_ty - MIR_TY_STRUCT_BASE).to_int()]
				.field_types
				.length()
			)
			len_v := ms_cl_iconst(b, CL_I64, arr_len.to_int_wrapping())
			idx_v := cx.vals[bv.to_int()]
			oob := ms_cl_icmp(b, CL_UGE, idx_v, len_v)
			emit_bounds_trap(b, rt, oob, FAULT_INDEX, idx_v, len_v)

			elem_sz := type_layout(module, elem_ty).size.to_int()
			off := ms_cl_binary(b, CL_IMUL, idx_v, ms_cl_iconst(b, CL_I64, elem_sz))
			cx.vals[i.to_uint64_wrapping()] = ms_cl_binary(
				b, CL_IADD, cx.vals[a.to_int()], off
			)
			return true
		}

		cx.vals[i.to_uint64_wrapping()] = emit_list_elem_ptr(
			b, module, rt, cx.vals[a.to_int()], cx.vals[bv.to_int()], elem_ty
		)
		return true
	}

	if op == MOP_LIST_SET {
		ex := bv.to_int()
		elem_ty := list_elem_ty(module, f.tys[a.to_int()])

		if (
			rt.runtime and i + 1 < f.ops.length().to_int_wrapping()
			and f.ops[i + 1] == MOP_UNWINDING
		) {
			list_ptr := cx.vals[a.to_int()]
			idx_val := cx.vals[f.extra[ex].to_int()]
			val_v := cx.vals[f.extra[ex + 1].to_int()]
			len_v := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, list_ptr, 8)
			wrapped := ms_cl_binary(b, CL_IADD, idx_val, len_v)
			outside := ms_cl_icmp(b, CL_UGE, idx_val, len_v)
			still := ms_cl_icmp(b, CL_UGE, wrapped, len_v)
			oob := ms_cl_binary(b, CL_BAND, outside, still)
			empty List[UInt32] := []
			trap_blk := ms_cl_block_new(b)
			ok_blk := ms_cl_block_new(b)
			done_blk := ms_cl_block_new(b)
			var res_param UInt32 = 0

			if ty != MIR_TY_VOID {
				r_cl_ty := if is_scalar_ty(ty) { cl_scalar_ty(ty) } else { CL_I64 }
				res_param = ms_cl_block_param_add(b, done_blk, r_cl_ty)
			}

			ms_cl_brif(b, oob, trap_blk, empty, ok_blk, empty)
			ms_cl_cold(b, trap_blk)
			ms_cl_enter(b, trap_blk)
			void ms_cl_call(
				b,
				rt_declare(
					rt, "msrt_post_list_index", [CL_I64, CL_I64, CL_I64], CL_NO_RET
				),
				[ms_cl_iconst(b, CL_I64, 2), idx_val, len_v],
				0,
			)

			if ty != MIR_TY_VOID {
				zv := zero_val(b, module, ty)
				ms_cl_jump(b, done_blk, [zv])
			} else {
				ms_cl_jump(b, done_blk, empty)
			}

			ms_cl_enter(b, ok_blk)

			idx := ms_cl_select(b, outside, wrapped, idx_val)
			data_ptr := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, list_ptr, 0)
			elem_sz := type_layout(module, elem_ty).size
			ep := if elem_sz == 1 {
				ms_cl_binary(b, CL_IADD, data_ptr, idx)
			} else {
				ms_cl_binary(
					b,
					CL_IADD,
					data_ptr,
					ms_cl_binary(
						b, CL_IMUL, idx, ms_cl_iconst(b, CL_I64, elem_sz.to_int())
					),
				)
			}

			if ty != MIR_TY_VOID {
				old_v := load_val(b, module, ty, ep, 0)
				store_val(b, module, elem_ty, val_v, ep, 0)
				ms_cl_jump(b, done_blk, [old_v])
			} else {
				store_val(b, module, elem_ty, val_v, ep, 0)
				ms_cl_jump(b, done_blk, empty)
			}

			ms_cl_enter(b, done_blk)
			if ty != MIR_TY_VOID {
				cx.vals[i.to_uint64_wrapping()] = res_param
			}
			return true
		}

		ep := emit_list_elem_ptr(
			b, module, rt, cx.vals[a.to_int()], cx.vals[f.extra[ex].to_int()], elem_ty
		)
		if ty != MIR_TY_VOID {
			load_into(cx, b, module, i, ty, ep, 0)
		}
		store_val(b, module, elem_ty, cx.vals[f.extra[ex + 1].to_int()], ep, 0)
		return true
	}

	if op == MOP_LIST_CLEAR {
		ms_cl_store(
			b, CL_NOTRAP_ALIGNED, ms_cl_iconst(b, CL_I64, 0), cx.vals[a.to_int()], 8
		)
		return true
	}

	if op == MOP_LIST_POP {
		list_ptr := cx.vals[a.to_int()]
		elem_ty := list_elem_ty(module, f.tys[a.to_int()])
		lay := type_layout(module, ty)
		out := zero_val(b, module, ty)
		len_v := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, list_ptr, 8)
		is_z := ms_cl_icmp(b, CL_EQ, len_v, ms_cl_iconst(b, CL_I64, 0))
		empty List[UInt32] := []
		done_blk := ms_cl_block_new(b)
		pop_blk := ms_cl_block_new(b)
		ms_cl_brif(b, is_z, done_blk, empty, pop_blk, empty)
		ms_cl_enter(b, pop_blk)

		new_len := ms_cl_binary(b, CL_ISUB, len_v, ms_cl_iconst(b, CL_I64, 1))
		ms_cl_store(b, CL_NOTRAP_ALIGNED, new_len, list_ptr, 8)

		data_ptr := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, list_ptr, 0)
		elem_sz := type_layout(module, elem_ty).size
		off := ms_cl_binary(
			b, CL_IMUL, new_len, ms_cl_iconst(b, CL_I64, elem_sz.to_int())
		)
		ep := ms_cl_binary(b, CL_IADD, data_ptr, off)
		ev := load_val(b, module, elem_ty, ep, 0)

		if elem_ty == ty {
			// A list of optionals pops an optional: the element is the answer.
			store_val(b, module, elem_ty, ev, out, 0)
		} else if is_boxed_opt(module, ty) {
			store_boxed_some(b, module, rt, ty, ev, out)
		} else {
			ms_cl_store(b, CL_NOTRAP_ALIGNED, ms_cl_iconst(b, CL_I8, 1), out, 0)
			store_val(b, module, elem_ty, ev, out, lay.offsets[1])
		}

		ms_cl_jump(b, done_blk, empty)
		ms_cl_enter(b, done_blk)
		cx.vals[i.to_uint64_wrapping()] = out
		return true
	}

	if op == MOP_LIST_JOIN {
		elem_ty := list_elem_ty(module, f.tys[a.to_int()])
		ed := ms_cl_data_addr(b, type_desc_data_id(dt, elem_ty))
		fn_id := rt_declare(
			rt, "msrt_list_join_fast", [CL_I64, CL_I64, CL_I64, CL_I64], CL_I8
		)
		out := alloc_slot_addr(b, module, MIR_TY_STRING)
		void ms_cl_call(
			b, fn_id, [cx.vals[a.to_int()], ed, cx.vals[bv.to_int()], out], 1
		)
		cx.vals[i.to_uint64_wrapping()] = out
		return true
	}

	// The Debug build does not free what it owns, so a copy of the value is the value.
	if op == MOP_VALUE_COPY {
		if not type_needs_drop(module, ty) {
			cx.vals[i.to_uint64_wrapping()] = cx.vals[a.to_int()]
			return true
		}

		src := spill_to_ptr(b, module, ty, cx.vals[a.to_int()])
		out := alloc_slot_addr(b, module, ty)
		desc := ms_cl_data_addr(b, type_desc_data_id(dt, ty))
		fn_id := rt_declare(rt, "msrt_slot_copy", [CL_I64, CL_I64, CL_I64], CL_NO_RET)
		void ms_cl_call(b, fn_id, [desc, src, out], 0)
		cx.vals[i.to_uint64_wrapping()] = if is_scalar_ty(ty) {
			load_val(b, module, ty, out, 0)
		} else {
			out
		}
		return true
	}

	if op == MOP_LIST_CLONE {
		elem_ty := list_elem_ty(module, f.tys[a.to_int()])
		ed := ms_cl_data_addr(b, type_desc_data_id(dt, elem_ty))
		fn_id := rt_declare(rt, "msrt_list_clone", [CL_I64, CL_I64, CL_I64], CL_NO_RET)
		out := alloc_slot_addr(b, module, ty)
		void ms_cl_call(b, fn_id, [cx.vals[a.to_int()], ed, out], 0)
		cx.vals[i.to_uint64_wrapping()] = out
		return true
	}

	if op == MOP_LIST_EXTEND {
		elem_ty := list_elem_ty(module, f.tys[a.to_int()])
		ed := ms_cl_data_addr(b, type_desc_data_id(dt, elem_ty))
		fn_id := rt_declare(rt, "msrt_list_extend", [CL_I64, CL_I64, CL_I64], CL_NO_RET)
		void ms_cl_call(b, fn_id, [cx.vals[a.to_int()], ed, cx.vals[bv.to_int()]], 0)
		return true
	}

	if op == MOP_LIST_SORT {
		elem_ty := list_elem_ty(module, f.tys[a.to_int()])
		cmp_id := if elem_ty == MIR_TY_STRING {
			rt.cmp_str_id
		} else {
			rt.scalar_cmps.get(elem_ty) or 0
		}

		if elem_ty == MIR_TY_STRING or rt.scalar_cmps.contains(elem_ty) {
			fn_id := rt_declare(
				rt, "msrt_list_sort_in_place", [CL_I64, CL_I64, CL_I64, CL_I64],
				CL_NO_RET
			)
			ed := ms_cl_data_addr(b, type_desc_data_id(dt, elem_ty))
			cmp := ms_cl_func_addr(b, cmp_id)
			void ms_cl_call(
				b, fn_id, [cx.vals[a.to_int()], ed, cmp, ms_cl_iconst(b, CL_I64, 0)], 0
			)
		} else {
			fn_id := rt_declare(rt, "msrt_list_sort_ints", [CL_I64, CL_I64], CL_NO_RET)
			void ms_cl_call(
				b, fn_id, [cx.vals[a.to_int()], ms_cl_iconst(b, CL_I64, 0)], 0
			)
		}

		return true
	}

	if op == MOP_LIST_SORT_CMP {
		elem_ty := list_elem_ty(module, f.tys[a.to_int()])
		fn_id := rt_declare(
			rt, "msrt_list_sort_in_place", [CL_I64, CL_I64, CL_I64, CL_I64], CL_NO_RET
		)
		ed := ms_cl_data_addr(b, type_desc_data_id(dt, elem_ty))
		cmp := ms_cl_func_addr(b, sort_thunk(rt, elem_ty))
		void ms_cl_call(
			b, fn_id, [cx.vals[a.to_int()], ed, cmp, cx.vals[bv.to_int()]], 0
		)
		return true
	}

	if op == MOP_LIST_REMOVE {
		elem_ty := list_elem_ty(module, f.tys[a.to_int()])
		ed := ms_cl_data_addr(b, type_desc_data_id(dt, elem_ty))

		if ty != MIR_TY_VOID {
			taken := alloc_slot_addr(b, module, f.tys[a.to_int()])
			fn_id := rt_declare(
				rt, "msrt_list_remove_take", [CL_I64, CL_I64, CL_I64, CL_I64], CL_NO_RET
			)
			void ms_cl_call(
				b, fn_id, [cx.vals[a.to_int()], ed, cx.vals[bv.to_int()], taken], 0
			)

			dp := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, taken, 0)
			has_dp := ms_cl_icmp(b, CL_NE, dp, ms_cl_iconst(b, CL_I64, 0))
			empty List[UInt32] := []
			load_blk := ms_cl_block_new(b)
			nil_blk := ms_cl_block_new(b)
			done_blk := ms_cl_block_new(b)
			r_cl_ty := if is_scalar_ty(ty) { cl_scalar_ty(ty) } else { CL_I64 }
			res_param := ms_cl_block_param_add(b, done_blk, r_cl_ty)
			ms_cl_brif(b, has_dp, load_blk, empty, nil_blk, empty)
			ms_cl_enter(b, load_blk)

			lv := load_val(b, module, ty, dp, 0)
			void ms_cl_call(b, rt_free(rt), [dp], 0)
			ms_cl_jump(b, done_blk, [lv])
			ms_cl_enter(b, nil_blk)

			zv := zero_val(b, module, ty)
			ms_cl_jump(b, done_blk, [zv])
			ms_cl_enter(b, done_blk)
			cx.vals[i.to_uint64_wrapping()] = res_param
			return true
		}

		fn_id := rt_declare(rt, "msrt_list_remove", [CL_I64, CL_I64, CL_I64], CL_NO_RET)
		void ms_cl_call(b, fn_id, [cx.vals[a.to_int()], ed, cx.vals[bv.to_int()]], 0)
		return true
	}

	if op == MOP_LIST_INSERT {
		ex := bv.to_int()
		elem_ty := list_elem_ty(module, f.tys[a.to_int()])
		ed := ms_cl_data_addr(b, type_desc_data_id(dt, elem_ty))
		slot := alloc_slot_addr(b, module, elem_ty)
		store_val(b, module, elem_ty, cx.vals[f.extra[ex + 1].to_int()], slot, 0)

		fn_id := rt_declare(
			rt, "msrt_list_insert", [CL_I64, CL_I64, CL_I64, CL_I64], CL_NO_RET
		)
		void ms_cl_call(
			b, fn_id, [cx.vals[a.to_int()], ed, cx.vals[f.extra[ex].to_int()], slot], 0
		)
		return true
	}

	if op == MOP_LIST_SPLICE {
		ex := bv.to_int()
		lty := f.tys[a.to_int()]
		elem_ty := list_elem_ty(module, lty)
		ed := ms_cl_data_addr(b, type_desc_data_id(dt, elem_ty))
		start_v := cx.vals[f.extra[ex].to_int()]
		count_v := cx.vals[f.extra[ex + 1].to_int()]
		repl_ptr := spill_to_ptr(b, module, lty, cx.vals[f.extra[ex + 2].to_int()])

		if ty != MIR_TY_VOID {
			out := zero_val(b, module, ty)
			fn_id := rt_declare(
				rt, "msrt_list_splice_take",
				[CL_I64, CL_I64, CL_I64, CL_I64, CL_I64, CL_I64], CL_NO_RET
			)
			void ms_cl_call(
				b, fn_id, [cx.vals[a.to_int()], ed, start_v, count_v, repl_ptr, out], 0
			)
			cx.vals[i.to_uint64_wrapping()] = out
			return true
		}

		fn_id := rt_declare(
			rt, "msrt_list_splice", [CL_I64, CL_I64, CL_I64, CL_I64, CL_I64], CL_NO_RET
		)
		void ms_cl_call(
			b, fn_id, [cx.vals[a.to_int()], ed, start_v, count_v, repl_ptr], 0
		)
		return true
	}

	if op == MOP_LIST_REPEAT {
		elem_ty := list_elem_ty(module, f.tys[a.to_int()])
		ed := ms_cl_data_addr(b, type_desc_data_id(dt, elem_ty))
		fn_id := rt_declare(
			rt, "msrt_list_repeat", [CL_I64, CL_I64, CL_I64, CL_I64], CL_NO_RET
		)
		out := alloc_slot_addr(b, module, ty)
		void ms_cl_call(
			b, fn_id, [cx.vals[a.to_int()], ed, cx.vals[bv.to_int()], out], 0
		)
		cx.vals[i.to_uint64_wrapping()] = out
		return true
	}

	return false
}

fn map_kv_types(module &MirModule, map_ty UInt32) List[UInt32] {
	if map_ty >= MIR_TY_MAP_BASE {
		idx := map_or_set_idx(map_ty)
		if idx < module.map_keys.length().to_int_wrapping() {
			return [module.map_keys[idx], module.map_vals[idx]]
		}
	}

	return [MIR_TY_INT, MIR_TY_INT]
}

fn emit_map_op(
	module &MirModule, f &MirFunc, var cx &ClFnCx, dt &ClDataTable, var rt &ClRt, i Int,
	op UInt8, ty, a, bv UInt32
) Bool {
	b := cx.b

	if op == MOP_MAP_NEW {
		cx.vals[i.to_uint64_wrapping()] = zero_val(b, module, ty)
		return true
	}

	if op == MOP_MAP_LEN {
		cx.vals[i.to_uint64_wrapping()] = ms_cl_load_mem(
			b, CL_I64, CL_NOTRAP_ALIGNED, cx.vals[a.to_int()], 16
		)
		return true
	}

	if (
		op != MOP_MAP_SET and op != MOP_MAP_UPDATE and op != MOP_MAP_ELEM_ADDR
		and op != MOP_MAP_GET and op != MOP_MAP_CONTAINS and op != MOP_MAP_CLEAR
		and op != MOP_MAP_REMOVE and op != MOP_MAP_CLONE and op != MOP_MAP_KEYS
		and op != MOP_MAP_VALUES
	) {
		return false
	}

	kv := map_kv_types(module, f.tys[a.to_int()])
	key_ty := kv[0]
	val_ty := kv[1]
	kd := ms_cl_data_addr(b, type_desc_data_id(dt, key_ty))
	vd := ms_cl_data_addr(b, type_desc_data_id(dt, val_ty))
	mp := cx.vals[a.to_int()]

	if op == MOP_MAP_ELEM_ADDR {
		kp := spill_to_ptr(b, module, key_ty, cx.vals[bv.to_int()])
		probe := rt_declare(
			rt, "msrt_map_get_ptr", [CL_I64, CL_I64, CL_I64, CL_I64], CL_I64
		)
		cx.vals[i.to_uint64_wrapping()] = ms_cl_call(b, probe, [mp, kd, vd, kp], 1)[0]
		return true
	}

	if op == MOP_MAP_UPDATE {
		ex := bv.to_int()
		kp := spill_to_ptr(b, module, key_ty, cx.vals[f.extra[ex].to_int()])
		probe := rt_declare(
			rt, "msrt_map_get_ptr", [CL_I64, CL_I64, CL_I64, CL_I64], CL_I64
		)
		entry := ms_cl_call(b, probe, [mp, kd, vd, kp], 1)[0]
		closure := cx.vals[f.extra[ex + 2].to_int()]
		empty List[UInt32] := []
		hit_blk := ms_cl_block_new(b)
		miss_blk := ms_cl_block_new(b)
		done_blk := ms_cl_block_new(b)
		absent := ms_cl_icmp(b, CL_EQ, entry, ms_cl_iconst(b, CL_I64, 0))
		ms_cl_brif(b, absent, miss_blk, empty, hit_blk, empty)

		// A present key: the change runs on the value in its entry.
		ms_cl_enter(b, hit_blk)

		old := load_val(b, module, val_ty, entry, 0)
		changed := call_change(module, rt.c, b, closure, val_ty, old)
		store_val(b, module, val_ty, changed, entry, 0)

		if type_needs_drop(module, val_ty) {
			ip := spill_to_ptr(b, module, val_ty, cx.vals[f.extra[ex + 1].to_int()])
			drop_fn := rt_declare(rt, "msrt_slot_drop", [CL_I64, CL_I64], CL_NO_RET)
			void ms_cl_call(b, drop_fn, [vd, ip], 0)
		}

		ms_cl_jump(b, done_blk, empty)

		// An absent key: the runtime adds the changed initial value.
		ms_cl_enter(b, miss_blk)

		first := call_change(
			module, rt.c, b, closure, val_ty, cx.vals[f.extra[ex + 1].to_int()]
		)
		vp := spill_to_ptr(b, module, val_ty, first)
		var stored_kp = kp

		if type_needs_drop(module, key_ty) {
			copy_ptr := alloc_slot_addr(b, module, key_ty)
			copy_fn := rt_declare(
				rt, "msrt_slot_copy", [CL_I64, CL_I64, CL_I64], CL_NO_RET
			)
			void ms_cl_call(b, copy_fn, [kd, kp, copy_ptr], 0)
			stored_kp = copy_ptr
		}

		add := rt_declare(
			rt, "msrt_map_add", [CL_I64, CL_I64, CL_I64, CL_I64, CL_I64], CL_NO_RET
		)
		void ms_cl_call(b, add, [mp, kd, vd, stored_kp, vp], 0)
		ms_cl_jump(b, done_blk, empty)
		ms_cl_enter(b, done_blk)
		return true
	}

	if op == MOP_MAP_SET {
		ex := bv.to_int()
		kp := spill_to_ptr(b, module, key_ty, cx.vals[f.extra[ex].to_int()])
		vp := spill_to_ptr(b, module, val_ty, cx.vals[f.extra[ex + 1].to_int()])

		if ty != MIR_TY_VOID {
			out := zero_val(b, module, ty)
			fn_id := rt_declare(
				rt, "msrt_map_add_take",
				[CL_I64, CL_I64, CL_I64, CL_I64, CL_I64, CL_I64], CL_NO_RET
			)
			void ms_cl_call(b, fn_id, [mp, kd, vd, kp, vp, out], 0)
			cx.vals[i.to_uint64_wrapping()] = out
			return true
		}

		fn_id := rt_declare(
			rt, "msrt_map_add", [CL_I64, CL_I64, CL_I64, CL_I64, CL_I64], CL_NO_RET
		)
		void ms_cl_call(b, fn_id, [mp, kd, vd, kp, vp], 0)
		return true
	}

	if op == MOP_MAP_GET {
		kp := spill_to_ptr(b, module, key_ty, cx.vals[bv.to_int()])
		out := zero_val(b, module, ty)
		probe := rt_declare(
			rt, "msrt_map_get_ptr", [CL_I64, CL_I64, CL_I64, CL_I64], CL_I64
		)
		ptr := ms_cl_call(b, probe, [mp, kd, vd, kp], 1)[0]
		ok_b := ms_cl_icmp(b, CL_NE, ptr, ms_cl_iconst(b, CL_I64, 0))
		empty List[UInt32] := []
		some_blk := ms_cl_block_new(b)
		done_blk := ms_cl_block_new(b)
		ms_cl_brif(b, ok_b, some_blk, empty, done_blk, empty)
		ms_cl_enter(b, some_blk)

		if val_ty == ty {
			vsz := type_layout(module, ty).size
			if vsz > 0 { ms_cl_copy(b, out, ptr, vsz) }
		} else if is_boxed_opt(module, ty) {
			inner := ty - MIR_TY_NULLABLE_BASE
			store_boxed_some(b, module, rt, ty, load_val(b, module, inner, ptr, 0), out)
		} else {
			lay := type_layout(module, ty)
			ms_cl_store(b, CL_NOTRAP_ALIGNED, ms_cl_iconst(b, CL_I8, 1), out, 0)

			vsz := type_layout(module, val_ty).size
			if vsz > 0 {
				ms_cl_copy(b, ptr_add_const(b, out, lay.offsets[1]), ptr, vsz)
			}
		}

		ms_cl_jump(b, done_blk, empty)
		ms_cl_enter(b, done_blk)
		cx.vals[i.to_uint64_wrapping()] = out
		return true
	}

	if op == MOP_MAP_CONTAINS {
		kp := spill_to_ptr(b, module, key_ty, cx.vals[bv.to_int()])
		fn_id := rt_declare(
			rt, "msrt_map_contains", [CL_I64, CL_I64, CL_I64, CL_I64], CL_I8
		)
		rets := ms_cl_call(b, fn_id, [mp, kd, vd, kp], 1)
		cx.vals[i.to_uint64_wrapping()] = ms_cl_icmp(
			b, CL_NE, rets[0], ms_cl_iconst(b, CL_I8, 0)
		)
		return true
	}

	if op == MOP_MAP_CLEAR {
		if ty != MIR_TY_VOID {
			out := zero_val(b, module, ty)
			fn_id := rt_declare(
				rt, "msrt_map_clear_take", [CL_I64, CL_I64, CL_I64, CL_I64], CL_NO_RET
			)
			void ms_cl_call(b, fn_id, [mp, kd, vd, out], 0)
			cx.vals[i.to_uint64_wrapping()] = out
			return true
		}

		fn_id := rt_declare(rt, "msrt_map_clear", [CL_I64, CL_I64, CL_I64], CL_NO_RET)
		void ms_cl_call(b, fn_id, [mp, kd, vd], 0)
		return true
	}

	if op == MOP_MAP_REMOVE {
		kp := spill_to_ptr(b, module, key_ty, cx.vals[bv.to_int()])

		if ty != MIR_TY_VOID {
			out := zero_val(b, module, ty)
			fn_id := rt_declare(
				rt, "msrt_map_remove_take", [CL_I64, CL_I64, CL_I64, CL_I64, CL_I64],
				CL_NO_RET
			)
			void ms_cl_call(b, fn_id, [mp, kd, vd, kp, out], 0)
			cx.vals[i.to_uint64_wrapping()] = out
			return true
		}

		fn_id := rt_declare(
			rt, "msrt_map_remove", [CL_I64, CL_I64, CL_I64, CL_I64], CL_NO_RET
		)
		void ms_cl_call(b, fn_id, [mp, kd, vd, kp], 0)
		return true
	}

	name := if op == MOP_MAP_CLONE {
		"msrt_map_copy"
	} else if op == MOP_MAP_KEYS {
		"msrt_map_keys"
	} else {
		"msrt_map_values"
	}
	fn_id := rt_declare(rt, name, [CL_I64, CL_I64, CL_I64, CL_I64], CL_NO_RET)
	out := alloc_slot_addr(b, module, ty)
	void ms_cl_call(b, fn_id, [mp, kd, vd, out], 0)
	cx.vals[i.to_uint64_wrapping()] = out
	return true
}

// A zeroed word to point a native at in place of a `Void` value.
fn zero_slot(b UInt64) UInt32 {
	slot := ms_cl_stack_slot(b, 8, 3)
	addr := ms_cl_stack_addr(b, slot, 0)
	ms_cl_store(b, CL_NOTRAP_ALIGNED, ms_cl_iconst(b, CL_I64, 0), addr, 0)
	return addr
}

// A closure the runtime runs: a heap object holding a 16-byte header (a drop hook and
// the code that runs it) and the closure pair, which the runtime frees through the
// hook.
fn emit_native_closure(
	b UInt64, module &MirModule, var rt &ClRt, closure, fn_ty UInt32
) UInt32 {
	obj := ms_cl_call(b, rt_malloc(rt), [ms_cl_iconst(b, CL_I64, 40)], 1)[0]
	ms_cl_store(b, CL_NOTRAP_ALIGNED, ms_cl_iconst(b, CL_I64, 0), obj, 0)

	drop := ms_cl_func_addr(b, rt.closure_drop_id)
	ms_cl_store(b, CL_NOTRAP_ALIGNED, drop, obj, 8)

	fn_idx := (fn_ty - MIR_TY_FN_BASE).to_int()
	run_id := if fn_idx < module.fn_arg_is_word.length().to_int_wrapping() and module.fn_arg_is_word[
		fn_idx
	] {
		rt.closure_run_word_id
	} else {
		rt.closure_run_id
	}
	run := ms_cl_func_addr(b, run_id)
	ms_cl_store(b, CL_NOTRAP_ALIGNED, run, obj, 16)
	ms_cl_copy(b, ptr_add_const(b, obj, 24), closure, 16)
	return obj
}

fn emit_native_opt_closure(
	b UInt64, module &MirModule, rt &ClRt, opt_ptr, opt_ty, inner_ty UInt32
) UInt32 {
	lay := type_layout(module, opt_ty)
	has := ms_cl_load_mem(b, CL_I8, CL_NOTRAP_ALIGNED, opt_ptr, 0)
	slot := ms_cl_stack_slot(b, 40, 3)
	obj := ms_cl_stack_addr(b, slot, 0)
	ms_cl_store(b, CL_NOTRAP_ALIGNED, ms_cl_iconst(b, CL_I64, 0), obj, 0)
	ms_cl_store(b, CL_NOTRAP_ALIGNED, ms_cl_iconst(b, CL_I64, 0), obj, 8)

	fn_idx := (inner_ty - MIR_TY_FN_BASE).to_int()
	argc := if fn_idx < module.fn_param_counts.length().to_int_wrapping() {
		module.fn_param_counts[fn_idx]
	} else {
		1
	}
	run_id := if argc == 2 {
		rt.closure_run_pair_id
	} else if argc == 4 {
		rt.closure_run_entry_id
	} else {
		rt.closure_run_id
	}
	run := ms_cl_func_addr(b, run_id)
	ms_cl_store(b, CL_NOTRAP_ALIGNED, run, obj, 16)
	ms_cl_copy(
		b, ptr_add_const(b, obj, 24), ptr_add_const(b, opt_ptr, lay.offsets[1]), 16
	)

	is_some := ms_cl_icmp(b, CL_NE, has, ms_cl_iconst(b, CL_I8, 0))
	return ms_cl_select(b, is_some, obj, ms_cl_iconst(b, CL_I64, 0))
}

// The import of a native, declared where it is first called with the signature of that
// call. Every instance of a generic native is the one runtime function.
fn extern_id(module &MirModule, var rt &ClRt, callee &MirFunc, described Bool) UInt32 {
	symbol := if described { native_symbol(callee.name) } else { callee.name.clone() }
	cached := rt.funcs.get(symbol)
	if cached != null { return cached }

	sig := if c_sig_needed(module, callee) {
		declare_c_sig(rt.c, module, callee)
	} else {
		declare_extern_sig(rt.c, module, callee)
	}
	fid := ms_cl_declare_func(rt.c, symbol, sig, CL_IMPORT)
	rt.funcs[symbol] = fid
	return fid
}

// Calls a native. The instances of a generic native share one declaration whose
// signature is the first instance's, so each call states its own signature and goes
// through the address.
fn call_native(
	b UInt64, module &MirModule, rt &ClRt, callee &MirFunc, callee_id UInt32,
	described Bool, args &List[UInt32], nrets UInt32
) List[UInt32] {
	if not described { return ms_cl_call(b, callee_id, args, nrets) }

	sig := declare_extern_sig(rt.c, module, callee)
	return ms_cl_call_indirect(b, sig, ms_cl_func_addr(b, callee_id), args, nrets)
}

fn append_raw_nullable_arg(
	b UInt64, module &MirModule, nty, ptr UInt32, var cargs &List[UInt32]
) Void {
	inner_id := nty - MIR_TY_NULLABLE_BASE
	lay := type_layout(module, nty)
	has := ms_cl_load_mem(b, CL_I8, CL_NOTRAP_ALIGNED, ptr, 0)
	cargs.append(has)

	if is_extern_direct(inner_id) {
		iv := load_val(b, module, inner_id, ptr, lay.offsets[1])
		cargs.append(iv)
	} else if is_int_record(module, inner_id) or is_unit_enum(module, inner_id) {
		// A record of one `Int` (`Duration?`) or unit enum (`RoundingMode?`) passes
		// that `Int`.
		word := ptr_add_const(b, ptr, lay.offsets[1])
		cargs.append(ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, word, 0))
	} else {
		cargs.append(ptr_add_const(b, ptr, lay.offsets[1]))
	}
}

fn emit_extern_call(
	module &MirModule, f &MirFunc, var cx &ClFnCx, dt &ClDataTable, var rt &ClRt, i Int,
	ty, a, bv UInt32
) Void {
	b := cx.b
	callee := module.funcs[a.to_int()]
	ex := bv.to_int()
	var argc = f.extra[ex].to_int()

	if callee.variadic {
		v_args := (0..argc).map(v_ai => cx.vals[f.extra[ex + 1 + v_ai].to_int()])
		out := if is_word_ty(module, ty) { zero_val(b, module, ty) } else { 0 }
		v := emit_variadic_call(
			b, rt.c, module, callee, extern_id(module, rt, callee, false), v_args, ty,
			out
		)
		cx.vals[i.to_uint64_wrapping()] = if out != 0 { out } else { v }
		return
	}

	// A call through a `CFn`: the first argument is the address, the rest are C's.
	if callee.c_indirect {
		c_args := (1..argc).map(c_ai => cx.vals[f.extra[ex + 1 + c_ai].to_int()])
		out := if is_c_struct(module, ty) or is_word_ty(module, ty) or is_nullable_word_struct(
			module, ty
		) {
			zero_val(b, module, ty)
		} else {
			0
		}
		v := emit_c_call(
			b, module, callee, 0, c_args, ty, out, declare_c_sig(rt.c, module, callee),
			cx.vals[f.extra[ex + 1].to_int()]
		)
		cx.vals[i.to_uint64_wrapping()] = if out != 0 { out } else { v }
		return
	}

	if c_sig_needed(module, callee) {
		c_args := (0..argc).map(c_ai => cx.vals[f.extra[ex + 1 + c_ai].to_int()])
		out := if is_c_struct(module, ty) or is_word_ty(module, ty) or is_nullable_word_struct(
			module, ty
		) {
			zero_val(b, module, ty)
		} else {
			0
		}
		v := emit_c_call(
			b, module, callee, extern_id(module, rt, callee, false), c_args, ty, out, 0,
			0
		)
		cx.vals[i.to_uint64_wrapping()] = if out != 0 { out } else { v }
		return
	}

	var cargs = List[UInt32]()
	tree := (
		mir_is_result(ty) and native_symbol(callee.name) == "msstd_json_decode"
		and is_json_tree(module, result_ok_type(module, ty))
	)
	kinds := described_kinds(
		module, if tree { "msstd_json_parse_tree" } else { callee.name.clone() }
	)
	described := not tree and not kinds.is_empty()
	callee_id := if tree {
		dt.json_parse_tree_fn
	} else {
		extern_id(module, rt, callee, described)
	}
	if tree { argc -= 1 }

	limit := described_count(kinds, ty)
	var ki = 0
	var has_addressed = false
	var addressed = MIR_TY_VOID

	// The first collection operand: what an element, key or value descriptor describes.
	var coll_ty = MIR_TY_VOID

	for ai in 0..argc {
		arg_id := f.extra[ex + 1 + ai]
		is_var := (
			ai < callee.param_is_var.length().to_int_wrapping()
			and callee.param_is_var[ai]
		)
		pty := if ai < callee.local_types.length().to_int_wrapping() {
			callee.local_types[ai]
		} else {
			f.tys[arg_id.to_int()]
		}
		av := cx.vals[arg_id.to_int()]

		// A generic native's type descriptors come before the operand they describe.
		while (
			ki < limit
			and (
				kinds[ki] == NS_VALUE_DESC or kinds[ki] == NS_SHAPE
				or kinds[ki] == NS_TREE_CTOR or is_collection_desc(kinds[ki])
			)
		) {
			if kinds[ki] == NS_TREE_CTOR {
				cargs.append(
					ms_cl_func_addr(
						b, dt.tree_ctor_fns[result_ok_type(module, ty)]
					)
				)
			} else if kinds[ki] == NS_SHAPE {
				addr_idx := shape_addr_in_param(kinds)
				st := if addr_idx >= 0 and addr_idx < callee.param_count.to_int() {
					callee.local_types[addr_idx]
				} else {
					described_type(module, has_addressed, addressed, ty)
				}
				cargs.append(ms_cl_data_addr(b, shape_table_data_id(dt, st)))
			} else {
				dty := if is_collection_desc(kinds[ki]) {
					collection_desc_type(module, kinds[ki], coll_ty)
				} else {
					described_type(module, has_addressed, addressed, ty)
				}
				cargs.append(ms_cl_data_addr(b, type_desc_data_id(dt, dty)))
			}

			ki += 1
		}

		if coll_ty == MIR_TY_VOID and is_collection_ty(pty) { coll_ty = pty }

		raw_record := is_raw_record(kinds, ki, limit, pty)
		span := kind_span(module, kinds, ki, limit, pty)
		by_address := (
			ki < limit and (kinds[ki] == NS_ADDR_MUT or kinds[ki] == NS_ADDR_IN)
		)
		ki += span

		if raw_record {
			st := module.structs[(pty - MIR_TY_STRUCT_BASE).to_int()]
			st_lay := type_layout(module, pty)

			for fi in 0..st.field_types.length().to_int_wrapping() {
				f_ptr := ptr_add_const(b, av, st_lay.offsets[fi])
				append_raw_nullable_arg(b, module, st.field_types[fi], f_ptr, cargs)
			}
		} else if pty >= MIR_TY_FN_BASE and pty < MIR_TY_RESULT_BASE and not is_var {
			cargs.append(emit_native_closure(b, module, rt, av, pty))
		} else if by_address and pty == MIR_TY_VOID {
			// A `Void` value has no bits; the native copies a word of zeros.
			cargs.append(zero_slot(b))
			has_addressed = true
			addressed = pty
		} else if by_address {
			cargs.append(spill_to_ptr(b, module, pty, av))
			has_addressed = true
			addressed = pty
		} else if is_var {
			cargs.append(av)
		} else if is_word_ty(module, pty) {
			cargs.append(ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, av, 0))
		} else if is_unit_enum(module, pty) or is_int_record(module, pty) {
			cargs.append(ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, av, 0))
		} else if is_extern_direct(pty) {
			cargs.append(av)
		} else if pty >= MIR_TY_NULLABLE_BASE {
			inner_id := pty - MIR_TY_NULLABLE_BASE

			if inner_id >= MIR_TY_FN_BASE and inner_id < MIR_TY_RESULT_BASE {
				cargs.append(emit_native_opt_closure(b, module, rt, av, pty, inner_id))
			} else {
				append_raw_nullable_arg(b, module, pty, av, cargs)
			}
		} else {
			cargs.append(av)
		}
	}

	while (
		ki < limit
		and (
			kinds[ki] == NS_VALUE_DESC or kinds[ki] == NS_SHAPE
			or kinds[ki] == NS_TREE_CTOR or is_collection_desc(kinds[ki])
		)
	) {
		if kinds[ki] == NS_TREE_CTOR {
			cargs.append(
				ms_cl_func_addr(
					b, dt.tree_ctor_fns[result_ok_type(module, ty)]
				)
			)
		} else if kinds[ki] == NS_SHAPE {
			addr_idx := shape_addr_in_param(kinds)
			st := if addr_idx >= 0 and addr_idx < callee.param_count.to_int() {
				callee.local_types[addr_idx]
			} else {
				described_type(module, has_addressed, addressed, ty)
			}
			cargs.append(ms_cl_data_addr(b, shape_table_data_id(dt, st)))
		} else {
			dty := if is_collection_desc(kinds[ki]) {
				collection_desc_type(module, kinds[ki], coll_ty)
			} else {
				described_type(module, has_addressed, addressed, ty)
			}
			cargs.append(ms_cl_data_addr(b, type_desc_data_id(dt, dty)))
		}

		ki += 1
	}

	if ty == MIR_TY_VOID {
		void call_native(b, module, rt, callee, callee_id, described, cargs, 0)
		return
	}

	if is_extern_direct(ty) {
		rets := call_native(b, module, rt, callee, callee_id, described, cargs, 1)

		if ty == MIR_TY_BOOL {
			cx.vals[i.to_uint64_wrapping()] = ms_cl_icmp(
				b, CL_NE, rets[0], ms_cl_iconst(b, CL_I8, 0)
			)
		} else {
			cx.vals[i.to_uint64_wrapping()] = rets[0]
		}

		return
	}

	if is_word_ty(module, ty) {
		rets := call_native(b, module, rt, callee, callee_id, described, cargs, 1)
		out := zero_val(b, module, ty)
		ms_cl_store(b, CL_NOTRAP_ALIGNED, rets[0], out, 0)
		cx.vals[i.to_uint64_wrapping()] = out
		return
	}

	if mir_is_result(ty) {
		ok_id := result_ok_type(module, ty)
		err_id := result_err_type(module, ty)
		lay := type_layout(module, ty)
		out := zero_val(b, module, ty)
		ok_is_opt := ok_id >= MIR_TY_NULLABLE_BASE
		ok_ptr := ptr_add_const(b, out, lay.offsets[1])

		if ok_is_opt {
			opt_lay := type_layout(module, ok_id)
			cargs.append(ptr_add_const(b, ok_ptr, opt_lay.offsets[1]))
		} else if ok_id != MIR_TY_VOID or result_has_out_slot(kinds) {
			cargs.append(ok_ptr)
		}

		// A failed native fills the text slot of its failure record and answers a
		// status; lowering builds the `Error` from the two.
		err_ptr := ptr_add_const(b, out, lay.offsets[2])
		is_failure := (
			module.native_failure_ty != 0 and err_id == module.native_failure_ty
		)
		failure_lay := if is_failure {
			type_layout(module, err_id)
		} else {
			lay
		}
		if not result_in_place(kinds) {
			cargs.append(
				if is_failure {
					ptr_add_const(b, err_ptr, failure_lay.offsets[1])
				} else {
					err_ptr
				}
			)
		}

		rets := call_native(b, module, rt, callee, callee_id, described, cargs, 1)

		// C extern T! returns 0 == Ok; T?! also treats MS_STATUS_NONE (16) as Ok(None).
		is_zero := ms_cl_icmp(b, CL_EQ, rets[0], ms_cl_iconst(b, CL_I8, 0))

		if ok_is_opt {
			is_none := ms_cl_icmp(b, CL_EQ, rets[0], ms_cl_iconst(b, CL_I8, 16))
			ok_b := ms_cl_binary(b, CL_BOR, is_zero, is_none)
			ms_cl_store(b, CL_NOTRAP_ALIGNED, ok_b, out, 0)
			ms_cl_store(b, CL_NOTRAP_ALIGNED, is_zero, ok_ptr, 0)
		} else {
			ms_cl_store(b, CL_NOTRAP_ALIGNED, is_zero, out, 0)
		}

		if is_failure {
			status_ptr := ptr_add_const(b, err_ptr, failure_lay.offsets[0])
			ms_cl_store(b, CL_NOTRAP_ALIGNED, rets[0], status_ptr, 0)
		}

		cx.vals[i.to_uint64_wrapping()] = out
		return
	}

	if ty >= MIR_TY_NULLABLE_BASE {
		lay := type_layout(module, ty)
		out := zero_val(b, module, ty)
		cargs.append(ptr_add_const(b, out, lay.offsets[1]))

		rets := call_native(b, module, rt, callee, callee_id, described, cargs, 1)
		has_b := ms_cl_icmp(b, CL_NE, rets[0], ms_cl_iconst(b, CL_I8, 0))
		ms_cl_store(b, CL_NOTRAP_ALIGNED, has_b, out, 0)
		cx.vals[i.to_uint64_wrapping()] = out
		return
	}

	out := zero_val(b, module, ty)
	cargs.append(out)
	void call_native(b, module, rt, callee, callee_id, described, cargs, 0)
	cx.vals[i.to_uint64_wrapping()] = out
}

fn emit_internal_call(
	module &MirModule, f &MirFunc, var cx &ClFnCx, i Int, ty, a, bv UInt32
) Void {
	b := cx.b
	callee := module.funcs[a.to_int()]
	callee_id := cx.fn_ids[a.to_int()]
	ex := bv.to_int()
	argc := f.extra[ex].to_int()
	var cargs = List[UInt32]()
	var sret UInt32 = 0

	if has_sret(callee.ret_type) {
		dst_lid := cx.sret_dst.get(i)
		pooled := cx.ssa_slots.get(i)

		if dst_lid != null {
			sret = if dst_lid == -1 { cx.sret_ptr } else { cx.local_ptrs[dst_lid] }
		} else if pooled != null {
			sret = pooled
		} else {
			sret = alloc_slot_addr(b, module, callee.ret_type)
		}

		cargs.append(sret)
	}

	for ai in 0..argc {
		arg_id := f.extra[ex + 1 + ai]

		if arg_id == MIR_NONE or f.tys[arg_id.to_int()] == MIR_TY_VOID {
			cargs.append(ms_cl_iconst(b, CL_I64, 0))
		} else {
			cargs.append(cx.vals[arg_id.to_int()])
		}
	}

	if has_sret(callee.ret_type) {
		void ms_cl_call(b, callee_id, cargs, 0)
		cx.vals[i.to_uint64_wrapping()] = sret
	} else if callee.ret_type == MIR_TY_VOID {
		void ms_cl_call(b, callee_id, cargs, 0)
	} else {
		rets := ms_cl_call(b, callee_id, cargs, 1)
		cx.vals[i.to_uint64_wrapping()] = rets[0]
	}
}

// Calls the function a closure holds: its environment pointer comes first, then the
// arguments, as in the lifted function's own signature.
// Calls the closure `closure` ({ fn, env }) with the one value `arg` of type `ty` and
// returns what it returns, of the same type.
fn call_change(module &MirModule, c, b UInt64, closure, ty, arg UInt32) UInt32 {
	fn_ptr := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, closure, 0)
	env_raw := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, closure, 8)
	env_ptr := ms_cl_binary(b, CL_BAND, env_raw, ms_cl_iconst(b, CL_I64, -2))
	sig := ms_cl_sig_new(c)
	var cargs = List[UInt32]()
	var sret UInt32 = 0

	if has_sret(ty) {
		sret = alloc_slot_addr(b, module, ty)
		ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
		cargs.append(sret)
	}

	ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
	cargs.append(env_ptr)

	if is_scalar_ty(ty) {
		ms_cl_sig_param(c, sig, cl_scalar_ty(ty), CL_EXT_NONE)
		ms_cl_sig_ret(c, sig, cl_scalar_ty(ty), CL_EXT_NONE)
	} else {
		ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
	}

	cargs.append(arg)

	if has_sret(ty) {
		void ms_cl_call_indirect(b, sig, fn_ptr, cargs, 0)
		return sret
	}

	rets := ms_cl_call_indirect(b, sig, fn_ptr, cargs, 1)
	return rets[0]
}

// Defines the compare thunk of each element type sorted through a closure: it loads the
// two elements and calls the closure `{ fn, env }` it is given as its environment.
export fn emit_sort_thunk_bodies(b UInt64, module &MirModule, rt &ClRt) String? {
	for e in rt.sort_thunks.entries() {
		ms_cl_fn_begin(b, e.value)

		ent := ms_cl_entry(b)
		closure := ms_cl_block_param(b, ent, 0)
		pa := ms_cl_block_param(b, ent, 1)
		pb := ms_cl_block_param(b, ent, 2)
		va := load_val(b, module, e.key, pa, 0)
		vb := load_val(b, module, e.key, pb, 0)
		fn_ptr := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, closure, 0)
		env_raw := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, closure, 8)
		env_ptr := ms_cl_binary(b, CL_BAND, env_raw, ms_cl_iconst(b, CL_I64, -2))
		sig := ms_cl_sig_new(rt.c)
		ms_cl_sig_param(rt.c, sig, CL_I64, CL_EXT_NONE)

		for _k in 0..2 {
			if is_scalar_ty(e.key) {
				ms_cl_sig_param(rt.c, sig, cl_scalar_ty(e.key), CL_EXT_NONE)
			} else {
				ms_cl_sig_param(rt.c, sig, CL_I64, CL_EXT_NONE)
			}
		}

		ms_cl_sig_ret(rt.c, sig, CL_I64, CL_EXT_NONE)

		rets := ms_cl_call_indirect(b, sig, fn_ptr, [env_ptr, va, vb], 1)
		ms_cl_ret(b, [rets[0]])
		ms_cl_seal_all(b)
		if ms_cl_fn_end(b) != 0 {
			return f"cranelift sort thunk failed: {ms_cl_fn_error(b)}"
		}
	}

	return null
}

fn emit_indirect_call(
	module &MirModule, f &MirFunc, var cx &ClFnCx, c UInt64, i Int, ty, a, bv UInt32
) Void {
	b := cx.b
	closure := cx.vals[a.to_int()]
	fn_ptr := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, closure, 0)
	env_raw := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, closure, 8)
	env_ptr := ms_cl_binary(b, CL_BAND, env_raw, ms_cl_iconst(b, CL_I64, -2))
	ex := bv.to_int()
	argc := f.extra[ex].to_int()
	sig := ms_cl_sig_new(c)
	var cargs = List[UInt32]()
	var sret UInt32 = 0

	if has_sret(ty) {
		sret = alloc_slot_addr(b, module, ty)
		ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
		cargs.append(sret)
	}

	ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
	cargs.append(env_ptr)

	for ai in 0..argc {
		av := f.extra[ex + 1 + ai]
		av_op := f.ops[av.to_int()]
		aty := f.tys[av.to_int()]

		if (
			av_op == MOP_LOCAL_ADDR or av_op == MOP_FIELD_ADDR
			or av_op == MOP_LIST_ELEM_ADDR or av_op == MOP_MAP_ELEM_ADDR
		) {
			ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
		} else if is_scalar_ty(aty) {
			ms_cl_sig_param(c, sig, cl_scalar_ty(aty), CL_EXT_NONE)
		} else {
			ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
		}

		cargs.append(cx.vals[av.to_int()])
	}

	if ty != MIR_TY_VOID and is_scalar_ty(ty) {
		ms_cl_sig_ret(c, sig, cl_scalar_ty(ty), CL_EXT_NONE)
	}

	if has_sret(ty) {
		void ms_cl_call_indirect(b, sig, fn_ptr, cargs, 0)
		cx.vals[i.to_uint64_wrapping()] = sret
	} else if ty == MIR_TY_VOID {
		void ms_cl_call_indirect(b, sig, fn_ptr, cargs, 0)
	} else {
		rets := ms_cl_call_indirect(b, sig, fn_ptr, cargs, 1)
		cx.vals[i.to_uint64_wrapping()] = rets[0]
	}
}

export fn emit_inst(
	module &MirModule, f &MirFunc, var cx &ClFnCx, dt &ClDataTable, var rt &ClRt,
	id UInt32
) Void {
	b := cx.b
	i := id.to_int()
	op := f.ops[i]
	ty := f.tys[i]
	a := f.a[i]
	bv := f.b[i]

	if op == MOP_ICONST {
		if not is_scalar_ty(ty) or is_float_ty(ty) {
			cx.vals[i.to_uint64_wrapping()] = zero_val(b, module, ty)
		} else {
			cx.vals[i.to_uint64_wrapping()] = ms_cl_iconst(
				b, cl_scalar_ty(ty), f.ints[a.to_int()]
			)
		}

		return
	}

	if op == MOP_BCONST {
		cx.vals[i.to_uint64_wrapping()] = ms_cl_iconst(b, CL_I8, a.to_int())
		return
	}

	if op == MOP_FCONST {
		var raw = f.strings[a.to_int()].replace("_", "")

		if ty == MIR_TY_FLOAT32 {
			if raw.starts_with("+") {
				raw = raw.slice(1, raw.length())
			}

			f32 := parse[Float32](raw).get_or(
				(raw.parse_float() or 0.0).to_float32() or 0.0
			)
			cx.vals[i.to_uint64_wrapping()] = ms_cl_f32const(b, f32)
		} else {
			cx.vals[i.to_uint64_wrapping()] = ms_cl_f64const(
				b, raw.parse_float() or 0.0
			)
		}

		return
	}

	if op == MOP_SCONST {
		s := f.strings[a.to_int()]
		did := dt.str_data.get(f"{cx.f_idx}_{a}") or 0
		out := alloc_slot_addr(b, module, MIR_TY_STRING)
		ptr := ms_cl_data_addr(b, did)
		tag := ms_cl_iconst(
			b, CL_I64, STATIC_STR_TAG + s.view_bytes().length().to_int_wrapping()
		)
		ms_cl_store(b, CL_NOTRAP_ALIGNED, ptr, out, 0)
		ms_cl_store(b, CL_NOTRAP_ALIGNED, tag, out, 8)
		cx.vals[i.to_uint64_wrapping()] = out
		return
	}

	if op == MOP_LIST_CONST_VIEW {
		did := dt.list_data.get(f"{cx.f_idx}_{a}") or 0
		out := alloc_slot_addr(b, module, ty)
		ptr := ms_cl_data_addr(b, did)
		len := ms_cl_iconst(
			b, CL_I64, f.list_consts[a.to_int()].length().to_int_wrapping()
		)
		zero := ms_cl_iconst(b, CL_I64, 0)
		ms_cl_store(b, CL_NOTRAP_ALIGNED, ptr, out, 0)
		ms_cl_store(b, CL_NOTRAP_ALIGNED, len, out, 8)
		ms_cl_store(b, CL_NOTRAP_ALIGNED, zero, out, 16)
		cx.vals[i.to_uint64_wrapping()] = out
		return
	}

	if op == MOP_LOCAL_LOAD {
		lid := a.to_int()
		lty := f.local_types[lid]
		if lty == MIR_TY_VOID { return }

		if (
			lid < cx.readonly_params.length().to_int_wrapping()
			and cx.readonly_params[lid]
		) {
			cx.vals[i.to_uint64_wrapping()] = cx.local_ptrs[lid]
			return
		}

		slot_ptr := if lid < f.local_is_ptr.length().to_int_wrapping() and f.local_is_ptr[
			lid
		] {
			load_val(b, module, MIR_TY_INT, cx.local_ptrs[lid], 0)
		} else {
			cx.local_ptrs[lid]
		}

		if i < cx.borrow_load.length().to_int_wrapping() and cx.borrow_load[i] {
			cx.vals[i.to_uint64_wrapping()] = slot_ptr
			return
		}

		load_into(cx, b, module, i, lty, slot_ptr, 0)
		return
	}

	if op == MOP_LOCAL_STORE {
		if cx.skip_store.contains(i) { return }

		lid := a.to_int()
		lty := f.local_types[lid]
		if lty == MIR_TY_VOID or bv == MIR_NONE { return }

		if lid < f.local_is_ptr.length().to_int_wrapping() and f.local_is_ptr[lid] {
			if cl_is_borrowed_field_get(module, f, bv) {
				ms_cl_store(
					b, CL_NOTRAP_ALIGNED, cx.vals[bv.to_int()], cx.local_ptrs[lid], 0
				)
			} else {
				dst_ptr := load_val(b, module, MIR_TY_INT, cx.local_ptrs[lid], 0)
				store_val(b, module, lty, cx.vals[bv.to_int()], dst_ptr, 0)
			}

			return
		}

		store_val(b, module, lty, cx.vals[bv.to_int()], cx.local_ptrs[lid], 0)
		return
	}

	if op == MOP_DROP {
		emit_cl_drop(b, module, dt, rt, cx, ty, a, bv)
		return
	}

	if op == MOP_LOCAL_ADDR {
		lid := a.to_int()

		if lid < f.local_is_ptr.length().to_int_wrapping() and f.local_is_ptr[lid] {
			load_into(cx, b, module, i, MIR_TY_INT, cx.local_ptrs[lid], 0)
		} else {
			cx.vals[i.to_uint64_wrapping()] = cx.local_ptrs[lid]
		}

		return
	}

	if op == MOP_FIELD_ADDR and is_boxed_opt(module, f.tys[a.to_int()]) {
		// The payload of a boxed optional lies in its block: the slot holds the
		// address.
		cx.vals[i.to_uint64_wrapping()] = ms_cl_load_mem(
			b, CL_I64, CL_NOTRAP_ALIGNED, cx.vals[a.to_int()], 0
		)
		return
	}

	if op == MOP_FIELD_ADDR {
		lay := type_layout(module, f.tys[a.to_int()])
		off := lay.offsets[bv.to_int()]
		cx.vals[i.to_uint64_wrapping()] = ptr_add_const(b, cx.vals[a.to_int()], off)
		return
	}

	if op == MOP_PTR_STORE {
		vty := f.tys[bv.to_int()]
		if vty == MIR_TY_VOID or bv == MIR_NONE { return }

		store_val(b, module, vty, cx.vals[bv.to_int()], cx.vals[a.to_int()], 0)
		return
	}

	if op == MOP_PTR_LOAD {
		load_into(cx, b, module, i, ty, cx.vals[a.to_int()], 0)
		return
	}

	// A C value, nullable pointer, or C struct at an address a `Ptr` holds.
	if op == MOP_C_LOAD {
		if is_c_struct(module, ty) or is_nullable_word_struct(module, ty) {
			out := zero_val(b, module, ty)
			cl_c_load_struct_or_opt(b, module, ty, cx.vals[a.to_int()], out)
			cx.vals[i.to_uint64_wrapping()] = out
		} else {
			load_into(cx, b, module, i, ty, cx.vals[a.to_int()], 0)
		}

		return
	}

	if op == MOP_C_STORE {
		vty := f.tys[bv.to_int()]

		if is_c_struct(module, vty) or is_nullable_word_struct(module, vty) {
			cl_c_store_struct_or_opt(
				b, module, vty, cx.vals[bv.to_int()], cx.vals[a.to_int()]
			)
		} else {
			store_val(b, module, vty, cx.vals[bv.to_int()], cx.vals[a.to_int()], 0)
		}

		return
	}

	if op == MOP_C_SLOT {
		cx.vals[i.to_uint64_wrapping()] = cl_c_slot(b, a.to_int())
		return
	}

	if op == MOP_C_DATA_PTR {
		cx.vals[i.to_uint64_wrapping()] = cl_c_data_ptr(b, cx.vals[a.to_int()])
		return
	}

	if op == MOP_NEG_CHK {
		if is_float_ty(ty) {
			cx.vals[i.to_uint64_wrapping()] = ms_cl_unary(
				b, CL_FNEG, cx.vals[a.to_int()]
			)
		} else {
			z := ms_cl_iconst(b, cl_scalar_ty(ty), 0)
			cx.vals[i.to_uint64_wrapping()] = emit_checked_arith(
				b, rt, MOP_SUB_CHK, ty, z, cx.vals[a.to_int()]
			)
		}

		return
	}

	if op == MOP_NOT {
		cx.vals[i.to_uint64_wrapping()] = ms_cl_binary(
			b, CL_BXOR, cx.vals[a.to_int()], ms_cl_iconst(b, CL_I8, 1)
		)
		return
	}

	if is_scalar_binop(op) or is_scalar_unop(op) {
		cx.vals[i.to_uint64_wrapping()] = emit_scalar_op(
			b, op, cx.vals[a.to_int()], cx.vals[bv.to_int()]
		)
		return
	}

	if op == MOP_ADD {
		cx.vals[i.to_uint64_wrapping()] = ms_cl_binary(
			b, CL_IADD, cx.vals[a.to_int()], cx.vals[bv.to_int()]
		)
		return
	}

	if op == MOP_SUB {
		cx.vals[i.to_uint64_wrapping()] = ms_cl_binary(
			b, CL_ISUB, cx.vals[a.to_int()], cx.vals[bv.to_int()]
		)
		return
	}

	if op == MOP_MUL {
		cx.vals[i.to_uint64_wrapping()] = ms_cl_binary(
			b, CL_IMUL, cx.vals[a.to_int()], cx.vals[bv.to_int()]
		)
		return
	}

	if op == MOP_ADD_CHK or op == MOP_SUB_CHK or op == MOP_MUL_CHK {
		cx.vals[i.to_uint64_wrapping()] = emit_checked_arith(
			b, rt, op, ty, cx.vals[a.to_int()], cx.vals[bv.to_int()]
		)
		return
	}

	if op == MOP_DIV_CHK or op == MOP_MOD_CHK {
		cx.vals[i.to_uint64_wrapping()] = emit_checked_div_mod(
			b, rt, op, ty, cx.vals[a.to_int()], cx.vals[bv.to_int()]
		)
		return
	}

	if op == MOP_AND {
		cx.vals[i.to_uint64_wrapping()] = ms_cl_binary(
			b, CL_BAND, cx.vals[a.to_int()], cx.vals[bv.to_int()]
		)
		return
	}

	if op == MOP_OR {
		cx.vals[i.to_uint64_wrapping()] = ms_cl_binary(
			b, CL_BOR, cx.vals[a.to_int()], cx.vals[bv.to_int()]
		)
		return
	}

	if op >= MOP_CMP_EQ and op <= MOP_CMP_GE {
		cx.vals[i.to_uint64_wrapping()] = emit_cmp_op(
			b, rt, op, f.tys[a.to_int()],
			enum_block_addr(b, module, f.tys[a.to_int()], cx.vals[a.to_int()]),
			enum_block_addr(b, module, f.tys[a.to_int()], cx.vals[bv.to_int()])
		)
		return
	}

	if op == MOP_CAST {
		src_ty := f.tys[a.to_int()]
		val := cx.vals[a.to_int()]
		src_f := is_float_ty(src_ty)
		dst_f := is_float_ty(ty)

		if src_f and dst_f {
			if src_ty == ty {
				cx.vals[i.to_uint64_wrapping()] = val
			} else if ty == MIR_TY_FLOAT64 {
				cx.vals[i.to_uint64_wrapping()] = ms_cl_cast(
					b, CL_FPROMOTE, CL_F64, val
				)
			} else {
				cx.vals[i.to_uint64_wrapping()] = ms_cl_cast(b, CL_FDEMOTE, CL_F32, val)
			}

			return
		}

		if not src_f and dst_f {
			is_u := is_unsigned_ty(src_ty) or src_ty == MIR_TY_BOOL
			wide := if int_bits(src_ty) < 32 {
				ms_cl_cast(b, if is_u { CL_UEXTEND } else { CL_SEXTEND }, CL_I32, val)
			} else {
				val
			}
			fop := if is_u { CL_FCVT_FROM_UINT } else { CL_FCVT_FROM_SINT }
			cx.vals[i.to_uint64_wrapping()] = ms_cl_cast(b, fop, cl_scalar_ty(ty), wide)
			return
		}

		if src_f and not dst_f {
			is_u := is_unsigned_ty(ty) or ty == MIR_TY_BOOL
			fop := if is_u { CL_FCVT_TO_UINT_SAT } else { CL_FCVT_TO_SINT_SAT }

			if int_bits(ty) < 32 {
				tmp := ms_cl_cast(b, fop, CL_I32, val)
				cx.vals[i.to_uint64_wrapping()] = ms_cl_cast(
					b, CL_IREDUCE, cl_scalar_ty(ty), tmp
				)
			} else {
				cx.vals[i.to_uint64_wrapping()] = ms_cl_cast(
					b, fop, cl_scalar_ty(ty), val
				)
			}

			return
		}

		src_bits := int_bits(src_ty)
		dst_bits := int_bits(ty)

		if src_bits == dst_bits {
			cx.vals[i.to_uint64_wrapping()] = val
		} else if src_bits < dst_bits {
			cop := if is_unsigned_ty(src_ty) or src_ty == MIR_TY_BOOL {
				CL_UEXTEND
			} else {
				CL_SEXTEND
			}
			cx.vals[i.to_uint64_wrapping()] = ms_cl_cast(b, cop, cl_scalar_ty(ty), val)
		} else {
			cx.vals[i.to_uint64_wrapping()] = ms_cl_cast(
				b, CL_IREDUCE, cl_scalar_ty(ty), val
			)
		}

		return
	}

	if op == MOP_INT_TO_U32 {
		v := cx.vals[a.to_int()]
		ok_b := ms_cl_icmp(b, CL_ULE, v, ms_cl_iconst(b, CL_I64, 4294967295))
		tr := ms_cl_cast(b, CL_IREDUCE, CL_I32, v)
		lay := type_layout(module, ty)
		out := zero_val(b, module, ty)
		ms_cl_store(b, CL_NOTRAP_ALIGNED, ok_b, out, 0)
		ms_cl_store(b, CL_NOTRAP_ALIGNED, tr, ptr_add_const(b, out, lay.offsets[1]), 0)
		cx.vals[i.to_uint64_wrapping()] = out
		return
	}

	if op == MOP_CALL {
		if module.funcs[a.to_int()].is_extern {
			emit_extern_call(module, f, cx, dt, rt, i, ty, a, bv)
		} else {
			emit_internal_call(module, f, cx, i, ty, a, bv)
		}

		return
	}

	if op == MOP_PRINT_STR {
		fn_id := rt_declare(rt, "msrt_io_write_stdout_end", [CL_I64, CL_I64], CL_NO_RET)
		end_ptr := if bv != 0 {
			cx.vals[bv.to_int()]
		} else {
			ms_cl_data_addr(b, dt.nl_str_id)
		}
		void ms_cl_call(b, fn_id, [cx.vals[a.to_int()], end_ptr], 0)
		return
	}

	if op == MOP_PRINT_INT {
		aty := f.tys[a.to_int()]
		sym := if aty == MIR_TY_UINT64 { "msrt_uint_to_string" } else { "msrt_int_to_string" }
		itos := rt_declare(rt, sym, [CL_I64, CL_I64], CL_NO_RET)
		wfn := rt_declare(rt, "msrt_io_write_stdout_end", [CL_I64, CL_I64], CL_NO_RET)
		w := widen_to_i64(b, aty, cx.vals[a.to_int()])
		tmp := alloc_slot_addr(b, module, MIR_TY_STRING)
		void ms_cl_call(b, itos, [w, tmp], 0)

		nl := ms_cl_data_addr(b, dt.nl_str_id)
		void ms_cl_call(b, wfn, [tmp, nl], 0)
		return
	}

	if op == MOP_STRUCT_INIT {
		st := module.structs[a.to_int()]
		lay := type_layout(module, ty)
		ex := bv.to_int()
		fc := f.extra[ex].to_int()

		// Fields that fill the record end to end leave no byte to zero.
		var covered = 0
		for fi in 0..st.field_types.length().to_int_wrapping() {
			covered += type_layout(module, st.field_types[fi]).size.to_int()
		}

		fills := (
			fc == st.field_types.length().to_int_wrapping()
			and covered == lay.size.to_int()
		)
		out := alloc_dest(cx, b, module, i, ty, not fills)

		for fi in 0..fc {
			vid := f.extra[ex + 1 + fi]
			fty := if fi < st.field_is_ptr.length().to_int_wrapping() and st.field_is_ptr[
				fi
			] {
				MIR_TY_INT
			} else {
				st.field_types[fi]
			}
			store_val(b, module, fty, cx.vals[vid.to_int()], out, lay.offsets[fi])
		}

		cx.vals[i.to_uint64_wrapping()] = out
		return
	}

	if op == MOP_FIELD_GET {
		sty := f.tys[a.to_int()]
		lay := type_layout(module, sty)
		fidx := bv.to_int()
		load_ty := if (
			sty >= MIR_TY_STRUCT_BASE
			and sty < MIR_TY_ENUM_BASE
			and (
				sty - MIR_TY_STRUCT_BASE
			).to_int() < module.structs.length().to_int_wrapping()
			and fidx < module.structs[
				(sty - MIR_TY_STRUCT_BASE).to_int()
			].field_is_ptr.length().to_int_wrapping()
			and module.structs[
				(sty - MIR_TY_STRUCT_BASE).to_int()
			].field_is_ptr[fidx]
		) {
			MIR_TY_INT
		} else {
			ty
		}
		load_into(cx, b, module, i, load_ty, cx.vals[a.to_int()], lay.offsets[fidx])
		return
	}

	if op == MOP_FIELD_SET {
		lid := a.to_int()
		ex := bv.to_int()
		fidx := f.extra[ex].to_int()
		vid := f.extra[ex + 1]
		lay := type_layout(module, f.local_types[lid])
		base_ptr := if lid < f.local_is_ptr.length().to_int_wrapping() and f.local_is_ptr[
			lid
		] {
			load_val(b, module, MIR_TY_INT, cx.local_ptrs[lid], 0)
		} else {
			cx.local_ptrs[lid]
		}
		store_val(
			b, module, f.tys[vid.to_int()], cx.vals[vid.to_int()], base_ptr,
			lay.offsets[fidx]
		)
		return
	}

	if op == MOP_NULL {
		cx.vals[i.to_uint64_wrapping()] = zero_val(b, module, ty)
		return
	}

	if op == MOP_NULLABLE_WRAP and is_boxed_opt(module, ty) {
		out := alloc_dest_zero(cx, b, module, i, ty)
		store_boxed_some(b, module, rt, ty, cx.vals[a.to_int()], out)
		cx.vals[i.to_uint64_wrapping()] = out
		return
	}

	if op == MOP_NULLABLE_WRAP {
		lay := type_layout(module, ty)
		out := alloc_dest_zero(cx, b, module, i, ty)
		ms_cl_store(b, CL_NOTRAP_ALIGNED, ms_cl_iconst(b, CL_I8, 1), out, 0)

		inner_ty := ty - MIR_TY_NULLABLE_BASE
		store_val(b, module, inner_ty, cx.vals[a.to_int()], out, lay.offsets[1])
		cx.vals[i.to_uint64_wrapping()] = out
		return
	}

	if op == MOP_IS_NOT_NULL and is_boxed_opt(module, f.tys[a.to_int()]) {
		blk := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, cx.vals[a.to_int()], 0)
		cx.vals[i.to_uint64_wrapping()] = ms_cl_icmp(
			b, CL_NE, blk, ms_cl_iconst(b, CL_I64, 0)
		)
		return
	}

	if op == MOP_IS_NOT_NULL {
		cx.vals[i.to_uint64_wrapping()] = ms_cl_load_mem(
			b, CL_I8, CL_NOTRAP_ALIGNED, cx.vals[a.to_int()], 0
		)
		return
	}

	if op == MOP_NULLABLE_UNWRAP and is_boxed_opt(module, f.tys[a.to_int()]) {
		blk := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, cx.vals[a.to_int()], 0)
		load_into(cx, b, module, i, ty, blk, 0)
		return
	}

	if op == MOP_NULLABLE_UNWRAP {
		lay := type_layout(module, f.tys[a.to_int()])
		load_into(cx, b, module, i, ty, cx.vals[a.to_int()], lay.offsets[1])
		return
	}

	if op == MOP_ENUM_INIT {
		en := module.enums[a.to_int()]
		lay := enum_block_layout(module, en)
		out := alloc_dest_zero(cx, b, module, i, ty)
		ex := bv.to_int()
		tag_idx := f.extra[ex].to_int()
		argc := f.extra[ex + 1].to_int()

		// A boxed enum's value is a word holding the address of a new block.
		var blk = out

		if en.boxed {
			blk = ms_cl_call(
				b, rt_malloc(rt), [ms_cl_iconst(b, CL_I64, lay.size.to_int())], 1
			)[0]
			ms_cl_fill(b, blk, 0, lay.size)
			ms_cl_store(b, CL_NOTRAP_ALIGNED, blk, out, 0)
		}

		ms_cl_store(b, CL_NOTRAP_ALIGNED, ms_cl_iconst(b, CL_I64, tag_idx), blk, 0)

		base_off := en.case_flat_offsets[tag_idx].to_int()

		for fi in 0..argc {
			vid := f.extra[ex + 2 + fi]
			flat_i := base_off + fi
			store_val(
				b, module, en.flat_field_types[flat_i], cx.vals[vid.to_int()], blk,
				lay.offsets[flat_i + 1]
			)
		}

		cx.vals[i.to_uint64_wrapping()] = out
		return
	}

	if op == MOP_ENUM_TAG {
		tag_cl := if ty == MIR_TY_INT32 or ty == MIR_TY_UINT32 {
			CL_I32
		} else {
			CL_I64
		}
		cx.vals[i.to_uint64_wrapping()] = ms_cl_load_mem(
			b, tag_cl, CL_NOTRAP_ALIGNED,
			enum_block_addr(b, module, f.tys[a.to_int()], cx.vals[a.to_int()]), 0
		)
		return
	}

	if op == MOP_ENUM_FIELD {
		ety := f.tys[a.to_int()]
		lay := enum_block_layout(
			module, module.enums[(ety - MIR_TY_ENUM_BASE).to_int()]
		)
		load_into(
			cx, b, module, i, ty, enum_block_addr(b, module, ety, cx.vals[a.to_int()]),
			lay.offsets[bv.to_int() + 1]
		)
		return
	}

	if op == MOP_RES_OK {
		lay := type_layout(module, ty)
		out := alloc_dest_zero(cx, b, module, i, ty)
		ms_cl_store(b, CL_NOTRAP_ALIGNED, ms_cl_iconst(b, CL_I8, 1), out, 0)

		ok_id := result_ok_type(module, ty)
		if a != MIR_NONE and ok_id != MIR_TY_VOID {
			store_val(b, module, ok_id, cx.vals[a.to_int()], out, lay.offsets[1])
		}
		cx.vals[i.to_uint64_wrapping()] = out
		return
	}

	if op == MOP_RES_ERR {
		if not mir_is_result(ty) {
			if a != MIR_NONE and same_abi_ty(module, f.tys[a.to_int()], ty) {
				cx.vals[i.to_uint64_wrapping()] = cx.vals[a.to_int()]
			} else {
				cx.vals[i.to_uint64_wrapping()] = zero_val(b, module, ty)
			}

			return
		}

		lay := type_layout(module, ty)
		out := alloc_dest_zero(cx, b, module, i, ty)
		err_id := result_err_type(module, ty)
		if a != MIR_NONE and err_id != MIR_TY_VOID {
			store_val(b, module, err_id, cx.vals[a.to_int()], out, lay.offsets[2])
		}
		cx.vals[i.to_uint64_wrapping()] = out
		return
	}

	if op == MOP_RES_IS_OK {
		cx.vals[i.to_uint64_wrapping()] = ms_cl_load_mem(
			b, CL_I8, CL_NOTRAP_ALIGNED, cx.vals[a.to_int()], 0
		)
		return
	}

	if op == MOP_RES_UNWRAP_OK {
		lay := type_layout(module, f.tys[a.to_int()])
		load_into(cx, b, module, i, ty, cx.vals[a.to_int()], lay.offsets[1])
		return
	}

	if op == MOP_RES_UNWRAP_ERR {
		rty := f.tys[a.to_int()]
		lay := type_layout(module, rty)
		err_id := result_err_type(module, rty)
		load_into(cx, b, module, i, err_id, cx.vals[a.to_int()], lay.offsets[2])
		return
	}

	if op == MOP_PROMISE_WAIT {
		load_into(cx, b, module, i, ty, cx.vals[a.to_int()], 0)
		return
	}

	if op == MOP_IFACE_BOX {
		cty := f.tys[a.to_int()]
		lay := type_layout(module, cty)
		alloc_sz UInt32 := if lay.size == 0 { 1 } else { lay.size }
		mfn := rt_malloc(rt)
		rets := ms_cl_call(b, mfn, [ms_cl_iconst(b, CL_I64, alloc_sz.to_int())], 1)
		p := rets[0]
		store_val(b, module, cty, cx.vals[a.to_int()], p, 0)

		fp := alloc_slot_addr(b, module, ty)
		vid := dt.vtable_map.get(f"{cty}_{bv}") or 0
		vt := ms_cl_data_addr(b, vid)
		ms_cl_store(b, CL_NOTRAP_ALIGNED, p, fp, 0)
		ms_cl_store(b, CL_NOTRAP_ALIGNED, vt, fp, 8)
		cx.vals[i.to_uint64_wrapping()] = fp
		return
	}

	if op == MOP_IFACE_IS {
		scrut_ty := f.tys[a.to_int()]
		isid := scrut_ty - MIR_TY_STRUCT_BASE
		vid := dt.vtable_map.get(f"{bv}_{isid}")

		if vid == null {
			cx.vals[i.to_uint64_wrapping()] = ms_cl_iconst(b, CL_I8, 0)
		} else {
			src := cx.vals[a.to_int()]
			vt_raw := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, src, 8)
			vt := ms_cl_binary(b, CL_BAND, vt_raw, ms_cl_iconst(b, CL_I64, -2))
			exp := ms_cl_data_addr(b, vid)
			cx.vals[i.to_uint64_wrapping()] = ms_cl_icmp(b, CL_EQ, vt, exp)
		}

		return
	}

	if op == MOP_IFACE_UNBOX {
		src := cx.vals[a.to_int()]
		dp := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, src, 0)
		load_into(cx, b, module, i, ty, dp, 0)
		return
	}

	if op == MOP_IFACE_TO_STRING {
		isid := bv.to_int()
		nm := module.structs[isid].iface_methods.length()
		src := cx.vals[a.to_int()]
		dp := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, src, 0)
		vt_raw := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, src, 8)
		vt := ms_cl_binary(b, CL_BAND, vt_raw, ms_cl_iconst(b, CL_I64, -2))
		tfn := ms_cl_load_mem(
			b, CL_I64, CL_NOTRAP_ALIGNED, vt,
			((nm + 3) * 8).to_int_wrapping().to_int32() or 0
		)
		sret := alloc_slot_addr(b, module, MIR_TY_STRING)
		sig := ms_cl_sig_new(rt.c)
		ms_cl_sig_param(rt.c, sig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_param(rt.c, sig, CL_I64, CL_EXT_NONE)
		void ms_cl_call_indirect(b, sig, tfn, [sret, dp], 0)
		cx.vals[i.to_uint64_wrapping()] = sret
		return
	}

	if op == MOP_IFACE_BORROW {
		src := cx.vals[a.to_int()]
		dp := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, src, 0)
		vt := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, src, 8)
		vtb := ms_cl_binary(b, CL_BOR, vt, ms_cl_iconst(b, CL_I64, 1))
		fp := alloc_slot_addr(b, module, ty)
		ms_cl_store(b, CL_NOTRAP_ALIGNED, dp, fp, 0)
		ms_cl_store(b, CL_NOTRAP_ALIGNED, vtb, fp, 8)
		cx.vals[i.to_uint64_wrapping()] = fp
		return
	}

	if op == MOP_IFACE_OWN {
		isid := (ty - MIR_TY_STRUCT_BASE).to_int()
		nm := module.structs[isid].iface_methods.length()
		src := cx.vals[a.to_int()]
		dp := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, src, 0)
		vt_raw := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, src, 8)
		vt := ms_cl_binary(b, CL_BAND, vt_raw, ms_cl_iconst(b, CL_I64, -2))
		bfn := ms_cl_load_mem(
			b, CL_I64, CL_NOTRAP_ALIGNED, vt,
			((nm + 2) * 8).to_int_wrapping().to_int32() or 0
		)
		sig := ms_cl_sig_new(rt.c)
		ms_cl_sig_param(rt.c, sig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_ret(rt.c, sig, CL_I64, CL_EXT_NONE)

		new_dp := ms_cl_call_indirect(b, sig, bfn, [dp], 1)[0]
		vtb := ms_cl_binary(b, CL_BOR, vt, ms_cl_iconst(b, CL_I64, 1))
		fp := alloc_slot_addr(b, module, ty)
		ms_cl_store(b, CL_NOTRAP_ALIGNED, new_dp, fp, 0)
		ms_cl_store(b, CL_NOTRAP_ALIGNED, vtb, fp, 8)
		cx.vals[i.to_uint64_wrapping()] = fp
		return
	}

	if op == MOP_IFACE_SLOT_DROP {
		isid := bv.to_int()
		nm := module.structs[isid].iface_methods.length()
		slot := cx.vals[a.to_int()]
		dp := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, slot, 0)
		vt_raw := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, slot, 8)
		empty := List[UInt32]()
		nn := ms_cl_icmp(b, CL_NE, dp, ms_cl_iconst(b, CL_I64, 0))
		go_blk := ms_cl_block_new(b)
		own_blk := ms_cl_block_new(b)
		bor_blk := ms_cl_block_new(b)
		done_blk := ms_cl_block_new(b)
		ms_cl_brif(b, nn, go_blk, empty, done_blk, empty)
		ms_cl_enter(b, go_blk)

		tag := ms_cl_binary(b, CL_BAND, vt_raw, ms_cl_iconst(b, CL_I64, 1))
		is_own := ms_cl_icmp(b, CL_EQ, tag, ms_cl_iconst(b, CL_I64, 0))
		ms_cl_brif(b, is_own, own_blk, empty, bor_blk, empty)
		ms_cl_enter(b, own_blk)

		dfn := ms_cl_load_mem(
			b, CL_I64, CL_NOTRAP_ALIGNED, vt_raw,
			(nm * 8).to_int_wrapping().to_int32() or 0
		)
		sig := ms_cl_sig_new(rt.c)
		ms_cl_sig_param(rt.c, sig, CL_I64, CL_EXT_NONE)
		void ms_cl_call_indirect(b, sig, dfn, [dp], 0)
		ms_cl_jump(b, done_blk, empty)
		ms_cl_enter(b, bor_blk)
		void ms_cl_call(b, rt_free(rt), [dp], 0)
		ms_cl_jump(b, done_blk, empty)
		ms_cl_enter(b, done_blk)
		return
	}

	if op == MOP_IFACE_SLOT_COPY {
		isid := (ty - MIR_TY_STRUCT_BASE).to_int()
		nm := module.structs[isid].iface_methods.length()
		src := cx.vals[a.to_int()]
		dst := cx.vals[bv.to_int()]
		dp := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, src, 0)
		vt_raw := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, src, 8)
		empty := List[UInt32]()
		nn := ms_cl_icmp(b, CL_NE, dp, ms_cl_iconst(b, CL_I64, 0))
		go_blk := ms_cl_block_new(b)
		null_blk := ms_cl_block_new(b)
		done_blk := ms_cl_block_new(b)
		ms_cl_brif(b, nn, go_blk, empty, null_blk, empty)
		ms_cl_enter(b, null_blk)
		ms_cl_store(b, CL_NOTRAP_ALIGNED, dp, dst, 0)
		ms_cl_store(b, CL_NOTRAP_ALIGNED, vt_raw, dst, 8)
		ms_cl_jump(b, done_blk, empty)
		ms_cl_enter(b, go_blk)

		vt := ms_cl_binary(b, CL_BAND, vt_raw, ms_cl_iconst(b, CL_I64, -2))
		tag := ms_cl_binary(b, CL_BAND, vt_raw, ms_cl_iconst(b, CL_I64, 1))
		is_own := ms_cl_icmp(b, CL_EQ, tag, ms_cl_iconst(b, CL_I64, 0))
		off := ms_cl_select(
			b, is_own, ms_cl_iconst(b, CL_I64, ((nm + 1) * 8).to_int_wrapping()),
			ms_cl_iconst(b, CL_I64, ((nm + 2) * 8).to_int_wrapping())
		)
		slot_addr := ms_cl_binary(b, CL_IADD, vt, off)
		cfn := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, slot_addr, 0)
		sig := ms_cl_sig_new(rt.c)
		ms_cl_sig_param(rt.c, sig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_ret(rt.c, sig, CL_I64, CL_EXT_NONE)

		new_dp := ms_cl_call_indirect(b, sig, cfn, [dp], 1)[0]
		ms_cl_store(b, CL_NOTRAP_ALIGNED, new_dp, dst, 0)
		ms_cl_store(b, CL_NOTRAP_ALIGNED, vt_raw, dst, 8)
		ms_cl_jump(b, done_blk, empty)
		ms_cl_enter(b, done_blk)
		return
	}

	if op == MOP_CLOSURE_SLOT_DROP {
		slot := cx.vals[a.to_int()]
		ep := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, slot, 8)
		eb := ms_cl_binary(b, CL_BAND, ep, ms_cl_iconst(b, CL_I64, 1))
		eh := ms_cl_icmp(b, CL_NE, eb, ms_cl_iconst(b, CL_I64, 0))
		empty := List[UInt32]()
		drop_blk := ms_cl_block_new(b)
		done_blk := ms_cl_block_new(b)
		ms_cl_brif(b, eh, drop_blk, empty, done_blk, empty)
		ms_cl_enter(b, drop_blk)

		env_obj := ms_cl_binary(b, CL_ISUB, ep, ms_cl_iconst(b, CL_I64, 17))

		if module.uses_runtime {
			dfn := rt_declare(rt, "msrt_obj_drop", [CL_I64], CL_NO_RET)
			void ms_cl_call(b, dfn, [env_obj], 0)
		} else {
			dfp := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, env_obj, 8)
			sig := ms_cl_sig_new(rt.c)
			ms_cl_sig_param(rt.c, sig, CL_I64, CL_EXT_NONE)
			void ms_cl_call_indirect(b, sig, dfp, [env_obj], 0)
		}

		// The slot is left empty so that a second drop of it frees nothing.
		ms_cl_store(b, CL_NOTRAP_ALIGNED, ms_cl_iconst(b, CL_I64, 0), slot, 8)
		ms_cl_jump(b, done_blk, empty)
		ms_cl_enter(b, done_blk)
		return
	}

	if op == MOP_BOX_FREE {
		void ms_cl_call(b, rt_free(rt), [cx.vals[a.to_int()]], 0)
		return
	}

	if op == MOP_LIST_FREE_RAW {
		fn_id := rt_declare(rt, "msrt_list_free_raw", [CL_I64], CL_NO_RET)
		void ms_cl_call(b, fn_id, [cx.vals[a.to_int()]], 0)
		return
	}

	if op == MOP_BOX_COPY_DEEP or op == MOP_BOX_COPY_SHALLOW {
		cty := bv
		lay := type_layout(module, cty)
		alloc_sz UInt32 := if lay.size == 0 { 1 } else { lay.size }
		new_p := ms_cl_call(
			b, rt_malloc(rt), [ms_cl_iconst(b, CL_I64, alloc_sz.to_int())], 1
		)[0]

		if (
			op == MOP_BOX_COPY_DEEP and type_needs_drop(module, cty)
			and module.uses_runtime
		) {
			desc := ms_cl_data_addr(b, type_desc_data_id(dt, cty))
			cfn := rt_declare(rt, "msrt_slot_copy", [CL_I64, CL_I64, CL_I64], CL_NO_RET)
			void ms_cl_call(b, cfn, [desc, cx.vals[a.to_int()], new_p], 0)
		} else if lay.size > 0 {
			ms_cl_copy(b, new_p, cx.vals[a.to_int()], lay.size)
		}

		cx.vals[i.to_uint64_wrapping()] = new_p
		return
	}

	if op == MOP_ENV_CLONE {
		ety := bv
		lay := type_layout(module, ety)
		total := 16 + lay.size.to_int()
		src_obj := cx.vals[a.to_int()]
		new_obj := ms_cl_call(b, rt_malloc(rt), [ms_cl_iconst(b, CL_I64, total)], 1)[0]
		cf := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, src_obj, 0)
		ms_cl_store(b, CL_NOTRAP_ALIGNED, cf, new_obj, 0)

		df := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, src_obj, 8)
		ms_cl_store(b, CL_NOTRAP_ALIGNED, df, new_obj, 8)

		src_ep := ptr_add_const(b, src_obj, 16)
		dst_ep := ptr_add_const(b, new_obj, 16)

		if type_needs_drop(module, ety) and module.uses_runtime {
			desc := ms_cl_data_addr(b, type_desc_data_id(dt, ety))
			cfn := rt_declare(rt, "msrt_slot_copy", [CL_I64, CL_I64, CL_I64], CL_NO_RET)
			void ms_cl_call(b, cfn, [desc, src_ep, dst_ep], 0)
		} else if lay.size > 0 {
			ms_cl_copy(b, dst_ep, src_ep, lay.size)
		}

		cx.vals[i.to_uint64_wrapping()] = new_obj
		return
	}

	if op == MOP_ENV_PAYLOAD {
		ep := ptr_add_const(b, cx.vals[a.to_int()], 16)
		load_into(cx, b, module, i, ty, ep, 0)
		return
	}

	if op == MOP_STACK_LOW {
		// The limit is the word at the end of the stack's region, which is aligned to
		// its size, so one mask of the stack pointer finds it.
		sp := ms_cl_sp(b)
		region := ms_cl_binary(
			b, CL_BAND, sp, ms_cl_iconst(b, CL_I64, -MS_STACK_REGION)
		)
		cell := ms_cl_binary(
			b, CL_IADD, region,
			ms_cl_iconst(b, CL_I64, MS_STACK_REGION - MS_STACK_CELL_LIMIT)
		)
		limit := ms_cl_load_mem(b, CL_I64, CL_NOTRAP, cell, 0)
		near := ms_cl_binary(b, CL_IADD, limit, ms_cl_iconst(b, CL_I64, a.to_int()))
		cx.vals[i.to_uint64_wrapping()] = ms_cl_icmp(b, CL_ULT, sp, near)
		return
	}

	if op == MOP_UNWINDING {
		flag := ms_cl_load_mem(b, CL_I8, CL_NOTRAP, cx.unwind_ptr, 0)
		cx.vals[i.to_uint64_wrapping()] = ms_cl_icmp(
			b, CL_NE, flag, ms_cl_iconst(b, CL_I8, 0)
		)
		return
	}

	if op == MOP_TASK_GROW {
		fn_id := rt_declare(rt, "msrt_task_grow", [CL_I64, CL_I64], CL_NO_RET)
		clo := cx.vals[a.to_int()]
		fp := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, clo, 0)
		ep_raw := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, clo, 8)
		ep := ms_cl_binary(b, CL_BAND, ep_raw, ms_cl_iconst(b, CL_I64, -2))
		void ms_cl_call(b, fn_id, [fp, ep], 0)
		return
	}

	if op == MOP_CLOSURE and ty == MIR_TY_INT {
		// The bare code address of a function (a `c_fn` entry), not a closure.
		cx.vals[i.to_uint64_wrapping()] = ms_cl_func_addr(b, cx.fn_ids[a.to_int()])
		return
	}

	if op == MOP_CLOSURE {
		slot := alloc_slot_addr(b, module, ty)
		ms_cl_store(
			b, CL_NOTRAP_ALIGNED, ms_cl_func_addr(b, cx.fn_ids[a.to_int()]), slot, 0
		)

		if bv == MIR_NONE {
			ms_cl_store(b, CL_NOTRAP_ALIGNED, ms_cl_iconst(b, CL_I64, 0), slot, 8)
		} else if (
			f.ops[bv.to_int()] == MOP_LOCAL_ADDR or f.ops[bv.to_int()] == MOP_FIELD_ADDR
			or f.ops[bv.to_int()] == MOP_LIST_ELEM_ADDR
			or f.ops[bv.to_int()] == MOP_MAP_ELEM_ADDR
		) {
			ms_cl_store(b, CL_NOTRAP_ALIGNED, cx.vals[bv.to_int()], slot, 8)
		} else {
			ety := f.tys[bv.to_int()]
			lay := type_layout(module, ety)
			total := 16 + lay.size.to_int()
			obj := ms_cl_call(b, rt_malloc(rt), [ms_cl_iconst(b, CL_I64, total)], 1)[0]
			cname := f"__env_clone_{ety}"
			cfi := dt.fn_name_to_idx.get(cname) or -1
			caddr := if cfi >= 0 {
				ms_cl_func_addr(b, cx.fn_ids[cfi])
			} else {
				ms_cl_iconst(b, CL_I64, 0)
			}
			ms_cl_store(b, CL_NOTRAP_ALIGNED, caddr, obj, 0)

			dname := f"__env_drop_{ety}"
			dfi := dt.fn_name_to_idx.get(dname) or -1
			daddr := if dfi >= 0 {
				ms_cl_func_addr(b, cx.fn_ids[dfi])
			} else {
				ms_cl_iconst(b, CL_I64, 0)
			}
			ms_cl_store(b, CL_NOTRAP_ALIGNED, daddr, obj, 8)

			ep := ptr_add_const(b, obj, 16)
			store_val(b, module, ety, cx.vals[bv.to_int()], ep, 0)

			tagged := ms_cl_binary(b, CL_BOR, ep, ms_cl_iconst(b, CL_I64, 1))
			ms_cl_store(b, CL_NOTRAP_ALIGNED, tagged, slot, 8)
		}

		cx.vals[i.to_uint64_wrapping()] = slot
		return
	}

	if op == MOP_CLOSURE_BORROW {
		clo := cx.vals[a.to_int()]
		ep := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, clo, 8)
		eb := ms_cl_binary(b, CL_BAND, ep, ms_cl_iconst(b, CL_I64, 1))
		eh := ms_cl_icmp(b, CL_NE, eb, ms_cl_iconst(b, CL_I64, 0))
		empty := List[UInt32]()
		set_blk := ms_cl_block_new(b)
		done_blk := ms_cl_block_new(b)
		ms_cl_brif(b, eh, set_blk, empty, done_blk, empty)
		ms_cl_enter(b, set_blk)

		ffi := dt.fn_name_to_idx.get("__env_free") or -1
		faddr := if ffi >= 0 {
			ms_cl_func_addr(b, cx.fn_ids[ffi])
		} else {
			ms_cl_iconst(b, CL_I64, 0)
		}
		clone_slot := ms_cl_binary(b, CL_ISUB, ep, ms_cl_iconst(b, CL_I64, 17))
		ms_cl_store(b, CL_NOTRAP_ALIGNED, ms_cl_iconst(b, CL_I64, 0), clone_slot, 0)

		drop_slot := ms_cl_binary(b, CL_ISUB, ep, ms_cl_iconst(b, CL_I64, 9))
		ms_cl_store(b, CL_NOTRAP_ALIGNED, faddr, drop_slot, 0)
		ms_cl_jump(b, done_blk, empty)
		ms_cl_enter(b, done_blk)
		cx.vals[i.to_uint64_wrapping()] = clo
		return
	}

	if op == MOP_INDIRECT_CALL {
		emit_indirect_call(module, f, cx, rt.c, i, ty, a, bv)
		return
	}

	if op == MOP_IFACE_CALL {
		ex := bv.to_int()
		midx := f.extra[ex].to_int()
		fid := f.extra[ex + 1]
		argc := f.extra[ex + 2].to_int()
		mf := module.funcs[fid.to_int()]
		iface_ptr := cx.vals[a.to_int()]
		data_ptr := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, iface_ptr, 0)
		vt_raw := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, iface_ptr, 8)
		vt_ptr := ms_cl_binary(b, CL_BAND, vt_raw, ms_cl_iconst(b, CL_I64, -2))
		fn_ptr := ms_cl_load_mem(
			b, CL_I64, CL_NOTRAP_ALIGNED,
			ptr_add_const(b, vt_ptr, (midx * 8).to_uint32() or 0), 0
		)
		tsig := declare_thunk_sig(rt.c, module, mf)
		var cargs = List[UInt32]()
		var sret UInt32 = 0

		if has_sret(mf.ret_type) {
			sret = alloc_slot_addr(b, module, mf.ret_type)
			cargs.append(sret)
		}

		cargs.append(data_ptr)

		for ai in 0..argc {
			av := f.extra[ex + 3 + ai]
			pty := mf.local_types[1 + ai]

			if same_abi_ty(module, pty, f.tys[av.to_int()]) {
				cargs.append(cx.vals[av.to_int()])
			} else {
				cargs.append(zero_val(b, module, pty))
			}
		}

		if has_sret(mf.ret_type) {
			void ms_cl_call_indirect(b, tsig, fn_ptr, cargs, 0)
			cx.vals[i.to_uint64_wrapping()] = sret
		} else if mf.ret_type == MIR_TY_VOID {
			void ms_cl_call_indirect(b, tsig, fn_ptr, cargs, 0)
		} else {
			rets := ms_cl_call_indirect(b, tsig, fn_ptr, cargs, 1)
			cx.vals[i.to_uint64_wrapping()] = rets[0]
		}

		return
	}

	if emit_str_bytes_op(module, f, cx, rt, i, op, ty, a, bv) { return }
	if emit_list_op(module, f, cx, dt, rt, i, op, ty, a, bv) { return }
	if emit_map_op(module, f, cx, dt, rt, i, op, ty, a, bv) { return }
}

// The Cranelift values an edge of terminator `term` passes to its target's parameters.
fn edge_values(f &MirFunc, cx &ClFnCx, term UInt32, edge Int) List[UInt32] {
	return edge_args_of(f, term, edge).map(v => cx.vals[v.to_int()])
}

export fn emit_term(module &MirModule, f &MirFunc, cx &ClFnCx, term_id UInt32) Void {
	b := cx.b
	empty List[UInt32] := []

	if term_id == MIR_NONE {
		ms_cl_trap(b, 1)
		return
	}

	t := term_id.to_int()
	top := f.ops[t]

	if top == MOP_JMP {
		ms_cl_jump(b, cx.blks[f.a[t].to_int()], edge_values(f, cx, term_id, 0))
		return
	}

	if top == MOP_BRIF {
		ex := f.b[t].to_int()
		ms_cl_brif(
			b, cx.vals[f.a[t].to_int()], cx.blks[f.extra[ex].to_int()],
			edge_values(f, cx, term_id, 0), cx.blks[f.extra[ex + 1].to_int()],
			edge_values(f, cx, term_id, 1)
		)
		return
	}

	if top == MOP_RET {
		if f.ret_type == MIR_TY_VOID {
			ms_cl_ret(b, empty)
			return
		}

		rv_id := f.a[t]
		valid := (
			rv_id != MIR_NONE and same_abi_ty(module, f.tys[rv_id.to_int()], f.ret_type)
		)

		if has_sret(f.ret_type) {
			if valid {
				dst_lid := cx.sret_dst.get(rv_id.to_int()) or -2
				if dst_lid != -1 {
					store_val(
						b, module, f.ret_type, cx.vals[rv_id.to_int()], cx.sret_ptr, 0
					)
				}
			} else {
				lay := type_layout(module, f.ret_type)
				if lay.size > 0 { ms_cl_fill(b, cx.sret_ptr, 0, lay.size) }
			}

			ms_cl_ret(b, empty)
			return
		}

		if valid {
			ms_cl_ret(b, [cx.vals[rv_id.to_int()]])
		} else {
			ms_cl_ret(b, [zero_val(b, module, f.ret_type)])
		}

		return
	}

	ms_cl_trap(b, 1)
}

fn emit_cl_drop(
	b UInt64, module &MirModule, dt &ClDataTable, var rt &ClRt, cx &ClFnCx, ty, lid,
	flag_id UInt32
) Void {
	// A value that owns nothing (a number, a C pointer) has nothing to drop.
	if not type_needs_drop(module, ty) { return }

	slot := cx.local_ptrs[lid.to_int()]

	if flag_id != MIR_NONE {
		flag_ptr := cx.local_ptrs[flag_id.to_int()]
		fv := load_val(b, module, MIR_TY_BOOL, flag_ptr, 0)
		run_blk := ms_cl_block_new(b)
		done_blk := ms_cl_block_new(b)
		empty := List[UInt32]()
		ms_cl_brif(b, fv, run_blk, empty, done_blk, empty)
		ms_cl_enter(b, run_blk)
		ms_cl_store(b, CL_NOTRAP_ALIGNED, ms_cl_iconst(b, CL_I8, 0), flag_ptr, 0)
		emit_cl_drop_slot(b, module, dt, rt, ty, slot)
		ms_cl_jump(b, done_blk, empty)
		ms_cl_enter(b, done_blk)
		return
	}

	emit_cl_drop_slot(b, module, dt, rt, ty, slot)
}

fn emit_cl_drop_slot(
	b UInt64, module &MirModule, dt &ClDataTable, var rt &ClRt, ty, slot UInt32
) Void {
	if ty == MIR_TY_STRING {
		fn_id := rt_declare(rt, "msrt_string_free", [CL_I64], CL_NO_RET)
		void ms_cl_call(b, fn_id, [slot], 0)
		return
	}

	if mir_is_bytes(ty) {
		fn_id := rt_declare(rt, "msrt_bytes_drop", [CL_I64], CL_NO_RET)
		void ms_cl_call(b, fn_id, [slot], 0)
		return
	}

	if ty >= MIR_TY_LIST_BASE and ty < MIR_TY_MAP_BASE {
		ed := ms_cl_data_addr(b, type_desc_data_id(dt, list_elem_ty(module, ty)))
		fn_id := rt_declare(rt, "msrt_list_drop", [CL_I64, CL_I64], CL_NO_RET)
		void ms_cl_call(b, fn_id, [slot, ed], 0)
		return
	}

	if ty >= MIR_TY_MAP_BASE and ty < MIR_TY_PROMISE_BASE {
		mi := map_or_set_idx(ty)
		kd := ms_cl_data_addr(b, type_desc_data_id(dt, module.map_keys[mi]))
		vd := ms_cl_data_addr(b, type_desc_data_id(dt, module.map_vals[mi]))
		fn_id := rt_declare(rt, "msrt_map_drop", [CL_I64, CL_I64, CL_I64], CL_NO_RET)
		void ms_cl_call(b, fn_id, [slot, kd, vd], 0)
		return
	}

	if is_word_ty(module, ty) and type_needs_drop(module, ty) {
		obj := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, slot, 0)
		nn := ms_cl_icmp(b, CL_NE, obj, ms_cl_iconst(b, CL_I64, 0))
		run_blk := ms_cl_block_new(b)
		done_blk := ms_cl_block_new(b)
		empty := List[UInt32]()
		ms_cl_brif(b, nn, run_blk, empty, done_blk, empty)
		ms_cl_enter(b, run_blk)

		fn_id := rt_declare(rt, "msrt_obj_drop", [CL_I64], CL_NO_RET)
		void ms_cl_call(b, fn_id, [obj], 0)
		ms_cl_jump(b, done_blk, empty)
		ms_cl_enter(b, done_blk)
		return
	}

	if type_needs_drop(module, ty) {
		desc := ms_cl_data_addr(b, type_desc_data_id(dt, ty))
		fn_id := rt_declare(rt, "msrt_slot_drop", [CL_I64, CL_I64], CL_NO_RET)
		void ms_cl_call(b, fn_id, [desc, slot], 0)
	}
}

// One runtime operation as a Cranelift instruction (scalar_ops.ms). Cranelift takes a
// shift count modulo the width, as the runtime's wrapper has already checked it.
fn emit_scalar_op(b UInt64, op UInt8, x, y UInt32) UInt32 {
	if op == MOP_BIT_AND { return ms_cl_binary(b, CL_BAND, x, y) }
	if op == MOP_BIT_OR { return ms_cl_binary(b, CL_BOR, x, y) }
	if op == MOP_BIT_XOR { return ms_cl_binary(b, CL_BXOR, x, y) }
	if op == MOP_BIT_SHL { return ms_cl_binary(b, CL_ISHL, x, y) }
	if op == MOP_BIT_SSHR { return ms_cl_binary(b, CL_SSHR, x, y) }
	if op == MOP_BIT_USHR { return ms_cl_binary(b, CL_USHR, x, y) }
	if op == MOP_BIT_ROTL { return ms_cl_binary(b, CL_ROTL, x, y) }
	if op == MOP_BIT_ROTR { return ms_cl_binary(b, CL_ROTR, x, y) }
	if op == MOP_WRAP_ADD { return ms_cl_binary(b, CL_IADD, x, y) }
	if op == MOP_WRAP_SUB { return ms_cl_binary(b, CL_ISUB, x, y) }
	if op == MOP_WRAP_MUL { return ms_cl_binary(b, CL_IMUL, x, y) }
	if op == MOP_BIT_POPCNT { return ms_cl_unary(b, CL_POPCNT, x) }
	if op == MOP_BIT_CLZ { return ms_cl_unary(b, CL_CLZ, x) }
	if op == MOP_BIT_CTZ { return ms_cl_unary(b, CL_CTZ, x) }
	if op == MOP_FABS { return ms_cl_unary(b, CL_FABS, x) }
	if op == MOP_FSQRT { return ms_cl_unary(b, CL_SQRT, x) }
	if op == MOP_FFLOOR { return ms_cl_unary(b, CL_FLOOR, x) }
	if op == MOP_FCEIL { return ms_cl_unary(b, CL_CEIL, x) }

	return ms_cl_unary(b, CL_TRUNC, x)
}

fn emit_str_join(
	b UInt64, var rt &ClRt, f &MirFunc, cx &ClFnCx, bv UInt32, grow Bool
) UInt32 {
	ex := bv.to_int()
	n := f.extra[ex].to_int()
	first := if grow { 1 } else { 0 }
	len_fn := rt_declare(rt, "msrt_string_length", [CL_I64], CL_I64)
	fmt_fn := rt_declare(rt, "msrt_int_format", [CL_I64, CL_I64], CL_I64)
	write_fn := rt_declare(rt, "msrt_string_write", [CL_I64, CL_I64], CL_I64)
	memcpy_fn := rt_declare(rt, "memcpy", [CL_I64, CL_I64, CL_I64], CL_I64)
	var total = ms_cl_iconst(b, CL_I64, 0)
	var part_ptrs = List[UInt32]()
	var part_lens = List[UInt32]()

	for k in first..n {
		v := f.extra[ex + 1 + k]
		vty := f.tys[v.to_int()]

		if vty == MIR_TY_STRING {
			sp := cx.vals[v.to_int()]
			lk := ms_cl_call(b, len_fn, [sp], 1)[0]
			part_ptrs.append(sp)
			part_lens.append(lk)
			total = ms_cl_binary(b, CL_IADD, total, lk)
		} else {
			iv := widen_to_i64(b, vty, cx.vals[v.to_int()])
			buf := ms_cl_stack_addr(b, ms_cl_stack_slot(b, 24, 3), 0)
			lk := ms_cl_call(b, fmt_fn, [iv, buf], 1)[0]
			part_ptrs.append(buf)
			part_lens.append(lk)
			total = ms_cl_binary(b, CL_IADD, total, lk)
		}
	}

	// MsJoinFrame = { MsString (16 bytes), ptr (8 bytes) }; result MsString is at
	// offset 0.
	frame := ms_cl_stack_addr(b, ms_cl_stack_slot(b, 24, 3), 0)
	var dst = ms_cl_iconst(b, CL_I64, 0)

	if grow {
		src := cx.vals[f.extra[ex + 1].to_int()]
		w0 := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, src, 0)
		w1 := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, src, 8)
		ms_cl_store(b, CL_NOTRAP_ALIGNED, w0, frame, 0)
		ms_cl_store(b, CL_NOTRAP_ALIGNED, w1, frame, 8)

		ext_fn := rt_declare(rt, "msrt_string_extend", [CL_I64, CL_I64], CL_I64)
		dst = ms_cl_call(b, ext_fn, [frame, total], 1)[0]
	} else {
		open_fn := rt_declare(rt, "msrt_string_open", [CL_I64, CL_I64], CL_I64)
		dst = ms_cl_call(b, open_fn, [total, frame], 1)[0]
	}

	for k in first..n {
		idx := k - first
		v := f.extra[ex + 1 + k]

		if f.tys[v.to_int()] == MIR_TY_STRING {
			dst = ms_cl_call(b, write_fn, [part_ptrs[idx], dst], 1)[0]
		} else {
			void ms_cl_call(b, memcpy_fn, [dst, part_ptrs[idx], part_lens[idx]], 1)
			dst = ms_cl_binary(b, CL_IADD, dst, part_lens[idx])
		}
	}

	if grow {
		close_fn := rt_declare(rt, "msrt_string_close", [CL_I64], CL_NO_RET)
		void ms_cl_call(b, close_fn, [frame], 0)
	}

	return frame
}
