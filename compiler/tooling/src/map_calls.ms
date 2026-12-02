// The call edges of a checked project: which project callables each callable calls, and
// which standard functions it uses, read from the checker's HIR (src/tooling/facts.c).
import (
	declared_effects from "./doc_comment.ms",
	guide_file from "./guide_text.ms",
	MapFact, MapModel, Parsed, map_facts_of from "./map_facts.ms",
	attach_ownership from "./map_ownership.ms",
	HK_CALL, HK_PRINT, HirModule from "@hir/hir.ms",
	ProjectGraph from "@syntax/graph.ms",
)

// The name a declared function is written with: the checker prefixes it with its module
// (`m0__area`) and suffixes an instance with its arguments (`__M3`).
export fn written_name(name String) String {
	var shown = name.clone()

	if shown.starts_with("m") {
		marker := shown.index_of("__")
		if marker != null and marker > 1 and shown.slice(
			1,
			marker,
		).parse_int() != null {
			shown = shown.slice(marker + 2, shown.length()).clone()
		}
	}

	cut := shown.index_of("__M")
	if cut != null { shown = shown.slice(0, cut).clone() }
	return shown
}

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

	spread_effects(model)

	for i in 0..model.facts.length() {
		model.facts[i].calls = model.facts[i].calls.sorted()
		model.facts[i].external = model.facts[i].external.sorted()
	}
}

// Gives each callable the effects of the standard functions it uses and of every
// project callable it reaches.
fn spread_effects(var model MapModel) Void {
	for i in 0..model.facts.length() {
		var own = List[String]()
		for e in model.facts[i].external {
			own.extend((model.library_effects.get(e) or []).clone())
		}
		model.facts[i].effects = own
	}

	var changed = true

	while changed {
		changed = false

		for i in 0..model.facts.length() {
			for key in model.facts[i].calls {
				at := declared_key(model, key)
				if at < 0 { continue }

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

fn declared_key(model MapModel, key String) Int {
	for i in 0..model.facts.length() {
		if model.facts[i].key == key { return i }
	}
	return -1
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

// The facts of the project modules of `graph` (those under `root`, shown relative to
// it), with the call edges `hir` records.
export fn map_project(graph ProjectGraph, hir HirModule, root String) MapModel {
	var files = List[Parsed]()
	var paths = List[String]()

	for m in graph.modules {
		if m.is_stdlib {
			paths.append("")
			continue
		}

		shown := relative(root, m.path)
		paths.append(shown.clone())
		files.append(Parsed(shown.clone(), guide_file(shown, m.source, m.ast.clone())))
	}

	var model = map_facts_of(files)
	attach_calls(model, graph, hir, paths)
	attach_ownership(model, hir, paths)
	return model
}
