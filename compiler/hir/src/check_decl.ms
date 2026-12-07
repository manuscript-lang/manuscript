// Single-file AST declaration registration and top-level type checking.
import (
	register_module_aliases from "./check_alias.ms",
	eval_const_int from "./check_const.ms",
	check_constants from "./check_constants.ms",
	check_alias_decl,
	check_block,
	check_expr,
	populate_enum_cases,
	report_unfixed_cases,
	resolve_type_node from "./check_expr.ms",
	check_hir_fallthrough from "./check_fallthrough.ms",
	report_finite_types from "./check_finite.ms",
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
	Checker, MethodDeclRef, checker_new from "./check_state.ms",
	coerce_expr from "./check_types.ms",
	FnSummary,
	HIR_NONE,
	HK_BLOCK,
	HK_LOCAL_ADDR,
	HK_LOCAL_DEF,
	HK_LOCAL_GET,
	HK_TRY,
	HirEnum,
	HirFunc,
	HirModule,
	HirStruct,
	PURITY_EFFECTFUL,
	PURITY_TOTAL from "./hir.ms",
	TY_ERROR, TY_INT, TY_STRUCT_BASE, TY_VOID, struct_idx from "./types.ms",
	AST_NONE,
	Ast,
	NK_CONST_DECL,
	NK_ENUM_DECL,
	NK_EXTERN_TYPE,
	NK_FN_DECL,
	NK_INTERFACE_DECL,
	NK_TYPE_ALIAS,
	NK_TYPE_DECL,
	NK_TYPE_REF from "@syntax/ast.ms",
	Diagnostic from "@syntax/span.ms",
)

export fn bind_non_int_const(
	var cx Checker,
	ast Ast,
	decl UInt32,
	bind_name String,
) UInt32 {
	if cx.locals.get(bind_name) != null { return HIR_NONE }

	ex := ast.rhs(decl).to_int()
	ty_node := ast.extra[ex + 1]
	init_node := ast.extra[ex + 2]
	var init_h = check_expr(cx, ast, init_node)
	declared_ty := if ty_node != AST_NONE {
		resolve_type_node(cx, ast, ty_node)
	} else {
		TY_ERROR
	}
	var lty = cx.hir.ty(init_h)

	if declared_ty != TY_ERROR {
		init_h = coerce_expr(cx, init_h, declared_ty, ast.span(decl).clone())
		lty = declared_ty
	}

	lid := cx.declare_local(bind_name, lty, false)
	return cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, lid, init_h, ast.span(decl).clone())
}

export fn prepend_const_defs(
	var cx Checker,
	const_defs List[UInt32],
	body_hir UInt32,
) UInt32 {
	if const_defs.is_empty() or body_hir == HIR_NONE { return body_hir }

	var stmts = const_defs.clone()

	if cx.hir.tag(body_hir) == HK_BLOCK {
		bex := cx.hir.lhs(body_hir).to_int()
		bcnt := cx.hir.rhs(body_hir).to_int()
		for k in 0..bcnt {
			stmts.append(cx.hir.extra[bex + k])
		}
	} else {
		stmts.append(body_hir)
	}

	return cx.emit_block_expr(cx.hir.ty(body_hir), stmts, cx.hir.span(body_hir).clone())
}

