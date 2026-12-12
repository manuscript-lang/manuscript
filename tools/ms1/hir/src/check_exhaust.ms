// Match exhaustiveness: checks enums, optionals, results, literal types, and
// interfaces.
import (
	find_enum_case from "./check_helpers.ms",
	Checker from "./check_state.ms",
	HirEnum from "./hir.ms",
	suggest_list from "./suggest.ms",
	type_show from "./type_show.ms",
	TY_BOOL,
	TY_INT,
	TY_STRING,
	enum_idx,
	is_enum_ty,
	is_nullable_ty,
	is_result_ty,
	is_struct_ty,
	struct_idx from "./types.ms",
	Ast,
	NK_BOOL_LIT,
	NK_CALL_EXPR,
	NK_IDENT,
	NK_MEMBER,
	NK_NULL_LIT from "@syntax/ast.ms",
	Span from "@syntax/span.ms",
)

// The name an arm's pattern writes: the case in `Shape.Circle`, `Circle` and
// `Circle(radius)`, or the binding of a bare name.
fn pattern_name(ast &Ast, pattern UInt32) String {
	tag := ast.tag(pattern)
	if tag == NK_MEMBER {
		return ast.strings.get(ast.rhs(pattern)).clone()
	}
	if tag == NK_IDENT and ast.lhs(pattern) != 0 {
		return ast.strings.get(ast.lhs(pattern)).clone()
	}
	if tag != NK_CALL_EXPR { return "" }

	callee := ast.lhs(pattern)
	if ast.tag(callee) == NK_MEMBER {
		return ast.strings.get(ast.rhs(callee)).clone()
	}
	if ast.tag(callee) == NK_IDENT {
		return ast.strings.get(ast.lhs(callee)).clone()
	}

	return ""
}

// `'Add(left, right) => ...'`: the arm that matches case `i` of `en`.
fn arm_text(en &HirEnum, i Int) String {
	count := en.case_field_types[i].length()
	if count == 0 { return f"'{en.case_names[i]} => ...'" }

	first := en.case_flat_offsets[i].to_int()
	fields := (first..first + count.to_int_wrapping()).map(
		k => (en.flat_field_names[k].clone())
	).join(", ")
	return f"'{en.case_names[i]}({fields}) => ...'"
}

// MS3050: the missing cases sorted, and up to 12 arms that would cover them.
fn report_missing_arms(var cx &Checker, span Span, missing, arms &List[String]) Void {
	more := if arms.length() > 12 { ", ..." } else { "" }
	cx.report(
		span,
		"MS3050",
		f"non-exhaustive match; missing cases: {suggest_list(missing, 12)}, or add a final '_ => ...' arm; add the arms {arms.take(12).join(", ")}{more}",
	)
}

fn is_wildcard_pattern(ast &Ast, pattern UInt32) Bool {
	return (
		ast.tag(pattern) == NK_IDENT
		and (ast.lhs(pattern) == 0 or pattern_name(ast, pattern) == "_")
	)
}

export fn check_match_exhaustiveness(
	var cx &Checker, ast &Ast, scrut_ty, match_node UInt32, span Span
) Void {
	ex := ast.rhs(match_node).to_int()
	arm_count := ast.extra[ex].to_int()

	if is_enum_ty(scrut_ty) {
		en := cx.hir.enums[enum_idx(scrut_ty)].clone()
		var seen = en.case_names.map(_name => false)

		for ai in 0..arm_count {
			pattern := ast.extra[ex + 1 + ai * 2]
			name := pattern_name(ast, pattern)
			at := find_enum_case(en, name)

			// A name that is no case binds the whole value: nothing is missing.
			if at < 0 and ast.tag(pattern) == NK_IDENT { return }

			if at >= 0 { seen[at.to_uint64_wrapping()] = true }
		}

		missing := (0..seen.length().to_int_wrapping()).filter(i => not seen[i]).map(
			i => (en.case_names[i].clone())
		)
		if missing.is_empty() { return }

		arms := (0..seen.length().to_int_wrapping()).filter(i => not seen[i]).map(
			i => arm_text(en, i)
		)
		report_missing_arms(cx, span, missing, arms)
		return
	}

	if is_nullable_ty(scrut_ty) {
		var has_null = false
		var has_some = false

		for ai in 0..arm_count {
			pattern := ast.extra[ex + 1 + ai * 2]
			if is_wildcard_pattern(ast, pattern) { return }

			tag := ast.tag(pattern)
			name := pattern_name(ast, pattern)

			if tag == NK_NULL_LIT or name == "null" {
				has_null = true
			} else if tag == NK_IDENT or name == "some" {
				has_some = true
			}
		}

		var missing = List[String]()
		if not has_some {
			missing.append("some")
		}
		if not has_null {
			missing.append("null")
		}
		if missing.is_empty() { return }

		report_missing_arms(cx, span, missing, missing.map(name => f"'{name} => ...'"))
		return
	}

	if is_result_ty(scrut_ty) {
		var has_ok = false
		var has_err = false

		for ai in 0..arm_count {
			pattern := ast.extra[ex + 1 + ai * 2]
			if is_wildcard_pattern(ast, pattern) { return }

			name := pattern_name(ast, pattern)

			if name == "ok" {
				has_ok = true
			} else if name == "error" {
				has_err = true
			} else if ast.tag(pattern) == NK_IDENT {
				return
			}
		}

		var missing = List[String]()
		if not has_ok {
			missing.append("ok")
		}
		if not has_err {
			missing.append("error")
		}
		if missing.is_empty() { return }

		arms := missing.map(
			name => if name == "ok" { "'ok(value) => ...'" } else { "'error(cause) => ...'" }
		)
		report_missing_arms(cx, span, missing, arms)
		return
	}

	if is_struct_ty(scrut_ty) and cx.hir.structs[struct_idx(scrut_ty)].is_iface {
		for ai in 0..arm_count {
			if is_wildcard_pattern(ast, ast.extra[ex + 1 + ai * 2]) { return }
		}
		cx.report(
			span,
			"MS3050",
			"contract match requires a final wildcard for other implementations; add a last '_' arm",
		)
		return
	}

	if scrut_ty == TY_INT or scrut_ty == TY_STRING or scrut_ty == TY_BOOL {
		var has_true = false
		var has_false = false

		for ai in 0..arm_count {
			pattern := ast.extra[ex + 1 + ai * 2]
			tag := ast.tag(pattern)

			if tag == NK_BOOL_LIT {
				if ast.lhs(pattern) != 0 {
					has_true = true
				} else {
					has_false = true
				}

				continue
			}

			if is_wildcard_pattern(ast, pattern) { return }

			if tag == NK_IDENT {
				name := pattern_name(ast, pattern)

				if name == "true" {
					has_true = true
				} else if name == "false" {
					has_false = true
				}
			}
		}

		if scrut_ty == TY_BOOL and has_true and has_false { return }

		cx.report(
			span,
			"MS3050",
			f"non-exhaustive match on {type_show(cx.hir, scrut_ty)}; add a final '_ => ...' arm",
		)
	}
}
