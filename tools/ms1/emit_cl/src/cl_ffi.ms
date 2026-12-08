// Manuscript `extern fn` bindings to `src/compiler/emit_cl/cranelift_shim.c`
// (`libms_cranelift_shim.a`) covering all 68 `ms_cl_*` APIs and 119 constants.
import Bytes from "@std/bytes.ms"

// Cranelift types (cl_type)
export CL_I8 UInt32 := 0
export CL_I16 UInt32 := 1
export CL_I32 UInt32 := 2
export CL_I64 UInt32 := 3
export CL_F32 UInt32 := 4
export CL_F64 UInt32 := 5
// ABI parameter/return extensions (cl_ext)
export CL_EXT_NONE UInt32 := 0
export CL_EXT_U UInt32 := 1
export CL_EXT_S UInt32 := 2
// Linkage (cl_linkage)
export CL_IMPORT UInt32 := 0
export CL_EXPORT UInt32 := 1
export CL_LOCAL UInt32 := 2
export CL_PREEMPTIBLE UInt32 := 3
// Memory flags (cl_mem)
export CL_NOTRAP UInt32 := 1
export CL_ALIGNED UInt32 := 2
export CL_NOTRAP_ALIGNED UInt32 := 3
export CL_READONLY UInt32 := 4
export CL_CAN_MOVE UInt32 := 8
// Unary ops (cl_unop)
export CL_INEG UInt32 := 0
export CL_BNOT UInt32 := 1
export CL_CLZ UInt32 := 2
export CL_CTZ UInt32 := 3
export CL_POPCNT UInt32 := 4
export CL_BSWAP UInt32 := 5
export CL_BITREV UInt32 := 6
export CL_IABS UInt32 := 7
export CL_FNEG UInt32 := 8
export CL_FABS UInt32 := 9
export CL_SQRT UInt32 := 10
export CL_CEIL UInt32 := 11
export CL_FLOOR UInt32 := 12
export CL_TRUNC UInt32 := 13
export CL_NEAREST UInt32 := 14
// Binary ops (cl_binop)
export CL_IADD UInt32 := 0
export CL_ISUB UInt32 := 1
export CL_IMUL UInt32 := 2
export CL_SDIV UInt32 := 3
export CL_UDIV UInt32 := 4
export CL_SREM UInt32 := 5
export CL_UREM UInt32 := 6
export CL_BAND UInt32 := 7
export CL_BOR UInt32 := 8
export CL_BXOR UInt32 := 9
export CL_ISHL UInt32 := 10
export CL_SSHR UInt32 := 11
export CL_USHR UInt32 := 12
export CL_ROTL UInt32 := 13
export CL_ROTR UInt32 := 14
export CL_UMULHI UInt32 := 15
export CL_SMULHI UInt32 := 16
export CL_FADD UInt32 := 17
export CL_FSUB UInt32 := 18
export CL_FMUL UInt32 := 19
export CL_FDIV UInt32 := 20
export CL_FMIN UInt32 := 21
export CL_FMAX UInt32 := 22
export CL_FCOPYSIGN UInt32 := 23
export CL_SMIN UInt32 := 24
export CL_SMAX UInt32 := 25
export CL_UMIN UInt32 := 26
export CL_UMAX UInt32 := 27
export CL_BAND_NOT UInt32 := 28
export CL_BOR_NOT UInt32 := 29
export CL_BXOR_NOT UInt32 := 30
// Overflow ops (cl_ovfop)
export CL_SADD_OVF UInt32 := 0
export CL_UADD_OVF UInt32 := 1
export CL_SSUB_OVF UInt32 := 2
export CL_USUB_OVF UInt32 := 3
export CL_SMUL_OVF UInt32 := 4
export CL_UMUL_OVF UInt32 := 5
// Casts (cl_castop)
export CL_UEXTEND UInt32 := 0
export CL_SEXTEND UInt32 := 1
export CL_IREDUCE UInt32 := 2
export CL_FPROMOTE UInt32 := 3
export CL_FDEMOTE UInt32 := 4
export CL_FCVT_FROM_SINT UInt32 := 5
export CL_FCVT_FROM_UINT UInt32 := 6
export CL_FCVT_TO_SINT UInt32 := 7
export CL_FCVT_TO_UINT UInt32 := 8
export CL_FCVT_TO_SINT_SAT UInt32 := 9
export CL_FCVT_TO_UINT_SAT UInt32 := 10
export CL_BITCAST UInt32 := 11
// Integer comparisons (cl_icmp_cc)
export CL_EQ UInt32 := 0
export CL_NE UInt32 := 1
export CL_SLT UInt32 := 2
export CL_SGE UInt32 := 3
export CL_SGT UInt32 := 4
export CL_SLE UInt32 := 5
export CL_ULT UInt32 := 6
export CL_UGE UInt32 := 7
export CL_UGT UInt32 := 8
export CL_ULE UInt32 := 9
// Float comparisons (cl_fcmp_cc)
export CL_FEQ UInt32 := 0
export CL_FNE UInt32 := 1
export CL_FLT UInt32 := 2
export CL_FLE UInt32 := 3
export CL_FGT UInt32 := 4
export CL_FGE UInt32 := 5
export CL_FORD UInt32 := 6
export CL_FUNO UInt32 := 7
export CL_FUEQ UInt32 := 8
export CL_FONE UInt32 := 9
export CL_FULT UInt32 := 10
export CL_FULE UInt32 := 11
export CL_FUGT UInt32 := 12
export CL_FUGE UInt32 := 13
// Atomic RMW ops (cl_rmwop)
export CL_RMW_ADD UInt32 := 0
export CL_RMW_SUB UInt32 := 1
export CL_RMW_AND UInt32 := 2
export CL_RMW_NAND UInt32 := 3
export CL_RMW_OR UInt32 := 4
export CL_RMW_XOR UInt32 := 5
export CL_RMW_XCHG UInt32 := 6
export CL_RMW_UMIN UInt32 := 7
export CL_RMW_UMAX UInt32 := 8
export CL_RMW_SMIN UInt32 := 9
export CL_RMW_SMAX UInt32 := 10
// Data relocation kinds (cl_reloc.kind)
export CL_RELOC_FUNC UInt32 := 0
export CL_RELOC_DATA UInt32 := 1

