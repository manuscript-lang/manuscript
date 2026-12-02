// Match exhaustiveness: a match over an enum names every case or ends in a catch-all.
import (
	find_enum_case from "./check_helpers.ms",
	Checker from "./check_state.ms",
	enum_idx, is_enum_ty from "./types.ms",
	Ast, NK_CALL_EXPR, NK_IDENT, NK_MEMBER from "@syntax/ast.ms",
	Span from "@syntax/span.ms",
)

// The name an arm's pattern writes: the case in `Shape.Circle`, `Circle` and
// `Circle(radius)`, or the binding of a bare name.
fn pattern_name(ast Ast, pattern UInt32) String {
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

export fn check_match_exhaustiveness(
	var cx Checker,
	ast Ast,
	scrut_ty,
	match_node UInt32,
	move span Span,
) Void {
	void span
	if not is_enum_ty(scrut_ty) { return }

	en := cx.hir.enums[enum_idx(scrut_ty)].clone()
	ex := ast.rhs(match_node).to_int()
	var seen = en.case_names.map(_name => false)

	for ai in 0..ast.extra[ex].to_int() {
		pattern := ast.extra[ex + 1 + ai * 2]
		name := pattern_name(ast, pattern)
		at := find_enum_case(en, name)

		// A name that is no case binds the whole value: nothing is missing.
		if at < 0 and ast.tag(
			pattern
		) == NK_IDENT { return }

		if at >= 0 { seen[at] = true }
	}

	missing := (0..seen.length()).filter(
		i => not seen[i]
	).map(i => (en.case_names[i].clone()))
	if missing.is_empty() { return }

	arms := missing.map(name => f"'{name} => ...'").join(", ")
	cx.report(
		ast.span(ast.lhs(match_node)).clone(),
		f"non-exhaustive match; missing cases: {missing.join(", ")}, or add a final '_ => ...' arm; add the arms {arms}",
	)
}
