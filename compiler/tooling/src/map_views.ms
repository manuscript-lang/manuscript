// The diagram views over the facts of a project and their own renderings
// (src/tooling/views.c, views_custom.c): the types view as a tree and as boxes.
import (
	MapFact, MapModel, fact_at from "./map_facts.ms",
	NODE_CAP, ViewNode, ViewResult, view_leaf from "./view_tree.ms",
)

// The fact `name` (a declaration name, `file::name` or a full key) names, or the reason
// it names none.
export type EntityResult {
	index Int
	error String = ""
}

fn qualified(f MapFact) String => f"{f.file}::{f.name}"

export fn find_entity(model MapModel, name String) EntityResult {
	var found = List[Int]()

	for i in 0..model.facts.length() {
		f := model.facts[i]
		if f.key == name { return EntityResult(i) }

		if f.name == name or qualified(f) == name {
			found.append(i)
		}
	}

	if found.length() == 1 { return EntityResult(found[0]) }
	if found.is_empty() {
		return EntityResult(
			-1,
			f"no entity named {name}; use a declaration name, file::name, or full entity ID file#kind#name (ms map --view review lists the public surface)",
		)
	}

	names := found.map(i => qualified(model.facts[i]))
	return EntityResult(-1, f"{name} is ambiguous; use one of: {names.join(", ")}")
}

export fn head_node(f MapFact) ViewNode {
	return ViewNode(
		label: f"{f.name}  [{f.kind}] {f.file}:{f.line}",
		kind: f.kind.clone(),
		reference: f.key.clone(),
		file: f.file.clone(),
		line: f.line,
	)
}

fn is_data_type(f MapFact) Bool {
	return f.kind == "type" or f.kind == "alternative" or f.kind == "interface"
}

fn slot_label(f MapFact, i Int) String {
	s := f.slots[i]
	if f.kind == "alternative" and (s.ty.is_empty() or s.ty.starts_with("(")) {
		return f"case {s.name}{s.ty}"
	}

	return f"{s.name}: {s.ty}"
}

// Counts the nodes a view has drawn, to stop at NODE_CAP.
type Budget {
	count Int = 0
}

fn type_node(
	model MapModel,
	f MapFact,
	level,
	depth Int,
	var path List[String],
	var budget Budget,
) ViewNode {
	var node = head_node(f)
	budget.count += 1
	if level >= depth { return node }

	path.append(f.key.clone())

	for i in 0..f.slots.length() {
		if budget.count >= NODE_CAP { break }

		budget.count += 1

		var child = view_leaf(slot_label(f, i))

		for r in f.slots[i].refs {
			at := fact_at(model, r)
			if at == null { continue }

			target := model.facts[at]

			if path.contains(r) {
				child.kids.append(
					ViewNode(
						label: f"{target.name}  (cycle)",
						kind: "cycle",
						reference: r.clone(),
					)
				)
			} else if budget.count < NODE_CAP {
				child.kids.append(
					type_node(
						model,
						target,
						level + 1,
						depth,
						path,
						budget,
					)
				)
			}
		}

		node.kids.append(child)
	}

	path.pop()
	return node
}

// Roots of the types view: the data types nothing else holds, else all of them.
fn type_roots(model MapModel) List[Int] {
	var held = List[String]()

	for f in model.facts {
		if f.kind != "type" and f.kind != "alternative" { continue }

		for s in f.slots {
			held.extend(s.refs.clone())
		}
	}

	var all = List[Int]()
	var roots = List[Int]()

	for i in 0..model.facts.length() {
		f := model.facts[i]
		if not is_data_type(f) { continue }

		all.append(i)
		if not held.contains(
			f.key
		) { roots.append(i) }
	}

	return if roots.is_empty() { all } else { roots }
}

