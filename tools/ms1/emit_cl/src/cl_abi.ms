// ms: allow_effect ffi

// C-ABI type layout engine and Cranelift function signature builders.
import (
	CL_EXT_NONE,
	CL_EXT_S,
	CL_EXT_U,
	CL_F32,
	CL_F64,
	CL_I16,
	CL_I32,
	CL_I64,
	CL_I8,
	ms_cl_sig_new,
	ms_cl_sig_param,
	ms_cl_sig_ret from "./cl_ffi.ms",
	C_EXT_SIGN, C_EXT_ZERO, c_ext from "@mir/c_call.ms",
	described_count,
	described_kinds,
	is_desc_kind,
	is_raw_record,
	kind_span,
	result_has_out_slot,
	result_in_place from "@mir/described.ms",
	MIR_TY_BOOL,
	MIR_TY_ENUM_BASE,
	MIR_TY_ERROR_VAL,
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
	MIR_TY_SET_BASE,
	MIR_TY_STRING,
	MIR_TY_STRUCT_BASE,
	MIR_TY_UINT16,
	MIR_TY_UINT32,
	MIR_TY_UINT64,
	MIR_TY_UINT8,
	MIR_TY_VOID,
	MirEnum,
	MirFunc,
	MirModule,
	is_boxed_opt,
	is_register_ty,
	mir_is_bytes,
	mir_is_result,
	mir_result_err,
	mir_result_ok from "@mir/mir.ms",
	NS_ADDR_IN, NS_ADDR_MUT from "@natives/native_sig_types.ms",
)

export TY_ERROR_VAL UInt32 := MIR_TY_ERROR_VAL
export STATIC_STR_TAG Int := -9223372036854775807 - 1

export type TypeLayout {
	size, align UInt32
	offsets List[UInt32]
}

export fn align_up(off, align UInt32) UInt32 {
	if align <= 1 { return off }

	rem := off % align
	if rem == 0 { return off }

	return off + (align - rem)
}

export fn align_shift(align UInt32) UInt8 {
	if align >= 8 { return 3 }
	if align >= 4 { return 2 }
	if align >= 2 { return 1 }

	return 0
}

export fn is_scalar_ty(ty UInt32) Bool => is_register_ty(ty)

export fn is_float_ty(ty UInt32) Bool => ty == MIR_TY_FLOAT32 or ty == MIR_TY_FLOAT64

export fn is_unsigned_ty(ty UInt32) Bool => (ty >= MIR_TY_UINT8 and ty <= MIR_TY_UINT64)

// A runtime object held as one word (BigInt): natives take and return it by value.
export fn is_word_ty(module &MirModule, ty UInt32) Bool {
	return (
		ty >= MIR_TY_STRUCT_BASE and ty < MIR_TY_ENUM_BASE
		and module.structs[(ty - MIR_TY_STRUCT_BASE).to_int()].is_word
	)
}

// A payload-less enum (`Stdio`, `DnsKind`, ...): natives take its discriminant as
// `i64`.
export fn is_unit_enum(module &MirModule, ty UInt32) Bool {
	if ty < MIR_TY_ENUM_BASE or ty >= MIR_TY_LIST_BASE { return false }

	idx := (ty - MIR_TY_ENUM_BASE).to_int()
	if idx >= module.enums.length().to_int_wrapping() { return false }

	return (
		not module.enums[idx].boxed and module.enums[idx].flat_field_types.is_empty()
	)
}

// A record of one `Int` (`Duration`), which a native takes as that `Int` where it is
// optional.
export fn is_int_record(module &MirModule, ty UInt32) Bool {
	if ty < MIR_TY_STRUCT_BASE or ty >= MIR_TY_ENUM_BASE { return false }

	fields := module.structs[(ty - MIR_TY_STRUCT_BASE).to_int()].field_types
	return fields.length() == 1 and fields[0] == MIR_TY_INT
}

export fn is_extern_direct(ty UInt32) Bool => (ty == MIR_TY_VOID or is_scalar_ty(ty))

export fn has_sret(ret_type UInt32) Bool => (
	ret_type != MIR_TY_VOID and not is_scalar_ty(ret_type)
)