export fn check_ast_impl(ast Ast) HirModule {
	var cx = checker_new()
	cx.hir.diags.append_all(ast.diags.clone())
	check_constants(cx, ast)

	// Pass 0: register constants, nominal structs, extern types, and enums.
	var non_int_const_decls = List[UInt32]()

	for decl in ast.decls {
		tag := ast.tag(decl)

		if tag == NK_CONST_DECL {
			cname := ast.strings.get(ast.lhs(decl)).clone()
			ex := ast.rhs(decl).to_int()
			val := eval_const_int(ast, ast.extra[ex + 2])

			if val != null {
				cx.scopes[0].consts[cname.clone()] = val

				cty := resolve_type_node(cx, ast, ast.extra[ex + 1])
				cx.scopes[0].const_types[cname] = (
					if cty != TY_ERROR { cty } else { TY_INT }
				)
			} else {
				non_int_const_decls.append(decl)
			}

			continue
		}

		if tag == NK_TYPE_DECL or tag == NK_INTERFACE_DECL or tag == NK_EXTERN_TYPE {
			sname := ast.strings.get(ast.lhs(decl)).clone()
			sid := cx.hir.structs.length().to_uint32() or 0
			cx.scopes[0].structs[sname.clone()] = sid
			cx.hir.structs.append(
				HirStruct(
					sid,
					sname,
					[],
					[],
					is_iface: tag == NK_INTERFACE_DECL,
				)
			)
			cx.struct_decl_nodes.append(decl)
			cx.struct_mod_ids.append(0)
			cx.struct_method_decls.append([])
			if tag == NK_INTERFACE_DECL { cx.iface_types[TY_STRUCT_BASE + sid] = true }
			continue
		}

		if tag == NK_ENUM_DECL {
			ename := ast.strings.get(ast.lhs(decl)).clone()
			eid := cx.hir.enums.length().to_uint32() or 0
			cx.scopes[0].enums[ename.clone()] = eid
			cx.hir.enums.append(HirEnum(eid, ename, [], [], [], []))
			cx.enum_decl_nodes[eid] = decl
			cx.enum_mod_ids[eid] = 0
		}
	}

	cx.scopes[0].aliases = register_module_aliases(cx, 0, ast)
	cx.mod_asts = [ast.clone()]
	report_finite_types(cx, [true])

	for decl in ast.decls {
		if ast.tag(decl) != NK_FN_DECL { continue }

		ex := ast.rhs(decl).to_int()
		pcount := ast.extra[ex + 2].to_int()
		recv_idx := ex + 3 + pcount * 2 + 1
		if recv_idx >= ast.extra.length() or ast.extra[recv_idx] == 0 { continue }

		rname := ast.strings.get(ast.extra[recv_idx]).clone()
		rsid := cx.struct_id(rname)
		if rsid != null {
			cx.struct_method_decls[rsid.to_int()].append(MethodDeclRef(0, decl))
		}
	}

	for decl in ast.decls {
		tag := ast.tag(decl)

		if tag == NK_ENUM_DECL {
			ename := ast.strings.get(ast.lhs(decl)).clone()
			eid := cx.enum_id(ename) or 0
			populate_enum_cases(cx, ast, decl, eid)
			continue
		}

		if tag != NK_TYPE_DECL { continue }

		sname := ast.strings.get(ast.lhs(decl)).clone()
		sid := cx.struct_id(sname) or 0
		ex := ast.rhs(decl).to_int()
		fc := ast.extra[ex + 1].to_int()
		var fnames = List[String]()
		var ftypes = List[UInt32]()
		var fdefs = List[UInt32]()
		var fborrows = List[Bool]()
		var fi = 0

		while fi < fc {
			fn_name := ast.strings.get(ast.extra[ex + 2 + fi * 3]).clone()
			ft_node := ast.extra[ex + 2 + fi * 3 + 1]
			fd_node := ast.extra[ex + 2 + fi * 3 + 2]
			ft := if ft_node != AST_NONE {
				resolve_type_node(cx, ast, ft_node)
			} else {
				TY_INT
			}
			fnames.append(fn_name)
			ftypes.append(ft)
			fborrows.append(
				ft_node != AST_NONE and ast.tag(
					ft_node
				) == NK_TYPE_REF and ast.extra[ast.rhs(ft_node).to_int()] % 2 == 1
			)
			fdefs.append(
				if fd_node != AST_NONE {
					coerce_expr(
						cx,
						check_expr(cx, ast, fd_node),
						ft,
						ast.span(decl).clone(),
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
		cx.hir.structs[sid.to_int()].field_borrows = fborrows
	}

	for decl in ast.decls {
		if ast.tag(decl) != NK_TYPE_ALIAS { continue }

		aid := cx.alias_id(ast.strings.get(ast.lhs(decl)))
		if aid != null { check_alias_decl(cx, aid) }
	}

	// Pass 1: declare all function and method signatures.
	for decl in ast.decls {
		if ast.tag(decl) == NK_INTERFACE_DECL {
			iname := ast.strings.get(ast.lhs(decl)).clone()
			iex := ast.rhs(decl).to_int()
			mc := ast.extra[iex + 1].to_int()
			rty := cx.resolve_type(iname)

			for m_i in 0..mc {
				mdecl := ast.extra[iex + 2 + m_i]
				if ast.tag(mdecl) != NK_FN_DECL { continue }

				mname := ast.strings.get(ast.lhs(mdecl)).clone()
				mex := ast.rhs(mdecl).to_int()
				mret_name := ast.strings.get(ast.extra[mex]).clone()
				mpcount := ast.extra[mex + 2].to_int()
				var mpnames = ["self"]
				var mptypes = [rty]
				var mpvars = [false]
				var mpdefs = [HIR_NONE]

				for pi in 0..mpcount {
					pn := ast.strings.get(ast.extra[mex + 3 + pi * 2]).clone()
					pt_name := ast.strings.get(ast.extra[mex + 4 + pi * 2]).clone()
					pt_node := read_fn_param_type_node(ast, mex, mpcount, pi)
					pt := if pt_node != AST_NONE {
						resolve_type_node(cx, ast, pt_node)
					} else {
						cx.resolve_type(pt_name)
					}
					mpnames.append(pn)
					mptypes.append(pt)
					mpvars.append(read_fn_param_var(ast, mex, mpcount, pi))
					mpdefs.append(HIR_NONE)
				}

				mret_node := read_fn_ret_node(ast, mex, mpcount)
				mret_ty := if mret_node != AST_NONE {
					resolve_type_node(cx, ast, mret_node)
				} else {
					cx.resolve_type(mret_name)
				}
				mmangled := f"{iname}__{mname}"
				mid_fn := cx.hir.funcs.length().to_uint32() or 0
				cx.method_fns[mmangled.clone()] = mid_fn
				cx.hir.structs[struct_idx(rty)].iface_methods.append(mid_fn)
				cx.body_nodes.append(AST_NONE)
				cx.body_mod_ids.append(0)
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
							ast,
							mex,
							mpcount,
						),
						local_names: [],
						local_types: [],
						local_mut: [],
						body: HIR_NONE,
						span: ast.span(mdecl).clone(),
						param_is_var: mpvars,
						param_modes: iface_param_modes(
							ast,
							mdecl,
							mpcount,
						),
						param_defaults: mpdefs,
					)
				)
			}

			continue
		}

		if ast.tag(
			decl
		) != NK_FN_DECL { continue }

		is_generic := not ast.type_params(decl).is_empty()
		raw_name := ast.strings.get(ast.lhs(decl)).clone()
		ex := ast.rhs(decl).to_int()
		ret_name := ast.strings.get(ast.extra[ex]).clone()
		flags := ast.extra[ex + 1]
		is_ext := is_extern_flag(flags)
		recv_var := is_recv_var_flag(flags)
		pcount := ast.extra[ex + 2].to_int()
		body_node := ast.extra[ex + 3 + pcount * 2]
		recv_idx := ex + 3 + pcount * 2 + 1
		recv_id := if recv_idx < ast.extra.length() { ast.extra[recv_idx] } else { 0 }
		var pnames = List[String]()
		var ptypes = List[UInt32]()
		var pvars = List[Bool]()
		var pmodes = List[UInt32]()
		var pdefs = List[UInt32]()
		var name = raw_name

		if recv_id != 0 {
			rname := ast.strings.get(recv_id).clone()
			name = f"{rname}__{name}"
			pnames.append("self")
			ptypes.append(cx.resolve_type(rname))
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
			pn := ast.strings.get(ast.extra[ex + 3 + i * 2]).clone()
			pt_name := ast.strings.get(ast.extra[ex + 4 + i * 2]).clone()
			pt_node := read_fn_param_type_node(ast, ex, pcount, i)
			reported := cx.hir.diags.length()
			pt := if pt_node != AST_NONE {
				resolve_type_node(cx, ast, pt_node)
			} else {
				cx.resolve_type(pt_name)
			}
			if pt == TY_ERROR and not is_generic and cx.hir.diags.length() == reported {
				cx.hir.diags.append(
					Diagnostic(
						"resolution",
						ast.span(decl).clone(),
						f"unknown type `{pt_name}`",
						code: "MS2001",
					)
				)
			}
			pnames.append(pn)
			ptypes.append(pt)
			pvars.append(read_fn_param_var(ast, ex, pcount, i))
			pmodes.append(ast.fn_param_mode(decl, i))
		}

		ret_node := read_fn_ret_node(ast, ex, pcount)
		reported_ret := cx.hir.diags.length()
		ret_ty := if ret_node != AST_NONE {
			resolve_type_node(cx, ast, ret_node)
		} else {
			cx.resolve_type(ret_name)
		}
		if (
			ret_ty == TY_ERROR
			and not is_generic
			and cx.hir.diags.length() == reported_ret
		) {
			cx.hir.diags.append(
				Diagnostic(
					"resolution",
					ast.span(decl).clone(),
					f"unknown return type `{ret_name}`",
					code: "MS2001",
				)
			)
		}

		saved_ret := cx.current_ret
		cx.current_ret = ret_ty

		for i in 0..pcount {
			pd := read_fn_param_default(ast, ex, pcount, i)

			if pd == AST_NONE {
				pdefs.append(HIR_NONE)
				continue
			}

			start_n := cx.hir.tags.length()
			val := coerce_expr(
				cx,
				check_expr(cx, ast, pd),
				ptypes[i],
				ast.span(decl).clone(),
			)
			var lazy = false

			for ni in start_n..cx.hir.tags.length() {
				nt := cx.hir.tags[ni]

				if nt == HK_LOCAL_GET or nt == HK_LOCAL_ADDR or nt == HK_TRY {
					lazy = true
					break
				}
			}

			if not lazy and val.to_int() >= start_n {
				cx.hir.default_first[val] = start_n.to_uint32() or 0
			}
			pdefs.append(if lazy { HIR_NONE } else { val })
		}

		cx.current_ret = saved_ret
		cx.body_nodes.append(body_node)
		cx.body_mod_ids.append(0)
		cx.fn_decl_nodes.append(decl)
		cx.fn_substs.append(cx.type_subst.clone())
		cx.type_subst = Map[String, UInt32]()

		id := cx.hir.funcs.length().to_uint32() or 0
		cx.scopes[0].fns[name.clone()] = id
		cx.hir.funcs.append(
			HirFunc(
				id: id,
				name: name,
				exported: (flags % 2) == 1,
				is_extern: is_ext,
				purity: if is_ext { PURITY_EFFECTFUL } else { PURITY_TOTAL },
				param_names: pnames,
				param_types: ptypes,
				ret_type: ret_ty,
				ret_borrow: ret_is_borrow(ast, ex, pcount),
				local_names: [],
				local_types: [],
				local_mut: [],
				body: HIR_NONE,
				span: ast.span(decl).clone(),
				param_is_var: pvars,
				param_modes: pmodes,
				param_defaults: pdefs,
			)
		)
	}

	// Pass 2: type-check each function body and populate ModuleSummary.
	var i = 0

	while i < cx.hir.funcs.length() {
		decl_i := cx.fn_decl_nodes[i]

		// A closure body lifted while checking another function is already complete.
		if decl_i == AST_NONE and cx.body_nodes[i] == AST_NONE {
			i += 1
			continue
		}

		if (
			decl_i != AST_NONE
			and ast.type_params(decl_i).any(
				tp => not cx.fn_substs[i].contains(tp)
			)
		) {
			i += 1
			continue
		}

		cx.locals.clear()
		cx.narrowed.clear()
		cx.local_names.clear()
		cx.local_types.clear()
		cx.local_mut.clear()
		cx.local_temp.clear()
		cx.local_is_ptr.clear()
		cx.let_fix_spans.clear()
		cx.local_spans.clear()
		cx.scope_locals.clear()
		cx.moved_locals.clear()
		cx.type_subst = cx.fn_substs[i].clone()
		cx.current_ret = cx.hir.funcs[i].ret_type
		cx.current_fn = cx.hir.funcs[i].name.clone()
		cx.active_fn = i
		cx.current_purity = if cx.hir.funcs[i].is_extern {
			PURITY_EFFECTFUL
		} else {
			PURITY_TOTAL
		}
		cx.loop_depth = 0

		pcount := cx.hir.funcs[i].param_names.length()
		recv_is_move := (
			decl_i != AST_NONE
			and is_recv_move_flag(ast.extra[ast.rhs(decl_i).to_int() + 1])
		)
		cx.hir.funcs[i].recv_move = recv_is_move
		cx.move_params = []

		is_close_fn := cx.hir.funcs[i].name.ends_with("__close")

		for p in 0..pcount {
			pname := cx.hir.funcs[i].param_names[p].clone()
			ptype := cx.hir.funcs[i].param_types[p]
			p_move := (
				(p == 0 and recv_is_move)
				or (
					p < cx.hir.funcs[i].param_modes.length()
					and cx.hir.funcs[i].param_modes[p] == 1
				)
			)
			pmut := (
				p_move
				or (
					p < cx.hir.funcs[i].param_is_var.length()
					and cx.hir.funcs[i].param_is_var[p]
				)
			)
			pid := cx.declare_local(pname, ptype, pmut)
			if p_move and not (p == 0 and is_close_fn) {
				cx.move_params.append(pid)
			}
		}

		if not cx.hir.funcs[i].is_extern {
			var const_defs = List[UInt32]()

			for cdecl in non_int_const_decls {
				cname := ast.strings.get(ast.lhs(cdecl)).clone()
				def_h := bind_non_int_const(cx, ast, cdecl, cname)
				if def_h != HIR_NONE {
					const_defs.append(def_h)
				}
			}

			cx.body_block = cx.body_nodes[i]

			body_hir := check_block(cx, ast, cx.body_nodes[i])
			cx.hir.funcs[i].body = prepend_const_defs(cx, const_defs, body_hir)
			check_hir_fallthrough(cx, i, ast, cx.body_nodes[i])
			report_unfixed_cases(cx)
		}

		cx.type_subst = Map[String, UInt32]()
		if not cx.hir.funcs[i].is_extern {
			cx.record_unwind_closes(i.to_uint32() or 0, cx.hir.funcs[i].span.clone())
		}
		cx.hir.funcs[i].purity = cx.current_purity
		cx.hir.funcs[i].local_names = cx.local_names.clone()
		cx.hir.funcs[i].local_spans = cx.local_spans.clone()
		cx.hir.funcs[i].local_types = cx.local_types.clone()
		cx.hir.funcs[i].local_mut = cx.local_mut.clone()
		cx.hir.funcs[i].local_temp = cx.local_temp.clone()
		cx.hir.funcs[i].local_is_ptr = cx.local_is_ptr.clone()
		if cx.hir.funcs[i].exported {
			cx.hir.summary.exports.append(
				FnSummary(
					cx.hir.funcs[i].name.clone(),
					cx.hir.funcs[i].param_types.clone(),
					cx.hir.funcs[i].ret_type,
					cx.hir.funcs[i].purity,
				)
			)
		}
		i += 1
	}

	return cx.hir
}
