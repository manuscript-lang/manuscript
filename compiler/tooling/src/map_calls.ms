// The call edges of a checked project: which project callables each callable calls, and
// which standard functions it uses, read from the checker's HIR (src/tooling/facts.c).
import (
	declared_effects from "./doc_comment.ms",
	guide_file, name_of from "./guide_text.ms",
	callee_at, tag_at, type_at, type_indexes from "./lint_types.ms",
	MapFact,
	MapModel,
	Parsed,
	fact_at,
	map_facts_of,
	written_name from "./map_facts.ms",
	attach_flow from "./map_flow.ms",
	attach_ownership from "./map_ownership.ms",
	HK_CALL,
	HK_ENUM_INIT,
	HK_PRINT,
	HK_RES_ERR,
	HK_RES_OK,
	HK_STRUCT_INIT,
	HirModule from "@hir/hir.ms",
	NK_CALL, NK_CALL_EXPR, NK_MEMBER from "@syntax/ast.ms",
	ProjectGraph from "@syntax/graph.ms",
)

// `@std/core.ms` read as `core`.
fn module_stem(path String) String {
	var stem = path.clone()
	cut := stem.last_index_of("/")
	if cut != null {
		stem = stem.slice(cut + 1, stem.length()).clone()
	}
	if stem.ends_with(".ms") { stem = stem.slice(0, stem.length() - 3) }
	return stem
}

// The fact of `file` whose declaration holds `offset`, or -1.
export fn owner_of(model MapModel, file String, offset Int) Int {
	for i in 0..model.facts.length() {
		f := model.facts[i]
		if f.file == file and f.from <= offset and offset < f.to and is_callable(f) {
			return i
		}
	}

	return -1
}

fn is_callable(
	f MapFact
) Bool => (f.kind == "fn" or f.kind == "method" or f.kind == "test")

export fn declared_at(model MapModel, file String, offset Int) Int {
	for i in 0..model.facts.length() {
		f := model.facts[i]
		if f.file == file and f.from == offset and is_callable(f) { return i }
	}

	return -1
}

fn add_unique(var list List[String], value String) Void {
	if not list.contains(value) { list.append(value.clone()) }
}

// Adds the calls the checker resolved to the facts of `model`. `paths` names each
// module of `graph` as the facts do (empty for one outside the project).
fn attach_calls(
	var model MapModel,
	graph ProjectGraph,
	hir HirModule,
	paths List[String],
) Void {
	var by_id = Map[UInt32, Int]()
	for i in 0..hir.funcs.length() {
		by_id.add(hir.funcs[i].id, i)
	}

	for n in 1..hir.tags.length() {
		if hir.tags[n] == HK_PRINT {
			print_site := hir.spans[n]
			print_file := print_site.file.to_int()
			if print_file >= paths.length() or paths[print_file].is_empty() { continue }

			print_owner := owner_of(model, paths[print_file], print_site.start.to_int())
			if print_owner < 0 { continue }

			add_unique(model.facts[print_owner].external, "core.print")
			model.library_effects.add("core.print", ["std.console.write"])
			model.library_refs.add("core.print", "@std/core.ms#fn#print")
			continue
		}

		if hir.tags[n] != HK_CALL { continue }

		site := hir.spans[n]
		file := site.file.to_int()
		if file >= paths.length() or paths[file].is_empty() { continue }

		owner := owner_of(model, paths[file], site.start.to_int())
		if owner < 0 { continue }

		at := by_id.get(hir.a[n])
		if at == null { continue }

		callee := hir.funcs[at]
		cfile := callee.span.file.to_int()

		if cfile < paths.length() and not paths[cfile].is_empty() {
			target := declared_at(model, paths[cfile], callee.span.start.to_int())
			if target >= 0 {
				add_unique(model.facts[owner].calls, model.facts[target].key)
			}
			continue
		}

		stem := if cfile < graph.modules.length() {
			module_stem(graph.modules[cfile].path)
		} else {
			""
		}
		label := f"{stem}.{written_name(callee.name)}"
		add_unique(model.facts[owner].external, label)

		if cfile < graph.modules.length() {
			shown := graph.modules[cfile].path.replace(f"{graph.stdlib_root}/", "")
			model.library_refs.add(
				label.clone(),
				f"@std/{shown}#fn#{written_name(callee.name)}",
			)
		}

		if cfile < graph.modules.length() {
			effects := declared_effects(
				graph.modules[cfile].source,
				callee.span.start.to_int(),
			)
			if not effects.is_empty() {
				model.library_effects.add(label, effects)
			}
		}
	}

	attach_operations(model, graph, hir, paths)
	spread_effects(model)

	for i in 0..model.facts.length() {
		model.facts[i].calls = model.facts[i].calls.sorted()
		model.facts[i].external = model.facts[i].external.sorted()
	}
}

