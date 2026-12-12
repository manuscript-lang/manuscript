// ms: allow_effect ffi

// The Cranelift side of a call to C that passes or returns a C struct by value, as
// `emit_c_call.ms` is for LLVM: the signature and the call follow `c_classify`
// (`@mir/c_call.ms`). A struct is copied leaf by leaf between its Manuscript value and
// C layout in a stack area, and the parts are loaded from (or stored to) that area.
import (
	cl_ext, cl_scalar_ty, type_layout from "./cl_abi.ms",
	CL_BITCAST,
	CL_EQ,
	CL_EXT_NONE,
	CL_F32,
	CL_F64,
	CL_FPROMOTE,
	CL_I16,
	CL_I32,
	CL_I64,
	CL_I8,
	CL_NE,
	CL_NOTRAP,
	CL_SEXTEND,
	CL_UEXTEND,
	ms_cl_call,
	ms_cl_call_indirect,
	ms_cl_cast,
	ms_cl_f64const,
	ms_cl_func_addr,
	ms_cl_icmp,
	ms_cl_iconst,
	ms_cl_load_mem,
	ms_cl_select,
	ms_cl_sig_new,
	ms_cl_sig_param,
	ms_cl_sig_ret,
	ms_cl_sig_variadic,
	ms_cl_stack_addr,
	ms_cl_stack_slot,
	ms_cl_store from "./cl_ffi.ms",
	CArg,
	C_ABI_APPLE_ARM64,
	C_ABI_WIN64,
	C_PART_F32,
	C_PART_F64,
	C_PART_I16,
	C_PART_I32,
	C_PART_I8,
	C_PASS_ADDRESS,
	C_PASS_PARTS,
	C_PASS_PLAIN,
	C_PASS_SRET,
	c_area_bytes,
	c_classify,
	c_layout,
	c_operand_order,
	is_c_struct,
	is_nullable_word_struct from "@mir/c_call.ms",
	MIR_TY_BOOL,
	MIR_TY_INT32,
	MIR_TY_STRUCT_BASE,
	MIR_TY_VOID,
	MirFunc,
	MirModule from "@mir/mir.ms",
)

fn part_ty(kind Int) UInt32 {
	if kind == C_PART_I8 { return CL_I8 }
	if kind == C_PART_I16 { return CL_I16 }
	if kind == C_PART_I32 { return CL_I32 }
	if kind == C_PART_F32 { return CL_F32 }
	if kind == C_PART_F64 { return CL_F64 }

	return CL_I64
}

fn u32(n Int) UInt32 => n.to_uint32() or 0

fn i32(n Int) Int32 => n.to_int32() or 0

// A C pointer (`Ptr[T]`/`ConstPtr[T]`, an `extern type`): one word in a one-field
// struct.
fn is_word_struct(module &MirModule, ty UInt32) Bool {
	if (
		ty < MIR_TY_STRUCT_BASE or is_c_struct(module, ty)
		or is_nullable_word_struct(module, ty)
	) {
		return false
	}

	at := (ty - MIR_TY_STRUCT_BASE).to_int()
	return at < module.structs.length().to_int_wrapping() and module.structs[at].is_word
}

// The Cranelift type of a scalar C operand or leaf.
fn scalar_ty(module &MirModule, ty UInt32) UInt32 {
	if is_word_struct(module, ty) or is_nullable_word_struct(module, ty) {
		return CL_I64
	}
	return cl_scalar_ty(ty)
}

// Reads a nullable word struct (`{ i8 tag, pad 7, i64 word }`) at `addr + offset` as an
// `i64` C pointer (`0` = null).
fn opt_ptr_to_i64(b UInt64, addr UInt32, offset Int) UInt32 {
	tag := ms_cl_load_mem(b, CL_I8, CL_NOTRAP, addr, i32(offset))
	word := ms_cl_load_mem(b, CL_I64, CL_NOTRAP, addr, i32(offset + 8))
	present := ms_cl_icmp(b, CL_NE, tag, ms_cl_iconst(b, CL_I8, 0))
	return ms_cl_select(b, present, word, ms_cl_iconst(b, CL_I64, 0))
}

// Writes an `i64` C pointer (`0` = null) into a nullable word struct
// (`{ i8 tag, pad 7, i64 word }`) at `addr + offset`.
fn i64_to_opt_ptr(b UInt64, raw, addr UInt32, offset Int) Void {
	nz := ms_cl_icmp(b, CL_NE, raw, ms_cl_iconst(b, CL_I64, 0))
	ms_cl_store(b, CL_NOTRAP, nz, addr, i32(offset))
	ms_cl_store(b, CL_NOTRAP, raw, addr, i32(offset + 8))
}

