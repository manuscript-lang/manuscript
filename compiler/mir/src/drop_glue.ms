// Synthesizes MIR drop and copy helper functions for interface slots, interface boxes,
// closure slots, and capturing closure environments. Because these helpers are regular
// `MirFunc`s, both the LLVM and Cranelift backends compile them with identical ABI and
// resource-closing semantics.
import (
	MIR_NONE,
	MIR_TY_BOOL,
	MIR_TY_ENUM_BASE,
	MIR_TY_INT,
	MIR_TY_LIST_BASE,
	MIR_TY_MAP_BASE,
	MIR_TY_NULLABLE_BASE,
	MIR_TY_PROMISE_BASE,
	MIR_TY_RESULT_BASE,
	MIR_TY_STRUCT_BASE,
	MIR_TY_VOID,
	MOP_ADD,
	MOP_BOX_COPY_DEEP,
	MOP_BOX_COPY_SHALLOW,
	MOP_BOX_FREE,
	MOP_BRIF,
	MOP_CALL,
	MOP_CLOSURE,
	MOP_CLOSURE_SLOT_DROP,
	MOP_CMP_LT,
	MOP_DROP,
	MOP_ENV_CLONE,
	MOP_ENV_PAYLOAD,
	MOP_FIELD_ADDR,
	MOP_FIELD_GET,
	MOP_ICONST,
	MOP_IFACE_BOX,
	MOP_IFACE_SLOT_COPY,
	MOP_IFACE_SLOT_DROP,
	MOP_IS_NOT_NULL,
	MOP_JMP,
	MOP_LIST_ELEM_ADDR,
	MOP_LIST_FREE_RAW,
	MOP_LIST_GET,
	MOP_LIST_LEN,
	MOP_LOCAL_ADDR,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MOP_MAP_CLEAR,
	MOP_MAP_ELEM_ADDR,
	MOP_NULLABLE_UNWRAP,
	MOP_RES_IS_OK,
	MOP_RES_UNWRAP_ERR,
	MOP_RES_UNWRAP_OK,
	MOP_RET,
	MOP_UNWINDING,
	MirFunc,
	MirModule,
	is_boxed_opt,
	mir_func_new,
	mir_result_err,
	mir_result_ok from "./mir.ms",
	struct_field_unowned, type_needs_drop from "./needs_drop.ms",
	Span, span_none from "@syntax/span.ms",
)

fn find_func_id(module MirModule, name String) Int {
	for i in 0..module.funcs.length() {
		if module.funcs[i].name == name and not module.funcs[i].is_extern { return i }
	}
	return -1
}

fn is_stack_addr_op(op UInt8) Bool {
	return (
		op == MOP_LOCAL_ADDR
		or op == MOP_FIELD_ADDR
		or op == MOP_LIST_ELEM_ADDR
		or op == MOP_MAP_ELEM_ADDR
	)
}

fn make_iface_slot_drop(si Int) MirFunc {
	ity := MIR_TY_STRUCT_BASE + (si.to_uint32() or 0)
	sp := span_none()
	var f = mir_func_new(f"__iface_drop_{si}", true, 1, [ity], MIR_TY_VOID)
	f.param_is_var = [true]

	bb := f.new_block()
	p := f.emit(bb, MOP_LOCAL_ADDR, ity, 0, 0, sp.clone())
	_d := f.emit(
		bb,
		MOP_IFACE_SLOT_DROP,
		MIR_TY_VOID,
		p,
		si.to_uint32() or 0,
		sp.clone(),
	)
	f.terminate(bb, MOP_RET, MIR_NONE, 0, sp)
	return f
}

fn make_iface_slot_copy(si Int) MirFunc {
	ity := MIR_TY_STRUCT_BASE + (si.to_uint32() or 0)
	sp := span_none()
	var f = mir_func_new(f"__iface_copy_{si}", true, 2, [ity, ity], MIR_TY_VOID)
	f.param_is_var = [true, true]

	bb := f.new_block()
	src := f.emit(bb, MOP_LOCAL_ADDR, ity, 0, 0, sp.clone())
	dst := f.emit(bb, MOP_LOCAL_ADDR, ity, 1, 0, sp.clone())
	_c := f.emit(bb, MOP_IFACE_SLOT_COPY, ity, src, dst, sp.clone())
	f.terminate(bb, MOP_RET, MIR_NONE, 0, sp)
	return f
}

