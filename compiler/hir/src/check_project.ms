// Multi-module project and on-demand stdlib type checker (ProjectGraph -> HirModule).
import (
	eval_const_int from "./check_const.ms",
	bind_non_int_const, populate_enum_cases, prepend_const_defs from "./check_decl.ms",
	check_block, check_expr, resolve_type_node from "./check_expr.ms",
	is_extern_flag,
	is_recv_move_flag,
	is_recv_var_flag,
	is_simple_default,
	read_fn_param_default,
	read_fn_param_type_node,
	read_fn_param_var,
	read_fn_ret_node from "./check_helpers.ms",
	Checker, MethodDeclRef from "./check_state.ms",
	coerce_expr from "./check_types.ms",
	HIR_NONE,
	HK_ADD_CHECKED,
	HK_BLOCK,
	HK_BOOL_LIT,
	HK_CALL,
	HK_CMP_EQ,
	HK_IF,
	HK_INT_LIT,
	HK_LIST_NEW,
	HK_LOCAL_DEF,
	HK_LOCAL_GET,
	HK_LOCAL_SET,
	HK_MAP_NEW,
	HK_NULL,
	HK_PRINT,
	HK_RES_IS_OK,
	HK_RES_UNWRAP_ERR,
	HK_RETURN,
	HK_STRUCT_INIT,
	HK_STR_CONCAT,
	HK_STR_LIT,
	HirEnum,
	HirFunc,
	HirModule,
	HirStruct,
	PURITY_EFFECTFUL,
	PURITY_TOTAL,
	hir_module_new from "./hir.ms",
	TY_BOOL,
	TY_ERROR,
	TY_INT,
	TY_STRING,
	TY_STRUCT_BASE,
	TY_VOID,
	is_int_type,
	is_list_ty,
	is_map_ty,
	is_nullable_ty,
	is_struct_ty,
	make_result_ty,
	struct_idx from "./types.ms",
	AST_NONE,
	NK_CONST_DECL,
	NK_ENUM_DECL,
	NK_EXTERN_TYPE,
	NK_FN_DECL,
	NK_INTERFACE_DECL,
	NK_TEST_DECL,
	NK_TYPE_DECL from "@syntax/ast.ms",
	ProjectGraph from "@syntax/graph.ms",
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
	var mod_const_types,
	mod_non_int_consts List[Map[String, UInt32]],
	var mod_non_int_order List[List[UInt32]],
) Void {
	for mid_u in graph.topo_order {
		mi := mid_u.to_int()
		ast := graph.modules[mi].ast
		cx.hir.diags.append_all(ast.diags.clone())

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
					mod_non_int_consts[mi][cname] = decl
					mod_non_int_order[mi].append(decl)
				}
			} else if (
				tag == NK_TYPE_DECL
				or tag == NK_INTERFACE_DECL
				or tag == NK_EXTERN_TYPE
			) {
				sname := ast.strings.get(ast.lhs(decl)).clone()
				mangled := f"m{mi}__{sname}"
				sid := cx.hir.structs.length().to_uint32() or 0
				mod_structs[mi][sname] = sid
				cx.hir.structs.append(
					HirStruct(
						sid,
						mangled,
						[],
						[],
						is_iface: tag == NK_INTERFACE_DECL,
					)
				)
				cx.struct_decl_nodes.append(decl)
				cx.struct_mod_ids.append(mi)
				cx.struct_method_decls.append([])
				if tag == NK_INTERFACE_DECL { cx.iface_types[TY_STRUCT_BASE + sid] = true }
			} else if tag == NK_ENUM_DECL {
				ename := ast.strings.get(ast.lhs(decl)).clone()
				mangled := f"m{mi}__{ename}"
				eid := cx.hir.enums.length().to_uint32() or 0
				mod_enums[mi][ename] = eid
				cx.hir.enums.append(HirEnum(eid, mangled, [], [], [], []))
			}
		}
	}

	cx.mod_struct_scopes = []
	cx.mod_enum_scopes = []

	for mi in 0..graph.modules.length() {
		cx.mod_struct_scopes.append(load_import_structs(graph, mi, mod_structs))
		cx.mod_enum_scopes.append(load_import_structs(graph, mi, mod_enums))
	}

	for mid_u in graph.topo_order {
		mi := mid_u.to_int()
		mod := graph.modules[mi]
		si := cx.mod_struct_scopes[mi]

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
		cx.struct_index = cx.mod_struct_scopes[mi].clone()
		cx.enum_index = cx.mod_enum_scopes[mi].clone()

		for decl in mod.ast.decls {
			tag := mod.ast.tag(decl)

			if tag == NK_ENUM_DECL {
				ename := mod.ast.strings.get(mod.ast.lhs(decl)).clone()
				eid := mod_enums[mi].get(ename) or 0
				populate_enum_cases(cx, mod.ast, decl, eid)
				continue
			}

			if tag != NK_TYPE_DECL { continue }

			sname := mod.ast.strings.get(mod.ast.lhs(decl)).clone()
			sid := mod_structs[mi].get(sname) or 0
			ex := mod.ast.rhs(decl).to_int()
			fc := mod.ast.extra[ex + 1].to_int()
			var fnames = List[String]()
			var ftypes = List[UInt32]()
			var fdefs = List[UInt32]()
			var fi = 0

			while fi < fc {
				fnames.append(
					mod.ast.strings.get(
						mod.ast.extra[ex + 2 + fi * 3]
					).clone()
				)

				ft_node := mod.ast.extra[ex + 2 + fi * 3 + 1]
				fd_node := mod.ast.extra[ex + 2 + fi * 3 + 2]
				ft := if ft_node != AST_NONE {
					resolve_type_node(cx, mod.ast, ft_node)
				} else {
					TY_INT
				}
				ftypes.append(ft)
				fdefs.append(
					if fd_node != AST_NONE and (
						not mod.path.contains("/stdlib/")
						or is_simple_default(mod.ast, fd_node)
					) {
						coerce_expr(
							cx,
							check_expr(
								cx,
								mod.ast,
								fd_node,
							),
							ft,
							mod.ast.span(decl).clone(),
						)
					} else {
						HIR_NONE
					}
				)
				fi += 1
			}

			cx.hir.structs[sid.to_int()].field_names = fnames
			cx.hir.structs[sid.to_int()].field_types = ftypes
			cx.hir.structs[sid.to_int()].field_defaults = fdefs
		}
	}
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
		sname := if is_struct_ty(rty) {
			cx.hir.structs[struct_idx(rty)].name.clone()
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
		cx.struct_index = cx.mod_struct_scopes[mi].clone()
		cx.enum_index = cx.mod_enum_scopes[mi].clone()

		for decl in mod.ast.decls {
			if mod.ast.tag(decl) == NK_INTERFACE_DECL {
				iname := mod.ast.strings.get(mod.ast.lhs(decl)).clone()
				iex := mod.ast.rhs(decl).to_int()
				mc := mod.ast.extra[iex + 1].to_int()
				rty := cx.resolve_type(iname)

				for m_i in 0..mc {
					mdecl := mod.ast.extra[iex + 2 + m_i]
					if mod.ast.tag(
						mdecl
					) != NK_FN_DECL { continue }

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
						mpnames.append(pn)
						mptypes.append(pt)
						mpvars.append(read_fn_param_var(mod.ast, mex, mpcount, pi))
						mpdefs.append(HIR_NONE)
					}

					mret_node := read_fn_ret_node(mod.ast, mex, mpcount)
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
							local_names: [],
							local_types: [],
							local_mut: [],
							body: HIR_NONE,
							span: mod.ast.span(
								mdecl
							).clone(),
							param_is_var: mpvars,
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
			is_ext := is_extern_flag(flags)
			recv_var := is_recv_var_flag(flags)
			pcount := mod.ast.extra[ex + 2].to_int()
			body_node := mod.ast.extra[ex + 3 + pcount * 2]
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
			var pnames = List[String]()
			var ptypes = List[UInt32]()
			var pvars = List[Bool]()
			var pdefs = List[UInt32]()

			if recv_id != 0 {
				pnames.append("self")
				ptypes.append(cx.resolve_type(recv_name))
				pvars.append(recv_var)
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
				pnames.append(pn)
				ptypes.append(pt)
				pvars.append(read_fn_param_var(mod.ast, ex, pcount, i))

				raw_pd := read_fn_param_default(mod.ast, ex, pcount, i)

				if raw_pd != AST_NONE {
					is_simp := (
						not mod.path.contains("/stdlib/")
						or is_simple_default(mod.ast, raw_pd)
					)

					if is_simp {
						pdefs.append(
							coerce_expr(
								cx,
								check_expr(
									cx,
									mod.ast,
									raw_pd,
								),
								pt,
								mod.ast.span(
									decl
								).clone(),
							)
						)
					} else {
						pdefs.append(
							synth_default_for_ty(
								cx,
								pt,
								mod.ast.span(
									decl
								).clone(),
							)
						)
					}
				} else {
					pdefs.append(HIR_NONE)
				}
			}

			mangled := mangle_project_fn(cx, mi, raw_name, is_ext, recv_name)
			ret_node := read_fn_ret_node(mod.ast, ex, pcount)
			ret_ty := if ret_node != AST_NONE {
				resolve_type_node(cx, mod.ast, ret_node)
			} else {
				cx.resolve_type(ret_name)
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
			cx.fn_substs.append(Map[String, UInt32]())
			cx.hir.funcs.append(
				HirFunc(
					id: id,
					name: mangled,
					exported: (flags % 2) == 1,
					is_extern: is_ext,
					purity: if is_ext { PURITY_EFFECTFUL } else { PURITY_TOTAL },
					param_names: pnames,
					param_types: ptypes,
					ret_type: ret_ty,
					local_names: [],
					local_types: [],
					local_mut: [],
					body: HIR_NONE,
					span: mod.ast.span(decl).clone(),
					param_is_var: pvars,
					param_defaults: pdefs,
				)
			)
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

fn synthesize_test_main(
	var cx Checker,
	test_fids List[UInt32],
	test_names List[String],
) Void {
	sp := span_none()
	res_ty := make_result_ty(TY_VOID)
	var lnames = ["__failed", "__res"]
	var ltypes = [TY_INT, res_ty]
	var lmut = [true, true]
	iz0 := cx.hir.add_int(0)
	z0 := cx.hir.add_node(HK_INT_LIT, TY_INT, iz0, 0, sp.clone())
	var stmts = [cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, 0, z0, sp.clone())]

	for k in 0..test_fids.length() {
		fid := test_fids[k]
		tname := test_names[k]
		cex := cx.hir.push_extra(0)
		call_t := cx.hir.add_node(HK_CALL, res_ty, fid, cex, sp.clone())
		stmts.append(cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, 1, call_t, sp.clone()))

		g_res0 := cx.hir.add_node(HK_LOCAL_GET, res_ty, 1, 0, sp.clone())
		is_ok := cx.hir.add_node(HK_RES_IS_OK, TY_BOOL, g_res0, 0, sp.clone())
		pass_sid := cx.hir.strings.intern(f"__MS_TEST_PASS__\t{k}\t{tname}")
		pass_str := cx.hir.add_node(HK_STR_LIT, TY_STRING, pass_sid, 0, sp.clone())
		pass_pr := cx.hir.add_node(HK_PRINT, TY_VOID, pass_str, 0, sp.clone())
		pex := cx.hir.push_extra(pass_pr)
		then_b := cx.hir.add_node(HK_BLOCK, TY_VOID, pex, 1, sp.clone())
		fail_sid := cx.hir.strings.intern(f"__MS_TEST_FAIL__\t{k}\t{tname}\t")
		fail_pre := cx.hir.add_node(HK_STR_LIT, TY_STRING, fail_sid, 0, sp.clone())
		g_res1 := cx.hir.add_node(HK_LOCAL_GET, res_ty, 1, 0, sp.clone())
		err_msg := cx.hir.add_node(HK_RES_UNWRAP_ERR, TY_STRING, g_res1, 0, sp.clone())
		fail_str := cx.hir.add_node(
			HK_STR_CONCAT,
			TY_STRING,
			fail_pre,
			err_msg,
			sp.clone(),
		)
		fail_pr := cx.hir.add_node(HK_PRINT, TY_VOID, fail_str, 0, sp.clone())
		g_f0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, 0, 0, sp.clone())
		i1 := cx.hir.add_int(1)
		one := cx.hir.add_node(HK_INT_LIT, TY_INT, i1, 0, sp.clone())
		inc := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_f0, one, sp.clone())
		set_f := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, 0, inc, sp.clone())
		fex := cx.hir.push_extra(fail_pr)
		_sf := cx.hir.push_extra(set_f)
		else_b := cx.hir.add_node(HK_BLOCK, TY_VOID, fex, 2, sp.clone())
		ie := cx.hir.push_extra(then_b)
		_eb := cx.hir.push_extra(else_b)
		stmts.append(cx.hir.add_node(HK_IF, TY_VOID, is_ok, ie, sp.clone()))
	}

	g_f1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, 0, 0, sp.clone())
	iz1 := cx.hir.add_int(0)
	z1 := cx.hir.add_node(HK_INT_LIT, TY_INT, iz1, 0, sp.clone())
	is_zero := cx.hir.add_node(HK_CMP_EQ, TY_BOOL, g_f1, z1, sp.clone())
	ir0 := cx.hir.add_int(0)
	r0 := cx.hir.add_node(HK_INT_LIT, TY_INT, ir0, 0, sp.clone())
	ir1 := cx.hir.add_int(1)
	r1 := cx.hir.add_node(HK_INT_LIT, TY_INT, ir1, 0, sp.clone())
	rie := cx.hir.push_extra(r0)
	_re := cx.hir.push_extra(r1)
	code_e := cx.hir.add_node(HK_IF, TY_INT, is_zero, rie, sp.clone())
	stmts.append(cx.hir.add_node(HK_RETURN, TY_VOID, code_e, 0, sp.clone()))

	bex := cx.hir.extra.length().to_uint32() or 0
	for st in stmts { _p := cx.hir.push_extra(st) }

	body := cx.hir.add_node(
		HK_BLOCK,
		TY_VOID,
		bex,
		stmts.length().to_uint32() or 0,
		sp.clone(),
	)
	mfid := cx.hir.funcs.length().to_uint32() or 0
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
			local_names: lnames,
			local_types: ltypes,
			local_mut: lmut,
			body: body,
			span: sp,
		)
	)
}

