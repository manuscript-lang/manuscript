// Pass 1: builds an immutable WorkspaceIndex of every module's declarations,
// types, methods, constants, and validated imports.
import (
	TypePool, type_pool_new from "./types.ms",
	NK_CONST_DECL,
	NK_ENUM_DECL,
	NK_EXTERN_TYPE,
	NK_FN_DECL,
	NK_INTERFACE_DECL,
	NK_TYPE_ALIAS,
	NK_TYPE_DECL from "@syntax/ast.ms",
	Module, ProjectGraph from "@syntax/graph.ms",
)

export SYM_FN UInt8 := 1
export SYM_TYPE UInt8 := 2
export SYM_ENUM UInt8 := 3
export SYM_INTERFACE UInt8 := 4
export SYM_CONST UInt8 := 5
export SYM_EXTERN_TYPE UInt8 := 6
export SYM_ALIAS UInt8 := 7

export type SymbolEntry {
	kind UInt8
	exported Bool
	mod_id, decl_node, type_id UInt32
}

export type ImportedRef {
	mod_id UInt32
	orig String
}

export type ModuleSymbols {
	mod_id UInt32
	path String
	decls Map[String, SymbolEntry]
	methods Map[String, List[String]]
	fields Map[String, List[String]]
	enum_cases Map[String, List[String]]
	imports Map[String, ImportedRef]
}

export type WorkspaceIndex {
	modules List[ModuleSymbols]
	types TypePool
	diags List[String]
}

fn collect_module_symbols(mod Module, var pool TypePool) ModuleSymbols {
	ast := mod.ast
	var decls = Map[String, SymbolEntry]()
	var methods = Map[String, List[String]]()
	var fields = Map[String, List[String]]()
	var enum_cases = Map[String, List[String]]()

	for d in ast.decls {
		tag := ast.tag(d)

		if tag == NK_FN_DECL {
			name := ast.strings.get(ast.lhs(d)).clone()
			ex := ast.rhs(d).to_int()
			flags := ast.extra[ex + 1]
			pc := ast.extra[ex + 2].to_int()
			recv_idx := ex + 3 + pc * 2 + 1
			recv_id := if recv_idx < ast.extra.length() { ast.extra[recv_idx] } else { 0 }

			if recv_id != 0 {
				recv := ast.strings.get(recv_id).clone()
				existing := methods.get(recv)
				var list = List[String]()
				if existing != null { list = existing.clone() }
				list.append(name)
				methods.add(recv, list)
			} else {
				decls.add(
					name,
					SymbolEntry(
						kind: SYM_FN,
						exported: (flags % 2) == 1,
						mod_id: mod.id,
						decl_node: d,
						type_id: 0,
					),
				)
			}
		} else if tag == NK_TYPE_DECL {
			name := ast.strings.get(ast.lhs(d)).clone()
			ex := ast.rhs(d).to_int()
			flags := ast.extra[ex]
			fc := ast.extra[ex + 1].to_int()
			var fnames = List[String]()
			var fi = 0

			while fi < fc {
				fnames.append(ast.strings.get(ast.extra[ex + 2 + fi * 3]).clone())
				fi += 1
			}

			fields.add(name.clone(), fnames)

			tid := pool.nominal(mod.id, name)
			decls.add(
				name,
				SymbolEntry(
					kind: SYM_TYPE,
					exported: (flags % 2) == 1,
					mod_id: mod.id,
					decl_node: d,
					type_id: tid,
				),
			)
		} else if tag == NK_ENUM_DECL {
			name := ast.strings.get(ast.lhs(d)).clone()
			ex := ast.rhs(d).to_int()
			flags := ast.extra[ex]
			cc := ast.extra[ex + 1].to_int()
			var cnames = List[String]()
			var cursor = ex + 2

			for _i in 0..cc {
				if cursor + 1 >= ast.extra.length() { break }

				cnames.append(ast.strings.get(ast.extra[cursor]).clone())

				cnt := ast.extra[cursor + 1].to_int()
				cursor += 2 + cnt * 2
			}

			enum_cases.add(name.clone(), cnames)

			tid := pool.nominal(mod.id, name)
			decls.add(
				name,
				SymbolEntry(
					kind: SYM_ENUM,
					exported: (flags % 2) == 1,
					mod_id: mod.id,
					decl_node: d,
					type_id: tid,
				),
			)
		} else if tag == NK_INTERFACE_DECL {
			name := ast.strings.get(ast.lhs(d)).clone()
			ex := ast.rhs(d).to_int()
			flags := ast.extra[ex]
			tid := pool.nominal(mod.id, name)
			decls.add(
				name,
				SymbolEntry(
					kind: SYM_INTERFACE,
					exported: (flags % 2) == 1,
					mod_id: mod.id,
					decl_node: d,
					type_id: tid,
				),
			)
		} else if tag == NK_EXTERN_TYPE {
			name := ast.strings.get(ast.lhs(d)).clone()
			tid := pool.nominal(mod.id, name)
			decls.add(
				name,
				SymbolEntry(
					kind: SYM_EXTERN_TYPE,
					exported: (ast.rhs(d) % 2) == 1,
					mod_id: mod.id,
					decl_node: d,
					type_id: tid,
				),
			)
		} else if tag == NK_TYPE_ALIAS {
			name := ast.strings.get(ast.lhs(d)).clone()
			tid := pool.nominal(mod.id, name)
			decls.add(
				name,
				SymbolEntry(
					kind: SYM_ALIAS,
					exported: true,
					mod_id: mod.id,
					decl_node: d,
					type_id: tid,
				),
			)
		} else if tag == NK_CONST_DECL {
			name := ast.strings.get(ast.lhs(d)).clone()
			ex := ast.rhs(d).to_int()
			flags := ast.extra[ex]
			decls.add(
				name,
				SymbolEntry(
					kind: SYM_CONST,
					exported: (flags % 2) == 1,
					mod_id: mod.id,
					decl_node: d,
					type_id: 0,
				),
			)
		}
	}

	return ModuleSymbols(
		mod_id: mod.id,
		path: mod.path.clone(),
		decls: decls,
		methods: methods,
		fields: fields,
		enum_cases: enum_cases,
		imports: Map[String, ImportedRef](),
	)
}

