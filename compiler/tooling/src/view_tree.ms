// The tree every `ms map` diagram view builds, and its renderings as an outline, a
// Mermaid flowchart and JSON (src/tooling/views_render.c, views_custom.c, views.c).
import json_escape_string from "./diag_fmt.ms"

// Bounds one view so a large project stays readable.
export NODE_CAP Int := 200

// One line of a view and what hangs under it.
export type ViewNode {
	label, kind, reference, file String = ""
	line, omitted Int = 0
	kids List[ViewNode] = []
}

export fn view_leaf(label String) ViewNode => ViewNode(label: label.clone())

// A standard or built-in call that has no calls of its own; a run of them prints as one
// `uses:` line.
fn plain_external(n ViewNode) Bool => n.kids.is_empty() and n.kind == "external"

fn uses_line(nodes List[ViewNode], from, run Int, last Bool, prefix String) String {
	var out = prefix + (if last { "`- uses: " } else { "|- uses: " })
	var width = prefix.length() + 9

	for k in 0..run {
		label := nodes[from + k].label

		if k > 0 and width + 2 + label.length() > 100 {
			out += ",\n" + prefix + (if last { "         " } else { "|        " })
			width = prefix.length() + 9
		} else if k > 0 {
			out += ", "
			width += 2
		}

		out += label
		width += label.length()
	}

	return out + "\n"
}

fn children_ascii(kids List[ViewNode], prefix String) String {
	var out = ""
	var i = 0

	while i < kids.length() {
		var run = 0
		while i + run < kids.length() and plain_external(kids[i + run]) {
			run += 1
		}

		if run > 1 {
			out += uses_line(kids, i, run, i + run == kids.length(), prefix)
			i += run
			continue
		}

		last := i + 1 == kids.length()
		out += prefix + (if last { "`- " } else { "|- " }) + kids[i].label + "\n"
		out += children_ascii(kids[i].kids, prefix + (if last { "   " } else { "|  " }))
		i += 1
	}

	return out
}

export fn view_ascii(root ViewNode) String {
	return root.label + "\n" + children_ascii(root.kids, "")
}

fn mermaid_label(label String) String {
	return label.replace("&", "&amp;").replace("\"", "&quot;").replace(
		"<",
		"&lt;",
	).replace(">", "&gt;")
}

fn mermaid_into(node ViewNode, var count Int, var out String) Int {
	id := count
	count += 1
	out += f"    n{id}[\"{mermaid_label(node.label)}\"]\n"

	var i = 0

	while i < node.kids.length() {
		var run = 0
		while i + run < node.kids.length() and plain_external(node.kids[i + run]) {
			run += 1
		}

		if run > 1 {
			uses := count
			count += 1

			labels := node.kids.slice(i, i + run).get().map(k => mermaid_label(k.label))
			out += f"    n{uses}[\"uses: {labels.join(", ")}\"]\n    n{id} --> n{uses}\n"
			i += run
			continue
		}

		child := mermaid_into(node.kids[i], count, out)
		out += f"    n{id} --> n{child}\n"
		i += 1
	}

	return id
}

export fn view_mermaid(root ViewNode) String {
	var count = 0
	var out = "flowchart TD\n"
	mermaid_into(root, count, out)
	return out
}

fn indent(depth Int) String => "  ".repeat(depth)

// The `--json` tree object, written at `depth` levels of indentation.
export fn view_json(node ViewNode, depth Int) String {
	pad := indent(depth + 1)
	var out = "{\n"
	out += f"{pad}\"label\": {json_escape_string(node.label)},\n"
	out += f"{pad}\"kind\": {json_escape_string(node.kind)},\n"
	out += f"{pad}\"reference\": {json_escape_string(node.reference)},\n"
	out += f"{pad}\"file\": {json_escape_string(node.file)},\n"
	out += f"{pad}\"line\": {node.line},\n"
	out += f"{pad}\"omitted\": {node.omitted},\n"
	out += f"{pad}\"children\": "

	if node.kids.is_empty() {
		out += "[]\n"
	} else {
		out += "[\n"

		for i in 0..node.kids.length() {
			out += indent(depth + 2) + view_json(node.kids[i], depth + 2)
			out += if i + 1 < node.kids.length() { ",\n" } else { "\n" }
		}

		out += pad + "]\n"
	}

	return out + indent(depth) + "}"
}

// Adds the cap note to a root when the output cap skipped `skipped` nodes.
fn capped(var root ViewNode, skipped Int) Void {
	if skipped == 0 { return }

	root.omitted = skipped
	root.kids.append(view_leaf(f"+{skipped} more (output capped at {NODE_CAP} nodes)"))
}

// One project file and the paths it imports, sorted.
export type ModuleImports {
	file String
	paths List[String]
}

// The MODULES view: what each module imports; `entity` empty means every module. The
// error says why no tree could be built.
export type ViewResult {
	root ViewNode
	error String = ""
}

export fn modules_view(modules List[ModuleImports], entity String) ViewResult {
	var chosen = 0
	for m in modules {
		if entity.is_empty() or m.file == entity { chosen += 1 }
	}
	if not entity.is_empty() and chosen == 0 {
		return ViewResult(
			view_leaf(""),
			f"no module named {entity}; use a project-relative path such as src/main.ms",
		)
	}

	var root = view_leaf("MODULES VIEW")
	var count = 0
	var skipped = 0

	for m in modules {
		if not entity.is_empty() and m.file != entity { continue }

		if count >= NODE_CAP {
			skipped += 1
			continue
		}

		count += 1

		var module = ViewNode(
			label: m.file.clone(),
			kind: "module",
			file: m.file.clone(),
		)

		for p in m.paths {
			if count >= NODE_CAP {
				skipped += 1
				continue
			}

			count += 1
			module.kids.append(view_leaf(p))
		}

		root.kids.append(module)
	}

	if chosen == 0 { root.kids.append(view_leaf("none")) }
	capped(root, skipped)
	return ViewResult(root, "")
}
