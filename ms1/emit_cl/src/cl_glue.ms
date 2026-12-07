// ms: allow_effect ffi

// Cranelift drop and copy glue functions for MS_KIND_CUSTOM descriptors
// (structs, enums, boxed enums, nullables, boxed optionals, and results).
import (
	enum_block_layout, is_boxed_enum, type_layout from "./cl_abi.ms",
	ClDataTable, shape_table_data_id, type_desc_data_id from "./cl_data.ms",
	CL_BAND,
	CL_BOR,
	CL_BXOR,
	CL_EQ,
	CL_EXT_NONE,
	CL_I64,
	CL_I8,
	CL_IADD,
	CL_ISUB,
	CL_LOCAL,
	CL_NE,
	CL_NOTRAP_ALIGNED,
	CL_ULT,
	ms_cl_binary,
	ms_cl_block_new,
	ms_cl_block_param,
	ms_cl_brif,
	ms_cl_call,
	ms_cl_call_indirect,
	ms_cl_copy,
	ms_cl_data_addr,
	ms_cl_declare_func,
	ms_cl_enter,
	ms_cl_entry,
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
	ms_cl_sig_new,
	ms_cl_sig_param,
	ms_cl_sig_ret,
	ms_cl_sp,
	ms_cl_stack_addr,
	ms_cl_stack_slot,
	ms_cl_store from "./cl_ffi.ms",
	CL_NO_RET, ClRt, rt_declare, rt_free, rt_malloc from "./cl_rt.ms",
	MS_STACK_CELL_LIMIT, MS_STACK_REGION from "@abi/abi.ms",
	MIR_TY_BOOL,
	MIR_TY_ENUM_BASE,
	MIR_TY_FN_BASE,
	MIR_TY_LIST_BASE,
	MIR_TY_NULLABLE_BASE,
	MIR_TY_RESULT_BASE,
	MIR_TY_STRUCT_BASE,
	MIR_TY_VOID,
	MirModule,
	is_boxed_opt,
	mir_result_err,
	mir_result_ok from "@mir/mir.ms",
	struct_field_unowned, type_is_recursive, type_needs_drop from "@mir/needs_drop.ms",
)

fn ptr_at(b UInt64, base, off UInt32) UInt32 {
	if off == 0 { return base }
	return ms_cl_binary(b, CL_IADD, base, ms_cl_iconst(b, CL_I64, off.to_int()))
}

fn call_slot_drop(b UInt64, dt ClDataTable, var rt ClRt, ty, slot UInt32) Void {
	desc := ms_cl_data_addr(b, type_desc_data_id(dt, ty))
	fn_id := rt_declare(rt, "msrt_slot_drop", [CL_I64, CL_I64], CL_NO_RET)
	_r := ms_cl_call(b, fn_id, [desc, slot], 0)
}

fn call_slot_copy(b UInt64, dt ClDataTable, var rt ClRt, ty, src, dst UInt32) Void {
	desc := ms_cl_data_addr(b, type_desc_data_id(dt, ty))
	fn_id := rt_declare(rt, "msrt_slot_copy", [CL_I64, CL_I64, CL_I64], CL_NO_RET)
	_r := ms_cl_call(b, fn_id, [desc, src, dst], 0)
}