export fn check_project_hir(graph ProjectGraph) HirModule => check_project_hir_opts(
	graph,
	false,
)

export fn check_project_hir_tests(
	graph ProjectGraph
) HirModule => check_project_hir_opts(graph, true)

fn check_project_hir_opts(graph ProjectGraph, include_tests Bool) HirModule {
	var cx = Checker(
		hir_module_new(),
		Map[String, UInt32](),
		Map[String, UInt32](),
		Map[String, Int](),
		Map[String, UInt32](),
		[],
		[],
		[],
		TY_VOID,
		PURITY_TOTAL,
		0,
	)
	cx.mod_asts = graph.modules.map(m => m.ast.clone())
	cx.hir.source_files = graph.modules.map(m => m.path.clone())
	cx.hir.source_line_starts = graph.modules.map(m => compute_line_starts(m.source))

	var mod_structs = graph.modules.map(m => Map[String, UInt32]())
	var mod_enums = graph.modules.map(m => Map[String, UInt32]())
	var mod_fns = graph.modules.map(m => Map[String, UInt32]())
	var mod_consts = graph.modules.map(m => Map[String, Int]())
	var mod_const_types = graph.modules.map(m => Map[String, UInt32]())
	var mod_non_int_consts = graph.modules.map(m => Map[String, UInt32]())
	var mod_non_int_order = graph.modules.map(m => List[UInt32]())
	register_project_structs(
		cx,
		graph,
		mod_structs,
		mod_enums,
		mod_consts,
		mod_const_types,
		mod_non_int_consts,
		mod_non_int_order,
	)
	register_project_funcs(cx, graph, mod_structs, mod_enums, mod_fns)

	var test_fids = List[UInt32]()
	var test_names = List[String]()

	if include_tests {
		for i in 0..cx.hir.funcs.length() {
			if cx.hir.funcs[i].name == "main" {
				cx.hir.funcs[i].name = "__ms_user_main"
			}
		}

		res_void := make_result_ty(TY_VOID)

		for mid_u in graph.topo_order {
			mi := mid_u.to_int()
			mod := graph.modules[mi]
			if mod.is_stdlib or mod.path.contains(
				"/stdlib/"
			) { continue }

			flabel := test_file_label(mod.path)

			for decl in mod.ast.decls {
				if mod.ast.tag(
					decl
				) != NK_TEST_DECL { continue }

				tname := mod.ast.strings.get(mod.ast.lhs(decl)).clone()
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
			}
		}
	}

	var checked = cx.hir.funcs.map(_f => false)

	for i in 0..cx.hir.funcs.length() {
		mod_path := graph.modules[cx.body_mod_ids[i]].path
		if not mod_path.contains("/stdlib/") {
			cx.pending_funcs.append(i.to_uint32() or 0)
		}
	}

	var head = 0

	while head < cx.pending_funcs.length() {
		i := cx.pending_funcs[head].to_int()
		head += 1
		while checked.length() < cx.hir.funcs.length() {
			checked.append(false)
		}
		if checked[i] { continue }

		checked[i] = true

		mi := cx.body_mod_ids[i]
		mod := graph.modules[mi]
		cx.fn_index = cx.method_fns.clone()
		for e in mod_fns[mi].entries() { cx.fn_index[e.key.clone()] = e.value }
		cx.struct_index = mod_structs[mi].clone()
		cx.enum_index = mod_enums[mi].clone()
		cx.consts = mod_consts[mi].clone()
		cx.const_types = mod_const_types[mi].clone()
		cx.type_subst = cx.fn_substs[i].clone()

		for imp in mod.ast.imports() {
			dep := mod.spec_to_dep.get(imp.path)
			if dep == null { continue }

			di := dep.to_int()
			fid := mod_fns[di].get(imp.orig)
			if fid != null { cx.fn_index[imp.alias.clone()] = fid }

			sid := mod_structs[di].get(imp.orig)
			if sid != null { cx.struct_index[imp.alias.clone()] = sid }

			eid := mod_enums[di].get(imp.orig)
			if eid != null { cx.enum_index[imp.alias.clone()] = eid }

			cv := mod_consts[di].get(imp.orig)

			if cv != null {
				cx.consts[imp.alias.clone()] = cv

				ct := mod_const_types[di].get(imp.orig)
				if ct != null { cx.const_types[imp.alias.clone()] = ct }
			}
		}

		cx.locals.clear()
		cx.narrowed.clear()
		cx.local_names.clear()
		cx.local_types.clear()
		cx.local_mut.clear()
		cx.scope_locals.clear()
		cx.moved_locals.clear()
		cx.current_ret = cx.hir.funcs[i].ret_type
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
				mod.ast.extra[mod.ast.rhs(decl_node).to_int() + 1]
			)
		)

		for p in 0..cx.hir.funcs[i].param_names.length() {
			pmut := (
				(p == 0 and recv_is_move)
				or (
					p < cx.hir.funcs[i].param_is_var.length()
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
			var const_defs = List[UInt32]()
			fsp := cx.hir.funcs[i].span.clone()
			has_src_slice := (
				fsp.end > fsp.start
				and fsp.end.to_int() <= mod.source.length()
			)
			fn_src := if has_src_slice {
				mod.source.slice(fsp.start.to_int(), fsp.end.to_int())
			} else {
				""
			}

			for cdecl in mod_non_int_order[mi] {
				cname := mod.ast.strings.get(mod.ast.lhs(cdecl)).clone()
				if has_src_slice and not fn_src.contains(
					cname
				) { continue }

				def_h := bind_non_int_const(cx, mod.ast, cdecl, cname)
				if def_h != HIR_NONE {
					const_defs.append(def_h)
				}
			}

			for imp in mod.ast.imports() {
				dep := mod.spec_to_dep.get(imp.path)
				if dep == null { continue }

				di := dep.to_int()
				cdecl := mod_non_int_consts[di].get(imp.orig)
				if cdecl == null { continue }
				if has_src_slice and not fn_src.contains(
					imp.alias
				) { continue }

				saved_si := cx.struct_index.clone()
				saved_ei := cx.enum_index.clone()
				saved_c := cx.consts.clone()
				saved_ct := cx.const_types.clone()
				cx.struct_index = cx.mod_struct_scopes[di].clone()
				cx.enum_index = cx.mod_enum_scopes[di].clone()
				cx.consts = mod_consts[di].clone()
				cx.const_types = mod_const_types[di].clone()

				def_h := bind_non_int_const(
					cx,
					graph.modules[di].ast,
					cdecl,
					imp.alias.clone(),
				)
				cx.struct_index = saved_si
				cx.enum_index = saved_ei
				cx.consts = saved_c
				cx.const_types = saved_ct
				if def_h != HIR_NONE {
					const_defs.append(def_h)
				}
			}

			body_hir := check_block(cx, mod.ast, cx.body_nodes[i])
			cx.hir.funcs[i].body = prepend_const_defs(cx, const_defs, body_hir)
		}

		cx.type_subst = Map[String, UInt32]()
		cx.hir.funcs[i].purity = cx.current_purity
		cx.hir.funcs[i].local_names = cx.local_names.clone()
		cx.hir.funcs[i].local_types = cx.local_types.clone()
		cx.hir.funcs[i].local_mut = cx.local_mut.clone()
	}

	if include_tests {
		synthesize_test_main(cx, test_fids, test_names)
	}
	return cx.hir
}