fn make_iface_box_drop(module MirModule, cty UInt32) MirFunc {
	sp := span_none()
	var f = mir_func_new(f"__idrop_{cty}", true, 1, [cty], MIR_TY_VOID)
	f.param_is_var = [true]

	var bb = f.new_block()
	var closed_moves_self = false

	if cty >= MIR_TY_STRUCT_BASE and cty < MIR_TY_ENUM_BASE {
		si := (cty - MIR_TY_STRUCT_BASE).to_int()
		st := module.structs[si]

		if not st.close_fn.is_empty() {
			cfid := find_func_id(module, st.close_fn)

			if cfid >= 0 {
				cf := module.funcs[cfid]
				c_is_var := not cf.param_is_var.is_empty() and cf.param_is_var[0]
				arg := if c_is_var {
					f.emit(bb, MOP_LOCAL_ADDR, cty, 0, 0, sp.clone())
				} else {
					f.emit(bb, MOP_LOCAL_LOAD, cty, 0, 0, sp.clone())
				}
				ex := f.push_extra(1)
				_a := f.push_extra(arg)
				res := f.emit(
					bb,
					MOP_CALL,
					cf.ret_type,
					cfid.to_uint32() or 0,
					ex,
					sp.clone(),
				)

				if cf.ret_type != MIR_TY_VOID and type_needs_drop(module, cf.ret_type) {
					rloc := f.add_local(cf.ret_type)
					_s := f.emit(
						bb,
						MOP_LOCAL_STORE,
						MIR_TY_VOID,
						rloc,
						res,
						sp.clone(),
					)
					_dr := f.emit(bb, MOP_DROP, cf.ret_type, rloc, MIR_NONE, sp.clone())
				}

				closed_moves_self = st.close_moves_self
			}
		}
	}

	if not closed_moves_self and type_needs_drop(module, cty) {
		val := f.emit(bb, MOP_LOCAL_LOAD, cty, 0, 0, sp.clone())
		bb = emit_drop_unclosed(module, f, bb, cty, val, sp.clone())
	}

	p := f.emit(bb, MOP_LOCAL_ADDR, cty, 0, 0, sp.clone())
	_fr := f.emit(bb, MOP_BOX_FREE, MIR_TY_VOID, p, 0, sp.clone())
	f.terminate(bb, MOP_RET, MIR_NONE, 0, sp)
	return f
}

// Whether `ty` is completely consumed (moved and dropped) by its close hook, leaving
// no remaining unclosed fields or container storage to free.
fn type_fully_moved_by_close(module MirModule, ty UInt32) Bool {
	if ty >= MIR_TY_STRUCT_BASE and ty < MIR_TY_ENUM_BASE {
		si := (ty - MIR_TY_STRUCT_BASE).to_int()
		return si < module.structs.length() and module.structs[si].close_moves_self
	}

	if ty >= MIR_TY_NULLABLE_BASE {
		if is_boxed_opt(module, ty) { return false }
		return type_fully_moved_by_close(module, ty - MIR_TY_NULLABLE_BASE)
	}

	return false
}

