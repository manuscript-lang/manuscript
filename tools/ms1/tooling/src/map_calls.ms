// The call edges of a checked project: which project callables each callable calls, and
// which standard functions it uses, read from the checker's HIR (src/tooling/facts.c).
import (
	guide_file from "./guide_text.ms",
	MapFact,
	MapModel,
	Parsed,
	fact_at,
	map_facts_of,
	written_name from "./map_facts.ms",
	attach_flow from "./map_flow.ms",
	attach_ownership from "./map_ownership.ms",
	std_effects from "./std_effects.ms",
	HK_CALL,
	HK_ENUM_INIT,
	HK_FN_VALUE,
	HK_IFACE_CALL,
	HK_PRINT,
	HK_RES_ERR,
	HK_RES_OK,
	HK_STRUCT_INIT,
	HirFunc,
	HirModule from "@hir/hir.ms",
	type_show from "@hir/type_show.ms",
	ProjectGraph from "@syntax/graph.ms",
)

// `@std/core.ms` read as `core`.
fn module_stem(path &String) String {
	var stem = path.clone()
	cut := stem.last_index_of("/")
	if cut != null {
		stem = stem.slice(cut + 1, stem.length()).clone()
	}
	if stem.ends_with(".ms") { stem = stem.slice(0, stem.length() - 3) }
	return stem
}

// How a standard method is shown, `Receiver.name` with the receiver's checked type as
// shown, or null for a function.
export fn method_label(hir &HirModule, callee &HirFunc) String? {
	// The checker names a method `m3__Type__name`, and an instance of a generic one
	// `m3__Type__M5__name`.
	pieces := callee.name.split("__").filter(
		p => not (
			p.starts_with("M") and p.slice(1, p.length()).parse_int() != null
		)
	)
	if pieces.length() < 3 or callee.param_types.is_empty() { return null }

	return f"{type_show(hir, callee.param_types[0])}.{pieces[pieces.length() - 1]}"
}

// How a standard function is shown: `module.name` for a function, `Receiver.name` for
// a method.
fn callee_label(hir &HirModule, callee &HirFunc, stem &String) String {
	return method_label(hir, callee) or f"{stem}.{written_name(callee.name)}"
}

// The fact of `file` whose declaration holds `offset`, or -1.
export fn owner_of(model &MapModel, file &String, offset Int) Int {
	for i in 0..model.facts.length().to_int_wrapping() {
		f := model.facts[i]
		if f.file == file and f.from <= offset and offset < f.to and is_callable(f) {
			return i
		}
	}

	return -1
}

fn is_callable(
	f &MapFact
) Bool => (f.kind == "fn" or f.kind == "method" or f.kind == "test")

export fn declared_at(model &MapModel, file &String, offset Int) Int {
	for i in 0..model.facts.length().to_int_wrapping() {
		f := model.facts[i]
		if f.file == file and f.from == offset and is_callable(f) { return i }
	}

	return -1
}

fn add_unique(var list &List[String], value &String) Void {
	if not list.contains(value) { list.append(value.clone()) }
}

// Adds the calls the checker resolved to the facts of `model`. `paths` names each
// module of `graph` as the facts do (empty for one outside the project).
fn attach_calls(
	var model &MapModel, graph &ProjectGraph, hir &HirModule, paths &List[String]
) Void {
	var by_id = Map[UInt32, Int]()
	for i in 0..hir.funcs.length().to_int_wrapping() {
		by_id.add(hir.funcs[i].id, i)
	}

	reached := std_effects(graph, hir)

	for n in 1..hir.tags.length().to_int_wrapping() {
		if hir.tags[n] == HK_PRINT {
			print_site := hir.spans[n]
			print_file := print_site.file.to_int()
			if (
				print_file >= paths.length().to_int_wrapping()
				or paths[print_file].is_empty()
			) {
				continue
			}

			print_owner := owner_of(model, paths[print_file], print_site.start.to_int())
			if print_owner < 0 { continue }

			add_unique(model.facts[print_owner].external, "core.print")
			model.library_effects.add("core.print", ["std.console.write"])
			model.library_refs.add("core.print", "@std/core.ms#fn#print")
			continue
		}

		is_ref := hir.tags[n] == HK_FN_VALUE
		if hir.tags[n] != HK_CALL and not is_ref { continue }

		site := hir.spans[n]
		file := site.file.to_int()
		if file >= paths.length().to_int_wrapping() or paths[file].is_empty() {
			continue
		}

		owner := owner_of(model, paths[file], site.start.to_int())
		if owner < 0 { continue }

		// A function used as a value is a reference to it, not a call.
		target_fn := by_id.get(hir.a[n]) or -1
		if target_fn < 0 { continue }

		callee := hir.funcs[target_fn]
		cfile := callee.span.file.to_int()

		if cfile < paths.length().to_int_wrapping() and not paths[cfile].is_empty() {
			target := declared_at(model, paths[cfile], callee.span.start.to_int())

			if target >= 0 {
				if is_ref {
					add_unique(model.facts[owner].refers, model.facts[target].key)
				} else {
					add_unique(model.facts[owner].calls, model.facts[target].key)
				}
			}

			continue
		}

		if is_ref { continue }

		stem := if cfile < graph.modules.length().to_int_wrapping() {
			module_stem(graph.modules[cfile].path)
		} else {
			""
		}
		label := callee_label(hir, callee, stem)
		add_unique(model.facts[owner].external, label)

		if cfile < graph.modules.length().to_int_wrapping() {
			shown := graph.modules[cfile].path.replace(f"{graph.stdlib_root}/", "")
			model.library_refs.add(
				label.clone(), f"@std/{shown}#fn#{written_name(callee.name)}"
			)
		}

		if cfile < graph.modules.length().to_int_wrapping() {
			effects := reached[target_fn]

			// A method's effects reach its caller but are not listed on a line of
			// their own; a function's are (the C facts do the same).
			if method_label(hir, callee) != null {
				for e in effects {
					add_unique(model.facts[owner].effects, e)
				}
			} else if not effects.is_empty() {
				model.library_effects.add(label, effects.clone())
			}
		}
	}

	attach_operations(model, hir, paths)
	spread_effects(model)

	for i in 0..model.facts.length().to_int_wrapping() {
		model.facts[i].calls = model.facts[i].calls.sorted()
		model.facts[i].external = model.facts[i].external.sorted()
	}
}

