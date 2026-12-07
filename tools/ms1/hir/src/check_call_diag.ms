// The diagnostics of a call whose arguments do not match its parameters, worded as C's
// `check/call_report.c`: an unknown or repeated label, an argument past the last parameter,
// and a parameter nothing supplies.
import (
	Checker from "./check_state.ms",
	suggest_closest, suggest_list from "./suggest.ms",
	AST_NONE,
	Ast,
	NK_BINARY,
	NK_CALL_EXPR,
	NK_INDEX,
	NK_MEMBER,
	NK_TRY from "@syntax/ast.ms",
	Span from "@syntax/span.ms",
)

// What follows `unknown argument NAME`: the closest parameter, else the parameters,
// else that the call takes none.
fn unknown_hint(name, callee String, params List[String]) String {
	near := suggest_closest(name, params)
	if near != null { return f"; did you mean '{near}'?" }
	if params.is_empty() { return "; this call takes no arguments" }

	of := if callee.is_empty() { "" } else { f" of {callee}" }
	return f"; parameters{of}: {suggest_list(params, 12)}"
}

export fn report_unknown_argument(
	var cx Checker,
	move at Span,
	name,
	callee String,
	params List[String],
) Void {
	cx.report(
		at,
		"MS3004",
		f"unknown argument {name}{unknown_hint(name, callee, params)}",
	)
}

export fn report_duplicate_argument(var cx Checker, move at Span, name String) Void {
	cx.report(at, "MS3002", f"duplicate argument {name}; pass each argument once")
}

// Where an expression starts: a binary, member, call, index, range or `?` node is
// placed at its operator or dot, so this follows the left operand down to the first
// thing written.
fn expression_start(ast Ast, node UInt32) Span {
	tag := ast.tag(node)
	if tag == NK_BINARY {
		return expression_start(ast, ast.extra[ast.rhs(node).to_int()])
	}

	if (tag == NK_MEMBER or tag == NK_CALL_EXPR or tag == NK_INDEX or tag == NK_TRY) {
		first := ast.lhs(node)
		if first != AST_NONE { return expression_start(ast, first) }
	}

	return ast.span(node).clone()
}

export fn report_extra_argument(var cx Checker, ast Ast, node UInt32) Void {
	cx.report(
		expression_start(ast, node),
		"MS3000",
		"too many positional arguments; every parameter is already supplied, so remove this argument",
	)
}

// A parameter of type `shown` that the call at `at` leaves out.
export fn report_missing_argument(
	var cx Checker,
	move at Span,
	name,
	shown,
	callee String,
) Void {
	to := if callee.is_empty() { "" } else { f" in call to {callee}" }
	cx.report(
		at,
		"MS3003",
		f"missing argument {name}: {shown}{to}; add '{name}: <{shown}>'",
	)
}

// A positional parameter (of a function value, which has no names) that the call at
// `at` leaves out.
export fn report_missing_positional(
	var cx Checker,
	move at Span,
	index Int,
	shown,
	callee String,
) Void {
	to := if callee.is_empty() { "" } else { f" in call to {callee}" }
	cx.report(
		at,
		"MS3003",
		f"missing argument {index}: {shown}{to}; pass it positionally, without a label",
	)
}
