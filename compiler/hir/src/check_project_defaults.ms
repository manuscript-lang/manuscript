// ms: allow_effect std.fs.read

// Checks default values and synthesizes defaults for a type.
import (
	check_expr, check_expr_expected from "./check_expr.ms",
	Checker from "./check_state.ms",
	coerce_expr from "./check_types.ms",
	HIR_NONE,
	HK_BOOL_LIT,
	HK_INT_LIT,
	HK_LIST_NEW,
	HK_MAP_NEW,
	HK_NULL,
	HK_STRUCT_INIT,
	HK_STR_LIT from "./hir.ms",
	check_type_node_unknowns from "./resolve_diag.ms",
	type_show from "./type_show.ms",
	TY_BOOL,
	TY_ERROR,
	TY_STRING,
	enum_idx,
	is_enum_ty,
	is_int_type,
	is_list_ty,
	is_map_ty,
	is_nullable_ty,
	is_struct_ty,
	struct_idx from "./types.ms",
	AST_NONE, Ast from "@syntax/ast.ms",
	Module from "@syntax/graph.ms",
	Span from "@syntax/span.ms",
)

export fn check_default_val(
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

export fn mangle_project_fn(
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
export fn check_signature_unknowns(var cx Checker, mod Module, decl, node UInt32) Void {
	saved := cx.type_subst.clone()
	for tp in mod.ast.type_params(decl) {
		cx.type_subst[tp.clone()] = TY_ERROR
	}
	check_type_node_unknowns(cx, mod.ast, node)
	cx.type_subst = saved
}