// A call through an interface value: the interface as shown and the method the checker
// resolved (`HttpExchange.upgrade`).
export fn interface_label(hir &HirModule, node Int) String {
	callee := hir.funcs[hir.extra[hir.b[node].to_int() + 1].to_int()]
	pieces := callee.name.split("__")
	return f"{type_show(hir, hir.tys[hir.a[node].to_int()])}.{pieces[pieces.length() - 1]}"
}

// The standard operations a project callable uses, as C labels them: `Receiver.name`
// for a built-in method (the checker records the resolved operation on its node), and
// the node's type for a value built by a constructor (`Shape(1, 1)`, `Failure.Bad(..)`,
// `ok(..)`). A method the project declares is a call edge instead.
fn attach_operations(var model &MapModel, hir &HirModule, paths &List[String]) Void {
	for n in 1..hir.tags.length().to_int_wrapping() {
		tag := hir.tags[n]
		built := (
			tag == HK_STRUCT_INIT or tag == HK_ENUM_INIT or tag == HK_RES_OK
			or tag == HK_RES_ERR
		)
		label := if built {
			type_show(hir, hir.tys[n])
		} else if tag == HK_IFACE_CALL {
			interface_label(hir, n)
		} else {
			(hir.operations.get(n.to_uint32() or 0) or "").clone()
		}
		if label.is_empty() { continue }

		site := hir.spans[n]
		file := site.file.to_int()
		if file >= paths.length().to_int_wrapping() or paths[file].is_empty() {
			continue
		}

		owner := owner_of(model, paths[file], site.start.to_int())
		if owner >= 0 { add_unique(model.facts[owner].external, label) }
	}
}

// A test or bench: code that checks the program rather than being part of it.
fn is_check_fact(f &MapFact) Bool => f.kind == "test" or f.kind == "bench"

// Gives each function and method the effects of the standard functions it uses and of
// every project callable it reaches. A test or bench has none: effects describe what
// the program does when it runs, and they are not part of it (the C facts follow the
// same rule).
fn spread_effects(var model &MapModel) Void {
	for i in 0..model.facts.length().to_int_wrapping() {
		var own = model.facts[i].effects.clone()
		if is_check_fact(model.facts[i]) { continue }

		for e in model.facts[i].external {
			own.extend((model.library_effects.get(e) or []).clone())
		}
		model.facts[i].effects = own
	}

	var changed = true

	while changed {
		changed = false

		for i in 0..model.facts.length().to_int_wrapping() {
			if is_check_fact(model.facts[i]) { continue }

			var keys = model.facts[i].calls.clone()
			keys.extend(model.facts[i].refers.clone())

			for key in keys {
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

	for i in 0..model.facts.length().to_int_wrapping() {
		model.facts[i].effects = model.facts[i].effects.sorted()
	}
}

export fn relative(root, path &String) String {
	prefix := if root.ends_with("/") { root.clone() } else { root + "/" }
	if path.starts_with(prefix) {
		return path.slice(prefix.length(), path.length())
	}

	return path.clone()
}

// The path each module of `graph` is shown by: relative to `root`, or empty for the
// standard library.
export fn module_paths(graph &ProjectGraph, root &String) List[String] {
	return graph.modules.map(m => if m.is_stdlib { "" } else { relative(root, m.path) })
}

// The facts of the project modules of `graph` (those under `root`, shown relative to
// it), with the call edges `hir` records.
export fn map_project(graph &ProjectGraph, hir &HirModule, root &String) MapModel {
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
