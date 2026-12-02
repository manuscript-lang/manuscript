// Marks a view tree by a diff: `ms map --diff` (src/tooling/views_mark.c). A node that
// names a finding gets its tier and rank; any other node that sits on a changed line is
// marked as changed.
import (
	Finding, TouchedFile from "./review.ms",
	ViewNode from "./view_tree.ms",
)

fn touched_line(touched List[TouchedFile], file String, line Int) Bool {
	for t in touched {
		if t.file == file and t.lines.contains(line) { return true }
	}
	return false
}

// The mark of the finding with `id`, or empty. The rank counts the findings that are
// not internal.
fn finding_mark(findings List[Finding], id String) String {
	var rank = 0

	for f in findings {
		internal := f.tier == "INTERNAL"
		if not internal { rank += 1 }
		if f.id != id { continue }

		return if internal { "  <- INTERNAL" } else { f"  <- {f.tier} #{rank}" }
	}

	return ""
}

fn mark_node(
	node ViewNode,
	findings List[Finding],
	touched List[TouchedFile],
) ViewNode {
	var out = node.clone()
	mark := if node.reference.is_empty() { "" } else { finding_mark(
		findings,
		node.reference,
	) }

	if not mark.is_empty() {
		out.label = node.label + mark
	} else if node.line > 0 and touched_line(touched, node.file, node.line) {
		out.label = node.label + "  <- changed"
	}

	out.kids = node.kids.map(k => mark_node(k, findings, touched))
	return out
}

export fn mark_changes(
	root ViewNode,
	findings List[Finding],
	touched List[TouchedFile],
) ViewNode {
	return mark_node(root, findings, touched)
}
