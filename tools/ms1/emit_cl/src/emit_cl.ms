// ms: allow_effect ffi

// Packed SoA MIR -> Cranelift native object emitter (Debug backend).
import (
	Bytes from "@std/bytes.ms",

	cl_scalar_ty,
	declare_internal_sig,
	has_sret,
	is_scalar_ty,
	same_abi_ty,
	type_layout from "./cl_abi.ms",
	ClDataTable,
	emit_static_data,
	emit_static_data_cgu,
	emit_static_data_common from "./cl_data.ms",
	CL_BAND,
	CL_EQ,
	CL_EXPORT,
	CL_F32,
	CL_F64,
	CL_FGT,
	CL_FLT,
	CL_I16,
	CL_I32,
	CL_I64,
	CL_I8,
	CL_IMPORT,
	CL_LOCAL,
	CL_NOTRAP_ALIGNED,
	CL_SGT,
	CL_SLT,
	CL_UGT,
	CL_ULT,
	ms_cl_binary,
	ms_cl_block_new,
	ms_cl_block_param,
	ms_cl_block_param_add,
	ms_cl_brif,
	ms_cl_call,
	ms_cl_cold,
	ms_cl_copy,
	ms_cl_data_addr,
	ms_cl_declare_data,
	ms_cl_declare_func,
	ms_cl_dwarf_dir,
	ms_cl_dwarf_file,
	ms_cl_enter,
	ms_cl_entry,
	ms_cl_error,
	ms_cl_fcmp,
	ms_cl_fill,
	ms_cl_finish,
	ms_cl_fn_begin,
	ms_cl_fn_end,
	ms_cl_fn_error,
	ms_cl_fn_free,
	ms_cl_fn_new,
	ms_cl_free,
	ms_cl_func_name,
	ms_cl_icmp,
	ms_cl_iconst,
	ms_cl_jump,
	ms_cl_last_error,
	ms_cl_load,
	ms_cl_load_mem,
	ms_cl_new,
	ms_cl_ret,
	ms_cl_seal_all,
	ms_cl_select from "./cl_ffi.ms",
	emit_cl_glue_funcs from "./cl_glue.ms",
	ClFnCx,
	alloc_slot_addr,
	emit_inst,
	emit_sort_thunk_bodies,
	emit_term,
	load_val,
	release_copies,
	store_val,
	unwinding_address,
	zero_val from "./cl_inst.ms",
	CL_NO_RET,
	ClRt,
	LineTable,
	build_line_table,
	cl_rt_new,
	emit_cmp_str_body,
	emit_entry_wrapper,
	emit_native_closure_bodies,
	emit_srcloc_span,
	rt_declare,
	sort_thunk from "./cl_rt.ms",
	define_tables, define_tables_for from "./cl_tables.ms",
	dominance_order from "@mir/cfg.ms",
	MirCguPlan, cgu_sort_cmp_sym from "@mir/cgu.ms",
	display_fn_name from "@mir/display.ms",
	read_ends from "@mir/lifetimes.ms",
	MIR_NONE,
	MIR_TY_BOOL,
	MIR_TY_ENUM_BASE,
	MIR_TY_FLOAT32,
	MIR_TY_FLOAT64,
	MIR_TY_INT,
	MIR_TY_INT16,
	MIR_TY_INT32,
	MIR_TY_INT8,
	MIR_TY_LIST_BASE,
	MIR_TY_STRING,
	MIR_TY_STRUCT_BASE,
	MIR_TY_UINT16,
	MIR_TY_UINT32,
	MIR_TY_UINT64,
	MIR_TY_UINT8,
	MIR_TY_VOID,
	MOP_BCONST,
	MOP_BLOCK_PARAM,
	MOP_BRIF,
	MOP_CALL,
	MOP_DROP,
	MOP_ENUM_FIELD,
	MOP_ENUM_INIT,
	MOP_ENUM_TAG,
	MOP_FCONST,
	MOP_FIELD_GET,
	MOP_FIELD_SET,
	MOP_ICONST,
	MOP_IFACE_CALL,
	MOP_INDIRECT_CALL,
	MOP_JMP,
	MOP_LIST_INSERT,
	MOP_LIST_SET,
	MOP_LIST_SORT_CMP,
	MOP_LIST_SPLICE,
	MOP_LOCAL_ADDR,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MOP_MAP_SET,
	MOP_MAP_UPDATE,
	MOP_NULLABLE_UNWRAP,
	MOP_NULLABLE_WRAP,
	MOP_RES_ERR,
	MOP_RES_IS_OK,
	MOP_RES_OK,
	MOP_RES_UNWRAP_ERR,
	MOP_RES_UNWRAP_OK,
	MOP_RET,
	MOP_SCONST,
	MOP_STRUCT_INIT,
	MOP_STR_JOIN,
	MOP_STR_JOIN_GROW,
	MOP_STR_REPLACE,
	MOP_STR_SCALAR_AT,
	MOP_STR_SLICE,
	MOP_STR_SPLIT_AT,
	MOP_STR_SPLIT_FRAME,
	MOP_UNWINDING,
	MirFunc,
	MirModule,
	mir_is_bytes,
	mir_is_result,
	mir_scope_of from "@mir/mir.ms",
)

fn emit_thunk_return_zero(b UInt64, module &MirModule, ret_type, sret_p UInt32) Void {
	empty List[UInt32] := []

	if ret_type == MIR_TY_VOID {
		ms_cl_ret(b, empty)
		return
	}

	if has_sret(ret_type) {
		lay := type_layout(module, ret_type)
		if lay.size > 0 { ms_cl_fill(b, sret_p, 0, lay.size) }
		ms_cl_ret(b, empty)
		return
	}

	ms_cl_ret(b, [zero_val(b, module, ret_type)])
}

