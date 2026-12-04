// The diagnostic for binary operands that do not share one type, worded as C's
// `check/exprs_mismatch.c`. Only pairs that cannot be told apart from a mistake are
// reported: two different primitives, or an Optional, a Result or a function beside a
// primitive. Everything else stays with the later operator checks.
import (
	Checker from "./check_state.ms",
	HK_BLOCK, HK_LIST_GET, HK_MAP_GET, HK_NULLABLE_UNWRAP from "./hir.ms",
	type_show from "./type_show.ms",
	TY_BOOL,
	TY_INT,
	TY_NEVER,
	TY_STRING,
	fn_ty_idx,
	is_float_type,
	is_fn_ty,
	is_int_type,
	is_nullable_ty,
	is_result_ty,
	nullable_inner from "./types.ms",
	AST_NONE,
	Ast,
	BOP_ADD,
	BOP_DIV,
	BOP_EQ,
	BOP_GE,
	BOP_GT,
	BOP_LE,
	BOP_LT,
	BOP_MOD,
	BOP_MUL,
	BOP_NE,
	BOP_OR,
	BOP_SUB,
	NK_BOOL_LIT,
	NK_CALL,
	NK_CALL_EXPR,
	NK_FLOAT_LIT,
	NK_IDENT,
	NK_INDEX,
	NK_INT_LIT,
	NK_MEMBER,
	NK_STR_LIT from "@syntax/ast.ms",
	FIX_CALL, FIX_FLOAT_OPERAND, Span from "@syntax/span.ms",
)

fn is_simple(ty UInt32) Bool {
	return is_int_type(ty) or is_float_type(ty) or ty == TY_BOOL or ty == TY_STRING
}

// A function, an Optional or a Result: nothing a primitive operand can meet.
fn is_odd(ty UInt32) Bool {
	return is_fn_ty(ty) or is_nullable_ty(ty) or is_result_ty(ty)
}

fn operands_differ(cx Checker, op, left, right UInt32) Bool {
	if left == right { return false }
	if is_simple(left) and is_simple(right) { return true }

	equality := op == BOP_EQ or op == BOP_NE
	if equality and is_nullable_ty(left) and nullable_inner(left) == right { return false }
	if equality and is_nullable_ty(right) and nullable_inner(right) == left { return false }

	return (is_simple(right) and is_odd(left)) or (is_simple(left) and is_odd(right))
}

fn operator_text(op UInt32) String {
	if op == BOP_EQ { return "==" }
	if op == BOP_NE { return "!=" }
	if op == BOP_LT { return "<" }
	if op == BOP_GT { return ">" }
	if op == BOP_LE { return "<=" }
	if op == BOP_GE { return ">=" }
	if op == BOP_ADD { return "+" }
	if op == BOP_SUB { return "-" }
	if op == BOP_MUL { return "*" }
	if op == BOP_DIV { return "/" }

	return "%"
}

// A method named without its call, beside the type it returns.
fn uncalled_function(cx Checker, function, other UInt32) Bool {
	if not is_fn_ty(function) or is_fn_ty(other) { return false }

	i := fn_ty_idx(function)
	return cx.hir.fn_sig_params[i].is_empty() and cx.hir.fn_sig_rets[i] == other
}

fn optional_hint(cx Checker, actual, other UInt32) String? {
	if not is_nullable_ty(actual) or is_nullable_ty(other) { return null }
	return f"{type_show(cx.hir, actual)} may be absent; test it first with 'if x != null', or give a default with 'x or default'"
}

fn result_hint(cx Checker, actual, other UInt32) String? {
	if not is_result_ty(actual) or cx.result_ok(
		actual
	) != other { return null }
	return "unwrap it with a trailing '?' inside a function that returns a compatible Result, with 'if value := x', or with '.get()'"
}

fn int_float_mix(a, b UInt32) Bool {
	return (
		(is_int_type(a) and is_float_type(b))
		or (is_float_type(a) and is_int_type(b))
	)
}

fn text_times_int(a, b UInt32) Bool {
	return (a == TY_STRING and b == TY_INT) or (a == TY_INT and b == TY_STRING)
}

fn operand_hint(cx Checker, op, a, b UInt32) String {
	if uncalled_function(cx, a, b) or uncalled_function(cx, b, a) {
		return "this is a method, not a property; call it with parentheses, as in `xs.length()`"
	}

	optional := optional_hint(cx, a, b) or optional_hint(cx, b, a)
	if optional != null { return optional }

	result := result_hint(cx, a, b) or result_hint(cx, b, a)
	if result != null { return result }
	if int_float_mix(a, b) {
		return "convert the Int with value.to_float(), or the Float with value.truncate_to_int() (returns Int?)"
	}
	if op == BOP_MUL and text_times_int(a, b) {
		return "to repeat text write text.repeat(count), which returns a String"
	}

	return "convert one side so both have one type (e.g. interpolate into text with f\"{value}\", or convert between Int and Float)"
}

// Reports operands that differ; true when it did, so the operator's own checks skip.
export fn report_operand_mismatch(
	var cx Checker,
	op,
	left,
	right UInt32,
	move at Span,
) Bool {
	if cx.has_error_ty(
		left
	) or cx.has_error_ty(right) { return false }
	if not operands_differ(cx, op, left, right) { return false }

	hint := operand_hint(cx, op, left, right)
	cx.report(
		at,
		"MS3001",
		f"operator operands require the same independently known type, found {type_show(cx.hir, left)} {operator_text(op)} {type_show(cx.hir, right)}; {hint}",
	)
	return true
}