// Loader
export extern fn ms_cl_load(path String) Int

export extern fn ms_cl_last_error() String

// Module lifecycle
export extern fn ms_cl_new(triple String, keys, vals List[String]) UInt64

export extern fn ms_cl_error(c UInt64) String

export extern fn ms_cl_free(c UInt64) Void

// Signatures, declarations, data & DWARF
export extern fn ms_cl_sig_new(c UInt64) UInt32

export extern fn ms_cl_sig_variadic(c UInt64, sig UInt32) Void

export extern fn ms_cl_sig_param(c UInt64, sig, ty, ext UInt32) Void

export extern fn ms_cl_sig_ret(c UInt64, sig, ty, ext UInt32) Void

export extern fn ms_cl_declare_func(c UInt64, name String, sig, link UInt32) UInt32

export extern fn ms_cl_declare_data(
	c UInt64,
	name String,
	link UInt32,
	writable,
	tls Bool,
) UInt32

export extern fn ms_cl_define_data(
	c UInt64,
	data UInt32,
	bytes Bytes,
	len,
	align UInt32,
	reloc_offsets,
	reloc_kinds,
	reloc_targets List[UInt32],
	reloc_addends List[Int],
) Void

export extern fn ms_cl_dwarf_file(c UInt64, index UInt32, path String) Void

export extern fn ms_cl_dwarf_dir(c UInt64, dir String) Void

export extern fn ms_cl_func_name(c UInt64, func UInt32, name String) Void

// Function builder lifecycle & debug info
export extern fn ms_cl_fn_new(c UInt64) UInt64

export extern fn ms_cl_fn_free(f UInt64) Void

export extern fn ms_cl_fn_error(f UInt64) String

export extern fn ms_cl_fn_begin(f UInt64, func UInt32) Void

export extern fn ms_cl_fn_end(f UInt64) Int

export extern fn ms_cl_wait(c UInt64) Int

export extern fn ms_cl_srcloc(f UInt64, file, line, column UInt32) Void

export extern fn ms_cl_var(
	f UInt64,
	value UInt32,
	name,
	type_name String,
	size,
	encoding UInt32,
	param Int32,
) Void

export extern fn ms_cl_func_addr(f UInt64, func UInt32) UInt32

export extern fn ms_cl_data_addr(f UInt64, data UInt32) UInt32

export extern fn ms_cl_call(
	f UInt64,
	func UInt32,
	args List[UInt32],
	nrets UInt32,
) List[UInt32]