// Whether `ty` (or any owned field/element inside it) has a `fn move T.close()` hook,
// meaning a plain `MOP_DROP` after `__struct_close_*` would double-free moved
// resources.
fn type_has_move_close(module MirModule, ty UInt32, depth Int) Bool {
	if depth >= 8 { return false }

	if ty >= MIR_TY_STRUCT_BASE and ty < MIR_TY_ENUM_BASE {
		si := (ty - MIR_TY_STRUCT_BASE).to_int()
		if si >= module.structs.length() { return false }

		st := module.structs[si]
		if st.close_moves_self { return true }
		if st.is_iface { return false }

		for fi in 0..st.field_types.length() {
			if struct_field_unowned(st, fi) { continue }
			if type_has_move_close(module, st.field_types[fi], depth + 1) { return true }
		}

		return false
	}

	if ty >= MIR_TY_ENUM_BASE and ty < MIR_TY_LIST_BASE {
		ei := (ty - MIR_TY_ENUM_BASE).to_int()
		if ei >= module.enums.length() { return false }

		for ft in module.enums[ei].flat_field_types {
			if type_has_move_close(module, ft, depth + 1) { return true }
		}
		return false
	}

	if ty >= MIR_TY_LIST_BASE and ty < MIR_TY_MAP_BASE {
		li := (ty - MIR_TY_LIST_BASE).to_int()
		return (
			li < module.list_elems.length()
			and type_has_move_close(
				module,
				module.list_elems[li],
				depth + 1,
			)
		)
	}

	if ty >= MIR_TY_MAP_BASE and ty < MIR_TY_PROMISE_BASE {
		mi := (ty - MIR_TY_MAP_BASE).to_int()
		return (
			mi < module.map_vals.length()
			and type_has_move_close(module, module.map_vals[mi], depth + 1)
		)
	}

	if ty >= MIR_TY_NULLABLE_BASE {
		return type_has_move_close(module, ty - MIR_TY_NULLABLE_BASE, depth + 1)
	}
	if ty >= MIR_TY_RESULT_BASE {
		return (
			type_has_move_close(
				module,
				mir_result_ok(module, ty),
				depth + 1,
			)
			or type_has_move_close(
				module,
				mir_result_err(module, ty),
				depth + 1,
			)
		)
	}

	return false
}

