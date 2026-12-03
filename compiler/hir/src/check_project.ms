// ms: allow_effect std.fs.read

// Multi-module project and on-demand stdlib type checker (ProjectGraph -> HirModule).
import (
	register_module_aliases, resolved_alias from "./check_alias.ms",
	eval_const_int from "./check_const.ms",
	check_constants from "./check_constants.ms",
	check_alias_decl,
	check_block,
	check_expr,
	check_expr_expected,
	fn_value,
	populate_enum_cases,
	report_unfixed_cases,
	resolve_type_node from "./check_expr.ms",
	check_hir_fallthrough from "./check_fallthrough.ms",
	report_finite_types from "./check_finite.ms",
	specialise_unused_generics from "./check_generic.ms",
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
	Checker,
	ConstDeclRef,
	MethodDeclRef,
	ModuleScope,
	checker_new from "./check_state.ms",
	coerce_expr from "./check_types.ms",
	HIR_NONE,
	HK_BLOCK,
	HK_BOOL_LIT,
	HK_CALL,
	HK_CLOSURE,
	HK_EXPR_STMT,
	HK_INT_LIT,
	HK_LIST_LIT,
	HK_LIST_NEW,
	HK_LOCAL_GET,
	HK_MAP_NEW,
	HK_NULL,
	HK_RETURN,
	HK_STRUCT_INIT,
	HK_STR_LIT,
	HirDeclType,
	HirEnum,
	HirFunc,
	HirModule,
	HirStruct,
	PURITY_EFFECTFUL,
	PURITY_TOTAL from "./hir.ms",
	attach_message_fixes from "./message_fixes.ms",
	order_diagnostics from "./order.ms",
	check_module_imports,
	check_type_node_unknowns,
	is_intrinsic_name,
	is_prelude_constructor_name,
	is_prelude_type_name,
	report_constructor_reuse,
	report_intrinsic_reuse,
	report_prelude_reuse,
	report_unknown_type from "./resolve_diag.ms",
	type_show from "./type_show.ms",
	TY_BOOL,
	TY_ERROR,
	TY_INT,
	TY_STRING,
	TY_STRUCT_BASE,
	TY_VOID,
	enum_idx,
	is_enum_ty,
	is_int_type,
	is_list_ty,
	is_map_ty,
	is_nullable_ty,
	is_struct_ty,
	struct_idx from "./types.ms",
	native_data_types,
	native_intrinsic_types,
	native_repr_words,
	native_reprs from "@natives/native_sigs.ms",
	AST_NONE,
	Ast,
	NK_BLOCK,
	NK_CONST_DECL,
	NK_ENUM_DECL,
	NK_EXTERN_TYPE,
	NK_FN_DECL,
	NK_INTERFACE_DECL,
	NK_TEST_DECL,
	NK_TYPE_ALIAS,
	NK_TYPE_DECL,
	NK_TYPE_REF from "@syntax/ast.ms",
	Module, ProjectGraph from "@syntax/graph.ms",
	Span, span_none from "@syntax/span.ms",
)

fn load_import_structs(
	graph ProjectGraph,
	mi Int,
	mod_structs List[Map[String, UInt32]],
) Map[String, UInt32] {
	var out = mod_structs[mi].clone()
	mod := graph.modules[mi]

	for imp in mod.ast.imports() {
		dep := mod.spec_to_dep.get(imp.path)
		if dep == null { continue }

		sid := mod_structs[dep.to_int()].get(imp.orig)
		if sid != null { out[imp.alias.clone()] = sid }
	}

	return out
}

