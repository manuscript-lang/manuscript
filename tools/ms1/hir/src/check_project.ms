// Multi-module project and on-demand stdlib type checker (ProjectGraph -> HirModule).
import (
	is_c_module from "./c_ops.ms",
	resolved_alias from "./check_alias.ms",
	check_default_type_arg_bounds,
	check_empty_interface,
	is_intrinsic_type_param,
	type_param_span from "./check_bounds.ms",
	check_constants from "./check_constants.ms",
	caller_default_text,
	check_block,
	check_expr,
	instantiate_func,
	report_unfixed_cases,
	resolve_type_node,
	synthesize_pending_iface_boxes from "./check_expr.ms",
	check_hir_fallthrough from "./check_fallthrough.ms",
	report_finite_functions from "./check_finite.ms",
	arguments, specialise_unused_generics from "./check_generic.ms",
	is_recv_move_flag,
	read_fn_param_default,
	read_fn_param_type_node,
	read_fn_ret_node from "./check_helpers.ms",
	check_const_type_unknowns, check_decimal_imports from "./check_lit.ms",
	synthesize_map_key_hooks from "./check_methods_eq.ms",
	check_default_val from "./check_project_defaults.ms",
	register_project_funcs from "./check_project_funcs.ms",
	module_fn_scope from "./check_project_scope.ms",
	register_project_structs from "./check_project_structs.ms",
	ModuleFixture,
	compute_line_starts,
	header_status_words,
	register_tests,
	synthesize_test_main from "./check_project_tests.ms",
	Checker, ConstDeclRef, checker_new from "./check_state.ms",
	HIR_NONE,
	HK_LOCAL_ADDR,
	HK_LOCAL_GET,
	HK_TRY,
	HirDeclType,
	HirModule,
	PURITY_EFFECTFUL,
	PURITY_TOTAL from "./hir.ms",
	attach_message_fixes from "./message_fixes.ms",
	order_diagnostics from "./order.ms",
	check_module_imports, check_type_node_unknowns from "./resolve_diag.ms",
	is_intrinsic_name,
	is_prelude_constructor_name,
	is_prelude_type_name,
	report_constructor_reuse,
	report_intrinsic_reuse,
	report_prelude_reuse from "./resolve_prelude.ms",
	TY_BOOL,
	TY_ERROR,
	TY_INT,
	TY_INT32,
	TY_STRING,
	TY_STRUCT_BASE,
	TY_UINT32,
	TY_VOID from "./types.ms",
	AST_NONE,
	Ast,
	NK_CONST_DECL,
	NK_ENUM_DECL,
	NK_FN_DECL,
	NK_INTERFACE_DECL,
	NK_LIST_LIT,
	NK_MAP_LIT,
	NK_TEST_DECL,
	NK_TYPE_ALIAS,
	NK_TYPE_DECL,
	NK_TYPE_FN,
	NK_TYPE_REF from "@syntax/ast.ms",
	Module, ProjectGraph from "@syntax/graph.ms",
	Span from "@syntax/span.ms",
)

