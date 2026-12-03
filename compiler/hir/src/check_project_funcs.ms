// ms: allow_effect std.fs.read

// Registers a project's functions, methods, and extern signatures.
import (
	resolve_type_node from "./check_expr.ms",
	iface_param_modes,
	is_extern_flag,
	is_recv_hold_flag,
	is_recv_move_flag,
	is_recv_var_flag,
	read_fn_param_type_node,
	read_fn_param_var,
	read_fn_ret_node,
	ret_is_borrow from "./check_helpers.ms",
	check_signature_unknowns, mangle_project_fn from "./check_project_defaults.ms",
	Checker from "./check_state.ms",
	HIR_NONE, HirFunc, PURITY_EFFECTFUL, PURITY_TOTAL from "./hir.ms",
	check_type_node_unknowns, report_unknown_type from "./resolve_diag.ms",
	TY_ERROR, enum_idx, is_enum_ty, is_struct_ty, struct_idx from "./types.ms",
	AST_NONE, NK_BLOCK, NK_FN_DECL, NK_INTERFACE_DECL from "@syntax/ast.ms",
	ProjectGraph from "@syntax/graph.ms",
)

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