fn emit_iface_thunks(
	b UInt64, module &MirModule, dt &ClDataTable, var rt &ClRt, fn_ids &List[UInt32]
) String? {
	empty List[UInt32] := []

	for vt in dt.vtables {
		iface := module.structs[vt.isid.to_int()]

		for mi in 0..vt.thunk_ids.length().to_int_wrapping() {
			mf := module.funcs[iface.iface_methods[mi].to_int()]
			ms_cl_fn_begin(b, vt.thunk_ids[mi])

			ent := ms_cl_entry(b)
			ret_sret := has_sret(mf.ret_type)
			sret_p UInt32 := if ret_sret { ms_cl_block_param(b, ent, 0) } else { 0 }
			p_off UInt32 := if ret_sret { 1 } else { 0 }
			self_ptr := ms_cl_block_param(b, ent, p_off)
			sep := (mf.name.last_index_of("__") or 18446744073709551615).to_int_wrapping()
			mname := if sep >= 0 {
				mf.name.slice((sep + 2).to_uint64_wrapping(), mf.name.length())
			} else {
				mf.name.clone()
			}

			if mir_is_bytes(vt.cty) and mname == "as_bytes" {
				cfn := rt_declare(rt, "msrt_bytes_copy", [CL_I64, CL_I64], CL_NO_RET)
				void ms_cl_call(b, cfn, [self_ptr, sret_p], 0)
				ms_cl_ret(b, empty)
			} else if vt.cty == MIR_TY_STRING and mname == "as_bytes" {
				vfn := rt_declare(
					rt, "msrt_string_to_bytes", [CL_I64, CL_I64], CL_NO_RET
				)
				void ms_cl_call(b, vfn, [self_ptr, sret_p], 0)
				ms_cl_ret(b, empty)
			} else if (
				mname == "compare"
				and mf.param_count == 2
				and mf.ret_type == MIR_TY_INT
				and mf.local_types[1] == MIR_TY_STRUCT_BASE + vt.isid
				and (
					vt.cty == MIR_TY_INT or vt.cty == MIR_TY_INT8
					or vt.cty == MIR_TY_INT16 or vt.cty == MIR_TY_INT32
					or vt.cty == MIR_TY_UINT8 or vt.cty == MIR_TY_UINT16
					or vt.cty == MIR_TY_UINT32 or vt.cty == MIR_TY_UINT64
					or vt.cty == MIR_TY_BOOL or vt.cty == MIR_TY_FLOAT32
					or vt.cty == MIR_TY_FLOAT64 or vt.cty == MIR_TY_STRING
				)
			) {
				other_iface_p := ms_cl_block_param(b, ent, p_off + 1)
				other_ptr := ms_cl_load_mem(
					b, CL_I64, CL_NOTRAP_ALIGNED, other_iface_p, 0
				)

				if vt.cty == MIR_TY_STRING {
					cfn := rt_declare(
						rt, "msrt_string_compare", [CL_I64, CL_I64], CL_I64
					)
					rets := ms_cl_call(b, cfn, [self_ptr, other_ptr], 1)
					ms_cl_ret(b, rets)
				} else if vt.cty == MIR_TY_FLOAT32 or vt.cty == MIR_TY_FLOAT64 {
					fty := if vt.cty == MIR_TY_FLOAT32 { CL_F32 } else { CL_F64 }
					va := ms_cl_load_mem(b, fty, CL_NOTRAP_ALIGNED, self_ptr, 0)
					vb := ms_cl_load_mem(b, fty, CL_NOTRAP_ALIGNED, other_ptr, 0)
					lt := ms_cl_fcmp(b, CL_FLT, va, vb)
					gt := ms_cl_fcmp(b, CL_FGT, va, vb)
					g1 := ms_cl_select(
						b, gt, ms_cl_iconst(b, CL_I64, 1), ms_cl_iconst(b, CL_I64, 0)
					)
					res := ms_cl_select(b, lt, ms_cl_iconst(b, CL_I64, -1), g1)
					ms_cl_ret(b, [res])
				} else {
					ity := if (
						vt.cty == MIR_TY_INT8 or vt.cty == MIR_TY_UINT8
						or vt.cty == MIR_TY_BOOL
					) {
						CL_I8
					} else if vt.cty == MIR_TY_INT16 or vt.cty == MIR_TY_UINT16 {
						CL_I16
					} else if vt.cty == MIR_TY_INT32 or vt.cty == MIR_TY_UINT32 {
						CL_I32
					} else {
						CL_I64
					}
					is_signed := (
						vt.cty == MIR_TY_INT or vt.cty == MIR_TY_INT8
						or vt.cty == MIR_TY_INT16 or vt.cty == MIR_TY_INT32
					)
					va := ms_cl_load_mem(b, ity, CL_NOTRAP_ALIGNED, self_ptr, 0)
					vb := ms_cl_load_mem(b, ity, CL_NOTRAP_ALIGNED, other_ptr, 0)
					lt := ms_cl_icmp(b, if is_signed { CL_SLT } else { CL_ULT }, va, vb)
					gt := ms_cl_icmp(b, if is_signed { CL_SGT } else { CL_UGT }, va, vb)
					g1 := ms_cl_select(
						b, gt, ms_cl_iconst(b, CL_I64, 1), ms_cl_iconst(b, CL_I64, 0)
					)
					res := ms_cl_select(b, lt, ms_cl_iconst(b, CL_I64, -1), g1)
					ms_cl_ret(b, [res])
				}
			} else {
				var cfi = (
					dt.fn_name_to_idx.get(f"__iface_bi_{vt.cty}_{vt.isid}_{mi}") or -1
				)

				if (
					cfi < 0 and vt.cty >= MIR_TY_STRUCT_BASE
					and vt.cty < MIR_TY_ENUM_BASE
				) {
					cs_name := (
						module
						.structs[
							(
								vt.cty - MIR_TY_STRUCT_BASE
							).to_int()
						]
						.name
					)
					cfi = dt.fn_name_to_idx.get(f"{cs_name}__{mname}") or -1
				}

				if (
					cfi < 0 and vt.cty >= MIR_TY_ENUM_BASE and vt.cty < MIR_TY_LIST_BASE
				) {
					ce_name := module.enums[(vt.cty - MIR_TY_ENUM_BASE).to_int()].name
					cfi = dt.fn_name_to_idx.get(f"{ce_name}__{mname}") or -1
				}

				if cfi >= 0 {
					cf := module.funcs[cfi]
					var cargs = List[UInt32]()
					var c_sret UInt32 = 0

					if has_sret(cf.ret_type) {
						c_sret = alloc_slot_addr(b, module, cf.ret_type)
						cargs.append(c_sret)
					}

					c_is_var := not cf.param_is_var.is_empty() and cf.param_is_var[0]

					if not c_is_var and is_scalar_ty(vt.cty) {
						cargs.append(load_val(b, module, vt.cty, self_ptr, 0))
					} else {
						cargs.append(self_ptr)
					}

					for pi in 1..cf.param_count.to_int() {
						cpty := cf.local_types[pi]

						if (
							pi < mf.param_count.to_int()
							and mf.local_types[pi] == MIR_TY_STRUCT_BASE + vt.isid
							and cpty == vt.cty
						) {
							iface_p := ms_cl_block_param(
								b, ent, p_off + (pi.to_uint32() or 0)
							)

							if mname == "equals" and mf.ret_type == MIR_TY_BOOL {
								other_vt_raw := ms_cl_load_mem(
									b, CL_I64, CL_NOTRAP_ALIGNED, iface_p, 8
								)
								other_vt := ms_cl_binary(
									b, CL_BAND, other_vt_raw,
									ms_cl_iconst(b, CL_I64, -2)
								)
								self_vt := ms_cl_data_addr(b, vt.data_id)
								same_vt := ms_cl_icmp(b, CL_EQ, other_vt, self_vt)
								ok_blk := ms_cl_block_new(b)
								ne_blk := ms_cl_block_new(b)
								ms_cl_brif(b, same_vt, ok_blk, empty, ne_blk, empty)
								ms_cl_enter(b, ne_blk)
								ms_cl_ret(b, [ms_cl_iconst(b, CL_I8, 0)])
								ms_cl_enter(b, ok_blk)
							}

							other_ptr := ms_cl_load_mem(
								b, CL_I64, CL_NOTRAP_ALIGNED, iface_p, 0
							)
							p_is_var := (
								pi < cf.param_is_var.length().to_int_wrapping()
								and cf.param_is_var[pi]
							)

							if not p_is_var and is_scalar_ty(cpty) {
								cargs.append(load_val(b, module, cpty, other_ptr, 0))
							} else {
								cargs.append(other_ptr)
							}
						} else if (
							pi < mf.param_count.to_int()
							and same_abi_ty(module, mf.local_types[pi], cpty)
						) {
							cargs.append(
								ms_cl_block_param(
									b, ent, p_off + (pi.to_uint32() or 0)
								)
							)
						} else {
							cargs.append(zero_val(b, module, cpty))
						}
					}

					frees_box := not c_is_var and cf.recv_move

					if has_sret(cf.ret_type) {
						void ms_cl_call(b, fn_ids[cfi], cargs, 0)

						if frees_box {
							free_fn := rt_declare(
								rt, if rt.runtime { "msrt_free" } else { "free" },
								[CL_I64], CL_NO_RET
							)
							void ms_cl_call(b, free_fn, [self_ptr], 0)
						}

						if ret_sret and same_abi_ty(module, cf.ret_type, mf.ret_type) {
							lay := type_layout(module, mf.ret_type)
							if lay.size > 0 { ms_cl_copy(b, sret_p, c_sret, lay.size) }
							ms_cl_ret(b, empty)
						} else {
							emit_thunk_return_zero(b, module, mf.ret_type, sret_p)
						}
					} else if cf.ret_type == MIR_TY_VOID {
						void ms_cl_call(b, fn_ids[cfi], cargs, 0)

						if frees_box {
							free_fn := rt_declare(
								rt, if rt.runtime { "msrt_free" } else { "free" },
								[CL_I64], CL_NO_RET
							)
							void ms_cl_call(b, free_fn, [self_ptr], 0)
						}

						emit_thunk_return_zero(b, module, mf.ret_type, sret_p)
					} else {
						rets := ms_cl_call(b, fn_ids[cfi], cargs, 1)

						if frees_box {
							free_fn := rt_declare(
								rt, if rt.runtime { "msrt_free" } else { "free" },
								[CL_I64], CL_NO_RET
							)
							void ms_cl_call(b, free_fn, [self_ptr], 0)
						}

						if (
							mf.ret_type != MIR_TY_VOID and not ret_sret
							and same_abi_ty(module, cf.ret_type, mf.ret_type)
						) {
							ms_cl_ret(b, [rets[0]])
						} else {
							emit_thunk_return_zero(b, module, mf.ret_type, sret_p)
						}
					}
				} else {
					emit_thunk_return_zero(b, module, mf.ret_type, sret_p)
				}
			}

			ms_cl_seal_all(b)
			if ms_cl_fn_end(b) != 0 {
				return f"cranelift thunk `{mf.name}` failed: {ms_cl_fn_error(b)}"
			}
		}
	}

	return null
}

