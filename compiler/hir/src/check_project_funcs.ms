// Registers a project's functions, methods, and extern signatures.
import (
	resolve_type_node from "./check_expr.ms",
	iface_param_modes,
	is_extern_flag,
	is_recv_hold_flag,
	is_recv_move_flag,
	is_recv_var_flag,
	read_fn_param_default,
	read_fn_param_type_node,
	read_fn_param_var,
	read_fn_ret_node,
	ret_is_borrow from "./check_helpers.ms",
	check_signature_unknowns, mangle_project_fn from "./check_project_defaults.ms",
	extern_decl_span from "./check_project_structs.ms",
	Checker from "./check_state.ms",
	HIR_NONE, HirFunc, HirModule, PURITY_EFFECTFUL, PURITY_TOTAL from "./hir.ms",
	check_type_node_unknowns, report_unknown_type from "./resolve_diag.ms",
	declared_name, type_show from "./type_show.ms",
	TY_BOOL,
	TY_BYTES,
	TY_ERROR,
	TY_INT,
	TY_STRING,
	TY_VOID,
	enum_idx,
	fn_ty_idx,
	is_enum_ty,
	is_fn_ty,
	is_list_ty,
	is_map_ty,
	is_nullable_ty,
	is_numeric_type,
	is_promise_ty,
	is_result_ty,
	is_set_ty,
	is_struct_ty,
	struct_idx,
	type_display from "./types.ms",
	AST_NONE,
	Ast,
	NK_BLOCK,
	NK_EXTERN_TYPE,
	NK_FN_DECL,
	NK_INTERFACE_DECL,
	NK_TYPE_REF from "@syntax/ast.ms",
	ProjectGraph from "@syntax/graph.ms",
	Span from "@syntax/span.ms",
)

EXTERN_CROSSES String := "sized numbers, Bool, String, Bytes, extern types this program declares, and Lists of them"
MAX_CALLBACK_PARAMS Int := 6

fn is_user_extern(cx Checker, graph ProjectGraph, ty UInt32) Bool {
	if not is_struct_ty(ty) { return false }

	sid := struct_idx(ty)
	if (
		sid < 0
		or sid >= cx.struct_decl_nodes.length()
		or sid >= cx.struct_mod_ids.length()
	) {
		return false
	}

	home := cx.struct_mod_ids[sid]
	if home < 0 or home >= graph.modules.length() or graph.modules[home].is_stdlib {
		return false
	}

	decl := cx.struct_decl_nodes[sid]
	if graph.modules[home].ast.tag(decl) != NK_EXTERN_TYPE { return false }

	return (
		cx.hir.structs[sid].type_args.is_empty()
		and graph.modules[home].ast.type_params(decl).is_empty()
	)
}

fn crosses_element(cx Checker, graph ProjectGraph, ty UInt32) Bool {
	return (
		is_numeric_type(ty)
		or ty == TY_BOOL
		or ty == TY_STRING
		or ty == TY_BYTES
		or is_user_extern(cx, graph, ty)
	)
}

fn crosses_native(cx Checker, graph ProjectGraph, ty UInt32) Bool {
	if is_list_ty(ty) { return crosses_element(cx, graph, cx.list_elem(ty)) }
	return crosses_element(cx, graph, ty)
}

fn crosses_callback(cx Checker, graph ProjectGraph, ty UInt32) Bool {
	fi := fn_ty_idx(ty)
	params := cx.hir.fn_sig_params[fi]
	ret := cx.hir.fn_sig_rets[fi]
	result_ok := (
		ret == TY_VOID
		or (
			crosses_element(cx, graph, ret)
			and not is_user_extern(cx, graph, ret)
		)
	)
	if params.length() > MAX_CALLBACK_PARAMS or not result_ok { return false }

	for pty in params {
		if not crosses_element(cx, graph, pty) { return false }
	}
	return true
}

fn reportable_extern_error(cx Checker, err_ty UInt32) Bool {
	if not is_enum_ty(err_ty) { return false }

	eid := enum_idx(err_ty)
	if eid < 0 or eid >= cx.hir.enums.length() { return false }

	en := cx.hir.enums[eid]
	if en.case_names.is_empty() { return false }

	for i in 0..en.flat_field_types.length() {
		fname := if i < en.flat_field_names.length() {
			en.flat_field_names[i].clone()
		} else {
			""
		}
		fty := en.flat_field_types[i]
		is_code := fname == "code" and fty == TY_INT
		is_msg := fname == "message" and fty == TY_STRING
		if not is_code and not is_msg { return false }
	}

	return true
}

