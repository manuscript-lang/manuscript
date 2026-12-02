// The ownership view: how each function takes its parameters and returns its result
// (src/tooling/views.c, views_custom.c, facts.c).
import (
	closer_types from "./lint_types.ms",
	MapFact, MapModel from "./map_facts.ms",
	find_entity from "./map_views.ms",
	NODE_CAP, ViewNode, ViewResult, view_leaf from "./view_tree.ms",
	HirModule from "@hir/hir.ms",
	type_show from "@hir/type_show.ms",
	enum_idx, is_enum_ty from "@hir/types.ms",
	is_copy_type from "@own/facts.ms",
)

// Whether a value of `ty` is duplicated implicitly: a scalar, or an enum whose
// payloads all are.
fn copies(hir HirModule, ty UInt32, var seen List[UInt32]) Bool {
	if is_copy_type(ty) { return true }
	if not is_enum_ty(ty) or seen.contains(ty) { return false }

	seen.append(ty)
	for fields in hir.enums[enum_idx(ty)].case_field_types {
		for field in fields {
			if not copies(hir, field, seen) { return false }
		}
	}
	return true
}

fn base_name(ty String) String {
	cut := ty.index_of("[") or ty.length()
	return ty.slice(0, cut).clone()
}

// Gives each callable of `model` how its parameters are taken, whether its result looks
// at a value, and how many resources it closes at scope end. `paths` names each module
// of the checked project as the facts do (empty for one outside the project).
export fn attach_ownership(var model MapModel, hir HirModule, paths List[String]) Void {
	closers := closer_types(hir)

	for func in hir.funcs {
		file := func.span.file.to_int()
		if file >= paths.length() or paths[file].is_empty() { continue }

		var at = -1

		for i in 0..model.facts.length() {
			f := model.facts[i]
			if (
				f.file == paths[file]
				and f.from == func.span.start.to_int()
				and (f.kind == "fn" or f.kind == "method")
			) { at = i }
		}

		if at < 0 { continue }

		// A method's first checker parameter is its receiver.
		skip := if model.facts[at].kind == "method" { 1 } else { 0 }

		for i in 0..model.facts[at].slots.length() {
			param := i + skip
			if param >= func.param_types.length() { continue }

			var seen = List[UInt32]()
			model.facts[at].slots[i].mode = if copies(
				hir,
				func.param_types[param],
				seen,
			) {
				"copy"
			} else if param < func.param_modes.length() and func.param_modes[param] == 1 {
				"move"
			} else if param < func.param_modes.length() and func.param_modes[param] == 2 {
				"hold"
			} else {
				"borrow"
			}
		}

		model.facts[at].result_borrow = func.ret_borrow

		var scopes = 0
		for local in func.param_names.length()..func.local_types.length() {
			if closers.contains(base_name(type_show(hir, func.local_types[local]))) {
				scopes += 1
			}
		}
		model.facts[at].scopes = scopes
	}
}

fn has_var_slot(f MapFact) Bool {
	for s in f.slots {
		if s.mutating { return true }
	}
	return false
}

// A function or method that takes a `var` parameter or closes a resource.
fn candidate(f MapFact) Bool {
	return (f.kind == "fn" or f.kind == "method") and (f.scopes > 0 or has_var_slot(f))
}

fn fact_of(model MapModel, key String) Int {
	for i in 0..model.facts.length() {
		if model.facts[i].key == key { return i }
	}
	return -1
}

fn roots_of(model MapModel, entity String) List[Int] {
	if not entity.is_empty() {
		found := find_entity(model, entity)
		return if found.index < 0 { [] } else { [found.index] }
	}

	return (0..model.facts.length()).filter(i => candidate(model.facts[i]))
}

fn head_node(f MapFact) ViewNode {
	return ViewNode(
		label: f"{f.name}  [{f.kind}] {f.file}:{f.line}",
		kind: f.kind.clone(),
		reference: f.key.clone(),
		file: f.file.clone(),
		line: f.line,
	)
}

type Counter {
	count, skipped Int = 0
}