fn compute_borrow_loads(f &MirFunc) List[Bool] {
	n := f.ops.length()
	var out = [false].repeated(n)
	if n == 0 { return out }

	var uses = [0].repeated(n)

	for j in 0..n {
		op := f.ops[j]

		if (
			op != MOP_LOCAL_LOAD and op != MOP_LOCAL_ADDR and op != MOP_LOCAL_STORE
			and op != MOP_FIELD_SET and op != MOP_DROP and op != MOP_ICONST
			and op != MOP_FCONST and op != MOP_SCONST and op != MOP_BCONST
		) {
			av := f.a[j].to_int()

			if av < n.to_int_wrapping() {
				av_at := av.to_uint64_wrapping()
				uses[av_at] += 1
			}
		}

		if op != MOP_FIELD_GET {
			bv := f.b[j].to_int()

			if bv < n.to_int_wrapping() {
				bv_at := bv.to_uint64_wrapping()
				uses[bv_at] += 1
			}
		}
	}

	for ev in f.extra {
		ei := ev.to_int()

		if ei < n.to_int_wrapping() {
			ei_at := ei.to_uint64_wrapping()
			uses[ei_at] += 1
		}
	}

	for blk in f.blocks {
		if blk.insts.length() >= 2 {
			for k in 0..(blk.insts.length() - 1) {
				i := blk.insts[k].to_int()
				next_i := blk.insts[k + 1].to_int()
				if f.ops[i] != MOP_LOCAL_LOAD or uses[i] != 1 { continue }

				nop := f.ops[next_i]
				consumes_a := (
					(
						nop == MOP_FIELD_GET or nop == MOP_RES_IS_OK
						or nop == MOP_RES_UNWRAP_OK or nop == MOP_RES_UNWRAP_ERR
						or nop == MOP_NULLABLE_UNWRAP or nop == MOP_ENUM_TAG
						or nop == MOP_ENUM_FIELD or nop == MOP_RES_OK
						or nop == MOP_RES_ERR or nop == MOP_NULLABLE_WRAP
					)
					and f.a[next_i].to_int() == i
				)
				consumes_store := (
					nop == MOP_LOCAL_STORE and f.b[next_i].to_int() == i
					and f.a[next_i] != f.a[i]
				)

				if consumes_a or consumes_store {
					lid := f.a[i].to_int()
					if (
						lid < f.local_types.length().to_int_wrapping()
						and f.local_types[lid] != MIR_TY_VOID
						and not is_scalar_ty(f.local_types[lid])
					) {
						out[i.to_uint64_wrapping()] = true
					}
				}
			}
		}

		if (
			not blk.insts.is_empty() and blk.term.to_int() < n.to_int_wrapping()
			and f.ops[blk.term.to_int()] == MOP_RET
		) {
			last_i := blk.insts[blk.insts.length() - 1].to_int()

			if (
				f.ops[last_i] == MOP_LOCAL_LOAD and uses[last_i] == 1
				and f.a[blk.term.to_int()].to_int() == last_i
			) {
				lid := f.a[last_i].to_int()
				if (
					lid < f.local_types.length().to_int_wrapping()
					and f.local_types[lid] != MIR_TY_VOID
					and not is_scalar_ty(f.local_types[lid])
				) {
					out[last_i.to_uint64_wrapping()] = true
				}
			}
		}
	}

	return out
}

fn compute_sret_elision(
	module &MirModule, f &MirFunc, readonly_params &List[Bool],
	var sret_dst &Map[Int, Int], var skip_store &Set[Int]
) Void {
	n := f.ops.length()
	if n == 0 { return }

	var uses = [0].repeated(n)

	for j in 0..n {
		op := f.ops[j]

		if (
			op != MOP_LOCAL_LOAD and op != MOP_LOCAL_ADDR and op != MOP_LOCAL_STORE
			and op != MOP_FIELD_SET and op != MOP_DROP and op != MOP_ICONST
			and op != MOP_FCONST and op != MOP_SCONST and op != MOP_BCONST
		) {
			av := f.a[j].to_int()

			if av < n.to_int_wrapping() {
				av_at := av.to_uint64_wrapping()
				uses[av_at] += 1
			}
		}

		if op != MOP_FIELD_GET {
			bv := f.b[j].to_int()

			if bv < n.to_int_wrapping() {
				bv_at := bv.to_uint64_wrapping()
				uses[bv_at] += 1
			}
		}
	}

	for ev in f.extra {
		ei := ev.to_int()

		if ei < n.to_int_wrapping() {
			ei_at := ei.to_uint64_wrapping()
			uses[ei_at] += 1
		}
	}

	for blk in f.blocks {
		if blk.insts.length() >= 2 {
			for k in 0..(blk.insts.length() - 1) {
				i := blk.insts[k].to_int()
				next_i := blk.insts[k + 1].to_int()
				if uses[i] != 1 { continue }
				if f.ops[next_i] != MOP_LOCAL_STORE or f.b[next_i].to_int() != i {
					continue
				}

				op := f.ops[i]
				dst_lid := f.a[next_i].to_int()
				if dst_lid >= f.local_types.length().to_int_wrapping() { continue }
				if (
					dst_lid < f.local_is_ptr.length().to_int_wrapping()
					and f.local_is_ptr[dst_lid]
				) {
					continue
				}
				if (
					dst_lid < f.param_is_var.length().to_int_wrapping()
					and f.param_is_var[dst_lid]
				) {
					continue
				}
				if (
					dst_lid < readonly_params.length().to_int_wrapping()
					and readonly_params[dst_lid]
				) {
					continue
				}

				if op == MOP_CALL {
					callee_i := f.a[i].to_int()
					if callee_i >= module.funcs.length().to_int_wrapping() { continue }
					if module.funcs[callee_i].is_extern { continue }
					if not has_sret(module.funcs[callee_i].ret_type) { continue }
					if not same_abi_ty(
						module, module.funcs[callee_i].ret_type, f.local_types[dst_lid]
					) {
						continue
					}

					ex := f.b[i].to_int()
					argc := f.extra[ex].to_int()
					var aliases_dst = false

					for ai in 0..argc {
						arg_id := f.extra[ex + 1 + ai].to_int()

						if (
							arg_id < n.to_int_wrapping()
							and (
								f.ops[arg_id] == MOP_LOCAL_ADDR
								or f.ops[arg_id] == MOP_LOCAL_LOAD
							)
							and f.a[
								arg_id
							].to_int() == dst_lid
						) {
							aliases_dst = true
							break
						}
					}

					if not aliases_dst {
						sret_dst[i] = dst_lid
						skip_store.add(next_i)
					}
				} else if (
					op == MOP_STRUCT_INIT or op == MOP_NULLABLE_WRAP
					or op == MOP_ENUM_INIT or op == MOP_RES_OK
					or (op == MOP_RES_ERR and mir_is_result(f.tys[i]))
				) {
					if not has_sret(f.tys[i]) { continue }
					if not same_abi_ty(module, f.tys[i], f.local_types[dst_lid]) {
						continue
					}

					var dst_used_in_blk = false

					for p in 0..k {
						pi := blk.insts[p].to_int()
						pop := f.ops[pi]

						if (
							(
								pop == MOP_LOCAL_LOAD or pop == MOP_LOCAL_ADDR
								or pop == MOP_LOCAL_STORE or pop == MOP_FIELD_SET
								or pop == MOP_DROP
							)
							and f.a[pi].to_int() == dst_lid
						) {
							dst_used_in_blk = true
							break
						}
					}

					if not dst_used_in_blk {
						sret_dst[i] = dst_lid
						skip_store.add(next_i)
					}
				}
			}
		}

		if (
			has_sret(f.ret_type) and not blk.insts.is_empty()
			and blk.term.to_int() < n.to_int_wrapping()
			and f.ops[blk.term.to_int()] == MOP_RET
		) {
			last_i := blk.insts[blk.insts.length() - 1].to_int()

			if uses[last_i] == 1 and f.a[blk.term.to_int()].to_int() == last_i {
				lop := f.ops[last_i]

				if (
					lop == MOP_CALL
					and f.a[
						last_i
					].to_int() < module.funcs.length().to_int_wrapping()
					and not module.funcs[
						f.a[last_i].to_int()
					].is_extern
					and has_sret(
						module.funcs[
							f.a[last_i].to_int()
						].ret_type
					)
					and same_abi_ty(
						module, module.funcs[f.a[last_i].to_int()].ret_type, f.ret_type
					)
				) {
					sret_dst[last_i] = -1
				} else if (
					(
						lop == MOP_STRUCT_INIT or lop == MOP_NULLABLE_WRAP
						or lop == MOP_ENUM_INIT or lop == MOP_RES_OK
						or (lop == MOP_RES_ERR and mir_is_result(f.tys[last_i]))
					)
					and same_abi_ty(
						module, f.tys[last_i], f.ret_type
					)
				) {
					sret_dst[last_i] = -1
				}
			}
		}
	}
}