fn emit_drop_body(
	b UInt64,
	module MirModule,
	dt ClDataTable,
	var rt ClRt,
	ty,
	slot UInt32,
) Void {
	empty List[UInt32] := []

	if ty >= MIR_TY_STRUCT_BASE and ty < MIR_TY_ENUM_BASE {
		si := (ty - MIR_TY_STRUCT_BASE).to_int()
		st := module.structs[si]
		lay := type_layout(module, ty)

		for fi in 0..st.field_types.length() {
			if struct_field_unowned(st, fi) { continue }

			ft := st.field_types[fi]
			if not type_needs_drop(module, ft) { continue }

			call_slot_drop(b, dt, rt, ft, ptr_at(b, slot, lay.offsets[fi]))
		}

		return
	}

	if ty >= MIR_TY_ENUM_BASE and ty < MIR_TY_LIST_BASE {
		ei := (ty - MIR_TY_ENUM_BASE).to_int()
		en := module.enums[ei]
		blay := enum_block_layout(module, en)
		boxed := is_boxed_enum(module, ty)
		var base = slot
		var outer_done UInt32 = 0

		if boxed {
			base = ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, slot, 0)

			nn := ms_cl_icmp(b, CL_NE, base, ms_cl_iconst(b, CL_I64, 0))
			run_blk := ms_cl_block_new(b)
			outer_done = ms_cl_block_new(b)
			ms_cl_brif(b, nn, run_blk, empty, outer_done, empty)
			ms_cl_enter(b, run_blk)
		}

		tag := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, base, 0)
		done_blk := ms_cl_block_new(b)

		for ci in 0..en.case_names.length() {
			start := en.case_flat_offsets[ci].to_int()
			stop := if ci + 1 < en.case_flat_offsets.length() {
				en.case_flat_offsets[ci + 1].to_int()
			} else {
				en.flat_field_types.length()
			}
			var any_drop = false

			for fi in start..stop {
				if type_needs_drop(module, en.flat_field_types[fi]) {
					any_drop = true
					break
				}
			}

			if not any_drop { continue }

			eq := ms_cl_icmp(b, CL_EQ, tag, ms_cl_iconst(b, CL_I64, ci))
			hit_blk := ms_cl_block_new(b)
			next_blk := ms_cl_block_new(b)
			ms_cl_brif(b, eq, hit_blk, empty, next_blk, empty)
			ms_cl_enter(b, hit_blk)

			for fi in start..stop {
				ft := en.flat_field_types[fi]
				if not type_needs_drop(module, ft) { continue }

				call_slot_drop(b, dt, rt, ft, ptr_at(b, base, blay.offsets[fi + 1]))
			}

			ms_cl_jump(b, done_blk, empty)
			ms_cl_enter(b, next_blk)
		}

		ms_cl_jump(b, done_blk, empty)
		ms_cl_enter(b, done_blk)

		if boxed {
			_fr := ms_cl_call(b, rt_free(rt), [base], 0)
			ms_cl_jump(b, outer_done, empty)
			ms_cl_enter(b, outer_done)
		}

		return
	}

	if ty >= MIR_TY_NULLABLE_BASE {
		inner := ty - MIR_TY_NULLABLE_BASE

		if is_boxed_opt(module, ty) {
			blk := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, slot, 0)
			nn := ms_cl_icmp(b, CL_NE, blk, ms_cl_iconst(b, CL_I64, 0))
			run_blk := ms_cl_block_new(b)
			done_blk := ms_cl_block_new(b)
			ms_cl_brif(b, nn, run_blk, empty, done_blk, empty)
			ms_cl_enter(b, run_blk)
			if type_needs_drop(module, inner) {
				call_slot_drop(b, dt, rt, inner, blk)
			}

			_fr := ms_cl_call(b, rt_free(rt), [blk], 0)
			ms_cl_jump(b, done_blk, empty)
			ms_cl_enter(b, done_blk)
			return
		}

		if not type_needs_drop(module, inner) { return }

		lay := type_layout(module, ty)
		has := ms_cl_load_mem(b, CL_I8, CL_NOTRAP_ALIGNED, slot, 0)
		nz := ms_cl_icmp(b, CL_NE, has, ms_cl_iconst(b, CL_I8, 0))
		run_blk := ms_cl_block_new(b)
		done_blk := ms_cl_block_new(b)
		ms_cl_brif(b, nz, run_blk, empty, done_blk, empty)
		ms_cl_enter(b, run_blk)
		call_slot_drop(b, dt, rt, inner, ptr_at(b, slot, lay.offsets[1]))
		ms_cl_jump(b, done_blk, empty)
		ms_cl_enter(b, done_blk)
		return
	}

	if ty >= MIR_TY_RESULT_BASE {
		ok_ty := mir_result_ok(module, ty)
		err_ty := mir_result_err(module, ty)
		ok_d := type_needs_drop(module, ok_ty)
		err_d := type_needs_drop(module, err_ty)
		if not ok_d and not err_d { return }

		lay := type_layout(module, ty)
		is_ok := ms_cl_load_mem(b, CL_I8, CL_NOTRAP_ALIGNED, slot, 0)
		nz := ms_cl_icmp(b, CL_NE, is_ok, ms_cl_iconst(b, CL_I8, 0))
		ok_blk := ms_cl_block_new(b)
		err_blk := ms_cl_block_new(b)
		done_blk := ms_cl_block_new(b)
		ms_cl_brif(b, nz, ok_blk, empty, err_blk, empty)
		ms_cl_enter(b, ok_blk)
		if ok_d {
			call_slot_drop(b, dt, rt, ok_ty, ptr_at(b, slot, lay.offsets[1]))
		}
		ms_cl_jump(b, done_blk, empty)
		ms_cl_enter(b, err_blk)
		if err_d {
			call_slot_drop(b, dt, rt, err_ty, ptr_at(b, slot, lay.offsets[2]))
		}
		ms_cl_jump(b, done_blk, empty)
		ms_cl_enter(b, done_blk)
	}
}

