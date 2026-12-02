// ms: allow_effect ffi

// Lazy runtime/C function declarations, cold fault/trap blocks, entry wrapper
// (`msrt_start` + `ms_entry_thunk` + `main`), and DWARF srcloc helpers.
import (
	STATIC_STR_TAG, align_shift, result_ok_type, type_layout from "./cl_abi.ms",
	ClDataTable from "./cl_data.ms",
	CL_EXPORT,
	CL_EXT_NONE,
	CL_F32,
	CL_F64,
	CL_I32,
	CL_I64,
	CL_I8,
	CL_IADD,
	CL_IMPORT,
	CL_IREDUCE,
	CL_LOCAL,
	CL_NOTRAP_ALIGNED,
	ms_cl_binary,
	ms_cl_block_new,
	ms_cl_block_param,
	ms_cl_brif,
	ms_cl_call,
	ms_cl_cast,
	ms_cl_cold,
	ms_cl_data_addr,
	ms_cl_declare_func,
	ms_cl_enter,
	ms_cl_entry,
	ms_cl_fn_begin,
	ms_cl_fn_end,
	ms_cl_fn_error,
	ms_cl_func_addr,
	ms_cl_iconst,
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
	MIR_TY_NULLABLE_BASE, MIR_TY_RESULT_BASE, MIR_TY_VOID, MirModule from "@mir/mir.ms",
)

export CL_NO_RET UInt32 := 255

export type ClRt {
	c UInt64
	funcs Map[String, UInt32]
	exit_id, cmp_str_id UInt32
	has_cmp_str Bool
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

export fn cl_rt_new(c UInt64, uses_runtime Bool) ClRt {
	var rt = ClRt(
		c: c,
		funcs: Map[String, UInt32](),
		exit_id: 0,
		cmp_str_id: 0,
		has_cmp_str: false,
	)
	rt.exit_id = rt_declare(rt, "exit", [CL_I32], CL_NO_RET)

	if uses_runtime {
		sig := ms_cl_sig_new(c)
		ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_ret(c, sig, CL_I64, CL_EXT_NONE)
		rt.cmp_str_id = ms_cl_declare_func(c, ".ms_cmp_str", sig, CL_LOCAL)
		rt.has_cmp_str = true
	}

	return rt
}

export fn rt_malloc(var rt ClRt) UInt32 => rt_declare(rt, "malloc", [CL_I64], CL_I64)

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
) Void {
	if file == 0 and start == 0 and end == 0 { return }

	fi := file.to_int()
	if fi >= tables.length() or tables[fi].starts.is_empty() { return }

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
	col := (start - starts[lo]) + 1
	ms_cl_srcloc(b, file, line, col)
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
	main_ret UInt32,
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
			} else if ok_id >= MIR_TY_NULLABLE_BASE and ok_id < MIR_TY_RESULT_BASE {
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
		zero_p := ms_cl_iconst(b, CL_I64, 0)
		res := ms_cl_call(b, start_fn, [taddr, zero_p, argc, argv], 1)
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
	} else if main_ret >= MIR_TY_NULLABLE_BASE and main_ret < MIR_TY_RESULT_BASE {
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
