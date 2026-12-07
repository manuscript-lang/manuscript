// Registers a project's struct and enum types.
import (
	check_c_structs, is_c_module from "./c_ops.ms",
	register_module_aliases from "./check_alias.ms",
	eval_const_int from "./check_const.ms",
	check_alias_decl, populate_enum_cases, resolve_type_node from "./check_expr.ms",
	report_finite_types from "./check_finite.ms",
	module_scope from "./check_project_scope.ms",
	Checker, ConstDeclRef, MethodDeclRef from "./check_state.ms",
	HIR_NONE, HirEnum, HirStruct from "./hir.ms",
	check_default_type_param_order,
	check_type_node_unknowns,
	check_type_node_value_types from "./resolve_diag.ms",
	is_intrinsic_name, is_prelude_type_name from "./resolve_prelude.ms",
	TY_ERROR, TY_INT, TY_STRUCT_BASE from "./types.ms",
	native_data_types,
	native_intrinsic_types,
	native_repr_words,
	native_reprs from "@natives/native_sigs.ms",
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
	ProjectGraph from "@syntax/graph.ms",
	Span from "@syntax/span.ms",
)

fn is_ident_byte(b UInt8) Bool {
	v := b.to_int()
	return (
		(v >= 65 and v <= 90)
		or (v >= 97 and v <= 122)
		or (v >= 48 and v <= 57)
		or v == 95
	)
}

fn step_back_keyword(source String, pos Int, kw String) Int {
	if pos > source.length() { return -1 }

	bytes := source.view_bytes()
	var i = pos

	while i > 0 {
		b := bytes.get(i - 1).to_int()
		if b != 32 and b != 9 and b != 10 and b != 13 { break }

		i -= 1
	}

	klen := kw.length()
	if i < klen { return -1 }

	start := i - klen
	if source.slice(start, i) != kw { return -1 }
	if start > 0 and is_ident_byte(bytes.get(start - 1)) { return -1 }

	return start
}

// Rewinds a declaration span from `fn`/`type` back to its leading `extern`
// (and `export`, if present) keyword so diagnostics point at the declaration start.
export fn extern_decl_span(source String, span Span) Span {
	var start = span.start.to_int()
	ext := step_back_keyword(source, start, "extern")

	if ext >= 0 {
		start = ext

		exp := step_back_keyword(source, start, "export")
		if exp >= 0 { start = exp }
	}

	u := start.to_uint32() or span.start
	return Span(span.file, u, u)
}

