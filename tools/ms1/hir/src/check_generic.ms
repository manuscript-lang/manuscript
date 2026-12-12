// Checks the generics of one module that nothing instantiates.
//
// The checker specialises a generic where it is used, so an unused generic body is
// never visited and tooling finds no types in it. Here each such generic is specialised
// once, each type parameter standing for a type of its own that has no members (`T`),
// or for the first primitive its bound lists. Only tooling asks for this: the
// specialisations are never lowered.
import (
	cached_type_set from "./check_bounds.ms",
	instantiate_func,
	instantiate_method,
	instantiate_struct,
	resolve_type_node from "./check_expr.ms",
	Checker from "./check_state.ms",
	intern_set_ty from "./check_types.ms",
	HirStruct from "./hir.ms",
	TY_BOOL,
	TY_ERROR,
	TY_FLOAT32,
	TY_FLOAT64,
	TY_INT,
	TY_INT16,
	TY_INT32,
	TY_INT8,
	TY_STRING,
	TY_STRUCT_BASE,
	TY_UINT16,
	TY_UINT32,
	TY_UINT64,
	TY_UINT8 from "./types.ms",
	AST_NONE, Ast, NK_FN_DECL, TypeParamInfo from "@syntax/ast.ms",
)

fn primitive_type_by_name(name &String) UInt32 {
	if name == "Int" or name == "Int64" { return TY_INT }
	if name == "Int8" { return TY_INT8 }
	if name == "Int16" { return TY_INT16 }
	if name == "Int32" { return TY_INT32 }
	if name == "UInt8" { return TY_UINT8 }
	if name == "UInt16" { return TY_UINT16 }
	if name == "UInt32" { return TY_UINT32 }
	if name == "UInt64" or name == "UInt" { return TY_UINT64 }
	if name == "Float" or name == "Float64" { return TY_FLOAT64 }
	if name == "Float32" { return TY_FLOAT32 }
	if name == "Bool" { return TY_BOOL }
	if name == "String" { return TY_STRING }

	return TY_ERROR
}

fn type_set_first_primitive(var cx &Checker, bname &String) UInt32 {
	members := cached_type_set(cx, bname)

	for m in members {
		pt := primitive_type_by_name(m)
		if pt != TY_ERROR { return pt }
	}

	return TY_ERROR
}

export fn type_variable(
	var cx &Checker, name &String, mi Int, unbounded Bool, is_data Bool = false
) UInt32 {
	sid := cx.hir.structs.length().to_uint32() or 0
	cx.hir.structs.append(HirStruct(
		sid, name.clone(), [], [], is_iface: true, unbounded: unbounded,
		is_data: is_data
	))
	cx.iface_types[TY_STRUCT_BASE + sid] = true
	cx.struct_decl_nodes.append(AST_NONE)
	cx.struct_mod_ids.append(mi)
	cx.struct_method_decls.append([])
	return TY_STRUCT_BASE + sid
}

fn is_builtin_contract_bound(name &String) Bool => (
	name == "Equal" or name == "Comparable" or name == "Hashable" or name == "Clonable"
	or name == "Data"
)