fn register_project_structs(
	var cx Checker,
	graph ProjectGraph,
	var mod_structs,
	mod_enums List[Map[String, UInt32]],
	var mod_consts List[Map[String, Int]],
	var mod_const_types List[Map[String, UInt32]],
	var mod_const_exprs List[Map[String, ConstDeclRef]],
) Void {
	reprs := native_reprs()
	repr_words := native_repr_words()
	data_types := native_data_types()
	intrinsic_types := native_intrinsic_types()
	var intrinsic_type_set = Map[String, Bool]()
	for e in intrinsic_types.entries() {
		intrinsic_type_set[e.value.clone()] = true
	}

	for mid_u in graph.topo_order {
		mi := mid_u.to_int()
		ast := graph.modules[mi].ast
		is_std := graph.modules[mi].is_stdlib
		cx.hir.diags.append_all(ast.diags.clone())
		check_constants(cx, ast)

		for decl in ast.decls {
			tag := ast.tag(decl)

			if tag == NK_CONST_DECL {
				cname := ast.strings.get(ast.lhs(decl)).clone()
				ex := ast.rhs(decl).to_int()
				val := eval_const_int(ast, ast.extra[ex + 2])

				if val != null {
					mod_consts[mi][cname.clone()] = val

					cty := resolve_type_node(cx, ast, ast.extra[ex + 1])
					mod_const_types[mi][cname] = (
						if cty != TY_ERROR { cty } else { TY_INT }
					)
				} else {
					mod_const_exprs[mi][cname] = ConstDeclRef(
						mod_id: mi,
						expr_node: ast.extra[ex + 2],
						ty_node: ast.extra[ex + 1],
					)
				}
			} else if (
				tag == NK_TYPE_DECL
				or tag == NK_INTERFACE_DECL
				or tag == NK_EXTERN_TYPE
			) {
				sname := ast.strings.get(ast.lhs(decl)).clone()
				mangled := f"m{mi}__{sname}"
				sid := cx.hir.structs.length().to_uint32() or 0
				mod_structs[mi][sname.clone()] = sid
				cx.hir.structs.append(
					HirStruct(
						sid,
						mangled,
						[],
						[],
						is_iface: tag == NK_INTERFACE_DECL,
						is_data: is_std and data_types.contains(
							sname
						),
					)
				)

				if tag == NK_EXTERN_TYPE {
					words := repr_words.get(sname)

					// An extern type with no `ms-repr` line is a runtime object handle:
					// one word the runtime owns, passed to it by value.
					if words == null or (words == 1 and reprs.get(sname) == "value") {
						// One word the runtime owns, passed to it by value.
						cx.hir.structs[sid.to_int()].field_names = ["word"]
						cx.hir.structs[sid.to_int()].field_types = [TY_INT]
						cx.hir.structs[sid.to_int()].is_word = true
					} else if words != null and words > 0 {
						var fnames = List[String]()
						var ftypes = List[UInt32]()

						for wi in 0..words {
							fnames.append(f"w{wi}")
							ftypes.append(TY_INT)
						}

						cx.hir.structs[sid.to_int()].field_names = fnames
						cx.hir.structs[sid.to_int()].field_types = ftypes
					}
				}

				if is_std and intrinsic_type_set.contains(sname) {
					cx.intrinsic_type_ids[sname.clone()] = TY_STRUCT_BASE + sid
				}
				cx.struct_decl_nodes.append(decl)
				cx.struct_mod_ids.append(mi)
				cx.struct_method_decls.append([])
				if (
					graph.modules[mi].is_stdlib
					and sname == "Error"
					and cx.hir.error_struct_ty == TY_ERROR
				) {
					cx.hir.error_struct_ty = TY_STRUCT_BASE + sid
				}
				if tag == NK_INTERFACE_DECL { cx.iface_types[TY_STRUCT_BASE + sid] = true }
			} else if tag == NK_ENUM_DECL {
				ename := ast.strings.get(ast.lhs(decl)).clone()
				mangled := f"m{mi}__{ename}"
				eid := cx.hir.enums.length().to_uint32() or 0
				mod_enums[mi][ename.clone()] = eid
				cx.enum_decl_nodes[eid] = decl
				cx.enum_mod_ids[eid] = mi
				cx.hir.enums.append(
					HirEnum(
						eid,
						mangled,
						[],
						[],
						[],
						[],
						is_data: is_std and data_types.contains(
							ename
						),
					)
				)
			}
		}
	}

	mod_aliases := (0..graph.modules.length()).map(
		mi => register_module_aliases(cx, mi, graph.modules[mi].ast)
	)
	cx.scopes = []
	for mi in 0..graph.modules.length() {
		cx.scopes.append(
			module_scope(
				cx.hir.error_struct_ty,
				graph,
				mi,
				mod_structs,
				mod_enums,
				mod_consts,
				mod_const_types,
				mod_const_exprs,
				mod_aliases,
			)
		)
	}
	report_finite_types(cx, graph.modules.map(m => not m.is_stdlib))

	for mid_u in graph.topo_order {
		mi := mid_u.to_int()
		mod := graph.modules[mi]
		si := cx.scopes[mi].structs

		for decl in mod.ast.decls {
			if mod.ast.tag(
				decl
			) != NK_FN_DECL { continue }

			ex := mod.ast.rhs(decl).to_int()
			pcount := mod.ast.extra[ex + 2].to_int()
			recv_idx := ex + 3 + pcount * 2 + 1
			if recv_idx >= mod.ast.extra.length() or mod.ast.extra[recv_idx] == 0 {
				continue
			}

			rname := mod.ast.strings.get(mod.ast.extra[recv_idx]).clone()
			rsid := si.get(rname)
			if rsid != null {
				cx.struct_method_decls[rsid.to_int()].append(MethodDeclRef(mi, decl))
			}
		}
	}

	for mid_u in graph.topo_order {
		mi := mid_u.to_int()
		mod := graph.modules[mi]
		cx.scope_mod = mi

		for decl in mod.ast.decls {
			tag := mod.ast.tag(decl)

			if tag == NK_ENUM_DECL {
				ename := mod.ast.strings.get(mod.ast.lhs(decl)).clone()
				eid := mod_enums[mi].get(ename) or 0
				populate_enum_cases(cx, mod.ast, decl, eid)
				continue
			}

			if tag == NK_TYPE_ALIAS {
				aid := mod_aliases[mi].get(mod.ast.strings.get(mod.ast.lhs(decl)))

				if aid != null {
					if not mod.is_stdlib and mod.ast.type_params(decl).is_empty() {
						check_type_node_unknowns(cx, mod.ast, mod.ast.rhs(decl))
					}
					check_alias_decl(cx, aid)
				}

				continue
			}

			if tag != NK_TYPE_DECL { continue }

			sname := mod.ast.strings.get(mod.ast.lhs(decl)).clone()
			is_gen := not mod.ast.type_params(decl).is_empty()
			sid := mod_structs[mi].get(sname) or 0
			ex := mod.ast.rhs(decl).to_int()
			fc := mod.ast.extra[ex + 1].to_int()
			var fnames = List[String]()
			var ftypes = List[UInt32]()
			var fdefs = List[UInt32]()
			var fborrows = List[Bool]()
			var fi = 0

			while fi < fc {
				fnames.append(
					mod.ast.strings.get(
						mod.ast.extra[ex + 2 + fi * 3]
					).clone()
				)

				ft_node := mod.ast.extra[ex + 2 + fi * 3 + 1]
				ft := if ft_node != AST_NONE {
					resolve_type_node(cx, mod.ast, ft_node)
				} else {
					TY_INT
				}
				if not mod.is_stdlib and not is_gen and ft_node != AST_NONE {
					check_type_node_unknowns(cx, mod.ast, ft_node)
				}
				ftypes.append(ft)
				fborrows.append(
					ft_node != AST_NONE and mod.ast.tag(
						ft_node
					) == NK_TYPE_REF and mod.ast.extra[
						mod.ast.rhs(ft_node).to_int()
					] % 2 == 1
				)
				fdefs.append(HIR_NONE)
				fi += 1
			}

			cx.hir.structs[sid.to_int()].field_names = fnames
			cx.hir.structs[sid.to_int()].field_types = ftypes
			cx.hir.structs[sid.to_int()].field_defaults = fdefs
			cx.hir.structs[sid.to_int()].field_borrows = fborrows
		}
	}
}

fn check_default_val(
	var cx Checker,
	mod_is_stdlib Bool,
	ast Ast,
	def_node,
	target_ty UInt32,
	move span Span,
) UInt32 {
	if def_node == AST_NONE { return HIR_NONE }

	if not mod_is_stdlib {
		val := coerce_expr(
			cx,
			check_expr_expected(cx, ast, def_node, target_ty),
			target_ty,
			span.clone(),
		)
		vty := cx.hir.ty(val)
		if (
			not cx.has_error_ty(vty)
			and not cx.has_error_ty(target_ty)
			and vty != target_ty
			and not cx.iface_types.contains(target_ty)
		) {
			cx.report(
				ast.span(def_node).clone(),
				"MS3001",
				f"expected {type_show(cx.hir, target_ty)}, found {type_show(cx.hir, vty)}",
			)
		}
		return val
	}

	d0 := cx.hir.diags.length()
	val := coerce_expr(cx, check_expr(cx, ast, def_node), target_ty, span.clone())
	if cx.hir.diags.length() == d0 and val != HIR_NONE and cx.hir.ty(val) != TY_ERROR {
		return val
	}

	while cx.hir.diags.length() > d0 {
		void cx.hir.diags.pop()
	}
	return synth_default_for_ty(cx, target_ty, span)
}

