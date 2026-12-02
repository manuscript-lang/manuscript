// The overview view: each module with its entities, effects and the calls that cross
// into other modules (src/tooling/views.c).
import (
	MapFact, MapModel from "./map_facts.ms",
	NODE_CAP, ViewNode, view_leaf from "./view_tree.ms",
)

// One module of the overview: what it holds and the modules it calls, with counts.
export type ModuleSummary {
	file String
	fns, types, tests Int = 0
	entry Bool = false
	effects List[String] = []
	call_files List[String] = []
	call_counts List[Int] = []
}

fn is_data_type(f MapFact) Bool {
	return f.kind == "type" or f.kind == "alternative" or f.kind == "interface"
}

fn count_call(var m ModuleSummary, file String) Void {
	at := m.call_files.index_of(file)

	if at == null {
		m.call_files.append(file.clone())
		m.call_counts.append(1)
		return
	}

	m.call_counts[at] += 1
}

fn fact_at(model MapModel, key String) Int {
	for i in 0..model.facts.length() {
		if model.facts[i].key == key { return i }
	}
	return -1
}

fn sorted_calls(m ModuleSummary) ModuleSummary {
	order := (0..m.call_files.length()).sorted_by_key(i => m.call_files[i].clone())
	return ModuleSummary(
		m.file.clone(),
		m.fns,
		m.types,
		m.tests,
		m.entry,
		m.effects.sorted(),
		order.map(i => m.call_files[i].clone()),
		order.map(i => m.call_counts[i]),
	)
}

export fn overview_modules(model MapModel) List[ModuleSummary] {
	var modules = model.imports.map(i => ModuleSummary(i.file.clone()))

	for f in model.facts {
		var found = -1
		for i in 0..modules.length() {
			if modules[i].file == f.file { found = i }
		}
		if found < 0 { continue }

		if f.kind == "fn" or f.kind == "method" {
			modules[found].fns += 1
			if f.name == "main" { modules[found].entry = true }
		} else if is_data_type(f) {
			modules[found].types += 1
		} else if f.kind == "test" or f.kind == "bench" {
			modules[found].tests += 1
		}

		for e in f.effects {
			if not modules[found].effects.contains(e) {
				modules[found].effects.append(e.clone())
			}
		}

		for c in f.calls {
			target := fact_at(model, c)
			if target >= 0 and model.facts[target].file != f.file {
				count_call(modules[found], model.facts[target].file)
			}
		}
	}

	return modules.map(m => sorted_calls(m))
}

fn plural(n Int, word String) String => f"{n} {word}{if n == 1 { "" } else { "s" }}"

fn summary(m ModuleSummary) String {
	var out = f"{m.fns} fn"
	if m.tests > 0 { out += ", " + plural(m.tests, "test") }
	if m.types > 0 { out += ", " + plural(m.types, "type") }
	return out
}

fn effects_text(m ModuleSummary) String {
	return if m.effects.is_empty() {
		"none"
	} else {
		m.effects.join("+")
	}
}

fn module_line(m ModuleSummary) String {
	entry := if m.entry { "  [entry]" } else { "" }
	return f"{m.file}{entry}  {summary(m)}  effects: {effects_text(m)}"
}

export fn overview_ascii(modules List[ModuleSummary]) String {
	if modules.is_empty() { return "none\n" }

	var out = ""

	for i in 0..modules.length() {
		if i >= NODE_CAP { break }

		out += module_line(modules[i]) + "\n"
		for c in 0..modules[i].call_files.length() {
			out += f"  -> {modules[i].call_files[c]}  ({plural(modules[i].call_counts[c], "call")})\n"
		}
	}

	return out
}

fn sanitize(text String) String {
	var out = ""

	for ch in text.chars() {
		b := ch.to_bytes()
		keep := (
			b.length() > 1
			or (b[0] >= 97 and b[0] <= 122)
			or (b[0] >= 65 and b[0] <= 90)
			or (b[0] >= 48 and b[0] <= 57)
		)
		out += if keep { ch } else { "_" }
	}

	return out
}

export fn overview_mermaid(modules List[ModuleSummary]) String {
	var out = "flowchart LR\n"

	for i in 0..modules.length() {
		if i >= NODE_CAP { break }

		m := modules[i]
		class_name := if m.entry {
			"entry"
		} else if m.effects.is_empty() {
			"pure"
		} else {
			"effect"
		}
		out += f"    m_{sanitize(m.file)}[\"{m.file}<br/>{summary(m)}<br/>{effects_text(m)}\"]:::{class_name}\n"
	}

	for i in 0..modules.length() {
		if i >= NODE_CAP { break }

		for c in 0..modules[i].call_files.length() {
			out += f"    m_{sanitize(modules[i].file)} -->|{plural(modules[i].call_counts[c], "call")}| m_{sanitize(modules[i].call_files[c])}\n"
		}
	}

	out += "    classDef entry fill:#d6e9ff,stroke:#37b,stroke-width:3px\n"
	out += "    classDef pure fill:#dff5e1,stroke:#2a2\n"
	out += "    classDef effect fill:#fff3cd,stroke:#b8860b\n"
	return out
}

export fn overview_tree(modules List[ModuleSummary]) ViewNode {
	var root = view_leaf("OVERVIEW VIEW")

	for i in 0..modules.length() {
		if i >= NODE_CAP { break }

		var node = ViewNode(
			label: module_line(modules[i]),
			kind: "module",
			file: modules[i].file.clone(),
		)
		for c in 0..modules[i].call_files.length() {
			node.kids.append(
				view_leaf(
					f"-> {modules[i].call_files[c]}  ({plural(modules[i].call_counts[c], "call")})"
				)
			)
		}
		root.kids.append(node)
	}

	if modules.is_empty() { root.kids.append(view_leaf("none")) }
	return root
}