fn mark_ssa_use(
	v, bi, pos, nb Int, cand_idx, cand_blk, cand_pos &List[Int],
	var use_blks &List[List[Int]], var use_max &Map[Int, Int],
	var cross_block &List[Bool]
) Void {
	if v < 0 or v >= cand_idx.length().to_int_wrapping() { return }

	ci := cand_idx[v]
	if ci < 0 { return }

	key := ci * nb + bi
	prev := use_max.get(key) or -1
	if prev == -1 {
		use_blks[ci].append(bi)
	}
	if pos > prev {
		use_max[key] = pos
	}
	if bi != cand_blk[ci] or pos < cand_pos[ci] {
		cross_block[ci.to_uint64_wrapping()] = true
	}
}

fn compute_ssa_slots(
	b UInt64, module &MirModule, f &MirFunc, sret_dst &Map[Int, Int]
) Map[Int, UInt32] {
	var out = Map[Int, UInt32]()
	n := f.ops.length()
	nb := f.blocks.length()
	if n == 0 or nb == 0 { return out }

	var cand_idx = [-1].repeated(n)
	var cand_inst = List[Int]()
	var cand_blk = List[Int]()
	var cand_pos = List[Int]()
	var cand_ty = List[UInt32]()
	var by_ty = Map[UInt32, List[Int]]()

	for bi in 0..nb {
		blk := f.blocks[bi]

		for k in 0..blk.insts.length().to_int_wrapping() {
			i := blk.insts[k].to_int()
			if sret_dst.contains(i) { continue }

			op := f.ops[i]
			var ty UInt32 = MIR_TY_VOID

			if op == MOP_CALL {
				callee_i := f.a[i].to_int()

				if callee_i < module.funcs.length().to_int_wrapping() {
					rt := module.funcs[callee_i].ret_type
					if has_sret(rt) { ty = rt }
				}
			} else if (
				op == MOP_STRUCT_INIT or op == MOP_NULLABLE_WRAP or op == MOP_ENUM_INIT
				or op == MOP_RES_OK or (op == MOP_RES_ERR and mir_is_result(f.tys[i]))
			) {
				if has_sret(f.tys[i]) { ty = f.tys[i] }
			}

			if ty == MIR_TY_VOID { continue }
			if type_layout(module, ty).size < 24 { continue }

			ci := cand_inst.length()
			cand_idx[i.to_uint64_wrapping()] = ci.to_int_wrapping()
			cand_inst.append(i)
			cand_blk.append(bi.to_int_wrapping())
			cand_pos.append(k)
			cand_ty.append(ty)

			if by_ty.contains(ty) {
				by_ty[ty].append(ci.to_int_wrapping())
			} else {
				by_ty[ty] = [ci.to_int_wrapping()]
			}
		}
	}

	nc := cand_inst.length()
	if nc < 2 { return out }

	var preds = (0..nb).map(_i => List[Int]())

	for bi in 0..nb {
		t := f.blocks[bi].term.to_int()
		if t >= n.to_int_wrapping() { continue }

		top := f.ops[t]

		if top == MOP_JMP {
			dst := f.a[t].to_int()
			if dst < nb.to_int_wrapping() { preds[dst].append(bi.to_int_wrapping()) }
		} else if top == MOP_BRIF {
			ex := f.b[t].to_int()
			t1 := f.extra[ex].to_int()
			t2 := f.extra[ex + 1].to_int()
			if t1 < nb.to_int_wrapping() {
				preds[t1].append(bi.to_int_wrapping())
			}
			if t2 < nb.to_int_wrapping() { preds[t2].append(bi.to_int_wrapping()) }
		}
	}

	var use_blks = (0..nc).map(_i => List[Int]())
	var use_max = Map[Int, Int]()
	var cross_block = [false].repeated(nc)

	for bi in 0..nb {
		blk := f.blocks[bi]

		for k in 0..blk.insts.length().to_int_wrapping() {
			j := blk.insts[k].to_int()
			op := f.ops[j]
			if (
				op != MOP_LOCAL_LOAD and op != MOP_LOCAL_ADDR and op != MOP_LOCAL_STORE
				and op != MOP_FIELD_SET and op != MOP_DROP and op != MOP_ICONST
				and op != MOP_FCONST and op != MOP_SCONST and op != MOP_BCONST
				and op != MOP_CALL and op != MOP_STRUCT_INIT and op != MOP_ENUM_INIT
			) {
				mark_ssa_use(
					f.a[j].to_int(), bi.to_int_wrapping(), k, nb.to_int_wrapping(),
					cand_idx, cand_blk, cand_pos, use_blks, use_max, cross_block
				)
			}

			if (
				op == MOP_CALL or op == MOP_INDIRECT_CALL or op == MOP_STRUCT_INIT
				or op == MOP_STR_JOIN or op == MOP_STR_JOIN_GROW
			) {
				ex := f.b[j].to_int()
				cnt := f.extra[ex].to_int()
				for ai in 0..cnt {
					mark_ssa_use(
						f.extra[ex + 1 + ai].to_int(), bi.to_int_wrapping(), k,
						nb.to_int_wrapping(), cand_idx, cand_blk, cand_pos, use_blks,
						use_max, cross_block
					)
				}
			} else if op == MOP_ENUM_INIT {
				ex := f.b[j].to_int()
				cnt := f.extra[ex + 1].to_int()
				for ai in 0..cnt {
					mark_ssa_use(
						f.extra[ex + 2 + ai].to_int(), bi.to_int_wrapping(), k,
						nb.to_int_wrapping(), cand_idx, cand_blk, cand_pos, use_blks,
						use_max, cross_block
					)
				}
			} else if op == MOP_IFACE_CALL {
				ex := f.b[j].to_int()
				cnt := f.extra[ex + 2].to_int()
				for ai in 0..cnt {
					mark_ssa_use(
						f.extra[ex + 3 + ai].to_int(), bi.to_int_wrapping(), k,
						nb.to_int_wrapping(), cand_idx, cand_blk, cand_pos, use_blks,
						use_max, cross_block
					)
				}
			} else if op == MOP_FIELD_SET {
				ex := f.b[j].to_int()
				mark_ssa_use(
					f.extra[ex + 1].to_int(), bi.to_int_wrapping(), k,
					nb.to_int_wrapping(), cand_idx, cand_blk, cand_pos, use_blks,
					use_max, cross_block
				)
			} else if (
				op == MOP_MAP_SET or op == MOP_LIST_SET or op == MOP_LIST_INSERT
				or op == MOP_STR_SLICE or op == MOP_STR_REPLACE
				or op == MOP_STR_SPLIT_AT or op == MOP_STR_SPLIT_FRAME
			) {
				ex := f.b[j].to_int()
				mark_ssa_use(
					f.extra[ex].to_int(), bi.to_int_wrapping(), k, nb.to_int_wrapping(),
					cand_idx, cand_blk, cand_pos, use_blks, use_max, cross_block
				)
				mark_ssa_use(
					f.extra[ex + 1].to_int(), bi.to_int_wrapping(), k,
					nb.to_int_wrapping(), cand_idx, cand_blk, cand_pos, use_blks,
					use_max, cross_block
				)
			} else if op == MOP_MAP_UPDATE or op == MOP_LIST_SPLICE {
				ex := f.b[j].to_int()
				mark_ssa_use(
					f.extra[ex].to_int(), bi.to_int_wrapping(), k, nb.to_int_wrapping(),
					cand_idx, cand_blk, cand_pos, use_blks, use_max, cross_block
				)
				mark_ssa_use(
					f.extra[ex + 1].to_int(), bi.to_int_wrapping(), k,
					nb.to_int_wrapping(), cand_idx, cand_blk, cand_pos, use_blks,
					use_max, cross_block
				)
				mark_ssa_use(
					f.extra[ex + 2].to_int(), bi.to_int_wrapping(), k,
					nb.to_int_wrapping(), cand_idx, cand_blk, cand_pos, use_blks,
					use_max, cross_block
				)
			} else if (
				op != MOP_FIELD_GET and op != MOP_ENUM_FIELD and op != MOP_ICONST
				and op != MOP_FCONST and op != MOP_SCONST and op != MOP_BCONST
			) {
				mark_ssa_use(
					f.b[j].to_int(), bi.to_int_wrapping(), k, nb.to_int_wrapping(),
					cand_idx, cand_blk, cand_pos, use_blks, use_max, cross_block
				)
			}
		}

		t := blk.term.to_int()
		if t < n.to_int_wrapping() and (f.ops[t] == MOP_RET or f.ops[t] == MOP_BRIF) {
			if f.a[t] != MIR_NONE {
				mark_ssa_use(
					f.a[t].to_int(), bi.to_int_wrapping(),
					blk.insts.length().to_int_wrapping(), nb.to_int_wrapping(),
					cand_idx, cand_blk, cand_pos, use_blks, use_max, cross_block
				)
			}
		}
	}

	for ty in by_ty.keys() {
		grp := by_ty[ty]
		m := grp.length()
		if m < 2 { continue }

		var cross_grp = List[Int]()
		var local_grp = List[Int]()

		for ci in grp {
			if cross_block[ci] {
				cross_grp.append(ci)
			} else {
				local_grp.append(ci)
			}
		}

		var slot_addrs = List[UInt32]()
		var blocked_in_blk = Map[Int, Set[Int]]()
		mc := cross_grp.length()

		if mc > 0 and mc <= 256 and mc * nb <= 250000 {
			var live_in = (0..mc).map(_i => [false].repeated(nb))
			var live_out = (0..mc).map(_i => [false].repeated(nb))

			for gi in 0..mc {
				ci := cross_grp[gi]
				db := cand_blk[ci]
				var work = List[Int]()

				for ub in use_blks[ci] {
					if ub != db and not live_in[gi][ub] {
						live_in[gi][ub.to_uint64_wrapping()] = true
						work.append(ub)
					}
				}

				var wi = 0

				while wi < work.length().to_int_wrapping() {
					cur := work[wi]
					wi += 1

					for p in preds[cur] {
						if not live_out[gi][p] {
							live_out[gi][p.to_uint64_wrapping()] = true

							if p != db and not live_in[gi][p] {
								live_in[gi][p.to_uint64_wrapping()] = true
								work.append(p)
							}
						}
					}
				}
			}

			var colors = [-1].repeated(mc)

			for gi in 0..mc {
				ci := cross_grp[gi]
				db_i := cand_blk[ci]
				dp_i := cand_pos[ci]
				var used_colors = Set[Int]()

				for gj in 0..gi {
					cj := cross_grp[gj]
					db_j := cand_blk[cj]
					dp_j := cand_pos[cj]
					um_j_at_i := use_max.get(cj * nb.to_int_wrapping() + db_i) or -1
					j_live_at_i := (
						live_out[gj][db_i]
						or (
							live_in[gj][db_i] and um_j_at_i >= dp_i
						)
						or (
							db_j == db_i and dp_j <= dp_i
							and (live_out[gj][db_i] or um_j_at_i >= dp_i)
						)
					)
					um_i_at_j := use_max.get(ci * nb.to_int_wrapping() + db_j) or -1
					i_live_at_j := (
						live_out[gi][db_j]
						or (
							live_in[gi][db_j] and um_i_at_j >= dp_j
						)
						or (
							db_i == db_j and dp_i <= dp_j
							and (live_out[gi][db_j] or um_i_at_j >= dp_j)
						)
					)
					if j_live_at_i or i_live_at_j {
						used_colors.add(colors[gj])
					}
				}

				var col = 0
				while used_colors.contains(col) { col += 1 }
				colors[gi] = col
				if col >= slot_addrs.length().to_int_wrapping() {
					slot_addrs.append(alloc_slot_addr(b, module, ty))
				}
				out[cand_inst[ci]] = slot_addrs[col]

				for bi in 0..nb {
					if (
						bi.to_int_wrapping() == db_i or live_in[gi][bi]
						or live_out[gi][bi]
					) {
						if not blocked_in_blk.contains(bi.to_int_wrapping()) {
							blocked_in_blk[bi.to_int_wrapping()] = Set[Int]()
						}
						blocked_in_blk[bi.to_int_wrapping()].add(col)
					}
				}
			}
		}

		// Block-local candidates are already in `(cand_blk, cand_pos)` order, so a
		// single linear-scan sweep per block assigns reusable stack slots in O(M).
		var cur_blk = -1
		var active_end = List[Int]()
		var active_col = List[Int]()

		for ci in local_grp {
			bi := cand_blk[ci]
			dp := cand_pos[ci]

			if bi != cur_blk {
				cur_blk = bi
				active_end = List[Int]()
				active_col = List[Int]()
			}

			var keep = 0

			for ai in 0..active_end.length().to_int_wrapping() {
				if active_end[ai] >= dp {
					if keep != ai {
						active_end[keep.to_uint64_wrapping()] = active_end[ai]
						active_col[keep.to_uint64_wrapping()] = active_col[ai]
					}

					keep += 1
				}
			}

			while active_end.length().to_int_wrapping() > keep {
				void active_end.pop()
				void active_col.pop()
			}

			var col = 0
			has_blocked := blocked_in_blk.contains(bi)

			while true {
				var clash = has_blocked and blocked_in_blk[bi].contains(col)

				if not clash {
					for ac in active_col {
						if ac == col {
							clash = true
							break
						}
					}
				}

				if not clash { break }

				col += 1
			}

			if col >= slot_addrs.length().to_int_wrapping() {
				slot_addrs.append(alloc_slot_addr(b, module, ty))
			}
			out[cand_inst[ci]] = slot_addrs[col]

			end_pos := use_max.get(ci * nb.to_int_wrapping() + bi) or -1

			if end_pos >= dp {
				active_end.append(end_pos)
				active_col.append(col)
			}
		}
	}

	return out
}