fn not_bool(cx Checker, ty UInt32) Bool {
	return not cx.has_error_ty(ty) and ty != TY_BOOL and ty != TY_NEVER
}

fn unwrap_index_hir(cx Checker, node UInt32) UInt32 {
	var cur = node

	if cx.hir.tag(cur) == HK_BLOCK {
		cnt := cx.hir.rhs(cur).to_int()
		if cnt > 0 {
			cur = cx.hir.extra[cx.hir.lhs(cur).to_int() + cnt - 1]
		}
	}

	if cx.hir.tag(cur) == HK_NULLABLE_UNWRAP {
		cur = cx.hir.lhs(cur)
	}
	return cur
}

// `and`/`or` over a non-Bool operand: one message naming both types, and for `or` the
// fallback the author probably meant.
export fn report_logical_operands(
	var cx Checker,
	op,
	lhs,
	rty UInt32,
	move at Span,
) Void {
	lty := cx.hir.ty(lhs)
	if cx.has_error_ty(lty) or cx.has_error_ty(rty) { return }
	if not not_bool(cx, lty) and not not_bool(cx, rty) { return }

	tag := cx.hir.tag(unwrap_index_hir(cx, lhs))
	var hint = "compare explicitly, e.g. x != 0"

	if op == BOP_OR and tag == HK_MAP_GET {
		hint = "`m[key]` faults on a missing key: write `m.get_or(key, default)` for a fallback"
	} else if op == BOP_OR and tag == HK_LIST_GET {
		hint = "`xs[i]` faults out of range: write `xs.get_or(i, default)` for a fallback"
	} else if op == BOP_OR and is_result_ty(lty) {
		hint = "`or` gives a default only to an Optional: write `.get_or(default)` on a Result, or `?` to pass its error on"
	}

	cx.report(
		at,
		"MS3000",
		f"logical operands require Bool, found {type_show(cx.hir, lty)} and {type_show(cx.hir, rty)}; {hint}",
	)
}

// A bare `return` in a function that returns a value.
export fn bare_return_message(cx Checker, ret UInt32) String {
	shown := type_show(cx.hir, ret)
	fix := if is_result_ty(ret) {
		"so write 'return ok(value)' for success or 'return error(e)' for failure"
	} else {
		"so write 'return <value>'"
	}
	return f"bare return requires Void or Void!; this function returns {shown}, {fix}"
}

// Whether an expression binds tighter than a suffix such as `()` or `.to_float()`.
fn is_atomic(ast Ast, node UInt32) Bool {
	tag := ast.tag(node)
	return (
		tag == NK_IDENT
		or tag == NK_MEMBER
		or tag == NK_CALL
		or tag == NK_CALL_EXPR
		or tag == NK_INDEX
		or tag == NK_INT_LIT
		or tag == NK_FLOAT_LIT
		or tag == NK_STR_LIT
		or tag == NK_BOOL_LIT
	)
}

// Marks the mismatch diagnostic at `at` with the repairing edit C attaches: call an
// uncalled method, or turn the Int beside a Float into a Float.
export fn attach_operand_fix(
	var cx Checker,
	ast Ast,
	node UInt32,
	at Int,
	left,
	right UInt32,
) Void {
	ex := ast.rhs(node).to_int()
	left_ast := ast.extra[ex]
	right_ast := ast.extra[ex + 1]
	op := ast.lhs(node)
	compound := (
		(
			op == BOP_ADD
			or op == BOP_SUB
			or op == BOP_MUL
			or op == BOP_DIV
			or op == BOP_MOD
		)
		and ast.span(node).end - ast.span(node).start == 2
	)
	var target = AST_NONE
	var kind = FIX_CALL

	if uncalled_function(cx, left, right) {
		if is_atomic(ast, left_ast) { target = left_ast }
	} else if uncalled_function(cx, right, left) {
		if is_atomic(ast, right_ast) { target = right_ast }
	} else if is_int_type(left) and is_float_type(right) {
		kind = FIX_FLOAT_OPERAND
		if not compound { target = left_ast }
	} else if is_float_type(left) and is_int_type(right) {
		kind = FIX_FLOAT_OPERAND
		target = right_ast
	}

	if target == AST_NONE { return }

	mark_fix(cx, ast, target, at, kind)
}

fn fix_target_span(ast Ast, target UInt32) Span {
	end_sp := ast.span(target)
	var cur = target

	while (
		ast.tag(cur) == NK_MEMBER
		or ast.tag(cur) == NK_INDEX
		or ast.tag(cur) == NK_CALL
		or ast.tag(cur) == NK_CALL_EXPR
	) {
		lhs := ast.lhs(cur)
		if lhs == AST_NONE { break }

		cur = lhs
	}

	return Span(end_sp.file, ast.span(cur).start, end_sp.end)
}

// Asks for the rewrite `kind` of the text of `target` on the diagnostic at `at`.
export fn mark_fix(var cx Checker, ast Ast, target UInt32, at Int, kind UInt8) Void {
	cx.hir.diags[at].fix_span = fix_target_span(ast, target)
	cx.hir.diags[at].fix_literal = ast.tag(target) == NK_INT_LIT
	cx.hir.diags[at].fix_atomic = is_atomic(ast, target)
	cx.hir.diags[at].fix_kind = kind
}
