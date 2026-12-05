// ms: allow_effect ffi

// Cranelift drop and copy glue functions for MS_KIND_CUSTOM descriptors
// (structs, enums, boxed enums, nullables, boxed optionals, and results).
import (
	enum_block_layout, is_boxed_enum, type_layout from "./cl_abi.ms",
	ClDataTable, type_desc_data_id from "./cl_data.ms",
	CL_BAND,
	CL_EQ,
	CL_I32,
	CL_I64,
	CL_I8,
	CL_IADD,
	CL_IREDUCE,
	CL_NE,
	CL_NOTRAP_ALIGNED,
	ms_cl_binary,
	ms_cl_block_new,
	ms_cl_block_param,
	ms_cl_brif,
	ms_cl_call,
	ms_cl_cast,
	ms_cl_copy,
	ms_cl_data_addr,
	ms_cl_enter,
	ms_cl_entry,
	ms_cl_fn_begin,
	ms_cl_fn_end,
	ms_cl_fn_error,
	ms_cl_icmp,
	ms_cl_iconst,
	ms_cl_jump,
	ms_cl_load_mem,
	ms_cl_ret,
	ms_cl_seal_all,
	ms_cl_store from "./cl_ffi.ms",
	CL_NO_RET, ClRt, rt_declare, rt_free, rt_malloc from "./cl_rt.ms",
	MIR_TY_BOOL,
	MIR_TY_ENUM_BASE,
	MIR_TY_FN_BASE,
	MIR_TY_LIST_BASE,
	MIR_TY_NULLABLE_BASE,
	MIR_TY_RESULT_BASE,
	MIR_TY_STRUCT_BASE,
	MirModule,
	is_boxed_opt,
	mir_result_err,
	mir_result_ok from "@mir/mir.ms",
	struct_field_unowned, type_needs_drop from "@mir/needs_drop.ms",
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

		tag := ms_cl_load_mem(b, CL_I32, CL_NOTRAP_ALIGNED, base, 0)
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

			eq := ms_cl_icmp(b, CL_EQ, tag, ms_cl_iconst(b, CL_I32, ci))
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

	if ty >= MIR_TY_NULLABLE_BASE and ty < MIR_TY_RESULT_BASE {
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

	if ty >= MIR_TY_FN_BASE and ty < MIR_TY_NULLABLE_BASE {
		ep := ms_cl_load_mem(b, CL_I64, CL_NOTRAP_ALIGNED, src, 8)
		ec := ms_cl_binary(b, CL_BAND, ep, ms_cl_iconst(b, CL_I64, -2))
		ms_cl_store(b, CL_NOTRAP_ALIGNED, ec, dst, 8)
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

		tag := ms_cl_load_mem(b, CL_I32, CL_NOTRAP_ALIGNED, sbase, 0)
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

			eq := ms_cl_icmp(b, CL_EQ, tag, ms_cl_iconst(b, CL_I32, ci))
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

	if ty >= MIR_TY_NULLABLE_BASE and ty < MIR_TY_RESULT_BASE {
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

export fn emit_cl_glue_funcs(
	b UInt64,
	module MirModule,
	dt ClDataTable,
	var rt ClRt,
) String? {
	empty List[UInt32] := []

	for ty in dt.glue_tys {
		dfid := dt.drop_fns.get(ty)

		if dfid != null {
			ms_cl_fn_begin(b, dfid)

			ent := ms_cl_entry(b)
			slot := ms_cl_block_param(b, ent, 0)
			emit_drop_body(b, module, dt, rt, ty, slot)
			ms_cl_ret(b, empty)
			ms_cl_seal_all(b)
			if ms_cl_fn_end(b) != 0 {
				return f"cranelift drop glue for ty {ty} failed: {ms_cl_fn_error(b)}"
			}
		}

		cfid := dt.copy_fns.get(ty)

		if cfid != null {
			ms_cl_fn_begin(b, cfid)

			ent := ms_cl_entry(b)
			src := ms_cl_block_param(b, ent, 0)
			dst := ms_cl_block_param(b, ent, 1)
			emit_copy_body(b, module, dt, rt, ty, src, dst)
			ms_cl_ret(b, empty)
			ms_cl_seal_all(b)
			if ms_cl_fn_end(b) != 0 {
				return f"cranelift copy glue for ty {ty} failed: {ms_cl_fn_error(b)}"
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

		tag32 := ms_cl_cast(b, CL_IREDUCE, CL_I32, kind)
		ms_cl_store(b, CL_NOTRAP_ALIGNED, tag32, out, 0)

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

	return null
}
