// ms: allow_effect ffi

// Packed SoA MIR -> Cranelift native object emitter (Debug backend).
import (
	Bytes from "@std/bytes.ms",

	CL_BAND,
	CL_BOR,
	CL_BXOR,
	CL_EQ,
	CL_EXPORT,
	CL_I32,
	CL_I64,
	CL_I8,
	CL_IMPORT,
	CL_IREDUCE,
	CL_LOCAL,
	CL_NE,
	CL_NOTRAP_ALIGNED,
	CL_SADD_OVF,
	CL_SDIV,
	CL_SGE,
	CL_SGT,
	CL_SLE,
	CL_SLT,
	CL_SMUL_OVF,
	CL_SREM,
	CL_SSUB_OVF,
	ms_cl_binary,
	ms_cl_block_new,
	ms_cl_block_param,
	ms_cl_brif,
	ms_cl_call,
	ms_cl_cast,
	ms_cl_declare_func,
	ms_cl_enter,
	ms_cl_entry,
	ms_cl_error,
	ms_cl_finish,
	ms_cl_fn_begin,
	ms_cl_fn_end,
	ms_cl_fn_free,
	ms_cl_fn_new,
	ms_cl_free,
	ms_cl_icmp,
	ms_cl_iconst,
	ms_cl_jump,
	ms_cl_last_error,
	ms_cl_load,
	ms_cl_load_mem,
	ms_cl_new,
	ms_cl_ovf,
	ms_cl_ret,
	ms_cl_seal_all,
	ms_cl_sig_new,
	ms_cl_sig_param,
	ms_cl_sig_ret,
	ms_cl_stack_addr,
	ms_cl_stack_slot,
	ms_cl_store,
	ms_cl_trap from "./cl_ffi.ms",
	MS_EXIT_ABORT from "@abi/abi.ms",
	MIR_NONE,
	MIR_TY_BOOL,
	MIR_TY_VOID,
	MOP_ADD_CHK,
	MOP_AND,
	MOP_BCONST,
	MOP_BRIF,
	MOP_CALL,
	MOP_CMP_EQ,
	MOP_CMP_GT,
	MOP_CMP_LE,
	MOP_CMP_LT,
	MOP_CMP_NE,
	MOP_DIV_CHK,
	MOP_ICONST,
	MOP_JMP,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MOP_MOD_CHK,
	MOP_MUL_CHK,
	MOP_NEG_CHK,
	MOP_NOT,
	MOP_OR,
	MOP_RET,
	MOP_SUB_CHK,
	MirFunc,
	MirModule from "@mir/mir.ms",
)

fn cl_ty(ty UInt32) UInt32 {
	if ty == MIR_TY_BOOL { return CL_I8 }
	return CL_I64
}

fn emit_cl_checked_ovf(b UInt64, exit_fn, op, x, y UInt32) UInt32 {
	packed := ms_cl_ovf(b, op, x, y)
	res := (packed % 4294967296).to_uint32() or 0
	flag := (packed / 4294967296).to_uint32() or 0
	trap_blk := ms_cl_block_new(b)
	ok_blk := ms_cl_block_new(b)
	empty List[UInt32] := []
	ms_cl_brif(b, flag, trap_blk, empty, ok_blk, empty)
	ms_cl_enter(b, trap_blk)

	code := ms_cl_iconst(b, CL_I32, MS_EXIT_ABORT)
	_r := ms_cl_call(b, exit_fn, [code], 0)
	ms_cl_trap(b, 1)
	ms_cl_enter(b, ok_blk)
	return res
}

