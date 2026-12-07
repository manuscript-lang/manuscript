// ms: allow_effect ffi

// Lazy runtime/C function declarations, cold fault/trap blocks, entry wrapper
// (`msrt_start` + `ms_entry_thunk` + `main`), and DWARF srcloc helpers.
import (
	STATIC_STR_TAG, align_shift, result_ok_type, type_layout from "./cl_abi.ms",
	ClDataTable from "./cl_data.ms",
	CL_BAND,
	CL_BOR,
	CL_EXPORT,
	CL_EXT_NONE,
	CL_F32,
	CL_F64,
	CL_FGT,
	CL_FLT,
	CL_FUNO,
	CL_I16,
	CL_I32,
	CL_I64,
	CL_I8,
	CL_IADD,
	CL_IMPORT,
	CL_IREDUCE,
	CL_ISUB,
	CL_LOCAL,
	CL_NE,
	CL_NOTRAP_ALIGNED,
	CL_SGT,
	CL_SLT,
	CL_UEXTEND,
	CL_UGT,
	CL_ULT,
	ms_cl_binary,
	ms_cl_block_new,
	ms_cl_block_param,
	ms_cl_brif,
	ms_cl_call,
	ms_cl_call_indirect,
	ms_cl_cast,
	ms_cl_cold,
	ms_cl_data_addr,
	ms_cl_declare_func,
	ms_cl_enter,
	ms_cl_entry,
	ms_cl_fcmp,
	ms_cl_fn_begin,
	ms_cl_fn_end,
	ms_cl_fn_error,
	ms_cl_func_addr,
	ms_cl_icmp,
	ms_cl_iconst,
	ms_cl_jump,
	ms_cl_load_mem,
	ms_cl_ret,
	ms_cl_seal_all,
	ms_cl_select,
	ms_cl_sig_new,
	ms_cl_sig_param,
	ms_cl_sig_ret,
	ms_cl_srcloc,
	ms_cl_stack_addr,
	ms_cl_stack_slot,
	ms_cl_store,
	ms_cl_trap from "./cl_ffi.ms",
	MS_EXIT_ABORT from "@abi/abi.ms",
	MIR_TY_FLOAT32,
	MIR_TY_FLOAT64,
	MIR_TY_INT16,
	MIR_TY_INT32,
	MIR_TY_INT8,
	MIR_TY_NULLABLE_BASE,
	MIR_TY_RESULT_BASE,
	MIR_TY_UINT16,
	MIR_TY_UINT32,
	MIR_TY_UINT64,
	MIR_TY_UINT8,
	MIR_TY_VOID,
	MirModule from "@mir/mir.ms",
)

export CL_NO_RET UInt32 := 255

export type ClRt {
	c UInt64
	funcs Map[String, UInt32]
	exit_id, cmp_str_id UInt32
	has_cmp_str, runtime Bool
	closure_drop_id, closure_run_id, closure_run_word_id UInt32
	closure_run_pair_id, closure_run_entry_id UInt32 = 0
	scalar_cmps Map[UInt32, UInt32] = Map[UInt32, UInt32]()
	// The compare thunk of each list element type sorted by a closure, by type.
	sort_thunks Map[UInt32, UInt32] = Map[UInt32, UInt32]()
	// The block of the function being emitted that returns an undefined value: a failed
	// check posts its fault and jumps here, and the caller leaves too.
	leave_blk UInt32 = 0
}

export fn rt_declare(var rt ClRt, name String, params List[UInt32], ret UInt32) UInt32 {
	found := rt.funcs.get(name)
	if found != null { return found }

	sig := ms_cl_sig_new(rt.c)
	for p in params {
		ms_cl_sig_param(rt.c, sig, p, CL_EXT_NONE)
	}
	if ret != CL_NO_RET {
		ms_cl_sig_ret(rt.c, sig, ret, CL_EXT_NONE)
	}

	fid := ms_cl_declare_func(rt.c, name, sig, CL_IMPORT)
	rt.funcs[name.clone()] = fid
	return fid
}

// The function the runtime sort calls to compare two elements of type `ty` through a
// compare closure; its body is `emit_sort_thunk_bodies`.
export fn sort_thunk(var rt ClRt, ty UInt32, sym_override String = "") UInt32 {
	found := rt.sort_thunks.get(ty)
	if found != null { return found }

	sig := ms_cl_sig_new(rt.c)
	ms_cl_sig_param(rt.c, sig, CL_I64, CL_EXT_NONE)
	ms_cl_sig_param(rt.c, sig, CL_I64, CL_EXT_NONE)
	ms_cl_sig_param(rt.c, sig, CL_I64, CL_EXT_NONE)
	ms_cl_sig_ret(rt.c, sig, CL_I64, CL_EXT_NONE)

	sym := if sym_override.is_empty() { f".sortcmp.{ty}" } else { sym_override.clone() }
	fid := ms_cl_declare_func(rt.c, sym, sig, CL_LOCAL)
	rt.sort_thunks[ty] = fid
	return fid
}