// One scalar of a C struct value: its offset in the Manuscript value and its type.
type Leaf {
	offset Int
	ty UInt32
	is_bool, is_opt_ptr Bool = false
}

// The leaves of C struct `ty` in field order, as `c_layout` lists their C offsets.
fn leaves_of(module &MirModule, ty UInt32, base Int, var out &List[Leaf]) Void {
	st := module.structs[(ty - MIR_TY_STRUCT_BASE).to_int()]
	lay := type_layout(module, ty)

	for fi in 0..st.field_types.length().to_int_wrapping() {
		fty := st.field_types[fi]
		at := base + lay.offsets[fi].to_int()

		if is_c_struct(module, fty) {
			leaves_of(module, fty, at, out)
		} else {
			out.append(Leaf(
				at, scalar_ty(module, fty), fty == MIR_TY_BOOL,
				is_nullable_word_struct(module, fty)
			))
		}
	}
}

fn area(b UInt64, bytes Int) UInt32 {
	slot := ms_cl_stack_slot(b, u32(bytes), 4)
	addr := ms_cl_stack_addr(b, slot, 0)
	zero := ms_cl_iconst(b, CL_I64, 0)
	for off in 0..bytes / 8 {
		ms_cl_store(b, CL_NOTRAP, zero, addr, i32(off * 8))
	}
	return addr
}

// Copies Manuscript struct `value` (an address) of type `ty` into C layout at `to`.
fn to_c(b UInt64, module &MirModule, ty, value, to UInt32) Void {
	layout := c_layout(module, ty)
	var leaves List[Leaf] = []
	leaves_of(module, ty, 0, leaves)

	for at in 0..leaves.length().to_int_wrapping() {
		leaf := leaves[at]
		v := if leaf.is_opt_ptr {
			opt_ptr_to_i64(b, value, leaf.offset)
		} else {
			ms_cl_load_mem(b, leaf.ty, CL_NOTRAP, value, i32(leaf.offset))
		}
		ms_cl_store(b, CL_NOTRAP, v, to, i32(layout.offsets[at]))
	}
}

// Copies a struct of type `ty` from C layout at `from` into Manuscript value `value`.
fn from_c(b UInt64, module &MirModule, ty, from, value UInt32) Void {
	layout := c_layout(module, ty)
	var leaves List[Leaf] = []
	leaves_of(module, ty, 0, leaves)

	for at in 0..leaves.length().to_int_wrapping() {
		leaf := leaves[at]
		var v = ms_cl_load_mem(b, leaf.ty, CL_NOTRAP, from, i32(layout.offsets[at]))

		if leaf.is_opt_ptr {
			i64_to_opt_ptr(b, v, value, leaf.offset)
		} else {
			if leaf.is_bool {
				v = ms_cl_icmp(b, CL_NE, v, ms_cl_iconst(b, CL_I8, 0))
			}
			ms_cl_store(b, CL_NOTRAP, v, value, i32(leaf.offset))
		}
	}
}

export fn cl_c_slot(b UInt64, bytes Int) UInt32 => area(b, bytes)

export fn cl_c_data_ptr(b UInt64, val UInt32) UInt32 {
	raw := ms_cl_load_mem(b, CL_I64, CL_NOTRAP, val, 0)
	is_zero := ms_cl_icmp(b, CL_EQ, raw, ms_cl_iconst(b, CL_I64, 0))
	return ms_cl_select(b, is_zero, ms_cl_iconst(b, CL_I64, 16), raw)
}

export fn cl_c_load_struct_or_opt(
	b UInt64, module &MirModule, ty, addr, out UInt32
) Void {
	if is_c_struct(module, ty) {
		from_c(b, module, ty, addr, out)
		return
	}

	raw := ms_cl_load_mem(b, CL_I64, CL_NOTRAP, addr, 0)
	i64_to_opt_ptr(b, raw, out, 0)
}

export fn cl_c_store_struct_or_opt(
	b UInt64, module &MirModule, ty, val, addr UInt32
) Void {
	if is_c_struct(module, ty) {
		to_c(b, module, ty, val, addr)
		return
	}

	raw := opt_ptr_to_i64(b, val, 0)
	ms_cl_store(b, CL_NOTRAP, raw, addr, 0)
}