// Records the checked type of each constant `mod` declares: the one written, else the
// type of its value, and the target of each alias without parameters. Checking a value
// again adds nothing the program uses, so the diagnostics it repeats are dropped.
fn record_decl_types(var cx &Checker, mod &Module, known &Map[String, UInt32]) Void {
	ast := mod.ast
	diags := cx.hir.diags.length()
	cx.locals.clear()
	cx.local_names.clear()
	cx.local_types.clear()
	cx.local_mut.clear()
	cx.local_temp.clear()
	cx.local_is_ptr.clear()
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

// Checks applied generic type arguments (`MapEntry[List[Int], Int]`) inside a written
// type node against the bounds declared on its target type parameters.
fn check_type_ref_arg_bounds(var cx &Checker, ast &Ast, node UInt32) Void {
	if node == AST_NONE { return }

	tag := ast.tag(node)

	if tag == NK_TYPE_FN {
		ex := ast.lhs(node).to_int()
		pc := ast.extra[ex].to_int()
		for k in 0..pc { check_type_ref_arg_bounds(cx, ast, ast.extra[ex + 1 + k]) }
		check_type_ref_arg_bounds(cx, ast, ast.rhs(node))
		return
	}

	if tag != NK_TYPE_REF { return }

	name_id := ast.lhs(node)
	ex := ast.rhs(node).to_int()
	if ex + 1 >= ast.extra.length().to_int_wrapping() { return }

	if name_id == 0 {
		if ast.is_union_type(node) {
			check_type_ref_arg_bounds(cx, ast, ast.extra[ex])
			check_type_ref_arg_bounds(cx, ast, ast.extra[ex + 1])
		} else if ast.extra[ex] == 2 {
			check_type_ref_arg_bounds(cx, ast, ast.extra[ex + 1])
		} else if ast.extra[ex] == 3 {
			check_type_ref_arg_bounds(cx, ast, ast.extra[ex + 1])
			if (
				ex + 2 < ast.extra.length().to_int_wrapping()
				and ast.extra[ex + 2] != AST_NONE
			) {
				check_type_ref_arg_bounds(cx, ast, ast.extra[ex + 2])
			}
		}

		return
	}

	argc := ast.extra[ex + 1].to_int()
	if argc <= 0 { return }

	for k in 0..argc {
		check_type_ref_arg_bounds(cx, ast, ast.extra[ex + 2 + k])
	}

	name := ast.strings.get(name_id).clone()
	sid := cx.struct_id(name)
	if sid == null { return }

	decl := cx.struct_decl_nodes[sid.to_int()]
	if decl == AST_NONE { return }

	smi := cx.struct_mod_ids[sid.to_int()]
	if cx.mod_asts[smi].type_param_info(decl).is_empty() { return }

	for k in 0..argc {
		arg_node := ast.extra[ex + 2 + k]
		void resolve_type_node(cx, ast, arg_node)
	}
}

// A type parameter's bound names an interface: not a type parameter of the same
// declaration, a record, or a built-in. Unknown names are reported where types are.
// Also validates duplicate/intrinsic type parameter names, default type argument
// bounds, empty user interfaces, and applied generic type argument bounds in decls.
fn check_bounds(var cx &Checker, mod &Module) Void {
	for decl in mod.ast.decls {
		tag := mod.ast.tag(decl)
		if tag == NK_INTERFACE_DECL {
			check_empty_interface(cx, mod.ast, decl)
		}
		if (
			tag != NK_FN_DECL and tag != NK_TYPE_DECL and tag != NK_ENUM_DECL
			and tag != NK_INTERFACE_DECL and tag != NK_TYPE_ALIAS
		) {
			continue
		}

		names := mod.ast.type_params(decl)
		saved := cx.type_subst.clone()
		for name in names {
			cx.type_subst[name.clone()] = TY_ERROR
		}

		if not names.is_empty() {
			infos := mod.ast.type_param_info(decl)
			recv_cnt := if tag == NK_FN_DECL {
				mod.ast.receiver_type_param_count(decl)
			} else {
				0
			}
			var seen = Set[String]()
			var def_subst = saved.clone()
			if tag == NK_FN_DECL and mod.ast.extra[mod.ast.rhs(decl).to_int()] != 0 {
				def_subst["Self"] = TY_INT
			}

			for idx in 0..infos.length().to_int_wrapping() {
				info := infos[idx]

				if idx < recv_cnt {
					if not is_intrinsic_type_param(info.name) {
						seen.add(info.name.clone())
					}
				} else {
					if seen.contains(info.name) or is_intrinsic_type_param(info.name) {
						after := if mod.ast.name_spans.contains(decl) {
							mod.ast.name_span(decl).end
						} else {
							mod.ast.span(decl).start
						}
						cx.report(
							type_param_span(
								mod.source, after, mod.ast.span(decl).file, idx,
								info.name
							),
							"MS2001",
							f"duplicate or intrinsic type parameter {info.name}; choose a different type parameter name",
						)
					}

					seen.add(info.name.clone())
				}

				for bound in info.bounds {
					if mod.ast.tag(bound) != NK_TYPE_REF { continue }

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
					if found == TY_ERROR or cx.iface_types.contains(found) { continue }

					cx.report(
						at,
						"MS3000",
						"a bound must be an interface; write [T SomeInterface], where SomeInterface is declared with 'interface'",
					)
				}

				if info.default != AST_NONE {
					all_subst := cx.type_subst.clone()
					cx.type_subst = def_subst.clone()
					check_type_node_unknowns(cx, mod.ast, info.default)

					def_ty := resolve_type_node(cx, mod.ast, info.default)
					cx.type_subst = all_subst
					check_default_type_arg_bounds(cx, mod.ast, info, def_ty)
				}

				if not is_intrinsic_type_param(info.name) {
					def_subst[info.name.clone()] = TY_INT
				}
			}
		}

		decl_infos := mod.ast.type_param_info(decl)

		if not decl_infos.is_empty() {
			targs := arguments(cx, mod.ast, decl, cx.scope_mod)
			for ti in 0..decl_infos.length().to_int_wrapping() {
				if ti < targs.length().to_int_wrapping() {
					cx.type_subst[decl_infos[ti].name.clone()] = targs[ti]
				}
			}
		}

		if tag == NK_FN_DECL {
			ex := mod.ast.rhs(decl).to_int()
			pcount := mod.ast.extra[ex + 2].to_int()
			for p in 0..pcount {
				check_type_ref_arg_bounds(
					cx, mod.ast, read_fn_param_type_node(mod.ast, ex, pcount, p)
				)
			}
			check_type_ref_arg_bounds(
				cx, mod.ast, read_fn_ret_node(mod.ast, ex, pcount)
			)
		} else if tag == NK_TYPE_DECL {
			ex := mod.ast.rhs(decl).to_int()
			fc := mod.ast.extra[ex + 1].to_int()
			for fi in 0..fc {
				check_type_ref_arg_bounds(
					cx, mod.ast, mod.ast.extra[ex + 2 + fi * 3 + 1]
				)
			}
		}

		cx.type_subst = saved
	}
}

// Whether the constant walker already rejected a part of the value at `span`
// (MS3070), which C reports without checking the value's names.
fn rejected_as_constant(cx &Checker, span &Span) Bool {
	for d in cx.hir.diags {
		if (
			d.code == "MS3070" and d.span.file == span.file
			and d.span.start >= span.start and d.span.start < span.end
		) {
			return true
		}
	}
	return false
}

// A constant's value has the type written for it (`A Int := "x"` is a mismatch).
fn check_const_values(var cx &Checker, mod &Module) Void {
	for decl in mod.ast.decls {
		if mod.ast.tag(decl) != NK_CONST_DECL or mod.ast.lhs(decl) == 0 { continue }

		ex := mod.ast.rhs(decl).to_int()
		type_node := mod.ast.extra[ex + 1]
		cx.locals.clear()
		cx.local_names.clear()
		cx.local_types.clear()
		cx.local_mut.clear()
		cx.narrowed.clear()
		cx.scope_locals.clear()
		cx.moved_locals.clear()

		value := mod.ast.extra[ex + 2]
		rejected := rejected_as_constant(cx, mod.ast.span(decl).clone())

		if rejected {
			check_const_type_unknowns(cx, mod, value)
			continue
		}

		// The type a constant without one has is inferred from its value, which is
		// checked here so the value's own errors are reported.
		if type_node == AST_NONE {
			if not rejected {
				void check_expr(cx, mod.ast, value)

				if mod.ast.tag(value) == NK_LIST_LIT and mod.ast.rhs(value) == 0 {
					cx.report(
						mod.ast.span(value).clone(),
						"MS3080",
						"cannot infer list element type; add an annotation, e.g. xs List[Int] := []",
					)
				} else if mod.ast.tag(value) == NK_MAP_LIT and mod.ast.rhs(value) == 0 {
					cx.report(
						mod.ast.span(value).clone(),
						"MS3080",
						"cannot infer map key and value types; add an annotation, e.g. m Map[String, Int] := {}",
					)
				}
			}

			continue
		}

		ty := resolve_type_node(cx, mod.ast, type_node)

		if ty == TY_ERROR {
			check_type_node_unknowns(cx, mod.ast, type_node)
			continue
		}

		void check_default_val(
			cx, false, mod.ast, value, ty, mod.ast.span(decl).clone()
		)
	}
}

fn check_all_defaults(
	var cx &Checker, graph &ProjectGraph, mod_structs,
	mod_const_types &List[Map[String, UInt32]]
) Void {
	for mid_u in graph.topo_order {
		mi := mid_u.to_int()
		mod := graph.modules[mi]
		cx.scope_mod = mi
		cx.type_subst = Map[String, UInt32]()

		if not mod.is_stdlib {
			record_decl_types(cx, mod, mod_const_types[mi])
			check_bounds(cx, mod)
			check_constants(cx, mod.ast)
			check_const_values(cx, mod)
		}

		for decl in mod.ast.decls {
			if mod.ast.tag(decl) != NK_TYPE_DECL { continue }

			tparams := mod.ast.type_params(decl)
			is_gen := not tparams.is_empty()
			if is_gen and mod.is_stdlib { continue }

			sname := mod.ast.strings.get(mod.ast.lhs(decl)).clone()
			sid := mod_structs[mi].get(sname)
			if sid == null { continue }

			ex := mod.ast.rhs(decl).to_int()
			fc := mod.ast.extra[ex + 1].to_int()

			if is_gen {
				has_any_default := (0..fc).any(
					k => mod.ast.extra[
						ex + 2 + k * 3 + 2
					] != AST_NONE
				)
				if not has_any_default { continue }

				args := arguments(cx, mod.ast, decl, mi)
				cx.type_subst = Map[String, UInt32]()
				for ti in 0..tparams.length().to_int_wrapping() {
					if ti < args.length().to_int_wrapping() {
						cx.type_subst[tparams[ti].clone()] = args[ti]
					}
				}
			}

			cx.locals.clear()
			cx.local_names.clear()
			cx.local_types.clear()
			cx.local_mut.clear()
			cx.local_temp.clear()
			cx.local_is_ptr.clear()
			cx.narrowed.clear()
			cx.scope_locals.clear()
			cx.moved_locals.clear()
			if not is_gen {
				void cx.declare_local("__rec", TY_STRUCT_BASE + sid, true)
			}

			var fi = 0

			while fi < fc {
				fname := mod.ast.strings.get(mod.ast.extra[ex + 2 + fi * 3]).clone()
				fd_node := mod.ast.extra[ex + 2 + fi * 3 + 2]
				ft_node := mod.ast.extra[ex + 2 + fi * 3 + 1]
				ft := if is_gen {
					if ft_node != AST_NONE {
						resolve_type_node(cx, mod.ast, ft_node)
					} else {
						TY_ERROR
					}
				} else {
					cx.hir.structs[sid.to_int()].field_types[fi]
				}

				if fd_node != AST_NONE {
					start_n := cx.hir.tags.length()
					val := check_default_val(
						cx, mod.is_stdlib, mod.ast, fd_node, ft,
						mod.ast.span(decl).clone()
					)
					var uses_local = false

					for ni in start_n..cx.hir.tags.length() {
						if (
							cx.hir.tags[ni] == HK_LOCAL_GET
							or cx.hir.tags[ni] == HK_LOCAL_ADDR
						) {
							uses_local = true
							break
						}
					}

					if not is_gen and not uses_local {
						cx.hir.structs[sid.to_int()].field_defaults[
							fi.to_uint64_wrapping()
						] = val
					}

					if not is_gen and uses_local {
						while (
							cx.hir.structs[
								sid.to_int()
							].field_local_defaults.length().to_int_wrapping() <= fi
						) {
							(
								cx
								.hir
								.structs[sid.to_int()]
								.field_local_defaults
								.append(HIR_NONE)
							)
						}
						cx.hir.structs[sid.to_int()].field_local_defaults[
							fi.to_uint64_wrapping()
						] = val
					}
				}

				void cx.declare_local(fname, ft, true)
				fi += 1
			}

			if is_gen { cx.type_subst = Map[String, UInt32]() }
		}
	}

	var loaded = -1

	for fid in 0..cx.hir.funcs.length().to_int_wrapping() {
		decl := cx.fn_decl_nodes[fid]
		if decl == AST_NONE { continue }

		mi := cx.body_mod_ids[fid]
		mod := graph.modules[mi]
		if mod.ast.tag(decl) != NK_FN_DECL { continue }

		tparams := mod.ast.type_params(decl)
		is_gen := not tparams.is_empty()
		if is_gen and mod.is_stdlib { continue }

		ex := mod.ast.rhs(decl).to_int()
		pcount := mod.ast.extra[ex + 2].to_int()

		if is_gen {
			has_any_default := (0..pcount).any(
				k => read_fn_param_default(
					mod.ast, ex, pcount, k
				) != AST_NONE
			)
			if not has_any_default { continue }
		}

		// A module's scope is built once for the run of its functions, not once per
		// function.
		if mi != loaded {
			cx.scope_mod = mi
			loaded = mi
		}

		if is_gen {
			args := arguments(cx, mod.ast, decl, mi)
			cx.type_subst = cx.fn_substs[fid].clone()
			for ti in 0..tparams.length().to_int_wrapping() {
				if ti < args.length().to_int_wrapping() {
					cx.type_subst[tparams[ti].clone()] = args[ti]
				}
			}
		} else {
			cx.type_subst = cx.fn_substs[fid].clone()
		}

		cx.locals.clear()
		cx.local_names.clear()
		cx.local_types.clear()
		cx.local_mut.clear()
		cx.local_temp.clear()
		cx.local_is_ptr.clear()
		cx.narrowed.clear()
		cx.scope_locals.clear()
		cx.moved_locals.clear()

		// A method has `self` before its parameters, a method of an interface too.
		has_recv := cx.hir.funcs[fid].param_types.length().to_int_wrapping() > pcount
		var slot_offset = 0

		if has_recv {
			self_mut := (
				not cx.hir.funcs[fid].param_is_var.is_empty()
				and cx.hir.funcs[fid].param_is_var[0]
			)
			void cx.declare_local("self", cx.hir.funcs[fid].param_types[0], self_mut)
			slot_offset = 1
		}

		for i in 0..pcount {
			slot := slot_offset + i
			if slot >= cx.hir.funcs[fid].param_types.length().to_int_wrapping() {
				break
			}

			pn := cx.hir.funcs[fid].param_names[slot].clone()
			pt_node := if is_gen {
				read_fn_param_type_node(mod.ast, ex, pcount, i)
			} else {
				AST_NONE
			}
			pt := if is_gen and pt_node != AST_NONE {
				resolve_type_node(cx, mod.ast, pt_node)
			} else {
				cx.hir.funcs[fid].param_types[slot]
			}
			raw_pd := read_fn_param_default(mod.ast, ex, pcount, i)

			if (
				raw_pd != AST_NONE
				and caller_default_text(
					cx, mod.ast, raw_pd, mi, mod.ast.span(decl).clone()
				) == null
			) {
				saved_ret := cx.current_ret
				saved_fn := cx.active_fn
				cx.current_ret = cx.hir.funcs[fid].ret_type
				cx.active_fn = fid

				start_n := cx.hir.tags.length()
				val := check_default_val(
					cx, mod.is_stdlib, mod.ast, raw_pd, pt, mod.ast.span(decl).clone()
				)
				cx.current_ret = saved_ret
				cx.active_fn = saved_fn

				var lazy = false

				for ni in start_n..cx.hir.tags.length() {
					nt := cx.hir.tags[ni]

					if nt == HK_LOCAL_GET or nt == HK_LOCAL_ADDR or nt == HK_TRY {
						lazy = true
						break
					}
				}

				if not is_gen and not lazy {
					cx.hir.funcs[fid].param_defaults[slot.to_uint64_wrapping()] = val
					if val.to_int() >= start_n.to_int_wrapping() {
						cx.hir.default_first[val] = start_n.to_uint32() or 0
					}
				}
			}

			p_mut := (
				slot < cx.hir.funcs[fid].param_is_var.length().to_int_wrapping()
				and cx.hir.funcs[fid].param_is_var[slot]
			)
			void cx.declare_local(pn, pt, p_mut)
		}
	}
}

export fn check_project_hir(graph &ProjectGraph) HirModule => check_project_hir_opts(
	graph, false, false, -1, false
)

// As `check_project_hir`, but checks every bundled standard-library body, not only
// those the program reaches.
export fn check_project_hir_std(
	graph &ProjectGraph
) HirModule => check_project_hir_opts(graph, false, true, -1, false)

// As the two above (`all_std` for the standard library), and the generics of module
// `focus` that nothing instantiates are checked too, for tooling that reads types in
// them. Diagnostics from those bodies are dropped.
export fn check_project_hir_focus(
	graph &ProjectGraph, all_std Bool, focus Int
) HirModule => check_project_hir_opts(graph, false, all_std, focus, false)

export fn check_project_hir_tests(
	graph &ProjectGraph
) HirModule => check_project_hir_opts(graph, true, false, -1, false)

// As `check_project_hir_tests`, but the entry runs the `bench` blocks, each timed by
// the standard bench driver, instead of the `test` blocks.
export fn check_project_hir_bench(
	graph &ProjectGraph
) HirModule => check_project_hir_opts(graph, true, false, -1, true)

fn report_declared_name(
	var cx &Checker, span Span, name &String, var declared &Map[String, Bool]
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
	graph &ProjectGraph, include_tests, all_std Bool, focus Int, bench Bool
) HirModule {
	var cx = checker_new()
	cx.source_root = graph.source_root.clone()
	cx.c_char_unsigned = graph.c_char_unsigned
	cx.stdlib_sources = graph.stdlib_sources.clone()

	for m in graph.modules {
		if not m.is_stdlib or m.source.is_empty() { continue }

		norm := m.path.replace("\\", "/")

		if norm.ends_with("/core/core.ms") or norm == "core/core.ms" {
			cx.stdlib_sources["core/core.ms"] = m.source.clone()
		} else if (
			norm.ends_with("/collections/collections.ms")
			or norm == "collections/collections.ms"
		) {
			cx.stdlib_sources["collections/collections.ms"] = m.source.clone()
		}
	}

	cx.mod_asts = graph.modules.map(m => m.ast.clone())
	cx.hir.source_files = graph.modules.map(m => m.path.clone())
	cx.hir.source_line_starts = graph.modules.map(m => compute_line_starts(m.source))
	cx.hir.ast_nodes = graph.modules.map(
		m => if m.is_stdlib {
			List[UInt32]()
		} else {
			(0..m.ast.tags.length().to_int_wrapping()).map(_i => HIR_NONE)
		}
	)
	cx.hir.ast_decls = graph.modules.map(_m => Map[UInt32, UInt32]())
	cx.sources = graph.modules.map(m => if m.is_stdlib { "" } else { m.source.clone() })

	for mi in 0..graph.modules.length().to_int_wrapping() {
		mod := graph.modules[mi]
		if is_c_module(graph, mi) { cx.c_mod_id = mi }
		if mod.is_stdlib { continue }

		check_module_imports(cx, graph, mi)

		var declared = Map[String, Bool]()

		for decl in mod.ast.decls {
			tag := mod.ast.tag(decl)

			if (
				tag == NK_TYPE_DECL or tag == NK_ENUM_DECL or tag == NK_INTERFACE_DECL
				or tag == NK_CONST_DECL
			) {
				dname := mod.ast.strings.get(mod.ast.lhs(decl)).clone()
				report_declared_name(cx, mod.ast.span(decl).clone(), dname, declared)
			} else if tag == NK_FN_DECL {
				ex := mod.ast.rhs(decl).to_int()
				pcount := mod.ast.extra[ex + 2].to_int()
				recv_idx := ex + 3 + pcount * 2 + 1
				has_recv := (
					recv_idx < mod.ast.extra.length().to_int_wrapping()
					and mod.ast.extra[recv_idx] != 0
				)

				if not has_recv {
					dname := mod.ast.strings.get(mod.ast.lhs(decl)).clone()
					report_declared_name(
						cx, mod.ast.span(decl).clone(), dname, declared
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
		cx, graph, mod_structs, mod_enums, mod_consts, mod_const_types, mod_const_exprs
	)
	register_project_funcs(cx, graph, mod_structs, mod_enums, mod_fns)
	for mi in 0..graph.modules.length().to_int_wrapping() {
		cx.scopes[mi].fns = module_fn_scope(graph, mi, mod_fns)
	}

	var test_fids = List[UInt32]()
	var test_names = List[String]()
	var test_mods = List[Int]()
	var test_per = List[Int]()
	var run_bench UInt32 = HIR_NONE
	var run_bench_fixture UInt32? = null
	var mod_fixtures = Map[Int, ModuleFixture]()
	var run_files = HIR_NONE
	var run_plain = HIR_NONE
	var run_fixture UInt32? = null

	if include_tests {
		for mi in 0..graph.modules.length().to_int_wrapping() {
			if not graph.modules[mi].path.ends_with("/internal/test/runner.ms") {
				continue
			}

			run_files = mod_fns[mi].get("run_test_files") or HIR_NONE
			run_plain = mod_fns[mi].get("run_plain_file") or HIR_NONE
			run_fixture = mod_fns[mi].get("run_fixture_file")
		}

		if bench {
			for mi in 0..graph.modules.length().to_int_wrapping() {
				path := graph.modules[mi].path.replace("\\", "/")

				if graph.modules[mi].is_stdlib and path.ends_with("/test/bench.ms") {
					run_bench = mod_fns[mi].get("run_bench_block") or HIR_NONE
					run_bench_fixture = mod_fns[mi].get("run_bench_fixture")
					cx.bench_sink = mod_fns[mi].get("keep") or HIR_NONE
				}
			}
		}

		for i in 0..cx.hir.funcs.length().to_int_wrapping() {
			if cx.hir.funcs[i].name == "main" {
				cx.hir.funcs[i].name = "__ms_user_main"
			}
		}
	}

	register_tests(
		cx, graph, mod_fns, test_fids, test_names, test_mods, test_per, mod_fixtures,
		bench
	)
	check_all_defaults(cx, graph, mod_structs, mod_const_types)

	if include_tests and not test_fids.is_empty() {
		if run_files != HIR_NONE {
			cx.pending_funcs.append(run_files)
		}
		if run_plain != HIR_NONE {
			cx.pending_funcs.append(run_plain)
		}
		if run_bench != HIR_NONE {
			cx.pending_funcs.append(run_bench)
		}

		rf_base := run_fixture

		if rf_base != null {
			for mi in mod_fixtures.keys().clone() {
				var fx = mod_fixtures[mi].clone()
				inst := instantiate_func(cx, rf_base, [fx.fixture_ty])
				fx.runner_fid = inst
				cx.pending_funcs.append(inst)

				timed_base := run_bench_fixture

				if bench and timed_base != null {
					timed := instantiate_func(cx, timed_base, [fx.fixture_ty])
					fx.bench_fid = timed
					cx.pending_funcs.append(timed)
				}

				mod_fixtures[mi] = fx
			}
		}
	}

	var words_of = Map[Int, String]()

	for i in 0..cx.hir.funcs.length().to_int_wrapping() {
		if not cx.hir.funcs[i].is_extern { continue }

		mi := cx.body_mod_ids[i].to_int()
		if words_of.get(mi) == null {
			words_of[mi] = header_status_words(graph.modules[mi].source)
		}
		cx.hir.funcs[i].status_words = (words_of.get(mi) or "").clone()
	}

	var checked = cx.hir.funcs.map(_f => false)

	for i in 0..cx.hir.funcs.length().to_int_wrapping() {
		fn_i := cx.hir.funcs[i]
		is_shape_hook := (
			(
				fn_i.param_types.length() == 1
				and (
					fn_i.name.ends_with("__to_string")
					or fn_i.name.ends_with("__to_json") or fn_i.name.ends_with("__hash")
				)
			)
			or (
				fn_i.param_types.length() == 2 and fn_i.name.ends_with("__equals")
			)
		)
		if all_std or not graph.modules[cx.body_mod_ids[i]].is_stdlib or is_shape_hook {
			cx.pending_funcs.append(i.to_uint32() or 0)
		}
	}

	var head = 0
	var loaded = -1
	var specialised = false
	var kept = 0
	var funcs_kept = 0

	while true {
		while head < cx.pending_funcs.length().to_int_wrapping() {
			i := cx.pending_funcs[head].to_int()
			head += 1
			while checked.length() < cx.hir.funcs.length() {
				checked.append(false)
			}
			if checked[i] { continue }

			checked[i.to_uint64_wrapping()] = true

			// A lambda's body was checked where it is written.
			if cx.body_nodes[i] == AST_NONE and not cx.hir.funcs[i].is_extern {
				continue
			}

			mi := cx.body_mod_ids[i]
			mod := graph.modules[mi]
			if (
				cx.fn_decl_nodes[i] != AST_NONE
				and mod.ast.type_params(cx.fn_decl_nodes[i]).any(
					tp => not cx.fn_substs[i].contains(tp)
				)
			) {
				continue
			}

			if mi != loaded {
				cx.scope_mod = mi
				loaded = mi
			}

			cx.type_subst = cx.fn_substs[i].clone()
			cx.bench_stmt = cx.bench_last.get(i) or 0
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
			cx.move_params = []

			is_close_fn := cx.hir.funcs[i].name.ends_with("__close")

			for p in 0..cx.hir.funcs[i].param_names.length().to_int_wrapping() {
				p_move := (
					(p == 0 and recv_is_move)
					or (
						p < cx.hir.funcs[i].param_modes.length().to_int_wrapping()
						and cx.hir.funcs[i].param_modes[p] == 1
					)
				)
				pmut := (
					p_move
					or (
						p < cx.hir.funcs[i].param_is_var.length().to_int_wrapping()
						and cx.hir.funcs[i].param_is_var[p]
					)
				)
				pid := cx.declare_local(
					cx.hir.funcs[i].param_names[p].clone(),
					cx.hir.funcs[i].param_types[p], pmut
				)
				if p_move and not (p == 0 and is_close_fn) {
					cx.move_params.append(pid)
				}
			}

			cx.hir.funcs[i].nodes_from = cx.hir.tags.length().to_uint32() or 0

			if not cx.hir.funcs[i].is_extern {
				cx.body_block = cx.body_nodes[i]

				checked_body := check_block(cx, mod.ast, cx.body_nodes[i])
				cx.hir.funcs[i].body = checked_body
				if not mod.is_stdlib {
					check_hir_fallthrough(cx, i, mod.ast, cx.body_nodes[i])
				}
				report_unfixed_cases(cx)
			}

			cx.type_subst = Map[String, UInt32]()
			if not cx.hir.funcs[i].is_extern {
				cx.record_unwind_closes(
					i.to_uint32() or 0, cx.hir.funcs[i].span.clone()
				)
			}
			cx.hir.funcs[i].nodes_to = cx.hir.tags.length().to_uint32() or 0
			cx.hir.funcs[i].purity = cx.current_purity
			cx.hir.funcs[i].local_names = cx.local_names.clone()
			cx.hir.funcs[i].local_spans = cx.local_spans.clone()
			cx.hir.funcs[i].local_types = cx.local_types.clone()
			cx.hir.funcs[i].local_mut = cx.local_mut.clone()
			cx.hir.funcs[i].local_temp = cx.local_temp.clone()
			cx.hir.funcs[i].local_is_ptr = cx.local_is_ptr.clone()
		}

		synthesize_map_key_hooks(cx)
		synthesize_pending_iface_boxes(cx)
		if head < cx.pending_funcs.length().to_int_wrapping() { continue }
		if specialised { break }

		// What the program reaches is checked; now the generics nothing instantiates,
		// without reporting on them.
		specialised = true
		kept = cx.hir.diags.length().to_int_wrapping()
		funcs_kept = cx.hir.funcs.length().to_int_wrapping()
		loaded = -1

		// A program's generics are checked in every module of its own: a mistake in one
		// is reported though nothing calls it. Tooling asks for one module only, and
		// hears nothing of it.
		for mi in 0..graph.modules.length().to_int_wrapping() {
			if focus >= 0 and mi != focus { continue }
			if focus < 0 and graph.modules[mi].is_stdlib { continue }

			cx.scope_mod = mi

			generics := specialise_unused_generics(cx, mi)
			cx.pending_funcs.extend(generics)
		}
	}

	if focus >= 0 {
		cx.hir.diags.truncate(kept.to_uint64_wrapping())
	} else if cx.hir.diags.length().to_int_wrapping() > kept {
		var abstract_keys = Set[String]()

		for di in kept..cx.hir.diags.length().to_int_wrapping() {
			dg := cx.hir.diags[di]
			abstract_keys.add(f"{dg.span.file}:{dg.span.start}:{dg.code}")
		}

		var di = kept - 1

		while di >= 0 {
			dg := cx.hir.diags[di]
			if abstract_keys.contains(f"{dg.span.file}:{dg.span.start}:{dg.code}") {
				void cx.hir.diags.remove(di.to_uint64_wrapping())
			}
			di -= 1
		}
	}

	// Mark abstract generic specializations so ownership checking inspects them
	// while MIR lowering skips emitting code for them.
	if focus < 0 {
		for fi in funcs_kept..cx.hir.funcs.length().to_int_wrapping() {
			cx.hir.funcs[fi].is_abstract = true
		}
	}

	if include_tests {
		cx.hir.test_names = test_names
		synthesize_test_main(
			cx, test_fids, test_mods, test_per, run_files, run_plain, run_bench,
			mod_fixtures
		)
	}

	// The runtime's cancel state, which lowering tests after a call that may park.
	here := cx.hir.spans[0].clone()
	void cx.runtime_fn("msrt_unwinding", [], TY_BOOL, here.clone())
	void cx.runtime_fn("msrt_unwinding_pause", [], TY_VOID, here.clone())
	void cx.runtime_fn("msrt_unwinding_resume", [], TY_VOID, here.clone())
	void cx.runtime_fn("msrt_shield_enter", [], TY_VOID, here.clone())
	void cx.runtime_fn("msrt_shield_exit", [], TY_VOID, here.clone())
	void cx.runtime_fn("msrt_panic", [TY_STRING], TY_VOID, here.clone())
	void cx.runtime_fn("msrt_c_callback_enter", [], TY_VOID, here.clone())
	void cx.runtime_fn("msrt_c_errno", [], TY_INT32, here.clone())
	void cx.runtime_fn("msrt_c_last_error", [], TY_UINT32, here)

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
			stop := if mod.source.view_bytes().get(
				at.start.to_int().to_uint64_wrapping()
			) == 123 {
				at.end
			} else {
				mod.ast.span(decl).end
			}
			bodies.append(at.file)
			bodies.append(at.start)
			bodies.append(stop)
		}

		for decl in mod.ast.decls {
			if mod.ast.tag(decl) != NK_CONST_DECL { continue }

			ex := mod.ast.rhs(decl).to_int()
			if mod.ast.extra[ex + 1] == AST_NONE { continue }

			body := mod.ast.extra[ex + 2]
			if body == AST_NONE { continue }

			at := mod.ast.span(body)
			bodies.append(at.file)
			bodies.append(at.start)
			bodies.append(mod.ast.span(decl).end)
		}
	}

	is_std := graph.modules.map(m => m.is_stdlib)
	check_decimal_imports(cx, graph)
	report_finite_functions(cx, is_std.map(s => not s))
	cx.report_unread_bindings(is_std)

	// The ownership pass runs only on a program that has no other error.
	if cx.hir.diags.any(d => not d.late) {
		cx.hir.diags = cx.hir.diags.filter(d => not d.late)
	}
	order_diagnostics(cx.hir.diags, bodies)
	attach_message_fixes(cx.hir.diags, graph)
	return cx.hir
}