fn emit_cl_func(
	b UInt64, module &MirModule, f &MirFunc, f_idx Int, dt &ClDataTable, var rt &ClRt,
	fn_ids &List[UInt32], my_id UInt32, tables &List[LineTable],
	use_file_map Bool = false, file_map &Map[Int, Int] = Map[Int, Int]()
) String? {
	ms_cl_fn_begin(b, my_id)

	ent := ms_cl_entry(b)
	empty List[UInt32] := []
	ret_sret := has_sret(f.ret_type)
	sret_ptr UInt32 := if ret_sret { ms_cl_block_param(b, ent, 0) } else { 0 }
	p_off UInt32 := if ret_sret { 1 } else { 0 }
	var readonly_params = (0..f.local_types.length().to_int_wrapping()).map(
		l => (
			l < f.param_count.to_int()
			and not (
				l < f.param_is_var.length().to_int_wrapping() and f.param_is_var[l]
			)
			and not (
				l < f.local_is_ptr.length().to_int_wrapping() and f.local_is_ptr[l]
			)
			and f.local_types[l] != MIR_TY_VOID
			and not is_scalar_ty(f.local_types[l])
		)
	)

	for ii in 0..f.ops.length().to_int_wrapping() {
		op := f.ops[ii]

		if (
			op == MOP_LOCAL_STORE or op == MOP_LOCAL_ADDR or op == MOP_FIELD_SET
			or op == MOP_DROP
		) {
			lid := f.a[ii].to_int()
			if lid < readonly_params.length().to_int_wrapping() {
				readonly_params[lid.to_uint64_wrapping()] = false
			}
		}
	}

	var block_of = [-1].repeated(f.local_types.length())

	for bi in 0..f.blocks.length().to_int_wrapping() {
		for ii_u in f.blocks[bi].insts {
			ii := ii_u.to_int()
			op := f.ops[ii]

			if op == MOP_LOCAL_ADDR {
				lid := f.a[ii].to_int()
				if lid < block_of.length().to_int_wrapping() {
					block_of[lid.to_uint64_wrapping()] = -2
				}
			} else if (
				op == MOP_LOCAL_LOAD or op == MOP_LOCAL_STORE or op == MOP_FIELD_SET
				or op == MOP_DROP
			) {
				lid := f.a[ii].to_int()

				if lid < block_of.length().to_int_wrapping() {
					if block_of[lid] == -1 {
						block_of[lid.to_uint64_wrapping()] = bi
					} else if block_of[lid] != bi {
						block_of[lid.to_uint64_wrapping()] = -2
					}
				}
			}
		}
	}

	var shared_pool = Map[String, UInt32]()
	var block_ty_used = Map[String, Int]()
	var local_ptrs = List[UInt32]()

	for l in 0..f.local_types.length().to_int_wrapping() {
		is_var := l < f.param_is_var.length().to_int_wrapping() and f.param_is_var[l]
		is_ptr := l < f.local_is_ptr.length().to_int_wrapping() and f.local_is_ptr[l]

		if is_var or readonly_params[l] {
			local_ptrs.append(ms_cl_block_param(b, ent, p_off + (l.to_uint32() or 0)))
		} else if is_ptr {
			local_ptrs.append(alloc_slot_addr(b, module, MIR_TY_INT))
		} else if f.local_types[l] == MIR_TY_VOID {
			local_ptrs.append(0)
		} else if (
			l >= f.param_count.to_int() and not is_scalar_ty(f.local_types[l])
			and block_of[l] == -1
		) {
			local_ptrs.append(0)
		} else if (
			l >= f.param_count.to_int() and not is_scalar_ty(f.local_types[l])
			and block_of[l] >= 0
		) {
			lty := f.local_types[l]
			key := f"{block_of[l]}_{lty}"
			slot_idx := block_ty_used.get(key) or 0
			block_ty_used[key] = slot_idx + 1

			pkey := f"{lty}_{slot_idx}"
			existing_slot := shared_pool.get(pkey)

			if existing_slot != null {
				local_ptrs.append(existing_slot)
			} else {
				addr := alloc_slot_addr(b, module, lty)
				shared_pool[pkey] = addr
				local_ptrs.append(addr)
			}
		} else {
			local_ptrs.append(alloc_slot_addr(b, module, f.local_types[l]))
		}
	}

	for p in 0..f.param_count.to_int() {
		is_var := p < f.param_is_var.length().to_int_wrapping() and f.param_is_var[p]
		if is_var or readonly_params[p] or f.local_types[p] == MIR_TY_VOID { continue }

		pv := ms_cl_block_param(b, ent, p_off + (p.to_uint32() or 0))
		store_val(b, module, f.local_types[p], pv, local_ptrs[p], 0)
	}

	blks := (0..f.blocks.length().to_int_wrapping()).map(_i => ms_cl_block_new(b))
	for bi in 0..f.blocks.length().to_int_wrapping() {
		if f.blocks[bi].cold { ms_cl_cold(b, blks[bi]) }
	}

	var sret_dst = Map[Int, Int]()
	var skip_store = Set[Int]()
	compute_sret_elision(module, f, readonly_params, sret_dst, skip_store)

	ssa_slots := compute_ssa_slots(b, module, f, sret_dst)
	unwind_ptr UInt32 := if f.ops.contains(
		MOP_UNWINDING
	) or f.ops.contains(MOP_STR_SCALAR_AT) {
		unwinding_address(b)
	} else {
		0
	}
	ms_cl_jump(b, blks[0], empty)

	// The block a failed check leaves by: it returns an undefined value.
	leave_blk := ms_cl_block_new(b)
	ms_cl_cold(b, leave_blk)
	rt.leave_blk = leave_blk

	vals := [0.to_uint32() or 0].repeated(f.ops.length())
	var cx = ClFnCx(
		b: b, unwind_ptr: unwind_ptr, f_idx: f_idx, sret_ptr: sret_ptr,
		local_ptrs: local_ptrs, vals: vals, blks: blks, fn_ids: fn_ids.clone(),
		readonly_params: readonly_params, borrow_load: compute_borrow_loads(f),
		sret_dst: sret_dst, skip_store: skip_store, ssa_slots: ssa_slots,
		read_end: read_ends(f)
	)

	// A block parameter is a Cranelift block parameter, defined before any block runs.
	for bi in 0..f.blocks.length().to_int_wrapping() {
		for id in f.blocks[bi].insts {
			if f.ops[id.to_int()] != MOP_BLOCK_PARAM { break }

			cx.vals[id.to_int().to_uint64_wrapping()] = ms_cl_block_param_add(
				b, cx.blks[bi], cl_scalar_ty(f.tys[id.to_int()])
			)
		}
	}

	for b_idx in dominance_order(f) {
		ms_cl_enter(b, cx.blks[b_idx])

		blk := f.blocks[b_idx]

		for at in 0..blk.insts.length().to_int_wrapping() {
			id := blk.insts[at]
			idx := id.to_int()
			if f.ops[idx] == MOP_BLOCK_PARAM { continue }

			release_copies(cx, at)

			if idx < f.spans.length().to_int_wrapping() {
				sp := f.spans[idx]
				emit_srcloc_span(
					b, tables, sp.file, sp.start, sp.end, mir_scope_of(f, id),
					use_file_map, file_map
				)
			}

			emit_inst(module, f, cx, dt, rt, id)
		}

		release_copies(cx, 2147483647)

		t_idx := blk.term.to_int()

		if t_idx < f.spans.length().to_int_wrapping() {
			sp := f.spans[t_idx]
			emit_srcloc_span(
				b, tables, sp.file, sp.start, sp.end, mir_scope_of(f, blk.term),
				use_file_map, file_map
			)
		}

		emit_term(module, f, cx, blk.term)
	}

	ms_cl_enter(b, leave_blk)
	emit_thunk_return_zero(b, module, f.ret_type, sret_ptr)
	ms_cl_seal_all(b)
	if ms_cl_fn_end(b) != 0 {
		return f"cranelift fn `{f.name}` failed: {ms_cl_fn_error(b)}"
	}

	return null
}