fn emit_cl_func(
	b UInt64,
	module MirModule,
	f MirFunc,
	fn_ids List[UInt32],
	exit_fn,
	my_id UInt32,
) Void {
	ms_cl_fn_begin(b, my_id)

	entry := ms_cl_entry(b)
	empty List[UInt32] := []

	// Stack slots for every local
	var slots = List[UInt32]()

	for l in 0..f.local_types.length() {
		sz UInt32 := if f.local_types[l] == MIR_TY_BOOL { 1 } else { 8 }
		al UInt8 := if f.local_types[l] == MIR_TY_BOOL { 0 } else { 3 }
		slots.append(ms_cl_stack_slot(b, sz, al))
	}

	for p in 0..f.param_count.to_int() {
		pv := ms_cl_block_param(b, entry, p.to_uint32() or 0)
		addr := ms_cl_stack_addr(b, slots[p], 0)
		ms_cl_store(b, CL_NOTRAP_ALIGNED, pv, addr, 0)
	}

	blks := (0..f.blocks.length()).map(_i => ms_cl_block_new(b))
	ms_cl_jump(b, blks[0], empty)

	// Value table indexed by MIR inst id
	var vals = [0.to_uint32() or 0].repeated(f.ops.length())

	for b_idx in 0..f.blocks.length() {
		ms_cl_enter(b, blks[b_idx])

		blk := f.blocks[b_idx]

		for id in blk.insts {
			i := id.to_int()
			op := f.ops[i]
			a := f.a[i]
			bv := f.b[i]

			if op == MOP_ICONST {
				vals[i] = ms_cl_iconst(b, CL_I64, f.ints[a.to_int()])
			} else if op == MOP_BCONST {
				vals[i] = ms_cl_iconst(b, CL_I8, a.to_int())
			} else if op == MOP_LOCAL_LOAD {
				addr := ms_cl_stack_addr(b, slots[a.to_int()], 0)
				vals[i] = ms_cl_load_mem(
					b,
					cl_ty(f.local_types[a.to_int()]),
					CL_NOTRAP_ALIGNED,
					addr,
					0,
				)
			} else if op == MOP_LOCAL_STORE {
				addr := ms_cl_stack_addr(b, slots[a.to_int()], 0)
				ms_cl_store(b, CL_NOTRAP_ALIGNED, vals[bv.to_int()], addr, 0)
			} else if op == MOP_NEG_CHK {
				zero := ms_cl_iconst(b, CL_I64, 0)
				vals[i] = emit_cl_checked_ovf(
					b,
					exit_fn,
					CL_SSUB_OVF,
					zero,
					vals[a.to_int()],
				)
			} else if op == MOP_NOT {
				one := ms_cl_iconst(b, CL_I8, 1)
				vals[i] = ms_cl_binary(b, CL_BXOR, vals[a.to_int()], one)
			} else if op == MOP_ADD_CHK {
				vals[i] = emit_cl_checked_ovf(
					b,
					exit_fn,
					CL_SADD_OVF,
					vals[a.to_int()],
					vals[bv.to_int()],
				)
			} else if op == MOP_SUB_CHK {
				vals[i] = emit_cl_checked_ovf(
					b,
					exit_fn,
					CL_SSUB_OVF,
					vals[a.to_int()],
					vals[bv.to_int()],
				)
			} else if op == MOP_MUL_CHK {
				vals[i] = emit_cl_checked_ovf(
					b,
					exit_fn,
					CL_SMUL_OVF,
					vals[a.to_int()],
					vals[bv.to_int()],
				)
			} else if op == MOP_DIV_CHK or op == MOP_MOD_CHK {
				zero := ms_cl_iconst(b, CL_I64, 0)
				is_z := ms_cl_icmp(b, CL_EQ, vals[bv.to_int()], zero)
				trap_blk := ms_cl_block_new(b)
				ok_blk := ms_cl_block_new(b)
				ms_cl_brif(b, is_z, trap_blk, empty, ok_blk, empty)
				ms_cl_enter(b, trap_blk)

				code := ms_cl_iconst(b, CL_I32, MS_EXIT_ABORT)
				_r := ms_cl_call(b, exit_fn, [code], 0)
				ms_cl_trap(b, 1)
				ms_cl_enter(b, ok_blk)

				cop := if op == MOP_DIV_CHK { CL_SDIV } else { CL_SREM }
				vals[i] = ms_cl_binary(b, cop, vals[a.to_int()], vals[bv.to_int()])
			} else if op == MOP_AND {
				vals[i] = ms_cl_binary(b, CL_BAND, vals[a.to_int()], vals[bv.to_int()])
			} else if op == MOP_OR {
				vals[i] = ms_cl_binary(b, CL_BOR, vals[a.to_int()], vals[bv.to_int()])
			} else if op == MOP_CALL {
				callee_id := fn_ids[a.to_int()]
				callee_ret := module.funcs[a.to_int()].ret_type
				ex := bv.to_int()
				argc := f.extra[ex].to_int()
				cargs := (0..argc).map(k => vals[f.extra[ex + 1 + k].to_int()])
				nrets UInt32 := if callee_ret == MIR_TY_VOID { 0 } else { 1 }
				rets := ms_cl_call(b, callee_id, cargs, nrets)
				if nrets == 1 { vals[i] = rets[0] }
			} else {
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
				vals[i] = ms_cl_icmp(b, cc, vals[a.to_int()], vals[bv.to_int()])
			}
		}

		t := blk.term.to_int()
		top := f.ops[t]

		if top == MOP_JMP {
			ms_cl_jump(b, blks[f.a[t].to_int()], empty)
		} else if top == MOP_BRIF {
			ex := f.b[t].to_int()
			ms_cl_brif(
				b,
				vals[f.a[t].to_int()],
				blks[f.extra[ex].to_int()],
				empty,
				blks[f.extra[ex + 1].to_int()],
				empty,
			)
		} else if top == MOP_RET {
			if f.a[t] == MIR_NONE or f.ret_type == MIR_TY_VOID {
				ms_cl_ret(b, empty)
			} else {
				ms_cl_ret(b, [vals[f.a[t].to_int()]])
			}
		}
	}

	ms_cl_seal_all(b)

	_e := ms_cl_fn_end(b)
}