// The standard operations a project callable uses by their written calls, as C labels
// them: `Receiver.name` for a method or built-in operation (the receiver's checked type
// as shown), and the type for a value built by a constructor (`Shape(1, 1)`,
// `Failure.Bad(..)`, `ok(..)`). A method the project declares is a call edge instead.
fn attach_operations(
	var model MapModel,
	graph ProjectGraph,
	hir HirModule,
	paths List[String],
) Void {
	indexes := type_indexes(hir)

	for m in graph.modules {
		at := m.id.to_int()
		if m.is_stdlib or paths[at].is_empty() or at >= indexes.length() { continue }

		ast := m.ast
		index := indexes[at]

		for n in 1..ast.tags.length() {
			node := n.to_uint32() or 0
			tag := ast.tag(node)
			if tag != NK_CALL_EXPR and tag != NK_CALL { continue }

			site := ast.span(node)
			owner := owner_of(model, paths[at], site.start.to_int())
			if owner < 0 { continue }

			hir_tag := tag_at(index, site.start, site.end)
			shown := type_at(index, site.start, site.end)

			if (
				hir_tag == HK_STRUCT_INIT
				or hir_tag == HK_ENUM_INIT
				or hir_tag == HK_RES_OK
				or hir_tag == HK_RES_ERR
			) {
				if not shown.is_empty() { add_unique(model.facts[owner].external, shown) }
				continue
			}

			if tag != NK_CALL_EXPR or callee_at(index, site.start, site.end) != null { continue }

			callee := ast.lhs(node)
			if ast.tag(callee) != NK_MEMBER { continue }

			receiver := ast.span(ast.lhs(callee))
			receiver_type := type_at(index, receiver.start, receiver.end)
			if receiver_type.is_empty() { continue }

			add_unique(
				model.facts[owner].external,
				f"{receiver_type}.{name_of(ast, ast.rhs(callee))}",
			)
		}
	}
}

// A test or bench: code that checks the program rather than being part of it.
fn is_check_fact(f MapFact) Bool => f.kind == "test" or f.kind == "bench"

// Gives each function and method the effects of the standard functions it uses and of
// every project callable it reaches. A test or bench has none: effects describe what
// the program does when it runs, and they are not part of it (the C facts follow the
// same rule).
fn spread_effects(var model MapModel) Void {
	for i in 0..model.facts.length() {
		var own = List[String]()
		if is_check_fact(model.facts[i]) { continue }

		for e in model.facts[i].external {
			own.extend((model.library_effects.get(e) or []).clone())
		}
		model.facts[i].effects = own
	}

	var changed = true

	while changed {
		changed = false

		for i in 0..model.facts.length() {
			if is_check_fact(model.facts[i]) { continue }

			for key in model.facts[i].calls {
				at := fact_at(model, key)
				if at == null { continue }

				for e in model.facts[at].effects.clone() {
					if not model.facts[i].effects.contains(e) {
						model.facts[i].effects.append(e.clone())
						changed = true
					}
				}
			}
		}
	}

	for i in 0..model.facts.length() {
		model.facts[i].effects = model.facts[i].effects.sorted()
	}
}

export fn relative(root, path String) String {
	prefix := if root.ends_with(
		"/"
	) { root.clone() } else { root + "/" }
	if path.starts_with(prefix) {
		return path.slice(prefix.length(), path.length())
	}

	return path.clone()
}

// The path each module of `graph` is shown by: relative to `root`, or empty for the
// standard library.
export fn module_paths(graph ProjectGraph, root String) List[String] {
	return graph.modules.map(m => if m.is_stdlib { "" } else { relative(root, m.path) })
}

// The facts of the project modules of `graph` (those under `root`, shown relative to
// it), with the call edges `hir` records.
export fn map_project(graph ProjectGraph, hir HirModule, root String) MapModel {
	var files = List[Parsed]()
	paths := module_paths(graph, root)

	for m in graph.modules {
		if m.is_stdlib { continue }

		shown := paths[m.id.to_int()]
		files.append(Parsed(shown.clone(), guide_file(shown, m.source, m.ast.clone())))
	}

	var model = map_facts_of(files)
	attach_calls(model, graph, hir, paths)
	attach_ownership(model, hir, paths)
	attach_flow(model, graph, hir, paths)
	return model
}