// The signature of extern `f` when it passes or returns a C struct by value.
export fn declare_c_sig(c UInt64, module &MirModule, f &MirFunc) UInt32 {
	sig := ms_cl_sig_new(c)
	csig := c_classify(module, f, module.c_abi)

	// Win64's hidden result pointer: the first parameter.
	if csig.ret.pass == C_PASS_SRET { ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE) }

	for p in c_operand_order(csig) {
		if p < 0 {
			for unused in 0..csig.free_ints {
				ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
			}
			for unused in 0..csig.free_floats {
				ms_cl_sig_param(c, sig, CL_F64, CL_EXT_NONE)
			}
			continue
		}

		arg := csig.params[p]

		if arg.pass == C_PASS_PARTS {
			for kind in arg.parts {
				ms_cl_sig_param(c, sig, part_ty(kind), CL_EXT_NONE)
			}
		} else if arg.pass == C_PASS_ADDRESS {
			ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
		} else {
			pty := f.local_types[p]
			ms_cl_sig_param(c, sig, scalar_ty(module, pty), cl_ext(pty))
		}
	}

	if csig.ret.pass == C_PASS_PARTS {
		for kind in csig.ret.parts { ms_cl_sig_ret(c, sig, part_ty(kind), CL_EXT_NONE) }
	} else if csig.ret.pass == C_PASS_PLAIN and f.ret_type != MIR_TY_VOID {
		ms_cl_sig_ret(c, sig, scalar_ty(module, f.ret_type), CL_EXT_NONE)
	}

	return sig
}

// The arguments a struct classified as `arg` passes, its C copy written first.
fn struct_args(
	b UInt64, module &MirModule, ty UInt32, arg &CArg, value UInt32
) List[UInt32] {
	copy := area(b, c_area_bytes(arg))
	to_c(b, module, ty, value, copy)

	// The address of the copy.
	if arg.pass != C_PASS_PARTS { return [copy] }

	return (0..arg.parts.length().to_int_wrapping()).map(
		k => ms_cl_load_mem(
			b, part_ty(arg.parts[k]), CL_NOTRAP, copy, i32(arg.part_offsets[k])
		)
	)
}

// Calls extern `callee` (declared as `callee_id`) with argument values `args`; `out`
// is the address of the result value for a struct result, else unused. A call through
// a `CFn` has `indirect_addr` (a nonzero value) and the `indirect_sig` it states.
// Returns the scalar result, or 0.
export fn emit_c_call(
	b UInt64, module &MirModule, callee &MirFunc, callee_id UInt32, args &List[UInt32],
	ty, out, indirect_sig, indirect_addr UInt32
) UInt32 {
	sig := c_classify(module, callee, module.c_abi)
	var cargs List[UInt32] = []
	struct_result := sig.ret.pass == C_PASS_PARTS or sig.ret.pass == C_PASS_SRET
	result_area := if struct_result { area(b, c_area_bytes(sig.ret)) } else { 0 }
	if sig.ret.pass == C_PASS_SRET {
		cargs.append(result_area)
	}

	for p in c_operand_order(sig) {
		if p < 0 {
			cargs.extend((0..sig.free_ints).map(unused => ms_cl_iconst(b, CL_I64, 0)))
			cargs.extend((0..sig.free_floats).map(unused => ms_cl_f64const(b, 0.0)))
			continue
		}

		pty := callee.local_types[p]

		if is_c_struct(module, pty) {
			cargs.extend(struct_args(b, module, pty, sig.params[p], args[p]))
		} else if is_word_struct(module, pty) {
			cargs.append(ms_cl_load_mem(b, CL_I64, CL_NOTRAP, args[p], 0))
		} else if is_nullable_word_struct(module, pty) {
			cargs.append(opt_ptr_to_i64(b, args[p], 0))
		} else {
			cargs.append(args[p])
		}
	}

	nrets := if sig.ret.pass == C_PASS_PARTS {
		sig.ret.parts.length()
	} else if sig.ret.pass == C_PASS_PLAIN and ty != MIR_TY_VOID {
		1
	} else {
		0
	}
	rets := if indirect_addr != 0 {
		ms_cl_call_indirect(
			b, indirect_sig, indirect_addr, cargs, u32(nrets.to_int_wrapping())
		)
	} else {
		ms_cl_call(b, callee_id, cargs, u32(nrets.to_int_wrapping()))
	}
	if sig.ret.pass == C_PASS_PARTS {
		for k in 0..rets.length().to_int_wrapping() {
			ms_cl_store(
				b, CL_NOTRAP, rets[k], result_area, i32(sig.ret.part_offsets[k])
			)
		}
	}

	if struct_result {
		from_c(b, module, ty, result_area, out)
		return 0
	}

	if nrets == 0 { return 0 }
	if ty == MIR_TY_BOOL {
		return ms_cl_icmp(b, CL_NE, rets[0], ms_cl_iconst(b, CL_I8, 0))
	}

	if is_word_struct(module, ty) {
		ms_cl_store(b, CL_NOTRAP, rets[0], out, 0)
		return 0
	}

	if is_nullable_word_struct(module, ty) {
		i64_to_opt_ptr(b, rets[0], out, 0)
		return 0
	}

	return rets[0]
}

