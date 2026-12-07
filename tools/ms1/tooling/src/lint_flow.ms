// The unreachable-statement rule (MSL103): a statement after one that never falls
// through (a return, break or continue, a call or value of type Never, or a branch all
// of whose paths end) can never run (src/tooling/lint_unreachable.c).
import (
	LintFinding, lint_finding from "./lint_finding.ms",
	Scan, start_of from "./lint_scan.ms",
	type_of_node from "./lint_types.ms",
	children from "./lint_walk.ms",
	HirModule from "@hir/hir.ms",
	BOP_AND,
	BOP_OR,
	NK_BINARY,
	NK_BLOCK,
	NK_BOOL_LIT,
	NK_BREAK,
	NK_CONTINUE,
	NK_FN_DECL,
	NK_FOR,
	NK_IF,
	NK_LAMBDA,
	NK_MATCH,
	NK_RETURN,
	NK_WHILE from "@syntax/ast.ms",
)

// How control leaves a node: it falls through to what follows, or a `break` of the
// enclosing loop is reachable inside it.
type Flow {
	falls, breaks Bool
}

fn either(a, b Flow) Flow => Flow(a.falls and b.falls, a.breaks or b.breaks)

// Nodes in sequence: the later ones run only while the earlier ones fall through.
fn sequence(scan Scan, hir HirModule, file UInt32, nodes List[UInt32]) Flow {
	var result = Flow(true, false)

	for node in nodes {
		if node == 0 { continue }

		next := flow_of(scan, hir, file, node)
		if result.falls {
			result = Flow(next.falls, result.breaks or next.breaks)
		}
	}

	return result
}

fn flow_of(scan Scan, hir HirModule, file, id UInt32) Flow {
	ast := scan.ast
	tag := ast.tag(id)
	if tag == NK_BREAK { return Flow(false, true) }
	if tag == NK_RETURN {
		return Flow(
			false,
			ast.lhs(id) != 0 and flow_of(
				scan,
				hir,
				file,
				ast.lhs(id),
			).breaks,
		)
	}
	if tag == NK_CONTINUE { return Flow(false, false) }
	if tag == NK_LAMBDA or tag == NK_FN_DECL { return Flow(true, false) }
	if tag == NK_BLOCK { return sequence(scan, hir, file, children(ast, id)) }

	kids := children(ast, id)

	if tag == NK_IF {
		cond := flow_of(scan, hir, file, kids[0])
		then := flow_of(scan, hir, file, kids[1])
		other := if kids[2] == 0 {
			Flow(true, false)
		} else {
			flow_of(scan, hir, file, kids[2])
		}
		return Flow(
			cond.falls and (then.falls or other.falls),
			cond.breaks or (cond.falls and (then.breaks or other.breaks)),
		)
	}

	if tag == NK_WHILE {
		cond := ast.lhs(id)
		forever := ast.tag(cond) == NK_BOOL_LIT and ast.lhs(cond) == 1
		head := flow_of(scan, hir, file, cond)
		body := flow_of(scan, hir, file, ast.rhs(id))
		return Flow(head.falls and (not forever or body.breaks), head.breaks)
	}

	if tag == NK_FOR { return flow_of(scan, hir, file, kids[0]) }

	if tag == NK_MATCH {
		head := flow_of(scan, hir, file, kids[0])
		var falls = false
		var breaks = false

		for i in 0..(kids.length() - 1) / 2 {
			arm := flow_of(scan, hir, file, kids[2 + i * 2])
			falls = falls or arm.falls
			breaks = breaks or arm.breaks
		}

		return Flow(head.falls and falls, head.breaks or (head.falls and breaks))
	}

	if tag == NK_BINARY and (ast.lhs(id) == BOP_AND or ast.lhs(id) == BOP_OR) {
		head := flow_of(scan, hir, file, kids[0])
		tail := flow_of(scan, hir, file, kids[1])
		return Flow(head.falls, head.breaks or tail.breaks)
	}

	never := type_of_node(hir, file, id) == "Never"
	return either(Flow(not never, false), sequence(scan, hir, file, kids))
}

fn scan_node(
	scan Scan,
	hir HirModule,
	file,
	id UInt32,
	var findings List[LintFinding],
) Void {
	ast := scan.ast
	kids := children(ast, id)

	if ast.tag(id) == NK_BLOCK {
		var reachable = true

		for stmt in kids {
			if stmt == 0 { continue }

			if not reachable {
				findings.append(
					lint_finding(
						"MSL103",
						start_of(scan, stmt),
						"Statement is unreachable",
					)
				)
			}
			if not flow_of(scan, hir, file, stmt).falls { reachable = false }
		}
	}

	for kid in kids {
		if kid != 0 { scan_node(scan, hir, file, kid, findings) }
	}
}

// The unreachable statements of the file `scan` reads, given the checker's types for
// it.
export fn lint_unreachable(scan Scan, hir HirModule, file UInt32) List[LintFinding] {
	var findings = List[LintFinding]()
	for decl in scan.ast.decls {
		scan_node(scan, hir, file, decl, findings)
	}
	return findings
}