fn extern_type_name(hir HirModule, ty UInt32) String {
	if is_nullable_ty(ty) { return "Optional" }
	if is_result_ty(ty) { return "Result" }
	if is_list_ty(ty) { return "List" }
	if is_map_ty(ty) { return "Map" }
	if is_set_ty(ty) { return "Set" }
	if is_promise_ty(ty) { return "Promise" }
	if is_struct_ty(ty) { return declared_name(hir.structs[struct_idx(ty)].name) }
	if is_enum_ty(ty) { return declared_name(hir.enums[enum_idx(ty)].name) }
	if is_fn_ty(ty) { return type_show(hir, ty) }

	return type_display(ty)
}

fn type_param_ref_name(ast Ast, node UInt32, tparam_set Set[String]) String {
	if tparam_set.is_empty() or node == AST_NONE { return "" }
	if ast.tag(node) != NK_TYPE_REF { return "" }

	name_id := ast.lhs(node)
	if name_id == 0 { return "" }

	nm := ast.strings.get(name_id)
	if tparam_set.contains(nm) { return nm.clone() }

	return ""
}

fn check_extern_result(
	var cx Checker,
	graph ProjectGraph,
	move span Span,
	ret_ty UInt32,
) Void {
	if is_result_ty(ret_ty) {
		ok_ty := cx.result_ok(ret_ty)
		err_ty := cx.result_err(ret_ty)

		if ok_ty != TY_VOID and not crosses_native(cx, graph, ok_ty) {
			tname := extern_type_name(cx.hir, ok_ty)
			cx.report(
				span,
				"MS3000",
				f"extern Result value has type {tname}, which cannot cross the native boundary; an extern Result holds {EXTERN_CROSSES}, or Void",
			)
		} else if not reportable_extern_error(cx, err_ty) {
			ename := extern_type_name(cx.hir, err_ty)
			cx.report(
				span,
				"MS3000",
				f"extern error type {ename} must be an alternative whose cases carry nothing, `code Int`, `message String`, or both; the native returns the status 1 + the case index and fills code_out and message_out",
			)
		}

		return
	}

	if ret_ty != TY_VOID and not crosses_native(cx, graph, ret_ty) {
		tname := extern_type_name(cx.hir, ret_ty)
		cx.report(
			span,
			"MS3000",
			f"extern result has type {tname}, which cannot cross the native boundary; an extern returns {EXTERN_CROSSES}, Void, or a Result of one",
		)
	}
}