fn find_enum_case_owner(syms ModuleSymbols, case_name String) Bool {
	for entry in syms.enum_cases.entries() {
		for c in entry.value {
			if c == case_name { return true }
		}
	}
	return false
}

export fn build_workspace_index(graph ProjectGraph) WorkspaceIndex {
	var pool = type_pool_new()
	var mods = List[ModuleSymbols]()
	var diags = List[String]()
	for m in graph.modules {
		mods.append(collect_module_symbols(m, pool))
	}

	// Resolve and validate every import against the target module's exports.
	for i in 0..graph.modules.length() {
		m := graph.modules[i]
		var imps = Map[String, ImportedRef]()

		for imp in m.ast.imports() {
			dep_id := m.spec_to_dep.get(imp.path)

			if dep_id == null {
				diags.append(f"{m.path}: unresolved import `{imp.path}`")
				continue
			}

			target := mods[dep_id.to_int()]
			sym := target.decls.get(imp.orig)

			if sym == null {
				// Enum variants can also be imported directly (e.g.
				// `import SomeCase from "..."`).
				if not find_enum_case_owner(target, imp.orig) {
					diags.append(
						f"{m.path}: `{imp.orig}` is not exported by `{imp.path}`"
					)
					continue
				}
			} else if not sym.exported {
				diags.append(f"{m.path}: `{imp.orig}` is private in `{imp.path}`")
				continue
			}

			imps.add(
				imp.alias.clone(),
				ImportedRef(mod_id: dep_id, orig: imp.orig.clone()),
			)
		}

		mods[i].imports = imps
	}

	return WorkspaceIndex(modules: mods, types: pool, diags: diags)
}