// What a type parameter stands for: the first primitive of its bound (or `Int` for
// `Numeric`), else the first interface it must implement (its members are what the body
// may use), else a type variable carrying whether it has `Data` or no bounds.
fn argument_with_extra(
	var cx &Checker, ast &Ast, info &TypeParamInfo, extra_mi Int,
	extra_bounds &List[UInt32], tparam_names &Set[String], mi Int
) UInt32 {
	var has_data = false
	var has_valid_bound = false
	var bound_names = List[String]()

	for bound in info.bounds {
		bname := ast.strings.get(ast.lhs(bound))
		if tparam_names.contains(bname) { continue }

		has_valid_bound = true
		if bname == "Numeric" { return TY_INT }

		ts_prim := type_set_first_primitive(cx, bname)
		if ts_prim != TY_ERROR { return ts_prim }

		if bname == "Data" { has_data = true }
		if not bound_names.contains(bname) {
			bound_names.append(bname.clone())
		}

		found := resolve_type_node(cx, ast, bound)
		if found != TY_ERROR and found < TY_STRUCT_BASE { return found }
	}

	if extra_mi >= 0 and extra_mi < cx.mod_asts.length().to_int_wrapping() {
		east := cx.mod_asts[extra_mi].clone()

		for bound in extra_bounds {
			bname := east.strings.get(east.lhs(bound))
			if tparam_names.contains(bname) { continue }

			has_valid_bound = true
			if bname == "Numeric" { return TY_INT }

			ts_prim := type_set_first_primitive(cx, bname)
			if ts_prim != TY_ERROR { return ts_prim }

			if bname == "Data" { has_data = true }
			if not bound_names.contains(bname) {
				bound_names.append(bname.clone())
			}

			found := resolve_type_node(cx, east, bound)
			if found != TY_ERROR and found < TY_STRUCT_BASE { return found }
		}
	}

	for bound in info.bounds {
		bname := ast.strings.get(ast.lhs(bound))
		if tparam_names.contains(bname) or is_builtin_contract_bound(bname) { continue }

		found := resolve_type_node(cx, ast, bound)
		if found != TY_ERROR and cx.iface_types.contains(found) { return found }
	}

	if extra_mi >= 0 and extra_mi < cx.mod_asts.length().to_int_wrapping() {
		east := cx.mod_asts[extra_mi].clone()

		for bound in extra_bounds {
			bname := east.strings.get(east.lhs(bound))
			if tparam_names.contains(bname) or is_builtin_contract_bound(bname) {
				continue
			}

			found := resolve_type_node(cx, east, bound)
			if found != TY_ERROR and cx.iface_types.contains(found) { return found }
		}
	}

	tv := type_variable(cx, info.name, mi, not has_valid_bound, is_data: has_data)
	if not bound_names.is_empty() {
		cx.bounded_var_declared_bounds[tv] = bound_names
	}
	return tv
}

export fn arguments(var cx &Checker, ast &Ast, decl UInt32, mi Int) List[UInt32] {
	infos := ast.type_param_info(decl)
	var tparam_names = Set[String]()
	for info in infos {
		tparam_names.add(info.name.clone())
	}

	var recv_mi = -1
	var recv_infos List[TypeParamInfo] = []

	if ast.tag(decl) == NK_FN_DECL {
		ex := ast.rhs(decl).to_int()
		pcount := ast.extra[ex + 2].to_int()
		recv_idx := ex + 3 + pcount * 2 + 1

		if recv_idx < ast.extra.length().to_int_wrapping() and ast.extra[recv_idx] != 0 {
			rname := ast.strings.get(ast.extra[recv_idx])
			rbase := rname.slice(0, rname.index_of("[") or rname.length())
			sid := cx.struct_id(rbase)

			if (
				sid != null
				and sid.to_int() < cx.struct_decl_nodes.length().to_int_wrapping()
				and cx.struct_decl_nodes[sid.to_int()] != AST_NONE
				and cx.struct_mod_ids[
					sid.to_int()
				] < cx.mod_asts.length().to_int_wrapping()
			) {
				rmi := cx.struct_mod_ids[sid.to_int()]
				recv_infos = cx.mod_asts[rmi].type_param_info(
					cx.struct_decl_nodes[sid.to_int()]
				)
				recv_mi = rmi
			}
		}
	}

	var out = List[UInt32]()

	for k in 0..infos.length().to_int_wrapping() {
		eb := if k < recv_infos.length().to_int_wrapping() {
			recv_infos[k].bounds.clone()
		} else {
			List[UInt32]()
		}
		out.append(
			argument_with_extra(
				cx, ast, infos[k], recv_mi, eb, tparam_names, mi
			)
		)
	}

	return out
}

// Whether a function was made from a generic: its substitution names a type
// parameter, not only `Self`.
fn is_instance(subst &Map[String, UInt32]) Bool => subst.keys().any(k => k != "Self")

fn has_instance(keys &List[String], index Int) Bool {
	prefix := f"{index}__"
	return keys.any(k => k.starts_with(prefix))
}