export fn cl_scalar_ty(ty UInt32) UInt32 {
	if ty == MIR_TY_BOOL or ty == MIR_TY_INT8 or ty == MIR_TY_UINT8 { return CL_I8 }
	if ty == MIR_TY_INT16 or ty == MIR_TY_UINT16 { return CL_I16 }
	if ty == MIR_TY_INT32 or ty == MIR_TY_UINT32 { return CL_I32 }
	if ty == MIR_TY_FLOAT32 { return CL_F32 }
	if ty == MIR_TY_FLOAT64 { return CL_F64 }

	return CL_I64
}

export fn int_bits(ty UInt32) UInt32 {
	if ty == MIR_TY_BOOL or ty == MIR_TY_INT8 or ty == MIR_TY_UINT8 { return 8 }
	if ty == MIR_TY_INT16 or ty == MIR_TY_UINT16 { return 16 }
	if ty == MIR_TY_INT32 or ty == MIR_TY_UINT32 { return 32 }

	return 64
}

export fn result_ok_type(module &MirModule, ty UInt32) UInt32 {
	if mir_is_result(ty) { return mir_result_ok(module, ty) }

	if ty >= MIR_TY_PROMISE_BASE and ty < MIR_TY_FN_BASE {
		idx := (ty - MIR_TY_PROMISE_BASE).to_int()
		if idx < module.promise_inners.length().to_int_wrapping() {
			return module.promise_inners[idx]
		}
	}

	return MIR_TY_VOID
}

export fn result_err_type(module &MirModule, ty UInt32) UInt32 {
	if mir_is_result(ty) {
		e := mir_result_err(module, ty)
		return if e == 0 { MIR_TY_STRING } else { e }
	}

	if module.error_struct_ty != 0 { return module.error_struct_ty }

	return MIR_TY_STRING
}

fn u32_list2(a, b UInt32) List[UInt32] {
	var out = List[UInt32]()
	out.append(a)
	out.append(b)
	return out
}

fn u32_list3(a, b, c UInt32) List[UInt32] {
	var out = List[UInt32]()
	out.append(a)
	out.append(b)
	out.append(c)
	return out
}

fn result_layout(module &MirModule, ok_id, err_id UInt32) TypeLayout {
	ok_sz UInt32 := if ok_id == MIR_TY_VOID {
		1
	} else {
		type_layout(module, ok_id).size
	}
	ok_al UInt32 := if ok_id == MIR_TY_VOID {
		1
	} else {
		type_layout(module, ok_id).align
	}
	e_id := if err_id == 0 { MIR_TY_STRING } else { err_id }
	err_sz UInt32 := if e_id == MIR_TY_VOID {
		1
	} else {
		type_layout(module, e_id).size
	}
	err_al UInt32 := if e_id == MIR_TY_VOID {
		1
	} else {
		type_layout(module, e_id).align
	}
	off1 := align_up(1, ok_al)
	off2 := align_up(off1 + ok_sz, err_al)
	al0 UInt32 := if ok_al > err_al { ok_al } else { err_al }
	al UInt32 := if al0 > 1 { al0 } else { 1 }
	sz := align_up(off2 + err_sz, al)
	return TypeLayout(sz, al, u32_list3(0, off1, off2))
}

// A Set shares the table of its key and value types with Map: its types are numbered
// from their own base.
export fn map_or_set_idx(ty UInt32) Int {
	if ty >= MIR_TY_SET_BASE { return (ty - MIR_TY_SET_BASE).to_int() }
	return (ty - MIR_TY_MAP_BASE).to_int()
}

// The tag and every case's fields of an enum, as one block: the value of an inline
// enum, and what a boxed enum's heap block holds.
export fn enum_block_layout(module &MirModule, en &MirEnum) TypeLayout {
	if en.boxed { return boxed_block_layout(module, en) }

	var off UInt32 = 8
	var max_al UInt32 = 8
	var offs = List[UInt32]()
	offs.append(0)

	for ft in en.flat_field_types {
		fl := type_layout(module, ft)
		off = align_up(off, fl.align)
		offs.append(off)
		off += fl.size
		if fl.align > max_al { max_al = fl.align }
	}

	return TypeLayout(align_up(off, max_al), max_al, offs)
}