export fn emit_cranelift_object(library &String, module &MirModule) Bytes! => (
	emit_cranelift_object_with_debug(library, module, "", [], [])
)

export fn emit_cranelift_object_with_debug(
	library &String, module &MirModule, dwarf_dir &String, file_paths,
	file_sources &List[String]
) Bytes! {
	if ms_cl_load(library) != 0 {
		return error(Error(f"cranelift load failed: {ms_cl_last_error()}"))
	}

	c := ms_cl_new("", ["opt_level"], ["speed"])
	if c == 0 {
		return error(Error(f"cranelift init failed: {ms_cl_error(0)}"))
	}

	if not dwarf_dir.is_empty() {
		ms_cl_dwarf_dir(c, dwarf_dir)
	}
	for fi in 0..file_paths.length().to_int_wrapping() {
		if not file_paths[fi].is_empty() {
			ms_cl_dwarf_file(c, fi.to_uint32() or 0, file_paths[fi])
		}
	}

	var tables = file_sources.map(src => build_line_table(src))

	for fi in tables.length()..module.source_files.length() {
		if not module.source_files[fi].is_empty() {
			ms_cl_dwarf_file(c, fi.to_uint32() or 0, module.source_files[fi])
		}

		if (
			fi < module.source_line_starts.length()
			and not module.source_line_starts[fi].is_empty()
		) {
			tables.append(LineTable(starts: module.source_line_starts[fi].clone()))
		} else {
			tables.append(LineTable(starts: [0]))
		}
	}

	dt := emit_static_data(c, module)
	var rt = cl_rt_new(c, module.uses_runtime)

	// The compare thunks of lists sorted through a closure are local functions,
	// declared with the other helpers before any code refers to them.
	if module.funcs.any(f => f.ops.contains(MOP_LIST_SORT_CMP)) {
		for et in module.list_elems {
			if et != MIR_TY_VOID { void sort_thunk(rt, et) }
		}
	}

	// Declare every function in the module
	var fn_ids = List[UInt32]()
	var main_idx = -1

	// Two functions may share a source name (the same method of two instances); each
	// still needs a symbol of its own.
	var symbols = Set[String]()

	for i in 0..module.funcs.length().to_int_wrapping() {
		f := module.funcs[i]

		// A native is declared where it is first called, with the signature of that
		// call.
		if f.is_extern {
			fn_ids.append(0)
			continue
		}

		if f.blocks.is_empty() {
			fn_ids.append(0)
			continue
		}

		if f.name == "main" { main_idx = i }

		sig := declare_internal_sig(c, module, f)
		base := f"ms_fn_{f.name}"
		symbol := if symbols.contains(base) { f"{base}.{i}" } else { base }
		symbols.add(symbol.clone())

		fid := ms_cl_declare_func(c, symbol, sig, CL_LOCAL)
		ms_cl_func_name(c, fid, f.name)
		fn_ids.append(fid)
	}

	b := ms_cl_fn_new(c)
	cmp_err := emit_cmp_str_body(b, rt)

	if cmp_err != null {
		ms_cl_fn_free(b)
		ms_cl_free(c)
		return error(Error(cmp_err))
	}

	sort_err := emit_sort_thunk_bodies(b, module, rt)

	if sort_err != null {
		ms_cl_fn_free(b)
		ms_cl_free(c)
		return error(Error(sort_err))
	}

	closure_err := emit_native_closure_bodies(b, rt)

	if closure_err != null {
		ms_cl_fn_free(b)
		ms_cl_free(c)
		return error(Error(closure_err))
	}

	for i in 0..module.funcs.length().to_int_wrapping() {
		f := module.funcs[i]
		if f.is_extern or f.blocks.is_empty() { continue }

		err := emit_cl_func(b, module, f, i, dt, rt, fn_ids, fn_ids[i], tables)

		if err != null {
			ms_cl_fn_free(b)
			ms_cl_free(c)
			return error(Error(err))
		}
	}

	thunk_err := emit_iface_thunks(b, module, dt, rt, fn_ids)

	if thunk_err != null {
		ms_cl_fn_free(b)
		ms_cl_free(c)
		return error(Error(thunk_err))
	}

	for sd in dt.shape_defaults {
		tfid := fn_ids[sd.target_fid.to_int()]
		ms_cl_fn_begin(b, sd.wrapper_fid)

		ent := ms_cl_entry(b)
		out := ms_cl_block_param(b, ent, 0)
		rec := ms_cl_block_param(b, ent, 1)
		var empty = List[UInt32]()

		if has_sret(sd.field_ty) {
			var cargs = [out, rec]
			void ms_cl_call(b, tfid, cargs, 0)
		} else {
			var cargs = [rec]
			vs := ms_cl_call(b, tfid, cargs, 1)
			store_val(b, module, sd.field_ty, vs[0], out, 0)
		}

		ms_cl_ret(b, empty)
		ms_cl_seal_all(b)

		if ms_cl_fn_end(b) != 0 {
			err := ms_cl_fn_error(b)
			ms_cl_fn_free(b)
			ms_cl_free(c)
			return error(Error(f"cranelift shape default wrapper failed: {err}"))
		}
	}

	glue_err := emit_cl_glue_funcs(b, module, dt, rt)

	if glue_err != null {
		ms_cl_fn_free(b)
		ms_cl_free(c)
		return error(Error(glue_err))
	}

	has_tables := main_idx >= 0 and module.uses_runtime
	tables_id UInt32 := if has_tables {
		ms_cl_declare_data(c, ".ms_tables", CL_LOCAL, false, false)
	} else {
		0
	}

	if main_idx >= 0 {
		entry_err := emit_entry_wrapper(
			c, b, module, dt, rt, fn_ids[main_idx], module.funcs[main_idx].ret_type,
			tables_id
		)

		if entry_err != null {
			ms_cl_fn_free(b)
			ms_cl_free(c)
			return error(Error(entry_err))
		}
	}

	ms_cl_fn_free(b)
	if has_tables { define_tables(c, module, fn_ids, tables_id) }

	obj := ms_cl_finish(c)

	if obj.is_empty() {
		err := ms_cl_error(c)
		ms_cl_free(c)
		return error(Error(f"cranelift finish failed: {err}"))
	}

	ms_cl_free(c)
	return ok(obj)
}

