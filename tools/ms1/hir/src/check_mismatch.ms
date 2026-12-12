// "expected X, found Y (in <context>)": a value that does not fit the type its position
// asks for, worded as C's `check/mismatch.c`: the head, the first hint that applies,
// and the repairing edit where one exists.
import (
	mark_fix from "./check_operand_diag.ms",
	Checker from "./check_state.ms",
	declared_name, type_show from "./type_show.ms",
	TY_BOOL,
	TY_ERROR,
	TY_ERROR_VAL,
	TY_FLOAT64,
	TY_INT,
	TY_NULL,
	TY_STRING,
	enum_idx,
	fn_ty_idx,
	is_enum_ty,
	is_fn_ty,
	is_nullable_ty,
	is_promise_ty,
	is_result_ty,
	is_struct_ty,
	struct_idx from "./types.ms",
	AST_NONE,
	Ast,
	NK_CALL,
	NK_CALL_EXPR,
	NK_FN_DECL,
	NK_IDENT,
	NK_INDEX,
	NK_INTERFACE_DECL,
	NK_MEMBER from "@syntax/ast.ms",
	FIX_CALL, FIX_FLOAT_VALUE, FIX_TEXT from "@syntax/span.ms",
)

// A method named where its result is wanted.
fn uncalled_function(cx &Checker, actual, expected UInt32) Bool {
	if not is_fn_ty(actual) or is_fn_ty(expected) { return false }

	i := fn_ty_idx(actual)
	return cx.hir.fn_sig_params[i].is_empty() and cx.hir.fn_sig_rets[i] == expected
}

fn is_error_struct(cx &Checker, ty UInt32) Bool {
	if ty == TY_ERROR_VAL { return true }
	if not is_struct_ty(ty) { return false }

	sid := struct_idx(ty)
	return (
		sid >= 0 and sid < cx.hir.structs.length().to_int_wrapping()
		and declared_name(cx.hir.structs[sid].name) == "Error"
	)
}

