// The name scope each project module is checked in.
import (
	ConstDeclRef, ModuleScope from "./check_state.ms",
	TY_ERROR, TY_STRUCT_BASE from "./types.ms",
	ProjectGraph from "@syntax/graph.ms",
)

export fn module_fn_scope(
	graph &ProjectGraph, mi Int, mod_fns &List[Map[String, UInt32]]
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
export fn module_scope(
	error_ty UInt32, graph &ProjectGraph, mi Int, mod_structs,
	mod_enums &List[Map[String, UInt32]], mod_consts &List[Map[String, Int]],
	mod_const_types &List[Map[String, UInt32]],
	mod_const_exprs &List[Map[String, ConstDeclRef]],
	mod_aliases &List[Map[String, UInt32]]
) ModuleScope {
	mod := graph.modules[mi]
	var scope = ModuleScope(
		structs: load_import_structs(graph, mi, mod_structs),
		enums: load_import_structs(graph, mi, mod_enums),
		consts: mod_consts[mi].clone(), const_types: mod_const_types[mi].clone(),
		const_exprs: mod_const_exprs[mi].clone(),
		aliases: load_import_structs(graph, mi, mod_aliases)
	)
	if error_ty != TY_ERROR and scope.structs.get("Error") == null {
		scope.structs["Error"] = error_ty - TY_STRUCT_BASE
	}

	for j in 0..graph.modules.length().to_int_wrapping() {
		if not graph.modules[j].is_stdlib { continue }

		if graph.modules[j].path.ends_with("core/core.ms") {
			for pname in [
				"Equal", "Comparable", "Hashable", "Clonable", "Data", "Stringable",
				"Closeable", "Writable", "Iterator"
			] {
				if scope.structs.get(pname) == null {
					sid := mod_structs[j].get(pname)
					if sid != null { scope.structs[pname.clone()] = sid }
				}
			}

			continue
		}

		if not graph.modules[j].path.ends_with("collections/collections.ms") {
			continue
		}

		for pname in ["MapEntry", "ListEntry"] {
			if scope.structs.get(pname) == null {
				sid := mod_structs[j].get(pname)
				if sid != null { scope.structs[pname.clone()] = sid }
			}
		}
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

export fn load_import_structs(
	graph &ProjectGraph, mi Int, mod_structs &List[Map[String, UInt32]]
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