// A boxed enum's block holds the tag, then only the fields of the case it is, so the
// cases share the space after the tag. The offsets are those of every flat field in its
// own case; the size is the largest case.
fn boxed_block_layout(module &MirModule, en &MirEnum) TypeLayout {
	var offs = List[UInt32]()
	offs.append(0)

	var size UInt32 = 8

	for ci in 0..en.case_names.length().to_int_wrapping() {
		stop := if ci + 1 < en.case_flat_offsets.length().to_int_wrapping() {
			en.case_flat_offsets[ci + 1].to_int()
		} else {
			en.flat_field_types.length().to_int_wrapping()
		}
		var off UInt32 = 8

		for fi in en.case_flat_offsets[ci].to_int()..stop {
			fl := type_layout(module, en.flat_field_types[fi])
			off = align_up(off, fl.align)
			offs.append(off)
			off += fl.size
		}

		if off > size { size = off }
	}

	return TypeLayout(align_up(size, 8), 8, offs)
}

// A boxed enum is held as the address of its heap block: its value is the address of
// a word that holds it, as for any other one-word aggregate.
export fn is_boxed_enum(module &MirModule, ty UInt32) Bool {
	if ty < MIR_TY_ENUM_BASE or ty >= MIR_TY_LIST_BASE { return false }

	idx := (ty - MIR_TY_ENUM_BASE).to_int()
	return idx < module.enums.length().to_int_wrapping() and module.enums[idx].boxed
}

export fn type_layout(module &MirModule, ty UInt32) TypeLayout {
	empty List[UInt32] := []
	if ty == MIR_TY_VOID { return TypeLayout(0, 1, empty) }
	if ty == MIR_TY_BOOL or ty == MIR_TY_INT8 or ty == MIR_TY_UINT8 {
		return TypeLayout(1, 1, empty)
	}
	if ty == MIR_TY_INT16 or ty == MIR_TY_UINT16 { return TypeLayout(2, 2, empty) }
	if ty == MIR_TY_INT32 or ty == MIR_TY_UINT32 or ty == MIR_TY_FLOAT32 {
		return TypeLayout(4, 4, empty)
	}
	if (
		ty == MIR_TY_INT
		or ty == MIR_TY_UINT64
		or ty == MIR_TY_FLOAT64
		or (
			ty < MIR_TY_STRUCT_BASE and ty != MIR_TY_STRING and not mir_is_bytes(ty)
			and ty != TY_ERROR_VAL
		)
	) {
		return TypeLayout(8, 8, empty)
	}
	if ty == MIR_TY_STRING or ty == TY_ERROR_VAL {
		return TypeLayout(16, 8, u32_list2(0, 8))
	}
	if mir_is_bytes(ty) or (ty >= MIR_TY_LIST_BASE and ty < MIR_TY_MAP_BASE) {
		return TypeLayout(24, 8, u32_list3(0, 8, 16))
	}

	if ty >= MIR_TY_MAP_BASE and ty < MIR_TY_PROMISE_BASE {
		var offs = List[UInt32]()
		offs.append(0)
		offs.append(8)
		offs.append(16)
		offs.append(24)
		offs.append(32)
		offs.append(40)
		offs.append(48)
		return TypeLayout(56, 8, offs)
	}

	// A closure is its function address and its environment pointer.
	if ty >= MIR_TY_FN_BASE and ty < MIR_TY_RESULT_BASE {
		return TypeLayout(16, 8, u32_list2(0, 8))
	}
	if ty >= MIR_TY_PROMISE_BASE and ty < MIR_TY_FN_BASE {
		return result_layout(
			module, result_ok_type(module, ty), result_err_type(module, ty)
		)
	}
	if is_boxed_opt(module, ty) { return TypeLayout(8, 8, [0]) }

	if ty >= MIR_TY_NULLABLE_BASE {
		inner_id := ty - MIR_TY_NULLABLE_BASE
		if inner_id == MIR_TY_VOID {
			return TypeLayout(1, 1, u32_list2(0, 1))
		}

		il := type_layout(module, inner_id)
		off1 := align_up(1, il.align)
		al UInt32 := if il.align > 1 { il.align } else { 1 }
		sz := align_up(off1 + il.size, al)
		return TypeLayout(sz, al, u32_list2(0, off1))
	}

	if ty >= MIR_TY_RESULT_BASE {
		return result_layout(
			module, result_ok_type(module, ty), result_err_type(module, ty)
		)
	}

	if ty >= MIR_TY_STRUCT_BASE and ty < MIR_TY_ENUM_BASE {
		idx := (ty - MIR_TY_STRUCT_BASE).to_int()
		if idx >= module.structs.length().to_int_wrapping() {
			return TypeLayout(0, 1, empty)
		}

		st := module.structs[idx]
		if st.is_iface {
			return TypeLayout(16, 8, u32_list2(0, 8))
		}

		var off UInt32 = 0
		var max_al UInt32 = 1
		var offs = List[UInt32]()

		for fi in 0..st.field_types.length().to_int_wrapping() {
			ft := if fi < st.field_is_ptr.length().to_int_wrapping() and st.field_is_ptr[
				fi
			] {
				MIR_TY_INT
			} else {
				st.field_types[fi]
			}
			fl := type_layout(module, ft)
			off = align_up(off, fl.align)
			offs.append(off)
			off += fl.size
			if fl.align > max_al { max_al = fl.align }
		}

		return TypeLayout(align_up(off, max_al), max_al, offs)
	}

	if ty >= MIR_TY_ENUM_BASE and ty < MIR_TY_LIST_BASE {
		idx := (ty - MIR_TY_ENUM_BASE).to_int()

		if idx >= module.enums.length().to_int_wrapping() {
			var offs = List[UInt32]()
			offs.append(0)
			return TypeLayout(8, 8, offs)
		}

		en := module.enums[idx]
		if en.boxed { return TypeLayout(8, 8, [0]) }

		return enum_block_layout(module, en)
	}

	return TypeLayout(8, 8, empty)
}