fn emit_copy_body(
	b UInt64,
	module MirModule,
	dt ClDataTable,
	var rt ClRt,
	ty,
	src,
	dst UInt32,
) Void {
	empty List[UInt32] := []
	lay := type_layout(module, ty)
	if lay.size > 0 { ms_cl_copy(b, dst, src, lay.size) }

	if ty >= MIR_TY_FN_BASE and ty < MIR_TY_RESULT_BASE {
		ep := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, src, 8)
		eb := ms_cl_binary(b, CL_BAND, ep, ms_cl_iconst(b, CL_I64, 1))
		eh := ms_cl_icmp(b, CL_NE, eb, ms_cl_iconst(b, CL_I64, 0))
		chk_blk := ms_cl_block_new(b)
		clone_blk := ms_cl_block_new(b)
		shallow_blk := ms_cl_block_new(b)
		done_blk := ms_cl_block_new(b)
		ms_cl_brif(b, eh, chk_blk, empty, shallow_blk, empty)
		ms_cl_enter(b, chk_blk)

		obj := ms_cl_binary(b, CL_ISUB, ep, ms_cl_iconst(b, CL_I64, 17))
		cf := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, obj, 0)
		ch := ms_cl_icmp(b, CL_NE, cf, ms_cl_iconst(b, CL_I64, 0))
		ms_cl_brif(b, ch, clone_blk, empty, shallow_blk, empty)
		ms_cl_enter(b, clone_blk)

		sig := ms_cl_sig_new(rt.c)
		ms_cl_sig_param(rt.c, sig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_ret(rt.c, sig, CL_I64, CL_EXT_NONE)

		new_obj := ms_cl_call_indirect(b, sig, cf, [obj], 1)[0]
		new_ep := ms_cl_binary(b, CL_IADD, new_obj, ms_cl_iconst(b, CL_I64, 16))
		tagged := ms_cl_binary(b, CL_BOR, new_ep, ms_cl_iconst(b, CL_I64, 1))
		ms_cl_store(b, CL_NOTRAP_ALIGNED, tagged, dst, 8)
		ms_cl_jump(b, done_blk, empty)
		ms_cl_enter(b, shallow_blk)

		ec := ms_cl_binary(b, CL_BAND, ep, ms_cl_iconst(b, CL_I64, -2))
		ms_cl_store(b, CL_NOTRAP_ALIGNED, ec, dst, 8)
		ms_cl_jump(b, done_blk, empty)
		ms_cl_enter(b, done_blk)
		return
	}

	if ty >= MIR_TY_STRUCT_BASE and ty < MIR_TY_ENUM_BASE {
		si := (ty - MIR_TY_STRUCT_BASE).to_int()
		st := module.structs[si]

		for fi in 0..st.field_types.length() {
			if struct_field_unowned(st, fi) { continue }

			ft := st.field_types[fi]
			if not type_needs_drop(module, ft) { continue }

			off := lay.offsets[fi]
			call_slot_copy(b, dt, rt, ft, ptr_at(b, src, off), ptr_at(b, dst, off))
		}

		return
	}

	if ty >= MIR_TY_ENUM_BASE and ty < MIR_TY_LIST_BASE {
		ei := (ty - MIR_TY_ENUM_BASE).to_int()
		en := module.enums[ei]
		blay := enum_block_layout(module, en)
		boxed := is_boxed_enum(module, ty)
		var sbase = src
		var dbase = dst
		var outer_done UInt32 = 0

		if boxed {
			sbase = ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, src, 0)

			nn := ms_cl_icmp(b, CL_NE, sbase, ms_cl_iconst(b, CL_I64, 0))
			run_blk := ms_cl_block_new(b)
			outer_done = ms_cl_block_new(b)
			ms_cl_brif(b, nn, run_blk, empty, outer_done, empty)
			ms_cl_enter(b, run_blk)

			sz := if blay.size > 0 { blay.size } else { 8 }
			dbase = ms_cl_call(
				b,
				rt_malloc(rt),
				[ms_cl_iconst(b, CL_I64, sz.to_int())],
				1,
			)[0]
			ms_cl_copy(b, dbase, sbase, sz)
			ms_cl_store(b, CL_NOTRAP_ALIGNED, dbase, dst, 0)
		}

		tag := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, sbase, 0)
		done_blk := ms_cl_block_new(b)

		for ci in 0..en.case_names.length() {
			start := en.case_flat_offsets[ci].to_int()
			stop := if ci + 1 < en.case_flat_offsets.length() {
				en.case_flat_offsets[ci + 1].to_int()
			} else {
				en.flat_field_types.length()
			}
			var any_copy = false

			for fi in start..stop {
				if type_needs_drop(module, en.flat_field_types[fi]) {
					any_copy = true
					break
				}
			}

			if not any_copy { continue }

			eq := ms_cl_icmp(b, CL_EQ, tag, ms_cl_iconst(b, CL_I64, ci))
			hit_blk := ms_cl_block_new(b)
			next_blk := ms_cl_block_new(b)
			ms_cl_brif(b, eq, hit_blk, empty, next_blk, empty)
			ms_cl_enter(b, hit_blk)

			for fi in start..stop {
				ft := en.flat_field_types[fi]
				if not type_needs_drop(module, ft) { continue }

				off := blay.offsets[fi + 1]
				call_slot_copy(
					b,
					dt,
					rt,
					ft,
					ptr_at(b, sbase, off),
					ptr_at(b, dbase, off),
				)
			}

			ms_cl_jump(b, done_blk, empty)
			ms_cl_enter(b, next_blk)
		}

		ms_cl_jump(b, done_blk, empty)
		ms_cl_enter(b, done_blk)

		if boxed {
			ms_cl_jump(b, outer_done, empty)
			ms_cl_enter(b, outer_done)
		}

		return
	}

	if ty >= MIR_TY_NULLABLE_BASE {
		inner := ty - MIR_TY_NULLABLE_BASE

		if is_boxed_opt(module, ty) {
			sblk := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, src, 0)
			nn := ms_cl_icmp(b, CL_NE, sblk, ms_cl_iconst(b, CL_I64, 0))
			run_blk := ms_cl_block_new(b)
			done_blk := ms_cl_block_new(b)
			ms_cl_brif(b, nn, run_blk, empty, done_blk, empty)
			ms_cl_enter(b, run_blk)

			ilay := type_layout(module, inner)
			isz := if ilay.size > 0 { ilay.size } else { 8 }
			dblk := ms_cl_call(
				b,
				rt_malloc(rt),
				[ms_cl_iconst(b, CL_I64, isz.to_int())],
				1,
			)[0]

			if type_needs_drop(module, inner) {
				call_slot_copy(b, dt, rt, inner, sblk, dblk)
			} else {
				ms_cl_copy(b, dblk, sblk, isz)
			}

			ms_cl_store(b, CL_NOTRAP_ALIGNED, dblk, dst, 0)
			ms_cl_jump(b, done_blk, empty)
			ms_cl_enter(b, done_blk)
			return
		}

		if not type_needs_drop(module, inner) { return }

		has := ms_cl_load_mem(b, CL_I8, CL_NOTRAP_ALIGNED, src, 0)
		nz := ms_cl_icmp(b, CL_NE, has, ms_cl_iconst(b, CL_I8, 0))
		run_blk := ms_cl_block_new(b)
		done_blk := ms_cl_block_new(b)
		ms_cl_brif(b, nz, run_blk, empty, done_blk, empty)
		ms_cl_enter(b, run_blk)

		off := lay.offsets[1]
		call_slot_copy(b, dt, rt, inner, ptr_at(b, src, off), ptr_at(b, dst, off))
		ms_cl_jump(b, done_blk, empty)
		ms_cl_enter(b, done_blk)
		return
	}

	if ty >= MIR_TY_RESULT_BASE {
		ok_ty := mir_result_ok(module, ty)
		err_ty := mir_result_err(module, ty)
		ok_d := type_needs_drop(module, ok_ty)
		err_d := type_needs_drop(module, err_ty)
		if not ok_d and not err_d { return }

		is_ok := ms_cl_load_mem(b, CL_I8, CL_NOTRAP_ALIGNED, src, 0)
		nz := ms_cl_icmp(b, CL_NE, is_ok, ms_cl_iconst(b, CL_I8, 0))
		ok_blk := ms_cl_block_new(b)
		err_blk := ms_cl_block_new(b)
		done_blk := ms_cl_block_new(b)
		ms_cl_brif(b, nz, ok_blk, empty, err_blk, empty)
		ms_cl_enter(b, ok_blk)

		if ok_d {
			off := lay.offsets[1]
			call_slot_copy(b, dt, rt, ok_ty, ptr_at(b, src, off), ptr_at(b, dst, off))
		}

		ms_cl_jump(b, done_blk, empty)
		ms_cl_enter(b, err_blk)

		if err_d {
			off := lay.offsets[2]
			call_slot_copy(b, dt, rt, err_ty, ptr_at(b, src, off), ptr_at(b, dst, off))
		}

		ms_cl_jump(b, done_blk, empty)
		ms_cl_enter(b, done_blk)
	}
}

