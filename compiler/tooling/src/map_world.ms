// The world view: what the program does outside itself (files, the network, other
// programs, the terminal, the clock), grouped by what it touches, with the functions
// that do each thing themselves rather than through a callee
// (src/tooling/views_world.c).
import (
	MapFact, MapModel from "./map_facts.ms",
	find_entity from "./map_views.ms",
	ViewNode, ViewResult, view_leaf from "./view_tree.ms",
)

// The documented effect families (`std.<family>.<verb>`), in the order the view lists
// them, and what each is called.
FAMILIES List[List[String]] := [
	["fs", "Files"],
	["net", "Network"],
	["process", "Other programs"],
	["console", "Terminal"],
	["env", "Environment"],
	["clock", "Clock"],
	["random", "Randomness"],
	["system", "Host machine"],
]
VERBS List[List[String]] := [
	["read", "reads"],
	["write", "writes"],
	["delete", "deletes"],
	["run", "runs"],
	["connect", "connects"],
	["listen", "listens"],
	["sleep", "waits"],
	["signal", "signals"],
]

fn verb_said(verb String) String {
	for pair in VERBS {
		if pair[0] == verb { return pair[1].clone() }
	}
	return verb.clone()
}

// Whether `f` reaches `effect` by calling the standard library itself, not only through
// a function of the project.
export fn is_own(model MapModel, f MapFact, effect String) Bool {
	for e in f.external {
		if (model.library_effects.get(e) or []).contains(
			effect
		) { return true }
	}
	return false
}

fn fact_at(model MapModel, key String) Int {
	for i in 0..model.facts.length() {
		if model.facts[i].key == key { return i }
	}
	return -1
}

// The functions the view covers: everything callable, or what `start` reaches.
fn pool_of(model MapModel, start Int) List[Int] {
	var pool = List[Int]()

	if start < 0 {
		for i in 0..model.facts.length() {
			k := model.facts[i].kind
			if k == "fn" or k == "method" { pool.append(i) }
		}

		return pool
	}

	pool.append(start)

	var next = 0

	while next < pool.length() {
		for key in model.facts[pool[next]].calls {
			at := fact_at(model, key)
			if at >= 0 and not pool.contains(at) { pool.append(at) }
		}

		next += 1
	}

	return pool
}

fn pad_verb(verb String) String {
	return verb + " ".repeat(if verb.length() < 8 { 8 - verb.length() } else { 0 })
}

// The world view of the whole program, or of what `entity` reaches.
export fn world_view(model MapModel, entity String) ViewResult {
	var start = -1

	if not entity.is_empty() {
		found := find_entity(model, entity)
		if found.index < 0 { return ViewResult(view_leaf(""), found.error) }

		start = found.index
	}

	pool := pool_of(model, start)
	var root = view_leaf("WORLD VIEW")

	for family in FAMILIES {
		var verbs = List[String]()
		var names = List[List[String]]()

		for p in pool {
			f := model.facts[p]

			for effect in f.effects {
				parts := effect.split(".")
				if parts.length() < 3 or parts[0] != "std" or parts[1] != family[0] { continue }
				if not is_own(model, f, effect) { continue }

				said := verb_said(parts.slice(2, parts.length()).get().join("."))
				var v = verbs.index_of(said) or -1

				if v < 0 {
					verbs.append(said)
					names.append([])
					v = verbs.length() - 1
				}

				if not names[v].contains(f.name) {
					names[v].append(f.name.clone())
				}
			}
		}

		if verbs.is_empty() { continue }

		var group = ViewNode(label: family[1].clone(), kind: "world")
		for v in 0..verbs.length() {
			group.kids.append(
				ViewNode(
					label: f"{pad_verb(verbs[v])} {names[v].join(", ")}",
					kind: "world",
				)
			)
		}
		root.kids.append(group)
	}

	if root.kids.is_empty() {
		root.kids.append(
			view_leaf(
				"nothing: these functions only compute, touching no files, network, programs, terminal or clock"
			)
		)
	}
	return ViewResult(root, "")
}
