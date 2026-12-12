// The checker's type and target facts for a module's AST nodes: rules read them
// directly from `HirModule.ast_nodes` and `HirModule.ast_decls` by AST node id,
// without any span-keyed index or per-module HIR cloning.
import (
	HirFunc, HirModule from "@hir/hir.ms",
	type_show from "@hir/type_show.ms",
	TY_ENUM_BASE, TY_ERROR, TY_STRUCT_BASE from "@hir/types.ms",
)

// Project-wide type metadata (enums, closer types, and unflushed resource methods)
// computed once per checked project and borrowed by the typed lint rules.
export type TypeMeta {
	// The project's enums by shown name: their case names and, per case, the shown type
	// of each payload field; and every struct and enum name.
	cases Map[String, List[String]] = Map[String, List[String]]()
	payloads Map[String, List[List[String]]] = Map[String, List[List[String]]]()
	type_names Set[String] = Set[String]()
	// The struct types that are promises: `Promise[T]` is a standard-library struct.
	promises Set[UInt32] = Set[UInt32]()
	// The type names (without type arguments) that a `move` method `close() T!` ends
	// and that also have a `flush() T!` or `commit() T!`: the method each needs before
	// it ends.
	unflushed Map[String, String] = Map[String, String]()
}

// A no-argument method that returns a Result: its receiver's type name without
// arguments and its name. `m0__Sink__flush` is `Sink`, `flush`.
type ResultMethod {
	owner, name String
}

fn result_method(hir &HirModule, func &HirFunc) ResultMethod? {
	if (
		func.param_types.length() != 1
		or not type_show(hir, func.ret_type).ends_with("!")
	) {
		return null
	}

	pieces := func.name.split("__")
	if pieces.length() < 3 { return null }

	shown := type_show(hir, func.param_types[0])
	base := shown.index_of("[") or shown.length()
	return ResultMethod(
		shown.slice(0, base).clone(), pieces[pieces.length() - 1].clone()
	)
}

// The type names (without type arguments) that a `move` method `close()` returning a
// Result ends.
export fn closer_types(hir &HirModule) Set[String] {
	var closers = Set[String]()

	for func in hir.funcs {
		found := result_method(hir, func)
		if found != null and func.recv_move and found.name == "close" {
			closers.add(found.owner.clone())
		}
	}

	return closers
}

fn unflushed_methods(hir &HirModule) Map[String, String] {
	var methods = Map[String, String]()

	for func in hir.funcs {
		found := result_method(hir, func)
		if found == null { continue }

		if found.name == "flush" {
			methods[found.owner.clone()] = "flush"
		} else if found.name == "commit" and not methods.contains(found.owner) {
			methods[found.owner.clone()] = "commit"
		}
	}

	var result = Map[String, String]()

	for owner in closer_types(hir) {
		method := methods.get(owner)
		if method != null { result[owner.clone()] = method.clone() }
	}

	return result
}

// Project-wide type metadata built once from the checked HIR.
export fn type_meta(hir &HirModule) TypeMeta {
	var cases = Map[String, List[String]]()
	var payloads = Map[String, List[List[String]]]()
	var type_names = Set[String]()
	var promises = Set[UInt32]()
	var unflushed = unflushed_methods(hir)

	for sid in 0..hir.structs.length().to_int_wrapping() {
		ty := TY_STRUCT_BASE + (sid.to_uint32() or 0)
		shown := type_show(hir, ty)
		type_names.add(shown.clone())
		if shown.starts_with("Promise[") { promises.add(ty) }
	}

	for eid in 0..hir.enums.length().to_int_wrapping() {
		def := hir.enums[eid]
		name := type_show(hir, TY_ENUM_BASE + (eid.to_uint32() or 0))
		type_names.add(name.clone())
		cases[name.clone()] = def.case_names.clone()
		payloads[name] = def.case_field_types.map(
			fields => fields.map(ty => type_show(hir, ty))
		)
	}

	return TypeMeta(
		cases: cases, payloads: payloads, type_names: type_names, promises: promises,
		unflushed: unflushed
	)
}

// The type of AST node `node` in `file` as the checker shows it, or "" when none was
// recorded.
export fn type_of_node(hir &HirModule, file, node UInt32) String {
	ty := hir.type_of_ast(file, node)
	if ty == TY_ERROR { return "" }

	return type_show(hir, ty)
}

// The checker's type id of AST node `node` in `file`, or `TY_ERROR` when none was
// recorded.
export fn type_id_of_node(hir &HirModule, file, node UInt32) UInt32 {
	ty := hir.type_of_ast(file, node)
	return if ty == 0 { TY_ERROR } else { ty }
}

// The HIR tag of AST node `node` in `file`, or 0 when none was recorded.
export fn tag_of_node(hir &HirModule, file, node UInt32) UInt8 {
	return hir.tag_of_ast(file, node)
}

// The function the call AST node `node` in `file` calls, or `null`.
export fn callee_of_node(hir &HirModule, file, node UInt32) UInt32? {
	return hir.callee_of_ast(file, node)
}

// The function declared by AST node `decl` in `file`, or `null`.
export fn decl_of_node(hir &HirModule, file, decl UInt32) UInt32? {
	return hir.decl_of_ast(file, decl)
}
