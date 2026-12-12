// The recursion rule (MSL112): a function that calls itself on every path, since no
// `return`, `?` or fault leaves it before the recursive call
// (src/tooling/lint_recursion.c). Only direct self-calls of module-level functions.
import (
	LintFinding, lint_finding from "./lint_finding.ms",
	Scan, name_of, start_of from "./lint_scan.ms",
	callee_of_node, decl_of_node, type_of_node from "./lint_types.ms",
	children from "./lint_walk.ms",
	HirModule from "@hir/hir.ms",
	BOP_AND,
	BOP_OR,
	NK_BINARY,
	NK_BLOCK,
	NK_BREAK,
	NK_CALL,
	NK_CALL_EXPR,
	NK_CONTINUE,
	NK_EXPR_STMT,
	NK_FN_DECL,
	NK_FOR,
	NK_IF,
	NK_LAMBDA,
	NK_MATCH,
	NK_RETURN,
	NK_TRY,
	NK_VOID_STMT,
	NK_WHILE from "@syntax/ast.ms",
)

// How control leaves a node: every path reaches the recursive call first, some path
// returns, propagates an error or faults without recursing, or control reaches the end.
enum Outcome {
	Recursed
	Escaped
	Continues
}

type Walk {
	scan Scan
	file UInt32
	own UInt32 = 0
}

// The subexpressions of `id` that are always evaluated, `id` first: not the right side
// of `and` or `or`, a lambda body, or a match arm.
fn always(walk &Walk, id UInt32, var out &List[UInt32]) Void {
	ast := walk.scan.ast
	tag := ast.tag(id)
	out.append(id)
	if tag == NK_LAMBDA or tag == NK_FN_DECL { return }

	kids := children(ast, id)
	limit := if tag == NK_MATCH or tag == NK_IF {
		1
	} else if tag == NK_BINARY and (ast.lhs(id) == BOP_AND or ast.lhs(id) == BOP_OR) {
		1
	} else {
		kids.length().to_int_wrapping()
	}
	for i in 0..limit {
		if kids[i] != 0 { always(walk, kids[i], out) }
	}
}

// Whether evaluating `id` can leave the function without returning normally: a `?`, or
// a call that never completes.
fn exits(walk &Walk, hir &HirModule, id UInt32) Bool {
	var nodes = List[UInt32]()
	always(walk, id, nodes)

	for node in nodes {
		tag := walk.scan.ast.tag(node)
		if tag == NK_TRY { return true }
		if (
			(tag == NK_CALL or tag == NK_CALL_EXPR)
			and type_of_node(hir, walk.file, node) == "Never"
		) {
			return true
		}
	}

	return false
}

// Whether evaluating `id` unconditionally calls this function.
fn reaches_call(walk &Walk, hir &HirModule, id UInt32) Bool {
	var nodes = List[UInt32]()
	always(walk, id, nodes)

	for node in nodes {
		tag := walk.scan.ast.tag(node)
		if tag != NK_CALL and tag != NK_CALL_EXPR { continue }

		callee := callee_of_node(hir, walk.file, node)
		if callee != null and callee == walk.own { return true }
	}

	return false
}

// Branches taken one at a time: any exit is an exit, all recursing is recursing.
fn branches(outcomes &List[Outcome]) Outcome {
	var all_recursed = true

	for outcome in outcomes {
		if outcome == Outcome.Escaped { return Outcome.Escaped }

		all_recursed = all_recursed and outcome == Outcome.Recursed
	}

	return if all_recursed { Outcome.Recursed } else { Outcome.Continues }
}

// A match arm: a block, or an expression that is the arm's value.
fn arm(walk &Walk, hir &HirModule, body UInt32, returned Bool) Outcome {
	if walk.scan.ast.tag(body) != NK_BLOCK { return value(walk, hir, body, returned) }

	outcome := stmt(walk, hir, body)
	if outcome != Outcome.Continues { return outcome }

	return if returned { Outcome.Escaped } else { Outcome.Continues }
}

// The outcome of evaluating `id`; `returned` when its value is the function's result.
fn value(walk &Walk, hir &HirModule, id UInt32, returned Bool) Outcome {
	if exits(walk, hir, id) { return Outcome.Escaped }

	ast := walk.scan.ast

	if ast.tag(id) == NK_MATCH {
		if reaches_call(walk, hir, ast.lhs(id)) { return Outcome.Recursed }

		kids := children(ast, id)
		arms := (0..(kids.length() - 1) / 2).map(
			i => arm(walk, hir, kids[2 + i * 2], returned)
		)
		return branches(arms)
	}

	if reaches_call(walk, hir, id) { return Outcome.Recursed }

	return if returned { Outcome.Escaped } else { Outcome.Continues }
}

// A loop may run zero times, so only an exit inside it counts.
fn looped(walk &Walk, hir &HirModule, head, body UInt32) Outcome {
	outcome := value(walk, hir, head, false)
	if outcome == Outcome.Continues and stmt(walk, hir, body) == Outcome.Escaped {
		return Outcome.Escaped
	}

	return outcome
}

fn stmt(walk &Walk, hir &HirModule, id UInt32) Outcome {
	if id == 0 { return Outcome.Continues }

	ast := walk.scan.ast
	tag := ast.tag(id)
	if tag == NK_RETURN {
		return if ast.lhs(id) == 0 {
			Outcome.Escaped
		} else {
			value(walk, hir, ast.lhs(id), true)
		}
	}
	if tag == NK_BREAK or tag == NK_CONTINUE or tag == NK_VOID_STMT {
		return Outcome.Continues
	}
	if tag == NK_FN_DECL { return Outcome.Continues }

	if tag == NK_BLOCK {
		for kid in children(ast, id) {
			outcome := stmt(walk, hir, kid)
			if outcome != Outcome.Continues { return outcome }
		}

		return Outcome.Continues
	}

	kids := children(ast, id)

	// A statement `if` is an expression statement.
	if tag == NK_EXPR_STMT and ast.tag(kids[0]) == NK_IF {
		return stmt(walk, hir, kids[0])
	}

	if tag == NK_IF {
		cond := value(walk, hir, kids[0], false)
		if cond != Outcome.Continues { return cond }

		return branches([stmt(walk, hir, kids[1]), stmt(walk, hir, kids[2])])
	}

	if tag == NK_WHILE { return looped(walk, hir, kids[0], kids[1]) }
	if tag == NK_FOR { return looped(walk, hir, kids[0], kids[1]) }

	return value(walk, hir, id, false)
}

// The module-level functions of the file `scan` reads that call themselves on every
// path, given the checker's facts for it.
export fn lint_recursion(scan &Scan, hir &HirModule, file UInt32) List[LintFinding] {
	var findings = List[LintFinding]()
	ast := scan.ast
	var walk = Walk(scan.clone(), file)

	for decl in ast.decls {
		if ast.tag(decl) != NK_FN_DECL { continue }

		own := decl_of_node(hir, file, decl)
		if own == null { continue }

		body := children(ast, decl)
		if body.is_empty() or body[0] == 0 { continue }

		walk.own = own

		outcome := if ast.tag(body[0]) == NK_BLOCK {
			stmt(walk, hir, body[0])
		} else {
			value(walk, hir, body[0], true)
		}
		if outcome != Outcome.Recursed { continue }

		findings.append(lint_finding(
			"MSL112",
			start_of(scan, decl),
			f"{name_of(scan, ast.lhs(decl))} calls itself on every path, so it never returns; add a base case that returns before the recursive call",
		))
	}

	return findings
}