// Loads the Cranelift shared library once on the calling thread so subsequent
// parallel `emit_cl_cgu` workers share the loaded symbols without racing.
export fn preload_cranelift(library &String) Void! {
	if ms_cl_load(library) != 0 {
		return error(Error(f"cranelift load failed: {ms_cl_last_error()}"))
	}
}

// Emits the multi-CGU `__ms_common` object: exported descriptors, vtables, shape
// tables, drop/copy/eq/hash glue, interface thunks, and the `main` / `ms_entry_thunk`
// entry point.
export fn emit_cl_common_cgu(
	library &String, module &MirModule, plan &MirCguPlan
) Bytes! {
	if ms_cl_load(library) != 0 {
		return error(Error(f"cranelift load failed: {ms_cl_last_error()}"))
	}

	c := ms_cl_new("", ["opt_level", "threads"], ["speed", "1"])
	if c == 0 {
		return error(Error(f"cranelift init failed: {ms_cl_error(0)}"))
	}

	dt := emit_static_data_common(c, module, plan)
	var rt = cl_rt_new(c, module.uses_runtime, false)
	var fn_ids = List[UInt32]()

	for i in 0..module.funcs.length().to_int_wrapping() {
		f := module.funcs[i]

		if f.is_extern or f.blocks.is_empty() {
			fn_ids.append(0)
			continue
		}

		sig := declare_internal_sig(c, module, f)
		fid := ms_cl_declare_func(c, plan.fn_symbols[i], sig, CL_IMPORT)
		fn_ids.append(fid)
	}

	b := ms_cl_fn_new(c)
	thunk_err := emit_iface_thunks(b, module, dt, rt, fn_ids)

	if thunk_err != null {
		ms_cl_fn_free(b)
		ms_cl_free(c)
		return error(Error(thunk_err))
	}

	for sd in dt.shape_defaults {
		tfid := fn_ids[sd.target_fid.to_int()]
		ms_cl_fn_begin(b, sd.wrapper_fid)

		ent := ms_cl_entry(b)
		out := ms_cl_block_param(b, ent, 0)
		rec := ms_cl_block_param(b, ent, 1)
		var empty = List[UInt32]()

		if has_sret(sd.field_ty) {
			var cargs = [out, rec]
			void ms_cl_call(b, tfid, cargs, 0)
		} else {
			var cargs = [rec]
			vs := ms_cl_call(b, tfid, cargs, 1)
			store_val(b, module, sd.field_ty, vs[0], out, 0)
		}

		ms_cl_ret(b, empty)
		ms_cl_seal_all(b)

		if ms_cl_fn_end(b) != 0 {
			err := ms_cl_fn_error(b)
			ms_cl_fn_free(b)
			ms_cl_free(c)
			return error(Error(f"cranelift shape default wrapper failed: {err}"))
		}
	}

	glue_err := emit_cl_glue_funcs(b, module, dt, rt)

	if glue_err != null {
		ms_cl_fn_free(b)
		ms_cl_free(c)
		return error(Error(glue_err))
	}

	if plan.main_idx >= 0 {
		tables_id UInt32 := if module.uses_runtime {
			ms_cl_declare_data(c, "ms_tables", CL_IMPORT, false, false)
		} else {
			0
		}
		entry_err := emit_entry_wrapper(
			c, b, module, dt, rt, fn_ids[plan.main_idx],
			module.funcs[plan.main_idx].ret_type, tables_id
		)

		if entry_err != null {
			ms_cl_fn_free(b)
			ms_cl_free(c)
			return error(Error(entry_err))
		}
	}

	ms_cl_fn_free(b)

	obj := ms_cl_finish(c)

	if obj.is_empty() {
		err := ms_cl_error(c)
		ms_cl_free(c)
		return error(Error(f"cranelift common cgu failed: {err}"))
	}

	ms_cl_free(c)
	return ok(obj)
}