fn mangle_project_fn(
	cx Checker,
	mi Int,
	raw_name String,
	is_ext Bool,
	recv_name String,
) String {
	if not recv_name.is_empty() {
		rty := cx.resolve_type(recv_name)

		// The prelude declares `List`, `Map` and `Set` as extern types, but a value of
		// one is the built-in collection: its methods are found by the plain name.
		builtin := recv_name == "List" or recv_name == "Map" or recv_name == "Set"
		sname := if builtin {
			recv_name.clone()
		} else if is_struct_ty(rty) {
			cx.hir.structs[struct_idx(rty)].name.clone()
		} else if is_enum_ty(rty) {
			cx.hir.enums[enum_idx(rty)].name.clone()
		} else {
			recv_name.clone()
		}
		return f"{sname}__{raw_name}"
	}

	if raw_name == "main" or is_ext { return raw_name.clone() }

	return f"m{mi}__{raw_name}"
}

fn synth_default_for_ty(var cx Checker, ty UInt32, move span Span) UInt32 {
	if is_nullable_ty(ty) {
		return cx.hir.add_node(HK_NULL, ty, 0, 0, span)
	}

	if ty == TY_STRING {
		sid := cx.hir.strings.intern("")
		return cx.hir.add_node(HK_STR_LIT, TY_STRING, sid, 0, span)
	}

	if ty == TY_BOOL {
		return cx.hir.add_node(HK_BOOL_LIT, TY_BOOL, 0, 0, span)
	}

	if is_int_type(ty) {
		idx := cx.hir.add_int(0)
		return cx.hir.add_node(HK_INT_LIT, ty, idx, 0, span)
	}

	if is_list_ty(ty) {
		return cx.hir.add_node(HK_LIST_NEW, ty, 0, 0, span)
	}
	if is_map_ty(ty) {
		return cx.hir.add_node(HK_MAP_NEW, ty, 0, 0, span)
	}

	if is_struct_ty(ty) {
		si := struct_idx(ty)
		ftys := cx.hir.structs[si].field_types.clone()
		fvals := ftys.map(fty => synth_default_for_ty(cx, fty, span.clone()))
		hex := cx.hir.push_extra(fvals.length().to_uint32() or 0)
		for fv in fvals {
			_p := cx.hir.push_extra(fv)
		}
		return cx.hir.add_node(HK_STRUCT_INIT, ty, si.to_uint32() or 0, hex, span)
	}

	idx := cx.hir.add_int(0)
	return cx.hir.add_node(HK_INT_LIT, ty, idx, 0, span)
}

// Reports the unknown types of a signature node of `decl`; the type parameters of a
// generic are known names there.
fn check_signature_unknowns(var cx Checker, mod Module, decl, node UInt32) Void {
	saved := cx.type_subst.clone()
	for tp in mod.ast.type_params(decl) {
		cx.type_subst[tp.clone()] = TY_ERROR
	}
	check_type_node_unknowns(cx, mod.ast, node)
	cx.type_subst = saved
}