fn conversion_hint(cx &Checker, actual, expected UInt32) String? {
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

fn promise_hint(cx &Checker, actual, expected UInt32) String? {
	if not is_promise_ty(actual) { return null }
	if is_result_ty(expected) and cx.promise_inner(actual) == cx.result_ok(expected) {
		return "a call that waits returns a Promise; call wait() on it to get the result"
	}
	if is_promise_ty(expected) { return null }

	inner := type_show(cx.hir, cx.promise_inner(actual))
	exp := type_show(cx.hir, expected)
	return f"a call that waits returns a Promise; wait() gives its result, {inner}!, so call wait() and unwrap it with a trailing '?' or '.get()' before using it as {exp}"
}

// Whether `contract` declares an operation with type parameters of its own.
fn has_generic_operation(cx &Checker, contract UInt32) Bool {
	if not is_struct_ty(contract) { return false }

	sid := struct_idx(contract)
	if sid < 0 or sid >= cx.hir.structs.length().to_int_wrapping() { return false }

	base := cx.hir.structs[sid].generic_base
	base_sid := if base == null { sid } else { (base or 0).to_int() }
	if base_sid < 0 or base_sid >= cx.struct_decl_nodes.length().to_int_wrapping() {
		return false
	}

	decl := cx.struct_decl_nodes[base_sid]
	mi := cx.struct_mod_ids[base_sid]
	if decl == AST_NONE or mi < 0 or mi >= cx.mod_asts.length().to_int_wrapping() {
		return false
	}

	ast := cx.mod_asts[mi]
	if ast.tag(decl) != NK_INTERFACE_DECL { return false }

	iex := ast.rhs(decl).to_int()
	mc := ast.extra[iex + 1].to_int()

	for m_i in 0..mc {
		mdecl := ast.extra[iex + 2 + m_i]
		if ast.tag(mdecl) == NK_FN_DECL and not ast.type_params(mdecl).is_empty() {
			return true
		}
	}

	return false
}

fn is_source_concrete(cx &Checker, ty UInt32) Bool {
	if is_struct_ty(ty) {
		if cx.iface_types.contains(ty) or cx.is_free_type_variable(ty) { return false }

		sid := struct_idx(ty)
		if sid < 0 or sid >= cx.struct_decl_nodes.length().to_int_wrapping() {
			return false
		}

		base := cx.hir.structs[sid].generic_base
		base_sid := if base == null { sid } else { (base or 0).to_int() }
		return (
			base_sid >= 0 and base_sid < cx.struct_decl_nodes.length().to_int_wrapping()
			and cx.struct_decl_nodes[base_sid] != AST_NONE
		)
	}

	if is_enum_ty(ty) {
		eid := enum_idx(ty)
		return eid >= 0 and eid < cx.hir.enums.length().to_int_wrapping()
	}

	return false
}

fn bind_self(ty, contract, receiver UInt32) UInt32 {
	if ty == contract { return receiver }
	return ty
}

// The first operation of `contract` that `receiver` does not meet by its own methods,
// worded as C's `ms_check_shape_gap`; null when every operation is met.
export fn shape_gap(cx &Checker, receiver, contract UInt32) String? {
	if not is_struct_ty(contract) { return null }

	sid := struct_idx(contract)
	if sid < 0 or sid >= cx.hir.structs.length().to_int_wrapping() { return null }

	ops := cx.hir.structs[sid].iface_methods
	if ops.is_empty() { return null }

	for fid in ops {
		if fid.to_int() >= cx.hir.funcs.length().to_int_wrapping() { continue }

		op := cx.hir.funcs[fid.to_int()]
		at := op.name.last_index_of("__") or 0
		mname := op.name.slice(at + 2, op.name.length())
		found := cx.lookup_method_fn(receiver, mname)
		if found == null or found.to_int() >= cx.hir.funcs.length().to_int_wrapping() {
			return f"{mname} is missing"
		}

		have := cx.hir.funcs[found.to_int()]
		if op.ret_borrow and not have.ret_borrow {
			return f"{mname} must return a `&` result, as the interface does"
		}

		want_ret := bind_self(op.ret_type, contract, receiver)
		var matches = (
			have.param_types.length() == op.param_types.length()
			and have.ret_type == want_ret
		)

		for pi in 1..op.param_types.length().to_int_wrapping() {
			if not matches { break }

			if (
				have.param_types[pi] != bind_self(
					op.param_types[pi], contract, receiver
				)
			) {
				matches = false
			}
		}

		if not matches {
			params := (1..op.param_types.length()).map(
				pi => type_show(
					cx.hir, bind_self(op.param_types[pi], contract, receiver)
				)
			)
			return f"{mname} must be declared as fn {mname}({params.join(", ")}) {type_show(cx.hir, want_ret)}"
		}
	}

	return null
}

// The hint for an expected interface that the value does not satisfy (C:
// `interface_hint` in `check/mismatch.c`).
export fn interface_hint(cx &Checker, actual, expected UInt32) String {
	exp_s := type_show(cx.hir, expected)
	if has_generic_operation(cx, expected) {
		return f"; {exp_s} declares an operation with type parameters of its own, so it bounds a type parameter (`fn f[T {exp_s}](x T)`) but cannot type a value"
	}

	if is_source_concrete(cx, actual) {
		gap := shape_gap(cx, actual, expected)

		if gap != null {
			act_s := type_show(cx.hir, actual)
			return f"; {act_s} does not satisfy {exp_s} by its own methods ({gap}); declare each operation as a method of {act_s} with the interface's exact signature"
		}
	}

	return f"; use a concrete value implementing {exp_s}"
}

// The text after the head of the message: the first hint that applies.
fn hints(cx &Checker, actual, expected UInt32) String {
	out := if is_result_ty(actual) and cx.result_ok(actual) == expected {
		"; unwrap it with a trailing '?' inside a function that returns a compatible Result, with 'if value := x', or with '.get()'"
	} else {
		""
	}
	if is_nullable_ty(actual) and not is_nullable_ty(expected) {
		return f"{out}; {type_show(cx.hir, actual)} may be absent; test it first with 'if x != null', or give a default with 'x or default'"
	}
	if actual == TY_NULL and not is_nullable_ty(expected) {
		return f"{out}; null is absent, so it fits only a nullable position: declare the target {type_show(cx.hir, expected)}? or give a value"
	}

	hint := conversion_hint(cx, actual, expected)
	if hint != null { return f"{out}; {hint}" }
	if actual == TY_STRING and is_error_struct(cx, expected) {
		return f"{out}; String does not convert to Error implicitly; make the error with Error(\"message\"), e.g. error(Error(\"message\"))"
	}
	if is_result_ty(expected) and cx.result_ok(expected) == actual {
		return f"{out}; wrap the value in ok(...) to return it as a success, e.g. return ok(value); when another argument is a Result call, unwrap that call with ? instead, e.g. expect_equal(f()?, value)?"
	}

	phint := promise_hint(cx, actual, expected)
	if phint != null { return f"{out}; {phint}" }
	if uncalled_function(cx, actual, expected) {
		return f"{out}; this is a method, not a property; call it with parentheses to get its {type_show(cx.hir, expected)} result, as in `xs.length()`"
	}

	var extra = ""

	if actual != expected {
		exp_name := type_show(cx.hir, expected)

		if exp_name == type_show(cx.hir, actual) {
			exp_file := cx.type_home_file(expected)
			act_file := cx.type_home_file(actual)
			if (
				not exp_file.is_empty() and not act_file.is_empty()
				and exp_file != act_file
			) {
				extra = f"; these are two different types both named {exp_name}: the expected one is declared in {exp_file}, the found one is declared in {act_file}"
			}
		}
	}

	if (
		cx.iface_types.contains(expected) and not cx.is_free_type_variable(expected)
		and actual != TY_ERROR
	) {
		return f"{out}{extra}{interface_hint(cx, actual, expected)}"
	}

	return f"{out}{extra}"
}

fn is_atomic(ast &Ast, node UInt32) Bool {
	tag := ast.tag(node)
	return (
		tag == NK_IDENT or tag == NK_MEMBER or tag == NK_CALL or tag == NK_CALL_EXPR
		or tag == NK_INDEX
	)
}

// Reports `expr` of type `actual` where `expected` is wanted, in the named context.
export fn report_mismatch(
	var cx &Checker, ast &Ast, expr, expected, actual UInt32, context &String
) Void {
	at := cx.hir.diags.length()
	ctx_part := if context.is_empty() { "" } else { f" (in {context})" }
	cx.report(
		ast.span(expr).clone(),
		"MS3001",
		f"expected {type_show(cx.hir, expected)}, found {type_show(cx.hir, actual)}{ctx_part}{hints(cx, actual, expected)}",
	)

	if uncalled_function(cx, actual, expected) {
		if is_atomic(ast, expr) {
			mark_fix(cx, ast, expr, at.to_int_wrapping(), FIX_CALL)
		}
	} else if actual == TY_INT and expected == TY_FLOAT64 {
		mark_fix(cx, ast, expr, at.to_int_wrapping(), FIX_FLOAT_VALUE)
	} else if (
		(actual == TY_INT or actual == TY_FLOAT64 or actual == TY_BOOL)
		and expected == TY_STRING
	) {
		mark_fix(cx, ast, expr, at.to_int_wrapping(), FIX_TEXT)
	}
}