// The type of `self` in a method of a built-in generic written over `args`: `fn
// List[T].count` is a `List[T]`. Other receivers have a record of their own, and
// specialising it specialises its methods.
fn builtin_receiver(
	var cx &Checker, ast &Ast, decl UInt32, args &List[UInt32]
) UInt32? {
	ex := ast.rhs(decl).to_int()
	at := ex + 3 + ast.extra[ex + 2].to_int() * 2 + 1
	if at >= ast.extra.length().to_int_wrapping() or args.is_empty() { return null }

	name := ast.strings.get(ast.extra[at])
	if name == "List" {
		return cx.intern_list_ty(args[0])
	}
	if name == "Set" { return intern_set_ty(cx, args[0]) }
	if name == "Map" and args.length() > 1 {
		return cx.intern_map_ty(args[0], args[1])
	}

	return null
}

// Specialises each generic struct of module `mi` that has no instance yet and each
// generic function of module `mi` against its abstract type parameters; returns the
// functions that gives, for the caller to check.
export fn specialise_unused_generics(var cx &Checker, mi Int) List[UInt32] {
	ast := cx.mod_asts[mi].clone()
	first := cx.hir.funcs.length()
	structs := cx.mono_structs.keys().clone()

	for sid in 0..cx.struct_decl_nodes.length().to_int_wrapping() {
		decl := cx.struct_decl_nodes[sid]
		if decl == AST_NONE or cx.struct_mod_ids[sid] != mi { continue }
		if cx.hir.structs[sid].is_iface or has_instance(structs, sid) { continue }
		if ast.type_params(decl).is_empty() { continue }

		void instantiate_struct(cx, sid.to_uint32() or 0, arguments(cx, ast, decl, mi))
	}

	for fid in 0..cx.fn_decl_nodes.length().to_int_wrapping() {
		decl := cx.fn_decl_nodes[fid]
		if decl == AST_NONE or cx.body_mod_ids[fid] != mi { continue }
		if ast.tag(decl) != NK_FN_DECL or ast.type_params(decl).is_empty() {
			continue
		}
		if ast.type_params(decl).all(tp => cx.fn_substs[fid].contains(tp)) {
			continue
		}

		args := arguments(cx, ast, decl, mi)

		if ast.receiver_type_param_count(decl) == 0 {
			void instantiate_func(cx, fid.to_uint32() or 0, args)
			continue
		}

		recv := builtin_receiver(cx, ast, decl, args)

		if recv != null {
			void instantiate_method(cx, fid.to_uint32() or 0, args, recv)
		} else if ast.type_param_info(decl).any(i => not i.bounds.is_empty()) {
			ex := ast.rhs(decl).to_int()
			pcount := ast.extra[ex + 2].to_int()
			recv_idx := ex + 3 + pcount * 2 + 1

			if (
				recv_idx < ast.extra.length().to_int_wrapping()
				and ast.extra[recv_idx] != 0
			) {
				rname := ast.strings.get(ast.extra[recv_idx])
				rbase := rname.slice(0, rname.index_of("[") or rname.length())
				sid := cx.struct_id(rbase)

				if sid != null {
					rty := instantiate_struct(cx, sid, args)
					void instantiate_method(cx, fid.to_uint32() or 0, args, rty)
				}
			}
		}
	}

	// Also check type-set methods (`fn Length.size()`) once against their abstract
	// `Self` receiver so diagnostics name `Self` rather than a concrete member.
	for fid in 0..cx.fn_decl_nodes.length().to_int_wrapping() {
		decl := cx.fn_decl_nodes[fid]
		if decl == AST_NONE or cx.body_mod_ids[fid] != mi { continue }
		if cx.body_nodes[fid] != AST_NONE { continue }
		if ast.tag(decl) != NK_FN_DECL { continue }
		if cx.hir.funcs[fid].param_types.is_empty() { continue }
		if not cx.bounded_var_declared_bounds.contains(
			cx.hir.funcs[fid].param_types[0]
		) {
			continue
		}

		ex := ast.rhs(decl).to_int()
		pcount := ast.extra[ex + 2].to_int()
		body_node := ast.extra[ex + 3 + pcount * 2]
		if body_node == AST_NONE { continue }

		cx.hir.funcs.append(cx.hir.funcs[fid].clone())
		cx.hir.funcs[cx.hir.funcs.length() - 1].abstract_self = true
		cx.body_nodes.append(body_node)
		cx.body_mod_ids.append(mi)
		cx.fn_decl_nodes.append(decl)
		cx.fn_substs.append(cx.fn_substs[fid].clone())
	}

	return (first..cx.hir.funcs.length()).map(fid => fid.to_uint32() or 0)
}