export fn same_abi_ty(module &MirModule, a, b UInt32) Bool {
	if a == b { return true }
	if a == MIR_TY_VOID or b == MIR_TY_VOID { return a == b }
	if is_scalar_ty(a) and is_scalar_ty(b) {
		return cl_scalar_ty(a) == cl_scalar_ty(b)
	}
	if is_scalar_ty(a) or is_scalar_ty(b) { return false }

	la := type_layout(module, a)
	lb := type_layout(module, b)
	return la.size == lb.size and la.align == lb.align
}

// Internal ms_fn_* signature:
// - Aggregate return -> hidden first `sret` param (CL_I64), void return.
// - Scalar return -> direct scalar return.
// - `var` param or aggregate param -> CL_I64 pointer.
// - Scalar param -> direct scalar param.
export fn declare_internal_sig(c UInt64, module &MirModule, f &MirFunc) UInt32 {
	sig := ms_cl_sig_new(c)
	if has_sret(f.ret_type) {
		ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
	}

	for p in 0..f.param_count.to_int() {
		pty := f.local_types[p]
		is_var := p < f.param_is_var.length().to_int_wrapping() and f.param_is_var[p]

		if is_var or not is_scalar_ty(pty) {
			ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
		} else {
			ms_cl_sig_param(c, sig, cl_scalar_ty(pty), CL_EXT_NONE)
		}
	}

	if f.ret_type != MIR_TY_VOID and is_scalar_ty(f.ret_type) {
		ms_cl_sig_ret(c, sig, cl_scalar_ty(f.ret_type), CL_EXT_NONE)
	}
	return sig
}

// Interface thunk signature:
// - Aggregate return -> hidden first `sret` param (CL_I64), void return.
// - Param 0 (`self`) -> always CL_I64 pointer.
// - Params 1.. -> CL_I64 if `var` or aggregate, else direct scalar.
export fn declare_thunk_sig(c UInt64, module &MirModule, mf &MirFunc) UInt32 {
	sig := ms_cl_sig_new(c)
	if has_sret(mf.ret_type) {
		ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
	}
	ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)

	for p in 1..mf.param_count.to_int() {
		pty := mf.local_types[p]
		is_var := p < mf.param_is_var.length().to_int_wrapping() and mf.param_is_var[p]

		if is_var or not is_scalar_ty(pty) {
			ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
		} else {
			ms_cl_sig_param(c, sig, cl_scalar_ty(pty), CL_EXT_NONE)
		}
	}

	if mf.ret_type != MIR_TY_VOID and is_scalar_ty(mf.ret_type) {
		ms_cl_sig_ret(c, sig, cl_scalar_ty(mf.ret_type), CL_EXT_NONE)
	}
	return sig
}