// The types view: each data type with what its fields and cases hold, to `depth`
// levels.
export fn types_view(model MapModel, entity String, depth Int) ViewResult {
	var roots = List[Int]()

	if entity.is_empty() {
		roots = type_roots(model)
	} else {
		found := find_entity(model, entity)
		if found.index < 0 { return ViewResult(view_leaf(""), found.error) }

		roots.append(found.index)
	}

	var root = view_leaf("TYPES VIEW")
	var budget = Budget()
	var skipped = 0

	for r in roots {
		if budget.count >= NODE_CAP {
			skipped += 1
			continue
		}

		root.kids.append(type_node(model, model.facts[r], 0, depth, [], budget))
	}

	if roots.is_empty() { root.kids.append(view_leaf("none")) }

	if skipped > 0 {
		root.omitted = skipped
		root.kids.append(
			view_leaf(
				f"+{skipped} more (output capped at {NODE_CAP} nodes)"
			)
		)
	}

	return ViewResult(root, "")
}

// ---- the boxes of the types view ----

// The data types a types view draws: all of them, or the entity and what it holds to
// `depth` levels. Empty when the entity is not a data type.
fn class_set(model MapModel, entity String, depth Int) List[Int] {
	var chosen = List[Int]()

	if entity.is_empty() {
		for i in 0..model.facts.length() {
			if is_data_type(model.facts[i]) { chosen.append(i) }
		}
		return chosen
	}

	found := find_entity(model, entity)
	if found.index < 0 or not is_data_type(model.facts[found.index]) { return chosen }

	chosen.append(found.index)

	var frontier = [found.index]

	for _level in 0..depth {
		var next = List[Int]()

		for at in frontier {
			for s in model.facts[at].slots {
				for r in s.refs {
					t := fact_at(model, r)

					if (
						t != null
						and is_data_type(model.facts[t])
						and not chosen.contains(t)
					) {
						chosen.append(t)
						next.append(t)
					}
				}
			}
		}

		frontier = next
	}

	return chosen
}

fn member_text(f MapFact, i Int) String {
	s := f.slots[i]
	return if f.kind == "type" { f"{s.name}: {s.ty}" } else { s.name + s.ty }
}

fn in_chosen(chosen List[Int], t Int) Bool {
	for i in 0..chosen.length() {
		if i >= NODE_CAP { break }
		if chosen[i] == t { return true }
	}

	return false
}

fn rule(width Int) String => "+-" + "-".repeat(width) + "-+\n"

fn padded(text String, width Int) String {
	return (
		text
		+ " ".repeat(
			if width > text.length() { width - text.length() } else { 0 }
		)
	)
}

// The types view as boxes: a title, the members, and `<>--` lines to the held types.
export fn types_ascii(model MapModel, entity String, depth Int) String {
	chosen := class_set(model, entity, if depth <= 0 { 3 } else { depth })
	if chosen.is_empty() { return "none\n" }

	var out = ""

	for c in 0..chosen.length() {
		if c >= NODE_CAP { break }

		f := model.facts[chosen[c]]
		title := if f.kind == "type" { f.name.clone() } else { f"<<{f.kind}>> {f.name}" }
		var width = title.length()

		for i in 0..f.slots.length() {
			n := member_text(f, i).length()
			if n > width { width = n }
		}

		out += rule(width) + f"| {padded(title, width)} |\n"

		if not f.slots.is_empty() {
			out += rule(width)
			for i in 0..f.slots.length() {
				out += f"| {padded(member_text(f, i), width)} |\n"
			}
		}

		out += rule(width)

		for s in f.slots {
			for r in s.refs {
				t := fact_at(model, r)
				if t == null or not in_chosen(chosen, t) {
					continue
				}

				out += f"  <>-- {s.name} --> {model.facts[t].name}\n"
			}
		}

		out += "\n"
	}

	return out
}

// ---- the calls view ----

fn is_callable(
	f MapFact
) Bool => (f.kind == "fn" or f.kind == "method" or f.kind == "test")

// The callables the expansion has drawn and those it left out at the cap.
type Expander {
	view String
	depth Int
	count, skipped Int = 0
}

