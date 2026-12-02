// A function that returns a value ends every path with a return (C:
// `check/fallthrough.c`).
import (
	is_extern_flag, read_fn_ret_node from "./check_helpers.ms",
	Checker from "./check_state.ms",
	AST_NONE,
	Ast,
	NK_BLOCK,
	NK_BOOL_LIT,
	NK_BREAK,
	NK_CONTINUE,
	NK_EXPR_STMT,
	NK_FN_DECL,
	NK_IF,
	NK_MATCH,
	NK_RETURN,
	NK_TYPE_REF,
	NK_WHILE from "@syntax/ast.ms",
)

// Whether control can reach the end of a statement.
REACH_NO Int := 0
REACH_YES Int := 2

// Where control goes after a statement or expression: whether it reaches the next
// one, and whether a `break` of the enclosing loop is reachable inside.
type Flow {
	reach Int
	breaks Bool = false
}

fn falls() Flow => Flow(reach: REACH_YES)

fn stops() Flow => Flow(reach: REACH_NO)

fn join(a, b Flow) Flow => Flow(
	reach: if a.reach > b.reach { a.reach } else { b.reach },
	breaks: a.breaks or b.breaks,
)

// One statement after another: a later one is reached only while the earlier ones
// fall through.
fn sequence(before, next Flow) Flow {
	if before.reach == REACH_NO {
		return Flow(reach: REACH_NO, breaks: before.breaks)
	}
	return Flow(reach: next.reach, breaks: before.breaks or next.breaks)
}

fn block_flow(ast Ast, node UInt32) Flow {
	if ast.tag(node) != NK_BLOCK { return flow_of(ast, node) }

	var flow = falls()
	first := ast.lhs(node).to_int()
	for i in 0..ast.rhs(node).to_int() {
		flow = sequence(flow, flow_of(ast, ast.extra[first + i]))
	}
	return flow
}

// A match falls through when an arm does; one without arms never does.
fn match_flow(ast Ast, node UInt32) Flow {
	ex := ast.rhs(node).to_int()
	var flow = stops()
	for ai in 0..ast.extra[ex].to_int() {
		flow = join(flow, block_flow(ast, ast.extra[ex + 1 + ai * 2 + 1]))
	}
	return flow
}

fn branch_flow(ast Ast, node UInt32) Flow {
	ex := ast.rhs(node).to_int()
	then_flow := block_flow(ast, ast.extra[ex])
	else_node := ast.extra[ex + 1]
	if else_node == 0 { return join(then_flow, falls()) }

	return join(then_flow, block_flow(ast, else_node))
}

// `while true` leaves only through a break; any other loop may run zero times.
fn while_flow(ast Ast, node UInt32) Flow {
	cond := ast.lhs(node)
	forever := ast.tag(cond) == NK_BOOL_LIT and ast.lhs(cond) == 1
	body := block_flow(ast, ast.rhs(node))
	if not forever or body.breaks { return falls() }

	return stops()
}

fn flow_of(ast Ast, node UInt32) Flow {
	tag := ast.tag(node)
	if tag == NK_RETURN or tag == NK_CONTINUE { return stops() }
	if tag == NK_BREAK { return Flow(reach: REACH_NO, breaks: true) }
	if tag == NK_EXPR_STMT { return flow_of(ast, ast.lhs(node)) }
	if tag == NK_IF { return branch_flow(ast, node) }
	if tag == NK_MATCH { return match_flow(ast, node) }
	if tag == NK_WHILE { return while_flow(ast, node) }
	if tag == NK_BLOCK { return block_flow(ast, node) }

	return falls()
}

fn is_void_result_ret(ast Ast, ret_node UInt32) Bool {
	if ret_node == AST_NONE or ast.tag(
		ret_node
	) != NK_TYPE_REF { return false }

	rex := ast.rhs(ret_node).to_int()

	if (ast.lhs(ret_node) == 0 and rex + 1 < ast.extra.length() and ast.extra[rex] == 3) {
		inner := ast.extra[rex + 1]
		return (
			ast.tag(inner) == NK_TYPE_REF
			and ast.lhs(inner) != 0
			and ast.strings.get(ast.lhs(inner)) == "Void"
		)
	}

	if (
		ast.lhs(ret_node) != 0
		and ast.strings.get(ast.lhs(ret_node)) == "Result"
		and rex + 2 < ast.extra.length()
		and ast.extra[rex + 1] >= 1
	) {
		inner := ast.extra[rex + 2]
		return (
			ast.tag(inner) == NK_TYPE_REF
			and ast.lhs(inner) != 0
			and ast.strings.get(ast.lhs(inner)) == "Void"
		)
	}

	return false
}

export fn check_fallthrough(var cx Checker, ast Ast) Void {
	for decl in ast.decls {
		if ast.tag(
			decl
		) != NK_FN_DECL or ast.lhs(decl) == 0 { continue }

		ex := ast.rhs(decl).to_int()
		ret := ast.strings.get(ast.extra[ex]).clone()
		if ret.is_empty() or ret == "Void" or ret == "Never" { continue }
		if is_extern_flag(ast.extra[ex + 1]) { continue }

		pcount := ast.extra[ex + 2].to_int()
		if is_void_result_ret(ast, read_fn_ret_node(ast, ex, pcount)) { continue }

		body := ast.extra[ex + 3 + pcount * 2]
		if (
			body == 0
			or ast.tag(body) != NK_BLOCK
			or block_flow(ast, body).reach != REACH_YES
		) { continue }

		cx.report(
			ast.span(decl).clone(),
			"MS3000",
			f"reachable fallthrough in function returning {ret}; end every path with 'return <{ret}>' (or make the last branch return)",
		)
	}
}