// Drops owned fields and container storage of `val` that were not already moved/dropped
// by a direct or synthesized `__struct_close_{sid}` call. Returns the active basic
// block.
fn emit_drop_unclosed(
	module MirModule,
	var f MirFunc,
	bb_in,
	ty,
	val UInt32,
	move sp Span,
) UInt32 {
	var bb = bb_in

	if ty >= MIR_TY_STRUCT_BASE and ty < MIR_TY_ENUM_BASE {
		si := (ty - MIR_TY_STRUCT_BASE).to_int()
		st := module.structs[si]
		if st.close_moves_self { return bb }

		has_closed := not st.close_fn.is_empty() or st.field_closed.any(c => c)

		if has_closed {
			for fi in 0..st.field_types.length() {
				if struct_field_unowned(st, fi) { continue }

				ft := st.field_types[fi]
				if not type_needs_drop(module, ft) { continue }

				fv := f.emit(
					bb,
					MOP_FIELD_GET,
					ft,
					val,
					fi.to_uint32() or 0,
					sp.clone(),
				)

				if fi < st.field_closed.length() and st.field_closed[fi] {
					bb = emit_drop_unclosed(module, f, bb, ft, fv, sp.clone())
					continue
				}

				floc := f.add_local(ft)
				_s := f.emit(bb, MOP_LOCAL_STORE, MIR_TY_VOID, floc, fv, sp.clone())
				_dr := f.emit(bb, MOP_DROP, ft, floc, MIR_NONE, sp.clone())
			}

			return bb
		}
	}

	if ty >= MIR_TY_NULLABLE_BASE {
		inner := ty - MIR_TY_NULLABLE_BASE
		if not is_boxed_opt(module, ty) and type_fully_moved_by_close(module, inner) {
			return bb
		}

		if type_has_move_close(module, inner, 0) {
			has_v := f.emit(bb, MOP_IS_NOT_NULL, MIR_TY_BOOL, val, 0, sp.clone())
			then_bb := f.new_block()
			done_bb := f.new_block()
			ex := f.push_extra(then_bb)
			_e := f.push_extra(done_bb)
			f.terminate(bb, MOP_BRIF, has_v, ex, sp.clone())

			unw := f.emit(then_bb, MOP_NULLABLE_UNWRAP, inner, val, 0, sp.clone())
			then_end := emit_drop_unclosed(module, f, then_bb, inner, unw, sp.clone())
			f.terminate(then_end, MOP_JMP, done_bb, 0, sp)
			return done_bb
		}
	}

	if ty >= MIR_TY_LIST_BASE and ty < MIR_TY_MAP_BASE {
		li := (ty - MIR_TY_LIST_BASE).to_int()

		if li < module.list_elems.length() {
			ety := module.list_elems[li]

			if type_has_move_close(module, ety, 0) {
				lloc := f.add_local(ty)
				_sl := f.emit(bb, MOP_LOCAL_STORE, MIR_TY_VOID, lloc, val, sp.clone())

				if (
					not type_fully_moved_by_close(module, ety)
					and type_needs_drop(module, ety)
				) {
					idx_loc := f.add_local(MIR_TY_INT)
					z_id := f.add_int(0)
					z_val := f.emit(bb, MOP_ICONST, MIR_TY_INT, z_id, 0, sp.clone())
					_si := f.emit(
						bb,
						MOP_LOCAL_STORE,
						MIR_TY_VOID,
						idx_loc,
						z_val,
						sp.clone(),
					)
					lv0 := f.emit(bb, MOP_LOCAL_LOAD, ty, lloc, 0, sp.clone())
					len_v := f.emit(bb, MOP_LIST_LEN, MIR_TY_INT, lv0, 0, sp.clone())
					hdr_bb := f.new_block()
					body_bb := f.new_block()
					done_bb := f.new_block()
					f.terminate(bb, MOP_JMP, hdr_bb, 0, sp.clone())

					iv := f.emit(
						hdr_bb,
						MOP_LOCAL_LOAD,
						MIR_TY_INT,
						idx_loc,
						0,
						sp.clone(),
					)
					cond := f.emit(
						hdr_bb,
						MOP_CMP_LT,
						MIR_TY_BOOL,
						iv,
						len_v,
						sp.clone(),
					)
					ex := f.push_extra(body_bb)
					_e := f.push_extra(done_bb)
					f.terminate(hdr_bb, MOP_BRIF, cond, ex, sp.clone())

					lv1 := f.emit(body_bb, MOP_LOCAL_LOAD, ty, lloc, 0, sp.clone())
					el := f.emit(body_bb, MOP_LIST_GET, ety, lv1, iv, sp.clone())
					body_end := emit_drop_unclosed(
						module,
						f,
						body_bb,
						ety,
						el,
						sp.clone(),
					)
					one_id := f.add_int(1)
					one_v := f.emit(
						body_end,
						MOP_ICONST,
						MIR_TY_INT,
						one_id,
						0,
						sp.clone(),
					)
					next_i := f.emit(
						body_end,
						MOP_ADD,
						MIR_TY_INT,
						iv,
						one_v,
						sp.clone(),
					)
					_sn := f.emit(
						body_end,
						MOP_LOCAL_STORE,
						MIR_TY_VOID,
						idx_loc,
						next_i,
						sp.clone(),
					)
					f.terminate(body_end, MOP_JMP, hdr_bb, 0, sp.clone())
					bb = done_bb
				}

				lp := f.emit(bb, MOP_LOCAL_ADDR, ty, lloc, 0, sp.clone())
				_fr := f.emit(bb, MOP_LIST_FREE_RAW, MIR_TY_VOID, lp, 0, sp)
				return bb
			}
		}
	}

	if ty >= MIR_TY_MAP_BASE and ty < MIR_TY_RESULT_BASE {
		mi := (ty - MIR_TY_MAP_BASE).to_int()

		if mi < module.map_vals.length() {
			vt := module.map_vals[mi]

			if type_has_move_close(module, vt, 0) {
				var vlty UInt32 = MIR_TY_VOID

				for li in 0..module.list_elems.length() {
					if module.list_elems[li] == vt {
						vlty = MIR_TY_LIST_BASE + (li.to_uint32() or 0)
						break
					}
				}

				if vlty != MIR_TY_VOID {
					mloc := f.add_local(ty)
					_sm := f.emit(
						bb,
						MOP_LOCAL_STORE,
						MIR_TY_VOID,
						mloc,
						val,
						sp.clone(),
					)
					mp := f.emit(bb, MOP_LOCAL_ADDR, ty, mloc, 0, sp.clone())
					taken := f.emit(bb, MOP_MAP_CLEAR, vlty, mp, 0, sp.clone())
					return emit_drop_unclosed(module, f, bb, vlty, taken, sp)
				}
			}
		}
	}

	if type_needs_drop(module, ty) {
		loc := f.add_local(ty)
		_s := f.emit(bb, MOP_LOCAL_STORE, MIR_TY_VOID, loc, val, sp.clone())
		_dr := f.emit(bb, MOP_DROP, ty, loc, MIR_NONE, sp)
	}

	return bb
}

