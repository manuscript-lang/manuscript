// Synthesizes MIR drop and copy helper functions for interface slots, interface boxes,
// closure slots, and capturing closure environments. Because these helpers are regular
// `MirFunc`s, both the LLVM and Cranelift backends compile them with identical ABI and
// resource-closing semantics.
import (
	MIR_NONE,
	MIR_TY_ENUM_BASE,
	MIR_TY_INT,
	MIR_TY_STRUCT_BASE,
	MIR_TY_VOID,
	MOP_BOX_COPY_DEEP,
	MOP_BOX_COPY_SHALLOW,
	MOP_BOX_FREE,
	MOP_CALL,
	MOP_CLOSURE,
	MOP_CLOSURE_SLOT_DROP,
	MOP_DROP,
	MOP_ENV_PAYLOAD,
	MOP_FIELD_ADDR,
	MOP_FIELD_GET,
	MOP_IFACE_BOX,
	MOP_IFACE_SLOT_COPY,
	MOP_IFACE_SLOT_DROP,
	MOP_LIST_ELEM_ADDR,
	MOP_LOCAL_ADDR,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MOP_MAP_ELEM_ADDR,
	MOP_RET,
	MirFunc,
	MirModule,
	mir_func_new from "./mir.ms",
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

	bb := f.new_block()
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
		emit_drop_unclosed(module, f, bb, cty, val, sp.clone())
	}

	p := f.emit(bb, MOP_LOCAL_ADDR, cty, 0, 0, sp.clone())
	_fr := f.emit(bb, MOP_BOX_FREE, MIR_TY_VOID, p, 0, sp.clone())
	f.terminate(bb, MOP_RET, MIR_NONE, 0, sp)
	return f
}

// Drops owned fields of `val` that were not already closed/moved by a direct or
// synthesized `__struct_close_{sid}` call.
fn emit_drop_unclosed(
	module MirModule,
	var f MirFunc,
	bb,
	ty,
	val UInt32,
	move sp Span,
) Void {
	if ty >= MIR_TY_STRUCT_BASE and ty < MIR_TY_ENUM_BASE {
		si := (ty - MIR_TY_STRUCT_BASE).to_int()
		st := module.structs[si]
		if st.close_moves_self { return }

		has_closed := not st.close_fn.is_empty() or st.field_closed.any(c => c)

		if has_closed {
			for fi in 0..st.field_types.length() {
				if struct_field_unowned(st, fi) { continue }

				ft := st.field_types[fi]
				if not type_needs_drop(module, ft) { continue }

				if fi < st.field_closed.length() and st.field_closed[fi] {
					if ft >= MIR_TY_STRUCT_BASE and ft < MIR_TY_ENUM_BASE {
						fv := f.emit(
							bb,
							MOP_FIELD_GET,
							ft,
							val,
							fi.to_uint32() or 0,
							sp.clone(),
						)
						emit_drop_unclosed(module, f, bb, ft, fv, sp.clone())
					}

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
				floc := f.add_local(ft)
				_s := f.emit(bb, MOP_LOCAL_STORE, MIR_TY_VOID, floc, fv, sp.clone())
				_dr := f.emit(bb, MOP_DROP, ft, floc, MIR_NONE, sp.clone())
			}

			return
		}
	}

	if type_needs_drop(module, ty) {
		loc := f.add_local(ty)
		_s := f.emit(bb, MOP_LOCAL_STORE, MIR_TY_VOID, loc, val, sp.clone())
		_dr := f.emit(bb, MOP_DROP, ty, loc, MIR_NONE, sp)
	}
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

fn make_closure_env_drop(module MirModule, env_ty UInt32) MirFunc {
	sp := span_none()
	var f = mir_func_new(f"__env_drop_{env_ty}", true, 1, [MIR_TY_INT], MIR_TY_VOID)
	f.param_is_var = [true]

	bb := f.new_block()
	obj := f.emit(bb, MOP_LOCAL_ADDR, MIR_TY_INT, 0, 0, sp.clone())
	env_val := f.emit(bb, MOP_ENV_PAYLOAD, env_ty, obj, 0, sp.clone())

	if env_ty >= MIR_TY_STRUCT_BASE and env_ty < MIR_TY_ENUM_BASE {
		si := (env_ty - MIR_TY_STRUCT_BASE).to_int()
		st := module.structs[si]

		if not st.close_fn.is_empty() {
			cfid := find_func_id(module, st.close_fn)

			if cfid >= 0 {
				cf := module.funcs[cfid]
				ex := f.push_extra(1)
				_a := f.push_extra(env_val)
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
			}
		}

		if not st.close_moves_self {
			emit_drop_unclosed(module, f, bb, env_ty, env_val, sp.clone())
		}
	} else if type_needs_drop(module, env_ty) {
		emit_drop_unclosed(module, f, bb, env_ty, env_val, sp.clone())
	}

	_fr := f.emit(bb, MOP_BOX_FREE, MIR_TY_VOID, obj, 0, sp.clone())
	f.terminate(bb, MOP_RET, MIR_NONE, 0, sp)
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
