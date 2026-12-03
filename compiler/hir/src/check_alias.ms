// Type aliases: `type Rows = List[Int]`, `type Maybe[T] = T?`.
//
// An alias is another name for its target, so the checker keeps no type for the alias
// itself. Each alias gets an entry here when its module is registered; resolving a
// written use (`resolve_alias_use` in `check_expr.ms`, which owns type nodes) reads the
// target in the alias's own module, over the alias's parameters bound to the written
// arguments, and `begin_alias` / `finish_alias` catch an alias that names itself.
import (
	AliasInfo, Checker from "./check_state.ms",
	Ast, NK_TYPE_ALIAS from "@syntax/ast.ms",
)

// Gives every alias of module `mi` an entry and returns their ids by name.
export fn register_module_aliases(var cx Checker, mi Int, ast Ast) Map[String, UInt32] {
	var scope = Map[String, UInt32]()

	for decl in ast.decls {
		if ast.tag(decl) != NK_TYPE_ALIAS { continue }

		name := ast.strings.get(ast.lhs(decl)).clone()
		id := cx.aliases.length().to_uint32() or 0
		cx.aliases.append(
			AliasInfo(
				name.clone(),
				mi,
				decl,
				ast.type_params(decl),
				false,
				false,
			)
		)
		scope[name] = id
	}

	return scope
}

// Whether the alias is being resolved, so a use of it inside its own target is a cycle.
export fn alias_is_resolving(
	cx Checker,
	id UInt32,
) Bool => (cx.aliases[id.to_int()].resolving)

export fn begin_alias(var cx Checker, id UInt32) Void {
	cx.aliases[id.to_int()].resolving = true
}

// Records the alias's target; an alias with parameters resolves again at each use.
export fn finish_alias(var cx Checker, id, ty UInt32) Void {
	cx.aliases[id.to_int()].resolving = false
	if not cx.aliases[id.to_int()].params.is_empty() { return }

	cx.aliases[id.to_int()].ty = ty
	cx.aliases[id.to_int()].resolved = true
}

// The target of an alias with no parameters once it has resolved.
export fn resolved_alias(cx Checker, id UInt32) UInt32? {
	if not cx.aliases[id.to_int()].resolved { return null }
	return cx.aliases[id.to_int()].ty
}