fn validate_extern_fn(
	var cx Checker,
	graph ProjectGraph,
	mi Int,
	decl UInt32,
	raw_name String,
	ex,
	pcount Int,
	has_recv Bool,
	pnames List[String],
	ptypes List[UInt32],
	pvars List[Bool],
	ret_node,
	ret_ty UInt32,
) Void {
	mod := graph.modules[mi]
	decl_span := extern_decl_span(mod.source, mod.ast.span(decl))
	if raw_name.starts_with("msrt_") or raw_name.starts_with("msstd_") {
		cx.report(
			decl_span.clone(),
			"MS3000",
			f"extern fn {raw_name} names a runtime-internal symbol; msrt_ and msstd_ natives are reserved for bundled standard modules, so call the standard library instead",
		)
	}

	tparams := mod.ast.type_params(decl)
	var tparam_set = Set[String]()
	for tp in tparams {
		tparam_set.add(tp.clone())
	}
	if not tparams.is_empty() {
		cx.report(
			decl_span.clone(),
			"MS3000",
			"an extern fn cannot be generic; declare the concrete types the native symbol takes",
		)
	}

	poff := if has_recv { 1 } else { 0 }

	for i in 0..pcount {
		pn := pnames[poff + i]
		ty := ptypes[poff + i]
		is_var := pvars[poff + i]
		has_def := read_fn_param_default(mod.ast, ex, pcount, i) != AST_NONE
		pstart := mod.ast.fn_param_start(decl, i)
		pspan := Span(decl_span.file, pstart, pstart)
		pt_node := read_fn_param_type_node(mod.ast, ex, pcount, i)
		tp_name := type_param_ref_name(mod.ast, pt_node, tparam_set)

		if is_var {
			cx.report(
				pspan,
				"MS3000",
				f"extern parameter {pn} cannot be var; a native borrows its arguments",
			)
		} else if has_def and not is_nullable_ty(ty) {
			cx.report(
				pspan,
				"MS3000",
				f"extern parameter {pn} cannot have a default; the native symbol takes every argument",
			)
		} else if ty != TY_ERROR and is_fn_ty(ty) {
			if not crosses_callback(cx, graph, ty) {
				shown := type_show(cx.hir, ty)
				cx.report(
					pspan,
					"MS3000",
					f"extern parameter {pn} has type {shown}, which cannot cross the native boundary; a function an extern takes has at most {MAX_CALLBACK_PARAMS} parameters of sized numbers, Bool, String, Bytes or extern types this program declares, and returns a number, Bool, String, Bytes or Void",
				)
			}
		} else if not tp_name.is_empty() {
			cx.report(
				pspan,
				"MS3000",
				f"extern parameter {pn} has type {tp_name}, which cannot cross the native boundary; an extern takes sized numbers, Bool, String, Bytes, extern types this program declares, Lists of them, and functions of them",
			)
		} else if (
			ty != TY_ERROR
			and not cx.has_error_ty(ty)
			and not crosses_native(cx, graph, ty)
		) {
			tname := extern_type_name(cx.hir, ty)
			cx.report(
				pspan,
				"MS3000",
				f"extern parameter {pn} has type {tname}, which cannot cross the native boundary; an extern takes sized numbers, Bool, String, Bytes, extern types this program declares, Lists of them, and functions of them",
			)
		}
	}

	if ret_node != AST_NONE {
		rstart := mod.ast.span(ret_node).start
		rspan := Span(decl_span.file, rstart, rstart)
		ret_tp := type_param_ref_name(mod.ast, ret_node, tparam_set)

		if not ret_tp.is_empty() {
			cx.report(
				rspan,
				"MS3000",
				f"extern result has type {ret_tp}, which cannot cross the native boundary; an extern returns {EXTERN_CROSSES}, Void, or a Result of one",
			)
		} else if ret_ty != TY_ERROR and not cx.has_error_ty(ret_ty) {
			check_extern_result(cx, graph, rspan, ret_ty)
		}
	}
}

