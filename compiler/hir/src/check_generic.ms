// ms: allow_effect std.fs.read

// Checks the generics of one module that nothing instantiates.
//
// The checker specialises a generic where it is used, so an unused generic body is
// never visited and tooling finds no types in it. Here each such generic is specialised
// once, each type parameter standing for a type of its own that has no members (`T`),
// or for the first primitive its bound lists. Only tooling asks for this: the
// specialisations are never lowered.
import (
	instantiate_func,
	instantiate_method,
	instantiate_struct,
	resolve_type_node from "./check_expr.ms",
	Checker from "./check_state.ms",
	intern_set_ty from "./check_types.ms",
	HirStruct from "./hir.ms",
	TY_ERROR, TY_STRUCT_BASE from "./types.ms",
	AST_NONE, Ast, NK_FN_DECL, TypeParamInfo from "@syntax/ast.ms",
)

fn type_variable(var cx Checker, name String, mi Int, unbounded Bool) UInt32 {
	sid := cx.hir.structs.length().to_uint32() or 0
	cx.hir.structs.append(
		HirStruct(
			sid,
			name.clone(),
			[],
			[],
			is_iface: true,
			unbounded: unbounded,
		)
	)
	cx.iface_types[TY_STRUCT_BASE + sid] = true
	cx.struct_decl_nodes.append(AST_NONE)
	cx.struct_mod_ids.append(mi)
	cx.struct_method_decls.append([])
	return TY_STRUCT_BASE + sid
}

// What a type parameter stands for: the first primitive of its bound, else the first
// interface it must implement (its members are what the body may use), else a type
// variable.
fn argument(var cx Checker, ast Ast, info TypeParamInfo, mi Int) UInt32 {
	for bound in info.bounds {
		found := resolve_type_node(cx, ast, bound)
		if found != TY_ERROR and found < TY_STRUCT_BASE { return found }
	}

	for bound in info.bounds {
		found := resolve_type_node(cx, ast, bound)
		if found != TY_ERROR and cx.iface_types.contains(
			found
		) { return found }
	}

	return type_variable(cx, info.name, mi, info.bounds.is_empty())
}

fn arguments(var cx Checker, ast Ast, decl UInt32, mi Int) List[UInt32] {
	return ast.type_param_info(decl).map(info => argument(cx, ast, info, mi))
}

// Whether a function was made from a generic: its substitution names a type
// parameter, not only `Self`.
fn is_instance(subst Map[String, UInt32]) Bool => subst.keys().any(k => k != "Self")

fn has_instance(keys List[String], index Int) Bool {
	prefix := f"{index}__"
	return keys.any(k => k.starts_with(prefix))
}

// The type of `self` in a method of a built-in generic written over `args`: `fn
// List[T].count` is a `List[T]`. Other receivers have a record of their own, and
// specialising it specialises its methods.
fn builtin_receiver(var cx Checker, ast Ast, decl UInt32, args List[UInt32]) UInt32? {
	ex := ast.rhs(decl).to_int()
	at := ex + 3 + ast.extra[ex + 2].to_int() * 2 + 1
	if at >= ast.extra.length() or args.is_empty() { return null }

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
		if is_instance(cx.fn_substs[fid]) or has_instance(funcs, fid) { continue }
		if ast.tag(
			decl
		) != NK_FN_DECL or ast.type_params(
			decl
		).is_empty() { continue }

		args := arguments(cx, ast, decl, mi)

		if ast.receiver_type_param_count(decl) == 0 {
			void instantiate_func(cx, fid.to_uint32() or 0, args)
			continue
		}

		recv := builtin_receiver(cx, ast, decl, args)
		if recv != null { void instantiate_method(cx, fid.to_uint32() or 0, args, recv) }
	}

	return (first..cx.hir.funcs.length()).map(fid => fid.to_uint32() or 0)
}