fn declare_raw_nullable_params(c UInt64, sig, nty UInt32) Void {
	inner_id := nty - MIR_TY_NULLABLE_BASE
	ms_cl_sig_param(c, sig, CL_I8, CL_EXT_NONE)

	if is_extern_direct(inner_id) {
		ms_cl_sig_param(c, sig, cl_scalar_ty(inner_id), CL_EXT_NONE)
	} else {
		ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
	}
}

// The Cranelift extension for the one `c_ext` gives a C argument.
export fn cl_ext(ty UInt32) UInt32 {
	ext := c_ext(ty)
	if ext == C_EXT_ZERO { return CL_EXT_U }
	if ext == C_EXT_SIGN { return CL_EXT_S }

	return CL_EXT_NONE
}

// Extern "C" / msrt_* / msstd_* signature matching emit_llvm.ms.
export fn declare_extern_sig(c UInt64, module &MirModule, f &MirFunc) UInt32 {
	sig := ms_cl_sig_new(c)
	kinds := described_kinds(module, f.name)
	limit := described_count(kinds, f.ret_type)
	var ki = 0

	for p in 0..f.param_count.to_int() {
		pty := f.local_types[p]
		is_var := p < f.param_is_var.length().to_int_wrapping() and f.param_is_var[p]

		// A generic native's type descriptors come before the operand they describe.
		while ki < limit and is_desc_kind(kinds[ki]) {
			ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
			ki += 1
		}

		raw_record := is_raw_record(kinds, ki, limit, pty)
		span := kind_span(module, kinds, ki, limit, pty)
		by_address := (
			ki < limit and (kinds[ki] == NS_ADDR_MUT or kinds[ki] == NS_ADDR_IN)
		)
		ki += span

		if raw_record {
			st := module.structs[(pty - MIR_TY_STRUCT_BASE).to_int()]
			for fty in st.field_types {
				declare_raw_nullable_params(c, sig, fty)
			}
		} else if (
			by_address
			or (pty >= MIR_TY_FN_BASE and pty < MIR_TY_RESULT_BASE and not is_var)
		) {
			ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
		} else if is_var {
			ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
		} else if is_extern_direct(pty) {
			ms_cl_sig_param(c, sig, cl_scalar_ty(pty), cl_ext(pty))
		} else if pty >= MIR_TY_NULLABLE_BASE {
			inner_id := pty - MIR_TY_NULLABLE_BASE

			if inner_id >= MIR_TY_FN_BASE and inner_id < MIR_TY_RESULT_BASE {
				ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
			} else {
				declare_raw_nullable_params(c, sig, pty)
			}
		} else {
			ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
		}
	}

	while ki < limit and is_desc_kind(kinds[ki]) {
		ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
		ki += 1
	}

	if f.ret_type == MIR_TY_VOID {
		return sig
	}

	if is_extern_direct(f.ret_type) {
		ms_cl_sig_ret(c, sig, cl_scalar_ty(f.ret_type), CL_EXT_NONE)
		return sig
	}

	if is_word_ty(module, f.ret_type) {
		ms_cl_sig_ret(c, sig, CL_I64, CL_EXT_NONE)
		return sig
	}

	if mir_is_result(f.ret_type) {
		ok_id := result_ok_type(module, f.ret_type)
		if ok_id != MIR_TY_VOID or result_has_out_slot(kinds) {
			ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
		}
		if not result_in_place(kinds) {
			ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
		}
		ms_cl_sig_ret(c, sig, CL_I8, CL_EXT_NONE)
		return sig
	}

	if f.ret_type >= MIR_TY_NULLABLE_BASE {
		ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_ret(c, sig, CL_I8, CL_EXT_NONE)
		return sig
	}

	ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
	return sig
}