export fn register_project_funcs(
	var cx Checker,
	graph ProjectGraph,
	mod_structs,
	mod_enums List[Map[String, UInt32]],
	var mod_fns List[Map[String, UInt32]],
) Void {
	for mid_u in graph.topo_order {
		mi := mid_u.to_int()
		mod := graph.modules[mi]
		cx.scope_mod = mi

		for decl in mod.ast.decls {
			if mod.ast.tag(decl) == NK_INTERFACE_DECL {
				iname := mod.ast.strings.get(mod.ast.lhs(decl)).clone()
				iex := mod.ast.rhs(decl).to_int()
				mc := mod.ast.extra[iex + 1].to_int()
				rty := cx.resolve_type(iname)

				for m_i in 0..mc {
					mdecl := mod.ast.extra[iex + 2 + m_i]
					if mod.ast.tag(mdecl) != NK_FN_DECL { continue }

					// A generic interface or method names type parameters that are
					// not types of the module.
					names_unknowns := (
						not mod.is_stdlib
						and mod.ast.type_params(decl).is_empty()
						and mod.ast.type_params(
							mdecl
						).is_empty()
					)
					mname := mod.ast.strings.get(mod.ast.lhs(mdecl)).clone()
					mex := mod.ast.rhs(mdecl).to_int()
					mret_name := mod.ast.strings.get(mod.ast.extra[mex]).clone()
					mpcount := mod.ast.extra[mex + 2].to_int()
					var mpnames = List[String]()
					var mptypes = List[UInt32]()
					var mpvars = List[Bool]()
					var mpdefs = List[UInt32]()
					mpnames.append("self")
					mptypes.append(rty)
					mpvars.append(false)
					mpdefs.append(HIR_NONE)

					for pi in 0..mpcount {
						pn := mod.ast.strings.get(
							mod.ast.extra[mex + 3 + pi * 2]
						).clone()
						pt_name := mod.ast.strings.get(
							mod.ast.extra[mex + 4 + pi * 2]
						).clone()
						pt_node := read_fn_param_type_node(mod.ast, mex, mpcount, pi)
						pt := if pt_node != AST_NONE {
							resolve_type_node(cx, mod.ast, pt_node)
						} else {
							cx.resolve_type(pt_name)
						}
						if pt_node != AST_NONE and names_unknowns {
							check_type_node_unknowns(cx, mod.ast, pt_node)
						}
						mpnames.append(pn)
						mptypes.append(pt)
						mpvars.append(read_fn_param_var(mod.ast, mex, mpcount, pi))
						mpdefs.append(HIR_NONE)
					}

					mret_node := read_fn_ret_node(mod.ast, mex, mpcount)
					if mret_node != AST_NONE and names_unknowns {
						check_type_node_unknowns(cx, mod.ast, mret_node)
					}

					mret_ty := if mret_node != AST_NONE {
						resolve_type_node(cx, mod.ast, mret_node)
					} else {
						cx.resolve_type(mret_name)
					}
					mmangled := f"m{mi}__{iname}__{mname}"
					mid_fn := cx.hir.funcs.length().to_uint32() or 0
					cx.method_fns[mmangled.clone()] = mid_fn
					cx.hir.structs[struct_idx(rty)].iface_methods.append(mid_fn)
					cx.body_nodes.append(AST_NONE)
					cx.body_mod_ids.append(mi)
					cx.fn_decl_nodes.append(mdecl)
					cx.fn_substs.append(Map[String, UInt32]())
					cx.hir.funcs.append(
						HirFunc(
							id: mid_fn,
							name: mmangled,
							exported: true,
							is_extern: true,
							purity: PURITY_EFFECTFUL,
							param_names: mpnames,
							param_types: mptypes,
							ret_type: mret_ty,
							ret_borrow: ret_is_borrow(
								mod.ast,
								mex,
								mpcount,
							),
							local_names: [],
							local_types: [],
							local_mut: [],
							body: HIR_NONE,
							span: mod.ast.span(
								mdecl
							).clone(),
							param_is_var: mpvars,
							param_modes: iface_param_modes(
								mod.ast,
								mdecl,
								mpcount,
							),
							param_defaults: mpdefs,
						)
					)
				}

				continue
			}

			if mod.ast.tag(
				decl
			) != NK_FN_DECL { continue }

			raw_name := mod.ast.strings.get(mod.ast.lhs(decl)).clone()
			ex := mod.ast.rhs(decl).to_int()
			ret_name := mod.ast.strings.get(mod.ast.extra[ex]).clone()
			flags := mod.ast.extra[ex + 1]
			pcount := mod.ast.extra[ex + 2].to_int()
			body_node := mod.ast.extra[ex + 3 + pcount * 2]
			recv_var := is_recv_var_flag(flags)
			recv_idx := ex + 3 + pcount * 2 + 1
			recv_id := if recv_idx < mod.ast.extra.length() {
				mod.ast.extra[recv_idx]
			} else {
				0
			}
			recv_name := if recv_id != 0 {
				mod.ast.strings.get(recv_id).clone()
			} else {
				""
			}

			// A stdlib stub (`fn panic(...) Never { ... }`,
			// `fn List[T].fill(...) { ... }`) of something the runtime has under
			// `msrt_` or `msstd_` followed by
			// `<name>` or `<receiver>_<method>` is that native.
			recv_base := recv_name.slice(
				0,
				recv_name.index_of("[") or recv_name.length(),
			)
			stem := if recv_id == 0 { raw_name.clone() } else { f"{recv_base.lower()}_{raw_name}" }
			native_sym := if cx.has_native(
				f"msrt_{stem}"
			) { f"msrt_{stem}" } else { f"msstd_{stem}" }
			is_native_stub := (
				mod.is_stdlib
				and not is_extern_flag(flags)
				and mod.ast.tag(body_node) == NK_BLOCK
				and mod.ast.rhs(body_node) == 0
				and cx.has_native(native_sym)
			)
			is_ext := is_extern_flag(flags) or is_native_stub
			var pnames = List[String]()
			var ptypes = List[UInt32]()
			var pvars = List[Bool]()
			var pmodes = List[UInt32]()
			var pdefs = List[UInt32]()
			is_gen_fn := not mod.ast.type_params(decl).is_empty()

			if recv_id != 0 {
				rty := cx.resolve_type(recv_name)

				if not mod.is_stdlib and rty != TY_ERROR {
					var home = -1

					if is_struct_ty(rty) {
						sid := struct_idx(rty)
						if sid >= 0 and sid < cx.struct_mod_ids.length() {
							home = cx.struct_mod_ids[sid]
						}
					} else if is_enum_ty(rty) {
						eid := enum_idx(rty).to_uint32() or 0
						home = cx.enum_mod_ids.get(eid) or -1
					}

					if home >= 0 and home != mi {
						cx.report(
							mod.ast.span(decl).clone(),
							"MS3000",
							f"inherent methods belong in the module that declares {recv_name}; to add operations to another module's type, write a free function or a wrapper type",
						)
					}
				}

				pnames.append("self")
				ptypes.append(rty)
				cx.type_subst["Self"] = ptypes[0]
				pvars.append(recv_var)
				pmodes.append(
					if is_recv_move_flag(flags) {
						1
					} else if is_recv_hold_flag(flags) {
						2
					} else {
						0
					}
				)
				pdefs.append(HIR_NONE)
			}

			for i in 0..pcount {
				pn := mod.ast.strings.get(mod.ast.extra[ex + 3 + i * 2]).clone()
				pt_name := mod.ast.strings.get(mod.ast.extra[ex + 4 + i * 2]).clone()
				pt_node := read_fn_param_type_node(mod.ast, ex, pcount, i)
				pt := if pt_node != AST_NONE {
					resolve_type_node(cx, mod.ast, pt_node)
				} else {
					cx.resolve_type(pt_name)
				}

				if not mod.is_stdlib {
					if pt_node != AST_NONE {
						check_signature_unknowns(cx, mod, decl, pt_node)
					} else if (
						pt == TY_ERROR
						and not pt_name.is_empty()
						and not is_gen_fn
					) {
						report_unknown_type(cx, mod.ast.span(decl).clone(), pt_name)
					}
				}

				pnames.append(pn)
				ptypes.append(pt)
				pvars.append(read_fn_param_var(mod.ast, ex, pcount, i))
				pmodes.append(mod.ast.fn_param_mode(decl, i))
				pdefs.append(HIR_NONE)
			}

			mangled := mangle_project_fn(cx, mi, raw_name, is_ext, recv_name)
			fn_name := if is_native_stub { native_sym.clone() } else { mangled.clone() }
			ret_node := read_fn_ret_node(mod.ast, ex, pcount)
			ret_ty := if ret_node != AST_NONE {
				resolve_type_node(cx, mod.ast, ret_node)
			} else {
				cx.resolve_type(ret_name)
			}

			if not mod.is_stdlib {
				if ret_node != AST_NONE {
					check_signature_unknowns(cx, mod, decl, ret_node)
				} else if (
					ret_ty == TY_ERROR
					and not ret_name.is_empty()
					and not is_gen_fn
				) {
					report_unknown_type(cx, mod.ast.span(decl).clone(), ret_name)
				}

				if is_extern_flag(flags) {
					validate_extern_fn(
						cx,
						graph,
						mi,
						decl,
						raw_name,
						ex,
						pcount,
						recv_id != 0,
						pnames,
						ptypes,
						pvars,
						ret_node,
						ret_ty,
					)
				}
			}

			id := cx.hir.funcs.length().to_uint32() or 0

			if recv_id != 0 {
				cx.method_fns[mangled.clone()] = id
			} else {
				mod_fns[mi][raw_name] = id
			}

			cx.body_nodes.append(body_node)
			cx.body_mod_ids.append(mi)
			cx.fn_decl_nodes.append(decl)
			cx.fn_substs.append(cx.type_subst.clone())
			cx.type_subst = Map[String, UInt32]()
			cx.hir.funcs.append(
				HirFunc(
					id: id,
					name: fn_name,
					exported: (flags % 2) == 1,
					is_extern: is_ext,
					purity: if is_ext { PURITY_EFFECTFUL } else { PURITY_TOTAL },
					param_names: pnames,
					param_types: ptypes,
					ret_type: ret_ty,
					ret_borrow: ret_is_borrow(mod.ast, ex, pcount),
					local_names: [],
					local_types: [],
					local_mut: [],
					body: HIR_NONE,
					span: mod.ast.span(decl).clone(),
					param_is_var: pvars,
					param_modes: pmodes,
					param_defaults: pdefs,
				)
			)
		}
	}
}
// The functions module `mi` names: its own and the ones it imports, by the name it
// uses.