fn make_iface_box_copy(cty UInt32, deep Bool) MirFunc {
	sp := span_none()
	name := if deep { f"__icopy_{cty}" } else { f"__ibcopy_{cty}" }
	var f = mir_func_new(name, true, 1, [cty], MIR_TY_INT)
	f.param_is_var = [true]

	bb := f.new_block()
	p := f.emit(bb, MOP_LOCAL_ADDR, cty, 0, 0, sp.clone())
	op := if deep { MOP_BOX_COPY_DEEP } else { MOP_BOX_COPY_SHALLOW }
	res := f.emit(bb, op, MIR_TY_INT, p, cty, sp.clone())
	f.terminate(bb, MOP_RET, res, 0, sp)
	return f
}

fn make_fn_slot_drop() MirFunc {
	sp := span_none()
	var f = mir_func_new("__fn_slot_drop", true, 1, [MIR_TY_INT], MIR_TY_VOID)
	f.param_is_var = [true]

	bb := f.new_block()
	p := f.emit(bb, MOP_LOCAL_ADDR, MIR_TY_INT, 0, 0, sp.clone())
	_d := f.emit(bb, MOP_CLOSURE_SLOT_DROP, MIR_TY_VOID, p, 0, sp.clone())
	f.terminate(bb, MOP_RET, MIR_NONE, 0, sp)
	return f
}

fn make_closure_env_free() MirFunc {
	sp := span_none()
	var f = mir_func_new("__env_free", true, 1, [MIR_TY_INT], MIR_TY_VOID)
	f.param_is_var = [true]

	bb := f.new_block()
	p := f.emit(bb, MOP_LOCAL_ADDR, MIR_TY_INT, 0, 0, sp.clone())
	_fr := f.emit(bb, MOP_BOX_FREE, MIR_TY_VOID, p, 0, sp.clone())
	f.terminate(bb, MOP_RET, MIR_NONE, 0, sp)
	return f
}

// Whether `ty` (or any owned struct field inside it) has a `close()` hook.
fn type_has_close_hook(module MirModule, ty UInt32, depth Int) Bool {
	if depth >= 8 { return false }

	if ty >= MIR_TY_STRUCT_BASE and ty < MIR_TY_ENUM_BASE {
		si := (ty - MIR_TY_STRUCT_BASE).to_int()
		if si >= module.structs.length() { return false }

		st := module.structs[si]
		if not st.close_fn.is_empty() { return true }
		if st.is_iface { return false }

		for fi in 0..st.field_types.length() {
			if struct_field_unowned(st, fi) { continue }
			if type_has_close_hook(module, st.field_types[fi], depth + 1) { return true }
		}

		return false
	}

	if ty >= MIR_TY_RESULT_BASE and ty < MIR_TY_NULLABLE_BASE {
		ri := (ty - MIR_TY_RESULT_BASE).to_int()
		if ri >= module.result_oks.length() { return false }

		return (
			type_has_close_hook(module, module.result_oks[ri], depth + 1)
			or type_has_close_hook(
				module,
				module.result_errs[ri],
				depth + 1,
			)
		)
	}

	if ty >= MIR_TY_NULLABLE_BASE {
		return type_has_close_hook(module, ty - MIR_TY_NULLABLE_BASE, depth + 1)
	}

	return false
}