export fn register_project_structs(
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

				if not is_std {
					check_default_type_param_order(
						cx,
						graph.modules[mi].source,
						ast,
						decl,
						0,
					)
					if is_prelude_type_name(sname) or is_intrinsic_name(sname) { continue }
				}

				if (
					not is_std
					and (
						tag == NK_EXTERN_TYPE
						or (
							tag == NK_TYPE_DECL
							and ast.is_extern_decl(decl)
						)
					)
				) {
					sp := extern_decl_span(graph.modules[mi].source, ast.span(decl))
					if not ast.type_params(decl).is_empty() {
						cx.report(
							sp.clone(),
							"MS3000",
							f"extern type {sname} cannot be generic; declare one extern type per native handle",
						)
					}
				}

				mangled := f"m{mi}__{sname}"
				sid := cx.hir.structs.length().to_uint32() or 0
				mod_structs[mi][sname.clone()] = sid

				extern_type_has_fields := (
					tag == NK_TYPE_DECL
					and ast.is_extern_decl(decl)
					and (
						ast.extra[
							ast.rhs(decl).to_int() + 1
						] > 0
						or ast.is_union_decl(decl)
					)
				)
				is_opaque_extern := (
					tag == NK_EXTERN_TYPE
					or (
						tag == NK_TYPE_DECL
						and ast.is_extern_decl(decl)
						and not extern_type_has_fields
					)
				)

				if (
					ast.is_union_decl(decl)
					and ast.extra[ast.rhs(decl).to_int() + 1] == 0
				) {
					sp := extern_decl_span(graph.modules[mi].source, ast.span(decl))
					cx.report(
						sp,
						"MS3000",
						f"extern union {sname} must have at least one field",
					)
				}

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
						is_opaque: ast.is_opaque(decl),
						// `CMemory[T]` of @std/c.ms: its bodiless operations are the compiler's.
						is_c_memory: sname == "CMemory"
						and is_c_module(graph, mi),
						// `CFn[F]` of @std/c.ms: a C function pointer.
						is_c_fn: sname == "CFn" and is_c_module(graph, mi),
						// An `extern type` with fields is a C struct.
						is_c_struct: extern_type_has_fields,
						is_c_packed: ast.is_packed_decl(decl),
						is_c_union: ast.is_union_decl(decl),
					)
				)

				if is_opaque_extern {
					// A user extern type is a C pointer: the standard library's
					// layouts, looked up by name, do not apply to it.
					words := if is_std { repr_words.get(sname) } else { null }

					// An extern type with no `ms-repr` line is a runtime object handle:
					// one word the runtime owns, passed to it by value.
					if words == null or (words == 1 and reprs.get(sname) == "value") {
						// One word the runtime owns, passed to it by value.
						cx.hir.structs[sid.to_int()].field_names = ["word"]
						cx.hir.structs[sid.to_int()].field_types = [TY_INT]
						cx.hir.structs[sid.to_int()].is_word = true

						// One the program declares, and the standard library's C
						// pointer `Ptr[T]` (@std/c.ms), is a C pointer: C owns it, so
						// it is never dropped.
						in_c := is_c_module(graph, mi)
						cx.hir.structs[sid.to_int()].is_foreign = not is_std or in_c

						// A `Ptr` is an address: it copies like a number.
						cx.hir.structs[sid.to_int()].is_c_ptr = in_c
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

				if not is_std {
					check_default_type_param_order(
						cx,
						graph.modules[mi].source,
						ast,
						decl,
						0,
					)
					if is_prelude_type_name(ename) or is_intrinsic_name(ename) { continue }
				}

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
						is_opaque: ast.is_opaque(decl),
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
				eid := mod_enums[mi].get(ename)
				if eid == null { continue }

				populate_enum_cases(cx, mod.ast, decl, eid)
				continue
			}

			if tag == NK_TYPE_ALIAS {
				if not mod.is_stdlib {
					check_default_type_param_order(cx, mod.source, mod.ast, decl, 0)
				}

				aname := mod.ast.strings.get(mod.ast.lhs(decl))

				if mod.ast.is_union_type(mod.ast.rhs(decl)) {
					var members = List[String]()
					collect_union_member_names(mod.ast, mod.ast.rhs(decl), members)
					if not members.is_empty() {
						cx.type_sets[aname.clone()] = members
					}
				}

				aid := mod_aliases[mi].get(aname)

				if aid != null {
					if not mod.is_stdlib and mod.ast.type_params(decl).is_empty() {
						check_type_node_unknowns(cx, mod.ast, mod.ast.rhs(decl))
						if not mod.ast.is_union_type(mod.ast.rhs(decl)) {
							check_type_node_value_types(cx, mod.ast, mod.ast.rhs(decl))
						}
					}

					check_alias_decl(cx, aid)
				}

				continue
			}

			if tag != NK_TYPE_DECL { continue }

			sname := mod.ast.strings.get(mod.ast.lhs(decl)).clone()
			is_gen := not mod.ast.type_params(decl).is_empty()
			sid := mod_structs[mi].get(sname)
			if sid == null { continue }

			ex := mod.ast.rhs(decl).to_int()
			fc := mod.ast.extra[ex + 1].to_int()
			var fnames = List[String]()
			var ftypes = List[UInt32]()
			var fdefs = List[UInt32]()
			var fborrows = List[Bool]()
			var fi = 0
			prev_arr := cx.allow_c_array
			cx.allow_c_array = mod.ast.is_extern_decl(decl)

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

				if not mod.is_stdlib and ft_node != AST_NONE {
					if not is_gen {
						check_type_node_unknowns(cx, mod.ast, ft_node)
					}
					check_type_node_value_types(cx, mod.ast, ft_node)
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

			cx.allow_c_array = prev_arr
			if fc == 0 and mod.ast.is_extern_decl(decl) { continue }

			cx.hir.structs[sid.to_int()].field_names = fnames
			cx.hir.structs[sid.to_int()].field_types = ftypes
			cx.hir.structs[sid.to_int()].field_defaults = fdefs
			cx.hir.structs[sid.to_int()].field_borrows = fborrows
		}
	}

	check_c_structs(cx, graph)
}

fn collect_union_member_names(ast Ast, node UInt32, var out List[String]) Void {
	if node == AST_NONE { return }

	if ast.is_union_type(node) {
		ex := ast.rhs(node).to_int()
		collect_union_member_names(ast, ast.extra[ex], out)
		collect_union_member_names(ast, ast.extra[ex + 1], out)
		return
	}

	if ast.lhs(node) != 0 {
		out.append(ast.strings.get(ast.lhs(node)).clone())
	}
}