fn register_project_funcs(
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
				pnames.append("self")
				ptypes.append(cx.resolve_type(recv_name))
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
fn module_fn_scope(
	graph ProjectGraph,
	mi Int,
	mod_fns List[Map[String, UInt32]],
) Map[String, UInt32] {
	var out = mod_fns[mi].clone()

	for imp in graph.modules[mi].ast.imports() {
		dep := graph.modules[mi].spec_to_dep.get(imp.path)
		if dep == null { continue }

		fid := mod_fns[dep.to_int()].get(imp.orig)
		if fid != null { out[imp.alias.clone()] = fid }
	}

	return out
}

// The scope of module `mi`, but for its functions, which are not registered yet: its
// own structs, enums and constants, and the ones it imports under the names it gives
// them. Every module has a scope, built once; checking a module only picks its scope.
fn module_scope(
	error_ty UInt32,
	graph ProjectGraph,
	mi Int,
	mod_structs,
	mod_enums List[Map[String, UInt32]],
	mod_consts List[Map[String, Int]],
	mod_const_types List[Map[String, UInt32]],
	mod_const_exprs List[Map[String, ConstDeclRef]],
	mod_aliases List[Map[String, UInt32]],
) ModuleScope {
	mod := graph.modules[mi]
	var scope = ModuleScope(
		structs: load_import_structs(graph, mi, mod_structs),
		enums: load_import_structs(graph, mi, mod_enums),
		consts: mod_consts[mi].clone(),
		const_types: mod_const_types[mi].clone(),
		const_exprs: mod_const_exprs[mi].clone(),
		aliases: load_import_structs(graph, mi, mod_aliases),
	)
	if error_ty != TY_ERROR and scope.structs.get("Error") == null {
		scope.structs["Error"] = error_ty - TY_STRUCT_BASE
	}

	for imp in mod.ast.imports() {
		dep := mod.spec_to_dep.get(imp.path)
		if dep == null { continue }

		di := dep.to_int()
		cv := mod_consts[di].get(imp.orig)

		if cv != null {
			scope.consts[imp.alias.clone()] = cv

			ct := mod_const_types[di].get(imp.orig)
			if ct != null { scope.const_types[imp.alias.clone()] = ct }
		}

		ce := mod_const_exprs[di].get(imp.orig)
		if ce != null { scope.const_exprs[imp.alias.clone()] = ce.clone() }
	}

	return scope
}

// Records the checked type of each constant `mod` declares: the one written, else the
// type of its value, and the target of each alias without parameters. Checking a value
// again adds nothing the program uses, so the diagnostics it repeats are dropped.
fn record_decl_types(var cx Checker, mod Module, known Map[String, UInt32]) Void {
	ast := mod.ast
	diags := cx.hir.diags.length()
	cx.locals.clear()
	cx.local_names.clear()
	cx.local_types.clear()
	cx.local_mut.clear()
	cx.local_temp.clear()
	cx.narrowed.clear()
	cx.scope_locals.clear()
	cx.moved_locals.clear()

	for decl in ast.decls {
		if ast.tag(decl) == NK_TYPE_ALIAS {
			name := ast.strings.get(ast.lhs(decl)).clone()
			aid := cx.scopes[mod.id.to_int()].aliases.get(name)
			if aid == null { continue }

			target := resolved_alias(cx, aid)
			if target != null {
				cx.hir.alias_types.append(HirDeclType(mod.id, name, target))
			}
			continue
		}

		if ast.tag(decl) != NK_CONST_DECL { continue }

		name := ast.strings.get(ast.lhs(decl)).clone()
		ex := ast.rhs(decl).to_int()
		var ty = known.get(name) or TY_ERROR
		if ty == TY_ERROR and ast.extra[ex + 1] != AST_NONE {
			ty = resolve_type_node(cx, ast, ast.extra[ex + 1])
		}

		if ty == TY_ERROR {
			value := check_expr(cx, ast, ast.extra[ex + 2])
			ty = cx.hir.ty(value)
		}

		cx.hir.const_types.append(HirDeclType(mod.id, name, ty))
	}

	while cx.hir.diags.length() > diags {
		void cx.hir.diags.pop()
	}
}

// A type parameter's bound names an interface: not a type parameter of the same
// declaration, a record, or a built-in. Unknown names are reported where types are.
fn check_bounds(var cx Checker, mod Module) Void {
	for decl in mod.ast.decls {
		tag := mod.ast.tag(decl)
		if tag != NK_FN_DECL and tag != NK_TYPE_DECL { continue }

		names := mod.ast.type_params(decl)
		if names.is_empty() { continue }

		saved := cx.type_subst.clone()
		for name in names {
			cx.type_subst[name.clone()] = TY_ERROR
		}

		for info in mod.ast.type_param_info(decl) {
			for bound in info.bounds {
				if mod.ast.tag(
					bound
				) != NK_TYPE_REF { continue }

				name := mod.ast.strings.get(mod.ast.lhs(bound)).clone()
				at := mod.ast.span(bound).clone()

				if names.contains(name) {
					cx.report(
						at,
						"MS3000",
						f"a bound must be an interface, but {name} resolves to a type parameter; rename the type parameter or name an interface",
					)
					continue
				}

				check_type_node_unknowns(cx, mod.ast, bound)

				found := resolve_type_node(cx, mod.ast, bound)
				if found == TY_ERROR or cx.iface_types.contains(
					found
				) { continue }

				cx.report(
					at,
					"MS3000",
					"a bound must be an interface; write [T SomeInterface], where SomeInterface is declared with 'interface'",
				)
			}
		}

		cx.type_subst = saved
	}
}

// Whether the constant walker already rejected a part of the value at `span`
// (MS3070), which C reports without checking the value's names.
fn rejected_as_constant(cx Checker, span Span) Bool {
	for d in cx.hir.diags {
		if (
			d.code == "MS3070"
			and d.span.file == span.file
			and d.span.start >= span.start
			and d.span.start < span.end
		) {
			return true
		}
	}
	return false
}

// A constant's value has the type written for it (`A Int := "x"` is a mismatch).
fn check_const_values(var cx Checker, mod Module) Void {
	for decl in mod.ast.decls {
		if mod.ast.tag(
			decl
		) != NK_CONST_DECL or mod.ast.lhs(
			decl
		) == 0 { continue }

		ex := mod.ast.rhs(decl).to_int()
		type_node := mod.ast.extra[ex + 1]
		cx.locals.clear()
		cx.local_names.clear()
		cx.local_types.clear()
		cx.local_mut.clear()
		cx.narrowed.clear()
		cx.scope_locals.clear()
		cx.moved_locals.clear()

		// The type a constant without one has is inferred from its value, which is
		// checked here so the value's own errors are reported.
		if type_node == AST_NONE {
			value := mod.ast.extra[ex + 2]
			if not rejected_as_constant(cx, mod.ast.span(decl).clone()) {
				void check_expr(cx, mod.ast, value)
			}
			continue
		}

		ty := resolve_type_node(cx, mod.ast, type_node)
		if ty == TY_ERROR { continue }

		void check_default_val(
			cx,
			false,
			mod.ast,
			mod.ast.extra[ex + 2],
			ty,
			mod.ast.span(decl).clone(),
		)
	}
}

fn check_all_defaults(
	var cx Checker,
	graph ProjectGraph,
	mod_structs,
	mod_const_types List[Map[String, UInt32]],
) Void {
	for mid_u in graph.topo_order {
		mi := mid_u.to_int()
		mod := graph.modules[mi]
		cx.scope_mod = mi
		cx.type_subst = Map[String, UInt32]()

		if not mod.is_stdlib {
			record_decl_types(cx, mod, mod_const_types[mi])
			check_const_values(cx, mod)
			check_bounds(cx, mod)
		}

		for decl in mod.ast.decls {
			if mod.ast.tag(
				decl
			) != NK_TYPE_DECL { continue }
			if not mod.ast.type_params(
				decl
			).is_empty() { continue }

			sname := mod.ast.strings.get(mod.ast.lhs(decl)).clone()
			sid := mod_structs[mi].get(sname)
			if sid == null { continue }

			ex := mod.ast.rhs(decl).to_int()
			fc := mod.ast.extra[ex + 1].to_int()
			cx.locals.clear()
			cx.local_names.clear()
			cx.local_types.clear()
			cx.local_mut.clear()
			cx.local_temp.clear()
			cx.narrowed.clear()
			cx.scope_locals.clear()
			cx.moved_locals.clear()

			var fi = 0

			while fi < fc {
				fname := mod.ast.strings.get(mod.ast.extra[ex + 2 + fi * 3]).clone()
				fd_node := mod.ast.extra[ex + 2 + fi * 3 + 2]
				ft := cx.hir.structs[sid.to_int()].field_types[fi]

				if fd_node != AST_NONE {
					start_n := cx.hir.tags.length()
					val := check_default_val(
						cx,
						mod.is_stdlib,
						mod.ast,
						fd_node,
						ft,
						mod.ast.span(decl).clone(),
					)
					var uses_local = false

					for ni in start_n..cx.hir.tags.length() {
						if cx.hir.tags[ni] == HK_LOCAL_GET {
							uses_local = true
							break
						}
					}

					if not uses_local {
						cx.hir.structs[sid.to_int()].field_defaults[fi] = val
					}
				}

				_lid := cx.declare_local(fname, ft, false)
				fi += 1
			}
		}
	}

	var loaded = -1

	for fid in 0..cx.hir.funcs.length() {
		decl := cx.fn_decl_nodes[fid]
		if decl == AST_NONE { continue }

		mi := cx.body_mod_ids[fid]
		mod := graph.modules[mi]
		if mod.ast.tag(
			decl
		) != NK_FN_DECL { continue }
		if not mod.ast.type_params(decl).is_empty() { continue }

		// A module's scope is built once for the run of its functions, not once per
		// function.
		if mi != loaded {
			cx.scope_mod = mi
			loaded = mi
		}

		cx.type_subst = cx.fn_substs[fid].clone()
		cx.locals.clear()
		cx.local_names.clear()
		cx.local_types.clear()
		cx.local_mut.clear()
		cx.local_temp.clear()
		cx.narrowed.clear()
		cx.scope_locals.clear()
		cx.moved_locals.clear()

		ex := mod.ast.rhs(decl).to_int()
		pcount := mod.ast.extra[ex + 2].to_int()

		// A method has `self` before its parameters, a method of an interface too.
		has_recv := cx.hir.funcs[fid].param_types.length() > pcount
		var slot_offset = 0

		if has_recv {
			_sid := cx.declare_local("self", cx.hir.funcs[fid].param_types[0], false)
			slot_offset = 1
		}

		for i in 0..pcount {
			slot := slot_offset + i
			if slot >= cx.hir.funcs[fid].param_types.length() { break }

			pn := cx.hir.funcs[fid].param_names[slot].clone()
			pt := cx.hir.funcs[fid].param_types[slot]
			raw_pd := read_fn_param_default(mod.ast, ex, pcount, i)

			if raw_pd != AST_NONE {
				start_n := cx.hir.tags.length()
				val := check_default_val(
					cx,
					mod.is_stdlib,
					mod.ast,
					raw_pd,
					pt,
					mod.ast.span(decl).clone(),
				)
				var uses_local = false

				for ni in start_n..cx.hir.tags.length() {
					if cx.hir.tags[ni] == HK_LOCAL_GET {
						uses_local = true
						break
					}
				}

				if not uses_local {
					cx.hir.funcs[fid].param_defaults[slot] = val
				}
			}

			_pid := cx.declare_local(pn, pt, false)
		}
	}
}

// Multi-module HIR builder: merges all modules in `graph.topo_order` into one
// unified HirModule with mangled cross-module symbols and resolved imports.
fn compute_line_starts(src String) List[UInt32] {
	var starts = List[UInt32]()
	starts.append(0)

	bytes := src.view_bytes()
	for i in 0..bytes.length() {
		if bytes.get(i) == 10 {
			starts.append((i + 1).to_uint32() or 0)
		}
	}
	return starts
}

fn test_file_label(path String) String {
	src_idx := path.index_of("/src/")
	if src_idx != null {
		return path.slice(src_idx + 1, path.length())
	}

	var last = -1
	bytes := path.view_bytes()

	for i in 0..bytes.length() {
		b := bytes.get(i)
		if b == 47 or b == 92 { last = i }
	}

	if last >= 0 and last + 1 < path.length() {
		return path.slice(last + 1, path.length())
	}

	return path.clone()
}

// The runner closure of one test file: calls the runtime's `run_plain_file` with the
// file's tests, as closures, and their indices; the entry hands one such closure per
// file to `run_test_files`.
fn synthesize_file_runner(
	var cx Checker,
	file Int,
	tests,
	indices List[UInt32],
	run_plain UInt32,
) UInt32 {
	sp := span_none()
	int_list := cx.intern_list_ty(TY_INT)
	test_list := cx.intern_list_ty(cx.intern_fn_ty([], cx.make_result_ty(TY_VOID)))
	runner_ty := cx.intern_fn_ty([int_list, TY_STRING], TY_VOID)
	closures := tests.map(t => fn_value(cx, t, sp.clone()))
	tests_ex := cx.hir.push_extra(closures.length().to_uint32() or 0)
	for c in closures { _p := cx.hir.push_extra(c) }

	tests_lit := cx.hir.add_node(HK_LIST_LIT, test_list, tests_ex, 0, sp.clone())
	indices_ex := cx.hir.push_extra(indices.length().to_uint32() or 0)
	for n in indices { _p := cx.hir.push_extra(n) }

	indices_lit := cx.hir.add_node(HK_LIST_LIT, int_list, indices_ex, 0, sp.clone())
	file_id := cx.hir.add_int(file)
	file_lit := cx.hir.add_node(HK_INT_LIT, TY_INT, file_id, 0, sp.clone())
	selected := cx.hir.add_node(HK_LOCAL_GET, int_list, 1, 0, sp.clone())
	results := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, 2, 0, sp.clone())
	args := [file_lit, tests_lit, indices_lit, selected, results]
	call_ex := cx.hir.push_extra(args.length().to_uint32() or 0)
	for a in args { _p := cx.hir.push_extra(a) }

	call := cx.hir.add_node(
		HK_CALL,
		cx.hir.funcs[run_plain.to_int()].ret_type,
		run_plain,
		call_ex,
		sp.clone(),
	)
	stmt := cx.hir.add_node(HK_EXPR_STMT, TY_VOID, call, 0, sp.clone())
	body_ex := cx.hir.push_extra(stmt)
	body := cx.hir.add_node(HK_BLOCK, TY_VOID, body_ex, 1, sp.clone())
	rid := cx.hir.funcs.length().to_uint32() or 0
	cx.body_nodes.append(AST_NONE)
	cx.body_mod_ids.append(0)
	cx.fn_decl_nodes.append(AST_NONE)
	cx.fn_substs.append(Map[String, UInt32]())
	cx.hir.funcs.append(
		HirFunc(
			id: rid,
			name: f"__ms_runner_{file}",
			exported: false,
			is_extern: false,
			purity: PURITY_EFFECTFUL,
			param_names: ["__env", "selected", "results"],
			param_types: [TY_INT, int_list, TY_STRING],
			ret_type: TY_VOID,
			local_names: ["__env", "selected", "results"],
			local_types: [TY_INT, int_list, TY_STRING],
			local_mut: [true, false, false],
			body: body,
			span: sp.clone(),
			param_is_var: [true, false, false],
			param_defaults: [HIR_NONE, HIR_NONE, HIR_NONE],
		)
	)
	return cx.hir.add_node(HK_CLOSURE, runner_ty, rid, HIR_NONE, sp)
}