export extern fn ms_cl_call_indirect(
	f UInt64,
	sig,
	callee UInt32,
	args List[UInt32],
	nrets UInt32,
) List[UInt32]

export extern fn ms_cl_dump(f UInt64) String

// Basic blocks
export extern fn ms_cl_block_new(f UInt64) UInt32

export extern fn ms_cl_block_param_add(f UInt64, blk, ty UInt32) UInt32

export extern fn ms_cl_block_param(f UInt64, blk, index UInt32) UInt32

export extern fn ms_cl_entry(f UInt64) UInt32

export extern fn ms_cl_enter(f UInt64, blk UInt32) Void

export extern fn ms_cl_seal(f UInt64, blk UInt32) Void

export extern fn ms_cl_seal_all(f UInt64) Void

export extern fn ms_cl_cold(f UInt64, blk UInt32) Void

// Stack slots, constants, arithmetic, casts & comparisons
export extern fn ms_cl_stack_slot(f UInt64, size UInt32, align_shift UInt8) UInt32

export extern fn ms_cl_stack_addr(f UInt64, slot UInt32, off Int32) UInt32

export extern fn ms_cl_sp(f UInt64) UInt32

export extern fn ms_cl_iconst(f UInt64, ty UInt32, k Int) UInt32

export extern fn ms_cl_f32const(f UInt64, k Float32) UInt32

export extern fn ms_cl_f64const(f UInt64, k Float) UInt32

export extern fn ms_cl_unary(f UInt64, op, x UInt32) UInt32

export extern fn ms_cl_binary(f UInt64, op, x, y UInt32) UInt32

export extern fn ms_cl_ovf(f UInt64, op, x, y UInt32) UInt64

export extern fn ms_cl_cast(f UInt64, op, ty, x UInt32) UInt32

export extern fn ms_cl_icmp(f UInt64, cc, x, y UInt32) UInt32

export extern fn ms_cl_fcmp(f UInt64, cc, x, y UInt32) UInt32

export extern fn ms_cl_select(f UInt64, cond, a, b UInt32) UInt32

// Memory operations
export extern fn ms_cl_load_mem(f UInt64, ty, flags, base UInt32, off Int32) UInt32

export extern fn ms_cl_load_ext(
	f UInt64,
	bits UInt32,
	is_signed Bool,
	ty,
	flags,
	base UInt32,
	off Int32,
) UInt32

export extern fn ms_cl_store(f UInt64, flags, v, base UInt32, off Int32) Void

export extern fn ms_cl_copy(f UInt64, dst, src, bytes UInt32) Void

export extern fn ms_cl_copy_dyn(f UInt64, dst, src, n UInt32) Void

export extern fn ms_cl_fill(f UInt64, dst UInt32, byte UInt8, bytes UInt32) Void

export extern fn ms_cl_store_trunc(
	f UInt64,
	bits,
	flags,
	v,
	base UInt32,
	off Int32,
) Void

// Atomics & fences
export extern fn ms_cl_atomic_load(f UInt64, ty, flags, addr UInt32) UInt32

export extern fn ms_cl_atomic_store(f UInt64, flags, v, addr UInt32) Void

export extern fn ms_cl_atomic_rmw(f UInt64, op, ty, flags, addr, x UInt32) UInt32

export extern fn ms_cl_atomic_cas(f UInt64, flags, addr, expected, repl UInt32) UInt32

export extern fn ms_cl_fence(f UInt64) Void

// Control flow terminators
export extern fn ms_cl_jump(f UInt64, blk UInt32, args List[UInt32]) Void

export extern fn ms_cl_brif(
	f UInt64,
	cond,
	t UInt32,
	targs List[UInt32],
	e UInt32,
	eargs List[UInt32],
) Void

export extern fn ms_cl_switch(
	f UInt64,
	v,
	dflt UInt32,
	keys List[UInt64],
	targets List[UInt32],
) Void

export extern fn ms_cl_ret(f UInt64, args List[UInt32]) Void

export extern fn ms_cl_trap(f UInt64, code UInt8) Void

// Finalization & debug range queries
export extern fn ms_cl_finish(c UInt64) Bytes

export extern fn ms_cl_func_info(c UInt64, func UInt32) List[UInt64]

export extern fn ms_cl_func_ranges(c UInt64, func UInt32) List[UInt32]