// Calls variadic extern `callee` (declared as `callee_id`): `args` are its fixed
// parameters and then this call's own arguments, all C scalars or pointers. The call
// states its own signature and goes through the address, so one declaration serves
// every call. System V x86-64 sets `%al` for a variadic signature. Apple's arm64 passes
// each variadic argument in an 8-byte stack slot, which a signature cannot say: the
// registers are used up with unused arguments first, so the variadic ones fall on the
// stack, each widened to 8 bytes. Win64's callee reads a variadic double from its
// integer slot. Returns the scalar result, or 0 (a pointer result is stored to `out`).
export fn emit_variadic_call(
	b, c UInt64, module &MirModule, callee &MirFunc, callee_id UInt32,
	args &List[UInt32], ty, out UInt32
) UInt32 {
	sig := ms_cl_sig_new(c)
	ms_cl_sig_variadic(c, sig)

	apple := module.c_abi == C_ABI_APPLE_ARM64
	var cargs List[UInt32] = []
	var ints = 0
	var floats = 0

	for p in 0..args.length().to_int_wrapping() {
		pty := callee.local_types[p]
		extra := p >= callee.nfixed

		// The variadic arguments start on the stack: use up the registers first.
		if p == callee.nfixed and apple {
			while ints < 8 {
				ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
				cargs.append(ms_cl_iconst(b, CL_I64, 0))
				ints += 1
			}

			while floats < 8 {
				ms_cl_sig_param(c, sig, CL_F64, CL_EXT_NONE)
				cargs.append(ms_cl_f64const(b, 0.0))
				floats += 1
			}
		}

		if is_word_struct(module, pty) {
			ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
			cargs.append(ms_cl_load_mem(b, CL_I64, CL_NOTRAP, args[p], 0))
			ints += 1
			continue
		}

		cty := cl_scalar_ty(pty)

		if cty == CL_F32 and extra {
			// C promotes a variadic float to double.
			ms_cl_sig_param(c, sig, CL_F64, CL_EXT_NONE)
			cargs.append(ms_cl_cast(b, CL_FPROMOTE, CL_F64, args[p]))
			floats += 1
		} else if cty == CL_F64 and extra and module.c_abi == C_ABI_WIN64 {
			ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
			cargs.append(ms_cl_cast(b, CL_BITCAST, CL_I64, args[p]))
			ints += 1
		} else if cty == CL_F32 or cty == CL_F64 {
			ms_cl_sig_param(c, sig, cty, CL_EXT_NONE)
			cargs.append(args[p])
			floats += 1
		} else if cty == CL_I32 and extra and apple {
			signed := pty == MIR_TY_INT32
			ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
			cargs.append(ms_cl_cast(
				b, if signed { CL_SEXTEND } else { CL_UEXTEND }, CL_I64, args[p]
			))
			ints += 1
		} else {
			ms_cl_sig_param(c, sig, cty, cl_ext(pty))
			cargs.append(args[p])
			ints += 1
		}
	}

	returns_word := is_word_struct(module, ty)
	if ty != MIR_TY_VOID {
		ms_cl_sig_ret(
			c, sig, if returns_word { CL_I64 } else { cl_scalar_ty(ty) }, CL_EXT_NONE
		)
	}

	nrets := if ty == MIR_TY_VOID { 0 } else { 1 }
	rets := ms_cl_call_indirect(
		b, sig, ms_cl_func_addr(b, callee_id), cargs, u32(nrets)
	)
	if nrets == 0 { return 0 }

	if returns_word {
		ms_cl_store(b, CL_NOTRAP, rets[0], out, 0)
		return 0
	}

	if ty == MIR_TY_BOOL {
		return ms_cl_icmp(b, CL_NE, rets[0], ms_cl_iconst(b, CL_I8, 0))
	}

	return rets[0]
}