// The test entry: `main` returns `run_test_files([runner, ...])`, one runner per file
// with tests, in module order.
// `test_mods[k]` is the module of test `k`; the tests of a module are consecutive.
fn synthesize_test_main(
	var cx Checker,
	test_fids List[UInt32],
	test_mods List[Int],
	run_files,
	run_plain UInt32,
) Void {
	sp := span_none()
	var runners = List[UInt32]()
	var k = 0
	var file = 0

	while k < test_fids.length() {
		module := test_mods[k]
		var tests = List[UInt32]()
		var indices = List[UInt32]()

		while k < test_fids.length() and test_mods[k] == module {
			tests.append(test_fids[k])

			index_id := cx.hir.add_int(k)
			indices.append(cx.hir.add_node(HK_INT_LIT, TY_INT, index_id, 0, sp.clone()))
			k += 1
		}

		runners.append(synthesize_file_runner(cx, file, tests, indices, run_plain))
		file += 1
	}

	runner_list := cx.intern_list_ty(
		cx.intern_fn_ty([cx.intern_list_ty(TY_INT), TY_STRING], TY_VOID)
	)
	list_ex := cx.hir.push_extra(runners.length().to_uint32() or 0)
	for r in runners { _p := cx.hir.push_extra(r) }

	runners_lit := cx.hir.add_node(HK_LIST_LIT, runner_list, list_ex, 0, sp.clone())
	call_ex := cx.hir.push_extra(1)
	_arg := cx.hir.push_extra(runners_lit)
	call := cx.hir.add_node(
		HK_CALL,
		cx.hir.funcs[run_files.to_int()].ret_type,
		run_files,
		call_ex,
		sp.clone(),
	)
	ret := cx.hir.add_node(HK_RETURN, TY_VOID, call, 0, sp.clone())
	body_ex := cx.hir.push_extra(ret)
	body := cx.hir.add_node(HK_BLOCK, TY_VOID, body_ex, 1, sp.clone())
	mfid := cx.hir.funcs.length().to_uint32() or 0
	cx.body_nodes.append(AST_NONE)
	cx.body_mod_ids.append(0)
	cx.fn_decl_nodes.append(AST_NONE)
	cx.fn_substs.append(Map[String, UInt32]())
	cx.hir.funcs.append(
		HirFunc(
			id: mfid,
			name: "main",
			exported: true,
			is_extern: false,
			purity: PURITY_EFFECTFUL,
			param_names: [],
			param_types: [],
			ret_type: TY_INT,
			local_names: [],
			local_types: [],
			local_mut: [],
			body: body,
			span: sp,
		)
	)
}