// Closes any `close()` hooks inside `val` (of type `ty`) and drops remaining owned
// storage. Used by closure environment drop helpers, whose synthetic env records do not
// carry HIR-synthesized `__struct_close_*` wrappers.
fn emit_close_and_drop_val(
	module MirModule,
	var f MirFunc,
	bb_in,
	ty,
	val UInt32,
	move sp Span,
) UInt32 {
	var bb = bb_in

	if (
		ty >= MIR_TY_RESULT_BASE
		and ty < MIR_TY_NULLABLE_BASE
		and type_has_close_hook(module, ty, 0)
	) {
		ri := (ty - MIR_TY_RESULT_BASE).to_int()
		ok_ty := module.result_oks[ri]
		err_ty := module.result_errs[ri]
		is_ok := f.emit(bb, MOP_RES_IS_OK, MIR_TY_BOOL, val, 0, sp.clone())
		ok_bb := f.new_block()
		err_bb := f.new_block()
		done_bb := f.new_block()
		bex := f.push_extra(ok_bb)
		_eb := f.push_extra(err_bb)
		f.terminate(bb, MOP_BRIF, is_ok, bex, sp.clone())

		var ob = ok_bb

		if (
			ok_ty != MIR_TY_VOID
			and (
				type_has_close_hook(module, ok_ty, 0)
				or type_needs_drop(module, ok_ty)
			)
		) {
			ov := f.emit(ob, MOP_RES_UNWRAP_OK, ok_ty, val, 0, sp.clone())
			ob = emit_close_and_drop_val(module, f, ob, ok_ty, ov, sp.clone())
		}

		f.terminate(ob, MOP_JMP, done_bb, 0, sp.clone())

		var eb = err_bb

		if (
			err_ty != MIR_TY_VOID
			and (
				type_has_close_hook(module, err_ty, 0)
				or type_needs_drop(module, err_ty)
			)
		) {
			ev := f.emit(eb, MOP_RES_UNWRAP_ERR, err_ty, val, 0, sp.clone())
			eb = emit_close_and_drop_val(module, f, eb, err_ty, ev, sp.clone())
		}

		f.terminate(eb, MOP_JMP, done_bb, 0, sp.clone())
		return done_bb
	}

	if ty >= MIR_TY_NULLABLE_BASE and type_has_close_hook(module, ty, 0) {
		inner := ty - MIR_TY_NULLABLE_BASE
		has := f.emit(bb, MOP_IS_NOT_NULL, MIR_TY_BOOL, val, 0, sp.clone())
		some_bb := f.new_block()
		done_bb := f.new_block()
		bex := f.push_extra(some_bb)
		_eb := f.push_extra(done_bb)
		f.terminate(bb, MOP_BRIF, has, bex, sp.clone())

		uv := f.emit(some_bb, MOP_NULLABLE_UNWRAP, inner, val, 0, sp.clone())
		sb := emit_close_and_drop_val(module, f, some_bb, inner, uv, sp.clone())
		f.terminate(sb, MOP_JMP, done_bb, 0, sp.clone())
		return done_bb
	}

	if ty >= MIR_TY_STRUCT_BASE and ty < MIR_TY_ENUM_BASE {
		si := (ty - MIR_TY_STRUCT_BASE).to_int()
		st := module.structs[si]

		if not st.close_fn.is_empty() {
			cfid := find_func_id(module, st.close_fn)

			if cfid >= 0 {
				cf := module.funcs[cfid]
				c_is_var := not cf.param_is_var.is_empty() and cf.param_is_var[0]
				cloc := f.add_local(ty)
				_cs := f.emit(bb, MOP_LOCAL_STORE, MIR_TY_VOID, cloc, val, sp.clone())
				arg := if c_is_var {
					f.emit(bb, MOP_LOCAL_ADDR, ty, cloc, 0, sp.clone())
				} else {
					f.emit(bb, MOP_LOCAL_LOAD, ty, cloc, 0, sp.clone())
				}
				ex := f.push_extra(1)
				_a := f.push_extra(arg)
				res := f.emit(
					bb,
					MOP_CALL,
					cf.ret_type,
					cfid.to_uint32() or 0,
					ex,
					sp.clone(),
				)

				if cf.ret_type != MIR_TY_VOID and type_needs_drop(module, cf.ret_type) {
					rloc := f.add_local(cf.ret_type)
					_s := f.emit(
						bb,
						MOP_LOCAL_STORE,
						MIR_TY_VOID,
						rloc,
						res,
						sp.clone(),
					)
					_dr := f.emit(bb, MOP_DROP, cf.ret_type, rloc, MIR_NONE, sp.clone())
				}

				if not st.close_moves_self {
					// A synthesized `__struct_close_*` borrows the struct, yet when it
					// faults its unwind exit closes the rest and frees the containers
					// it reached: dropping them again here would free them twice.
					faulted_closes := st.close_fn.starts_with("__struct_close_")
					drop_bb := if faulted_closes { f.new_block() } else { bb }
					done_bb := if faulted_closes { f.new_block() } else { bb }

					if faulted_closes {
						set := f.emit(bb, MOP_UNWINDING, MIR_TY_BOOL, 0, 0, sp.clone())
						dex := f.push_extra(done_bb)
						_de := f.push_extra(drop_bb)
						f.terminate(bb, MOP_BRIF, set, dex, sp.clone())
					}

					after := f.emit(drop_bb, MOP_LOCAL_LOAD, ty, cloc, 0, sp.clone())
					drop_end := emit_drop_unclosed(
						module,
						f,
						drop_bb,
						ty,
						after,
						sp.clone(),
					)
					if faulted_closes {
						f.terminate(drop_end, MOP_JMP, done_bb, 0, sp.clone())
					}
					bb = if faulted_closes { done_bb } else { drop_end }
				}
			}

			return bb
		}

		if not st.is_iface and type_has_close_hook(module, ty, 0) {
			for fi in 0..st.field_types.length() {
				if struct_field_unowned(st, fi) { continue }

				ft := st.field_types[fi]
				if (
					not type_has_close_hook(module, ft, 0)
					and not type_needs_drop(module, ft)
				) {
					continue
				}

				fv := f.emit(
					bb,
					MOP_FIELD_GET,
					ft,
					val,
					fi.to_uint32() or 0,
					sp.clone(),
				)
				bb = emit_close_and_drop_val(module, f, bb, ft, fv, sp.clone())
			}

			return bb
		}
	}

	if type_needs_drop(module, ty) {
		bb = emit_drop_unclosed(module, f, bb, ty, val, sp.clone())
	}
	return bb
}