// Whether the view shows `f`: the effects view only the callables that reach an effect.
fn relevant(view String, f MapFact) Bool {
	if view == "effects" { return not f.effects.is_empty() }
	if view == "errors" { return not f.error.is_empty() or f.tries > 0 }

	return true
}

fn effects_joined(effects List[String]) String {
	return if effects.is_empty() {
		"none"
	} else {
		effects.join(", ")
	}
}

fn expander_label(model MapModel, x Expander, f MapFact) String {
	if x.view == "effects" { return f"{f.name}  effects: {effects_joined(f.effects)}" }

	if x.view == "errors" {
		fails := if f.error.is_empty() { "" } else { f"  can fail with {f.error}" }
		places := if f.tries == 0 {
			""
		} else {
			f"  passes errors up with ? in {f.tries} {if f.tries == 1 { "place" } else { "places" }}"
		}
		return f"{f.name}{fails}{places}"
	}

	return f"{f.name}  [{f.kind}] {f.file}:{f.line}"
}

fn expand(
	model MapModel,
	f MapFact,
	level Int,
	var path List[String],
	var x Expander,
) ViewNode {
	var node = ViewNode(
		label: expander_label(model, x, f),
		kind: f.kind.clone(),
		reference: f.key.clone(),
		file: f.file.clone(),
		line: f.line,
	)
	x.count += 1
	if level >= x.depth { return node }

	path.append(f.key.clone())

	for key in f.calls {
		at := fact_at(model, key)
		if at == null { continue }

		callee := model.facts[at]
		if not relevant(x.view, callee) { continue }

		if path.contains(key) {
			if x.count >= NODE_CAP {
				x.skipped += 1
				continue
			}

			x.count += 1
			node.kids.append(
				ViewNode(
					label: f"{callee.name}  (cycle)",
					kind: "cycle",
					reference: callee.key.clone(),
					file: callee.file.clone(),
					line: callee.line,
				)
			)
			continue
		}

		if x.count >= NODE_CAP {
			x.skipped += 1
			continue
		}

		node.kids.append(expand(model, callee, level + 1, path, x))
	}

	// The standard calls that carry effects come first, then the plain ones, which
	// print together as one `uses:` line.
	var listed = f.external.filter(e => model.library_effects.contains(e))
	listed.extend(f.external.filter(e => not model.library_effects.contains(e)))

	for e in listed {
		if x.view == "errors" { break }

		effects := model.library_effects.get(e) or []
		if x.view == "effects" and effects.is_empty() { continue }

		if x.count >= NODE_CAP {
			x.skipped += 1
			continue
		}

		x.count += 1

		label := if effects.is_empty() {
			e.clone()
		} else {
			f"{e}  effects: {effects.join(", ")}"
		}
		node.kids.append(
			ViewNode(
				label: label,
				kind: if effects.is_empty() { "external" } else { "effect" },
				reference: (model.library_refs.get(e) or e).clone(),
			)
		)
	}

	path.pop()
	return node
}

fn mark_reachable(model MapModel, view, start String, var seen List[String]) Void {
	var pending = [start.clone()]

	while not pending.is_empty() {
		key := pending.pop() or ""
		if seen.contains(key) { continue }

		seen.append(key.clone())

		at := fact_at(model, key)
		if at == null { continue }

		for c in model.facts[at].calls {
			target := fact_at(model, c)
			if target != null and relevant(view, model.facts[target]) {
				pending.append(c.clone())
			}
		}
	}
}

// Roots of the calls view: the callables nobody calls, then any left unreached (a
// disconnected recursive group).
fn call_roots(model MapModel, view String) List[Int] {
	var called = List[String]()

	for f in model.facts {
		if not relevant(view, f) { continue }

		for c in f.calls {
			target := fact_at(model, c)
			if target != null and relevant(view, model.facts[target]) {
				called.append(c.clone())
			}
		}
	}

	var roots = List[Int]()

	for i in 0..model.facts.length() {
		f := model.facts[i]
		if is_callable(f) and relevant(view, f) and not called.contains(f.key) {
			roots.append(i)
		}
	}

	var reached = List[String]()
	for r in roots {
		mark_reachable(model, view, model.facts[r].key, reached)
	}

	for i in 0..model.facts.length() {
		f := model.facts[i]

		if is_callable(f) and relevant(view, f) and not reached.contains(f.key) {
			roots.append(i)
			mark_reachable(model, view, f.key, reached)
		}
	}

	return roots
}