// The `// ms: words NUMBER TEXT` lines at the top of a file, one `NUMBER TEXT` per
// line.
fn header_status_words(source String) String {
	var words = ""

	for line in source.lines() {
		text := line.trim()
		if text.is_empty() { continue }
		if not text.starts_with("//") { break }

		rest := text.cut_prefix("// ms: words ")
		if rest != null { words = f"{words}{rest}\n" }
	}

	return words
}

export fn check_project_hir(graph ProjectGraph) HirModule => check_project_hir_opts(
	graph,
	false,
	false,
	-1,
)

// As `check_project_hir`, but checks every bundled standard-library body, not only
// those the program reaches.
export fn check_project_hir_std(graph ProjectGraph) HirModule => check_project_hir_opts(
	graph,
	false,
	true,
	-1,
)

// As the two above (`all_std` for the standard library), and the generics of module
// `focus` that nothing instantiates are checked too, for tooling that reads types in
// them. Diagnostics from those bodies are dropped.
export fn check_project_hir_focus(
	graph ProjectGraph,
	all_std Bool,
	focus Int,
) HirModule => check_project_hir_opts(graph, false, all_std, focus)

export fn check_project_hir_tests(
	graph ProjectGraph
) HirModule => check_project_hir_opts(graph, true, false, -1)

// Registers each test block of the program's own modules as a function, so its body is
// checked with the rest of the program, as C does; a test build also runs them.
fn register_tests(
	var cx Checker,
	graph ProjectGraph,
	var test_fids List[UInt32],
	var test_names List[String],
	var test_mods List[Int],
) Void {
	var res_void = TY_ERROR

	for mid_u in graph.topo_order {
		mi := mid_u.to_int()
		mod := graph.modules[mi]
		if mod.is_stdlib { continue }

		flabel := test_file_label(mod.path)

		for decl in mod.ast.decls {
			if mod.ast.tag(
				decl
			) != NK_TEST_DECL { continue }

			raw_name := mod.ast.strings.get(mod.ast.lhs(decl))
			tname := if raw_name.starts_with("\"") and raw_name.length() >= 2 {
				raw_name.slice(1, raw_name.length() - 1)
			} else {
				raw_name.clone()
			}
			if res_void == TY_ERROR {
				res_void = cx.make_result_ty(TY_VOID)
			}

			tid := cx.hir.funcs.length().to_uint32() or 0
			t_sym := f"__ms_test_{test_fids.length()}"
			cx.body_nodes.append(mod.ast.rhs(decl))
			cx.body_mod_ids.append(mi)
			cx.fn_decl_nodes.append(AST_NONE)
			cx.fn_substs.append(Map[String, UInt32]())
			cx.hir.funcs.append(
				HirFunc(
					id: tid,
					name: t_sym,
					exported: false,
					is_extern: false,
					purity: PURITY_EFFECTFUL,
					param_names: [],
					param_types: [],
					ret_type: res_void,
					local_names: [],
					local_types: [],
					local_mut: [],
					body: HIR_NONE,
					span: mod.ast.span(decl).clone(),
				)
			)
			test_fids.append(tid)
			test_names.append(f"{flabel}::{tname}")
			test_mods.append(mi)
		}
	}
}

