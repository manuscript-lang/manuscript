// Manuscript `extern fn` bindings to `src/compiler/emit_cl/cranelift_shim.c`
// (`libms_cranelift_shim.a`).
import Bytes from "@std/bytes.ms"

// Cranelift types (cl_type)
export CL_I8 UInt32 := 0
export CL_I32 UInt32 := 2
export CL_I64 UInt32 := 3
// Linkage (cl_linkage)
export CL_IMPORT UInt32 := 0
export CL_EXPORT UInt32 := 1
export CL_LOCAL UInt32 := 2
// Memory flags
export CL_NOTRAP_ALIGNED UInt32 := 3
// Binary ops (cl_binop)
export CL_IADD UInt32 := 0
export CL_ISUB UInt32 := 1
export CL_IMUL UInt32 := 2
export CL_SDIV UInt32 := 3
export CL_SREM UInt32 := 5
export CL_BAND UInt32 := 7
export CL_BOR UInt32 := 8
export CL_BXOR UInt32 := 9
// Overflow ops (cl_ovfop)
export CL_SADD_OVF UInt32 := 0
export CL_SSUB_OVF UInt32 := 2
export CL_SMUL_OVF UInt32 := 4
// Casts (cl_castop)
export CL_IREDUCE UInt32 := 2
// Integer comparisons (cl_icmp_cc)
export CL_EQ UInt32 := 0
export CL_NE UInt32 := 1
export CL_SLT UInt32 := 2
export CL_SGE UInt32 := 3
export CL_SGT UInt32 := 4
export CL_SLE UInt32 := 5

export extern fn ms_cl_load(path String) Int

export extern fn ms_cl_last_error() String

export extern fn ms_cl_new(triple String, keys, vals List[String]) UInt64

export extern fn ms_cl_error(c UInt64) String

export extern fn ms_cl_free(c UInt64) Void

export extern fn ms_cl_sig_new(c UInt64) UInt32

export extern fn ms_cl_sig_param(c UInt64, sig, ty, ext UInt32) Void

export extern fn ms_cl_sig_ret(c UInt64, sig, ty, ext UInt32) Void

export extern fn ms_cl_declare_func(c UInt64, name String, sig, link UInt32) UInt32

export extern fn ms_cl_fn_new(c UInt64) UInt64

export extern fn ms_cl_fn_free(f UInt64) Void

export extern fn ms_cl_fn_begin(f UInt64, func UInt32) Void

export extern fn ms_cl_fn_end(f UInt64) Int

export extern fn ms_cl_block_new(f UInt64) UInt32

export extern fn ms_cl_block_param(f UInt64, blk, index UInt32) UInt32

export extern fn ms_cl_entry(f UInt64) UInt32

export extern fn ms_cl_enter(f UInt64, blk UInt32) Void

export extern fn ms_cl_seal_all(f UInt64) Void

export extern fn ms_cl_stack_slot(f UInt64, size UInt32, align_shift UInt8) UInt32

export extern fn ms_cl_stack_addr(f UInt64, slot UInt32, off Int32) UInt32

export extern fn ms_cl_iconst(f UInt64, ty UInt32, k Int) UInt32

export extern fn ms_cl_binary(f UInt64, op, x, y UInt32) UInt32

export extern fn ms_cl_ovf(f UInt64, op, x, y UInt32) UInt64

export extern fn ms_cl_cast(f UInt64, op, ty, x UInt32) UInt32

export extern fn ms_cl_icmp(f UInt64, cc, x, y UInt32) UInt32

export extern fn ms_cl_load_mem(f UInt64, ty, flags, base UInt32, off Int32) UInt32

export extern fn ms_cl_store(f UInt64, flags, v, base UInt32, off Int32) Void

export extern fn ms_cl_call(
	f UInt64,
	func UInt32,
	args List[UInt32],
	nrets UInt32,
) List[UInt32]

export extern fn ms_cl_jump(f UInt64, blk UInt32, args List[UInt32]) Void

export extern fn ms_cl_brif(
	f UInt64,
	cond,
	t UInt32,
	targs List[UInt32],
	e UInt32,
	eargs List[UInt32],
) Void

export extern fn ms_cl_ret(f UInt64, args List[UInt32]) Void

export extern fn ms_cl_trap(f UInt64, code UInt8) Void

export extern fn ms_cl_finish(c UInt64) Bytes