export fn cl_rt_new(c UInt64, uses_runtime Bool, declare_helpers Bool = true) ClRt {
	var rt = ClRt(
		c: c,
		funcs: Map[String, UInt32](),
		exit_id: 0,
		cmp_str_id: 0,
		closure_drop_id: 0,
		closure_run_id: 0,
		closure_run_word_id: 0,
		has_cmp_str: false,
		runtime: uses_runtime,
	)
	rt.exit_id = rt_declare(rt, "exit", [CL_I32], CL_NO_RET)

	if uses_runtime and declare_helpers {
		sig := ms_cl_sig_new(c)
		ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_ret(c, sig, CL_I64, CL_EXT_NONE)
		rt.cmp_str_id = ms_cl_declare_func(c, ".ms_cmp_str", sig, CL_LOCAL)
		rt.has_cmp_str = true
		rt.scalar_cmps[MIR_TY_INT8] = ms_cl_declare_func(c, ".ms_cmp_i8", sig, CL_LOCAL)
		rt.scalar_cmps[MIR_TY_INT16] = ms_cl_declare_func(
			c,
			".ms_cmp_i16",
			sig,
			CL_LOCAL,
		)
		rt.scalar_cmps[MIR_TY_INT32] = ms_cl_declare_func(
			c,
			".ms_cmp_i32",
			sig,
			CL_LOCAL,
		)
		rt.scalar_cmps[MIR_TY_UINT8] = ms_cl_declare_func(
			c,
			".ms_cmp_u8",
			sig,
			CL_LOCAL,
		)
		rt.scalar_cmps[MIR_TY_UINT16] = ms_cl_declare_func(
			c,
			".ms_cmp_u16",
			sig,
			CL_LOCAL,
		)
		rt.scalar_cmps[MIR_TY_UINT32] = ms_cl_declare_func(
			c,
			".ms_cmp_u32",
			sig,
			CL_LOCAL,
		)
		rt.scalar_cmps[MIR_TY_UINT64] = ms_cl_declare_func(
			c,
			".ms_cmp_u64",
			sig,
			CL_LOCAL,
		)
		rt.scalar_cmps[MIR_TY_FLOAT32] = ms_cl_declare_func(
			c,
			".ms_cmp_f32",
			sig,
			CL_LOCAL,
		)
		rt.scalar_cmps[MIR_TY_FLOAT64] = ms_cl_declare_func(
			c,
			".ms_cmp_f64",
			sig,
			CL_LOCAL,
		)

		// A closure the runtime runs (a promise's work): the code it frees the object
		// with and the code it runs it with.
		drop_sig := ms_cl_sig_new(c)
		ms_cl_sig_param(c, drop_sig, CL_I64, CL_EXT_NONE)
		rt.closure_drop_id = ms_cl_declare_func(
			c,
			".ms_native_closure_drop",
			drop_sig,
			CL_LOCAL,
		)

		run_sig := ms_cl_sig_new(c)
		ms_cl_sig_param(c, run_sig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_param(c, run_sig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_ret(c, run_sig, CL_I64, CL_EXT_NONE)
		rt.closure_run_id = ms_cl_declare_func(
			c,
			".ms_native_closure_run",
			run_sig,
			CL_LOCAL,
		)

		run_word_sig := ms_cl_sig_new(c)
		ms_cl_sig_param(c, run_word_sig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_param(c, run_word_sig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_ret(c, run_word_sig, CL_I64, CL_EXT_NONE)
		rt.closure_run_word_id = ms_cl_declare_func(
			c,
			".ms_native_closure_run_word",
			run_word_sig,
			CL_LOCAL,
		)

		run_pair_sig := ms_cl_sig_new(c)
		ms_cl_sig_param(c, run_pair_sig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_param(c, run_pair_sig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_param(c, run_pair_sig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_param(c, run_pair_sig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_param(c, run_pair_sig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_ret(c, run_pair_sig, CL_I8, CL_EXT_NONE)
		rt.closure_run_pair_id = ms_cl_declare_func(
			c,
			".ms_native_closure_run_pair",
			run_pair_sig,
			CL_LOCAL,
		)

		run_entry_sig := ms_cl_sig_new(c)
		ms_cl_sig_param(c, run_entry_sig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_param(c, run_entry_sig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_param(c, run_entry_sig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_param(c, run_entry_sig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_param(c, run_entry_sig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_param(c, run_entry_sig, CL_I8, CL_EXT_NONE)
		ms_cl_sig_param(c, run_entry_sig, CL_I8, CL_EXT_NONE)
		ms_cl_sig_ret(c, run_entry_sig, CL_I8, CL_EXT_NONE)
		rt.closure_run_entry_id = ms_cl_declare_func(
			c,
			".ms_native_closure_run_entry",
			run_entry_sig,
			CL_LOCAL,
		)
	}

	return rt
}

// Boxed values come from the runtime's allocator (mimalloc) when one is linked.
export fn rt_malloc(var rt ClRt) UInt32 {
	return rt_declare(
		rt,
		if rt.runtime { "msrt_alloc" } else { "malloc" },
		[CL_I64],
		CL_I64,
	)
}

export fn rt_free(var rt ClRt) UInt32 {
	return rt_declare(
		rt,
		if rt.runtime { "msrt_free" } else { "free" },
		[CL_I64],
		CL_NO_RET,
	)
}

export fn rt_fmod(
	var rt ClRt
) UInt32 => rt_declare(rt, "fmod", [CL_F64, CL_F64], CL_F64)

export fn rt_fmodf(
	var rt ClRt
) UInt32 => rt_declare(rt, "fmodf", [CL_F32, CL_F32], CL_F32)

export fn emit_trap_here(b UInt64, rt ClRt) Void {
	code := ms_cl_iconst(b, CL_I32, MS_EXIT_ABORT)
	_r := ms_cl_call(b, rt.exit_id, [code], 0)
	ms_cl_trap(b, 1)
}

export FAULT_OVERFLOW Int := 0
export FAULT_RANGE Int := 1
export FAULT_DIV_ZERO Int := 2
export FAULT_REM_ZERO Int := 3
export FAULT_INDEX Int := 4
export FAULT_DIV_OVERFLOW Int := 5

// The fault of a failed check: with the runtime, it names the failure and ends the
// program as the Release build does; without one, it exits. `x` and `y` are the index
// and length of FAULT_INDEX.
export fn emit_fault_here(b UInt64, var rt ClRt, kind Int, x, y UInt32) Void {
	if not rt.runtime {
		emit_trap_here(b, rt)
		return
	}

	empty List[UInt32] := []

	if kind == FAULT_OVERFLOW or kind == FAULT_RANGE {
		name := if kind == FAULT_OVERFLOW { "msrt_post_int_overflow" } else { "msrt_post_int_range" }
		_r := ms_cl_call(b, rt_declare(rt, name, [], CL_NO_RET), empty, 0)
		ms_cl_jump(b, rt.leave_blk, empty)
		return
	}

	if kind == FAULT_DIV_OVERFLOW {
		_r := ms_cl_call(
			b,
			rt_declare(
				rt,
				"msrt_post_div_overflow",
				[CL_I64, CL_I64],
				CL_NO_RET,
			),
			[x, y],
			0,
		)
	} else if kind == FAULT_INDEX {
		_r := ms_cl_call(
			b,
			rt_declare(rt, "msrt_post_index", [CL_I64, CL_I64], CL_NO_RET),
			[x, y],
			0,
		)
	} else {
		name := if kind == FAULT_DIV_ZERO { "msrt_post_div_zero" } else { "msrt_post_rem_zero" }
		_r := ms_cl_call(b, rt_declare(rt, name, [], CL_NO_RET), empty, 0)
	}

	ms_cl_jump(b, rt.leave_blk, empty)
}

export fn emit_cold_trap_block(b UInt64, rt ClRt) UInt32 {
	trap_blk := ms_cl_block_new(b)
	ms_cl_cold(b, trap_blk)
	ms_cl_enter(b, trap_blk)
	emit_trap_here(b, rt)
	return trap_blk
}

export type LineTable {
	starts List[UInt32]
}

export fn build_line_table(src String) LineTable {
	var starts = List[UInt32]()
	starts.append(0)

	raw := src.view_bytes()
	for i in 0..raw.length() {
		if raw.get(i) == 10 {
			starts.append((i + 1).to_uint32() or 0)
		}
	}
	return LineTable(starts: starts)
}

export fn emit_srcloc_span(
	b UInt64,
	tables List[LineTable],
	file,
	start,
	end UInt32,
	scope UInt32 = 0,
	use_file_map Bool = false,
	file_map Map[Int, Int] = Map[Int, Int](),
) Void {
	if file == 0 and start == 0 and end == 0 {
		ms_cl_srcloc(b, 4294967295, 0, 0)
		return
	}

	fi := file.to_int()

	if fi >= tables.length() or tables[fi].starts.is_empty() {
		ms_cl_srcloc(b, 4294967295, 0, 0)
		return
	}

	var out_file = file

	if use_file_map {
		mapped := file_map.get(fi)

		if mapped == null {
			ms_cl_srcloc(b, 4294967295, 0, 0)
			return
		}

		out_file = mapped.to_uint32() or 0
	}

	starts := tables[fi].starts
	var lo = 0
	var hi = starts.length()

	while lo + 1 < hi {
		mid := lo + (hi - lo) / 2

		if starts[mid] <= start {
			lo = mid
		} else {
			hi = mid
		}
	}

	line := (lo + 1).to_uint32() or 1
	ms_cl_srcloc(b, out_file, line, scope)
}

export fn emit_cmp_str_body(b UInt64, var rt ClRt) String? {
	if not rt.has_cmp_str { return null }

	cmp_fn := rt_declare(rt, "msrt_string_compare", [CL_I64, CL_I64], CL_I64)
	ms_cl_fn_begin(b, rt.cmp_str_id)

	ent := ms_cl_entry(b)
	pa := ms_cl_block_param(b, ent, 1)
	pb := ms_cl_block_param(b, ent, 2)
	rets := ms_cl_call(b, cmp_fn, [pa, pb], 1)
	ms_cl_ret(b, [rets[0]])
	ms_cl_seal_all(b)
	if ms_cl_fn_end(b) != 0 {
		return f"cranelift helper `.ms_cmp_str` failed: {ms_cl_fn_error(b)}"
	}

	e0 := emit_cl_int_cmp(b, rt.scalar_cmps[MIR_TY_INT8], CL_I8, CL_SLT, CL_SGT)
	if e0 != null { return e0 }

	e1 := emit_cl_int_cmp(b, rt.scalar_cmps[MIR_TY_INT16], CL_I16, CL_SLT, CL_SGT)
	if e1 != null { return e1 }

	e2 := emit_cl_int_cmp(b, rt.scalar_cmps[MIR_TY_INT32], CL_I32, CL_SLT, CL_SGT)
	if e2 != null { return e2 }

	e3 := emit_cl_int_cmp(b, rt.scalar_cmps[MIR_TY_UINT8], CL_I8, CL_ULT, CL_UGT)
	if e3 != null { return e3 }

	e4 := emit_cl_int_cmp(b, rt.scalar_cmps[MIR_TY_UINT16], CL_I16, CL_ULT, CL_UGT)
	if e4 != null { return e4 }

	e5 := emit_cl_int_cmp(b, rt.scalar_cmps[MIR_TY_UINT32], CL_I32, CL_ULT, CL_UGT)
	if e5 != null { return e5 }

	e6 := emit_cl_int_cmp(b, rt.scalar_cmps[MIR_TY_UINT64], CL_I64, CL_ULT, CL_UGT)
	if e6 != null { return e6 }

	e7 := emit_cl_float_cmp(b, rt.scalar_cmps[MIR_TY_FLOAT32], CL_F32)
	if e7 != null { return e7 }

	e8 := emit_cl_float_cmp(b, rt.scalar_cmps[MIR_TY_FLOAT64], CL_F64)
	if e8 != null { return e8 }

	return null
}

fn emit_cl_int_cmp(b UInt64, fn_id, cl_ty, lt_cc, gt_cc UInt32) String? {
	ms_cl_fn_begin(b, fn_id)

	ent := ms_cl_entry(b)
	pa := ms_cl_block_param(b, ent, 1)
	pb := ms_cl_block_param(b, ent, 2)
	va := ms_cl_load_mem(b, cl_ty, 0, pa, 0)
	vb := ms_cl_load_mem(b, cl_ty, 0, pb, 0)
	lt := ms_cl_cast(b, CL_UEXTEND, CL_I64, ms_cl_icmp(b, lt_cc, va, vb))
	gt := ms_cl_cast(b, CL_UEXTEND, CL_I64, ms_cl_icmp(b, gt_cc, va, vb))
	ms_cl_ret(b, [ms_cl_binary(b, CL_ISUB, gt, lt)])
	ms_cl_seal_all(b)
	if ms_cl_fn_end(b) != 0 {
		return f"cranelift int comparator failed: {ms_cl_fn_error(b)}"
	}

	return null
}

fn emit_cl_float_cmp(b UInt64, fn_id, cl_ty UInt32) String? {
	ms_cl_fn_begin(b, fn_id)

	ent := ms_cl_entry(b)
	pa := ms_cl_block_param(b, ent, 1)
	pb := ms_cl_block_param(b, ent, 2)
	va := ms_cl_load_mem(b, cl_ty, 0, pa, 0)
	vb := ms_cl_load_mem(b, cl_ty, 0, pb, 0)
	lt := ms_cl_fcmp(b, CL_FLT, va, vb)
	gt := ms_cl_fcmp(b, CL_FGT, va, vb)
	an := ms_cl_fcmp(b, CL_FUNO, va, va)
	bn := ms_cl_fcmp(b, CL_FUNO, vb, vb)
	z8 := ms_cl_iconst(b, CL_I8, 0)
	lb := ms_cl_binary(b, CL_BOR, lt, bn)
	ga := ms_cl_binary(b, CL_BOR, gt, an)
	l := ms_cl_cast(b, CL_UEXTEND, CL_I64, ms_cl_select(b, an, z8, lb))
	g := ms_cl_cast(b, CL_UEXTEND, CL_I64, ms_cl_select(b, bn, z8, ga))
	ms_cl_ret(b, [ms_cl_binary(b, CL_ISUB, g, l)])
	ms_cl_seal_all(b)
	if ms_cl_fn_end(b) != 0 {
		return f"cranelift float comparator failed: {ms_cl_fn_error(b)}"
	}

	return null
}

// The object a closure handed to a native lives in: a 16-byte header (a drop hook and
// the code that runs it), then the closure pair. `drop` frees it; `run` calls the
// closure with the object's environment and the promise id.
export fn emit_native_closure_bodies(b UInt64, var rt ClRt) String? {
	if not rt.runtime { return null }

	free_fn := rt_declare(rt, "msrt_free", [CL_I64], CL_NO_RET)
	obj_drop_fn := rt_declare(rt, "msrt_obj_drop", [CL_I64], CL_NO_RET)
	ms_cl_fn_begin(b, rt.closure_drop_id)

	obj := ms_cl_block_param(b, ms_cl_entry(b), 0)
	empty List[UInt32] := []
	ep := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, obj, 32)
	eb := ms_cl_binary(b, CL_BAND, ep, ms_cl_iconst(b, CL_I64, 1))
	eh := ms_cl_icmp(b, CL_NE, eb, ms_cl_iconst(b, CL_I64, 0))
	drop_blk := ms_cl_block_new(b)
	done_blk := ms_cl_block_new(b)
	ms_cl_brif(b, eh, drop_blk, empty, done_blk, empty)
	ms_cl_enter(b, drop_blk)

	env_obj := ms_cl_binary(b, CL_ISUB, ep, ms_cl_iconst(b, CL_I64, 17))
	_od := ms_cl_call(b, obj_drop_fn, [env_obj], 0)
	ms_cl_jump(b, done_blk, empty)
	ms_cl_enter(b, done_blk)

	_f := ms_cl_call(b, free_fn, [obj], 0)
	ms_cl_ret(b, empty)
	ms_cl_seal_all(b)
	if ms_cl_fn_end(b) != 0 {
		return f"cranelift helper `.ms_native_closure_drop` failed: {ms_cl_fn_error(b)}"
	}

	ms_cl_fn_begin(b, rt.closure_run_id)

	ent := ms_cl_entry(b)
	robj := ms_cl_block_param(b, ent, 0)
	id := ms_cl_block_param(b, ent, 1)
	code := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, robj, 24)
	env_raw := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, robj, 32)
	env := ms_cl_binary(b, CL_BAND, env_raw, ms_cl_iconst(b, CL_I64, -2))
	sig := ms_cl_sig_new(rt.c)
	ms_cl_sig_param(rt.c, sig, CL_I64, CL_EXT_NONE)
	ms_cl_sig_param(rt.c, sig, CL_I64, CL_EXT_NONE)
	ms_cl_sig_ret(rt.c, sig, CL_I64, CL_EXT_NONE)

	rets := ms_cl_call_indirect(b, sig, code, [env, id], 1)
	ms_cl_ret(b, [rets[0]])
	ms_cl_seal_all(b)
	if ms_cl_fn_end(b) != 0 {
		return f"cranelift helper `.ms_native_closure_run` failed: {ms_cl_fn_error(b)}"
	}

	ms_cl_fn_begin(b, rt.closure_run_word_id)

	went := ms_cl_entry(b)
	wobj := ms_cl_block_param(b, went, 0)
	wid := ms_cl_block_param(b, went, 1)
	wcode := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, wobj, 24)
	wenv_raw := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, wobj, 32)
	wenv := ms_cl_binary(b, CL_BAND, wenv_raw, ms_cl_iconst(b, CL_I64, -2))
	wslot := ms_cl_stack_slot(b, 8, 3)
	waddr := ms_cl_stack_addr(b, wslot, 0)
	ms_cl_store(b, CL_NOTRAP_ALIGNED, wid, waddr, 0)

	wsig := ms_cl_sig_new(rt.c)
	ms_cl_sig_param(rt.c, wsig, CL_I64, CL_EXT_NONE)
	ms_cl_sig_param(rt.c, wsig, CL_I64, CL_EXT_NONE)
	ms_cl_sig_ret(rt.c, wsig, CL_I64, CL_EXT_NONE)

	wrets := ms_cl_call_indirect(b, wsig, wcode, [wenv, waddr], 1)
	ms_cl_ret(b, [wrets[0]])
	ms_cl_seal_all(b)
	if ms_cl_fn_end(b) != 0 {
		return f"cranelift helper `.ms_native_closure_run_word` failed: {ms_cl_fn_error(b)}"
	}

	ms_cl_fn_begin(b, rt.closure_run_pair_id)

	pent := ms_cl_entry(b)
	pobj := ms_cl_block_param(b, pent, 0)
	pa0 := ms_cl_block_param(b, pent, 1)
	pa1 := ms_cl_block_param(b, pent, 2)
	pb0 := ms_cl_block_param(b, pent, 3)
	pb1 := ms_cl_block_param(b, pent, 4)
	pcode := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, pobj, 24)
	penv_raw := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, pobj, 32)
	penv := ms_cl_binary(b, CL_BAND, penv_raw, ms_cl_iconst(b, CL_I64, -2))
	paslot := ms_cl_stack_slot(b, 16, 3)
	paaddr := ms_cl_stack_addr(b, paslot, 0)
	ms_cl_store(b, CL_NOTRAP_ALIGNED, pa0, paaddr, 0)
	ms_cl_store(b, CL_NOTRAP_ALIGNED, pa1, paaddr, 8)

	pbslot := ms_cl_stack_slot(b, 16, 3)
	pbaddr := ms_cl_stack_addr(b, pbslot, 0)
	ms_cl_store(b, CL_NOTRAP_ALIGNED, pb0, pbaddr, 0)
	ms_cl_store(b, CL_NOTRAP_ALIGNED, pb1, pbaddr, 8)

	psig := ms_cl_sig_new(rt.c)
	ms_cl_sig_param(rt.c, psig, CL_I64, CL_EXT_NONE)
	ms_cl_sig_param(rt.c, psig, CL_I64, CL_EXT_NONE)
	ms_cl_sig_param(rt.c, psig, CL_I64, CL_EXT_NONE)
	ms_cl_sig_ret(rt.c, psig, CL_I8, CL_EXT_NONE)

	prets := ms_cl_call_indirect(b, psig, pcode, [penv, paaddr, pbaddr], 1)
	ms_cl_ret(b, [prets[0]])
	ms_cl_seal_all(b)
	if ms_cl_fn_end(b) != 0 {
		return f"cranelift helper `.ms_native_closure_run_pair` failed: {ms_cl_fn_error(b)}"
	}

	ms_cl_fn_begin(b, rt.closure_run_entry_id)

	eent := ms_cl_entry(b)
	eobj := ms_cl_block_param(b, eent, 0)
	ea0 := ms_cl_block_param(b, eent, 1)
	ea1 := ms_cl_block_param(b, eent, 2)
	eb0 := ms_cl_block_param(b, eent, 3)
	eb1 := ms_cl_block_param(b, eent, 4)
	edir := ms_cl_block_param(b, eent, 5)
	elink := ms_cl_block_param(b, eent, 6)
	ecode := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, eobj, 24)
	eenv_raw := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, eobj, 32)
	eenv := ms_cl_binary(b, CL_BAND, eenv_raw, ms_cl_iconst(b, CL_I64, -2))
	easlot := ms_cl_stack_slot(b, 16, 3)
	eaaddr := ms_cl_stack_addr(b, easlot, 0)
	ms_cl_store(b, CL_NOTRAP_ALIGNED, ea0, eaaddr, 0)
	ms_cl_store(b, CL_NOTRAP_ALIGNED, ea1, eaaddr, 8)

	ebslot := ms_cl_stack_slot(b, 16, 3)
	ebaddr := ms_cl_stack_addr(b, ebslot, 0)
	ms_cl_store(b, CL_NOTRAP_ALIGNED, eb0, ebaddr, 0)
	ms_cl_store(b, CL_NOTRAP_ALIGNED, eb1, ebaddr, 8)

	esig := ms_cl_sig_new(rt.c)
	ms_cl_sig_param(rt.c, esig, CL_I64, CL_EXT_NONE)
	ms_cl_sig_param(rt.c, esig, CL_I64, CL_EXT_NONE)
	ms_cl_sig_param(rt.c, esig, CL_I64, CL_EXT_NONE)
	ms_cl_sig_param(rt.c, esig, CL_I8, CL_EXT_NONE)
	ms_cl_sig_param(rt.c, esig, CL_I8, CL_EXT_NONE)
	ms_cl_sig_ret(rt.c, esig, CL_I8, CL_EXT_NONE)

	erets := ms_cl_call_indirect(b, esig, ecode, [eenv, eaaddr, ebaddr, edir, elink], 1)
	ms_cl_ret(b, [erets[0]])
	ms_cl_seal_all(b)
	if ms_cl_fn_end(b) != 0 {
		return f"cranelift helper `.ms_native_closure_run_entry` failed: {ms_cl_fn_error(b)}"
	}

	return null
}

fn emit_write_static_stderr(b UInt64, write_fn, data_id UInt32, byte_len Int) Void {
	slot := ms_cl_stack_slot(b, 16, 3)
	addr := ms_cl_stack_addr(b, slot, 0)
	ptr := ms_cl_data_addr(b, data_id)
	tag := ms_cl_iconst(b, CL_I64, STATIC_STR_TAG + byte_len)
	ms_cl_store(b, CL_NOTRAP_ALIGNED, ptr, addr, 0)
	ms_cl_store(b, CL_NOTRAP_ALIGNED, tag, addr, 8)

	_r := ms_cl_call(b, write_fn, [addr], 0)
}

fn rt_ptr_add(b UInt64, ptr, off UInt32) UInt32 {
	if off == 0 { return ptr }
	return ms_cl_binary(b, CL_IADD, ptr, ms_cl_iconst(b, CL_I64, off.to_int()))
}

export fn emit_entry_wrapper(
	c,
	b UInt64,
	module MirModule,
	dt ClDataTable,
	var rt ClRt,
	main_id,
	main_ret,
	tables UInt32,
) String? {
	empty List[UInt32] := []

	if module.uses_runtime {
		tsig := ms_cl_sig_new(c)
		ms_cl_sig_ret(c, tsig, CL_I64, CL_EXT_NONE)

		thunk_id := ms_cl_declare_func(c, "ms_entry_thunk", tsig, CL_LOCAL)
		ms_cl_fn_begin(b, thunk_id)

		_ent := ms_cl_entry(b)

		if main_ret == MIR_TY_VOID {
			_r := ms_cl_call(b, main_id, empty, 0)
			ms_cl_ret(b, [ms_cl_iconst(b, CL_I64, 0)])
		} else if main_ret >= MIR_TY_NULLABLE_BASE {
			lay := type_layout(module, main_ret)
			slot := ms_cl_stack_slot(b, lay.size, align_shift(lay.align))
			sret := ms_cl_stack_addr(b, slot, 0)
			_r := ms_cl_call(b, main_id, [sret], 0)
			has := ms_cl_load_mem(b, CL_I8, CL_NOTRAP_ALIGNED, sret, 0)
			val := ms_cl_load_mem(
				b,
				CL_I64,
				CL_NOTRAP_ALIGNED,
				rt_ptr_add(b, sret, lay.offsets[1]),
				0,
			)
			sel := ms_cl_select(b, has, val, ms_cl_iconst(b, CL_I64, 0))
			ms_cl_ret(b, [sel])
		} else if main_ret >= MIR_TY_RESULT_BASE {
			lay := type_layout(module, main_ret)
			sz UInt32 := if lay.size == 0 { 1 } else { lay.size }
			slot := ms_cl_stack_slot(b, sz, align_shift(lay.align))
			sret := ms_cl_stack_addr(b, slot, 0)
			_r := ms_cl_call(b, main_id, [sret], 0)
			is_ok := ms_cl_load_mem(b, CL_I8, CL_NOTRAP_ALIGNED, sret, 0)
			ok_blk := ms_cl_block_new(b)
			err_blk := ms_cl_block_new(b)
			ms_cl_brif(b, is_ok, ok_blk, empty, err_blk, empty)
			ms_cl_enter(b, ok_blk)

			ok_id := result_ok_type(module, main_ret)

			if ok_id == MIR_TY_VOID {
				ms_cl_ret(b, [ms_cl_iconst(b, CL_I64, 0)])
			} else if ok_id >= MIR_TY_NULLABLE_BASE {
				nl := type_layout(module, ok_id)
				nv_ptr := rt_ptr_add(b, sret, lay.offsets[1])
				has := ms_cl_load_mem(b, CL_I8, CL_NOTRAP_ALIGNED, nv_ptr, 0)
				val := ms_cl_load_mem(
					b,
					CL_I64,
					CL_NOTRAP_ALIGNED,
					rt_ptr_add(b, nv_ptr, nl.offsets[1]),
					0,
				)
				sel := ms_cl_select(b, has, val, ms_cl_iconst(b, CL_I64, 0))
				ms_cl_ret(b, [sel])
			} else {
				val := ms_cl_load_mem(
					b,
					CL_I64,
					CL_NOTRAP_ALIGNED,
					rt_ptr_add(b, sret, lay.offsets[1]),
					0,
				)
				ms_cl_ret(b, [val])
			}

			ms_cl_enter(b, err_blk)

			write_err := rt_declare(rt, "msrt_io_write_stderr", [CL_I64], CL_NO_RET)
			emit_write_static_stderr(b, write_err, dt.err_prefix_id, 7)

			err_ptr := rt_ptr_add(b, sret, lay.offsets[2])
			_e1 := ms_cl_call(b, write_err, [err_ptr], 0)
			emit_write_static_stderr(b, write_err, dt.err_nl_id, 1)
			ms_cl_ret(b, [ms_cl_iconst(b, CL_I64, 1)])
		} else {
			rets := ms_cl_call(b, main_id, empty, 1)
			ms_cl_ret(b, [rets[0]])
		}

		ms_cl_seal_all(b)
		if ms_cl_fn_end(b) != 0 {
			return f"cranelift `ms_entry_thunk` failed: {ms_cl_fn_error(b)}"
		}

		start_fn := rt_declare(
			rt,
			"msrt_start",
			[CL_I64, CL_I64, CL_I32, CL_I64],
			CL_I32,
		)
		msig := ms_cl_sig_new(c)
		ms_cl_sig_param(c, msig, CL_I32, CL_EXT_NONE)
		ms_cl_sig_param(c, msig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_ret(c, msig, CL_I32, CL_EXT_NONE)

		mfn := ms_cl_declare_func(c, "main", msig, CL_EXPORT)
		ms_cl_fn_begin(b, mfn)

		ment := ms_cl_entry(b)
		argc := ms_cl_block_param(b, ment, 0)
		argv := ms_cl_block_param(b, ment, 1)
		taddr := ms_cl_func_addr(b, thunk_id)
		taddr_tables := ms_cl_data_addr(b, tables)
		res := ms_cl_call(b, start_fn, [taddr, taddr_tables, argc, argv], 1)
		ms_cl_ret(b, [res[0]])
		ms_cl_seal_all(b)
		if ms_cl_fn_end(b) != 0 {
			return f"cranelift `main` wrapper failed: {ms_cl_fn_error(b)}"
		}

		return null
	}

	// Non-runtime main wrapper
	msig := ms_cl_sig_new(c)
	ms_cl_sig_param(c, msig, CL_I32, CL_EXT_NONE)
	ms_cl_sig_param(c, msig, CL_I64, CL_EXT_NONE)
	ms_cl_sig_ret(c, msig, CL_I32, CL_EXT_NONE)

	mfn := ms_cl_declare_func(c, "main", msig, CL_EXPORT)
	ms_cl_fn_begin(b, mfn)

	_ment := ms_cl_entry(b)

	if main_ret == MIR_TY_VOID {
		_r := ms_cl_call(b, main_id, empty, 0)
		ms_cl_ret(b, [ms_cl_iconst(b, CL_I32, 0)])
	} else if main_ret >= MIR_TY_NULLABLE_BASE {
		lay := type_layout(module, main_ret)
		slot := ms_cl_stack_slot(b, lay.size, align_shift(lay.align))
		sret := ms_cl_stack_addr(b, slot, 0)
		_r := ms_cl_call(b, main_id, [sret], 0)
		has := ms_cl_load_mem(b, CL_I8, CL_NOTRAP_ALIGNED, sret, 0)
		val := ms_cl_load_mem(
			b,
			CL_I64,
			CL_NOTRAP_ALIGNED,
			rt_ptr_add(b, sret, lay.offsets[1]),
			0,
		)
		sel := ms_cl_select(b, has, val, ms_cl_iconst(b, CL_I64, 0))
		ms_cl_ret(b, [ms_cl_cast(b, CL_IREDUCE, CL_I32, sel)])
	} else {
		rets := ms_cl_call(b, main_id, empty, 1)
		ms_cl_ret(b, [ms_cl_cast(b, CL_IREDUCE, CL_I32, rets[0])])
	}

	ms_cl_seal_all(b)
	if ms_cl_fn_end(b) != 0 {
		return f"cranelift `main` wrapper failed: {ms_cl_fn_error(b)}"
	}

	return null
}