// What a module's own declaration of `name` may not do: reuse a name the language
// declares, or one of the module's own.
fn report_declared_name(
	var cx Checker,
	move span Span,
	name String,
	var declared Map[String, Bool],
) Void {
	if is_prelude_constructor_name(name) {
		report_constructor_reuse(cx, span.clone(), name)
	}

	if is_intrinsic_name(name) {
		report_intrinsic_reuse(cx, span, name)
	} else if is_prelude_type_name(name) {
		report_prelude_reuse(cx, span, name)
	} else if declared.contains(name) {
		report_intrinsic_reuse(cx, span, name)
	}

	declared[name.clone()] = true
}

fn check_project_hir_opts(
	graph ProjectGraph,
	include_tests,
	all_std Bool,
	focus Int,
) HirModule {
	var cx = checker_new()
	cx.stdlib_root = graph.stdlib_root.clone()
	cx.mod_asts = graph.modules.map(m => m.ast.clone())
	cx.hir.source_files = graph.modules.map(m => m.path.clone())
	cx.hir.source_line_starts = graph.modules.map(m => compute_line_starts(m.source))
	cx.sources = graph.modules.map(m => if m.is_stdlib { "" } else { m.source.clone() })

	for mi in 0..graph.modules.length() {
		mod := graph.modules[mi]
		if mod.is_stdlib { continue }

		check_module_imports(cx, graph, mi)

		var declared = Map[String, Bool]()

		for decl in mod.ast.decls {
			tag := mod.ast.tag(decl)

			if (
				tag == NK_TYPE_DECL
				or tag == NK_ENUM_DECL
				or tag == NK_INTERFACE_DECL
				or tag == NK_CONST_DECL
			) {
				dname := mod.ast.strings.get(mod.ast.lhs(decl)).clone()
				report_declared_name(cx, mod.ast.span(decl).clone(), dname, declared)
			} else if tag == NK_FN_DECL {
				ex := mod.ast.rhs(decl).to_int()
				pcount := mod.ast.extra[ex + 2].to_int()
				recv_idx := ex + 3 + pcount * 2 + 1
				has_recv := (
					recv_idx < mod.ast.extra.length()
					and mod.ast.extra[recv_idx] != 0
				)

				if not has_recv {
					dname := mod.ast.strings.get(mod.ast.lhs(decl)).clone()
					report_declared_name(
						cx,
						mod.ast.span(decl).clone(),
						dname,
						declared,
					)
				}
			}
		}
	}

	var mod_structs = graph.modules.map(m => Map[String, UInt32]())
	var mod_enums = graph.modules.map(m => Map[String, UInt32]())
	var mod_fns = graph.modules.map(m => Map[String, UInt32]())
	var mod_consts = graph.modules.map(m => Map[String, Int]())
	var mod_const_types = graph.modules.map(m => Map[String, UInt32]())
	var mod_const_exprs = graph.modules.map(m => Map[String, ConstDeclRef]())
	register_project_structs(
		cx,
		graph,
		mod_structs,
		mod_enums,
		mod_consts,
		mod_const_types,
		mod_const_exprs,
	)
	register_project_funcs(cx, graph, mod_structs, mod_enums, mod_fns)
	for mi in 0..graph.modules.length() {
		cx.scopes[mi].fns = module_fn_scope(graph, mi, mod_fns)
	}

	var test_fids = List[UInt32]()
	var test_names = List[String]()
	var test_mods = List[Int]()
	var run_files = HIR_NONE
	var run_plain = HIR_NONE

	if include_tests {
		for mi in 0..graph.modules.length() {
			if not graph.modules[mi].path.ends_with(
				"/internal/test_runner.ms"
			) { continue }

			run_files = mod_fns[mi].get("run_test_files") or HIR_NONE
			run_plain = mod_fns[mi].get("run_plain_file") or HIR_NONE
		}

		for i in 0..cx.hir.funcs.length() {
			if cx.hir.funcs[i].name == "main" {
				cx.hir.funcs[i].name = "__ms_user_main"
			}
		}
	}

	register_tests(cx, graph, test_fids, test_names, test_mods)
	check_all_defaults(cx, graph, mod_structs, mod_const_types)

	if include_tests and not test_fids.is_empty() {
		cx.pending_funcs.append(run_files)
		cx.pending_funcs.append(run_plain)
	}

	var words_of = Map[Int, String]()

	for i in 0..cx.hir.funcs.length() {
		if not cx.hir.funcs[i].is_extern { continue }

		mi := cx.body_mod_ids[i].to_int()
		if words_of.get(mi) == null {
			words_of[mi] = header_status_words(graph.modules[mi].source)
		}
		cx.hir.funcs[i].status_words = (words_of.get(mi) or "").clone()
	}

	var checked = cx.hir.funcs.map(_f => false)
	for i in 0..cx.hir.funcs.length() {
		if all_std or not graph.modules[cx.body_mod_ids[i]].is_stdlib {
			cx.pending_funcs.append(i.to_uint32() or 0)
		}
	}

	var head = 0
	var loaded = -1
	var specialised = false
	var kept = 0
	var funcs_kept = 0
	var structs_kept = 0
	var nodes_kept = 0
	var cloned_kept = 0
	var closes_kept = 0
	var unwind_kept = 0

	while true {
		while head < cx.pending_funcs.length() {
			i := cx.pending_funcs[head].to_int()
			head += 1
			while checked.length() < cx.hir.funcs.length() {
				checked.append(false)
			}
			if checked[i] { continue }

			checked[i] = true

			// A lambda's body was checked where it is written.
			if cx.body_nodes[i] == AST_NONE and not cx.hir.funcs[i].is_extern { continue }

			mi := cx.body_mod_ids[i]
			mod := graph.modules[mi]
			if (
				cx.fn_decl_nodes[i] != AST_NONE
				and cx.fn_substs[i].is_empty()
				and not mod.ast.type_params(
					cx.fn_decl_nodes[i]
				).is_empty()
			) {
				continue
			}

			if mi != loaded {
				cx.scope_mod = mi
				loaded = mi
			}

			cx.type_subst = cx.fn_substs[i].clone()
			cx.locals.clear()
			cx.narrowed.clear()
			cx.local_names.clear()
			cx.local_types.clear()
			cx.local_mut.clear()
			cx.local_temp.clear()
			cx.scope_locals.clear()
			cx.moved_locals.clear()
			cx.current_ret = cx.hir.funcs[i].ret_type
			cx.current_fn = cx.hir.funcs[i].name.clone()
			cx.active_fn = i
			cx.current_purity = if cx.hir.funcs[i].is_extern {
				PURITY_EFFECTFUL
			} else {
				PURITY_TOTAL
			}
			cx.loop_depth = 0

			decl_node := cx.fn_decl_nodes[i]
			recv_is_move := (
				decl_node != AST_NONE
				and is_recv_move_flag(
					mod.ast.extra[
						mod.ast.rhs(decl_node).to_int() + 1
					]
				)
			)
			cx.hir.funcs[i].recv_move = recv_is_move

			for p in 0..cx.hir.funcs[i].param_names.length() {
				pmut := (
					(p == 0 and recv_is_move)
					or (
						p < cx.hir.funcs[
							i
						].param_is_var.length()
						and cx.hir.funcs[i].param_is_var[p]
					)
				)
				_id := cx.declare_local(
					cx.hir.funcs[i].param_names[p].clone(),
					cx.hir.funcs[i].param_types[p],
					pmut,
				)
			}

			if not cx.hir.funcs[i].is_extern {
				cx.body_block = cx.body_nodes[i]
				cx.hir.funcs[i].body = check_block(cx, mod.ast, cx.body_nodes[i])
				if not mod.is_stdlib {
					check_hir_fallthrough(cx, i, mod.ast, cx.body_nodes[i])
				}
				report_unfixed_cases(cx)
			}

			cx.type_subst = Map[String, UInt32]()
			if not cx.hir.funcs[i].is_extern {
				cx.record_unwind_closes(
					i.to_uint32() or 0,
					cx.hir.funcs[i].span.clone(),
				)
			}
			cx.hir.funcs[i].purity = cx.current_purity
			cx.hir.funcs[i].local_names = cx.local_names.clone()
			cx.hir.funcs[i].local_types = cx.local_types.clone()
			cx.hir.funcs[i].local_mut = cx.local_mut.clone()
			cx.hir.funcs[i].local_temp = cx.local_temp.clone()
		}

		if specialised { break }

		// What the program reaches is checked; now the generics nothing instantiates,
		// without reporting on them.
		specialised = true
		kept = cx.hir.diags.length()
		funcs_kept = cx.hir.funcs.length()
		structs_kept = cx.hir.structs.length()
		nodes_kept = cx.hir.tags.length()
		cloned_kept = cx.hir.cloned_nodes.length()
		closes_kept = cx.hir.scope_closes.length()
		unwind_kept = cx.hir.unwind_closes.length()
		loaded = -1

		// A program's generics are checked in every module of its own: a mistake in one
		// is reported though nothing calls it. Tooling asks for one module only, and
		// hears nothing of it.
		for mi in 0..graph.modules.length() {
			if focus >= 0 and mi != focus { continue }
			if focus < 0 and graph.modules[mi].is_stdlib { continue }

			generics := specialise_unused_generics(cx, mi)
			cx.pending_funcs.extend(generics)
		}
	}

	if focus >= 0 { cx.hir.diags.truncate(kept) }

	// The instances made to check the generics nothing instantiates are not part of the
	// program: lowering and the emitter see only what the program reaches.
	if focus < 0 {
		cx.hir.funcs.truncate(funcs_kept)
		cx.hir.structs.truncate(structs_kept)
		cx.hir.tags.truncate(nodes_kept)
		cx.hir.tys.truncate(nodes_kept)
		cx.hir.a.truncate(nodes_kept)
		cx.hir.b.truncate(nodes_kept)
		cx.hir.spans.truncate(nodes_kept)
		cx.hir.cloned_nodes.truncate(cloned_kept)
		cx.hir.scope_closes.truncate(closes_kept)
		cx.hir.unwind_closes.truncate(unwind_kept)
		for key in cx.hir.operations.keys().clone() {
			if key.to_int() >= nodes_kept {
				cx.hir.operations.remove(key)
			}
		}
	}

	if include_tests {
		cx.hir.test_names = test_names
		synthesize_test_main(cx, test_fids, test_mods, run_files, run_plain)
	}

	// The runtime's cancel state, which lowering tests after a call that may park.
	here := cx.hir.spans[0].clone()
	_u := cx.runtime_fn("msrt_unwinding", [], TY_BOOL, here.clone())
	_p := cx.runtime_fn("msrt_unwinding_pause", [], TY_VOID, here.clone())
	_r := cx.runtime_fn("msrt_unwinding_resume", [], TY_VOID, here.clone())
	_s := cx.runtime_fn("msrt_shield_enter", [], TY_VOID, here.clone())
	_x := cx.runtime_fn("msrt_shield_exit", [], TY_VOID, here)
	var bodies = List[UInt32]()

	for mod in graph.modules {
		if mod.is_stdlib { continue }

		for decl in mod.ast.decls {
			tag := mod.ast.tag(decl)
			body := if tag == NK_FN_DECL {
				mod.ast.extra[
					mod.ast.rhs(decl).to_int() + 3 + mod.ast.extra[
						mod.ast.rhs(decl).to_int() + 2
					].to_int() * 2
				]
			} else if tag == NK_TEST_DECL {
				mod.ast.rhs(decl)
			} else {
				AST_NONE
			}
			if body == AST_NONE { continue }

			at := mod.ast.span(body)

			// A body written `=> value` is spanned by its arrow, and runs to the end of
			// its declaration.
			stop := if mod.source.view_bytes().get(at.start.to_int()) == 123 {
				at.end
			} else {
				mod.ast.span(decl).end
			}
			bodies.append(at.file)
			bodies.append(at.start)
			bodies.append(stop)
		}
	}

	cx.report_unread_bindings(graph.modules.map(m => m.is_stdlib))

	// The ownership pass runs only on a program that has no other error.
	if cx.hir.diags.any(
		d => not d.late
	) { cx.hir.diags = cx.hir.diags.filter(d => not d.late) }
	order_diagnostics(cx.hir.diags, bodies)
	attach_message_fixes(cx.hir.diags, graph)
	return cx.hir
}
