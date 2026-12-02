// ms: allow_effect std.fs.read

// Checks the generics of one module that nothing instantiates.
//
// The checker specialises a generic where it is used, so an unused generic body is
// never visited and tooling finds no types in it. Here each such generic is specialised
// once, each type parameter standing for a type of its own that has no members (`T`),
// or for the first primitive its bound lists. Only tooling asks for this: the
// specialisations are never lowered.
import (
	instantiate_func, instantiate_struct, resolve_type_node from "./check_expr.ms",
	Checker from "./check_state.ms",
	HirStruct from "./hir.ms",
	TY_ERROR, TY_STRUCT_BASE from "./types.ms",
	AST_NONE, Ast, NK_FN_DECL, TypeParamInfo from "@syntax/ast.ms",
)

fn type_variable(var cx Checker, name String, mi Int) UInt32 {
	sid := cx.hir.structs.length().to_uint32() or 0
	cx.hir.structs.append(HirStruct(sid, name.clone(), [], [], is_iface: true))
	cx.iface_types[TY_STRUCT_BASE + sid] = true
	cx.struct_decl_nodes.append(AST_NONE)
	cx.struct_mod_ids.append(mi)
	cx.struct_method_decls.append([])
	return TY_STRUCT_BASE + sid
}

// What a type parameter stands for: the first primitive of its bound, else a type
// variable.
fn argument(var cx Checker, ast Ast, info TypeParamInfo, mi Int) UInt32 {
	for bound in info.bounds {
		found := resolve_type_node(cx, ast, bound)
		if found != TY_ERROR and found < TY_STRUCT_BASE { return found }
	}

	return type_variable(cx, info.name, mi)
}

fn arguments(var cx Checker, ast Ast, decl UInt32, mi Int) List[UInt32] {
	return ast.type_param_info(decl).map(info => argument(cx, ast, info, mi))
}

fn has_instance(keys List[String], index Int) Bool {
	prefix := f"{index}__"
	return keys.any(k => k.starts_with(prefix))
}

// Specialises each generic struct and function of module `mi` that has no instance yet;
// returns the functions that gives, for the caller to check.
export fn specialise_unused_generics(var cx Checker, mi Int) List[UInt32] {
	ast := cx.mod_asts[mi].clone()
	first := cx.hir.funcs.length()
	structs := cx.mono_structs.keys().clone()
	funcs := cx.mono_funcs.keys().clone()

	for sid in 0..cx.struct_decl_nodes.length() {
		decl := cx.struct_decl_nodes[sid]
		if decl == AST_NONE or cx.struct_mod_ids[sid] != mi { continue }
		if cx.hir.structs[sid].is_iface or has_instance(structs, sid) { continue }
		if ast.type_params(decl).is_empty() { continue }

		void instantiate_struct(cx, sid.to_uint32() or 0, arguments(cx, ast, decl, mi))
	}

	for fid in 0..cx.fn_decl_nodes.length() {
		decl := cx.fn_decl_nodes[fid]
		if decl == AST_NONE or cx.body_mod_ids[fid] != mi { continue }
		if not cx.fn_substs[fid].is_empty() or has_instance(funcs, fid) { continue }
		if ast.tag(
			decl
		) != NK_FN_DECL or ast.receiver_type_param_count(
			decl
		) > 0 { continue }
		if ast.type_params(decl).is_empty() { continue }

		void instantiate_func(cx, fid.to_uint32() or 0, arguments(cx, ast, decl, mi))
	}

	return (first..cx.hir.funcs.length()).map(fid => fid.to_uint32() or 0)
}