fn node_of(
	model MapModel,
	f MapFact,
	level,
	depth Int,
	var path List[String],
	var counter Counter,
) ViewNode {
	var node = head_node(f)
	counter.count += 1

	if f.kind == "interface" {
		for s in f.slots {
			node.kids.append(
				view_leaf(
					f"{s.name}{s.ty}  self {if s.mutating { "var (exclusive borrow)" } else { "borrow" }}"
				)
			)
		}
		return node
	}

	for s in f.slots {
		mode := if s.mutating { "var (exclusive borrow)" } else { s.mode.clone() }
		node.kids.append(
			view_leaf(
				if mode.is_empty() { f"{s.name}: {s.ty}" } else { f"{s.name}: {s.ty}  {mode}" }
			)
		)
	}

	if f.has_result {
		node.kids.append(
			view_leaf(
				f"returns {f.result.ty}  {if f.result_borrow { "borrow" } else { "owned" }}"
			)
		)
	}
	if not f.receiver.is_empty() {
		node.kids.append(
			view_leaf(
				if f.receiver == "var" {
					"self  var (exclusive borrow)"
				} else {
					f"self  {f.receiver}"
				}
			)
		)
	}
	if f.scopes > 0 {
		node.kids.append(view_leaf(f"closes {f.scopes} resource scope(s)"))
	}
	if level >= depth { return node }

	path.append(f.key.clone())

	for key in f.calls {
		at := fact_of(model, key)
		if at < 0 or path.contains(
			key
		) or counter.count >= NODE_CAP { continue }

		node.kids.append(
			node_of(model, model.facts[at], level + 1, depth, path, counter)
		)
	}

	path.pop()
	return node
}

// `ownership`: each function that takes a `var` parameter or closes a resource (or the
// entity), its parameters and result, and what it calls `depth` levels down.
export fn ownership_view(model MapModel, entity String, depth Int) ViewResult {
	if not entity.is_empty() {
		found := find_entity(model, entity)
		if found.index < 0 { return ViewResult(view_leaf(""), found.error) }
	}

	roots := roots_of(model, entity)
	var root = view_leaf("OWNERSHIP VIEW")
	var counter = Counter()

	for r in roots {
		if counter.count >= NODE_CAP {
			counter.skipped += 1
			continue
		}

		root.kids.append(node_of(model, model.facts[r], 0, depth, [], counter))
	}

	if roots.is_empty() { root.kids.append(view_leaf("none")) }

	if counter.skipped > 0 {
		root.omitted = counter.skipped
		root.kids.append(
			view_leaf(
				f"+{counter.skipped} more (output capped at {NODE_CAP} nodes)"
			)
		)
	}

	return ViewResult(root, "")
}

fn signature_lines(
	model MapModel,
	f MapFact,
	level,
	depth Int,
	var path,
	lines List[String],
) Void {
	var params = List[String]()
	if not f.receiver.is_empty() {
		params.append(
			if f.receiver == "borrow" { "self" } else { f"{f.receiver} self" }
		)
	}
	for s in f.slots {
		params.append(f"{if s.mutating { "var " } else { "" }}{s.name} {s.ty}")
	}

	result := if f.has_result { f.result.ty.clone() } else { "" }
	closes := if f.scopes > 0 { f"  [closes {f.scopes}]" } else { "" }
	lines.append(f"{"  ".repeat(level)}{f.name}({params.join(", ")}) {result}{closes}")
	if level >= depth { return }

	path.append(f.key.clone())

	for key in f.calls {
		at := fact_of(model, key)
		if at < 0 or path.contains(
			key
		) or lines.length() >= NODE_CAP { continue }

		signature_lines(model, model.facts[at], level + 1, depth, path, lines)
	}

	path.pop()
}

// The outline `ms map --view ownership` prints under its title: one signature per line.
export fn ownership_ascii(model MapModel, entity String, depth Int) String {
	var found = List[Int]()

	if not entity.is_empty() {
		at := find_entity(model, entity)
		if at.index >= 0 { found.append(at.index) }
	}

	if found.is_empty() {
		found = (0..model.facts.length()).filter(i => candidate(model.facts[i]))
	}

	var lines = List[String]()

	for r in found {
		if lines.length() >= NODE_CAP {
			lines.append(f"+more (output capped at {NODE_CAP} lines)")
			break
		}

		signature_lines(
			model,
			model.facts[r],
			0,
			if depth <= 0 { 1 } else { depth },
			[],
			lines,
		)
	}

	if lines.is_empty() {
		return "none: no function takes a var parameter or closes a resource; --entity <name> shows one function\n"
	}

	return lines.join("\n") + "\n"
}