fn emit_cl_stack_low(b UInt64) UInt32 {
	sp := ms_cl_sp(b)
	region := ms_cl_binary(b, CL_BAND, sp, ms_cl_iconst(b, CL_I64, -MS_STACK_REGION))
	laddr := ms_cl_binary(
		b,
		CL_IADD,
		region,
		ms_cl_iconst(b, CL_I64, MS_STACK_REGION - MS_STACK_CELL_LIMIT),
	)
	limit := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, laddr, 0)
	near := ms_cl_binary(b, CL_IADD, limit, ms_cl_iconst(b, CL_I64, 4096))
	return ms_cl_icmp(b, CL_ULT, sp, near)
}

export fn emit_cl_glue_funcs(
	b UInt64,
	module MirModule,
	dt ClDataTable,
	var rt ClRt,
) String? {
	empty List[UInt32] := []

	for ty in dt.glue_tys {
		rec := module.uses_runtime and type_is_recursive(module, ty)
		dfid := dt.drop_fns.get(ty)

		if dfid != null {
			ms_cl_fn_begin(b, dfid)

			ent := ms_cl_entry(b)
			slot := ms_cl_block_param(b, ent, 0)

			if rec {
				low := emit_cl_stack_low(b)
				grow_blk := ms_cl_block_new(b)
				body_blk := ms_cl_block_new(b)
				ms_cl_brif(b, low, grow_blk, empty, body_blk, empty)
				ms_cl_enter(b, grow_blk)

				grow_fn := rt_declare(rt, "msrt_task_grow", [CL_I64, CL_I64], CL_NO_RET)
				_g := ms_cl_call(b, grow_fn, [ms_cl_func_addr(b, dfid), slot], 0)
				ms_cl_ret(b, empty)
				ms_cl_enter(b, body_blk)
			}

			emit_drop_body(b, module, dt, rt, ty, slot)
			ms_cl_ret(b, empty)
			ms_cl_seal_all(b)
			if ms_cl_fn_end(b) != 0 {
				return f"cranelift drop glue for ty {ty} failed: {ms_cl_fn_error(b)}"
			}
		}

		cfid := dt.copy_fns.get(ty)

		if cfid != null {
			var shim_fid UInt32 = 0

			if rec {
				gsig := ms_cl_sig_new(rt.c)
				ms_cl_sig_param(rt.c, gsig, CL_I64, CL_EXT_NONE)
				shim_fid = ms_cl_declare_func(
					rt.c,
					f".copy_ty_grow.{ty}",
					gsig,
					CL_LOCAL,
				)
			}

			ms_cl_fn_begin(b, cfid)

			ent := ms_cl_entry(b)
			src := ms_cl_block_param(b, ent, 0)
			dst := ms_cl_block_param(b, ent, 1)

			if rec {
				low := emit_cl_stack_low(b)
				grow_blk := ms_cl_block_new(b)
				body_blk := ms_cl_block_new(b)
				ms_cl_brif(b, low, grow_blk, empty, body_blk, empty)
				ms_cl_enter(b, grow_blk)

				args := ms_cl_stack_addr(b, ms_cl_stack_slot(b, 16, 3), 0)
				ms_cl_store(b, CL_NOTRAP_ALIGNED, src, args, 0)
				ms_cl_store(b, CL_NOTRAP_ALIGNED, dst, args, 8)

				grow_fn := rt_declare(rt, "msrt_task_grow", [CL_I64, CL_I64], CL_NO_RET)
				_g := ms_cl_call(b, grow_fn, [ms_cl_func_addr(b, shim_fid), args], 0)
				ms_cl_ret(b, empty)
				ms_cl_enter(b, body_blk)
			}

			emit_copy_body(b, module, dt, rt, ty, src, dst)
			ms_cl_ret(b, empty)
			ms_cl_seal_all(b)
			if ms_cl_fn_end(b) != 0 {
				return f"cranelift copy glue for ty {ty} failed: {ms_cl_fn_error(b)}"
			}

			if rec {
				ms_cl_fn_begin(b, shim_fid)

				sent := ms_cl_entry(b)
				gargs := ms_cl_block_param(b, sent, 0)
				gsrc := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, gargs, 0)
				gdst := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, gargs, 8)
				_c := ms_cl_call(b, cfid, [gsrc, gdst], 0)
				ms_cl_ret(b, empty)
				ms_cl_seal_all(b)
				if ms_cl_fn_end(b) != 0 {
					return f"cranelift copy grow shim for ty {ty} failed: {ms_cl_fn_error(b)}"
				}
			}
		}
	}

	for ty in dt.tree_ctor_fns.keys() {
		cfid := dt.tree_ctor_fns[ty]
		en := module.enums[(ty - MIR_TY_ENUM_BASE).to_int()]
		lay := type_layout(module, ty)
		ms_cl_fn_begin(b, cfid)

		ent := ms_cl_entry(b)
		kind := ms_cl_block_param(b, ent, 0)
		payload := ms_cl_block_param(b, ent, 1)
		out := ms_cl_block_param(b, ent, 2)

		// Zero-initialize `out` and write the 32-bit enum discriminant.
		z8 := ms_cl_iconst(b, CL_I8, 0)
		var zi UInt32 = 0

		while zi < lay.size {
			ms_cl_store(b, CL_NOTRAP_ALIGNED, z8, ptr_at(b, out, zi), 0)
			zi += 1
		}

		ms_cl_store(b, CL_NOTRAP_ALIGNED, kind, out, 0)

		done_blk := ms_cl_block_new(b)

		for c in 1..6 {
			case_blk := ms_cl_block_new(b)
			next_blk := ms_cl_block_new(b)
			cv := ms_cl_iconst(b, CL_I64, c)
			eq := ms_cl_icmp(b, CL_EQ, kind, cv)
			ms_cl_brif(b, eq, case_blk, empty, next_blk, empty)
			ms_cl_enter(b, case_blk)

			fty := en.flat_field_types[c - 1]
			dst := ptr_at(b, out, lay.offsets[c])

			if fty == MIR_TY_BOOL {
				bv := ms_cl_load_mem(b, CL_I8, CL_NOTRAP_ALIGNED, payload, 0)
				nz := ms_cl_icmp(b, CL_NE, bv, ms_cl_iconst(b, CL_I8, 0))
				ms_cl_store(b, CL_NOTRAP_ALIGNED, nz, dst, 0)
			} else {
				fl := type_layout(module, fty)
				ms_cl_copy(b, dst, payload, fl.size)
			}

			ms_cl_jump(b, done_blk, empty)
			ms_cl_enter(b, next_blk)
		}

		ms_cl_jump(b, done_blk, empty)
		ms_cl_enter(b, done_blk)
		ms_cl_ret(b, [ms_cl_iconst(b, CL_I64, 0)])
		ms_cl_seal_all(b)
		if ms_cl_fn_end(b) != 0 {
			return f"cranelift json_tree_ctor for ty {ty} failed: {ms_cl_fn_error(b)}"
		}
	}

	for ty in dt.opt_eq_hash_tys {
		inner := ty - MIR_TY_NULLABLE_BASE
		boxed := is_boxed_opt(module, ty)
		lay := type_layout(module, ty)
		efid := dt.eq_fns.get(ty) or 0

		if efid != 0 {
			ms_cl_fn_begin(b, efid)

			ent := ms_cl_entry(b)
			pa := ms_cl_block_param(b, ent, 0)
			pb := ms_cl_block_param(b, ent, 1)
			ret_true := ms_cl_block_new(b)
			ret_false := ms_cl_block_new(b)

			if boxed {
				va := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, pa, 0)
				vb := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, pb, 0)
				z64 := ms_cl_iconst(b, CL_I64, 0)
				na := ms_cl_icmp(b, CL_EQ, va, z64)
				nb := ms_cl_icmp(b, CL_EQ, vb, z64)
				both_null := ms_cl_binary(b, CL_BAND, na, nb)
				chk_either := ms_cl_block_new(b)
				ms_cl_brif(b, both_null, ret_true, empty, chk_either, empty)
				ms_cl_enter(b, chk_either)

				either_null := ms_cl_binary(b, CL_BOR, na, nb)
				cmp_inner := ms_cl_block_new(b)
				ms_cl_brif(b, either_null, ret_false, empty, cmp_inner, empty)
				ms_cl_enter(b, cmp_inner)

				desc := ms_cl_data_addr(b, type_desc_data_id(dt, inner))
				fn_eq := rt_declare(
					rt,
					"ms_slot_equal",
					[CL_I64, CL_I64, CL_I64],
					CL_I8,
				)
				eq_res := ms_cl_call(b, fn_eq, [desc, va, vb], 1)
				ms_cl_ret(b, eq_res)
			} else {
				ta := ms_cl_load_mem(b, CL_I8, CL_NOTRAP_ALIGNED, pa, 0)
				tb := ms_cl_load_mem(b, CL_I8, CL_NOTRAP_ALIGNED, pb, 0)
				z8 := ms_cl_iconst(b, CL_I8, 0)
				ba := ms_cl_icmp(b, CL_NE, ta, z8)
				bb := ms_cl_icmp(b, CL_NE, tb, z8)
				same := ms_cl_icmp(b, CL_EQ, ba, bb)
				same_tag := ms_cl_block_new(b)
				ms_cl_brif(b, same, same_tag, empty, ret_false, empty)
				ms_cl_enter(b, same_tag)

				both_some := ms_cl_block_new(b)
				ms_cl_brif(b, ba, both_some, empty, ret_true, empty)
				ms_cl_enter(b, both_some)

				if inner == MIR_TY_VOID {
					ms_cl_ret(b, [ms_cl_iconst(b, CL_I8, 1)])
				} else {
					off := lay.offsets[1]
					ia := ptr_at(b, pa, off)
					ib := ptr_at(b, pb, off)
					desc := ms_cl_data_addr(b, type_desc_data_id(dt, inner))
					fn_eq := rt_declare(
						rt,
						"ms_slot_equal",
						[CL_I64, CL_I64, CL_I64],
						CL_I8,
					)
					eq_res := ms_cl_call(b, fn_eq, [desc, ia, ib], 1)
					ms_cl_ret(b, eq_res)
				}
			}

			ms_cl_enter(b, ret_true)
			ms_cl_ret(b, [ms_cl_iconst(b, CL_I8, 1)])
			ms_cl_enter(b, ret_false)
			ms_cl_ret(b, [ms_cl_iconst(b, CL_I8, 0)])
			ms_cl_seal_all(b)
			if ms_cl_fn_end(b) != 0 {
				return f"cranelift eq glue for ty {ty} failed: {ms_cl_fn_error(b)}"
			}
		}

		hfid := dt.hash_fns.get(ty) or 0

		if hfid != 0 {
			ms_cl_fn_begin(b, hfid)

			ent := ms_cl_entry(b)
			pa := ms_cl_block_param(b, ent, 0)
			ret_null := ms_cl_block_new(b)
			hash_some := ms_cl_block_new(b)

			if boxed {
				va := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, pa, 0)
				is_null := ms_cl_icmp(b, CL_EQ, va, ms_cl_iconst(b, CL_I64, 0))
				ms_cl_brif(b, is_null, ret_null, empty, hash_some, empty)
				ms_cl_enter(b, hash_some)

				desc := ms_cl_data_addr(b, type_desc_data_id(dt, inner))
				fn_hash := rt_declare(rt, "ms_slot_hash", [CL_I64, CL_I64], CL_I64)
				hv := ms_cl_call(b, fn_hash, [desc, va], 1)
				mix := ms_cl_binary(
					b,
					CL_BXOR,
					hv[0],
					ms_cl_iconst(b, CL_I64, -7046029254386353131),
				)
				ms_cl_ret(b, [mix])
			} else {
				ta := ms_cl_load_mem(b, CL_I8, CL_NOTRAP_ALIGNED, pa, 0)
				is_some := ms_cl_icmp(b, CL_NE, ta, ms_cl_iconst(b, CL_I8, 0))
				ms_cl_brif(b, is_some, hash_some, empty, ret_null, empty)
				ms_cl_enter(b, hash_some)

				if inner == MIR_TY_VOID {
					ms_cl_ret(b, [ms_cl_iconst(b, CL_I64, 1)])
				} else {
					off := lay.offsets[1]
					ia := ptr_at(b, pa, off)
					desc := ms_cl_data_addr(b, type_desc_data_id(dt, inner))
					fn_hash := rt_declare(rt, "ms_slot_hash", [CL_I64, CL_I64], CL_I64)
					hv := ms_cl_call(b, fn_hash, [desc, ia], 1)
					mix := ms_cl_binary(
						b,
						CL_BXOR,
						hv[0],
						ms_cl_iconst(
							b,
							CL_I64,
							-7046029254386353131,
						),
					)
					ms_cl_ret(b, [mix])
				}
			}

			ms_cl_enter(b, ret_null)
			ms_cl_ret(b, [ms_cl_iconst(b, CL_I64, 0)])
			ms_cl_seal_all(b)
			if ms_cl_fn_end(b) != 0 {
				return f"cranelift hash glue for ty {ty} failed: {ms_cl_fn_error(b)}"
			}
		}
	}

	for ty in dt.shape_eq_hash_tys {
		tbl_id := shape_table_data_id(dt, ty)
		efid := dt.eq_fns.get(ty)

		if efid != null {
			ms_cl_fn_begin(b, efid)

			ent := ms_cl_entry(b)
			pa := ms_cl_block_param(b, ent, 0)
			pb := ms_cl_block_param(b, ent, 1)
			tbl := ms_cl_data_addr(b, tbl_id)
			fn_eq := rt_declare(
				rt,
				"msstd_value_equals",
				[CL_I64, CL_I64, CL_I64],
				CL_I8,
			)
			res := ms_cl_call(b, fn_eq, [tbl, pa, pb], 1)
			ms_cl_ret(b, res)
			ms_cl_seal_all(b)
			if ms_cl_fn_end(b) != 0 {
				return f"cranelift shape eq glue for ty {ty} failed: {ms_cl_fn_error(b)}"
			}
		}

		hfid := dt.hash_fns.get(ty)

		if hfid != null {
			ms_cl_fn_begin(b, hfid)

			ent := ms_cl_entry(b)
			pa := ms_cl_block_param(b, ent, 0)
			tbl := ms_cl_data_addr(b, tbl_id)
			fn_h := rt_declare(rt, "msstd_value_hash", [CL_I64, CL_I64], CL_I64)
			res := ms_cl_call(b, fn_h, [tbl, pa], 1)
			ms_cl_ret(b, res)
			ms_cl_seal_all(b)
			if ms_cl_fn_end(b) != 0 {
				return f"cranelift shape hash glue for ty {ty} failed: {ms_cl_fn_error(b)}"
			}
		}
	}

	return null
}