// A call-graph view (`calls` or `effects`): who each callable calls, `depth` levels
// down, from `entity` or from every root.
export fn call_view(model MapModel, view, entity String, depth Int) ViewResult {
	var roots = List[Int]()

	if entity.is_empty() {
		roots = call_roots(model, view)
	} else {
		found := find_entity(model, entity)
		if found.index < 0 { return ViewResult(view_leaf(""), found.error) }

		roots.append(found.index)
	}

	var root = view_leaf(f"{view.upper()} VIEW")
	var x = Expander(view.clone(), if depth <= 0 { 3 } else { depth })

	for r in roots {
		if x.count >= NODE_CAP {
			x.skipped += 1
			continue
		}

		root.kids.append(expand(model, model.facts[r], 0, [], x))
	}

	if roots.is_empty() { root.kids.append(view_leaf("none")) }

	if x.skipped > 0 {
		root.omitted = x.skipped
		root.kids.append(
			view_leaf(
				f"+{x.skipped} more (output capped at {NODE_CAP} nodes)"
			)
		)
	}

	return ViewResult(root, "")
}

// ---- the Mermaid class diagram of the types view ----

fn class_id(name String) String {
	var out = ""

	for ch in name.chars() {
		b := ch.view_bytes()
		keep := (
			b.length() > 1
			or (b[0] >= 97 and b[0] <= 122)
			or (b[0] >= 65 and b[0] <= 90)
			or (b[0] >= 48 and b[0] <= 57)
			or b[0] == 95
		)
		out += if keep { ch } else { "_" }
	}

	return out
}

fn mermaid_text(text String) String => text.replace("[", "~").replace("]", "~")

// The types view as a Mermaid class diagram. Empty when `entity` is not a data type.
export fn types_mermaid(model MapModel, entity String, depth Int) String {
	all := class_set(model, entity, depth)
	if all.is_empty() and not entity.is_empty() { return "" }

	n := if all.length() < NODE_CAP { all.length() } else { NODE_CAP }
	var reserved = (0..n).map(i => class_id(model.facts[all[i]].name))
	var assigned = List[String]()
	var ids = List[String]()
	var next_id = 0

	for i in 0..n {
		name := class_id(model.facts[all[i]].name)

		if not assigned.contains(name) {
			assigned.append(name.clone())
			ids.append(name)
			continue
		}

		var chosen = ""

		while chosen.is_empty() {
			id := f"__ms_type_{next_id}"
			next_id += 1

			if not reserved.contains(id) {
				reserved.append(id.clone())
				chosen = id
			}
		}

		ids.append(chosen)
	}

	var out = "classDiagram\n"

	for i in 0..n {
		f := model.facts[all[i]]
		name := class_id(f.name)

		if ids[i] == name {
			out += f"    class {ids[i]} \{\n"
		} else {
			out += f"    class {ids[i]}[\"{name}\"] \{\n"
		}

		if f.kind != "type" { out += f"        <<{f.kind}>>\n" }

		for s in f.slots {
			if f.kind == "type" {
				out += f"        +{mermaid_text(s.ty)} {s.name}\n"
			} else {
				out += f"        {s.name}{mermaid_text(s.ty)}\n"
			}
		}

		out += "    }\n"
	}

	for i in 0..n {
		for s in model.facts[all[i]].slots {
			for r in s.refs {
				for t in 0..n {
					if model.facts[all[t]].key == r {
						out += f"    {ids[i]} *-- {ids[t]} : {s.name}\n"
					}
				}
			}
		}
	}
	return out
}
