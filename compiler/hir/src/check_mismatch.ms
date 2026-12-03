// "expected X, found Y (in <context>)": a value that does not fit the type its position
// asks for, worded as C's `check/mismatch.c`: the head, the first hint that applies,
// and the repairing edit where one exists.
import (
	mark_fix from "./check_operand_diag.ms",
	Checker from "./check_state.ms",
	type_show from "./type_show.ms",
	TY_BOOL,
	TY_FLOAT64,
	TY_INT,
	TY_STRING,
	fn_ty_idx,
	is_fn_ty,
	is_nullable_ty,
	is_result_ty from "./types.ms",
	Ast, NK_CALL, NK_CALL_EXPR, NK_IDENT, NK_INDEX, NK_MEMBER from "@syntax/ast.ms",
	FIX_CALL, FIX_FLOAT_VALUE, FIX_TEXT from "@syntax/span.ms",
)

// A method named where its result is wanted.
fn uncalled_function(cx Checker, actual, expected UInt32) Bool {
	if not is_fn_ty(actual) or is_fn_ty(expected) { return false }

	i := fn_ty_idx(actual)
	return cx.hir.fn_sig_params[i].is_empty() and cx.hir.fn_sig_rets[i] == expected
}

fn conversion_hint(cx Checker, actual, expected UInt32) String? {
	if actual == TY_INT and expected == TY_FLOAT64 {
		return "Int does not convert to Float implicitly; write a Float literal such as 3.0, or call to_float() on an Int value"
	}
	if actual == TY_FLOAT64 and expected == TY_INT {
		return "Float does not convert to Int implicitly; truncate_to_int() returns Int?, so unwrap it, e.g. value.truncate_to_int() or 0"
	}
	if (
		(actual == TY_INT or actual == TY_FLOAT64 or actual == TY_BOOL)
		and expected == TY_STRING
	) {
		return f"{type_show(cx.hir, actual)} does not convert to String implicitly; interpolate it into text, e.g. f\"\{value\}\""
	}

	return null
}

// The text after the head of the message: the first hint that applies.
fn hints(cx Checker, actual, expected UInt32) String {
	out := if is_result_ty(actual) and cx.result_ok(actual) == expected {
		"; unwrap it with a trailing '?' inside a function that returns a compatible Result, with 'if value := x', or with '.get()'"
	} else {
		""
	}
	if is_nullable_ty(actual) and not is_nullable_ty(expected) {
		return f"{out}; {type_show(cx.hir, actual)} may be absent; test it first with 'if x != null', or give a default with 'x or default'"
	}

	hint := conversion_hint(cx, actual, expected)
	if hint != null { return f"{out}; {hint}" }
	if is_result_ty(expected) and cx.result_ok(expected) == actual {
		return f"{out}; wrap the value in ok(...) to return it as a success, e.g. return ok(value); when another argument is a Result call, unwrap that call with ? instead, e.g. expect_equal(f()?, value)?"
	}
	if uncalled_function(cx, actual, expected) {
		return f"{out}; this is a method, not a property; call it with parentheses to get its {type_show(cx.hir, expected)} result, as in `xs.length()`"
	}

	if actual != expected {
		exp_name := type_show(cx.hir, expected)

		if exp_name == type_show(cx.hir, actual) {
			exp_file := cx.type_home_file(expected)
			act_file := cx.type_home_file(actual)
			if (
				not exp_file.is_empty()
				and not act_file.is_empty()
				and exp_file != act_file
			) {
				return f"{out}; these are two different types both named {exp_name}: the expected one is declared in {exp_file}, the found one is declared in {act_file}"
			}
		}
	}

	return out.clone()
}

fn is_atomic(ast Ast, node UInt32) Bool {
	tag := ast.tag(node)
	return (
		tag == NK_IDENT
		or tag == NK_MEMBER
		or tag == NK_CALL
		or tag == NK_CALL_EXPR
		or tag == NK_INDEX
	)
}

// Reports `expr` of type `actual` where `expected` is wanted, in the named context.
export fn report_mismatch(
	var cx Checker,
	ast Ast,
	expr,
	expected,
	actual UInt32,
	context String,
) Void {
	at := cx.hir.diags.length()
	cx.report(
		ast.span(expr).clone(),
		"MS3001",
		f"expected {type_show(cx.hir, expected)}, found {type_show(cx.hir, actual)} (in {context}){hints(cx, actual, expected)}",
	)

	if uncalled_function(cx, actual, expected) {
		if is_atomic(ast, expr) { mark_fix(cx, ast, expr, at, FIX_CALL) }
	} else if actual == TY_INT and expected == TY_FLOAT64 {
		mark_fix(cx, ast, expr, at, FIX_FLOAT_VALUE)
	} else if (
		(actual == TY_INT or actual == TY_FLOAT64 or actual == TY_BOOL)
		and expected == TY_STRING
	) {
		mark_fix(cx, ast, expr, at, FIX_TEXT)
	}
}