export fn emit_cranelift_object(library String, module MirModule) Bytes! {
	if ms_cl_load(library) != 0 {
		return error(Error(f"cranelift load failed: {ms_cl_last_error()}"))
	}

	empty_strs List[String] := []
	c := ms_cl_new("", empty_strs, empty_strs)
	if c == 0 {
		return error(Error(f"cranelift init failed: {ms_cl_error(0)}"))
	}

	// Declare C `exit(i32)`
	exit_sig := ms_cl_sig_new(c)
	ms_cl_sig_param(c, exit_sig, CL_I32, 0)

	exit_fn := ms_cl_declare_func(c, "exit", exit_sig, CL_IMPORT)

	// Declare every Manuscript function
	var fn_ids = List[UInt32]()
	var main_idx = -1

	for i in 0..module.funcs.length() {
		f := module.funcs[i]
		if f.name == "main" { main_idx = i }

		sig := ms_cl_sig_new(c)
		for p in 0..f.param_count.to_int() {
			ms_cl_sig_param(c, sig, cl_ty(f.local_types[p]), 0)
		}
		if f.ret_type != MIR_TY_VOID {
			ms_cl_sig_ret(c, sig, cl_ty(f.ret_type), 0)
		}
		fn_ids.append(ms_cl_declare_func(c, f"ms_fn_{f.name}", sig, CL_LOCAL))
	}

	b := ms_cl_fn_new(c)
	for i in 0..module.funcs.length() {
		emit_cl_func(b, module, module.funcs[i], fn_ids, exit_fn, fn_ids[i])
	}

	// Emit C `main(i32, ptr) -> i32` wrapper
	if main_idx >= 0 {
		msig := ms_cl_sig_new(c)
		ms_cl_sig_param(c, msig, CL_I32, 0)
		ms_cl_sig_param(c, msig, CL_I64, 0)
		ms_cl_sig_ret(c, msig, CL_I32, 0)

		mfn := ms_cl_declare_func(c, "main", msig, CL_EXPORT)
		ms_cl_fn_begin(b, mfn)

		_ent := ms_cl_entry(b)
		empty List[UInt32] := []

		if module.funcs[main_idx].ret_type == MIR_TY_VOID {
			_r := ms_cl_call(b, fn_ids[main_idx], empty, 0)
			z := ms_cl_iconst(b, CL_I32, 0)
			ms_cl_ret(b, [z])
		} else {
			rets := ms_cl_call(b, fn_ids[main_idx], empty, 1)
			code := ms_cl_cast(b, CL_IREDUCE, CL_I32, rets[0])
			ms_cl_ret(b, [code])
		}

		ms_cl_seal_all(b)

		_end := ms_cl_fn_end(b)
	}

	ms_cl_fn_free(b)

	obj := ms_cl_finish(c)

	if obj.is_empty() {
		err := ms_cl_error(c)
		ms_cl_free(c)
		return error(Error(f"cranelift finish failed: {err}"))
	}

	ms_cl_free(c)
	return ok(obj)
}