fn make_closure_env_drop(module MirModule, env_ty UInt32) MirFunc {
	sp := span_none()
	var f = mir_func_new(f"__env_drop_{env_ty}", true, 1, [MIR_TY_INT], MIR_TY_VOID)
	f.param_is_var = [true]

	var bb = f.new_block()
	obj := f.emit(bb, MOP_LOCAL_ADDR, MIR_TY_INT, 0, 0, sp.clone())
	env_val := f.emit(bb, MOP_ENV_PAYLOAD, env_ty, obj, 0, sp.clone())
	bb = emit_close_and_drop_val(module, f, bb, env_ty, env_val, sp.clone())

	_fr := f.emit(bb, MOP_BOX_FREE, MIR_TY_VOID, obj, 0, sp.clone())
	f.terminate(bb, MOP_RET, MIR_NONE, 0, sp)
	return f
}

fn make_closure_env_clone(env_ty UInt32) MirFunc {
	sp := span_none()
	var f = mir_func_new(f"__env_clone_{env_ty}", true, 1, [MIR_TY_INT], MIR_TY_INT)
	f.param_is_var = [true]

	bb := f.new_block()
	obj := f.emit(bb, MOP_LOCAL_ADDR, MIR_TY_INT, 0, 0, sp.clone())
	res := f.emit(bb, MOP_ENV_CLONE, MIR_TY_INT, obj, env_ty, sp.clone())
	f.terminate(bb, MOP_RET, res, 0, sp)
	return f
}

export fn synthesize_drop_glue(var module MirModule) Void {
	var extra = List[MirFunc]()

	for si in 0..module.structs.length() {
		if not module.structs[si].is_iface { continue }

		extra.append(make_iface_slot_drop(si))
		extra.append(make_iface_slot_copy(si))
	}

	var boxed_tys = Set[UInt32]()
	var env_tys = Set[UInt32]()
	var has_closure = false

	for f in module.funcs {
		if f.is_extern or f.blocks.is_empty() { continue }

		for i in 0..f.ops.length() {
			op := f.ops[i]

			if op == MOP_IFACE_BOX {
				cty := f.tys[f.a[i].to_int()]

				if not boxed_tys.contains(cty) {
					boxed_tys.add(cty)
					extra.append(make_iface_box_drop(module, cty))
					extra.append(make_iface_box_copy(cty, true))
					extra.append(make_iface_box_copy(cty, false))
				}
			} else if op == MOP_CLOSURE {
				has_closure = true

				bv := f.b[i]

				if bv != MIR_NONE and not is_stack_addr_op(f.ops[bv.to_int()]) {
					ety := f.tys[bv.to_int()]

					if not env_tys.contains(ety) {
						env_tys.add(ety)
						extra.append(make_closure_env_drop(module, ety))
						extra.append(make_closure_env_clone(ety))
					}
				}
			}
		}
	}

	if has_closure or module.uses_runtime {
		extra.append(make_fn_slot_drop())
		extra.append(make_closure_env_free())
	}

	module.funcs.extend(extra)
}