// Emits a single worker CGU (per-file or glue shard) object with CGU-local DWARF files,
// exported canonical function symbols, and an exported `ms_tables_<cgu_id>` fault
// table.
export fn emit_cl_cgu(
	library &String, module &MirModule, plan &MirCguPlan, cgu_idx Int,
	dwarf_dir &String, file_paths, file_sources &List[String]
) Bytes! {
	if ms_cl_load(library) != 0 {
		return error(Error(f"cranelift load failed: {ms_cl_last_error()}"))
	}

	c := ms_cl_new("", ["opt_level", "threads"], ["speed", "1"])
	if c == 0 {
		return error(Error(f"cranelift init failed: {ms_cl_error(0)}"))
	}

	cgu := plan.cgus[cgu_idx]
	if not dwarf_dir.is_empty() {
		ms_cl_dwarf_dir(c, dwarf_dir)
	}

	var tables = (0..module.source_files.length().to_int_wrapping()).map(
		_i => LineTable(starts: [0])
	)

	for li in 0..cgu.local_files.length().to_int_wrapping() {
		gfi := cgu.local_files[li]
		path := if gfi < file_paths.length().to_int_wrapping() and not file_paths[gfi].is_empty() {
			file_paths[gfi].clone()
		} else if gfi < module.source_files.length().to_int_wrapping() {
			module.source_files[gfi].clone()
		} else {
			""
		}
		if not path.is_empty() {
			ms_cl_dwarf_file(c, li.to_uint32() or 0, path)
		}

		if (
			gfi < file_sources.length().to_int_wrapping()
			and not file_sources[gfi].is_empty()
		) {
			tables[gfi.to_uint64_wrapping()] = build_line_table(file_sources[gfi])
		} else if (
			gfi < module.source_line_starts.length().to_int_wrapping()
			and not module.source_line_starts[gfi].is_empty()
		) {
			tables[gfi.to_uint64_wrapping()] = LineTable(
				starts: module.source_line_starts[gfi].clone()
			)
		}
	}

	dt := emit_static_data_cgu(c, module, plan, cgu)
	var rt = cl_rt_new(c, module.uses_runtime)

	for f_idx in cgu.func_indices {
		f := module.funcs[f_idx]

		for i in 0..f.ops.length().to_int_wrapping() {
			if f.ops[i] != MOP_LIST_SORT_CMP { continue }

			lty := f.tys[f.a[i].to_int()]

			if lty >= MIR_TY_LIST_BASE {
				li := (lty - MIR_TY_LIST_BASE).to_int()

				if (
					li < module.list_elems.length().to_int_wrapping()
					and module.list_elems[li] != MIR_TY_VOID
				) {
					et := module.list_elems[li]
					void sort_thunk(rt, et, cgu_sort_cmp_sym(module, plan, et))
				}
			}
		}
	}

	var fn_ids = [0.to_uint32() or 0].repeated(module.funcs.length())

	for f_idx in cgu.func_indices {
		f := module.funcs[f_idx]
		sig := declare_internal_sig(c, module, f)
		fid := ms_cl_declare_func(c, plan.fn_symbols[f_idx], sig, CL_EXPORT)
		dname := if f.display.is_empty() {
			display_fn_name(f.name)
		} else {
			f.display.clone()
		}
		ms_cl_func_name(c, fid, dname)
		fn_ids[f_idx.to_uint64_wrapping()] = fid
	}

	for cid in cgu.ref_funcs {
		cf := module.funcs[cid]
		if cf.is_extern or cf.blocks.is_empty() { continue }
		if fn_ids[cid] != 0 { continue }

		sig := declare_internal_sig(c, module, cf)
		fn_ids[cid.to_uint64_wrapping()] = ms_cl_declare_func(
			c, plan.fn_symbols[cid], sig, CL_IMPORT
		)
	}

	b := ms_cl_fn_new(c)
	cmp_err := emit_cmp_str_body(b, rt)

	if cmp_err != null {
		ms_cl_fn_free(b)
		ms_cl_free(c)
		return error(Error(cmp_err))
	}

	sort_err := emit_sort_thunk_bodies(b, module, rt)

	if sort_err != null {
		ms_cl_fn_free(b)
		ms_cl_free(c)
		return error(Error(sort_err))
	}

	closure_err := emit_native_closure_bodies(b, rt)

	if closure_err != null {
		ms_cl_fn_free(b)
		ms_cl_free(c)
		return error(Error(closure_err))
	}

	for f_idx in cgu.func_indices {
		f := module.funcs[f_idx]
		err := emit_cl_func(
			b, module, f, f_idx, dt, rt, fn_ids, fn_ids[f_idx], tables, true,
			cgu.file_map
		)

		if err != null {
			ms_cl_fn_free(b)
			ms_cl_free(c)
			return error(Error(err))
		}
	}

	tables_id UInt32 := if module.uses_runtime {
		ms_cl_declare_data(c, cgu.table_symbol, CL_EXPORT, false, false)
	} else {
		0
	}
	ms_cl_fn_free(b)
	if module.uses_runtime {
		define_tables_for(c, module, cgu, fn_ids, tables_id)
	}

	obj := ms_cl_finish(c)

	if obj.is_empty() {
		err := ms_cl_error(c)
		ms_cl_free(c)
		return error(Error(f"cranelift cgu `{cgu.name}` failed: {err}"))
	}

	ms_cl_free(c)
	return ok(obj)
}
